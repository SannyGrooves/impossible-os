"""Impossible Symbols v2: exact geometry, authored per glyph and per grid.

A glyph is a function g(n) that returns a list of Part for grid n (16 or 20).
Nothing is snapped after the fact: the author picks coordinates for each grid
with the helpers below, and curves are true arcs and cubic Beziers.

Part roles:
  stroke  a 1-unit (or w) stroked path
  solid   always filled (dots, status discs, carets)
Flags:
  acc     on the accent layer in the Accent style
  fill    its closed area fills in the Filled style
  inner   a detail inside a fill shape: stroke in Regular, cut out in Filled
  hole    always cut out of everything drawn before it
  gap     clears a 1-unit gap around itself in everything drawn before it
  join    names parts it may touch (the overlap gate skips those pairs)
"""
import math
import re

# A 1-unit stroke that ends on a pixel centre leaves its end pixel part-inked, so the end reads grey and
# arrowheads, chevrons and bars look frayed. Measured with resvg (render.raster), which draws the cards and
# sheets: an axis end inks about 90 percent, a 45-degree end 78, and the apex where two 45-degree arms meet at
# a right angle 75. Each free end is carried a little further along its own line (45 degrees: DIAG_END,
# axis: AXIS_END), and a right-angle 45-degree apex gets a 2 x APEX_HALF dab along its bisector; each then
# inks its pixel to at least 248 of 255 with no visible spill (see tests/test_icons.py DiagonalEndTests).
# resvg quantises coverage at 16 and 20 px; exact area coverage, as a font rasterizer gives, still shows a
# 1-unit 45-degree stroke about 25 percent grey either side. Hinting the font for that is owed (icons/README.md).
DIAG_END = 0.3
AXIS_END = 0.1
APEX_HALF = 0.05
_TOK = re.compile(r"[MLHVACZ]|-?\d*\.?\d+(?:e-?\d+)?")
_ARGS = {"M": 2, "L": 2, "H": 1, "V": 1, "A": 7, "C": 6, "Z": 0}


def _cmds(d):
    t, out, i = _TOK.findall(d), [], 0
    while i < len(t):
        c = t[i]; i += 1
        k = _ARGS[c]
        out.append([c, [float(v) for v in t[i:i + k]]]); i += k
    return out


def _on_centre(v):
    return abs((v % 1) - 0.5) < 1e-6


def _ext_for(dx, dy, x1, y1):
    """How far to carry an end that travels (dx, dy) and stops at (x1, y1) along its own line, or 0.
    An axis end only on a pixel centre (on an edge it is already as crisp as it can be); any other end
    by an amount that grows with its angle from the nearest axis: 0.1 on an axis to DIAG_END at 45."""
    ln = math.hypot(dx, dy)
    if ln < 1e-9:
        return 0.0
    if abs(dy) < 1e-6:
        return AXIS_END if _on_centre(x1) else 0.0
    if abs(dx) < 1e-6:
        return AXIS_END if _on_centre(y1) else 0.0
    off = math.degrees(math.atan2(min(abs(dx), abs(dy)), max(abs(dx), abs(dy))))   # 0..45
    return AXIS_END + (DIAG_END - AXIS_END) * off / 45


def _arc_tangent(x0, y0, a, at_end):
    """Unit travel direction of an SVG circular arc command at its start or end."""
    r, _, _, large, sweep, x1, y1 = a
    mx, my = (x0 + x1) / 2, (y0 + y1) / 2
    dx, dy = (x1 - x0) / 2, (y1 - y0) / 2
    h2 = max(dx * dx + dy * dy, 1e-12)
    r = max(r, math.sqrt(h2))
    k = math.sqrt(max(r * r - h2, 0.0) / h2)
    if int(large) == int(sweep):
        k = -k
    cx, cy = mx - k * dy, my + k * dx            # centre
    px, py = (x1, y1) if at_end else (x0, y0)
    t = (-(py - cy), px - cx) if int(sweep) == 1 else (py - cy, -(px - cx))
    ln = math.hypot(*t)
    return t[0] / ln, t[1] / ln


def crisp_ends(d, free=lambda x, y: True):
    """Make every free end, and every right-angle 45-degree apex, of an open 1-unit path ink its pixel fully.
    free(x, y) says whether the end at (x, y) is free: an end that meets another part is left where it is."""
    cmds = _cmds(d)
    pts, cur = [], (0.0, 0.0)
    for c, a in cmds:
        if c in "ML": cur = (a[0], a[1])
        elif c == "H": cur = (a[0], cur[1])
        elif c == "V": cur = (cur[0], a[0])
        elif c == "A": cur = (a[5], a[6])
        elif c == "C": cur = (a[4], a[5])
        pts.append(cur)
    starts = [i for i, (c, _) in enumerate(cmds) if c == "M"]
    head, tail, dabs = {}, {}, []                 # extra L inserted after an M, appended after a command

    def direction(i, at_end):
        """Travel direction of command i at its end (or start), from the point before it."""
        c, a = cmds[i]
        x0, y0 = pts[i - 1]
        if c in "LHV":
            x1, y1 = pts[i]
            ln = math.hypot(x1 - x0, y1 - y0)
            return ((x1 - x0) / ln, (y1 - y0) / ln) if ln > 1e-9 else None
        if c == "A":
            return _arc_tangent(x0, y0, a, at_end)
        if c == "C":
            p0, p1, p2, p3 = (x0, y0), (a[0], a[1]), (a[2], a[3]), (a[4], a[5])
            q = (p3[0] - p2[0], p3[1] - p2[1]) if at_end else (p1[0] - p0[0], p1[1] - p0[1])
            if math.hypot(*q) < 1e-9:
                q = (p3[0] - p1[0], p3[1] - p1[1]) if at_end else (p2[0] - p0[0], p2[1] - p0[1])
            ln = math.hypot(*q)
            return (q[0] / ln, q[1] / ln) if ln > 1e-9 else None
        return None

    for si, s0 in enumerate(starts):
        s1 = starts[si + 1] if si + 1 < len(starts) else len(cmds)
        if any(c == "Z" for c, _ in cmds[s0:s1]) or s1 - s0 < 2:
            continue
        u = direction(s0 + 1, False)
        x, y = pts[s0]
        if u and free(x, y):
            e = _ext_for(u[0], u[1], x, y)
            if e:
                head[s0] = (x - u[0] * e, y - u[1] * e)
        u = direction(s1 - 1, True)
        x, y = pts[s1 - 1]
        if u and free(x, y):
            e = _ext_for(u[0], u[1], x, y)
            if e:
                tail[s1 - 1] = (x + u[0] * e, y + u[1] * e)
        for i in range(s0 + 1, s1 - 1):
            if not (cmds[i][0] in "LHV" and cmds[i + 1][0] in "LHV"):
                continue
            (ax, ay), (vx, vy), (bx, by) = pts[i - 1], pts[i], pts[i + 1]
            uu = (ax - vx, ay - vy); ww = (bx - vx, by - vy)
            diag = lambda q: abs(q[0]) >= 0.5 and abs(abs(q[0]) - abs(q[1])) < 1e-6
            if diag(uu) and diag(ww) and abs(uu[0] * ww[0] + uu[1] * ww[1]) < 1e-6 and _on_centre(vx) and _on_centre(vy):
                lu, lw = math.hypot(*uu), math.hypot(*ww)
                bis = (uu[0] / lu + ww[0] / lw, uu[1] / lu + ww[1] / lw)
                lb = math.hypot(*bis); bis = (bis[0] / lb, bis[1] / lb)
                dabs.append(f"M{fmt(vx - bis[0] * APEX_HALF)} {fmt(vy - bis[1] * APEX_HALF)}"
                            f"L{fmt(vx + bis[0] * APEX_HALF)} {fmt(vy + bis[1] * APEX_HALF)}")
    out = []
    for i, (c, a) in enumerate(cmds):
        # a straight end moves its own end point; a curve gets a short straight lead (a collinear extra
        # segment on a straight run renders with a dent at the joint in resvg)
        if i in head and cmds[i + 1][0] in "LHV":
            out.append(f"M{fmt(head[i][0])} {fmt(head[i][1])}")
        elif i in head:
            # the lead is its own subpath: joined to the curve, resvg dents the joint (191 against 250 measured)
            out.append(f"M{fmt(head[i][0])} {fmt(head[i][1])}L{fmt(a[0])} {fmt(a[1])}M{fmt(a[0])} {fmt(a[1])}")
        elif i in tail and c in "LHV":
            out.append(f"L{fmt(tail[i][0])} {fmt(tail[i][1])}")
            continue
        elif c == "A":
            out.append(f"A{fmt(a[0])} {fmt(a[1])} {int(a[2])} {int(a[3])} {int(a[4])} {fmt(a[5])} {fmt(a[6])}")
        else:
            out.append(c + " ".join(fmt(v) for v in a))
        if i in tail:
            out.append(f"M{fmt(pts[i][0])} {fmt(pts[i][1])}L{fmt(tail[i][0])} {fmt(tail[i][1])}")
    return "".join(out) + "".join(dabs)


def finish(parts, n):
    """Pixel-finish a glyph's parts for grid n: every free end of a 1-unit open stroke inks its pixel fully.
    An end that lands on other ink (another part, or another stroke of the same part) is a join, not a free
    end, and is left exactly where it is. A Filled knockout path drawn 1 unit wide is finished the same way."""
    from render import svg, raster
    pal = {"fg": "#000000", "acc": "#000000", "bg": "#fff"}
    S = 8
    subs = lambda d: [x for x in re.split(r"(?=M)", d) if x]
    for idx, p in enumerate(parts):
        if p.role != "stroke" or p.w != 1 or p.d.rstrip().endswith("Z") or p.only == "filled":
            continue
        others = [q for j, q in enumerate(parts) if j != idx and q.only != "filled" and not q.hole and q.role != "cutout"]
        pieces = subs(p.d)
        done = []
        for k, piece in enumerate(pieces):
            rest = others + [Part("".join(pieces[:k] + pieces[k + 1:]), w=p.w)] if len(pieces) > 1 else others
            mask = raster(svg(rest, n, "regular", pal), n * S).split()[3] if rest else None

            def free(x, y, mask=mask):
                if mask is None:
                    return True
                px, py = int(x * S), int(y * S)
                if not (0 <= px < n * S and 0 <= py < n * S):
                    return True
                return mask.getpixel((px, py)) < 128
            done.append(crisp_ends(piece, free))
        p.d = "".join(done)
        if p.knock_d and p.knock_w == 1 and not p.knock_solid and not p.knock_d.rstrip().endswith("Z"):
            p.knock_d = crisp_ends(p.knock_d)
    return parts


def fmt(v):
    v = round(v, 4)
    s = f"{v:.4f}".rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


class Part:
    def __init__(self, d, role="stroke", w=1.0, acc=False, fill=False, inner=False, hole=False, gap=False,
                 join=(), closed=False, name="", knock_solid=False, knock_d=None, knock_w=None, only=None, gap_w=1.0):
        self.d, self.role, self.w = d, role, w
        self.acc, self.fill, self.inner, self.hole, self.gap = acc, fill, inner, hole, gap
        self.join, self.closed, self.name = tuple(join), closed, name
        self.knock_solid = knock_solid   # Filled: cut the whole enclosed area, not only the stroke
        self.knock_d = knock_d           # Filled: the path to cut, when it must stop short of the outline
        self.knock_w = knock_w or w      # Filled: the width of that cut
        self.only = only                 # 'outline' (Regular and Accent) or 'filled': the part exists only there
        self.gap_w = gap_w               # the clearance a gap part keeps, in units


class Path:
    """Absolute path builder. Arcs take a centre-free SVG form; helpers give exact shapes."""

    def __init__(self):
        self.c = []

    def M(self, x, y):
        self.c.append(f"M{fmt(x)} {fmt(y)}"); return self

    def L(self, x, y):
        self.c.append(f"L{fmt(x)} {fmt(y)}"); return self

    def H(self, x):
        self.c.append(f"H{fmt(x)}"); return self

    def V(self, y):
        self.c.append(f"V{fmt(y)}"); return self

    def A(self, r, x, y, large=0, sweep=1, ry=None):
        ry = r if ry is None else ry
        self.c.append(f"A{fmt(r)} {fmt(ry)} 0 {large} {sweep} {fmt(x)} {fmt(y)}"); return self

    def C(self, x1, y1, x2, y2, x, y):
        self.c.append(f"C{fmt(x1)} {fmt(y1)} {fmt(x2)} {fmt(y2)} {fmt(x)} {fmt(y)}"); return self

    def Z(self):
        self.c.append("Z"); return self

    def s(self):
        return "".join(self.c)


# ---- exact shapes ---------------------------------------------------------
def circle(cx, cy, r):
    return Path().M(cx - r, cy).A(r, cx + r, cy).A(r, cx - r, cy).Z().s()


def ellipse(cx, cy, rx, ry):
    return Path().M(cx - rx, cy).A(rx, cx + rx, cy, ry=ry).A(rx, cx - rx, cy, ry=ry).Z().s()


def rrect(x0, y0, x1, y1, r=1.0):
    """Rounded rectangle by stroke centreline corners; r is the centreline radius."""
    if r <= 0:
        return Path().M(x0, y0).H(x1).V(y1).H(x0).Z().s()
    p = Path().M(x0 + r, y0).H(x1 - r).A(r, x1, y0 + r).V(y1 - r).A(r, x1 - r, y1).H(x0 + r)
    return p.A(r, x0, y1 - r).V(y0 + r).A(r, x0 + r, y0).Z().s()


def arc(cx, cy, r, a0, a1):
    """Open arc from a0 to a1 degrees, clockwise on screen (0 = east, 90 = south)."""
    sweep = (a1 - a0) % 360 or 360
    p0 = (cx + r * math.cos(math.radians(a0)), cy + r * math.sin(math.radians(a0)))
    p1 = (cx + r * math.cos(math.radians(a1)), cy + r * math.sin(math.radians(a1)))
    return Path().M(*p0).A(r, *p1, large=1 if sweep > 180 else 0, sweep=1).s()


def poly(pts, closed=False, r=0.0):
    """Polyline with optional rounded corners of centreline radius r at every interior vertex,
    drawn as exact circular fillets (not chord approximations)."""
    n = len(pts)
    radius = (lambda i: r.get(i, 0.0)) if isinstance(r, dict) else (lambda i: r)
    if isinstance(r, dict) and not any(r.values()):
        r = 0
    if not isinstance(r, dict) and r <= 0:
        p = Path().M(*pts[0])
        for q in pts[1:]:
            p.L(*q)
        return (p.Z() if closed else p).s()
    out = Path()
    verts = list(range(n)) if closed else list(range(1, n - 1))
    first = True
    seq = list(range(n)) + ([0] if closed else [])
    pending_start = None
    for idx, i in enumerate(seq[:-1] if closed else seq):
        x, y = pts[i]
        if i in verts and radius(i) > 0:
            rr = radius(i)
            px, py = pts[i - 1]
            nx, ny = pts[(i + 1) % n]
            v1 = (px - x, py - y); v2 = (nx - x, ny - y)
            l1, l2 = math.hypot(*v1), math.hypot(*v2)
            u1 = (v1[0] / l1, v1[1] / l1); u2 = (v2[0] / l2, v2[1] / l2)
            cosang = max(-1, min(1, u1[0] * u2[0] + u1[1] * u2[1]))
            ang = math.acos(cosang)
            t = rr / math.tan(ang / 2) if ang > 1e-6 else 0
            a = (x + u1[0] * t, y + u1[1] * t); b = (x + u2[0] * t, y + u2[1] * t)
            cross = u1[0] * u2[1] - u1[1] * u2[0]
            sweep = 1 if cross < 0 else 0
            if first:
                out.M(*a); first = False; pending_start = a
            else:
                out.L(*a)
            out.A(rr, *b, sweep=sweep)
        else:
            if first:
                out.M(x, y); first = False
            else:
                out.L(x, y)
    if closed:
        out.Z()
    return out.s()


# ---- grid helpers -----------------------------------------------------------
class Grid:
    """Coordinates for grid n. c = centre; e0/e1 = the stroke-centre extremes (1.5 and n-1.5),
    so a 1-unit stroke's ink spans 1..n-1."""

    def __init__(self, n):
        self.n = n
        self.c = n / 2
        self.e0 = 1.5
        self.e1 = n - 1.5
        self.k = n / 16

    def s(self, v16):
        """Scale a 16-grid length to this grid, unsnapped (for curves and diagonals)."""
        return v16 * self.k

    def px(self, v16):
        """A 16-grid coordinate mapped to this grid and put on a pixel centre (k + 0.5)."""
        v = self.c + (v16 - 8) * self.k
        return math.floor(v) + 0.5

    def edge(self, v16):
        """A 16-grid coordinate mapped to this grid and put on a pixel edge (whole number)."""
        v = self.c + (v16 - 8) * self.k
        return float(round(v))

    def at(self, v16):
        """A 16-grid coordinate mapped to this grid, unsnapped."""
        return self.c + (v16 - 8) * self.k
