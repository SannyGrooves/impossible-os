"""Push proof for work records and the Build that covers their code."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import build_scope


class BuildScope(unittest.TestCase):
    def test_every_push_has_a_build_and_only_records_reuse_proof(self):
        build = (ROOT / ".github/workflows/build.yml").read_text(encoding="utf-8")
        self.assertNotIn("paths-ignore", build)
        self.assertIn("  push:\n    branches: [main]\n  pull_request:", build)
        self.assertIn("actions: read", build)
        self.assertIn("python3 scripts/build_scope.py", build)
        for job in ("build", "live"):
            self.assertIn(f"  {job}:\n    needs: scope\n    if: needs.scope.outputs.full != 'false'", build)

    def test_requires_green_full_build_on_the_exact_code(self):
        code = "a"*40
        tip = "b"*40
        run = dict(head_sha=code, head_branch="main", event="push", status="completed",
                   conclusion="success", id=10, html_url="https://example.invalid/10")
        jobs = [dict(name="live", conclusion="success")]
        for os_name, count in (("windows-latest", 4), ("ubuntu-latest", 2)):
            jobs.extend(dict(name=f"build ({os_name}, cache, {i+1}/{count})", conclusion="success")
                        for i in range(count))
        def prove(runs, checks=jobs):
            def api(path):
                if path.endswith("/jobs"):
                    return {"jobs": checks}
                return {"workflow_runs": runs.get(path.split("head_sha=")[-1], [])}
            return build_scope.proof([code, tip], api)
        self.assertEqual(prove({code: [run]}), run)
        equivalent = dict(run, head_sha=tip)
        self.assertEqual(prove({tip: [equivalent]}), equivalent)
        for change in (dict(conclusion="failure"), dict(status="queued"), dict(event="pull_request"),
                       dict(head_sha=tip), dict(head_branch="other"), dict(conclusion="cancelled")):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                prove({code: [dict(run, **change)], tip: [equivalent]})
        with self.assertRaises(RuntimeError):
            prove({})
        for checks in (jobs[1:], jobs[:-1], [dict(jobs[0], conclusion="skipped"), *jobs[1:]]):
            with self.assertRaises(RuntimeError):
                prove({code: [run]}, checks)

    def test_site_checks_work_records_before_publication(self):
        site = (ROOT / ".github/workflows/pages.yml").read_text(encoding="utf-8")
        self.assertNotIn("paths-ignore", site)
        self.assertIn("needs: [audit, work-list]", site)
        before_deploy = site.split("  deploy:", 1)[0]
        for check in ("scripts/todo-graph.py validate --all", "scripts/todo-graph.py plan --check",
                      "tools/inventory.py --check", "tools/check_roadmap.py", "tools/check_control.py --todo-refs",
                      "tests.test_windows_host.Plan", "tests.test_ui.GuideDocs.test_guide_documents_verified_limits"):
            self.assertIn(check, before_deploy)

    def test_site_rejects_missing_control_sections_without_winui(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "docs").mkdir()
            (root / "todo").mkdir()
            (root / "docs/winui-coverage.json").write_text(json.dumps({
                "controls_dev": {"sample": {"section": "D01 T01 §1"}},
                "generic_xaml_templates": {"sample": {"section": "D01 T01 §2"}},
            }), encoding="utf-8")
            result = subprocess.run([sys.executable, str(ROOT / "tools/check_control.py"), "--todo-refs",
                                     "--root", directory], text=True, capture_output=True)
            self.assertEqual(result.returncode, 1)
            for source in ("PHASE1_DEFERRED_OBLIGATIONS", "controls_dev:sample", "generic_xaml_templates:sample"):
                self.assertIn(source, result.stderr)

    def test_record_chain_uses_last_code_change_including_merge(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}

            def git(*args):
                return subprocess.check_output(["git", "-c", "user.name=T", "-c", "user.email=t@example.invalid",
                                                "-c", "core.hooksPath=", *args], cwd=root, env=env, text=True).strip()

            def commit(path):
                file = root / path
                file.parent.mkdir(exist_ok=True, parents=True)
                file.write_text(path, encoding="utf-8")
                git("add", path)
                git("commit", "-qm", path)
                return git("rev-parse", "HEAD")

            def proof():
                args = ["log", "-1", "--first-parent", "--format=%H", "HEAD", "--", ".",
                        ":(exclude)todo/**", ":(exclude)docs/reviews/**"]
                brief = (ROOT / "docs/codex-runner-prompt.md").read_text(encoding="utf-8")
                self.assertIn("git " + " ".join(args[:-2]) + " ':(exclude)todo/**' ':(exclude)docs/reviews/**'", brief)
                return git(*args)

            git("init", "-q", "-b", "main")
            first = commit("src/clock.c")
            record = commit("todo/plan.json")
            nxt = commit("docs/reviews/a.md")
            self.assertEqual(build_scope.candidates("push", record, git), [first, record])
            self.assertFalse(build_scope.candidates("pull_request", record, git))
            self.assertFalse(build_scope.candidates("push", "0"*40, git))
            for path in ("docs/reviews-old/a.md", "todo.md", "README.md", ".github/workflows/build.yml"):
                before = git("rev-parse", "HEAD")
                commit(path)
                commit("todo/" + before)
                self.assertFalse(build_scope.candidates("push", before, git))
            before = git("rev-parse", "HEAD")
            git("mv", "README.md", "todo/moved")
            git("commit", "-qm", "move into records")
            self.assertFalse(build_scope.candidates("push", before, git))
            first = git("rev-parse", "HEAD")
            commit("docs/reviews/second.md")
            self.assertEqual(proof(), first)
            git("switch", "-qc", "pending")
            commit("tests/test_clock.py")
            git("switch", "-q", "main")
            commit("todo/other.md")
            git("merge", "--no-ff", "-qm", "merge", "pending")
            merged = git("rev-parse", "HEAD")
            commit("docs/reviews/b.json")
            self.assertEqual(proof(), merged)
            self.assertFalse(build_scope.candidates("push", nxt, git))
            self.assertEqual(build_scope.candidates("push", merged, git), [merged])
