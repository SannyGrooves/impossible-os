#!/usr/bin/env python3
"""Run a Windows program or test suite on a private, invisible Windows desktop.

Desktop visibility isolation keeps local test windows off the operator's screen
and prevents them from stealing keyboard focus (it is NOT a security sandbox).

Usage (CLI, from Windows or WSL):
    python3 tools/private_desktop.py [--timeout SEC] [--cwd DIR] [--force-private] -- <cmd> [args...]

Importable API:
    run(cmd, *, cwd=None, env=None, timeout=180, stdin=subprocess.DEVNULL,
        input=None, capture_output=False, text=False, check=False,
        startupinfo=None, force_private=False) -> subprocess.CompletedProcess
    should_use_private_desktop(env=None, *, force_private=False) -> bool
    is_windows_exe(cmd0) -> bool
    current_desktop_name() -> str | None
    input_desktop_name() -> str | None
    current_window_station_name() -> str | None
"""
from __future__ import annotations

import argparse
import ctypes
import errno
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from ctypes import wintypes
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
SCRIPT_PATH = Path(__file__).resolve()

# Win32 constants
_UOI_NAME = 2
_DESKTOP_READOBJECTS = 0x0001
_DESKTOP_CREATEWINDOW = 0x0002
_DESKTOP_CREATEMENU = 0x0004
_DESKTOP_HOOKCONTROL = 0x0008
_DESKTOP_ENUMERATE = 0x0040
_DESKTOP_WRITEOBJECTS = 0x0080
_DESKTOP_SWITCHDESKTOP = 0x0100
_STANDARD_RIGHTS_REQUIRED = 0x000F0000
_DESKTOP_ACCESS = (
    _DESKTOP_READOBJECTS
    | _DESKTOP_CREATEWINDOW
    | _DESKTOP_CREATEMENU
    | _DESKTOP_HOOKCONTROL
    | _DESKTOP_ENUMERATE
    | _DESKTOP_WRITEOBJECTS
    | _DESKTOP_SWITCHDESKTOP
    | _STANDARD_RIGHTS_REQUIRED
)

_HANDLE_FLAG_INHERIT = 0x00000001
_STARTF_USESHOWWINDOW = 0x00000001
_STARTF_USESTDHANDLES = 0x00000100
_EXTENDED_STARTUPINFO_PRESENT = 0x00080000
_CREATE_SUSPENDED = 0x00000004
_CREATE_UNICODE_ENVIRONMENT = 0x00000400
_CREATE_NO_WINDOW = 0x08000000
_CREATE_NEW_PROCESS_GROUP = 0x00000200

_PROC_THREAD_ATTRIBUTE_HANDLE_LIST = 0x00020002
_PROC_THREAD_ATTRIBUTE_JOB_LIST = 0x0002000D
_JOB_OBJECT_EXTENDED_LIMIT_INFORMATION = 9
_JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000

_WAIT_OBJECT_0 = 0x00000000
_WAIT_TIMEOUT = 0x00000102
_INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
_GENERIC_READ = 0x80000000
_FILE_SHARE_READ = 0x00000001
_FILE_SHARE_WRITE = 0x00000002
_OPEN_EXISTING = 3
_FILE_ATTRIBUTE_NORMAL = 0x00000080
_STD_INPUT_HANDLE = 0xFFFFFFF6
_DUPLICATE_SAME_ACCESS = 0x00000002

_TRUTHY_CI = {"1", "true", "yes", "on"}


def _is_wsl() -> bool:
    if os.name == "nt":
        return False
    import platform
    return "microsoft" in platform.release().lower()


def _is_ci_truthy(val: str | None) -> bool:
    return bool(val and val.strip().lower() in _TRUTHY_CI)


def _is_windows_path(raw: str) -> bool:
    s = str(raw)
    return (len(s) >= 2 and s[1] == ":" and s[0].isalpha()) or s.startswith("\\\\")


def _wsl_to_win(path: str | Path) -> str:
    s = str(path)
    if os.name == "nt" or _is_windows_path(s):
        return s
    done = subprocess.run(
        ["wslpath", "-w", s],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=30,
        check=True,
    )
    return done.stdout.strip()


def is_windows_exe(cmd0: str | Path) -> bool:
    """Return True when cmd0 names a Windows executable (.exe/.cmd/.bat)."""
    s = str(cmd0).strip().lower()
    return s.endswith(".exe") or s.endswith(".cmd") or s.endswith(".bat")


_is_windows_exe = is_windows_exe


def _merge_wslenv(existing: str | None, keys: list[str]) -> str:
    parts = [p for p in (existing or "").split(":") if p]
    present = {p.split("/")[0] for p in parts}
    for k in keys:
        base = k.split("/")[0]
        if base not in present:
            parts.append(k)
            present.add(base)
    return ":".join(parts)


if os.name == "nt":
    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _user32 = ctypes.WinDLL("user32", use_last_error=True)

    class _SECURITY_ATTRIBUTES(ctypes.Structure):
        _fields_ = [
            ("nLength", wintypes.DWORD),
            ("lpSecurityDescriptor", ctypes.c_void_p),
            ("bInheritHandle", wintypes.BOOL),
        ]

    class _STARTUPINFOW(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("lpReserved", wintypes.LPWSTR),
            ("lpDesktop", wintypes.LPWSTR),
            ("lpTitle", wintypes.LPWSTR),
            ("dwX", wintypes.DWORD),
            ("dwY", wintypes.DWORD),
            ("dwXSize", wintypes.DWORD),
            ("dwYSize", wintypes.DWORD),
            ("dwXCountChars", wintypes.DWORD),
            ("dwYCountChars", wintypes.DWORD),
            ("dwFillAttribute", wintypes.DWORD),
            ("dwFlags", wintypes.DWORD),
            ("wShowWindow", wintypes.WORD),
            ("cbReserved2", wintypes.WORD),
            ("lpReserved2", ctypes.c_void_p),
            ("hStdInput", wintypes.HANDLE),
            ("hStdOutput", wintypes.HANDLE),
            ("hStdError", wintypes.HANDLE),
        ]

    class _STARTUPINFOEXW(ctypes.Structure):
        _fields_ = [
            ("StartupInfo", _STARTUPINFOW),
            ("lpAttributeList", ctypes.c_void_p),
        ]

    class _PROCESS_INFORMATION(ctypes.Structure):
        _fields_ = [
            ("hProcess", wintypes.HANDLE),
            ("hThread", wintypes.HANDLE),
            ("dwProcessId", wintypes.DWORD),
            ("dwThreadId", wintypes.DWORD),
        ]

    class _JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
        _fields_ = [
            ("PerProcessUserTimeLimit", ctypes.c_int64),
            ("PerJobUserTimeLimit", ctypes.c_int64),
            ("LimitFlags", wintypes.DWORD),
            ("MinimumWorkingSetSize", ctypes.c_size_t),
            ("MaximumWorkingSetSize", ctypes.c_size_t),
            ("ActiveProcessLimit", wintypes.DWORD),
            ("Affinity", ctypes.c_size_t),
            ("PriorityClass", wintypes.DWORD),
            ("SchedulingClass", wintypes.DWORD),
        ]

    class _IO_COUNTERS(ctypes.Structure):
        _fields_ = [
            ("ReadOperationCount", ctypes.c_uint64),
            ("WriteOperationCount", ctypes.c_uint64),
            ("OtherOperationCount", ctypes.c_uint64),
            ("ReadTransferCount", ctypes.c_uint64),
            ("WriteTransferCount", ctypes.c_uint64),
            ("OtherTransferCount", ctypes.c_uint64),
        ]

    class _JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
        _fields_ = [
            ("BasicLimitInformation", _JOBOBJECT_BASIC_LIMIT_INFORMATION),
            ("IoInfo", _IO_COUNTERS),
            ("ProcessMemoryLimit", ctypes.c_size_t),
            ("JobMemoryLimit", ctypes.c_size_t),
            ("PeakProcessMemoryUsed", ctypes.c_size_t),
            ("PeakJobMemoryUsed", ctypes.c_size_t),
        ]

    _user32.GetProcessWindowStation.argtypes = []
    _user32.GetProcessWindowStation.restype = wintypes.HANDLE
    _user32.GetThreadDesktop.argtypes = [wintypes.DWORD]
    _user32.GetThreadDesktop.restype = wintypes.HANDLE
    _user32.GetUserObjectInformationW.argtypes = [
        wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
    ]
    _user32.GetUserObjectInformationW.restype = wintypes.BOOL
    _user32.CreateDesktopW.argtypes = [
        wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
    ]
    _user32.CreateDesktopW.restype = wintypes.HANDLE
    _user32.CloseDesktop.argtypes = [wintypes.HANDLE]
    _user32.CloseDesktop.restype = wintypes.BOOL
    _user32.OpenInputDesktop.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _user32.OpenInputDesktop.restype = wintypes.HANDLE

    _kernel32.GetCurrentThreadId.argtypes = []
    _kernel32.GetCurrentThreadId.restype = wintypes.DWORD
    _kernel32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
    _kernel32.CreateJobObjectW.restype = wintypes.HANDLE
    _kernel32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    _kernel32.SetInformationJobObject.restype = wintypes.BOOL
    _kernel32.IsProcessInJob.argtypes = [wintypes.HANDLE, wintypes.HANDLE, ctypes.POINTER(wintypes.BOOL)]
    _kernel32.IsProcessInJob.restype = wintypes.BOOL
    _kernel32.TerminateJobObject.argtypes = [wintypes.HANDLE, wintypes.UINT]
    _kernel32.TerminateJobObject.restype = wintypes.BOOL
    _kernel32.CreatePipe.argtypes = [
        ctypes.POINTER(wintypes.HANDLE), ctypes.POINTER(wintypes.HANDLE), ctypes.c_void_p, wintypes.DWORD,
    ]
    _kernel32.CreatePipe.restype = wintypes.BOOL
    _kernel32.SetHandleInformation.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.DWORD]
    _kernel32.SetHandleInformation.restype = wintypes.BOOL
    _kernel32.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
    ]
    _kernel32.CreateFileW.restype = wintypes.HANDLE
    _kernel32.ReadFile.argtypes = [
        wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
    ]
    _kernel32.ReadFile.restype = wintypes.BOOL
    _kernel32.CancelIoEx.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
    _kernel32.CancelIoEx.restype = wintypes.BOOL
    _kernel32.InitializeProcThreadAttributeList.argtypes = [
        ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, ctypes.POINTER(ctypes.c_size_t),
    ]
    _kernel32.InitializeProcThreadAttributeList.restype = wintypes.BOOL
    _kernel32.UpdateProcThreadAttribute.argtypes = [
        ctypes.c_void_p, wintypes.DWORD, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p,
    ]
    _kernel32.UpdateProcThreadAttribute.restype = wintypes.BOOL
    _kernel32.DeleteProcThreadAttributeList.argtypes = [ctypes.c_void_p]
    _kernel32.DeleteProcThreadAttributeList.restype = None
    _kernel32.CreateProcessW.argtypes = [
        wintypes.LPCWSTR, wintypes.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, wintypes.BOOL,
        wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR, ctypes.c_void_p, ctypes.POINTER(_PROCESS_INFORMATION),
    ]
    _kernel32.CreateProcessW.restype = wintypes.BOOL
    _kernel32.ResumeThread.argtypes = [wintypes.HANDLE]
    _kernel32.ResumeThread.restype = wintypes.DWORD
    _kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
    _kernel32.TerminateProcess.restype = wintypes.BOOL
    _kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    _kernel32.WaitForSingleObject.restype = wintypes.DWORD
    _kernel32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    _kernel32.GetExitCodeProcess.restype = wintypes.BOOL
    _kernel32.GetStdHandle.argtypes = [wintypes.DWORD]
    _kernel32.GetStdHandle.restype = wintypes.HANDLE
    _kernel32.GetCurrentProcess.argtypes = []
    _kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    _kernel32.DuplicateHandle.argtypes = [
        wintypes.HANDLE, wintypes.HANDLE, wintypes.HANDLE,
        ctypes.POINTER(wintypes.HANDLE), wintypes.DWORD, wintypes.BOOL, wintypes.DWORD,
    ]
    _kernel32.DuplicateHandle.restype = wintypes.BOOL
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel32.CloseHandle.restype = wintypes.BOOL


def _user_object_name(handle) -> str | None:
    if os.name != "nt" or not handle:
        return None
    needed = wintypes.DWORD(0)
    _user32.GetUserObjectInformationW(handle, _UOI_NAME, None, 0, ctypes.byref(needed))
    if needed.value == 0:
        return None
    buf = ctypes.create_unicode_buffer(needed.value // 2 + 1)
    if not _user32.GetUserObjectInformationW(handle, _UOI_NAME, buf, needed.value, ctypes.byref(needed)):
        return None
    return buf.value


def current_desktop_name() -> str | None:
    """Return the calling thread's Win32 desktop name on Windows, else None."""
    if os.name != "nt":
        return None
    hdesk = _user32.GetThreadDesktop(_kernel32.GetCurrentThreadId())
    return _user_object_name(hdesk)


def current_window_station_name() -> str | None:
    """Return the calling process's Win32 window station name on Windows, else None."""
    if os.name != "nt":
        return None
    hwinsta = _user32.GetProcessWindowStation()
    return _user_object_name(hwinsta)


def input_desktop_name() -> str | None:
    """Return the current interactive input desktop's name on Windows, or None if unavailable."""
    if os.name != "nt":
        return None
    hdesk = _user32.OpenInputDesktop(0, False, _DESKTOP_READOBJECTS)
    if not hdesk:
        return None
    try:
        return _user_object_name(hdesk)
    finally:
        _user32.CloseDesktop(hdesk)


def should_use_private_desktop(env: dict[str, str] | None = None, *, force_private: bool = False) -> bool:
    """Decide whether a Windows launch should create a fresh private desktop.

    Precedence (exact authorized values):
      1. force_private=True -> True (fails closed if CreateDesktopW or station discovery fails)
      2. IMPOSSIBLE_DISPLAY in ("desktop", "vm") -> False (authorized live display)
      3. IMPOSSIBLE_VISIBLE_DESKTOP == "1" -> False (explicit visible opt-out)
      4. CI / GITHUB_ACTIONS truthy -> False (native CI session)
      5. IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE == "1" -> ONLY on Windows AND ONLY when both
         current_desktop_name() and input_desktop_name() succeed and differ. On WSL or when
         validation fails, never trust the marker (return True so Windows validates/isolates).
      6. Default local Windows / WSL launch -> True.
    """
    if force_private:
        return True
    src = os.environ if env is None else env
    if src.get("IMPOSSIBLE_DISPLAY") in ("desktop", "vm"):
        return False
    if src.get("IMPOSSIBLE_VISIBLE_DESKTOP") == "1":
        return False
    if _is_ci_truthy(src.get("CI")) or _is_ci_truthy(src.get("GITHUB_ACTIONS")):
        return False
    if src.get("IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE") == "1":
        if os.name == "nt":
            desk = current_desktop_name()
            inp = input_desktop_name()
            if desk and inp and desk.lower() != inp.lower():
                return False
    return True


def _build_env_block(env: dict[str, str]) -> ctypes.Array:
    """Build a NUL-terminated UTF-16LE environment block for CreateProcessW."""
    items = sorted(env.items(), key=lambda kv: kv[0].upper())
    joined = "\0".join(f"{k}={v}" for k, v in items) + "\0\0"
    return ctypes.create_unicode_buffer(joined)


def _resolve_application_windows(exe: str) -> str:
    p = Path(exe)
    if p.is_file():
        return str(p.resolve())
    found = shutil.which(exe)
    if found:
        return str(Path(found).resolve())
    return exe


def _read_pipe_all(
    handle,
    chunks: list[bytes],
    live_stream=None,
    *,
    capture_output: bool = True,
    max_output_bytes: int | None = None,
) -> None:
    """Drain handle until EOF. In capture mode, retain at most max_output_bytes to prevent OOM."""
    buf = ctypes.create_string_buffer(8192)
    got = wintypes.DWORD(0)
    kept = 0
    while True:
        ok = _kernel32.ReadFile(handle, buf, 8192, ctypes.byref(got), None)
        if not ok or got.value == 0:
            break
        data = buf.raw[: got.value]
        if capture_output:
            if max_output_bytes is None:
                chunks.append(data)
            elif kept < max_output_bytes:
                rem = max_output_bytes - kept
                piece = data[:rem]
                chunks.append(piece)
                kept += len(piece)
        elif live_stream is not None:
            try:
                live_stream.write(data)
                live_stream.flush()
            except BrokenPipeError:
                live_stream = None


def _run_windows_job(
    cmd: list[str],
    *,
    use_private_desktop: bool,
    cwd: str | Path | None = None,
    env: dict[str, str] | None = None,
    timeout: float | None = 180,
    input_bytes: bytes | None = None,
    stdin_file: str | None = None,
    passthrough_stdin: bool = False,
    capture_output: bool = False,
    text: bool = False,
    check: bool = False,
    startupinfo=None,
    watch_stdin_eof: bool = False,
    owner_port: int | None = None,
    owner_token: str | None = None,
    max_output_bytes: int | None = None,
) -> subprocess.CompletedProcess:
    """Execute cmd on Windows inside an atomic creation-time kill-on-close Job Object,
    optionally on a brand-new private desktop."""
    if os.name != "nt":
        raise RuntimeError("_run_windows_job requires Windows")
    if not cmd:
        raise ValueError("cmd must not be empty")

    hdesk = None
    desk_short = None
    lp_desktop = None
    if use_private_desktop:
        winsta = current_window_station_name()
        if not winsta:
            err = ctypes.get_last_error()
            raise OSError(err, f"current_window_station_name() failed (winerror={err})")
        desk_short = f"im-test-{os.getpid()}-{threading.get_ident()}-{uuid.uuid4().hex[:12]}"
        lp_desktop = f"{winsta}\\{desk_short}"
        hdesk = _user32.CreateDesktopW(desk_short, None, None, 0, _DESKTOP_ACCESS, None)
        if not hdesk:
            err = ctypes.get_last_error()
            raise OSError(err, f"CreateDesktopW({desk_short!r}) failed (winerror={err})")

    hjob = None
    h_in = None
    h_out_r = h_out_w = None
    h_err_r = h_err_w = None
    attr_buf = None
    attr_init = False
    temp_stdin_path: str | None = None
    pi = _PROCESS_INFORMATION()
    child_created = False
    t_out: threading.Thread | None = None
    t_err: threading.Thread | None = None
    owner_sock = None
    owner_lost = threading.Event()
    stop_watcher = threading.Event()

    try:
        hjob = _kernel32.CreateJobObjectW(None, None)
        if not hjob:
            err = ctypes.get_last_error()
            raise OSError(err, f"CreateJobObjectW failed (winerror={err})")
        info = _JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
        info.BasicLimitInformation.LimitFlags = _JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if not _kernel32.SetInformationJobObject(
            hjob, _JOB_OBJECT_EXTENDED_LIMIT_INFORMATION, ctypes.byref(info), ctypes.sizeof(info)
        ):
            err = ctypes.get_last_error()
            raise OSError(err, f"SetInformationJobObject(KILL_ON_JOB_CLOSE) failed (winerror={err})")

        sa_inherit = _SECURITY_ATTRIBUTES()
        sa_inherit.nLength = ctypes.sizeof(_SECURITY_ATTRIBUTES)
        sa_inherit.bInheritHandle = True

        if passthrough_stdin and stdin_file is None and input_bytes is None:
            raw_in = _kernel32.GetStdHandle(_STD_INPUT_HANDLE)
            if not raw_in or raw_in == _INVALID_HANDLE_VALUE:
                err = ctypes.get_last_error()
                raise OSError(err, f"GetStdHandle(STD_INPUT_HANDLE) failed (winerror={err})")
            dup_in = wintypes.HANDLE()
            cur_proc = _kernel32.GetCurrentProcess()
            if not _kernel32.DuplicateHandle(
                cur_proc, raw_in, cur_proc, ctypes.byref(dup_in), 0, True, _DUPLICATE_SAME_ACCESS
            ):
                err = ctypes.get_last_error()
                raise OSError(err, f"DuplicateHandle(STD_INPUT_HANDLE) failed (winerror={err})")
            h_in = dup_in.value
        else:
            in_path = "NUL"
            if stdin_file is not None:
                in_path = stdin_file
            elif input_bytes is not None:
                fd, temp_stdin_path = tempfile.mkstemp(prefix="im_pd_in_")
                try:
                    os.write(fd, input_bytes)
                finally:
                    os.close(fd)
                in_path = temp_stdin_path

            h_in = _kernel32.CreateFileW(
                in_path, _GENERIC_READ, _FILE_SHARE_READ | _FILE_SHARE_WRITE,
                ctypes.byref(sa_inherit), _OPEN_EXISTING, _FILE_ATTRIBUTE_NORMAL, None,
            )
            if not h_in or h_in == _INVALID_HANDLE_VALUE:
                err = ctypes.get_last_error()
                h_in = None
                raise OSError(err, f"CreateFileW({in_path!r}) failed (winerror={err})")

        r_out, w_out = wintypes.HANDLE(), wintypes.HANDLE()
        if not _kernel32.CreatePipe(ctypes.byref(r_out), ctypes.byref(w_out), ctypes.byref(sa_inherit), 0):
            err = ctypes.get_last_error()
            raise OSError(err, f"CreatePipe(stdout) failed (winerror={err})")
        h_out_r, h_out_w = r_out.value, w_out.value
        _kernel32.SetHandleInformation(h_out_r, _HANDLE_FLAG_INHERIT, 0)

        r_err, w_err = wintypes.HANDLE(), wintypes.HANDLE()
        if not _kernel32.CreatePipe(ctypes.byref(r_err), ctypes.byref(w_err), ctypes.byref(sa_inherit), 0):
            err = ctypes.get_last_error()
            raise OSError(err, f"CreatePipe(stderr) failed (winerror={err})")
        h_err_r, h_err_w = r_err.value, w_err.value
        _kernel32.SetHandleInformation(h_err_r, _HANDLE_FLAG_INHERIT, 0)

        handle_list = (wintypes.HANDLE * 3)(h_in, h_out_w, h_err_w)
        job_list = (wintypes.HANDLE * 1)(hjob)
        attr_size = ctypes.c_size_t(0)
        _kernel32.InitializeProcThreadAttributeList(None, 2, 0, ctypes.byref(attr_size))
        attr_buf = ctypes.create_string_buffer(attr_size.value)
        if not _kernel32.InitializeProcThreadAttributeList(attr_buf, 2, 0, ctypes.byref(attr_size)):
            err = ctypes.get_last_error()
            raise OSError(err, f"InitializeProcThreadAttributeList failed (winerror={err})")
        attr_init = True
        if not _kernel32.UpdateProcThreadAttribute(
            attr_buf, 0, _PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            ctypes.byref(handle_list), ctypes.sizeof(handle_list), None, None,
        ):
            err = ctypes.get_last_error()
            raise OSError(err, f"UpdateProcThreadAttribute(HANDLE_LIST) failed (winerror={err})")
        if not _kernel32.UpdateProcThreadAttribute(
            attr_buf, 0, _PROC_THREAD_ATTRIBUTE_JOB_LIST,
            ctypes.byref(job_list), ctypes.sizeof(job_list), None, None,
        ):
            err = ctypes.get_last_error()
            raise OSError(err, f"UpdateProcThreadAttribute(JOB_LIST) failed (winerror={err})")

        siex = _STARTUPINFOEXW()
        siex.StartupInfo.cb = ctypes.sizeof(_STARTUPINFOEXW)
        if lp_desktop is not None:
            siex.StartupInfo.lpDesktop = lp_desktop
        siex.StartupInfo.dwFlags = _STARTF_USESTDHANDLES
        siex.StartupInfo.hStdInput = h_in
        siex.StartupInfo.hStdOutput = h_out_w
        siex.StartupInfo.hStdError = h_err_w
        if startupinfo is not None:
            if getattr(startupinfo, "dwFlags", 0) & _STARTF_USESHOWWINDOW:
                siex.StartupInfo.dwFlags |= _STARTF_USESHOWWINDOW
                siex.StartupInfo.wShowWindow = int(getattr(startupinfo, "wShowWindow", 0))
        siex.lpAttributeList = ctypes.cast(attr_buf, ctypes.c_void_p)

        child_env = dict(os.environ if env is None else env)
        if use_private_desktop and desk_short is not None:
            child_env["IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE"] = "1"
            child_env["IMPOSSIBLE_PRIVATE_DESKTOP_NAME"] = desk_short
        env_block = _build_env_block(child_env)

        app_name = _resolve_application_windows(str(cmd[0]))
        cmdline_str = subprocess.list2cmdline([str(a) for a in cmd])
        cmdline_buf = ctypes.create_unicode_buffer(cmdline_str)
        cwd_str = str(cwd) if cwd is not None else None

        flags = (
            _EXTENDED_STARTUPINFO_PRESENT
            | _CREATE_SUSPENDED
            | _CREATE_UNICODE_ENVIRONMENT
            | _CREATE_NO_WINDOW
            | _CREATE_NEW_PROCESS_GROUP
        )
        ok = _kernel32.CreateProcessW(
            app_name,
            cmdline_buf,
            None,
            None,
            True,
            flags,
            env_block,
            cwd_str,
            ctypes.byref(siex),
            ctypes.byref(pi),
        )
        if not ok:
            err = ctypes.get_last_error()
            raise OSError(err, f"CreateProcessW({app_name!r}) failed (winerror={err})")
        child_created = True

        # Close parent copies of child std endpoints immediately so EOF is observed cleanly.
        _kernel32.CloseHandle(h_in); h_in = None
        _kernel32.CloseHandle(h_out_w); h_out_w = None
        _kernel32.CloseHandle(h_err_w); h_err_w = None

        if owner_port is not None:
            import socket as _socket

            expected_tok = (owner_token or "").encode("ascii") + b"\n"
            verified_owner = False
            if owner_token:
                try:
                    owner_sock = _socket.create_connection(("127.0.0.1", int(owner_port)), timeout=5.0)
                    buf = b""
                    while b"\n" not in buf and len(buf) < len(expected_tok) + 16:
                        chunk = owner_sock.recv(64)
                        if not chunk:
                            break
                        buf += chunk
                    if buf == expected_tok:
                        owner_sock.settimeout(None)
                        verified_owner = True
                except OSError:
                    verified_owner = False
            if not verified_owner:
                owner_lost.set()
                _kernel32.TerminateJobObject(hjob, 137)
            else:
                def _watch_owner_sock():
                    try:
                        while not stop_watcher.is_set():
                            data = owner_sock.recv(1)
                            if not data:
                                owner_lost.set()
                                _kernel32.TerminateJobObject(hjob, 137)
                                break
                    except OSError:
                        if not stop_watcher.is_set():
                            owner_lost.set()
                            _kernel32.TerminateJobObject(hjob, 137)

                threading.Thread(target=_watch_owner_sock, daemon=True).start()

        if not owner_lost.is_set():
            if _kernel32.ResumeThread(pi.hThread) == 0xFFFFFFFF:
                err = ctypes.get_last_error()
                _kernel32.TerminateJobObject(hjob, 1)
                _kernel32.WaitForSingleObject(pi.hProcess, 5000)
                raise OSError(err, f"ResumeThread failed (winerror={err})")

        out_chunks: list[bytes] = []
        err_chunks: list[bytes] = []
        live_out = None if capture_output else sys.stdout.buffer
        live_err = None if capture_output else sys.stderr.buffer
        t_out = threading.Thread(
            target=_read_pipe_all,
            args=(h_out_r, out_chunks, live_out),
            kwargs={"capture_output": capture_output, "max_output_bytes": max_output_bytes},
            daemon=True,
        )
        t_err = threading.Thread(
            target=_read_pipe_all,
            args=(h_err_r, err_chunks, live_err),
            kwargs={"capture_output": capture_output, "max_output_bytes": max_output_bytes},
            daemon=True,
        )
        t_out.start()
        t_err.start()

        if watch_stdin_eof:
            def _watch_parent():
                try:
                    while not stop_watcher.is_set():
                        chunk = os.read(0, 64)
                        if not chunk:
                            owner_lost.set()
                            _kernel32.TerminateJobObject(hjob, 137)
                            break
                except OSError:
                    owner_lost.set()
                    _kernel32.TerminateJobObject(hjob, 137)

            threading.Thread(target=_watch_parent, daemon=True).start()

        deadline = None if timeout is None else (time.monotonic() + float(timeout))
        timed_out = False
        while True:
            if owner_lost.is_set():
                break
            if deadline is not None:
                rem_ms = int((deadline - time.monotonic()) * 1000)
                if rem_ms <= 0:
                    timed_out = True
                    break
                slice_ms = min(200, rem_ms)
            else:
                slice_ms = 200
            w = _kernel32.WaitForSingleObject(pi.hProcess, slice_ms)
            if w == _WAIT_OBJECT_0:
                break
            if w != _WAIT_TIMEOUT:
                err = ctypes.get_last_error()
                raise OSError(err, f"WaitForSingleObject failed (winerror={err})")

        stop_watcher.set()
        if timed_out:
            _kernel32.TerminateJobObject(hjob, 124)
            _kernel32.WaitForSingleObject(pi.hProcess, 5000)
            t_out.join(timeout=5)
            t_err.join(timeout=5)
            out_b = b"".join(out_chunks)
            err_b = b"".join(err_chunks)
            raise subprocess.TimeoutExpired(
                cmd, timeout,
                output=out_b.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n") if text else out_b,
                stderr=err_b.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n") if text else err_b,
            )

        exit_code = wintypes.DWORD(1)
        _kernel32.GetExitCodeProcess(pi.hProcess, ctypes.byref(exit_code))
        rc = int(ctypes.c_int32(exit_code.value).value)

        # Terminate any surviving descendants in the job BEFORE waiting for pipe EOF so
        # inherited stdout/stderr writers can never hang the launcher or leak processes.
        _kernel32.TerminateJobObject(hjob, exit_code.value)
        t_out.join(timeout=10)
        t_err.join(timeout=10)

        out_b = b"".join(out_chunks)
        err_b = b"".join(err_chunks)
        if not capture_output:
            out_val = None
            err_val = None
        elif text:
            out_val = out_b.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n")
            err_val = err_b.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n")
        else:
            out_val = out_b
            err_val = err_b

        if check and rc != 0:
            raise subprocess.CalledProcessError(rc, cmd, output=out_val, stderr=err_val)
        return subprocess.CompletedProcess(cmd, rc, out_val, err_val)

    except BaseException:
        stop_watcher.set()
        if hjob and child_created:
            _kernel32.TerminateJobObject(hjob, 1)
            _kernel32.WaitForSingleObject(pi.hProcess, 5000)
        if h_out_r and t_out is not None and t_out.is_alive():
            _kernel32.CancelIoEx(h_out_r, None)
            t_out.join(timeout=5)
        if h_err_r and t_err is not None and t_err.is_alive():
            _kernel32.CancelIoEx(h_err_r, None)
            t_err.join(timeout=5)
        raise
    finally:
        stop_watcher.set()
        if owner_sock is not None:
            try:
                owner_sock.close()
            except OSError:
                pass
        if attr_init and attr_buf is not None:
            _kernel32.DeleteProcThreadAttributeList(attr_buf)
        # Never close pipe read handles while a reader thread is still executing ReadFile on them.
        if h_out_r and (t_out is None or not t_out.is_alive()):
            _kernel32.CloseHandle(h_out_r)
        if h_err_r and (t_err is None or not t_err.is_alive()):
            _kernel32.CloseHandle(h_err_r)
        for h in (h_in, h_out_w, h_err_w, pi.hThread, pi.hProcess, hjob):
            if h:
                _kernel32.CloseHandle(h)
        if hdesk:
            _user32.CloseDesktop(hdesk)
        if temp_stdin_path is not None:
            try:
                os.unlink(temp_stdin_path)
            except FileNotFoundError:
                pass


def _run_windows_private(cmd: list[str], **kwargs) -> subprocess.CompletedProcess:
    return _run_windows_job(cmd, use_private_desktop=True, **kwargs)


_VERIFIED_WIN_PY: dict[tuple[str, ...], bool] = {}


def _probe_windows_python(candidate: list[str]) -> bool:
    key = tuple(candidate)
    cached = _VERIFIED_WIN_PY.get(key)
    if cached is not None:
        return cached
    probe_code = (
        "import os, sys; "
        "ok = (os.name == 'nt' and sys.version_info >= (3, 10)); "
        "print('IMPOSSIBLE_WIN_PY_OK' if ok else 'IMPOSSIBLE_WIN_PY_BAD'); "
        "raise SystemExit(0 if ok else 2)"
    )
    try:
        r = subprocess.run(
            [*candidate, "-c", probe_code],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=15,
            check=False,
        )
        ok = (r.returncode == 0 and "IMPOSSIBLE_WIN_PY_OK" in (r.stdout or ""))
    except OSError:
        ok = False
    _VERIFIED_WIN_PY[key] = ok
    return ok


def find_windows_python(env: dict[str, str] | None = None, *, validate: bool = True) -> list[str]:
    """Locate a Windows Python 3.10+ launcher from WSL or Windows without hardcoded user paths.

    Precedence: WINDOWS_PYTHON env var -> python.exe on PATH -> py.exe -3 on PATH ->
    /mnt/c/Windows/py.exe -3 on WSL. Raises FileNotFoundError when none is available or
    when a configured interpreter is missing or older than Python 3.10.
    """
    src_env = os.environ if env is None else env
    configured = (src_env.get("WINDOWS_PYTHON") or "").strip()
    if configured:
        cand = [configured]
        if validate and not _probe_windows_python(cand):
            raise FileNotFoundError(
                f"configured WINDOWS_PYTHON is not a runnable Python 3.10+ interpreter: {configured!r}"
            )
        return cand
    if os.name == "nt":
        return [sys.executable]
    candidates: list[list[str]] = []
    py = shutil.which("python.exe")
    if py:
        candidates.append([py])
    py_launcher = shutil.which("py.exe")
    if py_launcher:
        candidates.append([py_launcher, "-3"])
    fallback = Path("/mnt/c/Windows/py.exe")
    if fallback.is_file():
        candidates.append([str(fallback), "-3"])
    for cand in candidates:
        if not validate or _probe_windows_python(cand):
            return cand
    raise FileNotFoundError(
        "no runnable Windows Python 3.10+ interpreter found (set WINDOWS_PYTHON or put python.exe/py.exe on PATH)"
    )


def _drain_stream_bounded(stream, dest: list, max_bytes: int | None, text: bool) -> None:
    """Drain stream until EOF, retaining at most max_bytes UTF-8/raw bytes to prevent OOM."""
    kept = 0
    chunk_size = 65536
    try:
        while True:
            chunk = stream.read(chunk_size)
            if not chunk:
                break
            if max_bytes is None:
                dest.append(chunk)
            elif kept < max_bytes:
                rem = max_bytes - kept
                if isinstance(chunk, str):
                    raw = chunk.encode("utf-8")
                    if len(raw) <= rem:
                        dest.append(chunk)
                        kept += len(raw)
                    else:
                        # Trim to complete UTF-8 scalar boundary within rem bytes.
                        sliced = raw[:rem]
                        piece = sliced.decode("utf-8", errors="ignore")
                        dest.append(piece)
                        kept += len(piece.encode("utf-8"))
                else:
                    piece = chunk[:rem]
                    dest.append(piece)
                    kept += len(piece)
    finally:
        try:
            stream.close()
        except OSError:
            pass


def _make_linux_pgid_preexec(pgid_fd: int | None):
    parent_pid = os.getpid()

    def _preexec():
        os.setsid()
        signal.pthread_sigmask(signal.SIG_UNBLOCK, {signal.SIGTERM})
        if pgid_fd is not None:
            try:
                os.write(pgid_fd, f"{os.getpid()}\n".encode("ascii"))
            except OSError as exc:
                if exc.errno not in (errno.EBADF, errno.EPIPE):
                    raise
            try:
                os.close(pgid_fd)
            except OSError as exc:
                if exc.errno != errno.EBADF:
                    raise
        try:
            libc = ctypes.CDLL("libc.so.6")
            libc.prctl(1, signal.SIGKILL, 0, 0, 0)
        except OSError:
            pass
        if os.getppid() != parent_pid:
            os._exit(128 + signal.SIGKILL)

    return _preexec


def _read_pgid_fd() -> int | None:
    pgid_fd_str = os.environ.get("IMPOSSIBLE_TREE_PGID_FD")
    if not pgid_fd_str:
        return None
    try:
        cand = int(pgid_fd_str)
        return cand if cand > 2 else None
    except ValueError:
        return None


def _run_linux_pgid_exec(parent_pid: int, status_fd: int, cmd: list[str]) -> int:
    """Supervise cmd in its own session with zero PID-registration race and lossless status/error transport."""
    child_pgid = [0]

    def _write_status(payload: dict) -> None:
        if status_fd >= 0:
            try:
                os.write(status_fd, json.dumps(payload).encode("utf-8"))
            except OSError:
                pass
            try:
                os.close(status_fd)
            except OSError:
                pass

    def _kill_child_tree() -> None:
        pgid = child_pgid[0]
        if pgid > 0:
            try:
                os.killpg(pgid, signal.SIGKILL)
            except OSError:
                pass

    def _on_term(*_args) -> None:
        _kill_child_tree()
        os._exit(128 + signal.SIGTERM)

    signal.signal(signal.SIGTERM, _on_term)
    try:
        libc = ctypes.CDLL("libc.so.6")
        libc.prctl(1, signal.SIGTERM, 0, 0, 0)
    except OSError:
        pass
    if os.getppid() != parent_pid:
        return 125

    pgid_fd = _read_pgid_fd()
    child_kw: dict = {"preexec_fn": _make_linux_pgid_preexec(pgid_fd), "close_fds": True}
    if pgid_fd is not None:
        child_kw["pass_fds"] = (pgid_fd,)

    # Block SIGTERM across Popen + child_pgid assignment so parent death at any nanosecond
    # delivers SIGTERM only after child_pgid[0] is recorded.
    signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
    try:
        try:
            child = subprocess.Popen(cmd, **child_kw)
        except OSError as exc:
            fname = exc.filename
            if isinstance(fname, str) and len(fname) > 512:
                fname = fname[:512] + "..."
            elif isinstance(fname, bytes) and len(fname) > 512:
                fname = fname[:512].decode("utf-8", errors="replace") + "..."
            smsg = (exc.strerror or str(exc))[:512]
            _write_status({"errno": exc.errno, "strerror": smsg, "filename": fname})
            return 126
        child_pgid[0] = child.pid
    finally:
        signal.pthread_sigmask(signal.SIG_UNBLOCK, {signal.SIGTERM})

    if os.getppid() != parent_pid:
        _kill_child_tree()
        return 125
    try:
        rc = child.wait()
        _write_status({"rc": rc})
        return 0
    finally:
        _kill_child_tree()
        try:
            child.wait(timeout=5)
        except subprocess.TimeoutExpired:
            pass


def _run_direct_kill_tree_linux(
    cmd: list[str],
    *,
    cwd: str | Path | None = None,
    env: dict[str, str] | None = None,
    timeout: float | None = 180,
    stdin=subprocess.DEVNULL,
    input_val=None,
    capture_output: bool = False,
    text: bool = False,
    check: bool = False,
    max_output_bytes: int | None = None,
) -> subprocess.CompletedProcess:
    status_r, status_w = os.pipe()
    sup_cmd = [
        sys.executable,
        str(Path(__file__).resolve()),
        "--_linux-pgid-exec",
        str(os.getpid()),
        str(status_w),
        "--",
        *cmd,
    ]
    kw: dict = {
        "cwd": cwd,
        "env": env,
        "stdin": subprocess.PIPE if input_val is not None else stdin,
        "text": text,
        "start_new_session": True,
    }
    if capture_output:
        kw["stdout"] = subprocess.PIPE
        kw["stderr"] = subprocess.PIPE
    pgid_fd = _read_pgid_fd()
    pass_fds = [status_w]
    if pgid_fd is not None:
        pass_fds.append(pgid_fd)
    kw["pass_fds"] = tuple(pass_fds)

    try:
        proc = subprocess.Popen(sup_cmd, **kw)
    except BaseException:
        os.close(status_r)
        raise
    finally:
        os.close(status_w)
    out_chunks: list = []
    err_chunks: list = []
    threads: list[threading.Thread] = []
    status_raw = b""
    try:
        if capture_output:
            t1 = threading.Thread(
                target=_drain_stream_bounded,
                args=(proc.stdout, out_chunks, max_output_bytes, text),
                daemon=True,
            )
            t2 = threading.Thread(
                target=_drain_stream_bounded,
                args=(proc.stderr, err_chunks, max_output_bytes, text),
                daemon=True,
            )
            t1.start()
            t2.start()
            threads = [t1, t2]
        if input_val is not None and proc.stdin is not None:
            def _feed_stdin():
                try:
                    proc.stdin.write(input_val)
                except OSError:
                    pass
                finally:
                    try:
                        proc.stdin.close()
                    except OSError:
                        pass
            t_in = threading.Thread(target=_feed_stdin, daemon=True)
            t_in.start()
            threads.append(t_in)
        proc.wait(timeout=timeout)
    finally:
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=3)
            except (OSError, subprocess.TimeoutExpired):
                pass
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except OSError as exc:
            if exc.errno != errno.ESRCH:
                raise
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        for t in threads:
            t.join(timeout=5)
        try:
            chunks = []
            while True:
                part = os.read(status_r, 4096)
                if not part:
                    break
                chunks.append(part)
            status_raw = b"".join(chunks)
        finally:
            os.close(status_r)
    rc = proc.returncode
    if status_raw:
        info = json.loads(status_raw.decode("utf-8"))
        if "errno" in info:
            raise OSError(info["errno"], info.get("strerror", "exec failed"), info.get("filename"))
        if "rc" in info:
            rc = int(info["rc"])
    out = ("".join(out_chunks) if text else b"".join(out_chunks)) if capture_output else None
    err = ("".join(err_chunks) if text else b"".join(err_chunks)) if capture_output else None
    if check and rc != 0:
        raise subprocess.CalledProcessError(rc, cmd, output=out, stderr=err)
    return subprocess.CompletedProcess(cmd, rc, out, err)


def _run_wsl_windows(
    cmd: list[str],
    *,
    cwd: str | Path | None = None,
    env: dict[str, str] | None = None,
    timeout: float | None = 180,
    input_bytes: bytes | None = None,
    capture_output: bool = False,
    text: bool = False,
    check: bool = False,
    startupinfo=None,
    force_private: bool = False,
    use_private: bool = True,
    max_output_bytes: int | None = None,
) -> subprocess.CompletedProcess:
    """From WSL, launch a Windows executable via Windows Python inside a Job Object
    (and private desktop unless opted out), with dedicated owner-liveness pipe, timeout marker,
    and exact exit-code transport."""
    win_script = _wsl_to_win(SCRIPT_PATH)
    exe_str = str(cmd[0])
    win_exe = _wsl_to_win(exe_str) if ("/" in exe_str and not _is_windows_path(exe_str)) else exe_str
    win_args = [win_exe, *[str(a) for a in cmd[1:]]]

    temp_stdin_wsl: str | None = None
    timeout_marker_wsl: str | None = None
    exit_code_wsl: str | None = None
    try:
        fd_m, timeout_marker_wsl = tempfile.mkstemp(prefix="im_pd_to_")
        os.close(fd_m)
        os.unlink(timeout_marker_wsl)
        win_timeout_marker = _wsl_to_win(timeout_marker_wsl)

        fd_ec, exit_code_wsl = tempfile.mkstemp(prefix="im_pd_rc_")
        os.close(fd_ec)
        os.unlink(exit_code_wsl)
        win_exit_code = _wsl_to_win(exit_code_wsl)

        child_env = dict(os.environ if env is None else env)
        win_python = find_windows_python(child_env)
        wrapper_cmd = [
            *win_python, "-B", win_script,
            "--watch-stdin-eof",
            "--timeout-marker", win_timeout_marker,
            "--exit-code-file", win_exit_code,
        ]
        if force_private:
            wrapper_cmd.append("--force-private")
        elif not use_private:
            wrapper_cmd.append("--visible")
        if timeout is not None:
            wrapper_cmd.extend(["--timeout", str(float(timeout))])
        if cwd is not None:
            wrapper_cmd.extend(["--cwd", _wsl_to_win(cwd)])
        if input_bytes is not None:
            fd_in, temp_stdin_wsl = tempfile.mkstemp(prefix="im_pd_in_")
            try:
                os.write(fd_in, input_bytes)
            finally:
                os.close(fd_in)
            wrapper_cmd.extend(["--stdin-file", _wsl_to_win(temp_stdin_wsl)])
        if startupinfo is not None and (getattr(startupinfo, "dwFlags", 0) & _STARTF_USESHOWWINDOW):
            wrapper_cmd.extend(["--show-window", str(int(getattr(startupinfo, "wShowWindow", 0)))])
        wrapper_cmd.append("--")
        wrapper_cmd.extend(win_args)

        bridge_keys = [
            k for k in (
                "IMPOSSIBLE_BUILD",
                "IMPOSSIBLE_SDK_DIR",
                "IMPOSSIBLE_DISPLAY",
                "IMPOSSIBLE_VISIBLE_DESKTOP",
                "IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE",
                "IMPOSSIBLE_REQUIRE_MIXED_DPI",
                "IMPOSSIBLE_VISUAL_DUMP",
                "IMPOSSIBLE_VISUAL_DUMP_RUN_ID",
                "PYTHONDONTWRITEBYTECODE",
            )
            if k in child_env
        ]
        if env is not None:
            for k, v in env.items():
                if k in ("WSLENV", "PATH", "Path") or k in bridge_keys:
                    continue
                if os.environ.get(k) != v:
                    bridge_keys.append(k)
        if bridge_keys:
            child_env["WSLENV"] = _merge_wslenv(child_env.get("WSLENV"), bridge_keys)

        kw: dict = {
            "cwd": "/mnt/c/Windows/Temp" if Path("/mnt/c/Windows/Temp").is_dir() else None,
            "env": child_env,
            "stdin": subprocess.PIPE,
            "text": text,
        }
        if capture_output:
            kw["stdout"] = subprocess.PIPE
            kw["stderr"] = subprocess.PIPE
        pgid_fd = _read_pgid_fd()
        if pgid_fd is not None:
            kw["pass_fds"] = (pgid_fd,)
        kw["preexec_fn"] = _make_linux_pgid_preexec(pgid_fd)

        proc = subprocess.Popen(wrapper_cmd, **kw)
        try:
            out_chunks: list = []
            err_chunks: list = []
            threads = []
            if capture_output:
                t1 = threading.Thread(
                    target=_drain_stream_bounded,
                    args=(proc.stdout, out_chunks, max_output_bytes, text),
                    daemon=True,
                )
                t2 = threading.Thread(
                    target=_drain_stream_bounded,
                    args=(proc.stderr, err_chunks, max_output_bytes, text),
                    daemon=True,
                )
                t1.start(); t2.start()
                threads = [t1, t2]

            proc.wait(timeout=None if timeout is None else float(timeout) + 10.0)
            if proc.stdin is not None:
                try:
                    proc.stdin.close()
                except OSError as exc:
                    if exc.errno not in (errno.EBADF, errno.EPIPE):
                        raise
            for t in threads:
                t.join(timeout=10)
            out_val = ("".join(out_chunks) if text else b"".join(out_chunks)) if capture_output else None
            err_val = ("".join(err_chunks) if text else b"".join(err_chunks)) if capture_output else None
            if timeout_marker_wsl and os.path.isfile(timeout_marker_wsl):
                raise subprocess.TimeoutExpired(cmd, timeout, output=out_val, stderr=err_val)
            if not exit_code_wsl or not os.path.isfile(exit_code_wsl):
                raise RuntimeError(
                    f"Windows sidecar exited ({proc.returncode}) without writing exit status transport file"
                )
            try:
                returncode = int(Path(exit_code_wsl).read_text(encoding="utf-8").strip())
            except (OSError, ValueError) as exc:
                raise RuntimeError(f"Windows sidecar wrote invalid exit status transport file: {exc}") from exc
            if check and returncode != 0:
                raise subprocess.CalledProcessError(returncode, cmd, output=out_val, stderr=err_val)
            return subprocess.CompletedProcess(cmd, returncode, out_val, err_val)
        except BaseException:
            if proc.stdin is not None:
                try:
                    proc.stdin.close()
                except OSError as exc:
                    if exc.errno not in (errno.EBADF, errno.EPIPE):
                        raise
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                pass
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except OSError as exc:
                if exc.errno != errno.ESRCH:
                    raise
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass
            raise
    finally:
        for p in (temp_stdin_wsl, timeout_marker_wsl, exit_code_wsl):
            if p is not None:
                try:
                    os.unlink(p)
                except FileNotFoundError:
                    pass


def run(
    cmd: list[str | Path],
    *,
    cwd: str | Path | None = None,
    env: dict[str, str] | None = None,
    timeout: float | None = 180,
    stdin=subprocess.DEVNULL,
    input: bytes | str | None = None,
    capture_output: bool = False,
    text: bool = False,
    check: bool = False,
    startupinfo=None,
    force_private: bool = False,
    max_output_bytes: int | None = None,
) -> subprocess.CompletedProcess:
    """Run cmd, isolating Windows executables on a private desktop inside a Job Object."""
    str_cmd = [str(a) for a in cmd]
    if not str_cmd:
        raise ValueError("cmd must not be empty")
    in_bytes: bytes | None = None
    if input is not None:
        in_bytes = input.encode("utf-8") if isinstance(input, str) else bytes(input)

    if os.name == "nt":
        use_private = should_use_private_desktop(env, force_private=force_private)
        return _run_windows_job(
            str_cmd,
            use_private_desktop=use_private,
            cwd=cwd,
            env=env,
            timeout=timeout,
            input_bytes=in_bytes,
            capture_output=capture_output,
            text=text,
            check=check,
            startupinfo=startupinfo,
            max_output_bytes=max_output_bytes,
        )
    if is_windows_exe(str_cmd[0]) and _is_wsl():
        use_private = should_use_private_desktop(env, force_private=force_private)
        return _run_wsl_windows(
            str_cmd,
            cwd=cwd,
            env=env,
            timeout=timeout,
            input_bytes=in_bytes,
            capture_output=capture_output,
            text=text,
            check=check,
            startupinfo=startupinfo,
            force_private=force_private,
            use_private=use_private,
            max_output_bytes=max_output_bytes,
        )
    return _run_direct_kill_tree_linux(
        str_cmd,
        cwd=cwd,
        env=env,
        timeout=timeout,
        stdin=stdin,
        input_val=input,
        capture_output=capture_output,
        text=text,
        check=check,
        max_output_bytes=max_output_bytes,
    )


def _start_owner_liveness_server() -> tuple[int, str, list]:
    """Bind a local loopback TCP server with a per-launch random identity token.
    The wrapper verifies the token before resuming the child, and when the owner dies
    abruptly (SIGKILL / crash) the OS closes the socket so the wrapper terminates its Job Object."""
    import socket as _socket

    token = uuid.uuid4().hex
    srv = _socket.socket(_socket.AF_INET, _socket.SOCK_STREAM)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    srv.settimeout(10.0)
    port = srv.getsockname()[1]
    held: list = [srv]

    def _accept():
        try:
            conn, _ = srv.accept()
            held.append(conn)
            conn.sendall((token + "\n").encode("ascii"))
        except OSError:
            pass

    threading.Thread(target=_accept, daemon=True).start()
    return port, token, held


def _close_owner_sockets(held: list) -> None:
    for s in list(held):
        try:
            s.close()
        except OSError:
            pass
    held.clear()


def _attach_owner_sockets(proc: subprocess.Popen, held: list) -> None:
    import weakref as _weakref

    proc._im_owner_sockets = held
    orig_wait = proc.wait

    def _wait_and_close(*args, **kwargs):
        rc = orig_wait(*args, **kwargs)
        _close_owner_sockets(held)
        return rc

    proc.wait = _wait_and_close
    _weakref.finalize(proc, _close_owner_sockets, held)


def popen_private_child(executable: str | Path, raw_tail: str) -> subprocess.Popen:
    """Launch a sibling on the driver's private Windows desktop in its existing bounded job.

    Preserve the exact separators and argument tail for command-line translation tests.
    The driver must run under run(..., force_private=True) and reap each child.
    """
    desktop = current_desktop_name()
    active = input_desktop_name()
    if (os.name != "nt" or os.environ.get("IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE") != "1"
            or not desktop or not desktop.startswith("im-test-")
            or desktop != os.environ.get("IMPOSSIBLE_PRIVATE_DESKTOP_NAME")
            or not active or active.casefold() == desktop.casefold()):
        raise RuntimeError("a verified private Windows desktop is required")
    in_job = wintypes.BOOL()
    if not _kernel32.IsProcessInJob(_kernel32.GetCurrentProcess(), None, ctypes.byref(in_job)) or not in_job.value:
        raise RuntimeError("the private desktop driver must be in a Windows job")
    return subprocess.Popen(f'"{executable}"{raw_tail}', executable=str(executable), stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)


def popen(
    cmd: list[str | Path],
    *,
    cwd: str | Path | None = None,
    env: dict[str, str] | None = None,
    stdin=subprocess.DEVNULL,
    stdout=None,
    stderr=None,
    text: bool = False,
    force_private: bool = False,
) -> subprocess.Popen:
    """Start an asynchronous process isolated on a private desktop inside a Windows Job Object.

    Preserves standard subprocess.Popen communication and termination semantics: closing/killing the
    returned Popen object terminates the Windows launcher and its Job Object kills the entire child tree.
    """
    str_cmd = [str(a) for a in cmd]
    if not str_cmd:
        raise ValueError("cmd must not be empty")

    if os.name == "nt":
        use_private = should_use_private_desktop(env, force_private=force_private)
        owner_port, owner_token, held_socks = _start_owner_liveness_server()
        wrapper_cmd = [sys.executable, "-B", str(SCRIPT_PATH)]
        if force_private:
            wrapper_cmd.append("--force-private")
        elif not use_private:
            wrapper_cmd.append("--visible")
        if stdin == subprocess.PIPE:
            wrapper_cmd.append("--passthrough-stdin")
        wrapper_cmd.extend(["--owner-port", str(owner_port), "--owner-token", owner_token])
        if cwd is not None:
            wrapper_cmd.extend(["--cwd", str(cwd)])
        wrapper_cmd.append("--")
        wrapper_cmd.extend(str_cmd)
        flags = subprocess.CREATE_NO_WINDOW | subprocess.CREATE_NEW_PROCESS_GROUP
        proc = subprocess.Popen(
            wrapper_cmd,
            stdin=stdin,
            stdout=stdout,
            stderr=stderr,
            env=env,
            text=text,
            creationflags=flags,
        )
        _attach_owner_sockets(proc, held_socks)
        return proc

    if is_windows_exe(str_cmd[0]) and _is_wsl():
        use_private = should_use_private_desktop(env, force_private=force_private)
        owner_port, owner_token, held_socks = _start_owner_liveness_server()
        win_script = _wsl_to_win(SCRIPT_PATH)
        exe_str = str_cmd[0]
        win_exe = _wsl_to_win(exe_str) if ("/" in exe_str and not _is_windows_path(exe_str)) else exe_str
        win_args = [win_exe, *str_cmd[1:]]
        win_python = find_windows_python(env)
        wrapper_cmd = [*win_python, "-B", win_script]
        if force_private:
            wrapper_cmd.append("--force-private")
        elif not use_private:
            wrapper_cmd.append("--visible")
        if stdin == subprocess.PIPE:
            wrapper_cmd.append("--passthrough-stdin")
        wrapper_cmd.extend(["--owner-port", str(owner_port), "--owner-token", owner_token])
        if cwd is not None:
            wrapper_cmd.extend(["--cwd", _wsl_to_win(cwd)])
        wrapper_cmd.append("--")
        wrapper_cmd.extend(win_args)

        child_env = dict(os.environ if env is None else env)
        bridge_keys = [
            k for k in (
                "IMPOSSIBLE_BUILD",
                "IMPOSSIBLE_SDK_DIR",
                "IMPOSSIBLE_DISPLAY",
                "IMPOSSIBLE_VISIBLE_DESKTOP",
                "IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE",
                "IMPOSSIBLE_REQUIRE_MIXED_DPI",
                "IMPOSSIBLE_VISUAL_DUMP",
                "IMPOSSIBLE_VISUAL_DUMP_RUN_ID",
                "PYTHONDONTWRITEBYTECODE",
            )
            if k in child_env
        ]
        if env is not None:
            for k in env:
                if k not in ("PATH", "WSLENV") and k not in bridge_keys and os.environ.get(k) != env[k]:
                    bridge_keys.append(k)
        if bridge_keys:
            child_env["WSLENV"] = _merge_wslenv(child_env.get("WSLENV"), bridge_keys)

        proc = subprocess.Popen(
            wrapper_cmd,
            cwd="/mnt/c/Windows/Temp" if Path("/mnt/c/Windows/Temp").is_dir() else None,
            env=child_env,
            stdin=stdin,
            stdout=stdout,
            stderr=stderr,
            text=text,
            start_new_session=True,
        )
        _attach_owner_sockets(proc, held_socks)
        pgid_fd_str = os.environ.get("IMPOSSIBLE_TREE_PGID_FD")
        if pgid_fd_str:
            try:
                os.write(int(pgid_fd_str), f"{proc.pid}\n".encode("ascii"))
            except OSError:
                pass
        return proc

    return subprocess.Popen(
        str_cmd,
        cwd=cwd,
        env=env,
        stdin=stdin,
        stdout=stdout,
        stderr=stderr,
        text=text,
        start_new_session=True,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--timeout", type=float, default=None, help="timeout in seconds")
    parser.add_argument("--cwd", type=str, default=None, help="working directory")
    parser.add_argument("--force-private", action="store_true", help="always create a private desktop (even in CI)")
    parser.add_argument("--visible", action="store_true", help="keep the caller's desktop while still containing the child in a Job Object")
    parser.add_argument("--watch-stdin-eof", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--owner-port", type=int, default=None, help=argparse.SUPPRESS)
    parser.add_argument("--owner-token", type=str, default=None, help=argparse.SUPPRESS)
    parser.add_argument("--passthrough-stdin", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--stdin-file", type=str, default=None, help=argparse.SUPPRESS)
    parser.add_argument("--timeout-marker", type=str, default=None, help=argparse.SUPPRESS)
    parser.add_argument("--exit-code-file", type=str, default=None, help=argparse.SUPPRESS)
    parser.add_argument("--show-window", type=int, default=None, help=argparse.SUPPRESS)
    parser.add_argument("cmd", nargs=argparse.REMAINDER, help="command after --")
    args = parser.parse_args(argv)

    cmd = list(args.cmd)
    if cmd and cmd[0] == "--":
        cmd = cmd[1:]
    if not cmd:
        parser.error("command is required after --")

    si = None
    if args.show_window is not None:
        class _SI:
            dwFlags = _STARTF_USESHOWWINDOW
            wShowWindow = args.show_window
        si = _SI()

    try:
        if os.name == "nt":
            if args.visible and not args.force_private:
                use_private = False
            else:
                use_private = should_use_private_desktop(force_private=args.force_private)
            res = _run_windows_job(
                cmd,
                use_private_desktop=use_private,
                cwd=args.cwd,
                timeout=args.timeout,
                stdin_file=args.stdin_file,
                passthrough_stdin=args.passthrough_stdin,
                capture_output=False,
                startupinfo=si,
                watch_stdin_eof=args.watch_stdin_eof,
                owner_port=args.owner_port,
                owner_token=args.owner_token,
            )
            if args.exit_code_file:
                try:
                    Path(args.exit_code_file).write_text(f"{res.returncode}\n", encoding="utf-8")
                except OSError:
                    pass
            return res.returncode
        env = dict(os.environ)
        if args.visible and not args.force_private:
            env["IMPOSSIBLE_VISIBLE_DESKTOP"] = "1"
        res = run(
            cmd,
            cwd=args.cwd,
            env=env,
            timeout=args.timeout,
            capture_output=False,
            startupinfo=si,
            force_private=args.force_private,
        )
        return res.returncode
    except subprocess.TimeoutExpired:
        if args.timeout_marker:
            try:
                Path(args.timeout_marker).write_text("TIMEOUT\n", encoding="utf-8")
            except OSError:
                pass
        return 124
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    if len(sys.argv) >= 6 and sys.argv[1] == "--_linux-pgid-exec" and sys.argv[4] == "--":
        sys.exit(_run_linux_pgid_exec(int(sys.argv[2]), int(sys.argv[3]), sys.argv[5:]))
    sys.exit(main())
