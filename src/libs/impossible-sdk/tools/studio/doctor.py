"""Is this machine ready to build, test and maintain the SDK and its bridge to Impossible OS?

Each check returns (name, state, detail, fix) with state ok, warn or fail. A fail stops work the check
names; a warn is something this machine can live without (a reviewer, a test display).
"""
import importlib.metadata
import os
import platform
import shutil
import subprocess
import sys

from common import ROOT, StudioError, find_os, run, tool

TEST_PACKAGES = {"pillow": "13.0.0", "resvg-py": "0.5.0"}  # what build.yml installs


def check_python():
    v = sys.version_info
    ok = v >= (3, 12)
    return ("python", "ok" if ok else "fail", f"{platform.python_implementation()} {v.major}.{v.minor}.{v.micro}",
            None if ok else "use Python 3.12 or newer (py -3.15 on Windows, python3 in WSL)")


def check_host():
    if os.name == "nt":
        return ("host", "ok", f"Windows {platform.version()}", None)
    release = platform.release().lower()
    kind = "WSL" if "microsoft" in release or "wsl" in release else platform.system()
    return ("host", "ok", f"{kind} {platform.release()}", None)


def check_toolchain(runner=tool):
    try:
        res = runner("bootstrap.py", "--check", "--no-checkout", timeout=300)
    except subprocess.TimeoutExpired:
        return ("toolchain", "fail", "bootstrap.py --check took over 300 s", "run python tools/bootstrap.py")
    last = (res.stdout or res.stderr or "").strip().splitlines()[-1:] or [""]
    if res.returncode == 0:
        return ("toolchain", "ok", last[0].removeprefix("bootstrap: "), None)
    return ("toolchain", "fail", last[0], "run python tools/bootstrap.py, then check again")


def check_test_packages(version=importlib.metadata.version):
    wrong = []
    for name, want in TEST_PACKAGES.items():
        try:
            got = version(name)
        except importlib.metadata.PackageNotFoundError:
            got = None
        if got != want:
            wrong.append(f"{name} {got or 'missing'} (want {want})")
    if wrong:
        pins = " ".join(f'"{n}=={v}"' for n, v in TEST_PACKAGES.items())
        return ("test packages", "fail", "; ".join(wrong), f"python -m pip install {pins}")
    return ("test packages", "ok", ", ".join(f"{n} {v}" for n, v in TEST_PACKAGES.items()), None)


def check_host_compiler(env=None, which=shutil.which):
    env = os.environ if env is None else env
    if env.get("CC"):
        return ("host compiler", "ok", f"CC={env['CC']}", None)
    for name in ("cc", "clang", "gcc"):
        found = which(name)
        if found:
            return ("host compiler", "ok", found, None)
    if os.name == "nt":
        return ("host compiler", "ok", "none on PATH; build.py names the pinned clang as CC", None)
    return ("host compiler", "fail", "no cc, clang or gcc on PATH", "install a C compiler (apt install clang)")


def check_winui():
    sys.path.insert(0, str(ROOT / "tools/winui"))
    import fetch
    pin, package_pin = fetch.load_pins()
    out = []
    head = fetch.sources_head(fetch.sources_dir())
    if head == pin["commit"]:
        out.append(("WinUI sources", "ok", f"{fetch.sources_dir()} at {pin['commit'][:12]}", None))
    else:
        out.append(("WinUI sources", "fail", f"{fetch.sources_dir()}: {head or 'missing'}",
                    "python tools/winui/fetch.py sources"))
    if fetch.package_ok(fetch.packages_root(), package_pin):
        out.append(("WinUI package", "ok", f"{package_pin['version']}", None))
    else:
        out.append(("WinUI package", "fail", f"{package_pin['version']} missing or changed",
                    "python tools/winui/fetch.py package"))
    return out


def check_remotes(git=None):
    git = git or (lambda *a: run(["git", "-C", str(ROOT), *a], timeout=30))
    res = git("remote", "-v")
    if res.returncode != 0:
        return [("git remotes", "fail", "not a git checkout", None)]
    remotes = {}
    for line in res.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            remotes.setdefault(parts[0], {})[parts[2].strip("()")] = parts[1]
    out = []
    origin = remotes.get("origin", {})
    out.append(("origin", "ok" if origin else "fail", origin.get("push", "missing"),
                None if origin else "git remote add origin <your fork>"))
    upstream = remotes.get("upstream", {})
    if not upstream:
        out.append(("upstream", "warn", "missing", "git remote add upstream https://github.com/rizonesoft/ImpossibleSDK"))
    else:
        safe = "github.com" not in upstream.get("push", "")
        out.append(("upstream", "ok" if safe else "warn",
                    f"{upstream.get('fetch')} (push {'disabled' if safe else 'enabled'})",
                    None if safe else "git remote set-url --push upstream no-push-to-upstream"))
    return out


def check_identity(git=None):
    git = git or (lambda *a: run(["git", "-C", str(ROOT), *a], timeout=30))
    name, email = (git("config", key).stdout.strip() for key in ("user.name", "user.email"))
    if name and email:
        return ("git identity", "ok", f"{name} <{email}>", None)
    return ("git identity", "warn", "user.name or user.email not set: commits and studio sync's merge need them",
            "git config user.name \"Your Name\"; git config user.email you@example.com")


def check_reviewer(which=shutil.which):
    found = [name for name in ("codex", "agy") if which(name)]
    if found:
        return ("reviewer", "ok", f"{', '.join(found)} on PATH", None)
    return ("reviewer", "warn", "no codex or agy: sections can be built and reviewed, not stamped",
            "see docs/fork/review.md")


def check_os(explicit=None):
    try:
        path, how = find_os(explicit)
    except StudioError as exc:
        return ("OS checkout", "warn", str(exc), "pass --os PATH or set IMPOSSIBLE_OS")
    return ("OS checkout", "ok", f"{path} ({how})", None)


def checks(os_path=None):
    out = [check_python(), check_host(), check_toolchain(), check_test_packages(), check_host_compiler()]
    out += check_winui()
    out += check_remotes()
    out += [check_identity(), check_reviewer(), check_os(os_path)]
    return out


def text(results):
    mark = {"ok": "ok  ", "warn": "warn", "fail": "FAIL"}
    lines = []
    for name, state, detail, fix in results:
        lines.append(f"{mark[state]}  {name}: {detail}")
        if fix:
            lines.append(f"      fix: {fix}")
    fails = sum(r[1] == "fail" for r in results)
    warns = sum(r[1] == "warn" for r in results)
    lines.append(f"doctor: {len(results)} checks, {fails} failed, {warns} warnings")
    return "\n".join(lines)
