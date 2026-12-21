#!/usr/bin/env python3
"""Validate and query ui/sources.json for CMake and portable OS build tests."""
import argparse
import json
import os
import stat
import sys
from pathlib import Path

ALLOWED_KEYS = ("portable", "optional")


class UiSourcesError(ValueError):
    """Raised when ui/sources.json or the ui/ source tree violates the manifest contract."""


def _check_regular_inside(ui_root_real: Path, path: Path, label: str) -> Path:
    try:
        lst = os.lstat(path)
    except OSError as exc:
        raise UiSourcesError(f"{label}: cannot stat {path}: {exc}") from exc
    if stat.S_ISLNK(lst.st_mode):
        try:
            resolved = path.resolve(strict=True)
        except OSError as exc:
            raise UiSourcesError(f"{label}: broken symlink {path}: {exc}") from exc
        try:
            resolved.relative_to(ui_root_real)
        except ValueError as exc:
            raise UiSourcesError(f"{label}: symlink escapes ui/: {path} -> {resolved}") from exc
        try:
            st = os.stat(resolved)
        except OSError as exc:
            raise UiSourcesError(f"{label}: cannot stat symlink target {resolved}: {exc}") from exc
        if not stat.S_ISREG(st.st_mode):
            raise UiSourcesError(f"{label}: non-regular file target: {path}")
        return resolved
    if not stat.S_ISREG(lst.st_mode):
        raise UiSourcesError(f"{label}: non-regular file (FIFO/device/directory): {path}")
    resolved = path.resolve(strict=True)
    try:
        resolved.relative_to(ui_root_real)
    except ValueError as exc:
        raise UiSourcesError(f"{label}: path escapes ui/: {path} -> {resolved}") from exc
    return resolved


def _validate_rel_entry(entry: object, group: str) -> str:
    if not isinstance(entry, str) or not entry:
        raise UiSourcesError(f"ui/sources.json[{group}]: entry must be a non-empty string, got {entry!r}")
    if "\\" in entry:
        raise UiSourcesError(f"ui/sources.json[{group}]: backslashes are forbidden in {entry!r}")
    if entry.startswith("/") or (len(entry) >= 2 and entry[1] == ":"):
        raise UiSourcesError(f"ui/sources.json[{group}]: absolute path forbidden: {entry!r}")
    parts = entry.split("/")
    if any(p in ("", ".", "..") for p in parts):
        raise UiSourcesError(f"ui/sources.json[{group}]: invalid path segment in {entry!r}")
    if not entry.endswith(".c"):
        raise UiSourcesError(f"ui/sources.json[{group}]: entry must end with .c: {entry!r}")
    return entry


def _scan_ui_c_files(ui_dir: Path, ui_root_real: Path) -> set[str]:
    found: set[str] = set()
    stack: list[tuple[Path, str]] = [(ui_dir, "")]
    while stack:
        cur, rel_prefix = stack.pop()
        try:
            entries = sorted(os.scandir(cur), key=lambda e: e.name)
        except OSError as exc:
            raise UiSourcesError(f"cannot read directory {cur}: {exc}") from exc
        for ent in entries:
            rel = f"{rel_prefix}{ent.name}" if not rel_prefix else f"{rel_prefix}/{ent.name}"
            full = Path(ent.path)
            try:
                lst = os.lstat(full)
            except OSError as exc:
                raise UiSourcesError(f"cannot stat {full}: {exc}") from exc
            if stat.S_ISLNK(lst.st_mode):
                try:
                    resolved = full.resolve(strict=True)
                    resolved.relative_to(ui_root_real)
                except (OSError, ValueError) as exc:
                    raise UiSourcesError(f"escaping or broken symlink under ui/: {rel}") from exc
                st = os.stat(resolved)
                if stat.S_ISDIR(st.st_mode):
                    raise UiSourcesError(f"directory symlink under ui/ is forbidden: {rel}")
                if ent.name.endswith(".c"):
                    if not stat.S_ISREG(st.st_mode):
                        raise UiSourcesError(f"non-regular .c symlink target under ui/: {rel}")
                    found.add(rel)
            elif stat.S_ISDIR(lst.st_mode):
                stack.append((full, rel))
            elif ent.name.endswith(".c"):
                if not stat.S_ISREG(lst.st_mode):
                    raise UiSourcesError(f"non-regular .c file under ui/: {rel}")
                found.add(rel)
    return found


def load_ui_sources(ui_dir: Path, parts_path: Path | None = None) -> dict[str, list[str]]:
    """Validate ui/sources.json under ui_dir and return {'portable': [...], 'optional': [...]}."""
    ui_dir = Path(ui_dir)
    if not ui_dir.is_dir():
        raise UiSourcesError(f"ui directory does not exist: {ui_dir}")
    ui_root_real = ui_dir.resolve(strict=True)
    manifest_path = ui_dir / "sources.json"
    _check_regular_inside(ui_root_real, manifest_path, "ui/sources.json")
    try:
        raw_text = manifest_path.read_text(encoding="utf-8")
    except OSError as exc:
        raise UiSourcesError(f"ui/sources.json: cannot read: {exc}") from exc
    def _no_dup_pairs(pairs: list[tuple[str, object]]) -> dict[str, object]:
        obj: dict[str, object] = {}
        for k, v in pairs:
            if k in obj:
                raise UiSourcesError(f"ui/sources.json: duplicate JSON key {k!r}")
            obj[k] = v
        return obj

    try:
        data = json.loads(raw_text, object_pairs_hook=_no_dup_pairs)
    except json.JSONDecodeError as exc:
        raise UiSourcesError(f"ui/sources.json: malformed JSON: {exc}") from exc
    if not isinstance(data, dict):
        raise UiSourcesError("ui/sources.json: root must be a JSON object")
    unknown = set(data.keys()) - set(ALLOWED_KEYS)
    missing_keys = set(ALLOWED_KEYS) - set(data.keys())
    if unknown:
        raise UiSourcesError(f"ui/sources.json: invalid classification key(s): {sorted(unknown)}")
    if missing_keys:
        raise UiSourcesError(f"ui/sources.json: missing required key(s): {sorted(missing_keys)}")

    result: dict[str, list[str]] = {"portable": [], "optional": []}
    seen: dict[str, str] = {}
    for group in ALLOWED_KEYS:
        items = data[group]
        if not isinstance(items, list):
            raise UiSourcesError(f"ui/sources.json[{group}]: must be a JSON array")
        for item in items:
            rel = _validate_rel_entry(item, group)
            if rel in seen:
                raise UiSourcesError(
                    f"ui/sources.json: duplicate entry {rel!r} (already in {seen[rel]!r})"
                )
            seen[rel] = group
            # Verify no intermediate directory component is a symlink escaping ui/.
            cur = ui_dir
            for seg in rel.split("/")[:-1]:
                cur = cur / seg
                try:
                    lst = os.lstat(cur)
                except OSError as exc:
                    raise UiSourcesError(f"ui/sources.json[{group}]: missing directory for {rel}: {exc}") from exc
                if stat.S_ISLNK(lst.st_mode):
                    raise UiSourcesError(f"ui/sources.json[{group}]: symlink directory forbidden in {rel}")
                if not stat.S_ISDIR(lst.st_mode):
                    raise UiSourcesError(f"ui/sources.json[{group}]: non-directory parent in {rel}")
            _check_regular_inside(ui_root_real, ui_dir / rel, f"ui/sources.json[{group}]: {rel}")
            result[group].append(rel)

    disk_c = _scan_ui_c_files(ui_dir, ui_root_real)
    unlisted = sorted(disk_c - set(seen.keys()))
    if unlisted:
        raise UiSourcesError(f"ui/sources.json: unnamed .c file(s) under ui/: {', '.join(unlisted)}")

    if parts_path is not None:
        parts_data = json.loads(Path(parts_path).read_text(encoding="utf-8"))
        ui_parts = [p for p in parts_data.get("parts", []) if p.get("name") == "ui"]
        if len(ui_parts) != 1:
            raise UiSourcesError("parts.json: expected exactly one 'ui' part")
        ui_part = ui_parts[0]
        parts_portable = set(ui_part.get("sources", []))
        parts_optional = set(ui_part.get("optional", []))
        manifest_portable = {f"ui/{p}" for p in result["portable"]}
        manifest_optional = {f"ui/{p}" for p in result["optional"]}
        if parts_portable != manifest_portable:
            only_m = sorted(manifest_portable - parts_portable)
            only_p = sorted(parts_portable - manifest_portable)
            raise UiSourcesError(
                f"ui/sources.json portable mismatch with parts.json: "
                f"only_in_manifest={only_m}, only_in_parts={only_p}"
            )
        if parts_optional != manifest_optional:
            only_m = sorted(manifest_optional - parts_optional)
            only_p = sorted(parts_optional - manifest_optional)
            raise UiSourcesError(
                f"ui/sources.json optional mismatch with parts.json: "
                f"only_in_manifest={only_m}, only_in_parts={only_p}"
            )

    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ui-dir", type=Path, required=True)
    parser.add_argument("--parts", type=Path, default=None)
    parser.add_argument("--group", choices=["portable", "optional"], default="portable")
    parser.add_argument("--cmake", action="store_true", help="Print semicolon-separated absolute paths for CMake")
    args = parser.parse_args()
    try:
        data = load_ui_sources(args.ui_dir, args.parts)
    except UiSourcesError as exc:
        print(f"ui_sources: {exc}", file=sys.stderr)
        return 1
    entries = data[args.group]
    if args.cmake:
        ui_abs = args.ui_dir.resolve()
        sys.stdout.write(";".join((ui_abs / rel).as_posix() for rel in entries))
    else:
        for rel in entries:
            print(rel)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
