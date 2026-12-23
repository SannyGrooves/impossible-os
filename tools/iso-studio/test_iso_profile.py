#!/usr/bin/env python3
"""Host tests for the ISO Studio profile compiler (tools/iso-studio/iso_profile.py).

Run: python3 -m unittest discover -s tools/iso-studio -p 'test_*.py'
"""
from __future__ import annotations

import json
import os
import shutil
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import iso_profile as prof  # noqa: E402


def write(path: str, data: bytes) -> str:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    return path


def elf(vaddr: int = 0x800000, machine: int = 62, ptype: int = 1) -> bytes:
    """A one-segment ELF64 executable header."""
    return (b"\x7fELF\x02\x01\x01" + b"\0" * 9 + struct.pack("<HHIQQQIHHHHHH", 2, machine, 1, vaddr, 64, 0, 0, 64, 56, 1, 0, 0, 0)
            + struct.pack("<IIQQQQQQ", ptype, 5, 0, vaddr, vaddr, 120, 0x1000, 0x1000))


def pe(imports: dict | None = None, machine: int = 0x8664, chars: int = 0x22, subsystem: int = 3,
       tail: bytes = b"") -> bytes:
    """A PE32+ file with one section at RVA 0x1000 holding its import table."""
    imports = imports or {}
    base, body = 0x1000, bytearray(20 * (len(imports) + 1))
    for i, (dll, names) in enumerate(imports.items()):
        hints = []
        for n in names:
            hints.append(base + len(body))
            body += b"\0\0" + n.encode() + b"\0"
        nm = base + len(body)
        body += dll.encode() + b"\0"
        ilt = base + len(body)
        body += struct.pack(f"<{len(hints) + 1}Q", *hints, 0)
        struct.pack_into("<IIIII", body, 20 * i, ilt, 0, 0, nm, ilt)
    opt = bytearray(112 + 16 * 8)
    struct.pack_into("<H", opt, 0, 0x20B)
    struct.pack_into("<H", opt, 68, subsystem)
    if imports:
        struct.pack_into("<II", opt, 120, base, len(body))
    head = b"MZ" + b"\0" * 58 + struct.pack("<I", 64) + b"PE\0\0" \
        + struct.pack("<HHIIIHH", machine, 1, 0, 0, 0, len(opt), chars) + bytes(opt) \
        + b".rdata\0\0" + struct.pack("<IIII", len(body), base, len(body), 512) + b"\0" * 16
    return head.ljust(512, b"\0") + bytes(body) + tail


PNG = b"\x89PNG\r\n\x1a\n"


class ProfileCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="isoprof-")
        self.dir = os.path.join(self.tmp, "profile")
        self.out = os.path.join(self.tmp, "overlay")
        self.sysroot = os.path.join(self.tmp, "sysroot")
        self.info = os.path.join(self.tmp, "disk.info")
        os.makedirs(os.path.join(self.dir, "payload"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def save(self, profile: dict) -> None:
        with open(os.path.join(self.dir, "profile.json"), "w", encoding="utf-8") as f:
            json.dump(profile, f)

    def compile(self, profile: dict) -> tuple[dict, list[str]]:
        self.save(profile)
        report = prof.compile_profile(self.dir, self.out, REPO, self.sysroot, self.info)
        with open(os.path.join(self.out, "Impossible", "Setup", "setup.ini"), encoding="ascii") as f:
            return report, f.read().splitlines()

    def payload(self, rel: str, data: bytes) -> str:
        write(os.path.join(self.dir, rel), data)
        return rel


class SniffTests(ProfileCase):
    def sniff(self, name: str, data: bytes) -> dict:
        return prof.sniff_installer(write(os.path.join(self.tmp, name), data))

    def test_silent_switches(self):
        self.assertEqual(self.sniff("a.exe", pe(tail=b"Nullsoft"))["silent_args"], "/S")
        inno = self.sniff("b.exe", pe(tail=b"Inno Setup"))
        self.assertEqual(inno["silent_args"], "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART")
        self.assertEqual(self.sniff("c.exe", pe(tail=b"InstallShield"))["silent_args"], "/s")
        self.assertEqual(self.sniff("d.exe", pe(tail=b"WixBundle"))["silent_args"], "/quiet /norestart")
        plain = self.sniff("e.exe", pe())
        self.assertEqual((plain["action"], plain["silent_args"], plain["warning"]), ("run", "", ""))

    def test_native_and_deferred_formats(self):
        self.assertEqual(self.sniff("x", elf())["action"], "run")
        self.assertEqual(self.sniff("y", b"EIF!....")["action"], "run")
        self.assertEqual(self.sniff("s.reg", b"REGEDIT4")["action"], "import")
        for name in ("b.bat", "c.CMD"):
            info = self.sniff(name, b"echo x")
            self.assertEqual((info["action"], info["kind"], info["warning"]), ("run", "batch script", ""), name)
        for name in ("p.ps1", "m.msi", "a.msix", "l.deb", "i.AppImage", "z.zip", "q.xyz"):
            info = self.sniff(name, b"text")
            self.assertEqual(info["action"], "defer", name)
            self.assertTrue(info["reason"], name)

    def test_programs_the_loader_refuses_are_deferred(self):
        for what, data, words in (
                ("32-bit", pe(machine=0x14C), "32-bit"), ("arm", pe(machine=0xAA64), "ARM64"),
                ("dll", pe(chars=0x2022), "DLL"), ("driver", pe(subsystem=11), "driver"),
                ("web page", b"<!DOCTYPE html>", "not a program"), ("dos", b"MZ" + b"\0" * 200, "no PE header"),
                ("cut short", b"MZ", "truncated"), ("linux", elf(vaddr=0x400000), "another system"),
                ("dynamic", elf(ptype=3), "Linux runtime"), ("arm elf", elf(machine=183), "64-bit x86")):
            with self.subTest(what):
                info = self.sniff("t.exe", data)
                self.assertEqual(info["action"], "defer")
                self.assertIn(words, info["reason"])

    def test_missing_windows_functions_are_a_warning(self):
        ok = self.sniff("ok.exe", pe({"KERNEL32.dll": ["CloseHandle", "WriteFile"], "ntdll.dll": ["NtClose"]}))
        self.assertEqual((ok["action"], ok["warning"]), ("run", ""))
        bad = self.sniff("gui.exe", pe({"kernel32.dll": ["CloseHandle", "HeapAlloc"], "USER32.dll": ["MessageBoxW"]}))
        self.assertEqual(bad["action"], "run")
        self.assertIn("2 Windows functions", bad["warning"])
        self.assertIn("user32.dll", bad["warning"])

    def test_batch_commands_cmd_cannot_run_are_a_warning(self):
        self.assertIn("line 2 uses 'if'", self.sniff("i.bat", b"@echo off\r\nif exist x echo y\r\n")["warning"])
        self.assertEqual(self.sniff("k.bat", b":: note\r\nrem if\r\nformat\r\n")["warning"], "")

    def test_too_large_for_loader_is_deferred(self):
        info = self.sniff("big.exe", pe(tail=b"\0" * prof.EXEC_STAGE_MAX))
        self.assertEqual(info["action"], "defer")
        self.assertIn("KiB", info["reason"])

    def test_constants_match_the_sources(self):
        def text(*p):
            with open(os.path.join(REPO, *p), encoding="utf-8") as f:
                return f.read()
        self.assertIn("EXEC_KMALLOC_STAGE_MAX  (512u * 1024u)", text("include", "kernel", "exec.h"))
        setup = text("user", "setup.c")
        for name, value in (("PLAN_MAX", prof.PLAN_MAX), ("PATH_MAX_LEN", prof.SETUP_PATH_MAX),
                            ("ARGV_MAX", prof.ARGS_MAX + 2)):
            self.assertRegex(setup, rf"#define {name}\s+{value}\b")
        self.assertIn("CloseHandle", prof._kernel_exports()["kernel32.dll"])
        self.assertIn("NtClose", prof._kernel_exports()["ntdll.dll"])


class RegTests(unittest.TestCase):
    def test_parse_types_and_warnings(self):
        text = "\r\n".join([
            "Windows Registry Editor Version 5.00", "",
            r"[HKEY_LOCAL_MACHINE\SOFTWARE\Demo]",
            r'"Str"="a \"quoted\" C:\\path"',
            '"Num"=dword:0000002a',
            '@="default"',
            '"Q"=hex(b):01,00,00,00,00,00,00,00',
            '"E"=hex(2):25,00,41,00,25,00,00,00',
            '"Bin"=hex:01,02',
            '"Gone"=-',
            r"[-HKEY_CURRENT_USER\Old]",
            r"[HKEY_CLASSES_ROOT\.txt]",
            '@="txtfile"',
        ])
        entries, warnings = prof.parse_reg(text)
        got = {(e["root"], e["name"]): (e["type"], e["data"]) for e in entries}
        self.assertEqual(got[("HKLM", "Str")], ("sz", 'a "quoted" C:\\path'))
        self.assertEqual(got[("HKLM", "Num")], ("dword", "0x0000002a"))
        self.assertEqual(got[("HKLM", "")], ("sz", "default"))
        self.assertEqual(got[("HKLM", "Q")], ("qword", "1"))
        self.assertEqual(got[("HKLM", "E")], ("expand_sz", "%A%"))
        self.assertEqual(got[("HKCR", "")], ("sz", "txtfile"))
        self.assertEqual(len(warnings), 3, warnings)

    def test_continuation_lines(self):
        entries, _ = prof.parse_reg('[HKEY_LOCAL_MACHINE\\K]\n"E"=hex(2):41,00,\\\n  42,00,00,00\n')
        self.assertEqual(entries[0]["data"], "AB")

    def test_bad_hex_is_a_profile_error(self):
        with self.assertRaises(prof.ProfileError):
            prof.parse_reg('[HKEY_LOCAL_MACHINE\\K]\n"Q"=hex(b):zz\n')

    def test_check_entry_refusals(self):
        bad = [
            {"root": "HKXX", "key": "A", "name": "n", "type": "sz", "data": ""},
            {"root": "HKLM", "key": "", "name": "n", "type": "sz", "data": ""},
            {"root": "HKLM", "key": "A", "name": "n", "type": "binary", "data": ""},
            {"root": "HKLM", "key": "A", "name": "n", "type": "dword", "data": "0x100000000"},
            {"root": "HKLM", "key": "A", "name": "n", "type": "dword", "data": "ten"},
            {"root": "HKLM", "key": "A|B", "name": "n", "type": "sz", "data": ""},
            {"root": "HKLM", "key": "A", "name": "n", "type": "sz", "data": "x\ny"},
        ]
        for e in bad:
            with self.assertRaises(prof.ProfileError, msg=str(e)):
                prof.check_entry(e)
        self.assertEqual(prof.check_entry({"root": "HKEY_LOCAL_MACHINE", "key": "\\A\\B\\", "name": "n",
                                           "type": "dword", "data": "10"}),
                         "reg HKLM|A\\B|n|dword|0xa")


class CompileTests(ProfileCase):
    def test_empty_profile_compiles(self):
        report, lines = self.compile(prof.empty_profile())
        self.assertEqual(lines[2], "version 1")
        self.assertEqual(lines[-1], "reboot")
        self.assertEqual(report["apps"], [])
        self.assertGreater(report["settings"], 0)

    def test_full_profile(self):
        p = prof.empty_profile()
        p["apps"] = [
            {"file": self.payload("payload/apps/tool.exe", elf()), "label": "Tool", "args": "/q x"},
            {"file": self.payload("payload/apps/setup.exe", pe(tail=b"Nullsoft")), "label": "NSIS", "args": None},
            {"file": self.payload("payload/apps/s.ps1", b"Write-Host"), "label": "Script", "args": None},
            {"file": self.payload("payload/apps/i.bat", b"@echo off\r\nver\r\n"), "label": "Batch", "args": None},
            {"file": self.payload("payload/apps/v.reg", b'REGEDIT4\n[HKEY_LOCAL_MACHINE\\SOFTWARE\\V]\n"A"="1"\n'),
             "label": "Values", "args": None},
        ]
        p["theme"].update(mode="light", accent="#E81123",
                          wallpaper=self.payload("payload/theme/w.jpg", b"\xff\xd8\xff"), wallpaper_mode="fit")
        p["defaults"]["browser"] = {"name": "Browser", "command": "C:\\Apps\\b.exe %1"}
        p["defaults"]["file_types"] = [{"ext": ".txt", "progid": "txtfile", "command": "notepad.exe %1"}]
        p["environment"] = [{"name": "A", "value": "1", "scope": "system"},
                            {"name": "B", "value": "2", "scope": "user"}]
        p["power"]["power_button"] = "sleep"
        p["audio"].update(volume=40, muted=True, driver="hda")
        report, lines = self.compile(p)
        text = "\n".join(lines)
        self.assertIn("run C:\\Impossible\\Setup\\Apps\\tool.exe|/q x|Tool", lines)
        self.assertIn("run C:\\Impossible\\Setup\\Apps\\setup.exe|/S|NSIS", lines)
        self.assertTrue(any(x.startswith("defer C:\\Impossible\\Setup\\Apps\\s.ps1|") for x in lines))
        self.assertIn("run C:\\Impossible\\Setup\\Apps\\i.bat||Batch", lines)
        self.assertIn("reg HKLM|SOFTWARE\\V|A|sz|1", lines)
        self.assertIn("reg HKCU|Software\\Impossible\\Theme|AccentColor|dword|0xe81123", lines)
        self.assertIn("reg HKLM|SYSTEM\\Theme|Wallpaper|sz|C:\\Impossible\\Setup\\Theme\\wallpaper.jpg", lines)
        self.assertIn("reg HKLM|" + prof.ENV_SYSTEM_KEY + "|A|sz|1", lines)
        self.assertIn("reg HKCU|Environment|B|sz|2", lines)
        self.assertIn("reg HKLM|SYSTEM\\PowerControl|PowerButtonAction|dword|0x1", lines)
        self.assertIn("HKCR|.txt||sz|txtfile", text)
        # Every reg line comes before the first run/defer line, so apps see the settings.
        kinds = [x.split(" ", 1)[0] for x in lines if not x.startswith("#")]
        self.assertEqual(kinds[0], "version")
        first_app = min(i for i, k in enumerate(kinds) if k in ("run", "defer"))
        self.assertNotIn("reg", kinds[first_app:])
        for name in ("tool.exe", "setup.exe", "s.ps1", "v.reg"):
            self.assertTrue(os.path.isfile(os.path.join(self.out, "Impossible", "Setup", "Apps", name)))
        self.assertTrue(os.path.isfile(os.path.join(self.out, "Impossible", "Setup", "Theme", "wallpaper.jpg")))
        self.assertEqual(len(report["apps"]), 5)

    def test_no_reboot(self):
        p = prof.empty_profile()
        p["first_boot"]["reboot"] = False
        _, lines = self.compile(p)
        self.assertNotIn("reboot", lines)

    def test_refusals(self):
        cases = []
        p = prof.empty_profile()
        p["apps"] = [{"file": "../../etc/passwd", "label": "x", "args": None}]
        cases.append(("outside payload", p))
        p = prof.empty_profile()
        p["apps"] = [{"file": "payload/apps/missing.exe", "label": "x", "args": None}]
        cases.append(("missing", p))
        p = prof.empty_profile()
        p["apps"] = [{"file": self.payload("payload/apps/q.exe", elf()), "label": "x", "args": '/D="a b'}]
        cases.append(("quotes", p))
        p = prof.empty_profile()
        p["theme"]["accent"] = "red"
        cases.append(("accent", p))
        p = prof.empty_profile()
        p["theme"]["wallpaper"] = self.payload("payload/theme/w.gif", b"GIF89a")
        cases.append(("wallpaper type", p))
        p = prof.empty_profile()
        p["theme"]["wallpaper"] = self.payload("payload/theme/w.png", b"RIFF....WEBP")
        cases.append(("wallpaper content", p))
        p = prof.empty_profile()
        p["apps"] = [{"file": self.payload("payload/apps/q.exe", elf()), "label": "x", "args": "a " * 30}]
        cases.append(("too many arguments", p))
        p = prof.empty_profile()
        p["power"]["sleep_minutes"] = None
        cases.append(("not a number", p))
        p = prof.empty_profile()
        p["apps"] = {}
        cases.append(("wrong shape", p))
        p = prof.empty_profile()
        p["environment"] = [{"name": "Caf\u00e9", "value": "1", "scope": "system"}]
        cases.append(("non-ascii", p))
        p = prof.empty_profile()
        p["schema"] = 99
        cases.append(("schema", p))
        for what, prof_ in cases:
            with self.subTest(what):
                self.save(prof_)
                with self.assertRaises(prof.ProfileError):
                    prof.compile_profile(self.dir, self.out, REPO)

    def test_apps_switched_off_quotes_and_duplicates(self):
        p = prof.empty_profile()
        exe = self.payload("payload/apps/a.exe", elf())
        p["name"] = "Sander\u2019s OS"
        p["apps"] = [{"file": exe, "label": "Caf\u00e9", "args": '/D="C:\\My Apps" /q'},
                     {"file": exe, "label": "Again", "args": None},
                     {"file": "payload/apps/gone.exe", "label": "Off", "args": None, "enabled": False}]
        report, lines = self.compile(p)
        self.assertIn('run C:\\Impossible\\Setup\\Apps\\a.exe|/D="C:\\My Apps" /q|Cafe', lines)
        self.assertEqual((len(report["apps"]), report["skipped"]), (2, 1))
        self.assertTrue(any("installed twice" in w for w in report["warnings"]))
        self.assertEqual(prof.split_args('/D="C:\\My Apps" /q', "x"), ["/D=C:\\My Apps", "/q"])

    def test_long_names_keep_their_extension(self):
        for name in ("n" * 100 + ".exe", "C:\\dir\\" + "x" * 80 + ".bat"):
            got = prof.win_name(name)
            self.assertLessEqual(len(got), prof.NAME_MAX)
            self.assertEqual(got[-4:], name[-4:])
        self.assertEqual(prof.win_name(".."), "file")

    def test_reg_value_that_cannot_be_carried_is_left_out(self):
        p = prof.empty_profile()
        p["apps"] = [{"file": self.payload("payload/apps/v.reg", 'REGEDIT4\n[HKEY_LOCAL_MACHINE\\V]\n"A"="a|b"\n"B"="\u00e9"\n"C"="ok"\n'
                                           .encode()), "label": "V", "args": None}]
        report, lines = self.compile(p)
        self.assertIn("reg HKLM|V|C|sz|ok", lines)
        self.assertEqual(sum("left out" in w for w in report["warnings"]), 2)

    def test_extra_files(self):
        os.makedirs(os.path.join(self.sysroot, "Users", "Default"))
        write(os.path.join(self.sysroot, "cmd.exe"), elf())
        src = self.payload("payload/files/a.txt", b"hi")
        p = prof.empty_profile()
        p["files"] = [{"file": src, "dest": "c:/users/default/"}, {"file": src, "dest": "C:\\New\\b.txt"}]
        report, _ = self.compile(p)
        self.assertEqual([x["path"] for x in report["files"]], ["C:\\users\\default\\a.txt", "C:\\New\\b.txt"])
        # Laid over the sysroot, so it takes the case the image already uses.
        self.assertTrue(os.path.isfile(os.path.join(self.out, "Users", "Default", "a.txt")))
        for dest in ("C:\\cmd.exe", "C:\\CMD.EXE\\x\\", "C:\\..\\x", "D:\\", "C:\\Impossible\\System32\\", "C:\\a|b", "C:\\a.\\"):
            with self.subTest(dest), self.assertRaises(prof.ProfileError):
                shutil.rmtree(self.out)
                p["files"] = [{"file": src, "dest": dest}]
                self.compile(p)

    def test_open_command_program_is_checked(self):
        write(os.path.join(self.sysroot, "cmd.exe"), elf())
        p = prof.empty_profile()
        p["defaults"]["file_types"] = [{"ext": ".txt", "command": "CMD /c echo %1"},
                                       {"ext": ".log", "command": "C:\\notepad.exe %1"}]
        report, _ = self.compile(p)
        hits = [w for w in report["warnings"] if "is not in the image" in w]
        self.assertEqual(len(hits), 1, hits)
        self.assertIn(".log: C:\\notepad.exe", hits[0])

    def test_space_is_checked(self):
        os.makedirs(self.sysroot)
        write(self.info, b"IXFS_SIZE=1048576\nIXFS_B_SIZE=2097152\n")
        p = prof.empty_profile()
        p["apps"] = [{"file": self.payload("payload/apps/a.zip", b"\0" * 900_000), "label": "x", "args": None}]
        report, _ = self.compile(p)
        self.assertLess(report["added_bytes"], report["free_bytes"])
        self.payload("payload/apps/a.zip", b"\0" * 1_200_000)
        with self.assertRaisesRegex(prof.ProfileError, "MiB free"):
            self.compile(p)

    def test_name_collisions_are_renamed(self):
        p = prof.empty_profile()
        p["apps"] = [
            {"file": self.payload("payload/apps/a/tool.exe", elf()), "label": "One", "args": None},
            {"file": self.payload("payload/apps/b/TOOL.exe", elf()), "label": "Two", "args": None},
        ]
        report, _ = self.compile(p)
        paths = [a["path"].lower() for a in report["apps"]]
        self.assertEqual(len(set(paths)), 2)

    @unittest.skipUnless(os.path.isfile(os.path.join(REPO, "build", "tools", "irespack")),
                         "build/tools/irespack is built by scripts/build.sh")
    def test_icon_pack(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("Pillow is not installed")
        png = os.path.join(self.dir, "payload", "icons", "mine.png")
        os.makedirs(os.path.dirname(png))
        Image.new("RGBA", (256, 256), (255, 0, 0, 255)).save(png)
        p = prof.empty_profile()
        p["icons"] = [{"name": "computer", "file": "payload/icons/mine.png"}]
        report, _ = self.compile(p)
        ires = os.path.join(self.out, "Impossible", "Icons", "icons.ires")
        self.assertTrue(os.path.getsize(ires) > 0)
        self.assertEqual(report["icons"], 1)


if __name__ == "__main__":
    unittest.main()
