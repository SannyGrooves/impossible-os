"""Compare the open MenuFlyout presenter with the SDK gallery's rendered level."""
import struct


def state_matrix(specs):
    specs = {k: v for k, v in specs.items() if not v.get("script")}
    common = "Normal PointerOver Pressed Disabled "
    placeholders = "NoPlaceholder CheckPlaceholder IconPlaceholder CheckAndIconPlaceholder "
    padding = "DefaultPadding NarrowPadding "
    hints = "KeyboardAcceleratorTextCollapsed KeyboardAcceleratorTextVisible"
    toggle = common + "Unchecked Checked UncheckedWithIcon CheckedWithIcon " + padding + hints
    required = {
        "MenuFlyoutItem": common + placeholders + padding + hints,
        "ToggleMenuFlyoutItem": toggle,
        "RadioMenuFlyoutItem": toggle,
        "MenuFlyoutSubItem": common + "SubMenuOpened " + placeholders + padding,
        "SplitMenuFlyoutItem": "Normal PrimaryPointerOver PrimaryPressed SecondaryPointerOver SecondaryPressed "
                               "SubMenuOpened Disabled " + placeholders + padding,
    }
    expected = {(control, state, False) for control, names in required.items() for state in names.split()}
    expected.add(("MenuFlyoutItem", "Normal", True))
    actual = {(s["children"][0]["control"], s["state"],
               any(r["control"] == "MenuFlyoutSeparator" for r in s["children"])) for s in specs.values()}
    if actual != expected or len({s["id"] for s in specs.values()}) != len(specs) or len(specs) != len(expected):
        raise AssertionError("menu needs all state groups, radio, split and separator examples")
    for spec in specs.values():
        for theme in ("Light", "Dark", "Contrast"):
            for pct in (100, 150, 200, 300):
                yield {**spec, "id": f'{spec["id"]}-{theme}-{pct}', "theme": theme, "scale": pct/100}


def walk(node):
    yield node
    for child in node["Children"]:
        yield from walk(child)


def check_rect(label, sdk, win):
    for key, value in zip(("X", "Y", "Width", "Height"),
                          (sdk[0], sdk[1], sdk[2]-sdk[0], sdk[3]-sdk[1])):
        if abs(value/65536 - win[key]) > 1:
            raise AssertionError(f"{label}.{key}: SDK {value/65536}, WinUI {win[key]}")


def read_identity(label, data, peer):
    inventory, automation_id, rest = data.split(b"\0", 2)
    if inventory != b"controls:MenuFlyout" or automation_id.decode() != peer["AutomationId"]:
        raise AssertionError(f"{label}: identity {inventory}, {automation_id}, WinUI {peer['AutomationId']}")
    return rest


def check_menu_dump(spec, data, record):
    cid = spec["id"]
    if spec.get("state") == "DefaultPadding" and record.get("touch_requests") != 1:
        raise AssertionError(f"{cid}: missing touch context request")
    w, h, count = struct.unpack_from("<iiI", data)
    data = data[12:]
    root = record["automation"]
    if root["ControlType"] != "Menu":
        raise AssertionError(f"{cid}: unexpected presenter {root}")
    data = read_identity(cid, data, root)
    check_rect(cid, (0, 0, w, h), root["Rect"])
    kinds = {item["control"] for item in spec["children"]}
    rows = [row for row in walk(record["layout"]) if row["Type"] in kinds]
    peers = [peer for peer in walk(root) if peer["ControlType"] in ("MenuItem", "Separator")]
    separators = sum(item["control"] == "MenuFlyoutSeparator" for item in spec["children"])
    if count != len(rows) or count != len(spec["children"]) or count-separators != len(peers):
        raise AssertionError(f"{cid}: SDK {count}, WinUI {len(rows)} rows, {peers}")
    peers = iter(peers)
    for i, (item, row) in enumerate(zip(spec["children"], rows, strict=True)):
        if row["Type"] != item["control"]:
            raise AssertionError(f"{cid}.{i}: wrong item type {row['Type']}")
        if item["control"] == "MenuFlyoutSeparator":
            check_rect(f"{cid}.{i}", struct.unpack_from("<4i", data), row["Rect"])
            data = data[16:]
            continue
        peer = next(peers)
        data = read_identity(f"{cid}.{i}", data, peer)
        toggle, expansion = struct.unpack_from("<ii", data)
        data = data[8:]
        actual = ({-1: None, 0: "Off", 1: "On", 2: "Indeterminate"}[toggle],
                  {-1: None, 0: "Collapsed", 1: "Expanded"}[expansion])
        target = peer.get("ToggleState"), peer.get("ExpandState")
        if actual != target:
            raise AssertionError(f"{cid}.{i}: SDK state {actual}, WinUI {target}")
        values = struct.unpack_from("<36i3I", data)
        boxes = [values[i:i+4] for i in range(0, 36, 4)]
        enabled, focused, mask = values[36:]
        role, name, data = data[156:].split(b"\0", 2)
        label = f"{cid}.{i}"
        check_rect(label, boxes[0], row["Rect"])
        check_rect(label + ".peer", boxes[8], peer["Rect"])
        visible = {node["Name"]: node for node in walk(row) if node["Visibility"] == "Visible"}
        shortcut = visible.get("KeyboardAcceleratorTextBlock")
        if shortcut and shortcut.get("FontFamily") != "Selawik":
            raise AssertionError(f"{label} shortcut font {shortcut.get('FontFamily')!r} differs from the SDK fixture")
        props = {name: node["Rect"] for name, node in visible.items()}
        split = item["control"] == "SplitMenuFlyoutItem"
        parts = [("TextBlock", 5), ("KeyboardAcceleratorTextBlock", 6), ("IconRoot", 4),
                 ("CheckGlyph", 3), ("FlyoutButtonChevron" if split else "SubItemChevron", 7)]
        if split:
            parts.extend([("PrimaryButton", 1), ("SecondaryButton", 2)])
        for key, index in parts:
            box = boxes[index]
            expected = props.get(key)
            shown = expected is not None and expected["Width"] > 0 and expected["Height"] > 0
            if not shown and box == (0, 0, 0, 0):
                continue
            if not shown or box[2] <= box[0] or box[3] <= box[1]:
                raise AssertionError(f"{label}.{key}: SDK {box}, WinUI {expected}")
            check_rect(label + "." + key, box, expected)
        patterns = {0: [], 1: ["Invoke"], 2: ["Toggle"], 16: ["ExpandCollapse"],
                    17: ["ExpandCollapse", "Invoke"]}.get(mask)
        observed = role.decode(), name.decode(), enabled, focused, patterns
        expected = peer["ControlType"], peer["Name"], peer["IsEnabled"], peer["HasKeyboardFocus"], sorted(peer["Patterns"])
        if observed != expected:
            raise AssertionError(f"{label}: SDK {observed}, WinUI {expected}")
    if data:
        raise AssertionError(f"{cid}: unexpected trailing peer data")


def composite_menu(record, raw, width, height, ground):
    """RenderTargetBitmap excludes the compositor's desktop acrylic. Composite its premultiplied layer on the gallery ground."""
    w, h = record["width"], record["height"]
    if not 0 < w <= width or not 0 < h <= height or len(raw) != 4*w*h:
        raise AssertionError("Invalid menu capture dimensions")
    frame = bytearray(ground * (width*height))
    for y in range(h):
        for x in range(w):
            src = 4*(y*w+x)
            dst = 4*(y*width+x)
            inv = 255-raw[src+3]
            for k in range(3):
                frame[dst+k] = min(255, raw[src+k] + (inv*ground[k]+127)//255)
    return bytes(frame)


def check_menu_trace(spec, data, captured):
    """Check ordered focus (-1) and command (-2) events between step snapshots."""
    records = [list(row) for row in struct.iter_unpack("<3i", data)]
    trace = []
    focus, clicks, last = None, 0, 0
    for kind, value, step in records:
        if kind >= 0:
            if [kind, value, step] != [focus, clicks, last]:
                raise AssertionError(f'{spec["id"]}: snapshot disagrees with events {records}')
            trace.append([kind, value, step])
        elif step != len(trace) or kind not in (-1, -2):
            raise AssertionError(f'{spec["id"]}: unexpected event {kind, value, step}')
        elif kind == -1:
            focus = value
        else:
            clicks += 1
            last = value
    for previous, current, step in zip(trace, trace[1:], spec["script"]):
        if previous[0] > 100 and step.get("key") in ("Enter", "Space"):
            if current[1:] != [previous[1]+1, previous[0]]:
                raise AssertionError(f'{spec["id"]}: wrong submenu command {previous} -> {current}')
    if len(trace) != len(spec["script"])+1 or records != captured or trace[-1][0] != 0 or records[-1] != trace[-1]:
        raise AssertionError(f'{spec["id"]}: SDK {records}, WinUI {captured}')
