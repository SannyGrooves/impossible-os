"""A review card per glyph: for each style, the vector outline on its grid, the real 16 px and
20 px pixels magnified on a pixel grid, and true size on light and dark."""
from PIL import Image, ImageDraw

from render import svg, raster, LIGHT, DARK


def pixel_view(parts, n, style, scale):
    im = raster(svg(parts, n, style, LIGHT), n)
    bg = Image.new("RGBA", im.size, LIGHT["bg"]); bg.alpha_composite(im)
    big = bg.resize((n * scale, n * scale), Image.NEAREST).convert("RGB")
    d = ImageDraw.Draw(big)
    for k in range(n + 1):
        d.line([(k * scale, 0), (k * scale, n * scale)], fill="#C9D3DD")
        d.line([(0, k * scale), (n * scale, k * scale)], fill="#C9D3DD")
    return big


def vector_view(parts, n, style, size=256):
    im = raster(svg(parts, n, style, LIGHT), size)
    base = Image.new("RGBA", (size, size), "#FFFFFF")
    d = ImageDraw.Draw(base)
    step = size / n
    for k in range(n + 1):
        c = "#7FA7D0" if k in (1, n - 1) else "#E3E8EE"
        d.line([(k * step, 0), (k * step, size)], fill=c)
        d.line([(0, k * step), (size, k * step)], fill=c)
    base.alpha_composite(im)
    return base.convert("RGB")


def card(name, g, styles, path):
    rows = []
    for st in styles:
        p16, p20 = g(16), g(20)
        tiles = [vector_view(p16, 16, st), pixel_view(p16, 16, st, 16), pixel_view(p20, 20, st, 13)]
        true = Image.new("RGB", (120, 256), "#FFFFFF")
        y = 8
        for pal in (LIGHT, DARK):
            for n, parts in ((16, p16), (20, p20)):
                t = Image.new("RGBA", (40, 40), pal["bg"])
                t.alpha_composite(raster(svg(parts, n, st, pal), n), ((40 - n) // 2, (40 - n) // 2))
                true.paste(t.convert("RGB"), (10 if n == 16 else 60, y))
            y += 48
        rows.append((st, tiles + [true]))
    W = 256 * 3 + 120 + 5 * 12
    H = len(rows) * (256 + 34) + 40
    out = Image.new("RGB", (W, H), "#EDEDED")
    d = ImageDraw.Draw(out)
    d.text((12, 10), f"{name}   [vector 16-grid | 16 px pixels | 20 px pixels | true size 16 & 20, light & dark]", fill="#1B1B1B")
    y = 36
    for st, tiles in rows:
        d.text((12, y), st, fill="#1B1B1B")
        x = 12
        for t in tiles:
            out.paste(t, (x, y + 16)); x += t.width + 12
        y += 256 + 34
    out.save(path)
