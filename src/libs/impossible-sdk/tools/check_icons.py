"""CI gate for Impossible Symbols under icons/.

Checks:
1. Every glyph in icons/manifest.json is defined in icons/source/glyphs2.py and has either a PASS verdict in
   icons/review/astra-verdicts.json or a recorded final call under '## Review record' in icons/README.md.
2. Unless --verdicts-only is passed, runs the automated pixel gates (icons/source/checks.py) at 16 and 20 px for every
   glyph in icons/source/glyphs2.py and fails on any defect.
"""

from __future__ import annotations

import argparse
import importlib
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ICONS = ROOT / "icons"
SOURCE = ICONS / "source"


def recorded_final_calls(readme_text: str) -> set[str]:
    """Return glyph names explicitly recorded as final calls under '## Review record' in icons/README.md."""
    m = re.search(r"^## Review record\b(.*?)(?=^## |\Z)", readme_text, flags=re.M | re.S)
    if not m:
        return set()
    section = m.group(1)
    names: set[str] = set()
    for bold in re.findall(r"\*\*([^*]+)\*\*", section):
        for token in re.split(r"[,:\s]+", bold):
            if re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", token):
                names.add(token)
    return names


def check_verdicts(icons_dir: Path = ICONS) -> list[str]:
    errors: list[str] = []
    manifest_path = icons_dir / "manifest.json"
    verdicts_path = icons_dir / "review" / "astra-verdicts.json"
    readme_path = icons_dir / "README.md"

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    verdicts = json.loads(verdicts_path.read_text(encoding="utf-8"))
    final_calls = recorded_final_calls(readme_path.read_text(encoding="utf-8")) if readme_path.is_file() else set()

    for entry in manifest:
        name = entry["name"]
        v = verdicts.get(name, {})
        if v.get("verdict") == "PASS":
            continue
        if name in final_calls:
            continue
        errors.append(
            f"{name}: neither PASS in icons/review/astra-verdicts.json (got {v.get('verdict')!r}) "
            f"nor recorded as a final call under '## Review record' in icons/README.md"
        )
    return errors


def check_gates(icons_dir: Path = ICONS) -> list[str]:
    source_dir = icons_dir / "source"
    sys.path.insert(0, str(source_dir))
    try:
        checks_mod = importlib.import_module("checks")
        glyphs_mod = importlib.import_module("glyphs2")
    finally:
        if sys.path and sys.path[0] == str(source_dir):
            sys.path.pop(0)

    check = checks_mod.check
    glyphs = glyphs_mod.GLYPHS

    errors: list[str] = []
    manifest = json.loads((icons_dir / "manifest.json").read_text(encoding="utf-8"))
    for entry in manifest:
        if entry["name"] not in glyphs:
            errors.append(f"{entry['name']}: present in manifest.json but missing from icons/source/glyphs2.py")

    for name, g in glyphs.items():
        for size in (16, 20):
            for defect in check(name, g["fn"](size), size, g["small"], g["offcentre"]):
                errors.append(f"{name} {size}px: {defect}")
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Verify Impossible Symbols pixel gates and Astra review verdicts.")
    parser.add_argument("--verdicts-only", action="store_true", help="Check manifest and Astra verdicts without rasterizing.")
    args = parser.parse_args(argv)

    errors = check_verdicts()
    if not args.verdicts_only:
        errors.extend(check_gates())

    if errors:
        for err in errors:
            print(f"icons: FAIL: {err}", file=sys.stderr)
        return 1
    manifest_count = len(json.loads((ICONS / "manifest.json").read_text(encoding="utf-8")))
    mode = "verdicts only" if args.verdicts_only else "gates + verdicts"
    print(f"icons: {manifest_count} glyphs ok ({mode})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
