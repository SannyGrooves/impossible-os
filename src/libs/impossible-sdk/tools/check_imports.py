#!/usr/bin/env python3
"""Fail when a program needs more of Windows than its tier allows. Stdlib only."""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import tiers as tiers_mod

TIERS = Path(__file__).resolve().parents[1] / "abi" / "tiers.json"
PARTS = Path(__file__).resolve().parents[1] / "parts.json"
IMPORT, TLS, BOUND_IMPORT, DELAY_IMPORT = 1, 9, 11, 13
ORDINAL, BOUND, NOTHING = "imported by ordinal", "has bound imports", "is loaded for nothing"
TEST_BUILD_SECTION = ".imtest"
TEST_BUILD_REASON = "marked as a test-only build (.imtest section)"


def allowed(tier, tiers_path=None):
    return tiers_mod.allowed_functions(tier, TIERS if tiers_path is None else tiers_path)


def _pe_header_layout(data):
    """Validate the PE64 header and return (pe, optional, count, opt_size)."""
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError("not a PE program")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if pe + 24 > len(data) or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a PE program")
    machine, count = struct.unpack_from("<HH", data, pe + 4)
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    if optional + max(opt_size, 2) > len(data):
        raise ValueError("not a PE program")
    if machine != 0x8664 or struct.unpack_from("<H", data, optional)[0] != 0x20B:
        raise ValueError("not a 64-bit x86 program")
    if optional + opt_size + 40 * count > len(data):
        raise ValueError("the file is shorter than its sections")
    return pe, optional, count, opt_size


def pe_section_names(data):
    """Read PE64 section names directly from section headers without mapping the image."""
    _, optional, count, opt_size = _pe_header_layout(data)
    base = optional + opt_size
    return [
        data[base + 40 * i:base + 40 * i + 8].split(b"\0", 1)[0].decode("ascii", errors="replace")
        for i in range(count)
    ]


def pe_section_names_from_file(path):
    """Read PE64 section names from disk using bounded header I/O (returns None for non-PE files)."""
    with open(path, "rb") as handle:
        dos = handle.read(0x40)
        if len(dos) < 0x40 or dos[:2] != b"MZ":
            return None
        pe = struct.unpack_from("<I", dos, 0x3C)[0]
        handle.seek(pe)
        coff = handle.read(24)
        if len(coff) < 24 or coff[:4] != b"PE\0\0":
            return None
        machine, count = struct.unpack_from("<HH", coff, 4)
        opt_size = struct.unpack_from("<H", coff, 20)[0]
        if machine != 0x8664 or opt_size < 2:
            return None
        magic_bytes = handle.read(2)
        if len(magic_bytes) < 2 or struct.unpack_from("<H", magic_bytes, 0)[0] != 0x20B:
            return None
        handle.seek(pe + 24 + opt_size)
        table = handle.read(40 * count)
        if len(table) < 40 * count:
            return None
        return [
            table[40 * i:40 * i + 8].split(b"\0", 1)[0].decode("ascii", errors="replace")
            for i in range(count)
        ]


class Image:
    """The program laid out in memory as the loader maps it, so every address is read the way Windows reads it."""

    def __init__(self, data):
        _, optional, count, size = _pe_header_layout(data)
        image_size, headers = struct.unpack_from("<II", data, optional + 56)
        entries = struct.unpack_from("<I", data, optional + 108)[0]
        self.directory = [struct.unpack_from("<II", data, optional + 112 + 8 * i) for i in range(entries)]
        self.memory = bytearray(image_size)
        self.sections = pe_section_names(data)
        self.place(0, data[:headers])
        for i in range(count):
            sec_off = optional + size + 40 * i
            virtual_size, address, raw_size, raw = struct.unpack_from("<IIII", data, sec_off + 8)
            if raw_size and raw + raw_size > len(data):
                raise ValueError("the file is shorter than its sections")
            pages = (virtual_size or raw_size) + 0xFFF & ~0xFFF
            self.place(address, data[raw:raw + min(raw_size, pages)])

    def place(self, address, part):
        if address + len(part) > len(self.memory):
            raise ValueError("a section lies outside the image")
        self.memory[address:address + len(part)] = part

    def text(self, rva):
        return self.memory[rva:self.memory.index(b"\0", rva)].decode("ascii")

    def rva(self, index):
        return self.directory[index][0] if index < len(self.directory) else 0

    def imports(self):
        """Yield (dll, name) pairs; the name is ORDINAL, BOUND or NOTHING when it is not a plain import by name."""
        table = self.rva(IMPORT)
        while table:
            lookup, bound, _, name, address = struct.unpack_from("<IIIII", self.memory, table)
            if not name:
                return
            dll = self.text(name).lower()
            if bound:
                yield dll, BOUND
            entry = lookup or address
            if not struct.unpack_from("<Q", self.memory, entry)[0]:
                yield dll, NOTHING  # Windows loads it all the same
            while True:
                value = struct.unpack_from("<Q", self.memory, entry)[0]
                if not value:
                    break
                yield dll, ORDINAL if value >> 63 else self.text(value + 2)
                entry += 8
            table += 20


def is_test_build(data):
    return TEST_BUILD_SECTION in pe_section_names(data)


def test_build_reason(data):
    return TEST_BUILD_REASON if is_test_build(data) else None


def test_build_reason_from_file(path):
    sections = pe_section_names_from_file(path)
    if sections is None:
        return None
    return TEST_BUILD_REASON if TEST_BUILD_SECTION in sections else None


def _structural_problems(image, *, allow_test_build=False):
    found = []
    imports = []
    for dll, name in image.imports():
        if name in (ORDINAL, BOUND, NOTHING):
            found.append(f"{dll}: {name}")
        else:
            imports.append((dll, name))
    if image.rva(BOUND_IMPORT):
        found.append("has bound imports")
    if image.rva(DELAY_IMPORT):
        found.append("uses delay-loaded DLLs")
    if image.rva(TLS):
        found.append("uses thread-local storage")
    if not allow_test_build and TEST_BUILD_SECTION in image.sections:
        found.append(TEST_BUILD_REASON)
    return found, imports


def read_target_parts_info(parts_file, target_name):
    """Read (linked_parts, is_link_verified) for target_name from a CMake-generated targets.txt record."""
    p = Path(parts_file)
    try:
        text = p.read_text(encoding="utf-8")
    except OSError as err:
        raise ValueError(f"{p}: cannot read target parts record ({err})") from None
    normalized = text.replace("\r\n", "\n")
    if not normalized.endswith("\n"):
        raise ValueError(f"{p}: truncated target parts record (missing trailing newline)")
    lines = normalized.split("\n")[:-1]
    if len(lines) < 3 or lines[0] != "# im-parts-v1" or lines[-1] != "# end":
        raise ValueError(f"{p}: incomplete or malformed target parts record (missing header/end sentinel)")
    if not lines[1].startswith("# verified:"):
        raise ValueError(f"{p}: missing # verified: metadata line; rerun CMake to regenerate target parts record")
    verified_targets = {item for item in lines[1][len("# verified:"):].split(";") if item}
    found = None
    for lineno, raw in enumerate(lines[2:-1], 3):
        if not raw.strip():
            continue
        if "=" not in raw:
            raise ValueError(f"{p}:{lineno}: malformed target parts entry")
        name, val = raw.split("=", 1)
        if not name:
            raise ValueError(f"{p}:{lineno}: empty target name in parts record")
        if name == target_name:
            if found is not None:
                raise ValueError(f"{p}:{lineno}: duplicate target {target_name!r} in parts record")
            found = [item for item in val.split(";") if item]
    if found is None:
        raise ValueError(f"{p}: target {target_name!r} is missing from parts record")
    return found, (target_name in verified_targets)


def read_target_parts(parts_file, target_name):
    """Read evaluated linked part names for target_name from a CMake-generated targets.txt record."""
    parts, _ = read_target_parts_info(parts_file, target_name)
    return parts


def read_link_receipt_parts(objects_dir, build_dir, exe_path, exe_bytes, *, required=False):
    """Read SDK part names recorded in link_check's SHA-256-bound verification receipt for exe_path."""
    bdir = Path(build_dir).resolve()
    epath = Path(exe_path).resolve()
    try:
        real_rel = epath.relative_to(bdir).as_posix()
    except ValueError:
        if required:
            raise ValueError(f"{exe_path}: lies outside build directory {bdir}") from None
        return []
    key = hashlib.sha256(real_rel.encode("utf-8")).hexdigest()[:24]
    vpath = Path(objects_dir) / ".link-verified" / f"{key}.json"
    if not vpath.is_file():
        if required:
            raise ValueError(f"{vpath}: missing link_check verification receipt for {real_rel}")
        return []
    try:
        rec = json.loads(vpath.read_text(encoding="utf-8"))
    except (OSError, ValueError) as err:
        raise ValueError(f"{vpath}: invalid link verification receipt ({err})") from None
    actual_sha = hashlib.sha256(exe_bytes).hexdigest()
    if not isinstance(rec, dict) or rec.get("real_rel") != real_rel or rec.get("sha256") != actual_sha:
        raise ValueError(f"{vpath}: link verification receipt does not match {real_rel}")
    parts = rec.get("parts", [])
    if not isinstance(parts, list) or not all(isinstance(p, str) for p in parts):
        raise ValueError(f"{vpath}: invalid 'parts' list in link verification receipt")
    return list(parts)


def _allowed_from_spec(tier, spec, tpath):
    entries = spec["tiers"]
    tiers_mod._check_tier_member(tier, entries, tpath)
    table = {}
    for entry in entries:
        if entry["tier"] <= tier:
            for dll, names in entry["functions"].items():
                table.setdefault(dll, set()).update(names)
    return table


def problems(data, tier, *, allow_test_build=False, tiers_path=None, parts=(), parts_path=None):
    tpath = TIERS if tiers_path is None else tiers_path
    ppath = PARTS if parts_path is None else parts_path
    image = Image(data)
    raw_imports = list(image.imports())
    valid_imports = [(dll, name) for dll, name in raw_imports if name not in (ORDINAL, BOUND, NOTHING)]
    part_list = list(parts)
    details = {}
    unknown_set = set()
    try:
        eff = tiers_mod.effective_tier(valid_imports, part_list, tiers_path=tpath, parts_path=ppath, _details=details)
    except tiers_mod.UnknownImportsError as err:
        unknown_set = set(err.unknown)
        if part_list:
            valid_tiers = [entry["tier"] for entry in details["spec"]["tiers"]]
            known, part_tiers, part_depends = tiers_mod.load_parts(ppath, valid_tiers=valid_tiers)
            closure = tiers_mod.part_closure(part_list, known, part_depends)
            details["part_tiers"] = part_tiers
            details["closure"] = closure
            eff = max([0] + [part_tiers[p] for p in closure if p in part_tiers])
        else:
            details["part_tiers"] = {}
            details["closure"] = set()
            eff = 0

    over_tier = bool(unknown_set) or eff > tier
    table = None
    if over_tier:
        spec = details.get("spec")
        table = _allowed_from_spec(tier, spec, tpath) if spec is not None else allowed(tier, tpath)
    found = []
    for dll, name in raw_imports:
        if name in (ORDINAL, BOUND, NOTHING):
            found.append(f"{dll}: {name}")
        elif over_tier and ((dll, name) in unknown_set or name not in table.get(dll, ())):
            found.append(f"{dll}: {name} is not in tier {tier}")
    if image.rva(BOUND_IMPORT):
        found.append("has bound imports")
    if image.rva(DELAY_IMPORT):
        found.append("uses delay-loaded DLLs")
    if image.rva(TLS):
        found.append("uses thread-local storage")
    if not allow_test_build and TEST_BUILD_SECTION in image.sections:
        found.append(TEST_BUILD_REASON)
    if eff > tier:
        part_notes = []
        if part_list:
            part_tiers = details.get("part_tiers")
            closure = details.get("closure")
            if part_tiers is None or closure is None:
                known, part_tiers, part_depends = tiers_mod.load_parts(ppath, tiers_path=tpath)
                closure = tiers_mod.part_closure(part_list, known, part_depends)
            for p_name in sorted(closure):
                pt = part_tiers.get(p_name)
                if pt is not None and pt > tier:
                    part_notes.append(f"part '{p_name}' requires tier {pt}, which is above tier {tier}")
        if part_notes:
            found.extend(part_notes)
        elif not any("is not in tier " in msg for msg in found):
            found.append(f"effective tier {eff} is above tier {tier}")
    return found


def measure_tier(data, tiers_path=None, *, allow_test_build=False, parts=(), parts_path=None):
    """Measure a PE executable's effective tier via tools/tiers.py effective_tier(imports, parts).

    Returns (tier_number, []) when measurable, or (None, [reason, ...]) when structural PE checks
    fail or any imported function is absent from every tier in abi/tiers.json.
    Invalid tier/parts configuration raises TiersError.
    """
    tpath = TIERS if tiers_path is None else tiers_path
    ppath = PARTS if parts_path is None else parts_path
    image = Image(data)
    found, imports = _structural_problems(image, allow_test_build=allow_test_build)
    if found:
        return None, found
    try:
        eff = tiers_mod.effective_tier(imports, parts, tiers_path=tpath, parts_path=ppath)
    except tiers_mod.UnknownImportsError as err:
        return None, err.reasons
    return eff, []


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("program", type=Path)
    parser.add_argument("--tier", type=int, required=True)
    parser.add_argument("--allow-test-build", action="store_true")
    parser.add_argument("--part", action="append", default=[], help="linked SDK part name from parts.json (repeatable)")
    parser.add_argument("--parts-file", type=Path, help="CMake-generated targets.txt record of evaluated linked parts")
    parser.add_argument("--target", help="target name inside --parts-file")
    parser.add_argument("--parts-json", type=Path, help="path to parts.json (defaults to SDK parts.json)")
    parser.add_argument("--objects-dir", type=Path, help="link_check .objects directory for verified link receipts")
    parser.add_argument("--build-dir", type=Path, help="CMake build directory matching --objects-dir")
    args = parser.parse_args()
    if bool(args.parts_file) != bool(args.target):
        parser.error("--parts-file and --target go together")
    if bool(args.objects_dir) != bool(args.build_dir):
        parser.error("--objects-dir and --build-dir go together")
    try:
        data = args.program.read_bytes()
        parts = list(args.part)
        if args.parts_file is not None:
            parts.extend(read_target_parts(args.parts_file, args.target))
        if args.objects_dir is not None:
            parts.extend(read_link_receipt_parts(args.objects_dir, args.build_dir, args.program, data, required=True))
        found = problems(
            data,
            args.tier,
            allow_test_build=args.allow_test_build,
            parts=parts,
            parts_path=args.parts_json,
        )
    except (OSError, ValueError, struct.error) as error:
        found = [str(error)]
    for line in found:
        print(f"{args.program.name}: {line}", file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    raise SystemExit(main())
