"""run.py check|review <names...|all>
check: automated gates at 16 and 20 for each glyph, and its review card.
review: the gates, the card, then one Astra review per glyph (4 at a time)."""
import json, os, subprocess, sys, concurrent.futures as cf
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glyphs2 import GLYPHS
from checks import check
from card import card

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "out")
os.makedirs(OUT, exist_ok=True)
mode, names = sys.argv[1], sys.argv[2:]
if names == ["all"] or not names:
    names = list(GLYPHS)
status_path = os.path.join(OUT, "status.json")
status = json.load(open(status_path)) if os.path.exists(status_path) else {}


def gate(name):
    g = GLYPHS[name]
    d = []
    for n in (16, 20):
        d += [f"{n}px: {x}" for x in check(name, g["fn"](n), n, g["small"], g["offcentre"])]
    card(name, g["fn"], g["styles"], os.path.join(OUT, f"{name}.png"))
    return d


def review(name):
    out = os.path.join(OUT, f"{name}.review.json")
    subprocess.run(["bash", os.path.join(HERE, "review.sh"), name, os.path.join(OUT, f"{name}.png"), out,
                    GLYPHS[name]["meaning"]], timeout=900)
    try:
        txt = open(out).read()
        txt = txt[txt.find("{"): txt.rfind("}") + 1]
        return json.loads(txt)
    except Exception as e:  # fail-direction: an unreadable review is not a pass
        return {"verdict": "ERROR", "defects": [f"review unreadable: {e}"]}


gated = {}
for name in names:
    gated[name] = gate(name)
    print(f"{name:16} gates: {'OK' if not gated[name] else '; '.join(gated[name])}")
if mode == "review":
    todo = [n for n in names if not gated[n]]
    with cf.ThreadPoolExecutor(max_workers=4) as ex:
        for name, res in zip(todo, ex.map(review, todo)):
            status[name] = res
            print(f"{name:16} Astra: {res['verdict']}")
            for d in res.get("defects", []):
                print(f"    - {d}")
    json.dump(status, open(status_path, "w"), indent=1)
if any(gated.values()):
    sys.exit(1)
