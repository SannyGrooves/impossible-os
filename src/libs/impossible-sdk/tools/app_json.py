#!/usr/bin/env python3
"""Validate app.json manifests for Impossible SDK programs. Stdlib only.

Usage:
    python3 tools/app_json.py <path/to/app.json>
    python3 tools/app_json.py --all <folder>
"""
import argparse
import json
import ntpath
import os
import re
import stat
import sys
import unicodedata
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import tiers as tiers_mod

PACKAGE_NAME_RE = re.compile(r"^[A-Z][A-Za-z0-9]{1,39}$")
PROGRAM_NAME_RE = re.compile(r"^[A-Za-z](?:[A-Za-z0-9]|-(?=[A-Za-z0-9])){1,39}$")
SEMVER_RE = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$")
EXT_RE = re.compile(r"^\.[a-z0-9](?:[a-z0-9._-]{0,30}[a-z0-9])?$")
NEED_ID_RE = re.compile(r"^[a-z0-9]+(?:-[a-z0-9]+)+$")
EXE_CHAR_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}\.exe$")
ICON_EXTS = (".ico", ".png", ".bmp")
WIN_RESERVED = frozenset({
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{i}" for i in range(1, 10)),
    *(f"LPT{i}" for i in range(1, 10)),
    "COM\u00b9", "COM\u00b2", "COM\u00b3",
    "LPT\u00b9", "LPT\u00b2", "LPT\u00b3",
})
WIN_FORBIDDEN_CHARS = set('<>:"|?*\\/')

_SINGLE_TOP_KEYS = frozenset({"name", "label", "version", "tier", "opens", "needs", "entry", "icon", "publisher"})
_MULTI_TOP_KEYS = frozenset({"name", "label", "version", "programs", "opens", "needs", "icon", "publisher"})
_PROGRAM_KEYS = frozenset({"name", "entry", "tier", "label", "opens", "icon"})
_OPEN_OBJ_KEYS = frozenset({"ext", "label", "icon"})
_NEED_KEYS = frozenset({"id", "what", "fallback"})


def _safe_text(value):
    """Render any string (including unpaired surrogates from escaped JSON keys) safely for UTF-8 output."""
    return str(value).encode("utf-8", errors="backslashreplace").decode("utf-8")


class AppJsonError(ValueError):
    """Raised when an app.json file cannot be read, parsed, or fails validation."""

    def __init__(self, source, faults):
        self.source = _safe_text(source)
        self.faults = [(_safe_text(field), _safe_text(msg)) for field, msg in faults]
        lines = [f"{self.source}: {field}: {msg}" for field, msg in self.faults]
        super().__init__("\n".join(lines))


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _has_control(text):
    return any((not ch.isprintable()) or unicodedata.category(ch).startswith("C") for ch in text)


def _check_clean_text(value, field, min_len, max_len, *, forbid_chars=""):
    if not isinstance(value, str):
        return [(field, "must be a string")]
    try:
        value.encode("utf-8", errors="strict")
    except UnicodeEncodeError:
        return [(field, "must be valid UTF-8 text without unpaired surrogates")]
    if _has_control(value):
        return [(field, "must not contain control or non-printable characters")]
    if value != value.strip():
        return [(field, "must not have leading or trailing whitespace")]
    if len(value) < min_len or len(value) > max_len:
        return [(field, f"must be {min_len} to {max_len} characters (got {len(value)})")]
    for ch in forbid_chars:
        if ch in value:
            return [(field, f"must not contain {ch!r}")]
    return []


def _is_win_reserved(part):
    stem = part.split(".", 1)[0].upper()
    if stem in WIN_RESERVED:
        return True
    isreserved = getattr(ntpath, "isreserved", None)
    return bool(isreserved(part)) if isreserved is not None else False


def _check_windows_component(part, field):
    if not part or part in (".", ".."):
        return [(field, f"invalid path component {part!r}")]
    try:
        part.encode("utf-8", errors="strict")
    except UnicodeEncodeError:
        return [(field, "must be valid UTF-8 without unpaired surrogates")]
    if _has_control(part) or any(ch in WIN_FORBIDDEN_CHARS for ch in part):
        return [(field, f"contains forbidden Windows filename character in {part!r}")]
    if part.endswith(".") or part.endswith(" "):
        return [(field, f"must not end with a dot or space ({part!r})")]
    if _is_win_reserved(part):
        return [(field, f"uses Windows reserved device name in {part!r}")]
    return []


def _check_entry_name(value, field):
    if not isinstance(value, str):
        return [(field, "must be a string")]
    if "/" in value or "\\" in value or ":" in value:
        return [(field, "must be a single filename without directory separators or colons")]
    comp_faults = _check_windows_component(value, field)
    if comp_faults:
        return comp_faults
    if not EXE_CHAR_RE.fullmatch(value):
        return [(field, f"must be a valid .exe filename (got {value!r})")]
    return []


def _check_icon_path(value, field):
    if not isinstance(value, str):
        return [(field, "must be a string")]
    if not value:
        return [(field, "must not be empty")]
    if "\\" in value or ":" in value or value.startswith("/"):
        return [(field, "must be a forward-slash relative path without drive letters or backslashes")]
    if _has_control(value):
        return [(field, "must not contain control characters")]
    parts = value.split("/")
    for part in parts:
        comp_faults = _check_windows_component(part, field)
        if comp_faults:
            return comp_faults
    if not value.endswith(ICON_EXTS):
        return [(field, f"must end with one of {', '.join(ICON_EXTS)}")]
    return []


def _check_opens_list(raw, field, seen_exts):
    faults = []
    if not isinstance(raw, list):
        return [(field, "must be an array")]
    for idx, item in enumerate(raw):
        item_field = f"{field}[{idx}]"
        if isinstance(item, str):
            ext = item
            if not EXT_RE.fullmatch(ext) or ".." in ext:
                faults.append((item_field, f"invalid file extension {ext!r}"))
                continue
        elif isinstance(item, dict):
            unknown = sorted(set(item) - _OPEN_OBJ_KEYS)
            if unknown:
                faults.append((item_field, f"unknown keys: {', '.join(unknown)}"))
            ext = item.get("ext")
            if not isinstance(ext, str) or not EXT_RE.fullmatch(ext) or ".." in ext:
                faults.append((f"{item_field}.ext", f"invalid file extension {ext!r}"))
                ext = None
            if "label" in item:
                faults.extend(_check_clean_text(item["label"], f"{item_field}.label", 1, 80))
            if "icon" in item:
                faults.extend(_check_icon_path(item["icon"], f"{item_field}.icon"))
        else:
            faults.append((item_field, "must be an extension string or an object"))
            continue
        if ext is not None:
            key = ext.lower()
            if key in seen_exts:
                faults.append((item_field, f"duplicate file extension {ext!r} (already claimed by {seen_exts[key]})"))
            else:
                seen_exts[key] = item_field
    return faults


def _check_needs_list(raw, field, *, package_prefix=None):
    faults = []
    if not isinstance(raw, list):
        return [(field, "must be an array")]
    seen_ids = set()
    for idx, item in enumerate(raw):
        item_field = f"{field}[{idx}]"
        if not isinstance(item, dict):
            faults.append((item_field, "must be an object"))
            continue
        unknown = sorted(set(item) - _NEED_KEYS)
        if unknown:
            faults.append((item_field, f"unknown keys: {', '.join(unknown)}"))
        nid = item.get("id")
        if not isinstance(nid, str) or not (4 <= len(nid) <= 120) or not NEED_ID_RE.fullmatch(nid):
            faults.append((f"{item_field}.id", f"must be 4 to 120 lowercase letters, digits and single dashes with at least one dash (got {nid!r})"))
        elif package_prefix and not nid.startswith(package_prefix):
            faults.append((f"{item_field}.id", f"must start with package prefix {package_prefix!r} (got {nid!r})"))
        elif nid in seen_ids:
            faults.append((f"{item_field}.id", f"duplicate need id {nid!r}"))
        else:
            seen_ids.add(nid)
        if "what" not in item:
            faults.append((f"{item_field}.what", "missing required field"))
        else:
            faults.extend(_check_clean_text(item["what"], f"{item_field}.what", 4, 120, forbid_chars="|`"))
        if "fallback" in item:
            faults.extend(_check_clean_text(item["fallback"], f"{item_field}.fallback", 4, 200, forbid_chars="|`"))
    return faults


def _resolve_tiers(tiers=None, tiers_path=tiers_mod.DEFAULT_PATH):
    if tiers is not None:
        return sorted(tiers)
    return tiers_mod.tier_numbers(tiers_path)


def validate_data(data, tiers=None, tiers_path=tiers_mod.DEFAULT_PATH):
    """Validate an already-parsed app.json dict and return a list of (field, message) faults."""
    valid_tiers = _resolve_tiers(tiers, tiers_path)
    if not isinstance(data, dict):
        return [("$", "root must be a JSON object")]

    faults = []
    is_multi = "programs" in data
    allowed_top = _MULTI_TOP_KEYS if is_multi else _SINGLE_TOP_KEYS
    unknown_top = sorted(set(data) - allowed_top)
    if unknown_top:
        for key in unknown_top:
            if is_multi and key in ("tier", "entry"):
                faults.append((key, "not allowed at top level when 'programs' is present"))
            else:
                faults.append((key, "unknown top-level key"))

    # Package name
    pkg_name = data.get("name")
    if "name" not in data:
        faults.append(("name", "missing required field"))
    elif not isinstance(pkg_name, str) or not PACKAGE_NAME_RE.fullmatch(pkg_name):
        faults.append(("name", f"must match ^[A-Z][A-Za-z0-9]{{1,39}}$ (got {pkg_name!r})"))

    # Label
    if "label" not in data:
        faults.append(("label", "missing required field"))
    else:
        faults.extend(_check_clean_text(data["label"], "label", 1, 80))

    # Version
    version = data.get("version")
    if "version" not in data:
        faults.append(("version", "missing required field"))
    elif not isinstance(version, str) or not SEMVER_RE.fullmatch(version):
        faults.append(("version", f"must be strict major.minor.patch semver (got {version!r})"))

    # Optional package-level icon and publisher
    if "icon" in data:
        faults.extend(_check_icon_path(data["icon"], "icon"))
    if "publisher" in data:
        faults.extend(_check_clean_text(data["publisher"], "publisher", 1, 120))

    # Needs
    pkg_prefix = f"{pkg_name.lower()}-" if isinstance(pkg_name, str) and PACKAGE_NAME_RE.fullmatch(pkg_name) else None
    if "needs" not in data:
        faults.append(("needs", "missing required field"))
    else:
        faults.extend(_check_needs_list(data["needs"], "needs", package_prefix=pkg_prefix))

    seen_exts = {}
    if not is_multi:
        # Single-program form
        if "tier" not in data:
            faults.append(("tier", "missing required field"))
        elif not _is_int(data["tier"]) or data["tier"] not in valid_tiers:
            faults.append(("tier", f"must be one of {', '.join(map(str, valid_tiers))} (got {data['tier']!r})"))

        if "entry" in data:
            faults.extend(_check_entry_name(data["entry"], "entry"))
        elif isinstance(pkg_name, str) and PACKAGE_NAME_RE.fullmatch(pkg_name):
            faults.extend(_check_entry_name(f"{pkg_name}.exe", "name"))

        if "opens" not in data:
            faults.append(("opens", "missing required field"))
        else:
            faults.extend(_check_opens_list(data["opens"], "opens", seen_exts))
    else:
        # Multi-program form
        if "opens" in data:
            if not isinstance(data["opens"], list) or len(data["opens"]) != 0:
                faults.append(("opens", "must be empty or omitted at top level when 'programs' is present; declare 'opens' on each program"))

        raw_programs = data["programs"]
        if not isinstance(raw_programs, list) or not raw_programs:
            faults.append(("programs", "must be a non-empty array"))
        else:
            seen_names = set()
            seen_entries = set()
            for idx, prog in enumerate(raw_programs):
                p_field = f"programs[{idx}]"
                if not isinstance(prog, dict):
                    faults.append((p_field, "must be an object"))
                    continue
                unknown_p = sorted(set(prog) - _PROGRAM_KEYS)
                if unknown_p:
                    faults.append((p_field, f"unknown keys: {', '.join(unknown_p)}"))
                pname = prog.get("name")
                if "name" not in prog:
                    faults.append((f"{p_field}.name", "missing required field"))
                elif not isinstance(pname, str) or not PROGRAM_NAME_RE.fullmatch(pname):
                    faults.append((f"{p_field}.name", f"invalid program name {pname!r}"))
                elif pname.lower() in seen_names:
                    faults.append((f"{p_field}.name", f"duplicate program name {pname!r}"))
                else:
                    seen_names.add(pname.lower())

                pentry = prog.get("entry")
                if "entry" not in prog:
                    faults.append((f"{p_field}.entry", "missing required field"))
                else:
                    entry_faults = _check_entry_name(pentry, f"{p_field}.entry")
                    if entry_faults:
                        faults.extend(entry_faults)
                    elif pentry.lower() in seen_entries:
                        faults.append((f"{p_field}.entry", f"duplicate entry executable {pentry!r}"))
                    else:
                        seen_entries.add(pentry.lower())

                if "tier" not in prog:
                    faults.append((f"{p_field}.tier", "missing required field"))
                elif not _is_int(prog["tier"]) or prog["tier"] not in valid_tiers:
                    faults.append((f"{p_field}.tier", f"must be one of {', '.join(map(str, valid_tiers))} (got {prog['tier']!r})"))

                if "label" in prog:
                    faults.extend(_check_clean_text(prog["label"], f"{p_field}.label", 1, 80))
                if "icon" in prog:
                    faults.extend(_check_icon_path(prog["icon"], f"{p_field}.icon"))
                if "opens" in prog:
                    faults.extend(_check_opens_list(prog["opens"], f"{p_field}.opens", seen_exts))

    return faults


def _parse_json_no_dups(text):
    dups = []

    def hook(pairs):
        out = {}
        for key, value in pairs:
            if key in out:
                dups.append(key)
            out[key] = value
        return out

    data = json.loads(text, object_pairs_hook=hook)
    if dups:
        return None, [("$", f"duplicate JSON key {key!r}") for key in dups]
    return data, []


def validate_bytes(raw_bytes, tiers=None, tiers_path=tiers_mod.DEFAULT_PATH):
    """Decode UTF-8, parse JSON without duplicate keys, and validate. Returns (data_or_None, faults)."""
    try:
        text = raw_bytes.decode("utf-8")
    except UnicodeDecodeError as err:
        return None, [("$", f"not valid UTF-8 ({err})")]
    try:
        data, dup_faults = _parse_json_no_dups(text)
    except ValueError as err:
        return None, [("$", f"invalid JSON ({err})")]
    if dup_faults:
        return None, dup_faults
    faults = validate_data(data, tiers=tiers, tiers_path=tiers_path)
    return (data if not faults else None), faults


def validate_file(path, tiers=None, tiers_path=tiers_mod.DEFAULT_PATH):
    """Read and validate one app.json file. Returns (data_or_None, faults)."""
    p = Path(path)
    try:
        raw = p.read_bytes()
    except OSError as err:
        return None, [("$", f"cannot read file ({err})")]
    return validate_bytes(raw, tiers=tiers, tiers_path=tiers_path)


def load_file(path, tiers=None, tiers_path=tiers_mod.DEFAULT_PATH):
    """Load and validate one app.json file, raising AppJsonError on any fault."""
    data, faults = validate_file(path, tiers=tiers, tiers_path=tiers_path)
    if faults:
        raise AppJsonError(path, faults)
    return data


def program_entries(manifest):
    """Return a normalized list of {name, entry, tier, label, opens, icon} dicts from a valid manifest."""
    if "programs" in manifest:
        out = []
        for prog in manifest["programs"]:
            entry = {
                "name": prog["name"],
                "entry": prog["entry"],
                "tier": prog["tier"],
                "label": prog.get("label", manifest["label"]),
                "opens": list(prog.get("opens", ())),
            }
            if "icon" in prog:
                entry["icon"] = prog["icon"]
            elif "icon" in manifest:
                entry["icon"] = manifest["icon"]
            out.append(entry)
        return out
    entry = {
        "name": manifest["name"],
        "entry": manifest.get("entry", f"{manifest['name']}.exe"),
        "tier": manifest["tier"],
        "label": manifest["label"],
        "opens": list(manifest["opens"]),
    }
    if "icon" in manifest:
        entry["icon"] = manifest["icon"]
    return [entry]


def file_associations(manifest):
    """Return normalized file associations, each with its owning program name and entry executable."""
    out = []
    for prog in program_entries(manifest):
        for item in prog["opens"]:
            if isinstance(item, str):
                rec = {"ext": item, "owner": prog["entry"], "program": prog["name"]}
            else:
                rec = {"ext": item["ext"], "owner": prog["entry"], "program": prog["name"]}
                if "label" in item:
                    rec["label"] = item["label"]
                if "icon" in item:
                    rec["icon"] = item["icon"]
            out.append(rec)
    return out


def discover_manifests(folder):
    """Find <folder>/app.json (if present) and immediate <folder>/*/app.json files in sorted order.

    Returns (manifests, discovery_faults) so inaccessible subdirectories are reported without aborting
    readable siblings. Raises AppJsonError only when folder itself is not an accessible directory.
    """
    root = Path(folder)
    try:
        if not root.is_dir():
            raise AppJsonError(root, [("$", "not a directory")])
        children = sorted(root.iterdir(), key=lambda p: p.name)
    except OSError as err:
        raise AppJsonError(root, [("$", f"cannot inspect directory ({err})")]) from None
    found = []
    discovery_faults = []
    direct = root / "app.json"
    try:
        os.lstat(direct)
        found.append(direct)
    except FileNotFoundError:
        pass
    except OSError as err:
        discovery_faults.append((direct, "$", f"cannot inspect file ({err})"))
    for child in children:
        try:
            st = os.stat(child)
            if not stat.S_ISDIR(st.st_mode):
                continue
            cand = child / "app.json"
            try:
                os.lstat(cand)
                found.append(cand)
            except FileNotFoundError:
                pass
        except OSError as err:
            discovery_faults.append((child, "$", f"cannot inspect directory ({err})"))
    return found, discovery_faults


def check_folder(folder, tiers=None, tiers_path=tiers_mod.DEFAULT_PATH):
    """Validate every immediate app.json under folder. Returns (files_checked, [(path, field, msg), ...])."""
    manifests, discovery_faults = discover_manifests(folder)
    all_faults = list(discovery_faults)
    for path in manifests:
        _, faults = validate_file(path, tiers=tiers, tiers_path=tiers_path)
        for field, msg in faults:
            all_faults.append((path, field, msg))
    return len(manifests), all_faults


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("target", type=Path, help="path to app.json, or a folder when --all is given")
    parser.add_argument("--all", action="store_true", help="report on every immediate program folder under target")
    parser.add_argument("--tiers", type=Path, default=tiers_mod.DEFAULT_PATH, help="path to abi/tiers.json")
    args = parser.parse_args(argv)
    try:
        valid_tiers = tiers_mod.tier_numbers(args.tiers)
    except tiers_mod.TiersError as err:
        print(f"error: {err}", file=sys.stderr)
        return 1

    if args.all:
        try:
            count, all_faults = check_folder(args.target, tiers=valid_tiers)
        except AppJsonError as err:
            print(str(err), file=sys.stderr)
            return 1
        for path, field, msg in all_faults:
            print(f"{_safe_text(path)}: {_safe_text(field)}: {_safe_text(msg)}")
        print(f"checked {count} files, {len(all_faults)} faults")
        return 1 if all_faults else 0

    _, faults = validate_file(args.target, tiers=valid_tiers)
    for field, msg in faults:
        print(f"{_safe_text(args.target)}: {_safe_text(field)}: {_safe_text(msg)}")
    return 1 if faults else 0


if __name__ == "__main__":
    raise SystemExit(main())
