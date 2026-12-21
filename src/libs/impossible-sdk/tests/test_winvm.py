"""The live pass: CI's live job is its proof, and tools/winvm/live.py runs it in the test machine on request."""
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/winvm"))
import live

SETTINGS = {"name": "machine", "path": "D:\\machine", "avoid": ["other"]}


class LivePass(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name) / "repo"
        (self.root / "reference").mkdir(parents=True)
        (self.root / "tests").mkdir()
        (self.root / "reference/App.xaml.cs").write_text("one")
        (self.root / "tests/test_live.py").write_text("one")
        (self.root / "other.txt").write_text("one")
        subprocess.run(["git", "init", "-q", str(self.root)], check=True, timeout=60)
        self.work = Path(folder.name) / "work"
        self.work.mkdir()
        patch = mock.patch.object(live, "there", str)
        patch.start()
        self.addCleanup(patch.stop)
        self.commands = []

    def machine(self, code, result):
        def run(command, out):
            self.commands.append(command)
            out.mkdir()
            return code, result
        return run

    def attempt(self, code, result, floor=live.FLOOR_MB):
        return live.attempt(self.root, SETTINGS, floor, machine=self.machine(code, result), now=lambda: 1000.0,
                            packer=lambda root: self.work)

    def test_the_live_job_is_the_proof_and_a_failure_in_it_is_red(self):
        workflow = (ROOT / ".github/workflows/build.yml").read_text(encoding="utf-8")
        job = workflow[workflow.index("\n  live:\n"):]
        self.assertIn("run: python reference/live_job.py\n", job)
        self.assertNotIn("continue-on-error", job)

    def test_a_pass_outside_the_test_machine_is_refused_unless_asked_for(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import live_job
        env = {k: v for k, v in os.environ.items() if k not in ("IMPOSSIBLE_DISPLAY", "IMPOSSIBLE_REFERENCE_EXE")}
        with mock.patch.dict(os.environ, env, clear=True), mock.patch.object(live_job, "live_pass") as started:
            self.assertEqual(live_job.main(), 1)
        started.assert_not_called()

    def test_a_skipped_live_test_fails_the_pass(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import live_job

        class Passes(unittest.TestCase):
            def test_it(self):
                pass

        class Skips(unittest.TestCase):
            @unittest.skip("not here")
            def test_it(self):
                pass
        with mock.patch.object(live_job, "differences", return_value=[]), \
                mock.patch.dict(os.environ, {"CI": "true", "GITHUB_ACTIONS": "true", "RUNNER_ENVIRONMENT": "github-hosted"}), \
                mock.patch.dict(sys.modules, {"test_live": mock.Mock(), "test_ci_input": mock.Mock()}), \
                mock.patch("sys.stdout"):
            for case, want in ((Passes, 0), (Skips, 1)):
                suite = unittest.TestSuite([case("test_it")])
                with mock.patch.object(unittest.defaultTestLoader, "loadTestsFromModule", return_value=suite):
                    self.assertEqual(live_job.live_pass(mock.Mock(), "Reference.exe"), want)

    def test_not_now_is_neither_passed_nor_failed(self):
        for code, result in ((75, {}), (75, {"outcome": "not-now", "reason": "other is Running"}), (4, {})):
            self.assertEqual(self.attempt(code, result), 75)
        self.assertEqual(live.attempt(self.root, {}, machine=None, packer=None), 75)

    def test_nothing_but_a_run_that_exits_0_is_a_pass(self):
        for code, result in ((0, {}), (3, {}), (1, {"outcome": "ran", "exit": 1}), (0, {"outcome": "ran"}),
                             (75, {"outcome": "ran", "exit": 75}), (4, {"outcome": "ran", "exit": 4}), (0, {"outcome": "ran", "exit": 1})):
            self.assertEqual(self.attempt(code, result), 1, (code, result))
        self.assertEqual(self.attempt(0, {"outcome": "ran", "exit": 0}), 0)

    def test_the_memory_target_holds_for_the_first_30_minutes_of_a_wait(self):
        self.assertEqual([live.floor_mb(t) for t in (0, 1799, 1800)], [5120, 5120, 0])
        with mock.patch.object(live.shutil, "which", return_value="bosun"):
            self.attempt(75, {}, floor=0)
        command = self.commands[-1]
        self.assertEqual(command[command.index("--min-avail-mb") + 1], "0")

    def test_the_packed_program_is_rebuilt_only_when_the_reference_changes(self):
        before = live.reference_digest(self.root, live.files(self.root))
        (self.root / "other.txt").write_text("two")
        self.assertEqual(live.reference_digest(self.root, live.files(self.root)), before)
        for name in ("selawk.ttf", "selawksb.ttf"):
            font = self.root / "fonts" / name
            font.parent.mkdir(exist_ok=True)
            font.write_bytes(b"font")
            self.assertNotEqual(live.reference_digest(self.root, live.files(self.root)), before)
            before = live.reference_digest(self.root, live.files(self.root))
        icon = self.root / "icons/regular/Search.svg"
        icon.parent.mkdir(parents=True)
        icon.write_text("icon")
        sources = self.work / "source"
        live.copy_reference_sources(self.root, sources, live.files(self.root))
        self.assertEqual((sources / "icons/regular/Search.svg").read_text(), "icon")
        self.assertTrue((sources / "reference/App.xaml.cs").is_file())
        self.assertFalse((sources / "other.txt").exists())
        self.assertNotEqual(live.reference_digest(self.root, live.files(self.root)), before)
        before = live.reference_digest(self.root, live.files(self.root))
        (self.root / "reference/App.xaml.cs").write_text("two")
        self.assertNotEqual(live.reference_digest(self.root, live.files(self.root)), before)

    def test_the_turn_is_taken_in_bosun_where_it_is_and_directly_where_it_is_not(self):
        with mock.patch.object(live.shutil, "which", return_value="bosun"):
            self.attempt(75, {})
        with mock.patch.object(live.shutil, "which", return_value=None):
            self.attempt(75, {})
        queued, direct = self.commands
        self.assertEqual(queued[:6], ["bosun", "run", "--ns", "Bosun.VM", "--slots", "1"])
        self.assertIn("--or-skip", queued)
        self.assertEqual(direct[0], "powershell.exe")
        for command in self.commands:
            self.assertEqual(command[command.index("-Avoid") + 1], "other")
        self.assertLess(live.HARD_SECONDS, 300)
        self.assertLess(live.TURN_SECONDS, 360)

    def test_a_new_run_never_reads_an_old_result(self):
        def silent(command, out):
            return live.run_machine([sys.executable, "-c", "pass"], out)
        code = live.attempt(self.root, SETTINGS, machine=silent, packer=lambda root: self.work)
        self.assertEqual(code, 1)

    @unittest.skipUnless(live.fcntl, "a pass runs from WSL")
    def test_one_attempt_of_a_checkout_at_a_time(self):
        with live.alone(self.root) as first, live.alone(self.root) as second:
            self.assertTrue(first)
            self.assertFalse(second)
        with live.alone(self.root) as again:
            self.assertTrue(again)

    def test_live_job_reports_first_changed_script_event_without_dropping_it(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import live_job
        with tempfile.TemporaryDirectory() as tmp:
            event = {"Step": "0:pointer_click", "Event": "PointerEntered", "PointerType": "Mouse"}
            for name, events in (("fresh", [event, event]), ("store", [event])):
                (Path(tmp) / name).mkdir()
                case = {"id": "a", "script_log": {"Events": events}}
                (Path(tmp) / name / "cases.json").write_text(json.dumps({"cases": [case]}), encoding="utf-8")
            self.assertEqual(live_job.differences(Path(tmp) / "fresh", Path(tmp) / "store"),
                             ["a: script_log differs at Events[1] (expected end, got 0:pointer_click PointerEntered Mouse)"])

            case["script_log"] = {"Events": [event], "CaptionTrace": [], "SearchDrag": None}
            (Path(tmp) / "fresh/cases.json").write_text(json.dumps({"cases": [case]}), encoding="utf-8")
            self.assertEqual(live_job.differences(Path(tmp) / "fresh", Path(tmp) / "store"),
                             ["a: script_log differs in CaptionTrace, SearchDrag"])

    def test_live_job_differences_catches_a_capture_that_stopped_waiting_for_its_transition(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import live_job
        with tempfile.TemporaryDirectory() as tmp:
            for name, awaited in (("fresh", False), ("store", True)):
                (Path(tmp) / name).mkdir()
                case = {"id": "a", "control": "Button", "storyboard_awaited": awaited}
                (Path(tmp) / name / "cases.json").write_text(json.dumps({"cases": [case]}), encoding="utf-8")
            self.assertEqual(live_job.differences(Path(tmp) / "fresh", Path(tmp) / "store"), ["a: storyboard_awaited differs"])

    def test_live_job_differences_catches_extra_captured_case(self):
        sys.path.insert(0, str(ROOT / "reference"))
        import live_job, zlib
        with tempfile.TemporaryDirectory() as tmp:
            fresh = Path(tmp) / "fresh"
            store = Path(tmp) / "store"
            fresh.mkdir()
            store.mkdir()
            (store / "cases.json").write_text(json.dumps({"cases": []}), encoding="utf-8")
            (fresh / "cases.json").write_text(json.dumps({"cases": [{"id": "new-unstored-case"}]}), encoding="utf-8")
            found = live_job.differences(fresh, store)
            self.assertIn("new-unstored-case: not in store", found)

            # Accent frames: accept different guest accent color in the same silhouette, reject a blank frame.
            w, h = 8, 6
            bg = bytes([32, 32, 32, 255])
            def make_box(color):
                buf = bytearray(bg * (w * h))
                for y in range(1, 5):
                    for x in range(2, 6):
                        buf[(y * w + x) * 4 : (y * w + x) * 4 + 4] = color
                return bytes(buf)
            want_px = make_box(bytes([200, 100, 50, 255]))
            alt_color_px = make_box(bytes([50, 120, 220, 255]))
            blank_px = bg * (w * h)
            case = {"id": "accent-Normal-Dark", "control": "accent", "width": w, "height": h, "file": "acc.bgra"}
            (store / "cases.json").write_text(json.dumps({"cases": [case]}), encoding="utf-8")
            (store / "acc.bgra.z").write_bytes(zlib.compress(want_px))
            (fresh / "cases.json").write_text(json.dumps({"cases": [case]}), encoding="utf-8")
            (fresh / "acc.bgra").write_bytes(alt_color_px)
            self.assertEqual(live_job.differences(fresh, store), [])
            (fresh / "acc.bgra").write_bytes(blank_px)
            blank_found = live_job.differences(fresh, store)
            self.assertTrue(any("accent frame is blank" in m for m in blank_found), blank_found)
            # Zero-alpha accent frame must be rejected.
            zero_alpha = bytearray(want_px)
            for k in range(3, len(zero_alpha), 4):
                zero_alpha[k] = 0
            (fresh / "acc.bgra").write_bytes(bytes(zero_alpha))
            alpha_found = live_job.differences(fresh, store)
            self.assertTrue(any("accent alpha differs" in m for m in alpha_found), alpha_found)
            # An ordinary control whose ID starts with "accent-" must NOT receive the accent exception.
            non_accent = {"id": "accent-label", "control": "Button", "case_group": "button", "width": w, "height": h, "file": "acc.bgra"}
            (store / "cases.json").write_text(json.dumps({"cases": [non_accent]}), encoding="utf-8")
            (fresh / "cases.json").write_text(json.dumps({"cases": [non_accent]}), encoding="utf-8")
            (fresh / "acc.bgra").write_bytes(alt_color_px)
            non_acc_found = live_job.differences(fresh, store)
            self.assertTrue(any("pixels differ" in m for m in non_acc_found), non_acc_found)

    @unittest.skipUnless(os.name != "nt", "POSIX process-group teardown test")
    def test_timeout_kills_whole_process_tree(self):
        with tempfile.TemporaryDirectory() as tmp:
            pid_file = Path(tmp) / "child.pid"
            script = (
                "import subprocess, sys, time; "
                "p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)']); "
                f"open({str(pid_file)!r}, 'w').write(str(p.pid)); "
                "time.sleep(60)"
            )
            with self.assertRaises(subprocess.TimeoutExpired):
                live._run_with_tree_kill([sys.executable, "-c", script], cwd=tmp, timeout=1.0, check=True)
            if pid_file.is_file():
                child_pid = int(pid_file.read_text().strip())
                deadline = time.monotonic() + 2.0
                gone = False
                while time.monotonic() < deadline:
                    stat_path = Path(f"/proc/{child_pid}/stat")
                    if stat_path.parent.is_dir():
                        try:
                            stat = stat_path.read_text(encoding="utf-8")
                            rparen = stat.rfind(")")
                            if rparen != -1 and stat[rparen + 2 : rparen + 3] == "Z":
                                gone = True
                                break
                        except (FileNotFoundError, ProcessLookupError):
                            # The child can exit between opening and reading /proc/PID/stat.
                            gone = True
                            break
                    try:
                        os.kill(child_pid, 0)
                    except ProcessLookupError:
                        gone = True
                        break
                    time.sleep(0.02)
                self.assertTrue(gone, f"grandchild pid {child_pid} still alive after process-group kill")

    def test_pack_carries_every_binary_the_live_tests_ask_for(self):
        """A live test that asks for a binary the pack leaves out fails on the machine (2026-12-09: test-text.exe and
        test-input-focus.exe were missing), so the pack list is read from tests/test_live.py, not kept by hand."""
        root = Path(__file__).resolve().parents[1]
        wanted = live.live_test_binaries(root)
        for name in ("control-shots.exe", "test-controls.exe", "test-panels.exe", "test-resources.exe", "test-text.exe",
                     "test-input-focus.exe", "test-window-input.exe"):
            self.assertIn(name, wanted)
        self.assertIn("gallery.exe", live.live_sample_binaries(root))
        with tempfile.TemporaryDirectory() as td:
            (Path(td) / "tests").mkdir()
            (Path(td) / "tests" / "test_live.py").write_text(
                'a = _test_binary("brand-new.exe")\nb = _test_binary( "other-one.exe", root=x)\n', encoding="utf-8")
            self.assertEqual(live.live_test_binaries(td), ["brand-new.exe", "other-one.exe"])


if __name__ == "__main__":
    unittest.main()
