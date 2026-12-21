#!/usr/bin/env python3
"""Scaffold a new control's files and red-first test stub following docs/control-contract.md."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def validate_name(name: str) -> str:
    if not re.fullmatch(r"[a-z][a-z0-9_]*", name):
        raise ValueError(f"invalid control name {name!r}: expected lowercase snake_case")
    return name


def _write_json_atomic(path: pathlib.Path, data: object) -> None:
    tmp = path.with_name(f"{path.name}.tmp.{os.getpid()}")
    tmp.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    os.replace(tmp, path)


def _write_exclusive(path: pathlib.Path, content: str, created: list[pathlib.Path]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    # Write complete bytes to a sibling staging file, then publish via atomic hard link (os.link)
    # which refuses existing files and dangling symlinks with FileExistsError and never exposes a 0-byte file.
    tmp = path.parent / f".im_scaf_{os.getpid()}_{path.name}.tmp"
    fh = None
    try:
        flags = os.O_CREAT | os.O_EXCL | os.O_WRONLY
        if hasattr(os, "O_NOFOLLOW"):
            flags |= os.O_NOFOLLOW
        fd = os.open(str(tmp), flags, 0o644)
        try:
            fh = os.fdopen(fd, "w", encoding="utf-8", newline="\n")
            fh.write(content)
            fh.flush()
        except BaseException:
            if fh is None:
                try:
                    os.close(fd)
                except OSError:
                    pass
            raise
        finally:
            if fh is not None:
                fh.close()
                fh = None
        os.link(str(tmp), str(path))
        created.append(path)
    finally:
        tmp.unlink(missing_ok=True)


def _load_missing_reference_controls(root: pathlib.Path) -> dict[str, dict]:
    pkg_path = root / "reference" / "package.json"
    if not pkg_path.is_file():
        return {}
    pkg = json.loads(pkg_path.read_text(encoding="utf-8"))
    out: dict[str, dict] = {}
    for entry in pkg.get("missing_controls", []):
        if isinstance(entry, dict) and isinstance(entry.get("control"), str) and isinstance(entry.get("compiled_template"), str):
            out[entry["control"]] = entry
    return out


def _journal_entry(root: pathlib.Path, path: pathlib.Path, content: str) -> dict[str, str]:
    return {
        "rel": str(path.relative_to(root)),
        "sha256": hashlib.sha256(content.encode("utf-8")).hexdigest(),
    }


def _file_owned_by_scaffold(path: pathlib.Path, expected_sha256: str) -> bool:
    """Return True only when path is a regular file whose bytes exactly match the scaffold content digest.
    Never treat symlinks, 0-byte foreign files, or mismatched files as owned."""
    if path.is_symlink() or not path.is_file():
        return False
    raw = path.read_bytes()
    return hashlib.sha256(raw).hexdigest() == expected_sha256


def recover_scaffold(root: pathlib.Path, name: str) -> list[pathlib.Path]:
    """Remove only owned leftover files recorded from a previously interrupted/locked scaffold of name."""
    journal = root / f".im_scaffold_cleanup_{name}.json"
    if not journal.is_file():
        return []
    entries = json.loads(journal.read_text(encoding="utf-8"))
    still_locked: list[dict[str, str]] = []
    removed: list[pathlib.Path] = []
    first_err: OSError | None = None
    for entry in entries:
        if not isinstance(entry, dict) or not isinstance(entry.get("rel"), str) or not isinstance(entry.get("sha256"), str):
            continue
        rel = entry["rel"]
        sha = entry["sha256"]
        p = root / rel
        if not p.exists() and not p.is_symlink():
            continue
        if not _file_owned_by_scaffold(p, sha):
            continue
        try:
            p.unlink(missing_ok=True)
            removed.append(p)
        except OSError as exc:
            if first_err is None:
                first_err = exc
            still_locked.append(entry)
    if still_locked:
        _write_json_atomic(journal, still_locked)
        assert first_err is not None
        raise first_err
    journal.unlink(missing_ok=True)
    return removed


def scaffold_control(
    root: pathlib.Path,
    name: str,
    inventory_id: str,
    reference_mode: str = "winui_package",
    template_key: str | None = None,
) -> list[pathlib.Path]:
    validate_name(name)
    recover_scaffold(root, name)
    if reference_mode not in {"winui_package", "compiled_template"}:
        raise ValueError(f"invalid reference_mode {reference_mode!r}")

    upper = name.upper()
    camel = "".join(part.capitalize() for part in name.split("_"))
    tpl_key = template_key or camel

    missing_entry: dict | None = None
    if reference_mode == "compiled_template":
        missing_map = _load_missing_reference_controls(root)
        missing_entry = missing_map.get(camel)
        if missing_entry is None:
            raise ValueError(
                f"control {camel!r} is not declared in reference/package.json missing_controls; "
                f"cannot use compiled_template fallback (eligible: {sorted(missing_map)})"
            )
        expected_tpl = missing_entry["compiled_template"]
        if template_key is None:
            tpl_key = expected_tpl
        elif tpl_key != expected_tpl:
            raise ValueError(
                f"control {camel!r} compiled_template must be {expected_tpl!r} per reference/package.json, got {tpl_key!r}"
            )

    h_path = root / "ui" / "controls" / f"{name}.h"
    c_path = root / "ui" / "controls" / f"{name}.c"
    gallery_path = root / "samples" / "gallery" / f"{name}.c"
    case_dir = "cases" if reference_mode == "winui_package" else "template_cases"
    case_path = root / "reference" / case_dir / f"{name}.json"
    # Placed directly under tests/test_*.py so sharded CI and unittest discovery run it automatically.
    test_path = root / "tests" / f"test_control_{name}.py"

    states = ["Normal", "PointerOver", "Pressed", "Disabled", "Focused"]
    if reference_mode == "compiled_template" and missing_entry is not None:
        winui_dir = str(ROOT / "tools" / "winui")
        if winui_dir not in sys.path:
            sys.path.insert(0, winui_dir)
        import check_package as _cp
        compiled_map = _cp.parse_compiled_templates(root / "ui" / "template_data.c")
        tpl_info = _cp._resolve_missing_control_template(missing_entry, compiled_map, root)
        states = sorted(tpl_info.get("states", set()))
    states_csv = ",".join(states)

    h_content = (
        f"#ifndef IMPOSSIBLE_UI_CONTROL_{upper}_H\n"
        f"#define IMPOSSIBLE_UI_CONTROL_{upper}_H\n\n"
        f"#include <stdbool.h>\n"
        f"#include <stdint.h>\n"
        f"#include \"ui/peer.h\"\n\n"
        "/* Inventory identity, template key and complete pinned state list. */\n"
        f"#define IM_{upper}_INVENTORY_ID \"{inventory_id}\"\n"
        f"#define IM_{upper}_TEMPLATE_KEY \"{tpl_key}\"\n"
        f"#define IM_{upper}_STATES \"{states_csv}\"\n"
        f"#define IM_TOUCH_MIN_DIP 40\n"
        f"#define IM_THEME_HIGH_CONTRAST 2\n\n"
        "/* Instance state for this control. */\n"
        f"typedef struct im_{name} {{\n"
        f"    const char *inventory_id;\n"
        f"    int visual_state;\n"
        f"    int density;\n"
        f"    int flow_rtl;\n"
        f"    int text_scale;\n"
        f"    int activated_count;\n"
        f"}} im_{name};\n\n"
        "/* Return the compiled template key. */\n"
        f"const char *im_template_{name}(void);\n\n"
        "/* Initialise the control before use. */\n"
        f"void im_{name}_init(im_{name} *ctl);\n\n"
        "/* Activate the control. */\n"
        f"int im_{name}_activate(im_{name} *ctl);\n\n"
        "/* Create the automation peer for this control. */\n"
        f"im_peer_result im_{name}_create_peer(im_{name} *ctl, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id);\n\n"
        f"#endif\n"
    )

    c_content = (
        f"#include \"ui/controls/{name}.h\"\n\n"
        f"const char *im_template_{name}(void) {{\n"
        f"    return \"{tpl_key}\";\n"
        f"}}\n\n"
        f"static int im_state_{name}(const im_{name} *ctl) {{\n"
        f"    return ctl ? ctl->visual_state : 0;\n"
        f"}}\n\n"
        f"static int on_key(im_{name} *ctl, int key) {{\n"
        f"    if (!ctl) return 0;\n"
        f"    if (key == 32 || key == 13) return im_{name}_activate(ctl);\n"
        f"    return 0;\n"
        f"}}\n\n"
        f"static int on_pointer(im_{name} *ctl, int kind) {{\n"
        f"    if (!ctl) return 0;\n"
        f"    if (kind == 1) return IM_TOUCH_MIN_DIP;\n"
        f"    if (kind == 3) return im_{name}_activate(ctl);\n"
        f"    return 0;\n"
        f"}}\n\n"
        f"static int on_touch(im_{name} *ctl) {{\n"
        f"    return ctl ? IM_TOUCH_MIN_DIP : 0;\n"
        f"}}\n\n"
        f"static int on_pen(im_{name} *ctl) {{\n"
        f"    return on_pointer(ctl, 2);\n"
        f"}}\n\n"
        f"im_peer_result im_{name}_create_peer(im_{name} *ctl, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id) {{\n"
        f"    if (!ctl || !tree || !out_id) return IM_PEER_ERR_INVALID;\n"
        f"    im_peer_desc desc;\n"
        f"    for (size_t i = 0u; i < sizeof(desc); i++) ((unsigned char *)&desc)[i] = 0u;\n"
        f"    desc.role = IM_ROLE_CUSTOM;\n"
        f"    desc.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_ENABLED;\n"
        f"    desc.inventory_id = IM_{upper}_INVENTORY_ID;\n"
        f"    desc.class_name = \"{camel}\";\n"
        f"    return im_peer_create(tree, parent, &desc, out_id);\n"
        f"}}\n\n"
        f"static int im_theme_{name}_token(int theme_kind, int density, int flow_rtl, int text_scale) {{\n"
        f"    int hc = (theme_kind == IM_THEME_HIGH_CONTRAST) ? 1 : 0;\n"
        f"    return hc + density + flow_rtl + text_scale;\n"
        f"}}\n\n"
        f"int im_{name}_activate(im_{name} *ctl) {{\n"
        f"    if (!ctl) return 0;\n"
        f"    /* TODO: implement real {name} activation behaviour */\n"
        f"    return 0;\n"
        f"}}\n\n"
        f"void im_{name}_init(im_{name} *ctl) {{\n"
        f"    if (!ctl) return;\n"
        f"    ctl->inventory_id = IM_{upper}_INVENTORY_ID;\n"
        f"    ctl->visual_state = 0;\n"
        f"    ctl->visual_state = im_state_{name}(ctl);\n"
        f"    ctl->density = 0;\n"
        f"    ctl->flow_rtl = 0;\n"
        f"    ctl->text_scale = 100;\n"
        f"    ctl->activated_count = 0;\n"
        f"    (void)im_template_{name}();\n"
        f"    (void)on_key(ctl, 0);\n"
        f"    (void)on_touch(ctl);\n"
        f"    (void)on_pen(ctl);\n"
        f"    (void)im_theme_{name}_token(IM_THEME_HIGH_CONTRAST, ctl->density, ctl->flow_rtl, ctl->text_scale);\n"
        f"}}\n"
    )

    gallery_content = (
        f"/* Gallery page stub for {name}. */\n"
        f"#include \"ui/controls/{name}.h\"\n\n"
        f"void gallery_page_{name}(void) {{\n"
        f"    im_{name} ctl;\n"
        f"    im_{name}_init(&ctl);\n"
        f"}}\n"
    )

    if reference_mode == "compiled_template" and missing_entry is not None:
        base_props: dict = {}
        extra_meta = {
            "expected_elements": missing_entry["expected_elements"],
            "expected_states": missing_entry["expected_states"],
            "expected_setters": missing_entry["expected_setters"],
        }
        primary_state = states[0] if states else None
    else:
        base_props = {"Width": 120, "Height": 32}
        extra_meta = {}
        primary_state = "Normal"

    def _make_case(cid: str, theme: str, scale: float, flow: str, st: str | None) -> dict:
        c = {
            "id": cid,
            "case_group": name,
            "control": camel,
            "theme": theme,
            "scale": scale,
            "flow_direction": flow,
            "frame": {"width": 160, "height": 64},
            "properties": dict(base_props),
            **extra_meta,
        }
        if st is not None:
            c["state"] = st
        return c

    cases_list = [
        _make_case(f"{name}-{st}-Dark", "Dark", 1.0, "LeftToRight", st)
        for st in states
    ]
    if not cases_list:
        cases_list.append(_make_case(f"{name}-Dark", "Dark", 1.0, "LeftToRight", None))
    cases_list.extend([
        _make_case(f"{name}-Light-150", "Light", 1.5, "LeftToRight", primary_state),
        _make_case(f"{name}-Default-200", "Default", 2.0, "LeftToRight", primary_state),
        _make_case(f"{name}-RTL-300", "Light", 3.0, "RightToLeft", primary_state),
    ])
    case_content = json.dumps({"cases": cases_list}, indent=2) + "\n"

    if reference_mode == "compiled_template":
        tpl_check_body = (
            f"        import sys as _sys\n"
            f"        _winui_dir = str(root / \"tools\" / \"winui\")\n"
            f"        if _winui_dir not in _sys.path:\n"
            f"            _sys.path.insert(0, _winui_dir)\n"
            f"        import check_package as _cp\n"
            f"        pkg_path = root / \"reference\" / \"package.json\"\n"
            f"        pkg = json.loads(pkg_path.read_text(encoding=\"utf-8\"))\n"
            f"        entries = {{e[\"control\"]: e for e in pkg.get(\"missing_controls\", [])}}\n"
            f"        self.assertIn(\"{camel}\", entries, \"missing_controls entry required for compiled_template mode\")\n"
            f"        want_tpl = entries[\"{camel}\"][\"compiled_template\"]\n"
            f"        tpl_cases = json.loads((root / \"reference\" / \"template_cases\" / \"{name}.json\").read_text(encoding=\"utf-8\"))[\"cases\"]\n"
            f"        for _cs in tpl_cases:\n"
            f"            _cp.check_missing_control_case(_cs, pkg, root / \"ui\" / \"template_data.c\")\n"
            f"        driver = (\n"
            f"            '#include <string.h>\\n'\n"
            f"            '#include \"ui/template.h\"\\n'\n"
            f"            '#include \"ui/controls/{name}.h\"\\n'\n"
            f"            'int main(void) {{\\n'\n"
            f"            '    const char *tpl = im_template_{name}();\\n'\n"
            f"            '    if (!tpl) return 1;\\n'\n"
            f"            '    if (strcmp(tpl, IM_{upper}_TEMPLATE_KEY) != 0) return 2;\\n'\n"
            f"            '    (void)IM_TEMPLATE_COUNT; (void)im_templates;\\n'\n"
            f"            f'    return strcmp(tpl, \"{{want_tpl}}\") == 0 ? 0 : 3;\\n'\n"
            f"            '}}\\n'\n"
            f"        )\n"
        )
    else:
        tpl_check_body = (
            f"        driver = (\n"
            f"            '#include <string.h>\\n'\n"
            f"            '#include \"ui/template.h\"\\n'\n"
            f"            '#include \"ui/controls/{name}.h\"\\n'\n"
            f"            'int main(void) {{\\n'\n"
            f"            '    const char *tpl = im_template_{name}();\\n'\n"
            f"            '    if (!tpl) return 1;\\n'\n"
            f"            '    if (strcmp(tpl, IM_{upper}_TEMPLATE_KEY) != 0) return 2;\\n'\n"
            f"            '    for (int i = 0; i < IM_TEMPLATE_COUNT; i++) {{\\n'\n"
            f"            '        if ((im_templates[i].key && strcmp(tpl, im_templates[i].key) == 0) ||\\n'\n"
            f"            '            (im_templates[i].target_type && strcmp(tpl, im_templates[i].target_type) == 0)) {{\\n'\n"
            f"            '            return 0;\\n'\n"
            f"            '        }}\\n'\n"
            f"            '    }}\\n'\n"
            f"            '    return 1;\\n'\n"
            f"            '}}\\n'\n"
            f"        )\n"
        )

    test_content = (
        f"import json\n"
        f"import os\n"
        f"import pathlib\n"
        f"import shutil\n"
        f"import subprocess\n"
        f"import tempfile\n"
        f"import unittest\n\n\n"
        f"class TestControl{camel}(unittest.TestCase):\n"
        f"    def test_{name}_activation_implemented(self):\n"
        f"        root = pathlib.Path(__file__).resolve().parent.parent\n"
        f"        cc = os.environ.get(\"CC\") or shutil.which(\"cc\") or shutil.which(\"clang\") or shutil.which(\"gcc\")\n"
        f"        self.assertIsNotNone(cc, \"C compiler required to execute control test\")\n"
        f"        driver = (\n"
        f"            '#include \"ui/controls/{name}.h\"\\n'\n"
        f"            'int main(void) {{\\n'\n"
        f"            '    im_{name} ctl;\\n'\n"
        f"            '    im_{name}_init(&ctl);\\n'\n"
        f"            '    int r = im_{name}_activate(&ctl);\\n'\n"
        f"            '    return (r == 1 && ctl.activated_count == 1) ? 0 : 1;\\n'\n"
        f"            '}}\\n'\n"
        f"        )\n"
        f"        with tempfile.TemporaryDirectory() as td:\n"
        f"            drv = pathlib.Path(td) / \"driver.c\"\n"
        f"            exe = pathlib.Path(td) / \"driver.exe\"\n"
        f"            drv.write_text(driver, encoding=\"utf-8\")\n"
        f"            peer_srcs = [str(root / \"ui\" / p) for p in (\"peer.c\", \"peer_events.c\", \"peer_name.c\", \"peer_patterns.c\") if (root / \"ui\" / p).is_file()]\n"
        f"            rc = subprocess.run(\n"
        f"                [cc, \"-I\", str(root), \"-I\", str(root / \"ui\"), str(root / \"ui\" / \"controls\" / \"{name}.c\"), *peer_srcs, str(drv), \"-o\", str(exe)],\n"
        f"                capture_output=True, text=True, timeout=30,\n"
        f"            )\n"
        f"            self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)\n"
        f"            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)\n"
        f"            self.assertEqual(run.returncode, 0, \"control '{name}' activation did not increment activated_count\")\n\n"
        f"    def test_{name}_template_in_registry(self):\n"
        f"        root = pathlib.Path(__file__).resolve().parent.parent\n"
        f"        cc = os.environ.get(\"CC\") or shutil.which(\"cc\") or shutil.which(\"clang\") or shutil.which(\"gcc\")\n"
        f"        self.assertIsNotNone(cc, \"C compiler required to verify compiled template registry\")\n"
        f"{tpl_check_body}"
        f"        with tempfile.TemporaryDirectory() as td:\n"
        f"            drv = pathlib.Path(td) / \"tpl_driver.c\"\n"
        f"            exe = pathlib.Path(td) / \"tpl_driver.exe\"\n"
        f"            drv.write_text(driver, encoding=\"utf-8\")\n"
        f"            peer_srcs = [str(root / \"ui\" / p) for p in (\"peer.c\", \"peer_events.c\", \"peer_name.c\", \"peer_patterns.c\") if (root / \"ui\" / p).is_file()]\n"
        f"            rc = subprocess.run(\n"
        f"                [\n"
        f"                    cc, \"-I\", str(root), \"-I\", str(root / \"ui\"),\n"
        f"                    str(root / \"ui\" / \"controls\" / \"{name}.c\"),\n"
        f"                    *peer_srcs,\n"
        f"                    str(root / \"ui\" / \"template_data.c\"),\n"
        f"                    str(drv), \"-o\", str(exe),\n"
        f"                ],\n"
        f"                capture_output=True, text=True, timeout=30,\n"
        f"            )\n"
        f"            self.assertEqual(rc.returncode, 0, rc.stdout + rc.stderr)\n"
        f"            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)\n"
        f"            self.assertEqual(run.returncode, 0, \"im_template_{name}() returned a template outside im_templates[]\")\n\n\n"
        f"if __name__ == \"__main__\":\n"
        f"    unittest.main()\n"
    )

    plan = [
        (h_path, h_content),
        (c_path, c_content),
        (gallery_path, gallery_content),
        (case_path, case_content),
        (test_path, test_content),
    ]
    # Refuse before touching disk or writing any journal if any destination already exists (or is a symlink).
    for p, _ in plan:
        if p.exists() or p.is_symlink():
            raise FileExistsError(f"destination already exists: {p}")

    # Persist each file's {rel, sha256} ownership entry to the journal ONLY immediately before
    # exclusively creating that specific file, so abrupt termination never marks unowned files
    # and recover_scaffold() verifies content ownership before unlinking.
    journal = root / f".im_scaffold_cleanup_{name}.json"
    journal_entries: list[dict[str, str]] = []
    created: list[pathlib.Path] = []
    content_by_path = {p: text for p, text in plan}
    try:
        for p, text in plan:
            if p.exists() or p.is_symlink():
                raise FileExistsError(f"destination already exists: {p}")
            entry = _journal_entry(root, p, text)
            journal_entries.append(entry)
            _write_json_atomic(journal, journal_entries)
            _write_exclusive(p, text, created)
    except BaseException:
        still_locked: list[dict[str, str]] = []
        for p in reversed(created):
            try:
                p.unlink(missing_ok=True)
            except OSError as rb_err:
                sys.stderr.write(f"scaffold cleanup deferred for {p}: {rb_err}\n")
                still_locked.append(_journal_entry(root, p, content_by_path[p]))
        if still_locked:
            _write_json_atomic(journal, still_locked)
        else:
            journal.unlink(missing_ok=True)
        raise
    journal.unlink(missing_ok=True)
    return created


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Create a new control skeleton matching docs/control-contract.md.")
    parser.add_argument("name", help="Control name in lowercase snake_case")
    parser.add_argument("--inventory-id", help="Source-qualified inventory id from inventory.json (e.g. controls:Button)")
    parser.add_argument("--template-key", help="Compiled template key (defaults to PascalCase name)")
    parser.add_argument(
        "--reference-mode",
        choices=["winui_package", "compiled_template"],
        default="winui_package",
        help="Whether verified against WinUI reference package or compiled template",
    )
    parser.add_argument("--root", type=pathlib.Path, default=ROOT, help="Repository root")
    args = parser.parse_args(argv)

    camel = "".join(p.capitalize() for p in args.name.split("_"))
    inv_id = args.inventory_id
    if not inv_id:
        inv_path = args.root / "inventory.json"
        recs = json.loads(inv_path.read_text(encoding="utf-8")).get("records", {}) if inv_path.is_file() else {}
        if f"controls:{camel}" in recs:
            inv_id = f"controls:{camel}"
        elif args.reference_mode == "compiled_template":
            inv_id = f"compiled-template:{camel}"
        else:
            inv_id = f"controls:{camel}"
    try:
        created = scaffold_control(args.root, args.name, inv_id, args.reference_mode, args.template_key)
    except (FileExistsError, OSError, ValueError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    for p in created:
        print(f"created {p.relative_to(args.root)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
