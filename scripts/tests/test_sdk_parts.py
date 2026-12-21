"""scripts/sdk_parts.py builds Impossible SDK's portable parts with this OS's flags, and refuses one that is not."""
import importlib.util
import json
import shutil
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("sdk_parts", ROOT / "scripts/sdk_parts.py")
sdk_parts = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sdk_parts)

pytestmark = pytest.mark.skipif(shutil.which("clang-19") is None or shutil.which("llvm-nm-19") is None,
                                reason="clang-19 and llvm-nm-19 build the parts (scripts/setup.sh)")


def make_sdk(tmp_path, body):
    (tmp_path / "parts/a").mkdir(parents=True)
    (tmp_path / "parts/a/a.c").write_text(body, encoding="utf-8")
    (tmp_path / "parts.json").write_text(json.dumps({"parts": [
        {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]},
        {"name": "w", "folder": "parts/w", "depends": [], "sources": [], "portable": False},
    ]}), encoding="utf-8")
    return tmp_path


def test_a_portable_part_builds_with_every_flag_set(tmp_path, capsys):
    sdk = make_sdk(tmp_path, "#include <stddef.h>\nvoid *memset(void *, int, size_t);\n"
                             "void clear(char *p, size_t n) { memset(p, 0, n); }\n")
    assert sdk_parts.main(["--sdk", str(sdk)]) == 0
    out = capsys.readouterr().out
    for label in ("sdk-os", "kernel", "user"):
        assert f"a          {label:7} ok" in out
    assert "w " not in out


def test_a_call_outside_the_part_is_refused(tmp_path, capsys):
    sdk = make_sdk(tmp_path, "extern unsigned long GetLastError(void);\n"
                             "unsigned long leak(void) { return GetLastError(); }\n")
    assert sdk_parts.main(["--sdk", str(sdk)]) == 1
    assert "calls outside the part: GetLastError" in capsys.readouterr().out


def test_floating_point_is_refused_by_the_kernel_flags(tmp_path, capsys):
    sdk = make_sdk(tmp_path, "double half(double x) { return x / 2; }\n")
    assert sdk_parts.main(["--sdk", str(sdk)]) == 1
    assert "FAIL" in capsys.readouterr().out
