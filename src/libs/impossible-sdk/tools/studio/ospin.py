"""Stage this SDK commit into an Impossible OS checkout through the OS's own import tool.

The OS owns its import: `scripts/imports.py --pull impossible-sdk --to <commit>` clones the SDK, checks
the commit is on its main, copies the listed top-level entries into src/libs/impossible-sdk and stages
them with the ledger row. Studio checks what that tool would refuse before running it, points it at
this fork (IMPOSSIBLE_REMOTE), and runs it in WSL on Windows, since the OS's scripts need a POSIX host.
Studio never commits in the OS checkout; the staged change is reviewed and committed there.
"""
import json
import os
import re
from pathlib import PureWindowsPath

from common import ROOT, StudioError, local_config, run

SOURCE = "impossible-sdk"
LEFT = {".agents", ".claude", ".codex", ".conclave", ".gitattributes", ".gitignore", ".github", "AGENTS.md",
        "CLAUDE.md", "CODEX.md", "GEMINI.md", "README.md", "docs", "helio.conf", "scripts", "todo"}  # scripts/imports.py


def _git(*args):
    return run(["git", "-C", str(ROOT), *args], timeout=60)


def wsl_location(path):
    """(distribution or None, Linux path) of a Windows path: C:\\x -> (None, /mnt/c/x),
    \\\\wsl.localhost\\Ubuntu\\home\\me -> (Ubuntu, /home/me); \\\\wsl$\\ is read the same way."""
    p = PureWindowsPath(path)
    if p.drive.endswith(":"):
        return None, "/mnt/" + p.drive[0].lower() + "/" + "/".join(p.parts[1:])
    unc = p.drive.lstrip("\\").split("\\")
    if len(unc) == 2 and unc[0].lower() in ("wsl.localhost", "wsl$") and unc[1]:
        return unc[1], "/" + "/".join(p.parts[1:])
    raise StudioError(f"{path} is neither on a Windows drive nor in a WSL distribution")


def wsl_path(path):
    """C:\\Users\\me\\x -> /mnt/c/Users/me/x."""
    distro, linux = wsl_location(path)
    if distro is not None:
        raise StudioError(f"{path} is inside WSL ({distro}), not on a Windows drive")
    return linux


def plan(os_root, git=_git, ledger=None):
    """What the pull would do and what it would refuse, without running it."""
    head = git("rev-parse", "HEAD").stdout.strip()
    if not re.fullmatch(r"[0-9a-f]{40}", head):
        raise StudioError("the SDK has no commit")
    problems = []
    if git("status", "--porcelain").stdout.strip():
        problems.append("the SDK has uncommitted changes; the OS imports commits only")
    if git("merge-base", "--is-ancestor", head, "origin/main").returncode != 0:
        problems.append(f"{head[:12]} is not on the fork's main (push it first); the OS imports what main holds")
    url = git("remote", "get-url", "origin").stdout.strip()
    owner = re.search(r"github\.com[:/]([^/\s]+)/", url)
    if not owner:
        problems.append(f"origin {url or '(none)'} is not a GitHub repository")
    if ledger is None:
        ledger = json.loads((os_root / "todo/imports.json").read_text(encoding="utf-8"))
    source = ledger.get("sources", {}).get(SOURCE)
    if source is None:
        raise StudioError(f"the OS ledger has no source {SOURCE}")
    top = {line for line in git("ls-tree", "--name-only", "HEAD").stdout.splitlines() if line}
    unlisted = sorted(top - set(source["from"]) - LEFT)
    if unlisted:
        problems.append(f"the OS ledger's from list lacks {', '.join(unlisted)}: add them to "
                        f"sources.{SOURCE}.from in todo/imports.json, or the OS refuses the pull")
    gone = sorted(set(source["from"]) - top)
    if gone:
        problems.append(f"the OS ledger lists {', '.join(gone)}, which this commit does not have")
    return {"commit": head, "remote": f"https://github.com/{owner[1]}" if owner else None,
            "pinned": source.get("commit"), "path": source["path"], "problems": problems}


def command(os_root, info, os_name=None):
    os_name = os_name or os.name
    pull = ["python3", "scripts/imports.py", "--pull", SOURCE, "--to", info["commit"]]
    if os_name != "nt":
        return pull, {"IMPOSSIBLE_REMOTE": info["remote"]}, str(os_root)
    inside, linux = wsl_location(os_root)
    distro = inside or local_config().get("studio", {}).get("wsl_distro")
    wsl = ["wsl.exe", *(["-d", distro] if distro else []), "--cd", linux, "--",
           "env", f"IMPOSSIBLE_REMOTE={info['remote']}", *pull]
    return wsl, {}, None


def pin(os_root, dry_run=False, runner=run, git=_git, os_name=None):
    info = plan(os_root, git=git)
    cmd, extra, cwd = command(os_root, info, os_name)
    info["command"] = cmd
    info["ran"] = False
    if dry_run or info["problems"]:
        return info
    env = {**os.environ, **extra} if extra else None
    res = runner(cmd, timeout=1800, cwd=cwd, env=env)
    info["ran"] = True
    info["returncode"] = res.returncode
    info["output"] = (res.stdout + res.stderr).strip()[-2000:]
    if res.returncode != 0:
        raise StudioError(f"the OS refused the pull: {info['output'][-600:]}")
    return info


def text(info):
    lines = [f"os-pin: SDK {info['commit'][:12]} into {info['path']} "
             f"(pinned now: {(info['pinned'] or 'nothing')[:12]}), from {info['remote']}"]
    for p in info["problems"]:
        lines.append(f"  blocked: {p}")
    lines.append("  command: " + " ".join(info["command"]))
    if info["ran"]:
        lines.append("  staged in the OS checkout; review it and commit it there with the import section")
        if info.get("output"):
            lines.append("  " + info["output"].splitlines()[-1])
    elif not info["problems"]:
        lines.append("  dry run: nothing changed")
    return "\n".join(lines)
