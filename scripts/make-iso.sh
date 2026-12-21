#!/usr/bin/env bash
# make-iso.sh -- build the hybrid Impossible OS ISO from the system disk.
#
# Owner: ISO Build Script section of
# todo/10-platform-services/TODO-11-installer-iso.md.
#
# Output: build/impossible-os.iso (+ .sha256). ONE file that is both:
#   - the unchanged GPT system disk (dd it to a USB stick, or attach it as a
#     hard disk): boots the whole system to C:\>;
#   - a UEFI El Torito ISO 9660 disc (attach it as a CD/DVD): the firmware
#     boots BOOTX64.EFI from the ESP the El Torito entry names.
# The ISO 9660 metadata is grafted into the unused GPT gap before the first
# partition (tools/hybrid-iso/hybrid_iso.py), so the disk and the disc are
# the same bytes and cannot drift. UEFI only; no legacy BIOS entry.
#
# Usage: bash scripts/make-iso.sh [--in IMG] [--out ISO] [--no-build] [--boot-test]
#   --in IMG      source GPT disk     (default build/system-disk.img)
#   --out ISO     hybrid ISO to write (default build/impossible-os.iso)
#   --no-build    do not run scripts/build.sh first; the image must exist
#   --boot-test   boot the result as a CD and as a disk (scripts/test-iso-boot.sh)
#
# Exit codes: 0 built, 1 build / builder / boot-test failure, 2 usage / missing tool.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

err()  { printf '[ERROR] %s\n' "$*" >&2; }
note() { printf '[make-iso] %s\n' "$*" >&2; }

IN_IMG="build/system-disk.img"
OUT_ISO="build/impossible-os.iso"
DO_BUILD=1
BOOT_TEST=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --in)        IN_IMG="${2:?--in needs a path}"; shift 2 ;;
        --out)       OUT_ISO="${2:?--out needs a path}"; shift 2 ;;
        --no-build)  DO_BUILD=0; shift ;;
        --boot-test) BOOT_TEST=1; shift ;;
        -h|--help)   sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) err "unknown arg: $1"; exit 2 ;;
    esac
done

command -v python3 >/dev/null || { err "missing tool: python3"; exit 2; }
command -v sha256sum >/dev/null || { err "missing tool: sha256sum"; exit 2; }

if [ "$DO_BUILD" = 1 ] && [ "$IN_IMG" = "build/system-disk.img" ]; then
    note "building the system disk (scripts/build.sh)"
    if ! bash scripts/build.sh >/dev/null 2>&1 || ! tail -1 build/build.log | grep -q '=== BUILD OK ==='; then
        err "build failed; see build/build.log"
        exit 1
    fi
fi
[ -f "$IN_IMG" ] || { err "missing input: $IN_IMG (run bash scripts/build.sh)"; exit 1; }

# Hold the image lock while reading build/system-disk.img, so no build,
# clean or boot.conf patch replaces it under the copy.
. "$REPO_ROOT/scripts/lib/boot-conf-lock.sh"
boot_conf_lock_if_under_build "$REPO_ROOT" 9 "$IN_IMG" "$OUT_ISO" || exit 1

mkdir -p "$(dirname "$OUT_ISO")"
# Reproducible: the ISO timestamps come from SOURCE_DATE_EPOCH, by default
# the commit time of HEAD, so one tree state gives one set of ISO bytes.
if [ -z "${SOURCE_DATE_EPOCH:-}" ]; then
    SOURCE_DATE_EPOCH="$(git log -1 --format=%ct 2>/dev/null || echo 0)"
fi
export SOURCE_DATE_EPOCH

python3 -I tools/hybrid-iso/hybrid_iso.py --in "$IN_IMG" --out "$OUT_ISO" >&2 || exit 1
( cd "$(dirname "$OUT_ISO")" && sha256sum "$(basename "$OUT_ISO")" > "$(basename "$OUT_ISO").sha256" )

SZ="$(stat -c '%s' "$OUT_ISO")"
SHA="$(cut -d' ' -f1 < "$OUT_ISO.sha256")"
note "OUTPUT $OUT_ISO  size=$SZ  sha256=$SHA"

if command -v xorriso >/dev/null; then
    note "El Torito report (xorriso):"
    xorriso -indev "$OUT_ISO" -report_el_torito plain 2>/dev/null \
        | grep -E '^El Torito (catalog|boot img|img path)' | sed 's/^/  /' >&2 || true
fi

if [ "$BOOT_TEST" = 1 ]; then
    bash scripts/test-iso-boot.sh "$OUT_ISO" || exit 1
fi

cat <<EOF
iso_path=$OUT_ISO
iso_size_bytes=$SZ
iso_sha256=$SHA
EOF
