"""One live pass: every default case captured and held against tests/reference, then the live tests; a skipped test fails it.
The `live` job of .github/workflows/build.yml runs it on every push and is the proof. tools/winvm/live.py runs the same pass
in the test machine, to reproduce a red job. Pixels are held only within a limit: neither draws with a graphics card or the
store's accent. Layout, automation and script logs are held exactly."""
import json
from itertools import zip_longest
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
try:
    import winreg
except ImportError:  # WSL unit tests import differences() without Windows
    winreg = None

ROOT = Path(__file__).resolve().parents[1]
PIXEL_LIMIT = 40  # a channel's difference; the worst measured on 2026-11-24 was 35, a corner probe
EXACT = ("width", "height", "layout", "automation", "script_log", "scale_mode", "rendered_text", "storyboard_awaited")


def register_fonts(folder):
    """The live tests need one permitted font Windows knows of."""
    fonts = Path(os.environ["LOCALAPPDATA"]) / "Microsoft/Windows/Fonts"
    fonts.mkdir(parents=True, exist_ok=True)
    for source in folder.iterdir():
        target = fonts / source.name
        shutil.copy2(source, target)
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"SOFTWARE\Microsoft\Windows NT\CurrentVersion\Fonts") as key:
            winreg.SetValueEx(key, f"{source.stem} (TrueType)", 0, winreg.REG_SZ, str(target))


def _non_bg_bbox(buf, width, height):
    """Bounding box (min_x, min_y, max_x, max_y) of pixels differing from top-left background by > 8, or None if blank."""
    if not buf or width <= 0 or height <= 0:
        return None
    bg = (buf[0], buf[1], buf[2])
    min_x, min_y, max_x, max_y = width, height, -1, -1
    for y in range(height):
        row = y * width * 4
        for x in range(width):
            off = row + x * 4
            if max(abs(buf[off] - bg[0]), abs(buf[off + 1] - bg[1]), abs(buf[off + 2] - bg[2])) > 8:
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y
    return None if max_x < 0 else (min_x, min_y, max_x, max_y)


def _script_detail(old, new):
    """Identify the first differing event without printing recorded control content."""
    def changed(a, b):
        return sorted(k for k in a.keys() | b.keys() if k not in a or k not in b or a[k] != b[k])

    def describe(event):
        if event is None:
            return "end"
        return " ".join(str(event.get(key, "")) for key in ("Step", "Event", "PointerType")).rstrip()

    if not isinstance(old, dict) or not isinstance(new, dict):
        return ""
    for index, (want, got) in enumerate(zip_longest(old.get("Events", []), new.get("Events", []))):
        if want != got:
            fields = changed(want, got) if want and got else []
            detail = f" at Events[{index}] (expected {describe(want)}, got {describe(got)})"
            return detail + (" changed " + ", ".join(fields) if fields else "")
    return " in " + ", ".join(changed(old, new))


def differences(fresh_dir, store):
    fresh = {c["id"]: c for c in json.loads((fresh_dir / "cases.json").read_text(encoding="utf-8"))["cases"]}
    stored = {c["id"]: c for c in json.loads((store / "cases.json").read_text(encoding="utf-8"))["cases"]}
    found = [f"{i}: not captured" for i in stored if i not in fresh]
    found += [f"{i}: not in store" for i in fresh if i not in stored]
    for i, old in stored.items():
        if i not in fresh:
            continue
        new = fresh[i]
        for key in EXACT:
            if new.get(key) != old.get(key):
                detail = _script_detail(old.get(key), new.get(key)) if key == "script_log" else ""
                found.append(f"{i}: {key} differs{detail}")
        if "file" not in old:
            continue
        name = old["file"] if old["file"].endswith(".z") else old["file"] + ".z"
        want = zlib.decompress((store / name).read_bytes())
        got = (fresh_dir / new["file"]).read_bytes()
        if len(want) != len(got):
            found.append(f"{i}: frame byte size differs ({len(got)} vs {len(want)})")
            continue
        if old.get("control") == "accent" or old.get("case_group") == "accent":
            w, h = int(old["width"]), int(old["height"])
            worst_alpha = max((abs(want[k] - got[k]) for k in range(3, len(want), 4)), default=0)
            if worst_alpha > PIXEL_LIMIT:
                found.append(f"{i}: accent alpha differs by {worst_alpha}")
                continue
            want_box = _non_bg_bbox(want, w, h)
            got_box = _non_bg_bbox(got, w, h)
            if want_box is not None and got_box is None:
                found.append(f"{i}: accent frame is blank (expected silhouette {want_box})")
            elif want_box is not None and got_box is not None:
                if max(abs(a - b) for a, b in zip(want_box, got_box)) > 2:
                    found.append(f"{i}: accent silhouette differs ({got_box} vs {want_box})")
            continue
        worst = max((abs(a - b) for a, b in zip(want, got)), default=0)
        if worst > PIXEL_LIMIT:
            found.append(f"{i}: pixels differ by {worst}")
    return found


def main():
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    if hasattr(sys.stderr, "reconfigure"):
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    sys.path[:0] = [str(ROOT / "tests"), str(ROOT / "reference"), str(ROOT / "tools/winui")]
    import run
    here = ROOT.parent
    packed = here / "exe" / "Reference.exe"
    if packed.is_file():  # the test machine: tools/winvm/live.py brought the program and a font
        os.environ["IMPOSSIBLE_DISPLAY"] = "vm"
        register_fonts(here / "fonts")
        return live_pass(run, packed)
    if not os.environ.get("IMPOSSIBLE_DISPLAY"):
        print("a live pass takes the mouse and keyboard: the live job of build.yml runs it, or tools/winvm/live.py")
        return 1
    with tempfile.TemporaryDirectory(dir=run.host_temp_root(), prefix="impossible-live-ref-") as folder:
        return live_pass(run, run.build_reference(folder))


def live_pass(run, exe):
    os.environ["IMPOSSIBLE_REFERENCE_EXE"] = str(exe)  # the live tests use this program too
    out = Path(tempfile.gettempdir()) / "impossible-live-frames"
    shutil.rmtree(out, ignore_errors=True)
    run.run_reference(exe, out)
    found = differences(out, ROOT / "tests/reference")
    for line in found:
        print(f"capture: {line}")
    print(f"capture: {len(found)} differences")
    import test_live
    s_live = unittest.defaultTestLoader.loadTestsFromModule(test_live)
    tests = unittest.TestSuite([s_live])
    if (os.name == "nt" and os.environ.get("CI") == "true" and
            os.environ.get("GITHUB_ACTIONS") == "true" and
            os.environ.get("RUNNER_ENVIRONMENT") == "github-hosted"):
        import test_ci_input
        s_ci = unittest.defaultTestLoader.loadTestsFromModule(test_ci_input)
        if s_ci is not s_live:
            tests.addTest(s_ci)
    result = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(tests)
    ran = result.testsRun > 0 and not result.skipped
    return 0 if not found and ran and result.wasSuccessful() else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as error:
        print(error, error.stderr)
        sys.exit(1)
