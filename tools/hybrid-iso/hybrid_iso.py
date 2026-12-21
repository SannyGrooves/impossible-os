#!/usr/bin/env python3
"""Turn an Impossible OS GPT system disk into a hybrid ISO, in place of nothing.

The output is ONE file that is, byte for byte, still the GPT system disk, and
is also an ISO 9660 volume with a UEFI El Torito boot entry:

  * Written to a USB stick, attached as a hard disk, or opened as a raw disk
    image, it is the unchanged system disk: protective MBR, primary GPT, ESP,
    BlackBox, ABMeta, both IXFS slots, Recovery and the backup GPT are all
    where make-system-disk put them, so the machine boots to C:\\>.
  * Burned to optical media or attached as a CD-ROM, the firmware reads the
    ISO 9660 descriptors, follows the El Torito catalog to the ESP partition
    (the same bytes the GPT names) and starts BOOTX64.EFI from it.

How: a GPT disk leaves LBA 34 .. (first partition - 1) unused, and the system
disk's first partition starts at 1 MiB. ISO 9660 keeps bytes 0..32767 as a
system area it never reads, and starts its descriptors at byte 32768 (2 KiB
sector 16). So the whole ISO 9660 metadata (descriptors, boot catalog, path
tables, directories, a README) is written into the unused gap between byte
32768 and the first partition, and every ISO file extent points at bytes the
disk already holds. Nothing the GPT owns is moved or rewritten; the builder
refuses if the gap is not all zero or is too small.

This is the inverse of the usual isohybrid trick (an ISO that also carries an
MBR/GPT): here the disk is primary and the ISO view is grafted on, so the
installed-layout disk and the optical medium are one artifact and cannot drift.

Standards: ECMA-119 (ISO 9660), El Torito 1.0 with the UEFI platform ID 0xEF
(UEFI 2.10, section 13.3.2.1), UEFI GPT (UEFI 2.10, section 5.3).

Stdlib only. Exit codes: 0 built, 1 refused / failed, 2 usage.
"""

from __future__ import annotations

import argparse
import binascii
import datetime as _dt
import os
import shutil
import struct
import sys
import tempfile

SECTOR = 512            # disk logical block size (GPT)
ISO_BLOCK = 2048        # ISO 9660 logical block size
ISO_FIRST_VD = 16       # first volume descriptor block (byte 32768)

GPT_SIGNATURE = b"EFI PART"
ESP_TYPE_GUID = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"

PLATFORM_EFI = 0xEF
SYSTEM_ID = "UEFI"
APP_ID = "IMPOSSIBLE OS HYBRID ISO BUILDER (TOOLS/HYBRID-ISO)"

# Gap blocks used, in order (all relative ISO blocks):
#   16 PVD, 17 El Torito boot record, 18 terminator, 19 boot catalog,
#   20 L path table, 21 M path table, 22 root dir, 23 EFI dir, 24.. README.
BLK_PVD, BLK_BR, BLK_TERM, BLK_CAT, BLK_LPT, BLK_MPT, BLK_ROOT, BLK_EFI, BLK_README = range(16, 25)


class Refused(Exception):
    """The input cannot be made hybrid without damaging it."""


# ---------------------------------------------------------------------------
# GPT
# ---------------------------------------------------------------------------

def guid_str(raw: bytes) -> str:
    """Mixed-endian GPT GUID bytes -> canonical upper-case string."""
    a, b, c = struct.unpack_from("<IHH", raw, 0)
    d = raw[8:10].hex().upper()
    e = raw[10:16].hex().upper()
    return f"{a:08X}-{b:04X}-{c:04X}-{d}-{e}"


def read_gpt(f, disk_size: int) -> dict:
    """Validate the primary GPT and return its header fields and partitions."""
    f.seek(SECTOR)
    hdr = f.read(SECTOR)
    if len(hdr) != SECTOR or hdr[0:8] != GPT_SIGNATURE:
        raise Refused("no GPT header at LBA 1 (is this a make-system-disk image?)")
    hdr_size = struct.unpack_from("<I", hdr, 12)[0]
    if hdr_size < 92 or hdr_size > SECTOR:
        raise Refused(f"GPT header size {hdr_size} out of range")
    want_crc = struct.unpack_from("<I", hdr, 16)[0]
    probe = bytearray(hdr[:hdr_size])
    probe[16:20] = b"\0\0\0\0"
    if binascii.crc32(bytes(probe)) & 0xFFFFFFFF != want_crc:
        raise Refused("GPT header CRC mismatch")
    first_usable, last_usable = struct.unpack_from("<QQ", hdr, 40)
    entries_lba, n_entries, entry_size, entries_crc = struct.unpack_from("<QIII", hdr, 72)
    if entry_size < 128 or n_entries == 0 or n_entries > 1024:
        raise Refused(f"GPT entry geometry {n_entries}x{entry_size} out of range")
    f.seek(entries_lba * SECTOR)
    table = f.read(n_entries * entry_size)
    if len(table) != n_entries * entry_size:
        raise Refused("GPT partition array truncated")
    if binascii.crc32(table) & 0xFFFFFFFF != entries_crc:
        raise Refused("GPT partition array CRC mismatch")
    total_sectors = disk_size // SECTOR
    parts = []
    for i in range(n_entries):
        e = table[i * entry_size:(i + 1) * entry_size]
        if e[0:16] == bytes(16):
            continue
        start, end = struct.unpack_from("<QQ", e, 32)
        name = e[56:128].decode("utf-16-le", "replace").split("\0", 1)[0]
        if start > end or end >= total_sectors:
            raise Refused(f"GPT entry {i + 1} ({name}) extends past the image")
        parts.append({"index": i + 1, "type": guid_str(e[0:16]),
                      "start": start, "end": end, "name": name})
    return {"first_usable": first_usable, "last_usable": last_usable,
            "entries_lba": entries_lba, "entries_bytes": n_entries * entry_size,
            "parts": parts}


# ---------------------------------------------------------------------------
# ISO 9660 encoders (ECMA-119)
# ---------------------------------------------------------------------------

def both16(v: int) -> bytes:
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v: int) -> bytes:
    return struct.pack("<I", v) + struct.pack(">I", v)


def pad_str(s: str, n: int, fill: bytes = b" ") -> bytes:
    raw = s.encode("ascii")
    if len(raw) > n:
        raise ValueError(f"field too long: {s!r} > {n}")
    return raw + fill * (n - len(raw))


def dir_datetime(t: _dt.datetime) -> bytes:
    """7-byte directory-record time (ECMA-119 9.1.5), UTC."""
    return bytes([t.year - 1900, t.month, t.day, t.hour, t.minute, t.second, 0])


def vol_datetime(t: _dt.datetime | None) -> bytes:
    """17-byte volume-descriptor time (ECMA-119 8.4.26.1); None = unset."""
    if t is None:
        return b"0" * 16 + b"\0"
    return t.strftime("%Y%m%d%H%M%S").encode("ascii") + b"00" + b"\0"


def dir_record(name: bytes, extent: int, size: int, is_dir: bool, t: _dt.datetime) -> bytes:
    rec_len = 33 + len(name)
    if rec_len % 2:
        rec_len += 1
    rec = bytearray(rec_len)
    rec[0] = rec_len
    rec[1] = 0
    rec[2:10] = both32(extent)
    rec[10:18] = both32(size)
    rec[18:25] = dir_datetime(t)
    rec[25] = 0x02 if is_dir else 0x00
    rec[26] = 0
    rec[27] = 0
    rec[28:32] = both16(1)
    rec[32] = len(name)
    rec[33:33 + len(name)] = name
    return bytes(rec)


def directory_block(self_blk: int, parent_blk: int, entries, t: _dt.datetime) -> bytes:
    """One-block directory: '.', '..', then entries sorted by name."""
    out = bytearray()
    out += dir_record(b"\x00", self_blk, ISO_BLOCK, True, t)
    out += dir_record(b"\x01", parent_blk, ISO_BLOCK, True, t)
    for name, extent, size, is_dir in sorted(entries, key=lambda x: x[0]):
        out += dir_record(name, extent, size, is_dir, t)
    if len(out) > ISO_BLOCK:
        raise ValueError("directory does not fit one block")
    return bytes(out) + bytes(ISO_BLOCK - len(out))


def path_table(big_endian: bool) -> bytes:
    """Root (1) and EFI (2, parent 1)."""
    fmt = ">IH" if big_endian else "<IH"
    out = bytearray()
    for ident, blk, parent in ((b"\x00", BLK_ROOT, 1), (b"EFI", BLK_EFI, 1)):
        out += bytes([len(ident), 0]) + struct.pack(fmt, blk, parent) + ident
        if len(ident) % 2:
            out += b"\0"
    return bytes(out)


def primary_vd(volume_id: str, space_blocks: int, pt_size: int, root_rec: bytes,
               t: _dt.datetime) -> bytes:
    vd = bytearray(ISO_BLOCK)
    vd[0] = 1
    vd[1:6] = b"CD001"
    vd[6] = 1
    vd[8:40] = pad_str(SYSTEM_ID, 32)
    vd[40:72] = pad_str(volume_id, 32)
    vd[80:88] = both32(space_blocks)
    vd[120:124] = both16(1)
    vd[124:128] = both16(1)
    vd[128:132] = both16(ISO_BLOCK)
    vd[132:140] = both32(pt_size)
    vd[140:144] = struct.pack("<I", BLK_LPT)
    vd[148:152] = struct.pack(">I", BLK_MPT)
    vd[156:190] = root_rec
    vd[190:318] = pad_str("", 128)                       # volume set
    vd[318:446] = pad_str("IMPOSSIBLE OS", 128)          # publisher
    vd[446:574] = pad_str("IMPOSSIBLE OS", 128)          # data preparer
    vd[574:702] = pad_str(APP_ID, 128)                   # application
    vd[702:739] = pad_str("", 37)
    vd[739:776] = pad_str("", 37)
    vd[776:813] = pad_str("", 37)
    vd[813:830] = vol_datetime(t)
    vd[830:847] = vol_datetime(t)
    vd[847:864] = vol_datetime(None)
    vd[864:881] = vol_datetime(t)
    vd[881] = 1
    return bytes(vd)


def boot_record_vd() -> bytes:
    vd = bytearray(ISO_BLOCK)
    vd[0] = 0
    vd[1:6] = b"CD001"
    vd[6] = 1
    vd[7:39] = pad_str("EL TORITO SPECIFICATION", 32, b"\0")
    vd[71:75] = struct.pack("<I", BLK_CAT)
    return bytes(vd)


def terminator_vd() -> bytes:
    vd = bytearray(ISO_BLOCK)
    vd[0] = 255
    vd[1:6] = b"CD001"
    vd[6] = 1
    return bytes(vd)


def boot_catalog(esp_iso_block: int, esp_bytes: int) -> bytes:
    """Validation entry (platform EFI) + default no-emulation entry -> ESP."""
    cat = bytearray(ISO_BLOCK)
    val = bytearray(32)
    val[0] = 0x01
    val[1] = PLATFORM_EFI
    val[4:28] = pad_str("IMPOSSIBLE OS", 24, b"\0")
    val[30] = 0x55
    val[31] = 0xAA
    s = sum(struct.unpack("<16H", bytes(val))) & 0xFFFF
    struct.pack_into("<H", val, 28, (-s) & 0xFFFF)
    if sum(struct.unpack("<16H", bytes(val))) & 0xFFFF:
        raise AssertionError("validation entry checksum")
    cat[0:32] = val
    ent = bytearray(32)
    ent[0] = 0x88                      # bootable
    ent[1] = 0x00                      # no emulation
    # Sector count is in 512-byte units and 16 bits wide. A UEFI ESP is
    # usually larger than 65535 * 512; firmware that follows the EDK2
    # reference (PartitionDxe ElTorito.c) treats a count below 2 as "the
    # image runs to the end of the medium" and the FAT driver then sizes
    # the volume from its own BPB. xorriso writes 0 in the same case.
    count = esp_bytes // 512
    struct.pack_into("<H", ent, 6, count if count <= 0xFFFF else 0)
    struct.pack_into("<I", ent, 8, esp_iso_block)
    cat[32:64] = ent
    return bytes(cat)


README_TEXT = """\
IMPOSSIBLE OS -- HYBRID SYSTEM IMAGE
====================================

This file is two things at once:

  1. A GPT system disk. Write it to a USB stick or attach it to a VM as a
     hard disk and the machine boots the full system to C:\\>.

       Linux:   sudo dd if=impossible-os.iso of=/dev/sdX bs=4M conv=fsync
       Windows: scripts/deploy/write-usb.ps1, or Rufus in "DD image" mode

  2. A UEFI-bootable ISO 9660 disc. Attach it as a CD/DVD and the firmware
     boots BOOTX64.EFI from the El Torito entry (\\EFI\\ESP.IMG, which is the
     same bytes as the disk's EFI System Partition).

UEFI only: there is no legacy BIOS boot entry. Disable Secure Boot unless the
image was built with the shim chain.

Built by tools/hybrid-iso/hybrid_iso.py (scripts/make-iso.sh, make iso).
"""


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------

def plan(disk_size: int, gpt: dict) -> dict:
    """Decide the layout, or refuse."""
    if disk_size % ISO_BLOCK:
        raise Refused(f"image size {disk_size} is not a multiple of {ISO_BLOCK}")
    esps = [p for p in gpt["parts"] if p["type"] == ESP_TYPE_GUID]
    if len(esps) != 1:
        raise Refused(f"expected exactly one EFI System Partition, found {len(esps)}")
    esp = esps[0]
    esp_off = esp["start"] * SECTOR
    esp_bytes = (esp["end"] - esp["start"] + 1) * SECTOR
    if esp_off % ISO_BLOCK:
        raise Refused(f"ESP starts at byte {esp_off}, not on a {ISO_BLOCK}-byte boundary")
    first_part = min(p["start"] for p in gpt["parts"]) * SECTOR
    gpt_end = gpt["entries_lba"] * SECTOR + gpt["entries_bytes"]
    readme = README_TEXT.encode("ascii")
    readme_blocks = (len(readme) + ISO_BLOCK - 1) // ISO_BLOCK
    meta_end = (BLK_README + readme_blocks) * ISO_BLOCK
    if gpt_end > ISO_FIRST_VD * ISO_BLOCK:
        raise Refused(f"primary GPT runs to byte {gpt_end}, into the ISO 9660 descriptor area")
    if meta_end > first_part:
        raise Refused(f"ISO metadata needs bytes {ISO_FIRST_VD * ISO_BLOCK}..{meta_end}, "
                      f"but the first partition starts at {first_part}")
    return {"esp": esp, "esp_off": esp_off, "esp_bytes": esp_bytes,
            "readme": readme, "meta_start": ISO_FIRST_VD * ISO_BLOCK,
            "meta_end": meta_end, "first_part": first_part}


def render(disk_size: int, p: dict, volume_id: str, t: _dt.datetime) -> bytes:
    """The bytes for [meta_start, meta_end)."""
    esp_blk = p["esp_off"] // ISO_BLOCK
    readme = p["readme"]
    root = directory_block(BLK_ROOT, BLK_ROOT, [
        (b"EFI", BLK_EFI, ISO_BLOCK, True),
        (b"README.TXT;1", BLK_README, len(readme), False),
    ], t)
    efi = directory_block(BLK_EFI, BLK_ROOT, [
        (b"ESP.IMG;1", esp_blk, p["esp_bytes"], False),
    ], t)
    lpt = path_table(False)
    mpt = path_table(True)
    root_rec = dir_record(b"\x00", BLK_ROOT, ISO_BLOCK, True, t)
    blocks = [
        primary_vd(volume_id, disk_size // ISO_BLOCK, len(lpt), root_rec, t),
        boot_record_vd(),
        terminator_vd(),
        boot_catalog(esp_blk, p["esp_bytes"]),
        lpt + bytes(ISO_BLOCK - len(lpt)),
        mpt + bytes(ISO_BLOCK - len(mpt)),
        root,
        efi,
    ]
    body = b"".join(blocks) + readme
    body += bytes(p["meta_end"] - p["meta_start"] - len(body))
    return body


def build(src: str, dst: str, volume_id: str, epoch: int, force: bool) -> dict:
    if os.path.realpath(src) == os.path.realpath(dst):
        raise Refused("--in and --out are the same file; the input is never modified")
    if len(volume_id) > 32 or not all(c.isupper() or c.isdigit() or c == "_" for c in volume_id):
        raise Refused(f"volume id {volume_id!r}: use at most 32 of A-Z 0-9 _")
    disk_size = os.path.getsize(src)
    with open(src, "rb") as f:
        gpt = read_gpt(f, disk_size)
        p = plan(disk_size, gpt)
        f.seek(p["meta_start"])
        gap = f.read(p["meta_end"] - p["meta_start"])
    if any(gap) and not force:
        raise Refused(f"bytes {p['meta_start']}..{p['meta_end']} of the input are not zero; "
                      "something already lives in the GPT gap (--force overwrites)")
    t = _dt.datetime.fromtimestamp(epoch, _dt.timezone.utc)
    meta = render(disk_size, p, volume_id, t)

    out_dir = os.path.dirname(os.path.abspath(dst)) or "."
    fd, tmp = tempfile.mkstemp(prefix=".hybrid-iso.", dir=out_dir)
    os.close(fd)
    try:
        # A sparse-aware copy keeps the empty IXFS slot space cheap on disk.
        with open(src, "rb") as fi, open(tmp, "wb") as fo:
            shutil.copyfileobj(fi, fo, 4 << 20)
        with open(tmp, "r+b") as fo:
            fo.seek(p["meta_start"])
            fo.write(meta)
            fo.flush()
            os.fsync(fo.fileno())
        if os.path.getsize(tmp) != disk_size:
            raise Refused("output size changed while copying (input modified underneath?)")
        os.replace(tmp, dst)
    except BaseException:
        try:
            os.unlink(tmp)
        except FileNotFoundError:
            pass
        raise
    return {"size": disk_size, "esp_offset": p["esp_off"], "esp_bytes": p["esp_bytes"],
            "meta_bytes": p["meta_end"] - p["meta_start"], "partitions": len(gpt["parts"])}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--in", dest="src", required=True, help="GPT system disk image")
    ap.add_argument("--out", dest="dst", required=True, help="hybrid ISO to write")
    ap.add_argument("--volume-id", default="IMPOSSIBLE_OS")
    ap.add_argument("--force", action="store_true",
                    help="overwrite a non-zero GPT gap (never the GPT or a partition)")
    a = ap.parse_args(argv)
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH", "0"))
    try:
        r = build(a.src, a.dst, a.volume_id, epoch, a.force)
    except Refused as e:
        print(f"[hybrid-iso] refused: {e}", file=sys.stderr)
        return 1
    except OSError as e:
        print(f"[hybrid-iso] failed: {e}", file=sys.stderr)
        return 1
    print(f"[hybrid-iso] {a.dst}: {r['size']} bytes, {r['partitions']} GPT partitions kept, "
          f"El Torito UEFI -> ESP at byte {r['esp_offset']} ({r['esp_bytes'] >> 20} MiB), "
          f"ISO metadata {r['meta_bytes']} bytes in the GPT gap")
    return 0


if __name__ == "__main__":
    sys.exit(main())
