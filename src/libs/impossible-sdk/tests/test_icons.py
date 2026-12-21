"""Unit tests for the Impossible Symbols CI gate (tools/check_icons.py)."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import check_icons

sys.path.insert(0, str(ROOT / "icons" / "source"))


def _alpha(name, n):
    from glyphs2 import GLYPHS
    from render import raster, svg
    parts = GLYPHS[name]["fn"](n)
    return raster(svg(parts, n, "regular", {"fg": "#000000", "acc": "#000000", "bg": "#fff"}), n).split()[3]


class IconGateTests(unittest.TestCase):
    def test_repo_manifest_verdicts_and_final_calls_pass(self):
        self.assertEqual(check_icons.check_verdicts(ROOT / "icons"), [])

    def test_unreviewed_glyph_is_refused(self):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            (d / "review").mkdir()
            (d / "manifest.json").write_text(json.dumps([
                {"name": "GoodGlyph"},
                {"name": "FinalCallGlyph"},
                {"name": "UnreviewedGlyph"},
            ]), encoding="utf-8")
            (d / "review" / "astra-verdicts.json").write_text(json.dumps({
                "GoodGlyph": {"verdict": "PASS", "defects": []},
                "FinalCallGlyph": {"verdict": "FAIL", "defects": ["cap"]},
            }), encoding="utf-8")
            (d / "README.md").write_text(
                "# Icons\n\n## Review record\n\n- **FinalCallGlyph:** kept.\n",
                encoding="utf-8",
            )
            errors = check_icons.check_verdicts(d)
            self.assertEqual(len(errors), 1)
            self.assertIn("UnreviewedGlyph", errors[0])


class DiagonalEndTests(unittest.TestCase):
    """A stroke end must ink its last pixel fully in the resvg cards: a grey end frays every arrowhead and chevron."""

    def test_arrowhead_and_chevron_ends_are_solid(self):
        # Back: head arm ends at pixel (7, 1) and (7, 13) on the 16 grid; ChevronDown ends at (1, 4) and (13, 4).
        for name, n, pts in (("Back", 16, [(7, 1), (7, 13)]), ("Back", 20, [(9, 1), (9, 17)]),
                             ("ChevronDown", 16, [(1, 4), (13, 4)]), ("Cancel", 16, [(1, 1), (14, 14)])):
            a = _alpha(name, n)
            for p in pts:
                self.assertGreaterEqual(a.getpixel(p), 240, f"{name} {n}px end pixel {p} is grey")

    def test_gate_still_refuses_an_off_centre_diagonal(self):
        from checks import check
        from core import Part, Path
        bad = [Part(Path().M(1, 1.5).L(13, 13.5).s(), name="d")]
        self.assertTrue(any("45-degree" in d for d in check("t", bad, 16, small=True, offcentre=True)))


class ArrowheadGateTests(unittest.TestCase):
    """The arrowhead class: a head at a curve's tangent angle, or with unequal arms, renders frayed at 16 px."""

    def test_gate_refuses_a_tangent_angled_head(self):
        from checks import check
        from core import Part, Path
        from glyphs2 import head
        crooked = [Part(Path().M(2.5, 8.5).H(12.5).s(), name="shaft", join=("head",)),
                   Part(Path().M(*head((12.5, 8.5), (1, 0.4), 2.8)[0]).L(12.5, 8.5).L(*head((12.5, 8.5), (1, 0.4), 2.8)[2]).s(),
                        name="head", join=("shaft",))]
        self.assertTrue(any("arrowhead" in d for d in check("t", crooked, 16, small=True, offcentre=True)))

    def test_every_curved_arrow_head_passes(self):
        from checks import check
        from glyphs2 import GLYPHS
        for name in ("Refresh", "Sync", "History", "UpdateRestore", "SkipBack10", "SkipForward30"):
            for n in (16, 20):
                g = GLYPHS[name]
                self.assertEqual(check(name, g["fn"](n), n, g["small"], g["offcentre"]), [], f"{name} {n}px")


if __name__ == "__main__":
    unittest.main()
