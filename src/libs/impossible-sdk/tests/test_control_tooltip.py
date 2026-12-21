import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

_ROOT = pathlib.Path(__file__).resolve().parent.parent
if str(_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(_ROOT / "tools"))
import private_desktop


def _ui_sources(root: pathlib.Path) -> list[str]:
    manifest = json.loads((root / "ui" / "sources.json").read_text(encoding="utf-8"))
    srcs = [str(root / "ui" / s) for s in manifest["portable"]]
    for u in ("unicode.c", "unicode_data.c"):
        up = root / "parts" / "unicode" / u
        if up.is_file():
            srcs.append(str(up))
    return srcs


def _compile_args(cc: str, root: pathlib.Path, srcs: list[str], drv: pathlib.Path, exe: pathlib.Path) -> list[str]:
    return [
        cc,
        "-I", str(root),
        "-I", str(root / "ui"),
        "-I", str(root / "parts" / "unicode"),
        *srcs,
        str(drv),
        "-o", str(exe),
    ]


class TestControlTooltip(unittest.TestCase):
    def test_tooltip_activation_implemented(self):
        root = _ROOT
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(cc, "C compiler required to execute tooltip control test")
        driver = (
            '#include "ui/controls/tooltip.h"\n'
            '#include <string.h>\n'
            'int main(void) {\n'
            '    im_palette pal; memset(&pal, 0, sizeof(pal)); pal.theme = IM_LIGHT;\n'
            '    im_tooltip tt; im_tooltip_init(&tt, &pal, NULL);\n'
            '    im_tooltip_set_text(&tt, NULL, "Tip", 3);\n'
            '    int r = im_tooltip_activate(&tt);\n'
            '    im_tooltip_destroy(&tt);\n'
            '    return (r == 1) ? 0 : 1;\n'
            '}\n'
        )
        with tempfile.TemporaryDirectory() as td:
            drv = pathlib.Path(td) / "driver.c"
            exe = pathlib.Path(td) / ("driver.exe" if os.name == "nt" else "driver")
            drv.write_text(driver, encoding="utf-8")
            srcs = _ui_sources(root)
            rc = subprocess.run(
                _compile_args(cc, root, srcs, drv, exe),
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
            run = private_desktop.run([str(exe)], timeout=30)
            self.assertEqual(run.returncode, 0, "tooltip activation did not open tooltip")

    def test_tooltip_template_in_registry(self):
        root = _ROOT
        cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(cc, "C compiler required to verify compiled template registry")
        driver = (
            '#include <string.h>\n'
            '#include "ui/controls/tooltip.h"\n'
            '#include "ui/template_data.h"\n'
            'int main(void) {\n'
            '    const char *tpl = im_template_tooltip();\n'
            '    if (!tpl || strcmp(tpl, IM_TOOLTIP_TEMPLATE_KEY) != 0) return 2;\n'
            '    for (int i = 0; i < IM_TEMPLATE_COUNT; i++) {\n'
            '        if (im_templates[i].key && strcmp(tpl, im_templates[i].key) == 0) return 0;\n'
            '    }\n'
            '    return 1;\n'
            '}\n'
        )
        with tempfile.TemporaryDirectory() as td:
            drv = pathlib.Path(td) / "tpl_driver.c"
            exe = pathlib.Path(td) / ("tpl_driver.exe" if os.name == "nt" else "tpl_driver")
            drv.write_text(driver, encoding="utf-8")
            srcs = _ui_sources(root)
            rc = subprocess.run(
                _compile_args(cc, root, srcs, drv, exe),
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)
            run = private_desktop.run([str(exe)], timeout=30)
            self.assertEqual(run.returncode, 0, "im_template_tooltip() returned a template outside im_templates[]")


if __name__ == "__main__":
    unittest.main()
