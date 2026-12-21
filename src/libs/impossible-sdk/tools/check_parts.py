#!/usr/bin/env python3
"""Validate parts.json and enforce declared dependency edges across part headers and sources.

    python3 tools/check_parts.py [parts.json]
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from collections import deque
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# Freestanding C headers legal in portable OS/SDK parts.
FREESTANDING_HEADERS = {
    "float.h",
    "iso646.h",
    "limits.h",
    "stdalign.h",
    "stdarg.h",
    "stdatomic.h",
    "stdbool.h",
    "stddef.h",
    "stdint.h",
    "stdnoreturn.h",
}


class PartsError(Exception):
    """Raised when parts.json or a part's includes violate the dependency contract."""


INCLUDE_DIRECTIVE_RE = re.compile(
    r"^\s*(?:#|%:)\s*(?:include(?:_next)?|import)\b\s*(.*)$"
)

_C11_TRIGRAPHS = {
    "=": "#",
    "/": "\\",
    "'": "^",
    "(": "[",
    ")": "]",
    "!": "|",
    "<": "{",
    ">": "}",
    "-": "~",
}


def _match_raw_string_text(text, i, phys):
    """If C++ text[i:] begins a raw string literal (allowing phase-2 splicing through the opening '\"'),
    return (content_start, closing_seq, phys_at_content_start)."""
    n = len(text)
    if i > 0 and (text[i - 1].isalnum() or text[i - 1] == "_"):
        return None
    p, ph = _skip_spliced_newlines(text, i, phys)
    if p < n and text[p] == "u":
        p2, ph2 = _skip_spliced_newlines(text, p + 1, ph)
        if p2 < n and text[p2] == "8":
            p, ph = _skip_spliced_newlines(text, p2 + 1, ph2)
        else:
            p, ph = p2, ph2
    elif p < n and text[p] in ("U", "L"):
        p, ph = _skip_spliced_newlines(text, p + 1, ph)
    if p >= n or text[p] != "R":
        return None
    p, ph = _skip_spliced_newlines(text, p + 1, ph)
    if p >= n or text[p] != '"':
        return None
    # Inside the raw string (from d-char-seq( through )d-char-seq"), phase-2 splicing is reverted.
    p += 1
    delim = []
    while p < n and text[p] != "(":
        ch = text[p]
        if ch in (")", "\\", " ", "\t", "\v", "\f", "\n") or len(delim) >= 16:
            return None
        delim.append(ch)
        p += 1
    if p >= n or text[p] != "(":
        return None
    return p + 1, ")" + "".join(delim) + '"', ph


def _skip_spliced_newlines(text, i, phys):
    """Consume any Phase-2 backslash + optional horizontal whitespace + newline continuations at text[i:]."""
    n = len(text)
    while i < n and text[i] == "\\":
        j = i + 1
        while j < n and text[j] in (" ", "\t", "\f", "\v"):
            j += 1
        if j < n and text[j] == "\n":
            phys += 1
            i = j + 1
            continue
        break
    return i, phys


def _preprocess_cxx23_logical_lines(text):
    """Apply ISO C++23 phases 1-3: no trigraphs, raw strings scanned on unspliced text, pp-number digit separators."""
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    n = len(text)
    results = []
    buf = []
    first_line = None
    line_start = 1
    in_str = None
    in_pp_number = False
    in_ident = False
    i = 0
    phys = 1
    while i < n:
        i, phys = _skip_spliced_newlines(text, i, phys)
        if i >= n:
            break
        ch = text[i]
        if in_str:
            if ch == "\n":
                in_str = None
                in_pp_number = False
                in_ident = False
                results.append((first_line if first_line is not None else line_start, "".join(buf)))
                buf = []
                first_line = None
                phys += 1
                line_start = phys
                i += 1
                continue
            buf.append(ch)
            i += 1
            if ch == "\\":
                i, phys = _skip_spliced_newlines(text, i, phys)
                if i < n and text[i] != "\n":
                    buf.append(text[i])
                    i += 1
                continue
            if ch == in_str:
                in_str = None
            continue
        if ch == "\n":
            in_pp_number = False
            in_ident = False
            results.append((first_line if first_line is not None else line_start, "".join(buf)))
            buf = []
            first_line = None
            phys += 1
            line_start = phys
            i += 1
            continue
        if not in_ident and not in_pp_number and ch in ("R", "u", "U", "L"):
            raw_match = _match_raw_string_text(text, i, phys)
            if raw_match is not None:
                if first_line is None:
                    first_line = phys
                buf.append(" ")
                content_start, closing, content_phys = raw_match
                end = text.find(closing, content_start)
                if end == -1:
                    phys = content_phys + text.count("\n", content_start)
                    i = n
                else:
                    after = end + len(closing)
                    phys = content_phys + text.count("\n", content_start, after)
                    i = after
                continue
        if ch == "'" and in_pp_number:
            # ISO C++23 [lex.ppnumber]: digit separator inside a preprocessing-number (e.g. 1'000, 0xFF'AA).
            i2, phys2 = _skip_spliced_newlines(text, i + 1, phys)
            if i2 < n and (text[i2].isalnum() or text[i2] == "_"):
                buf.append(ch)
                i += 1
                continue
        if ch in ('"', "'"):
            in_pp_number = False
            in_ident = False
            if first_line is None:
                first_line = phys
            in_str = ch
            buf.append(ch)
            i += 1
            continue
        if ch == "/":
            i2, phys2 = _skip_spliced_newlines(text, i + 1, phys)
            if i2 < n and text[i2] == "/":
                in_pp_number = False
                in_ident = False
                buf.append(" ")
                i, phys = i2 + 1, phys2
                while i < n:
                    i, phys = _skip_spliced_newlines(text, i, phys)
                    if i >= n or text[i] == "\n":
                        break
                    i += 1
                continue
            if i2 < n and text[i2] == "*":
                in_pp_number = False
                in_ident = False
                buf.append(" ")
                i, phys = i2 + 1, phys2
                while i < n:
                    i, phys = _skip_spliced_newlines(text, i, phys)
                    if i >= n:
                        break
                    if text[i] == "*":
                        i3, phys3 = _skip_spliced_newlines(text, i + 1, phys)
                        if i3 < n and text[i3] == "/":
                            i, phys = i3 + 1, phys3
                            break
                    if text[i] == "\n":
                        phys += 1
                    i += 1
                continue
        if first_line is None and ch not in (" ", "\t", "\f", "\v"):
            first_line = phys
        if in_pp_number:
            if ch in ("e", "E", "p", "P"):
                i2, _ = _skip_spliced_newlines(text, i + 1, phys)
                if i2 < n and text[i2] in ("+", "-"):
                    buf.append(ch)
                    i += 1
                    i, phys = _skip_spliced_newlines(text, i, phys)
                    buf.append(text[i])
                    i += 1
                    continue
            if not (ch.isalnum() or ch in ("_", ".")):
                in_pp_number = False
        elif in_ident:
            if not (ch.isalnum() or ch == "_"):
                in_ident = False
                if ch == ".":
                    i2, _ = _skip_spliced_newlines(text, i + 1, phys)
                    if i2 < n and text[i2].isdigit():
                        in_pp_number = True
        else:
            if ch.isdigit():
                in_pp_number = True
            elif ch == ".":
                i2, _ = _skip_spliced_newlines(text, i + 1, phys)
                if i2 < n and text[i2].isdigit():
                    in_pp_number = True
            elif ch.isalpha() or ch == "_":
                in_ident = True
        buf.append(ch)
        i += 1
    if buf or first_line is not None:
        results.append((first_line if first_line is not None else line_start, "".join(buf)))
    return results


def preprocess_c_logical_lines(text, is_cxx=False):
    """Apply ISO C11 (is_cxx=False) or ISO C++23 (is_cxx=True) translation phases 1-3.

    Returns [(physical_line, logical_line), ...] with exact 1-based physical line of each logical
    line's first token. C11 translates all nine trigraphs before line splicing and never treats R\"(\"
    as a raw string; C++23 omits trigraphs and parses raw strings on unspliced text.
    """
    if is_cxx:
        return _preprocess_cxx23_logical_lines(text)
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    # Phase 1: C11 trigraph translation preserving each character's 1-based physical line.
    p1 = []
    phys = 1
    i = 0
    n = len(text)
    while i < n:
        if text[i] == "?" and i + 2 < n and text[i + 1] == "?" and text[i + 2] in _C11_TRIGRAPHS:
            p1.append((_C11_TRIGRAPHS[text[i + 2]], phys))
            i += 3
            continue
        ch = text[i]
        p1.append((ch, phys))
        if ch == "\n":
            phys += 1
        i += 1

    # Phase 2: backslash-newline splicing (with optional horizontal whitespace before newline).
    chars = []
    i = 0
    n = len(p1)
    while i < n:
        ch, pline = p1[i]
        if ch == "\\":
            j = i + 1
            while j < n and p1[j][0] in (" ", "\t", "\f", "\v"):
                j += 1
            if j < n and p1[j][0] == "\n":
                i = j + 1
                continue
        chars.append((ch, pline))
        i += 1

    # Phase 3: C11 comments -> single space, normal strings bounded by newline (no C++ raw strings).
    results = []
    buf = []
    first_line = None
    line_start = 1
    in_str = None
    k = 0
    m = len(chars)
    while k < m:
        ch, pline = chars[k]
        if in_str:
            if ch == "\n":
                in_str = None
                results.append((first_line if first_line is not None else line_start, "".join(buf)))
                buf = []
                first_line = None
                line_start = pline + 1
                k += 1
                continue
            buf.append(ch)
            if ch == "\\" and k + 1 < m and chars[k + 1][0] != "\n":
                buf.append(chars[k + 1][0])
                k += 2
                continue
            if ch == in_str:
                in_str = None
            k += 1
        elif ch == "\n":
            results.append((first_line if first_line is not None else line_start, "".join(buf)))
            buf = []
            first_line = None
            line_start = pline + 1
            k += 1
        elif ch in ('"', "'"):
            if first_line is None:
                first_line = pline
            in_str = ch
            buf.append(ch)
            k += 1
        elif ch == "/" and k + 1 < m and chars[k + 1][0] == "/":
            buf.append(" ")
            k += 2
            while k < m and chars[k][0] != "\n":
                k += 1
        elif ch == "/" and k + 1 < m and chars[k + 1][0] == "*":
            buf.append(" ")
            k += 2
            while k < m:
                if chars[k][0] == "*" and k + 1 < m and chars[k + 1][0] == "/":
                    k += 2
                    break
                k += 1
        else:
            if first_line is None and ch not in (" ", "\t", "\f", "\v"):
                first_line = pline
            buf.append(ch)
            k += 1
    if buf or first_line is not None:
        results.append((first_line if first_line is not None else line_start, "".join(buf)))
    return results


def _logical_lines_for_file(fp, rel, default_cxx=False):
    """Return preprocessed (physical_line, logical_line) pairs using the file's language mode."""
    text = read_c_source(fp, rel)
    suf = Path(fp).suffix.lower()
    if suf == ".c":
        return preprocess_c_logical_lines(text, is_cxx=False)
    if suf in (".cpp", ".hpp", ".cc", ".cxx") or default_cxx:
        return preprocess_c_logical_lines(text, is_cxx=True)
    # Shared .h / extensionless headers may be included from either C11 or C++23: check both modes.
    c_lines = preprocess_c_logical_lines(text, is_cxx=False)
    cxx_lines = preprocess_c_logical_lines(text, is_cxx=True)
    seen = set(c_lines)
    merged = list(c_lines)
    for item in cxx_lines:
        if item not in seen:
            seen.add(item)
            merged.append(item)
    return merged


def read_c_source(fp, rel=None):
    """Read a C/C++ source file as UTF-8, stripping any UTF-8 BOM and rejecting UTF-16/UTF-32/NUL encodings."""
    label = rel or str(fp)
    raw = Path(fp).read_bytes()
    if raw.startswith((b"\x00\x00\xfe\xff", b"\xff\xfe\x00\x00", b"\xff\xfe", b"\xfe\xff")):
        raise PartsError(f"{label}: unsupported UTF-16/UTF-32 BOM in C/C++ source")
    if b"\x00" in raw:
        raise PartsError(f"{label}: NUL byte is forbidden in C/C++ source")
    try:
        return raw.decode("utf-8-sig")
    except UnicodeDecodeError as err:
        raise PartsError(f"{label}: source is not valid UTF-8: {err}") from err


def strip_comments_preserve_lines(text):
    """Replace C // and /* ... */ comments with spaces while keeping exact line numbers."""
    out = []
    i = 0
    n = len(text)
    in_str = None
    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if ch == "\n":
                in_str = None
                i += 1
                continue
            if ch == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if ch == in_str:
                in_str = None
            i += 1
        elif ch in ('"', "'"):
            in_str = ch
            out.append(ch)
            i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
        else:
            out.append(ch)
            i += 1
    return "".join(out)


_TRAILING_SPLICE_RE = re.compile(r"\\[ \t\f\v]*$")


def splice_c_lines(text):
    """Apply C phase-2 backslash-newline splicing (including GCC/Clang trailing horizontal whitespace) with physical lines."""
    raw_lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    logical_lines = []
    line_numbers = []
    i = 0
    n = len(raw_lines)
    while i < n:
        start = i + 1
        buf = raw_lines[i]
        while i + 1 < n:
            m = _TRAILING_SPLICE_RE.search(buf)
            if not m:
                break
            i += 1
            buf = buf[: m.start()] + raw_lines[i]
        logical_lines.append(buf)
        line_numbers.append(start)
        i += 1
    return logical_lines, line_numbers


def validate_rel_posix(raw, kind, manifest_path, part_name):
    """Require a clean repository-relative POSIX path with no absolute root, drive letter, backslashes, or '..'."""
    if not isinstance(raw, str) or not raw:
        raise PartsError(f"{manifest_path}: part {part_name!r} has empty {kind} path")
    if "\\" in raw or raw.startswith("/") or re.match(r"^[A-Za-z]:", raw) or Path(raw).is_absolute():
        raise PartsError(f"{manifest_path}: part {part_name!r} {kind} {raw!r} must be a repository-relative POSIX path")
    parts_seg = raw.split("/")
    if any(seg in ("", ".", "..") for seg in parts_seg):
        raise PartsError(f"{manifest_path}: part {part_name!r} {kind} {raw!r} must be a normalized relative path")


def check_no_symlinks(folder, root, manifest_path, part_name):
    if folder.is_symlink():
        raise PartsError(f"{manifest_path}: part {part_name!r} folder cannot be a symlink")
    for dirpath, dirnames, filenames in os.walk(folder, followlinks=False):
        dp = Path(dirpath)
        for entry in (*dirnames, *filenames):
            p = dp / entry
            if p.is_symlink():
                rel = p.relative_to(root).as_posix()
                raise PartsError(f"{manifest_path}: part {part_name!r} contains symlink {rel!r}")


def is_within(child, parent):
    try:
        child.relative_to(parent)
        return True
    except ValueError:
        return False


def load_manifest(manifest_path):
    manifest_path = Path(manifest_path).resolve()
    root = manifest_path.parent
    try:
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as err:
        raise PartsError(f"{manifest_path}: cannot read manifest: {err}") from err
    if not isinstance(data, dict) or not isinstance(data.get("parts"), list):
        raise PartsError(f"{manifest_path}: expected top-level object with 'parts' list")

    parts = {}
    folders = []
    for idx, entry in enumerate(data["parts"]):
        if not isinstance(entry, dict):
            raise PartsError(f"{manifest_path}: part #{idx} must be an object")
        name = entry.get("name")
        folder_rel = entry.get("folder")
        depends = entry.get("depends")
        sources = entry.get("sources")
        if not isinstance(name, str) or not name or not re.fullmatch(r"[a-z][a-z0-9_-]*", name):
            raise PartsError(f"{manifest_path}: invalid part name {name!r}")
        if name in parts:
            raise PartsError(f"{manifest_path}: duplicate part name {name!r}")
        validate_rel_posix(folder_rel, "folder", manifest_path, name)
        folder_raw = root / folder_rel
        if folder_raw.is_symlink():
            raise PartsError(f"{manifest_path}: part {name!r} folder {folder_rel!r} cannot be a symlink")
        folder = folder_raw.resolve()
        if not is_within(folder, root) or folder == root:
            raise PartsError(f"{manifest_path}: part {name!r} folder {folder_rel!r} escapes repo root")
        if not folder.is_dir():
            raise PartsError(f"{manifest_path}: part {name!r} folder {folder_rel!r} does not exist")
        check_no_symlinks(folder, root, manifest_path, name)
        if not isinstance(depends, list) or not all(isinstance(d, str) for d in depends):
            raise PartsError(f"{manifest_path}: part {name!r} 'depends' must be a list of strings")
        if not isinstance(sources, list) or not all(isinstance(s, str) for s in sources):
            raise PartsError(f"{manifest_path}: part {name!r} 'sources' must be a list of strings")

        for other_name, other_folder in folders:
            if is_within(folder, other_folder) or is_within(other_folder, folder):
                raise PartsError(f"{manifest_path}: parts {name!r} and {other_name!r} have overlapping folders")
        folders.append((name, folder))

        src_paths = []
        seen_src = set()
        for s in sources:
            validate_rel_posix(s, "source", manifest_path, name)
            sp = (root / s).resolve()
            if not is_within(sp, folder):
                raise PartsError(f"{manifest_path}: source {s!r} is outside part {name!r} folder {folder_rel!r}")
            if not sp.is_file():
                raise PartsError(f"{manifest_path}: source {s!r} in part {name!r} does not exist")
            if sp in seen_src:
                raise PartsError(f"{manifest_path}: duplicate source {s!r} in part {name!r}")
            seen_src.add(sp)
            src_paths.append(sp)

        optional_raw = entry.get("optional", [])
        if not isinstance(optional_raw, list) or not all(isinstance(s, str) for s in optional_raw):
            raise PartsError(f"{manifest_path}: part {name!r} 'optional' must be a list of relative file paths")
        optional_paths = []
        for s in optional_raw:
            validate_rel_posix(s, "optional", manifest_path, name)
            sp = (root / s).resolve()
            if not is_within(sp, folder):
                raise PartsError(f"{manifest_path}: optional source {s!r} is outside part {name!r} folder {folder_rel!r}")
            if not sp.is_file():
                raise PartsError(f"{manifest_path}: optional source {s!r} in part {name!r} does not exist")
            if sp in seen_src:
                raise PartsError(f"{manifest_path}: duplicate optional source {s!r} in part {name!r}")
            seen_src.add(sp)
            optional_paths.append(sp)

        actual_src = {p.resolve() for p in folder.rglob("*") if p.is_file() and p.suffix in (".c", ".cpp")}
        unlisted = sorted(p.relative_to(root).as_posix() for p in (actual_src - seen_src))
        if unlisted:
            raise PartsError(f"{manifest_path}: part {name!r} has unlisted .c/.cpp source(s): {', '.join(unlisted)}")

        portable = entry.get("portable", True)
        if not isinstance(portable, bool):
            raise PartsError(f"{manifest_path}: part {name!r} 'portable' must be a boolean")
        tier = None
        if "tier" in entry:
            tier = entry["tier"]
            if isinstance(tier, bool) or not isinstance(tier, int) or tier < 0:
                raise PartsError(f"{manifest_path}: part {name!r} 'tier' must be a non-negative integer, got {tier!r}")
            tiers_path = root / "abi" / "tiers.json"
            if not tiers_path.is_file():
                raise PartsError(f"{manifest_path}: part {name!r} declares tier {tier} but {tiers_path} is missing")
            tools_dir = Path(__file__).resolve().parent
            if str(tools_dir) not in sys.path:
                sys.path.insert(0, str(tools_dir))
            import tiers as tiers_mod
            try:
                valid_tiers = set(tiers_mod.tier_numbers(tiers_path))
            except tiers_mod.TiersError as err:
                raise PartsError(str(err)) from None
            if tier not in valid_tiers:
                raise PartsError(f"{manifest_path}: part {name!r} declares unknown tier {tier}")
        licences = entry.get("licences", [])
        if not isinstance(licences, list) or not all(isinstance(x, str) for x in licences):
            raise PartsError(f"{manifest_path}: part {name!r} 'licences' must be a list of relative file paths")
        for lic in licences:
            validate_rel_posix(lic, "licence", manifest_path, name)
            if not (root / lic).is_file():
                raise PartsError(f"{manifest_path}: part {name!r} licence file does not exist: {lic!r}")

        exports_raw = entry.get("exports")
        exports = None
        if exports_raw is not None:
            if not isinstance(exports_raw, list) or not all(isinstance(x, str) for x in exports_raw):
                raise PartsError(f"{manifest_path}: part {name!r} 'exports' must be a list of relative paths")
            exports = []
            for ex in exports_raw:
                validate_rel_posix(ex, "export", manifest_path, name)
                ex_raw = root / ex
                if ex_raw.is_symlink():
                    raise PartsError(f"{manifest_path}: part {name!r} export {ex!r} cannot be a symlink")
                ex_path = ex_raw.resolve()
                if not is_within(ex_path, root) or ex_path == root:
                    raise PartsError(f"{manifest_path}: part {name!r} export {ex!r} escapes repo root")
                if not ex_path.exists():
                    raise PartsError(f"{manifest_path}: part {name!r} export {ex!r} does not exist")
                if ex_path.is_dir():
                    check_no_symlinks(ex_path, root, manifest_path, name)
                exports.append(ex_path)

        parts[name] = {
            "name": name,
            "folder_rel": folder_rel,
            "folder": folder,
            "exports": exports,
            "depends": list(depends),
            "portable": portable,
            "tier": tier,
            "licences": list(licences),
            "sources_rel": list(sources),
            "sources": src_paths,
            "optional_rel": list(optional_raw),
            "optional": optional_paths,
        }

    # Check declared dependencies exist (allowing virtual 'base') and are acyclic.
    for name, info in parts.items():
        for dep in info["depends"]:
            if dep == name:
                raise PartsError(f"{manifest_path}: part {name!r} cannot depend on itself")
            if dep != "base" and dep not in parts:
                raise PartsError(f"{manifest_path}: part {name!r} depends on unknown part {dep!r}")

    visiting = set()
    visited = set()

    def dfs(node, trail):
        if node in visiting:
            cycle = " -> ".join(trail[trail.index(node):] + [node])
            raise PartsError(f"{manifest_path}: dependency cycle detected: {cycle}")
        if node in visited:
            return
        visiting.add(node)
        for dep in parts[node]["depends"]:
            if dep == "base":
                continue
            dfs(dep, trail + [dep])
        visiting.remove(node)
        visited.add(node)

    for name in parts:
        dfs(name, [name])

    if "cxx" in parts:
        cxx_info = parts["cxx"]
        if "base" not in cxx_info["depends"]:
            raise PartsError(f"{manifest_path}: part 'cxx' must declare 'base' in depends")
        req_lics = {
            "licenses/LLVM-libcxx.txt",
            "licenses/LLVM-libcxxabi.txt",
            "licenses/LLVM-libunwind.txt",
        }
        missing_lics = sorted(req_lics - set(cxx_info["licences"]))
        if missing_lics:
            raise PartsError(f"{manifest_path}: part 'cxx' missing required licence notices: {', '.join(missing_lics)}")

    _validate_windows_layer_entries(manifest_path, root, data)
    return root, parts


def _validate_windows_layer_entries(manifest_path, root, data):
    has_wl = "windows_layer" in data
    if not (has_wl or (root / "src").is_dir()):
        return
    tools_dir = Path(__file__).resolve().parent
    if str(tools_dir) not in sys.path:
        sys.path.insert(0, str(tools_dir))
    import link_check as link_check_mod
    try:
        link_check_mod.validate_sdk_windows_layer(root, parts_path=manifest_path, parts_doc=data)
    except link_check_mod.LinkCheckError as err:
        raise PartsError(str(err)) from None


def owner_of(path, parts):
    for name, info in parts.items():
        if is_within(path, info["folder"]):
            return name
    return None


def resolve_include(inc_text, file_path, part_info, root, parts):
    """Resolve an include path against the file's dir, the part's folder, declared deps, and repo root."""
    candidates = [
        file_path.parent / inc_text,
        part_info["folder"] / inc_text,
        *(parts[d]["folder"] / inc_text for d in part_info["depends"] if d in parts),
        root / inc_text,
    ]
    if "base" in part_info["depends"]:
        candidates.append(root / "include" / inc_text)
    for cand in candidates:
        resolved = cand.resolve()
        if resolved.is_file():
            return resolved
    return None


def check_parts(manifest_path):
    root, parts = load_manifest(manifest_path)
    inc_re = INCLUDE_DIRECTIVE_RE

    for name, info in parts.items():
        allowed_deps = set(info["depends"])
        cxx_inc_folder = info["folder"] / "include"
        queue = deque(sorted(
            p.resolve() for p in info["folder"].rglob("*")
            if p.is_file() and (
                p.suffix in (".c", ".h", ".cpp", ".hpp")
                or (
                    not info.get("portable", True)
                    and (
                        (cxx_inc_folder.is_dir() and is_within(p.resolve(), cxx_inc_folder.resolve()))
                        or p.name in ("__external_threading", "__config_site", "__assertion_handler")
                    )
                )
            )
        ))
        scanned = set()
        while queue:
            fp = queue.popleft()
            if fp in scanned:
                continue
            scanned.add(fp)
            rel = fp.relative_to(root).as_posix()
            for lineno, line in _logical_lines_for_file(fp, rel, default_cxx=(not info.get("portable", True) and name == "cxx")):
                m = inc_re.match(line)
                if not m:
                    continue
                operand = m.group(1).strip()
                if operand.startswith('"'):
                    end = operand.find('"', 1)
                    if end == -1:
                        raise PartsError(f"{rel}:{lineno}: malformed #include directive")
                    inc = operand[1:end]
                    target = resolve_include(inc, fp, info, root, parts)
                    if target is None:
                        if not info.get("portable", True) and name == "cxx":
                            rt_roots = [root / "build/llvm-runtimes", ROOT / "build/llvm-runtimes"]
                            sys.path.insert(0, str(ROOT / "tools"))
                            import bootstrap
                            src_pin = next((p for p in bootstrap.sources() if p["name"] == "llvm-runtimes"), None)
                            if src_pin is not None:
                                rt_roots.append(bootstrap.home(src_pin))
                            if any(
                                (r / "libcxx/src" / inc).is_file() and is_within((r / "libcxx/src" / inc).resolve(), r.resolve())
                                for r in rt_roots if r.is_dir()
                            ):
                                continue
                        raise PartsError(f"{rel}:{lineno}: unresolved #include {inc!r} in part {name!r}")
                    if not is_within(target, root):
                        raise PartsError(f"{rel}:{lineno}: #include {inc!r} escapes repository root")
                    if "base" in allowed_deps and is_within(target, root / "include"):
                        continue
                    target_owner = owner_of(target, parts)
                    if target_owner == name:
                        if target not in scanned:
                            queue.append(target)
                        continue
                    if target_owner is not None:
                        if target_owner not in allowed_deps:
                            raise PartsError(
                                f"{rel}:{lineno}: part {name!r} includes {inc!r} from undeclared part {target_owner!r}"
                            )
                        continue
                    raise PartsError(
                        f"{rel}:{lineno}: part {name!r} includes {inc!r} outside any declared part"
                    )
                elif operand.startswith("<"):
                    end = operand.find(">", 1)
                    if end == -1:
                        raise PartsError(f"{rel}:{lineno}: malformed #include directive")
                    inc = operand[1:end]
                    if inc in FREESTANDING_HEADERS:
                        continue
                    target = resolve_include(inc, fp, info, root, parts)
                    if target is not None and is_within(target, root):
                        if "base" in allowed_deps and is_within(target, root / "include"):
                            continue
                        target_owner = owner_of(target, parts)
                        if target_owner == name:
                            if target not in scanned:
                                queue.append(target)
                            continue
                        if target_owner is not None and target_owner in allowed_deps:
                            continue
                        if target_owner is not None:
                            raise PartsError(
                                f"{rel}:{lineno}: part {name!r} includes <{inc}> from undeclared part {target_owner!r}"
                            )
                    if not info.get("portable", True):
                        if re.match(WINDOWS_SDK_HEADER_RE, inc, re.I):
                            raise PartsError(f"{rel}:{lineno}: Windows header <{inc}> is forbidden in part {name!r}")
                        continue
                    if fp in set(info.get("optional", [])) and inc in ("emmintrin.h", "xmmintrin.h", "immintrin.h"):
                        continue
                    raise PartsError(
                        f"{rel}:{lineno}: part {name!r} includes non-freestanding header <{inc}>"
                    )
                else:
                    raise PartsError(
                        f"{rel}:{lineno}: computed #include {operand!r} is forbidden in part {name!r}"
                    )

    check_d3d_header_scope(root, manifest_path)
    check_public_window_header(root)
    check_untyped_pointer_markers(root, manifest_path)
    return parts


_C_TOKEN_RE = re.compile(
    r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|::|[A-Za-z_][A-Za-z0-9_]*|\*|[()\[\]{};,]'
)
_DEFINE_FUNC_BODY_RE = re.compile(r"^(?:#|%:)\s*define\s+[A-Za-z_][A-Za-z0-9_]*\([^)]*\)\s*(.*)$")
_DEFINE_OBJ_BODY_RE = re.compile(r"^(?:#|%:)\s*define\s+[A-Za-z_][A-Za-z0-9_]*\s+(.*)$")
_QUAL_TOKENS = frozenset({"const", "volatile", "restrict", "_Atomic", "__restrict", "__restrict__"})
_MARKER_TOKENS = frozenset({"IM_MEMORY", "IM_CONTEXT", "__IM_MEMORY_TAG__", "__IM_CONTEXT_TAG__"})


def _is_exempt_cxx_header(rel):
    """Exempt upstream libc++ headers under parts/cxx/include/ and __external_threading (covered by check_parts / s9)."""
    return (
        rel == "parts/cxx/__external_threading"
        or rel.startswith("parts/cxx/include/")
    )


def exported_headers(root, manifest_path=None):
    """Return [(header_path, include_dirs, owner_name), ...] derived from include/ and parts.json.

    When a part in parts.json declares 'exports', only those exported files/directories are included;
    otherwise the part's 'folder' is exported. Exempts libc++ headers under parts/cxx/include/ while
    checking SDK-authored headers such as parts/cxx/threading_abi.h and parts/cxx/libc/im_libc.h.
    """
    root = Path(root).resolve()
    if not root.is_dir():
        raise PartsError(f"root directory does not exist: {root}")
    mp = Path(manifest_path).resolve() if manifest_path is not None else (root / "parts.json")
    if manifest_path is not None and not mp.is_file():
        raise PartsError(f"manifest does not exist: {mp}")
    seen = set()
    out = []

    def add_header(p, inc_dirs, owner):
        rp = p.resolve()
        if rp in seen:
            return
        rel = rp.relative_to(root).as_posix()
        if _is_exempt_cxx_header(rel):
            return
        seen.add(rp)
        out.append((rp, list(inc_dirs), owner))

    def _is_dir_header(p):
        if not p.is_file():
            return False
        suf = p.suffix.lower()
        if suf in (".h", ".hpp", ".hh", ".hxx", ".inl", ".inc"):
            return True
        if suf == "" and not p.name.startswith(".") and p.name.upper() not in (
            "README", "LICENSE", "NOTICE", "MAKEFILE", "COPYING", "AUTHORS", "CHANGELOG", "OWNERS",
        ):
            return True
        return False

    inc_dir = root / "include"
    if inc_dir.is_dir():
        for p in sorted(inc_dir.rglob("*")):
            if _is_dir_header(p):
                add_header(p, [inc_dir], "base")

    if mp.is_file():
        _, parts = load_manifest(mp)
        for name, info in parts.items():
            targets = info["exports"] if info["exports"] is not None else [info["folder"]]
            inc_dirs = []
            if inc_dir.is_dir():
                inc_dirs.append(inc_dir)
            if info["folder"] not in inc_dirs:
                inc_dirs.append(info["folder"])
            for ex in targets:
                d = ex if ex.is_dir() else ex.parent
                if d not in inc_dirs:
                    inc_dirs.append(d)
            for dep in info["depends"]:
                if dep != "base" and dep in parts:
                    dep_f = parts[dep]["folder"]
                    if dep_f not in inc_dirs:
                        inc_dirs.append(dep_f)
                    if parts[dep]["exports"]:
                        for ex in parts[dep]["exports"]:
                            d = ex if ex.is_dir() else ex.parent
                            if d not in inc_dirs:
                                inc_dirs.append(d)
            for ex in targets:
                if ex.is_file():
                    add_header(ex, inc_dirs, name)
                elif ex.is_dir():
                    for p in sorted(ex.rglob("*")):
                        if _is_dir_header(p):
                            add_header(p, inc_dirs, name)
    else:
        for folder in (root / "ui", root / "parts"):
            if not folder.is_dir():
                continue
            for p in sorted(folder.rglob("*")):
                if _is_dir_header(p):
                    inc_dirs = [d for d in (inc_dir, folder, p.parent) if d.is_dir()]
                    add_header(p, inc_dirs, folder.name)
    return out


def _tokenize_c_text(lineno, text):
    """Tokenize C/C++ code text into [(lineno, token), ...], keeping '::' as a distinct token."""
    tokens = []
    for m in _C_TOKEN_RE.finditer(text):
        tok = m.group(0)
        if tok[0] in ('"', "'"):
            continue
        tokens.append((lineno, tok))
    return tokens


_TYPEDEF_VOID_RE = re.compile(
    r"\btypedef\s+(?:(?:const|volatile|restrict|_Atomic)\s+)*([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)\s*;"
)
_USING_VOID_RE = re.compile(
    r"\busing\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(?:(?:const|volatile|restrict|_Atomic)\s+)*([A-Za-z_][A-Za-z0-9_]*)\s*;"
)


_DEFINE_OBJ_ALIAS_RE = re.compile(
    r"^(?:#|%:)\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(?:(?:const|volatile|restrict|_Atomic)\s+)*([A-Za-z_][A-Za-z0-9_]*)\s*$"
)


def _collect_void_alias_pairs(lines):
    """Extract (src, dst) typedef/using/#define alias pairs across logical lines (including multiline declarations)."""
    pairs = []
    non_dir = []
    for _, line in lines:
        s = line.lstrip()
        if not s:
            continue
        if s.startswith("#") or s.startswith("%:"):
            dm = _DEFINE_OBJ_ALIAS_RE.match(s)
            if dm:
                pairs.append((dm.group(2), dm.group(1)))
            continue
        non_dir.append(s)
    body = " ".join(non_dir)
    for m in _TYPEDEF_VOID_RE.finditer(body):
        pairs.append((m.group(1), m.group(2)))
    for m in _USING_VOID_RE.finditer(body):
        pairs.append((m.group(2), m.group(1)))
    return pairs


def _close_void_aliases(pairs, extra_void_aliases=None):
    """Compute fixed-point closure of all aliases transitively equal to 'void'."""
    aliases = {"void"}
    if extra_void_aliases:
        aliases.update(extra_void_aliases)
    changed = True
    while changed:
        changed = False
        for src, dst in pairs:
            if src in aliases and dst not in aliases:
                aliases.add(dst)
                changed = True
    return aliases


def collect_void_aliases_for_files(paths, root):
    """Collect transitive typedef/using aliases of 'void' across a set of headers regardless of filename order."""
    root = Path(root).resolve()
    pairs = []
    for p in paths:
        rp = Path(p).resolve()
        rel = rp.relative_to(root).as_posix()
        pairs.extend(_collect_void_alias_pairs(_logical_lines_for_file(rp, rel)))
    return _close_void_aliases(pairs)


def _is_ident_tok(tok):
    return bool(tok) and (tok[0].isalpha() or tok[0] == "_")


def _check_untyped_void_tokens(rel, toks, void_aliases=None, scope_names=None):
    """Reject any unmarked 'void ... *' (or parenthesized 'void (*p)' or qualified void alias)."""
    vset = void_aliases if void_aliases is not None else {"void"}
    snames = scope_names if scope_names is not None else set()
    n = len(toks)
    for star_idx, (star_line, star_tok) in enumerate(toks):
        if star_tok != "*":
            continue
        # Walk backward from '*' across post-type qualifiers, markers, and non-function-pointer '(' wrappers.
        j = star_idx - 1
        marked_after = False
        is_fn_ptr = False
        paren_depth = 0
        while j >= 0:
            t = toks[j][1]
            if t in _QUAL_TOKENS or t in _MARKER_TOKENS:
                if t in _MARKER_TOKENS:
                    marked_after = True
                j -= 1
            elif t == "(":
                paren_depth += 1
                j -= 1
            else:
                break
        if paren_depth > 0:
            # Find the matching ')' for the outermost '(' before '*'; if followed by '(', it is a function pointer returning void.
            depth = paren_depth
            fwd = star_idx + 1
            while fwd < n and depth > 0:
                if toks[fwd][1] == "(":
                    depth += 1
                elif toks[fwd][1] == ")":
                    depth -= 1
                fwd += 1
            if depth == 0 and fwd < n and toks[fwd][1] == "(":
                is_fn_ptr = True
        if is_fn_ptr or j < 0 or not _is_ident_tok(toks[j][1]):
            continue

        # Collect the full qualified name ending at toks[j], consuming a left identifier across '::' ONLY when
        # Clang's AST declared it as a namespace/record scope (never gluing specifiers like 'constexpr' before '::A').
        end_line = toks[j][0]
        segs = [toks[j][1]]
        cur = j - 1
        has_leading_colons = False
        while cur >= 0 and toks[cur][1] == "::":
            if cur - 1 >= 0 and _is_ident_tok(toks[cur - 1][1]) and toks[cur - 1][1] in snames:
                segs.insert(0, toks[cur - 1][1])
                cur -= 2
            else:
                has_leading_colons = True
                cur -= 1
                break
        name_start = cur + 1
        full_name = ("::" if has_leading_colons else "") + "::".join(segs)
        if full_name not in vset:
            continue

        # Check for IM_MEMORY / IM_CONTEXT immediately before the matched type (allowing cv-qualifiers between).
        k = name_start - 1
        marked_before = False
        while k >= 0 and (toks[k][1] in _QUAL_TOKENS or toks[k][1] in _MARKER_TOKENS):
            if toks[k][1] in _MARKER_TOKENS:
                marked_before = True
            k -= 1
        if not (marked_before or marked_after):
            raise PartsError(
                f"{rel}:{end_line}: unmarked untyped pointer '{full_name} *' (mark with IM_MEMORY or IM_CONTEXT)"
            )


def check_header_macro_markers(header_path, root, extra_void_aliases=None, win_names=None):
    """Check isolated #define replacement bodies in one header for unmarked void * (and void aliases) or Windows types."""
    root = Path(root).resolve()
    p = Path(header_path).resolve()
    rel = p.relative_to(root).as_posix()
    lines = _logical_lines_for_file(p, rel)
    void_aliases = _close_void_aliases(_collect_void_alias_pairs(lines), extra_void_aliases)
    for lineno, line in lines:
        s = line.lstrip()
        if not s:
            continue
        if s.startswith("#") or s.startswith("%:"):
            dm = _DEFINE_FUNC_BODY_RE.match(s) or _DEFINE_OBJ_BODY_RE.match(s)
            if dm and dm.group(1):
                toks = _tokenize_c_text(lineno, dm.group(1))
                _check_untyped_void_tokens(rel, toks, void_aliases)
                if win_names:
                    for tline, tok in toks:
                        if tok in win_names:
                            raise PartsError(
                                f"{rel}:{tline}: macro exposes Windows/COM type {tok!r}"
                            )
    return void_aliases


def check_untyped_pointer_markers(root, manifest_path=None):
    """Require every untyped void * in exported headers (and isolated #define bodies) to carry IM_MEMORY or IM_CONTEXT."""
    root = Path(root).resolve()
    for p, _, _ in exported_headers(root, manifest_path):
        rel = p.relative_to(root).as_posix()
        decl_toks = []
        for lineno, line in _logical_lines_for_file(p, rel):
            s = line.lstrip()
            if not s:
                continue
            if s.startswith("#") or s.startswith("%:"):
                dm = _DEFINE_FUNC_BODY_RE.match(s) or _DEFINE_OBJ_BODY_RE.match(s)
                if dm and dm.group(1):
                    _check_untyped_void_tokens(rel, _tokenize_c_text(lineno, dm.group(1)))
                continue
            decl_toks.extend(_tokenize_c_text(lineno, s))
        _check_untyped_void_tokens(rel, decl_toks)


PUBLIC_HEADER_WINDOWS_TYPE_RE = re.compile(
    r"\b(?:HWND|HCURSOR|HINSTANCE|HDC|HANDLE|HMODULE|WPARAM|LPARAM|LRESULT|HRESULT|DWORD|LPCWSTR|LPWSTR)\b"
)


def check_public_window_header(root):
    """Enforce that include/ never declares Windows handle types and that im_window hides native/cursor behind opaque im_window_state."""
    root = Path(root).resolve()
    inc_dir = root / "include"
    if not inc_dir.is_dir():
        return
    for p in sorted(inc_dir.rglob("*")):
        if not p.is_file() or p.suffix.lower() not in (".h", ".hpp"):
            continue
        rel = p.relative_to(root).as_posix()
        lines = _logical_lines_for_file(p, rel)
        for lineno, line in lines:
            m = PUBLIC_HEADER_WINDOWS_TYPE_RE.search(line)
            if m:
                raise PartsError(f"{rel}:{lineno}: public header must not declare Windows type {m.group(0)!r}")
        joined = "\n".join(line for _, line in lines)
        if re.search(r"\bstruct\s+im_window_state\s*\{", joined):
            raise PartsError(f"{rel}: struct im_window_state must remain opaque in include/")
        if rel == "include/impossible/window.h":
            m_struct = re.search(r"typedef\s+struct\s+im_window\s*\{([^}]*)\}\s*im_window\s*;", joined, re.S)
            if not m_struct:
                raise PartsError(f"{rel}: missing typedef struct im_window declaration")
            body = m_struct.group(1)
            if not re.search(r"\bstruct\s+im_window_state\s*\*\s*state\s*;", body):
                raise PartsError(f"{rel}: im_window must declare opaque 'struct im_window_state *state;'")
            for forbidden in ("native", "cursor"):
                if re.search(rf"\b{forbidden}\b", body):
                    raise PartsError(f"{rel}: im_window must not expose {forbidden!r} field")


D3D_FORBIDDEN_SDK_HEADER_RE = (
    r"^(?:d3d[0-9a-z_]*|dxgi[0-9a-z_]*|d2d[0-9a-z_]*|dwrite[0-9a-z_]*|dcomp|guiddef|initguid|"
    r"wrl(?:/.*)?|windows|winbase|windef|winnt|winuser|wingdi|winerror|winsock|winsock2|ws2tcpip|"
    r"wtypes|unknwn|objbase|ole2|combaseapi|rpc|shellapi|shlobj|bcrypt|wincrypt|dwmapi|"
    r"mmsystem|minwindef|minwinbase|processthreadsapi|synchapi|handleapi|errhandlingapi|"
    r"fibersapi|profileapi|sysinfoapi|fileapi|heapapi|memoryapi|libloaderapi)\.h$"
)


def _resolve_repo_include(inc_text, file_path, root):
    for cand in (file_path.parent / inc_text, root / "include" / inc_text, root / "src" / inc_text, root / inc_text):
        resolved = cand.resolve()
        if resolved.is_file() and is_within(resolved, root.resolve()):
            return resolved
    return None


def _scan_file_includes(fp, root, inc_re):
    rel = fp.relative_to(root).as_posix()
    entries = []
    for lineno, line in _logical_lines_for_file(fp, rel):
        m = inc_re.match(line)
        if not m:
            continue
        operand = m.group(1).strip()
        if operand.startswith('"'):
            end = operand.find('"', 1)
            if end == -1:
                raise PartsError(f"{rel}:{lineno}: malformed #include directive")
            inc = operand[1:end]
            entries.append((lineno, '"', inc, _resolve_repo_include(inc, fp, root)))
        elif operand.startswith("<"):
            end = operand.find(">", 1)
            if end == -1:
                raise PartsError(f"{rel}:{lineno}: malformed #include directive")
            inc = operand[1:end]
            entries.append((lineno, "<", inc, _resolve_repo_include(inc, fp, root)))
        else:
            raise PartsError(f"{rel}:{lineno}: computed #include {operand!r} is forbidden")
    return entries


def check_d3d_header_scope(root, manifest_path):
    """Enforce that only parts.json windows_layer src/gpu/ sources include src/gpu/im_d3d.h and never Windows/D3D SDK headers."""
    root = Path(root).resolve()
    d3d_header = (root / "src" / "gpu" / "im_d3d.h").resolve()
    gpu_dir = (root / "src" / "gpu").resolve()
    inc_re = INCLUDE_DIRECTIVE_RE

    raw_manifest = json.loads(Path(manifest_path).read_text(encoding="utf-8"))
    raw_wl = raw_manifest.get("windows_layer", [])
    declared_gpu_win = {
        (root / rel).resolve()
        for rel in raw_wl
        if isinstance(rel, str) and rel.startswith("src/gpu/")
    }

    if d3d_header.is_file():
        for lineno, kind, inc, _ in _scan_file_includes(d3d_header, root, inc_re):
            if kind != "<" or inc not in ("stddef.h", "stdint.h"):
                raise PartsError(
                    f"src/gpu/im_d3d.h:{lineno}: generated D3D header may only include <stddef.h>/<stdint.h>, found {inc!r}"
                )

    scan_roots = [root / d for d in ("include", "src", "ui", "parts", "samples") if (root / d).is_dir()]
    file_includes = {}
    for folder in scan_roots:
        for p in sorted(folder.rglob("*")):
            if not p.is_file() or p.suffix not in (".c", ".h", ".cpp", ".hpp"):
                continue
            rp = p.resolve()
            if rp == d3d_header:
                continue
            file_includes[rp] = _scan_file_includes(rp, root, inc_re)

    def _is_im_d3d_inc(inc, target):
        norm = inc.replace("\\", "/")
        return target == d3d_header or norm == "im_d3d.h" or norm.endswith("/im_d3d.h")

    def _is_forbidden_gpu_external(kind, inc, target):
        # Inside src/gpu/, only freestanding C headers (<stddef.h>, <stdint.h>, etc.) or
        # repo-internal headers (resolved inside root, excluding Windows/D3D SDK headers) are allowed.
        if target is not None:
            return False
        if kind == "<" and inc in FREESTANDING_HEADERS:
            return False
        return True

    # 1. Outside src/gpu/: forbid direct OR transitive inclusion of im_d3d.h (e.g. via a src/gpu/ helper header).
    for rp, entries in file_includes.items():
        if is_within(rp, gpu_dir):
            continue
        rel = rp.relative_to(root).as_posix()
        seen = {rp}
        stack = [(rp, entries)]
        while stack:
            cur_p, cur_entries = stack.pop()
            cur_rel = cur_p.relative_to(root).as_posix()
            for lineno, _, inc, target in cur_entries:
                if _is_im_d3d_inc(inc, target):
                    via = "" if cur_p == rp else f" (included from {rel})"
                    raise PartsError(
                        f"{cur_rel}:{lineno}: only the Windows half of gpu (src/gpu/ declared in parts.json windows_layer) "
                        f"may include src/gpu/im_d3d.h{via}"
                    )
                if target is not None and target not in seen:
                    seen.add(target)
                    t_entries = file_includes.get(target)
                    if t_entries is None and target.is_file():
                        t_entries = _scan_file_includes(target, root, inc_re)
                    if t_entries:
                        stack.append((target, t_entries))

    # 2. Inside src/gpu/: forbid ANY non-freestanding external header (catching <d3d11.h>, <unknwnbase.h>,
    # <windows.h>, etc. directly or transitively), and require any .c/.cpp reaching im_d3d.h (direct or via
    # helper header) to be declared in parts.json windows_layer.
    for rp, entries in file_includes.items():
        if not is_within(rp, gpu_dir):
            continue
        rel = rp.relative_to(root).as_posix()
        for lineno, kind, inc, target in entries:
            if _is_forbidden_gpu_external(kind, inc, target):
                raise PartsError(
                    f"{rel}:{lineno}: external header {inc!r} is forbidden in src/gpu/ "
                    f"(only freestanding headers, repo headers, and src/gpu/im_d3d.h are allowed)"
                )
        if rp.suffix not in (".c", ".cpp"):
            continue
        seen = {rp}
        stack = [(rp, entries)]
        while stack:
            cur_p, cur_entries = stack.pop()
            cur_rel = cur_p.relative_to(root).as_posix()
            for lineno, kind, inc, target in cur_entries:
                if _is_forbidden_gpu_external(kind, inc, target):
                    raise PartsError(
                        f"{cur_rel}:{lineno}: external header {inc!r} is forbidden in gpu translation unit {rel}"
                    )
                if _is_im_d3d_inc(inc, target) and rp not in declared_gpu_win:
                    via = "" if cur_p == rp else f" (included from {rel})"
                    raise PartsError(
                        f"{cur_rel}:{lineno}: undeclared gpu source {rel} may not include src/gpu/im_d3d.h{via} "
                        f"(declare it in parts.json windows_layer)"
                    )
                if target is not None and target != d3d_header and target not in seen:
                    seen.add(target)
                    t_entries = file_includes.get(target)
                    if t_entries is None and target.is_file():
                        t_entries = _scan_file_includes(target, root, inc_re)
                    if t_entries:
                        stack.append((target, t_entries))


CXX_NEEDS_PROVIDERS = {"libc", "base", "section-4", "section-5", "section-6"}
CXX_LIBC_ALLOWED_UNDEFS = {"im_alloc", "im_free", "im_print", "memcpy", "memmove", "memset", "memcmp", "___chkstk_ms"}
WINDOWS_SDK_HEADER_RE = (
    r"^(?:windows|winbase|windef|winnt|winuser|wingdi|winerror|winsock|winsock2|ws2tcpip|"
    r"wtypes|unknwn|objbase|ole2|combaseapi|rpc|shellapi|shlobj|bcrypt|wincrypt|dwmapi|"
    r"mmsystem|minwindef|minwinbase|processthreadsapi|synchapi|handleapi|errhandlingapi|"
    r"fibersapi|profileapi|sysinfoapi|fileapi|heapapi|memoryapi|libloaderapi)\.h$"
)
# Exact MinGW standard C / CRT headers allowed under x86_64-w64-mingw32/include/ when
# compiling the public C++23 interface (excludes every Windows SDK header such as guiddef.h, windows.h, etc.).
ALLOWED_MINGW_CRT_HEADERS = {
    "_mingw.h", "_mingw_locale.h", "_mingw_mac.h", "_mingw_off_t.h", "_mingw_secapi.h",
    "_mingw_stat64.h", "_timeval.h", "assert.h", "corecrt.h", "corecrt_memory.h",
    "corecrt_stdio_config.h", "corecrt_wconio.h", "corecrt_wctype.h", "corecrt_wdirect.h",
    "corecrt_wio.h", "corecrt_wprocess.h", "corecrt_wstdio.h", "corecrt_wstdlib.h",
    "corecrt_wstring.h", "corecrt_wtime.h", "crtdefs.h", "ctype.h", "errno.h",
    "fenv.h", "float.h", "inttypes.h", "io.h", "limits.h", "locale.h", "math.h",
    "pthread_compat.h", "pthread_time.h", "setjmp.h", "signal.h", "stdarg.h",
    "stdbool.h", "stddef.h", "stdint.h", "stdio.h", "stdlib.h", "string.h",
    "sys/stat.h", "sys/timeb.h", "sys/types.h", "time.h", "uchar.h", "vadefs.h",
    "wchar.h", "wctype.h",
}


def base_thread_symbols(header_path):
    """The functions base's include/impossible/thread.h declares, plus base's emulated-TLS exit hook setter: what
    the cxx threading adapter may leave undefined (D07 T01 §17)."""
    if not header_path.is_file():
        raise PartsError(f"missing {header_path}")
    names = set(re.findall(r"\b(im_[a-z0-9_]+)\s*\(", re.sub(r"/\*.*?\*/", "", header_path.read_text(encoding="utf-8"), flags=re.S)))
    return names | {"__im_set_emutls_exit_hook", "__im_mutex_is_owned"}


def parse_cxx_needs(needs_path):
    """Parse parts/cxx/needs.txt into an ordered list of (provider, symbol) pairs."""
    lines = needs_path.read_text(encoding="utf-8").splitlines()
    entries = []
    seen = set()
    for lineno, raw in enumerate(lines, 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        cols = line.split()
        if len(cols) != 2:
            raise PartsError(f"{needs_path}:{lineno}: expected '<provider> <symbol>', got {raw!r}")
        provider, sym = cols
        if provider not in CXX_NEEDS_PROVIDERS:
            raise PartsError(f"{needs_path}:{lineno}: unknown provider {provider!r}")
        if sym in seen:
            raise PartsError(f"{needs_path}:{lineno}: duplicate symbol {sym!r}")
        seen.add(sym)
        entries.append((provider, sym))
    if not entries:
        raise PartsError(f"{needs_path}: symbol inventory is empty")
    if entries != sorted(entries):
        raise PartsError(f"{needs_path}: entries must be sorted by (provider, symbol)")
    return entries


def _llvm_tools_for_cxx(root):
    sys.path.insert(0, str(root / "tools"))
    import bootstrap
    llvm = next((bootstrap.home(p) for p in bootstrap.components() if p["name"] == "llvm-mingw"), None)
    if llvm is None or not llvm.is_dir():
        raise PartsError("llvm-mingw is not installed: run tools/bootstrap.py")
    ext = ".exe" if os.name == "nt" else ""
    cxx = llvm / "bin" / f"x86_64-w64-mingw32-clang++{ext}"
    cc = llvm / "bin" / f"x86_64-w64-mingw32-clang{ext}"
    nm = llvm / "bin" / f"llvm-nm{ext}"
    for tool in (cxx, cc, nm):
        if not tool.is_file():
            raise PartsError(f"missing pinned LLVM tool {tool}")
    rt = root / "build/llvm-runtimes"
    if not rt.is_dir():
        src_pin = next((p for p in bootstrap.sources() if p["name"] == "llvm-runtimes"), None)
        if src_pin is not None and bootstrap.home(src_pin).is_dir():
            rt = bootstrap.home(src_pin)
    if not rt.is_dir():
        raise PartsError("pinned llvm-runtimes sources not found: run tools/bootstrap.py")
    return cc, cxx, nm, rt


def _nm_symbols(nm, obj_paths, flags):
    if isinstance(flags, str):
        flags = [flags]
    syms = set()
    for obj in obj_paths:
        res = subprocess.run([str(nm), *flags, "--format=just-symbols", str(obj)],
                             capture_output=True, text=True, timeout=60)
        if res.returncode != 0:
            raise PartsError(f"llvm-nm failed on {obj}: {res.stderr.strip()}")
        for line in res.stdout.splitlines():
            s = line.strip()
            if s:
                syms.add(s)
    return syms


def _compile_cached(jobs, cache_dir, stamp_data):
    """Compile object jobs into cache_dir, reusing existing .o files when inputs are unchanged."""
    cache_dir.mkdir(parents=True, exist_ok=True)
    stamp_file = cache_dir / ".stamp.json"
    want_stamp = json.dumps(stamp_data, sort_keys=True)
    need_rebuild = not stamp_file.is_file() or stamp_file.read_text(encoding="utf-8") != want_stamp
    if not need_rebuild and all(obj.is_file() for _, _, obj, _ in jobs):
        return [obj for _, _, obj, _ in jobs]

    def run_one(job):
        tool, src, obj, flags = job
        res = subprocess.run([str(tool), "-c", str(src), "-o", str(obj), *flags],
                             capture_output=True, text=True, timeout=120)
        if res.returncode != 0:
            raise PartsError(f"compile failed for {src}: {res.stderr.strip()}")
        return obj

    with ThreadPoolExecutor(max_workers=min(6, os.cpu_count() or 2)) as pool:
        objs = list(pool.map(run_one, jobs))
    stamp_file.write_text(want_stamp, encoding="utf-8")
    return objs


def _file_sha256(path):
    with open(path, "rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def _generate_private_header(root, out_path):
    """Generate im_private.h from abi/tiers.json, translating tier/generator errors to PartsError."""
    sys.path.insert(0, str(root / "tools"))
    import gen_imports as gen_imports_mod
    import tiers as tiers_mod

    tiers_path = root / "abi/tiers.json"
    try:
        gen_imports_mod.write_header(gen_imports_mod.collect_functions(tiers_path), out_path)
    except (gen_imports_mod.GenImportsError, tiers_mod.TiersError, OSError) as error:
        raise PartsError(str(error)) from None


def check_cxx_needs(root, cxx_objects_dir=None):
    """Verify parts/cxx/needs.txt matches llvm-nm on the pinned runtime objects and parts/cxx/libc/."""
    cxx_dir = root / "parts/cxx"
    if not cxx_dir.is_dir():
        return
    needs_path = cxx_dir / "needs.txt"
    if not needs_path.is_file():
        raise PartsError(f"missing required symbol inventory {needs_path}")
    entries = parse_cxx_needs(needs_path)
    want_syms = {sym for _, sym in entries}
    libc_want = {sym for prov, sym in entries if prov == "libc"}

    spec_path = root / "parts/cxx/runtime_sources.json"
    if not spec_path.is_file():
        raise PartsError(f"missing {spec_path}")
    try:
        spec = json.loads(spec_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as err:
        raise PartsError(f"{spec_path}: invalid JSON ({err})") from None
    if not isinstance(spec, dict):
        raise PartsError(f"{spec_path}: runtime spec root must be a JSON object")
    comps = spec.get("components", {})
    for req in ("libcxx", "libcxxabi", "libunwind"):
        if not isinstance(comps.get(req), list) or not comps[req]:
            raise PartsError(f"{spec_path}: missing non-empty component {req!r}")

    # Enforce zero Windows SDK headers anywhere under parts/cxx/ (including parts/cxx/include/ and extensionless headers).
    cxx_dir = root / "parts/cxx"
    cxx_inc_dir = cxx_dir / "include"
    libc_dir = root / "parts/cxx/libc"
    libc_files = sorted(libc_dir.glob("*.c"))
    if not libc_files:
        raise PartsError(f"no C sources in {libc_dir}")
    for fp in sorted(cxx_dir.rglob("*")):
        if not fp.is_file():
            continue
        in_inc = is_within(fp.resolve(), cxx_inc_dir.resolve()) if cxx_inc_dir.is_dir() else False
        if in_inc or fp.suffix in (".c", ".h", ".cpp", ".hpp") or fp.name in ("__external_threading", "__config_site", "__assertion_handler"):
            text = strip_comments_preserve_lines(fp.read_text(encoding="utf-8"))
            for m in re.finditer(r"^\s*#\s*include(?:_next)?\s*[<\"]([^>\"]+)[>\"]", text, re.M):
                inc_base = Path(m.group(1)).name
                if re.match(WINDOWS_SDK_HEADER_RE, inc_base, re.I):
                    raise PartsError(f"{fp.relative_to(root).as_posix()}: Windows header <{m.group(1)}> is forbidden in parts/cxx/")

    cc, cxx, nm, rt = _llvm_tools_for_cxx(root)

    tools_dir = Path(__file__).resolve().parent
    if str(tools_dir) not in sys.path:
        sys.path.insert(0, str(tools_dir))
    import link_check as link_check_mod
    try:
        link_check_mod.validate_runtime_windows_sources(root, runtimes_dir=rt, require_runtime_spec=True)
    except link_check_mod.LinkCheckError as err:
        raise PartsError(str(err)) from None

    ext_thr_path = root / "parts/cxx/__external_threading"
    thr_abi_path = root / "parts/cxx/threading_abi.h"
    cfg_site_path = cxx_inc_dir / "__config_site"
    assert_hdr_path = cxx_inc_dir / "__assertion_handler"
    if not (ext_thr_path.is_file() and thr_abi_path.is_file() and cfg_site_path.is_file() and assert_hdr_path.is_file()):
        raise PartsError("missing required parts/cxx/include/ or parts/cxx/ threading headers")

    upstream_assert = rt / "libcxx/vendor/llvm/default_assertion_handler.in"
    if upstream_assert.is_file() and assert_hdr_path.read_bytes() != upstream_assert.read_bytes():
        raise PartsError("parts/cxx/include/__assertion_handler drifted from pinned default_assertion_handler.in")

    # Transitive header allowlist over the effective C++23 public interface using Clang -H.
    # Only parts/cxx/, pinned libcxx/include/, Clang builtin resource headers, and standard C/CRT
    # headers under x86_64-w64-mingw32/include/ are permitted (banning every Windows SDK header).
    # Include every header exported under parts/cxx/include/ so unprobed overlays cannot slip through.
    probe_lines = [
        "#include <string>",
        "#include <vector>",
        "#include <map>",
        "#include <mutex>",
        "#include <thread>",
        "#include <condition_variable>",
        "#include <charconv>",
        "#include <__external_threading>",
    ]
    for hdr in sorted(cxx_inc_dir.rglob("*")):
        if hdr.is_file():
            rel_inc = hdr.relative_to(cxx_inc_dir).as_posix()
            if rel_inc not in ("__config_site", "__assertion_handler", "__external_threading"):
                probe_lines.append(f"#include <{rel_inc}>")
    probe_src = "\n".join(probe_lines) + "\n"
    probe_cmd = [
        str(cxx), "-std=c++23", "-nostdinc++", "-fsyntax-only", "-H",
        "-D_CRTIMP=", "-D_SECIMP=",
        f"-I{cxx_inc_dir}", f"-I{cxx_dir}", f"-I{rt / 'libcxx/include'}", f"-I{root / 'include'}",
        "-x", "c++", "-",
    ]
    probe_res = subprocess.run(probe_cmd, input=probe_src, capture_output=True, text=True, timeout=60)
    if probe_res.returncode != 0:
        raise PartsError(f"C++ public header check failed:\n{probe_res.stderr}")
    cxx_dir_res = cxx_dir.resolve()
    libcxx_inc_res = (rt / "libcxx/include").resolve()
    llvm_root_res = cxx.resolve().parents[1]
    mingw_inc_dirs = [
        (llvm_root_res / "x86_64-w64-mingw32/include").resolve(),
        (llvm_root_res / "include").resolve(),
    ]
    clang_lib_res = (llvm_root_res / "lib/clang").resolve()
    for line in probe_res.stderr.splitlines():
        if not line.startswith("."):
            continue
        inc_raw = line.lstrip(". ").strip()
        if os.name == "nt" and inc_raw.startswith("\\\\\\\\"):
            inc_raw = inc_raw.replace("\\\\", "\\")
        inc_path = Path(inc_raw).resolve()
        # base's public headers (<impossible/thread.h> from __external_threading, D07 T01 §17) are SDK-owned and held
        # to no Windows type by tools/header_check.py.
        if is_within(inc_path, (root / "include/impossible").resolve()):
            continue
        if is_within(inc_path, cxx_dir_res) or is_within(inc_path, libcxx_inc_res) or is_within(inc_path, clang_lib_res):
            continue
        allowed_mingw = False
        for mingw_inc_res in mingw_inc_dirs:
            if is_within(inc_path, mingw_inc_res):
                rel_mingw = inc_path.relative_to(mingw_inc_res).as_posix().lower()
                if rel_mingw in ALLOWED_MINGW_CRT_HEADERS:
                    allowed_mingw = True
                    break
        if allowed_mingw:
            continue
        raise PartsError(f"C++ public interface transitively includes forbidden header: {inc_raw}")

    if cxx_objects_dir is not None:
        obj_dir = Path(cxx_objects_dir)
        rt_objs = sorted(p for p in obj_dir.iterdir() if p.is_file() and p.suffix in (".o", ".obj"))
        if not rt_objs:
            raise PartsError(f"{obj_dir}: no runtime object files found")
    else:
        cache_dir = root / "build/cxx-needs-cache"
        common_cxx = [
            *spec.get("public_cxx_flags", []),
            *spec["common_cxx_flags"],
            f"-I{cxx_inc_dir}",
            f"-I{cxx_dir}",
            f"-I{root / 'include'}",
            f"-I{rt / 'libcxx/include'}",
            f"-I{rt / 'libcxxabi/include'}",
            f"-I{rt / 'libunwind/include'}",
            f"-I{rt / 'libcxx/src'}",
        ]
        common_c = [
            *spec["common_c_flags"],
            f"-I{rt / 'libunwind/include'}",
            f"-I{rt / 'libunwind/src'}",
        ]
        sys.path.insert(0, str(root / "tools"))
        import bootstrap
        im_private_h_rt = cache_dir / "im_private.h"
        _generate_private_header(root, im_private_h_rt)
        win_sources = set(spec.get("windows_sources", []))
        rt_jobs = []
        for comp, files in comps.items():
            for rel in files:
                src = rt / rel
                if not src.is_file():
                    raise PartsError(f"missing pinned runtime source {src}")
                obj = cache_dir / f"{comp}_{rel.replace('/', '_')}.o"
                if rel.endswith(".cpp"):
                    flags = [*common_cxx, f"-I{rt / comp / 'src'}"] if comp != "libcxx" else list(common_cxx)
                    if rel in win_sources:
                        flags = [*flags, "-include", str(im_private_h_rt)]
                    rt_jobs.append((cxx, src, obj, flags))
                else:
                    rt_jobs.append((cc, src, obj, common_c))
        for rel in spec.get("sdk_sources", []):
            src = root / rel
            if not src.is_file():
                raise PartsError(f"missing SDK runtime source {src}")
            obj = cache_dir / f"sdk_{rel.replace('/', '_')}.o"
            rt_jobs.append((cxx, src, obj, common_cxx))
        tc_data = json.loads((root / "toolchain.json").read_text(encoding="utf-8")) if (root / "toolchain.json").is_file() else {}
        stamp = {
            "spec": hashlib.sha256(spec_path.read_bytes()).hexdigest(),
            "ext_thr": hashlib.sha256(ext_thr_path.read_bytes()).hexdigest(),
            "thr_abi": hashlib.sha256(thr_abi_path.read_bytes()).hexdigest(),
            "im_private_h": hashlib.sha256(im_private_h_rt.read_bytes()).hexdigest(),
            "rt_dir": str(rt),
            "rt_tree_sha256": bootstrap.tree_sha256(rt),
            "compiler": str(cxx),
            "cxx_sha256": _file_sha256(cxx),
            "cc_sha256": _file_sha256(cc),
            "toolchain_sha256": hashlib.sha256(json.dumps(tc_data, sort_keys=True).encode("utf-8")).hexdigest(),
        }
        for hdr in sorted(cxx_inc_dir.rglob("*")):
            if hdr.is_file():
                stamp[hdr.relative_to(root).as_posix()] = hashlib.sha256(hdr.read_bytes()).hexdigest()
        for rel in spec.get("sdk_sources", []):
            stamp[rel] = hashlib.sha256((root / rel).read_bytes()).hexdigest()
        rt_objs = _compile_cached(rt_jobs, cache_dir, stamp)

    # Subtract only externally visible (-g) definitions; file-local statics cannot satisfy other objects.
    rt_defined = _nm_symbols(nm, rt_objs, ["-g", "--defined-only"])
    rt_undef = _nm_symbols(nm, rt_objs, "-u")
    actual_ext = rt_undef - rt_defined
    missing_from_needs = sorted(actual_ext - want_syms)
    extra_in_needs = sorted(want_syms - actual_ext)
    if missing_from_needs or extra_in_needs:
        detail = []
        if missing_from_needs:
            detail.append(f"unrecorded undefined symbols: {', '.join(missing_from_needs)}")
        if extra_in_needs:
            detail.append(f"stale entries in needs.txt: {', '.join(extra_in_needs)}")
        raise PartsError(f"{needs_path}: does not match runtime objects ({'; '.join(detail)})")

    # Verify parts/cxx/libc/*.c defines every libc symbol in needs.txt with no CRT undefs.
    libc_cache = root / "build/cxx-libc-cache"
    libc_flags = ["-std=c23", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                  "-Wall", "-Wextra", "-Werror", f"-I{root / 'include'}", f"-I{libc_dir}"]
    libc_jobs = [(cc, src, libc_cache / f"{src.stem}.o", libc_flags) for src in libc_files]
    libc_stamp = {p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in sorted(libc_dir.rglob("*")) if p.is_file() and p.suffix in (".c", ".h")}
    inc_dir = root / "include/impossible"
    if inc_dir.is_dir():
        for hdr in sorted(inc_dir.rglob("*.h")):
            if hdr.is_file():
                libc_stamp[hdr.relative_to(root).as_posix()] = hashlib.sha256(hdr.read_bytes()).hexdigest()
    libc_stamp["compiler"] = str(cc)
    libc_stamp["cc_sha256"] = _file_sha256(cc)
    libc_objs = _compile_cached(libc_jobs, libc_cache, libc_stamp)
    libc_def = _nm_symbols(nm, libc_objs, ["-g", "--defined-only"])
    libc_undef = _nm_symbols(nm, libc_objs, "-u") - libc_def

    missing_providers = sorted(libc_want - libc_def)
    if missing_providers:
        raise PartsError(f"parts/cxx/libc/ does not define required symbols: {', '.join(missing_providers)}")
    bad_undefs = sorted(libc_undef - CXX_LIBC_ALLOWED_UNDEFS)
    if bad_undefs:
        raise PartsError(f"parts/cxx/libc/ has forbidden undefined symbols: {', '.join(bad_undefs)}")

    # Verify parts/cxx/{threading,tls,unwind,atexit}.c define required symbols with only Tier 0 imports
    # (allowing linker-provided __ImageBase only for unwind.o and start.c exit hooks for tls.o/atexit.o).
    thr_src = root / "parts/cxx/threading.c"
    base_thread_h = root / "include/impossible/thread.h"
    tls_src = root / "parts/cxx/tls.c"
    unw_src = root / "parts/cxx/unwind.c"
    unw_hdr = root / "parts/cxx/unwind_abi.h"
    atexit_src = root / "parts/cxx/atexit.c"
    for req_p in (thr_src, tls_src, unw_src, unw_hdr, atexit_src):
        if not req_p.is_file():
            raise PartsError(f"missing {req_p}")
    thr_want = {sym for prov, sym in entries if prov == "section-4"} | {
        "__emutls_get_address", "__cxa_thread_atexit", "__dso_handle",
        "atexit", "__cxa_atexit", "__cxa_finalize", "exit", "_Exit",
    }
    unw_want = {"im_cxx_unwind_table_info", "im_cxx_unwind_lookup"}
    thr_cache = root / "build/cxx-threading-cache"
    thr_flags = ["-std=c23", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                 "-Wall", "-Wextra", "-Werror", f"-I{root / 'include'}", f"-I{cxx_dir}"]
    thr_stamp = {
        "threading.c": hashlib.sha256(thr_src.read_bytes()).hexdigest(),
        "tls.c": hashlib.sha256(tls_src.read_bytes()).hexdigest(),
        "unwind.c": hashlib.sha256(unw_src.read_bytes()).hexdigest(),
        "unwind_abi.h": hashlib.sha256(unw_hdr.read_bytes()).hexdigest(),
        "atexit.c": hashlib.sha256(atexit_src.read_bytes()).hexdigest(),
        "threading_abi.h": hashlib.sha256(thr_abi_path.read_bytes()).hexdigest(),
        "compiler": str(cc),
        "cc_sha256": _file_sha256(cc),
    }
    if inc_dir.is_dir():
        for hdr in sorted(inc_dir.rglob("*.h")):
            if hdr.is_file():
                thr_stamp[hdr.relative_to(root).as_posix()] = hashlib.sha256(hdr.read_bytes()).hexdigest()
    thr_hooks_h = root / "src/thread_hooks.h"
    base_thread_c = root / "src/thread.c"
    for base_thr in (base_thread_h, base_thread_c, thr_hooks_h):
        if base_thr.is_file():
            thr_stamp[base_thr.relative_to(root).as_posix()] = hashlib.sha256(base_thr.read_bytes()).hexdigest()
    thr_objs = _compile_cached(
        [(cc, thr_src, thr_cache / "threading.o", thr_flags),
         (cc, tls_src, thr_cache / "tls.o", thr_flags),
         (cc, atexit_src, thr_cache / "atexit.o", thr_flags),
         (cc, unw_src, thr_cache / "unwind.o", thr_flags)],
        thr_cache, thr_stamp,
    )
    thr_tls_objs = thr_objs[:3]
    unw_objs = thr_objs[3:]
    thr_def = _nm_symbols(nm, thr_tls_objs, ["-g", "--defined-only"])
    thr_undef = _nm_symbols(nm, thr_tls_objs, "-u") - thr_def
    missing_thr = sorted(thr_want - thr_def)
    if missing_thr:
        raise PartsError(f"parts/cxx/{{threading,tls,atexit}}.c does not define required symbols: {', '.join(missing_thr)}")
    start_hooks = {
        "__im_set_tls_exit_runner", "__im_set_atexit_runner",
        "__im_run_normal_exit", "__im_exit_process",
        "__im_mark_immediate_exit", "__im_is_immediate_exit",
    }
    # The adapter reaches the system only through base's public thread interface (D07 T01 §17): no Windows import.
    thr_allowed = CXX_LIBC_ALLOWED_UNDEFS | base_thread_symbols(base_thread_h) | start_hooks
    bad_thr_undefs = sorted(thr_undef - thr_allowed)
    if bad_thr_undefs:
        raise PartsError(f"parts/cxx/{{threading,tls,atexit}}.c has forbidden undefined symbols: {', '.join(bad_thr_undefs)}")
    for obj in thr_objs[:2]:
        bad_obj_undefs = sorted(_nm_symbols(nm, [obj], "-u") - thr_allowed)
        if bad_obj_undefs:
            raise PartsError(f"{obj.name} has forbidden undefined symbols: {', '.join(bad_obj_undefs)}")
    import tiers as tiers_mod
    tiers_path = root / "abi/tiers.json"
    if tiers_path.is_file():
        try:
            tier0_k32 = tiers_mod.allowed_functions(0, tiers_path).get("kernel32.dll", set())
        except tiers_mod.TiersError as error:
            raise PartsError(str(error)) from None
    else:
        tier0_k32 = set()
    unw_def = _nm_symbols(nm, unw_objs, ["-g", "--defined-only"])
    unw_undef = _nm_symbols(nm, unw_objs, "-u") - unw_def
    missing_unw = sorted(unw_want - unw_def)
    if missing_unw:
        raise PartsError(f"parts/cxx/unwind.c does not define required symbols: {', '.join(missing_unw)}")
    bad_unw_undefs = sorted(unw_undef - (CXX_LIBC_ALLOWED_UNDEFS | {f"__imp_{fn}" for fn in tier0_k32} | {"__ImageBase"}))
    if bad_unw_undefs:
        raise PartsError(f"parts/cxx/unwind.c has forbidden undefined symbols: {', '.join(bad_unw_undefs)}")


def check_cxx_archive(root, archive_path):
    """Verify libImpossibleCxx.a contains all expected runtime objects and matches parts/cxx/needs.txt in both directions."""
    archive_path = Path(archive_path)
    if not archive_path.is_file():
        raise PartsError(f"missing C++ runtime archive {archive_path}")
    spec = json.loads((root / "parts/cxx/runtime_sources.json").read_text(encoding="utf-8"))
    expected_count = sum(len(v) for v in spec["components"].values()) + len(spec.get("sdk_sources", []))
    expected_basenames = sorted(
        [Path(rel).name + ".obj" for files in spec["components"].values() for rel in files]
        + [Path(rel).name + ".obj" for rel in spec.get("sdk_sources", [])]
    )
    cc, cxx, nm, _ = _llvm_tools_for_cxx(root)
    ar = nm.parent / ("llvm-ar.exe" if os.name == "nt" else "llvm-ar")
    res = subprocess.run([str(ar), "t", str(archive_path)], capture_output=True, text=True, timeout=60)
    if res.returncode != 0:
        raise PartsError(f"llvm-ar t failed on {archive_path}: {res.stderr}")
    members = sorted(Path(line.strip()).name for line in res.stdout.splitlines() if line.strip())
    if len(members) != expected_count or members != expected_basenames:
        raise PartsError(
            f"{archive_path}: archive members ({len(members)}) do not match runtime_sources.json ({expected_count})"
        )
    entries = parse_cxx_needs(root / "parts/cxx/needs.txt")
    want_syms = {sym for _, sym in entries}
    arch_def = _nm_symbols(nm, [archive_path], ["-g", "--defined-only"])
    arch_undef = _nm_symbols(nm, [archive_path], "-u")
    actual_ext = arch_undef - arch_def
    missing = sorted(actual_ext - want_syms)
    extra = sorted(want_syms - actual_ext)
    if missing or extra:
        detail = []
        if missing:
            detail.append(f"unrecorded undefined symbols: {', '.join(missing)}")
        if extra:
            detail.append(f"stale entries in needs.txt: {', '.join(extra)}")
        raise PartsError(f"{archive_path}: external symbols do not match parts/cxx/needs.txt ({'; '.join(detail)})")
    return archive_path.stat().st_size, len(members)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", nargs="?", type=Path, default=ROOT / "parts.json", help="path to parts.json")
    parser.add_argument("--cxx-objects", type=Path, help="override directory of compiled C++ runtime objects for needs.txt check")
    args = parser.parse_args(argv)
    try:
        parts = check_parts(args.manifest)
        check_cxx_needs(args.manifest.resolve().parent, cxx_objects_dir=args.cxx_objects)
    except PartsError as err:
        print(f"error: {err}", file=sys.stderr)
        return 1
    print(f"parts: {len(parts)} parts ok ({', '.join(sorted(parts))})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
