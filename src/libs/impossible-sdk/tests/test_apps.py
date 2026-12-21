"""A program in its own folder is built only with the SDK it pins."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import app_build
import app_json
import check_imports


def git(folder, *arguments):
    identity = ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "-c", "commit.gpgsign=false"]
    return subprocess.run(["git", "-C", str(folder), *identity, *arguments], capture_output=True, text=True, check=True).stdout.strip()


class Pin(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.sdk, self.program = Path(self.temp.name, "sdk"), Path(self.temp.name, "program")
        self.sdk.mkdir(), self.program.mkdir()
        git(self.sdk, "init", "-q")
        git(self.sdk, "config", "core.hooksPath", os.devnull)
        (self.sdk / "file").write_text("one")
        git(self.sdk, "add", "file")
        git(self.sdk, "commit", "-qm", "one")
        self.pin(git(self.sdk, "rev-parse", "HEAD"))

    def pin(self, commit):
        (self.program / "sdk.json").write_text(json.dumps({"commit": commit}))

    def sdk_used(self):
        return app_build.sdk_at(app_build.pinned(self.program), self.sdk, Path(self.temp.name, "cache"))

    def test_an_edit_git_was_told_not_to_see_is_not_used(self):
        git(self.sdk, "update-index", "--assume-unchanged", "file")
        (self.sdk / "file").write_text("two")
        self.assertEqual((self.sdk_used() / "file").read_text(), "one")

    def test_the_pinned_commit_is_used_after_the_sdk_moves_on_or_is_edited(self):
        (self.sdk / "file").write_text("two")
        self.assertEqual((self.sdk_used() / "file").read_text(), "one")
        git(self.sdk, "commit", "-qam", "two")
        self.assertEqual((self.sdk_used() / "file").read_text(), "one")

    def test_a_copy_that_was_changed_is_refused(self):
        (self.sdk / "file").write_text("two")
        for name in ("file", "extra"):
            copy = self.sdk_used()
            (copy / name).write_text("changed")
            self.assertRaisesRegex(SystemExit, "is not the SDK at that commit", self.sdk_used)
            (copy / name).write_text("one") if name == "file" else None

    def test_an_unknown_commit_a_short_or_a_missing_pin_is_refused(self):
        self.pin("0" * 40)
        self.assertRaisesRegex(SystemExit, "does not have the pinned commit", self.sdk_used)
        self.pin("abc")
        self.assertRaisesRegex(SystemExit, "not a full hash", self.sdk_used)
        (self.program / "sdk.json").unlink()
        self.assertRaisesRegex(SystemExit, "does not name a commit", self.sdk_used)

    def test_two_consecutive_pinned_snapshot_builds_keep_snapshot_immutable(self):
        # Running tools/app_build.py twice consecutively against a pinned SDK commit must
        # pass both times and leave zero generated files inside the immutable sdk-<commit> directory.
        import shutil
        sys.path.insert(0, str(ROOT / "tools"))
        import bootstrap as boot

        for part in boot.components() + boot.sources():
            if not boot.home(part).is_dir():
                self.skipTest(f"needs bootstrapped {part['name']} in {boot.tools_root()}")

        skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
        for folder in ("tools", "cmake", "abi", "include", "src", "ui", "parts", "fonts", "licenses"):
            shutil.copytree(ROOT / folder, self.sdk / folder, ignore=skip, dirs_exist_ok=True)
        for rel in ("toolchain.json", "parts.json"):
            shutil.copy2(ROOT / rel, self.sdk / rel)
        git(self.sdk, "add", "tools", "cmake", "abi", "include", "src", "ui", "parts", "fonts", "licenses", "toolchain.json", "parts.json")
        git(self.sdk, "commit", "-qm", "add sdk build tools and cxx part")
        commit = git(self.sdk, "rev-parse", "HEAD")
        self.pin(commit)
        (self.program / "main.cpp").write_text(
            '#include <impossible/base.h>\n#include <vector>\n'
            'extern "C" int im_main(void) { std::vector<int> v{1, 2, 3}; return v.size() == 3 ? 0 : 1; }\n',
            encoding="utf-8",
            newline="\n",
        )
        (self.program / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.28)\n"
            "project(pin_smoke LANGUAGES C CXX)\n"
            'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
            "add_executable(pin_smoke main.cpp)\n"
            "target_link_libraries(pin_smoke PRIVATE ImpossibleCxx)\n"
            "target_link_options(pin_smoke PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console -Wl,--gc-sections)\n",
            encoding="utf-8",
            newline="\n",
        )
        snap = boot.tools_root() / f"sdk-{commit}"
        self.addCleanup(shutil.rmtree, snap, True)
        out = Path(self.temp.name, "app_out")
        def run_kill_tree(cmd, timeout):
            import errno as _errno
            import signal
            sys.path.insert(0, str(self.sdk / "tools"))
            import private_desktop as _pd
            if cmd and _pd._is_windows_exe(cmd[0]):
                res = _pd.run(cmd, timeout=timeout, capture_output=True, text=True)
                return res.returncode, res.stdout or "", res.stderr or ""
            kw = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE, "text": True}
            if os.name == "nt":
                kw["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | getattr(subprocess, "CREATE_NO_WINDOW", 0)
            else:
                kw["start_new_session"] = True
            proc = subprocess.Popen(cmd, **kw)
            try:
                out_s, err_s = proc.communicate(timeout=timeout)
                return proc.returncode, out_s, err_s
            except BaseException:
                if os.name == "nt":
                    subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                else:
                    try:
                        os.killpg(proc.pid, signal.SIGKILL)
                    except OSError as exc:
                        if exc.errno != _errno.ESRCH:
                            raise
                proc.wait(timeout=10)
                if proc.stdout is not None:
                    proc.stdout.close()
                if proc.stderr is not None:
                    proc.stderr.close()
                raise

        import hashlib

        def snap_digest(root_dir):
            return {
                p.relative_to(root_dir).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                for p in sorted(root_dir.rglob("*")) if p.is_file()
            }

        expected_snap = None
        for _ in range(2):
            rc, out_s, err_s = run_kill_tree(
                [sys.executable, str(self.sdk / "tools/app_build.py"), str(self.program), "--no-test", "--out", str(out)],
                timeout=300,
            )
            self.assertEqual(rc, 0, err_s + out_s)
            self.assertTrue(snap.is_dir(), f"expected snapshot {snap}")
            self.assertTrue((out / "pin_smoke.exe").is_file(), "expected pin_smoke.exe built against ImpossibleCxx")
            self.assertFalse((snap / "build").exists(), "app_build must never write into immutable sdk-<commit> snapshot")
            # Verify the entire snapshot tree matches the pinned commit byte-for-byte after every build.
            app_build.sdk_at(commit, self.sdk, boot.tools_root())
            cur_snap = snap_digest(snap)
            if expected_snap is None:
                expected_snap = cur_snap
            else:
                self.assertEqual(cur_snap, expected_snap, "pinned snapshot files changed between consecutive builds")


class CxxProgramBuild(unittest.TestCase):
    """D09 T01 §8: impossible_add_program(... CXX ...), pinned compiler enforcement, tier checks, and app_build isolation."""

    @staticmethod
    def _run_kill_tree(cmd, timeout=180, env=None, cwd=None):
        import errno as _errno
        import signal
        tools_dir = str(Path(__file__).resolve().parents[1] / "tools")
        if tools_dir not in sys.path:
            sys.path.insert(0, tools_dir)
        import private_desktop as _pd
        if cmd and _pd._is_windows_exe(cmd[0]):
            res = _pd.run(cmd, cwd=cwd, env=env, timeout=timeout, capture_output=True, text=True)
            return res.returncode, res.stdout or "", res.stderr or ""
        kw = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE, "text": True, "env": env, "cwd": cwd}
        if os.name == "nt":
            kw["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | getattr(subprocess, "CREATE_NO_WINDOW", 0)
        else:
            kw["start_new_session"] = True
        proc = subprocess.Popen(cmd, **kw)
        try:
            out_s, err_s = proc.communicate(timeout=timeout)
            return proc.returncode, out_s, err_s
        except BaseException:
            if os.name == "nt":
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            else:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except OSError as exc:
                    if exc.errno != _errno.ESRCH:
                        raise
            proc.wait(timeout=10)
            if proc.stdout is not None:
                proc.stdout.close()
            if proc.stderr is not None:
                proc.stderr.close()
            raise

    @classmethod
    def _tools(cls):
        import bootstrap as boot
        exe = ".exe" if os.name == "nt" else ""
        parts = {p["name"]: boot.home(p) for p in boot.components()}
        srcs = {p["name"]: boot.home(p) for p in boot.sources()}
        return {
            "cmake": parts["cmake"] / "bin" / f"cmake{exe}",
            "ninja": parts["ninja"] / f"ninja{exe}",
            "llvm": parts["llvm-mingw"],
            "runtimes": srcs["llvm-runtimes"],
            "exe": exe,
        }

    def _require_tools(self):
        t = self._tools()
        for k in ("cmake", "ninja"):
            if not t[k].is_file():
                self.skipTest(f"needs bootstrapped {k}")
        if not t["llvm"].is_dir() or not t["runtimes"].is_dir():
            self.skipTest("needs bootstrapped llvm-mingw and llvm-runtimes")
        return t

    @staticmethod
    def _can_run_windows_pe():
        if os.name == "nt":
            return True
        return Path("/proc/sys/fs/binfmt_misc/WSLInterop").exists() or Path("/mnt/c/Windows/System32/cmd.exe").exists()

    def test_cxx_program_flags_prefix_maps_link_order_env_isolation_and_windows_run(self):
        t = self._require_tools()
        with tempfile.TemporaryDirectory() as td:
            # Directory with a space in its path to verify quoted -ffile-prefix-map arguments.
            app_dir = Path(td) / "my cxx app"
            app_dir.mkdir(parents=True)
            (app_dir / "main.cpp").write_text(
                "#if __cplusplus < 202302L\n"
                "#error expected C++23\n"
                "#endif\n"
                "#include <impossible/base.h>\n"
                "#include <charconv>\n"
                "#include <stdexcept>\n"
                "#include <string>\n"
                "static int check_runtime(void) {\n"
                "    char buf[32];\n"
                "    auto res = std::to_chars(buf, buf + sizeof(buf), 12345);\n"
                "    if (res.ec != std::errc{}) return 1;\n"
                "    std::string s(buf, res.ptr);\n"
                "    try { throw std::runtime_error(s); } catch (const std::runtime_error &e) {\n"
                "        return std::string(e.what()) == \"12345\" ? 0 : 2;\n"
                "    }\n"
                "}\n"
                "extern \"C\" int im_main(void) {\n"
                "    int rc = check_runtime();\n"
                "    if (rc == 0) (void)im_print(\"CXX_CMAKE_OK\\n\");\n"
                "    return rc;\n"
                "}\n",
                encoding="utf-8",
                newline="\n",
            )
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(CxxApp LANGUAGES C CXX)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(CxxApp CONSOLE CXX TIER 0 SOURCES main.cpp)\n",
                encoding="utf-8",
                newline="\n",
            )
            # Distinguish shipping SDK artifact from a sibling MSVC developer-tools build.
            msvc_dir = app_dir / "build" / "msvc"
            msvc_dir.mkdir(parents=True)
            msvc_dummy = b"MSVC_DEV_TOOLS_NOT_SHIPPING"
            (msvc_dir / "CxxApp.exe").write_bytes(msvc_dummy)

            # Pre-seed --out with stale generic AND Release shell flags in CMakeCache.txt and pass hostile env.
            out_dir = Path(td) / "reused_out"
            out_dir.mkdir()
            (out_dir / "CMakeCache.txt").write_text(
                "CMAKE_CXX_FLAGS:STRING=-DOLD_SEEDED_CXX_FLAG=1\n"
                "CMAKE_EXE_LINKER_FLAGS:STRING=-Wl,--old-seeded-ld-flag\n"
                "CMAKE_STATIC_LINKER_FLAGS:STRING=--old-seeded-ar-flag\n"
                "CMAKE_CXX_FLAGS_RELEASE:STRING=-O3 -DNDEBUG -DOLD_RELEASE_CXX_FLAG=1\n"
                "CMAKE_EXE_LINKER_FLAGS_RELEASE:STRING=-Wl,--old-release-ld-flag\n"
                "CMAKE_STATIC_LINKER_FLAGS_RELEASE:STRING=--old-release-ar-flag\n",
                encoding="utf-8",
                newline="\n",
            )
            hostile_env = {
                **os.environ,
                "CC": "/nonexistent/hostile-cc",
                "CXX": "/nonexistent/hostile-cxx",
                "CFLAGS": "-DHOSTILE_ENV_C=1",
                "CXXFLAGS": "-DHOSTILE_ENV_CXX=1",
                "LDFLAGS": "-Wl,--hostile-env-ld",
            }
            rc, out_s, err_s = self._run_kill_tree(
                [sys.executable, str(ROOT / "tools/app_build.py"), str(app_dir), "--any-sdk", "--no-test", "--out", str(out_dir)],
                timeout=300,
                env=hostile_env,
            )
            self.assertEqual(rc, 0, err_s + out_s)

            # Inspect build.ninja for all 10 public_cxx_flags, both -ffile-prefix-map args,
            # absence of seeded/hostile flags, and ImpossibleCxx first on the LINK_LIBRARIES line.
            ninja_text = (out_dir / "build.ninja").read_text(encoding="utf-8")
            self.assertNotIn("OLD_SEEDED_CXX_FLAG", ninja_text)
            self.assertNotIn("old-seeded-ld-flag", ninja_text)
            self.assertNotIn("old-seeded-ar-flag", ninja_text)
            self.assertNotIn("OLD_RELEASE_CXX_FLAG", ninja_text)
            self.assertNotIn("old-release-ld-flag", ninja_text)
            self.assertNotIn("old-release-ar-flag", ninja_text)
            self.assertNotIn("HOSTILE_ENV_CXX", ninja_text)
            self.assertNotIn("hostile-env-ld", ninja_text)

            rt_spec = json.loads((ROOT / "parts/cxx/runtime_sources.json").read_text(encoding="utf-8"))
            cxx_obj_idx = ninja_text.find("CMakeFiles/CxxApp.dir/main.cpp.obj")
            self.assertNotEqual(cxx_obj_idx, -1, "missing main.cpp.obj rule in build.ninja")
            cxx_block = ninja_text[cxx_obj_idx:cxx_obj_idx + 4000]
            for flag in rt_spec["public_cxx_flags"]:
                self.assertIn(flag, cxx_block, f"missing public_cxx_flag {flag} in CxxApp compile rule")
            src_posix = app_dir.resolve().as_posix()
            sdk_posix = ROOT.resolve().as_posix()
            self.assertIn(f"-ffile-prefix-map={src_posix}=.", cxx_block)
            self.assertIn(f"-ffile-prefix-map={sdk_posix}=sdk", cxx_block)

            link_idx = ninja_text.find("build CxxApp.exe:")
            self.assertNotEqual(link_idx, -1, "missing CxxApp.exe link rule in build.ninja")
            link_lines = ninja_text[link_idx:].splitlines()[1:]
            edge_bindings = []
            for ln in link_lines:
                if not ln.startswith("  "):
                    break
                edge_bindings.append(ln.strip())
            link_lib_lines = [ln for ln in edge_bindings if ln.startswith("LINK_LIBRARIES =")]
            self.assertTrue(link_lib_lines, f"missing LINK_LIBRARIES binding in CxxApp.exe edge: {edge_bindings}")
            link_libs = link_lib_lines[0]
            pos_cxx = link_libs.find("libImpossibleCxx.a")
            pos_parts = link_libs.find("libImpossibleParts.a")
            pos_ui = link_libs.find("libImpossibleUI.a")
            pos_sdk = link_libs.find("libImpossibleSDK.a")
            self.assertTrue(0 <= pos_cxx < pos_parts < pos_ui < pos_sdk,
                            f"expected ImpossibleCxx before Parts/UI/SDK in LINK_LIBRARIES: {link_libs}")

            exe_path = out_dir / "CxxApp.exe"
            self.assertTrue(exe_path.is_file())
            self.assertNotEqual(exe_path.read_bytes(), msvc_dummy)
            self.assertEqual((msvc_dir / "CxxApp.exe").read_bytes(), msvc_dummy)

            # Verify import check explicitly and execute on Windows when on a Windows host.
            rc_imp, out_imp, err_imp = self._run_kill_tree(
                [sys.executable, str(ROOT / "tools/check_imports.py"), str(exe_path), "--tier", "0"],
                timeout=30,
            )
            self.assertEqual(rc_imp, 0, err_imp + out_imp)
            if self._can_run_windows_pe():
                os.chmod(exe_path, 0o755)
                rc_run, out_run, err_run = self._run_kill_tree([str(exe_path)], timeout=30)
                self.assertEqual(rc_run, 0, err_run + out_run)
                self.assertIn("CXX_CMAKE_OK", out_run)

    def test_cxx_tier_checkpoint_window_run_passes_tier1_fails_tier0_and_plain_win32_fails_link(self):
        self._require_tools()
        with tempfile.TemporaryDirectory() as td:
            app_dir = Path(td) / "tier_app"
            app_dir.mkdir()
            (app_dir / "main.cpp").write_text(
                "#include <impossible/base.h>\n"
                "#include <impossible/window.h>\n"
                "extern \"C\" int im_main(void) {\n"
                "    im_window w = {.title = L\"Tier\", .width = 160, .height = 120};\n"
                "    return im_window_run(&w, true) ? 0 : 1;\n"
                "}\n",
                encoding="utf-8",
                newline="\n",
            )
            cmake_tpl = (
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(TierApp LANGUAGES C CXX)\n"
                'include("${{IMPOSSIBLE_SDK_DIR}}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(TierApp CONSOLE CXX TIER {tier} SOURCES main.cpp)\n"
            )
            # Same source succeeds at Tier 1.
            (app_dir / "CMakeLists.txt").write_text(cmake_tpl.format(tier=1), encoding="utf-8", newline="\n")
            out1 = Path(td) / "out_t1"
            rc1, o1, e1 = self._run_kill_tree(
                [sys.executable, str(ROOT / "tools/app_build.py"), str(app_dir), "--any-sdk", "--no-test", "--out", str(out1)],
                timeout=600,
            )
            self.assertEqual(rc1, 0, e1 + o1)
            self.assertTrue((out1 / "TierApp.exe").is_file())

            # Same source fails at Tier 0 with the exact tier-0 diagnostic.
            (app_dir / "CMakeLists.txt").write_text(cmake_tpl.format(tier=0), encoding="utf-8", newline="\n")
            out0 = Path(td) / "out_t0"
            rc0, o0, e0 = self._run_kill_tree(
                [sys.executable, str(ROOT / "tools/app_build.py"), str(app_dir), "--any-sdk", "--no-test", "--out", str(out0)],
                timeout=600,
            )
            self.assertNotEqual(rc0, 0, "expected Tier 0 build with im_window_run to fail")
            self.assertIn("user32.dll: CreateWindowExW is not in tier 0", o0 + e0)

            # A shipping C++ target calling plain GetSystemMetrics directly fails to link (no system import libs).
            raw_dir = Path(td) / "raw_win32_app"
            raw_dir.mkdir()
            (raw_dir / "main.cpp").write_text(
                "#include <impossible/base.h>\n"
                'extern "C" __declspec(dllimport) int GetSystemMetrics(int);\n'
                'extern "C" int im_main(void) { return GetSystemMetrics(0) > 0 ? 0 : 1; }\n',
                encoding="utf-8",
                newline="\n",
            )
            (raw_dir / "CMakeLists.txt").write_text(cmake_tpl.format(tier=1), encoding="utf-8", newline="\n")
            out_raw = Path(td) / "out_raw"
            rc_raw, o_raw, e_raw = self._run_kill_tree(
                [sys.executable, str(ROOT / "tools/app_build.py"), str(raw_dir), "--any-sdk", "--no-test", "--out", str(out_raw)],
                timeout=600,
            )
            self.assertNotEqual(rc_raw, 0, "shipping target calling plain GetSystemMetrics must fail to link")
            self.assertIn("GetSystemMetrics", o_raw + e_raw)
            self.assertIn("undefined symbol", (o_raw + e_raw).lower())

    def test_compiler_pin_payload_and_public_helper_refusals(self):
        import shutil
        t = self._require_tools()
        sdk_posix = ROOT.resolve().as_posix()

        def configure(proj_dir, build_dir, extra_args, use_toolchain=True, llvm_dir=None, runtimes_dir=None):
            cmd = [str(t["cmake"]), "-S", str(proj_dir), "-B", str(build_dir), "-G", "Ninja",
                   f"-DCMAKE_MAKE_PROGRAM={t['ninja']}",
                   f"-DPython3_EXECUTABLE={sys.executable}",
                   f"-DIMPOSSIBLE_SDK_DIR={sdk_posix}",
                   "-DCMAKE_BUILD_TYPE=Release"]
            if use_toolchain:
                cmd.append(f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}")
                cmd.append(f"-DIMPOSSIBLE_LLVM={llvm_dir if llvm_dir is not None else t['llvm']}")
            if runtimes_dir is not None:
                cmd.append(f"-DIMPOSSIBLE_LLVM_RUNTIMES={runtimes_dir}")
            cmd.extend(extra_args)
            return self._run_kill_tree(cmd, timeout=60)

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)

            # 1) Fake IMPOSSIBLE_LLVM root with runnable marker driver: prove driver writes marker
            #    when invoked directly, then assert configure refuses BEFORE invoking it.
            fake_llvm = td_path / "fake_llvm"
            (fake_llvm / "bin").mkdir(parents=True)
            marker = td_path / "driver_invoked.txt"
            if os.name == "nt":
                marker_src = td_path / "marker_drv.c"
                marker_src.write_text(
                    "#include <stdio.h>\n"
                    "int main(void) {\n"
                    f'    FILE *f = fopen("{marker.as_posix()}", "wb");\n'
                    '    if (f) { fputs("RAN\\n", f); fclose(f); }\n'
                    "    return 0;\n"
                    "}\n",
                    encoding="utf-8",
                    newline="\n",
                )
                marker_bin = td_path / "marker_drv.exe"
                rc_m, om, em = self._run_kill_tree(
                    [str(t["llvm"] / "bin/x86_64-w64-mingw32-clang.exe"), str(marker_src), "-o", str(marker_bin)],
                    timeout=60,
                )
                self.assertEqual(rc_m, 0, em + om)
                for name in ("clang", "x86_64-w64-mingw32-clang", "x86_64-w64-mingw32-clang++"):
                    shutil.copy2(marker_bin, fake_llvm / "bin" / f"{name}.exe")
            else:
                for name in ("clang", "x86_64-w64-mingw32-clang", "x86_64-w64-mingw32-clang++"):
                    drv = fake_llvm / "bin" / name
                    drv.write_text(f"#!/bin/sh\necho RAN > '{marker}'\nexit 0\n", encoding="utf-8", newline="\n")
                    os.chmod(drv, 0o755)
            probe_drv = fake_llvm / "bin" / f"x86_64-w64-mingw32-clang{t['exe']}"
            rc_p, op, ep = self._run_kill_tree([str(probe_drv)], timeout=30)
            self.assertEqual(rc_p, 0, ep + op)
            self.assertTrue(marker.is_file(), "marker driver self-check failed to create marker")
            marker.unlink()

            p1 = td_path / "p_fake_llvm"
            p1.mkdir()
            (p1 / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
            (p1 / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\nproject(P1 LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(P1 CONSOLE TIER 0 SOURCES main.c)\n",
                encoding="utf-8",
            )
            rc, o, e = configure(p1, td_path / "b_fake_llvm", [], llvm_dir=fake_llvm)
            self.assertNotEqual(rc, 0)
            self.assertIn("IMPOSSIBLE_LLVM is not the pinned llvm-mingw toolchain", o + e)
            self.assertFalse(marker.exists(), "unpinned driver must never be invoked before pin verification")

            # 2) Tampered compiler/linker payloads while receipt + wrappers match -> --verify-llvm refuses.
            import bootstrap as boot
            tc_data = json.loads((ROOT / "toolchain.json").read_text(encoding="utf-8"))
            host_key = "windows" if os.name == "nt" else "linux"
            llvm_runs = next(p for p in tc_data[host_key] if p["name"] == "llvm-mingw")["runs"]
            payload_rels = (
                ("bin/clang-23.exe", "bin/libc++.dll", "bin/libLLVM-23.dll")
                if os.name == "nt"
                else ("bin/ld.lld", "lib/libLLVM.so.23.1")
            )
            for idx_p, payload_rel in enumerate(payload_rels):
                tamper_llvm = td_path / f"tamper_llvm_{idx_p}"
                (tamper_llvm / "bin").mkdir(parents=True)
                (tamper_llvm / "lib").mkdir(parents=True)
                shutil.copy2(t["llvm"] / boot.PIN_RECEIPT, tamper_llvm / boot.PIN_RECEIPT)
                for rel in llvm_runs:
                    dst = tamper_llvm / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    if rel == payload_rel:
                        dst.write_bytes(b"TAMPERED_LLVM_PAYLOAD")
                    else:
                        os.symlink(t["llvm"] / rel, dst) if os.name != "nt" else shutil.copy2(t["llvm"] / rel, dst)
                rc_v, o_v, e_v = self._run_kill_tree(
                    [sys.executable, str(ROOT / "tools/bootstrap.py"), "--verify-llvm", str(tamper_llvm)],
                    timeout=30,
                )
                self.assertNotEqual(rc_v, 0, f"expected --verify-llvm to reject tampered {payload_rel}")
                self.assertIn(payload_rel.split("/")[-1], o_v + e_v)

            # 3) Installed i686-w64-mingw32-clang++ override -> refused (driver filename preserved).
            i686_cxx = t["llvm"] / "bin" / f"i686-w64-mingw32-clang++{t['exe']}"
            self.assertTrue(i686_cxx.is_file(), f"expected {i686_cxx} in pinned llvm-mingw")
            rc, o, e = configure(p1, td_path / "b_i686_cxx", [f"-DCMAKE_CXX_COMPILER={i686_cxx}"])
            self.assertNotEqual(rc, 0)
            self.assertIn("shipping targets require the pinned llvm-mingw compiler", o + e)

            # 4) C compiler override -> refused.
            i686_c = t["llvm"] / "bin" / f"i686-w64-mingw32-clang{t['exe']}"
            rc, o, e = configure(p1, td_path / "b_i686_c", [f"-DCMAKE_C_COMPILER={i686_c}"])
            self.assertNotEqual(rc, 0)
            self.assertIn("shipping targets require the pinned llvm-mingw compiler", o + e)

            # 5) Missing toolchain file -> refused with SDK diagnostic (before enable_language(RC)).
            rc, o, e = configure(p1, td_path / "b_no_tc", [], use_toolchain=False)
            self.assertNotEqual(rc, 0)
            self.assertIn("configure with -DCMAKE_TOOLCHAIN_FILE=", " ".join((o + e).split()))

            # 6) Shipping UNCHECKED (without CXX and with CXX) and external impossible_add_test_program -> refused.
            for idx, kw in enumerate(("", "CXX ")):
                pu = td_path / f"p_unchecked_{idx}"
                pu.mkdir()
                src_name = "main.cpp" if kw else "main.c"
                (pu / src_name).write_text('extern "C" int im_main(void) { return 0; }\n' if kw else "int im_main(void) { return 0; }\n", encoding="utf-8")
                (pu / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 4.0)\nproject(PU LANGUAGES C CXX)\n"
                    'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                    f"impossible_add_program(PU CONSOLE {kw}UNCHECKED SOURCES {src_name})\n",
                    encoding="utf-8",
                )
                rc, o, e = configure(pu, td_path / f"b_unchecked_{idx}", [], runtimes_dir=t["runtimes"])
                self.assertNotEqual(rc, 0)
                self.assertIn("UNCHECKED is not allowed on impossible_add_program", o + e)

            pt = td_path / "p_ext_test"
            pt.mkdir()
            (pt / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
            (pt / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\nproject(PT LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_test_program(PT CONSOLE TIER 0 SOURCES main.c)\n",
                encoding="utf-8",
            )
            rc, o, e = configure(pt, td_path / "b_ext_test", [], runtimes_dir=t["runtimes"])
            self.assertNotEqual(rc, 0)
            self.assertIn("impossible_add_test_program is reserved for internal SDK test fixtures", o + e)

            # 7) C++ sources without CXX keyword: uncommon suffix (main.c++) AND explicit LANGUAGE CXX property.
            p_ext = td_path / "p_no_cxx_ext"
            p_ext.mkdir()
            (p_ext / "main.c++").write_text('extern "C" int im_main(void) { return 0; }\n', encoding="utf-8")
            (p_ext / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\nproject(PExt LANGUAGES C CXX)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(PExt CONSOLE TIER 0 SOURCES main.c++)\n",
                encoding="utf-8",
            )
            rc, o, e = configure(p_ext, td_path / "b_no_cxx_ext", [], runtimes_dir=t["runtimes"])
            self.assertNotEqual(rc, 0)
            self.assertIn("C++ sources require the CXX keyword", o + e)

            p_prop = td_path / "p_no_cxx_prop"
            p_prop.mkdir()
            (p_prop / "main.c").write_text('extern "C" int im_main(void) { return 0; }\n', encoding="utf-8")
            (p_prop / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\nproject(PProp LANGUAGES C CXX)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "set_source_files_properties(main.c PROPERTIES LANGUAGE CXX)\n"
                "impossible_add_program(PProp CONSOLE TIER 0 SOURCES main.c)\n",
                encoding="utf-8",
            )
            rc, o, e = configure(p_prop, td_path / "b_no_cxx_prop", [], runtimes_dir=t["runtimes"])
            self.assertNotEqual(rc, 0)
            self.assertIn("C++ sources require the CXX keyword", o + e)

            # 7b) Late target_sources() .cpp added after impossible_add_program without CXX -> build fails.
            p_late = td_path / "p_late_cxx"
            p_late.mkdir()
            (p_late / "main.c").write_text("extern int extra_fn(void); int im_main(void) { return extra_fn(); }\n", encoding="utf-8")
            (p_late / "extra.cpp").write_text('extern "C" int extra_fn(void) { return 0; }\n', encoding="utf-8")
            (p_late / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\nproject(PLate LANGUAGES C CXX)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(PLate CONSOLE TIER 0 SOURCES main.c)\n"
                "target_sources(PLate PRIVATE extra.cpp)\n",
                encoding="utf-8",
            )
            b_late = td_path / "b_late_cxx"
            rc_lc, o_lc, e_lc = configure(p_late, b_late, [], runtimes_dir=t["runtimes"])
            self.assertEqual(rc_lc, 0, e_lc + o_lc)
            rc_lb, o_lb, e_lb = self._run_kill_tree([str(t["cmake"]), "--build", str(b_late)], timeout=60)
            self.assertNotEqual(rc_lb, 0, "late target_sources() .cpp without CXX must fail build")
            self.assertIn("C++ sources require the CXX keyword in impossible_add_program", o_lb + e_lb)

            # 8) CXX without materialized runtime -> refused; supplying IMPOSSIBLE_LLVM_RUNTIMES -> configures cleanly.
            iso_sdk = td_path / "iso_sdk"
            skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
            for folder in ("cmake", "abi", "include", "src", "ui", "parts", "tools"):
                shutil.copytree(ROOT / folder, iso_sdk / folder, ignore=skip)
            shutil.copy2(ROOT / "toolchain.json", iso_sdk / "toolchain.json")
            shutil.copy2(ROOT / "parts.json", iso_sdk / "parts.json")
            p_rt = td_path / "p_no_rt"
            p_rt.mkdir()
            (p_rt / "main.cpp").write_text('extern "C" int im_main(void) { return 0; }\n', encoding="utf-8")
            (p_rt / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\nproject(PRt LANGUAGES C CXX)\n"
                f'include("{iso_sdk.as_posix()}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(PRt CONSOLE CXX TIER 0 SOURCES main.cpp)\n",
                encoding="utf-8",
            )
            rc_no_rt, o_nr, e_nr = self._run_kill_tree(
                [str(t["cmake"]), "-S", str(p_rt), "-B", str(td_path / "b_no_rt"), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={t['ninja']}",
                 f"-DCMAKE_TOOLCHAIN_FILE={iso_sdk / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={t['llvm']}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 "-DCMAKE_BUILD_TYPE=Release"],
                timeout=60,
            )
            self.assertNotEqual(rc_no_rt, 0)
            self.assertIn("CXX requires ImpossibleCxx", o_nr + e_nr)

            rc_ok_rt, o_or, e_or = self._run_kill_tree(
                [str(t["cmake"]), "-S", str(p_rt), "-B", str(td_path / "b_ok_rt"), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={t['ninja']}",
                 f"-DCMAKE_TOOLCHAIN_FILE={iso_sdk / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={t['llvm']}",
                 f"-DIMPOSSIBLE_LLVM_RUNTIMES={t['runtimes']}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 "-DCMAKE_BUILD_TYPE=Release"],
                timeout=60,
            )
            self.assertEqual(rc_ok_rt, 0, e_or + o_or)


class CxxProofSample(unittest.TestCase):
    """D09 T01 §9: C++23 proof sample (module, 2-frame unwind, 2-thread TLS, static ctor/dtor, tier 0, negative mutants)."""

    EXPECTED_LINES = [
        "STATIC_CTOR_BEFORE_MAIN",
        "MODULE:49",
        "DTOR_BEFORE_CATCH",
        "CATCH_AFTER_DTOR",
        "TLS:t1=101,t2=202",
        "IM_MAIN_DONE",
        "STATIC_DTOR_AFTER_MAIN",
    ]

    @staticmethod
    def _assert_ddi_module_contract(obj_dir):
        mod_ddi_files = list(obj_dir.rglob("module.cppm.obj.ddi"))
        main_ddi_files = list(obj_dir.rglob("main.cpp.obj.ddi"))
        if not mod_ddi_files or not main_ddi_files:
            raise AssertionError(f"missing P1689 .ddi files under {obj_dir}: mod={mod_ddi_files} main={main_ddi_files}")
        mod_data = json.loads(mod_ddi_files[0].read_text(encoding="utf-8"))
        main_data = json.loads(main_ddi_files[0].read_text(encoding="utf-8"))
        provides = [p.get("logical-name") for r in mod_data.get("rules", []) for p in r.get("provides", [])]
        requires = [q.get("logical-name") for r in main_data.get("rules", []) for q in r.get("requires", [])]
        if "impossible.sample" not in provides:
            raise AssertionError(f"module.cppm does not provide impossible.sample: {mod_data}")
        if "impossible.sample" not in requires:
            raise AssertionError(f"main.cpp does not require impossible.sample: {main_data}")

    @staticmethod
    def _assert_tier0_and_no_ms_crt(exe_path):
        import check_imports
        rc, out_s, err_s = CxxProgramBuild._run_kill_tree(
            [sys.executable, str(ROOT / "tools/check_imports.py"), str(exe_path), "--tier", "0"],
            timeout=30,
        )
        if rc != 0:
            raise AssertionError(f"check_imports --tier 0 failed on {exe_path}: {err_s}{out_s}")
        imports = list(check_imports.Image(exe_path.read_bytes()).imports())
        dlls = sorted({dll.lower() for dll, _ in imports})
        bad_prefixes = ("vcruntime", "msvcp", "ucrtbase", "msvcrt", "api-ms-win-crt")
        bad = [d for d in dlls if d.startswith(bad_prefixes)]
        if bad:
            raise AssertionError(f"{exe_path} imports Microsoft runtime DLLs: {bad}")

    def test_sdk_built_hello_cxx_artifact_imports_modules_and_windows_run(self):
        # Must NOT require bootstrapped build tools in IMPOSSIBLE_TOOLS so tools/prove.py .
        # on a fresh Windows account always verifies and executes the WSL-built artifact.
        import bootstrap as boot
        sdk_build = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / boot.host()))
        sdk_exe = sdk_build / "hello-cxx.exe"
        self.assertTrue(sdk_exe.is_file(), f"expected {sdk_exe} from SDK build")
        self._assert_ddi_module_contract(sdk_build / "CMakeFiles/hello-cxx.dir")
        self._assert_tier0_and_no_ms_crt(sdk_exe)
        if CxxProgramBuild._can_run_windows_pe():
            os.chmod(sdk_exe, 0o755)
            rc, out_s, err_s = CxxProgramBuild._run_kill_tree([str(sdk_exe)], timeout=30)
            self.assertEqual(rc, 0, f"SDK hello-cxx.exe failed (rc={rc}): {err_s}{out_s}")
            self.assertEqual(out_s.splitlines(), self.EXPECTED_LINES)

    def test_external_app_out_of_tree_module_scanner_pin_and_negative_checkpoints(self):
        import shutil
        t = CxxProgramBuild._tools()
        for k in ("cmake", "ninja"):
            if not t[k].is_file():
                self.skipTest(f"needs bootstrapped {k}")
        if not t["llvm"].is_dir() or not t["runtimes"].is_dir():
            self.skipTest("needs bootstrapped llvm-mingw and llvm-runtimes")

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)

            # 1) Build samples/cxx/ like an external app with nested out-of-tree modules
            #    (../shared/module.cppm and ../shared/detail/helper.cppm) via tools/app_build.py.
            shared_dir = td_path / "shared"
            detail_dir = shared_dir / "detail"
            detail_dir.mkdir(parents=True)
            shutil.copy2(ROOT / "samples/cxx/module.cppm", shared_dir / "module.cppm")
            (detail_dir / "helper.cppm").write_text(
                "export module impossible.sample.detail;\nexport int sample_detail_zero() { return 0; }\n",
                encoding="utf-8",
                newline="\n",
            )
            app_dir = td_path / "cxx_sample_app"
            app_dir.mkdir()
            shutil.copy2(ROOT / "samples/cxx/main.cpp", app_dir / "main.cpp")
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(HelloCxxApp LANGUAGES C CXX)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(hello-cxx CONSOLE CXX TIER 0 SOURCES main.cpp ../shared/module.cppm ../shared/detail/helper.cppm)\n",
                encoding="utf-8",
                newline="\n",
            )
            app_out = td_path / "app_out"
            rc, o, e = CxxProgramBuild._run_kill_tree(
                [sys.executable, str(ROOT / "tools/app_build.py"), str(app_dir), "--any-sdk", "--no-test", "--out", str(app_out)],
                timeout=300,
            )
            self.assertEqual(rc, 0, e + o)
            app_exe = app_out / "hello-cxx.exe"
            self.assertTrue(app_exe.is_file())
            self._assert_ddi_module_contract(app_out / "CMakeFiles/hello-cxx.dir")
            self._assert_tier0_and_no_ms_crt(app_exe)
            rules_text = (app_out / "CMakeFiles/rules.ninja").read_text(encoding="utf-8")
            self.assertIn(f"clang-scan-deps{t['exe']}", rules_text)
            self.assertNotIn("x86_64-w64-mingw32-clang-scan-deps", rules_text)
            if CxxProgramBuild._can_run_windows_pe():
                os.chmod(app_exe, 0o755)
                rc_r, out_r, err_r = CxxProgramBuild._run_kill_tree([str(app_exe)], timeout=30)
                self.assertEqual(rc_r, 0, f"app hello-cxx.exe failed (rc={rc_r}): {err_r}{out_r}")
                self.assertEqual(out_r.splitlines(), self.EXPECTED_LINES)

            # 2) Scanner override refusal: overriding CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS is refused.
            rc_so, o_so, e_so = CxxProgramBuild._run_kill_tree(
                [str(t["cmake"]), "-S", str(app_dir), "-B", str(td_path / "b_scan_override"), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={t['ninja']}",
                 f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_SDK_DIR={ROOT.resolve().as_posix()}",
                 f"-DIMPOSSIBLE_LLVM={t['llvm']}",
                 f"-DIMPOSSIBLE_LLVM_RUNTIMES={t['runtimes']}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 f"-DCMAKE_CXX_COMPILER_CLANG_SCAN_DEPS={t['llvm'] / 'bin' / ('x86_64-w64-mingw32-clang-scan-deps' + t['exe'])}",
                 "-DCMAKE_BUILD_TYPE=Release"],
                timeout=60,
            )
            self.assertNotEqual(rc_so, 0, "overriding CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS must be refused")
            self.assertIn("shipping targets require the pinned llvm-mingw compiler", o_so + e_so)

            # 3) Negative checkpoint 1: narrow single-token catch mutation (runtime_error -> logic_error)
            #    so the thrown std::runtime_error escapes uncaught after printing pre-throw markers.
            mut_catch_dir = td_path / "mut_nocatch"
            mut_catch_dir.mkdir()
            shutil.copy2(ROOT / "samples/cxx/module.cppm", mut_catch_dir / "module.cppm")
            orig_src = (ROOT / "samples/cxx/main.cpp").read_text(encoding="utf-8")
            target_catch = "catch (const std::runtime_error &e)"
            self.assertIn(target_catch, orig_src)
            (mut_catch_dir / "main.cpp").write_text(
                orig_src.replace(target_catch, "catch (const std::logic_error &e)", 1),
                encoding="utf-8",
                newline="\n",
            )
            (mut_catch_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(MutNoCatch LANGUAGES C CXX)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(mut-nocatch CONSOLE CXX TIER 0 SOURCES main.cpp module.cppm)\n",
                encoding="utf-8",
                newline="\n",
            )
            mut_catch_out = td_path / "mut_nocatch_out"
            rc_mc, o_mc, e_mc = CxxProgramBuild._run_kill_tree(
                [sys.executable, str(ROOT / "tools/app_build.py"), str(mut_catch_dir), "--any-sdk", "--no-test", "--out", str(mut_catch_out)],
                timeout=300,
            )
            self.assertEqual(rc_mc, 0, e_mc + o_mc)
            if CxxProgramBuild._can_run_windows_pe():
                mut_exe = mut_catch_out / "mut-nocatch.exe"
                os.chmod(mut_exe, 0o755)
                rc_mr, out_mr, _err_mr = CxxProgramBuild._run_kill_tree([str(mut_exe)], timeout=90)
                self.assertNotEqual(rc_mr, 0, "uncaught exception mutant must exit non-zero")
                lines_mr = out_mr.splitlines()
                self.assertIn("STATIC_CTOR_BEFORE_MAIN", lines_mr)
                self.assertIn("MODULE:49", lines_mr)
                self.assertNotIn("CATCH_AFTER_DTOR", lines_mr)

            # 4) Negative checkpoint 2: drop -femulated-tls from parts/cxx/runtime_sources.json in a
            #    disposable SDK copy -> verify -femulated-tls absent from sample compile command and build fails on TLS.
            mut_sdk = td_path / "mut_sdk"
            skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
            for folder in ("cmake", "abi", "include", "src", "ui", "parts", "tools"):
                shutil.copytree(ROOT / folder, mut_sdk / folder, ignore=skip)
            shutil.copy2(ROOT / "toolchain.json", mut_sdk / "toolchain.json")
            shutil.copy2(ROOT / "parts.json", mut_sdk / "parts.json")
            rt_path = mut_sdk / "parts/cxx/runtime_sources.json"
            rt_data = json.loads(rt_path.read_text(encoding="utf-8"))
            self.assertIn("-femulated-tls", rt_data["public_cxx_flags"])
            rt_data["public_cxx_flags"] = [f for f in rt_data["public_cxx_flags"] if f != "-femulated-tls"]
            rt_path.write_text(json.dumps(rt_data, indent=2) + "\n", encoding="utf-8", newline="\n")

            mut_tls_out = td_path / "mut_tls_out"
            rc_tc, o_tc, e_tc = CxxProgramBuild._run_kill_tree(
                [str(t["cmake"]), "-S", str(app_dir), "-B", str(mut_tls_out), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={t['ninja']}",
                 f"-DCMAKE_TOOLCHAIN_FILE={mut_sdk / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_SDK_DIR={mut_sdk.as_posix()}",
                 f"-DIMPOSSIBLE_LLVM={t['llvm']}",
                 f"-DIMPOSSIBLE_LLVM_RUNTIMES={t['runtimes']}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 "-DCMAKE_BUILD_TYPE=Release"],
                timeout=120,
            )
            self.assertEqual(rc_tc, 0, e_tc + o_tc)
            ninja_tls = (mut_tls_out / "build.ninja").read_text(encoding="utf-8")
            main_idx = ninja_tls.find("CMakeFiles/hello-cxx.dir/main.cpp.obj:")
            self.assertNotEqual(main_idx, -1)
            main_bindings = []
            for ln in ninja_tls[main_idx:].splitlines()[1:]:
                if not ln.startswith("  "):
                    break
                main_bindings.append(ln)
            self.assertNotIn("-femulated-tls", "\n".join(main_bindings))

            rc_tb, o_tb, e_tb = CxxProgramBuild._run_kill_tree(
                [str(t["cmake"]), "--build", str(mut_tls_out), "--target", "hello-cxx"],
                timeout=300,
            )
            self.assertNotEqual(rc_tb, 0, "dropping -femulated-tls must fail the sample build")
            combined_tb = o_tb + e_tb
            self.assertTrue(
                ("_tls_index" in combined_tb) or ("uses thread-local storage" in combined_tb),
                f"expected TLS-specific failure when -femulated-tls is dropped, got:\n{combined_tb}",
            )


class AppJsonFormat(unittest.TestCase):
    """D08 T01 §2: app.json schema, fixtures, needs, multi-program associations, and --all reporting."""

    def test_60_case_table_in_fixtures_is_judged_right(self):
        cases = json.loads((ROOT / "tests/fixtures/apps/cases.json").read_text(encoding="utf-8"))
        self.assertGreaterEqual(len(cases), 60)
        for case in cases:
            with self.subTest(case=case["id"]):
                faults = app_json.validate_data(case["data"])
                if case["expect"] == "pass":
                    self.assertEqual(faults, [], f"{case['id']} unexpectedly failed: {faults}")
                else:
                    self.assertTrue(faults, f"{case['id']} unexpectedly passed")
                    fields = [field for field, _ in faults]
                    self.assertIn(case["expect_field"], fields, f"{case['id']} faults: {faults}")

    def test_fixed_good_and_bad_fixture_files_in_clone(self):
        good_dir = ROOT / "tests/fixtures/apps/good"
        bad_dir = ROOT / "tests/fixtures/apps/bad"
        good_files = sorted(good_dir.glob("*.json"))
        bad_files = sorted(bad_dir.glob("*.json"))
        self.assertGreaterEqual(len(good_files), 4)
        self.assertGreaterEqual(len(bad_files), 5)

        for path in good_files:
            with self.subTest(good=path.name):
                loaded = app_json.load_file(path)
                self.assertIsInstance(loaded, dict)

        for path in bad_files:
            with self.subTest(bad=path.name):
                data, faults = app_json.validate_file(path)
                self.assertIsNone(data)
                self.assertTrue(faults, f"{path.name} should have failed")

        # Duplicate JSON keys must be caught from raw bytes, not lost by json.loads.
        _, dup_faults = app_json.validate_file(bad_dir / "duplicate-key.json")
        self.assertTrue(any(f == "$" and "duplicate JSON key" in m for f, m in dup_faults), dup_faults)

        # Heliograph's exact needs declaration passes unchanged through the public loader.
        helio = app_json.load_file(good_dir / "heliograph.json")
        self.assertEqual(
            helio["needs"],
            [{
                "id": "heliograph-queue",
                "what": "The OS Neon driver takes its next job with helio take --kind request --lane neon-a --json, not a queue folder.",
            }],
        )

        # Unpaired surrogate in parsed dict must be refused as non-UTF-8 printable text.
        surrogate_faults = app_json.validate_data({
            "name": "Demo", "label": "A\ud800B", "version": "0.1.0", "tier": 0, "opens": [], "needs": [],
        })
        self.assertTrue(any(f == "label" for f, _ in surrogate_faults), surrogate_faults)

        # Multi-program fixture assigns each file association to its owning executable.
        recto = app_json.load_file(good_dir / "recto-multi.json")
        entries = app_json.program_entries(recto)
        self.assertEqual([(e["name"], e["entry"], e["tier"]) for e in entries], [("Recto", "Recto.exe", 1), ("recto-cli", "recto-cli.exe", 0)])
        assocs = app_json.file_associations(recto)
        self.assertEqual(len(assocs), 1)
        self.assertEqual(assocs[0]["ext"], ".pdf")
        self.assertEqual(assocs[0]["owner"], "Recto.exe")
        self.assertEqual(assocs[0]["program"], "Recto")

    def test_all_folder_reporter_names_file_and_field_and_skips_nested(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Good app
            (root / "GoodApp").mkdir()
            (root / "GoodApp/app.json").write_text(
                (ROOT / "tests/fixtures/apps/good/minimal.json").read_text(encoding="utf-8"),
                encoding="utf-8",
            )
            # Unrelated directory without app.json
            (root / "OtherDir").mkdir()
            # Nested intentionally bad fixture (must NOT be scanned by --all)
            (root / "SDK/tests/fixtures/apps/bad").mkdir(parents=True)
            (root / "SDK/tests/fixtures/apps/bad/app.json").write_text("{not json", encoding="utf-8")

            # Clean folder with only GoodApp passes
            ok_run = subprocess.run(
                [sys.executable, str(ROOT / "tools/app_json.py"), "--all", str(root)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(ok_run.returncode, 0, ok_run.stdout + ok_run.stderr)
            self.assertIn("checked 1 files, 0 faults", ok_run.stdout)

            # Add one app with multiple schema faults and one with malformed JSON
            (root / "MultiFault").mkdir()
            (root / "MultiFault/app.json").write_text(
                json.dumps({"name": "bad", "label": "", "version": "1.0", "tier": True, "opens": ["png"], "needs": []}),
                encoding="utf-8",
            )
            (root / "Malformed").mkdir()
            (root / "Malformed/app.json").write_text('{"name": "A", "name": "B"}', encoding="utf-8")

            bad_run = subprocess.run(
                [sys.executable, str(ROOT / "tools/app_json.py"), "--all", str(root)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bad_run.returncode, 1)
            multi_path = str(root / "MultiFault" / "app.json")
            malformed_path = str(root / "Malformed" / "app.json")
            self.assertIn(f"{multi_path}: name:", bad_run.stdout)
            self.assertIn(f"{multi_path}: version:", bad_run.stdout)
            self.assertIn(f"{multi_path}: tier:", bad_run.stdout)
            self.assertIn(f"{malformed_path}: $: duplicate JSON key 'name'", bad_run.stdout)
            self.assertNotIn("fixtures", bad_run.stdout)
            self.assertIn("checked 3 files,", bad_run.stdout)

            # Escaped unpaired surrogate in an unknown JSON key must exit 1 cleanly without UnicodeEncodeError.
            surr_file = root / "SurrKey.json"
            surr_file.write_text('{"\\ud800": 0}', encoding="utf-8")
            surr_run = subprocess.run(
                [sys.executable, str(ROOT / "tools/app_json.py"), str(surr_file)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(surr_run.returncode, 1)
            self.assertIn("unknown top-level key", surr_run.stdout)
            self.assertNotIn("UnicodeEncodeError", surr_run.stderr)

            # Metadata lookup failure on a visible child entry must record a $ fault and continue.
            orig_stat = os.stat
            broken_child = root / "OtherDir"

            def flaky_stat(path, *a, **kw):
                if Path(path) == broken_child:
                    raise PermissionError(13, "Permission denied", str(path))
                return orig_stat(path, *a, **kw)

            os.stat = flaky_stat
            try:
                _, disc_faults = app_json.check_folder(root)
            finally:
                os.stat = orig_stat
            self.assertTrue(
                any(p == broken_child and f == "$" and "cannot inspect directory" in m for p, f, m in disc_faults),
                disc_faults,
            )

            # Inaccessible sibling directory records a $ fault without aborting readable siblings.
            if os.name != "nt" and hasattr(os, "geteuid") and os.geteuid() != 0:
                locked = root / "LockedDir"
                locked.mkdir()
                (locked / "app.json").write_text("{}", encoding="utf-8")
                locked.chmod(0o000)
                try:
                    locked_run = subprocess.run(
                        [sys.executable, str(ROOT / "tools/app_json.py"), "--all", str(root)],
                        capture_output=True, text=True, timeout=60,
                    )
                finally:
                    locked.chmod(0o755)
                self.assertEqual(locked_run.returncode, 1)
                self.assertIn(f"{locked}: $: cannot inspect directory", locked_run.stdout)
                self.assertIn(f"{multi_path}: name:", locked_run.stdout)


class AppBuildTierMeasurement(unittest.TestCase):
    """D08 T01 §2: app_build.py measures per-executable tier, rejects stale/missing/forbidden executables, and honors SDK pin."""

    _TIER0_SRC = "#include <impossible/base.h>\nint im_main(void) { return 0; }\n"
    _TIER1_SRC = (
        "#include <impossible/base.h>\n"
        "#include <impossible/window.h>\n"
        "static void paint(im_window *w, im_canvas *c) { (void)w; (void)c; }\n"
        "int im_main(void) {\n"
        "    im_window w = {0};\n"
        "    w.title = L\"Tier1\";\n"
        "    w.width = 100;\n"
        "    w.height = 100;\n"
        "    w.paint = paint;\n"
        "    return im_window_run(&w, true) ? 0 : 1;\n"
        "}\n"
    )

    def _run_app_build(self, app_dir, out_dir, *, any_sdk=True, sdk_root=ROOT):
        cmd = [sys.executable, str(sdk_root / "tools/app_build.py"), str(app_dir), "--no-test", "--out", str(out_dir)]
        if any_sdk:
            cmd.append("--any-sdk")
        rc, out_s, err_s = CxxProgramBuild._run_kill_tree(cmd, timeout=300)
        return subprocess.CompletedProcess(cmd, rc, out_s, err_s)

    def test_norm_graph_path_preserves_case_across_separators(self):
        self.assertEqual(app_build._norm_graph_path(r"bin\recto-cli.exe"), "bin/recto-cli.exe")
        self.assertEqual(app_build._norm_graph_path(r".\Bin\Recto-Cli.exe"), "Bin/Recto-Cli.exe")
        self.assertNotEqual(
            app_build._norm_graph_path(r"bin\recto-cli.exe"),
            app_build._norm_graph_path("Bin/Recto-Cli.exe"),
        )

    def test_single_and_multi_program_tier_measurement_and_refusals(self):
        """Reuse one build directory across single-program and multi-program tier checks to avoid rebuilding SDK libraries."""
        with tempfile.TemporaryDirectory() as tmp:
            app_dir = Path(tmp, "TierApp")
            app_dir.mkdir()
            (app_dir / "gui.c").write_text(self._TIER1_SRC, encoding="utf-8", newline="\n")
            (app_dir / "cli.c").write_text(self._TIER0_SRC, encoding="utf-8", newline="\n")
            # CMake ceiling is TIER 2 so CMake itself passes and app_build.py's manifest check is reached for 0, 1, and 2.
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(TierApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(TierApp WINDOW TIER 2 SOURCES gui.c)\n",
                encoding="utf-8", newline="\n",
            )
            out = Path(tmp, "out")

            def write_manifest(tier):
                (app_dir / "app.json").write_text(
                    json.dumps({"name": "TierApp", "label": "Tier App", "version": "0.1.0", "tier": tier, "opens": [], "needs": []}),
                    encoding="utf-8", newline="\n",
                )

            # Exact match (declared 1 == measured 1) passes.
            write_manifest(1)
            ok = self._run_app_build(app_dir, out)
            self.assertEqual(ok.returncode, 0, ok.stderr + ok.stdout)

            # Above declared tier (declared 0 < measured 1) fails naming program, exe, tiers, and offending DLL+function.
            write_manifest(0)
            above = self._run_app_build(app_dir, out)
            self.assertNotEqual(above.returncode, 0)
            self.assertIn("TierApp: TierApp.exe: measured tier 1 is above declared tier 0", above.stderr)
            self.assertIn("user32.dll:", above.stderr)
            self.assertIn("is not in tier 0", above.stderr)

            # Single tiers.load per measure_tier call and call-time TIERS override in check_imports.
            import tiers as tiers_mod
            exe_bytes = (out / "TierApp.exe").read_bytes()
            orig_load = tiers_mod.load
            load_calls = []

            def counted_load(path=tiers_mod.DEFAULT_PATH):
                load_calls.append(path)
                return orig_load(path)

            tiers_mod.load = counted_load
            try:
                measured_t, reasons_t = check_imports.measure_tier(exe_bytes)
            finally:
                tiers_mod.load = orig_load
            self.assertEqual((measured_t, reasons_t), (1, []))
            self.assertEqual(len(load_calls), 1, f"expected 1 tiers.load call, got {len(load_calls)}")

            orig_tiers = check_imports.TIERS
            check_imports.TIERS = Path(tmp, "missing-tiers.json")
            try:
                with self.assertRaises(tiers_mod.TiersError):
                    check_imports.problems(exe_bytes, 0)
            finally:
                check_imports.TIERS = orig_tiers

            # Below declared tier (declared 2 > measured 1) fails naming program, exe, and tiers.
            write_manifest(2)
            below = self._run_app_build(app_dir, out)
            self.assertNotEqual(below.returncode, 0)
            self.assertIn("TierApp: TierApp.exe: measured tier 1 is below declared tier 2", below.stderr)

            # Multi-program (Recto=1, recto-cli=0) in the SAME out directory reuses all compiled SDK libraries.
            cmake_two = (
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(TierApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(Recto WINDOW TIER 1 SOURCES gui.c)\n"
                "impossible_add_program(recto-cli CONSOLE TIER 1 SOURCES cli.c)\n"
            )
            (app_dir / "CMakeLists.txt").write_text(cmake_two, encoding="utf-8", newline="\n")
            manifest = {
                "name": "Recto",
                "label": "Recto",
                "version": "0.1.0",
                "opens": [],
                "needs": [],
                "programs": [
                    {"name": "Recto", "entry": "Recto.exe", "tier": 1, "opens": [{"ext": ".pdf", "label": "PDF"}]},
                    {"name": "recto-cli", "entry": "recto-cli.exe", "tier": 0, "opens": []},
                ],
            }
            (app_dir / "app.json").write_text(json.dumps(manifest), encoding="utf-8", newline="\n")

            # Both match their own tiers (Recto=1, recto-cli=0), including case-insensitive entry lookup.
            ok_multi = self._run_app_build(app_dir, out)
            self.assertEqual(ok_multi.returncode, 0, ok_multi.stderr + ok_multi.stdout)
            self.assertTrue((out / "Recto.exe").is_file())
            self.assertTrue((out / "recto-cli.exe").is_file())

            case_manifest = json.loads(json.dumps(manifest))
            case_manifest["programs"][0]["entry"] = "recto.exe"
            (app_dir / "app.json").write_text(json.dumps(case_manifest), encoding="utf-8", newline="\n")
            case_ok = self._run_app_build(app_dir, out)
            self.assertEqual(case_ok.returncode, 0, case_ok.stderr + case_ok.stdout)

            # Declaring recto-cli at tier 1 fails (proves each executable is measured separately).
            bad_cli = json.loads(json.dumps(manifest))
            bad_cli["programs"][1]["tier"] = 1
            (app_dir / "app.json").write_text(json.dumps(bad_cli), encoding="utf-8", newline="\n")
            mismatch = self._run_app_build(app_dir, out)
            self.assertNotEqual(mismatch.returncode, 0)
            self.assertIn("recto-cli: recto-cli.exe: measured tier 0 is below declared tier 1", mismatch.stderr)

            # Making recto-cli EXCLUDE_FROM_ALL while stale recto-cli.exe stays on disk MUST be refused!
            (app_dir / "app.json").write_text(json.dumps(manifest), encoding="utf-8", newline="\n")
            cmake_excluded = (
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(TierApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(Recto WINDOW TIER 1 SOURCES gui.c)\n"
                "impossible_add_program(recto-cli CONSOLE TIER 1 SOURCES cli.c)\n"
                "set_target_properties(recto-cli PROPERTIES EXCLUDE_FROM_ALL TRUE)\n"
            )
            (app_dir / "CMakeLists.txt").write_text(cmake_excluded, encoding="utf-8", newline="\n")
            self.assertTrue((out / "recto-cli.exe").is_file(), "precondition: stale exe still exists in out")
            excluded = self._run_app_build(app_dir, out)
            self.assertNotEqual(excluded.returncode, 0)
            self.assertIn("recto-cli: declared executable recto-cli.exe was not produced by the current build", excluded.stderr)

            # Unrelated duplicate executable basenames in subdirectories must NOT block a valid manifest.
            (app_dir / "helper.c").write_text("int main(void) { return 0; }\n", encoding="utf-8", newline="\n")
            cmake_unrelated = (
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(TierApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(Recto WINDOW TIER 1 SOURCES gui.c)\n"
                "impossible_add_program(recto-cli CONSOLE TIER 1 SOURCES cli.c)\n"
                "add_executable(tool_a helper.c)\n"
                "set_target_properties(tool_a PROPERTIES OUTPUT_NAME helper RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/a)\n"
                "add_executable(tool_b helper.c)\n"
                "set_target_properties(tool_b PROPERTIES OUTPUT_NAME helper RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/b)\n"
            )
            (app_dir / "CMakeLists.txt").write_text(cmake_unrelated, encoding="utf-8", newline="\n")
            unrelated_ok = self._run_app_build(app_dir, out)
            self.assertEqual(unrelated_ok.returncode, 0, unrelated_ok.stderr + unrelated_ok.stdout)

            # Symlink-escaped executable and symlinked File API query path are refused without truncating outside files.
            if os.name != "nt":
                outside = Path(tmp, "outside.txt")
                outside.write_text("precious", encoding="utf-8")
                bad_out = Path(tmp, "bad_out")
                qdir = bad_out / ".cmake/api/v1/query/client-im-app-build"
                qdir.mkdir(parents=True)
                (qdir / "codemodel-v2").symlink_to(outside)
                with self.assertRaisesRegex(SystemExit, "must not be a symlink"):
                    app_build._prepare_cmake_file_api(bad_out)
                self.assertEqual(outside.read_text(encoding="utf-8"), "precious")

                saved_exe = Path(tmp, "saved-recto-cli.exe")
                saved_exe.write_bytes((out / "recto-cli.exe").read_bytes())
                (out / "recto-cli.exe").unlink()
                (out / "recto-cli.exe").symlink_to(saved_exe)
                try:
                    with self.assertRaisesRegex(SystemExit, "resolves outside output directory"):
                        app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
                finally:
                    (out / "recto-cli.exe").unlink()
                    (out / "recto-cli.exe").write_bytes(saved_exe.read_bytes())

            # Output directory with a space AND (on POSIX) a case-distinct excluded target at Bin/Recto-Cli.exe.
            cmake_space_and_case = (
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(TierApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(Recto WINDOW TIER 1 SOURCES gui.c)\n"
                "set_target_properties(Recto PROPERTIES RUNTIME_OUTPUT_DIRECTORY \"${CMAKE_BINARY_DIR}/my folder\")\n"
                "impossible_add_program(recto-cli CONSOLE TIER 1 SOURCES cli.c)\n"
                "set_target_properties(recto-cli PROPERTIES RUNTIME_OUTPUT_DIRECTORY \"${CMAKE_BINARY_DIR}/bin\")\n"
                "impossible_add_program(recto-cli-stale CONSOLE TIER 1 SOURCES cli.c)\n"
                "set_target_properties(recto-cli-stale PROPERTIES OUTPUT_NAME Recto-Cli RUNTIME_OUTPUT_DIRECTORY \"${CMAKE_BINARY_DIR}/Bin\" EXCLUDE_FROM_ALL TRUE)\n"
            )
            (app_dir / "CMakeLists.txt").write_text(cmake_space_and_case, encoding="utf-8", newline="\n")
            space_ok = self._run_app_build(app_dir, out)
            self.assertEqual(space_ok.returncode, 0, space_ok.stderr + space_ok.stdout)
            self.assertTrue((out / "my folder" / "Recto.exe").is_file())
            self.assertTrue((out / "bin" / "recto-cli.exe").is_file())

            # Malformed CMake File API reply (truncated JSON and wrong root type []) produces a clean SystemExit.
            reply_dir = out / ".cmake/api/v1/reply"
            indices = sorted(reply_dir.glob("index-*.json"))
            self.assertTrue(indices)
            orig_index = indices[-1].read_text(encoding="utf-8")
            for bad_payload, expected_msg in (("{corrupt", "cannot read CMake File API reply"), ("[]", "must be a JSON object")):
                indices[-1].write_text(bad_payload, encoding="utf-8")
                try:
                    with self.assertRaisesRegex(SystemExit, expected_msg):
                        app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
                finally:
                    indices[-1].write_text(orig_index, encoding="utf-8")

            # Unmeasurable/forbidden PE (e.g. TLS-using binary from plain add_executable) fails with its specific reason.
            tls_dir = Path(tmp, "TlsApp")
            tls_dir.mkdir()
            (tls_dir / "main.c").write_text(
                "__thread int tls_slot = 7;\n"
                "int main(void) { return tls_slot; }\n",
                encoding="utf-8", newline="\n",
            )
            (tls_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(TlsApp LANGUAGES C)\n"
                "add_executable(TlsApp main.c)\n",
                encoding="utf-8", newline="\n",
            )
            (tls_dir / "app.json").write_text(
                json.dumps({"name": "TlsApp", "label": "TLS App", "version": "0.1.0", "tier": 0, "opens": [], "needs": []}),
                encoding="utf-8", newline="\n",
            )
            tls_res = self._run_app_build(tls_dir, Path(tmp, "tls_out"))
            self.assertNotEqual(tls_res.returncode, 0)
            self.assertIn("not measurable", tls_res.stderr)
            self.assertIn("uses thread-local storage", tls_res.stderr)

    def test_pinned_sdk_uses_pinned_tiers_not_launcher_tiers(self):
        import shutil
        sys.path.insert(0, str(ROOT / "tools"))
        import bootstrap as boot

        for part in boot.components() + boot.sources():
            if not boot.home(part).is_dir():
                self.skipTest(f"needs bootstrapped {part['name']} in {boot.tools_root()}")

        with tempfile.TemporaryDirectory() as tmp:
            sdk_copy = Path(tmp, "sdk")
            skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
            for folder in ("tools", "cmake", "abi", "include", "src", "ui", "parts", "fonts", "licenses"):
                shutil.copytree(ROOT / folder, sdk_copy / folder, ignore=skip, dirs_exist_ok=True)
            for rel in ("toolchain.json", "parts.json"):
                shutil.copy2(ROOT / rel, sdk_copy / rel)
            git(sdk_copy, "init", "-q")
            git(sdk_copy, "config", "core.hooksPath", os.devnull)
            git(sdk_copy, "add", ".")
            git(sdk_copy, "commit", "-qm", "pinned sdk with standard tiers")
            pin_commit = git(sdk_copy, "rev-parse", "HEAD")

            # Mutate the launcher working tree's abi/tiers.json so ExitProcess moves from tier 0 to tier 1.
            tiers_file = sdk_copy / "abi/tiers.json"
            tdata = json.loads(tiers_file.read_text(encoding="utf-8"))
            t0_k32 = tdata["tiers"][0]["functions"]["kernel32.dll"]
            self.assertIn("ExitProcess", t0_k32)
            t0_k32.remove("ExitProcess")
            tdata["tiers"][1]["functions"].setdefault("kernel32.dll", []).append("ExitProcess")
            tiers_file.write_text(json.dumps(tdata, indent=2) + "\n", encoding="utf-8", newline="\n")

            app_dir = Path(tmp, "PinnedApp")
            app_dir.mkdir()
            (app_dir / "main.c").write_text(self._TIER0_SRC, encoding="utf-8", newline="\n")
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(PinnedApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(PinnedApp CONSOLE TIER 1 SOURCES main.c)\n",
                encoding="utf-8", newline="\n",
            )
            (app_dir / "sdk.json").write_text(json.dumps({"commit": pin_commit}), encoding="utf-8", newline="\n")
            (app_dir / "app.json").write_text(
                json.dumps({"name": "PinnedApp", "label": "Pinned App", "version": "0.1.0", "tier": 0, "opens": [], "needs": []}),
                encoding="utf-8", newline="\n",
            )
            snap = boot.tools_root() / f"sdk-{pin_commit}"
            self.addCleanup(shutil.rmtree, snap, True)

            # Pinned build (without --any-sdk) uses the pinned SDK's tiers.json -> ExitProcess is tier 0 -> PASS.
            pinned_res = self._run_app_build(app_dir, Path(tmp, "out_pinned"), any_sdk=False, sdk_root=sdk_copy)
            self.assertEqual(pinned_res.returncode, 0, pinned_res.stderr + pinned_res.stdout)

            # --any-sdk uses the mutated launcher checkout's tiers.json -> ExitProcess is tier 1 -> FAIL (above declared 0).
            any_res = self._run_app_build(app_dir, Path(tmp, "out_any"), any_sdk=True, sdk_root=sdk_copy)
            self.assertNotEqual(any_res.returncode, 0)
            self.assertIn("measured tier 1 is above declared tier 0", any_res.stderr)


class EffectiveTier(unittest.TestCase):
    """D09 T02 §13: one effective_tier(imports, parts) calculation shared by check_imports.py and app_build.py."""

    _TIER0_SRC = "#include <impossible/base.h>\nint im_main(void) { return 0; }\n"
    _TIER1_SRC = AppBuildTierMeasurement._TIER1_SRC
    _GPU_SRC = (
        "#include <impossible/base.h>\n"
        "#include <impossible/gpu.h>\n"
        "int im_main(void) {\n"
        "    im_gpu *g = 0;\n"
        "    im_gpu_status st = im_gpu_open(&g);\n"
        "    if (g) im_gpu_close(g);\n"
        "    return st == IM_GPU_OK ? 0 : 0;\n"
        "}\n"
    )

    def _run_app_build(self, app_dir, out_dir, *, any_sdk=True, sdk_root=ROOT):
        cmd = [sys.executable, str(sdk_root / "tools/app_build.py"), str(app_dir), "--no-test", "--out", str(out_dir)]
        if any_sdk:
            cmd.append("--any-sdk")
        rc, out_s, err_s = CxxProgramBuild._run_kill_tree(cmd, timeout=300)
        return subprocess.CompletedProcess(cmd, rc, out_s, err_s)

    def test_effective_tier_20_case_table_and_errors(self):
        import tiers as tiers_mod

        with tempfile.TemporaryDirectory() as tmp:
            custom_parts = Path(tmp, "parts.json")
            custom_parts.write_text(
                json.dumps({
                    "windows_layer": [],
                    "parts": [
                        {"name": "p0", "folder": "parts/p0", "depends": ["base"], "tier": 0, "sources": []},
                        {"name": "p1", "folder": "parts/p1", "depends": ["base"], "tier": 1, "sources": []},
                        {"name": "p2", "folder": "parts/p2", "depends": ["p1"], "tier": 2, "sources": []},
                        {"name": "p4", "folder": "parts/p4", "depends": ["base"], "tier": 4, "sources": []},
                        {"name": "gpu", "folder": "parts/gpu", "depends": ["base"], "tier": 6, "sources": []},
                        {"name": "wrap_gpu", "folder": "parts/wrap_gpu", "depends": ["gpu"], "sources": []},
                        {"name": "plain", "folder": "parts/plain", "depends": ["base"], "sources": []},
                    ],
                }),
                encoding="utf-8",
            )
            t0 = [("kernel32.dll", "ExitProcess")]
            t0_dup = [("kernel32.dll", "LoadLibraryW"), ("kernel32.dll", "GetProcAddress")]
            t1 = [("kernel32.dll", "ExitProcess"), ("user32.dll", "CreateWindowExW")]
            t2 = [("kernel32.dll", "ExitProcess"), ("user32.dll", "CloseClipboard")]
            t3 = [("kernel32.dll", "ExitProcess"), ("winmm.dll", "waveInAddBuffer")]
            t4 = [("kernel32.dll", "ExitProcess"), ("ws2_32.dll", "WSACleanup")]

            # 20 cases: imports lower, equal, and higher than parts' tiers, plus duplicates and transitive deps.
            cases = [
                ("empty-no-parts", [], (), 0),
                ("t0-no-parts", t0, (), 0),
                ("t0-dup-no-parts", t0_dup, (), 0),
                ("t0-dup-with-gpu", t0_dup, ("gpu",), 6),
                ("t0-lower-than-p1", t0, ("p1",), 1),
                ("t0-lower-than-p2", t0, ("p2",), 2),
                ("t0-lower-than-gpu", t0, ("gpu",), 6),
                ("t0-transitive-gpu", t0, ("wrap_gpu",), 6),
                ("t0-equal-p0", t0, ("p0",), 0),
                ("t1-equal-p1", t1, ("p1",), 1),
                ("t2-equal-p2", t2, ("p2",), 2),
                ("t4-equal-p4", t4, ("p4",), 4),
                ("t1-higher-than-p0", t1, ("p0",), 1),
                ("t1-higher-than-plain", t1, ("plain",), 1),
                ("t2-higher-than-p1", t2, ("p1",), 2),
                ("t3-higher-than-p2", t3, ("p2",), 3),
                ("t4-higher-than-p2", t4, ("p2",), 4),
                ("t4-lower-than-gpu", t4, ("gpu",), 6),
                ("int-0-lower-than-gpu", 0, ("gpu",), 6),
                ("int-6-equal-gpu", 6, ("gpu",), 6),
            ]
            self.assertEqual(len(cases), 20)
            for label, imports, parts, expected in cases:
                with self.subTest(case=label):
                    got = tiers_mod.effective_tier(imports, parts, parts_path=custom_parts)
                    self.assertEqual(got, expected, f"{label}: got {got}, want {expected}")

            # Resolved-only GPU entry point must NEVER pass as a static import.
            with self.assertRaises(tiers_mod.UnknownImportsError):
                tiers_mod.effective_tier([("d3d11.dll", "D3D11CreateDevice")], ("gpu",), parts_path=custom_parts)

            # Unknown part and boolean import tier must fail closed with TiersError.
            with self.assertRaises(tiers_mod.TiersError):
                tiers_mod.effective_tier(t0, ("no-such-part",), parts_path=custom_parts)
            with self.assertRaises(tiers_mod.TiersError):
                tiers_mod.effective_tier(True, (), parts_path=custom_parts)

            # Explicit "tier": null in parts.json must fail closed in tiers.load_parts.
            null_parts = Path(tmp, "null-parts.json")
            null_parts.write_text(
                json.dumps({"parts": [{"name": "gpu", "depends": [], "tier": None}]}),
                encoding="utf-8",
            )
            with self.assertRaises(tiers_mod.TiersError):
                tiers_mod.load_parts(null_parts)

            # Malformed string 'sources' in parts.json must fail closed in link_check._sdk_parts_from_staged.
            import link_check
            bad_sdk = Path(tmp, "bad_sdk")
            bad_sdk.mkdir()
            (bad_sdk / "parts.json").write_text(
                json.dumps({"parts": [{"name": "png", "sources": "parts/png/png.c"}]}),
                encoding="utf-8",
            )
            with self.assertRaisesRegex(link_check.LinkCheckError, "'sources' must be a list of strings"):
                link_check._sdk_parts_from_staged(
                    [(None, "png.c.obj", {"source_origin": "sdk", "source_rel": "parts/png/png.c"})],
                    bad_sdk,
                )

            # Legacy # im-parts-v1 record without # verified: metadata line must fail closed.
            legacy_parts = Path(tmp, "legacy-targets.txt")
            legacy_parts.write_text("# im-parts-v1\nFilePathGpu=\n# end\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "missing # verified: metadata line"):
                check_imports.read_target_parts_info(legacy_parts, "FilePathGpu")

    def test_effective_tier_end_to_end_reused_build_dir(self):
        import shutil
        import tiers as tiers_mod

        with tempfile.TemporaryDirectory() as tmp:
            app_dir = Path(tmp, "EffApp")
            sub_dir = app_dir / "child"
            sub_dir.mkdir(parents=True)
            (app_dir / "gpu.c").write_text(self._GPU_SRC, encoding="utf-8", newline="\n")
            (app_dir / "cpu.c").write_text(self._TIER0_SRC, encoding="utf-8", newline="\n")
            (app_dir / "win.c").write_text(self._TIER1_SRC, encoding="utf-8", newline="\n")
            (app_dir / "helper.c").write_text("int helper_fn(void) { return 0; }\n", encoding="utf-8", newline="\n")
            (app_dir / "plain.c").write_text("#include <impossible/base.h>\nint im_main(void) { return 0; }\n", encoding="utf-8", newline="\n")
            (sub_dir / "child.c").write_text(self._TIER0_SRC, encoding="utf-8", newline="\n")
            (sub_dir / "CMakeLists.txt").write_text(
                "impossible_add_program(ChildGpu CONSOLE TIER 6 SOURCES child.c)\n",
                encoding="utf-8", newline="\n",
            )
            out = Path(tmp, "out")

            # 1) GPU target with CMake TIER 5 fails at build time in check_imports.py naming gpu and tier 6.
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(EffApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(GpuApp CONSOLE GPU TIER 5 SOURCES gpu.c)\n",
                encoding="utf-8", newline="\n",
            )
            (app_dir / "app.json").write_text(
                json.dumps({"name": "GpuApp", "label": "GPU App", "version": "0.1.0", "tier": 5, "opens": [], "needs": []}),
                encoding="utf-8", newline="\n",
            )
            t5_fail = self._run_app_build(app_dir, out)
            self.assertNotEqual(t5_fail.returncode, 0)
            combined_t5 = t5_fail.stderr + t5_fail.stdout
            self.assertIn("part 'gpu' requires tier 6, which is above tier 5", combined_t5)

            # 2) Direct link AND file-path ($<TARGET_FILE:ImpossibleGpu>) link without GPU keyword at TIER 5 both fail in check_imports.py.
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(EffApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(GpuApp CONSOLE TIER 5 SOURCES gpu.c)\n"
                "target_link_libraries(GpuApp PRIVATE ImpossibleGpu)\n",
                encoding="utf-8", newline="\n",
            )
            direct_t5_fail = self._run_app_build(app_dir, out)
            self.assertNotEqual(direct_t5_fail.returncode, 0)
            self.assertIn("part 'gpu' requires tier 6, which is above tier 5", direct_t5_fail.stderr + direct_t5_fail.stdout)

            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(EffApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(GpuApp CONSOLE TIER 5 SOURCES gpu.c)\n"
                "add_dependencies(GpuApp ImpossibleGpu)\n"
                "target_link_libraries(GpuApp PRIVATE $<TARGET_FILE:ImpossibleGpu>)\n",
                encoding="utf-8", newline="\n",
            )
            filepath_t5_fail = self._run_app_build(app_dir, out)
            self.assertNotEqual(filepath_t5_fail.returncode, 0)
            self.assertIn("part 'gpu' requires tier 6, which is above tier 5", filepath_t5_fail.stderr + filepath_t5_fail.stdout)

            # 3) Multi-target build in the SAME out dir:
            #    - GpuApp (GPU keyword, tier 6)
            #    - CpuApp (CPU only, tier 0)
            #    - WinApp (Tier 1 window imports, tier 1)
            #    - DirectGpu (direct target_link_libraries without GPU keyword, tier 6)
            #    - TransGpu (transitive via HelperLib -> $<$<CONFIG:Release>:ImpossibleGpu>, tier 6)
            #    - ChildGpu (created in child/ subdir, parent adds ImpossibleGpu, tier 6)
            #    - DebugOnlyGpu ($<$<CONFIG:Debug>:ImpossibleGpu> inactive in Release -> tier 0)
            #    - PlainOrder (plain add_executable with order-only add_dependencies on ImpossibleGpu -> tier 0)
            #    - PlainGpu (plain add_executable with real target_link_libraries ImpossibleGpu -> tier 6)
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(EffApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "add_library(HelperLib STATIC helper.c)\n"
                'target_link_libraries(HelperLib PRIVATE "$<$<CONFIG:Release>:ImpossibleGpu>")\n'
                "impossible_add_program(GpuApp CONSOLE GPU TIER 6 SOURCES gpu.c)\n"
                "impossible_add_program(CpuApp CONSOLE TIER 0 SOURCES cpu.c)\n"
                "impossible_add_program(WinApp WINDOW TIER 1 SOURCES win.c)\n"
                "impossible_add_program(DirectGpu CONSOLE TIER 6 SOURCES gpu.c)\n"
                "target_link_libraries(DirectGpu PRIVATE ImpossibleGpu)\n"
                "impossible_add_program(FilePathGpu CONSOLE TIER 6 SOURCES gpu.c)\n"
                "add_dependencies(FilePathGpu ImpossibleGpu)\n"
                "target_link_libraries(FilePathGpu PRIVATE $<TARGET_FILE:ImpossibleGpu>)\n"
                "impossible_add_program(TransGpu CONSOLE TIER 6 SOURCES cpu.c)\n"
                "target_link_libraries(TransGpu PRIVATE HelperLib)\n"
                "add_subdirectory(child)\n"
                "target_link_libraries(ChildGpu PRIVATE ImpossibleGpu)\n"
                "impossible_add_program(DebugOnlyGpu CONSOLE TIER 0 SOURCES cpu.c)\n"
                'target_link_libraries(DebugOnlyGpu PRIVATE "$<$<CONFIG:Debug>:ImpossibleGpu>")\n'
                "add_executable(PlainOrder plain.c)\n"
                "target_link_libraries(PlainOrder PRIVATE ImpossibleSDK)\n"
                "target_link_options(PlainOrder PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console -Wl,--gc-sections)\n"
                "add_dependencies(PlainOrder ImpossibleGpu)\n"
                "add_executable(PlainGpu plain.c)\n"
                "target_link_libraries(PlainGpu PRIVATE ImpossibleGpu)\n"
                "target_link_options(PlainGpu PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console -Wl,--gc-sections)\n",
                encoding="utf-8", newline="\n",
            )
            full_manifest = {
                "name": "EffApp",
                "label": "Effective Tier App",
                "version": "0.1.0",
                "opens": [],
                "needs": [],
                "programs": [
                    {"name": "GpuApp", "entry": "GpuApp.exe", "tier": 6},
                    {"name": "CpuApp", "entry": "CpuApp.exe", "tier": 0},
                    {"name": "WinApp", "entry": "WinApp.exe", "tier": 1},
                    {"name": "DirectGpu", "entry": "DirectGpu.exe", "tier": 6},
                    {"name": "FilePathGpu", "entry": "FilePathGpu.exe", "tier": 6},
                    {"name": "TransGpu", "entry": "TransGpu.exe", "tier": 6},
                    {"name": "ChildGpu", "entry": "ChildGpu.exe", "tier": 6},
                    {"name": "DebugOnlyGpu", "entry": "DebugOnlyGpu.exe", "tier": 0},
                    {"name": "PlainOrder", "entry": "PlainOrder.exe", "tier": 0},
                    {"name": "PlainGpu", "entry": "PlainGpu.exe", "tier": 6},
                ],
            }
            (app_dir / "app.json").write_text(json.dumps(full_manifest), encoding="utf-8", newline="\n")
            ok_all = self._run_app_build(app_dir, out)
            self.assertEqual(ok_all.returncode, 0, ok_all.stderr + ok_all.stdout)

            # Packaging tier-5 mismatch on GpuApp names measured tier 6 and gpu.
            bad_m = json.loads(json.dumps(full_manifest))
            bad_m["programs"][0]["tier"] = 5
            (app_dir / "app.json").write_text(json.dumps(bad_m), encoding="utf-8", newline="\n")
            with self.assertRaises(SystemExit) as ctx:
                app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
            self.assertIn("GpuApp: GpuApp.exe: measured tier 6 is above declared tier 5", str(ctx.exception))
            self.assertIn("part 'gpu' requires tier 6, which is above tier 5", str(ctx.exception))
            (app_dir / "app.json").write_text(json.dumps(full_manifest), encoding="utf-8", newline="\n")

            # Same PE bytes: 0 with no parts, 6 with gpu (and single tiers.load call!).
            gpu_bytes = (out / "GpuApp.exe").read_bytes()
            orig_load = tiers_mod.load
            calls = []

            def counted_load(path=tiers_mod.DEFAULT_PATH):
                calls.append(path)
                return orig_load(path)

            tiers_mod.load = counted_load
            try:
                self.assertEqual(check_imports.measure_tier(gpu_bytes, parts=()), (0, []))
                self.assertEqual(len(calls), 1)
                calls.clear()
                self.assertEqual(check_imports.measure_tier(gpu_bytes, parts=("gpu",)), (6, []))
                self.assertEqual(len(calls), 1)
                calls.clear()
                self.assertEqual(check_imports.problems(gpu_bytes, 6, parts=("gpu",)), [])
                self.assertEqual(len(calls), 1)
                calls.clear()
                refused_gpu = check_imports.problems(gpu_bytes, 5, parts=("gpu",))
                self.assertTrue(any("part 'gpu' requires tier 6, which is above tier 5" in m for m in refused_gpu), refused_gpu)
                self.assertEqual(len(calls), 1)
            finally:
                tiers_mod.load = orig_load

            # Mixed violations: Tier-1 WinApp checked at tier 0 with part gpu reports BOTH import and part.
            win_bytes = (out / "WinApp.exe").read_bytes()
            mixed = check_imports.problems(win_bytes, 0, parts=("gpu",))
            self.assertTrue(any("user32.dll:" in m and "is not in tier 0" in m for m in mixed), mixed)
            self.assertTrue(any("part 'gpu' requires tier 6, which is above tier 0" in m for m in mixed), mixed)

            # Mutation check: BOTH check_imports.problems and app_build.verify_app_manifest consume tiers.effective_tier.
            orig_eff = tiers_mod.effective_tier
            eff_calls = []

            def spy_eff(imports, parts=(), **kw):
                eff_calls.append((tuple(parts),))
                return orig_eff(imports, parts, **kw)

            tiers_mod.effective_tier = spy_eff
            try:
                app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
                self.assertGreaterEqual(len(eff_calls), 10)
            finally:
                tiers_mod.effective_tier = orig_eff

            # If effective_tier is bypassed/stubbed to return 0, verify_app_manifest FAILS on tier-6 GpuApp
            # AND check_imports.problems returns [] on WinApp (proving problems() delegates its verdict to effective_tier).
            cpu_bytes = (out / "CpuApp.exe").read_bytes()
            tiers_mod.effective_tier = lambda imports, parts=(), **kw: 0
            try:
                with self.assertRaisesRegex(SystemExit, "measured tier 0 is below declared tier 6"):
                    app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
                self.assertEqual(check_imports.problems(win_bytes, 0), [])
            finally:
                tiers_mod.effective_tier = orig_eff

            tiers_mod.effective_tier = lambda imports, parts=(), **kw: 6
            try:
                forced = check_imports.problems(cpu_bytes, 0)
                self.assertTrue(any("effective tier 6 is above tier 0" in m for m in forced), forced)
            finally:
                tiers_mod.effective_tier = orig_eff

            # Truncated/malformed/missing .im-parts/targets.txt all fail closed cleanly on an SDK build.
            targets_txt = out / ".im-parts/targets.txt"
            orig_txt = targets_txt.read_text(encoding="utf-8")
            for bad_txt, expected_msg in (
                ("malformed line without equals\n", "missing header/end sentinel"),
                ("# im-parts-v1\nGpuApp=", "truncated target parts record"),
                ("# im-parts-v1\nGpuApp=\n", "missing header/end sentinel"),
            ):
                targets_txt.write_text(bad_txt, encoding="utf-8")
                try:
                    with self.assertRaisesRegex(SystemExit, expected_msg):
                        app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
                finally:
                    targets_txt.write_text(orig_txt, encoding="utf-8")

            targets_txt.unlink()
            try:
                with self.assertRaisesRegex(SystemExit, "missing required target parts record"):
                    app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
            finally:
                targets_txt.write_text(orig_txt, encoding="utf-8")

            # Missing link_check receipt for a shipping target (e.g. FilePathGpu during concurrent relink) MUST fail closed.
            import hashlib
            fp_rel = (out / "FilePathGpu.exe").resolve().relative_to(out.resolve()).as_posix()
            fp_receipt = out / ".objects" / ".link-verified" / f"{hashlib.sha256(fp_rel.encode('utf-8')).hexdigest()[:24]}.json"
            self.assertTrue(fp_receipt.is_file(), f"expected receipt {fp_receipt}")
            orig_fp_receipt = fp_receipt.read_text(encoding="utf-8")
            fp_receipt.unlink()
            try:
                with self.assertRaisesRegex(SystemExit, "missing link_check verification receipt"):
                    app_build.verify_app_manifest(app_dir, out, sdk=ROOT)
            finally:
                fp_receipt.write_text(orig_fp_receipt, encoding="utf-8")

            # 4) Remove GPU from GpuApp AND convert CpuApp from impossible_add_program to plain add_executable linking GPU
            #    in the SAME out dir -> verifies zero stale part attribution and helper-to-plain transition!
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(EffApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(GpuApp CONSOLE TIER 0 SOURCES cpu.c)\n"
                "add_executable(CpuApp plain.c)\n"
                "target_link_libraries(CpuApp PRIVATE ImpossibleGpu)\n"
                "target_link_options(CpuApp PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console -Wl,--gc-sections)\n",
                encoding="utf-8", newline="\n",
            )
            swapped_manifest = {
                "name": "EffApp",
                "label": "Effective Tier App",
                "version": "0.1.0",
                "opens": [],
                "needs": [],
                "programs": [
                    {"name": "GpuApp", "entry": "GpuApp.exe", "tier": 0},
                    {"name": "CpuApp", "entry": "CpuApp.exe", "tier": 6},
                ],
            }
            (app_dir / "app.json").write_text(json.dumps(swapped_manifest), encoding="utf-8", newline="\n")
            swapped_ok = self._run_app_build(app_dir, out)
            self.assertEqual(swapped_ok.returncode, 0, swapped_ok.stderr + swapped_ok.stdout)

            # 5) Disposable SDK copy: raise bundled 'png' tier to 3 and 'cxx' tier to 4 (direct ImpossibleCxxLibc link),
            #    verify both check_imports and app_build follow the raised tier and then the removed tier.
            sdk_copy = Path(tmp, "sdk_copy")
            skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
            for folder in ("tools", "cmake", "abi", "include", "src", "ui", "parts", "fonts", "licenses"):
                shutil.copytree(ROOT / folder, sdk_copy / folder, ignore=skip, dirs_exist_ok=True)
            for rel in ("toolchain.json", "parts.json"):
                shutil.copy2(ROOT / rel, sdk_copy / rel)
            p_path = sdk_copy / "parts.json"
            p_doc = json.loads(p_path.read_text(encoding="utf-8"))
            for part in p_doc["parts"]:
                if part["name"] == "png":
                    part["tier"] = 3
                elif part["name"] == "cxx":
                    part["tier"] = 4
            p_path.write_text(json.dumps(p_doc, indent=2) + "\n", encoding="utf-8", newline="\n")

            mut_app = Path(tmp, "MutPartsApp")
            mut_app.mkdir()
            (mut_app / "main.c").write_text(self._TIER0_SRC, encoding="utf-8", newline="\n")
            (mut_app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(MutPartsApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(PngUser CONSOLE TIER 3 SOURCES main.c)\n"
                "add_executable(CxxLibcUser main.c)\n"
                "target_link_libraries(CxxLibcUser PRIVATE ImpossibleCxxLibc ImpossibleSDK)\n"
                "target_link_options(CxxLibcUser PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console -Wl,--gc-sections)\n",
                encoding="utf-8", newline="\n",
            )
            mut_manifest = {
                "name": "MutPartsApp",
                "label": "Mut Parts App",
                "version": "0.1.0",
                "opens": [],
                "needs": [],
                "programs": [
                    {"name": "PngUser", "entry": "PngUser.exe", "tier": 3},
                    {"name": "CxxLibcUser", "entry": "CxxLibcUser.exe", "tier": 4},
                ],
            }
            (mut_app / "app.json").write_text(json.dumps(mut_manifest), encoding="utf-8", newline="\n")
            mut_out = Path(tmp, "mut_out")
            raised_ok = self._run_app_build(mut_app, mut_out, sdk_root=sdk_copy)
            self.assertEqual(raised_ok.returncode, 0, raised_ok.stderr + raised_ok.stdout)

            # Remove raised tiers from sdk_copy/parts.json and rebuild in the same mut_out -> both drop back to tier 0!
            for part in p_doc["parts"]:
                if part["name"] in ("png", "cxx"):
                    part.pop("tier", None)
            p_path.write_text(json.dumps(p_doc, indent=2) + "\n", encoding="utf-8", newline="\n")
            (mut_app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(MutPartsApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(PngUser CONSOLE TIER 0 SOURCES main.c)\n"
                "add_executable(CxxLibcUser main.c)\n"
                "target_link_libraries(CxxLibcUser PRIVATE ImpossibleCxxLibc ImpossibleSDK)\n"
                "target_link_options(CxxLibcUser PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console -Wl,--gc-sections)\n",
                encoding="utf-8", newline="\n",
            )
            mut_manifest["programs"][0]["tier"] = 0
            mut_manifest["programs"][1]["tier"] = 0
            (mut_app / "app.json").write_text(json.dumps(mut_manifest), encoding="utf-8", newline="\n")
            lowered_ok = self._run_app_build(mut_app, mut_out, sdk_root=sdk_copy)
            self.assertEqual(lowered_ok.returncode, 0, lowered_ok.stderr + lowered_ok.stdout)

            # Direct incremental cmake --build (NO reconfigure!) after raising png.tier=3 MUST relink and fail TIER 0!
            import bootstrap as boot
            cmake_bin = str(boot.home(next(p for p in boot.components() if p["name"] == "cmake")) / "bin/cmake")
            for part in p_doc["parts"]:
                if part["name"] == "png":
                    part["tier"] = 3
            p_path.write_text(json.dumps(p_doc, indent=2) + "\n", encoding="utf-8", newline="\n")
            inc_rc, inc_out, inc_err = CxxProgramBuild._run_kill_tree([cmake_bin, "--build", str(mut_out)], timeout=120)
            self.assertNotEqual(inc_rc, 0, "raising png.tier must invalidate LINK_DEPENDS and fail TIER 0 build")
            self.assertIn("part 'png' requires tier 3, which is above tier 0", inc_err + inc_out)


if __name__ == "__main__":
    unittest.main()
