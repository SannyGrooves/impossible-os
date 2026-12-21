# Impossible OS: codebase report

Date: 2026-12-21. Clone: `SannyGrooves/impossible-os` at `c82352238` (fork of `rizonesoft/impossible-os`, 4 commits ahead, 0 behind).

## Summary

Impossible OS is a from-scratch x86-64 OS (custom UEFI bootloader, SMP kernel, compositing desktop, Win32-style native API). It is pre-alpha, aimed at a first public release on 2028-08-08. The repository is very large (about 1.7 M lines in tree, 613 K lines of kernel and OS C/asm, 9,501 commits, almost all by the upstream author and an autonomous "run" that builds the roadmap section by section).

- **Done:** the boot chain, the core kernel, memory management, storage (AHCI, VirtIO, FAT32, IXFS), a basic network stack, the registry, ACPI and a compositing desktop all ship and boot. The higher-half kernel relocation and the registry journaling work are the latest big pieces finished upstream. The fork adds a hybrid ISO builder and "ISO Studio".
- **To do:** most of the roadmap. By checkbox count about 10,000 items are done and 15,600 are open or partly done (39% done), and the open work is concentrated in drivers, networking, the desktop shell, apps, the SDK and ports.
- **To fix:** a Windows checkout breaks every script (line endings, fixed here), the fork's two ISO commits have never run CI or the project's review gate, one of them opens registry writes to every user program, and a few docs had stale links (fixed here).

## How this was checked, and what was not

- Read the root docs, the roadmap index, the focus and weekend plans, `RUN-ISSUES.md`, `overnight-todo.md`, the fork's two commits in full, and parts of `CLAUDE.md`.
- Counted roadmap checkboxes per domain and code markers (`TODO`, `STATUS_NOT_IMPLEMENTED`, `stub`) across `src/`, `include/` and `user/`.
- Ran my own link checker over all 731 `.md` files (file links and heading anchors).
- Compared the fork with upstream and read the fork's GitHub Actions history through the public API.
- **Not done:** no kernel build and no kernel tests. WSL (Ubuntu 24.04 and 26.04) is installed but has no `clang-19`, `lld`, `nasm` or `make`, and installing them needs a sudo password. See "Next steps" for the commands.
- **Host checks run later the same day (in WSL):** `todo-plan.py --check` passes; `site/build.py --check` passes (243/243 roadmap files documented, seven feature-card freshness warnings); the ISO Studio tests pass (17, one skipped); `gen-user-abi.py --check` needs `make` and did not run; the hybrid ISO test skips without its tools.

## What is done

### Shipped features (from the README, consistent with the roadmap)

| Area | State |
| --- | --- |
| Custom UEFI bootloader (PE/COFF, versioned `boot_info` ABI, A/B rollback, boot menu) | Shipped |
| 64-bit SMP kernel (long mode, APIC timers, per-CPU data, guard-paged stacks, kernel SEH) | Shipped |
| Preemptive multitasking (flat round-robin, mutexes, semaphores, seqlocks) | Shipped |
| Virtual memory (4-level paging, swap/pagefile, mmap, clock replacement) | Shipped |
| Storage (AHCI and VirtIO with DMA, GPT/MBR, FAT32, IXFS, VFS) | Shipped |
| Compositing desktop (dirty rects, acrylic/mica, shadows, TrueType) | Shipped |
| Networking (RTL8139, Ethernet, ARP, IPv4, ICMP, UDP, DHCP) | Shipped |
| Win32 registry with disk persistence | Shipped |
| ACPI (vendored ACPICA) | Shipped |
| Secure Boot (shim chain-loading), TPM measured boot, Win32 API surface, Windows 11 shell | In progress |
| NTFS, TCP, USB | Planned |

### Recently finished upstream (focus plan, sections 0 and 1)

- Higher-half kernel relocation: direct map, linker VMA/LMA split, high descriptor tables and AP startup, high `boot_info`/framebuffer handoff, per-process PML4 (kernel high and shared, user low and private), seven BSS reclamation passes.
- Native API: per-service SSDT argument counts, native signatures for the file services, file names in every script, volume facts from the volume.
- FAT32: no blocking I/O under the volume lock, rename recovery, long names in every script.
- Registry: syscalls, SMP synchronization, settings that survive a restart, grouped writes, hive recovery that proves each copy, two alternating journals.

### Added by this fork (2 commits, merged through PR 1 and PR 2 on 2026-12-21)

- `627f742fc` **Hybrid ISO builder** (`make iso`, `bash scripts/build.sh iso`, `scripts/make-iso.sh`, `tools/hybrid-iso/hybrid_iso.py`): one file that boots as a UEFI CD (kernel only) and, written to USB or attached as a disk, as the full system to `C:\>`. Commit message reports both QEMU boot legs passing and 11 host tests.
- `ac77f903e` **ISO Studio** (`bash scripts/iso-studio.sh`): a local web page that edits an install profile (apps, theme, icons, default apps, power, audio, registry, environment) and bakes it into the ISO; `user/setup.c` (`setup.exe /firstboot`) applies it on first boot. Also changes the kernel (`SYS_EXEC` accepts full paths) and the user SSDT allowlist (registry create/open/set/flush). Commit message reports 13 host tests and a two-boot first-boot test.

## What remains to be done

### Roadmap status by domain (checkbox counts in `todo/`)

`[x]` done, `[ ]` open, `[/]` partly done or parked. Caveat: much finished work was moved out of checklists into `docs/` ("doc-converted"), so low numbers in some domains (drivers, for example) understate what ships.

| Domain | Done | Open | Partial | Done % |
| --- | ---: | ---: | ---: | ---: |
| 00 Infrastructure | 2,872 | 169 | 244 | 87% |
| 01 Boot platform | 2,258 | 511 | 382 | 71% |
| 02 Kernel core | 3,979 | 1,776 | 1,175 | 57% |
| 03 Memory and concurrency | 115 | 1,218 | 324 | 6% |
| 04 Drivers and hardware | 7 | 1,608 | 1 | 0% |
| 05 Storage and filesystems | 300 | 1,239 | 2 | 19% |
| 06 Desktop foundation | 10 | 83 | 74 | 5% |
| 07 Networking | 11 | 739 | 12 | 1% |
| 08 Graphics and UI | 325 | 1,686 | 158 | 14% |
| 09 Desktop shell | 27 | 891 | 15 | 2% |
| 10 Platform services | 77 | 1,176 | 12 | 6% |
| 11 Apps | 0 | 837 | 9 | 0% |
| 12 User platform SDK | 1 | 465 | 0 | 0% |
| 13 Tools and accessories | 2 | 53 | 0 | 3% |
| 14 Host tools | 62 | 153 | 0 | 28% |
| 15 Installer and release | 7 | 261 | 0 | 2% |
| 16 Architecture ports | 0 | 122 | 0 | 0% |
| 17 Polish and hardening | 0 | 0 | 0 | (empty) |
| 18 Future research | 0 | 244 | 0 | 0% |
| **Total** | **10,056** | **13,243** | **2,408** | **39%** |

Also 244 roadmap files across 19 domains, about 2,600 sections; `RUN-ISSUES.md` measured about 7 sections shipped per day against 1,649 open sections on 2026-11-11.

### The next work in the project's own order (`todo/focus-plan.md`)

1. **Finish the kernel ceiling work:** retire the `0x800000` user base ceiling and BSS guard (D02 T33 section 7), typed page-table entries (section 19), unpark the ceiling-stalled kernel queue (section 11), registry hive save/load cost, one-shot entropy values, review follow-ups.
2. **Win32 object and file plumbing:** `OBJECT_HEADER`/`OBJECT_TYPE`, per-process handle table, `NtClose`/`NtDuplicateObject`/`NtQueryObject`, `NtCreateFile` family, `ACCESS_TOKEN`, INT 0x2E path, case-insensitive paths, share access, byte-range locks, long paths, PE base relocations.
3. **What public testers hit first:** keyboard event pipeline and focus/Tab navigation, bare-metal input bugs, the terminal cell grid, working minimize/maximize/restore, compositor performance and responsiveness, frozen apps never freezing others, the demo-image functional gate.
4. **Scheduler and SMP:** 40-level priority queues with O(1) dequeue, priority aging, CFS weights, lost-wakeup locking, FPU state per thread, CPU affinity, per-CPU run queues, work stealing, interrupt spreading, timer calibration.
5. **Windows 11 desktop base:** icon/cursor and brand-pack contracts, extension-to-app mapping, accessibility node tree, Impossible SDK import and UI framework engines.
6. **Worker hosts** (`todo/weekend-plan.md`): waits for the operator.

### Larger gaps by area

- **Drivers:** USB, NVMe breadth, GPU, audio, Wi-Fi and most real-hardware drivers are open.
- **Networking:** TCP, sockets/Winsock, DNS and NTP are open (only up to UDP/DHCP ships).
- **Storage:** NTFS, ext4 (must be written from scratch: `lwext4` is GPL-2.0), optical media root filesystem.
- **Installer:** `src/installer/` is an empty placeholder; the ISO boots but there is no install wizard yet, and a CD boot has no `C:`.
- **Apps, SDK, ports:** nearly all open.

### Human-only items (`overnight-todo.md`, `todo/RUN-ISSUES.md`)

- Real-hardware boots for the higher-half work: TODO-33 section 3 (single CPU, check POST codes `0xB066`, `0xB068`, `0xB069`, `HHDM: direct map verified`, `0xB067`) and section 4 (2+ CPUs, check `AP N high:` lines). Pending since 2026-12-09/10.
- `docs-release.yml` cannot publish: an upstream repository ruleset forbids creating the `docs-releases` ref and tag (needs the upstream owner).
- Runner issues needing an attended session: transcript growth (~50 MB/day), no heartbeat respawn, no login-expiry alert, six heartbeat review findings.
- Upstream issue 6: the March 2026 demo stops at "Timer: sleeping 1 second" with 2+ CPUs and an AHCI disk (use `-smp 1`).

## What is broken or needs fixing

### 1. A Windows checkout breaks every script (fixed in this clone)

Git on this machine has `core.autocrlf=true`, so the clone had CRLF line endings in every `.sh` and the `Makefile`; bash and make in WSL fail on those. The repository's `.gitattributes` pins LF only for the generated ABI files. I set `core.autocrlf=false` for this repository and re-checked out, so the working tree is LF now. Recommendation: build from WSL's own filesystem (for example `~/impossible-os`), which is also much faster than `/mnt/c`, or add a repo-wide `*.sh text eol=lf` and `Makefile text eol=lf` rule.

### 2. The build toolchain is not installed in WSL

`clang-19`, `ld.lld-19`, `nasm` and `make` are missing in Ubuntu-24.04 (Ubuntu-26.04 has `make` and `mtools` only). Run `bash scripts/setup.sh` in WSL (needs sudo), then `bash scripts/setup.sh --verify`.

### 3. The fork's ISO commits are unverified by CI and by the project's review gate

- GitHub Actions has never run on the fork (0 workflow runs; Actions is off by default on forks), so the ~25 workflows (`build.yml`, lint, todo-graph, pages) never checked commits `627f742fc` and `ac77f903e`.
- Both commits say their roadmap items are "ticked, unstamped (the Astra passes have not run)". Upstream requires every section to pass its review passes before it is stamped, so upstream would not accept these as finished.
- Upstream's `CLAUDE.md` says work goes straight to `main` with no feature branches or pull requests; the fork used PRs. That is fine for a fork, but matters if these changes are offered upstream.

### 4. Security: every user program can now write the registry

`ac77f903e` adds `NtCreateKey`, `NtOpenKey`, `NtSetValueKey` and `NtFlushKey` to the user SSDT allowlist (`scripts/gen-user-abi.py`, `abi/generated/abi_contract.h`) so `setup.exe` can apply settings. The kernel has no access tokens or registry ACLs yet (D02 T15 section 4, `ACCESS_TOKEN Object`, is open), so any ring-3 program can now create and change any key, including `HKLM`. Options: gate these calls to `setup.exe` (or a privileged first-boot context) until access checks exist, or run first-boot setup from a kernel-trusted path.

### 5. Smaller issues in the fork's code

- `user/cmd.c` runs `setup.exe /firstboot` (a fork plus an exec) every time `cmd.exe` starts, for the life of the system. Checking an "applied" registry value in `cmd.exe` first, or starting setup once from init, would remove that cost.
- `tools/iso-studio/studio.py` binds to `127.0.0.1` (good) and checks that `Origin` matches `Host`, but did not check that `Host` is `127.0.0.1`/`localhost`, which left a DNS-rebinding path to its endpoints. **Fixed 2026-12-21** (every request now needs a loopback `Host`; `tools/iso-studio/test_studio_server.py`, 4 tests, 2 of which fail without the fix).
- A hybrid ISO booted as a CD reaches the kernel but has no `C:` (filed upstream in TODO-11-optical-media section 6).

### 6. Code markers

In `src/`, `include/` and `user/`: 1,133 `TODO` comments in 375 files, 467 `stub` mentions in 100 files, 61 `STATUS_NOT_IMPLEMENTED` returns in 20 files, 4 `FIXME`. These match the open roadmap and are expected at this stage.

## Markdown review

731 tracked `.md` files checked: 334 in `docs/`, 270 in `todo/`, 73 in `.claude/`, 26 in `specs/`, 11 at the root.

### Fixed in this clone (not committed)

| File(s) | Change | Why |
| --- | --- | --- |
| `todo/{03,05,07,08,09,10,15,18}-*/INDEX.md` | `../src/...` and similar to `../../src/...` (26 links); `../installer/` to `../../src/installer/` | Links were one level short and pointed inside `todo/` |
| `specs/index.md` | Removed the "Hypervisors / Hyper-V" table (10 links) | Hyper-V support was removed on 2026-03-24 (`87b08b2ab`) and those spec files do not exist |
| `todo/{01,02,04}-*/INDEX.md`, `todo/04-*/TODO-25-*.md` | `GAP-ANALYSIS.md` links turned into a plain note naming the commit | The files were deleted on 2026-04-17 (`4bd64f000`) |
| `todo/03-*/TODO-05-*.md`, `TODO-09-*.md` | `src/kernel/drivers/ahci.c` to `ahci/ahci_core.c` | AHCI was split into a folder |
| `todo/05-*/TODO-04-*.md` | `include/kernel/fs/fat32/fat32_internal.h` to `src/kernel/fs/fat32/fat32_internal.h` | File lives under `src/` |
| `todo/00-infrastructure/TODO-01`, `-02`, `-08`, `-09`, `-12` | 6 broken heading anchors pointed at the current headings | Headings had been renamed (for example "External-Reviewer Contract (Codex)", Copilot retired) |
| `README.md` | Build commands table: added `build.sh iso` and `iso-studio.sh` | The fork's new commands were not listed |
| `README.md`, `CONTRIBUTING.md` | "GitHub Actions `ubuntu-latest`" to `ubuntu-26.04` | Every workflow now runs on `ubuntu-26.04` |

Broken links went from 80 file links and 10 anchors to 38 file links and 3 anchors, and every one left is in the list below. To undo any of it: `git checkout -- <file>`.

### Left as is (intended or historical)

- Placeholder links in `.claude/skills/TEMPLATE.md` and `README.md` (`path`, `shared-helper.md`).
- Links to generated files (`build/...`, `.claude/state/...`, `compile_commands.json`) that exist only after a build or run.
- Links to planned or removed files kept as history in roadmap items (multiboot2/GRUB sources, old hook scripts, `todo-old/`, `lane-test-plan.md`, `TODO-14-ob-namespace-info-files.md`).
- `#L699`-style line anchors in `TODO-07-lsp-mcp-bridge.md` (GitHub supports these on rendered Markdown only in plain view).
- `TODO-08-automation-hardening.md` links `three-pass-review.md#the-second-reviewer`; that heading was removed with the second reviewer on 2026-11-15, so the link is historical.

### Note: an `SDK/` folder appeared during this review

While I worked, a clone of `SannyGrooves/ImpossibleSDK` was created at `impossible-os/SDK/` (2,013 files, 18:40 local time). I did not create it and left it alone. It is untracked and not in `.gitignore`, so a `git add -A` in this repository would pick it up; a sibling folder such as `linux/ImpossibleSDK` would be safer.

### Recommended .md updates not applied

- **`CHANGELOG.md`** stops at 2026-03-18 (9 months stale). It is generated: run `bash scripts/generate-changelog.sh`.
- **README counts** are correct: 243 roadmap files (a first count of 244 wrongly included `todo/TODO-Claude-Overnight-Runner.md`; `site/build.py --check` reports 243/243 documented). They are generated: `python3 scripts/site/build.py --sync` refreshes them.
- **`gh-pages/features.json`:** seven feature cards (desktop, SMP, networking, Secure Boot, registry, SIMD graphics, Win32 SDK) have sources changed since 2026-09-28; `site/build.py --check` warns. Update them or bump their `reviewed=` dates.
- **Fork identity:** `README.md`, `CONTRIBUTING.md`, `SECURITY.md` and `project.json` point at `rizonesoft/impossible-os`, upstream's site, donation and security contact. Right if the fork exists to contribute upstream. If it becomes its own project, change `project.json` (the single source) and re-sync rather than editing README by hand.
- **`CLAUDE.md` repository layout** omits `user/`, `tools/`, `scripts/`, `docs/`, `specs/` and `abi/`.
- **`AGENTS.md`** says it is "~50 lines"; it is 36. Trivial.
- **`docs/services/installer-iso.md`** documents the ISO work well; once item 4 above is decided, it should say which programs may write the registry.

## Next steps

1. Install the toolchain in WSL and build: `bash scripts/setup.sh`, then `bash scripts/build.sh` (expect `=== BUILD OK ===` in `build/build.log`), `bash scripts/test.sh`, `bash scripts/test-smoke-matrix.sh`, `bash scripts/test-iso-boot.sh`.
2. Run the repository's own checks: `python3 scripts/todo-plan.py --check`, `python3 scripts/site/build.py --check`, `bash scripts/lint.sh`, `python3 tools/hybrid-iso/test_hybrid_iso.py`, `python3 tools/iso-studio/test_iso_profile.py`.
3. Enable Actions on the fork (repository Settings, Actions) so pushes get CI.
4. Decide on the registry-write allowlist (item 4) before shipping an ISO built with ISO Studio.
5. Commit the .md fixes above if you want them (they are only in the working tree now).
