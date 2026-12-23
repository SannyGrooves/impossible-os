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
# Usage: bash scripts/make-iso.sh [--in IMG] [--out ISO] [--profile DIR] [--check] [--no-build] [--boot-test]
#   --in IMG      source GPT disk     (default build/system-disk.img)
#   --out ISO     hybrid ISO to write (default build/impossible-os.iso)
#   --profile DIR an ISO Studio profile (profile.json + payload/): its apps,
#                 theme, icons and settings are baked into both IXFS slots and
#                 applied by setup.exe on the first boot (tools/iso-studio)
#   --check       only check the profile (with --profile) and print what it
#                 would do; nothing is built or written
#   --no-build    do not run scripts/build.sh first; the image must exist
#   --boot-test   boot the result as a CD and as a disk (scripts/test-iso-boot.sh;
#                 with --profile the disk check is the two-boot firstboot leg)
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
PROFILE=""
CHECK=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --in)        IN_IMG="${2:?--in needs a path}"; shift 2 ;;
        --out)       OUT_ISO="${2:?--out needs a path}"; shift 2 ;;
        --profile)   PROFILE="${2:?--profile needs a directory}"; shift 2 ;;
        --check)     CHECK=1; shift ;;
        --no-build)  DO_BUILD=0; shift ;;
        --boot-test) BOOT_TEST=1; shift ;;
        -h|--help)   sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) err "unknown arg: $1"; exit 2 ;;
    esac
done

command -v python3 >/dev/null || { err "missing tool: python3"; exit 2; }
command -v sha256sum >/dev/null || { err "missing tool: sha256sum"; exit 2; }

# compile_profile <overlay dir>: the profile's overlay, or its error.
compile_profile() {
    python3 -I tools/iso-studio/iso_profile.py "$PROFILE" --overlay "$1" --repo "$REPO_ROOT" \
        --sysroot "$(dirname "$IN_IMG")/sysroot" --disk-info "$IN_IMG.info"
}
if [ -n "$PROFILE" ]; then
    [ -f "$PROFILE/profile.json" ] || { err "no profile.json in $PROFILE"; exit 2; }
    # Check it before the build, so a mistake costs a second and not a build.
    # The icon pack needs a tool the build makes, so a first build skips this.
    if [ "$CHECK" = 1 ] || [ -x build/tools/irespack ]; then
        PRECHECK="$(mktemp -d)"
        if ! compile_profile "$PRECHECK/overlay"; then rm -rf "$PRECHECK"; exit 1; fi
        rm -rf "$PRECHECK"
    fi
fi
if [ "$CHECK" = 1 ]; then
    [ -n "$PROFILE" ] || { err "--check needs --profile DIR"; exit 2; }
    exit 0
fi

if [ "$DO_BUILD" = 1 ] && [ "$IN_IMG" = "build/system-disk.img" ]; then
    note "building the system disk (scripts/build.sh; a first build takes several minutes)"
    # One progress line per 10%, from the build's own [n/total] bar.
    if ! bash scripts/build.sh 2>&1 | tr '\r' '\n' | awk '
            match($0, /[0-9]+\/[0-9]+ +[0-9]+%/) { split(substr($0, RSTART, RLENGTH), p, "/")
                p[2] += 0; if (p[2] > 20) { d = int(p[1] * 10 / p[2])
                    if (d > last) { last = d; printf "[make-iso] build %d%%\n", d * 10; fflush() } } }' >&2 \
        || ! tail -1 build/build.log | grep -q '=== BUILD OK ==='; then
        err "build failed; the end of build/build.log:"
        tail -15 build/build.log >&2 || true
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

SRC_IMG="$IN_IMG"
if [ -n "$PROFILE" ]; then
    [ -f "$IN_IMG.info" ] || { err "missing $IN_IMG.info (partition offsets from make-system-disk)"; exit 1; }
    SYSROOT_DIR="$(dirname "$IN_IMG")/sysroot"
    MKFS_IXFS="$(dirname "$IN_IMG")/tools/mkfs-ixfs"
    [ -d "$SYSROOT_DIR" ] && [ -x "$MKFS_IXFS" ] || { err "--profile needs the build's sysroot and mkfs-ixfs next to $IN_IMG"; exit 1; }
    WORK="$(mktemp -d "$(dirname "$OUT_ISO")/make-iso-profile.XXXXXX")"
    trap 'rm -rf "$WORK"' EXIT
    note "compiling profile $PROFILE"
    compile_profile "$WORK/overlay" || exit 1
    cp -a "$SYSROOT_DIR" "$WORK/sysroot"
    cp -a "$WORK/overlay/." "$WORK/sysroot/"
    cp --sparse=always "$IN_IMG" "$WORK/disk.img"
    # Rewrite both A/B system slots from the merged tree, at the offsets
    # make-system-disk recorded; nothing outside the two slots changes.
    ( . "$IN_IMG.info"
      "$MKFS_IXFS" -o "$WORK/disk.img" -s "$IXFS_SIZE" -l "Impossible OS" \
          --offset "$IXFS_OFFSET" --populate "$WORK/sysroot" >/dev/null &&
      "$MKFS_IXFS" -o "$WORK/disk.img" -s "$IXFS_B_SIZE" -l "Impossible OS" \
          --offset "$IXFS_B_OFFSET" --populate "$WORK/sysroot" >/dev/null ) \
        || { err "mkfs-ixfs failed writing the profile into the system slots"; exit 1; }
    SRC_IMG="$WORK/disk.img"
fi

python3 -I tools/hybrid-iso/hybrid_iso.py --in "$SRC_IMG" --out "$OUT_ISO" >&2 || exit 1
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
    if [ -n "$PROFILE" ]; then
        # A profile ISO runs setup.exe (and may restart) before C:\> on
        # its first disk boot, so its disk check is the two-boot leg. A
        # plan without `reboot` goes on to the prompt instead of restarting.
        FIRSTBOOT_RESTART=0
        grep -qx reboot "$WORK/overlay/Impossible/Setup/setup.ini" && FIRSTBOOT_RESTART=1
        export FIRSTBOOT_RESTART
        bash scripts/test-iso-boot.sh "$OUT_ISO" --leg cd || exit 1
        bash scripts/test-iso-boot.sh "$OUT_ISO" --leg firstboot || exit 1
    else
        bash scripts/test-iso-boot.sh "$OUT_ISO" || exit 1
    fi
fi

cat <<EOF
iso_path=$OUT_ISO
iso_size_bytes=$SZ
iso_sha256=$SHA
EOF
