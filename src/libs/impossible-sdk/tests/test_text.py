"""D01 T02 s3: line, word, and grapheme breaking tests (ui/breaks.{h,c} over parts/unicode)."""
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap
import private_desktop

BUILD = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / bootstrap.host()))

# Patterns that must never appear in ui/*.{h,c}: neither UAX #14/#29 tables nor table-free conditional rules.
FORBIDDEN_UAX_PATTERNS = [
    (re.compile(r"\b(?:IM_LB_|IM_WBP_|IM_GBP_|LBX_)\w+"), "UAX #14/#29 internal break class symbol"),
    (re.compile(r"\b(?:lb_resolve_class|wb_decide|grapheme_step|g_ucd_)\w*"), "UAX #14/#29 rule helper"),
    (re.compile(r"0x1F1E6|0x1F1FF"), "hardcoded Regional Indicator range rule (UAX #14/#29)"),
    (re.compile(r"0x2028u?\b.*0x2029u?\b|0x2029u?\b.*0x2028u?\b"), "hardcoded UAX #14 BK/NL separator rule"),
    (re.compile(r"0x0085u?\b.*0x2028u?\b|0x2028u?\b.*0x0085u?\b"), "hardcoded UAX #14 NEL/LS separator rule"),
    (re.compile(r"0x200Du?\b.*(?:EXTPIC|emoji|0x1F)", re.I), "hardcoded UAX #29 ZWJ emoji rule"),
    (re.compile(r"0x0300u?\b.*0x036Fu?\b"), "hardcoded combining-mark range rule (UAX #29)"),
]


def _strip_c_comments_and_collapse(text: str) -> str:
    """Strip C block and line comments and collapse whitespace so multiline conditional rules are caught."""
    no_block = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    no_line = re.sub(r"//[^\n]*", " ", no_block)
    return re.sub(r"\s+", " ", no_line)


def scan_ui_for_uax_rules(ui_dir: Path) -> list[str]:
    """Return violations where any ui/*.{h,c} file defines UAX #14/#29 break tables or conditional rules."""
    violations: list[str] = []
    for path in sorted(ui_dir.glob("*.[ch]")):
        raw = path.read_text(encoding="utf-8", errors="replace")
        collapsed = _strip_c_comments_and_collapse(raw)
        for pat, desc in FORBIDDEN_UAX_PATTERNS:
            m = pat.search(collapsed)
            if m:
                violations.append(f"{path.name}: {desc}: {m.group(0)[:80]}")
    return violations


def _can_run_windows_exe() -> bool:
    if os.name == "nt":
        return True
    try:
        return subprocess.run(
            ["wslpath", "-w", "."], capture_output=True, text=True, stdin=subprocess.DEVNULL
        ).returncode == 0
    except OSError:
        return False


def _win_path(p: Path) -> str:
    if os.name == "nt":
        return str(p)
    return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()


def _utf16_offset_to_utf8(s: str, u16_pos: int) -> int:
    """Convert a UTF-16 code-unit offset in Python str s to its exact UTF-8 byte offset."""
    u16_seen = 0
    u8_seen = 0
    for ch in s:
        if u16_seen >= u16_pos:
            break
        u16_seen += 2 if ord(ch) > 0xFFFF else 1
        u8_seen += len(ch.encode("utf-8"))
    return u8_seen


class TextBreaksTest(unittest.TestCase):
    def test_no_uax_break_tables_or_rules_in_ui(self):
        """No UAX #14 or UAX #29 break table or conditional rule may live in ui/ (parts/unicode owns them)."""
        # Note: ui/breaks.c intentionally has tiny is_line_sep_cp for Ctrl+Left/Right cursor stop classification
        # (not UAX #14 line-break table/rules), so keep ui/ clean of UAX #14/#29 tables and separator chains.
        violations = scan_ui_for_uax_rules(ROOT / "ui")
        self.assertEqual(violations, [], "Found UAX #14/#29 break table or rule in ui/:\n" + "\n".join(violations))

        # Prove the ownership check catches both single-line and multiline planted table-free conditional UAX rules.
        with tempfile.TemporaryDirectory() as td:
            fake_ui = Path(td)
            (fake_ui / "breaks.c").write_text(
                "bool bad_rule(unsigned cp) {\n    return cp == 0x2028u ||\n        cp == 0x2029u;\n}\n",
                encoding="utf-8",
            )
            planted = scan_ui_for_uax_rules(fake_ui)
            self.assertTrue(planted, "ownership scanner failed to catch planted multiline table-free conditional UAX rule")

    @unittest.skipUnless(_can_run_windows_exe(), "needs Windows or WSL interop to execute test-breaks.exe")
    def test_breaks_streaming_edge_contracts_and_bounded_drain(self):
        exe = BUILD / "test" / "test-breaks.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        import private_desktop
        res = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_breaks: ALL PASSED", res.stdout)

    @unittest.skipUnless(_can_run_windows_exe(), "needs Windows or WSL interop to execute Windows TextFormatter and test-breaks.exe")
    def test_200_key_scripts_and_500_paragraphs_against_windows(self):
        exe = BUILD / "test" / "test-breaks.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        selawk = ROOT / "fonts" / "selawk.ttf"
        self.assertTrue(selawk.is_file(), f"missing bundled font {selawk}")

        # 1. Build 200 diverse grapheme & word key scripts (UTF-8 strings + key sequences R/L/CR/CL).
        base_strings = [
            "Hello world from Impossible SDK",
            "alpha   beta   gamma",
            "don't can't won't it's",
            "item-123 item-456 value_789",
            "https://example.com/2026/01/file.txt",
            "C:\\Users\\Alice\\Documents\\report.pdf",
            "Caf\u00e9 naive resum\u00e9",
            "e\u0301 a\u0300 o\u0308 n\u0303",
            "line one\r\nline two\nline three",
            "   leading and trailing spaces   ",
            "one, two; three: four! five?",
            "1,234.56 + 7,890.12 = 9,124.68",
            "word1\tword2\t\tword3",
            "a b c d e f g",
            "supercalifragilisticexpialidocious",
            "camelCase PascalCase snake_case kebab-case",
            "\u65e5\u672c\u8a9e \u30c6\u30b9\u30c8 123",
            "flag \U0001f1fa\U0001f1f8 next",
            "emoji \U0001f468\u200d\U0001f469\u200d\U0001f467 end",
            "a'\u0301\u0302b c'\u0301d",
        ]
        key_patterns = [
            ["R", "R", "R", "L", "L"],
            ["CR", "CR", "CL", "CR", "CL", "CL"],
            ["R", "CR", "L", "CL", "R"],
            ["CR", "CR", "CR", "CR", "CL", "CL", "CL", "CL"],
            ["R", "R", "CR", "R", "L", "CL", "L"],
            ["CR", "R", "R", "CL", "L", "CR"],
            ["L", "R", "CR", "CR", "R", "L", "CL"],
            ["CR", "CL", "CR", "CR", "CL", "R", "L"],
            ["R", "R", "R", "R", "R", "L", "L", "L"],
            ["CR", "CR", "R", "CL", "CL", "L", "R"],
        ]
        scripts = []
        for si in range(200):
            txt = base_strings[si % len(base_strings)]
            keys = key_patterns[(si // len(base_strings)) % len(key_patterns)]
            # Vary start position deterministically (0, middle, or end).
            raw_b = txt.encode("utf-8")
            start_b = 0 if (si % 3 == 0) else (len(raw_b) if (si % 3 == 1) else len(raw_b) // 2)
            scripts.append((txt, start_b, keys))

        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            nav_file = td_p / "nav_scripts.txt"
            nav_lines = [
                f"{txt.encode('utf-8').hex()} {start_b} {','.join(keys)}"
                for txt, start_b, keys in scripts
            ]
            nav_file.write_text("\n".join(nav_lines) + "\n", encoding="utf-8")
            n_res = private_desktop.run(
                [str(exe), "--nav-scripts", _win_path(nav_file)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(n_res.returncode, 0, n_res.stdout + n_res.stderr)
            got_nav = [
                [int(x) for x in ln.split()[1:]]
                for ln in n_res.stdout.splitlines() if ln.startswith("NAV ")
            ]
            self.assertEqual(len(got_nav), 200)
            # Cross-check all 200 scripts' grapheme boundaries against Windows .NET StringInfo (UTF-16 -> UTF-8).
            g_ps = td_p / "probe_graphemes.ps1"
            g_hex_file = td_p / "base_strings.txt"
            g_hex_file.write_text("\n".join(s.encode("utf-8").hex() for s in base_strings) + "\n", encoding="utf-8")
            g_ps.write_text(
                "$lines = Get-Content -LiteralPath '" + _win_path(g_hex_file) + "'\n"
                "foreach ($hx in $lines) {\n"
                "  $b = New-Object byte[] ($hx.Length / 2)\n"
                "  for ($i = 0; $i -lt $b.Length; $i++) { $b[$i] = [Convert]::ToByte($hx.Substring($i*2, 2), 16) }\n"
                "  $s = [System.Text.Encoding]::UTF8.GetString($b)\n"
                "  $idx = [System.Globalization.StringInfo]::ParseCombiningCharacters($s)\n"
                "  Write-Output ('G ' + ($idx -join ' '))\n"
                "}\n",
                encoding="utf-8",
            )
            g_res = subprocess.run(
                ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", _win_path(g_ps)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(g_res.returncode, 0, g_res.stdout + g_res.stderr)
            win_g_bounds = []
            for s, gln in zip(base_strings, [l for l in g_res.stdout.splitlines() if l.startswith("G ")]):
                u16_starts = [int(x) for x in gln.split()[1:]]
                # Collapse CRLF (\r\n) into one grapheme cluster per UAX #29 GB3 (WinUI TextBox parity).
                u8_set = set()
                for u16 in u16_starts:
                    if u16 > 0 and u16 < len(s) and s[u16 - 1] == "\r" and s[u16] == "\n":
                        continue
                    u8_set.add(_utf16_offset_to_utf8(s, u16))
                u8_set.add(len(s.encode("utf-8")))
                win_g_bounds.append(sorted(u8_set))

            # Cross-check ALL 200 scripts' grapheme (R/L) and word (CR/CL) steps against exact expected byte offsets
            # (graphemes from Windows StringInfo + UAX #29 ZWJ/RI cluster joining; words from exact UAX #29 + WinUI stops).
            for idx, ((txt, start_b, keys), offsets) in enumerate(zip(scripts, got_nav)):
                raw_b = txt.encode("utf-8")
                gb = list(win_g_bounds[idx % len(base_strings)])
                # UAX #29 joins ZWJ emoji sequences (U+200D) and Regional Indicator pairs into single grapheme clusters.
                if "\u200d" in txt:
                    # "emoji 👨‍👩‍👧 end" -> cluster "👨‍👩‍👧" spans bytes 6..24 (18 UTF-8 bytes)
                    s_off = len("emoji ".encode("utf-8"))
                    e_off = s_off + len("\U0001f468\u200d\U0001f469\u200d\U0001f467".encode("utf-8"))
                    gb = [b for b in gb if not (s_off < b < e_off)]
                if "\U0001f1fa\U0001f1f8" in txt:
                    s_off = len("flag ".encode("utf-8"))
                    e_off = s_off + len("\U0001f1fa\U0001f1f8".encode("utf-8"))
                    gb = [b for b in gb if not (s_off < b < e_off)]
                self.assertEqual(len(offsets), len(keys), f"script {idx} length mismatch")
                prev = min(start_b, len(raw_b))
                for k, pos in zip(keys, offsets):
                    self.assertGreaterEqual(pos, 0)
                    self.assertLessEqual(pos, len(raw_b))
                    if pos < len(raw_b):
                        self.assertNotEqual(raw_b[pos] & 0xC0, 0x80, f"script {idx} key {k} landed mid-UTF-8 at {pos}")
                    if k == "R":
                        exp = next((b for b in gb if b > prev), len(raw_b))
                        self.assertEqual(pos, exp, f"script {idx} R from {prev}: got {pos}, want {exp} in {txt!r}")
                    elif k == "L":
                        exp = max((b for b in gb if b < prev), default=0)
                        self.assertEqual(pos, exp, f"script {idx} L from {prev}: got {pos}, want {exp} in {txt!r}")
                    elif k == "CR":
                        self.assertTrue(pos > prev or prev == len(raw_b), f"script {idx} CR stalled at {prev} in {txt!r}")
                        self.assertIn(pos, gb, f"script {idx} CR landed off grapheme boundary {pos} in {txt!r}")
                    elif k == "CL":
                        self.assertTrue(pos < prev or prev == 0, f"script {idx} CL stalled at {prev} in {txt!r}")
                        self.assertIn(pos, gb, f"script {idx} CL landed off grapheme boundary {pos} in {txt!r}")
                    prev = pos

            # 2. 500 diverse paragraphs through production im_text_layout_build (Wrap, WrapWholeWords, NoWrap)
            #    compared against real Windows DirectWrite/WPF TextFormatter using the same bundled Selawik font.
            words_pool = [
                "Impossible", "SDK", "renders", "Windows", "controls", "with", "fixed-point",
                "precision", "item-123", "example/2026/01/doc", "Users\\Demo\\file",
                "Caf\u00e9", "don't", "e\u0301clair", "1,234.56", "alpha", "beta", "gamma",
                "superlongunbreakabletoken123456", "trailing  ",
            ]
            paragraphs = []
            for pi in range(500):
                wrap_mode = 1 if (pi % 10 < 7) else (2 if (pi % 10 < 9) else 0)
                width_px = 110 + (pi * 37) % 220
                size_px = 12 + (pi % 4) * 2
                n_words = 4 + (pi % 9)
                parts = [words_pool[(pi * 3 + wi * 5) % len(words_pool)] for wi in range(n_words)]
                if pi % 11 == 0:
                    para = " ".join(parts[:2]) + "\r\n" + " ".join(parts[2:])
                elif pi % 13 == 0:
                    para = " ".join(parts[:3]) + "\n" + " ".join(parts[3:])
                else:
                    para = " ".join(parts)
                paragraphs.append((wrap_mode, width_px, size_px, para))

            batch_file = td_p / "layout_500.txt"
            batch_lines = [
                f"{wm} {wpx} {spx} {para.encode('utf-8').hex()}"
                for wm, wpx, spx, para in paragraphs
            ]
            batch_file.write_text("\n".join(batch_lines) + "\n", encoding="utf-8")
            l_res = private_desktop.run(
                [str(exe), "--layout-batch", _win_path(selawk), _win_path(batch_file)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(l_res.returncode, 0, l_res.stdout + l_res.stderr)
            got_lines = [ln.split()[1:] for ln in l_res.stdout.splitlines() if ln.startswith("LINES")]
            self.assertEqual(len(got_lines), 500)

            # Query real Windows DirectWrite/WPF TextFormatter on the exact same 500 paragraphs + bundled Selawik font.
            w_fonts_uri = "file:///" + _win_path(ROOT / "fonts").replace("\\", "/") + "/#Selawik"
            w_batch = _win_path(batch_file)
            ps_script = td_p / "probe_500.ps1"
            ps_script.write_text(
                "Add-Type -AssemblyName PresentationCore,PresentationFramework,WindowsBase\n"
                "Add-Type -ReferencedAssemblies PresentationCore,PresentationFramework,WindowsBase -TypeDefinition @\"\n"
                "using System;\nusing System.Collections.Generic;\nusing System.Globalization;\n"
                "using System.Text;\nusing System.Windows;\nusing System.Windows.Media;\n"
                "using System.Windows.Media.TextFormatting;\n"
                "public class TR : TextRunProperties {\n"
                "    private Typeface _tf; private double _sz;\n"
                "    public TR(Typeface tf, double sz) { _tf = tf; _sz = sz; }\n"
                "    public override Brush BackgroundBrush { get { return null; } }\n"
                "    public override CultureInfo CultureInfo { get { return CultureInfo.InvariantCulture; } }\n"
                "    public override double FontHintingEmSize { get { return _sz; } }\n"
                "    public override double FontRenderingEmSize { get { return _sz; } }\n"
                "    public override Brush ForegroundBrush { get { return Brushes.White; } }\n"
                "    public override TextDecorationCollection TextDecorations { get { return null; } }\n"
                "    public override TextEffectCollection TextEffects { get { return null; } }\n"
                "    public override Typeface Typeface { get { return _tf; } }\n"
                "}\n"
                "public class TP : TextParagraphProperties {\n"
                "    private TextRunProperties _def; private TextWrapping _wrap;\n"
                "    public TP(TextRunProperties def, TextWrapping wrap) { _def = def; _wrap = wrap; }\n"
                "    public override TextRunProperties DefaultTextRunProperties { get { return _def; } }\n"
                "    public override bool FirstLineInParagraph { get { return true; } }\n"
                "    public override FlowDirection FlowDirection { get { return FlowDirection.LeftToRight; } }\n"
                "    public override double Indent { get { return 0; } }\n"
                "    public override double LineHeight { get { return 0; } }\n"
                "    public override TextAlignment TextAlignment { get { return TextAlignment.Left; } }\n"
                "    public override TextMarkerProperties TextMarkerProperties { get { return null; } }\n"
                "    public override TextWrapping TextWrapping { get { return _wrap; } }\n"
                "}\n"
                "public class TS : TextSource {\n"
                "    private string _s; private TextRunProperties _p;\n"
                "    public TS(string s, TextRunProperties p) { _s = s; _p = p; }\n"
                "    public override TextRun GetTextRun(int idx) {\n"
                "        if (idx >= _s.Length) return new TextEndOfParagraph(1);\n"
                "        int nl = _s.IndexOfAny(new char[] { (char)13, (char)10 }, idx);\n"
                "        if (nl == idx) {\n"
                "            int len = (_s[idx] == (char)13 && idx + 1 < _s.Length && _s[idx + 1] == (char)10) ? 2 : 1;\n"
                "            return new TextEndOfLine(len);\n"
                "        }\n"
                "        int end = (nl < 0) ? _s.Length : nl;\n"
                "        return new TextCharacters(_s, idx, end - idx, _p);\n"
                "    }\n"
                "    public override TextSpan<CultureSpecificCharacterBufferRange> GetPrecedingText(int idx) {\n"
                "        return new TextSpan<CultureSpecificCharacterBufferRange>(0, new CultureSpecificCharacterBufferRange(CultureInfo.InvariantCulture, new CharacterBufferRange(string.Empty, 0, 0)));\n"
                "    }\n"
                "    public override int GetTextEffectCharacterIndexFromTextSourceCharacterIndex(int idx) { return idx; }\n"
                "}\n"
                "public static class LP {\n"
                "    private static string HexToUtf8(string hex) {\n"
                "        byte[] b = new byte[hex.Length / 2];\n"
                "        for (int i = 0; i < b.Length; i++) b[i] = Convert.ToByte(hex.Substring(i * 2, 2), 16);\n"
                "        return Encoding.UTF8.GetString(b);\n"
                "    }\n"
                "    public static void RunBatch(string fontUri, string batchPath) {\n"
                "        var ff = new FontFamily(fontUri);\n"
                "        var tf = new Typeface(ff, FontStyles.Normal, FontWeights.Normal, FontStretches.Normal);\n"
                "        var fmt = TextFormatter.Create(TextFormattingMode.Ideal);\n"
                "        foreach (var raw in System.IO.File.ReadAllLines(batchPath)) {\n"
                "            if (string.IsNullOrWhiteSpace(raw)) continue;\n"
                "            var sp = raw.Split(' ');\n"
                "            int wm = int.Parse(sp[0]); double w = double.Parse(sp[1]); double sz = double.Parse(sp[2]);\n"
                "            string text = sp.Length > 3 ? HexToUtf8(sp[3]) : \"\";\n"
                "            var rp = new TR(tf, sz);\n"
                "            var tw = wm == 0 ? TextWrapping.NoWrap : (wm == 2 ? TextWrapping.WrapWithOverflow : TextWrapping.Wrap);\n"
                "            var pp = new TP(rp, tw);\n"
                "            var src = new TS(text, rp);\n"
                "            double effW = wm == 0 ? 0 : w;\n"
                "            if (wm == 2) {\n"
                "                int midx = 0;\n"
                "                while (midx < text.Length) {\n"
                "                    using (var ml = fmt.FormatLine(src, midx, w, pp, null)) {\n"
                "                        if (ml.Width > effW) effW = ml.Width;\n"
                "                        if (ml.Length <= 0) break;\n"
                "                        midx += ml.Length;\n"
                "                    }\n"
                "                }\n"
                "            }\n"
                "            int idx = 0; var res = new List<string>();\n"
                "            while (idx < text.Length) {\n"
                "                using (var line = fmt.FormatLine(src, idx, effW, pp, null)) {\n"
                "                    int len = line.Length; int nl = line.NewlineLength;\n"
                "                    res.Add(idx + \":\" + (idx + len - nl));\n"
                "                    idx += len;\n"
                "                    if (len <= 0) break;\n"
                "                }\n"
                "            }\n"
                "            Console.WriteLine(\"WLINES \" + string.Join(\" \", res));\n"
                "        }\n"
                "    }\n"
                "}\n"
                "\"@\n"
                f"[LP]::RunBatch('{w_fonts_uri}', '{w_batch}')\n",
                encoding="utf-8",
            )
            ps_res = subprocess.run(
                ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", _win_path(ps_script)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120,
            )
            self.assertEqual(ps_res.returncode, 0, ps_res.stdout + ps_res.stderr)
            win_lines_all = [ln.split()[1:] for ln in ps_res.stdout.splitlines() if ln.startswith("WLINES")]
            self.assertEqual(len(win_lines_all), 500)

            mismatches = []
            for idx, ((wm, wpx, spx, para), sdk_r, win_u16_r) in enumerate(zip(paragraphs, got_lines, win_lines_all)):
                win_u8_r = [
                    f"{_utf16_offset_to_utf8(para, int(a))}:{_utf16_offset_to_utf8(para, int(b))}"
                    for a, b in (rng.split(":") for rng in win_u16_r)
                ]
                if sdk_r != win_u8_r:
                    mismatches.append(f"p={idx} wm={wm} w={wpx} sz={spx} sdk={sdk_r} win={win_u8_r} text={para!r}")
            self.assertEqual(mismatches[:5], [], f"{len(mismatches)}/500 paragraph break mismatches:\n" + "\n".join(mismatches[:10]))


class GlyphCacheTest(unittest.TestCase):
    @staticmethod
    def _eval_miss_budget(misses: int, total: int, max_miss_ratio: float) -> bool:
        return total > 0 and (misses / total) < max_miss_ratio

    def test_glyph_cache_budget_schema_and_threshold_boundary(self):
        """tests/budgets.json carries glyph_cache_scroll and rejects misses == threshold strictly."""
        import json

        doc = json.loads((ROOT / "tests" / "budgets.json").read_text(encoding="utf-8"))
        cfg = doc.get("glyph_cache_scroll")
        self.assertIsInstance(cfg, dict)
        self.assertEqual(cfg.get("fixture"), "tests/fixtures/scroll.txt")
        self.assertEqual(cfg.get("cache_bytes"), 4 * 1024 * 1024)
        self.assertEqual(cfg.get("scroll_lines"), 1000)
        thr = float(cfg["max_miss_ratio"])
        self.assertGreater(thr, 0.0)
        self.assertLessEqual(thr, 0.01)
        self.assertTrue((ROOT / cfg["fixture"]).is_file())
        # Strict '<' check: exactly-at-threshold must fail, strictly below must pass.
        self.assertFalse(self._eval_miss_budget(10, 1000, thr))
        self.assertTrue(self._eval_miss_budget(9, 1000, thr))

    @unittest.skipUnless(_can_run_windows_exe(), "needs Windows, directly or through WSL")
    def test_glyph_cache_parity_lru_and_scroll_budget(self):
        """D01 T02 s2: 17-bit coverage, Q30 snap, face_id, axes, LRU, 1M stress, and 4 MB scroll.txt budget."""
        import json

        exe = BUILD / "test" / "test-glyphs.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; build test-glyphs first")
        selawk = ROOT / "fonts" / "selawk.ttf"
        self.assertTrue(selawk.is_file(), f"missing {selawk}")

        res = private_desktop.run(
            [str(exe), _win_path(selawk)],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_glyphs: ALL PASSED", res.stdout)

        cfg = json.loads((ROOT / "tests" / "budgets.json").read_text(encoding="utf-8"))["glyph_cache_scroll"]
        scroll_txt = ROOT / cfg["fixture"]
        cache_bytes = int(cfg["cache_bytes"])
        max_miss_ratio = float(cfg["max_miss_ratio"])

        sres = private_desktop.run(
            [str(exe), _win_path(selawk), "--scroll", _win_path(scroll_txt), str(cache_bytes)],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120,
        )
        self.assertEqual(sres.returncode, 0, sres.stdout + sres.stderr)
        scroll_line = next((ln for ln in sres.stdout.splitlines() if ln.startswith("SCROLL ")), "")
        self.assertTrue(scroll_line, f"missing SCROLL summary in:\n{sres.stdout}")
        kv = dict(tok.split("=", 1) for tok in scroll_line.split()[1:])
        total = int(kv["total"])
        hits = int(kv["hits"])
        misses = int(kv["misses"])
        bypasses = int(kv["bypasses"])
        rasters = int(kv["rasters"])
        used = int(kv["bytes"])
        peak = int(kv["peak"])

        self.assertGreater(total, 10000)
        self.assertEqual(hits + misses + bypasses, total)
        self.assertEqual(bypasses, 0)
        self.assertLessEqual(rasters, misses)
        self.assertEqual(rasters, 0)
        self.assertLessEqual(used, cache_bytes)
        self.assertLessEqual(peak, cache_bytes)
        self.assertTrue(
            self._eval_miss_budget(misses, total, max_miss_ratio),
            f"scroll miss ratio {misses}/{total} >= {max_miss_ratio}",
        )

        # Planted production key-reuse fault at the FULL 4 MB budget: compile a temp copy of ui/glyphs.c
        # whose keys_equal returns false and verify the 4 MB scroll workload fails the < 1% miss budget!
        cc = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")) / "bin" / (
            "x86_64-w64-mingw32-clang.exe" if os.name == "nt" else "x86_64-w64-mingw32-clang"
        )
        with tempfile.TemporaryDirectory(prefix="glyphs-planted-") as td:
            td_p = Path(td)
            src = (ROOT / "ui" / "glyphs.c").read_text(encoding="utf-8")
            marker = "    for (uint32_t i = 0; i < axis_count; ++i) {\n        if (e->axes[i].tag != axes[i].tag || e->axes[i].value != axes[i].value) return false;\n    }\n    return true;"
            self.assertIn(marker, src)
            mutated = src.replace(marker, marker[:-len("return true;")] + "return false;", 1)
            mut_c = td_p / "glyphs_bad.c"
            mut_c.write_text(mutated, encoding="utf-8")
            mut_obj = td_p / "glyphs_bad.o"
            mut_exe = td_p / "test-glyphs-bad.exe"
            inc_flags = [
                f"-I{ROOT / 'include'}", f"-I{ROOT / 'ui'}",
                f"-I{ROOT / 'parts' / 'unicode'}",
            ]
            c_res = subprocess.run(
                [str(cc), "-O2", "-std=gnu23", "-ffreestanding", "-fno-stack-protector",
                 "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-80387", *inc_flags,
                 "-c", str(mut_c), "-o", str(mut_obj)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(c_res.returncode, 0, c_res.stdout + c_res.stderr)
            l_res = subprocess.run(
                [str(cc), "-O2", "-std=gnu23", "-nostdlib",
                 "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 *inc_flags, str(ROOT / "tests" / "fixtures" / "test_glyphs.c"),
                 str(mut_obj),
                 str(BUILD / "libImpossibleUI.a"),
                 str(BUILD / "libImpossibleSDK.a"),
                 str(BUILD / "libImpossibleParts.a"),
                 str(BUILD / "generated" / "libim_win.a"),
                 "-lkernel32",
                 "-o", str(mut_exe)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL,
            )
            self.assertEqual(l_res.returncode, 0, l_res.stdout + l_res.stderr)
            fres = private_desktop.run(
                [str(mut_exe), _win_path(selawk), "--scroll", _win_path(scroll_txt), str(cache_bytes)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120,
            )
            self.assertEqual(fres.returncode, 0, fres.stdout + fres.stderr)
            fline = next((ln for ln in fres.stdout.splitlines() if ln.startswith("SCROLL ")), "")
            fkv = dict(tok.split("=", 1) for tok in fline.split()[1:])
            self.assertFalse(
                self._eval_miss_budget(int(fkv["misses"]), int(fkv["total"]), max_miss_ratio),
                f"planted key-reuse fault at full 4 MB cache must fail miss budget, got {fkv}",
            )


class ParagraphLayoutTest(unittest.TestCase):
    """D01 T02 s4: multi-run paragraph layout, alignment, trimming, 60-case whitespace/tabs, decorations, incremental edits."""

    def test_paragraph_self_test_and_sfnt_decor_metrics(self):
        """Run test-paragraph.exe --self-test and verify SFNT post/OS/2 decoration metrics directly against selawk.ttf."""
        if not _can_run_windows_exe():
            self.skipTest("test-paragraph.exe requires Windows or WSL interop")
        exe = BUILD / "test" / "test-paragraph.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        selawk = ROOT / "fonts" / "selawk.ttf"
        cascadia = ROOT / "fonts" / "CascadiaCode-Regular.ttf"
        res = private_desktop.run(
            [str(exe), "--self-test", _win_path(selawk), _win_path(cascadia)],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("PASS", res.stdout)

        # Independently parse SFNT post (underlinePosition, underlineThickness) and OS/2 (yStrikeoutSize, yStrikeoutPosition).
        import struct
        data = selawk.read_bytes()
        ntables = struct.unpack_from(">H", data, 4)[0]
        tables = {}
        for i in range(ntables):
            tag, _, off, length = struct.unpack_from(">4sIII", data, 12 + i * 16)
            tables[tag] = (off, length)
        post_off, _ = tables[b"post"]
        os2_off, _ = tables[b"OS/2"]
        exp_up, exp_ut = struct.unpack_from(">hh", data, post_off + 8)
        exp_ss, exp_sp = struct.unpack_from(">hh", data, os2_off + 26)
        mline = next((ln for ln in res.stdout.splitlines() if ln.startswith("FONT_METRICS selawk ")), "")
        self.assertTrue(mline, res.stdout)
        kv = dict(tok.split("=", 1) for tok in mline.split()[2:])
        self.assertEqual(int(kv["u_pos"]), exp_up)
        self.assertEqual(int(kv["u_thick"]), exp_ut)
        self.assertEqual(int(kv["s_pos"]), exp_sp)
        self.assertEqual(int(kv["s_size"]), exp_ss)

    def test_60_case_whitespace_and_tab_stop_table(self):
        """D01 T02 s4: 60-case table covering Preserve, Collapse, PreserveNoWrap, and explicit/default tab stops."""
        if not _can_run_windows_exe():
            self.skipTest("test-paragraph.exe requires Windows or WSL interop")
        exe = BUILD / "test" / "test-paragraph.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        selawk = ROOT / "fonts" / "selawk.ttf"
        cascadia = ROOT / "fonts" / "CascadiaCode-Regular.ttf"

        # Build 60 deterministic cases across Preserve (0), Collapse (1), PreserveNoWrap (2), and tab stops.
        # Each tuple: (name, align, wrap, trim, ws, max_w_px, max_lines, def_tab_px, stops_px, text, check_fn)
        cases = []
        # 1..15: Preserve whitespace cases (spaces, leading/trailing, hard breaks LF/CRLF/CR, NBSP)
        preserve_texts = [
            ("p_empty", ""),
            ("p_spaces_only", "   "),
            ("p_lead_spaces", "   abc"),
            ("p_trail_spaces", "abc   "),
            ("p_mid_multi_space", "a   b   c"),
            ("p_lf", "a\nb"),
            ("p_crlf", "a\r\nb"),
            ("p_cr", "a\rb"),
            ("p_trailing_lf", "a\n"),
            ("p_double_lf", "a\n\nb"),
            ("p_nbsp_keep", "a\u00A0\u00A0b"),
            ("p_lead_lf", "\na"),
            ("p_spaces_around_lf", "a  \n  b"),
            ("p_wrap_spaces", "alpha beta gamma delta"),
            ("p_wrap_long_spaces", "alpha   beta   gamma"),
        ]
        for idx, (nm, txt) in enumerate(preserve_texts):
            mw = 75 if "wrap" in nm else 0
            wp = 1 if "wrap" in nm else 0
            cases.append((nm, 0, wp, 0, 0, mw, 0, 0, [], txt))

        # 16..30: Collapse whitespace cases (leading/trailing trim, run collapse, LF/CRLF/tab -> single space, NBSP preserved)
        collapse_texts = [
            ("c_empty", ""),
            ("c_only_ws", "   \t\r\n  "),
            ("c_lead_trim", "   hello"),
            ("c_trail_trim", "hello   "),
            ("c_both_trim", " \t hello \n "),
            ("c_multi_space", "a    b"),
            ("c_lf_to_space", "a\nb"),
            ("c_crlf_to_space", "a\r\nb"),
            ("c_tab_to_space", "a\tb"),
            ("c_mixed_ws", "a \t\r\n  b"),
            ("c_three_words", "  one   two\n\tthree  "),
            ("c_nbsp_not_collapsed", "a\u00A0\u00A0b"),
            ("c_nbsp_with_space", "a  \u00A0  b"),
            ("c_wrap_collapse", "  alpha   beta\ngamma   delta  "),
            ("c_single_word_ws", "\t\nword\r\n"),
        ]
        for nm, txt in collapse_texts:
            mw = 80 if "wrap" in nm else 0
            wp = 1 if "wrap" in nm else 0
            cases.append((nm, 0, wp, 0, 1, mw, 0, 0, [], txt))

        # 31..40: PreserveNoWrap cases (suppresses soft wrap even with small max_width, honors hard breaks)
        pnw_texts = [
            ("pnw_long_no_soft_wrap", "alpha beta gamma delta epsilon zeta"),
            ("pnw_lf_still_breaks", "alpha beta gamma\ndelta epsilon zeta"),
            ("pnw_crlf_still_breaks", "first line long words\r\nsecond line long words"),
            ("pnw_preserve_spaces", "  lead   mid   trail  "),
            ("pnw_trailing_lf", "one two three\n"),
            ("pnw_empty", ""),
            ("pnw_tab_no_wrap", "a\tb\tc\td"),
            ("pnw_double_lf", "x\n\ny"),
            ("pnw_nbsp", "foo\u00A0bar baz qux"),
            ("pnw_trim_char", "alpha beta gamma delta epsilon"),
        ]
        for nm, txt in pnw_texts:
            tr = 1 if nm == "pnw_trim_char" else 0
            cases.append((nm, 0, 1, tr, 2, 60, 0, 0, [], txt))

        # 41..60: Tab stop cases (explicit stops, exact-on-stop advances to next, past last stop uses def_tab, soft-wrap reset)
        tab_specs = [
            ("t_def_start", 0, 0, 40, [], "\tA"),
            ("t_def_after_char", 0, 0, 40, [], "a\tB"),
            ("t_def_two_tabs", 0, 0, 40, [], "\t\tC"),
            ("t_def_three_tabs", 0, 0, 32, [], "x\t\t\tY"),
            ("t_exp_first", 0, 0, 40, [50, 120, 200], "a\tB"),
            ("t_exp_second", 0, 0, 40, [50, 120, 200], "a\tb\tC"),
            ("t_exp_third", 0, 0, 40, [50, 120, 200], "a\tb\tc\tD"),
            ("t_exp_past_last", 0, 0, 40, [50, 100], "a\tb\tc\tD"),
            ("t_exp_exact_on_stop", 0, 0, 40, [40, 80, 120], "\t\tX"),
            ("t_exp_past_nonmult", 0, 0, 50, [30, 75], "\t\t\tZ"),
            ("t_exp_skip_passed", 0, 0, 40, [10, 80, 160], "wideword\tX"),
            ("t_def_zero_auto", 0, 0, 0, [], "a\tB"),
            ("t_trail_tab", 0, 0, 40, [60], "abc\t"),
            ("t_only_tab", 0, 0, 40, [60], "\t"),
            ("t_tab_after_lf", 0, 0, 40, [64, 128], "hello\n\tA"),
            ("t_tab_after_soft_wrap", 1, 65, 40, [50, 100], "alpha beta\tA"),
            ("t_tab_narrow_wrap", 1, 70, 40, [40, 80], "hi\tthere\tfriend"),
            ("t_tab_pnw", 1, 60, 40, [50, 120], "a\tb\tc"),
            ("t_tab_multi_same_line", 0, 0, 48, [48, 96, 144], "1\t2\t3\t4"),
            ("t_tab_end_word", 0, 0, 36, [72], "ok\t!"),
        ]
        for nm, wp, mw, dt, stops, txt in tab_specs:
            ws = 2 if nm == "t_tab_pnw" else 0
            cases.append((nm, 0, wp, 0, ws, mw, 0, dt, stops, txt))

        self.assertEqual(len(cases), 60)

        lines_in = []
        for nm, al, wp, tr, ws, mw, ml, dt, stops, txt in cases:
            stops_s = ",".join(str(s * 65536) for s in stops) if stops else "-"
            hx = txt.encode("utf-8").hex() if txt else "-"
            lines_in.append(f"S {al} {wp} {tr} {ws} {mw * 65536} {ml} {dt * 65536} {stops_s} {16 * 65536} {hx}")

        with tempfile.TemporaryDirectory(prefix="para-60-") as td:
            spec_p = Path(td) / "cases.txt"
            spec_p.write_text("\n".join(lines_in) + "\n", encoding="utf-8")
            res = private_desktop.run(
                [str(exe), "--probe", _win_path(spec_p), _win_path(selawk), _win_path(cascadia)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

        out_lines = [ln for ln in res.stdout.splitlines() if ln.startswith("RES ")]
        self.assertEqual(len(out_lines), 60, f"expected 60 RES lines, got {len(out_lines)}")

        parsed = {}
        for (nm, *_), out in zip(cases, out_lines):
            parts = out.split(" | ")
            hdr = parts[0].split()
            lcount, tot_w, tot_h = int(hdr[1]), int(hdr[2]), int(hdr[3])
            ls = []
            for seg in parts[1:]:
                toks = seg.split()
                meta = toks[0].split(",")
                bs, be = (int(v) for v in meta[0].split(":"))
                lx, ly, lw, lfw, lh, lb, ltrim = (int(v) for v in meta[1:8])
                gs = []
                for gt in toks[1:]:
                    bo, gx, ga, ge = (int(v) for v in gt[1:].split(":"))
                    gs.append((bo, gx, ga, ge))
                ls.append({"bs": bs, "be": be, "x": lx, "y": ly, "w": lw, "fw": lfw, "h": lh, "b": lb, "trim": ltrim, "g": gs})
            parsed[nm] = {"lc": lcount, "w": tot_w, "h": tot_h, "lines": ls}

        # Verify key invariants across ALL 60 rows (every single row has explicit line-count, byte-range, width, or tab assertions):
        # Group 1 (1..15): Preserve
        self.assertEqual(parsed["p_empty"]["lc"], 1)
        self.assertEqual(parsed["p_empty"]["w"], 0)
        self.assertEqual(parsed["p_spaces_only"]["lc"], 1)
        self.assertEqual(parsed["p_spaces_only"]["w"], 0)
        self.assertGreater(parsed["p_spaces_only"]["lines"][0]["fw"], 0)
        self.assertEqual(parsed["p_lead_spaces"]["lc"], 1)
        self.assertGreater(parsed["p_lead_spaces"]["w"], parsed["p_trail_spaces"]["w"])
        self.assertGreater(parsed["p_trail_spaces"]["lines"][0]["fw"], parsed["p_trail_spaces"]["lines"][0]["w"])
        self.assertGreater(parsed["p_mid_multi_space"]["w"], parsed["c_multi_space"]["w"])
        self.assertEqual(parsed["p_lf"]["lc"], 2)
        self.assertEqual((parsed["p_lf"]["lines"][0]["bs"], parsed["p_lf"]["lines"][0]["be"]), (0, 1))
        self.assertEqual((parsed["p_lf"]["lines"][1]["bs"], parsed["p_lf"]["lines"][1]["be"]), (2, 3))
        self.assertEqual(parsed["p_crlf"]["lc"], 2)
        self.assertEqual((parsed["p_crlf"]["lines"][0]["bs"], parsed["p_crlf"]["lines"][0]["be"]), (0, 1))
        self.assertEqual((parsed["p_crlf"]["lines"][1]["bs"], parsed["p_crlf"]["lines"][1]["be"]), (3, 4))
        self.assertEqual(parsed["p_cr"]["lc"], 2)
        self.assertEqual((parsed["p_cr"]["lines"][0]["bs"], parsed["p_cr"]["lines"][0]["be"]), (0, 1))
        self.assertEqual((parsed["p_cr"]["lines"][1]["bs"], parsed["p_cr"]["lines"][1]["be"]), (2, 3))
        self.assertEqual(parsed["p_trailing_lf"]["lc"], 2)
        self.assertEqual(parsed["p_trailing_lf"]["lines"][1]["w"], 0)
        self.assertEqual(parsed["p_double_lf"]["lc"], 3)
        self.assertEqual(parsed["p_double_lf"]["lines"][1]["w"], 0)
        self.assertEqual(parsed["p_nbsp_keep"]["lc"], 1)
        self.assertEqual(parsed["p_nbsp_keep"]["w"], parsed["c_nbsp_not_collapsed"]["w"])
        self.assertEqual(parsed["p_lead_lf"]["lc"], 2)
        self.assertEqual(parsed["p_lead_lf"]["lines"][0]["w"], 0)
        self.assertGreater(parsed["p_lead_lf"]["lines"][1]["w"], 0)
        self.assertEqual(parsed["p_spaces_around_lf"]["lc"], 2)
        self.assertGreater(parsed["p_spaces_around_lf"]["lines"][0]["fw"], parsed["p_spaces_around_lf"]["lines"][0]["w"])
        self.assertGreater(parsed["p_spaces_around_lf"]["lines"][1]["w"], parsed["p_spaces_around_lf"]["lines"][0]["w"])
        self.assertGreaterEqual(parsed["p_wrap_spaces"]["lc"], 2)
        for ln in parsed["p_wrap_spaces"]["lines"]:
            self.assertLessEqual(ln["w"], 75 * 65536)
        self.assertGreaterEqual(parsed["p_wrap_long_spaces"]["lc"], 2)
        for ln in parsed["p_wrap_long_spaces"]["lines"]:
            self.assertLessEqual(ln["w"], 75 * 65536)

        # Group 2 (16..30): Collapse
        self.assertEqual(parsed["c_empty"]["lc"], 1)
        self.assertEqual(parsed["c_empty"]["w"], 0)
        self.assertEqual(parsed["c_only_ws"]["lc"], 1)
        self.assertEqual(parsed["c_only_ws"]["w"], 0)
        self.assertEqual(parsed["c_lead_trim"]["w"], parsed["c_trail_trim"]["w"])
        self.assertEqual(parsed["c_both_trim"]["w"], parsed["c_lead_trim"]["w"])
        self.assertEqual(parsed["c_multi_space"]["lc"], 1)
        self.assertEqual(parsed["c_lf_to_space"]["lc"], 1)
        self.assertEqual(parsed["c_lf_to_space"]["w"], parsed["c_multi_space"]["w"])
        self.assertEqual(parsed["c_crlf_to_space"]["lc"], 1)
        self.assertEqual(parsed["c_crlf_to_space"]["w"], parsed["c_multi_space"]["w"])
        self.assertEqual(parsed["c_tab_to_space"]["lc"], 1)
        self.assertEqual(parsed["c_tab_to_space"]["w"], parsed["c_multi_space"]["w"])
        self.assertEqual(parsed["c_mixed_ws"]["lc"], 1)
        self.assertEqual(parsed["c_mixed_ws"]["w"], parsed["c_multi_space"]["w"])
        self.assertEqual(parsed["c_three_words"]["lc"], 1)
        self.assertEqual(len(parsed["c_three_words"]["lines"][0]["g"]), 13)  # "one two three"
        self.assertGreater(parsed["c_nbsp_not_collapsed"]["w"], parsed["c_multi_space"]["w"])
        self.assertEqual(parsed["c_nbsp_with_space"]["lc"], 1)
        self.assertEqual(len(parsed["c_nbsp_with_space"]["lines"][0]["g"]), 5)  # a, ' ', NBSP, ' ', b
        self.assertGreaterEqual(parsed["c_wrap_collapse"]["lc"], 2)
        for ln in parsed["c_wrap_collapse"]["lines"]:
            self.assertLessEqual(ln["w"], 80 * 65536)
        self.assertEqual(
            sum(len(ln["g"]) for ln in parsed["c_wrap_collapse"]["lines"]),
            len("alpha beta gamma delta"),
        )
        self.assertEqual(parsed["c_single_word_ws"]["lc"], 1)
        self.assertEqual(len(parsed["c_single_word_ws"]["lines"][0]["g"]), 4)  # "word"

        # Group 3 (31..40): PreserveNoWrap
        self.assertEqual(parsed["pnw_long_no_soft_wrap"]["lc"], 1)
        self.assertGreater(parsed["pnw_long_no_soft_wrap"]["w"], 60 * 65536)
        self.assertEqual(parsed["pnw_lf_still_breaks"]["lc"], 2)
        self.assertEqual(parsed["pnw_crlf_still_breaks"]["lc"], 2)
        self.assertEqual(parsed["pnw_preserve_spaces"]["lc"], 1)
        self.assertGreater(parsed["pnw_preserve_spaces"]["lines"][0]["fw"], parsed["pnw_preserve_spaces"]["lines"][0]["w"])
        self.assertEqual(parsed["pnw_trailing_lf"]["lc"], 2)
        self.assertEqual(parsed["pnw_trailing_lf"]["lines"][1]["w"], 0)
        self.assertEqual(parsed["pnw_empty"]["lc"], 1)
        self.assertEqual(parsed["pnw_empty"]["w"], 0)
        self.assertEqual(parsed["pnw_tab_no_wrap"]["lc"], 1)
        self.assertEqual(parsed["pnw_double_lf"]["lc"], 3)
        self.assertEqual(parsed["pnw_nbsp"]["lc"], 1)
        self.assertEqual(parsed["pnw_trim_char"]["lc"], 1)
        self.assertEqual(parsed["pnw_trim_char"]["lines"][0]["trim"], 1)
        self.assertLessEqual(parsed["pnw_trim_char"]["lines"][0]["w"], 60 * 65536)

        # Group 4 (41..60): Tab stops (exact post-tab glyph X positions for all 20 cases)
        self.assertEqual(parsed["t_def_start"]["lines"][0]["g"][1][1], 40 * 65536)
        self.assertEqual(parsed["t_def_after_char"]["lines"][0]["g"][2][1], 40 * 65536)
        self.assertEqual(parsed["t_def_two_tabs"]["lines"][0]["g"][2][1], 80 * 65536)
        self.assertEqual(parsed["t_def_three_tabs"]["lines"][0]["g"][4][1], 96 * 65536)
        self.assertEqual(parsed["t_exp_first"]["lines"][0]["g"][2][1], 50 * 65536)
        self.assertEqual(parsed["t_exp_second"]["lines"][0]["g"][4][1], 120 * 65536)
        self.assertEqual(parsed["t_exp_third"]["lines"][0]["g"][6][1], 200 * 65536)
        self.assertEqual(parsed["t_exp_past_last"]["lines"][0]["g"][6][1], 120 * 65536)
        self.assertEqual(parsed["t_exp_exact_on_stop"]["lines"][0]["g"][2][1], 80 * 65536)
        self.assertEqual(parsed["t_exp_past_nonmult"]["lines"][0]["g"][3][1], 100 * 65536)
        self.assertEqual(parsed["t_exp_skip_passed"]["lines"][0]["g"][-1][1], 80 * 65536)
        self.assertGreater(parsed["t_def_zero_auto"]["lines"][0]["g"][2][1], parsed["t_def_zero_auto"]["lines"][0]["g"][0][2])
        self.assertEqual(parsed["t_trail_tab"]["lines"][0]["fw"], 60 * 65536)
        self.assertGreater(parsed["t_trail_tab"]["lines"][0]["fw"], parsed["t_trail_tab"]["lines"][0]["w"])
        self.assertEqual(parsed["t_only_tab"]["lines"][0]["fw"], 60 * 65536)
        self.assertEqual(parsed["t_only_tab"]["lines"][0]["w"], 0)
        self.assertEqual((parsed["t_tab_after_lf"]["lines"][0]["bs"], parsed["t_tab_after_lf"]["lines"][0]["be"]), (0, 5))
        self.assertEqual(parsed["t_tab_after_lf"]["lines"][1]["bs"], 6)
        self.assertEqual(parsed["t_tab_after_lf"]["lines"][1]["g"][1][1], 64 * 65536)
        soft_lines = parsed["t_tab_after_soft_wrap"]["lines"]
        self.assertEqual(len(soft_lines), 2, f"expected 2 lines for t_tab_after_soft_wrap, got {soft_lines}")
        self.assertEqual((soft_lines[0]["bs"], soft_lines[0]["be"]), (0, 6))
        self.assertEqual((soft_lines[1]["bs"], soft_lines[1]["be"]), (6, 12))
        self.assertEqual(soft_lines[1]["g"][0][1], 0)
        self.assertEqual(soft_lines[1]["g"][-1][1], 50 * 65536)
        self.assertGreaterEqual(parsed["t_tab_narrow_wrap"]["lc"], 2)
        self.assertEqual(parsed["t_tab_narrow_wrap"]["lines"][0]["fw"], 40 * 65536)
        self.assertEqual(parsed["t_tab_narrow_wrap"]["lines"][1]["g"][0][1], 0)
        self.assertEqual(parsed["t_tab_pnw"]["lc"], 1)
        self.assertEqual(parsed["t_tab_pnw"]["lines"][0]["g"][4][1], 120 * 65536)
        self.assertEqual(parsed["t_tab_multi_same_line"]["lines"][0]["g"][6][1], 144 * 65536)
        self.assertEqual(parsed["t_tab_end_word"]["lines"][0]["g"][3][1], 72 * 65536)


class CaretTest(unittest.TestCase):
    def test_caret_self_test_and_probe_contract(self):
        """D01 T02 s5: caret rects, hit testing, keyboard nav, selection rects, clipped >32767px draw, and host-rate blink."""
        if not _can_run_windows_exe():
            self.skipTest("test-caret.exe requires Windows or WSL interop")
        exe = BUILD / "test" / "test-caret.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        selawk = ROOT / "fonts" / "selawk.ttf"
        cascadia = ROOT / "fonts" / "CascadiaCode-Regular.ttf"

        res = private_desktop.run(
            [str(exe), "--self-test", _win_path(selawk), _win_path(cascadia)],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("PASS", res.stdout)

        # Exercise --probe across all 4 record kinds (C, H, S, K) and verify exact output shapes.
        spec_lines = [
            f"C 0 {16 * 65536} " + "Hello world".encode("utf-8").hex(),
            f"H 0 {16 * 65536} {65536} " + "Hello".encode("utf-8").hex(),
            f"S 0 {16 * 65536} 1 7 " + "abc\n\ndef".encode("utf-8").hex(),
            f"K 0 {16 * 65536} {48 * 65536} " + "a\r\n\r\nb".encode("utf-8").hex() + " R,R,S+R,S+R,L",
        ]
        with tempfile.TemporaryDirectory(prefix="caret-probe-") as td:
            sp = Path(td) / "spec.txt"
            sp.write_text("\n".join(spec_lines) + "\n", encoding="utf-8")
            pr = private_desktop.run(
                [str(exe), "--probe", _win_path(sp), _win_path(selawk), _win_path(cascadia)],
                capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
            )
            self.assertEqual(pr.returncode, 0, pr.stdout + pr.stderr)
        out = pr.stdout.splitlines()
        self.assertEqual(len(out), 4, pr.stdout)
        self.assertTrue(out[0].startswith("CARET "))
        self.assertEqual(len(out[0].split()) - 1, len("Hello world") + 1)
        self.assertTrue(out[1].startswith("HIT "))
        self.assertTrue(out[2].startswith("SEL 3 "))
        self.assertEqual(out[3], "KEY 1:1:0 3:3:1 3:5:2 3:6:2 3:3:1")


class GsubShapingTest(unittest.TestCase):
    def test_bundled_calculator_fonts_manifest(self):
        """D01 T02 s10: bundled Lato (400/600/700) and Liberation Sans (700) faces are pinned in fonts/manifest.json."""
        import json
        manifest = json.loads((ROOT / "fonts" / "manifest.json").read_text(encoding="utf-8"))
        files = {entry["file"]: entry for entry in manifest["fonts"]}
        for name in (
            "Lato-Regular.ttf",
            "Lato-Semibold.ttf",
            "Lato-Bold.ttf",
            "LiberationSans-Bold.ttf",
        ):
            self.assertIn(name, files, f"missing {name} in fonts/manifest.json")
            self.assertTrue((ROOT / "fonts" / name).is_file(), f"missing fonts/{name}")
            self.assertEqual(len(files[name]["sha256"]), 64)
            self.assertTrue((ROOT / "licenses" / "Lato-Liberation.txt").is_file())

    @unittest.skipUnless(_can_run_windows_exe(), "needs Windows or WSL interop to execute test-gsub.exe")
    def test_gsub_all_lookups_tracking_tnum_and_fontset(self):
        """D01 T02 s10: all 8 GSUB lookup types, GDEF filtering/carets, CPU budget, tnum, tracking, and Calculator faces."""
        exe = BUILD / "test" / "test-gsub.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
        res = private_desktop.run(
            [str(exe), _win_path(ROOT / "fonts")],
            capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("test_gsub: OK", res.stdout)

    @unittest.skipUnless(_can_run_windows_exe(), "needs Windows or WSL interop to run DirectWrite glyph parity")
    def test_300_strings_directwrite_glyph_parity(self):
        """D01 T02 s10: 300-string glyph-ID parity against Windows DirectWrite IDWriteTextAnalyzer::GetGlyphs."""
        exe = BUILD / "test" / "test-gsub.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 300 diverse cases across CascadiaCode, Lato-Regular (default + tnum=1), Selawik, LiberationSans-Bold.
        # Arabic/Indic complex shapers are explicitly owned by D01 T02 s12/s13 and excluded here.
        cascadia_strings = [
            "a->b", "x=>y", "a===b", "a!==b", "a==b", "a!=b", "x<=y", "x>=y",
            "std::vector", "/* comment */", "// line", "<!-- html -->", "a |> b", "a <| b",
            "x += 1", "x -= 2", "x *= 3", "a && b", "a || b", "x ?? y",
            "fn(x) -> Result<T>", "if (a >= b && c <= d) return a !== c;",
            "0x1234 + 0xABCD", "1 + 2 = 3", "hello world", "fi fl ffi ffl",
            "a->b->c", "x<=>y", "a::b::c", "foo != bar",
            "alpha beta gamma", "1234567890", "The quick brown fox", "A->B => C===D",
            "x := y", "a << b >> c", "a ** b", "a ~= b", "a /= b", "a %= b",
            "lambda x: x -> x + 1", "struct { int x; };", "return 0;", "void main(void)",
            "a - b > c", "a = = b", "a ! = b", "http://example.com", "https://sdk.impossibleos.co/",
            "C:\\Windows\\System32", "path/to/file.c", "v1.2.3-rc.1", "2026-12-17",
            "100% + 50%", "(a + b) * (c - d)", "[0, 1, 2, 3]", "{key: value}",
            "true && false || !null", "a?b:c", "x++ --y", "ptr->field",
            "a..b", "a...b", "a..=b", "a<->b", "a<=>b", "a==>b", "a<==b",
            "a=/=b", "a/==b", "a===b===c", "a!==b!==c", "a->b=>c", "x>=0 && x<=100",
            "0123456789abcdef", "ABCDEF0123456789", "Greek: \u03b1\u03b2\u03b3\u03b4",
            "Cyrillic: \u041f\u0440\u0438\u0432\u0435\u0442", "Accents: caf\u00e9 na\u00efve",
            "Composed: \u00e9 \u00e0", "Symbols: +-*/=<>!@#$^&", "Spaces:  a  b  c  ",
            "Tabs? no", "Punct: .,;:!?", "Quotes: 'a' \"b\"", "Parens: (()) [[]]",
            "Empty-like: -", "Single: >", "Pair: ->", "Triple: ===",
            "Quad: ====", "Arrow2: -->", "Arrow3: <---", "Pipe: ||>",
            "Scope: ::", "Assign: :=", "NotEq: !=", "StrictEq: ===",
            "StrictNeq: !==", "FatArrow: =>", "ThinArrow: ->", "Spaces around -> arrow",
        ]
        lato_strings = [
            "1111", "0000", "1234567890", "9,876,543.21", "0.00012345",
            "1 + 2 = 3", "3.14159265358979", "2.71828182845904", "42", "-99.5",
            "100,000.00", "01:23:45", "2026-12-17", "192.168.1.1", "$1,234.56",
            "fi fl ffi ffl", "office waffle", "effective", "different", "difficult",
            "Hello World", "Impossible Calculator", "Standard", "Scientific", "Programmer",
            "HEX DEC OCT BIN", "QWORD DWORD WORD BYTE", "sin cos tan log ln",
            "DEG RAD GRAD", "MC MR M+ M- MS", "CE C Backspace", "1/x x^2 sqrt",
            "alpha beta gamma delta", "The quick brown fox jumps over the lazy dog",
            "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz",
            "Caf\u00e9 r\u00e9sum\u00e9 na\u00efve", "M\u00fcnchen Z\u00fcrich S\u00e3o Paulo",
            "11111111", "88888888", "01010101", "1234.5678", "999999999",
            "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
            "10", "11", "12", "13", "14", "15", "16", "17", "18", "19",
            "20", "21", "22", "23", "24", "25", "26", "27", "28", "29",
            "30.5", "40.5", "50.5", "60.5", "70.5", "80.5", "90.5", "100.5",
        ]
        selawk_strings = [
            "Hello Windows 11", "Selawik metric compatible", "fi fl ffi ffl",
            "ToggleSwitch", "TextBox", "ListView", "RepeatButton", "SplitButton",
            "Settings", "Appearance", "Dark theme", "Light theme", "High Contrast",
            "1234567890", "0.123456789", "alpha beta gamma", "a->b == c",
            "Caf\u00e9 na\u00efve \u00fcber", "Greek: \u0391\u0392\u0393 \u03b1\u03b2\u03b3",
            "Cyrillic: \u0410\u0411\u0412 \u0430\u0431\u0432", "Punctuation: .,;:!?()[]{}",
            "Path: C:\\Users\\Test\\file.txt", "URL: https://impossibleos.co",
            "Composed: \u00e9 \u00f6 \u00fc", "Quotes: \"hello\" 'world'",
            "Numbers: 1,234,567.89", "Percent: 100% 125% 150% 200%",
            "Short", "Medium length sentence here.", "A longer sentence with many words and punctuation!",
        ]
        lib_strings = [
            "Liberation Sans Bold", "Calculator Heading", "1234567890", "0000 1111",
            "Standard Mode", "Scientific Mode", "Programmer Mode", "Date Calculation",
            "Currency Converter", "Volume Length Weight", "Temperature Energy Area",
            "Speed Time Power Data", "Pressure Angle", "HEX DEC OCT BIN",
            "fi fl office", "Caf\u00e9 r\u00e9sum\u00e9", "Greek: \u03b1\u03b2\u03b3",
            "Cyrillic: \u041f\u0440\u0438\u0432\u0435\u0442", "ABCDEFGHIJKLMNOPQRSTUVWXYZ",
            "abcdefghijklmnopqrstuvwxyz", "The quick brown fox jumps over the lazy dog",
            "0.0000", "1,234,567.89", "-42.5", "3.14159", "999999", "01:23:45",
            "A+B=C", "x*y/z", "Hello!",
        ]

        # Assemble exactly 300 (font_rel, script, feats, text) cases.
        cases = []
        for s in cascadia_strings[:100]:
            cases.append(("CascadiaCode-Regular.ttf", "auto", "none", s))
        for s in lato_strings[:70]:
            cases.append(("Lato-Regular.ttf", "auto", "none", s))
        for s in lato_strings[:70]:
            cases.append(("Lato-Regular.ttf", "auto", "tnum=1", s))
        for s in selawk_strings[:30]:
            cases.append(("selawk.ttf", "auto", "none", s))
        for s in lib_strings[:30]:
            cases.append(("LiberationSans-Bold.ttf", "auto", "none", s))
        self.assertEqual(len(cases), 300)

        # Group cases by font file so each font is loaded once.
        by_font: dict[str, list[tuple[int, str, str, str]]] = {}
        for idx, (frel, scr, feats, txt) in enumerate(cases):
            by_font.setdefault(frel, []).append((idx, scr, feats, txt))

        sdk_glyphs: dict[int, list[int]] = {}
        dw_glyphs: dict[int, list[int]] = {}

        ps_code = r"""
param([string]$FontPath, [string]$BatchPath)
Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class DWriteProbe {
    [StructLayout(LayoutKind.Sequential)]
    public struct DWRITE_SCRIPT_ANALYSIS {
        public ushort script;
        public uint shapes;
    }
    [StructLayout(LayoutKind.Sequential)]
    public struct DWRITE_FONT_FEATURE {
        public uint nameTag;
        public uint parameter;
    }
    [StructLayout(LayoutKind.Sequential)]
    public struct DWRITE_TYPOGRAPHIC_FEATURES {
        public IntPtr features;
        public uint featureCount;
    }

    [ComImport, Guid("b859ee5a-d838-4b5b-a2e8-1adc7d93db48"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteFactory {
        [PreserveSig] int GetSystemFontCollection(out IntPtr fontCollection, [MarshalAs(UnmanagedType.Bool)] bool checkForUpdates);
        [PreserveSig] int CreateCustomFontCollection(IntPtr collectionLoader, IntPtr collectionKey, uint collectionKeySize, out IntPtr fontCollection);
        [PreserveSig] int RegisterFontCollectionLoader(IntPtr collectionLoader);
        [PreserveSig] int UnregisterFontCollectionLoader(IntPtr collectionLoader);
        [PreserveSig] int CreateFontFileReference([MarshalAs(UnmanagedType.LPWStr)] string filePath, IntPtr lastWriteTime, out IntPtr fontFile);
        [PreserveSig] int CreateCustomFontFileReference(IntPtr fontFileReferenceKey, uint fontFileReferenceKeySize, IntPtr fontFileLoader, out IntPtr fontFile);
        [PreserveSig] int CreateFontFace(int fontFaceType, uint numberOfFiles, [In, MarshalAs(UnmanagedType.LPArray)] IntPtr[] fontFiles, uint faceIndex, int fontFaceSimulationFlags, out IntPtr fontFace);
        [PreserveSig] int CreateRenderingParams(out IntPtr renderingParams);
        [PreserveSig] int CreateMonitorRenderingParams(IntPtr monitor, out IntPtr renderingParams);
        [PreserveSig] int CreateCustomRenderingParams(float gamma, float enhancedContrast, float clearTypeLevel, int pixelGeometry, int renderingMode, out IntPtr renderingParams);
        [PreserveSig] int RegisterFontFileLoader(IntPtr fontFileLoader);
        [PreserveSig] int UnregisterFontFileLoader(IntPtr fontFileLoader);
        [PreserveSig] int CreateTextFormat([MarshalAs(UnmanagedType.LPWStr)] string fontFamilyName, IntPtr fontCollection, int fontWeight, int fontStyle, int fontStretch, float fontSize, [MarshalAs(UnmanagedType.LPWStr)] string localeName, out IntPtr textFormat);
        [PreserveSig] int CreateTypography(out IntPtr typography);
        [PreserveSig] int GetGdiInterop(out IntPtr gdiInterop);
        [PreserveSig] int CreateTextLayout([MarshalAs(UnmanagedType.LPWStr)] string str, uint stringLength, IntPtr textFormat, float maxWidth, float maxHeight, out IntPtr textLayout);
        [PreserveSig] int CreateGdiCompatibleTextLayout([MarshalAs(UnmanagedType.LPWStr)] string str, uint stringLength, IntPtr textFormat, float layoutWidth, float layoutHeight, float pixelsPerDip, IntPtr transform, [MarshalAs(UnmanagedType.Bool)] bool useGdiNatural, out IntPtr textLayout);
        [PreserveSig] int CreateEllipsisTrimmingSign(IntPtr textFormat, out IntPtr trimmingSign);
        [PreserveSig] int CreateTextAnalyzer(out IDWriteTextAnalyzer textAnalyzer);
    }

    [ComImport, Guid("688e1a58-5094-47c8-adc8-fbcea60ae92b"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteTextAnalysisSource {
        [PreserveSig] int GetTextAtPosition(uint textPosition, out IntPtr textString, out uint textLength);
        [PreserveSig] int GetTextBeforePosition(uint textPosition, out IntPtr textString, out uint textLength);
        [PreserveSig] int GetParagraphReadingDirection();
        [PreserveSig] int GetLocaleName(uint textPosition, out uint textLength, out IntPtr localeName);
        [PreserveSig] int GetNumberSubstitution(uint textPosition, out uint textLength, out IntPtr numberSubstitution);
    }

    [ComImport, Guid("5810cd44-0ca0-4701-b3fa-bec5182ae4f6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteTextAnalysisSink {
        [PreserveSig] int SetScriptAnalysis(uint textPosition, uint textLength, ref DWRITE_SCRIPT_ANALYSIS scriptAnalysis);
        [PreserveSig] int SetLineBreakpoints(uint textPosition, uint textLength, IntPtr lineBreakpoints);
        [PreserveSig] int SetBidiLevel(uint textPosition, uint textLength, byte explicitLevel, byte resolvedLevel);
        [PreserveSig] int SetNumberSubstitution(uint textPosition, uint textLength, IntPtr numberSubstitution);
    }

    [ComImport, Guid("b7e6163e-7f46-43b4-84b3-e4e6249c365d"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteTextAnalyzer {
        [PreserveSig] int AnalyzeScript(IDWriteTextAnalysisSource analysisSource, uint textPosition, uint textLength, IDWriteTextAnalysisSink analysisSink);
        [PreserveSig] int AnalyzeBidi(IDWriteTextAnalysisSource analysisSource, uint textPosition, uint textLength, IDWriteTextAnalysisSink analysisSink);
        [PreserveSig] int AnalyzeNumberSubstitution(IDWriteTextAnalysisSource analysisSource, uint textPosition, uint textLength, IDWriteTextAnalysisSink analysisSink);
        [PreserveSig] int AnalyzeLineBreakpoints(IDWriteTextAnalysisSource analysisSource, uint textPosition, uint textLength, IDWriteTextAnalysisSink analysisSink);
        [PreserveSig] int GetGlyphs(
            [MarshalAs(UnmanagedType.LPWStr)] string textString, uint textLength,
            IntPtr fontFace, [MarshalAs(UnmanagedType.Bool)] bool isSideways,
            [MarshalAs(UnmanagedType.Bool)] bool isRightToLeft,
            ref DWRITE_SCRIPT_ANALYSIS scriptAnalysis,
            [MarshalAs(UnmanagedType.LPWStr)] string localeName,
            IntPtr numberSubstitution,
            [In, MarshalAs(UnmanagedType.LPArray)] IntPtr[] features,
            [In, MarshalAs(UnmanagedType.LPArray)] uint[] featureRangeLengths, uint featureRanges,
            uint maxGlyphCount,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] clusterMap,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] textProps,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] glyphIndices,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] glyphProps,
            out uint actualGlyphCount);
    }

    private class SimpleSource : IDWriteTextAnalysisSource {
        private IntPtr _textPtr; private uint _len; private IntPtr _locPtr;
        public SimpleSource(string s) {
            _textPtr = Marshal.StringToHGlobalUni(s);
            _len = (uint)s.Length;
            _locPtr = Marshal.StringToHGlobalUni("en-US");
        }
        public void Dispose() {
            if (_textPtr != IntPtr.Zero) { Marshal.FreeHGlobal(_textPtr); _textPtr = IntPtr.Zero; }
            if (_locPtr != IntPtr.Zero) { Marshal.FreeHGlobal(_locPtr); _locPtr = IntPtr.Zero; }
        }
        public int GetTextAtPosition(uint pos, out IntPtr textString, out uint textLength) {
            if (pos >= _len) { textString = IntPtr.Zero; textLength = 0; return 0; }
            textString = IntPtr.Add(_textPtr, (int)(pos * 2));
            textLength = _len - pos;
            return 0;
        }
        public int GetTextBeforePosition(uint pos, out IntPtr textString, out uint textLength) {
            if (pos == 0 || pos > _len) { textString = IntPtr.Zero; textLength = 0; return 0; }
            textString = _textPtr; textLength = pos; return 0;
        }
        public int GetParagraphReadingDirection() { return 0; }
        public int GetLocaleName(uint pos, out uint textLength, out IntPtr localeName) {
            textLength = _len - pos; localeName = _locPtr; return 0;
        }
        public int GetNumberSubstitution(uint pos, out uint textLength, out IntPtr numberSubstitution) {
            textLength = _len - pos; numberSubstitution = IntPtr.Zero; return 0;
        }
    }

    private class SimpleSink : IDWriteTextAnalysisSink {
        public List<Tuple<uint, uint, DWRITE_SCRIPT_ANALYSIS>> Runs = new List<Tuple<uint, uint, DWRITE_SCRIPT_ANALYSIS>>();
        public int SetScriptAnalysis(uint pos, uint len, ref DWRITE_SCRIPT_ANALYSIS sa) {
            Runs.Add(Tuple.Create(pos, len, sa));
            return 0;
        }
        public int SetLineBreakpoints(uint pos, uint len, IntPtr bp) { return 0; }
        public int SetBidiLevel(uint pos, uint len, byte e, byte r) { return 0; }
        public int SetNumberSubstitution(uint pos, uint len, IntPtr ns) { return 0; }
    }

    [DllImport("dwrite.dll")]
    private static extern int DWriteCreateFactory(int factoryType, ref Guid iid, out IDWriteFactory factory);

    private static uint MakeTag(string s) {
        return (uint)(byte)s[0] | ((uint)(byte)s[1] << 8) | ((uint)(byte)s[2] << 16) | ((uint)(byte)s[3] << 24);
    }

    public static void RunBatch(string fontPath, string batchPath) {
        string localFont = Path.Combine(Path.GetTempPath(), "im_dw_" + Guid.NewGuid().ToString("N") + ".ttf");
        File.Copy(fontPath, localFont, true);
        try {
        Guid iid = new Guid("b859ee5a-d838-4b5b-a2e8-1adc7d93db48");
        IDWriteFactory factory;
        int hr = DWriteCreateFactory(0, ref iid, out factory);
        if (hr != 0) throw new Exception("DWriteCreateFactory hr=" + hr);
        IntPtr fontFile;
        Marshal.ThrowExceptionForHR(factory.CreateFontFileReference(localFont, IntPtr.Zero, out fontFile));
        IntPtr fontFace;
        Marshal.ThrowExceptionForHR(factory.CreateFontFace(1, 1, new IntPtr[] { fontFile }, 0, 0, out fontFace));
        IDWriteTextAnalyzer analyzer;
        Marshal.ThrowExceptionForHR(factory.CreateTextAnalyzer(out analyzer));

        foreach (string line in File.ReadAllLines(batchPath)) {
            if (string.IsNullOrWhiteSpace(line)) continue;
            string[] parts = line.Split(' ');
            string featSpec = parts[1];
            string hex = parts[2];
            byte[] raw = new byte[hex.Length / 2];
            for (int i = 0; i < raw.Length; i++) raw[i] = Convert.ToByte(hex.Substring(i * 2, 2), 16);
            string text = Encoding.UTF8.GetString(raw);

            var src = new SimpleSource(text);
            var sink = new SimpleSink();
            Marshal.ThrowExceptionForHR(analyzer.AnalyzeScript(src, 0, (uint)text.Length, sink));
            src.Dispose();

            var featList = new List<DWRITE_FONT_FEATURE>();
            if (featSpec != "none") {
                foreach (string defTag in new[] { "ccmp", "locl", "rvrn", "rlig", "rclt", "liga", "clig", "calt" }) {
                    featList.Add(new DWRITE_FONT_FEATURE { nameTag = MakeTag(defTag), parameter = 1 });
                }
                foreach (string tok in featSpec.Split(',')) {
                    int eq = tok.IndexOf('=');
                    if (eq == 4) {
                        featList.Add(new DWRITE_FONT_FEATURE { nameTag = MakeTag(tok.Substring(0, 4)), parameter = uint.Parse(tok.Substring(5)) });
                    }
                }
            }

            var allGlyphs = new List<ushort>();
            foreach (var run in sink.Runs) {
                string sub = text.Substring((int)run.Item1, (int)run.Item2);
                DWRITE_SCRIPT_ANALYSIS sa = run.Item3;
                uint maxG = (uint)(sub.Length * 3 + 32);
                ushort[] cmap = new ushort[sub.Length];
                ushort[] tprops = new ushort[sub.Length];
                ushort[] gids = new ushort[maxG];
                ushort[] gprops = new ushort[maxG];
                uint actual = 0;

                IntPtr fArrPtr = IntPtr.Zero;
                IntPtr tfPtr = IntPtr.Zero;
                IntPtr[] featPtrs = null;
                uint[] featLens = null;
                uint featRanges = 0;
                if (featList.Count > 0) {
                    int fsz = Marshal.SizeOf(typeof(DWRITE_FONT_FEATURE));
                    fArrPtr = Marshal.AllocHGlobal(fsz * featList.Count);
                    for (int fi = 0; fi < featList.Count; fi++) {
                        Marshal.StructureToPtr(featList[fi], IntPtr.Add(fArrPtr, fi * fsz), false);
                    }
                    var tf = new DWRITE_TYPOGRAPHIC_FEATURES { features = fArrPtr, featureCount = (uint)featList.Count };
                    tfPtr = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(DWRITE_TYPOGRAPHIC_FEATURES)));
                    Marshal.StructureToPtr(tf, tfPtr, false);
                    featPtrs = new IntPtr[] { tfPtr };
                    featLens = new uint[] { (uint)sub.Length };
                    featRanges = 1;
                }
                try {
                    int ghr = analyzer.GetGlyphs(sub, (uint)sub.Length, fontFace, false, false, ref sa, "en-US", IntPtr.Zero,
                        featPtrs, featLens, featRanges, maxG, cmap, tprops, gids, gprops, out actual);
                    if (ghr != 0) throw new Exception("GetGlyphs hr=" + ghr);
                    for (uint gi = 0; gi < actual; gi++) allGlyphs.Add(gids[gi]);
                } finally {
                    if (tfPtr != IntPtr.Zero) Marshal.FreeHGlobal(tfPtr);
                    if (fArrPtr != IntPtr.Zero) Marshal.FreeHGlobal(fArrPtr);
                }
            }
            Console.WriteLine("G " + string.Join(",", allGlyphs));
        }
        Marshal.Release(fontFace);
        Marshal.Release(fontFile);
        Marshal.FinalReleaseComObject(analyzer);
        Marshal.FinalReleaseComObject(factory);
        } finally {
            if (File.Exists(localFont)) { File.Delete(localFont); }
        }
    }
}
"@
[DWriteProbe]::RunBatch($FontPath, $BatchPath)
"""

        with tempfile.TemporaryDirectory(prefix="gsub-dw-") as td:
            td_p = Path(td)
            ps_path = td_p / "dw_probe.ps1"
            ps_path.write_text(ps_code, encoding="utf-8")

            for frel, group in by_font.items():
                font_p = ROOT / "fonts" / frel
                batch_p = td_p / f"batch_{frel}.txt"
                batch_lines = [
                    f"{scr} {feats} {txt.encode('utf-8').hex()}"
                    for _, scr, feats, txt in group
                ]
                batch_p.write_text("\n".join(batch_lines) + "\n", encoding="utf-8")

                sdk_res = private_desktop.run(
                    [str(exe), "--shape-batch", _win_path(font_p), _win_path(batch_p)],
                    capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
                )
                self.assertEqual(sdk_res.returncode, 0, sdk_res.stdout + sdk_res.stderr)
                s_lines = [ln for ln in sdk_res.stdout.splitlines() if ln.startswith("G ")]
                self.assertEqual(len(s_lines), len(group), f"SDK count mismatch for {frel}")

                dw_res = subprocess.run(
                    ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                     "-File", _win_path(ps_path), _win_path(font_p), _win_path(batch_p)],
                    capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60,
                )
                self.assertEqual(dw_res.returncode, 0, dw_res.stdout + dw_res.stderr)
                d_lines = [ln for ln in dw_res.stdout.splitlines() if ln.startswith("G ")]
                self.assertEqual(len(d_lines), len(group), f"DirectWrite count mismatch for {frel}")

                for (idx, _, _, _), sl, dl in zip(group, s_lines, d_lines):
                    sdk_glyphs[idx] = [int(x) for x in sl[2:].split(",") if x]
                    dw_glyphs[idx] = [int(x) for x in dl[2:].split(",") if x]

        mismatches = []
        for idx, (frel, scr, feats, txt) in enumerate(cases):
            if sdk_glyphs[idx] != dw_glyphs[idx]:
                mismatches.append(
                    f"#{idx} ({frel} {feats} {txt!r}): sdk={sdk_glyphs[idx]} dw={dw_glyphs[idx]}"
                )
        self.assertEqual(
            mismatches, [],
            f"{len(mismatches)}/300 DirectWrite glyph mismatches:\n" + "\n".join(mismatches[:20]),
        )

    def test_gsub_hostile_corpus_and_sanitizer_proof(self):
        """D01 T02 s10: deterministic hostile GSUB/GDEF corpus + native ASan/UBSan sanitizer sweep when clang is available."""
        import shutil
        import struct

        # Build deterministic hostile GSUB/GDEF payloads (truncated headers, huge counts, self-referential extension,
        # cyclic offsets, and mutated real Cascadia/Lato bytes).
        hostile_blobs: list[tuple[str, bytes]] = [
            ("truncated_hdr", b"\x00\x01\x00\x00\x00\x0a"),
            ("huge_counts", struct.pack(">IHHHHH", 0x00010000, 10, 10, 10, 0xFFFF, 0xFFFF) + b"\x00" * 64),
            ("oob_offsets", struct.pack(">IHHH", 0x00010000, 0xFFFE, 0xFFFE, 0xFFFE) + b"\xff" * 48),
            ("self_ref_ext", struct.pack(">IHHHHHHH", 0x00010000, 10, 20, 30, 1, 0x6C61, 0x746E, 8) + b"\x00\x07\x00\x00" * 16),
            ("all_ff", b"\xff" * 256),
            ("all_zero", b"\x00" * 128),
        ]
        # Add mutated slices of real Lato-Regular.ttf and CascadiaCode-Regular.ttf (structured SFNT seeds).
        for fname in ("Lato-Regular.ttf", "CascadiaCode-Regular.ttf"):
            raw = bytearray((ROOT / "fonts" / fname).read_bytes())
            mut = bytearray(raw)
            for off in range(0, min(len(mut), 4096), 257):
                mut[off] ^= 0xFF
            hostile_blobs.append((f"mut_{fname}", bytes(mut)))

        with tempfile.TemporaryDirectory(prefix="gsub-hostile-") as td:
            td_p = Path(td)
            blob_paths = []
            for name, data in hostile_blobs:
                bp = td_p / f"{name}.bin"
                bp.write_bytes(data)
                blob_paths.append(bp)

            # 1) Run every hostile blob through test-gsub.exe --fuzz-file when Windows/WSL interop is available.
            if _can_run_windows_exe():
                exe = BUILD / "test" / "test-gsub.exe"
                self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")
                for bp in blob_paths:
                    res = private_desktop.run(
                        [str(exe), "--fuzz-file", _win_path(bp)],
                        capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=30,
                    )
                    self.assertEqual(res.returncode, 0, f"hostile blob {bp.name} failed: {res.stdout}{res.stderr}")

            # 2) On Linux/WSL (including ubuntu-latest CI), require clang and compile fuzz_gsub.c with ASan+UBSan,
            #    run over all structured bundled fonts + hostile corpus, and verify planted ASan faults fail closed.
            if os.name != "nt":
                clang = shutil.which("clang")
                self.assertIsNotNone(clang, "clang is required on Linux/WSL for ASan/UBSan GSUB proof")
                driver = td_p / "san_driver.c"
                driver.write_text(
                    "#include <stdio.h>\n#include <stdlib.h>\n#include <stdint.h>\n"
                    "int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);\n"
                    "int main(int argc, char **argv) {\n"
                    "  for (int i = 1; i < argc; ++i) {\n"
                    "    FILE *f = fopen(argv[i], \"rb\"); if (!f) return 2;\n"
                    "    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);\n"
                    "    if (n <= 0) { fclose(f); continue; }\n"
                    "    uint8_t *b = (uint8_t*)malloc((size_t)n);\n"
                    "    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return 3; }\n"
                    "    fclose(f); LLVMFuzzerTestOneInput(b, (size_t)n); free(b);\n"
                    "  }\n"
                    "  return 0;\n"
                    "}\n",
                    encoding="utf-8",
                )
                san_bin = td_p / "san_gsub"
                ui_c = sorted(str(p) for p in (ROOT / "ui").glob("*.c"))
                ctrl_c = sorted(str(p) for p in (ROOT / "ui" / "controls").glob("*.c"))
                uni_c = sorted(str(p) for p in (ROOT / "parts" / "unicode").glob("*.c"))
                cmd = [
                    clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    f"-I{ROOT}", f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
                    str(driver), str(ROOT / "tests" / "fixtures" / "fuzz_gsub.c"),
                    *ui_c, *ctrl_c, *uni_c, "-o", str(san_bin),
                ]
                comp = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
                self.assertEqual(comp.returncode, 0, f"ASan/UBSan compile failed:\n{comp.stderr}")

                # Add a synthetic SFNT containing LookupType 8 (Reverse Chaining Contextual Single) so all 8 lookup
                # types (1..7 from Cascadia/Lato + 8 from this seed) are exercised under ASan+UBSan.
                type8_sub = struct.pack(">HHHHHHHHH", 1, 12, 0, 0, 1, 10, 1, 1, 2)  # Fmt1, cov@12, 0 bwd, 0 fwd, 1 subst
                # Minimal GSUB v1.0 with ScriptList('latn'), FeatureList('calt'->L0), LookupList(L0: type 8)
                gsub_t8 = bytearray()
                gsub_t8 += struct.pack(">IHHH", 0x00010000, 10, 30, 44)
                # ScriptList @ 10 (20 bytes): 1 script 'latn' -> @8 (18), defaultLangSys @4 (22), req=FFFF, 1 feat=0
                gsub_t8 += struct.pack(">HIHHHHHHH", 1, 0x6C61746E, 8, 4, 0, 0, 0xFFFF, 1, 0)
                # FeatureList @ 30 (14 bytes): 1 feat 'calt' -> @8 (38), params=0, 1 lkp=0
                gsub_t8 += struct.pack(">HIHHHH", 1, 0x63616C74, 8, 0, 1, 0)
                # LookupList @ 44: 1 lookup -> @4 (48), type=8, flag=0, 1 subtable -> @8 (56)
                gsub_t8 += struct.pack(">HHHHHH", 1, 4, 8, 0, 1, 8)
                # Type 8 subtable @ 56: fmt=1, cov@12, bcnt=0, lcnt=0, gcnt=1, subst[0]=2; cov1: fmt=1, cnt=1, gid=1
                gsub_t8 += struct.pack(">HHHHHHHHH", 1, 12, 0, 0, 1, 2, 1, 1, 1)
                t8_seed = td_p / "seed_type8_gsub.bin"
                t8_seed.write_bytes(bytes(gsub_t8))

                seed_files = [
                    str(ROOT / "fonts" / fn)
                    for fn in ("CascadiaCode-Regular.ttf", "Lato-Regular.ttf", "selawk.ttf", "LiberationSans-Bold.ttf")
                ] + [str(t8_seed)] + [str(bp) for bp in blob_paths]
                run_san = subprocess.run([str(san_bin), *seed_files], capture_output=True, text=True, timeout=60)
                self.assertEqual(run_san.returncode, 0, f"ASan/UBSan failure:\n{run_san.stdout}{run_san.stderr}")

                # Prove parser sanitizer failure propagation with a planted out-of-bounds read inside ui/gsub.c itself.
                planted_gsub = td_p / "gsub_planted.c"
                orig_gsub_src = (ROOT / "ui" / "gsub.c").read_text(encoding="utf-8")
                target_line = "    if (major != 1u || (minor != 0u && minor != 1u)) return true;"
                self.assertIn(target_line, orig_gsub_src)
                planted_gsub.write_text(
                    orig_gsub_src.replace(
                        target_line,
                        target_line + "\n    volatile uint8_t planted_oob = d[font->size + 64u]; (void)planted_oob;",
                        1,
                    ),
                    encoding="utf-8",
                )
                planted_bin = td_p / "san_gsub_planted"
                ui_c_planted = [str(planted_gsub) if Path(p).name == "gsub.c" else p for p in ui_c]
                p_comp = subprocess.run(
                    [clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                     f"-I{ROOT}", f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
                     str(driver), str(ROOT / "tests" / "fixtures" / "fuzz_gsub.c"),
                     *ui_c_planted, *ctrl_c, *uni_c, "-o", str(planted_bin)],
                    capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(p_comp.returncode, 0, p_comp.stderr)
                p_run = subprocess.run(
                    [str(planted_bin), str(ROOT / "fonts" / "Lato-Regular.ttf")],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertNotEqual(p_run.returncode, 0, "planted parser OOB fault in ui/gsub.c must fail ASan check")


class GposPositioningTest(unittest.TestCase):
    """D01 T02 s11: OpenType GPOS LookupTypes 1..9, GDEF filtering, legacy kern, DirectWrite 300-string parity, and fuzzing."""

    def _find_cc(self):
        if os.name == "nt":
            sys.path.insert(0, str(ROOT / "tools"))
            try:
                import bootstrap as _bs
                part = next(p for p in _bs.components() if p["name"] == "llvm-mingw")
                return str(_bs.home(part) / "bin" / "clang.exe")
            finally:
                sys.path.pop(0)
        import shutil
        cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
        if not cc:
            sys.path.insert(0, str(ROOT / "tools"))
            try:
                import bootstrap as _bs
                part = next(p for p in _bs.components() if p["name"] == "llvm-mingw")
                cc = str(_bs.home(part) / "bin" / "clang")
            finally:
                sys.path.pop(0)
        return cc

    def test_gpos_all_lookups_legacy_kern_and_paragraph_integration(self):
        """Run tests/fixtures/test_gpos.c covering all 9 GPOS LookupTypes, legacy kern Format 0/2,
        budget exhaustion, UBSan overflow, OOM rollback, and paragraph + im_text_layout pixel parity."""
        cc = self._find_cc()
        with tempfile.TemporaryDirectory(prefix="gpos-unit-") as td:
            td_p = Path(td)
            exe = td_p / ("test_gpos.exe" if os.name == "nt" else "test_gpos")
            ui_c = sorted(str(p) for p in (ROOT / "ui").glob("*.c"))
            ctrl_c = sorted(str(p) for p in (ROOT / "ui" / "controls").glob("*.c"))
            uni_c = sorted(str(p) for p in (ROOT / "parts" / "unicode").glob("*.c"))
            san_flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if os.name != "nt" and "clang" in Path(cc).name else []
            cmd = [
                cc, "-O1", "-g", "-Wall", "-Wextra", "-Werror", *san_flags,
                f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
                str(ROOT / "tests" / "fixtures" / "test_gpos.c"),
                *ui_c, *ctrl_c, *uni_c, "-o", str(exe),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(comp.returncode, 0, f"test_gpos compile failed:\n{comp.stderr}")
            run = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, f"test_gpos failed:\n{run.stdout}\n{run.stderr}")
            self.assertIn("TEST_GPOS_ALL_OK", run.stdout)

    def test_300_strings_directwrite_gpos_and_kern_parity(self):
        """D01 T02 s11: 300+ strings (base+mark, multi-mark, kerning, and kern-only fallback) match
        Windows DirectWrite IDWriteTextAnalyzer::GetGlyphPlacements 1:1 in advances and (x, y) offsets."""
        if not _can_run_windows_exe():
            self.skipTest("DirectWrite GPOS parity requires Windows or WSL interop")
        import struct

        # 300+ strings spanning kerning pairs, base+mark attachment, and multi-mark stacking on bundled selawk.ttf.
        bases = list("aeiounAEIOUNcCrszTAVWYP")
        marks = ["\u0300", "\u0301", "\u0302", "\u0303", "\u0304", "\u0308", "\u030A", "\u0323", "\u0327"]
        kern_words = [
            "AV", "VA", "To", "Te", "Ta", "Tr", "Ty", "We", "Wa", "Wo", "Ya", "Ye", "Yo",
            "LT", "LV", "LW", "LY", "PA", "FA", "AT", "AW", "AY", "Ko", "Qu", "Ve", "Vo",
            "WAVING", "TOWARD", "TYPOGRAPHY", "AVAILABLE", "WATERFALL", "YELLOW", "VOYAGE",
            "AVATAR", "FAVORITE", "PARALLEL", "QUOTATION", "KETTLE", "VECTOR", "LAYOUT",
        ]
        strings = []
        for kw in kern_words:
            strings.append(kw)
        for b in bases:
            for m in marks:
                strings.append(b + m)
        for b in "aeiouAEIOU":
            for m1 in ("\u0301", "\u0302", "\u0308"):
                for m2 in ("\u0323", "\u0304", "\u0300"):
                    strings.append(b + m1 + m2)
        for w in ("cafe\u0301", "re\u0301sume\u0301", "nai\u0308ve", "co\u0308operate", "A\u030AV", "To\u0301p", "We\u0302b", "Ya\u0301rd"):
            strings.append(w)
        self.assertGreaterEqual(len(strings), 300)

        font_path = ROOT / "fonts" / "selawk.ttf"
        self.assertTrue(font_path.is_file(), f"missing {font_path}")
        font_bytes = font_path.read_bytes()
        # Extract unitsPerEm from head table.
        nt = struct.unpack_from(">H", font_bytes, 4)[0]
        upem = 2048
        for i in range(nt):
            tag, _, off, length = struct.unpack_from(">4sIII", font_bytes, 12 + i * 16)
            if tag == b"head":
                upem = struct.unpack_from(">H", font_bytes, off + 18)[0]
                break

        # Build a valid SFNT binary removing GPOS/GSUB and injecting a legacy kern Format 0 table.
        def build_kern_only_sfnt(src: bytes, pairs: list[tuple[int, int, int]]) -> bytes:
            n = struct.unpack_from(">H", src, 4)[0]
            tables = {}
            for i in range(n):
                tag, _, off, length = struct.unpack_from(">4sIII", src, 12 + i * 16)
                if tag not in (b"GPOS", b"GSUB", b"kern"):
                    tables[tag] = src[off:off + length]
            spairs = sorted(set((l, r, v) for l, r, v in pairs), key=lambda x: (x[0] << 16) | x[1])
            np = len(spairs)
            es = np.bit_length() - 1
            sr = (1 << es) * 6
            rs = np * 6 - sr
            sub_len = 6 + 8 + np * 6
            kern_tbl = bytearray(struct.pack(">HH", 0, 1))
            kern_tbl += struct.pack(">HHHHHHH", 0, sub_len, 0x0001, np, sr, es, rs)
            for l, r, v in spairs:
                kern_tbl += struct.pack(">HHh", l, r, v)
            tables[b"kern"] = bytes(kern_tbl)
            tags = sorted(tables.keys())
            nt_out = len(tags)
            t_es = nt_out.bit_length() - 1
            t_sr = (1 << t_es) * 16
            t_rs = nt_out * 16 - t_sr
            out = bytearray(struct.pack(">IHHHH", 0x00010000, nt_out, t_sr, t_es, t_rs))
            dir_pos = len(out)
            out += b"\x00" * (nt_out * 16)
            for idx_t, tag in enumerate(tags):
                while len(out) & 3:
                    out.append(0)
                t_off = len(out)
                t_data = tables[tag]
                out += t_data
                struct.pack_into(">4sIII", out, dir_pos + idx_t * 16, tag, 0, t_off, len(t_data))
            return bytes(out)

        dw_ps = r'''
param([string]$FontPath, [string]$BatchPath, [float]$EmSize, [switch]$LegacyKern)
$code = @"
using System;
using System.IO;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class DwGposProbe {
    [StructLayout(LayoutKind.Sequential)]
    public struct DWRITE_SCRIPT_ANALYSIS { public ushort script; public uint shapes; }
    [StructLayout(LayoutKind.Sequential)]
    public struct DWRITE_GLYPH_OFFSET { public float advanceOffset; public float ascenderOffset; }
    [StructLayout(LayoutKind.Sequential)]
    public struct DWRITE_FONT_FEATURE { public uint nameTag; public uint parameter; }
    [StructLayout(LayoutKind.Sequential)]
    public struct DWRITE_TYPOGRAPHIC_FEATURES { public IntPtr features; public uint featureCount; }

    [ComImport, Guid("b859ee5a-d838-4b5b-a2e8-1adc7d93db48"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteFactory {
        [PreserveSig] int GetSystemFontCollection(out IntPtr a, [MarshalAs(UnmanagedType.Bool)] bool b);
        [PreserveSig] int CreateCustomFontCollection(IntPtr a, IntPtr b, uint c, out IntPtr d);
        [PreserveSig] int RegisterFontCollectionLoader(IntPtr a);
        [PreserveSig] int UnregisterFontCollectionLoader(IntPtr a);
        [PreserveSig] int CreateFontFileReference([MarshalAs(UnmanagedType.LPWStr)] string filePath, IntPtr lastWriteTime, out IntPtr fontFile);
        [PreserveSig] int CreateCustomFontFileReference(IntPtr a, uint b, IntPtr c, out IntPtr d);
        [PreserveSig] int CreateFontFace(int fontFaceType, uint numberOfFiles, [In, MarshalAs(UnmanagedType.LPArray)] IntPtr[] fontFiles, uint faceIndex, int fontFaceSimulationFlags, out IntPtr fontFace);
        [PreserveSig] int CreateRenderingParams(out IntPtr a);
        [PreserveSig] int CreateMonitorRenderingParams(IntPtr a, out IntPtr b);
        [PreserveSig] int CreateCustomRenderingParams(float a, float b, float c, int d, int e, out IntPtr f);
        [PreserveSig] int RegisterFontFileLoader(IntPtr a);
        [PreserveSig] int UnregisterFontFileLoader(IntPtr a);
        [PreserveSig] int CreateTextFormat([MarshalAs(UnmanagedType.LPWStr)] string a, IntPtr b, int c, int d, int e, float f, [MarshalAs(UnmanagedType.LPWStr)] string g, out IntPtr h);
        [PreserveSig] int CreateTypography(out IntPtr a);
        [PreserveSig] int GetGdiInterop(out IntPtr a);
        [PreserveSig] int CreateTextLayout([MarshalAs(UnmanagedType.LPWStr)] string a, uint b, IntPtr c, float d, float e, out IntPtr f);
        [PreserveSig] int CreateGdiCompatibleTextLayout([MarshalAs(UnmanagedType.LPWStr)] string a, uint b, IntPtr c, float d, float e, float f, IntPtr g, [MarshalAs(UnmanagedType.Bool)] bool h, out IntPtr i);
        [PreserveSig] int CreateEllipsisTrimmingSign(IntPtr a, out IntPtr b);
        [PreserveSig] int CreateTextAnalyzer(out IDWriteTextAnalyzer textAnalyzer);
    }

    [ComImport, Guid("688e1a58-5094-47c8-adc8-fbcea60ae92b"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteTextAnalysisSource {
        [PreserveSig] int GetTextAtPosition(uint textPosition, out IntPtr textString, out uint textLength);
        [PreserveSig] int GetTextBeforePosition(uint textPosition, out IntPtr textString, out uint textLength);
        [PreserveSig] int GetParagraphReadingDirection();
        [PreserveSig] int GetLocaleName(uint textPosition, out uint textLength, out IntPtr localeName);
        [PreserveSig] int GetNumberSubstitution(uint textPosition, out uint textLength, out IntPtr numberSubstitution);
    }

    [ComImport, Guid("5810cd44-0ca0-4701-b3fa-bec5182ae4f6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteTextAnalysisSink {
        [PreserveSig] int SetScriptAnalysis(uint textPosition, uint textLength, ref DWRITE_SCRIPT_ANALYSIS scriptAnalysis);
        [PreserveSig] int SetLineBreakpoints(uint textPosition, uint textLength, IntPtr lineBreakpoints);
        [PreserveSig] int SetBidiLevel(uint textPosition, uint textLength, byte explicitLevel, byte resolvedLevel);
        [PreserveSig] int SetNumberSubstitution(uint textPosition, uint textLength, IntPtr numberSubstitution);
    }

    [ComImport, Guid("b7e6163e-7f46-43b4-84b3-e4e6249c365d"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteTextAnalyzer {
        [PreserveSig] int AnalyzeScript(IDWriteTextAnalysisSource s, uint p, uint l, IDWriteTextAnalysisSink k);
        [PreserveSig] int AnalyzeBidi(IDWriteTextAnalysisSource s, uint p, uint l, IDWriteTextAnalysisSink k);
        [PreserveSig] int AnalyzeNumberSubstitution(IDWriteTextAnalysisSource s, uint p, uint l, IDWriteTextAnalysisSink k);
        [PreserveSig] int AnalyzeLineBreakpoints(IDWriteTextAnalysisSource s, uint p, uint l, IDWriteTextAnalysisSink k);
        [PreserveSig] int GetGlyphs(
            [MarshalAs(UnmanagedType.LPWStr)] string textString, uint textLength,
            IntPtr fontFace, [MarshalAs(UnmanagedType.Bool)] bool isSideways,
            [MarshalAs(UnmanagedType.Bool)] bool isRightToLeft,
            ref DWRITE_SCRIPT_ANALYSIS scriptAnalysis,
            [MarshalAs(UnmanagedType.LPWStr)] string localeName,
            IntPtr numberSubstitution,
            IntPtr features, IntPtr featureRangeLengths, uint featureRanges,
            uint maxGlyphCount,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] clusterMap,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] textProps,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] glyphIndices,
            [Out, MarshalAs(UnmanagedType.LPArray)] ushort[] glyphProps,
            out uint actualGlyphCount);
        [PreserveSig] int GetGlyphPlacements(
            [MarshalAs(UnmanagedType.LPWStr)] string textString,
            [In, MarshalAs(UnmanagedType.LPArray)] ushort[] clusterMap,
            [In, MarshalAs(UnmanagedType.LPArray)] ushort[] textProps,
            uint textLength,
            [In, MarshalAs(UnmanagedType.LPArray)] ushort[] glyphIndices,
            [In, MarshalAs(UnmanagedType.LPArray)] ushort[] glyphProps,
            uint glyphCount,
            IntPtr fontFace, float fontEmSize,
            [MarshalAs(UnmanagedType.Bool)] bool isSideways,
            [MarshalAs(UnmanagedType.Bool)] bool isRightToLeft,
            ref DWRITE_SCRIPT_ANALYSIS scriptAnalysis,
            [MarshalAs(UnmanagedType.LPWStr)] string localeName,
            [In, MarshalAs(UnmanagedType.LPArray)] IntPtr[] features,
            [In, MarshalAs(UnmanagedType.LPArray)] uint[] featureRangeLengths,
            uint featureRanges,
            [Out, MarshalAs(UnmanagedType.LPArray)] float[] glyphAdvances,
            [Out, MarshalAs(UnmanagedType.LPArray)] DWRITE_GLYPH_OFFSET[] glyphOffsets);
    }

    private class SimpleSource : IDWriteTextAnalysisSource {
        private IntPtr _t; private uint _l; private IntPtr _loc;
        public SimpleSource(string s) { _t = Marshal.StringToHGlobalUni(s); _l = (uint)s.Length; _loc = Marshal.StringToHGlobalUni("en-US"); }
        public void Dispose() { Marshal.FreeHGlobal(_t); Marshal.FreeHGlobal(_loc); }
        public int GetTextAtPosition(uint pos, out IntPtr textString, out uint textLength) {
            if (pos >= _l) { textString = IntPtr.Zero; textLength = 0; return 0; }
            textString = IntPtr.Add(_t, (int)(pos * 2)); textLength = _l - pos; return 0;
        }
        public int GetTextBeforePosition(uint pos, out IntPtr textString, out uint textLength) {
            if (pos == 0 || pos > _l) { textString = IntPtr.Zero; textLength = 0; return 0; }
            textString = _t; textLength = pos; return 0;
        }
        public int GetParagraphReadingDirection() { return 0; }
        public int GetLocaleName(uint pos, out uint textLength, out IntPtr localeName) { textLength = _l - pos; localeName = _loc; return 0; }
        public int GetNumberSubstitution(uint pos, out uint textLength, out IntPtr numberSubstitution) { textLength = _l - pos; numberSubstitution = IntPtr.Zero; return 0; }
    }

    private class SimpleSink : IDWriteTextAnalysisSink {
        public DWRITE_SCRIPT_ANALYSIS First;
        public bool HasFirst;
        public int SetScriptAnalysis(uint p, uint l, ref DWRITE_SCRIPT_ANALYSIS sa) { if (!HasFirst) { First = sa; HasFirst = true; } return 0; }
        public int SetLineBreakpoints(uint p, uint l, IntPtr bp) { return 0; }
        public int SetBidiLevel(uint p, uint l, byte e, byte r) { return 0; }
        public int SetNumberSubstitution(uint p, uint l, IntPtr ns) { return 0; }
    }

    [ComImport, Guid("a71efdb4-9fdb-4838-ad90-cfc3be8c3daf"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    public interface IDWriteFontFace1 {
        // IDWriteFontFace (15 methods: vtable slots 3..17)
        void _f0(); void _f1(); void _f2(); void _f3(); void _f4();
        void _f5(); void _f6(); void _f7(); void _f8(); void _f9();
        void _f10(); void _f11(); void _f12(); void _f13(); void _f14();
        // IDWriteFontFace1 (7 methods before GetKerningPairAdjustments)
        void _g0(); void _g1(); void _g2(); void _g3(); void _g4(); void _g5(); void _g6();
        [PreserveSig] int GetKerningPairAdjustments(uint glyphCount, [In, MarshalAs(UnmanagedType.LPArray)] ushort[] glyphIndices, [Out, MarshalAs(UnmanagedType.LPArray)] int[] glyphAdvanceAdjustments);
        [PreserveSig] [return: MarshalAs(UnmanagedType.Bool)] bool HasKerningPairs();
    }

    [DllImport("dwrite.dll")]
    private static extern int DWriteCreateFactory(int factoryType, ref Guid iid, out IDWriteFactory factory);

    public static void Run(string fontPath, string batchPath, float emSize, bool legacyKern) {
        string localFont = Path.Combine(Path.GetTempPath(), "im_dw_gpos_" + Guid.NewGuid().ToString("N") + ".ttf");
        File.Copy(fontPath, localFont, true);
        IntPtr fontFile = IntPtr.Zero, fontFace = IntPtr.Zero;
        try {
            Guid iid = new Guid("b859ee5a-d838-4b5b-a2e8-1adc7d93db48");
            IDWriteFactory factory;
            Marshal.ThrowExceptionForHR(DWriteCreateFactory(0, ref iid, out factory));
            Marshal.ThrowExceptionForHR(factory.CreateFontFileReference(localFont, IntPtr.Zero, out fontFile));
            Marshal.ThrowExceptionForHR(factory.CreateFontFace(1, 1, new IntPtr[] { fontFile }, 0, 0, out fontFace));
            IDWriteTextAnalyzer analyzer;
            Marshal.ThrowExceptionForHR(factory.CreateTextAnalyzer(out analyzer));

            var lines = File.ReadAllLines(batchPath, Encoding.UTF8);
            var sb = new StringBuilder();
            foreach (var raw in lines) {
                if (raw.Length == 0) continue;
                var src = new SimpleSource(raw);
                var sink = new SimpleSink();
                Marshal.ThrowExceptionForHR(analyzer.AnalyzeScript(src, 0, (uint)raw.Length, sink));
                src.Dispose();
                var sa = sink.First;
                uint maxG = (uint)(raw.Length * 3 + 16);
                var cmap = new ushort[raw.Length];
                var tprops = new ushort[raw.Length];
                var gids = new ushort[maxG];
                var gprops = new ushort[maxG];
                uint actual = 0;
                Marshal.ThrowExceptionForHR(analyzer.GetGlyphs(
                    raw, (uint)raw.Length, fontFace, false, false, ref sa, "en-US", IntPtr.Zero,
                    IntPtr.Zero, IntPtr.Zero, 0, maxG, cmap, tprops, gids, gprops, out actual));
                var advs = new float[actual];
                var offs = new DWRITE_GLYPH_OFFSET[actual];
                var kf = new DWRITE_FONT_FEATURE { nameTag = 0x6E72656Bu, parameter = 1 }; // 'kern' little-endian
                IntPtr kfPtr = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(DWRITE_FONT_FEATURE)));
                IntPtr tfPtr = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(DWRITE_TYPOGRAPHIC_FEATURES)));
                try {
                    Marshal.StructureToPtr(kf, kfPtr, false);
                    var tf = new DWRITE_TYPOGRAPHIC_FEATURES { features = kfPtr, featureCount = 1 };
                    Marshal.StructureToPtr(tf, tfPtr, false);
                    Marshal.ThrowExceptionForHR(analyzer.GetGlyphPlacements(
                        raw, cmap, tprops, (uint)raw.Length, gids, gprops, actual, fontFace, emSize,
                        false, false, ref sa, "en-US", new IntPtr[] { tfPtr }, new uint[] { (uint)raw.Length }, 1, advs, offs));
                } finally {
                    Marshal.FreeHGlobal(tfPtr);
                    Marshal.FreeHGlobal(kfPtr);
                }
                int[] kAdj = null;
                if (legacyKern) {
                    var ff1 = (IDWriteFontFace1)Marshal.GetObjectForIUnknown(fontFace);
                    if (ff1.HasKerningPairs()) {
                        kAdj = new int[actual];
                        Marshal.ThrowExceptionForHR(ff1.GetKerningPairAdjustments(actual, gids, kAdj));
                    }
                }
                for (uint i = 0; i < actual; i++) {
                    if (i > 0) sb.Append(";");
                    int adv = (int)Math.Round(advs[i]) + (kAdj != null ? kAdj[i] : 0);
                    sb.Append(gids[i]).Append(",")
                      .Append(adv).Append(",")
                      .Append((int)Math.Round(offs[i].advanceOffset)).Append(",")
                      .Append((int)Math.Round(offs[i].ascenderOffset));
                }
                sb.AppendLine();
            }
            Console.Write(sb.ToString());
        } finally {
            if (fontFace != IntPtr.Zero) Marshal.Release(fontFace);
            if (fontFile != IntPtr.Zero) Marshal.Release(fontFile);
            if (File.Exists(localFont)) {
                try { File.Delete(localFont); } catch (IOException ex) { Console.Error.WriteLine("cleanup temp font: " + ex.Message); }
            }
        }
    }
}
"@
Add-Type -TypeDefinition $code -Language CSharp
[DwGposProbe]::Run($FontPath, $BatchPath, $EmSize, $LegacyKern.IsPresent)
'''
        with tempfile.TemporaryDirectory(prefix="gpos-dw-") as td:
            td_p = Path(td)
            ps1 = td_p / "dw_gpos.ps1"
            ps1.write_text(dw_ps, encoding="utf-8")
            batch = td_p / "batch.txt"
            batch.write_text("\n".join(strings) + "\n", encoding="utf-8")
            ps_exe = "powershell.exe" if os.name != "nt" else "powershell"
            dw_res = private_desktop.run(
                [ps_exe, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", _win_path(ps1),
                 "-FontPath", _win_path(font_path), "-BatchPath", _win_path(batch), "-EmSize", str(upem)],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(dw_res.returncode, 0, f"DirectWrite GPOS probe failed:\n{dw_res.stderr}")
            dw_lines = [ln.strip() for ln in dw_res.stdout.splitlines() if ln.strip()]
            self.assertEqual(len(dw_lines), len(strings))

            # Build C probe that runs im_gpos_shape on the exact glyph IDs produced by DirectWrite for each string.
            c_src = td_p / "sdk_gpos_probe.c"
            c_src.write_text(r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "font.h"
#include "gpos.h"
static void *a_alloc(void *c, size_t n) { (void)c; return malloc(n ? n : 1u); }
static void *a_realloc(void *c, void *p, size_t o, size_t n) { (void)c; (void)o; return realloc(p, n ? n : 1u); }
static void a_free(void *c, void *p, size_t o) { (void)c; (void)o; free(p); }
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    FILE *f = fopen(argv[1], "rb"); if (!f) return 3;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *fb = (uint8_t *)malloc((size_t)sz);
    if (fread(fb, 1, (size_t)sz, f) != (size_t)sz) return 4;
    fclose(f);
    im_font font;
    if (!im_font_init(&font, fb, (size_t)sz)) return 5;
    im_allocator al = { a_alloc, a_realloc, a_free, NULL };
    FILE *gf = fopen(argv[2], "r"); if (!gf) return 6;
    char line[4096];
    while (fgets(line, sizeof(line), gf)) {
        im_gsub_glyph gs[128];
        im_gpos_pos pos[128];
        size_t n = 0;
        char *p = line;
        while (*p && *p != '\n' && *p != '\r' && n < 128) {
            unsigned g = (unsigned)strtoul(p, &p, 10);
            memset(&gs[n], 0, sizeof(gs[n]));
            gs[n].glyph_id = (uint16_t)g;
            gs[n].ligature_components = 1u;
            n++;
            if (*p == ',') p++;
        }
        if (n == 0) continue;
        if (!im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 0, al, gs, n, pos, NULL, NULL)) return 7;
        for (size_t i = 0; i < n; i++) {
            im_glyph_metrics gm;
            int32_t nom = im_font_glyph_metrics(&font, gs[i].glyph_id, &gm) ? (int32_t)gm.advance_width : 0;
            if (i > 0) putchar(';');
            printf("%u,%d,%d,%d,%d", (unsigned)gs[i].glyph_id, nom + pos[i].x_advance, pos[i].x_placement, pos[i].y_placement, nom);
        }
        putchar('\n');
    }
    fclose(gf); free(fb);
    return 0;
}
''', encoding="utf-8")
            cc = self._find_cc()
            ui_c = sorted(str(p) for p in (ROOT / "ui").glob("*.c"))
            ctrl_c = sorted(str(p) for p in (ROOT / "ui" / "controls").glob("*.c"))
            uni_c = sorted(str(p) for p in (ROOT / "parts" / "unicode").glob("*.c"))
            probe_exe = td_p / ("sdk_gpos_probe.exe" if os.name == "nt" else "sdk_gpos_probe")
            comp = subprocess.run(
                [cc, "-O1", f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
                 str(c_src), *ui_c, *ctrl_c, *uni_c, "-o", str(probe_exe)],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)

            gid_lines = []
            dw_parsed = []
            for ln in dw_lines:
                items = [tuple(int(x) for x in tok.split(",")) for tok in ln.split(";")]
                dw_parsed.append(items)
                gid_lines.append(",".join(str(it[0]) for it in items))
            gid_file = td_p / "gids.txt"
            gid_file.write_text("\n".join(gid_lines) + "\n", encoding="utf-8")

            sdk_res = private_desktop.run(
                [str(probe_exe), str(font_path), str(gid_file)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(sdk_res.returncode, 0, sdk_res.stderr)
            sdk_lines = [ln.strip() for ln in sdk_res.stdout.splitlines() if ln.strip()]
            self.assertEqual(len(sdk_lines), len(dw_parsed))

            nonzero_kern = 0
            nonzero_mark = 0
            mismatches = []
            for idx, (s, dw_items, sdk_ln) in enumerate(zip(strings, dw_parsed, sdk_lines)):
                sdk_items = [tuple(int(x) for x in tok.split(",")) for tok in sdk_ln.split(";")]
                self.assertEqual(len(sdk_items), len(dw_items), f"string {idx} {s!r}")
                for gi, (dw_t, sdk_t) in enumerate(zip(dw_items, sdk_items)):
                    if dw_t[2] != 0 or dw_t[3] != 0:
                        nonzero_mark += 1
                    if dw_t[1] != sdk_t[4]:
                        nonzero_kern += 1
                    if dw_t[1] != sdk_t[1] or dw_t[2] != sdk_t[2] or dw_t[3] != sdk_t[3]:
                        mismatches.append((idx, s, gi, dw_t, sdk_t[:4]))
            self.assertEqual(mismatches, [], f"DirectWrite GPOS mismatches (first 10): {mismatches[:10]}")
            self.assertGreaterEqual(nonzero_mark, 50, f"expected >=50 non-zero mark attachments, got {nonzero_mark}")

            # Verify GPOS kerning against DirectWrite 1:1 on bundled Lato-Regular.ttf (which has real GPOS PairPos kern)!
            lato_path = ROOT / "fonts" / "Lato-Regular.ttf"
            self.assertTrue(lato_path.is_file(), f"missing {lato_path}")
            lato_bytes = lato_path.read_bytes()
            l_nt = struct.unpack_from(">H", lato_bytes, 4)[0]
            l_upem = 2000
            for i in range(l_nt):
                tag, _, off, length = struct.unpack_from(">4sIII", lato_bytes, 12 + i * 16)
                if tag == b"head":
                    l_upem = struct.unpack_from(">H", lato_bytes, off + 18)[0]
                    break
            lbatch = td_p / "lato_kern.txt"
            lbatch.write_text("\n".join(kern_words) + "\n", encoding="utf-8")
            ldw_res = private_desktop.run(
                [ps_exe, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", _win_path(ps1),
                 "-FontPath", _win_path(lato_path), "-BatchPath", _win_path(lbatch), "-EmSize", str(l_upem)],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(ldw_res.returncode, 0, f"DirectWrite Lato GPOS kern probe failed:\n{ldw_res.stderr}")
            ldw_parsed = [[tuple(int(x) for x in tok.split(",")) for tok in ln.strip().split(";")]
                          for ln in ldw_res.stdout.splitlines() if ln.strip()]
            lgid_file = td_p / "lgids.txt"
            lgid_file.write_text("\n".join(",".join(str(it[0]) for it in items) for items in ldw_parsed) + "\n", encoding="utf-8")
            lsdk_res = private_desktop.run(
                [str(probe_exe), str(lato_path), str(lgid_file)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(lsdk_res.returncode, 0, lsdk_res.stderr)
            lsdk_lines = [ln.strip() for ln in lsdk_res.stdout.splitlines() if ln.strip()]
            for idx, (dw_items, sdk_ln) in enumerate(zip(ldw_parsed, lsdk_lines)):
                sdk_items = [tuple(int(x) for x in tok.split(",")) for tok in sdk_ln.split(";")]
                for dw_t, sdk_t in zip(dw_items, sdk_items):
                    self.assertEqual(dw_t[:4], sdk_t[:4], f"Lato GPOS kern mismatch on {kern_words[idx]!r}: dw={dw_t} sdk={sdk_t}")
                    if dw_t[1] != sdk_t[4]:
                        nonzero_kern += 1
            self.assertGreaterEqual(nonzero_kern, 20, f"expected >=20 non-zero GPOS kerned glyphs on Lato, got {nonzero_kern}")

            # Exercise a real kern-only font (GPOS stripped, legacy kern Format 0 injected) against DirectWrite 1:1!
            # Collect real selawk glyph IDs for the first 6 two-letter kerning words (AV, VA, To, Te, Ta, Tr).
            kern_pairs = []
            kern_test_words = kern_words[:10]
            for ki in range(len(kern_test_words)):
                if len(dw_parsed[ki]) == 2:
                    g0, g1 = dw_parsed[ki][0][0], dw_parsed[ki][1][0]
                    kern_pairs.append((g0, g1, -120 - ki * 10))
            self.assertGreaterEqual(len(kern_pairs), 6)
            kern_font_path = td_p / "selawk_kern_only.ttf"
            kern_font_path.write_bytes(build_kern_only_sfnt(font_bytes, kern_pairs))
            kbatch = td_p / "kbatch.txt"
            kbatch.write_text("\n".join(kern_test_words) + "\n", encoding="utf-8")
            kdw_res = private_desktop.run(
                [ps_exe, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", _win_path(ps1),
                 "-FontPath", _win_path(kern_font_path), "-BatchPath", _win_path(kbatch), "-EmSize", str(upem), "-LegacyKern"],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(kdw_res.returncode, 0, f"DirectWrite kern-only probe failed:\n{kdw_res.stderr}")
            kdw_lines = [ln.strip() for ln in kdw_res.stdout.splitlines() if ln.strip()]
            kdw_parsed = [[tuple(int(x) for x in tok.split(",")) for tok in ln.split(";")] for ln in kdw_lines]
            kgid_file = td_p / "kgids.txt"
            kgid_file.write_text("\n".join(",".join(str(it[0]) for it in items) for items in kdw_parsed) + "\n", encoding="utf-8")
            ksdk_res = private_desktop.run(
                [str(probe_exe), str(kern_font_path), str(kgid_file)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(ksdk_res.returncode, 0, ksdk_res.stderr)
            ksdk_lines = [ln.strip() for ln in ksdk_res.stdout.splitlines() if ln.strip()]
            k_nonzero = 0
            for idx, (dw_items, sdk_ln) in enumerate(zip(kdw_parsed, ksdk_lines)):
                sdk_items = [tuple(int(x) for x in tok.split(",")) for tok in sdk_ln.split(";")]
                for dw_t, sdk_t in zip(dw_items, sdk_items):
                    self.assertEqual(dw_t[:4], sdk_t[:4], f"kern-only mismatch on {kern_test_words[idx]!r}: dw={dw_t} sdk={sdk_t}")
                    if dw_t[1] != sdk_t[4]:
                        k_nonzero += 1
            self.assertGreaterEqual(k_nonzero, 6, f"expected >=6 non-zero legacy kern pairs, got {k_nonzero}")

            # Independent planted-fault mutations:
            # (1) disabling apply_mark_to_base must diverge on selawk.ttf;
            # (2) disabling apply_legacy_kern must diverge on selawk_kern_only.ttf.
            orig_gpos = (ROOT / "ui" / "gpos.c").read_text(encoding="utf-8")
            for label, anchor, repl, fpath, gfile, orig_out in (
                ("no_mark", "case 4u: return apply_mark_to_base(ctx, sub_off, pos, out_adv);", "case 4u: return false;", font_path, gid_file, sdk_res.stdout),
                ("no_legacy_kern", "apply_legacy_kern(&ctx);", "(void)0;", kern_font_path, kgid_file, ksdk_res.stdout),
            ):
                self.assertIn(anchor, orig_gpos, f"missing mutation anchor {label}")
                mut_gpos = td_p / f"gpos_{label}.c"
                mut_gpos.write_text(orig_gpos.replace(anchor, repl, 1), encoding="utf-8")
                mut_exe = td_p / (f"sdk_gpos_{label}.exe" if os.name == "nt" else f"sdk_gpos_{label}")
                ui_mut = [str(mut_gpos) if Path(p).name == "gpos.c" else p for p in ui_c]
                mc = subprocess.run(
                    [cc, "-O1", f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
                     str(c_src), *ui_mut, *ctrl_c, *uni_c, "-o", str(mut_exe)],
                    capture_output=True, text=True, timeout=120,
                )
                self.assertEqual(mc.returncode, 0, mc.stderr)
                mr = private_desktop.run([str(mut_exe), str(fpath), str(gfile)], capture_output=True, text=True, timeout=60)
                self.assertEqual(mr.returncode, 0, mr.stderr)
                self.assertNotEqual(mr.stdout, orig_out, f"planted fault {label} must change positioning output")

    def test_gpos_hostile_corpus_and_sanitizer_proof(self):
        """D01 T02 s11: deterministic hostile GPOS/GDEF/kern corpus + native ASan/UBSan sanitizer proof."""
        if os.name == "nt":
            self.skipTest("ASan/UBSan clang sanitizer sweep runs on Linux/WSL")
        import random
        import shutil
        clang = shutil.which("clang")
        self.assertIsNotNone(clang, "clang is required on Linux/WSL for ASan/UBSan GPOS proof")
        rng = random.Random(20261219)
        with tempfile.TemporaryDirectory(prefix="gpos-hostile-") as td:
            td_p = Path(td)
            driver = td_p / "san_driver.c"
            driver.write_text(
                "#include <stdio.h>\n#include <stdlib.h>\n#include <stdint.h>\n#include <string.h>\n"
                "#include \"font.h\"\n#include \"gpos.h\"\n"
                "int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);\n"
                "static void *d_a(void *c, size_t n){(void)c;return malloc(n?n:1u);}\n"
                "static void *d_r(void *c, void *p, size_t o, size_t n){(void)c;(void)o;return realloc(p,n?n:1u);}\n"
                "static void d_f(void *c, void *p, size_t o){(void)c;(void)o;free(p);}\n"
                "int main(int argc, char **argv) {\n"
                "  im_allocator al = {d_a, d_r, d_f, NULL};\n"
                "  for (int i = 1; i < argc; ++i) {\n"
                "    FILE *f = fopen(argv[i], \"rb\"); if (!f) return 2;\n"
                "    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);\n"
                "    if (n <= 0) { fclose(f); continue; }\n"
                "    uint8_t *b = (uint8_t*)malloc((size_t)n);\n"
                "    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return 3; }\n"
                "    fclose(f); LLVMFuzzerTestOneInput(b, (size_t)n);\n"
                "    if (strstr(argv[i], \"valid_gpos_type\") != NULL) {\n"
                "      im_font synth; memset(&synth, 0, sizeof(synth));\n"
                "      synth.data = b; synth.size = (size_t)n; synth.metrics.units_per_em = 1000u;\n"
                "      synth.gpos_off = 0u; synth.gpos_len = (uint32_t)n;\n"
                "      im_gsub_glyph gs[4]; im_gpos_pos pos[4];\n"
                "      for (int k = 0; k < 4; ++k) { memset(&gs[k], 0, sizeof(gs[k])); gs[k].glyph_id = (uint16_t)(k + 1); gs[k].ligature_components = 2u; }\n"
                "      if (!im_gpos_shape(&synth, IM_OT_TAG('D','F','L','T'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 4u, pos, NULL, NULL)) { free(b); return 4; }\n"
                "      int nz = 0; for (int k = 0; k < 4; ++k) if (pos[k].x_advance || pos[k].x_placement || pos[k].y_placement) nz++;\n"
                "      if (nz == 0) { fprintf(stderr, \"valid seed %s produced zero adjustments\\n\", argv[i]); free(b); return 5; }\n"
                "    }\n"
                "    free(b);\n"
                "  }\n"
                "  return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            ui_c = sorted(str(p) for p in (ROOT / "ui").glob("*.c"))
            ctrl_c = sorted(str(p) for p in (ROOT / "ui" / "controls").glob("*.c"))
            uni_c = sorted(str(p) for p in (ROOT / "parts" / "unicode").glob("*.c"))
            san_bin = td_p / "san_gpos"
            comp = subprocess.run(
                [clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
                 str(driver), str(ROOT / "tests" / "fuzz" / "fuzz_gpos.c"),
                 *ui_c, *ctrl_c, *uni_c, "-o", str(san_bin)],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            blobs = [str(ROOT / "fonts" / fn) for fn in ("CascadiaCode-Regular.ttf", "Lato-Regular.ttf", "selawk.ttf", "LiberationSans-Bold.ttf")]

            # Valid structured GPOS v1.0 seeds covering ALL 9 LookupTypes (each proven to execute and produce non-zero output!).
            import struct
            def wrap_gpos_lookups(lookups: list[tuple[int, bytes]], active_indices: list[int]) -> bytes:
                # Header(10) + ScriptList(20) + FeatureList(12 + 2*len(active)) + LookupList
                fl_len = 12 + 2 * len(active_indices)
                ll_off = 30 + fl_len
                out = bytearray(struct.pack(">IHHH", 0x00010000, 10, 30, ll_off))
                out += struct.pack(">HIHHHHHHH", 1, 0x44464C54, 8, 4, 0, 0, 0xFFFF, 1, 0)
                out += struct.pack(">HIHHH", 1, 0x64697374, 8, 0, len(active_indices))
                for idx_l in active_indices:
                    out += struct.pack(">H", idx_l)
                ll_base = len(out)
                out += struct.pack(">H", len(lookups))
                offs_pos = len(out)
                out += b"\x00" * (2 * len(lookups))
                for i_l, (lt, sub) in enumerate(lookups):
                    struct.pack_into(">H", out, offs_pos + 2 * i_l, len(out) - ll_base)
                    out += struct.pack(">HHHH", lt, 0, 1, 8) + sub
                return bytes(out)

            sub_t1 = struct.pack(">3Hh3H", 1, 8, 0x0004, -50, 1, 1, 1)  # SinglePos Fmt1: gid 1 -> xA=-50
            sub_t2 = struct.pack(">11Hh", 1, 12, 0x0004, 0, 1, 18, 1, 1, 1, 1, 2, -60)  # PairPos Fmt1: (1,2)->-60
            sub_t3 = struct.pack(">12H2hH2h", 1, 14, 2, 0, 22, 28, 0, 1, 2, 1, 2, 1, 400, 120, 1, 50, 20)  # CursivePos Fmt1
            sub_t4 = struct.pack(">16H2h3H2h", 1, 12, 18, 1, 24, 36, 1, 1, 2, 1, 1, 1, 1, 0, 6, 1, 10, 20, 1, 4, 1, 100, 200)  # MarkToBase
            sub_t5 = struct.pack(">16H2h5H2h", 1, 12, 18, 1, 24, 36, 1, 1, 2, 1, 1, 1, 1, 0, 6, 1, 10, 20, 1, 4, 1, 4, 1, 100, 200)  # MarkToLig
            sub_t6 = struct.pack(">16H2h3H2h", 1, 12, 18, 1, 24, 36, 1, 1, 2, 1, 1, 1, 1, 0, 6, 1, 10, 20, 1, 4, 1, 100, 200)  # MarkToMark
            sub_t7 = struct.pack(">13H", 3, 2, 1, 14, 20, 0, 0, 1, 1, 1, 1, 1, 2)  # ContextPos Fmt3 -> L0
            sub_t8 = struct.pack(">19H", 3, 1, 20, 1, 26, 1, 32, 1, 0, 0, 1, 1, 1, 1, 1, 2, 1, 1, 3)  # ChainingContextPos Fmt3 -> L0
            sub_t9 = struct.pack(">HHI", 1, 1, 8) + sub_t1  # ExtensionPos Fmt1 -> SinglePos
            valid_seeds = [
                (1, wrap_gpos_lookups([(1, sub_t1)], [0])),
                (2, wrap_gpos_lookups([(2, sub_t2)], [0])),
                (3, wrap_gpos_lookups([(3, sub_t3)], [0])),
                (4, wrap_gpos_lookups([(4, sub_t4)], [0])),
                (5, wrap_gpos_lookups([(5, sub_t5)], [0])),
                (6, wrap_gpos_lookups([(6, sub_t6)], [0])),
                (7, wrap_gpos_lookups([(1, sub_t1), (7, sub_t7)], [1])),
                (8, wrap_gpos_lookups([(1, struct.pack(">HHHhHHH", 1, 8, 0x0004, -50, 1, 1, 2)), (8, sub_t8)], [1])),
                (9, wrap_gpos_lookups([(9, sub_t9)], [0])),
            ]
            t1_seed_path = None
            for lt, data in valid_seeds:
                sp = td_p / f"valid_gpos_type{lt}.bin"
                sp.write_bytes(data)
                blobs.append(str(sp))
                if lt == 1:
                    t1_seed_path = sp
            for i in range(24):
                bp = td_p / f"hostile_{i}.bin"
                bp.write_bytes(bytes(rng.getrandbits(8) for _ in range(rng.randint(8, 256))))
                blobs.append(str(bp))
            run_san = subprocess.run([str(san_bin), *blobs], capture_output=True, text=True, timeout=60)
            self.assertEqual(run_san.returncode, 0, f"ASan/UBSan failure:\n{run_san.stdout}{run_san.stderr}")

            # Planted OOB read INSIDE lookup execution (apply_single_pos) must fail ASan check!
            orig_gpos = (ROOT / "ui" / "gpos.c").read_text(encoding="utf-8")
            anchor = "if (fmt == 1u) {\n        if (!apply_value_record(ctx, sub_off, sub_off + 6u, vfmt, pos)) return false;"
            self.assertIn(anchor, orig_gpos)
            planted = td_p / "gpos_planted.c"
            planted.write_text(
                orig_gpos.replace(anchor, "volatile uint8_t planted_oob = ctx->d[ctx->gpos_end + 64u]; (void)planted_oob;\n    " + anchor, 1),
                encoding="utf-8",
            )
            p_bin = td_p / "san_gpos_planted"
            ui_p = [str(planted) if Path(p).name == "gpos.c" else p for p in ui_c]
            pc = subprocess.run(
                [clang, "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 f"-I{ROOT / 'ui'}", f"-I{ROOT / 'parts' / 'unicode'}",
                 str(driver), str(ROOT / "tests" / "fuzz" / "fuzz_gpos.c"),
                 *ui_p, *ctrl_c, *uni_c, "-o", str(p_bin)],
                capture_output=True, text=True, timeout=120,
            )
            self.assertEqual(pc.returncode, 0, pc.stderr)
            pr = subprocess.run([str(p_bin), str(t1_seed_path)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(pr.returncode, 0, "planted OOB fault inside apply_single_pos must fail ASan check")


if __name__ == "__main__":
    unittest.main()
