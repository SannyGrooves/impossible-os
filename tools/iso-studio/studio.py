#!/usr/bin/env python3
"""ISO Studio: a local web app that edits an ISO profile and builds the ISO.

  bash scripts/iso-studio.sh [--profile DIR] [--port N]

Serves http://127.0.0.1:<port>/ (loopback only). Pages: apps to install
(import any installer), GitHub apps (search repositories, pick a release
asset), theme editor, system icons, default browser and file types, power,
audio and driver, package manager, registry values and environment
variables, and Build, which runs scripts/make-iso.sh --profile and shows its
log. Everything is saved to DIR/profile.json and DIR/payload/.

GitHub search uses the public REST API (api.github.com). Set GITHUB_TOKEN or
GH_TOKEN to raise the rate limit; the token is sent only to api.github.com
and never written to the profile.

Stdlib only. Exit codes: 0 stopped, 2 usage.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import urllib.error
import urllib.parse
import urllib.request
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import iso_profile as prof  # noqa: E402

UPLOAD_MAX = 2 << 30                 # 2 GiB per file
GITHUB_API = "https://api.github.com"
KINDS = {"apps", "theme", "icons"}


def gh_error(e: urllib.error.HTTPError) -> str:
    """GitHub's own message, with a hint for the usual causes."""
    try:
        msg = json.loads(e.read(4096) or b"{}").get("message", "")
    except (ValueError, OSError):
        msg = ""  # fail-direction: the status line below still names the failure
    text = f"GitHub: {e.code} {e.reason}" + (f": {msg[:300]}" if msg else "")
    if e.code in (401, 403, 429) and not (os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")):
        text += " (set GITHUB_TOKEN for a higher rate limit)"
    return text


class Studio:
    def __init__(self, profile_dir: str):
        self.dir = os.path.abspath(profile_dir)
        self.lock = threading.Lock()
        self.build = {"running": False, "log": "", "rc": None, "iso": None}
        os.makedirs(os.path.join(self.dir, "payload"), exist_ok=True)
        if not os.path.exists(self.profile_path):
            self.save(prof.empty_profile())

    @property
    def profile_path(self) -> str:
        return os.path.join(self.dir, "profile.json")

    def load(self) -> dict:
        with open(self.profile_path, encoding="utf-8") as f:
            return prof.merged(json.load(f))

    def save(self, p: dict) -> None:
        tmp = self.profile_path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(p, f, indent=2)
        os.replace(tmp, self.profile_path)

    def check(self) -> dict:
        """Compile into a scratch overlay: the errors and notes the build would hit."""
        work = tempfile.mkdtemp(prefix="iso-studio-check.")
        try:
            r = prof.compile_profile(self.dir, os.path.join(work, "overlay"), REPO)
            return {"ok": True, "report": r}
        except (prof.ProfileError, ValueError, OSError) as e:
            return {"ok": False, "error": str(e)}
        finally:
            shutil.rmtree(work, ignore_errors=True)

    # -- GitHub ---------------------------------------------------------------

    def _gh(self, path: str, params: dict | None = None):
        url = GITHUB_API + path + ("?" + urllib.parse.urlencode(params) if params else "")
        req = urllib.request.Request(url, headers={
            "Accept": "application/vnd.github+json",
            "User-Agent": "impossible-os-iso-studio",
            "X-GitHub-Api-Version": "2022-11-28"})
        token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
        if token:
            req.add_header("Authorization", f"Bearer {token}")
        with urllib.request.urlopen(req, timeout=20) as r:  # deadline: 20 s per API call
            return json.load(r)

    def gh_search(self, q: str) -> list:
        data = self._gh("/search/repositories", {"q": q, "per_page": 25, "sort": "stars"})
        return [{"full_name": it["full_name"], "description": it.get("description") or "",
                 "stars": it.get("stargazers_count", 0), "language": it.get("language") or "",
                 "html_url": it.get("html_url"), "license": (it.get("license") or {}).get("spdx_id") or "",
                 "updated": it.get("pushed_at", "")}
                for it in data.get("items", [])]

    def gh_releases(self, repo: str) -> list:
        if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repo):
            raise ValueError("repository must be owner/name")
        data = self._gh(f"/repos/{repo}/releases", {"per_page": 10})
        return [{"tag": r.get("tag_name"), "name": r.get("name") or r.get("tag_name"),
                 "prerelease": r.get("prerelease", False), "published": r.get("published_at", ""),
                 "assets": [{"name": a["name"], "size": a.get("size", 0),
                             "url": a["browser_download_url"]} for a in r.get("assets", [])]}
                for r in data]

    def gh_add(self, repo: str, url: str, name: str, label: str) -> dict:
        u = urllib.parse.urlparse(url)
        if u.scheme != "https" or u.hostname not in ("github.com", "objects.githubusercontent.com",
                                                      "release-assets.githubusercontent.com"):
            raise ValueError("only GitHub release asset URLs are downloaded")
        rel = self.store_stream("apps", name, self._download(url))
        app = {"file": rel, "label": label or name, "args": None,
               "source": "github", "repo": repo, "asset": name, "url": url}
        with self.lock:
            p = self.load()
            p["apps"].append(app)
            self.save(p)
        return {"app": app, "info": prof.sniff_installer(os.path.join(self.dir, rel))}

    def _download(self, url: str):
        req = urllib.request.Request(url, headers={"User-Agent": "impossible-os-iso-studio"})
        return urllib.request.urlopen(req, timeout=60)  # deadline: 60 s idle per read

    # -- payload --------------------------------------------------------------

    def store_stream(self, kind: str, name: str, stream, length: int | None = None) -> str:
        if kind not in KINDS:
            raise ValueError("unknown upload kind")
        safe = prof.win_name(name)
        d = os.path.join(self.dir, "payload", kind)
        os.makedirs(d, exist_ok=True)
        dst = os.path.join(d, safe)
        base, ext = os.path.splitext(safe)
        n = 1
        while os.path.exists(dst):
            n += 1
            dst = os.path.join(d, f"{base}_{n}{ext}")
        total = 0
        tmp = dst + ".part"
        with open(tmp, "wb") as f:
            while True:
                want = 1 << 20 if length is None else min(1 << 20, length - total)
                if want <= 0:
                    break
                chunk = stream.read(want)
                if not chunk:
                    break
                total += len(chunk)
                if total > UPLOAD_MAX:
                    f.close()
                    os.unlink(tmp)
                    raise ValueError("file larger than 2 GiB")
                f.write(chunk)
        os.replace(tmp, dst)
        return os.path.relpath(dst, self.dir).replace(os.sep, "/")

    def icon_names(self) -> list:
        d = os.path.join(REPO, "resources", "icons", "color", "48")
        return sorted(f[:-4] for f in os.listdir(d) if f.endswith(".png")) if os.path.isdir(d) else []

    # -- build ----------------------------------------------------------------

    def start_build(self, boot_test: bool) -> None:
        with self.lock:
            if self.build["running"]:
                raise ValueError("a build is already running")
            self.build = {"running": True, "log": "", "rc": None, "iso": None}
        out = os.path.join(REPO, "build", "impossible-os-custom.iso")
        cmd = ["bash", os.path.join(REPO, "scripts", "make-iso.sh"), "--profile", self.dir, "--out", out]
        if boot_test:
            cmd.append("--boot-test")

        def run():
            # deadline: the build is bounded by make-iso.sh and its own boot-test timeouts
            proc = subprocess.Popen(cmd, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, bufsize=1)
            for line in proc.stdout:
                with self.lock:
                    self.build["log"] = (self.build["log"] + line)[-200_000:]
            rc = proc.wait()
            with self.lock:
                self.build.update(running=False, rc=rc, iso=out if rc == 0 else None)

        threading.Thread(target=run, daemon=True).start()


LOCAL_HOSTS = frozenset({"127.0.0.1", "localhost"})


def make_handler(studio: Studio):
    class Handler(BaseHTTPRequestHandler):
        server_version = "ISOStudio/1"

        def log_message(self, fmt, *args):
            sys.stderr.write("[iso-studio] " + fmt % args + "\n")

        def _json(self, obj, code=200):
            body = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _file(self, path, ctype):
            with open(path, "rb") as f:
                data = f.read()
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def _body_json(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n > 8 << 20:
                raise ValueError("request too large")
            return json.loads(self.rfile.read(n) or b"{}")

        def _local_host(self) -> bool:
            # DNS rebinding: a page on another site whose name resolves to
            # 127.0.0.1 sends its own name in Host (and a matching Origin), so
            # the Origin check alone passes. Only loopback names are served.
            host = self.headers.get("Host", "")
            name = urllib.parse.urlsplit("//" + host).hostname or ""
            return name in LOCAL_HOSTS

        def _same_origin(self) -> bool:
            # A page on another site must not drive this server.
            if not self._local_host():
                return False
            origin = self.headers.get("Origin")
            host = self.headers.get("Host", "")
            return origin is None or urllib.parse.urlparse(origin).netloc == host

        def do_GET(self):
            if not self._local_host():
                return self._json({"error": "only http://127.0.0.1 or http://localhost is served"}, 403)
            u = urllib.parse.urlparse(self.path)
            q = urllib.parse.parse_qs(u.query)
            try:
                if u.path in ("/", "/index.html"):
                    return self._file(os.path.join(HERE, "static", "index.html"), "text/html; charset=utf-8")
                if u.path == "/api/profile":
                    p = studio.load()
                    apps = []
                    for a in p["apps"]:
                        full = os.path.join(studio.dir, a.get("file", ""))
                        apps.append(prof.sniff_installer(full) if os.path.isfile(full) else {"missing": True})
                    return self._json({"profile": p, "app_info": apps, "coverage": prof.COVERAGE,
                                       "icons": studio.icon_names(), "dir": studio.dir})
                if u.path == "/api/check":
                    return self._json(studio.check())
                if u.path == "/api/github/search":
                    return self._json({"items": studio.gh_search(q.get("q", [""])[0])})
                if u.path == "/api/github/releases":
                    return self._json({"releases": studio.gh_releases(q.get("repo", [""])[0])})
                if u.path == "/api/build":
                    with studio.lock:
                        return self._json(dict(studio.build))
                if u.path == "/api/icon":
                    name = q.get("name", [""])[0]
                    size = q.get("size", ["48"])[0]
                    if not re.fullmatch(r"[a-z0-9_]{1,48}", name) or not size.isdigit():
                        return self._json({"error": "bad icon"}, 400)
                    for ic in studio.load()["icons"]:
                        if ic.get("name") == name:
                            return self._file(prof._payload(studio.dir, ic["file"], name), "image/png")
                    path = os.path.join(REPO, "resources", "icons", "color", size, name + ".png")
                    if os.path.isfile(path):
                        return self._file(path, "image/png")
                    return self._json({"error": "no such icon"}, 404)
                if u.path.startswith("/payload/"):
                    full = prof._payload(studio.dir, u.path.lstrip("/"), "file")
                    ext = os.path.splitext(full)[1].lower()
                    ctype = {".png": "image/png", ".jpg": "image/jpeg", ".jpeg": "image/jpeg",
                             ".bmp": "image/bmp"}.get(ext, "application/octet-stream")
                    return self._file(full, ctype)
                return self._json({"error": "not found"}, 404)
            except urllib.error.HTTPError as e:
                return self._json({"error": gh_error(e)}, 502)
            except (urllib.error.URLError, TimeoutError) as e:
                return self._json({"error": f"network: {e}"}, 502)
            except (ValueError, prof.ProfileError, OSError) as e:
                return self._json({"error": str(e)}, 400)

        def do_PUT(self):
            if not self._same_origin():
                return self._json({"error": "cross-origin request refused"}, 403)
            try:
                if self.path == "/api/profile":
                    p = self._body_json().get("profile")
                    if not isinstance(p, dict) or p.get("schema") != prof.SCHEMA:
                        return self._json({"error": "profile with schema 1 expected"}, 400)
                    with studio.lock:
                        studio.save(p)
                    return self._json(studio.check())
                return self._json({"error": "not found"}, 404)
            except (ValueError, OSError) as e:
                return self._json({"error": str(e)}, 400)

        def do_POST(self):
            if not self._same_origin():
                return self._json({"error": "cross-origin request refused"}, 403)
            u = urllib.parse.urlparse(self.path)
            q = urllib.parse.parse_qs(u.query)
            try:
                if u.path == "/api/upload":
                    kind = q.get("kind", [""])[0]
                    name = q.get("name", ["file"])[0]
                    n = int(self.headers.get("Content-Length") or 0)
                    if n <= 0 or n > UPLOAD_MAX:
                        return self._json({"error": "empty or larger than 2 GiB"}, 400)
                    rel = studio.store_stream(kind, name, self.rfile, n)
                    info = prof.sniff_installer(os.path.join(studio.dir, rel)) if kind == "apps" else None
                    return self._json({"file": rel, "info": info})
                if u.path == "/api/github/add":
                    b = self._body_json()
                    return self._json(studio.gh_add(b.get("repo", ""), b.get("url", ""),
                                                    b.get("name", "asset"), b.get("label", "")))
                if u.path == "/api/build":
                    studio.start_build(bool(self._body_json().get("boot_test")))
                    return self._json({"started": True})
                return self._json({"error": "not found"}, 404)
            except urllib.error.HTTPError as e:
                return self._json({"error": gh_error(e)}, 502)
            except (urllib.error.URLError, TimeoutError) as e:
                return self._json({"error": f"network: {e}"}, 502)
            except (ValueError, prof.ProfileError, OSError) as e:
                return self._json({"error": str(e)}, 400)

    return Handler


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="ISO Studio: edit an ISO profile and build the ISO.")
    ap.add_argument("--profile", default=os.path.join(REPO, "iso-profiles", "default"))
    ap.add_argument("--port", type=int, default=8642)
    a = ap.parse_args(argv)
    studio = Studio(a.profile)
    srv = ThreadingHTTPServer(("127.0.0.1", a.port), make_handler(studio))
    print(f"[iso-studio] profile {studio.dir}", file=sys.stderr)
    print(f"[iso-studio] open http://127.0.0.1:{srv.server_address[1]}/  (Ctrl+C stops)", file=sys.stderr)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
