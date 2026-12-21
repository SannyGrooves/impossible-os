"""Live WinUI ContentDialog layout, modal providers, focus and completion checks."""
import struct

from menu_window import check_rect, walk

STATES = (
    "DialogHidden DialogShowing DialogShowingWithoutSmokeLayer DefaultDialogSizing FullDialogSizing "
    "AllVisible NoneVisible PrimaryVisible SecondaryVisible CloseVisible PrimaryAndSecondaryVisible "
    "PrimaryAndCloseVisible SecondaryAndCloseVisible NoDefaultButton PrimaryAsDefaultButton "
    "SecondaryAsDefaultButton CloseAsDefaultButton NoBorder AccentColorBorder"
).split()
SCRIPTS = "enter secondary escape tab reverse disabled arrows cancel".split()
EVENTS = (
    "opened primary secondary close closing-None closing-Primary closing-Secondary "
    "closed-None closed-Primary closed-Secondary click-cancel closing-cancel focus-opener "
    "focus-dialog focus-PrimaryButton focus-SecondaryButton focus-CloseButton result-None result-Primary result-Secondary invoke-disabled"
).split()


def state_matrix(specs):
    rows = [r for r in specs.values() if not r.get("script")]
    scripts = [r for r in specs.values() if r.get("script")]
    if sorted(r["state"] for r in rows) != sorted(STATES):
        raise AssertionError("Expected one dialog case per template state")
    if sorted(r["id"] for r in scripts) != sorted("dialog-keys-" + key for key in SCRIPTS):
        raise AssertionError("Missing or duplicate dialog script")
    for row in rows:
        for theme in ("Light", "Dark", "Contrast"):
            for pct in (100, 150, 200, 300):
                yield {**row, "id": f'{row["id"]}-{theme}-{pct}', "theme": theme, "scale": pct/100}
    yield from scripts


def check_trace(data, expected, *, disabled=False):
    if not data or len(data) % 4:
        raise AssertionError("Invalid dialog event stream")
    trace = []
    for (code,) in struct.iter_unpack("<i", data):
        if not 1 <= code <= len(EVENTS):
            raise AssertionError(f"Unknown dialog event {code}")
        trace.append(EVENTS[code-1])
    if trace.count("invoke-disabled") != int(disabled):
        raise AssertionError(f"Wrong disabled invocation count in {trace}")
    if trace != expected:
        raise AssertionError(f"SDK {trace}, WinUI {expected}")


def check_dialog_dump(spec, data, record):
    cid = spec["id"]
    if spec["state"] == "DialogHidden":
        if record["showing"] != "DialogHidden":
            raise AssertionError(f"{cid} unexpected showing state {record['showing']}")
        if data or record["automation"] is not None:
            raise AssertionError(f"{cid} exposes a closed dialog")
        return
    if len(data) < 376:
        raise AssertionError(f"{cid} truncated peer data")
    name = data[:256].split(b"\0", 1)[0].decode()
    boxes = list(struct.iter_unpack("<4i", data[256:368]))
    enabled, = struct.unpack_from("<I", data, 368)
    names = data[372:].split(b"\0", 4)
    if len(names) != 5:
        raise AssertionError(f"{cid} truncated SDK action names")
    expected = "DialogShowingWithoutSmokeLayer" if spec["state"] == "DialogShowingWithoutSmokeLayer" else "DialogShowing"
    if names[3].decode() != expected or record["showing"] != expected:
        raise AssertionError(f"{cid} showing state SDK {names[3]!r}, WinUI {record['showing']}")
    peer = record["automation"]
    if not record["modal"] or peer["ControlType"] != "Window" or not peer["IsEnabled"] or peer["Name"] != name:
        raise AssertionError(f"{cid} expected modal Window {name!r}, got {peer}")
    parts = {n["Name"]: n for n in walk(record["layout"]) if n["Name"] and n["Visibility"] == "Visible"}
    buttons = [child for child in walk(peer) if child["ControlType"] == "Button"]
    if len(buttons) != sum(rect[2] > 0 for rect in boxes[4:]):
        raise AssertionError(f"{cid} incorrect visible actions {buttons}")
    for i, part in enumerate(("BackgroundElement", "Title", "Content", "CommandSpace",
                              "PrimaryButton", "SecondaryButton", "CloseButton")):
        if i >= 4:
            label = names[i-4].decode()
            if label != spec["properties"].get(part + "Text", "") or bool(label) != bool(boxes[i][2]):
                raise AssertionError(f"{cid} SDK action {part} has unexpected name {label!r} or visibility")
        if not boxes[i][2]:
            if part in parts and parts[part]["Rect"]["Width"] > 0:
                raise AssertionError(f"{cid} WinUI exposes {part}")
            continue
        check_rect(f"{cid} {part}", boxes[i], parts[part]["Rect"])
        if i >= 4:
            matches = [b for b in buttons if b["Name"] == label]
            if (len(matches) != 1 or "Invoke" not in matches[0]["Patterns"] or
                    matches[0]["IsEnabled"] != bool(enabled & (1 << (i-4)))):
                raise AssertionError(f"{cid} action {label} differs: {matches}")
            inline = [n for n in walk(record["inlinePeers"]) if n["ControlType"] == "Button" and n["Name"] == label]
            if len(inline) != 1:
                raise AssertionError(f"{cid} missing in-place provider for {label}")
            check_rect(f"{cid} {label} provider", boxes[i], inline[0]["Rect"])
    check_trace(names[4], record["script_log"], disabled=not spec["properties"].get("IsSecondaryButtonEnabled", True))
