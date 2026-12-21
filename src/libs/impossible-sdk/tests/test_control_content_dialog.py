"""Content dialog template and behaviour against the pinned WinUI controls."""
import os
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/winui"))
import templates


class DialogTemplates(unittest.TestCase):
    def test_pinned_dialog(self):
        checkout = Path(os.environ.get("IMPOSSIBLE_WINUI", Path.home() / ".cache/impossible-sdk/winui"))
        compiler = templates.compile_checkout(checkout)
        style = next(t for t in compiler.templates if t["enum_id"] == "IM_TEMPLATE_CONTENT_DIALOG")
        i = style["group_start"]
        groups = compiler.groups[i:i + style["group_count"]]
        self.assertEqual({g["name"]: g["state_count"] for g in groups}, {
            "DialogShowingStates": 3, "DialogSizingStates": 2, "ButtonsVisibilityStates": 8,
            "DefaultButtonStates": 4, "DialogBorderStates": 2})
        i = style["elem_start"]
        elements = compiler.elements[i:i + style["elem_count"]]
        parts = {e["name"] for e in elements}
        self.assertLessEqual({"ContentScrollViewer", "Title", "PrimaryButton", "SecondaryButton", "CloseButton"}, parts)
        for filename, data in templates.emit(compiler).items():
            self.assertEqual((ROOT / "ui" / filename).read_text(encoding="utf-8"), data)

    def test_reject_unknown_property(self):
        root = templates.parse_xaml('<Style TargetType="ContentDialog"><Setter Property="Bogus" Value="0"/></Style>', "dialog.xaml")
        with self.assertRaisesRegex(templates.TemplateError, "unknown property"):
            templates.Compiler().compile_style(root)

    def test_dialog_grid_length(self):
        import xml.etree.ElementTree as ET
        resource = templates.res_mod
        for text in ("Auto", "*", "2*", "-1", "8,4"):
            with self.subTest(text=text), self.assertRaises(resource.Unresolved):
                resource.numbers(ET.fromstring(f"<GridLength>{text}</GridLength>"))
        self.assertEqual(resource.numbers(ET.fromstring("<GridLength>8</GridLength>")), [8 << 16])

    def test_errors_leave_the_previous_generation_intact(self):
        from tempfile import TemporaryDirectory
        from unittest.mock import patch
        resource = templates.res_mod
        with TemporaryDirectory() as folder:
            output = Path(folder).resolve() / "template_data.c"
            resource.write_generated(output, "previous")
            for method, cause in (("read_text", OSError), ("write_text", OSError),
                                  ("replace", PermissionError), ("replace", KeyboardInterrupt)):
                with self.subTest(method=method, cause=cause), patch.object(Path, method, side_effect=cause):
                    with self.assertRaises(cause):
                        if method == "read_text":
                            resource.generated_matches(output, "next")
                        else:
                            resource.write_generated(output, "next")
                self.assertEqual(output.read_text(encoding="utf-8"), "previous")
                self.assertEqual(list(output.parent.iterdir()), [output])
            if os.name == "nt":
                # A Windows reader that denies delete sharing blocks atomic replacement.
                with output.open("rb") as reader:
                    with self.assertRaises(PermissionError):
                        resource.write_generated(output, "locked")
                    self.assertEqual(reader.read(), b"previous")
                self.assertEqual(list(output.parent.iterdir()), [output])
            resource.write_generated(output, "next")
            self.assertTrue(resource.generated_matches(output, "next"))


class DialogBehaviour(unittest.TestCase):
    def test_dialog(self):
        import json
        import shutil
        import tempfile
        sys.path.insert(0, str(ROOT / "tools"))
        import private_desktop

        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(cc)
        cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
        self.assertIsNotNone(cxx)
        sources = json.loads((ROOT / "ui/sources.json").read_text(encoding="utf-8"))["portable"]
        unicode_dir = ROOT / "parts/unicode"
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / ("dialog.exe" if os.name == "nt" else "dialog")
            cpp = Path(td) / "consumer.cpp"
            obj = Path(td) / "consumer.o"
            cpp.write_text("""
#include "controls/content_dialog.h"

extern "C" bool dialog_cpp_consumer() {
    im_dialog_window owner{};
    im_content_dialog d{};
    im_dialog_options options{};
    options.buttons[IM_DIALOG_PRIMARY].label = "Yes";
    im_content_dialog_init(&d);
    if (im_content_dialog_show(&d, &owner, &options) != IM_DIALOG_OK) return false;
    if (!im_content_dialog_activate(&d, IM_DIALOG_PRIMARY)) return false;
    return !owner.current && d.result == IM_DIALOG_RESULT_PRIMARY;
}
""", encoding="utf-8")
            consumer = [cxx, "-std=c++23", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "ui"),
                        "-I", str(unicode_dir), "-c", str(cpp), "-o", str(obj)]
            command = [cc, "-std=c23", str(obj), "-I", str(ROOT), "-I", str(ROOT / "ui"), "-I", str(unicode_dir),
                       *(str(ROOT / "ui" / path) for path in sources),
                       str(unicode_dir / "unicode.c"), str(unicode_dir / "unicode_data.c"),
                       str(ROOT / "samples/gallery/content_dialog.c"), str(ROOT / "tests/fixtures/content_dialog.c"), "-o", str(exe)]
            for cmd in (consumer, command, [str(exe), str(ROOT / "fonts/selawk.ttf"), str(ROOT / "fonts/selawksb.ttf")]):
                result = private_desktop.run(cmd, capture_output=True, text=True, timeout=120)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
