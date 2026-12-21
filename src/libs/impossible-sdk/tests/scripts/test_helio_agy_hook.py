"""Tests for Heliograph Antigravity hook wiring and process-plan inbox rules."""
from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import helio_agy_hook


class HelioAgyHookTests(unittest.TestCase):
    def test_hooks_json_and_process_plan_skills(self) -> None:
        hooks = json.loads((ROOT / ".agents" / "hooks.json").read_text(encoding="utf-8"))
        self.assertIn("campaign-guard", hooks)
        self.assertIn("helio-inbox", hooks)
        hi = hooks["helio-inbox"]
        self.assertIn("SessionStart", hi)
        self.assertIn("PreInvocation", hi)
        for ev in ("SessionStart", "PreInvocation"):
            self.assertTrue(any("helio_agy_hook.py" in h.get("command", "") for h in hi[ev]))

        for agent_dir in (".agents", ".claude", ".codex"):
            skill = (ROOT / agent_dir / "skills" / "process-plan" / "SKILL.md").read_text(encoding="utf-8")
            self.assertIn("every open request or handoff addressed to `impossible/apps`", skill)
            self.assertIn("Subjects are labels, never filters.", skill)
            self.assertIn("helio done <id>", skill)
            self.assertNotIn("whose subject starts with `SDK need:`", skill)

        prompt_doc = (ROOT / "docs" / "unattended-prompt.md").read_text(encoding="utf-8")
        self.assertIn("Subjects are labels, never filters.", prompt_doc)
        self.assertNotIn("An open `SDK need:` job", prompt_doc)

    def test_hook_preserves_antigravity_identity_dedups_and_surfaces_new_warnings(self) -> None:
        with tempfile.TemporaryDirectory(prefix="helio_hook_test_") as td:
            art_dir = str(Path(td) / "art")
            calls: list[list[str]] = []
            current_stdout = [
                "=== BEGIN HELIOGRAPH MESSAGES ===\n"
                "| 1797086525122353-2c5e35  2026-12-12T14:42:05Z  impossible/main to impossible/apps  request open: First request\n"
                "=== END HELIOGRAPH MESSAGES ===\n"
            ]

            def fake_run(cmd, **kwargs):
                calls.append(list(cmd))
                self.assertEqual(cmd[1], "inbox", "must call `helio inbox`, never `helio hook claude`")
                self.assertNotIn("claude", cmd)
                return mock.Mock(returncode=0, stdout=current_stdout[0], stderr="")

            with mock.patch.object(helio_agy_hook.shutil, "which", return_value="/usr/local/bin/helio"), \
                 mock.patch.object(helio_agy_hook.subprocess, "run", side_effect=fake_run):
                # 1. SessionStart injects first message in strict Antigravity schema.
                out1 = helio_agy_hook.run_hook({
                    "conversationId": "conv-1",
                    "hookEventName": "SessionStart",
                    "cwd": str(ROOT),
                    "artifactDirectoryPath": art_dir,
                })
                self.assertIn("injectSteps", out1)
                msg1 = out1["injectSteps"][0]["systemMessage"]["systemMessage"]
                self.assertIn("1797086525122353-2c5e35", msg1)

                # 2. PreInvocation with invocationNum=0 and no new messages returns {}.
                out2 = helio_agy_hook.run_hook({
                    "conversationId": "conv-1",
                    "hookEventName": "PreInvocation",
                    "invocationNum": 0,
                    "cwd": str(ROOT),
                    "artifactDirectoryPath": art_dir,
                })
                self.assertEqual(out2, {})

                # 3. Missing, non-zero, or non-integer invocationNum skips helio completely.
                before = len(calls)
                for bad_inv in (1, "0", "1", True, None):
                    p = {
                        "conversationId": "conv-1",
                        "hookEventName": "PreInvocation",
                        "cwd": str(ROOT),
                        "artifactDirectoryPath": art_dir,
                    }
                    if bad_inv is not None:
                        p["invocationNum"] = bad_inv
                    self.assertEqual(helio_agy_hook.run_hook(p), {})
                self.assertEqual(len(calls), before)

                # 4. A new message AND a new store warning both surface on next turn; old ID stays suppressed.
                current_stdout[0] = (
                    "=== BEGIN HELIOGRAPH MESSAGES ===\n"
                    "| 1797086525122353-2c5e35  2026-12-12T14:42:05Z  impossible/main to impossible/apps  request open: First request\n"
                    "| 1797092107109368-812330  2026-12-12T16:15:07Z  impossible/main to impossible/apps  request open: Second request\n"
                    "=== END HELIOGRAPH MESSAGES ===\n"
                    "helio: 1 damaged message in store\n"
                )
                out3 = helio_agy_hook.run_hook({
                    "conversationId": "conv-1",
                    "hookEventName": "PreInvocation",
                    "invocationNum": 0,
                    "cwd": str(ROOT),
                    "artifactDirectoryPath": art_dir,
                })
                msg3 = out3["injectSteps"][0]["systemMessage"]["systemMessage"]
                self.assertNotIn("1797086525122353-2c5e35", msg3)
                self.assertIn("1797092107109368-812330", msg3)
                self.assertIn("damaged message", msg3)

                # 5. A new warning alone (with only already-seen message IDs) still surfaces.
                current_stdout[0] = (
                    "=== BEGIN HELIOGRAPH MESSAGES ===\n"
                    "| 1797086525122353-2c5e35  2026-12-12T14:42:05Z  impossible/main to impossible/apps  request open: First request\n"
                    "=== END HELIOGRAPH MESSAGES ===\n"
                    "helio: 2 held jobs waiting\n"
                )
                out4 = helio_agy_hook.run_hook({
                    "conversationId": "conv-1",
                    "hookEventName": "PreInvocation",
                    "invocationNum": 0,
                    "cwd": str(ROOT),
                    "artifactDirectoryPath": art_dir,
                })
                msg4 = out4["injectSteps"][0]["systemMessage"]["systemMessage"]
                self.assertIn("2 held jobs waiting", msg4)


if __name__ == "__main__":
    unittest.main()
