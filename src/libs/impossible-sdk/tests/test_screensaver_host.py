"""Test public host services through an imported executable on a private Windows desktop."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
import uuid

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import build
import check_imports
import private_desktop


class HostProcess(unittest.TestCase):
    @unittest.skipUnless(sys.platform.startswith("linux"), "portable display host runs on Linux")
    def test_portable_host(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "host"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Iinclude",
                            "tests/fixtures/host_public.c", "tests/fixtures/host_fake.c", "-o", str(exe)],
                           cwd=ROOT, check=True)
            private_desktop.run([str(exe)], check=True, timeout=30)

    @unittest.skipUnless(sys.platform.startswith("linux"), "portable process host runs on Linux")
    def test_portable_process_host(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "process"
            subprocess.run(["cc", "-std=c11", "-fshort-wchar", "-Wall", "-Wextra", "-Werror", "-Iinclude",
                            "tests/fixtures/host_process.c", "tests/fixtures/host_process_fake.c", "-o", str(exe)],
                           cwd=ROOT, check=True)
            private_desktop.run([str(exe)], check=True, timeout=30)

    @unittest.skipUnless(os.name == "nt" or private_desktop._is_wsl(), "requires Windows")
    def test_window(self):
        out = Path(os.environ.get("IMPOSSIBLE_BUILD") or ROOT / "build" / ("windows" if os.name == "nt" else "linux"))
        exe = out / "test" / "test-host-window.exe"
        result = private_desktop.run([str(exe)], force_private=True, capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        cmd = private_desktop.find_windows_python() + [
            private_desktop._wsl_to_win(Path(__file__).resolve()), private_desktop._wsl_to_win(exe), "--windows"]
        result = private_desktop.run(cmd, force_private=True, capture_output=True, text=True, timeout=45)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_process(self):
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            (project / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 4.0)
project(HostProcess LANGUAGES C)
include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")
impossible_add_program(HostWindow WINDOW TIER 1 SOURCES "${IMPOSSIBLE_SDK_DIR}/tests/fixtures/host_public.c")
impossible_add_program(HostProcess CONSOLE TIER 0 SOURCES "${IMPOSSIBLE_SDK_DIR}/tests/fixtures/host_process.c")
""", encoding="utf-8")
            out = project / "out"
            build.build(project, out, test=False, definitions={"IMPOSSIBLE_SDK_DIR": ROOT},
                        check_headers=False, targets=["HostProcess", "HostWindow"])
            self.assertEqual(check_imports.problems((out / "HostProcess.exe").read_bytes(), 0), [])
            window = out / "HostWindow.exe"
            self.assertEqual(check_imports.problems(window.read_bytes(), 1), [])
            self.assertIn("user32.dll: CreateWindowExW is not in tier 0", check_imports.problems(window.read_bytes(), 0))
            if os.name == "nt" or private_desktop._is_wsl():
                result = private_desktop.run([str(window)], force_private=True, timeout=30)
                self.assertEqual(result.returncode, 0)
                cmd = private_desktop.find_windows_python() + [
                    private_desktop._wsl_to_win(Path(__file__).resolve()),
                    private_desktop._wsl_to_win(out / "HostProcess.exe")]
                result = private_desktop.run(cmd, force_private=True, capture_output=True, text=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


def check_process(exe, windows):
    """Called in the private desktop job, which bounds this entire process tree."""
    case = unittest.TestCase()

    def launch(tail):
        return private_desktop.popen_private_child(exe, " \t  " + tail)

    def stop(child):
        if child.poll() is None:
            subprocess.run(["taskkill", "/T", "/F", "/PID", str(child.pid)], capture_output=True)
        child.wait()
        child.stdout.close()

    def run(tail, expected):
        child = launch(tail)
        try:
            output = child.communicate(timeout=15)[0]
            case.assertEqual(child.returncode, expected, tail[:50])
            return output
        finally:
            stop(child)

    if windows:
        import ctypes
        from ctypes import wintypes
        user = ctypes.windll.user32
        user.GetWindow.restype = user.GetParent.restype = wintypes.HWND

        def size(hwnd):
            rect = wintypes.RECT()
            case.assertTrue(user.GetClientRect(wintypes.HWND(hwnd), ctypes.byref(rect)))
            return rect.right, rect.bottom

        children = []

        def open_window(args):
            child = launch(args)
            children.append(child)
            return int(child.stdout.readline())

        try:
            parent = open_window("--parent")
            preview = open_window(f"--preview {parent}")
            owned = open_window(f"--owned {parent}")
            case.assertEqual(user.GetParent(wintypes.HWND(preview)), parent)
            case.assertEqual(user.GetWindow(wintypes.HWND(owned), 4), parent)  # GW_OWNER
            case.assertEqual(size(preview), size(parent))
            case.assertTrue(user.SetWindowPos(wintypes.HWND(parent), None, 0, 0, 390, 260, 0x16))
            deadline = time.monotonic() + 0.2
            while size(preview) != size(parent) and time.monotonic() < deadline:
                time.sleep(0.005)
            case.assertEqual(size(preview), size(parent))
            case.assertTrue(user.PostMessageW(wintypes.HWND(parent), 0x10, 0, 0))  # WM_CLOSE
            deadline = time.monotonic() + 0.2
            while user.IsWindow(wintypes.HWND(preview)) and time.monotonic() < deadline:
                time.sleep(0.005)
            case.assertFalse(user.IsWindow(wintypes.HWND(preview)), "preview outlived its parent by 200 ms")
            for child in children:
                case.assertEqual(child.wait(timeout=5), 0)
            case.assertFalse(user.IsWindow(wintypes.HWND(preview)))
            case.assertFalse(user.IsWindow(wintypes.HWND(owned)))
        finally:
            for child in children:
                stop(child)
        return

    for tail in ("", '/p 123\t "', '""  /c:0 ', '雪 🐟 "two words"', 'a\\\\b\\"c\t', "x" * 12000):
        case.assertEqual(run(tail, 0), tail.encode("utf-16-be").hex().encode("ascii"))
    for name in ("", "bad\\name", "x" * 240):
        run("--check " + name, 11)
    # Mutexes and events share the Windows named-object namespace.
    import ctypes
    from ctypes import wintypes
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateMutexW.restype = wintypes.HANDLE
    name = uuid.uuid4().hex
    mutex = kernel.CreateMutexW(None, False, "Local\\Impossible." + name)
    case.assertTrue(mutex)
    try:
        run("--check " + name, 11)
    finally:
        case.assertTrue(kernel.CloseHandle(wintypes.HANDLE(mutex)))
    run("--check " + name, 0)
    children = []
    try:
        for _ in range(3):
            children.append(launch("--claim " + name))
        winners = [child for child in children if child.stdout.readline() == b"held\n"]
        case.assertEqual(len(winners), 1)
        for child in children:
            if child not in winners:
                case.assertEqual(child.wait(timeout=5), 10)
        run("--check " + name, 10)
        run("--check " + name + "other", 0)
        case.assertIsNone(winners[0].poll())
    finally:
        for child in children:
            stop(child)
    run("--check " + name, 0)
    run("--check " + name, 0)


if __name__ == "__main__":
    check_process(sys.argv[1], "--windows" in sys.argv)
