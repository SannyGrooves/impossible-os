"""Per-user app-data storage, cross-process file lock, read OOM, and file fault hooks (D07 T01 §23).

Verifies:
- C23 and C++23 compile-time ABI compatibility and exact im_result enum values (0..9).
- Tier 0 import cleanliness for shipping consumers and link-time absence of test hooks in ImpossibleSDK.
- External CMake consumer building both a clean shipping binary and a --gc-sections test harness linked
  against ImpossibleFileTest that retains .imtest and is refused by check_imports.py and app_build.py.
- Native Windows single-process, multi-process RMW contention, bounded timeout, TerminateProcess crash
  release, NTFS junction/reparse-point refusal with untouched sentinels, concurrent app-data creation,
  im_read_input OOM contract preservation, and planted-fault mutations.
"""
import os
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
import app_build
import bootstrap
import check_imports
import private_desktop

LLVM = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")) / "bin"
CMAKE = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "cmake")) / "bin"
NINJA = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "ninja"))
EXE = ".exe" if os.name == "nt" else ""
WATCHDOG_SECONDS = 90


def run_with_watchdog(cmd, timeout=WATCHDOG_SECONDS, cwd=None, env=None, input_text=None):
    """Runs `cmd` in its own process group and kills the whole tree on timeout."""
    if cmd and private_desktop.is_windows_exe(cmd[0]):
        try:
            res = private_desktop.run(cmd, cwd=cwd, env=env, timeout=timeout, input=input_text, capture_output=True, text=True)
            return res.returncode, res.stdout or "", res.stderr or ""
        except subprocess.TimeoutExpired as exc:
            return None, exc.output or "", exc.stderr or ""
    kwargs = dict(stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, cwd=cwd, env=env)
    if input_text is not None:
        kwargs["stdin"] = subprocess.PIPE
    else:
        kwargs["stdin"] = subprocess.DEVNULL
    if os.name == "nt":
        proc = subprocess.Popen(cmd, creationflags=subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW, **kwargs)
    else:
        proc = subprocess.Popen(cmd, start_new_session=True, **kwargs)
    try:
        out, err = proc.communicate(input=input_text, timeout=timeout)
        return proc.returncode, out, err
    except subprocess.TimeoutExpired:
        if os.name == "nt":
            subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)], capture_output=True, timeout=30, check=False)
        else:
            os.killpg(proc.pid, signal.SIGKILL)
        out, err = proc.communicate()
        return None, out, err


def _find_fixture(name):
    for p in (BUILD / "test" / f"{name}.exe", BUILD / f"{name}.exe"):
        if p.is_file():
            return p
    return BUILD / "test" / f"{name}.exe"


class FileStorageHeaderAndShipping(unittest.TestCase):
    """Header ABI, shipping hook exclusion, external CMake consumer, and planted-fault checks."""

    def test_c23_and_cxx23_headers_and_enum_values(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = """
#include <impossible/file.h>
#include <impossible/file_test.h>
#ifdef __cplusplus
#define IM_SA static_assert
#else
#define IM_SA _Static_assert
#endif
IM_SA(IM_OK == 0, "IM_OK");
IM_SA(IM_EXISTS == 1, "IM_EXISTS");
IM_SA(IM_MISSING == 2, "IM_MISSING");
IM_SA(IM_TOO_LARGE == 3, "IM_TOO_LARGE");
IM_SA(IM_FAILED == 4, "IM_FAILED");
IM_SA(IM_SHARING_VIOLATION == 5, "IM_SHARING_VIOLATION");
IM_SA(IM_ACCESS_DENIED == 6, "IM_ACCESS_DENIED");
IM_SA(IM_NO_MEMORY == 7, "IM_NO_MEMORY");
IM_SA(IM_BUSY == 8, "IM_BUSY");
IM_SA(IM_INVALID == 9, "IM_INVALID");
IM_SA(IM_FILE_FAULT_DISK_FULL == 9, "IM_FILE_FAULT_DISK_FULL");
IM_SA(IM_FILE_TX_AFTER_STAGE_CREATE == 1, "TX_STAGE_1");
IM_SA(IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH == 2, "TX_STAGE_2");
IM_SA(IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE == 3, "TX_STAGE_3");
IM_SA(IM_FILE_TX_AFTER_PUBLISH_BEFORE_RETURN == 4, "TX_STAGE_4");
static void probe_obs(im_file_tx_stage stage, const char *target, const char *stage_p, IM_CONTEXT void *user) {
    (void)stage; (void)target; (void)stage_p; (void)user;
}
int check_api(const char *app, char **dir, const char *p, im_file_lock **lk, size_t *rem) {
    im_result r = im_app_data_dir(app, dir);
    if (r == IM_OK) r = im_file_lock_acquire(p, 100u, lk);
    if (r == IM_OK) {
        const char *rp = im_file_lock_path(*lk);
        (void)rp;
        r = im_file_lock_write(*lk, "x", 1u, true);
        if (r == IM_OK) r = im_file_lock_clean_abandoned(*lk, rem);
        im_file_lock_release(*lk);
    }
    im_publish_entry pe[2] = {{"a.png", "x", 1u}, {"b.json", "y", 1u}};
    if (r == IM_OK) r = im_publish_dir(p, pe, 2u);
    if (r == IM_OK) r = im_publish_dir_clean_abandoned(p, rem);
    im_file_test_reset();
    im_file_test_fail_next(IM_FILE_FAULT_DISK_FULL, 0u);
    im_file_test_fail_next_output(IM_FILE_FAULT_DISK_FULL, 1u, 0u);
    im_file_test_set_observer(probe_obs, dir);
    im_file_test_stats st = im_file_test_get_stats();
    return (int)r + (int)st.flush_calls + (int)st.disk_full_partial_bytes;
}
"""
            cc = str(LLVM / f"x86_64-w64-mingw32-clang{EXE}")
            cxx = str(LLVM / f"x86_64-w64-mingw32-clang++{EXE}")
            c_file = tmp / "chk.c"
            cpp_file = tmp / "chk.cpp"
            c_file.write_text(src, encoding="utf-8")
            cpp_file.write_text(src, encoding="utf-8")
            for tool, std, f in ((cc, "-std=c23", c_file), (cxx, "-std=c++23", cpp_file)):
                rc, out, err = run_with_watchdog(
                    [tool, std, "-Wall", "-Wextra", "-Werror", "-fsyntax-only", "-I", str(ROOT / "include"), str(f)]
                )
                self.assertEqual(rc, 0, f"{tool} {std} failed:\n{out}\n{err}")

    def test_shipping_excludes_file_test_hooks_and_external_cmake_retains_imtest(self):
        cmake_exe = str(CMAKE / f"cmake{EXE}")
        ninja_exe = str(NINJA / f"ninja{EXE}")
        cc = str(LLVM / f"x86_64-w64-mingw32-clang{EXE}")
        with tempfile.TemporaryDirectory(prefix="ext_file_test_") as td:
            root = Path(td)
            src_dir = root / "app"
            build_dir = root / "build"
            src_dir.mkdir()
            (src_dir / "ship.c").write_text(
                '#include <impossible/file.h>\n'
                'int im_main(void) {\n'
                '    char *d = NULL;\n'
                '    im_result r = im_app_data_dir("ShipTestApp", &d);\n'
                '    im_free(d);\n'
                '    im_file_lock *lk = NULL;\n'
                '    if (im_file_lock_acquire("nonexistent_dir\\\\x.bin", 0u, &lk) == IM_OK) im_file_lock_release(lk);\n'
                '    im_publish_entry pe[1] = {{"a.bin", "x", 1u}};\n'
                '    (void)im_publish_dir("nonexistent_dir\\\\pub", pe, 1u);\n'
                '    size_t cleaned = 0u;\n'
                '    (void)im_publish_dir_clean_abandoned("nonexistent_dir\\\\pub", &cleaned);\n'
                '    return r == IM_OK ? 0 : 0;\n'
                '}\n',
                encoding="utf-8",
            )
            (src_dir / "harness.c").write_text(
                '#include <impossible/file.h>\n'
                '#include <impossible/file_test.h>\n'
                '#include <impossible/text.h>\n'
                'int im_main(void) {\n'
                '    int argc = 0; char **argv = im_args(&argc);\n'
                '    if (!argv || argc != 2) { im_args_free(argv); return 10; }\n'
                '    const char *target = argv[1];\n'
                '    im_file_test_reset();\n'
                '    im_file_test_fail_next(IM_FILE_FAULT_READ_ALLOC, 0u);\n'
                '    char *d = NULL; size_t n = 0;\n'
                '    if (im_read(target, 1024u, &d, &n) != IM_NO_MEMORY) { im_args_free(argv); return 1; }\n'
                '    im_file_lock *lk = NULL;\n'
                '    if (im_file_lock_acquire(target, 0u, &lk) != IM_OK) { im_args_free(argv); return 2; }\n'
                '    if (im_file_lock_write(lk, "v1", 2u, true) != IM_OK) { im_file_lock_release(lk); im_args_free(argv); return 3; }\n'
                '    im_file_test_reset(); im_file_test_fail_next(IM_FILE_FAULT_WRITE, 0u);\n'
                '    if (im_file_lock_write(lk, "v2", 2u, true) != IM_FAILED || im_file_test_get_stats().flush_calls != 0u) { im_file_lock_release(lk); im_args_free(argv); return 4; }\n'
                '    im_file_test_reset(); im_file_test_fail_next(IM_FILE_FAULT_WRITE_ZERO, 0u);\n'
                '    if (im_file_lock_write(lk, "v2", 2u, true) != IM_FAILED || im_file_test_get_stats().flush_calls != 0u) { im_file_lock_release(lk); im_args_free(argv); return 11; }\n'
                '    im_file_test_reset(); im_file_test_fail_next(IM_FILE_FAULT_WRITE_SHORT, 0u);\n'
                '    if (im_file_lock_write(lk, "v1short", 7u, true) != IM_OK || im_file_test_get_stats().write_calls < 2u) { im_file_lock_release(lk); im_args_free(argv); return 12; }\n'
                '    im_file_test_reset(); im_file_test_fail_next(IM_FILE_FAULT_STAGE_EXISTS, 0u);\n'
                '    if (im_file_lock_write(lk, "v1", 2u, true) != IM_OK || im_file_test_get_stats().collision_retries != 1u) { im_file_lock_release(lk); im_args_free(argv); return 13; }\n'
                '    im_file_test_reset(); im_file_test_fail_next(IM_FILE_FAULT_FLUSH, 0u);\n'
                '    if (im_file_lock_write(lk, "v2", 2u, true) != IM_FAILED || im_file_test_get_stats().replace_calls != 0u) { im_file_lock_release(lk); im_args_free(argv); return 5; }\n'
                '    im_file_test_reset(); im_file_test_fail_next(IM_FILE_FAULT_REPLACE, 0u);\n'
                '    if (im_file_lock_write(lk, "v2", 2u, true) != IM_FAILED || im_file_test_get_stats().replace_calls != 1u) { im_file_lock_release(lk); im_args_free(argv); return 6; }\n'
                '    im_file_test_reset(); im_file_test_fail_next(IM_FILE_FAULT_ABANDON_BEFORE_REPLACE, 0u);\n'
                '    if (im_file_lock_write(lk, "v2", 2u, true) != IM_FAILED) { im_file_lock_release(lk); im_args_free(argv); return 7; }\n'
                '    size_t rem = 0;\n'
                '    if (im_file_lock_clean_abandoned(lk, &rem) != IM_OK || rem != 1u) { im_file_lock_release(lk); im_args_free(argv); return 8; }\n'
                '    if (im_read(target, 64u, &d, &n) != IM_OK || n != 2u || d[0] != \'v\' || d[1] != \'1\') { im_free(d); im_file_lock_release(lk); im_args_free(argv); return 9; }\n'
                '    im_free(d); im_file_lock_release(lk); im_args_free(argv); return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            (src_dir / "obs_only.c").write_text(
                '#include <impossible/file_test.h>\n'
                'int im_main(void) { im_file_test_set_observer(NULL, NULL); return 0; }\n',
                encoding="utf-8",
            )
            (src_dir / "CMakeLists.txt").write_text(
                f'cmake_minimum_required(VERSION 4.0)\n'
                f'project(ExtFileConsumer LANGUAGES C)\n'
                f'include("{ROOT.as_posix()}/cmake/ImpossibleSDK.cmake")\n'
                f'impossible_add_program(ext-ship CONSOLE TIER 0 SOURCES ship.c)\n'
                f'add_executable(ext-harness harness.c)\n'
                f'target_compile_options(ext-harness PRIVATE -ffunction-sections -fdata-sections -nostdlib -fno-builtin)\n'
                f'target_link_options(ext-harness PRIVATE -nostdlib -Wl,--gc-sections -Wl,-u,impossible_start -Wl,-e,impossible_start -Wl,--subsystem,console)\n'
                f'target_link_libraries(ext-harness PRIVATE ImpossibleFileTest)\n'
                f'add_executable(ext-obs-only obs_only.c)\n'
                f'target_compile_options(ext-obs-only PRIVATE -ffunction-sections -fdata-sections -nostdlib -fno-builtin)\n'
                f'target_link_options(ext-obs-only PRIVATE -nostdlib -Wl,--gc-sections -Wl,-u,impossible_start -Wl,-e,impossible_start -Wl,--subsystem,console)\n'
                f'target_link_libraries(ext-obs-only PRIVATE ImpossibleFileTest)\n'
                f'add_executable(ext-obs-ship EXCLUDE_FROM_ALL obs_only.c)\n'
                f'target_compile_options(ext-obs-ship PRIVATE -ffunction-sections -fdata-sections -nostdlib -fno-builtin)\n'
                f'target_link_options(ext-obs-ship PRIVATE -nostdlib -Wl,--gc-sections -Wl,-u,impossible_start -Wl,-e,impossible_start -Wl,--subsystem,console)\n'
                f'target_link_libraries(ext-obs-ship PRIVATE ImpossibleSDK)\n',
                encoding="utf-8",
            )
            rc, out, err = run_with_watchdog([
                cmake_exe, "-S", str(src_dir), "-B", str(build_dir), "-G", "Ninja",
                f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake' / 'toolchain.cmake'}",
                f"-DIMPOSSIBLE_LLVM={LLVM.parent}",
                "-DCMAKE_BUILD_TYPE=Release",
            ])
            self.assertEqual(rc, 0, f"cmake configure failed:\n{out}\n{err}")
            rc, out, err = run_with_watchdog([cmake_exe, "--build", str(build_dir), "--target", "ext-ship", "ext-harness", "ext-obs-only"])
            self.assertEqual(rc, 0, f"cmake build failed:\n{out}\n{err}")

            ship_exe = build_dir / "ext-ship.exe"
            harness_exe = build_dir / "ext-harness.exe"
            obs_exe = build_dir / "ext-obs-only.exe"
            self.assertTrue(ship_exe.is_file(), "ext-ship.exe built")
            self.assertTrue(harness_exe.is_file(), "ext-harness.exe built")
            self.assertTrue(obs_exe.is_file(), "ext-obs-only.exe built")

            # Shipping binary must NOT carry .imtest and must pass Tier 0 check_imports.
            ship_bytes = ship_exe.read_bytes()
            self.assertFalse(check_imports.is_test_build(ship_bytes), "shipping binary must not carry .imtest")

            # Also compile and link a C++23 shipping consumer calling im_publish_dir + im_publish_dir_clean_abandoned.
            cxx = str(LLVM / f"x86_64-w64-mingw32-clang++{EXE}")
            ship_cpp = src_dir / "ship_cpp.cpp"
            ship_cpp.write_text(
                '#include <impossible/file.h>\n'
                'extern "C" int im_main(void) {\n'
                '    im_publish_entry pe[1] = {{"a.bin", "x", 1u}};\n'
                '    (void)im_publish_dir("nonexistent_dir\\\\pub_cpp", pe, 1u);\n'
                '    size_t cleaned = 0u;\n'
                '    (void)im_publish_dir_clean_abandoned("nonexistent_dir\\\\pub_cpp", &cleaned);\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            ship_cpp_exe = build_dir / "ship_cpp.exe"
            rc_cpp, out_cpp, err_cpp = run_with_watchdog([
                cxx, "-std=c++23", "-O2", "-nostdlib", "-fno-builtin", "-fno-exceptions", "-fno-rtti",
                "-I", str(ROOT / "include"),
                "-Wl,-u,impossible_start", "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                str(ship_cpp), str(BUILD / "libImpossibleSDK.a"), str(BUILD / "generated" / "libim_win.a"),
                "-lkernel32", "-o", str(ship_cpp_exe),
            ])
            self.assertEqual(rc_cpp, 0, f"C++23 shipping consumer failed to link:\n{out_cpp}\n{err_cpp}")
            cpp_bytes = ship_cpp_exe.read_bytes()
            self.assertFalse(check_imports.is_test_build(cpp_bytes), "C++23 shipping binary must not carry .imtest")
            self.assertEqual(check_imports.problems(cpp_bytes, 0), [])

            # External test harness linked with --gc-sections MUST retain .imtest and be refused by BOTH check_imports and app_build.
            harness_bytes = harness_exe.read_bytes()
            self.assertTrue(check_imports.is_test_build(harness_bytes),
                            "external harness linked with ImpossibleFileTest + --gc-sections must retain .imtest")
            if os.name == "nt":
                ext_target = root / "ext_save.bin"
                rc_run, out_run, err_run = run_with_watchdog([str(harness_exe), str(ext_target)])
                self.assertEqual(rc_run, 0, f"external harness execution failed (rc={rc_run}):\n{out_run}\n{err_run}")
                self.assertEqual(ext_target.read_text(encoding="utf-8"), "v1")
            rc_ci, out_ci, err_ci = run_with_watchdog([
                sys.executable, "-B", str(ROOT / "tools" / "check_imports.py"),
                str(harness_exe), "--tier", "0",
            ])
            self.assertNotEqual(rc_ci, 0, "check_imports.py must refuse ImpossibleFileTest external harness")
            self.assertIn(".imtest", out_ci + err_ci)

            # app_build.refuse_test_builds must also refuse the external harness build directory.
            with self.assertRaises(SystemExit) as ctx:
                app_build.refuse_test_builds(build_dir)
            self.assertIn(".imtest", str(ctx.exception))

            # Source-level marker-removal mutation: removing __attribute__((section(".imtest"), used)) from src/file.c
            # produces a binary that check_imports.is_test_build no longer flags (proving the marker in src/file.c is what fires).
            file_c_text = (ROOT / "src" / "file.c").read_text(encoding="utf-8")
            marker_attr = '__attribute__((section(".imtest"), used))\nconst char im_file_test_marker[16] = "IMPOSSIBLE_TEST";'
            self.assertIn(marker_attr, file_c_text, "expected im_file_test_marker in src/file.c")
            mut_file_c = root / "file_no_marker.c"
            mut_file_c.write_text(file_c_text.replace(marker_attr, 'const char im_file_test_marker[16] = "IMPOSSIBLE_TEST";', 1), encoding="utf-8")
            mut_no_marker_exe = root / "ext_no_marker.exe"
            rc_nm, out_nm, err_nm = run_with_watchdog([
                cc, "-std=c23", "-O2", "-ffunction-sections", "-fdata-sections", "-nostdlib", "-fno-builtin",
                "-DIM_FILE_TEST_HOOKS=1",
                "-include", str(BUILD / "generated" / "im_private.h"),
                "-I", str(ROOT / "include"),
                "-Wl,--gc-sections", "-Wl,-u,impossible_start", "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                str(src_dir / "harness.c"), str(mut_file_c), str(ROOT / "src" / "text.c"),
                str(BUILD / "libImpossibleSDK.a"), str(BUILD / "generated" / "libim_win.a"),
                "-o", str(mut_no_marker_exe),
            ])
            self.assertEqual(rc_nm, 0, f"marker-removal mutation build failed:\n{out_nm}\n{err_nm}")
            self.assertFalse(check_imports.is_test_build(mut_no_marker_exe.read_bytes()),
                             "removing .imtest attribute from src/file.c must drop .imtest from binary")

            # A shipping consumer calling im_file_test_* against ImpossibleSDK must fail to link with exact symbol diagnostic.
            bad_ship = root / "bad_ship.exe"
            rc_link, out_link, err_link = run_with_watchdog([
                cc, "-std=c23", "-nostdlib", "-fno-builtin", "-Wl,-u,impossible_start", "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                "-I", str(ROOT / "include"), str(src_dir / "harness.c"),
                str(BUILD / "libImpossibleSDK.a"), str(BUILD / "generated" / "libim_win.a"),
                "-o", str(bad_ship),
            ])
            self.assertNotEqual(rc_link, 0, "shipping ImpossibleSDK must not export im_file_test_* symbols")
            self.assertIn("im_file_test_", out_link + err_link)

            # Observer-only shipping consumer must fail with unresolved im_file_test_set_observer against ImpossibleSDK.
            obs_only_c = root / "obs_only.c"
            obs_only_c.write_text(
                '#include <impossible/file_test.h>\n'
                'int im_main(void) { im_file_test_set_observer(NULL, NULL); return 0; }\n',
                encoding="utf-8",
            )
            obs_ship = root / "obs_ship.exe"
            rc_obs, out_obs, err_obs = run_with_watchdog([
                cc, "-std=c23", "-nostdlib", "-fno-builtin", "-Wl,-u,impossible_start", "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                "-I", str(ROOT / "include"), str(obs_only_c),
                str(BUILD / "libImpossibleSDK.a"), str(BUILD / "generated" / "libim_win.a"),
                "-o", str(obs_ship),
            ])
            self.assertNotEqual(rc_obs, 0, "shipping ImpossibleSDK must not export im_file_test_set_observer")
            self.assertIn("im_file_test_set_observer", out_obs + err_obs)

            # Observer-only external CMake shipping target linked against ImpossibleSDK must also fail to link.
            rc_obs_cm, out_obs_cm, err_obs_cm = run_with_watchdog([
                cmake_exe, "--build", str(build_dir), "--target", "ext-obs-ship",
            ])
            self.assertNotEqual(rc_obs_cm, 0, "external CMake ImpossibleSDK target must not export im_file_test_set_observer")
            self.assertIn("im_file_test_set_observer", out_obs_cm + err_obs_cm)

            # Observer-only target linked against ImpossibleFileTest with --gc-sections must retain .imtest and be refused.
            self.assertTrue(check_imports.is_test_build(obs_exe.read_bytes()),
                            "observer-only ImpossibleFileTest binary must retain .imtest under --gc-sections")
            rc_oci, out_oci, err_oci = run_with_watchdog([
                sys.executable, "-B", str(ROOT / "tools" / "check_imports.py"),
                str(obs_exe), "--tier", "0",
            ])
            self.assertNotEqual(rc_oci, 0, "check_imports.py must refuse observer-only ImpossibleFileTest binary")
            self.assertIn(".imtest", out_oci + err_oci)
            obs_only_dir = root / "obs_only_refuse"
            obs_only_dir.mkdir()
            (obs_only_dir / obs_exe.name).write_bytes(obs_exe.read_bytes())
            with self.assertRaises(SystemExit) as obs_ctx:
                app_build.refuse_test_builds(obs_only_dir)
            self.assertIn(".imtest", str(obs_ctx.exception))


@unittest.skipUnless(os.name == "nt", "native Windows storage and multi-process tests require Windows")
class FileStorageWindows(unittest.TestCase):
    """Native Windows execution of single-process, multi-process, junction, and planted-fault tests."""

    def setUp(self):
        self.exe = _find_fixture("file-storage-test")
        self.assertTrue(self.exe.is_file(), f"missing built fixture {self.exe}")

    def test_self_test_and_read_input_oom(self):
        with tempfile.TemporaryDirectory(prefix="fst_self_") as td:
            rc, out, err = run_with_watchdog([str(self.exe), "self-test", td])
            self.assertEqual(rc, 0, f"self-test failed:\n{out}\n{err}")
            self.assertIn("file-storage-test: ok", out)

        rc, out, err = run_with_watchdog([str(self.exe), "read-input-oom"], input_text="hello stdin payload")
        self.assertEqual(rc, 0, f"read-input-oom failed:\n{out}\n{err}")
        self.assertIn("READ_INPUT_OOM_IM_FAILED_OK", out)

    def test_a_staging_file_is_held_until_it_is_published(self):
        """CD-1: no other program can replace, delete or write im_write's staging file by name before it is
        published; a stopped writer's leftover is reclaimed and a live writer's staging file is left alone."""
        with tempfile.TemporaryDirectory(prefix="fst_hold_") as td:
            rc, out, err = run_with_watchdog([str(self.exe), "stage-hold", td])
            self.assertEqual(rc, 0, f"stage-hold failed:\n{out}\n{err}")
            self.assertIn("stage-hold: ok", out)

    def test_two_process_rmw_contention(self):
        with tempfile.TemporaryDirectory(prefix="fst_rmw_") as td:
            target = str(Path(td) / "counter.txt")
            procs = []
            try:
                for _ in range(2):
                    procs.append(private_desktop.popen(
                        [str(self.exe), "rmw-worker", target, "25", "10000"],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
                        text=True,
                    ))
                for idx, p in enumerate(procs, 1):
                    out, err = p.communicate(timeout=60)
                    self.assertEqual(p.returncode, 0, f"worker {idx} failed: {out}\n{err}")
            finally:
                for p in procs:
                    if p.poll() is None:
                        subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True, timeout=30, check=False)
                        p.wait(timeout=10)
            self.assertEqual(Path(target).read_text(encoding="utf-8"), "50")

    def test_cross_process_bounded_wait_and_crash_release(self):
        with tempfile.TemporaryDirectory(prefix="fst_crash_") as td:
            target = str(Path(td) / "state.bin")
            ready = Path(td) / "ready.flag"
            holder = private_desktop.popen([str(self.exe), "hold-lock", target, str(ready), "0"],
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
                                           text=True)
            try:
                deadline = time.monotonic() + 10.0
                while not ready.is_file() and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(ready.is_file(), "holder did not signal ready")

                # Zero-timeout and bounded-timeout while held must return BUSY.
                rc0, out0, _ = run_with_watchdog([str(self.exe), "acquire-once", target, "0"])
                self.assertEqual(rc0, 10, f"expected BUSY (10), got {rc0}: {out0}")
                t0 = time.monotonic()
                rcb, outb, _ = run_with_watchdog([str(self.exe), "acquire-once", target, "80"])
                dt = time.monotonic() - t0
                self.assertEqual(rcb, 10, f"expected BUSY (10), got {rcb}: {outb}")
                self.assertGreaterEqual(dt, 0.05)

                # Hard-kill holder (TerminateProcess) and wait for confirmed exit.
                holder.kill()
                holder.wait(timeout=10)

                # Waiter must acquire immediately after holder death (crash-released by Windows kernel).
                rc_after, out_after, err_after = run_with_watchdog([str(self.exe), "acquire-once", target, "0"])
                self.assertEqual(rc_after, 0, f"expected OK after killed holder, got {rc_after}: {out_after}\n{err_after}")
            finally:
                if holder.poll() is None:
                    holder.kill()
                    holder.wait(timeout=5)

    def test_ntfs_junction_refusal_and_concurrent_app_data(self):
        with tempfile.TemporaryDirectory(prefix="fst_junc_") as td:
            root = Path(td)
            sentinel_dir = root / "external_sentinel"
            sentinel_dir.mkdir()
            sentinel_file = sentinel_dir / "untouched.txt"
            sentinel_file.write_text("do-not-touch", encoding="utf-8")

            # 1. Junction at <LOCALAPPDATA>\JuncApp -> IM_ACCESS_DENIED (6).
            appdata = root / "appdata"
            appdata.mkdir()
            junc_app = appdata / "JuncApp"
            rc_j, out_j, err_j = run_with_watchdog(["cmd", "/c", "mklink", "/J", str(junc_app), str(sentinel_dir)])
            self.assertEqual(rc_j, 0, f"mklink /J failed: {out_j}\n{err_j}")
            env = {**os.environ, "LOCALAPPDATA": str(appdata)}
            rc_a, out_a, _ = run_with_watchdog([str(self.exe), "app-data", "JuncApp"], env=env)
            self.assertNotEqual(rc_a, 0)
            self.assertIn("ERR 6", out_a)

            # 2. Nested junction ancestor in lock path -> IM_ACCESS_DENIED (11).
            sub_in_sentinel = sentinel_dir / "nested"
            sub_in_sentinel.mkdir()
            junc_anc = root / "junc_anc"
            rc_j2, out_j2, err_j2 = run_with_watchdog(["cmd", "/c", "mklink", "/J", str(junc_anc), str(sentinel_dir)])
            self.assertEqual(rc_j2, 0, f"mklink /J anc failed: {out_j2}\n{err_j2}")
            rc_l, out_l, _ = run_with_watchdog([str(self.exe), "acquire-once", str(junc_anc / "nested" / "save.bin"), "0"])
            self.assertEqual(rc_l, 11, f"expected ACCESS_DENIED (11) on junction ancestor, got {rc_l}: {out_l}")
            self.assertFalse((sub_in_sentinel / "save.bin.lock").exists(), "must not create .lock through junction")

            # 2b. Junction at intermediate USERPROFILE\AppData -> IM_ACCESS_DENIED (6).
            user_junc_root = root / "user_junc_root"
            user_junc_root.mkdir()
            rc_ju, out_ju, err_ju = run_with_watchdog(["cmd", "/c", "mklink", "/J", str(user_junc_root / "AppData"), str(sentinel_dir)])
            self.assertEqual(rc_ju, 0, f"mklink /J AppData failed: {out_ju}\n{err_ju}")
            env_fb = {k: v for k, v in os.environ.items() if k.upper() != "LOCALAPPDATA"}
            env_fb["USERPROFILE"] = str(user_junc_root)
            rc_au, out_au, _ = run_with_watchdog([str(self.exe), "app-data", "MidJuncApp"], env=env_fb)
            self.assertNotEqual(rc_au, 0)
            self.assertIn("ERR 6", out_au)

            # 2c. Junction at sidecar <work>\sidecar_junc.bin.lock -> IM_ACCESS_DENIED (11) immediately.
            sidecar_target = root / "sidecar_junc.bin"
            rc_js, out_js, err_js = run_with_watchdog(["cmd", "/c", "mklink", "/J", str(root / "sidecar_junc.bin.lock"), str(sentinel_dir)])
            self.assertEqual(rc_js, 0, f"mklink /J sidecar failed: {out_js}\n{err_js}")
            t0 = time.monotonic()
            rc_ls, out_ls, _ = run_with_watchdog([str(self.exe), "acquire-once", str(sidecar_target), "500"])
            self.assertEqual(rc_ls, 11, f"expected ACCESS_DENIED (11) on junction sidecar, got {rc_ls}: {out_ls}")
            self.assertLess(time.monotonic() - t0, 0.4, "permanent sidecar error must not spin for timeout_ms")

            # 2d. Directory at sidecar <work>\dir_sidecar.bin.lock -> IM_ACCESS_DENIED (11) immediately.
            (root / "dir_sidecar.bin.lock").mkdir()
            t0 = time.monotonic()
            rc_ld, out_ld, _ = run_with_watchdog([str(self.exe), "acquire-once", str(root / "dir_sidecar.bin"), "500"])
            self.assertEqual(rc_ld, 11, f"expected ACCESS_DENIED (11) on dir sidecar, got {rc_ld}: {out_ld}")
            self.assertLess(time.monotonic() - t0, 0.4, "directory sidecar error must not spin for timeout_ms")

            # 2e. Reparse point (junction) matching exact staging pattern must be skipped by im_file_lock_clean_abandoned.
            clean_target = root / "clean_target"
            junc_stage = root / "clean_target.imtx-01234567-0123456789abcdef-01234567.part"
            rc_jc, out_jc, err_jc = run_with_watchdog(["cmd", "/c", "mklink", "/J", str(junc_stage), str(sentinel_dir)])
            self.assertEqual(rc_jc, 0, f"mklink /J stage failed: {out_jc}\n{err_jc}")
            rc_cl, out_cl, err_cl = run_with_watchdog([str(self.exe), "clean-abandoned", str(clean_target)])
            self.assertEqual(rc_cl, 0, f"clean-abandoned failed: {out_cl}\n{err_cl}")
            self.assertIn("CLEAN_OK 0", out_cl)
            self.assertTrue(junc_stage.exists(), "reparse point matching staging pattern must be preserved")

            # 3. Concurrent app-data folder creation (4 processes) with whole-tree teardown.
            procs = []
            outs = []
            try:
                for _ in range(4):
                    procs.append(private_desktop.popen(
                        [str(self.exe), "app-data", "ConcurrentApp"],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
                        text=True, env=env,
                    ))
                for p in procs:
                    o, e = p.communicate(timeout=30)
                    self.assertEqual(p.returncode, 0, f"concurrent app-data failed: {o}\n{e}")
                    outs.append(o.strip())
            finally:
                for p in procs:
                    if p.poll() is None:
                        subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True, timeout=30, check=False)
                        p.wait(timeout=10)
            self.assertEqual(len(set(outs)), 1, f"expected identical path from all 4 processes: {outs}")
            self.assertEqual(sentinel_file.read_text(encoding="utf-8"), "do-not-touch")

    def test_observer_crash_kill_at_all_four_boundaries(self):
        """Kill a child writer at each of the four observer boundaries and verify bytes, crash lock release, and cleanup."""
        for stage, expected_bytes, expected_stage_bytes, expected_cleaned in (
            (1, "v0-initial", b"", 1),
            (2, "v0-initial", b"v1-published", 1),
            (3, "v0-initial", b"v1-published", 1),
            (4, "v1-published", None, 0),
        ):
            with self.subTest(stage=stage), tempfile.TemporaryDirectory(prefix=f"fst_obs{stage}_") as td:
                target = Path(td) / "state.dat"
                target.write_text("v0-initial", encoding="utf-8")
                ready = Path(td) / "ready.flag"
                child = private_desktop.popen(
                    [str(self.exe), "write-pause", str(target), str(ready), str(stage), "v1-published"],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, stdin=subprocess.DEVNULL,
                    text=True,
                )
                try:
                    deadline = time.monotonic() + 10.0
                    while not ready.is_file() and time.monotonic() < deadline:
                        self.assertIsNone(child.poll(), f"child exited early at stage {stage}")
                        time.sleep(0.02)
                    self.assertTrue(ready.is_file(), f"child never reached observer stage {stage}")
                    # Prove child still holds the exclusive sidecar lock at this boundary before kill.
                    rc_busy, out_busy, err_busy = run_with_watchdog([str(self.exe), "acquire-once", str(target), "0"])
                    self.assertEqual(rc_busy, 10, f"stage {stage} acquire-once expected rc=10 (BUSY), got {rc_busy}:\n{out_busy}\n{err_busy}")
                    self.assertIn("BUSY", out_busy, f"stage {stage} expected BUSY while child paused, got: {out_busy}")
                    subprocess.run(["taskkill", "/T", "/F", "/PID", str(child.pid)],
                                   capture_output=True, timeout=30, check=False)
                    child.wait(timeout=10)
                finally:
                    if child.poll() is None:
                        subprocess.run(["taskkill", "/T", "/F", "/PID", str(child.pid)],
                                       capture_output=True, timeout=30, check=False)
                        child.wait(timeout=10)
                self.assertEqual(target.read_text(encoding="utf-8"), expected_bytes)
                stages = list(Path(td).glob("state.dat.imtx-*.part"))
                if expected_stage_bytes is None:
                    self.assertEqual(stages, [], f"stage {stage} should leave no abandoned stage files")
                else:
                    self.assertEqual(len(stages), 1, f"stage {stage} expected 1 abandoned stage file, got {stages}")
                    self.assertEqual(stages[0].read_bytes(), expected_stage_bytes,
                                     f"stage {stage} abandoned stage bytes mismatch")
                rc_cl, out_cl, err_cl = run_with_watchdog([str(self.exe), "clean-abandoned", str(target)])
                self.assertEqual(rc_cl, 0, f"stage {stage} clean-abandoned failed:\n{out_cl}\n{err_cl}")
                self.assertIn(f"CLEAN_OK {expected_cleaned}", out_cl)

    def test_planted_faults_fail_verification(self):
        """Planted faults in src/file.c must fail self-test with exit 1 and their exact diagnostic, while unmodified control passes."""
        cc = str(LLVM / f"x86_64-w64-mingw32-clang{EXE}")
        src_orig = (ROOT / "src" / "file.c").read_text(encoding="utf-8")
        mutations = [
            ("oom_collapse", "return oom_is_no_memory ? IM_NO_MEMORY : IM_FAILED;", "return IM_FAILED;",
             "FAIL: im_read OOM boundary 2 (initial buffer)"),
            ("bypass_write", "if (ft_take_fault(IM_FILE_FAULT_WRITE)) {", "if (false && ft_take_fault(IM_FILE_FAULT_WRITE)) {",
             "FAIL: IM_FILE_FAULT_WRITE fails"),
            ("bypass_flush", "if (ft_take_fault(IM_FILE_FAULT_FLUSH)) {", "if (false && ft_take_fault(IM_FILE_FAULT_FLUSH)) {",
             "FAIL: IM_FILE_FAULT_FLUSH fails"),
            ("bypass_replace", "if (ft_take_fault(IM_FILE_FAULT_REPLACE)) {", "if (false && ft_take_fault(IM_FILE_FAULT_REPLACE)) {",
             "FAIL: IM_FILE_FAULT_REPLACE fails"),
            ("drop_serialization",
             "handle = CreateFileW(w_lock, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);",
             "handle = CreateFileW(w_lock, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);",
             "FAIL: timeout 0 -> IM_BUSY"),
            ("drop_abandoned_cleanup",
             "if (DeleteFileW(w_full)) {",
             "if (false && DeleteFileW(w_full)) {",
             "FAIL: second cleanup removes remaining 1"),
            ("im_move_oom_collapse",
             "    if (!b) {\n        im_free(a);\n        return IM_NO_MEMORY;\n    }",
             "    if (!b) {\n        im_free(a);\n        return IM_FAILED;\n    }",
             "FAIL: im_move OOM on to returns IM_NO_MEMORY without moving"),
            ("disk_full_skip_prefix",
             "        } else if (ft_take_fault(IM_FILE_FAULT_DISK_FULL)) {\n            if (part > 1u) {",
             "        } else if (ft_take_fault(IM_FILE_FAULT_DISK_FULL)) {\n            if (false && part > 1u) {",
             "FAIL: IM_FILE_FAULT_DISK_FULL wrote 12B partial prefix"),
            ("observer_skip_flush_stage",
             "    if (good) {\n        ft_notify(IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE, path, stage_path);\n    }",
             "    if (false && good) {\n        ft_notify(IM_FILE_TX_AFTER_FLUSH_BEFORE_REPLACE, path, stage_path);\n    }",
             "FAIL: observer fired [1,2,3,4] in order"),
            ("observer_relocate_write_after_flush",
             "        ft_notify(IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH, path, stage_path);\n"
             "        if (!g_ft_in_observer) g_ft_stats.flush_calls++;\n"
             "        if (ft_take_fault(IM_FILE_FAULT_FLUSH)) {\n"
             "            good = false;\n"
             "        } else\n"
             "#endif\n"
             "        {\n"
             "            good = FlushFileBuffers(file) != 0;\n"
             "        }",
             "        if (!g_ft_in_observer) g_ft_stats.flush_calls++;\n"
             "        if (ft_take_fault(IM_FILE_FAULT_FLUSH)) {\n"
             "            good = false;\n"
             "        } else\n"
             "#endif\n"
             "        {\n"
             "            good = FlushFileBuffers(file) != 0;\n"
             "        }\n"
             "#ifdef IM_FILE_TEST_HOOKS\n"
             "        if (good) ft_notify(IM_FILE_TX_AFTER_WRITE_BEFORE_FLUSH, path, stage_path);\n"
             "#endif",
             "FAIL: observer fired [1,2,3,4] in order"),
            ("publish_skip_dup_check",
             "        for (size_t j = 0u; j < i; j++) {\n"
             "            if (ascii_ieq(en, entries[j].name)) return IM_INVALID;\n"
             "        }",
             "        for (size_t j = 0u; j < i; j++) { (void)j; }",
             "FAIL: duplicate check did not stage"),
            ("publish_skip_rollback_cleanup",
             "    } else if (!abandon_only) {\n"
             "        (void)remove_staged_dir_safe(stage_dir.data, entries, created_count);\n"
             "    }",
             "    } else if (!abandon_only) {\n"
             "        /* planted fault: skip staging cleanup */\n"
             "    }",
             "FAIL: no dest or leftover staging after output 1 DISK_FULL"),
            ("publish_skip_occupied_check",
             "    if (dest_attr != INVALID_FILE_ATTRIBUTES) {\n"
             "        im_free(w_dest);\n"
             "        im_free(abs_dir);\n"
             "        return (dest_attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0u ? IM_ACCESS_DENIED : IM_EXISTS;\n"
             "    }",
             "    if (false && dest_attr != INVALID_FILE_ATTRIBUTES) {\n"
             "        im_free(w_dest);\n"
             "        im_free(abs_dir);\n"
             "        return IM_EXISTS;\n"
             "    }",
             "FAIL: occupied dir returns IM_EXISTS"),
        ]
        with tempfile.TemporaryDirectory(prefix="fst_mut_") as td:
            tmp = Path(td)
            # First prove the unmodified control compiled identically passes self-test.
            ctrl_exe = tmp / "ctrl.exe"
            rc_ctrl_c, out_cc, err_cc = run_with_watchdog([
                cc, "-std=c23", "-O2", "-nostdlib", "-fno-builtin", "-DIM_FILE_TEST_HOOKS=1",
                "-include", str(BUILD / "generated" / "im_private.h"),
                "-I", str(ROOT / "include"),
                "-Wl,-u,impossible_start", "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                str(ROOT / "tests" / "fixtures" / "file_storage_test.c"),
                str(ROOT / "src" / "file.c"), str(ROOT / "src" / "text.c"),
                str(BUILD / "libImpossibleSDK.a"), str(BUILD / "generated" / "libim_win.a"),
                "-lkernel32", "-o", str(ctrl_exe),
            ])
            self.assertEqual(rc_ctrl_c, 0, f"control failed to compile:\n{out_cc}\n{err_cc}")
            ctrl_work = tmp / "work_ctrl"
            ctrl_work.mkdir()
            rc_ctrl_r, out_cr, err_cr = run_with_watchdog([str(ctrl_exe), "self-test", str(ctrl_work)])
            self.assertEqual(rc_ctrl_r, 0, f"unmodified control failed:\n{out_cr}\n{err_cr}")

            for name, old, new, expected_diag in mutations:
                self.assertIn(old, src_orig, f"mutation anchor missing: {name}")
                mut_c = tmp / f"file_{name}.c"
                mut_c.write_text(src_orig.replace(old, new, 1), encoding="utf-8")
                mut_exe = tmp / f"mut_{name}.exe"
                rc_c, out_c, err_c = run_with_watchdog([
                    cc, "-std=c23", "-O2", "-nostdlib", "-fno-builtin", "-DIM_FILE_TEST_HOOKS=1",
                    "-include", str(BUILD / "generated" / "im_private.h"),
                    "-I", str(ROOT / "include"),
                    "-Wl,-u,impossible_start", "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                    str(ROOT / "tests" / "fixtures" / "file_storage_test.c"),
                    str(mut_c), str(ROOT / "src" / "text.c"),
                    str(BUILD / "libImpossibleSDK.a"), str(BUILD / "generated" / "libim_win.a"),
                    "-lkernel32", "-o", str(mut_exe),
                ])
                self.assertEqual(rc_c, 0, f"mutation {name} failed to compile:\n{out_c}\n{err_c}")
                work = tmp / f"work_{name}"
                work.mkdir()
                rc_r, out_r, _ = run_with_watchdog([str(mut_exe), "self-test", str(work)])
                self.assertEqual(rc_r, 1, f"planted fault {name} expected exit 1, got {rc_r}:\n{out_r}")
                self.assertIn(expected_diag, out_r, f"planted fault {name} missed expected diagnostic:\n{out_r}")


if __name__ == "__main__":
    unittest.main()
