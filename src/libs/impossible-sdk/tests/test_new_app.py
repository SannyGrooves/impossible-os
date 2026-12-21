"""A refused start leaves nothing behind, so it can be repeated."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools/new_app.py"
sys.path.insert(0, str(ROOT / "tools"))
import tiers as tiers_mod


class Refused(unittest.TestCase):
    def test_nothing_is_created(self):
        invalid_tier = str(max(tiers_mod.tier_numbers()) + 1)
        with tempfile.TemporaryDirectory() as folder:
            licence = Path(folder, "LICENSE")
            licence.write_text("text")
            given = ["--license", str(licence)]
            for extra, reason in ((given + ["--kits", folder, "--goal", "A goal."], "not a Conclave-SDK checkout"),
                                  (given + ["--kits", folder], "go together"), (given + ["--goal", "A goal."], "go together"),
                                  (["--license", str(licence) + "x"], "is not a file"), (given + ["--tier", invalid_tier], "the tier is one of")):
                done = subprocess.run([sys.executable, str(TOOL), str(Path(folder, "Demo")), "--label", "Demo", "--tier", "1", *extra],
                                      capture_output=True, text=True, timeout=60)
                self.assertNotEqual(done.returncode, 0)
                self.assertIn(reason, done.stderr)
                self.assertFalse(Path(folder, "Demo").exists(), extra)

    def test_gpu_tier_app_is_generated_with_tier_6(self):
        with tempfile.TemporaryDirectory() as folder:
            licence = Path(folder, "LICENSE")
            licence.write_text("MIT\n", encoding="utf-8")
            dest = Path(folder, "GpuDemo")
            env = dict(os.environ)
            env.setdefault("GIT_AUTHOR_NAME", "ImpossibleSDK Test")
            env.setdefault("GIT_AUTHOR_EMAIL", "test@impossibleos.co")
            env.setdefault("GIT_COMMITTER_NAME", "ImpossibleSDK Test")
            env.setdefault("GIT_COMMITTER_EMAIL", "test@impossibleos.co")
            done = subprocess.run(
                [sys.executable, str(TOOL), str(dest), "--label", "GpuDemo", "--tier", "6", "--license", str(licence)],
                capture_output=True, text=True, timeout=60, env=env,
            )
            self.assertEqual(done.returncode, 0, done.stderr + done.stdout)
            cmake_text = (dest / "CMakeLists.txt").read_text(encoding="utf-8")
            app_json = json.loads((dest / "app.json").read_text(encoding="utf-8"))
            self.assertIn("TIER 6", cmake_text)
            self.assertEqual(app_json["tier"], 0)

    def test_invalid_label_is_refused_before_writing_anything(self):
        with tempfile.TemporaryDirectory() as folder:
            licence = Path(folder, "LICENSE")
            licence.write_text("MIT\n", encoding="utf-8")
            dest = Path(folder, "BadLabel")
            done = subprocess.run(
                [sys.executable, str(TOOL), str(dest), "--label", "  bad  ", "--tier", "1", "--license", str(licence)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertNotEqual(done.returncode, 0)
            self.assertIn("label", done.stderr)
            self.assertFalse(dest.exists())

    def test_generated_window_starter_passes_first_app_build(self):
        import errno as _errno
        import signal

        def run_kill_tree(cmd, timeout, env):
            kw = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE, "text": True, "env": env}
            if os.name == "nt":
                kw["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | getattr(subprocess, "CREATE_NO_WINDOW", 0)
            else:
                kw["start_new_session"] = True
            proc = subprocess.Popen(cmd, **kw)
            try:
                out_s, err_s = proc.communicate(timeout=timeout)
                return proc.returncode, out_s, err_s
            except BaseException:
                if os.name == "nt":
                    subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                else:
                    try:
                        os.killpg(proc.pid, signal.SIGKILL)
                    except OSError as err:
                        if err.errno != _errno.ESRCH:
                            raise
                proc.wait()
                raise

        with tempfile.TemporaryDirectory() as folder:
            licence = Path(folder, "LICENSE")
            licence.write_text("MIT\n", encoding="utf-8")
            dest = Path(folder, "HelloStarter")
            env = dict(os.environ)
            env.setdefault("GIT_AUTHOR_NAME", "ImpossibleSDK Test")
            env.setdefault("GIT_AUTHOR_EMAIL", "test@impossibleos.co")
            env.setdefault("GIT_COMMITTER_NAME", "ImpossibleSDK Test")
            env.setdefault("GIT_COMMITTER_EMAIL", "test@impossibleos.co")
            rc, out_s, err_s = run_kill_tree(
                [sys.executable, str(TOOL), str(dest), "--label", "Hello Starter", "--window", "--tier", "1", "--license", str(licence)],
                timeout=60, env=env,
            )
            self.assertEqual(rc, 0, err_s + out_s)
            out = Path(folder, "out")
            brc, bout, berr = run_kill_tree(
                [sys.executable, str(ROOT / "tools/app_build.py"), str(dest), "--out", str(out)],
                timeout=180, env=env,
            )
            self.assertEqual(brc, 0, berr + bout)
            self.assertTrue((out / "HelloStarter.exe").is_file())


if __name__ == "__main__":
    unittest.main()
