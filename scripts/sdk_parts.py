#!/usr/bin/env python3
"""Build Impossible SDK's portable parts here, with this OS's toolchain and flags (11-apps/TODO-15 section 2).

    python3 scripts/sdk_parts.py        (also: make sdk-parts)

Each part that parts.json of the imported copy (src/libs/impossible-sdk) marks portable is compiled with its
dependency closure by clang-19, three times: with the SDK's own OS flags (its tests/test_parts.py), with the
kernel's (Makefile CFLAGS) and with user programs' (Makefile USER_CFLAGS), the last two at -std=gnu23 since the
parts are C23. A part may call nothing outside its closure but memcpy, memmove, memset and memcmp (plus the
stack-protector and retpoline symbols the kernel's own flags ask for). Exit 1 names each part that fails.
"""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / "src/libs/impossible-sdk"
ALLOWED = {"memcpy", "memmove", "memset", "memcmp"}
COMMON = ["--target=x86_64-elf", "-ffreestanding", "-O2", "-Wall", "-Wextra", "-Werror", "-mno-red-zone",
          "-mno-mmx", "-mno-sse", "-mno-sse2"]
FLAGS = {
    "sdk-os": COMMON + ["-std=gnu23", "-mno-80387"],
    "kernel": COMMON + ["-std=gnu23", "-nostdlib", "-fstack-protector-strong", "-mstack-protector-guard=global",
                        "-fno-pie", "-fno-omit-frame-pointer", "-mcmodel=kernel", "-mretpoline",
                        "-mretpoline-external-thunk", "-DCONFIG_SMP"],
    "user": COMMON + ["-std=gnu23", "-nostdlib", "-fno-stack-protector", "-fno-pie"],
}


def closure(parts, name, seen=None, order=None):
    seen = set() if seen is None else seen
    order = [] if order is None else order
    if name in seen:
        return order
    seen.add(name)
    for dep in parts[name]["depends"]:
        if dep in parts:
            closure(parts, dep, seen, order)
    order.append(name)
    return order


def main(argv=None):
    args = sys.argv[1:] if argv is None else argv
    sdk = Path(args[1]) if len(args) == 2 and args[0] == "--sdk" else SDK
    parts = {p["name"]: p for p in json.loads((sdk / "parts.json").read_text(encoding="utf-8"))["parts"]}
    failures = 0
    for name, info in parts.items():
        if not info.get("portable", True):
            continue
        members = closure(parts, name)
        incs = [f"-I{sdk / parts[m]['folder']}" for m in members]
        if any("base" in parts[m]["depends"] for m in members):
            incs.append(f"-I{sdk / 'include'}")
        for label, flags in FLAGS.items():
            with tempfile.TemporaryDirectory() as tmp:
                objs, error = [], None
                for m in members:
                    for i, src in enumerate(parts[m]["sources"]):
                        obj = Path(tmp) / f"{m}_{i}.o"
                        res = subprocess.run(["clang-19", *flags, *incs, "-c", str(sdk / src), "-o", str(obj)],
                                             capture_output=True, text=True, timeout=300)
                        if res.returncode:
                            error = f"{src}: " + (res.stderr.strip().splitlines() or ["?"])[0][:220]
                            break
                        objs.append(str(obj))
                    if error:
                        break
                if not error:
                    nm = subprocess.run(["llvm-nm-19", "-u", *objs], capture_output=True, text=True, timeout=120)
                    defined = subprocess.run(["llvm-nm-19", "--defined-only", *objs], capture_output=True, text=True,
                                             timeout=120)
                    have = {l.split()[-1] for l in defined.stdout.splitlines() if len(l.split()) >= 3}
                    need = {l.split()[-1] for l in nm.stdout.splitlines() if l.strip() and not l.endswith(":")}
                    outside = sorted(need - have - ALLOWED - {"__stack_chk_fail", "__stack_chk_guard",
                                                               "__x86_indirect_thunk_rax", "__x86_indirect_thunk_r11"})
                    if outside:
                        error = "calls outside the part: " + ", ".join(outside[:8])
                print(f"{name:10} {label:7} {'ok' if not error else 'FAIL ' + error}")
                failures += bool(error)
    print(f"parts check: {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
