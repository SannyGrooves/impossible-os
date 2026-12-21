#!/usr/bin/env python3
"""SDK Studio: one front door for building, proving and maintaining the SDK and its bridge to Impossible OS.

    python tools/studio/studio.py doctor              is this machine ready
    python tools/studio/studio.py build [--changed]   build, then all tests or only those a change touches
    python tools/studio/studio.py prove               the Windows half of the tests on the committed tree
    python tools/studio/studio.py new <dir> ...       start a program repository (tools/new_app.py)
    python tools/studio/studio.py app <dir> ...       build and test a program repository (tools/app_build.py)
    python tools/studio/studio.py imports <exe>       each import of a program, its tier and its OS status
    python tools/studio/studio.py needs [--os PATH]   every tier function: its OS section, done or open
    python tools/studio/studio.py plan [--all]        roadmap sections this machine can build now
    python tools/studio/studio.py ci                  last Builds on the fork and upstream
    python tools/studio/studio.py os-pin [--os PATH]  stage this SDK commit into the OS tree
    python tools/studio/studio.py sync                fetch upstream and replay the fork's commits on it
    python tools/studio/studio.py serve               the same views as a page on 127.0.0.1

Studio never commits or pushes; it writes only build/, scratch, and the paths a command names.
"""
import argparse
import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from common import StudioError, find_os, tool  # noqa: E402


def _emit(args, data, render):
    print(json.dumps(data, indent=2) if getattr(args, "json", False) else render(data))


def cmd_doctor(args):
    import doctor
    results = doctor.checks(args.os)
    if args.json:
        print(json.dumps([dict(zip(("name", "state", "detail", "fix"), r)) for r in results], indent=2))
    else:
        print(doctor.text(results))
    return 1 if any(r[1] == "fail" for r in results) else 0


def cmd_needs(args):
    import needs
    os_root, _ = find_os(args.os)
    rep = needs.report(os_root)
    _emit(args, rep, lambda r: needs.text(r, every=args.all))
    return 1 if args.strict and rep["unmapped"] else 0


def cmd_plan(args):
    import plan
    _emit(args, plan.report(every=args.all), plan.text)
    return 0


def cmd_ci(args):
    import ci
    repos = [("fork", args.repo or ci.fork_repo()), ("upstream", ci.UPSTREAM)]
    _emit(args, ci.report(repos, count=args.count), ci.text)
    return 0


def cmd_imports(args):
    import imports
    os_root = None
    try:
        os_root, _ = find_os(args.os)
    except StudioError:
        if args.os:
            raise
    rep = imports.report(Path(args.exe), os_root)
    _emit(args, rep, imports.text)
    return 0 if rep["tier"] is not None else 1


def cmd_build(args):
    if not args.changed:
        return tool("build.py", *(["--no-test"] if args.no_test else []), timeout=None, capture=False).returncode
    import changed
    paths = changed.changed_files(args.base)
    modules, why = changed.modules_for(paths)
    print(f"changed against {args.base}: {len(paths)} file(s)")
    for p in paths[:40]:
        print(f"  {p}")
    if why:
        print(f"every test module: {why}")
    if not modules:
        print("no test module names a changed file: building without tests")
        return tool("build.py", "--no-test", timeout=None, capture=False).returncode
    print(f"tests: {', '.join(modules)}")
    if args.dry_run:
        return 0
    return tool("build.py", "--tests", ",".join(modules), timeout=None, capture=False).returncode


def cmd_prove(args):
    return tool("prove.py", *args.rest, timeout=None, capture=False).returncode


def cmd_new(args):
    return tool("new_app.py", *args.rest, timeout=None, capture=False).returncode


def cmd_app(args):
    return tool("app_build.py", *args.rest, timeout=None, capture=False).returncode


def cmd_os_pin(args):
    import ospin
    os_root, _ = find_os(args.os)
    rep = ospin.pin(os_root, dry_run=args.dry_run)
    _emit(args, rep, ospin.text)
    return 0


def cmd_sync(args):
    import sync
    return sync.sync(dry_run=args.dry_run)


def cmd_serve(args):
    import serve
    return serve.serve(port=args.port, os_path=args.os)


def parser():
    p = argparse.ArgumentParser(prog="studio", description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="command", required=True)

    def add(name, func, help_text, json_flag=True, os_flag=False):
        sp = sub.add_parser(name, help=help_text)
        sp.set_defaults(func=func)
        if json_flag:
            sp.add_argument("--json", action="store_true", help="print JSON")
        if os_flag:
            sp.add_argument("--os", help="the Impossible OS checkout (default: IMPOSSIBLE_OS, local.toml, nearby)")
        return sp

    add("doctor", cmd_doctor, "is this machine ready", os_flag=True)
    sp = add("needs", cmd_needs, "every tier function: its OS section, done or open", os_flag=True)
    sp.add_argument("--all", action="store_true", help="list every function, not only unmapped ones")
    sp.add_argument("--strict", action="store_true", help="exit 1 when a function has no OS section")
    sp = add("plan", cmd_plan, "roadmap sections this machine can build now")
    sp.add_argument("--all", action="store_true", help="every ready section, whatever it needs")
    sp = add("ci", cmd_ci, "last Builds on the fork and upstream")
    sp.add_argument("--repo", help="owner/name of the fork (default: the origin remote)")
    sp.add_argument("--count", type=int, default=5)
    sp = add("imports", cmd_imports, "each import of a program, its tier and OS status", os_flag=True)
    sp.add_argument("exe")
    sp = add("build", cmd_build, "build, then all tests or the ones a change touches", json_flag=False)
    sp.add_argument("--changed", action="store_true", help="run only the test modules a change touches")
    sp.add_argument("--base", default="HEAD", help="compare with this commit (default HEAD: uncommitted work)")
    sp.add_argument("--dry-run", action="store_true", help="say which modules would run, run nothing")
    sp.add_argument("--no-test", action="store_true", help="build only")
    for name, func, help_text in (("prove", cmd_prove, "tools/prove.py"), ("new", cmd_new, "tools/new_app.py"),
                                  ("app", cmd_app, "tools/app_build.py")):
        sp = add(name, func, f"run {help_text} with these arguments", json_flag=False)
        sp.add_argument("rest", nargs=argparse.REMAINDER)
    sp = add("os-pin", cmd_os_pin, "stage this SDK commit into the OS tree", os_flag=True)
    sp.add_argument("--dry-run", action="store_true", help="say what would change, change nothing")
    sp = add("sync", cmd_sync, "fetch upstream and replay the fork's commits on it", json_flag=False)
    sp.add_argument("--dry-run", action="store_true", help="fetch and report only")
    sp = add("serve", cmd_serve, "the same views as a page on 127.0.0.1", json_flag=False, os_flag=True)
    sp.add_argument("--port", type=int, default=8765)
    return p


def main(argv=None):
    args = parser().parse_args(argv)
    try:
        return args.func(args)
    except StudioError as exc:
        print(f"studio {args.command}: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
