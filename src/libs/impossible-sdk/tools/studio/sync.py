"""Bring upstream's work into the fork: fetch, merge, regenerate the plan, check the graph.

The fork's own commits are already on its GitHub main, so they are never rebased: replaying them would
need a force-push. Upstream is merged instead. A conflict in a generated file (the implementation plan)
is settled by taking upstream's copy and regenerating it; any other conflict stops the merge and leaves
the tree as it was. Studio never pushes; this merge is the one commit it makes.
"""
from common import ROOT, python, run

GENERATED = ("todo/implementation-plan.md",)


def _git(*args, timeout=300):
    return run(["git", "-C", str(ROOT), *args], timeout=timeout)


def state(git=_git):
    """(dirty paths, commits only upstream has, commits only the fork has)."""
    dirty = [line[3:] for line in git("status", "--porcelain").stdout.splitlines() if line.strip()]
    res = git("rev-list", "--left-right", "--count", "upstream/main...HEAD")
    behind, ahead = (int(x) for x in res.stdout.split()) if res.returncode == 0 else (0, 0)
    return dirty, behind, ahead


def sync(dry_run=False, git=_git, out=print, graph=None):
    graph = graph or (lambda *a: run([python(), "-B", str(ROOT / "scripts/todo-graph.py"), *a], timeout=300, cwd=ROOT))
    fetched = git("fetch", "--quiet", "upstream")
    if fetched.returncode != 0:
        out(f"sync: git fetch upstream failed: {fetched.stderr.strip()}")
        return 1
    dirty, behind, ahead = state(git)
    out(f"sync: upstream has {behind} commit(s) the fork lacks; the fork has {ahead} of its own")
    if dry_run or behind == 0:
        return 0
    who = [git("config", name).stdout.strip() for name in ("user.name", "user.email")]
    if not all(who):
        out("sync: the merge commit needs a git identity; set user.name and user.email "
            "(git config user.name ..., git config user.email ...) and run sync again")
        return 1
    if dirty:
        out("sync: the working tree has uncommitted changes; commit or set them aside first:")
        for path in dirty[:20]:
            out(f"  {path}")
        return 1
    merged = git("merge", "--no-edit", "upstream/main", timeout=600)
    if merged.returncode != 0:
        conflicted = [p for p in git("diff", "--name-only", "--diff-filter=U").stdout.splitlines() if p]
        others = [p for p in conflicted if p not in GENERATED]
        if not conflicted or others:
            git("merge", "--abort")
            out("sync: the merge stopped and was undone; settle these by hand:")
            for path in others or [merged.stderr.strip() or merged.stdout.strip()]:
                out(f"  {path}")
            return 1
        for path in conflicted:
            git("checkout", "--theirs", "--", path)
        regenerated = graph("plan", "--sync")
        if regenerated.returncode != 0:
            git("merge", "--abort")
            out(f"sync: plan --sync failed, merge undone: {regenerated.stderr.strip()}")
            return 1
        git("add", "--", *conflicted)
        done = git("commit", "--no-edit")
        if done.returncode != 0:
            git("merge", "--abort")
            out(f"sync: the merge commit failed, merge undone: {done.stderr.strip() or done.stdout.strip()}")
            return 1
        out(f"sync: regenerated {', '.join(conflicted)} after the merge")
    else:
        regenerated = graph("plan", "--sync")
        changed = [line[3:] for line in git("status", "--porcelain").stdout.splitlines() if line.strip()]
        if regenerated.returncode == 0 and changed:
            out(f"sync: plan --sync changed {', '.join(changed)}; review and commit it")
    for check in (("validate", "--all"), ("plan", "--check")):
        res = graph(*check)
        if res.returncode != 0:
            out(f"sync: todo-graph.py {' '.join(check)} failed: {(res.stdout + res.stderr).strip()[-400:]}")
            return 1
    out("sync: merged upstream/main; the roadmap graph is valid and the plan current. Push when the Build is green.")
    return 0
