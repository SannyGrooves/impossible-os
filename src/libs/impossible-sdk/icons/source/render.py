"""Render a glyph's parts to SVG in each style, and to pixels for checks and review cards."""
import io
import re

LIGHT = {"fg": "#1B1B1B", "acc": "#005FB8", "bg": "#F3F3F3"}
DARK = {"fg": "#FFFFFF", "acc": "#60CDFF", "bg": "#202020"}


def svg(parts, n, style, pal=None, ident="g", size=None):
    fg = pal["fg"] if pal else "currentColor"
    ac = pal["acc"] if pal else "currentColor"
    defs, group, m = [], [], 0
    for p in parts:
        if p.role == "cutout" and style != "filled":
            continue                                  # a cut-out exists only in the Filled style
        if p.only == "filled" and style != "filled" or p.only == "outline" and style == "filled":
            continue
        knock = p.hole or (style == "filled" and (p.inner or p.role == "cutout"))
        if knock or p.gap:
            m += 1
            mid = f"{ident}{n}{style[0]}{m}"
            if knock:
                if p.role == "solid":
                    cut = f'<path d="{p.d}" fill="#000"/>'
                elif p.knock_solid or p.role == "cutout":
                    kd = p.knock_d or p.d
                    # a supplied cut shape is exact; only a part's own outline is widened by its stroke
                    sw = 0 if (p.role == "cutout" or p.knock_d) else p.w
                    cut = f'<path d="{kd}" fill="#000" stroke="#000" stroke-width="{sw}"/>'
                else:
                    kd = p.knock_d if (p.knock_d and not p.hole) else p.d
                    cut = (f'<path d="{kd}" fill="none" stroke="#000" stroke-width="{p.knock_w if style == "filled" else p.w}" '
                           f'stroke-linecap="round" stroke-linejoin="round"/>')
            else:
                f = "#000" if (p.closed or p.role == "solid") else "none"
                cut = (f'<path d="{p.d}" fill="{f}" stroke="#000" stroke-width="{p.w + 2 * p.gap_w}" '
                       f'stroke-linecap="round" stroke-linejoin="round"/>')
            defs.append(f'<mask id="{mid}" maskUnits="userSpaceOnUse" x="0" y="0" width="{n}" height="{n}">'
                        f'<rect width="{n}" height="{n}" fill="#fff"/>{cut}</mask>')
            if group:
                group = [f'<g mask="url(#{mid})">{"".join(group)}</g>']
            if knock:
                continue
        acc = style == "accent" and p.acc
        col = ac if acc else fg
        layer = ' data-layer="accent"' if (acc and not pal) else ""
        if p.role == "solid":
            group.append(f'<path{layer} d="{p.d}" fill="{col}"/>')
        elif style == "filled" and p.fill:
            group.append(f'<path{layer} d="{p.d}" fill="{col}" stroke="{col}" stroke-width="{p.w}" '
                         f'stroke-linejoin="round"/>')
        else:
            # a cap belongs only on an open path: on a closed one some renderers draw a stray cap at the close
            cap = '' if p.d.rstrip().endswith("Z") else ' stroke-linecap="round"'
            group.append(f'<path{layer} d="{p.d}" fill="none" stroke="{col}" stroke-width="{p.w}"'
                         f'{cap} stroke-linejoin="round"/>')
    d = f"<defs>{''.join(defs)}</defs>" if defs else ""
    w = size or n
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {n} {n}" width="{w}" height="{w}">'
            f'{d}{"".join(group)}</svg>')


def raster(svg_text, size):
    import resvg_py
    from PIL import Image
    s = re.sub(r'width="\d+" height="\d+">', f'width="{size}" height="{size}">', svg_text, count=1)
    return Image.open(io.BytesIO(bytes(resvg_py.svg_to_bytes(svg_string=s)))).convert("RGBA")
