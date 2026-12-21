#!/usr/bin/env python3
"""Host tests for the ISO Studio profile compiler (tools/iso-studio/iso_profile.py).

Run: python3 -m unittest discover -s tools/iso-studio -p 'test_*.py'
"""
from __future__ import annotations

import json
import os
import shutil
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


class ProfileCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="isoprof-")
        self.dir = os.path.join(self.tmp, "profile")
        self.out = os.path.join(self.tmp, "overlay")
        os.makedirs(os.path.join(self.dir, "payload"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def save(self, profile: dict) -> None:
        with open(os.path.join(self.dir, "profile.json"), "w", encoding="utf-8") as f:
            json.dump(profile, f)

    def compile(self, profile: dict) -> tuple[dict, list[str]]:
        self.save(profile)
        report = prof.compile_profile(self.dir, self.out, REPO)
        with open(os.path.join(self.out, "Impossible", "Setup", "setup.ini"), encoding="ascii") as f:
            return report, f.read().splitlines()

    def payload(self, rel: str, data: bytes) -> str:
        write(os.path.join(self.dir, rel), data)
        return rel


class SniffTests(ProfileCase):
    def sniff(self, name: str, data: bytes) -> dict:
        return prof.sniff_installer(write(os.path.join(self.tmp, name), data))

    def test_silent_switches(self):
        self.assertEqual(self.sniff("a.exe", b"MZ" + b"\0" * 64 + b"Nullsoft")["silent_args"], "/S")
        inno = self.sniff("b.exe", b"MZ" + b"Inno Setup")
        self.assertEqual(inno["silent_args"], "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART")
        self.assertEqual(self.sniff("c.exe", b"MZ InstallShield")["silent_args"], "/s")
        self.assertEqual(self.sniff("d.exe", b"MZ WixBundle")["silent_args"], "/quiet /norestart")
        plain = self.sniff("e.exe", b"MZ plain")
        self.assertEqual((plain["action"], plain["silent_args"]), ("run", ""))

    def test_native_and_deferred_formats(self):
        self.assertEqual(self.sniff("x", b"\x7fELF....")["action"], "run")
        self.assertEqual(self.sniff("y", b"EIF!....")["action"], "run")
        self.assertEqual(self.sniff("s.reg", b"REGEDIT4")["action"], "import")
        for name in ("b.bat", "c.CMD"):
            info = self.sniff(name, b"echo x")
            self.assertEqual((info["action"], info["kind"]), ("run", "batch script"), name)
        for name in ("p.ps1", "m.msi", "a.msix", "l.deb", "i.AppImage", "z.zip", "q.xyz"):
            info = self.sniff(name, b"text")
            self.assertEqual(info["action"], "defer", name)
            self.assertTrue(info["reason"], name)

    def test_too_large_for_loader_is_deferred(self):
        info = self.sniff("big.exe", b"MZ" + b"\0" * prof.EXEC_STAGE_MAX)
        self.assertEqual(info["action"], "defer")
        self.assertIn("KiB", info["reason"])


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
            {"file": self.payload("payload/apps/tool.exe", b"\x7fELF" + b"\0" * 60), "label": "Tool", "args": "/q x"},
            {"file": self.payload("payload/apps/setup.exe", b"MZ Nullsoft"), "label": "NSIS", "args": None},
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
        p["apps"] = [{"file": self.payload("payload/apps/q.exe", b"\x7fELF"), "label": "x", "args": '"a b"'}]
        cases.append(("quotes", p))
        p = prof.empty_profile()
        p["theme"]["accent"] = "red"
        cases.append(("accent", p))
        p = prof.empty_profile()
        p["theme"]["wallpaper"] = self.payload("payload/theme/w.gif", b"GIF89a")
        cases.append(("wallpaper type", p))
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

    def test_name_collisions_are_renamed(self):
        p = prof.empty_profile()
        p["apps"] = [
            {"file": self.payload("payload/apps/a/tool.exe", b"\x7fELF"), "label": "One", "args": None},
            {"file": self.payload("payload/apps/b/TOOL.exe", b"\x7fELF"), "label": "Two", "args": None},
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
