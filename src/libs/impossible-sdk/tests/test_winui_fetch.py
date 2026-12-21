"""The pinned WinUI references are fetched the same way on CI and on a developer machine."""
import hashlib
import io
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/winui"))
import fetch


def _git(*args, cwd=None):
    clean = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    return subprocess.run(["git", "-c", "user.name=T", "-c", "user.email=t@example.invalid", "-c", "core.hooksPath=",
                           *args], cwd=cwd, check=True, capture_output=True, text=True, timeout=60, env=clean)


class Sources(unittest.TestCase):
    """A sparse checkout of the pinned commit, built aside and moved into place."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        base = Path(self.tmp.name)
        origin = base / "origin"
        for rel in (*fetch.SPARSE_DIRS, "unrelated"):
            (origin / rel).mkdir(parents=True)
            (origin / rel / "file.xaml").write_text(rel, encoding="utf-8")
        _git("init", "-q", str(origin))
        _git("-C", str(origin), "config", "uploadpack.allowFilter", "true")
        _git("-C", str(origin), "add", "-A")
        _git("-C", str(origin), "commit", "-qm", "one")
        self.commit = _git("-C", str(origin), "rev-parse", "HEAD").stdout.strip()
        self.pin = {"repository": origin.as_uri(), "commit": self.commit}
        self.default = base / "cache" / "winui"

    def test_a_missing_checkout_is_fetched_sparse_at_the_pin(self):
        self.assertEqual(fetch.fetch_sources(self.default, self.pin, default_dir=self.default), "fetched")
        self.assertEqual(fetch.sources_head(self.default), self.commit)
        for rel in fetch.SPARSE_DIRS:
            self.assertTrue((self.default / rel / "file.xaml").is_file(), rel)
        self.assertFalse((self.default / "unrelated").exists())
        self.assertEqual([p.name for p in self.default.parent.iterdir()], ["winui"])

    def test_a_checkout_at_the_pin_is_left_as_it_is(self):
        fetch.fetch_sources(self.default, self.pin, default_dir=self.default)
        marker = self.default / "kept"
        marker.write_text("x", encoding="utf-8")
        self.assertEqual(fetch.fetch_sources(self.default, self.pin, default_dir=self.default), "present")
        self.assertTrue(marker.is_file())

    def test_the_default_cache_at_another_commit_is_replaced(self):
        self.default.mkdir(parents=True)
        (self.default / "stale").write_text("x", encoding="utf-8")
        self.assertEqual(fetch.fetch_sources(self.default, self.pin, default_dir=self.default), "fetched")
        self.assertFalse((self.default / "stale").exists())
        self.assertEqual(fetch.sources_head(self.default), self.commit)

    def test_a_folder_of_your_own_is_never_deleted(self):
        own = Path(self.tmp.name) / "my-winui"
        own.mkdir()
        (own / "work.txt").write_text("mine", encoding="utf-8")
        with self.assertRaisesRegex(fetch.FetchError, "left alone"):
            fetch.fetch_sources(own, self.pin, default_dir=self.default)
        self.assertEqual((own / "work.txt").read_text(encoding="utf-8"), "mine")

    def test_a_failed_fetch_leaves_nothing_half_made(self):
        bad = {**self.pin, "commit": "0" * 40}
        with self.assertRaises(fetch.FetchError):
            fetch.fetch_sources(self.default, bad, default_dir=self.default)
        self.assertFalse(self.default.exists())
        self.assertEqual(list(self.default.parent.iterdir()), [])


class Package(unittest.TestCase):
    """The two package files, taken from the downloaded archive only when generic.xaml matches its pin."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name) / "packages"
        self.gx = b"<ResourceDictionary/>"
        self.pin = {"version": "1.2.3", "generic_xaml_sha256": hashlib.sha256(self.gx).hexdigest()}

    def _archive(self, gx):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as zf:
            zf.writestr(fetch.PACKAGE_MEMBERS[0], b"MZ")
            zf.writestr(fetch.PACKAGE_MEMBERS[1], gx)
            zf.writestr("other/file.txt", b"not wanted")
        return data.getvalue()

    def _download(self, payload, urls):
        def download(url, path):
            urls.append(url)
            Path(path).write_bytes(payload)
        return download

    def test_the_package_is_installed_from_the_pinned_version(self):
        urls = []
        state = fetch.fetch_package(self.root, self.pin, download=self._download(self._archive(self.gx), urls))
        self.assertEqual(state, "fetched")
        self.assertEqual(urls, ["https://api.nuget.org/v3-flatcontainer/microsoft.windowsappsdk.winui/1.2.3/"
                                "microsoft.windowsappsdk.winui.1.2.3.nupkg"])
        dst = fetch.package_dir(self.root, self.pin)
        self.assertEqual(sorted(str(p.relative_to(dst).as_posix()) for p in dst.rglob("*") if p.is_file()),
                         sorted(fetch.PACKAGE_MEMBERS))
        self.assertTrue(fetch.package_ok(self.root, self.pin))
        self.assertEqual(fetch.fetch_package(self.root, self.pin, download=self._download(b"", urls)), "present")
        self.assertEqual(len(urls), 1)

    def test_a_generic_xaml_that_does_not_match_is_refused_and_not_installed(self):
        with self.assertRaisesRegex(fetch.FetchError, "generic.xaml sha256"):
            fetch.fetch_package(self.root, self.pin, download=self._download(self._archive(b"changed"), []))
        dst = fetch.package_dir(self.root, self.pin)
        self.assertEqual([p for p in dst.rglob("*") if p.is_file()], [])
        self.assertFalse(fetch.package_ok(self.root, self.pin))

    def test_an_installed_file_that_drifted_is_fetched_again(self):
        fetch.fetch_package(self.root, self.pin, download=self._download(self._archive(self.gx), []))
        gx = fetch.package_dir(self.root, self.pin) / fetch.PACKAGE_MEMBERS[1]
        gx.write_bytes(b"edited")
        self.assertFalse(fetch.package_ok(self.root, self.pin))
        self.assertEqual(fetch.fetch_package(self.root, self.pin, download=self._download(self._archive(self.gx), [])),
                         "fetched")
        self.assertEqual(gx.read_bytes(), self.gx)


class Pins(unittest.TestCase):
    def test_the_repository_pins_agree(self):
        pin, package_pin = fetch.load_pins(ROOT)
        self.assertRegex(pin["commit"], r"^[0-9a-f]{40}$")
        self.assertRegex(package_pin["generic_xaml_sha256"], r"^[0-9a-f]{64}$")

    def test_check_reports_without_fetching(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {
                "IMPOSSIBLE_WINUI": str(Path(tmp) / "none"), "NUGET_PACKAGES": str(Path(tmp) / "pkgs")}):
            out = io.StringIO()
            with mock.patch("sys.stdout", out):
                self.assertEqual(fetch.main(["--check"]), 1)
            self.assertIn("winui sources: missing", out.getvalue())
            self.assertIn("winui package: missing", out.getvalue())
            self.assertEqual(sorted(p.name for p in Path(tmp).iterdir()), [])

    def test_the_workflow_fetches_through_this_script(self):
        workflow = (ROOT / ".github/workflows/build.yml").read_text(encoding="utf-8")
        self.assertIn("python tools/winui/fetch.py sources", workflow)
        self.assertEqual(workflow.count("python tools/winui/fetch.py package"), 2)
        self.assertNotIn("sparse-checkout", workflow)
        self.assertNotIn("api.nuget.org", workflow)


if __name__ == "__main__":
    unittest.main()
