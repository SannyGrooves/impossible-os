"""Frame, visual-dump, and script-log checks the stored and live reference tests share."""
import contextlib
import html
import json
import math
import os
import re
import struct
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def _px_round(value):
    """Round half-up so every 1-device-pixel shift changes the rasterized pixel edge by 1."""
    return math.floor(value + 0.5)


def _host_platform():
    return "windows" if os.name == "nt" else "linux"


def _safe_segment(name):
    cleaned = re.sub(r"[^A-Za-z0-9._-]+", "_", str(name or "unnamed")).strip("._")
    return cleaned[:96] or "unnamed"


def visual_dump_enabled(env=None):
    """Return True only when visual frame dumping is explicitly opted into."""
    environ = os.environ if env is None else env
    raw = str(environ.get("IMPOSSIBLE_VISUAL_DUMP", "")).strip().lower()
    if raw in ("1", "true", "yes", "on"):
        return True
    if env is None and "--visual-dump" in sys.argv[1:]:
        return True
    return False


def visual_dump_root(build_dir=None, env=None):
    """Return the visual dump output directory for the active build or explicit IMPOSSIBLE_VISUAL_DIR."""
    if build_dir is not None:
        return Path(build_dir) / "visual"
    environ = os.environ if env is None else env
    vdir = environ.get("IMPOSSIBLE_VISUAL_DIR")
    if vdir:
        return Path(vdir)
    bdir = environ.get("IMPOSSIBLE_BUILD")
    if bdir:
        return Path(bdir) / "visual"
    return ROOT / "build" / _host_platform() / "visual"


def visual_dump_index_path(build_dir=None, env=None):
    """Return the exact path of the per-run visual dump index.html."""
    return visual_dump_root(build_dir=build_dir, env=env) / "index.html"


def _png_chunk(tag, payload):
    crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)


def bgra_to_png_bytes(bgra, width, height, *, opaque=False):
    """Encode a tight top-down BGRA8 buffer as a standard RGBA8 PNG using stdlib zlib.

    When opaque=True (for RGB-only 0x00RRGGBB buffers), force PNG alpha to 255 so images
    render visibly opaque in browsers and viewers instead of transparent.
    """
    if len(bgra) != width * height * 4:
        raise ValueError(f"bgra_to_png_bytes: expected {width * height * 4} bytes, got {len(bgra)}")
    stride = width * 4
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # PNG filter type 0 (None)
        row_off = y * stride
        for x in range(width):
            i = row_off + x * 4
            b, g, r, a = bgra[i], bgra[i + 1], bgra[i + 2], (255 if opaque else bgra[i + 3])
            rows.extend((r, g, b, a))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(rows), level=6)
    return b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b"")


def make_diff_bgra(mine, real, width, height, *, pixel_masks=(), limit=0, check_alpha=False, pixel_limit_fn=None):
    """Produce a BGRA8 diff image with masked regions tinted blue and differing pixels highlighted."""
    if len(mine) != width * height * 4 or len(real) != width * height * 4:
        raise ValueError("make_diff_bgra: buffer size does not match width*height*4")
    channels = 4 if check_alpha else 3
    out = bytearray(width * height * 4)
    for y in range(height):
        row = y * width
        for x in range(width):
            idx = (row + x) * 4
            mb, mg, mr = mine[idx], mine[idx + 1], mine[idx + 2]
            if pixel_masks and any(x0 <= x < x1 and y0 <= y < y1 for x0, y0, x1, y1 in pixel_masks):
                # Excluded by layout mask: tint cool slate-blue over dimmed candidate.
                out[idx] = (mb // 2) + 96
                out[idx + 1] = (mg // 2) + 48
                out[idx + 2] = (mr // 2) + 20
                out[idx + 3] = 255
                continue
            off = max(abs(mine[idx + c] - real[idx + c]) for c in range(channels))
            px_limit = pixel_limit_fn(x, y) if pixel_limit_fn is not None else limit
            if off == 0:
                lum = (mr * 77 + mg * 150 + mb * 29) >> 9  # 50% grayscale
                out[idx] = lum
                out[idx + 1] = lum
                out[idx + 2] = lum
                out[idx + 3] = 255
            elif off <= px_limit:
                # Within tolerance: warm amber scaled by diff magnitude.
                boost = min(255, 140 + off * 3)
                out[idx] = 32
                out[idx + 1] = min(255, (boost * 4) // 5)
                out[idx + 2] = boost
                out[idx + 3] = 255
            else:
                # Exceeds tolerance: bright magenta-red highlight.
                out[idx] = 128
                out[idx + 1] = 0
                out[idx + 2] = 255
                out[idx + 3] = 255
    return bytes(out)


@contextlib.contextmanager
def _manifest_lock(root):
    root.mkdir(parents=True, exist_ok=True)
    lock_path = root / ".visual_dump.lock"
    fp = open(lock_path, "a+b")
    try:
        if os.name == "nt":
            import msvcrt
            msvcrt.locking(fp.fileno(), msvcrt.LK_LOCK, 1)
        else:
            import fcntl
            fcntl.flock(fp.fileno(), fcntl.LOCK_EX)
        yield
    finally:
        try:
            if os.name == "nt":
                import msvcrt
                fp.seek(0)
                msvcrt.locking(fp.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                import fcntl
                fcntl.flock(fp.fileno(), fcntl.LOCK_UN)
        except OSError as exc:
            sys.stderr.write(f"frames: unlock failed on {lock_path}: {exc}\n")
        fp.close()


def _atomic_write_bytes(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = None
    try:
        with tempfile.NamedTemporaryFile(dir=str(path.parent), prefix=path.stem + ".", suffix=".tmp", delete=False) as tf:
            tmp_path = Path(tf.name)
            tf.write(data)
        if os.name != "nt":
            os.chmod(tmp_path, 0o644)
        tmp_path.replace(path)
    except OSError:
        if tmp_path is not None and tmp_path.exists():
            tmp_path.unlink(missing_ok=True)
        raise


def _render_index_html(entries, meta=None):
    passed_n = sum(1 for e in entries if e.get("passed"))
    failed_n = len(entries) - passed_n
    meta = meta if isinstance(meta, dict) else {}
    raw_status = str(meta.get("overall_status") or "").strip().upper()
    exit_code = meta.get("test_exit_code")
    is_fail = (
        failed_n > 0
        or raw_status == "FAIL"
        or (exit_code is not None and exit_code != 0)
    )
    overall_status = "FAIL" if is_fail else "PASS"
    overall_cls = "fail" if is_fail else "pass"

    meta_block = ""
    if meta:
        commit = str(meta.get("commit") or "")
        commit_short = str(meta.get("commit_short") or commit[:7])
        commit_subject = str(meta.get("commit_subject") or "")
        built_at = str(meta.get("built_at") or "")
        ci_run_id = meta.get("ci_run_id")
        main_sha = str(meta.get("main_sha") or "")
        main_short = str(meta.get("main_short") or main_sha[:7])
        behind_main = bool(meta.get("behind_main"))
        failure_summary = str(meta.get("failure_summary") or "")

        parts = [f"<span class='badge {overall_cls}'>{overall_status}</span>"]
        if commit:
            parts.append(
                f" <strong>Commit:</strong> <code title='{html.escape(commit, quote=True)}'>"
                f"{html.escape(commit_short, quote=True)}</code>"
            )
            if commit_subject:
                parts.append(f" ({html.escape(commit_subject, quote=True)})")
        if built_at:
            parts.append(f" &middot; <strong>Built:</strong> <code>{html.escape(built_at, quote=True)}</code>")
        if ci_run_id is not None and str(ci_run_id).strip():
            parts.append(f" &middot; <strong>CI run:</strong> <code>#{html.escape(str(ci_run_id), quote=True)}</code>")
        meta_block += f"<div class='run-meta'>{''.join(parts)}</div>\n"
        if behind_main:
            meta_block += (
                "<div class='banner behind'>"
                f"<strong>Behind main:</strong> showing <code>{html.escape(commit_short, quote=True)}</code>, "
                f"<code>origin/main</code> is at <code>{html.escape(main_short, quote=True)}</code>."
                "</div>\n"
            )
        elif main_short:
            meta_block += (
                "<div class='banner current'>"
                f"Up to date with <code>origin/main</code> (<code>{html.escape(main_short, quote=True)}</code>)."
                "</div>\n"
            )
        if failure_summary:
            meta_block += (
                "<pre class='failure-summary'>"
                f"{html.escape(failure_summary, quote=True)}"
                "</pre>\n"
            )

    rows = []
    for e in sorted(entries, key=lambda item: (item["test"], item["case"])):
        status = "PASS" if e["passed"] else "FAIL"
        cls = "pass" if e["passed"] else "fail"
        rel = f"{e['test_dir']}/{e['case_dir']}"
        rows.append(
            f"<tr class='{cls}'>"
            f"<td><span class='badge {cls}'>{status}</span></td>"
            f"<td><code>{html.escape(str(e['test']), quote=True)}</code><br>"
            f"<strong>{html.escape(str(e['case']), quote=True)}</strong>"
            f"<div class='meta'>{int(e['width'])}x{int(e['height'])} "
            f"{html.escape(str(e.get('detail', '')), quote=True)}</div></td>"
            f"<td><img src='{html.escape(rel, quote=True)}/ours.png' alt='ours'></td>"
            f"<td><img src='{html.escape(rel, quote=True)}/reference.png' alt='reference'></td>"
            f"<td><img src='{html.escape(rel, quote=True)}/diff.png' alt='diff'></td>"
            f"</tr>"
        )
    return (
        "<!doctype html>\n<html lang='en'>\n<head>\n<meta charset='utf-8'>\n"
        "<meta http-equiv='Content-Security-Policy' "
        "content=\"default-src 'none'; img-src 'self'; style-src 'unsafe-inline';\">\n"
        "<title>Impossible SDK Visual Test Dump</title>\n"
        "<style>"
        "body{font-family:system-ui,sans-serif;background:#181818;color:#eee;margin:20px;}"
        "h1{margin:0 0 8px 0;font-size:20px;}"
        ".run-meta{margin:0 0 10px 0;font-size:14px;color:#ddd;}"
        ".banner{margin:0 0 12px 0;padding:8px 12px;border-radius:4px;font-size:13px;}"
        ".banner.behind{background:#4d3812;color:#ffd98a;border:1px solid #8a641d;}"
        ".banner.current{background:#183324;color:#a8e6be;border:1px solid #2b5c3f;}"
        ".failure-summary{background:#2a171c;color:#ffb4c2;border:1px solid #6b1828;"
        "padding:10px;border-radius:4px;overflow-x:auto;font-size:12px;white-space:pre-wrap;}"
        ".summary{margin:0 0 16px 0;color:#bbb;font-size:14px;}"
        "table{border-collapse:collapse;width:100%;}"
        "th,td{border:1px solid #333;padding:8px;vertical-align:top;text-align:left;}"
        "th{background:#222;position:sticky;top:0;}"
        "tr.fail{background:#2a171c;}"
        ".badge{display:inline-block;padding:2px 8px;border-radius:4px;font-weight:700;font-size:12px;}"
        ".badge.pass{background:#1d4d2c;color:#9ef0b8;}"
        ".badge.fail{background:#6b1828;color:#ff9eb0;}"
        ".meta{color:#aaa;font-size:12px;margin-top:4px;}"
        "img{display:block;image-rendering:pixelated;max-width:320px;background:#000;border:1px solid #444;}"
        "</style>\n</head>\n<body>\n"
        f"<h1>Impossible SDK Visual Test Dump</h1>\n"
        f"{meta_block}"
        f"<p class='summary'>Cases: {len(entries)} (PASS: {passed_n}, FAIL: {failed_n}). "
        "Diff key: dimmed gray = identical, amber = within limit, magenta = over limit, blue = masked.</p>\n"
        "<table><thead><tr><th>Status</th><th>Case</th><th>Ours</th><th>Reference</th><th>Diff</th></tr></thead>\n"
        "<tbody>\n" + "\n".join(rows) + "\n</tbody></table>\n</body>\n</html>\n"
    )


def render_visual_index(root, meta=None):
    """Stamp manifest.json and index.html in root with run metadata without mutating case PNGs."""
    root = Path(root)
    if root.is_symlink():
        raise PermissionError(f"frames: refusing to render visual index through symlinked root {root}")
    manifest_path = root / "manifest.json"
    run_id = ""
    entries = []
    if manifest_path.is_file():
        loaded = json.loads(manifest_path.read_text(encoding="utf-8"))
        if isinstance(loaded, dict):
            run_id = str(loaded.get("run_id") or "")
            if isinstance(loaded.get("entries"), list):
                entries = loaded["entries"]
    payload = {"run_id": run_id, "entries": entries}
    if meta is not None:
        payload["meta"] = dict(meta)
    _atomic_write_bytes(manifest_path, json.dumps(payload, indent=2).encode("utf-8"))
    index_path = root / "index.html"
    _atomic_write_bytes(index_path, _render_index_html(entries, meta=meta).encode("utf-8"))
    return manifest_path, index_path


PUBLISHED_MARKER = ".impossible-visual-published"


def _ensure_writable_visual_root(root):
    """Refuse to write manual visual dumps into a symlinked or published visual release."""
    if root.is_symlink():
        raise PermissionError(
            f"frames: refusing to write visual dump through symlinked root {root}; "
            "set IMPOSSIBLE_VISUAL_DIR to a writable folder for manual dumps"
        )
    if (root / PUBLISHED_MARKER).is_file():
        raise PermissionError(
            f"frames: refusing to overwrite published visual release at {root}; "
            "set IMPOSSIBLE_VISUAL_DIR to a writable folder for manual dumps"
        )


def dump_visual_case(
    test_name,
    case_name,
    mine,
    real,
    width,
    height,
    *,
    passed,
    detail="",
    pixel_masks=(),
    limit=0,
    check_alpha=False,
    pixel_limit_fn=None,
    build_dir=None,
    env=None,
):
    """When IMPOSSIBLE_VISUAL_DUMP is enabled, save ours.png, reference.png, diff.png and update index.html."""
    if not visual_dump_enabled(env):
        return None
    environ = os.environ if env is None else env
    run_id = str(environ.get("IMPOSSIBLE_VISUAL_DUMP_RUN_ID") or f"pid-{os.getpid()}")
    root = visual_dump_root(build_dir=build_dir, env=env)
    _ensure_writable_visual_root(root)
    test_dir = _safe_segment(test_name)
    case_dir = _safe_segment(case_name)
    out_dir = root / test_dir / case_dir
    opaque = not check_alpha
    diff_bgra = make_diff_bgra(
        mine,
        real,
        width,
        height,
        pixel_masks=pixel_masks,
        limit=limit,
        check_alpha=check_alpha,
        pixel_limit_fn=pixel_limit_fn,
    )
    ours_png = bgra_to_png_bytes(mine, width, height, opaque=opaque)
    ref_png = bgra_to_png_bytes(real, width, height, opaque=opaque)
    diff_png = bgra_to_png_bytes(diff_bgra, width, height, opaque=True)

    with _manifest_lock(root):
        _ensure_writable_visual_root(root)
        _atomic_write_bytes(out_dir / "ours.png", ours_png)
        _atomic_write_bytes(out_dir / "reference.png", ref_png)
        _atomic_write_bytes(out_dir / "diff.png", diff_png)
        manifest_path = root / "manifest.json"
        entries = []
        if manifest_path.is_file():
            try:
                loaded = json.loads(manifest_path.read_text(encoding="utf-8"))
                if isinstance(loaded, dict) and loaded.get("run_id") == run_id and isinstance(loaded.get("entries"), list):
                    entries = loaded["entries"]
            except (OSError, ValueError) as exc:
                sys.stderr.write(f"frames: could not read {manifest_path}: {exc}\n")
        key = (test_dir, case_dir)
        entries = [e for e in entries if (e.get("test_dir"), e.get("case_dir")) != key]
        entries.append({
            "test": str(test_name),
            "case": str(case_name),
            "test_dir": test_dir,
            "case_dir": case_dir,
            "width": int(width),
            "height": int(height),
            "passed": bool(passed),
            "detail": str(detail),
        })
        payload = {"run_id": run_id, "entries": entries}
        _atomic_write_bytes(manifest_path, json.dumps(payload, indent=2).encode("utf-8"))
        _atomic_write_bytes(root / "index.html", _render_index_html(entries).encode("utf-8"))
    return out_dir


def extract_mask_rects(layout_node):
    """Collect frame-relative logical rectangles for all text and icon nodes in a Dump.cs layout tree."""
    rects = []
    if layout_node.get("IsText") or layout_node.get("IsIcon"):
        r = layout_node["Rect"]
        rects.append((layout_node.get("Name") or layout_node.get("Type"), r["X"], r["Y"], r["Width"], r["Height"]))
    for ch in layout_node.get("Children", []):
        rects.extend(extract_mask_rects(ch))
    return rects


def compare_frames_with_layout_mask(
    mine,
    real,
    width,
    height,
    scale,
    cand_rects,
    ref_rects,
    limit=0,
    rect_tol_px=0,
    *,
    test_name=None,
    case_name=None,
    build_dir=None,
    env=None,
):
    """Compare candidate and reference rasterized text/icon pixel bounds FIRST, then compare unmasked pixels."""
    if len(cand_rects) != len(ref_rects):
        raise ValueError(f"masked element count mismatch: candidate={len(cand_rects)} vs reference={len(ref_rects)}")
    pixel_masks = []
    for (cname, cx, cy, cw, ch), (rname, rx, ry, rw, rh) in zip(cand_rects, ref_rects):
        if cname != rname:
            raise ValueError(f"masked element name mismatch: {cname!r} vs {rname!r}")
        cx0, cy0, cx1, cy1 = _px_round(cx * scale), _px_round(cy * scale), _px_round((cx + cw) * scale), _px_round((cy + ch) * scale)
        rx0, ry0, rx1, ry1 = _px_round(rx * scale), _px_round(ry * scale), _px_round((rx + rw) * scale), _px_round((ry + rh) * scale)
        if max(abs(cx0 - rx0), abs(cy0 - ry0), abs(cx1 - rx1), abs(cy1 - ry1)) > rect_tol_px:
            raise ValueError(
                f"masked element {rname!r} moved at scale={scale}: cand_px=({cx0},{cy0},{cx1},{cy1}) vs ref_px=({rx0},{ry0},{rx1},{ry1})"
            )
        # Convert logical DIPs to target pixels and clip to frame bounds.
        x0 = max(0, min(width, rx0))
        y0 = max(0, min(height, ry0))
        x1 = max(0, min(width, rx1))
        y1 = max(0, min(height, ry1))
        pixel_masks.append((x0, y0, x1, y1))

    worst = 0
    for y in range(height):
        for x in range(width):
            if any(x0 <= x < x1 and y0 <= y < y1 for x0, y0, x1, y1 in pixel_masks):
                continue
            off = max(abs(mine[(y * width + x) * 4 + k] - real[(y * width + x) * 4 + k]) for k in range(4))
            if off > worst:
                worst = off
    passed = worst <= limit
    if test_name and case_name:
        dump_visual_case(
            test_name,
            case_name,
            mine,
            real,
            width,
            height,
            passed=passed,
            detail=f"worst={worst} limit={limit} masks={len(pixel_masks)}",
            pixel_masks=pixel_masks,
            limit=limit,
            check_alpha=True,
            build_dir=build_dir,
            env=env,
        )
    if not passed:
        raise ValueError(f"unmasked pixel diff {worst} exceeds limit {limit}")
    return worst


def validate_script_log(script_log, require_modalities=("pointer", "keyboard", "touch")):
    """Verify a Script.cs log exercised every required input modality with real routed events and focus."""
    events = script_log.get("Events", [])
    final = script_log.get("FinalState", {})
    if not events:
        raise ValueError("empty script event log")
    seen_mods = set()
    clicks = 0
    step_pressed = set()
    step_released = set()
    gesture_steps = set()
    for ev in events:
        step = ev.get("Step", "")
        name = ev.get("Event", "")
        ptype = ev.get("PointerType", "")
        if step.endswith(":pointer_click") or step.endswith(":touch_tap"):
            gesture_steps.add(step)
            if name == "PointerPressed":
                step_pressed.add(step)
            elif name == "PointerReleased":
                if step not in step_pressed:
                    raise ValueError(f"script log step {step!r} recorded PointerReleased before PointerPressed")
                step_released.add(step)
        if name == "PointerPressed" and ptype == "Mouse":
            seen_mods.add("pointer")
        elif name.startswith("KeyDown:"):
            seen_mods.add("keyboard")
        elif name == "PointerPressed" and ptype == "Touch":
            seen_mods.add("touch")
        if name == "Click":
            clicks += 1
    for gstep in sorted(gesture_steps):
        if gstep not in step_pressed or gstep not in step_released:
            raise ValueError(f"script log step {gstep!r} missing complete press/release pair")
    missing = [m for m in require_modalities if m not in seen_mods]
    if missing:
        raise ValueError(f"script log missing required input modalities: {missing}")
    if clicks < len(require_modalities):
        raise ValueError(f"expected at least {len(require_modalities)} Click events, got {clicks}")
    if final.get("clicks") != clicks:
        raise ValueError(f"FinalState.clicks ({final.get('clicks')}) != logged Click events ({clicks})")
    if not final.get("focused") or final.get("focused") == "none":
        raise ValueError(f"FinalState.focused not set: {final}")
