"""Impossible UI draws what it should, and stays something the OS can take."""
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / ("windows" if os.name == "nt" else "linux")))
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap
import private_desktop
import ui_sources

sys.path.insert(0, str(ROOT / "tests"))
from frames import compare_frames_with_layout_mask, dump_visual_case, extract_mask_rects, validate_script_log, visual_dump_index_path

LLVM = next(bootstrap.home(p) for p in bootstrap.components() if p["name"] == "llvm-mingw") / "bin"
EXE = ".exe" if os.name == "nt" else ""
WINUI = Path(os.environ.get("IMPOSSIBLE_WINUI", Path.home() / ".cache/impossible-sdk/winui"))


@unittest.skipUnless((LLVM / f"clang{EXE}").is_file(), "the pinned compiler is not installed here: the build in WSL runs this")
class Portable(unittest.TestCase):
    @staticmethod
    def _portable_unresolved_symbols(ui_dir: Path, check_parts: Path | None = None) -> set[str]:
        allowed = {"memcpy", "memmove", "memset", "memcmp"}
        manifest = ui_sources.load_ui_sources(ui_dir, check_parts)
        ui_portable_sources = [ui_dir / rel for rel in manifest["portable"]]
        parts_manifest = json.loads((ROOT / "parts.json").read_text(encoding="utf-8"))
        parts_by_name = {p["name"]: p for p in parts_manifest["parts"]}
        dep_dirs = []
        dep_sources = []
        seen = set()
        queue = list(parts_by_name.get("ui", {}).get("depends", []))
        while queue:
            name = queue.pop(0)
            if name in seen or name not in parts_by_name:
                continue
            seen.add(name)
            part = parts_by_name[name]
            dep_dirs.append(ROOT / part["folder"])
            dep_sources.extend(ROOT / s for s in part["sources"])
            queue.extend(part.get("depends", []))
        inc_flags = [f"-I{ui_dir}", *(f"-I{d}" for d in dep_dirs)]
        with tempfile.TemporaryDirectory() as temp:
            objects = []
            for idx, source in enumerate([*ui_portable_sources, *dep_sources]):
                objects.append(Path(temp, f"{idx}_{source.stem}.o"))
                subprocess.run([str(LLVM / f"clang{EXE}"), "--target=x86_64-elf", "-std=gnu23", "-ffreestanding", "-O2",
                                "-Wall", "-Wextra", "-Werror", "-mno-red-zone", "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387",
                                *inc_flags, "-c", str(source), "-o", str(objects[-1])], check=True, timeout=120)
            defined, wanted = set(), set()
            for line in subprocess.run([str(LLVM / f"llvm-nm{EXE}"), *map(str, objects)], capture_output=True, text=True,
                                       check=True, timeout=60).stdout.splitlines():
                words = line.split()
                if len(words) == 2 and words[0] == "U":
                    wanted.add(words[1])
                elif len(words) == 3 and words[1].isupper():  # a small letter is local to its own object
                    defined.add(words[2])
            return wanted - defined - allowed

    def test_it_builds_as_the_os_builds_and_calls_nothing(self):
        self.assertEqual(self._portable_unresolved_symbols(ROOT / "ui", ROOT / "parts.json"), set())

    def test_ui_sources_manifest_enforces_rules_and_rejects_hostile_inputs(self):
        manifest = ui_sources.load_ui_sources(ROOT / "ui", ROOT / "parts.json")
        self.assertIn("simd/draw_sse2.c", manifest["optional"])
        self.assertNotIn("simd/draw_sse2.c", manifest["portable"])

        with tempfile.TemporaryDirectory() as temp:
            base = Path(temp)
            ui_copy = base / "ui"
            shutil.copytree(ROOT / "ui", ui_copy)
            # 1. Unnamed .c file is refused.
            (ui_copy / "unnamed.c").write_text("int im_unnamed(void) { return 0; }\n", encoding="utf-8")
            with self.assertRaises(ui_sources.UiSourcesError):
                ui_sources.load_ui_sources(ui_copy)
            (ui_copy / "unnamed.c").unlink()

            # 2. Optional file stays out of portable build (even if it uses SSE2 / external call).
            (ui_copy / "simd" / "draw_sse2.c").write_text(
                "extern void OptionalOnlyCall(void);\nvoid im_opt_only(void) { OptionalOnlyCall(); }\n",
                encoding="utf-8",
            )
            self.assertEqual(self._portable_unresolved_symbols(ui_copy), set())

            # 3. Shared hostile manifest cases (paired with CMake consumer below).
            orig = (ui_copy / "sources.json").read_text(encoding="utf-8")
            for label, bad_content, expected_diag in self._HOSTILE_MANIFEST_CASES:
                (ui_copy / "sources.json").write_text(bad_content, encoding="utf-8")
                with self.assertRaises(ui_sources.UiSourcesError) as ctx:
                    ui_sources.load_ui_sources(ui_copy)
                self.assertIn(expected_diag, str(ctx.exception), f"Python consumer diagnostic for {label}")
            (ui_copy / "sources.json").unlink()
            with self.assertRaises(ui_sources.UiSourcesError):
                ui_sources.load_ui_sources(ui_copy)
            (ui_copy / "sources.json").write_text(orig, encoding="utf-8")

            # 4. Escaping symlink, unreadable manifest, missing ui/ dir, and non-regular FIFO (POSIX) are refused without blocking.
            with self.assertRaises(ui_sources.UiSourcesError) as ctx_dir:
                ui_sources.load_ui_sources(base / "no_such_ui_dir")
            self.assertIn("does not exist", str(ctx_dir.exception))
            if os.name != "nt":
                outside = base / "outside.c"
                outside.write_text("int x = 0;\n", encoding="utf-8")
                esc = ui_copy / "escape.c"
                os.symlink(outside, esc)
                m = json.loads(orig)
                m["portable"].append("escape.c")
                (ui_copy / "sources.json").write_text(json.dumps(m), encoding="utf-8")
                with self.assertRaises(ui_sources.UiSourcesError):
                    ui_sources.load_ui_sources(ui_copy)
                esc.unlink()
                (ui_copy / "sources.json").write_text(orig, encoding="utf-8")

                if hasattr(os, "geteuid") and os.geteuid() != 0:
                    os.chmod(ui_copy / "sources.json", 0)
                    try:
                        with self.assertRaises(ui_sources.UiSourcesError) as ctx_unr:
                            ui_sources.load_ui_sources(ui_copy)
                        self.assertIn("cannot read", str(ctx_unr.exception))
                    finally:
                        os.chmod(ui_copy / "sources.json", 0o644)

                fifo_manifest = base / "ui_fifo"
                shutil.copytree(ROOT / "ui", fifo_manifest)
                (fifo_manifest / "sources.json").unlink()
                os.mkfifo(fifo_manifest / "sources.json")
                with self.assertRaises(ui_sources.UiSourcesError):
                    ui_sources.load_ui_sources(fifo_manifest)

    _HOSTILE_MANIFEST_CASES = (
        ("malformed", "{", "malformed JSON"),
        ("non-object", '["not-an-object"]', "JSON object"),
        ("duplicate-key", '{"portable": ["../bad.c"], "portable": ["accent.c"], "optional": ["simd/draw_sse2.c"]}', "duplicate JSON key"),
        ("invalid-class", '{"portable": [], "optional": [], "extra": []}', "invalid classification key"),
        ("non-list-class", '{"portable": "not-a-list", "optional": []}', "JSON array"),
        ("invalid-type", '{"portable": [123], "optional": []}', "non-empty string"),
        ("traversal", '{"portable": ["../escape.c"], "optional": ["simd/draw_sse2.c"]}', "invalid path segment"),
        ("absolute", '{"portable": ["/etc/passwd.c"], "optional": ["simd/draw_sse2.c"]}', "absolute path forbidden"),
        ("duplicate-entry", '{"portable": ["accent.c", "accent.c"], "optional": ["simd/draw_sse2.c"]}', "duplicate"),
        ("missing-source", '{"portable": ["does_not_exist.c"], "optional": ["simd/draw_sse2.c"]}', "cannot stat"),
    )

    def test_planted_system_call_in_ui_controls_and_dialogs_is_refused(self):
        with tempfile.TemporaryDirectory() as temp:
            ui_copy = Path(temp) / "ui"
            shutil.copytree(ROOT / "ui", ui_copy)
            # Clean copy compiles and has zero unresolved external symbols.
            self.assertEqual(self._portable_unresolved_symbols(ui_copy), set())
            # Plant a Windows call into ui/controls/ and verify portable symbol inspection refuses it.
            (ui_copy / "controls").mkdir(exist_ok=True)
            (ui_copy / "controls" / "planted_ctrl.c").write_text(
                "extern void ExitProcess(unsigned code);\nvoid im_planted_ctrl_call(void) { ExitProcess(0u); }\n",
                encoding="utf-8",
            )
            m = json.loads((ui_copy / "sources.json").read_text(encoding="utf-8"))
            m["portable"].append("controls/planted_ctrl.c")
            (ui_copy / "sources.json").write_text(json.dumps(m), encoding="utf-8")
            self.assertIn("ExitProcess", self._portable_unresolved_symbols(ui_copy))
            (ui_copy / "controls" / "planted_ctrl.c").unlink()

            # Plant a Windows call into ui/dialogs/ and verify portable symbol inspection refuses it.
            (ui_copy / "dialogs").mkdir(exist_ok=True)
            (ui_copy / "dialogs" / "planted_dlg.c").write_text(
                "extern void ExitProcess(unsigned code);\nvoid im_planted_dlg_call(void) { ExitProcess(0u); }\n",
                encoding="utf-8",
            )
            m = json.loads((ui_copy / "sources.json").read_text(encoding="utf-8"))
            m["portable"].remove("controls/planted_ctrl.c")
            m["portable"].append("dialogs/planted_dlg.c")
            (ui_copy / "sources.json").write_text(json.dumps(m), encoding="utf-8")
            self.assertIn("ExitProcess", self._portable_unresolved_symbols(ui_copy))

    def test_cmake_enforces_ui_sources_and_incremental_reconfigure(self):
        part = {p["name"]: p for p in bootstrap.components()}
        src_part = {p["name"]: p for p in bootstrap.sources()}
        cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
        ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])
        with tempfile.TemporaryDirectory() as temp:
            base = Path(temp)
            sdk_copy = base / "sdk"
            sdk_copy.mkdir()
            for name in ("abi", "cmake", "include", "parts", "src", "tools", "toolchain.json"):
                src = ROOT / name
                dst = sdk_copy / name
                if src.is_dir():
                    shutil.copytree(src, dst)
                else:
                    shutil.copy2(src, dst)
            shutil.copy2(ROOT / "parts.json", sdk_copy / "parts.json")
            shutil.copytree(ROOT / "ui", sdk_copy / "ui")

            app_dir = base / "app"
            app_dir.mkdir()
            (app_dir / "main.c").write_text(
                "#include <impossible/base.h>\nint im_main(void) { return 0; }\n",
                encoding="utf-8",
            )
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(MiniCheck LANGUAGES C)\n"
                f'include("{sdk_copy.as_posix()}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(mini CONSOLE TIER 0 SOURCES main.c)\n",
                encoding="utf-8",
            )
            out_dir = base / "out"
            cfg_cmd = [
                cmake_exe, "-S", str(app_dir), "-B", str(out_dir), "-G", "Ninja",
                f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                f"-DCMAKE_TOOLCHAIN_FILE={sdk_copy / 'cmake/toolchain.cmake'}",
                f"-DIMPOSSIBLE_LLVM={bootstrap.home(part['llvm-mingw'])}",
                f"-DIMPOSSIBLE_LLVM_RUNTIMES={bootstrap.home(src_part['llvm-runtimes'])}",
                f"-DPython3_EXECUTABLE={sys.executable}",
                "-DCMAKE_BUILD_TYPE=Release",
            ]
            res_ok = subprocess.run(cfg_cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(res_ok.returncode, 0, res_ok.stderr)

            # Incremental rebuild detects an unnamed .c file added under ui/ via CONFIGURE_DEPENDS and fails.
            (sdk_copy / "ui" / "stray_incremental.c").write_text("int im_stray(void) { return 0; }\n", encoding="utf-8")
            res_stray = subprocess.run([ninja_exe, "-C", str(out_dir), "build.ninja"], capture_output=True, text=True, timeout=120)
            self.assertNotEqual(res_stray.returncode, 0, "CMake incremental reconfigure must refuse unnamed ui/*.c")
            self.assertIn("stray_incremental.c", res_stray.stdout + res_stray.stderr)
            (sdk_copy / "ui" / "stray_incremental.c").unlink()

            # Re-check clean reconfigure succeeds, then verify all paired manifest failure cases fail CMake reconfigure with diagnostics.
            orig_manifest = (sdk_copy / "ui" / "sources.json").read_text(encoding="utf-8")
            res_clean = subprocess.run([ninja_exe, "-C", str(out_dir), "build.ninja"], capture_output=True, text=True, timeout=120)
            self.assertEqual(res_clean.returncode, 0, res_clean.stderr)
            for label, bad_text, expected_diag in self._HOSTILE_MANIFEST_CASES:
                (sdk_copy / "ui" / "sources.json").write_text(bad_text, encoding="utf-8")
                res_bad = subprocess.run([ninja_exe, "-C", str(out_dir), "build.ninja"], capture_output=True, text=True, timeout=120)
                self.assertNotEqual(res_bad.returncode, 0, f"CMake reconfigure must refuse {label}")
                self.assertIn(expected_diag, res_bad.stdout + res_bad.stderr, f"missing diagnostic for {label}")
            (sdk_copy / "ui" / "sources.json").unlink()
            res_miss = subprocess.run([ninja_exe, "-C", str(out_dir), "build.ninja"], capture_output=True, text=True, timeout=120)
            self.assertNotEqual(res_miss.returncode, 0, "CMake reconfigure must refuse missing ui/sources.json")
            self.assertIn("cannot stat", res_miss.stdout + res_miss.stderr)
            if os.name != "nt":
                os.mkfifo(sdk_copy / "ui" / "sources.json")
                res_fifo = subprocess.run([ninja_exe, "-C", str(out_dir), "build.ninja"], capture_output=True, text=True, timeout=120)
                self.assertNotEqual(res_fifo.returncode, 0, "CMake reconfigure must refuse FIFO ui/sources.json")
                self.assertIn("non-regular file", res_fifo.stdout + res_fifo.stderr)
                (sdk_copy / "ui" / "sources.json").unlink()
                # Escaping symlink listed in ui/sources.json must be rejected through CMake reconfigure.
                outside_c = Path(temp) / "outside_escape.c"
                outside_c.write_text("int im_outside(void) { return 0; }\n", encoding="utf-8")
                sym_c = sdk_copy / "ui" / "escape_link.c"
                sym_c.symlink_to(outside_c)
                bad_sym = json.loads(orig_manifest)
                bad_sym["portable"].append("escape_link.c")
                (sdk_copy / "ui" / "sources.json").write_text(json.dumps(bad_sym), encoding="utf-8")
                res_sym = subprocess.run([ninja_exe, "-C", str(out_dir), "build.ninja"], capture_output=True, text=True, timeout=120)
                self.assertNotEqual(res_sym.returncode, 0, "CMake reconfigure must refuse escaping symlink in ui/")
                self.assertIn("escapes ui/", res_sym.stdout + res_sym.stderr)
                sym_c.unlink()
                # Unreadable manifest must be rejected through CMake reconfigure (when not root).
                (sdk_copy / "ui" / "sources.json").write_text(orig_manifest, encoding="utf-8")
                if hasattr(os, "geteuid") and os.geteuid() != 0:
                    os.chmod(sdk_copy / "ui" / "sources.json", 0)
                    try:
                        res_unr = subprocess.run([ninja_exe, "-C", str(out_dir), "build.ninja"], capture_output=True, text=True, timeout=120)
                        self.assertNotEqual(res_unr.returncode, 0, "CMake reconfigure must refuse unreadable ui/sources.json")
                        self.assertIn("cannot read", res_unr.stdout + res_unr.stderr)
                    finally:
                        os.chmod(sdk_copy / "ui" / "sources.json", 0o644)
            (sdk_copy / "ui" / "sources.json").write_text(orig_manifest, encoding="utf-8")
            # Missing ui/ directory entirely must fail closed in CMake configure (never silently skip validation).
            shutil.rmtree(sdk_copy / "ui")
            res_nodir = subprocess.run(cfg_cmd, capture_output=True, text=True, timeout=120)
            self.assertNotEqual(res_nodir.returncode, 0, "CMake configure must refuse missing ui/ directory")
            self.assertIn("ui directory does not exist", " ".join((res_nodir.stdout + res_nodir.stderr).split()))

    def test_win_host_header_compiles_with_sdk_include_only(self):
        with tempfile.TemporaryDirectory() as temp:
            src = Path(temp) / "consumer.c"
            obj = Path(temp) / "consumer.o"
            src.write_text(
                "#include <impossible/win_host.h>\n"
                "void check_decl(struct im_host *h, im_window *w) { im_win_host_init(h, w); }\n",
                encoding="utf-8",
            )
            subprocess.run([str(LLVM / f"clang{EXE}"), "--target=x86_64-w64-mingw32", "-std=gnu23", "-ffreestanding",
                            "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", "-c", str(src), "-o", str(obj)],
                           check=True, timeout=60)


@unittest.skipUnless((WINUI / "LICENSE").is_file(), f"no WinUI checkout at {WINUI}")
class Generated(unittest.TestCase):
    def test_the_theme_data_is_what_the_pinned_winui_gives(self):
        result = subprocess.run([sys.executable, str(ROOT / "tools/winui/resources.py"), str(WINUI), "--check"],
                                capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_the_compiled_templates_match_the_pinned_winui(self):
        script = str(ROOT / "tools/winui/templates.py")
        res = subprocess.run([sys.executable, script, str(WINUI), "--check"], capture_output=True, text=True, timeout=120)
        self.assertEqual(res.returncode, 0, res.stderr)

        # Round-trip listing must match the complete ordered element, state, and transition inventory for all compiled templates.
        listed = subprocess.run([sys.executable, script, str(WINUI), "--list"], capture_output=True, text=True, timeout=120, check=True).stdout
        blocks = {}
        current = None
        for line in listed.splitlines():
            if line.startswith("TEMPLATE["):
                current = line.split("] ", 1)[1].split(": setters=", 1)[0]
                blocks[current] = []
            elif current is not None:
                blocks[current].append(line.strip())
        expected_inventory = {
            "DefaultButtonStyle (Button)": [
                "ELEM[0] parent=-1 IM_ELEM_CONTENT_PRESENTER name=ContentPresenter",
                "ELEM[1] parent=0 IM_ELEM_BRUSH_TRANSITION name=-",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=1 anims=3",
                "STATE Pressed: setters=1 anims=3",
                "STATE Disabled: setters=1 anims=3",
            ],
            "AccentButtonStyle (Button)": [
                "ELEM[0] parent=-1 IM_ELEM_CONTENT_PRESENTER name=ContentPresenter",
                "ELEM[1] parent=0 IM_ELEM_BRUSH_TRANSITION name=-",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=0 anims=3",
                "STATE Pressed: setters=0 anims=3",
                "STATE Disabled: setters=0 anims=3",
            ],
            "SubtleButtonStyle (Button)": [
                "ELEM[0] parent=-1 IM_ELEM_CONTENT_PRESENTER name=ContentPresenter",
                "ELEM[1] parent=0 IM_ELEM_BRUSH_TRANSITION name=-",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=1 anims=3",
                "STATE Pressed: setters=1 anims=3",
                "STATE Disabled: setters=1 anims=3",
            ],
            "SwitchThumb.Template (Thumb)": [
                "ELEM[0] parent=-1 IM_ELEM_RECTANGLE name=-",
            ],
            "DefaultToggleSwitchStyle (ToggleSwitch)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=-",
                "ELEM[1] parent=0 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[2] parent=0 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[3] parent=0 IM_ELEM_CONTENT_PRESENTER name=HeaderContentPresenter",
                "ELEM[4] parent=0 IM_ELEM_GRID name=-",
                "ELEM[5] parent=4 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[6] parent=4 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[7] parent=4 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[8] parent=4 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[9] parent=4 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[10] parent=4 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[11] parent=4 IM_ELEM_GRID name=SwitchAreaGrid",
                "ELEM[12] parent=4 IM_ELEM_CONTENT_PRESENTER name=OffContentPresenter",
                "ELEM[13] parent=4 IM_ELEM_CONTENT_PRESENTER name=OnContentPresenter",
                "ELEM[14] parent=4 IM_ELEM_RECTANGLE name=OuterBorder",
                "ELEM[15] parent=4 IM_ELEM_RECTANGLE name=SwitchKnobBounds",
                "ELEM[16] parent=4 IM_ELEM_GRID name=SwitchKnob",
                "ELEM[17] parent=16 IM_ELEM_BORDER name=SwitchKnobOn",
                "ELEM[18] parent=17 IM_ELEM_COMPOSITE_TRANSFORM name=-",
                "ELEM[19] parent=16 IM_ELEM_RECTANGLE name=SwitchKnobOff",
                "ELEM[20] parent=19 IM_ELEM_COMPOSITE_TRANSFORM name=-",
                "ELEM[21] parent=16 IM_ELEM_TRANSLATE_TRANSFORM name=KnobTranslateTransform",
                "ELEM[22] parent=4 IM_ELEM_THUMB name=SwitchThumb",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=11",
                "STATE PointerOver: setters=0 anims=11",
                "STATE Pressed: setters=4 anims=11",
                "STATE Disabled: setters=0 anims=14",
                "GROUP ToggleStates: states=3 transitions=5",
                "STATE Dragging: setters=0 anims=0",
                "STATE Off: setters=0 anims=0",
                "STATE On: setters=0 anims=5",
                "TRANSITION Dragging -> On dur=0ms anims=5",
                "TRANSITION On -> Dragging dur=0ms anims=3",
                "TRANSITION Dragging -> Off dur=0ms anims=4",
                "TRANSITION On -> Off dur=0ms anims=1",
                "TRANSITION Off -> On dur=0ms anims=5",
                "GROUP ContentStates: states=2 transitions=0",
                "STATE OffContent: setters=0 anims=2",
                "STATE OnContent: setters=0 anims=2",
            ],
            "DeleteButtonStyle (Button)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=ButtonLayoutGrid",
                "ELEM[1] parent=0 IM_ELEM_TEXT_BLOCK name=GlyphElement",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=0 anims=3",
                "STATE Pressed: setters=0 anims=3",
                "STATE Disabled: setters=0 anims=1",
            ],
            "DefaultTextBoxStyle (TextBox)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=-",
                "ELEM[1] parent=0 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[2] parent=0 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[3] parent=0 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[4] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[5] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[6] parent=0 IM_ELEM_CONTENT_PRESENTER name=HeaderContentPresenter",
                "ELEM[7] parent=0 IM_ELEM_BORDER name=BorderElement",
                "ELEM[8] parent=0 IM_ELEM_SCROLL_VIEWER name=ContentElement",
                "ELEM[9] parent=0 IM_ELEM_TEXT_BLOCK name=PlaceholderTextContentPresenter",
                "ELEM[10] parent=0 IM_ELEM_BUTTON name=DeleteButton",
                "ELEM[11] parent=0 IM_ELEM_CONTENT_PRESENTER name=DescriptionPresenter",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE Disabled: setters=0 anims=5",
                "STATE PointerOver: setters=0 anims=4",
                "STATE Focused: setters=0 anims=5",
                "GROUP ButtonStates: states=2 transitions=0",
                "STATE ButtonVisible: setters=0 anims=1",
                "STATE ButtonCollapsed: setters=0 anims=0",
            ],
            "ListView.ItemContainerTransitions (ListView)": [
                "ELEM[0] parent=-1 IM_ELEM_ADD_DELETE_THEME_TRANSITION name=-",
                "ELEM[1] parent=-1 IM_ELEM_CONTENT_THEME_TRANSITION name=-",
                "ELEM[2] parent=-1 IM_ELEM_REORDER_THEME_TRANSITION name=-",
                "ELEM[3] parent=-1 IM_ELEM_ENTRANCE_THEME_TRANSITION name=-",
            ],
            "ListView.ItemsPanel (ListView)": [
                "ELEM[0] parent=-1 IM_ELEM_ITEMS_STACK_PANEL name=-",
            ],
            "ListView (ListView)": [
                "ELEM[0] parent=-1 IM_ELEM_BORDER name=-",
                "ELEM[1] parent=0 IM_ELEM_SCROLL_VIEWER name=ScrollViewer",
                "ELEM[2] parent=1 IM_ELEM_ITEMS_PRESENTER name=-",
            ],
            "DefaultListViewItemStyle (ListViewItem)": [
                "ELEM[0] parent=-1 IM_ELEM_LIST_VIEW_ITEM_PRESENTER name=Root",
            ],
            "ListViewItemExpanded (ListViewItem)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=ContentBorder",
                "ELEM[1] parent=0 IM_ELEM_SCALE_TRANSFORM name=ContentBorderScale",
                "ELEM[2] parent=0 IM_ELEM_RECTANGLE name=BorderBackground",
                "ELEM[3] parent=0 IM_ELEM_GRID name=ContentPresenterGrid",
                "ELEM[4] parent=3 IM_ELEM_TRANSLATE_TRANSFORM name=ContentPresenterTranslateTransform",
                "ELEM[5] parent=3 IM_ELEM_CONTENT_PRESENTER name=ContentPresenter",
                "ELEM[6] parent=0 IM_ELEM_TEXT_BLOCK name=PlaceholderTextBlock",
                "ELEM[7] parent=0 IM_ELEM_RECTANGLE name=PlaceholderRect",
                "ELEM[8] parent=0 IM_ELEM_BORDER name=MultiSelectSquare",
                "ELEM[9] parent=8 IM_ELEM_RECTANGLE_GEOMETRY name=-",
                "ELEM[10] parent=9 IM_ELEM_TRANSLATE_TRANSFORM name=MultiSelectClipTransform",
                "ELEM[11] parent=8 IM_ELEM_TRANSLATE_TRANSFORM name=MultiSelectCheckBoxTransform",
                "ELEM[12] parent=8 IM_ELEM_FONT_ICON name=MultiSelectCheck",
                "ELEM[13] parent=0 IM_ELEM_BORDER name=MultiArrangeOverlayTextBorder",
                "ELEM[14] parent=13 IM_ELEM_TEXT_BLOCK name=MultiArrangeOverlayText",
                "GROUP CommonStates: states=6 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=0 anims=5",
                "STATE Pressed: setters=0 anims=5",
                "STATE Selected: setters=0 anims=6",
                "STATE PointerOverSelected: setters=0 anims=6",
                "STATE PressedSelected: setters=0 anims=6",
                "GROUP DisabledStates: states=2 transitions=0",
                "STATE Enabled: setters=0 anims=0",
                "STATE Disabled: setters=0 anims=1",
                "GROUP MultiSelectStates: states=2 transitions=0",
                "STATE MultiSelectDisabled: setters=0 anims=4",
                "STATE MultiSelectEnabled: setters=0 anims=6",
                "GROUP DataVirtualizationStates: states=2 transitions=0",
                "STATE DataAvailable: setters=0 anims=0",
                "STATE DataPlaceholder: setters=0 anims=2",
                "GROUP ReorderHintStates: states=5 transitions=1",
                "STATE NoReorderHint: setters=0 anims=0",
                "STATE BottomReorderHint: setters=0 anims=1",
                "STATE TopReorderHint: setters=0 anims=1",
                "STATE RightReorderHint: setters=0 anims=1",
                "STATE LeftReorderHint: setters=0 anims=1",
                "TRANSITION * -> NoReorderHint dur=200ms anims=0",
                "GROUP DragStates: states=11 transitions=1",
                "STATE NotDragging: setters=0 anims=0",
                "STATE Dragging: setters=0 anims=2",
                "STATE DraggingTarget: setters=0 anims=0",
                "STATE MultipleDraggingPrimary: setters=0 anims=8",
                "STATE MultipleDraggingSecondary: setters=0 anims=0",
                "STATE DraggedPlaceholder: setters=0 anims=0",
                "STATE Reordering: setters=0 anims=1",
                "STATE ReorderingTarget: setters=0 anims=3",
                "STATE MultipleReorderingPrimary: setters=0 anims=7",
                "STATE ReorderedPlaceholder: setters=0 anims=1",
                "STATE DragOver: setters=0 anims=1",
                "TRANSITION * -> NotDragging dur=200ms anims=0",
            ],
            "DefaultToolTipStyle (ToolTip)": [
                "ELEM[0] parent=-1 IM_ELEM_CONTENT_PRESENTER name=LayoutRoot",
                "GROUP OpenStates: states=2 transitions=0",
                "STATE Closed: setters=0 anims=1",
                "STATE Opened: setters=0 anims=1",
            ],
            "DefaultTitleBarStyle (controls:TitleBar)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=PART_LayoutRoot",
                "ELEM[1] parent=0 IM_ELEM_COLUMN_DEFINITION name=LeftPaddingColumn",
                "ELEM[2] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[3] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[4] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[5] parent=0 IM_ELEM_COLUMN_DEFINITION name=LeftHeaderPaddingColumn",
                "ELEM[6] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[7] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[8] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[9] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[10] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[11] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[12] parent=0 IM_ELEM_COLUMN_DEFINITION name=RightPaddingColumn",
                "ELEM[13] parent=0 IM_ELEM_BUTTON name=PART_BackButton",
                "ELEM[14] parent=0 IM_ELEM_BUTTON name=PART_PaneToggleButton",
                "ELEM[15] parent=0 IM_ELEM_CONTENT_PRESENTER name=PART_LeftHeaderPresenter",
                "ELEM[16] parent=0 IM_ELEM_VIEWBOX name=PART_Icon",
                "ELEM[17] parent=0 IM_ELEM_TEXT_BLOCK name=PART_TitleText",
                "ELEM[18] parent=0 IM_ELEM_TEXT_BLOCK name=PART_SubtitleText",
                "ELEM[19] parent=0 IM_ELEM_GRID name=PART_ContentPresenterGrid",
                "ELEM[20] parent=19 IM_ELEM_CONTENT_PRESENTER name=PART_ContentPresenter",
                "ELEM[21] parent=0 IM_ELEM_CONTENT_PRESENTER name=PART_RightHeaderPresenter",
                "GROUP BackButtonGroup: states=3 transitions=0",
                "STATE BackButtonCollapsed: setters=0 anims=0",
                "STATE BackButtonVisible: setters=1 anims=0",
                "STATE BackButtonDeactivated: setters=2 anims=0",
                "GROUP PaneToggleButtonGroup: states=3 transitions=0",
                "STATE PaneToggleButtonCollapsed: setters=0 anims=0",
                "STATE PaneToggleButtonVisible: setters=1 anims=0",
                "STATE PaneToggleButtonDeactivated: setters=2 anims=0",
                "GROUP LeftHeaderGroup: states=3 transitions=0",
                "STATE LeftHeaderCollapsed: setters=0 anims=0",
                "STATE LeftHeaderVisible: setters=1 anims=0",
                "STATE LeftHeaderDeactivated: setters=2 anims=0",
                "GROUP IconGroup: states=3 transitions=0",
                "STATE IconCollapsed: setters=0 anims=0",
                "STATE IconVisible: setters=1 anims=0",
                "STATE IconDeactivated: setters=2 anims=0",
                "GROUP TitleTextGroup: states=3 transitions=0",
                "STATE TitleTextCollapsed: setters=0 anims=0",
                "STATE TitleTextVisible: setters=1 anims=0",
                "STATE TitleTextDeactivated: setters=2 anims=0",
                "GROUP SubtitleTextGroup: states=3 transitions=0",
                "STATE SubtitleTextCollapsed: setters=0 anims=0",
                "STATE SubtitleTextVisible: setters=1 anims=0",
                "STATE SubtitleTextDeactivated: setters=2 anims=0",
                "GROUP ContentGroup: states=3 transitions=0",
                "STATE ContentCollapsed: setters=0 anims=0",
                "STATE ContentVisible: setters=1 anims=0",
                "STATE ContentDeactivated: setters=2 anims=0",
                "GROUP RightHeaderGroup: states=3 transitions=0",
                "STATE RightHeaderCollapsed: setters=0 anims=0",
                "STATE RightHeaderVisible: setters=1 anims=0",
                "STATE RightHeaderDeactivated: setters=2 anims=0",
                "GROUP HeightGroup: states=2 transitions=0",
                "STATE CompactHeight: setters=0 anims=0",
                "STATE ExpandedHeight: setters=1 anims=0",
                "GROUP DisplayModeGroup: states=2 transitions=0",
                "STATE Expanded: setters=0 anims=0",
                "STATE Compact: setters=4 anims=0",
                "GROUP LeftHeaderSpacingGroup: states=2 transitions=0",
                "STATE DefaultSpacing: setters=0 anims=0",
                "STATE NegativeInsetSpacing: setters=1 anims=0",
            ],
            "DefaultMenuFlyoutItemStyle (MenuFlyoutItem)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=LayoutRoot",
                "ELEM[1] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[2] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[3] parent=0 IM_ELEM_VIEWBOX name=IconRoot",
                "ELEM[4] parent=3 IM_ELEM_CONTENT_PRESENTER name=IconContent",
                "ELEM[5] parent=0 IM_ELEM_TEXT_BLOCK name=TextBlock",
                "ELEM[6] parent=0 IM_ELEM_TEXT_BLOCK name=KeyboardAcceleratorTextBlock",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=4 anims=0",
                "STATE Pressed: setters=4 anims=0",
                "STATE Disabled: setters=4 anims=0",
                "GROUP CheckPlaceholderStates: states=4 transitions=0",
                "STATE NoPlaceholder: setters=0 anims=0",
                "STATE CheckPlaceholder: setters=1 anims=0",
                "STATE IconPlaceholder: setters=2 anims=0",
                "STATE CheckAndIconPlaceholder: setters=3 anims=0",
                "GROUP PaddingSizeStates: states=2 transitions=0",
                "STATE DefaultPadding: setters=0 anims=0",
                "STATE NarrowPadding: setters=0 anims=1",
                "GROUP KeyboardAcceleratorTextVisibility: states=2 transitions=0",
                "STATE KeyboardAcceleratorTextCollapsed: setters=0 anims=0",
                "STATE KeyboardAcceleratorTextVisible: setters=1 anims=0",
            ],
            "DefaultToggleMenuFlyoutItemStyle (ToggleMenuFlyoutItem)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=LayoutRoot",
                "ELEM[1] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[2] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[3] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[4] parent=0 IM_ELEM_FONT_ICON name=CheckGlyph",
                "ELEM[5] parent=0 IM_ELEM_VIEWBOX name=IconRoot",
                "ELEM[6] parent=5 IM_ELEM_CONTENT_PRESENTER name=IconContent",
                "ELEM[7] parent=0 IM_ELEM_TEXT_BLOCK name=TextBlock",
                "ELEM[8] parent=0 IM_ELEM_TEXT_BLOCK name=KeyboardAcceleratorTextBlock",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=5 anims=0",
                "STATE Pressed: setters=5 anims=0",
                "STATE Disabled: setters=4 anims=0",
                "GROUP CheckStates: states=4 transitions=0",
                "STATE Unchecked: setters=0 anims=0",
                "STATE Checked: setters=1 anims=0",
                "STATE UncheckedWithIcon: setters=2 anims=0",
                "STATE CheckedWithIcon: setters=3 anims=0",
                "GROUP PaddingSizeStates: states=2 transitions=0",
                "STATE DefaultPadding: setters=0 anims=0",
                "STATE NarrowPadding: setters=0 anims=1",
                "GROUP KeyboardAcceleratorTextVisibility: states=2 transitions=0",
                "STATE KeyboardAcceleratorTextCollapsed: setters=0 anims=0",
                "STATE KeyboardAcceleratorTextVisible: setters=1 anims=0",
            ],
            "DefaultMenuFlyoutSubItemStyle (MenuFlyoutSubItem)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=LayoutRoot",
                "ELEM[1] parent=0 IM_ELEM_GRID name=-",
                "ELEM[2] parent=1 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[3] parent=1 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[4] parent=1 IM_ELEM_VIEWBOX name=IconRoot",
                "ELEM[5] parent=4 IM_ELEM_CONTENT_PRESENTER name=IconContent",
                "ELEM[6] parent=1 IM_ELEM_TEXT_BLOCK name=TextBlock",
                "ELEM[7] parent=1 IM_ELEM_FONT_ICON name=SubItemChevron",
                "GROUP CommonStates: states=5 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=4 anims=0",
                "STATE Pressed: setters=4 anims=0",
                "STATE SubMenuOpened: setters=4 anims=0",
                "STATE Disabled: setters=4 anims=0",
                "GROUP CheckPlaceholderStates: states=4 transitions=0",
                "STATE NoPlaceholder: setters=0 anims=0",
                "STATE CheckPlaceholder: setters=1 anims=0",
                "STATE IconPlaceholder: setters=2 anims=0",
                "STATE CheckAndIconPlaceholder: setters=3 anims=0",
                "GROUP PaddingSizeStates: states=2 transitions=0",
                "STATE DefaultPadding: setters=0 anims=0",
                "STATE NarrowPadding: setters=0 anims=1",
            ],
            "Button (Button)": [
                "ELEM[0] parent=-1 IM_ELEM_CONTENT_PRESENTER name=ContentPresenter",
            ],
            "DefaultSplitMenuFlyoutItemStyle (SplitMenuFlyoutItem)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=RootGrid",
                "ELEM[1] parent=0 IM_ELEM_GRID name=BackgroundGrid",
                "ELEM[2] parent=1 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[3] parent=1 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[4] parent=1 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[5] parent=1 IM_ELEM_BUTTON name=PrimaryButton",
                "ELEM[6] parent=1 IM_ELEM_BORDER name=SeparatorGrid",
                "ELEM[7] parent=1 IM_ELEM_BUTTON name=SecondaryButton",
                "ELEM[8] parent=0 IM_ELEM_GRID name=LayoutGrid",
                "ELEM[9] parent=8 IM_ELEM_GRID name=-",
                "ELEM[10] parent=9 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[11] parent=9 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[12] parent=9 IM_ELEM_VIEWBOX name=IconRoot",
                "ELEM[13] parent=12 IM_ELEM_CONTENT_PRESENTER name=IconContent",
                "ELEM[14] parent=9 IM_ELEM_TEXT_BLOCK name=TextBlock",
                "ELEM[15] parent=9 IM_ELEM_FONT_ICON name=FlyoutButtonChevron",
                "GROUP CommonStates: states=7 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PrimaryPointerOver: setters=3 anims=0",
                "STATE PrimaryPressed: setters=3 anims=0",
                "STATE SecondaryPointerOver: setters=2 anims=0",
                "STATE SecondaryPressed: setters=2 anims=0",
                "STATE SubMenuOpened: setters=2 anims=0",
                "STATE Disabled: setters=5 anims=0",
                "GROUP CheckPlaceholderStates: states=4 transitions=0",
                "STATE NoPlaceholder: setters=0 anims=0",
                "STATE CheckPlaceholder: setters=1 anims=0",
                "STATE IconPlaceholder: setters=2 anims=0",
                "STATE CheckAndIconPlaceholder: setters=3 anims=0",
                "GROUP PaddingSizeStates: states=2 transitions=0",
                "STATE DefaultPadding: setters=0 anims=0",
                "STATE NarrowPadding: setters=0 anims=1",
            ],
            "MenuFlyoutSeparator (MenuFlyoutSeparator)": [
                "ELEM[0] parent=-1 IM_ELEM_RECTANGLE name=-",
            ],
            "DefaultMenuFlyoutPresenterStyle (MenuFlyoutPresenter)": [
                "ELEM[0] parent=-1 IM_ELEM_BORDER name=-",
                "ELEM[1] parent=0 IM_ELEM_SCROLL_VIEWER name=MenuFlyoutPresenterScrollViewer",
                "ELEM[2] parent=1 IM_ELEM_ITEMS_PRESENTER name=-",
            ],
            "DefaultRadioMenuFlyoutItemStyle (controls:RadioMenuFlyoutItem)": [
                "ELEM[0] parent=-1 IM_ELEM_GRID name=LayoutRoot",
                "ELEM[1] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[2] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[3] parent=0 IM_ELEM_COLUMN_DEFINITION name=-",
                "ELEM[4] parent=0 IM_ELEM_FONT_ICON name=CheckGlyph",
                "ELEM[5] parent=0 IM_ELEM_VIEWBOX name=IconRoot",
                "ELEM[6] parent=5 IM_ELEM_CONTENT_PRESENTER name=IconContent",
                "ELEM[7] parent=0 IM_ELEM_TEXT_BLOCK name=TextBlock",
                "ELEM[8] parent=0 IM_ELEM_TEXT_BLOCK name=KeyboardAcceleratorTextBlock",
                "GROUP CommonStates: states=4 transitions=0",
                "STATE Normal: setters=0 anims=0",
                "STATE PointerOver: setters=5 anims=0",
                "STATE Pressed: setters=5 anims=0",
                "STATE Disabled: setters=4 anims=0",
                "GROUP CheckStates: states=4 transitions=0",
                "STATE Unchecked: setters=0 anims=0",
                "STATE Checked: setters=0 anims=1",
                "STATE UncheckedWithIcon: setters=2 anims=0",
                "STATE CheckedWithIcon: setters=2 anims=1",
                "GROUP PaddingSizeStates: states=2 transitions=0",
                "STATE DefaultPadding: setters=0 anims=0",
                "STATE NarrowPadding: setters=0 anims=1",
                "GROUP KeyboardAcceleratorTextVisibility: states=2 transitions=0",
                "STATE KeyboardAcceleratorTextCollapsed: setters=0 anims=0",
                "STATE KeyboardAcceleratorTextVisible: setters=1 anims=0",
            ],
            "Title.Template (ContentControl)": [
                "ELEM[0] parent=-1 IM_ELEM_CONTENT_PRESENTER name=-",
            ],
            "DefaultContentDialogStyle (ContentDialog)": [
                "ELEM[0] parent=-1 IM_ELEM_BORDER name=Container",
                "ELEM[1] parent=0 IM_ELEM_GRID name=LayoutRoot",
                "ELEM[2] parent=1 IM_ELEM_RECTANGLE name=SmokeLayerBackground",
                "ELEM[3] parent=1 IM_ELEM_BORDER name=BackgroundElement",
                "ELEM[4] parent=3 IM_ELEM_SCALE_TRANSFORM name=ScaleTransform",
                "ELEM[5] parent=3 IM_ELEM_GRID name=DialogSpace",
                "ELEM[6] parent=5 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[7] parent=5 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[8] parent=5 IM_ELEM_SCROLL_VIEWER name=ContentScrollViewer",
                "ELEM[9] parent=8 IM_ELEM_GRID name=-",
                "ELEM[10] parent=9 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[11] parent=9 IM_ELEM_ROW_DEFINITION name=-",
                "ELEM[12] parent=9 IM_ELEM_CONTENT_CONTROL name=Title",
                "ELEM[13] parent=9 IM_ELEM_CONTENT_PRESENTER name=Content",
                "ELEM[14] parent=5 IM_ELEM_GRID name=CommandSpace",
                "ELEM[15] parent=14 IM_ELEM_COLUMN_DEFINITION name=PrimaryColumn",
                "ELEM[16] parent=14 IM_ELEM_COLUMN_DEFINITION name=FirstSpacer",
                "ELEM[17] parent=14 IM_ELEM_COLUMN_DEFINITION name=SecondaryColumn",
                "ELEM[18] parent=14 IM_ELEM_COLUMN_DEFINITION name=SecondSpacer",
                "ELEM[19] parent=14 IM_ELEM_COLUMN_DEFINITION name=CloseColumn",
                "ELEM[20] parent=14 IM_ELEM_BUTTON name=PrimaryButton",
                "ELEM[21] parent=14 IM_ELEM_BUTTON name=SecondaryButton",
                "ELEM[22] parent=14 IM_ELEM_BUTTON name=CloseButton",
                "GROUP DialogShowingStates: states=3 transitions=2",
                "STATE DialogHidden: setters=0 anims=0",
                "STATE DialogShowing: setters=5 anims=0",
                "STATE DialogShowingWithoutSmokeLayer: setters=5 anims=0",
                "TRANSITION * -> DialogHidden dur=0ms anims=5",
                "TRANSITION * -> DialogShowing dur=0ms anims=4",
                "GROUP DialogSizingStates: states=2 transitions=0",
                "STATE DefaultDialogSizing: setters=0 anims=0",
                "STATE FullDialogSizing: setters=1 anims=0",
                "GROUP ButtonsVisibilityStates: states=8 transitions=0",
                "STATE AllVisible: setters=3 anims=0",
                "STATE NoneVisible: setters=1 anims=0",
                "STATE PrimaryVisible: setters=3 anims=0",
                "STATE SecondaryVisible: setters=3 anims=0",
                "STATE CloseVisible: setters=2 anims=0",
                "STATE PrimaryAndSecondaryVisible: setters=2 anims=0",
                "STATE PrimaryAndCloseVisible: setters=1 anims=0",
                "STATE SecondaryAndCloseVisible: setters=1 anims=0",
                "GROUP DefaultButtonStates: states=4 transitions=0",
                "STATE NoDefaultButton: setters=0 anims=0",
                "STATE PrimaryAsDefaultButton: setters=1 anims=0",
                "STATE SecondaryAsDefaultButton: setters=1 anims=0",
                "STATE CloseAsDefaultButton: setters=1 anims=0",
                "GROUP DialogBorderStates: states=2 transitions=0",
                "STATE NoBorder: setters=0 anims=0",
                "STATE AccentColorBorder: setters=1 anims=0",
            ],
        }
        self.assertEqual(blocks, expected_inventory)

        # Compiled templates must never emit Microsoft font names (Segoe).
        h_orig = (ROOT / "ui/template_data.h").read_text(encoding="utf-8")
        c_orig = (ROOT / "ui/template_data.c").read_text(encoding="utf-8")
        self.assertNotIn("Segoe", h_orig)
        self.assertNotIn("Segoe", c_orig)

        # Independently corrupt template_data.h and template_data.c in scratch: --check must fail without repairing.
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            (tdir / "template_data.h").write_text(h_orig, encoding="utf-8")
            (tdir / "template_data.c").write_text(c_orig, encoding="utf-8")
            ok = subprocess.run([sys.executable, script, str(WINUI), "--check", "--out-dir", str(tdir)], capture_output=True, text=True, timeout=120)
            self.assertEqual(ok.returncode, 0, ok.stderr)

            mut_h = h_orig + "\n/* drift */\n"
            (tdir / "template_data.h").write_text(mut_h, encoding="utf-8")
            bad_h = subprocess.run([sys.executable, script, str(WINUI), "--check", "--out-dir", str(tdir)], capture_output=True, text=True, timeout=120)
            self.assertNotEqual(bad_h.returncode, 0)
            self.assertEqual((tdir / "template_data.h").read_text(encoding="utf-8"), mut_h)

            (tdir / "template_data.h").write_text(h_orig, encoding="utf-8")
            mut_c = c_orig.replace("IM_BRUSH_ButtonBorderBrushPointerOver", "IM_BRUSH_ButtonBorderBrushPressed", 1)
            (tdir / "template_data.c").write_text(mut_c, encoding="utf-8")
            bad_c = subprocess.run([sys.executable, script, str(WINUI), "--check", "--out-dir", str(tdir)], capture_output=True, text=True, timeout=120)
            self.assertNotEqual(bad_c.returncode, 0)
            self.assertEqual((tdir / "template_data.c").read_text(encoding="utf-8"), mut_c)


class TemplateCompiler(unittest.TestCase):
    def test_generated_outputs_refuse_linked_and_special_destinations(self):
        from winui import resources
        with tempfile.TemporaryDirectory() as td:
            directory = Path(td).resolve()
            output = directory / "template_data.c"
            output.mkdir()
            with self.assertRaises(ValueError):
                resources.write_generated(output, "replacement")
            output.rmdir()
            target = directory / "target"
            target.write_text("keep", encoding="utf-8")
            os.link(target, output)
            with self.assertRaises(ValueError):
                resources.generated_matches(output, "keep")
            with self.assertRaises(ValueError):
                resources.write_generated(output, "replacement")
            output.unlink()
            if os.name != "nt":
                output.symlink_to(target)
                with self.assertRaises(ValueError):
                    resources.generated_matches(output, "keep")
                with self.assertRaises(ValueError):
                    resources.write_generated(output, "replacement")
                output.unlink()
            resources.write_generated(output, "fresh")
            self.assertEqual(output.read_text(encoding="utf-8"), "fresh")
            self.assertEqual(target.read_text(encoding="utf-8"), "keep")

    def test_title_bar_uses_sdk_tooltip_labels(self):
        compiled = (ROOT / "ui/template_data.c").read_text(encoding="utf-8")
        tooltips = [line for line in compiled.splitlines() if '"ToolTipService.ToolTip"' in line]
        for name in ("Go back", "Toggle navigation"):
            self.assertTrue(any(f'"{name}"' in line for line in tooltips), name)

    def _run_fixture(self, xaml, name="fixture.xaml"):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / name
            path.write_text(xaml, encoding="utf-8")
            res = subprocess.run([sys.executable, str(ROOT / "tools/winui/templates.py"), "--parse-file", str(path)],
                                 capture_output=True, text=True, timeout=30)
            return res, path

    def test_refuses_unknown_element_with_file_and_line(self):
        xaml = '<ControlTemplate TargetType="Button">\n  <Grid>\n    <BogusWidget />\n  </Grid>\n</ControlTemplate>\n'
        res, path = self._run_fixture(xaml)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:3:", res.stderr)
        self.assertIn("unknown element", res.stderr)

    def test_refuses_unknown_property_on_multiline_element_with_exact_line(self):
        xaml = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Border\n'
            '    Width="10"\n'
            '    BogusProp="42"\n'
            '    Height="20" />\n'
            '</ControlTemplate>\n'
        )
        res, path = self._run_fixture(xaml)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:4:", res.stderr)
        self.assertIn("BogusProp", res.stderr)

    def test_refuses_unknown_converter_with_file_and_line(self):
        xaml = (
            '<ControlTemplate TargetType="TextBox">\n'
            '  <TextBlock\n'
            '    Text="{Binding Value, Converter={StaticResource MyConv}}" />\n'
            '</ControlTemplate>\n'
        )
        res, path = self._run_fixture(xaml)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:3:", res.stderr)
        self.assertIn("converter", res.stderr.lower())

    def test_refuses_unknown_animation_with_file_and_line(self):
        xaml = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid>\n'
            '    <VisualStateManager.VisualStateGroups>\n'
            '      <VisualStateGroup Name="CommonStates">\n'
            '        <VisualState Name="Pressed">\n'
            '          <Storyboard>\n'
            '            <BogusAnimation TargetName="Root" />\n'
            '          </Storyboard>\n'
            '        </VisualState>\n'
            '      </VisualStateGroup>\n'
            '    </VisualStateManager.VisualStateGroups>\n'
            '  </Grid>\n'
            '</ControlTemplate>\n'
        )
        res, path = self._run_fixture(xaml)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:7:", res.stderr)
        self.assertIn("unknown animation", res.stderr)

    def test_refuses_unknown_binding_mode_with_file_and_line(self):
        xaml = (
            '<ControlTemplate TargetType="TextBox">\n'
            '  <TextBlock\n'
            '    Text="{Binding Value, Mode=Sideways}" />\n'
            '</ControlTemplate>\n'
        )
        res, path = self._run_fixture(xaml)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:3:", res.stderr)
        self.assertIn("binding mode", res.stderr.lower())

    def test_refuses_unknown_keyframe_attr_and_child_and_root(self):
        xaml_attr = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="Opacity">\n'
            '      <LinearDoubleKeyFrame Bogus="1" Value="1" />\n'
            '    </DoubleAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res, path = self._run_fixture(xaml_attr)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:4:", res.stderr)

        xaml_child = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="Opacity">\n'
            '      <LinearDoubleKeyFrame Value="1"><Unknown /></LinearDoubleKeyFrame>\n'
            '    </DoubleAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res2, path2 = self._run_fixture(xaml_child)
        self.assertNotEqual(res2.returncode, 0)
        self.assertIn(f"{path2}:4:", res2.stderr)

        res3, path3 = self._run_fixture("<Unknown />\n")
        self.assertNotEqual(res3.returncode, 0)
        self.assertIn(f"{path3}:1:", res3.stderr)

    def test_exact_attr_line_on_multiline_target_property_and_quoted_gt(self):
        xaml_tp = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation\n'
            '      Storyboard.TargetName="R"\n'
            '      Storyboard.TargetProperty="BogusProp" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res, path = self._run_fixture(xaml_tp)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:5:", res.stderr)

        xaml_gt = (
            '<ControlTemplate TargetType="Button">\n'
            '  <TextBlock Text="a > b"\n'
            '    BogusAfterGt="1" />\n'
            '</ControlTemplate>\n'
        )
        res2, path2 = self._run_fixture(xaml_gt)
        self.assertNotEqual(res2.returncode, 0)
        self.assertIn(f"{path2}:3:", res2.stderr)

    def test_grid_resources_do_not_leak_to_sibling_styles(self):
        xaml = (
            '<ResourceDictionary xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
            '  <Style x:Key="S1" TargetType="Button"><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button">\n'
            '    <Grid><Grid.Resources><Style x:Key="Local" TargetType="Button"><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button"><Border /></ControlTemplate></Setter.Value></Setter></Style></Grid.Resources></Grid>\n'
            '  </ControlTemplate></Setter.Value></Setter></Style>\n'
            '  <Style x:Key="S2" TargetType="Button"><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button">\n'
            '    <Button Style="{StaticResource Local}" />\n'
            '  </ControlTemplate></Setter.Value></Setter></Style>\n'
            '</ResourceDictionary>\n'
        )
        res, path = self._run_fixture(xaml)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:6:", res.stderr)

    def test_refuses_unknown_visual_state_property_with_exact_line(self):
        xaml = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid>\n'
            '    <VisualStateManager.VisualStateGroups>\n'
            '      <VisualStateGroup Name="CommonStates">\n'
            '        <VisualState\n'
            '          Name="Normal"\n'
            '          BogusStateAttr="1" />\n'
            '      </VisualStateGroup>\n'
            '    </VisualStateManager.VisualStateGroups>\n'
            '  </Grid>\n'
            '</ControlTemplate>\n'
        )
        res, path = self._run_fixture(xaml)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn(f"{path}:7:", res.stderr)
        self.assertIn("BogusStateAttr", res.stderr)

        xaml_ns = (
            '<ControlTemplate xmlns:vendor="urn:vendor" TargetType="Button">\n'
            '  <Grid>\n'
            '    <VisualStateManager.VisualStateGroups>\n'
            '      <VisualStateGroup Name="CommonStates">\n'
            '        <VisualState Name="Normal"\n'
            '          vendor:Name="Foreign" />\n'
            '      </VisualStateGroup>\n'
            '    </VisualStateManager.VisualStateGroups>\n'
            '  </Grid>\n'
            '</ControlTemplate>\n'
        )
        res_ns, path_ns = self._run_fixture(xaml_ns)
        self.assertNotEqual(res_ns.returncode, 0)
        self.assertIn(f"{path_ns}:6:", res_ns.stderr)
        self.assertIn("namespace", res_ns.stderr.lower())

        # Reverse order (vendor:Name before Name) must still report vendor:Name's exact line (line 5).
        xaml_rev = (
            '<ControlTemplate xmlns:vendor="urn:vendor" TargetType="Button">\n'
            '  <Grid>\n'
            '    <VisualStateManager.VisualStateGroups>\n'
            '      <VisualStateGroup Name="CommonStates">\n'
            '        <VisualState vendor:Name="Foreign"\n'
            '          Name="Normal" />\n'
            '      </VisualStateGroup>\n'
            '    </VisualStateManager.VisualStateGroups>\n'
            '  </Grid>\n'
            '</ControlTemplate>\n'
        )
        res_rev, path_rev = self._run_fixture(xaml_rev)
        self.assertNotEqual(res_rev.returncode, 0)
        self.assertIn(f"{path_rev}:5:", res_rev.stderr)

        # mc:Name (unsupported attribute in markup-compatibility namespace) must be rejected on its exact line (line 6).
        xaml_mc = (
            '<ControlTemplate xmlns:mc="http://schemas.openxmlformats.org/markup-compatibility/2006" TargetType="Button">\n'
            '  <Grid>\n'
            '    <VisualStateManager.VisualStateGroups>\n'
            '      <VisualStateGroup Name="CommonStates">\n'
            '        <VisualState\n'
            '          mc:Name="Foreign" />\n'
            '      </VisualStateGroup>\n'
            '    </VisualStateManager.VisualStateGroups>\n'
            '  </Grid>\n'
            '</ControlTemplate>\n'
        )
        res_mc, path_mc = self._run_fixture(xaml_mc)
        self.assertNotEqual(res_mc.returncode, 0)
        self.assertIn(f"{path_mc}:6:", res_mc.stderr)

        # Conditional XAML namespace (presentation?UnknownPredicate()) and implicit xml: prefix must be rejected on exact lines.
        xaml_cond = (
            '<ControlTemplate xmlns:q="http://schemas.microsoft.com/winfx/2006/xaml/presentation?UnknownPredicate()" TargetType="Button">\n'
            '  <Grid>\n'
            '    <VisualStateManager.VisualStateGroups>\n'
            '      <VisualStateGroup Name="CommonStates">\n'
            '        <VisualState\n'
            '          q:Name="Foreign" />\n'
            '      </VisualStateGroup>\n'
            '    </VisualStateManager.VisualStateGroups>\n'
            '  </Grid>\n'
            '</ControlTemplate>\n'
        )
        res_cond, path_cond = self._run_fixture(xaml_cond)
        self.assertNotEqual(res_cond.returncode, 0)
        self.assertIn(f"{path_cond}:6:", res_cond.stderr)

        xaml_xml = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid>\n'
            '    <VisualStateManager.VisualStateGroups>\n'
            '      <VisualStateGroup Name="CommonStates">\n'
            '        <VisualState Name="Normal"\n'
            '          xml:lang="en" />\n'
            '      </VisualStateGroup>\n'
            '    </VisualStateManager.VisualStateGroups>\n'
            '  </Grid>\n'
            '</ControlTemplate>\n'
        )
        res_xml, path_xml = self._run_fixture(xaml_xml)
        self.assertNotEqual(res_xml.returncode, 0)
        self.assertIn(f"{path_xml}:6:", res_xml.stderr)

        # controls:Name, VisualState.Setters attributes, and non-ASCII attribute names must all be rejected on exact lines.
        xaml_ctrl = (
            '<ControlTemplate xmlns:c="using:Microsoft.UI.Xaml.Controls" TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G">\n'
            '    <VisualState\n'
            '      c:Name="Foreign" />\n'
            '  </VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_ctrl, path_ctrl = self._run_fixture(xaml_ctrl)
        self.assertNotEqual(res_ctrl.returncode, 0)
        self.assertIn(f"{path_ctrl}:4:", res_ctrl.stderr)

        xaml_wrap = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S">\n'
            '    <VisualState.Setters\n'
            '      Bogus="1" />\n'
            '  </VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_wrap, path_wrap = self._run_fixture(xaml_wrap)
        self.assertNotEqual(res_wrap.returncode, 0)
        self.assertIn(f"{path_wrap}:4:", res_wrap.stderr)

        xaml_uni = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G">\n'
            '    <VisualState Name="Normal"\n'
            '      \u00e9chec="1" />\n'
            '  </VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_uni, path_uni = self._run_fixture(xaml_uni)
        self.assertNotEqual(res_uni.returncode, 0)
        self.assertIn(f"{path_uni}:4:", res_uni.stderr)

        # Bare Key on VisualState, Setter.Value attributes inside VisualState.Setters, and foreign-namespace elements must be rejected.
        xaml_key = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G">\n'
            '    <VisualState\n'
            '      Key="Foreign" />\n'
            '  </VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_key, path_key = self._run_fixture(xaml_key)
        self.assertNotEqual(res_key.returncode, 0)
        self.assertIn(f"{path_key}:4:", res_key.stderr)

        xaml_sv = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="Box.Width"><Setter.Value\n'
            '      Bogus="1" /></Setter>\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_sv, path_sv = self._run_fixture(xaml_sv)
        self.assertNotEqual(res_sv.returncode, 0)
        self.assertIn(f"{path_sv}:4:", res_sv.stderr)

        xaml_f_el = (
            '<ControlTemplate xmlns:vendor="urn:vendor" TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S">\n'
            '    <vendor:Storyboard />\n'
            '  </VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_fe, path_fe = self._run_fixture(xaml_f_el)
        self.assertNotEqual(res_fe.returncode, 0)
        self.assertIn(f"{path_fe}:3:", res_fe.stderr)

        # x:Storyboard, VisualState Setter with both Target+Property, and multiline Property="Bogus" must be rejected on exact lines.
        xaml_xsb = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S">\n'
            '    <x:Storyboard />\n'
            '  </VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_xsb, path_xsb = self._run_fixture(xaml_xsb)
        self.assertNotEqual(res_xsb.returncode, 0)
        self.assertIn(f"{path_xsb}:3:", res_xsb.stderr)

        xaml_both = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="Box.Width"\n'
            '      Property="Bogus" Value="1" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_both, path_both = self._run_fixture(xaml_both)
        self.assertNotEqual(res_both.returncode, 0)
        self.assertIn(f"{path_both}:4:", res_both.stderr)

        xaml_prop = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter\n'
            '      Property="Bogus" Value="1" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_prop, path_prop = self._run_fixture(xaml_prop)
        self.assertNotEqual(res_prop.returncode, 0)
        self.assertIn(f"{path_prop}:4:", res_prop.stderr)

        # Keyframe scalar value elements must reject attributes, child elements, and presentation-namespace Boolean.
        xaml_kf_attr = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ObjectAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="IsHitTestVisible">\n'
            '      <DiscreteObjectKeyFrame KeyTime="0"><DiscreteObjectKeyFrame.Value><x:Boolean Bogus="1">True</x:Boolean></DiscreteObjectKeyFrame.Value></DiscreteObjectKeyFrame>\n'
            '    </ObjectAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_kfa, path_kfa = self._run_fixture(xaml_kf_attr)
        self.assertNotEqual(res_kfa.returncode, 0)
        self.assertIn(f"{path_kfa}:4:", res_kfa.stderr)

        xaml_kf_child = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ObjectAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="IsHitTestVisible">\n'
            '      <DiscreteObjectKeyFrame KeyTime="0"><DiscreteObjectKeyFrame.Value><x:Boolean>True<Unknown /></x:Boolean></DiscreteObjectKeyFrame.Value></DiscreteObjectKeyFrame>\n'
            '    </ObjectAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_kfc, path_kfc = self._run_fixture(xaml_kf_child)
        self.assertNotEqual(res_kfc.returncode, 0)
        self.assertIn(f"{path_kfc}:4:", res_kfc.stderr)

        xaml_pres_bool = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ObjectAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="IsHitTestVisible">\n'
            '      <DiscreteObjectKeyFrame KeyTime="0"><DiscreteObjectKeyFrame.Value><Boolean xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">True</Boolean></DiscreteObjectKeyFrame.Value></DiscreteObjectKeyFrame>\n'
            '    </ObjectAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_pb, path_pb = self._run_fixture(xaml_pres_bool)
        self.assertNotEqual(res_pb.returncode, 0)
        self.assertIn(f"{path_pb}:4:", res_pb.stderr)

        # Conflicting animation alias attrs, unqualified <Boolean>, and extra child in Style Setter.Value must all be rejected.
        xaml_alias = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation Storyboard.TargetName="R" Storyboard.TargetProperty="IsHitTestVisible"\n'
            '      TargetProperty="Bogus" To="1" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_al, path_al = self._run_fixture(xaml_alias)
        self.assertNotEqual(res_al.returncode, 0)
        self.assertIn(f"{path_al}:4:", res_al.stderr)

        xaml_unq_bool = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ObjectAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="IsHitTestVisible">\n'
            '      <DiscreteObjectKeyFrame KeyTime="0"><DiscreteObjectKeyFrame.Value><Boolean>True</Boolean></DiscreteObjectKeyFrame.Value></DiscreteObjectKeyFrame>\n'
            '    </ObjectAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_ub, path_ub = self._run_fixture(xaml_unq_bool)
        self.assertNotEqual(res_ub.returncode, 0)
        self.assertIn(f"{path_ub}:4:", res_ub.stderr)

        xaml_extra_sv = (
            '<Style TargetType="Button">\n'
            '  <Setter Property="Template">\n'
            '    <Setter.Value>\n'
            '      <ControlTemplate TargetType="Button"><Grid /></ControlTemplate>\n'
            '      <Unknown Bogus="1" />\n'
            '    </Setter.Value>\n'
            '  </Setter>\n'
            '</Style>\n'
        )
        res_esv, path_esv = self._run_fixture(xaml_extra_sv)
        self.assertNotEqual(res_esv.returncode, 0)
        self.assertIn(f"{path_esv}:5:", res_esv.stderr)

        # Compound TargetProperty with unknown intermediate segment and duplicate keyframe value wrappers must be rejected on exact lines.
        xaml_compound = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ColorAnimationUsingKeyFrames Storyboard.TargetName="R"\n'
            '      Storyboard.TargetProperty="(Border.Bogus).(SolidColorBrush.Color)" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_cmp, path_cmp = self._run_fixture(xaml_compound)
        self.assertNotEqual(res_cmp.returncode, 0)
        self.assertIn(f"{path_cmp}:4:", res_cmp.stderr)

        xaml_dup_kf = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ObjectAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="IsHitTestVisible">\n'
            '      <DiscreteObjectKeyFrame KeyTime="0">\n'
            '        <DiscreteObjectKeyFrame.Value><x:Boolean>True</x:Boolean></DiscreteObjectKeyFrame.Value>\n'
            '        <DiscreteObjectKeyFrame.Value><x:Boolean>False</x:Boolean></DiscreteObjectKeyFrame.Value>\n'
            '      </DiscreteObjectKeyFrame>\n'
            '    </ObjectAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_dkf, path_dkf = self._run_fixture(xaml_dup_kf)
        self.assertNotEqual(res_dkf.returncode, 0)
        self.assertIn(f"{path_dkf}:6:", res_dkf.stderr)

        # Invalid owner/member pairing, vendor-prefixed TargetProperty, and unknown first child before valid ControlTemplate must fail on exact lines.
        xaml_bad_pair = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ColorAnimationUsingKeyFrames Storyboard.TargetName="R"\n'
            '      Storyboard.TargetProperty="(SolidColorBrush.Padding).(SolidColorBrush.Color)" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_bp, path_bp = self._run_fixture(xaml_bad_pair)
        self.assertNotEqual(res_bp.returncode, 0)
        self.assertIn(f"{path_bp}:4:", res_bp.stderr)

        xaml_vtp = (
            '<ControlTemplate xmlns:vendor="urn:vendor" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ColorAnimationUsingKeyFrames Storyboard.TargetName="R"\n'
            '      Storyboard.TargetProperty="(vendor:Border.Background).(SolidColorBrush.Color)" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_vtp, path_vtp = self._run_fixture(xaml_vtp)
        self.assertNotEqual(res_vtp.returncode, 0)
        self.assertIn(f"{path_vtp}:4:", res_vtp.stderr)

        xaml_first_bad = (
            '<Style TargetType="Button">\n'
            '  <Setter Property="Template">\n'
            '    <Setter.Value>\n'
            '      <Unknown />\n'
            '      <ControlTemplate TargetType="Button"><Grid /></ControlTemplate>\n'
            '    </Setter.Value>\n'
            '  </Setter>\n'
            '</Style>\n'
        )
        res_fb, path_fb = self._run_fixture(xaml_first_bad)
        self.assertNotEqual(res_fb.returncode, 0)
        self.assertIn(f"{path_fb}:4:", res_fb.stderr)

        # Vendor-prefixed VisualState Setter Target must be rejected on its exact line, while valid (Border.Background) is accepted.
        xaml_vs_pfx = (
            '<ControlTemplate xmlns:vendor="urn:vendor" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter\n'
            '      Target="R.vendor:Opacity" Value="0" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_vsp, path_vsp = self._run_fixture(xaml_vs_pfx)
        self.assertNotEqual(res_vsp.returncode, 0)
        self.assertIn(f"{path_vsp}:4:", res_vsp.stderr)

        xaml_border_bg = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Border Name="B"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ObjectAnimationUsingKeyFrames Storyboard.TargetName="B" Storyboard.TargetProperty="(Border.Background)">\n'
            '      <DiscreteObjectKeyFrame KeyTime="0" Value="{x:Null}" />\n'
            '    </ObjectAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Border>\n'
            '</ControlTemplate>\n'
        )
        res_bbg, _ = self._run_fixture(xaml_border_bg)
        self.assertEqual(res_bbg.returncode, 0, res_bbg.stderr)

        # Keyframe-only property (KeyTime) must be rejected on VisualState Setter Target, while attached (Grid.Row) is accepted.
        xaml_kt = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter\n'
            '      Target="R.KeyTime" Value="0" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_kt, path_kt = self._run_fixture(xaml_kt)
        self.assertNotEqual(res_kt.returncode, 0)
        self.assertIn(f"{path_kt}:4:", res_kt.stderr)

        xaml_grid_row = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(Grid.Row)" Value="1" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_gr, _ = self._run_fixture(xaml_grid_row)
        self.assertEqual(res_gr.returncode, 0, res_gr.stderr)

        # Element-incompatible properties (R.Text, R.Duration), XAML directives (R.Load), missing target parts (Missing.Text), and brush paths (R.(Fill.Color)) must fail on line 4.
        for bad_target in ("R.Text", "R.Duration", "R.Load", "R.DeferLoadStrategy", "Missing.Text", "R.(Fill.Color)"):
            xaml_incompat = (
                '<ControlTemplate TargetType="Button">\n'
                '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
                '    <Setter\n'
                f'      Target="{bad_target}" Value="0" />\n'
                '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
                '</ControlTemplate>\n'
            )
            res_inc, path_inc = self._run_fixture(xaml_incompat)
            self.assertNotEqual(res_inc.returncode, 0, f"{bad_target} should be rejected on Grid")
            self.assertIn(f"{path_inc}:4:", res_inc.stderr)

        # Inherited Control/ContentControl/Panel properties on Thumb, ScrollViewer, ItemsStackPanel, and Button must be accepted.
        res_thumb, _ = self._run_fixture('<ControlTemplate TargetType="Button"><Thumb Padding="0" /></ControlTemplate>\n')
        self.assertEqual(res_thumb.returncode, 0, res_thumb.stderr)
        res_sv_c, _ = self._run_fixture('<ControlTemplate TargetType="Button"><ScrollViewer Content="hello" /></ControlTemplate>\n')
        self.assertEqual(res_sv_c.returncode, 0, res_sv_c.stderr)
        res_isp, _ = self._run_fixture('<ControlTemplate TargetType="Button"><ItemsStackPanel Background="Red" /></ControlTemplate>\n')
        self.assertEqual(res_isp.returncode, 0, res_isp.stderr)
        res_btn_ts, _ = self._run_fixture('<ControlTemplate TargetType="Button"><Button IsTextScaleFactorEnabled="True" /></ControlTemplate>\n')
        self.assertEqual(res_btn_ts.returncode, 0, res_btn_ts.stderr)

        # Property-only VisualState.Setters must reject directives, Duration, and owner-incompatible properties; unqualified Load/Key must be rejected.
        for bad_prop in ("Load", "Duration", "RadiusX", "Glyph", "Rect"):
            xaml_vp = (
                '<ControlTemplate TargetType="Button">\n'
                '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
                '    <Setter\n'
                f'      Property="{bad_prop}" Value="1" />\n'
                '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
                '</ControlTemplate>\n'
            )
            res_vp, path_vp = self._run_fixture(xaml_vp)
            self.assertNotEqual(res_vp.returncode, 0, f"Property={bad_prop} should be rejected")
            self.assertIn(f"{path_vp}:4:", res_vp.stderr)

        xaml_unq_load = '<ControlTemplate TargetType="Button">\n  <Grid\n    Load="True" />\n</ControlTemplate>\n'
        res_ul, path_ul = self._run_fixture(xaml_unq_load)
        self.assertNotEqual(res_ul.returncode, 0)
        self.assertIn(f"{path_ul}:3:", res_ul.stderr)

        xaml_unq_key = (
            '<Style\n'
            '  Key="Bogus" TargetType="Button">\n'
            '  <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button"><Grid /></ControlTemplate></Setter.Value></Setter>\n'
            '</Style>\n'
        )
        res_uk, path_uk = self._run_fixture(xaml_unq_key)
        self.assertNotEqual(res_uk.returncode, 0)
        self.assertIn(f"{path_uk}:2:", res_uk.stderr)

        # Unqualified Name on Style and storyboard animating RadiusX on a Grid must be rejected; ListViewItem.Content and TextBox.Text setters must be accepted.
        xaml_unq_sname = (
            '<Style\n'
            '  Name="Bogus" TargetType="Button">\n'
            '  <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button"><Grid /></ControlTemplate></Setter.Value></Setter>\n'
            '</Style>\n'
        )
        res_usn, path_usn = self._run_fixture(xaml_unq_sname)
        self.assertNotEqual(res_usn.returncode, 0)
        self.assertIn(f"{path_usn}:2:", res_usn.stderr)

        xaml_anim_owner = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation Storyboard.TargetName="R"\n'
            '      Storyboard.TargetProperty="RadiusX" To="4" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_ao, path_ao = self._run_fixture(xaml_anim_owner)
        self.assertNotEqual(res_ao.returncode, 0)
        self.assertIn(f"{path_ao}:4:", res_ao.stderr)

        for target_type, prop_name in (
            ("ListViewItem", "Content"),
            ("TextBox", "Text"),
            ("TextBox", "MaxHeight"),
            ("TextBox", "PlaceholderForeground"),
            ("TextBox", "DataContext"),
        ):
            xaml_ok_setter = (
                f'<ControlTemplate TargetType="{target_type}">\n'
                '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
                f'    <Setter Property="{prop_name}" Value="hi" />\n'
                '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
                '</ControlTemplate>\n'
            )
            res_ok, _ = self._run_fixture(xaml_ok_setter)
            self.assertEqual(res_ok.returncode, 0, res_ok.stderr)

        # Unqualified Name on Storyboard, stale Storyboard.TargetName, and wrong-owner compound TargetProperty must be rejected.
        xaml_unq_sb_name = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S">\n'
            '    <Storyboard Name="Test" />\n'
            '  </VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_sbn, path_sbn = self._run_fixture(xaml_unq_sb_name)
        self.assertNotEqual(res_sbn.returncode, 0)
        self.assertIn(f"{path_sbn}:3:", res_sbn.stderr)

        xaml_stale_target = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation Storyboard.TargetName="Missing"\n'
            '      Storyboard.TargetProperty="Opacity" To="0" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_st, path_st = self._run_fixture(xaml_stale_target)
        self.assertNotEqual(res_st.returncode, 0)
        self.assertIn(f"{path_st}:3:", res_st.stderr)

        xaml_wrong_compound = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation Storyboard.TargetName="R"\n'
            '      Storyboard.TargetProperty="(TranslateTransform.X)" To="4" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_wc, path_wc = self._run_fixture(xaml_wrong_compound)
        self.assertNotEqual(res_wc.returncode, 0)
        self.assertIn(f"{path_wc}:4:", res_wc.stderr)

        # Wrong animation attribute by kind, unqualified Ignorable, cross-control Style setter, and dotted brush TargetProperty.
        xaml_bad_anim_attr = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation Storyboard.TargetName="R" Storyboard.TargetProperty="Opacity"\n'
            '      Direction="Left" To="0" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_baa, path_baa = self._run_fixture(xaml_bad_anim_attr)
        self.assertNotEqual(res_baa.returncode, 0)
        self.assertIn(f"{path_baa}:4:", res_baa.stderr)

        xaml_unq_ignorable = (
            '<ResourceDictionary Ignorable="d">\n'
            '  <Style TargetType="Button">\n'
            '    <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button"><Grid /></ControlTemplate></Setter.Value></Setter>\n'
            '  </Style>\n'
            '</ResourceDictionary>\n'
        )
        res_ui, path_ui = self._run_fixture(xaml_unq_ignorable)
        self.assertNotEqual(res_ui.returncode, 0)
        self.assertIn(f"{path_ui}:1:", res_ui.stderr)

        xaml_style_cross = (
            '<Style TargetType="Button">\n'
            '  <Setter Property="MaxLength" Value="1" />\n'
            '  <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button"><Grid /></ControlTemplate></Setter.Value></Setter>\n'
            '</Style>\n'
        )
        res_sc, path_sc = self._run_fixture(xaml_style_cross)
        self.assertNotEqual(res_sc.returncode, 0)
        self.assertIn(f"{path_sc}:2:", res_sc.stderr)

        xaml_dotted_brush_ok = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Border Name="B"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <ColorAnimationUsingKeyFrames Storyboard.TargetName="B" Storyboard.TargetProperty="Background.Color" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Border>\n'
            '</ControlTemplate>\n'
        )
        res_dbo, _ = self._run_fixture(xaml_dotted_brush_ok)
        self.assertEqual(res_dbo.returncode, 0, res_dbo.stderr)

        # KeySpline on LinearDoubleKeyFrame must be rejected; Grid.ChildrenTransitions and RepositionThemeAnimation.FromVerticalOffset must be accepted.
        xaml_bad_kf_spline = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimationUsingKeyFrames Storyboard.TargetName="R" Storyboard.TargetProperty="Opacity">\n'
            '      <LinearDoubleKeyFrame KeyTime="0" Value="1" KeySpline="0,0 1,1" />\n'
            '    </DoubleAnimationUsingKeyFrames>\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_bks, path_bks = self._run_fixture(xaml_bad_kf_spline)
        self.assertNotEqual(res_bks.returncode, 0)
        self.assertIn(f"{path_bks}:4:", res_bks.stderr)

        xaml_grid_ct = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.ChildrenTransitions" Value="{x:Null}" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_gct, _ = self._run_fixture(xaml_grid_ct)
        self.assertEqual(res_gct.returncode, 0, res_gct.stderr)

        xaml_reposition_v = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <RepositionThemeAnimation TargetName="R" FromVerticalOffset="4" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_rv, _ = self._run_fixture(xaml_reposition_v)
        self.assertEqual(res_rv.returncode, 0, res_rv.stderr)

        # ListViewItemPresenter derives from ContentPresenter (not Panel): reject ChildrenTransitions, accept CharacterSpacing.
        xaml_lvip_bad = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="ListViewItem">\n'
            '  <ListViewItemPresenter Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.ChildrenTransitions" Value="{x:Null}" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></ListViewItemPresenter>\n'
            '</ControlTemplate>\n'
        )
        res_lvb, path_lvb = self._run_fixture(xaml_lvip_bad)
        self.assertNotEqual(res_lvb.returncode, 0)
        self.assertIn(f"{path_lvb}:3:", res_lvb.stderr)

        xaml_lvip_ok = (
            '<ControlTemplate TargetType="ListViewItem">\n'
            '  <ListViewItemPresenter Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.CharacterSpacing" Value="10" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></ListViewItemPresenter>\n'
            '</ControlTemplate>\n'
        )
        res_lvo, _ = self._run_fixture(xaml_lvip_ok)
        self.assertEqual(res_lvo.returncode, 0, res_lvo.stderr)

        # RepositionThemeAnimation must preserve horizontal and vertical axes in emitted C for both literal and bound offsets, including mixed pairs.
        sys.path.insert(0, str(ROOT / "tools" / "winui"))
        import templates as tpl_mod

        def compile_reposition(attrs):
            c = tpl_mod.Compiler()
            c.compile_control_template(
                tpl_mod.parse_xaml(
                    '<ControlTemplate TargetType="Button"><Grid Name="R"><VisualStateManager.VisualStateGroups>'
                    '<VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>'
                    f'<RepositionThemeAnimation TargetName="R" {attrs} />'
                    '</Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid></ControlTemplate>',
                    "rep.xaml",
                ),
                "rep",
                "Button",
                (0, 0),
                None,
            )
            return c

        c_h = compile_reposition('FromHorizontalOffset="4"')
        c_v = compile_reposition('FromVerticalOffset="4"')
        emitted_h = tpl_mod.emit(c_h)["template_data.c"]
        emitted_v = tpl_mod.emit(c_v)["template_data.c"]
        self.assertIn(
            'true, false, false, {IM_TVAL_FIXED, 262144, 0, 0, 0, NULL, NULL}, {IM_TVAL_NONE, 0, 0, 0, 0, NULL, NULL}',
            emitted_h,
        )
        self.assertIn(
            'false, true, false, {IM_TVAL_NONE, 0, 0, 0, 0, NULL, NULL}, {IM_TVAL_FIXED, 262144, 0, 0, 0, NULL, NULL}',
            emitted_v,
        )

        c_bh = compile_reposition('FromHorizontalOffset="{Binding Offset}"')
        c_bv = compile_reposition('FromVerticalOffset="{Binding Offset}"')
        emitted_bh = tpl_mod.emit(c_bh)["template_data.c"]
        emitted_bv = tpl_mod.emit(c_bv)["template_data.c"]
        self.assertIn(
            'true, false, false, {IM_TVAL_BINDING, IM_BIND_DATA, IM_BIND_ONE_WAY, 0, 0, "Offset", NULL}, {IM_TVAL_NONE, 0, 0, 0, 0, NULL, NULL}',
            emitted_bh,
        )
        self.assertIn(
            'false, true, false, {IM_TVAL_NONE, 0, 0, 0, 0, NULL, NULL}, {IM_TVAL_BINDING, IM_BIND_DATA, IM_BIND_ONE_WAY, 0, 0, "Offset", NULL}',
            emitted_bv,
        )

        c_mix = compile_reposition('FromHorizontalOffset="{Binding Offset}" FromVerticalOffset="4"')
        emitted_mix = tpl_mod.emit(c_mix)["template_data.c"]
        self.assertIn(
            'true, true, false, {IM_TVAL_BINDING, IM_BIND_DATA, IM_BIND_ONE_WAY, 0, 0, "Offset", NULL}, {IM_TVAL_FIXED, 262144, 0, 0, 0, NULL, NULL}',
            emitted_mix,
        )

        # Read-only TextBox.ProofingMenuFlyout must be rejected; inherited (FrameworkElement.Width) animation on Grid must be accepted.
        xaml_ro_prop = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="TextBox">\n'
            '  <Grid><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Property="ProofingMenuFlyout" Value="{x:Null}" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_ro, path_ro = self._run_fixture(xaml_ro_prop)
        self.assertNotEqual(res_ro.returncode, 0)
        self.assertIn(f"{path_ro}:3:", res_ro.stderr)

        xaml_fe_width = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation Storyboard.TargetName="R" Storyboard.TargetProperty="(FrameworkElement.Width)" EnableDependentAnimation="True" To="40" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_fw, _ = self._run_fixture(xaml_fe_width)
        self.assertEqual(res_fw.returncode, 0, res_fw.stderr)

        # (UIElement.Width) must be rejected (Width is declared on FrameworkElement, not UIElement) in both animations and setters, while R.(FrameworkElement.Width) setter must be accepted.
        xaml_uie_width = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation Storyboard.TargetName="R" Storyboard.TargetProperty="(UIElement.Width)" EnableDependentAnimation="True" To="40" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_uw, path_uw = self._run_fixture(xaml_uie_width)
        self.assertNotEqual(res_uw.returncode, 0)
        self.assertIn(f"{path_uw}:3:", res_uw.stderr)

        xaml_uie_width_setter = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(UIElement.Width)" Value="40" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_uws, path_uws = self._run_fixture(xaml_uie_width_setter)
        self.assertNotEqual(res_uws.returncode, 0)
        self.assertIn(f"{path_uws}:3:", res_uws.stderr)

        xaml_fe_width_setter = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(FrameworkElement.Width)" Value="40" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_fws, _ = self._run_fixture(xaml_fe_width_setter)
        self.assertEqual(res_fws.returncode, 0, res_fws.stderr)

        # Panel does not declare Grid-only Padding/BorderBrush/CornerRadius, while Grid does; Geometry declares Transform inherited by RectangleGeometry.
        xaml_panel_pad = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(Panel.Padding)" Value="4" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_pp, path_pp = self._run_fixture(xaml_panel_pad)
        self.assertNotEqual(res_pp.returncode, 0)
        self.assertIn(f"{path_pp}:3:", res_pp.stderr)

        xaml_grid_pad = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(Grid.Padding)" Value="4" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_gp, _ = self._run_fixture(xaml_grid_pad)
        self.assertEqual(res_gp.returncode, 0, res_gp.stderr)

        xaml_geom_tf = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="Button">\n'
            '  <Border><Border.Clip><RectangleGeometry x:Name="ClipGeometry" Rect="0,0,10,10" /></Border.Clip><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="ClipGeometry.(Geometry.Transform)" Value="{x:Null}" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Border>\n'
            '</ControlTemplate>\n'
        )
        res_gt, _ = self._run_fixture(xaml_geom_tf)
        self.assertEqual(res_gt.returncode, 0, res_gt.stderr)

        # Class-level schema invariant: base types and concrete types must exclude non-XAML/descendant-only members.
        self.assertFalse({"Padding", "BorderBrush", "CornerRadius"} & tpl_mod.TYPE_PROPS["Panel"])
        self.assertFalse({"Width", "Height", "Margin"} & tpl_mod.TYPE_PROPS["UIElement"])
        self.assertIn("Transform", tpl_mod.TYPE_PROPS["Geometry"])
        self.assertFalse({"RadiusX", "RadiusY"} & tpl_mod.TYPE_PROPS["RectangleGeometry"])

        # CoreOnly RectangleGeometry.RadiusX must be rejected; namespace-qualified R.(c:Panel.Background) must be accepted for valid WinUI ns and rejected for foreign ns.
        xaml_rg_rx = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="Button">\n'
            '  <Border><Border.Clip><RectangleGeometry x:Name="R" Rect="0,0,10,10" /></Border.Clip><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(RectangleGeometry.RadiusX)" Value="4" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Border>\n'
            '</ControlTemplate>\n'
        )
        res_rgrx, path_rgrx = self._run_fixture(xaml_rg_rx)
        self.assertNotEqual(res_rgrx.returncode, 0)
        self.assertIn(f"{path_rgrx}:3:", res_rgrx.stderr)

        xaml_ns_panel_ok = (
            '<ControlTemplate xmlns:c="using:Microsoft.UI.Xaml.Controls" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(c:Panel.Background)" Value="Red" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_npo, _ = self._run_fixture(xaml_ns_panel_ok)
        self.assertEqual(res_npo.returncode, 0, res_npo.stderr)

        xaml_ns_panel_bad = (
            '<ControlTemplate xmlns:v="urn:vendor" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(v:Panel.Background)" Value="Red" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_npb, path_npb = self._run_fixture(xaml_ns_panel_bad)
        self.assertNotEqual(res_npb.returncode, 0)
        self.assertIn(f"{path_npb}:3:", res_npb.stderr)

        # Full OWNER_NAMESPACE table invariant: changing any owner's WinUI namespace must fail this test.
        expected_owner_ns = {
            "UIElement": "using:Microsoft.UI.Xaml",
            "FrameworkElement": "using:Microsoft.UI.Xaml",
            "BrushTransition": "using:Microsoft.UI.Xaml",
            "Panel": "using:Microsoft.UI.Xaml.Controls",
            "Grid": "using:Microsoft.UI.Xaml.Controls",
            "Canvas": "using:Microsoft.UI.Xaml.Controls",
            "Viewbox": "using:Microsoft.UI.Xaml.Controls",
            "UniformGrid": "using:Microsoft.UI.Xaml.Controls",
            "WrapPanel": "using:Microsoft.UI.Xaml.Controls",
            "RelativePanel": "using:Microsoft.UI.Xaml.Controls",
            "VariableSizedWrapGrid": "using:Microsoft.UI.Xaml.Controls",
            "ItemsWrapGrid": "using:Microsoft.UI.Xaml.Controls",
            "Border": "using:Microsoft.UI.Xaml.Controls",
            "ContentPresenter": "using:Microsoft.UI.Xaml.Controls",
            "TextBlock": "using:Microsoft.UI.Xaml.Controls",
            "Button": "using:Microsoft.UI.Xaml.Controls",
            "ScrollViewer": "using:Microsoft.UI.Xaml.Controls",
            "ToggleSwitch": "using:Microsoft.UI.Xaml.Controls",
            "TextBox": "using:Microsoft.UI.Xaml.Controls",
            "ListView": "using:Microsoft.UI.Xaml.Controls",
            "ListViewItem": "using:Microsoft.UI.Xaml.Controls",
            "FontIcon": "using:Microsoft.UI.Xaml.Controls",
            "IconElement": "using:Microsoft.UI.Xaml.Controls",
            "ItemsStackPanel": "using:Microsoft.UI.Xaml.Controls",
            "ItemsPresenter": "using:Microsoft.UI.Xaml.Controls",
            "RowDefinition": "using:Microsoft.UI.Xaml.Controls",
            "ColumnDefinition": "using:Microsoft.UI.Xaml.Controls",
            "Control": "using:Microsoft.UI.Xaml.Controls",
            "ContentControl": "using:Microsoft.UI.Xaml.Controls",
            "ItemsControl": "using:Microsoft.UI.Xaml.Controls",
            "ListViewBase": "using:Microsoft.UI.Xaml.Controls",
            "Canvas": "using:Microsoft.UI.Xaml.Controls",
            "AnimatedIcon": "using:Microsoft.UI.Xaml.Controls",
            "ButtonBase": "using:Microsoft.UI.Xaml.Controls.Primitives",
            "Selector": "using:Microsoft.UI.Xaml.Controls.Primitives",
            "SelectorItem": "using:Microsoft.UI.Xaml.Controls.Primitives",
            "Thumb": "using:Microsoft.UI.Xaml.Controls.Primitives",
            "ListViewItemPresenter": "using:Microsoft.UI.Xaml.Controls.Primitives",
            "Shape": "using:Microsoft.UI.Xaml.Shapes",
            "Rectangle": "using:Microsoft.UI.Xaml.Shapes",
            "Path": "using:Microsoft.UI.Xaml.Shapes",
            "Geometry": "using:Microsoft.UI.Xaml.Media",
            "RectangleGeometry": "using:Microsoft.UI.Xaml.Media",
            "Transform": "using:Microsoft.UI.Xaml.Media",
            "TranslateTransform": "using:Microsoft.UI.Xaml.Media",
            "ScaleTransform": "using:Microsoft.UI.Xaml.Media",
            "CompositeTransform": "using:Microsoft.UI.Xaml.Media",
            "SolidColorBrush": "using:Microsoft.UI.Xaml.Media",
            "Transition": "using:Microsoft.UI.Xaml.Media.Animation",
            "AddDeleteThemeTransition": "using:Microsoft.UI.Xaml.Media.Animation",
            "ContentThemeTransition": "using:Microsoft.UI.Xaml.Media.Animation",
            "ReorderThemeTransition": "using:Microsoft.UI.Xaml.Media.Animation",
            "EntranceThemeTransition": "using:Microsoft.UI.Xaml.Media.Animation",
            "PopupThemeTransition": "using:Microsoft.UI.Xaml.Media.Animation",
            "RepositionThemeTransition": "using:Microsoft.UI.Xaml.Media.Animation",
            "NavigationThemeTransition": "using:Microsoft.UI.Xaml.Media.Animation",
            "NavigationTransitionInfo": "using:Microsoft.UI.Xaml.Media.Animation",
            "DrillInNavigationTransitionInfo": "using:Microsoft.UI.Xaml.Media.Animation",
            "SlideNavigationTransitionInfo": "using:Microsoft.UI.Xaml.Media.Animation",
            "SuppressNavigationTransitionInfo": "using:Microsoft.UI.Xaml.Media.Animation",
            "AutomationProperties": "using:Microsoft.UI.Xaml.Automation",
        }
        self.assertEqual(tpl_mod.OWNER_NAMESPACE, expected_owner_ns)
        self.assertTrue(tpl_mod.ALL_OWNER_TYPES <= set(tpl_mod.OWNER_NAMESPACE))

        # Double-dotted R.(c:Grid.Grid.Row) must be rejected; R.(c:TextBlock.TextTrimming) must be accepted.
        xaml_double_dot = (
            '<ControlTemplate xmlns:c="using:Microsoft.UI.Xaml.Controls" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(c:Grid.Grid.Row)" Value="1" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_dd, path_dd = self._run_fixture(xaml_double_dot)
        self.assertNotEqual(res_dd.returncode, 0)
        self.assertIn(f"{path_dd}:3:", res_dd.stderr)

        xaml_tb_trim = (
            '<ControlTemplate xmlns:c="using:Microsoft.UI.Xaml.Controls" TargetType="Button">\n'
            '  <TextBlock Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(c:TextBlock.TextTrimming)" Value="CharacterEllipsis" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></TextBlock>\n'
            '</ControlTemplate>\n'
        )
        res_tbt, _ = self._run_fixture(xaml_tb_trim)
        self.assertEqual(res_tbt.returncode, 0, res_tbt.stderr)

        xaml_sv_attached = (
            '<ControlTemplate xmlns:c="using:Microsoft.UI.Xaml.Controls" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(c:ScrollViewer.IsZoomChainingEnabled)" Value="False" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_sva, _ = self._run_fixture(xaml_sv_attached)
        self.assertEqual(res_sva.returncode, 0, res_sva.stderr)

        xaml_ap_id = (
            '<ControlTemplate xmlns:c="using:Microsoft.UI.Xaml.Automation" TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(c:AutomationProperties.AutomationId)" Value="SubmitButton" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_api, _ = self._run_fixture(xaml_ap_id)
        self.assertEqual(res_api.returncode, 0, res_api.stderr)
        xaml_bt_ok = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" xmlns:c="using:Microsoft.UI.Xaml" TargetType="Button">\n'
            '  <ContentPresenter><ContentPresenter.BackgroundTransition><BrushTransition x:Name="R" /></ContentPresenter.BackgroundTransition><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(c:BrushTransition.Duration)" Value="0:0:0.1" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></ContentPresenter>\n'
            '</ControlTemplate>\n'
        )
        res_bto, _ = self._run_fixture(xaml_bt_ok)
        self.assertEqual(res_bto.returncode, 0, res_bto.stderr)

        xaml_bt_bad = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" xmlns:c="using:Microsoft.UI.Xaml.Media" TargetType="Button">\n'
            '  <ContentPresenter><ContentPresenter.BackgroundTransition><BrushTransition x:Name="R" /></ContentPresenter.BackgroundTransition><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.(c:BrushTransition.Duration)" Value="0:0:0.1" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></ContentPresenter>\n'
            '</ControlTemplate>\n'
        )
        res_btb, path_btb = self._run_fixture(xaml_bt_bad)
        self.assertNotEqual(res_btb.returncode, 0)
        self.assertIn(f"{path_btb}:3:", res_btb.stderr)

        # Unqualified TargetName on DoubleAnimation must be rejected; UIElement.AccessKeyScopeOwner on ListViewItemPresenter must be accepted.
        xaml_unq_tn = (
            '<ControlTemplate TargetType="Button">\n'
            '  <Grid Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><Storyboard>\n'
            '    <DoubleAnimation TargetName="R" Storyboard.TargetProperty="Opacity" To="0" />\n'
            '  </Storyboard></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></Grid>\n'
            '</ControlTemplate>\n'
        )
        res_utn, path_utn = self._run_fixture(xaml_unq_tn)
        self.assertNotEqual(res_utn.returncode, 0)
        self.assertIn(f"{path_utn}:3:", res_utn.stderr)

        xaml_akso = (
            '<ControlTemplate xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml" TargetType="ListViewItem">\n'
            '  <ListViewItemPresenter Name="R"><VisualStateManager.VisualStateGroups><VisualStateGroup Name="G"><VisualState Name="S"><VisualState.Setters>\n'
            '    <Setter Target="R.AccessKeyScopeOwner" Value="{x:Null}" />\n'
            '  </VisualState.Setters></VisualState></VisualStateGroup></VisualStateManager.VisualStateGroups></ListViewItemPresenter>\n'
            '</ControlTemplate>\n'
        )
        res_akso, _ = self._run_fixture(xaml_akso)
        self.assertEqual(res_akso.returncode, 0, res_akso.stderr)


EDGE_LIMIT = 1
STANDARD_DARK_CORNER_LIMIT = 3
STANDARD_LIGHT_CORNER_LIMIT = 6
ACCENT_CORNER_LIMIT = 14
PROBE_LIMIT = 40

ACCENT_KEYS = (
    "Accent", "AccentLight1", "AccentLight2", "AccentLight3",
    "AccentDark1", "AccentDark2", "AccentDark3",
)

EXPECTED_CASES = [
    *[
        ("button_case", control, state, theme, 1.0, 160, 64, None, f"{control}-{state}-{theme}.bgra")
        for theme in ("Dark", "Light")
        for control in ("button", "accent")
        for state in ("Normal", "PointerOver", "Pressed", "Disabled")
    ],
    ("probe", "probe-r4-s1", None, None, 1.0, 64, 64, [4, 4, 4, 4], "probe-r4-s1.bgra"),
    ("probe", "probe-r4-s15", None, None, 1.5, 64, 64, [4, 4, 4, 4], "probe-r4-s15.bgra"),
    ("probe", "probe-r4-s2", None, None, 2.0, 64, 64, [4, 4, 4, 4], "probe-r4-s2.bgra"),
    ("probe", "probe-r8-s1", None, None, 1.0, 64, 64, [8, 8, 8, 8], "probe-r8-s1.bgra"),
    ("probe", "probe-r8-s15", None, None, 1.5, 64, 64, [8, 8, 8, 8], "probe-r8-s15.bgra"),
    ("probe", "probe-r8-s2", None, None, 2.0, 64, 64, [8, 8, 8, 8], "probe-r8-s2.bgra"),
    ("probe", "probe-r16-s1", None, None, 1.0, 64, 64, [16, 16, 16, 16], "probe-r16-s1.bgra"),
    ("probe", "probe-r16-s15", None, None, 1.5, 64, 64, [16, 16, 16, 16], "probe-r16-s15.bgra"),
    ("probe", "probe-r16-s2", None, None, 2.0, 64, 64, [16, 16, 16, 16], "probe-r16-s2.bgra"),
    ("probe", "probe-asym-s1", None, None, 1.0, 64, 64, [16, 0, 0, 0], "probe-asym-s1.bgra"),
]


LEGACY_CASE_IDS = [
    *[
        f"{control}-{state}-{theme}"
        for theme in ("Dark", "Light")
        for control in ("button", "accent")
        for state in ("Normal", "PointerOver", "Pressed", "Disabled")
    ],
    "probe-r4-s1", "probe-r4-s15", "probe-r4-s2",
    "probe-r8-s1", "probe-r8-s15", "probe-r8-s2",
    "probe-r16-s1", "probe-r16-s15", "probe-r16-s2",
    "probe-asym-s1",
]


def select_legacy_cases(manifest):
    """Select the 26 legacy button + probe cases in control-shots.exe emission order by stable ID."""
    by_id = {}
    for c in manifest.get("cases", []):
        cid = c.get("id") or (c.get("name") if c.get("control") == "probe" else f"{c.get('control')}-{c.get('state')}-{c.get('theme')}")
        if cid in by_id:
            raise ValueError(f"duplicate case id in manifest: {cid!r}")
        by_id[cid] = c
    missing = [cid for cid in LEGACY_CASE_IDS if cid not in by_id]
    if missing:
        raise ValueError(f"manifest missing required legacy cases: {missing}")
    return [by_id[cid] for cid in LEGACY_CASE_IDS]


def validate_manifest(manifest):
    """Verify the reference manifest independently of its own count and ordering."""
    accents = manifest.get("accents", {})
    accent_args = []
    for key in ACCENT_KEYS:
        val = accents.get(key)
        if not isinstance(val, str) or len(val) != 8 or any(ch not in "0123456789abcdefABCDEF" for ch in val):
            raise ValueError(f"missing or malformed accent shade {key}: {val!r}")
        accent_args.append(val)
    cases = manifest.get("cases", [])
    files = []
    ids = []
    for case in cases:
        if case.get("basis") == "compiled-template":
            cid = case.get("id")
            if not cid or not case.get("template") or "verified_elements" not in case or "verified_states" not in case:
                raise ValueError(f"compiled-template case missing required fields: {case}")
            ids.append(cid)
            continue
        scale = case.get("scale")
        lw, lh = case.get("logical_width"), case.get("logical_height")
        w, h = case.get("width"), case.get("height")
        fn = case.get("file")
        if scale is None or lw is None or lh is None or w is None or h is None or not fn:
            raise ValueError(f"case missing scale, file or dimensions: {case}")
        if w != round(lw * scale) or h != round(lh * scale):
            raise ValueError(
                f"dimension/scale mismatch for {fn}: "
                f"{w}x{h} != round({lw}x{lh} * {scale})"
            )
        cid = case.get("id") or (case.get("name") if case.get("control") == "probe" else f"{case.get('control')}-{case.get('state')}-{case.get('theme')}")
        ids.append(cid)
        files.append(fn)
    if len(files) != len(set(files)):
        raise ValueError("duplicate reference filename in manifest")
    if len(ids) != len(set(ids)):
        raise ValueError("duplicate case identity in manifest")
    legacy = select_legacy_cases(manifest)
    legacy_idents = []
    for case in legacy:
        scale, lw, lh, fn = case["scale"], case["logical_width"], case["logical_height"], case["file"]
        if case.get("control") == "probe":
            legacy_idents.append(("probe", case.get("name"), None, None, float(scale), lw, lh, case.get("radii"), fn))
        else:
            legacy_idents.append(("button_case", case.get("control"), case.get("state"), case.get("theme"), float(scale), lw, lh, None, fn))
    if legacy_idents != EXPECTED_CASES:
        raise ValueError("legacy 26 cases differ from expected identities")
    return accent_args


def nearest_upscale(raw, sw, sh, dw, dh):
    """Nearest-neighbour upscale a BGRA buffer from sw x sh to dw x dh."""
    out = bytearray(dw * dh * 4)
    for dy in range(dh):
        sy = min(sh - 1, int(dy * sh / dh))
        for dx in range(dw):
            sx = min(sw - 1, int(dx * sw / dw))
            dst = (dy * dw + dx) * 4
            src = (sy * sw + sx) * 4
            out[dst:dst + 4] = raw[src:src + 4]
    return bytes(out)


def check_scaled_control_capture(case, raw):
    """Verify a scaled button capture was vector-rasterized rather than bilinearly or nearest-neighbour enlarged."""
    w, h = case["width"], case["height"]
    scale = float(case["scale"])
    if scale <= 1.0:
        return
    # 1. Straight vertical edge at x = round(20 * scale), y = h // 2 must jump cleanly from background
    #    (Dark: 32 -> >= 46; Light: 243 -> <= 235) with zero bilinear pre-edge blur at x - 1.
    y_mid = h // 2
    x_edge = round(20 * scale)
    bg_before = raw[(y_mid * w + (x_edge - 1)) * 4]
    edge_px = raw[(y_mid * w + x_edge) * 4]
    is_light = case.get("theme") == "Light"
    if is_light:
        if bg_before != 243 or edge_px > 235:
            raise ValueError(f"{case['id']}: blurry edge at ({x_edge},{y_mid}): before={bg_before}, edge={edge_px}")
    else:
        if bg_before != 32 or edge_px < 46:
            raise ValueError(f"{case['id']}: blurry edge at ({x_edge},{y_mid}): before={bg_before}, edge={edge_px}")

    # 2. Catch nearest-neighbour block enlargement:
    #    - At 1.5x, a 1px logical border has fractional 1.5px coverage at x_edge+1 (between 45 and 48, not solid 48).
    #    - At integer scales k >= 2, the top-left rounded corner (x in [x_edge, x_edge+4*k), y in [y_top, y_top+4*k))
    #      must NOT consist solely of uniform k x k duplicated blocks.
    if abs(scale - 1.5) < 1e-6:
        next_px = raw[(y_mid * w + (x_edge + 1)) * 4]
        if next_px == edge_px:
            raise ValueError(f"{case['id']}: 1.5x border shows nearest-neighbour duplication ({edge_px}, {next_px})")
    elif abs(scale - round(scale)) < 1e-6 and round(scale) >= 2:
        k = int(round(scale))
        y_top = round(16 * scale)
        non_block = 0
        for by in range(4):
            for bx in range(4):
                x0, y0 = x_edge + bx * k, y_top + by * k
                vals = {raw[((y0 + dy) * w + (x0 + dx)) * 4] for dy in range(k) for dx in range(k)}
                if len(vals) > 1:
                    non_block += 1
        if non_block == 0:
            raise ValueError(f"{case['id']}: {k}x corner consists purely of uniform {k}x{k} nearest-neighbour blocks")


def check_probe_crispness(case, raw):
    """Catch bilinearly upscaled captures by requiring crisp 0->255 transitions on straight edges.

    Nearest-neighbour enlargement is caught separately by the full-frame pixel comparison against the SDK.
    """
    w, h = case["width"], case["height"]
    scale = case["scale"]
    bw = round(case["box_width"] * scale)
    bh = round(case["box_height"] * scale)
    bx0 = (w - bw) // 2
    by0 = (h - bh) // 2
    bx1 = bx0 + bw
    by1 = by0 + bh
    mid_x = w // 2
    mid_y = h // 2
    # Top and bottom midpoints must transition cleanly 0 -> 255 without bilinear blur.
    checks = [
        ("top-out", mid_x, by0 - 1, 0),
        ("top-in", mid_x, by0, 255),
        ("bot-in", mid_x, by1 - 1, 255),
        ("bot-out", mid_x, by1, 0),
        ("right-in", bx1 - 1, mid_y, 255),
        ("right-out", bx1, mid_y, 0),
    ]
    if case["radii"][0] == case["radii"][3]:
        checks.extend([("left-out", bx0 - 1, mid_y, 0), ("left-in", bx0, mid_y, 255)])
    for label, x, y, expected in checks:
        got = raw[(y * w + x) * 4]
        if got != expected:
            raise ValueError(f"{case['name']} {label} at ({x},{y}): expected {expected}, got {got}")


def bilinear_upscale(raw, sw, sh, dw, dh):
    """Bilinearly upscale a BGRA buffer from sw x sh to dw x dh (simulating the cheaper substitute)."""
    out = bytearray(dw * dh * 4)
    for dy in range(dh):
        sy = (dy + 0.5) * sh / dh - 0.5
        y0 = max(0, min(sh - 1, int(sy)))
        y1 = min(sh - 1, y0 + 1)
        fy = max(0.0, min(1.0, sy - y0))
        for dx in range(dw):
            sx = (dx + 0.5) * sw / dw - 0.5
            x0 = max(0, min(sw - 1, int(sx)))
            x1 = min(sw - 1, x0 + 1)
            fx = max(0.0, min(1.0, sx - x0))
            dst = (dy * dw + dx) * 4
            for k in range(4):
                v00 = raw[(y0 * sw + x0) * 4 + k]
                v10 = raw[(y0 * sw + x1) * 4 + k]
                v01 = raw[(y1 * sw + x0) * 4 + k]
                v11 = raw[(y1 * sw + x1) * 4 + k]
                top = v00 * (1.0 - fx) + v10 * fx
                bot = v01 * (1.0 - fx) + v11 * fx
                out[dst + k] = round(top * (1.0 - fy) + bot * fy)
    return bytes(out)


class GuideDocs(unittest.TestCase):
    def test_guide_documents_verified_limits(self):
        guide = (ROOT / "docs/guide/button.md").read_text(encoding="utf-8")
        self.assertIn(f"{EDGE_LIMIT} of 255", guide)
        self.assertIn(f"{STANDARD_DARK_CORNER_LIMIT} of 255", guide)
        self.assertIn(f"{STANDARD_LIGHT_CORNER_LIMIT} of 255", guide)
        self.assertIn(f"{ACCENT_CORNER_LIMIT} of 255", guide)
        self.assertIn(f"{PROBE_LIMIT} of 255", guide)

        # Wang chord sentence must state exact N = 256 for signed 16.16 radii under 32,768 px and smoothing section must not carry 1024 or 1,024.
        smoothing = guide.split("## How are corners smoothed?", 1)[1].split("\n## ", 1)[0]
        sentences = [s.strip() for s in re.split(r"(?<=\.)\s+", smoothing) if s.strip()]
        wang_sentences = [s for s in sentences if "Wang's formula" in s]
        self.assertEqual(len(wang_sentences), 1)
        self.assertIsNotNone(re.search(r"\bN\s*=\s*256\b", wang_sentences[0]))
        self.assertIsNotNone(re.search(r"\bsigned 16\.16 radii under 32,768 px\b", wang_sentences[0]))
        self.assertIsNone(re.search(r"1,?024", smoothing))

        # Accent-button explanation sentence must preserve both the measured qualification and horizontal/vertical (not diagonal) symmetry basis.
        accent_sentences = [s for s in sentences if "accent button" in s.lower() and f"{ACCENT_CORNER_LIMIT} of 255" in s]
        self.assertEqual(len(accent_sentences), 1)
        self.assertIn(
            f"measured corner limit of {ACCENT_CORNER_LIMIT} of 255 stands on horizontal and vertical reflection symmetry (not diagonal symmetry)",
            accent_sentences[0],
        )

        # The §1 correction paragraph in TODO-01-first-controls.md must stay aligned with docs/guide/button.md.
        todo_rel = "todo/01-interface/TODO-01-first-controls.md"
        todo_text = (ROOT / todo_rel).read_text(encoding="utf-8")
        s1_body = todo_text.split("## 1. Exact corner smoothing", 1)[1].split("\n## 2. ", 1)[0]
        self.assertIsNotNone(re.search(r"\bN\s*=\s*256\b", s1_body), f"{todo_rel}: missing N=256 in §1")
        self.assertIsNotNone(re.search(r"\bsigned 16\.16 radii `< 32,768` px\b", s1_body), f"{todo_rel}: missing signed 16.16 radius range in §1")
        self.assertIsNone(re.search(r"1,?024", s1_body), f"{todo_rel}: stale 1024/1,024 cap in §1")
        self.assertIn(
            f"measured corner error under horizontal and vertical reflection symmetry is {ACCENT_CORNER_LIMIT} of 255",
            s1_body,
            f"{todo_rel}: missing measured 4-way reflection accent error in §1",
        )
        self.assertIsNone(re.search(r"6-unit|six-unit|<=\s*4 on accent", s1_body), f"{todo_rel}: superseded accent floor claim in §1")


class ReferenceHarness(unittest.TestCase):
    """Store, package, dump, masking, and script-log checks that run on any host without a display session."""

    def test_native_access_key_has_no_second_binding(self):
        source = (ROOT / "reference/Menu.cs").read_text(encoding="utf-8")
        self.assertNotIn("KeyboardAccelerators.Add", source)
        self.assertIn("AccessKeyInvoked +=", source)
        self.assertIn('anchor.AccessKey = "M"', source)
        script = (ROOT / "reference/Script.cs").read_text(encoding="utf-8")
        self.assertIn("item.AccessKeyDisplayRequested +=", script)

    def _ref_modules(self):
        sys.path.insert(0, str(ROOT / "reference"))
        sys.path.insert(0, str(ROOT / "tools/winui"))
        import run as ref_run
        import check_package
        return ref_run, check_package

    def test_store_integrity_and_negative_faults(self):
        ref_run, _ = self._ref_modules()
        specs = ref_run.load_case_specs(ROOT / "reference/cases", include_pending=False)
        manifest = ref_run.validate_store_dir(ROOT / "tests/reference", specs)
        self.assertEqual(len(manifest["cases"]), len(specs))

        # Reordered index + extra 100% LTR button still selects the exact 26 legacy cases in emission order.
        reordered = {**manifest, "cases": list(reversed(manifest["cases"])) + [{
            "id": "button-Extra-Dark",
            "control": "button",
            "state": "Normal",
            "theme": "Dark",
            "scale": 1.0,
            "flow_direction": "LeftToRight",
            "logical_width": 160,
            "logical_height": 64,
            "file": "button-Extra-Dark.bgra",
            "width": 160,
            "height": 64,
        }]}
        validate_manifest(reordered)
        self.assertEqual(len(select_legacy_cases(reordered)), 26)

        with tempfile.TemporaryDirectory() as tmp:
            tstore = Path(tmp) / "ref"
            shutil.copytree(ROOT / "tests/reference", tstore)

            # 1. Missing compressed frame fails.
            dropped = tstore / "button-Normal-Dark.bgra.z"
            saved = dropped.read_bytes()
            dropped.unlink()
            with self.assertRaises(ValueError):
                ref_run.validate_store_dir(tstore, specs)
            dropped.write_bytes(saved)

            # 2. Extra unindexed file fails.
            extra = tstore / "stray.bgra.z"
            extra.write_bytes(b"stray")
            with self.assertRaises(ValueError):
                ref_run.validate_store_dir(tstore, specs)
            extra.unlink()

            # 3. Stale/corrupted frame fails digest check.
            dropped.write_bytes(zlib.compress(b"\x00" * (160 * 64 * 4), 9))
            with self.assertRaises(ValueError):
                ref_run.validate_store_dir(tstore, specs)
            dropped.write_bytes(saved)

            # 4. Case-only edit without refreshing the store fails case_sha256 check.
            mut_specs = {k: dict(v) for k, v in specs.items()}
            mut_specs["button-Normal-Dark"] = {**mut_specs["button-Normal-Dark"], "theme": "Light"}
            with self.assertRaises(ValueError):
                ref_run.validate_store_dir(tstore, mut_specs)

            # 5. Failed publish_store leaves previous store index and every frame intact.
            bad_fresh = Path(tmp) / "bad_fresh"
            bad_fresh.mkdir()
            (bad_fresh / "cases.json").write_text(json.dumps({"accents": manifest["accents"], "cases": [manifest["cases"][0]]}), encoding="utf-8")
            with self.assertRaises(Exception):
                ref_run.publish_store(bad_fresh, tstore, specs)
            ref_run.validate_store_dir(tstore, specs)

        # 6. --cases combined with --update-store is refused without touching the store.
        res = subprocess.run(
            [sys.executable, str(ROOT / "reference/run.py"), "--cases", str(ROOT / "reference/cases/button.json"), "--update-store"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(res.returncode, 2)
        self.assertIn("refuses --cases", res.stderr)

        # 7. Prohibited Microsoft font, FontIcon, ListView items, reflected displayable props (OnContent string or numeric),
        #    or case-colliding keys fail; non-text numeric/layout properties (Opacity: 0.5, RowSpacing: 4, SelectedIndex: 1) pass.
        ref_run.check_no_prohibited_assets({"id": "num-prop", "control": "Button", "properties": {"Opacity": 0.5}})
        ref_run.check_no_prohibited_assets({"id": "grid-row-spacing", "control": "Grid", "properties": {"RowSpacing": 4}})
        ref_run.check_no_prohibited_assets({"id": "cap-prop", "control": "ComboBox", "Properties": {"SelectedIndex": 1}})
        with self.assertRaises(ValueError):
            ref_run.check_no_prohibited_assets({"id": "bad-text", "control": "Button", "properties": {"Content": "Hi"}})
        with self.assertRaises(ValueError):
            ref_run.check_no_prohibited_assets({"id": "bad-icon", "control": "FontIcon"})
        with self.assertRaises(ValueError):
            ref_run.check_no_prohibited_assets({"id": "bad-list", "control": "ListView", "items": ["Alpha"]})
        with self.assertRaises(ValueError):
            ref_run.check_no_prohibited_assets({"id": "bad-reflected", "control": "ToggleSwitch", "properties": {"OnContent": "Enabled"}})
        with self.assertRaises(ValueError):
            ref_run.check_no_prohibited_assets({"id": "bad-reflected-num", "control": "ToggleSwitch", "properties": {"IsOn": True, "OnContent": 123}})
        with self.assertRaises(ValueError):
            ref_run.check_no_prohibited_assets({"id": "label", "Control": "TextBlock", "Properties": {"Text": "Sample"}})
        with self.assertRaises(ValueError):
            ref_run.check_no_prohibited_assets({"id": "label", "Control": "Border", "control": "TextBlock"})

        # 7b. load_case_specs accepts unambiguous uppercase top-level/case keys ("Cases", "Id") and rejects identical/case-folded duplicates.
        with tempfile.TemporaryDirectory() as tmp:
            cap_file = Path(tmp) / "caps.json"
            cap_file.write_text(
                json.dumps({"Cases": [{"Id": "cap-case", "Control": "ComboBox", "Properties": {"SelectedIndex": 1}}]}),
                encoding="utf-8",
            )
            loaded = ref_run.load_case_specs(cap_file)
            self.assertIn("cap-case", loaded)
            self.assertEqual(loaded["cap-case"]["control"], "ComboBox")
            self.assertEqual(loaded["cap-case"]["properties"], {"SelectedIndex": 1})

            bad_top = Path(tmp) / "bad_top.json"
            bad_top.write_text(json.dumps({"Cases": [], "cases": []}), encoding="utf-8")
            with self.assertRaises(ValueError):
                ref_run.load_case_specs(bad_top)

            dup_exact = Path(tmp) / "dup_exact.json"
            dup_exact.write_text(
                '{"cases": [{"id": "first", "control": "Button"}], "cases": [{"id": "second", "control": "Button"}]}',
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                ref_run.load_case_specs(dup_exact)

        # 8. --out refuses unrelated files, foreign capture-like dirs, unrelated .<name>.backup siblings, and handles empty --out cleanly.
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "out"
            out_dir.mkdir()
            sentinel = out_dir / "keep-me.txt"
            sentinel.write_text("important", encoding="utf-8")
            with self.assertRaises(ValueError):
                ref_run._ensure_safe_capture_dir(out_dir)
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "important")

            foreign = Path(tmp) / "foreign_out"
            foreign.mkdir()
            (foreign / "cases.json").write_text("{}", encoding="utf-8")
            with self.assertRaises(ValueError):
                ref_run._ensure_safe_capture_dir(foreign)

            sibling = Path(tmp) / ".fresh.backup"
            sibling.mkdir()
            sib_sentinel = sibling / "precious.txt"
            sib_sentinel.write_text("do not delete", encoding="utf-8")
            with self.assertRaises(ValueError):
                ref_run._ensure_safe_capture_dir(Path(tmp) / "fresh")
            self.assertEqual(sib_sentinel.read_text(encoding="utf-8"), "do not delete")

            # Empty --out publishes cleanly without creating an unmarked backup.
            empty_out = Path(tmp) / "empty_out"
            empty_out.mkdir()
            src_cap = Path(tmp) / "src_cap"
            src_cap.mkdir()
            (src_cap / "cases.json").write_text("{}", encoding="utf-8")
            ref_run._publish_capture_output(src_cap, empty_out)
            self.assertTrue((empty_out / ref_run.OUT_MARKER).is_file())
            self.assertFalse((Path(tmp) / ".empty_out.backup").exists())

            # Unrelated raw capture inside .reference.backup (without STORE_MARKER) must be refused, never deleted or restored.
            fake_raw_bak = Path(tmp) / ".mystore.backup"
            fake_raw_bak.mkdir()
            (fake_raw_bak / "cases.json").write_text(json.dumps({"accents": {}, "cases": []}), encoding="utf-8")
            (fake_raw_bak / "extra.txt").write_text("user notes", encoding="utf-8")
            with self.assertRaises(ValueError):
                ref_run.read_reference_snapshot(Path(tmp) / "mystore")
            self.assertEqual((fake_raw_bak / "extra.txt").read_text(encoding="utf-8"), "user notes")

            # Refreshing a store containing an unrelated file (diagnostic.txt or unindexed trial.bgra.z) must be refused without deleting it.
            mixed_store = Path(tmp) / "mixed_store"
            shutil.copytree(ROOT / "tests/reference", mixed_store)
            (mixed_store / "diagnostic.txt").write_text("keep me", encoding="utf-8")
            prev_cases = (mixed_store / "cases.json").read_text(encoding="utf-8")
            fake_fresh = Path(tmp) / "fake_fresh"
            fake_fresh.mkdir()
            bm, bf = ref_run.read_reference_snapshot(ROOT / "tests/reference")
            (fake_fresh / "cases.json").write_text(json.dumps(bm), encoding="utf-8")
            for fn, raw in bf.items():
                (fake_fresh / fn).write_bytes(raw)
            with self.assertRaises(ValueError):
                ref_run.publish_store(fake_fresh, mixed_store, specs)
            self.assertEqual((mixed_store / "diagnostic.txt").read_text(encoding="utf-8"), "keep me")
            self.assertEqual((mixed_store / "cases.json").read_text(encoding="utf-8"), prev_cases)
            (mixed_store / "diagnostic.txt").unlink()
            (mixed_store / "trial.bgra.z").write_bytes(b"unindexed-diagnostic-frame")
            with self.assertRaises(ValueError):
                ref_run.publish_store(fake_fresh, mixed_store, specs)
            self.assertEqual((mixed_store / "trial.bgra.z").read_bytes(), b"unindexed-diagnostic-frame")

            # Baseline 26-frame comparison passes on matching frames and names the exact frame when 1 pixel byte changes.
            self.assertEqual(ref_run.compare_baseline_frames(fake_fresh, ROOT / "tests/reference"), 26)
            tampered = bytearray((fake_fresh / "button-Normal-Dark.bgra").read_bytes())
            tampered[0] ^= 1
            (fake_fresh / "button-Normal-Dark.bgra").write_bytes(bytes(tampered))
            with self.assertRaises(ValueError) as cm_base:
                ref_run.compare_baseline_frames(fake_fresh, ROOT / "tests/reference")
            self.assertIn("button-Normal-Dark", str(cm_base.exception))

            # Package provenance binding: validate_store_dir accepts matching provenance and rejects drift.
            prov = ref_run.compute_package_fingerprint()
            ref_run.validate_store_dir(ROOT / "tests/reference", expected_specs=specs, expected_provenance=prov)
            drifted_prov = {**prov, "winui_component": "0.0.0.0"}
            with self.assertRaises(ValueError):
                ref_run.validate_store_dir(ROOT / "tests/reference", expected_specs=specs, expected_provenance=drifted_prov)

        # 9. Interrupted swap (store missing, owned .<name>.backup present) is recovered atomically across all
        #    dead lock formats: current tok-*, legacy tokenless owner.json, legacy tokenized owner.json,
        #    legacy two-file (owner.json + plain tok-*), legacy b78e066 hyphenated .lockv2, empty .lockv2,
        #    and .tok-*.tmp residue in .lockv2.
        for mode in (
            "current",
            "legacy-tokenless",
            "legacy-tokenized",
            "legacy-two-file",
            "legacy-v2",
            "legacy-v2-empty",
            "legacy-v2-tmp-residue",
        ):
            with tempfile.TemporaryDirectory() as tmp:
                tstore = Path(tmp) / "reference"
                tbackup = Path(tmp) / ".reference.backup"
                shutil.copytree(ROOT / "tests/reference", tbackup)
                key = hashlib.sha256(str(tstore.resolve()).encode("utf-8")).hexdigest()[:16]
                suffix = ".lockv2" if mode in ("legacy-v2", "legacy-v2-empty", "legacy-v2-tmp-residue") else ".lockdir"
                stale_lock = Path(tempfile.gettempdir()) / f"impossible-sdk-ref-{key}{suffix}"
                stale_lock.mkdir(exist_ok=True)
                host = "nt" if os.name == "nt" else "posix"
                distro = os.environ.get("WSL_DISTRO_NAME", "") if host == "posix" else ""
                if mode == "current":
                    dead_tok = f"{host}.99999999.{ref_run._encode_distro(distro)}.0"
                    (stale_lock / f"tok-{dead_tok}").write_text(json.dumps({
                        "pid": 99999999, "host": host, "distro": distro, "token": dead_tok, "created": 0,
                    }), encoding="utf-8")
                elif mode == "legacy-v2":
                    # Actual b78e066 hyphenated token format with matching JSON owner record.
                    dtag = (distro or "none").replace("-", "_") if host == "posix" else "win"
                    dead_tok = f"{host}-99999999-{dtag}-0"
                    (stale_lock / f"tok-{dead_tok}").write_text(json.dumps({
                        "pid": 99999999, "host": host, "distro": distro, "token": dead_tok, "created": 0,
                    }), encoding="utf-8")
                elif mode == "legacy-v2-tmp-residue":
                    (stale_lock / ".tok-posix-99999999-none-1.tmp").write_text("{", encoding="utf-8")
                elif mode == "legacy-tokenless":
                    (stale_lock / "owner.json").write_text(json.dumps({
                        "pid": 99999999, "host": host, "distro": distro, "created": 0,
                    }), encoding="utf-8")
                elif mode == "legacy-tokenized":
                    (stale_lock / "owner.json").write_text(json.dumps({
                        "pid": 99999999, "host": host, "distro": distro, "token": "legacy-tok-999", "created": 0,
                    }), encoding="utf-8")
                elif mode == "legacy-two-file":
                    (stale_lock / "owner.json").write_text(json.dumps({
                        "pid": 99999999, "host": host, "distro": distro, "token": "99999999-0", "created": 0,
                    }), encoding="utf-8")
                    (stale_lock / "tok-99999999-0").write_text("99999999-0", encoding="utf-8")
                self.assertFalse(tstore.exists())
                recovered, rframes = ref_run.read_reference_snapshot(tstore, filenames=["button-Normal-Dark.bgra"])
                self.assertTrue(tstore.is_dir())
                self.assertFalse(stale_lock.exists())
                self.assertEqual(len(recovered["cases"]), len(specs))
                self.assertEqual(len(rframes["button-Normal-Dark.bgra"]), 160 * 64 * 4)

        # 9b. Fault-injection tests: empty legacy .lockdir blocks entry (never overwritten by rename), ambiguous
        #     mid-takeover hyphenated token is conservatively preserved, claim rollback + release-error preservation work,
        #     and live .lockv2 blocks entry.
        from unittest import mock
        with tempfile.TemporaryDirectory() as tmp:
            tstore = Path(tmp) / "lock_fault_store"
            tstore.mkdir()
            key = hashlib.sha256(str(tstore.resolve()).encode("utf-8")).hexdigest()[:16]
            host = "nt" if os.name == "nt" else "posix"
            distro = os.environ.get("WSL_DISTRO_NAME", "") if host == "posix" else ""
            dead_dir = Path(tempfile.gettempdir()) / f"impossible-sdk-ref-{key}.lockdir"
            # Empty .lockdir (held by older mkdir-only publisher for the entire critical section) must always
            # block acquisition regardless of age and never be overwritten or removed.
            dead_dir.mkdir(exist_ok=True)
            try:
                old_ts = ref_run.time.time() - 3600.0
                os.utime(dead_dir, (old_ts, old_ts))
                self.assertFalse(ref_run._try_clear_dead_lock(dead_dir, "claim-aged-empty"))
                with self.assertRaises(TimeoutError):
                    with ref_run._store_lock(tstore, timeout=0.15):
                        pass
                self.assertTrue(dead_dir.is_dir())
            finally:
                dead_dir.rmdir()
            # Mid-takeover mismatched-JSON legacy token: test explicit POSIX and Windows reader identities
            # with command-dispatched subprocess mocks so the test is host-independent on Linux and windows-latest.
            mid_dir = Path(tempfile.gettempdir()) / f"impossible-sdk-ref-{key}.midtest"
            mid_dir.mkdir(exist_ok=True)
            try:
                (mid_dir / "tok-posix-99999999-Ubuntu_24.04-1").write_text(
                    json.dumps({"pid": 88888888, "host": "posix", "distro": "Ubuntu-24.04", "token": "old"}),
                    encoding="utf-8",
                )
                def _wsl_dispatch(distros, pid_state="DEAD\n"):
                    def _run(cmd, **kw):
                        if "-l" in cmd:
                            return subprocess.CompletedProcess(cmd, 0, ("\n".join(distros) + "\n").encode("utf-16-le"), b"")
                        return subprocess.CompletedProcess(cmd, 0, pid_state, "")
                    return _run
                with mock.patch.object(ref_run.os, "name", "posix"), \
                     mock.patch.object(ref_run, "_pid_is_alive_same_host", return_value=False), \
                     mock.patch.dict(os.environ, {"WSL_DISTRO_NAME": "Ubuntu_24.04"}), \
                     mock.patch.object(ref_run.shutil, "which", return_value="wsl.exe"), \
                     mock.patch.object(ref_run.subprocess, "run", side_effect=_wsl_dispatch(["Ubuntu-24.04", "Ubuntu_24.04"])):
                    self.assertFalse(ref_run._try_clear_dead_lock(mid_dir, "claim-ambig"))
                with mock.patch.object(ref_run.os, "name", "posix"), \
                     mock.patch.object(ref_run, "_pid_is_alive_same_host", return_value=False), \
                     mock.patch.dict(os.environ, {"WSL_DISTRO_NAME": "Debian"}), \
                     mock.patch.object(ref_run.shutil, "which", return_value="wsl.exe"), \
                     mock.patch.object(ref_run.subprocess, "run", side_effect=_wsl_dispatch(["Ubuntu-24.04"])):
                    self.assertFalse(ref_run._try_clear_dead_lock(mid_dir, "claim-deb"))
                self.assertTrue(mid_dir.is_dir())
                with mock.patch.object(ref_run.os, "name", "posix"), \
                     mock.patch.object(ref_run, "_pid_is_alive_same_host", return_value=False), \
                     mock.patch.dict(os.environ, {"WSL_DISTRO_NAME": "Ubuntu-24.04"}), \
                     mock.patch.object(ref_run.shutil, "which", return_value="wsl.exe"), \
                     mock.patch.object(ref_run.subprocess, "run", side_effect=_wsl_dispatch(["Ubuntu-24.04"])):
                    self.assertTrue(ref_run._try_clear_dead_lock(mid_dir, "claim-ubu"))
                self.assertFalse(mid_dir.exists())

                mid_dir.mkdir(exist_ok=True)
                (mid_dir / "tok-posix-99999999-Ubuntu_24.04-1").write_text(
                    json.dumps({"pid": 88888888, "host": "posix", "distro": "Ubuntu-24.04", "token": "old"}),
                    encoding="utf-8",
                )
                with mock.patch.object(ref_run.os, "name", "nt"), \
                     mock.patch.object(ref_run.shutil, "which", return_value="wsl.exe"), \
                     mock.patch.object(ref_run.subprocess, "run", side_effect=_wsl_dispatch(["Ubuntu-24.04"], "DEAD\n")):
                    self.assertTrue(ref_run._try_clear_dead_lock(mid_dir, "claim-win-ubu"))
                self.assertFalse(mid_dir.exists())

                mid_dir.mkdir(exist_ok=True)
                (mid_dir / "tok-posix-99999999-none-1").write_text(
                    json.dumps({"pid": 88888888, "host": "posix", "distro": "none", "token": "old"}),
                    encoding="utf-8",
                )
                with mock.patch.object(ref_run.os, "name", "posix"), \
                     mock.patch.object(ref_run, "_pid_is_alive_same_host", return_value=False), \
                     mock.patch.dict(os.environ, {"WSL_DISTRO_NAME": "none"}):
                    self.assertTrue(ref_run._try_clear_dead_lock(mid_dir, "claim-none"))
                self.assertFalse(mid_dir.exists())
            finally:
                shutil.rmtree(mid_dir, ignore_errors=True)

            win_probe_dir = Path(tempfile.gettempdir()) / f"impossible-sdk-ref-{key}.wintest"
            win_probe_dir.mkdir(exist_ok=True)
            try:
                wtok = "posix-99999999-Ubuntu_24.04-2"
                (win_probe_dir / f"tok-{wtok}").write_text(
                    json.dumps({"pid": 99999999, "host": "posix", "distro": "Ubuntu-24.04", "token": wtok}),
                    encoding="utf-8",
                )
                seen_cmds = []
                def _fake_run(cmd, **kw):
                    seen_cmds.append(cmd)
                    return subprocess.CompletedProcess(cmd, 0, "DEAD\n", "")
                with mock.patch.object(ref_run.os, "name", "nt"), \
                     mock.patch.object(ref_run.shutil, "which", return_value="wsl.exe"), \
                     mock.patch.object(ref_run.subprocess, "run", side_effect=_fake_run):
                    self.assertTrue(ref_run._try_clear_dead_lock(win_probe_dir, "claim-win"))
                self.assertTrue(any("-d" in c and "Ubuntu-24.04" in c for c in seen_cmds), msg=seen_cmds)
            finally:
                shutil.rmtree(win_probe_dir, ignore_errors=True)

            # Force directory rename failure during dead-lock reclamation -> original dead marker must be restored.
            dead_dir.mkdir(exist_ok=True)
            dead_tok = f"{host}.99999999.{ref_run._encode_distro(distro)}.0"
            (dead_dir / f"tok-{dead_tok}").write_text(json.dumps({
                "pid": 99999999, "host": host, "distro": distro, "token": dead_tok, "created": 0,
            }), encoding="utf-8")
            with mock.patch.object(ref_run, "_rename_dir_with_retry", return_value=False):
                self.assertFalse(ref_run._try_clear_dead_lock(dead_dir, "my-claim-tok"))
                self.assertTrue((dead_dir / f"tok-{dead_tok}").is_file())
            shutil.rmtree(dead_dir, ignore_errors=True)

            # Force directory rename failure during release -> raises OSError and leaves tok-* intact (never an empty dir).
            live_v2 = Path(tempfile.gettempdir()) / f"impossible-sdk-ref-{key}.lockv2"
            try:
                with mock.patch.object(ref_run, "_rename_dir_with_retry", return_value=False):
                    with self.assertRaises(OSError):
                        with ref_run._store_lock(tstore, timeout=5.0):
                            self.assertTrue(dead_dir.is_dir())
                            self.assertTrue(live_v2.is_dir())
                self.assertTrue(any(p.name.startswith("tok-") for p in dead_dir.iterdir()))
            finally:
                shutil.rmtree(dead_dir, ignore_errors=True)
                shutil.rmtree(live_v2, ignore_errors=True)

            # PermissionError while releasing .lockv2 must still release .lockdir so the primary lock is never stranded.
            real_rel = ref_run._release_single_lock_dir
            def _fail_v2_release(root, ldir, tok):
                if ldir == live_v2:
                    raise PermissionError("injected v2 release failure")
                return real_rel(root, ldir, tok)
            try:
                with mock.patch.object(ref_run, "_release_single_lock_dir", side_effect=_fail_v2_release):
                    with self.assertRaises(PermissionError):
                        with ref_run._store_lock(tstore, timeout=5.0):
                            self.assertTrue(dead_dir.is_dir())
                            self.assertTrue(live_v2.is_dir())
                self.assertFalse(dead_dir.exists(), ".lockdir must be released even when .lockv2 release fails")
            finally:
                shutil.rmtree(live_v2, ignore_errors=True)

            # Live .lockv2 owner blocks _store_lock acquisition (and _store_lock holds both .lockdir and .lockv2).
            live_v2.mkdir(exist_ok=True)
            live_tok = f"{host}.{os.getpid()}.{ref_run._encode_distro(distro)}.1"
            (live_v2 / f"tok-{live_tok}").write_text(json.dumps({
                "pid": os.getpid(), "host": host, "distro": distro, "token": live_tok, "created": 0,
            }), encoding="utf-8")
            try:
                with self.assertRaises(TimeoutError):
                    with ref_run._store_lock(tstore, timeout=0.15):
                        pass
            finally:
                shutil.rmtree(live_v2, ignore_errors=True)

        # 10. Cross-host _store_lock contention: Windows prints READY after import, then blocks on _store_lock
        #     until WSL releases it, with a bounded READY deadline and clean process-tree teardown.
        if ref_run.is_wsl() and shutil.which("python.exe"):
            import select
            import time
            win_ref = ref_run.to_win_path(ROOT / "reference")
            win_store = ref_run.to_win_path(ROOT / "tests/reference")
            probe_code = (
                "import sys\n"
                "sys.path.insert(0, sys.argv[1])\n"
                "import run\n"
                "print('READY', flush=True)\n"
                "with run._store_lock(sys.argv[2]):\n"
                "    print('WIN_LOCKED', flush=True)\n"
            )
            proc = None
            try:
                with ref_run._store_lock(ROOT / "tests/reference"):
                    proc = subprocess.Popen(
                        ["python.exe", "-c", probe_code, win_ref, win_store],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                        start_new_session=True,
                    )
                    readable, _, _ = select.select([proc.stdout], [], [], 15.0)
                    self.assertTrue(readable, "Windows python.exe timed out before printing READY")
                    ready_line = proc.stdout.readline().strip()
                    self.assertEqual(ready_line, "READY", msg=f"unexpected probe startup: {ready_line!r}")
                    time.sleep(0.5)
                    rc = proc.poll()
                    if rc is not None:
                        out, err = proc.communicate(timeout=10)
                        self.fail(f"Windows python.exe exited early ({rc}) while WSL held _store_lock: out={out!r} err={err!r}")
                out, err = proc.communicate(timeout=30)
                self.assertEqual(proc.returncode, 0, msg=err)
                self.assertIn("WIN_LOCKED", out)
            finally:
                if proc is not None:
                    if proc.poll() is None:
                        ref_run._kill_process_tree(proc)
                        proc.communicate()
                    if proc.stdout:
                        proc.stdout.close()
                    if proc.stderr:
                        proc.stderr.close()

    def test_package_provenance_and_missing_controls(self):
        ref_run, check_pkg = self._ref_modules()
        _, _, ver, comp, _, _ = check_pkg.verify_manifest_links(ROOT)
        self.assertEqual(ver, "1.8.260921001")
        self.assertEqual(comp["version"], "1.8.260803003")

        with tempfile.TemporaryDirectory() as tmp:
            fake = Path(tmp) / "repo"
            for rel in ("reference/package.json", "reference/Reference.csproj", "reference/packages.lock.json",
                        "tools/winui/pin.json", "ui/template_data.c",
                        "reference/templates/WrapPanel.xaml", "reference/templates/UniformGrid.xaml",
                        "reference/templates/DataGrid.xaml", "reference/templates/DockPanel.xaml"):
                dst = fake / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / rel, dst)

            # 1. Moving Reference.csproj version without package.json fails.
            csproj = fake / "reference/Reference.csproj"
            orig_csproj = csproj.read_text(encoding="utf-8")
            csproj.write_text(orig_csproj.replace("1.8.260921001", "1.9.0"), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_manifest_links(fake)
            csproj.write_text(orig_csproj, encoding="utf-8")

            # 2. Moving WinUI component version in packages.lock.json without package.json fails.
            lock = fake / "reference/packages.lock.json"
            orig_lock = lock.read_text(encoding="utf-8")
            lock.write_text(orig_lock.replace("1.8.260803003", "1.8.999999999"), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_manifest_links(fake)
            lock.write_text(orig_lock, encoding="utf-8")

            # 3. Moving tools/winui/pin.json commit without package.json fails.
            pin = fake / "tools/winui/pin.json"
            orig_pin = pin.read_text(encoding="utf-8")
            pin.write_text(orig_pin.replace("5417e89b32818cfd85f757e9d1290203dc3cfecb", "0" * 40), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_manifest_links(fake)
            pin.write_text(orig_pin, encoding="utf-8")

            # 4. Tampering with package_source_commit or template_diffs fails provenance_sha256 even offline.
            pkg_file = fake / "reference/package.json"
            orig_pkg = json.loads(pkg_file.read_text(encoding="utf-8"))
            pkg_file.write_text(json.dumps({**orig_pkg, "package_source_commit": "a" * 40}), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_manifest_links(fake)

            # 5. Missing-controls fallback: every declared entry must target its own compiled template (unrelated or hollow fails).
            unrelated_mc = {
                **orig_pkg,
                "missing_controls": [{
                    "control": "WrapPanel",
                    "basis": "compiled-template",
                    "compiled_template": "DefaultButtonStyle",
                    "expected_elements": 2,
                    "expected_states": 4,
                }],
            }
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_missing_controls(unrelated_mc, fake / "ui/template_data.c")

            hollow_mc = {**orig_pkg, "missing_controls": [{"control": "WrapPanel", "basis": "compiled-template", "compiled_template": None}]}
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_missing_controls(hollow_mc, fake / "ui/template_data.c")

            # 5b. All four committed missing controls (WrapPanel, UniformGrid, DataGrid, DockPanel) route end-to-end
            #     through reference/run.py (including store publication + validation) against their own compiled templates.
            committed_pkg = json.loads((ROOT / "reference/package.json").read_text(encoding="utf-8"))
            real_missing_cases = [
                {"id": "mc-wrap", "control": "WrapPanel", "expected_elements": 2, "expected_states": 0, "expected_setters": 3},
                {"id": "mc-ugrid", "control": "UniformGrid", "expected_elements": 3, "expected_states": 0, "expected_setters": 3},
                {"id": "mc-dgrid", "control": "DataGrid", "expected_elements": 4, "expected_states": 2, "expected_setters": 4},
                {"id": "mc-dock", "control": "DockPanel", "expected_elements": 3, "expected_states": 0, "expected_setters": 3},
            ]
            mc_cases_path = Path(tmp) / "real_mc_cases.json"
            mc_cases_path.write_text(json.dumps({"cases": real_missing_cases}), encoding="utf-8")
            mc_out = Path(tmp) / "mc_out"
            mc_store = Path(tmp) / "mc_store"
            mc_specs = ref_run.load_case_specs(mc_cases_path)
            ref_run.run_reference("unused-exe", mc_out, snapshotted_specs=mc_specs, store_dir=mc_store)
            mc_manifest = ref_run.validate_store_dir(mc_store, expected_specs=mc_specs)
            self.assertEqual(len(mc_manifest["cases"]), 4)
            by_mc_id = {c["id"]: c for c in mc_manifest["cases"]}
            self.assertEqual(by_mc_id["mc-wrap"]["basis"], "compiled-template")
            self.assertEqual(by_mc_id["mc-wrap"]["template"], "DefaultWrapPanelStyle")
            self.assertEqual(by_mc_id["mc-dgrid"]["verified_states"], 2)
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.check_missing_control_case(
                    {"id": "mc-wrap-bad", "control": "WrapPanel", "expected_elements": 99},
                    committed_pkg, ROOT / "ui/template_data.c",
                )
            # Unknown visual state on a fallback control must stop with the state name; valid state on DataGrid passes.
            dg_ok = check_pkg.check_missing_control_case(
                {"id": "mc-dgrid-normal", "control": "DataGrid", "state": "Normal"},
                committed_pkg, ROOT / "ui/template_data.c",
            )
            self.assertEqual(dg_ok["basis"], "compiled-template")
            with self.assertRaises(check_pkg.PackageDrift) as cm_state:
                check_pkg.check_missing_control_case(
                    {"id": "mc-wrap-missing-state", "control": "WrapPanel", "state": "MissingState"},
                    committed_pkg, ROOT / "ui/template_data.c",
                )
            self.assertIn("MissingState", str(cm_state.exception))
            # Unsupported properties (e.g. Width) and unsupported fields (e.g. script) must be explicitly refused with case ID and field.
            with self.assertRaises(check_pkg.PackageDrift) as cm_width:
                check_pkg.check_missing_control_case(
                    {"id": "mc-dg-width", "control": "DataGrid", "properties": {"Width": 32}},
                    committed_pkg, ROOT / "ui/template_data.c",
                )
            self.assertIn("mc-dg-width", str(cm_width.exception))
            self.assertIn("Width", str(cm_width.exception))
            with self.assertRaises(check_pkg.PackageDrift) as cm_script:
                check_pkg.check_missing_control_case(
                    {"id": "mc-dg-script", "control": "DataGrid", "script": [{"action": "focus"}]},
                    committed_pkg, ROOT / "ui/template_data.c",
                )
            self.assertIn("mc-dg-script", str(cm_script.exception))
            self.assertIn("script", str(cm_script.exception))
            for bad_case in (
                {"id": "mc-dg-style", "control": "DataGrid", "style": "NoSuchStyle"},
                {"id": "mc-dg-trans", "control": "DataGrid", "use_transitions": True},
                {"id": "mc-dg-theme", "control": "DataGrid", "theme": "typo"},
                {"id": "mc-dg-scale", "control": "DataGrid", "scale": -1},
            ):
                with self.assertRaises(check_pkg.PackageDrift):
                    check_pkg.check_missing_control_case(bad_case, committed_pkg, ROOT / "ui/template_data.c")
            # Stock-label controls (ToggleSwitch omitting OnContent/OffContent, DatePicker without permitted font) are refused,
            # and unverified/Microsoft fonts (Aptos, NoSuchFamily_For_Reference) are refused by the permitted-font allowlist.
            with self.assertRaises(ValueError) as cm_ts:
                ref_run.check_no_prohibited_assets({"id": "ts-stock", "control": "ToggleSwitch", "properties": {"IsOn": True}})
            self.assertIn("OnContent/OffContent", str(cm_ts.exception))
            with self.assertRaises(ValueError):
                ref_run.check_no_prohibited_assets({"id": "date-stock", "control": "DatePicker"})
            for bad_font in ("Aptos", "NoSuchFamily_For_Reference"):
                with self.assertRaises(ValueError):
                    ref_run.check_no_prohibited_assets({"id": "tb-bad-font", "control": "TextBlock", "properties": {"Text": "Hi", "FontFamily": bad_font}})
            ref_run.check_no_prohibited_assets({"id": "tb-ok-font", "control": "TextBlock", "properties": {"Text": "Hi", "FontFamily": "Inter"}})
            ref_run.check_no_prohibited_assets({
                "id": "ts-empty", "control": "ToggleSwitch", "properties": {"IsOn": True, "OnContent": "", "OffContent": ""}
            })
            # Nested missing-package control (DockPanel inside StackPanel) must be refused before launching WinUI with follow-up ref.
            nested_mc = {"nested-dock": {"id": "nested-dock", "control": "StackPanel", "children": [{"id": "ch-dock", "control": "DockPanel"}]}}
            with self.assertRaises(ValueError) as cm_nmc:
                ref_run.run_reference("unused-exe", Path(tmp) / "nmc_out", snapshotted_specs=nested_mc)
            self.assertIn("DockPanel", str(cm_nmc.exception))
            self.assertIn("D01 T01", str(cm_nmc.exception))
            # Malformed non-list children must fail during normalization naming case ID and field.
            with self.assertRaises(ValueError) as cm_ch:
                ref_run.normalize_case_spec({"id": "bad-ch", "control": "StackPanel", "children": {"control": "Button"}})
            self.assertIn("bad-ch", str(cm_ch.exception))
            self.assertIn("children", str(cm_ch.exception))
            # Allowlisted-but-uninstalled font, distinct prefix-sharing family ("DejaVu Sans Mono" != "DejaVu Sans"),
            # and uncovered codepoints (including PasswordChar="\uE700" and Text="\uE700") must all fail publish_store
            # while preserving the prior store; accented text covered by the font's cmap ("café") must pass.
            uninst_store = Path(tmp) / "uninst_store"
            shutil.copytree(ROOT / "tests/reference", uninst_store)
            prev_uninst = (uninst_store / "cases.json").read_text(encoding="utf-8")
            uninst_fresh = Path(tmp) / "uninst_fresh"
            uninst_fresh.mkdir()
            latin_ranges = [[0x20, 0x7E], [0xA0, 0xFF]]
            (uninst_fresh / "cases.json").write_text(json.dumps({
                "installed_fonts": ["dejavu sans mono"],
                "installed_font_ranges": {"dejavu sans mono": latin_ranges},
                "cases": [],
            }), encoding="utf-8")
            for bad_spec, want_msg in (
                ({"tb-inter": {"id": "tb-inter", "control": "TextBlock", "properties": {"Text": "Hi", "FontFamily": "Inter"}}}, "not an exact installed font family"),
                ({"tb-prefix": {"id": "tb-prefix", "control": "TextBlock", "properties": {"Text": "Hi", "FontFamily": "DejaVu Sans"}}}, "not an exact installed font family"),
                ({"tb-glyph": {"id": "tb-glyph", "control": "TextBlock", "properties": {"Text": "\uE700", "FontFamily": "DejaVu Sans Mono"}}}, "not covered by installed FontFamily"),
                ({"pw-glyph": {"id": "pw-glyph", "control": "PasswordBox", "properties": {"Password": "a", "PasswordChar": "\uE700", "FontFamily": "DejaVu Sans Mono"}}}, "not covered by installed FontFamily"),
            ):
                with self.assertRaises(ValueError) as cm_uf:
                    ref_run.publish_store(uninst_fresh, uninst_store, bad_spec)
                self.assertIn(want_msg, str(cm_uf.exception))
                self.assertEqual((uninst_store / "cases.json").read_text(encoding="utf-8"), prev_uninst)
            # Exact installed family with cmap-covered accented text ("café") and masked PasswordBox ("漢" masked by "*") pass;
            # numeric displayable content (OnContent=123) against an A-Z-only cmap fails.
            ref_run.check_no_prohibited_assets(
                {"id": "tb-cafe-ok", "control": "TextBlock", "properties": {"Text": "caf\u00e9", "FontFamily": "DejaVu Sans Mono"}},
                require_installed=True, installed_fonts=["dejavu sans mono"],
                installed_font_ranges={"dejavu sans mono": latin_ranges},
            )
            ref_run.check_no_prohibited_assets(
                {"id": "pw-masked-ok", "control": "PasswordBox", "properties": {"Password": "\u6f22", "PasswordChar": "*", "FontFamily": "DejaVu Sans Mono"}},
                require_installed=True, installed_fonts=["dejavu sans mono"],
                installed_font_ranges={"dejavu sans mono": latin_ranges},
            )
            ref_run.check_no_prohibited_assets(
                {"id": "pw-visible-ok", "control": "PasswordBox", "properties": {"Password": "abc", "PasswordRevealMode": "Visible", "FontFamily": "DejaVu Sans Mono"}},
                require_installed=True, installed_fonts=["dejavu sans mono"],
                installed_font_ranges={"dejavu sans mono": latin_ranges},
            )
            for bad_num_case in (
                {"id": "ts-num-uncovered", "control": "ToggleSwitch", "properties": {"OnContent": 123, "OffContent": 123, "FontFamily": "Inter"}},
                {"id": "nb-num-uncovered", "control": "NumberBox", "properties": {"Value": 123, "FontFamily": "Inter"}},
            ):
                with self.assertRaises(ValueError) as cm_num_lbl:
                    ref_run.check_no_prohibited_assets(
                        bad_num_case,
                        require_installed=True, installed_fonts=["inter"],
                        installed_font_ranges={"inter": [[0x41, 0x5A]]},
                    )
                self.assertIn("not covered by installed FontFamily", str(cm_num_lbl.exception))
            # Scripted TextBox typing uncovered letter 'A' and RichEditBox typing Shift+1 ('!') against digit-only cmap must fail;
            # masked PasswordBox typing 'A' with PasswordChar='*' covered by cmap must pass; nested DatePicker in Grid must preserve captured_frame.
            with self.assertRaises(ValueError) as cm_scr_tb:
                ref_run.check_no_prohibited_assets(
                    {"id": "tb-script-key", "control": "TextBox", "properties": {"FontFamily": "Inter"},
                     "script": [{"action": "focus"}, {"action": "key_press", "key": "A"}]},
                    require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x30, 0x39]]},
                )
            self.assertIn("not covered by installed FontFamily", str(cm_scr_tb.exception))
            with self.assertRaises(ValueError) as cm_scr_reb:
                ref_run.check_no_prohibited_assets(
                    {"id": "tb-shift-bang", "control": "TextBox", "properties": {"FontFamily": "Inter"},
                     "script": [{"action": "focus"}, {"action": "key_press", "key": "Number1", "modifiers": ["Shift"]}]},
                    require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x31, 0x31]]},
                    captured_frame={"id": "tb-shift-bang", "rendered_text": []},
                )
            self.assertIn("U+0021", str(cm_scr_reb.exception))
            ref_run.check_no_prohibited_assets(
                {"id": "pw-masked-script", "control": "PasswordBox", "properties": {"PasswordChar": "*", "FontFamily": "Inter"},
                 "script": [{"action": "focus"}, {"action": "key_press", "key": "A"}]},
                require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": [[0x2A, 0x2A]]},
                captured_frame={"id": "pw-masked-script", "rendered_text": [{"element": "PasswordBox", "font": "Inter", "text": "*"}]},
            )
            # Locale-formatted DatePicker without captured rendered_text fails; with localized 'März' fails ASCII-only cmap and passes Latin-1 cmap.
            dp_case = {"id": "dp-locale", "control": "DatePicker", "properties": {"FontFamily": "Inter"}}
            with self.assertRaises(ValueError) as cm_dp_nocap:
                ref_run.check_no_prohibited_assets(
                    dp_case, require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x20, 0x7E]]},
                )
            self.assertIn("requires captured rendered_text", str(cm_dp_nocap.exception))
            dp_cap = {"id": "dp-locale", "rendered_text": [{"element": "TextBlock", "font": "Inter", "text": "M\u00e4rz 2026"}]}
            with self.assertRaises(ValueError) as cm_dp_de:
                ref_run.check_no_prohibited_assets(
                    dp_case, require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x20, 0x7E]]}, captured_frame=dp_cap,
                )
            self.assertIn("U+00E4", str(cm_dp_de.exception))
            ref_run.check_no_prohibited_assets(
                dp_case, require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": latin_ranges}, captured_frame=dp_cap,
            )
            ref_run.check_no_prohibited_assets(
                {"id": "grid-dp", "control": "Grid", "children": [dp_case]},
                require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": [[0x20, 0x7E]]},
                captured_frame={"id": "grid-dp", "rendered_text": [{"element": "TextBlock", "font": "Inter", "text": "March"}]},
            )
            # TextTrimming=CharacterEllipsis requires captured rendered_text; fitting text without U+2026 passes ASCII-only cmap,
            # while trimmed text carrying U+2026 fails without U+2026 coverage and passes with it.
            trim_case = {"id": "tb-trim", "control": "TextBlock", "properties": {
                "Text": "A" * 80, "Width": 40, "TextTrimming": "CharacterEllipsis", "FontFamily": "Inter",
            }}
            with self.assertRaises(ValueError) as cm_trim_nocap:
                ref_run.check_no_prohibited_assets(
                    trim_case, require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x20, 0x7E]]},
                )
            self.assertIn("requires captured rendered_text", str(cm_trim_nocap.exception))
            with self.assertRaises(ValueError) as cm_trim:
                ref_run.check_no_prohibited_assets(
                    trim_case, require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x20, 0x7E]]},
                    captured_frame={"id": "tb-trim", "rendered_text": [{"element": "TextBlock", "font": "Inter", "text": "A" * 80 + "\u2026"}]},
                )
            self.assertIn("U+2026", str(cm_trim.exception))
            ref_run.check_no_prohibited_assets(
                trim_case, require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": [[0x20, 0x7E], [0x2026, 0x2026]]},
                captured_frame={"id": "tb-trim", "rendered_text": [{"element": "TextBlock", "font": "Inter", "text": "A" * 80 + "\u2026"}]},
            )
            fit_case = {"id": "tb-trim-fit", "control": "TextBlock", "properties": {
                "Text": "A", "Width": 400, "TextTrimming": "CharacterEllipsis", "FontFamily": "Inter",
            }}
            ref_run.check_no_prohibited_assets(
                fit_case, require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": [[0x41, 0x41]]},
                captured_frame={"id": "tb-trim-fit", "rendered_text": [{"element": "TextBlock", "font": "Inter", "text": "A"}]},
            )
            # Plain RichEditBox with Inter 'A' passes; unverified tab leader or rich decoration is refused.
            ref_run.check_no_prohibited_assets(
                {"id": "reb-plain", "control": "RichEditBox", "properties": {"FontFamily": "Inter"}},
                require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": [[0x41, 0x41]]},
                captured_frame={"id": "reb-plain", "rendered_text": [{"element": "RichEditBox", "font": "Inter", "text": "A"}]},
            )
            with self.assertRaises(ValueError) as cm_reb_tab:
                ref_run.check_no_prohibited_assets(
                    {"id": "reb-tab", "control": "RichEditBox", "properties": {"FontFamily": "Inter"}},
                    require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x41, 0x42]]},
                    captured_frame={"id": "reb-tab", "rendered_text": [{"element": "RichEditBox", "font": "Inter", "text": "A\tB"}]},
                )
            self.assertIn("tab leader", str(cm_reb_tab.exception))
            with self.assertRaises(ValueError) as cm_reb_dec:
                ref_run.check_no_prohibited_assets(
                    {"id": "reb-dec", "control": "RichEditBox", "properties": {"FontFamily": "Inter"}},
                    require_installed=True, installed_fonts=["inter"],
                    installed_font_ranges={"inter": [[0x20, 0x7E]]},
                    captured_frame={"id": "reb-dec", "rendered_text": [
                        {"element": "RichEditBox", "font": "__unverified_rich_decoration__", "text": "TabLeader"},
                        {"element": "RichEditBox", "font": "Inter", "text": "A"},
                    ]},
                )
            self.assertIn("permitted non-Microsoft FontFamily", str(cm_reb_dec.exception))
            # Clipboard paste chords (Control+V / Shift+Insert) are disallowed in reference scripts.
            for bad_paste in (
                [{"action": "focus"}, {"action": "key_press", "key": "V", "modifiers": ["Control"]}],
                [{"action": "focus"}, {"action": "key_down", "key": "Shift"}, {"action": "key_press", "key": "Insert"}],
            ):
                with self.assertRaises(ValueError) as cm_paste:
                    ref_run.check_no_prohibited_assets(
                        {"id": "reb-paste", "control": "RichEditBox", "properties": {"FontFamily": "Inter"}, "script": bad_paste},
                        require_installed=True, installed_fonts=["inter"],
                        installed_font_ranges={"inter": [[0x20, 0x7E]]},
                        captured_frame={"id": "reb-paste", "rendered_text": []},
                    )
                self.assertIn("clipboard paste", str(cm_paste.exception))
            # key_press Control releases a previously held Control, so a subsequent plain key_press V is allowed;
            # same-script Control+C followed by Control+V is also allowed.
            ref_run.check_no_prohibited_assets(
                {"id": "reb-plain-v-after-ctrl-press", "control": "RichEditBox", "properties": {"FontFamily": "Inter"},
                 "script": [
                     {"action": "key_down", "key": "Control"},
                     {"action": "key_press", "key": "Control"},
                     {"action": "key_press", "key": "V"},
                 ]},
                require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": [[0x56, 0x56], [0x76, 0x76]]},
                captured_frame={"id": "reb-plain-v-after-ctrl-press", "rendered_text": [{"element": "RichEditBox", "font": "Inter", "text": "v"}]},
            )
            ref_run.check_no_prohibited_assets(
                {"id": "tb-copy-paste-ok", "control": "TextBox", "properties": {"FontFamily": "Inter"},
                 "script": [
                     {"action": "focus"},
                     {"action": "key_press", "key": "A"},
                     {"action": "key_press", "key": "C", "modifiers": ["Control"]},
                     {"action": "key_press", "key": "V", "modifiers": ["Control"]},
                 ]},
                require_installed=True, installed_fonts=["inter"],
                installed_font_ranges={"inter": [[0x20, 0x7E]]},
                captured_frame={"id": "tb-copy-paste-ok", "rendered_text": [{"element": "TextBox", "font": "Inter", "text": "AA"}]},
            )
            # Grid RowDefinitions/ColumnDefinitions and attached layout props are non-text and publish without FontFamily;
            # custom template_xaml is refused from committed store publication.
            ref_run.check_no_prohibited_assets(
                {"id": "row-grid", "control": "Grid", "properties": {"RowDefinitions": [40, 40], "ColumnDefinitions": ["*", "Auto"]}},
                require_installed=True, installed_fonts=[], installed_font_ranges={},
            )
            with self.assertRaises(ValueError) as cm_tpl:
                ref_run.check_no_prohibited_assets(
                    {"id": "tpl-img", "control": "Button", "template_xaml": "<ControlTemplate><Image/></ControlTemplate>"},
                    require_installed=True, installed_fonts=[], installed_font_ranges={},
                    captured_frame={"id": "tpl-img", "rendered_text": []},
                )
            self.assertIn("template_xaml", str(cm_tpl.exception))
            # RTL compiled-template fallback must mirror asymmetric horizontal insets (Padding [2, 0, 8, 0] -> X=2 LTR vs X=8 RTL).
            dg_ltr = check_pkg.check_missing_control_case(
                {"id": "mc-dg-ltr", "control": "DataGrid", "flow_direction": "LeftToRight", "properties": {"Padding": [2, 0, 8, 0]}},
                committed_pkg, ROOT / "ui/template_data.c",
            )
            dg_rtl = check_pkg.check_missing_control_case(
                {"id": "mc-dg-rtl", "control": "DataGrid", "flow_direction": "RightToLeft", "properties": {"Padding": [2, 0, 8, 0]}},
                committed_pkg, ROOT / "ui/template_data.c",
            )
            ltr_scroll = dg_ltr["layout"]["Children"][0]["Children"][0]["Children"][0]["Rect"]
            rtl_scroll = dg_rtl["layout"]["Children"][0]["Children"][0]["Children"][0]["Rect"]
            self.assertEqual(ltr_scroll["X"], 3)  # 1px border + 2px left padding
            self.assertEqual(rtl_scroll["X"], 9)  # 1px border + 8px mirrored right padding
            self.assertEqual(dg_rtl["flow_direction"], "RightToLeft")
            # Scale metadata consistency: works for both 100%-host viewbox-vector captures and genuine 150%-host native-dpi captures.
            s150_committed = next(c for c in ref_run.open_reference_manifest(ROOT / "tests/reference")["cases"] if c["id"] == "button-Normal-Dark-s150")
            self.assertIn(s150_committed.get("scale_mode"), ("viewbox-vector", "native-dpi"))
            self.assertEqual(s150_committed.get("effective_rasterization_scale"), s150_committed.get("host_rasterization_scale"))
            def _require_native_dpi_capture(entry):
                req_s = float(entry.get("scale", 1.0))
                eff_s = float(entry.get("effective_rasterization_scale", 1.0))
                if entry.get("scale_mode") != "native-dpi" or abs(eff_s - req_s) > 1e-6:
                    raise ValueError(f"{entry.get('id')}: not a native-dpi capture (mode={entry.get('scale_mode')}, eff={eff_s}, req={req_s})")
            if s150_committed.get("scale_mode") == "native-dpi":
                _require_native_dpi_capture(s150_committed)
            else:
                self.assertEqual(s150_committed.get("host_rasterization_scale"), 1.0)
                with self.assertRaises(ValueError):
                    _require_native_dpi_capture(s150_committed)
            # Committed probe-r4-s15 layout child and automation root must agree in normalized logical coordinates.
            probe15 = next(c for c in ref_run.open_reference_manifest(ROOT / "tests/reference")["cases"] if c["id"] == "probe-r4-s15")
            self.assertEqual(probe15["layout"]["Children"][0]["Rect"], probe15["automation"]["Rect"])
            # Alpha difference outside mask must fail compare_frames_with_layout_mask (4-channel BGRA check).
            with self.assertRaises(ValueError):
                compare_frames_with_layout_mask(bytes([0, 0, 0, 0]), bytes([0, 0, 0, 255]), 1, 1, 1.0, [], [], limit=0)
            # Downstream drawing manifest validator and unfiltered per-case dump assertions must both accept fallbacks,
            # verifying real nested hierarchy, border inset, case-insensitive frame dimensions, and ControlType.
            committed_manifest = ref_run.open_reference_manifest(ROOT / "tests/reference")
            combined_manifest = {
                **committed_manifest,
                "cases": list(committed_manifest["cases"]) + [by_mc_id["mc-wrap"], by_mc_id["mc-dgrid"]],
            }
            validate_manifest(combined_manifest)
            for c in combined_manifest["cases"]:
                self.assertIsInstance(c.get("layout"), dict)
                self.assertIsInstance(c["layout"].get("Rect"), dict)
                self.assertIsInstance(c["layout"].get("Children"), list)
                self.assertIsInstance(c.get("automation"), dict)
                self.assertTrue(isinstance(c["automation"].get("ControlType"), str) and c["automation"]["ControlType"])
                self.assertIsInstance(c["automation"].get("Rect"), dict)
                self.assertIsInstance(c["automation"].get("IsEnabled"), bool)
            # WrapPanel nests ItemsHost inside RootBorder (1 immediate child, 1 grandchild).
            self.assertEqual(len(by_mc_id["mc-wrap"]["layout"]["Children"]), 1)
            self.assertEqual(by_mc_id["mc-wrap"]["layout"]["Children"][0]["Name"], "RootBorder")
            self.assertEqual(by_mc_id["mc-wrap"]["layout"]["Children"][0]["Children"][0]["Name"], "ItemsHost")
            # DataGrid nests RootGrid -> RootBorder (1px inset) -> ScrollHost -> RowsHost and nests RowsHost inside ScrollHost in automation.
            dg_grid = by_mc_id["mc-dgrid"]["layout"]["Children"][0]
            dg_border = dg_grid["Children"][0]
            dg_scroll = dg_border["Children"][0]
            self.assertEqual((dg_grid["Name"], dg_border["Name"], dg_scroll["Name"]), ("RootGrid", "RootBorder", "ScrollHost"))
            self.assertEqual(dg_scroll["Rect"], {"X": 1, "Y": 1, "Width": 158, "Height": 62})
            self.assertIn("Scroll", by_mc_id["mc-dgrid"]["automation"]["Patterns"])
            dg_auto_children = by_mc_id["mc-dgrid"]["automation"]["Children"]
            self.assertEqual(len(dg_auto_children), 1)
            self.assertEqual(dg_auto_children[0]["Name"], "ScrollHost")
            self.assertEqual(len(dg_auto_children[0]["Children"]), 1)
            self.assertEqual(dg_auto_children[0]["Children"][0]["Name"], "RowsHost")
            # Configured BorderThickness=4 + Padding=3 -> (7, 7, 146, 50); asymmetric array Padding=[1,2,3,4] -> (2, 3, 154, 56).
            dg_custom = check_pkg.check_missing_control_case(
                {"id": "mc-dgrid-custom", "control": "DataGrid", "properties": {"BorderThickness": 4, "Padding": 3}},
                committed_pkg, ROOT / "ui/template_data.c",
            )
            dg_c_scroll = dg_custom["layout"]["Children"][0]["Children"][0]["Children"][0]
            self.assertEqual(dg_c_scroll["Rect"], {"X": 7, "Y": 7, "Width": 146, "Height": 50})
            dg_asym = check_pkg.check_missing_control_case(
                {"id": "mc-dgrid-asym", "control": "DataGrid", "properties": {"Padding": [1, 2, 3, 4]}},
                committed_pkg, ROOT / "ui/template_data.c",
            )
            dg_a_scroll = dg_asym["layout"]["Children"][0]["Children"][0]["Children"][0]
            self.assertEqual(dg_a_scroll["Rect"], {"X": 2, "Y": 3, "Width": 154, "Height": 56})
            # Fractional DIP padding preserves exact fractional coordinates.
            dg_frac = check_pkg.check_missing_control_case(
                {"id": "mc-dgrid-frac", "control": "DataGrid", "properties": {"Padding": [0.5, 1.5, 2.5, 3.5]}},
                committed_pkg, ROOT / "ui/template_data.c",
            )
            dg_f_scroll = dg_frac["layout"]["Children"][0]["Children"][0]["Children"][0]
            self.assertEqual(dg_f_scroll["Rect"], {"X": 1.5, "Y": 2.5, "Width": 155, "Height": 57})
            # Unknown frame key ("Widht"), fractional width (0.5), 32-bit overflow, and non-string background must fail.
            with self.assertRaises(ValueError):
                ref_run.normalize_case_spec({"id": "bad-frame", "control": "DataGrid", "frame": {"Widht": 80}})
            for bad_frame in ({"Widht": 80}, {"width": 0.5}, {"width": 2147483648}, {"background": 42}):
                with self.assertRaises(check_pkg.PackageDrift):
                    check_pkg.check_missing_control_case(
                        {"id": "bad-frame", "control": "DataGrid", "frame": bad_frame},
                        committed_pkg, ROOT / "ui/template_data.c",
                    )
            # Case-insensitive frame dimensions ({"Width": 80, "Height": 40}) and IsEnabled: False must be honored.
            wrap_sized = check_pkg.check_missing_control_case(
                {"id": "mc-wrap-sized", "control": "WrapPanel", "frame": {"Width": 80, "Height": 40}, "properties": {"IsEnabled": False}},
                committed_pkg, ROOT / "ui/template_data.c",
            )
            self.assertEqual(wrap_sized["layout"]["Rect"], {"X": 0, "Y": 0, "Width": 80, "Height": 40})
            self.assertFalse(wrap_sized["automation"]["IsEnabled"])

            # Real compiled-template fallback routed end-to-end through reference/run.py (ToggleSwitch -> DefaultToggleSwitchStyle).
            sim_ok = {
                **orig_pkg,
                "missing_controls": [{
                    "control": "ToggleSwitch",
                    "reason": "Simulated absent control",
                    "basis": "compiled-template",
                    "compiled_template": "DefaultToggleSwitchStyle",
                    "expected_elements": 23,
                    "expected_states": 9,
                    "expected_setters": 11,
                }],
            }
            check_pkg.verify_missing_controls(sim_ok, fake / "ui/template_data.c")
            sim_pkg_path = Path(tmp) / "sim_package.json"
            sim_pkg_path.write_text(json.dumps(sim_ok), encoding="utf-8")
            sim_cases_path = Path(tmp) / "sim_cases.json"
            sim_cases_path.write_text(json.dumps({"cases": [{
                "id": "ts-fallback", "control": "ToggleSwitch",
                "expected_elements": 23, "expected_states": 9, "expected_setters": 11,
            }]}), encoding="utf-8")
            sim_out = Path(tmp) / "sim_out"
            ref_run.run_reference("unused-exe", sim_out, cases_path=sim_cases_path, pkg_manifest_path=sim_pkg_path)
            sim_manifest = json.loads((sim_out / "cases.json").read_text(encoding="utf-8"))
            self.assertEqual(len(sim_manifest["cases"]), 1)
            res_case = sim_manifest["cases"][0]
            self.assertEqual(
                (res_case["basis"], res_case["template"], res_case["verified_elements"], res_case["verified_states"], res_case["verified_setters"]),
                ("compiled-template", "DefaultToggleSwitchStyle", 23, 9, 11),
            )
            sim_bad_cases = Path(tmp) / "sim_bad_cases.json"
            sim_bad_cases.write_text(json.dumps({"cases": [{
                "id": "ts-bad", "control": "ToggleSwitch", "expected_states": 999,
            }]}), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                ref_run.run_reference("unused-exe", Path(tmp) / "sim_bad_out", cases_path=sim_bad_cases, pkg_manifest_path=sim_pkg_path)

            # 6. Nonexistent --nuget-pkg path must fail explicitly.
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_package(ROOT, nuget_pkg=Path(tmp) / "nonexistent")

            # 7. Synthetic live DLL + generic.xaml + WinUI checkout verification runs unconditionally on every host.
            syn_commit = "b" * 40
            syn_nuget = Path(tmp) / "syn_nuget"
            (syn_nuget / "runtimes-framework/win-x64/native").mkdir(parents=True)
            (syn_nuget / "lib/native/Microsoft.UI/Themes").mkdir(parents=True)
            (syn_nuget / "runtimes-framework/win-x64/native/Microsoft.ui.xaml.dll").write_bytes(
                f"FileVersion\x003.1.8.2608 (syn-{syn_commit})\x00".encode("utf-16-le")
            )
            control_targets = ("ContentControl", "ContentDialog", "MenuFlyoutItem", "ToggleMenuFlyoutItem",
                               "MenuFlyoutSubItem", "SplitMenuFlyoutItem", "MenuFlyoutSeparator",
                               "MenuFlyoutPresenter", "RadioMenuFlyoutItem")
            control_styles = "".join(
                f'<Style x:Key="Default{target}Style" TargetType="{target}"><Setter Property="Template">'
                '<Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                for target in control_targets
            )
            syn_gx_xml = (
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" '
                'xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">'
                '<Style x:Key="DefaultButtonStyle" TargetType="Button"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="PkgOnlyStyle" TargetType="ToggleSwitch"><Setter Property="Template"><Setter.Value><ControlTemplate><Border/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="DefaultTextBoxStyle" TargetType="TextBox"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="DefaultListViewStyle" TargetType="ListView"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="DefaultListViewItemStyle" TargetType="ListViewItem"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="DefaultThumbStyle" TargetType="Thumb"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="DefaultToolTipStyle" TargetType="ToolTip"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="DefaultTitleBarStyle" TargetType="TitleBar"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                + control_styles + '</ResourceDictionary>'
            )
            syn_gx = syn_nuget / "lib/native/Microsoft.UI/Themes/generic.xaml"
            syn_gx.write_text(syn_gx_xml, encoding="utf-8")
            syn_winui = Path(tmp) / "syn_winui"
            (syn_winui / "dxaml/xcp/dxaml/themes").mkdir(parents=True)
            (syn_winui / "LICENSE").write_text("MIT\n", encoding="utf-8")
            (syn_winui / "dxaml/xcp/dxaml/themes/generic.xaml").write_text(
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" '
                'xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">'
                '<Style x:Key="DefaultButtonStyle" TargetType="Button"><Setter Property="Template"><Setter.Value><ControlTemplate><Border/></ControlTemplate></Setter.Value></Setter></Style>'
                '<Style x:Key="PinOnlyStyle" TargetType="Button"><Setter Property="Template"><Setter.Value><ControlTemplate><Grid/></ControlTemplate></Setter.Value></Setter></Style>'
                '</ResourceDictionary>',
                encoding="utf-8",
            )
            syn_pkg = json.loads(json.dumps(orig_pkg))
            syn_pkg["package_source_commit"] = syn_commit
            syn_pkg["generic_xaml_sha256"] = hashlib.sha256(syn_gx.read_bytes()).hexdigest()
            syn_pkg["template_diffs"] = {
                "changed": ["DefaultButtonStyle"],
                "pin_only": ["PinOnlyStyle"],
                "package_only": sorted(["DefaultListViewItemStyle", "DefaultListViewStyle", "DefaultTextBoxStyle",
                                        "DefaultThumbStyle", "DefaultTitleBarStyle", "DefaultToolTipStyle", "PkgOnlyStyle",
                                        *(f"Default{target}Style" for target in control_targets)]),
            }
            syn_pkg["provenance_sha256"] = check_pkg.compute_provenance_sha256(syn_pkg)
            pkg_file.write_text(json.dumps(syn_pkg), encoding="utf-8")
            syn_info = check_pkg.verify_package(fake, winui_checkout=syn_winui, nuget_pkg=syn_nuget, require_live=True)
            self.assertTrue(syn_info["checked_live"])

            bad_commit = {**syn_pkg, "package_source_commit": "c" * 40}
            bad_commit["provenance_sha256"] = check_pkg.compute_provenance_sha256(bad_commit)
            pkg_file.write_text(json.dumps(bad_commit), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_package(fake, winui_checkout=syn_winui, nuget_pkg=syn_nuget, require_live=True)

            bad_diff = json.loads(json.dumps(syn_pkg))
            bad_diff["template_diffs"]["changed"] = []
            bad_diff["provenance_sha256"] = check_pkg.compute_provenance_sha256(bad_diff)
            pkg_file.write_text(json.dumps(bad_diff), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_package(fake, winui_checkout=syn_winui, nuget_pkg=syn_nuget, require_live=True)

    def test_package_matches_compiled_winui_control_names(self):
        _, check_pkg = self._ref_modules()
        tpl = ROOT / "ui/template_data.c"
        compiled = check_pkg.parse_compiled_templates(tpl)
        self.assertEqual(compiled["DefaultTitleBarStyle"]["target"], "controls:TitleBar")
        targets = {entry["target"].removeprefix("controls:") for entry in compiled.values()}
        package = {"missing_controls": []}
        check_pkg.verify_missing_controls(package, tpl, pkg_target_types=targets)
        with self.assertRaisesRegex(check_pkg.PackageDrift, "TitleBar.*absent"):
            check_pkg.verify_missing_controls(package, tpl, pkg_target_types=targets - {"TitleBar"})

    def test_package_provenance_live_dll_and_template_diffs(self):
        _, check_pkg = self._ref_modules()
        info = check_pkg.verify_package(ROOT, require_live=True)
        self.assertTrue(info["checked_live"])
        self.assertEqual(info["template_diffs"], {"changed": 25, "pin_only": 32, "package_only": 73})
        with tempfile.TemporaryDirectory() as tmp:
            fake = Path(tmp) / "repo"
            for rel in ("reference/package.json", "reference/Reference.csproj", "reference/packages.lock.json",
                        "tools/winui/pin.json", "ui/template_data.c", "ui/theme_data.c",
                        "reference/templates/WrapPanel.xaml", "reference/templates/UniformGrid.xaml",
                        "reference/templates/DataGrid.xaml", "reference/templates/DockPanel.xaml"):
                dst = fake / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / rel, dst)
            pkg_file = fake / "reference/package.json"
            orig_pkg = json.loads(pkg_file.read_text(encoding="utf-8"))
            for bucket in ("changed", "pin_only", "package_only"):
                bad = json.loads(json.dumps(orig_pkg))
                bad["template_diffs"][bucket] = bad["template_diffs"][bucket][:-1]
                bad["provenance_sha256"] = check_pkg.compute_provenance_sha256(bad)
                pkg_file.write_text(json.dumps(bad), encoding="utf-8")
                with self.assertRaises(check_pkg.PackageDrift):
                    check_pkg.verify_package(fake, require_live=True)
            bad_commit = {**orig_pkg, "package_source_commit": "a" * 40}
            bad_commit["provenance_sha256"] = check_pkg.compute_provenance_sha256(bad_commit)
            pkg_file.write_text(json.dumps(bad_commit), encoding="utf-8")
            with self.assertRaises(check_pkg.PackageDrift):
                check_pkg.verify_package(fake, require_live=True)

    def test_layout_automation_scale_rtl_and_script_dumps(self):
        ref_run, _ = self._ref_modules()
        folder = ROOT / "tests/reference"
        manifest, frames = ref_run.read_reference_snapshot(folder)
        # Every stored case (including compiled-template fallbacks) must include structured layout and automation dumps.
        for c in manifest["cases"]:
            self.assertIsInstance(c.get("layout"), dict)
            self.assertIsInstance(c["layout"].get("Rect"), dict)
            self.assertIsInstance(c["layout"].get("Children"), list)
            self.assertIsInstance(c.get("automation"), dict)
            self.assertTrue(isinstance(c["automation"].get("ControlType"), str) and c["automation"]["ControlType"])
            self.assertIsInstance(c["automation"].get("Rect"), dict)
            self.assertIsInstance(c["automation"].get("IsEnabled"), bool)
        by_id = {c["id"]: c for c in manifest["cases"]}

        # 1. Button layout + automation dumps have frame-relative coords, Invoke pattern, and correct hierarchy.
        btn = by_id["button-Normal-Dark"]
        layout = btn["layout"]
        self.assertEqual(layout["Type"], "Grid")
        self.assertEqual((layout["Rect"]["X"], layout["Rect"]["Y"], layout["Rect"]["Width"], layout["Rect"]["Height"]), (0, 0, 160, 64))
        btn_node = layout["Children"][0]
        self.assertEqual(btn_node["Type"], "Button")
        self.assertEqual(btn_node["Name"], "TargetButton")
        self.assertEqual((btn_node["Rect"]["X"], btn_node["Rect"]["Y"], btn_node["Rect"]["Width"], btn_node["Rect"]["Height"]), (20, 16, 120, 32))
        auto = btn["automation"]
        self.assertEqual(auto["ControlType"], "Button")
        self.assertTrue(auto["IsEnabled"])
        self.assertFalse(auto["HasKeyboardFocus"])
        self.assertIn("Invoke", auto["Patterns"])
        self.assertEqual((auto["Rect"]["X"], auto["Rect"]["Y"], auto["Rect"]["Width"], auto["Rect"]["Height"]), (20, 16, 120, 32))

        # 2. Visually forced Disabled vs actually disabled (IsEnabled=false).
        self.assertTrue(by_id["button-Disabled-Dark"]["automation"]["IsEnabled"])
        self.assertFalse(by_id["button-ReallyDisabled-Dark"]["automation"]["IsEnabled"])

        # 3. Scaled captures at 150%, 200%, 300% (both Dark and Light) pass crispness/anti-stairstep checks, while bilinear & nearest fail.
        s100_dark = frames["button-Normal-Dark.bgra"]
        s100_light = frames["button-Normal-Light.bgra"]
        for cid, theme, base100, scale, w, h in [
            ("button-Normal-Dark-s150", "Dark", s100_dark, 1.5, 240, 96),
            ("button-Normal-Dark-s200", "Dark", s100_dark, 2.0, 320, 128),
            ("button-Normal-Dark-s300", "Dark", s100_dark, 3.0, 480, 192),
            ("button-Normal-Light-s150", "Light", s100_light, 1.5, 240, 96),
            ("button-Normal-Light-s200", "Light", s100_light, 2.0, 320, 128),
            ("button-Normal-Light-s300", "Light", s100_light, 3.0, 480, 192),
        ]:
            case = by_id[cid]
            self.assertEqual((case["theme"], case["scale"], case["width"], case["height"]), (theme, scale, w, h))
            self.assertIn(case["scale_mode"], ("viewbox-vector", "native-dpi"))
            ar = case["automation"]["Rect"]
            self.assertEqual((ar["X"], ar["Y"], ar["Width"], ar["Height"]), (20, 16, 120, 32))
            real = frames[case["file"]]
            check_scaled_control_capture(case, real)
            with self.assertRaises(ValueError):
                check_scaled_control_capture(case, bilinear_upscale(base100, 160, 64, w, h))
            with self.assertRaises(ValueError):
                check_scaled_control_capture(case, nearest_upscale(base100, 160, 64, w, h))

        # 4. RTL capture mirrors HorizontalAlignment=Left to the right edge of the 160px frame.
        rtl_case = by_id["button-Normal-Dark-RTL"]
        self.assertEqual(rtl_case["flow_direction"], "RightToLeft")
        rtl_px = frames[rtl_case["file"]]
        xs = [x for x in range(160) if any(rtl_px[(32 * 160 + x) * 4 + k] != 32 for k in range(3))]
        self.assertEqual((min(xs), max(xs)), (40, 159))

        # 5. Scripted button log covers pointer, keyboard, and touch with real routed events and focus.
        slog = by_id["button-Script-Dark"]["script_log"]
        validate_script_log(slog)
        # Dropping any modality must fail.
        for drop_ev in ("Mouse", "KeyDown:", "Touch"):
            filtered = {
                **slog,
                "Events": [e for e in slog["Events"] if drop_ev not in e.get("PointerType", "") and drop_ev not in e.get("Event", "")],
            }
            with self.assertRaises(ValueError):
                validate_script_log(filtered)

        # Stripping PointerReleased or emptying Events must fail BOTH validate_script_log AND production store validation.
        no_rel = {**slog, "Events": [e for e in slog["Events"] if e.get("Event") != "PointerReleased"]}
        with self.assertRaises(ValueError):
            validate_script_log(no_rel)
        expected_specs = ref_run.load_case_specs(ref_run.CASES_DIR)
        for bad_label, bad_events in (("missing-release", no_rel["Events"]), ("empty-events", [])):
            with tempfile.TemporaryDirectory() as tmp_store_root:
                tmp_store = Path(tmp_store_root) / "reference"
                shutil.copytree(folder, tmp_store)
                idx = json.loads((tmp_store / "cases.json").read_text(encoding="utf-8"))
                for item in idx["cases"]:
                    if item.get("id") == "button-Script-Dark":
                        item["script_log"]["Events"] = bad_events
                (tmp_store / "cases.json").write_text(json.dumps(idx, indent=2), encoding="utf-8")
                with self.assertRaises(ValueError, msg=f"production store validator must reject {bad_label}"):
                    ref_run._validate_store_dir_unlocked(tmp_store, expected_specs)
        # Shift+Delete counts as a same-script cut in Python's script validator (matching Script.cs).
        ref_run._check_no_clipboard_paste("sd-case", [
            {"action": "key_press", "key": "Delete", "modifiers": ["Shift"]},
            {"action": "key_press", "key": "V", "modifiers": ["Control"]},
        ])
        # Unindexed .bgra in a marked raw capture output directory OR its .out.backup must be refused and survive byte-for-byte.
        with tempfile.TemporaryDirectory() as tmp_raw:
            raw_out = Path(tmp_raw) / "out"
            raw_src = Path(tmp_raw) / "src"
            raw_out.mkdir()
            raw_src.mkdir()
            (raw_out / ref_run.OUT_MARKER).write_text("impossible-sdk-reference-output\n", encoding="utf-8")
            (raw_out / "cases.json").write_text(json.dumps({"cases": [{"id": "a", "file": "a.bgra"}]}), encoding="utf-8")
            (raw_out / "a.bgra").write_bytes(b"\x01\x02\x03\x04")
            keep_bytes = b"KEEP_ME_UNINDEXED_RAW_FRAME_BYTES"
            (raw_out / "keep_me.bgra").write_bytes(keep_bytes)
            (raw_src / "cases.json").write_text(json.dumps({"cases": []}), encoding="utf-8")
            with self.assertRaises(ValueError):
                ref_run._ensure_safe_capture_dir(raw_out)
            with self.assertRaises(ValueError):
                ref_run._publish_capture_output(raw_src, raw_out)
            self.assertEqual((raw_out / "keep_me.bgra").read_bytes(), keep_bytes)
            # Same ownership rule applies to a leftover .out.backup sibling alongside raw_out.
            (raw_out / "keep_me.bgra").unlink()
            raw_bak = Path(tmp_raw) / ".out.backup"
            raw_bak.mkdir()
            (raw_bak / ref_run.OUT_MARKER).write_text("impossible-sdk-reference-output\n", encoding="utf-8")
            (raw_bak / "cases.json").write_text(json.dumps({"cases": [{"id": "a", "file": "a.bgra"}]}), encoding="utf-8")
            (raw_bak / "a.bgra").write_bytes(b"\x01\x02\x03\x04")
            bak_keep_bytes = b"KEEP_ME_IN_BACKUP_RAW_FRAME_BYTES"
            (raw_bak / "keep_bak.bgra").write_bytes(bak_keep_bytes)
            with self.assertRaises(ValueError):
                ref_run._ensure_safe_capture_dir(raw_out)
            with self.assertRaises(ValueError):
                ref_run._publish_capture_output(raw_src, raw_out)
            self.assertEqual((raw_bak / "keep_bak.bgra").read_bytes(), bak_keep_bytes)

    def test_rectangle_masking_for_text_and_icon_at_fractional_scale(self):
        ref_run, _ = self._ref_modules()
        folder = ROOT / "tests/reference"
        manifest, frames = ref_run.read_reference_snapshot(folder, filenames=["button-Icon-Dark-s150.bgra"])
        icon_case = next(c for c in manifest["cases"] if c["id"] == "button-Icon-Dark-s150")
        real = frames[icon_case["file"]]
        w, h, scale = icon_case["width"], icon_case["height"], float(icon_case["scale"])
        ref_rects = extract_mask_rects(icon_case["layout"])
        self.assertEqual(len(ref_rects), 1)
        # Candidate geometry is computed independently from the case spec (12x12 icon centered in 160x64 frame: x=74, y=26),
        # never copied from ref_rects, so a Dump.cs coordinate regression fails immediately.
        independent_icon = ("SdkIcon", 74.0, 26.0, 12.0, 12.0)
        independent_text = ("LabelText", 30.0, 24.0, 30.0, 14.0)
        ref_both = [*ref_rects, independent_text]
        cand_both = [independent_icon, independent_text]

        # Mutating pixels strictly inside the independently specified icon AND text rects must pass.
        mut = bytearray(real)
        for _, rx, ry, rw, rh in cand_both:
            px, py = round((rx + rw * 0.5) * scale), round((ry + rh * 0.5) * scale)
            mut[(py * w + px) * 4:(py * w + px) * 4 + 3] = bytes([255, 0, 255])
        compare_frames_with_layout_mask(
            bytes(mut), real, w, h, scale, cand_both, ref_both, limit=0,
            test_name="test_rectangle_masking_for_text_and_icon_at_fractional_scale",
            case_name="masked-button-s15",
        )

        # Moving a candidate rectangle by 1 device pixel at EVERY required scale (100%, 150%, 200%, 300%),
        # including half-pixel origins where ties-to-even rounding would otherwise collide (1.5 -> 2.5), must fail.
        for req_scale in (1.0, 1.5, 2.0, 3.0):
            one_px_dip = 1.0 / req_scale
            buf_s = bytes(round(60 * req_scale) * round(40 * req_scale) * 4)
            for base_x in (10.0, 1.5 / req_scale):
                ref_s = [("Lbl", base_x, 10.0, 2.0 / req_scale, 10.0)]
                cand_s_moved = [("Lbl", base_x + one_px_dip, 10.0, 2.0 / req_scale, 10.0)]
                with self.assertRaises(ValueError, msg=f"1-device-pixel move must fail at scale={req_scale} base_x={base_x}"):
                    compare_frames_with_layout_mask(
                        buf_s, buf_s, round(60 * req_scale), round(40 * req_scale), req_scale, cand_s_moved, ref_s, limit=0
                    )

        # Moving a candidate rectangle by 2 DIPs must fail even though its pixels are masked.
        moved = [(independent_icon[0], independent_icon[1] + 2.0, independent_icon[2], independent_icon[3], independent_icon[4]), independent_text]
        with self.assertRaises(ValueError):
            compare_frames_with_layout_mask(bytes(mut), real, w, h, scale, moved, ref_both, limit=0)

        # Missing a masked element must fail.
        with self.assertRaises(ValueError):
            compare_frames_with_layout_mask(bytes(mut), real, w, h, scale, [independent_icon], ref_both, limit=0)

        # Mutating a pixel immediately outside a masked rect must fail.
        outside = bytearray(real)
        out_x = round(independent_icon[1] * scale) - 2
        out_y = round(independent_icon[2] * scale)
        outside[(out_y * w + out_x) * 4] ^= 0x40
        with self.assertRaises(ValueError):
            compare_frames_with_layout_mask(bytes(outside), real, w, h, scale, cand_both, ref_both, limit=0)


class BenchmarkStability(unittest.TestCase):
    def test_drawing_speed_budgets_parity_and_scroll_stability(self):
        from contextlib import redirect_stderr, redirect_stdout
        from io import StringIO
        from itertools import chain, repeat
        from unittest.mock import call, patch
        import bench

        boundary = [13, 13.65, 13, 13] * 5 + [13]
        above = [13, 13.66, 13, 13] * 5 + [13]
        exe = Path(bench.__file__)
        args = ["bench.py", "--check-stability", "--exe", str(exe)]
        for initial, subsequent, expected in ((boundary, boundary, 0), (above, boundary, 0), (above, above, 1)):
            with self.subTest(first=initial[1], retry=subsequent[1]):
                samples = {scene: [13] * 21 for scene in bench.EXPECTED_SCENES}
                samples["fill"] = initial
                readings = chain([samples], repeat({"fill": subsequent}))
                with (patch.object(sys, "argv", args), patch.object(bench.time, "sleep"),
                      patch.object(bench, "run_bench", side_effect=readings) as measure,
                      redirect_stdout(StringIO()) as output, redirect_stderr(StringIO()) as errors):
                    self.assertEqual(bench.main(), expected, errors.getvalue())
                if expected:
                    self.assertIn("FAIL: fill: unstable spread 5.08%", errors.getvalue())
                else:
                    calls = [call(exe, [])]
                    if initial == above:
                        calls.append(call(exe, ["--scene", "fill"], scenes=("fill",)))
                    self.assertEqual(measure.call_args_list, calls)
                    self.assertRegex(output.getvalue(), r"fill\s+13\.000 cyc/px  \(spread 5\.00%\)")

        with (patch.dict(os.environ, COLUMNS="160"),
              patch.object(sys, "argv", ["bench.py", "--check-stability", "--help"]),
              redirect_stdout(StringIO()) as help_text, self.assertRaises(SystemExit) as exit_code):
            bench.main()
        self.assertEqual(exit_code.exception.code, 0)
        self.assertIn("half-to-half drift or the 5th-largest trial deviation from median exceeds 5 percent",
                      help_text.getvalue())


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class Drawing(unittest.TestCase):
    def test_drawing(self):
        self.assertEqual(private_desktop.run([str(BUILD / "ui-tests.exe")], capture_output=True, timeout=60).returncode, 0)

    def test_host_callback_table(self):
        self.assertEqual(private_desktop.run([str(BUILD / "test" / "test-host.exe")], capture_output=True, timeout=60).returncode, 0)

    def test_five_scale_panel_layout_matches_winui_oracle(self):
        sys.path.insert(0, str(ROOT / "tests"))
        import layout_cases
        oracle_path = ROOT / "tests/fixtures/layout_reference.json"
        oracle = json.loads(oracle_path.read_text(encoding="utf-8"))
        proc = private_desktop.run([str(BUILD / "layout-dump.exe")], capture_output=True, text=True, timeout=60)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        actual = json.loads(proc.stdout)

        # Verify every required base case at all 5 scales independently of whichever entries appear in the file.
        for scale in layout_cases.SCALES:
            tag = layout_cases.scale_tag(scale)
            for base_name in layout_cases.REQUIRED_NODES:
                cid = f"{base_name}-{tag}"
                self.assertIn(cid, oracle, f"oracle missing {cid}")
                self.assertIn(cid, actual, f"layout-dump missing {cid}")
                diffs = layout_cases.compare_named_layouts(
                    cid, base_name, oracle[cid]["nodes"], actual[cid]["nodes"], tol=0.05
                )
                self.assertEqual(diffs, [], "\n".join(diffs))

        # Verify fractional plateau rounding actually differs from unrounded coordinates at 100%, 125%, 150%, 300%.
        for tag in ("s100", "s125", "s150", "s300"):
            nodes = actual[f"border-round-{tag}"]["nodes"]
            rx = nodes["RoundedChild"]["Rect"]["X"]
            ux = nodes["UnroundedChild"]["Rect"]["X"] - 60.0
            self.assertNotAlmostEqual(rx, ux, places=2, msg=f"expected rounding difference at {tag}: rounded={rx} unrounded={ux}")

        # Verify stored reference Button (120x32 centered in 160x64) against tests/reference/cases.json button-Normal-Dark.
        ref_manifest = json.loads((ROOT / "tests/reference/cases.json").read_text(encoding="utf-8"))
        ref_btn = next(c for c in ref_manifest["cases"] if c["id"] == "button-Normal-Dark")
        def _find_type(node, typ):
            if node.get("Type") == typ:
                return node
            for ch in node.get("Children", []):
                hit = _find_type(ch, typ)
                if hit is not None:
                    return hit
            return None
        ref_btn_node = _find_type(ref_btn["layout"], "Button")
        self.assertIsNotNone(ref_btn_node, "button-Normal-Dark missing Button node in layout")
        ref_rect = ref_btn_node["Rect"]
        sdk_rect = actual["stored-button-s100"]["nodes"]["StoredButton"]["Rect"]
        for k in ("X", "Y", "Width", "Height"):
            self.assertAlmostEqual(sdk_rect[k], ref_rect[k], places=2, msg=f"stored button {k}: sdk={sdk_rect[k]} ref={ref_rect[k]}")

        # Verify compiled StackPanel XAML template end-to-end: compile real XAML via tools/winui/templates.py,
        # build and execute a freestanding C harness linked against libImpossibleUI.a, and assert child layout.
        sys.path.insert(0, str(ROOT / "tools/winui"))
        import templates as tpl_mod
        xaml = (
            '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
            ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">'
            '<ControlTemplate TargetType="ContentControl">'
            '<StackPanel Orientation="Horizontal" Spacing="8">'
            '<Border x:Name="TplA" Width="20" Height="10"/>'
            '<Border x:Name="TplB" Width="30" Height="10"/>'
            '</StackPanel>'
            '</ControlTemplate>'
            '</ResourceDictionary>'
        )
        doc = tpl_mod.parse_xaml(xaml, "stack_test.xaml")
        comp = tpl_mod.Compiler(res_dict={}, brushes={}, values={})
        comp.compile_control_template(doc.children[0], key="StackTestTpl", target_type="ContentControl", style_setters=(0, 0), enum_id="IM_TEMPLATE_STACK_TEST")
        tpl_mod.verify_fully_consumed(doc.children[0])
        emitted = tpl_mod.emit(comp)
        h_text, c_text = emitted["template_data.h"], emitted["template_data.c"]
        self.assertIn("IM_ELEM_STACK_PANEL", c_text)
        self.assertIn('"Horizontal"', c_text)
        self.assertIn('"Spacing"', c_text)
        cc = None
        for comp_cmake in sorted((BUILD / "CMakeFiles").glob("*/CMakeCCompiler.cmake")):
            for line in comp_cmake.read_text(encoding="utf-8", errors="ignore").splitlines():
                if line.startswith('set(CMAKE_C_COMPILER "') and line.endswith('")'):
                    cand = line[len('set(CMAKE_C_COMPILER "'):-2]
                    if Path(cand).is_file():
                        cc = cand
                        break
            if cc:
                break
        if cc is None and (BUILD / "CMakeCache.txt").is_file():
            for line in (BUILD / "CMakeCache.txt").read_text(encoding="utf-8", errors="ignore").splitlines():
                if line.startswith("CMAKE_C_COMPILER:FILEPATH="):
                    cand = line.split("=", 1)[1].strip()
                    if Path(cand).is_file():
                        cc = cand
                        break
        if cc is None:
            for cand in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}"):
                if cand.is_file():
                    cc = str(cand)
                    break
        self.assertIsNotNone(cc, f"C compiler not found in {BUILD}")
        with tempfile.TemporaryDirectory() as tmp:
            tp = Path(tmp)
            (tp / "tpl_stack.h").write_text(h_text, encoding="utf-8")
            (tp / "tpl_stack.c").write_text(
                c_text.replace("const im_template im_templates[IM_TEMPLATE_COUNT]", "static const im_template test_templates[]")
                      .replace("const im_template_setter im_template_setters[]", "static const im_template_setter test_setters[]")
                      .replace("const im_template_element im_template_elements[]", "static const im_template_element test_elements[]")
                      .replace("const im_template_prop im_template_props[]", "static const im_template_prop test_props[]")
                      .replace("const im_template_group im_template_groups[]", "static const im_template_group test_groups[]")
                      .replace("const im_template_state im_template_states[]", "static const im_template_state test_states[]")
                      .replace("const im_template_transition im_template_transitions[]", "static const im_template_transition test_transitions[]")
                      .replace("const im_template_anim im_template_anims[]", "static const im_template_anim test_anims[]")
                      .replace("const im_template_keyframe im_template_keyframes[]", "static const im_template_keyframe test_keyframes[]"),
                encoding="utf-8",
            )
            (tp / "main.c").write_text(
                '#include <stdint.h>\n#include <stddef.h>\n#include "tree.h"\n#include "layout.h"\n'
                '#include "tpl_stack.c"\n'
                'static uint8_t mem[65536]; static size_t used = 0;\n'
                'static void *al(void *c, size_t n){(void)c; n=(n+7u)&~7u; if(used+n>sizeof(mem))return NULL; void *p=&mem[used]; used+=n; return p;}\n'
                'static void *rl(void *c, void *p, size_t o, size_t n){void *q=al(c,n); if(!q)return NULL; if(p){for(size_t i=0;i<(o<n?o:n);i++)((uint8_t*)q)[i]=((uint8_t*)p)[i];} return q;}\n'
                'static void fr(void *c, void *p, size_t n){(void)c;(void)p;(void)n;}\n'
                'int main(void){\n'
                '  im_tree t; im_palette pal={IM_DARK,{0}}; im_allocator a={al,rl,fr,NULL};\n'
                '  if(!im_tree_init(&t,a)) return 1;\n'
                '  im_node *r=im_tree_instantiate_custom_template(&t,&pal,&test_templates[0],test_setters,test_elements,test_props,"H");\n'
                '  if(!r) return 2;\n'
                '  t.root=r; im_layout_run(&t,r,100*IM_ONE,40*IM_ONE,IM_ONE);\n'
                '  im_node *b=im_tree_find_by_name(r,"TplB");\n'
                '  if(!b || b->absolute_rect.left!=28*IM_ONE || (b->absolute_rect.right-b->absolute_rect.left)!=30*IM_ONE) return 3;\n'
                '  im_tree_destroy(&t); return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            exe = tp / "stack_tpl_test.exe"
            comp_res = subprocess.run(
                [cc, "-std=gnu23", "-I", str(ROOT / "ui"), str(tp / "main.c"),
                 str(ROOT / "ui/tree.c"), str(ROOT / "ui/layout.c"), str(ROOT / "ui/panels.c"),
                 str(ROOT / "ui/transform.c"), str(ROOT / "ui/theme.c"),
                 str(ROOT / "ui/theme_data.c"), str(ROOT / "ui/template_data.c"),
                 str(ROOT / "ui/icon.c"), str(ROOT / "ui/icon_data.c"),
                 str(ROOT / "ui/path.c"), str(ROOT / "ui/draw.c"),
                 str(ROOT / "ui/layer.c"), str(ROOT / "ui/clip.c"),
                 "-o", str(exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp_res.returncode, 0, f"compile failed: {comp_res.stderr}")
            res = private_desktop.run([str(exe)], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, f"compiled StackPanel template failed rc={res.returncode}")

    def test_rounded_clips_and_group_opacity_100_to_300(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import run as ref_run
        raw = private_desktop.run([str(BUILD / "test" / "control-shots.exe"), "--clip-shots"], stdin=subprocess.DEVNULL, capture_output=True, check=True, timeout=60).stdout
        scales = [(1.0, 64), (1.5, 96), (2.0, 128), (3.0, 192)]
        off = 0
        clipped_probes = {}
        for sc, dim in scales:
            nbytes = dim * dim * 4
            clipped_probes[sc] = raw[off:off + nbytes]
            off += nbytes
        scenes = {}
        for sc, dim in scales:
            nbytes = dim * dim * 4
            scenes[sc] = raw[off:off + nbytes]
            off += nbytes
        winui_scenes = {}
        for sc, dim in scales:
            nbytes = dim * dim * 4
            winui_scenes[sc] = raw[off:off + nbytes]
            off += nbytes
        self.assertEqual(off, len(raw))

        # 1. Rounded clip of oversized white fill matches committed WinUI probe-r8 at 100%, 150%, 200% (within probe limit 40).
        _, ref_frames = ref_run.read_reference_snapshot(
            ROOT / "tests/reference", filenames=["probe-r8-s1.bgra", "probe-r8-s15.bgra", "probe-r8-s2.bgra"]
        )
        failures = []
        for sc, fname, dim in ((1.0, "probe-r8-s1.bgra", 64), (1.5, "probe-r8-s15.bgra", 96), (2.0, "probe-r8-s2.bgra", 128)):
            mine = clipped_probes[sc]
            real = ref_frames[fname]
            self.assertEqual(len(mine), len(real))
            worst = 0
            for idx in range(0, len(mine), 4):
                for c in range(3):
                    d = abs(mine[idx + c] - real[idx + c])
                    if d > worst:
                        worst = d
            dump_visual_case(
                "test_rounded_clips_and_group_opacity_100_to_300",
                f"probe-r8-s{str(sc).replace('.', '_')}",
                mine,
                real,
                dim,
                dim,
                passed=(worst <= 40),
                detail=f"worst={worst} limit=40 scale={sc}",
                limit=40,
            )
            if worst > 40:
                failures.append(f"rounded clip at scale {sc} exceeded probe limit: worst={worst} > 40")
        # At 300% (192x192): outside clip (0,0) and rounded corner (24,24) are black, center (96,96) is white, symmetric.
        p300 = clipped_probes[3.0]
        if p300[0:3] != bytes([0, 0, 0]):
            failures.append(f"300% outside clip (0,0) expected (0,0,0), got {tuple(p300[0:3])}")
        if p300[(24 * 192 + 24) * 4:(24 * 192 + 24) * 4 + 3] != bytes([0, 0, 0]):
            failures.append("300% rounded corner (24,24) was not clipped to black")
        if p300[(96 * 192 + 96) * 4:(96 * 192 + 96) * 4 + 3] != bytes([255, 255, 255]):
            failures.append("300% center (96,96) was not white")

        # 2. Clip + group-opacity scene at all 4 scales (100%, 150%, 200%, 300%):
        #    outside clip stays #202020; overlap pixel (32*sc, 32*sc) is pure blue at 0.5 over #183048 (zero red bleed-through!).
        for sc, dim in scales:
            buf = scenes[sc]
            if buf[0:3] != bytes([0x20, 0x20, 0x20]):
                failures.append(f"outside clip changed at {sc}: got {tuple(buf[0:3])}")
            cx, cy = int(round(32 * sc)), int(round(32 * sc))
            b, g, r = buf[(cy * dim + cx) * 4:(cy * dim + cx) * 4 + 3]
            # Expected: 0x00183048 blended with blue (0,0,255) at alpha=128 -> R=(0x18*127+127)//255=12, G=(0x30*127+127)//255=24, B=128+(0x48*127+127)//255=164.
            if (r, g, b) != (12, 24, 164):
                failures.append(f"group opacity overlap wrong at scale {sc}: RGB=({r},{g},{b})")
        if failures:
            self.fail("; ".join(failures))
    def test_manifest_validation_catches_faults(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import run as ref_run
        folder = ROOT / "tests/reference"
        manifest, frames = ref_run.read_reference_snapshot(folder, filenames=["probe-r4-s1.bgra"])
        validate_manifest(manifest)

        # Removing one probe must fail.
        dropped = {**manifest, "cases": [c for c in manifest["cases"] if c.get("name") != "probe-r8-s15"]}
        with self.assertRaises(ValueError):
            validate_manifest(dropped)

        # Relabelling a 100% capture (64x64) as 150% (scale=1.5) must fail.
        relabelled_cases = [dict(c) for c in manifest["cases"]]
        for c in relabelled_cases:
            if c.get("name") == "probe-r4-s15":
                c["width"] = 64
                c["height"] = 64
        with self.assertRaises(ValueError):
            validate_manifest({**manifest, "cases": relabelled_cases})

        # Duplicating a case or pointing two cases to the same reference file must fail.
        duped = {**manifest, "cases": [*manifest["cases"], manifest["cases"][-1]]}
        with self.assertRaises(ValueError):
            validate_manifest(duped)
        shared_file = [dict(c) for c in manifest["cases"]]
        for c in shared_file:
            if c.get("control") == "button" and c.get("state") == "Disabled" and c.get("theme") == "Light":
                c["file"] = "button-Pressed-Light.bgra"
        with self.assertRaises(ValueError):
            validate_manifest({**manifest, "cases": shared_file})

        # Missing or malformed accent shade must fail.
        missing_accent = {**manifest, "accents": {k: v for k, v in manifest["accents"].items() if k != "AccentDark1"}}
        with self.assertRaises(ValueError):
            validate_manifest(missing_accent)
        bad_accent = {**manifest, "accents": {**manifest["accents"], "Accent": "ZZZZZZZZ"}}
        with self.assertRaises(ValueError):
            validate_manifest(bad_accent)

        # Upscaling a 100% probe to 96x96 and labelling it as 150% must fail crispness check.
        r4_s1 = frames["probe-r4-s1.bgra"]
        r4_s15_case = next(c for c in manifest["cases"] if c.get("name") == "probe-r4-s15")
        upscaled = bilinear_upscale(r4_s1, 64, 64, 96, 96)
        with self.assertRaises(ValueError):
            check_probe_crispness(r4_s15_case, upscaled)

    def test_control_shots_honours_accent_palette_and_rejects_malformed(self):
        custom = ["FF11AA22", "FF22BB33", "FF33CC44", "FF44DD55", "FF556677", "FF667788", "FF778899"]
        ours = private_desktop.run([str(BUILD / "test" / "control-shots.exe"), *custom], capture_output=True, timeout=60, check=True).stdout
        # Case 4 is accent Normal Dark (uses AccentLight2 = 0xFF33CC44); center pixel (80, 32).
        dark_offset = 4 * 160 * 64 * 4 + (32 * 160 + 80) * 4
        self.assertEqual((ours[dark_offset + 2], ours[dark_offset + 1], ours[dark_offset]), (0x33, 0xCC, 0x44))
        # Case 12 is accent Normal Light (uses AccentDark1 = 0xFF556677); center pixel (80, 32).
        light_offset = 12 * 160 * 64 * 4 + (32 * 160 + 80) * 4
        self.assertEqual((ours[light_offset + 2], ours[light_offset + 1], ours[light_offset]), (0x55, 0x66, 0x77))
        # Malformed accent argument must be refused with non-zero exit code.
        bad = private_desktop.run([str(BUILD / "test" / "control-shots.exe"), "NOTHEX"], capture_output=True, timeout=60)
        self.assertNotEqual(bad.returncode, 0)

    def test_buttons_match_real_winui(self):
        """Straight edges and fills may differ by rounding only; corners and probes have verified limits."""
        sys.path.insert(0, str(ROOT / "reference"))
        import run as ref_run
        folder = ROOT / "tests/reference"
        manifest, frames = ref_run.read_reference_snapshot(folder)
        accent_args = validate_manifest(manifest)
        cases = select_legacy_cases(manifest)
        ours = private_desktop.run([str(BUILD / "test" / "control-shots.exe"), *accent_args], capture_output=True, timeout=60, check=True).stdout
        expected_bytes = sum(c["width"] * c["height"] * 4 for c in cases)
        self.assertEqual(len(ours), expected_bytes)
        offset = 0
        failures = []
        for case in cases:
            w, h = case["width"], case["height"]
            size = w * h * 4
            mine = ours[offset:offset + size]
            offset += size
            real = frames[case["file"]]
            self.assertEqual(len(real), size, case["file"])
            if case["control"] == "probe":
                crisp_err = ""
                try:
                    check_probe_crispness(case, real)
                except (AssertionError, ValueError) as exc:
                    crisp_err = str(exc)
                worst = 0
                for p in range(w * h):
                    off = max(abs(mine[p * 4 + k] - real[p * 4 + k]) for k in range(3))
                    if off > worst:
                        worst = off
                case_ok = (worst <= PROBE_LIMIT) and not crisp_err
                detail = f"worst={worst} limit={PROBE_LIMIT}"
                if crisp_err:
                    detail += f" crispness={crisp_err}"
                dump_visual_case(
                    "test_buttons_match_real_winui",
                    case.get("id") or case["name"],
                    mine,
                    real,
                    w,
                    h,
                    passed=case_ok,
                    detail=detail,
                    limit=PROBE_LIMIT,
                )
                if crisp_err:
                    failures.append(f"{case['name']}: {crisp_err}")
                if worst > PROBE_LIMIT:
                    failures.append(f"{case['name']}: worst={worst} > {PROBE_LIMIT}")
            else:
                edge = corner = 0
                for p in range(w * h):
                    x, y = p % w, p // w
                    off = max(abs(mine[p * 4 + k] - real[p * 4 + k]) for k in range(3))
                    if (x < 25 or x >= 135) and (y < 21 or y >= 43):
                        corner = max(corner, off)
                    else:
                        edge = max(edge, off)
                name = f"{case['control']} {case['state']} {case['theme']}"
                if case["control"] == "accent":
                    limit = ACCENT_CORNER_LIMIT
                else:
                    limit = STANDARD_DARK_CORNER_LIMIT if case["theme"] == "Dark" else STANDARD_LIGHT_CORNER_LIMIT
                dump_visual_case(
                    "test_buttons_match_real_winui",
                    case.get("id") or name,
                    mine,
                    real,
                    w,
                    h,
                    passed=(edge <= EDGE_LIMIT and corner <= limit),
                    detail=f"edge={edge}/{EDGE_LIMIT} corner={corner}/{limit}",
                    limit=EDGE_LIMIT,
                    pixel_limit_fn=lambda x, y, cl=limit: cl if ((x < 25 or x >= 135) and (y < 21 or y >= 43)) else EDGE_LIMIT,
                )
                if edge > EDGE_LIMIT:
                    failures.append(f"{name}: edge={edge} > {EDGE_LIMIT}")
                if corner > limit:
                    failures.append(f"{name}: corner={corner} > {limit}")
        if failures:
            self.fail("; ".join(failures))

    def _measure_stored_icon_rect(self):
        """Query SDK im_layout_run for the independent candidate icon rectangle in button-Icon-Dark-s150."""
        import struct
        raw = private_desktop.run(
            [str(BUILD / "test" / "control-shots.exe"), "--stored-icon-rect"],
            capture_output=True, timeout=60, check=True,
        ).stdout
        self.assertEqual(len(raw), 16, "expected 4 int32 16.16 values from --stored-icon-rect")
        lx, ly, lw, lh = struct.unpack("<4i", raw)
        return [("SdkIcon", lx / 65536.0, ly / 65536.0, lw / 65536.0, lh / 65536.0)]

    @staticmethod
    def _spec_to_control_file_kv(spec, w, h, accent_args, font_kv):
        """Authoritative spec-to-renderer conversion used by both stored comparisons and dispatch tests."""
        props = spec.get("properties") or {}
        scale = float(spec.get("scale") or 1.0)
        ctrl_kind = "Popup" if spec.get("case_group") == "popup" else spec["control"]
        kv = [
            f"kind={ctrl_kind}",
            f"theme={spec.get('theme', 'Dark')}",
            f"scale_pct={int(round(scale * 100))}",
            f"flow={spec.get('flow_direction', 'LeftToRight')}",
            f"state={spec.get('state') or 'Normal'}",
            f"frame_w={w}",
            f"frame_h={h}",
            f"ctrl_w={int(props.get('Width', 120))}",
            f"ctrl_h={int(props.get('Height', 32))}",
            f"halign={props.get('HorizontalAlignment', 'Center')}",
            f"is_on={1 if props.get('IsOn') else 0}",
            f"is_checked={1 if props.get('IsChecked') else 0}",
            f"shadow_elevation={int(props.get('TranslationZ', 32))}",
            f"accents={','.join(accent_args)}",
        ]
        def _esc(val):
            return str(val).replace("\\", "\\\\").replace("\r", "\\r").replace("\n", "\\n")

        if ctrl_kind == "ContentDialog":
            kv.append(f"title={_esc(props.get('Title', ''))}")
            kv.append(f"dialog_name={_esc(props.get('Name', ''))}")
            kv.append(f"dialog_full={int(props['FullSizeDesired'])}")
            kv.append(f"dialog_secondary={int(props.get('IsSecondaryButtonEnabled', True))}")
            kv.append("dialog_default=" + str(("None", "Primary", "Secondary", "Close").index(props["DefaultButton"])))
            for name in ("Primary", "Secondary", "Close"):
                kv.append("item=" + _esc(props.get(name + "ButtonText", "")))
            for step in spec.get("script", []):
                vk = {"Tab": 9, "Enter": 13, "Escape": 27, "Space": 32, "Left": 37, "Right": 39}[step["key"]]
                flags = {"key": 0, "cancel-click": 512, "cancel-closing": 1024}[step["action"]]
                if step.get("modifiers") == ["Shift"]:
                    flags |= 256
                kv.append(f"dialog_step={vk | flags}")
        if ctrl_kind == "MenuFlyout":
            keycodes = {"Tab": 9, "Enter": 13, "Escape": 27, "Space": 32, "Left": 37, "Up": 38,
                        "Right": 39, "Down": 40, "Home": 36, "End": 35, "N": 78}
            for step in spec.get("script", []):
                if step == {"action": "submenu_click"}:
                    kv.append("menu_click=1")
                    continue
                if step == {"action": "menu_access_n"}:
                    kv.append("menu_access_n=1")
                    continue
                if step == {"action": "submenu_hover"}:
                    kv.append("menu_hover=1")
                    continue
                if step["action"] != "key_press" or not step.get("use_focused") or step.get("modifiers"):
                    raise ValueError(f"unsupported menu action {step}")
                kv.append(f"menu_key={keycodes[step['key']]}")
            kinds = ("MenuFlyoutItem", "ToggleMenuFlyoutItem", "RadioMenuFlyoutItem", "MenuFlyoutSubItem",
                     "SplitMenuFlyoutItem", "MenuFlyoutSeparator")
            for item in spec["children"]:
                fields = item.get("properties", {})
                kv.extend([f"menu_kind={kinds.index(item['control'])}", f"item={_esc(fields.get('Text', ''))}",
                           f"menu_access={_esc(fields.get('AccessKey', ''))}",
                           f"menu_icon={int(bool(fields.get('Icon')))}",
                           f"menu_checked={int(bool(fields.get('IsChecked')))}",
                           f"menu_disabled={int(not fields.get('IsEnabled', True))}",
                           f"menu_hint={_esc(fields.get('KeyboardAcceleratorTextOverride', ''))}"])
        if ctrl_kind == "TitleBar":
            for field, key in (("back", "IsBackButtonVisible"), ("pane", "IsPaneToggleButtonVisible"),
                               ("left_header", "LeftHeader"), ("right_header", "RightHeader"), ("icon", "IconSource")):
                kv.append(f"{field}={int(bool(props.get(key)))}")
            kv.append(f"inactive={int((spec.get('state') or '').endswith('Deactivated'))}")
            kv.append(f"title={_esc(props.get('Title', ''))}")
            kv.append(f"subtitle={_esc(props.get('Subtitle', ''))}")
        if "Content" in props and isinstance(props["Content"], str):
            kv.append(f"content={_esc(props['Content'])}")
        if "OnContent" in props:
            kv.append(f"on_content={_esc(props['OnContent'])}")
        if "OffContent" in props:
            kv.append(f"off_content={_esc(props['OffContent'])}")
        if "PlaceholderText" in props:
            kv.append(f"placeholder={_esc(props['PlaceholderText'])}")
        if "Text" in props:
            kv.append(f"text={_esc(props['Text'])}")
        for it in spec.get("items") or []:
            kv.append(f"item={_esc(it)}")
        kv.extend(font_kv)
        return kv

    def test_title_bar_contrast_uses_button_and_highlight_text(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import run as ref_run
        spec = {"control": "TitleBar", "theme": "Contrast",
                "properties": {"Width": 480, "Title": "Calculator", "Subtitle": "Standard"}}
        colors = ["FF000000", "FFFFFFFF", "FF000000", "FFFF0000", "FF0000FF", "FF00FF00", "FF808080"]
        kv = self._spec_to_control_file_kv(spec, 480, 32, colors,
                                           ["font=" + ref_run.to_win_path(ROOT / "fonts/selawk.ttf")])
        with tempfile.TemporaryDirectory(dir=ref_run.host_temp_root()) as folder:
            path = Path(folder) / "contrast.txt"
            path.write_text("\n".join(kv) + "\n", encoding="utf-8")
            pixels = private_desktop.run([str(BUILD / "test/control-shots.exe"), "--control-file",
                                          ref_run.to_win_path(path)], capture_output=True, check=True, timeout=60).stdout
        self.assertEqual(len(pixels), 480 * 32 * 4)
        self.assertGreater(sum(r > 100 and g == 0 for r, g in zip(pixels[2::4], pixels[1::4])), 50)
        self.assertGreater(sum(g > 100 and r == 0 for r, g in zip(pixels[2::4], pixels[1::4])), 50)

    def test_title_bar_requires_the_actual_state(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import run as ref_run
        spec = ref_run.load_case_specs(ROOT / "reference/cases/title_bar.json")["title_bar-BackButtonVisible"]
        spec["properties"]["Height"] = 48
        with tempfile.TemporaryDirectory(dir=ref_run.host_temp_root()) as folder:
            path = Path(folder) / "case.txt"
            for state, status in (("BackButtonVisible", 0), ("BackButtonCollapsed", 3)):
                kv = self._spec_to_control_file_kv(dict(spec, state=state), 1200, 72, ["FF000000"] * 7,
                                                   ["font=" + ref_run.to_win_path(ROOT / "fonts/selawk.ttf")])
                path.write_text("\n".join(kv) + "\n", encoding="utf-8")
                done = private_desktop.run([str(BUILD / "test/control-shots.exe"), "--control-file",
                                            ref_run.to_win_path(path)], capture_output=True, timeout=60)
                self.assertEqual(done.returncode, status, state)

    def test_all_stored_controls_match_winui(self):
        """Render and compare every non-legacy stored case in tests/reference/cases.json and exercise --control-file across all SDK controls."""
        sys.path.insert(0, str(ROOT / "reference"))
        import run as ref_run
        folder = ROOT / "tests/reference"
        manifest, ref_frames = ref_run.read_reference_snapshot(folder)
        accent_args = validate_manifest(manifest)
        specs_by_id = ref_run.load_case_specs(ref_run.CASES_DIR, include_pending=True)
        legacy_ids = {c["id"] for c in select_legacy_cases(manifest)}

        extra_cases = [c for c in manifest["cases"] if c["id"] not in legacy_ids]
        raster_cases = []
        non_raster_ids = []
        for c in extra_cases:
            cid = c["id"]
            self.assertIn(cid, specs_by_id, f"stored case {cid} missing from reference/cases/")
            expected_hash = ref_run.canonical_case_hash(specs_by_id[cid])
            self.assertEqual(c.get("case_sha256"), expected_hash, f"stored case {cid} case_sha256 mismatch")
            if c.get("basis") == "compiled-template" or not c.get("file"):
                non_raster_ids.append(cid)
            else:
                raster_cases.append(c)

        fixture_font = ROOT / "fonts" / "Lato-Regular.ttf"
        self.assertTrue(fixture_font.is_file(), str(fixture_font))
        font_kv = [f"font={ref_run.to_win_path(fixture_font)}"]

        # Render all 10 non-legacy stored Button cases via control-shots.exe --stored-extra.
        extra_btn_order = [
            "button-Normal-Dark-s150", "button-Normal-Dark-s200", "button-Normal-Dark-s300",
            "button-Normal-Light-s150", "button-Normal-Light-s200", "button-Normal-Light-s300",
            "button-ReallyDisabled-Dark", "button-Normal-Dark-RTL",
            "button-Icon-Dark-s150", "button-Script-Dark",
        ]
        ours_extra = private_desktop.run(
            [str(BUILD / "test" / "control-shots.exe"), "--stored-extra", *accent_args],
            capture_output=True, timeout=60, check=True,
        ).stdout
        by_id_raster = {c["id"]: c for c in raster_cases}
        extra_pixels = {}
        off = 0
        for bid in extra_btn_order:
            if bid in by_id_raster:
                bc = by_id_raster[bid]
                sz = bc["width"] * bc["height"] * 4
                extra_pixels[bid] = ours_extra[off:off + sz]
                off += sz
        self.assertEqual(off, len(ours_extra))

        def _render_via_control_file(spec_kv, *, expect_ok=True):
            with tempfile.TemporaryDirectory(prefix="im_ctl_spec_") as std:
                sf = Path(std) / "spec.txt"
                sf.write_text("\n".join(spec_kv) + "\n", encoding="utf-8")
                sf_win = ref_run.to_win_path(sf) if os.name != "nt" else str(sf)
                cp = private_desktop.run(
                    [str(BUILD / "test" / "control-shots.exe"), "--control-file", sf_win],
                    capture_output=True, timeout=60,
                )
                if expect_ok:
                    self.assertEqual(cp.returncode, 0, f"control-file failed: {spec_kv}")
                return cp

        failures = []
        for case in raster_cases:
            cid = case["id"]
            w, h = case["width"], case["height"]
            scale = float(case.get("scale") or 1.0)
            size = w * h * 4
            real = ref_frames[case["file"]]
            self.assertEqual(len(real), size, case["file"])

            spec = specs_by_id[cid]
            if cid in extra_pixels:
                mine = extra_pixels[cid]
            else:
                kv = self._spec_to_control_file_kv(spec, w, h, accent_args, font_kv)
                mine = _render_via_control_file(kv).stdout
            self.assertEqual(len(mine), size, cid)

            ref_masks = extract_mask_rects(case.get("layout") or {})
            if cid == "button-Icon-Dark-s150":
                cand_masks = self._measure_stored_icon_rect()
                try:
                    compare_frames_with_layout_mask(
                        mine, real, w, h, scale, cand_masks, ref_masks,
                        limit=max(STANDARD_DARK_CORNER_LIMIT, 40),
                        test_name="test_all_stored_controls_match_winui",
                        case_name=cid,
                    )
                except (AssertionError, ValueError) as exc:
                    detail = str(exc)
                    dump_visual_case(
                        "test_all_stored_controls_match_winui", cid, mine, real, w, h,
                        passed=False, detail=detail, limit=max(STANDARD_DARK_CORNER_LIMIT, 40),
                    )
                    failures.append(f"{cid}: {detail}")
                continue

            # Derive control bounds from each case's own spec geometry (never hardcoded 120x32).
            props = spec.get("properties") or {}
            ctrl_w_dip = float(props.get("Width", 120))
            ctrl_h_dip = float(props.get("Height", 32))
            log_fw = w / scale
            log_fh = h / scale
            rtl = (case.get("flow_direction") == "RightToLeft")
            halign = props.get("HorizontalAlignment", "Center")
            if halign == "Left":
                cx_dip = (log_fw - ctrl_w_dip) if rtl else 0.0
            elif halign == "Right":
                cx_dip = 0.0 if rtl else (log_fw - ctrl_w_dip)
            else:
                cx_dip = (log_fw - ctrl_w_dip) * 0.5
            cy_dip = (log_fh - ctrl_h_dip) * 0.5
            bx0 = int(round(cx_dip * scale))
            bx1 = int(round((cx_dip + ctrl_w_dip) * scale))
            by0 = int(round(cy_dip * scale))
            by1 = int(round((cy_dip + ctrl_h_dip) * scale))
            cm = int(round(6 * scale))
            edge = corner = 0
            for p in range(w * h):
                x, y = p % w, p // w
                off_px = max(abs(mine[p * 4 + k] - real[p * 4 + k]) for k in range(3))
                in_corner = (x < bx0 + cm or x >= bx1 - cm) and (y < by0 + cm or y >= by1 - cm)
                if in_corner:
                    corner = max(corner, off_px)
                else:
                    edge = max(edge, off_px)
            c_lim = STANDARD_DARK_CORNER_LIMIT if case["theme"] == "Dark" else STANDARD_LIGHT_CORNER_LIMIT
            eff_c_lim = max(c_lim, PROBE_LIMIT) if scale > 1.0 else c_lim
            eff_e_lim = EDGE_LIMIT if scale <= 1.0 else (24 if scale == 1.5 else max(EDGE_LIMIT, 12))
            passed = (edge <= eff_e_lim and corner <= eff_c_lim)
            dump_visual_case(
                "test_all_stored_controls_match_winui",
                cid,
                mine,
                real,
                w,
                h,
                passed=passed,
                detail=f"edge={edge}/{eff_e_lim} corner={corner}/{eff_c_lim} scale={scale}",
                limit=eff_e_lim,
                pixel_limit_fn=lambda x, y, cl=eff_c_lim, el=eff_e_lim, x0=bx0 + cm, x1=bx1 - cm, y0=by0 + cm, y1=by1 - cm: cl if ((x < x0 or x >= x1) and (y < y0 or y >= y1)) else el,
            )
            if not passed:
                failures.append(f"{cid}: edge={edge}/{eff_e_lim} corner={corner}/{eff_c_lim}")

        # Exercise real --control-file SDK dispatch across all control families via the same authoritative converter.
        def _run_spec(spec_obj):
            sc = float(spec_obj.get("scale") or 1.0)
            fw = int(round(spec_obj["frame"]["width"] * sc))
            fh = int(round(spec_obj["frame"]["height"] * sc))
            kv = self._spec_to_control_file_kv(spec_obj, fw, fh, accent_args, font_kv)
            return _render_via_control_file(kv).stdout

        # ToggleSwitch: Off vs On and distinct OnContent labels must produce distinct frames.
        tg_base = {"control": "ToggleSwitch", "theme": "Dark", "scale": 1.0, "flow_direction": "LeftToRight", "state": "Normal", "frame": {"width": 160, "height": 64}, "properties": {"Width": 120, "Height": 32, "IsOn": False, "OnContent": "On", "OffContent": "Off"}}
        tg_off = _run_spec(tg_base)
        tg_on_a = _run_spec({**tg_base, "properties": {**tg_base["properties"], "IsOn": True, "OnContent": "Yes", "OffContent": "No"}})
        tg_on_b = _run_spec({**tg_base, "properties": {**tg_base["properties"], "IsOn": True, "OnContent": "Zap", "OffContent": "No"}})
        self.assertNotEqual(tg_off, tg_on_a, "ToggleSwitch Off and On must differ")
        self.assertNotEqual(tg_on_a, tg_on_b, "ToggleSwitch distinct OnContent labels must differ")

        # CheckBox: Unchecked vs Checked, all 4 visual states (Normal/PointerOver/Pressed/Disabled), and LTR vs RTL.
        cb_base = {"control": "CheckBox", "theme": "Dark", "scale": 1.0, "flow_direction": "LeftToRight", "state": "Normal", "frame": {"width": 160, "height": 64}, "properties": {"Width": 120, "Height": 32, "IsChecked": False}}
        cb_off = _run_spec(cb_base)
        cb_on = _run_spec({**cb_base, "properties": {**cb_base["properties"], "IsChecked": True}})
        cb_on_over = _run_spec({**cb_base, "state": "PointerOver", "properties": {**cb_base["properties"], "IsChecked": True}})
        cb_on_press = _run_spec({**cb_base, "state": "Pressed", "properties": {**cb_base["properties"], "IsChecked": True}})
        cb_on_dis = _run_spec({**cb_base, "state": "Disabled", "properties": {**cb_base["properties"], "IsChecked": True}})
        cb_rtl = _run_spec({**cb_base, "flow_direction": "RightToLeft", "properties": {**cb_base["properties"], "IsChecked": True}})
        self.assertNotEqual(cb_off, cb_on, "CheckBox Unchecked vs Checked must differ")
        self.assertEqual(len({cb_on, cb_on_over, cb_on_press, cb_on_dis}), 4, "CheckBox Normal/PointerOver/Pressed/Disabled must all render distinctly")
        # CheckBox_themeresources.xaml uses TextOnAccentFillColorDisabledBrush
        # (translucent white in dark mode), not the normal black mark.
        disabled_fill = cb_on_dis[4 * (25 * 160 + 30)]
        glyph = [cb_on_dis[4 * (y * 160 + x)] for y in range(27, 39) for x in range(24, 36)]
        self.assertGreater(max(glyph), disabled_fill, "disabled glyph must lighten the fill")
        self.assertGreaterEqual(min(glyph), disabled_fill, "disabled glyph must not use normal black")
        self.assertNotEqual(cb_on, cb_rtl, "CheckBox LTR vs RTL must differ")

        # ToolTip: 300% 600x240 pending spec dimensions, Default theme (#F3F3F3 background), Closed vs Opened, LTR vs RTL.
        tt_base = {"control": "ToolTip", "theme": "Default", "scale": 3.0, "flow_direction": "LeftToRight", "state": "Closed", "frame": {"width": 200, "height": 80}, "properties": {"Width": 120, "Height": 32, "Content": "Hello"}}
        tt_closed = _run_spec(tt_base)
        self.assertEqual(len(tt_closed), 600 * 240 * 4)
        self.assertEqual(tt_closed[:4], bytes([0xF3, 0xF3, 0xF3, 0xFF]), "Default theme must use Light #F3F3F3 background")
        tt_open = _run_spec({**tt_base, "state": "Opened"})
        self.assertNotEqual(tt_closed, tt_open, "ToolTip 300% Closed vs Opened must differ")

        tt_empty = _run_spec({**tt_base, "state": "Opened", "properties": {"Width": 120, "Height": 32}})
        tt_tip = _run_spec({**tt_base, "state": "Opened", "properties": {**tt_base["properties"], "Content": "Tip"}})
        self.assertTrue(tt_empty != tt_tip, "an empty tooltip must not acquire placeholder text")

        # Popup: different shadow elevations must produce distinct frames.
        pop_base = {"case_group": "popup", "control": "Border", "theme": "Dark", "scale": 1.0, "flow_direction": "LeftToRight", "state": "Normal", "frame": {"width": 200, "height": 100}, "properties": {"Width": 140, "Height": 56, "TranslationZ": 8}}
        pop_low = _run_spec(pop_base)
        pop_high = _run_spec({**pop_base, "properties": {**pop_base["properties"], "TranslationZ": 32}})
        self.assertNotEqual(pop_low, pop_high, "Popup shadow_elevation 8 vs 32 must differ")

        # TextBox: placeholder vs text (including multiline with '#' and 'kind=Bogus' escaped losslessly) must differ.
        tb_base = {"control": "TextBox", "theme": "Dark", "scale": 1.0, "flow_direction": "LeftToRight", "state": "Normal", "frame": {"width": 240, "height": 64}, "properties": {"Width": 200, "Height": 32, "PlaceholderText": "Hint"}}
        tb_ph = _run_spec(tb_base)
        tb_tx = _run_spec({**tb_base, "properties": {"Width": 200, "Height": 32, "Text": "Typed\n#not-a-comment\nkind=Bogus"}})
        self.assertNotEqual(tb_ph, tb_tx, "TextBox placeholder vs multiline text must differ")

        # ListView: equal-length item lists with different strings must differ.
        lv_base = {"control": "ListView", "theme": "Dark", "scale": 1.0, "flow_direction": "LeftToRight", "state": "Normal", "frame": {"width": 240, "height": 160}, "properties": {"Width": 200, "Height": 120}}
        lv_a = _run_spec({**lv_base, "items": ["Alpha", "Beta"]})
        lv_b = _run_spec({**lv_base, "items": ["Gamma", "Delta"]})
        self.assertNotEqual(lv_a, lv_b, "ListView equal-length different item strings must differ")

        # Invalid/unsupported/truncating --control-file args must fail non-zero.
        self.assertNotEqual(_render_via_control_file(["kind=NoSuchControl"], expect_ok=False).returncode, 0)
        self.assertNotEqual(_render_via_control_file(["kind=Button", "theme=Bogus"], expect_ok=False).returncode, 0)
        self.assertNotEqual(_render_via_control_file(["kind=Button", "halign=Stretch"], expect_ok=False).returncode, 0)
        self.assertNotEqual(_render_via_control_file(["kind=Popup", "state=Pressed"], expect_ok=False).returncode, 0)
        self.assertNotEqual(_render_via_control_file(["kind=CheckBox", "is_checked=2"], expect_ok=False).returncode, 0)
        self.assertNotEqual(_render_via_control_file(["kind=ListView", *[f"item=Item{i}" for i in range(17)]], expect_ok=False).returncode, 0)
        self.assertNotEqual(_render_via_control_file(["kind=Button", "unknown_key=1"], expect_ok=False).returncode, 0)

        if failures:
            self.fail("; ".join(failures))

    def test_visual_dump_opt_in_writes_three_pngs_and_index_and_nothing_when_off(self):
        """Opt-in IMPOSSIBLE_VISUAL_DUMP=1 writes decoded opaque ours.png, reference.png, diff.png and index.html; off writes nothing."""
        import struct
        import zlib
        from unittest import mock

        def decode_png_rgba(data: bytes):
            self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
            pos = 8
            w = h = 0
            idat = bytearray()
            while pos < len(data):
                length = struct.unpack(">I", data[pos:pos + 4])[0]
                tag = data[pos + 4:pos + 8]
                payload = data[pos + 8:pos + 8 + length]
                pos += 12 + length
                if tag == b"IHDR":
                    w, h = struct.unpack(">II", payload[:8])
                elif tag == b"IDAT":
                    idat.extend(payload)
                elif tag == b"IEND":
                    break
            raw = zlib.decompress(bytes(idat))
            px = bytearray()
            stride = w * 4
            for y in range(h):
                self.assertEqual(raw[y * (stride + 1)], 0)
                px.extend(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
            return w, h, bytes(px)

        with tempfile.TemporaryDirectory(prefix="visual_dump_test_") as td:
            bdir = Path(td)
            w, h = 8, 4
            # Use 0x00RRGGBB (alpha=0) for SDK-style RGB-only frames to verify opaque alpha encoding.
            ref_rgb = bytes([32, 64, 96, 0] * (w * h))
            mine_rgb = bytearray(ref_rgb)
            # Plant a 10-level diff inside corner (x=0,y=0) where region limit is 14 (must be amber, NOT magenta).
            mine_rgb[0:4] = bytes([42, 64, 96, 0])
            env_off = {"IMPOSSIBLE_BUILD": str(bdir)}
            dump_visual_case(
                "demo_rgb", "off_case", bytes(mine_rgb), ref_rgb, w, h,
                passed=True, limit=2, build_dir=bdir, env=env_off,
            )
            self.assertFalse((bdir / "visual").exists())

            env_run1 = {"IMPOSSIBLE_BUILD": str(bdir), "IMPOSSIBLE_VISUAL_DUMP": "1", "IMPOSSIBLE_VISUAL_DUMP_RUN_ID": "run-1"}
            dump_visual_case(
                "demo_rgb", "opaque_corner", bytes(mine_rgb), ref_rgb, w, h,
                passed=True, detail="corner=10/14", limit=2,
                pixel_limit_fn=lambda x, y: 14 if (x == 0 and y == 0) else 2,
                build_dir=bdir, env=env_run1,
            )
            ow, oh, opx = decode_png_rgba((bdir / "visual" / "demo_rgb" / "opaque_corner" / "ours.png").read_bytes())
            self.assertEqual((ow, oh), (w, h))
            # (4, 0) must decode opaque RGBA=(96, 64, 32, 255) despite 0x00 high byte in BGRA input.
            self.assertEqual(tuple(opx[4 * 4:4 * 4 + 4]), (96, 64, 32, 255))
            _, _, dpx = decode_png_rgba((bdir / "visual" / "demo_rgb" / "opaque_corner" / "diff.png").read_bytes())
            # (0, 0) diff=10 <= corner limit 14 -> warm amber (not magenta 255,0,128).
            self.assertNotEqual(tuple(dpx[0:4]), (255, 0, 128, 255))
            self.assertGreater(dpx[0], 100)
            self.assertGreater(dpx[1], 100)

            # New run_id clears stale entries from run-1, and exercises masked 4-channel comparison.
            env_run2 = {"IMPOSSIBLE_BUILD": str(bdir), "IMPOSSIBLE_VISUAL_DUMP": "1", "IMPOSSIBLE_VISUAL_DUMP_RUN_ID": "run-2"}
            ref = bytes([32, 64, 96, 255] * (w * h))
            mine = bytearray(ref)
            mine[(1 * w + 1) * 4: (1 * w + 1) * 4 + 4] = bytes([255, 255, 255, 255])  # inside mask (0..2, 0..2)
            mine[(2 * w + 6) * 4: (2 * w + 6) * 4 + 4] = bytes([200, 10, 10, 255])   # outside mask -> FAIL
            rect = [("Label", 0.0, 0.0, 2.0, 2.0)]
            with self.assertRaises(ValueError):
                compare_frames_with_layout_mask(
                    bytes(mine), ref, w, h, 1.0, rect, rect, limit=0,
                    test_name="demo_test", case_name="case_fail", build_dir=bdir, env=env_run2,
                )
            mine_pass = bytearray(ref)
            mine_pass[(1 * w + 1) * 4: (1 * w + 1) * 4 + 4] = bytes([255, 255, 255, 255])
            compare_frames_with_layout_mask(
                bytes(mine_pass), ref, w, h, 1.0, rect, rect, limit=0,
                test_name="demo_test", case_name="case_pass", build_dir=bdir, env=env_run2,
            )

            _, _, fdiff = decode_png_rgba((bdir / "visual" / "demo_test" / "case_fail" / "diff.png").read_bytes())
            # Masked pixel (1,1) has blue > red; failing pixel (6,2) is bright magenta (255,0,128,255); identical (4,0) is gray.
            m_px = tuple(fdiff[(1 * w + 1) * 4:(1 * w + 1) * 4 + 4])
            self.assertGreater(m_px[2], m_px[0])
            self.assertEqual(tuple(fdiff[(2 * w + 6) * 4:(2 * w + 6) * 4 + 4]), (255, 0, 128, 255))
            id_px = tuple(fdiff[4 * 4:4 * 4 + 4])
            self.assertEqual(id_px[0], id_px[1])
            self.assertEqual(id_px[1], id_px[2])

            idx_path = visual_dump_index_path(build_dir=bdir, env=env_run2)
            self.assertEqual(idx_path, bdir / "visual" / "index.html")
            html_text = idx_path.read_text(encoding="utf-8")
            self.assertNotIn("opaque_corner", html_text, "stale run-1 entry must be cleared on run-2")
            self.assertIn("<tr class='fail'><td><span class='badge fail'>FAIL</span></td><td><code>demo_test</code><br><strong>case_fail</strong>", html_text)
            self.assertIn("<tr class='pass'><td><span class='badge pass'>PASS</span></td><td><code>demo_test</code><br><strong>case_pass</strong>", html_text)
            self.assertIn("demo_test/case_fail/ours.png", html_text)
            self.assertIn("demo_test/case_fail/reference.png", html_text)
            self.assertIn("demo_test/case_fail/diff.png", html_text)

            # Verify tools/build.py --visual-dump propagates IMPOSSIBLE_VISUAL_DUMP=1 and RUN_ID into test_env.
            sys.path.insert(0, str(ROOT / "tools"))
            import build as build_mod
            seen_envs = []
            def fake_subproc(cmd, **kwargs):
                if "unittest" in cmd:
                    seen_envs.append(dict(kwargs.get("env") or {}))
                return mock.Mock(returncode=0)
            with mock.patch.object(build_mod.subprocess, "run", side_effect=fake_subproc):
                build_mod.build(ROOT, bdir, test=True, visual_dump=True)
            self.assertEqual(len(seen_envs), 1)
            self.assertEqual(seen_envs[0].get("IMPOSSIBLE_VISUAL_DUMP"), "1")
            self.assertTrue(bool(seen_envs[0].get("IMPOSSIBLE_VISUAL_DUMP_RUN_ID")))

    @staticmethod
    def _exact_bezier(x1: float, y1: float, x2: float, y2: float, t: float) -> float:
        if t <= 0.0:
            return 0.0
        if t >= 1.0:
            return 1.0
        lo, hi = 0.0, 1.0
        for _ in range(80):
            u = 0.5 * (lo + hi)
            om = 1.0 - u
            bx = 3.0 * om * om * u * x1 + 3.0 * om * u * u * x2 + u * u * u
            if bx < t:
                lo = u
            else:
                hi = u
        u = 0.5 * (lo + hi)
        om = 1.0 - u
        return 3.0 * om * om * u * y1 + 3.0 * om * u * u * y2 + u * u * u

    def test_spline_and_track_match_exact_double_precision_bezier(self):
        out = private_desktop.run(
            [str(BUILD / "anim-dump.exe")],
            check=True, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60,
        ).stdout
        asc_count = desc_count = pvl_count = 0
        for line in out.strip().splitlines():
            parts = line.split()
            if parts[0] == "ASC":
                t_ms, got_s, got_v = int(parts[1]), int(parts[2]), int(parts[3])
                exact_p = self._exact_bezier(0.0, 0.0, 0.0, 1.0, t_ms / 83.0)
                want_s = round(exact_p * 65536.0)
                want_v = round((12.0 + 5.0 * exact_p) * 65536.0)
                self.assertLessEqual(abs(got_s - want_s), 1, f"S83 spline at {t_ms} ms: got={got_s} want={want_s}")
                self.assertLessEqual(abs(got_v - want_v), 1, f"ToggleSwitch 12->17 at {t_ms} ms: got={got_v} want={want_v}")
                asc_count += 1
            elif parts[0] == "DESC":
                t_ms, got_v = int(parts[1]), int(parts[2])
                exact_p = self._exact_bezier(0.0, 0.0, 0.0, 1.0, t_ms / 83.0)
                want_v = round((17.0 - 5.0 * exact_p) * 65536.0)
                self.assertLessEqual(abs(got_v - want_v), 1, f"ToggleSwitch 17->12 at {t_ms} ms: got={got_v} want={want_v}")
                desc_count += 1
            elif parts[0] == "PVL":
                t_ms, got_s = int(parts[1]), int(parts[2])
                exact_p = self._exact_bezier(6554 / 65536.0, 58982 / 65536.0, 13107 / 65536.0, 1.0, t_ms / 367.0)
                want_s = round(exact_p * 65536.0)
                self.assertLessEqual(abs(got_s - want_s), 1, f"PVL spline at {t_ms} ms: got={got_s} want={want_s}")
                pvl_count += 1
        self.assertEqual(asc_count, 14)
        self.assertEqual(desc_count, 14)
        self.assertEqual(pvl_count, 12)

    def test_dirty_rectangles_and_frame_timing(self):
        import private_desktop
        res = private_desktop.run(
            [str(BUILD / "test" / "test-dirty.exe")],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("ALL PASSED", res.stdout)

    def test_transforms_pictures_and_input_match_exact_oracle(self):
        import math
        import private_desktop
        res = private_desktop.run(
            [str(BUILD / "test" / "test-transform.exe")],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("ALL PASSED", res.stdout)

        rot30_seen = False
        sin_count = 0
        tr_count = 0
        hit_count = 0
        pic_modes = {}
        for line in res.stdout.splitlines():
            parts = line.split()
            if not parts:
                continue
            if parts[0] == "ROT30":
                gx, gy = int(parts[1]) / 65536.0, int(parts[2]) / 65536.0
                wx = 1920.0 * math.cos(math.radians(30.0))
                wy = 1920.0 * math.sin(math.radians(30.0))
                self.assertLessEqual(abs(gx - wx), 1.0 / 256.0, f"ROT30 x: got={gx} want={wx}")
                self.assertLessEqual(abs(gy - wy), 1.0 / 256.0, f"ROT30 y: got={gy} want={wy}")
                rot30_seen = True
            elif parts[0] == "SIN":
                deg_fx, got_q30 = int(parts[1]), int(parts[2])
                exact_q30 = math.sin(math.radians(deg_fx / 65536.0)) * (1 << 30)
                self.assertLess(abs(got_q30 - exact_q30), 2.0, f"SIN({deg_fx}/65536): got={got_q30} want={exact_q30}")
                sin_count += 1
            elif parts[0] == "HIT":
                rot, sc, tx, ty, px, py, got_hit, got_lx, got_ly = [int(v) for v in parts[1:]]
                rot_d = rot / 65536.0
                sc_d = sc / 65536.0
                tx_d, ty_d = tx / 65536.0, ty / 65536.0
                # Independent double-precision inverse of ht_box (40x30 at (20,15), origin 0.5,0.5, scale 1.5):
                # device -> logical (/1.5) -> subtract (20,15) -> subtract (20,15) origin -> inverse(scale->rot->trans) -> +origin
                dx = (px / 65536.0) / 1.5 - 20.0 - 20.0 - tx_d
                dy = (py / 65536.0) / 1.5 - 15.0 - 15.0 - ty_d
                rad = math.radians(-rot_d)
                c, s = math.cos(rad), math.sin(rad)
                lx = (dx * c - dy * s) / sc_d + 20.0
                ly = (dx * s + dy * c) / sc_d + 15.0
                # Skip points within 1e-4 of exact boundary to avoid float vs Q30 tie ambiguity.
                near_edge = min(abs(lx), abs(lx - 40.0), abs(ly), abs(ly - 30.0)) < 1e-3
                if not near_edge:
                    want_hit = 1 if (0.0 <= lx < 40.0 and 0.0 <= ly < 30.0) else 0
                    self.assertEqual(got_hit, want_hit, f"HIT#{hit_count}: got={got_hit} want={want_hit} local=({lx},{ly})")
                    if want_hit:
                        self.assertLessEqual(abs(got_lx / 65536.0 - lx), 1.0 / 256.0)
                        self.assertLessEqual(abs(got_ly / 65536.0 - ly), 1.0 / 256.0)
                hit_count += 1
            elif parts[0] == "TR":
                vals = [int(v) / 65536.0 for v in parts[1:]]
                cx, cy, sx, sy, skx, sky, rot, tx, ty, px, py, gx, gy = vals
                # WinUI CompositeTransform order: Translate(-c) -> Scale -> Skew -> Rotate -> Translate(+c) -> Translate(t)
                x = (px - cx) * sx
                y = (py - cy) * sy
                x_sk = x + y * math.tan(math.radians(skx))
                y_sk = x * math.tan(math.radians(sky)) + y
                rad = math.radians(rot)
                c, s = math.cos(rad), math.sin(rad)
                wx = (x_sk * c - y_sk * s) + cx + tx
                wy = (x_sk * s + y_sk * c) + cy + ty
                self.assertLessEqual(abs(gx - wx), 1.0 / 256.0, f"TR#{tr_count} x: got={gx} want={wx}")
                self.assertLessEqual(abs(gy - wy), 1.0 / 256.0, f"TR#{tr_count} y: got={gy} want={wy}")
                tr_count += 1
            elif parts[0] == "PIC":
                mode = int(parts[1])
                pic_modes[mode] = [int(h, 16) for h in parts[2:]]

        self.assertTrue(rot30_seen, "ROT30 oracle line missing")
        self.assertEqual(sin_count, 6, "expected 6 SIN precision oracle lines")
        self.assertEqual(tr_count, 1000, "expected 1000 TR oracle lines")
        self.assertEqual(hit_count, 1000, "expected 1000 HIT oracle lines")
        self.assertEqual(sorted(pic_modes.keys()), [0, 1, 2, 3], "expected all 4 picture stretch modes")

        # Independent double-precision bilinear premultiplied oracle for the 6x4 translucent image at 150% DPI.
        sw, sh = 6, 4
        cw, ch = 18, 14
        dl, dt, dr, db = 2.0, 2.0, 16.0, 12.0
        dw, dh = dr - dl, db - dt
        scale = 1.5
        sentinel = 0x00192837
        sr, sg, sb = (sentinel >> 16) & 255, (sentinel >> 8) & 255, sentinel & 255

        src = []
        for y in range(sh):
            row = []
            for x in range(sw):
                b = 20 + x * 35 + y * 15
                g = 40 + x * 18 + y * 35
                r = 180 - x * 20 + y * 20
                a = 110 + x * 18 + y * 12
                row.append((a, r * a / 255.0, g * a / 255.0, b * a / 255.0))
            src.append(row)

        for mode in range(4):
            if mode == 0:
                mw, mh = sw * scale, sh * scale
            elif mode == 1:
                mw, mh = dw, dh
            elif mode == 2:
                k = min(dw / sw, dh / sh)
                mw, mh = sw * k, sh * k
            else:
                k = max(dw / sw, dh / sh)
                mw, mh = sw * k, sh * k
            ml = dl + (dw - mw) / 2.0
            mt = dt + (dh - mh) / 2.0
            cl, ct = max(dl, ml), max(dt, mt)
            cr, cb = min(dr, ml + mw), min(db, mt + mh)
            got = pic_modes[mode]
            self.assertEqual(len(got), cw * ch)
            for y in range(ch):
                for x in range(cw):
                    px_c, py_c = x + 0.5, y + 0.5
                    gval = got[y * cw + x]
                    if not (cl <= px_c < cr and ct <= py_c < cb):
                        self.assertEqual(gval, sentinel, f"mode {mode} outside sentinel modified at ({x},{y})")
                        continue
                    u = (px_c - ml) * sw / mw - 0.5
                    v = (py_c - mt) * sh / mh - 0.5
                    u = max(0.0, min(sw - 1.0, u))
                    v = max(0.0, min(sh - 1.0, v))
                    x0, y0 = int(math.floor(u)), int(math.floor(v))
                    x1, y1 = min(sw - 1, x0 + 1), min(sh - 1, y0 + 1)
                    fx, fy = u - x0, v - y0
                    sa = sr_p = sg_p = sb_p = 0.0
                    for iy, wy in ((y0, 1.0 - fy), (y1, fy)):
                        for ix, wx in ((x0, 1.0 - fx), (x1, fx)):
                            w = wx * wy
                            pa, pr, pg, pb = src[iy][ix]
                            sa += pa * w
                            sr_p += pr * w
                            sg_p += pg * w
                            sb_p += pb * w
                    inv_a = (255.0 - sa) / 255.0
                    wr = min(255.0, sr_p + sr * inv_a)
                    wg = min(255.0, sg_p + sg * inv_a)
                    wb = min(255.0, sb_p + sb * inv_a)
                    gr, gg, gb = (gval >> 16) & 255, (gval >> 8) & 255, gval & 255
                    self.assertLessEqual(abs(gr - wr), 2.0, f"mode {mode} R at ({x},{y}): got={gr} want={wr}")
                    self.assertLessEqual(abs(gg - wg), 2.0, f"mode {mode} G at ({x},{y}): got={gg} want={wg}")
                    self.assertLessEqual(abs(gb - wb), 2.0, f"mode {mode} B at ({x},{y}): got={gb} want={wb}")

    def test_paths_arcs_and_gradients_match_oracles(self):
        import math
        exe = BUILD / "test" / "test-path.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_path: ALL PASSED", res.stdout)

        # Independent Python 16-subscanline analytic horizontal interval oracle + converged curve flattening
        # for ALL 1,000 random cubic and quadratic paths (500 EvenOdd, 500 NonZero), tolerance <= 4/255.
        def flatten_poly(kind, pts, steps=64):
            poly = [(pts[0][0], pts[0][1])]
            if kind == 3:
                triples = [(pts[0], pts[1], pts[2], pts[3]), (pts[3], pts[4], pts[5], pts[6]), (pts[6], pts[7], pts[8], pts[0])]
                for p0, p1, p2, p3 in triples:
                    for i in range(1, steps + 1):
                        t = i / steps
                        mt = 1.0 - t
                        x = mt**3 * p0[0] + 3 * mt**2 * t * p1[0] + 3 * mt * t**2 * p2[0] + t**3 * p3[0]
                        y = mt**3 * p0[1] + 3 * mt**2 * t * p1[1] + 3 * mt * t**2 * p2[1] + t**3 * p3[1]
                        poly.append((x, y))
            else:
                pairs = [(pts[0], pts[1], pts[2]), (pts[2], pts[3], pts[4]), (pts[4], pts[5], pts[0])]
                for p0, p1, p2 in pairs:
                    for i in range(1, steps + 1):
                        t = i / steps
                        mt = 1.0 - t
                        x = mt**2 * p0[0] + 2 * mt * t * p1[0] + t**2 * p2[0]
                        y = mt**2 * p0[1] + 2 * mt * t * p1[1] + t**2 * p2[1]
                        poly.append((x, y))
            return poly

        def eval_rows(poly, rule, rows):
            edges = []
            n = len(poly)
            for i in range(n):
                x0, y0 = poly[i]
                x1, y1 = poly[(i + 1) % n]
                if y0 == y1:
                    continue
                if y0 < y1:
                    edges.append((x0, y0, x1, y1, 1))
                else:
                    edges.append((x1, y1, x0, y0, -1))
            out = {}
            for y in rows:
                cov = [0.0] * 16
                for s in range(16):
                    sy = y + (2 * s + 1) / 32.0
                    xs = []
                    for x0, y0, x1, y1, d in edges:
                        if y0 <= sy < y1:
                            xs.append((x0 + (x1 - x0) * (sy - y0) / (y1 - y0), d))
                    if len(xs) < 2:
                        continue
                    xs.sort(key=lambda t: t[0])
                    w = 0
                    inside = False
                    sx = 0.0
                    for ix, d in xs:
                        w += d
                        now_in = (w != 0) if rule == 1 else ((w & 1) != 0)
                        if not inside and now_in:
                            sx = ix
                            inside = True
                        elif inside and not now_in:
                            sl = max(0.0, sx)
                            sr = min(16.0, ix)
                            inside = False
                            if sr > sl:
                                px0 = int(math.floor(sl))
                                px1 = min(15, int(math.floor(sr - 1e-12)))
                                for px in range(px0, px1 + 1):
                                    ol = max(sl, float(px))
                                    or_ = min(sr, float(px + 1))
                                    if or_ > ol:
                                        cov[px] += (or_ - ol)
                out[y] = [int(round(255.0 * min(1.0, c / 16.0))) for c in cov]
            return out

        def sample_stops_oracle(stops, spread, t):
            if spread == 0:
                t = max(0.0, min(1.0, t))
            elif spread == 2:
                t = t - math.floor(t)
            else:
                t = t % 2.0
                if t > 1.0:
                    t = 2.0 - t
            for i in range(len(stops) - 1):
                o0, c0 = stops[i]
                o1, c1 = stops[i + 1]
                if t <= o1 or i == len(stops) - 2:
                    w = 0.0 if o1 == o0 else max(0.0, min(1.0, (t - o0) / (o1 - o0)))
                    a0, r0, g0, b0 = (c0 >> 24) & 255, (c0 >> 16) & 255, (c0 >> 8) & 255, c0 & 255
                    a1, r1, g1, b1 = (c1 >> 24) & 255, (c1 >> 16) & 255, (c1 >> 8) & 255, c1 & 255
                    a = a0 * (1.0 - w) + a1 * w
                    if a < 0.5:
                        return (0, 0, 0, 0)
                    r = r0 * (1.0 - w) + r1 * w
                    g = g0 * (1.0 - w) + g1 * w
                    b = b0 * (1.0 - w) + b1 * w
                    return (int(round(a)), int(round(r)), int(round(g)), int(round(b)))
            return (0, 0, 0, 0)

        rpath_count = 0
        glin_count = 0
        grad_count = 0
        probe = [34, 53, 88, 119, 136, 170, 201, 220]
        probe_rows = sorted({p // 16 for p in probe})
        stops3 = [(0.0, 0xFFFF1020), (0.5, 0x8020E040), (1.0, 0xFF1040F0)]

        for line in res.stdout.splitlines():
            if line.startswith("RPATH "):
                left, right = line.split(" : ")
                toks = left.split()
                rule = int(toks[1])
                kind = int(toks[2])
                npts = int(toks[3])
                pts = [(int(toks[4 + 2 * k]) / 65536.0, int(toks[5 + 2 * k]) / 65536.0) for k in range(npts)]
                got = [int(v) for v in right.split()]
                self.assertEqual(len(got), 256, f"RPATH #{rpath_count} must emit all 256 pixels")
                poly = flatten_poly(kind, pts, steps=64)
                want_rows = eval_rows(poly, rule, range(16))
                if rpath_count < 20:
                    # Verify reference oracle convergence (64 vs 128 steps agree within 1/255).
                    poly128 = flatten_poly(kind, pts, steps=128)
                    want128 = eval_rows(poly128, rule, range(16))
                    for y in range(16):
                        for x in range(16):
                            self.assertLessEqual(abs(want_rows[y][x] - want128[y][x]), 1,
                                                 f"oracle not converged at RPATH #{rpath_count} ({x},{y})")
                for y in range(16):
                    for x in range(16):
                        g = got[y * 16 + x]
                        w = want_rows[y][x]
                        self.assertLessEqual(abs(g - w), 4, f"RPATH #{rpath_count} ({x},{y}): got={g} want={w}")
                rpath_count += 1
            elif line.startswith("GLIN "):
                _, sx, sy, scol = line.split()
                x, y, col = float(sx), float(sy), int(scol) & 0xFFFFFFFF
                # box [10,90] x [20,60], start=(10,20), end=(90,60), Reflect
                vx, vy = 80.0, 40.0
                t = ((x - 10.0) * vx + (y - 20.0) * vy) / (vx * vx + vy * vy)
                wa, wr, wg, wb = sample_stops_oracle(stops3, 1, t)
                ga, gr, gg, gb = (col >> 24) & 255, (col >> 16) & 255, (col >> 8) & 255, col & 255
                for ch, g, w in (("A", ga, wa), ("R", gr, wr), ("G", gg, wg), ("B", gb, wb)):
                    self.assertLessEqual(abs(g - w), 2, f"GLIN ({x},{y}) {ch}: got={g} want={w}")
                glin_count += 1
            elif line.startswith("GRAD "):
                _, sx, sy, scol = line.split()
                x, y, col = float(sx), float(sy), int(scol) & 0xFFFFFFFF
                # box [10,90] x [20,60], center=(0.35,0.40), origin=(0.50,0.50), rx=0.55, ry=0.60, Repeat
                cx, cy = 10.0 + 0.35 * 80.0, 20.0 + 0.40 * 40.0
                ox, oy = 10.0 + 0.50 * 80.0, 20.0 + 0.50 * 40.0
                rx, ry = 0.55 * 80.0, 0.60 * 40.0
                px, py = (x - cx) / rx, (y - cy) / ry
                fx, fy = (ox - cx) / rx, (oy - cy) / ry
                dx, dy = px - fx, py - fy
                f2 = fx * fx + fy * fy
                fd = fx * dx + fy * dy
                d2 = dx * dx + dy * dy
                t = (math.sqrt(fd * fd + d2 * (1.0 - f2)) + fd) / (1.0 - f2)
                wa, wr, wg, wb = sample_stops_oracle(stops3, 2, t)
                ga, gr, gg, gb = (col >> 24) & 255, (col >> 16) & 255, (col >> 8) & 255, col & 255
                for ch, g, w in (("A", ga, wa), ("R", gr, wr), ("G", gg, wg), ("B", gb, wb)):
                    self.assertLessEqual(abs(g - w), 2, f"GRAD ({x},{y}) {ch}: got={g} want={w}")
                grad_count += 1

        self.assertEqual(rpath_count, 1000)
        self.assertEqual(glin_count, 20)
        self.assertEqual(grad_count, 20)

    def test_path_markup_compiler_corpus_and_refusals(self):
        import xml.etree.ElementTree as ET
        sys.path.insert(0, str(ROOT / "tools" / "winui"))
        import templates as tpl_mod

        # 1. Exact decoded-command fixtures: implicit L after M, relative after Z, S/T reflection & reset,
        # adjacent 1-char arc flags, unsigned radii, scientific notation, glued signs.
        p_ml = tpl_mod.parse_path_markup("F1 M 10,20 30,40 l 5-5 z l 1,2", "fx.xaml", 10)
        self.assertEqual(p_ml["fill_rule"], 1)
        self.assertEqual([s["cmd"] for s in p_ml["segs"]], [0, 1, 1, 5, 1])
        # After z, current point returned to subpath start (10, 20), so l 1,2 lands at (11, 22).
        self.assertEqual((p_ml["segs"][4]["x1"], p_ml["segs"][4]["y1"]), (11 * 65536, 22 * 65536))

        p_st = tpl_mod.parse_path_markup("M0,0 C1,2 3,4 5,6 S7,8 9,10 L12,12 S14,14 16,16 Q18,20 22,20 T26,20", "fx.xaml", 11)
        # First S reflects (3,4) across (5,6) -> (7,8); second S after L resets c1 to cur (12,12).
        self.assertEqual((p_st["segs"][2]["x1"], p_st["segs"][2]["y1"]), (7 * 65536, 8 * 65536))
        self.assertEqual((p_st["segs"][4]["x1"], p_st["segs"][4]["y1"]), (12 * 65536, 12 * 65536))
        # T reflects Q's control (18,20) across (22,20) -> (26,20).
        self.assertEqual((p_st["segs"][6]["x1"], p_st["segs"][6]["y1"]), (26 * 65536, 20 * 65536))

        p_arc = tpl_mod.parse_path_markup("M0,0 a10,5.5e0 30 1110,10", "fx.xaml", 12)
        self.assertEqual(p_arc["segs"][1]["cmd"], 4)
        self.assertEqual((p_arc["segs"][1]["x1"], p_arc["segs"][1]["y1"]), (10 * 65536, int(5.5 * 65536)))
        self.assertEqual((p_arc["segs"][1]["large_arc"], p_arc["segs"][1]["sweep"]), (True, True))
        self.assertEqual((p_arc["segs"][1]["x2"], p_arc["segs"][1]["y2"]), (10 * 65536, 10 * 65536))

        # Literal hex colors on Fill and Stroke must compile to IM_TVAL_COLOR (not IM_TVAL_ENUM_STR).
        hex_comp = tpl_mod.Compiler()
        for prop_n in ("Fill", "Stroke"):
            cv = hex_comp.parse_value("#FF112233", prop_n, "s.xaml", 7)
            self.assertEqual(cv["kind"], "IM_TVAL_COLOR")
            self.assertEqual(cv["a"], 0xFF112233)

        # 2. Malformed path markup refusals with exact file:line (including signed arc radii and 1e999 overflow).
        bad_cases = [
            ("", "empty"),
            ("M0,0 F1 L1,1", "misplaced fill rule"),
            ("M0,0 L1", "incomplete tuple"),
            ("M0,0 A10,10 0 2 1 20,20", "invalid arc flag"),
            ("M0,0 A-5 5 0 0 1 10,0", "negative arc radius refused by WinUI"),
            ("M0,0 A+5 5 0 0 1 10,0", "plus-signed arc radius refused by WinUI"),
            ("M1e999,0", "overflowing scientific notation"),
            ("M0,0 X1,1", "unknown command"),
            ("L10,10", "before initial MoveTo"),
            ("M30000,0 l5000,0", "overflow after relative addition"),
        ]
        for bad, desc in bad_cases:
            with self.assertRaises(tpl_mod.TemplateError, msg=desc) as ctx:
                tpl_mod.parse_path_markup(bad, "bad_path.xaml", 42)
            self.assertIn("bad_path.xaml:42:", str(ctx.exception), desc)

        # 3. Independent scan of pin-filtered WinUI XAML corpus (pin.json base + controls minus skip):
        # verify all 9 path geometry occurrences (7 <Path Data="..."> + 2 <Setter Target="Path.Data" Value="...">)
        # compile, and verify Microsoft checkmark and caption glyph coordinates are NOT emitted into ui/template_data.c.
        pin = json.loads((ROOT / "tools" / "winui" / "pin.json").read_text(encoding="utf-8"))
        winui = Path(os.environ.get("IMPOSSIBLE_WINUI", Path.home() / ".cache" / "impossible-sdk" / "winui"))
        self.assertTrue(winui.is_dir(), f"missing pinned WinUI checkout at {winui}; cannot verify 9 corpus path occurrences")
        if True:
            files = [winui / pin["base"]] + [
                p for p in sorted(winui.glob(pin["controls"]))
                if not any(sk in p.name for sk in pin.get("skip", []))
            ]
            compiler = tpl_mod.Compiler()
            literals = 0
            bindings = 0
            setter_literals = 0
            for xf in files:
                root_el = ET.fromstring(xf.read_text(encoding="utf-8-sig"))
                parent_map = {c: p for p in root_el.iter() for c in p}
                for el in root_el.iter():
                    tag = el.tag.rsplit("}", 1)[-1]
                    if tag == "Path" and "Data" in el.attrib:
                        val = el.attrib["Data"]
                        res_v = compiler.parse_value(val, "Data", str(xf.name), 1)
                        if val.strip().startswith("{"):
                            self.assertEqual(res_v["kind"], "IM_TVAL_TEMPLATE_BINDING")
                            bindings += 1
                        else:
                            self.assertIn(res_v["kind"], ("IM_TVAL_PATH", "IM_TVAL_ICON"))
                            literals += 1
                    elif tag == "Setter" and el.attrib.get("Target", "").endswith(".Data") and "Value" in el.attrib:
                        val = el.attrib["Value"]
                        res_v = compiler.parse_value(val, "Data", str(xf.name), 1)
                        self.assertEqual(res_v["kind"], "IM_TVAL_ICON")
                        # Walk up to owning VisualState and assert exact state -> icon mapping.
                        cur = el
                        state_name = None
                        while cur is not None:
                            if cur.tag.rsplit("}", 1)[-1] == "VisualState":
                                state_name = cur.attrib.get("{http://schemas.microsoft.com/winfx/2006/xaml}Name") or cur.attrib.get("Name")
                                break
                            cur = parent_map.get(cur)
                        if state_name == "WindowStateNormal":
                            self.assertEqual(res_v["text"], "IM_ICON_WINDOW_MAXIMIZE")
                        elif state_name == "WindowStateMaximized":
                            self.assertEqual(res_v["text"], "IM_ICON_WINDOW_RESTORE")
                        else:
                            self.fail(f"unexpected VisualState {state_name!r} for Target=Path.Data")
                        setter_literals += 1
            self.assertEqual(literals, 6, "pin-filtered corpus must have 6 literal Path.Data elements")
            self.assertEqual(bindings, 1, "pin-filtered corpus must have 1 bound Path.Data element")
            self.assertEqual(setter_literals, 2, "pin-filtered corpus must have 2 Target=Path.Data visual-state setters")
            # Production compile_checkout validator must visit all 9 occurrences directly.
            self.assertEqual(tpl_mod.validate_corpus_paths(winui), 9)

            # Verify validate_corpus_paths refuses a malformed out-of-target setter with exact file:line.
            with tempfile.TemporaryDirectory() as td_c:
                td_root = Path(td_c)
                base_p = td_root / pin["base"]
                base_p.parent.mkdir(parents=True, exist_ok=True)
                base_p.write_text(
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
                    ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
                    '  <Style TargetType="Button">\n'
                    '    <VisualState x:Name="Bad"><VisualState.Setters>\n'
                    '      <Setter Target="Path.Data" Value="M0,0 C1,2" />\n'
                    '    </VisualState.Setters></VisualState>\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    encoding="utf-8",
                )
                with self.assertRaises(tpl_mod.TemplateError) as ctx:
                    tpl_mod.validate_corpus_paths(td_root)
                self.assertIn("generic.xaml:4:", str(ctx.exception))

        # Verify Microsoft checkmark & caption literal coordinates are never emitted in ui/template_data.c.
        tpl_c = (ROOT / "ui" / "template_data.c").read_text(encoding="utf-8")
        self.assertNotIn("123 * 65536", tpl_c)
        self.assertNotIn("8060928", tpl_c)  # 123 * 65536
        self.assertNotIn("488309", tpl_c)   # 7.451 * 65536 (caption glyph)

        # 4. Malformed Path literal in a standalone style (both direct attribute and visual-state Setter)
        # outside TARGET_STYLES is refused with file:line.
        with tempfile.TemporaryDirectory() as td:
            bad_xaml = Path(td) / "extra_style.xaml"
            bad_xaml.write_text(
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
                ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
                '  <Style x:Key="ExtraStyle" TargetType="Button">\n'
                '    <Setter Property="Template">\n'
                '      <Setter.Value>\n'
                '        <ControlTemplate TargetType="Button">\n'
                '          <Grid>\n'
                '            <Path Data="M0,0 Q10" />\n'
                '          </Grid>\n'
                '        </ControlTemplate>\n'
                '      </Setter.Value>\n'
                '    </Setter>\n'
                '  </Style>\n'
                '</ResourceDictionary>\n',
                encoding="utf-8",
            )
            p_bad = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "winui" / "templates.py"), "--parse-file", str(bad_xaml)],
                capture_output=True, text=True,
            )
            self.assertNotEqual(p_bad.returncode, 0)
            self.assertIn("extra_style.xaml:7:", p_bad.stderr + p_bad.stdout)

            bad_setter = Path(td) / "bad_setter.xaml"
            bad_setter.write_text(
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
                ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
                '  <Style x:Key="BadSetterStyle" TargetType="Button">\n'
                '    <Setter Property="Template">\n'
                '      <Setter.Value>\n'
                '        <ControlTemplate TargetType="Button">\n'
                '          <Grid>\n'
                '            <VisualStateManager.VisualStateGroups>\n'
                '              <VisualStateGroup x:Name="G">\n'
                '                <VisualState x:Name="S">\n'
                '                  <VisualState.Setters>\n'
                '                    <Setter Target="P.Data" Value="M0,0 Q10" />\n'
                '                  </VisualState.Setters>\n'
                '                </VisualState>\n'
                '              </VisualStateGroup>\n'
                '            </VisualStateManager.VisualStateGroups>\n'
                '            <Path x:Name="P" Data="M0,0 L1,1" />\n'
                '          </Grid>\n'
                '        </ControlTemplate>\n'
                '      </Setter.Value>\n'
                '    </Setter>\n'
                '  </Style>\n'
                '</ResourceDictionary>\n',
                encoding="utf-8",
            )
            p_bs = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "winui" / "templates.py"), "--parse-file", str(bad_setter)],
                capture_output=True, text=True,
            )
            self.assertNotEqual(p_bs.returncode, 0)
            self.assertIn("bad_setter.xaml:11:", p_bs.stderr + p_bs.stdout)

            # Refuse malformed StrokeDashArray, StrokeDashOffset, and StrokeDashCap (including bool literals and
            # signed 16.16 range overflows) with exact file:line.
            comp_bad = tpl_mod.Compiler()
            for prop, bad_val, ln_no in (
                ("StrokeDashArray", "-1,2", 19),
                ("StrokeDashArray", "True", 20),
                ("StrokeDashArray", "65536,1", 21),
                ("StrokeDashOffset", "bogus", 22),
                ("StrokeDashOffset", "True", 23),
                ("StrokeDashOffset", "65536", 24),
                ("StrokeDashOffset", "-65536", 25),
                ("StrokeDashCap", "BogusCap", 26),
                ("StrokeDashCap", "True", 27),
            ):
                with self.assertRaises(tpl_mod.TemplateError) as ctx_d:
                    comp_bad.parse_value(bad_val, prop, "dash.xaml", ln_no)
                self.assertIn(f"dash.xaml:{ln_no}:", str(ctx_d.exception))

            # Production validate_corpus_paths MUST refuse malformed out-of-target bindings and dash attributes
            # (not only literal geometry) with exact file:line, AND accept valid nested RelativeSource bindings.
            for tag_case, bad_xml, expect_line in (
                (
                    "malformed_binding",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{TemplateBinding Content" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "missing_template_binding_arg",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="M0,0 L8,8" StrokeDashArray="{TemplateBinding}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "invalid_template_binding_ident",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{TemplateBinding !!!}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "missing_theme_resource_key",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="M0,0 L8,8" StrokeDashArray="{ThemeResource}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "invalid_theme_resource_key",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="M0,0 L8,8" StrokeDashArray="{ThemeResource !!!}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "unbalanced_nested_binding",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Content, RelativeSource={RelativeSource TemplatedParent}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_unclosed_indexer",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Content[}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_empty_segment",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Content..Name}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_leading_dot",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=.Name}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_trailing_dot",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Name.}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_empty_indexer",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Content[]}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_unclosed_attached_prop",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=(Grid.Row}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_empty_path_value",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_trailing_comma",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Content,}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_duplicate_path_malformed_first",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Bad[, Path=Content}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_duplicate_path_valid_both",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=First, Path=Second}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_positional_plus_path",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding First, Path=Second}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_duplicate_mode",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Content, Mode=OneWay, Mode=TwoWay}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "binding_crossed_delimiters",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="{Binding Path=Content, TargetNullValue={[(}])}" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "quoted_gt_before_bad_attr_line",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Path Tag="Data=fake>"\n'
                    '        Data="{TemplateBinding !!!}" />\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "malformed_setter_binding",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Setter Target="Path.Data" Value="{TemplateBinding Content" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    3,
                ),
                (
                    "malformed_out_of_target_dash",
                    '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                    '  <Style TargetType="CheckBox">\n'
                    '    <Path Data="M0,0 L8,8"\n'
                    '          StrokeDashArray="bogus" />\n'
                    '  </Style>\n'
                    '</ResourceDictionary>\n',
                    4,
                ),
            ):
                fake_root = Path(td) / f"corpus_{tag_case}"
                base_file = fake_root / tpl_mod.PIN["base"]
                base_file.parent.mkdir(parents=True, exist_ok=True)
                base_file.write_text(bad_xml, encoding="utf-8")
                with self.assertRaises(tpl_mod.TemplateError, msg=tag_case) as ctx_c:
                    tpl_mod.validate_corpus_paths(fake_root)
                self.assertIn(f":{expect_line}:", str(ctx_c.exception), tag_case)

            # Nested RelativeSource TemplatedParent and valid structured property paths (dot, indexer, attached)
            # MUST be accepted by validate_corpus_paths.
            nested_root = Path(td) / "corpus_valid_nested_binding"
            nested_base = nested_root / tpl_mod.PIN["base"]
            nested_base.parent.mkdir(parents=True, exist_ok=True)
            nested_base.write_text(
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation">\n'
                '  <Style TargetType="CheckBox">\n'
                '    <Path Data="{Binding Path=Content, RelativeSource={RelativeSource TemplatedParent}}" />\n'
                '    <Path Data="{Binding Path=Items[0].Name}" />\n'
                '    <Path Data="{Binding Path=Items[0,1]}" />\n'
                '    <Path Data="{Binding Path=(Canvas.Left)}" />\n'
                '  </Style>\n'
                '</ResourceDictionary>\n',
                encoding="utf-8",
            )
            self.assertEqual(tpl_mod.validate_corpus_paths(nested_root), 4)

            # Verify live-golden theme-brush <Path> header tests/fixtures/path_theme_shots.h matches
            # tools/winui/templates.py compilation of tests/fixtures/path_theme_shots.xaml byte-for-byte.
            theme_hdr_text = (ROOT / "ui" / "theme_data.h").read_text(encoding="utf-8")
            theme_brushes = set(re.findall(r"\bIM_BRUSH_([A-Za-z0-9_]+)\b", theme_hdr_text))
            compiled_shots_h = tpl_mod.compile_fixture_header(
                ROOT / "tests" / "fixtures" / "path_theme_shots.xaml",
                "path_theme_shots",
                brushes=theme_brushes,
            )
            committed_shots_bytes = (ROOT / "tests" / "fixtures" / "path_theme_shots.h").read_bytes()
            self.assertEqual(
                committed_shots_bytes,
                compiled_shots_h.encode("utf-8"),
                "tests/fixtures/path_theme_shots.h drifted from tools/winui/templates.py compilation of path_theme_shots.xaml",
            )
            self.assertIn(b"IM_BRUSH_AccentButtonBorderBrush", committed_shots_bytes)

            # Compiler and runtime share one fixed-point representation (0.0000077 -> 1) and allow >16 dash entries.
            comp_ok = tpl_mod.Compiler()
            v_tiny = comp_ok.parse_value("0.0000077,1", "StrokeDashArray", "dash.xaml", 25)
            self.assertEqual(v_tiny["kind"], "IM_TVAL_DASH_ARRAY")
            self.assertEqual(v_tiny["b"], 2)
            self.assertEqual(comp_ok.dash_values[v_tiny["a"]], tpl_mod.parse_fixed("0.0000077", "dash.xaml", 25))
            self.assertEqual(comp_ok.dash_values[v_tiny["a"]], 1)
            v_long = comp_ok.parse_value(",".join(["1"] * 17), "StrokeDashArray", "dash.xaml", 26)
            self.assertEqual(v_long["kind"], "IM_TVAL_DASH_ARRAY")
            self.assertEqual(v_long["b"], 17)

            # 5. End-to-end compiler-to-pixels proof: compile real XAML <Path> templates through
            # templates.py emit(), link generated tables directly as default im_template_* tables with
            # libImpossibleUI.a (exercising production im_states_init with tables=NULL), execute the
            # Windows binary, and verify rendered pixels directly (including offset/round-cap/closed-seam
            # dashes and >16-entry dash arrays).
            dash17 = ",".join(["1"] * 17)
            e2e_xaml = (
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
                ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
                '  <Style x:Key="E2EPathStyle" TargetType="Button">\n'
                '    <Setter Property="Template">\n'
                '      <Setter.Value>\n'
                '        <ControlTemplate TargetType="Button">\n'
                '          <Grid>\n'
                '            <Path x:Name="CheckGlyph" Width="16" Height="16" Stretch="Fill" Fill="#FFFFFFFF"'
                ' Data="M0,123 L39,93 L124,164 L256,18 L295,49 L124,240 z" />\n'
                '            <Path Width="16" Height="16" Fill="#FF112233" Data="M2,2 L14,2 L14,14 L2,14 Z" />\n'
                '            <Path Width="16" Height="16" Stroke="#FFFF0000" Data="M2,2 L14,2 L14,14 L2,14 Z" />\n'
                '            <Path Width="40" Height="40" Stroke="#FF00FF00" StrokeThickness="4"'
                ' StrokeDashArray="3,2" StrokeDashOffset="1" StrokeDashCap="Round" StrokeLineJoin="Miter"'
                ' Data="M6,6 L32,6 L32,32 L6,32 Z" />\n'
                f'            <Path Width="40" Height="40" Stroke="#FF0080FF" StrokeThickness="2"'
                f' StrokeDashArray="{dash17}" StrokeDashOffset="0" StrokeDashCap="Flat"'
                ' Data="M2,10 L38,10" />\n'
                '          </Grid>\n'
                '        </ControlTemplate>\n'
                '      </Setter.Value>\n'
                '    </Setter>\n'
                '  </Style>\n'
                '</ResourceDictionary>\n'
            )
            doc = tpl_mod.parse_xaml(e2e_xaml, "e2e_path.xaml")
            comp = tpl_mod.Compiler()
            comp.compile_style(doc.children[0], enum_id="IM_TPL_E2E_PATH")
            emitted = tpl_mod.emit(comp)
            self.assertIn("im_template_path_segs", emitted["template_data.c"])
            self.assertIn("im_template_path_seg_count", emitted["template_data.c"])
            self.assertIn("im_template_dash_values", emitted["template_data.c"])
            self.assertIn("im_template_dash_value_count", emitted["template_data.c"])

            cc = None
            for comp_cmake in sorted((BUILD / "CMakeFiles").glob("*/CMakeCCompiler.cmake")):
                for ln in comp_cmake.read_text(encoding="utf-8", errors="ignore").splitlines():
                    if ln.startswith('set(CMAKE_C_COMPILER "') and ln.endswith('")'):
                        cand = ln[len('set(CMAKE_C_COMPILER "'):-2]
                        if Path(cand).is_file():
                            cc = cand
                            break
                if cc:
                    break
            if cc is None and (BUILD / "CMakeCache.txt").is_file():
                for ln in (BUILD / "CMakeCache.txt").read_text(encoding="utf-8", errors="ignore").splitlines():
                    if ln.startswith("CMAKE_C_COMPILER:FILEPATH="):
                        cand = ln.split("=", 1)[1].strip()
                        if Path(cand).is_file():
                            cc = cand
                            break
            if cc is None:
                for cand in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}"):
                    if cand.is_file():
                        cc = str(cand)
                        break
            self.assertIsNotNone(cc, f"C compiler not found in {BUILD}")
            self.assertTrue((BUILD / "libImpossibleUI.a").is_file(), f"missing {BUILD / 'libImpossibleUI.a'}")

            # Write generated template_data.{h,c} alongside a temp copy of ui/states.{h,c} so #include "template_data.h"
            # resolves to the generated header (activating IM_TEMPLATE_DATA_HAS_PATH_SEGS / IM_TEMPLATE_DATA_HAS_DASH_VALUES)
            # and production im_states_init(&sm, IM_TPL_E2E_PATH, &pal) (tables=NULL) installs both generated tables!
            (Path(td) / "template_data.h").write_text(emitted["template_data.h"], encoding="utf-8")
            (Path(td) / "template_data.c").write_text(emitted["template_data.c"], encoding="utf-8")
            for hdr in (ROOT / "ui").glob("*.h"):
                if hdr.name != "template_data.h":
                    shutil.copy2(hdr, Path(td) / hdr.name)
            shutil.copy2(ROOT / "ui" / "states.c", Path(td) / "states.c")
            driver_c = (
                '#include <windows.h>\n'
                '#include "layout.h"\n#include "path.h"\n#include "states.h"\n#include "tree.h"\n'
                'static void *a_alloc(void *c, size_t n){return HeapAlloc((HANDLE)c,0,n?n:1);}\n'
                'static void *a_realloc(void *c, void *p, size_t o, size_t n){(void)o;return p?HeapReAlloc((HANDLE)c,0,p,n?n:1):HeapAlloc((HANDLE)c,0,n?n:1);}\n'
                'static void a_free(void *c, void *p, size_t o){(void)o;if(p)HeapFree((HANDLE)c,0,p);}\n'
                'int mainCRTStartup(void){\n'
                '  im_allocator al={a_alloc,a_realloc,a_free,GetProcessHeap()};\n'
                '  im_palette pal; for(size_t i=0;i<sizeof(pal);i++)((uint8_t*)&pal)[i]=0;\n'
                '  im_tree tr; im_tree_init(&tr, al);\n'
                '  im_node *root=im_tree_instantiate_custom_template(&tr,&pal,&im_templates[0],im_template_setters,im_template_elements,im_template_props,"root");\n'
                '  if(!root) ExitProcess(1);\n'
                '  /* Exercise production im_states_init (tables=NULL) installing generated path_segs and dash_values! */\n'
                '  im_state_machine sm; im_states_init(&sm, IM_TPL_E2E_PATH, &pal);\n'
                '  if(sm.tables.path_segs != im_template_path_segs || sm.tables.path_seg_count != im_template_path_seg_count) ExitProcess(15);\n'
                '  if(sm.tables.dash_values != im_template_dash_values || sm.tables.dash_value_count != im_template_dash_value_count) ExitProcess(16);\n'
                '  im_states_apply_to_tree(&sm,root,0);\n'
                '  im_layout_run(&tr,root,40*IM_ONE,40*IM_ONE,IM_ONE);\n'
                '  im_node *g=root->children[0];\n'
                '  uint32_t pix[40*40]; im_surface s={pix,40,40,40,pal,IM_ONE,NULL,NULL,NULL,false};\n'
                '  for(int i=0;i<1600;i++) pix[i]=0;\n'
                '  if(!im_states_draw_path_node(&sm,g->children[0],&s,al,NULL,0)) ExitProcess(2);\n'
                '  int chk=0; for(int i=0;i<1600;i++) if(pix[i]) chk++;\n'
                '  if(chk<=20) ExitProcess(3);\n'
                '  for(int i=0;i<1600;i++) pix[i]=0;\n'
                '  if(!im_states_draw_path_node(&sm,g->children[1],&s,al,NULL,0)) ExitProcess(4);\n'
                '  if(pix[20*40+20]!=0x00112233u) ExitProcess(5);\n'
                '  for(int i=0;i<1600;i++) pix[i]=0;\n'
                '  if(!im_states_draw_path_node(&sm,g->children[2],&s,al,NULL,0)) ExitProcess(6);\n'
                '  int red=0; for(int i=0;i<1600;i++) if((pix[i]>>16)>100u && (pix[i]&0xFFu)==0u) red++;\n'
                '  if(red<=20) ExitProcess(7);\n'
                '  /* Child 3: 40x40 closed square (perimeter 104px, T=4, dash={3,2}->12px on/8px gap, offset=1->4px shift,\n'
                '     StrokeDashCap=Round, StrokeLineJoin=Miter). Closing corner (6,6) is ON on BOTH incoming (s=100..104)\n'
                '     and outgoing (s=0..8) legs, forming a sharp miter outer corner at (4,4)! */\n'
                '  for(int i=0;i<1600;i++) pix[i]=0;\n'
                '  if(!im_states_draw_path_node(&sm,g->children[3],&s,al,NULL,0)) ExitProcess(8);\n'
                '  /* (4,4) outer miter corner across closed seam (fails if closed seam renders separate caps): */\n'
                '  if(((pix[4*40+4]>>8)&0xFFu)<200u) ExitProcess(9);\n'
                '  /* (15,6) round dash cap past s=8 (x=14) (fails if StrokeDashCap=Round regresses to Flat): */\n'
                '  if(((pix[6*40+15]>>8)&0xFFu)<180u) ExitProcess(10);\n'
                '  /* (18,6) center of offset-shifted gap [14..22] (fails if StrokeDashOffset=1 regresses to 0 or solid): */\n'
                '  if(((pix[6*40+18]>>8)&0xFFu)!=0u) ExitProcess(11);\n'
                '  /* (25,6) second dash ON after gap: */\n'
                '  if(((pix[6*40+25]>>8)&0xFFu)<200u) ExitProcess(12);\n'
                '  /* Child 4: 17-entry StrokeDashArray renders both drawn dashes and empty gaps: */\n'
                '  for(int i=0;i<1600;i++) pix[i]=0;\n'
                '  if(!im_states_draw_path_node(&sm,g->children[4],&s,al,NULL,0)) ExitProcess(13);\n'
                '  int d17_on=0, d17_off=0;\n'
                '  for(int x=3;x<=36;x++){ uint32_t b=pix[10*40+x]&0xFFu; if(b>200u) d17_on++; else if(b==0u) d17_off++; }\n'
                '  if(d17_on<8 || d17_off<8) ExitProcess(14);\n'
                '  im_tree_destroy_subtree(&tr,root);\n'
                '  ExitProcess(0);\n'
                '}\n'
            )
            src_p = Path(td) / "e2e_path.c"
            exe_p = Path(td) / "e2e_path.exe"
            src_p.write_text(driver_c, encoding="utf-8")
            c_res = subprocess.run(
                [cc, "-std=gnu23", "-O2", "-ffreestanding", "-fno-stack-protector", "-mno-stack-arg-probe",
                 "-I", str(td), "-I", str(ROOT / "ui"), "-I", str(ROOT / "include"),
                 "-I", str(ROOT / "parts" / "image"), "-I", str(ROOT / "parts" / "unicode"),
                 str(src_p), str(Path(td) / "template_data.c"), str(Path(td) / "states.c"),
                 str(BUILD / "libImpossibleUI.a"), str(BUILD / "libImpossibleParts.a"), str(BUILD / "libImpossibleSDK.a"),
                 "-nostdlib", "-Wl,--gc-sections", "-Wl,-emainCRTStartup", "-lkernel32", "-o", str(exe_p)],
                capture_output=True, text=True,
            )
            self.assertEqual(c_res.returncode, 0, c_res.stdout + c_res.stderr)
            r_res = private_desktop.run([str(exe_p)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
            self.assertEqual(r_res.returncode, 0, f"e2e compiled Path driver exited {r_res.returncode}")

    def test_remaining_panels_oracles_and_rtl(self):
        exe = BUILD / "test" / "test-panels.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_panels: ALL PASSED", res.stdout)

        def layout_round(val_fx, scale_fx):
            if scale_fx == 65536:
                return ((val_fx + 32768) >> 16) * 65536
            px = (val_fx * scale_fx + (1 << 31)) >> 32
            num = px * 65536 * 65536
            half = scale_fx // 2
            return (num + half) // scale_fx if num >= 0 else -((-num + half) // scale_fx)

        # 1. Independent UniformGrid 5-scale oracle (2x3, FirstColumn=1, RowSpacing=4, ColSpacing=6, Pad=2, 120x60).
        ugrid_scales = 0
        for line in res.stdout.splitlines():
            if line.startswith("UGRID "):
                toks = [int(x) for x in line.split()[1:]]
                sc = toks[0]
                ugrid_scales += 1
                pad = 2 * 65536
                inner_w = 120 * 65536 - 2 * pad
                inner_h = 60 * 65536 - 2 * pad
                cell_w = (inner_w - 2 * 6 * 65536) // 3
                cell_h = (inner_h - 4 * 65536) // 2
                for k in range(6):
                    gl, gt, gr, gb = toks[1 + 4 * k: 5 + 4 * k]
                    slot = 1 + k
                    if slot >= 6:
                        self.assertEqual((gl, gt, gr, gb), (0, 0, 0, 0))
                    else:
                        r, c = divmod(slot, 3)
                        ex = layout_round(pad + c * (cell_w + 6 * 65536), sc)
                        ey = layout_round(pad + r * (cell_h + 4 * 65536), sc)
                        ew = layout_round(cell_w, sc)
                        eh = layout_round(cell_h, sc)
                        self.assertEqual((gl, gt, gr - gl, gb - gt), (ex, ey, ew, eh), f"UGRID sc={sc} k={k}")
        self.assertEqual(ugrid_scales, 5)

        # 2. Independent WrapPanel oracle for ALL 200 random children (Horizontal, ItemSpacing=4, LineSpacing=6, Pad=(5,3,5,3), W=180).
        wrap_items = []
        for line in res.stdout.splitlines():
            if line.startswith("WRAP200 "):
                toks = [int(x) for x in line.split()[1:]]
                wrap_items.append(toks)
        self.assertEqual(len(wrap_items), 200)
        pad_l, pad_t, pad_r = 5 * 65536, 3 * 65536, 5 * 65536
        sp_u, sp_v, max_u = 4 * 65536, 6 * 65536, 180 * 65536
        pos_u, pos_v, row_v = pad_l, pad_t, 0
        row_items = []
        expected_wrap = {}
        for idx, vis, w, h, gl, gt, gr, gb in wrap_items:
            if vis != 0:
                expected_wrap[idx] = (0, 0, 0, 0)
                continue
            if row_items and pos_u + w + pad_r > max_u:
                au = pad_l
                for ridx, rw in row_items:
                    expected_wrap[ridx] = (au, pos_v, au + rw, pos_v + row_v)
                    au += rw + sp_u
                pos_u = pad_l
                pos_v += row_v + sp_v
                row_v = 0
                row_items = []
            if h > row_v:
                row_v = h
            row_items.append((idx, w))
            pos_u += w + sp_u
        if row_items:
            au = pad_l
            for ridx, rw in row_items:
                expected_wrap[ridx] = (au, pos_v, au + rw, pos_v + row_v)
                au += rw + sp_u
        for idx, vis, w, h, gl, gt, gr, gb in wrap_items:
            ex_l, ex_t, ex_r, ex_b = expected_wrap[idx]
            if vis != 0:
                self.assertEqual((gl, gt, gr, gb), (0, 0, 0, 0))
            else:
                # Child has Alignment=Start so its arranged width/height is its desired (w, h) inside the row slot.
                self.assertEqual((gl, gt, gr - gl, gb - gt), (ex_l, ex_t, w, h), f"WRAP200 idx={idx}")

        # 2b. Independent five-scale WrapPanel narrower-arrange reflow oracle (5 scales x 200 children = 1,000 rows).
        wrap5_by_scale = {}
        for line in res.stdout.splitlines():
            if line.startswith("WRAP5 "):
                toks = [int(x) for x in line.split()[1:]]
                wrap5_by_scale.setdefault(toks[0], []).append(toks[1:])
        self.assertEqual(len(wrap5_by_scale), 5)
        for sc, rows in wrap5_by_scale.items():
            self.assertEqual(len(rows), 200)
            p_l = 5 * 65536
            p_t = 3 * 65536
            p_r = 5 * 65536
            s_u = 4 * 65536
            s_v = 6 * 65536
            max_u = layout_round(90 * 65536, sc)
            pos_u = p_l
            pos_v = p_t
            line_v = 0
            line_items = []
            exp5 = {}
            for idx, vis, w, h, gl, gt, gr, gb in rows:
                if vis != 0:
                    exp5[idx] = (0, 0, 0, 0)
                    continue
                rw = layout_round(w, sc)
                rh = layout_round(h, sc)
                if line_items and pos_u + rw + p_r > max_u:
                    au = p_l
                    for ridx, r_w, r_h in line_items:
                        exp5[ridx] = (layout_round(au, sc), layout_round(pos_v, sc), r_w, r_h)
                        au += r_w + s_u
                    pos_v += line_v + s_v
                    pos_u = p_l
                    line_v = 0
                    line_items = []
                if rh > line_v:
                    line_v = rh
                line_items.append((idx, rw, rh))
                pos_u += rw + s_u
            if line_items:
                au = p_l
                for ridx, r_w, r_h in line_items:
                    exp5[ridx] = (layout_round(au, sc), layout_round(pos_v, sc), r_w, r_h)
                    au += r_w + s_u
            for idx, vis, w, h, gl, gt, gr, gb in rows:
                if vis != 0:
                    self.assertEqual((gl, gt, gr, gb), (0, 0, 0, 0))
                else:
                    self.assertEqual((gl, gt, gr - gl, gb - gt), exp5[idx], f"WRAP5 sc={sc} idx={idx}")

        # 3. Independent VariableSizedWrapGrid occupancy-map oracle for ALL 200 random span lists.
        vswg_count = 0
        for line in res.stdout.splitlines():
            if line.startswith("VSWG200 "):
                left_s, right_s = line.split(" : ")
                lt = [int(x) for x in left_s.split()[1:]]
                rt = [int(x) for x in right_s.split()]
                _li, ori, max_rc, cnt = lt[0], lt[1], lt[2], lt[3]
                spans = [(lt[4 + 2 * k], lt[5 + 2 * k]) for k in range(cnt)]
                horiz = (ori == 1)
                iw, ih = 20 * 65536, 15 * 65536
                main_cell = iw if horiz else ih
                cross_cell = ih if horiz else iw
                sum_is = sum(max(1, cs if horiz else rs) for rs, cs in spans)
                sum_ls = sum(max(1, rs if horiz else cs) for rs, cs in spans)
                items_per_line = min(sum_is, max(1, (200 * 65536) // main_cell), max_rc)
                max_lines = min(sum_ls, max(1, (200 * 65536) // cross_cell))
                occ = set()
                cur_line, cur_item = 0, 0
                full = False
                for k, (rs, cs) in enumerate(spans):
                    raw_rs = rs if rs > 0 else 1
                    raw_cs = cs if cs > 0 else 1
                    raw_ispan = raw_cs if horiz else raw_rs
                    raw_lspan = raw_rs if horiz else raw_cs
                    ispan = min(raw_ispan, items_per_line)
                    lspan = min(raw_lspan, max_lines)
                    placed = False
                    if not full:
                        while cur_line + lspan <= max_lines:
                            if cur_item + ispan > items_per_line:
                                cur_line += 1
                                cur_item = 0
                                continue
                            if all((cur_line + dl, cur_item + di) not in occ for dl in range(lspan) for di in range(ispan)):
                                placed = True
                                break
                            cur_item += 1
                        if not placed:
                            full = True
                    got = tuple(rt[4 * k: 4 * k + 4])
                    if not placed:
                        self.assertEqual(got, (0, 0, 0, 0), f"VSWG200 overflow list={_li} k={k}")
                        continue
                    for dl in range(lspan):
                        for di in range(ispan):
                            occ.add((cur_line + dl, cur_item + di))
                    draw_ispan = ispan
                    if cur_item == 0 and raw_ispan > items_per_line:
                        max_draw = (200 * 65536) // main_cell
                        if max_draw > draw_ispan:
                            draw_ispan = min(raw_ispan, max_draw)
                    col = cur_item if horiz else cur_line
                    row = cur_line if horiz else cur_item
                    cw = (draw_ispan if horiz else lspan) * iw
                    ch = (lspan if horiz else draw_ispan) * ih
                    ex = (col * iw, row * ih, col * iw + cw, row * ih + ch)
                    self.assertEqual(got, ex, f"VSWG200 list={_li} k={k}")
                    cur_item += ispan
                vswg_count += 1
        self.assertEqual(vswg_count, 200)

        # 4. Template compiler accepts all new panel elements/properties AND instantiating/running the compiled C template works!
        sys.path.insert(0, str(ROOT / "tools" / "winui"))
        import templates as tpl_mod
        panel_xaml = (
            '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
            ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
            '  <Style x:Key="PanelStyle" TargetType="Button">\n'
            '    <Setter Property="Template">\n'
            '      <Setter.Value>\n'
            '        <ControlTemplate TargetType="Button">\n'
            '          <RelativePanel Padding="4">\n'
            '            <Canvas x:Name="C" Width="40" Height="20" RelativePanel.AlignLeftWithPanel="True">\n'
            '              <Border x:Name="CB" Canvas.Left="5" Canvas.Top="6" Canvas.ZIndex="3" Width="10" Height="10" />\n'
            '            </Canvas>\n'
            '            <Viewbox Stretch="Uniform" StretchDirection="DownOnly" RelativePanel.RightOf="C">\n'
            '              <UniformGrid Rows="2" Columns="2" FirstColumn="1" />\n'
            '            </Viewbox>\n'
            '            <WrapPanel Orientation="Horizontal" ItemSpacing="4" LineSpacing="6" ItemsStretch="Last" />\n'
            '            <VariableSizedWrapGrid x:Name="VSWG" Width="100" Height="60" ItemWidth="20" ItemHeight="15" MaximumRowsOrColumns="3" HorizontalChildrenAlignment="Center" VerticalChildrenAlignment="Bottom">\n'
            '              <Border x:Name="Tile" VariableSizedWrapGrid.RowSpan="1" VariableSizedWrapGrid.ColumnSpan="1" />\n'
            '            </VariableSizedWrapGrid>\n'
            '            <ItemsWrapGrid ItemWidth="20" ItemHeight="20" GroupPadding="4" />\n'
            '          </RelativePanel>\n'
            '        </ControlTemplate>\n'
            '      </Setter.Value>\n'
            '    </Setter>\n'
            '  </Style>\n'
            '</ResourceDictionary>\n'
        )
        doc = tpl_mod.parse_xaml(panel_xaml, "panels_tpl.xaml")
        comp = tpl_mod.Compiler()
        comp.compile_style(doc.children[0], enum_id="IM_TPL_PANELS")
        tpl_mod.verify_fully_consumed(doc.children[0])
        self.assertGreaterEqual(len(comp.elements), 9)
        emitted = tpl_mod.emit(comp)
        cc = None
        for comp_cmake in sorted((BUILD / "CMakeFiles").glob("*/CMakeCCompiler.cmake")):
            for line in comp_cmake.read_text(encoding="utf-8", errors="ignore").splitlines():
                if line.startswith('set(CMAKE_C_COMPILER "') and line.endswith('")'):
                    cand = line[len('set(CMAKE_C_COMPILER "'):-2]
                    if Path(cand).is_file():
                        cc = cand
                        break
            if cc:
                break
        if cc is None:
            for cand in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}"):
                if cand.is_file():
                    cc = str(cand)
                    break
        self.assertIsNotNone(cc, f"C compiler not found in {BUILD}")
        with tempfile.TemporaryDirectory() as tmp:
            tp = Path(tmp)
            gen_c = emitted["template_data.c"].replace('#include "template.h"', "").replace(
                "const im_template im_templates[IM_TEMPLATE_COUNT]", "static const im_template p_templates[1]"
            )
            for sym in (
                "im_template_setters", "im_template_elements", "im_template_props",
                "im_template_groups", "im_template_states", "im_template_transitions",
                "im_template_anims", "im_template_keyframes", "im_template_path_segs",
            ):
                gen_c = gen_c.replace(sym, "p_" + sym[len("im_"):])
            (tp / "tpl_panels.c").write_text(gen_c, encoding="utf-8")
            (tp / "main.c").write_text(
                '#include <stdint.h>\n#include <stddef.h>\n#include "tree.h"\n#include "layout.h"\n'
                '#include "tpl_panels.c"\n'
                'static uint8_t mem[131072]; static size_t used = 0; static int alloc_calls = 0; static int fail_at = -1; static int live_allocs = 0;\n'
                'static void *al(void *c, size_t n){(void)c; alloc_calls++; if(fail_at==alloc_calls) return NULL; n=(n+7u)&~7u; if(used+n>sizeof(mem))return NULL; void *p=&mem[used]; used+=n; live_allocs++; return p;}\n'
                'static void *rl(void *c, void *p, size_t o, size_t n){void *q=al(c,n); if(!q)return NULL; if(p){for(size_t i=0;i<(o<n?o:n);i++)((uint8_t*)q)[i]=((uint8_t*)p)[i]; live_allocs--;} return q;}\n'
                'static void fr(void *c, void *p, size_t n){(void)c;(void)n; if(p) live_allocs--;}\n'
                'int main(void){\n'
                '  im_tree t; im_palette pal={IM_DARK,{0}}; im_allocator a={al,rl,fr,NULL};\n'
                '  if(!im_tree_init(&t,a)) return 1;\n'
                '  im_node *r=im_tree_instantiate_custom_template(&t,&pal,&p_templates[0],p_template_setters,p_template_elements,p_template_props,"P");\n'
                '  if(!r) return 2;\n'
                '  int total_allocs = alloc_calls;\n'
                '  t.root=r; im_layout_run(&t,r,200*IM_ONE,120*IM_ONE,IM_ONE);\n'
                '  im_node *cb=im_tree_find_by_name(r,"CB");\n'
                '  im_node *vswg=im_tree_find_by_name(r,"VSWG");\n'
                '  im_node *tile=im_tree_find_by_name(r,"Tile");\n'
                '  if(!cb || cb->absolute_rect.left != 9*IM_ONE || cb->absolute_rect.top != 10*IM_ONE) return 3;\n'
                '  if(!vswg || !tile) return 4;\n'
                '  /* Tile (20x15) inside VSWG (100x60) with HorizontalChildrenAlignment=Center & VerticalChildrenAlignment=Bottom -> offset (40,45) */\n'
                '  if(tile->absolute_rect.left - vswg->absolute_rect.left != 40*IM_ONE) return 5;\n'
                '  if(tile->absolute_rect.top - vswg->absolute_rect.top != 45*IM_ONE) return 6;\n'
                '  im_tree_destroy(&t);\n'
                '  if(live_allocs != 0) return 7;\n'
                '  /* R2-2: fail every single allocation (including RelativePanel.RightOf name copy) and verify NULL + zero leaks. */\n'
                '  for(int k=1; k<=total_allocs; k++){\n'
                '    used=0; alloc_calls=0; live_allocs=0; fail_at=k;\n'
                '    im_tree tf; im_tree_init(&tf,a);\n'
                '    im_node *rf=im_tree_instantiate_custom_template(&tf,&pal,&p_templates[0],p_template_setters,p_template_elements,p_template_props,"P");\n'
                '    if(rf) return 100 + k;\n'
                '    im_tree_destroy(&tf);\n'
                '    if(live_allocs != 0) return 200 + k;\n'
                '  }\n'
                '  return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            exe_p = tp / "panels_tpl_test.exe"
            comp_res = subprocess.run(
                [cc, "-std=gnu23", "-I", str(ROOT / "ui"), str(tp / "main.c"),
                 str(ROOT / "ui/tree.c"), str(ROOT / "ui/layout.c"), str(ROOT / "ui/panels.c"),
                 str(ROOT / "ui/transform.c"), str(ROOT / "ui/theme.c"),
                 str(ROOT / "ui/theme_data.c"), str(ROOT / "ui/template_data.c"),
                 str(ROOT / "ui/icon.c"), str(ROOT / "ui/icon_data.c"),
                 str(ROOT / "ui/path.c"), str(ROOT / "ui/draw.c"),
                 str(ROOT / "ui/layer.c"), str(ROOT / "ui/clip.c"),
                 "-o", str(exe_p)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp_res.returncode, 0, f"compile failed: {comp_res.stderr}")
            r_res = private_desktop.run([str(exe_p)], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)
            self.assertEqual(r_res.returncode, 0, f"compiled panel template failed rc={r_res.returncode}")

    def test_theme_resources_accent_and_contrast(self):
        exe = BUILD / "test" / "test-resources.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_resources: ALL PASSED", res.stdout)

        # Independent double-precision HSL oracle for all 1,000 derived accent colors.
        import colorsys

        def hsl_step_rgb(r8, g8, b8, dl):
            h, l, s = colorsys.rgb_to_hls(r8 / 255.0, g8 / 255.0, b8 / 255.0)
            tl = max(0.0, min(1.0, l + dl))
            rr, gg, bb = colorsys.hls_to_rgb(h, tl, s)
            return (int(round(rr * 255.0)), int(round(gg * 255.0)), int(round(bb * 255.0)))

        hsl_steps = (0.055, 0.190, 0.270, -0.055, -0.130, -0.210)
        accent_count = 0
        worst_err = 0
        a9_checked = False
        d7_checked = False
        win11_a9 = (0xFFB764CB, 0xFFDB9FE5, 0xFFF0C1F4, 0xFF8E3AA7, 0xFF692782, 0xFF3F0E59)
        win11_d7 = (0xFF0093FC, 0xFF61CCFF, 0xFF9AEBFF, 0xFF005FBA, 0xFF003F95, 0xFF001A6A)
        for line in res.stdout.splitlines():
            if line.startswith("ACCENT "):
                vals = [int(x) for x in line.split()[1:]]
                base = vals[0]
                r, g, b = (base >> 16) & 255, (base >> 8) & 255, base & 255
                for si, dl in enumerate(hsl_steps):
                    wr, wg, wb = hsl_step_rgb(r, g, b, dl)
                    got = vals[1 + si]
                    gr, gg, gb = (got >> 16) & 255, (got >> 8) & 255, got & 255
                    err = max(abs(gr - wr), abs(gg - wg), abs(gb - wb))
                    if err > worst_err:
                        worst_err = err
                    self.assertLessEqual(err, 1, f"ACCENT base={base:#08x} shade={si} got=({gr},{gg},{gb}) want=({wr},{wg},{wb})")
                if (base & 0xFFFFFF) == 0xA94DC1:
                    a9_checked = True
                    a9_err = 0
                    for si in range(6):
                        got, ref = vals[1 + si], win11_a9[si]
                        for sh in (0, 8, 16):
                            a9_err = max(a9_err, abs(((got >> sh) & 255) - ((ref >> sh) & 255)))
                    self.assertLessEqual(a9_err, 45, f"#A94DC1 family drifted by {a9_err}/255")
                if (base & 0xFFFFFF) == 0x0078D7:
                    d7_checked = True
                    d7_err = 0
                    for si in range(6):
                        got, ref = vals[1 + si], win11_d7[si]
                        for sh in (0, 8, 16):
                            d7_err = max(d7_err, abs(((got >> sh) & 255) - ((ref >> sh) & 255)))
                    self.assertLessEqual(d7_err, 60, f"#0078D7 family drifted by {d7_err}/255")
                accent_count += 1
        self.assertEqual(accent_count, 1000)
        self.assertTrue(a9_checked, "#A94DC1 Windows 11 family was not checked")
        self.assertTrue(d7_checked, "#0078D7 Windows 11 family was not checked")

        # Verify --derive-corpus matches all 8 captured Windows 11 normalized accent families within <= 60/255.
        captured_win11 = [
            (0x3F3F3F, (0x4C4C4C, 0x595959, 0x6B6B6B, 0x333333, 0x262626, 0x141414)),
            (0xBFBFBF, (0xCCCCCC, 0xD8D8D8, 0xEAEAEA, 0xB2B2B2, 0xA5A5A5, 0x939393)),
            (0xF40000, (0xFF150B, 0xFF6545, 0xFF9267, 0xD20000, 0xA80000, 0x770000)),
            (0x009200, (0x03AE00, 0x13F800, 0x39FF23, 0x007A00, 0x005B00, 0x003800)),
            (0x6C3EFF, (0x8455FF, 0xC191FF, 0xE5B3FF, 0x481CFF, 0x1F00F0, 0x0900BE)),
            (0xA94DC1, (0xB764CB, 0xDB9FE5, 0xF0C1F4, 0x8E3AA7, 0x692782, 0x3F0E59)),
            (0x0078D7, (0x0093FC, 0x61CCFF, 0x9AEBFF, 0x005FBA, 0x003F95, 0x001A6A)),
            (0x737E00, (0x8E9900, 0xDAE000, 0xFDFF09, 0x616400, 0x4B4300, 0x311C00)),
        ]
        with tempfile.TemporaryDirectory() as td_dc:
            dc_file = Path(td_dc) / "bases.txt"
            dc_file.write_text("\n".join(f"{b:06X}" for b, _ in captured_win11) + "\n", encoding="utf-8")
            dc_arg = str(dc_file)
            if os.name != "nt":
                dc_arg = subprocess.check_output(["wslpath", "-w", dc_arg], text=True).strip()
            r_dc = subprocess.run([str(exe), f"--derive-corpus={dc_arg}"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
            self.assertEqual(r_dc.returncode, 0, r_dc.stdout + r_dc.stderr)
            dc_lines = [ln for ln in r_dc.stdout.splitlines() if ln.startswith("DERIVE ")]
            self.assertEqual(len(dc_lines), len(captured_win11))
            for (exp_base, win_shades), ln in zip(captured_win11, dc_lines):
                vals = [int(x) for x in ln.split()[1:]]
                self.assertEqual(vals[0], exp_base)
                fam_max = max(
                    abs(((vals[1 + si] >> sh) & 255) - ((win_shades[si] >> sh) & 255))
                    for si in range(6) for sh in (0, 8, 16)
                )
                self.assertLessEqual(fam_max, 60, f"captured Win11 family #{exp_base:06X} drifted by {fam_max}/255")

        # Verify --check-os-accent enforces its tolerance bound (passes on real families, fails non-zero on drifted shades).
        good_a9 = "FFA94DC1,FFB763CB,FFDB9EE5,FFF0C0F4,FF8E3AA7,FF692782,FF400E59"
        r_good = subprocess.run([str(exe), f"--check-os-accent={good_a9}"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(r_good.returncode, 0, r_good.stdout + r_good.stderr)
        self.assertIn("OS_ACCENT_WORST=", r_good.stdout)
        bad_a9 = "FFA94DC1,FFFFFFFF,FFFFFFFF,FFFFFFFF,FF000000,FF000000,FF000000"
        r_bad = subprocess.run([str(exe), f"--check-os-accent={bad_a9}"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(r_bad.returncode, 7, f"expected out-of-tolerance OS accent to fail with rc=7, got {r_bad.returncode}: {r_bad.stdout}")

        # Verify --live-contrast renders 4 distinct 280x104 BGRA frames for the 4 built-in Windows contrast presets.
        hc_presets = [
            "FF202020,FFFFFFFF,FF202020,FFFFFFFF,FF8EE3F0,FF263B50,FF75E9FC,FFA6A6A6",  # Aquatic (hcblack)
            "FFFFFAEF,FF3D3D3D,FFFFFAEF,FF202020,FF903909,FFFFF5E3,FF1C5E75,FF676767",  # Desert (hcwhite)
            "FF2D3236,FFFFFFFF,FF2D3236,FFB6F6F0,FFA1BFDE,FF212D3B,FF70EBDE,FFA6A6A6",  # Dusk (hc1)
            "FF000000,FFFFFFFF,FF000000,FFFFEE32,FFD6B4FD,FF2B2B2B,FF8080FF,FFA6A6A6",  # Night Sky (hc2)
        ]
        hc_frames = []
        for csv in hc_presets:
            buf = subprocess.check_output([str(exe), f"--live-contrast={csv}"], stdin=subprocess.DEVNULL)
            self.assertEqual(len(buf), 280 * 104 * 4)
            hc_frames.append(buf)
        self.assertEqual(len(set(hc_frames)), 4, "all 4 built-in contrast presets must render distinct frames")

        # Verify --live-shots emits 2 exact 160x64 BGRA frames where Light-panel Button differs from Dark sibling.
        raw = subprocess.check_output([str(exe), "--live-shots"], stdin=subprocess.DEVNULL)
        self.assertEqual(len(raw), 2 * 160 * 64 * 4)
        self.assertNotEqual(raw[:160 * 64 * 4], raw[160 * 64 * 4:])

        # Verify generated theme_data.{h,c} matches pinned WinUI checkout when cached locally.
        winui_cache = Path.home() / ".cache/impossible-sdk/winui"
        if (winui_cache / ".git").exists():
            chk = subprocess.run(
                [sys.executable, str(ROOT / "tools/winui/resources.py"), str(winui_cache), "--check"],
                capture_output=True, text=True,
            )
            self.assertEqual(chk.returncode, 0, chk.stdout + chk.stderr)

        # Regression: sync_window_palette retains whole complete snapshot on partial accent fallback
        # (even when mode changes simultaneously), and forces full-client invalidation on transparency change
        # even when the IM_THEME_CHANGED handler records partial control damage.
        cc = None
        for cand in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}"):
            if cand.exists():
                cc = str(cand)
                break
        self.assertIsNotNone(cc, "missing llvm-mingw clang")
        with tempfile.TemporaryDirectory() as td:
            tp = Path(td)
            (tp / "win_sync_test.c").write_text(
                '#include <windows.h>\n'
                'static int g_inval_full = 0;\n'
                'static BOOL fake_inval(HWND h, const RECT *r, BOOL e) { (void)h; (void)e; if (!r) g_inval_full++; return TRUE; }\n'
                '#define InvalidateRect fake_inval\n'
                '#include "window.c"\n'
                '#undef InvalidateRect\n'
                'static im_palette g_next_pal;\n'
                'static bool g_next_trans = true;\n'
                'static bool g_next_fb = false;\n'
                'static bool g_next_ok = true;\n'
                'bool im_win_is_high_contrast_with_ops(const im_win_appearance_ops *ops, bool *out_hc) {\n'
                '    (void)ops;\n'
                '    if (out_hc) *out_hc = false;\n'
                '    return true;\n'
                '}\n'
                'bool im_win_read_appearance_with_ops(const im_win_appearance_ops *ops, im_appearance *out, bool *out_fb) {\n'
                '    (void)ops;\n'
                '    if (!g_next_ok) return false;\n'
                '    memset(out, 0, sizeof(*out));\n'
                '    out->palette = g_next_pal;\n'
                '    out->transparency_enabled = g_next_trans;\n'
                '    out->text_scale_percent = 100u;\n'
                '    out->caret_blink_ms = 530u;\n'
                '    out->double_click_ms = 500u;\n'
                '    out->scroll_lines = 3u;\n'
                '    if (out_fb) *out_fb = g_next_fb;\n'
                '    return true;\n'
                '}\n'
                'HCURSOR im_win_cursor_for_kind(int k) { (void)k; return NULL; }\n'
                'bool im_number_format_read(im_number_format *out) { (void)out; return false; }\n'
                'bool im_win_number_format_equal(const im_number_format *a, const im_number_format *b) { return a == b; }\n'
                'void im_win_popup_dismiss_for_owner(im_window *o) { (void)o; }\n'
                'bool im_win_popup_is_owned_hwnd(const im_window *o, HWND h) { (void)o; (void)h; return false; }\n'
                'bool im_win_popup_any_captured(void) { return false; }\n'
                'bool im_win_popup_select_native_monitor(const im_win_popup_monitor_ops *ops, int32_t l, int32_t t, int32_t r, int32_t b, HMONITOR *om, RECT *ow) { (void)ops; (void)l; (void)t; (void)r; (void)b; (void)om; (void)ow; return false; }\n'
                'bool im_win_pointer_decode_message(void *h, uint32_t m, uintptr_t w, intptr_t l, uint32_t mo, im_event *e) {\n'
                '    (void)h; (void)m; (void)w; (void)l; (void)mo; (void)e; return false;\n'
                '}\n'
                'static int g_events = 0;\n'
                'static bool g_partial_dmg = false;\n'
                'static bool on_ev(im_window *w, const im_event *ev) {\n'
                '    if (ev->kind == IM_THEME_CHANGED) {\n'
                '        g_events++;\n'
                '        if (g_partial_dmg) im_window_invalidate(w, 0, 0, 10, 10);\n'
                '        return true;\n'
                '    }\n'
                '    return false;\n'
                '}\n'
                'int main(void) {\n'
                '    im_window_state st = {0};\n'
                '    im_window w = { .width = 100, .height = 100, .event = on_ev, .state = &st };\n'
                '    HWND fake_hwnd = (HWND)(uintptr_t)1;\n'
                '    /* 1. Initial complete Dark snapshot. */\n'
                '    g_next_pal = (im_palette){ .theme = IM_DARK };\n'
                '    g_next_pal.slot[IM_SLOT_ACCENT] = 0xFF112233u;\n'
                '    g_next_trans = true; g_next_fb = false; g_next_ok = true;\n'
                '    if (!sync_window_palette(&w, fake_hwnd, false)) return 1;\n'
                '    if (!st.has_palette || st.last_palette.theme != IM_DARK || st.last_palette.slot[IM_SLOT_ACCENT] != 0xFF112233u) return 2;\n'
                '    /* 2. Mode switches to Light AND accent falls back (partial refresh): must retain whole Dark snapshot. */\n'
                '    g_next_pal.theme = IM_LIGHT;\n'
                '    g_next_pal.slot[IM_SLOT_ACCENT] = 0xFF445566u;\n'
                '    g_next_fb = true;\n'
                '    if (sync_window_palette(&w, fake_hwnd, true)) return 3;\n'
                '    if (st.last_palette.theme != IM_DARK || st.last_palette.slot[IM_SLOT_ACCENT] != 0xFF112233u) return 4;\n'
                '    if (!st.palette_retry_pending || g_events != 0) return 5;\n'
                '    /* 3. Retry recovers complete Light snapshot: publishes atomically and fires IM_THEME_CHANGED. */\n'
                '    g_next_fb = false;\n'
                '    if (!sync_window_palette(&w, fake_hwnd, true)) return 6;\n'
                '    if (st.last_palette.theme != IM_LIGHT || st.last_palette.slot[IM_SLOT_ACCENT] != 0xFF445566u) return 7;\n'
                '    if (st.palette_retry_pending || g_events != 1) return 8;\n'
                '    /* 4. Transparency toggle with partial control damage still forces full-client invalidation. */\n'
                '    g_partial_dmg = true; g_next_trans = false; g_inval_full = 0;\n'
                '    if (!sync_window_palette(&w, fake_hwnd, true)) return 9;\n'
                '    if (!w.pending_overflow || g_inval_full != 1 || g_events != 2) return 10;\n'
                '    /* 5. Fallback startup -> equal-value complete recovery clears last_accent_fallback with zero damage,\n'
                '          so a later mode change + accent fallback retains the complete snapshot. */\n'
                '    im_window_state st2 = {0};\n'
                '    im_window w2 = { .width = 100, .height = 100, .event = on_ev, .state = &st2 };\n'
                '    g_events = 0; g_inval_full = 0; g_partial_dmg = false;\n'
                '    g_next_pal = (im_palette){ .theme = IM_DARK };\n'
                '    g_next_pal.slot[IM_SLOT_ACCENT] = 0xFF778899u;\n'
                '    g_next_trans = true; g_next_fb = true; g_next_ok = true;\n'
                '    if (!sync_window_palette(&w2, fake_hwnd, false)) return 11;\n'
                '    if (!st2.last_accent_fallback || !st2.palette_retry_pending) return 12;\n'
                '    g_next_fb = false;\n'
                '    if (sync_window_palette(&w2, fake_hwnd, true)) return 13;\n'
                '    if (st2.last_accent_fallback || st2.palette_retry_pending || g_events != 0 || g_inval_full != 0) return 14;\n'
                '    g_next_pal.theme = IM_LIGHT; g_next_pal.slot[IM_SLOT_ACCENT] = 0xFFAABBCCu; g_next_fb = true;\n'
                '    if (sync_window_palette(&w2, fake_hwnd, true)) return 15;\n'
                '    if (st2.last_palette.theme != IM_DARK || st2.last_palette.slot[IM_SLOT_ACCENT] != 0xFF778899u) return 16;\n'
                '    if (!st2.palette_retry_pending || g_events != 0) return 17;\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            exe_ws = tp / "win_sync_test.exe"
            comp_ws = subprocess.run(
                [cc, "-std=gnu23", "-DUNICODE", "-D_UNICODE", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX",
                 "-DWINVER=0x0A00", "-D_WIN32_WINNT=0x0A00",
                 "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"), "-I", str(ROOT / "src"),
                 str(tp / "win_sync_test.c"), str(ROOT / "ui/host.c"), str(ROOT / "ui/theme.c"), str(ROOT / "ui/theme_data.c"),
                 "-lgdi32", "-luser32", "-ldwmapi", "-o", str(exe_ws)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp_ws.returncode, 0, f"win_sync_test compile failed: {comp_ws.stderr}")
            r_ws = private_desktop.run([str(exe_ws)], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)
            self.assertEqual(r_ws.returncode, 0, f"win_sync_test failed rc={r_ws.returncode}")

    def test_theme_transitions_pvl_interruptions_and_compiler(self):
        exe = BUILD / "test" / "test-transition.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_transition: ALL PASSED", res.stdout)

        # Independent source-precision double PVL + DrillIn + EntranceNavigation oracle for all 16 kinds x 10 fixed timestamps (<= 1 raw 16.16 unit).
        pvl_curve = (0.1, 0.9, 0.2, 1.0)
        drill_out_curve = (0.12, 0.0, 0.0, 1.0)
        dop_curve = (0.17, 0.17, 0.0, 1.0)
        nav_out_curve = (0.7, 0.0, 1.0, 0.5)
        # (delay_ms, move_dur, op_dur, fx, fy, ty, fs, ts, fo, to, ox, oy, move_curve, op_curve, discrete_op, ref_times)
        specs = [
            (0, 367, 167, 0.0, 28.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 0.0, pvl_curve, None, False, (0, 20, 40, 80, 120, 167, 220, 280, 330, 367)),
            (0, 167, 83, 0.0, 40.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 0.0, pvl_curve, None, False, (0, 15, 30, 45, 60, 83, 105, 130, 150, 167)),
            (0, 83, 83, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0, pvl_curve, None, False, (0, 9, 18, 27, 36, 45, 55, 65, 75, 83)),
            (0, 167, 167, 0.0, 0.0, 0.0, 55706 / 65536.0, 1.0, 0.0, 1.0, 0.5, 0.5, pvl_curve, None, False, (0, 18, 36, 54, 72, 90, 110, 130, 150, 167)),
            (0, 167, 167, 0.0, 0.0, 0.0, 1.0, 55706 / 65536.0, 1.0, 0.0, 0.5, 0.5, pvl_curve, None, False, (0, 18, 36, 54, 72, 90, 110, 130, 150, 167)),
            (0, 367, 0, 80.0, -40.0, 0.0, 1.0, 1.0, 1.0, 1.0, 0.0, 0.0, pvl_curve, None, False, (0, 40, 80, 120, 160, 200, 240, 280, 320, 367)),
            (0, 200, 0, 80.0, -40.0, 0.0, 1.0, 1.0, 1.0, 1.0, 0.0, 0.0, pvl_curve, None, False, (0, 22, 44, 66, 88, 110, 132, 155, 178, 200)),
            (0, 367, 167, 0.0, 28.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 0.0, pvl_curve, None, False, (0, 20, 40, 80, 120, 167, 220, 280, 330, 367)),
            (0, 783, 333, 0.0, 0.0, 0.0, 61604 / 65536.0, 1.0, 0.0, 1.0, 0.5, 0.5, pvl_curve, dop_curve, False, (0, 40, 80, 167, 250, 333, 450, 580, 700, 783)),
            (0, 333, 333, 0.0, 0.0, 0.0, 69468 / 65536.0, 1.0, 0.0, 1.0, 0.5, 0.5, drill_out_curve, dop_curve, False, (0, 33, 66, 100, 133, 167, 200, 240, 290, 333)),
            (0, 100, 100, 0.0, 0.0, 0.0, 1.0, 68157 / 65536.0, 1.0, 0.0, 0.5, 0.5, pvl_curve, dop_curve, False, (0, 10, 20, 30, 40, 50, 60, 75, 90, 100)),
            (0, 100, 100, 0.0, 0.0, 0.0, 1.0, 62915 / 65536.0, 1.0, 0.0, 0.5, 0.5, pvl_curve, dop_curve, False, (0, 10, 20, 30, 40, 50, 60, 75, 90, 100)),
            (150, 300, 0, 0.0, 140.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 0.0, pvl_curve, None, False, (0, 75, 150, 180, 210, 250, 300, 350, 400, 450)),
            (0, 0, 150, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0, nav_out_curve, nav_out_curve, False, (0, 15, 30, 45, 60, 75, 95, 115, 135, 150)),
            (150, 0, 300, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0, 1.0, 0.0, 0.0, pvl_curve, pvl_curve, False, (0, 75, 150, 180, 210, 250, 300, 350, 400, 450)),
            (0, 150, 0, 0.0, 0.0, 140.0, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0, nav_out_curve, None, True, (0, 15, 30, 45, 60, 75, 95, 115, 135, 150)),
        ]
        seen_pairs = set()
        for line in res.stdout.splitlines():
            if line.startswith("TRANS "):
                toks = [int(x) for x in line.split()[1:]]
                ki, dt, gx, gy, gsc, gop, gox, goy = toks
                seen_pairs.add((ki, dt))
                delay_ms, md, od, fx, fy, ty, fs, ts, fo, to, ox, oy, mcurve, ocurve, disc_op, _times = specs[ki]
                if dt < delay_ms:
                    wx, wy, wsc, wop = fx, fy, fs, fo
                else:
                    eff = dt - delay_ms
                    if md == 0 or eff >= md:
                        wx, wy, wsc = 0.0, ty, ts
                    else:
                        p = self._exact_bezier(*mcurve, eff / float(md))
                        wx = fx + (0.0 - fx) * p
                        wy = fy + (ty - fy) * p
                        wsc = fs + (ts - fs) * p
                    if disc_op:
                        wop = to if eff >= max(md, od) else fo
                    elif od == 0 or eff >= od:
                        wop = to
                    elif ocurve is not None:
                        op_p = self._exact_bezier(*ocurve, eff / float(od))
                        wop = fo + (to - fo) * op_p
                    else:
                        wop = fo + (to - fo) * (eff / float(od))
                # Q30 spline interpolation must agree with source-precision double oracle within 1 raw 16.16 unit on all channels.
                self.assertLessEqual(abs(gx - round(wx * 65536.0)), 1, f"TRANS ki={ki} dt={dt} x got={gx} want={round(wx * 65536.0)}")
                self.assertLessEqual(abs(gy - round(wy * 65536.0)), 1, f"TRANS ki={ki} dt={dt} y got={gy} want={round(wy * 65536.0)}")
                self.assertLessEqual(abs(gsc - round(wsc * 65536.0)), 1, f"TRANS ki={ki} dt={dt} scale got={gsc} want={round(wsc * 65536.0)}")
                self.assertLessEqual(abs(gop - round(wop * 65536.0)), 1, f"TRANS ki={ki} dt={dt} opacity got={gop} want={round(wop * 65536.0)}")
                self.assertEqual(gox, round(ox * 65536.0))
                self.assertEqual(goy, round(oy * 65536.0))
        expected_pairs = {(ki, dt) for ki, sp in enumerate(specs) for dt in sp[15]}
        self.assertEqual(seen_pairs, expected_pairs)

        # Verify template compiler accepts both explicit TransitionCollection and direct property-element syntaxes,
        # preserves distinct values/scopes on duplicate kinds, inventories the pinned corpus, and refuses invalid forms with exact file:line.
        sys.path.insert(0, str(ROOT / "tools" / "winui"))
        import templates as tpl_mod
        good_xaml = (
            '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
            ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
            '  <Style x:Key="TransStyle" TargetType="ListView">\n'
            '    <Setter Property="Template">\n'
            '      <Setter.Value>\n'
            '        <ControlTemplate TargetType="ListView">\n'
            '          <Grid>\n'
            '            <Grid.Transitions>\n'
            '              <EntranceThemeTransition FromHorizontalOffset="80" IsStaggeringEnabled="False" />\n'
            '              <NavigationThemeTransition>\n'
            '                <NavigationThemeTransition.DefaultNavigationTransitionInfo>\n'
            '                  <DrillInNavigationTransitionInfo />\n'
            '                </NavigationThemeTransition.DefaultNavigationTransitionInfo>\n'
            '              </NavigationThemeTransition>\n'
            '            </Grid.Transitions>\n'
            '            <Grid.ChildrenTransitions>\n'
            '              <TransitionCollection>\n'
            '                <EntranceThemeTransition FromHorizontalOffset="20" IsStaggeringEnabled="True" />\n'
            '                <RepositionThemeTransition IsStaggeringEnabled="False" />\n'
            '              </TransitionCollection>\n'
            '            </Grid.ChildrenTransitions>\n'
            '            <Border>\n'
            '              <Border.Transitions>\n'
            '                <PopupThemeTransition FromVerticalOffset="32" />\n'
            '                <ContentThemeTransition HorizontalOffset="24" VerticalOffset="0" />\n'
            '              </Border.Transitions>\n'
            '            </Border>\n'
            '          </Grid>\n'
            '        </ControlTemplate>\n'
            '      </Setter.Value>\n'
            '    </Setter>\n'
            '    <Setter Property="ItemContainerTransitions">\n'
            '      <Setter.Value>\n'
            '        <TransitionCollection>\n'
            '          <AddDeleteThemeTransition />\n'
            '          <ReorderThemeTransition />\n'
            '        </TransitionCollection>\n'
            '      </Setter.Value>\n'
            '    </Setter>\n'
            '  </Style>\n'
            '</ResourceDictionary>\n'
        )
        doc = tpl_mod.parse_xaml(good_xaml, "good_trans.xaml")
        comp = tpl_mod.Compiler()
        comp.compile_style(doc.children[0], enum_id="IM_TPL_TRANS")
        tpl_mod.verify_fully_consumed(doc.children[0])
        ent_elems = [e for e in comp.elements if e["kind"] == "IM_ELEM_ENTRANCE_THEME_TRANSITION"]
        self.assertEqual(len(ent_elems), 2)
        ent_props = [
            {comp.props[e["prop_start"] + p]["name"]: comp.props[e["prop_start"] + p]["value"] for p in range(e["prop_count"])}
            for e in ent_elems
        ]
        self.assertEqual(ent_props[0]["TransitionScope"]["text"], "Self")
        self.assertEqual(ent_props[0]["FromHorizontalOffset"]["a"], 80 * 65536)
        self.assertEqual(ent_props[0]["IsStaggeringEnabled"]["a"], 0)
        self.assertEqual(ent_props[1]["TransitionScope"]["text"], "Children")
        self.assertEqual(ent_props[1]["FromHorizontalOffset"]["a"], 20 * 65536)
        self.assertEqual(ent_props[1]["IsStaggeringEnabled"]["a"], 1)

        bad_cases = [
            ("unknown transition", good_xaml.replace("<ReorderThemeTransition />", "<BogusThemeTransition />"), "<BogusThemeTransition />"),
            ("non-transition in TransitionCollection", good_xaml.replace("<AddDeleteThemeTransition />", "<Border />"), "<Border />"),
            ("bad bool", good_xaml.replace('IsStaggeringEnabled="False"', 'IsStaggeringEnabled="maybe"', 1), 'IsStaggeringEnabled="maybe"'),
            ("overflow offset", good_xaml.replace('FromHorizontalOffset="80"', 'FromHorizontalOffset="40000"'), 'FromHorizontalOffset="40000"'),
            ("unsupported Slide nav info", good_xaml.replace("<DrillInNavigationTransitionInfo />", "<SlideNavigationTransitionInfo />"), "<SlideNavigationTransitionInfo />"),
            ("non-transition in direct property element", good_xaml.replace('<PopupThemeTransition FromVerticalOffset="32" />', "<Border />"), "<Border />"),
            ("invalid ItemContainerTransitions on Grid", good_xaml.replace("<Grid.ChildrenTransitions>", "<Grid.ItemContainerTransitions>").replace("</Grid.ChildrenTransitions>", "</Grid.ItemContainerTransitions>"), "<Grid.ItemContainerTransitions>"),
            ("invalid child inside EntranceThemeTransition", good_xaml.replace('<EntranceThemeTransition FromHorizontalOffset="80" IsStaggeringEnabled="False" />', '<EntranceThemeTransition FromHorizontalOffset="80" IsStaggeringEnabled="False"><Border /></EntranceThemeTransition>'), '<EntranceThemeTransition FromHorizontalOffset="80" IsStaggeringEnabled="False"><Border />'),
        ]
        for label, bx, needle in bad_cases:
            want_ln = next(i + 1 for i, ln in enumerate(bx.splitlines()) if needle in ln and (needle != "<Border />" or i > 20 or "TransitionCollection" in bx.splitlines()[i - 1]))
            bad_doc = tpl_mod.parse_xaml(bx, "bad_trans.xaml")
            bad_comp = tpl_mod.Compiler()
            with self.assertRaises(tpl_mod.TemplateError, msg=label) as ctx:
                bad_comp.compile_style(bad_doc.children[0], enum_id="IM_TPL_BAD_TRANS")
            self.assertIn(f"bad_trans.xaml:{want_ln}:", str(ctx.exception), label)

        winui_cache = Path.home() / ".cache/impossible-sdk/winui"
        self.assertTrue(
            (winui_cache / ".git").exists(),
            f"missing pinned WinUI checkout at {winui_cache}; run tools/winui/fetch.py first",
        )
        inv = tpl_mod.validate_corpus_transitions(winui_cache)
        self.assertEqual(len(inv), 12)
        self.assertEqual(
            {t for _rel, _ln, t in inv},
            {"AddDeleteThemeTransition", "ContentThemeTransition", "EntranceThemeTransition", "ReorderThemeTransition"},
        )
        # Cross-check exact per-track RegisterSplineKeyFrame bindings in pinned ThemeTransitions.cpp
        # so SDK and C# reference cannot swap scale vs opacity curves or share a wrong mapping.
        tt_src = subprocess.run(
            ["git", "-C", str(winui_cache), "show", f"{tpl_mod.PIN['commit']}:dxaml/phone/lib/ThemeTransitions.cpp"],
            capture_output=True, text=True, check=True,
        ).stdout
        drill_idx = tt_src.index("DrillInNavigationTransitionInfo::CreateStoryboards(")
        ent_idx = tt_src.index("EntranceNavigationTransitionInfo::CreateStoryboards(")
        drill_body = tt_src[drill_idx:ent_idx]
        ent_body = tt_src[ent_idx:ent_idx + 4500]
        # DrillIn BackNavigatingTo binds scaleCurveControlPoint1=(0.12,0.0) to spScaleXAnimation/spScaleYAnimation
        # and opacityCurveControlPoint1=(0.17,0.17) to spOpacityAnimation.
        back_to_idx = drill_body.index("NavigationTrigger_BackNavigatingTo")
        back_to_body = drill_body[back_to_idx:back_to_idx + 4500]
        for needle in (
            "scaleCurveControlPoint1 = { 0.12f, 0.0f }",
            "opacityCurveControlPoint1 = { 0.17f, 0.17f }",
            "RegisterSplineKeyFrame(spScaleXAnimation.Get(), 1.0, DrillInNavigationTransitionInfo::s_BackNavigatingToScaleDuration, scaleCurveControlPoint1, scaleCurveControlPoint2)",
            "RegisterSplineKeyFrame(spOpacityAnimation.Get(), 1.0, DrillInNavigationTransitionInfo::s_BackNavigatingToOpacityDuration, opacityCurveControlPoint1, opacityCurveControlPoint2)",
        ):
            self.assertIn(needle, back_to_body, f"DrillIn BackNavigatingTo missing {needle!r}")
        # EntranceNavigationTransitionInfo binds outControlPoint1/2 to spOpacityAnimation on NavigatingAway
        # and inControlPoint1/2 to spTranslateYAnimation on NavigatingTo.
        for needle in (
            "translationOffset = 140",
            "inControlPoint1 = { 0.1f, 0.9f }",
            "inControlPoint2 = { 0.2f, 1.0f }",
            "outControlPoint1 = { 0.7f, 0.0f }",
            "outControlPoint2 = { 1.0f, .5f }",
            "outDuration = 150",
            "inDuration = 300",
            "RegisterSplineKeyFrame(spOpacityAnimation.Get(), 0.0, outDuration, outControlPoint1, outControlPoint2)",
        ):
            self.assertIn(needle, ent_body, f"EntranceNavigationTransitionInfo missing {needle!r}")

    def test_drawing_speed_budgets_parity_and_scroll(self):
        exe = BUILD / "test" / "bench.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        p = subprocess.run([str(exe), "--verify-parity"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn("PARITY: OK", p.stdout)
        sc = private_desktop.run([str(exe), "--verify-scroll"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(sc.returncode, 0, sc.stdout + sc.stderr)
        self.assertIn("SCROLL: OK", sc.stdout)

        # Verify tools/bench.py --check passes against tests/budgets.json.
        b_ok = subprocess.run(
            [sys.executable, str(ROOT / "tools/bench.py"), "--exe", str(exe), "--check"],
            capture_output=True, text=True, stdin=subprocess.DEVNULL,
        )
        self.assertEqual(b_ok.returncode, 0, b_ok.stdout + b_ok.stderr)
        for scene in ("fill", "rounded", "shadow", "layers", "buttons_100"):
            self.assertIn(scene, b_ok.stdout)

        # Verify a planted slow path inside a measured scene fails against unchanged tests/budgets.json.
        b_slow = subprocess.run(
            [sys.executable, str(ROOT / "tools/bench.py"), "--exe", str(exe), "--check", "--plant-slow", "fill"],
            capture_output=True, text=True, stdin=subprocess.DEVNULL,
        )
        self.assertNotEqual(b_slow.returncode, 0, "planted slow fill unexpectedly passed budget check")
        self.assertIn("FAIL: fill:", b_slow.stderr)
        self.assertIn("cyc/px > budget", b_slow.stderr)

        # Verify tools/bench.py --check enforces the explicit MAX_OUTLIER_TRIALS=4 boundary:
        # 4 slow trials out of 21 pass; 5 slow trials ([10, 14, 10, 10]*5 + [10]), drifting, and bimodal over-budget fail.
        with tempfile.TemporaryDirectory() as td:
            fake = Path(td) / ("fake_bench.bat" if os.name == "nt" else "fake_bench.sh")
            lines = []
            for s in ("fill", "rounded", "shadow", "layers", "buttons_100"):
                for t in range(21):
                    if s == "rounded":
                        # Drift-only rejection: every trial is within 4% of full median (10.0),
                        # while half-to-half median drift is 8% (> 5%).
                        cyc = 960000 if t < 10 else (1000000 if t == 10 else 1040000)
                    elif s == "fill":
                        cyc = 2000000 if t < 3 else 4000000  # bimodal over-budget (median 40 > 25)
                    elif s == "shadow":
                        cyc = 1400000 if (t < 20 and t % 4 == 1) else 1000000  # 5 slow trials (MAX_OUTLIER_TRIALS + 1)
                    elif s == "layers":
                        cyc = 1000000 if (t % 2 == 0) else 3000000  # 10 slow trials
                    else:
                        cyc = 1400000 if t in (1, 5, 9, 13) else 1000000  # 4 slow trials (exact MAX_OUTLIER_TRIALS)
                    lines.append(f"SCENE {s} {t} {cyc} 100000 {cyc // 100}")
            if os.name == "nt":
                fake.write_text("@echo off\r\n" + "\r\n".join(f"echo {l}" for l in lines) + "\r\n", encoding="utf-8")
            else:
                fake.write_text("#!/bin/sh\n" + "\n".join(f"echo '{l}'" for l in lines) + "\n", encoding="utf-8")
                fake.chmod(0o755)
            b_uns = subprocess.run(
                [sys.executable, str(ROOT / "tools/bench.py"), "--exe", str(fake), "--check"],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertNotEqual(b_uns.returncode, 0, "unstable/bimodal measurement unexpectedly passed --check")
            self.assertIn("FAIL: rounded: unstable spread 8.00%", b_uns.stderr)
            self.assertIn("FAIL: shadow: unstable spread", b_uns.stderr)
            self.assertIn("FAIL: layers: unstable spread", b_uns.stderr)
            self.assertIn("FAIL: fill: 40.000 cyc/px > budget 25.000", b_uns.stderr)
            self.assertNotIn("FAIL: buttons_100:", b_uns.stderr)

            # Malformed budgets JSON (e.g. {"scenes": []}) must fail cleanly with filename, never AttributeError.
            bad_b = Path(td) / "bad_budgets.json"
            bad_b.write_text('{"scenes": []}\n', encoding="utf-8")
            b_mal = subprocess.run(
                [sys.executable, str(ROOT / "tools/bench.py"), "--exe", str(fake), "--check", "--budgets", str(bad_b)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertNotEqual(b_mal.returncode, 0)
            self.assertIn("bad_budgets.json", b_mal.stderr)
            self.assertNotIn("Traceback", b_mal.stderr)

            # Explicit IMPOSSIBLE_BUILD must be authoritative and never fall back to build/linux/test/bench.exe.
            empty_build = Path(td) / "empty_build"
            empty_build.mkdir()
            env_empty = {**os.environ, "IMPOSSIBLE_BUILD": str(empty_build)}
            b_env = subprocess.run(
                [sys.executable, str(ROOT / "tools/bench.py"), "--check"],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, env=env_empty,
            )
            self.assertNotEqual(b_env.returncode, 0, "IMPOSSIBLE_BUILD fell back to default build/ bench.exe")
            self.assertIn("IMPOSSIBLE_BUILD", b_env.stderr)

        # Verify parts.json names ui/simd/draw_sse2.c as optional (not in portable sources).
        parts_doc = json.loads((ROOT / "parts.json").read_text(encoding="utf-8"))
        ui_part = next(p for p in parts_doc["parts"] if p["name"] == "ui")
        self.assertIn("ui/simd/draw_sse2.c", ui_part.get("optional", []))
        self.assertNotIn("ui/simd/draw_sse2.c", ui_part.get("sources", []))

    def test_shadows_and_materials_cache_and_fallbacks(self):
        exe = BUILD / "test" / "test-shadow-material.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_shadow_material: ALL PASSED", res.stdout)

    def test_six_elevation_shadows_match_a_double_precision_gaussian(self):
        """D01 T01 s12: every pixel on the four centre lines leaving a caster, at Translation.Z 2, 4, 8, 16, 32 and
        128, at 100% and 200%, in Light and Dark, is within 3 of 255 of WinUI's drop-shadow pipeline computed in
        double precision: the pinned DropShadowRecipe; per layer a 64 DIP square inset by one pixel, offset down,
        blurred by a Gaussian of standard deviation (radius + 1) / 3 on a surface padded by the recipe insets
        (pinned HWCompNodeWinRT.cpp CreateDropShadowVisual and MakeDropShadow); ambient under directional; a nine-grid
        stretch to the element plus insets with bilinear sampling; the element inset by one pixel cut out. The live
        test test_live_theme_shadow_elevations_match_sdk holds the same pixels against real WinUI."""
        import math

        exe = BUILD / "test" / "test-shadow-material.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        def recipe(z, dark):
            elev = min(64.0, z / 2)
            if elev < 2:
                amb_r, amb_dy, a8, d8 = 2.0, 0.0, 0, 0
            elif elev <= 16:
                op_d = min(elev / 100 + 0.06, 0.14) if not dark else 0.26
                amb_r, amb_dy, a8, d8 = 2.0, 0.0, 0, int(op_d * 255)
            else:
                op_a, op_d = (0.37, 0.37) if dark else (0.15, 0.19)
                amb_r, amb_dy, a8, d8 = elev / 3, 2.0, int(op_a * 255), int(op_d * 255)
            dir_r, dir_dy = elev, elev / 2
            ins = (math.ceil(max(amb_r, dir_r)), math.ceil(max(amb_r - amb_dy, dir_r - dir_dy)),
                   math.ceil(max(amb_r, dir_r)), math.ceil(max(amb_r + amb_dy, dir_r + dir_dy)))
            return ins, [(a8, amb_r, amb_dy), (d8, dir_r, dir_dy)]

        def gauss_box(sigma, lo, hi, at):
            # Fraction of a unit Gaussian around pixel centre `at` that falls on the box [lo, hi), sampled per pixel.
            if sigma <= 0:
                return 1.0 if lo <= at < hi else 0.0
            reach = int(math.ceil(6 * sigma))
            ws = [math.exp(-k * k / (2 * sigma * sigma)) for k in range(-reach, reach + 1)]
            total = sum(ws)
            return sum(w for k, w in zip(range(-reach, reach + 1), ws) if lo <= at - k < hi) / total

        def nine(d, dest, src, lo, hi):
            if dest <= lo + hi or src <= lo + hi:
                return d * src / dest
            if d < lo:
                return d
            if d >= dest - hi:
                return d - (dest - hi) + (src - hi)
            return lo + (d - lo) * (src - lo - hi) / (dest - lo - hi)

        worst = 0.0
        for z in (2, 4, 8, 16, 32, 128):
            for pct in (100, 200):
                for dark in (0, 1):
                    res = subprocess.run([str(exe), "--shadow-dump", str(z), str(pct), str(dark)],
                                         capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120)
                    self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                    lines = {ln.split()[0]: [int(v) for v in ln.split()[1:]] for ln in res.stdout.splitlines() if ln}
                    w, h, x0, y0, x1, y1, ok = lines["size"]
                    self.assertEqual(ok, 1)
                    ground = 0x20 if dark else 0xF3
                    sc = pct / 100
                    ins_dip, layers = recipe(z, dark)
                    L, T, R, B = (math.ceil(v * sc) for v in ins_dip)
                    side = max(round(64 * sc), 4)
                    sw, sh = side + L + R, side + T + B
                    srcs = []
                    for a8, rad, dy in layers:
                        if not a8:
                            continue
                        sigma = (rad + 1) * sc / 3
                        dyp = dy * sc
                        col = [gauss_box(sigma, L + 1, L + side - 1, x + 0.5 - 0.5) for x in range(sw)]
                        row = [gauss_box(sigma, T + 1 + dyp, T + side - 1 + dyp, y + 0.5 - 0.5) for y in range(sh)]
                        srcs.append((a8, col, row))
                    dw, dh = (x1 - x0) + L + R, (y1 - y0) + T + B
                    ox, oy = x0 - L, y0 - T

                    def sample(vals, n, f):
                        f -= 0.5
                        i = math.floor(f)
                        a = f - i
                        get = lambda k: vals[k] if 0 <= k < n else 0.0
                        return get(i) * (1 - a) + get(i + 1) * a

                    def want(x, y):
                        lx, ly = x - ox + 0.5, y - oy + 0.5
                        if not (0 <= lx < dw and 0 <= ly < dh):
                            return float(ground)
                        if x0 + 1 <= x < x1 - 1 and y0 + 1 <= y < y1 - 1:
                            return float(ground)
                        sx, sy = nine(lx, dw, sw, L + 1, R + 1), nine(ly, dh, sh, T + 1, B + 1)
                        keep = 1.0
                        for a8, col, row in srcs:
                            keep *= 1 - (a8 / 255) * sample(col, sw, sx) * sample(row, sh, sy)
                        return ground * keep

                    paths = {
                        "right": [(x, y0 + (y1 - y0) // 2) for x in range(x1, w)],
                        "left": [(x, y0 + (y1 - y0) // 2) for x in range(x0 - 1, -1, -1)],
                        "bottom": [(x0 + (x1 - x0) // 2, y) for y in range(y1, h)],
                        "top": [(x0 + (x1 - x0) // 2, y) for y in range(y0 - 1, -1, -1)],
                    }
                    for name, pts in paths.items():
                        got = lines[name]
                        self.assertEqual(len(got), len(pts), name)
                        for (x, y), g in zip(pts, got):
                            exp = want(x, y)
                            err = abs(g - exp)
                            worst = max(worst, err)
                            self.assertLessEqual(
                                err, 3.0,
                                f"Z={z} {pct}% {'Dark' if dark else 'Light'} {name} pixel ({x},{y}): "
                                f"got {g}, WinUI pipeline model {exp:.2f}")
        self.assertLess(worst, 3.0)

    def test_bundled_fonts_lookup_host_and_type_ramp(self):
        """D01 T02 s1: bundled Selawik/Cascadia Code hash verification, 200-request DirectWrite matching,
        Windows host lookup + Selawik fallback, every-prefix damage refusal, and WinUI 3 type ramp."""
        import re
        import shutil
        import sys
        sys.path.insert(0, str(ROOT / "tools"))
        import bootstrap

        # 1. Bundled fonts/ and licenses/ hash verification + tamper refusal.
        n_verified = bootstrap.verify_bundled_fonts(ROOT)
        self.assertEqual(n_verified, 14)
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            shutil.copytree(ROOT / "fonts", td_p / "fonts")
            shutil.copytree(ROOT / "licenses", td_p / "licenses")
            self.assertEqual(bootstrap.verify_bundled_fonts(td_p), 14)
            # Tamper one byte of a bundled font and confirm bootstrap refuses it.
            tampered = td_p / "fonts" / "selawk.ttf"
            raw = bytearray(tampered.read_bytes())
            raw[0] ^= 0xFF
            tampered.write_bytes(bytes(raw))
            with self.assertRaises(ValueError):
                bootstrap.verify_bundled_fonts(td_p)
            # Removing the entire fonts/ directory must fail with the missing-manifest diagnostic.
            shutil.rmtree(td_p / "fonts")
            with self.assertRaisesRegex(ValueError, "missing bundled font manifest"):
                bootstrap.verify_bundled_fonts(td_p)
            (td_p / "tools").mkdir()
            shutil.copy2(ROOT / "tools" / "bootstrap.py", td_p / "tools" / "bootstrap.py")
            shutil.copy2(ROOT / "toolchain.json", td_p / "toolchain.json")
            br = subprocess.run(
                [sys.executable, "-B", str(td_p / "tools" / "bootstrap.py"), "--verify-fonts"],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertNotEqual(br.returncode, 0, "bootstrap --verify-fonts accepted missing fonts/ dir")
            self.assertIn("missing bundled font manifest", br.stderr)

        exe = BUILD / "test" / "test-fontset.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        w_fonts = win_path(ROOT / "fonts")

        # 2. 200 (family, weight, stretch, slope) requests match Windows DirectWrite/WPF 200/200.
        bundled_files = [
            "selawk.ttf", "selawkb.ttf", "selawkl.ttf", "selawksb.ttf", "selawksl.ttf",
            "CascadiaCode-Regular.ttf", "CascadiaCode-Italic.ttf", "CascadiaCode-SemiBold.ttf",
            "CascadiaCode-Bold.ttf", "CascadiaCode-BoldItalic.ttf",
        ]
        m_res = private_desktop.run(
            [str(exe), "--dump-matches", w_fonts],
            capture_output=True, text=True, stdin=subprocess.DEVNULL,
        )
        self.assertEqual(m_res.returncode, 0, m_res.stdout + m_res.stderr)
        reqs = []
        for line in m_res.stdout.splitlines():
            mm = re.match(r'^MATCH (\d+) "([^"]+)" (\d+) (\d+) (\d+) -> (\d+) (\d+) (\d+) (\d+) (\d+)$', line)
            if mm:
                reqs.append((
                    int(mm.group(1)), mm.group(2), int(mm.group(3)), int(mm.group(4)), int(mm.group(5)),
                    bundled_files[int(mm.group(7))],
                ))
        self.assertEqual(len(reqs), 200)

        pwsh = "powershell.exe" if os.name != "nt" else "powershell"
        ps = (
            'Add-Type -AssemblyName PresentationCore\n'
            f'$uri = New-Object System.Uri ((Get-Item "{w_fonts}").FullName + "\\")\n'
            '$fams = @{\n'
            '    "Selawik" = New-Object System.Windows.Media.FontFamily ($uri, "./#Selawik");\n'
            '    "Cascadia Code" = New-Object System.Windows.Media.FontFamily ($uri, "./#Cascadia Code");\n'
            '}\n'
            '$styles = @([System.Windows.FontStyles]::Normal, [System.Windows.FontStyles]::Oblique, [System.Windows.FontStyles]::Italic)\n'
            '$weights = @(100,200,300,350,400,500,600,700,800,900)\n'
            '$stretches = @(1,3,5,7,9)\n'
            '$idx = 0\n'
            'foreach ($fam in @("Selawik","Cascadia Code")) {\n'
            '  for ($wi = 0; $wi -lt 10; $wi++) {\n'
            '    $w = $weights[$wi]\n'
            '    foreach ($s in $stretches) {\n'
            '      for ($pi = 0; $pi -lt 2; $pi++) {\n'
            '        $p = if ($pi -eq 0) { 0 } elseif (($wi % 2) -eq 1) { 1 } else { 2 }\n'
            '        $tf = New-Object System.Windows.Media.Typeface ($fams[$fam], $styles[$p], [System.Windows.FontWeight]::FromOpenTypeWeight($w), [System.Windows.FontStretch]::FromOpenTypeStretch($s))\n'
            '        $gt = $null\n'
            '        if ($tf.TryGetGlyphTypeface([ref]$gt)) {\n'
            '          Write-Output ("DW " + $idx + " " + [System.IO.Path]::GetFileName($gt.FontUri.LocalPath))\n'
            '        }\n'
            '        $idx++\n'
            '      }\n'
            '    }\n'
            '  }\n'
            '}\n'
        )
        dw_res = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-Command", ps], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(dw_res.returncode, 0, dw_res.stdout + dw_res.stderr)
        dw_map = {}
        for line in dw_res.stdout.splitlines():
            parts = line.split()
            if len(parts) == 3 and parts[0] == "DW":
                dw_map[int(parts[1])] = parts[2]
        self.assertEqual(len(dw_map), 200)
        for idx, fam, w, s, p, sdk_file in reqs:
            self.assertEqual(
                sdk_file.lower(), dw_map[idx].lower(),
                f"req #{idx} ({fam} w={w} s={s} slope={p}): sdk={sdk_file} != DirectWrite={dw_map[idx]}",
            )

        # 3. Host lookup: Segoe UI Variable, TTC face-index > 0 (Cambria Math), localized UTF-8 (MS Gothic JP),
        #    deterministic absence fallback to Selawik, and mixed-dir renamed target (non-first file).
        with tempfile.TemporaryDirectory() as empty_td, tempfile.TemporaryDirectory() as mixed_td:
            mixed_p = Path(mixed_td)
            shutil.copy2(ROOT / "fonts" / "CascadiaCode-Regular.ttf", mixed_p / "00_aaa_other.ttf")
            shutil.copy2(ROOT / "fonts" / "selawk.ttf", mixed_p / "zz_renamed_target.ttf")
            h_res = private_desktop.run(
                [str(exe), "--check-host", w_fonts, win_path(Path(empty_td)), win_path(mixed_p)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(h_res.returncode, 0, h_res.stdout + h_res.stderr)
            self.assertIn("HOST_FALLBACK=OK", h_res.stdout)
            win_fonts = Path(r"C:\Windows\Fonts") if os.name == "nt" else Path("/mnt/c/Windows/Fonts")
            if (win_fonts / "SegUIVar.ttf").is_file():
                self.assertIn("HOST_SEGOE_VAR=FOUND", h_res.stdout)
            if (win_fonts / "cambria.ttc").is_file():
                self.assertIn("HOST_CAMBRIA_MATH=FOUND", h_res.stdout)
            if (win_fonts / "msgothic.ttc").is_file():
                self.assertIn("HOST_MSGOTHIC_JP=FOUND", h_res.stdout)

        # 3b. Competing-width faces (Condensed=3 vs Expanded=7) compared directly against Windows DirectWrite/WPF.
        with tempfile.TemporaryDirectory() as w_td:
            w_p = Path(w_td)
            base_ttf = (ROOT / "fonts" / "selawk.ttf").read_bytes()
            def patch_width(raw: bytes, width_class: int) -> bytes:
                b = bytearray(raw)
                nt = (b[4] << 8) | b[5]
                for ti in range(nt):
                    off = 12 + ti * 16
                    if b[off:off+4] == b"OS/2":
                        ooff = int.from_bytes(b[off+8:off+12], "big")
                        b[ooff+6] = 0
                        b[ooff+7] = width_class
                return bytes(b)
            (w_p / "selawk_exp.ttf").write_bytes(patch_width(base_ttf, 7))
            (w_p / "selawk_cond.ttf").write_bytes(patch_width(base_ttf, 3))
            w_dir_win = win_path(w_p)
            wm_res = private_desktop.run(
                [str(exe), "--check-width-dir", w_dir_win],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(wm_res.returncode, 0, wm_res.stdout + wm_res.stderr)
            sdk_w = {}
            for line in wm_res.stdout.splitlines():
                parts = line.split()
                if len(parts) == 3 and parts[0] == "WMATCH":
                    sdk_w[int(parts[1])] = int(parts[2])
            self.assertEqual(len(sdk_w), 9)
            ps_w = (
                'Add-Type -AssemblyName PresentationCore\n'
                f'$uri = New-Object System.Uri ((Get-Item "{w_dir_win}").FullName + "\\")\n'
                '$fam = New-Object System.Windows.Media.FontFamily ($uri, "./#Selawik")\n'
                'for ($s = 1; $s -le 9; $s++) {\n'
                '  $tf = New-Object System.Windows.Media.Typeface ($fam, [System.Windows.FontStyles]::Normal, [System.Windows.FontWeights]::Normal, [System.Windows.FontStretch]::FromOpenTypeStretch($s))\n'
                '  $gt = $null\n'
                '  if ($tf.TryGetGlyphTypeface([ref]$gt)) { Write-Output ("DWW " + $s + " " + $gt.Stretch.ToOpenTypeStretch()) }\n'
                '}\n'
            )
            dww_res = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-Command", ps_w], capture_output=True, text=True, stdin=subprocess.DEVNULL)
            self.assertEqual(dww_res.returncode, 0, dww_res.stdout + dww_res.stderr)
            dw_w = {}
            for line in dww_res.stdout.splitlines():
                parts = line.split()
                if len(parts) == 3 and parts[0] == "DWW":
                    dw_w[int(parts[1])] = int(parts[2])
            self.assertEqual(sdk_w, dw_w, f"competing-width mismatch: sdk={sdk_w} != DirectWrite={dw_w}")

        # 3c. Unconditional controlled WINDIR (empty) + LOCALAPPDATA (per-user Fonts) child process test
        #     using a synthetic 2-face TTC built from bundled CascadiaCode-Regular (face 0) + Selawik (face 1).
        def build_two_face_ttc(ttf0: bytes, ttf1: bytes) -> bytes:
            import struct
            def parse_tables(raw: bytes):
                sfnt_ver, nt, sr, es, rsh = struct.unpack_from(">IHHHH", raw, 0)
                tabs = []
                for i in range(nt):
                    tag, csum, off, ln = struct.unpack_from(">4sIII", raw, 12 + i * 16)
                    tabs.append((tag, csum, raw[off:off+ln]))
                return (sfnt_ver, nt, sr, es, rsh), tabs
            h0, t0 = parse_tables(ttf0)
            h1, t1 = parse_tables(ttf1)
            dir0_off = 20  # 12-byte TTC header + 2 * 4-byte offsets
            dir1_off = dir0_off + 12 + len(t0) * 16
            data_off = dir1_off + 12 + len(t1) * 16
            out = bytearray()
            out += struct.pack(">4sIIII", b"ttcf", 0x00010000, 2, dir0_off, dir1_off)
            body = bytearray()
            for hdr, tabs in ((h0, t0), (h1, t1)):
                out += struct.pack(">IHHHH", *hdr)
                for tag, csum, payload in tabs:
                    while (data_off + len(body)) % 4 != 0:
                        body.append(0)
                    off = data_off + len(body)
                    out += struct.pack(">4sIII", tag, csum, off, len(payload))
                    body += payload
            out += body
            return bytes(out)

        with tempfile.TemporaryDirectory() as env_td:
            env_p = Path(env_td)
            sys_dir = env_p / "sys"
            (sys_dir / "Fonts").mkdir(parents=True)
            user_dir = env_p / "user"
            user_fonts = user_dir / "Microsoft" / "Windows" / "Fonts"
            user_fonts.mkdir(parents=True)
            synth_ttc = build_two_face_ttc(
                (ROOT / "fonts" / "CascadiaCode-Regular.ttf").read_bytes(),
                (ROOT / "fonts" / "selawk.ttf").read_bytes(),
            )
            (user_fonts / "user_only.ttc").write_bytes(synth_ttc)
            child_env = os.environ.copy()
            child_env["WINDIR"] = win_path(sys_dir)
            child_env["LOCALAPPDATA"] = win_path(user_dir)
            if os.name != "nt":
                prev_wslenv = child_env.get("WSLENV", "")
                extra_wsl = "WINDIR:LOCALAPPDATA"
                child_env["WSLENV"] = f"{prev_wslenv}:{extra_wsl}" if prev_wslenv else extra_wsl
            eh_res = private_desktop.run(
                [str(exe), "--check-env-host", "Selawik", "1"],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, env=child_env,
            )
            self.assertEqual(eh_res.returncode, 0, eh_res.stdout + eh_res.stderr)
            self.assertIn("ENV_HOST=OK", eh_res.stdout)

        # 3d. Deterministic MacRoman accented family ("Café") and >200-byte shared-prefix family regression.
        def build_ttf_with_name(base_raw: bytes, records: list[tuple[int, int, int, int, bytes]]) -> bytes:
            import struct
            sfnt_ver, nt, sr, es, rsh = struct.unpack_from(">IHHHH", base_raw, 0)
            tabs = []
            for i in range(nt):
                tag, csum, off, ln = struct.unpack_from(">4sIII", base_raw, 12 + i * 16)
                tabs.append((tag, csum, base_raw[off:off+ln]))
            # Build new 'name' table
            str_data = bytearray()
            rec_bytes = bytearray()
            for plat, enc, lang, nid, raw_s in records:
                soff = len(str_data)
                str_data += raw_s
                rec_bytes += struct.pack(">HHHHHH", plat, enc, lang, nid, len(raw_s), soff)
            new_name = struct.pack(">HHH", 0, len(records), 6 + len(rec_bytes)) + rec_bytes + str_data
            tabs = [(tag, csum, new_name if tag == b"name" else payload) for tag, csum, payload in tabs]
            data_off = 12 + len(tabs) * 16
            out = bytearray(struct.pack(">IHHHH", sfnt_ver, len(tabs), sr, es, rsh))
            body = bytearray()
            for tag, csum, payload in tabs:
                while (data_off + len(body)) % 4 != 0:
                    body.append(0)
                off = data_off + len(body)
                out += struct.pack(">4sIII", tag, csum, off, len(payload))
                body += payload
            out += body
            return bytes(out)

        with tempfile.TemporaryDirectory() as loc_td:
            loc_p = Path(loc_td)
            base_sel = (ROOT / "fonts" / "selawk.ttf").read_bytes()
            # MacRoman 0x8E is 'é' (U+00E9).
            (loc_p / "macroman_cafe.ttf").write_bytes(build_ttf_with_name(base_sel, [(1, 0, 0, 1, b"Caf\x8e")]))
            long_a = ("L" * 200 + "Alpha").encode("utf-16-be")
            long_b = ("L" * 200 + "Beta").encode("utf-16-be")
            (loc_p / "long_alpha.ttf").write_bytes(build_ttf_with_name(base_sel, [(3, 1, 0x0409, 1, long_a)]))
            (loc_p / "long_beta.ttf").write_bytes(build_ttf_with_name(base_sel, [(3, 1, 0x0409, 1, long_b)]))
            (loc_p / "fallback_selawk.ttf").write_bytes(base_sel)
            loc_res = private_desktop.run(
                [str(exe), "--check-localized-names", win_path(loc_p)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(loc_res.returncode, 0, loc_res.stdout + loc_res.stderr)
            self.assertIn("LOCALIZED_NAMES=OK", loc_res.stdout)

        # 4. Every prefix (0..size-1) of every bundled font is refused and falls back cleanly.
        p_res = private_desktop.run(
            [str(exe), "--check-prefixes", w_fonts],
            capture_output=True, text=True, stdin=subprocess.DEVNULL,
        )
        self.assertEqual(p_res.returncode, 0, p_res.stdout + p_res.stderr)
        pm = re.search(r"PREFIXES: total=(\d+) refused=(\d+)", p_res.stdout)
        self.assertIsNotNone(pm, p_res.stdout)
        self.assertEqual(pm.group(1), pm.group(2), f"some truncated font prefix was accepted: {p_res.stdout}")
        self.assertGreater(int(pm.group(1)), 2_000_000)

        # 5. WinUI 3 Fluent type ramp (Caption through Display): verify independently against pinned
        #    TextBlock_themeresources.xaml (resolved BasedOn inheritance for FontSize, FontWeight,
        #    OpticalMarginAlignment) and real Windows WPF TextBlock / GlyphTypeface single-line height.
        r_res = private_desktop.run([str(exe), "--check-type-ramp"], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(r_res.returncode, 0, r_res.stdout + r_res.stderr)
        got_ramp = {}
        for line in r_res.stdout.splitlines():
            rm = re.match(r"^RAMP (\S+) size=(\d+) lh=(\d+) weight=(\d+) trim=(\d+)$", line)
            if rm:
                got_ramp[rm.group(1)] = (int(rm.group(2)), int(rm.group(3)), int(rm.group(4)), int(rm.group(5)))
        self.assertEqual(len(got_ramp), 8, f"expected 8 type ramp styles, got {got_ramp}")

        # Independent check against pinned TextBlock_themeresources.xaml (required; matches build.yml:63).
        winui_env = os.environ.get("IMPOSSIBLE_WINUI")
        winui_dir = Path(winui_env) if winui_env else (Path.home() / ".cache/impossible-sdk/winui")
        tb_xaml = winui_dir / "controls/dev/CommonStyles/TextBlock_themeresources.xaml"
        self.assertTrue(tb_xaml.is_file(), f"missing pinned WinUI TextBlock_themeresources.xaml at {tb_xaml}")
        import xml.etree.ElementTree as ET
        xroot = ET.parse(tb_xaml).getroot()
        k_attr = "{http://schemas.microsoft.com/winfx/2006/xaml}Key"
        xdoubles = {el.get(k_attr): float(el.text.strip()) for el in xroot if el.tag.endswith("Double") and el.get(k_attr) and el.text}
        xstyles = {}
        for el in xroot:
            if el.tag.endswith("Style") and el.get(k_attr):
                setters = {}
                for ch in el:
                    if ch.tag.endswith("Setter") and ch.get("Property") and ch.get("Value") is not None:
                        setters[ch.get("Property")] = ch.get("Value").strip()
                bo = el.get("BasedOn") or ""
                bo_m = re.search(r"StaticResource\s+(\w+)", bo)
                xstyles[el.get(k_attr)] = (bo_m.group(1) if bo_m else None, setters)

        def resolve_xaml_style(sk):
            bo, own = xstyles[sk]
            merged = resolve_xaml_style(bo) if bo else {}
            merged.update(own)
            return merged

        fw_map = {"Thin": 100, "ExtraLight": 200, "Light": 300, "SemiLight": 350, "Normal": 400,
                  "Medium": 500, "SemiBold": 600, "Bold": 700, "ExtraBold": 800, "Black": 900}
        # Measure real Windows WPF two-line TextBlock advance (LineStackingStrategy=MaxHeight, TextLineBounds=Full)
        # for each effective pinned style (size AND weight), retained by style name.
        style_specs = []
        resolved_props = {}
        for sname in got_ramp:
            props = resolve_xaml_style(sname)
            fs_raw = props["FontSize"]
            fs_m = re.search(r"StaticResource\s+(\w+)", fs_raw)
            expected_fs_px = xdoubles[fs_m.group(1)] if fs_m else float(fs_raw)
            expected_fw = fw_map[props.get("FontWeight", "Normal")]
            expected_tr = 1 if props.get("OpticalMarginAlignment") == "TrimSideBearings" else 0
            resolved_props[sname] = (expected_fs_px, expected_fw, expected_tr)
            style_specs.append(f"@('{sname}',{expected_fs_px},{expected_fw})")
        ps_ramp = (
            "Add-Type -AssemblyName PresentationCore,PresentationFramework\n"
            "$ff = New-Object System.Windows.Media.FontFamily('Segoe UI Variable Text, Segoe UI')\n"
            f"$specs = @({','.join(style_specs)})\n"
            "foreach ($sp in $specs) {\n"
            "  $sn = $sp[0]; $sz = [double]$sp[1]; $fw = [System.Windows.FontWeight]::FromOpenTypeWeight([int]$sp[2])\n"
            "  $tf = New-Object System.Windows.Media.Typeface($ff, [System.Windows.FontStyles]::Normal, $fw, [System.Windows.FontStretches]::Normal)\n"
            "  $gt = $null; $null = $tf.TryGetGlyphTypeface([ref]$gt)\n"
            "  $tb1 = New-Object System.Windows.Controls.TextBlock\n"
            "  $tb1.FontFamily = $ff; $tb1.FontSize = $sz; $tb1.FontWeight = $fw; $tb1.Text = 'Ag'\n"
            "  $tb1.Measure([System.Windows.Size]::new(2000, 2000))\n"
            "  $tb2 = New-Object System.Windows.Controls.TextBlock\n"
            "  $tb2.FontFamily = $ff; $tb2.FontSize = $sz; $tb2.FontWeight = $fw; $tb2.Text = \"Ag`nAg\"\n"
            "  $tb2.Measure([System.Windows.Size]::new(2000, 2000))\n"
            "  $adv = $tb2.DesiredSize.Height - $tb1.DesiredSize.Height\n"
            "  Write-Output (\"$sn \" + [Math]::Round($gt.Height * $sz, 6) + \" \" + [Math]::Round($adv, 6))\n"
            "}\n"
        )
        ps_r = subprocess.run(
            ["powershell.exe", "-NoProfile", "-Command", ps_ramp],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
        )
        self.assertEqual(ps_r.returncode, 0, ps_r.stdout + ps_r.stderr)
        wpf_by_style = {}
        for ln in ps_r.stdout.splitlines():
            parts = ln.strip().split()
            if len(parts) == 3:
                wpf_by_style[parts[0]] = (float(parts[1]), float(parts[2]))
        self.assertEqual(len(wpf_by_style), 8, f"expected 8 style measurements, got {wpf_by_style}")

        for sname, (fs_fx, lh_fx, fw, tr) in got_ramp.items():
            expected_fs_px, expected_fw, expected_tr = resolved_props[sname]
            self.assertEqual(fs_fx, int(round(expected_fs_px * 65536)), f"{sname} FontSize mismatch vs pinned XAML")
            self.assertEqual(fw, expected_fw, f"{sname} FontWeight mismatch vs pinned XAML")
            self.assertEqual(tr, expected_tr, f"{sname} OpticalMarginAlignment mismatch vs pinned XAML")
            self.assertIn(sname, wpf_by_style, f"missing WPF measurement for {sname}")
            gt_h, two_line_adv = wpf_by_style[sname]
            lh_px = lh_fx / 65536.0
            self.assertLessEqual(abs(lh_px - gt_h), 0.005, f"{sname} line height {lh_px} != WPF GlyphTypeface {gt_h}")
            self.assertLessEqual(abs(lh_px - two_line_adv), 0.01, f"{sname} line height {lh_px} != WPF 2-line advance {two_line_adv}")

        # 6. CMake consumer linking ImpossibleSDK alone resolves <impossible/fonts.h> cleanly.
        with tempfile.TemporaryDirectory() as ctd:
            cdir = Path(ctd)
            (cdir / "main.c").write_text(
                '#include <impossible/fonts.h>\n'
                'int im_main(void) {\n'
                '    im_win_font_buffer b = {0, 0, 0};\n'
                '    if (im_win_fonts_find_family("Segoe UI Variable", &b)) im_win_font_buffer_free(&b);\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            sdk_cmake = (ROOT / "cmake" / "ImpossibleSDK.cmake").as_posix()
            (cdir / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.24)\n'
                'project(font_consumer C ASM)\n'
                f'include("{sdk_cmake}")\n'
                'add_executable(font_consumer main.c)\n'
                'target_link_libraries(font_consumer PRIVATE ImpossibleSDK)\n'
                'target_link_options(font_consumer PRIVATE -fuse-ld=lld -nostdlib -Wl,-e,impossible_start)\n',
                encoding="utf-8",
            )
            cbuild = cdir / "build"
            import build as build_mod
            build_mod.build(cdir, cbuild, test=False, check_headers=False)
            self.assertTrue((cbuild / "font_consumer.exe").is_file(), "font_consumer.exe not produced")

    def test_font_fallback_runs_graphemes_json_and_hex_boxes(self):
        """D01 T02 s8: script+coverage fallback runs, grapheme atomicity, fonts/fallback.json,
        Tier-0 Windows host fallback loader, DirectWrite parity, Calculator math symbols,
        4/6-digit hex missing-glyph boxes, and independent planted-fault mutations."""
        exe = BUILD / "test" / "test-fallback.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        fonts_dir = ROOT / "fonts"
        w_fonts = win_path(fonts_dir)

        # 1. Self-test with a real override_dir containing CascadiaCode-Regular.ttf and a corrupt font
        #    (proving host precedence over bundled_fs, corrupt-file refusal, JSON validation, Calculator
        #    math symbols √ π ˣ ʸ pixel-exact draw parity, grapheme atomicity, PUA 4/6-digit hex boxes,
        #    incremental im_paragraph_edit parity, and OOM leak freedom).
        with tempfile.TemporaryDirectory(prefix="fb_host_") as htd:
            hdir = Path(htd)
            # Put Bold alongside Regular to prove deterministic WWS Regular selection regardless of directory order.
            (hdir / "00_CascadiaCode-Bold.ttf").write_bytes((fonts_dir / "CascadiaCode-Bold.ttf").read_bytes())
            (hdir / "CascadiaCode-Regular.ttf").write_bytes((fonts_dir / "CascadiaCode-Regular.ttf").read_bytes())
            (hdir / "broken.ttf").write_bytes(b"NOT_A_VALID_TTF_HEADER_0000")
            res = private_desktop.run(
                [str(exe), "--self-test", w_fonts, win_path(hdir)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("ok", res.stdout)

        # 1b. Real Windows NTFS directory junction must be refused by im_win_fonts_load_fallback (Tier 0).
        ps_junc = (
            "$b = Join-Path ([System.IO.Path]::GetTempPath()) ('im_fbj_' + [Guid]::NewGuid().ToString('N')); "
            "$t = Join-Path $b 'target'; $j = Join-Path $b 'junc'; "
            "New-Item -ItemType Directory -Path $t | Out-Null; "
            f"Copy-Item '{win_path(fonts_dir / 'Lato-Regular.ttf')}' (Join-Path $t 'Lato-Regular.ttf'); "
            "cmd /c mklink /J $j $t | Out-Null; "
            f"& '{win_path(exe)}' --check-reparse-dir $j; $ec = $LASTEXITCODE; "
            "cmd /c rmdir $j | Out-Null; Remove-Item -Recurse -Force $b; exit $ec"
        )
        jr = subprocess.run(
            ["powershell.exe", "-NoProfile", "-Command", ps_junc],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
        )
        self.assertEqual(jr.returncode, 0, jr.stdout + jr.stderr)
        self.assertIn("reparse_refused_ok", jr.stdout)

        # 2. DirectWrite IDWriteFontFallback::MapCharacters parity over our pinned bundled fonts
        #    (Selawik primary, Cascadia Code then Lato fallback) on a mixed-script + math + PUA line.
        mixed_text = "Hello 2\u221a\u03c0+x\u02e3y\u02b8 \u0391\u0392\u0393 \u0410\u0411\u0412 e\u0301 \ue000\ue001"
        utf8_bytes = mixed_text.encode("utf-8")
        with tempfile.TemporaryDirectory(prefix="fb_dw_") as dtd:
            ddir = Path(dtd)
            cfg_json = ddir / "order.json"
            cfg_json.write_text('{"version":1,"default":["Cascadia Code","Lato"]}\n', encoding="utf-8")
            dr = subprocess.run(
                [
                    str(exe), "--dump-runs",
                    win_path(cfg_json),
                    win_path(fonts_dir / "selawk.ttf"),
                    win_path(fonts_dir / "CascadiaCode-Regular.ttf"),
                    win_path(fonts_dir / "Lato-Regular.ttf"),
                    utf8_bytes.hex(),
                ],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
            )
            self.assertEqual(dr.returncode, 0, dr.stdout + dr.stderr)
            sdk_runs = []
            for ln in dr.stdout.splitlines():
                parts = ln.strip().split()
                if len(parts) >= 8:
                    # Format: byte_start byte_end weight stretch slope <family...> script hex
                    b0, b1 = int(parts[0]), int(parts[1])
                    rw, rst, rsl = int(parts[2]), int(parts[3]), int(parts[4])
                    fam = " ".join(parts[5:-2])
                    script = parts[-2]
                    miss_hex = parts[-1]
                    sdk_runs.append((b0, b1, rw, rst, rsl, fam, script, miss_hex))
            self.assertGreaterEqual(len(sdk_runs), 5, f"expected multiple fallback runs, got {sdk_runs}")
            # Verify adjacent PUA scalars stay separate with distinct hex codes.
            pua_runs = [r for r in sdk_runs if r[5] == "MISSING"]
            self.assertEqual(len(pua_runs), 2, f"expected 2 distinct PUA missing runs, got {sdk_runs}")
            self.assertEqual(pua_runs[0][7], "E000")
            self.assertEqual(pua_runs[1][7], "E001")

            # Query Windows DirectWrite IDWriteFontFallback::MapCharacters with identical custom font collection.
            cs_src = r'''
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public static class DwFallbackProbe {
    [StructLayout(LayoutKind.Sequential)]
    struct DWRITE_UNICODE_RANGE { public uint first; public uint last; }

    [ComImport, Guid("688e1a58-5094-47c8-adc8-fbcea60ae92b"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteTextAnalysisSource {
        [PreserveSig] int GetTextAtPosition(uint textPosition, out IntPtr textString, out uint textLength);
        [PreserveSig] int GetTextBeforePosition(uint textPosition, out IntPtr textString, out uint textLength);
        [PreserveSig] int GetParagraphReadingDirection();
        [PreserveSig] int GetLocaleName(uint textPosition, out uint textLength, out IntPtr localeName);
        [PreserveSig] int GetNumberSubstitution(uint textPosition, out uint textLength, out IntPtr numberSubstitution);
    }

    private class Src : IDWriteTextAnalysisSource, IDisposable {
        private readonly IntPtr _txt, _loc;
        private readonly uint _len;
        public Src(string s) {
            _txt = Marshal.StringToHGlobalUni(s);
            _loc = Marshal.StringToHGlobalUni("en-US");
            _len = (uint)s.Length;
        }
        public int GetTextAtPosition(uint pos, out IntPtr s, out uint len) {
            if (pos >= _len) { s = IntPtr.Zero; len = 0; return 0; }
            s = IntPtr.Add(_txt, (int)(pos * 2)); len = _len - pos; return 0;
        }
        public int GetTextBeforePosition(uint pos, out IntPtr s, out uint len) {
            if (pos == 0 || pos > _len) { s = IntPtr.Zero; len = 0; return 0; }
            s = _txt; len = pos; return 0;
        }
        public int GetParagraphReadingDirection() { return 0; }
        public int GetLocaleName(uint pos, out uint len, out IntPtr loc) { len = _len - pos; loc = _loc; return 0; }
        public int GetNumberSubstitution(uint pos, out uint len, out IntPtr ns) { len = _len - pos; ns = IntPtr.Zero; return 0; }
        public void Dispose() { Marshal.FreeHGlobal(_txt); Marshal.FreeHGlobal(_loc); }
    }

    [ComImport, Guid("08256209-099a-4b34-b86d-c22b110e7771"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteLocalizedStrings {
        [PreserveSig] uint GetCount();
        [PreserveSig] int FindLocaleName([MarshalAs(UnmanagedType.LPWStr)] string localeName, out uint index, out int exists);
        [PreserveSig] int GetLocaleNameLength(uint index, out uint length);
        [PreserveSig] int GetLocaleName(uint index, [Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder localeName, uint size);
        [PreserveSig] int GetStringLength(uint index, out uint length);
        [PreserveSig] int GetString(uint index, [Out, MarshalAs(UnmanagedType.LPWStr)] StringBuilder sb, uint size);
    }

    [ComImport, Guid("acd16696-8c14-4f5d-877e-fe3fc1d32737"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteFont {
        [PreserveSig] int GetFontFamily(out IDWriteFontFamily fontFamily);
        [PreserveSig] int GetWeight();
        [PreserveSig] int GetStretch();
        [PreserveSig] int GetStyle();
    }

    [ComImport, Guid("da20d8ef-812a-4c43-9802-62ec4abd7add"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteFontFamily {
        [PreserveSig] int GetFontCollection(out IntPtr coll);
        [PreserveSig] uint GetFontCount();
        [PreserveSig] int GetFont(uint index, out IntPtr font);
        [PreserveSig] int GetFamilyNames(out IDWriteLocalizedStrings names);
    }

    [ComImport, Guid("efa008f9-f7a1-48bf-b05c-f224713cc0ff"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteFontFallback {
        [PreserveSig] int MapCharacters(
            IDWriteTextAnalysisSource analysisSource, uint textPosition, uint textLength,
            IntPtr baseFontCollection, [MarshalAs(UnmanagedType.LPWStr)] string baseFamilyName,
            int baseWeight, int baseStyle, int baseStretch,
            out uint mappedLength, out IDWriteFont mappedFont, out float scale);
    }

    [ComImport, Guid("fd882d06-8aba-4fb8-b849-8be8b73e14de"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteFontFallbackBuilder {
        [PreserveSig] int AddMapping(
            [MarshalAs(UnmanagedType.LPArray)] DWRITE_UNICODE_RANGE[] ranges, uint rangesCount,
            [MarshalAs(UnmanagedType.LPArray, ArraySubType = UnmanagedType.LPWStr)] string[] targetFamilyNames,
            uint targetFamilyNamesCount, IntPtr fontCollection,
            [MarshalAs(UnmanagedType.LPWStr)] string localeName,
            [MarshalAs(UnmanagedType.LPWStr)] string baseFamilyName, float scale);
        [PreserveSig] int AddMappings(IntPtr fontFallback);
        [PreserveSig] int CreateFontFallback(out IDWriteFontFallback fontFallback);
    }

    [ComImport, Guid("2f642afe-9c68-4f40-b8be-457401afcb3d"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteFontSetBuilder {
        [PreserveSig] int AddFontFaceReference1(IntPtr ref1, IntPtr props, uint propCount);
        [PreserveSig] int AddFontFaceReference(IntPtr ref1);
        [PreserveSig] int AddFontSet(IntPtr fontSet);
        [PreserveSig] int CreateFontSet(out IntPtr fontSet);
    }

    [ComImport, Guid("3ff7715f-3cdc-4dc6-9b72-ec5621dccafd"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface IDWriteFontSetBuilder1 {
        [PreserveSig] int AddFontFaceReference1(IntPtr ref1, IntPtr props, uint propCount);
        [PreserveSig] int AddFontFaceReference(IntPtr ref1);
        [PreserveSig] int AddFontSet(IntPtr fontSet);
        [PreserveSig] int CreateFontSet(out IntPtr fontSet);
        [PreserveSig] int AddFontFile(IntPtr fontFile);
    }

    [DllImport("dwrite.dll")]
    static extern int DWriteCreateFactory(int factoryType, ref Guid iid, out IntPtr factory);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateFontFileRefFn(IntPtr self, [MarshalAs(UnmanagedType.LPWStr)] string path, IntPtr lastWrite, out IntPtr fontFile);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetSystemFontFallbackFn(IntPtr self, out IDWriteFontFallback fb);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateFallbackBuilderFn(IntPtr self, out IDWriteFontFallbackBuilder builder);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateFontSetBuilder1Fn(IntPtr self, out IDWriteFontSetBuilder1 builder);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateCollectionFromSetFn(IntPtr self, IntPtr fontSet, out IntPtr fontCollection);

    static T Vtbl<T>(IntPtr obj, int slot) {
        IntPtr vt = Marshal.ReadIntPtr(obj);
        IntPtr fn = Marshal.ReadIntPtr(vt, slot * IntPtr.Size);
        return Marshal.GetDelegateForFunctionPointer<T>(fn);
    }

    public static void Run(string selPath, string casPath, string latoPath, string libPath, string utf8Hex) {
        Guid iid5 = new Guid("958db99a-be2a-4f09-af7d-65189803d1d3"); // IDWriteFactory5
        IntPtr fac;
        Marshal.ThrowExceptionForHR(DWriteCreateFactory(0, ref iid5, out fac));
        string tmp = Path.Combine(Path.GetTempPath(), "im_dwfb_" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tmp);
        try {
            string pSel = Path.Combine(tmp, "selawk.ttf"); File.Copy(selPath, pSel, true);
            string pCas = Path.Combine(tmp, "cas.ttf"); File.Copy(casPath, pCas, true);
            string pLato = Path.Combine(tmp, "lato.ttf"); File.Copy(latoPath, pLato, true);
            string pLib = Path.Combine(tmp, "lib.ttf"); File.Copy(libPath, pLib, true);

            var createFile = Vtbl<CreateFontFileRefFn>(fac, 7);
            var getSysFb = Vtbl<GetSystemFontFallbackFn>(fac, 26);
            var createFbBuilder = Vtbl<CreateFallbackBuilderFn>(fac, 27);
            var createSetBuilder1 = Vtbl<CreateFontSetBuilder1Fn>(fac, 43); // IDWriteFactory5::CreateFontSetBuilder
            var createCollFromSet = Vtbl<CreateCollectionFromSetFn>(fac, 37); // IDWriteFactory3::CreateFontCollectionFromFontSet

            IDWriteFontSetBuilder1 sb;
            Marshal.ThrowExceptionForHR(createSetBuilder1(fac, out sb));
            foreach (string p in new[] { pSel, pCas, pLato, pLib }) {
                IntPtr ff;
                Marshal.ThrowExceptionForHR(createFile(fac, p, IntPtr.Zero, out ff));
                Marshal.ThrowExceptionForHR(sb.AddFontFile(ff));
                Marshal.Release(ff);
            }
            IntPtr fset;
            Marshal.ThrowExceptionForHR(sb.CreateFontSet(out fset));
            IntPtr fcoll;
            Marshal.ThrowExceptionForHR(createCollFromSet(fac, fset, out fcoll));

            IDWriteFontFallbackBuilder fbb;
            Marshal.ThrowExceptionForHR(createFbBuilder(fac, out fbb));
            var ranges = new[] { new DWRITE_UNICODE_RANGE { first = 0, last = 0x10FFFF } };
            Marshal.ThrowExceptionForHR(fbb.AddMapping(ranges, 1, new[] { "Cascadia Code", "Lato", "Liberation Sans" }, 3, fcoll, "", null, 1.0f));
            IDWriteFontFallback fb;
            Marshal.ThrowExceptionForHR(fbb.CreateFontFallback(out fb));

            byte[] raw = new byte[utf8Hex.Length / 2];
            for (int i = 0; i < raw.Length; i++) raw[i] = Convert.ToByte(utf8Hex.Substring(i * 2, 2), 16);
            string text = Encoding.UTF8.GetString(raw);

            // Map UTF-16 index -> UTF-8 byte offset.
            int[] u8off = new int[text.Length + 1];
            int bo = 0;
            for (int i = 0; i < text.Length; ) {
                u8off[i] = bo;
                int step = char.IsHighSurrogate(text[i]) && i + 1 < text.Length ? 2 : 1;
                bo += Encoding.UTF8.GetByteCount(text.Substring(i, step));
                if (step == 2) u8off[i + 1] = bo;
                i += step;
            }
            u8off[text.Length] = bo;

            using (var src = new Src(text)) {
                uint pos = 0;
                while (pos < (uint)text.Length) {
                    uint mlen; IDWriteFont mf; float scale;
                    Marshal.ThrowExceptionForHR(fb.MapCharacters(src, pos, (uint)text.Length - pos, fcoll, "Selawik", 400, 0, 5, out mlen, out mf, out scale));
                    string fam = "MISSING";
                    int w = 0, st = 0, sl = 0;
                    if (mf != null) {
                        IDWriteFontFamily ffam;
                        Marshal.ThrowExceptionForHR(mf.GetFontFamily(out ffam));
                        IDWriteLocalizedStrings names;
                        Marshal.ThrowExceptionForHR(ffam.GetFamilyNames(out names));
                        uint slen;
                        Marshal.ThrowExceptionForHR(names.GetStringLength(0, out slen));
                        var sbuf = new StringBuilder((int)slen + 1);
                        Marshal.ThrowExceptionForHR(names.GetString(0, sbuf, slen + 1));
                        fam = sbuf.ToString();
                        w = mf.GetWeight(); st = mf.GetStretch(); sl = mf.GetStyle();
                    }
                    Console.WriteLine("CUSTOM " + u8off[pos] + " " + u8off[pos + mlen] + " " + w + " " + st + " " + sl + " " + fam);
                    pos += mlen;
                }
                // Also probe Windows system IDWriteFontFallback on the exact same string and emit full face identity.
                IDWriteFontFallback sysFb;
                Marshal.ThrowExceptionForHR(getSysFb(fac, out sysFb));
                uint sp = 0;
                while (sp < (uint)text.Length) {
                    uint mlen; IDWriteFont mf; float scale;
                    Marshal.ThrowExceptionForHR(sysFb.MapCharacters(src, sp, (uint)text.Length - sp, IntPtr.Zero, "Segoe UI", 400, 0, 5, out mlen, out mf, out scale));
                    string fam = "MISSING";
                    int w = 0, st = 0, sl = 0;
                    if (mf != null) {
                        IDWriteFontFamily ffam;
                        Marshal.ThrowExceptionForHR(mf.GetFontFamily(out ffam));
                        IDWriteLocalizedStrings names;
                        Marshal.ThrowExceptionForHR(ffam.GetFamilyNames(out names));
                        uint slen;
                        Marshal.ThrowExceptionForHR(names.GetStringLength(0, out slen));
                        var sbuf = new StringBuilder((int)slen + 1);
                        Marshal.ThrowExceptionForHR(names.GetString(0, sbuf, slen + 1));
                        fam = sbuf.ToString();
                        w = mf.GetWeight(); st = mf.GetStretch(); sl = mf.GetStyle();
                    }
                    Console.WriteLine("SYS " + u8off[sp] + " " + u8off[sp + mlen] + " " + w + " " + st + " " + sl + " " + fam);
                    sp += mlen;
                }
            }
            Marshal.Release(fcoll);
            Marshal.Release(fset);
        } finally {
            Marshal.Release(fac);
            if (Directory.Exists(tmp)) Directory.Delete(tmp, true);
        }
    }
}
'''
            cs_file = ddir / "dw_probe.cs"
            cs_file.write_text(cs_src, encoding="utf-8")
            ps_cmd = (
                f"Add-Type -Path '{win_path(cs_file)}'; "
                f"[DwFallbackProbe]::Run('{win_path(fonts_dir / 'selawk.ttf')}', "
                f"'{win_path(fonts_dir / 'CascadiaCode-Regular.ttf')}', "
                f"'{win_path(fonts_dir / 'Lato-Regular.ttf')}', "
                f"'{win_path(fonts_dir / 'LiberationSans-Bold.ttf')}', '{utf8_bytes.hex()}')"
            )
            ps_res = subprocess.run(
                ["powershell.exe", "-NoProfile", "-Command", ps_cmd],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(ps_res.returncode, 0, ps_res.stdout + ps_res.stderr)
            dw_runs = []
            dw_sys_runs = []
            for ln in ps_res.stdout.splitlines():
                parts = ln.strip().split()
                if len(parts) >= 7 and parts[0] in ("CUSTOM", "SYS"):
                    b0, b1, w, st_v, sl_v = int(parts[1]), int(parts[2]), int(parts[3]), int(parts[4]), int(parts[5])
                    fam = " ".join(parts[6:])
                    (dw_runs if parts[0] == "CUSTOM" else dw_sys_runs).append((b0, b1, w, st_v, sl_v, fam))
            self.assertGreaterEqual(len(dw_runs), 4, f"unexpected DirectWrite runs: {dw_runs}")
            self.assertGreaterEqual(len(dw_sys_runs), 2, f"unexpected DirectWrite system runs: {dw_sys_runs}")

            # Compare full (byte_start, byte_end, weight, stretch, slope, family) face identity tuple-for-tuple!
            def coalesce_by_face(seq):
                out = []
                for b0, b1, w, st_v, sl_v, fam in seq:
                    if out and out[-1][2:] == (w, st_v, sl_v, fam) and out[-1][1] == b0:
                        out[-1] = (out[-1][0], b1, w, st_v, sl_v, fam)
                    else:
                        out.append((b0, b1, w, st_v, sl_v, fam))
                return out

            sdk_by_face = coalesce_by_face([(r[0], r[1], r[2], r[3], r[4], r[5]) for r in sdk_runs])
            dw_by_face = coalesce_by_face(dw_runs)
            self.assertEqual(sdk_by_face, dw_by_face, f"SDK fallback faces {sdk_by_face} != DirectWrite {dw_by_face}")

            # Compare Windows host system fallback using the shipped fonts/fallback.json directly
            # (never synthesized from DirectWrite output) and inspected face family/WWS metadata
            # against Windows system IDWriteFontFallback on the exact same mixed string!
            sr = private_desktop.run(
                [str(exe), "--dump-system-runs", win_path(fonts_dir / "fallback.json"), utf8_bytes.hex()],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(sr.returncode, 0, sr.stdout + sr.stderr)
            sdk_sys_raw = []
            for ln in sr.stdout.splitlines():
                parts = ln.strip().split()
                if len(parts) >= 6:
                    sdk_sys_raw.append((int(parts[0]), int(parts[1]), int(parts[2]), int(parts[3]), int(parts[4]), " ".join(parts[5:])))
            sdk_sys_by_face = coalesce_by_face(sdk_sys_raw)
            dw_sys_by_face = coalesce_by_face(dw_sys_runs)
            self.assertEqual(sdk_sys_by_face, dw_sys_by_face, f"SDK host system faces {sdk_sys_by_face} != DirectWrite system faces {dw_sys_by_face}")

        # 3. Independent planted-fault mutation checks (exact expected exit code per mutation).
        cc = next(c for c in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}") if c.is_file())
        orig_fb = (ROOT / "ui" / "fallback.c").read_text(encoding="utf-8")
        mutations = [
            (
                "selection_always_primary",
                10,
                "if (fb_font_covers_all(primary, cps, cp_count)) return primary;",
                "return primary;",
            ),
            (
                "split_grapheme_per_char",
                12,
                "while (j < cp_count && gbreaks[j] == 0u) ++j;",
                "/* mutated: do not group grapheme */",
            ),
            (
                "omit_hex_digits",
                13,
                "for (int d = 0; d < ndigits; ++d) {\n        int row = d / cols;",
                "for (int d = 0; d < 0; ++d) {\n        int row = d / cols;",
            ),
            (
                "coalesce_missing_clusters",
                14,
                "if (chosen != NULL && rcount > 0u &&",
                "if (rcount > 0u &&",
            ),
            (
                "wrong_missing_advance",
                15,
                "if (adv_px < min_box_w + 2) adv_px = min_box_w + 2;",
                "adv_px = 4;",
            ),
            (
                "corrupt_supp_digits",
                16,
                "int ndigits = six ? 6 : 4;",
                "int ndigits = 4;",
            ),
        ]
        probe_c = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fallback.h"
#include "text.h"
static void *m_alloc(void *c, size_t n) { (void)c; return malloc(n ? n : 1); }
static void *m_realloc(void *c, void *p, size_t o, size_t n) { (void)c; (void)o; return realloc(p, n ? n : 1); }
static void m_free(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }
static uint8_t *slurp(const char *p, size_t *sz) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)n); if (!b) { fclose(f); return NULL; }
    fread(b, 1, (size_t)n, f); fclose(f); *sz = (size_t)n; return b;
}
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    size_t s_sz = 0, l_sz = 0;
    uint8_t *s_buf = slurp(argv[1], &s_sz), *l_buf = slurp(argv[2], &l_sz);
    im_font f_sel, f_lato;
    if (!im_font_init(&f_sel, s_buf, s_sz) || !im_font_init(&f_lato, l_buf, l_sz)) return 3;
    im_allocator alloc = { .alloc = m_alloc, .realloc = m_realloc, .free = m_free, .ctx = NULL };
    im_font_fallback fb; im_font_fallback_init(&fb, alloc);
    im_font_fallback_add(&fb, 0, "Lato", &f_lato);
    /* Check 1 (rc=10): selection resolves sqrt to Lato. */
    uint32_t cp = 0x221Au, miss = 0;
    const im_font *chosen = im_fallback_resolve_cluster(&f_sel, &fb, &cp, 1, 0, &miss);
    if (chosen != &f_lato) return 10;
    /* Check 2 (rc=12): grapheme atomicity keeps e+U+0305 (base in Selawik, mark only in Lato) in 1 Lato run. */
    im_fallback_run *runs = NULL; uint32_t rc = 0;
    if (!im_fallback_split_runs(&f_sel, &fb, "e\xCC\x85", 3, alloc, &runs, &rc)) return 11;
    if (rc != 1u || runs[0].byte_end != 3u || runs[0].font != &f_lato) return 12;
    free(runs);
    /* Check 3 (rc=13): hex digits distinguish U+E000 and U+E001 boxes. */
    uint32_t p0[48 * 48] = {0}, p1[48 * 48] = {0};
    im_surface s0 = { .pixels = p0, .width = 48, .height = 48, .stride = 48, .scale = IM_ONE };
    im_surface s1 = { .pixels = p1, .width = 48, .height = 48, .stride = 48, .scale = IM_ONE };
    im_fallback_draw_missing_glyph(&s0, 4 * IM_ONE, 32 * IM_ONE, 24 * IM_ONE, 0xFFFFFFFFu, 0xE000u);
    im_fallback_draw_missing_glyph(&s1, 4 * IM_ONE, 32 * IM_ONE, 24 * IM_ONE, 0xFFFFFFFFu, 0xE001u);
    if (memcmp(p0, p1, sizeof(p0)) == 0) return 13;
    /* Check 4 (rc=14): adjacent PUA clusters are never coalesced. */
    if (!im_fallback_split_runs(&f_sel, &fb, "\xEE\x80\x80\xEE\x80\x81", 6, alloc, &runs, &rc)) return 14;
    if (rc != 2u || runs[0].first_missing_cp != 0xE000u || runs[1].first_missing_cp != 0xE001u) return 14;
    free(runs);
    /* Check 5 (rc=15): 12px missing-glyph advance strictly encloses minimum frame + margins. */
    if (im_fallback_missing_glyph_advance(12 * IM_ONE, 0xE000u) < 13 * IM_ONE) return 15;
    /* Check 6 (rc=16): supplementary 6-digit box draws ink in the 3rd digit column (distinct from 4-digit). */
    uint32_t ps6[48 * 48] = {0}, ps6_alt[48 * 48] = {0};
    im_surface s6 = { .pixels = ps6, .width = 48, .height = 48, .stride = 48, .scale = IM_ONE };
    im_surface s6a = { .pixels = ps6_alt, .width = 48, .height = 48, .stride = 48, .scale = IM_ONE };
    im_fallback_draw_missing_glyph(&s6, 4 * IM_ONE, 32 * IM_ONE, 24 * IM_ONE, 0xFFFFFFFFu, 0x10FFFDu);
    im_fallback_draw_missing_glyph(&s6a, 4 * IM_ONE, 32 * IM_ONE, 24 * IM_ONE, 0xFFFFFFFFu, 0x01FFFDu);
    if (memcmp(ps6, ps6_alt, sizeof(ps6)) == 0) return 16;
    /* Check 7 (rc=17): Calculator √ raster through im_text_layout_draw matches direct Lato draw. */
    im_text_style tst = { .font = &f_sel, .font_size = 24 * IM_ONE, .color = 0xFFFFFFFFu, .fallback = &fb };
    im_text_layout tlay;
    if (!im_text_layout_build(&tlay, alloc, "\xE2\x88\x9A", 3, &tst)) return 17;
    uint32_t pc0[48 * 48] = {0}, pc1[48 * 48] = {0};
    im_surface sc0 = { .pixels = pc0, .width = 48, .height = 48, .stride = 48, .scale = IM_ONE };
    im_surface sc1 = { .pixels = pc1, .width = 48, .height = 48, .stride = 48, .scale = IM_ONE };
    im_text_layout_draw(&sc0, alloc, &tlay, &tst, 4 * IM_ONE, 4 * IM_ONE);
    im_font_draw_glyph(&sc1, alloc, &f_lato, im_font_glyph_index(&f_lato, 0x221Au),
                       4 * IM_ONE + tlay.glyphs[0].x, 4 * IM_ONE + tlay.glyphs[0].y, tst.font_size, tst.color);
    im_text_layout_destroy(&tlay);
    if (memcmp(pc0, pc1, sizeof(pc0)) != 0) return 17;
    im_font_fallback_destroy(&fb);
    free(s_buf); free(l_buf);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="fb_mut_") as mtd:
            mp = Path(mtd)
            (mp / "probe.c").write_text(probe_c, encoding="utf-8")
            base_srcs = [
                ROOT / "ui" / "bidi.c", ROOT / "ui" / "breaks.c", ROOT / "ui" / "clip.c", ROOT / "ui" / "draw.c",
                ROOT / "ui" / "font.c", ROOT / "ui" / "font_variable.c", ROOT / "ui" / "fontset.c", ROOT / "ui" / "glyphs.c",
                ROOT / "ui" / "gpos.c", ROOT / "ui" / "gsub.c", ROOT / "ui" / "layer.c", ROOT / "ui" / "paragraph.c",
                ROOT / "ui" / "path.c", ROOT / "ui" / "text.c", ROOT / "ui" / "theme.c",
                ROOT / "ui" / "theme_data.c", ROOT / "ui" / "transform.c",
                ROOT / "parts" / "unicode" / "unicode.c", ROOT / "parts" / "unicode" / "unicode_data.c",
            ]
            c_flags = ["-std=gnu23", "-O2", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"), "-I", str(ROOT / "parts" / "unicode")]
            base_objs = []
            for s in base_srcs:
                o = mp / (s.stem + ".o")
                cr = subprocess.run([str(cc), *c_flags, "-c", str(s), "-o", str(o)], capture_output=True, text=True, timeout=60)
                self.assertEqual(cr.returncode, 0, cr.stdout + cr.stderr)
                base_objs.append(str(o))
            probe_o = mp / "probe.o"
            cr = subprocess.run([str(cc), *c_flags, "-c", str(mp / "probe.c"), "-o", str(probe_o)], capture_output=True, text=True, timeout=30)
            self.assertEqual(cr.returncode, 0, cr.stdout + cr.stderr)

            # Control: unmutated ui/fallback.c must pass (rc == 0).
            w_sel = win_path(fonts_dir / "selawk.ttf")
            w_lato = win_path(fonts_dir / "Lato-Regular.ttf")
            ctrl_exe = mp / "ctrl.exe"
            cr = subprocess.run(
                [str(cc), *c_flags, str(ROOT / "ui" / "fallback.c"), str(probe_o), *base_objs, "-o", str(ctrl_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(cr.returncode, 0, cr.stdout + cr.stderr)
            rr = private_desktop.run([str(ctrl_exe), w_sel, w_lato],
                                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(rr.returncode, 0, f"control probe failed: rc={rr.returncode}")

            for name, expected_rc, target, repl in mutations:
                self.assertIn(target, orig_fb, f"mutation anchor missing for {name}")
                m_src = mp / f"fallback_{name}.c"
                m_src.write_text(orig_fb.replace(target, repl), encoding="utf-8")
                m_exe = mp / f"mut_{name}.exe"
                cr = subprocess.run(
                    [str(cc), *c_flags, str(m_src), str(probe_o), *base_objs, "-o", str(m_exe)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(cr.returncode, 0, f"mutated {name} failed to compile: {cr.stdout + cr.stderr}")
                rr = private_desktop.run([str(m_exe), w_sel, w_lato],
                                    capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
                self.assertEqual(rr.returncode, expected_rc, f"planted fault {name}: got rc={rr.returncode}, expected {expected_rc}")

            # 7th independent mutation in ui/text.c: drawing fallback glyph_id with style->font instead of cached_use must fail rc=17.
            orig_text_c = (ROOT / "ui" / "text.c").read_text(encoding="utf-8")
            text_anchor = "im_font_draw_glyph(surface, alloc, cached_use, g->glyph_id, gx, gy, style->font_size, style->color)"
            self.assertIn(text_anchor, orig_text_c)
            m_text = mp / "text_corrupt_raster.c"
            m_text.write_text(orig_text_c.replace(text_anchor, text_anchor.replace("cached_use", "style->font"), 1), encoding="utf-8")
            non_text_objs = [o for o in base_objs if Path(o).name != "text.o"]
            m_exe7 = mp / "mut_corrupt_calc_raster.exe"
            cr = subprocess.run(
                [str(cc), *c_flags, str(ROOT / "ui" / "fallback.c"), str(m_text), str(probe_o), *non_text_objs, "-o", str(m_exe7)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(cr.returncode, 0, f"mutated corrupt_calc_raster failed to compile: {cr.stdout + cr.stderr}")
            rr = private_desktop.run([str(m_exe7), w_sel, w_lato],
                                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(rr.returncode, 17, f"planted fault corrupt_calc_raster: got rc={rr.returncode}, expected 17")

    def test_fixed_point_text_and_fonts(self):
        exe = BUILD / "test" / "test-text.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 1. Synthetic CFF v1 (gsubr+lsubr+hintmask+cubic), CFF2 refusal, 2-face TTC,
        #    TTF off-curve start & point-attached composite, OOM+retry, UTF-8, UAX #14/#29 breaks.
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_text: ALL PASSED", res.stdout)

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        # 2. Required pinned Selawik and Cascadia Code faces (auto-fetched into cache with SHA-256 check) + Segoe UI.
        import io
        import urllib.request
        import zipfile

        def ensure_pinned_font(filename: str, url: str, zip_sha: str, member: str, font_sha: str) -> Path:
            dest = Path.home() / ".cache/impossible-sdk/fonts" / filename
            if not dest.is_file() or hashlib.sha256(dest.read_bytes()).hexdigest() != font_sha:
                dest.parent.mkdir(parents=True, exist_ok=True)
                zip_bytes = urllib.request.urlopen(url, timeout=60).read()
                self.assertEqual(hashlib.sha256(zip_bytes).hexdigest(), zip_sha, f"{filename} release archive SHA-256 mismatch")
                with zipfile.ZipFile(io.BytesIO(zip_bytes)) as zf:
                    font_bytes = zf.read(member)
                self.assertEqual(hashlib.sha256(font_bytes).hexdigest(), font_sha, f"{filename} SHA-256 mismatch")
                tmp_font = dest.with_suffix(".ttf.tmp")
                tmp_font.write_bytes(font_bytes)
                tmp_font.replace(dest)
            self.assertTrue(dest.is_file(), f"missing required test face at {dest}")
            self.assertEqual(hashlib.sha256(dest.read_bytes()).hexdigest(), font_sha)
            return dest

        selawik = ensure_pinned_font(
            "selawk.ttf",
            "https://github.com/microsoft/Selawik/releases/download/1.01/Selawik_Release.zip",
            "3f62c51e05e3b5a1e6241cf92a371f0be2ea1183aa87b30718bbd40832a8d423",
            "selawk.ttf",
            "e9d98518d8ac2817782a9a382430463a2e0793ea68350b695bb727d9a830ee1c",
        )
        cascadia = ensure_pinned_font(
            "CascadiaCode-2407.24.ttf",
            "https://github.com/microsoft/cascadia-code/releases/download/v2407.24/CascadiaCode-2407.24.zip",
            "e67a68ee3386db63f48b9054bd196ea752bc6a4ebb4df35adce6733da50c8474",
            "ttf/CascadiaCode.ttf",
            "54eae6e26961e980eb3e1ec4ee30f6d3ba7a932a2028832baceb91cc65844a65",
        )

        win_selawik = win_path(selawik)
        win_cascadia = win_path(cascadia)
        font_checks = [
            (win_selawik, 352, 3),
            (win_cascadia, None, None),
            (r"C:\Windows\Fonts\segoeui.ttf", None, None),
        ]
        for fpath, expected_total, expected_empty in font_checks:
            r = private_desktop.run([str(exe), "--all-glyphs", fpath], capture_output=True, text=True, stdin=subprocess.DEVNULL)
            self.assertEqual(r.returncode, 0, f"{fpath}: {r.stdout}{r.stderr}")
            if expected_total is not None:
                expected_inked = expected_total - expected_empty
                self.assertIn(f"total={expected_total} ok={expected_total} empty={expected_empty} inked={expected_inked}", r.stdout)
            else:
                import re
                m = re.search(r"total=(\d+) ok=(\d+) empty=(\d+) inked=(\d+)", r.stdout)
                self.assertIsNotNone(m, f"{fpath}: missing glyph summary in {r.stdout}")
                tot, ok, emp, ink = (int(m.group(i)) for i in range(1, 5))
                self.assertGreater(tot, 100, f"{fpath}: unexpectedly few glyphs")
                self.assertEqual(ok, tot, f"{fpath}: not all glyphs drew")
                self.assertEqual(emp + ink, tot, f"{fpath}: empty + inked != total")
            self.assertIn("clip_ok=1 leaked=0", r.stdout)

        # 3. DirectWrite / WPF GlyphTypeface exact nominal advance width AND glyph outline bounding box comparison
        #    across Selawik, Cascadia Code, and Segoe UI (14px & 13.5px).
        dw_fonts = [win_selawik, win_cascadia, r"C:\Windows\Fonts\segoeui.ttf"]
        pwsh = "powershell.exe" if os.name != "nt" else "powershell"
        ps_list = ", ".join(f'"{f}"' for f in dw_fonts)
        ps_script = (
            "Add-Type -AssemblyName PresentationCore\n"
            "$inv = [System.Globalization.CultureInfo]::InvariantCulture\n"
            f"foreach ($f in @({ps_list})) {{\n"
            "  $gt = New-Object System.Windows.Media.GlyphTypeface($f)\n"
            "  for ($cp = 32; $cp -le 126; $cp++) {\n"
            "    $gid = $gt.CharacterToGlyphMap[$cp]\n"
            "    $adv = $gt.AdvanceWidths[$gid]\n"
            "    $b = $gt.GetGlyphOutline($gid, 1.0, 1.0).Bounds\n"
            "    if ($b.IsEmpty) { $box = 'EMPTY' } else {\n"
            '      $box = ($b.Left.ToString("R", $inv) + "," + (-$b.Bottom).ToString("R", $inv) + "," + $b.Right.ToString("R", $inv) + "," + (-$b.Top).ToString("R", $inv))\n'
            "    }\n"
            '    Write-Output ("DW|$f|$cp|$gid|" + $adv.ToString("R", $inv) + "|" + $box)\n'
            "  }\n"
            "}\n"
        )
        dw_res = subprocess.run([pwsh, "-NoProfile", "-Command", ps_script], capture_output=True, text=True, stdin=subprocess.DEVNULL)
        self.assertEqual(dw_res.returncode, 0, dw_res.stderr)
        dw_adv = {}
        for line in dw_res.stdout.splitlines():
            parts = line.strip().split("|")
            if len(parts) == 6 and parts[0] == "DW":
                box_s = parts[5]
                box = None if box_s == "EMPTY" else tuple(float(v) for v in box_s.split(","))
                dw_adv[(parts[1], int(parts[2]))] = (int(parts[3]), float(parts[4]), box)
        self.assertEqual(len(dw_adv), 95 * len(dw_fonts))

        metric_runs = [
            (win_selawik, 14.0),
            (win_cascadia, 14.0),
            (r"C:\Windows\Fonts\segoeui.ttf", 14.0),
            (r"C:\Windows\Fonts\segoeui.ttf", 13.5),
        ]
        for fpath, size_px in metric_runs:
            size_fx = int(round(size_px * 65536.0))
            mr = private_desktop.run([str(exe), "--metrics", fpath, str(size_fx)], capture_output=True, text=True, stdin=subprocess.DEVNULL)
            self.assertEqual(mr.returncode, 0, mr.stdout + mr.stderr)
            upem = None
            checked = 0
            inked_dx_sum = 0.0
            inked_dy_sum = 0.0
            inked_count = 0
            for line in mr.stdout.splitlines():
                if line.startswith("FONT "):
                    for tok in line.split()[1:]:
                        if tok.startswith("upem="):
                            upem = int(tok.split("=")[1])
                elif line.startswith("CP "):
                    self.assertIsNotNone(upem, f"{fpath}: missing FONT upem header")
                    kv = line.split()
                    cp = int(kv[1])
                    gid = int(kv[2].split("=")[1])
                    adv_fx = int(kv[4].split("=")[1])
                    sdk_box = tuple(int(v) for v in kv[5].split("=")[1].split(","))
                    ink_s = kv[6].split("=")[1]
                    sdk_ink = None if ink_s == "EMPTY" else tuple(int(v) for v in ink_s.split(","))
                    dw_gid, dw_em, dw_box_em = dw_adv[(fpath, cp)]
                    self.assertEqual(gid, dw_gid, f"{fpath} cp={cp} gid")
                    expected_fx = int(round(dw_em * size_px * 65536.0))
                    self.assertLessEqual(abs(adv_fx - expected_fx), 1, f"{fpath} size={size_px} cp={cp}")
                    if dw_box_em is None:
                        self.assertEqual(sdk_box, (0, 0, 0, 0), f"{fpath} cp={cp} empty box")
                        self.assertIsNone(sdk_ink, f"{fpath} cp={cp} empty glyph drew ink")
                    else:
                        dw_box_u = tuple(int(round(v * upem)) for v in dw_box_em)
                        # TrueType glyf header stores control-point bounds; curve bounds lie within control-point bounds.
                        for i in range(4):
                            self.assertLessEqual(
                                abs(sdk_box[i] - dw_box_u[i]),
                                max(2, upem // 100),
                                f"{fpath} cp={cp} box[{i}] sdk={sdk_box} dw={dw_box_u}",
                            )
                        self.assertIsNotNone(sdk_ink, f"{fpath} cp={cp} non-empty glyph drew no ink")
                        # One-sided geometric enclosure check: anti-aliased coverage can never light a pixel
                        # strictly outside [floor(left), ceil(right)] x [floor(top), ceil(bottom)], and may
                        # shrink an edge inward by 1 px only when the subpixel overhang into the outer pixel
                        # is < 0.05 px. Every rigid 1-px shift (+X, -X, +Y, -Y) of any glyph is therefore refused.
                        import math
                        raw_ink = (
                            dw_box_em[0] * size_px,
                            -dw_box_em[3] * size_px,
                            dw_box_em[2] * size_px,
                            -dw_box_em[1] * size_px,
                        )
                        def ink_matches_outline(ink, raw):
                            l_min = math.floor(raw[0])
                            l_max = l_min + (1 if (l_min + 1 - raw[0]) < 0.05 else 0)
                            t_min = math.floor(raw[1])
                            t_max = t_min + (1 if (t_min + 1 - raw[1]) < 0.05 else 0)
                            r_max = math.ceil(raw[2])
                            r_min = r_max - (1 if (raw[2] - (r_max - 1)) < 0.05 else 0)
                            b_max = math.ceil(raw[3])
                            b_min = b_max - (1 if (raw[3] - (b_max - 1)) < 0.05 else 0)
                            return (
                                l_min <= ink[0] <= l_max
                                and t_min <= ink[1] <= t_max
                                and r_min <= ink[2] <= r_max
                                and b_min <= ink[3] <= b_max
                            )

                        self.assertTrue(
                            ink_matches_outline(sdk_ink, raw_ink),
                            f"{fpath} size={size_px} cp={cp} ink={sdk_ink} raw={raw_ink}",
                        )
                        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                            shifted = (sdk_ink[0] + dx, sdk_ink[1] + dy, sdk_ink[2] + dx, sdk_ink[3] + dy)
                            self.assertFalse(
                                ink_matches_outline(shifted, raw_ink),
                                f"{fpath} size={size_px} cp={cp} accepted 1-px shift ({dx},{dy}): {shifted} raw={raw_ink}",
                            )
                        dw_ink = (math.floor(raw_ink[0]), math.floor(raw_ink[1]), math.ceil(raw_ink[2]), math.ceil(raw_ink[3]))
                        inked_dx_sum += ((sdk_ink[0] - dw_ink[0]) + (sdk_ink[2] - dw_ink[2])) * 0.5
                        inked_dy_sum += ((sdk_ink[1] - dw_ink[1]) + (sdk_ink[3] - dw_ink[3])) * 0.5
                        inked_count += 1
                    checked += 1
            self.assertEqual(checked, 95)
            self.assertGreater(inked_count, 90)
            self.assertLess(abs(inked_dx_sum / inked_count), 0.5, f"{fpath} size={size_px}: systematic X glyph shift")
            self.assertLess(abs(inked_dy_sum / inked_count), 0.5, f"{fpath} size={size_px}: systematic Y glyph shift")
            if fpath.endswith("segoeui.ttf"):
                self.assertIn("KERN AV=", mr.stdout)
                self.assertIn("TAIL ", mr.stdout)

        # 4. Paragraph wrapping & alignment (Left/Center/Right) with Segoe UI:
        #    verify equal line counts across alignments, UAX #14 hyphen break, and alignment origins.
        para = "Fixed-point text shapes Segoe UI paragraphs with self-contained line breaks across narrow widths."
        with tempfile.TemporaryDirectory() as td:
            tf = Path(td) / "para.txt"
            tf.write_text(para, encoding="utf-8")
            win_tf = win_path(tf)
            size_fx = 14 * 65536
            max_w_fx = 220 * 65536
            lines_by_align = {}
            for align in (0, 1, 2):
                lr = private_desktop.run(
                    [str(exe), "--layout", r"C:\Windows\Fonts\segoeui.ttf", str(size_fx), str(max_w_fx), str(align), "1", win_tf],
                    capture_output=True, text=True, stdin=subprocess.DEVNULL,
                )
                self.assertEqual(lr.returncode, 0, lr.stdout + lr.stderr)
                lns = []
                for line in lr.stdout.splitlines():
                    if line.startswith("LINE "):
                        toks = {kv.split("=")[0]: int(kv.split("=")[1]) for kv in line.split()[2:]}
                        lns.append(toks)
                self.assertGreaterEqual(len(lns), 3)
                lines_by_align[align] = lns

            # All 3 alignments produce identical line counts, line breaks, and visible widths, with exact Left/Center/Right origins.
            self.assertEqual(len(lines_by_align[0]), len(lines_by_align[1]))
            self.assertEqual(len(lines_by_align[0]), len(lines_by_align[2]))
            for l0, l1, l2 in zip(lines_by_align[0], lines_by_align[1], lines_by_align[2]):
                self.assertEqual((l0["bs"], l0["be"], l0["w"]), (l1["bs"], l1["be"], l1["w"]))
                self.assertEqual((l0["bs"], l0["be"], l0["w"]), (l2["bs"], l2["be"], l2["w"]))
                self.assertEqual(l0["x"], 0)
                self.assertEqual(l1["x"], (max_w_fx - l0["w"]) // 2)
                self.assertEqual(l2["x"], max_w_fx - l0["w"])
                self.assertLessEqual(l0["w"], max_w_fx)
            # Reconstructed slices cover the full paragraph without dropping bytes.
            rebuilt = "".join(para[ln["bs"]:ln["be"]] for ln in lines_by_align[0])
            self.assertEqual(rebuilt, para)
            # Verify UAX #14 breaks after hyphen when a hyphenated word straddles the margin.
            narrow_w = 60 * 65536
            hr = subprocess.run(
                [str(exe), "--layout", r"C:\Windows\Fonts\segoeui.ttf", str(size_fx), str(narrow_w), "0", "1", win_tf],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(hr.returncode, 0, hr.stdout + hr.stderr)
            first_line = next(line for line in hr.stdout.splitlines() if line.startswith("LINE 0 "))
            toks0 = {kv.split("=")[0]: int(kv.split("=")[1]) for kv in first_line.split()[2:]}
            self.assertEqual(para[toks0["bs"]:toks0["be"]], "Fixed-")


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class PngAndBmpWriters(unittest.TestCase):
    @staticmethod
    def _parse_and_verify_png_chunks(
        data: bytes,
        expected_unique_colors: int | None = None,
        expected_translucent_colors: int | None = None,
    ):
        import struct
        import zlib

        if len(data) < 8 or data[:8] != b"\x89PNG\r\n\x1a\n":
            raise AssertionError("bad PNG signature")
        pos = 8
        chunks = []
        while pos < len(data):
            if pos + 12 > len(data):
                raise AssertionError("truncated PNG chunk")
            clen = struct.unpack(">I", data[pos : pos + 4])[0]
            ctype = data[pos + 4 : pos + 8]
            if pos + 12 + clen > len(data):
                raise AssertionError("chunk extends past EOF")
            payload = data[pos + 8 : pos + 8 + clen]
            crc_got = struct.unpack(">I", data[pos + 8 + clen : pos + 12 + clen])[0]
            crc_exp = zlib.crc32(ctype + payload) & 0xFFFFFFFF
            if crc_got != crc_exp:
                raise AssertionError(f"bad CRC on {ctype!r}")
            chunks.append((ctype, payload))
            pos += 12 + clen
        if pos != len(data):
            raise AssertionError("trailing bytes after IEND")
        if not chunks or chunks[0][0] != b"IHDR" or chunks[-1][0] != b"IEND" or chunks[-1][1] != b"":
            raise AssertionError("invalid IHDR/IEND framing")

        w, h, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", chunks[0][1])
        if (comp, filt, interlace) != (0, 0, 0):
            raise AssertionError("unexpected IHDR compression/filter/interlace")

        names = [c[0] for c in chunks]
        plte = None
        trns = None
        idat_parts = []
        if color_type == 3:
            if len(names) < 4 or names[1] != b"PLTE":
                raise AssertionError(f"indexed PNG missing PLTE: {names}")
            plte = chunks[1][1]
            if len(plte) == 0 or (len(plte) % 3) != 0:
                raise AssertionError("invalid PLTE length")
            if expected_unique_colors is not None and len(plte) != expected_unique_colors * 3:
                raise AssertionError(f"PLTE has {len(plte)//3} entries, expected exact {expected_unique_colors}")
            idx = 2
            if idx < len(names) and names[idx] == b"tRNS":
                trns = chunks[idx][1]
                if not trns or trns[-1] == 255 or len(trns) > len(plte) // 3:
                    raise AssertionError(f"tRNS is not shortest necessary: len={len(trns)}")
                if expected_translucent_colors is not None and len(trns) != expected_translucent_colors:
                    raise AssertionError(f"tRNS len={len(trns)} != distinct translucent count={expected_translucent_colors}")
                idx += 1
            elif expected_translucent_colors is not None and expected_translucent_colors > 0:
                raise AssertionError(f"missing tRNS for {expected_translucent_colors} translucent colors")
            for t, p in chunks[idx:-1]:
                if t != b"IDAT":
                    raise AssertionError(f"unexpected chunk {t!r} in indexed PNG: {names}")
                idat_parts.append(p)
        else:
            for t, p in chunks[1:-1]:
                if t != b"IDAT":
                    raise AssertionError(f"unexpected chunk {t!r} in color_type={color_type} PNG: {names}")
                idat_parts.append(p)
        if not idat_parts:
            raise AssertionError("missing IDAT")

        dec = zlib.decompressobj(15)
        raw_filtered = dec.decompress(b"".join(idat_parts)) + dec.flush()
        if not dec.eof or dec.unused_data != b"" or dec.unconsumed_tail != b"":
            raise AssertionError("IDAT zlib stream has trailing/unconsumed bytes")

        return w, h, bit_depth, color_type, raw_filtered

    @staticmethod
    def _verify_min_sad_filters(w: int, h: int, bit_depth: int, color_type: int, raw_filtered: bytes):
        spp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color_type]
        row_bytes = (w * spp * bit_depth + 7) // 8
        bpp = max(1, (spp * bit_depth) // 8)
        if len(raw_filtered) != (row_bytes + 1) * h:
            raise AssertionError(f"inflated IDAT size {len(raw_filtered)} != {(row_bytes + 1) * h}")

        def paeth(a: int, b: int, c: int) -> int:
            p = a + b - c
            pa = abs(p - a)
            pb = abs(p - b)
            pc = abs(p - c)
            if pa <= pb and pa <= pc:
                return a
            if pb <= pc:
                return b
            return c

        prev = None
        for y in range(h):
            off = y * (row_bytes + 1)
            f_used = raw_filtered[off]
            if f_used > 4:
                raise AssertionError(f"invalid filter byte {f_used}")
            filt = raw_filtered[off + 1 : off + 1 + row_bytes]
            # Reconstruct unfiltered row
            cur = bytearray(row_bytes)
            for i in range(row_bytes):
                a = cur[i - bpp] if i >= bpp else 0
                b = prev[i] if prev is not None else 0
                c = prev[i - bpp] if (prev is not None and i >= bpp) else 0
                if f_used == 0:
                    cur[i] = filt[i]
                elif f_used == 1:
                    cur[i] = (filt[i] + a) & 0xFF
                elif f_used == 2:
                    cur[i] = (filt[i] + b) & 0xFF
                elif f_used == 3:
                    cur[i] = (filt[i] + ((a + b) >> 1)) & 0xFF
                else:
                    cur[i] = (filt[i] + paeth(a, b, c)) & 0xFF

            # Verify f_used achieves the minimum SAD across all 5 filters
            sads = []
            for f in range(5):
                sad = 0
                for i in range(row_bytes):
                    x = cur[i]
                    a = cur[i - bpp] if i >= bpp else 0
                    b = prev[i] if prev is not None else 0
                    c = prev[i - bpp] if (prev is not None and i >= bpp) else 0
                    if f == 0:
                        v = x
                    elif f == 1:
                        v = (x - a) & 0xFF
                    elif f == 2:
                        v = (x - b) & 0xFF
                    elif f == 3:
                        v = (x - ((a + b) >> 1)) & 0xFF
                    else:
                        v = (x - paeth(a, b, c)) & 0xFF
                    sad += v if v < 128 else (256 - v)
                sads.append(sad)
            if sads[f_used] != min(sads):
                raise AssertionError(f"row {y} filter {f_used} SAD={sads[f_used]} > min={min(sads)} ({sads})")
            prev = cur

    @staticmethod
    def _pillow_reference_png(w: int, h: int, rgba: bytes) -> bytes:
        import io
        from PIL import Image

        im = Image.frombytes("RGBA", (w, h), rgba)
        # Choose Pillow's matching lossless mode (1/L/P/LA/RGB/RGBA) with compress_level=6.
        all_opaque = True
        all_gray = True
        uniq = set()
        for i in range(0, len(rgba), 4):
            r, g, b, a = rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]
            if a != 255:
                all_opaque = False
            if r != g or g != b:
                all_gray = False
            if len(uniq) <= 257:
                uniq.add((r, g, b, a))

        candidates = []
        if all_opaque and all_gray:
            if all(c[0] in (0, 255) for c in uniq):
                buf = io.BytesIO()
                im.convert("L").point(lambda p: 255 if p else 0).convert("1").save(buf, format="PNG", compress_level=6)
                candidates.append(buf.getvalue())
            buf = io.BytesIO()
            im.convert("L").save(buf, format="PNG", compress_level=6)
            candidates.append(buf.getvalue())
        elif all_gray:
            buf = io.BytesIO()
            im.convert("LA").save(buf, format="PNG", compress_level=6)
            candidates.append(buf.getvalue())
        elif all_opaque:
            buf = io.BytesIO()
            im.convert("RGB").save(buf, format="PNG", compress_level=6)
            candidates.append(buf.getvalue())
        else:
            buf = io.BytesIO()
            im.save(buf, format="PNG", compress_level=6)
            candidates.append(buf.getvalue())

        if len(uniq) <= 256:
            # Lossless Pillow indexed P mode for BOTH opaque and translucent palettes (translucent sorted first).
            pal_list = sorted(uniq, key=lambda c: (c[3] == 255, c[3], c[0], c[1], c[2]))
            cmap = {c: idx for idx, c in enumerate(pal_list)}
            idx_bytes = bytes(cmap[(rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3])] for i in range(0, len(rgba), 4))
            pim = Image.frombytes("P", (w, h), idx_bytes)
            flat_pal = []
            for r, g, b, _ in pal_list:
                flat_pal.extend([r, g, b])
            pim.putpalette(flat_pal)
            trns_len = sum(1 for c in pal_list if c[3] < 255)
            buf = io.BytesIO()
            if trns_len > 0:
                pim.save(buf, format="PNG", compress_level=6, transparency=bytes(c[3] for c in pal_list[:trns_len]))
            else:
                pim.save(buf, format="PNG", compress_level=6)
            candidates.append(buf.getvalue())

        return min(candidates, key=len)

    def test_png_and_bmp_writers_color_types_filters_200_corpus_and_windows_wic(self):
        import hashlib
        import io
        import random
        import signal
        import struct
        import threading
        import zlib
        from PIL import Image

        exe = BUILD / "test" / "write-tests.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 1. Self-contained C unit tests (boundary refusals, 32-bit wrap, non-packed stride, exact-size OOM sweep).
        res = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("write_tests: ALL PASSED", res.stdout)

        proc = private_desktop.popen(
            [str(exe), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        killed = False
        timed_out = False
        active_op = ["startup"]

        def reap_proc():
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    stdin=subprocess.DEVNULL,
                )
            else:
                try:
                    os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
                except OSError:
                    proc.kill()

        def on_deadline():
            nonlocal timed_out, killed
            timed_out = True
            killed = True
            reap_proc()

        watchdog = threading.Timer(180.0, on_deadline)
        watchdog.daemon = True
        watchdog.start()

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        try:
            def read_exact(n: int) -> bytes:
                buf = bytearray()
                while len(buf) < n:
                    chunk = proc.stdout.read(n - len(buf))
                    if not chunk:
                        if timed_out:
                            raise TimeoutError(f"write-tests timed out during {active_op[0]}")
                        raise RuntimeError(f"EOF from write-tests during {active_op[0]}")
                    buf.extend(chunk)
                return bytes(buf)

            def encode_req(op: int, mode: int, eff: int, fmt: int, w: int, h: int, px: bytes, label: str):
                active_op[0] = label
                proc.stdin.write(struct.pack("<BBBBII", op, mode, eff, fmt, w, h) + px)
                proc.stdin.flush()
                err, leak, out_len = struct.unpack("<III", read_exact(12))
                out = read_exact(out_len) if out_len > 0 else b""
                return err, leak, out

            def rgba_to_bgra(rgba: bytes) -> bytes:
                b = bytearray(len(rgba))
                b[0::4] = rgba[2::4]
                b[1::4] = rgba[1::4]
                b[2::4] = rgba[0::4]
                b[3::4] = rgba[3::4]
                return bytes(b)

            # 2. All 5 PNG color types (0, 2, 3 including 1-bit odd-width, 4, 6) + exact chunks + min-SAD + Pillow + Windows WIC.
            import PIL
            self.assertEqual(getattr(PIL, "__version__", ""), "13.0.0", "Pinned Pillow 13.0.0 reference required")
            w_t, h_t = 32, 24
            def mk_rgba_wh(w_in, h_in, fn):
                buf = bytearray()
                for y in range(h_in):
                    for x in range(w_in):
                        buf.extend(fn(x, y))
                return bytes(buf)

            cases_png = [
                ("gray1", 1, 0, 1, w_t, h_t, mk_rgba_wh(w_t, h_t, lambda x, y: (255, 255, 255, 255) if ((x // 2 + y // 2) & 1) else (0, 0, 0, 255))),
                ("gray8", 1, 0, 8, w_t, h_t, mk_rgba_wh(w_t, h_t, lambda x, y: ((x * 7 + y * 5) & 255, (x * 7 + y * 5) & 255, (x * 7 + y * 5) & 255, 255))),
                ("rgb", 2, 2, 8, w_t, h_t, mk_rgba_wh(w_t, h_t, lambda x, y: ((x * 8) & 255, (y * 10) & 255, ((x + y) * 5) & 255, 255))),
                ("idx1_odd", 3, 3, 1, 31, h_t, mk_rgba_wh(31, h_t, lambda x, y: (220, 30, 40, 255) if ((x + y) & 1) else (30, 180, 70, 255))),
                ("idx_opaque", 3, 3, 2, w_t, h_t, mk_rgba_wh(w_t, h_t, lambda x, y: ([(220, 30, 40, 255), (30, 180, 70, 255), (40, 80, 230, 255), (240, 210, 50, 255)][(x // 4 + y // 4) & 3]))),
                ("idx_trns", 3, 3, 2, w_t, h_t, mk_rgba_wh(w_t, h_t, lambda x, y: ([(220, 30, 40, 0), (30, 180, 70, 127), (40, 80, 230, 255), (240, 210, 50, 255)][(x // 4 + y // 4) & 3]))),
                ("gray_alpha", 4, 4, 8, w_t, h_t, mk_rgba_wh(w_t, h_t, lambda x, y: ((x * 8) & 255, (x * 8) & 255, (x * 8) & 255, [0, 127, 255][(x + y) % 3]))),
                ("rgba", 5, 6, 8, w_t, h_t, mk_rgba_wh(w_t, h_t, lambda x, y: ((x * 8) & 255, (y * 10) & 255, ((x ^ y) * 7) & 255, [0, 127, 255][(x + y) % 3]))),
            ]

            wic_files = []
            with tempfile.TemporaryDirectory() as td:
                tdir = Path(td)
                for name, mode, want_ct, want_bd, cw, ch, rgba in cases_png:
                    uniq_set = {rgba[i : i + 4] for i in range(0, len(rgba), 4)}
                    trans_cnt = sum(1 for c in uniq_set if c[3] < 255)
                    for fmt_id, px_in in ((1, rgba), (0, rgba_to_bgra(rgba))):
                        err, leak, png_bytes = encode_req(0, mode, 1, fmt_id, cw, ch, px_in, f"png:{name}:fmt={fmt_id}")
                        self.assertEqual((err, leak), (0, 0), f"png {name} fmt={fmt_id} failed")
                        pw, ph, bd, ct, raw_f = self._parse_and_verify_png_chunks(
                            png_bytes,
                            expected_unique_colors=(len(uniq_set) if want_ct == 3 else None),
                            expected_translucent_colors=(trans_cnt if want_ct == 3 else None),
                        )
                        self.assertEqual((pw, ph, ct, bd), (cw, ch, want_ct, want_bd), f"{name}: IHDR mismatch")
                        self._verify_min_sad_filters(pw, ph, bd, ct, raw_f)
                        # Verify Pillow decodes to exact straight RGBA bytes.
                        pil_rgba = Image.open(io.BytesIO(png_bytes)).convert("RGBA").tobytes()
                        self.assertEqual(pil_rgba, rgba, f"{name}: Pillow RGBA mismatch")
                    fp = tdir / f"{name}.png"
                    fp.write_bytes(png_bytes)
                    wic_files.append(("png", name, fp, cw, ch, rgba_to_bgra(rgba)))

                # Self-test chunk checker: planting an unnecessary PLTE into an RGB PNG must be rejected!
                _, _, rgb_png = encode_req(0, 2, 1, 1, w_t, h_t, cases_png[2][6], "png:plte_selftest")
                fake_plte = struct.pack(">I", 3) + b"PLTE\x01\x02\x03" + struct.pack(">I", zlib.crc32(b"PLTE\x01\x02\x03") & 0xFFFFFFFF)
                bad_rgb = rgb_png[:33] + fake_plte + rgb_png[33:]
                with self.assertRaises(AssertionError):
                    self._parse_and_verify_png_chunks(bad_rgb)

                # 3. BMP with and without transparency (opaque 24-bpp BI_RGB + translucent 32-bpp V5 BI_BITFIELDS).
                bmp_opaque = cases_png[2][6]
                bmp_alpha = cases_png[7][6]
                for bname, bmode, want_dib, want_bpp, want_comp, rgba in (
                    ("bmp_opaque_auto", 0, 40, 24, 0, bmp_opaque),
                    ("bmp_opaque_24", 1, 40, 24, 0, bmp_opaque),
                    ("bmp_alpha_auto", 0, 124, 32, 3, bmp_alpha),
                    ("bmp_alpha_32", 2, 124, 32, 3, bmp_alpha),
                ):
                    for fmt_id, px_in in ((1, rgba), (0, rgba_to_bgra(rgba))):
                        err, leak, bmp_bytes = encode_req(1, bmode, 1, fmt_id, w_t, h_t, px_in, f"bmp:{bname}:fmt={fmt_id}")
                        self.assertEqual((err, leak), (0, 0), f"bmp {bname} fmt={fmt_id} failed")
                        dib_sz = struct.unpack("<I", bmp_bytes[14:18])[0]
                        bpp = struct.unpack("<H", bmp_bytes[28:30])[0]
                        comp = struct.unpack("<I", bmp_bytes[30:34])[0]
                        self.assertEqual((dib_sz, bpp, comp), (want_dib, want_bpp, want_comp), f"{bname}: DIB mismatch")
                    fp = tdir / f"{bname}.bmp"
                    fp.write_bytes(bmp_bytes)
                    wic_files.append(("bmp", bname, fp, w_t, h_t, rgba_to_bgra(rgba)))

                # Verify ALL PNG color types AND both opaque/translucent BMPs in Windows WIC (straight Bgra32)!
                # Pass paths as JSON data on stdin (never interpolated into single-quoted PowerShell literals).
                pwsh = "powershell.exe" if os.name != "nt" else "powershell"
                wic_payload = json.dumps(
                    [{"kind": kind, "name": name, "path": win_path(fp)} for kind, name, fp, _, _, _ in wic_files]
                )
                ps_script = "\n".join([
                    "Add-Type -AssemblyName PresentationCore",
                    "$sha = [System.Security.Cryptography.SHA256]::Create()",
                    "$items = [Console]::In.ReadToEnd() | ConvertFrom-Json",
                    "foreach ($it in $items) {",
                    "  $fs = [System.IO.File]::OpenRead($it.path)",
                    "  try {",
                    "    if ($it.kind -eq 'png') {",
                    "      $d = New-Object System.Windows.Media.Imaging.PngBitmapDecoder($fs, [System.Windows.Media.Imaging.BitmapCreateOptions]::PreservePixelFormat, [System.Windows.Media.Imaging.BitmapCacheOption]::OnLoad)",
                    "    } else {",
                    "      $d = New-Object System.Windows.Media.Imaging.BmpBitmapDecoder($fs, [System.Windows.Media.Imaging.BitmapCreateOptions]::PreservePixelFormat, [System.Windows.Media.Imaging.BitmapCacheOption]::OnLoad)",
                    "    }",
                    "    $f = $d.Frames[0]",
                    "    $conv = New-Object System.Windows.Media.Imaging.FormatConvertedBitmap($f, [System.Windows.Media.PixelFormats]::Bgra32, $null, 0)",
                    "    $stride = $conv.PixelWidth * 4; $buf = New-Object byte[] ($stride * $conv.PixelHeight)",
                    "    $conv.CopyPixels($buf, $stride, 0)",
                    "    $h = ([BitConverter]::ToString($sha.ComputeHash($buf)) -replace '-', '').ToLower()",
                    "    Write-Output ('WIC ' + $it.name + ' ' + $conv.PixelWidth + ' ' + $conv.PixelHeight + ' ' + $h)",
                    "  } finally { $fs.Dispose() }",
                    "}",
                ])
                wic_res = subprocess.run([pwsh, "-NoProfile", "-Command", ps_script], input=wic_payload, capture_output=True, text=True, timeout=60)
                self.assertEqual(wic_res.returncode, 0, wic_res.stdout + wic_res.stderr)
                wic_map = {}
                for line in wic_res.stdout.splitlines():
                    toks = line.strip().split()
                    if len(toks) == 5 and toks[0] == "WIC":
                        wic_map[toks[1]] = (int(toks[2]), int(toks[3]), toks[4])
                self.assertEqual(len(wic_map), len(wic_files))
                for _, name, _, cw, ch, exp_bgra in wic_files:
                    exp_sha = hashlib.sha256(exp_bgra).hexdigest()
                    self.assertEqual(wic_map[name], (cw, ch, exp_sha), f"Windows WIC Bgra32 mismatch for {name}")

            # 4. 200 strictly distinct deterministic pictures: BOTH min-SAD filter compliance AND
            #    per-picture 100 * sdk_bytes <= 103 * ref_bytes against Pillow (L6, including translucent P).
            rng = random.Random(20261125)
            seen_color_types = set()
            seen_digests = set()
            for idx in range(200):
                kind = idx % 8
                w = rng.choice([24, 32, 48, 64])
                h = rng.choice([24, 32, 48, 64])
                buf = bytearray(w * h * 4)
                if kind == 0:
                    # 1-bit B&W icon with per-idx period, phase, and stripe/checker mode (25 strictly distinct)
                    k = idx // 8
                    p = 2 * (1 + (k % 4))
                    ys = 1 + (k // 4)
                    for y in range(h):
                        for x in range(w):
                            v = 255 if ((((x + k) // p) ^ ((y // (p + ys)))) & 1) else 0
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes((v, v, v, 255))
                elif kind == 1:
                    # 2-bit or 4-bit grayscale badge with per-idx slope and phase (25 strictly distinct)
                    k = idx // 8
                    step = 85 if (k % 2 == 0) else 17
                    levels = 255 // step + 1
                    sx = 1 + (k % 5)
                    sy = 1 + ((k // 5) % 5)
                    for y in range(h):
                        for x in range(w):
                            v = (((x // sx) + (y // sy) + k) % levels) * step
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes((v, v, v, 255))
                elif kind == 2:
                    # 8-bit smooth grayscale gradient
                    for y in range(h):
                        for x in range(w):
                            v = (x * 4 + y * 3 + idx) & 255
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes((v, v, v, 255))
                elif kind == 3:
                    # Grayscale + alpha (type 4)
                    for y in range(h):
                        for x in range(w):
                            v = (x * 5 + y * 2 + idx) & 255
                            a = (x * 7 + y * 4 + idx) & 255
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes((v, v, v, a))
                elif kind == 4:
                    # Opaque palette UI sprite (4..32 colors, realistic smooth/banded regions)
                    n_c = rng.choice([4, 8, 16, 32])
                    pal = [(rng.randrange(256), rng.randrange(256), rng.randrange(256), 255) for _ in range(n_c)]
                    for y in range(h):
                        for x in range(w):
                            c = pal[((x // 4) + (y // 4) + (idx // 8)) % n_c]
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes(c)
                elif kind == 5:
                    # Translucent palette UI badge/sprite (8..32 colors: translucent outer ring + opaque inner bands)
                    n_c = rng.choice([8, 16, 32])
                    n_t = n_c // 2
                    pal_t = [(rng.randrange(256), rng.randrange(256), rng.randrange(256), rng.choice([0, 64, 128, 192])) for _ in range(n_t)]
                    pal_o = [(rng.randrange(256), rng.randrange(256), rng.randrange(256), 255) for _ in range(n_c - n_t)]
                    for y in range(h):
                        for x in range(w):
                            if y < h // 3:
                                c = pal_t[((x // 4) + (y // 4) + (idx // 8)) % n_t]
                            else:
                                c = pal_o[((x // 4) + (y // 4) + (idx // 8)) % (n_c - n_t)]
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes(c)
                elif kind == 6:
                    # Truecolor RGB smooth gradient (>256 colors)
                    for y in range(h):
                        for x in range(w):
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes(((x * 7 + idx) & 255, (y * 9 + idx * 3) & 255, ((x + y) * 5) & 255, 255))
                else:
                    # Truecolor RGBA gradient with varying alpha (>256 colors)
                    for y in range(h):
                        for x in range(w):
                            o = (y * w + x) * 4
                            buf[o : o + 4] = bytes(((x * 7 + idx) & 255, (y * 9 + idx) & 255, ((x ^ y) * 5) & 255, (x * 4 + y * 5) & 255))

                rgba = bytes(buf)
                seen_digests.add((w, h, hashlib.sha256(rgba).digest()))
                err, leak, sdk_png = encode_req(0, 0, 1, 1, w, h, rgba, f"corpus200:{idx}")
                self.assertEqual((err, leak), (0, 0), f"pic {idx} failed")
                uniq_set = {rgba[i : i + 4] for i in range(0, len(rgba), 4)}
                trans_cnt = sum(1 for c in uniq_set if c[3] < 255)
                pw, ph, bd, ct, raw_f = self._parse_and_verify_png_chunks(
                    sdk_png,
                    expected_unique_colors=(len(uniq_set) if len(uniq_set) <= 256 else None),
                    expected_translucent_colors=(trans_cnt if len(uniq_set) <= 256 else None),
                )
                self._verify_min_sad_filters(pw, ph, bd, ct, raw_f)
                seen_color_types.add(ct)
                self.assertEqual((pw, ph), (w, h))
                self.assertEqual(Image.open(io.BytesIO(sdk_png)).convert("RGBA").tobytes(), rgba, f"pic {idx} Pillow mismatch")

                ref_png = self._pillow_reference_png(w, h, rgba)
                self.assertLessEqual(
                    len(sdk_png) * 100,
                    len(ref_png) * 103,
                    f"pic {idx} (kind={kind}, {w}x{h}, ct={ct}, bd={bd}): sdk={len(sdk_png)} > 1.03 * ref={len(ref_png)} ({len(sdk_png)/len(ref_png):.4f}x)",
                )

            self.assertEqual(len(seen_digests), 200, f"expected 200 distinct pictures, got {len(seen_digests)}")
            # Confirm AUTO actually exercised Gray (0), RGB (2), Indexed (3), Gray+Alpha (4), and RGBA (6).
            self.assertEqual(seen_color_types, {0, 2, 3, 4, 6}, f"AUTO missed color types: {seen_color_types}")
        except Exception:
            killed = True
            reap_proc()
            raise
        finally:
            watchdog.cancel()
            if proc.stdin:
                proc.stdin.close()
            if proc.stdout:
                proc.stdout.close()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                killed = True
                reap_proc()
                proc.wait(timeout=5)
                raise
            err_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if proc.stderr:
                proc.stderr.close()
            if not killed:
                self.assertEqual(proc.returncode, 0, err_text)


@unittest.skipUnless(
    os.name == "nt" or "microsoft" in platform.release().lower(),
    "needs Windows, directly or through WSL",
)
class IcoAndCur(unittest.TestCase):
    """D02 T01 §11: ICO and CUR decoder, chooser, and writer verified against live Windows Win32 APIs."""

    @staticmethod
    def _build_synthetic_dib(w: int, h: int, bpp: int, zero_alpha_32: bool = False) -> tuple[bytes, bytes]:
        """Build an asymmetric DIB (BITMAPINFOHEADER + palette + XOR + 1-bpp AND) and expected straight BGRA8."""
        import struct
        xor_row = ((w * bpp + 31) // 32) * 4
        and_row = ((w + 31) // 32) * 4
        pal_entries = (1 << bpp) if bpp <= 8 else 0
        pal = bytearray()
        if pal_entries:
            for i in range(pal_entries):
                # Distinct asymmetric BGR palette entries
                r = (i * 53 + 17) & 255
                g = (i * 97 + 41) & 255
                b = (i * 131 + 73) & 255
                if i == 0:
                    r, g, b = 0, 0, 0
                pal.extend(bytes((b, g, r, 0)))

        xor_buf = bytearray(xor_row * h)
        and_buf = bytearray(and_row * h)
        expected = bytearray(w * h * 4)

        for y in range(h):
            dst_y = h - 1 - y
            for x in range(w):
                # Asymmetric pattern: top-left corner transparent, diagonal opaque
                transparent = ((x + y * 2) % 7 == 0)
                eo = (y * w + x) * 4
                if bpp <= 8:
                    idx = 0 if transparent else (1 + ((x * 3 + y * 5) % (pal_entries - 1)))
                    if bpp == 1:
                        if idx:
                            xor_buf[dst_y * xor_row + (x >> 3)] |= 1 << (7 - (x & 7))
                    elif bpp == 4:
                        if x & 1:
                            xor_buf[dst_y * xor_row + (x >> 1)] |= idx & 0x0F
                        else:
                            xor_buf[dst_y * xor_row + (x >> 1)] |= (idx & 0x0F) << 4
                    else:
                        xor_buf[dst_y * xor_row + x] = idx
                    b_c, g_c, r_c = pal[idx * 4], pal[idx * 4 + 1], pal[idx * 4 + 2]
                    a_c = 0 if transparent else 255
                elif bpp == 16:
                    r5 = 0 if transparent else ((x * 3 + 5) & 31)
                    g5 = 0 if transparent else ((y * 5 + 3) & 31)
                    b5 = 0 if transparent else (((x + y) * 2 + 1) & 31)
                    val = (r5 << 10) | (g5 << 5) | b5
                    struct.pack_into("<H", xor_buf, dst_y * xor_row + x * 2, val)
                    r_c = (r5 << 3) | (r5 >> 2)
                    g_c = (g5 << 3) | (g5 >> 2)
                    b_c = (b5 << 3) | (b5 >> 2)
                    a_c = 0 if transparent else 255
                elif bpp == 24:
                    r_c = 0 if transparent else ((x * 19 + 11) & 255)
                    g_c = 0 if transparent else ((y * 23 + 7) & 255)
                    b_c = 0 if transparent else (((x * 7 + y * 13) + 29) & 255)
                    xor_buf[dst_y * xor_row + x * 3 + 0] = b_c
                    xor_buf[dst_y * xor_row + x * 3 + 1] = g_c
                    xor_buf[dst_y * xor_row + x * 3 + 2] = r_c
                    a_c = 0 if transparent else 255
                else:
                    if zero_alpha_32:
                        r_c = 0 if transparent else ((x * 17 + 9) & 255)
                        g_c = 0 if transparent else ((y * 29 + 5) & 255)
                        b_c = 0 if transparent else (((x + y * 3) * 11) & 255)
                        a_raw = 0
                        a_c = 0 if transparent else 255
                    else:
                        r_c = (x * 21 + 13) & 255
                        g_c = (y * 19 + 31) & 255
                        b_c = ((x * 5 + y * 17) + 7) & 255
                        a_raw = 0 if transparent else (128 if ((x + y) & 1) else 255)
                        a_c = a_raw
                    xor_buf[dst_y * xor_row + x * 4 + 0] = b_c
                    xor_buf[dst_y * xor_row + x * 4 + 1] = g_c
                    xor_buf[dst_y * xor_row + x * 4 + 2] = r_c
                    xor_buf[dst_y * xor_row + x * 4 + 3] = a_raw

                if transparent:
                    and_buf[dst_y * and_row + (x >> 3)] |= 1 << (7 - (x & 7))
                expected[eo : eo + 4] = bytes((b_c, g_c, r_c, a_c))

        hdr = struct.pack(
            "<IiiHHIIiiII",
            40, w, h * 2, 1, bpp, 0, len(xor_buf) + len(and_buf), 0, 0, pal_entries, 0
        )
        payload = hdr + bytes(pal) + bytes(xor_buf) + bytes(and_buf)
        ico = struct.pack("<HHH", 0, 1, 1) + struct.pack(
            "<BBBBHHII", w & 255, h & 255, pal_entries & 255 if pal_entries < 256 else 0, 0, 1, bpp, len(payload), 22
        ) + payload
        return ico, bytes(expected)

    def test_ico_and_cur_read_choose_write_50_windows_programs_and_100_sizes(self):
        import base64
        import json
        import signal
        import struct
        import threading

        exe = BUILD / "test" / "ico-tests.exe"
        self.assertTrue(exe.exists(), f"{exe} missing")

        # 1. C self-test (40 malformed files, im_ico_list short-buffer + guard, 256/257 cap, CUR hotspot bounds, OOM sweeps).
        res = private_desktop.run(
            [str(exe)],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(res.returncode, 0, f"ico-tests self-test failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("ico_tests: ALL PASSED", res.stdout)

        # Start persistent batch worker with watchdog.
        proc = private_desktop.popen(
            [str(exe), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        killed = False
        timed_out = False

        def reap_proc():
            if proc.poll() is not None:
                return
            if os.name == "nt":
                subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], stdin=subprocess.DEVNULL, capture_output=True)
            else:
                try:
                    os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                except OSError:
                    proc.kill()

        def on_deadline():
            nonlocal timed_out, killed
            timed_out = True
            killed = True
            reap_proc()

        watchdog = threading.Timer(180.0, on_deadline)
        watchdog.daemon = True
        watchdog.start()

        def read_exact(n: int) -> bytes:
            out = bytearray()
            while len(out) < n:
                chunk = proc.stdout.read(n - len(out))
                if not chunk:
                    raise TimeoutError("ico-tests timed out") if timed_out else RuntimeError("ico-tests EOF")
                out.extend(chunk)
            return bytes(out)

        def sdk_list(data: bytes):
            proc.stdin.write(struct.pack("<BI", 0, len(data)) + data)
            proc.stdin.flush()
            err, typ, cnt = struct.unpack("<IHH", read_exact(8))
            entries = []
            for _ in range(cnt):
                entries.append(struct.unpack("<IIHHHIIHHH", read_exact(28)))
            return err, typ, entries

        def sdk_decode(data: bytes, idx: int, fmt: int = 0):
            proc.stdin.write(struct.pack("<BHBI", 1, idx, fmt, len(data)) + data)
            proc.stdin.flush()
            err, w, h, hx, hy, has_inv, px_len, inv_len, mis = struct.unpack("<IIIHHIIII", read_exact(32))
            px = read_exact(px_len) if px_len else b""
            inv = read_exact(inv_len) if inv_len else b""
            return err, w, h, hx, hy, has_inv, px, inv, mis

        def sdk_composite(data: bytes, idx: int, bg: tuple[int, int, int]):
            proc.stdin.write(struct.pack("<BHBBBI", 2, idx, bg[0], bg[1], bg[2], len(data)) + data)
            proc.stdin.flush()
            err, w, h, n = struct.unpack("<IIII", read_exact(16))
            px = read_exact(n) if n else b""
            return err, w, h, px

        def sdk_choose_scaled(entries, lw: int, lh: int, scale: int, sbpp: int = 32) -> int:
            buf = bytearray(struct.pack("<BHIIII", 3, len(entries), lw, lh, scale, sbpp))
            for dw, dh, cc, pl, bpp in entries:
                buf.extend(struct.pack("<IIHHH", dw, dh, cc, pl, bpp))
            proc.stdin.write(buf)
            proc.stdin.flush()
            return struct.unpack("<i", read_exact(4))[0]

        def sdk_encode(typ: int, items) -> tuple[int, int, bytes]:
            buf = bytearray(struct.pack("<BBH", 4, typ, len(items)))
            for w, h, hx, hy, enc, fmt, px, inv in items:
                inv_b = inv or b""
                buf.extend(struct.pack("<IIHHBBI", w, h, hx, hy, enc, fmt, len(inv_b)))
                buf.extend(px)
                buf.extend(inv_b)
            proc.stdin.write(buf)
            proc.stdin.flush()
            err, leak, n = struct.unpack("<III", read_exact(12))
            out = read_exact(n) if n else b""
            return err, leak, out

        # Windows Win32 oracle script executed via Windows python.exe (or in-process on native Windows).
        win_oracle_code = r'''
import base64, ctypes, json, os, struct, sys
from ctypes import wintypes

k32 = ctypes.windll.kernel32
u32 = ctypes.windll.user32
g32 = ctypes.windll.gdi32

LOAD_LIBRARY_AS_DATAFILE = 0x00000002
RT_ICON = 3
RT_GROUP_ICON = 14

k32.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
k32.LoadLibraryExW.restype = wintypes.HMODULE
k32.FreeLibrary.argtypes = [wintypes.HMODULE]
k32.FindResourceW.argtypes = [wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p]
k32.FindResourceW.restype = wintypes.HRSRC
k32.LoadResource.argtypes = [wintypes.HMODULE, wintypes.HRSRC]
k32.LoadResource.restype = wintypes.HGLOBAL
k32.SizeofResource.argtypes = [wintypes.HMODULE, wintypes.HRSRC]
k32.SizeofResource.restype = wintypes.DWORD
k32.LockResource.argtypes = [wintypes.HGLOBAL]
k32.LockResource.restype = ctypes.c_void_p

ENUMRESNAMEPROCW = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HMODULE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)
k32.EnumResourceNamesW.argtypes = [wintypes.HMODULE, ctypes.c_void_p, ENUMRESNAMEPROCW, ctypes.c_void_p]
k32.EnumResourceNamesW.restype = wintypes.BOOL

u32.CreateIconFromResourceEx.argtypes = [ctypes.c_void_p, wintypes.DWORD, wintypes.BOOL, wintypes.DWORD, ctypes.c_int, ctypes.c_int, wintypes.UINT]
u32.CreateIconFromResourceEx.restype = wintypes.HICON
u32.DestroyIcon.argtypes = [wintypes.HICON]
u32.DrawIconEx.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, wintypes.HICON, ctypes.c_int, ctypes.c_int, wintypes.UINT, wintypes.HBRUSH, wintypes.UINT]
u32.DrawIconEx.restype = wintypes.BOOL
u32.LoadImageW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT, ctypes.c_int, ctypes.c_int, wintypes.UINT]
u32.LoadImageW.restype = wintypes.HANDLE
u32.LookupIconIdFromDirectoryEx.argtypes = [ctypes.c_void_p, wintypes.BOOL, ctypes.c_int, ctypes.c_int, wintypes.UINT]
u32.LookupIconIdFromDirectoryEx.restype = ctypes.c_int

class ICONINFO(ctypes.Structure):
    _fields_ = [("fIcon", wintypes.BOOL), ("xHotspot", wintypes.DWORD), ("yHotspot", wintypes.DWORD), ("hbmMask", wintypes.HBITMAP), ("hbmColor", wintypes.HBITMAP)]
u32.GetIconInfo.argtypes = [wintypes.HICON, ctypes.POINTER(ICONINFO)]
u32.GetIconInfo.restype = wintypes.BOOL

class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG), ("biHeight", wintypes.LONG),
        ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
        ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG), ("biYPelsPerMeter", wintypes.LONG),
        ("biClrUsed", wintypes.DWORD), ("biClrImportant", wintypes.DWORD),
    ]

g32.CreateCompatibleDC.argtypes = [wintypes.HDC]
g32.CreateCompatibleDC.restype = wintypes.HDC
g32.DeleteDC.argtypes = [wintypes.HDC]
g32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
g32.SelectObject.restype = wintypes.HGDIOBJ
g32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
g32.CreateDIBSection.argtypes = [wintypes.HDC, ctypes.c_void_p, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE, wintypes.DWORD]
g32.CreateDIBSection.restype = wintypes.HBITMAP

def render_hicon(hicon, w, h, bg):
    hdc = g32.CreateCompatibleDC(None)
    bmi = BITMAPINFOHEADER()
    bmi.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bmi.biWidth = w
    bmi.biHeight = -h
    bmi.biPlanes = 1
    bmi.biBitCount = 32
    bmi.biCompression = 0
    bits = ctypes.c_void_p()
    hbmp = g32.CreateDIBSection(hdc, ctypes.byref(bmi), 0, ctypes.byref(bits), None, 0)
    old = g32.SelectObject(hdc, hbmp)
    px = bytes((bg[2], bg[1], bg[0], 255)) * (w * h)
    ctypes.memmove(bits.value, px, len(px))
    u32.DrawIconEx(hdc, 0, 0, hicon, w, h, 0, None, 3)
    out = ctypes.string_at(bits.value, w * h * 4)
    g32.SelectObject(hdc, old)
    g32.DeleteObject(hbmp)
    g32.DeleteDC(hdc)
    return out

def render_entry_payload(payload, is_icon, w, h, bg):
    buf = (ctypes.c_ubyte * len(payload)).from_buffer_copy(payload)
    hicon = u32.CreateIconFromResourceEx(buf, len(payload), is_icon, 0x00030000, w, h, 0)
    if not hicon:
        return None
    try:
        return render_hicon(hicon, w, h, bg)
    finally:
        u32.DestroyIcon(hicon)

def extract_first_ico(pe_path):
    hmod = k32.LoadLibraryExW(pe_path, None, LOAD_LIBRARY_AS_DATAFILE)
    if not hmod:
        return None
    try:
        found = []
        @ENUMRESNAMEPROCW
        def cb(hm, rt, name, lp):
            if name < 0x10000:
                found.append(int(name))
            else:
                found.append(ctypes.wstring_at(name))
            return False
        k32.EnumResourceNamesW(hmod, ctypes.c_void_p(RT_GROUP_ICON), cb, None)
        if not found:
            return None
        gname = found[0]
        g_arg = ctypes.c_void_p(gname) if isinstance(gname, int) else ctypes.c_wchar_p(gname)
        hr = k32.FindResourceW(hmod, g_arg, ctypes.c_void_p(RT_GROUP_ICON))
        if not hr:
            return None
        hg = k32.LoadResource(hmod, hr)
        sz = k32.SizeofResource(hmod, hr)
        ptr = k32.LockResource(hg)
        if not ptr or sz < 6:
            return None
        gdata = ctypes.string_at(ptr, sz)
        resv, typ, cnt = struct.unpack_from("<HHH", gdata, 0)
        if resv != 0 or typ != 1 or cnt == 0 or sz < 6 + cnt * 14:
            return None
        entries = []
        for i in range(cnt):
            w, h, cc, r, pl, bpp, bsz, rid = struct.unpack_from("<BBBBHHIH", gdata, 6 + i * 14)
            ihr = k32.FindResourceW(hmod, ctypes.c_void_p(rid), ctypes.c_void_p(RT_ICON))
            if not ihr:
                return None
            ihg = k32.LoadResource(hmod, ihr)
            isz = k32.SizeofResource(hmod, ihr)
            iptr = k32.LockResource(ihg)
            if not iptr or isz == 0:
                return None
            entries.append((w, h, cc, r, pl, bpp, ctypes.string_at(iptr, isz)))
        ico = bytearray(struct.pack("<HHH", 0, 1, len(entries)))
        off = 6 + len(entries) * 16
        for w, h, cc, r, pl, bpp, payload in entries:
            ico.extend(struct.pack("<BBBBHHII", w, h, cc, r, pl, bpp, len(payload), off))
            off += len(payload)
        for _, _, _, _, _, _, payload in entries:
            ico.extend(payload)
        return bytes(ico), [(w or 256, h or 256, payload) for w, h, _, _, _, _, payload in entries]
    finally:
        k32.FreeLibrary(hmod)

req = json.loads(sys.stdin.read())
cmd = req["cmd"]
if cmd == "extract50":
    sys32 = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32")
    names = sorted(f for f in os.listdir(sys32) if f.lower().endswith((".exe", ".dll")))
    out = []
    for name in names:
        if len(out) >= 50:
            break
        res = extract_first_ico(os.path.join(sys32, name))
        if not res:
            continue
        ico_bytes, entries = res
        renders = []
        ok = True
        for w, h, payload in entries:
            # Resolve true payload size for PNG/DIB so DrawIconEx draws at exact native size
            pw, ph = w, h
            if payload[:8] == b"\x89PNG\r\n\x1a\n" and len(payload) >= 24:
                pw, ph = struct.unpack(">II", payload[16:24])
            elif len(payload) >= 12:
                bi_sz, bw, bh = struct.unpack("<Iii", payload[:12])
                if bi_sz in (40, 108, 124) and bw > 0 and bh >= 2 and (bh & 1) == 0:
                    pw, ph = bw, bh // 2
            r0 = render_entry_payload(payload, True, pw, ph, (0, 0, 0))
            r1 = render_entry_payload(payload, True, pw, ph, (255, 255, 255))
            if r0 is None or r1 is None:
                ok = False
                break
            renders.append({
                "w": pw, "h": ph,
                "black": base64.b64encode(r0).decode("ascii"),
                "white": base64.b64encode(r1).decode("ascii"),
            })
        if ok and renders:
            out.append({"name": name, "ico": base64.b64encode(ico_bytes).decode("ascii"), "entries": renders})
    print(json.dumps(out))
elif cmd == "lookup100":
    ans = []
    for case in req["cases"]:
        is_icon = case["is_icon"]
        entries = case["entries"]
        buf = bytearray(struct.pack("<HHH", 0, 1 if is_icon else 2, len(entries)))
        for idx, (dw, dh, cc, pl, bpp) in enumerate(entries, 1):
            if is_icon:
                buf.extend(struct.pack("<BBBBHHIH", dw & 255, dh & 255, cc & 255, 0, pl, bpp, 100, idx))
            else:
                buf.extend(struct.pack("<HHHHIH", dw, dh * 2, pl, bpp, 100, idx))
        raw = (ctypes.c_ubyte * len(buf)).from_buffer_copy(buf)
        rid = u32.LookupIconIdFromDirectoryEx(raw, is_icon, case["tw"], case["th"], 0)
        ans.append(rid - 1)
    print(json.dumps(ans))
elif cmd == "load_verify":
    results = []
    for item in req["items"]:
        img_type = 1 if item["is_icon"] else 2
        h = u32.LoadImageW(None, item["path"], img_type, item["w"], item["h"], 0x00000010)
        if not h:
            results.append({"ok": False})
            continue
        try:
            ii = ICONINFO()
            got_ii = bool(u32.GetIconInfo(h, ctypes.byref(ii)))
            if got_ii:
                if ii.hbmMask: g32.DeleteObject(ii.hbmMask)
                if ii.hbmColor: g32.DeleteObject(ii.hbmColor)
            r0 = render_hicon(h, item["w"], item["h"], (0, 0, 0))
            r1 = render_hicon(h, item["w"], item["h"], (255, 255, 255))
            results.append({
                "ok": got_ii,
                "fIcon": int(ii.fIcon),
                "hx": int(ii.xHotspot),
                "hy": int(ii.yHotspot),
                "black": base64.b64encode(r0).decode("ascii"),
                "white": base64.b64encode(r1).decode("ascii"),
            })
        finally:
            u32.DestroyIcon(h)
    print(json.dumps(results))
'''

        def call_win_oracle(payload_obj):
            py_cmd = [sys.executable, "-c", win_oracle_code] if os.name == "nt" else ["python.exe", "-c", win_oracle_code]
            cp = subprocess.run(
                py_cmd,
                input=json.dumps(payload_obj),
                capture_output=True,
                text=True,
                timeout=120,
            )
            self.assertEqual(cp.returncode, 0, f"Windows oracle failed:\n{cp.stderr}")
            return json.loads(cp.stdout)

        def assert_rendered_close(sdk_bgra: bytes, win_bgra: bytes, label: str, max_diff: int = 0):
            self.assertEqual(len(sdk_bgra), len(win_bgra), f"{label}: byte length mismatch")
            # Compare RGB channels (GDI DrawIconEx leaves dest alpha as 0 or 255 depending on 24/32-bpp path)
            worst = 0
            for i in range(0, len(sdk_bgra), 4):
                for c in range(3):
                    d = abs(sdk_bgra[i + c] - win_bgra[i + c])
                    if d > worst:
                        worst = d
            side = int(round((len(sdk_bgra) // 4) ** 0.5))
            if side * side * 4 == len(sdk_bgra):
                dump_visual_case(
                    "test_ico_and_cur_oracle",
                    label,
                    sdk_bgra,
                    win_bgra,
                    side,
                    side,
                    passed=(worst <= max_diff),
                    detail=f"worst={worst}/{max_diff}",
                    limit=max_diff,
                )
            self.assertLessEqual(worst, max_diff, f"{label}: max RGB diff {worst} > {max_diff}")

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        try:
            # 2. 50 distinct Windows programs: every enumerated entry matches Windows DrawIconEx on black & white.
            prog50 = call_win_oracle({"cmd": "extract50"})
            self.assertEqual(len(prog50), 50, f"expected 50 Windows programs, got {len(prog50)}")
            self.assertEqual(len({p["name"].lower() for p in prog50}), 50)
            total_entries_checked = 0
            for prog in prog50:
                ico_bytes = base64.b64decode(prog["ico"])
                err, typ, listed = sdk_list(ico_bytes)
                self.assertEqual((err, typ, len(listed)), (0, 1, len(prog["entries"])), f"{prog['name']} list mismatch")
                for e_idx, w_ent in enumerate(prog["entries"]):
                    e0, w0, h0, s_blk = sdk_composite(ico_bytes, e_idx, (0, 0, 0))
                    e1, w1, h1, s_wht = sdk_composite(ico_bytes, e_idx, (255, 255, 255))
                    self.assertEqual((e0, e1), (0, 0), f"{prog['name']}[{e_idx}] decode failed")
                    self.assertEqual((w0, h0, w1, h1), (w_ent["w"], w_ent["h"], w_ent["w"], w_ent["h"]))
                    assert_rendered_close(s_blk, base64.b64decode(w_ent["black"]), f"{prog['name']}[{e_idx}] black")
                    assert_rendered_close(s_wht, base64.b64decode(w_ent["white"]), f"{prog['name']}[{e_idx}] white")
                    total_entries_checked += 1
            self.assertGreaterEqual(total_entries_checked, 50)

            # 3. Synthetic asymmetric fixtures for all 6 DIB depths (1, 4, 8, 16, 24, 32-mixed, 32-zero-alpha),
            #    odd width 13x11, both BGRA8 and RGBA8 output formats.
            for bpp, zero32 in [(1, False), (4, False), (8, False), (16, False), (24, False), (32, False), (32, True)]:
                ico_b, exp_bgra = self._build_synthetic_dib(13, 11, bpp, zero_alpha_32=zero32)
                err, w, h, _, _, _, px_bgra, inv, mis = sdk_decode(ico_b, 0, fmt=0)
                self.assertEqual((err, w, h, mis), (0, 13, 11, 0), f"depth {bpp} (zero32={zero32}) BGRA failed")
                self.assertEqual(px_bgra, exp_bgra, f"depth {bpp} (zero32={zero32}) BGRA pixels mismatch")
                err_r, wr, hr, _, _, _, px_rgba, _, mis_r = sdk_decode(ico_b, 0, fmt=1)
                self.assertEqual((err_r, wr, hr, mis_r), (0, 13, 11, 0))
                exp_rgba = bytearray(len(exp_bgra))
                exp_rgba[0::4] = exp_bgra[2::4]
                exp_rgba[1::4] = exp_bgra[1::4]
                exp_rgba[2::4] = exp_bgra[0::4]
                exp_rgba[3::4] = exp_bgra[3::4]
                self.assertEqual(px_rgba, bytes(exp_rgba), f"depth {bpp} RGBA mismatch")

            # 4. Installed inverted cursor aero_link_i.cur: decode, composite on black & white, re-encode with invert_mask,
            #    and verify Windows LoadImageW + GetIconInfo + DrawIconEx matches on both backgrounds.
            cur_path = Path(r"C:\Windows\Cursors\aero_link_i.cur") if os.name == "nt" else Path("/mnt/c/Windows/Cursors/aero_link_i.cur")
            if cur_path.exists():
                cur_bytes = cur_path.read_bytes()
                err, typ, listed = sdk_list(cur_bytes)
                self.assertEqual((err, typ), (0, 2))
                err, cw, ch, chx, chy, has_inv, cpx, cinv, mis = sdk_decode(cur_bytes, 0, fmt=0)
                self.assertEqual((err, mis), (0, 0))
                self.assertEqual(has_inv, 1, "aero_link_i.cur must report has_invert_mask=true")
                self.assertGreater(len(cinv), 0)
                # Composite onto black & white and compare with Windows LoadImageW + DrawIconEx
                _, _, _, s_blk = sdk_composite(cur_bytes, 0, (0, 0, 0))
                _, _, _, s_wht = sdk_composite(cur_bytes, 0, (255, 255, 255))
                # Re-encode with invert_mask into a temp .cur and verify both original and re-encoded in Windows
                enc_err, enc_leak, re_cur = sdk_encode(2, [(cw, ch, chx, chy, 1, 0, cpx, cinv)])
                self.assertEqual((enc_err, enc_leak), (0, 0))
                with tempfile.TemporaryDirectory() as td:
                    re_path = Path(td) / "re_aero_link_i.cur"
                    re_path.write_bytes(re_cur)
                    wres = call_win_oracle({
                        "cmd": "load_verify",
                        "items": [
                            {"path": win_path(cur_path), "is_icon": False, "w": cw, "h": ch},
                            {"path": win_path(re_path), "is_icon": False, "w": cw, "h": ch},
                        ],
                    })
                    for idx_r, wr in enumerate(wres):
                        self.assertTrue(wr["ok"])
                        self.assertEqual((wr["fIcon"], wr["hx"], wr["hy"]), (0, chx, chy))
                        assert_rendered_close(s_blk, base64.b64decode(wr["black"]), f"aero_link_i[{idx_r}] black", max_diff=0)
                        assert_rendered_close(s_wht, base64.b64decode(wr["white"]), f"aero_link_i[{idx_r}] white", max_diff=0)

            # 5. 100-size chooser oracle against live Windows user32!LookupIconIdFromDirectoryEx.
            #    Tests ICO and CUR directories, competing sizes vs depths, repeated sizes, between sizes, rectangular targets, scales.
            dir_sets = [
                (True, [(16, 16, 16, 1, 4), (16, 16, 0, 1, 8), (16, 16, 0, 1, 32), (24, 24, 0, 1, 32),
                        (32, 32, 16, 1, 4), (32, 32, 0, 1, 32), (48, 48, 0, 1, 32), (64, 64, 0, 1, 32), (256, 256, 0, 1, 32)]),
                (True, [(16, 16, 0, 1, 32), (32, 32, 16, 1, 4), (48, 48, 0, 1, 8), (48, 48, 0, 1, 24), (48, 48, 0, 1, 32)]),
                (True, [(32, 16, 0, 1, 32), (16, 32, 0, 1, 32), (32, 32, 0, 1, 8), (32, 32, 0, 1, 32)]),
                (False, [(32, 32, 0, 1, 1), (48, 48, 0, 1, 1), (64, 64, 0, 1, 1), (96, 96, 0, 1, 1), (128, 128, 0, 1, 1)]),
            ]
            scales = [100, 125, 150, 175, 200, 250, 300]
            lookup_cases = []
            seen_targets = set()
            # Generate 100 strictly distinct (tw, th) target sizes across all 4 directories and scales,
            # placing rectangular ICO targets first so non-square dimensions are always exercised.
            cand_pairs = [
                (16, 12), (24, 16), (32, 16), (16, 32), (48, 24), (24, 48), (64, 32), (32, 64), (96, 48), (48, 96),
            ]
            for base in range(8, 220):
                cand_pairs.append((base, base))
            for idx_p, (lw, lh) in enumerate(cand_pairs):
                if len(lookup_cases) >= 100:
                    break
                ds_idx = len(lookup_cases)
                is_icon, ents = dir_sets[ds_idx % len(dir_sets)]
                if not is_icon and lw != lh:
                    # Use the rectangular ICO directory (index 2) for non-square targets
                    is_icon, ents = dir_sets[2]
                sc = scales[ds_idx % len(scales)]
                tw = max(1, (lw * sc + 50) // 100)
                th = max(1, (lh * sc + 50) // 100)
                if (tw, th) in seen_targets:
                    continue
                seen_targets.add((tw, th))
                lookup_cases.append({"is_icon": is_icon, "entries": ents, "lw": lw, "lh": lh, "sc": sc, "tw": tw, "th": th})
            self.assertEqual(len(lookup_cases), 100)
            self.assertEqual(len(seen_targets), 100, "chooser oracle must exercise 100 strictly distinct target sizes")
            self.assertTrue(any(c["tw"] != c["th"] for c in lookup_cases), "chooser oracle must include rectangular targets")
            win_choices = call_win_oracle({"cmd": "lookup100", "cases": lookup_cases})
            self.assertEqual(len(win_choices), 100)
            for i_c, case in enumerate(lookup_cases):
                sdk_c = sdk_choose_scaled(case["entries"], case["lw"], case["lh"], case["sc"], sbpp=32)
                self.assertEqual(sdk_c, win_choices[i_c], f"chooser case {i_c} ({case['lw']}x{case['lh']}@{case['sc']}%): sdk={sdk_c} != win={win_choices[i_c]}")
            # Also verify non-32 screen_bpp preference: equal-size lower-depth wins, while large size match still wins.
            self.assertEqual(sdk_choose_scaled([(32, 32, 0, 1, 32), (32, 32, 0, 1, 8)], 32, 32, 100, sbpp=8), 1)
            self.assertEqual(sdk_choose_scaled([(32, 32, 0, 1, 24), (32, 32, 0, 1, 8)], 32, 32, 100, sbpp=16), 1)
            self.assertEqual(sdk_choose_scaled([(32, 32, 0, 1, 4), (32, 32, 0, 1, 32)], 32, 32, 100, sbpp=24), 0)
            self.assertEqual(sdk_choose_scaled([(256, 256, 0, 1, 32), (32, 32, 0, 1, 24)], 256, 256, 100, sbpp=24), 0)

            # 6. Writer verification: multi-size ICO (distinct patterns per size, DIB + 256x256 opaque low-color PNG +
            #    256x256 translucent PNG with color-type-6 8-bit IHDR), multi-entry CUR with distinct hotspots,
            #    and all-transparent colored source (zero hidden-RGB leak in Windows DrawIconEx).
            def make_pattern_rgba(w: int, h: int, seed: int, opaque: bool = False) -> bytes:
                b = bytearray(w * h * 4)
                for y in range(h):
                    for x in range(w):
                        o = (y * w + x) * 4
                        if opaque:
                            c = (220, 40, 60, 255) if ((x // 8 + y // 8 + seed) & 1) else (30, 140, 210, 255)
                        else:
                            a = 0 if (x < 2 or y < 2) else (160 if ((x + y) & 1) else 255)
                            c = ((x * 9 + seed * 37) & 255, (y * 11 + seed * 53) & 255, ((x ^ y) * 7 + seed * 19) & 255, a)
                        b[o : o + 4] = bytes(c)
                return bytes(b)

            ico_items = [
                (16, 16, 0, 0, 0, 1, make_pattern_rgba(16, 16, 1), None),
                (32, 32, 0, 0, 0, 1, make_pattern_rgba(32, 32, 2), None),
                (48, 48, 0, 0, 0, 1, make_pattern_rgba(48, 48, 3), None),
                (256, 256, 0, 0, 0, 1, make_pattern_rgba(256, 256, 4, opaque=True), None),
                (256, 256, 0, 0, 2, 1, make_pattern_rgba(256, 256, 5, opaque=False), None),
            ]
            e_ico, l_ico, multi_ico = sdk_encode(1, ico_items)
            self.assertEqual((e_ico, l_ico), (0, 0))
            # Verify both 256x256 PNG payloads have 8-bit color-type-6 RGBA IHDR
            for ent_i in (3, 4):
                off = struct.unpack_from("<I", multi_ico, 6 + ent_i * 16 + 12)[0]
                self.assertEqual(multi_ico[off : off + 8], b"\x89PNG\r\n\x1a\n")
                self.assertEqual((multi_ico[off + 24], multi_ico[off + 25]), (8, 6), "PNG icon entry must be 8-bit RGBA (ct=6)")

            cur_items = [
                (16, 16, 3, 5, 1, 1, make_pattern_rgba(16, 16, 11), None),
                (32, 32, 15, 27, 1, 1, make_pattern_rgba(32, 32, 12), None),
            ]
            e_cur, l_cur, multi_cur = sdk_encode(2, cur_items)
            self.assertEqual((e_cur, l_cur), (0, 0))
            # Verify listed & decoded hotspots for every CUR entry
            le, lt, l_cur_ents = sdk_list(multi_cur)
            self.assertEqual((le, lt, len(l_cur_ents)), (0, 2, 2))
            self.assertEqual((l_cur_ents[0][8], l_cur_ents[0][9]), (3, 5))
            self.assertEqual((l_cur_ents[1][8], l_cur_ents[1][9]), (15, 27))

            # All-transparent colored source (RGBA 255, 0, 128, 0)
            trans_px = bytes((255, 0, 128, 0)) * (16 * 16)
            e_tr, l_tr, trans_ico = sdk_encode(1, [(16, 16, 0, 0, 1, 1, trans_px, None)])
            self.assertEqual((e_tr, l_tr), (0, 0))

            with tempfile.TemporaryDirectory() as td:
                p_ico = Path(td) / "multi.ico"
                p_ico_png_op = Path(td) / "png256_opaque.ico"
                p_ico_png_tr = Path(td) / "png256_trans.ico"
                p_cur = Path(td) / "multi.cur"
                p_tr = Path(td) / "trans_colored.ico"
                p_ico.write_bytes(multi_ico)
                _, _, png_op_single = sdk_encode(1, [ico_items[3]])
                _, _, png_tr_single = sdk_encode(1, [ico_items[4]])
                p_ico_png_op.write_bytes(png_op_single)
                p_ico_png_tr.write_bytes(png_tr_single)
                p_cur.write_bytes(multi_cur)
                p_tr.write_bytes(trans_ico)

                w_verify = call_win_oracle({
                    "cmd": "load_verify",
                    "items": [
                        {"path": win_path(p_ico), "is_icon": True, "w": 16, "h": 16},
                        {"path": win_path(p_ico), "is_icon": True, "w": 32, "h": 32},
                        {"path": win_path(p_ico), "is_icon": True, "w": 48, "h": 48},
                        {"path": win_path(p_ico_png_op), "is_icon": True, "w": 256, "h": 256},
                        {"path": win_path(p_ico_png_tr), "is_icon": True, "w": 256, "h": 256},
                        {"path": win_path(p_cur), "is_icon": False, "w": 16, "h": 16},
                        {"path": win_path(p_cur), "is_icon": False, "w": 32, "h": 32},
                        {"path": win_path(p_tr), "is_icon": True, "w": 16, "h": 16},
                    ],
                })
                def expected_bgra_over_bg(src_rgba: bytes, bg: tuple[int, int, int]) -> bytes:
                    out = bytearray(len(src_rgba))
                    for i in range(0, len(src_rgba), 4):
                        sr, sg, sb, sa = src_rgba[i], src_rgba[i + 1], src_rgba[i + 2], src_rgba[i + 3]
                        ia = 255 - sa
                        out[i + 0] = (sb * sa) // 255 + (bg[2] * ia) // 255
                        out[i + 1] = (sg * sa) // 255 + (bg[1] * ia) // 255
                        out[i + 2] = (sr * sa) // 255 + (bg[0] * ia) // 255
                        out[i + 3] = 255
                    return bytes(out)

                # Check multi.ico 16, 32, 48, 256 opaque PNG, 256 trans PNG directly against original source RGBA pixels!
                for i_sz, (src_data, ent_i, orig_rgba) in enumerate([
                    (multi_ico, 0, ico_items[0][6]),
                    (multi_ico, 1, ico_items[1][6]),
                    (multi_ico, 2, ico_items[2][6]),
                    (png_op_single, 0, ico_items[3][6]),
                    (png_tr_single, 0, ico_items[4][6]),
                ]):
                    self.assertTrue(w_verify[i_sz]["ok"])
                    self.assertEqual(w_verify[i_sz]["fIcon"], 1)
                    exp_blk = expected_bgra_over_bg(orig_rgba, (0, 0, 0))
                    exp_wht = expected_bgra_over_bg(orig_rgba, (255, 255, 255))
                    assert_rendered_close(exp_blk, base64.b64decode(w_verify[i_sz]["black"]), f"written_ico[{i_sz}] win vs src black")
                    assert_rendered_close(exp_wht, base64.b64decode(w_verify[i_sz]["white"]), f"written_ico[{i_sz}] win vs src white")
                    _, _, _, s_blk = sdk_composite(src_data, ent_i, (0, 0, 0))
                    _, _, _, s_wht = sdk_composite(src_data, ent_i, (255, 255, 255))
                    assert_rendered_close(s_blk, exp_blk, f"written_ico[{i_sz}] sdk vs src black", max_diff=0)
                    assert_rendered_close(s_wht, exp_wht, f"written_ico[{i_sz}] sdk vs src white", max_diff=0)
                # Check multi.cur 16x16 (3,5) and 32x32 (15,27) directly against original source RGBA pixels!
                for idx_c, (exp_hx, exp_hy, orig_rgba) in enumerate([(3, 5, cur_items[0][6]), (15, 27, cur_items[1][6])]):
                    vr = w_verify[5 + idx_c]
                    self.assertTrue(vr["ok"])
                    self.assertEqual((vr["fIcon"], vr["hx"], vr["hy"]), (0, exp_hx, exp_hy))
                    exp_blk = expected_bgra_over_bg(orig_rgba, (0, 0, 0))
                    exp_wht = expected_bgra_over_bg(orig_rgba, (255, 255, 255))
                    assert_rendered_close(exp_blk, base64.b64decode(vr["black"]), f"written_cur[{idx_c}] win vs src black")
                    assert_rendered_close(exp_wht, base64.b64decode(vr["white"]), f"written_cur[{idx_c}] win vs src white")
                    _, _, _, s_blk = sdk_composite(multi_cur, idx_c, (0, 0, 0))
                    _, _, _, s_wht = sdk_composite(multi_cur, idx_c, (255, 255, 255))
                    assert_rendered_close(s_blk, exp_blk, f"written_cur[{idx_c}] sdk vs src black", max_diff=0)
                    assert_rendered_close(s_wht, exp_wht, f"written_cur[{idx_c}] sdk vs src white", max_diff=0)
                # Check all-transparent colored ICO leaves white background 100% untouched (no XOR leak!)
                tr_vr = w_verify[7]
                self.assertTrue(tr_vr["ok"])
                white_expected = bytes((255, 255, 255, 255)) * (16 * 16)
                assert_rendered_close(white_expected, base64.b64decode(tr_vr["white"]), "all-transparent colored ICO white bg", max_diff=0)
        except Exception:
            killed = True
            reap_proc()
            raise
        finally:
            watchdog.cancel()
            if proc.stdin:
                proc.stdin.close()
            if proc.stdout:
                proc.stdout.close()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                killed = True
                reap_proc()
                proc.wait(timeout=5)
                raise
            err_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if proc.stderr:
                proc.stderr.close()
            if not killed:
                self.assertEqual(proc.returncode, 0, err_text)


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class InputFocus(unittest.TestCase):
    def test_input_focus_and_window_layer(self):
        """D01 T01 s6: portable input/focus/focus-visual suite, rendered BGRA sanity, and Tier 1 window-input imports."""
        exe = BUILD / "test" / "test-input-focus.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_input_focus: ALL PASSED", res.stdout)

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        with tempfile.TemporaryDirectory() as td:
            # WinUI FocusStrokeColorOuter / FocusStrokeColorInner composited over theme ground:
            # Dark (#202020): outer=#FFFFFFFF -> (255,255,255), inner=#B3000000 -> (10,10,10)
            # Light (#F3F3F3): outer=#E4000000 -> (26,26,26), inner=#B3FFFFFF -> (251,251,251)
            for theme, bg_rgb, prim_rgb, sec_rgb in (
                ("dark", (0x20, 0x20, 0x20), (255, 255, 255), (10, 10, 10)),
                ("light", (0xF3, 0xF3, 0xF3), (26, 26, 26), (251, 251, 251)),
            ):
                out_bgra = Path(td) / f"focus_{theme}.bgra"
                rr = private_desktop.run(
                    [str(exe), "--render-focus", theme, win_path(out_bgra)],
                    capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
                )
                self.assertEqual(rr.returncode, 0, rr.stdout + rr.stderr)
                raw = out_bgra.read_bytes()
                self.assertEqual(len(raw), 160 * 64 * 4)
                # Straight top edge at x=80: outer primary ring is outside button top (y=16), inner secondary ring is between primary and button.
                col = [(raw[(y * 160 + 80) * 4 + 2], raw[(y * 160 + 80) * 4 + 1], raw[(y * 160 + 80) * 4 + 0]) for y in range(10, 18)]
                self.assertTrue(any(c == bg_rgb for c in col), f"{theme}: missing background above ring: {col}")
                self.assertTrue(any(max(abs(c[i] - prim_rgb[i]) for i in range(3)) <= 2 for c in col),
                                f"{theme}: missing primary focus ring above button: {col}")
                self.assertTrue(any(max(abs(c[i] - sec_rgb[i]) for i in range(3)) <= 2 for c in col),
                                f"{theme}: missing secondary focus ring above button: {col}")

        # Tier 1 window-input fixture must be built and stay within abi/tiers.json Tier 1 imports.
        win_exe = BUILD / "test" / "test-window-input.exe"
        self.assertTrue(win_exe.exists(), f"missing {win_exe}; run tools/build.py first")
        chk = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "check_imports.py"),
             "--tier", "1",
             "--allow-test-build",
             str(win_exe)],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
        )
        self.assertEqual(chk.returncode, 0, chk.stdout + chk.stderr)


class IconSet(unittest.TestCase):
    def test_icon_generator_drift_and_template_guard(self):
        """D01 T02 s6: icon data drift check, manifest mirror preservation, 217 ICON_GLYPHS, and PINNED_ICON_PATH_SLOTS refusal."""
        chk = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "winui" / "icons.py"), "--check"],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
        )
        self.assertEqual(chk.returncode, 0, chk.stdout + chk.stderr)

        manifest = json.loads((ROOT / "icons" / "manifest.json").read_text(encoding="utf-8"))
        aliases = json.loads((ROOT / "icons" / "legacy-aliases.json").read_text(encoding="utf-8"))
        self.assertEqual(len(manifest), 204)
        self.assertEqual(len(aliases), 13)
        for entry in manifest:
            self.assertIsInstance(entry.get("mirror"), bool, f"missing boolean mirror on {entry.get('name')}")

        # Verify templates.py dynamically loads all 217 codepoints and refuses changed icon-slot path literals with file:line.
        import importlib.util
        spec = importlib.util.spec_from_file_location("winui_templates", ROOT / "tools" / "winui" / "templates.py")
        tpl_mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tpl_mod)
        self.assertEqual(len(tpl_mod.ICON_GLYPHS), 217)
        self.assertIn("CheckGlyph", tpl_mod.PINNED_ICON_PATH_SLOTS)
        self.assertIn("SelectedGlyph", tpl_mod.PINNED_ICON_PATH_SLOTS)
        self.assertIn("Path.Data", tpl_mod.PINNED_ICON_PATH_SLOTS)

        # Planted icon-table drift test: mutating a copy of ui/icon_data.h must make icons.py --check fail non-zero.
        with tempfile.TemporaryDirectory() as td_drift:
            mut_h = Path(td_drift) / "icon_data.h"
            mut_h.write_text((ROOT / "ui" / "icon_data.h").read_text(encoding="utf-8") + "\n/* drift */\n", encoding="utf-8")
            drift_res = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "winui" / "icons.py"), "--check",
                 "--h", str(mut_h), "--c", str(ROOT / "ui" / "icon_data.c")],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
            )
            self.assertNotEqual(drift_res.returncode, 0, "planted icon_data.h drift must fail icons.py --check")

        with tempfile.TemporaryDirectory() as td:
            fake_xaml = Path(td) / "dxaml" / "xcp" / "dxaml" / "themes" / "generic.xaml"
            fake_xaml.parent.mkdir(parents=True, exist_ok=True)
            fake_xaml.write_text(
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
                ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
                '  <Path x:Name="CheckGlyph" Data="M 0,0 L 10,10 Z" />\n'
                '</ResourceDictionary>\n',
                encoding="utf-8",
            )
            with self.assertRaises(tpl_mod.TemplateError) as ctx:
                tpl_mod.validate_corpus_paths(Path(td))
            msg = str(ctx.exception)
            self.assertIn("generic.xaml:2", msg)
            self.assertIn("CheckGlyph", msg)

            # Setter Target="CheckGlyph.Data" must also be caught by PINNED_ICON_PATH_SLOTS.
            fake_xaml.write_text(
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
                ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
                '  <Setter Target="CheckGlyph.Data" Value="M 0,0 L 10,10 Z" />\n'
                '</ResourceDictionary>\n',
                encoding="utf-8",
            )
            with self.assertRaises(tpl_mod.TemplateError) as ctx2:
                tpl_mod.validate_corpus_paths(Path(td))
            msg2 = str(ctx2.exception)
            self.assertIn("generic.xaml:2", msg2)
            self.assertIn("CheckGlyph.Data", msg2)

            # Ordinary Path with literal empty Data="" is accepted by both validate_corpus_paths and Compiler.parse_value.
            fake_xaml.write_text(
                '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"'
                ' xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'
                '  <Path Data="" />\n'
                '</ResourceDictionary>\n',
                encoding="utf-8",
            )
            self.assertEqual(tpl_mod.validate_corpus_paths(Path(td)), 1)

        # Literal empty Path.Data="" compiles cleanly to a 0-segment empty path (blank even in debug).
        compiler = tpl_mod.Compiler(ROOT / "ui" / "theme_data.c")
        empty_val = compiler.parse_value("", "Data", "empty.xaml", 2)
        self.assertEqual(empty_val["kind"], "IM_TVAL_PATH")
        self.assertEqual(empty_val["b"], 0)

        # Verify elliptical arcs were lowered to cubics at generation time (0 IM_PATH_ARC segments in icon_data.c).
        icon_data_c = (ROOT / "ui" / "icon_data.c").read_text(encoding="utf-8")
        self.assertEqual(icon_data_c.count("    {4,"), 0, "ui/icon_data.c must contain 0 runtime ARC segments")

    @unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
    def test_icon_renderer_all_820_variants_and_c_suite(self):
        """D01 T02 s6: C icon suite + all 820 authored variants compared to resvg_py over non-black ground with planted-fault checks."""
        import io
        import re
        import struct
        import importlib.util
        import resvg_py
        from PIL import Image

        exe = BUILD / "test" / "test-icons.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test-icons OK", res.stdout)

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        spec = importlib.util.spec_from_file_location("winui_icons_gen", ROOT / "tools" / "winui" / "icons.py")
        icon_gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(icon_gen)
        manifest = json.loads((ROOT / "icons" / "manifest.json").read_text(encoding="utf-8"))
        ordered, _, _ = icon_gen.build_icon_mapping(manifest)
        id_to_entry = {idx: item[-1] for idx, item in enumerate(ordered, 1)}

        style_names = ("regular", "filled", "accent")
        bg_rgb = (0x24, 0x30, 0x40)
        bg_u32 = 0x00243040
        fg_hex = "#E8EEF5"
        acc_hex = "#0078D4"

        def compare_pixels(sdk_px, ref_rgb):
            tot = 0
            for i, (r2, g2, b2) in enumerate(ref_rgb):
                p = sdk_px[i]
                tot += abs(((p >> 16) & 0xFF) - r2) + abs(((p >> 8) & 0xFF) - g2) + abs((p & 0xFF) - b2)
            return tot / (len(ref_rgb) * 3.0)

        with tempfile.TemporaryDirectory() as td:
            dump_path = Path(td) / "icons_dump.bin"
            dr = private_desktop.run(
                [str(exe), "--dump-all", win_path(dump_path)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(dr.returncode, 0, dr.stdout + dr.stderr)
            data = dump_path.read_bytes()

            # Independently verify all 204 manifest + 13 legacy alias codepoints via im_icon_from_codepoint.
            cp_path = Path(td) / "icons_cp.bin"
            cr = private_desktop.run(
                [str(exe), "--dump-codepoints", win_path(cp_path)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
            )
            self.assertEqual(cr.returncode, 0, cr.stdout + cr.stderr)
            cp_raw = cp_path.read_bytes()
            got_cp_map = {}
            for i in range(0, len(cp_raw), 8):
                cp_val, id_val = struct.unpack_from("<II", cp_raw, i)
                got_cp_map[cp_val] = id_val
            name_to_id = {item[-1]["name"]: idx for idx, item in enumerate(ordered, 1)}
            want_cp_map = {}
            for entry in manifest:
                want_cp_map[int(entry["codepoint"].removeprefix("U+"), 16)] = name_to_id[entry["name"]]
            aliases = json.loads((ROOT / "icons" / "legacy-aliases.json").read_text(encoding="utf-8"))
            for cp_hex, target_name in aliases.items():
                want_cp_map[int(cp_hex.removeprefix("U+"), 16)] = name_to_id[target_name]
            self.assertEqual(got_cp_map, want_cp_map, "im_icon_from_codepoint must match all 204 manifest + 13 legacy aliases exactly")

            # Verify debug build (!defined(NDEBUG)) of public im_icon_draw paints visible missing-icon box.
            cc = next((c for c in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}") if c.is_file()), None)
            self.assertIsNotNone(cc, "missing llvm-mingw clang")
            if cc is not None:
                dbg_c = Path(td) / "dbg_icon_probe.c"
                dbg_exe = Path(td) / "dbg_icon_probe.exe"
                dbg_c.write_text(
                    '#include <impossible/base.h>\n'
                    '#include <windows.h>\n'
                    '#include "icon.h"\n'
                    'static void *pa(void *c, size_t n){return HeapAlloc((HANDLE)c,0,n?n:1);}\n'
                    'static void *pr(void *c, void *p, size_t o, size_t n){(void)o;return p?HeapReAlloc((HANDLE)c,0,p,n?n:1):HeapAlloc((HANDLE)c,0,n?n:1);}\n'
                    'static void pf(void *c, void *p, size_t n){(void)n;if(p)HeapFree((HANDLE)c,0,p);}\n'
                    'int main(void){\n'
                    '  uint32_t buf[20*20]; for(int i=0;i<400;i++) buf[i]=0x00222222u;\n'
                    '  im_surface s={buf,20,20,20,{IM_DARK,{0}},IM_ONE,NULL,NULL,NULL, false};\n'
                    '  im_allocator a={pa,pr,pf,GetProcessHeap()};\n'
                    '  if(!im_icon_draw(&s,a,IM_ICON_NONE,IM_ICON_REGULAR,(im_rect){0,0,20*IM_ONE,20*IM_ONE},0xFFFF00FFu,0xFF0078D4u,false)) return 2;\n'
                    '  int ch=0; for(int i=0;i<400;i++) if(buf[i]!=0x00222222u) ch++;\n'
                    '  return (ch > 20) ? 0 : 3;\n'
                    '}\n',
                    encoding="utf-8",
                )
                b_res = subprocess.run(
                    [str(cc), "-UNDEBUG", "-std=gnu23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                     str(dbg_c), str(ROOT / "ui" / "icon.c"), str(BUILD / "libImpossibleUI.a"), "-o", str(dbg_exe)],
                    capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
                )
                self.assertEqual(b_res.returncode, 0, b_res.stdout + b_res.stderr)
                r_dbg = private_desktop.run([str(dbg_exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
                self.assertEqual(r_dbg.returncode, 0, f"debug (!NDEBUG) im_icon_draw missing box probe failed: rc={r_dbg.returncode}")

        off = 0
        compared = 0
        accent_checked = 0
        knockout_checked = 0
        planted_accent_sample = None
        planted_hole_sample = None
        planted_shift_sample = None

        def render_svg_rgb(svg_str, sz):
            png = bytes(resvg_py.svg_to_bytes(svg_string=svg_str))
            im = Image.open(io.BytesIO(png)).convert("RGBA")
            comp = Image.alpha_composite(Image.new("RGBA", (sz, sz), bg_rgb + (255,)), im).convert("RGB")
            return list(comp.get_flattened_data()) if hasattr(comp, "get_flattened_data") else list(comp.getdata())

        while off < len(data):
            icon_id, st, grid = struct.unpack_from("<HBB", data, off)
            off += 4
            n = grid * grid
            px = struct.unpack_from(f"<{n}I", data, off)
            off += n * 4

            entry = id_to_entry[icon_id]
            suffix = ".20.svg" if grid == 20 else ".svg"
            svg_path = ROOT / "icons" / style_names[st] / f"{entry['name']}{suffix}"
            svg_text = svg_path.read_text(encoding="utf-8").replace("currentColor", fg_hex)
            if st == 2:
                svg_text = re.sub(
                    r'<[^>]*data-layer="accent"[^>]*>',
                    lambda m: m.group(0).replace(fg_hex, acc_hex),
                    svg_text,
                )
            ref_rgb = render_svg_rgb(svg_text, grid)

            mae = compare_pixels(px, ref_rgb)
            self.assertLessEqual(
                mae, 12.0,
                f"{entry['name']} ({style_names[st]} {grid}px) MAE={mae:.2f} > 12.0",
            )

            # Accent variants must paint visible blue-channel-dominant accent pixels.
            if st == 2:
                has_accent_px = any(
                    ((p & 0xFF) > ((p >> 16) & 0xFF) + 40) and (p != bg_u32)
                    for p in px
                )
                self.assertTrue(has_accent_px, f"{entry['name']} accent {grid}px missing accent-colored pixels")
                accent_checked += 1
                if planted_accent_sample is None and grid == 20:
                    planted_accent_sample = (px, ref_rgb, svg_path)

            # Knocked-out glyphs (containing SVG <mask>) must preserve background at the exact cutout pixels
            # where stripping the mask would have painted ink over bg_rgb.
            if "<mask" in svg_text:
                unmasked_svg = re.sub(r'\s+mask="url\([^)]*\)"', "", svg_text)
                unmasked_rgb = render_svg_rgb(unmasked_svg, grid)
                cutout_indices = [
                    idx for idx in range(n)
                    if ref_rgb[idx] == bg_rgb and sum(abs(unmasked_rgb[idx][c] - bg_rgb[c]) for c in range(3)) > 120
                ]
                if cutout_indices:
                    cutout_err = sum(
                        abs(((px[idx] >> 16) & 0xFF) - bg_rgb[0])
                        + abs(((px[idx] >> 8) & 0xFF) - bg_rgb[1])
                        + abs((px[idx] & 0xFF) - bg_rgb[2])
                        for idx in cutout_indices
                    ) / (len(cutout_indices) * 3.0)
                    self.assertLessEqual(
                        cutout_err, 50.0,
                        f"{entry['name']} ({style_names[st]} {grid}px) cutout hole error={cutout_err:.2f} > 50.0",
                    )
                    knockout_checked += 1
                    if planted_hole_sample is None and len(cutout_indices) >= 4:
                        planted_hole_sample = (unmasked_rgb, cutout_indices)

            if entry["name"] == "Settings" and st == 0 and grid == 16:
                planted_shift_sample = (px, ref_rgb, grid)

            compared += 1

        self.assertEqual(compared, 820)
        self.assertGreater(accent_checked, 100)
        self.assertEqual(knockout_checked, 164)

        # Planted-fault 1: 1-pixel horizontal shift must fail the 12.0 MAE gate.
        self.assertIsNotNone(planted_shift_sample)
        s_px, s_ref, s_grid = planted_shift_sample
        shifted_px = [bg_u32 if (i % s_grid == 0) else s_px[i - 1] for i in range(s_grid * s_grid)]
        self.assertGreater(compare_pixels(shifted_px, s_ref), 12.0, "planted 1-px shift must fail MAE gate")

        # Planted-fault 2: filled-in knockout hole (unmasked render) must fail the cutout hole error gate.
        self.assertIsNotNone(planted_hole_sample)
        unmasked_rgb, cutout_indices = planted_hole_sample
        filled_hole_err = sum(
            abs(unmasked_rgb[idx][0] - bg_rgb[0])
            + abs(unmasked_rgb[idx][1] - bg_rgb[1])
            + abs(unmasked_rgb[idx][2] - bg_rgb[2])
            for idx in cutout_indices
        ) / (len(cutout_indices) * 3.0)
        self.assertGreater(filled_hole_err, 50.0, "planted filled-in hole must fail cutout gate")

        # Planted-fault 3: monochrome accent glyph must fail the accent-pixel gate.
        self.assertIsNotNone(planted_accent_sample)
        _, ref_acc, acc_svg = planted_accent_sample
        mono_svg = acc_svg.read_text(encoding="utf-8").replace("currentColor", fg_hex)
        mono_rgb = render_svg_rgb(mono_svg, 20)
        mono_px = [(r << 16) | (g << 8) | b for (r, g, b) in mono_rgb]
        self.assertGreater(compare_pixels(mono_px, ref_acc), 2.0)
        self.assertFalse(
            any(((p & 0xFF) > ((p >> 16) & 0xFF) + 40) and (p != bg_u32) for p in mono_px),
            "planted monochrome render must fail accent-pixel gate",
        )

    @unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
    def test_icon_optical_grid_selection(self):
        """D01 T02 s17: explicit optical grid selection matches resvg_py at 18px/24px, C++23 enum casts, and single-grid fallback."""
        import io
        import re
        import struct
        import resvg_py
        from PIL import Image

        exe = BUILD / "test" / "test-icons.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        def win_path(p: Path) -> str:
            if os.name == "nt":
                return str(p)
            return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()

        bg_rgb = (0x24, 0x30, 0x40)
        fg_hex = "#E8EEF5"

        def render_svg_at_size(svg_path: Path, sz: int):
            svg_text = svg_path.read_text(encoding="utf-8").replace("currentColor", fg_hex)
            svg_text = re.sub(r'width="[^"]+"', f'width="{sz}"', svg_text, count=1)
            svg_text = re.sub(r'height="[^"]+"', f'height="{sz}"', svg_text, count=1)
            png = bytes(resvg_py.svg_to_bytes(svg_string=svg_text))
            im = Image.open(io.BytesIO(png)).convert("RGBA")
            comp = Image.alpha_composite(Image.new("RGBA", (sz, sz), bg_rgb + (255,)), im).convert("RGB")
            return list(comp.get_flattened_data()) if hasattr(comp, "get_flattened_data") else list(comp.getdata())

        def compare_pixels(sdk_px, ref_rgb):
            tot = 0
            for i, (r2, g2, b2) in enumerate(ref_rgb):
                p = sdk_px[i]
                tot += abs(((p >> 16) & 0xFF) - r2) + abs(((p >> 8) & 0xFF) - g2) + abs((p & 0xFF) - b2)
            return tot / (len(ref_rgb) * 3.0)

        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            dump_path = tdp / "grid_dump.bin"
            dr = private_desktop.run(
                [str(exe), "--dump-grid", win_path(dump_path)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(dr.returncode, 0, dr.stdout + dr.stderr)
            data = dump_path.read_bytes()

            records = {}
            off = 0
            while off < len(data):
                icon_id, sz, mode = struct.unpack_from("<HBB", data, off)
                off += 4
                n = sz * sz
                px = struct.unpack_from(f"<{n}I", data, off)
                off += n * 4
                records[(icon_id, sz, mode)] = px
            self.assertEqual(len(records), 8, "expected 8 optical-grid dump records (Flag & Pause x 4 modes)")

            # Map icon_id -> name using icons.py so we do not hardcode numeric IDs.
            import importlib.util
            spec = importlib.util.spec_from_file_location("winui_icons_gen", ROOT / "tools" / "winui" / "icons.py")
            icon_gen = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(icon_gen)
            manifest = json.loads((ROOT / "icons" / "manifest.json").read_text(encoding="utf-8"))
            ordered, _, _ = icon_gen.build_icon_mapping(manifest)
            name_to_id = {item[-1]["name"]: idx for idx, item in enumerate(ordered, 1)}

            for name in ("Flag", "Pause"):
                icon_id = name_to_id[name]
                ref20_at_18 = render_svg_at_size(ROOT / "icons" / "regular" / f"{name}.20.svg", 18)
                mae_20_at_18 = compare_pixels(records[(icon_id, 18, 20)], ref20_at_18)
                mae_auto_at_18 = compare_pixels(records[(icon_id, 18, 0)], ref20_at_18)
                self.assertLessEqual(
                    mae_20_at_18, 6.0,
                    f"{name} IM_ICON_GRID_20 at 18px MAE={mae_20_at_18:.2f} > 6.0 vs {name}.20.svg",
                )
                self.assertLess(
                    mae_20_at_18, mae_auto_at_18 - 1.0,
                    f"{name} IM_ICON_GRID_20 at 18px (MAE={mae_20_at_18:.2f}) must beat AUTO (MAE={mae_auto_at_18:.2f}) vs .20.svg",
                )

                ref16_at_24 = render_svg_at_size(ROOT / "icons" / "regular" / f"{name}.svg", 24)
                mae_16_at_24 = compare_pixels(records[(icon_id, 24, 16)], ref16_at_24)
                mae_auto_at_24 = compare_pixels(records[(icon_id, 24, 0)], ref16_at_24)
                self.assertLessEqual(
                    mae_16_at_24, 6.0,
                    f"{name} IM_ICON_GRID_16 at 24px MAE={mae_16_at_24:.2f} > 6.0 vs {name}.svg",
                )
                self.assertLess(
                    mae_16_at_24, mae_auto_at_24 - 1.0,
                    f"{name} IM_ICON_GRID_16 at 24px (MAE={mae_16_at_24:.2f}) must beat AUTO (MAE={mae_auto_at_24:.2f}) vs .svg",
                )

            # C++23 runtime probe: fixed underlying type allows out-of-range static_cast without UB.
            cxx = next((c for c in (LLVM / f"x86_64-w64-mingw32-clang++{EXE}", LLVM / f"clang++{EXE}") if c.is_file()), None)
            self.assertIsNotNone(cxx, "missing llvm-mingw clang++")
            cxx_src = tdp / "grid_cxx23.cpp"
            cxx_exe = tdp / "grid_cxx23.exe"
            cxx_src.write_text(
                '#include <impossible/base.h>\n'
                '#include "icon.h"\n'
                'static_assert(sizeof(im_icon_grid) == sizeof(int32_t));\n'
                'int main() {\n'
                '    constexpr im_icon_grid g_hi = static_cast<im_icon_grid>(99);\n'
                '    constexpr im_icon_grid g_neg = static_cast<im_icon_grid>(-1);\n'
                '    constexpr im_icon_grid g_mid = static_cast<im_icon_grid>(17);\n'
                '    const im_rect r18{0, 0, 18 * IM_ONE, 18 * IM_ONE};\n'
                '    const im_rect r24{0, 0, 24 * IM_ONE, 24 * IM_ONE};\n'
                '    if (im_icon_resolve_grid(g_hi, r18, nullptr, IM_ONE) != 16) return 1;\n'
                '    if (im_icon_resolve_grid(g_hi, r24, nullptr, IM_ONE) != 20) return 2;\n'
                '    if (im_icon_resolve_grid(g_neg, r18, nullptr, IM_ONE) != 16) return 3;\n'
                '    if (im_icon_resolve_grid(g_neg, r24, nullptr, IM_ONE) != 20) return 4;\n'
                '    if (im_icon_resolve_grid(g_mid, r18, nullptr, IM_ONE) != 16) return 5;\n'
                '    if (im_icon_resolve_grid(g_mid, r24, nullptr, IM_ONE) != 20) return 6;\n'
                '    if (im_icon_resolve_grid(IM_ICON_GRID_20, r18, nullptr, IM_ONE) != 20) return 7;\n'
                '    if (im_icon_resolve_grid(IM_ICON_GRID_16, r24, nullptr, IM_ONE) != 16) return 8;\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            cr = subprocess.run(
                [str(cxx), "-std=c++23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                 str(cxx_src), str(BUILD / "libImpossibleUI.a"), "-o", str(cxx_exe)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
            )
            self.assertEqual(cr.returncode, 0, cr.stdout + cr.stderr)
            rx = subprocess.run([str(cxx_exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(rx.returncode, 0, f"C++23 im_icon_grid probe failed: rc={rx.returncode}")

            # Synthetic single-grid descriptor probe: style fallback runs before grid fallback,
            # alternate-grid fallback updates the coordinate/stroke denominator, and both-empty is a clean no-op.
            cc = next((c for c in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}") if c.is_file()), None)
            self.assertIsNotNone(cc, "missing llvm-mingw clang")
            syn_src = tdp / "grid_synth_fallback.c"
            syn_exe = tdp / "grid_synth_fallback.exe"
            syn_src.write_text(
                '#include <impossible/base.h>\n'
                '#include <windows.h>\n'
                '#include "icon.h"\n'
                'static const im_icon_desc *real_descs(void) { return im_icon_descs; }\n'
                'static im_icon_desc synth_descs[IM_ICON_COUNT];\n'
                '#define im_icon_descs synth_descs\n'
                '#include "icon.c"\n'
                '#undef im_icon_descs\n'
                'static void *pa(void *c, size_t n){return HeapAlloc((HANDLE)c,0,n?n:1);}\n'
                'static void *pr(void *c, void *p, size_t o, size_t n){(void)o;return p?HeapReAlloc((HANDLE)c,0,p,n?n:1):HeapAlloc((HANDLE)c,0,n?n:1);}\n'
                'static void pf(void *c, void *p, size_t n){(void)n;if(p)HeapFree((HANDLE)c,0,p);}\n'
                'static bool eq(const uint32_t *a, const uint32_t *b, int n){for(int i=0;i<n;i++) if(a[i]!=b[i]) return false; return true;}\n'
                'static void fill(uint32_t *a, int n, uint32_t v){for(int i=0;i<n;i++) a[i]=v;}\n'
                'int main(void) {\n'
                '    const im_icon_desc *rd = real_descs();\n'
                '    /* id 1: 16-only REGULAR */\n'
                '    synth_descs[1].variants[0] = rd[IM_ICON_FLAG].variants[0];\n'
                '    /* id 2: 20-only REGULAR */\n'
                '    synth_descs[2].variants[1] = rd[IM_ICON_FLAG].variants[1];\n'
                '    /* id 3: both empty */\n'
                '    /* id 4: REGULAR 16-only, FILLED 20-only */\n'
                '    synth_descs[4].variants[0] = rd[IM_ICON_FLAG].variants[0];\n'
                '    synth_descs[4].variants[3] = rd[IM_ICON_PAUSE].variants[1];\n'
                '    im_allocator a = {pa, pr, pf, GetProcessHeap()};\n'
                '    const uint32_t bg = 0x00243040u, fg = 0xFFE8EEF5u, acc = 0xFF0078D4u;\n'
                '    const im_rect r18 = {0, 0, 18 * IM_ONE, 18 * IM_ONE};\n'
                '    uint32_t b1[18*18], b2[18*18], ref[18*18];\n'
                '    fill(ref, 18*18, bg);\n'
                '    im_surface s1 = {b1, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false};\n'
                '    im_surface s2 = {b2, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false};\n'
                '    /* 1. 16-only REGULAR: FILLED + GRID_20 falls back to REGULAR then 16-grid with 16 denominator. */\n'
                '    fill(b1, 18*18, bg); fill(b2, 18*18, bg);\n'
                '    if (!im_icon_draw_grid(&s1, a, (im_icon_id)1, IM_ICON_FILLED, IM_ICON_GRID_20, r18, fg, acc, false)) return 1;\n'
                '    if (!im_icon_draw_grid(&s2, a, (im_icon_id)1, IM_ICON_REGULAR, IM_ICON_GRID_16, r18, fg, acc, false)) return 2;\n'
                '    if (eq(b1, ref, 18*18) || !eq(b1, b2, 18*18)) return 3;\n'
                '    /* 2. 20-only REGULAR: FILLED + GRID_16 falls back to REGULAR then 20-grid with 20 denominator. */\n'
                '    fill(b1, 18*18, bg); fill(b2, 18*18, bg);\n'
                '    if (!im_icon_draw_grid(&s1, a, (im_icon_id)2, IM_ICON_FILLED, IM_ICON_GRID_16, r18, fg, acc, false)) return 4;\n'
                '    if (!im_icon_draw_grid(&s2, a, (im_icon_id)2, IM_ICON_REGULAR, IM_ICON_GRID_20, r18, fg, acc, false)) return 5;\n'
                '    if (eq(b1, ref, 18*18) || !eq(b1, b2, 18*18)) return 6;\n'
                '    /* 3. Both empty: clean no-op leaving pixels untouched. */\n'
                '    fill(b1, 18*18, bg);\n'
                '    if (!im_icon_draw_grid(&s1, a, (im_icon_id)3, IM_ICON_REGULAR, IM_ICON_GRID_20, r18, fg, acc, false)) return 7;\n'
                '    if (!eq(b1, ref, 18*18)) return 8;\n'
                '    /* 4. Style before grid: id 4 has FILLED (20-only), so FILLED + GRID_16 uses FILLED 20-grid, not REGULAR 16-grid. */\n'
                '    fill(b1, 18*18, bg); fill(b2, 18*18, bg);\n'
                '    if (!im_icon_draw_grid(&s1, a, (im_icon_id)4, IM_ICON_FILLED, IM_ICON_GRID_16, r18, fg, acc, false)) return 9;\n'
                '    if (!im_icon_draw_grid(&s2, a, (im_icon_id)4, IM_ICON_FILLED, IM_ICON_GRID_20, r18, fg, acc, false)) return 10;\n'
                '    if (eq(b1, ref, 18*18) || !eq(b1, b2, 18*18)) return 11;\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            sr = subprocess.run(
                [str(cc), "-std=gnu23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                 str(syn_src), str(BUILD / "libImpossibleUI.a"), "-o", str(syn_exe)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
            )
            self.assertEqual(sr.returncode, 0, sr.stdout + sr.stderr)
            rs = private_desktop.run([str(syn_exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(rs.returncode, 0, f"synthetic single-grid fallback probe failed: rc={rs.returncode}")


class ClipboardTests(unittest.TestCase):
    """D07 T01 s2: pure clipboard codecs/40 bad blocks/tier isolation everywhere, and live OS round trips on hosted Windows CI."""

    @staticmethod
    def _build_dir():
        return ROOT / "build" / ("windows" if os.name == "nt" else "linux")

    @staticmethod
    def _can_run_win_exe():
        if os.name == "nt":
            return True
        try:
            return "microsoft" in Path("/proc/version").read_text(encoding="utf-8", errors="ignore").lower()
        except OSError:
            return False

    def test_clipboard_pure_codec_40_bad_blocks_and_tier_boundary(self):
        build_dir = self._build_dir()
        exe = build_dir / "test" / "test-clipboard.exe"
        self.assertTrue(exe.is_file(), f"missing {exe}")

        # Tier boundary: a dedicated linked consumer whose ONLY clipboard dependency is im_win_host_add_clipboard
        # must pass Tier 2 and fail Tier 1 naming a clipboard import, while Tier 1 host/window binaries remain Tier 1.
        clang = next(c for c in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}") if c.is_file())
        with tempfile.TemporaryDirectory(prefix="clip_tier_") as td:
            tdp = Path(td)
            src = tdp / "adapter_only.c"
            out_exe = tdp / "adapter_only.exe"
            src.write_text(
                '#include <impossible/clipboard.h>\n'
                '#include <impossible/win_host.h>\n'
                '#include "host.h"\n'
                'int im_main(void) {\n'
                '    im_host h = {0};\n'
                '    im_win_host_init(&h, NULL);\n'
                '    return im_win_host_add_clipboard(&h) ? 0 : 1;\n'
                '}\n',
                encoding="utf-8",
            )
            rc_c = subprocess.run(
                [
                    str(clang), "-std=c11", "-O2", "-nostdlib",
                    "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                    str(src),
                    str(build_dir / "libImpossibleSDK.a"),
                    str(build_dir / "libImpossibleUI.a"),
                    str(build_dir / "libImpossibleParts.a"),
                    str(build_dir / "generated" / "libim_win.a"),
                    "-lkernel32", "-luser32",
                    "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                    "-o", str(out_exe),
                ],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rc_c.returncode, 0, rc_c.stdout + rc_c.stderr)
            r_t2 = subprocess.run(
                [sys.executable, str(ROOT / "tools/check_imports.py"), str(out_exe), "--tier", "2"],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(r_t2.returncode, 0, r_t2.stdout + r_t2.stderr)
            r_t1 = subprocess.run(
                [sys.executable, str(ROOT / "tools/check_imports.py"), str(out_exe), "--tier", "1"],
                capture_output=True, text=True, timeout=60,
            )
            self.assertNotEqual(r_t1.returncode, 0, "im_win_host_add_clipboard consumer must be refused at Tier 1")
            self.assertIn("OpenClipboard", r_t1.stdout + r_t1.stderr)

        for tier1_bin, allow_test in ((build_dir / "hello-window.exe", False), (build_dir / "test" / "test-host.exe", True)):
            if tier1_bin.is_file():
                cmd = [sys.executable, str(ROOT / "tools/check_imports.py"), str(tier1_bin), "--tier", "1"]
                if allow_test:
                    cmd.append("--allow-test-build")
                r_ok = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
                self.assertEqual(r_ok.returncode, 0, f"{tier1_bin} leaked Tier 2 import: {r_ok.stdout}{r_ok.stderr}")

        if self._can_run_win_exe():
            # Default mode is strictly pure: zero desktop clipboard access.
            clean_env = {k: v for k, v in os.environ.items() if k != "IMPOSSIBLE_LIVE_CLIPBOARD"}
            r = private_desktop.run([str(exe)], env=clean_env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
            self.assertEqual(r.returncode, 0, f"test-clipboard pure failed rc={r.returncode}: {r.stdout}{r.stderr}")
            self.assertIn("test-clipboard pure OK", r.stdout)
            # Direct mutating invocations MUST be refused by the executable when IMPOSSIBLE_LIVE_CLIPBOARD != 1.
            for bad_args in (["--live-clipboard"], ["--try-set-text", "nope"]):
                r_ref = subprocess.run([str(exe)] + bad_args, env=clean_env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
                self.assertEqual(r_ref.returncode, 77, f"{bad_args} must exit 77 without opt-in: {r_ref.stdout}{r_ref.stderr}")
                self.assertIn("REFUSED:", r_ref.stdout)
        else:
            # Ordinary Ubuntu Linux: compile and run the shared pure test body against src/clipboard_parse.h.
            cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
            self.assertIsNotNone(cc, "need a host C compiler on Linux to run pure clipboard codec tests")
            driver = (
                '#include <stdio.h>\n'
                '#include <stdlib.h>\n'
                '#include <string.h>\n'
                '#include "clipboard_parse.h"\n'
                '#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s\\n", msg); return 1; } } while (0)\n'
                '#define CLIP_ALLOC(sz) malloc((sz))\n'
                '#define CLIP_FREE(p) free((p))\n'
                'static bool str_eq(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }\n'
                'static size_t cstr_len(const char *s) { return s ? strlen(s) : 0u; }\n'
                '#include "clipboard_pure_tests.inc"\n'
                'int main(void) {\n'
                '    if (run_shared_pure_clipboard_tests() != 0) return 1;\n'
                '    puts("linux clipboard pure OK");\n'
                '    return 0;\n'
                '}\n'
            )
            with tempfile.TemporaryDirectory(prefix="clip_linux_") as td:
                c_src = Path(td) / "clip_pure.c"
                c_bin = Path(td) / "clip_pure"
                c_src.write_text(driver, encoding="utf-8")
                rc = subprocess.run(
                    [cc, "-std=c11", "-O2", "-I", str(ROOT / "src"), "-I", str(ROOT / "tests/fixtures"), str(c_src), "-o", str(c_bin)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
                rr = subprocess.run([str(c_bin)], capture_output=True, text=True, timeout=60)
                self.assertEqual(rr.returncode, 0, rr.stdout + rr.stderr)
                self.assertIn("linux clipboard pure OK", rr.stdout)

    def test_clipboard_live_windows_roundtrips(self):
        import time
        if os.name == "nt" and os.environ.get("GITHUB_ACTIONS") == "true":
            self.assertEqual(
                os.environ.get("IMPOSSIBLE_LIVE_CLIPBOARD"), "1",
                "hosted windows-latest CI must enable IMPOSSIBLE_LIVE_CLIPBOARD=1 and never skip live clipboard tests",
            )
        if os.name != "nt" or os.environ.get("IMPOSSIBLE_LIVE_CLIPBOARD") != "1":
            self.skipTest("live clipboard tests run only on hosted windows-latest CI with IMPOSSIBLE_LIVE_CLIPBOARD=1")
        exe = self._build_dir() / "test" / "test-clipboard.exe"
        self.assertTrue(exe.is_file(), f"missing {exe}")

        # 1. In-process live scenarios (bound/unbound/closed owner, empty vs absent, UTF-8 boundary truncation & retry,
        #    mixed format enumeration with long non-ASCII name + CF_BITMAP + delayed-render owner, live malformed CF_HDROP,
        #    private+text + 3-stage fault injection leaving stage 3 partial publication on clipboard).
        r_live = subprocess.run([str(exe), "--live-clipboard"], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(r_live.returncode, 0, f"--live-clipboard failed: {r_live.stdout}{r_live.stderr}")
        self.assertIn("test-clipboard live OK", r_live.stdout)

        # 1b. Independent child process verifies surviving private payload bytes (and zero padding) + absent text after stage 3.
        r_part = subprocess.run([str(exe), "--verify-partial", "ImpossibleSDK.PrivateTest"], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
        self.assertEqual(r_part.returncode, 0, f"independent partial-publication reader failed: {r_part.stdout}{r_part.stderr}")

        with tempfile.TemporaryDirectory(prefix="clip_ci_") as td:
            tdp = Path(td).resolve()
            # 1c. Independent process reopens clipboard WHILE the malformed-CF_HDROP reader is still alive.
            mal_ready = tdp / "mal_ready.txt"
            mal_done = tdp / "mal_done.txt"
            mal_proc = private_desktop.popen(
                [str(exe), "--reject-malformed-and-wait", str(mal_ready), str(mal_done)],
                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                deadline = time.monotonic() + 10.0
                while not mal_ready.is_file():
                    self.assertLess(time.monotonic(), deadline, "malformed reader did not signal ready")
                    self.assertIsNone(mal_proc.poll(), "malformed reader exited early")
                    time.sleep(0.01)
                self.assertIsNone(mal_proc.poll(), "malformed reader must still be alive during reopen check")
                r_reopen = private_desktop.run([str(exe), "--try-set-text", "reopened-while-alive"], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
                self.assertEqual(r_reopen.returncode, 0, f"independent reopen while malformed reader alive failed: {r_reopen.stdout}{r_reopen.stderr}")
                mal_done.write_text("done", encoding="utf-8")
                m_out, m_err = mal_proc.communicate(timeout=15)
                self.assertEqual(mal_proc.returncode, 0, f"malformed reader exit failed: {m_out}{m_err}")
            finally:
                if mal_proc.poll() is None:
                    subprocess.run(["taskkill", "/T", "/F", "/PID", str(mal_proc.pid)], capture_output=True, timeout=10)
            # 2. Cross-process 10,000,000-character non-BMP round trip through im_host_clipboard_set_utf8/get_utf8.
            big_text = ("ABCDEFGHIJKLMNOPQRSTUVWXYZ" * 384615) + "ABCDEFGH" + "\U0001F600\U0001F600"
            self.assertEqual(len(big_text), 10_000_000)
            src_f = tdp / "big_in.txt"
            dst_f = tdp / "big_out.txt"
            src_f.write_text(big_text, encoding="utf-8")
            rw = private_desktop.run([str(exe), "--write-text-file", str(src_f)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
            self.assertEqual(rw.returncode, 0, f"write 10M failed: {rw.stdout}{rw.stderr}")
            rr = private_desktop.run([str(exe), "--read-text-file", str(dst_f)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
            self.assertEqual(rr.returncode, 0, f"read 10M failed: {rr.stdout}{rr.stderr}")
            self.assertEqual(dst_f.read_text(encoding="utf-8"), big_text)

            # 3. Bidirectional Windows PowerShell 5.1 file-list interop with multiple non-ASCII paths in order.
            f1 = tdp / "alpha_caf\u00e9.txt"
            f2 = tdp / "beta_\u6587\u6863.txt"
            f1.write_text("one", encoding="utf-8")
            f2.write_text("two", encoding="utf-8")
            want_paths = [str(f1), str(f2)]

            ps_set = tdp / "set_files.ps1"
            ps_set.write_text(f"Set-Clipboard -Path @('{str(f1)}', '{str(f2)}')\n", encoding="utf-8-sig")
            rp1 = subprocess.run(
                ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ps_set)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(rp1.returncode, 0, rp1.stdout + rp1.stderr)
            got_list = tdp / "got_files.txt"
            rgf = private_desktop.run([str(exe), "--read-files-to", str(got_list)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
            self.assertEqual(rgf.returncode, 0, rgf.stdout + rgf.stderr)
            self.assertEqual(got_list.read_text(encoding="utf-8").splitlines(), want_paths)

            in_list = tdp / "in_files.txt"
            in_list.write_text("\n".join(want_paths) + "\n", encoding="utf-8")
            wsf = private_desktop.run([str(exe), "--write-files-from", str(in_list)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
            self.assertEqual(wsf.returncode, 0, wsf.stdout + wsf.stderr)
            ps_out = tdp / "ps_files.txt"
            ps_get = tdp / "get_files.ps1"
            ps_get.write_text(
                f"$items = Get-Clipboard -Format FileDropList\n"
                f"$lines = $items | ForEach-Object {{ $_.FullName }}\n"
                f"[System.IO.File]::WriteAllLines('{str(ps_out)}', $lines, [System.Text.UTF8Encoding]::new($false))\n",
                encoding="utf-8-sig",
            )
            rp2 = subprocess.run(
                ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(ps_get)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(rp2.returncode, 0, rp2.stdout + rp2.stderr)
            self.assertEqual(ps_out.read_text(encoding="utf-8").splitlines(), want_paths)

            # 4. Synchronized cross-process busy-clipboard waits with already-running contender.
            def run_with_holder(hold_ms, ready_name):
                ready_file = tdp / ready_name
                contender = private_desktop.popen(
                    [str(exe), "--wait-then-try-set-text", str(ready_file), "contended"],
                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                )
                holder = private_desktop.popen(
                    [str(exe), "--hold-ms", str(hold_ms), str(ready_file)],
                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                )
                try:
                    c_out, c_err = contender.communicate(timeout=30)
                    holder.wait(timeout=15)
                    return contender.returncode, c_out, c_err
                finally:
                    for p in (contender, holder):
                        if p.poll() is None:
                            subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True, timeout=10)

            s_rc, s_out, s_err = run_with_holder(200, "ready_short.txt")
            self.assertEqual(s_rc, 0, f"short hold should succeed: {s_out}{s_err}")
            s_toks = s_out.strip().split()
            self.assertEqual(s_toks[0], "OK", s_out)
            self.assertGreaterEqual(int(s_toks[1]), 50, f"contender did not actually wait for holder ({s_out})")

            l_rc, l_out, l_err = run_with_holder(1500, "ready_long.txt")
            self.assertEqual(l_rc, 60, f"sustained hold should fail busy: {l_out}{l_err}")
            l_toks = l_out.strip().split()
            self.assertEqual(l_toks[:2], ["ERR", "busy"], l_out)
            elapsed_ms = int(l_toks[2])
            self.assertGreaterEqual(elapsed_ms, 300, f"returned busy too early ({elapsed_ms} ms)")
            self.assertLess(elapsed_ms, 1000, f"busy wait exceeded 1 second ({elapsed_ms} ms)")

            after_res = private_desktop.run([str(exe), "--try-set-text", "after-release"], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(after_res.returncode, 0, after_res.stdout + after_res.stderr)


class AppearanceSampleTests(unittest.TestCase):
    """D07 T01 s3: samples/window/main.c restyles theme, accent, contrast, and text scale live and restores without reopening."""

    def test_sample_window_restyles_and_restores_without_reopening(self):
        build_dir = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / bootstrap.host()))
        clang = next(c for c in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}") if c.is_file())
        with tempfile.TemporaryDirectory(prefix="sample_restyle_") as td:
            tdp = Path(td)
            src = tdp / "sample_restyle.c"
            exe = tdp / "sample_restyle.exe"
            src.write_text(
                '#include <windows.h>\n'
                '#undef near\n'
                '#include <impossible/appearance.h>\n'
                '#include "window_state.h"\n'
                '#define im_main sample_window_unused_main\n'
                '#include "main.c"\n'
                '#undef im_main\n'
                'typedef struct s_mock {\n'
                '    DWORD apps_light;\n'
                '    DWORD scale_val;\n'
                '    bool hc_on;\n'
                '    uint8_t accent_rgb[3];\n'
                '} s_mock;\n'
                'static bool s_weq(LPCWSTR a, LPCWSTR b) { while (*a && *b && *a == *b) { a++; b++; } return *a == *b; }\n'
                'static void s_wcp(PVOID d, LPDWORD cb, LPCWSTR s) {\n'
                '    wchar_t *p = (wchar_t *)d; size_t i = 0; for (; s[i]; i++) p[i] = s[i]; p[i] = 0; *cb = (DWORD)((i + 1) * 2);\n'
                '}\n'
                'static LONG s_reg(void *u, HKEY k, LPCWSTR sk, LPCWSTR v, DWORD f, LPDWORD t, PVOID d, LPDWORD cb) {\n'
                '    (void)k; (void)f; (void)t; s_mock *m = (s_mock *)u;\n'
                '    if (s_weq(v, L"EnableTransparency")) { *(DWORD *)d = 0u; *cb = 4u; return 0; }\n'
                '    if (s_weq(v, L"TextScaleFactor")) { *(DWORD *)d = m->scale_val; *cb = 4u; return 0; }\n'
                '    if (s_weq(sk, L"Control Panel\\\\Accessibility\\\\HighContrast")) { s_wcp(d, cb, m->hc_on ? L"127" : L"126"); return 0; }\n'
                '    if (s_weq(sk, L"Control Panel\\\\Colors")) {\n'
                '        s_wcp(d, cb, s_weq(v, L"Hilight") ? L"142 227 240" : (s_weq(v, L"Window") ? L"32 32 32" : L"255 255 255"));\n'
                '        return 0;\n'
                '    }\n'
                '    if (s_weq(v, L"AppsUseLightTheme")) { *(DWORD *)d = m->apps_light; *cb = 4u; return 0; }\n'
                '    if (s_weq(v, L"AccentPalette")) {\n'
                '        uint8_t *b = (uint8_t *)d;\n'
                '        for (int i = 0; i < 7; i++) { b[i*4]=m->accent_rgb[0]; b[i*4+1]=m->accent_rgb[1]; b[i*4+2]=m->accent_rgb[2]; b[i*4+3]=255; }\n'
                '        *cb = 28u; return 0;\n'
                '    }\n'
                '    return 2;\n'
                '}\n'
                'static BOOL s_spi(void *u, UINT a, UINT p, PVOID pv, UINT w) {\n'
                '    (void)u; (void)p; (void)w;\n'
                '    if (a == 0x1042u) { *(BOOL *)pv = TRUE; return TRUE; }\n'
                '    if (a == 0x0068u) { *(UINT *)pv = 3u; return TRUE; }\n'
                '    return FALSE;\n'
                '}\n'
                'static UINT s_cb(void *u) { (void)u; return 530u; }\n'
                'static UINT s_dc(void *u) { (void)u; return 500u; }\n'
                'static int count_glyphs(const uint32_t *px, uint32_t bg, int x0, int y0, int x1, int y1, int *out_span) {\n'
                '    int n = 0, lo = y1, hi = -1;\n'
                '    for (int y = y0; y < y1; y++) {\n'
                '        for (int x = x0; x < x1; x++) {\n'
                '            if ((px[y * 320 + x] & 0x00FFFFFFu) != (bg & 0x00FFFFFFu)) {\n'
                '                n++;\n'
                '                if (y < lo) lo = y;\n'
                '                if (y > hi) hi = y;\n'
                '            }\n'
                '        }\n'
                '    }\n'
                '    *out_span = (hi >= lo) ? (hi - lo + 1) : 0;\n'
                '    return n;\n'
                '}\n'
                'int im_main(void) {\n'
                '    s_mock m = { .apps_light = 0u, .scale_val = 100u, .hc_on = false, .accent_rgb = {0x11, 0x22, 0xCC} };\n'
                '    im_win_appearance_ops ops = { .reg_get_value = s_reg, .system_parameters_info = s_spi, .get_caret_blink_time = s_cb, .get_double_click_time = s_dc, .user = &m };\n'
                '    im_win_set_appearance_ops(&ops);\n'
                '    state st = { .x = 240, .y = 160 };\n'
                '    im_window win = { .title = L"SampleRestyle", .width = 320, .height = 200, .user = &st, .paint = paint, .event = event };\n'
                '    im_win_host_init(&st.host, &win);\n'
                '    if (!im_window_open(&win, false)) { im_win_set_appearance_ops(NULL); return 1; }\n'
                '    uint32_t *p1 = (uint32_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 320u * 200u * 4u);\n'
                '    uint32_t *p_scale = (uint32_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 320u * 200u * 4u);\n'
                '    uint32_t *p_theme = (uint32_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 320u * 200u * 4u);\n'
                '    uint32_t *p2 = (uint32_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 320u * 200u * 4u);\n'
                '    uint32_t *p3 = (uint32_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 320u * 200u * 4u);\n'
                '    uint32_t *p4 = (uint32_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 320u * 200u * 4u);\n'
                '    im_canvas c1 = { .pixels = p1, .width = 320, .height = 200, .scale = 1.0f };\n'
                '    paint(&win, &c1);\n'
                '    if ((p1[0] & 0x00FFFFFFu) != 0x001122CCu) return 2;\n'
                '    if (!st.has_font) return 9;\n'
                '    int panel_bot_100 = (int)(st.panel->absolute_rect.bottom >> 16);\n'
                '    int ix0_100 = (int)(st.panel->absolute_rect.left >> 16) + 2;\n'
                '    int iy0_100 = (int)(st.panel->absolute_rect.top >> 16) + 2;\n'
                '    int ix1_100 = (int)(st.panel->absolute_rect.right >> 16) - 2;\n'
                '    int iy1_100 = panel_bot_100 - 2;\n'
                '    uint32_t dark_bg = p1[iy0_100 * 320 + ix0_100];\n'
                '    uint32_t dark_border = p1[20 * 320 + 20];\n'
                '    int span_100 = 0;\n'
                '    int glyphs_100 = count_glyphs(p1, dark_bg, ix0_100, iy0_100, ix1_100, iy1_100, &span_100);\n'
                '    if (glyphs_100 <= 20 || span_100 < 6) return 10;\n'
                '    /* Scale-only change (100% -> 200%, theme and accent unchanged): must invalidate and grow panel and rendered glyphs. */\n'
                '    win.pending_overflow = false;\n'
                '    m.scale_val = 200u;\n'
                '    SendMessageW(win.state->native, WM_SETTINGCHANGE, 0, 0);\n'
                '    if (!win.pending_overflow) return 7;\n'
                '    im_canvas cs = { .pixels = p_scale, .width = 320, .height = 200, .scale = 1.0f };\n'
                '    paint(&win, &cs);\n'
                '    if ((p_scale[0] & 0x00FFFFFFu) != 0x001122CCu) return 8;\n'
                '    int panel_bot_200 = (int)(st.panel->absolute_rect.bottom >> 16);\n'
                '    int ix0_200 = (int)(st.panel->absolute_rect.left >> 16) + 2;\n'
                '    int iy0_200 = (int)(st.panel->absolute_rect.top >> 16) + 2;\n'
                '    int ix1_200 = (int)(st.panel->absolute_rect.right >> 16) - 2;\n'
                '    int iy1_200 = panel_bot_200 - 2;\n'
                '    int span_200 = 0;\n'
                '    int glyphs_200 = count_glyphs(p_scale, dark_bg, ix0_200, iy0_200, ix1_200, iy1_200, &span_200);\n'
                '    if (glyphs_200 <= glyphs_100 || span_200 <= span_100 + 4) return 11;\n'
                '    /* Panel tree layout rect and rendered border/interior must extend strictly further down at 200% than at 100%. */\n'
                '    if (panel_bot_200 <= panel_bot_100 + 8) return 16;\n'
                '    int max_y1 = 0, max_ys = 0;\n'
                '    for (int y = 20; y < 180; y++) {\n'
                '        if (p1[y * 320 + 20] != p1[190 * 320 + 20]) max_y1 = y;\n'
                '        if (p_scale[y * 320 + 20] != p_scale[190 * 320 + 20]) max_ys = y;\n'
                '    }\n'
                '    if (max_ys <= max_y1 + 8) return 4;\n'
                '    /* Isolated theme-only change (Dark -> Light, accent unchanged): panel bg and border change while header accent stays. */\n'
                '    m.apps_light = 1u;\n'
                '    SendMessageW(win.state->native, WM_SETTINGCHANGE, 0, 0);\n'
                '    im_canvas ct = { .pixels = p_theme, .width = 320, .height = 200, .scale = 1.0f };\n'
                '    paint(&win, &ct);\n'
                '    if ((p_theme[0] & 0x00FFFFFFu) != 0x001122CCu) return 12;\n'
                '    if (p_theme[22 * 320 + 22] == dark_bg || p_theme[20 * 320 + 20] == dark_border) return 13;\n'
                '    /* Isolated accent-only change (blue -> green, Light theme unchanged): header changes while panel bg stays. */\n'
                '    m.accent_rgb[0] = 0x22; m.accent_rgb[1] = 0xAA; m.accent_rgb[2] = 0x44;\n'
                '    SendMessageW(win.state->native, 0x0320, 0, 0);\n'
                '    im_canvas c2 = { .pixels = p2, .width = 320, .height = 200, .scale = 1.0f };\n'
                '    paint(&win, &c2);\n'
                '    if ((p2[0] & 0x00FFFFFFu) != 0x0022AA44u) return 3;\n'
                '    if (p2[22 * 320 + 22] != p_theme[22 * 320 + 22]) return 14;\n'
                '    /* Isolated high-contrast-only change while open: header, panel bg, and panel border all reflect HC system colours. */\n'
                '    m.hc_on = true;\n'
                '    SendMessageW(win.state->native, WM_SYSCOLORCHANGE, 0, 0);\n'
                '    im_canvas c3 = { .pixels = p3, .width = 320, .height = 200, .scale = 1.0f };\n'
                '    paint(&win, &c3);\n'
                '    if ((p3[0] & 0x00FFFFFFu) != 0x008EE3F0u) return 5;\n'
                '    if ((p3[22 * 320 + 22] & 0x00FFFFFFu) != 0x00202020u || (p3[20 * 320 + 20] & 0x00FFFFFFu) != 0x00FFFFFFu) return 15;\n'
                '    /* Restore original Dark + 100% without reopening: frame 4 must match frame 1 identically. */\n'
                '    m.hc_on = false; m.apps_light = 0u; m.scale_val = 100u; m.accent_rgb[0] = 0x11; m.accent_rgb[1] = 0x22; m.accent_rgb[2] = 0xCC;\n'
                '    SendMessageW(win.state->native, WM_SETTINGCHANGE, 0, 0);\n'
                '    im_canvas c4 = { .pixels = p4, .width = 320, .height = 200, .scale = 1.0f };\n'
                '    paint(&win, &c4);\n'
                '    if (memcmp(p1, p4, 320u * 200u * 4u) != 0) return 6;\n'
                '    /* Transient font-loading recovery: if tree was initialized before font loaded, next paint attaches text. */\n'
                '    im_node_set_text(st.label, NULL, NULL, 0u);\n'
                '    st.has_font = false;\n'
                '    im_win_font_buffer_free(&st.font_buf);\n'
                '    memset(&st.font_buf, 0, sizeof(st.font_buf));\n'
                '    paint(&win, &c4);\n'
                '    if (!st.has_font || !st.label->text_font) return 17;\n'
                '    int span_rec = 0;\n'
                '    int glyphs_rec = count_glyphs(p4, dark_bg, ix0_100, iy0_100, ix1_100, iy1_100, &span_rec);\n'
                '    if (glyphs_rec <= 20 || span_rec < 6) return 18;\n'
                '    HeapFree(GetProcessHeap(), 0, p1); HeapFree(GetProcessHeap(), 0, p_scale); HeapFree(GetProcessHeap(), 0, p_theme);\n'
                '    HeapFree(GetProcessHeap(), 0, p2); HeapFree(GetProcessHeap(), 0, p3); HeapFree(GetProcessHeap(), 0, p4);\n'
                '    if (st.has_font) im_win_font_buffer_free(&st.font_buf);\n'
                '    im_window_close(&win);\n'
                '    im_win_set_appearance_ops(NULL);\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            rc = subprocess.run(
                [
                    str(clang), "-std=c11", "-O2", "-nostdlib",
                    "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00",
                    "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                    "-I", str(ROOT / "src"), "-I", str(ROOT / "samples/window"),
                    str(src),
                    str(build_dir / "libImpossibleSDK.a"),
                    str(build_dir / "libImpossibleUI.a"),
                    str(build_dir / "libImpossibleParts.a"),
                    str(build_dir / "generated" / "libim_win.a"),
                    "-lkernel32", "-luser32",
                    "-Wl,-e,impossible_start", "-Wl,--subsystem,console",
                    "-o", str(exe),
                ],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
            if os.name == "nt" or ("microsoft" in Path("/proc/version").read_text(encoding="utf-8", errors="ignore").lower() if Path("/proc/version").is_file() else False):
                rr = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
                self.assertEqual(rr.returncode, 0, f"sample restyle failed rc={rr.returncode}: {rr.stdout}{rr.stderr}")


class PointerAndGestureTests(unittest.TestCase):
    """D07 T01 s4: Windows pointer receiver (touch, pen, high-res wheel/touchpad), Tier 0 refusal, and portable gesture/inertia."""

    def test_pointer_fixture_and_tier0_refusal(self):
        build_dir = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / bootstrap.host()))
        exe = build_dir / "test" / "test-pointer.exe"
        self.assertTrue(exe.is_file(), f"missing {exe}; build test-pointer first")
        # Tier 0 must refuse specifically the new Tier 1 pointer imports on a real consumer binary.
        chk = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "check_imports.py"), str(exe), "--tier", "0", "--allow-test-build"],
            capture_output=True, text=True, timeout=30,
        )
        self.assertNotEqual(chk.returncode, 0, "Tier 0 must refuse test-pointer.exe")
        out = chk.stdout + chk.stderr
        for sym in ("GetPointerInfo", "GetPointerPenInfo", "GetPointerTouchInfo", "GetPointerType"):
            self.assertIn(sym, out, f"Tier 0 refusal must name {sym}: {out}")
        # Run full Windows pointer, pop-up WndProc, pen, high-res wheel, gesture, cancel, and inertia suite.
        if os.name == "nt" or ("microsoft" in Path("/proc/version").read_text(encoding="utf-8", errors="ignore").lower() if Path("/proc/version").is_file() else False):
            rr = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(rr.returncode, 0, f"test-pointer.exe failed rc={rr.returncode}: {rr.stdout}{rr.stderr}")
            self.assertIn("test_pointer: ALL PASSED", rr.stdout)
            tf = private_desktop.run([str(exe), "--probe-two-finger"], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(tf.returncode, 0, f"test-pointer.exe --probe-two-finger failed: {tf.stdout}{tf.stderr}")
            self.assertIn("WIN_SEQ DOWN:0 DOWN:1 MOVE:0 MOVE:1 UP:0 UP:1", tf.stdout, tf.stdout)
            self.assertIn("WIN_MOUSE 0", tf.stdout, tf.stdout)
            self.assertIn("WIN_CANCEL_MOUSE 0", tf.stdout, tf.stdout)
            self.assertIn("POPUP_SEQ DOWN:0 DOWN:1 MOVE:0 MOVE:1 UP:0 UP:1", tf.stdout, tf.stdout)
            self.assertIn("POPUP_MOUSE 0", tf.stdout, tf.stdout)
            self.assertIn("POPUP_CANCEL_SEQ DOWN:0 DOWN:1 CANCEL:0 MOVE:1 UP:1", tf.stdout, tf.stdout)
            self.assertIn("POPUP_CANCEL_MOUSE 0", tf.stdout, tf.stdout)
            # Regression: boundary-crossing step + slightly underdamped spring (k=230, c=30, zeta ~ 0.989)
            # must match BOTH real WinUI 3 InteractionTracker CI captures (15ms crossing at v=607.6 and
            # 30ms delayed crossing at v=666.67) from independently established initial conditions
            # (start_pos=2000.0, t=0) within 2.0 DIPs at every instant.
            winui_bounce_captures = (
                (
                    607.6,
                    [15, 78, 141, 189, 252, 315, 379, 426, 489, 553],
                    [2009.423, 2022.253, 2016.43, 2010.181, 2004.861, 2001.678, 2000.542, 2000.156, 1999.997, 2000.0],
                ),
                (
                    666.67,
                    [30, 77, 127, 188, 251, 299, 392, 441, 502, 565],
                    [2019.943, 2031.42, 2026.99, 2016.16, 2006.95, 2003.9, 2000.63, 2000.17, 1999.98, 2000.0],
                ),
            )
            for bvel, dts, wvals in winui_bounce_captures:
                pr = private_desktop.run(
                    [
                        str(exe), "--probe-inertia",
                        str(2000 * 65536),
                        str(int(round(bvel * 65536.0))),
                        "0",
                        str(2000 * 65536),
                        *[str(t) for t in dts],
                    ],
                    capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
                )
                self.assertEqual(pr.returncode, 0, pr.stdout + pr.stderr)
                svals = None
                for ln in pr.stdout.splitlines():
                    if ln.startswith("FREE "):
                        svals = [int(x) / 65536.0 for x in ln.split()[1:]]
                        break
                self.assertIsNotNone(svals, pr.stdout)
                self.assertEqual(len(svals), 10)
                for idx, (sv, wv) in enumerate(zip(svals, wvals)):
                    self.assertLessEqual(
                        abs(sv - wv), 2.0,
                        f"bounce capture v={bvel} idx={idx} t={dts[idx]}ms sdk={sv:.3f} win={wv:.3f}",
                    )

    def test_portable_gesture_and_inertia_without_windows(self):
        """Portable src/pointer.c service fake and ui/gesture.c compile and pass acquisition, gestures, cancel, and inertia without Windows."""
        cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        if not cc:
            self.skipTest("no host C compiler on PATH")
        with tempfile.TemporaryDirectory(prefix="portable_gesture_") as td:
            tdp = Path(td)
            src = tdp / "g.c"
            exe = tdp / ("g.exe" if os.name == "nt" else "g")
            src.write_text(
                '#include <stdio.h>\n'
                '#include <impossible/pointer.h>\n'
                '#include "gesture.h"\n'
                'static int g_req_count = 0;\n'
                'static bool req_frame(void *ctx, uint32_t d) { (void)ctx; (void)d; g_req_count++; return true; }\n'
                'static bool fake_query(void *u, uint32_t pid, im_win_pointer_sample *out) {\n'
                '    (void)u;\n'
                '    if (pid == 77u) {\n'
                '        *out = (im_win_pointer_sample){\n'
                '            .kind = IM_POINTER_KIND_PEN, .pointer_id = 77u, .screen_x = 120, .screen_y = 80,\n'
                '            .timestamp_ms = 555u, .valid_mask = IM_POINTER_HAS_PRESSURE | IM_POINTER_HAS_TILT_X | IM_POINTER_HAS_PEN_FLAGS,\n'
                '            .pressure = 640u, .tilt_x = -20, .pen_flags = IM_PEN_FLAG_ERASER | IM_PEN_FLAG_IN_CONTACT, .in_contact = true,\n'
                '        };\n'
                '        return true;\n'
                '    }\n'
                '    return false;\n'
                '}\n'
                'static bool fake_s2c(void *u, void *h, int32_t *x, int32_t *y) { (void)u; (void)h; *x -= 10; *y -= 20; return true; }\n'
                'static uint32_t fake_now(void *u) { (void)u; return 999u; }\n'
                'int main(void) {\n'
                '    /* 0. Portable pointer acquisition fake without Windows */\n'
                '    im_win_pointer_ops ops = { .query_pointer = fake_query, .screen_to_client = fake_s2c, .now_ms = fake_now };\n'
                '    im_win_set_pointer_ops(&ops);\n'
                '    im_event pev = {0};\n'
                '    if (!im_win_pointer_decode_message(NULL, 0x0246u, 77u, 0, 0u, &pev)) return 20;\n'
                '    if (pev.kind != IM_TOUCH_DOWN || pev.pointer_kind != IM_POINTER_KIND_PEN || pev.x != 110 || pev.y != 60 ||\n'
                '        pev.pressure != 640u || pev.tilt_x != -20 || (pev.pen_flags & IM_PEN_FLAG_ERASER) == 0u || pev.timestamp_ms != 555u) return 21;\n'
                '    im_event wev = {0};\n'
                '    if (!im_win_pointer_decode_message(NULL, 0x024Eu, (uintptr_t)((uint32_t)15 << 16), 0, 0u, &wev)) return 22;\n'
                '    if (wev.kind != IM_POINTER_WHEEL || !wev.wheel_is_precise || wev.dy != 15) return 23;\n'
                '    im_win_set_pointer_ops(NULL);\n'
                '    /* Verify portable input.h exposes validity and pen flag constants without Windows headers. */\n'
                '    uint32_t mask = IM_POINTER_HAS_PRESSURE | IM_POINTER_HAS_TILT_X | IM_PEN_FLAG_ERASER;\n'
                '    if (mask == 0u) return 10;\n'
                '    im_gesture_recognizer rec;\n'
                '    im_gesture_init(&rec, 500u);\n'
                '    im_gesture_set_frame_requester(&rec, req_frame, NULL);\n'
                '    im_gesture_event ev = {0};\n'
                '    /* 1. Tap & double-tap */\n'
                '    im_input_event d1 = {.kind=IM_INPUT_POINTER_DOWN, .device=IM_DEVICE_TOUCH, .pointer_id=1u, .dev_x=20*IM_ONE, .dev_y=20*IM_ONE, .timestamp_ms=100u};\n'
                '    im_input_event u1 = {.kind=IM_INPUT_POINTER_UP,   .device=IM_DEVICE_TOUCH, .pointer_id=1u, .dev_x=20*IM_ONE, .dev_y=20*IM_ONE, .timestamp_ms=140u};\n'
                '    im_gesture_process(&rec, &d1, IM_ONE, &ev);\n'
                '    im_gesture_process(&rec, &u1, IM_ONE, &ev);\n'
                '    if (ev.kind != IM_GESTURE_TAP || g_req_count < 1) return 1;\n'
                '    im_input_event d2 = {.kind=IM_INPUT_POINTER_DOWN, .device=IM_DEVICE_TOUCH, .pointer_id=2u, .dev_x=20*IM_ONE, .dev_y=20*IM_ONE, .timestamp_ms=250u};\n'
                '    im_input_event u2 = {.kind=IM_INPUT_POINTER_UP,   .device=IM_DEVICE_TOUCH, .pointer_id=2u, .dev_x=20*IM_ONE, .dev_y=20*IM_ONE, .timestamp_ms=290u};\n'
                '    im_gesture_process(&rec, &d2, IM_ONE, &ev);\n'
                '    im_gesture_process(&rec, &u2, IM_ONE, &ev);\n'
                '    if (ev.kind != IM_GESTURE_DOUBLE_TAP) return 2;\n'
                '    /* 2. Stationary hold across 32-bit rollover via im_gesture_on_frame */\n'
                '    im_input_event hd = {.kind=IM_INPUT_POINTER_DOWN, .device=IM_DEVICE_TOUCH, .pointer_id=3u, .dev_x=30*IM_ONE, .dev_y=30*IM_ONE, .timestamp_ms=0xFFFFFF00u};\n'
                '    im_gesture_process(&rec, &hd, IM_ONE, &ev);\n'
                '    if (!im_gesture_on_frame(&rec, 600u, &ev) || ev.kind != IM_GESTURE_HOLD_START) return 4;\n'
                '    im_input_event hu = {.kind=IM_INPUT_POINTER_UP, .device=IM_DEVICE_TOUCH, .pointer_id=3u, .dev_x=30*IM_ONE, .dev_y=30*IM_ONE, .timestamp_ms=700u};\n'
                '    im_gesture_process(&rec, &hu, IM_ONE, &ev);\n'
                '    if (ev.kind != IM_GESTURE_HOLD_END) return 5;\n'
                '    /* 3. Drag + negative coords at 150% DPI + pause-before-lift zero velocity */\n'
                '    im_input_event dd = {.kind=IM_INPUT_POINTER_DOWN, .device=IM_DEVICE_TOUCH, .pointer_id=4u, .dev_x=-IM_ONE, .dev_y=-IM_ONE, .timestamp_ms=1000u};\n'
                '    im_input_event dm = {.kind=IM_INPUT_POINTER_MOVE, .device=IM_DEVICE_TOUCH, .pointer_id=4u, .dev_x=45*IM_ONE, .dev_y=-IM_ONE, .timestamp_ms=1020u};\n'
                '    im_input_event du = {.kind=IM_INPUT_POINTER_UP,   .device=IM_DEVICE_TOUCH, .pointer_id=4u, .dev_x=45*IM_ONE, .dev_y=-IM_ONE, .timestamp_ms=2020u};\n'
                '    im_gesture_process(&rec, &dd, (3*IM_ONE)/2, &ev);\n'
                '    im_gesture_process(&rec, &dm, (3*IM_ONE)/2, &ev);\n'
                '    if (ev.kind != IM_GESTURE_DRAG_START) return 6;\n'
                '    im_gesture_process(&rec, &du, (3*IM_ONE)/2, &ev);\n'
                '    if (ev.kind != IM_GESTURE_DRAG_END || ev.velocity_x != 0) return 7;\n'
                '    /* 4. Two-finger pinch + per-contact cancel */\n'
                '    im_input_event pa = {.kind=IM_INPUT_POINTER_DOWN, .device=IM_DEVICE_TOUCH, .pointer_id=5u, .dev_x=40*IM_ONE, .dev_y=40*IM_ONE, .timestamp_ms=3000u};\n'
                '    im_input_event pb = {.kind=IM_INPUT_POINTER_DOWN, .device=IM_DEVICE_TOUCH, .pointer_id=6u, .dev_x=80*IM_ONE, .dev_y=40*IM_ONE, .timestamp_ms=3000u};\n'
                '    im_gesture_process(&rec, &pa, IM_ONE, &ev);\n'
                '    im_gesture_process(&rec, &pb, IM_ONE, &ev);\n'
                '    if (ev.kind != IM_GESTURE_PINCH_START) return 8;\n'
                '    if (!im_gesture_cancel_contact(&rec, 5u, 3020u, &ev) || ev.kind != IM_GESTURE_CANCEL || rec.pinch_active) return 9;\n'
                '    pb.kind = IM_INPUT_POINTER_UP; pb.timestamp_ms = 3040u;\n'
                '    im_gesture_process(&rec, &pb, IM_ONE, &ev);\n'
                '    /* 5. Scroll inertia + over-scroll bounce + rollover + touch/mouse/wheel interruption */\n'
                '    im_scroll_inertia in;\n'
                '    im_scroll_inertia_start(&in, 1950*IM_ONE, 1500*IM_ONE, 0, 2000*IM_ONE, 0xFFFFFFF0u);\n'
                '    im_fixed p100 = im_scroll_inertia_eval_at(&in, 84u);\n'
                '    im_fixed p900 = im_scroll_inertia_eval_at(&in, 884u);\n'
                '    if (p100 <= 2000*IM_ONE || p900 != 2000*IM_ONE) return 3;\n'
                '    im_gesture_bind_inertia(&rec, NULL, &in);\n'
                '    im_input_event stop_m = {.kind=IM_INPUT_POINTER_DOWN, .device=IM_DEVICE_MOUSE, .pointer_id=0u, .dev_x=10*IM_ONE, .dev_y=10*IM_ONE, .timestamp_ms=4000u};\n'
                '    im_gesture_process(&rec, &stop_m, IM_ONE, &ev);\n'
                '    if (in.active) return 11;\n'
                '    im_scroll_inertia_start(&in, 0, 1200*IM_ONE, 0, 2000*IM_ONE, 4100u);\n'
                '    im_input_event stop_w = {.kind=IM_INPUT_POINTER_WHEEL, .device=IM_DEVICE_MOUSE, .wheel_dy=15, .timestamp_ms=4120u};\n'
                '    im_gesture_process(&rec, &stop_w, IM_ONE, &ev);\n'
                '    if (in.active) return 12;\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            rc = subprocess.run(
                [cc, "-std=c11", "-O2",
                 "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                 str(src), str(ROOT / "src" / "pointer.c"), str(ROOT / "ui" / "gesture.c"), "-o", str(exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
            rr = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=15)
            self.assertEqual(rr.returncode, 0, f"portable gesture failed rc={rr.returncode}")


class FirstFourControls(unittest.TestCase):
    def test_four_controls_manifest_and_button_replacement(self):
        self.assertFalse((ROOT / "ui" / "button.c").exists(), "legacy ui/button.c must be deleted")
        manifest = ui_sources.load_ui_sources(ROOT / "ui", ROOT / "parts.json")
        for rel in ("controls/button.c", "controls/toggle.c", "controls/textbox.c", "controls/listview.c"):
            self.assertIn(rel, manifest["portable"], f"{rel} must be classified as portable in ui/sources.json")
        self.assertTrue((BUILD / "test" / "test-controls.exe").is_file(), "test-controls.exe must be built")
        self.assertTrue((BUILD / "gallery.exe").is_file(), "Tier 2 gallery.exe must be built")

    @unittest.skipUnless(os.name == "nt", "Windows execution of test-controls.exe and gallery.exe")
    def test_first_four_controls_and_gallery_walk_on_windows(self):
        import private_desktop
        tc = private_desktop.run(
            [str(BUILD / "test" / "test-controls.exe")],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(tc.returncode, 0, tc.stdout + tc.stderr)
        self.assertIn("test-controls: ok", tc.stdout)

        gw = private_desktop.run(
            [str(BUILD / "gallery.exe"), "--walk"],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(gw.returncode, 0, gw.stdout + gw.stderr)
        self.assertIn("gallery --walk: ok", gw.stdout)

        gof = private_desktop.run(
            [str(BUILD / "gallery.exe"), "--one-frame"],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(gof.returncode, 0, gof.stdout + gof.stderr)

        caption = private_desktop.run(
            [str(BUILD / "gallery.exe"), "--title-bar", "--walk-caption", "--one-frame"],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(caption.returncode, 0, caption.stdout + caption.stderr)
        self.assertIn("gallery --title-bar: ok", caption.stdout)
        self.assertIn("gallery --walk-caption: ok", caption.stdout)


class HostEngineInterface(unittest.TestCase):
    """D06 T01 s1: standalone ui/engine.h, abi/engine.json contract, zero transitive engine headers in controls, and two-engine proof."""

    @staticmethod
    def _can_run_win_exe():
        if os.name == "nt":
            return True
        try:
            return "microsoft" in Path("/proc/version").read_text(encoding="utf-8", errors="ignore").lower()
        except OSError:
            return False

    @staticmethod
    def _clang():
        return next(c for c in (LLVM / f"x86_64-w64-mingw32-clang{EXE}", LLVM / f"clang{EXE}") if c.is_file())

    @staticmethod
    def _clangxx():
        return next(c for c in (LLVM / f"x86_64-w64-mingw32-clang++{EXE}", LLVM / f"clang++{EXE}") if c.is_file())

    @staticmethod
    def _nm():
        return next(c for c in (LLVM / f"llvm-nm{EXE}", LLVM / f"x86_64-w64-mingw32-nm{EXE}") if c.is_file())

    @staticmethod
    def _defined_engine_symbols(nm_tool: Path, obj: Path) -> set[str]:
        r = subprocess.run([str(nm_tool), "--defined-only", "--extern-only", str(obj)], capture_output=True, text=True, check=True, timeout=30)
        out = set()
        for line in r.stdout.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] in ("T", "D", "R"):
                sym = parts[2]
                if sym.startswith("im_engine_"):
                    out.add(sym)
        return out

    @staticmethod
    def _parse_header_engine_signatures(cc: Path, header_path: Path) -> dict[str, tuple[str, list[str]]]:
        r = subprocess.run(
            [str(cc), "-std=gnu23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
             "-Xclang", "-ast-dump=json", "-fsyntax-only", "-x", "c", str(header_path)],
            capture_output=True, text=True, check=True, timeout=60,
        )
        ast = json.loads(r.stdout)
        sigs: dict[str, tuple[str, list[str]]] = {}
        for node in ast.get("inner", []):
            if node.get("kind") != "FunctionDecl":
                continue
            name = node.get("name", "")
            if not name.startswith("im_engine_"):
                continue
            qt = node.get("type", {}).get("qualType", "")
            # Split "<ret> (<params>)" cleanly.
            lp = qt.find("(")
            rp = qt.rfind(")")
            ret = qt[:lp].strip()
            pstr = qt[lp + 1:rp].strip()
            params = [] if (not pstr or pstr == "void") else [p.strip() for p in pstr.split(",")]
            sigs[name] = (ret, params)
        return sigs

    def test_engine_json_header_and_provider_contract(self):
        cc = self._clang()
        nm = self._nm()
        spec = json.loads((ROOT / "abi" / "engine.json").read_text(encoding="utf-8"))
        self.assertEqual(spec["header"], "ui/engine.h")
        self.assertEqual(spec["state_storage"]["bytes"], 7680)
        self.assertEqual(spec["state_storage"]["align"], 8)
        self.assertEqual(spec["state_storage"]["words"], 960)

        # Validate non-empty OS-beyond inventory.
        beyond = {item["subsystem"]: item for item in spec.get("os_beyond", [])}
        for req in ("element_tree", "layout", "input_and_focus", "frame_and_animation", "automation", "host_services"):
            self.assertIn(req, beyond, f"abi/engine.json os_beyond missing subsystem {req}")
            self.assertTrue(beyond[req].get("description"), f"os_beyond.{req} missing description")

        # 1. Exact agreement (names + signatures) between ui/engine.h and abi/engine.json.
        header_sigs = self._parse_header_engine_signatures(cc, ROOT / "ui" / "engine.h")
        json_sigs = {f["name"]: (f["return_type"], list(f["params"])) for f in spec["functions"]}
        self.assertEqual(header_sigs, json_sigs, "ui/engine.h signatures must match abi/engine.json exactly")
        declared_names = set(json_sigs.keys())

        # 2. Compiler-derived transitive include check on controls: zero forbidden engine headers.
        forbidden = set(spec["forbidden_control_headers"])
        controls = [
            ROOT / "ui" / "controls" / "button.c",
            ROOT / "ui" / "controls" / "toggle.c",
            ROOT / "ui" / "controls" / "textbox.c",
            ROOT / "ui" / "controls" / "listview.c",
            ROOT / "ui" / "controls" / "title_bar.c",
        ]
        def deps_of(src_path: Path, extra_inc=()):
            cmd = [str(cc), "-MM", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"), "-I", str(ROOT / "parts" / "unicode")]
            for inc in extra_inc:
                cmd += ["-I", str(inc)]
            cmd.append(str(src_path))
            mr = subprocess.run(cmd, capture_output=True, text=True, check=True, timeout=30)
            toks = mr.stdout.replace("\\\n", " ").split()
            return {Path(t).name for t in toks[1:]}

        for ctrl in controls:
            found_bad = deps_of(ctrl) & forbidden
            self.assertEqual(found_bad, set(), f"{ctrl.name} transitively includes forbidden engine headers: {found_bad}")

        with tempfile.TemporaryDirectory(prefix="eng_contract_") as td:
            tdp = Path(td)

            # Planted-fault 1a (direct include) and 1b (indirect include) of a forbidden engine header must be caught by clang -MM.
            direct_bad = tdp / "direct_bad_ctrl.c"
            direct_bad.write_text('#include "tree.h"\n', encoding="utf-8")
            self.assertTrue(bool(deps_of(direct_bad) & forbidden), "planted direct include must be caught")

            (tdp / "sneaky_helper.h").write_text('#include "tree.h"\n', encoding="utf-8")
            bad_ctrl = tdp / "bad_ctrl.c"
            bad_ctrl.write_text('#include "sneaky_helper.h"\n', encoding="utf-8")
            self.assertTrue(bool(deps_of(bad_ctrl, extra_inc=(tdp,)) & forbidden), "planted indirect include must be caught")

            # Storage layout assertions generated directly from abi/engine.json (bound to compiled ui/engine.h in C23 and C++23).
            st_bytes = spec["state_storage"]["bytes"]
            st_align = spec["state_storage"]["align"]
            st_words = spec["state_storage"]["words"]
            cxx = self._clangxx()
            layout_c = tdp / "layout_check.c"
            layout_c.write_text(
                '#include "engine.h"\n'
                f'_Static_assert(sizeof(im_engine_state) == {st_bytes}u, "bytes drift");\n'
                f'_Static_assert(_Alignof(im_engine_state) == {st_align}u, "align drift");\n'
                f'_Static_assert(IM_ENGINE_STATE_WORDS == {st_words}u, "words drift");\n',
                encoding="utf-8",
            )
            rlc = subprocess.run([str(cc), "-std=gnu23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                                  "-fsyntax-only", str(layout_c)], capture_output=True, text=True, timeout=30)
            self.assertEqual(rlc.returncode, 0, rlc.stdout + rlc.stderr)
            layout_cpp = tdp / "layout_check.cpp"
            layout_cpp.write_text(
                '#include "engine.h"\n'
                f'static_assert(sizeof(im_engine_state) == {st_bytes}u);\n'
                f'static_assert(alignof(im_engine_state) == {st_align}u);\n'
                f'static_assert(IM_ENGINE_STATE_WORDS == {st_words}u);\n',
                encoding="utf-8",
            )
            rlx = subprocess.run([str(cxx), "-std=c++23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                                  "-fsyntax-only", str(layout_cpp)], capture_output=True, text=True, timeout=30)
            self.assertEqual(rlx.returncode, 0, rlx.stdout + rlx.stderr)

            # Planted storage-layout mutation: bumping IM_ENGINE_STATE_WORDS 960 -> 961 must fail the JSON-generated check.
            mut_inc = tdp / "mut_ui"
            mut_inc.mkdir()
            (mut_inc / "engine.h").write_text(
                (ROOT / "ui" / "engine.h").read_text(encoding="utf-8").replace(
                    f"#define IM_ENGINE_STATE_WORDS {st_words}u",
                    f"#define IM_ENGINE_STATE_WORDS {st_words + 1}u",
                    1,
                ),
                encoding="utf-8",
            )
            rlm = subprocess.run([str(cxx), "-std=c++23", "-I", str(mut_inc), "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                                  "-fsyntax-only", str(layout_cpp)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(rlm.returncode, 0, "storage layout mutation (960 -> 961 words) must fail JSON-bound assertion")

            # 3. Compile both providers (engine_kit.c and portable engine_alt.c) and verify exact exported im_engine_* set.
            kit_obj = tdp / "engine_kit.o"
            alt_obj = tdp / "engine_alt.o"
            c_flags = [
                "-std=gnu23", "-ffreestanding", "-O2", "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"), "-I", str(ROOT / "tests" / "fixtures"),
            ]
            rk = subprocess.run([str(cc), *c_flags, "-c", str(ROOT / "ui" / "engine_kit.c"), "-o", str(kit_obj)],
                                capture_output=True, text=True, timeout=30)
            self.assertEqual(rk.returncode, 0, rk.stdout + rk.stderr)
            ra = subprocess.run([str(cc), *c_flags, "-msoft-float", "-mno-sse", "-mno-sse2",
                                 "-c", str(ROOT / "tests" / "fixtures" / "engine_alt.c"), "-o", str(alt_obj)],
                                capture_output=True, text=True, timeout=30)
            self.assertEqual(ra.returncode, 0, ra.stdout + ra.stderr)

            self.assertEqual(self._defined_engine_symbols(nm, kit_obj), declared_names, "engine_kit.c exports must match abi/engine.json")
            self.assertEqual(self._defined_engine_symbols(nm, alt_obj), declared_names, "engine_alt.c exports must match abi/engine.json")

            # Portable dependency check on engine_alt.o: undefined symbols must be strictly within the permitted portable surface.
            permitted_undef = {
                "im_accent_fill_palette", "im_brush_over", "im_fill_argb", "im_stroke_argb", "im_theme_values", "im_value",
                "memcpy", "memmove", "memset", "memcmp", "___chkstk_ms",
            }
            def undef_symbols(obj: Path) -> set[str]:
                ur = subprocess.run([str(nm), "-u", str(obj)], capture_output=True, text=True, check=True, timeout=30)
                return {line.split()[-1] for line in ur.stdout.splitlines() if line.strip()}

            alt_bad_undef = undef_symbols(alt_obj) - permitted_undef
            self.assertEqual(alt_bad_undef, set(), f"engine_alt.o has forbidden undefined symbols: {alt_bad_undef}")

            # Planted forbidden dependency in engine_alt.c must be rejected by undefined-symbol audit.
            alt_text = (ROOT / "tests" / "fixtures" / "engine_alt.c").read_text(encoding="utf-8")
            forb_src = tdp / "alt_forbidden_dep.c"
            forb_src.write_text(alt_text + "\nextern void forbidden_os_call(void);\nvoid alt_forb_probe(void) { forbidden_os_call(); }\n", encoding="utf-8")
            forb_obj = tdp / "alt_forbidden_dep.o"
            subprocess.run([str(cc), *c_flags, "-c", str(forb_src), "-o", str(forb_obj)],
                           capture_output=True, text=True, check=True, timeout=30)
            self.assertTrue(bool(undef_symbols(forb_obj) - permitted_undef), "planted forbidden external call must be caught")

            # Planted-fault 2 (missing export) and 3 (extra undeclared export) on engine_alt.c.
            missing_src = tdp / "alt_missing.c"
            missing_src.write_text(
                alt_text.replace("bool im_engine_node_is_rtl(const im_node *node)", "static bool im_engine_node_is_rtl_hidden(const im_node *node)"),
                encoding="utf-8",
            )
            missing_obj = tdp / "alt_missing.o"
            subprocess.run([str(cc), *c_flags, "-Wno-unused-function", "-c", str(missing_src), "-o", str(missing_obj)],
                           capture_output=True, text=True, check=True, timeout=30)
            self.assertNotEqual(self._defined_engine_symbols(nm, missing_obj), declared_names, "missing export must be detected")

            extra_src = tdp / "alt_extra.c"
            extra_src.write_text(alt_text + "\nvoid im_engine_undeclared_extra(void) {}\n", encoding="utf-8")
            extra_obj = tdp / "alt_extra.o"
            subprocess.run([str(cc), *c_flags, "-c", str(extra_src), "-o", str(extra_obj)],
                           capture_output=True, text=True, check=True, timeout=30)
            self.assertNotEqual(self._defined_engine_symbols(nm, extra_obj), declared_names, "extra undeclared export must be detected")

            # Planted-fault 4 (signature mismatch) must fail compilation against ui/engine.h.
            bad_sig_src = tdp / "alt_bad_sig.c"
            bad_sig_src.write_text('#include "engine.h"\nint im_engine_states_go_to(im_engine_state *sm, int wrong) { (void)sm; return wrong; }\n', encoding="utf-8")
            rbs = subprocess.run([str(cc), *c_flags, "-c", str(bad_sig_src), "-o", str(tdp / "alt_bad_sig.o")],
                                 capture_output=True, text=True, timeout=30)
            self.assertNotEqual(rbs.returncode, 0, "signature mismatch against ui/engine.h must fail compilation")

    @unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
    def test_controls_run_on_both_kit_and_alternate_engine_and_cxx23(self):
        cc = self._clang()
        cxx = self._clangxx()
        c_flags = [
            "-std=gnu23", "-O2", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
            "-I", str(ROOT / "parts" / "unicode"), "-I", str(ROOT / "tests" / "fixtures"),
        ]
        # Non-engine portable UI translation units (ZERO kit engine files: no tree/layout/states/resources/focus/input/host/frame/dirty/animate/transition/engine_kit).
        non_engine_ui = [
            "accent.c", "bidi.c", "breaks.c", "caret.c", "clip.c", "draw.c", "fallback.c", "font.c", "font_variable.c", "fontset.c",
            "glyphs.c", "gpos.c", "gradient.c", "gsub.c", "icon.c", "icon_data.c", "layer.c",
            "paragraph.c", "path.c", "peer.c", "peer_events.c", "peer_name.c", "peer_patterns.c", "picture.c",
            "text.c", "theme.c", "theme_data.c", "transform.c",
        ]
        control_srcs = [
            ROOT / "ui" / "controls" / "button.c",
            ROOT / "ui" / "controls" / "toggle.c",
            ROOT / "ui" / "controls" / "textbox.c",
            ROOT / "ui" / "controls" / "listview.c",
            ROOT / "ui" / "controls" / "title_bar.c",
        ]

        with tempfile.TemporaryDirectory(prefix="eng_two_") as td:
            tdp = Path(td)
            # Compile controls and shared test suite ONCE into object files.
            ctrl_objs = []
            for src in control_srcs:
                obj = tdp / (src.stem + ".o")
                r = subprocess.run([str(cc), *c_flags, "-c", str(src), "-o", str(obj)], capture_output=True, text=True, timeout=30)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                ctrl_objs.append(str(obj))
            suite_obj = tdp / "test_engine_controls.o"
            rs = subprocess.run([str(cc), *c_flags, "-c", str(ROOT / "tests" / "fixtures" / "test_engine_controls.c"), "-o", str(suite_obj)],
                                capture_output=True, text=True, timeout=30)
            self.assertEqual(rs.returncode, 0, rs.stdout + rs.stderr)

            # 1. Link and run on the KIT engine.
            kit_exe = tdp / "controls_on_kit.exe"
            rk = subprocess.run(
                [str(cc), *c_flags, str(suite_obj), *ctrl_objs,
                 str(ROOT / "tests" / "fixtures" / "engine_kit_test.c"),
                 str(BUILD / "libImpossibleUI.a"), str(BUILD / "libImpossibleParts.a"),
                 "-o", str(kit_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rk.returncode, 0, rk.stdout + rk.stderr)
            run_kit = private_desktop.run([str(kit_exe)], cwd=str(ROOT), capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(run_kit.returncode, 0, run_kit.stdout + run_kit.stderr)
            self.assertIn("test-engine-controls: ok", run_kit.stdout)

            # 2. Link and run the EXACT SAME control object files on the INDEPENDENT SECOND engine (zero kit engine objects!).
            non_eng_objs = []
            for rel in non_engine_ui:
                obj = tdp / (Path(rel).stem + "_ne.o")
                r = subprocess.run([str(cc), *c_flags, "-c", str(ROOT / "ui" / rel), "-o", str(obj)], capture_output=True, text=True, timeout=30)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                non_eng_objs.append(str(obj))

            alt_exe = tdp / "controls_on_alt.exe"
            ra = subprocess.run(
                [str(cc), *c_flags, str(suite_obj), *ctrl_objs,
                 str(ROOT / "tests" / "fixtures" / "engine_alt.c"), *non_eng_objs,
                 str(BUILD / "libImpossibleParts.a"),
                 "-o", str(alt_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(ra.returncode, 0, ra.stdout + ra.stderr)
            run_alt = private_desktop.run([str(alt_exe)], cwd=str(ROOT), capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
            self.assertEqual(run_alt.returncode, 0, run_alt.stdout + run_alt.stderr)
            self.assertIn("test-engine-controls: ok", run_alt.stdout)

            # 3. Planted behavioural mutations: all symbols present with exact signatures, but
            #    (a) focus visual suppressed, or (b) OnContent/MultiSelect/DataPlaceholder states suppressed -> both must FAIL.
            for macro, label in (
                ("-DALT_ENGINE_PLANT_BAD_STATE", "focus-visual suppression"),
                ("-DALT_ENGINE_PLANT_BAD_CONTENT", "content/multi-select/placeholder suppression"),
            ):
                bad_alt_exe = tdp / f"controls_on_alt_{macro[2:]}.exe"
                rb = subprocess.run(
                    [str(cc), *c_flags, macro, str(suite_obj), *ctrl_objs,
                     str(ROOT / "tests" / "fixtures" / "engine_alt.c"), *non_eng_objs,
                     str(BUILD / "libImpossibleParts.a"),
                     "-o", str(bad_alt_exe)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(rb.returncode, 0, rb.stdout + rb.stderr)
                run_bad = private_desktop.run([str(bad_alt_exe)], cwd=str(ROOT), capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30)
                self.assertNotEqual(run_bad.returncode, 0, f"behavioural mutation ({label}) in second engine must fail four-control suite")

            # 4. Standalone C++23 consumer linked against BOTH kit engine and alternate engine.
            cxx_src = tdp / "engine_cxx23.cpp"
            cxx_src.write_text(
                '#include <cstddef>\n'
                '#include "engine.h"\n'
                '#include "controls/button.h"\n'
                '#include "controls/title_bar.h"\n'
                '#include <initializer_list>\n'
                'static_assert(sizeof(im_engine_state) == IM_ENGINE_STATE_BYTES);\n'
                'static_assert(alignof(im_engine_state) == IM_ENGINE_STATE_ALIGN);\n'
                'int main() {\n'
                '    if (!im_engine_state_validate(sizeof(im_engine_state), alignof(im_engine_state))) return 1;\n'
                '    if (im_engine_state_validate(16u, alignof(im_engine_state))) return 2;\n'
                '    im_palette pal{}; pal.theme = IM_DARK;\n'
                '    im_button btn{};\n'
                '    im_button_init(&btn, IM_BUTTON, &pal);\n'
                '    im_button_destroy(&btn);\n'
                '    im_title_bar bar{}; im_title_bar_init(&bar);\n'
                '    im_title_bar_options o{}; o.text_scale = 100; o.width = 480 * IM_ONE; o.back = true;\n'
                '    if (!im_title_bar_update(&bar, &o, 0) || bar.layout.height != 32 * IM_ONE) return 3;\n'
                '    o.left.present = true; o.pane = true; o.back = false;\n'
                '    if (!im_title_bar_update(&bar, &o, 1) || bar.layout.height != 48 * IM_ONE) return 4;\n'
                '    if (im_title_bar_tooltip(&bar, IM_TITLE_BACK) || !im_title_bar_tooltip(&bar, IM_TITLE_PANE)) return 5;\n'
                '    o.right = {true, 64 * IM_ONE, 32 * IM_ONE}; o.left = o.right; o.content = o.right;\n'
                '    o.icon = IM_ICON_CALCULATOR; o.name = "Window"; o.back = true; o.back_disabled = true;\n'
                '    if (!im_title_bar_update(&bar, &o, 2)) return 6;\n'
                '    for (auto part : {IM_TITLE_LEFT, IM_TITLE_RIGHT, IM_TITLE_CONTENT, IM_TITLE_ICON})\n'
                '        if (bar.layout.parts[part].right <= bar.layout.parts[part].left) return 7;\n'
                '    int calls = 0; bar.ctx = &calls;\n'
                '    bar.request = [](im_title_part p, void *ctx) { *static_cast<int *>(ctx) += p == IM_TITLE_PANE ? 1 : 100; };\n'
                '    im_input_event key{}; key.kind = IM_INPUT_KEY_DOWN; key.key = IM_VK_TAB;\n'
                '    if (!im_title_bar_input(&bar, &key, IM_ONE) || bar.focus != IM_TITLE_PANE) return 8;\n'
                '    if (!im_title_bar_activate(&bar) || calls != 1) return 9;\n'
                '    o.pane = false; o.name = "Changed";\n'
                '    if (!im_title_bar_update(&bar, &o, 3) || im_title_bar_activate(&bar) || calls != 1) return 10;\n'
                '    im_title_bar_destroy(&bar);\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            cxx_kit = tdp / "engine_cxx23_kit.exe"
            rck = subprocess.run(
                [str(cxx), "-std=c++23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                 str(cxx_src), str(BUILD / "libImpossibleUI.a"), str(BUILD / "libImpossibleParts.a"), "-o", str(cxx_kit)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rck.returncode, 0, rck.stdout + rck.stderr)
            self.assertEqual(subprocess.run([str(cxx_kit)], cwd=str(ROOT), capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30).returncode, 0)

            alt_c_obj = tdp / "engine_alt_c.o"
            rc_alt = subprocess.run([str(cc), *c_flags, "-c", str(ROOT / "tests" / "fixtures" / "engine_alt.c"), "-o", str(alt_c_obj)],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(rc_alt.returncode, 0, rc_alt.stdout + rc_alt.stderr)
            cxx_alt = tdp / "engine_cxx23_alt.exe"
            rca = subprocess.run(
                [str(cxx), "-std=c++23", "-I", str(ROOT / "include"), "-I", str(ROOT / "ui"),
                 str(cxx_src), *ctrl_objs, str(alt_c_obj), *non_eng_objs,
                 str(BUILD / "libImpossibleParts.a"), "-o", str(cxx_alt)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rca.returncode, 0, rca.stdout + rca.stderr)
            self.assertEqual(subprocess.run([str(cxx_alt)], cwd=str(ROOT), capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30).returncode, 0)


class ControlsContractTests(unittest.TestCase):
    """Unconditional verification for D05 T01 S1: pinned inventory, control contract, scaffolding, WinUI coverage, and OS roadmap mapping."""

    def _copy_todo_tree(self, dst_root: Path) -> None:
        shutil.copytree(ROOT / "todo", dst_root / "todo")

    def test_inventory_passes_and_refuses_byte_provenance_record_and_derived_faults(self):
        rc = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "inventory.py"), "--check"],
            cwd=str(ROOT), capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
        self.assertIn("855 records", rc.stdout)

        with tempfile.TemporaryDirectory() as td:
            tr = Path(td)
            shutil.copy2(ROOT / "inventory.json", tr / "inventory.json")
            shutil.copytree(ROOT / "docs" / "inventory", tr / "docs" / "inventory")
            self._copy_todo_tree(tr)

            # SDK-only checkout (no ../OS) passes offline.
            r0 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "inventory.py"), "--root", str(tr), "--check"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(r0.returncode, 0, r0.stdout + r0.stderr)

            # Fault 1: flip a single byte in controls.md -> refused.
            ctrl_md = tr / "docs" / "inventory" / "controls.md"
            orig = ctrl_md.read_bytes()
            mut = orig[:-1] + (b"X" if orig[-1:] != b"X" else b"Y")
            ctrl_md.write_bytes(mut)
            r1 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "inventory.py"), "--root", str(tr), "--check"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r1.returncode, 0, "changed byte in inventory file must be refused")
            self.assertIn("sha256 mismatch", r1.stderr)

            # Fault 2: changed source WITH refreshed manifest digest -> refused by independent provenance anchor.
            inv = json.loads((tr / "inventory.json").read_text(encoding="utf-8"))
            inv["files"]["docs/inventory/controls.md"]["sha256"] = hashlib.sha256(mut).hexdigest()
            (tr / "inventory.json").write_text(json.dumps(inv, indent=2) + "\n", encoding="utf-8")
            r2 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "inventory.py"), "--root", str(tr), "--check"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r2.returncode, 0, "changed source with refreshed manifest must fail provenance check")
            self.assertIn("provenance sha256 mismatch", r2.stderr)
            ctrl_md.write_bytes(orig)
            shutil.copy2(ROOT / "inventory.json", tr / "inventory.json")

            # Fault 3: drop one qualified record (controls:Button while classic-controls:Button stays) -> refused.
            inv = json.loads((tr / "inventory.json").read_text(encoding="utf-8"))
            self.assertIn("controls:Button", inv["records"])
            self.assertIn("classic-controls:Button", inv["records"])
            inv["records"].pop("controls:Button")
            (tr / "inventory.json").write_text(json.dumps(inv, indent=2) + "\n", encoding="utf-8")
            r3 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "inventory.py"), "--root", str(tr), "--check"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r3.returncode, 0, "dropped qualified record must be refused")
            self.assertIn("controls:Button", r3.stderr)
            shutil.copy2(ROOT / "inventory.json", tr / "inventory.json")

            # Fault 3b: set controls:Button.section to null or substitute a wrong section -> refused.
            for bad_sec in (None, "D05 T01 §9"):
                inv = json.loads((tr / "inventory.json").read_text(encoding="utf-8"))
                inv["records"]["controls:Button"]["section"] = bad_sec
                (tr / "inventory.json").write_text(json.dumps(inv, indent=2) + "\n", encoding="utf-8")
                rb = subprocess.run(
                    [sys.executable, str(ROOT / "tools" / "inventory.py"), "--root", str(tr), "--check"],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertNotEqual(rb.returncode, 0, f"mutated controls:Button section={bad_sec!r} must be refused")
                self.assertIn("controls:Button", rb.stderr)
            shutil.copy2(ROOT / "inventory.json", tr / "inventory.json")

            # Fault 4: alter a derived motion value in states-metrics-motions.json with refreshed manifest -> refused.
            smm_path = tr / "docs" / "inventory" / "states-metrics-motions.json"
            smm = json.loads(smm_path.read_text(encoding="utf-8"))
            smm["motions"]["fast"] = 9999
            smm_bytes = (json.dumps(smm, indent=2, sort_keys=True) + "\n").encode("utf-8")
            smm_path.write_bytes(smm_bytes)
            inv = json.loads((tr / "inventory.json").read_text(encoding="utf-8"))
            inv["files"]["docs/inventory/states-metrics-motions.json"]["sha256"] = hashlib.sha256(smm_bytes).hexdigest()
            inv["files"]["docs/inventory/states-metrics-motions.json"]["bytes"] = len(smm_bytes)
            (tr / "inventory.json").write_text(json.dumps(inv, indent=2) + "\n", encoding="utf-8")
            r4 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "inventory.py"), "--root", str(tr), "--check"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r4.returncode, 0, "changed derived motion value must fail offline rederivation")
            self.assertIn("drifted from pinned sources", r4.stderr)

            # Fault 5 (Findings #1 & #2): real successful sync_inventory against a local Git repo passes check_inventory,
            # and an interrupted/failing mid-commit refresh restores existing inventory files via on-disk backup journal.
            shutil.copy2(ROOT / "inventory.json", tr / "inventory.json")
            shutil.copy2(ROOT / "docs" / "inventory" / "states-metrics-motions.json", smm_path)
            before_inv = (tr / "inventory.json").read_bytes()
            before_ctrl = (tr / "docs" / "inventory" / "controls.md").read_bytes()
            import inventory as _inv_mod
            fake_os = tr / "fake_os"
            fake_os.mkdir(parents=True, exist_ok=True)
            for dest_rel, src_rel in _inv_mod.PINNED_SOURCES.items():
                sp = fake_os / src_rel
                sp.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / dest_rel, sp)
            subprocess.run(["git", "-C", str(fake_os), "init", "-q"], check=True, capture_output=True)
            subprocess.run(["git", "-C", str(fake_os), "add", "-A"], check=True, capture_output=True)
            subprocess.run(
                ["git", "-C", str(fake_os), "-c", "user.name=T", "-c", "user.email=t@t", "commit", "-q", "-m", "pin"],
                check=True, capture_output=True,
            )
            fake_sha = subprocess.run(
                ["git", "-C", str(fake_os), "rev-parse", "HEAD"], check=True, capture_output=True, text=True
            ).stdout.strip()
            with mock.patch.object(_inv_mod, "DEFAULT_PIN_COMMIT", fake_sha):
                _inv_mod.sync_inventory(tr, fake_os, fake_sha)
                self.assertEqual(_inv_mod.check_inventory(tr), [])
                # Seed a distinguishable pre-refresh sentinel byte in controls.md and simulate a mid-commit
                # failure on the 2nd destination replacement: rollback must restore the exact sentinel!
                ctrl_path = tr / "docs" / "inventory" / "controls.md"
                sentinel = b"SENTINEL-PRE-REFRESH-CONTROLS\n"
                ctrl_path.write_bytes(sentinel)
                orig_replace = os.replace
                fail_once = [True]
                def _fail_second_target(src, dst):
                    if fail_once[0] and str(dst).endswith("tokens.json"):
                        fail_once[0] = False
                        raise OSError("simulated sharing violation on tokens.json")
                    return orig_replace(src, dst)
                with mock.patch.object(_inv_mod.os, "replace", side_effect=_fail_second_target):
                    with self.assertRaises(OSError):
                        _inv_mod.sync_inventory(tr, fake_os, fake_sha)
                self.assertEqual(ctrl_path.read_bytes(), sentinel, "rollback must restore distinguishable pre-refresh sentinel")
                # Persistent lock on tokens.json during BOTH commit and rollback: controls.md STILL restores immediately
                # and the journal retains tokens.json so a follow-up recover_inventory finishes cleanly!
                ctrl_path.write_bytes(sentinel)
                def _persistent_lock_tokens(src, dst):
                    if str(dst).endswith("tokens.json"):
                        raise OSError("persistent sharing violation on tokens.json")
                    return orig_replace(src, dst)
                with mock.patch.object(_inv_mod.os, "replace", side_effect=_persistent_lock_tokens):
                    with self.assertRaises(OSError):
                        _inv_mod.sync_inventory(tr, fake_os, fake_sha)
                self.assertEqual(ctrl_path.read_bytes(), sentinel, "controls.md must restore even when tokens.json stays locked")
                self.assertTrue((tr / ".im_inventory_journal.json").is_file(), "journal must persist for locked file")
                self.assertTrue(_inv_mod.recover_inventory(tr), "follow-up recover_inventory must complete cleanly")
                self.assertFalse((tr / ".im_inventory_journal.json").is_file())
                # Restore valid controls.md and verify sync_inventory succeeds end-to-end.
                _inv_mod.sync_inventory(tr, fake_os, fake_sha)
                self.assertEqual(_inv_mod.check_inventory(tr), [])
            with self.assertRaises(Exception):
                _inv_mod.sync_inventory(tr, tr / "nonexistent_os_repo", _inv_mod.DEFAULT_PIN_COMMIT)
            self.assertEqual((tr / "docs" / "inventory" / "controls.md").read_bytes(), before_ctrl)

    def test_gallery_function_with_inspection_callback(self):
        from check_control import find_c_func_body
        signature = "bool gallery_page_bar(int x, bool (*inspect)(bar *))"
        self.assertIsNone(find_c_func_body(signature + "; void next(void) { init(); }", "gallery_page_bar"))
        self.assertEqual(find_c_func_body(signature + " { init(); }", "gallery_page_bar"), " init(); ")

    def test_new_control_passes_structure_fails_first_test_and_check_control_catches_each_removed_point(self):
        # Repository-wide --all audit passes on the real tree.
        r_all = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "check_control.py"), "--all"],
            cwd=str(ROOT), capture_output=True, text=True, timeout=240,
        )
        self.assertEqual(r_all.returncode, 0, r_all.stdout + r_all.stderr)
        self.assertIn("controls audit ok:", r_all.stdout)

        # Finding #8: docs/control-contract.md documented points must match tools/check_control.py CONTRACT_POINTS 1:1.
        import check_control as _cc_mod
        contract_md = (ROOT / "docs" / "control-contract.md").read_text(encoding="utf-8")
        doc_points = [
            m.group(1).replace(" ", "_")
            for m in re.finditer(r"^- \*\*`([^`]+)`\*\*:", contract_md, flags=re.M)
        ]
        self.assertEqual(doc_points, list(_cc_mod.CONTRACT_POINTS), "docs/control-contract.md points must match CONTRACT_POINTS")

        with tempfile.TemporaryDirectory() as td:
            tr = Path(td)
            shutil.copy2(ROOT / "inventory.json", tr / "inventory.json")
            (tr / "docs").mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "docs" / "winui-coverage.json", tr / "docs" / "winui-coverage.json")
            (tr / "reference").mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "reference" / "package.json", tr / "reference" / "package.json")
            if (ROOT / "reference" / "templates").is_dir():
                shutil.copytree(ROOT / "reference" / "templates", tr / "reference" / "templates")
            if (ROOT / "tools" / "winui").is_dir():
                shutil.copytree(ROOT / "tools" / "winui", tr / "tools" / "winui")
            (tr / "icons").mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "icons" / "manifest.json", tr / "icons" / "manifest.json")
            shutil.copy2(ROOT / "icons" / "legacy-aliases.json", tr / "icons" / "legacy-aliases.json")
            (tr / "ui").mkdir(parents=True, exist_ok=True)
            for ui_hdr in (ROOT / "ui").glob("*.h"):
                shutil.copy2(ui_hdr, tr / "ui" / ui_hdr.name)
            shutil.copy2(ROOT / "ui" / "template_data.c", tr / "ui" / "template_data.c")
            for peer_c in ("peer.c", "peer_events.c", "peer_name.c", "peer_patterns.c"):
                shutil.copy2(ROOT / "ui" / peer_c, tr / "ui" / peer_c)

            r_new = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "new_control.py"), "sample_widget",
                 "--inventory-id", "controls:Button", "--template-key", "Button", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(r_new.returncode, 0, r_new.stdout + r_new.stderr)

            # Re-running new_control.py refuses overwrite without modifying existing files.
            c_path = tr / "ui" / "controls" / "sample_widget.c"
            orig_c = c_path.read_text(encoding="utf-8")
            r_dup = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "new_control.py"), "sample_widget",
                 "--inventory-id", "controls:Button", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r_dup.returncode, 0, "new_control.py must refuse overwriting an existing control")
            self.assertEqual(c_path.read_text(encoding="utf-8"), orig_c)

            # Dangling symlink at destination is refused atomically without creating sibling files.
            sym_h = tr / "ui" / "controls" / "sym_widget.h"
            if os.name != "nt":
                sym_h.symlink_to(tr / "does_not_exist.h")
                r_sym = subprocess.run(
                    [sys.executable, str(ROOT / "tools" / "new_control.py"), "sym_widget",
                     "--inventory-id", "controls:Button", "--root", str(tr)],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertNotEqual(r_sym.returncode, 0, "dangling symlink destination must be refused")
                self.assertFalse((tr / "ui" / "controls" / "sym_widget.c").exists())

            # Scaffold passes check_control.py 14/14 (which internally runs reference/run.py:load_case_specs).
            r_chk = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(r_chk.returncode, 0, r_chk.stdout + r_chk.stderr)
            self.assertIn("14 of 14 points", r_chk.stdout)

            # Finding #5 & #8: compiled_template fallback is refused for a control NOT in reference/package.json missing_controls,
            # accepted for data_grid WITHOUT borrowing another control's --inventory-id, passes check_missing_control_case(),
            # and conflicting dual manifests are refused.
            r_tpl_inelig = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "new_control.py"), "button_clone",
                 "--inventory-id", "controls:Button", "--template-key", "Button",
                 "--reference-mode", "compiled_template", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r_tpl_inelig.returncode, 0, "compiled_template must be refused for controls not in missing_controls")
            r_tpl = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "new_control.py"), "data_grid",
                 "--reference-mode", "compiled_template", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(r_tpl.returncode, 0, r_tpl.stdout + r_tpl.stderr)
            r_tchk = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "data_grid", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(r_tchk.returncode, 0, r_tchk.stdout + r_tchk.stderr)
            # Finding #1 (Round 1): KeyboardInterrupt during _write_exclusive must leave zero orphaned files so retry succeeds.
            import new_control as _nc_mod
            orig_fdopen = os.fdopen
            def _kb_interrupt_fdopen(fd, *args, **kwargs):
                os.close(fd)
                raise KeyboardInterrupt("simulated Ctrl-C during write")
            with mock.patch.object(_nc_mod.os, "fdopen", side_effect=_kb_interrupt_fdopen):
                with self.assertRaises(KeyboardInterrupt):
                    _nc_mod.scaffold_control(tr, "interrupted_widget", "controls:Button", "winui_package", "Button")
            self.assertFalse((tr / "ui" / "controls" / "interrupted_widget.h").exists(), "KeyboardInterrupt must not leave orphan .h")
            self.assertFalse((tr / "ui" / "controls" / "interrupted_widget.c").exists(), "KeyboardInterrupt must not leave orphan .c")
            # Gap 3 (scaffold-rollback-file-lock): lock on 2nd created file during rollback still cleans 1st file,
            # records locked file in cleanup journal, and follow-up scaffold recovers and succeeds once lock clears.
            orig_unlink = Path.unlink
            write_calls = [0]
            real_write_ex = _nc_mod._write_exclusive
            def _locked_unlink(self_p, *args, **kwargs):
                if self_p.name == "locked_widget.c":
                    raise OSError("simulated Windows sharing lock on locked_widget.c")
                return orig_unlink(self_p, *args, **kwargs)
            def _fail_third_w(path, content, created):
                write_calls[0] += 1
                if write_calls[0] == 3:
                    raise OSError("simulated failure on gallery file")
                return real_write_ex(path, content, created)
            write_calls[0] = 0
            with mock.patch.object(_nc_mod, "_write_exclusive", side_effect=_fail_third_w), \
                 mock.patch.object(Path, "unlink", _locked_unlink):
                with self.assertRaises(OSError):
                    _nc_mod.scaffold_control(tr, "locked_widget", "controls:Button", "winui_package", "Button")
            self.assertFalse((tr / "ui" / "controls" / "locked_widget.h").exists(), "1st file must still be cleaned when 2nd is locked")
            self.assertTrue((tr / ".im_scaffold_cleanup_locked_widget.json").is_file(), "cleanup journal must record locked file")
            # Lock cleared: follow-up scaffold_control recovers locked_widget.c and succeeds!
            recovered = _nc_mod.scaffold_control(tr, "locked_widget", "controls:Button", "winui_package", "Button")
            self.assertEqual(len(recovered), 5)
            self.assertFalse((tr / ".im_scaffold_cleanup_locked_widget.json").is_file())
            # Finding #3: eligible compiled_template control (data_grid) must pass its generated registry test!
            test_env_dg = os.environ.copy()
            if not (shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")):
                clang_cand = LLVM / ("clang.exe" if os.name == "nt" else "clang")
                if clang_cand.is_file():
                    test_env_dg["CC"] = str(clang_cand)
            r_dg_reg = subprocess.run(
                [sys.executable, "-m", "unittest", "discover", "-s", str(tr / "tests"), "-p", "test_control_data_grid.py",
                 "-k", "test_data_grid_template_in_registry"],
                capture_output=True, text=True, timeout=30, env=test_env_dg,
            )
            self.assertEqual(r_dg_reg.returncode, 0, r_dg_reg.stdout + r_dg_reg.stderr)
            # Finding #4: changing compiled_template binding consistently in both .h and .c to "Button" must fail check_control!
            dg_h = tr / "ui" / "controls" / "data_grid.h"
            dg_c = tr / "ui" / "controls" / "data_grid.c"
            dg_h_orig = dg_h.read_text(encoding="utf-8")
            dg_c_orig = dg_c.read_text(encoding="utf-8")
            dg_h.write_text(dg_h_orig.replace("DefaultDataGridStyle", "Button"), encoding="utf-8")
            dg_c.write_text(dg_c_orig.replace("DefaultDataGridStyle", "Button"), encoding="utf-8")
            r_dg_bad = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "data_grid", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r_dg_bad.returncode, 0, "swapping compiled_template key in both .h and .c must fail")
            self.assertIn("[template]", r_dg_bad.stderr)
            dg_h.write_text(dg_h_orig, encoding="utf-8")
            dg_c.write_text(dg_c_orig, encoding="utf-8")
            # Conflicting manifests (both reference/cases/data_grid.json and reference/template_cases/data_grid.json) must fail.
            dup_case = tr / "reference" / "cases" / "data_grid.json"
            shutil.copy2(tr / "reference" / "template_cases" / "data_grid.json", dup_case)
            r_dup = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "data_grid", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r_dup.returncode, 0, "conflicting cases/ and template_cases/ manifests must fail")
            dup_case.unlink()

            # Compiler-backed template registry regression (Findings #1, #2, #10):
            # 1) passes when sample_widget returns its own registered template ("Button");
            # 2) fails when returning an unregistered template ("AppBar");
            # 3) fails when returning a WRONG-but-registered template ("ToggleSwitch" != IM_SAMPLE_WIDGET_TEMPLATE_KEY "Button");
            # 4) deterministic init: pre-filling im_sample_widget with 0xA5 bytes yields visual_state == 0 after init.
            test_env = os.environ.copy()
            if not (shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")):
                clang_cand = LLVM / ("clang.exe" if os.name == "nt" else "clang")
                if clang_cand.is_file():
                    test_env["CC"] = str(clang_cand)
            r_tpl_ok = subprocess.run(
                [sys.executable, "-m", "unittest", "discover", "-s", str(tr / "tests"), "-p", "test_control_sample_widget.py",
                 "-k", "test_sample_widget_template_in_registry"],
                capture_output=True, text=True, timeout=30, env=test_env,
            )
            self.assertEqual(r_tpl_ok.returncode, 0, r_tpl_ok.stdout + r_tpl_ok.stderr)
            c_path.write_text(
                'static const char k_outside[] = "AppBar";\n'
                + orig_c.replace('return "Button";', 'return (1 ? k_outside : "Button");'),
                encoding="utf-8",
            )
            r_tpl_bad = subprocess.run(
                [sys.executable, "-m", "unittest", "discover", "-s", str(tr / "tests"), "-p", "test_control_sample_widget.py",
                 "-k", "test_sample_widget_template_in_registry"],
                capture_output=True, text=True, timeout=30, env=test_env,
            )
            self.assertNotEqual(r_tpl_bad.returncode, 0, "returning a template outside im_templates[] must fail compiled test")
            self.assertIn("AssertionError:", r_tpl_bad.stderr)
            c_path.write_text(
                orig_c.replace('return "Button";', 'return "ToggleSwitch";'),
                encoding="utf-8",
            )
            r_tpl_wrong = subprocess.run(
                [sys.executable, "-m", "unittest", "discover", "-s", str(tr / "tests"), "-p", "test_control_sample_widget.py",
                 "-k", "test_sample_widget_template_in_registry"],
                capture_output=True, text=True, timeout=30, env=test_env,
            )
            self.assertNotEqual(r_tpl_wrong.returncode, 0, "returning another control's registered template must fail compiled test")
            self.assertIn("AssertionError:", r_tpl_wrong.stderr)
            c_path.write_text(orig_c, encoding="utf-8")

            # Finding #10: deterministic init from pre-filled 0xA5 struct bytes.
            cc_bin = test_env.get("CC") or shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
            if cc_bin:
                init_drv = tr / "init_check.c"
                init_bin = tr / "init_check.bin"
                init_drv.write_text(
                    '#include <string.h>\n#include "ui/controls/sample_widget.h"\n'
                    'int main(void) { im_sample_widget ctl; memset(&ctl, 0xA5, sizeof(ctl)); '
                    'im_sample_widget_init(&ctl); return (ctl.visual_state == 0 && ctl.activated_count == 0) ? 0 : 1; }\n',
                    encoding="utf-8",
                )
                peer_srcs = [str(tr / "ui" / p) for p in ("peer.c", "peer_events.c", "peer_name.c", "peer_patterns.c")]
                r_ic = subprocess.run([cc_bin, "-I", str(tr), "-I", str(tr / "ui"), str(c_path), *peer_srcs, str(init_drv), "-o", str(init_bin)],
                                      capture_output=True, text=True, timeout=30)
                self.assertEqual(r_ic.returncode, 0, r_ic.stdout + r_ic.stderr)
                r_ir = subprocess.run([str(init_bin)], capture_output=True, text=True, timeout=30)
                self.assertEqual(r_ir.returncode, 0, "im_sample_widget_init must deterministically zero visual_state")

            # Generated C-executing test lives on normal unittest discovery path (tests/test_control_*.py):
            # 1) untouched stub fails with AssertionError;
            # 2) fake non-mutating stub ('return ctl->activated_count;') STILL fails;
            # 3) real state transition ('ctl->activated_count += 1; return ctl->activated_count;') passes.
            r_disc_red = subprocess.run(
                [sys.executable, "-m", "unittest", "discover", "-s", str(tr / "tests"), "-p", "test_control_sample_widget.py"],
                capture_output=True, text=True, timeout=30, env=test_env,
            )
            self.assertNotEqual(r_disc_red.returncode, 0, "newly scaffolded control test must fail red-first via discovery")
            self.assertIn("AssertionError:", r_disc_red.stderr)

            c_path.write_text(
                orig_c.replace("/* TODO: implement real sample_widget activation behaviour */\n    return 0;", "return ctl->activated_count;"),
                encoding="utf-8",
            )
            r_disc_fake = subprocess.run(
                [sys.executable, "-m", "unittest", "discover", "-s", str(tr / "tests"), "-p", "test_control_sample_widget.py"],
                capture_output=True, text=True, timeout=30, env=test_env,
            )
            self.assertNotEqual(r_disc_fake.returncode, 0, "non-mutating stub must still fail behavioural execution test")
            self.assertIn("AssertionError:", r_disc_fake.stderr)

            c_path.write_text(
                orig_c.replace("/* TODO: implement real sample_widget activation behaviour */\n    return 0;", "ctl->activated_count += 1;\n    return ctl->activated_count;"),
                encoding="utf-8",
            )
            r_disc_green = subprocess.run(
                [sys.executable, "-m", "unittest", "discover", "-s", str(tr / "tests"), "-p", "test_control_sample_widget.py"],
                capture_output=True, text=True, timeout=30, env=test_env,
            )
            self.assertEqual(r_disc_green.returncode, 0, r_disc_green.stdout + r_disc_green.stderr)
            c_path.write_text(orig_c, encoding="utf-8")

            # Removing each of the 14 mechanical points (including test_file) must fail naming [point].
            h_path = tr / "ui" / "controls" / "sample_widget.h"
            g_path = tr / "samples" / "gallery" / "sample_widget.c"
            j_path = tr / "reference" / "cases" / "sample_widget.json"
            t_path = tr / "tests" / "test_control_sample_widget.py"
            orig_h = h_path.read_text(encoding="utf-8")
            orig_g = g_path.read_text(encoding="utf-8")
            orig_j = j_path.read_text(encoding="utf-8")
            orig_t = t_path.read_text(encoding="utf-8")

            mutations = [
                # Finding #1: renaming test_* to helper_* disables unittest discovery while retaining registry tokens.
                ("template", lambda: t_path.write_text(orig_t.replace("def test_sample_widget_template_in_registry", "def helper_sample_widget_template_in_registry"), encoding="utf-8")),
                # Finding #3: deleting an entire declared state ("Disabled") while retaining 4 valid states must fail [states].
                ("states", lambda: j_path.write_text(json.dumps({"cases": [c for c in json.loads(orig_j)["cases"] if c["state"] != "Disabled"]}, indent=2) + "\n", encoding="utf-8")),
                ("keyboard", lambda: c_path.write_text(orig_c.replace("on_key", "handle_k"), encoding="utf-8")),
                ("pointer", lambda: c_path.write_text(orig_c.replace("on_pointer", "handle_p"), encoding="utf-8")),
                ("touch", lambda: c_path.write_text(orig_c.replace("on_touch", "handle_t"), encoding="utf-8")),
                ("pen", lambda: c_path.write_text(orig_c.replace("on_pen", "handle_stylus"), encoding="utf-8")),
                ("automation", lambda: h_path.write_text(orig_h.replace("controls:Button", "controls:MapControl"), encoding="utf-8")),
                ("mirroring", lambda: j_path.write_text(orig_j.replace("RightToLeft", "LeftToRight"), encoding="utf-8")),
                ("density", lambda: c_path.write_text(orig_c.replace("density", "spacing_mode"), encoding="utf-8")),
                ("themes", lambda: j_path.write_text(orig_j.replace('"theme": "Default"', '"theme": "Dark"'), encoding="utf-8")),
                ("text_size", lambda: j_path.write_text(orig_j.replace("3.0", "1.0"), encoding="utf-8")),
                ("gallery_page", lambda: g_path.write_text('#include "ui/controls/sample_widget.h"\nvoid gallery_page_sample_widget(void) {}\n', encoding="utf-8")),
                ("matrix_row", lambda: j_path.write_text(orig_j.replace('"id": "sample_widget-Normal-Dark",', ""), encoding="utf-8")),
                ("test_file", lambda: t_path.unlink()),
            ]
            for pt, mutate in mutations:
                c_path.write_text(orig_c, encoding="utf-8")
                h_path.write_text(orig_h, encoding="utf-8")
                g_path.write_text(orig_g, encoding="utf-8")
                j_path.write_text(orig_j, encoding="utf-8")
                t_path.write_text(orig_t, encoding="utf-8")
                mutate()
                rm = subprocess.run(
                    [sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertNotEqual(rm.returncode, 0, f"removing {pt} must fail check_control.py")
                self.assertIn(f"[{pt}]", rm.stderr, f"failure for {pt} must name [{pt}]: {rm.stderr}")

            # Finding #5 + Round 1 #3: class-level @unittest.skip, method-level @unittest.skip, or renaming activation test must fail.
            t_path.write_text(orig_t.replace("class TestControlSampleWidget", "@unittest.skip('pending')\nclass TestControlSampleWidget"), encoding="utf-8")
            r_csk = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_csk.returncode, 0, "class-level @unittest.skip must fail [template] and [test_file]")
            self.assertIn("[template]", r_csk.stderr)
            self.assertIn("[test_file]", r_csk.stderr)
            t_path.write_text(orig_t.replace("    def test_sample_widget_template_in_registry", "    @unittest.skip('pending')\n    def test_sample_widget_template_in_registry"), encoding="utf-8")
            r_sk = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_sk.returncode, 0, "@unittest.skip on registry test must fail [template]")
            self.assertIn("[template]", r_sk.stderr)
            t_path.write_text(orig_t.replace("def test_sample_widget_activation_implemented", "def helper_sample_widget_activation_implemented"), encoding="utf-8")
            # Reconciliation #1 + #2 redesign: unrelated passing assertion + early return before real
            # checks must fail BOTH [template] and [test_file] under mutation proof (no static token scanning).
            import check_control as _cc_mod
            fake_assert_early_ret = (
                "import unittest\n"
                "class TestEarly(unittest.TestCase):\n"
                "    def test_early_reg(self):\n"
                "        self.assertTrue(True)\n"
                "        return\n"
                "        self.assertTrue('im_template_sample_widget' and 'IM_SAMPLE_WIDGET_TEMPLATE_KEY' and 'im_templates' and 'IM_TEMPLATE_COUNT')\n"
                "    def test_early_beh(self):\n"
                "        self.assertTrue(True)\n"
                "        return\n"
                "        self.assertTrue('im_sample_widget_init')\n"
            )
            t_path.write_text(fake_assert_early_ret, encoding="utf-8")
            self.assertEqual(_cc_mod._check_control_test_file(fake_assert_early_ret, "sample_widget", test_path=t_path, root=tr), (False, False))
            r_fake_early = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=60)
            self.assertNotEqual(r_fake_early.returncode, 0, "unrelated assertTrue(True) + early return must fail check_control.py")
            self.assertIn("[template]", r_fake_early.stderr)
            self.assertIn("[test_file]", r_fake_early.stderr)
            # Reconciliation #5: C integer division truncates toward zero (not Python floor division).
            self.assertEqual(_cc_mod._eval_int_macro("39 - (39 - 40) / 2"), 39)
            h_path.write_text(orig_h.replace("#define IM_TOUCH_MIN_DIP 40", "#define IM_TOUCH_MIN_DIP (39 - (39 - 40) / 2)"), encoding="utf-8")
            t_path.write_text(orig_t, encoding="utf-8")
            r_div = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=60)
            self.assertNotEqual(r_div.returncode, 0, "C truncated 39-DIP touch expression must fail [touch]")
            self.assertIn("[touch]", r_div.stderr)
            h_path.write_text(orig_h, encoding="utf-8")
            # Reconciliation #6 + #7: abrupt process termination (os._exit) between scaffold file creations leaves
            # per-file sha256 journal on disk so follow-up recovery removes owned files and NEVER deletes
            # a pre-existing foreign file at a later destination.
            crash_code = (
                "import os, pathlib, sys\n"
                f"sys.path.insert(0, {str(ROOT / 'tools')!r})\n"
                "import new_control\n"
                "orig = new_control._write_exclusive\n"
                "n = [0]\n"
                "def _boom(path, content, created):\n"
                "    n[0] += 1\n"
                "    if n[0] == 2: os._exit(99)\n"
                "    return orig(path, content, created)\n"
                "new_control._write_exclusive = _boom\n"
                f"new_control.scaffold_control(pathlib.Path({str(tr)!r}), 'crash_widget', 'controls:Button', 'winui_package', 'Button')\n"
            )
            r_cr = subprocess.run([sys.executable, "-B", "-c", crash_code], capture_output=True, text=True, timeout=30)
            self.assertEqual(r_cr.returncode, 99)
            self.assertTrue((tr / "ui" / "controls" / "crash_widget.h").is_file())
            self.assertTrue((tr / ".im_scaffold_cleanup_crash_widget.json").is_file())
            rec_cr = _nc_mod.scaffold_control(tr, "crash_widget", "controls:Button", "winui_package", "Button")
            self.assertEqual(len(rec_cr), 5)
            self.assertFalse((tr / ".im_scaffold_cleanup_crash_widget.json").is_file())

            # Finding #7: pre-existing later destination must survive crash + recover_scaffold() untouched.
            foreign_g = tr / "samples" / "gallery" / "foreign_widget.c"
            foreign_g.parent.mkdir(parents=True, exist_ok=True)
            foreign_g.write_text("USER OWNED FOREIGN BYTES\n", encoding="utf-8")
            with self.assertRaises(FileExistsError):
                _nc_mod.scaffold_control(tr, "foreign_widget", "controls:Button", "winui_package", "Button")
            self.assertEqual(foreign_g.read_text(encoding="utf-8"), "USER OWNED FOREIGN BYTES\n")
            self.assertFalse((tr / ".im_scaffold_cleanup_foreign_widget.json").is_file())
            # Also simulate concurrent arrival of foreign_g between file 1 creation and crash on file 2:
            foreign_g.unlink()
            crash_foreign = (
                "import os, pathlib, sys\n"
                f"sys.path.insert(0, {str(ROOT / 'tools')!r})\n"
                "import new_control\n"
                "orig = new_control._write_exclusive\n"
                "n = [0]\n"
                "def _boom(path, content, created):\n"
                "    n[0] += 1\n"
                "    if n[0] == 2:\n"
                f"        pathlib.Path({str(foreign_g)!r}).write_text('CONCURRENT FOREIGN BYTES\\n', encoding='utf-8')\n"
                "        os._exit(99)\n"
                "    return orig(path, content, created)\n"
                "new_control._write_exclusive = _boom\n"
                f"new_control.scaffold_control(pathlib.Path({str(tr)!r}), 'foreign_widget', 'controls:Button', 'winui_package', 'Button')\n"
            )
            r_cf = subprocess.run([sys.executable, "-B", "-c", crash_foreign], capture_output=True, text=True, timeout=30)
            self.assertEqual(r_cf.returncode, 99)
            self.assertTrue((tr / "ui" / "controls" / "foreign_widget.h").is_file())
            _nc_mod.recover_scaffold(tr, "foreign_widget")
            self.assertFalse((tr / "ui" / "controls" / "foreign_widget.h").exists())
            self.assertEqual(foreign_g.read_text(encoding="utf-8"), "CONCURRENT FOREIGN BYTES\n")
            # Reconciliation #3: checking the gallery file alone survives both mutations
            # and must never earn false mutation proof.
            gallery_only_test = (
                "import pathlib, unittest\n"
                "class TestGalleryOnly(unittest.TestCase):\n"
                "    def test_gallery_exists(self):\n"
                "        root = pathlib.Path(__file__).resolve().parent.parent\n"
                "        self.assertTrue((root / 'samples' / 'gallery' / 'sample_widget.c').is_file())\n"
            )
            t_path.write_text(gallery_only_test, encoding="utf-8")
            self.assertEqual(_cc_mod._check_control_test_file(gallery_only_test, "sample_widget", test_path=t_path, root=tr), (False, False))
            t_path.write_text(orig_t, encoding="utf-8")
            # Reconciliation #2/#3: 0-byte foreign file at the CURRENT journaled destination survives recover_scaffold().
            empty_c = tr / "ui" / "controls" / "empty_foreign.c"
            crash_empty = (
                "import os, pathlib, sys\n"
                f"sys.path.insert(0, {str(ROOT / 'tools')!r})\n"
                "import new_control\n"
                "orig = new_control._write_exclusive\n"
                "n = [0]\n"
                "def _boom(path, content, created):\n"
                "    n[0] += 1\n"
                "    if n[0] == 2:\n"
                "        path.write_bytes(b'')\n"
                "        os._exit(99)\n"
                "    return orig(path, content, created)\n"
                "new_control._write_exclusive = _boom\n"
                f"new_control.scaffold_control(pathlib.Path({str(tr)!r}), 'empty_foreign', 'controls:Button', 'winui_package', 'Button')\n"
            )
            r_ce = subprocess.run([sys.executable, "-B", "-c", crash_empty], capture_output=True, text=True, timeout=30)
            self.assertEqual(r_ce.returncode, 99)
            self.assertTrue(empty_c.is_file() and empty_c.stat().st_size == 0)
            _nc_mod.recover_scaffold(tr, "empty_foreign")
            self.assertFalse((tr / "ui" / "controls" / "empty_foreign.h").exists())
            self.assertTrue(empty_c.is_file() and empty_c.stat().st_size == 0)
            empty_c.unlink()
            foreign_g.unlink()
            t_path.write_text(orig_t.replace("def test_sample_widget_activation_implemented", "def helper_sample_widget_activation_implemented"), encoding="utf-8")
            r_bh = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_bh.returncode, 0, "renaming activation test to helper_ must fail [test_file]")
            self.assertIn("[test_file]", r_bh.stderr)
            t_path.write_text(orig_t, encoding="utf-8")

            # Gap 1 (test-source-token-validation): comment-only pass methods and setUp(skipTest) must both fail.
            t_path.write_text(
                "import unittest\nclass TestControlSampleWidget(unittest.TestCase):\n"
                "    def test_sample_widget_template_in_registry(self):\n"
                "        # im_template_sample_widget IM_SAMPLE_WIDGET_TEMPLATE_KEY im_templates IM_TEMPLATE_COUNT\n"
                "        pass\n"
                "    def test_sample_widget_activation_implemented(self):\n"
                "        # im_sample_widget_activate im_sample_widget_init\n"
                "        pass\n",
                encoding="utf-8",
            )
            r_cmt = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_cmt.returncode, 0, "comment-only pass tests must fail [template] and [test_file]")
            self.assertIn("[template]", r_cmt.stderr)
            self.assertIn("[test_file]", r_cmt.stderr)
            t_path.write_text(
                orig_t.replace("class TestControlSampleWidget(unittest.TestCase):\n",
                               "class TestControlSampleWidget(unittest.TestCase):\n    def setUp(self):\n        self.skipTest('waiting')\n"),
                encoding="utf-8",
            )
            r_su = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_su.returncode, 0, "setUp() calling skipTest must fail [template] and [test_file]")
            self.assertIn("[template]", r_su.stderr)
            self.assertIn("[test_file]", r_su.stderr)
            t_path.write_text(orig_t, encoding="utf-8")

            # Gap 2 (touch-macro-prefix-validation): expression evaluating below 40 DIP (#define IM_TOUCH_MIN_DIP 40 - 10) must fail [touch].
            h_path.write_text(orig_h.replace("#define IM_TOUCH_MIN_DIP 40", "#define IM_TOUCH_MIN_DIP 40 - 10"), encoding="utf-8")
            r_te = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_te.returncode, 0, "IM_TOUCH_MIN_DIP 40 - 10 (30 DIP) must fail [touch]")
            self.assertIn("[touch]", r_te.stderr)
            h_path.write_text(orig_h, encoding="utf-8")

            # Round 1 #4: commented-out valid IM_TOUCH_MIN_DIP / IM_SAMPLE_WIDGET_INVENTORY_ID followed by invalid active ones must fail.
            h_path.write_text(
                orig_h.replace("#define IM_TOUCH_MIN_DIP 40", "/* #define IM_TOUCH_MIN_DIP 40 */\n#define IM_TOUCH_MIN_DIP 20")
                      .replace('#define IM_SAMPLE_WIDGET_INVENTORY_ID "controls:Button"', '/* #define IM_SAMPLE_WIDGET_INVENTORY_ID "controls:Button" */\n#define IM_SAMPLE_WIDGET_INVENTORY_ID "controls:Wrong"'),
                encoding="utf-8",
            )
            r_cm = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_cm.returncode, 0, "commented-out touch/automation macros must not mask invalid active macros")
            self.assertIn("[touch]", r_cm.stderr)
            self.assertIn("[automation]", r_cm.stderr)
            h_path.write_text(orig_h, encoding="utf-8")

            # Round 1 #6: package-mode cases carrying another control's identity ("Button" for SampleWidget) must fail.
            j_path.write_text(orig_j.replace('"control": "SampleWidget"', '"control": "Button"'), encoding="utf-8")
            r_wc = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_wc.returncode, 0, "package-mode case with mismatched control identity must fail")
            self.assertIn("[matrix_row]", r_wc.stderr)
            j_path.write_text(orig_j, encoding="utf-8")

            # Finding #6: commenting out IM_SAMPLE_WIDGET_STATES in .h must fail [states].
            h_path.write_text(orig_h.replace('#define IM_SAMPLE_WIDGET_STATES', '/* #define IM_SAMPLE_WIDGET_STATES') .replace('"Normal,PointerOver,Pressed,Disabled,Focused"', '"Normal,PointerOver,Pressed,Disabled,Focused" */'), encoding="utf-8")
            r_cs = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_cs.returncode, 0, "commented-out IM_SAMPLE_WIDGET_STATES must fail [states]")
            self.assertIn("[states]", r_cs.stderr)
            h_path.write_text(orig_h, encoding="utf-8")

            # Finding #8: gallery page keeping control variable but removing im_sample_widget_init(...) call must fail [gallery_page].
            g_path.write_text(orig_g.replace("im_sample_widget_init(&ctl);", "(void)ctl;"), encoding="utf-8")
            r_gl = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_gl.returncode, 0, "gallery page without im_<name>_init(...) call must fail [gallery_page]")
            self.assertIn("[gallery_page]", r_gl.stderr)
            g_path.write_text(orig_g, encoding="utf-8")

            # Finding #7: --all audit detects orphaned .h file without .c AND missing shipped Phase-1 controls.
            audit_tr = tr / "audit_iso"
            shutil.copytree(ROOT / "ui" / "controls", audit_tr / "ui" / "controls")
            self._copy_todo_tree(audit_tr)
            (audit_tr / "ui" / "controls" / "orphan_widget.h").write_text("#define IM_TOUCH_MIN_DIP 40\n", encoding="utf-8")
            r_orph = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "--all", "--root", str(audit_tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_orph.returncode, 0, "orphaned .h without .c must fail --all audit")
            self.assertIn("orphan_widget", r_orph.stderr)
            (audit_tr / "ui" / "controls" / "orphan_widget.h").unlink()
            (audit_tr / "ui" / "controls" / "button.c").unlink()
            r_miss_p1 = subprocess.run([sys.executable, str(ROOT / "tools" / "check_control.py"), "--all", "--root", str(audit_tr)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(r_miss_p1.returncode, 0, "deleting a shipped Phase-1 control .c must fail --all audit")
            self.assertIn("button", r_miss_p1.stderr)

            # Both unsuffixed and suffixed hex colour literals (including opaque black/white ARGB) must fail [template],
            # while bitwise channel masking (bg & 0x00FFFFFFu) must pass.
            t_path.write_text(orig_t, encoding="utf-8")
            for lit in ("0x112233", "0xFF112233u", "0x112233UL", "0xFF000000u", "0xFFFFFFFFu"):
                c_path.write_text(orig_c + f"\nstatic unsigned bad_rgb = {lit};\n", encoding="utf-8")
                h_path.write_text(orig_h, encoding="utf-8")
                g_path.write_text(orig_g, encoding="utf-8")
                j_path.write_text(orig_j, encoding="utf-8")
                rlit = subprocess.run(
                    [sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertNotEqual(rlit.returncode, 0, f"hardcoded hex literal {lit} must fail check_control.py")
                self.assertIn("[template]", rlit.stderr)
            # Finding #4: hardcoded hex colour literal in header (.h) must also fail [template].
            c_path.write_text(orig_c, encoding="utf-8")
            h_path.write_text(orig_h.replace("#endif", "#define BAD_FILL 0xFF112233u\n#endif"), encoding="utf-8")
            rh_lit = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rh_lit.returncode, 0, "hardcoded hex literal in .h must fail check_control.py")
            self.assertIn("[template]", rh_lit.stderr)
            h_path.write_text(orig_h, encoding="utf-8")
            c_path.write_text(orig_c + "\nstatic unsigned mask_rgb(unsigned c) { return c & 0x00FFFFFFu; }\n", encoding="utf-8")
            rmask = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "sample_widget", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(rmask.returncode, 0, rmask.stdout + rmask.stderr)

    def test_winui_coverage_and_pin_move_fault(self):
        rc = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "check_control.py"), "--winui-coverage"],
            cwd=str(ROOT), capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
        self.assertIn("77 controls/dev folders, 127 generic.xaml templates", rc.stdout)

        with tempfile.TemporaryDirectory() as td:
            tr = Path(td)
            (tr / "docs").mkdir(parents=True, exist_ok=True)
            (tr / "tools" / "winui").mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "docs" / "winui-coverage.json", tr / "docs" / "winui-coverage.json")
            shutil.copy2(ROOT / "tools" / "winui" / "pin.json", tr / "tools" / "winui" / "pin.json")
            self._copy_todo_tree(tr)

            # Fault 1: missing WinUI checkout -> fails explicitly.
            rmiss = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(tr / "nonexistent_winui")],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rmiss.returncode, 0, "missing WinUI checkout must fail explicitly")

            # Build a real Git repo fixture for fake_winui so Git provenance is exercised end-to-end.
            fake_winui = tr / "fake_winui"
            (fake_winui / "controls" / "dev").mkdir(parents=True, exist_ok=True)
            cov = json.loads((tr / "docs" / "winui-coverage.json").read_text(encoding="utf-8"))
            for folder in cov["controls_dev"]:
                d = fake_winui / "controls" / "dev" / folder
                d.mkdir(exist_ok=True)
                if folder != "Charts":
                    (d / ".keep").write_text("ok\n", encoding="utf-8")
            for sub in ("APITests", "InteractionTests", "TestUI"):
                sd = fake_winui / "controls" / "dev" / "Charts" / sub
                sd.mkdir(exist_ok=True)
                (sd / ".keep").write_text("ok\n", encoding="utf-8")
            gx = fake_winui / "dxaml" / "xcp" / "dxaml" / "themes" / "generic.xaml"
            gx.parent.mkdir(parents=True, exist_ok=True)
            ns_hdr = '<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">\n'

            def render_tpls(tids):
                lines = [ns_hdr]
                for tid in tids:
                    tt, ck, _occ = tid.split("#", 2)
                    k_attr = "" if ck == "implicit" else f' x:Key="{ck}"'
                    lines.append(f'  <Style TargetType="{tt}"{k_attr}><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="{tt}" /></Setter.Value></Setter></Style>')
                lines.append("</ResourceDictionary>\n")
                return "\n".join(lines)

            base_tids = list(cov["generic_xaml_templates"].keys())
            gx.write_text(render_tpls(base_tids), encoding="utf-8")

            # Fault 1b: non-Git directory (unverified source) -> must fail.
            rnogit = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rnogit.returncode, 0, "non-Git WinUI directory must fail provenance check")

            def commit_fake(msg: str) -> str:
                subprocess.run(["git", "-C", str(fake_winui), "add", "-A"], check=True, capture_output=True)
                subprocess.run(
                    ["git", "-C", str(fake_winui), "-c", "user.name=Test", "-c", "user.email=t@t", "commit", "-q", "-m", msg],
                    check=True, capture_output=True,
                )
                return subprocess.run(
                    ["git", "-C", str(fake_winui), "rev-parse", "HEAD"], check=True, capture_output=True, text=True
                ).stdout.strip()

            subprocess.run(["git", "-C", str(fake_winui), "init", "-q"], check=True, capture_output=True)
            sha1 = commit_fake("base")

            # Fault 1c: stale HEAD (fake_winui HEAD != pin.json commit) -> fails.
            rstale = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rstale.returncode, 0, "stale WinUI HEAD must fail")

            def pin_to(sha: str) -> None:
                pin = json.loads((tr / "tools" / "winui" / "pin.json").read_text(encoding="utf-8"))
                pin["commit"] = sha
                (tr / "tools" / "winui" / "pin.json").write_text(json.dumps(pin, indent=2) + "\n", encoding="utf-8")
                c = json.loads((tr / "docs" / "winui-coverage.json").read_text(encoding="utf-8"))
                c["winui_commit"] = sha
                (tr / "docs" / "winui-coverage.json").write_text(json.dumps(c, indent=2) + "\n", encoding="utf-8")

            pin_to(sha1)
            rok = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(rok.returncode, 0, rok.stdout + rok.stderr)

            # Fault 2: pin move adds a new ControlTemplate for an existing TargetType (Button) -> fails.
            gx.write_text(render_tpls(base_tids + ["Button#NewPinMoveButtonStyle#1"]), encoding="utf-8")
            pin_to(commit_fake("add button tpl"))
            rf = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rf.returncode, 0, "new Button template from pin move must fail")
            self.assertIn("Button#NewPinMoveButtonStyle#1", rf.stderr)

            # Fault 3: same-count template replacement -> fails.
            swapped = [t for t in base_tids if t != "ToolTip#implicit#1"] + ["ToolTip#ReplacedKey#1"]
            gx.write_text(render_tpls(swapped), encoding="utf-8")
            pin_to(commit_fake("swap tpl"))
            rsw = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rsw.returncode, 0, "same-count template replacement must fail")
            self.assertIn("ToolTip#ReplacedKey#1", rsw.stderr)

            # Fault 4: Charts gains a non-test folder -> fails.
            gx.write_text(render_tpls(base_tids), encoding="utf-8")
            rc_dir = fake_winui / "controls" / "dev" / "Charts" / "RuntimeControl"
            rc_dir.mkdir()
            (rc_dir / ".keep").write_text("ok\n", encoding="utf-8")
            pin_to(commit_fake("charts runtime"))
            rch = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rch.returncode, 0, "non-test folder in Charts must fail")
            self.assertIn("Charts", rch.stderr)
            shutil.rmtree(rc_dir)
            pin_to(commit_fake("restore charts"))

            # Fault 5: assigning an approved exclusion reason to another folder (TreeView) -> fails.
            cov_cur = json.loads((tr / "docs" / "winui-coverage.json").read_text(encoding="utf-8"))
            cov_cur["controls_dev"]["TreeView"] = {
                "section": None, "exclusion_category": "service-browser", "reason": "misclassified"
            }
            (tr / "docs" / "winui-coverage.json").write_text(json.dumps(cov_cur, indent=2) + "\n", encoding="utf-8")
            rb = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rb.returncode, 0, "misassigned exclusion category must fail")
            self.assertIn("TreeView", rb.stderr)

            # Fault 6 (Finding #9): changing Charts's exclusion reason while keeping its category -> fails.
            cov_r = json.loads((ROOT / "docs" / "winui-coverage.json").read_text(encoding="utf-8"))
            cov_r["winui_commit"] = json.loads((tr / "tools" / "winui" / "pin.json").read_text(encoding="utf-8"))["commit"]
            cov_r["controls_dev"]["Charts"]["reason"] = "browser service"
            (tr / "docs" / "winui-coverage.json").write_text(json.dumps(cov_r, indent=2) + "\n", encoding="utf-8")
            rr = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "--root", str(tr),
                 "--winui-coverage", "--winui-root", str(fake_winui)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rr.returncode, 0, "swapped exclusion reason with same category must fail")
            self.assertIn("Charts", rr.stderr)

    def test_os_roadmap_answers_and_unmapped_or_shifted_item_faults(self):
        rc = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "check_roadmap.py")],
            cwd=str(ROOT), capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
        self.assertIn("391 items mapped, 55 required items answered", rc.stdout)
        import check_roadmap
        self.assertEqual(check_roadmap.generate_answers_doc(ROOT),
                         (ROOT / "docs/os-roadmap-answers.md").read_text(encoding="utf-8"))

        with tempfile.TemporaryDirectory() as td:
            tr = Path(td)
            shutil.copytree(ROOT / "docs" / "os-roadmap", tr / "docs" / "os-roadmap")
            shutil.copy2(ROOT / "docs" / "os-roadmap-answers.md", tr / "docs" / "os-roadmap-answers.md")
            self._copy_todo_tree(tr)
            for rel in (
                "tests/test_ui.py", "tools/check_control.py", "ui/controls/toggle.c",
                "docs/control-contract.md", "ui/controls/tooltip.h", "ui/controls/tooltip.c",
                "ui/template_data.c", "samples/gallery/tooltip.c", "reference/cases/tooltip.json",
                "tests/test_control_tooltip.py",
                "tests/test_control_title_bar.py", "tests/test_live.py", "tests/fixtures/test_windows.c",
                "tests/fixtures/menu.c", "tests/test_control_menu.py",
                "ui/controls/content_dialog.c", "tests/fixtures/content_dialog.c", "tests/test_control_content_dialog.py",
            ):
                dst = tr / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_text("ok\n", encoding="utf-8")

            # Fault 1: add an unmapped item outside controls roadmap (audio system) -> fails.
            rm_file = tr / "docs" / "os-roadmap" / "10-platform-services-TODO-01-audio-system.md"
            orig_rm = rm_file.read_text(encoding="utf-8")
            rm_file.write_text(orig_rm + "\n- [ ] Unmapped synthetic audio item\n", encoding="utf-8")
            r1 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_roadmap.py"), "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r1.returncode, 0, "unmapped os-roadmap item must fail check_roadmap.py")
            self.assertIn("unmapped os-roadmap items", r1.stderr)

            # Fault 2: count-preserving text replacement (same count, changed hash8) -> fails.
            rm_file.write_text(orig_rm.replace("- [ ] ", "- [ ] Altered ", 1), encoding="utf-8")
            r2 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_roadmap.py"), "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r2.returncode, 0, "count-preserving item replacement must fail check_roadmap.py")
            rm_file.write_text(orig_rm, encoding="utf-8")

            # Fault 3: drop a required detailed answer -> fails.
            ans_path = tr / "docs" / "os-roadmap-answers.md"
            orig_ans = ans_path.read_text(encoding="utf-8")
            ans_lines = [
                ln for ln in orig_ans.splitlines()
                if not ("08-graphics-ui-TODO-19-fluent-component-library.md::S3::1::" in ln and "[test]:" in ln)
            ]
            ans_path.write_text("\n".join(ans_lines) + "\n", encoding="utf-8")
            r3 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_roadmap.py"), "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r3.returncode, 0, "missing required S3 answer must fail check_roadmap.py")
            self.assertIn("missing detailed answer", r3.stderr)

            # Fault 4: swap two detailed answer bodies while keeping keys -> fails.
            lines_orig = orig_ans.splitlines()
            s1_idxs = [i for i, ln in enumerate(lines_orig) if "TODO-19-fluent-component-library.md::S1::" in ln and "[" in ln]
            self.assertGreaterEqual(len(s1_idxs), 2)
            p1_head, p1_body = lines_orig[s1_idxs[0]].split("]: ", 1)
            p2_head, p2_body = lines_orig[s1_idxs[1]].split("]: ", 1)
            swapped_lines = list(lines_orig)
            swapped_lines[s1_idxs[0]] = f"{p1_head}]: {p2_body}"
            swapped_lines[s1_idxs[1]] = f"{p2_head}]: {p1_body}"
            ans_path.write_text("\n".join(swapped_lines) + "\n", encoding="utf-8")
            r_sw = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_roadmap.py"), "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r_sw.returncode, 0, "swapped detailed answers must fail check_roadmap.py")
            self.assertIn("drifted or swapped answer", r_sw.stderr)

            # Fault 5: invalid [need] section ref -> fails.
            ans_path.write_text(orig_ans.replace("D05 T01 §5", "D99 T99 §999", 1), encoding="utf-8")
            r4 = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_roadmap.py"), "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(r4.returncode, 0, "invalid TODO section ref in answer must fail check_roadmap.py")
            self.assertIn("unknown TODO section ref", r4.stderr)


class AutomationPeerTests(unittest.TestCase):
    """Portable automation peers, 19+1 UIA patterns, 100+ name cases, events, Phase-1 controls, and 10k removal stress."""

    def _compile_and_run_c(self, driver_src: str, extra_sources: list[str] | None = None, *, cxx: bool = False) -> subprocess.CompletedProcess:
        import shutil

        cc = os.environ.get("CXX" if cxx else "CC") or (
            shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
            if cxx else shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        )
        exe_suffix = ".exe" if os.name == "nt" else ""

        def pinned(name):
            sys.path.insert(0, str(ROOT / "tools"))
            import bootstrap as _bs
            return str(_bs.ensure_llvm() / "bin" / (name + exe_suffix))

        if not cc:
            cc = pinned("clang++" if cxx else "clang")
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            ext = ".cpp" if cxx else ".c"
            drv = td_p / f"driver{ext}"
            exe = td_p / ("driver.exe" if os.name == "nt" else "driver")
            drv.write_text(driver_src, encoding="utf-8")
            sources = [
                *[f"ui/{s}" for s in json.loads((ROOT / "ui" / "sources.json").read_text(encoding="utf-8"))["portable"]],
                "parts/unicode/unicode.c",
                "parts/unicode/unicode_data.c",
                *(extra_sources or []),
            ]
            objs: list[str] = []
            # The kit's C sources need a C driver even when the driver program is C++.
            c_cc = (os.environ.get("CC") or shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
                    or (pinned("clang") if cxx else cc))
            for idx, rel in enumerate(sources):
                obj = td_p / f"u{idx}.o"
                wflags = ["-Wall", "-Wextra", "-Werror"] if rel.startswith("ui/peer") else ["-Wall"]
                rc = subprocess.run(
                    [c_cc, "-std=c11", *wflags, "-I", str(ROOT / "ui"),
                     "-I", str(ROOT / "parts" / "unicode"), "-c", str(ROOT / rel), "-o", str(obj)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(rc.returncode, 0, f"compile {rel} failed:\n{rc.stdout}\n{rc.stderr}")
                objs.append(str(obj))
            std_flag = "-std=c++23" if cxx else "-std=c11"
            link_cmd = [
                cc, std_flag, "-Wall", "-Wextra", "-Werror",
                "-I", str(ROOT / "ui"), "-I", str(ROOT / "parts" / "unicode"),
                str(drv), *objs, "-o", str(exe),
            ]
            rl = subprocess.run(link_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(rl.returncode, 0, f"link failed:\n{rl.stdout}\n{rl.stderr}")
            return private_desktop.run([str(exe)], capture_output=True, text=True, cwd=str(ROOT), timeout=60)

    def test_peers_patterns_names_events_tree_lifetime_and_10k_removals(self):
        """Exercise all 19 D07 T01 s8 patterns + Text, 100+ name precedence/UTF-8/cycle cases,
        once-per-change re-entrant events, im_tree observer lifetime, OOM, and 10,000 random removals."""
        driver = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "peer.h"
#include "tree.h"

typedef struct test_alloc_ctx {
    int allocs;
    int frees;
    int fail_after; /* < 0 = never fail */
} test_alloc_ctx;

static void *t_alloc(void *ctx, size_t sz) {
    test_alloc_ctx *a = (test_alloc_ctx *)ctx;
    if (a->fail_after >= 0 && a->allocs >= a->fail_after) return NULL;
    a->allocs++;
    return malloc(sz ? sz : 1u);
}
static void *t_realloc(void *ctx, void *p, size_t old_sz, size_t new_sz) {
    (void)old_sz;
    if (!p) return t_alloc(ctx, new_sz);
    return realloc(p, new_sz ? new_sz : 1u);
}
static void t_free(void *ctx, void *p, size_t sz) {
    (void)sz;
    test_alloc_ctx *a = (test_alloc_ctx *)ctx;
    if (p) { a->frees++; free(p); }
}

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); return 1; } } while (0)

typedef struct fake_ctrl {
    int invoked;
    im_peer_toggle_state toggle_state;
    char value[64];
    bool readonly;
    im_peer_range_info range;
    im_peer_expand_state expand;
    bool selected;
    im_peer_id container;
    im_peer_scroll_info scroll;
    int scrolled_into_view;
    int realized;
    im_peer_window_info win;
    int win_closed;
    im_peer_transform_info xform;
    im_fixed moved_x, moved_y, resized_w, resized_h, rotated_deg;
    uint32_t sel_start, sel_end;
    im_peer_id grid_cell;
    im_peer_id col_hdr;
    bool self_remove_on_invoke;
} fake_ctrl;

static im_peer_result fc_invoke(im_peer_tree *t, im_peer_id id, void *c) {
    fake_ctrl *f = (fake_ctrl *)c;
    f->invoked++;
    if (f->self_remove_on_invoke) (void)im_peer_remove(t, id);
    return IM_PEER_OK;
}
static im_peer_result fc_toggle(im_peer_tree *t, im_peer_id id, void *c) {
    (void)t; (void)id;
    fake_ctrl *f = (fake_ctrl *)c;
    f->toggle_state = (f->toggle_state == IM_TOGGLE_STATE_OFF) ? IM_TOGGLE_STATE_ON : IM_TOGGLE_STATE_OFF;
    return IM_PEER_OK;
}
static im_peer_result fc_get_toggle(im_peer_tree *t, im_peer_id id, void *c, im_peer_toggle_state *o) {
    (void)t; (void)id; *o = ((fake_ctrl *)c)->toggle_state; return IM_PEER_OK;
}
static im_peer_result fc_get_val(im_peer_tree *t, im_peer_id id, void *c, char *b, size_t cap, size_t *ol) {
    (void)t; (void)id;
    fake_ctrl *f = (fake_ctrl *)c;
    size_t n = strlen(f->value);
    if (ol) *ol = n;
    if (b && cap) { size_t cp = n < cap - 1 ? n : cap - 1; memcpy(b, f->value, cp); b[cp] = '\0'; }
    return IM_PEER_OK;
}
static im_peer_result fc_set_val(im_peer_tree *t, im_peer_id id, void *c, const char *s, size_t l) {
    (void)t; (void)id;
    fake_ctrl *f = (fake_ctrl *)c;
    if (l >= sizeof(f->value)) l = sizeof(f->value) - 1;
    memcpy(f->value, s, l); f->value[l] = '\0';
    return IM_PEER_OK;
}
static im_peer_result fc_val_ro(im_peer_tree *t, im_peer_id id, void *c, bool *ro) {
    (void)t; (void)id; *ro = ((fake_ctrl *)c)->readonly; return IM_PEER_OK;
}
static im_peer_result fc_range_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_range_info *o) {
    (void)t; (void)id; *o = ((fake_ctrl *)c)->range; return IM_PEER_OK;
}
static im_peer_result fc_range_set(im_peer_tree *t, im_peer_id id, void *c, im_fixed v) {
    (void)t; (void)id; ((fake_ctrl *)c)->range.value = v; return IM_PEER_OK;
}
static im_peer_result fc_expand(im_peer_tree *t, im_peer_id id, void *c) {
    (void)t; (void)id; ((fake_ctrl *)c)->expand = IM_EXPAND_EXPANDED; return IM_PEER_OK;
}
static im_peer_result fc_collapse(im_peer_tree *t, im_peer_id id, void *c) {
    (void)t; (void)id; ((fake_ctrl *)c)->expand = IM_EXPAND_COLLAPSED; return IM_PEER_OK;
}
static im_peer_result fc_get_expand(im_peer_tree *t, im_peer_id id, void *c, im_peer_expand_state *o) {
    (void)t; (void)id; *o = ((fake_ctrl *)c)->expand; return IM_PEER_OK;
}
static im_peer_result fc_sel_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_selection_info *o) {
    (void)t; (void)id; fake_ctrl *f = (fake_ctrl *)c;
    o->can_select_multiple = true; o->is_selection_required = false; o->selected_count = f->selected ? 1u : 0u;
    return IM_PEER_OK;
}
static im_peer_result fc_sel_items(im_peer_tree *t, im_peer_id id, void *c, im_peer_id *ids, uint32_t cap, uint32_t *cnt) {
    (void)t; (void)id; fake_ctrl *f = (fake_ctrl *)c;
    *cnt = f->selected ? 1u : 0u;
    if (f->selected && ids && cap > 0u) ids[0] = f->grid_cell;
    return IM_PEER_OK;
}
static im_peer_result fc_si_sel(im_peer_tree *t, im_peer_id id, void *c) { (void)t; (void)id; ((fake_ctrl *)c)->selected = true; return IM_PEER_OK; }
static im_peer_result fc_si_add(im_peer_tree *t, im_peer_id id, void *c) { (void)t; (void)id; ((fake_ctrl *)c)->selected = true; return IM_PEER_OK; }
static im_peer_result fc_si_rem(im_peer_tree *t, im_peer_id id, void *c) { (void)t; (void)id; ((fake_ctrl *)c)->selected = false; return IM_PEER_OK; }
static im_peer_result fc_si_is(im_peer_tree *t, im_peer_id id, void *c, bool *s, im_peer_id *ct) {
    (void)t; (void)id; fake_ctrl *f = (fake_ctrl *)c; *s = f->selected; if (ct) *ct = f->container; return IM_PEER_OK;
}
static im_peer_result fc_scroll(im_peer_tree *t, im_peer_id id, void *c, im_peer_scroll_amount h, im_peer_scroll_amount v) {
    (void)t; (void)id; (void)h; fake_ctrl *f = (fake_ctrl *)c;
    if (v == IM_SCROLL_SMALL_INCREMENT) f->scroll.vertical_percent += 10 * IM_ONE;
    return IM_PEER_OK;
}
static im_peer_result fc_scroll_pct(im_peer_tree *t, im_peer_id id, void *c, im_fixed h, im_fixed v) {
    (void)t; (void)id; fake_ctrl *f = (fake_ctrl *)c;
    if (h != IM_FIXED_AUTO) f->scroll.horizontal_percent = h;
    if (v != IM_FIXED_AUTO) f->scroll.vertical_percent = v;
    return IM_PEER_OK;
}
static im_peer_result fc_scroll_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_scroll_info *o) {
    (void)t; (void)id; *o = ((fake_ctrl *)c)->scroll; return IM_PEER_OK;
}
static im_peer_result fc_scroll_into(im_peer_tree *t, im_peer_id id, void *c) {
    (void)t; (void)id; ((fake_ctrl *)c)->scrolled_into_view++; return IM_PEER_OK;
}
static im_peer_result fc_grid_get(im_peer_tree *t, im_peer_id id, void *c, int32_t *r, int32_t *cl) {
    (void)t; (void)id; (void)c; *r = 2; *cl = 3; return IM_PEER_OK;
}
static im_peer_result fc_grid_item(im_peer_tree *t, im_peer_id id, void *c, int32_t r, int32_t cl, im_peer_id *o) {
    (void)t; (void)id; if (r >= 2 || cl >= 3) return IM_PEER_ERR_OUT_OF_RANGE;
    *o = ((fake_ctrl *)c)->grid_cell; return IM_PEER_OK;
}
static im_peer_result fc_gi_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_grid_item_info *o) {
    (void)t; (void)id; o->row = 1; o->column = 2; o->row_span = 1; o->column_span = 1; o->containing_grid = ((fake_ctrl *)c)->container; return IM_PEER_OK;
}
static im_peer_result fc_tbl_major(im_peer_tree *t, im_peer_id id, void *c, im_peer_row_or_column_major *o) {
    (void)t; (void)id; (void)c; *o = IM_TABLE_ROW_MAJOR; return IM_PEER_OK;
}
static im_peer_result fc_tbl_hdrs(im_peer_tree *t, im_peer_id id, void *c, bool col, im_peer_id *ids, uint32_t cap, uint32_t *cnt) {
    (void)t; (void)id; (void)col; *cnt = 1u; if (ids && cap > 0u) ids[0] = ((fake_ctrl *)c)->col_hdr; return IM_PEER_OK;
}
static im_peer_result fc_find_item(im_peer_tree *t, im_peer_id id, void *c, im_peer_id sa, im_peer_property p, const char *v, size_t vl, im_peer_id *o) {
    (void)t; (void)id; (void)sa; (void)p; (void)v; (void)vl; *o = ((fake_ctrl *)c)->grid_cell; return IM_PEER_OK;
}
static im_peer_result fc_realize(im_peer_tree *t, im_peer_id id, void *c) {
    (void)t; (void)id; ((fake_ctrl *)c)->realized++; return IM_PEER_OK;
}
static im_peer_result fc_drag_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_drag_info *o) {
    (void)t; (void)id; (void)c; o->is_grabbed = true; o->drop_effect = "Move"; return IM_PEER_OK;
}
static im_peer_result fc_drop_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_drop_target_info *o) {
    (void)t; (void)id; (void)c; o->drop_target_effect = "Copy"; return IM_PEER_OK;
}
static im_peer_result fc_win_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_window_info *o) {
    (void)t; (void)id; *o = ((fake_ctrl *)c)->win; return IM_PEER_OK;
}
static im_peer_result fc_win_close(im_peer_tree *t, im_peer_id id, void *c) {
    (void)t; (void)id; ((fake_ctrl *)c)->win_closed++; return IM_PEER_OK;
}
static im_peer_result fc_win_vs(im_peer_tree *t, im_peer_id id, void *c, im_peer_window_visual_state s) {
    (void)t; (void)id; ((fake_ctrl *)c)->win.visual_state = s; return IM_PEER_OK;
}
static im_peer_result fc_xf_get(im_peer_tree *t, im_peer_id id, void *c, im_peer_transform_info *o) {
    (void)t; (void)id; *o = ((fake_ctrl *)c)->xform; return IM_PEER_OK;
}
static im_peer_result fc_xf_move(im_peer_tree *t, im_peer_id id, void *c, im_fixed x, im_fixed y) {
    (void)t; (void)id; ((fake_ctrl *)c)->moved_x = x; ((fake_ctrl *)c)->moved_y = y; return IM_PEER_OK;
}
static im_peer_result fc_xf_resize(im_peer_tree *t, im_peer_id id, void *c, im_fixed w, im_fixed h) {
    (void)t; (void)id; ((fake_ctrl *)c)->resized_w = w; ((fake_ctrl *)c)->resized_h = h; return IM_PEER_OK;
}
static im_peer_result fc_xf_rotate(im_peer_tree *t, im_peer_id id, void *c, im_fixed d) {
    (void)t; (void)id; ((fake_ctrl *)c)->rotated_deg = d; return IM_PEER_OK;
}
static im_peer_result fc_txt_get_sel(im_peer_tree *t, im_peer_id id, void *c, uint32_t *s, uint32_t *e) {
    (void)t; (void)id; *s = ((fake_ctrl *)c)->sel_start; *e = ((fake_ctrl *)c)->sel_end; return IM_PEER_OK;
}
static im_peer_result fc_txt_set_sel(im_peer_tree *t, im_peer_id id, void *c, uint32_t s, uint32_t e) {
    (void)t; (void)id; ((fake_ctrl *)c)->sel_start = s; ((fake_ctrl *)c)->sel_end = e; return IM_PEER_OK;
}

static const im_peer_pattern_ops g_all_ops = {
    .invoke = fc_invoke, .toggle = fc_toggle, .get_toggle_state = fc_get_toggle,
    .get_value = fc_get_val, .set_value = fc_set_val, .value_is_readonly = fc_val_ro,
    .range_get = fc_range_get, .range_set_value = fc_range_set,
    .expand = fc_expand, .collapse = fc_collapse, .get_expand_state = fc_get_expand,
    .selection_get = fc_sel_get, .selection_get_items = fc_sel_items,
    .selection_item_select = fc_si_sel, .selection_item_add = fc_si_add,
    .selection_item_remove = fc_si_rem, .selection_item_is_selected = fc_si_is,
    .scroll = fc_scroll, .scroll_set_percent = fc_scroll_pct, .scroll_get = fc_scroll_get,
    .scroll_into_view = fc_scroll_into,
    .grid_get = fc_grid_get, .grid_get_item = fc_grid_item, .grid_item_get = fc_gi_get,
    .table_get_major = fc_tbl_major, .table_get_headers = fc_tbl_hdrs, .table_item_get_headers = fc_tbl_hdrs,
    .find_item_by_property = fc_find_item, .realize = fc_realize,
    .drag_get = fc_drag_get, .drop_target_get = fc_drop_get,
    .window_get = fc_win_get, .window_close = fc_win_close, .window_set_visual_state = fc_win_vs,
    .transform_get = fc_xf_get, .transform_move = fc_xf_move, .transform_resize = fc_xf_resize, .transform_rotate = fc_xf_rotate,
    .text_get_document = fc_get_val, .text_get_selection = fc_txt_get_sel, .text_set_selection = fc_txt_set_sel
};

typedef struct ev_log {
    int total;
    int prop_events;
    int invoke_events;
    int notify_events;
    uint64_t self_id;
    uint64_t other_id;
    bool remove_self;
    bool remove_other;
    bool recurse_notify;
    im_peer_id recurse_peer;
} ev_log;

static void log_listener(im_peer_tree *t, const im_peer_event *ev, void *c) {
    ev_log *l = (ev_log *)c;
    l->total++;
    if (ev->kind == IM_PEER_EVENT_PROPERTY_CHANGED) l->prop_events++;
    if (ev->kind == IM_PEER_EVENT_INVOKE) l->invoke_events++;
    if (ev->kind == IM_PEER_EVENT_NOTIFICATION) l->notify_events++;
    if (l->remove_self) { l->remove_self = false; (void)im_peer_remove_listener(t, l->self_id); }
    if (l->remove_other) { l->remove_other = false; (void)im_peer_remove_listener(t, l->other_id); }
    if (l->recurse_notify) {
        (void)im_peer_raise_notification(t, l->recurse_peer, IM_NOTIFY_OTHER, IM_NOTIFY_ALL, "loop", 4, "a");
    }
}

int main(void) {
    test_alloc_ctx ac = {0, 0, -1};
    im_allocator alloc = {t_alloc, t_realloc, t_free, &ac};
    im_peer_tree pt;
    CHECK(im_peer_tree_init(&pt, alloc) == IM_PEER_OK, "tree init");

    /* 1. All 19+1 UIA patterns + refusal checks. */
    fake_ctrl fc;
    memset(&fc, 0, sizeof(fc));
    fc.range = (im_peer_range_info){50 * IM_ONE, 0, 100 * IM_ONE, 5 * IM_ONE, 10 * IM_ONE, false};
    fc.win = (im_peer_window_info){true, false, true, false, IM_WINDOW_VISUAL_NORMAL, IM_WINDOW_INTERACTION_READY_FOR_USER_INTERACTION};
    fc.xform = (im_peer_transform_info){true, true, false};
    strcpy(fc.value, "hello");

    im_peer_desc rd = {.role = IM_ROLE_WINDOW, .state_flags = IM_PEER_STATE_ENABLED, .inventory_id = "controls:Window"};
    im_peer_id root = IM_PEER_NONE, p = IM_PEER_NONE;
    CHECK(im_peer_create(&pt, IM_PEER_NONE, &rd, &root) == IM_PEER_OK, "create root");
    fc.container = root;
    fc.col_hdr = root;

    uint32_t all_mask = (1u << 20) - 1u;
    im_peer_desc pd = {.role = IM_ROLE_CUSTOM, .state_flags = IM_PEER_STATE_ENABLED, .pattern_mask = all_mask, .pattern_ops = &g_all_ops, .pattern_ctx = &fc};
    CHECK(im_peer_create(&pt, root, &pd, &p) == IM_PEER_OK, "create pattern peer");
    fc.grid_cell = p;
    CHECK(im_peer_supports_pattern(&pt, p, all_mask), "supports all 20 patterns");
    CHECK(im_peer_invoke(&pt, p) == IM_PEER_OK && fc.invoked == 1, "Invoke");
    CHECK(im_peer_toggle(&pt, p) == IM_PEER_OK && fc.toggle_state == IM_TOGGLE_STATE_ON, "Toggle");
    im_peer_toggle_state ts;
    CHECK(im_peer_get_toggle_state(&pt, p, &ts) == IM_PEER_OK && ts == IM_TOGGLE_STATE_ON, "GetToggleState");
    char vbuf[32]; size_t vlen = 0;
    CHECK(im_peer_get_value(&pt, p, vbuf, sizeof(vbuf), &vlen) == IM_PEER_OK && strcmp(vbuf, "hello") == 0, "GetValue");
    CHECK(im_peer_set_value(&pt, p, "world", 5) == IM_PEER_OK && strcmp(fc.value, "world") == 0, "SetValue");
    fc.readonly = true;
    CHECK(im_peer_set_value(&pt, p, "blocked", 7) == IM_PEER_ERR_READONLY && strcmp(fc.value, "world") == 0, "SetValue readonly refused");
    fc.readonly = false;
    CHECK(im_peer_range_set_value(&pt, p, 75 * IM_ONE) == IM_PEER_OK && fc.range.value == 75 * IM_ONE, "RangeValue");
    CHECK(im_peer_range_set_value(&pt, p, 150 * IM_ONE) == IM_PEER_ERR_OUT_OF_RANGE, "RangeValue out of range");
    CHECK(im_peer_expand(&pt, p) == IM_PEER_OK && fc.expand == IM_EXPAND_EXPANDED, "Expand");
    CHECK(im_peer_collapse(&pt, p) == IM_PEER_OK && fc.expand == IM_EXPAND_COLLAPSED, "Collapse");
    im_peer_selection_info si;
    CHECK(im_peer_selection_item_select(&pt, p) == IM_PEER_OK && fc.selected, "Select");
    CHECK(im_peer_selection_get(&pt, p, &si) == IM_PEER_OK && si.selected_count == 1u, "SelectionGet");
    CHECK(im_peer_selection_item_remove(&pt, p) == IM_PEER_OK && !fc.selected, "RemoveFromSelection");
    CHECK(im_peer_scroll(&pt, p, IM_SCROLL_NO_AMOUNT, IM_SCROLL_SMALL_INCREMENT) == IM_PEER_OK, "Scroll");
    CHECK(im_peer_scroll_set_percent(&pt, p, IM_FIXED_AUTO, 50 * IM_ONE) == IM_PEER_OK, "SetScrollPercent");
    CHECK(im_peer_scroll_set_percent(&pt, p, IM_FIXED_AUTO, 101 * IM_ONE) == IM_PEER_ERR_OUT_OF_RANGE, "Scroll pct out of range");
    CHECK(im_peer_scroll_into_view(&pt, p) == IM_PEER_OK && fc.scrolled_into_view == 1, "ScrollIntoView");
    int32_t gr = 0, gc = 0; im_peer_id cell = IM_PEER_NONE;
    CHECK(im_peer_grid_get(&pt, p, &gr, &gc) == IM_PEER_OK && gr == 2 && gc == 3, "GridGet");
    CHECK(im_peer_grid_get_item(&pt, p, 1, 2, &cell) == IM_PEER_OK && cell == p, "GridGetItem");
    CHECK(im_peer_grid_get_item(&pt, p, 9, 0, &cell) == IM_PEER_ERR_OUT_OF_RANGE, "GridGetItem OOR");
    im_peer_grid_item_info gi;
    CHECK(im_peer_grid_item_get(&pt, p, &gi) == IM_PEER_OK && gi.row == 1 && gi.column == 2, "GridItemGet");
    im_peer_row_or_column_major maj;
    CHECK(im_peer_table_get_major(&pt, p, &maj) == IM_PEER_OK && maj == IM_TABLE_ROW_MAJOR, "TableMajor");
    im_peer_id hdrs[4]; uint32_t hcnt = 0;
    CHECK(im_peer_table_get_headers(&pt, p, true, hdrs, 4, &hcnt) == IM_PEER_OK && hcnt == 1 && hdrs[0] == root, "TableHeaders");
    CHECK(im_peer_table_item_get_headers(&pt, p, true, hdrs, 4, &hcnt) == IM_PEER_OK && hcnt == 1, "TableItemHeaders");
    im_peer_id found = IM_PEER_NONE;
    CHECK(im_peer_find_item_by_property(&pt, p, IM_PEER_NONE, IM_PEER_PROP_NAME, "x", 1, &found) == IM_PEER_OK && found == p, "ItemContainer");
    CHECK(im_peer_realize(&pt, p) == IM_PEER_OK && fc.realized == 1, "VirtualizedItem");
    im_peer_drag_info di; im_peer_drop_target_info dti;
    CHECK(im_peer_drag_get(&pt, p, &di) == IM_PEER_OK && di.is_grabbed, "Drag");
    CHECK(im_peer_drop_target_get(&pt, p, &dti) == IM_PEER_OK && strcmp(dti.drop_target_effect, "Copy") == 0, "DropTarget");
    CHECK(im_peer_window_set_visual_state(&pt, p, IM_WINDOW_VISUAL_MAXIMIZED) == IM_PEER_OK, "WindowMax");
    CHECK(im_peer_window_set_visual_state(&pt, p, IM_WINDOW_VISUAL_MINIMIZED) == IM_PEER_ERR_UNSUPPORTED, "WindowMin unsupported");
    CHECK(im_peer_window_close(&pt, p) == IM_PEER_OK && fc.win_closed == 1, "WindowClose");
    CHECK(im_peer_transform_move(&pt, p, 10 * IM_ONE, 20 * IM_ONE) == IM_PEER_OK, "TransformMove");
    CHECK(im_peer_transform_resize(&pt, p, 100 * IM_ONE, 50 * IM_ONE) == IM_PEER_OK, "TransformResize");
    CHECK(im_peer_transform_resize(&pt, p, -1, 50 * IM_ONE) == IM_PEER_ERR_OUT_OF_RANGE, "TransformResize negative");
    CHECK(im_peer_transform_rotate(&pt, p, 45 * IM_ONE) == IM_PEER_ERR_UNSUPPORTED, "TransformRotate unsupported");
    CHECK(im_peer_text_set_selection(&pt, p, 1, 4) == IM_PEER_OK, "TextSetSelection");
    uint32_t ss = 0, se = 0;
    CHECK(im_peer_text_get_selection(&pt, p, &ss, &se) == IM_PEER_OK && ss == 1 && se == 4, "TextGetSelection");

    /* Disabled ancestor propagates to effective_state_flags and blocks interactive patterns. */
    CHECK(im_peer_set_state_flags(&pt, root, IM_PEER_STATE_NONE) == IM_PEER_OK, "disable root");
    im_peer_info pinfo;
    CHECK(im_peer_get_info(&pt, p, &pinfo) == IM_PEER_OK && (pinfo.effective_state_flags & IM_PEER_STATE_ENABLED) == 0u, "ancestor disable inherited");
    CHECK(im_peer_invoke(&pt, p) == IM_PEER_ERR_DISABLED, "disabled ancestor refuses Invoke");
    CHECK(im_peer_set_state_flags(&pt, root, IM_PEER_STATE_ENABLED) == IM_PEER_OK, "re-enable root");

    /* 2. 100+ accessible-name precedence, cycle, stale-label, and UTF-8 truncation cases. */
    im_peer_id lbl = IM_PEER_NONE, np = IM_PEER_NONE;
    CHECK(im_peer_create(&pt, root, &rd, &lbl) == IM_PEER_OK, "create label");
    CHECK(im_peer_create(&pt, root, &rd, &np) == IM_PEER_OK, "create target");
    char nb[64]; size_t nlen = 0;
    for (int mask = 0; mask < 64; mask++) {
        bool has_exp = (mask & 1) != 0;
        bool has_lbl = (mask & 2) != 0;
        bool has_hdr = (mask & 4) != 0;
        bool has_cnt = (mask & 8) != 0;
        bool has_tip = (mask & 16) != 0;
        bool tip_fb  = (mask & 32) != 0;
        CHECK(im_peer_set_name(&pt, np, has_exp ? "EXP" : "", has_exp ? 3 : 0) == IM_PEER_OK, "set exp");
        CHECK(im_peer_set_content(&pt, lbl, has_lbl ? "LBL" : "", has_lbl ? 3 : 0) == IM_PEER_OK, "set lbl");
        CHECK(im_peer_set_labeled_by(&pt, np, has_lbl ? lbl : IM_PEER_NONE) == IM_PEER_OK, "set lby");
        CHECK(im_peer_set_header(&pt, np, has_hdr ? "HDR" : "", has_hdr ? 3 : 0) == IM_PEER_OK, "set hdr");
        CHECK(im_peer_set_content(&pt, np, has_cnt ? "CNT" : "", has_cnt ? 3 : 0) == IM_PEER_OK, "set cnt");
        CHECK(im_peer_set_tooltip(&pt, np, has_tip ? "TIP" : "", has_tip ? 3 : 0, tip_fb) == IM_PEER_OK, "set tip");
        CHECK(im_peer_compute_name(&pt, np, nb, sizeof(nb), &nlen) == IM_PEER_OK, "compute name");
        const char *want = has_exp ? "EXP" : (has_lbl ? "LBL" : (has_hdr ? "HDR" : (has_cnt ? "CNT" : ((has_tip && tip_fb) ? "TIP" : ""))));
        CHECK(strcmp(nb, want) == 0 && nlen == strlen(want), "name precedence matrix");
    }
    /* Cycle A <-> B + self-cycle + UTF-8 multi-byte boundary truncation (36 more cases -> 100 total!). */
    CHECK(im_peer_set_name(&pt, np, "", 0) == IM_PEER_OK && im_peer_set_header(&pt, np, "", 0) == IM_PEER_OK &&
          im_peer_set_content(&pt, np, "FALL", 4) == IM_PEER_OK && im_peer_set_content(&pt, lbl, "", 0) == IM_PEER_OK, "prep cycle");
    CHECK(im_peer_set_labeled_by(&pt, np, lbl) == IM_PEER_OK && im_peer_set_labeled_by(&pt, lbl, np) == IM_PEER_OK, "2-cycle");
    CHECK(im_peer_compute_name(&pt, np, nb, sizeof(nb), &nlen) == IM_PEER_OK && strcmp(nb, "FALL") == 0, "cycle falls through");
    /* UTF-8 truncation: "A\xE2\x82\xAC" (Euro sign = 3 bytes) in cap=4 -> must truncate to "A" (1 byte), never split Euro! */
    const char *euro = "A\xE2\x82\xAC" "B";
    CHECK(im_peer_set_name(&pt, np, euro, 5) == IM_PEER_OK, "set utf8");
    for (int cap = 1; cap <= 36; cap++) {
        char tb[40]; size_t tl = 0;
        CHECK(im_peer_compute_name(&pt, np, tb, (size_t)cap, &tl) == IM_PEER_OK && tl == 5u, "utf8 trunc");
        if (cap == 3 || cap == 4) CHECK(strcmp(tb, "A") == 0, "no split multi-byte UTF-8");
        if (cap >= 6) CHECK(strcmp(tb, euro) == 0, "full utf8 preserved");
    }

    /* 3. Metadata (landmarks, headings, position, level, live, help) + once-per-change events + re-entrancy. */
    ev_log log1 = {0}, log2 = {0};
    CHECK(im_peer_add_listener(&pt, log_listener, &log1, &log1.self_id) == IM_PEER_OK, "add l1");
    CHECK(im_peer_add_listener(&pt, log_listener, &log2, &log2.self_id) == IM_PEER_OK, "add l2");
    CHECK(im_peer_set_heading_level(&pt, np, IM_HEADING_LEVEL2) == IM_PEER_OK && log1.prop_events == 1, "heading once");
    CHECK(im_peer_set_heading_level(&pt, np, IM_HEADING_LEVEL2) == IM_PEER_OK && log1.prop_events == 1, "heading dup suppressed");
    CHECK(im_peer_set_landmark(&pt, np, IM_LANDMARK_NAVIGATION, "Nav", 3) == IM_PEER_OK && log1.prop_events == 2, "landmark once");
    CHECK(im_peer_set_position_and_level(&pt, np, 2, 5, 1) == IM_PEER_OK && log1.prop_events == 5, "pos/size/level once");
    CHECK(im_peer_set_live_setting(&pt, np, IM_LIVE_POLITE) == IM_PEER_OK && log1.prop_events == 6, "live once");
    CHECK(im_peer_set_help_text(&pt, np, "Hint", 4) == IM_PEER_OK && log1.prop_events == 7, "help once");
    /* Re-entrant removal of l2 from inside l1 + bounded nested recursion. */
    log1.other_id = log2.self_id;
    log1.remove_other = true;
    int l2_before = log2.total;
    CHECK(im_peer_raise_notification(&pt, np, IM_NOTIFY_ACTION_COMPLETED, IM_NOTIFY_ALL, "Done", 4, "act1") == IM_PEER_OK, "notify");
    CHECK(log2.total == l2_before, "removed listener l2 was not called");
    log1.recurse_notify = true;
    log1.recurse_peer = np;
    CHECK(im_peer_raise_notification(&pt, np, IM_NOTIFY_OTHER, IM_NOTIFY_ALL, "Go", 2, "act2") == IM_PEER_OK, "bounded recursion");
    CHECK(pt.dropped_events > 0u, "bounded recursion dropped excess depth");
    log1.recurse_notify = false;
    CHECK(im_peer_remove_listener(&pt, log1.self_id) == IM_PEER_OK, "remove l1");

    /* 4. Mid-callback self-removal returns IM_PEER_ERR_REMOVED + cross-tree + forged + im_tree observer lifetime. */
    fc.self_remove_on_invoke = true;
    CHECK(im_peer_invoke(&pt, p) == IM_PEER_ERR_REMOVED, "invoke with mid-callback self-removal returns IM_PEER_ERR_REMOVED");
    CHECK(im_peer_invoke(&pt, p) == IM_PEER_ERR_REMOVED, "stale handle after self-removal");

    im_peer_tree pt2;
    CHECK(im_peer_tree_init(&pt2, alloc) == IM_PEER_OK, "tree2 init");
    im_peer_id foreign = IM_PEER_NONE;
    CHECK(im_peer_create(&pt2, IM_PEER_NONE, &rd, &foreign) == IM_PEER_OK, "foreign peer");
    CHECK(im_peer_get_info(&pt, foreign, &pinfo) == IM_PEER_ERR_TREE_MISMATCH, "cross-tree mismatch");
    CHECK(im_peer_get_info(&pt, ((uint64_t)pt.tree_token << 36) | 0x3FFFEu, &pinfo) == IM_PEER_ERR_INVALID, "forged index");
    im_peer_tree_destroy(&pt2);

    /* Attach to real im_tree: detaching/destroying node invalidates bound peer automatically. */
    im_tree ui_t;
    CHECK(im_tree_init(&ui_t, alloc), "ui_tree init");
    im_node *ui_root = im_tree_create_node(&ui_t, IM_ELEM_STACK_PANEL, "root");
    im_node *ui_child = im_tree_create_node(&ui_t, IM_ELEM_BUTTON, "child");
    ui_t.root = ui_root;
    CHECK(ui_root && ui_child && im_tree_append_child(&ui_t, ui_root, ui_child), "ui nodes");
    CHECK(im_peer_tree_attach_ui_tree(&pt, &ui_t) == IM_PEER_OK, "attach ui_tree");
    im_peer_desc nd = {.role = IM_ROLE_BUTTON, .state_flags = IM_PEER_STATE_ENABLED, .ui_node = ui_child};
    im_peer_id np_ui = IM_PEER_NONE;
    CHECK(im_peer_create(&pt, root, &nd, &np_ui) == IM_PEER_OK, "create node-bound peer");
    CHECK(im_peer_find_by_node(&pt, ui_child) == np_ui, "find by node");
    CHECK(im_tree_remove_child(&ui_t, ui_root, ui_child), "detach ui_child");
    CHECK(!im_peer_is_alive(&pt, np_ui) && im_peer_get_info(&pt, np_ui, &pinfo) == IM_PEER_ERR_REMOVED, "ui_node detach invalidated peer");
    im_tree_destroy_subtree(&ui_t, ui_child);
    im_peer_tree_detach_ui_tree(&pt);
    im_tree_destroy(&ui_t);

    /* 5. Seeded 10,000 actual removals stress test building real multi-level subtrees and verifying IM_PEER_ERR_REMOVED. */
    im_peer_id live[64];
    im_peer_id stale[64];
    int live_n = 0, stale_n = 0, removals = 0, max_live = 0, desc_invalidated = 0;
    uint32_t rng = 0x12345678u;
    while (removals < 10000) {
        rng = rng * 1664525u + 1013904223u;
        if (live_n < 32 && (((rng >> 16) % 3u) != 0u || live_n < 4)) {
            im_peer_id par = (live_n > 0 && ((rng >> 20) & 3u) != 0u) ? live[(rng >> 8) % (uint32_t)live_n] : root;
            im_peer_id nid = IM_PEER_NONE;
            if (im_peer_create(&pt, par, &rd, &nid) == IM_PEER_OK) {
                live[live_n++] = nid;
                if (live_n > max_live) max_live = live_n;
            }
        } else if (live_n > 0) {
            int pick = (int)((rng >> 8) % (uint32_t)live_n);
            im_peer_id victim = live[pick];
            live[pick] = live[--live_n];
            if (im_peer_remove(&pt, victim) == IM_PEER_OK) removals++;
            if (stale_n < 64) stale[stale_n++] = victim;
            else stale[(rng >> 16) % 64u] = victim;
            int w = 0;
            for (int k = 0; k < live_n; k++) {
                if (im_peer_is_alive(&pt, live[k])) {
                    live[w++] = live[k];
                } else {
                    desc_invalidated++;
                    if (stale_n < 64) stale[stale_n++] = live[k];
                    else stale[(rng >> 12) % 64u] = live[k];
                }
            }
            live_n = w;
        }
        if (stale_n > 0) {
            im_peer_id st = stale[(rng >> 20) % (uint32_t)stale_n];
            CHECK(im_peer_get_info(&pt, st, &pinfo) == IM_PEER_ERR_REMOVED, "stale handle must return IM_PEER_ERR_REMOVED");
        }
    }
    CHECK(removals >= 10000 && max_live >= 8 && desc_invalidated >= 100, "performed >=10k removals with real descendant subtrees");

    im_peer_tree_destroy(&pt);
    CHECK(ac.allocs == ac.frees, "zero memory leaks after 10,000 random removals");
    printf("PEER_CORE_AND_10K_STRESS_OK\n");
    return 0;
}
'''
        res = self._compile_and_run_c(driver)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("PEER_CORE_AND_10K_STRESS_OK", res.stdout)

    def test_phase1_controls_peers_winui_dump_parity_and_cxx23_multi_header(self):
        """Verify all four Phase-1 controls expose real peers with exact inventory IDs, shared actions,
        virtualized ListView row generation invalidation, C++23 multi-header compilation, and swapped-ID refusal."""
        driver = r'''
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "peer.h"
#include "controls/button.h"
#include "controls/toggle.h"
#include "controls/textbox.h"
#include "controls/listview.h"

static void *c_alloc(void *c, size_t s) { (void)c; return std::malloc(s ? s : 1u); }
static void *c_realloc(void *c, void *p, size_t o, size_t n) { (void)c; (void)o; return std::realloc(p, n ? n : 1u); }
static void c_free(void *c, void *p, size_t s) { (void)c; (void)s; std::free(p); }

#define CHECK(cond, msg) do { if (!(cond)) { std::fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); return 1; } } while (0)

static int g_clicks = 0;
static int g_toggles = 0;
static int g_text_changes = 0;
static int g_sel_changes = 0;
static void on_btn_click(im_button *b, void *c) { (void)b; (void)c; g_clicks++; }
static void on_tg_change(im_toggle *t, bool on, void *c) { (void)t; (void)on; (void)c; g_toggles++; }
static void on_tb_change(im_textbox *tb, void *c) { (void)tb; (void)c; g_text_changes++; }
static void on_lv_sel(im_listview *lv, void *c) { (void)lv; (void)c; g_sel_changes++; }

static const char *g_rows_a[3] = {"Alpha", "Beta", "Gamma"};
static const char *g_rows_b[3] = {"One", "Two", "Three"};
static bool get_row_a(void *c, uint32_t i, im_list_item *o) {
    (void)c; if (i >= 3) return false;
    o->text = g_rows_a[i]; o->text_len = std::strlen(g_rows_a[i]); o->disabled = (i == 2); o->is_placeholder = false; return true;
}
static bool get_row_b(void *c, uint32_t i, im_list_item *o) {
    (void)c; if (i >= 20) return false;
    o->text = g_rows_b[i % 3]; o->text_len = std::strlen(g_rows_b[i % 3]); o->disabled = false; o->is_placeholder = false; return true;
}

static int g_ev_toggle_props = 0;
static int g_ev_value_props = 0;
static int g_ev_text_sel = 0;
static void on_peer_ev(im_peer_tree *t, const im_peer_event *ev, void *c) {
    (void)t; (void)c;
    if (ev->kind == IM_PEER_EVENT_PROPERTY_CHANGED && ev->property == IM_PEER_PROP_TOGGLE_STATE) g_ev_toggle_props++;
    if (ev->kind == IM_PEER_EVENT_PROPERTY_CHANGED && ev->property == IM_PEER_PROP_VALUE) g_ev_value_props++;
    if (ev->kind == IM_PEER_EVENT_TEXT_SELECTION_CHANGED) g_ev_text_sel++;
}

static int g_fail_alloc_after = -1;
static void *f_alloc(void *c, size_t n) {
    (void)c;
    if (g_fail_alloc_after == 0) return nullptr;
    if (g_fail_alloc_after > 0) g_fail_alloc_after--;
    return std::malloc(n);
}
static void *f_realloc(void *c, void *p, size_t o, size_t n) {
    (void)c; (void)o;
    if (g_fail_alloc_after == 0) return nullptr;
    if (g_fail_alloc_after > 0) g_fail_alloc_after--;
    return std::realloc(p, n);
}

int main() {
    im_allocator alloc = {c_alloc, c_realloc, c_free, nullptr};
    im_palette pal{};
    pal.theme = IM_LIGHT;
    im_peer_tree pt{};
    CHECK(im_peer_tree_init(&pt, alloc) == IM_PEER_OK, "peer tree init");
    uint64_t lid = 0;
    CHECK(im_peer_add_listener(&pt, on_peer_ev, nullptr, &lid) == IM_PEER_OK, "add listener");
    im_peer_desc rdesc{}; rdesc.role = IM_ROLE_WINDOW; rdesc.state_flags = IM_PEER_STATE_ENABLED;
    im_peer_id root = IM_PEER_NONE;
    CHECK(im_peer_create(&pt, IM_PEER_NONE, &rdesc, &root) == IM_PEER_OK, "root");

    /* Button + control-originated label/enabled sync */
    im_button btn{}; im_button_init(&btn, IM_BUTTON, &pal);
    btn.on_click = on_btn_click;
    im_button_set_label(&btn, nullptr, "Save", 4);
    im_peer_id bp = IM_PEER_NONE;
    CHECK(im_button_create_peer(&btn, &pt, root, &bp) == IM_PEER_OK, "button peer");
    im_peer_info bi{};
    CHECK(im_peer_get_info(&pt, bp, &bi) == IM_PEER_OK && bi.role == IM_ROLE_BUTTON &&
          std::strcmp(bi.inventory_id, "controls:Button") == 0, "button role+inv");
    char nbuf[64]; size_t nlen = 0;
    CHECK(im_peer_compute_name(&pt, bp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "Save") == 0, "button name");
    im_button_set_label(&btn, nullptr, "Apply", 5);
    CHECK(im_peer_compute_name(&pt, bp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "Apply") == 0, "button updated name");
    im_button_set_enabled(&btn, false, 0);
    CHECK(im_peer_get_info(&pt, bp, &bi) == IM_PEER_OK && !(bi.state_flags & IM_PEER_STATE_ENABLED), "button disabled synced");
    im_button_set_enabled(&btn, true, 0);
    CHECK(im_peer_invoke(&pt, bp) == IM_PEER_OK && g_clicks == 1, "button invoke fires on_click once");
    im_button_destroy(&btn);
    CHECK(im_peer_invoke(&pt, bp) == IM_PEER_ERR_REMOVED, "button destroy removes peer");

    /* ToggleSwitch + control-originated header/on/enabled sync */
    im_toggle tg{}; im_toggle_init(&tg, &pal);
    tg.on_toggled = on_tg_change;
    im_toggle_set_labels(&tg, nullptr, "Wi-Fi", 5, "On", 2, "Off", 3);
    im_peer_id tp = IM_PEER_NONE;
    CHECK(im_toggle_create_peer(&tg, &pt, root, &tp) == IM_PEER_OK, "toggle peer");
    im_peer_info ti{};
    CHECK(im_peer_get_info(&pt, tp, &ti) == IM_PEER_OK && ti.role == IM_ROLE_TOGGLESWITCH &&
          std::strcmp(ti.inventory_id, "controls:ToggleSwitch") == 0, "toggle role+inv");
    CHECK(im_peer_compute_name(&pt, tp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "Wi-Fi") == 0, "toggle header name");
    im_toggle_set_labels(&tg, nullptr, "Bluetooth", 9, "On", 2, "Off", 3);
    CHECK(im_peer_compute_name(&pt, tp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "Bluetooth") == 0, "toggle updated header");
    int t_ev_before = g_ev_toggle_props;
    im_toggle_set_on(&tg, true, 0);
    CHECK(g_ev_toggle_props == t_ev_before + 1, "control-originated toggle raises property event once");
    im_toggle_set_on(&tg, true, 0);
    CHECK(g_ev_toggle_props == t_ev_before + 1, "unchanged toggle suppresses duplicate event");
    CHECK(im_peer_toggle(&pt, tp) == IM_PEER_OK && !tg.is_on && g_toggles == 1, "toggle OFF");
    CHECK(im_peer_toggle(&pt, tp) == IM_PEER_OK && tg.is_on && g_toggles == 2, "toggle ON");
    im_toggle_destroy(&tg);
    CHECK(im_peer_toggle(&pt, tp) == IM_PEER_ERR_REMOVED, "toggle destroy removes peer");

    /* TextBox: independent CR, LF, CRLF, UTF-16 supplementary boundary, selection, Undo/Redo, bidirectional sync */
    im_textbox tb{}; CHECK(im_textbox_init(&tb, alloc, nullptr, &pal), "tb init");
    tb.on_text_changed = on_tb_change;
    im_peer_id tbp = IM_PEER_NONE;
    CHECK(im_textbox_create_peer(&tb, &pt, root, &tbp) == IM_PEER_OK, "tb peer");
    im_peer_info tbi{};
    CHECK(im_peer_get_info(&pt, tbp, &tbi) == IM_PEER_OK && tbi.role == IM_ROLE_EDIT &&
          std::strcmp(tbi.inventory_id, "controls:TextBox") == 0, "tb role+inv");
    /* Independent LF, CR, CRLF truncation with unlimited max_length */
    CHECK(im_peer_set_value(&pt, tbp, "Line1\nLine2", 11) == IM_PEER_OK, "tb LF");
    CHECK(im_peer_get_value(&pt, tbp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "Line1") == 0, "tb LF cut");
    CHECK(im_peer_set_value(&pt, tbp, "Car1\rCar2", 9) == IM_PEER_OK, "tb CR");
    CHECK(im_peer_get_value(&pt, tbp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "Car1") == 0, "tb CR cut");
    CHECK(im_peer_set_value(&pt, tbp, "Win1\r\nWin2", 10) == IM_PEER_OK, "tb CRLF");
    CHECK(im_peer_get_value(&pt, tbp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "Win1") == 0, "tb CRLF cut");
    /* Independent UTF-16 max_length boundary with supplementary emoji (U+1F600 = 2 UTF-16 units) */
    im_textbox_set_max_length(&tb, 3);
    const char *emoji_str = "A\xF0\x9F\x98\x80""B"; /* 1 + 2 + 1 = 4 UTF-16 units -> fits "A" + emoji = 3 UTF-16 units */
    CHECK(im_peer_set_value(&pt, tbp, emoji_str, std::strlen(emoji_str)) == IM_PEER_OK, "tb UTF-16 surrogate pair");
    CHECK(im_peer_get_value(&pt, tbp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && nlen == 5 && std::memcmp(nbuf, "A\xF0\x9F\x98\x80", 5) == 0, "tb UTF-16 cut clean");
    im_textbox_set_max_length(&tb, 0);
    /* Control-originated text, selection, readonly, focus sync */
    int v_ev_before = g_ev_value_props;
    CHECK(im_textbox_set_text(&tb, "HelloWorld", 10, 0), "tb set_text");
    CHECK(g_ev_value_props == v_ev_before + 1, "tb set_text raises value event once");
    CHECK(im_textbox_set_text(&tb, "HelloWorld", 10, 0), "tb set_text same");
    CHECK(g_ev_value_props == v_ev_before + 1, "tb unchanged text suppresses event");
    int s_ev_before = g_ev_text_sel;
    im_textbox_set_selection_utf8(&tb, 0, 5);
    CHECK(g_ev_text_sel == s_ev_before + 1, "tb selection change raises event");
    im_textbox_set_focus(&tb, true, 0);
    CHECK(im_peer_get_info(&pt, tbp, &tbi) == IM_PEER_OK && (tbi.state_flags & IM_PEER_STATE_FOCUSED), "tb focus synced");
    CHECK(im_peer_set_value(&pt, tbp, "\xFF\xFE", 2) == IM_PEER_ERR_INVALID, "tb invalid UTF-8 rejected");
    im_textbox_set_read_only(&tb, true, 0);
    CHECK(im_peer_get_info(&pt, tbp, &tbi) == IM_PEER_OK && (tbi.state_flags & IM_PEER_STATE_READONLY), "tb readonly synced");
    CHECK(im_peer_set_value(&pt, tbp, "Nope", 4) == IM_PEER_ERR_READONLY, "tb readonly rejected");
    CHECK(im_peer_get_value(&pt, tbp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "HelloWorld") == 0, "tb intact after refusals");
    /* TextBox Undo (Ctrl+Z) and Redo (Ctrl+Y) after automation SetValue */
    im_textbox_set_read_only(&tb, false, 0);
    CHECK(im_peer_set_value(&pt, tbp, "AfterEdit", 9) == IM_PEER_OK, "tb set for undo");
    im_input_event kundo{}; kundo.kind = IM_INPUT_KEY_DOWN; kundo.key = 'Z'; kundo.mods = IM_INPUT_MOD_CTRL;
    im_input_event kredo{}; kredo.kind = IM_INPUT_KEY_DOWN; kredo.key = 'Y'; kredo.mods = IM_INPUT_MOD_CTRL;
    bool tb_rp = false;
    im_rect tb_rect{0, 0, 200 * IM_ONE, 32 * IM_ONE};
    (void)im_textbox_handle_event(&tb, &kundo, tb_rect, IM_ONE, nullptr, 10, &tb_rp);
    CHECK(im_peer_get_value(&pt, tbp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "HelloWorld") == 0, "tb undo restored prior text");
    (void)im_textbox_handle_event(&tb, &kredo, tb_rect, IM_ONE, nullptr, 20, &tb_rp);
    CHECK(im_peer_get_value(&pt, tbp, nbuf, sizeof(nbuf), &nlen) == IM_PEER_OK && std::strcmp(nbuf, "AfterEdit") == 0, "tb redo restored edited text");
    /* Long >300-byte value: unchanged write raises 0 events, equal-length suffix change raises 1 event */
    char long1[320], long2[320];
    std::memset(long1, 'A', 300); long1[300] = '\0';
    std::memset(long2, 'A', 300); long2[299] = 'B'; long2[300] = '\0';
    CHECK(im_peer_set_value(&pt, tbp, long1, 300) == IM_PEER_OK, "tb set long1");
    int lv_ev_before = g_ev_value_props;
    CHECK(im_peer_set_value(&pt, tbp, long1, 300) == IM_PEER_OK, "tb unchanged long1");
    CHECK(g_ev_value_props == lv_ev_before, "tb unchanged >255B value raises 0 events");
    CHECK(im_peer_set_value(&pt, tbp, long2, 300) == IM_PEER_OK, "tb suffix-changed long2");
    CHECK(g_ev_value_props == lv_ev_before + 1, "tb equal-length >255B suffix change raises 1 event");
    CHECK(g_text_changes > 0, "tb text changes reach on_text_changed");
    im_textbox_destroy(&tb);

    /* ListView: all 4 selection modes, shrink & regrowth, stale row rejection, scroll */
    im_listview lv{}; CHECK(im_listview_init(&lv, alloc, &pal), "lv init");
    lv.on_selection_changed = on_lv_sel;
    im_listview_set_items(&lv, 3, get_row_a, nullptr);
    im_peer_id lvp = IM_PEER_NONE, r0 = IM_PEER_NONE, r1 = IM_PEER_NONE, r2 = IM_PEER_NONE;
    CHECK(im_listview_create_peer(&lv, &pt, root, &lvp) == IM_PEER_OK, "lv peer");
    im_peer_info lvi{};
    CHECK(im_peer_get_info(&pt, lvp, &lvi) == IM_PEER_OK && lvi.role == IM_ROLE_LIST &&
          std::strcmp(lvi.inventory_id, "controls:ListView") == 0, "lv role+inv");
    im_listview_set_focus(&lv, true);
    CHECK(im_peer_get_info(&pt, lvp, &lvi) == IM_PEER_OK && (lvi.state_flags & IM_PEER_STATE_FOCUSED), "lv focus synced");
    CHECK(im_listview_create_row_peer(&lv, &pt, 0, &r0) == IM_PEER_OK, "row 0");
    CHECK(im_listview_create_row_peer(&lv, &pt, 1, &r1) == IM_PEER_OK, "row 1");
    CHECK(im_listview_create_row_peer(&lv, &pt, 2, &r2) == IM_PEER_OK, "row 2 disabled");
    /* Mode NONE refuses selection */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_NONE);
    CHECK(im_peer_selection_item_select(&pt, r0) == IM_PEER_ERR_UNSUPPORTED, "NONE mode refuses select");
    /* Mode SINGLE allows select, refuses multi-add */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_SINGLE);
    CHECK(im_peer_selection_item_select(&pt, r0) == IM_PEER_OK && im_listview_is_selected(&lv, 0), "SINGLE select r0");
    CHECK(im_peer_selection_item_add(&pt, r1) == IM_PEER_ERR_INVALID, "SINGLE refuses add");
    /* Mode EXTENDED allows add and remove */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_EXTENDED);
    CHECK(im_peer_selection_item_add(&pt, r1) == IM_PEER_OK && im_listview_is_selected(&lv, 0) && im_listview_is_selected(&lv, 1), "EXTENDED add r1");
    CHECK(im_peer_selection_item_remove(&pt, r0) == IM_PEER_OK && !im_listview_is_selected(&lv, 0) && im_listview_is_selected(&lv, 1), "EXTENDED remove r0");
    /* Mode MULTIPLE */
    im_listview_set_selection_mode(&lv, IM_LIST_SELECT_MULTIPLE);
    CHECK(im_peer_selection_item_select(&pt, r0) == IM_PEER_OK && im_listview_is_selected(&lv, 0), "MULTIPLE select r0");
    CHECK(im_peer_selection_item_select(&pt, r2) == IM_PEER_ERR_DISABLED, "disabled row refused");
    /* Shrink and regrowth invalidates old row peers */
    im_listview_set_row_count(&lv, 1, 100 * IM_ONE);
    CHECK(im_peer_selection_item_select(&pt, r1) == IM_PEER_ERR_REMOVED, "shrink invalidates r1");
    im_listview_set_row_count(&lv, 3, 100 * IM_ONE);
    CHECK(im_peer_selection_item_select(&pt, r1) == IM_PEER_ERR_REMOVED, "regrowth keeps stale r1 invalid");
    /* Source replacement at UNCHANGED row_count (3 -> 3) must invalidate a FRESH live row handle r_fresh! */
    im_peer_id r_fresh = IM_PEER_NONE;
    CHECK(im_listview_create_row_peer(&lv, &pt, 0, &r_fresh) == IM_PEER_OK, "fresh row 0 before source swap");
    CHECK(im_peer_selection_item_select(&pt, r_fresh) == IM_PEER_OK, "fresh row 0 selectable before swap");
    im_listview_set_items(&lv, 3, get_row_b, nullptr);
    CHECK(im_peer_selection_item_select(&pt, r_fresh) == IM_PEER_ERR_REMOVED, "stale row invalidated on unchanged-count source swap");
    im_peer_id found = IM_PEER_NONE, found2 = IM_PEER_NONE;
    CHECK(im_peer_find_item_by_property(&pt, lvp, IM_PEER_NONE, IM_PEER_PROP_NAME, "Two", 3, &found) == IM_PEER_OK && found != IM_PEER_NONE, "FindItemByProperty");
    CHECK(im_peer_find_item_by_property(&pt, lvp, IM_PEER_NONE, IM_PEER_PROP_NAME, "Two", 3, &found2) == IM_PEER_OK && found2 == found, "FindItemByProperty returns unique existing row peer");
    CHECK(im_peer_realize(&pt, found) == IM_PEER_OK, "Realize row");
    /* Offscreen row realization: 20 rows in 120-DIP viewport -> row 15 starts OFFSCREEN, realize scrolls & clears OFFSCREEN */
    im_listview_set_row_count(&lv, 20u, 120 * IM_ONE);
    CHECK(im_peer_set_bounds(&pt, lvp, (im_rect){0, 0, 200 * IM_ONE, 120 * IM_ONE}) == IM_PEER_OK, "lv viewport bounds");
    im_peer_id r15 = IM_PEER_NONE;
    CHECK(im_listview_create_row_peer(&lv, &pt, 15u, &r15) == IM_PEER_OK, "create offscreen row 15");
    im_peer_info r15i{};
    CHECK(im_peer_get_info(&pt, r15, &r15i) == IM_PEER_OK && (r15i.state_flags & IM_PEER_STATE_OFFSCREEN) != 0u, "row 15 initially offscreen");
    CHECK(im_peer_realize(&pt, r15) == IM_PEER_OK, "realize row 15");
    CHECK(lv.scroll_y > 0, "realize scrolled viewport");
    CHECK(im_peer_get_info(&pt, r15, &r15i) == IM_PEER_OK && (r15i.state_flags & IM_PEER_STATE_OFFSCREEN) == 0u &&
          r15i.bounds.top >= 0 && r15i.bounds.bottom <= 120 * IM_ONE, "row 15 visible with in-viewport bounds");
    /* Large 1,000,000-row virtualized list scroll percentage must not overflow 64-bit arithmetic */
    im_listview_set_row_count(&lv, 1000000u, 200 * IM_ONE);
    CHECK(im_peer_scroll_set_percent(&pt, lvp, IM_FIXED_AUTO, 100 * IM_ONE) == IM_PEER_OK, "1M rows 100% scroll");
    im_peer_scroll_info sinfo{};
    CHECK(im_peer_scroll_get(&pt, lvp, &sinfo) == IM_PEER_OK && sinfo.vertical_percent == 100 * IM_ONE, "1M rows 100% readback");
    CHECK(g_sel_changes > 0, "lv selection changes reach on_selection_changed");
    im_listview_destroy(&lv);

    /* Transactional OOM rollback and clean retry on toggle peer creation + transactional rebind OOM */
    im_allocator fail_alloc = {f_alloc, f_realloc, c_free, nullptr};
    im_peer_tree pt_oom{};
    CHECK(im_peer_tree_init(&pt_oom, fail_alloc) == IM_PEER_OK, "oom tree init");
    im_peer_id oom_root = IM_PEER_NONE;
    CHECK(im_peer_create(&pt_oom, IM_PEER_NONE, &rdesc, &oom_root) == IM_PEER_OK, "oom root");
    im_toggle tg_oom{}; im_toggle_init(&tg_oom, &pal);
    im_toggle_set_labels(&tg_oom, nullptr, "OomHeader", 9, "On", 2, "Off", 3);
    g_fail_alloc_after = 0;
    im_peer_id oom_tp = IM_PEER_NONE;
    CHECK(im_toggle_create_peer(&tg_oom, &pt_oom, oom_root, &oom_tp) == IM_PEER_ERR_NO_MEMORY, "oom create fails cleanly");
    CHECK(tg_oom.peer_tree == nullptr && tg_oom.peer_id == IM_PEER_NONE && oom_tp == IM_PEER_NONE, "oom left no partial binding");
    g_fail_alloc_after = -1;
    CHECK(im_toggle_create_peer(&tg_oom, &pt_oom, oom_root, &oom_tp) == IM_PEER_OK && oom_tp != IM_PEER_NONE, "oom retry succeeds");
    /* Rebinding tg_oom to pt with failing alloc in pt_oom2 must preserve tg_oom's existing binding on pt_oom */
    im_peer_tree pt_oom2{};
    CHECK(im_peer_tree_init(&pt_oom2, fail_alloc) == IM_PEER_OK, "oom2 tree init");
    im_peer_id oom2_root = IM_PEER_NONE;
    CHECK(im_peer_create(&pt_oom2, IM_PEER_NONE, &rdesc, &oom2_root) == IM_PEER_OK, "oom2 root");
    g_fail_alloc_after = 0;
    im_peer_id rebind_tp = IM_PEER_NONE;
    CHECK(im_toggle_create_peer(&tg_oom, &pt_oom2, oom2_root, &rebind_tp) == IM_PEER_ERR_NO_MEMORY, "rebind oom fails");
    CHECK(tg_oom.peer_tree == &pt_oom && tg_oom.peer_id == oom_tp && im_peer_is_alive(&pt_oom, oom_tp), "rebind oom preserved old binding");
    g_fail_alloc_after = -1;
    /* ListView row creation OOM rollback leaves child_count unchanged and retry succeeds */
    im_listview lv_oom{}; CHECK(im_listview_init(&lv_oom, alloc, &pal), "lv_oom init");
    im_listview_set_items(&lv_oom, 3, get_row_b, nullptr);
    im_peer_id lvo_id = IM_PEER_NONE, lvo_row = IM_PEER_NONE;
    CHECK(im_listview_create_peer(&lv_oom, &pt_oom, oom_root, &lvo_id) == IM_PEER_OK, "lv_oom peer");
    g_fail_alloc_after = 0;
    CHECK(im_listview_create_row_peer(&lv_oom, &pt_oom, 0u, &lvo_row) == IM_PEER_ERR_NO_MEMORY && lvo_row == IM_PEER_NONE, "lv row oom fails cleanly");
    im_peer_info lvoi{};
    CHECK(im_peer_get_info(&pt_oom, lvo_id, &lvoi) == IM_PEER_OK && lvoi.child_count == 0u, "lv row oom left 0 children");
    g_fail_alloc_after = -1;
    CHECK(im_listview_create_row_peer(&lv_oom, &pt_oom, 0u, &lvo_row) == IM_PEER_OK && lvo_row != IM_PEER_NONE, "lv row oom retry succeeds");
    im_listview_destroy(&lv_oom);
    im_toggle_destroy(&tg_oom);
    im_peer_tree_destroy(&pt_oom2);
    im_peer_tree_destroy(&pt_oom);

    /* Listener removing newly created peer during STRUCTURE_CHILD_ADDED must return IM_PEER_ERR_REMOVED */
    auto kill_new_child = [](im_peer_tree *t, const im_peer_event *ev, void *c) {
        (void)c;
        if (ev->kind == IM_PEER_EVENT_STRUCTURE_CHILD_ADDED && ev->related_peer != IM_PEER_NONE) {
            (void)im_peer_remove(t, ev->related_peer);
        }
    };
    im_peer_tree pt_kill{};
    CHECK(im_peer_tree_init(&pt_kill, alloc) == IM_PEER_OK, "kill tree init");
    im_peer_id kroot = IM_PEER_NONE, kchild = IM_PEER_NONE;
    CHECK(im_peer_create(&pt_kill, IM_PEER_NONE, &rdesc, &kroot) == IM_PEER_OK, "kroot");
    uint64_t klid = 0;
    CHECK(im_peer_add_listener(&pt_kill, kill_new_child, nullptr, &klid) == IM_PEER_OK, "add kill listener");
    CHECK(im_peer_create(&pt_kill, kroot, &rdesc, &kchild) == IM_PEER_ERR_REMOVED && kchild == IM_PEER_NONE, "listener-killed create returns REMOVED");
    im_peer_tree_destroy(&pt_kill);

    /* Emit actual SDK Button (enabled, focused, disabled) & Border peer metadata for full field-by-field comparison against tests/reference/cases.json */
    im_button b_en{}; im_button_init(&b_en, IM_BUTTON, &pal);
    im_button b_foc{}; im_button_init(&b_foc, IM_BUTTON, &pal);
    im_button b_dis{}; im_button_init(&b_dis, IM_BUTTON, &pal);
    im_button_set_enabled(&b_dis, false, 0);
    im_peer_id ben_id = IM_PEER_NONE, bfoc_id = IM_PEER_NONE, bdis_id = IM_PEER_NONE, bord_id = IM_PEER_NONE;
    CHECK(im_button_create_peer(&b_en, &pt, root, &ben_id) == IM_PEER_OK, "b_en peer");
    CHECK(im_button_create_peer(&b_foc, &pt, root, &bfoc_id) == IM_PEER_OK, "b_foc peer");
    CHECK(im_button_create_peer(&b_dis, &pt, root, &bdis_id) == IM_PEER_OK, "b_dis peer");
    CHECK(im_peer_set_focus(&pt, bfoc_id) == IM_PEER_OK, "b_foc focus");
    CHECK(im_peer_set_automation_id(&pt, bfoc_id, "ScriptedButton", 14) == IM_PEER_OK, "b_foc aid");
    CHECK(im_peer_set_automation_id(&pt, bdis_id, "DisabledButton", 14) == IM_PEER_OK, "b_dis aid");
    im_peer_desc bord_desc{};
    bord_desc.role = IM_ROLE_PANE;
    bord_desc.state_flags = IM_PEER_STATE_ENABLED;
    CHECK(im_peer_create(&pt, root, &bord_desc, &bord_id) == IM_PEER_OK, "bord peer");
    im_peer_info bei{}, bfi{}, bdi{}, boi{};
    CHECK(im_peer_get_info(&pt, ben_id, &bei) == IM_PEER_OK && im_peer_get_info(&pt, bfoc_id, &bfi) == IM_PEER_OK &&
          im_peer_get_info(&pt, bdis_id, &bdi) == IM_PEER_OK && im_peer_get_info(&pt, bord_id, &boi) == IM_PEER_OK,
          "sdk btn+border infos");
    char ben_name[64] = "", bfoc_name[64] = "", bdis_name[64] = "", bord_name[64] = "";
    size_t nlen2 = 0;
    (void)im_peer_compute_name(&pt, ben_id, ben_name, sizeof(ben_name), &nlen2);
    (void)im_peer_compute_name(&pt, bfoc_id, bfoc_name, sizeof(bfoc_name), &nlen2);
    (void)im_peer_compute_name(&pt, bdis_id, bdis_name, sizeof(bdis_name), &nlen2);
    (void)im_peer_compute_name(&pt, bord_id, bord_name, sizeof(bord_name), &nlen2);
    std::printf("SDK_BTN_EN=%s|%s|%s|%d|%d|%s|%u\n",
                bei.role == IM_ROLE_BUTTON ? "Button" : "Other",
                ben_name, bei.automation_id ? bei.automation_id : "",
                (bei.effective_state_flags & IM_PEER_STATE_ENABLED) ? 1 : 0,
                (bei.effective_state_flags & IM_PEER_STATE_FOCUSED) ? 1 : 0,
                im_peer_supports_pattern(&pt, ben_id, IM_PAT_INVOKE) ? "Invoke" : "",
                (unsigned)bei.child_count);
    std::printf("SDK_BTN_FOC=%s|%s|%s|%d|%d|%s|%u\n",
                bfi.role == IM_ROLE_BUTTON ? "Button" : "Other",
                bfoc_name, bfi.automation_id ? bfi.automation_id : "",
                (bfi.effective_state_flags & IM_PEER_STATE_ENABLED) ? 1 : 0,
                (bfi.effective_state_flags & IM_PEER_STATE_FOCUSED) ? 1 : 0,
                im_peer_supports_pattern(&pt, bfoc_id, IM_PAT_INVOKE) ? "Invoke" : "",
                (unsigned)bfi.child_count);
    std::printf("SDK_BTN_DIS=%s|%s|%s|%d|%d|%s|%u\n",
                bdi.role == IM_ROLE_BUTTON ? "Button" : "Other",
                bdis_name, bdi.automation_id ? bdi.automation_id : "",
                (bdi.effective_state_flags & IM_PEER_STATE_ENABLED) ? 1 : 0,
                (bdi.effective_state_flags & IM_PEER_STATE_FOCUSED) ? 1 : 0,
                im_peer_supports_pattern(&pt, bdis_id, IM_PAT_INVOKE) ? "Invoke" : "",
                (unsigned)bdi.child_count);
    std::printf("SDK_BORDER=%s|%s|%s|%d|%d|%s|%u\n",
                boi.role == IM_ROLE_PANE ? "Border" : "Other",
                bord_name, boi.automation_id ? boi.automation_id : "",
                (boi.effective_state_flags & IM_PEER_STATE_ENABLED) ? 1 : 0,
                (boi.effective_state_flags & IM_PEER_STATE_FOCUSED) ? 1 : 0,
                boi.pattern_mask == 0u ? "" : "Other",
                (unsigned)boi.child_count);
    im_button_destroy(&b_en);
    im_button_destroy(&b_foc);
    im_button_destroy(&b_dis);

    /* Peer-tree destroyed BEFORE controls must detach cleanly (zero UAF when controls are later updated/destroyed). */
    im_button btn2{}; im_button_init(&btn2, IM_BUTTON, &pal);
    im_peer_id bp2 = IM_PEER_NONE;
    CHECK(im_button_create_peer(&btn2, &pt, root, &bp2) == IM_PEER_OK, "btn2 peer");
    im_peer_tree_destroy(&pt);
    CHECK(btn2.peer_tree == nullptr && btn2.peer_id == IM_PEER_NONE, "peer_tree destroy detached btn2");
    im_button_set_label(&btn2, nullptr, "AfterTreeDestroy", 16);
    im_button_destroy(&btn2);
    std::printf("PHASE1_CONTROLS_CXX23_OK\n");
    return 0;
}
'''
        res = self._compile_and_run_c(driver, cxx=True)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("PHASE1_CONTROLS_CXX23_OK", res.stdout)

        # Verify stored WinUI automation dump parity in tests/reference/cases.json (must exist, never skip).
        # Parse ACTUAL compiled SDK Button & Border peer output dynamically from res.stdout and compare all 26 Buttons + 10 Borders.
        sdk_map = {}
        for line in res.stdout.splitlines():
            if line.startswith(("SDK_BTN_", "SDK_BORDER")):
                k, v = line.split("=", 1)
                role, name_s, aid_s, en_s, foc_s, pats_s, ch_s = v.split("|")
                pats = [p for p in pats_s.split(",") if p]
                sdk_map[k] = (role, name_s, aid_s, en_s == "1", foc_s == "1", pats, int(ch_s))
        self.assertIn("SDK_BTN_EN", sdk_map)
        self.assertIn("SDK_BTN_FOC", sdk_map)
        self.assertIn("SDK_BTN_DIS", sdk_map)
        self.assertIn("SDK_BORDER", sdk_map)
        cases_path = ROOT / "tests" / "reference" / "cases.json"
        self.assertTrue(cases_path.is_file(), f"missing stored WinUI reference cases: {cases_path}")
        cases = json.loads(cases_path.read_text(encoding="utf-8")).get("cases", [])
        btn_cases = [c for c in cases if isinstance(c.get("automation"), dict) and c["automation"].get("ControlType") == "Button"]
        border_cases = [
            c for c in cases
            if c.get("control") == "probe" and isinstance(c.get("automation"), dict) and c["automation"].get("ControlType") == "Border"
        ]
        self.assertEqual(len(btn_cases), 26, "expected all 26 stored Button automation dumps in tests/reference/cases.json")
        self.assertEqual(len(border_cases), 10, "expected all 10 stored probe Border automation dumps in tests/reference/cases.json")
        for bc in btn_cases:
            auto = bc["automation"]
            cid = bc.get("id")
            ref_tuple = (
                auto.get("ControlType"),
                auto.get("Name", ""),
                auto.get("AutomationId", ""),
                bool(auto.get("IsEnabled", True)),
                bool(auto.get("HasKeyboardFocus", False)),
                list(auto.get("Patterns", [])),
                len(auto.get("Children", [])),
            )
            if cid == "button-ReallyDisabled-Dark":
                want_full = sdk_map["SDK_BTN_DIS"]
            elif cid == "button-Script-Dark":
                want_full = sdk_map["SDK_BTN_FOC"]
            else:
                want_full = sdk_map["SDK_BTN_EN"]
                # Cases with explicit XAML x:Name carry that AutomationId; verify exact set membership and all other fields.
                if cid in ("button-Normal-Dark", "button-Normal-Dark-RTL", "button-Icon-Dark-s150"):
                    want_full = (want_full[0], want_full[1], auto.get("AutomationId", ""), want_full[3], want_full[4], want_full[5], want_full[6])
            self.assertEqual(want_full, ref_tuple, f"SDK Button peer mismatch against stored WinUI case {cid}")
        for brc in border_cases:
            auto = brc["automation"]
            ref_tuple = (
                auto.get("ControlType"),
                auto.get("Name", ""),
                auto.get("AutomationId", ""),
                bool(auto.get("IsEnabled", True)),
                bool(auto.get("HasKeyboardFocus", False)),
                list(auto.get("Patterns", [])),
                len(auto.get("Children", [])),
            )
            self.assertEqual(sdk_map["SDK_BORDER"], ref_tuple, f"SDK Border peer mismatch against stored WinUI case {brc.get('id')}")

        # Negative contract check: swapping toggle's inventory ID to controls:ToggleButton must fail check_control.py.
        with tempfile.TemporaryDirectory() as td:
            tr = Path(td)
            shutil.copy2(ROOT / "inventory.json", tr / "inventory.json")
            (tr / "ui" / "controls").mkdir(parents=True)
            shutil.copy2(ROOT / "ui" / "controls" / "toggle.c", tr / "ui" / "controls" / "toggle.c")
            bad_h = (ROOT / "ui" / "controls" / "toggle.h").read_text(encoding="utf-8").replace(
                "controls:ToggleSwitch", "controls:ToggleButton"
            )
            (tr / "ui" / "controls" / "toggle.h").write_text(bad_h, encoding="utf-8")
            rc = subprocess.run(
                [sys.executable, str(ROOT / "tools" / "check_control.py"), "toggle", "--root", str(tr)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(rc.returncode, 0)
            self.assertIn("[automation]", rc.stderr)


class PopupAndFlyoutTests(unittest.TestCase):
    """Verify D05 T01 s3: 13 WinUI placements, nested light-dismiss stack, focus return,
    shared shadow cache, opening motion, premultiplied-alpha backdrop compositing, and Window peer."""

    def test_popup_13_placements_nesting_focus_shadow_cache_premul_and_window_peer(self):
        driver = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "accent.h"
#include "button.h"
#include "draw.h"
#include "font.h"
#include "host.h"
#include "layer.h"
#include "material.h"
#include "placement.h"
#include "popup.h"
#include "peer.h"

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); return 1; } } while (0)

static void *c_alloc(void *c, size_t n) { (void)c; return malloc(n); }
static void *c_realloc(void *c, void *p, size_t o, size_t n) { (void)c; (void)o; return realloc(p, n); }
static void c_free(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }

static int g_closed_count = 0;
static im_popup_close_reason g_last_reason = IM_POPUP_CLOSE_PROGRAMMATIC;
static void on_p_closed(im_popup_id id, im_popup_close_reason r, void *c) {
    (void)id; (void)c; g_closed_count++; g_last_reason = r;
}

static im_host_popup_desc g_fake_hdesc;
static im_host_popup_handle g_fake_hnext = 100u;
static int g_fake_hopen_count = 0, g_fake_hclose_count = 0;
static im_host_result fake_popup_open(void *ctx, const im_host_popup_desc *d, im_host_popup_handle *out_h) {
    (void)ctx; g_fake_hdesc = *d; *out_h = g_fake_hnext++; g_fake_hopen_count++; return IM_HOST_OK;
}
static im_host_result fake_popup_close(void *ctx, im_host_popup_handle h) {
    (void)ctx; (void)h; g_fake_hclose_count++; return IM_HOST_OK;
}
static uint32_t fake_now_ms(void *ctx) { (void)ctx; return 5000u; }
static bool g_fake_backdrop_active = false;
static im_host_result fake_present_materials(void *ctx, const im_material_region *regions, uint32_t count) {
    (void)ctx;
    g_fake_backdrop_active = false;
    for (uint32_t i = 0u; i < count; i++) {
        if (im_material_region_covers_client(&regions[i], 320, 240)) {
            g_fake_backdrop_active = true;
            break;
        }
    }
    return IM_HOST_OK;
}

/* Independent WinUI FlyoutBase geometric oracle for all 14 placement modes. */
static void winui_oracle_place(im_popup_rect anchor, int32_t w_dip, int32_t h_dip,
                               const im_placement_options *opts, const im_popup_monitor *mons, int32_t mcnt,
                               im_popup_rect *out_rect, int32_t *out_mi) {
    int32_t best_m = 0;
    int64_t best_area = -1;
    bool best_ctr = false;
    int64_t acx0 = (int64_t)anchor.left + ((int64_t)anchor.right - (int64_t)anchor.left) / 2;
    int64_t acy0 = (int64_t)anchor.top + ((int64_t)anchor.bottom - (int64_t)anchor.top) / 2;
    for (int32_t i = 0; i < mcnt; i++) {
        int64_t il = anchor.left > mons[i].work_area.left ? anchor.left : mons[i].work_area.left;
        int64_t it = anchor.top > mons[i].work_area.top ? anchor.top : mons[i].work_area.top;
        int64_t ir = anchor.right < mons[i].work_area.right ? anchor.right : mons[i].work_area.right;
        int64_t ib = anchor.bottom < mons[i].work_area.bottom ? anchor.bottom : mons[i].work_area.bottom;
        int64_t area = (ir > il && ib > it) ? (ir - il) * (ib - it) : 0;
        bool has_ctr = (acx0 >= mons[i].work_area.left && acx0 < mons[i].work_area.right &&
                        acy0 >= mons[i].work_area.top && acy0 < mons[i].work_area.bottom);
        if (area > best_area || (area == best_area && has_ctr && !best_ctr)) {
            best_area = area; best_ctr = has_ctr; best_m = i;
        }
    }
    *out_mi = best_m;
    im_popup_rect wk = mons[best_m].work_area;
    int32_t dpi = mons[best_m].dpi > 0 ? mons[best_m].dpi : 96;
    int64_t w = ((int64_t)w_dip * dpi + 48) / 96; if (w < 1) w = 1;
    int64_t h = ((int64_t)h_dip * dpi + 48) / 96; if (h < 1) h = 1;
    int64_t wl = (int64_t)wk.left + opts->margin_px, wt = (int64_t)wk.top + opts->margin_px;
    int64_t wr = (int64_t)wk.right - opts->margin_px, wb = (int64_t)wk.bottom - opts->margin_px;
    if (w > wr - wl) w = wr - wl;
    if (h > wb - wt) h = wb - wt;
    im_placement_mode m = opts->mode;
    if (m == IM_PLACE_AUTO) m = IM_PLACE_TOP;
    if (opts->flow_rtl) {
        if (m == IM_PLACE_LEFT) m = IM_PLACE_RIGHT;
        else if (m == IM_PLACE_RIGHT) m = IM_PLACE_LEFT;
        else if (m == IM_PLACE_TOP_EDGE_ALIGNED_LEFT) m = IM_PLACE_TOP_EDGE_ALIGNED_RIGHT;
        else if (m == IM_PLACE_TOP_EDGE_ALIGNED_RIGHT) m = IM_PLACE_TOP_EDGE_ALIGNED_LEFT;
        else if (m == IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT) m = IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT;
        else if (m == IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT) m = IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT;
        else if (m == IM_PLACE_LEFT_EDGE_ALIGNED_TOP) m = IM_PLACE_RIGHT_EDGE_ALIGNED_TOP;
        else if (m == IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM) m = IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM;
        else if (m == IM_PLACE_RIGHT_EDGE_ALIGNED_TOP) m = IM_PLACE_LEFT_EDGE_ALIGNED_TOP;
        else if (m == IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM) m = IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM;
    }
    int64_t acx = ((int64_t)anchor.left + (int64_t)anchor.right) / 2;
    int64_t acy = ((int64_t)anchor.top + (int64_t)anchor.bottom) / 2;
    int64_t off = opts->offset_px;
    int64_t x = 0, y = 0;
    im_placement_mode cands[5];
    int ncand = 0;
    if (opts->mode == IM_PLACE_AUTO) {
        cands[0] = IM_PLACE_TOP; cands[1] = IM_PLACE_BOTTOM;
        cands[2] = opts->flow_rtl ? IM_PLACE_RIGHT : IM_PLACE_LEFT;
        cands[3] = opts->flow_rtl ? IM_PLACE_LEFT : IM_PLACE_RIGHT;
        cands[4] = IM_PLACE_FULL;
        ncand = 5;
    } else {
        cands[0] = m; ncand = 1;
        if (opts->allow_flip && m != IM_PLACE_FULL) {
            im_placement_mode fm = m;
            if (m == IM_PLACE_TOP) fm = IM_PLACE_BOTTOM;
            else if (m == IM_PLACE_BOTTOM) fm = IM_PLACE_TOP;
            else if (m == IM_PLACE_LEFT) fm = IM_PLACE_RIGHT;
            else if (m == IM_PLACE_RIGHT) fm = IM_PLACE_LEFT;
            else if (m == IM_PLACE_TOP_EDGE_ALIGNED_LEFT) fm = IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT;
            else if (m == IM_PLACE_TOP_EDGE_ALIGNED_RIGHT) fm = IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT;
            else if (m == IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT) fm = IM_PLACE_TOP_EDGE_ALIGNED_LEFT;
            else if (m == IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT) fm = IM_PLACE_TOP_EDGE_ALIGNED_RIGHT;
            else if (m == IM_PLACE_LEFT_EDGE_ALIGNED_TOP) fm = IM_PLACE_RIGHT_EDGE_ALIGNED_TOP;
            else if (m == IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM) fm = IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM;
            else if (m == IM_PLACE_RIGHT_EDGE_ALIGNED_TOP) fm = IM_PLACE_LEFT_EDGE_ALIGNED_TOP;
            else if (m == IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM) fm = IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM;
            cands[1] = fm; ncand = 2;
        }
    }
    int64_t first_x = 0, first_y = 0;
    bool picked = false;
    for (int ci = 0; ci < ncand; ci++) {
        im_placement_mode cm = cands[ci];
        int64_t cx = 0, cy = 0;
        switch (cm) {
        case IM_PLACE_TOP: cx = acx - w / 2; cy = (int64_t)anchor.top - off - h; break;
        case IM_PLACE_BOTTOM: cx = acx - w / 2; cy = (int64_t)anchor.bottom + off; break;
        case IM_PLACE_LEFT: cx = (int64_t)anchor.left - off - w; cy = acy - h / 2; break;
        case IM_PLACE_RIGHT: cx = (int64_t)anchor.right + off; cy = acy - h / 2; break;
        case IM_PLACE_FULL: cx = ((int64_t)wk.left + (int64_t)wk.right - w) / 2; cy = ((int64_t)wk.top + (int64_t)wk.bottom - h) / 2; break;
        case IM_PLACE_TOP_EDGE_ALIGNED_LEFT: cx = anchor.left; cy = (int64_t)anchor.top - off - h; break;
        case IM_PLACE_TOP_EDGE_ALIGNED_RIGHT: cx = (int64_t)anchor.right - w; cy = (int64_t)anchor.top - off - h; break;
        case IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT: cx = anchor.left; cy = (int64_t)anchor.bottom + off; break;
        case IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT: cx = (int64_t)anchor.right - w; cy = (int64_t)anchor.bottom + off; break;
        case IM_PLACE_LEFT_EDGE_ALIGNED_TOP: cx = (int64_t)anchor.left - off - w; cy = anchor.top; break;
        case IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM: cx = (int64_t)anchor.left - off - w; cy = (int64_t)anchor.bottom - h; break;
        case IM_PLACE_RIGHT_EDGE_ALIGNED_TOP: cx = (int64_t)anchor.right + off; cy = anchor.top; break;
        case IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM: cx = (int64_t)anchor.right + off; cy = (int64_t)anchor.bottom - h; break;
        default: cx = acx - w / 2; cy = (int64_t)anchor.top - off - h; break;
        }
        if (ci == 0) { first_x = cx; first_y = cy; }
        bool fits = true;
        if (cm == IM_PLACE_TOP || cm == IM_PLACE_TOP_EDGE_ALIGNED_LEFT || cm == IM_PLACE_TOP_EDGE_ALIGNED_RIGHT) fits = (cy >= wt);
        else if (cm == IM_PLACE_BOTTOM || cm == IM_PLACE_BOTTOM_EDGE_ALIGNED_LEFT || cm == IM_PLACE_BOTTOM_EDGE_ALIGNED_RIGHT) fits = (cy + h <= wb);
        else if (cm == IM_PLACE_LEFT || cm == IM_PLACE_LEFT_EDGE_ALIGNED_TOP || cm == IM_PLACE_LEFT_EDGE_ALIGNED_BOTTOM) fits = (cx >= wl);
        else if (cm == IM_PLACE_RIGHT || cm == IM_PLACE_RIGHT_EDGE_ALIGNED_TOP || cm == IM_PLACE_RIGHT_EDGE_ALIGNED_BOTTOM) fits = (cx + w <= wr);
        if (fits) { x = cx; y = cy; picked = true; break; }
    }
    if (!picked) { x = first_x; y = first_y; }
    if (x + w > wr) x = wr - w;
    if (x < wl) x = wl;
    if (y + h > wb) y = wb - h;
    if (y < wt) y = wt;
    *out_rect = (im_popup_rect){(int32_t)x, (int32_t)y, (int32_t)(x + w), (int32_t)(y + h)};
}

int main(void) {
    im_allocator alloc = {c_alloc, c_realloc, c_free, NULL};
    /* 1. 500 seeded random targets across all 13 WinUI placements + Auto with flipping, sliding, RTL, mixed DPI. */
    im_popup_monitor mons[2] = {
        { {0, 0, 1920, 1040}, 96 },
        { {1920, 0, 3840, 1080}, 144 }
    };
    uint32_t rng = 0xCAFEBABEu;
    for (int t = 0; t < 500; t++) {
        rng = rng * 1664525u + 1013904223u;
        int32_t ax = (int32_t)((rng >> 8) % 3700u);
        int32_t ay = (int32_t)((rng >> 18) % 980u);
        im_popup_rect anchor = {ax, ay, ax + 60, ay + 32};
        im_placement_options opts;
        memset(&opts, 0, sizeof(opts));
        opts.mode = (im_placement_mode)(t % 14);
        opts.offset_px = 4;
        opts.margin_px = 8;
        opts.flow_rtl = ((t & 1) != 0);
        opts.allow_flip = true;
        opts.allow_slide = true;
        im_placement_result pr;
        CHECK(im_placement_compute(anchor, 220, 140, &opts, mons, 2, &pr), "placement compute ok");
        im_popup_rect want_r;
        int32_t want_mi = -1;
        winui_oracle_place(anchor, 220, 140, &opts, mons, 2, &want_r, &want_mi);
        CHECK(pr.monitor_index == want_mi &&
              pr.rect.left == want_r.left && pr.rect.top == want_r.top &&
              pr.rect.right == want_r.right && pr.rect.bottom == want_r.bottom,
              "500-target placement exact rectangle matches WinUI oracle");
        im_popup_rect w = mons[pr.monitor_index].work_area;
        CHECK(pr.rect.left >= w.left && pr.rect.top >= w.top &&
              pr.rect.right <= w.right && pr.rect.bottom <= w.bottom, "placement wholly inside work area");
    }
    /* Flipping, disabled-flip, disabled-slide, RTL, and IM_PLACE_FULL exact rectangle checks. */
    im_placement_options flip_o = {IM_PLACE_BOTTOM, 4, 0, false, true, true};
    im_placement_result flip_r;
    CHECK(im_placement_compute((im_popup_rect){400, 990, 480, 1030}, 160, 120, &flip_o, mons, 1, &flip_r), "flip ok");
    CHECK(flip_r.flipped && flip_r.actual_mode == IM_PLACE_TOP && flip_r.rect.bottom == 986 && flip_r.rect.top == 866, "bottom flipped to exact top");
    im_placement_options noflip_o = {IM_PLACE_BOTTOM, 4, 8, false, false, false};
    CHECK(im_placement_compute((im_popup_rect){400, 990, 480, 1030}, 160, 120, &noflip_o, mons, 1, &flip_r), "noflip ok");
    CHECK(!flip_r.flipped && !flip_r.slid && flip_r.rect.top == 1034 && flip_r.rect.bottom == 1154, "disabled flip/slide does not flip or slide");
    im_placement_options full_o = {IM_PLACE_FULL, 0, 10, false, true, true};
    CHECK(im_placement_compute((im_popup_rect){100, 100, 140, 130}, 200, 100, &full_o, mons, 1, &flip_r), "full ok");
    CHECK(flip_r.actual_mode == IM_PLACE_FULL && flip_r.rect.left == 860 && flip_r.rect.top == 470, "IM_PLACE_FULL centered");
    im_placement_options rtl_o = {IM_PLACE_LEFT, 4, 0, true, false, true};
    CHECK(im_placement_compute((im_popup_rect){500, 300, 560, 340}, 120, 80, &rtl_o, mons, 1, &flip_r), "rtl ok");
    CHECK(flip_r.actual_mode == IM_PLACE_RIGHT && flip_r.rect.left == 564 && flip_r.rect.right == 684, "RTL mirrors LEFT->RIGHT");

    /* 2. Peer tree + Popup manager: own-window unclipped, 3-level nested Escape, focus return, Window peer. */
    im_peer_tree pt;
    CHECK(im_peer_tree_init(&pt, alloc) == IM_PEER_OK, "pt init");
    im_peer_desc rd; memset(&rd, 0, sizeof(rd));
    rd.role = IM_ROLE_WINDOW; rd.state_flags = IM_PEER_STATE_ENABLED;
    im_peer_id root = IM_PEER_NONE, opener = IM_PEER_NONE;
    CHECK(im_peer_create(&pt, IM_PEER_NONE, &rd, &root) == IM_PEER_OK, "root");
    rd.role = IM_ROLE_BUTTON; rd.state_flags = IM_PEER_STATE_ENABLED | IM_PEER_STATE_KEYBOARD_FOCUSABLE;
    CHECK(im_peer_create(&pt, root, &rd, &opener) == IM_PEER_OK, "opener");
    CHECK(im_peer_set_focus(&pt, opener) == IM_PEER_OK && pt.focused_peer == opener, "opener focused");

    im_popup_manager mgr;
    im_popup_manager_init(&mgr, alloc, 4u * 1024u * 1024u, &pt, root);
    im_rect owner_b = {0, 0, 200 * IM_ONE, 150 * IM_ONE};
    im_popup_desc d1; memset(&d1, 0, sizeof(d1));
    d1.host_mode = IM_POPUP_HOST_OWN_WINDOW;
    d1.light_dismiss = IM_LIGHT_DISMISS_SWALLOW;
    d1.dismiss_on_escape = true;
    d1.dismiss_on_focus_loss = true;
    d1.dismiss_on_scroll = true;
    d1.modal = true;
    d1.trap_focus = true;
    d1.move_focus_in = true;
    d1.draw_overlay = true;
    d1.use_acrylic = true;
    d1.bounds = (im_rect){20 * IM_ONE, 20 * IM_ONE, 260 * IM_ONE, 180 * IM_ONE};
    d1.title_utf8 = "Menu1";
    d1.on_closed = on_p_closed;
    im_popup_id p1 = IM_POPUP_NONE, p2 = IM_POPUP_NONE, p3 = IM_POPUP_NONE;
    CHECK(im_popup_mgr_open(&mgr, &d1, 1000u, &p1), "open p1");
    im_rect eff1;
    CHECK(im_popup_effective_bounds(&mgr, p1, owner_b, &eff1) && eff1.right == 260 * IM_ONE && eff1.bottom == 180 * IM_ONE,
          "own-window popup is unclipped when larger than owner");
    CHECK(pt.focused_peer == mgr.stack[0].peer_id, "focus moved into p1");
    im_peer_info wpi;
    CHECK(im_peer_get_info(&pt, mgr.stack[0].peer_id, &wpi) == IM_PEER_OK &&
          wpi.role == IM_ROLE_WINDOW && (wpi.state_flags & IM_PEER_STATE_MODAL) != 0u, "Window role + modal state");
    im_peer_window_info winf;
    CHECK(im_peer_window_get(&pt, mgr.stack[0].peer_id, &winf) == IM_PEER_OK && winf.is_modal, "WindowPattern is_modal");
    CHECK(im_popup_handle_key_down(&mgr, 0x09), "Tab trapped inside modal popup");

    /* 3-level nesting: Escape closes exactly 1 level per press and returns focus when all closed. */
    im_popup_desc d2 = d1; d2.parent_popup = p1; d2.modal = false; d2.draw_overlay = false; d2.title_utf8 = "Menu2";
    d2.bounds = (im_rect){40 * IM_ONE, 40 * IM_ONE, 160 * IM_ONE, 120 * IM_ONE};
    CHECK(im_popup_mgr_open(&mgr, &d2, 1010u, &p2), "open p2");
    im_popup_desc d3 = d2; d3.parent_popup = p2; d3.title_utf8 = "Menu3";
    d3.bounds = (im_rect){60 * IM_ONE, 60 * IM_ONE, 140 * IM_ONE, 110 * IM_ONE};
    CHECK(im_popup_mgr_open(&mgr, &d3, 1020u, &p3), "open p3");
    CHECK(mgr.count == 3u, "3 nested open");
    CHECK(im_popup_handle_key_down(&mgr, 0x1B) && !im_popup_mgr_is_open(&mgr, p3) && im_popup_mgr_is_open(&mgr, p2), "Escape 1 closes p3 only");
    CHECK(im_popup_handle_key_down(&mgr, 0x1B) && !im_popup_mgr_is_open(&mgr, p2) && im_popup_mgr_is_open(&mgr, p1), "Escape 2 closes p2 only");
    CHECK(im_popup_handle_key_down(&mgr, 0x1B) && !im_popup_mgr_is_open(&mgr, p1) && mgr.count == 0u, "Escape 3 closes p1");
    CHECK(pt.focused_peer == opener, "focus returned to opener on close");

    /* 3. Outside press swallow vs pass-through + simultaneous pop-ups sharing one im_shadow_cache + detached focus fallback. */
    d1.bounds = (im_rect){40 * IM_ONE, 30 * IM_ONE, 180 * IM_ONE, 120 * IM_ONE};
    CHECK(im_popup_mgr_open(&mgr, &d1, 2000u, &p1), "reopen p1");
    im_popup_desc d_sib = d1; d_sib.parent_popup = IM_POPUP_NONE; d_sib.draw_overlay = false;
    d_sib.bounds = (im_rect){180 * IM_ONE, 40 * IM_ONE, 280 * IM_ONE, 130 * IM_ONE};
    im_popup_id p_sib = IM_POPUP_NONE;
    CHECK(im_popup_mgr_open(&mgr, &d_sib, 2000u, &p_sib), "open simultaneous sibling p_sib");
    uint32_t *fb = (uint32_t *)calloc(320u * 240u, sizeof(uint32_t));
    CHECK(fb != NULL, "fb alloc");
    im_surface surf; memset(&surf, 0, sizeof(surf));
    surf.pixels = fb; surf.width = 320; surf.height = 240; surf.stride = 320;
    surf.palette.theme = IM_LIGHT; surf.scale = IM_ONE;
    im_fixed prev_prog = -1;
    uint32_t first_cov = 0u, prev_cov = 255u;
    for (int k = 0; k < 10; k++) {
        uint32_t tms = 2000u + (uint32_t)(k * 19);
        im_fixed prog = im_popup_open_progress(&mgr, p1, tms);
        CHECK(prog > prev_prog, "opening motion monotonic across 10 instants");
        prev_prog = prog;
        for (size_t pi = 0u; pi < 320u * 240u; pi++) fb[pi] = 0xFFFFFFFFu;
        CHECK(im_popup_manager_paint(&mgr, &surf, (im_rect){0, 0, 320 * IM_ONE, 240 * IM_ONE}, tms), "render opening frame");
        /* Covered page pixel outside both pop-ups is monotonically dimmed by the modal overlay across all 10 instants. */
        uint32_t cov = fb[10 * 320 + 10] & 0xFFu;
        if (k == 0) first_cov = cov;
        if (k > 0) CHECK(cov <= prev_cov && cov < 255u && cov > 100u, "covered page pixel monotonically dimmed by modal overlay");
        prev_cov = cov;
    }
    CHECK(prev_cov < first_cov, "modal overlay dimming strictly increases from frame 0 to frame 9");
    CHECK(im_popup_manager_paint(&mgr, &surf, (im_rect){0, 0, 320 * IM_ONE, 240 * IM_ONE}, 2200u), "paint frame 1 (2 simultaneous popups)");
    uint32_t blurs_f1 = mgr.shadow_cache.blur_computations;
    CHECK(blurs_f1 > 0u, "frame 1 computed shadow blur");
    CHECK(im_popup_manager_paint(&mgr, &surf, (im_rect){0, 0, 320 * IM_ONE, 240 * IM_ONE}, 2216u), "paint frame 2 (2 simultaneous popups)");
    CHECK(mgr.shadow_cache.blur_computations == blurs_f1, "frame 2 recorded ZERO new blurs across simultaneous popups");
    /* Closing p1 must leave unrelated sibling p_sib open! */
    CHECK(im_popup_mgr_close(&mgr, p1, IM_POPUP_CLOSE_PROGRAMMATIC) && !im_popup_mgr_is_open(&mgr, p1) && im_popup_mgr_is_open(&mgr, p_sib),
          "closing p1 leaves unrelated sibling p_sib open");
    CHECK(pt.focused_peer == mgr.stack[0].peer_id, "foreground sibling retains focus");
    CHECK(im_popup_mgr_close(&mgr, p_sib, IM_POPUP_CLOSE_PROGRAMMATIC) && mgr.count == 0u, "close p_sib");
    /* Detached focus target fallback: explicitly focus opener first so prev_focus_peer == opener, then detach opener! */
    CHECK(im_peer_set_focus(&pt, opener) == IM_PEER_OK && pt.focused_peer == opener, "refocus opener before detached test");
    CHECK(im_popup_mgr_open(&mgr, &d1, 2500u, &p1) && mgr.stack[0].prev_focus_peer == opener, "saved prev_focus_peer == opener");
    CHECK(im_peer_remove(&pt, opener) == IM_PEER_OK, "detach opener peer");
    bool swallowed = false;
    CHECK(im_popup_handle_pointer_down(&mgr, 5 * IM_ONE, 5 * IM_ONE, &swallowed) && swallowed && mgr.count == 0u,
          "outside press dismissed and swallowed");
    CHECK(pt.focused_peer == IM_PEER_NONE, "detached opener falls back to IM_PEER_NONE");

    /* Native host integration at 150% DPI: inside click stays open, outside pass-through returns false while dismissing! */
    im_host fhost; memset(&fhost, 0, sizeof(fhost));
    fhost.version = IM_HOST_VERSION; fhost.size = (uint32_t)sizeof(fhost);
    fhost.now_ms = fake_now_ms; fhost.popup_open = fake_popup_open; fhost.popup_close = fake_popup_close;
    im_popup_mgr_set_host(&mgr, &fhost);
    d1.light_dismiss = IM_LIGHT_DISMISS_PASS_THROUGH;
    d1.bounds = (im_rect){100 * IM_ONE, 100 * IM_ONE, 200 * IM_ONE, 180 * IM_ONE}; /* 100x80 DIP */
    CHECK(im_popup_mgr_open(&mgr, &d1, 4900u, &p1) && g_fake_hopen_count == 1 && g_fake_hdesc.paint && g_fake_hdesc.event, "host popup open");
    im_surface hsurf; memset(&hsurf, 0, sizeof(hsurf));
    hsurf.pixels = fb; hsurf.width = 200; hsurf.height = 160; hsurf.stride = 200;
    hsurf.palette.theme = IM_LIGHT; hsurf.scale = (im_fixed)(IM_ONE + IM_ONE / 2); /* 150% DPI */
    g_fake_hdesc.paint((im_host_popup_handle)mgr.stack[0].host_popup_handle, g_fake_hdesc.user, &hsurf);
    /* Click at 120 device px = 80 DIP inside 100-DIP popup at 150% DPI -> must NOT dismiss! */
    im_input_event iev; memset(&iev, 0, sizeof(iev));
    iev.kind = IM_INPUT_POINTER_DOWN; iev.dev_x = 120 * IM_ONE; iev.dev_y = 60 * IM_ONE;
    CHECK(!g_fake_hdesc.event((im_host_popup_handle)mgr.stack[0].host_popup_handle, g_fake_hdesc.user, &iev) && im_popup_mgr_is_open(&mgr, p1),
          "150% DPI inside click stays open");
    /* Click at 180 device px = 120 DIP (outside 100-DIP popup) -> pass-through returns false AND closes! */
    iev.dev_x = 180 * IM_ONE;
    CHECK(!g_fake_hdesc.event((im_host_popup_handle)mgr.stack[0].host_popup_handle, g_fake_hdesc.user, &iev) && !im_popup_mgr_is_open(&mgr, p1) && g_fake_hclose_count == 1,
          "150% DPI outside pass-through closes without swallowing");
    /* Scroll and focus-loss dismissal paths. */
    CHECK(im_popup_mgr_open(&mgr, &d1, 5000u, &p1) && im_popup_handle_scroll(&mgr) && !im_popup_mgr_is_open(&mgr, p1),
          "scroll dismisses open popup");
    CHECK(im_popup_mgr_open(&mgr, &d1, 5100u, &p1) && im_popup_handle_focus_loss(&mgr) && !im_popup_mgr_is_open(&mgr, p1),
          "focus loss dismisses open popup");
    im_popup_mgr_set_host(&mgr, NULL);

    /* 4. Premultiplied-alpha compositing over active system backdrop: driven via im_host_present_materials
       activation (not manual premul_alpha) AND composed through both direct draw and real im_layer_push/pop! */
    im_host bhost; memset(&bhost, 0, sizeof(bhost));
    bhost.version = IM_HOST_VERSION; bhost.size = (uint32_t)sizeof(bhost);
    bhost.present_materials = fake_present_materials;
    im_material_list mlist;
    im_material_list_init(&mlist, alloc);
    memset(fb, 0xFF, 320u * 240u * sizeof(uint32_t));
    im_accent_fill_palette(&surf.palette, 0xFF0078D4u);
    CHECK(im_material_draw(&surf, &mlist, (im_rect){0, 0, 320 * IM_ONE, 240 * IM_ONE}, (im_radii){0},
                           IM_MATERIAL_MICA, NULL, &surf.palette, true, true), "im_material_draw mica");
    g_fake_backdrop_active = false;
    CHECK(im_host_present_materials(&bhost, &mlist) == IM_HOST_OK && g_fake_backdrop_active, "host activated mica backdrop");
    im_material_list_destroy(&mlist);
    surf.premul_alpha = g_fake_backdrop_active;
    im_layer_ctx lctx;
    CHECK(im_layer_init(&lctx, &surf, alloc, 4u * 1024u * 1024u), "init layer ctx for backdrop");
    im_draw_button(&surf, (im_rect){40 * IM_ONE, 40 * IM_ONE, 160 * IM_ONE, 72 * IM_ONE}, IM_BUTTON_ACCENT, IM_REST);
    /* Push a real offscreen group-opacity layer (opacity=200) over the active backdrop and draw a second button + text! */
    im_layer_result lr = im_layer_push(&lctx, (im_rect){170 * IM_ONE, 40 * IM_ONE, 300 * IM_ONE, 135 * IM_ONE}, 200u, false, (im_radii){0});
    CHECK(lr == IM_LAYER_OK, "layer push over backdrop ok");
    im_draw_button(&surf, (im_rect){175 * IM_ONE, 44 * IM_ONE, 290 * IM_ONE, 76 * IM_ONE}, IM_BUTTON_ACCENT, IM_REST);
    FILE *ff = fopen("fonts/selawk.ttf", "rb");
    CHECK(ff != NULL, "open selawk.ttf for backdrop text");
    fseek(ff, 0, SEEK_END); long fsz = ftell(ff); fseek(ff, 0, SEEK_SET);
    uint8_t *fbuf = (uint8_t *)malloc((size_t)fsz);
    CHECK(fbuf != NULL && fread(fbuf, 1u, (size_t)fsz, ff) == (size_t)fsz, "read selawk.ttf");
    fclose(ff);
    im_font sfont; CHECK(im_font_init(&sfont, fbuf, (size_t)fsz), "init selawk");
    uint16_t gid = im_font_glyph_index(&sfont, 'A');
    CHECK(im_font_draw_glyph(&surf, alloc, &sfont, gid, 185 * IM_ONE, 118 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "draw glyph in layer over backdrop");
    im_layer_pop(&lctx);
    CHECK(im_font_draw_glyph(&surf, alloc, &sfont, gid, 50 * IM_ONE, 120 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "draw direct glyph over backdrop");
    im_layer_destroy(&lctx);
    free(fbuf);
    CHECK((fb[0] >> 24) == 0u, "backdrop premul alpha 0 outside button/text");
    CHECK((fb[56 * 320 + 100] >> 24) == 255u, "backdrop premul alpha 255 inside direct accent button");
    uint32_t layer_btn_px = fb[58 * 320 + 230];
    uint32_t layer_btn_a = layer_btn_px >> 24;
    CHECK(layer_btn_a >= 195u && layer_btn_a <= 205u &&
          ((layer_btn_px >> 16) & 255u) <= layer_btn_a &&
          ((layer_btn_px >> 8) & 255u) <= layer_btn_a &&
          (layer_btn_px & 255u) <= layer_btn_a,
          "offscreen layer over backdrop composites premultiplied opacity ~200");
    int partial_btn = 0, glyph_px = 0, layer_glyph_px = 0;
    for (int y = 40; y < 74; y++) {
        for (int x = 40; x < 160; x++) {
            uint32_t px = fb[y * 320 + x];
            uint32_t a = px >> 24;
            if (a > 0u && a < 255u) {
                CHECK(((px >> 16) & 255u) <= a && ((px >> 8) & 255u) <= a && (px & 255u) <= a, "premul btn rgb <= a");
                partial_btn++;
            }
        }
    }
    for (int y = 98; y < 126; y++) {
        for (int x = 45; x < 80; x++) {
            uint32_t px = fb[y * 320 + x];
            uint32_t a = px >> 24;
            if (a > 0u) {
                CHECK(((px >> 16) & 255u) <= a && ((px >> 8) & 255u) <= a && (px & 255u) <= a, "premul glyph rgb <= a");
                glyph_px++;
            }
        }
    }
    for (int y = 96; y < 126; y++) {
        for (int x = 180; x < 215; x++) {
            uint32_t px = fb[y * 320 + x];
            uint32_t a = px >> 24;
            if (a > 0u) {
                CHECK(a <= 205u && ((px >> 16) & 255u) <= a && ((px >> 8) & 255u) <= a && (px & 255u) <= a, "premul layered glyph rgb <= a <= 205");
                layer_glyph_px++;
            }
        }
    }
    CHECK(partial_btn > 0 && glyph_px > 5 && layer_glyph_px > 5, "backdrop premul button AA edges, direct glyph, AND layered glyph verified");

    free(fb);
    im_popup_manager_destroy(&mgr);
    im_peer_tree_destroy(&pt);
    printf("POPUP_AND_FLYOUT_OK\n");
    return 0;
}
'''
        res = AutomationPeerTests._compile_and_run_c(self, driver)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("POPUP_AND_FLYOUT_OK", res.stdout)


class ToolTipTests(unittest.TestCase):
    """Verify D05 T01 s14: compiled ToolTip template, timing, 200-position placement, keyboard focus/Escape/Ctrl,
    hover-over-tooltip retention, trimmed-text auto-tooltip, automation peer + owner HelpText, RTL, and painting."""

    def test_tooltip_template_timing_200_positions_keyboard_trimmed_peer_and_paint(self):
        driver = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "controls/tooltip.h"
#include "template_data.h"
#include "draw.h"
#include "peer.h"

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); return 1; } } while (0)

static void *c_alloc(void *c, size_t n) { (void)c; return malloc(n); }
static void *c_realloc(void *c, void *p, size_t o, size_t n) { (void)c; (void)o; return realloc(p, n); }
static void c_free(void *c, void *p, size_t n) { (void)c; (void)n; free(p); }
static void *fail_alloc(void *c, size_t n) { (void)c; (void)n; return NULL; }

int main(void) {
    /* 1. Compiled template in im_templates[] */
    const char *tpl = im_template_tooltip();
    CHECK(tpl && strcmp(tpl, "DefaultToolTipStyle") == 0, "im_template_tooltip key");
    bool found_tpl = false;
    for (int i = 0; i < IM_TEMPLATE_COUNT; i++) {
        if (im_templates[i].key && strcmp(im_templates[i].key, tpl) == 0) { found_tpl = true; break; }
    }
    CHECK(found_tpl, "DefaultToolTipStyle present in im_templates[]");

    /* 2. 200 placement positions + exact expected rectangles for element/pointer/flip/slide/RTL */
    im_rect work = {0, 0, 800 * IM_ONE, 600 * IM_ONE};
    im_rect exact_own = {200 * IM_ONE, 200 * IM_ONE, 260 * IM_ONE, 232 * IM_ONE};
    im_rect exact_out;
    CHECK(im_tooltip_place(exact_own, 0, 0, 100 * IM_ONE, 30 * IM_ONE, IM_TOOLTIP_PLACE_TOP, false, work, &exact_out), "exact TOP");
    CHECK(exact_out.left == 180 * IM_ONE && exact_out.right == 280 * IM_ONE &&
          exact_out.bottom == 196 * IM_ONE && exact_out.top == 166 * IM_ONE, "exact TOP geometry");
    /* Near top edge -> flips to BOTTOM */
    im_rect top_edge_own = {200 * IM_ONE, 4 * IM_ONE, 260 * IM_ONE, 36 * IM_ONE};
    CHECK(im_tooltip_place(top_edge_own, 0, 0, 100 * IM_ONE, 30 * IM_ONE, IM_TOOLTIP_PLACE_TOP, false, work, &exact_out), "flip TOP->BOTTOM");
    CHECK(exact_out.top == 40 * IM_ONE && exact_out.bottom == 70 * IM_ONE, "flipped to BOTTOM");
    /* RTL mirrors LEFT -> RIGHT */
    CHECK(im_tooltip_place(exact_own, 0, 0, 100 * IM_ONE, 30 * IM_ONE, IM_TOOLTIP_PLACE_LEFT, true, work, &exact_out), "RTL LEFT->RIGHT");
    CHECK(exact_out.left == 264 * IM_ONE && exact_out.right == 364 * IM_ONE, "RTL mirrored to RIGHT");
    /* Pointer MOUSE mode places 20 DIP below pointer when room permits */
    CHECK(im_tooltip_place(exact_own, 300 * IM_ONE, 300 * IM_ONE, 100 * IM_ONE, 30 * IM_ONE, IM_TOOLTIP_PLACE_MOUSE, false, work, &exact_out), "MOUSE");
    CHECK(exact_out.left == 300 * IM_ONE && exact_out.top == 320 * IM_ONE, "MOUSE 20 DIP below pointer");
    uint32_t rng = 0x13579BDFu;
    for (int i = 0; i < 200; i++) {
        rng = rng * 1664525u + 1013904223u;
        im_fixed ox = (im_fixed)(((rng >> 8) % 740u) * (uint32_t)IM_ONE);
        im_fixed oy = (im_fixed)(((rng >> 18) % 540u) * (uint32_t)IM_ONE);
        im_rect own = {ox, oy, ox + 60 * IM_ONE, oy + 32 * IM_ONE};
        im_fixed px_in = ox + 10 * IM_ONE, py_in = oy + 10 * IM_ONE;
        im_tooltip_placement pref = (im_tooltip_placement)(i % 5);
        bool rtl = (i & 1) != 0;
        im_rect placed;
        CHECK(im_tooltip_place(own, px_in, py_in, 140 * IM_ONE, 30 * IM_ONE, pref, rtl, work, &placed), "tooltip place ok");
        /* Independent exact reference calculation for all 200 positions */
        im_tooltip_placement m = pref;
        if (rtl && m == IM_TOOLTIP_PLACE_LEFT) m = IM_TOOLTIP_PLACE_RIGHT;
        else if (rtl && m == IM_TOOLTIP_PLACE_RIGHT) m = IM_TOOLTIP_PLACE_LEFT;
        int64_t tw = 140 * (int64_t)IM_ONE, th = 30 * (int64_t)IM_ONE;
        int64_t off_e = 4 * (int64_t)IM_ONE, off_p = 20 * (int64_t)IM_ONE;
        int64_t ex = 0, ey = 0;
        if (m == IM_TOOLTIP_PLACE_MOUSE) {
            ex = rtl ? ((int64_t)px_in - tw) : (int64_t)px_in;
            ey = py_in + off_p;
            if (ey + th > work.bottom && (int64_t)py_in - th - off_e >= work.top) ey = py_in - th - off_e;
        } else if (m == IM_TOOLTIP_PLACE_TOP) {
            ex = ((int64_t)own.left + (int64_t)own.right - tw) / 2; ey = (int64_t)own.top - th - off_e;
            if (ey < work.top) ey = (int64_t)own.bottom + off_e;
        } else if (m == IM_TOOLTIP_PLACE_BOTTOM) {
            ex = ((int64_t)own.left + (int64_t)own.right - tw) / 2; ey = (int64_t)own.bottom + off_e;
            if (ey + th > work.bottom) ey = (int64_t)own.top - th - off_e;
        } else if (m == IM_TOOLTIP_PLACE_LEFT) {
            ex = (int64_t)own.left - tw - off_e; ey = ((int64_t)own.top + (int64_t)own.bottom - th) / 2;
            if (ex < work.left) ex = (int64_t)own.right + off_e;
        } else {
            ex = (int64_t)own.right + off_e; ey = ((int64_t)own.top + (int64_t)own.bottom - th) / 2;
            if (ex + tw > work.right) ex = (int64_t)own.left - tw - off_e;
        }
        if (ex + tw > work.right) ex = (int64_t)work.right - tw;
        if (ex < work.left) ex = work.left;
        if (ey + th > work.bottom) ey = (int64_t)work.bottom - th;
        if (ey < work.top) ey = work.top;
        CHECK(placed.left == (im_fixed)ex && placed.top == (im_fixed)ey &&
              placed.right == (im_fixed)(ex + tw) && placed.bottom == (im_fixed)(ey + th),
              "tooltip exact rectangle match across all 200 positions");
    }

    /* 3. Timing: 1000 ms delay, auto-close paused over owner or tooltip, cross-owner reshow within 400 ms, 32-bit wraparound */
    im_palette pal; memset(&pal, 0, sizeof(pal)); pal.theme = IM_LIGHT;
    im_tooltip_service svc; im_tooltip_service_init(&svc);
    im_tooltip tt; im_tooltip_init(&tt, &pal, &svc);
    tt.owner_rect = (im_rect){100 * IM_ONE, 100 * IM_ONE, 200 * IM_ONE, 132 * IM_ONE};
    tt.work_area = work;
    im_tooltip_set_text(&tt, NULL, "New Game (F2)", 13u);

    CHECK(!im_tooltip_on_pointer_move(&tt, 120 * IM_ONE, 110 * IM_ONE, 1000u) && tt.is_pending && !tt.is_open, "pending at t=1000");
    CHECK(!im_tooltip_step_timers(&tt, 1999u) && !tt.is_open, "still closed at t=1999");
    CHECK(im_tooltip_step_timers(&tt, 2000u) && tt.is_open, "opened at t=2000 (1000 ms delay)");
    /* Auto-close paused while pointer stays over owner */
    CHECK(!im_tooltip_step_timers(&tt, 7500u) && tt.is_open, "auto-close paused over owner");
    /* Move pointer continuously across the 4-DIP gap from owner onto tooltip -> must stay open! */
    im_fixed gap_x = (tt.owner_rect.left + tt.owner_rect.right) / 2;
    im_fixed gap_y = tt.owner_rect.top - 2 * IM_ONE;
    (void)im_tooltip_on_pointer_move(&tt, gap_x, gap_y, 7550u);
    CHECK(tt.is_open, "stays open while crossing 4-DIP gap toward tooltip");
    im_fixed mid_x = (tt.placed_rect.left + tt.placed_rect.right) / 2;
    im_fixed mid_y = (tt.placed_rect.top + tt.placed_rect.bottom) / 2;
    (void)im_tooltip_on_pointer_move(&tt, mid_x, mid_y, 7600u);
    CHECK(tt.is_open && tt.pointer_over_tip, "stays open while pointer is over tooltip");
    CHECK(!im_tooltip_step_timers(&tt, 13000u) && tt.is_open, "auto-close paused while reading tooltip");
    /* Move pointer away -> closes, recording recent show at t=13100 */
    CHECK(im_tooltip_on_pointer_move(&tt, 5 * IM_ONE, 5 * IM_ONE, 13100u) && !tt.is_open, "closed when pointer left");
    /* Second owner shares svc -> instant reshow within 400 ms (t=13300) */
    im_tooltip tt2; im_tooltip_init(&tt2, &pal, &svc);
    tt2.owner_rect = (im_rect){300 * IM_ONE, 100 * IM_ONE, 400 * IM_ONE, 132 * IM_ONE};
    tt2.work_area = work;
    im_tooltip_set_text(&tt2, NULL, "Undo (Ctrl+Z)", 13u);
    CHECK(im_tooltip_on_pointer_move(&tt2, 320 * IM_ONE, 110 * IM_ONE, 13300u) && tt2.is_open, "cross-owner instant reshow within 400 ms");
    /* Pointer press cancels open tooltip immediately */
    CHECK(im_tooltip_on_pointer_press(&tt2, 13400u) && !tt2.is_open, "pointer press cancels tooltip");
    /* 32-bit wraparound across 0xFFFFFFFFu */
    svc.has_recent_show = false;
    CHECK(!im_tooltip_on_pointer_move(&tt2, 320 * IM_ONE, 110 * IM_ONE, 0xFFFFFE00u) && tt2.is_pending, "wrap pending");
    CHECK(im_tooltip_step_timers(&tt2, 0x00000200u) && tt2.is_open, "wrap opened after 1024 ms");
    im_tooltip_destroy(&tt2);

    /* 4. Keyboard focus opens immediately; auto-closes after 5000 ms without hover; Escape and Ctrl close it */
    CHECK(im_tooltip_on_owner_focus(&tt, true, 15000u) && tt.is_open, "keyboard focus opens tooltip");
    CHECK(im_tooltip_step_timers(&tt, 20000u) && !tt.is_open, "keyboard-opened tooltip auto-closes after 5000 ms");
    CHECK(im_tooltip_on_owner_focus(&tt, true, 20100u) && tt.is_open, "reopen on focus");
    CHECK(im_tooltip_on_key_down(&tt, 0x1B, 20200u) && !tt.is_open, "Escape closes tooltip");
    CHECK(im_tooltip_on_owner_focus(&tt, true, 20300u) && tt.is_open, "reopen on focus 2");
    CHECK(im_tooltip_on_key_down(&tt, 0x11, 20400u) && !tt.is_open, "Ctrl closes tooltip");
    /* Touch hold inside 40x40 expanded target and pen hover/leave */
    CHECK(im_tooltip_on_touch_hold(&tt, 110 * IM_ONE, 97 * IM_ONE, 21000u) && tt.is_open, "touch hold in 40 DIP target opens");
    CHECK(im_tooltip_on_pointer_leave(&tt, 21100u) && !tt.is_open, "leave closes touch tooltip");
    CHECK(im_tooltip_on_pen_hover(&tt, 120 * IM_ONE, 110 * IM_ONE, 21200u) && tt.is_open, "pen hover reshow opens");
    CHECK(im_tooltip_on_pen_leave(&tt, 21300u) && !tt.is_open, "pen leave closes");

    /* 5. Automatic trimmed-text consumer (im_tooltip_sync_from_text_layout) + explicit text preservation */
    im_tooltip ttrim; im_tooltip_init(&ttrim, &pal, &svc);
    CHECK(im_tooltip_sync_from_text_layout(&ttrim, NULL, "Very long trimmed label for testing", 35u, 80 * IM_ONE),
          "trimmed text layout gets auto tooltip");
    CHECK(ttrim.text && strcmp(ttrim.text, "Very long trimmed label for testing") == 0, "trimmed text stored");
    CHECK(!im_tooltip_sync_from_text_layout(&ttrim, NULL, "Short", 5u, 120 * IM_ONE),
          "whole text layout clears auto tooltip");
    CHECK(ttrim.text == NULL && !ttrim.is_open, "whole text cleared tooltip");
    /* Explicit text must NOT be overwritten by auto-trimmed sync */
    im_tooltip_set_text(&ttrim, NULL, "Explicit tip", 12u);
    CHECK(!im_tooltip_sync_from_text_layout(&ttrim, NULL, "Auto text", 9u, 20 * IM_ONE), "explicit tip preserved");
    CHECK(ttrim.text && strcmp(ttrim.text, "Explicit tip") == 0, "explicit tip unchanged");
    im_tooltip_destroy(&ttrim);

    /* 6. Automation peer: IM_ROLE_TOOLTIP, name, controls:ToolTip, >127-byte owner HelpText save/restore + external removal */
    im_allocator alloc = {c_alloc, c_realloc, c_free, NULL};
    im_tooltip_set_allocator(&tt, alloc);
    im_peer_tree pt; CHECK(im_peer_tree_init(&pt, alloc) == IM_PEER_OK, "pt init");
    im_peer_desc rd; memset(&rd, 0, sizeof(rd));
    rd.role = IM_ROLE_WINDOW; rd.state_flags = IM_PEER_STATE_ENABLED;
    im_peer_id root = IM_PEER_NONE, owner_p = IM_PEER_NONE, tip_p = IM_PEER_NONE;
    CHECK(im_peer_create(&pt, IM_PEER_NONE, &rd, &root) == IM_PEER_OK, "root");
    rd.role = IM_ROLE_BUTTON;
    CHECK(im_peer_create(&pt, root, &rd, &owner_p) == IM_PEER_OK, "owner");
    const char *long_help =
        "Original accessible description exceeding 300 UTF-8 bytes so we prove heap preservation and zero truncation "
        "when a tooltip is attached, cleared, replaced with new text, removed externally from the automation peer tree, "
        "or destroyed cleanly without losing a single byte of the owner control's original accessible help text!";
    size_t long_help_len = strlen(long_help);
    CHECK(long_help_len > 280u, "long_help > 280 bytes (exercises heap preservation)");
    CHECK(im_peer_set_help_text(&pt, owner_p, long_help, long_help_len) == IM_PEER_OK, "owner long original help");
    CHECK(im_tooltip_create_peer(&tt, &pt, root, owner_p, &tip_p) == IM_PEER_OK, "tooltip peer");
    im_peer_info tpi, opi;
    char tname[64]; size_t tname_len = 0u;
    CHECK(im_peer_get_info(&pt, tip_p, &tpi) == IM_PEER_OK &&
          tpi.role == IM_ROLE_TOOLTIP && strcmp(tpi.inventory_id, "controls:ToolTip") == 0 &&
          im_peer_compute_name(&pt, tip_p, tname, sizeof(tname), &tname_len) == IM_PEER_OK &&
          strcmp(tname, "New Game (F2)") == 0, "ToolTip role + inv id + resolved name");
    CHECK(im_peer_get_info(&pt, owner_p, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, "New Game (F2)") == 0, "owner HelpText synced");
    /* Clear text then replace -> must re-save original HelpText so destroy still restores long_help! */
    im_tooltip_set_text(&tt, NULL, NULL, 0u);
    CHECK(im_peer_get_info(&pt, owner_p, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, long_help) == 0, "clear restores long_help");
    im_tooltip_set_text(&tt, NULL, "Updated Tip", 11u);
    CHECK(im_peer_get_info(&pt, owner_p, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, "Updated Tip") == 0, "owner HelpText updated after clear+replace");

    /* 6b. 2048-line oversized text saturates cleanly without negative height */
    char big_lines[4096];
    memset(big_lines, '\n', sizeof(big_lines));
    im_tooltip tbig; im_tooltip_init(&tbig, &pal, &svc);
    im_tooltip_set_text(&tbig, NULL, big_lines, sizeof(big_lines));
    im_fixed bw = 0, bh = 0;
    im_tooltip_measure(&tbig, &bw, &bh);
    CHECK(bw > 0 && bh > 0, "oversized multiline tooltip saturates positive");
    im_tooltip_destroy(&tbig);

    /* 7. Density, text_scale, normal vs reduced animation progress, and REAL glyph painting with Selawik font */
    FILE *ff = fopen("fonts/selawk.ttf", "rb");
    CHECK(ff != NULL, "open fonts/selawk.ttf");
    fseek(ff, 0, SEEK_END); long fsz = ftell(ff); fseek(ff, 0, SEEK_SET);
    uint8_t *fbuf = (uint8_t *)malloc((size_t)fsz);
    CHECK(fbuf != NULL && fread(fbuf, 1u, (size_t)fsz, ff) == (size_t)fsz, "read font");
    fclose(ff);
    im_font sfont; CHECK(im_font_init(&sfont, fbuf, (size_t)fsz), "im_font_init Selawik");
    im_tooltip_set_text(&tt, &sfont, "Updated Tip", 11u);
    im_fixed std_w = 0, std_h = 0, cmp_w = 0, cmp_h = 0, big_w = 0, big_h = 0;
    im_tooltip_set_density(&tt, IM_DENSITY_STANDARD);
    im_tooltip_measure(&tt, &std_w, &std_h);
    im_tooltip_set_density(&tt, IM_DENSITY_COMPACT);
    im_tooltip_measure(&tt, &cmp_w, &cmp_h);
    CHECK(cmp_w < std_w && cmp_h < std_h, "compact density reduces tooltip box");
    im_tooltip_set_text_scale(&tt, 2 * IM_ONE);
    im_tooltip_measure(&tt, &big_w, &big_h);
    CHECK(big_h > cmp_h, "text_scale increases tooltip height");
    im_tooltip_set_text_scale(&tt, IM_ONE);
    im_tooltip_set_density(&tt, IM_DENSITY_STANDARD);

    uint32_t *fb = (uint32_t *)calloc(320u * 200u, sizeof(uint32_t));
    CHECK(fb != NULL, "fb alloc");
    im_surface surf; memset(&surf, 0, sizeof(surf));
    surf.pixels = fb; surf.width = 320; surf.height = 200; surf.stride = 320; surf.scale = IM_ONE;
    im_tooltip_set_allocator(&tt, alloc);
    im_tooltip_set_rtl(&tt, true);
    im_tooltip_set_reduced_motion(&tt, false);
    CHECK(im_tooltip_on_owner_focus(&tt, true, 25000u) && tt.is_open, "open for paint");
    CHECK(im_tooltip_open_progress(&tt, 25000u) == 0 &&
          im_tooltip_open_progress(&tt, 25041u) > 0 && im_tooltip_open_progress(&tt, 25041u) < IM_ONE &&
          im_tooltip_open_progress(&tt, 25083u) == IM_ONE, "normal 83 ms fade-in progress");
    im_tooltip_set_reduced_motion(&tt, true);
    CHECK(im_tooltip_open_progress(&tt, 25000u) == IM_ONE, "reduced motion snaps to IM_ONE immediately");

    const im_theme themes[3] = {IM_LIGHT, IM_DARK, IM_CONTRAST};
    surf.palette.slot[IM_SLOT_COLOR_WINDOW] = 0xFF101010u;
    surf.palette.slot[IM_SLOT_COLOR_WINDOW_TEXT] = 0xFFFFFFFFu;
    uint32_t *fb_bg = (uint32_t *)calloc(320u * 200u, sizeof(uint32_t));
    CHECK(fb_bg != NULL, "fb_bg alloc");
    for (int ti = 0; ti < 3; ti++) {
        memset(fb, 0, 320u * 200u * sizeof(uint32_t));
        memset(fb_bg, 0, 320u * 200u * sizeof(uint32_t));
        surf.palette.theme = themes[ti];
        /* Render with real font (glyphs + bg + border) vs NULL font (bg + border only) and prove glyphs drew ink! */
        surf.pixels = fb;
        im_tooltip_paint(&tt, &surf, 25000u);
        const im_font *saved_font = tt.font;
        tt.font = NULL;
        surf.pixels = fb_bg;
        im_tooltip_paint(&tt, &surf, 25000u);
        tt.font = saved_font;
        int glyph_diff = 0;
        for (int k = 0; k < 320 * 200; k++) {
            if (fb[k] != fb_bg[k]) glyph_diff++;
        }
        CHECK(glyph_diff > 10, "real glyph rendering produced distinct ink pixels beyond border/background");
    }

    free(fb_bg);
    free(fb);
    /* Verify painting at 150%, 200%, and 300% DPI scales AND 200% text_scale produces strictly growing glyph ink (font vs NULL font). */
    const im_fixed dpi_scales[3] = {IM_ONE + IM_ONE / 2, 2 * IM_ONE, 3 * IM_ONE};
    uint32_t *fb_hi = (uint32_t *)calloc(1200u * 900u, sizeof(uint32_t));
    uint32_t *fb_hi_bg = (uint32_t *)calloc(1200u * 900u, sizeof(uint32_t));
    CHECK(fb_hi != NULL && fb_hi_bg != NULL, "fb_hi alloc");
    int prev_glyph_diff = 0;
    for (int si = 0; si < 3; si++) {
        memset(fb_hi, 0, 1200u * 900u * sizeof(uint32_t));
        memset(fb_hi_bg, 0, 1200u * 900u * sizeof(uint32_t));
        im_surface hs; memset(&hs, 0, sizeof(hs));
        hs.width = 1200; hs.height = 900; hs.stride = 1200;
        hs.scale = dpi_scales[si]; hs.palette.theme = IM_LIGHT;
        hs.pixels = fb_hi;
        im_tooltip_paint(&tt, &hs, 25100u);
        const im_font *sf = tt.font;
        tt.font = NULL;
        hs.pixels = fb_hi_bg;
        im_tooltip_paint(&tt, &hs, 25100u);
        tt.font = sf;
        int gdiff = 0;
        for (size_t k = 0u; k < 1200u * 900u; k++) if (fb_hi[k] != fb_hi_bg[k]) gdiff++;
        CHECK(gdiff > prev_glyph_diff && gdiff > 20, "tooltip glyph ink grows monotonically across 150%/200%/300% DPI");
        prev_glyph_diff = gdiff;
    }
    /* Verify 100%, 150%, 200%, and 300% text_scale grow painted glyph ink monotonically at 100% DPI. */
    const im_fixed text_scales[4] = {IM_ONE, IM_ONE + IM_ONE / 2, 2 * IM_ONE, 3 * IM_ONE};
    int prev_ts_diff = 0;
    uint32_t ts_now = 25140u;
    for (int ti = 0; ti < 4; ti++) {
        (void)im_tooltip_on_owner_focus(&tt, false, ts_now);
        ts_now += 5u;
        im_tooltip_set_text_scale(&tt, text_scales[ti]);
        CHECK(im_tooltip_on_owner_focus(&tt, true, ts_now), "reopen at text_scale step");
        memset(fb_hi, 0, 1200u * 900u * sizeof(uint32_t));
        memset(fb_hi_bg, 0, 1200u * 900u * sizeof(uint32_t));
        im_surface hs; memset(&hs, 0, sizeof(hs));
        hs.width = 1200; hs.height = 900; hs.stride = 1200;
        hs.scale = IM_ONE; hs.palette.theme = IM_LIGHT;
        hs.pixels = fb_hi;
        im_tooltip_paint(&tt, &hs, ts_now);
        const im_font *sf = tt.font;
        tt.font = NULL;
        hs.pixels = fb_hi_bg;
        im_tooltip_paint(&tt, &hs, ts_now);
        tt.font = sf;
        int gdiff_ts = 0;
        for (size_t k = 0u; k < 1200u * 900u; k++) if (fb_hi[k] != fb_hi_bg[k]) gdiff_ts++;
        CHECK(gdiff_ts > prev_ts_diff && gdiff_ts > 10,
              "tooltip glyph ink grows monotonically across 100%/150%/200%/300% text_scale");
        prev_ts_diff = gdiff_ts;
        ts_now += 5u;
    }
    (void)im_tooltip_on_owner_focus(&tt, false, ts_now);
    im_tooltip_set_text_scale(&tt, IM_ONE);
    CHECK(im_tooltip_on_owner_focus(&tt, true, ts_now + 5u), "restore 100% text_scale");
    free(fb_hi_bg);
    free(fb_hi);
    free(fbuf);

    /* Verify automation peer state (OFFSCREEN before/after open, visible + exact bounds while open). */
    im_peer_info tinfo_s;
    CHECK(im_peer_get_info(&pt, tip_p, &tinfo_s) == IM_PEER_OK &&
          (tinfo_s.state_flags & IM_PEER_STATE_OFFSCREEN) == 0u &&
          tinfo_s.bounds.left == tt.placed_rect.left && tinfo_s.bounds.right == tt.placed_rect.right &&
          tinfo_s.bounds.top == tt.placed_rect.top && tinfo_s.bounds.bottom == tt.placed_rect.bottom,
          "open tooltip peer clears OFFSCREEN and matches placed_rect bounds");
    (void)im_tooltip_on_owner_focus(&tt, false, 25200u);
    CHECK(im_peer_get_info(&pt, tip_p, &tinfo_s) == IM_PEER_OK &&
          (tinfo_s.state_flags & IM_PEER_STATE_OFFSCREEN) != 0u,
          "closed tooltip peer sets OFFSCREEN state");

    /* Rebind to owner_p2 (restores owner_p's long_help and syncs owner_p2), then test OOM rollback + destroy restore! */
    im_peer_id owner_p2 = IM_PEER_NONE, tip_p2 = IM_PEER_NONE;
    CHECK(im_peer_create(&pt, root, &rd, &owner_p2) == IM_PEER_OK, "owner_p2");
    CHECK(im_peer_set_help_text(&pt, owner_p2, "Owner2 help", 11u) == IM_PEER_OK, "owner_p2 original help");
    CHECK(im_tooltip_create_peer(&tt, &pt, root, owner_p2, &tip_p2) == IM_PEER_OK && tip_p2 == tip_p, "rebind to owner_p2");
    CHECK(im_peer_get_info(&pt, owner_p, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, long_help) == 0, "rebind restored owner_p long_help");
    CHECK(im_peer_get_info(&pt, owner_p2, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, "Updated Tip") == 0, "rebind synced owner_p2 HelpText");
    /* Force allocation failure when rebinding back to owner_p (>280-byte long_help) -> NO_MEMORY and owner_p2 binding stays intact! */
    im_allocator fail_a = {fail_alloc, NULL, c_free, NULL};
    im_tooltip_set_allocator(&tt, fail_a);
    im_peer_id tip_oom = IM_PEER_NONE;
    CHECK(im_tooltip_create_peer(&tt, &pt, root, owner_p, &tip_oom) == IM_PEER_ERR_NO_MEMORY, "OOM rebind returns IM_PEER_ERR_NO_MEMORY");
    CHECK(tt.owner_peer_id == owner_p2, "failed rebind preserved previous owner_p2 binding");
    CHECK(im_peer_get_info(&pt, owner_p2, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, "Updated Tip") == 0, "failed rebind left owner_p2 HelpText intact");
    CHECK(im_peer_get_info(&pt, owner_p, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, long_help) == 0, "failed rebind left owner_p long_help untouched");
    im_tooltip_set_allocator(&tt, alloc);
    /* Destroy while bound to owner_p2 restores owner_p2's original HelpText */
    im_tooltip_destroy(&tt);
    CHECK(im_peer_get_info(&pt, owner_p2, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, "Owner2 help") == 0, "destroy while bound restored owner_p2 HelpText");

    /* Re-attach to owner_p and verify external peer removal also restores full >280-byte long_help */
    im_tooltip_init(&tt, &pal, &svc);
    im_tooltip_set_allocator(&tt, alloc);
    im_tooltip_set_text(&tt, NULL, "External Test", 13u);
    CHECK(im_tooltip_create_peer(&tt, &pt, root, owner_p, &tip_p) == IM_PEER_OK, "reattach to owner_p");
    CHECK(im_peer_remove(&pt, tip_p) == IM_PEER_OK, "external remove tip_p");
    CHECK(im_peer_get_info(&pt, owner_p, &opi) == IM_PEER_OK &&
          opi.help_text && strcmp(opi.help_text, long_help) == 0, "external peer removal restored full >280-byte HelpText");
    im_tooltip_destroy(&tt);
    im_peer_tree_destroy(&pt);
    printf("TOOLTIP_OK\n");
    return 0;
}
'''
        res = AutomationPeerTests._compile_and_run_c(self, driver)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("TOOLTIP_OK", res.stdout)


class VariableFontTests(unittest.TestCase):
    """D01 T02 s7: portable fvar/avar/gvar/HVAR, optical sizing, DirectWrite parity, and planted-fault mutations."""

    @staticmethod
    def _ui_sources(var_c: Path) -> list[str]:
        return [
            str(ROOT / "ui" / "font.c"),
            str(var_c),
            str(ROOT / "ui" / "fontset.c"),
            str(ROOT / "ui" / "glyphs.c"),
            str(ROOT / "ui" / "path.c"),
            str(ROOT / "ui" / "draw.c"),
            str(ROOT / "ui" / "clip.c"),
            str(ROOT / "ui" / "layer.c"),
            str(ROOT / "ui" / "transform.c"),
            str(ROOT / "ui" / "text.c"),
            str(ROOT / "ui" / "paragraph.c"),
            str(ROOT / "ui" / "bidi.c"),
            str(ROOT / "ui" / "breaks.c"),
            str(ROOT / "ui" / "gpos.c"),
            str(ROOT / "ui" / "gsub.c"),
            str(ROOT / "ui" / "fallback.c"),
            str(ROOT / "ui" / "theme.c"),
            str(ROOT / "ui" / "theme_data.c"),
            str(ROOT / "ui" / "accent.c"),
            str(ROOT / "parts" / "unicode" / "unicode.c"),
            str(ROOT / "parts" / "unicode" / "unicode_data.c"),
        ]

    @staticmethod
    def _ensure_llvm() -> Path:
        if str(ROOT / "tools") not in sys.path:
            sys.path.insert(0, str(ROOT / "tools"))
        import bootstrap as _bs
        part = next(p for p in _bs.components() if p["name"] == "llvm-mingw")
        return Path(_bs.home(part))

    @staticmethod
    def _find_host_clang() -> str:
        if os.name == "nt":
            tc = VariableFontTests._ensure_llvm()
            return str(tc / "bin" / "x86_64-w64-mingw32-clang.exe")
        cc = shutil.which("clang")
        if cc:
            return cc
        tc = VariableFontTests._ensure_llvm()
        return str(tc / "bin" / "x86_64-w64-mingw32-clang")

    def _compile_fixture(self, td: Path, name: str, var_c: Path) -> Path:
        cc = self._find_host_clang()
        suffix = ".exe" if os.name == "nt" or "mingw32" in Path(cc).name else ""
        exe = td / f"{name}{suffix}"
        cmd = [
            cc, "-std=c23", "-O2", "-Wall", "-Wextra",
            f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
            str(ROOT / "tests" / "fixtures" / "test_font_variable.c"),
            *self._ui_sources(var_c),
            "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ROOT), timeout=120)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        return exe

    def test_variable_fonts_synthetic_directwrite_and_mutations(self):
        with tempfile.TemporaryDirectory(prefix="im_varfont_") as tmp:
            td = Path(tmp)
            exe = self._compile_fixture(td, "test_font_variable", ROOT / "ui" / "font_variable.c")

            # 1. Portable synthetic variable-font suite (fvar, avar, gvar + IUP + composites, HVAR fmt0/1/direct/clamp,
            #    phantom fallback, glyph cache draw_axes, fontset/text/paragraph mixed sizes, malformed refusals).
            run_cmd = [str(exe)]
            if exe.suffix == ".exe":
                r = private_desktop.run(run_cmd, capture_output=True, text=True, timeout=60)
            else:
                r = subprocess.run(run_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("PASS: test_font_variable self-tests", r.stdout)

            # 2. Planted-fault mutations: reverting HVAR, gvar, or optical sizing must fail the suite.
            orig_src = (ROOT / "ui" / "font_variable.c").read_text(encoding="utf-8")
            mutations = [
                (
                    "hvar_zero",
                    "    *out_adv_delta = adv_d;\n",
                    "    *out_adv_delta = 0;\n",
                ),
                (
                    "gvar_noop",
                    "    for (uint32_t i = 0; i < npts; ++i) {\n        pts_x[i] += (int64_t)var_round_q14_to_i32(acc_x[i]) * 16384;",
                    "    for (uint32_t i = 0; i < 0; ++i) {\n        pts_x[i] += (int64_t)var_round_q14_to_i32(acc_x[i]) * 16384;",
                ),
                (
                    "opsz_off",
                    "    return im_font_set_variations(font, vals, hdr.axis_count);\n}",
                    "    return false;\n}",
                ),
            ]
            for label, needle, repl in mutations:
                self.assertIn(needle, orig_src, f"mutation anchor missing for {label}")
                mut_c = td / f"font_variable_{label}.c"
                mut_c.write_text(orig_src.replace(needle, repl, 1), encoding="utf-8")
                mexe = self._compile_fixture(td, f"mut_{label}", mut_c)
                mr = private_desktop.run([str(mexe)], capture_output=True, text=True, timeout=60)
                self.assertNotEqual(mr.returncode, 0, f"planted fault {label} unexpectedly passed")

            # 3. DirectWrite IDWriteFactory6 / IDWriteFontFace5 parity on SegUIVar.ttf (or bahnschrift.ttf fallback).
            if os.name == "nt":
                candidates = [
                    (Path(r"C:\Windows\Fonts\SegUIVar.ttf"), r"C:\Windows\Fonts\SegUIVar.ttf", True),
                    (Path(r"C:\Windows\Fonts\bahnschrift.ttf"), r"C:\Windows\Fonts\bahnschrift.ttf", False),
                ]
            else:
                candidates = [
                    (Path("/mnt/c/Windows/Fonts/SegUIVar.ttf"), r"C:\Windows\Fonts\SegUIVar.ttf", True),
                    (Path("/mnt/c/Windows/Fonts/bahnschrift.ttf"), r"C:\Windows\Fonts\bahnschrift.ttf", False),
                ]
            picked = next((c for c in candidates if c[0].is_file()), None)
            if os.name == "nt":
                self.assertIsNotNone(picked, "Windows host lacks both SegUIVar.ttf and bahnschrift.ttf")
            if picked is not None:
                host_font_path, win_font_path, has_opsz = picked
                tc = self._ensure_llvm()
                cxx = tc / "bin" / ("x86_64-w64-mingw32-clang++.exe" if os.name == "nt" else "x86_64-w64-mingw32-clang++")
                dw_cpp = td / "dw_var_probe.cpp"
                dw_cpp.write_text(
                    r"""
#include <windows.h>
#include <d2d1.h>
#include <dwrite_3.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

struct Pt { float x, y; };
struct Sink : IDWriteGeometrySink {
    ULONG refs = 1;
    Pt cur = {0, 0};
    Pt fig_start = {0, 0};
    std::vector<std::vector<Pt>> contours;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **out) override { *out = this; AddRef(); return S_OK; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE) override {}
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) override {}
    void sample_line(Pt a, Pt b) {
        const int N = 8;
        auto &c = contours.back();
        for (int i = 1; i <= N; ++i) {
            float t = (float)i / (float)N;
            c.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
        }
    }
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) override {
        cur = {p.x, p.y};
        fig_start = cur;
        contours.emplace_back();
        contours.back().push_back(cur);
    }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F *a, UINT32 n) override {
        for (UINT32 i = 0; i < n; ++i) {
            Pt nxt = {a[i].x, a[i].y};
            sample_line(cur, nxt);
            cur = nxt;
        }
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT *a, UINT32 n) override {
        const int N = 8;
        auto &c = contours.back();
        for (UINT32 i = 0; i < n; ++i) {
            Pt p0 = cur;
            Pt p1 = {a[i].point1.x, a[i].point1.y};
            Pt p2 = {a[i].point2.x, a[i].point2.y};
            Pt p3 = {a[i].point3.x, a[i].point3.y};
            for (int k = 1; k <= N; ++k) {
                float t = (float)k / (float)N;
                float u = 1.0f - t;
                float x = u*u*u*p0.x + 3*u*u*t*p1.x + 3*u*t*t*p2.x + t*t*t*p3.x;
                float y = u*u*u*p0.y + 3*u*u*t*p1.y + 3*u*t*t*p2.y + t*t*t*p3.y;
                c.push_back({x, y});
            }
            cur = p3;
        }
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END end) override {
        if (end == D2D1_FIGURE_END_CLOSED) sample_line(cur, fig_start);
    }
    HRESULT STDMETHODCALLTYPE Close() override { return S_OK; }
};

int main(int argc, char **argv) {
    if (argc < 5) return 2;
    wchar_t wpath[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, wpath, MAX_PATH);
    float wght = (float)atof(argv[2]);
    float opsz_dip = (float)atof(argv[3]);
    int ng = atoi(argv[4]);

    HMODULE dw = LoadLibraryW(L"dwrite.dll");
    if (!dw) return 1;
    typedef HRESULT (WINAPI *CreateFn)(DWRITE_FACTORY_TYPE, REFIID, IUnknown **);
    CreateFn create = (CreateFn)GetProcAddress(dw, "DWriteCreateFactory");
    IDWriteFactory6 *fac6 = nullptr;
    if (FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory6), (IUnknown **)&fac6)) || !fac6) return 1;

    IDWriteFontFile *ffile = nullptr;
    if (FAILED(fac6->CreateFontFileReference(wpath, nullptr, &ffile))) return 1;

    DWRITE_FONT_AXIS_VALUE axes[2];
    UINT32 naxes = 0;
    if (wght > 0.0f) axes[naxes++] = { DWRITE_FONT_AXIS_TAG_WEIGHT, wght };
    if (opsz_dip > 0.0f) axes[naxes++] = { DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, opsz_dip * 0.75f };

    IDWriteFontFaceReference1 *ref1 = nullptr;
    if (FAILED(fac6->CreateFontFaceReference(ffile, 0, DWRITE_FONT_SIMULATIONS_NONE, axes, naxes, &ref1)) || !ref1) return 1;
    IDWriteFontFace5 *inst = nullptr;
    if (FAILED(ref1->CreateFontFace(&inst)) || !inst) return 1;

    DWRITE_FONT_METRICS1 fm;
    inst->GetMetrics(&fm);
    std::vector<UINT16> gids(ng);
    std::vector<DWRITE_GLYPH_METRICS> gms(ng);
    for (int i = 0; i < ng; ++i) gids[i] = (UINT16)i;
    if (FAILED(inst->GetDesignGlyphMetrics(gids.data(), (UINT32)ng, gms.data(), FALSE))) return 1;
    for (int i = 0; i < ng; ++i) printf("ADV %d %d\n", i, gms[i].advanceWidth);

    const UINT32 cps[] = { 'A', 'B', 'S', 'g', 'e', 'W', '0', '8', '@', 0x00C1u, 0x00E9u };
    for (UINT32 cp : cps) {
        UINT16 gid = 0;
        inst->GetGlyphIndices(&cp, 1, &gid);
        if (gid == 0) continue;
        Sink sink;
        if (FAILED(inst->GetGlyphRunOutline((float)fm.designUnitsPerEm, &gid, nullptr, nullptr, 1, FALSE, FALSE, &sink))) continue;
        printf("SAMP %u %zu\n", gid, sink.contours.size());
        for (const auto &c : sink.contours) {
            printf("F %zu\n", c.size());
            for (const Pt &p : c) printf("P %.3f %.3f\n", p.x, p.y);
        }
    }
    return 0;
}
""",
                    encoding="utf-8",
                )
                dw_exe = td / "dw_var_probe.exe"
                c_res = subprocess.run(
                    [str(cxx), "-std=c++23", "-O2", "-static", "-Wno-microsoft-exception-spec", str(dw_cpp), "-o", str(dw_exe)],
                    capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(c_res.returncode, 0, c_res.stdout + c_res.stderr)

                dw_win_exe = str(dw_exe) if os.name == "nt" else subprocess.check_output(["wslpath", "-w", str(dw_exe)], text=True).strip()

                def _sample_sdk_outline(segs: list[tuple]) -> list[list[tuple[float, float]]]:
                    contours: list[list[tuple[float, float]]] = []
                    cur = (0.0, 0.0)
                    start = (0.0, 0.0)
                    n_steps = 8
                    for seg in segs:
                        cmd = seg[0]
                        if cmd == "M":
                            cur = (seg[1], seg[2])
                            start = cur
                            contours.append([cur])
                        elif cmd == "L" and contours:
                            nxt = (seg[1], seg[2])
                            for k in range(1, n_steps + 1):
                                t = k / n_steps
                                contours[-1].append((cur[0] + (nxt[0] - cur[0]) * t, cur[1] + (nxt[1] - cur[1]) * t))
                            cur = nxt
                        elif cmd == "Q" and contours:
                            cx, cy, ex, ey = seg[1], seg[2], seg[3], seg[4]
                            for k in range(1, n_steps + 1):
                                t = k / n_steps
                                u = 1.0 - t
                                x = u * u * cur[0] + 2.0 * u * t * cx + t * t * ex
                                y = u * u * cur[1] + 2.0 * u * t * cy + t * t * ey
                                contours[-1].append((x, y))
                            cur = (ex, ey)
                        elif cmd == "Z" and contours:
                            for k in range(1, n_steps + 1):
                                t = k / n_steps
                                contours[-1].append((cur[0] + (start[0] - cur[0]) * t, cur[1] + (start[1] - cur[1]) * t))
                            cur = start
                    return contours

                def _pt_seg_linf(px: float, py: float, ax: float, ay: float, bx: float, by: float) -> float:
                    vx, vy = bx - ax, by - ay
                    l2 = vx * vx + vy * vy
                    if l2 <= 1e-9:
                        return max(abs(px - ax), abs(py - ay))
                    t = ((px - ax) * vx + (py - ay) * vy) / l2
                    if t < 0.0:
                        t = 0.0
                    elif t > 1.0:
                        t = 1.0
                    qx, qy = ax + t * vx, ay + t * vy
                    return max(abs(px - qx), abs(py - qy))

                def _hausdorff(a: list[list[tuple[float, float]]], b: list[list[tuple[float, float]]]) -> float:
                    def _segs(contours: list[list[tuple[float, float]]]) -> list[tuple[float, float, float, float]]:
                        out = []
                        for c in contours:
                            for i in range(len(c) - 1):
                                out.append((c[i][0], c[i][1], c[i + 1][0], c[i + 1][1]))
                        return out

                    def _one_way(src_c: list[list[tuple[float, float]]], dst_c: list[list[tuple[float, float]]]) -> float:
                        dsegs = _segs(dst_c)
                        worst = 0.0
                        for c in src_c:
                            for sx, sy in c:
                                best = min(_pt_seg_linf(sx, sy, ax, ay, bx, by) for ax, ay, bx, by in dsegs)
                                if best > worst:
                                    worst = best
                        return worst
                    return max(_one_way(a, b), _one_way(b, a))

                instances = (
                    [(400, 12), (400, 14), (400, 20), (400, 40), (700, 12), (700, 14), (700, 20), (700, 40)]
                    if has_opsz else [(400, 0), (700, 0)]
                )
                sdk_adv_by_inst = {}
                sdk_samples_by_inst = {}
                for wght, opsz in instances:
                    probe_cmd = [str(exe), "--probe-font", str(host_font_path), str(wght), str(opsz), "1000"]
                    if exe.suffix == ".exe":
                        sr = private_desktop.run(probe_cmd, capture_output=True, text=True, timeout=60)
                    else:
                        sr = subprocess.run(probe_cmd, capture_output=True, text=True, timeout=60)
                    self.assertEqual(sr.returncode, 0, sr.stdout + sr.stderr)

                    dr = private_desktop.run(
                        [dw_win_exe, win_font_path, str(wght), str(opsz), "1000"],
                        capture_output=True, text=True, timeout=60,
                    )
                    self.assertEqual(dr.returncode, 0, dr.stdout + dr.stderr)

                    sdk_adv: dict[int, int] = {}
                    sdk_segs: dict[int, list[tuple]] = {}
                    cur_gid = None
                    for ln in sr.stdout.splitlines():
                        parts = ln.split()
                        if not parts:
                            continue
                        if parts[0] == "ADV":
                            sdk_adv[int(parts[1])] = int(parts[2])
                        elif parts[0] == "OUTLINE":
                            cur_gid = int(parts[1])
                            sdk_segs[cur_gid] = []
                        elif parts[0] in ("M", "L") and cur_gid is not None:
                            sdk_segs[cur_gid].append((parts[0], int(parts[1]) / 65536.0, int(parts[2]) / 65536.0))
                        elif parts[0] == "Q" and cur_gid is not None:
                            sdk_segs[cur_gid].append((
                                "Q",
                                int(parts[1]) / 65536.0, int(parts[2]) / 65536.0,
                                int(parts[3]) / 65536.0, int(parts[4]) / 65536.0,
                            ))
                        elif parts[0] == "Z" and cur_gid is not None:
                            sdk_segs[cur_gid].append(("Z",))

                    dw_adv: dict[int, int] = {}
                    dw_samples: dict[int, list[list[tuple[float, float]]]] = {}
                    cur_dw_gid = None
                    for ln in dr.stdout.splitlines():
                        parts = ln.split()
                        if not parts:
                            continue
                        if parts[0] == "ADV":
                            dw_adv[int(parts[1])] = int(parts[2])
                        elif parts[0] == "SAMP":
                            cur_dw_gid = int(parts[1])
                            dw_samples[cur_dw_gid] = []
                        elif parts[0] == "F" and cur_dw_gid is not None:
                            dw_samples[cur_dw_gid].append([])
                        elif parts[0] == "P" and cur_dw_gid is not None and dw_samples[cur_dw_gid]:
                            dw_samples[cur_dw_gid][-1].append((float(parts[1]), float(parts[2])))

                    self.assertEqual(len(sdk_adv), 1000)
                    self.assertEqual(len(dw_adv), 1000)
                    diffs = [(g, sdk_adv[g], dw_adv[g]) for g in range(1000) if sdk_adv[g] != dw_adv[g]]
                    self.assertEqual(diffs, [], f"HVAR advance diffs at wght={wght} opsz={opsz}: {diffs[:10]}")

                    self.assertGreaterEqual(len(dw_samples), 10)
                    for g, dpts in dw_samples.items():
                        spts = _sample_sdk_outline(sdk_segs.get(g, []))
                        self.assertTrue(spts and dpts, f"missing sampled outline for gid {g}")
                        hdist = _hausdorff(spts, dpts)
                        self.assertLessEqual(hdist, 1.0, f"outline Hausdorff error {hdist:.3f} > 1.0 font unit for gid {g} at wght={wght} opsz={opsz}")
                        sdk_samples_by_inst[(wght, opsz, g)] = spts
                    sdk_adv_by_inst[(wght, opsz)] = sdk_adv

                # Prove non-zero weight-only advance AND curve-geometry outline deltas at fixed opsz so default-instance substitutes fail.
                def_key = (400, 40) if has_opsz else (400, 0)
                bold_key = (700, 40) if has_opsz else (700, 0)
                changed_adv = sum(
                    1 for g in range(1000)
                    if sdk_adv_by_inst[bold_key][g] != sdk_adv_by_inst[def_key][g]
                )
                self.assertGreater(changed_adv, 500, "bold instance must change >500 glyph advances vs default")
                sample_gid = next(g for (w, o, g) in sdk_samples_by_inst if (w, o) == def_key)
                outline_shift = _hausdorff(
                    sdk_samples_by_inst[(def_key[0], def_key[1], sample_gid)],
                    sdk_samples_by_inst[(bold_key[0], bold_key[1], sample_gid)],
                )
                self.assertGreater(outline_shift, 5.0, f"bold vs default outline Hausdorff shift {outline_shift:.2f} too small")
                if has_opsz:
                    opsz_changed = sum(
                        1 for g in range(1000)
                        if sdk_adv_by_inst[(400, 40)][g] != sdk_adv_by_inst[(400, 12)][g]
                    )
                    self.assertGreater(opsz_changed, 100, "opsz 40 DIP vs 12 DIP must change >100 glyph advances")


class BidiTests(unittest.TestCase):
    """D01 T02 s9: UAX #9 bidi, per-line reordering, bracket mirroring, RTL caret/selection, FlowDirection, and mutations."""

    @staticmethod
    def _ui_sources(overrides: dict[str, Path] | None = None) -> list[str]:
        overrides = overrides or {}
        manifest = json.loads((ROOT / "ui" / "sources.json").read_text(encoding="utf-8"))
        srcs = []
        for rel in manifest["portable"]:
            if rel in overrides:
                srcs.append(str(overrides[rel]))
            else:
                srcs.append(str(ROOT / "ui" / rel))
        srcs.extend([
            str(ROOT / "parts" / "unicode" / "unicode.c"),
            str(ROOT / "parts" / "unicode" / "unicode_data.c"),
        ])
        return srcs

    def _compile_and_run_bidi(self, td: Path, name: str, overrides: dict[str, Path] | None = None):
        cc = VariableFontTests._find_host_clang()
        suffix = ".exe" if os.name == "nt" or "mingw32" in Path(cc).name else ""
        exe = td / f"{name}{suffix}"
        cmd = [
            cc, "-std=gnu23", "-O2", "-Wall", "-Wextra", "-Werror", "-DIM_HOST_TEST",
            f"-I{ROOT / 'include'}", f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
            str(ROOT / "tests" / "fixtures" / "test_bidi.c"),
            *self._ui_sources(overrides),
            "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ROOT), timeout=120)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        return private_desktop.run([str(exe)], capture_output=True, text=True, cwd=str(ROOT), timeout=60)

    def test_bidi_self_tests_and_planted_mutations(self):
        with tempfile.TemporaryDirectory(prefix="im_bidi_") as tmp:
            td = Path(tmp)
            # 1. Unmutated production code must pass with zero leaks.
            ok_run = self._compile_and_run_bidi(td, "test_bidi_ok")
            self.assertEqual(ok_run.returncode, 0, ok_run.stdout + ok_run.stderr)
            self.assertIn("PASS", ok_run.stdout)

            # 2. Planted fault A: disable odd-level bracket mirroring in ui/bidi.c.
            bidi_src = (ROOT / "ui" / "bidi.c").read_text(encoding="utf-8")
            mut_bidi = td / "bidi_nomirror.c"
            target_a = "if ((level & 1u) == 0u) return cp;"
            self.assertIn(target_a, bidi_src)
            mut_bidi.write_text(bidi_src.replace(target_a, "(void)level; return cp;", 1), encoding="utf-8")
            fa = self._compile_and_run_bidi(td, "test_bidi_fa", {"bidi.c": mut_bidi})
            self.assertNotEqual(fa.returncode, 0, "planted fault (no bracket mirroring) must fail")

            # 3. Planted fault B: skip per-line visual reordering in ui/paragraph.c.
            para_src = (ROOT / "ui" / "paragraph.c").read_text(encoding="utf-8")
            mut_para = td / "paragraph_noreorder.c"
            target_b = "if (!any_bidi) return true;"
            self.assertIn(target_b, para_src)
            mut_para.write_text(para_src.replace(target_b, "return true;", 1), encoding="utf-8")
            fb = self._compile_and_run_bidi(td, "test_bidi_fb", {"paragraph.c": mut_para})
            self.assertNotEqual(fb.returncode, 0, "planted fault (no per-line reordering) must fail")

            # 4. Planted fault C: cap selection to 1 rect per line in ui/caret.c.
            caret_src = (ROOT / "ui" / "caret.c").read_text(encoding="utf-8")
            mut_caret = td / "caret_onesel.c"
            target_c = "++emitted;\n            }"
            self.assertIn(target_c, caret_src)
            mut_caret.write_text(caret_src.replace(target_c, "++emitted;\n                break;\n            }", 1), encoding="utf-8")
            fc = self._compile_and_run_bidi(td, "test_bidi_fc", {"caret.c": mut_caret})
            self.assertNotEqual(fc.returncode, 0, "planted fault (single selection rect) must fail")

            # 5. Planted fault D: drop base_dir cache invalidation in ui/controls/textbox.c.
            tb_src = (ROOT / "ui" / "controls" / "textbox.c").read_text(encoding="utf-8")
            mut_tb = td / "textbox_nocacheinv.c"
            target_d = "tb->last_layout_base_dir == base_dir) return true;"
            self.assertIn(target_d, tb_src)
            mut_tb.write_text(tb_src.replace(target_d, "true) return true;", 1), encoding="utf-8")
            fd = self._compile_and_run_bidi(td, "test_bidi_fd", {"controls/textbox.c": mut_tb})
            self.assertNotEqual(fd.returncode, 0, "planted fault (no FlowDirection cache invalidation) must fail")

            # 6. Planted fault E: break opposite-base trailing affinity on visual Left in ui/caret.c.
            mut_caret2 = td / "caret_cycle.c"
            target_e = "bool end_opposite_base = (sctx.best_cl.is_rtl != (ln->base_level != 0u));"
            self.assertIn(target_e, caret_src)
            mut_caret2.write_text(caret_src.replace(target_e, "bool end_opposite_base = false;", 1), encoding="utf-8")
            fe = self._compile_and_run_bidi(td, "test_bidi_fe", {"caret.c": mut_caret2})
            self.assertNotEqual(fe.returncode, 0, "planted fault (visual Left cycle on Hebrew-in-LTR) must fail")

            # 7. Planted fault F: skip IM_PARA_WS_COLLAPSE newline normalization before bidi in ui/paragraph.c.
            mut_para2 = td / "paragraph_nocollapse.c"
            target_f = "if (!collapse || len == 0u) {"
            self.assertIn(target_f, para_src)
            mut_para2.write_text(para_src.replace(target_f, "if (true || !collapse || len == 0u) {", 1), encoding="utf-8")
            ff = self._compile_and_run_bidi(td, "test_bidi_ff", {"paragraph.c": mut_para2})
            self.assertNotEqual(ff.returncode, 0, "planted fault (collapse before bidi skipped) must fail")

            # 8. Planted fault G: break RTL word-ellipsis boundary snap in ui/paragraph.c.
            mut_para3 = td / "paragraph_nowordell.c"
            target_g = "bool valid = (style->trim == IM_PARA_TRIM_CHAR_ELLIPSIS)"
            self.assertIn(target_g, para_src)
            mut_para3.write_text(para_src.replace(target_g, "bool valid = (true || style->trim == IM_PARA_TRIM_CHAR_ELLIPSIS)", 1), encoding="utf-8")
            fg = self._compile_and_run_bidi(td, "test_bidi_fg", {"paragraph.c": mut_para3})
            self.assertNotEqual(fg.returncode, 0, "planted fault (RTL word-ellipsis broken) must fail")

            # 9. Planted fault H: force O(N) selection buffer overflow into quadratic sweep in ui/caret.c.
            mut_caret3 = td / "caret_quadsel.c"
            target_h = "if (!fctx.overflow) {"
            self.assertIn(target_h, caret_src)
            mut_caret3.write_text(caret_src.replace(target_h, "if (false && !fctx.overflow) {", 1), encoding="utf-8")
            fh = self._compile_and_run_bidi(td, "test_bidi_fh", {"caret.c": mut_caret3})
            self.assertNotEqual(fh.returncode, 0, "planted fault (quadratic selection fallback) must fail")

            # 10. Planted fault I: use per-line base_level instead of document direction across AUTO hard breaks.
            mut_caret4 = td / "caret_hardbreak_cycle.c"
            target_i = "    bool doc_rtl = para_doc_is_rtl(para);"
            self.assertIn(target_i, caret_src)
            mut_caret4.write_text(
                caret_src.replace(target_i, "    bool doc_rtl = (ln->base_level != 0u);", 1),
                encoding="utf-8",
            )
            fi = self._compile_and_run_bidi(td, "test_bidi_fi", {"caret.c": mut_caret4})
            self.assertNotEqual(fi.returncode, 0, "planted fault (AUTO hard-break direction cycle) must fail")

            # 11. Planted fault J: drop !blk_has_bidi guard on intra_splice in ui/paragraph.c.
            mut_para4 = td / "paragraph_intrasplice.c"
            target_j = "if (!blk_has_bidi && b0 == b1 && eff_wrap_pre == IM_PARA_WRAP && para->blocks[b0].line_count > 3u &&"
            self.assertIn(target_j, para_src)
            mut_para4.write_text(
                para_src.replace(target_j, "if (b0 == b1 && eff_wrap_pre == IM_PARA_WRAP && para->blocks[b0].line_count > 3u &&", 1),
                encoding="utf-8",
            )
            fj = self._compile_and_run_bidi(td, "test_bidi_fj", {"paragraph.c": mut_para4})
            self.assertNotEqual(fj.returncode, 0, "planted fault (intra_splice on bidi block) must fail")

            # 12. Planted fault K: allow TextBox hit-test fallback under font OOM in ui/controls/textbox.c.
            mut_tb2 = td / "textbox_oomfallback.c"
            target_k = "    } else if (tb->font) {\n        /* Font-backed TextBox whose paragraph rebuild failed under OOM (or stale config): refuse geometry hit-test safely. */\n        return false;\n    }"
            self.assertIn(target_k, tb_src)
            mut_tb2.write_text(tb_src.replace(target_k, "    } else if (false && tb->font) {\n        return false;\n    }", 1), encoding="utf-8")
            fk = self._compile_and_run_bidi(td, "test_bidi_fk", {"controls/textbox.c": mut_tb2})
            self.assertNotEqual(fk.returncode, 0, "planted fault (TextBox OOM hit-test fallback) must fail")


class CommandsAndListsTests(unittest.TestCase):
    """D05 T01 s4: portable im_command, im_accelerator_table, im_access_key_manager, im_list, im_list_view_model, im_selection_model."""

    def _compile_obj(self, cc: str, src: Path, obj: Path):
        cmd = [
            cc, "-std=gnu23", "-O2", "-Wall", "-Wextra", "-Werror", "-DIM_HOST_TEST",
            f"-I{ROOT / 'include'}", f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
            "-c", str(src), "-o", str(obj),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ROOT), timeout=120)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

    def _link_and_run(self, cc: str, td: Path, name: str, base_objs: dict[str, Path], overrides: dict[str, Path] | None = None):
        overrides = overrides or {}
        suffix = ".exe" if os.name == "nt" or "mingw32" in Path(cc).name else ""
        exe = td / f"{name}{suffix}"
        objs = []
        for key, obj_path in base_objs.items():
            if key in overrides:
                mut_obj = td / f"{name}_{Path(key).stem}.o"
                self._compile_obj(cc, overrides[key], mut_obj)
                objs.append(str(mut_obj))
            else:
                objs.append(str(obj_path))
        res = subprocess.run([cc, *objs, "-o", str(exe)], capture_output=True, text=True, cwd=str(ROOT), timeout=120)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        return private_desktop.run([str(exe)], capture_output=True, text=True, cwd=str(ROOT), timeout=60)

    def test_commands_and_lists_and_planted_mutations(self):
        cc = VariableFontTests._find_host_clang()
        with tempfile.TemporaryDirectory(prefix="im_cmd_list_") as tmp:
            td = Path(tmp)
            obj_dir = td / "obj"
            obj_dir.mkdir()
            manifest = json.loads((ROOT / "ui" / "sources.json").read_text(encoding="utf-8"))
            base_objs: dict[str, Path] = {}
            test_obj = obj_dir / "test_commands_lists.o"
            self._compile_obj(cc, ROOT / "tests" / "fixtures" / "test_commands_lists.c", test_obj)
            base_objs["__test__"] = test_obj
            for rel in manifest["portable"]:
                o = obj_dir / f"{rel.replace('/', '_')}.o"
                self._compile_obj(cc, ROOT / "ui" / rel, o)
                base_objs[rel] = o
            for uni_rel in ("unicode.c", "unicode_data.c"):
                o = obj_dir / f"uni_{uni_rel}.o"
                self._compile_obj(cc, ROOT / "parts" / "unicode" / uni_rel, o)
                base_objs[f"__uni_{uni_rel}__"] = o

            ok_run = self._link_and_run(cc, td, "test_cmd_lists_ok", base_objs)
            self.assertEqual(ok_run.returncode, 0, ok_run.stdout + ok_run.stderr)
            self.assertIn("TEST_COMMANDS_LISTS OK", ok_run.stdout)

            # 1. Fault A: command execution ignores can_execute refusal in ui/command.c.
            cmd_src = (ROOT / "ui" / "command.c").read_text(encoding="utf-8")
            mut_cmd = td / "command_norefuse.c"
            t_a = "bool ok = im_command_can_execute(cmd, param);"
            self.assertIn(t_a, cmd_src)
            mut_cmd.write_text(cmd_src.replace(t_a, "(void)param; bool ok = true;", 1), encoding="utf-8")
            fa = self._link_and_run(cc, td, "test_cmd_fa", base_objs, {"command.c": mut_cmd})
            self.assertNotEqual(fa.returncode, 0, "planted fault A (command refusal) must fail")

            # 2. Fault B: accelerator scope precedence drops distance ordering in ui/accelerator.c.
            acc_src = (ROOT / "ui" / "accelerator.c").read_text(encoding="utf-8")
            mut_acc = td / "accelerator_nodist.c"
            t_b = "if (a->dist != b->dist) return a->dist < b->dist;"
            self.assertIn(t_b, acc_src)
            mut_acc.write_text(acc_src.replace(t_b, "/* dropped dist */", 1), encoding="utf-8")
            fb = self._link_and_run(cc, td, "test_cmd_fb", base_objs, {"accelerator.c": mut_acc})
            self.assertNotEqual(fb.returncode, 0, "planted fault B (scope precedence) must fail")

            # 3. Fault C: access-key duplicate resolution ignores visual-tree pre-order in ui/access_key.c.
            ak_src = (ROOT / "ui" / "access_key.c").read_text(encoding="utf-8")
            mut_ak = td / "access_key_novisual.c"
            t_c = "if (a->visual_order != b->visual_order) return a->visual_order < b->visual_order;"
            self.assertIn(t_c, ak_src)
            mut_ak.write_text(ak_src.replace(t_c, "/* dropped visual order */", 1), encoding="utf-8")
            fc = self._link_and_run(cc, td, "test_cmd_fc", base_objs, {"access_key.c": mut_ak})
            self.assertNotEqual(fc.returncode, 0, "planted fault C (access-key visual order) must fail")

            # 4. Fault D: list move emits IM_LIST_RESET instead of IM_LIST_MOVE in ui/list.c.
            list_src = (ROOT / "ui" / "list.c").read_text(encoding="utf-8")
            mut_list = td / "list_resetonly.c"
            t_d = "ch.action = IM_LIST_MOVE;"
            self.assertIn(t_d, list_src)
            mut_list.write_text(list_src.replace(t_d, "ch.action = IM_LIST_RESET;", 1), encoding="utf-8")
            fd = self._link_and_run(cc, td, "test_cmd_fd", base_objs, {"list.c": mut_list})
            self.assertNotEqual(fd.returncode, 0, "planted fault D (reset-only move delta) must fail")

            # 5. Fault E: view model skips filter on incremental insert in ui/list_view_model.c.
            vm_src = (ROOT / "ui" / "list_view_model.c").read_text(encoding="utf-8")
            mut_vm = td / "vm_nofilter.c"
            t_e = "if (vm->filter_fn && !vm->filter_fn(change->new_item, vm->filter_ctx)) {"
            self.assertIn(t_e, vm_src)
            mut_vm.write_text(vm_src.replace(t_e, "if (false && vm->filter_fn && !vm->filter_fn(change->new_item, vm->filter_ctx)) {", 1), encoding="utf-8")
            fe = self._link_and_run(cc, td, "test_cmd_fe", base_objs, {"list_view_model.c": mut_vm})
            self.assertNotEqual(fe.returncode, 0, "planted fault E (omitted filter) must fail")

            # 6. Fault F: selection model drops selected IDs on move instead of keeping identity in ui/selection_model.c.
            sm_src = (ROOT / "ui" / "selection_model.c").read_text(encoding="utf-8")
            mut_sm = td / "sm_noindex.c"
            t_f = "        case IM_LIST_MOVE:\n        case IM_LIST_ITEM_CHANGED:"
            self.assertIn(t_f, sm_src)
            mut_sm.write_text(sm_src.replace(t_f, "        case IM_LIST_MOVE:\n            sm->selected_count = 0u;\n            break;\n        case IM_LIST_ITEM_CHANGED:", 1), encoding="utf-8")
            ff = self._link_and_run(cc, td, "test_cmd_ff", base_objs, {"selection_model.c": mut_sm})
            self.assertNotEqual(ff.returncode, 0, "planted fault F (selection identity loss) must fail")

            # 7. Fault G: incremental load accepts stale request_generation in ui/list.c.
            mut_list2 = td / "list_stalegen.c"
            t_g = "!list->load_in_flight || request_generation != list->request_generation ||"
            self.assertIn(t_g, list_src)
            mut_list2.write_text(list_src.replace(t_g, "(!list->load_in_flight && request_generation == 0u) ||", 1), encoding="utf-8")
            fg = self._link_and_run(cc, td, "test_cmd_fg", base_objs, {"list.c": mut_list2})
            self.assertNotEqual(fg.returncode, 0, "planted fault G (stale generation accepted) must fail")


class NumberFormatTests(unittest.TestCase):
    """D07 T01 s40: portable im_number_format + v6 im_host + Windows GetLocaleInfoEx + WM_SETTINGCHANGE."""

    def test_portable_number_format_and_planted_faults(self):
        cc = VariableFontTests._find_host_clang()
        with tempfile.TemporaryDirectory(prefix="im_nf_port_") as tmp:
            td = Path(tmp)
            harness = td / "nf_portable.c"
            harness.write_text(
                '#include <stdio.h>\n'
                '#include <string.h>\n'
                '#include "host.h"\n'
                'static im_host_result ok_cb(void *ctx, im_number_format *out) {\n'
                '    (void)ctx; strcpy(out->decimal_sep, ","); strcpy(out->grouping_sep, "."); return IM_HOST_OK;\n'
                '}\n'
                'int main(void) {\n'
                '    uint8_t p = 0, s = 0;\n'
                '    if (!im_number_format_parse_grouping("3;0", &p, &s) || p != 3 || s != 3) return 1;\n'
                '    if (!im_number_format_parse_grouping("3;2;0", &p, &s) || p != 3 || s != 2) return 2;\n'
                '    if (!im_number_format_parse_grouping("3", &p, &s) || p != 3 || s != 0) return 3;\n'
                '    if (!im_number_format_parse_grouping("0", &p, &s) || p != 0 || s != 0) return 4;\n'
                '    if (im_number_format_parse_grouping("3;0;2", &p, &s)) return 5;\n'
                '    im_host h; memset(&h, 0, sizeof(h));\n'
                '    h.version = 5u; h.size = sizeof(h); h.number_format = ok_cb;\n'
                '    im_number_format nf;\n'
                '    if (im_host_number_format(&h, &nf) != IM_HOST_UNSUPPORTED) return 6;\n'
                '    h.version = 6u; h.size = IM_HOST_V6_SIZE;\n'
                '    if (im_host_number_format(&h, &nf) != IM_HOST_OK || strcmp(nf.decimal_sep, ",") != 0) return 7;\n'
                '    const char *miss = NULL;\n'
                '    if (im_host_require(&h, "number_format", &miss) != IM_HOST_OK) return 8;\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8",
            )
            suffix = ".exe" if os.name == "nt" or "mingw32" in Path(cc).name else ""
            def _run(host_c: Path, tag: str):
                exe = td / f"nf_{tag}{suffix}"
                cmd = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                       f"-I{ROOT / 'include'}", f"-I{ROOT / 'ui'}",
                       str(harness), str(host_c), str(ROOT / "ui" / "theme.c"), str(ROOT / "ui" / "theme_data.c"),
                       "-o", str(exe)]
                r = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ROOT), timeout=60)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                return private_desktop.run([str(exe)], capture_output=True, text=True, cwd=str(ROOT), timeout=30)

            self.assertEqual(_run(ROOT / "ui" / "host.c", "ok").returncode, 0)

            # Planted fault A: drop v5 size cap in ui/host.c.
            hsrc = (ROOT / "ui" / "host.c").read_text(encoding="utf-8")
            m1 = td / "host_nocap.c"
            t1 = "else if (host->version == 5u && cap > IM_HOST_V5_SIZE) cap = IM_HOST_V5_SIZE;"
            self.assertIn(t1, hsrc)
            m1.write_text(hsrc.replace(t1, "/* dropped v5 cap */", 1), encoding="utf-8")
            self.assertNotEqual(_run(m1, "fa").returncode, 0, "planted fault (v5 cap) must fail")

            # Planted fault B: break 3;2;0 secondary grouping in ui/host.c.
            m2 = td / "host_nogrp.c"
            t2 = "    if (count == 3u && parts[2] == 0u) {\n        *out_primary = parts[0];\n        *out_secondary = parts[1];"
            self.assertIn(t2, hsrc)
            m2.write_text(
                hsrc.replace(
                    t2,
                    "    if (count == 3u && parts[2] == 0u) {\n        *out_primary = parts[0];\n        *out_secondary = parts[0];",
                    1,
                ),
                encoding="utf-8",
            )
            self.assertNotEqual(_run(m2, "fb").returncode, 0, "planted fault (3;2;0 secondary grouping) must fail")

    def test_windows_live_number_format_and_settingchange(self):
        if os.name != "nt":
            self.skipTest("Windows-only live GetLocaleInfoEx and WM_SETTINGCHANGE test")
        exe = BUILD / "test" / "test-number-format.exe"
        self.assertTrue(exe.is_file(), f"missing {exe}")
        res = private_desktop.run([str(exe)], capture_output=True, text=True, cwd=str(ROOT), timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("TEST_NUMBER_FORMAT OK", res.stdout)

        # Planted fault C: mutating src/settings.c to pass invariant locale (L"") instead of
        # LOCALE_NAME_USER_DEFAULT must fail the user-override contract check.
        tc = VariableFontTests._ensure_llvm()
        cc = str(tc / "bin" / ("x86_64-w64-mingw32-clang.exe" if os.name == "nt" else "x86_64-w64-mingw32-clang"))
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            harness = td / "mut_locale_harness.c"
            harness.write_text(
                '#include <impossible/settings.h>\n'
                '#include "window_state.h"\n'
                '#include <windows.h>\n'
                'static int fake_gli(void *u, LPCWSTR loc, LCTYPE lt, LPWSTR buf, int cap) {\n'
                '    (void)u;\n'
                '    if (loc != NULL || (lt & LOCALE_NOUSEROVERRIDE) != 0u) return 0;\n'
                '    const wchar_t *s = L"1";\n'
                '    if (lt == LOCALE_SDECIMAL) s = L",";\n'
                '    else if (lt == LOCALE_STHOUSAND) s = L".";\n'
                '    else if (lt == LOCALE_SGROUPING) s = L"3;0";\n'
                '    else if (lt == LOCALE_SNEGATIVESIGN) s = L"-";\n'
                '    else if (lt == LOCALE_SNATIVEDIGITS) s = L"0123456789";\n'
                '    int n = 0; while (s[n]) n++;\n'
                '    if (n + 1 > cap) return 0;\n'
                '    for (int i = 0; i <= n; i++) buf[i] = s[i];\n'
                '    return n + 1;\n'
                '}\n'
                'int main(void) {\n'
                '    im_win_locale_ops ops = { fake_gli, NULL };\n'
                '    im_win_set_locale_ops(&ops);\n'
                '    im_number_format nf;\n'
                '    return im_number_format_read(&nf) ? 0 : 1;\n'
                '}\n',
                encoding="utf-8",
            )
            def _run_settings(settings_c: Path, tag: str):
                out_exe = td / f"nf_loc_{tag}.exe"
                cmd = [
                    cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    f"-I{ROOT / 'include'}", f"-I{ROOT / 'ui'}", f"-I{ROOT / 'src'}",
                    str(harness), str(settings_c), str(ROOT / "ui" / "host.c"),
                    str(ROOT / "ui" / "theme.c"), str(ROOT / "ui" / "theme_data.c"),
                    "-o", str(out_exe),
                ]
                r = subprocess.run(cmd, capture_output=True, text=True, cwd=str(ROOT), timeout=60)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                return private_desktop.run([str(out_exe)], capture_output=True, text=True, cwd=str(ROOT), timeout=30)

            self.assertEqual(_run_settings(ROOT / "src" / "settings.c", "ok").returncode, 0)
            ssrc = (ROOT / "src" / "settings.c").read_text(encoding="utf-8")
            m3 = td / "settings_invariant.c"
            t3 = "call_get_locale_info(ops, LOCALE_NAME_USER_DEFAULT, lctype, buf, cap)"
            self.assertIn(t3, ssrc)
            m3.write_text(
                ssrc.replace(t3, 'call_get_locale_info(ops, L"", lctype, buf, cap)', 1),
                encoding="utf-8",
            )
            self.assertNotEqual(_run_settings(m3, "inv").returncode, 0, "planted fault (invariant locale) must fail")


if __name__ == "__main__":
    unittest.main()
