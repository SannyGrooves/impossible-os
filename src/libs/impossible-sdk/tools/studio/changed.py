"""Which test modules a change touches, so a section is built with targeted tests and CI runs the rest.

A module is chosen when it is itself changed, or when its text names a changed file by its path from the
repository root or by its file name. A change to shared build machinery (CMake, the toolchain pins,
tools/build.py, the tier list) chooses every module, since any test may depend on it.
"""
import re
from pathlib import Path

from common import ROOT, run

EVERYTHING = ("CMakeLists.txt", "toolchain.json", "parts.json", "abi/tiers.json", "tools/build.py",
              "tools/bootstrap.py", "cmake/")


def changed_files(base="HEAD", git=None):
    """Paths changed against base, staged or not, plus untracked files, relative to the root."""
    git = git or (lambda *a: run(["git", "-C", str(ROOT), *a], timeout=60))
    found = set()
    for args in (("diff", "--name-only", base), ("ls-files", "--others", "--exclude-standard")):
        res = git(*args)
        if res.returncode == 0:
            found.update(line.strip() for line in res.stdout.splitlines() if line.strip())
    return sorted(found)


def modules_for(paths, tests_dir=None):
    tests_dir = Path(tests_dir or ROOT / "tests")
    modules = sorted(p for p in tests_dir.glob("test_*.py"))
    if any(p == e or (e.endswith("/") and p.startswith(e)) for p in paths for e in EVERYTHING):
        return [m.stem for m in modules], "shared build machinery changed"
    chosen = set()
    texts = {m.stem: m.read_text(encoding="utf-8", errors="replace") for m in modules}
    for path in paths:
        p = Path(path)
        if p.parent.as_posix() == "tests" and p.name.startswith("test_") and p.suffix == ".py":
            chosen.add(p.stem)
            continue
        if p.name.startswith("test_") and p.suffix == ".py" and "tests" in p.parts:
            continue  # a nested test folder has its own runner
        needles = {path}
        if len(p.stem) >= 4:
            needles.add(p.name)
        for stem, body in texts.items():
            if any(re.search(r"(?<![\w.-])" + re.escape(n) + r"(?![\w-])", body) for n in needles):
                chosen.add(stem)
    return sorted(chosen), None
