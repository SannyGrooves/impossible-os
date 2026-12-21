"""CI-only real SendInput / InjectTouchInput tests (D07 T01 S35).

Runs real input strictly on GitHub-hosted Windows runners. On every local PC
(Windows or WSL) or self-hosted runner, the live input test skips with an
explicit CI-only reason while unit tests verify the refusal guards.
"""
import os
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("IMPOSSIBLE_BUILD") or (ROOT / "build" / ("windows" if os.name == "nt" else "linux")))
sys.path.insert(0, str(ROOT / "tools"))

import private_desktop

REFUSAL_TEXT = "REFUSED: hosted GitHub Actions Windows runner required"
REQUIRED_MARKERS = (
    "PROBE_OK:",
    "OVERLAP_OK",
    "HOLE_OK",
    "CLOSE_FALLTHROUGH_OK",
    "FOCUS_SWITCH_OK",
    "TYPED_TEXT_OK",
    "SHORTCUT_OK",
    "CAPTURE_DRAG_OK",
    "WHEEL_OK",
    "HOVER_OK",
    "FULLSCREEN_CURSOR_OK",
    "CI_INPUT_ALL_OK",
)


def is_hosted_github_windows_runner(env=None, *, os_name=None):
    """Return True strictly on GitHub-hosted Windows runners, never on a local PC or self-hosted runner."""
    plat = os.name if os_name is None else os_name
    if plat != "nt":
        return False
    environ = os.environ if env is None else env
    return (
        environ.get("CI") == "true"
        and environ.get("GITHUB_ACTIONS") == "true"
        and environ.get("RUNNER_ENVIRONMENT") == "github-hosted"
    )


class CiOnlyRealInputTests(unittest.TestCase):
    def test_hosted_runner_guard_matrix(self):
        """Only os_name=='nt' with CI=true, GITHUB_ACTIONS=true, RUNNER_ENVIRONMENT=github-hosted is accepted."""
        full_ok = {"CI": "true", "GITHUB_ACTIONS": "true", "RUNNER_ENVIRONMENT": "github-hosted"}
        self.assertTrue(is_hosted_github_windows_runner(full_ok, os_name="nt"))
        self.assertFalse(is_hosted_github_windows_runner(full_ok, os_name="posix"))
        self.assertFalse(is_hosted_github_windows_runner({}, os_name="nt"))
        self.assertFalse(is_hosted_github_windows_runner({**full_ok, "CI": "false"}, os_name="nt"))
        self.assertFalse(is_hosted_github_windows_runner({**full_ok, "GITHUB_ACTIONS": ""}, os_name="nt"))
        self.assertFalse(is_hosted_github_windows_runner({**full_ok, "RUNNER_ENVIRONMENT": "self-hosted"}, os_name="nt"))
        for drop in ("CI", "GITHUB_ACTIONS", "RUNNER_ENVIRONMENT"):
            partial = {k: v for k, v in full_ok.items() if k != drop}
            self.assertFalse(is_hosted_github_windows_runner(partial, os_name="nt"), f"missing {drop} must refuse")

    def test_binary_refuses_to_run_locally_for_each_missing_or_wrong_env_var(self):
        """test-ci-input.exe exits 77 with exact refusal diagnostic before creating any window when not hosted CI."""
        exe = BUILD / "test" / "test-ci-input.exe"
        if not exe.is_file():
            self.skipTest(f"test-ci-input.exe not built in {BUILD}")
        if os.name != "nt" and not Path("/proc/version").read_text(encoding="utf-8", errors="ignore").lower().count("microsoft"):
            self.skipTest("Windows or WSL host required to run Windows test binary")

        base_env = {
            k: v for k, v in os.environ.items()
            if k not in ("CI", "GITHUB_ACTIONS", "RUNNER_ENVIRONMENT", "IMPOSSIBLE_DISPLAY", "IMPOSSIBLE_VISIBLE_DESKTOP")
        }
        negative_cases = [
            ("local_empty", {}),
            ("missing_ci", {"GITHUB_ACTIONS": "true", "RUNNER_ENVIRONMENT": "github-hosted"}),
            ("wrong_ci", {"CI": "false", "GITHUB_ACTIONS": "true", "RUNNER_ENVIRONMENT": "github-hosted"}),
            ("missing_gha", {"CI": "true", "RUNNER_ENVIRONMENT": "github-hosted"}),
            ("wrong_gha", {"CI": "true", "GITHUB_ACTIONS": "0", "RUNNER_ENVIRONMENT": "github-hosted"}),
            ("missing_runner_env", {"CI": "true", "GITHUB_ACTIONS": "true"}),
            ("self_hosted", {"CI": "true", "GITHUB_ACTIONS": "true", "RUNNER_ENVIRONMENT": "self-hosted"}),
        ]
        for label, extra in negative_cases:
            env = {**base_env, **extra}
            if os.name != "nt":
                # /w forwards WSL -> Windows environment variables into test-ci-input.exe.
                existing_wslenv = env.get("WSLENV", "")
                fwd = "CI/w:GITHUB_ACTIONS/w:RUNNER_ENVIRONMENT/w"
                env["WSLENV"] = f"{existing_wslenv}:{fwd}" if existing_wslenv else fwd
            cp = private_desktop.run(
                [str(exe)],
                env=env,
                capture_output=True,
                text=True,
                timeout=30,
                force_private=True,
            )
            self.assertEqual(cp.returncode, 77, f"{label}: expected exit 77, got {cp.returncode}: {cp.stdout}{cp.stderr}")
            self.assertEqual(cp.stdout.strip(), REFUSAL_TEXT, f"{label}: unexpected refusal output {cp.stdout!r}")

    def test_ci_only_real_keyboard_and_mouse_input(self):
        """Runs real OpenInputDesktop + SendInput + optional InjectTouchInput suite strictly on GitHub-hosted Windows CI."""
        if not is_hosted_github_windows_runner():
            self.skipTest("CI-only real SendInput test: runs strictly on GitHub-hosted Windows runners, never on a local PC")
        exe = BUILD / "test" / "test-ci-input.exe"
        self.assertTrue(exe.is_file(), f"missing compiled CI input fixture: {exe}")
        # Observe restoration from a fresh process before it creates a window or moves the mouse.
        for arg, code in (("--cursor-abort", 91), ("--cursor-restored", 0)):
            probe = private_desktop.run([str(exe), arg], capture_output=True, text=True, timeout=20)
            self.assertEqual(probe.returncode, code, f"{arg}: {probe.stdout} {probe.stderr}")
        cp = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=60)
        if cp.stdout:
            sys.stdout.write(cp.stdout)
            sys.stdout.flush()
        self.assertEqual(
            cp.returncode,
            0,
            f"hosted CI real input suite failed (rc={cp.returncode}):\nSTDOUT:\n{cp.stdout}\nSTDERR:\n{cp.stderr}",
        )
        for marker in REQUIRED_MARKERS:
            self.assertIn(marker, cp.stdout, f"hosted CI real input suite missing required marker {marker!r}")
        self.assertTrue(
            "TOUCH_OK" in cp.stdout or "TOUCH_UNSUPPORTED:" in cp.stdout,
            f"hosted CI real input suite missing touch probe result:\n{cp.stdout}",
        )


if __name__ == "__main__":
    unittest.main()
