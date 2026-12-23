#!/usr/bin/env python3
"""ISO profile: validate it and compile it into an image overlay.

A profile is a directory holding ``profile.json`` and a ``payload/`` folder of
the files it names (installers, a wallpaper, icon PNGs). The ISO Studio
(``studio.py``) edits it; ``scripts/make-iso.sh --profile DIR`` builds an ISO
with it. Compiling writes an overlay tree that is laid over the build's sysroot
before the IXFS slots are written:

  Impossible/Setup/setup.ini      the first-boot plan setup.exe applies once
  Impossible/Setup/profile.json   the profile itself, for reference
  Impossible/Setup/Apps/...       the installers
  Impossible/Setup/Theme/...      the wallpaper
  Impossible/Icons/icons.ires     the icon pack, when icons are replaced
  <any path>                      the extra files the profile copies onto C:

Every setting becomes registry values. Where the OS already reads a key, that
key is written (theme, wallpaper, system environment, power buttons); the
rest go to the standard Windows locations (file associations, default browser,
audio, package manager), where the components that read them will find them.
``coverage()`` says which is which, and the studio shows it.

Stdlib only, except that icon resizing uses Pillow when it is installed.
Exit codes (CLI): 0 compiled, 1 invalid profile, 2 usage.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import unicodedata

SCHEMA = 1
WIN_SETUP = "C:\\Impossible\\Setup"
EXEC_STAGE_MAX = 512 * 1024          # include/kernel/exec.h EXEC_KMALLOC_STAGE_MAX
ICON_SIZES = (16, 24, 32, 48, 64, 72, 96, 128, 256)
SAFE_NAME = re.compile(r"[^A-Za-z0-9._-]")
NAME_MAX = 60
PLAN_MAX = 65536                     # user/setup.c PLAN_MAX
ARGS_MAX = 24                        # user/setup.c ARGV_MAX, less `cmd.exe /c`
SETUP_PATH_MAX = 512                 # user/setup.c PATH_MAX_LEN
ELF_WINDOW = (0x800000, 0x8FC000)    # include/kernel/mm/user_range.h image window
# setup.c root_prefix(): the longest NT prefix a root turns into.
ROOT_PREFIX_LEN = {"HKLM": 18, "HKCU": 23, "HKU": 15, "HKCR": 35}
INSTALLER_EXTS = (".exe", ".msi", ".ps1", ".bat", ".cmd", ".reg", ".msix", ".appx", ".msixbundle",
                  ".appxbundle", ".eif", ".elf", ".deb", ".rpm", ".appimage", ".sh", ".flatpak",
                  ".zip", ".7z", ".tar", ".gz", ".xz")
IMAGE_MAGIC = {".png": (b"\x89PNG\r\n\x1a\n",), ".jpg": (b"\xff\xd8\xff",),
               ".jpeg": (b"\xff\xd8\xff",), ".bmp": (b"BM",)}

ROOTS = {"HKLM", "HKCU", "HKU", "HKCR"}
ROOT_ALIASES = {
    "HKEY_LOCAL_MACHINE": "HKLM", "HKEY_CURRENT_USER": "HKCU",
    "HKEY_USERS": "HKU", "HKEY_CLASSES_ROOT": "HKCR",
}
VALUE_TYPES = {"sz", "expand_sz", "dword", "qword"}

ENV_SYSTEM_KEY = "SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment"
POWER_ACTIONS = {"nothing": 0, "sleep": 1, "hibernate": 2, "shutdown": 3}
WALLPAPER_MODES = {"stretch", "fill", "fit", "center", "tile"}

# What the OS reads today; anything else is stored for a future reader.
COVERAGE = [
    ("Apps to install", "first boot", "setup.exe runs each installer once (.bat/.cmd through cmd.exe /c); formats the OS cannot run yet are recorded as deferred"),
    ("Extra files", "in the image", "copied to the C: path you choose; present from the first boot"),
    ("GitHub apps", "first boot", "release assets are downloaded at build time and installed like imported apps"),
    ("Theme: mode, accent, transparency", "read at boot", "src/desktop/theme.c reads HKCU Personalize + Software\\Impossible\\Theme"),
    ("Theme: wallpaper", "read at boot", "src/desktop/desktop.c reads HKLM\\SYSTEM\\Theme Wallpaper/WallpaperMode"),
    ("System icons", "read at boot", "src/kernel/icon_store.c loads C:\\Impossible\\Icons\\icons.ires"),
    ("System environment variables", "read at boot", "env_init_defaults() overlays HKLM Session Manager\\Environment"),
    ("Power and sleep buttons", "read at boot", "the ACPI button dispatcher reads HKLM\\SYSTEM\\PowerControl"),
    ("Power plan and timeouts", "stored", "HKLM\\SYSTEM\\PowerControl; no power manager reads the plan yet"),
    ("Default browser, file associations", "read when used", "cmd.exe opens a URL by UrlAssociations UserChoice and a file by HKCR\\<.ext> -> ProgID shell\\open\\command (`start`, or the name typed)"),
    ("Audio volume, output, driver", "stored", "HKLM\\SYSTEM\\Audio; no audio service reads it yet"),
    ("Package manager", "stored", "HKLM\\SOFTWARE\\Impossible\\PackageManager; no package manager ships yet"),
    ("User environment variables", "stored", "HKCU\\Environment; the environment is built from the system key today"),
    ("Registry values", "first boot", "written as given; whether something reads them depends on the key"),
]


class ProfileError(Exception):
    pass


# ---------------------------------------------------------------------------
# Defaults and validation
# ---------------------------------------------------------------------------

def empty_profile() -> dict:
    return {
        "schema": SCHEMA,
        "name": "My Impossible OS",
        "apps": [],
        "theme": {"mode": "dark", "accent": "", "transparency": True,
                  "wallpaper": "", "wallpaper_mode": "fill"},
        "icons": [],
        "defaults": {"browser": {"name": "", "command": ""}, "file_types": []},
        "power": {"power_button": "shutdown", "sleep_button": "sleep", "plan": "balanced",
                  "display_off_minutes": 10, "sleep_minutes": 30},
        "audio": {"volume": 70, "muted": False, "default_output": "", "driver": "auto"},
        "package_manager": {"default": "none", "sources": []},
        "registry": [],
        "environment": [],
        "files": [],
        "first_boot": {"reboot": True},
    }


def merged(profile: dict) -> dict:
    """The profile with every missing section filled from the defaults."""
    base = empty_profile()
    for k, v in profile.items():
        want = base.get(k)
        if want is not None and not isinstance(v, type(want)):
            raise ProfileError(f"profile.json: {k!r} should be a {type(want).__name__}, "
                               f"not a {type(v).__name__}")
        if isinstance(want, dict):
            want.update(v)
        else:
            base[k] = v
    for k in ("apps", "icons", "registry", "environment", "files"):
        if not all(isinstance(x, dict) for x in base[k]):
            raise ProfileError(f"profile.json: every entry of {k!r} should be an object")
    return base


def ascii_text(s: str) -> str:
    """A display name in the ASCII setup.exe prints ('Caf\u00e9' -> 'Cafe')."""
    s = str(s).translate({0x2018: "'", 0x2019: "'", 0x201C: '"', 0x201D: '"', 0x2013: "-", 0x2014: "-"})
    s = unicodedata.normalize("NFKD", s)
    s = "".join(c for c in s if not unicodedata.combining(c))
    return "".join(c if " " <= c <= "~" else "?" for c in s)


def _field(value, what: str) -> str:
    """A setup.ini field: no '|', no line breaks, no quotes (argv is split on spaces)."""
    s = "" if value is None else str(value)
    if any(c in s for c in "|\r\n\0"):
        raise ProfileError(f"{what}: '|' and line breaks are not allowed ({s!r})")
    return s


def _int(value, what: str, lo: int, hi: int, hint: str = "") -> int:
    try:
        v = int(value)
    except (TypeError, ValueError):
        raise ProfileError(f"{what}: {value!r} is not a number") from None
    if not lo <= v <= hi:
        raise ProfileError(f"{what}: {lo}..{hi}{hint}")
    return v


def split_args(text: str, what: str) -> list[str]:
    """The argument list setup.exe will build: spaces separate, "..." groups."""
    if text.count('"') % 2:
        raise ProfileError(f'{what}: a quote is not closed')
    argv = [a.replace('"', "") for a in re.findall(r'(?:[^ "]|"[^"]*")+', text)]
    if len(argv) >= ARGS_MAX:
        raise ProfileError(f"{what}: {len(argv)} arguments, setup.exe passes at most {ARGS_MAX - 1}")
    return argv


def _color(value: str, what: str) -> int:
    v = value.strip().lstrip("#")
    if not re.fullmatch(r"[0-9A-Fa-f]{6}", v):
        raise ProfileError(f"{what}: expected #RRGGBB, got {value!r}")
    return int(v, 16)


def _payload(profile_dir: str, rel: str, what: str) -> str:
    if not rel:
        raise ProfileError(f"{what}: no file")
    full = os.path.realpath(os.path.join(profile_dir, rel))
    root = os.path.realpath(os.path.join(profile_dir, "payload"))
    if not full.startswith(root + os.sep):
        raise ProfileError(f"{what}: {rel} is outside the profile's payload folder")
    if not os.path.isfile(full):
        raise ProfileError(f"{what}: {rel} is missing")
    return full


# ---------------------------------------------------------------------------
# Installers
# ---------------------------------------------------------------------------

def _kernel_exports() -> dict:
    """DLL -> function names the kernel's PE loader binds, read from src/kernel/pe.c."""
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
                        "src", "kernel", "pe.c")
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return {}  # fail-direction: no table means no import warnings; the installer still runs or fails on boot
    out = {}
    for m in re.finditer(r"pe_export_entry_t s_(\w+?)_exports\[\] = \{(.*?)\n\};", text, re.S):  # parser-allow: this repo's own C table
        out[m.group(1).lower() + ".dll"] = set(re.findall(r'\{\s*"(\w+)"', m.group(2)))
    return out


_EXPORTS: dict | None = None


def _pe_imports(f, size: int, opt_off: int, opt_size: int, nsec: int) -> dict:
    """DLL -> imported names of a PE32+ file; {} when the table cannot be read."""
    def read(off, n):
        if off < 0 or off + n > size:
            raise ValueError("outside the file")
        f.seek(off)
        return f.read(n)
    secs = []
    for i in range(min(nsec, 96)):
        _vs, va, raw, ptr = struct.unpack_from("<IIII", read(opt_off + opt_size + 40 * i, 40), 8)
        secs.append((va, raw, ptr))

    def at(rva):
        for va, raw, ptr in secs:
            if va <= rva < va + raw:
                return ptr + rva - va
        raise ValueError("RVA not in a section")

    def name(rva):
        off = at(rva)
        f.seek(off)
        return f.read(256).split(b"\0")[0].decode("ascii", "replace")
    out: dict = {}
    if opt_size < 128:
        return out
    imp = struct.unpack("<I", read(opt_off + 120, 4))[0]
    if not imp:
        return out
    for i in range(256):
        ilt, _t, _c, nm, iat = struct.unpack("<IIIII", read(at(imp) + 20 * i, 20))
        if not nm and not iat:
            break
        names = out.setdefault(name(nm).lower(), set())
        for k in range(4096):
            thunk = struct.unpack("<Q", read(at(ilt or iat) + 8 * k, 8))[0]
            if not thunk:
                break
            names.add(f"#{thunk & 0xFFFF}" if thunk >> 63 else name((thunk & 0x7FFFFFFF) + 2))
    return out


def _check_pe(path: str, size: int) -> tuple[str, str]:
    """(reason it cannot start, warning) for a file beginning MZ."""
    global _EXPORTS
    with open(path, "rb") as f:
        head = f.read(4096)
        if len(head) < 64:
            return "not a complete program file (truncated header)", ""
        lfanew = struct.unpack_from("<I", head, 60)[0]
        f.seek(lfanew)
        hdr = f.read(24 + 112)
        if len(hdr) < 24 + 112 or hdr[:4] != b"PE\0\0":
            return "not a Windows program (no PE header; a DOS program or a damaged download)", ""
        machine, nsec = struct.unpack_from("<HH", hdr, 4)
        opt_size, chars = struct.unpack_from("<HH", hdr, 20)
        if machine != 0x8664:
            what = {0x14C: "a 32-bit", 0xAA64: "an ARM64", 0x1C0: "an ARM", 0x1C4: "an ARM"}.get(machine, "not a 64-bit x86")
            return f"{what} program; only 64-bit x86 programs start, look for an x64 download", ""
        if struct.unpack_from("<H", hdr, 24)[0] != 0x20B:
            return "not a 64-bit (PE32+) program", ""
        if chars & 0x2000:
            return "a DLL, not a program", ""
        if struct.unpack_from("<H", hdr, 24 + 68)[0] not in (1, 2, 3) or not chars & 2:
            return "not a program that can be started (a driver or firmware file)", ""
        try:
            imports = _pe_imports(f, size, lfanew + 24, opt_size, nsec)
        except (ValueError, struct.error):
            return "", "its import table could not be read, so it may not start"
    if _EXPORTS is None:
        _EXPORTS = _kernel_exports()
    if not _EXPORTS:
        return "", ""
    missing = {d: n - _EXPORTS.get(d, set()) for d, n in imports.items()}
    missing = {d: n for d, n in missing.items() if n}
    if not missing:
        return "", ""
    count = sum(len(n) for n in missing.values())
    names = ", ".join(sorted(missing)[:4]) + (" and more" if len(missing) > 4 else "")
    return "", f"likely to fail: it calls {count} Windows functions this OS does not have yet ({names})"


def _check_elf(path: str) -> str:
    """Why the ELF loader would refuse the file, or ''."""
    with open(path, "rb") as f:
        head = f.read(4096)
    if len(head) < 64 or head[4] != 2 or struct.unpack_from("<H", head, 18)[0] != 62:
        return "not a 64-bit x86 program"
    if struct.unpack_from("<H", head, 16)[0] not in (2, 3):
        return "not a program that can be started (an object file or core dump)"
    phoff = struct.unpack_from("<Q", head, 32)[0]
    phentsize, phnum = struct.unpack_from("<HH", head, 54)
    for i in range(phnum):
        off = phoff + i * phentsize
        if phentsize < 56 or off + 56 > len(head):
            break
        typ = struct.unpack_from("<I", head, off)[0]
        vaddr, _pa, _fs, memsz = struct.unpack_from("<QQQQ", head, off + 16)
        if typ == 3:
            return "a Linux program that needs the Linux runtime (not built yet)"
        if typ == 1 and memsz and not ELF_WINDOW[0] <= vaddr <= vaddr + memsz <= ELF_WINDOW[1]:
            return "a program built for another system (its addresses are outside the user program window)"
    return ""


def sniff_installer(path: str) -> dict:
    """Kind of file, how setup.exe treats it, a silent-switch guess, and a warning."""
    ext = os.path.splitext(path)[1].lower()
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        head = f.read(8)
        f.seek(0)
        body = f.read(8 << 20) if head[:2] == b"MZ" else b""
    kind, action, args, reason, warning = "file", "defer", "", "", ""
    program = False
    if head[:2] == b"MZ":
        program = True
        kind, action = "Windows program", "run"
        if b"Nullsoft" in body:
            kind, args = "NSIS installer", "/S"
        elif b"Inno Setup" in body:
            kind, args = "Inno Setup installer", "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART"
        elif b"InstallShield" in body:
            kind, args = "InstallShield installer", "/s"
        elif b"WixBundle" in body or b"WiX Toolset" in body:
            kind, args = "WiX bundle", "/quiet /norestart"
        reason, warning = _check_pe(path, size)
    elif head[:4] == b"\x7fELF":
        program = True
        kind, action = "ELF program", "run"
        reason = _check_elf(path)
    elif head[:4] == b"EIF!":
        program = True
        kind, action = "EIF program", "run"
    elif ext == ".msi":
        kind, reason = "Windows Installer package", "needs msiexec (Windows Installer is not built yet)"
    elif ext == ".ps1":
        kind, reason = "PowerShell script", "needs a PowerShell host (not built yet)"
    elif ext in (".bat", ".cmd"):
        # setup.exe runs it as `cmd.exe /c <file>`: one command per line, with
        # cmd's built-ins, programs and associations; no set/if/goto/for yet.
        kind, action = "batch script", "run"
        warning = _check_batch(path)
    elif ext == ".reg":
        kind, action = "registry file", "import"
    elif ext in (".msix", ".appx", ".msixbundle", ".appxbundle"):
        kind, reason = "MSIX/AppX package", "needs the app package deployment service (not built yet)"
    elif ext in (".deb", ".rpm", ".appimage", ".sh", ".flatpak"):
        kind, reason = "Linux package", "needs the Linux compatibility layer's package support (not built yet)"
    elif ext in (".zip", ".7z", ".tar", ".gz", ".xz"):
        kind, reason = "archive", "archives are copied but not unpacked yet; add the installer inside it instead"
    elif ext == ".exe":
        reason = "named .exe but not a program (often a web page saved instead of the download)"
    else:
        reason = "unknown installer format"
    if program and not reason and size > EXEC_STAGE_MAX:
        reason = f"{size // 1024} KiB is more than the {EXEC_STAGE_MAX // 1024} KiB the loader stages today"
    if reason:
        action, warning = "defer", ""
    return {"kind": kind, "action": action, "silent_args": args, "reason": reason,
            "warning": warning, "size": size}


def _check_batch(path: str) -> str:
    """The first command of a batch file cmd.exe cannot run yet, as a warning."""
    with open(path, "rb") as f:
        text = f.read(1 << 20).decode("latin-1")
    for n, line in enumerate(text.splitlines(), 1):
        word = line.strip().lstrip("@").strip().lower()
        m = re.match(r"(set|setlocal|if|for|goto|call|pushd|popd|cd|copy|xcopy|move|del|mkdir|md|msiexec|powershell)\b|:[^:]", word)
        if m:
            return f"line {n} uses {m.group(1) or 'a label'!r}, which cmd.exe does not support yet"
    return ""


# ---------------------------------------------------------------------------
# .reg import
# ---------------------------------------------------------------------------

def _reg_unquote(s: str) -> str:
    out, i = [], 0
    while i < len(s):
        if s[i] == "\\" and i + 1 < len(s):
            out.append(s[i + 1])
            i += 2
        else:
            out.append(s[i])
            i += 1
    return "".join(out)


def _reg_hex(s: str, name: str) -> bytes:
    try:
        return bytes(int(x, 16) for x in s.replace(" ", "").split(",") if x)
    except ValueError:
        raise ProfileError(f".reg value {name!r}: bad hex data") from None


def parse_reg(text: str) -> tuple[list[dict], list[str]]:
    """A .reg file -> registry entries and warnings for what it cannot carry."""
    entries, warnings = [], []
    lines, buf = [], ""
    for raw in text.replace("\r\n", "\n").split("\n"):
        line = raw.rstrip()
        if line.endswith("\\") and not line.endswith('\\\\"'):
            buf += line[:-1].strip()
            continue
        lines.append((buf + line.strip()) if buf else line.strip())
        buf = ""
    root = key = None
    for line in lines:
        if not line or line.startswith(";") or line.startswith("Windows Registry Editor") \
                or line == "REGEDIT4":
            continue
        if line.startswith("[") and line.endswith("]"):
            path = line[1:-1]
            if path.startswith("-"):
                warnings.append(f"key delete not supported: {path[1:]}")
                root = key = None
                continue
            head, _, rest = path.partition("\\")
            root = ROOT_ALIASES.get(head.upper(), head.upper())
            if root not in ROOTS:
                warnings.append(f"unsupported root: {head}")
                root = key = None
                continue
            key = rest
            continue
        if root is None:
            continue
        m = re.match(r'^(@|"(?:[^"\\]|\\.)*")=(.*)$', line)
        if not m:
            warnings.append(f"line not understood: {line[:60]}")
            continue
        name = "" if m.group(1) == "@" else _reg_unquote(m.group(1)[1:-1])
        data = m.group(2)
        if data == "-":
            warnings.append(f"value delete not supported: {name}")
        elif data.startswith('"') and data.endswith('"'):
            entries.append({"root": root, "key": key, "name": name, "type": "sz",
                            "data": _reg_unquote(data[1:-1])})
        elif data.lower().startswith("dword:"):
            entries.append({"root": root, "key": key, "name": name, "type": "dword",
                            "data": "0x" + data[6:]})
        elif data.lower().startswith("hex(b):"):
            b = _reg_hex(data[7:], name)
            entries.append({"root": root, "key": key, "name": name, "type": "qword",
                            "data": str(int.from_bytes(b.ljust(8, b"\0")[:8], "little"))})
        elif data.lower().startswith("hex(2):"):
            b = _reg_hex(data[7:], name)
            entries.append({"root": root, "key": key, "name": name, "type": "expand_sz",
                            "data": b.decode("utf-16-le", "replace").rstrip("\0")})
        else:
            warnings.append(f"value type not supported (binary or multi-string): {name}")
    return entries, warnings


# ---------------------------------------------------------------------------
# Settings -> registry entries
# ---------------------------------------------------------------------------

def _reg(root, key, name, typ, data):
    return {"root": root, "key": key, "name": name, "type": typ, "data": str(data)}


def settings_entries(p: dict, wallpaper_win: str | None) -> list[dict]:
    out = []
    t = p["theme"]
    light = 1 if t.get("mode") == "light" else 0
    pers = "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"
    out += [_reg("HKCU", pers, "AppsUseLightTheme", "dword", light),
            _reg("HKCU", pers, "SystemUsesLightTheme", "dword", light),
            _reg("HKCU", pers, "EnableTransparency", "dword", 1 if t.get("transparency", True) else 0),
            _reg("HKCU", "Software\\Impossible\\Theme", "Mode", "dword", light),
            _reg("HKLM", "SYSTEM\\Theme", "DarkMode", "dword", 1 - light)]
    if t.get("accent"):
        rgb = _color(t["accent"], "theme accent")
        out += [_reg("HKCU", "Software\\Impossible\\Theme", "AccentColor", "dword", f"0x{rgb:06X}"),
                _reg("HKLM", "SYSTEM\\Theme", "AccentColor", "sz", f"#{rgb:06X}")]
    if wallpaper_win:
        mode = t.get("wallpaper_mode", "fill")
        if mode not in WALLPAPER_MODES:
            raise ProfileError(f"wallpaper mode {mode!r}: use one of {sorted(WALLPAPER_MODES)}")
        out += [_reg("HKLM", "SYSTEM\\Theme", "Wallpaper", "sz", wallpaper_win),
                _reg("HKLM", "SYSTEM\\Theme", "WallpaperMode", "sz", mode)]

    d = p["defaults"]
    b = d.get("browser") or {}
    if b.get("command"):
        progid = "ImpossibleBrowserURL"
        out += [_reg("HKCR", progid, "", "sz", f"{b.get('name') or 'Browser'} URL"),
                _reg("HKCR", f"{progid}\\shell\\open\\command", "", "sz", _field(b["command"], "browser command")),
                _reg("HKLM", "SOFTWARE\\Clients\\StartMenuInternet", "", "sz", b.get("name") or "Browser")]
        for scheme in ("http", "https"):
            out.append(_reg("HKCU", f"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\{scheme}\\UserChoice",
                            "ProgId", "sz", progid))
        for ext in (".htm", ".html"):
            out.append(_reg("HKCR", ext, "", "sz", progid))
    for ft in d.get("file_types", []):
        ext = str(ft.get("ext", "")).strip().lower()
        if not re.fullmatch(r"\.[a-z0-9_+-]{1,16}", ext):
            raise ProfileError(f"file type {ext!r}: expected an extension such as .txt")
        progid = ft.get("progid") or f"Impossible{ext[1:].capitalize()}File"
        if not re.fullmatch(r"[A-Za-z0-9._-]{1,64}", progid):
            raise ProfileError(f"file type {ext}: ProgID {progid!r} has unsupported characters")
        out.append(_reg("HKCR", ext, "", "sz", progid))
        if ft.get("command"):
            out.append(_reg("HKCR", f"{progid}\\shell\\open\\command", "", "sz", _field(ft["command"], f"{ext} command")))
        if ft.get("description"):
            out.append(_reg("HKCR", progid, "", "sz", _field(ft["description"], f"{ext} description")))

    pw = p["power"]
    for field, name in (("power_button", "PowerButtonAction"), ("sleep_button", "SleepButtonAction")):
        act = pw.get(field, "")
        if act not in POWER_ACTIONS:
            raise ProfileError(f"power {field}: use one of {sorted(POWER_ACTIONS)}")
        out.append(_reg("HKLM", "SYSTEM\\PowerControl", name, "dword", POWER_ACTIONS[act]))
    if pw.get("plan") not in ("balanced", "performance", "saver"):
        raise ProfileError("power plan: use balanced, performance or saver")
    out.append(_reg("HKLM", "SYSTEM\\PowerControl", "ActivePlan", "sz", pw["plan"]))
    for field, name in (("display_off_minutes", "DisplayOffMinutes"), ("sleep_minutes", "SleepMinutes")):
        v = _int(pw.get(field, 0), f"power {field}", 0, 1440, " minutes (0 = never)")
        out.append(_reg("HKLM", "SYSTEM\\PowerControl", name, "dword", v))

    a = p["audio"]
    vol = _int(a.get("volume", 70), "audio volume", 0, 100)
    if a.get("driver") not in ("auto", "hda", "ac97", "virtio-snd", "usb-audio", "none"):
        raise ProfileError("audio driver: auto, hda, ac97, virtio-snd, usb-audio or none")
    out += [_reg("HKLM", "SYSTEM\\Audio", "DefaultVolume", "dword", vol),
            _reg("HKLM", "SYSTEM\\Audio", "Muted", "dword", 1 if a.get("muted") else 0),
            _reg("HKLM", "SYSTEM\\Audio", "Driver", "sz", a["driver"])]
    if a.get("default_output"):
        out.append(_reg("HKLM", "SYSTEM\\Audio", "DefaultOutput", "sz", _field(a["default_output"], "audio output")))

    pm = p["package_manager"]
    if pm.get("default") not in ("none", "winget", "impkg", "chocolatey", "scoop"):
        raise ProfileError("package manager: none, winget, impkg, chocolatey or scoop")
    out.append(_reg("HKLM", "SOFTWARE\\Impossible\\PackageManager", "Default", "sz", pm["default"]))
    for i, src in enumerate(pm.get("sources", []), 1):
        out.append(_reg("HKLM", "SOFTWARE\\Impossible\\PackageManager\\Sources", f"Source{i}", "sz",
                        _field(src, "package source")))

    for e in p["environment"]:
        name = str(e.get("name", ""))
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_()]{0,63}", name):
            raise ProfileError(f"environment variable {name!r}: letters, digits, _ and ()")
        if e.get("scope", "system") == "user":
            out.append(_reg("HKCU", "Environment", name, "sz", _field(e.get("value", ""), name)))
        else:
            out.append(_reg("HKLM", ENV_SYSTEM_KEY, name, "sz", _field(e.get("value", ""), name)))

    for r in p["registry"]:
        out.append(r)
    return out


def check_entry(e: dict) -> str:
    root = ROOT_ALIASES.get(str(e.get("root", "")).upper(), str(e.get("root", "")).upper())
    if root not in ROOTS:
        raise ProfileError(f"registry root {e.get('root')!r}: HKLM, HKCU, HKU or HKCR")
    key = _field(e.get("key", ""), "registry key").strip("\\")
    if not key:
        raise ProfileError("registry entry without a key path")
    typ = e.get("type", "sz")
    if typ not in VALUE_TYPES:
        raise ProfileError(f"registry type {typ!r}: sz, expand_sz, dword or qword")
    data = _field(e.get("data", ""), f"{key}\\{e.get('name', '')}")
    if typ in ("dword", "qword"):
        try:
            v = int(data, 0)
        except ValueError:
            raise ProfileError(f"{key}\\{e.get('name')}: {data!r} is not a number") from None
        if v < 0 or v > (0xFFFFFFFF if typ == "dword" else 0xFFFFFFFFFFFFFFFF):
            raise ProfileError(f"{key}\\{e.get('name')}: {data} out of range for {typ}")
        data = hex(v)
    if len(key) + ROOT_PREFIX_LEN[root] + 1 > SETUP_PATH_MAX:
        raise ProfileError(f"registry key path is too long: {key[:60]}...")
    return f"reg {root}|{key}|{_field(e.get('name', ''), 'value name')}|{typ}|{data}"


# ---------------------------------------------------------------------------
# Compile
# ---------------------------------------------------------------------------

def win_name(name: str) -> str:
    """A safe file name, shortened in the stem so the extension survives."""
    base = SAFE_NAME.sub("_", re.split(r"[\\/]", str(name))[-1])
    stem, ext = os.path.splitext(base)
    ext = ext[:16]
    return ((stem[:NAME_MAX - len(ext)] or "file") + ext) if base.strip("._") else "file"


def check_image(path: str, exts: tuple, what: str, name: str = "") -> None:
    ext = os.path.splitext(path)[1].lower()
    if ext not in exts:
        raise ProfileError(f"{what}: use a {', '.join(exts)} file")
    with open(path, "rb") as f:
        head = f.read(8)
    if not head.startswith(IMAGE_MAGIC[ext]):
        raise ProfileError(f"{what}: {name or os.path.basename(path)} is not really a {ext} picture; convert it first")


# Folders the build owns: a profile adds to C:, it does not replace the system.
_PROTECTED = ("impossible\\system", "impossible\\system32", "impossible\\setup", "impossible\\fonts",
              "impossible\\icons", "boot", "efi")


def file_dest(dest: str, name: str, what: str) -> str:
    r"""The C:\ path an extra file goes to; a folder (or nothing) keeps the file's name."""
    d = str(dest or "").strip().replace("/", "\\")
    if not d or d.endswith("\\"):
        d += name
    if re.match(r"[Cc]:", d):
        d = d[2:]
    elif re.match(r"[A-Za-z]:", d):
        raise ProfileError(f"{what}: only drive C: exists in the image")
    parts = [x for x in d.split("\\") if x]
    for x in parts:
        if x in (".", "..") or x != x.strip() or x.endswith(".") or len(x) > 128 \
                or not re.fullmatch(r"[A-Za-z0-9 ._()+,=@~#&'!-]+", x):
            raise ProfileError(f"{what}: {x!r} is not a usable file or folder name")
    low = "\\".join(parts).lower()
    if any(low == p or low.startswith(p + "\\") for p in _PROTECTED):
        raise ProfileError(f"{what}: C:\\{low} belongs to the system; choose another folder")
    if len(low) > 240:
        raise ProfileError(f"{what}: the path is longer than 240 characters")
    return "C:\\" + "\\".join(parts)


def _overlay_path(overlay: str, sysroot: str, win_path: str, what: str) -> str:
    """The overlay file for a C:\\ path, reusing the case of folders the image already has."""
    parts = win_path[3:].split("\\")
    rel = ""
    for i, part in enumerate(parts):
        last = i == len(parts) - 1
        for root in (sysroot, overlay):
            d = os.path.join(root, rel)
            hit = next((n for n in (os.listdir(d) if os.path.isdir(d) else []) if n.lower() == part.lower()), None)
            if hit is None:
                continue
            isdir = os.path.isdir(os.path.join(d, hit))
            if last or not isdir:
                raise ProfileError(f"{what}: {win_path} is already in the image"
                                   if last else f"{what}: {hit} is a file in the image, not a folder")
            part = hit
            break
        rel = os.path.join(rel, part)
    return os.path.join(overlay, rel)


def program_missing(command: str, roots: tuple) -> str:
    """The program a command names when no root holds it, or ''."""
    prog = (split_args(command, "command") or [""])[0]
    rel = re.sub(r"^[Cc]:", "", prog.replace("/", "\\")).strip("\\")
    if not rel or "%" in rel:
        return ""
    if "\\" not in rel and not os.path.splitext(rel)[1]:
        rel += ".exe"
    for d in roots:
        for part in rel.split("\\"):
            d = next((os.path.join(d, n) for n in (os.listdir(d) if os.path.isdir(d) else [])
                      if n.lower() == part.lower()), "")
            if not d:
                break
        if d and os.path.isfile(d):
            return ""
    return prog


def tree_bytes(root: str) -> int:
    """Space a tree takes in 4 KiB blocks, with one block of metadata a file."""
    total = 0
    for d, _dirs, files in os.walk(root):
        total += 4096
        for n in files:
            p = os.path.join(d, n)
            if not os.path.islink(p):
                total += (os.path.getsize(p) + 4095) // 4096 * 4096 + 4096
    return total


def slot_bytes(info_path: str) -> int | None:
    """Size of the smaller A/B system slot, from make-system-disk's .info file."""
    try:
        with open(info_path, encoding="ascii", errors="replace") as f:
            sizes = [int(m.group(1)) for m in re.finditer(r"^IXFS(?:_B)?_SIZE=(\d+)$", f.read(), re.M)]
    except OSError:
        return None  # fail-direction: not built yet; make-iso.sh checks again after the build
    return min(sizes) if sizes else None


def build_icons(profile_dir: str, icons: list, out_ires: str, repo: str, warnings: list) -> None:
    src = os.path.join(repo, "resources", "icons", "color")
    irespack = os.path.join(repo, "build", "tools", "irespack")
    if not os.access(irespack, os.X_OK):
        raise ProfileError("icons: build/tools/irespack is missing; run bash scripts/build.sh first")
    work = out_ires + ".src"
    shutil.rmtree(work, ignore_errors=True)
    shutil.copytree(src, work)
    try:
        from PIL import Image  # noqa: F401  (optional)
        have_pil = True
    except ImportError:
        have_pil = False
    for ic in icons:
        name = str(ic.get("name", ""))
        if not re.fullmatch(r"[a-z0-9_]{1,48}", name):
            raise ProfileError(f"icon name {name!r}: lower-case letters, digits and _")
        png = _payload(profile_dir, ic.get("file", ""), f"icon {name}")
        check_image(png, (".png",), f"icon {name}")
        for size in ICON_SIZES:
            d = os.path.join(work, str(size))
            if not os.path.isdir(d):
                continue
            dst = os.path.join(d, name + ".png")
            if have_pil:
                from PIL import Image
                with Image.open(png) as im:
                    im.convert("RGBA").resize((size, size), Image.LANCZOS).save(dst)
            else:
                shutil.copyfile(png, dst)
        if not have_pil:
            warnings.append(f"icon {name}: Pillow not installed, the PNG was used unscaled at every size")
    r = subprocess.run([irespack, out_ires, work], capture_output=True, text=True,
                       timeout=120)  # deadline: one host pack
    shutil.rmtree(work, ignore_errors=True)
    if r.returncode != 0:
        raise ProfileError(f"icons: irespack failed: {(r.stderr or r.stdout).strip()[:300]}")


def _need_space(need: int, free: int | None) -> None:
    if free is not None and need > free:
        raise ProfileError(f"the apps and files need {need / 1048576:.1f} MiB but the system partition has "
                           f"{max(free, 0) / 1048576:.1f} MiB free; remove or switch off some of them")


def read_profile(profile_dir: str) -> dict:
    path = os.path.join(profile_dir, "profile.json")
    with open(path, encoding="utf-8") as f:
        try:
            raw = json.load(f)
        except ValueError as e:
            raise ProfileError(f"{path} is damaged ({e}); fix it, or move it away to start fresh") from None
    if not isinstance(raw, dict):
        raise ProfileError(f"{path} does not hold a profile")
    return raw


def compile_profile(profile_dir: str, overlay: str, repo: str, sysroot: str | None = None,
                    disk_info: str | None = None) -> dict:
    """Validate the profile and write the overlay tree. Returns a report."""
    sysroot = sysroot or os.path.join(repo, "build", "sysroot")
    disk_info = disk_info or os.path.join(repo, "build", "system-disk.img.info")
    raw = read_profile(profile_dir)
    if raw.get("schema") != SCHEMA:
        raise ProfileError(f"profile schema {raw.get('schema')!r}: this builder reads schema {SCHEMA}")
    p = merged(raw)
    warnings: list[str] = []
    setup_dir = os.path.join(overlay, "Impossible", "Setup")
    apps_dir = os.path.join(setup_dir, "Apps")
    os.makedirs(apps_dir, exist_ok=True)

    # Before anything is copied: files that cannot fit are refused by size.
    slot = slot_bytes(disk_info)
    free = slot - tree_bytes(sysroot) if slot and os.path.isdir(sysroot) else None
    _need_space(sum(os.path.getsize(_payload(profile_dir, x.get("file", ""), "file"))
                    for x in p["files"] + [a for a in p["apps"] if a.get("enabled", True) is not False]), free)

    wallpaper_win = None
    if p["theme"].get("wallpaper"):
        wp = _payload(profile_dir, p["theme"]["wallpaper"], "wallpaper")
        ext = os.path.splitext(wp)[1].lower()
        check_image(wp, (".jpg", ".jpeg", ".png", ".bmp"), "wallpaper")
        os.makedirs(os.path.join(setup_dir, "Theme"), exist_ok=True)
        shutil.copyfile(wp, os.path.join(setup_dir, "Theme", "wallpaper" + ext))
        wallpaper_win = f"{WIN_SETUP}\\Theme\\wallpaper{ext}"

    lines = ["# Impossible OS first-boot plan, compiled from profile.json by tools/iso-studio/iso_profile.py",
             f"# profile: {ascii_text(_field(p.get('name', ''), 'profile name'))}",
             "version 1"]
    entries = settings_entries(p, wallpaper_win)
    apps_report = []
    used = set()
    seen: dict[str, str] = {}
    skipped = 0
    for i, app in enumerate(p["apps"], 1):
        label = ascii_text(_field(app.get("label") or os.path.basename(app.get("file", "")), "app label"))
        if app.get("enabled", True) is False:
            skipped += 1
            continue
        src = _payload(profile_dir, app.get("file", ""), f"app {label}")
        info = sniff_installer(src)
        with open(src, "rb") as fb:
            digest = hashlib.file_digest(fb, "sha256").hexdigest()
        if digest in seen:
            warnings.append(f"{label}: the same file as {seen[digest]}; it would be installed twice")
        seen.setdefault(digest, label)
        name = win_name(src)
        while name.lower() in used:
            name = f"{i}_{name}"
        used.add(name.lower())
        shutil.copyfile(src, os.path.join(apps_dir, name))
        win_path = f"{WIN_SETUP}\\Apps\\{name}"
        args = app.get("args")
        args = info["silent_args"] if args is None else args
        args = _field(args, f"app {label} arguments")
        split_args(args, f"app {label} arguments")
        action = info["action"]
        if action == "import":
            with open(src, encoding="utf-8-sig", errors="replace") as f:
                text = f.read()
            if text.startswith("\ufeff") or "\0" in text:
                with open(src, "rb") as fb:
                    text = fb.read().decode("utf-16", "replace")
            reg_entries, w = parse_reg(text)
            for e in reg_entries:
                # A value the plan cannot carry is named and left out; the rest
                # of the file still applies.
                try:
                    line = check_entry(e)
                    if not line.isascii() or not line.isprintable():
                        raise ProfileError("only plain ASCII text can be written")
                    entries.append(e)
                except ProfileError as err:
                    w.append(f"left out {e['key']}\\{e['name'] or '(Default)'}: {err}")
            warnings += [f"{label}: {x}" for x in w]
        elif action == "run":
            lines.append(f"run {win_path}|{args}|{label}")
            if info["warning"]:
                warnings.append(f"{label}: {info['warning']}")
        else:
            lines.append(f"defer {win_path}|{info['reason']}|{label}")
            warnings.append(f"{label}: deferred, {info['reason']}")
        apps_report.append({"label": label, "kind": info["kind"], "action": action,
                            "args": args, "path": win_path, "reason": info["reason"]})

    files_report = []
    for fe in p["files"]:
        src = _payload(profile_dir, fe.get("file", ""), "extra file")
        what = f"extra file {os.path.basename(src)}"
        dest = file_dest(fe.get("dest", ""), os.path.basename(src), what)
        dst = _overlay_path(overlay, sysroot, dest, what)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        files_report.append({"path": dest, "size": os.path.getsize(src)})

    if os.path.isdir(sysroot):
        opens = [("default browser", (p["defaults"].get("browser") or {}).get("command"))]
        opens += [(str(t.get("ext", "")), t.get("command")) for t in p["defaults"].get("file_types", [])]
        for what, command in opens:
            prog = program_missing(command, (overlay, sysroot)) if command else ""
            if prog:
                warnings.append(f"{what}: {prog} is not in the image; it works only if an app you install puts it there")

    names = [(e.get("scope", "system"), str(e.get("name", "")).upper()) for e in p["environment"]]
    for scope, name in sorted({n for n in names if names.count(n) > 1}):
        warnings.append(f"environment variable {name} ({scope}) is set more than once; the last one wins")

    reg_lines = [check_entry(e) for e in entries]
    out_lines = lines[:3] + reg_lines + lines[3:]
    if p["first_boot"].get("reboot", True):
        out_lines.append("reboot")
    text = "\n".join(out_lines) + "\n"
    if len(text.encode()) >= PLAN_MAX:
        raise ProfileError("the compiled plan is 64 KiB or more; setup.exe reads at most 64 KiB")
    for line in out_lines:
        bad = sorted({c for c in line if not " " <= c <= "~"})
        if bad:
            raise ProfileError("setup.exe reads ASCII text; remove " + ", ".join(repr(c) for c in bad[:5])
                               + f" from: {line[:120]}")
    with open(os.path.join(setup_dir, "setup.ini"), "w", encoding="ascii", errors="strict", newline="\n") as f:
        f.write(text)
    with open(os.path.join(setup_dir, "profile.json"), "w", encoding="utf-8") as f:
        json.dump(raw, f, indent=2)

    if p["icons"]:
        icons_dir = os.path.join(overlay, "Impossible", "Icons")
        os.makedirs(icons_dir, exist_ok=True)
        build_icons(profile_dir, p["icons"], os.path.join(icons_dir, "icons.ires"), repo, warnings)

    added = tree_bytes(overlay)
    _need_space(added, free)
    return {"settings": len(reg_lines), "apps": apps_report, "files": files_report, "warnings": warnings,
            "skipped": skipped, "plan_bytes": len(text), "icons": len(p["icons"]),
            "added_bytes": added, "free_bytes": free}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Compile an ISO profile into an image overlay.")
    ap.add_argument("profile", help="profile directory (profile.json + payload/)")
    ap.add_argument("--overlay", required=True, help="directory to write the overlay into (emptied first)")
    ap.add_argument("--sysroot", help="the build's sysroot (default <repo>/build/sysroot)")
    ap.add_argument("--disk-info", help="the system disk's .info file (default <repo>/build/system-disk.img.info)")
    ap.add_argument("--repo", default=os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    a = ap.parse_args(argv)
    shutil.rmtree(a.overlay, ignore_errors=True)
    try:
        r = compile_profile(a.profile, a.overlay, a.repo, a.sysroot, a.disk_info)
    except (ProfileError, ValueError, OSError, json.JSONDecodeError) as e:
        print(f"[profile] invalid: {e}", file=sys.stderr)
        return 1
    print(f"[profile] {r['settings']} settings, {len(r['apps'])} apps ({r['skipped']} switched off), "
          f"{len(r['files'])} extra files, {r['icons']} icons, "
          f"plan {r['plan_bytes']} bytes", file=sys.stderr)
    for w in r["warnings"]:
        print(f"[profile] note: {w}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
