"""SDK Studio's commands, each against fixtures: a small OS checkout, a built sample, recorded CI responses."""
import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import unittest
from pathlib import Path
from unittest import mock

STUDIO = Path(__file__).resolve().parents[1]
ROOT = STUDIO.parents[1]
FIXTURES = Path(__file__).resolve().parent / "fixtures"
sys.path.insert(0, str(STUDIO))
sys.path.insert(0, str(ROOT / "tools"))

import changed  # noqa: E402
import ci  # noqa: E402
import common  # noqa: E402
import doctor  # noqa: E402
import imports  # noqa: E402
import needs  # noqa: E402
import ospin  # noqa: E402
import plan  # noqa: E402
import serve  # noqa: E402
import studio  # noqa: E402
import sync  # noqa: E402

S = common.SIGN
NEEDS_DOC = "todo/10-platform-services/TODO-13-program-needs.md"
TIERS = {"about": "test", "tiers": [
    {"tier": 0, "name": "Console", "functions": {"kernel32.dll": ["ExitProcess", "WriteFile", "FlsAlloc", "Sleep"]}},
    {"tier": 1, "name": "Window", "functions": {"user32.dll": ["CreateWindowExW", "ShowWindow"]}},
]}
ROADMAP = f"""# TODO-13

## Implementation Order

| Order | Deliverable                  | Depends On | Status |
| :---: | ---------------------------- | ---------- | :----: |
|   1   | {S}1 Tier 0 functions: console | --         |  [x]   |
|   2   | {S}2 Tier 1 functions: window  | {S}1       |  [ ]   |
|  10   | {S}10 1 more function of tier 0 | --         |  [ ]   |

## 1. Tier 0 Functions: Console

- [x] `kernel32.dll`: `ExitProcess`, `WriteFile` act as on Windows
- [ ] Commit: `"win32: tier 0"`

```
- [x] `kernel32.dll`: `Sleep` is only an example inside a fence
```

## 2. Tier 1 Functions: Window

- [/] `user32.dll`: `CreateWindowExW` acts as on Windows

## 10. 1 more function of tier 0

- [ ] `FlsAlloc` of `kernel32.dll` acts as on Windows, whichever section builds it
"""


def make_os(base):
    """A small Impossible OS checkout: its ledger, one needs roadmap file and scripts/imports.py."""
    os_root = Path(base) / "impossible-os"
    (os_root / "scripts").mkdir(parents=True)
    (os_root / "scripts/imports.py").write_text("# stand-in\n", encoding="utf-8")
    doc = os_root / NEEDS_DOC
    doc.parent.mkdir(parents=True)
    doc.write_text(ROADMAP, encoding="utf-8")
    ledger = {"schema": 1, "sources": {}, "needs": [
        {"id": "impossible-sdk-tier-0", "source": "impossible-sdk", "what": "t0", "section": f"{NEEDS_DOC} {S}1"},
        {"id": "impossible-sdk-tier-1", "source": "impossible-sdk", "what": "t1", "section": f"{NEEDS_DOC} {S}2"},
        {"id": "impossible-sdk-tier-0-flsalloc", "source": "impossible-sdk", "what": "1", "section": f"{NEEDS_DOC} {S}10"},
        {"id": "other-need", "source": "app", "what": "x", "section": f"{NEEDS_DOC} {S}2"},
    ]}
    (os_root / "todo/imports.json").write_text(json.dumps(ledger), encoding="utf-8")
    return os_root


def make_sdk(base):
    sdk = Path(base) / "sdk"
    (sdk / "abi").mkdir(parents=True)
    (sdk / "abi/tiers.json").write_text(json.dumps(TIERS), encoding="utf-8")
    return sdk


class Workspace(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)


class FindOs(Workspace):
    def test_an_explicit_path_wins_and_must_be_an_os_checkout(self):
        os_root = make_os(self.base)
        self.assertEqual(common.find_os(str(os_root), root=self.base / "nowhere", env={})[0], os_root.resolve())
        with self.assertRaisesRegex(common.StudioError, "not an Impossible OS checkout"):
            common.find_os(str(self.base), root=self.base, env={})

    def test_the_environment_then_nearby_folders_are_tried(self):
        os_root = make_os(self.base)
        self.assertEqual(common.find_os(root=self.base / "x", env={"IMPOSSIBLE_OS": str(os_root)})[1], "IMPOSSIBLE_OS")
        inside = os_root / "SDK"
        inside.mkdir()
        self.assertEqual(common.find_os(root=inside, env={}), (os_root.resolve(), "the folder holding the SDK"))
        beside = self.base / "SDK"
        beside.mkdir()
        self.assertEqual(common.find_os(root=beside, env={}), (os_root.resolve(), "beside the SDK"))

    def test_nothing_found_says_how_to_name_it(self):
        lone = self.base / "lone" / "SDK"
        lone.mkdir(parents=True)
        with self.assertRaisesRegex(common.StudioError, "pass --os PATH"):
            common.find_os(root=lone, env={})


class Needs(Workspace):
    def test_each_function_is_mapped_to_the_section_that_names_it(self):
        rep = needs.report(make_os(self.base), make_sdk(self.base))
        by = {f["function"]: f for f in rep["functions"]}
        self.assertEqual((rep["total"], rep["done"], rep["open"], rep["unmapped"]), (6, 2, 2, 2))
        self.assertEqual(by["ExitProcess"]["state"], "done")
        self.assertEqual(by["ExitProcess"]["sections"][0]["section_status"], "[x]")
        self.assertEqual(by["FlsAlloc"]["state"], "open")
        self.assertEqual(by["FlsAlloc"]["sections"][0]["section"], f"{NEEDS_DOC} {S}10")
        self.assertEqual(by["CreateWindowExW"]["sections"][0]["item"], "partial")
        self.assertEqual(by["CreateWindowExW"]["state"], "open")

    def test_a_name_inside_a_code_fence_or_another_tier_does_not_count(self):
        rep = needs.report(make_os(self.base), make_sdk(self.base))
        by = {f["function"]: f for f in rep["functions"]}
        self.assertEqual(by["Sleep"]["state"], "unmapped")
        self.assertEqual(by["ShowWindow"]["state"], "unmapped")
        self.assertIn("kernel32.dll!Sleep  unmapped", needs.text(rep))

    def test_the_real_tier_list_is_reported_whole(self):
        rep = needs.report(make_os(self.base))
        total = sum(len(n) for t in json.loads((ROOT / "abi/tiers.json").read_text(encoding="utf-8"))["tiers"]
                    for n in t["functions"].values())
        self.assertEqual(rep["total"], total)
        self.assertEqual(rep["done"] + rep["open"] + rep["unmapped"], total)

    def test_a_ledger_naming_a_missing_file_is_refused(self):
        os_root = make_os(self.base)
        (os_root / NEEDS_DOC).unlink()
        with self.assertRaisesRegex(common.StudioError, "not in"):
            needs.report(os_root, make_sdk(self.base))

    def test_the_command_prints_json_and_strict_fails_on_unmapped(self):
        os_root = make_os(self.base)
        small = [(t["tier"], t["name"], dll, fn) for t in TIERS["tiers"] for dll, names in t["functions"].items()
                 for fn in names]
        with mock.patch.object(needs, "tier_functions", lambda sdk_root=None: small):
            with contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(studio.main(["needs", "--os", str(os_root), "--json"]), 0)
            self.assertEqual(json.loads(out.getvalue())["total"], 6)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(studio.main(["needs", "--os", str(os_root), "--strict"]), 1)


class Imports(Workspace):
    sample = ROOT / "build" / ("windows" if os.name == "nt" else "linux") / "hello-console.exe"

    def test_a_built_sample_is_read_with_its_tier_and_os_state(self):
        if not self.sample.is_file():
            self.skipTest("the console sample is not built (python tools/build.py --no-test)")
        os_root = make_os(self.base)
        rep = imports.report(self.sample, os_root)
        self.assertEqual(rep["tier"], 0)
        self.assertEqual(rep["outside"], [])
        by = {r["function"]: r for r in rep["imports"]}
        self.assertEqual(by["ExitProcess"]["os"], "done")
        self.assertEqual(by["GetStdHandle"]["os"], "unmapped")
        self.assertFalse(rep["os_ready"])
        self.assertIn("needs tier 0", imports.text(rep))

    def test_without_an_os_checkout_only_tiers_are_reported(self):
        if not self.sample.is_file():
            self.skipTest("the console sample is not built")
        rep = imports.report(self.sample)
        self.assertFalse(rep["os_checked"])
        self.assertNotIn("OS:", imports.text(rep))

    def test_a_file_that_is_not_a_program_is_refused(self):
        bad = self.base / "not.exe"
        bad.write_bytes(b"hello")
        with self.assertRaisesRegex(common.StudioError, "cannot be read"):
            imports.report(bad)


class Plan(unittest.TestCase):
    rows = [{"ref": "D06 T01 §3", "title": "Hashes", "phase": 4, "order": 2, "needs": []},
            {"ref": "D01 T02 §13", "title": "Indic scripts", "phase": 3, "order": 9, "needs": ["windows-host"]}]

    def runner(self, calls):
        def run(cmd, **_):
            calls.append(cmd[3:])
            what = cmd[4]
            out = {"stats": {"total": 3, "verified": 1, "ready": 2, "blocked": 0},
                   "plan": {"phases": {"3": "All controls", "4": "Formats and services"}},
                   "ready": self.rows}[what]
            return subprocess.CompletedProcess(cmd, 0, json.dumps(out), "")
        return run

    def test_ready_rows_are_grouped_by_phase_for_this_machine(self):
        calls = []
        rep = plan.report(runner=self.runner(calls))
        self.assertIn(["query", "ready", "--have", "auto"], calls)
        out = plan.text(rep)
        self.assertLess(out.index("phase 3: All controls"), out.index("phase 4: Formats and services"))
        self.assertIn("[needs windows-host]", out)
        self.assertIn("2 buildable on this machine", out)

    def test_all_asks_for_every_ready_row(self):
        calls = []
        plan.report(every=True, runner=self.runner(calls))
        self.assertIn(["query", "ready"], calls)

    def test_a_failing_query_is_reported(self):
        failing = lambda cmd, **_: subprocess.CompletedProcess(cmd, 2, "", "graph fault")
        with self.assertRaisesRegex(common.StudioError, "graph fault"):
            plan.report(runner=failing)


class Ci(unittest.TestCase):
    runs = json.loads((FIXTURES / "ci-runs.json").read_text(encoding="utf-8"))
    jobs = json.loads((FIXTURES / "ci-jobs-failed.json").read_text(encoding="utf-8"))

    def fetch(self, url):
        return self.jobs if "/jobs" in url else self.runs

    def test_recorded_runs_are_read(self):
        got = ci.runs("o/r", fetch=self.fetch)
        self.assertEqual(len(got), len(self.runs["workflow_runs"]))
        self.assertEqual(got[0]["sha"], self.runs["workflow_runs"][0]["head_sha"][:8])

    def test_failed_jobs_name_their_failed_steps(self):
        failed = dict(ci.failures("o/r", 1, fetch=self.fetch))
        self.assertIn("Build and test", next(iter(v for k, v in failed.items() if k.startswith("build"))))
        self.assertNotIn("build (windows-latest, ~\\AppData\\Local\\ImpossibleSDK, 1/4)", failed)

    def test_a_failed_latest_run_is_expanded_and_errors_are_reported_per_repo(self):
        runs = {"workflow_runs": [dict(self.runs["workflow_runs"][0], conclusion="failure")]}
        fetch = lambda url: self.jobs if "/jobs" in url else runs

        def broken(url):
            raise common.StudioError("GitHub API rate limit reached")
        rep = ci.report([("fork", "a/b"), ("upstream", "c/d")], fetch=fetch)
        self.assertTrue(rep[0]["runs"][0]["failed"])
        self.assertIn("failed: live", ci.text(rep))
        rep = ci.report([("fork", None), ("upstream", "c/d")], fetch=broken)
        self.assertEqual(rep[0]["error"], "no GitHub remote")
        self.assertIn("rate limit", ci.text(rep))

    def test_remote_urls_name_their_repository(self):
        for url in ("https://github.com/SannyGrooves/ImpossibleSDK", "https://github.com/a/b.git",
                    "git@github.com:a/b.git"):
            self.assertIn(ci.repo_of(url), ("SannyGrooves/ImpossibleSDK", "a/b"))
        self.assertIsNone(ci.repo_of("https://example.com/a/b"))

    def test_a_token_is_sent_and_never_printed(self):
        seen = {}

        class Response(io.BytesIO):
            def __enter__(self):
                return self

            def __exit__(self, *a):
                return False

        def urlopen(request, timeout):
            seen.update(request.header_items())
            return Response(b"{}")
        with mock.patch("urllib.request.urlopen", urlopen), contextlib.redirect_stdout(io.StringIO()) as out:
            ci.fetch_json("https://api.github.com/x", env={"GITHUB_TOKEN": "secret-value"})
        self.assertEqual(seen.get("Authorization"), "Bearer secret-value")
        self.assertNotIn("secret-value", out.getvalue())


class Changed(Workspace):
    def setUp(self):
        super().setUp()
        tests = self.base / "tests"
        tests.mkdir()
        (tests / "test_ui.py").write_text('SOURCES = ["ui/controls/tooltip.c"]\n', encoding="utf-8")
        (tests / "test_file.py").write_text('# exercises file.c through im_write\n', encoding="utf-8")
        (tests / "test_site.py").write_text('# the site\n', encoding="utf-8")
        self.tests = tests

    def test_a_changed_source_chooses_the_modules_that_name_it(self):
        self.assertEqual(changed.modules_for(["ui/controls/tooltip.c"], self.tests), (["test_ui"], None))
        self.assertEqual(changed.modules_for(["src/file.c"], self.tests), (["test_file"], None))

    def test_a_changed_test_module_is_run(self):
        self.assertEqual(changed.modules_for(["tests/test_site.py"], self.tests)[0], ["test_site"])

    def test_shared_build_machinery_chooses_every_module(self):
        mods, why = changed.modules_for(["cmake/toolchain.cmake"], self.tests)
        self.assertEqual(mods, ["test_file", "test_site", "test_ui"])
        self.assertIn("shared", why)

    def test_an_unnamed_change_chooses_nothing_and_short_names_do_not_match_by_accident(self):
        self.assertEqual(changed.modules_for(["docs/notes.md", "ui/a.c"], self.tests)[0], [])

    def test_changed_files_include_untracked_ones(self):
        calls = []

        def git(*args):
            calls.append(args)
            out = "a.c\n" if args[0] == "diff" else "new.py\n"
            return subprocess.CompletedProcess(args, 0, out, "")
        self.assertEqual(changed.changed_files("main", git=git), ["a.c", "new.py"])
        self.assertEqual(calls[0], ("diff", "--name-only", "main"))


class Doctor(unittest.TestCase):
    def test_test_packages_must_match_ci(self):
        good = lambda name: doctor.TEST_PACKAGES[name]
        self.assertEqual(doctor.check_test_packages(version=good)[1], "ok")

        def missing(name):
            raise doctor.importlib.metadata.PackageNotFoundError(name)
        state = doctor.check_test_packages(version=missing)
        self.assertEqual(state[1], "fail")
        self.assertIn('"pillow==13.0.0"', state[3])

    def test_host_compiler_is_found_or_named(self):
        self.assertEqual(doctor.check_host_compiler(env={"CC": "x"}, which=lambda n: None)[2], "CC=x")
        self.assertEqual(doctor.check_host_compiler(env={}, which=lambda n: "/usr/bin/cc" if n == "cc" else None)[1], "ok")

    def test_remotes_flag_an_upstream_that_can_be_pushed(self):
        out = ("origin\thttps://github.com/me/ImpossibleSDK (fetch)\norigin\thttps://github.com/me/ImpossibleSDK (push)\n"
               "upstream\thttps://github.com/rizonesoft/ImpossibleSDK (fetch)\n"
               "upstream\thttps://github.com/rizonesoft/ImpossibleSDK (push)\n")
        got = dict((r[0], r) for r in doctor.check_remotes(git=lambda *a: subprocess.CompletedProcess(a, 0, out, "")))
        self.assertEqual(got["origin"][1], "ok")
        self.assertEqual(got["upstream"][1], "warn")
        self.assertIn("set-url --push", got["upstream"][3])

    def test_a_missing_identity_is_a_warning(self):
        none = lambda *a: subprocess.CompletedProcess(a, 1, "", "")
        self.assertEqual(doctor.check_identity(git=none)[1], "warn")
        some = lambda *a: subprocess.CompletedProcess(a, 0, "T\n", "")
        self.assertEqual(doctor.check_identity(git=some)[1], "ok")

    def test_a_missing_reviewer_is_a_warning_and_the_summary_counts(self):
        self.assertEqual(doctor.check_reviewer(which=lambda n: None)[1], "warn")
        out = doctor.text([("a", "ok", "fine", None), ("b", "fail", "broken", "fix it"), ("c", "warn", "meh", None)])
        self.assertIn("FAIL  b: broken", out)
        self.assertIn("fix: fix it", out)
        self.assertTrue(out.endswith("doctor: 3 checks, 1 failed, 1 warnings"))

    def test_the_toolchain_check_reads_bootstrap(self):
        ok = lambda *a, **k: subprocess.CompletedProcess(a, 0, "bootstrap: 4 tools verified\n", "")
        bad = lambda *a, **k: subprocess.CompletedProcess(a, 1, "", "bootstrap: cmake missing\n")
        self.assertEqual(doctor.check_toolchain(runner=ok)[1:3], ("ok", "4 tools verified"))
        self.assertEqual(doctor.check_toolchain(runner=bad)[1], "fail")


class FakeGit:
    """git answers keyed by the first arguments; every call is recorded. An identity is set unless overridden."""

    def __init__(self, answers):
        self.answers = {("config", "user.name"): "T\n", ("config", "user.email"): "t@example.invalid\n", **answers}
        self.calls = []

    def __call__(self, *args, **_):
        self.calls.append(args)
        for key, value in self.answers.items():
            if args[:len(key)] == key:
                code, out = value if isinstance(value, tuple) else (0, value)
                return subprocess.CompletedProcess(args, code, out, "")
        return subprocess.CompletedProcess(args, 0, "", "")


class Sync(unittest.TestCase):
    def graph(self, calls, fail=()):
        def run(*args):
            calls.append(args)
            return subprocess.CompletedProcess(args, 1 if args in fail else 0, "", "bad" if args in fail else "")
        return run

    def test_a_dry_run_reports_and_changes_nothing(self):
        git = FakeGit({("rev-list",): "3\t1\n"})
        out = []
        self.assertEqual(sync.sync(dry_run=True, git=git, out=out.append, graph=self.graph([])), 0)
        self.assertIn("3 commit(s) the fork lacks", out[0])
        self.assertFalse(any(c[0] == "merge" for c in git.calls))

    def test_a_missing_identity_stops_the_merge_with_a_clear_word(self):
        git = FakeGit({("rev-list",): "2\t0\n", ("config", "user.email"): (1, "")})
        out = []
        self.assertEqual(sync.sync(git=git, out=out.append, graph=self.graph([])), 1)
        self.assertFalse(any(c[0] == "merge" for c in git.calls))
        self.assertIn("git identity", out[-1])

    def test_uncommitted_work_stops_the_merge(self):
        git = FakeGit({("status",): " M tools/x.py\n", ("rev-list",): "2\t0\n"})
        out = []
        self.assertEqual(sync.sync(git=git, out=out.append, graph=self.graph([])), 1)
        self.assertFalse(any(c[0] == "merge" for c in git.calls))
        self.assertIn("  tools/x.py", out)

    def test_upstream_is_merged_never_rebased_and_the_graph_checked(self):
        git = FakeGit({("rev-list",): "2\t1\n"})
        calls = []
        self.assertEqual(sync.sync(git=git, out=lambda *_: None, graph=self.graph(calls)), 0)
        self.assertIn(("merge", "--no-edit", "upstream/main"), git.calls)
        self.assertFalse(any(c[0] == "rebase" for c in git.calls))
        self.assertEqual(calls, [("plan", "--sync"), ("validate", "--all"), ("plan", "--check")])

    def test_a_conflict_in_the_generated_plan_is_regenerated(self):
        git = FakeGit({("rev-list",): "2\t1\n", ("merge", "--no-edit"): (1, ""),
                       ("diff", "--name-only", "--diff-filter=U"): "todo/implementation-plan.md\n"})
        calls = []
        self.assertEqual(sync.sync(git=git, out=lambda *_: None, graph=self.graph(calls)), 0)
        self.assertIn(("checkout", "--theirs", "--", "todo/implementation-plan.md"), git.calls)
        self.assertIn(("commit", "--no-edit"), git.calls)
        self.assertNotIn(("merge", "--abort"), git.calls)

    def test_any_other_conflict_undoes_the_merge(self):
        git = FakeGit({("rev-list",): "2\t1\n", ("merge", "--no-edit"): (1, ""),
                       ("diff", "--name-only", "--diff-filter=U"): "ui/button.c\ntodo/implementation-plan.md\n"})
        out = []
        self.assertEqual(sync.sync(git=git, out=out.append, graph=self.graph([])), 1)
        self.assertIn(("merge", "--abort"), git.calls)
        self.assertIn("  ui/button.c", out)

    def test_a_broken_graph_after_the_merge_fails(self):
        git = FakeGit({("rev-list",): "1\t0\n"})
        self.assertEqual(sync.sync(git=git, out=lambda *_: None, graph=self.graph([], fail={("validate", "--all")})), 1)


class OsPin(Workspace):
    head = "a" * 40

    def git(self, over=None):
        answers = {("rev-parse", "HEAD"): self.head, ("status",): "", ("merge-base",): (0, ""),
                   ("remote", "get-url"): "https://github.com/me/ImpossibleSDK\n",
                   ("ls-tree",): "abi\nui\ndocs\ntodo\n"}
        answers.update(over or {})
        return FakeGit(answers)

    def ledger(self, frm=("abi", "ui")):
        return {"sources": {"impossible-sdk": {"from": list(frm), "path": "src/libs/impossible-sdk", "commit": None}}}

    def test_a_clean_pushed_commit_with_a_complete_list_is_ready(self):
        info = ospin.plan(self.base, git=self.git(), ledger=self.ledger())
        self.assertEqual(info["problems"], [])
        self.assertEqual(info["remote"], "https://github.com/me")

    def test_what_the_os_would_refuse_is_named_first(self):
        git = self.git({("status",): " M x\n", ("merge-base",): (1, ""), ("ls-tree",): "abi\nui\nfonts\n"})
        problems = " | ".join(ospin.plan(self.base, git=git, ledger=self.ledger())["problems"])
        self.assertIn("uncommitted", problems)
        self.assertIn("push it first", problems)
        self.assertIn("lacks fonts", problems)

    def test_on_windows_the_os_tool_runs_in_wsl_pointed_at_the_fork(self):
        with mock.patch.object(ospin, "local_config", lambda: {"studio": {"wsl_distro": "Ubuntu-26.04"}}):
            cmd, env, cwd = ospin.command(Path("C:/work/impossible-os"), {"commit": self.head,
                                         "remote": "https://github.com/me"}, os_name="nt")
        self.assertEqual(cmd[:5], ["wsl.exe", "-d", "Ubuntu-26.04", "--cd", "/mnt/c/work/impossible-os"])
        self.assertIn("IMPOSSIBLE_REMOTE=https://github.com/me", cmd)
        self.assertEqual(cmd[-6:], ["python3", "scripts/imports.py", "--pull", "impossible-sdk", "--to", self.head])
        cmd, env, cwd = ospin.command(Path("/home/me/impossible-os"), {"commit": self.head,
                                      "remote": "https://github.com/me"}, os_name="posix")
        self.assertEqual(cmd[0], "python3")
        self.assertEqual(env, {"IMPOSSIBLE_REMOTE": "https://github.com/me"})

    def test_a_checkout_inside_wsl_runs_in_its_own_distribution(self):
        for root in ("\\\\wsl.localhost\\Ubuntu-26.04\\home\\me\\impossible-os", "\\\\wsl$\\Ubuntu-26.04\\home\\me\\impossible-os"):
            with self.subTest(root=root), mock.patch.object(ospin, "local_config", lambda: {}):
                cmd, _, _ = ospin.command(root, {"commit": self.head, "remote": "https://github.com/me"}, os_name="nt")
                self.assertEqual(cmd[:5], ["wsl.exe", "-d", "Ubuntu-26.04", "--cd", "/home/me/impossible-os"])
        with self.assertRaisesRegex(common.StudioError, "neither"):
            ospin.wsl_location("\\\\server\\share\\x")

    def test_a_blocked_pin_runs_nothing_and_a_refusal_is_reported(self):
        ran = []
        runner = lambda cmd, **k: ran.append(cmd) or subprocess.CompletedProcess(cmd, 2, "", "imports: no")
        (self.base / "todo").mkdir()
        (self.base / "todo/imports.json").write_text(json.dumps(self.ledger(("abi",))), encoding="utf-8")
        info = ospin.pin(self.base, runner=runner, git=self.git(), os_name="posix")
        self.assertTrue(info["problems"])
        self.assertEqual(ran, [])
        (self.base / "todo/imports.json").write_text(json.dumps(self.ledger()), encoding="utf-8")
        with self.assertRaisesRegex(common.StudioError, "refused the pull: imports: no"):
            ospin.pin(self.base, runner=runner, git=self.git(), os_name="posix")
        self.assertEqual(len(ran), 1)


class Serve(unittest.TestCase):
    def setUp(self):
        def renderer(view, os_path):
            if view == "ci":
                raise common.StudioError("offline")
            return f"{view} text", {"view": view}
        self.server = serve.make_server(0, renderer=renderer, root="C:/sdk")
        serve.start_in_thread(self.server)
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}"

    def get(self, path, method="GET"):
        request = urllib.request.Request(self.base + path, method=method)
        try:
            with urllib.request.urlopen(request, timeout=10) as response:
                return response.status, response.read().decode("utf-8")
        except urllib.error.HTTPError as exc:
            return exc.code, exc.read().decode("utf-8")

    def test_it_listens_on_loopback_only(self):
        self.assertEqual(self.server.server_address[0], "127.0.0.1")

    def test_the_page_offers_every_view(self):
        code, body = self.get("/")
        self.assertEqual(code, 200)
        for view in serve.VIEWS:
            self.assertIn(f"show('{view}'", body)
        self.assertIn("C:/sdk", body)

    def test_a_view_answers_json_and_an_error_is_shown_not_raised(self):
        self.assertEqual(json.loads(self.get("/api/needs")[1]), {"text": "needs text", "data": {"view": "needs"}})
        self.assertEqual(json.loads(self.get("/api/ci")[1]), {"error": "offline"})
        self.assertEqual(self.get("/api/other")[0], 404)

    def test_nothing_but_get_is_answered(self):
        for method in ("POST", "PUT", "DELETE"):
            self.assertEqual(self.get("/api/needs", method=method)[0], 405)


class Cli(unittest.TestCase):
    def test_every_command_is_listed_and_errors_exit_2(self):
        commands = set(studio.parser()._subparsers._group_actions[0].choices)
        self.assertEqual(commands, {"doctor", "needs", "plan", "ci", "imports", "build", "prove", "new", "app",
                                    "os-pin", "sync", "serve"})
        with mock.patch.dict(os.environ, {"IMPOSSIBLE_OS": "/no/such/folder"}), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(studio.main(["needs"]), 2)
        self.assertIn("studio needs:", err.getvalue())

    def test_build_changed_dry_run_names_modules_and_runs_nothing(self):
        with mock.patch("changed.changed_files", lambda base: ["tests/test_site.py"]), \
                mock.patch("studio.tool") as tool, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(studio.main(["build", "--changed", "--dry-run"]), 0)
        tool.assert_not_called()
        self.assertIn("tests: test_site", out.getvalue())

    def test_build_changed_runs_only_the_chosen_modules(self):
        done = subprocess.CompletedProcess([], 0)
        with mock.patch("changed.changed_files", lambda base: ["tests/test_site.py"]), \
                mock.patch("studio.tool", return_value=done) as tool, contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(studio.main(["build", "--changed"]), 0)
        self.assertEqual(tool.call_args[0][:3], ("build.py", "--tests", "test_site"))


if __name__ == "__main__":
    unittest.main()
