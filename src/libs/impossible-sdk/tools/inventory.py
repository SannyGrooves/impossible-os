#!/usr/bin/env python3
"""Pin, copy, and verify the Windows 11 control inventory from Impossible OS.

Copies control records, classic control records, dialog records, window chrome
records, controls.md, and tokens.json from the pinned Impossible OS Git commit
into docs/inventory/, extracts states/metrics/motions deterministically, records
SHA-256 digests and source-qualified record mappings for all 855 records in
inventory.json, and verifies byte-for-byte integrity, independent source
provenance, derived data, and count agreement completely offline in CI.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_PIN_COMMIT = "84f797e6da96725effa4b79d5d2a0a795f37ae54"
SOURCE_REPO = "rizonesoft/impossible-os"

PINNED_SOURCES: dict[str, str] = {
    "docs/inventory/controls.md": "docs/design/controls.md",
    "docs/inventory/tokens.json": "docs/design/tokens.json",
    "docs/inventory/controls/baseline.json": "docs/design/inventory/controls/baseline.json",
    "docs/inventory/classic-controls/baseline.json": "docs/design/inventory/classic-controls/baseline.json",
    "docs/inventory/dialogs/common.json": "docs/design/inventory/dialogs/common.json",
    "docs/inventory/window/chrome.json": "docs/design/inventory/window/chrome.json",
}

# Independent provenance anchor for commit 84f797e6da96725effa4b79d5d2a0a795f37ae54:
# even if inventory.json is regenerated after an accidental edit to docs/inventory/*,
# --check rejects any divergence from these pinned upstream Git object digests.
PINNED_SOURCE_DIGESTS: dict[str, str] = {
    "docs/inventory/controls.md": "ecea5e3b4ad8be03a1ba4ed0217d76ea2652276077de475e6ba561780d03a6ac",
    "docs/inventory/tokens.json": "5f98e9c743fad7c3881a67d7b80f917fd5d0d71687f559d7a3c4767197d6fdee",
    "docs/inventory/controls/baseline.json": "f82cab384de189e33706e2a690604edb97aeb1547811f8bf61628b10b3aedeba",
    "docs/inventory/classic-controls/baseline.json": "d2727cc75134457695a26837789fd220cf65fb5ae9a459abe703f5e95929324e",
    "docs/inventory/dialogs/common.json": "0ade4d53f3658a830cc41763785bea8e6b9a7abe63b1f48d8ac72e60d730de4d",
    "docs/inventory/window/chrome.json": "3579733d18ea521dde6e0ffff682d366bcb49af98d4088481c632203dd91abc3",
}

DERIVED_STATES_FILE = "docs/inventory/states-metrics-motions.json"

# Mapping of all 111 WinUI Gallery control baseline records to SDK sections or explicit non-control reasons.
CONTROL_MAP: dict[str, tuple[str | None, str]] = {
    "Acrylic": ("D01 T01 §12", "Acrylic material brush"),
    "AnimatedIcon": ("D05 T02 §3", "Animated icon element"),
    "AnimatedVisualPlayer": ("D05 T02 §4", "Animated visual player"),
    "AnnotatedScrollBar": ("D05 T02 §7", "Annotated scroll bar"),
    "AppBarButton": ("D05 T01 §13", "Command bar button"),
    "AppBarSeparator": ("D05 T01 §13", "Command bar separator"),
    "AppBarToggleButton": ("D05 T01 §13", "Command bar toggle button"),
    "AppNotification": (None, "OS shell notification service; not a standalone SDK control"),
    "AppWindow": ("D07 T01 §1", "Top-level window host service"),
    "AppWindowTitleBar": ("D05 T01 §27", "Title bar control and caption region"),
    "AutoSuggestBox": ("D05 T01 §40", "Auto-suggest and search box"),
    "BadgeNotificationManager": (None, "OS shell taskbar badge service; not a standalone SDK control"),
    "Border": ("D01 T01 §3", "Core layout border element"),
    "BreadcrumbBar": ("D05 T01 §47", "Breadcrumb bar"),
    "Button": ("D01 T01 §7", "Core button control"),
    "CalendarDatePicker": ("D05 T01 §53", "Calendar date picker"),
    "CalendarView": ("D05 T01 §24", "Calendar view"),
    "Canvas": ("D01 T01 §16", "Absolute positioning panel"),
    "CaptureElementPreview": (None, "Camera capture preview service; not a standalone SDK control"),
    "Chart": (None, "Excluded: Charts has only tests in the pinned WinUI commit"),
    "CheckBox": ("D05 T01 §7", "Check box"),
    "Clipboard": ("D07 T01 §7", "Clipboard service"),
    "ColorPicker": ("D05 T01 §25", "Colour picker"),
    "ComboBox": ("D05 T01 §11", "Combo box"),
    "CommandBar": ("D05 T01 §13", "Command bar"),
    "CommandBarFlyout": ("D05 T01 §42", "Command bar flyout"),
    "CompactSizing": ("D01 T01 §14", "Compact density theme resource dictionary"),
    "ConnectedAnimation": ("D01 T01 §15", "Theme and connected transitions"),
    "ContentDialog": ("D05 T01 §15", "Content dialog"),
    "ContentIsland": (None, "WinUI desktop hosting island; SDK owns its own host callback table in D01 T01 §8"),
    "DatePicker": ("D05 T01 §53", "Date picker"),
    "DropDownButton": ("D05 T01 §32", "Drop-down button"),
    "EasingFunction": ("D01 T01 §4", "Animation easing curves"),
    "Expander": ("D05 T01 §19", "Expander"),
    "FlipView": ("D05 T01 §22", "Flip view"),
    "Flyout": ("D05 T01 §3", "Pop-ups and flyouts"),
    "Grid": ("D01 T01 §3", "Core grid layout panel"),
    "GridView": ("D05 T01 §49", "Grid view"),
    "HyperlinkButton": ("D05 T01 §6", "Hyperlink button"),
    "IconElement": ("D05 T02 §2", "Image and icon elements"),
    "Image": ("D05 T02 §2", "Image and icon elements"),
    "ImplicitTransition": ("D01 T01 §15", "Implicit visual transitions"),
    "InfoBadge": ("D05 T01 §44", "Info badge"),
    "InfoBar": ("D05 T01 §16", "Info bar"),
    "InkCanvas": ("D05 T02 §18", "Ink canvas"),
    "ItemsRepeater": ("D05 T01 §20", "Items repeater"),
    "ItemsView": ("D05 T01 §20", "Items view"),
    "JumpList": (None, "OS shell taskbar jump list service; not a standalone SDK control"),
    "LayoutPanel": ("D05 T02 §21", "Layout panel"),
    "Line": ("D01 T01 §13", "Vector path and line geometry"),
    "ListView": ("D01 T01 §7", "Core list view control"),
    "MapControl": (None, "Excluded: service of a map provider"),
    "MediaPlayerElement": ("D05 T01 §28", "Media transport controls and player"),
    "MenuBar": ("D05 T01 §41", "Menu bar"),
    "MenuFlyout": ("D05 T01 §12", "Menu flyout and context menu"),
    "NavigationView": ("D05 T01 §18", "Navigation view"),
    "NumberBox": ("D05 T01 §10", "Number box"),
    "PageTransition": ("D05 T02 §13", "Frame and page navigation transitions"),
    "PagerControl": ("D05 T02 §9", "Pager control"),
    "ParallaxView": ("D05 T02 §8", "Parallax view"),
    "PasswordBox": ("D05 T01 §37", "Password box"),
    "PersonPicture": ("D05 T01 §45", "Person picture"),
    "PipsPager": ("D05 T01 §22", "Pips pager"),
    "Pivot": ("D05 T02 §10", "Pivot"),
    "Popup": ("D05 T01 §3", "Pop-ups and light dismissal"),
    "ProgressBar": ("D05 T01 §35", "Progress bar"),
    "ProgressRing": ("D05 T01 §36", "Progress ring"),
    "PullToRefresh": ("D05 T02 §6", "Pull to refresh"),
    "RadialGradientBrush": ("D01 T01 §13", "Radial gradient brush"),
    "RadioButton": ("D05 T01 §33", "Radio buttons"),
    "RatingControl": ("D05 T01 §26", "Rating control"),
    "RelativePanel": ("D01 T01 §16", "Relative panel layout"),
    "RepeatButton": ("D05 T01 §6", "Repeat button"),
    "RichEditBox": ("D05 T01 §38", "Rich edit box"),
    "RichTextBlock": ("D05 T02 §1", "Rich text block"),
    "ScrollView": ("D05 T01 §2", "Scroll view"),
    "ScrollViewer": ("D05 T01 §2", "Scroll viewer"),
    "SelectorBar": ("D05 T01 §46", "Selector bar"),
    "SemanticZoom": ("D05 T01 §51", "Semantic zoom"),
    "Shape": ("D01 T01 §13", "Vector shapes and paths"),
    "Slider": ("D05 T01 §8", "Slider"),
    "Sound": ("D07 T01 §11", "Audio output service"),
    "SplitButton": ("D05 T01 §32", "Split button"),
    "SplitView": ("D05 T01 §23", "Split view"),
    "StackPanel": ("D01 T01 §3", "Core stack panel"),
    "StandardUICommand": ("D05 T01 §4", "Commands and standard commands"),
    "StoragePickers": ("D05 T03 §4", "Open, save, and folder storage dialogs"),
    "SwipeControl": ("D05 T02 §5", "Swipe control"),
    "SystemBackdropElement": ("D05 T02 §20", "System backdrop element"),
    "SystemBackdrops": ("D01 T01 §12", "Mica and Acrylic system backdrops"),
    "TabView": ("D05 T01 §17", "Tab view"),
    "TableView": ("D05 T02 §14", "Table view columns, rows, groups, editing"),
    "TeachingTip": ("D05 T01 §43", "Teaching tip"),
    "TextBlock": ("D05 T02 §1", "Text block"),
    "TextBox": ("D01 T01 §7", "Core text box control"),
    "ThemeShadow": ("D01 T01 §12", "Theme shadows"),
    "ThemeTransition": ("D01 T01 §15", "Theme transitions"),
    "TimePicker": ("D05 T01 §53", "Time picker"),
    "TitleBar": ("D05 T01 §27", "Title bar"),
    "ToggleButton": ("D05 T01 §6", "Toggle button"),
    "ToggleSplitButton": ("D05 T01 §32", "Toggle split button"),
    "ToggleSwitch": ("D01 T01 §7", "Core toggle switch control"),
    "ToolTip": ("D05 T01 §14", "Tooltips"),
    "TreeView": ("D05 T01 §21", "Tree view"),
    "VariableSizedWrapGrid": ("D01 T01 §16", "Variable sized wrap grid"),
    "Viewbox": ("D01 T01 §16", "Viewbox scaling panel"),
    "WebView2": (None, "Excluded: service of a browser"),
    "Windowing": ("D07 T01 §1", "Top-level window services"),
    "WrapPanel": ("D01 T01 §16", "Wrap panel"),
    "XamlCompInterop": (None, "WinUI composition interop sample; SDK renders via its own portable tree"),
    "XamlUICommand": ("D05 T01 §4", "Commands and data lists"),
}

# Mapping of all 28 comctl32 classic control baseline records.
CLASSIC_CONTROL_MAP: dict[str, tuple[str | None, str]] = {
    "Button": ("D01 T01 §7", "Classic button mapped to Button/CheckBox/RadioButton/GroupBox"),
    "ComboBoxEx32": ("D05 T01 §11", "Extended combo box"),
    "ComboLBox": ("D05 T01 §11", "Combo box drop-down list"),
    "Combobox": ("D05 T01 §11", "Combo box"),
    "DropDown": ("D05 T01 §32", "Drop-down button"),
    "Edit": ("D01 T01 §7", "Single/multi-line text box"),
    "Listbox": ("D05 T02 §12", "List box"),
    "NativeFontCtl": ("D05 T03 §8", "Font dialog helper"),
    "ReBarWindow32": ("D05 T01 §29", "Classic rebar band host"),
    "ScrollBar": ("D05 T01 §31", "Scroll bars"),
    "Static": ("D05 T02 §1", "Static text and image element"),
    "SysAnimate32": ("D05 T02 §4", "Classic animation control"),
    "SysDateTimePick32": ("D05 T01 §53", "Date and time picker"),
    "SysHeader32": ("D05 T01 §50", "List view column header"),
    "SysIPAddress32": ("D05 T01 §29", "Classic IP address control"),
    "SysLink": ("D05 T01 §6", "Hyperlink control"),
    "SysListView32": ("D05 T01 §50", "List view with columns and groups"),
    "SysMonthCal32": ("D05 T01 §24", "Calendar view"),
    "SysPager": ("D05 T01 §29", "Classic pager control"),
    "SysTabControl32": ("D05 T01 §17", "Tab view"),
    "SysTreeView32": ("D05 T01 §21", "Tree view"),
    "ToolbarWindow32": ("D05 T01 §13", "Tool bar and command bar"),
    "msctls_hotkey32": ("D05 T01 §29", "Classic hotkey control"),
    "msctls_progress32": ("D05 T01 §35", "Progress bar"),
    "msctls_statusbar32": ("D05 T01 §54", "Status bar"),
    "msctls_trackbar32": ("D05 T01 §8", "Slider"),
    "msctls_updown32": ("D05 T01 §10", "Number box / up-down"),
    "tooltips_class32": ("D05 T01 §14", "Tooltips"),
}

# Mapping of all 31 top-level dialog records in dialogs/common.json.
DIALOG_MAP: dict[str, tuple[str | None, str]] = {
    "win11.dialogs.message-box-ok": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-ok-cancel": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-yes-no": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-yes-no-cancel": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-retry-cancel": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-abort-retry-ignore": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-cancel-try-continue": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-icon-error": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-icon-question": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-icon-warning": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-icon-information": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-default-second": ("D05 T03 §1", "Message box"),
    "win11.dialogs.message-box-long-text": ("D05 T03 §1", "Message box"),
    "win11.dialogs.open": ("D05 T03 §4", "Open file dialog"),
    "win11.dialogs.open-several": ("D05 T03 §4", "Open file dialog (multi-select)"),
    "win11.dialogs.save-as": ("D05 T03 §5", "Save file dialog"),
    "win11.dialogs.save-as-encoding": ("D05 T03 §5", "Save file dialog with custom control"),
    "win11.dialogs.confirm-save-as": ("D05 T03 §5", "Save file overwrite confirmation"),
    "win11.dialogs.select-folder": ("D05 T03 §6", "Folder dialog"),
    "win11.dialogs.browse-for-folder": ("D05 T03 §6", "Classic folder dialog"),
    "win11.dialogs.color": ("D05 T03 §7", "Colour dialog"),
    "win11.dialogs.color-custom": ("D05 T03 §7", "Colour dialog with custom colours"),
    "win11.dialogs.font": ("D05 T03 §8", "Font dialog"),
    "win11.dialogs.find": ("D05 T03 §2", "Text input / find dialog"),
    "win11.dialogs.replace": ("D05 T03 §2", "Text input / replace dialog"),
    "win11.dialogs.page-setup": ("D07 T02 §1", "Printing and page setup"),
    "win11.dialogs.print": ("D07 T02 §1", "Printing dialog"),
    "win11.dialogs.task-dialog": ("D05 T01 §15", "Task / content dialog"),
    "win11.dialogs.credential": (None, "OS security credential prompt; owned by OS session"),
    "win11.dialogs.about": ("D05 T01 §15", "Standard about content dialog"),
    "win11.dialogs.not-responding": (None, "OS window-manager hang prompt; owned by OS shell"),
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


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


def read_jsonl(path: pathlib.Path) -> list[dict]:
    records: list[dict] = []
    for idx, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip():
            continue
        obj = json.loads(line)
        if not isinstance(obj, dict):
            raise ValueError(f"{path}:{idx}: expected JSON object")
        records.append(obj)
    return records


def build_states_metrics_motions(tokens_bytes: bytes, chrome_bytes: bytes, dialogs_bytes: bytes) -> bytes:
    tokens = json.loads(tokens_bytes.decode("utf-8"))
    chrome_records = [json.loads(ln) for ln in chrome_bytes.decode("utf-8").splitlines() if ln.strip()]
    dialog_records = [json.loads(ln) for ln in dialogs_bytes.decode("utf-8").splitlines() if ln.strip()]
    chrome_states = sorted({r["id"] for r in chrome_records if r.get("kind") == "state"})
    dialog_kinds: dict[str, int] = {}
    for r in dialog_records:
        k = r.get("kind", "unknown")
        dialog_kinds[k] = dialog_kinds.get(k, 0) + 1
    chrome_kinds: dict[str, int] = {}
    for r in chrome_records:
        k = r.get("kind", "unknown")
        chrome_kinds[k] = chrome_kinds.get(k, 0) + 1
    out = {
        "metrics": {
            "size": tokens.get("size", {}),
            "radius": tokens.get("radius", {}),
            "spacing": tokens.get("spacing", {}),
            "elevation": tokens.get("elevation", {}),
            "type": tokens.get("type", {}),
        },
        "motions": tokens.get("motion", {}),
        "states": {
            "common_control_states": ["Normal", "PointerOver", "Pressed", "Disabled", "Focused"],
            "window_chrome_states": chrome_states,
        },
        "record_kind_counts": {
            "dialogs_common": dict(sorted(dialog_kinds.items())),
            "window_chrome": dict(sorted(chrome_kinds.items())),
        },
    }
    return (json.dumps(out, indent=2, sort_keys=True) + "\n").encode("utf-8")


def git_show_bytes(os_root: pathlib.Path, commit: str, relpath: str) -> bytes:
    proc = subprocess.run(
        ["git", "-C", str(os_root), "show", f"{commit}:{relpath}"],
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"git show {commit}:{relpath} failed in {os_root}: {proc.stderr.decode('utf-8', 'replace').strip()}"
        )
    return proc.stdout


def extract_source_records(root: pathlib.Path) -> tuple[dict[str, dict], dict[str, int]]:
    """Extract all 855 source-qualified records across the four inventory JSONL files."""
    ctrl_all = read_jsonl(root / "docs/inventory/controls/baseline.json")
    classic_all = read_jsonl(root / "docs/inventory/classic-controls/baseline.json")
    dialog_rows = read_jsonl(root / "docs/inventory/dialogs/common.json")
    chrome_rows = read_jsonl(root / "docs/inventory/window/chrome.json")

    if not ctrl_all or ctrl_all[0].get("baseline") != "controls":
        raise ValueError("controls/baseline.json missing baseline header")
    if not classic_all or classic_all[0].get("baseline") != "classic-controls":
        raise ValueError("classic-controls/baseline.json missing baseline header")

    ctrl_rows = ctrl_all[1:]
    classic_rows = classic_all[1:]

    records: dict[str, dict] = {}
    counts = {
        "controls_records": len(ctrl_rows),
        "classic_controls_records": len(classic_rows),
        "dialogs_records": len(dialog_rows),
        "window_chrome_records": len(chrome_rows),
        "total_records": len(ctrl_rows) + len(classic_rows) + len(dialog_rows) + len(chrome_rows),
    }

    def add(qid: str, entry: dict) -> None:
        if qid in records:
            raise ValueError(f"duplicate qualified record id: {qid}")
        records[qid] = entry

    for r in ctrl_rows:
        rid = r["id"]
        sec, reason = CONTROL_MAP[rid]
        add(
            f"controls:{rid}",
            {
                "source": "docs/inventory/controls/baseline.json",
                "bare_id": rid,
                "is_control": sec is not None,
                "section": sec,
                "reason": reason,
            },
        )

    for r in classic_rows:
        rid = r["id"]
        sec, reason = CLASSIC_CONTROL_MAP[rid]
        add(
            f"classic-controls:{rid}",
            {
                "source": "docs/inventory/classic-controls/baseline.json",
                "bare_id": rid,
                "is_control": sec is not None,
                "section": sec,
                "reason": reason,
            },
        )

    # Index dialog root -> section so child controls inherit their parent dialog's section cleanly.
    dialog_by_id = {r["id"]: r for r in dialog_rows}
    for r in dialog_rows:
        rid = r["id"]
        kind = r.get("kind", "")
        if kind == "dialog":
            sec, reason = DIALOG_MAP[rid]
            add(
                f"dialogs:{rid}",
                {
                    "source": "docs/inventory/dialogs/common.json",
                    "bare_id": rid,
                    "is_control": sec is not None,
                    "section": sec,
                    "reason": reason,
                },
            )
        else:
            # Walk up parent chain to owning dialog.
            cur = r
            root_id = rid
            seen: set[str] = set()
            while cur.get("parent") and cur["parent"] in dialog_by_id and cur["parent"] not in seen:
                seen.add(cur["parent"])
                cur = dialog_by_id[cur["parent"]]
                root_id = cur["id"]
            if root_id in DIALOG_MAP:
                sec, parent_reason = DIALOG_MAP[root_id]
                is_ctl = sec is not None and kind == "control"
                reason = f"Child {kind} of {root_id} ({parent_reason})"
            else:
                sec = None
                is_ctl = False
                reason = f"Dialog inventory {kind} record without standalone control"
            add(
                f"dialogs:{rid}",
                {
                    "source": "docs/inventory/dialogs/common.json",
                    "bare_id": rid,
                    "is_control": is_ctl,
                    "section": sec,
                    "reason": reason,
                },
            )

    for r in chrome_rows:
        rid = r["id"]
        kind = r.get("kind", "")
        if kind == "control":
            sec: str | None = "D05 T01 §27"
            is_ctl = True
            reason = "Window chrome caption/title-bar control"
        elif kind in {"menu", "menuItem"}:
            sec = "D05 T01 §12"
            is_ctl = True
            reason = f"Window system menu {kind}"
        else:
            sec = None
            is_ctl = False
            reason = f"Window chrome {kind} record (non-control)"
        add(
            f"window:{rid}",
            {
                "source": "docs/inventory/window/chrome.json",
                "bare_id": rid,
                "is_control": is_ctl,
                "section": sec,
                "reason": reason,
            },
        )

    counts["mapped_with_section"] = sum(1 for v in records.values() if v["section"] is not None)
    counts["without_section"] = sum(1 for v in records.values() if v["section"] is None)
    counts["control_records"] = sum(1 for v in records.values() if v["is_control"])
    counts["non_control_records"] = sum(1 for v in records.values() if not v["is_control"])
    return dict(sorted(records.items())), counts


def build_inventory_manifest(root: pathlib.Path, commit: str) -> dict:
    files_meta: dict[str, dict] = {}
    for dest_rel, src_rel in PINNED_SOURCES.items():
        data = (root / dest_rel).read_bytes()
        files_meta[dest_rel] = {
            "source": src_rel,
            "sha256": sha256_bytes(data),
            "bytes": len(data),
        }
    derived_data = (root / DERIVED_STATES_FILE).read_bytes()
    files_meta[DERIVED_STATES_FILE] = {
        "source": "derived:tokens.json,window/chrome.json,dialogs/common.json",
        "sha256": sha256_bytes(derived_data),
        "bytes": len(derived_data),
    }

    records, counts = extract_source_records(root)
    return {
        "schema_version": 2,
        "source_repo": SOURCE_REPO,
        "commit": commit,
        "files": files_meta,
        "counts": counts,
        "records": records,
    }


def recover_inventory(root: pathlib.Path) -> bool:
    """Restore any interrupted inventory publication recorded in .im_inventory_journal.json.

    Continues restoring every independently recoverable destination even if one destination is
    temporarily locked, preserving any still-unrestored entries in the journal and re-raising
    the first OSError so a subsequent recovery pass can finish cleanly.
    """
    import shutil

    journal_path = root / ".im_inventory_journal.json"
    if not journal_path.is_file():
        return False
    journal = json.loads(journal_path.read_text(encoding="utf-8"))
    backup_dir = root / journal["backup_dir"]
    published = set(journal.get("published", []))
    remaining: list[list] = []
    first_err: Exception | None = None
    for rel, existed in reversed(journal.get("targets", [])):
        if published and rel not in published:
            continue
        dst = root / rel
        bak = backup_dir / rel
        try:
            if existed and bak.is_file():
                dst.parent.mkdir(parents=True, exist_ok=True)
                os.replace(bak, dst)
            elif not existed:
                dst.unlink(missing_ok=True)
        except OSError as exc:
            if first_err is None:
                first_err = exc
            remaining.append([rel, existed])
    if remaining:
        remaining.reverse()
        journal["targets"] = remaining
        journal["published"] = [r[0] for r in remaining]
        tmp_j = root / ".im_inventory_journal.json.tmp"
        tmp_j.write_text(json.dumps(journal, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp_j, journal_path)
        assert first_err is not None
        raise first_err
    shutil.rmtree(backup_dir, ignore_errors=True)
    journal_path.unlink(missing_ok=True)
    return True


def sync_inventory(root: pathlib.Path, os_root: pathlib.Path, commit: str) -> None:
    """Refresh pinned inventory files atomically via a validated staging directory and on-disk backup journal.

    If fetching any source blob, deriving states-metrics-motions.json, validating the staged
    snapshot, or committing files fails (or is interrupted mid-commit), recover_inventory restores
    every published destination from the on-disk backup directory via os.replace.
    """
    import shutil
    import tempfile

    recover_inventory(root)
    stage_dir = pathlib.Path(tempfile.mkdtemp(prefix=".im_inventory_stage_", dir=str(root)))
    backup_dir = pathlib.Path(tempfile.mkdtemp(prefix=".im_inventory_backup_", dir=str(root)))
    journal_path = root / ".im_inventory_journal.json"
    try:
        blobs: dict[str, bytes] = {}
        for dest_rel, src_rel in PINNED_SOURCES.items():
            data = git_show_bytes(os_root, commit, src_rel)
            dest_path = stage_dir / dest_rel
            dest_path.parent.mkdir(parents=True, exist_ok=True)
            dest_path.write_bytes(data)
            blobs[dest_rel] = data

        derived = build_states_metrics_motions(
            blobs["docs/inventory/tokens.json"],
            blobs["docs/inventory/window/chrome.json"],
            blobs["docs/inventory/dialogs/common.json"],
        )
        derived_path = stage_dir / DERIVED_STATES_FILE
        derived_path.parent.mkdir(parents=True, exist_ok=True)
        derived_path.write_bytes(derived)

        manifest = build_inventory_manifest(stage_dir, commit)
        manifest_bytes = (json.dumps(manifest, indent=2, sort_keys=False) + "\n").encode("utf-8")
        (stage_dir / "inventory.json").write_bytes(manifest_bytes)

        # Validate staged snapshot against the repository's authoritative todo/ headings.
        stage_errors = check_inventory(stage_dir, todo_root=root)
        if stage_errors:
            raise RuntimeError("staged inventory failed validation: " + "; ".join(stage_errors[:5]))

        rel_targets = list(PINNED_SOURCES.keys()) + [DERIVED_STATES_FILE, "inventory.json"]
        journal_entries: list[list] = []
        for rel in rel_targets:
            dst = root / rel
            existed = dst.is_file()
            if existed:
                bak = backup_dir / rel
                bak.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(dst, bak)
            journal_entries.append([rel, existed])
        published: list[str] = []

        def _write_journal() -> None:
            jt = root / ".im_inventory_journal.json.tmp"
            jt.write_text(
                json.dumps(
                    {"backup_dir": backup_dir.name, "targets": journal_entries, "published": published},
                    indent=2,
                )
                + "\n",
                encoding="utf-8",
            )
            os.replace(jt, journal_path)

        _write_journal()
        try:
            for rel in rel_targets:
                dst = root / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                published.append(rel)
                _write_journal()
                os.replace(stage_dir / rel, dst)
        except BaseException:
            try:
                recover_inventory(root)
            except OSError as rb_err:
                sys.stderr.write(f"inventory rollback deferred (journal preserved): {rb_err}\n")
            raise
        journal_path.unlink(missing_ok=True)
    finally:
        shutil.rmtree(stage_dir, ignore_errors=True)
        if not journal_path.is_file():
            shutil.rmtree(backup_dir, ignore_errors=True)


def check_inventory(root: pathlib.Path, todo_root: pathlib.Path | None = None) -> list[str]:
    errors: list[str] = []
    inv_path = root / "inventory.json"
    if not inv_path.is_file():
        return [f"missing {inv_path}"]
    manifest = json.loads(inv_path.read_text(encoding="utf-8"))
    if manifest.get("commit") != DEFAULT_PIN_COMMIT:
        errors.append(f"inventory.json commit {manifest.get('commit')!r} != pinned {DEFAULT_PIN_COMMIT!r}")

    files_meta = manifest.get("files", {})
    expected_files = set(PINNED_SOURCES.keys()) | {DERIVED_STATES_FILE}
    if set(files_meta.keys()) != expected_files:
        errors.append(
            f"inventory.json files mismatch: missing={sorted(expected_files - set(files_meta.keys()))}, "
            f"extra={sorted(set(files_meta.keys()) - expected_files)}"
        )

    for rel, meta in sorted(files_meta.items()):
        p = root / rel
        if not p.is_file():
            errors.append(f"missing pinned inventory file: {rel}")
            continue
        raw = p.read_bytes()
        if len(raw) != meta.get("bytes"):
            errors.append(f"byte length mismatch for {rel}: got {len(raw)}, expected {meta.get('bytes')}")
        digest = sha256_bytes(raw)
        if digest != meta.get("sha256"):
            errors.append(f"sha256 mismatch for {rel}: got {digest}, expected {meta.get('sha256')}")
        if rel in PINNED_SOURCE_DIGESTS and digest != PINNED_SOURCE_DIGESTS[rel]:
            errors.append(
                f"provenance sha256 mismatch for {rel}: got {digest}, pinned commit digest is {PINNED_SOURCE_DIGESTS[rel]}"
            )

    if errors:
        return errors

    # Verify derived states/metrics/motions deterministically from the pinned source files.
    expected_derived = build_states_metrics_motions(
        (root / "docs/inventory/tokens.json").read_bytes(),
        (root / "docs/inventory/window/chrome.json").read_bytes(),
        (root / "docs/inventory/dialogs/common.json").read_bytes(),
    )
    actual_derived = (root / DERIVED_STATES_FILE).read_bytes()
    if actual_derived != expected_derived:
        errors.append(f"derived file {DERIVED_STATES_FILE} drifted from pinned sources")

    # Authoritative TODO section refs from actual todo/*/*.md files.
    valid_refs = load_valid_todo_refs(todo_root or root)
    if not valid_refs:
        errors.append("no valid TODO section refs discovered under todo/")
        return errors

    try:
        expected_records, expected_counts = extract_source_records(root)
    except Exception as exc:
        return [f"failed to parse pinned inventory records: {exc}"]

    actual_records = manifest.get("records", {})
    if not isinstance(actual_records, dict):
        return ["inventory.json records must be an object"]

    expected_keys = set(expected_records.keys())
    actual_keys = set(actual_records.keys())
    missing = sorted(expected_keys - actual_keys)
    extra = sorted(actual_keys - expected_keys)
    if missing:
        errors.append(f"missing qualified inventory records ({len(missing)}): {missing[:10]}")
    if extra:
        errors.append(f"extra inventory records not in pinned files ({len(extra)}): {extra[:10]}")

    for qid, entry in sorted(actual_records.items()):
        if not isinstance(entry, dict):
            errors.append(f"{qid}: expected object")
            continue
        sec = entry.get("section")
        reason = entry.get("reason", "")
        if not isinstance(reason, str) or not reason.strip():
            errors.append(f"{qid}: missing reason")
        if sec is not None and sec not in valid_refs:
            errors.append(f"{qid}: unknown TODO section ref {sec!r}")
        if qid in expected_records:
            exp = expected_records[qid]
            if entry != exp:
                errors.append(
                    f"{qid}: record mismatch (got section={entry.get('section')!r}, is_control={entry.get('is_control')!r}; "
                    f"expected section={exp['section']!r}, is_control={exp['is_control']!r})"
                )

    # Recount directly from actual_records so manifest counts cannot disagree with manifest records.
    actual_counts = {
        "controls_records": sum(1 for k in actual_records if k.startswith("controls:")),
        "classic_controls_records": sum(1 for k in actual_records if k.startswith("classic-controls:")),
        "dialogs_records": sum(1 for k in actual_records if k.startswith("dialogs:")),
        "window_chrome_records": sum(1 for k in actual_records if k.startswith("window:")),
        "total_records": len(actual_records),
        "mapped_with_section": sum(1 for v in actual_records.values() if isinstance(v, dict) and v.get("section") is not None),
        "without_section": sum(1 for v in actual_records.values() if isinstance(v, dict) and v.get("section") is None),
        "control_records": sum(1 for v in actual_records.values() if isinstance(v, dict) and v.get("is_control") is True),
        "non_control_records": sum(1 for v in actual_records.values() if isinstance(v, dict) and v.get("is_control") is False),
    }
    counts = manifest.get("counts", {})
    for k, v in expected_counts.items():
        if counts.get(k) != v or actual_counts.get(k) != v:
            errors.append(
                f"count mismatch for {k}: manifest counts={counts.get(k)}, actual_records={actual_counts.get(k)}, expected={v}"
            )

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Sync or check the pinned Windows 11 control inventory.")
    parser.add_argument("--root", type=pathlib.Path, default=ROOT, help="SDK repository root")
    parser.add_argument("--sync", action="store_true", help="Copy files from --os-root at --commit")
    parser.add_argument("--check", action="store_true", help="Verify byte digests, provenance, record mappings, and counts")
    parser.add_argument("--os-root", type=pathlib.Path, help="Impossible OS repository path (for --sync)")
    parser.add_argument("--commit", default=DEFAULT_PIN_COMMIT, help="Pinned Impossible OS commit SHA")
    args = parser.parse_args(argv)

    if args.sync:
        if not args.os_root:
            parser.error("--sync requires --os-root")
        sync_inventory(args.root, args.os_root, args.commit)
        errs = check_inventory(args.root)
        if errs:
            for e in errs:
                print(f"FAIL: {e}", file=sys.stderr)
            return 1
        print(f"inventory synced and verified at commit {args.commit}")
        return 0

    errs = check_inventory(args.root)
    if errs:
        for e in errs:
            print(f"FAIL: {e}", file=sys.stderr)
        return 1
    manifest = json.loads((args.root / "inventory.json").read_text(encoding="utf-8"))
    c = manifest["counts"]
    print(
        f"inventory ok: {len(manifest['files'])} files, {c['total_records']} records "
        f"({c['controls_records']} controls, {c['classic_controls_records']} classic, "
        f"{c['dialogs_records']} dialogs, {c['window_chrome_records']} window)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
