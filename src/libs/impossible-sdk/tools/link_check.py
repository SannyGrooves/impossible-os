#!/usr/bin/env python3
"""Record build-produced objects/archives in objects.json and gate shipping links. Stdlib only."""
import argparse
import errno
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True

_LOCK_TIMEOUT_S = 60.0
_THIN_ARCHIVE_MAGIC = b"!<thin>\n"
_PRIVATE_SYM_RE = re.compile(r"^(?:__imp_)?_?im\$")
_VALUE_FLAGS_COMPILE = frozenset({
    "-o", "-I", "-isystem", "-iquote", "-include", "-imacros", "-D", "-U",
    "-MF", "-MT", "-MQ", "-x", "-target", "-arch", "-Xclang", "-mllvm",
    "-fmodule-file", "-fprebuilt-module-path", "--output", "--input",
    "-O", "-F", "-J",
})
_DRIVER_VALUE_FLAGS = frozenset({
    "-target", "--target", "-arch", "-m", "-e", "-u", "--entry", "--undefined",
})
_DRIVER_EXACT_FLAGS = frozenset({
    "-nostdlib", "-nodefaultlibs", "-nostartfiles", "-s", "-v", "-static",
    "-mconsole", "-mwindows", "-municode", "-m64",
    "-O", "-O0", "-O1", "-O2", "-O3", "-Os", "-Oz", "-Og",
    "-g", "-g0", "-g1", "-g2", "-g3", "-ggdb", "-gdwarf-2", "-gdwarf-3", "-gdwarf-4", "-gdwarf-5",
    "-flto", "-fno-lto", "-flto=thin", "-flto=full",
    "-pipe", "-Qunused-arguments", "-pthread", "-rdynamic", "-pie", "-no-pie", "-shared",
    "-Wall", "-Wextra", "-Werror", "-Wpedantic",
    "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-ffunction-sections",
    "-fdata-sections", "-fexceptions", "-fno-exceptions", "-frtti", "-fno-rtti",
    "-femulated-tls", "-fomit-frame-pointer", "-fstrict-aliasing", "-fwrapv",
    "-fPIC", "-fPIE", "-fno-PIC", "-fno-PIE", "-fstack-protector",
    "-fmerge-all-constants", "-fident", "-funsigned-char", "-fsigned-char",
    "-fshort-wchar", "-fcolor-diagnostics",
    "-mno-incremental-linker-compatible", "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387",
    "-fuse-ld=lld",
})
_DRIVER_PREFIX_FLAGS = (
    "-D", "-U", "-std=", "-target=", "--target=",
    "-ffile-prefix-map=", "-fdebug-prefix-map=", "-fmacro-prefix-map=",
    "-fvisibility=", "-march=", "-mtune=", "-mcpu=",
    "-mstack-alignment=", "-mpreferred-stack-boundary=",
)
_LINKER_VALUE_FLAGS = frozenset({
    "--out-implib", "--output-def", "-Map", "--Map", "--entry", "-e",
    "--undefined", "-u", "--wrap", "--subsystem",
    "--major-image-version", "--minor-image-version",
    "--major-os-version", "--minor-os-version",
    "--major-subsystem-version", "--minor-subsystem-version",
    "--stack", "--heap", "--image-base",
    "--section-alignment", "--file-alignment", "--pdb",
})
_LINKER_JOINED_VALUE_PREFIXES = tuple(f"{flag}=" for flag in sorted(_LINKER_VALUE_FLAGS))
_LINKER_EXACT_FLAGS = frozenset({
    "--gc-sections", "--no-gc-sections", "--no-insert-timestamp",
    "--dynamicbase", "--nxcompat", "--high-entropy-va",
    "--large-address-aware", "--tsaware",
    "--strip-all", "-s", "--strip-debug", "-S",
    "--start-group", "--end-group", "-(", "-)",
    "--as-needed", "--no-as-needed", "--whole-archive", "--no-whole-archive",
    "--allow-multiple-definition", "--no-undefined", "--fatal-warnings",
    "--build-id", "--build-id=none", "--icf=all", "--icf=safe", "--icf=none",
    "--cref", "--print-gc-sections",
    "--enable-auto-import", "--disable-auto-import",
    "--enable-runtime-pseudo-reloc", "--disable-runtime-pseudo-reloc",
    "--export-all-symbols", "--exclude-all-symbols",
    "--kill-at", "--add-stdcall-alias",
    "-Bstatic", "-Bdynamic", "--static", "--Bstatic",
})
_AR_ALLOWED_OPS = frozenset("qrcsSDUvP")


class LinkCheckError(ValueError):
    """Raised when a link input or build artifact violates the build-here boundary."""


class _FileLock:
    """Interprocess file lock serializing objects.json publication across parallel Ninja jobs."""

    def __init__(self, lock_path):
        self.lock_path = Path(lock_path)
        self.handle = None

    def __enter__(self):
        self.lock_path.parent.mkdir(parents=True, exist_ok=True)
        self.handle = open(self.lock_path, "a+b")
        if os.name == "nt":
            import msvcrt
            deadline = time.monotonic() + _LOCK_TIMEOUT_S
            while True:
                try:
                    self.handle.seek(0)
                    msvcrt.locking(self.handle.fileno(), msvcrt.LK_NBLCK, 1)
                    break
                except OSError as err:
                    if err.errno not in (errno.EACCES, errno.EDEADLK, errno.EAGAIN):
                        self.handle.close()
                        self.handle = None
                        raise LinkCheckError(f"could not lock {self.lock_path}: {err}") from err
                    if time.monotonic() >= deadline:
                        self.handle.close()
                        self.handle = None
                        raise LinkCheckError(f"timed out waiting for lock {self.lock_path}") from err
                    time.sleep(0.05)
        else:
            import fcntl
            fcntl.flock(self.handle.fileno(), fcntl.LOCK_EX)
        return self

    def __exit__(self, exc_type, exc, tb):
        if self.handle is not None:
            try:
                if os.name == "nt":
                    import msvcrt
                    self.handle.seek(0)
                    msvcrt.locking(self.handle.fileno(), msvcrt.LK_UNLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self.handle.fileno(), fcntl.LOCK_UN)
            finally:
                self.handle.close()
                self.handle = None


def _sha256_file(path):
    try:
        with open(path, "rb") as handle:
            return hashlib.file_digest(handle, "sha256").hexdigest()
    except OSError as err:
        raise LinkCheckError(f"{path}: could not read file ({err})") from err


def _atomic_write_text(path, text):
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    data = text.encode("utf-8")
    if target.is_file():
        try:
            if target.read_bytes() == data:
                return
        except OSError:
            pass
    fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.", dir=target.parent)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
        os.replace(tmp_name, target)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def _tokenize_rsp(text):
    """Parse a compiler/linker response file on Linux or Windows."""
    if os.name == "nt":
        # Windows response files use double-quote grouping without backslash-escaping normal path separators.
        tokens = []
        buf = []
        in_quote = False
        i = 0
        n = len(text)
        while i < n:
            ch = text[i]
            if ch == '"':
                if in_quote and i + 1 < n and text[i + 1] == '"':
                    buf.append('"')
                    i += 2
                    continue
                in_quote = not in_quote
                i += 1
            elif ch.isspace() and not in_quote:
                if buf:
                    tokens.append("".join(buf))
                    buf = []
                i += 1
            else:
                buf.append(ch)
                i += 1
        if in_quote:
            raise LinkCheckError("unterminated quote in response file")
        if buf:
            tokens.append("".join(buf))
        return tokens
    try:
        return shlex.split(text, posix=True)
    except ValueError as err:
        raise LinkCheckError(f"malformed response file: {err}") from err


def expand_args(args, cwd, _seen=None):
    """Recursively expand @response files with cycle detection and fail-closed I/O."""
    seen = set() if _seen is None else _seen
    out = []
    for arg in args:
        if arg.startswith("@") and len(arg) > 1:
            rsp_raw = arg[1:]
            rsp_path = (Path(cwd) / rsp_raw).resolve()
            if rsp_path in seen:
                raise LinkCheckError(f"cyclic response file: {rsp_raw}")
            try:
                content = rsp_path.read_text(encoding="utf-8")
            except (OSError, UnicodeDecodeError) as err:
                raise LinkCheckError(f"could not read response file {rsp_raw}: {err}") from err
            nested = _tokenize_rsp(content)
            out.extend(expand_args(nested, cwd, seen | {rsp_path}))
        else:
            out.append(arg)
    return out


def _strip_root_prefix(abs_path):
    """Return the path components without leading drive/root for normalizing CMake embedded host paths."""
    p = Path(abs_path).resolve()
    parts = list(p.parts)
    if parts and (parts[0] in ("/", "\\") or parts[0].endswith((":\\", ":/"))):
        parts = parts[1:]
    return "/".join(parts)


def _normalize_logical_rel(real_rel, *, source_dir=None, sdk_dir=None, runtimes_dir=None):
    """Replace any host-specific absolute path segments embedded in CMake object paths with logical tokens."""
    text = real_rel.replace("\\", "/")
    replacements = []
    if runtimes_dir:
        replacements.append((_strip_root_prefix(runtimes_dir), "<llvm-runtimes>"))
    if sdk_dir:
        replacements.append((_strip_root_prefix(sdk_dir), "<sdk>"))
    if source_dir:
        replacements.append((_strip_root_prefix(source_dir), "<src>"))
    replacements.sort(key=lambda item: len(item[0]), reverse=True)
    for host_seg, token in replacements:
        if host_seg and host_seg in text:
            text = text.replace(host_seg, token)
    return text


def _normalize_source_identity(src_path, *, cwd, build_dir=None, source_dir=None, sdk_dir=None, runtimes_dir=None):
    """Return (display_source, source_origin, source_rel) distinguishing SDK, runtime, build, and app roots."""
    p = (Path(cwd) / src_path).resolve()
    roots = []
    if runtimes_dir:
        roots.append((Path(runtimes_dir).resolve(), "llvm-runtimes", "llvm-runtimes"))
    if sdk_dir:
        roots.append((Path(sdk_dir).resolve(), "sdk", "sdk"))
    if build_dir:
        roots.append((Path(build_dir).resolve(), "build", "build"))
    if source_dir:
        roots.append((Path(source_dir).resolve(), "", "app"))
    roots.sort(key=lambda item: len(str(item[0])), reverse=True)
    for base, prefix, origin in roots:
        try:
            rel = p.relative_to(base).as_posix()
            display = f"{prefix}/{rel}" if prefix else rel
            return display, origin, rel
        except ValueError:
            continue
    pos = p.as_posix()
    return pos, "external", pos


def _normalize_source(src_path, *, cwd, build_dir=None, source_dir=None, sdk_dir=None, runtimes_dir=None):
    display, _, _ = _normalize_source_identity(
        src_path, cwd=cwd, build_dir=build_dir, source_dir=source_dir, sdk_dir=sdk_dir, runtimes_dir=runtimes_dir
    )
    return display


def _receipt_path(objects_dir, real_rel):
    key = hashlib.sha256(real_rel.encode("utf-8")).hexdigest()[:24]
    return Path(objects_dir) / f"{key}.json"


def _link_verified_path(objects_dir, real_rel):
    key = hashlib.sha256(real_rel.encode("utf-8")).hexdigest()[:24]
    return Path(objects_dir) / ".link-verified" / f"{key}.json"


def _real_rel_in_build(file_path, build_dir, cwd):
    bdir = Path(build_dir).resolve()
    fp = (Path(cwd) / file_path).resolve()
    try:
        return fp.relative_to(bdir).as_posix(), fp
    except ValueError:
        return None, fp


def _unescape_ninja(token):
    out = []
    i = 0
    n = len(token)
    while i < n:
        if token[i] == "$" and i + 1 < n:
            out.append(token[i + 1])
            i += 2
        else:
            out.append(token[i])
            i += 1
    return "".join(out)


def _split_ninja_paths(segment):
    tokens = []
    buf = []
    i = 0
    n = len(segment)
    while i < n:
        ch = segment[i]
        if ch == "$" and i + 1 < n:
            buf.append(segment[i + 1])
            i += 2
        elif ch in (" ", "\t"):
            if buf:
                tokens.append("".join(buf))
                buf = []
            i += 1
        else:
            buf.append(ch)
            i += 1
    if buf:
        tokens.append("".join(buf))
    return tokens


def _active_ninja_outputs(build_dir):
    """Return the set of build-relative output paths declared in build.ninja, or None if absent."""
    ninja_file = Path(build_dir) / "build.ninja"
    if not ninja_file.is_file():
        return None
    try:
        raw_lines = ninja_file.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return None

    bdir = Path(build_dir).resolve()
    outputs = set()
    logical_lines = []
    buf = ""
    for line in raw_lines:
        if buf:
            buf += line.lstrip(" \t")
        else:
            buf = line
        if buf.endswith("$") and not buf.endswith("$$"):
            buf = buf[:-1]
            continue
        logical_lines.append(buf)
        buf = ""
    if buf:
        logical_lines.append(buf)

    def _add_path(raw_p):
        if not raw_p or raw_p == "|":
            return
        cleaned = raw_p.replace("\\", "/")
        if cleaned.startswith("./"):
            cleaned = cleaned[2:]
        try:
            rel = (bdir / cleaned).resolve().relative_to(bdir).as_posix()
            outputs.add(rel)
        except ValueError:
            outputs.add(cleaned)

    for line in logical_lines:
        if line.startswith("build "):
            # Split on first unescaped ':'
            colon_idx = -1
            i = 6
            while i < len(line):
                if line[i] == "$" and i + 1 < len(line):
                    i += 2
                    continue
                if line[i] == ":":
                    colon_idx = i
                    break
                i += 1
            if colon_idx > 6:
                for tok in _split_ninja_paths(line[6:colon_idx]):
                    _add_path(tok)
        else:
            stripped = line.lstrip(" \t")
            if stripped.startswith("TARGET_IMPLIB ="):
                val = _unescape_ninja(stripped.split("=", 1)[1].strip())
                _add_path(val)
    return outputs


def _load_receipts(objects_dir, build_dir):
    """Load valid receipts from objects_dir, retiring missing or removed-target entries."""
    odir = Path(objects_dir)
    bdir = Path(build_dir).resolve()
    by_real = {}
    if not odir.is_dir():
        return by_real
    active_outputs = _active_ninja_outputs(bdir)
    for item in sorted(odir.glob("*.json")):
        try:
            rec = json.loads(item.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        real_rel = rec.get("real_rel")
        if not isinstance(real_rel, str) or not real_rel:
            continue
        disk_path = bdir / real_rel
        retired = (not disk_path.is_file()) or (active_outputs is not None and real_rel not in active_outputs)
        if retired:
            try:
                item.unlink()
            except OSError:
                pass
            continue
        by_real[real_rel] = rec
    return by_real


def _publish_manifest_locked(objects_dir, db_path, build_dir):
    by_real = _load_receipts(objects_dir, build_dir)
    entries = sorted(
        (
            {"path": rec["path"], "source": rec["source"], "sha256": rec["sha256"]}
            for rec in by_real.values()
        ),
        key=lambda e: e["path"],
    )
    payload = json.dumps({"objects": entries}, indent=2) + "\n"
    _atomic_write_text(db_path, payload)
    return by_real


def _write_receipt_only(objects_dir, real_rel, logical_path, source, sha256_hex, *, extra=None):
    rec = {
        "real_rel": real_rel,
        "path": logical_path,
        "source": source,
        "sha256": sha256_hex,
    }
    if extra:
        rec.update(extra)
    _atomic_write_text(_receipt_path(objects_dir, real_rel), json.dumps(rec, sort_keys=True) + "\n")


def _upsert_manifest_entry(objects_dir, db_path, build_dir, real_rel, logical_path, source, sha256_hex, *, extra=None):
    """Write receipt and update objects.json in O(1) file reads, falling back to full rebuild on read error."""
    lock_path = Path(build_dir) / ".objects.lock"
    with _FileLock(lock_path):
        _write_receipt_only(objects_dir, real_rel, logical_path, source, sha256_hex, extra=extra)
        db_file = Path(db_path)
        if db_file.is_file():
            try:
                doc = json.loads(db_file.read_text(encoding="utf-8"))
                if not isinstance(doc, dict) or "objects" not in doc or not isinstance(doc["objects"], list):
                    raise ValueError("invalid objects.json root structure")
                entries_by_path = {}
                for item in doc["objects"]:
                    if (not isinstance(item, dict)
                            or not isinstance(item.get("path"), str)
                            or not isinstance(item.get("sha256"), str)
                            or not isinstance(item.get("source"), (str, list))):
                        raise ValueError("invalid objects.json entry")
                    entries_by_path[item["path"]] = item
            except (OSError, ValueError):
                # Never replace objects.json with a partial single-entry map; rebuild from authoritative receipts.
                _publish_manifest_locked(objects_dir, db_path, build_dir)
                return
            entries_by_path[logical_path] = {"path": logical_path, "source": source, "sha256": sha256_hex}
            entries = [entries_by_path[k] for k in sorted(entries_by_path)]
            _atomic_write_text(db_file, json.dumps({"objects": entries}, indent=2) + "\n")
        else:
            _publish_manifest_locked(objects_dir, db_path, build_dir)


def _extract_compile_io(cmd, cwd):
    """Return (out_path, src_path) for a compile/windres invocation, or (None, None) for non-object steps."""
    if not cmd:
        return None, None
    exe_name = Path(cmd[0]).name.lower()
    if "clang-scan-deps" in exe_name:
        return None, None
    expanded = expand_args(cmd[1:], cwd)

    if "windres" in exe_name or "llvm-rc" in exe_name:
        out_path = None
        in_path = None
        positionals = []
        i = 0
        while i < len(expanded):
            tok = expanded[i]
            if tok in ("-o", "--output") and i + 1 < len(expanded):
                out_path = expanded[i + 1]
                i += 2
            elif tok.startswith("-o") and len(tok) > 2:
                out_path = tok[2:]
                i += 1
            elif tok in ("-i", "--input") and i + 1 < len(expanded):
                in_path = expanded[i + 1]
                i += 2
            elif tok in ("-I", "-D", "-U", "-O", "-F", "-J", "--include-dir", "--define", "--undefine", "--output-format", "--input-format", "--target") and i + 1 < len(expanded):
                i += 2
            elif tok.startswith("-"):
                i += 1
            else:
                positionals.append(tok)
                i += 1
        if in_path is None and len(positionals) >= 1:
            in_path = positionals[0]
        if out_path is None and len(positionals) >= 2:
            out_path = positionals[1]
        return out_path, in_path

    if "-c" not in expanded:
        return None, None
    out_path = None
    src_path = None
    i = 0
    while i < len(expanded):
        tok = expanded[i]
        if tok == "-o" and i + 1 < len(expanded):
            out_path = expanded[i + 1]
            i += 2
        elif tok.startswith("-o") and len(tok) > 2:
            out_path = tok[2:]
            i += 1
        elif tok in _VALUE_FLAGS_COMPILE and i + 1 < len(expanded):
            i += 2
        elif tok.startswith("-"):
            i += 1
        else:
            src_path = tok
            i += 1
    return out_path, src_path


def _check_not_thin_archive(path, label):
    try:
        with open(path, "rb") as handle:
            magic = handle.read(8)
    except OSError as err:
        raise LinkCheckError(f"{label}: could not inspect archive ({err})") from err
    if magic == _THIN_ARCHIVE_MAGIC:
        raise LinkCheckError(f"{label}: thin archives are refused; build a regular static archive")


def _stage_verified_input(file_arg, by_real, build_dir, cwd, stage_dir, index):
    """Verify file_arg against objects.json and copy its exact verified bytes into stage_dir."""
    real_rel, abs_path = _real_rel_in_build(file_arg, build_dir, cwd)
    if real_rel is None or real_rel not in by_real:
        raise LinkCheckError(f"{file_arg}: link input is not recorded in objects.json")
    rec = by_real[real_rel]
    slot_dir = Path(stage_dir) / f"i{index}"
    slot_dir.mkdir(parents=True, exist_ok=True)
    staged_path = slot_dir / abs_path.name
    hasher = hashlib.sha256()
    head = bytearray()
    try:
        with open(abs_path, "rb") as src, open(staged_path, "wb") as dst:
            while True:
                chunk = src.read(65536)
                if not chunk:
                    break
                if len(head) < 8:
                    head.extend(chunk[: 8 - len(head)])
                hasher.update(chunk)
                dst.write(chunk)
    except OSError as err:
        raise LinkCheckError(f"{file_arg}: could not read file ({err})") from err
    if abs_path.suffix.lower() in (".a", ".lib") and bytes(head) == _THIN_ARCHIVE_MAGIC:
        raise LinkCheckError(f"{file_arg}: thin archives are refused; build a regular static archive")
    actual_sha = hasher.hexdigest()
    if actual_sha != rec["sha256"]:
        raise LinkCheckError(
            f"{file_arg}: sha256 mismatch against objects.json (expected {rec['sha256'][:12]}, got {actual_sha[:12]})"
        )
    return staged_path, rec


def _verify_recorded_in_place(file_arg, by_real, build_dir, cwd):
    real_rel, abs_path = _real_rel_in_build(file_arg, build_dir, cwd)
    if real_rel is None or real_rel not in by_real:
        raise LinkCheckError(f"{file_arg}: link input is not recorded in objects.json")
    rec = by_real[real_rel]
    if abs_path.suffix.lower() in (".a", ".lib"):
        _check_not_thin_archive(abs_path, file_arg)
    actual_sha = _sha256_file(abs_path)
    if actual_sha != rec["sha256"]:
        raise LinkCheckError(
            f"{file_arg}: sha256 mismatch against objects.json (expected {rec['sha256'][:12]}, got {actual_sha[:12]})"
        )
    return rec


def _run_with_optional_rsp(exe, argv, stage_dir):
    total_len = len(exe) + sum(len(a) + 3 for a in argv)
    if total_len < 8000:
        return subprocess.run([exe, *argv], check=False)
    rsp = Path(stage_dir) / "cmd.rsp"
    if os.name == "nt":
        lines = []
        for a in argv:
            escaped = a.replace('"', '""')
            lines.append(f'"{escaped}"')
        rsp.write_text("\n".join(lines) + "\n", encoding="utf-8")
    else:
        rsp.write_text("\n".join(shlex.quote(a) for a in argv) + "\n", encoding="utf-8")
    return subprocess.run([exe, f"@{rsp}"], check=False)


def _atomic_copy_file(src_path, dst_path):
    dst = Path(dst_path)
    dst.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{dst.name}.", dir=dst.parent)
    try:
        with open(src_path, "rb") as src, os.fdopen(fd, "wb") as out:
            while True:
                chunk = src.read(65536)
                if not chunk:
                    break
                out.write(chunk)
        os.replace(tmp_name, dst)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def _validate_policy_rel_path(base_dir, entry, label):
    if (not isinstance(entry, str) or not entry or "\\" in entry or ":" in entry
            or entry.startswith("/")):
        raise LinkCheckError(f"{label}: invalid relative path {entry!r}")
    parts = entry.split("/")
    if any(p in ("", ".", "..") for p in parts):
        raise LinkCheckError(f"{label}: invalid relative path {entry!r}")
    if base_dir is None:
        return None
    cur = Path(base_dir)
    for comp in parts:
        cur = cur / comp
        if cur.is_symlink():
            raise LinkCheckError(f"{label}: entry {entry!r} traverses a symlink at {comp!r}")
    resolved = (Path(base_dir) / entry).resolve()
    try:
        resolved.relative_to(Path(base_dir).resolve())
    except ValueError as err:
        raise LinkCheckError(f"{label}: entry {entry!r} escapes root") from err
    return resolved


def validate_sdk_windows_layer(sdk_dir, *, parts_path=None, parts_doc=None):
    """Validate parts.json (or a caller-supplied manifest path/doc) windows_layer against real files under sdk_dir."""
    sdir = Path(sdk_dir)
    mpath = Path(parts_path) if parts_path is not None else (sdir / "parts.json")
    if parts_doc is None:
        try:
            parts_doc = json.loads(mpath.read_text(encoding="utf-8"))
        except (OSError, ValueError) as err:
            raise LinkCheckError(f"could not read {mpath}: {err}") from err
    if not isinstance(parts_doc, dict):
        raise LinkCheckError(f"{mpath}: manifest root must be a JSON object")
    wl = parts_doc.get("windows_layer")
    if not isinstance(wl, list) or not wl or not all(isinstance(x, str) and x for x in wl):
        raise LinkCheckError(f"{mpath}: 'windows_layer' must be a non-empty list of relative file paths")
    seen_wl = set()
    allowed_sdk = set()
    for rel in wl:
        resolved = _validate_policy_rel_path(sdir, rel, f"{mpath} windows_layer")
        if not resolved.is_file():
            raise LinkCheckError(f"{mpath}: windows_layer entry {rel!r} does not exist")
        if rel in seen_wl:
            raise LinkCheckError(f"{mpath}: duplicate windows_layer entry {rel!r}")
        seen_wl.add(rel)
        allowed_sdk.add(rel)
    return allowed_sdk


def validate_runtime_windows_sources(sdk_dir, runtimes_dir=None, *, require_runtime_spec=False):
    """Validate parts/cxx/runtime_sources.json windows_sources and pinned sha256 digests."""
    sdir = Path(sdk_dir)
    allowed_rt_sha = {}
    rt_spec_path = sdir / "parts" / "cxx" / "runtime_sources.json"
    must_have_rt = require_runtime_spec or (sdir / "parts" / "cxx").is_dir() or runtimes_dir is not None
    if rt_spec_path.is_file() or must_have_rt:
        try:
            rt_doc = json.loads(rt_spec_path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as err:
            raise LinkCheckError(f"could not read {rt_spec_path}: {err}") from err
        if not isinstance(rt_doc, dict):
            raise LinkCheckError(f"{rt_spec_path}: runtime spec root must be a JSON object")
        ws = rt_doc.get("windows_sources")
        if not isinstance(ws, list) or not ws or not all(isinstance(x, str) and x for x in ws):
            raise LinkCheckError(f"{rt_spec_path}: 'windows_sources' must be a non-empty list of relative file paths")
        ws_shas = rt_doc.get("windows_sources_sha256")
        if not isinstance(ws_shas, dict):
            raise LinkCheckError(f"{rt_spec_path}: missing 'windows_sources_sha256' object")
        seen_ws = set()
        rdir = Path(runtimes_dir) if runtimes_dir else None
        for rel in ws:
            resolved_rt = _validate_policy_rel_path(rdir, rel, f"{rt_spec_path} windows_sources")
            if rel in seen_ws:
                raise LinkCheckError(f"{rt_spec_path}: duplicate windows_sources entry {rel!r}")
            seen_ws.add(rel)
            want_sha = ws_shas.get(rel)
            if not isinstance(want_sha, str) or not re.fullmatch(r"[0-9a-f]{64}", want_sha):
                raise LinkCheckError(f"{rt_spec_path}: windows_sources_sha256[{rel!r}] must be a 64-hex sha256")
            if rdir is not None:
                if not resolved_rt.is_file():
                    raise LinkCheckError(f"{rt_spec_path}: windows_sources entry {rel!r} does not exist in {rdir}")
                got_sha = _sha256_file(resolved_rt)
                if got_sha != want_sha:
                    raise LinkCheckError(
                        f"{rt_spec_path}: windows_sources {rel!r} sha256 mismatch against pinned runtime"
                    )
            allowed_rt_sha[rel] = want_sha
        extra_keys = set(ws_shas) - seen_ws
        if extra_keys:
            raise LinkCheckError(f"{rt_spec_path}: extra windows_sources_sha256 keys: {', '.join(sorted(extra_keys))}")
    return allowed_rt_sha


def validate_windows_layer_policy(sdk_dir, runtimes_dir=None, *, require_runtime_spec=False):
    """Single shared validator for parts.json windows_layer and runtime_sources.json windows_sources."""
    allowed_sdk = validate_sdk_windows_layer(sdk_dir)
    allowed_rt_sha = validate_runtime_windows_sources(
        sdk_dir, runtimes_dir=runtimes_dir, require_runtime_spec=require_runtime_spec
    )
    return allowed_sdk, allowed_rt_sha


def _load_windows_layer_allowlist(sdk_dir, runtimes_dir=None):
    """Return (allowed_sdk_rels, allowed_rt_sha256) from parts.json and runtime_sources.json."""
    if not sdk_dir:
        return set(), {}
    return validate_windows_layer_policy(sdk_dir, runtimes_dir=runtimes_dir)


def _is_windows_layer_allowed(origin, rel, src_sha, allowed_wl):
    allowed_sdk, allowed_rt_sha = allowed_wl
    if origin == "sdk":
        return rel in allowed_sdk
    if origin == "llvm-runtimes":
        want = allowed_rt_sha.get(rel)
        return bool(want) and isinstance(src_sha, str) and src_sha == want
    return False


def _resolve_nm_tool(args, cmd, label="link input"):
    nm_arg = getattr(args, "nm", None)
    if nm_arg:
        nm_path = Path(nm_arg)
        if not nm_path.is_file():
            raise LinkCheckError(f"{label}: llvm-nm not found at {nm_path}")
        return nm_path
    exe_suf = ".exe" if os.name == "nt" else ""
    sibling = Path(cmd[0]).parent / f"llvm-nm{exe_suf}"
    if sibling.is_file():
        return sibling
    raise LinkCheckError(f"{label}: could not locate llvm-nm beside {cmd[0]} for private-name check")


def _scan_undefined_private_symbols(nm_path, staged_path, label):
    """Run llvm-nm -u on staged_path and return (is_archive_output, [(member_idx, member_name, symbol), ...])."""
    try:
        res = subprocess.run(
            [str(nm_path), "-u", str(staged_path)],
            capture_output=True, text=True, check=False,
        )
    except OSError as err:
        raise LinkCheckError(f"{label}: could not run llvm-nm ({err})") from err
    if res.returncode != 0:
        detail = (res.stderr or res.stdout).strip()
        raise LinkCheckError(f"{label}: llvm-nm failed (exit {res.returncode}): {detail}")
    is_archive = False
    current_member = None
    member_idx = -1
    hits = []
    for raw_line in res.stdout.splitlines():
        line = raw_line.rstrip()
        if not line:
            continue
        if not raw_line[0].isspace() and line.endswith(":"):
            is_archive = True
            member_idx += 1
            current_member = line[:-1].strip()
            continue
        parts = line.split()
        if not parts:
            continue
        sym = parts[-1]
        if _PRIVATE_SYM_RE.match(sym):
            hits.append((member_idx, current_member, sym))
    return is_archive, hits


def _check_private_symbols_for_staged(nm_path, staged_path, label, rec, allowed_wl):
    """Refuse any undefined private (im$) symbol outside the declared Windows layer."""
    is_archive, hits = _scan_undefined_private_symbols(nm_path, staged_path, label)
    if not hits:
        return
    if is_archive:
        prov_list = rec.get("member_provenance")
        if not isinstance(prov_list, list):
            _, member, sym = hits[0]
            raise LinkCheckError(
                f"{label}({member}): private symbol {sym} is only allowed in the Windows layer"
            )
        for m_idx, member, sym in hits:
            if m_idx < 0 or m_idx >= len(prov_list):
                raise LinkCheckError(
                    f"{label}({member}): private symbol {sym} is only allowed in the Windows layer"
                )
            entry = prov_list[m_idx]
            if (not isinstance(entry, dict)
                    or entry.get("name") != member
                    or not _is_windows_layer_allowed(entry.get("origin"), entry.get("rel"), entry.get("source_sha256"), allowed_wl)):
                raise LinkCheckError(
                    f"{label}({member}): private symbol {sym} is only allowed in the Windows layer"
                )
        return
    origin = rec.get("source_origin")
    rel = rec.get("source_rel")
    if not _is_windows_layer_allowed(origin, rel, rec.get("source_sha256"), allowed_wl):
        _, _, sym = hits[0]
        raise LinkCheckError(
            f"{label}: private symbol {sym} is only allowed in the Windows layer"
        )


def _archive_lock_path(objects_dir, real_rel):
    key = hashlib.sha256(real_rel.encode("utf-8")).hexdigest()[:24]
    return Path(objects_dir) / ".archive-locks" / f"{key}.lock"


def _handle_ar(cmd, args, cwd):
    expanded = expand_args(cmd[1:], cwd)
    if not expanded:
        raise LinkCheckError("empty archiver command")
    for tok in expanded:
        if tok in ("-T", "--thin"):
            raise LinkCheckError(f"thin archive option {tok!r} is refused")
        if tok in ("-M", "--mri"):
            raise LinkCheckError(f"unsupported archiver option {tok!r} is refused")
    op = expanded[0]
    if op.startswith("-"):
        raise LinkCheckError(f"unsupported archiver option {op!r} is refused")
    if "T" in op:
        raise LinkCheckError(f"thin archive option {op!r} is refused")
    if not set(op).issubset(_AR_ALLOWED_OPS):
        raise LinkCheckError(f"unsupported archiver operation {op!r} is refused")
    if len(expanded) < 2:
        raise LinkCheckError(f"malformed archiver command: {expanded!r}")
    archive_arg = expanded[1]
    extra_flags = []
    member_args = []
    for tok in expanded[2:]:
        if tok.startswith("-"):
            raise LinkCheckError(f"unsupported archiver option {tok!r} is refused")
        member_args.append(tok)

    nm_path = _resolve_nm_tool(args, cmd, label=member_args[0] if member_args else archive_arg)
    allowed_wl = _load_windows_layer_allowlist(args.sdk_dir, runtimes_dir=args.runtimes_dir)

    real_rel, abs_archive = _real_rel_in_build(archive_arg, args.build_dir, cwd)
    if real_rel is None:
        raise LinkCheckError(f"{archive_arg}: archive output lies outside build directory")

    lock_path = Path(args.build_dir) / ".objects.lock"
    arch_lock = _archive_lock_path(args.objects_dir, real_rel)
    # Lock order: per-archive lock (outer) -> build-wide .objects.lock (inner).
    with _FileLock(arch_lock), tempfile.TemporaryDirectory(prefix=".ar-stage-", dir=args.build_dir) as stage_dir:
        staged_archive = Path(stage_dir) / "work.a"
        staged_items = []
        member_provenance = []
        # 1) Under lock: stage verified prior archive (for incremental q/r, never for fresh qc) and verified members.
        fresh_create = ("q" in op and "c" in op and "r" not in op)
        with _FileLock(lock_path):
            by_real = _load_receipts(args.objects_dir, args.build_dir)
            if not fresh_create and abs_archive.is_file():
                staged_prev, prev_rec = _stage_verified_input(archive_arg, by_real, args.build_dir, cwd, stage_dir, 999999)
                os.replace(staged_prev, staged_archive)
                prev_prov = prev_rec.get("member_provenance")
                if not isinstance(prev_prov, list):
                    raise LinkCheckError(f"{archive_arg}: existing archive receipt is missing ordered member provenance")
                for e in prev_prov:
                    if not isinstance(e, dict) or not isinstance(e.get("logical"), str) or not e.get("logical"):
                        raise LinkCheckError(
                            f"{archive_arg}: existing archive receipt is missing member logical paths; rebuild cleanly"
                        )
                member_provenance = [dict(e) for e in prev_prov]
            for idx, member in enumerate(member_args):
                staged, rec = _stage_verified_input(member, by_real, args.build_dir, cwd, stage_dir, idx)
                staged_items.append((member, staged, rec))

        # 2) Outside lock: scan private symbols, update private archive copy, and verify order + hash.
        staged_members = []
        member_logical = []
        replace_mode = "r" in op
        orig_len = len(member_provenance)
        replaced_indices = set()
        for member, staged, rec in staged_items:
            _check_private_symbols_for_staged(nm_path, staged, member, rec, allowed_wl)
            staged_members.append(str(staged))
            member_logical.append(rec["path"])
            prov_entry = {
                "name": staged.name,
                "logical": rec["path"],
                "origin": rec.get("source_origin"),
                "rel": rec.get("source_rel"),
            }
            if rec.get("source_sha256"):
                prov_entry["source_sha256"] = rec["source_sha256"]
            if replace_mode:
                replaced = False
                for pos in range(orig_len):
                    if pos not in replaced_indices and member_provenance[pos].get("name") == staged.name:
                        member_provenance[pos] = prov_entry
                        replaced_indices.add(pos)
                        replaced = True
                        break
                if not replaced:
                    member_provenance.append(prov_entry)
            else:
                member_provenance.append(prov_entry)

        res = _run_with_optional_rsp(cmd[0], [op, str(staged_archive), *extra_flags, *staged_members], stage_dir)
        if res.returncode != 0:
            return res.returncode

        _check_not_thin_archive(staged_archive, archive_arg)
        ar_t = subprocess.run([cmd[0], "t", str(staged_archive)], capture_output=True, text=True, check=False)
        if ar_t.returncode != 0:
            raise LinkCheckError(f"{archive_arg}: llvm-ar t failed (exit {ar_t.returncode})")
        actual_names = [line.strip() for line in ar_t.stdout.splitlines() if line.strip()]
        expected_names = [e["name"] for e in member_provenance]
        if actual_names != expected_names:
            raise LinkCheckError(
                f"{archive_arg}: archive member order {actual_names!r} does not match provenance {expected_names!r}"
            )
        final_sha = _sha256_file(staged_archive)
        logical_path = _normalize_logical_rel(
            real_rel, source_dir=args.source_dir, sdk_dir=args.sdk_dir, runtimes_dir=args.runtimes_dir
        )

        all_member_logical = sorted(e["logical"] for e in member_provenance if isinstance(e.get("logical"), str))
        if not all_member_logical:
            all_member_logical = sorted(member_logical)
        # 3) Under lock: atomically publish verified archive copy and write matching receipt.
        with _FileLock(lock_path):
            _atomic_copy_file(staged_archive, abs_archive)
            _write_receipt_only(
                args.objects_dir, real_rel, logical_path, all_member_logical, final_sha,
                extra={"member_provenance": member_provenance},
            )
            _publish_manifest_locked(args.objects_dir, args.db, args.build_dir)
    return 0


def _handle_ranlib(cmd, args, cwd):
    expanded = expand_args(cmd[1:], cwd)
    flags = []
    targets = []
    for tok in expanded:
        if tok.startswith("-"):
            if tok not in ("-D", "-U"):
                raise LinkCheckError(f"unsupported ranlib option {tok!r} is refused")
            flags.append(tok)
        else:
            targets.append(tok)
    if len(targets) != 1:
        raise LinkCheckError(f"unexpected ranlib arguments: {expanded!r}")
    archive_arg = targets[0]
    real_rel, abs_archive = _real_rel_in_build(archive_arg, args.build_dir, cwd)
    if real_rel is None:
        raise LinkCheckError(f"{archive_arg}: archive output lies outside build directory")

    lock_path = Path(args.build_dir) / ".objects.lock"
    arch_lock = _archive_lock_path(args.objects_dir, real_rel)
    with _FileLock(arch_lock), tempfile.TemporaryDirectory(prefix=".ranlib-stage-", dir=args.build_dir) as stage_dir:
        with _FileLock(lock_path):
            by_real = _load_receipts(args.objects_dir, args.build_dir)
            staged_archive, prev_rec = _stage_verified_input(archive_arg, by_real, args.build_dir, cwd, stage_dir, 0)

        res = subprocess.run([cmd[0], *flags, str(staged_archive)], check=False)
        if res.returncode != 0:
            return res.returncode
        _check_not_thin_archive(staged_archive, archive_arg)
        final_sha = _sha256_file(staged_archive)
        extra = {}
        if isinstance(prev_rec.get("member_provenance"), list):
            extra["member_provenance"] = prev_rec["member_provenance"]

        with _FileLock(lock_path):
            _atomic_copy_file(staged_archive, abs_archive)
            _write_receipt_only(
                args.objects_dir, real_rel, prev_rec["path"], prev_rec["source"], final_sha,
                extra=extra or None,
            )
            _publish_manifest_locked(args.objects_dir, args.db, args.build_dir)
    return 0


def _is_allowed_driver_flag(tok):
    if tok in _DRIVER_EXACT_FLAGS:
        return True
    return tok.startswith(_DRIVER_PREFIX_FLAGS)


def _parse_link_command(cmd, cwd):
    """Parse and allowlist-validate a shipping link command in exact argument order.

    Unifies -Wl, and -Xlinker tokens as one continuous linker stream while preserving
    their relative order with driver arguments. Returns (items, out_exe, implib_path)
    where each item is ("driver_raw"|"driver_input"|"wl_raw"|"wl_input", val).
    """
    expanded = expand_args(cmd[1:], cwd)
    events = []
    out_exe = None

    i = 0
    while i < len(expanded):
        tok = expanded[i]
        if tok in ("-l", "-L", "--library", "--library-path"):
            nxt = expanded[i + 1] if i + 1 < len(expanded) else ""
            raise LinkCheckError(f"external library flag {tok} {nxt} is refused on shipping targets".strip())
        if tok.startswith(("-l", "-L")) and len(tok) > 2:
            raise LinkCheckError(f"external library flag {tok} is refused on shipping targets")
        if tok.startswith(("--library=", "--library-path=")):
            raise LinkCheckError(f"external library flag {tok} is refused on shipping targets")
        if tok == "-o":
            if i + 1 >= len(expanded):
                raise LinkCheckError("missing argument after -o")
            out_exe = expanded[i + 1]
            events.append(("driver_raw", "-o"))
            events.append(("driver_raw", out_exe))
            i += 2
            continue
        if tok.startswith("-o") and len(tok) > 2:
            out_exe = tok[2:]
            events.append(("driver_raw", tok))
            i += 1
            continue
        if tok.startswith("-Wl,"):
            for wt in expand_args(tok[4:].split(","), cwd):
                events.append(("wl_pending", wt))
            i += 1
            continue
        if tok == "-Xlinker":
            if i + 1 >= len(expanded):
                raise LinkCheckError("missing argument after -Xlinker")
            for wt in expand_args([expanded[i + 1]], cwd):
                events.append(("wl_pending", wt))
            i += 2
            continue
        if tok in _DRIVER_VALUE_FLAGS:
            if i + 1 >= len(expanded):
                raise LinkCheckError(f"missing argument after {tok}")
            events.append(("driver_raw", tok))
            events.append(("driver_raw", expanded[i + 1]))
            i += 2
            continue
        if tok.startswith("-"):
            if not _is_allowed_driver_flag(tok):
                raise LinkCheckError(f"unsupported link option {tok!r} is refused on shipping targets")
            events.append(("driver_raw", tok))
            i += 1
            continue
        events.append(("driver_input", tok))
        i += 1

    # Validate all wl_pending tokens as one continuous linker argument stream while preserving positions.
    wl_indices = [idx for idx, (kind, _) in enumerate(events) if kind == "wl_pending"]
    implib_path = None
    wpos = 0
    while wpos < len(wl_indices):
        ev_idx = wl_indices[wpos]
        wt = events[ev_idx][1]
        if wt in ("-l", "--library", "-L", "--library-path"):
            nxt = events[wl_indices[wpos + 1]][1] if wpos + 1 < len(wl_indices) else ""
            raise LinkCheckError(f"external library flag {wt} {nxt} is refused on shipping targets".strip())
        if wt.startswith(("-l", "-L")) and len(wt) > 2:
            raise LinkCheckError(f"external library flag {wt} is refused on shipping targets")
        if wt.startswith(("--library=", "--library-path=")):
            raise LinkCheckError(f"external library flag {wt} is refused on shipping targets")
        if wt in _LINKER_VALUE_FLAGS:
            if wpos + 1 >= len(wl_indices):
                raise LinkCheckError(f"missing argument after linker option {wt}")
            val_ev_idx = wl_indices[wpos + 1]
            val = events[val_ev_idx][1]
            if wt == "--out-implib":
                implib_path = val
            events[ev_idx] = ("wl_raw", wt)
            events[val_ev_idx] = ("wl_raw", val)
            wpos += 2
            continue
        if wt.startswith(_LINKER_JOINED_VALUE_PREFIXES):
            if wt.startswith("--out-implib="):
                implib_path = wt.split("=", 1)[1]
            events[ev_idx] = ("wl_raw", wt)
            wpos += 1
            continue
        if wt.startswith("-"):
            if wt not in _LINKER_EXACT_FLAGS:
                raise LinkCheckError(f"unsupported linker option {wt!r} is refused on shipping targets")
            events[ev_idx] = ("wl_raw", wt)
            wpos += 1
            continue
        events[ev_idx] = ("wl_input", wt)
        wpos += 1

    return events, out_exe, implib_path


def _collect_link_inputs(cmd, cwd):
    """Return the list of link input paths after validating options and unifying -Wl,/-Xlinker."""
    items, _, _ = _parse_link_command(cmd, cwd)
    return [val for kind, val in items if kind in ("driver_input", "wl_input")]


def _cmd_compile(args, cmd):
    cwd = os.getcwd()
    out_path, src_path = _extract_compile_io(cmd, cwd)
    pre_src_sha = None
    pre_src_stat = None
    abs_src = None
    norm_src = src_origin = src_rel = None
    if out_path and src_path:
        norm_src, src_origin, src_rel = _normalize_source_identity(
            src_path, cwd=cwd, build_dir=args.build_dir,
            source_dir=args.source_dir, sdk_dir=args.sdk_dir, runtimes_dir=args.runtimes_dir,
        )
        if src_origin == "llvm-runtimes":
            abs_src = (Path(cwd) / src_path).resolve()
            try:
                st = abs_src.stat()
                pre_src_stat = (st.st_ino, st.st_size, st.st_mtime_ns)
            except OSError as err:
                raise LinkCheckError(f"{src_path}: could not stat runtime source ({err})") from err
            pre_src_sha = _sha256_file(abs_src)

    res = subprocess.run(cmd, check=False)
    if res.returncode != 0:
        return res.returncode
    if not out_path or not src_path:
        return 0
    real_rel, abs_out = _real_rel_in_build(out_path, args.build_dir, cwd)
    if real_rel is None or not abs_out.is_file():
        return 0
    logical_path = _normalize_logical_rel(
        real_rel, source_dir=args.source_dir, sdk_dir=args.sdk_dir, runtimes_dir=args.runtimes_dir
    )
    extra_rec = {"source_origin": src_origin, "source_rel": src_rel}
    if src_origin == "llvm-runtimes":
        try:
            st2 = abs_src.stat()
            post_src_stat = (st2.st_ino, st2.st_size, st2.st_mtime_ns)
        except OSError as err:
            raise LinkCheckError(f"{src_path}: could not stat runtime source after compile ({err})") from err
        post_src_sha = _sha256_file(abs_src)
        if post_src_sha != pre_src_sha or post_src_stat != pre_src_stat:
            raise LinkCheckError(f"{src_path}: runtime source changed during compilation")
        extra_rec["source_sha256"] = pre_src_sha
    # O(1) receipt + manifest upsert so single-object Ninja builds also keep objects.json current.
    _upsert_manifest_entry(
        args.objects_dir, args.db, args.build_dir, real_rel, logical_path, norm_src, _sha256_file(abs_out),
        extra=extra_rec,
    )
    return 0


def _record_entry_and_publish(objects_dir, db_path, build_dir, real_rel, logical_path, source, sha256_hex):
    lock_path = Path(build_dir) / ".objects.lock"
    with _FileLock(lock_path):
        _write_receipt_only(objects_dir, real_rel, logical_path, source, sha256_hex)
        _publish_manifest_locked(objects_dir, db_path, build_dir)


def _cmd_record_generated(args):
    cwd = os.getcwd()
    real_rel, abs_out = _real_rel_in_build(args.output, args.build_dir, cwd)
    if real_rel is None:
        raise LinkCheckError(f"{args.output}: generated output lies outside build directory")
    if abs_out.suffix.lower() in (".a", ".lib"):
        _check_not_thin_archive(abs_out, str(args.output))
    logical_path = _normalize_logical_rel(
        real_rel, source_dir=args.source_dir, sdk_dir=args.sdk_dir, runtimes_dir=args.runtimes_dir
    )
    _record_entry_and_publish(
        args.objects_dir, args.db, args.build_dir, real_rel, logical_path, args.source, _sha256_file(abs_out)
    )
    return 0


def _cmd_publish(args):
    lock_path = Path(args.build_dir) / ".objects.lock"
    with _FileLock(lock_path):
        _publish_manifest_locked(args.objects_dir, args.db, args.build_dir)
    return 0


def _ninja_rule_for_output(build_dir, exe_real_rel):
    """Look up the exact Ninja rule name bound to exe_real_rel in build.ninja."""
    ninja_file = Path(build_dir) / "build.ninja"
    if not ninja_file.is_file():
        return None
    try:
        raw_lines = ninja_file.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError as err:
        raise LinkCheckError(f"{exe_real_rel}: could not read build.ninja ({err})") from err
    bdir = Path(build_dir).resolve()
    buf = ""
    for line in raw_lines:
        buf = (buf + line.lstrip(" \t")) if buf else line
        if buf.endswith("$") and not buf.endswith("$$"):
            buf = buf[:-1]
            continue
        logical = buf
        buf = ""
        if not logical.startswith("build "):
            continue
        colon_idx = -1
        i = 6
        while i < len(logical):
            if logical[i] == "$" and i + 1 < len(logical):
                i += 2
                continue
            if logical[i] == ":":
                colon_idx = i
                break
            i += 1
        if colon_idx <= 6:
            continue
        outs = _split_ninja_paths(logical[6:colon_idx])
        matched = False
        for raw_p in outs:
            if not raw_p or raw_p == "|":
                continue
            cleaned = raw_p.replace("\\", "/")
            if cleaned.startswith("./"):
                cleaned = cleaned[2:]
            try:
                rel = (bdir / cleaned).resolve().relative_to(bdir).as_posix()
            except ValueError:
                rel = cleaned
            if rel == exe_real_rel:
                matched = True
                break
        if matched:
            rhs = logical[colon_idx + 1:].strip().split()
            return rhs[0] if rhs else None
    return None


def _verify_ninja_link_rule(build_dir, target_name, exe_real_rel):
    """Fail closed before the linker starts if the exact Ninja rule for exe_real_rel lacks link_check."""
    rules_file = Path(build_dir) / "CMakeFiles" / "rules.ninja"
    if not rules_file.is_file():
        return
    exact_rule = _ninja_rule_for_output(build_dir, exe_real_rel)
    if not exact_rule:
        raise LinkCheckError(f"{target_name}: could not resolve Ninja link rule for {exe_real_rel} in build.ninja")
    try:
        lines = rules_file.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError as err:
        raise LinkCheckError(f"{target_name}: could not read CMakeFiles/rules.ninja ({err})") from err
    wanted_header = f"rule {exact_rule}"
    in_rule = False
    for line in lines:
        if line.startswith("rule "):
            in_rule = (line.strip() == wanted_header)
            continue
        if in_rule and line.lstrip().startswith("command ="):
            if "link_check.py" not in line or " link " not in line:
                raise LinkCheckError(
                    f"{target_name}: shipping link rule {exact_rule} in CMakeFiles/rules.ninja was overridden to bypass link_check"
                )
            return
    raise LinkCheckError(f"{target_name}: link rule {exact_rule} not found in CMakeFiles/rules.ninja")


def _cmd_prepare_link(args):
    cwd = os.getcwd()
    real_rel, _ = _real_rel_in_build(args.output, args.build_dir, cwd)
    if real_rel is None:
        raise LinkCheckError(f"{args.output}: shipping executable lies outside build directory")
    vpath = _link_verified_path(args.objects_dir, real_rel)
    if vpath.is_file():
        try:
            vpath.unlink()
        except OSError as err:
            raise LinkCheckError(f"{args.output}: could not clear previous link receipt ({err})") from err
    if args.target:
        _verify_ninja_link_rule(args.build_dir, args.target, real_rel)
    return 0


def _cmd_verify_link(args):
    cwd = os.getcwd()
    real_rel, abs_exe = _real_rel_in_build(args.output, args.build_dir, cwd)
    if real_rel is None or not abs_exe.is_file():
        raise LinkCheckError(f"{args.output}: shipping executable not found in build directory")
    vpath = _link_verified_path(args.objects_dir, real_rel)
    if not vpath.is_file():
        raise LinkCheckError(f"{args.output}: shipping executable was not linked through link_check")
    try:
        rec = json.loads(vpath.read_text(encoding="utf-8"))
    except (OSError, ValueError) as err:
        raise LinkCheckError(f"{args.output}: invalid link verification receipt ({err})") from err
    actual_sha = _sha256_file(abs_exe)
    if rec.get("real_rel") != real_rel or rec.get("sha256") != actual_sha:
        raise LinkCheckError(f"{args.output}: shipping executable does not match link_check verification receipt")
    return 0


def _sdk_parts_from_staged(staged_to_scan, sdk_dir):
    """Derive SDK part names from verified link inputs (including archive files linked by path)."""
    parts_path = Path(sdk_dir) / "parts.json"
    src_to_part = {}
    try:
        doc = json.loads(parts_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as err:
        raise LinkCheckError(f"{parts_path}: cannot read parts manifest ({err})") from err
    if not isinstance(doc, dict) or not isinstance(doc.get("parts"), list):
        raise LinkCheckError(f"{parts_path}: invalid parts manifest structure")
    for idx, entry in enumerate(doc["parts"]):
        if not isinstance(entry, dict):
            raise LinkCheckError(f"{parts_path}: parts[{idx}] must be an object")
        pname = entry.get("name")
        if not isinstance(pname, str) or not pname.strip():
            raise LinkCheckError(f"{parts_path}: parts[{idx}] missing valid 'name'")
        sources = entry.get("sources")
        if not isinstance(sources, list) or not all(isinstance(s, str) for s in sources):
            raise LinkCheckError(f"{parts_path}: part {pname!r} 'sources' must be a list of strings")
        for src in sources:
            src_to_part[src.replace("\\", "/")] = pname
        optional = entry.get("optional", [])
        if not isinstance(optional, list) or not all(isinstance(s, str) for s in optional):
            raise LinkCheckError(f"{parts_path}: part {pname!r} 'optional' must be a list of strings")
        for src in optional:
            src_to_part[src.replace("\\", "/")] = pname
    found = set()
    for _, _, rec in staged_to_scan:
        origins_rels = []
        prov = rec.get("member_provenance")
        if isinstance(prov, list):
            for entry in prov:
                if isinstance(entry, dict):
                    origins_rels.append((entry.get("origin"), entry.get("rel")))
        else:
            origins_rels.append((rec.get("source_origin"), rec.get("source_rel")))
        for origin, rel in origins_rels:
            if origin != "sdk" or not isinstance(rel, str):
                continue
            norm = rel.replace("\\", "/")
            if norm in src_to_part:
                found.add(src_to_part[norm])
            elif norm.startswith("src/gpu/"):
                found.add("gpu")
            elif norm.startswith("parts/cxx/"):
                found.add("cxx")
    return sorted(found)


def _cmd_link(args, cmd):
    if not cmd:
        raise LinkCheckError("empty link command")
    cwd = os.getcwd()
    exe_name = Path(cmd[0]).name.lower()
    if exe_name in ("cmake", "cmake.exe") and len(cmd) >= 3 and cmd[1] == "-E" and cmd[2] in ("rm", "remove", "remove_directory"):
        lock_path = Path(args.build_dir) / ".objects.lock"
        with _FileLock(lock_path):
            return subprocess.run(cmd, check=False).returncode
    if "llvm-ar" in exe_name or exe_name in ("ar", "ar.exe"):
        return _handle_ar(cmd, args, cwd)
    if "ranlib" in exe_name:
        return _handle_ranlib(cmd, args, cwd)

    items, out_exe, implib_path = _parse_link_command(cmd, cwd)
    first_input = next((val for k, val in items if k in ("driver_input", "wl_input")), None)
    if first_input is None:
        raise LinkCheckError("shipping link command has no object inputs")

    nm_path = _resolve_nm_tool(args, cmd, label=first_input)
    allowed_wl = _load_windows_layer_allowlist(args.sdk_dir, runtimes_dir=args.runtimes_dir)

    lock_path = Path(args.build_dir) / ".objects.lock"
    with tempfile.TemporaryDirectory(prefix=".link-stage-", dir=args.build_dir) as stage_dir:
        staged_argv = []
        staged_to_scan = []
        idx = 0
        with _FileLock(lock_path):
            by_real = _publish_manifest_locked(args.objects_dir, args.db, args.build_dir)
            for kind, val in items:
                if kind == "driver_input":
                    staged, rec = _stage_verified_input(val, by_real, args.build_dir, cwd, stage_dir, idx)
                    staged_to_scan.append((staged, val, rec))
                    staged_argv.append(str(staged))
                    idx += 1
                elif kind == "driver_raw":
                    staged_argv.append(val)
                elif kind == "wl_input":
                    staged, rec = _stage_verified_input(val, by_real, args.build_dir, cwd, stage_dir, idx)
                    staged_to_scan.append((staged, val, rec))
                    staged_argv.extend(["-Xlinker", str(staged)])
                    idx += 1
                elif kind == "wl_raw":
                    staged_argv.extend(["-Xlinker", val])

        # Scan verified private copies outside .objects.lock so unrelated publishers are not blocked.
        for staged, val, rec in staged_to_scan:
            _check_private_symbols_for_staged(nm_path, staged, val, rec, allowed_wl)

        res = _run_with_optional_rsp(cmd[0], staged_argv, stage_dir)
        if res.returncode != 0:
            return res.returncode

    exe_logical = None
    if out_exe:
        exe_rel, abs_exe = _real_rel_in_build(out_exe, args.build_dir, cwd)
        if exe_rel is not None and abs_exe.is_file():
            exe_logical = _normalize_logical_rel(
                exe_rel, source_dir=args.source_dir, sdk_dir=args.sdk_dir, runtimes_dir=args.runtimes_dir
            )
            vrec = {
                "real_rel": exe_rel,
                "sha256": _sha256_file(abs_exe),
                "parts": _sdk_parts_from_staged(staged_to_scan, args.sdk_dir),
            }
            _atomic_write_text(_link_verified_path(args.objects_dir, exe_rel), json.dumps(vrec, sort_keys=True) + "\n")

    if implib_path:
        imp_rel, abs_imp = _real_rel_in_build(implib_path, args.build_dir, cwd)
        if imp_rel is not None and abs_imp.is_file():
            _check_not_thin_archive(abs_imp, implib_path)
            imp_logical = _normalize_logical_rel(
                imp_rel, source_dir=args.source_dir, sdk_dir=args.sdk_dir, runtimes_dir=args.runtimes_dir
            )
            _record_entry_and_publish(
                args.objects_dir, args.db, args.build_dir, imp_rel, imp_logical,
                exe_logical or imp_logical, _sha256_file(abs_imp),
            )
    return 0


def main(argv=None):
    raw = sys.argv[1:] if argv is None else list(argv)
    if "--" in raw:
        split = raw.index("--")
        own_args, wrapped_cmd = raw[:split], raw[split + 1:]
    else:
        own_args, wrapped_cmd = raw, []

    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="mode", required=True)

    for name in ("compile", "link"):
        p = sub.add_parser(name)
        p.add_argument("--objects-dir", type=Path, required=True)
        p.add_argument("--db", type=Path, required=True)
        p.add_argument("--build-dir", type=Path, required=True)
        p.add_argument("--source-dir", type=Path)
        p.add_argument("--sdk-dir", type=Path)
        p.add_argument("--runtimes-dir", type=Path)
        if name == "compile":
            p.add_argument("--receipt-version", default="1")
        if name == "link":
            p.add_argument("--nm", type=Path)

    pg = sub.add_parser("record-generated")
    pg.add_argument("--objects-dir", type=Path, required=True)
    pg.add_argument("--db", type=Path, required=True)
    pg.add_argument("--build-dir", type=Path, required=True)
    pg.add_argument("--source-dir", type=Path)
    pg.add_argument("--sdk-dir", type=Path)
    pg.add_argument("--runtimes-dir", type=Path)
    pg.add_argument("--source", required=True)
    pg.add_argument("--output", type=Path, required=True)

    pp = sub.add_parser("publish")
    pp.add_argument("--objects-dir", type=Path, required=True)
    pp.add_argument("--db", type=Path, required=True)
    pp.add_argument("--build-dir", type=Path, required=True)

    pl = sub.add_parser("prepare-link")
    pl.add_argument("--objects-dir", type=Path, required=True)
    pl.add_argument("--build-dir", type=Path, required=True)
    pl.add_argument("--output", type=Path, required=True)
    pl.add_argument("--target", required=True)

    pv = sub.add_parser("verify-link")
    pv.add_argument("--objects-dir", type=Path, required=True)
    pv.add_argument("--build-dir", type=Path, required=True)
    pv.add_argument("--output", type=Path, required=True)

    args = parser.parse_args(own_args)
    try:
        if args.mode == "compile":
            return _cmd_compile(args, wrapped_cmd)
        if args.mode == "record-generated":
            return _cmd_record_generated(args)
        if args.mode == "publish":
            return _cmd_publish(args)
        if args.mode == "prepare-link":
            return _cmd_prepare_link(args)
        if args.mode == "verify-link":
            return _cmd_verify_link(args)
        if args.mode == "link":
            return _cmd_link(args, wrapped_cmd)
    except LinkCheckError as err:
        print(f"link_check: {err}", file=sys.stderr)
        return 1
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
