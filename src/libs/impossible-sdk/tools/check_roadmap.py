#!/usr/bin/env python3
"""Verify that every item in docs/os-roadmap/ is mapped and answered in docs/os-roadmap-answers.md."""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

ANSWER_REQUIRED_SECTIONS: set[tuple[str, int]] = {
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 7),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 8),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7),
}

# Section-level mapping of every section in docs/os-roadmap/ to its owning SDK section ref.
ROADMAP_SECTION_MAP: dict[tuple[str, int], str] = {
    # 08-graphics-ui-TODO-05-widget-library-core.md
    ("08-graphics-ui-TODO-05-widget-library-core.md", 1): "D05 T01 §7",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 2): "D05 T01 §33",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 3): "D05 T01 §8",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 4): "D05 T01 §35",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 5): "D05 T01 §11",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 6): "D05 T01 §17",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 7): "D01 T01 §14",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 8): "D05 T01 §5",
    ("08-graphics-ui-TODO-05-widget-library-core.md", 9): "D05 T01 §31",
    # 08-graphics-ui-TODO-06-widget-dialogs.md
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 1): "D05 T01 §50",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 2): "D05 T01 §21",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 3): "D05 T01 §13",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 4): "D05 T01 §41",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 5): "D05 T01 §54",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 6): "D05 T01 §34",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7): "D05 T01 §14",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 8): "D05 T03 §1",
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 9): "D05 T01 §16",
    # 08-graphics-ui-TODO-19-fluent-component-library.md
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1): "D05 T01 §1",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 2): "D05 T01 §6",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3): "D01 T01 §7",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 4): "D05 T01 §9",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 5): "D05 T01 §10",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 6): "D05 T01 §40",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 7): "D05 T02 §1",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 8): "D05 T01 §53",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 9): "D05 T01 §25",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 10): "D05 T01 §36",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 11): "D05 T01 §26",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12): "D05 T01 §12",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 13): "D05 T01 §13",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14): "D05 T01 §15",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 15): "D05 T01 §18",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 16): "D05 T01 §47",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 17): "D05 T01 §17",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 18): "D05 T01 §19",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 19): "D05 T01 §49",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 20): "D05 T01 §23",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 21): "D05 T01 §46",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22): "D05 T01 §27",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 23): "D05 T01 §28",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 24): "D05 T01 §29",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 25): "D05 T01 §30",
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 26): "D05 T01 §55",
    # 10-platform-services-TODO-01-audio-system.md
    ("10-platform-services-TODO-01-audio-system.md", 3): "D06 T01 §7",
    ("10-platform-services-TODO-01-audio-system.md", 4): "D06 T01 §8",
    ("10-platform-services-TODO-01-audio-system.md", 5): "D06 T01 §8",
    ("10-platform-services-TODO-01-audio-system.md", 6): "D06 T01 §7",
}

# Detailed item-level answers for TODO-19 S1, S3, S12, S14 & S22 and TODO-05 S7 & S8 and TODO-06 S7.
DETAILED_ANSWERS: dict[tuple[str, int, int], tuple[str, str]] = {
    # TODO-19 §1 (Control Authoring Contract)
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1, 1): (
        "test",
        "docs/control-contract.md defines all 14 points and names each check; covered by tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1, 2): (
        "test",
        "tools/check_control.py checks all 14 mechanical points and fails naming any removed point in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1, 3): (
        "test",
        "tools/new_control.py generates control files and a red-first test stub; verified in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1, 4): (
        "reason",
        "SDK TODO sections in todo/05-controls/ already inherit docs/control-contract.md through D05 T01 §1.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1, 5): (
        "test",
        "tools/check_control.py and tests/test_ui.py run in build.yml on every push; OS scripts/lint.sh is OS-side.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 1, 6): (
        "test",
        "Delivered by D05 T01 §1 commit verified via tools/check_control.py and tests/test_ui.py.",
    ),
    # TODO-19 §3 (Toggle Switch)
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3, 1): (
        "test",
        "ui/controls/toggle.c renders compiled WinUI ToggleSwitch template at measured sizes; live-verified in D01 T01 §7.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3, 2): (
        "test",
        "ui/controls/toggle.c supports optional On/Off state content placed by flow direction; tested in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3, 3): (
        "test",
        "ui/controls/toggle.c toggles on click, Space, and midpoint drag with return below 50%; tested in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3, 4): (
        "test",
        "ui/controls/toggle.c animates knob travel using D01 T01 §4/§15 timings and snaps on reduced motion.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3, 5): (
        "test",
        "Header slot automation name binding delivered in D05 T01 §5 (ui/peer_name.c, ui/controls/toggle.c); tested in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3, 6): (
        "test",
        "ui/controls/toggle.c exposes is_on state and raises the toggle callback once per change; tested in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 3, 7): (
        "test",
        "Delivered in D01 T01 §7 (ui/controls/toggle.c).",
    ),
    # TODO-19 §12 (Flyout and Menu Flyout)
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 1): (
        "test",
        "tests/test_ui.py covers popup placement, light dismissal, nested content and focus restoration in PopupAndFlyoutTests.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 2): (
        "test",
        "tests/fixtures/menu.c verifies command changes, toggle and radio groups, separators and independent split actions.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 3): (
        "test",
        "tests/fixtures/menu.c checks shared check, icon, text and shortcut columns and mirrored chevrons.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 4): (
        "test",
        "tests/fixtures/menu.c covers navigation, access keys and matching letters. tests/test_live.py compares focus and invocation after each key.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 5): (
        "test",
        "tests/fixtures/menu.c times submenu entry and checks that moving into a child cancels a pending dismissal in both directions.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 6): (
        "test",
        "tests/fixtures/menu.c checks edge scrolling to both limits and cancellation on departure and close.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 7): (
        "test",
        "tests/fixtures/menu.c checks the context key, Shift-F10, right click and touch hold with their request counts and positions.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 8): (
        "reason",
        "The existing TODO-09 §1 context menu entry point belongs to Impossible OS. Its owner can keep that call and supply its command tree to im_menu_flyout_open.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 12, 9): (
        "test",
        "tests/test_control_menu.py compiles the pinned styles and runs the menu implementation for D05 T01 §12.",
    ),
    # TODO-19 §14 (Content Dialog and Teaching Tip)
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 1): (
        "test",
        "tests/fixtures/content_dialog.c checks all eight action combinations, their order and the default action.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 2): (
        "test",
        "ui/controls/content_dialog.c uses the pinned dialog resources and type ramp. The hosted popup shadow belongs to ui/popup.c.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 3): (
        "test",
        "tests/fixtures/content_dialog.c exercises modal focus, smoke, Enter, Escape and return to the opener.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 4): (
        "reason",
        "The host creates a window for ownerless prompts and gives it an im_dialog_window. The same frame serves both forms.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 5): (
        "need",
        "D05 T03 §1 owns the message helper and the mapping from actions to answers.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 6): (
        "need",
        "D05 T03 §1 covers the seven message button sets. D05 T03 §4 and D05 T03 §5 cover opening and saving files.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 7): (
        "need",
        "D05 T01 §43 owns the non-modal teaching tip and its action and close buttons.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 8): (
        "need",
        "D05 T01 §43 owns teaching tip positioning and dismissal when its target disappears.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 14, 9): (
        "test",
        "tests/test_control_content_dialog.py verifies the dialog frame. The separate teaching tip ships in D05 T01 §43.",
    ),
    # TODO-19 §22 (Title Bar Control)
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 1): (
        "test",
        "tests/test_control_title_bar.py exercises both buttons, the icon, labels, slots and physical caption insets.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 2): (
        "test",
        "tests/test_control_title_bar.py verifies the 32 and 48 DIP heights independently of compact label layout.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 3): (
        "test",
        "tests/fixtures/test_windows.c checks native caption hit testing and tests/test_live.py exercises the system menu.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 4): (
        "test",
        "tests/test_live.py checks native caption button bounds and pixels. Windows owns the snap flyout over its maximise button.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 5): (
        "test",
        "tests/test_control_title_bar.py checks foreground changes and transparent backdrop coverage. Windows supplies the accent preference.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 6): (
        "reason",
        "Only the OS window manager can decorate classic windows that do not host the SDK. It can supply their icon and title to TitleBar.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 7): (
        "reason",
        "The OS compositor owns TODO-08 §2 decoration rendering. It can reuse the portable TitleBar template and supply its own caption insets.",
    ),
    ("08-graphics-ui-TODO-19-fluent-component-library.md", 22, 8): (
        "test",
        "tests/test_control_title_bar.py covers the Title bar implementation in D05 T01 §27.",
    ),
    # TODO-05 §7 (Theming)
    ("08-graphics-ui-TODO-05-widget-library-core.md", 7, 1): (
        "test",
        "tools/check_control.py rejects raw hex colour literals in ui/controls/*.c; tested by planted fault in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 7, 2): (
        "reason",
        "CTRL_COLOR_* belonged to the legacy OS widget header; SDK controls use compiled WinUI theme tokens from D01 T01 §2/§14.",
    ),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 7, 3): (
        "test",
        "All SDK controls draw from im_theme tokens (D01 T01 §14) checked by tools/check_control.py and live theme captures.",
    ),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 7, 4): (
        "reason",
        "Audit rule enforced continuously by tools/check_control.py instead of a one-off OS commit.",
    ),
    # TODO-05 §8 (Accessibility Stubs)
    ("08-graphics-ui-TODO-05-widget-library-core.md", 8, 1): (
        "test",
        "Real WinUI-compatible automation peers with role, name, value, state, patterns, and inventory id shipped in D05 T01 §5 (ui/peer.c); tested in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 8, 2): (
        "test",
        "Automation roles are exposed via ui/peer.c (D05 T01 §5, tested in tests/test_ui.py); native Windows UIA bridge lives in src/uia.c (D07 T01 §8).",
    ),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 8, 3): (
        "test",
        "Public peer declarations live in ui/peer.h under D05 T01 §5 (C11/C++23 verified in tests/test_ui.py) rather than legacy include/desktop/controls.h.",
    ),
    ("08-graphics-ui-TODO-05-widget-library-core.md", 8, 4): (
        "reason",
        "Replaced by D05 T01 §5 automation peers and D07 T01 §8 UIA bridge; stub-only ARIA strings are not shipped.",
    ),
    # TODO-06 §7 (Tooltip Integration)
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 1): (
        "test",
        "Portable tooltip registration and shared ToolTipService live in ui/controls/tooltip.h and ui/controls/tooltip.c; verified by ToolTipTests in tests/test_ui.py and tests/test_control_tooltip.py.",
    ),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 2): (
        "test",
        "Tooltip timer progression (im_tooltip_step_timers in ui/controls/tooltip.c) drives WinUI's 1000 ms default hover delay (configurable to OS roadmap 400 ms via svc->initial_delay_ms), 400 ms instant reshow, and 5000 ms auto-close paused over owner or tooltip; verified by ToolTipTests in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 3): (
        "test",
        "Compiled WinUI DefaultToolTipStyle Closed/Opened visual state transitions and reduced-motion snapping live in ui/controls/tooltip.c and ui/template_data.c; verified by ToolTipTests in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 4): (
        "test",
        "Pointer-move and pointer-leave auto-hide while staying open over owner or tooltip plus Escape/Ctrl keyboard dismissal live in ui/controls/tooltip.c; verified by ToolTipTests in tests/test_ui.py.",
    ),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 5): (
        "reason",
        "Window-manager chrome button wiring in src/desktop/wm.c is OS-side; the SDK delivers the portable tooltip control and service API for both Windows apps and Impossible OS.",
    ),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 6): (
        "reason",
        "Legacy OS ctrl_toolbar_add_button wiring is OS-side; SDK controls attach tooltips via im_tooltip_init and im_tooltip_set_text.",
    ),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 7): (
        "reason",
        "OS desktop_init/desktop_shutdown lifecycle hooks are OS-side; SDK apps initialize im_tooltip_service_init and im_tooltip_destroy explicitly.",
    ),
    ("08-graphics-ui-TODO-06-widget-dialogs.md", 7, 8): (
        "test",
        "Delivered by D05 T01 §14 (ui/controls/tooltip.h, ui/controls/tooltip.c, samples/gallery/tooltip.c, reference/cases/tooltip.json, tests/test_control_tooltip.py) passing 14/14 points in tools/check_control.py.",
    ),
}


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


def parse_roadmap_items(roadmap_dir: pathlib.Path) -> list[tuple[str, int, int, str]]:
    """Return list of (filename, section_num, item_idx_1based, item_text)."""
    items: list[tuple[str, int, int, str]] = []
    for p in sorted(roadmap_dir.glob("*.md")):
        txt = p.read_text(encoding="utf-8")
        for part in re.split(r"(?m)^(?=## \d+\.)", txt):
            m = re.match(r"^## (\d+)\.", part)
            if not m:
                continue
            sec = int(m.group(1))
            idx = 0
            for ln in part.splitlines():
                im = re.match(r"^- \[[ x-]\] (.*)$", ln)
                if im:
                    idx += 1
                    items.append((p.name, sec, idx, im.group(1).strip()))
    return items


def item_key(filename: str, sec: int, idx: int, text: str) -> str:
    norm = re.sub(r"\s+", " ", text.strip())
    digest8 = hashlib.sha256(norm.encode("utf-8")).hexdigest()[:8]
    return f"{filename}::S{sec}::{idx}::{digest8}"


def generate_answers_doc(root: pathlib.Path) -> str:
    roadmap_dir = root / "docs" / "os-roadmap"
    items = parse_roadmap_items(roadmap_dir)
    lines: list[str] = [
        "# OS Roadmap Answers and Section Mapping",
        "",
        "Every checklist item in `docs/os-roadmap/` is mapped below by stable item identity (`<file>::S<section>::<index>::<hash8>`) to its owning SDK section in `todo/`, and every item of `08-graphics-ui-TODO-19-fluent-component-library.md` §1, §3, §12, §14 and §22 plus `08-graphics-ui-TODO-05-widget-library-core.md` §7 and §8 and `08-graphics-ui-TODO-06-widget-dialogs.md` §7 carries an explicit answer (`test`, `need`, or `reason`). Verified by `python3 tools/check_roadmap.py`.",
        "",
        "## Detailed Answers (TODO-19 §1, §3, §12, §14, §22 and TODO-05 §7, §8 and TODO-06 §7)",
        "",
    ]

    for fn, sec, idx, text in items:
        if (fn, sec) not in ANSWER_REQUIRED_SECTIONS:
            continue
        disp, note = DETAILED_ANSWERS[(fn, sec, idx)]
        target = ROADMAP_SECTION_MAP[(fn, sec)]
        k = item_key(fn, sec, idx, text)
        lines.append(f"- `{k}` -> `{target}` [{disp}]: {note}")

    lines.extend([
        "",
        "## Complete Item Mapping",
        "",
    ])

    for fn, sec, idx, text in items:
        target = ROADMAP_SECTION_MAP[(fn, sec)]
        k = item_key(fn, sec, idx, text)
        lines.append(f"- `{k}` -> `{target}`")

    lines.append("")
    return "\n".join(lines)


def check_roadmap(root: pathlib.Path) -> list[str]:
    errors: list[str] = []
    roadmap_dir = root / "docs" / "os-roadmap"
    answers_path = root / "docs" / "os-roadmap-answers.md"
    if not roadmap_dir.is_dir():
        return [f"missing {roadmap_dir}"]
    if not answers_path.is_file():
        return [f"missing {answers_path}"]

    valid_refs = load_valid_todo_refs(root)
    if not valid_refs:
        return ["no valid TODO section refs discovered under todo/"]

    roadmap_items = parse_roadmap_items(roadmap_dir)
    expected_keys = {item_key(fn, sec, idx, text): (fn, sec, idx) for fn, sec, idx, text in roadmap_items}

    mapped: dict[str, str] = {}
    answered: dict[str, tuple[str, str, str]] = {}

    ans_re = re.compile(r"^- `([^`]+)` -> `([^`]+)` \[(test|need|reason)\]: (.+)$")
    map_re = re.compile(r"^- `([^`]+)` -> `([^`]+)`$")

    for ln in answers_path.read_text(encoding="utf-8").splitlines():
        am = ans_re.match(ln)
        if am:
            k, ref, disp, note = am.groups()
            if k in answered:
                errors.append(f"duplicate detailed answer for {k}")
            answered[k] = (ref, disp, note.strip())
            continue
        mm = map_re.match(ln)
        if mm:
            k, ref = mm.groups()
            if k in mapped:
                errors.append(f"duplicate mapping for {k}")
            mapped[k] = ref

    missing_map = sorted(set(expected_keys.keys()) - set(mapped.keys()))
    extra_map = sorted(set(mapped.keys()) - set(expected_keys.keys()))
    if missing_map:
        errors.append(f"unmapped os-roadmap items ({len(missing_map)}): {missing_map[:10]}")
    if extra_map:
        errors.append(f"extra or stale mappings not in os-roadmap ({len(extra_map)}): {extra_map[:10]}")

    for k, ref in sorted(mapped.items()):
        if ref not in valid_refs:
            errors.append(f"mapping {k}: unknown TODO section ref {ref!r}")

    path_re = re.compile(r"\b(?:tests|tools|ui|docs|src)/[A-Za-z0-9_./-]+\b")
    ref_re = re.compile(r"D\d{2} T\d{2} §\d+")

    required_keys: set[str] = set()
    for k, (fn, sec, idx) in sorted(expected_keys.items()):
        exp_section = ROADMAP_SECTION_MAP.get((fn, sec))
        if exp_section is not None and k in mapped and mapped[k] != exp_section:
            errors.append(f"mapping {k}: mapped to {mapped[k]!r}, expected {exp_section!r}")
        if (fn, sec) in ANSWER_REQUIRED_SECTIONS:
            required_keys.add(k)
            if k not in answered:
                errors.append(f"missing detailed answer for required item {k}")
            else:
                ref, disp, note = answered[k]
                if not note or len(note) < 20:
                    errors.append(f"blank or trivial answer note for {k}")
                if ref not in valid_refs:
                    errors.append(f"answer {k}: unknown TODO section ref {ref!r}")
                if k in mapped and ref != mapped[k]:
                    errors.append(f"answer {k}: section {ref!r} disagrees with mapping {mapped[k]!r}")
                exp_ans = DETAILED_ANSWERS.get((fn, sec, idx))
                if exp_ans is not None:
                    exp_disp, exp_note = exp_ans
                    if disp != exp_disp or note != exp_note:
                        errors.append(
                            f"answer {k}: drifted or swapped answer (got [{disp}] {note!r}; expected [{exp_disp}] {exp_note!r})"
                        )
                if disp == "test":
                    cited = path_re.findall(note)
                    if not cited or not any((root / cp).exists() for cp in cited):
                        errors.append(f"answer {k} [test]: must reference an existing repository path (got {note!r})")
                elif disp == "need":
                    cited_refs = ref_re.findall(note)
                    if not cited_refs or not all(cr in valid_refs for cr in cited_refs):
                        errors.append(f"answer {k} [need]: must reference a valid TODO section ref (got {note!r})")

    surplus_answers = sorted(set(answered.keys()) - required_keys)
    if surplus_answers:
        errors.append(f"surplus detailed answers not in required sections: {surplus_answers[:10]}")

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Generate or verify docs/os-roadmap-answers.md.")
    parser.add_argument("--root", type=pathlib.Path, default=ROOT, help="Repository root")
    parser.add_argument("--generate", action="store_true", help="Write docs/os-roadmap-answers.md")
    args = parser.parse_args(argv)

    if args.generate:
        out = generate_answers_doc(args.root)
        (args.root / "docs" / "os-roadmap-answers.md").write_text(out, encoding="utf-8")

    errs = check_roadmap(args.root)
    if errs:
        for e in errs:
            print(f"FAIL: {e}", file=sys.stderr)
        return 1

    items = parse_roadmap_items(args.root / "docs" / "os-roadmap")
    req_count = sum(1 for fn, sec, _, _ in items if (fn, sec) in ANSWER_REQUIRED_SECTIONS)
    print(f"roadmap ok: {len(items)} items mapped, {req_count} required items answered")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
