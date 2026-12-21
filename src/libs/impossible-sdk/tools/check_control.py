#!/usr/bin/env python3
"""Check the mechanical points of docs/control-contract.md and docs/winui-coverage.json."""

from __future__ import annotations

import argparse
import ast
import json
import os
import pathlib
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parent.parent
X_NS = "{http://schemas.microsoft.com/winfx/2006/xaml}"

CONTRACT_POINTS = (
    "template",
    "states",
    "keyboard",
    "pointer",
    "touch",
    "pen",
    "automation",
    "mirroring",
    "density",
    "themes",
    "text_size",
    "gallery_page",
    "matrix_row",
    "test_file",
)

# Four Phase-1 controls shipped in D01 T01 §7 before Phase-3 authoring sections existed.
# Every deferred point is explicitly assigned to its owning Phase-3 section; any other failure fails --all.
PHASE1_DEFERRED_OBLIGATIONS: dict[str, dict[str, str]] = {
    ctrl: {
        "states": "D05 T01 §55",
        "keyboard": "D05 T01 §6",
        "pointer": "D05 T01 §6",
        "touch": "D05 T01 §6",
        "pen": "D05 T01 §6",
        "mirroring": "D05 T01 §55",
        "density": "D05 T01 §55",
        "themes": "D05 T01 §55",
        "text_size": "D05 T01 §55",
        "gallery_page": "D05 T01 §30",
        "matrix_row": "D05 T01 §55",
        "test_file": "D05 T01 §55",
    }
    for ctrl in ("button", "listview", "textbox", "toggle")
}

# Exact expected inventory IDs for the four Phase-1 controls (prevents swapping valid IDs between controls).
PHASE1_EXACT_INVENTORY_IDS: dict[str, str] = {
    "button": "controls:Button",
    "listview": "controls:ListView",
    "textbox": "controls:TextBox",
    "toggle": "controls:ToggleSwitch",
}

# Exact (folder -> (exclusion_category, exact_reason)) allowlist: prevents swapping category or explanation.
EXACT_ALLOWED_EXCLUSIONS: dict[str, tuple[str, str]] = {
    "Charts": ("tests-only-in-pinned-commit", "Charts has only tests in the pinned WinUI commit"),
    "Common": ("winui-internal-helper", "Shared WinUI C++ helper utilities"),
    "CommonManaged": ("winui-build-infrastructure", "Managed C# WinUI build helpers"),
    "DllHost": ("winui-build-infrastructure", "WinUI DLL host scaffolding"),
    "Generated": ("winui-build-infrastructure", "WinUI codegen output folder"),
    "Lightup": ("winui-internal-helper", "WinUI OS version light-up shim"),
    "MapControl": ("service-map-provider", "MapControl is a service of a map provider"),
    "Microsoft.UI.Xaml.Design": ("winui-build-infrastructure", "Visual Studio designer metadata package"),
    "Microsoft.UI.Xaml.FrameworkPackagePRI": ("winui-build-infrastructure", "WinUI PRI resource packaging"),
    "ResourceHelper": ("winui-internal-helper", "WinUI resource lookup helper"),
    "Telemetry": ("winui-build-infrastructure", "WinUI telemetry instrumentation"),
    "TestHooks": ("winui-build-infrastructure", "WinUI internal test hooks"),
    "WebView2": ("service-browser", "WebView2 is a service of a browser"),
    "dll": ("winui-build-infrastructure", "WinUI DLL entry and exports"),
    "dll-tabular": ("winui-build-infrastructure", "WinUI tabular DLL packaging"),
    "inc": ("winui-internal-helper", "Shared WinUI C++ headers"),
}

CHARTS_EXPECTED_ENTRIES = {"APITests", "InteractionTests", "TestUI"}


def load_valid_todo_refs(root: pathlib.Path) -> set[str]:
    """Parse actual TODO markdown files under todo/ to build the authoritative set of Dxx Tyy §N refs."""
    todo_dir = root / "todo"
    refs: set[str] = set()
    if not todo_dir.is_dir():
        return refs
    for domain_dir in sorted(todo_dir.iterdir()):
        if not domain_dir.is_dir():
            continue
        dm = re.match(r"^(\d{2})-", domain_dir.name)
        if not dm:
            continue
        dom = dm.group(1)
        for md in sorted(domain_dir.glob("TODO-*.md")):
            tm = re.match(r"^TODO-(\d{2})-", md.name)
            if not tm:
                continue
            tid = tm.group(1)
            for ln in md.read_text(encoding="utf-8").splitlines():
                sm = re.match(r"^## (\d+)\.\s+", ln)
                if sm:
                    refs.add(f"D{dom} T{tid} §{sm.group(1)}")
    return refs


def strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def has_raw_color_literal(c_source: str) -> list[str]:
    """Detect raw 6-to-8 hex digit colour literals including C integer suffixes (u, U, l, L, ul, ull).

    Exempts ONLY context-verified non-colour operations:
    - Unicode upper bound 0x10FFFF in relational comparisons (<, >, <=, >=, ==, !=).
    - Bitwise channel masks (0x00FFFFFF, 0xFF000000, 0xFFFFFFFF) immediately preceded by a bitwise operator (&, |, ^, ~).
    Colour assignments such as 'unsigned fill = 0xFF000000u;' are ALWAYS rejected.
    """
    clean = strip_c_comments(c_source)
    bad: list[str] = []
    for m in re.finditer(r"\b0[xX][0-9A-Fa-f]{6,8}(?:[uUlL]{0,3})\b", clean):
        tok = m.group(0)
        val = tok.rstrip("uUlL").lower()
        prefix = clean[max(0, m.start() - 8) : m.start()].rstrip()
        if val == "0x10ffff" and re.search(r"(?:<=|>=|==|!=|<|>)$", prefix):
            continue
        if val in {"0x00ffffff", "0xff000000", "0xffffffff"} and re.search(r"(?:&|\||\^|~)$", prefix):
            continue
        bad.append(tok)
    return bad


def find_c_func_body(c_clean: str, pattern: str) -> str | None:
    # Allow callback declarators without consuming a prototype or the next body.
    params = r"(?:[^();{}]|\([^();{}]*\))*"
    m = re.search(rf"\b(?:{pattern})\s*\({params}\)\s*\{{", c_clean, re.S)
    if not m:
        return None
    start = m.end()
    depth = 1
    i = start
    n = len(c_clean)
    in_str: str | None = None
    while i < n and depth > 0:
        ch = c_clean[i]
        if in_str is not None:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == in_str:
                in_str = None
        else:
            if ch in ('"', "'"):
                in_str = ch
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return c_clean[start:i]
        i += 1
    return None


def _is_nonempty_body(body: str | None) -> bool:
    if body is None:
        return False
    stripped = re.sub(r"\s+", "", body)
    return len(stripped) > 0 and stripped not in {";", "return0;"}


def _load_missing_reference_controls(root: pathlib.Path) -> dict[str, str]:
    pkg_path = root / "reference" / "package.json"
    if not pkg_path.is_file():
        return {}
    pkg = json.loads(pkg_path.read_text(encoding="utf-8"))
    out: dict[str, str] = {}
    for entry in pkg.get("missing_controls", []):
        if isinstance(entry, dict) and isinstance(entry.get("control"), str) and isinstance(entry.get("compiled_template"), str):
            out[entry["control"]] = entry["compiled_template"]
    return out


def _eval_int_macro(expr: str) -> int | None:
    """Safely evaluate a C integer constant expression (e.g. '40', '(40 - 10)', '40u') to int, else None."""
    s = re.sub(r"\b(\d+)[uUlL]+\b", r"\1", expr.strip())
    if not s:
        return None
    try:
        tree = ast.parse(s, mode="eval")
    except SyntaxError:
        return None

    def _ev(n: ast.AST) -> int:
        if isinstance(n, ast.Expression):
            return _ev(n.body)
        if isinstance(n, ast.Constant) and isinstance(n.value, int) and not isinstance(n.value, bool):
            return int(n.value)
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, (ast.UAdd, ast.USub)):
            v = _ev(n.operand)
            return v if isinstance(n.op, ast.UAdd) else -v
        if isinstance(n, ast.BinOp) and isinstance(n.op, (ast.Add, ast.Sub, ast.Mult, ast.FloorDiv, ast.Div)):
            a, b = _ev(n.left), _ev(n.right)
            if isinstance(n.op, ast.Add):
                return a + b
            if isinstance(n.op, ast.Sub):
                return a - b
            if isinstance(n.op, ast.Mult):
                return a * b
            if b == 0:
                raise ValueError("div by zero")
            # C integer division truncates toward zero (not Python floor division).
            return (abs(a) // abs(b)) * (-1 if (a < 0) ^ (b < 0) else 1)
        raise ValueError("unsupported expression")

    try:
        return _ev(tree)
    except ValueError:
        return None


def _replace_c_func_body(c_source: str, func_name: str, new_body: str) -> str | None:
    """Replace the brace-delimited body of a C function definition by name, returning None if not found."""
    m = re.search(rf"\b{re.escape(func_name)}\s*\([^)]*\)\s*\{{", c_source, re.S)
    if not m:
        return None
    start = m.end()
    depth = 1
    i = start
    n = len(c_source)
    in_str: str | None = None
    while i < n and depth > 0:
        ch = c_source[i]
        if in_str is not None:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == in_str:
                in_str = None
        else:
            if ch in ('"', "'"):
                in_str = ch
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return c_source[:start] + new_body + c_source[i:]
        i += 1
    return None


def _run_control_unittest(test_path: pathlib.Path) -> tuple[bool, set[str], set[str], int, int]:
    """Run unittest module at test_path in an isolated subprocess.

    Returns (ran_ok, passed_names, failed_names, skipped_count, error_count).
    """
    runner = r"""
import importlib.util, io, json, pathlib, sys, unittest

test_file = pathlib.Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("_im_checked_control_test", str(test_file))
if spec is None or spec.loader is None:
    print(json.dumps({"ok": False, "passed": [], "failed": [], "skipped": 0, "errors": 1}))
    sys.exit(0)
mod = importlib.util.module_from_spec(spec)
try:
    spec.loader.exec_module(mod)
except BaseException:
    print(json.dumps({"ok": False, "passed": [], "failed": [], "skipped": 0, "errors": 1}))
    sys.exit(0)

suite = unittest.defaultTestLoader.loadTestsFromModule(mod)
all_ids = []
def _collect(s):
    for item in s:
        if isinstance(item, unittest.TestSuite):
            _collect(item)
        else:
            all_ids.append(item.id())
_collect(suite)
res = unittest.TextTestRunner(stream=io.StringIO(), verbosity=0).run(suite)
failed_ids = {t.id() for t, _ in res.failures}
error_ids = {t.id() for t, _ in res.errors}
skipped_ids = {t.id() for t, _ in res.skipped}
passed_ids = [tid for tid in all_ids if tid not in failed_ids and tid not in error_ids and tid not in skipped_ids]
print(json.dumps({
    "ok": res.testsRun > 0 and len(res.skipped) == 0 and len(res.errors) == 0,
    "passed": passed_ids,
    "failed": sorted(failed_ids),
    "skipped": len(res.skipped),
    "errors": len(res.errors),
}))
"""
    import shutil as _shutil

    env = os.environ.copy()
    winui_dir = str(ROOT / "tools" / "winui")
    env["PYTHONPATH"] = winui_dir + (os.pathsep + env["PYTHONPATH"] if env.get("PYTHONPATH") else "")
    if not (env.get("CC") or _shutil.which("cc") or _shutil.which("clang") or _shutil.which("gcc")):
        try:
            sys.path.insert(0, str(ROOT / "tools"))
            import bootstrap as _bs
            cand = _bs.ensure_llvm() / "bin" / ("clang.exe" if os.name == "nt" else "clang")
            if cand.is_file():
                env["CC"] = str(cand)
        except Exception:
            pass

    try:
        proc = subprocess.run(
            [sys.executable, "-B", "-c", runner, str(test_path)],
            capture_output=True, text=True, timeout=60, env=env,
        )
    except Exception:
        return False, set(), set(), 0, 1
    if proc.returncode != 0:
        return False, set(), set(), 0, 1
    lines = [ln.strip() for ln in proc.stdout.splitlines() if ln.strip()]
    if not lines:
        return False, set(), set(), 0, 1
    try:
        data = json.loads(lines[-1])
    except Exception:
        return False, set(), set(), 0, 1
    return (
        bool(data.get("ok")),
        set(data.get("passed", [])),
        set(data.get("failed", [])),
        int(data.get("skipped", 0)),
        int(data.get("errors", 0)),
    )


def _stage_mutation_root(root: pathlib.Path, dst: pathlib.Path, name: str, mutated_c: str) -> pathlib.Path:
    """Copy minimal files needed to execute tests/test_control_<name>.py against a mutated control .c."""
    import shutil as _shutil

    for rel in (
        f"ui/controls/{name}.h",
        "ui/template_data.c",
        f"tests/test_control_{name}.py",
        f"tests/fixtures/{name}.c",
        f"samples/gallery/{name}.c",
        "reference/package.json",
        f"reference/cases/{name}.json",
        f"reference/template_cases/{name}.json",
        "icons/manifest.json",
        "icons/legacy-aliases.json",
        "fonts/selawk.ttf",
        "fonts/selawksb.ttf",
    ):
        src_p = root / rel
        if not src_p.is_file():
            src_p = ROOT / rel
        if src_p.is_file():
            dst_p = dst / rel
            dst_p.parent.mkdir(parents=True, exist_ok=True)
            _shutil.copy2(src_p, dst_p)
    ui_src_dir = root / "ui"
    if not (ui_src_dir / "theme.h").is_file():
        ui_src_dir = ROOT / "ui"
    if ui_src_dir.is_dir():
        (dst / "ui").mkdir(parents=True, exist_ok=True)
        for hdr in ui_src_dir.glob("*.h"):
            _shutil.copy2(hdr, dst / "ui" / hdr.name)
        for src_c in ui_src_dir.glob("*.c"):
            _shutil.copy2(src_c, dst / "ui" / src_c.name)
        src_json = ui_src_dir / "sources.json"
        if not src_json.is_file():
            src_json = ROOT / "ui" / "sources.json"
        if src_json.is_file():
            _shutil.copy2(src_json, dst / "ui" / "sources.json")
        for sub in ui_src_dir.iterdir():
            if sub.is_dir() and sub.name != "controls" and not sub.name.startswith("."):
                _shutil.copytree(sub, dst / "ui" / sub.name, dirs_exist_ok=True)
        for sub in (ROOT / "ui").iterdir():
            if sub.is_dir() and sub.name != "controls" and not sub.name.startswith(".") and not (dst / "ui" / sub.name).exists():
                _shutil.copytree(sub, dst / "ui" / sub.name, dirs_exist_ok=True)
        ctrl_src_dir = ui_src_dir / "controls"
        if not ctrl_src_dir.is_dir():
            ctrl_src_dir = ROOT / "ui" / "controls"
        if ctrl_src_dir.is_dir():
            (dst / "ui" / "controls").mkdir(parents=True, exist_ok=True)
            for cf in ctrl_src_dir.iterdir():
                if cf.is_file() and cf.suffix in (".c", ".h"):
                    _shutil.copy2(cf, dst / "ui" / "controls" / cf.name)
        for peer_c in ("peer.c", "peer_events.c", "peer_name.c", "peer_patterns.c"):
            if not (dst / "ui" / peer_c).is_file():
                p_src = ROOT / "ui" / peer_c
                if p_src.is_file():
                    _shutil.copy2(p_src, dst / "ui" / peer_c)
    pd_src = root / "tools" / "private_desktop.py"
    if not pd_src.is_file():
        pd_src = ROOT / "tools" / "private_desktop.py"
    if pd_src.is_file():
        (dst / "tools").mkdir(parents=True, exist_ok=True)
        _shutil.copy2(pd_src, dst / "tools" / "private_desktop.py")
    uni_dir = root / "parts" / "unicode"
    if not uni_dir.is_dir():
        uni_dir = ROOT / "parts" / "unicode"
    if uni_dir.is_dir():
        _shutil.copytree(uni_dir, dst / "parts" / "unicode", dirs_exist_ok=True)
    winui_src_dir = root / "tools" / "winui"
    if not winui_src_dir.is_dir():
        winui_src_dir = ROOT / "tools" / "winui"
    if winui_src_dir.is_dir():
        _shutil.copytree(winui_src_dir, dst / "tools" / "winui", dirs_exist_ok=True)
    tpl_src_dir = root / "reference" / "templates"
    if tpl_src_dir.is_dir():
        _shutil.copytree(tpl_src_dir, dst / "reference" / "templates", dirs_exist_ok=True)
    c_dst = dst / "ui" / "controls" / f"{name}.c"
    c_dst.parent.mkdir(parents=True, exist_ok=True)
    c_dst.write_text(mutated_c, encoding="utf-8")
    return dst / "tests" / f"test_control_{name}.py"


def _check_control_test_file(
    test_text: str,
    name: str,
    test_path: pathlib.Path | None = None,
    root: pathlib.Path | None = None,
) -> tuple[bool, bool]:
    """Prove control test effectiveness by executing tests/test_control_<name>.py against real mutations
    of ui/controls/<name>.c (no static AST token scanning or assert* counting).

    - Registry proof: at least one test that passes on unmodified code MUST fail when im_template_<name>()
      returns a non-registry template string.
    - Behaviour proof: either a red-first scaffold test that fails on unmodified code MUST pass when
      im_<name>_activate() is implemented, or an implemented control test that passes on unmodified code
      MUST fail when im_<name>_activate() and im_<name>_init() are neutralized.
    """
    import tempfile as _tf

    if not test_text.strip():
        return False, False
    if test_path is None or not test_path.is_file():
        return False, False
    eff_root = root if root is not None else test_path.resolve().parent.parent
    c_path = eff_root / "ui" / "controls" / f"{name}.c"
    if not c_path.is_file():
        return False, False
    c_text = c_path.read_text(encoding="utf-8")

    with _tf.TemporaryDirectory() as td_base:
        base_test = _stage_mutation_root(eff_root, pathlib.Path(td_base), name, c_text)
        ok_base, base_passed, base_failed, skipped, errors = _run_control_unittest(base_test)
    if not ok_base or skipped > 0 or errors > 0:
        return False, False

    has_reg = False
    reg_mut_c = _replace_c_func_body(
        c_text, f"im_template_{name}", '\n    return "__IM_MUTATED_NON_REGISTRY_TEMPLATE__";\n'
    )
    if reg_mut_c is not None and base_passed:
        with _tf.TemporaryDirectory() as td:
            mut_test = _stage_mutation_root(eff_root, pathlib.Path(td), name, reg_mut_c)
            _, _, reg_failed, reg_skip, reg_err = _run_control_unittest(mut_test)
            if reg_skip == 0 and reg_err == 0:
                has_reg = bool(base_passed & reg_failed)

    has_beh = False
    if base_failed:
        beh_pos_c = _replace_c_func_body(
            c_text,
            f"im_{name}_activate",
            "\n    if (!ctl) return 0;\n    ctl->activated_count += 1;\n    return ctl->activated_count;\n",
        )
        if beh_pos_c is not None:
            with _tf.TemporaryDirectory() as td:
                mut_test = _stage_mutation_root(eff_root, pathlib.Path(td), name, beh_pos_c)
                _, beh_passed, _, beh_skip, beh_err = _run_control_unittest(mut_test)
                if beh_skip == 0 and beh_err == 0:
                    has_beh = bool(base_failed & beh_passed)
    elif base_passed:
        beh_neg_c = _replace_c_func_body(c_text, f"im_{name}_activate", "\n    (void)ctl;\n    return 0;\n")
        if beh_neg_c is not None:
            init_neg = _replace_c_func_body(beh_neg_c, f"im_{name}_init", "\n    (void)ctl;\n")
            if init_neg is not None:
                beh_neg_c = init_neg
            with _tf.TemporaryDirectory() as td:
                mut_test = _stage_mutation_root(eff_root, pathlib.Path(td), name, beh_neg_c)
                _, _, beh_failed, beh_skip, beh_err = _run_control_unittest(mut_test)
                if beh_skip == 0 and beh_err == 0:
                    has_beh = bool(base_passed & beh_failed)

    return has_reg, has_beh


def load_control_cases(root: pathlib.Path, name: str) -> tuple[list[dict] | None, str | None, str | None]:
    """Load reference/cases/<name>.json or reference/template_cases/<name>.json using reference/run.py's loader.

    Returns (cases_for_control, ref_mode, error_message).
    """
    pkg_path = root / "reference" / "cases" / f"{name}.json"
    tpl_path = root / "reference" / "template_cases" / f"{name}.json"
    if pkg_path.is_file() and tpl_path.is_file():
        return None, None, f"conflicting manifests: both {pkg_path.name} and template_cases/{tpl_path.name} exist"
    if pkg_path.is_file():
        case_path, mode = pkg_path, "winui_package"
    elif tpl_path.is_file():
        camel = "".join(part.capitalize() for part in name.split("_"))
        missing_map = _load_missing_reference_controls(root)
        if camel not in missing_map:
            return (
                None,
                "compiled_template",
                f"compiled_template fallback not permitted for {camel!r}: not listed in reference/package.json missing_controls",
            )
        case_path, mode = tpl_path, "compiled_template"
    else:
        return None, None, f"missing reference/cases/{name}.json or reference/template_cases/{name}.json"

    ref_dir = str(ROOT / "reference")
    added = False
    if ref_dir not in sys.path:
        sys.path.insert(0, ref_dir)
        added = True
    try:
        import run as ref_run

        specs = ref_run.load_case_specs(case_path)
    except Exception as exc:
        return None, mode, f"{case_path.name}: rejected by reference/run.py: {exc}"
    finally:
        if added and ref_dir in sys.path:
            sys.path.remove(ref_dir)

    matching = [c for c in specs.values() if c.get("case_group") == name]
    if not matching:
        return None, mode, f"{case_path.name}: no cases with case_group={name!r}"
    canonical_names = {"tooltip": "ToolTip", "menu": "MenuFlyout"}
    camel = canonical_names.get(name, "".join(part.capitalize() for part in name.split("_")))
    wrong_ctrl = [c.get("control") for c in matching if c.get("control") != camel]
    if wrong_ctrl:
        return None, mode, f"{case_path.name}: case control identity {wrong_ctrl[0]!r} != expected {camel!r}"
    if mode == "compiled_template":
        winui_dir = str(ROOT / "tools" / "winui")
        if winui_dir not in sys.path:
            sys.path.insert(0, winui_dir)
        import check_package as _cp
        pkg_data = json.loads((root / "reference" / "package.json").read_text(encoding="utf-8"))
        tpl_c = root / "ui" / "template_data.c"
        for cs in matching:
            try:
                _cp.check_missing_control_case(cs, pkg_data, tpl_c)
            except Exception as exc:
                return None, mode, f"{case_path.name}: rejected by check_missing_control_case: {exc}"
    return matching, mode, None


def check_control(root: pathlib.Path, name: str) -> list[tuple[str, str]]:
    """Return list of (point_name, reason) failures for a control."""
    failures: list[tuple[str, str]] = []
    h_path = root / "ui" / "controls" / f"{name}.h"
    c_path = root / "ui" / "controls" / f"{name}.c"
    gallery_path = root / "samples" / "gallery" / f"{name}.c"
    test_path = root / "tests" / f"test_control_{name}.py"

    h_text = h_path.read_text(encoding="utf-8") if h_path.is_file() else ""
    h_clean = strip_c_comments(h_text)
    c_text = c_path.read_text(encoding="utf-8") if c_path.is_file() else ""
    c_clean = strip_c_comments(c_text)

    cases, ref_mode, case_err = load_control_cases(root, name)
    case_states = sorted({c.get("state") for c in (cases or []) if isinstance(c.get("state"), str) and c.get("state")})
    case_themes = {c.get("theme") for c in (cases or []) if isinstance(c.get("theme"), str)}
    case_scales = {float(c.get("scale")) for c in (cases or []) if isinstance(c.get("scale"), (int, float))}
    case_flows = {c.get("flow_direction") for c in (cases or []) if isinstance(c.get("flow_direction"), str)}

    t_text = test_path.read_text(encoding="utf-8", errors="replace") if test_path.is_file() else ""
    has_ctrl_test_registry, has_ctrl_test_behaviour = _check_control_test_file(
        t_text, name, test_path=test_path, root=root
    )

    upper = name.upper()
    # 1. template (compiler-backed discoverable non-skipped registry test + no raw hex color literals in .h or .c)
    if not c_path.is_file() or not h_path.is_file():
        failures.append(("template", f"missing ui/controls/{name}.h or ui/controls/{name}.c"))
    else:
        raw_lits = has_raw_color_literal(c_text) + has_raw_color_literal(h_text)
        tpl_key_m = re.search(rf'#\s*define\s+IM_{upper}_TEMPLATE_KEY\s+"([^"]+)"', h_clean)
        has_tpl_key_macro = tpl_key_m is not None
        has_phase1_direct = bool(re.search(r"\bIM_(?:ENGINE_)?TEMPLATE_[A-Z0-9_]+\b", c_clean))
        if raw_lits:
            failures.append(("template", f"ui/controls/{name}.{{h,c}} contains hardcoded hex literals: {raw_lits[:5]}"))
        elif not (has_ctrl_test_registry and has_tpl_key_macro) and not (
            name in PHASE1_DEFERRED_OBLIGATIONS and has_phase1_direct
        ):
            failures.append(
                (
                    "template",
                    f"missing discoverable non-skipped unittest im_templates + IM_{upper}_TEMPLATE_KEY check in tests/test_control_{name}.py",
                )
            )
        elif ref_mode == "compiled_template" and tpl_key_m is not None:
            camel = "".join(part.capitalize() for part in name.split("_"))
            missing_map = _load_missing_reference_controls(root)
            want_tpl = missing_map.get(camel)
            if want_tpl is None or tpl_key_m.group(1) != want_tpl:
                failures.append(
                    (
                        "template",
                        f"IM_{upper}_TEMPLATE_KEY {tpl_key_m.group(1)!r} != reference/package.json compiled_template {want_tpl!r}",
                    )
                )
            elif cases and any(c.get("control") != camel for c in cases):
                failures.append(("template", f"template_cases/{name}.json control identity must match {camel!r}"))

    # 2. states (must declare active IM_{upper}_STATES in stripped .h and cover all declared states)
    st_body = find_c_func_body(c_clean, r"im_state_[A-Za-z0-9_]+")
    has_c_states = _is_nonempty_body(st_body) or bool(re.search(r"\bIM_STATE_[A-Za-z0-9_]+\b", c_clean))
    declared_m = re.search(rf'#\s*define\s+IM_{upper}_STATES\s+"([^"]*)"', h_clean)
    declared_states = [s.strip() for s in declared_m.group(1).split(",") if s.strip()] if declared_m else []
    missing_declared = sorted(set(declared_states) - set(case_states))
    stateless_compiled = ref_mode == "compiled_template" and declared_m is not None and not declared_states
    if not has_c_states or (not stateless_compiled and (len(case_states) < 2 or not declared_states or missing_declared)):
        detail = f"missing declared states {missing_declared}" if missing_declared else f"missing active IM_{upper}_STATES or >=2 states in reference cases[]"
        failures.append(("states", f"{detail}"))

    # 3. keyboard
    kb_body = find_c_func_body(c_clean, r"(?:im_key_[A-Za-z0-9_]+|on_key)")
    if not _is_nonempty_body(kb_body) and not re.search(r"\bIM_EVENT_KEY[A-Za-z0-9_]*\b", c_clean):
        failures.append(("keyboard", f"ui/controls/{name}.c missing non-empty keyboard handler"))

    # 4. pointer
    ptr_body = find_c_func_body(c_clean, r"(?:im_pointer_[A-Za-z0-9_]+|on_pointer)")
    if not _is_nonempty_body(ptr_body) and not re.search(r"\bIM_EVENT_POINTER[A-Za-z0-9_]*\b", c_clean):
        failures.append(("pointer", f"ui/controls/{name}.c missing non-empty pointer handler"))

    # 5. touch (>= 40 DIP evaluated integer expression from stripped header + non-empty touch handler)
    touch_min_m = re.search(r"#\s*define\s+IM_TOUCH_MIN_DIP[ \t]+([^\n]+)", h_clean)
    touch_val = _eval_int_macro(touch_min_m.group(1)) if touch_min_m else None
    touch_ok = touch_val is not None and touch_val >= 40
    touch_body = find_c_func_body(c_clean, r"on_touch")
    if not touch_ok or not (_is_nonempty_body(touch_body) or re.search(r"\bIM_POINTER_TOUCH\b", c_clean)):
        failures.append(("touch", f"ui/controls/{name}.{{h,c}} missing active IM_TOUCH_MIN_DIP >= 40 (got {touch_val!r}) or non-empty touch handler"))

    # 6. pen
    pen_body = find_c_func_body(c_clean, r"on_pen")
    if not _is_nonempty_body(pen_body) and not re.search(r"\bIM_POINTER_PEN\b", c_clean):
        failures.append(("pen", f"ui/controls/{name}.c missing non-empty pen handler"))

    # 7. automation (control-specific IM_<UPPER>_INVENTORY_ID + real im_<name>_create_peer calling im_peer_create)
    inv_id_match = re.search(rf'#\s*define\s+IM_{re.escape(upper)}_INVENTORY_ID\s+"([^"]+)"', h_clean)
    peer_fn = find_c_func_body(c_clean, rf"im_{re.escape(name)}_create_peer")
    phase1_roles = {
        "button": "IM_ROLE_BUTTON",
        "toggle": "IM_ROLE_TOGGLESWITCH",
        "textbox": "IM_ROLE_EDIT",
        "listview": "IM_ROLE_LIST",
        "menu": "IM_ROLE_MENU",
        "content_dialog": "IM_ROLE_WINDOW",
    }
    want_role = phase1_roles.get(name)
    role_ok = (
        bool(re.search(rf"\b{re.escape(want_role)}\b", peer_fn or ""))
        if want_role
        else bool(re.search(r"\bIM_ROLE_[A-Za-z0-9_]+\b", peer_fn or ""))
    )
    has_peer = (
        _is_nonempty_body(peer_fn)
        and bool(re.search(r"\bim_peer_create\s*\(", peer_fn or ""))
        and role_ok
        and bool(re.search(rf"\bIM_{re.escape(upper)}_INVENTORY_ID\b", peer_fn or ""))
    )
    if not inv_id_match or not has_peer:
        failures.append(("automation", f"missing active IM_{upper}_INVENTORY_ID in .h or real im_{name}_create_peer calling im_peer_create in .c"))
    else:
        inv_id = inv_id_match.group(1)
        camel = "".join(part.capitalize() for part in name.split("_"))
        missing_map = _load_missing_reference_controls(root)
        expected_p1 = PHASE1_EXACT_INVENTORY_IDS.get(name)
        if expected_p1 is not None and inv_id != expected_p1:
            failures.append(("automation", f"IM_{upper}_INVENTORY_ID {inv_id!r} != required {expected_p1!r}"))
        elif ref_mode == "compiled_template" and inv_id == f"compiled-template:{camel}" and camel in missing_map:
            pass
        elif (root / "inventory.json").is_file():
            inv_data = json.loads((root / "inventory.json").read_text(encoding="utf-8"))
            recs = inv_data.get("records", {})
            if inv_id not in recs:
                failures.append(("automation", f"unknown source-qualified inventory id {inv_id!r}"))
            elif not recs[inv_id].get("is_control"):
                failures.append(("automation", f"inventory id {inv_id!r} references a non-control record"))

    # 8. mirroring
    has_c_rtl = bool(re.search(r"\b(IM_FLOW_RTL|flow_rtl|mirror)\b", c_clean))
    if not has_c_rtl or "RightToLeft" not in case_flows:
        failures.append(("mirroring", "missing RTL mirroring support in .c or RightToLeft case in reference cases[]"))

    # 9. density
    has_c_density = bool(re.search(r"\b(IM_DENSITY_COMPACT|density)\b", c_clean))
    if not has_c_density:
        failures.append(("density", "missing compact density handling in .c"))

    # 10. themes (valid WinUI ElementTheme values Light/Dark/Default + IM_THEME_HIGH_CONTRAST in .c)
    theme_body = find_c_func_body(c_clean, r"im_theme_[A-Za-z0-9_]+")
    has_c_theme = _is_nonempty_body(theme_body) or bool(re.search(r"\b(theme->|IM_THEME_[A-Za-z0-9_]+)\b", c_clean))
    has_c_hc = bool(re.search(r"\bIM_THEME_HIGH_CONTRAST\b", c_clean))
    if not has_c_theme or not has_c_hc or not {"Light", "Dark", "Default"}.issubset(case_themes):
        failures.append(("themes", "missing theme/high-contrast token usage in .c or Light/Dark/Default ElementTheme cases"))

    # 11. text_size
    has_c_text = bool(re.search(r"\b(im_text_[A-Za-z0-9_]*|text_scale|dpi_scale)\b", c_clean))
    if not has_c_text or not {1.0, 1.5, 2.0, 3.0}.issubset(case_scales):
        failures.append(("text_size", "missing text-size scaling in .c or 1.0/1.5/2.0/3.0 scales in reference cases[]"))

    # 12. gallery_page (must include control header and call im_<name>_init( in non-empty gallery_page_<name>)
    if not gallery_path.is_file():
        failures.append(("gallery_page", f"missing samples/gallery/{name}.c"))
    else:
        g_clean = strip_c_comments(gallery_path.read_text(encoding="utf-8"))
        g_body = find_c_func_body(g_clean, rf"gallery_page_{re.escape(name)}")
        if (
            f"ui/controls/{name}.h" not in g_clean
            or not _is_nonempty_body(g_body)
            or not re.search(rf"\bim_{re.escape(name)}_init\s*\(", g_body or "")
        ):
            failures.append(
                ("gallery_page", f"samples/gallery/{name}.c must include ui/controls/{name}.h and invoke im_{name}_init(...) in gallery_page_{name}")
            )

    # 13. matrix_row (validated via reference/run.py:load_case_specs for this control's case_group)
    if case_err is not None or cases is None or ref_mode not in {"winui_package", "compiled_template"} or (not stateless_compiled and len(case_states) < 2):
        failures.append(("matrix_row", case_err or f"invalid matrix cases for {name}"))

    # 14. test_file (5th generated file: must define a discoverable non-skipped behavioural unittest)
    if not test_path.is_file() or not has_ctrl_test_behaviour:
        failures.append(("test_file", f"missing discoverable non-skipped behavioural unittest in tests/test_control_{name}.py"))

    return failures


def check_deferred_refs(valid_refs: set[str]) -> list[str]:
    errors: list[str] = []
    for ctrl, defer_map in sorted(PHASE1_DEFERRED_OBLIGATIONS.items()):
        for pt, sec in sorted(defer_map.items()):
            if sec not in valid_refs:
                errors.append(f"PHASE1_DEFERRED_OBLIGATIONS[{ctrl}][{pt}]: unknown TODO section ref {sec!r}")
    return errors


def check_coverage_refs(valid_refs: set[str], dev_map: dict, tpl_map: dict) -> list[str]:
    errors: list[str] = []
    for name, entry in sorted(dev_map.items()):
        if not isinstance(entry, dict):
            errors.append(f"controls_dev:{name}: expected object")
            continue
        sec = entry.get("section")
        if sec is not None:
            if sec not in valid_refs:
                errors.append(f"controls_dev:{name}: unknown TODO section ref {sec!r}")
        else:
            cat = entry.get("exclusion_category")
            reason = entry.get("reason", "")
            expected = EXACT_ALLOWED_EXCLUSIONS.get(name)
            if expected is None or cat != expected[0]:
                errors.append(
                    f"controls_dev:{name}: exclusion_category {cat!r} not permitted for {name!r} (expected {expected[0] if expected else None!r})"
                )
            elif reason != expected[1]:
                errors.append(
                    f"controls_dev:{name}: exclusion reason {reason!r} != approved {expected[1]!r}"
                )

    for tid, entry in sorted(tpl_map.items()):
        if not isinstance(entry, dict):
            errors.append(f"generic_xaml_templates:{tid}: expected object")
            continue
        sec = entry.get("section")
        if not isinstance(sec, str) or sec not in valid_refs:
            errors.append(f"generic_xaml_templates:{tid}: unknown or missing TODO section ref {sec!r}")

    return errors


def audit_all_controls(root: pathlib.Path, strict: bool = False) -> list[str]:
    """Audit all controls under ui/controls/*.{c,h} and ensure shipped Phase-1 controls are present."""
    ctrl_dir = root / "ui" / "controls"
    if not ctrl_dir.is_dir():
        return [f"missing {ctrl_dir}"]
    valid_refs = load_valid_todo_refs(root)
    if not valid_refs:
        return ["no valid TODO section refs discovered under todo/"]
    errors = check_deferred_refs(valid_refs)
    discovered = sorted({p.stem for p in ctrl_dir.glob("*.c")} | {p.stem for p in ctrl_dir.glob("*.h")})
    missing_shipped = sorted(set(PHASE1_DEFERRED_OBLIGATIONS.keys()) - set(discovered))
    for ms in missing_shipped:
        errors.append(f"{ms} [template]: shipped Phase-1 control missing from ui/controls/")
    for name in discovered:
        fails = check_control(root, name)
        defer_map = {} if strict else PHASE1_DEFERRED_OBLIGATIONS.get(name, {})
        for pt, reason in fails:
            if pt in defer_map:
                continue
            errors.append(f"{name} [{pt}]: {reason}")
    return errors


def resolve_winui_checkout(explicit: pathlib.Path | None = None) -> pathlib.Path:
    """Resolve the pinned WinUI checkout consistently across WSL, Linux CI, and Windows CI."""
    if explicit is not None:
        return explicit
    env_dir = os.environ.get("IMPOSSIBLE_WINUI_DIR")
    if env_dir:
        return pathlib.Path(env_dir)
    # CI (.github/workflows/build.yml) caches WinUI at ~/.cache/impossible-sdk/winui on both Linux and Windows.
    candidates = [pathlib.Path.home() / ".cache" / "impossible-sdk" / "winui"]
    try:
        sys.path.insert(0, str(ROOT / "tools"))
        import bootstrap

        candidates.append(pathlib.Path(bootstrap.tools_root()) / "winui")
    except Exception:
        pass
    for cand in candidates:
        if cand.is_dir():
            return cand
    raise FileNotFoundError(
        "pinned WinUI checkout not found in any expected location: "
        + ", ".join(str(c) for c in candidates)
    )


def extract_generic_xaml_templates_from_text(xml_text: str) -> list[str]:
    """Extract every <ControlTemplate> element in generic.xaml with a stable occurrence identity."""
    root = ET.fromstring(xml_text.lstrip("\ufeff"))

    def local(tag: str) -> str:
        return tag.rsplit("}", 1)[-1]

    occ: dict[tuple[str, str], int] = {}
    out: list[str] = []

    def walk(elem: ET.Element, style_target: str | None = None, style_key: str | None = None) -> None:
        tag = local(elem.tag)
        if tag == "Style":
            style_target = elem.attrib.get("TargetType", style_target)
            style_key = elem.attrib.get(f"{X_NS}Key", elem.attrib.get(f"{X_NS}Name"))
        if tag == "ControlTemplate":
            tt = elem.attrib.get("TargetType") or style_target or "Unknown"
            ck = elem.attrib.get(f"{X_NS}Key") or style_key or "implicit"
            k = (tt, ck)
            occ[k] = occ.get(k, 0) + 1
            out.append(f"{tt}#{ck}#{occ[k]}")
        for ch in elem:
            walk(ch, style_target, style_key)

    walk(root)
    return sorted(out)


def extract_generic_xaml_templates(generic_path: pathlib.Path) -> list[str]:
    return extract_generic_xaml_templates_from_text(generic_path.read_text(encoding="utf-8-sig"))


def discover_winui_inventory(winui_root: pathlib.Path, commit: str) -> tuple[list[str], list[str], set[str]]:
    """Return (controls_dev_folders, generic_xaml_template_ids, charts_entries) strictly from pinned Git commit."""
    if not winui_root.is_dir():
        raise FileNotFoundError(f"WinUI checkout directory does not exist: {winui_root}")
    if not (winui_root / ".git").exists():
        raise RuntimeError(f"WinUI source at {winui_root} is not a Git repository; pinned commit provenance required")

    head_proc = subprocess.run(
        ["git", "-C", str(winui_root), "rev-parse", "HEAD"],
        capture_output=True,
        text=True,
        check=False,
    )
    if head_proc.returncode != 0:
        raise RuntimeError(f"failed to read HEAD of WinUI checkout {winui_root}")
    head = head_proc.stdout.strip()
    if head != commit:
        raise RuntimeError(f"WinUI checkout HEAD {head} != pinned commit {commit}")

    tree_proc = subprocess.run(
        ["git", "-C", str(winui_root), "ls-tree", "-d", "--name-only", commit, "controls/dev/"],
        capture_output=True,
        text=True,
        check=False,
    )
    if tree_proc.returncode != 0:
        raise RuntimeError(f"git ls-tree controls/dev/ failed in {winui_root}")
    folders = sorted(
        {
            ln.strip().split("/", 2)[2]
            for ln in tree_proc.stdout.splitlines()
            if ln.strip().startswith("controls/dev/")
        }
    )
    if not folders:
        raise RuntimeError(f"no controls/dev folders discovered at {commit} in {winui_root}")

    charts_proc = subprocess.run(
        ["git", "-C", str(winui_root), "ls-tree", "--name-only", commit, "controls/dev/Charts/"],
        capture_output=True,
        text=True,
        check=False,
    )
    if charts_proc.returncode != 0:
        raise RuntimeError(f"git ls-tree controls/dev/Charts/ failed at {commit} in {winui_root}")
    charts_entries = {
        ln.strip().split("/", 3)[3]
        for ln in charts_proc.stdout.splitlines()
        if ln.strip().startswith("controls/dev/Charts/")
    }
    if not charts_entries:
        raise RuntimeError(f"controls/dev/Charts/ subtree missing or empty at {commit} in {winui_root}")

    # Read generic.xaml directly from the verified pinned Git commit object (never an unverified dirty file).
    gx_proc = subprocess.run(
        ["git", "-C", str(winui_root), "show", f"{commit}:dxaml/xcp/dxaml/themes/generic.xaml"],
        capture_output=True,
        check=False,
    )
    if gx_proc.returncode != 0:
        raise RuntimeError(f"incomplete WinUI Git repo (missing generic.xaml at {commit}): {winui_root}")
    templates = extract_generic_xaml_templates_from_text(gx_proc.stdout.decode("utf-8-sig"))
    return folders, templates, charts_entries


def check_winui_coverage(root: pathlib.Path, winui_root: pathlib.Path | None = None) -> list[str]:
    errors: list[str] = []
    cov_path = root / "docs" / "winui-coverage.json"
    pin_path = root / "tools" / "winui" / "pin.json"
    if not cov_path.is_file():
        return [f"missing {cov_path}"]
    if not pin_path.is_file():
        return [f"missing {pin_path}"]

    cov = json.loads(cov_path.read_text(encoding="utf-8"))
    pin = json.loads(pin_path.read_text(encoding="utf-8"))
    if cov.get("winui_commit") != pin.get("commit"):
        errors.append(f"winui-coverage.json commit {cov.get('winui_commit')} != pin.json {pin.get('commit')}")

    valid_refs = load_valid_todo_refs(root)
    if not valid_refs:
        return ["no valid TODO section refs discovered under todo/"]

    dev_map: dict = cov.get("controls_dev", {})
    tpl_map: dict = cov.get("generic_xaml_templates", {})

    errors.extend(check_coverage_refs(valid_refs, dev_map, tpl_map))

    try:
        wroot = resolve_winui_checkout(winui_root)
        actual_folders, actual_templates, charts_entries = discover_winui_inventory(wroot, pin["commit"])
    except Exception as exc:
        errors.append(f"WinUI source verification failed: {exc}")
        return errors

    missing_folders = sorted(set(actual_folders) - set(dev_map.keys()))
    extra_folders = sorted(set(dev_map.keys()) - set(actual_folders))
    missing_tpls = sorted(set(actual_templates) - set(tpl_map.keys()))
    extra_tpls = sorted(set(tpl_map.keys()) - set(actual_templates))
    if missing_folders:
        errors.append(f"controls/dev folders missing from winui-coverage.json: {missing_folders}")
    if extra_folders:
        errors.append(f"controls/dev extra entries not in pinned WinUI: {extra_folders}")
    if missing_tpls:
        errors.append(f"generic.xaml templates missing from winui-coverage.json: {missing_tpls[:10]}")
    if extra_tpls:
        errors.append(f"generic.xaml extra templates not in pinned WinUI: {extra_tpls[:10]}")
    if charts_entries != CHARTS_EXPECTED_ENTRIES:
        errors.append(
            f"controls/dev/Charts changed contents ({sorted(charts_entries)} != {sorted(CHARTS_EXPECTED_ENTRIES)}); re-evaluate Charts exclusion"
        )

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Verify control contract points and WinUI coverage.")
    parser.add_argument("control", nargs="?", help="Control name (e.g. sample_widget)")
    parser.add_argument("--all", action="store_true", help="Audit all controls under ui/controls/*.c")
    parser.add_argument("--strict", action="store_true", help="Fail on deferred Phase-1 obligations too (with --all)")
    parser.add_argument("--root", type=pathlib.Path, default=ROOT, help="Repository root")
    parser.add_argument("--winui-coverage", action="store_true", help="Check docs/winui-coverage.json")
    parser.add_argument("--todo-refs", action="store_true", help="Check control and coverage references without fetching WinUI")
    parser.add_argument("--winui-root", type=pathlib.Path, help="Override WinUI checkout directory")
    args = parser.parse_args(argv)

    if args.todo_refs:
        refs = load_valid_todo_refs(args.root)
        cov = json.loads((args.root / "docs" / "winui-coverage.json").read_text(encoding="utf-8"))
        errors = check_deferred_refs(refs) + check_coverage_refs(refs, cov["controls_dev"], cov["generic_xaml_templates"])
        for error in errors:
            print(f"FAIL: {error}", file=sys.stderr)
        return int(bool(errors))

    if args.winui_coverage:
        errs = check_winui_coverage(args.root, args.winui_root)
        if errs:
            for e in errs:
                print(f"FAIL: {e}", file=sys.stderr)
            return 1
        cov = json.loads((args.root / "docs" / "winui-coverage.json").read_text(encoding="utf-8"))
        print(
            f"winui coverage ok: {len(cov['controls_dev'])} controls/dev folders, "
            f"{len(cov['generic_xaml_templates'])} generic.xaml templates"
        )
        return 0

    if args.all:
        errs = audit_all_controls(args.root, strict=args.strict)
        if errs:
            for e in errs:
                print(f"FAIL: {e}", file=sys.stderr)
            return 1
        n = len(list((args.root / "ui" / "controls").glob("*.c")))
        print(f"controls audit ok: {n} controls checked")
        return 0

    if not args.control:
        parser.error("provide a control name, --all, or --winui-coverage")

    failures = check_control(args.root, args.control)
    total = len(CONTRACT_POINTS)
    passed = total - len(failures)
    if failures:
        for pt, reason in failures:
            print(f"FAIL [{pt}]: {reason}", file=sys.stderr)
        print(f"control {args.control}: {passed} of {total} points", file=sys.stderr)
        return 1
    print(f"control {args.control}: {total} of {total} points")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
