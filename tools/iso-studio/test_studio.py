#!/usr/bin/env python3
"""Host tests for the ISO Studio server (tools/iso-studio/studio.py), over HTTP.

Run: python3 -m unittest discover -s tools/iso-studio -p 'test_*.py'
No test reaches the network: downloads and GitHub answers are faked.
"""
from __future__ import annotations

import email.message
import hashlib
import http.client
import io
import json
import os
import shutil
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import iso_profile as prof  # noqa: E402
import studio as st  # noqa: E402

DATA = b"EIF!" + b"x" * 100


class Download(io.BytesIO):
    """What urlopen returns: a body, headers and the final address."""

    def __init__(self, body: bytes, url: str, **headers):
        super().__init__(body)
        self.url, self.headers = url, email.message.Message()
        for k, v in headers.items():
            self.headers[k.replace("_", "-")] = v

    def geturl(self):
        return self.url


class StudioCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="isostudio-")
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.studio = st.Studio(os.path.join(self.tmp, "profile"))
        self.srv = st.bind(0, self.studio)
        self.port = self.srv.server_address[1]
        quiet = mock.patch.object(self.srv.RequestHandlerClass, "log_message", lambda *a: None)
        quiet.start()
        self.addCleanup(quiet.stop)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.addCleanup(self.srv.server_close)
        self.addCleanup(self.srv.shutdown)

    def call(self, method: str, path: str, body=None, **headers):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        self.addCleanup(c.close)
        data = json.dumps(body).encode() if isinstance(body, (dict, list)) else body
        c.request(method, path, data, {k.replace("_", "-"): v for k, v in headers.items()})
        r = c.getresponse()
        raw = r.read()
        return r.status, json.loads(raw) if r.headers.get_content_type() == "application/json" else raw

    def stored(self) -> list:
        return sorted(f for _d, _s, fs in os.walk(os.path.join(self.studio.dir, "payload")) for f in fs)


class RequestTests(StudioCase):
    def test_other_sites_are_refused(self):
        self.assertEqual(self.call("GET", "/api/profile")[0], 200)
        self.assertEqual(self.call("GET", "/api/profile", Host="evil.test")[0], 403)
        self.assertEqual(self.call("GET", "/api/profile", Origin="https://evil.test")[0], 403)
        self.assertEqual(self.call("POST", "/api/clean", {}, Origin="https://evil.test")[0], 403)
        self.assertEqual(self.call("POST", "/api/clean", {}, Origin=f"http://127.0.0.1:{self.port}")[0], 200)

    def test_bad_requests_get_a_json_error(self):
        for method, path, body in (("POST", "/api/clean", [1]), ("POST", "/api/clean", b"{"),
                                   ("PUT", "/api/profile", {"profile": {"schema": 1, "apps": "x"}}),
                                   ("POST", "/api/upload?kind=nope&name=x", b"abc"),
                                   ("GET", "/api/build?seen=x", None), ("GET", "/payload/../profile.json", None)):
            with self.subTest(path):
                code, j = self.call(method, path, body)
                self.assertEqual(code, 400)
                self.assertTrue(j["error"])
        self.assertEqual(self.call("GET", "/nope")[0], 404)

    def test_damaged_profile_says_what_to_do(self):
        with open(self.studio.profile_path, "w", encoding="utf-8") as f:
            f.write("{")
        code, j = self.call("GET", "/api/profile")
        self.assertEqual(code, 400)
        self.assertIn("damaged", j["error"])


class ImportTests(StudioCase):
    def test_upload_names_never_collide(self):
        a = self.call("POST", "/api/upload?kind=apps&name=a.eif", DATA)[1]
        b = self.call("POST", "/api/upload?kind=apps&name=a.eif", DATA)[1]
        self.assertEqual((a["app"]["file"], b["app"]["file"]), ("payload/apps/a.eif", "payload/apps/a_2.eif"))
        self.assertEqual(a["info"]["action"], "run")

    def test_pictures_are_checked(self):
        code, j = self.call("POST", "/api/upload?kind=icons&name=a.png", b"RIFF")
        self.assertEqual(code, 400)
        self.assertIn("not really a .png", j["error"])
        self.assertEqual(self.call("POST", "/api/upload?kind=icons&name=a.png", b"\x89PNG\r\n\x1a\n")[0], 200)
        self.assertEqual(self.stored(), ["a.png"])

    def test_a_transfer_cut_short_leaves_nothing(self):
        with self.assertRaisesRegex(ValueError, "stopped after 104 of 200"):
            self.studio.store_stream("apps", "a.eif", io.BytesIO(DATA), 200)
        self.assertEqual(self.stored(), [])

    def test_link(self):
        def get(url, **h):
            return mock.patch.object(st.urllib.request, "urlopen", return_value=Download(DATA, url, **h))
        with get("https://x.test/files/My%20App.eif", Content_Type="application/octet-stream", Content_Length="104"):
            code, j = self.call("POST", "/api/url/add", {"url": "https://x.test/get"})
        self.assertEqual((code, j["app"]["file"]), (200, "payload/apps/My_App.eif"))
        with get("https://x.test/", Content_Type="text/html"):
            self.assertIn("web page", self.call("POST", "/api/url/add", {"url": "https://x.test/"})[1]["error"])
        with get("http://x.test/a.eif"):
            self.assertIn("not https", self.call("POST", "/api/url/add", {"url": "https://x.test/"})[1]["error"])
        self.assertIn("https://", self.call("POST", "/api/url/add", {"url": "file:///etc/passwd"})[1]["error"])

    def test_folder(self):
        d = os.path.join(self.tmp, "downloads")
        os.makedirs(os.path.join(d, "sub"))
        for n in ("a.eif", "notes.txt", ".hidden.exe"):
            with open(os.path.join(d, n), "wb") as f:
                f.write(DATA)
        j = self.call("GET", "/api/local?dir=" + d)[1]
        self.assertEqual(([x["name"] for x in j["files"]], j["dirs"]), (["a.eif"], ["sub"]))
        self.assertEqual(self.call("POST", "/api/local/add", {"path": j["files"][0]["path"]})[0], 200)
        self.assertEqual(self.call("POST", "/api/local/add", {"path": os.path.join(d, "notes.txt")})[0], 400)
        self.assertEqual(self.stored(), ["a.eif"])

    def test_clean_deletes_only_unused_files(self):
        used = self.call("POST", "/api/upload?kind=apps&name=used.eif", DATA)[1]["app"]
        self.call("POST", "/api/upload?kind=apps&name=spare.eif", DATA)
        p = prof.empty_profile()
        p["apps"] = [used]
        self.assertEqual(self.call("PUT", "/api/profile", {"profile": p})[0], 200)
        self.assertEqual([x["file"] for x in self.call("GET", "/api/profile")[1]["unused"]], ["payload/apps/spare.eif"])
        j = self.call("POST", "/api/clean", {"files": ["payload/apps/spare.eif", used["file"], "../../x"]})[1]
        self.assertEqual((j["removed"], self.stored()), (1, ["used.eif"]))


class GithubTests(StudioCase):
    URL = "https://github.com/o/r/releases/download/v1/tool-x64.eif"

    def test_best_asset(self):
        names = {"tool-arm64.exe": 10, "tool-x86.exe": 10, "tool-x64.exe": 10, "tool-x86_64.exe.sha256": 10,
                 "tool.dmg": 10, "tool.deb": 10, "tool-x64.msi": 10, "big-x64.exe": 1 << 30}
        rel = [{"tag_name": "v1", "assets": [{"name": n, "size": s, "browser_download_url": "u"} for n, s in names.items()]}]
        with mock.patch.object(self.studio, "_gh", return_value=rel):
            assets = self.call("GET", "/api/github/releases?repo=o/r")[1]["releases"][0]["assets"]
        self.assertEqual([a["name"] for a in assets if a["best"]], ["tool-x64.exe"])
        self.assertEqual({a["name"] for a in assets if a["score"] <= 0},
                         {"tool-arm64.exe", "tool-x86.exe", "tool-x86_64.exe.sha256", "tool.dmg", "tool.deb"})

    def test_download_is_checked_against_the_published_digest(self):
        for digest, want in (("sha256:" + "0" * 64, 400), ("sha256:" + hashlib.sha256(DATA).hexdigest(), 200), ("", 200)):
            with mock.patch.object(st.urllib.request, "urlopen", return_value=Download(DATA, self.URL)):
                code, _ = self.call("POST", "/api/github/add", {"repo": "o/r", "url": self.URL, "name": "tool-x64.eif",
                                                                "label": "r", "digest": digest})
            self.assertEqual(code, want, digest)
        self.assertEqual(len(self.stored()), 2)
        self.assertEqual(self.call("POST", "/api/github/add", {"url": "https://evil.test/x"})[0], 400)


class BuildTests(StudioCase):
    def run_script(self, text: str):
        root = os.path.join(self.tmp, "repo")
        os.makedirs(os.path.join(root, "scripts"), exist_ok=True)
        os.makedirs(os.path.join(root, "build"), exist_ok=True)
        with open(os.path.join(root, "scripts", "make-iso.sh"), "w", encoding="utf-8") as f:
            f.write(text)
        p = mock.patch.object(st, "REPO", root)
        p.start()
        self.addCleanup(p.stop)
        self.assertEqual(self.call("POST", "/api/build", {})[0], 200)

    def wait(self) -> dict:
        for _ in range(200):
            b = self.studio.build_state(0)
            if not b["running"]:
                return b
            time.sleep(0.05)
        self.fail("the build never ended")

    def test_log_and_result(self):
        # A byte that is not UTF-8 once ended the reader and left the build "running" for good.
        self.run_script('printf "one\\n\\377two\\n"; echo hello > "$4"; echo abc > "$4.sha256"\n')
        b = self.wait()
        self.assertEqual((b["rc"], b["log"], b["end"]), (0, "one\n\ufffdtwo\n", 9))
        self.assertEqual((b["iso"]["size"], b["iso"]["sha256"]), (6, "abc"))
        self.assertEqual(self.studio.build_state(4)["log"], "\ufffdtwo\n")
        self.assertEqual(self.studio.build_state(999)["log"], b["log"])      # a page from before a restart
        self.assertEqual(self.call("GET", "/api/iso")[1], b"hello\n")

    def test_stop_ends_the_whole_tree(self):
        self.run_script("sleep 60 & echo $!; wait\n")
        self.assertEqual(self.call("POST", "/api/build", {})[0], 400)        # one at a time
        while not self.studio.build_state(0)["log"].strip():
            time.sleep(0.05)
        self.assertTrue(self.call("POST", "/api/build/stop")[1]["stopped"])
        b = self.wait()
        self.assertTrue(b["cancelled"] and b["iso"] is None)
        child = int(b["log"])
        for _ in range(100):
            try:
                with open(f"/proc/{child}/stat", encoding="ascii") as f:
                    if f.read().split()[2] == "Z":
                        return
            except FileNotFoundError:
                return
            time.sleep(0.05)
        self.fail("the build's child still runs")


class PortTests(unittest.TestCase):
    def test_a_taken_port(self):
        with tempfile.TemporaryDirectory() as tmp:
            s = st.Studio(tmp)
            first = st.bind(None, s)
            second = st.bind(None, s)
            self.addCleanup(first.server_close)
            self.addCleanup(second.server_close)
            self.assertNotEqual(first.server_address[1], second.server_address[1])
            with mock.patch("sys.stderr", io.StringIO()) as err:
                self.assertEqual(st.main(["--profile", tmp, "--no-open", "--port", str(first.server_address[1])]), 2)
            self.assertIn("already running", err.getvalue())


if __name__ == "__main__":
    unittest.main()
