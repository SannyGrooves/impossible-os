#!/usr/bin/env python3
"""Run Impossible UI drawing benchmarks, report cycles per pixel, and enforce tests/budgets.json."""
import argparse
import json
import math
import os
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXPECTED_SCENES = ("fill", "rounded", "shadow", "layers", "buttons_100")


def find_bench_exe(explicit: str | None) -> Path:
    if explicit:
        p = Path(explicit)
        if p.is_file():
            return p
        raise SystemExit(f"bench executable not found: {p}")
    env_build = os.environ.get("IMPOSSIBLE_BUILD")
    if env_build:
        p = Path(env_build) / "test" / "bench.exe"
        if p.is_file():
            return p
        raise SystemExit(f"bench executable not found in IMPOSSIBLE_BUILD: {p}")
    host_default = "build/windows/test/bench.exe" if os.name == "nt" else "build/linux/test/bench.exe"
    host_other = "build/linux/test/bench.exe" if os.name == "nt" else "build/windows/test/bench.exe"
    for rel in (host_default, host_other, "build/test/bench.exe"):
        p = ROOT / rel
        if p.is_file():
            return p
    raise SystemExit("bench.exe not found; build target 'bench' first")


EXPECTED_TRIALS = 21
# Explicit outlier tolerance: at most 4 of 21 trials may deviate by more than 5% from the median
# (so at least 17 of 21 trials, >80%, must lie within 5% of the median, and half-to-half drift <= 5%).
MAX_OUTLIER_TRIALS = 4


def run_bench(exe: Path, extra_args: list[str], scenes: tuple[str, ...] = EXPECTED_SCENES) -> dict[str, list[float]]:
    tools_dir = str(ROOT / "tools")
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    import private_desktop
    res = private_desktop.run([str(exe), *extra_args], capture_output=True, text=True, timeout=180)
    if res.returncode != 0:
        raise SystemExit(f"bench failed (rc={res.returncode}):\n{res.stdout}\n{res.stderr}")
    samples: dict[str, dict[int, float]] = {s: {} for s in scenes}
    for line in res.stdout.splitlines():
        parts = line.split()
        if len(parts) == 6 and parts[0] == "SCENE":
            name = parts[1]
            if name not in samples:
                continue
            trial = int(parts[2])
            cycles = int(parts[3])
            pixels = int(parts[4])
            if trial < 0 or trial >= EXPECTED_TRIALS or trial in samples[name]:
                raise SystemExit(f"invalid or duplicate trial id in bench measurement: {line}")
            if pixels <= 0 or cycles <= 0:
                raise SystemExit(f"invalid bench measurement: {line}")
            cpp = cycles / pixels
            if not math.isfinite(cpp) or cpp <= 0.0:
                raise SystemExit(f"non-finite bench measurement: {line}")
            samples[name][trial] = cpp
    out: dict[str, list[float]] = {}
    for name in scenes:
        if len(samples[name]) != EXPECTED_TRIALS:
            raise SystemExit(f"incomplete bench readings for scene {name!r} (got {len(samples[name])}, want {EXPECTED_TRIALS})")
        out[name] = [samples[name][i] for i in range(EXPECTED_TRIALS)]
    return out


def _scene_stats(raw: list[float]) -> tuple[float, float]:
    # Full 21-trial median for budget enforcement (so a few fast trials can never mask
    # sustained over-budget runs), plus an explicit outlier-count rule: at most
    # MAX_OUTLIER_TRIALS (4 of 21) trials may lie outside 5% of the median (checking
    # the 17th smallest relative deviation devs[16]), alongside half-to-half median drift.
    med = statistics.median(raw)
    half = len(raw) // 2
    h1 = statistics.median(raw[:half])
    h2 = statistics.median(raw[-half:])
    drift_pct = (abs(h1 - h2) / med) * 100.0 if med > 0 else 100.0
    devs = sorted((abs(x - med) / med) * 100.0 for x in raw) if med > 0 else [100.0] * len(raw)
    bound_idx = max(0, len(devs) - 1 - MAX_OUTLIER_TRIALS)
    outlier_bound_pct = devs[bound_idx]
    return med, max(drift_pct, outlier_bound_pct)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--exe", help="Path to bench.exe")
    ap.add_argument("--budgets", default=str(ROOT / "tests" / "budgets.json"), help="Path to budgets.json")
    ap.add_argument("--check", action="store_true", help="Fail if any scene exceeds its cycles/pixel budget")
    ap.add_argument("--check-stability", action="store_true", help="Fail if half-to-half drift or the 5th-largest trial deviation from median exceeds 5 percent")
    ap.add_argument("--no-simd", action="store_true", help="Run scalar fast path without SIMD")
    ap.add_argument("--plain", action="store_true", help="Run plain per-pixel reference loop")
    ap.add_argument("--plant-slow", choices=EXPECTED_SCENES, help="Plant extra work inside one measured scene")
    args = ap.parse_args()

    exe = find_bench_exe(args.exe)
    extra = []
    if args.no_simd:
        extra.append("--no-simd")
    if args.plain:
        extra.append("--plain")
    if args.plant_slow:
        extra.extend(["--plant-slow", args.plant_slow])

    budgets = None
    if args.check:
        bpath = Path(args.budgets)
        if not bpath.is_file():
            raise SystemExit(f"missing budgets file: {bpath}")
        try:
            doc = json.loads(bpath.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise SystemExit(f"failed to read budgets file {bpath}: {exc}")
        if not isinstance(doc, dict) or not isinstance(doc.get("scenes"), dict):
            raise SystemExit(f"invalid budgets format in {bpath}: expected top-level object with 'scenes' object")
        budgets = doc["scenes"]
        for name in EXPECTED_SCENES:
            val = budgets.get(name)
            if not isinstance(val, (int, float)) or not math.isfinite(val) or val <= 0:
                raise SystemExit(f"invalid or missing budget for scene {name!r} in {bpath}")

    samples = run_bench(exe, extra)
    if args.check or args.check_stability:
        for name in EXPECTED_SCENES:
            med, spread_pct = _scene_stats(samples[name])
            over_budget = budgets is not None and med > float(budgets[name])
            if not over_budget and spread_pct > 5.0 + 1e-9:
                # Re-measure only a scene perturbed by a transient OS burst, without discarding
                # already-clean scenes or retrying genuine budget failures.
                for _delay in (0.25, 0.5, 1.0, 1.5, 2.0, 2.5):
                    time.sleep(_delay)
                    retry_samples = run_bench(exe, [*extra, "--scene", name], scenes=(name,))
                    samples[name] = retry_samples[name]
                    med, spread_pct = _scene_stats(samples[name])
                    if spread_pct <= 5.0 + 1e-9 or (budgets is not None and med > float(budgets[name])):
                        break

    lines = []
    budget_failures = []
    stability_failures = []
    for name in EXPECTED_SCENES:
        med, spread_pct = _scene_stats(samples[name])
        line = f"{name:12s}  {med:8.3f} cyc/px  (spread {spread_pct:4.2f}%)"
        if budgets is not None:
            lim = float(budgets[name])
            status = "OK" if med <= lim else "OVER"
            line += f"  budget {lim:8.3f}  [{status}]"
            if med > lim:
                budget_failures.append(f"{name}: {med:.3f} cyc/px > budget {lim:.3f}")
        if (args.check or args.check_stability) and spread_pct > 5.0 + 1e-9:
            stability_failures.append(f"{name}: unstable spread {spread_pct:.2f}% > 5.00%")
        lines.append(line)

    for ln in lines:
        print(ln)
    failures = budget_failures + stability_failures
    if failures:
        for f in failures:
            print(f"FAIL: {f}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
