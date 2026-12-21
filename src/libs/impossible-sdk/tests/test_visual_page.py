"""Tests for tools/visual_page.py, tests/frames.py metadata, and zero-CI-upload privacy (D07 T01 S33)."""
import errno
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))

import frames
import visual_page


def _git(cwd, *args):
    cp = subprocess.run(["git", *args], cwd=str(cwd), capture_output=True, text=True, check=True)
    return cp.stdout.strip()


def _init_origin_and_worktree(tmp_root):
    """Create a bare origin repo with 3 commits and a local working copy with dirty files."""
    origin = tmp_root / "origin.git"
    seed = tmp_root / "seed"
    work = tmp_root / "work"
    _git(tmp_root, "init", "--bare", "-b", "main", str(origin))
    _git(tmp_root, "clone", str(origin), str(seed))
    _git(seed, "config", "user.name", "Test")
    _git(seed, "config", "user.email", "test@example.com")

    # Copy minimal tests/reference/cases.json so expected_visual_cases(checkout) works on real manifest.
    ref_dst = seed / "tests" / "reference"
    ref_dst.mkdir(parents=True, exist_ok=True)
    shutil.copy2(ROOT / "tests" / "reference" / "cases.json", ref_dst / "cases.json")

    shas = []
    for idx, msg in enumerate(("first commit", "second commit", "third commit <script>alert(1)</script>"), 1):
        (seed / "README.txt").write_text(f"version {idx}\n", encoding="utf-8")
        _git(seed, "add", ".")
        _git(seed, "commit", "-m", msg)
        shas.append(_git(seed, "rev-parse", "HEAD"))
    _git(seed, "push", "origin", "main")
    _git(tmp_root, "clone", str(origin), str(work))
    (work / "DIRTY.txt").write_text("uncommitted operator edit\n", encoding="utf-8")
    return origin, seed, work, shas


def _write_fake_visual_dump(staging_dir, run_id, expected_cases, *, fail_case=None):
    """Populate staging_dir with valid PNG triplets matching expected dimensions and manifest.json."""
    env = {
        "IMPOSSIBLE_VISUAL_DUMP": "1",
        "IMPOSSIBLE_VISUAL_DUMP_RUN_ID": run_id,
        "IMPOSSIBLE_VISUAL_DIR": str(staging_dir),
    }
    dims_map = expected_cases if isinstance(expected_cases, dict) else {k: (2, 2) for k in expected_cases}
    for test_name, case_name in sorted(dims_map):
        w, h = dims_map[(test_name, case_name)] or (2, 2)
        n = w * h
        bgra_ok = bytes([10, 20, 30, 255]) * n
        bgra_bad = bytes([250, 10, 10, 255]) * n
        is_fail = (fail_case == (test_name, case_name))
        frames.dump_visual_case(
            test_name,
            case_name,
            bgra_bad if is_fail else bgra_ok,
            bgra_ok,
            w,
            h,
            passed=not is_fail,
            detail="worst=240 limit=1" if is_fail else "worst=0 limit=1",
            limit=1,
            env=env,
        )


class VisualPageTests(unittest.TestCase):
    def setUp(self):
        self._ptr_tmp = tempfile.TemporaryDirectory(prefix="vp_ptr_")
        self.addCleanup(self._ptr_tmp.cleanup)
        ptr_dir = Path(self._ptr_tmp.name)
        patcher = mock.patch.object(
            visual_page,
            "_store_pointer_path",
            side_effect=lambda repo_root=ROOT: ptr_dir / f"{visual_page.repo_key(repo_root)}.store-path",
        )
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_ci_workflows_never_publish_or_cache_visual_store(self):
        """Zero CI uploads, zero Pages visual publishing, and default store is outside all CI caches."""
        wf_dir = ROOT / ".github" / "workflows"
        for wf in sorted(wf_dir.glob("*.yml")):
            text = wf.read_text(encoding="utf-8")
            self.assertNotIn("IMPOSSIBLE_VISUAL_DUMP", text, f"{wf.name} must never enable visual dump")
            self.assertNotIn("--visual-dump", text, f"{wf.name} must never pass --visual-dump")
            self.assertNotIn("build/linux/visual", text, f"{wf.name} must not reference visual output")
            self.assertNotIn("build/windows/visual", text, f"{wf.name} must not reference visual output")
            if wf.name != "pages.yml":
                self.assertNotIn("upload-artifact", text, f"{wf.name} must not upload artifacts")
            else:
                self.assertNotIn("tests/reference", text, "pages.yml must not publish reference frames")
        default_store = visual_page.default_store_root(ROOT)
        for ci_cache in (
            Path.home() / ".cache" / "impossible-sdk",
            Path.home() / "AppData" / "Local" / "ImpossibleSDK",
            ROOT,
            ROOT / "build",
        ):
            self.assertFalse(
                visual_page._paths_overlap(default_store, ci_cache),
                f"default store {default_store} must not overlap {ci_cache}",
            )

    def test_store_boundary_rejects_repo_cache_symlink_and_unowned_dir(self):
        """validate_store_root rejects repo, build, CI cache, symlinked store, and unowned non-empty dirs."""
        with tempfile.TemporaryDirectory(prefix="vp_bound_") as td:
            td = Path(td)
            fake_repo = td / "repo"
            (fake_repo / ".git").mkdir(parents=True)
            (fake_repo / "build").mkdir(parents=True)

            for bad in (
                fake_repo,
                fake_repo / "sub",
                fake_repo / ".git",
                fake_repo / "build" / "visual-store",
                Path.home() / ".cache" / "impossible-sdk" / "visual",
            ):
                with self.assertRaises(visual_page.StoreBoundaryError):
                    visual_page.validate_store_root(bad, fake_repo)

            unowned = td / "unowned"
            unowned.mkdir()
            (unowned / "user-file.txt").write_text("keep", encoding="utf-8")
            with self.assertRaises(visual_page.StoreBoundaryError):
                visual_page.validate_store_root(unowned, fake_repo)

            good = td / "good-store"
            validated = visual_page.validate_store_root(good, fake_repo)
            self.assertTrue((validated / visual_page.STORE_MARKER).is_file())
            if os.name != "nt":
                sym = td / "sym-store"
                os.symlink(str(good), sym)
                with self.assertRaises(visual_page.StoreBoundaryError):
                    visual_page.validate_store_root(sym, fake_repo)

    def test_green_main_push_remains_eligible_as_second_parent(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            origin, seed, work, (old, _, green) = _init_origin_and_worktree(root)
            # A local line of work merged the newer origin/main before pushing.
            local = _git(seed, "commit-tree", "HEAD^{tree}", "-p", old, "-m", "local")
            merged = _git(seed, "commit-tree", "HEAD^{tree}", "-p", local, "-p", green, "-m", "merge")
            _git(seed, "push", "origin", merged + ":refs/heads/main")
            _, tip, ancestry, _ = visual_page.sync_isolated_checkout(root, work, remote_url=str(origin))
            self.assertEqual(tip, merged)
            runs = [dict(databaseId=i, headSha=sha, headBranch="main", event="push",
                         status="completed", conclusion="success") for i, sha in enumerate((old, green))]
            self.assertEqual(visual_page.select_newest_green_commit(runs, ancestry), (green, 1))

    def test_select_newest_green_commit_filters_and_coalesces(self):
        """Ancestry order wins over rerun timestamps; PRs, failures, and non-main branches are ignored."""
        ancestry = ["c4", "c3", "c2", "c1"]
        runs = [
            {"databaseId": 999, "headSha": "c4", "headBranch": "main", "event": "pull_request", "status": "completed", "conclusion": "success"},
            {"databaseId": 998, "headSha": "c4", "headBranch": "main", "event": "push", "status": "completed", "conclusion": "failure"},
            {"databaseId": 950, "headSha": "c1", "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
            {"databaseId": 800, "headSha": "c3", "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
            {"databaseId": 900, "headSha": "c2", "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
            {"databaseId": 997, "headSha": "c4", "headBranch": "other", "event": "push", "status": "completed", "conclusion": "success"},
        ]
        sha, rid = visual_page.select_newest_green_commit(runs, ancestry)
        self.assertEqual(sha, "c3")
        self.assertEqual(rid, 800)

        sha_none, rid_none = visual_page.select_newest_green_commit([], ancestry)
        self.assertIsNone(sha_none)
        self.assertIsNone(rid_none)

    def test_html_escaping_and_csp_on_hostile_metadata(self):
        """Hostile commit subjects and failure summaries are escaped and locked down by CSP."""
        with tempfile.TemporaryDirectory(prefix="vp_html_") as td:
            root = Path(td)
            meta = {
                "commit": "0123456789abcdef0123456789abcdef01234567",
                "commit_short": "0123456",
                "commit_subject": '<script>fetch("http://evil")</script>"\'&',
                "built_at": "2026-12-19T07:00:00Z",
                "ci_run_id": 12345,
                "overall_status": "FAIL",
                "test_exit_code": 1,
                "failure_summary": '<img src=x onerror=alert(1)>',
                "main_sha": "fedcba9876543210fedcba9876543210fedcba98",
                "main_short": "fedcba9",
                "behind_main": True,
            }
            _, idx = frames.render_visual_index(root, meta=meta)
            doc = idx.read_text(encoding="utf-8")
            self.assertIn("default-src 'none'; img-src 'self'; style-src 'unsafe-inline';", doc)
            self.assertNotIn("<script>", doc)
            self.assertNotIn("<img src=x", doc)
            self.assertIn("&lt;script&gt;", doc)
            self.assertIn("&lt;img src=x onerror=alert(1)&gt;", doc)
            self.assertIn("Behind main:", doc)
            self.assertIn("badge fail'>FAIL", doc)

    def test_coalescing_isolation_fail_publish_infra_preserve_and_behind_main(self):
        """End-to-end updater flow: coalescing, dirty-tree isolation, FAIL publish, infra rollback, behind-main refresh."""
        with tempfile.TemporaryDirectory(prefix="vp_e2e_") as td:
            td = Path(td)
            origin, seed, work, shas = _init_origin_and_worktree(td)
            store = td / "store"
            bdir = work / "build" / ("windows" if os.name == "nt" else "linux")
            c1, c2, c3 = shas
            seen_commits = []

            # 1. Multiple green commits [c1, c2, c3] -> coalesce to c3 only; dirty file in work untouched.
            def runs_all_green(_slug):
                return [
                    {"databaseId": 10, "headSha": c1, "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
                    {"databaseId": 20, "headSha": c2, "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
                    {"databaseId": 30, "headSha": c3, "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
                ]

            def runner_pass(checkout, _iso_build, staging_dir, run_id, *, use_bosun=True):
                self.assertNotEqual(os.path.realpath(str(checkout)), os.path.realpath(str(work)))
                self.assertFalse((checkout / "DIRTY.txt").exists())
                seen_commits.append(_git(checkout, "rev-parse", "HEAD"))
                expected = visual_page.expected_visual_cases(checkout)
                _write_fake_visual_dump(staging_dir, run_id, expected)
                return 0, "Ran 2 tests\nOK"

            res1 = visual_page.update_visual_page(
                work,
                store=store,
                build_dir=bdir,
                use_bosun=False,
                fetch_runs_fn=runs_all_green,
                run_tests_fn=runner_pass,
                remote_url=str(origin),
                skip_host_check=True,
            )
            self.assertEqual(res1["action"], "published")
            self.assertEqual(res1["status"], "PASS")
            self.assertEqual(seen_commits, [c3])
            self.assertEqual((work / "DIRTY.txt").read_text(encoding="utf-8"), "uncommitted operator edit\n")
            idx_path = bdir / "visual" / "index.html"
            self.assertTrue(idx_path.is_file())
            doc1 = idx_path.read_text(encoding="utf-8")
            self.assertIn(c3[:7], doc1)
            self.assertNotIn("<script>", doc1)
            self.assertIn("Up to date with", doc1)

            # 2. Push c4 (not yet green): metadata-only refresh marks page behind_main WITHOUT re-running tests.
            (seed / "README.txt").write_text("version 4\n", encoding="utf-8")
            _git(seed, "add", ".")
            _git(seed, "commit", "-m", "fourth commit pending CI")
            c4 = _git(seed, "rev-parse", "HEAD")
            _git(seed, "push", "origin", "main")

            res2 = visual_page.update_visual_page(
                work,
                store=store,
                build_dir=bdir,
                use_bosun=False,
                fetch_runs_fn=runs_all_green,
                run_tests_fn=runner_pass,
                remote_url=str(origin),
                skip_host_check=True,
            )
            self.assertEqual(res2["action"], "metadata_refreshed")
            self.assertTrue(res2["behind_main"])
            self.assertEqual(seen_commits, [c3])  # runner was NOT called again
            doc2 = idx_path.read_text(encoding="utf-8")
            self.assertIn("Behind main:", doc2)
            self.assertIn(c4[:7], doc2)

            # 3. c4 turns green, but visual comparison FAILS: still replaces page, marked FAIL!
            def runs_c4_green(_slug):
                return [
                    *runs_all_green(_slug),
                    {"databaseId": 40, "headSha": c4, "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
                ]

            def runner_visual_fail(checkout, _iso_build, staging_dir, run_id, *, use_bosun=True):
                expected = visual_page.expected_visual_cases(checkout)
                first_case = sorted(expected)[0]
                _write_fake_visual_dump(staging_dir, run_id, expected, fail_case=first_case)
                return 1, "FAIL: probe-r8 exceeded limit <tag>"

            res3 = visual_page.update_visual_page(
                work,
                store=store,
                build_dir=bdir,
                use_bosun=False,
                fetch_runs_fn=runs_c4_green,
                run_tests_fn=runner_visual_fail,
                remote_url=str(origin),
                skip_host_check=True,
            )
            self.assertEqual(res3["action"], "published")
            self.assertEqual(res3["status"], "FAIL")
            doc3 = idx_path.read_text(encoding="utf-8")
            self.assertIn(c4[:7], doc3)
            self.assertIn("badge fail'>FAIL", doc3)
            self.assertIn("Failed visual cases:", doc3)

            # 4. Push c5 green, but infrastructure fails (incomplete dump): previous release c4 MUST remain intact!
            (seed / "README.txt").write_text("version 5\n", encoding="utf-8")
            _git(seed, "add", ".")
            _git(seed, "commit", "-m", "fifth commit infra fail")
            c5 = _git(seed, "rev-parse", "HEAD")
            _git(seed, "push", "origin", "main")

            def runs_c5_green(_slug):
                return [
                    *runs_c4_green(_slug),
                    {"databaseId": 50, "headSha": c5, "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"},
                ]

            def runner_infra_fail(checkout, _iso_build, staging_dir, run_id, *, use_bosun=True):
                # Write only 1 case out of 29 -> incomplete dump!
                _write_fake_visual_dump(staging_dir, run_id, {("test_rounded_clips_and_group_opacity_100_to_300", "probe-r8-s1_0"): (64, 64)})
                return 1, "launcher crashed"

            with self.assertRaisesRegex(visual_page.InfraFailureError, "launcher crashed"):
                visual_page.update_visual_page(
                    work,
                    store=store,
                    build_dir=bdir,
                    use_bosun=False,
                    fetch_runs_fn=runs_c5_green,
                    run_tests_fn=runner_infra_fail,
                    remote_url=str(origin),
                    skip_host_check=True,
                )
            # Previous published page (c4) must still be live and readable!
            self.assertIn(c4[:7], idx_path.read_text(encoding="utf-8"))
            st = visual_page.get_status(work, store=store, build_dir=bdir, read_crontab_fn=lambda: "")
            self.assertFalse(st["healthy"])
            self.assertEqual(st["state"]["last_outcome"], "infra_error")
            self.assertIn("incomplete visual dump", st["state"]["last_error"])

    def test_atomic_swap_legacy_migration_symlink_guard_recovery_and_retention(self):
        """Legacy dir migration, symlink write refusal, clean+restore-link, crash recovery, and MAX_RELEASES=2."""
        with tempfile.TemporaryDirectory(prefix="vp_atom_") as td:
            td = Path(td)
            fake_repo = td / "repo"
            fake_repo.mkdir()
            bdir = fake_repo / "build" / ("windows" if os.name == "nt" else "linux")
            legacy_visual = bdir / "visual"
            legacy_visual.mkdir(parents=True)
            (legacy_visual / "index.html").write_text("old legacy page", encoding="utf-8")

            store = visual_page.validate_store_root(td / "store", fake_repo)
            # Plant abandoned staging and incomplete release to verify recovery.
            (store / "staging" / "abandoned").mkdir(parents=True)
            (store / "releases" / "incomplete").mkdir(parents=True)
            visual_page.recover_store(store, fake_repo, build_dir=bdir)
            self.assertFalse((store / "staging" / "abandoned").exists())
            self.assertFalse((store / "releases" / "incomplete").exists())

            # Promote 4 consecutive releases and verify bounded retention (max 2).
            for i in range(1, 5):
                rid = f"rel-{i}"
                stg = store / "staging" / rid
                stg.mkdir(parents=True)
                frames.render_visual_index(stg, meta={"commit": f"{i:040d}", "commit_short": f"000000{i}", "overall_status": "PASS"})
                visual_page.promote_staged_release(store, stg, rid, fake_repo, build_dir=bdir)

            self.assertIn("0000004", (bdir / "visual" / "index.html").read_text(encoding="utf-8"))
            remaining = sorted(p.name for p in (store / "releases").iterdir() if p.is_dir())
            self.assertLessEqual(len(remaining), visual_page.MAX_RELEASES)
            self.assertIn("rel-4", remaining)

            # On non-WSL POSIX, verify build/<host>/visual is a symlink; on WSL, verify it is a real
            # directory (Windows refuses remote-to-remote symlinks over \\wsl.localhost). In both cases,
            # dump_visual_case refuses to overwrite the published visual release.
            if os.name != "nt":
                if visual_page.is_wsl_with_windows_interop():
                    self.assertFalse((bdir / "visual").is_symlink())
                    self.assertTrue((bdir / "visual").is_dir())
                else:
                    self.assertTrue((bdir / "visual").is_symlink())
                with self.assertRaises(PermissionError):
                    frames.dump_visual_case(
                        "t", "c", bytes(16), bytes(16), 2, 2, passed=True,
                        build_dir=bdir, env={"IMPOSSIBLE_VISUAL_DUMP": "1"},
                    )

            # Wiping build/<host> does not lose the external store; restore_link_if_available restores it.
            shutil.rmtree(bdir)
            self.assertFalse((bdir / "visual").exists())
            self.assertTrue(visual_page.restore_link_if_available(fake_repo, bdir, store=store))
            self.assertIn("0000004", (bdir / "visual" / "index.html").read_text(encoding="utf-8"))

    def test_env_sanitization_bosun_lock_and_unsupported_host(self):
        """Child env strips CI/visible vars, VISUAL_TESTS omits live, Bosun/lock/host errors fail closed."""
        dirty_env = {
            "PATH": os.environ.get("PATH", ""),
            "CI": "true",
            "GITHUB_ACTIONS": "true",
            "IMPOSSIBLE_VISIBLE_DESKTOP": "1",
            "IMPOSSIBLE_DISPLAY": "desktop",
            "IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE": "1",
        }
        cleaned = visual_page.build_clean_test_env(
            dirty_env, checkout="/c", iso_build="/b", staging_dir="/s", run_id="r1"
        )
        for k in ("CI", "GITHUB_ACTIONS", "IMPOSSIBLE_VISIBLE_DESKTOP", "IMPOSSIBLE_DISPLAY", "IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE"):
            self.assertNotIn(k, cleaned)
        self.assertEqual(cleaned["IMPOSSIBLE_VISUAL_DUMP"], "1")
        self.assertEqual(cleaned["IMPOSSIBLE_VISUAL_DUMP_RUN_ID"], "r1")
        for t in visual_page.VISUAL_TESTS:
            self.assertNotIn("test_live", t)
            self.assertNotIn("reference", t)

        with tempfile.TemporaryDirectory(prefix="vp_lock_") as td:
            td = Path(td)
            fake_repo = td / "repo"
            fake_repo.mkdir()
            store = visual_page.validate_store_root(td / "store", fake_repo)
            with visual_page.store_lock(store, nonblocking=True):
                with self.assertRaises(visual_page.LockBusyError):
                    with visual_page.store_lock(store, nonblocking=True):
                        pass

        with mock.patch.object(visual_page, "resolve_bosun", return_value=None):
            with tempfile.TemporaryDirectory(prefix="vp_bosun_") as td:
                with self.assertRaises(visual_page.MissingBosunError):
                    visual_page.run_visual_build_and_tests(td, td, td, "r1", use_bosun=True)

        if os.name != "nt":
            with mock.patch.object(visual_page, "is_wsl_with_windows_interop", return_value=False):
                with self.assertRaises(visual_page.UnsupportedHostError):
                    visual_page.ensure_supported_host()

    def test_schedule_preserves_unrelated_crontab_and_quotes_paths(self):
        """install-schedule / uninstall-schedule preserve unrelated jobs, quote paths, and verify read-back."""
        with tempfile.TemporaryDirectory(prefix="vp_cron_") as td:
            td = Path(td)
            fake_repo = td / "my repo"
            fake_repo.mkdir()
            store = td / "my store"
            store_b = td / "my store b"
            ptr_file = td / "sched.store-path"
            tab = {"text": "# existing job\n0 6 * * * /usr/bin/true\n"}

            def read_tab():
                return tab["text"]

            def write_tab(new_text):
                tab["text"] = new_text

            with mock.patch.object(visual_page, "_store_pointer_path", return_value=ptr_file):
                r1 = visual_page.install_schedule(
                    fake_repo, store=store, interval_minutes=2, read_crontab_fn=read_tab, write_crontab_fn=write_tab
                )
                self.assertTrue(r1["installed"])
                self.assertEqual(ptr_file.read_text(encoding="utf-8").strip(), os.path.realpath(str(store)))
                self.assertIn("0 6 * * * /usr/bin/true", tab["text"])
                self.assertIn("PATH=", tab["text"])
                self.assertIn(shlex.quote(os.path.realpath(str(fake_repo))), tab["text"])
                self.assertIn(shlex.quote(os.path.realpath(str(store))), tab["text"])

                # Failed schedule replacement must NOT overwrite the existing store pointer!
                def failing_writer(_new_text):
                    raise visual_page.InfraFailureError("crontab write refused")

                with self.assertRaises(visual_page.InfraFailureError):
                    visual_page.install_schedule(
                        fake_repo, store=store_b, interval_minutes=2, read_crontab_fn=read_tab, write_crontab_fn=failing_writer
                    )
                self.assertEqual(ptr_file.read_text(encoding="utf-8").strip(), os.path.realpath(str(store)))

                # Unterminated begin marker must refuse instead of truncating unrelated jobs.
                with self.assertRaises(visual_page.InfraFailureError):
                    visual_page._strip_cron_block('MAILTO=""\nbegin\n0 1 * * * backup\n', "begin", "end")

                # Missing crontab binary must not crash get_status.
                with mock.patch.object(visual_page, "_run_tree_kill", side_effect=FileNotFoundError("crontab")):
                    st_nocron = visual_page.get_status(fake_repo, store=store, backend="crontab")
                    self.assertFalse(st_nocron["scheduled"])

                # Idempotent second install produces exact single block.
                before = tab["text"]
                visual_page.install_schedule(
                    fake_repo, store=store, interval_minutes=2, read_crontab_fn=read_tab, write_crontab_fn=write_tab
                )
                self.assertEqual(tab["text"], before)

                r2 = visual_page.uninstall_schedule(fake_repo, read_crontab_fn=read_tab, write_crontab_fn=write_tab)
                self.assertFalse(r2["installed"])
                self.assertEqual(tab["text"], "# existing job\n0 6 * * * /usr/bin/true\n")

                # Native Windows schtasks path tested with fake runner.
                tasks = set()

                def fake_schtasks(args):
                    if args[0] == "/Create":
                        tasks.add(args[args.index("/TN") + 1])
                        return subprocess.CompletedProcess(args, 0, "SUCCESS", "")
                    if args[0] == "/Query":
                        name = args[args.index("/TN") + 1]
                        return subprocess.CompletedProcess(args, 0 if name in tasks else 1, "", "")
                    if args[0] == "/Delete":
                        tasks.discard(args[args.index("/TN") + 1])
                        return subprocess.CompletedProcess(args, 0, "SUCCESS", "")
                    return subprocess.CompletedProcess(args, 1, "", "bad")

                w1 = visual_page.install_schedule(fake_repo, store=store, backend="schtasks", schtasks_fn=fake_schtasks)
                self.assertEqual(w1["backend"], "schtasks")
                self.assertTrue(w1["installed"])
                st_win = visual_page.get_status(fake_repo, store=store, backend="schtasks", schtasks_fn=fake_schtasks)
                self.assertTrue(st_win["scheduled"])
                w2 = visual_page.uninstall_schedule(fake_repo, backend="schtasks", schtasks_fn=fake_schtasks)
                self.assertFalse(w2["installed"])
                st_win2 = visual_page.get_status(fake_repo, store=store, backend="schtasks", schtasks_fn=fake_schtasks)
                self.assertFalse(st_win2["scheduled"])

    def test_real_visual_methods_continue_dumping_after_early_failure(self):
        """Injecting an early failure into both real visual methods still dumps every expected case."""
        if os.name != "nt" and not visual_page.is_wsl_with_windows_interop():
            self.skipTest("Windows/WSL host required to execute control-shots.exe")
        build_dir = Path(os.environ.get("IMPOSSIBLE_BUILD") or (ROOT / "build" / ("windows" if os.name == "nt" else "linux")))
        if not (build_dir / "test" / "control-shots.exe").is_file():
            self.skipTest(f"control-shots.exe not built in {build_dir}")

        import test_ui
        with tempfile.TemporaryDirectory(prefix="vp_earlyfail_") as td:
            dump_dir = Path(td)
            run_id = "early-fail-proof"
            env_patch = {
                "IMPOSSIBLE_BUILD": str(build_dir),
                "IMPOSSIBLE_VISUAL_DUMP": "1",
                "IMPOSSIBLE_VISUAL_DUMP_RUN_ID": run_id,
                "IMPOSSIBLE_VISUAL_DIR": str(dump_dir),
            }
            with mock.patch.dict(os.environ, env_patch, clear=False):
                # 1. Inject crispness failure on first probe in test_buttons_match_real_winui: all 26 cases still dumped!
                calls = {"n": 0}
                orig_crisp = test_ui.check_probe_crispness

                def fail_first_probe(case, real):
                    calls["n"] += 1
                    if calls["n"] == 1:
                        raise AssertionError("planted early crispness failure")
                    return orig_crisp(case, real)

                case_obj = test_ui.Drawing("test_buttons_match_real_winui")
                with mock.patch.object(test_ui, "check_probe_crispness", side_effect=fail_first_probe):
                    with self.assertRaises(AssertionError) as ctx:
                        case_obj.test_buttons_match_real_winui()
                self.assertIn("planted early crispness failure", str(ctx.exception))

                # 2. Inject early failure into test_rounded_clips_and_group_opacity_100_to_300: all 3 clip cases still dumped!
                import run as ref_run_mod
                orig_read = ref_run_mod.read_reference_snapshot

                def corrupt_first_clip(folder, filenames=None):
                    m, fr = orig_read(folder, filenames=filenames)
                    if "probe-r8-s1.bgra" in fr:
                        bad = bytearray(fr["probe-r8-s1.bgra"])
                        bad[0] ^= 0xFF
                        bad[1] ^= 0xFF
                        bad[2] ^= 0xFF
                        fr["probe-r8-s1.bgra"] = bytes(bad)
                    return m, fr

                clip_obj = test_ui.Drawing("test_rounded_clips_and_group_opacity_100_to_300")
                with mock.patch.object(ref_run_mod, "read_reference_snapshot", side_effect=corrupt_first_clip):
                    with self.assertRaises(AssertionError) as clip_ctx:
                        clip_obj.test_rounded_clips_and_group_opacity_100_to_300()
                self.assertIn("rounded clip at scale 1.0 exceeded probe limit", str(clip_ctx.exception))

                # 3. Inject early SDK icon-rect displacement into test_all_stored_controls_match_winui: all 10 extra cases still dumped!
                extra_obj = test_ui.Drawing("test_all_stored_controls_match_winui")
                orig_measure = extra_obj._measure_stored_icon_rect

                def displaced_sdk_icon_rect():
                    return [(n, x + 4.0, y, rw, rh) for (n, x, y, rw, rh) in orig_measure()]

                with mock.patch.object(extra_obj, "_measure_stored_icon_rect", side_effect=displaced_sdk_icon_rect):
                    with self.assertRaises(AssertionError) as extra_ctx:
                        extra_obj.test_all_stored_controls_match_winui()
                self.assertIn("button-Icon-Dark-s150", str(extra_ctx.exception))

            expected = visual_page.expected_visual_cases(ROOT)
            _, failed_cases = visual_page.validate_staged_visual_dump(dump_dir, run_id, expected)
            self.assertEqual(len(failed_cases), 3)

    def test_late_worker_failure_does_not_publish_even_with_manifest(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            def interrupted(cmd, **kwargs):
                (root / "stage" / "manifest.json").write_text("{}", encoding="utf-8")
                return subprocess.CompletedProcess(cmd, 1, "", "TimeoutExpired")
            with mock.patch.object(visual_page, "resolve_bosun", return_value="bosun"), \
                 mock.patch.object(visual_page, "_run_tree_kill", side_effect=interrupted):
                with self.assertRaisesRegex(visual_page.InfraFailureError, "TimeoutExpired"):
                    visual_page.run_visual_build_and_tests(root, root / "out", root / "stage", "timeout")

    def test_queue_wait_exceeds_job_limit_in_one_slot(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            (root / "tests").mkdir()
            (root / "tools/build.py").write_text(
                "def build(root, out, test, targets):\n"
                "    exe = out / 'test' / (targets[0] + '.exe')\n"
                "    exe.parent.mkdir(parents=True)\n"
                "    exe.write_bytes(b'MZ')\n", encoding="utf-8")
            (root / "tests/test_ui.py").write_text(
                "import unittest, subprocess, sys\n"
                "class Drawing(unittest.TestCase):\n"
                "    def check(self):\n"
                "        self.assertIn('private_desktop', sys.modules)\n"
                "        self.assertEqual(subprocess.run.__name__, '_wrapped_run')\n"
                + "".join(f"    {name.split('.')[-1]} = check\n" for name in visual_page.VISUAL_TESTS),
                encoding="utf-8")
            run = visual_page._run_tree_kill
            def queue(cmd, **kwargs):
                self.assertEqual(cmd[:3], ["bosun", "run", "--"])
                worker = cmd[3:]
                index = worker.index("-c") + 1
                worker[index] = "import time; time.sleep(2.1)\n" + worker[index]
                return run(worker, **kwargs)
            with mock.patch.object(visual_page, "resolve_bosun", return_value="bosun"), \
                 mock.patch.object(visual_page, "_run_tree_kill", side_effect=queue) as queued:
                rc, output = visual_page.run_visual_build_and_tests(
                    root, root / "out", root / "stage", "queued", timeout=2)
            queued.assert_called_once()
            self.assertEqual(rc, 0, output)
            self.assertIn("Ran 3 tests", output)

    def test_wsl_path_translation_does_not_require_powershell(self):
        with mock.patch.object(sys, "path", [str(ROOT / "reference"), *sys.path]):
            import run as ref_run
        with mock.patch.object(ref_run.os, "name", "posix"), \
             mock.patch.object(ref_run, "Path", return_value=mock.Mock(resolve=lambda: "/mnt/c/font.ttf")), \
             mock.patch.object(shutil, "which", side_effect=lambda name: name if name == "wslpath" else None), \
             mock.patch.object(ref_run, "run_cmd", return_value=mock.Mock(stdout="C:/font.ttf")) as convert:
            self.assertEqual(ref_run.to_win_path("/mnt/c/font.ttf"), "C:/font.ttf")
            convert.assert_called_once_with("wslpath", "-w", "/mnt/c/font.ttf", capture_output=True, text=True)

    def test_round1_regressions_creds_ownership_markers_rollback_bosun_and_pagination(self):
        """Regression proofs for Round 1 findings: URL redaction, repo ownership, published marker, rollback, Bosun wrapping, exact inventory, --strict-exit, pagination."""
        # 1. Credential-bearing URL redaction.
        self.assertEqual(
            visual_page._redact_url_creds("fatal: https://user:secret_tok@github.com/org/repo.git failed"),
            "fatal: https://***@github.com/org/repo.git failed",
        )

        with tempfile.TemporaryDirectory(prefix="vp_r1_") as td:
            td = Path(td)
            repo_a = td / "repo_a"
            repo_b = td / "repo_b"
            repo_a.mkdir()
            repo_b.mkdir()
            store = td / "shared_store"
            visual_page.validate_store_root(store, repo_a)
            # 2. Second repo reusing the same store must be refused.
            with self.assertRaises(visual_page.StoreBoundaryError):
                visual_page.validate_store_root(store, repo_b)

            # 3. Published directory marker blocks manual dump_visual_case even when not a symlink (Windows fallback).
            pub_dir = td / "pub_dir"
            pub_dir.mkdir()
            (pub_dir / frames.PUBLISHED_MARKER).write_text("rel-1\n", encoding="utf-8")
            with self.assertRaises(PermissionError):
                frames.dump_visual_case(
                    "t", "c", bytes(16), bytes(16), 2, 2, passed=True,
                    env={"IMPOSSIBLE_VISUAL_DUMP": "1", "IMPOSSIBLE_VISUAL_DIR": str(pub_dir)},
                )

            # 4. _swap_directory_fallback rollback on mid-swap OSError preserves previous readable release.
            tgt = td / "target_visual"
            src = td / "new_visual"
            tgt.mkdir()
            src.mkdir()
            (tgt / "index.html").write_text("previous-ok", encoding="utf-8")
            (src / "index.html").write_text("new-release", encoding="utf-8")
            orig_replace = os.replace
            calls = {"n": 0}

            def fail_second_replace(a, b):
                calls["n"] += 1
                if calls["n"] == 2:
                    raise OSError("simulated sharing violation")
                return orig_replace(a, b)

            with mock.patch.object(visual_page.os, "replace", side_effect=fail_second_replace):
                with self.assertRaises(OSError):
                    visual_page._swap_directory_fallback(tgt, src)
            self.assertEqual((tgt / "index.html").read_text(encoding="utf-8"), "previous-ok")

            # 5. recover_store cleans abandoned .visual.copy.* and restores orphaned .visual.backup.*.
            bdir = repo_a / "build" / ("windows" if os.name == "nt" else "linux")
            bdir.mkdir(parents=True)
            (bdir / ".visual.copy.123").mkdir()
            bak = bdir / ".visual.backup.123"
            bak.mkdir()
            (bak / "index.html").write_text("recovered-bak", encoding="utf-8")
            visual_page.recover_store(store, repo_a, build_dir=bdir)
            self.assertFalse((bdir / ".visual.copy.123").exists())
            self.assertEqual((bdir / "visual" / "index.html").read_text(encoding="utf-8"), "recovered-bak")

            # 6. Exact inventory rejects extra and duplicate entries.
            stg = td / "stg_exact"
            exp = {("t1", "c1")}
            _write_fake_visual_dump(stg, "rid-1", {("t1", "c1"), ("t1", "extra")})
            with self.assertRaises(visual_page.InfraFailureError):
                visual_page.validate_staged_visual_dump(stg, "rid-1", exp)

            # 8. Paginated fetch_green_runs reads page 2 when page 1 has 100 failed runs.
            page1 = {"workflow_runs": [{"id": i, "head_sha": f"f{i}", "head_branch": "main", "event": "push", "status": "completed", "conclusion": "failure"} for i in range(100)]}
            page2 = {"workflow_runs": [{"id": 200, "head_sha": "abc123", "head_branch": "main", "event": "push", "status": "completed", "conclusion": "success"}]}
            api_calls = []

            def fake_gh_api(cmd, **kw):
                api_calls.append(cmd)
                payload = page1 if cmd[-1].endswith("&page=1") else page2
                return subprocess.CompletedProcess(cmd, 0, json.dumps(payload), "")

            with mock.patch.object(visual_page.shutil, "which", return_value="/usr/bin/gh"), \
                 mock.patch.object(visual_page, "_run_tree_kill", side_effect=fake_gh_api):
                fetched = visual_page.fetch_green_runs("owner/repo", max_pages=3)
            self.assertEqual(len(api_calls), 2)
            sha_p, rid_p = visual_page.select_newest_green_commit(fetched, ["abc123"])
            self.assertEqual((sha_p, rid_p), ("abc123", 200))

            # 9. --strict-exit returns 2 on unchanged already-published FAIL release.
            with mock.patch.object(
                visual_page,
                "update_visual_page",
                return_value={"action": "up_to_date", "status": "FAIL", "commit": "abc"},
            ):
                rc_strict = visual_page.main(["update", "--strict-exit", "--quiet"])
            self.assertEqual(rc_strict, 2)

    def test_completion_gaps_disk_full_partial_copy_availability_minimal_env_and_custom_store(self):
        """Covers disk-full/partial-copy rollback, auth/network/no-green/refresh-fail status+recovery, minimal cron env, and custom --store restore after clean."""
        with tempfile.TemporaryDirectory(prefix="vp_comp_") as td:
            td = Path(td)
            origin, seed, work, shas = _init_origin_and_worktree(td)
            c1, c2, c3 = shas
            custom_store = td / "custom-store"
            bdir = work / "build" / ("windows" if os.name == "nt" else "linux")
            ptr_file = td / "repo.store-path"

            with mock.patch.object(visual_page, "_store_pointer_path", return_value=ptr_file):
                # 1. First-run / no-green commit -> status reports unhealthy + no_green_commit.
                r0 = visual_page.update_visual_page(
                    work, store=custom_store, build_dir=bdir, use_bosun=False,
                    fetch_runs_fn=lambda _s: [], run_tests_fn=lambda *a, **k: (0, ""),
                    remote_url=str(origin), skip_host_check=True,
                )
                self.assertEqual(r0["action"], "no_green_commit")
                st0 = visual_page.get_status(work, store=custom_store, build_dir=bdir, read_crontab_fn=lambda: "")
                self.assertFalse(st0["healthy"])
                self.assertEqual(st0["state"]["last_outcome"], "no_green_commit")

                # 2. Publish c3 cleanly into custom_store (recording pointer file).
                def runs_c3(_s):
                    return [{"databaseId": 30, "headSha": c3, "headBranch": "main", "event": "push", "status": "completed", "conclusion": "success"}]

                def runner_ok(checkout, _iso_build, staging_dir, run_id, *, use_bosun=True):
                    _write_fake_visual_dump(staging_dir, run_id, visual_page.expected_visual_cases(checkout))
                    return 0, "OK"

                res_ok = visual_page.update_visual_page(
                    work, store=custom_store, build_dir=bdir, use_bosun=False,
                    fetch_runs_fn=runs_c3, run_tests_fn=runner_ok,
                    remote_url=str(origin), skip_host_check=True,
                )
                self.assertEqual(res_ok["action"], "published")
                idx_path = bdir / "visual" / "index.html"
                self.assertIn(c3[:7], idx_path.read_text(encoding="utf-8"))

                # 3. Custom --store automatic restoration after cleaning build/<host> WITHOUT IMPOSSIBLE_VISUAL_STORE!
                shutil.rmtree(bdir)
                with mock.patch.dict(os.environ, {}, clear=False):
                    os.environ.pop("IMPOSSIBLE_VISUAL_STORE", None)
                    self.assertTrue(visual_page.restore_link_if_available(work, bdir))
                self.assertIn(c3[:7], idx_path.read_text(encoding="utf-8"))

                # 4. GitHub auth failure & network failure preserve previous release, mark unhealthy, then recover!
                for err_msg in ("gh api failed: 401 Bad credentials", "network unreachable: dial tcp timeout"):
                    with self.assertRaises(visual_page.InfraFailureError):
                        visual_page.update_visual_page(
                            work, store=custom_store, build_dir=bdir, use_bosun=False,
                            fetch_runs_fn=lambda _s, m=err_msg: (_ for _ in ()).throw(visual_page.InfraFailureError(m)),
                            run_tests_fn=runner_ok, remote_url=str(origin), skip_host_check=True,
                        )
                    st_err = visual_page.get_status(work, store=custom_store, build_dir=bdir, read_crontab_fn=lambda: "")
                    self.assertFalse(st_err["healthy"])
                    self.assertEqual(st_err["state"]["last_outcome"], "infra_error")
                    self.assertIn(err_msg, st_err["state"]["last_error"])
                    self.assertIn(c3[:7], idx_path.read_text(encoding="utf-8"))

                # Recovery poll restores healthy=True.
                visual_page.update_visual_page(
                    work, store=custom_store, build_dir=bdir, use_bosun=False,
                    fetch_runs_fn=runs_c3, run_tests_fn=runner_ok,
                    remote_url=str(origin), skip_host_check=True,
                )
                self.assertTrue(visual_page.get_status(work, store=custom_store, build_dir=bdir, read_crontab_fn=lambda: "")["healthy"])

                # 5. Failed metadata refresh (disk-full ENOSPC) preserves previous release, marks unhealthy, then recovers!
                (seed / "README.txt").write_text("v4-behind\n", encoding="utf-8")
                _git(seed, "add", ".")
                _git(seed, "commit", "-m", "v4")
                _git(seed, "push", "origin", "main")
                with mock.patch.object(
                    visual_page, "refresh_metadata_release", side_effect=OSError(errno.ENOSPC, "No space left on device")
                ):
                    with self.assertRaises(visual_page.InfraFailureError):
                        visual_page.update_visual_page(
                            work, store=custom_store, build_dir=bdir, use_bosun=False,
                            fetch_runs_fn=runs_c3, run_tests_fn=runner_ok,
                            remote_url=str(origin), skip_host_check=True,
                        )
                st_enospc = visual_page.get_status(work, store=custom_store, build_dir=bdir, read_crontab_fn=lambda: "")
                self.assertFalse(st_enospc["healthy"])
                self.assertIn("No space left on device", st_enospc["state"]["last_error"])
                self.assertIn(c3[:7], idx_path.read_text(encoding="utf-8"))

                # Subsequent poll recovers and publishes behind_main refresh.
                r_rec = visual_page.update_visual_page(
                    work, store=custom_store, build_dir=bdir, use_bosun=False,
                    fetch_runs_fn=runs_c3, run_tests_fn=runner_ok,
                    remote_url=str(origin), skip_host_check=True,
                )
                self.assertEqual(r_rec["action"], "metadata_refreshed")
                self.assertTrue(visual_page.get_status(work, store=custom_store, build_dir=bdir, read_crontab_fn=lambda: "")["healthy"])

                # 6. Disk-full / partial-copy fault during _swap_directory_fallback leaves partial .visual.copy.*,
                #    preserves previous build/<host>/visual, and production recover_store() cleans it before retry succeeds.
                fb_bdir = td / "fb_build"
                fb_bdir.mkdir()
                tgt = fb_bdir / "visual"
                src = td / "swap_src"
                tgt.mkdir()
                src.mkdir()
                (tgt / "index.html").write_text("stable-page", encoding="utf-8")
                (src / "index.html").write_text("new-page", encoding="utf-8")

                def partial_copy_enospc(s, d, *a, **k):
                    Path(d).mkdir(parents=True, exist_ok=True)
                    (Path(d) / "partial.tmp").write_bytes(b"half")
                    raise OSError(errno.ENOSPC, "No space left on device")

                with mock.patch.object(visual_page.shutil, "copytree", side_effect=partial_copy_enospc):
                    with self.assertRaises(OSError):
                        visual_page._swap_directory_fallback(tgt, src)
                self.assertEqual((tgt / "index.html").read_text(encoding="utf-8"), "stable-page")
                self.assertTrue(list(fb_bdir.glob(".visual.copy.*")))
                # Production recover_store cleans the abandoned partial copy, then retry succeeds!
                visual_page.recover_store(custom_store, work, build_dir=fb_bdir)
                self.assertFalse(list(fb_bdir.glob(".visual.copy.*")))
                visual_page._swap_directory_fallback(tgt, src)
                self.assertEqual((tgt / "index.html").read_text(encoding="utf-8"), "new-page")

        # 7. Minimal-environment cron execution proof: execute the ACTUAL generated cron command from
        #    build_cron_block() via /bin/sh -c with minimal HOME-only env (relying on cron's embedded PATH).
        if os.name != "nt":
            cron_path = visual_page._cron_path_value()
            min_env = {"HOME": os.environ.get("HOME", ""), "PATH": "/usr/bin:/bin"}
            self.assertTrue(bool(shutil.which("git", path=cron_path)))
            if shutil.which("gh"):
                self.assertTrue(bool(shutil.which("gh", path=cron_path)))
            if visual_page.resolve_bosun():
                self.assertTrue(bool(visual_page.resolve_bosun({"HOME": min_env["HOME"], "PATH": cron_path})))
            if visual_page.is_wsl_with_windows_interop():
                self.assertTrue(bool(shutil.which("python.exe", path=cron_path)))
            with tempfile.TemporaryDirectory(prefix="vp_cron_min_") as ctd:
                ctd_p = Path(ctd)
                cron_store = ctd_p / "store"
                cron_store.mkdir()
                block = visual_page.build_cron_block(ROOT, cron_store)
                cron_lines = [ln for ln in block.splitlines() if ln and not ln.startswith("#")]
                self.assertEqual(len(cron_lines), 1)
                # Strip the 5 cron schedule fields to execute the exact generated shell command.
                parts = cron_lines[0].split(None, 5)
                self.assertEqual(len(parts), 6)
                # Point update at a status-only or dry probe via --help/status with the exact embedded PATH,
                # and also invoke the exact generated update command (which exits cleanly with status recorded).
                shell_cmd = parts[5]
                cp = subprocess.run(
                    ["/bin/sh", "-c", shell_cmd.replace(" update --quiet ", " status --json ")],
                    env=min_env,
                    capture_output=True,
                    text=True,
                    timeout=30,
                )
                self.assertIn(cp.returncode, (0, 1), cp.stderr)
                log_text = (cron_store / "update.log").read_text(encoding="utf-8")
                parsed = json.loads(log_text)
                self.assertIn("healthy", parsed)

    def test_wsl_publishes_real_directory_skips_unchanged_and_opens_from_windows(self):
        """On WSL, build/linux/visual is a real directory with real files, copies only on marker change, and opens from Windows."""
        if os.name == "nt":
            self.skipTest("WSL-specific publish and \\\\wsl.localhost interop test")
        with tempfile.TemporaryDirectory(prefix="vp_wsl_dir_") as td:
            td = Path(td)
            fake_repo = td / "repo"
            fake_repo.mkdir()
            bdir = fake_repo / "build" / "linux"
            bdir.mkdir(parents=True)
            store = visual_page.validate_store_root(td / "store", fake_repo)

            # Seed release 1 with a real PNG and index.html, and plant a legacy symlink at build/linux/visual.
            stg1 = store / "staging" / "rel-wsl-1"
            stg1.mkdir(parents=True)
            frames.dump_visual_case(
                "test_buttons_match_real_winui", "btn_ok", bytes([10, 20, 30, 255] * 4),
                bytes([10, 20, 30, 255] * 4), 2, 2, passed=True,
                env={"IMPOSSIBLE_VISUAL_DUMP": "1", "IMPOSSIBLE_VISUAL_DIR": str(stg1), "IMPOSSIBLE_VISUAL_DUMP_RUN_ID": "rel-wsl-1"},
            )
            frames.render_visual_index(stg1, meta={"commit": "a" * 40, "commit_short": "aaaaaaa", "overall_status": "PASS"})
            target = bdir / "visual"
            os.symlink(os.path.relpath(str(store / "current"), str(bdir)), target)
            self.assertTrue(target.is_symlink())

            with mock.patch.object(visual_page, "is_wsl_with_windows_interop", return_value=True):
                visual_page.promote_staged_release(store, stg1, "rel-wsl-1", fake_repo, build_dir=bdir)
                self.assertFalse(target.is_symlink(), "WSL visual target must be a real directory, not a symlink")
                self.assertTrue(target.is_dir())
                self.assertTrue((target / "index.html").is_file())
                self.assertFalse((target / "index.html").is_symlink())
                self.assertEqual((target / visual_page.PUBLISHED_MARKER).read_text(encoding="utf-8").strip(), "rel-wsl-1")

                # Unchanged PUBLISHED_MARKER must copy nothing on repeated ensure_visual_link calls.
                with mock.patch.object(visual_page, "_swap_directory_fallback") as spy_swap:
                    self.assertTrue(visual_page.ensure_visual_link(store, fake_repo, build_dir=bdir))
                    spy_swap.assert_not_called()

                # New release with new PUBLISHED_MARKER must swap in the updated real directory.
                stg2 = store / "staging" / "rel-wsl-2"
                stg2.mkdir(parents=True)
                frames.dump_visual_case(
                    "test_buttons_match_real_winui", "btn_ok", bytes([40, 50, 60, 255] * 4),
                    bytes([40, 50, 60, 255] * 4), 2, 2, passed=True,
                    env={"IMPOSSIBLE_VISUAL_DUMP": "1", "IMPOSSIBLE_VISUAL_DIR": str(stg2), "IMPOSSIBLE_VISUAL_DUMP_RUN_ID": "rel-wsl-2"},
                )
                frames.render_visual_index(stg2, meta={"commit": "b" * 40, "commit_short": "bbbbbbb", "overall_status": "PASS"})
                visual_page.promote_staged_release(store, stg2, "rel-wsl-2", fake_repo, build_dir=bdir)
                self.assertFalse(target.is_symlink())
                self.assertEqual((target / visual_page.PUBLISHED_MARKER).read_text(encoding="utf-8").strip(), "rel-wsl-2")
                self.assertIn("bbbbbbb", (target / "index.html").read_text(encoding="utf-8"))

            # On a real WSL host, verify Windows python.exe opens index.html and every image over \\wsl.localhost.
            if visual_page.is_wsl_with_windows_interop():
                win_index = subprocess.check_output(["wslpath", "-w", str(target / "index.html")], text=True).strip()
                self.assertTrue(
                    win_index.lower().startswith("\\\\wsl"),
                    f"expected \\\\wsl.localhost path from wslpath -w, got {win_index!r}",
                )
                py_check = (
                    "import os, re, sys; "
                    "p = sys.argv[1]; "
                    "assert os.path.isfile(p), f'missing {p}'; "
                    "html = open(p, encoding='utf-8').read(); "
                    "imgs = re.findall(r'<img[^>]+src=[\"\\']([^\"\\']+)[\"\\']', html); "
                    "assert len(imgs) >= 3, f'expected images in {p}, got {imgs}'; "
                    "base = os.path.dirname(p); "
                    "missing = [i for i in imgs if not os.path.isfile(os.path.join(base, i)) or os.path.getsize(os.path.join(base, i)) == 0]; "
                    "assert not missing, f'unreadable images from Windows: {missing}'; "
                    "print(f'OK {len(imgs)} images')"
                )
                cp = subprocess.run(
                    ["python.exe", "-c", py_check, win_index],
                    stdin=subprocess.DEVNULL,
                    capture_output=True,
                    text=True,
                    timeout=30,
                )
                self.assertEqual(cp.returncode, 0, f"Windows interop failed on {win_index}: {cp.stdout}\n{cp.stderr}")
                self.assertIn("OK ", cp.stdout)

    def test_pending_control_assets_are_eligible_for_publication(self):
        with mock.patch.object(sys, "path", [str(ROOT / "reference"), *sys.path]):
            import run as ref
        for cid, spec in ref.load_case_specs(ref.CASES_DIR / "controls.json").items():
            with self.subTest(case=cid):
                ref.check_no_prohibited_assets(spec)

    def test_update_store_refuses_removed_pending_spec_and_recovers(self):
        with mock.patch.object(sys, "path", [str(ROOT / "reference"), *sys.path]):
            import run as ref
        # A compiled-template case follows the full publish path without needing a desktop.
        case = dict(id="mc-wrap", control="WrapPanel", expected_elements=2, expected_states=0, expected_setters=3)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            cases = root / "cases"
            cases.mkdir()
            pending = cases / "pending.json"
            original = json.dumps({"pending_store_capture": True, "cases": [case]})
            pending.write_text(original, encoding="utf-8")
            store = root / "store"
            args = ["--update-store", "--out", str(root / "out")]
            with mock.patch.object(ref, "STORE", store), mock.patch.object(ref, "CASES_DIR", cases), \
                 mock.patch.object(ref, "host_temp_root", return_value=root), \
                 mock.patch.object(ref, "build_reference", return_value="unused") as build:
                build.side_effect = lambda _: pending.unlink()
                with self.assertRaisesRegex(ValueError, "pending inventory changed"):
                    ref.main(args)
                self.assertFalse((store / "cases.json").exists())
                pending.write_text(original, encoding="utf-8")
                build.side_effect = None
                self.assertEqual(ref.main(args), 0)
                self.assertNotIn("pending_store_capture", json.loads(pending.read_text(encoding="utf-8")))
                ref.validate_store_dir(store, ref.load_case_specs(cases, include_pending=False))

    def test_update_store_transaction_retries(self):
        with mock.patch.object(sys, "path", [str(ROOT / "reference"), *sys.path]):
            import run as ref
        case = dict(control="WrapPanel", expected_elements=2, expected_states=0, expected_setters=3)
        for fault in ("second-spec", "first-store", "between-renames", "manifest-read", "journal-read"):
            with self.subTest(fault=fault), tempfile.TemporaryDirectory() as td:
                root = Path(td)
                cases = root / "cases"
                cases.mkdir()
                store = root / "store"
                index = store / "cases.json"
                backup = root / ".store.backup"
                journal = ref._pending_journal_path(store)
                args = ["--update-store", "--out", str(root / "out")]
                # The compiled-template store intentionally lacks legacy raster frames.
                # Only the explicit skip should allow a replacement of this baseline.
                publish = [*args, "--skip-baseline"]
                with mock.patch.object(ref, "STORE", store), mock.patch.object(ref, "CASES_DIR", cases), \
                     mock.patch.object(ref, "host_temp_root", return_value=root), \
                     mock.patch.object(ref, "build_reference", return_value="unused"):
                    if fault != "first-store":
                        (cases / "old.json").write_text(json.dumps({"cases": [dict(case, id="old")]}), encoding="utf-8")
                        self.assertEqual(ref.main(args), 0)
                        previous = index.read_bytes()
                    specs = {}
                    for name in ("a", "b"):
                        path = cases / f"{name}.json"
                        specs[path] = json.dumps({"pending_store_capture": True, "cases": [dict(case, id=name)]})
                        path.write_text(specs[path], encoding="utf-8")
                    a, b = specs
                    replace, rename = os.replace, Path.rename

                    def interrupt_rename(src, dst):
                        if dst == store:
                            self.assertTrue(backup.is_dir())
                            raise KeyboardInterrupt
                        return rename(src, dst)

                    def interrupt_replace(src, dst):
                        if dst == b:
                            self.assertNotIn("pending_store_capture", json.loads(a.read_bytes()))
                            self.assertEqual(len(json.loads(index.read_bytes())["cases"]), len(specs) + int(backup.exists()))
                            if fault in ("second-spec", "first-store"):
                                raise PermissionError("second pending file busy")
                            raise KeyboardInterrupt
                        return replace(src, dst)

                    if fault == "between-renames":
                        with mock.patch.object(Path, "rename", interrupt_rename), self.assertRaises(KeyboardInterrupt):
                            ref.main(publish)
                        self.assertFalse(store.exists())
                        with self.assertRaisesRegex(ValueError, "baseline store missing"):
                            ref.main(args)
                        self.assertEqual(index.read_bytes(), previous)
                    elif fault in ("second-spec", "first-store"):
                        with mock.patch.object(os, "replace", interrupt_replace), self.assertRaisesRegex(PermissionError, "busy"):
                            ref.main(publish)
                        if fault == "first-store":
                            self.assertFalse(store.exists())
                        else:
                            self.assertEqual(index.read_bytes(), previous)
                    else:
                        with mock.patch.object(os, "replace", interrupt_replace), self.assertRaises(KeyboardInterrupt):
                            ref.main(publish)
                        before = {p: p.read_bytes() for p in root.rglob("*") if p.is_file()}
                        blocked = index if fault == "manifest-read" else journal
                        original_open = Path.open

                        def busy(path, *args, **kwargs):
                            if path == blocked:
                                raise PermissionError("temporarily denied")
                            return original_open(path, *args, **kwargs)

                        with mock.patch.object(Path, "open", busy), self.assertRaisesRegex(PermissionError, "temporarily denied"):
                            ref.main(args)
                        self.assertEqual({p: p.read_bytes() for p in root.rglob("*") if p.is_file()}, before)
                        with self.assertRaisesRegex(ValueError, "baseline store missing"):
                            ref.main(args)
                    if fault in ("between-renames", "second-spec", "first-store"):
                        self.assertEqual({p: p.read_text(encoding="utf-8") for p in specs}, specs)
                    else:
                        ref.validate_store_dir(store, ref.load_case_specs(cases, include_pending=False))
                    self.assertFalse(journal.exists())
                    self.assertFalse(backup.exists())
                    self.assertFalse(list(cases.glob(".*.pending-*")))
                    self.assertEqual(ref.main(publish), 0)
                    for path in specs:
                        self.assertNotIn("pending_store_capture", json.loads(path.read_bytes()))
                    ref.validate_store_dir(store, ref.load_case_specs(cases, include_pending=False))

    def test_s39_full_inventory_png_integrity_pending_recovery_and_run_id_refresh(self):
        """D07 T01 s39: 100% stored inventory, non-raster fallback handling, full PNG decode & dim check, pending recovery, and ci_run_id refresh."""
        # 1. Every stored raster case in tests/reference/cases.json + 3 rounded clips appears in expected_visual_cases(ROOT).
        expected_real = visual_page.expected_visual_cases(ROOT)
        stored_manifest = json.loads((ROOT / "tests" / "reference" / "cases.json").read_text(encoding="utf-8"))
        stored_raster_ids = {c["id"] for c in stored_manifest["cases"] if c.get("file") and c.get("basis") != "compiled-template"}
        expected_case_names = {cn for (_tn, cn) in expected_real}
        self.assertGreaterEqual(len(stored_raster_ids), 36)
        self.assertTrue(stored_raster_ids.issubset(expected_case_names), f"omitted stored cases: {stored_raster_ids - expected_case_names}")
        self.assertEqual(len(expected_real), len(stored_raster_ids) + 3)

        # 2. Synthetic stored control cases automatically appear in expected_visual_cases; non-raster fallbacks are accounted for without fabricating PNGs.
        with tempfile.TemporaryDirectory(prefix="vp_s39_") as td:
            td = Path(td)
            fake_co = td / "co"
            (fake_co / "tests" / "reference").mkdir(parents=True)
            syn_manifest = {
                "cases": [
                    {"id": "tooltip-Opened-Dark-100", "control": "ToolTip", "theme": "Dark", "width": 200, "height": 80, "file": "tooltip-Opened-Dark-100.bgra"},
                    {"id": "popup-Surface-Dark-100", "control": "Border", "case_group": "popup", "theme": "Dark", "width": 200, "height": 100, "file": "popup-Surface-Dark-100.bgra"},
                    {"id": "fallback-Only-Template", "control": "FutureControl", "basis": "compiled-template"},
                ]
            }
            (fake_co / "tests" / "reference" / "cases.json").write_text(json.dumps(syn_manifest), encoding="utf-8")
            syn_exp = visual_page.expected_visual_cases(fake_co)
            self.assertEqual(syn_exp[("test_all_stored_controls_match_winui", "tooltip-Opened-Dark-100")], (200, 80))
            self.assertEqual(syn_exp[("test_all_stored_controls_match_winui", "popup-Surface-Dark-100")], (200, 100))
            self.assertNotIn(("test_all_stored_controls_match_winui", "fallback-Only-Template"), syn_exp)

            # 3. Corrupted PNG (8-byte signature only) and identically mis-sized valid PNG triplets must fail validate_staged_visual_dump.
            stg_bad = td / "stg_bad"
            _write_fake_visual_dump(stg_bad, "r-png", {("t1", "c1"): (16, 8)})
            # Valid 16x8 passes:
            visual_page.validate_staged_visual_dump(stg_bad, "r-png", {("t1", "c1"): (16, 8)})
            # Identically mis-sized (valid 16x8 PNGs when expected is 32x16) MUST fail:
            with self.assertRaises(visual_page.InfraFailureError):
                visual_page.validate_staged_visual_dump(stg_bad, "r-png", {("t1", "c1"): (32, 16)})
            # Truncated 8-byte PNG signature only MUST fail:
            png_ours = next(stg_bad.rglob("ours.png"))
            png_ours.write_bytes(b"\x89PNG\r\n\x1a\n")
            with self.assertRaises(visual_page.InfraFailureError):
                visual_page.validate_staged_visual_dump(stg_bad, "r-png", {("t1", "c1"): (16, 8)})
            # Valid CRCs + zlib but invalid scanline filter byte 5 MUST fail:
            import struct as _st, zlib as _zl
            def _png_chunk(ctype, payload):
                return _st.pack(">I", len(payload)) + ctype + payload + _st.pack(">I", _zl.crc32(ctype + payload) & 0xFFFFFFFF)
            bad_filt_png = (
                b"\x89PNG\r\n\x1a\n"
                + _png_chunk(b"IHDR", _st.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
                + _png_chunk(b"IDAT", _zl.compress(bytes([5, 0, 0, 0, 255])))
                + _png_chunk(b"IEND", b"")
            )
            bad_f_path = td / "bad_filter.png"
            bad_f_path.write_bytes(bad_filt_png)
            with self.assertRaises(visual_page.InfraFailureError):
                visual_page._verify_png_file(bad_f_path, expected_dims=(1, 1))

            # 4. Multi-file recoverable pending_store_capture transaction in reference/run.py:
            #    edited/removed spec refusal, failure on 2nd of 2 files rollback, pre-swap/mid-swap/post-swap recovery.
            sys.path.insert(0, str(ROOT / "reference"))
            import run as ref_run
            cdir = td / "cases"
            cdir.mkdir()
            case_a = {"id": "c-pend-a", "control": "Button", "theme": "Dark"}
            case_b = {"id": "c-pend-b", "control": "ToolTip", "theme": "Light"}
            pa = cdir / "pending_a.json"
            pb = cdir / "pending_b.json"
            pa.write_text(json.dumps({"pending_store_capture": True, "cases": [case_a]}), encoding="utf-8")
            pb.write_text(json.dumps({"pending_store_capture": True, "cases": [case_b]}), encoding="utf-8")
            sdir = td / "ref_store"
            sdir.mkdir()
            old_manifest_bytes = b'{"version": 1, "gen": "old", "cases": []}\n'
            new_manifest_bytes = b'{"version": 1, "gen": "new", "cases": []}\n'
            (sdir / "cases.json").write_bytes(old_manifest_bytes)
            (sdir / ref_run.STORE_MARKER).write_text("impossible-sdk-reference-store\n", encoding="utf-8")
            new_msha = hashlib.sha256(new_manifest_bytes).hexdigest()

            expected_specs = {"c-pend-a": case_a, "c-pend-b": case_b}
            # 4a. Modified spec on disk during capture MUST be refused:
            with self.assertRaises(ValueError):
                ref_run._stage_pending_spec_clears(cdir, {"c-pend-a": {**case_a, "theme": "Light"}, "c-pend-b": case_b}, sdir, expected_pending_ids={"c-pend-a", "c-pend-b"})
            # 4b. Removed pending case/file mid-capture MUST be refused:
            with self.assertRaises(ValueError):
                ref_run._stage_pending_spec_clears(cdir, expected_specs, sdir, expected_pending_ids={"c-pend-a", "c-pend-b", "c-pend-removed"})

            # 4c. test_update_store_transaction_retries exercises the second-file failure through main.

            # 4d. Interruption BEFORE store swap (old cases.json still in place): recovery MUST NOT clear pending flags!
            entries_pre = ref_run._stage_pending_spec_clears(cdir, expected_specs, sdir, expected_pending_ids={"c-pend-a", "c-pend-b"})
            ref_run._write_pending_journal(entries_pre, sdir, store_manifest_sha256=new_msha)
            self.assertTrue(ref_run.recover_pending_spec_commit(sdir))
            self.assertTrue(json.loads(pa.read_text(encoding="utf-8")).get("pending_store_capture"))
            self.assertTrue(json.loads(pb.read_text(encoding="utf-8")).get("pending_store_capture"))

            # 4e. Interruption BETWEEN store.rename(backup) and stage.rename(store): recovery restores backup -> store!
            bak_store = td / ".ref_store.backup"
            entries_mid = ref_run._stage_pending_spec_clears(cdir, expected_specs, sdir, expected_pending_ids={"c-pend-a", "c-pend-b"})
            ref_run._write_pending_journal(entries_mid, sdir, store_manifest_sha256=new_msha, backup_store=bak_store)
            sdir.rename(bak_store)
            self.assertFalse(sdir.exists())
            self.assertTrue(ref_run.recover_pending_spec_commit(sdir))
            self.assertTrue((sdir / "cases.json").is_file())
            self.assertEqual((sdir / "cases.json").read_bytes(), old_manifest_bytes)
            self.assertTrue(json.loads(pa.read_text(encoding="utf-8")).get("pending_store_capture"))

            # 4f. Interruption AFTER store swap (new cases.json matches store_manifest_sha256): forward recovery clears both files!
            entries_post = ref_run._stage_pending_spec_clears(cdir, expected_specs, sdir, expected_pending_ids={"c-pend-a", "c-pend-b"})
            ref_run._write_pending_journal(entries_post, sdir, store_manifest_sha256=new_msha)
            (sdir / "cases.json").write_bytes(new_manifest_bytes)
            self.assertTrue(ref_run.recover_pending_spec_commit(sdir))
            self.assertNotIn("pending_store_capture", json.loads(pa.read_text(encoding="utf-8")))
            self.assertNotIn("pending_store_capture", json.loads(pb.read_text(encoding="utf-8")))
            self.assertFalse(ref_run._pending_journal_path(sdir).exists())

            # 5. Same-commit, different ci_run_id refreshes published manifest meta.ci_run_id.
            fake_repo = td / "repo_runid"
            fake_repo.mkdir()
            bdir = fake_repo / "build" / ("windows" if os.name == "nt" else "linux")
            vstore = visual_page.validate_store_root(td / "vstore", fake_repo)
            stg = vstore / "staging" / "r-init"
            stg.mkdir(parents=True)
            frames.render_visual_index(stg, meta={
                "commit": "c" * 40, "commit_short": "ccccccc", "overall_status": "PASS",
                "main_sha": "c" * 40, "main_short": "ccccccc", "behind_main": False, "ci_run_id": 1001,
            })
            visual_page.promote_staged_release(vstore, stg, "r-init", fake_repo, build_dir=bdir)
            refreshed = visual_page.refresh_metadata_release(vstore, fake_repo, main_sha="c" * 40, ci_run_id=2002, build_dir=bdir)
            self.assertIsNotNone(refreshed)
            pub_meta = visual_page.read_published_meta(vstore)
            self.assertEqual(pub_meta["ci_run_id"], 2002)


if __name__ == "__main__":
    unittest.main()
