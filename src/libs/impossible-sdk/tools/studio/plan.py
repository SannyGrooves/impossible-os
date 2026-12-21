"""The roadmap sections this machine can build now, by phase, read from scripts/todo-graph.py."""
import json

from common import ROOT, StudioError, python, run


def _query(*args, runner=run):
    res = runner([python(), "-B", str(ROOT / "scripts/todo-graph.py"), "query", *args], timeout=120, cwd=ROOT)
    if res.returncode != 0:
        raise StudioError(f"todo-graph.py query {' '.join(args)} failed: {(res.stderr or res.stdout).strip()}")
    try:
        return json.loads(res.stdout)
    except ValueError:
        raise StudioError(f"todo-graph.py query {' '.join(args)} did not print JSON") from None


def report(every=False, runner=run):
    """{"stats", "phases": {number: name}, "ready": [...]} where ready holds this machine's rows (or all)."""
    stats = _query("stats", runner=runner)
    phases = _query("plan", runner=runner)["phases"]
    ready = _query("ready", *(() if every else ("--have", "auto")), runner=runner)
    return {"stats": stats, "phases": phases, "ready": ready, "here": not every}


def text(rep):
    s = rep["stats"]
    lines = [f"plan: {s['total']} sections, {s['verified']} verified, {s['ready']} ready, {s['blocked']} blocked; "
             f"{len(rep['ready'])} {'buildable on this machine' if rep['here'] else 'ready anywhere'}"]
    by_phase = {}
    for row in rep["ready"]:
        by_phase.setdefault(row["phase"], []).append(row)
    for phase in sorted(by_phase):
        lines.append(f"phase {phase}: {rep['phases'].get(str(phase), '?')}")
        for row in sorted(by_phase[phase], key=lambda r: (r["order"], r["ref"])):
            needs = f"  [needs {', '.join(row['needs'])}]" if row.get("needs") else ""
            lines.append(f"  {row['ref']:<14} {row['title']}{needs}")
    return "\n".join(lines)
