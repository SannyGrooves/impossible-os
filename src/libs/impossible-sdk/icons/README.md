# Impossible Symbols, Phase A, version 3 (2026-12-15)

Version 3 (2026-12-15) fixes what the operator found in version 2: distorted arrowheads and frayed stroke ends. Every 45-degree end, axis end, curve end and right-angle apex is now pixel-finished by `core.finish`, curved arrows share one head rule (`glyphs2.ring_arrow`), and every glyph was reviewed again one at a time by Astra over five rounds.

Version 2 replaced the Phase A set the operator rejected on 2026-12-09: parts overlapped, curves were segmented, shapes were distorted by point snapping, and some glyphs were off-centre. Every glyph was redrawn one at a time for each grid. Each glyph was reviewed on its own card by GPT-6.2 Astra (read-only `codex exec` with the rendered card attached), and each failure was fixed and reviewed again.

## What is here

- `regular/`, `filled/`, `accent/`: 204 glyphs, 820 SVGs.
  - `Name.svg` is the 16 px drawing and `Name.20.svg` is the 20 px drawing. Each is drawn for its own grid, not scaled.
  - Accent paths carry `data-layer="accent"` (COLR palette entry 1).
  - A style is present only where the glyph has it: Accent only where one part names the action, Filled only where there is a selected state.
- `manifest.json`: each glyph's Segoe name, codepoint, meaning and styles. `legacy-aliases.json`: the 13 old Segoe UI Symbol codepoints the WinUI templates still use.
- `final-regular.png`, `final-filled.png`, `final-accent.png`: every glyph magnified, then at true 16 and 20 px on light and dark.
- `source/`: the generator.
  - `core.py`: exact geometry (true arcs, exact corner fillets, pixel-grid helpers).
  - `glyphs2.py`: one definition per glyph and grid.
  - `checks.py`: the gates. `card.py`: review cards. `review.sh`: the Astra review.
  - `approved/`: the exact SVGs the operator approved, for symbols designed in an attended session (`docs/glyph-design.md`). `glyph(..., approved=...)` skips `core.finish`.
  - `run.py check|review <names|all>`, `export.py`, `sheets.py`.
  - Needs `resvg-py` and `pillow`.
- `review/`: every review round's verdicts (version 2: `round*.txt`; version 3: `2026-12-15-round1.txt` to `round5.txt`), the latest verdict per glyph (`astra-verdicts.json`), who drew each glyph (`artists.json`) and the gate run over the final set (`gates.txt`: 204 of 204 pass).

## The gates every glyph passes, at 16 and 20 px

- Curves are true arcs or Beziers, never runs of short segments.
- Horizontal and vertical stroke edges fall on whole pixels.
- 45-degree strokes run through pixel centres, so they are crisp.
- Circle extremes fall on whole pixels.
- Parts never touch unless they are joined by design. Where one part sits in front of another, the back part is cut back by a gap.
- The ink is centred, or sits 1 px above-left of centre for glyphs built on a single centre stroke or apex. It fills the 1..15 (1..19) live area unless the glyph is deliberately small.
- Filled knockouts stop inside the outline and never break the silhouette.
- An arrowhead is two equal arms, each at 45 degrees or on an axis.

## Review record

- Version 3, five rounds of one Astra review per glyph: 85, 122, 164, 168 and then 184 of 203 passed.
- The last 19 reached the five-round review cap. impossible/main made the final call on each, by kind of finding:
  - **Asterisk, BatteryCharging9, Bluetooth, Cut, Font, Mail:** kept. Their remaining findings are part-inked pixels on strokes that are not at 45 degrees or on an axis (the asterisk's 60-degree arms, the bolt's bends, the rune's crossing, the blade tips, the A and the envelope flap). No end point on such a line lands on a pixel centre.
  - **BackToWindow, DeveloperTools:** kept. resvg quantises coverage at 16 and 20 px: a sharp right-angle corner pixel reads 191 of 255 with a round or a mitred join, though it is fully inked at 10x, and the chevron apex with its dab reads 248.
  - **FastForward, Rewind, Shuffle, Unpin, SaveAs, OpenFolderHorizontal:** kept. Their findings are the flat or tapered ends a gap cut leaves where one part passes behind another; a round end there would close the 1 px gap.
  - **Info:** kept. Its 2 px stem has a 0.25 corner; a square stem would read as a bar, not an i.
  - **ActionCenter:** kept. The bubble's tail tip is a closed outline's acute corner, which resvg never inks fully.
  - **Edit, Highlight, Repair:** kept as version 2 decided (the chisel nib, and the handle that stops short of the box to stay on the grid). Their remaining findings, the Filled knockout seam and the counter width across a diagonal tool body, were not redrawn in version 3.
- **CalculatorBackspace** passed on its first review as design B1 (Rounded, Regular only), chosen by the operator on 2026-12-16 (Heliograph request `1797448269313111-8dd579`). B1 is the first approved design B moved onto the pixel grid. The approved quadratic curves are stored as the same curves in cubic form: the exported SVG matches the approved one at 2x, and differs by at most 48 of 255 on edge pixels at 1x and 16 at 64x.
- Rules recorded as fixed decisions, so they are not reported as defects:
  - Single-stroke and single-apex glyphs (plus, arrows, chevrons, brightness, refresh) sit 1 px above-left of true centre, because a 1 px line cannot sit on the centre of an even grid.
  - A round cap on a 1 px stroke renders as a square pixel end.
  - A 0.5-unit centreline corner is Brand's 1-unit outside radius.
  - Status glyphs are filled shapes with a 2 px knocked-out symbol.
  - A curve's free end that cannot land on a pixel centre may leave one part-inked pixel.
  - A 2 px diagonal (the Bold glyphs, the status X and tick) cannot be pixel-exact on an even grid.
  - The Bold glyphs use 2 px strokes.
  - The volume family is left-aligned by design.

## Artist and font handoff (2026-12-15)

- **Artist of the first 203 symbols:** Claude Opus (`impossible/main` lane: Phase A v2 on 2026-12-09 in `b363761` and v3 on 2026-12-15 in `a73fa7a`), reviewed individually by Codex/Astra.
- **Artist for Phases B and C:** Claude Opus draws every remaining symbol (`D01 T02 §15` and `§16`, enforced by `claude-opus` in `todo/plan.json`); record `"artist"` for each symbol so Impossible Fonts can assign a different-family judge.
- **No separate installed SDK font:** `Iodine` in Impossible Fonts carries these `icons/` drawings under the Segoe Fluent Icons and Segoe MDL2 Assets code points for Windows programs, so the SDK does not publish a separate installed `Impossible Symbols` TTF font. The SDK embeds portable vector data in `ui/icon_data.{h,c}` (`tools/winui/icons.py`).
- **Format stability:** Keep `icons/manifest.json` (`name`, `codepoint`, `styles`, `mirror`), `icons/legacy-aliases.json`, and the 20 px SVG files in their present format; notify `impossible/fonts` before any format change. Land new glyphs in batches of 50 to 100 (most-used Windows program symbols first), notify `impossible/fonts` after each batch, and redraw any symbol Impossible Fonts returns as a finding.

## Still owed (SDK)

1. Phases B and C (`D01 T02 §15` and `§16`, Claude Opus): extend `source/glyphs2.py` in batches of 50 to 100, run `source/run.py check` and `source/run.py review` on every new glyph, regenerate `ui/icon_data.{h,c}`, and notify `impossible/fonts`.
2. Wire any new template codepoints and legacy aliases into `tools/winui/templates.py` `ICON_GLYPHS` as needed.
