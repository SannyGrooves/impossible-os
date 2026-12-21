"""A proof is of a commit."""
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import build as sdk_build
import prove


class Committed(unittest.TestCase):
    def test_uncommitted_work_is_refused(self):
        clean = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        with mock.patch.dict(os.environ, clean, clear=True), tempfile.TemporaryDirectory() as folder:
            def git(*arguments):
                subprocess.run(["git", "-C", folder, "-c", "user.name=T", "-c", "user.email=t@example.invalid", "-c", "core.hooksPath=", *arguments],
                               check=True, capture_output=True, timeout=60)
            git("init", "-q")
            Path(folder, "file").write_text("one")
            self.assertRaisesRegex(SystemExit, "uncommitted", prove.committed, folder)
            git("add", "-A")
            git("commit", "-qm", "one")
            self.assertRegex(prove.committed(folder), r"^[0-9a-f]{7,}$")
            Path(folder, "file").write_text("half")
            self.assertRaisesRegex(SystemExit, "uncommitted", prove.committed, folder)


class WindowsLocalStage(unittest.TestCase):
    def test_stage_copies_tree_and_built_programs_and_cleans_up(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            repo = root / "sample-repo"
            (repo / "build/linux/bin").mkdir(parents=True)
            (repo / "build/linux/bin/demo.exe").write_bytes(b"MZdemo")
            (repo / "tests").mkdir()
            (repo / "tests/test_ok.py").write_text("ok = True\n", encoding="utf-8")
            (repo / "__pycache__").mkdir()
            (repo / "__pycache__/junk.pyc").write_bytes(b"pyc")
            ro_dir = repo / ".git/objects/00"
            ro_dir.mkdir(parents=True)
            ro_file = ro_dir / "deadbeef"
            ro_file.write_bytes(b"obj")
            os.chmod(ro_file, 0o444)

            scratch = root / "scratch"
            stage, local_repo, local_sdk = prove.stage_for_windows(repo, repo, scratch, "abc1234")
            try:
                self.assertEqual(stage.parent, scratch)
                self.assertEqual(local_repo, local_sdk)
                self.assertEqual((local_repo / "build/linux/bin/demo.exe").read_bytes(), b"MZdemo")
                self.assertTrue((local_repo / "tests/test_ok.py").is_file())
                self.assertFalse((local_repo / "__pycache__").exists())
            finally:
                os.chmod(ro_file, 0o644)
                prove.cleanup_stage(stage)
            self.assertFalse(stage.exists())

    def test_windows_scratch_root_reads_local_toml(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            repo = root / "repo"
            (repo / ".conclave").mkdir(parents=True)
            custom_scratch = root / "custom-scratch"
            (repo / ".conclave/local.toml").write_text(
                f'[paths]\nscratch = "{custom_scratch.as_posix()}"\n',
                encoding="utf-8",
            )
            resolved = prove.windows_scratch_root(repo)
            self.assertEqual(resolved, custom_scratch)
            self.assertTrue(resolved.is_dir())

    def test_from_windows_path_skips_wslpath_on_native_windows(self):
        with mock.patch.object(prove.os, "name", "nt"), mock.patch.object(
            prove.subprocess, "run", side_effect=AssertionError("wslpath must not run on Windows")
        ):
            self.assertEqual(prove._from_windows_path(r"C:\Users\runneradmin\scratch"), Path(r"C:\Users\runneradmin\scratch"))
            self.assertEqual(prove._from_windows_path("C:/Users/runneradmin/scratch"), Path("C:/Users/runneradmin/scratch"))
            self.assertEqual(prove._from_windows_path(r"\\server\share\scratch"), Path(r"\\server\share\scratch"))

    def test_git_safe_dir_prefixes_only_unc_paths(self):
        self.assertEqual(prove._git_safe_dir(r"R:\scratch\demo"), "R:/scratch/demo")
        self.assertEqual(prove._git_safe_dir(r"\\wsl.localhost\Ubuntu\home\u\SDK"), "%(prefix)///wsl.localhost/Ubuntu/home/u/SDK")


class HostCompiler(unittest.TestCase):
    """Tests that compile a host program get the pinned clang only on a Windows machine with no compiler."""

    llvm = Path("C:/tools/llvm-mingw")

    def test_a_windows_machine_without_a_compiler_gets_the_pinned_clang(self):
        env = sdk_build._host_compiler_env({"PATH": "C:/Windows"}, self.llvm, which=lambda *a, **k: None, os_name="nt")
        self.assertEqual(env["CC"], str(self.llvm / "bin" / "clang.exe"))
        self.assertEqual(env["CXX"], str(self.llvm / "bin" / "clang++.exe"))

    def test_c_and_cxx_are_decided_apart(self):
        which = lambda name, path=None: "C:/bin/gcc.exe" if name == "gcc" else None
        env = sdk_build._host_compiler_env({"PATH": "C:/bin"}, self.llvm, which=which, os_name="nt")
        self.assertNotIn("CC", env)
        self.assertEqual(env["CXX"], str(self.llvm / "bin" / "clang++.exe"))

    def test_a_compiler_of_your_own_wins(self):
        for found in ("cc", "clang", "gcc"):
            with self.subTest(found=found):
                which = lambda name, path=None, found=found: f"C:/bin/{name}.exe" if name == found else None
                env = sdk_build._host_compiler_env({"PATH": "C:/bin", "CXX": "x"}, self.llvm, which=which, os_name="nt")
                self.assertNotIn("CC", env)
        env = sdk_build._host_compiler_env({"CC": "C:/mine/cc.exe"}, self.llvm, which=lambda *a, **k: None, os_name="nt")
        self.assertEqual(env["CC"], "C:/mine/cc.exe")

    def test_other_systems_are_left_alone(self):
        env = sdk_build._host_compiler_env({"PATH": "/usr/bin"}, self.llvm, which=lambda *a, **k: None, os_name="posix")
        self.assertNotIn("CC", env)

    def test_the_search_uses_the_environment_the_tests_get(self):
        seen = []
        sdk_build._host_compiler_env({"PATH": "D:/only/here"}, self.llvm,
                                     which=lambda name, path=None: seen.append(path), os_name="nt")
        self.assertEqual(set(seen), {"D:/only/here"})


class ChosenTests(unittest.TestCase):
    """build.py --tests runs named modules only, and refuses a name that is not a test module."""

    def run_main(self, *argv):
        calls = []
        with mock.patch.object(sys, "argv", ["build.py", *argv]), \
                mock.patch.object(sdk_build, "build", lambda *a, **k: calls.append(k)):
            sdk_build.main()
        return calls

    def test_named_modules_reach_the_build(self):
        self.assertEqual(self.run_main("--tests", "test_prove, test_seed")[0]["modules"], ["test_prove", "test_seed"])
        self.assertIsNone(self.run_main()[0]["modules"])

    def test_an_unknown_module_or_a_shard_with_tests_is_refused(self):
        with mock.patch("sys.stderr"):
            with self.assertRaises(SystemExit):
                self.run_main("--tests", "test_nothing_like_this")
            with self.assertRaises(SystemExit):
                self.run_main("--tests", "test_prove", "--shard", "1/2")


class CiSharding(unittest.TestCase):
    def test_build_sharding_partitions_every_module_once_and_matches_workflow(self):
        root = Path(__file__).resolve().parents[1]
        tests_dir = root / "tests"
        all_mods = sorted(p.stem for p in tests_dir.glob("test_*.py"))
        self.assertGreater(len(all_mods), 0)

        # Parse .github/workflows/build.yml matrix shards per OS.
        wf_text = (root / ".github/workflows/build.yml").read_text(encoding="utf-8")
        entries = re.findall(
            r"-\s+os:\s+(\S+)\s*\n\s+tools:\s+\S+\s*\n\s+shard:\s+\"(\d+/\d+)\"",
            wf_text,
        )
        by_os = {}
        for os_name, shard_spec in entries:
            by_os.setdefault(os_name, []).append(shard_spec)
        self.assertIn("windows-latest", by_os)
        self.assertIn("ubuntu-latest", by_os)
        win_shards = by_os["windows-latest"]
        self.assertGreaterEqual(len(win_shards), 4, f"windows-latest needs >=4 shards, got {win_shards}")

        # Every OS matrix must cover 1/N .. N/N completely with zero duplicates or gaps.
        totals_seen = {1, 2, 4, 5}
        for os_name, specs in by_os.items():
            totals = {int(s.split("/")[1]) for s in specs}
            self.assertEqual(len(totals), 1, f"{os_name} mixes shard denominators: {specs}")
            n = next(iter(totals))
            self.assertEqual(specs, [f"{k}/{n}" for k in range(1, n + 1)], f"{os_name} shards incomplete: {specs}")
            totals_seen.add(n)

        # Every test_*.py module runs in exactly one shard for every denominator.
        for n in sorted(totals_seen):
            seen = []
            for k in range(1, n + 1):
                part = sdk_build._shard_modules(tests_dir, f"{k}/{n}")
                self.assertEqual(part, sorted(part))
                seen.extend(part)
            self.assertEqual(len(seen), len(set(seen)), f"duplicate module in {n}-way sharding: {seen}")
            self.assertEqual(sorted(seen), all_mods, f"module coverage mismatch in {n}-way sharding")

        # 4-way Windows sharding balances by measured time (heaviest 4 modules land in distinct shards).
        shards_4 = [sdk_build._shard_modules(tests_dir, f"{k}/4") for k in range(1, 5)]
        heavy_4 = ("test_apps", "test_site", "test_parts", "test_seed")
        heavy_bins = [next(i for i, s in enumerate(shards_4) if m in s) for m in heavy_4]
        self.assertEqual(len(set(heavy_bins)), 4, f"heaviest 4 modules should occupy distinct shards: {shards_4}")

        # An unlisted new test_*.py module still lands in exactly one shard.
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            for name in ("test_apps", "test_site", "test_parts", "test_seed", "test_brand_new_future"):
                (td / f"{name}.py").write_text("", encoding="utf-8")
            got = [m for k in range(1, 5) for m in sdk_build._shard_modules(td, f"{k}/4")]
            self.assertEqual(sorted(got), ["test_apps", "test_brand_new_future", "test_parts", "test_seed", "test_site"])

        # Invalid shard specs are refused.
        for bad in ("0/4", "5/4", "1/0", "bad", "1/2/3"):
            with self.assertRaises(ValueError):
                sdk_build._shard_modules(tests_dir, bad)


if __name__ == "__main__":
    unittest.main()
