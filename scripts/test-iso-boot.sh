#!/usr/bin/env bash
# test-iso-boot.sh -- boot the hybrid ISO two ways under QEMU + OVMF.
#
# Owner: ISO Build Script section of
# todo/10-platform-services/TODO-11-installer-iso.md.
#
#   cd leg:   the ISO on an AHCI CD-ROM (2048-byte sectors). The firmware
#             must take the El Torito UEFI entry and the kernel must reach
#             "Boot complete in", mount the A/B slot read-only from the
#             disc (its 512-byte GPT read through a view) and reach C:\>.
#   disk leg: the same file on an AHCI hard disk (512-byte sectors), as a
#             written USB stick is seen. The GPT must be intact: "Boot
#             complete in" AND the C:\> shell prompt, A/B slot mounted.
#
#   firstboot leg (only with --leg firstboot, for an ISO built with
#             make-iso.sh --profile): a writable copy of the ISO as a disk,
#             booted twice. Boot 1 must run setup.exe to "[setup] done:"
#             and restart (QEMU exits on the restart); boot 2 must reach
#             C:\> without running setup again. Each line of
#             FIRSTBOOT_EXPECT (newline separated) must appear in boot 1's
#             log (a "[setup]" line, or any line written "1:<text>") or
#             boot 2's log (anything else: what is read at boot).
#             FIRSTBOOT_RESTART=0: the plan has no restart, so boot 1 must
#             reach C:\> after setup instead.
#
# The disk leg boots a snapshot, so the ISO is never written.
#
# Usage: bash scripts/test-iso-boot.sh [ISO] [--leg cd|disk|both|firstboot]
#   ISO_BOOT_TIMEOUT (default 120 s per leg; TCG without KVM is slow)
#   ISO_BOOT_KEEP=1 keeps the serial logs under build/iso-boot.run.*
# Exit: 0 every leg passed, 1 a leg failed, 2 usage / missing tool.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

err()  { printf '[ERROR] %s\n' "$*" >&2; }
note() { printf '[iso-boot] %s\n' "$*" >&2; }

ISO="build/impossible-os.iso"
LEGS="both"
while [ "$#" -gt 0 ]; do
    case "$1" in
        --leg) LEGS="${2:?--leg needs cd|disk|both}"; shift 2 ;;
        -h|--help) sed -n '2,32p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) err "unknown arg: $1"; exit 2 ;;
        *) ISO="$1"; shift ;;
    esac
done
case "$LEGS" in cd|disk|both|firstboot) ;; *) err "--leg must be cd, disk, both or firstboot"; exit 2 ;; esac

OVMF_CODE="${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}"
OVMF_VARS_SRC="${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd}"
TIMEOUT_SEC="${ISO_BOOT_TIMEOUT:-120}"

[ -f "$ISO" ] || { err "missing ISO: $ISO (run bash scripts/make-iso.sh)"; exit 2; }
[ -f "$OVMF_CODE" ] && [ -f "$OVMF_VARS_SRC" ] || { err "missing OVMF (apt install ovmf)"; exit 2; }
command -v qemu-system-x86_64 >/dev/null || { err "missing qemu-system-x86_64"; exit 2; }

# An ISO under build/ is held under .boot-conf.lock for the run, so no
# build, clean or make-iso replaces it mid-boot (a nested make-iso
# --boot-test shares its parent's hold).
. "$REPO_ROOT/scripts/lib/boot-conf-lock.sh"
boot_conf_lock_if_under_build "$REPO_ROOT" 9 "$ISO" || exit 1

mkdir -p build
RUN_DIR="$(mktemp -d build/iso-boot.run.XXXXXX)"
QEMU_PID=""
cleanup() {
    local ec=$?
    if [ -n "$QEMU_PID" ] && kill -0 "$QEMU_PID" 2>/dev/null; then
        kill "$QEMU_PID" 2>/dev/null || true
        wait "$QEMU_PID" 2>/dev/null || true
    fi
    if [ -n "${ISO_BOOT_KEEP:-}" ]; then
        note "logs kept in $RUN_DIR"
    else
        rm -rf "$RUN_DIR"
    fi
    exit "$ec"
}
trap cleanup EXIT INT TERM

ACCEL=(-accel tcg -cpu Haswell)
if [ -c /dev/kvm ] && [ -w /dev/kvm ]; then
    ACCEL=(-accel kvm -cpu host)
fi

FAIL_PAT=("KERNEL PANIC" "ASSERT FAILED" "triple fault" "Double Fault" "[BOOT HALT]"
          "[CRIT] ExitBootServices failed" "[FAIL] Kernel ELF corrupt")

# missing_markers <log>: the $PASS markers the log does not hold.
missing_markers() {
    local p
    for p in "${PASS[@]}"; do
        grep -qaF -- "$p" "$1" || printf "'%s' " "$p"
    done
}

# boot_leg <name> <media args...>: PASS markers come from $PASS, extra
# fail markers from $XFAIL; with WAIT_EXIT=1 a passing leg must then end
# by itself (a restart under -no-reboot) instead of being killed.
XFAIL=()
WAIT_EXIT=0
boot_leg() {
    local name="$1"; shift
    local log="$RUN_DIR/$name.log" vars="$RUN_DIR/$name-vars.fd"
    cp "$OVMF_VARS_SRC" "$vars"
    : > "$log"
    local shut=(-no-shutdown)
    [ "$WAIT_EXIT" = 1 ] && shut=()
    note "$name leg: booting (timeout ${TIMEOUT_SEC}s, ${ACCEL[1]})"
    qemu-system-x86_64 "${ACCEL[@]}" -smp 2 -m 2G \
        -drive "if=pflash,format=raw,readonly=on,file=$OVMF_CODE" \
        -drive "if=pflash,format=raw,file=$vars" \
        -device ich9-ahci,id=ahci0 "$@" \
        -vga none -device VGA,xres=1280,yres=720 \
        -serial "file:$log" -display none -no-reboot "${shut[@]}" \
        2>/dev/null &
    QEMU_PID=$!
    local i p all stripped="$RUN_DIR/$name.stripped"
    for i in $(seq 1 "$TIMEOUT_SEC"); do
        sleep 1
        sed 's/\x1b\[[0-9;]*m//g' "$log" > "$stripped" 2>/dev/null || true
        for p in "${FAIL_PAT[@]}" "${XFAIL[@]}"; do
            if grep -qaF -- "$p" "$stripped"; then
                err "$name leg: fail pattern '$p'"
                tail -20 "$stripped" >&2
                return 1
            fi
        done
        all=1
        for p in "${PASS[@]}"; do
            grep -qaF -- "$p" "$stripped" || { all=0; break; }
        done
        if [ "$all" = 1 ] && [ "$WAIT_EXIT" = 1 ]; then
            local j
            for j in $(seq 1 60); do
                kill -0 "$QEMU_PID" 2>/dev/null || break
                sleep 1
            done
            if kill -0 "$QEMU_PID" 2>/dev/null; then
                err "$name leg: did not restart within 60s of its markers"
                return 1
            fi
            wait "$QEMU_PID" 2>/dev/null || true
            QEMU_PID=""
            note "$name leg: PASS at ${i}s, restarted"
            printf 'ISO_BOOT_%s=PASS time_s=%d\n' "$(echo "$name" | tr a-z A-Z)" "$i"
            return 0
        fi
        if [ "$all" = 1 ]; then
            kill "$QEMU_PID" 2>/dev/null || true
            wait "$QEMU_PID" 2>/dev/null || true
            QEMU_PID=""
            note "$name leg: PASS at ${i}s"
            printf 'ISO_BOOT_%s=PASS time_s=%d\n' "$(echo "$name" | tr a-z A-Z)" "$i"
            return 0
        fi
        if ! kill -0 "$QEMU_PID" 2>/dev/null; then
            err "$name leg: QEMU exited at ${i}s without: $(missing_markers "$stripped")"
            tail -20 "$stripped" >&2
            return 1
        fi
    done
    err "$name leg: timeout, did not see: $(missing_markers "$stripped")"
    tail -20 "$stripped" >&2
    return 1
}

rc=0
if [ "$LEGS" = cd ] || [ "$LEGS" = both ]; then
    # A restart here is a failure: setup on a read-only C: must not restart,
    # or a profile ISO started as a CD restarts for ever.
    PASS=("Boot complete in" "A/B: mounted slot" 'C:\>')
    XFAIL=("[setup] restarting")
    boot_leg cd -drive "id=cd0,file=$ISO,format=raw,if=none,media=cdrom,readonly=on" \
        -device ide-cd,drive=cd0,bus=ahci0.0 || rc=1
    XFAIL=()
fi
if [ "$LEGS" = disk ] || [ "$LEGS" = both ]; then
    PASS=("Boot complete in" "A/B: mounted slot" 'C:\>')
    boot_leg disk -drive "id=d0,file=$ISO,format=raw,if=none,snapshot=on" \
        -device ide-hd,drive=d0,bus=ahci0.0 || rc=1
fi
if [ "$LEGS" = firstboot ]; then
    disk="$RUN_DIR/firstboot.img"
    cp --sparse=always "$ISO" "$disk"
    EXPECT1=() EXPECT2=()
    while IFS= read -r line; do
        [ -n "$line" ] || continue
        case "$line" in
            "[setup]"*) EXPECT1+=("$line") ;;
            "1:"*) EXPECT1+=("${line#1:}") ;;
            *) EXPECT2+=("$line") ;;
        esac
    done <<< "${FIRSTBOOT_EXPECT:-}"
    PASS=("[setup] first-boot setup: applying" "[setup] done:" "${EXPECT1[@]}")
    WAIT_EXIT=1
    if [ "${FIRSTBOOT_RESTART:-1}" = 0 ]; then
        PASS+=('C:\>')
        WAIT_EXIT=0
    fi
    boot_leg firstboot1 -drive "id=d0,file=$disk,format=raw,if=none" \
        -device ide-hd,drive=d0,bus=ahci0.0 || rc=1
    if [ "$rc" = 0 ]; then
        PASS=("Boot complete in" 'C:\>' "${EXPECT2[@]}")
        XFAIL=("[setup] first-boot setup: applying")
        WAIT_EXIT=0
        boot_leg firstboot2 -drive "id=d0,file=$disk,format=raw,if=none" \
            -device ide-hd,drive=d0,bus=ahci0.0 || rc=1
    fi
fi
exit "$rc"
