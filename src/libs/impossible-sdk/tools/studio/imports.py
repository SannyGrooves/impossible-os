"""Each function a program imports, the tier that allows it, and whether Impossible OS has it yet."""
import json
from pathlib import Path

from common import ROOT, StudioError

import check_imports  # tools/, put on the path by studio.py


def tier_of(sdk_root=ROOT):
    """{(dll, function): (tier, tier name)} of every statically importable function."""
    data = json.loads((Path(sdk_root) / "abi/tiers.json").read_text(encoding="utf-8"))
    table = {}
    for tier in data["tiers"]:
        for dll, names in tier["functions"].items():
            for fn in names:
                table.setdefault((dll.strip().lower(), fn.strip()), (tier["tier"], tier["name"]))
    return table


def report(exe, os_root=None, sdk_root=ROOT):
    try:
        data = Path(exe).read_bytes()
        image = check_imports.Image(data)
        pairs = list(image.imports())
    except (OSError, ValueError, IndexError) as exc:
        raise StudioError(f"{exe} cannot be read as a 64-bit Windows program: {exc}") from None
    tiers = tier_of(sdk_root)
    os_state = {}
    if os_root is not None:
        import needs
        for f in needs.report(os_root, sdk_root)["functions"]:
            os_state[(f["dll"], f["function"])] = (f["state"], [s["section"] for s in f["sections"]])
    rows, outside = [], []
    for dll, name in pairs:
        if name in (check_imports.ORDINAL, check_imports.BOUND, check_imports.NOTHING):
            outside.append(f"{dll}: {name}")
            continue
        found = tiers.get((dll, name))
        state, sections = os_state.get((dll, name), (None, []))
        rows.append({"dll": dll, "function": name, "tier": found[0] if found else None,
                     "tier_name": found[1] if found else None, "os": state, "os_sections": sections})
        if not found:
            outside.append(f"{dll}!{name}: in no tier")
    known = [r["tier"] for r in rows if r["tier"] is not None]
    tier = None if outside else max(known, default=0)
    return {"exe": str(exe), "imports": rows, "tier": tier, "outside": outside,
            "os_checked": os_root is not None,
            "os_ready": None if os_root is None else all(r["os"] == "done" for r in rows)}


def text(rep):
    lines = []
    for r in sorted(rep["imports"], key=lambda r: (r["tier"] if r["tier"] is not None else 99, r["dll"], r["function"])):
        tier = f"tier {r['tier']}" if r["tier"] is not None else "no tier"
        os_part = f"  OS: {r['os']}" if rep["os_checked"] else ""
        lines.append(f"  {tier:<8} {r['dll']}!{r['function']}{os_part}")
    for o in rep["outside"]:
        lines.append(f"  refused  {o}")
    head = f"imports: {Path(rep['exe']).name}: {len(rep['imports'])} functions"
    head += f", needs tier {rep['tier']}" if rep["tier"] is not None else ", fits no tier"
    if rep["os_checked"]:
        done = sum(r["os"] == "done" for r in rep["imports"])
        head += f"; {done} of {len(rep['imports'])} done on Impossible OS"
    return "\n".join([head, *lines])
