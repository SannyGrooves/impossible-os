#!/usr/bin/env python3
"""Host tests for tools/hybrid-iso/hybrid_iso.py.

Builds a small real system-disk layout with tools/make-system-disk.c (compiled
here if build/tools/make-system-disk is absent), runs the builder, and checks:

  - every byte the GPT layout owns is unchanged (system area, primary GPT,
    every partition, backup GPT): the output is still the same disk;
  - the ISO 9660 view is well formed and the El Torito entry is UEFI,
    no-emulation, pointing at the ESP partition;
  - xorriso (when installed) reads the volume and the El Torito entry;
  - the output is reproducible for one SOURCE_DATE_EPOCH;
  - refusals: no GPT, a non-zero gap, --in == --out, a bad volume id;
    and a refused build leaves no output and no temporary file.

Run: python3 -I tools/hybrid-iso/test_hybrid_iso.py
"""

from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import hybrid_iso as hi  # noqa: E402


def _make_system_disk_tool(work: str) -> str:
    built = os.path.join(REPO, "build", "tools", "make-system-disk")
    if os.access(built, os.X_OK):
        return built
    out = os.path.join(work, "make-system-disk")
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if cc is None:
        raise unittest.SkipTest("no host C compiler to build make-system-disk")
    subprocess.run([cc, "-O2", "-o", out, os.path.join(REPO, "tools", "make-system-disk.c")],
                   check=True, timeout=120)  # deadline: one host compile
    return out


class HybridIsoTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.mkdtemp(prefix="hybrid-iso-test.")
        tool = _make_system_disk_tool(cls.work)
        cls.disk = os.path.join(cls.work, "disk.img")
        subprocess.run([tool, "-o", cls.disk, "-s", "256M", "--efi-size", "32M"],
                       check=True, stdout=subprocess.DEVNULL, timeout=120)  # deadline: fixture
        # Give the ESP recognisable content so "partition unchanged" is a real check.
        with open(cls.disk, "r+b") as f:
            f.seek(1 << 20)
            f.write(b"ESP-SENTINEL" * 100)
        cls.iso = os.path.join(cls.work, "out.iso")
        cls.result = hi.build(cls.disk, cls.iso, "IMPOSSIBLE_OS", 0, False)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.work, ignore_errors=True)

    def read(self, path, off, n):
        with open(path, "rb") as f:
            f.seek(off)
            return f.read(n)

    def test_disk_bytes_unchanged(self):
        size = os.path.getsize(self.disk)
        self.assertEqual(os.path.getsize(self.iso), size)
        # Everything outside [32 KiB, meta_end) must be identical.
        meta_end = 32768 + self.result["meta_bytes"]
        self.assertEqual(self.read(self.disk, 0, 32768), self.read(self.iso, 0, 32768))
        with open(self.disk, "rb") as a, open(self.iso, "rb") as b:
            a.seek(meta_end)
            b.seek(meta_end)
            while True:
                x, y = a.read(1 << 20), b.read(1 << 20)
                self.assertEqual(x, y)
                if not x:
                    break

    def test_gpt_still_valid(self):
        with open(self.iso, "rb") as f:
            gpt = hi.read_gpt(f, os.path.getsize(self.iso))
        self.assertEqual(len(gpt["parts"]), self.result["partitions"])

    def test_iso_descriptors(self):
        pvd = self.read(self.iso, 16 * 2048, 2048)
        self.assertEqual(pvd[0:7], b"\x01CD001\x01")
        self.assertEqual(pvd[40:72].rstrip(b" "), b"IMPOSSIBLE_OS")
        self.assertEqual(struct.unpack_from("<I", pvd, 80)[0], os.path.getsize(self.iso) // 2048)
        self.assertEqual(struct.unpack_from(">I", pvd, 84)[0], os.path.getsize(self.iso) // 2048)
        br = self.read(self.iso, 17 * 2048, 2048)
        self.assertEqual(br[0:7], b"\x00CD001\x01")
        self.assertTrue(br[7:39].startswith(b"EL TORITO SPECIFICATION"))
        term = self.read(self.iso, 18 * 2048, 7)
        self.assertEqual(term, b"\xffCD001\x01")

    def test_el_torito_points_at_esp(self):
        cat_blk = struct.unpack_from("<I", self.read(self.iso, 17 * 2048, 2048), 71)[0]
        cat = self.read(self.iso, cat_blk * 2048, 64)
        self.assertEqual(cat[0], 0x01)
        self.assertEqual(cat[1], 0xEF, "validation entry platform must be UEFI")
        self.assertEqual(cat[30:32], b"\x55\xAA")
        self.assertEqual(sum(struct.unpack("<16H", cat[0:32])) & 0xFFFF, 0)
        self.assertEqual(cat[32], 0x88)
        self.assertEqual(cat[33], 0x00, "no emulation")
        self.assertEqual(struct.unpack_from("<I", cat, 40)[0] * 2048, self.result["esp_offset"])

    def test_xorriso_reads_it(self):
        if shutil.which("xorriso") is None:
            self.skipTest("xorriso not installed")
        r = subprocess.run(["xorriso", "-indev", self.iso, "-report_el_torito", "plain",
                            "-find", "/", "-type", "f"],
                           capture_output=True, text=True, timeout=60)  # deadline: one read
        out = r.stdout + r.stderr
        self.assertIn("Volume id    : 'IMPOSSIBLE_OS'", out)
        self.assertRegex(out, r"El Torito boot img :\s+1\s+UEFI\s+y\s+none")
        self.assertIn("/EFI/ESP.IMG", out)
        self.assertIn("/README.TXT", out)

    def test_reproducible(self):
        again = os.path.join(self.work, "again.iso")
        hi.build(self.disk, again, "IMPOSSIBLE_OS", 0, False)
        meta_end = 32768 + self.result["meta_bytes"]
        self.assertEqual(self.read(self.iso, 0, meta_end), self.read(again, 0, meta_end))
        os.unlink(again)

    def _no_leftovers(self, d):
        self.assertEqual([n for n in os.listdir(d) if n.startswith(".hybrid-iso.")], [])

    def test_refuses_no_gpt(self):
        d = tempfile.mkdtemp(dir=self.work)
        blank = os.path.join(d, "blank.img")
        with open(blank, "wb") as f:
            f.truncate(64 << 20)
        with self.assertRaises(hi.Refused):
            hi.build(blank, os.path.join(d, "o.iso"), "X", 0, False)
        self.assertFalse(os.path.exists(os.path.join(d, "o.iso")))
        self._no_leftovers(d)

    def test_refuses_dirty_gap(self):
        d = tempfile.mkdtemp(dir=self.work)
        dirty = os.path.join(d, "dirty.img")
        shutil.copyfile(self.disk, dirty)
        with open(dirty, "r+b") as f:
            f.seek(40000)
            f.write(b"\x01")
        with self.assertRaises(hi.Refused):
            hi.build(dirty, os.path.join(d, "o.iso"), "X", 0, False)
        self.assertFalse(os.path.exists(os.path.join(d, "o.iso")))
        self._no_leftovers(d)
        hi.build(dirty, os.path.join(d, "o.iso"), "X", 0, True)  # --force overwrites
        os.unlink(dirty)
        os.unlink(os.path.join(d, "o.iso"))

    def test_refuses_same_file(self):
        with self.assertRaises(hi.Refused):
            hi.build(self.disk, self.disk, "X", 0, False)

    def test_refuses_bad_volume_id(self):
        with self.assertRaises(hi.Refused):
            hi.build(self.disk, os.path.join(self.work, "v.iso"), "lower case", 0, False)

    def test_cli_exit_codes(self):
        r = subprocess.run([sys.executable, "-I", os.path.join(HERE, "hybrid_iso.py"),
                            "--in", self.disk, "--out", self.disk],
                           capture_output=True, text=True, timeout=60)  # deadline: refusal
        self.assertEqual(r.returncode, 1)
        self.assertIn("refused", r.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=1)
