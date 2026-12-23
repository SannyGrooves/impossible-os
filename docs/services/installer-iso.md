<!-- docs: covers=todo/10-platform-services/TODO-11-installer-iso.md sources=scripts/make-iso.sh,scripts/iso-studio.sh,scripts/test-iso-profile.sh,tools/iso-studio/iso_profile.py,tools/iso-studio/studio.py,tools/iso-studio/static/index.html,user/setup.c,user/include/ureg.h,scripts/test-iso-boot.sh,tools/hybrid-iso/hybrid_iso.py,scripts/release/build-image.sh,scripts/release/build-iso.sh,scripts/release/boot-test-iso.sh,scripts/release/verify-esp.sh,include/kernel/fs/gpt.h,src/kernel/fs/gpt.c,include/kernel/fs/fat32.h,include/kernel/fs/ixfs.h,include/kernel/drivers/blkdev.h,include/kernel/uefi_runtime.h,src/installer reviewed=2026-12-23 order=11 -->
# Installer and ISO Build

## What is it?

This roadmap turns Impossible OS from a QEMU disk image into something a user can install: a bootable ISO, an installer that starts from it in a special mode of the same kernel, a graphical wizard, and the steps that partition a disk, format it, copy the system, register the boot entry and hand off to first-boot setup. The ISO builder (`make iso`) has shipped; the installer itself has not, and `src/installer/` is an empty placeholder. A release-side disk image and ISO can also be built, and the kernel has most of the disk primitives the installer will call.

## How does it work?

**Today: the hybrid ISO (`make iso`).** [`make-iso.sh`](../../scripts/make-iso.sh) turns the build's own `build/system-disk.img` into `build/impossible-os.iso` (and a `.sha256`). The output is one file that is two things at once:

- **The unchanged GPT system disk.** Written to a USB stick with `dd` (or attached to a VM as a hard disk), it is byte for byte the system disk: protective MBR, both GPTs, ESP, BlackBox, ABMeta, both IXFS slots and Recovery. It boots the whole system to `C:\>`.
- **A UEFI-bootable ISO 9660 disc.** Attached as a CD or DVD, the firmware reads the El Torito catalog, whose UEFI no-emulation entry points at the ESP partition, and starts `BOOTX64.EFI` from it.

It works because a GPT disk leaves bytes 17 KiB to 1 MiB unused before its first partition, and ISO 9660 ignores its first 32 KiB and starts its descriptors at byte 32768. [`hybrid_iso.py`](../../tools/hybrid-iso/hybrid_iso.py) writes the whole ISO 9660 view (volume descriptors, the El Torito boot catalog, path tables, a root with `README.TXT` and `EFI/ESP.IMG`, about 18 KiB) into that gap, and every ISO file points at bytes the disk already holds. Nothing the GPT owns moves, so the disc and the disk cannot drift apart. The tool validates both GPT CRCs, refuses an image whose gap is not zero or too small, never modifies its input, publishes by rename, and takes its timestamps from `SOURCE_DATE_EPOCH` (by default the commit time of `HEAD`), so one build gives one set of bytes. This is the inverse of the isohybrid images Linux distributions ship (an ISO that also carries a partition table): here the installed layout is primary.

[`test-iso-boot.sh`](../../scripts/test-iso-boot.sh) boots the result under QEMU and OVMF twice: as an AHCI CD-ROM and as an AHCI hard disk (the way a written USB stick is seen) it must reach `Boot complete in`, mount an A/B slot as `C:` and show `C:\>`. On a CD the drive's sectors are 2048 bytes while the GPT was written for 512, so the kernel reads it through a read-only 512-byte view of the drive and mounts the slot read-only; changes made on a CD-booted system are not kept.

**Today: release images.** Two host scripts, owned by the [Boot Media, Image Pipeline and Installer Handoff](../boot/boot-media-image-pipeline.md) roadmap, produce the media:

- [`build-image.sh`](../../scripts/release/build-image.sh) writes `build/release/disk.img`, a deterministic 512 MiB GPT image with three partitions: a 64 MiB FAT32 ESP holding `BOOTX64.EFI`, `kernel.exe` and `boot.conf`; a 128 MiB FAT32 BlackBox partition for logs and crash records; and an IXFS system partition that fills the rest, formatted and populated from the build's sysroot by `mkfs-ixfs --populate` (the script refuses to run without `cmd.exe` in the sysroot).
- [`build-iso.sh`](../../scripts/release/build-iso.sh) turns it into `build/release/disk.iso`, a UEFI-only ISO whose El Torito boot entry is the ESP image, plus `/IPOS/manifest.json` and empty `/IPOS/installer/` and `/IPOS/recovery/` folders for the payloads this roadmap will supply. [`boot-test-iso.sh`](../../scripts/release/boot-test-iso.sh) boots it in QEMU and passes on `Boot complete in` (the ISO carries only the ESP, so there is no `C:\>` prompt), and [`verify-esp.sh`](../../scripts/release/verify-esp.sh) checks the ESP.

Both are reproducible: timestamps come from `SOURCE_DATE_EPOCH=0` and GUIDs from a seed pinned in the manifest.

**Today: kernel primitives.**

- **GPT.** `gpt_parse()`, `guid_generate()`, `gpt_crc32()` and `gpt_sync_backup()`, which already writes the backup header and entry array, with partition type GUIDs such as `GPT_GUID_EFI_SYSTEM` and `GPT_GUID_IXFS` ([`gpt.h`](../../include/kernel/fs/gpt.h)). There is no call yet to create a new table.
- **Formatting.** `fat32_format(dev, label)` ([`fat32.h`](../../include/kernel/fs/fat32.h)) and `ixfs_format(dev, name)` ([`ixfs.h`](../../include/kernel/fs/ixfs.h)).
- **Disks.** `struct blkdev`, `blkdev_count()` and `blkdev_write()` ([`blkdev.h`](../../include/kernel/drivers/blkdev.h)).
- **Boot entries.** `uefi_get_variable()` and `uefi_set_variable()` ([`uefi_runtime.h`](../../include/kernel/uefi_runtime.h)).

**Planned design.**

1. **ISO build.** `scripts/make-iso.sh` and `make iso` producing an ISO that boots `BOOTX64.EFI` directly, with no GRUB.
2. **Installer mode.** The same kernel boots with an `InstallerMode` flag and starts `installer.exe` instead of the desktop.
3. **Wizard.** Seven screens: welcome, licence, disk selection, partitioning, review, progress and complete.
4. **Partition, format, copy.** A new GPT (ESP, then the system partition), FAT32 and IXFS formatting, and a file copy driven by a build-time install manifest.
5. **Boot entry.** Copy `BOOTX64.EFI` to the new ESP and write a UEFI `Boot####` entry and `BootOrder`.
6. **First boot.** Set the first-boot flag so the [setup wizard](restore-recovery.md) runs, then validate on QEMU, Hyper-V Generation 2 and VirtualBox.

## What are its interfaces?

| Interface | Status |
| --- | --- |
| `build-image.sh`, `build-iso.sh`, `boot-test-iso.sh`, `verify-esp.sh` | Shipped (release side) |
| `gpt_parse()`, `gpt_sync_backup()`, `guid_generate()`, `fat32_format()`, `ixfs_format()` | Shipped |
| `uefi_get_variable()`, `uefi_set_variable()` | Shipped |
| `scripts/make-iso.sh`, `bash scripts/build.sh iso`, `make iso`, `tools/hybrid-iso/hybrid_iso.py`, `scripts/test-iso-boot.sh` | Shipped |
| `scripts/iso-studio.sh` (ISO Studio), `make-iso.sh --profile`, `setup.exe /firstboot`, `test-iso-boot.sh --leg firstboot`, `scripts/test-iso-profile.sh` | Shipped ([unattended roadmap](../../todo/15-installer-release/TODO-02-unattended-install.md#9-build-time-install-profile-iso-studio--first-boot-setup) section 9) |
| `InstallerMode`, `installer.exe`, GPT creation, file copy engine, install manifest | Planned |

## How do I use it?

```bash
bash scripts/build.sh iso                 # build + build/impossible-os.iso (+ .sha256)
bash scripts/test-iso-boot.sh             # boot it as a CD and as a disk in QEMU
sudo dd if=build/impossible-os.iso of=/dev/sdX bs=4M conv=fsync   # write a USB stick
```

`bash scripts/make-iso.sh --no-build --in <disk.img> --out <file.iso>` makes a hybrid from any make-system-disk image, and `--boot-test` runs the boot test after it. `python3 tools/bootimg/bootimg.py inspect build/impossible-os.iso` lists both views (GPT partitions and the El Torito entry).

The release images:

```bash
bash scripts/build.sh
bash scripts/release/build-image.sh     # build/release/disk.img
bash scripts/release/build-iso.sh       # build/release/disk.iso
bash scripts/release/boot-test-iso.sh   # boot the ISO in QEMU, expect "Boot complete in"
```

The disk image carries the whole system in its populated IXFS partition. The ISO carries only the ESP image, so it boots the kernel but has no system partition and no installer yet.

## ISO Studio: apps and settings baked into the ISO

`bash scripts/iso-studio.sh` starts a local web page at http://127.0.0.1:8642/, or the next free port, and opens it in your browser (`--port`, `--no-open`, `--profile DIR`; the default profile is `iso-profiles/default/`, which git ignores). It edits a profile, a `profile.json` plus a `payload/` folder, and its Build tab runs `make-iso.sh --profile` to write `build/impossible-os-custom.iso`. The Build tab shows progress, has a Stop button, and ends with a download link, the path and the SHA-256. From a shell: `bash scripts/make-iso.sh --profile iso-profiles/default [--boot-test]`; `--check` in place of building only checks the profile and prints what it would do.

| Tab | What it sets |
| --- | --- |
| Apps to install | Installers dropped on the page, picked from a folder on this computer, or downloaded from a pasted `https://` link. Each can be switched off, renamed and moved up or down (they install top to bottom). Every file is checked as described below. NSIS, Inno Setup, InstallShield and WiX installers get their silent switches (editable, and `"..."` keeps spaces in one argument); ELF and EIF programs run; `.reg` files are imported as registry values; `.bat`/`.cmd` files run through `cmd.exe /c`; `.msi`, `.ps1`, MSIX and Linux packages are copied and recorded as deferred |
| Extra files | Any file, with the folder or full path on `C:` it is copied to. System folders and files already in the image cannot be replaced |
| GitHub apps | A search bar over GitHub repositories (best match, stars or recently updated; `GITHUB_TOKEN` raises the rate limit), a repository's releases and their files. The file that suits this OS best is marked, and the ones for other systems are folded away. "Add to ISO" downloads the file into the profile and checks its size and the SHA-256 GitHub publishes |
| Theme editor | Dark or light, accent colour, transparency, wallpaper and fit, with a preview |
| System icons | Replace any system icon with a PNG; it is scaled to every size and packed into `C:\Impossible\Icons\icons.ires` |
| Default apps | Default browser and the program for each file extension |
| Power, Audio, Package manager | Power and sleep buttons, power plan and timeouts; volume, mute, output and audio driver; default package manager and sources |
| Registry & variables | System and user environment variables and any registry value |

**Will it run?** The page and the build check each app the way the kernel's loaders do, so a program that cannot start is known before the ISO is built:

- *installs silently*: a 64-bit program of at most 512 KiB, or a batch file.
- *may not work*: a Windows program that calls functions the PE loader does not export yet (read from `src/kernel/pe.c`), or a batch file with a command `cmd.exe` does not have.
- *kept, not run*: a 32-bit or ARM program, a DLL, a Linux program, a web page saved as `.exe`, a file over 512 KiB, or a format with no host yet.

The check also refuses a profile that does not fit the free space of the system partition, and warns about duplicate apps and about an open command whose program is not in the image. The Apps tab offers to delete imported files nothing uses any more.

How it gets there: `tools/iso-studio/iso_profile.py` compiles the profile into an overlay (`C:\Impossible\Setup\setup.ini`, the installers under `Setup\Apps`, the wallpaper and icon pack), `make-iso.sh` lays it over a copy of the sysroot and refills both A/B system slots of a copy of the disk image, and the hybrid ISO is made from that. On the installed system's first boot `cmd.exe` starts `setup.exe /firstboot`, which writes every setting to the registry, runs each installer silently and waits for it, records the result of every item under `HKLM\SOFTWARE\Impossible\Setup`, and restarts once so settings read at boot take effect. It never runs twice on a disk. Started as a CD, `C:` is read-only and the "already applied" mark cannot be kept, so setup applies the plan for that session, says so, and does not restart (before 2026-12-23 it restarted for ever). Exit codes 3010 and 1641 count as installed. `setup /status` lists what happened to each app.

What takes effect today: apps that the OS can run (batch files included), the theme, wallpaper, icons, system environment variables, the power and sleep buttons, the default browser and file associations. `cmd.exe` opens a URL with the program its scheme's `UrlAssociations\<scheme>\UserChoice` ProgID names and any other file with `HKCR\<.ext>` -> ProgID -> `shell\open\command`, when the name is typed or given to `start`. Audio settings, the audio driver choice, the package manager and the power plan are stored in the registry where Windows keeps them, and take effect when the audio service, package manager and power manager read them; the page marks each one "stored". A Windows installer runs only if the PE loader accepts it, up to 512 KiB today.

`bash scripts/test-iso-profile.sh` builds a fixture profile, boots the ISO twice in QEMU and checks that setup ran the program, deferred the script, restarted, and that the second boot has the profile's theme and does not run setup again; then it boots the ISO as a CD and checks that setup does not restart it. `python3 -m unittest discover -s tools/iso-studio` runs the host tests of the compiler and of the page's server.

## What is not implemented yet?

- A writable system from a CD: booted from optical media, `C:` is read-only; a RAM overlay for a live session belongs to the installer's live mode. Joliet, Rock Ridge and versioned file names are owned by the [release artifacts roadmap](../../todo/15-installer-release/TODO-01-release-artifacts.md)
- [Installer Init Process](../../todo/10-platform-services/TODO-11-installer-iso.md#2-installer-init-process) and the [GUI Wizard](../../todo/10-platform-services/TODO-11-installer-iso.md#3-installer-gui-wizard)
- [GPT Partition Write](../../todo/10-platform-services/TODO-11-installer-iso.md#4-gpt-partition-write), [Partition Format](../../todo/10-platform-services/TODO-11-installer-iso.md#5-partition-format-esp-fat32--ixfs-system) and the [File Copy Engine](../../todo/10-platform-services/TODO-11-installer-iso.md#6-file-copy-engine)
- [UEFI Bootloader Install](../../todo/10-platform-services/TODO-11-installer-iso.md#7-uefi-bootloader-install--nvram-boot-entry) and the [first-boot trigger](../../todo/10-platform-services/TODO-11-installer-iso.md#8-post-install-first-boot--oobe-trigger)
- [Validation](../../todo/10-platform-services/TODO-11-installer-iso.md#9-validation-qemu--hyper-v-gen2--virtualbox) and the [Stability and Performance Pass](../../todo/10-platform-services/TODO-11-installer-iso.md#10-stability--performance-pass)

Unattended installs are planned in the [unattended install roadmap](../../todo/15-installer-release/TODO-02-unattended-install.md).

## How does it compare with Windows 11 and Linux?

Windows 11 installs from Windows Setup running in WinPE, a separate minimal Windows, and finishes in OOBE; it boots through Boot Manager. Linux installers such as Anaconda and Calamares run from a live system or initramfs and install GRUB or systemd-boot. The Impossible OS plan uses the exact kernel that will be installed, started in an installer mode, and its own UEFI loader with no GRUB, driven by a manifest produced at build time.

## See also

- [OS Installer and ISO Build roadmap](../../todo/10-platform-services/TODO-11-installer-iso.md)
- [Boot Media, Image Pipeline and Installer Handoff](../boot/boot-media-image-pipeline.md)
- [Recovery Partition](../boot/recovery-partition.md)
- [IXFS Core](../storage/ixfs-core.md)
- [Partition Management and Storage Tools](../storage/partition-tools.md)
- [System Restore, Recovery and Observability](restore-recovery.md)
