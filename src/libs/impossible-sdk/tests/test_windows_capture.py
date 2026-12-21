"""Tests for tools/windows_capture.py (D08 T01 section 14)."""
from __future__ import annotations

import json
import math
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

SDK = Path(__file__).resolve().parents[1]
TOOLS = SDK / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import private_desktop
import windows_capture


def _pid_alive_posix(pid: int) -> bool:
    if pid <= 0:
        return False
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def _wait_pid_dead_posix(pid: int, timeout: float = 3.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not _pid_alive_posix(pid):
            return True
        time.sleep(0.05)
    return not _pid_alive_posix(pid)


def _win_pid_alive(win_python: list[str], pid: int) -> bool:
    code = (
        "import ctypes, sys\n"
        "k = ctypes.WinDLL('kernel32', use_last_error=True)\n"
        "h = k.OpenProcess(0x1000, False, int(sys.argv[1]))\n"
        "if not h:\n"
        "    err = ctypes.get_last_error()\n"
        "    sys.exit(1 if err == 87 else 2)\n"
        "ec = ctypes.c_ulong(0)\n"
        "ok = bool(k.GetExitCodeProcess(h, ctypes.byref(ec)))\n"
        "k.CloseHandle(h)\n"
        "if not ok:\n"
        "    sys.exit(2)\n"
        "sys.exit(0 if ec.value == 259 else 1)\n"
    )
    res = subprocess.run(
        [*win_python, "-c", code, str(pid)],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=15,
    )
    if res.returncode not in (0, 1):
        raise AssertionError(f"_win_pid_alive probe failed rc={res.returncode}: {res.stderr}")
    return res.returncode == 0


def _win_kill_pid(win_python: list[str], pid: int) -> None:
    code = (
        "import ctypes, sys\n"
        "k = ctypes.WinDLL('kernel32', use_last_error=True)\n"
        "h = k.OpenProcess(0x0001, False, int(sys.argv[1]))\n"
        "if h:\n"
        "    k.TerminateProcess(h, 1)\n"
        "    k.CloseHandle(h)\n"
    )
    res = subprocess.run(
        [*win_python, "-c", code, str(pid)],
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        timeout=15,
    )
    if res.returncode != 0:
        raise AssertionError(f"_win_kill_pid probe failed rc={res.returncode}: {res.stderr}")


class WindowsCaptureUnitTests(unittest.TestCase):
    def test_timeout_and_path_validation(self):
        for bad in (0, -1, -0.1, float("nan"), float("inf"), float("-inf"), True, False, "5"):
            with self.assertRaises(ValueError):
                windows_capture.run_windows_capture("dummy.exe", timeout=bad)
            with self.assertRaises(ValueError):
                windows_capture.run_tree(["true"], timeout=bad)
        for bad_path in ("", "   ", "foo\x00bar"):
            with self.assertRaises(ValueError):
                windows_capture.to_windows_path(bad_path)
        with self.assertRaises(ValueError):
            windows_capture.run_tree([])

    def test_to_windows_path_passthrough_and_wsl_conversion(self):
        self.assertEqual(windows_capture.to_windows_path(r"C:\Temp\out dir"), r"C:\Temp\out dir")
        self.assertEqual(windows_capture.to_windows_path(r"\\server\share\out"), r"\\server\share\out")
        if windows_capture.is_wsl():
            with windows_capture.capture_temp_dir(prefix="im-wc-path-") as tmp:
                spaced = tmp / "sub dir with spaces"
                spaced.mkdir()
                nonexistent_leaf = spaced / "not yet created" / "frame.png"
                win_existing = windows_capture.to_windows_path(spaced)
                win_leaf = windows_capture.to_windows_path(nonexistent_leaf)
                self.assertTrue(windows_capture.is_windows_path(win_existing), win_existing)
                self.assertFalse(win_existing.startswith("\\\\wsl"), f"expected local drive path, got {win_existing}")
                self.assertTrue(win_leaf.endswith(r"\not yet created\frame.png"), win_leaf)
                self.assertTrue(win_leaf.startswith(win_existing), f"{win_leaf} vs {win_existing}")

    def test_find_windows_python_precedence_and_missing_error(self):
        # Explicit WINDOWS_PYTHON with spaces takes highest precedence (and is validated as Windows Python 3.10+).
        if os.name == "nt":
            res = windows_capture.find_windows_python({"WINDOWS_PYTHON": sys.executable})
            self.assertEqual(res, [sys.executable])
        else:
            with mock.patch.object(private_desktop, "_probe_windows_python", return_value=True):
                res = windows_capture.find_windows_python({"WINDOWS_PYTHON": "/mnt/c/Program Files/Python312/python.exe"})
                self.assertEqual(res, ["/mnt/c/Program Files/Python312/python.exe"])
        if os.name != "nt":
            with mock.patch.object(shutil, "which", side_effect=lambda name: "/mnt/c/Windows/py.exe" if name == "py.exe" else None), \
                 mock.patch.object(private_desktop, "_probe_windows_python", return_value=True):
                self.assertEqual(windows_capture.find_windows_python({}), ["/mnt/c/Windows/py.exe", "-3"])
            with mock.patch.object(shutil, "which", return_value=None), \
                 mock.patch.object(Path, "is_file", return_value=False):
                with self.assertRaises(FileNotFoundError):
                    windows_capture.find_windows_python({})


@unittest.skipIf(os.name == "nt", "POSIX run_tree process-group tests run on Linux/WSL")
class PosixRunTreeTests(unittest.TestCase):
    def test_normal_exit_and_timeout_kill_grandchildren_and_mutation_catches_leak(self):
        with tempfile.TemporaryDirectory(prefix="im-rt-") as td:
            pid_file = Path(td) / "grandchild.pid"
            # Child spawns a sleeping grandchild and exits 0 immediately.
            spawn_script = (
                "import subprocess, sys, time\n"
                "p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])\n"
                "open(sys.argv[1], 'w').write(str(p.pid))\n"
            )
            res = windows_capture.run_tree(
                [sys.executable, "-c", spawn_script, str(pid_file)],
                timeout=10.0,
                capture_output=True,
                text=True,
            )
            self.assertEqual(res.returncode, 0)
            gc_pid = int(pid_file.read_text(encoding="utf-8").strip())
            self.assertTrue(_wait_pid_dead_posix(gc_pid), f"grandchild {gc_pid} survived normal exit")

            # Timeout must kill both child and grandchild.
            pid_file2 = Path(td) / "grandchild_to.pid"
            timeout_script = (
                "import subprocess, sys, time\n"
                "p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])\n"
                "open(sys.argv[1], 'w').write(str(p.pid))\n"
                "time.sleep(60)\n"
            )
            with self.assertRaises(subprocess.TimeoutExpired):
                windows_capture.run_tree([sys.executable, "-c", timeout_script, str(pid_file2)], timeout=0.6)
            gc_pid2 = int(pid_file2.read_text(encoding="utf-8").strip())
            self.assertTrue(_wait_pid_dead_posix(gc_pid2), f"grandchild {gc_pid2} survived timeout")

            # Planted-fault mutation: disabling os.killpg in the supervisor lets the grandchild survive normal exit.
            pid_file3 = Path(td) / "grandchild_mut.pid"
            with mock.patch.object(private_desktop.os, "killpg", side_effect=lambda *a, **kw: None):
                private_desktop._run_linux_pgid_exec(os.getppid(), -1, [sys.executable, "-c", spawn_script, str(pid_file3)])
            gc_pid3 = int(pid_file3.read_text(encoding="utf-8").strip())
            try:
                self.assertTrue(_pid_alive_posix(gc_pid3), "planted mutation should leave grandchild alive")
            finally:
                try:
                    os.kill(gc_pid3, signal.SIGKILL)
                except ProcessLookupError:
                    pass

    def test_abrupt_parent_sigkill_kills_descendant_via_pdeathsig(self):
        with tempfile.TemporaryDirectory(prefix="im-rt-sigkill-") as td:
            child_pid_file = Path(td) / "child.pid"
            child_code = f"import os, time; open({str(child_pid_file)!r}, 'w').write(str(os.getpid())); time.sleep(60)"
            runner_code = (
                f"import sys; sys.path.insert(0, {str(TOOLS)!r}); import windows_capture\n"
                f"windows_capture.run_tree([sys.executable, '-c', {child_code!r}], timeout=30.0)\n"
            )
            parent = subprocess.Popen([sys.executable, "-c", runner_code], stdin=subprocess.DEVNULL)
            try:
                deadline = time.monotonic() + 5.0
                while time.monotonic() < deadline and (not child_pid_file.is_file() or not child_pid_file.read_text().strip()):
                    time.sleep(0.05)
                self.assertTrue(child_pid_file.is_file(), "child never wrote pid")
                child_pid = int(child_pid_file.read_text(encoding="utf-8").strip())
                self.assertTrue(_pid_alive_posix(child_pid))
                os.kill(parent.pid, signal.SIGKILL)
                parent.wait(timeout=5)
                self.assertTrue(_wait_pid_dead_posix(child_pid), f"child {child_pid} survived parent SIGKILL")
            finally:
                try:
                    os.kill(parent.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass

    def test_bounded_stderr_flood_capped_cleanly(self):
        flood_script = "import sys; chunk = b'E' * 65536\nfor _ in range(32): sys.stderr.buffer.write(chunk)\nsys.stderr.buffer.flush()\n"
        res = windows_capture.run_tree(
            [sys.executable, "-c", flood_script],
            timeout=10.0,
            capture_output=True,
            text=False,
            max_output_bytes=4096,
        )
        self.assertEqual(res.returncode, 0)
        self.assertEqual(len(res.stderr), 4096)
        self.assertEqual(res.stderr, b"E" * 4096)

    def test_posix_abrupt_sigkill_runner_kills_grandchild(self):
        with tempfile.TemporaryDirectory(prefix="im_wc_sigkill_") as td:
            pid_file = Path(td) / "gc.pid"
            child_code = (
                "import pathlib, subprocess, sys, time\n"
                "gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])\n"
                "pathlib.Path(sys.argv[1]).write_text(str(gc.pid), encoding='utf-8')\n"
                "time.sleep(60)\n"
            )
            runner_code = (
                f"import sys; sys.path.insert(0, {str(TOOLS)!r}); import windows_capture\n"
                f"windows_capture.run_tree([sys.executable, '-c', {child_code!r}, {str(pid_file)!r}], timeout=30)\n"
            )
            runner = subprocess.Popen(
                [sys.executable, "-c", runner_code],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
            gc_pid = 0
            try:
                deadline = time.monotonic() + 8.0
                while time.monotonic() < deadline and (not pid_file.is_file() or not pid_file.read_text(encoding="utf-8").strip()):
                    time.sleep(0.05)
                self.assertTrue(pid_file.is_file(), "grandchild PID file was not created")
                gc_pid = int(pid_file.read_text(encoding="utf-8").strip())
                self.assertTrue(_pid_alive_posix(gc_pid), f"grandchild {gc_pid} not alive before runner killpg")
                os.killpg(runner.pid, signal.SIGKILL)
                runner.wait(timeout=5)
                self.assertTrue(_wait_pid_dead_posix(gc_pid, timeout=4.0), f"grandchild {gc_pid} survived runner killpg")
            finally:
                if runner.poll() is None:
                    runner.kill()
                    runner.wait(timeout=5)
                if gc_pid and _pid_alive_posix(gc_pid):
                    try:
                        os.kill(gc_pid, signal.SIGKILL)
                    except ProcessLookupError:
                        pass

    def test_blocking_stdin_respects_posix_timeout(self):
        t0 = time.monotonic()
        with self.assertRaises(subprocess.TimeoutExpired):
            private_desktop.run(
                [sys.executable, "-c", "import time; time.sleep(30)"],
                input=b"X" * (2 * 1024 * 1024),
                timeout=0.5,
                capture_output=True,
                force_private=False,
            )
        self.assertLess(time.monotonic() - t0, 5.0, "blocking stdin write defeated POSIX timeout")

    def test_multibyte_utf8_text_capture_respects_byte_limit(self):
        import io
        dest: list = []
        private_desktop._drain_stream_bounded(io.StringIO("é" * 50), dest, 10, True)
        joined = "".join(dest)
        self.assertLessEqual(len(joined.encode("utf-8")), 10)
        self.assertEqual(joined, "é" * 5)

    def test_posix_signal_exit_status_and_launch_error_preserved(self):
        r_sig = windows_capture.run_tree(["/bin/sh", "-c", "kill -TERM $$"], check=False, capture_output=True)
        self.assertEqual(r_sig.returncode, -signal.SIGTERM)
        r_241 = windows_capture.run_tree(["/bin/sh", "-c", "exit 241"], check=False, capture_output=True)
        self.assertEqual(r_241.returncode, 241)
        with self.assertRaises(FileNotFoundError):
            windows_capture.run_tree(["/no/such/impossible/command"], check=False, capture_output=True)
        # Missing cwd must not leak status_r file descriptors across repeated failed launches.
        if Path("/proc/self/fd").is_dir():
            fd_before = len(os.listdir("/proc/self/fd"))
            for _ in range(4):
                with self.assertRaises(FileNotFoundError):
                    windows_capture.run_tree(["/bin/true"], cwd="/no/such/impossible/cwd", check=False, capture_output=True)
            self.assertEqual(len(os.listdir("/proc/self/fd")), fd_before, "failed run_tree leaked file descriptors")
        # Oversized invalid path must raise OSError cleanly without deadlocking the status pipe.
        with self.assertRaises(OSError):
            windows_capture.run_tree(["/" + "a" * 100000], timeout=3.0, check=False, capture_output=True)


@unittest.skipUnless(os.name == "nt" or windows_capture.is_wsl(), "Windows execution tests run on Windows and WSL")
class WindowsCaptureExecutionTests(unittest.TestCase):
    def test_exact_exit_codes_private_desktop_env_isolation_and_output_capture(self):
        win_py = windows_capture.find_windows_python()
        prog = win_py[0]
        prefix_args = win_py[1:]

        # 1. Exact exit codes 0, 124 (not TimeoutExpired!), 125, and 256 (no WSL 256->0 truncation!).
        for expected_rc in (0, 124, 125, 256):
            res = windows_capture.run_windows_capture(
                prog,
                [*prefix_args, "-c", f"import sys; sys.exit({expected_rc})"],
                timeout=20.0,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, expected_rc, f"expected exact exit code {expected_rc}, got {res.returncode}")

        # 2. Private desktop identity + explicit env override isolation + real output file in capture_temp_dir().
        with windows_capture.capture_temp_dir(prefix="im-wc-exec-") as out_dir:
            extra_file = out_dir / "nested" / "extra.txt"
            probe_code = (
                "import ctypes, json, os, pathlib, sys\n"
                "u = ctypes.WinDLL('user32', use_last_error=True)\n"
                "k = ctypes.WinDLL('kernel32', use_last_error=True)\n"
                "hd = u.GetThreadDesktop(k.GetCurrentThreadId())\n"
                "buf = ctypes.create_unicode_buffer(256)\n"
                "need = ctypes.c_ulong(0)\n"
                "u.GetUserObjectInformationW(hd, 2, buf, ctypes.sizeof(buf), ctypes.byref(need))\n"
                "out = pathlib.Path(sys.argv[sys.argv.index('--out') + 1])\n"
                "ext = pathlib.Path(sys.argv[sys.argv.index('--extra') + 1])\n"
                "ext.parent.mkdir(parents=True, exist_ok=True)\n"
                "ext.write_text('extra-ok', encoding='utf-8')\n"
                "(out / 'layout.json').write_text(json.dumps({\n"
                "  'desktop': buf.value,\n"
                "  'token': os.environ.get('IM_CAPTURE_TEST_TOKEN', ''),\n"
                "  'secret': os.environ.get('IM_CAPTURE_HOST_ONLY_SECRET', ''),\n"
                "}), encoding='utf-8')\n"
            )
            with mock.patch.dict(os.environ, {"IM_CAPTURE_HOST_ONLY_SECRET": "do-not-leak"}):
                env = dict(os.environ)
                env["IM_CAPTURE_TEST_TOKEN"] = "hello-capture"
                res = windows_capture.run_windows_capture(
                    prog,
                    [*prefix_args, "-c", probe_code, "--extra", extra_file],
                    out_dir=out_dir,
                    path_flags=("--extra",),
                    env=env,
                    timeout=30.0,
                    force_private=True,
                    capture_output=True,
                    text=True,
                )
            self.assertEqual(res.returncode, 0, res.stderr)
            payload = json.loads((out_dir / "layout.json").read_text(encoding="utf-8"))
            self.assertTrue(payload["desktop"].startswith("im-test-"), payload)
            self.assertEqual(payload["token"], "hello-capture")
            if windows_capture.is_wsl():
                self.assertEqual(payload["secret"], "", "unrelated host env var leaked across WSL")
            self.assertEqual(extra_file.read_text(encoding="utf-8"), "extra-ok")

    def test_windows_timeout_kills_grandchild_and_uncontained_mutation_detects_survivor(self):
        win_py = windows_capture.find_windows_python()
        prog = win_py[0]
        prefix_args = win_py[1:]
        with windows_capture.capture_temp_dir(prefix="im-wc-gc-") as out_dir:
            pid_file = out_dir / "win_gc.pid"
            spawn_code = (
                "import pathlib, subprocess, sys, time\n"
                "p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'], creationflags=0x08000000)\n"
                "pathlib.Path(sys.argv[1]).write_text(str(p.pid), encoding='utf-8')\n"
                "time.sleep(60)\n"
            )
            win_pid_file = windows_capture.to_windows_path(pid_file)
            with self.assertRaises(subprocess.TimeoutExpired):
                windows_capture.run_windows_capture(
                    prog,
                    [*prefix_args, "-c", spawn_code, win_pid_file],
                    timeout=1.5,
                    capture_output=True,
                    text=True,
                )
            self.assertTrue(pid_file.is_file(), "Windows child did not spawn grandchild before timeout")
            gc_pid = int(pid_file.read_text(encoding="utf-8").strip())
            deadline = time.monotonic() + 4.0
            alive = True
            while time.monotonic() < deadline:
                alive = _win_pid_alive(win_py, gc_pid)
                if not alive:
                    break
                time.sleep(0.1)
            self.assertFalse(alive, f"Windows grandchild {gc_pid} survived timeout teardown")

            # Planted-fault mutation: inside Windows without a Job Object, killing only the direct child leaves grandchild alive.
            mut_check_code = (
                "import ctypes, pathlib, subprocess, sys, time\n"
                "pid_file = pathlib.Path(sys.argv[1])\n"
                "spawn = (\n"
                "  'import pathlib, subprocess, sys, time; '\n"
                "  'p = subprocess.Popen([sys.executable, \"-c\", \"import time; time.sleep(60)\"], creationflags=0x08000000); '\n"
                "  'pathlib.Path(sys.argv[1]).write_text(str(p.pid), encoding=\"utf-8\"); '\n"
                "  'time.sleep(60)'\n"
                ")\n"
                "k = ctypes.WinDLL('kernel32', use_last_error=True)\n"
                "parent = subprocess.Popen([sys.executable, '-c', spawn, str(pid_file)], creationflags=0x08000000)\n"
                "gc_pid = 0\n"
                "try:\n"
                "  deadline = time.monotonic() + 5.0\n"
                "  while time.monotonic() < deadline and (not pid_file.is_file() or not pid_file.read_text().strip()):\n"
                "    time.sleep(0.05)\n"
                "  gc_pid = int(pid_file.read_text(encoding='utf-8').strip())\n"
                "  parent.kill()\n"
                "  parent.wait(timeout=5)\n"
                "  h = k.OpenProcess(0x1000, False, gc_pid)\n"
                "  ec = ctypes.c_ulong(0)\n"
                "  alive = bool(h and k.GetExitCodeProcess(h, ctypes.byref(ec)) and ec.value == 259)\n"
                "  if h: k.CloseHandle(h)\n"
                "  sys.exit(0 if alive else 3)\n"
                "finally:\n"
                "  if gc_pid:\n"
                "    hk = k.OpenProcess(0x0001, False, gc_pid)\n"
                "    if hk: k.TerminateProcess(hk, 1); k.CloseHandle(hk)\n"
            )
            mut_pid_file = out_dir / "win_gc_mut.pid"
            res_mut = subprocess.run(
                [*win_py, "-c", mut_check_code, windows_capture.to_windows_path(mut_pid_file)],
                stdin=subprocess.DEVNULL,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(res_mut.returncode, 0, f"uncontained direct kill should leave grandchild alive: rc={res_mut.returncode} {res_mut.stderr}")

    def test_cli_exit_codes_and_timeout_lossless(self):
        if not windows_capture.is_wsl() and os.name != "nt":
            self.skipTest("Windows CLI exit-code test requires WSL or Windows")
        win_py = windows_capture.find_windows_python()
        prog, prefix_args = win_py[0], win_py[1:]
        with windows_capture.capture_temp_dir(prefix="im_wc_cli_") as out_dir:
            for code, expected_cli in [(124, 124), (125, 125), (256, 1)]:
                ec_file = out_dir / f"ec_{code}.txt"
                rc = windows_capture.main([
                    "--timeout", "15",
                    "--exit-code-file", str(ec_file),
                    "--",
                    prog, *prefix_args, "-c", f"import sys; sys.exit({code})",
                ])
                self.assertEqual(rc, expected_cli, f"CLI exit mismatch for child code {code}")
                self.assertEqual(int(ec_file.read_text(encoding="utf-8").strip()), code)
            reused_ec = out_dir / "ec_124.txt"
            self.assertTrue(reused_ec.is_file())
            rc_to = windows_capture.main([
                "--timeout", "0.8",
                "--exit-code-file", str(reused_ec),
                "--",
                prog, *prefix_args, "-c", "import time; time.sleep(10)",
            ])
            self.assertEqual(rc_to, 124)
            self.assertFalse(reused_ec.exists(), "stale --exit-code-file survived genuine timeout")

    def test_find_windows_python_rejects_unsuitable_or_missing(self):
        with self.assertRaises(FileNotFoundError):
            windows_capture.find_windows_python({"WINDOWS_PYTHON": "/nonexistent/impossible/python.exe"})
        if os.name != "nt":
            # Must reject Linux python3 and non-Python /bin/true that exit 0 without Windows marker.
            with self.assertRaises(FileNotFoundError):
                windows_capture.find_windows_python({"WINDOWS_PYTHON": sys.executable})
            true_bin = shutil.which("true")
            if true_bin:
                with self.assertRaises(FileNotFoundError):
                    windows_capture.find_windows_python({"WINDOWS_PYTHON": true_bin})
            with tempfile.TemporaryDirectory(prefix="im_wc_badpy_") as td:
                fake = Path(td) / "fake_py.sh"
                fake.write_text("#!/bin/sh\nexit 2\n", encoding="utf-8")
                fake.chmod(0o755)
                with self.assertRaises(FileNotFoundError):
                    windows_capture.find_windows_python({"WINDOWS_PYTHON": str(fake)})


if __name__ == "__main__":
    unittest.main()
