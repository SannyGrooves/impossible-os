#!/usr/bin/env python3
"""Build the SDK and its samples with the pinned toolchain, then run the tests.

The same command works on Windows and in WSL; output goes to build/windows or
build/linux. Both build Windows programs.
"""
import argparse
import os
import shutil
import subprocess
import sys
import uuid
from pathlib import Path

sys.dont_write_bytecode = True
import bootstrap
import private_desktop

ROOT = Path(__file__).resolve().parents[1]


def _is_sdk_root(path):
    p = Path(path).resolve()
    return p == ROOT.resolve() or (
        (p / "parts.json").is_file()
        and (p / "abi/tiers.json").is_file()
        and (p / "include/impossible/base.h").is_file()
    )


# Measured Windows CI module durations (seconds, Build 50273068736) for LPT shard balancing.
# Any newly added test_*.py module not listed here receives _DEFAULT_MODULE_WEIGHT and is still
# assigned to exactly one shard.
_DEFAULT_MODULE_WEIGHT = 10
_MODULE_WEIGHTS = {
    "test_apps": 2114,
    "test_site": 1493,
    "test_parts": 1205,
    "test_seed": 648,
    "test_ui": 167,
    "test_shaders": 75,
    "test_text": 32,
    "test_boundary": 29,
    "test_file_storage": 23,
    "test_windows_host": 16,
    "test_bootstrap": 9,
    "test_file_reader": 2,
    "test_thread": 2,
    "test_worker": 2,
    "test_winvm": 1,
    "test_new_app": 1,
    "test_icons": 1,
    "test_gpu": 1,
    "test_contribute": 1,
    "test_prove": 1,
    "test_brand": 1,
    "test_live": 1,
}


def _host_compiler_env(env, llvm_home, which=shutil.which, os_name=os.name):
    """Give tests that compile a host program a compiler when the machine has none.

    Those tests use CC, else cc, clang or gcc from PATH (CXX, else c++, clang++ or g++, for C++). CI images
    carry them; a fresh Windows desktop usually carries none, and the tests then fail rather than skip. There
    the pinned clang and clang++, which target this machine and bring their own headers, are named as CC and
    CXX. A compiler of your own wins.
    """
    if os_name != "nt":
        return env
    env = dict(env)
    for var, names, exe in (("CC", ("cc", "clang", "gcc"), "clang.exe"),
                            ("CXX", ("c++", "clang++", "g++"), "clang++.exe")):
        if not env.get(var) and not any(which(name, path=env.get("PATH")) for name in names):
            env[var] = str(Path(llvm_home) / "bin" / exe)
    return env


def _shard_modules(tests_dir, shard):
    """Return sorted test module names belonging to 1-based shard 'K/N', balanced by measured time."""
    parts = shard.split("/")
    if len(parts) != 2 or not parts[0].isdigit() or not parts[1].isdigit():
        raise ValueError(f"invalid --shard {shard!r}; expected K/N (e.g. 1/4)")
    idx, total = int(parts[0]), int(parts[1])
    if total < 1 or idx < 1 or idx > total:
        raise ValueError(f"invalid --shard {shard!r}; K must be in 1..N")
    modules = sorted(p.stem for p in Path(tests_dir).glob("test_*.py"))
    ordered = sorted(modules, key=lambda m: (-_MODULE_WEIGHTS.get(m, _DEFAULT_MODULE_WEIGHT), m))
    bins = [[] for _ in range(total)]
    loads = [0] * total
    for mod in ordered:
        target = min(range(total), key=lambda i: (loads[i], len(bins[i]), i))
        bins[target].append(mod)
        loads[target] += _MODULE_WEIGHTS.get(mod, _DEFAULT_MODULE_WEIGHT)
    return sorted(bins[idx - 1])


def build(source, out, test=True, definitions=None, check_headers=None, shard=None, visual_dump=False, targets=None,
          modules=None):
    """Configure, build and test one source folder with the pinned toolchain."""
    src_path = Path(source).resolve()
    is_sdk = src_path == ROOT.resolve()
    is_sdk_tree = _is_sdk_root(src_path)
    consumed_sdk = None
    if not is_sdk_tree and definitions and definitions.get("IMPOSSIBLE_SDK_DIR"):
        cand = Path(definitions["IMPOSSIBLE_SDK_DIR"]).resolve()
        if _is_sdk_root(cand):
            consumed_sdk = cand
    boot_flags = ["--no-checkout"] if not is_sdk else []
    subprocess.run([sys.executable, str(ROOT / "tools/bootstrap.py"), *boot_flags], check=True)
    subprocess.run([sys.executable, str(ROOT / "tools/bootstrap.py"), "--check", *boot_flags], check=True)
    hdr_root = src_path if is_sdk_tree else consumed_sdk
    should_check = (hdr_root is not None) if check_headers is None else bool(check_headers)
    if should_check:
        subprocess.run(
            [sys.executable, str(ROOT / "tools/header_check.py"), "--root", str(hdr_root or src_path)],
            check=True,
        )
    part = {p["name"]: p for p in bootstrap.components()}
    src_part = {p["name"]: p for p in bootstrap.sources()}
    exe = {name: str(bootstrap.home(p) / p["probe"]) for name, p in part.items()}
    clean_env = {k: v for k, v in os.environ.items()
                 if k.upper() not in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS",
                                      "CMAKE_TOOLCHAIN_FILE", "CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER")}
    subprocess.run([exe["cmake"], "-S", str(source), "-B", str(out), "-G", "Ninja",
                    f"-DCMAKE_MAKE_PROGRAM={exe['ninja']}",
                    f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                    f"-DIMPOSSIBLE_LLVM={bootstrap.home(part['llvm-mingw'])}",
                    f"-DIMPOSSIBLE_LLVM_RUNTIMES={bootstrap.home(src_part['llvm-runtimes'])}",
                    f"-DPython3_EXECUTABLE={sys.executable}",
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_C_FLAGS=",
                    "-DCMAKE_CXX_FLAGS=",
                    "-DCMAKE_EXE_LINKER_FLAGS=",
                    "-DCMAKE_MODULE_LINKER_FLAGS=",
                    "-DCMAKE_SHARED_LINKER_FLAGS=",
                    "-DCMAKE_STATIC_LINKER_FLAGS=",
                    "-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG",
                    "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG",
                    "-DCMAKE_EXE_LINKER_FLAGS_RELEASE=",
                    "-DCMAKE_MODULE_LINKER_FLAGS_RELEASE=",
                    "-DCMAKE_SHARED_LINKER_FLAGS_RELEASE=",
                    "-DCMAKE_STATIC_LINKER_FLAGS_RELEASE=",
                    *(f"-D{name}={value}" for name, value in (definitions or {}).items())],
                   check=True, env=clean_env)
    build_cmd = [exe["cmake"], "--build", str(out)]
    if targets:
        for t in targets:
            build_cmd.extend(["--target", str(t)])
    subprocess.run(build_cmd, check=True)
    if is_sdk and not visual_dump:
        try:
            import visual_page
            visual_page.restore_link_if_available(ROOT, Path(out))
        except ImportError:
            pass
    if test:
        test_env = {**os.environ, "IMPOSSIBLE_BUILD": str(out), "IMPOSSIBLE_SDK_DIR": str(ROOT)}
        test_env = _host_compiler_env(test_env, bootstrap.home(part["llvm-mingw"]))
        if visual_dump:
            test_env["IMPOSSIBLE_VISUAL_DUMP"] = "1"
        want_visual = visual_dump or str(test_env.get("IMPOSSIBLE_VISUAL_DUMP", "")).strip().lower() in ("1", "true", "yes", "on")
        if want_visual:
            test_env.setdefault("IMPOSSIBLE_VISUAL_DUMP_RUN_ID", uuid.uuid4().hex)
            vdefault = Path(out) / "visual"
            if not test_env.get("IMPOSSIBLE_VISUAL_DIR") and (
                vdefault.is_symlink() or (vdefault / ".impossible-visual-published").is_file()
            ):
                test_env["IMPOSSIBLE_VISUAL_DIR"] = str(Path(out) / "visual-manual")
        if shard or modules:
            mods = _shard_modules(source / "tests", shard) if shard else list(modules)
            print(f"{'shard ' + shard if shard else 'tests'}: {', '.join(mods)}", flush=True)
            if mods:
                ut_cmd = [sys.executable, "-B", "-m", "unittest", "-v", *mods]
                if os.name == "nt" and private_desktop.should_use_private_desktop(test_env):
                    private_desktop.run(ut_cmd, check=True, cwd=str(source / "tests"), env=test_env, timeout=None)
                else:
                    subprocess.run(ut_cmd, check=True, cwd=str(source / "tests"), env=test_env)
        else:
            ut_cmd = [sys.executable, "-B", "-m", "unittest", "discover", "-s", str(source / "tests"), "-v"]
            if os.name == "nt" and private_desktop.should_use_private_desktop(test_env):
                private_desktop.run(ut_cmd, check=True, env=test_env, timeout=None)
            else:
                subprocess.run(ut_cmd, check=True, env=test_env)
        if want_visual:
            vroot = Path(test_env["IMPOSSIBLE_VISUAL_DIR"]) if test_env.get("IMPOSSIBLE_VISUAL_DIR") else (Path(out) / "visual")
            index_path = vroot / "index.html"
            if index_path.is_file():
                print(f"visual dump index: {index_path}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-test", action="store_true")
    parser.add_argument("--out", type=Path, help="build folder (default build/<host>)")
    parser.add_argument("--shard", help="run 1-based test shard K/N (e.g. 1/2)")
    parser.add_argument("--tests", help="run only these comma-separated test modules (e.g. test_ui,test_apps)")
    parser.add_argument("--visual-dump", action="store_true", help="dump compared visual-test PNGs and index.html into <out>/visual/")
    args = parser.parse_args()
    modules = [m.strip() for m in args.tests.split(",") if m.strip()] if args.tests else None
    if args.shard and modules:
        parser.error("--shard and --tests cannot be combined")
    if modules:
        known = {p.stem for p in (ROOT / "tests").glob("test_*.py")}
        unknown = sorted(set(modules) - known)
        if unknown:
            parser.error(f"no such test module: {', '.join(unknown)}")
    build(
        ROOT,
        (args.out or ROOT / "build" / bootstrap.host()).resolve(),
        test=not args.no_test,
        shard=args.shard,
        visual_dump=args.visual_dump,
        modules=modules,
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        raise SystemExit(error.returncode)
