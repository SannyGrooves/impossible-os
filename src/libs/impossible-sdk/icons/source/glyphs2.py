"""Impossible Symbols v2 glyph definitions. Each glyph is drawn for the grid it is given.

Conventions (16 grid; the 20 grid follows the same intent with its own numbers):
  - A 1-unit stroke whose edge must be crisp sits on a pixel centre (x.5).
  - A glyph built on one straight centre line (Add, arrows) uses the pixel row/column
    just above/left of the true centre (7.5 at 16, 9.5 at 20) and is symmetric about it.
  - Circles are placed so their extremes land on pixel edges (centre +- (r + 0.5) whole).
"""
import math

from core import Part, Path, Grid, circle, rrect, arc, poly, finish

GLYPHS = {}


def glyph(name, meaning, small=False, offcentre=False, styles=("regular", "filled"), approved=""):
    """approved: who approved this exact drawing and when. Its geometry is the specification (source/approved/),
    so finish() leaves it alone."""
    def deco(fn):
        draw = fn if approved else (lambda n, fn=fn: finish(fn(n), n))
        GLYPHS[name] = {"fn": draw, "meaning": meaning, "small": small, "offcentre": offcentre, "styles": styles,
                        "approved": approved}
        return fn
    return deco


def mid(n):
    return n / 2 - 0.5          # 7.5 at 16, 9.5 at 20


@glyph("Add", "add a new item", styles=("regular",))
def add(n):
    m, a, b = mid(n), 1.5, n - 2.5   # equal arms, symmetric about the m pixel row and column
    return [Part(Path().M(m, a).V(b).s(), name="v", join=("h",)),
            Part(Path().M(a, m).H(b).s(), name="h", join=("v",))]


@glyph("Cancel", "cancel, close a dialog", styles=("regular",))
def cancel(n):
    a, b = 1.5, n - 1.5
    return [Part(Path().M(a, a).L(b, b).s(), name="d1", join=("d2",)),
            Part(Path().M(b, a).L(a, b).s(), name="d2", join=("d1",))]


@glyph("ChevronDown", "expand, open a drop-down", styles=("regular",))
def chevron_down(n):
    return chevron(n, "down", 6 if n == 16 else 8)


@glyph("Back", "go back", styles=("regular",))
def back(n):
    m = mid(n)
    tip, tail = 1.5, n - 1.5
    head = m - 1.5                    # head arms reach 1.5 and 2m - 1.5
    return [Part(Path().M(tail, m).H(tip).s(), name="shaft", join=("head",)),
            Part(Path().M(tip + head, m - head).L(tip, m).L(tip + head, m + head).s(), name="head",
                 join=("shaft",))]


@glyph("Search", "search", styles=("regular", "filled"))
def search(n):
    if n == 16:
        cx = cy = 6.5; r = 5.0; end = 14.5
    else:
        cx = cy = 8.0; r = 6.5; end = 18.5
    start = math.floor(cx + r * math.sqrt(0.5)) + 0.5     # on a pixel centre, inside the ring's stroke
    return [Part(circle(cx, cy, r), name="lens", fill=True, closed=True, join=("handle",)),
            Part(Path().M(start, start).L(end, end).s(), name="handle", join=("lens",))]


def gear(cx, cy, ro, ri, teeth, half_tooth):
    """A gear from true arcs: each tooth has parallel flanks half_tooth either side of its axis
    (so the top and bottom teeth have straight sides on pixel centres), its top on ro, valleys on ri."""
    p = Path()
    step = 360 / teeth

    def at(ang, r_, side):
        ux, uy = math.cos(math.radians(ang)), math.sin(math.radians(ang))
        vx, vy = -uy, ux
        t = math.sqrt(r_ * r_ - half_tooth * half_tooth)
        return (cx + ux * t + vx * side * half_tooth, cy + uy * t + vy * side * half_tooth)
    for i in range(teeth):
        a = -90 + i * step
        r0, t0, t1, r1 = at(a, ri, -1), at(a, ro, -1), at(a, ro, 1), at(a, ri, 1)
        if i == 0:
            p.M(*r0)
        p.L(*t0).A(ro, *t1).L(*r1)
        p.A(ri, *at(a + step, ri, -1))
    return p.Z().s()


@glyph("Settings", "settings", styles=("regular", "filled", "accent"))
def settings(n):
    c = n / 2
    ro, ri, ht = (6.5, 4.6, 1.5) if n == 16 else (8.5, 6.2, 2.5)
    hub = 2.5 if n == 16 else 3.5      # ring extremes on whole pixels
    return [Part(gear(c, c, ro, ri, 6, ht), name="gear", fill=True, closed=True),
            Part(circle(c, c, hub), name="hub", inner=True, acc=True, closed=True, knock_solid=True)]


@glyph("Folder", "a folder", styles=("regular", "filled"))
def folder(n):
    if n == 16:
        x0, x1, ytab, ybody, y1, tab_end, slope = 1.5, 14.5, 2.5, 4.5, 13.5, 6.5, 2.0
    else:
        x0, x1, ytab, ybody, y1, tab_end, slope = 1.5, 18.5, 3.5, 5.5, 16.5, 7.5, 2.0
    pts = [(x0, ytab), (tab_end, ytab), (tab_end + slope, ybody), (x1, ybody), (x1, y1), (x0, y1)]
    return [Part(poly(pts, closed=True, r={0: 0.5, 3: 0.5, 4: 0.5, 5: 0.5}), name="folder", fill=True, closed=True)]


@glyph("Copy", "copy", styles=("regular", "filled", "accent"))
def copy(n):
    # back sheet: top and left edges with short returns that stop 1 px clear of the front sheet
    if n == 16:
        f0, f1, b0, e = 4.5, 14.5, 1.5, 11.5
    else:
        f0, f1, b0, e = 5.5, 18.5, 1.5, 14.5
    back = Path().M(f0 - 2, e).H(b0 + 0.5).A(0.5, b0, e - 0.5).V(b0 + 0.5).A(0.5, b0 + 0.5, b0).H(e - 0.5).A(0.5, e, b0 + 0.5).V(f0 - 2).s()
    return [Part(back, name="back"),
            Part(rrect(f0, f0, f1, f1, 0.5), name="front", fill=True, closed=True, acc=True)]


# ---- direction transforms about the grid centre (exact: x.5 stays x.5 on an even grid) ----
def turn(pts, n, d):
    """Map points drawn pointing LEFT to direction d (left, right, up, down)."""
    if d == "left":
        return pts
    if d == "right":
        return [(n - x, y) for x, y in pts]
    if d == "up":
        return [(y, x) for x, y in pts]
    return [(y, n - x) for x, y in pts]


def lines(*pts_lists, **kw):
    return [Part(poly(p), **kw) for p in pts_lists]


def chevron(n, d, half_w):
    """45-degree arms, every point on a pixel centre; every direction has the same box, centred on m."""
    m = mid(n)
    h = int(round(half_w))
    a = n / 2 - h / 2 if h % 2 else n / 2 - h / 2 - 0.5   # odd depth: truly centred; even: above-left
    if d == "left":
        pts = [(a + h, m - h), (a, m), (a + h, m + h)]
    elif d == "right":
        pts = [(a, m - h), (a + h, m), (a, m + h)]
    elif d == "up":
        pts = [(m - h, a + h), (m, a), (m + h, a + h)]
    else:
        pts = [(m - h, a), (m, a + h), (m + h, a)]
    return [Part(poly(pts), name="chev")]


for _d in ("Up", "Left", "Right"):
    glyph(f"Chevron{_d}", f"chevron pointing {_d.lower()}", styles=("regular",))(
        lambda n, _d=_d: chevron(n, _d.lower(), 6 if n == 16 else 8))
for _size, _hw in (("Med", 5.0), ("Small", 4.0)):
    for _d in ("Down", "Up", "Left", "Right"):
        glyph(f"Chevron{_d}{_size}", f"{_size.lower()} chevron pointing {_d.lower()}; deliberately smaller than the full chevron: it spans {int(_hw*2)} of 16 px", small=True, styles=("regular",))(
            lambda n, _d=_d, _hw=_hw: chevron(n, _d.lower(), _hw if n == 16 else _hw + 1))


def caret(n, d):
    if n == 16:
        pts = [(10, 4), (10, 12), (6, 8)]
    else:
        pts = [(12, 5), (12, 15), (7, 10)]
    pts = turn(pts, n, d)
    return [Part(poly(pts, closed=True), role="solid", name="caret")]


for _d in ("Left", "Right", "Up", "Down"):
    glyph(f"Caret{_d}Solid8", f"small solid caret pointing {_d.lower()}", small=True, styles=("regular",))(
        lambda n, _d=_d: caret(n, _d.lower()))


def arrow(n, d):
    m = mid(n)
    tip, tail = 1.5, n - 1.5
    head = m - 1.5
    shaft = [(tail, m), (tip, m)]
    hd = [(tip + head, m - head), (tip, m), (tip + head, m + head)]
    if d in ("up", "down"):
        # rotate about (m, m) so the shaft stays on the m pixel column
        rot = (lambda p: (p[1], p[0])) if d == "up" else (lambda p: (p[1], 2 * m - p[0] + 0))
        shaft, hd = [rot(p) for p in shaft], [rot(p) for p in hd]
        if d == "down":
            shaft = [(x, y + (n - 1.5 - 13.5 if n == 16 else n - 1.5 - 17.5)) for x, y in shaft]
            hd = [(x, y + (n - 1.5 - 13.5 if n == 16 else n - 1.5 - 17.5)) for x, y in hd]
    elif d == "right":
        shaft = [(n - x, y) for x, y in shaft]
        hd = [(n - x, y) for x, y in hd]
    return [Part(poly(shaft), name="shaft", join=("head",)), Part(poly(hd), name="head", join=("shaft",))]


glyph("Forward", "go forward", styles=("regular",))(lambda n: arrow(n, "right"))
glyph("Up", "up, go to the parent", styles=("regular",))(lambda n: arrow(n, "up"))
glyph("Down", "down", styles=("regular",))(lambda n: arrow(n, "down"))


@glyph("GlobalNavButton", "open the navigation menu (hamburger)", styles=("regular",))
def nav(n):
    m = mid(n)
    gap = 5 if n == 16 else 6
    return [Part(Path().M(1.5, y).H(n - 1.5).s(), name=f"l{i}") for i, y in enumerate((m - gap, m, m + gap))]


@glyph("More", "more options (ellipsis)", small=True, styles=("regular",))
def more(n):
    c = n / 2
    dx = 5 if n == 16 else 6
    return [Part(circle(c + k * dx, c, 1.0), role="solid", name=f"dot{k}") for k in (-1, 0, 1)]


@glyph("CheckMark", "a check mark: done, selected", styles=("regular",))
def checkmark(n):
    if n == 16:
        pts = [(1.5, 8.5), (5.5, 12.5), (14.5, 3.5)]
    else:
        pts = [(1.5, 10.5), (6.5, 15.5), (18.5, 3.5)]
    return [Part(poly(pts), name="check")]


glyph("Accept", "accept", styles=("regular",))(checkmark)


@glyph("CheckboxIndeterminate", "the mark of a checkbox in the mixed state: a bar. Brand gives a mark that must outweigh its checkbox frame a 2-unit weight, as the check is, so the bar is 2 px thick by rule", small=True, styles=("regular",))
def indeterminate(n):
    if n == 16:
        return [Part(rrect(3, 7, 13, 9, 0.25), role="solid", name="bar")]
    return [Part(rrect(4, 9, 16, 11, 0.25), role="solid", name="bar")]


@glyph("RadioBullet", "the dot of a selected radio button", small=True, styles=("regular",))
def radio(n):
    return [Part(circle(n / 2, n / 2, 4.0 if n == 16 else 5.0), role="solid", name="dot")]


@glyph("CircleFill", "a filled circle", styles=("regular",))
def circlefill(n):
    return [Part(circle(n / 2, n / 2, n / 2 - 1), role="solid", name="disc")]


@glyph("DashKey", "a dash", small=True, styles=("regular",))
def dash(n):
    m = mid(n)
    return [Part(Path().M(2.5, m).H(n - 3.5).s(), name="dash")]


@glyph("Asterisk", "an asterisk: required field", styles=("regular",))
def asterisk(n):
    m = mid(n)
    L = m - 1.5
    dx, dy = L * math.cos(math.radians(30)), L * math.sin(math.radians(30))
    return [Part(Path().M(m, 1.5).V(2 * m - 1.5).s(), name="v", join=("a", "b")),
            Part(Path().M(m - dx, m - dy).L(m + dx, m + dy).s(), name="a", join=("v", "b")),
            Part(Path().M(m + dx, m - dy).L(m - dx, m + dy).s(), name="b", join=("v", "a"))]


@glyph("Clear", "clear a text box (small x)", small=True, styles=("regular",))
def clear(n):
    a, b = (3.5, 12.5) if n == 16 else (4.5, 15.5)
    return [Part(Path().M(a, a).L(b, b).s(), name="d1", join=("d2",)),
            Part(Path().M(b, a).L(a, b).s(), name="d2", join=("d1",))]


# ---------------------------------------------------------------- batch 3: template glyphs
def flipx(pts, n):
    return [(n - x, y) for x, y in pts]


def head(tip, dirn, size, spread=135):
    """Two arrowhead arms of length size, (180 - spread) degrees either side of the travel direction."""
    dx, dy = dirn
    ln = math.hypot(dx, dy); dx, dy = dx / ln, dy / ln
    out = []
    for s in (1, -1):
        c, si = math.cos(math.radians(spread * s)), math.sin(math.radians(spread * s))
        rx, ry = dx * c - dy * si, dx * si + dy * c
        out.append((tip[0] + rx * size, tip[1] + ry * size))
    return [out[0], tip, out[1]]


def body(x0, yt, x1, y1, R):
    """A person's body: flat top on a pixel centre with shoulder radius R, square base corners rounded 0.5."""
    return (Path().M(x0, y1 - 0.5).V(yt + R).A(R, x0 + R, yt).H(x1 - R).A(R, x1, yt + R).V(y1 - 0.5)
            .A(0.5, x1 - 0.5, y1).H(x0 + 0.5).A(0.5, x0, y1 - 0.5).Z().s())


@glyph("Contact", "a person: account, contact")
def contact(n):
    if n == 16:
        head, b = (8, 4, 2.5), (2.5, 9.5, 13.5, 14.5, 3.0)
    else:
        head, b = (10, 5, 3.5), (3.5, 11.5, 16.5, 18.5, 4.0)
    return [Part(circle(*head), name="head", fill=True, closed=True),
            Part(body(*b), name="body", fill=True, closed=True)]


@glyph("People", "people: a group, contacts")
def people(n):
    if n == 16:
        bh, bb, fh, fb = (5, 4, 1.5), (1.5, 8.5, 8.5, 12.5, 2.5), (11, 5, 2.5), (6.5, 10.5, 14.5, 14.5, 3.0)
    else:
        bh, bb, fh, fb = (6, 5, 2.5), (1.5, 10.5, 10.5, 15.5, 3.0), (13.5, 6.5, 3.0), (8.5, 12.5, 18.5, 18.5, 4.0)
    return [Part(circle(*bh), name="bhead", fill=True, closed=True),
            Part(body(*bb), name="bbody", fill=True, closed=True),
            Part(circle(*fh), name="fhead", fill=True, closed=True, gap=True),
            Part(body(*fb), name="fbody", fill=True, closed=True, gap=True)]


def star_pts(n, solid=False):
    R = (7.85 if n == 16 else 9.85) if solid else (7.15 if n == 16 else 9.3)
    ri = R * 0.47
    cy = n / 2 + 0.0955 * R          # vertically centres the star's extremes
    pts = []
    for i in range(10):
        a = math.radians(-90 + i * 36)
        r = R if i % 2 == 0 else ri
        pts.append((n / 2 + r * math.cos(a), cy + r * math.sin(a)))
    return pts


@glyph("FavoriteStar", "favourite (outline star)")
def star(n):
    return [Part(poly(star_pts(n), closed=True, r=0.3), name="star", fill=True, closed=True)]


@glyph("FavoriteStarFill", "favourite, set (filled star)", styles=("regular",))
def star_fill(n):
    return [Part(poly(star_pts(n, solid=True), closed=True, r=0.3), role="solid", name="star")]


@glyph("Calendar", "a calendar, a date")
def calendar(n):
    if n == 16:
        frame, hdr, dots = (1.5, 1.5, 14.5, 14.5), 4.5, [(4, 7), (7, 7), (10, 7), (4, 10), (7, 10)]
    else:
        frame, hdr, dots = (1.5, 1.5, 18.5, 18.5), 5.5, [(5, 9), (9, 9), (13, 9), (5, 13), (9, 13)]
    x0, y0, x1, y1 = frame
    out = [Part(rrect(x0, y0, x1, y1, 0.5), name="frame", fill=True, closed=True),
           Part(Path().M(x0, hdr).H(x1).s(), name="header", inner=True, join=("frame",),
                # Filled: the header opening matches Regular's, from under the frame top down to the header line
                knock_d=Path().M(x0 + 0.5, y0 + 0.5).H(x1 - 0.5).V(hdr - 0.5).H(x0 + 0.5).Z().s(), knock_solid=True)]
    for i, (x, y) in enumerate(dots):
        out.append(Part(rrect(x, y, x + 2, y + 2, 0), role="solid", inner=True, name=f"d{i}"))
    return out


@glyph("AspectRatio", "aspect ratio", styles=("regular", "filled", "accent"))
def aspect(n):
    if n == 16:
        f, a, b = (1.5, 3.5, 14.5, 12.5), [(4.5, 7.5), (4.5, 5.5), (6.5, 5.5)], [(11.5, 8.5), (11.5, 10.5), (9.5, 10.5)]
    else:
        f, a, b = (1.5, 4.5, 18.5, 15.5), [(4.5, 9.5), (4.5, 7.5), (6.5, 7.5)], [(15.5, 10.5), (15.5, 12.5), (13.5, 12.5)]
    return [Part(rrect(*f, 0.5), name="frame", fill=True, closed=True),
            Part(poly(a), name="ca", inner=True, acc=True), Part(poly(b), name="cb", inner=True, acc=True)]


def prevnext(n, nxt):
    if n == 16:
        bar, tri = [(1.5, 1.5), (1.5, 14.5)], [(14.5, 1.5), (14.5, 14.5), (3.5, 8)]
    else:
        bar, tri = [(1.5, 1.5), (1.5, 18.5)], [(18.5, 1.5), (18.5, 18.5), (4.5, 10)]
    if nxt:
        bar, tri = flipx(bar, n), flipx(tri, n)
    return [Part(poly(bar), name="bar"), Part(poly(tri, closed=True, r=0.5), name="tri", fill=True, closed=True)]


glyph("Previous", "previous track")(lambda n: prevnext(n, False))
glyph("Next", "next track")(lambda n: prevnext(n, True))


@glyph("Picture", "a picture, an image", styles=("regular", "filled", "accent"))
def picture(n):
    if n == 16:
        f, sun, mtn, kmtn = (1.5, 2.5, 14.5, 13.5), (10.5, 6.5, 2.0), [(1.5, 11.5), (5.5, 7.5), (11.5, 13.5)], [(2.5, 10.5), (5.5, 7.5), (10.5, 12.5)]
    else:
        f, sun, mtn, kmtn = (1.5, 3.5, 18.5, 16.5), (13.5, 7.5, 2.0), [(1.5, 14.5), (6.5, 9.5), (13.5, 16.5)], [(2.5, 13.5), (6.5, 9.5), (12.5, 15.5)]
    return [Part(rrect(*f, 0.5), name="frame", fill=True, closed=True, join=("mtn",)),
            Part(circle(*sun), name="sun", inner=True, acc=True, closed=True, knock_solid=True),
            Part(poly(mtn), name="mtn", inner=True, join=("frame",), knock_d=poly(kmtn))]


@glyph("Characters", "characters, fonts (A and a)", styles=("regular", "accent"))
def characters(n):
    if n == 16:
        # the a is about half the capital's height; the A's apex sits on a pixel centre
        A, bar, cx, cy, r, stem = [(1.5, 14.5), (4.5, 1.5), (7.5, 14.5)], 10.5, 12, 12, 2.5, (14.5, 9.5, 14.5)
    else:
        A, bar, cx, cy, r, stem = [(1.5, 18.5), (5.5, 1.5), (9.5, 18.5)], 13.5, 15, 15, 3.5, (18.5, 11.5, 18.5)
    (ax0, ay0), (ax1, ay1), (ax2, ay2) = A
    t = (ay0 - bar) / (ay0 - ay1)
    xl, xr = ax0 + (ax1 - ax0) * t, ax2 - (ax2 - ax1) * t
    return [Part(poly(A), name="A", join=("bar",)), Part(Path().M(xl, bar).H(xr).s(), name="bar", join=("A",)),
            Part(circle(cx, cy, r), name="bowl", acc=True, closed=True, join=("stem",)),
            Part(Path().M(stem[0], stem[1]).V(stem[2]).s(), name="stem", acc=True, join=("bowl",))]


def ring_glyph(n):
    # a circle centred on the stem column, so a 1 px stem is centred in it
    return (7.5, 7.5, 6.0) if n == 16 else (9.5, 9.5, 8.0)


@glyph("Info", "information: an i in a circle. The i is a 2 px solid stem and dot so it is both crisp and exactly centred in a circle that fills the box")
def info(n):
    if n == 16:
        ring, stem, dot = (8, 8, 6.5), (7, 7, 9, 12), (8, 4.5 + 0.5, 1)
    else:
        ring, stem, dot = (10, 10, 8.5), (9, 9, 11, 15), (10, 6, 1)
    return [Part(circle(*ring), name="ring", fill=True, closed=True),
            Part(rrect(*stem, 1), role="solid", inner=True, name="stem"),
            Part(circle(*dot), role="solid", inner=True, name="dot")]


@glyph("Unknown", "unknown, a question")
def unknown(n):
    # the question mark is a 1-unit stroke on one pixel column (the above-left rule) with a 1 px dot under it,
    # its hook a half circle whose ends and top land on pixel centres
    if n == 16:
        ring, (hx, hy, ar), (sy0, sy1), dot = (8, 8, 6.5), (7.5, 6.5, 2.0), (9.5, 10.5), (7, 12, 8, 13)
    else:
        ring, (hx, hy, ar), (sy0, sy1), dot = (10, 10, 8.5), (9.5, 7.5, 3.0), (11.5, 13.5), (9, 15, 10, 16)
    q = (Path().M(hx - ar, hy).A(ar, hx + ar, hy)
         .C(hx + ar, hy + ar * 0.9, hx, hy + ar * 0.6, hx, sy0).V(sy1).s())
    return [Part(circle(*ring), name="ring", fill=True, closed=True),
            Part(q, name="q", inner=True),
            Part(rrect(*dot, 0), role="solid", inner=True, name="dot")]


def ff(n, rew):
    if n == 16:
        t1, t2 = [(1.5, 1.5), (8.5, 7.5), (1.5, 13.5)], [(7.5, 1.5), (14.5, 7.5), (7.5, 13.5)]
    else:
        t1, t2 = [(1.5, 1.5), (10.5, 9.5), (1.5, 17.5)], [(9.5, 1.5), (18.5, 9.5), (9.5, 17.5)]
    if rew:
        t1, t2 = flipx(t1, n), flipx(t2, n)
    return [Part(poly(t1, closed=True), name="t1", fill=True, closed=True),
            Part(poly(t2, closed=True), name="t2", fill=True, closed=True, gap=True)]


glyph("FastForward", "fast forward")(lambda n: ff(n, False))
glyph("Rewind", "rewind")(lambda n: ff(n, True))


@glyph("MiracastLogoSmall", "cast to a screen; it has no selected state, so no Filled style", styles=("regular", "accent"))
def cast(n):
    if n == 16:
        frame = [(1.5, 5.5), (1.5, 2.5), (14.5, 2.5), (14.5, 13.5), (10.5, 13.5)]
        o, r1, r2, dot = (1.5, 14.5), 3.5, 6.5, (2, 14)
    else:
        frame = [(1.5, 6.5), (1.5, 1.5), (18.5, 1.5), (18.5, 16.5), (12.5, 16.5)]
        o, r1, r2, dot = (1.5, 18.5), 4.5, 8.5, (2, 18)
    return [Part(poly(frame, r=0.5), name="frame"),
            Part(arc(o[0], o[1], r1, 270, 360), name="w1", acc=True),
            Part(arc(o[0], o[1], r2, 270, 360), name="w2", acc=True),
            Part(circle(dot[0], dot[1], 1.0), role="solid", name="dot", acc=True)]


@glyph("PlaybackRate1x", "playback speed, 1x")
def rate(n):
    if n == 16:
        c, r, one, flag, x = (8, 8), 6.5, (5.5, 5.5, 10.5), [(4.5, 6.5), (5.5, 5.5)], (7.5, 6.5, 11.5, 10.5)
    else:
        c, r, one, flag, x = (10, 10), 8.5, (7.5, 6.5, 13.5), [(6.5, 7.5), (7.5, 6.5)], (9.5, 8.5, 14.5, 13.5)
    x0, y0, x1, y1 = x
    return [Part(circle(*c, r), name="ring", fill=True, closed=True),
            Part(Path().M(one[0], one[1]).V(one[2]).s(), name="one", inner=True, join=("flag",)),
            Part(poly(flag), name="flag", inner=True, join=("one",)),
            Part(Path().M(x0, y0).L(x1, y1).s(), name="x1", inner=True, join=("x2",)),
            Part(Path().M(x1, y0).L(x0, y1).s(), name="x2", inner=True, join=("x1",))]


@glyph("ScrollUpDown", "scroll up or down", styles=("regular",))
def scroll(n):
    m = mid(n)
    if n == 16:
        up, dn, h = [(4.5, 4.5), (m, 1.5), (10.5, 4.5)], [(4.5, 11.5), (m, 14.5), (10.5, 11.5)], (1.5, 14.5)
    else:
        up, dn, h = [(5.5, 5.5), (m, 1.5), (13.5, 5.5)], [(5.5, 14.5), (m, 18.5), (13.5, 14.5)], (1.5, 18.5)
    return [Part(Path().M(m, h[0]).V(h[1]).s(), name="shaft", join=("up", "dn")),
            Part(poly(up), name="up", join=("shaft",)), Part(poly(dn), name="dn", join=("shaft",))]


@glyph("Subtitles", "subtitles, captions")
def subtitles(n):
    if n == 16:
        f, rows = (1.5, 2.5, 14.5, 13.5), [(8.5, [(4.5, 6.5), (8.5, 11.5)]), (10.5, [(4.5, 8.5), (10.5, 11.5)])]
    else:
        f, rows = (1.5, 3.5, 18.5, 16.5), [(10.5, [(4.5, 8.5), (10.5, 15.5)]), (12.5, [(4.5, 10.5), (12.5, 15.5)])]
    out = [Part(rrect(*f, 0.5), name="frame", fill=True, closed=True)]
    for y, segs in rows:
        for i, (a, b) in enumerate(segs):
            out.append(Part(Path().M(a, y).H(b).s(), name=f"t{y}{i}", inner=True))
    return out


@glyph("SubtitlesAudio", "audio subtitles, described captions", styles=("regular", "filled", "accent"))
def subtitles_audio(n):
    if n == 16:
        f, bars, row = (1.5, 2.5, 14.5, 13.5), [(5.5, 6.5, 7.5), (7.5, 5.5, 8.5), (9.5, 6.5, 7.5)], (10.5, 4.5, 11.5)
    else:
        f, bars, row = (1.5, 3.5, 18.5, 16.5), [(7.5, 7.5, 9.5), (9.5, 6.5, 10.5), (11.5, 7.5, 9.5)], (13.5, 5.5, 14.5)
    out = [Part(rrect(*f, 0.5), name="frame", fill=True, closed=True)]
    for i, (x, a, b) in enumerate(bars):
        out.append(Part(Path().M(x, a).V(b).s(), name=f"bar{i}", inner=True, acc=True))
    out.append(Part(Path().M(row[1], row[0]).H(row[2]).s(), name="row", inner=True))
    return out


def skip(n, fwd, digits):
    # a ring around the digits, ending at the top in a straight run and a head: left for back, right for forward.
    # The centre is on a whole pixel so the ring's sides and its free end are solid pixel columns; the run is
    # then k + 0.5 long, which puts the head back on pixel centres.
    (cx, cy), r, k, run = S(n, ((8, 9), 5.5, 2, 2.5), ((9.5, 11.5), 7.0, 3, 3))
    return ring_arrow(cx, cy, r, 3, fwd, k, run=run, name="ring", acc=True, hacc=True) + digits(n)


def digits_10(n):
    if n == 16:
        return [Part(Path().M(5.5, 7.5).V(11.5).s(), name="one"),
                Part(rrect(7.5, 7.5, 10.5, 11.5, 1.5), name="zero", closed=True)]
    return [Part(Path().M(6.5, 10.5).V(14.5).s(), name="one"),
            Part(rrect(8.5, 10.5, 12.5, 14.5, 1.5), name="zero", closed=True)]


def digits_30(n):
    if n == 16:
        three = Path().M(4.5, 7.5).H(6.5).L(5.5, 9.5).A(1, 5.5, 11.5).H(4.5).s()
        return [Part(three, name="three"),
                Part(rrect(8.5, 7.5, 10.5, 11.5, 1.0), name="zero", closed=True)]
    three = Path().M(5.5, 10.5).H(8.5).L(7, 12).A(1.25, 7, 14.5).H(5.5).s()
    return [Part(three, name="three"),
            Part(rrect(10.5, 10.5, 13.5, 14.5, 1.5), name="zero", closed=True)]

glyph("SkipBack10", "skip back 10 seconds; it has no selected state, so no Filled style", styles=("regular", "accent"))(lambda n: skip(n, False, digits_10))
glyph("SkipForward30", "skip forward 30 seconds; it has no selected state, so no Filled style", styles=("regular", "accent"))(lambda n: skip(n, True, digits_30))


def status(n, symbol):
    c = n / 2
    return [Part(circle(c, c, c - 1), role="solid", name="disc")] + symbol(n)


def s_excl(n):
    if n == 16:
        return [Part(rrect(7, 4, 9, 10, 0.25), role="solid", hole=True, name="stem"),
                Part(circle(8, 12, 1), role="solid", hole=True, name="dot")]
    return [Part(rrect(9, 5, 11, 12, 0.25), role="solid", hole=True, name="stem"),
            Part(circle(10, 15, 1), role="solid", hole=True, name="dot")]


def s_x(n):
    a, b = (5, 11) if n == 16 else (6, 14)
    return [Part(Path().M(a, a).L(b, b).s(), w=2, hole=True, name="x1"),
            Part(Path().M(b, a).L(a, b).s(), w=2, hole=True, name="x2")]


def s_check(n):
    pts = [(4, 8), (7, 11), (12, 6)] if n == 16 else [(5, 10), (8, 13), (15, 6)]
    return [Part(poly(pts), w=2, hole=True, name="check")]


def s_info(n):
    if n == 16:
        return [Part(rrect(7, 7, 9, 12, 0.25), role="solid", hole=True, name="stem"),
                Part(circle(8, 5, 1), role="solid", hole=True, name="dot")]
    return [Part(rrect(9, 9, 11, 15, 0.25), role="solid", hole=True, name="stem"),
            Part(circle(10, 6, 1), role="solid", hole=True, name="dot")]


glyph("StatusCircleOuter", "the status disc behind a status symbol. By Brand's rule a status glyph is always a filled shape with its symbol knocked out, in every state, and its symbol may be 2 px", styles=("regular",))(lambda n: status(n, lambda n: []))
glyph("StatusCircleExclamation", "status: warning. By Brand's rule a status glyph is always a filled disc with its symbol knocked out (2 px), never an outline", styles=("regular",))(lambda n: status(n, s_excl))
glyph("StatusCircleErrorX", "status: error. By Brand's rule a status glyph is always a filled disc with its symbol knocked out (2 px), never an outline", styles=("regular",))(lambda n: status(n, s_x))
glyph("StatusCircleCheckmark", "status: success. By Brand's rule a status glyph is always a filled disc with its symbol knocked out (2 px), never an outline", styles=("regular",))(lambda n: status(n, s_check))
glyph("StatusCircleInfo", "status: information. By Brand's rule a status glyph is always a filled disc with its symbol knocked out (2 px), never an outline", styles=("regular",))(lambda n: status(n, s_info))


@glyph("PlaySolid", "play (solid)", styles=("regular",))
def play_solid(n):
    pts = [(2, 0.4), (15.6, 8), (2, 15.6)] if n == 16 else [(2, 0.4), (19.6, 10), (2, 19.6)]
    return [Part(poly(pts, closed=True, r=1.0), role="solid", name="tri")]


@glyph("PauseBold", "pause (bold)", styles=("regular",))
def pause_bold(n):
    if n == 16:
        return [Part(rrect(3, 1, 6, 15, 1), role="solid", name="l"), Part(rrect(10, 1, 13, 15, 1), role="solid", name="r")]
    return [Part(rrect(4, 1, 8, 19, 1), role="solid", name="l"), Part(rrect(12, 1, 16, 19, 1), role="solid", name="r")]


def bold_arrow(n, fwd):
    if n == 16:
        shaft, hd = [(2, 8), (14, 8)], [(8, 2), (2, 8), (8, 14)]
    else:
        shaft, hd = [(2, 10), (18, 10)], [(9, 3), (2, 10), (9, 17)]
    if fwd:
        shaft, hd = flipx(shaft, n), flipx(hd, n)
    return [Part(poly(shaft), w=2, name="shaft", join=("head",)), Part(poly(hd), w=2, name="head", join=("shaft",))]


glyph("BackSolidBold", "back, bold: the Bold variant is drawn with 2 px strokes by definition", styles=("regular",))(lambda n: bold_arrow(n, False))
glyph("ForwardSolidBold", "forward, bold: the Bold variant is drawn with 2 px strokes by definition", styles=("regular",))(lambda n: bold_arrow(n, True))


def eye(n, slash=False):
    if n == 16:
        x0, x1, cy, sag, pr = 1.5, 14.5, 8, 4.5, 2.5
    else:
        x0, x1, cy, sag, pr = 1.5, 18.5, 10, 5.5, 3.5
    half = (x1 - x0) / 2
    R = (half ** 2 + sag ** 2) / (2 * sag)
    lid = Path().M(x0, cy).A(R, x1, cy).A(R, x0, cy).Z().s()
    return [Part(lid, name="lid", fill=True, closed=True),
            Part(circle((x0 + x1) / 2, cy, pr), name="pupil", inner=True, acc=not slash, closed=True, knock_solid=slash)]


glyph("RevealPasswordMedium", "show the password (an eye)", styles=("regular", "filled", "accent"))(lambda n: eye(n))


# ---------------------------------------------------------------- batch 4: chrome and actions
def S(n, a16, a20):
    return a16 if n == 16 else a20


@glyph("ChromeClose", "close the window (caption button)", small=True, styles=("regular",))
def chrome_close(n):
    a, b = S(n, (3.5, 12.5), (4.5, 15.5))
    return [Part(Path().M(a, a).L(b, b).s(), name="d1", join=("d2",)), Part(Path().M(b, a).L(a, b).s(), name="d2", join=("d1",))]


@glyph("ChromeMinimize", "minimise the window (caption button)", small=True, styles=("regular",))
def chrome_min(n):
    y, a, b = S(n, (7.5, 3.5, 12.5), (9.5, 4.5, 15.5))
    return [Part(Path().M(a, y).H(b).s(), name="bar")]


@glyph("ChromeMaximize", "maximise the window (caption button)", small=True, styles=("regular",))
def chrome_max(n):
    a, b = S(n, (3.5, 12.5), (4.5, 15.5))
    return [Part(rrect(a, a, b, b, 0.5), name="box", closed=True)]


@glyph("ChromeRestore", "restore the window (caption button)", small=True, styles=("regular",))
def chrome_restore(n):
    if n == 16:
        front, back = (3.5, 5.5, 10.5, 12.5), Path().M(5.5, 3.5).H(12).A(0.5, 12.5, 4).V(10.5).s()
    else:
        front, back = (4.5, 6.5, 13.5, 15.5), Path().M(6.5, 4.5).H(15).A(0.5, 15.5, 5).V(13.5).s()
    return [Part(rrect(*front, 0.5), name="front", closed=True), Part(back, name="back")]


glyph("ChromeBack", "go back (caption bar)", styles=("regular",))(lambda n: back(n))


def corners(n, inward):
    e, a = (1.5, n - 1.5), (5.5 if n == 16 else 6.5)
    lo, hi = e
    out = []
    for cx, cy, sx, sy in ((lo, lo, 1, 1), (hi, lo, -1, 1), (hi, hi, -1, -1), (lo, hi, 1, -1)):
        k = a - 1.5
        if inward:
            px, py = cx + sx * k, cy + sy * k
            pts = [(cx, py), (px, py), (px, cy)]
        else:
            pts = [(cx, cy + sy * k), (cx, cy), (cx + sx * k, cy)]
        out.append(Part(poly(pts), name=f"c{len(out)}"))
    return out


glyph("FullScreen", "full screen", styles=("regular",))(lambda n: corners(n, False))
glyph("BackToWindow", "leave full screen", styles=("regular",))(lambda n: corners(n, True))


def pin_parts(n, acc):
    if n == 16:
        pts, needle = [(3.5, 1.5), (11.5, 1.5), (11.5, 2.5), (9.5, 4.5), (9.5, 7.5), (12.5, 10.5), (2.5, 10.5), (5.5, 7.5), (5.5, 4.5), (3.5, 2.5)], (7.5, 10.5, 14.5)
    else:
        pts, needle = [(4.5, 1.5), (14.5, 1.5), (14.5, 2.5), (12.5, 4.5), (12.5, 9.5), (16.5, 13.5), (2.5, 13.5), (6.5, 9.5), (6.5, 4.5), (4.5, 2.5)], (9.5, 13.5, 18.5)
    return [Part(poly(pts, closed=True), name="head", fill=True, closed=True, join=("needle",)),
            Part(Path().M(needle[0], needle[1]).V(needle[2]).s(), name="needle", acc=acc, join=("head",))]


glyph("Pin", "pin", styles=("regular", "filled", "accent"))(lambda n: pin_parts(n, True))


@glyph("Unpin", "unpin", styles=("regular", "filled", "accent"))
def unpin(n):
    e = n - 1.5
    return pin_parts(n, False) + [Part(Path().M(1.5, 1.5).L(e, e).s(), name="slash", gap=True, acc=True)]


@glyph("NewWindow", "open a new window", styles=("regular", "filled", "accent"))
def new_window(n):
    if n == 16:
        win, c, k = (1.5, 4.5, 11.5, 14.5), (12.5, 3.5), 2
    else:
        win, c, k = (1.5, 5.5, 14.5, 18.5), (15.5, 4.5), 3
    plus = Path().M(c[0], c[1] - k).V(c[1] + k).M(c[0] - k, c[1]).H(c[0] + k).s()
    bar = win[1] + 3
    return [Part(rrect(*win, 0.5), name="win", fill=True, closed=True),
            Part(Path().M(win[0], bar).H(win[2]).s(), name="bar", inner=True, join=("win",),
                 knock_d=Path().M(win[0] + 0.5, bar - 1.5).H(win[2] - 0.5).V(bar + 0.5).H(win[0] + 0.5).Z().s(), knock_solid=True),
            Part(plus, name="plus", gap=True, acc=True)]


@glyph("OpenInNewWindow", "open in a new window", styles=("regular", "accent"))
def open_new(n):
    if n == 16:
        frame = poly([(6.5, 1.5), (1.5, 1.5), (1.5, 14.5), (14.5, 14.5), (14.5, 9.5)], r=0.5)
        shaft, hd = ((7.5, 8.5), (14.5, 1.5)), [(9.5, 1.5), (14.5, 1.5), (14.5, 6.5)]
    else:
        frame = poly([(8.5, 1.5), (1.5, 1.5), (1.5, 18.5), (18.5, 18.5), (18.5, 11.5)], r=0.5)
        shaft, hd = ((9.5, 10.5), (18.5, 1.5)), [(12.5, 1.5), (18.5, 1.5), (18.5, 7.5)]
    return [Part(frame, name="frame"), Part(poly(list(shaft)), name="shaft", acc=True, join=("head",)),
            Part(poly(hd), name="head", acc=True, join=("shaft",))]


@glyph("TaskView", "task view: an overview of open windows")
def task_view(n):
    back, front = S(n, ((1.5, 2.5, 10.5, 9.5), (5.5, 6.5, 14.5, 13.5)), ((1.5, 2.5, 13.5, 11.5), (6.5, 8.5, 18.5, 17.5)))
    return [Part(rrect(*back, 0.5), name="back", fill=True, closed=True),
            Part(rrect(*front, 0.5), name="front", fill=True, closed=True, gap=True)]


@glyph("Remove", "remove (minus)", styles=("regular",))
def remove(n):
    m = mid(n)
    return [Part(Path().M(1.5, m).H(n - 2.5).s(), name="bar")]


@glyph("Delete", "delete (a bin)")
def delete(n):
    if n == 16:
        lid, hnd, bx, by, ribs = (4.5, 1.5, 14.5), [(5.5, 4.5), (5.5, 1.5), (10.5, 1.5), (10.5, 4.5)], (3.5, 12.5), 14.5, ((6.5, 9.5), 7.5, 11.5)
    else:
        lid, hnd, bx, by, ribs = (5.5, 1.5, 18.5), [(6.5, 5.5), (6.5, 1.5), (13.5, 1.5), (13.5, 5.5)], (4.5, 15.5), 18.5, ((8.5, 11.5), 8.5, 15.5)
    y, a, b = lid
    binp = poly([(bx[0], y), (bx[0], by), (bx[1], by), (bx[1], y)], r=0.5)
    out = [Part(Path().M(a, y).H(b).s(), name="lid", join=("bin", "handle")),
           Part(poly(hnd, r=0.5), name="handle", join=("lid",)),
           Part(binp, name="bin", fill=True, join=("lid",))]
    for i, x in enumerate(ribs[0]):
        kx = x - 0.5 if i == 0 else x + 0.5
        out.append(Part(Path().M(x, ribs[1]).V(ribs[2]).s(), name=f"rib{i}", inner=True, knock_w=2,
                        knock_d=Path().M(kx, ribs[1]).V(ribs[2]).s()))
    return out


def _inset(a, b, k):
    """The segment a-b shortened by k at each end."""
    d = math.dist(a, b)
    ux, uy = (b[0] - a[0]) / d, (b[1] - a[1]) / d
    return [(a[0] + ux * k, a[1] + uy * k), (b[0] - ux * k, b[1] - uy * k)]


@glyph("Edit", "edit (a pencil)", styles=("regular", "filled", "accent"))
def edit(n):
    if n == 16:
        barrel, nib, fer = [(4.5, 8.5), (11.5, 1.5), (14.5, 4.5), (7.5, 11.5)], [(4.5, 8.5), (7.5, 11.5), (1, 15)], ((9.5, 3.5), (12.5, 6.5))
    else:
        barrel, nib, fer = [(4.5, 11.5), (14.5, 1.5), (18.5, 5.5), (8.5, 15.5)], [(4.5, 11.5), (8.5, 15.5), (1, 19)], ((11.5, 4.5), (15.5, 8.5))
    return [Part(poly(barrel, closed=True), name="barrel", fill=True, closed=True, join=("nib", "ferrule")),
            Part(poly(nib, closed=True), role="solid", name="nib", acc=True, join=("barrel",)),
            Part(poly(list(fer)), name="ferrule", inner=True, w=1.0, join=("barrel",), knock_w=1.5),
            ]


def floppy(n, label_acc=True):
    if n == 16:
        pts, shut, kshut, label = [(1.5, 1.5), (11.5, 1.5), (14.5, 4.5), (14.5, 14.5), (1.5, 14.5)], [(4.5, 1.5), (4.5, 4.5), (10.5, 4.5), (10.5, 1.5)], [(4, 3), (11, 3), (11, 5), (4, 5)], (4.5, 8.5, 11.5, 12.5)
    else:
        pts, shut, kshut, label = [(1.5, 1.5), (14.5, 1.5), (18.5, 5.5), (18.5, 18.5), (1.5, 18.5)], [(5.5, 1.5), (5.5, 6.5), (13.5, 6.5), (13.5, 1.5)], [(5, 3), (14, 3), (14, 7), (5, 7)], (5.5, 10.5, 14.5, 16.5)
    return [Part(poly(pts, closed=True, r={0: 0.5, 3: 0.5, 4: 0.5}), name="body", fill=True, closed=True, join=("shutter",)),
            Part(poly(shut), name="shutter", inner=True, join=("body",), knock_d=poly(kshut, closed=True), knock_solid=True),
            Part(rrect(*label, 0.5), name="label", inner=True, acc=label_acc, closed=True)]


glyph("Save", "save", styles=("regular", "filled", "accent"))(lambda n: floppy(n))


@glyph("SaveAs", "save as", styles=("regular", "filled", "accent"))
def save_as(n):
    pen, nib = S(n, ([(8.5, 14.5), (9.5, 11.5), (12.5, 8.5), (14.5, 10.5), (11.5, 13.5)], [(9.5, 11.5), (11.5, 13.5), (8.5, 14.5)]),
                 ([(10.5, 18.5), (11.5, 14.5), (15.5, 10.5), (18.5, 13.5), (14.5, 17.5)], [(11.5, 14.5), (14.5, 17.5), (10.5, 18.5)]))
    return floppy(n, label_acc=False) + [
        Part(poly(pen, closed=True), name="pen", fill=True, closed=True, gap=True, acc=True, join=("nib",)),
        Part(poly(nib, closed=True), role="solid", name="nib", acc=True, join=("body", "label")),
        Part(poly([nib[0], nib[1]]), name="seam", hole=True, only="filled")]


@glyph("Cut", "cut (scissors)", styles=("regular", "accent"))
def cut(n):
    if n == 16:
        r1, r2, e1, e2 = (4.5, 12.5, 2.0), (11.5, 12.5, 2.0), (11.5, 1.5), (4.5, 1.5)
    else:
        r1, r2, e1, e2 = (5, 16, 2.5), (15, 16, 2.5), (14, 1.5), (6, 1.5)
    s1 = (r1[0] + r1[2] * math.cos(math.radians(-70)), r1[1] + r1[2] * math.sin(math.radians(-70)))
    s2 = (r2[0] + r2[2] * math.cos(math.radians(-110)), r2[1] + r2[2] * math.sin(math.radians(-110)))
    return [Part(poly([s1, e1]), name="b1", acc=True, join=("r1",)),
            Part(poly([s2, e2]), name="b2", acc=True, gap=True, gap_w=1.5, join=("r2",)),
            Part(circle(*r1), name="r1", closed=True, join=("b1",)), Part(circle(*r2), name="r2", closed=True, join=("b2",))]


@glyph("Paste", "paste (clipboard)", styles=("regular", "filled", "accent"))
def paste(n):
    board, clip = S(n, ((1.5, 3.5, 14.5, 14.5), (5.5, 1.5, 10.5, 4.5)), ((1.5, 3.5, 18.5, 18.5), (6.5, 1.5, 13.5, 5.5)))
    return [Part(rrect(*board, 0.5), name="board", fill=True, closed=True),
            Part(rrect(*clip, 0.5), name="clip", fill=True, closed=True, gap=True, acc=True)]


def undo_parts(n, redo):
    if n == 16:
        top, cx, r, bot, hd = 5.5, 10, 4.5, (14.5, 5.5), [(4.5, 2.5), (1.5, 5.5), (4.5, 8.5)]
    else:
        top, cx, r, bot, hd = 6.5, 12.5, 6.0, (18.5, 6.5), [(5.5, 2.5), (1.5, 6.5), (5.5, 10.5)]
    p = Path().M(1.5, top).H(cx).A(r, cx, bot[0]).H(bot[1]).s()
    parts = [Part(p, name="hook", join=("head",)), Part(poly(hd), name="head", join=("hook",))]
    if redo:
        pr = Path().M(n - 1.5, top).H(n - cx).A(r, n - cx, bot[0], sweep=0).H(n - bot[1]).s()
        parts = [Part(pr, name="hook", join=("head",)), Part(poly(flipx(hd, n)), name="head", join=("hook",))]
    return parts


glyph("Undo", "undo", styles=("regular",))(lambda n: undo_parts(n, False))
glyph("Redo", "redo", styles=("regular",))(lambda n: undo_parts(n, True))


@glyph("Rename", "rename", styles=("regular", "accent"))
def rename(n):
    if n == 16:
        field = poly([(9.5, 4.5), (1.5, 4.5), (1.5, 11.5), (9.5, 11.5)], r=0.5)
        x, y0, y1, a, b = 12.5, 1.5, 14.5, 10.5, 14.5
    else:
        field = poly([(11.5, 5.5), (1.5, 5.5), (1.5, 14.5), (11.5, 14.5)], r=0.5)
        x, y0, y1, a, b = 15.5, 1.5, 18.5, 13.5, 17.5
    beam = Path().M(x, y0).V(y1).M(a, y0).H(b).M(a, y1).H(b).s()
    return [Part(field, name="field"), Part(beam, name="beam", acc=True)]


@glyph("Share", "share", styles=("regular", "accent"))
def share(n):
    m = mid(n)
    if n == 16:
        tray = poly([(1.5, 8.5), (1.5, 14.5), (13.5, 14.5), (13.5, 8.5)], r=0.5)
        shaft, hd = (2.5, 10.5), [(4.5, 4.5), (m, 1.5), (10.5, 4.5)]
    else:
        tray = poly([(1.5, 10.5), (1.5, 18.5), (17.5, 18.5), (17.5, 10.5)], r=0.5)
        shaft, hd = (2.5, 13.5), [(5.5, 5.5), (m, 1.5), (13.5, 5.5)]
    return [Part(tray, name="tray"), Part(Path().M(m, shaft[0]).V(shaft[1]).s(), name="shaft", acc=True, join=("head",)),
            Part(poly(hd), name="head", acc=True, join=("shaft",))]


def circ_arrow(cx, cy, r, a0, a1, size, at_end=True):
    """An arc from a0 clockwise to a1 with an arrowhead at its end, pointing along the travel."""
    th = math.radians(a1 if at_end else a0)
    tip = (cx + r * math.cos(th), cy + r * math.sin(th))
    d = (-math.sin(th), math.cos(th)) if at_end else (math.sin(th), -math.cos(th))
    return arc(cx, cy, r, a0, a1), head(tip, d, size)


def ring_arrow(cx, cy, r, quarters, cw, k, top=True, run=None, stub=0.0, name="arc", hname="head", acc=False, hacc=False):
    """An open ring that ends at its top (or bottom) point, runs straight on for run units (default k), and
    ends in a standard 45-degree head of k pixels. The run keeps the head clear of the curve, and the head
    stays on pixel centres because it points along an axis: a head set on the curve itself, at whatever angle
    the tangent has there, blurs into the ring at 16 px. The ring starts quarters x 90 degrees back, at a
    side point where its tangent is vertical, so its free end is a solid pixel column too (cx +- r must be a
    pixel centre); stub adds a straight vertical lead-in there. cw: the ring travels clockwise on screen."""
    run = k if run is None else run
    end_a = 270 if top else 90
    sgn = (1 if cw else -1) * (1 if top else -1)        # +1: the head points right, -1: left
    a0 = (end_a - 90 * quarters if cw else end_a + 90 * quarters) % 360
    p0 = (cx + r * round(math.cos(math.radians(a0))), cy + r * round(math.sin(math.radians(a0))))
    ey = cy - r if top else cy + r
    tip = (cx + sgn * run, ey)
    ring = Path()
    if stub:
        # the lead-in comes from the side away from the head end, along the vertical tangent
        ring.M(p0[0], p0[1] + (stub if top else -stub)).V(p0[1])
    else:
        ring.M(*p0)
    # the run stops one pixel short of the tip: the head alone draws the tip, so in Accent it is pure accent
    ring.A(r, cx, ey, large=1 if quarters > 2 else 0, sweep=1 if cw else 0).H(tip[0] - sgn)
    hd = [(tip[0] - sgn * k, ey - k), tip, (tip[0] - sgn * k, ey + k)]
    return [Part(ring.s(), name=name, acc=acc, join=(hname,)), Part(poly(hd), name=hname, acc=hacc, join=(name,))]


@glyph("Sync", "sync", styles=("regular", "accent"))
def sync(n):
    # two half rings, each ending in a straight run and a head: top one pointing right, bottom one left
    # centre on a whole pixel so the ring sides are pixel columns; the k + 0.5 run puts the heads on pixel centres
    c, r, k = S(n, (8, 4.5, 2), (10, 5.5, 3))
    return (ring_arrow(c, c, r, 1, True, k, top=True, run=k + 0.5, stub=1.5, name="a1", hname="h1", hacc=True)
            + ring_arrow(c, c, r, 1, True, k, top=False, run=k + 0.5, stub=1.5, name="a2", hname="h2"))


@glyph("Refresh", "refresh: a clockwise ring whose head points right at the top", styles=("regular", "accent"))
def refresh(n):
    (cx, cy), r, k, run = S(n, ((7.5, 9.5), 5.0, 3, 3), ((10, 12), 6.5, 4, 4.5))
    return ring_arrow(cx, cy, r, 3, True, k, run=run, hacc=True)


def updown(n, up):
    m = mid(n)
    if n == 16:
        base_y, sh, hd = (1.5 if up else 14.5), ((5.5, 14.5) if up else (1.5, 10.5)), ([(3.5, 9.5), (m, 5.5), (11.5, 9.5)] if up else [(3.5, 6.5), (m, 10.5), (11.5, 6.5)])
    else:
        base_y, sh, hd = (1.5 if up else 18.5), ((6.5, 18.5) if up else (1.5, 13.5)), ([(4.5, 11.5), (m, 6.5), (14.5, 11.5)] if up else [(4.5, 8.5), (m, 13.5), (14.5, 8.5)])
    return [Part(Path().M(1.5, base_y).H(n - 2.5).s(), name="base"),
            Part(Path().M(m, sh[0]).V(sh[1]).s(), name="shaft", acc=True, join=("head",)),
            Part(poly(hd), name="head", acc=True, join=("shaft",))]


glyph("Download", "download", styles=("regular", "accent"))(lambda n: updown(n, False))
glyph("Upload", "upload", styles=("regular", "accent"))(lambda n: updown(n, True))


@glyph("Filter", "filter (funnel)")
def filt(n):
    pts = S(n, [(1.5, 1.5), (14.5, 1.5), (9.5, 8.5), (9.5, 14.5), (6.5, 12.5), (6.5, 8.5)],
            [(1.5, 1.5), (18.5, 1.5), (11.5, 10.5), (11.5, 18.5), (8.5, 16.5), (8.5, 10.5)])
    return [Part(poly(pts, closed=True, r={0: 0.5, 1: 0.5}), name="funnel", fill=True, closed=True)]


@glyph("Sort", "sort", styles=("regular",))
def sort(n):
    if n == 16:
        l, lh, r_, rh = (4.5, 1.5, 14.5), [(1.5, 4.5), (4.5, 1.5), (7.5, 4.5)], (11.5, 1.5, 14.5), [(8.5, 11.5), (11.5, 14.5), (14.5, 11.5)]
    else:
        l, lh, r_, rh = (5.5, 1.5, 18.5), [(1.5, 5.5), (5.5, 1.5), (9.5, 5.5)], (14.5, 1.5, 18.5), [(10.5, 14.5), (14.5, 18.5), (18.5, 14.5)]
    return [Part(Path().M(l[0], l[1]).V(l[2]).s(), name="ls", join=("lh",)), Part(poly(lh), name="lh", join=("ls",)),
            Part(Path().M(r_[0], r_[1]).V(r_[2]).s(), name="rs", join=("rh",)), Part(poly(rh), name="rh", join=("rs",))]


def zoom(n, plus):
    if n == 16:
        c, r, hs, he, k = 6.5, 5.0, 10.5, 14.5, 2
    else:
        c, r, hs, he, k = 7.5, 6.0, 11.5, 18.5, 2
    out = [Part(circle(c, c, r), name="lens", fill=True, closed=True, join=("handle",)),
           Part(Path().M(hs, hs).L(he, he).s(), name="handle", join=("lens",)),
           Part(Path().M(c - k, c).H(c + k).s(), name="h", inner=True, acc=True, join=("v",))]
    if plus:
        out.append(Part(Path().M(c, c - k).V(c + k).s(), name="v", inner=True, acc=True, join=("h",)))
    return out


glyph("ZoomIn", "zoom in", styles=("regular", "filled", "accent"))(lambda n: zoom(n, True))
glyph("ZoomOut", "zoom out", styles=("regular", "filled", "accent"))(lambda n: zoom(n, False))


@glyph("Print", "print", styles=("regular", "filled", "accent"))
def prnt(n):
    if n == 16:
        top, body, paper = [(3.5, 4.5), (3.5, 1.5), (12.5, 1.5), (12.5, 4.5)], [(2.5, 11.5), (1.5, 11.5), (1.5, 4.5), (14.5, 4.5), (14.5, 11.5), (13.5, 11.5)], (4.5, 8.5, 11.5, 14.5)
    else:
        top, body, paper = [(4.5, 5.5), (4.5, 1.5), (15.5, 1.5), (15.5, 5.5)], [(3.5, 14.5), (1.5, 14.5), (1.5, 5.5), (18.5, 5.5), (18.5, 14.5), (16.5, 14.5)], (5.5, 10.5, 14.5, 18.5)
    return [Part(poly(top), name="top", join=("body",)), Part(poly(body, r=0.5), name="body", join=("top",)),
            Part(rrect(*paper, 0.5), name="paper", fill=True, closed=True, acc=True)]


@glyph("Send", "send (a paper plane)", styles=("regular", "filled", "accent"))
def send(n):
    m = mid(n)
    pts, k = S(n, ([(1.1, 1.1), (15.3, m), (1.1, 13.9), (3.5, m)], 8.5), ([(1.1, 1.1), (19.3, m), (1.1, 17.9), (4.5, m)], 10.5))
    return [Part(poly(pts, closed=True, r=0.5), name="plane", fill=True, closed=True, join=("keel",)),
            Part(Path().M(pts[3][0], m).H(k).s(), name="keel", inner=True, acc=True, join=("plane",),
                 knock_d=Path().M(pts[3][0] - 1, m).H(k).s())]


@glyph("Link", "link", styles=("regular", "accent"))
def link(n):
    m = mid(n)
    if n == 16:
        y0, y1, r, a, b, bar = 4.5, 10.5, 3.0, 6.5, 9.5, (5.5, 10.5)
    else:
        y0, y1, r, a, b, bar = 5.5, 13.5, 4.0, 8.5, 11.5, (6.5, 13.5)
    left = Path().M(a, y0).H(1.5 + r).A(r, 1.5 + r, y1, sweep=0).H(a).s()
    right = Path().M(b, y0).H(n - 1.5 - r).A(r, n - 1.5 - r, y1).H(b).s()
    return [Part(left, name="l"), Part(right, name="r"), Part(Path().M(bar[0], m).H(bar[1]).s(), name="bar", acc=True)]


@glyph("Attach", "attach (paper clip)", styles=("regular",))
def attach(n):
    if n == 16:
        p = Path().M(4.5, 6.5).V(11.5).A(3, 10.5, 11.5, sweep=0).V(3.5).A(2, 6.5, 3.5, sweep=0).V(10.5).A(1, 8.5, 10.5, sweep=0).V(5.5).s()
    else:
        p = Path().M(5.5, 8.5).V(14.5).A(4, 13.5, 14.5, sweep=0).V(4.5).A(2.5, 8.5, 4.5, sweep=0).V(13.5).A(1.5, 10.5, 13.5, sweep=0).V(6.5).s()
    return [Part(p, name="clip")]


@glyph("Tag", "a tag, a label", styles=("regular", "filled", "accent"))
def tag(n):
    pts, hole = S(n, ([(1.5, 1.5), (8.5, 1.5), (14.5, 7.5), (7.5, 14.5), (1.5, 8.5)], (5.5, 5.5, 2.0)),
                  ([(1.5, 1.5), (10.5, 1.5), (18.5, 9.5), (9.5, 18.5), (1.5, 10.5)], (6.5, 6.5, 2.0)))
    return [Part(poly(pts, closed=True, r={0: 0.5}), name="tag", fill=True, closed=True),
            Part(circle(*hole), name="hole", inner=True, acc=True, closed=True, knock_solid=True)]


@glyph("Flag", "a flag", styles=("regular", "filled", "accent"))
def flag(n):
    if n == 16:
        pole, pts = (2.5, 1.5, 14.5), [(2.5, 1.5), (13.5, 1.5), (10.5, 5.5), (13.5, 9.5), (2.5, 9.5)]
    else:
        pole, pts = (2.5, 1.5, 18.5), [(2.5, 1.5), (17.5, 1.5), (13.5, 6.5), (17.5, 11.5), (2.5, 11.5)]
    # the pole starts under the flag: the flag's own left edge is the pole above that, so Accent is pure accent
    return [Part(Path().M(pole[0], pts[-1][1]).V(pole[2]).s(), name="pole", join=("flag",)),
            Part(poly(pts, closed=True, r={1: 0.5, 3: 0.5}), name="flag", fill=True, closed=True, acc=True, join=("pole",))]


def heart_path(n, solid=False):
    if n == 16:
        cl, cr, r, tipy = ((4.6, 5.4), (11.4, 5.4), 3.6, 15.0) if solid else ((5, 5.5), (11, 5.5), 3.5, 14.5)
    else:
        cl, cr, r, tipy = ((5.6, 6.4), (14.4, 6.4), 4.6, 19.0) if solid else ((6, 6.5), (14, 6.5), 4.5, 18.5)
    P = (n / 2, tipy)

    def tangent(C, side):
        dx, dy = P[0] - C[0], P[1] - C[1]
        d = math.hypot(dx, dy)
        base = math.atan2(dy, dx)
        off = math.acos(r / d)
        a = base - off * side
        return (C[0] + r * math.cos(a), C[1] + r * math.sin(a))
    tl, tr = tangent(cl, -1), tangent(cr, 1)
    h = (cr[0] - cl[0]) / 2
    cusp = (n / 2, cl[1] - math.sqrt(max(r * r - h * h, 0)))
    return Path().M(*P).L(*tl).A(r, *cusp, large=1).A(r, *tr, large=1).Z().s()


glyph("Heart", "a heart: like, love")(lambda n: [Part(heart_path(n), name="heart", fill=True, closed=True)])
glyph("HeartFill", "a filled heart", styles=("regular",))(lambda n: [Part(heart_path(n, solid=True), role="solid", name="heart")])


@glyph("Like", "like (thumbs up)")
def like(n):
    if n == 16:
        cuff, hand = (1.5, 6.5, 4.5, 14.5), [(6.5, 6.5), (8.5, 1.5), (10.5, 1.5), (10.5, 5.5), (13.5, 5.5), (14.5, 7.5), (12.5, 14.5), (6.5, 14.5)]
    else:
        cuff, hand = (1.5, 8.5, 4.5, 18.5), [(6.5, 8.5), (9.5, 1.5), (11.5, 1.5), (11.5, 6.5), (16.5, 6.5), (18.5, 9.5), (15.5, 18.5), (6.5, 18.5)]
    return [Part(rrect(*cuff, 0.5), name="cuff", fill=True, closed=True),
            Part(poly(hand, closed=True, r={1: 0.5, 2: 0.5, 4: 0.5, 5: 0.5, 6: 0.5}), name="hand", fill=True, closed=True)]


glyph("View", "view (an eye)", styles=("regular", "filled", "accent"))(lambda n: eye(n))


@glyph("Hide", "hide (an eye struck through)", styles=("regular", "filled", "accent"))
def hide(n):
    e = n - 1.5
    return eye(n, slash=True) + [Part(Path().M(1.5, 1.5).L(e, e).s(), name="slash", gap=True, acc=True)]


def sel_frame(n):
    e0, e1 = 1.5, n - 1.5
    k = 3 if n == 16 else 4
    out = []
    for cx, cy, sx, sy in ((e0, e0, 1, 1), (e1, e0, -1, 1), (e1, e1, -1, -1), (e0, e1, 1, -1)):
        out.append(Part(poly([(cx, cy + sy * k), (cx, cy), (cx + sx * k, cy)]), name=f"c{len(out)}"))
    a, b = (6.5, 9.5) if n == 16 else (8.5, 11.5)
    for i, (x0, y0, x1, y1) in enumerate(((a, e0, b, e0), (a, e1, b, e1), (e0, a, e0, b), (e1, a, e1, b))):
        out.append(Part(Path().M(x0, y0).L(x1, y1).s(), name=f"dash{i}"))
    return out


@glyph("SelectAll", "select all", styles=("regular", "accent"))
def select_all(n):
    pts = S(n, [(4.5, 8.5), (6.5, 10.5), (11.5, 5.5)], [(5.5, 10.5), (8.5, 13.5), (14.5, 7.5)])
    return sel_frame(n) + [Part(poly(pts), name="check", acc=True)]


@glyph("ClearSelection", "clear the selection", styles=("regular", "accent"))
def clear_sel(n):
    a, b = S(n, (5.5, 10.5), (6.5, 13.5))
    return sel_frame(n) + [Part(Path().M(a, a).L(b, b).s(), name="x1", acc=True, join=("x2",)),
                           Part(Path().M(b, a).L(a, b).s(), name="x2", acc=True, join=("x1",))]


def lock_parts(n, open_):
    if n == 16:
        bodyr, sx, top, r, hole = (2.5, 7.5, 13.5, 14.5), (4.5, 11.5), 5.0, 3.5, (7, 10, 9, 12)
    else:
        bodyr, sx, top, r, hole = (2.5, 9.5, 17.5, 18.5), (5.5, 14.5), 6.0, 4.5, (9, 13, 11, 15)
    y_end = bodyr[1] if not open_ else top + 0.5
    shackle = Path().M(sx[0], bodyr[1]).V(top).A(r, sx[1], top).V(y_end).s()
    return [Part(rrect(*bodyr, 0.5), name="body", fill=True, closed=True, join=("shackle",)),
            Part(shackle, name="shackle", acc=open_, join=("body",)),
            Part(rrect(*hole, 0.5), role="solid", inner=True, acc=not open_, name="keyhole")]


glyph("Lock", "locked", styles=("regular", "filled", "accent"))(lambda n: lock_parts(n, False))
glyph("Unlock", "unlocked", styles=("regular", "filled", "accent"))(lambda n: lock_parts(n, True))


@glyph("Shield", "a shield: security, protection")
def shield(n):
    if n == 16:
        p = Path().M(8, 1.5).L(13.5, 3.5).V(8).C(13.5, 11.5, 11, 13.5, 8, 14.5).C(5, 13.5, 2.5, 11.5, 2.5, 8).V(3.5).Z().s()
    else:
        p = Path().M(10, 1.5).L(17.5, 4.5).V(10).C(17.5, 14.5, 14, 17, 10, 18.5).C(6, 17, 2.5, 14.5, 2.5, 10).V(4.5).Z().s()
    return [Part(p, name="shield", fill=True, closed=True)]


@glyph("Permissions", "permissions (a key)", styles=("regular", "accent"))
def permissions(n):
    if n == 16:
        bow, blade, t1, t2 = (5, 11, 3.5), ((7.5, 8.5), (14.5, 1.5)), ((11.5, 4.5), (13.5, 6.5)), ((9.5, 6.5), (11.5, 8.5))
    else:
        bow, blade, t1, t2 = (6, 14, 4.5), ((9.5, 10.5), (18.5, 1.5)), ((14.5, 5.5), (16.5, 7.5)), ((12.5, 7.5), (14.5, 9.5))
    return [Part(circle(*bow), name="bow", closed=True, join=("blade",)),
            Part(poly(list(blade)), name="blade", acc=True, join=("bow", "t1", "t2")),
            Part(poly(list(t1)), name="t1", acc=True, join=("blade",)), Part(poly(list(t2)), name="t2", acc=True, join=("blade",))]


@glyph("Help", "help (a question in a circle)", styles=("regular", "filled", "accent"))
def help_(n):
    parts = unknown(n)
    for p in parts[1:]:
        p.acc = True
    return parts


@glyph("Warning", "warning. A status glyph: by Brand's rule its symbol may be 2 px")
def warning(n):
    if n == 16:
        tri, stem, dot = [(8, 1.5), (14.75, 14.5), (1.25, 14.5)], (7, 6, 9, 10), (8, 12, 1)
    else:
        tri, stem, dot = [(10, 1.5), (18.75, 18.5), (1.25, 18.5)], (9, 7, 11, 13), (10, 16, 1)
    return [Part(poly(tri, closed=True, r=0.5), name="tri", fill=True, closed=True),
            Part(rrect(*stem, 0.25), role="solid", inner=True, name="stem"),
            Part(circle(*dot), role="solid", inner=True, name="dot")]


@glyph("Error", "error")
def error(n):
    c, r = (8, 6.5) if n == 16 else (10, 8.5)
    a, b = (5.5, 10.5) if n == 16 else (6.5, 13.5)
    return [Part(circle(c, c, r), name="ring", fill=True, closed=True),
            Part(Path().M(a, a).L(b, b).s(), name="x1", inner=True, join=("x2",)),
            Part(Path().M(b, a).L(a, b).s(), name="x2", inner=True, join=("x1",))]


@glyph("Completed", "completed, success", styles=("regular", "filled", "accent"))
def completed(n):
    c, r = (8, 6.5) if n == 16 else (10, 8.5)
    pts = [(4.5, 8.5), (6.5, 10.5), (11.5, 5.5)] if n == 16 else [(5.5, 10.5), (8.5, 13.5), (14.5, 7.5)]
    return [Part(circle(c, c, r), name="ring", fill=True, closed=True), Part(poly(pts), name="check", inner=True, acc=True)]


@glyph("Important", "important (exclamation)", styles=("regular",))
def important(n):
    if n == 16:
        return [Part(Path().M(7.5, 1.5).V(11.5).s(), name="stem"), Part(rrect(7, 14, 8, 15, 0), role="solid", name="dot")]
    return [Part(Path().M(9.5, 1.5).V(14.5).s(), name="stem"), Part(rrect(9, 18, 10, 19, 0), role="solid", name="dot")]


@glyph("Clock", "a clock, time", styles=("regular", "filled", "accent"))
def clock(n):
    c, r = (8, 6.5) if n == 16 else (10, 8.5)
    hands = [(7.5, 4.5), (7.5, 8.5), (10.5, 8.5)] if n == 16 else [(9.5, 5.5), (9.5, 10.5), (13.5, 10.5)]
    return [Part(circle(c, c, r), name="face", fill=True, closed=True), Part(poly(hands), name="hands", inner=True, acc=True)]


@glyph("History", "history (a clock turning back)", styles=("regular", "accent"))
def history(n):
    # anticlockwise ring whose head points left at the top; the hands sit at the ring centre
    (cx, cy), r, k, run = S(n, ((8, 9), 5.5, 2, 2.5), ((10.5, 11.5), 7.0, 3, 3))
    hands = S(n, [(7.5, 7.5), (7.5, 9.5), (10.5, 9.5)], [(10.5, 10.5), (10.5, 12.5), (13.5, 12.5)])
    return ring_arrow(cx, cy, r, 3, False, k, run=run, hacc=True) + [Part(poly(hands), name="hands")]


# ---------------------------------------------------------------- batch 5: Settings and system
from core import ellipse


def tangent_pts(P, C, r):
    """The two tangent points from P to the circle (C, r), as (left, right) seen from P."""
    dx, dy = P[0] - C[0], P[1] - C[1]
    d = math.hypot(dx, dy)
    base = math.atan2(dy, dx)
    off = math.acos(r / d)
    a1, a2 = base + off, base - off
    return (C[0] + r * math.cos(a1), C[1] + r * math.sin(a1)), (C[0] + r * math.cos(a2), C[1] + r * math.sin(a2))


def monitor_glyph(n, base_half):
    scr, by = S(n, ((1.5, 2.5, 14.5, 11.5), 13.5), ((1.5, 2.5, 18.5, 14.5), 17.5))
    c = n / 2
    return [Part(rrect(*scr, 0.5), name="screen", fill=True, closed=True),
            # ends on pixel centres either side of the whole-pixel centre, so the stand is symmetric and crisp
            Part(Path().M(c - base_half + 0.5, by).H(c + base_half - 0.5).s(), name="base")]


glyph("System", "the system: a monitor")(lambda n: monitor_glyph(n, 3 if n == 16 else 4))
glyph("TVMonitor", "a display, a TV")(lambda n: monitor_glyph(n, 5 if n == 16 else 6))


@glyph("Devices", "devices: a screen and a phone")
def devices(n):
    a, b = S(n, ((1.5, 2.5, 10.5, 12.5), (11.5, 5.5, 14.5, 14.5)), ((1.5, 1.5, 13.5, 13.5), (14.5, 7.5, 18.5, 18.5)))
    return [Part(rrect(*a, 0.5), name="screen", fill=True, closed=True), Part(rrect(*b, 0.5), name="phone", fill=True, closed=True, gap=True)]


@glyph("Personalize", "personalise (a paint palette)", styles=("regular", "filled", "accent"))
def personalize(n):
    if n == 16:
        C, R, B, rb, wells = (8, 8), 6.5, (13, 13), 3.5, [(5, 6), (8, 4), (11, 6), (5, 10)]
    else:
        C, R, B, rb, wells = (10, 10), 8.5, (16, 16), 4.5, [(6, 7), (10, 5), (14, 7), (6, 12)]
    p1 = circle_isect(C, R, B, rb, upper=True)
    p2 = circle_isect(C, R, B, rb, upper=False)
    if p1[0] < p2[0]:
        p1, p2 = p2, p1
    palette = Path().M(*p1).A(R, *p2, large=1, sweep=0).A(rb, *p1, sweep=1).Z().s()
    out = [Part(palette, name="palette", fill=True, closed=True)]
    out += [Part(circle(x, y, 1.0), role="solid", inner=True, acc=True, name=f"well{i}") for i, (x, y) in enumerate(wells)]
    return out


@glyph("AllApps", "all apps", styles=("regular", "filled", "accent"))
def all_apps(n):
    k = S(n, ((1.5, 6.5), (9.5, 14.5)), ((1.5, 8.5), (11.5, 18.5)))
    out = []
    for i, (x0, x1) in enumerate(k):
        for j, (y0, y1) in enumerate(k):
            out.append(Part(rrect(x0, y0, x1, y1, 0.5), name=f"t{i}{j}", fill=True, closed=True, acc=(i == 1 and j == 1)))
    return out


@glyph("TimeLanguage", "time and language: a globe with a clock", styles=("regular", "filled", "accent"))
def time_language(n):
    if n == 16:
        g, eq, mer, badge, hands = (6.5, 6.5, 5.0), (1.5, 11.5), (2.5, 5.0), (11.5, 11.5, 3.0), [(11.5, 10.5), (11.5, 11.5), (12.5, 11.5)]
    else:
        g, eq, mer, badge, hands = (8.5, 8.5, 7.0), (1.5, 15.5), (3.0, 7.0), (15, 15, 3.5), [(14.5, 13.5), (14.5, 15.5), (16.5, 15.5)]
    return [Part(circle(*g), name="globe", fill=True, closed=True, join=("equator", "meridian")),
            Part(Path().M(eq[0], g[1]).H(eq[1]).s(), name="equator", inner=True, join=("globe", "meridian"),
                 knock_d=Path().M(eq[0] + 1, g[1]).H(eq[1] - 1).s()),
            Part(ellipse(g[0], g[1], *mer), name="meridian", inner=True, closed=True, join=("globe", "equator"),
                 knock_d=ellipse(g[0], g[1], mer[0], mer[1] - 1.5)),   # Filled: the cut stays inside the rim, as on Globe
            Part(circle(*badge), name="clock", fill=True, closed=True, gap=True, gap_w=1.5, acc=True),
            Part(poly(hands), name="hands", inner=True, acc=True)]


@glyph("Game", "games (a controller)", styles=("regular", "filled", "accent"))
def game(n):
    if n == 16:
        body, dpad, btn = [(4.5, 2.5), (11.5, 2.5), (14.5, 10.5), (12.5, 12.5), (10.5, 10.5), (5.5, 10.5), (3.5, 12.5), (1.5, 10.5)], (6.5, 6.5, 1), (9, 5, 11, 7)
    else:
        body, dpad, btn = [(5.5, 3.5), (14.5, 3.5), (18.5, 13.5), (15.5, 15.5), (12.5, 12.5), (7.5, 12.5), (4.5, 15.5), (1.5, 13.5)], (7.5, 8.5, 1), (11, 7, 14, 10)
    cx, cy, k = dpad
    return [Part(poly(body, closed=True, r={0: 1.0, 1: 1.0}), name="body", fill=True, closed=True),
            Part(Path().M(cx, cy - k).V(cy + k).M(cx - k, cy).H(cx + k).s(), name="dpad", inner=True),
            Part(rrect(*btn, 0), role="solid", inner=True, acc=True, name="button")]


@glyph("EaseOfAccess", "accessibility", styles=("regular",))
def ease(n):
    if n == 16:
        head, arms, body, legs = (7.5, 2.5, 1.5), (6.5, 1.5, 13.5), (6.5, 9.5), [(4.5, 14.5), (10.5, 14.5)]
    else:
        head, arms, body, legs = (9.5, 2.5, 1.5), (7.5, 1.5, 17.5), (7.5, 11.5), [(5.5, 18.5), (13.5, 18.5)]
    x = head[0]
    return [Part(circle(*head), role="solid", name="head"),
            Part(Path().M(arms[1], arms[0]).H(arms[2]).s(), name="arms", join=("body",)),
            Part(Path().M(x, body[0]).V(body[1]).s(), name="body", join=("arms", "legs")),
            Part(Path().M(*legs[0]).L(x, body[1]).L(*legs[1]).s(), name="legs", join=("body",))]


@glyph("UpdateRestore", "update and restore", styles=("regular", "accent"))
def update_restore(n):
    # the Refresh ring, with the composite head size, and a down arrow (the update arriving) at its centre
    (cx, cy), r, k, run = S(n, ((8, 9), 5.5, 2, 2.5), ((9.5, 11.5), 7.0, 3, 3))
    if n == 16:
        shaft, hd = (7.5, 12.5), [(5.5, 10.5), (7.5, 12.5), (9.5, 10.5)]
    else:
        shaft, hd = (10.5, 15.5), [(7.5, 13.5), (9.5, 15.5), (11.5, 13.5)]
    ax = 7.5 if n == 16 else cx                      # the down arrow keeps a pixel column (just left of a whole-pixel centre)
    return ring_arrow(cx, cy, r, 3, True, k, run=run) + [
        Part(Path().M(ax, shaft[0]).V(shaft[1]).s(), name="shaft", acc=True, join=("dhead",)),
        Part(poly(hd), name="dhead", acc=True, join=("shaft",))]


@glyph("Bluetooth", "Bluetooth", styles=("regular",))
def bluetooth(n):
    # every arm at exactly 45 degrees, so each diagonal is a clean pixel staircase
    pts = S(n, [(4.5, 3.5), (11.5, 10.5), (7.5, 14.5), (7.5, 1.5), (11.5, 5.5), (4.5, 12.5)],
            [(5.5, 4.5), (14.5, 13.5), (9.5, 18.5), (9.5, 1.5), (14.5, 6.5), (5.5, 15.5)])
    return [Part(poly(pts), name="rune")]


@glyph("Wifi", "Wi-Fi", styles=("regular", "accent"))
def wifi(n):
    c, rs, dot = S(n, ((8, 13), (3.5, 7.0, 10.5), (8, 13, 1)), ((10, 17), (4.5, 9.0, 13.5), (10, 17, 1)))
    out = [Part(arc(c[0], c[1], r, 232, 308), name=f"w{i}") for i, r in enumerate(rs)]
    return out + [Part(circle(*dot), role="solid", name="dot", acc=True)]


def battery(n, inner, slot=None):
    body, cap = S(n, ((1.5, 3.5, 13.5, 12.5), (14, 6, 15, 10)), ((1.5, 4.5, 17.5, 15.5), (18, 8, 19, 12)))
    out = [Part(rrect(*body, 0.5), name="body", fill=True, closed=True), Part(rrect(*cap, 0), role="solid", name="cap")]
    if slot:
        x0, y0, x1, y1 = slot(n)
        out.append(Part(Path().M(x0, y0).H(x1).V(y1).H(x0).Z().s(), role="cutout", name="empty"))
    return out + inner(n)


glyph("Battery10", "battery, nearly full", styles=("regular", "filled", "accent"))(lambda n: battery(n, lambda n: [Part(rrect(*S(n, (3, 5, 11, 11), (3, 6, 15, 14)), 0), role="solid", acc=True, name="level")], slot=lambda n: S(n, (11, 5, 13, 11), (15, 6, 17, 14))))
glyph("BatteryCharging9", "battery, charging", styles=("regular", "filled", "accent"))(lambda n: battery(n, lambda n: [Part(poly(S(n, [(9.5, 5.5), (6.5, 8.5), (9.5, 8.5), (7.5, 10.5)], [(11.5, 6.5), (7.5, 10.5), (11.5, 10.5), (8.5, 13.5)])), name="bolt", inner=True, acc=True)]))


@glyph("PowerButton", "power", styles=("regular", "accent"))
def power(n):
    (cx, cy), r, line = S(n, ((7.5, 9.0), 5.5, (1.5, 7.5)), ((9.5, 11.0), 7.5, (1.5, 9.5)))
    return [Part(arc(cx, cy, r, 300, 240), name="ring"), Part(Path().M(cx, line[0]).V(line[1]).s(), name="line", acc=True)]


@glyph("Brightness", "brightness (a sun). Its rays meet on a single pixel column and row, so it follows the above-left centring rule", styles=("regular", "filled", "accent"))
def brightness(n):
    if n == 16:
        c, r, ax, dg = 7.5, 2.0, (1.5, 3.5, 11.5, 13.5), ((4.5, 2.5), (10.5, 12.5))
    else:
        c, r, ax, dg = 9.5, 3.0, (1.5, 4.5, 14.5, 17.5), ((5.5, 3.5), (13.5, 15.5))
    out = [Part(circle(c, c, r), name="sun", fill=True, closed=True, acc=True)]
    a0, a1, b0, b1 = ax
    out += [Part(Path().M(c, a0).V(a1).s(), name="rt"), Part(Path().M(c, b0).V(b1).s(), name="rb"),
            Part(Path().M(a0, c).H(a1).s(), name="rl"), Part(Path().M(b0, c).H(b1).s(), name="rr")]
    (i0, o0), (i1, o1) = dg
    for k, (sx, sy) in enumerate(((1, 1), (-1, 1), (1, -1), (-1, -1))):
        p0 = (i0 if sx > 0 else i1, i0 if sy > 0 else i1)
        p1 = (o0 if sx > 0 else o1, o0 if sy > 0 else o1)
        out.append(Part(Path().M(*p0).L(*p1).s(), name=f"d{k}"))
    return out


def speaker_parts(n, waves=0, mute=False):
    if n == 16:
        spk, wc, wr, x = [(1.5, 5.5), (4.5, 5.5), (8.5, 1.5), (8.5, 14.5), (4.5, 10.5), (1.5, 10.5)], (9.5, 8), (3.0, 5.0), ((10.5, 5.5), (14.5, 9.5))
    else:
        spk, wc, wr, x = [(1.5, 7.5), (5.5, 7.5), (11.5, 1.5), (11.5, 18.5), (5.5, 12.5), (1.5, 12.5)], (12.5, 10), (3.0, 6.0), ((13.5, 7.5), (18.5, 12.5))
    out = [Part(poly(spk, closed=True, r={0: 0.5, 5: 0.5}), name="speaker", fill=True, closed=True)]
    for i in range(waves):
        # 300..60 degrees: the waves' finished ends keep a full pixel clear of the speaker
        out.append(Part(arc(wc[0], wc[1], wr[i], 300, 60), name=f"wave{i}", acc=True))
    if mute:
        (a, b), (c, d) = x
        out.append(Part(Path().M(a, b).L(c, d).M(c, b).L(a, d).s(), name="x", acc=True))
    return out


glyph("Volume", "volume; left-aligned like the rest of the volume family", offcentre=True, styles=("regular", "filled", "accent"))(lambda n: speaker_parts(n, 2))
glyph("Volume0", "volume, off (a speaker with no waves); the speaker keeps its place in the volume family, so it is left-aligned by design", offcentre=True)(lambda n: speaker_parts(n, 0))
glyph("Volume1", "volume, medium (one wave); left-aligned like the rest of the volume family", offcentre=True, styles=("regular", "filled", "accent"))(lambda n: speaker_parts(n, 1))
glyph("Mute", "mute", offcentre=True, styles=("regular", "filled", "accent"))(lambda n: speaker_parts(n, 0, mute=True))


@glyph("Airplane", "airplane mode")
def airplane(n):
    if n == 16:
        pts = [(8, 1.5), (9.5, 2.5), (9.5, 6.5), (14.5, 9.5), (14.5, 10.5), (9.5, 9.5), (9.5, 12), (11.5, 13.5), (11.5, 14.5),
               (8, 13.5), (4.5, 14.5), (4.5, 13.5), (6.5, 12), (6.5, 9.5), (1.5, 10.5), (1.5, 9.5), (6.5, 6.5), (6.5, 2.5)]
    else:
        pts = [(10, 1.5), (11.5, 2.5), (11.5, 7.5), (18.5, 11.5), (18.5, 12.5), (11.5, 11.5), (11.5, 15.5), (13.5, 17.5), (13.5, 18.5),
               (10, 17.5), (6.5, 18.5), (6.5, 17.5), (8.5, 15.5), (8.5, 11.5), (1.5, 12.5), (1.5, 11.5), (8.5, 7.5), (8.5, 2.5)]
    return [Part(poly(pts, closed=True), name="plane", fill=True, closed=True)]


def crescent_path(C1, r1, C2, r2):
    d = math.dist(C1, C2)
    a = (r1 * r1 - r2 * r2 + d * d) / (2 * d)
    h = math.sqrt(r1 * r1 - a * a)
    ux, uy = (C2[0] - C1[0]) / d, (C2[1] - C1[1]) / d
    mx, my = C1[0] + a * ux, C1[1] + a * uy
    p1 = (mx + h * uy, my - h * ux)
    p2 = (mx - h * uy, my + h * ux)
    return Path().M(*p1).A(r1, *p2, large=1, sweep=0).A(r2, *p1, large=0, sweep=1).Z().s()


@glyph("QuietHours", "quiet hours, night (a moon)")
def quiet(n):
    c1, r1, c2, r2 = S(n, ((8, 8), 6.5, (11.5, 4.5), 5.0), ((10, 10), 8.5, (14.5, 5.5), 6.5))
    return [Part(crescent_path(c1, r1, c2, r2), name="moon", fill=True, closed=True)]


@glyph("MapPin", "location (a map pin)", styles=("regular", "filled", "accent"))
def map_pin(n):
    (cx, cy), r, tip, hole = S(n, ((7.5, 6.5), 5.0, 14.5, 2.0), ((9.5, 8.5), 7.0, 18.5, 2.0))
    lt, rt = tangent_pts((cx, tip), (cx, cy), r)
    pin = Path().M(cx, tip).L(*rt).A(r, *lt, large=1, sweep=0).Z().s()
    return [Part(pin, name="pin", fill=True, closed=True),
            Part(circle(cx, cy, hole), name="hole", inner=True, acc=True, closed=True, knock_solid=True)]


@glyph("Microphone", "microphone", styles=("regular", "filled", "accent"))
def microphone(n):
    if n == 16:
        cap, cr, stand, base = (5.5, 1.5, 9.5, 9.5), ((7.5, 7.5), 5.0), (12.5, 14.5), (4.5, 10.5)
    else:
        cap, cr, stand, base = (7.5, 1.5, 11.5, 11.5), ((9.5, 9.5), 6.0), (15.5, 18.5), (5.5, 13.5)
    (cx, cy), r = cr
    return [Part(rrect(*cap, 2.0), name="capsule", fill=True, closed=True, acc=True),
            Part(arc(cx, cy, r, 0, 180), name="cradle", join=("stand",)),
            Part(Path().M(cx, stand[0]).V(stand[1]).s(), name="stand", join=("base", "cradle")),
            Part(Path().M(base[0], stand[1]).H(base[1]).s(), name="base", join=("stand",))]


@glyph("Camera", "camera", styles=("regular", "filled", "accent"))
def camera(n):
    if n == 16:
        body, lens = [(1.5, 4.5), (4.5, 4.5), (5.5, 2.5), (10.5, 2.5), (11.5, 4.5), (14.5, 4.5), (14.5, 13.5), (1.5, 13.5)], (8, 9, 2.5)
    else:
        body, lens = [(1.5, 5.5), (5.5, 5.5), (7, 2.5), (13, 2.5), (14.5, 5.5), (18.5, 5.5), (18.5, 17.5), (1.5, 17.5)], (10, 11, 3.5)
    return [Part(poly(body, closed=True, r={0: 0.5, 5: 0.5, 6: 0.5, 7: 0.5}), name="body", fill=True, closed=True),
            Part(circle(*lens), name="lens", inner=True, acc=True, closed=True)]


@glyph("Speakers", "speakers", styles=("regular", "filled", "accent"))
def speakers(n):
    box, woof, tw = S(n, ((3.5, 1.5, 12.5, 14.5), (8, 10, 2.5), (8, 5, 1)), ((4.5, 1.5, 15.5, 18.5), (10, 12, 3.5), (10, 5, 1)))
    return [Part(rrect(*box, 0.5), name="box", fill=True, closed=True),
            Part(circle(*woof), name="woofer", inner=True, acc=True, closed=True),
            Part(circle(*tw), role="solid", inner=True, name="tweeter")]


@glyph("Headphone", "headphones")
def headphone(n):
    if n == 16:
        c, r, cups = (8, 8.0), 6.5, ((1.5, 8.5, 4.5, 14.5), (11.5, 8.5, 14.5, 14.5))
    else:
        c, r, cups = (10, 10.0), 8.5, ((1.5, 10.5, 5.5, 18.5), (14.5, 10.5, 18.5, 18.5))
    band = Path().M(c[0] - r, cups[0][1] + 1).V(c[1]).A(r, c[0] + r, c[1]).V(cups[1][1] + 1).s()
    return [Part(band, name="band", join=("l", "r")),
            Part(rrect(*cups[0], 0.5), name="l", fill=True, closed=True, join=("band",)),
            Part(rrect(*cups[1], 0.5), name="r", fill=True, closed=True, join=("band",))]


@glyph("KeyboardClassic", "keyboard", styles=("regular", "filled", "accent"))
def keyboard(n):
    if n == 16:
        frame, keys, space = (1.5, 3.5, 14.5, 12.5), [(x, 5) for x in (4, 7, 10)], (4, 9, 12, 11)
    else:
        frame, keys, space = (1.5, 4.5, 18.5, 15.5), [(x, 7) for x in (3, 6, 9, 12, 15)], (6, 11, 14, 13)
    out = [Part(rrect(*frame, 0.5), name="frame", fill=True, closed=True)]
    out += [Part(rrect(x, y, x + 2, y + 2, 0), role="solid", inner=True, name=f"k{x}") for x, y in keys]
    out.append(Part(rrect(*space, 0), role="solid", inner=True, acc=True, name="space"))
    return out


@glyph("Mouse", "a mouse", styles=("regular", "filled", "accent"))
def mouse(n):
    body, r, split = S(n, ((3.5, 1.5, 11.5, 14.5), 4.0, (7.5, 6.5)), ((4.5, 1.5, 14.5, 18.5), 5.0, (9.5, 8.5)))
    x, y = split
    return [Part(rrect(*body, r), name="body", fill=True, closed=True, join=("split", "wheel")),
            Part(Path().M(x, body[1]).V(y).s(), name="split", inner=True, acc=True, join=("body", "wheel"),
                 knock_d=Path().M(x, body[1] + 1).V(y - 1).s()),   # ends inside the wheel cut: no bump below it
            Part(Path().M(body[0], y).H(body[2]).s(), name="wheel", inner=True, join=("body", "split"),
                 knock_d=Path().M(body[0] + 1, y).H(body[2] - 1).s())]


@glyph("Project", "project to a screen (a projector)", styles=("regular", "filled", "accent"))
def project(n):
    if n == 16:
        body, lens, vents, feet = (1.5, 2.5, 14.5, 10.5), (10.5, 6.5, 2.0), ((4.5, 3.5, 6.5), (7.5, 3.5, 6.5)), ((3.5, 11.5, 13.5), (12.5, 11.5, 13.5))
    else:
        body, lens, vents, feet = (1.5, 3.5, 18.5, 13.5), (13.5, 8.5, 3.0), ((6.5, 4.5, 8.5), (9.5, 4.5, 8.5)), ((4.5, 14.5, 16.5), (15.5, 14.5, 16.5))
    out = [Part(rrect(*body, 0.5), name="body", fill=True, closed=True),
           Part(circle(*lens), name="lens", inner=True, acc=True, closed=True, knock_solid=True)]
    out += [Part(Path().M(a, y).H(b).s(), name=f"vent{i}", inner=True) for i, (y, a, b) in enumerate(vents)]
    out += [Part(Path().M(x, a).V(b).s(), name=f"foot{i}") for i, (x, a, b) in enumerate(feet)]
    return out


@glyph("Ringer", "notifications (a bell)", styles=("regular", "filled", "accent"))
def ringer(n):
    if n == 16:
        x0, x1, top, by, base, clap = 3.5, 12.5, 1.5, 11.5, (2.5, 13.5), (7, 13, 9, 15)
    else:
        x0, x1, top, by, base, clap = 3.5, 16.5, 1.5, 15.5, (1.5, 18.5), (9, 17, 11, 19)
    r = (x1 - x0) / 2
    bell = Path().M(x0, by).V(top + r).A(r, x1, top + r).V(by).s()
    return [Part(bell, name="bell", fill=True, join=("base",)),
            Part(Path().M(base[0], by).H(base[1]).s(), name="base", join=("bell",)),
            Part(rrect(*clap, 1), role="solid", name="clapper", acc=True)]


def bubble(n, wide=True):
    if n == 16:
        x1 = 14.5 if wide else 13.5
        pts = [(1.5, 1.5 if not wide else 2.5), (x1, 1.5 if not wide else 2.5), (x1, 11.5), (6.5, 11.5), (3.5, 14.5), (3.5, 11.5), (1.5, 11.5)]
    else:
        x1 = 18.5 if wide else 17.5
        pts = [(1.5, 1.5 if not wide else 2.5), (x1, 1.5 if not wide else 2.5), (x1, 14.5), (8.5, 14.5), (4.5, 18.5), (4.5, 14.5), (1.5, 14.5)]
    return Part(poly(pts, closed=True, r={0: 0.5, 1: 0.5, 2: 0.5, 6: 0.5}), name="bubble", fill=True, closed=True)


@glyph("ActionCenter", "the action centre (a message)", styles=("regular", "filled", "accent"))
def action_center(n):
    rows = S(n, ((5.5, 4.5, 11.5), (8.5, 4.5, 9.5)), ((6.5, 5.5, 14.5), (10.5, 5.5, 11.5)))
    return [bubble(n)] + [Part(Path().M(a, y).H(b).s(), name=f"line{i}", inner=True, acc=True) for i, (y, a, b) in enumerate(rows)]


@glyph("Feedback", "give feedback (a smiling speech bubble)", styles=("regular", "filled", "accent"))
def feedback(n):
    eyes, (cx, cy), r = S(n, (((4, 4, 6, 6), (9, 4, 11, 6)), (7.5, 6.0), 3.0), (((5, 5, 7, 7), (12, 5, 14, 7)), (9.5, 7.0), 4.0))
    return [bubble(n, wide=False),
            Part(rrect(*eyes[0], 0), role="solid", inner=True, name="eyeL"), Part(rrect(*eyes[1], 0), role="solid", inner=True, name="eyeR"),
            Part(arc(cx, cy, r, 30, 150), name="smile", inner=True, acc=True)]


@glyph("Lightbulb", "an idea (a light bulb)", styles=("regular", "filled", "accent"))
def lightbulb(n):
    if n == 16:
        c, r, neck_y, n0, n1, l1, l2 = (8, 6.0), 4.5, 10.5, 5.5, 10.5, (12.5, 5.5, 10.5), (14.5, 6.5, 9.5)
    else:
        c, r, neck_y, n0, n1, l1, l2 = (10, 7.5), 6.0, 14.5, 7.5, 12.5, (16.5, 6.5, 13.5), (18.5, 7.5, 12.5)
    a = math.radians(135)
    p0 = (c[0] + r * math.cos(a), c[1] + r * math.sin(a))
    p1 = (c[0] - r * math.cos(a), p0[1])
    bulb = Path().M(n0, neck_y).L(*p0).A(r, *p1, large=1).L(n1, neck_y).Z().s()
    return [Part(bulb, name="bulb", fill=True, closed=True),
            Part(Path().M(l1[1], l1[0]).H(l1[2]).s(), name="base1", acc=True),
            Part(Path().M(l2[1], l2[0]).H(l2[2]).s(), name="base2", acc=True)]


@glyph("Color", "colour (a drop)", styles=("regular", "filled", "accent"))
def color(n):
    top, (cx, cy), r = S(n, (1.5, (8, 10.0), 4.5), (1.5, (10, 12.5), 6.0))
    lt, rt = tangent_pts((cx, top), (cx, cy), r)
    drop = Path().M(cx, top).L(*rt).A(r, *lt, large=1, sweep=0).Z().s()
    return [Part(drop, name="drop", fill=True, closed=True, acc=True)]


@glyph("Font", "fonts (a letter A)", styles=("regular", "accent"))
def font(n):
    A, bar = S(n, ([(2.5, 14.5), (7.5, 1.5), (12.5, 14.5)], 10.5), ([(2.5, 18.5), (9.5, 1.5), (16.5, 18.5)], 13.5))
    (x0, y0), (x1, y1), (x2, y2) = A
    t = (y0 - bar) / (y0 - y1)
    return [Part(poly(A), name="A", join=("bar",)),
            Part(Path().M(x0 + (x1 - x0) * t, bar).H(x2 - (x2 - x1) * t).s(), name="bar", acc=True, join=("A",))]


@glyph("Emoji", "emoji (a smiling face)", styles=("regular", "filled", "accent"))
def emoji(n):
    face, eyes, smile = S(n, ((8, 8, 6.5), ((5, 5, 7, 7), (9, 5, 11, 7)), ((8, 8), 3.5)),
                          ((10, 10, 8.5), ((6, 6, 8, 8), (12, 6, 14, 8)), ((10, 10), 4.5)))
    return [Part(circle(*face), name="face", fill=True, closed=True),
            Part(rrect(*eyes[0], 0), role="solid", inner=True, name="eyeL"), Part(rrect(*eyes[1], 0), role="solid", inner=True, name="eyeR"),
            Part(arc(smile[0][0], smile[0][1], smile[1], 30, 150), name="smile", inner=True, acc=True)]


@glyph("LocaleLanguage", "language (a letter A beside a script character)", styles=("regular", "accent"))
def locale(n):
    if n == 16:
        top, tick, d1, d2, A, bar = (2.5, 1.5, 7.5), (4.5, 1.5, 2.5), ((6.5, 2.5), (2.5, 8.5)), ((3.5, 4.5), (7.5, 8.5)), [(8.5, 14.5), (11.5, 6.5), (14.5, 14.5)], 11.5
    else:
        top, tick, d1, d2, A, bar = (3.5, 1.5, 9.5), (5.5, 1.5, 3.5), ((8.5, 3.5), (2.5, 10.5)), ((4.5, 5.5), (9.5, 10.5)), [(10.5, 18.5), (14.5, 7.5), (18.5, 18.5)], 14.5
    (x0, y0), (x1, y1), (x2, y2) = A
    t = (y0 - bar) / (y0 - y1)
    return [Part(Path().M(top[1], top[0]).H(top[2]).s(), name="top", join=("tick", "d1")),
            Part(Path().M(tick[0], tick[1]).V(tick[2]).s(), name="tick", join=("top",)),
            Part(poly(list(d1)), name="d1", join=("top", "d2")), Part(poly(list(d2)), name="d2", join=("d1",)),
            Part(poly(A), name="A", acc=True, join=("bar",)),
            Part(Path().M(x0 + (x1 - x0) * t, bar).H(x2 - (x2 - x1) * t).s(), name="bar", acc=True, join=("A",))]


@glyph("Globe", "the internet, a globe")
def globe(n):
    c, r, eqy, rx = S(n, (8, 6.5, 7.5, 2.5), (10, 8.5, 9.5, 3.5))
    return [Part(circle(c, c, r), name="globe", fill=True, closed=True, join=("equator", "meridian")),
            Part(Path().M(c - r, eqy).H(c + r).s(), name="equator", inner=True, join=("globe", "meridian"),
                 knock_d=Path().M(c - r + 1, eqy).H(c + r - 1).s()),
            Part(ellipse(c, c, rx, r), name="meridian", inner=True, closed=True, join=("globe", "equator"),
                 knock_d=ellipse(c, c, rx, r - 1.5))]


@glyph("DeveloperTools", "developer tools (a terminal prompt)", styles=("regular", "filled", "accent"))
def dev_tools(n):
    frame, prompt, cursor = S(n, ((1.5, 2.5, 14.5, 13.5), [(4.5, 5.5), (6.5, 7.5), (4.5, 9.5)], (9.5, 8.5, 11.5)),
                              ((1.5, 3.5, 18.5, 16.5), [(5.5, 6.5), (8.5, 9.5), (5.5, 12.5)], (12.5, 10.5, 14.5)))
    return [Part(rrect(*frame, 0.5), name="frame", fill=True, closed=True),
            Part(poly(prompt), name="prompt", inner=True, acc=True),
            Part(Path().M(cursor[1], cursor[0]).H(cursor[2]).s(), name="cursor", inner=True)]


@glyph("Shop", "the store (a shopping bag)")
def shop(n):
    body, (hx, hy), hr = S(n, ((1.5, 4.5, 14.5, 14.5), (8, 4.5), 3.0), ((1.5, 5.5, 18.5, 18.5), (10, 5.5), 4.0))
    return [Part(rrect(*body, 0.5), name="bag", fill=True, closed=True, join=("handle",)),
            Part(arc(hx, hy, hr, 180, 360), name="handle", join=("bag",))]


@glyph("SignOut", "sign out", styles=("regular", "accent"))
def sign_out(n):
    if n == 16:
        frame, y, a, hd = [(7.5, 1.5), (1.5, 1.5), (1.5, 13.5), (7.5, 13.5)], 7.5, (5.5, 14.5), [(11.5, 4.5), (14.5, 7.5), (11.5, 10.5)]
    else:
        frame, y, a, hd = [(9.5, 1.5), (1.5, 1.5), (1.5, 17.5), (9.5, 17.5)], 9.5, (6.5, 18.5), [(14.5, 5.5), (18.5, 9.5), (14.5, 13.5)]
    return [Part(poly(frame, r=0.5), name="door"),
            Part(Path().M(a[0], y).H(a[1]).s(), name="shaft", acc=True, join=("head",)),
            Part(poly(hd), name="head", acc=True, join=("shaft",))]


@glyph("Diagnostic", "diagnostics (a pulse)", styles=("regular", "filled", "accent"))
def diagnostic(n):
    if n == 16:
        frame, pulse, kp = (1.5, 2.5, 14.5, 13.5), [(3.5, 8.5), (4.5, 8.5), (6, 5.5), (8.5, 11), (10, 8.5), (12.5, 8.5)], [(3.5, 8.5), (4.5, 8.5), (6, 5.5), (8.5, 11), (10, 8.5), (12.5, 8.5)]
    else:
        frame, pulse, kp = (1.5, 3.5, 18.5, 16.5), [(3.5, 10.5), (5.5, 10.5), (7.5, 6.5), (10.5, 14), (12.5, 10.5), (16.5, 10.5)], [(3.5, 10.5), (5.5, 10.5), (7.5, 6.5), (10.5, 14), (12.5, 10.5), (16.5, 10.5)]
    return [Part(rrect(*frame, 0.5), name="frame", fill=True, closed=True),
            Part(poly(pulse), name="pulse", inner=True, acc=True, knock_d=poly(kp))]


@glyph("Calculator", "calculator", styles=("regular", "filled", "accent"))
def calculator(n):
    if n == 16:
        body, disp, keys = (2.5, 1.5, 13.5, 14.5), (4.5, 3.5, 11.5, 6.5), [(4, 8), (7, 8), (10, 8), (4, 11), (7, 11), (10, 11)]
    else:
        body, disp, keys = (3.5, 1.5, 16.5, 18.5), (5.5, 3.5, 14.5, 6.5), [(5, 9), (9, 9), (13, 9), (5, 14), (9, 14), (13, 14)]
    out = [Part(rrect(*body, 0.5), name="body", fill=True, closed=True),
           Part(rrect(*disp, 0), name="display", inner=True, acc=True, closed=True, knock_solid=True)]
    out += [Part(rrect(x, y, x + 2, y + 2, 0), role="solid", inner=True, name=f"key{i}") for i, (x, y) in enumerate(keys)]
    return out


@glyph("Repair", "repair (a wrench)", styles=("regular", "filled"))
def repair(n):
    if n == 16:
        c, l1, l2, half, depth = (10.25, 5.75), ((6.5, 7.5), (2.5, 11.5)), ((8.5, 9.5), (4.5, 13.5)), 1.4, 3.0
    else:
        c, l1, l2, half, depth = (13, 7), ((8.5, 9.5), (2.5, 15.5)), ((10.5, 11.5), (4.5, 17.5)), 1.8, 3.6
    r = math.dist(c, l1[0])
    cap = math.dist(l1[1], l2[1]) / 2
    u = (math.cos(math.radians(305)), math.sin(math.radians(305)))      # the jaw axis, up and to the right (off 45 degrees, so its flats need no pixel-centre fit)
    v = (-u[1], u[0])
    def on(s, t):
        return (c[0] + v[0] * s + u[0] * t, c[1] + v[1] * s + u[1] * t)
    t_out = math.sqrt(r * r - half * half)
    jaws = sorted([(on(s, t_out), on(s, t_out - depth)) for s in (-half, half)],
                  key=lambda j: math.degrees(math.atan2(j[0][1] - c[1], j[0][0] - c[0])) % 360)
    ang = lambda p: math.degrees(math.atan2(p[1] - c[1], p[0] - c[0])) % 360
    lg = lambda a, b: 1 if ((b - a) % 360) > 180 else 0
    (o1, i1), (o2, i2) = jaws
    p = (Path().M(*l1[0]).A(r, *o1, large=lg(ang(l1[0]), ang(o1))).L(*i1).L(*i2).L(*o2)
         .A(r, *l2[0], large=lg(ang(o2), ang(l2[0]))).L(*l2[1]).A(cap, *l1[1]).Z().s())
    return [Part(p, name="wrench", fill=True, closed=True)]


# ---------------------------------------------------------------- batch 6: File Explorer, media, text
def circle_isect(C1, r1, C2, r2, upper=True):
    d = math.dist(C1, C2)
    a = (r1 * r1 - r2 * r2 + d * d) / (2 * d)
    h = math.sqrt(max(r1 * r1 - a * a, 0))
    ux, uy = (C2[0] - C1[0]) / d, (C2[1] - C1[1]) / d
    mx, my = C1[0] + a * ux, C1[1] + a * uy
    p1, p2 = (mx + h * uy, my - h * ux), (mx - h * uy, my + h * ux)
    return min(p1, p2, key=lambda p: p[1]) if upper else max(p1, p2, key=lambda p: p[1])


def page_parts(n, lines=()):
    if n == 16:
        pts, fold = [(2.5, 1.5), (9.5, 1.5), (13.5, 5.5), (13.5, 14.5), (2.5, 14.5)], [(9.5, 1.5), (9.5, 5.5), (13.5, 5.5)]
    else:
        pts, fold = [(3.5, 1.5), (11.5, 1.5), (16.5, 6.5), (16.5, 18.5), (3.5, 18.5)], [(11.5, 1.5), (11.5, 6.5), (16.5, 6.5)]
    # the cut stops 1 unit inside the outline: its ends land on pixel centres, so they clear fully, and a 1 px rim stays
    kfold = [(fold[0][0], fold[0][1] + 1), fold[1], (fold[2][0] - 1, fold[2][1])]
    out = [Part(poly(pts, closed=True, r={0: 0.5, 3: 0.5, 4: 0.5}), name="page", fill=True, closed=True, join=("fold",)),
           Part(poly(fold), name="fold", inner=True, join=("page",), knock_d=poly(kfold))]
    for i, (y, a, b) in enumerate(lines):
        out.append(Part(Path().M(a, y).H(b).s(), name=f"line{i}", inner=True))
    return out


glyph("Document", "a document", styles=("regular", "filled"))(lambda n: page_parts(n, S(n, ((8.5, 4.5, 11.5), (11.5, 4.5, 11.5)), ((10.5, 6.5, 13.5), (14.5, 6.5, 13.5)))))
glyph("Page", "a page")(lambda n: page_parts(n))


def folder_pts(n):
    return S(n, [(1.5, 2.5), (6.5, 2.5), (8.5, 4.5), (14.5, 4.5), (14.5, 13.5), (1.5, 13.5)],
             [(1.5, 3.5), (7.5, 3.5), (9.5, 5.5), (18.5, 5.5), (18.5, 16.5), (1.5, 16.5)])


def folder_part():
    return lambda n: Part(poly(folder_pts(n), closed=True, r={0: 0.5, 3: 0.5, 4: 0.5, 5: 0.5}), name="folder", fill=True, closed=True)


@glyph("OpenFolderHorizontal", "an open folder", styles=("regular", "filled", "accent"))
def open_folder(n):
    back, front = S(n, ([(12.5, 5.5), (12.5, 4.5), (8.5, 4.5), (6.5, 2.5), (1.5, 2.5), (1.5, 13.5)], [(1.5, 13.5), (4.5, 7.5), (14.5, 7.5), (11.5, 13.5)]),
                    ([(15.5, 6.5), (15.5, 5.5), (9.5, 5.5), (7.5, 3.5), (1.5, 3.5), (1.5, 17.5)], [(1.5, 17.5), (5.5, 8.5), (18.5, 8.5), (14.5, 17.5)]))
    return [Part(poly(back, r={1: 0.5, 4: 0.5}), name="back"),
            Part(poly(front, closed=True, r={2: 0.5}), name="front", fill=True, closed=True, acc=True, gap=True)]


@glyph("NewFolder", "a new folder", styles=("regular", "filled", "accent"))
def new_folder(n):
    if n == 16:
        c, k, outline = (12.5, 11.5), 2, [(14.5, 7.5), (14.5, 4.5), (8.5, 4.5), (6.5, 2.5), (1.5, 2.5), (1.5, 13.5), (8.5, 13.5)]
        notch = [(1.5, 2.5), (6.5, 2.5), (8.5, 4.5), (14.5, 4.5), (14.5, 7.5), (8.5, 7.5), (8.5, 13.5), (1.5, 13.5)]
    else:
        c, k, outline = (15.5, 13.5), 3, [(18.5, 8.5), (18.5, 5.5), (9.5, 5.5), (7.5, 3.5), (1.5, 3.5), (1.5, 16.5), (10.5, 16.5)]
        notch = [(1.5, 3.5), (7.5, 3.5), (9.5, 5.5), (18.5, 5.5), (18.5, 8.5), (10.5, 8.5), (10.5, 16.5), (1.5, 16.5)]
    plus = Path().M(c[0], c[1] - k).V(c[1] + k).M(c[0] - k, c[1]).H(c[0] + k).s()
    return [Part(poly(outline, r={1: 0.5, 4: 0.5, 5: 0.5}), name="folder", only="outline"),
            Part(poly(notch, closed=True, r={0: 0.5, 3: 0.5, 7: 0.5}), name="folderfill", fill=True, closed=True, only="filled"),
            Part(plus, name="plus", acc=True)]


@glyph("MoveToFolder", "move into a folder", styles=("regular", "filled", "accent"))
def move_to(n):
    if n == 16:
        arrow, outline = Path().M(1.5, 11.5).H(6.5).M(4.5, 9.5).L(6.5, 11.5).L(4.5, 13.5).s(), [(8.5, 13.5), (14.5, 13.5), (14.5, 4.5), (8.5, 4.5), (6.5, 2.5), (1.5, 2.5), (1.5, 7.5)]
        notch = [(1.5, 2.5), (6.5, 2.5), (8.5, 4.5), (14.5, 4.5), (14.5, 13.5), (8.5, 13.5), (8.5, 7.5), (1.5, 7.5)]
    else:
        arrow, outline = Path().M(1.5, 13.5).H(8.5).M(5.5, 10.5).L(8.5, 13.5).L(5.5, 16.5).s(), [(10.5, 16.5), (18.5, 16.5), (18.5, 5.5), (9.5, 5.5), (7.5, 3.5), (1.5, 3.5), (1.5, 8.5)]
        notch = [(1.5, 3.5), (7.5, 3.5), (9.5, 5.5), (18.5, 5.5), (18.5, 16.5), (10.5, 16.5), (10.5, 8.5), (1.5, 8.5)]
    return [Part(poly(outline, r={1: 0.5, 2: 0.5, 5: 0.5}), name="folder", only="outline"),
            Part(poly(notch, closed=True, r={0: 0.5, 3: 0.5, 4: 0.5}), name="folderfill", fill=True, closed=True, only="filled"),
            Part(arrow, name="arrow", acc=True)]


@glyph("ZipFolder", "a compressed (zip) file", styles=("regular", "filled", "accent"))
def zip_file(n):
    if n == 16:
        teeth, pull = [(3.5, 6.5, 7.5), (5.5, 5.5, 6.5), (7.5, 6.5, 7.5)], (5.5, 9.5, 8.5, 12.5)
    else:
        # one pixel left of the 20 px fold, which is a pixel larger than at 16
        teeth, pull = [(3.5, 8.5, 9.5), (5.5, 7.5, 8.5), (7.5, 8.5, 9.5), (9.5, 7.5, 8.5)], (6.5, 11.5, 10.5, 15.5)
    out = page_parts(n)
    out += [Part(Path().M(a, y).H(b).s(), name=f"tooth{i}", inner=True, acc=True) for i, (y, a, b) in enumerate(teeth)]
    out.append(Part(rrect(*pull, 0.5), name="pull", inner=True, acc=True, closed=True))
    return out


@glyph("Video", "a video", styles=("regular", "filled", "accent"))
def video(n):
    body, tri = S(n, ((1.5, 3.5, 9.5, 12.5), [(11.5, 6.5), (14.5, 4.5), (14.5, 11.5), (11.5, 9.5)]),
                  ((1.5, 4.5, 12.5, 15.5), [(14.5, 8.5), (18.5, 5.5), (18.5, 14.5), (14.5, 11.5)]))
    return [Part(rrect(*body, 0.5), name="body", fill=True, closed=True),
            Part(poly(tri, closed=True, r={1: 0.5, 2: 0.5}), name="lens", fill=True, closed=True, acc=True)]


@glyph("MusicNote", "music (notes)", styles=("regular", "filled", "accent"))
def music(n):
    if n == 16:
        h1, h2, beam = (4.5, 12.5, 2.0), (11.5, 10.5, 2.0), ((6.5, 3.5), (13.5, 1.5))
    else:
        h1, h2, beam = (5, 16, 2.5), (14, 13, 2.5), ((7.5, 4.5), (16.5, 1.5))
    s1 = (h1[0] + h1[2], h1[1]); s2 = (h2[0] + h2[2], h2[1])
    return [Part(circle(*h1), name="h1", fill=True, closed=True, join=("s1",)),
            Part(circle(*h2), name="h2", fill=True, closed=True, join=("s2",)),
            Part(Path().M(*s1).V(beam[0][1]).s(), name="s1", join=("h1", "beam")),
            Part(Path().M(*s2).V(beam[1][1]).s(), name="s2", join=("h2", "beam")),
            Part(poly(list(beam)), name="beam", acc=True, join=("s1", "s2"))]


@glyph("Library", "a library (books)", styles=("regular", "filled", "accent"))
def library(n):
    books, bands = S(n, (((1.5, 1.5, 4.5, 14.5), (6.5, 1.5, 9.5, 14.5), (11.5, 4.5, 14.5, 14.5)), (4.5, 4.5, 7.5)),
                     (((1.5, 1.5, 5.5, 18.5), (7.5, 1.5, 11.5, 18.5), (13.5, 5.5, 17.5, 18.5)), (5.5, 5.5, 9.5)))
    out = []
    for i, (b, y) in enumerate(zip(books, bands)):
        out.append(Part(rrect(*b, 0.5), name=f"b{i}", fill=True, closed=True, acc=(i == 2), join=(f"band{i}",)))
        out.append(Part(Path().M(b[0], y).H(b[2]).s(), name=f"band{i}", inner=True, acc=(i == 2), join=(f"b{i}",),
                        knock_d=Path().M(b[0] + 0.5, y - 1.5).H(b[2] - 0.5).V(y + 0.5).H(b[0] + 0.5).Z().s(), knock_solid=True))
    return out


@glyph("HardDrive", "a drive", styles=("regular", "filled", "accent"))
def drive(n):
    frame, slot, led = S(n, ((1.5, 4.5, 14.5, 11.5), (4, 7, 9, 9), (11, 7, 13, 9)), ((1.5, 5.5, 18.5, 14.5), (4, 9, 11, 11), (14, 9, 16, 11)))
    return [Part(rrect(*frame, 0.5), name="frame", fill=True, closed=True),
            Part(rrect(*slot, 0), role="solid", inner=True, name="slot"),
            Part(rrect(*led, 0), role="solid", inner=True, acc=True, name="led")]


@glyph("USB", "a USB device (a USB-A plug)", styles=("regular", "filled", "accent"))
def usb(n):
    shell, holes, body = S(n, ((3.5, 1.5, 12.5, 6.5), ((5, 3, 7, 5), (9, 3, 11, 5)), (2.5, 6.5, 13.5, 14.5)),
                           ((4.5, 1.5, 15.5, 7.5), ((6, 3, 8, 5), (12, 3, 14, 5)), (3.5, 7.5, 16.5, 18.5)))
    return [Part(rrect(*shell, 0.5), name="shell", fill=True, closed=True, acc=True, join=("body",)),
            Part(rrect(*holes[0], 0), role="solid", inner=True, name="h0"), Part(rrect(*holes[1], 0), role="solid", inner=True, name="h1"),
            Part(rrect(*body, 0.5), name="body", fill=True, closed=True, join=("shell",))]


@glyph("Network", "a network", styles=("regular", "filled", "accent"))
def network(n):
    if n == 16:
        top, l, r_, bus, drops = (5.5, 1.5, 9.5, 5.5), (1.5, 10.5, 5.5, 14.5), (9.5, 10.5, 13.5, 14.5), 7.5, (3.5, 11.5)
    else:
        top, l, r_, bus, drops = (6.5, 1.5, 12.5, 7.5), (1.5, 12.5, 7.5, 18.5), (11.5, 12.5, 17.5, 18.5), 9.5, (4.5, 14.5)
    cx = (top[0] + top[2]) / 2
    wires = (Path().M(cx, top[3] + 1).V(bus).M(drops[0], l[1] - 1).V(bus).H(drops[1]).V(r_[1] - 1).s())
    return [Part(rrect(*top, 0.5), name="hub", fill=True, closed=True, join=("wires",)),
            Part(rrect(*l, 0.5), name="left", fill=True, closed=True, join=("wires",)),
            Part(rrect(*r_, 0.5), name="right", fill=True, closed=True, join=("wires",)),
            Part(wires, name="wires", acc=True, join=("hub", "left", "right"))]


@glyph("Cloud", "the cloud")
def cloud(n):
    if n == 16:
        c1, r1, c2, r2, c3, r3 = (4.5, 9.5), 3.0, (8.5, 7.5), 4.5, (11.5, 9.5), 3.0
    else:
        c1, r1, c2, r2, c3, r3 = (5, 13), 3.5, (10, 9.5), 5.5, (15, 13), 3.5
    p12 = circle_isect(c1, r1, c2, r2)
    p23 = circle_isect(c2, r2, c3, r3)
    b1, b3 = (c1[0], c1[1] + r1), (c3[0], c3[1] + r3)
    def large(C, p, q):
        a0 = math.degrees(math.atan2(p[1] - C[1], p[0] - C[0]))
        a1 = math.degrees(math.atan2(q[1] - C[1], q[0] - C[0]))
        return 1 if (a1 - a0) % 360 > 180 else 0
    p = (Path().M(*b1).A(r1, *p12, large=large(c1, b1, p12)).A(r2, *p23, large=large(c2, p12, p23))
         .A(r3, *b3, large=large(c3, p23, b3)).Z().s())
    return [Part(p, name="cloud", fill=True, closed=True)]


@glyph("Mail", "mail", styles=("regular", "filled", "accent"))
def mail(n):
    frame, flap, kflap = S(n, ((1.5, 3.5, 14.5, 12.5), [(1.5, 4.5), (8, 9.5), (14.5, 4.5)], [(3, 5.5), (8, 9.5), (13, 5.5)]),
                           ((1.5, 4.5, 18.5, 15.5), [(1.5, 5.5), (10, 11.5), (18.5, 5.5)], [(3, 6.5), (10, 11.5), (17, 6.5)]))
    return [Part(rrect(*frame, 0.5), name="frame", fill=True, closed=True, join=("flap",)),
            Part(poly(flap), name="flap", inner=True, acc=True, join=("frame",), knock_d=poly(kflap))]


@glyph("CellPhone", "a phone", styles=("regular", "filled", "accent"))
def phone(n):
    body, spk = S(n, ((4.5, 1.5, 11.5, 14.5), (12.5, 6.5, 9.5)), ((5.5, 1.5, 14.5, 18.5), (16.5, 8.5, 11.5)))
    return [Part(rrect(*body, 0.5), name="body", fill=True, closed=True),
            Part(Path().M(spk[1], spk[0]).H(spk[2]).s(), name="bar", inner=True, acc=True)]


@glyph("List", "a list", styles=("regular",))
def list_(n):
    rows, x = S(n, ((2.5, 7.5, 12.5), (1.5, 2.5, 5.5, 14.5)), ((3.5, 9.5, 15.5), (1.5, 3.5, 6.5, 18.5)))
    out = []
    for i, y in enumerate(rows):
        out.append(Part(Path().M(x[0], y).H(x[1]).s(), name=f"m{i}"))
        out.append(Part(Path().M(x[2], y).H(x[3]).s(), name=f"l{i}"))
    return out


@glyph("BulletedList", "a bulleted list", styles=("regular", "accent"))
def bulleted(n):
    rows, x0 = S(n, ((2.5, 7.5, 12.5), (6.5, 14.5)), ((3.5, 9.5, 15.5), (6.5, 18.5)))
    out = []
    for i, y in enumerate(rows):
        out.append(Part(circle(2.5, y, 1.5), role="solid", name=f"dot{i}", acc=True))
        out.append(Part(Path().M(x0[0], y).H(x0[1]).s(), name=f"l{i}"))
    return out


def tiles4(n, acc=False):
    k = S(n, ((1.5, 6.5), (9.5, 14.5)), ((1.5, 8.5), (11.5, 18.5)))
    return [Part(rrect(x0, y0, x1, y1, 0.5), name=f"t{i}{j}", fill=True, closed=True, acc=acc and i == 1 and j == 1)
            for i, (x0, x1) in enumerate(k) for j, (y0, y1) in enumerate(k)]


glyph("ViewAll", "view all")(lambda n: tiles4(n))


@glyph("GridView", "grid view. Three equal squares with 1 px gaps cannot divide the 20 px box evenly, so at 20 px the grid sits 1 px above-left of centre")
def grid_view(n):
    starts, w = S(n, ((1.5, 6.5, 11.5), 3), ((1.5, 7.5, 13.5), 4))
    return [Part(rrect(x, y, x + w, y + w, 0.5), name=f"g{x}{y}", fill=True, closed=True) for x in starts for y in starts]


@glyph("Tiles", "tiles view")
def tiles(n):
    blocks = S(n, ((1.5, 1.5, 8.5, 8.5), (10.5, 1.5, 14.5, 8.5), (1.5, 10.5, 14.5, 14.5)),
               ((1.5, 1.5, 10.5, 10.5), (12.5, 1.5, 18.5, 10.5), (1.5, 12.5, 18.5, 18.5)))
    return [Part(rrect(*b, 0.5), name=f"b{i}", fill=True, closed=True) for i, b in enumerate(blocks)]


@glyph("PreviewLink", "the preview pane", styles=("regular", "filled", "accent"))
def preview(n):
    frame, div, rows = S(n, ((1.5, 2.5, 14.5, 13.5), 9.5, ((6.5, 3.5, 7.5), (9.5, 3.5, 7.5))),
                         ((1.5, 2.5, 18.5, 17.5), 11.5, ((7.5, 4.5, 9.5), (11.5, 4.5, 9.5))))
    out = [Part(rrect(*frame, 0.5), name="frame", fill=True, closed=True, join=("divider",)),
           Part(Path().M(div, frame[1]).V(frame[3]).s(), name="divider", inner=True, acc=True, join=("frame",),
                knock_d=Path().M(div, frame[1] + 1).V(frame[3] - 1).s())]
    out += [Part(Path().M(a, y).H(b).s(), name=f"r{i}", inner=True) for i, (y, a, b) in enumerate(rows)]
    return out


@glyph("OpenWith", "open with another app", styles=("regular", "filled", "accent"))
def open_with(n):
    t = tiles4(n)[:3]
    shaft, hd = S(n, (((9.5, 14.5), (14.5, 9.5)), [(11.5, 9.5), (14.5, 9.5), (14.5, 12.5)]),
                  (((11.5, 18.5), (18.5, 11.5)), [(14.5, 11.5), (18.5, 11.5), (18.5, 15.5)]))
    return t + [Part(poly(list(shaft)), name="shaft", acc=True, join=("head",)), Part(poly(hd), name="head", acc=True, join=("shaft",))]


@glyph("Recent", "recent (a clock)", styles=("regular", "filled", "accent"))
def recent(n):
    return clock(n)


@glyph("Home", "home")
def home(n):
    if n == 16:
        roof, body, solid = [(1.5, 7.5), (7.5, 1.5), (13.5, 7.5)], [(3.5, 5.5), (3.5, 14.5), (5.5, 14.5), (5.5, 10.5), (9.5, 10.5), (9.5, 14.5), (11.5, 14.5), (11.5, 5.5)], \
            [(7.5, 1.5), (11.5, 5.5), (11.5, 14.5), (9.5, 14.5), (9.5, 10.5), (5.5, 10.5), (5.5, 14.5), (3.5, 14.5), (3.5, 5.5)]
    else:
        roof, body, solid = [(1.5, 9.5), (9.5, 1.5), (17.5, 9.5)], [(4.5, 6.5), (4.5, 18.5), (7.5, 18.5), (7.5, 13.5), (11.5, 13.5), (11.5, 18.5), (14.5, 18.5), (14.5, 6.5)], \
            [(9.5, 1.5), (14.5, 6.5), (14.5, 18.5), (11.5, 18.5), (11.5, 13.5), (7.5, 13.5), (7.5, 18.5), (4.5, 18.5), (4.5, 6.5)]
    return [Part(poly(roof), name="roof", join=("body", "house")),
            Part(poly(body, r={1: 0.5, 6: 0.5}), name="body", join=("roof",), only="outline"),
            Part(poly(solid, closed=True, r={2: 0.5, 7: 0.5}), name="house", fill=True, closed=True, only="filled")]


@glyph("Play", "play")
def play(n):
    pts = S(n, [(2.5, 1.2), (14, 8), (2.5, 14.8)], [(3.5, 1.2), (18, 10), (3.5, 18.8)])
    return [Part(poly(pts, closed=True, r=0.5), name="tri", fill=True, closed=True)]


@glyph("Pause", "pause")
def pause(n):
    bars = S(n, ((3.5, 1.5, 6.5, 14.5), (9.5, 1.5, 12.5, 14.5)), ((4.5, 1.5, 8.5, 18.5), (11.5, 1.5, 15.5, 18.5)))
    return [Part(rrect(*b, 0.5), name=f"bar{i}", fill=True, closed=True) for i, b in enumerate(bars)]


@glyph("Stop", "stop")
def stop(n):
    return [Part(rrect(*S(n, (1.5, 1.5, 14.5, 14.5), (1.5, 1.5, 18.5, 18.5)), 0.5), name="square", fill=True, closed=True)]


@glyph("RepeatAll", "repeat all", styles=("regular", "accent"))
def repeat_all(n):
    if n == 16:
        up, uh, lo, lh = [(1.5, 6.5), (1.5, 4.5), (14.5, 4.5)], [(12.5, 2.5), (14.5, 4.5), (12.5, 6.5)], [(14.5, 9.5), (14.5, 11.5), (1.5, 11.5)], [(3.5, 9.5), (1.5, 11.5), (3.5, 13.5)]
    else:
        up, uh, lo, lh = [(1.5, 8.5), (1.5, 5.5), (18.5, 5.5)], [(15.5, 2.5), (18.5, 5.5), (15.5, 8.5)], [(18.5, 11.5), (18.5, 14.5), (1.5, 14.5)], [(4.5, 11.5), (1.5, 14.5), (4.5, 17.5)]
    return [Part(poly(up, r=0.5), name="up", join=("uh",)), Part(poly(uh), name="uh", acc=True, join=("up",)),
            Part(poly(lo, r=0.5), name="lo", join=("lh",)), Part(poly(lh), name="lh", join=("lo",))]


@glyph("Shuffle", "shuffle", styles=("regular", "accent"))
def shuffle(n):
    if n == 16:
        # 45-degree crossings, and a straight run of more than the head size before each head
        a, ah, b, bh = [(1.5, 4.5), (4.5, 4.5), (10.5, 10.5), (14.5, 10.5)], [(12.5, 8.5), (14.5, 10.5), (12.5, 12.5)], [(1.5, 10.5), (4.5, 10.5), (10.5, 4.5), (14.5, 4.5)], [(12.5, 2.5), (14.5, 4.5), (12.5, 6.5)]
    else:
        a, ah, b, bh = [(1.5, 5.5), (5.5, 5.5), (13.5, 13.5), (18.5, 13.5)], [(15.5, 10.5), (18.5, 13.5), (15.5, 16.5)], [(1.5, 13.5), (5.5, 13.5), (13.5, 5.5), (18.5, 5.5)], [(15.5, 2.5), (18.5, 5.5), (15.5, 8.5)]
    return [Part(poly(a), name="a", join=("ah",)), Part(poly(ah), name="ah", join=("a",)),
            Part(poly(b), name="b", gap=True, gap_w=1.75, acc=True, join=("bh",)), Part(poly(bh), name="bh", acc=True, join=("b",))]


@glyph("Bold", "bold text. The Bold glyph is drawn with 2 px strokes by definition", styles=("regular",))
def bold(n):
    if n == 16:
        x, top, midy, bot, r1, r2, b1, b2 = 4, 2, 8, 14, 3.0, 3.0, 8.5, 9.5
    else:
        x, top, midy, bot, r1, r2, b1, b2 = 5, 2, 10, 18, 4.0, 4.0, 10, 11
    p = (Path().M(x, top).V(bot).H(b2).A(r2, b2, midy, sweep=0).H(x).M(x, top).H(b1).A(r1, b1, midy).s())
    return [Part(p, name="B", w=2)]


@glyph("Italic", "italic text", styles=("regular",))
def italic(n):
    if n == 16:
        top, bot, slant = (1.5, 7.5, 13.5), (14.5, 2.5, 8.5), ((10.5, 1.5), (5.5, 14.5))
    else:
        top, bot, slant = (1.5, 9.5, 17.5), (18.5, 2.5, 10.5), ((13.5, 1.5), (6.5, 18.5))
    return [Part(Path().M(top[1], top[0]).H(top[2]).s(), name="top", join=("slant",)),
            Part(Path().M(bot[1], bot[0]).H(bot[2]).s(), name="bot", join=("slant",)),
            Part(poly(list(slant)), name="slant", join=("top", "bot"))]


@glyph("Underline", "underlined text", styles=("regular", "accent"))
def underline(n):
    if n == 16:
        x0, x1, y0, y1, ul = 4.5, 11.5, 1.5, 7.5, (14.5, 3.5, 12.5)
    else:
        x0, x1, y0, y1, ul = 5.5, 14.5, 1.5, 9.5, (18.5, 4.5, 15.5)
    r = (x1 - x0) / 2
    u = Path().M(x0, y0).V(y1).A(r, x1, y1, sweep=0).V(y0).s()
    return [Part(u, name="U"), Part(Path().M(ul[1], ul[0]).H(ul[2]).s(), name="rule", acc=True)]


def align(n, mode):
    ys, full, short = S(n, ((1.5, 5.5, 9.5, 13.5), (1.5, 14.5), 9), ((2.5, 7.5, 12.5, 17.5), (1.5, 18.5), 11))
    out = []
    for i, y in enumerate(ys):
        a, b = full
        if i % 2:
            if mode == "left":
                b = a + short
            elif mode == "right":
                a = b - short
            else:
                pad = (b - a - short) / 2
                a, b = a + pad, b - pad
        out.append(Part(Path().M(a, y).H(b).s(), name=f"l{i}"))
    return out


glyph("AlignLeft", "align left", styles=("regular",))(lambda n: align(n, "left"))
glyph("AlignCenter", "align centre", styles=("regular",))(lambda n: align(n, "center"))
glyph("AlignRight", "align right", styles=("regular",))(lambda n: align(n, "right"))


@glyph("FontSize", "font size (a large and a small A)", styles=("regular", "accent"))
def font_size(n):
    if n == 16:
        big, bbar, small, sbar = [(1.5, 14.5), (4.5, 2.5), (7.5, 14.5)], 10.5, [(9.5, 14.5), (12, 7.5), (14.5, 14.5)], 13.5
    else:
        big, bbar, small, sbar = [(1.5, 18.5), (6, 2.5), (10.5, 18.5)], 13.5, [(12.5, 18.5), (15.5, 9.5), (18.5, 18.5)], 15.5

    def bar(A, y):
        (x0, y0), (x1, y1), (x2, y2) = A
        t = (y0 - y) / (y0 - y1)
        return Path().M(x0 + (x1 - x0) * t, y).H(x2 - (x2 - x1) * t).s()
    return [Part(poly(big), name="A", join=("Abar",)), Part(bar(big, bbar), name="Abar", join=("A",)),
            Part(poly(small), name="a", acc=True, join=("abar",)), Part(bar(small, sbar), name="abar", acc=True, join=("a",))]


@glyph("Highlight", "highlight (a marker)", styles=("regular", "filled", "accent"))
def highlight(n):
    if n == 16:
        body, tip, seam, ul = [(6.5, 6.5), (11.5, 1.5), (14.5, 4.5), (9.5, 9.5)], [(6.5, 6.5), (9.5, 9.5), (6.5, 11.5), (5.5, 8.5)], ((6.5, 6.5), (9.5, 9.5)), (13.5, 1.5, 14.5)
    else:
        body, tip, seam, ul = [(7.5, 8.5), (14.5, 1.5), (18.5, 5.5), (11.5, 12.5)], [(7.5, 8.5), (11.5, 12.5), (7.5, 15.5), (6, 11)], ((7.5, 8.5), (11.5, 12.5)), (17.5, 1.5, 18.5)
    return [Part(poly(body + [], closed=True), name="body", fill=True, closed=True, join=("tip", "seam")),
            Part(poly(tip, closed=True), name="tip", fill=True, closed=True, join=("body", "seam")),
            Part(poly(list(seam)), name="seam", inner=True, join=("body", "tip")),
            Part(Path().M(ul[1], ul[0]).H(ul[2]).s(), name="ink", acc=True)]


@glyph("CalculatorBackspace", "backspace, delete the last digit", styles=("regular",), approved="the operator, 2026-12-16")
def calculator_backspace(n):
    # Design B1, Rounded. The approved quadratic curves are written as the same curves in cubic form.
    if n == 16:
        body = "M2 7L5.5 3.5C6.166667 2.833333 7 2.5 8 2.5H12A2.5 2.5 0 0 1 14.5 5V11A2.5 2.5 0 0 1 12 13.5H8C7 13.5 6.166667 13.166667 5.5 12.5L2 9C1.333333 8.333333 1.333333 7.666667 2 7Z"
        cross = "M7.25 6.25L10.75 9.75M10.75 6.25L7.25 9.75"
    else:
        body = "M2 9L6.5 4.5C7.166667 3.833333 8 3.5 9 3.5H15.5A3 3 0 0 1 18.5 6.5V13.5A3 3 0 0 1 15.5 16.5H9C8 16.5 7.166667 16.166667 6.5 15.5L2 11C1.333333 10.333333 1.333333 9.666667 2 9Z"
        cross = "M9.25 7.25L14.75 12.75M14.75 7.25L9.25 12.75"
    return [Part(body, name="body", closed=True), Part(cross, name="cross")]
