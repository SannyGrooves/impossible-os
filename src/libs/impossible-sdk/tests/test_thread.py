"""Base's public thread interface, include/impossible/thread.h (D07 T01 §17).

The fixture tests/fixtures/thread_test.c runs every case through the public interface. On Linux it runs natively
under ThreadSanitizer against src/thread.c's POSIX backend (this service's fake), with and without the fault and
clock hooks; on Windows it runs against the built ImpossibleSDK. A planted no-op im_mutex_unlock must stall or fail
the fixture: the harness stops the whole process group at a watchdog and names the step that stalled.
"""
import os
import platform
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / ("windows" if os.name == "nt" else "linux")))
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap

LLVM = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")) / "bin"
EXE = ".exe" if os.name == "nt" else ""
FIXTURE = ROOT / "tests/fixtures/thread_test.c"
HEADER = ROOT / "include/impossible/thread.h"
WATCHDOG_SECONDS = 60


def run_with_watchdog(cmd, timeout=WATCHDOG_SECONDS):
    """Runs `cmd` in its own process group and returns (returncode or None on timeout, stdout, stderr). On timeout
    the whole group is killed, so no thread or child outlives the test."""
    import private_desktop
    if cmd and private_desktop._is_windows_exe(cmd[0]):
        try:
            res = private_desktop.run(cmd, timeout=timeout, capture_output=True, text=True)
            return res.returncode, res.stdout or "", res.stderr or ""
        except subprocess.TimeoutExpired as exc:
            return None, exc.output or "", exc.stderr or ""
    if os.name == "nt":
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                creationflags=subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW)
    else:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, start_new_session=True)
    try:
        out, err = proc.communicate(timeout=timeout)
        return proc.returncode, out, err
    except subprocess.TimeoutExpired:
        if os.name == "nt":
            subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)], capture_output=True, timeout=30, check=False)
        else:
            os.killpg(proc.pid, signal.SIGKILL)
        out, err = proc.communicate()
        return None, out, err


def last_step(out):
    steps = re.findall(r"^step: (\S+)$", out, re.MULTILINE)
    return steps[-1] if steps else "<none>"


def can_run_windows_programs():
    return os.name == "nt" or "microsoft" in platform.release().lower()


def public_functions():
    return sorted(set(re.findall(r"\b(im_[a-z0-9_]+)\s*\(", re.sub(r"/\*.*?\*/", "", HEADER.read_text(encoding="utf-8"), flags=re.S))))


@unittest.skipUnless(sys.platform.startswith("linux"), "the native ThreadSanitizer run is on Linux (tools/prove.py)")
class ThreadSanitizerHost(unittest.TestCase):
    """The public interface under ThreadSanitizer on the POSIX backend."""

    def _build(self, out, sources, hooks):
        clang = shutil.which("clang")
        self.assertIsNotNone(clang, "clang with ThreadSanitizer is required on Linux")
        cmd = [clang, "-std=gnu23", "-O1", "-g", "-fsanitize=thread", "-pthread", "-Wall", "-Wextra", "-Werror",
               f"-I{ROOT / 'include'}", *(["-DIM_THREADING_TEST_HOOKS"] if hooks else []),
               str(FIXTURE), *map(str, sources), "-o", str(out)]
        comp = subprocess.run(cmd, capture_output=True, text=True, timeout=120, check=False)
        self.assertEqual(comp.returncode, 0, comp.stderr)
        symbols = subprocess.run(["nm", str(out)], capture_output=True, text=True, timeout=60, check=True).stdout
        self.assertIn("__tsan_init", symbols, "the fixture was not built with ThreadSanitizer")

    def test_public_interface_under_thread_sanitizer(self):
        with tempfile.TemporaryDirectory() as td:
            for hooks in (False, True):
                exe = Path(td) / f"thread_tsan_{int(hooks)}"
                self._build(exe, [ROOT / "src/thread.c"], hooks)
                rc, out, err = run_with_watchdog([str(exe)])
                self.assertIsNotNone(rc, f"stalled at step {last_step(out)} (hooks={hooks})")
                self.assertEqual(rc, 0, f"hooks={hooks} step {last_step(out)}\n{out[-2000:]}\n{err[-4000:]}")
                self.assertIn("thread_test: OK 800000", out)
                self.assertNotIn("ThreadSanitizer", err)
                m_wall = re.search(r"^wall_ns: (\d+)$", out, re.MULTILINE)
                self.assertIsNotNone(m_wall, "wall_ns line missing from fixture output")
                self.assertLess(abs(int(m_wall.group(1)) / 1e9 - time.time()), 60.0)

    def test_noop_unlock_is_caught(self):
        src = (ROOT / "src/thread.c").read_text(encoding="utf-8")
        target = ("    __atomic_store_n(&mutex->owner_, 0ULL, __ATOMIC_RELAXED);\n"
                  "    im_os_unlock(&mutex->state_);\n"
                  "    return IM_STATUS_OK;")
        self.assertEqual(src.count(target), 1)
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            # Keep im_os_unlock referenced so -Werror does not stop the build before the fixture runs.
            (tmp / "thread.c").write_text(src.replace(target, "    if (0) im_os_unlock(&mutex->state_);\n    return IM_STATUS_OK;", 1),
                                          encoding="utf-8")
            shutil.copy2(ROOT / "src/thread_hooks.h", tmp / "thread_hooks.h")
            exe = tmp / "thread_mut"
            self._build(exe, [tmp / "thread.c"], hooks=True)
            rc, out, _err = run_with_watchdog([str(exe)], timeout=20)
            self.assertIsNotNone(rc, f"no-op unlock timed out at step {last_step(out)}")
            self.assertNotEqual(rc, 0, "a no-op im_mutex_unlock passed the fixture")
            self.assertTrue(last_step(out).startswith("mutex"), f"caught at an unexpected step: {last_step(out)}")
            self.assertIn("FAIL: trylock succeeds after unlock", out)

    def test_planted_faults_are_caught(self):
        """Every remaining planted fault named by D07 T01 §17 must fail thread_test.c."""
        src = (ROOT / "src/thread.c").read_text(encoding="utf-8")
        mutations = [
            (
                "duplicate_date_sample",
                "    if (clock_gettime(CLOCK_REALTIME, &now) != 0) return false;",
                "    clock_gettime(CLOCK_REALTIME, &now); if (clock_gettime(CLOCK_REALTIME, &now) != 0) return false;",
                30,
                ("local-date",),
                ("FAIL: one sample per call",),
            ),
            (
                "ignored_conversion_error",
                "if (!localtime_r(&now.tv_sec, &local)) return false;",
                "(void)localtime_r(&now.tv_sec, &local);",
                30,
                ("local-date",),
                ("FAIL: date failure preserves output",),
            ),
            (
                "utc_only",
                "if (!localtime_r(&now.tv_sec, &local))",
                "if (!gmtime_r(&now.tv_sec, &local))",
                30,
                ("local-date",),
                ("FAIL: restored on leap day",),
            ),
            (
                "broadcast_as_signal",
                "    return (im_status)im_os_cond_broadcast(&cond->state_);",
                "    return (im_status)im_os_cond_signal(&cond->state_);",
                30,
                ("cond-broadcast",),
                ("FAIL: broadcast woke every waiting worker",),
            ),
            (
                "immediate_timeout",
                "    uint32_t chunk = im_ns_to_chunk_ms(want);\n    for (;;) {\n        int r = im_cond_wait_once(cond, mutex, self, chunk);",
                "    return IM_ERR_TIMEOUT;\n    uint32_t chunk = im_ns_to_chunk_ms(want);\n    for (;;) {\n        int r = im_cond_wait_once(cond, mutex, self, chunk);",
                30,
                ("cond-signal", "timed"),
                (
                    "FAIL: waiter registered",
                    "FAIL: signal woke the waiting worker",
                    "FAIL: 10 ms wait lasted at least 10 ms",
                    "FAIL: an early signal ends a long wait with IM_STATUS_OK",
                ),
            ),
            (
                "double_once",
                "    return (im_status)im_os_once(&once->state_, routine, context);",
                "    routine(context); routine(context); return IM_STATUS_OK;",
                30,
                ("once",),
                ("FAIL: the routine ran once",),
            ),
            (
                "join_leaks_control_block",
                "    *thread = NULL;\n    im_thread_release(t);\n    return IM_STATUS_OK;\n}\n\nim_status im_thread_detach",
                "    *thread = NULL;\n    (void)t;\n    return IM_STATUS_OK;\n}\n\nim_status im_thread_detach",
                30,
                ("posix-cleanup", "control-blocks"),
                ("FAIL: pthread_exit worker leaked nothing", "FAIL: every control block freed"),
            ),
            (
                "destroy_leaks_mutex",
                "    im_os_mutex_destroy(&mutex->state_);",
                "    mutex->state_ = 0u;",
                30,
                ("destroy-reuse",),
                ("FAIL: destroy freed what use allocated",),
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            shutil.copy2(ROOT / "src/thread_hooks.h", tmp / "thread_hooks.h")
            for name, target, replacement, timeout, expected_steps, expected_msgs in mutations:
                self.assertEqual(src.count(target), 1, f"{name}: target not unique in src/thread.c")
                c_path = tmp / f"thread_{name}.c"
                c_path.write_text(src.replace(target, replacement, 1), encoding="utf-8")
                exe = tmp / f"mut_{name}"
                # Compile without -Werror so an unreachable-code or unused-function warning on a mutation never blocks execution.
                clang = shutil.which("clang")
                self.assertIsNotNone(clang)
                cmd = [clang, "-std=gnu23", "-O1", "-g", "-fsanitize=thread", "-pthread",
                       f"-I{ROOT / 'include'}", "-DIM_THREADING_TEST_HOOKS",
                       str(FIXTURE), str(c_path), "-o", str(exe)]
                comp = subprocess.run(cmd, capture_output=True, text=True, timeout=120, check=False)
                self.assertEqual(comp.returncode, 0, f"{name} compile failed: {comp.stderr}")
                rc, out, _err = run_with_watchdog([str(exe)], timeout=timeout)
                self.assertIsNotNone(
                    rc,
                    f"planted fault {name} timed out at step {last_step(out)} instead of failing at {expected_steps}",
                )
                self.assertNotEqual(rc, 0, f"planted fault {name} unexpectedly passed thread_test.c")
                self.assertIn(
                    last_step(out),
                    expected_steps,
                    f"planted fault {name} stopped at {last_step(out)}, expected one of {expected_steps}",
                )
                self.assertTrue(
                    any(m in out for m in expected_msgs),
                    f"planted fault {name} missed expected diagnostic {expected_msgs}; out tail:\n{out[-1000:]}",
                )


class WindowsBuild(unittest.TestCase):
    """The public interface built into ImpossibleSDK for Windows."""

    def _archives(self):
        sdk_a = BUILD / "libImpossibleSDK.a"
        win_a = BUILD / "generated" / "libim_win.a"
        private_h = BUILD / "generated" / "im_private.h"
        for p in (sdk_a, win_a, private_h):
            self.assertTrue(p.is_file(), f"missing {p}: run python3 tools/build.py")
        return sdk_a, win_a, private_h

    def test_c_and_cxx_programs_link_against_base_alone_at_tier_0(self):
        """Every function, called from C11, C23 and from C++23, links against ImpossibleSDK without src/thread.c."""
        sdk_a, win_a, _ = self._archives()
        fns = public_functions()
        self.assertGreaterEqual(len(fns), 20, "the header parse found too few functions")
        body = (
            "#include <impossible/thread.h>\n"
            "typedef struct { im_mutex m; im_cond cv; int ready; } call_state;\n"
            "static void once_cb(IM_CONTEXT void *ctx) { *(int *)ctx = 1; }\n"
            "static void wake_worker(IM_CONTEXT void *ctx) {\n"
            "    call_state *st = (call_state *)ctx;\n"
            "    (void)im_mutex_lock(&st->m);\n"
            "    st->ready = 1;\n"
            "    (void)im_cond_signal(&st->cv);\n"
            "    (void)im_mutex_unlock(&st->m);\n"
            "}\n"
            "static void detach_worker(IM_CONTEXT void *ctx) {\n"
            "    call_state *st = (call_state *)ctx;\n"
            "    (void)im_mutex_lock(&st->m);\n"
            "    st->ready = 2;\n"
            "    (void)im_cond_broadcast(&st->cv);\n"
            "    (void)im_mutex_unlock(&st->m);\n"
            "}\n"
            "static void tls_dtor(IM_CONTEXT void *v) { (void)v; }\n"
            "int im_main(void) {\n"
            "    call_state st = {IM_MUTEX_INIT, IM_COND_INIT, 0};\n"
            "    if (!im_mutex_trylock(&st.m)) return 1;\n"
            "    if (im_cond_wait_ms(&st.cv, &st.m, 0u) != IM_ERR_TIMEOUT) return 2;\n"
            "    im_thread *t1 = NULL;\n"
            "    if (im_thread_start(&t1, wake_worker, &st) != IM_STATUS_OK) return 3;\n"
            "    if (im_thread_handle_id(t1) == 0u) return 4;\n"
            "    while (st.ready == 0) {\n"
            "        if (im_cond_wait(&st.cv, &st.m) != IM_STATUS_OK) return 5;\n"
            "    }\n"
            "    if (im_mutex_unlock(&st.m) != IM_STATUS_OK) return 6;\n"
            "    if (im_thread_join(&t1) != IM_STATUS_OK) return 7;\n"
            "    im_thread *t2 = NULL;\n"
            "    if (im_mutex_lock(&st.m) != IM_STATUS_OK) return 8;\n"
            "    if (im_thread_start(&t2, detach_worker, &st) != IM_STATUS_OK) return 9;\n"
            "    if (im_thread_detach(&t2) != IM_STATUS_OK) return 10;\n"
            "    while (st.ready < 2) {\n"
            "        if (im_cond_wait(&st.cv, &st.m) != IM_STATUS_OK) return 11;\n"
            "    }\n"
            "    if (im_mutex_unlock(&st.m) != IM_STATUS_OK) return 12;\n"
            "    if (im_cond_destroy(&st.cv) != IM_STATUS_OK) return 13;\n"
            "    if (im_mutex_destroy(&st.m) != IM_STATUS_OK) return 14;\n"
            "    im_once once = IM_ONCE_INIT;\n"
            "    int once_val = 0;\n"
            "    if (im_once_run(&once, once_cb, &once_val) != IM_STATUS_OK || once_val != 1) return 15;\n"
            "    if (im_thread_id() == 0u) return 16;\n"
            "    im_thread_yield();\n"
            "    im_thread_sleep_ms(1u);\n"
            "    im_tls_key key = 0u;\n"
            "    if (im_tls_create(&key, tls_dtor) != IM_STATUS_OK) return 17;\n"
            "    if (im_tls_set(key, &once_val) != IM_STATUS_OK) return 18;\n"
            "    if (im_tls_get(key) != &once_val) return 19;\n"
            "    if (im_tls_set(key, NULL) != IM_STATUS_OK) return 20;\n"
            "    if (im_clock_monotonic_ns() <= 0) return 21;\n"
            "    if (im_clock_wall_ns() <= 0) return 22;\n"
            "    im_local_date date;\n"
            "    if (im_clock_local_date(NULL) != IM_ERR_INVALID) return 23;\n"
            "    if (im_clock_local_date(&date) != IM_STATUS_OK || date.year < 1970 ||\n"
            "        date.month < 1 || date.month > 12 || date.day < 1 || date.day > 31) return 24;\n"
            "    return 0;\n"
            "}\n"
        )
        for fn in fns:
            self.assertIn(f"{fn}(", body, f"all-function consumer fixture does not call {fn}")
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for lang, compiler, std, name in (("c", "clang", "-std=c11", "every11.c"),
                                              ("c", "clang", "-std=c23", "every.c"),
                                              ("c++", "clang++", "-std=c++23", "every.cpp")):
                src = tmp / name
                src.write_text(body if lang == "c" else body.replace("int im_main", 'extern "C" int im_main'),
                               encoding="utf-8")
                exe = tmp / f"every_{lang.replace('+', 'x')}.exe"
                cmd = [str(LLVM / f"x86_64-w64-mingw32-{compiler}{EXE}"), std, "-O2", "-ffreestanding",
                       "-fno-builtin", "-fno-stack-protector", "-Wall", "-Wextra", "-Werror",
                       f"-I{ROOT / 'include'}", str(src), str(sdk_a), str(win_a),
                       "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console", "-o", str(exe)]
                if lang == "c++":
                    cmd[cmd.index("-ffreestanding")] = "-fno-exceptions"
                link = subprocess.run(cmd, capture_output=True, text=True, timeout=120, check=False)
                self.assertEqual(link.returncode, 0, f"{lang}: {link.stderr}")
                imp = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                     capture_output=True, text=True, timeout=60, check=False)
                self.assertEqual(imp.returncode, 0, f"{lang}: {imp.stdout}{imp.stderr}")
                if not can_run_windows_programs():
                    self.skipTest("Windows execution requires a Windows or WSL host")
                rc, out, err = run_with_watchdog([str(exe)])
                self.assertEqual(rc, 0, f"{lang} runtime failed: {out}{err}")

    def test_imported_c11_date(self):
        """Import the SDK as an app does. Only the fault driver needs the private test hooks."""
        import build
        with tempfile.TemporaryDirectory() as td:
            project = Path(td)
            (project / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 4.0)
project(Calendar LANGUAGES C)
include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")
impossible_add_program(Calendar CONSOLE TIER 0 SOURCES main.c faults.c)
set_target_properties(Calendar PROPERTIES C_STANDARD 11 C_EXTENSIONS OFF)
target_compile_definitions(ImpossibleSDK PRIVATE IM_THREADING_TEST_HOOKS)
target_include_directories(Calendar PRIVATE "${IMPOSSIBLE_SDK_DIR}/src")
""", encoding="utf-8")
            (project / "faults.c").write_text("""
#define IM_THREADING_TEST_HOOKS
#include "thread_hooks.h"
im_thread_hooks g_im_thread_hooks;
void fail_conversion(int fail) { g_im_thread_hooks.fail_date_conversion = fail != 0; }
void set_midnight(int after) {
    g_im_thread_hooks.override_unix_ns = true;
    g_im_thread_hooks.zone_key = L"South Africa Standard Time";
    g_im_thread_hooks.fake_unix_ns = (1709157599LL + after) * 1000000000LL;
}
""", encoding="utf-8")
            (project / "main.c").write_text("""
#include <impossible/thread.h>
#if __STDC_VERSION__ != 201112L
#error Expected C11
#endif
void fail_conversion(int fail);
void set_midnight(int after);
int im_main(void) {
    im_local_date date = {2001, 2, 3};
    fail_conversion(1);
    if (im_clock_local_date(&date) != IM_ERR_CLOCK) return 1;
    if (date.year != 2001 || date.month != 2 || date.day != 3) return 2;
    fail_conversion(0);
    if (im_clock_local_date(&date) != IM_STATUS_OK) return 3;
    if (date.year < 1970 || date.month < 1 || date.month > 12 || date.day < 1 || date.day > 31) return 4;
    set_midnight(0);
    if (im_clock_local_date(&date) != IM_STATUS_OK || date.year != 2024 || date.month != 2 || date.day != 28) return 5;
    set_midnight(1);
    if (im_clock_local_date(&date) != IM_STATUS_OK || date.year != 2024 || date.month != 2 || date.day != 29) return 6;
    return 0;
}
""", encoding="utf-8")
            out = project / "out"
            build.build(project, out, test=False, definitions={"IMPOSSIBLE_SDK_DIR": ROOT},
                        check_headers=False, targets=["Calendar"])
            if can_run_windows_programs():
                rc, stdout, stderr = run_with_watchdog([str(out / "Calendar.exe")])
                self.assertEqual(rc, 0, stderr + stdout)

    def test_fixture_runs_on_windows(self):
        sdk_a, win_a, private_h = self._archives()
        cc = LLVM / f"x86_64-w64-mingw32-clang{EXE}"
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            builds = {
                "thread_test.exe": [str(FIXTURE), str(sdk_a), str(win_a)],
                # The hooked build compiles its own src/thread.c; the archive's copy is then never pulled in.
                "thread_hooks.exe": ["-DIM_THREADING_TEST_HOOKS", "-include", str(private_h),
                                     str(FIXTURE), str(ROOT / "src/thread.c"), str(sdk_a), str(win_a)],
            }
            for name, inputs in builds.items():
                exe = tmp / name
                cmd = [str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                       "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", *inputs, "-lkernel32",
                       "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console", "-o", str(exe)]
                link = subprocess.run(cmd, capture_output=True, text=True, timeout=120, check=False)
                self.assertEqual(link.returncode, 0, f"{name}: {link.stderr}")
                if not can_run_windows_programs():
                    self.skipTest("Windows execution requires a Windows or WSL host")
                rc, out, err = run_with_watchdog([str(exe)])
                self.assertIsNotNone(rc, f"{name} stalled at step {last_step(out)}")
                self.assertEqual(rc, 0, f"{name} step {last_step(out)}\n{out[-2000:]}\n{err[-2000:]}")
                self.assertIn("thread_test: OK 800000", out)
                m_wall = re.search(r"^wall_ns: (\d+)$", out, re.MULTILINE)
                self.assertIsNotNone(m_wall, f"{name}: wall_ns line missing from fixture output")
                self.assertLess(abs(int(m_wall.group(1)) / 1e9 - time.time()), 60.0)


if __name__ == "__main__":
    unittest.main()
