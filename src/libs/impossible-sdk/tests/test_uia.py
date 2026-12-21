"""D07 T01 s8: Windows UI Automation screen reader bridge tests (Tier 1, patterns, events, lifetime, mutations)."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap
import private_desktop


def _pinned_cc():
    part = next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")
    tc = bootstrap.home(part)
    exe = ".exe" if os.name == "nt" else ""
    return tc / "bin" / f"x86_64-w64-mingw32-clang{exe}"


def _build_dir():
    return Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / bootstrap.host()))


def _windows_host_available():
    return os.name == "nt" or private_desktop._is_wsl()


def _sdk_uia_sources():
    return [
        str(ROOT / "src/uia.c"),
        str(ROOT / "src/uia_fragment.c"),
        str(ROOT / "src/uia_patterns.c"),
        str(ROOT / "src/uia_events.c"),
    ]


def _compile_test_uia(out_exe, extra_defines=None, uia_sources=None):
    cc = str(_pinned_cc())
    bdir = _build_dir()
    cflags = [
        "-std=c23", "-O2", "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00",
        "-DNTDDI_VERSION=0x0A000002", "-DIM_UIA_TEST_HOOKS",
        f"-I{ROOT / 'include'}", f"-I{ROOT / 'src'}", f"-I{ROOT / 'ui'}",
    ]
    if extra_defines:
        cflags.extend(extra_defines)
    srcs = list(uia_sources) if uia_sources is not None else _sdk_uia_sources()
    cmd = [
        cc, *cflags,
        str(ROOT / "tests/fixtures/test_uia.c"),
        *srcs,
        str(ROOT / "src/window.c"), str(ROOT / "src/appearance.c"), str(ROOT / "src/settings.c"),
        str(ROOT / "src/pointer.c"), str(ROOT / "src/popup.c"),
        str(ROOT / "src/host.c"), str(ROOT / "src/thread.c"),
        str(ROOT / "src/file.c"), str(ROOT / "src/text.c"),
        str(bdir / "libImpossibleUI.a"), str(bdir / "libImpossibleParts.a"),
        "-lkernel32", "-luser32", "-lgdi32", "-lole32", "-loleaut32", "-luuid",
        "-o", str(out_exe),
    ]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=120)


class UIAutomationBridgeTests(unittest.TestCase):
    def test_header_c11_c23_cpp23_and_tier1_production_executable(self):
        cc = str(_pinned_cc())
        cxx = str(Path(cc).with_name(Path(cc).name.replace("clang", "clang++")))
        bdir = _build_dir()
        with tempfile.TemporaryDirectory(prefix="im_uia_abi_") as td:
            tmp = Path(td)
            probe = tmp / "probe.c"
            probe.write_text(
                "#include <impossible/uia.h>\n"
                "int ok(struct im_window *w) { return im_uia_is_active(w) ? 1 : 0; }\n",
                encoding="utf-8",
            )
            for cmd in (
                [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", "-fsyntax-only", str(probe)],
                [cc, "-std=c23", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", "-fsyntax-only", str(probe)],
                [cxx, "-std=c++23", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", "-fsyntax-only", "-x", "c++", str(probe)],
            ):
                r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
                self.assertEqual(r.returncode, 0, r.stderr + r.stdout)

            # Standalone Tier 1 production executable calling im_uia_attach/detach with -nostdlib.
            t1_c = tmp / "uia_tier1.c"
            t1_c.write_text(
                "#include <impossible/window.h>\n"
                "#include <impossible/uia.h>\n"
                "#include <impossible/base.h>\n"
                "#include \"peer.h\"\n"
                "static void *t1_alloc(void *ctx, size_t n) { (void)ctx; return im_alloc(n); }\n"
                "static void *t1_realloc(void *ctx, void *p, size_t o, size_t n) { (void)ctx; void *q = im_alloc(n); if (q && p && o) { for (size_t i = 0; i < (o < n ? o : n); i++) ((char*)q)[i] = ((char*)p)[i]; } if (p) im_free(p); return q; }\n"
                "static void t1_free(void *ctx, void *p, size_t s) { (void)ctx; (void)s; im_free(p); }\n"
                "static void t1_paint(im_window *w, im_canvas *c) { (void)w; (void)c; }\n"
                "int im_main(void) {\n"
                "    im_window w = {0};\n"
                "    w.title = L\"Tier1 UIA\";\n"
                "    w.width = 200; w.height = 120; w.paint = t1_paint;\n"
                "    if (!im_window_open(&w, false)) return 1;\n"
                "    im_allocator alloc = { t1_alloc, t1_realloc, t1_free, NULL };\n"
                "    im_peer_tree t = {0};\n"
                "    if (im_peer_tree_init(&t, alloc) != IM_PEER_OK) return 2;\n"
                "    im_uia_attach(&w, &t);\n"
                "    im_uia_detach(&w);\n"
                "    im_window_close(&w);\n"
                "    im_peer_tree_destroy(&t);\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            t1_exe = tmp / "uia_tier1.exe"
            cflags = [
                "-std=c23", "-O2", "-fno-builtin", "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00",
                "-DNTDDI_VERSION=0x0A000002", f"-I{ROOT / 'include'}", f"-I{ROOT / 'src'}", f"-I{ROOT / 'ui'}",
            ]
            r_link = subprocess.run([
                cc, *cflags, "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                str(t1_c),
                str(bdir / "libImpossibleSDK.a"), str(bdir / "libImpossibleUI.a"), str(bdir / "libImpossibleParts.a"),
                str(bdir / "generated/libim_win.a"),
                "-o", str(t1_exe),
            ], capture_output=True, text=True, timeout=120)
            self.assertEqual(r_link.returncode, 0, r_link.stderr + r_link.stdout)

            chk0 = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(t1_exe), "--tier", "0"],
                                  capture_output=True, text=True, timeout=30)
            self.assertNotEqual(chk0.returncode, 0, "Tier 1 UIA executable must fail Tier 0 import check")
            chk1 = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(t1_exe), "--tier", "1"],
                                  capture_output=True, text=True, timeout=30)
            self.assertEqual(chk1.returncode, 0, chk1.stdout + chk1.stderr)

    def test_windows_uia_idle_client_lifetime_and_fault_injection(self):
        if not _windows_host_available():
            self.skipTest("requires Windows host or WSL")
        with tempfile.TemporaryDirectory(prefix="im_uia_run_") as td:
            exe = Path(td) / "test_uia.exe"
            r_build = _compile_test_uia(exe)
            self.assertEqual(r_build.returncode, 0, r_build.stderr + r_build.stdout)

            for mode, marker in (
                ("idle", "UIA_IDLE_OK"),
                ("client-full", "UIA_CLIENT_FULL_OK"),
                ("lifetime-stress", "UIA_LIFETIME_STRESS_OK"),
                ("fault-injection", "UIA_FAULT_INJECTION_OK"),
            ):
                r = private_desktop.run([str(exe), "--mode", mode], capture_output=True, text=True, timeout=90, check=False)
                self.assertEqual(r.returncode, 0, f"mode={mode} failed rc={r.returncode}: {r.stdout}{r.stderr}")
                self.assertIn(marker, r.stdout, f"mode={mode} missing marker {marker}: {r.stdout}{r.stderr}")

            gallery_exe = _build_dir() / "gallery.exe"
            self.assertTrue(gallery_exe.is_file(), f"gallery.exe missing at {gallery_exe}")
            gal_arg = private_desktop._wsl_to_win(gallery_exe) if private_desktop._is_wsl() else str(gallery_exe)
            rg = private_desktop.run([str(exe), "--mode", "gallery-spawn", gal_arg],
                                     capture_output=True, text=True, timeout=60, check=False)
            self.assertEqual(rg.returncode, 0, f"gallery-spawn failed rc={rg.returncode}: {rg.stdout}{rg.stderr}")
            self.assertIn("GALLERY_UIA_OK", rg.stdout, rg.stdout + rg.stderr)
            caption = private_desktop.run([str(exe), "--mode", "caption-spawn", gal_arg],
                                          capture_output=True, text=True, timeout=60, check=False)
            self.assertEqual(caption.returncode, 0, caption.stdout + caption.stderr)
            self.assertIn("CAPTION_UIA_OK buttons=2", caption.stdout)

    def test_planted_mutations_are_caught(self):
        if not _windows_host_available():
            self.skipTest("requires Windows host or WSL")
        src_uia = (ROOT / "src/uia.c").read_text(encoding="utf-8")
        src_ev = (ROOT / "src/uia_events.c").read_text(encoding="utf-8")

        mutations = [
            (
                "break_root_dispatch",
                "uia.c",
                src_uia,
                "LRESULT lr = api->return_raw(hwnd, wparam, lparam, &root->simple);",
                "LRESULT lr = 0;",
                "client-full",
            ),
            (
                "break_stale_handle_rejection",
                "uia.c",
                src_uia,
                "    if (!b->alive || !b->hwnd || !b->tree) {\n        ReleaseSRWLockExclusive(&b->lock);\n        return UIA_E_ELEMENTNOTAVAILABLE;\n    }",
                "    if (!b->alive || !b->hwnd || !b->tree) {\n        ReleaseSRWLockExclusive(&b->lock);\n        return S_OK;\n    }",
                "lifetime-stress",
            ),
            (
                "break_event_registration",
                "uia_events.c",
                src_ev,
                "if (!b || !ev || !tree) return;",
                "return;",
                "client-full",
            ),
            (
                "break_runtime_loading",
                "uia.c",
                src_uia,
                "    return LoadLibraryW(path);",
                "    return NULL;",
                "client-full",
            ),
        ]
        for label, fname, orig_text, needle, repl, mode in mutations:
            with self.subTest(mutation=label):
                self.assertIn(needle, orig_text, f"mutation anchor missing in {fname}")
                with tempfile.TemporaryDirectory(prefix=f"im_uia_mut_{label}_") as td:
                    tmp = Path(td)
                    mut_path = tmp / fname
                    mut_path.write_text(orig_text.replace(needle, repl, 1), encoding="utf-8")
                    srcs = [str(mut_path) if Path(s).name == fname else s for s in _sdk_uia_sources()]
                    exe = tmp / "test_uia_mut.exe"
                    rb = _compile_test_uia(exe, uia_sources=srcs)
                    self.assertEqual(rb.returncode, 0, rb.stderr + rb.stdout)
                    rr = private_desktop.run([str(exe), "--mode", mode], capture_output=True, text=True, timeout=60, check=False)
                    self.assertNotEqual(rr.returncode, 0, f"planted mutation {label} unexpectedly passed!")


if __name__ == "__main__":
    unittest.main()
