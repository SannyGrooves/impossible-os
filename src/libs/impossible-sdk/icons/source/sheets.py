import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from PIL import Image, ImageDraw
from glyphs2 import GLYPHS
from render import svg, raster, LIGHT, DARK
OUT = sys.argv[1]
for st in ("regular", "filled", "accent"):
    names = [n for n, g in GLYPHS.items() if st in g["styles"]]
    cols, cell = 10, 120
    rows = (len(names) + cols - 1) // cols
    im = Image.new("RGB", (cols * cell, rows * cell), "#E9E9E9")
    d = ImageDraw.Draw(im)
    for i, name in enumerate(names):
        g = GLYPHS[name]["fn"]
        x, y = (i % cols) * cell, (i // cols) * cell
        big = raster(svg(g(16), 16, st, LIGHT), 64)
        bg = Image.new("RGBA", (64, 64), "#FFFFFF"); bg.alpha_composite(big)
        im.paste(bg.convert("RGB"), (x + 28, y + 4))
        for j, (pal, n) in enumerate(((LIGHT, 16), (LIGHT, 20), (DARK, 16), (DARK, 20))):
            t = Image.new("RGBA", (26, 26), pal["bg"])
            t.alpha_composite(raster(svg(g(n), n, st, pal), n), ((26 - n) // 2, (26 - n) // 2))
            im.paste(t.convert("RGB"), (x + 6 + j * 27, y + 72))
        d.text((x + 4, y + 101), name[:18], fill="#1B1B1B")
    im.save(os.path.join(OUT, f"final-{st}.png"))
    print(st, len(names))
