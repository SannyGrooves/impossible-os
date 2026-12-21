# Impossible OS: development plan

Date: 2026-12-21. Based on [report.md](report.md) (the analysis of this fork at `c82352238`) and the project's own build order in [todo/focus-plan.md](todo/focus-plan.md) and [todo/implementation-plan.md](todo/implementation-plan.md).

This file orders the remaining work into phases. Each phase says what it delivers, what must be true before it starts, and two checks that must pass before the next phase starts:

- **Stability check:** the system still builds, boots and passes its tests, on every configuration that passed before, and the new work itself holds up under repetition and load.
- **Incompatibility check:** nothing that already exists breaks: older disk images, the `boot_info` handoff, the user-mode ABI and SSDT numbers, on-disk formats (IXFS, FAT32, registry hives), programs already built, upstream (`rizonesoft/impossible-os`) and the documentation.

Roadmap references use the plan's address form: `D02 T33 s7` is domain 02, file TODO-33, section 7. `python3 scripts/todo-plan.py --resolve 'D02 T33 s7'` turns one into a file and section.

## Execution status (2026-12-21)

| Phase | State | Notes |
| --- | --- | --- |
| 0 | Partly done | Done: LF checkout (`core.autocrlf=false`), `.md` link fixes, report and this plan committed, `CHANGELOG.md` regenerated, host checks run in WSL (`todo-plan.py --check` and `site/build.py --check` pass). **Blocked:** the toolchain (`clang-19`, `lld`, `nasm`, `make`) needs `sudo` in WSL, so `bash scripts/setup.sh` must be run by you; until then no build, unit suite, smoke matrix or ABI check can run, and there is no baseline. GitHub Actions on the fork must be turned on in the repository settings. |
| 1 | Partly done | Done: ISO Studio DNS-rebinding fix with tests. **Waiting on Phase 0:** the registry allowlist restriction and the `cmd.exe` first-boot skip change kernel and user C code that cannot be compiled or boot-tested yet, so they are not written; they come next once the toolchain is in. |
| 2 to 11 | Not started | Each needs a working build and the standard gate. |

Corrections made to this plan on 2026-12-21: the SDK import is `D11 T15 s1` (not `D10 T13`); Phase 5 now carries the memory work of focus plan section 8, which was missing; Phase 9 now carries focus plan sections 5 to 7; the smoke matrix has fixed legs, so 4 and 8 CPU boots are extra runs or new legs.

## Contents

- [Execution status (2026-12-21)](#execution-status-2026-12-21)
- [The standard gate (runs at the end of every phase)](#the-standard-gate-runs-at-the-end-of-every-phase)
- [Compatibility contracts to watch](#compatibility-contracts-to-watch)
- [Phase 0: Environment and baseline](#phase-0-environment-and-baseline)
- [Phase 1: Stabilise the fork's ISO work](#phase-1-stabilise-the-forks-iso-work)
- [Phase 2: Kernel ceiling and real-hardware sign-off](#phase-2-kernel-ceiling-and-real-hardware-sign-off)
- [Phase 3: Object manager, handles, security tokens and file APIs](#phase-3-object-manager-handles-security-tokens-and-file-apis)
- [Phase 4: First-use desktop fixes](#phase-4-first-use-desktop-fixes)
- [Phase 5: Scheduler, SMP and memory](#phase-5-scheduler-smp-and-memory)
- [Phase 6: Storage and filesystem completion](#phase-6-storage-and-filesystem-completion)
- [Phase 7: Networking: TCP, sockets, DNS, Winsock](#phase-7-networking-tcp-sockets-dns-winsock)
- [Phase 8: Real-hardware drivers](#phase-8-real-hardware-drivers)
- [Phase 9: Windows 11 desktop base and SDK import](#phase-9-windows-11-desktop-base-and-sdk-import)
- [Phase 10: Installer and release](#phase-10-installer-and-release)
- [Phase 11: Apps, Linux compatibility, ports and hardening](#phase-11-apps-linux-compatibility-ports-and-hardening)
- [Skills for the remaining phases](#skills-for-the-remaining-phases)
- [Phase summary](#phase-summary)

## The standard gate (runs at the end of every phase)

Every phase ends with this gate on top of its own checks. A phase is not done while any line fails. Run from WSL in a clone with LF line endings (see Phase 0).

### Stability

| Check | Command | Pass when |
| --- | --- | --- |
| Clean build | `bash scripts/build.sh clean` | `tail -1 build/build.log` is `=== BUILD OK ===`, no new warnings |
| Unit suites | `bash scripts/test.sh` | 0 failures; suite and assertion counts not lower than the last phase's baseline |
| CI parity | `CI_PARITY=1 bash scripts/test.sh` | Same result as CI will report (distro QEMU, forced TCG) |
| Boot matrix | `bash scripts/test-smoke-matrix.sh` | Every leg passes: TCG and KVM at 1 and 2 CPUs plus the control legs |
| Repeat boots | `bash scripts/test-smoke.sh` 10 times in a row | 10 of 10 pass. Catches races that pass once. |
| Static analysis | `bash scripts/static-analysis.sh` | No new findings in changed kernel and loader sources |
| Host fuzzing | `bash tools/fuzz/run.sh` | No crash in any parser target touched in the phase |
| CI on GitHub | push, then check the Actions tab | `build.yml`, `todo-graph.yml` and `pages.yml` green on the phase's last commit |

### Incompatibility

| Check | Command | Pass when |
| --- | --- | --- |
| User ABI contract | `python3 scripts/gen-user-abi.py --check` and `make check-abi` | No drift. Any change to `abi/generated/abi_contract.h` is deliberate and listed in the phase notes. |
| `boot_info` handoff | `bash tools/boot-info-manifest/compare.sh` (run by `build.sh`) | Kernel and loader mirror agree. A `BOOT_INFO_VERSION` bump (now 26) is made in both headers together. |
| Old disk image | Boot the previous phase's `build/system-disk.img` with the new kernel and loader on the ESP | Boots to `C:\>`, IXFS and registry mount, settings from before are still there |
| Roadmap and docs | `python3 scripts/todo-plan.py --check`, `python3 scripts/site/build.py --check`, `bash scripts/lint.sh` | All clean. No dead links, no stale generated counts. |
| Upstream | `git fetch upstream && git rebase upstream/main` on a test branch | Rebases without conflicts, or every conflict is resolved and the full gate re-run |

## Compatibility contracts to watch

These are the interfaces whose change breaks something that already exists. A phase that touches one must say so and must pass the matching check.

| Contract | Where | Current version | Breaks if changed carelessly |
| --- | --- | --- | --- |
| `boot_info` handoff | `include/kernel/boot_info.h`, `src/boot/uefi/boot_info_mirror.h` | `BOOT_INFO_VERSION 26` | Kernel halts with "boot_info: bad header" when loader and kernel differ |
| User ABI and SSDT numbers | `abi/generated/abi_contract.h`, `scripts/gen-user-abi.py` | generated | Programs built earlier call the wrong service |
| User SSDT allowlist | `SSDT_USER_ALLOWLIST` in `scripts/gen-user-abi.py` | 4 registry calls added by the fork | Opening a call to ring 3 is a security change, not only an ABI change |
| IXFS on-disk format | `include/kernel/fs/ixfs.h` | `IXFS_VERSION 2` | Existing system disks fail to mount |
| Registry hive and journal | `include/registry.h` | `HIVE_VERSION 2`, `HIVE_LOG_VERSION 1` | Settings are lost or recovery picks the wrong copy |
| A/B boot slots and boot store | `docs/boot/ab-boot-rollback.md` | - | Rollback stops working; a bad update cannot be undone |
| Hybrid ISO layout | `tools/hybrid-iso/hybrid_iso.py` | - | The same file stops booting as a CD or as a disk |
| ISO profile and `setup.ini` | `tools/iso-studio/iso_profile.py`, `user/setup.c` | `version` key in `setup.ini` | Profiles saved by an older ISO Studio stop building |
| Program formats | PE32+ (native), EIF (frozen), ELF (Linux compat) | - | Programs already built stop loading |
| Design tokens | `docs/design/tokens.json` to `include/desktop/theme_tokens.h` | generated | Themes and the shell render wrongly |

## Phase 0: Environment and baseline

**Goal:** a working build host, CI on the fork, and recorded baseline numbers that later phases are compared with.

**Work**
- Clone into WSL's own filesystem (for example `~/impossible-os`) or keep `core.autocrlf=false` in this clone. Optionally add `*.sh text eol=lf` and `Makefile text eol=lf` to `.gitattributes`.
- `bash scripts/setup.sh`, then `bash scripts/setup.sh --verify`.
- `bash scripts/install-hooks.sh` so the lint, counts and README sync run on commit.
- Turn on GitHub Actions for `SannyGrooves/impossible-os`.
- Add the upstream remote: `git remote add upstream https://github.com/rizonesoft/impossible-os`.
- Keep other clones out of this repository's tree (an `SDK/` clone appeared here on 2026-12-21). If one must stay, list it in `.git/info/exclude` (local, not committed) so `git add -A` cannot pick it up.
- Commit the `.md` fixes from report.md, and regenerate `CHANGELOG.md` (`bash scripts/generate-changelog.sh`) and the README counts (`python3 scripts/site/build.py --sync`).

**Stability check**
- The full standard gate passes on the current `main` as it is.
- Record the baseline in this file (or a `baseline.md`): unit suite count, assertion count, smoke-matrix legs passed, boot time from `build/serial.log`, kernel image size.
- If anything fails here, it is a pre-existing failure: write it down and fix it before Phase 1, or the later phases cannot tell new breakage from old.

**Incompatibility check**
- `git diff upstream/main --stat` shows only the fork's ISO commits and the `.md` fixes.
- A disk image built now boots, and the same image boots again after a second `bash scripts/build.sh` (reproducible).

**Exit:** green CI on the fork, a recorded baseline, a clean working tree.

## Phase 1: Stabilise the fork's ISO work

**Goal:** the ISO builder and ISO Studio are safe, reviewed and verified, so they can be kept, offered upstream or built on.

**Work**
- **Registry access (report item 4):** take `NtCreateKey`, `NtOpenKey`, `NtSetValueKey` and `NtFlushKey` off the general user allowlist. Until Phase 3 brings access tokens, allow them only to `setup.exe` running in first-boot mode (for example a kernel-side check on the image path and a one-shot first-boot flag), or move first-boot setup to a kernel-trusted path.
- **`cmd.exe` start cost:** read an "applied" value (`HKLM\SOFTWARE\Impossible\Setup`) and skip `setup.exe` when it is set, or start setup once from init instead of from every `cmd.exe`.
- **ISO Studio:** reject requests whose `Host` is not `127.0.0.1:<port>` or `localhost:<port>` (DNS-rebinding fix).
- Run the project's review passes on both commits (`.claude/skills/three-pass-review.md`) and stamp their roadmap sections (`D15 T02 s9`, `D10 T11 s1`), or record why they stay unstamped.
- Decide whether these changes go upstream. Upstream works on `main` without pull requests, so offering them means an issue or a patch, not a PR.

**Stability check**
- `bash scripts/test-iso-boot.sh` passes both legs (CD reaches `Boot complete in`, disk reaches `C:\>`), 5 runs in a row.
- `bash scripts/test-iso-profile.sh` passes the first-boot leg: settings applied, restart, setup does not run again on the second boot.
- `python3 tools/hybrid-iso/test_hybrid_iso.py` and `python3 tools/iso-studio/test_iso_profile.py` pass.
- An ISO with an empty profile boots exactly like one without a profile.
- A profile whose installer fails or hangs: setup records the failure and the system still reaches the desktop.

**Incompatibility check**
- New negative test: an ordinary user program calling `NtSetValueKey` on `HKLM` is refused. The test must fail before the fix and pass after it.
- `gen-user-abi.py --check` shows the allowlist change and nothing else. SSDT numbers do not move.
- `bootimg.py inspect` on a new ISO lists the same GPT partitions as `build/system-disk.img`. Every byte owned by the GPT is unchanged.
- A profile saved by the current ISO Studio still builds after the changes (`setup.ini` `version` honoured).
- A system without `setup.exe` or without a plan boots silently, with no error on the console.

**Exit:** the fork's work is reviewed, the registry hole is closed, CI is green.

## Phase 2: Kernel ceiling and real-hardware sign-off

**Goal:** finish the higher-half relocation so the kernel can grow, and prove the new memory layout on real CPUs.

**Work (focus plan section 1)**
- `D02 T33 s7` Retire the `0x800000` user base ceiling and BSS guard.
- `D02 T33 s19` Page-table entries and CR3 as distinct types.
- `D02 T33 s20` Review follow-up: linker VMA/LMA split.
- `D02 T33 s11` Unpark the ceiling-stalled kernel queue, and the sections held back by it (focus plan section 2: `D01 T27 s9`, `D10 T07 s5`, `D00 T06 s62`, `D00 T06 s63`).
- Registry follow-ups: `D02 T35 s8`, `s10`, `s11`, `D02 T14 s18`.
- The two waiting bare-metal boots in `overnight-todo.md` (TODO-33 sections 3 and 4).

**Stability check**
- Standard gate, plus extra boots of the same image at `-smp 4` under KVM and TCG. The smoke matrix has fixed legs (1 and 2 CPUs), so these are run by hand with `bash scripts/run-qemu.sh` or added as matrix legs in the same phase.
- Real hardware, serial console attached:
  - Single CPU: the log shows POST codes `0xB066`, `0xB068`, `0xB069`, `HHDM: direct map verified`, `0xB067`, then `[PHASE0]`.
  - 2 or more CPUs: one `AP N high:` line per CPU, with RSP, GS_BASE and IST at `0xFFFF...` addresses, and a summary saying every CPU is online.
- At least one Intel and one AMD machine. WHPX (`scripts/machines/run-qemu.ps1 -Accel whpx -Headless`) and VirtualBox once each.
- A kernel grown past the old ceiling (for example a test build with a large static pool) still boots and runs user programs.
- Registry: 100 save and power-cut cycles in the test harness lose no committed value.

**Incompatibility check**
- User programs built before the ceiling move still load and run. The user image window and `MM_USER_END` changes must be read only through `include/kernel/mm/memmap.h`.
- `tools/memmap-check/check.sh` passes (catches the window-end wrap clang does not report).
- If `boot_info` changes, `BOOT_INFO_VERSION` goes to 27 in both headers, and the old-loader-with-new-kernel case halts cleanly with the "bad header" message rather than crashing.
- A system disk with a version 2 hive and journals from Phase 1 opens and keeps its settings.

**Exit:** the ceiling is gone, real hardware is signed off, no older image or program broke.

## Phase 3: Object manager, handles, security tokens and file APIs

**Goal:** the Win32 plumbing every later program needs, including access checks, so the registry and files can be protected properly.

**Work (focus plan section 1, open rows)**
- `D02 T05 s1` `OBJECT_HEADER` and `OBJECT_TYPE`; `D02 T05 s3` per-process handle table; `D02 T05 s9` `NtClose`, `NtDuplicateObject`, `NtQueryObject`.
- `D02 T15 s4` `ACCESS_TOKEN` object, then registry and file access checks.
- `D02 T12 s6` `NtCreateFile`, `NtOpenFile`, `NtReadFile`, `NtWriteFile`; `D02 T12 s3` INT 0x2E path; review follow-ups `D02 T12 s36` to `s42`, `s47`.
- File semantics: `D05 T06 s1`, `s3` (case-insensitive paths), `D05 T04 s19` (share access, attributes), `s20` (byte-range locks), `s27` (long paths), `s23`, `s26`, `D02 T12 s45`, `s46`.
- Once tokens exist, replace Phase 1's interim registry rule with a real access check.

**Stability check**
- Standard gate; the `ob`, `security`, `fs` and `abi` suites (`make test-ob test-security test-fs test-abi`) pass, with new tests for every new service.
- Handle stress: open and close 1 million handles across several processes and CPUs. No leak (handle count and `kmalloc` statistics return to the start value), no crash.
- Process exit with open handles releases everything; checked with the leak detector.
- File stress on FAT32 and IXFS: concurrent create, rename, delete, lock and unlock from 4 CPUs for 10 minutes, then a clean mount check.

**Incompatibility check**
- Every SSDT service keeps its number. New services take new numbers; `gen-user-abi.py --check` lists exactly the added ones.
- Programs built before Phase 3 (`cmd.exe`, `sysinfo.exe`, the `test_*.exe` set) run unchanged.
- Paths that worked before still work: `C:\Impossible\System32\...` with any letter case, and short names.
- First-boot setup from Phase 1 still applies a profile under the new access checks.
- Results compared with Windows 11 for the same calls (status codes, share-mode conflicts, lock behaviour), using the parity notes in each roadmap file.

**Exit:** handles, tokens and the NT file services work and are tested; access checks protect the registry.

## Phase 4: First-use desktop fixes

**Goal:** the problems public testers hit first (keyboard, focus, terminal, window buttons, responsiveness) are fixed, and the demo image has a gate.

**Work (focus plan section 3, first rows)**
- `D06 T03 s2`, `s6` key event pipeline; `s3` focus and Tab navigation; `s5` bare-metal input bugs.
- `D09 T08 s1` terminal cell grid.
- `D08 T08 s1`, `s13` minimize, maximize, restore; `s8` compositor performance; `s9` responsiveness; `s11` frozen apps never freeze others; `s12` the window in use comes first.
- `D01 T24 s17` crash screen writes its report to `X:`.
- `D15 T04 s9` demo image functional gate.

**Stability check**
- Standard gate; `make test-desktop` and `make test-visual` (visual regression against stored screenshots) pass.
- Scripted input run (`scripts/qemu-input.sh`): type in the terminal, Tab through controls, minimize, maximize and restore every window type, 30 minutes without a hang.
- A program that stops responding does not stop the taskbar, the Start menu or other windows.
- Frame time measured before and after (compositor statistics): no regression, and the compositor-performance target in `D08 T08 s8` met.
- Real hardware: PS/2 and USB keyboards and mice on at least two machines (the "bare-metal input bugs" section exists because emulators hid these).

**Incompatibility check**
- Existing desktop programs and the terminal keep working with the new key event struct; any change to it is versioned in the ABI.
- Design tokens unchanged, or regenerated with `scripts/site/gen_theme_header.py` and the visual baseline updated on purpose.
- A demo image from Phase 3 and from Phase 4 show the same desktop layout apart from the intended fixes.

**Exit:** a tester can type, switch windows and use the terminal without hitting the known first-use bugs; the demo gate is live.

## Phase 5: Scheduler, SMP and memory

**Goal:** a scheduler and SMP layer that scale beyond the current flat round-robin.

**Work (focus plan section 3, remaining rows)**
- `D03 T06 s1`, `s17` 40-level priority queues with O(1) dequeue; `s2` priority aging; `s3` CFS weights; `s15` lost-wakeup locking; `s16`, `s19` FPU state per thread; `s6` CPU affinity; `s8` tick calibration; `s18` termination lifecycle.
- `D02 T08 s23` accurate timer calibration.
- `D03 T07 s8` `READ_ONCE`/`WRITE_ONCE`; `s1` atomics audit; `s9` CPU feature intersection; `s3` per-CPU run queues; `s6` per-CPU RCU; `s4` work stealing.
- `D04 T02 s7` interrupts spread across processors.
- Memory (focus plan section 8): demand paging and commit charge (`D03 T01 s3`, `s15`, `s14`, `s17`), memory pressure and the pagefile manager (`D03 T03 s2`, `D03 T04 s1` to `s5`), the growable-heap follow-ups (`D03 T03 s16`, `s17`), SLAB and per-CPU page caches (`D03 T03 s4`, `s18`), vmalloc (`D03 T03 s3`), huge pages, compaction, compressed memory and COW `fork()` (`D03 T05 s2`, `s12`, `s8`, `s1`), and the benchmark against Linux (`D03 T03 s19`).

**Stability check**
- Standard gate, plus boots at 4 and 8 CPUs (`MAX_CPUS` is 16) on both KVM and TCG (TCG catches timing races KVM hides). Add these as smoke-matrix legs in this phase so they run on every later change.
- Memory: the Linux comparison benchmark (`D03 T03 s19`) on the same machine before and after; demand paging and commit charge refuse over-commit cleanly; a memory-pressure test fills RAM, compresses, pages out and recovers with the foreground window still responsive.
- `make test-sched test-ipc` pass, 20 runs in a row with no failure (scheduler bugs are often intermittent).
- 24-hour soak on QEMU with mixed load (compute, I/O, IPC, desktop) and on one real multi-core machine: no hang, no lost wakeup, no watchdog fire.
- FPU and SIMD state survives thread switches: a test that runs floating-point work in many threads and checks results.
- Latency measured: a high-priority thread runs within its target while low-priority work saturates every CPU.

**Incompatibility check**
- The documented guarantee "a `while (!cond) yield()` loop does not starve sibling threads" (CLAUDE.md, Safety Gates) still holds, or every caller that relies on it is changed in the same phase.
- Win32 priority classes and thread priorities map to the new levels as Windows 11 does; `SetThreadPriority` and `SetThreadAffinityMask` results match.
- CPU counts: live and present counts are used as documented; sparse CPU slots still work (test with a CPU parked).
- Every earlier program and test still runs with the same results, only faster or fairer.

**Exit:** the new scheduler and per-CPU queues are the default and survive the soak.

## Phase 6: Storage and filesystem completion

**Goal:** the storage stack covers what a real installation and real users need.

**Work**
- The rest of FAT32 and VFS hardening (`D05 T04`), Win32 file I/O (`D05 T05`).
- NTFS read support first, then write (`05-storage-filesystems`), behind feature flags.
- Optical media: the auto-probe chain and its item "Disk-primary hybrid root from a CD" (`D05 T11 s6`), so a hybrid ISO booted as a CD gets a read-only `C:`.
- ext4 read support if wanted, written from scratch (`lwext4` is GPL-2.0 only and cannot be used).
- NVMe breadth and the ATA boot probe reset timing (`D04 T13 s12`).

**Stability check**
- Standard gate; `make test-fs test-storage test-disks` and `bash scripts/test-fs.sh` pass.
- Power-cut testing: kill QEMU during heavy writes 100 times; every mount afterwards succeeds and checks clean.
- Images made by Windows (`scripts/make-ntfs-test.sh`) and by Linux tools mount, read and compare byte for byte with the source files.
- `bash scripts/test-iso-boot.sh` CD leg now also reaches `C:\>`.
- Throughput measured with the disk benchmark (`D05 T14`): no regression against the Phase 0 baseline.

**Incompatibility check**
- IXFS stays at version 2, or a version 3 mounts version 2 volumes and upgrades them only on request, with a tested downgrade path or a clear refusal.
- A disk written by Impossible OS (FAT32, and NTFS once writing exists) is read without errors by Windows 11 `chkdsk` and Linux `fsck.vfat`/`ntfsfix`.
- A/B slots and the boot store still work after the storage changes (boot slot A, update slot B, roll back).

**Exit:** NTFS reads, optical boot reaches `C:`, and no filesystem loses data under power cuts.

## Phase 7: Networking: TCP, sockets, DNS, Winsock

**Goal:** programs can talk to the network the Windows way.

**Work (`07-networking`)**
- TCP (connection state, retransmission, congestion control), then a socket layer.
- DNS resolver, NTP time sync, the network status service.
- `ws2_32.dll` Winsock surface, replacing the stubs.
- A second NIC driver (VirtIO-net or Intel e1000) beside RTL8139.
- TLS through the vendored Mbed TLS once TCP is solid.

**Stability check**
- Standard gate with network tests attached to the QEMU user network and a bridged network.
- Long transfers (1 GB) with injected loss, delay and reordering (`tc netem` on the host): data arrives complete and the checksums match.
- 1,000 short connections a minute for an hour: no leaked sockets or memory.
- A fuzzer over the packet parsers (Ethernet, IPv4, TCP, UDP, DNS) in `tools/fuzz/` runs clean.
- DHCP renew and link down/up while connections are open: the system recovers.

**Incompatibility check**
- Wire behaviour checked against real peers: Windows 11 and Linux hosts, captured with Wireshark, no protocol violations (RFC 9293 for TCP).
- Winsock calls return the same results and error codes as Windows 11 for the same programs.
- Existing UDP and DHCP behaviour unchanged.
- Security: no open listening port by default; a scan of a fresh install shows nothing listening.

**Exit:** TCP, DNS and Winsock work against real Windows and Linux peers and survive loss.

## Phase 8: Real-hardware drivers

**Goal:** the drivers needed to run on ordinary PCs and laptops.

**Work (`04-drivers-hardware`)**
- USB: xHCI, then HID (keyboard, mouse) and mass storage.
- GPU: a modesetting driver for at least one common family, beyond the GOP framebuffer.
- Audio: HD Audio.
- Power: ACPI battery, lid and sleep states.
- The kernel module system (`D04 T05`) so drivers can load at run time.

**Stability check**
- Standard gate, plus the driver certification matrix (`D04 T25`): every driver on every machine in the matrix.
- Hot-plug: USB devices plugged and unplugged 100 times while in use; no crash, no leak.
- Sleep and resume 50 times on a laptop; devices work afterwards.
- A driver that fails to start does not stop the boot; the system reaches the desktop with that device missing.

**Incompatibility check**
- Machines that booted before Phase 8 still boot: the new drivers must not break the GOP framebuffer, PS/2 input or AHCI paths they replace.
- Driver load order and the boot-critical set do not change the boot on machines without the new hardware.
- Licences: any vendored driver code passes the licence gate in CLAUDE.md (no GPL-2.0-only), with rows in `src/libs/PROVENANCE.md` and `CREDITS.md`.

**Exit:** the certification matrix is green for the target machines.

## Phase 9: Windows 11 desktop base and SDK import

**Goal:** the desktop's building blocks match the design system, and programs built with Impossible SDK run here.

**Work (focus plan sections 4 to 7, then `08-graphics-ui` and `09-desktop-shell`)**
- Brand and icon contracts: `D08 T01 s11` to `s17`.
- `D08 T07 s7` accessibility node tree; `D09 T02 s1` file type to app mapping.
- The UI framework engines and component library (`D08 T18`, `D08 T19`), the Windows 11 parity inventory (`D08 T17`).
- The Impossible SDK import at a pinned commit (`D11 T15 s1`, recorded in `todo/imports.json`).
- The desktop in the picture (focus plan section 7): window decorations, wallpaper, desktop icons, taskbar window list and pinned apps, animations, Start menu and search, system tray, clock and time zones.
- Shell apps: File Explorer, Settings, Task Manager.

**Stability check**
- Standard gate; `make test-desktop test-visual test-wcag` pass.
- Every imported SDK program starts, runs its own smoke test, and closes without leaking.
- Visual regression against the design mockup (impossibleos.co/design) and the stored baselines.
- Accessibility: keyboard-only use of every shell app; the WCAG test passes.

**Incompatibility check**
- The SDK import is pinned to one commit and reviewed as an import (CLAUDE.md, Vendor-First Evaluation). `python3 scripts/imports.py` reports no drift.
- Programs built for Windows with the SDK and the same programs built here behave the same.
- The icons and brand art in the build are original or licensed for redistribution.
- Themes saved by ISO Studio (Phase 1) still apply.

**Exit:** the desktop base matches the design system and SDK programs run.

## Phase 10: Installer and release

**Goal:** a user can install Impossible OS from the ISO onto a disk, update it and roll back.

**Work (`15-installer-release`, `10-platform-services`)**
- The installer in `src/installer/` (empty today): disk selection, partitioning, format, copy, boot entry, handoff to first-boot setup.
- Unattended install (`D15 T02`), built on ISO Studio's profile.
- Signed releases and Secure Boot through the shim once the Microsoft CA transition settles.
- Update and rollback through the A/B slots.
- Release images (`scripts/release/`) with the weekly demo gate.

**Stability check**
- Standard gate plus the release checks: `bash scripts/check-release-image-binding.sh`, `bash scripts/check-release-symbols.sh`, `python3 scripts/release-flavor-check.py`, `bash scripts/test-secureboot-smoke.sh`.
- Install on QEMU, VirtualBox, WHPX and two real machines: from the ISO to the desktop with no manual step in unattended mode.
- Interrupted install (power off mid-copy): the target disk is left unbootable but recoverable, and the installer can start again.
- Update then roll back 20 times: every boot reaches the desktop.

**Incompatibility check**
- An installed system from the previous release updates in place and keeps its files and settings.
- Dual boot: installing beside Windows 11 and Linux keeps their boot entries and partitions intact.
- Secure Boot on: the signed chain boots; with a revoked or wrong signature the firmware refuses it.
- The release image reproduces byte for byte from the same commit (`SOURCE_DATE_EPOCH`).

**Exit:** a first public release candidate.

## Phase 11: Apps, Linux compatibility, ports and hardening

**Goal:** the long tail after the release candidate.

**Work**
- Built-in apps (`11-apps`), command line tools, accessories (`13-tools-accessories`).
- Linux binary compatibility layer (`D10 T10`).
- ARM64 port and the architecture abstraction layer (`16-architecture-ports`).
- Polish and hardening (`17-polish-hardening`), security hardening (SMEP, SMAP, KASLR, CET), performance tuning.

**Stability check**
- Standard gate on every supported architecture.
- Fuzzing of every parser of untrusted input, run for hours per release.
- 7-day soak on real hardware with daily use.

**Incompatibility check**
- Linux binaries: a set of static and dynamic test programs runs with the same output as on Linux.
- Hardening features cause no regression in any earlier test; any program they break is listed and fixed or given a documented compatibility switch.
- The x86-64 build is unchanged by the port (same `boot_info`, same ABI).

**Exit:** ongoing.

## Skills for the remaining phases

Claude Code skills that help with this work. Two sets exist.

**Already in the repository (`.claude/skills/`, 32 skills).** These carry the project's own workflow: `implement-todo-section`, `review-todo-section`, `kernel-code-quality`, `boot-code-quality`, `debug-session`, `diagnose-serial-log`, `implement-unit-tests`, `audit-ssdt`, `implement-ssdt-range` and the rest. Note that the review skills dispatch Codex ("Astra") and the run uses Heliograph and Conclave, which are upstream's own machines; without them, use the review and debugging skills below instead.

**Installed from skills.sh on 2026-12-21** into `~/.claude/skills` (user level, so they work in every project and do not touch the repository's own skill catalog, which its lint checks). Sources: `mohitmishra786/low-level-dev-skills` (MIT), `obra/superpowers`, `trailofbits/skills`, `getsentry/skills`, `wshobson/agents`. All passed the skills.sh audit check at install; all are instructions only apart from one small helper script in `systematic-debugging`.

| Phase | Skills |
| --- | --- |
| Every phase | `systematic-debugging`, `test-driven-development`, `verification-before-completion`, `requesting-code-review`, `receiving-code-review`, `gdb`, `qemu-kvm`, `qemu-for-kernel-development`, `clang`, `make`, `static-analysis`, `sanitizers`, `bash-defensive-patterns` |
| 0 Environment | `make`, `clang`, `llvm`, `bash-defensive-patterns` |
| 1 ISO work | `security-review`, `fuzzing`, `fuzzing-dictionary` (ISO and profile parsers) |
| 2 Kernel ceiling | `os-dev-scratch`, `virtual-memory-paging-and-tlb`, `linker-scripts`, `elf-inspection`, `dwarf-debug-format`, `assembly-x86`, `abi-and-calling-conventions`, `kernel-memory-management`, `uart-serial-baremetal` (serial console on real hardware) |
| 3 Objects, tokens, files | `kernel-internals`, `kernel-security`, `memory-safe-c-cpp`, `security-review`, `kernel-testing` |
| 4 Desktop fixes | `cpu-cache-opt`, `simd-intrinsics` (compositor), `concurrency-debugging` |
| 5 Scheduler and SMP | `kernel-concurrency`, `memory-model`, `memory-hierarchy-and-caches`, `concurrency-debugging`, `kernel-debugging`, `kernel-debugging-advanced` |
| 6 Storage | `fuzzing`, `fuzzing-dictionary`, `fuzzing-obstacles` (filesystem parsers behind checksums), `dma-baremetal` |
| 7 Networking | `fuzzing`, `fuzzing-dictionary` (packet parsers), `security-review` |
| 8 Drivers | `device-drivers`, `mmio-and-bit-manipulation`, `dma-baremetal`, `interrupts-and-exceptions-baremetal`, `datasheet-and-refmanual-reading`, `hypervisor-internals` |
| 10 Installer and release | `binary-hardening`, `security-review`, `elf-inspection` |
| 11 Ports and hardening | `assembly-arm`, `binary-hardening`, `kernel-security`, `memory-safe-c-cpp` |

Several of these are written for Linux or for microcontrollers (for example `device-drivers` uses the Linux driver model, `interrupts-and-exceptions-baremetal` uses Cortex-M). They still help with the concepts, but the project's own rules in `CLAUDE.md` and `docs/` win where they disagree.

**Gaps: no good skill exists on skills.sh (searched 2026-12-21)** for UEFI firmware development, Windows NT and Win32 internals, a TCP/IP stack, NTFS or other filesystem implementation, USB/xHCI, ACPI, or compositor and GPU driver work. For those phases, rely on the project's own `docs/` and `specs/`, the roadmap files, and the upstream specifications (UEFI, ACPI, USB, RFCs, Intel and AMD manuals). A project skill can be written for any of them with `npx skills init` once a phase starts.

## Phase summary

| Phase | Delivers | Key stability check | Key incompatibility check |
| --- | --- | --- | --- |
| 0 | Build host, CI, baseline | Standard gate green on current `main` | Fork differs from upstream only by its own commits |
| 1 | Safe, reviewed ISO work | ISO boots as CD and disk 5 times; first boot applies once | Ordinary programs cannot write `HKLM`; SSDT numbers unchanged |
| 2 | Kernel ceiling gone, bare metal signed off | Real-hardware boots at 1 and 2+ CPUs; 4-CPU matrix | Old programs and hives still work; `boot_info` bump handled |
| 3 | Handles, tokens, NT file APIs | 1 M handle stress; 10-minute file stress | No SSDT renumbering; old programs run; Windows-matching results |
| 4 | First-use desktop fixes | 30-minute scripted input; visual regression | Key event and tokens versioned; demo layout unchanged |
| 5 | New scheduler, per-CPU queues, memory manager | 24-hour soak; 1 to 8 CPUs; 20 runs; memory pressure | Yield guarantee kept; Win32 priorities match; commit charge matches Windows |
| 6 | Storage completion, NTFS, optical root | 100 power cuts; ISO CD reaches `C:` | IXFS v2 still mounts; Windows and Linux check our disks clean |
| 7 | TCP, DNS, Winsock | Loss and reorder transfers; packet fuzzing | Wire behaviour against real peers; Winsock error codes |
| 8 | USB, GPU, audio, power drivers | Certification matrix; hot-plug; sleep | Older machines still boot; licence gate |
| 9 | Desktop base, SDK import | Visual and WCAG tests; SDK programs run | Pinned, reviewed import; ISO Studio themes apply |
| 10 | Installer and release | Install on 5 targets; update and rollback | In-place update; dual boot; reproducible image |
| 11 | Apps, Linux compat, ports, hardening | 7-day soak; long fuzzing | Linux binaries match; x86-64 unchanged by the port |
