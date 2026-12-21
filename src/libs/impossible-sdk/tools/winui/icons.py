#!/usr/bin/env python3
"""Compile Impossible Symbols (icons/source/glyphs2.py + manifest.json + legacy-aliases.json)
into freestanding portable C tables ui/icon_data.h and ui/icon_data.c.

Usage:
  python3 tools/winui/icons.py          # regenerate ui/icon_data.h and ui/icon_data.c
  python3 tools/winui/icons.py --check  # exit non-zero if ui/icon_data.{h,c} or manifest mirror flags drifted
"""
from __future__ import annotations

import json
import math
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
ICONS_DIR = ROOT / "icons"
ICONS_SRC = ICONS_DIR / "source"
OUT_H = ROOT / "ui" / "icon_data.h"
OUT_C = ROOT / "ui" / "icon_data.c"

sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ICONS_SRC))

import export as icon_export
import glyphs2 as icon_glyphs
import templates as tpl_mod


# Preserve existing public im_icon_id ABI values at the front of the enum.
PINNED_ENUM_SLOTS = [
    ("Clear", "IM_ICON_DISMISS", 16),
    ("CheckMark", "IM_ICON_CHECKMARK", 16),
    ("ChromeMaximize", "IM_ICON_WINDOW_MAXIMIZE", 10),
    ("ChromeRestore", "IM_ICON_WINDOW_RESTORE", 10),
]

STYLE_ORDER = ("regular", "filled", "accent")
GRID_ORDER = (16, 20)

OP_FILL = 0
OP_STROKE = 1
OP_FILL_STROKE = 2
OP_CUT_FILL = 3
OP_CUT_STROKE = 4
OP_CUT_FILL_STROKE = 5

FLAG_ACCENT = 1
FLAG_CLOSED = 2


def _to_upper_snake(name: str) -> str:
    s1 = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", name)
    s2 = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", s1)
    s3 = re.sub(r"([A-Za-z])([0-9])", r"\1_\2", s2)
    return "IM_ICON_" + s3.upper()


def _parse_codepoint(cp_str: str) -> int:
    if not cp_str.startswith("U+"):
        raise ValueError(f"bad codepoint {cp_str!r}")
    return int(cp_str[2:], 16)


def _fx16(val: float) -> int:
    return int(round(val * 65536.0))


def load_manifest_and_aliases() -> tuple[list[dict], dict[int, str]]:
    manifest = json.loads((ICONS_DIR / "manifest.json").read_text(encoding="utf-8"))
    aliases_raw = json.loads((ICONS_DIR / "legacy-aliases.json").read_text(encoding="utf-8"))
    aliases = {_parse_codepoint(k): v for k, v in aliases_raw.items()}
    return manifest, aliases


def build_icon_mapping(manifest: list[dict]) -> tuple[list[tuple[str, str, int, dict]], dict[str, str], dict[str, str]]:
    by_name = {entry["name"]: entry for entry in manifest}
    ordered: list[tuple[str, str, int, dict]] = []
    seen: set[str] = set()
    aliases_c: dict[str, str] = {}

    for glyph_name, primary_enum, intrinsic_dip in PINNED_ENUM_SLOTS:
        if glyph_name not in by_name:
            raise RuntimeError(f"pinned glyph {glyph_name!r} missing from icons/manifest.json")
        ordered.append((glyph_name, primary_enum, intrinsic_dip, by_name[glyph_name]))
        seen.add(glyph_name)
        canonical_alias = _to_upper_snake(glyph_name)
        if canonical_alias != primary_enum:
            aliases_c[canonical_alias] = primary_enum

    for entry in manifest:
        name = entry["name"]
        if name in seen:
            continue
        enum_name = _to_upper_snake(name)
        ordered.append((name, enum_name, 16, entry))
        seen.add(name)

    name_to_enum = {gname: ename for gname, ename, _, _ in ordered}
    return ordered, name_to_enum, aliases_c


def _arc_to_cubics(x0: float, y0: float, rx: float, ry: float, angle_deg: float,
                   large_arc: bool, sweep: bool, x1: float, y1: float) -> list[dict]:
    """Convert an SVG endpoint-parameterized elliptical arc into <= 45-degree IM_PATH_CUBIC segments (W3C SVG F.6.5/F.6.6)."""
    if abs(x0 - x1) < 1e-9 and abs(y0 - y1) < 1e-9:
        return []
    rx = abs(rx)
    ry = abs(ry)
    if rx < 1e-9 or ry < 1e-9:
        return [{"cmd": 1, "x1": _fx16(x1), "y1": _fx16(y1), "x2": 0, "y2": 0, "x3": 0, "y3": 0,
                 "angle_deg": 0, "large_arc": False, "sweep": False}]
    phi = math.radians(angle_deg)
    cosphi, sinphi = math.cos(phi), math.sin(phi)
    dx2, dy2 = (x0 - x1) * 0.5, (y0 - y1) * 0.5
    x1p = cosphi * dx2 + sinphi * dy2
    y1p = -sinphi * dx2 + cosphi * dy2
    rx2, ry2 = rx * rx, ry * ry
    x1p2, y1p2 = x1p * x1p, y1p * y1p
    lam = x1p2 / rx2 + y1p2 / ry2
    if lam > 1.0:
        s = math.sqrt(lam)
        rx *= s
        ry *= s
        rx2, ry2 = rx * rx, ry * ry
    num = max(0.0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2)
    den = rx2 * y1p2 + ry2 * x1p2
    coef = math.sqrt(num / den) if den > 1e-18 else 0.0
    if large_arc == sweep:
        coef = -coef
    cxp = coef * (rx * y1p / ry)
    cyp = coef * (-ry * x1p / rx)
    cx = cosphi * cxp - sinphi * cyp + (x0 + x1) * 0.5
    cy = sinphi * cxp + cosphi * cyp + (y0 + y1) * 0.5

    def vec_angle(ux: float, uy: float, vx: float, vy: float) -> float:
        dot = ux * vx + uy * vy
        mag = math.hypot(ux, uy) * math.hypot(vx, vy)
        ang = math.acos(max(-1.0, min(1.0, dot / mag))) if mag > 1e-18 else 0.0
        if ux * vy - uy * vx < 0.0:
            ang = -ang
        return ang

    vx0, vy0 = (x1p - cxp) / rx, (y1p - cyp) / ry
    vx1, vy1 = (-x1p - cxp) / rx, (-y1p - cyp) / ry
    theta1 = vec_angle(1.0, 0.0, vx0, vy0)
    dtheta = vec_angle(vx0, vy0, vx1, vy1)
    if not sweep and dtheta > 0.0:
        dtheta -= 2.0 * math.pi
    elif sweep and dtheta < 0.0:
        dtheta += 2.0 * math.pi

    n_segs = max(1, int(math.ceil(abs(dtheta) / (math.pi / 4.0))))
    step = dtheta / n_segs
    alpha = (4.0 / 3.0) * math.tan(step / 4.0)

    def map_pt(ex: float, ey: float) -> tuple[float, float]:
        px = cx + cosphi * (rx * ex) - sinphi * (ry * ey)
        py = cy + sinphi * (rx * ex) + cosphi * (ry * ey)
        return px, py

    out = []
    t = theta1
    for i in range(n_segs):
        t_next = theta1 + step * (i + 1)
        ct0, st0 = math.cos(t), math.sin(t)
        ct1, st1 = math.cos(t_next), math.sin(t_next)
        c1x, c1y = map_pt(ct0 - alpha * st0, st0 + alpha * ct0)
        c2x, c2y = map_pt(ct1 + alpha * st1, st1 - alpha * ct1)
        ex, ey = (x1, y1) if i == n_segs - 1 else map_pt(ct1, st1)
        out.append({
            "cmd": 3,
            "x1": _fx16(c1x), "y1": _fx16(c1y),
            "x2": _fx16(c2x), "y2": _fx16(c2y),
            "x3": _fx16(ex), "y3": _fx16(ey),
            "angle_deg": 0, "large_arc": False, "sweep": False,
        })
        t = t_next
    return out


def _compile_part_ops(parts, style: str, segs_out: list[tuple]) -> list[tuple[int, int, int, int, int]]:
    """Convert icons/source/core.py Parts into flat (op, flags, stroke_w_fx, seg_start, seg_count) commands,
    matching icons/source/render.py semantics 1:1. Elliptical arcs are lowered to cubics at generation time."""
    cmds: list[tuple[int, int, int, int, int]] = []
    has_drawn = False

    def emit_path(d_str: str) -> tuple[int, int]:
        parsed = tpl_mod.parse_path_markup(d_str, "icons/source/glyphs2.py", 1)
        start = len(segs_out)
        cur_x, cur_y = 0.0, 0.0
        sub_x, sub_y = 0.0, 0.0
        for seg in parsed["segs"]:
            cmd = seg["cmd"]
            if cmd == 0:
                cur_x, cur_y = seg["x1"] / 65536.0, seg["y1"] / 65536.0
                sub_x, sub_y = cur_x, cur_y
                segs_out.append(seg)
            elif cmd == 1:
                cur_x, cur_y = seg["x1"] / 65536.0, seg["y1"] / 65536.0
                segs_out.append(seg)
            elif cmd == 2:
                cur_x, cur_y = seg["x2"] / 65536.0, seg["y2"] / 65536.0
                segs_out.append(seg)
            elif cmd == 3:
                cur_x, cur_y = seg["x3"] / 65536.0, seg["y3"] / 65536.0
                segs_out.append(seg)
            elif cmd == 4:
                ex, ey = seg["x2"] / 65536.0, seg["y2"] / 65536.0
                cubics = _arc_to_cubics(
                    cur_x, cur_y,
                    seg["x1"] / 65536.0, seg["y1"] / 65536.0,
                    seg["angle_deg"] / 65536.0,
                    bool(seg["large_arc"]), bool(seg["sweep"]),
                    ex, ey,
                )
                segs_out.extend(cubics)
                cur_x, cur_y = ex, ey
            else:
                cur_x, cur_y = sub_x, sub_y
                segs_out.append(seg)
        return start, len(segs_out) - start

    for p in parts:
        if p.role == "cutout" and style != "filled":
            continue
        if (p.only == "filled" and style != "filled") or (p.only == "outline" and style == "filled"):
            continue

        knock = bool(p.hole or (style == "filled" and (p.inner or p.role == "cutout")))
        if knock or p.gap:
            if has_drawn:
                if knock:
                    if p.role == "solid":
                        s0, sc = emit_path(p.d)
                        cmds.append((OP_CUT_FILL, 0, 0, s0, sc))
                    elif p.knock_solid or p.role == "cutout":
                        kd = p.knock_d or p.d
                        sw = 0.0 if (p.role == "cutout" or p.knock_d) else float(p.w)
                        s0, sc = emit_path(kd)
                        if sw > 0.0:
                            cmds.append((OP_CUT_FILL_STROKE, FLAG_CLOSED if kd.rstrip().endswith("Z") else 0, _fx16(sw), s0, sc))
                        else:
                            cmds.append((OP_CUT_FILL, 0, 0, s0, sc))
                    else:
                        kd = p.knock_d if (p.knock_d and not p.hole) else p.d
                        sw = float(p.knock_w if style == "filled" else p.w)
                        s0, sc = emit_path(kd)
                        cmds.append((OP_CUT_STROKE, 0, _fx16(sw), s0, sc))
                else:
                    sw = float(p.w + 2.0 * p.gap_w)
                    s0, sc = emit_path(p.d)
                    if p.closed or p.role == "solid":
                        cmds.append((OP_CUT_FILL_STROKE, 0, _fx16(sw), s0, sc))
                    else:
                        cmds.append((OP_CUT_STROKE, 0, _fx16(sw), s0, sc))
            if knock:
                continue

        flags = FLAG_ACCENT if (style == "accent" and p.acc) else 0
        s0, sc = emit_path(p.d)
        if p.role == "solid":
            cmds.append((OP_FILL, flags, 0, s0, sc))
        elif style == "filled" and p.fill:
            cmds.append((OP_FILL_STROKE, flags | FLAG_CLOSED, _fx16(float(p.w)), s0, sc))
        else:
            if p.d.rstrip().endswith("Z"):
                flags |= FLAG_CLOSED
            cmds.append((OP_STROKE, flags, _fx16(float(p.w)), s0, sc))
        has_drawn = True

    return cmds


def generate() -> tuple[str, str]:
    manifest, aliases = load_manifest_and_aliases()
    # Verify manifest mirror flags match icons/source/export.py MIRROR_GLYPHS.
    for entry in manifest:
        if "mirror" not in entry or not isinstance(entry["mirror"], bool):
            raise RuntimeError(f"icons/manifest.json entry {entry['name']!r} missing boolean 'mirror'")
        expected_mirror = entry["name"] in icon_export.MIRROR_GLYPHS
        if entry["mirror"] != expected_mirror:
            raise RuntimeError(
                f"icons/manifest.json mirror mismatch for {entry['name']!r}: "
                f"manifest={entry['mirror']} export.py={expected_mirror}"
            )

    ordered, name_to_enum, aliases_c = build_icon_mapping(manifest)

    all_segs: list[tuple] = []
    all_cmds: list[tuple[int, int, int, int, int]] = []
    descs: list[dict] = []
    authored_variants = 0

    for gname, ename, intrinsic_dip, entry in ordered:
        if gname not in icon_glyphs.GLYPHS:
            raise RuntimeError(f"glyph {gname!r} in manifest.json not found in icons/source/glyphs2.py")
        gdef = icon_glyphs.GLYPHS[gname]
        styles_set = set(entry["styles"])
        style_mask = 0
        variants = []  # 3 styles x 2 grids = 6 entries
        for si, st in enumerate(STYLE_ORDER):
            if st in styles_set:
                style_mask |= (1 << si)
            for grid in GRID_ORDER:
                if st in styles_set:
                    parts = gdef["fn"](grid)
                    cmd_start = len(all_cmds)
                    cmds = _compile_part_ops(parts, st, all_segs)
                    all_cmds.extend(cmds)
                    variants.append((cmd_start, len(cmds)))
                    authored_variants += 1
                else:
                    variants.append((0, 0))
        descs.append({
            "name": gname,
            "enum": ename,
            "codepoint": _parse_codepoint(entry["codepoint"]),
            "intrinsic_dip": intrinsic_dip,
            "mirror": bool(entry["mirror"]),
            "style_mask": style_mask,
            "variants": variants,
        })

    # Build sorted codepoint -> im_icon_id table (manifest codepoints + legacy aliases).
    cp_map: dict[int, str] = {}
    for d in descs:
        cp = d["codepoint"]
        if cp in cp_map:
            raise RuntimeError(f"duplicate codepoint U+{cp:04X}")
        cp_map[cp] = d["enum"]
    for cp, target_name in sorted(aliases.items()):
        if target_name not in name_to_enum:
            raise RuntimeError(f"legacy alias U+{cp:04X} -> unknown glyph {target_name!r}")
        if cp in cp_map:
            raise RuntimeError(f"legacy alias U+{cp:04X} collides with manifest codepoint")
        cp_map[cp] = name_to_enum[target_name]
    cp_entries = sorted(cp_map.items())

    # Emit ui/icon_data.h
    h_lines = [
        "/* Generated by tools/winui/icons.py from icons/source/glyphs2.py and icons/manifest.json. Do not edit by hand. */",
        "#pragma once",
        "#include <stdbool.h>",
        "#include <stdint.h>",
        "#include \"theme.h\"",
        "",
        "#ifdef __cplusplus",
        "extern \"C\" {",
        "#endif",
        "",
        "/* Portable SDK icon identifiers covering all Impossible Symbols Phase A glyphs and WinUI template icons.",
        "   Values 0..4 preserve the original ABI order (NONE, DISMISS/CLEAR, CHECKMARK, WINDOW_MAXIMIZE, WINDOW_RESTORE). */",
        "typedef enum im_icon_id {",
        "    IM_ICON_NONE = 0,",
    ]
    for idx, d in enumerate(descs, start=1):
        h_lines.append(f"    {d['enum']} = {idx},")
    h_lines.append(f"    IM_ICON_COUNT = {len(descs) + 1},")
    for alias_name, target_enum in sorted(aliases_c.items()):
        h_lines.append(f"    {alias_name} = {target_enum},")
    h_lines += [
        "} im_icon_id;",
        "",
        "/* Icon visual styles authored in Impossible Symbols (Regular is always present). */",
        "typedef enum im_icon_style {",
        "    IM_ICON_REGULAR = 0,",
        "    IM_ICON_FILLED = 1,",
        "    IM_ICON_ACCENT = 2,",
        "    IM_ICON_STYLE_COUNT = 3",
        "} im_icon_style;",
        "",
        "/* Compiled icon draw/mask operations (matching icons/source/render.py). */",
        "typedef enum im_icon_op {",
        "    IM_ICON_OP_FILL = 0,",
        "    IM_ICON_OP_STROKE = 1,",
        "    IM_ICON_OP_FILL_STROKE = 2,",
        "    IM_ICON_OP_CUT_FILL = 3,",
        "    IM_ICON_OP_CUT_STROKE = 4,",
        "    IM_ICON_OP_CUT_FILL_STROKE = 5",
        "} im_icon_op;",
        "",
        "/* Icon command flag: command belongs to the accent layer (drawn in accent colour in IM_ICON_ACCENT style). */",
        "#define IM_ICON_F_ACCENT 1u",
        "/* Icon command flag: path is closed (uses flat caps instead of round caps when stroked). */",
        "#define IM_ICON_F_CLOSED 2u",
        "",
        "/* One compiled icon draw/mask command referencing im_icon_path_segs. */",
        "typedef struct im_icon_cmd {",
        "    uint8_t op;",
        "    uint8_t flags;",
        "    im_fixed stroke_width;",
        "    uint32_t seg_start;",
        "    uint16_t seg_count;",
        "} im_icon_cmd;",
        "",
        "/* Command slice for one (style, grid) variant of an icon. */",
        "typedef struct im_icon_variant {",
        "    uint32_t cmd_start;",
        "    uint16_t cmd_count;",
        "} im_icon_variant;",
        "",
        "/* Compiled metadata and variant table for one icon (indexed by im_icon_id, 0 = none). */",
        "typedef struct im_icon_desc {",
        "    const char *name;",
        "    uint32_t codepoint;",
        "    uint8_t intrinsic_dip;",
        "    uint8_t mirror;",
        "    uint8_t style_mask;",
        "    im_icon_variant variants[6]; /* [style * 2 + grid_idx], grid_idx: 0=16px, 1=20px */",
        "} im_icon_desc;",
        "",
        "/* Sorted Segoe Fluent / legacy alias codepoint lookup entry. */",
        "typedef struct im_icon_codepoint_entry {",
        "    uint32_t codepoint;",
        "    uint16_t icon_id;",
        "} im_icon_codepoint_entry;",
        "",
        "/* Total number of Segoe Fluent and legacy alias codepoints in im_icon_codepoints. */",
        f"#define IM_ICON_CODEPOINT_COUNT {len(cp_entries)}u",
        "",
        "/* Number of compiled path segments in im_icon_path_segs. */",
        f"extern const uint32_t im_icon_path_seg_count;",
        "/* Number of compiled draw/mask commands in im_icon_cmds. */",
        f"extern const uint32_t im_icon_cmd_count;",
        "/* Compiled draw and mask commands indexed by im_icon_variant. */",
        f"extern const im_icon_cmd im_icon_cmds[];",
        "/* Per-icon metadata and variant table indexed by im_icon_id. */",
        f"extern const im_icon_desc im_icon_descs[IM_ICON_COUNT];",
        "/* Number of sorted codepoint lookup entries in im_icon_codepoints. */",
        f"extern const uint32_t im_icon_codepoint_count;",
        "/* Sorted Segoe Fluent Icons and legacy alias codepoint lookup table. */",
        f"extern const im_icon_codepoint_entry im_icon_codepoints[IM_ICON_CODEPOINT_COUNT];",
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
    ]

    # Emit ui/icon_data.c
    c_lines = [
        "/* Generated by tools/winui/icons.py from icons/source/glyphs2.py and icons/manifest.json. Do not edit by hand. */",
        f"/* {len(descs)} glyphs, {authored_variants} authored (glyph, style, grid) variants, {len(cp_entries)} codepoints. */",
        "#include \"icon.h\"",
        "",
        f"const uint32_t im_icon_path_seg_count = {len(all_segs)}u;",
        "const im_path_seg im_icon_path_segs[] = {",
    ]
    for seg in all_segs:
        c_lines.append(
            f"    {{{seg['cmd']}, {seg['x1']}, {seg['y1']}, {seg['x2']}, {seg['y2']}, {seg['x3']}, {seg['y3']}, {seg['angle_deg']}, {'true' if seg['large_arc'] else 'false'}, {'true' if seg['sweep'] else 'false'}}},"
        )
    c_lines += [
        "};",
        "",
        f"const uint32_t im_icon_cmd_count = {len(all_cmds)}u;",
        "const im_icon_cmd im_icon_cmds[] = {",
    ]
    for op, fl, sw_fx, s0, sc in all_cmds:
        c_lines.append(f"    {{{op}u, {fl}u, {sw_fx}, {s0}u, {sc}u}},")
    c_lines += [
        "};",
        "",
        "const im_icon_desc im_icon_descs[IM_ICON_COUNT] = {",
        "    {\"None\", 0u, 16u, 0u, 0u, {{0u, 0u}, {0u, 0u}, {0u, 0u}, {0u, 0u}, {0u, 0u}, {0u, 0u}}},",
    ]
    for d in descs:
        vstr = ", ".join(f"{{{cs}u, {cc}u}}" for cs, cc in d["variants"])
        c_lines.append(
            f"    {{\"{d['name']}\", 0x{d['codepoint']:04X}u, {d['intrinsic_dip']}u, {1 if d['mirror'] else 0}u, {d['style_mask']}u, {{{vstr}}}}},"
        )
    c_lines += [
        "};",
        "",
        f"const uint32_t im_icon_codepoint_count = {len(cp_entries)}u;",
        "const im_icon_codepoint_entry im_icon_codepoints[] = {",
    ]
    for cp, ename in cp_entries:
        c_lines.append(f"    {{0x{cp:04X}u, (uint16_t){ename}}},")
    c_lines += [
        "};",
        "",
    ]

    return "\n".join(h_lines), "\n".join(c_lines)


def main() -> int:
    args = sys.argv[1:]
    check_mode = "--check" in args
    out_h = OUT_H
    out_c = OUT_C
    for i, a in enumerate(args):
        if a == "--h" and i + 1 < len(args):
            out_h = Path(args[i + 1])
        elif a == "--c" and i + 1 < len(args):
            out_c = Path(args[i + 1])
    h_text, c_text = generate()
    if check_mode:
        if not out_h.exists() or out_h.read_text(encoding="utf-8") != h_text:
            print("icon_data.h has drifted; run python3 tools/winui/icons.py", file=sys.stderr)
            return 1
        if not out_c.exists() or out_c.read_text(encoding="utf-8") != c_text:
            print("icon_data.c has drifted; run python3 tools/winui/icons.py", file=sys.stderr)
            return 1
        print("icons: ui/icon_data.{h,c} up to date")
        return 0

    out_h.write_text(h_text, encoding="utf-8")
    out_c.write_text(c_text, encoding="utf-8")
    print(f"wrote {out_h.relative_to(ROOT) if out_h.is_relative_to(ROOT) else out_h} and {out_c.relative_to(ROOT) if out_c.is_relative_to(ROOT) else out_c}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
