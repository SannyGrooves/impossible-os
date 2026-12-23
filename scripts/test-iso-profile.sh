#!/usr/bin/env bash
# test-iso-profile.sh -- end-to-end check of ISO Studio profiles.
#
# Builds a fixture profile (a native program, a .reg file, a PowerShell
# script, a batch installer, a light theme with a red accent, an
# environment variable, a default browser and a .txt association),
# bakes it into an ISO with make-iso.sh --profile, and boots that ISO
# twice through test-iso-boot.sh --leg firstboot:
#   boot 1: setup.exe applies the plan, runs the program, defers the .ps1,
#           runs the batch file through cmd.exe /c (which opens a .txt file
#           and a URL with the programs the profile associated), and
#           restarts;
#   boot 2: the theme read at boot is the profile's, setup does not rerun.
# Then boots it once as a CD, where setup must reach C:\> without a restart.
#
# Usage: bash scripts/test-iso-profile.sh [--no-build]
# Exit: 0 pass, 1 fail, 2 usage / missing tool.
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"
NO_BUILD=""
case "${1:-}" in
    "") ;;
    --no-build) NO_BUILD=--no-build ;;
    -h|--help) sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "[ERROR] unknown arg: $1" >&2; exit 2 ;;
esac
[ -n "$NO_BUILD" ] || bash scripts/build.sh >/dev/null
[ -f build/user/hello.exe ] || { echo "[ERROR] build/user/hello.exe missing (bash scripts/build.sh)" >&2; exit 2; }

WORK="$(mktemp -d build/iso-profile-test.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
P="$WORK/profile"
mkdir -p "$P/payload/apps"
cp build/user/hello.exe "$P/payload/apps/hello.exe"
printf 'Windows Registry Editor Version 5.00\r\n\r\n[HKEY_LOCAL_MACHINE\\SOFTWARE\\IsoProfileTest]\r\n"Marker"="yes"\r\n' \
    > "$P/payload/apps/values.reg"
printf 'Write-Host hi\r\n' > "$P/payload/apps/tool.ps1"
printf '@echo off\r\nrem fixture batch installer\r\nC:\\Tools\\note.bat\r\n:: comment\r\necho [batch] installing\r\nsetup.exe /status\r\nstart C:\\Impossible\\Setup\\Apps\\install.txt\r\nstart https://impossible.test/welcome\r\nexit /b 0\r\n' \
    > "$P/payload/apps/install.bat"
mkdir -p "$P/payload/files"
printf 'echo [extra] copied by the profile\r\n' > "$P/payload/files/note.bat"
python3 -I - "$P" <<'PY'
import json, os, sys
sys.path.insert(0, os.path.join(os.getcwd(), "tools", "iso-studio"))
import iso_profile as prof
p = prof.empty_profile()
p["name"] = "iso-profile-test"
p["apps"] = [{"file": "payload/apps/hello.exe", "label": "Hello", "args": '/D="C:\\My Apps" x'},
             {"file": "payload/apps/hello.exe", "label": "Switched off", "args": None, "enabled": False},
             {"file": "payload/apps/values.reg", "label": "Values", "args": None},
             {"file": "payload/apps/tool.ps1", "label": "Tool", "args": None},
             {"file": "payload/apps/install.bat", "label": "Batch", "args": None}]
# The associations' programs echo what they were asked to open, so the
# serial log proves cmd.exe read them from the registry.
p["defaults"]["browser"] = {"name": "Echo Browser", "command": "cmd.exe /c echo [browser] %1"}
p["defaults"]["file_types"] = [{"ext": ".txt", "progid": "txtfile", "command": "cmd.exe /c echo [assoc] %1"}]
p["files"] = [{"file": "payload/files/note.bat", "dest": "C:\\Tools\\"}]
p["theme"].update(mode="light", accent="#E81123")
p["environment"] = [{"name": "IMPOSSIBLE_PROFILE", "value": "test", "scope": "system"}]
with open(os.path.join(sys.argv[1], "profile.json"), "w") as f:
    json.dump(p, f, indent=2)
PY
ISO="$WORK/custom.iso"
bash scripts/make-iso.sh --no-build --profile "$P" --out "$ISO" >/dev/null
# hello.exe exits 40 + argc, so setup records it as failed: that line is the
# proof that the program ran, that the quoted argument arrived as one (argc 3)
# and that its exit code came back.
FIRSTBOOT_EXPECT=$'[setup] installing Hello ...\n[setup] Hello failed (exit 43)\n[setup] deferred Tool: needs a PowerShell host (not built yet)\n[setup] installed Batch\n[setup] done:\n1:[batch] installing\n1:First-boot setup: running\n1:  Hello: failed\n1:  Tool: needs a PowerShell host\n1:[extra] copied by the profile\n1:[assoc] C:\\Impossible\\Setup\\Apps\\install.txt\n1:[browser] https://impossible.test/welcome\nloaded mode=light accent=#E81123' \
    bash scripts/test-iso-boot.sh "$ISO" --leg firstboot
# Started as a CD, C: is read-only: setup must say so and must not restart.
bash scripts/test-iso-boot.sh "$ISO" --leg cd
