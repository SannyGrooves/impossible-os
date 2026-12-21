#!/usr/bin/env python3
"""Build and test a program that lives in its own repository.

    python <sdk>/tools/app_build.py <program folder> [--no-test] [--any-sdk]

The program's sdk.json names the SDK commit it is built with. When this checkout
is at another commit or has local changes, that commit is copied out of its
history once and used instead, so a program and the SDK can move separately.
--any-sdk builds with this checkout as it is, for working on both at once.
"""
import argparse
import io
import json
import os
import posixpath
import re
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
import app_json
import bootstrap
import check_imports
from build import build

SDK = Path(__file__).resolve().parents[1]


def pinned(program):
    try:
        wanted = json.loads((program / "sdk.json").read_text(encoding="utf-8"))["commit"]
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(f"error: {program / 'sdk.json'} does not name a commit ({type(error).__name__})") from None
    if not isinstance(wanted, str) or not re.fullmatch(r"[0-9a-f]{40}", wanted):
        raise SystemExit(f"error: {program / 'sdk.json'}: the commit is not a full hash")
    return wanted


def sdk_at(commit, sdk=SDK, cache=None):
    """A folder that holds the SDK at that commit: a copy from its history, compared file by file."""
    def git(*arguments, **more):
        safe_dir = str(sdk.resolve()).replace("\\", "/")
        if safe_dir.startswith("//"):
            safe_dir = f"%(prefix)/{safe_dir}"
        return subprocess.run(["git", "-c", f"safe.directory={safe_dir}", "-C", str(sdk), *arguments], capture_output=True, check=True, **more).stdout

    try:
        archive = git("archive", "--format=tar", commit)
    except (OSError, subprocess.CalledProcessError):
        raise SystemExit(f"error: {sdk} does not have the pinned commit {commit}: fetch it first") from None
    target = (cache or bootstrap.tools_root()) / f"sdk-{commit}"
    if not target.is_dir():
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=target.parent) as temp:
            with tarfile.open(fileobj=io.BytesIO(archive)) as bundle:
                bundle.extractall(Path(temp, "sdk"), filter="data")
            try:
                Path(temp, "sdk").rename(target)
            except OSError:
                if not target.is_dir():  # otherwise another build copied it first
                    raise
    with tarfile.open(fileobj=io.BytesIO(archive)) as bundle:
        files = {m.name: bundle.extractfile(m).read() for m in bundle if m.isfile()}
    there = {p.relative_to(target).as_posix(): p for p in target.rglob("*") if not p.is_dir()}
    if set(there) != set(files) or any(there[name].read_bytes() != data for name, data in files.items()):
        raise SystemExit(f"error: {target} is not the SDK at that commit: delete it and build again")
    return target


def refuse_test_builds(out):
    """Refuse any PE executable marked as a test-only build under out; fail closed on missing or unreadable entries."""
    root = Path(out)
    try:
        root_st = os.stat(root)
    except OSError as err:
        raise SystemExit(f"error: {root}: could not inspect output directory ({err})")
    if not stat.S_ISDIR(root_st.st_mode):
        raise SystemExit(f"error: {root}: output path is not a directory")

    visited_dirs = {(root_st.st_dev, root_st.st_ino)}
    queue = [(root, "")]
    while queue:
        current, rel_prefix = queue.pop(0)
        try:
            with os.scandir(current) as it:
                entries = sorted(it, key=lambda e: e.name)
        except OSError as err:
            label = rel_prefix or str(root)
            raise SystemExit(f"error: {label}: could not inspect directory ({err})")
        for entry in entries:
            rel = f"{rel_prefix}/{entry.name}" if rel_prefix else entry.name
            try:
                st = os.stat(entry.path)
            except OSError as err:
                raise SystemExit(f"error: {rel}: could not inspect entry ({err})")
            if stat.S_ISDIR(st.st_mode):
                dir_key = (st.st_dev, st.st_ino)
                if dir_key not in visited_dirs:
                    visited_dirs.add(dir_key)
                    queue.append((Path(entry.path), rel))
            elif stat.S_ISREG(st.st_mode):
                try:
                    reason = check_imports.test_build_reason_from_file(entry.path)
                except OSError as err:
                    raise SystemExit(f"error: {rel}: could not inspect executable ({err})")
                if reason:
                    raise SystemExit(f"error: {rel}: {reason}")


def _prepare_cmake_file_api(out):
    """Request CMake File API codemodel-v2 safely inside out without following symlinks or truncating."""
    out_path = Path(out)
    out_path.mkdir(parents=True, exist_ok=True)
    out_root = out_path.resolve()
    cur = out_path
    for part in (".cmake", "api", "v1", "query", "client-im-app-build"):
        cur = cur / part
        if cur.is_symlink():
            raise SystemExit(f"error: {cur}: CMake File API path must not be a symlink")
        if cur.exists():
            if not cur.is_dir() or not cur.resolve().is_relative_to(out_root):
                raise SystemExit(f"error: {cur}: CMake File API path must be a directory inside {out_root}")
        else:
            cur.mkdir()
    query = cur / "codemodel-v2"
    if query.is_symlink():
        raise SystemExit(f"error: {query}: CMake File API query must not be a symlink")
    if query.exists() and (not query.is_file() or not query.resolve().is_relative_to(out_root)):
        raise SystemExit(f"error: {query}: CMake File API query must be a regular file inside {out_root}")
    flags = os.O_CREAT | os.O_WRONLY | getattr(os, "O_NOFOLLOW", 0)
    try:
        fd = os.open(query, flags, 0o644)
    except OSError as err:
        raise SystemExit(f"error: {query}: cannot create CMake File API query ({err})") from None
    os.close(fd)


def _read_json_reply(path):
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as err:
        raise SystemExit(f"error: {path}: cannot read CMake File API reply ({err})") from None
    if not isinstance(data, dict):
        raise SystemExit(f"error: {path}: CMake File API reply root must be a JSON object")
    return data


def _norm_graph_path(rel):
    """Normalize a CMake/Ninja build-graph relative path (separators and dot segments, preserving exact graph case)."""
    return posixpath.normpath(rel.replace("\\", "/"))


def _default_built_outputs(out):
    """Return host-normalized relative paths of all targets built by Ninja's default 'all' target."""
    ninja_comp = next((p for p in bootstrap.components() if p["name"] == "ninja"), None)
    if ninja_comp is None:
        raise SystemExit("error: ninja component is missing from toolchain.json")
    ninja = str(bootstrap.home(ninja_comp) / ninja_comp["probe"])
    try:
        res = subprocess.run(
            [ninja, "-C", str(out), "-t", "inputs", "-0", "-E", "all"],
            capture_output=True, text=True, check=True,
        )
    except (OSError, subprocess.CalledProcessError) as err:
        raise SystemExit(f"error: {out}: cannot query Ninja default build targets ({err})") from None
    return {_norm_graph_path(entry) for entry in res.stdout.split("\0") if entry}


def _current_build_executables(out):
    """Return ({basename_lower: [(Path, target_name), ...]}, out_root, has_sdk) for EXECUTABLE artifacts built by default 'all'."""
    reply = Path(out) / ".cmake" / "api" / "v1" / "reply"
    try:
        indices = sorted(reply.glob("index-*.json"))
    except OSError as err:
        raise SystemExit(f"error: {reply}: cannot list CMake File API replies ({err})") from None
    if not indices:
        raise SystemExit(f"error: {out}: CMake File API reply index is missing")
    index = _read_json_reply(indices[-1])
    reply_obj = index.get("reply")
    client = reply_obj.get("client-im-app-build") if isinstance(reply_obj, dict) else None
    codemodel_ref = client.get("codemodel-v2") if isinstance(client, dict) else None
    codemodel_file = codemodel_ref.get("jsonFile") if isinstance(codemodel_ref, dict) else None
    if not isinstance(codemodel_file, str) or not codemodel_file:
        raise SystemExit(f"error: {out}: CMake File API codemodel-v2 reply is missing")
    codemodel = _read_json_reply(reply / codemodel_file)
    configs = codemodel.get("configurations")
    if not isinstance(configs, list):
        raise SystemExit(f"error: {reply / codemodel_file}: CMake File API configurations must be a list")
    built_all = _default_built_outputs(out)
    out_root = Path(out).resolve()
    artifacts = {}
    has_sdk = False
    for cfg in configs:
        if not isinstance(cfg, dict):
            continue
        targets = cfg.get("targets", ())
        if not isinstance(targets, list):
            continue
        for target_ref in targets:
            tfile = target_ref.get("jsonFile") if isinstance(target_ref, dict) else None
            if not isinstance(tfile, str) or not tfile:
                continue
            tdata = _read_json_reply(reply / tfile)
            tname = tdata.get("name")
            if tname == "ImpossibleSDK":
                has_sdk = True
            if tdata.get("type") != "EXECUTABLE":
                continue
            if not isinstance(tname, str) or not tname:
                continue
            arts = tdata.get("artifacts", ())
            if not isinstance(arts, list):
                continue
            for art in arts:
                rel = art.get("path") if isinstance(art, dict) else None
                if not isinstance(rel, str) or not rel:
                    continue
                if _norm_graph_path(rel) not in built_all:
                    continue
                cand = Path(out) / rel
                low = cand.name.lower()
                bucket = artifacts.setdefault(low, [])
                item = (cand, tname)
                if item not in bucket:
                    bucket.append(item)
    return artifacts, out_root, has_sdk


def _load_target_parts(out, out_root, target_name, *, required):
    """Read (linked_parts, is_link_verified) for target_name from <out>/.im-parts/targets.txt."""
    parts_dir = Path(out) / ".im-parts"
    if parts_dir.is_symlink():
        raise SystemExit(f"error: {parts_dir}: parts record directory must not be a symlink")
    parts_file = parts_dir / "targets.txt"
    if not parts_file.exists() and not parts_file.is_symlink():
        if required:
            raise SystemExit(f"error: {parts_file}: missing required target parts record for SDK build")
        return (), False
    if parts_file.is_symlink():
        raise SystemExit(f"error: {parts_file}: parts record must not be a symlink")
    try:
        resolved = parts_file.resolve(strict=True)
    except OSError as err:
        raise SystemExit(f"error: {parts_file}: cannot resolve parts record ({err})") from None
    if not resolved.is_relative_to(out_root):
        raise SystemExit(f"error: {parts_file}: parts record resolves outside output directory {out_root}")
    try:
        return check_imports.read_target_parts_info(resolved, target_name)
    except ValueError as err:
        raise SystemExit(f"error: {err}") from None


def verify_app_manifest(program, out, sdk=SDK):
    """Validate <program>/app.json and verify every declared executable's measured tier equals its declared tier."""
    manifest_path = Path(program) / "app.json"
    if not manifest_path.exists() and not manifest_path.is_symlink():
        return
    tiers_path = Path(sdk) / "abi" / "tiers.json"
    parts_path = Path(sdk) / "parts.json"
    try:
        manifest = app_json.load_file(manifest_path, tiers_path=tiers_path)
    except app_json.AppJsonError as err:
        raise SystemExit(f"error: {err}") from None

    artifacts, out_root, has_sdk = _current_build_executables(out)
    errors = []
    for prog in app_json.program_entries(manifest):
        name = prog["name"]
        entry = prog["entry"]
        declared = prog["tier"]
        matches = artifacts.get(entry.lower(), [])
        if not matches:
            errors.append(f"{name}: declared executable {entry} was not produced by the current build")
            continue
        if len(matches) > 1:
            joined = ", ".join(str(p) for p, _ in matches)
            errors.append(f"{name}: declared executable {entry} is ambiguous across multiple build outputs ({joined})")
            continue
        exe_path, target_name = matches[0]
        try:
            resolved = exe_path.resolve(strict=True)
        except OSError as err:
            errors.append(f"{name}: declared executable {entry} is missing ({err})")
            continue
        if not resolved.is_relative_to(out_root):
            errors.append(f"{name}: declared executable {entry} resolves outside output directory {out_root}")
            continue
        try:
            st = os.stat(resolved)
        except OSError as err:
            errors.append(f"{name}: declared executable {entry} cannot be inspected ({err})")
            continue
        if not stat.S_ISREG(st.st_mode):
            errors.append(f"{name}: declared executable {entry} is not a regular file")
            continue
        raw_parts, is_link_verified = _load_target_parts(out, out_root, target_name, required=has_sdk)
        linked_parts = list(raw_parts)
        try:
            data = resolved.read_bytes()
            receipt_parts = check_imports.read_link_receipt_parts(
                Path(out) / ".objects", out, resolved, data, required=is_link_verified
            )
            for p_name in receipt_parts:
                if p_name not in linked_parts:
                    linked_parts.append(p_name)
            measured, reasons = check_imports.measure_tier(
                data,
                tiers_path=tiers_path,
                parts=linked_parts,
                parts_path=parts_path,
            )
        except (OSError, ValueError, struct.error) as err:
            errors.append(f"{name}: {entry}: cannot measure tier ({err})")
            continue
        if measured is None:
            detail = "; ".join(reasons)
            errors.append(f"{name}: {entry}: executable is not measurable ({detail})")
            continue
        if measured > declared:
            offenders = check_imports.problems(
                data,
                declared,
                tiers_path=tiers_path,
                parts=linked_parts,
                parts_path=parts_path,
            )
            detail = "; ".join(offenders)
            errors.append(
                f"{name}: {entry}: measured tier {measured} is above declared tier {declared} ({detail})"
            )
        elif measured < declared:
            errors.append(
                f"{name}: {entry}: measured tier {measured} is below declared tier {declared}"
            )
    if errors:
        raise SystemExit("\n".join(f"error: {msg}" for msg in errors))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("program", type=Path)
    parser.add_argument("--no-test", action="store_true")
    parser.add_argument("--any-sdk", action="store_true")
    parser.add_argument("--out", type=Path, help="build folder (default <program>/build/<host>)")
    args = parser.parse_args()
    program = args.program.resolve()
    out = (args.out or program / "build" / bootstrap.host()).resolve()
    sdk = SDK if args.any_sdk else sdk_at(pinned(program))
    if sdk != SDK:
        print(f"Impossible SDK {sdk.name}", flush=True)
        del_cmd = [sys.executable, "-B", str(sdk / "tools/app_build.py"), str(program), "--any-sdk", "--out", str(out),
                   *(["--no-test"] if args.no_test else [])]
        del_env = {**os.environ, "PYTHONDONTWRITEBYTECODE": "1"}
        import private_desktop
        if not args.no_test and os.name == "nt" and private_desktop.should_use_private_desktop(del_env):
            private_desktop.run(del_cmd, check=True, env=del_env, timeout=None)
        else:
            subprocess.run(del_cmd, check=True, env=del_env)
    else:
        _prepare_cmake_file_api(out)
        build(program, out, test=not args.no_test, definitions={"IMPOSSIBLE_SDK_DIR": SDK})
        verify_app_manifest(program, out, sdk=SDK)
    refuse_test_builds(out)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.CalledProcessError as error:
        raise SystemExit(error.returncode)
