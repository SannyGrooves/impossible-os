"""Read the SDK gallery's own frame and drive only the window of the child we launched."""
import ctypes as c
from ctypes import wintypes as w
import itertools
from pathlib import Path
import os
import subprocess
import sys
import struct
import time


def state_matrix(specs):
    """Expand the pinned state inputs without duplicating their definitions."""
    rows = [s for s in specs.values() if s.get("state")]
    if len(rows) != 30 or len({s["state"] for s in rows}) != 30:
        raise AssertionError("each of the 30 caption states must have one source case")
    for row in rows:
        for theme in ("Light", "Dark", "Contrast"):
            for pct in (100, 150, 200, 300):
                yield {**row, "theme": theme, "scale": pct / 100,
                       "id": f'{row["id"]}-{theme}-{pct}'}


PARTS = ("BackButton", "PaneToggleButton", "LeftHeaderPresenter", "Icon",
         "TitleText", "SubtitleText", "ContentPresenter", "RightHeaderPresenter")


def check_raster(cid, pixels, width, height):
    """The reference grid has an opaque background throughout its logical frame."""
    if len(pixels) != 4 * width * height or pixels[3::4].count(255) != width * height:
        raise AssertionError(f"{cid}: clipped caption raster at {width}x{height}")


def check_caption_dump(cid, data, case):
    """Compare the eight arranged parts and the peer of the bar that drew the frame."""
    coords = struct.unpack_from("<36i", data)
    enabled, focused, patterns = struct.unpack_from("<3I", data, 144)
    inventory, role, aid, name, tail = data[156:].split(b"\0", 4)
    inventory, role, aid, name = (v.decode() for v in (inventory, role, aid, name))
    peer = case.get("idle_automation", case["automation"])
    if inventory != "controls:TitleBar" or patterns or peer["Patterns"]:
        raise AssertionError(f"{cid}: unexpected caption identity or patterns {inventory}, {patterns}, {peer['Patterns']}")
    observed = role, name, aid, enabled, focused
    expected = tuple(peer[key] for key in ("ControlType", "Name", "AutomationId", "IsEnabled", "HasKeyboardFocus"))
    if observed != expected:
        raise AssertionError(f"{cid}: caption peer {observed} differs from WinUI {expected}")

    def walk(node):
        yield node
        for child in node["Children"]:
            yield from walk(child)

    # Preorder plus each node's arity uniquely encodes the ordered tree.
    # Compare every peer, including the descendants of interactive controls.
    count, = struct.unpack_from("<I", tail)
    tail = tail[4:]
    if count != len(peer["Children"]):
        raise AssertionError(f"{cid}: SDK has {count} direct children, WinUI {peer['Children']}")
    children = iter(walk(peer))
    next(children)  # The root is checked above.
    localized = {"PART_BackButton": "Go back", "PART_PaneToggleButton": "Toggle navigation"}
    for i, child in enumerate(children):
        left, top, right, bottom, enabled, focused, mask = struct.unpack_from("<4i3I", tail)
        kind, aid, label, tail = tail[28:].split(b"\0", 3)
        kind, aid, label = (v.decode() for v in (kind, aid, label))
        arity, = struct.unpack_from("<I", tail)
        tail = tail[4:]
        if arity != len(child["Children"]):
            raise AssertionError(f"{cid}: peer {i} has {arity} direct children, WinUI {child}")
        patterns = {0: [], 1: ["Invoke"], 1 << 7: ["Scroll"], 1 << 19: ["Text"], 4 | (1 << 19): ["Text", "Value"]}.get(mask)
        observed = kind, aid, label, enabled, focused, patterns
        # Built-in buttons have localized Windows names and independent SDK wording.
        # Require both and identify their functions by the template part IDs.
        expected_label = child["Name"]
        if child["AutomationId"] in localized and expected_label:
            expected_label = localized[child["AutomationId"]]
        expected = (child["ControlType"], child["AutomationId"], expected_label,
                    child["IsEnabled"], child["HasKeyboardFocus"], sorted(child["Patterns"]))
        if observed != expected:
            raise AssertionError(f"{cid}: child {i} SDK {observed}, WinUI {child}")
        for key, value in zip(("X", "Y", "Width", "Height"), (left, top, right-left, bottom-top)):
            if abs(value/65536 - child["Rect"][key]) > 1:
                raise AssertionError(f"{cid}: child {i} {key} SDK {value/65536}, WinUI {child}")
    if tail:
        raise AssertionError(f"{cid}: extra bytes after automation tree")

    parts = {n["Name"]: n for n in walk(case["layout"]) if n["Name"]}
    for i, part in enumerate((*PARTS, "peer")):
        node = peer if part == "peer" else parts.get("PART_" + part)
        l, t, r, b = (v / 65536 for v in coords[4*i:4*i+4])
        visible = bool(node and node.get("Visibility") != "Collapsed" and node["Rect"]["Width"] > 0 and
                       node["Rect"]["Height"] > 0)
        if visible != (r > l and b > t):
            raise AssertionError(f"{cid}.{part}: visibility differs, SDK {(l,t,r,b)}, WinUI {visible}")
        if visible:
            for axis, value in zip(("X", "Y", "Width", "Height"), (l, t, r-l, b-t)):
                target = node["Rect"][axis]
                if abs(value - target) > 1:
                    raise AssertionError(f"{cid}.{part}.{axis}: SDK {value}, WinUI {target}")


class TitleBarInfo(c.Structure):
    _fields_ = [("size", w.DWORD), ("rect", w.RECT), ("state", w.DWORD * 6), ("buttons", w.RECT * 6)]


class ThreadInfo(c.Structure):
    _fields_ = [("size", w.DWORD), ("flags", w.DWORD)] + [
        (field, w.HWND) for field in ("active", "focus", "capture", "menu", "move", "caret")
    ] + [("rect", w.RECT)]


def wait_for(child, read, what, seconds=5):
    deadline = time.monotonic() + seconds
    while child.poll() is None and time.monotonic() < deadline:
        value = read()
        if value:
            return value
        time.sleep(0.04)
    raise AssertionError(f"SDK caption: {what} (child status {child.poll()})")


def check_button_hits(hit, rect, x, y):
    left, top, right, bottom = rect
    for i, (name, code) in enumerate((("minimize", 8), ("maximize", 9), ("close", 20))):
        cx = left + (2*i + 1)*(right - left)//6 - x
        cy = (top + bottom)//2 - y
        actual = hit(cx, cy)
        if actual != code:
            raise AssertionError(f"{name} returned {actual} at {cx},{cy}, expected {code}")


def check_client(reference, actual, width, height, x, y, client_width, strip):
    """Both fixtures present an empty light client below the caption."""
    if len(actual) != width * height * 4 or len(reference) != len(actual):
        raise AssertionError("hosted window dimensions differ")
    if y + strip >= height - x or x < 0 or x + client_width > width:
        raise AssertionError("missing hosted client area")
    for row in range(y + strip, height - x):
        start = 4 * (row * width + x)
        end = start + client_width * 4
        for channel in range(3):
            if reference[start+channel:end:4] != actual[start+channel:end:4]:
                raise AssertionError(f"client differs below caption on row {row}")


def compare_buttons(reference, actual, stride, rect):
    """Compare the ink of each of the three Windows buttons on the light frame."""
    left, top, right, bottom = rect
    for i, name in enumerate(("minimize", "maximize", "close")):
        x0 = left + (right - left) * i // 3
        x1 = left + (right - left) * (i + 1) // 3
        def ink(frame):
            return {(x, y) for y in range(top + 2, bottom - 1)
                    for x in range(x0 + 4, x1 - 4)
                    for k in (4 * (y * stride + x),) if max(frame[k:k+3]) < 180}
        a, b = ink(reference), ink(actual)
        if min(len(a), len(b)) < 6:
            raise AssertionError(f"native button {name}: missing ink {len(a)}, {len(b)}")
        # Measure placement separately from shape. Both native presenters
        # rasterize a ten-pixel glyph, with one pixel of rounding at 96 DPI.
        def bounds(points):
            xs, ys = zip(*points)
            return min(xs), min(ys), max(xs), max(ys)
        ra, rb = bounds(a), bounds(b)
        if any(abs(x - y) > 1 for x, y in zip(ra, rb)):
            raise AssertionError(f"native button {name}: ink bounds {ra}, {rb}")
        centered = {(x - rb[0] + ra[0], y - rb[1] + ra[1]) for x, y in b}
        if len(a & centered) < 0.7 * len(a | centered):
            raise AssertionError(f"native button {name}: pixels {len(a)}, {len(b)}, overlap {len(a & centered)}")
        for channel in range(3):
            # Check the background independently of antialiased edges and the
            # mean channel difference over the entire button, including ink.
            error = background = count = 0
            for y in range(top, bottom):
                for x in range(x0, x1):
                    k = 4 * (y * stride + x) + channel
                    diff = abs(reference[k] - actual[k])
                    error += diff
                    if (x, y) not in a and (x, y) not in b:
                        background += diff
                        count += 1
            if not count or background > 16 * count or error >= 48 * (bottom - top) * (x1 - x0):
                raise AssertionError(f"native button {name}: channel {channel} differs")


def snap_layouts(frame, width):
    """Find two different rows of split layouts centred on Maximize at 96 DPI."""
    bands = {}
    for y in range(0, len(frame)//(4*width), 4):
        row = frame[4*y*width:4*(y+1)*width]
        runs = {}
        x = 0
        for color, group in itertools.groupby(struct.iter_unpack("4B", row)):
            length = sum(1 for _ in group)
            if 18 <= length <= 72:
                runs.setdefault(color[:3], []).append((x, length))
            x += length
        for color, tiles in runs.items():
            if len(tiles) < 4 or not tiles[0][0] < width//2 < tiles[-1][0]+tiles[-1][1]:
                continue
            if len({w for _, w in tiles}) < 2:
                continue
            key = color, tuple(tiles)
            bands.setdefault(key, []).append(y)
    for (color, tiles), lines in bands.items():
        for (other, lower), bottom in bands.items():
            if (color == other and tiles != lower and len(lines) >= 4 and len(bottom) >= 4 and
                    48 <= bottom[0] - lines[0] <= 104):
                return True
    return False


def settled_frame(read, interval=0.06):
    """Require three consecutive identical composed frames before driving input."""
    previous, same = read(), 0
    for _ in range(50):
        time.sleep(interval)
        current = read()
        same = same + 1 if current == previous else 0
        if same == 2:
            return current
        previous = current
    raise AssertionError("hosted caption did not settle")


def capture_frame(hwnd, width, height, screen_rect=None, *, shell=False):
    user, gdi = c.windll.user32, c.windll.gdi32
    gdi.CreateCompatibleDC.restype = gdi.CreateDIBSection.restype = gdi.SelectObject.restype = w.HANDLE
    dc = w.HDC(gdi.CreateCompatibleDC(None))
    if not dc:
        raise c.WinError()
    bitmap = previous = None
    try:
        # Top-down, uncompressed 32-bit BGRA.
        header = (c.c_int32 * 10)(40, width, -height, (32 << 16) | 1)
        bits = c.c_void_p()
        bitmap = w.HANDLE(gdi.CreateDIBSection(dc, header, 0, c.byref(bits), None, 0))
        if not bitmap or not bits:
            raise c.WinError()
        previous = w.HANDLE(gdi.SelectObject(dc, bitmap))
        if not previous:
            raise c.WinError()
        if screen_rect is None:
            copied = user.PrintWindow(hwnd, dc, 2)
        else:
            # Only the foreground window on the dedicated live desktop. PrintWindow
            # draws the client over the system glyphs on an extended frame.
            user.GetForegroundWindow.restype = w.HWND
            if user.GetForegroundWindow() != hwnd.value:
                raise AssertionError("gallery lost foreground before capture")
            user.GetDC.restype = w.HDC
            source = w.HDC(user.GetDC(None))
            if not source:
                raise c.WinError()
            try:
                if shell:
                    # The shell composites Snap Layouts across the frame edge.
                    copied = gdi.BitBlt(dc, 0, 0, width, height, source, screen_rect.left, screen_rect.top,
                                        0x40CC0020)  # CAPTUREBLT | SRCCOPY
                else:
                    visible = w.RECT()
                    if c.windll.dwmapi.DwmGetWindowAttribute(hwnd, 9, c.byref(visible), c.sizeof(visible)):
                        raise AssertionError("missing visible frame")
                    copied = gdi.BitBlt(dc, visible.left - screen_rect.left, visible.top - screen_rect.top,
                                        visible.right - visible.left, visible.bottom - visible.top,
                                        source, visible.left, visible.top, 0xCC0020)
            finally:
                user.ReleaseDC(None, source)
            if user.GetForegroundWindow() != hwnd.value:
                raise AssertionError("gallery lost foreground during capture")
        if not copied or not gdi.GdiFlush():
            raise c.WinError()
        return c.string_at(bits, width * height * 4)
    finally:
        if previous:
            gdi.SelectObject(dc, previous)
        if bitmap:
            gdi.DeleteObject(bitmap)
        gdi.DeleteDC(dc)


def drag_caption(child, hwnd, origin, drag_x, search_x, y, max_x, max_y):
    """Exercise actual pointer capture on the live desktop, with focus and ownership checks."""
    user = c.windll.user32
    user.GetForegroundWindow.restype = user.WindowFromPoint.restype = w.HWND

    def position():
        pt, pid = w.POINT(), w.DWORD()
        user.GetWindowThreadProcessId(hwnd, c.byref(pid))
        if (pid.value != child.pid or user.GetForegroundWindow() != hwnd.value or
                not user.ClientToScreen(hwnd, c.byref(pt))):
            raise AssertionError("caption probe lost its foreground window")
        return pt.x, pt.y

    def move(x, y):
        position()
        if user.WindowFromPoint(w.POINT(x, y)) != hwnd.value or not user.SetCursorPos(x, y):
            raise AssertionError("caption pointer target obscured")

    def drag(x, delta):
        left, top = position()
        move(left + x, top + y)
        time.sleep(0.1)
        position()
        user.mouse_event(2, 0, 0, 0, 0)
        try:
            time.sleep(0.1)
            for step in range(1, 5):
                move(left + x + delta * step // 4, top + y)
                time.sleep(0.08)
        finally:
            user.mouse_event(4, 0, 0, 0, 0)
        time.sleep(0.15)
        return position()

    before = (origin.x, origin.y)
    first = drag(drag_x, 32)
    second = drag(drag_x, -32)
    if first != (origin.x + 32, origin.y) or second != before:
        raise AssertionError("dragging the native caption did not move the window out and back")
    third = drag(search_x, 24)
    if third != before:
        raise AssertionError("Search moved its owner")

    # Windows 11 can draw this panel without creating an enumerable HWND.
    # Observe the split diagrams themselves on the dedicated live desktop.
    region = w.RECT(max_x-240, max_y, max_x+240, max_y+224)
    def visible():
        position()
        return snap_layouts(capture_frame(hwnd, 480, 224, region, shell=True), 480)

    if visible():
        raise AssertionError("layout choices already visible before hover")
    version = sys.getwindowsversion()
    required = version.product_type == 1 and version.build >= 22000
    move(max_x, max_y)
    try:
        if required:
            wait_for(child, visible, "native Snap Layouts flyout absent")
        else:
            print("caption: native Maximize hit verified, Windows 11 shell observation outstanding")
    finally:
        move(origin.x + drag_x, origin.y + y)
    if required:
        wait_for(child, lambda: not visible(), "Snap Layouts did not dismiss")
        print("caption: native Snap Layouts flyout observed and dismissed")
    return [[end[0]-start[0], end[1]-start[1]] for start, end in
            ((before, first), (first, second), (second, third))]


def caption_acceptance(candidate, sdk, winui):
    """Report only the complete ordered observations from the two running windows."""
    expected = ["standard", "tablet", "standard", "tall", "fullscreen", "tall"]
    if sdk != expected or winui != expected:
        raise AssertionError(f"caption presentation sequence SDK {sdk}, WinUI {winui}")
    return f"{candidate} hosted caption passed " + " ".join(sdk)


def check_fullscreen(reference, actual, count):
    """A fullscreen probe has a plain light client from edge to edge, with no system strip."""
    if not count or len(reference) != 4*count or len(actual) != len(reference):
        raise AssertionError("missing fullscreen frame")
    for k in range(3):
        background = reference[4*(count//2)+k]
        if background < 224:
            raise AssertionError(f"fullscreen WinUI client is not light in channel {k}: {background}")
        for host, frame in (("WinUI", reference), ("SDK", actual)):
            channel = frame[k::4]
            different = count - channel.count(background)
            if different:
                first = next(i for i, v in enumerate(channel) if v != background)
                raise AssertionError(f"fullscreen {host} has {different} pixels outside the client color in channel {k}, "
                                     f"first at {first}: {channel[first]} instead of {background}")


def check_caption_trace(sdk, caption, trace):
    """Compare both native motion and every focus and invocation callback in order."""
    if sdk["moves"] != caption["moves"] or sdk["moves"] != [[32, 0], [-32, 0], [0, 0]]:
        raise AssertionError(f"caption drag: {sdk['moves']} vs {caption['moves']}")
    if sdk["transitions"] != caption["transitions"] or sdk["transitions"] != ["Maximized", "Restored"]:
        raise AssertionError(f"caption state: {sdk['transitions']} vs {caption['transitions']}")
    actual = sdk["events"][3:]
    if actual != [*trace, "LostFocus", "PaneRequested"]:
        raise AssertionError(f"caption callbacks: {actual} vs {trace}")
    if len(trace) != 5 or trace[:2] != ["SearchFocused", "BackRequested"] or any(
            not line.startswith(tag + "=") for line, tag in zip(trace[2:], ("AfterBack", "RightClick", "AltSpace"))):
        raise AssertionError(f"unexpected caption trace {trace}")


def read_gallery_report(out):
    line, sep, events = out.partition(b"\n")
    if not sep or not line.startswith(b"CaptionTree="):
        raise AssertionError("missing hosted caption tree")
    return bytes.fromhex(line.removeprefix(b"CaptionTree=").decode("ascii")), events.decode("utf-8").splitlines()


def capture_gallery(program):
    if os.name != "nt":
        raise RuntimeError("the caption probe requires Windows")
    live = os.environ.get("IMPOSSIBLE_DISPLAY") in ("vm", "desktop")
    if not live:
        import private_desktop
        current, active = private_desktop.current_desktop_name(), private_desktop.input_desktop_name()
        if not current or not active or current == active:
            raise RuntimeError("the SDK probe requires a private desktop or the Windows live job")
    child = subprocess.Popen([str(Path(program).resolve()), "--title-bar", "--caption-probe"],
                             cwd=Path(__file__).resolve().parents[1], stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    user = c.windll.user32
    user.SetThreadDpiAwarenessContext.restype = w.HANDLE
    previous_dpi = user.SetThreadDpiAwarenessContext(c.c_void_p(-4))
    try:
        def find():
            matches = []

            @c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
            def visit(handle, _):
                pid = w.DWORD()
                hwnd = w.HWND(handle)
                thread = user.GetWindowThreadProcessId(hwnd, c.byref(pid))
                if pid.value == child.pid and user.IsWindowVisible(hwnd) and not user.GetWindow(hwnd, 4):
                    matches.append((hwnd, thread))
                return True

            user.EnumWindows(visit, 0)
            return matches[0] if matches else None

        hwnd, thread = wait_for(child, find, "no top-level window", 15)

        def post(message, key, param):
            pid = w.DWORD()
            user.GetWindowThreadProcessId(hwnd, c.byref(pid))
            if pid.value != child.pid or not user.PostMessageW(hwnd, message, w.WPARAM(key), w.LPARAM(param)):
                raise AssertionError("lost SDK window")

        def menu_active():
            info = ThreadInfo(c.sizeof(ThreadInfo))
            if not user.GetGUIThreadInfo(thread, c.byref(info)):
                raise c.WinError()
            return info.menu == hwnd.value and info.flags & 4

        def geometry():
            outer, client, buttons, origin = w.RECT(), w.RECT(), w.RECT(), w.POINT()
            if not (user.GetWindowRect(hwnd, c.byref(outer)) and user.GetClientRect(hwnd, c.byref(client))
                    and user.ClientToScreen(hwnd, c.byref(origin))):
                return None
            if c.windll.dwmapi.DwmGetWindowAttribute(hwnd, 5, c.byref(buttons), c.sizeof(buttons)):
                return None
            x, y = origin.x - outer.left, origin.y - outer.top
            if (y > x + 2 or buttons.right <= buttons.left or not client.right or
                    client.bottom != round(452 * user.GetDpiForWindow(hwnd) / 96)):
                return None
            return outer.right - outer.left, outer.bottom - outer.top, origin, client.right, x, y, buttons

        width, height, origin, client_width, x, y, buttons = wait_for(child, geometry, "duplicate or missing frame")
        dpi = user.GetDpiForWindow(hwnd)
        def px(dip):
            return round(dip * dpi / 96)
        if not dpi or not 0 < width <= 4096 or not 48 <= height <= 4096:
            raise AssertionError(f"unexpected SDK frame {width}x{height} at {user.GetDpiForWindow(hwnd)} dpi")
        time.sleep(0.25)
        outer = w.RECT()
        if not user.GetWindowRect(hwnd, c.byref(outer)):
            raise c.WinError()
        info = TitleBarInfo(c.sizeof(TitleBarInfo))
        user.SendMessageW(hwnd, 0x033F, 0, c.byref(info))  # WM_GETTITLEBARINFOEX
        minimize, maximize, close = (info.buttons[i] for i in (2, 3, 5))
        if not (minimize.left < minimize.right == maximize.left < maximize.right == close.left < close.right):
            raise AssertionError("incomplete native caption accessibility bounds")
        button_bounds = (minimize.left - outer.left, minimize.top - outer.top,
                         close.right - outer.left, close.bottom - outer.top)
        pixels = settled_frame(lambda: capture_frame(hwnd, width, height, outer if live else None))

        # The probe uses the light theme. Fully transparent dark glyphs on
        # extended glass can leave a white silhouette with the correct shape.
        if not any(max(pixels[k:k+3]) < 160 for row in range(y, y + px(48))
                   for k in range(4*(row*width+x), 4*(row*width+x+px(200)), 4)):
            raise AssertionError("no dark Back, Pane or title ink on the light native frame")

        def hit(px, py):
            xy = ((origin.y + py) & 65535) << 16 | ((origin.x + px) & 65535)
            result = c.c_size_t()
            if not user.SendMessageTimeoutW(hwnd, 0x84, 0, w.LPARAM(xy), 2, 1000, c.byref(result)):
                raise AssertionError("caption hit test timed out")
            return result.value

        if hit(px(20), px(16)) != 1 or hit(px(210), px(22)) != 2:
            raise AssertionError("SDK Back and drag area must return HTCLIENT and HTCAPTION")
        check_button_hits(hit, (buttons.left, buttons.top, buttons.right, buttons.bottom), x, y)
        native = {hit(column, row) for row in range(0, px(32), 5) for column in range(buttons.left - x, buttons.right - x, 6)}
        if not {8, 9, 20} <= native:
            raise AssertionError(f"missing native buttons {native}, rect {buttons.left} {buttons.right} origin {origin.x} {origin.y} offset {x} {y} width {width}")
        search = next(column for column in range(px(220), client_width - px(150), 4) if hit(column, px(20)) == 1)
        presentations = []
        modes = []
        for mode in (1, 2, 1, 0, 3, 0):
            post(0x100, 0x7e + mode, 1)
            # Poll the actual caption hit boundary after the host processes the posted key.
            time.sleep(0.2)
            def current():
                r, cl = w.RECT(), w.RECT()
                if not user.GetWindowRect(hwnd, c.byref(r)) or not user.GetClientRect(hwnd, c.byref(cl)):
                    return None
                if mode == 3:
                    if cl.right <= client_width or cl.bottom <= px(452) or user.GetWindowLongW(hwnd, -16) & 0xc00000:
                        return None
                elif (not geometry() or cl.right != client_width or
                      (r.left, r.top, r.right, r.bottom) != (outer.left, outer.top, outer.right, outer.bottom) or
                      hit(px(210), px(38)) != (1 if mode == 1 else 2)):
                    return None
                return r
            rect = wait_for(child, current, f"presentation {mode} geometry or drag region")
            if mode != 3:
                check_button_hits(hit, (buttons.left, buttons.top, buttons.right, buttons.bottom), x, y)
            fw, fh = rect.right - rect.left, rect.bottom - rect.top
            image = settled_frame(lambda: capture_frame(hwnd, fw, fh, rect if live else None))
            presentations.append((fw, fh, image))
            if not user.GetWindowLongW(hwnd, -16) & 0xc00000:
                modes.append("fullscreen")
            elif hit(px(210), px(38)) == 1:
                modes.append("standard")
            else:
                modes.append("tall" if hit(search + 8, px(20)) == 1 else "tablet")
        transitions = []
        drag = ((origin.y + px(22)) & 65535) << 16 | ((origin.x + px(210)) & 65535)
        for maximized in (True, False):
            pt = w.POINT(px(210), px(22))
            if not user.ClientToScreen(hwnd, c.byref(pt)):
                raise c.WinError()
            post(0xA3, 2, ((pt.y & 65535) << 16) | (pt.x & 65535))
            wait_for(child, lambda: bool(user.IsZoomed(hwnd)) == maximized, "maximize/restore")
            transitions.append("Maximized" if user.IsZoomed(hwnd) else "Restored")
        wait_for(child, geometry, "caption geometry after restore")
        moves = []
        if live:
            moves = drag_caption(child, hwnd, origin, px(210), search + 8, px(20),
                         outer.left + (buttons.left + buttons.right) // 2,
                         outer.top + (buttons.top + buttons.bottom) // 2)
        else:
            post(0x201, 1, (px(20) << 16) | (search + 8))
            post(0x202, 0, (px(20) << 16) | (search + 8))
        post(0x104, 0x25, 0x20000001)  # WM_SYSKEYDOWN, Alt+Left
        post(0x105, 0x25, 0xE0000001)
        for message, key, param in ((0xA5, 2, drag), (0x106, 0x20, 0x20000001)):
            # WM_NCRBUTTONUP on HTCAPTION and WM_SYSCHAR for Alt+Space.
            post(message, key, param)
            wait_for(child, menu_active, f"system menu missing after {message:#x}")
            for _ in range(2):
                if menu_active():
                    post(0x100, 0x1B, 1)
                    time.sleep(0.1)
            wait_for(child, lambda: not menu_active(), "system menu stayed open")
            post(0x100, 0x7C if message == 0xA5 else 0x7D, 1)
        # Pane closes this probe in its invocation callback. Returning to
        # dispatch must not use a destroyed window or invoke the action twice.
        pane = (px(16) << 16) | px(64)
        post(0x201, 1, pane)
        post(0x202, 0, pane)
        out, err = child.communicate(timeout=10)
        if child.returncode or not out.endswith(b"PaneRequested\n"):
            raise AssertionError((child.returncode, out, err))
        tree, events = read_gallery_report(out)
        return dict(dpi=dpi, width=width, height=height, x=x, y=y, client_width=client_width, pixels=pixels,
                    caption_tree=tree,
                    buttons=button_bounds,
                    presentations=presentations, modes=modes, moves=moves, transitions=transitions, events=events)
    finally:
        if previous_dpi:
            user.SetThreadDpiAwarenessContext(w.HANDLE(previous_dpi))
        if child.poll() is None:
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(child.pid)], capture_output=True, timeout=10)
            child.wait(timeout=10)
        child.stdout.close()
        child.stderr.close()
