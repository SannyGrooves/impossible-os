"""Every tier function, the Impossible OS roadmap section that answers it, and whether it is done there.

The OS keeps one ledger row per tier section (todo/imports.json, needs with ids impossible-sdk-tier-N...)
and a function is answered when a checklist item of such a section names it, as `dll`: `F`, `G` or
`F` of `dll`. This reads the same files the same way as the OS's scripts/imports.py --needs.
"""
import json
import re
from pathlib import Path

from common import ROOT, SIGN, StudioError

ADDRESS = re.compile(r"^(todo/[^\s]+\.md) " + SIGN + r"(\d{1,5})$")
ITEM = re.compile(r"^\s*- \[([ x/])\]")
HEADING = re.compile(r"^## (\d{1,5})\. ")
TIER_ID = re.compile(r"^impossible-sdk-tier-(\d+)(?:-|$)")


def functions_of(line):
    """(dll, function) pairs of a checklist item: `dll`: `f`, `g` or `f` of `dll` (as the OS reads it)."""
    names = re.findall(r"`([^`]+)`", line)
    dlls = [n for n in names if n.lower().endswith(".dll")]
    return [(dlls[0].lower(), n) for n in names if n not in dlls] if len(dlls) == 1 else []


def tier_functions(sdk_root=ROOT):
    """[(tier, tier name, dll, function)] from abi/tiers.json, statically imported functions only."""
    data = json.loads((Path(sdk_root) / "abi/tiers.json").read_text(encoding="utf-8"))
    out = []
    for tier in data["tiers"]:
        for dll, names in tier["functions"].items():
            out.extend((tier["tier"], tier["name"], dll.strip().lower(), fn.strip()) for fn in names)
    return out


def read_sections(path):
    """{section number: {"items": [(state, line)], "status": "[x]" | "[ ]" | ...}} of one roadmap file."""
    sections, current, fenced, in_order = {}, None, False, False
    for line in Path(path).read_text(encoding="utf-8").split("\n"):
        if line.lstrip().startswith("```"):
            fenced = not fenced
            continue
        if fenced:
            continue
        if line.startswith("## "):
            in_order = line.strip() == "## Implementation Order"
            match = HEADING.match(line)
            current = int(match[1]) if match else None
            if current is not None:
                sections.setdefault(current, {"items": [], "status": None})
            continue
        if in_order and line.startswith("|"):
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            for cell in cells:
                match = re.match(SIGN + r"(\d{1,5})\b", cell)
                if match:
                    sections.setdefault(int(match[1]), {"items": [], "status": None})["status"] = cells[-1]
                    break
            continue
        item = ITEM.match(line)
        if item and current is not None:
            sections[current]["items"].append((item[1], line))
    return sections


def report(os_root, sdk_root=ROOT):
    """Map every tier function to the OS sections that name it. Returns a dict ready for JSON."""
    ledger_path = Path(os_root) / "todo/imports.json"
    try:
        ledger = json.loads(ledger_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise StudioError(f"{ledger_path} cannot be read: {exc}") from None
    owners = {}  # tier -> [(address, path, number)]
    for row in ledger.get("needs", []):
        tier = TIER_ID.match(row.get("id", ""))
        address = ADDRESS.match(row.get("section", ""))
        if tier and address:
            owners.setdefault(int(tier[1]), []).append((row["section"], address[1], int(address[2])))
    files = {}
    for rows in owners.values():
        for _, rel, _ in rows:
            if rel not in files:
                path = Path(os_root) / rel
                if not path.is_file():
                    raise StudioError(f"the OS ledger names {rel}, which is not in {os_root}")
                files[rel] = read_sections(path)
    functions = []
    for tier, tier_name, dll, fn in tier_functions(sdk_root):
        found = []
        for address, rel, number in owners.get(tier, []):
            section = files[rel].get(number, {"items": [], "status": None})
            for state, line in section["items"]:
                if (dll, fn) in functions_of(line):
                    found.append({"section": address, "item": {"x": "done", "/": "partial", " ": "open"}[state],
                                  "section_status": section["status"]})
        state = "unmapped" if not found else "done" if any(f["item"] == "done" for f in found) else "open"
        functions.append({"tier": tier, "tier_name": tier_name, "dll": dll, "function": fn,
                          "state": state, "sections": found})
    tiers = {}
    for f in functions:
        t = tiers.setdefault(f["tier"], {"tier": f["tier"], "name": f["tier_name"], "functions": 0,
                                          "done": 0, "open": 0, "unmapped": 0, "sections": []})
        t["functions"] += 1
        t[f["state"] if f["state"] != "partial" else "open"] += 1
        for s in f["sections"]:
            if s["section"] not in t["sections"]:
                t["sections"].append(s["section"])
    totals = {k: sum(f["state"] == k for f in functions) for k in ("done", "open", "unmapped")}
    return {"os": str(os_root), "functions": functions, "tiers": [tiers[k] for k in sorted(tiers)],
            "total": len(functions), **totals}


def short(address):
    """todo/10-platform-services/TODO-13-program-needs.md §10 -> TODO-13 §10."""
    match = re.match(r"^todo/[^/]+/(TODO-\d+)[^ ]* (" + SIGN + r"\d+)$", address)
    return f"{match[1]} {match[2]}" if match else address


def text(rep, every=False):
    lines = [f"needs: {rep['total']} functions in {len(rep['tiers'])} tiers; "
             f"{rep['done']} done, {rep['open']} open, {rep['unmapped']} unmapped"]
    for t in rep["tiers"]:
        where = ", ".join(short(s) for s in t["sections"]) or "no section"
        lines.append(f"  tier {t['tier']} {t['name']}: {t['functions']} functions, {t['done']} done, "
                     f"{t['open']} open, {t['unmapped']} unmapped ({where})")
    shown = rep["functions"] if every else [f for f in rep["functions"] if f["state"] == "unmapped"]
    if shown:
        lines.append("unmapped:" if not every else "functions:")
        for f in shown:
            where = ", ".join(short(s["section"]) for s in f["sections"]) or "-"
            lines.append(f"  {f['tier']}  {f['dll']}!{f['function']}  {f['state']}  {where}")
    return "\n".join(lines)
