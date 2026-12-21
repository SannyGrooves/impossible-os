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
import json
import os
import re
import shutil
import subprocess
import sys

SCHEMA = 1
WIN_SETUP = "C:\\Impossible\\Setup"
EXEC_STAGE_MAX = 512 * 1024          # include/kernel/exec.h EXEC_KMALLOC_STAGE_MAX
ICON_SIZES = (16, 24, 32, 48, 64, 72, 96, 128, 256)
SAFE_NAME = re.compile(r"[^A-Za-z0-9._-]")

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
        "first_boot": {"reboot": True},
    }


def merged(profile: dict) -> dict:
    """The profile with every missing section filled from the defaults."""
    base = empty_profile()
    for k, v in profile.items():
        if isinstance(v, dict) and isinstance(base.get(k), dict):
            base[k].update(v)
        else:
            base[k] = v
    return base


def _field(value, what: str) -> str:
    """A setup.ini field: no '|', no line breaks, no quotes (argv is split on spaces)."""
    s = "" if value is None else str(value)
    if any(c in s for c in "|\r\n\0"):
        raise ProfileError(f"{what}: '|' and line breaks are not allowed ({s!r})")
    return s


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

def sniff_installer(path: str) -> dict:
    """Kind of file, how setup.exe treats it, and a silent-switch guess."""
    ext = os.path.splitext(path)[1].lower()
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        head = f.read(4)
        f.seek(0)
        body = f.read(8 << 20)
    kind, action, args, reason = "file", "defer", "", ""
    if head[:2] == b"MZ":
        kind, action = "PE executable", "run"
        if b"Nullsoft" in body:
            kind, args = "NSIS installer", "/S"
        elif b"Inno Setup" in body:
            kind, args = "Inno Setup installer", "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART"
        elif b"InstallShield" in body:
            kind, args = "InstallShield installer", "/s"
        elif b"WixBundle" in body or b"WiX Toolset" in body:
            kind, args = "WiX bundle", "/quiet /norestart"
    elif head == b"\x7fELF":
        kind, action = "ELF executable", "run"
    elif head == b"EIF!":
        kind, action = "EIF executable", "run"
    elif ext == ".msi":
        kind, reason = "Windows Installer package", "needs msiexec (Windows Installer is not built yet)"
    elif ext == ".ps1":
        kind, reason = "PowerShell script", "needs a PowerShell host (not built yet)"
    elif ext in (".bat", ".cmd"):
        # setup.exe runs it as `cmd.exe /c <file>`: one command per line, with
        # cmd's built-ins, programs and associations; no set/if/goto/for yet.
        kind, action = "batch script", "run"
    elif ext == ".reg":
        kind, action = "registry file", "import"
    elif ext in (".msix", ".appx", ".msixbundle", ".appxbundle"):
        kind, reason = "MSIX/AppX package", "needs the app package deployment service (not built yet)"
    elif ext in (".deb", ".rpm", ".appimage", ".sh", ".flatpak"):
        kind, reason = "Linux package", "needs the Linux compatibility layer's package support (not built yet)"
    elif ext in (".zip", ".7z", ".tar", ".gz"):
        kind, reason = "archive", "archives are copied but not unpacked yet"
    else:
        reason = "unknown installer format"
    if action == "run" and size > EXEC_STAGE_MAX:
        action = "defer"
        reason = f"{size // 1024} KiB is more than the {EXEC_STAGE_MAX // 1024} KiB the loader stages today"
    return {"kind": kind, "action": action, "silent_args": args, "reason": reason, "size": size}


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
        v = int(pw.get(field, 0))
        if not 0 <= v <= 1440:
            raise ProfileError(f"power {field}: 0..1440 minutes (0 = never)")
        out.append(_reg("HKLM", "SYSTEM\\PowerControl", name, "dword", v))

    a = p["audio"]
    vol = int(a.get("volume", 70))
    if not 0 <= vol <= 100:
        raise ProfileError("audio volume: 0..100")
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
    return f"reg {root}|{key}|{_field(e.get('name', ''), 'value name')}|{typ}|{data}"


# ---------------------------------------------------------------------------
# Compile
# ---------------------------------------------------------------------------

def win_name(name: str) -> str:
    base = SAFE_NAME.sub("_", os.path.basename(name))[:60] or "file"
    return base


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


def compile_profile(profile_dir: str, overlay: str, repo: str) -> dict:
    """Validate the profile and write the overlay tree. Returns a report."""
    with open(os.path.join(profile_dir, "profile.json"), encoding="utf-8") as f:
        raw = json.load(f)
    if raw.get("schema") != SCHEMA:
        raise ProfileError(f"profile schema {raw.get('schema')!r}: this builder reads schema {SCHEMA}")
    p = merged(raw)
    warnings: list[str] = []
    setup_dir = os.path.join(overlay, "Impossible", "Setup")
    apps_dir = os.path.join(setup_dir, "Apps")
    os.makedirs(apps_dir, exist_ok=True)

    wallpaper_win = None
    if p["theme"].get("wallpaper"):
        wp = _payload(profile_dir, p["theme"]["wallpaper"], "wallpaper")
        ext = os.path.splitext(wp)[1].lower()
        if ext not in (".jpg", ".jpeg", ".png", ".bmp"):
            raise ProfileError("wallpaper: use a .jpg, .png or .bmp file")
        os.makedirs(os.path.join(setup_dir, "Theme"), exist_ok=True)
        shutil.copyfile(wp, os.path.join(setup_dir, "Theme", "wallpaper" + ext))
        wallpaper_win = f"{WIN_SETUP}\\Theme\\wallpaper{ext}"

    lines = ["# Impossible OS first-boot plan, compiled from profile.json by tools/iso-studio/iso_profile.py",
             f"# profile: {_field(p.get('name', ''), 'profile name')}",
             "version 1"]
    entries = settings_entries(p, wallpaper_win)
    apps_report = []
    used = set()
    for i, app in enumerate(p["apps"], 1):
        label = _field(app.get("label") or os.path.basename(app.get("file", "")), "app label")
        src = _payload(profile_dir, app.get("file", ""), f"app {label}")
        info = sniff_installer(src)
        name = win_name(src)
        while name.lower() in used:
            name = f"{i}_{name}"
        used.add(name.lower())
        shutil.copyfile(src, os.path.join(apps_dir, name))
        win_path = f"{WIN_SETUP}\\Apps\\{name}"
        args = app.get("args")
        args = info["silent_args"] if args is None else args
        if '"' in str(args):
            raise ProfileError(f"app {label}: quotes in arguments are not supported (they are split on spaces)")
        action = info["action"]
        if action == "import":
            with open(src, encoding="utf-8-sig", errors="replace") as f:
                text = f.read()
            if text.startswith("\ufeff") or "\0" in text:
                with open(src, "rb") as fb:
                    text = fb.read().decode("utf-16", "replace")
            reg_entries, w = parse_reg(text)
            entries += reg_entries
            warnings += [f"{label}: {x}" for x in w]
        elif action == "run":
            lines.append(f"run {win_path}|{_field(args, label + ' arguments')}|{label}")
        else:
            lines.append(f"defer {win_path}|{info['reason']}|{label}")
            warnings.append(f"{label}: deferred, {info['reason']}")
        apps_report.append({"label": label, "kind": info["kind"], "action": action,
                            "args": args, "path": win_path, "reason": info["reason"]})

    reg_lines = [check_entry(e) for e in entries]
    out_lines = lines[:3] + reg_lines + lines[3:]
    if p["first_boot"].get("reboot", True):
        out_lines.append("reboot")
    text = "\n".join(out_lines) + "\n"
    if len(text.encode()) >= 65536:
        raise ProfileError("the compiled plan is 64 KiB or more; setup.exe reads at most 64 KiB")
    bad = sorted({c for c in text if ord(c) > 126 or (ord(c) < 32 and c != "\n")})
    if bad:
        raise ProfileError("setup.exe reads ASCII text; remove " + ", ".join(repr(c) for c in bad[:5]))
    with open(os.path.join(setup_dir, "setup.ini"), "w", encoding="ascii", errors="strict", newline="\n") as f:
        f.write(text)
    with open(os.path.join(setup_dir, "profile.json"), "w", encoding="utf-8") as f:
        json.dump(raw, f, indent=2)

    if p["icons"]:
        icons_dir = os.path.join(overlay, "Impossible", "Icons")
        os.makedirs(icons_dir, exist_ok=True)
        build_icons(profile_dir, p["icons"], os.path.join(icons_dir, "icons.ires"), repo, warnings)

    return {"settings": len(reg_lines), "apps": apps_report, "warnings": warnings,
            "plan_bytes": len(text), "icons": len(p["icons"])}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Compile an ISO profile into an image overlay.")
    ap.add_argument("profile", help="profile directory (profile.json + payload/)")
    ap.add_argument("--overlay", required=True, help="directory to write the overlay into (emptied first)")
    ap.add_argument("--repo", default=os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    a = ap.parse_args(argv)
    shutil.rmtree(a.overlay, ignore_errors=True)
    try:
        r = compile_profile(a.profile, a.overlay, a.repo)
    except (ProfileError, ValueError, OSError, json.JSONDecodeError) as e:
        print(f"[profile] invalid: {e}", file=sys.stderr)
        return 1
    print(f"[profile] {r['settings']} settings, {len(r['apps'])} apps, {r['icons']} icons, "
          f"plan {r['plan_bytes']} bytes", file=sys.stderr)
    for w in r["warnings"]:
        print(f"[profile] note: {w}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
