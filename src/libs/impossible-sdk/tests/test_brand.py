"""The icons are what Windows and Impossible OS can use."""
import re
import struct
import sys
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import brand


class Brand(unittest.TestCase):
    def test_the_icons_use_only_what_the_os_renders(self):
        """The system SVG profile of Impossible OS: no mask, filter, text or CSS, and every gradient is there."""
        allowed = {"svg", "defs", "linearGradient", "stop", "path", "rect", "circle"}
        icons = sorted((brand.BRAND / "icon").glob("*.svg"))
        self.assertEqual(len(icons), 2 + len(brand.SMALL))
        for path in icons:
            text = path.read_text(encoding="utf-8")
            self.assertEqual({e.tag.split("}")[1] for e in ET.fromstring(text).iter()} - allowed, set(), path.name)
            self.assertEqual(set(re.findall(r"url\(#([^)]+)\)", text)) - set(re.findall(r'id="([^"]+)"', text)), set(), path.name)
            self.assertNotIn("style=", text, path.name)

    def test_the_icon_file_has_every_size(self):
        data = (brand.BRAND / "icon.ico").read_bytes()
        count = struct.unpack_from("<H", data, 4)[0]
        self.assertEqual(sorted(data[6 + 16 * i] or 256 for i in range(count)), [16, 20, 24, 32, 48, 64, 256])

    def test_pinned_runtime_licences_are_present(self):
        import hashlib
        import json

        manifest = json.loads((ROOT / "toolchain.json").read_text(encoding="utf-8"))
        rt = next(s for s in manifest["sources"] if s["name"] == "llvm-runtimes")
        version = rt["version"]
        expected = {
            "libcxx": ("libc++", "539dd7aed86e8a4f12cbdd0e6c50c189c7d74847e4fecc64ce2c6ee3a01da38b"),
            "libcxxabi": ("libc++abi", "e2b35be49f7284a45b7baca8fc7b3ab7440e7902392b2528a457816b5bb2a15c"),
            "libunwind": ("libunwind", "b5efebcaca80879234098e52d1725e6d9eb8fb96a19fce625d39184b705f7b6d"),
        }
        for comp, (display, body_sha) in expected.items():
            path = ROOT / "licenses" / f"LLVM-{comp}.txt"
            self.assertTrue(path.is_file(), f"missing licence notice {path}")
            raw = path.read_bytes()
            sep = b"\n\n"
            self.assertIn(sep, raw, f"{path} missing local component/version header")
            head_bytes, body_bytes = raw.split(sep, 1)
            head = head_bytes.decode("utf-8")
            self.assertIn(display, head, f"{path} header must name {display}")
            self.assertIn(version, head, f"{path} header must name pinned version {version}")
            self.assertEqual(
                hashlib.sha256(body_bytes).hexdigest(),
                body_sha,
                f"{path} upstream LICENSE.TXT body drifted from LLVM {version}",
            )
            upstream = ROOT / "build" / "llvm-runtimes" / comp / "LICENSE.TXT"
            if upstream.is_file():
                self.assertEqual(body_bytes, upstream.read_bytes(), f"{path} body differs from {upstream}")


if __name__ == "__main__":
    unittest.main()
