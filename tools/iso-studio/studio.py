#!/usr/bin/env python3
"""ISO Studio: a local web app that edits an ISO profile and builds the ISO.

  bash scripts/iso-studio.sh [--profile DIR] [--port N] [--no-open]

Serves http://127.0.0.1:<port>/ (loopback only) and opens it in the browser.
Pages: apps to install (drop, pick from a folder on this computer, or paste a
download link), extra files to copy onto C:, GitHub apps (search repositories, pick a release
asset), theme editor, system icons, default browser and file types, power,
audio and driver, package manager, registry values and environment
variables, and Build, which runs scripts/make-iso.sh --profile and shows its
log. Everything is saved to DIR/profile.json and DIR/payload/.

GitHub search uses the public REST API (api.github.com). Set GITHUB_TOKEN or
GH_TOKEN to raise the rate limit; the token is sent only to api.github.com
and never written to the profile.

Stdlib only. Exit codes: 0 stopped, 2 usage or the port is taken.
"""

from __future__ import annotations

import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
import traceback
import urllib.error
import urllib.parse
import urllib.request
import webbrowser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SYSROOT = os.path.join(REPO, "build", "sysroot")
sys.path.insert(0, HERE)

import iso_profile as prof  # noqa: E402

UPLOAD_MAX = 2 << 30                 # 2 GiB per file
GITHUB_API = "https://api.github.com"
KINDS = {"apps", "theme", "icons", "files"}
IMAGE_KINDS = {"theme": (".jpg", ".jpeg", ".png", ".bmp"), "icons": (".png",)}
LOG_MAX = 200_000
LOCAL_LIST_MAX = 500


def rate_asset(name: str, size: int) -> tuple[int, str]:
    """How well a release file suits this OS (higher is better, below 0 is no
    use here), and the reason shown beside it."""
    n = name.lower()
    ext = os.path.splitext(n)[1]
    if re.search(r"\.(sig|asc|sha\d*|sha\d+sums?|md5|txt|json|ya?ml|blockmap|pem|sbom|d?sym|pdb|minisig)$", n) \
            or "checksum" in n or "sha256" in n:
        return -100, "not an installer"
    if ext in (".dmg", ".pkg", ".apk", ".aab", ".ipa") or re.search(r"darwin|macos|osx|android|freebsd", n):
        return -100, "for another system"
    if re.search(r"arm64|aarch64|armv?\d|armhf|riscv|ppc64|s390", n):
        return -50, "for another processor"
    if re.search(r"(?<![a-z0-9])(x86(?![-_]?64)|i[36]86|win32|ia32|32-?bit)", n):
        return -40, "32-bit; only 64-bit programs start"
    base = {".exe": 60, ".eif": 60, ".bat": 40, ".cmd": 40, ".reg": 40, ".msi": 30, ".msix": 20,
            ".ps1": 20, ".zip": 10, ".7z": 10}.get(ext, 0)
    if not base:
        return (-10, "for Linux; kept, not run yet") if ext in prof.INSTALLER_EXTS or "linux" in n \
            else (-20, "unknown format")
    score = base + (15 if re.search(r"x64|x86[-_]64|amd64|win64|64-?bit", n) else 0)
    if ext in (".exe", ".eif") and size > prof.EXEC_STAGE_MAX:
        return score - 25, f"larger than the {prof.EXEC_STAGE_MAX // 1024} KiB the OS can start today"
    if ext not in (".exe", ".eif", ".bat", ".cmd", ".reg"):
        return score - 25, "kept on the disk, not run yet"
    return score, "can be started"


def windows_path(path: str) -> str:
    """The path as Windows Explorer sees it, under WSL; '' elsewhere."""
    if not shutil.which("wslpath"):
        return ""
    r = subprocess.run(["wslpath", "-w", path], capture_output=True, text=True, timeout=10)
    return r.stdout.strip() if r.returncode == 0 else ""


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
        self.build = self._idle_build()
        self.proc: subprocess.Popen | None = None
        os.makedirs(os.path.join(self.dir, "payload"), exist_ok=True)
        if not os.path.exists(self.profile_path):
            self.save(prof.empty_profile())

    @staticmethod
    def _idle_build() -> dict:
        # "start" counts the characters dropped from the front of the log.
        return {"running": False, "log": "", "start": 0, "rc": None, "iso": None, "began": 0.0,
                "seconds": 0, "cancelled": False}

    @property
    def profile_path(self) -> str:
        return os.path.join(self.dir, "profile.json")

    def load(self) -> dict:
        return prof.merged(prof.read_profile(self.dir))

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

    def app_info(self, app: dict) -> dict:
        full = os.path.join(self.dir, str(app.get("file", "")))
        return prof.sniff_installer(full) if os.path.isfile(full) else {"missing": True, "action": "missing"}

    def programs(self, p: dict) -> list:
        """Programs a file type or the browser can be opened with."""
        out = [f"C:\\{n}" for n in sorted(os.listdir(SYSROOT)) if n.endswith(".exe")
               and not n.startswith(("test_", "badimp", "setup."))] if os.path.isdir(SYSROOT) else []
        out += [f"{prof.WIN_SETUP}\\Apps\\{prof.win_name(a.get('file', ''))}" for a in p["apps"]
                if a.get("enabled", True) is not False and str(a.get("file", "")).lower().endswith(".exe")]
        for x in p["files"]:
            if str(x.get("file", "")).lower().endswith((".exe", ".bat", ".cmd")):
                try:
                    out.append(prof.file_dest(x.get("dest", ""), os.path.basename(x["file"]), "file"))
                except prof.ProfileError:
                    pass  # the check reports the bad destination
        return out

    # -- unused payload files -------------------------------------------------

    def unused(self) -> list:
        """Payload files no entry of the saved profile names."""
        p = self.load()
        used = {str(x.get("file", "")) for k in ("apps", "icons", "files") for x in p[k]}
        used.add(p["theme"].get("wallpaper", ""))
        out = []
        for kind in sorted(KINDS):
            for path in glob.glob(os.path.join(glob.escape(os.path.join(self.dir, "payload", kind)), "*")):
                rel = os.path.relpath(path, self.dir).replace(os.sep, "/")
                if os.path.isfile(path) and rel not in used and not path.endswith(".part"):
                    out.append({"file": rel, "size": os.path.getsize(path)})
        return out

    def clean(self, files: list) -> dict:
        """Delete the listed files, and only those that are still unused."""
        gone = [x for x in self.unused() if x["file"] in set(files)]
        for x in gone:
            os.unlink(os.path.join(self.dir, x["file"]))
        return {"removed": len(gone), "bytes": sum(x["size"] for x in gone)}

    # -- files already on this computer ---------------------------------------

    @staticmethod
    def places() -> list:
        spots = [os.path.expanduser("~/Downloads"), os.path.expanduser("~/Desktop"),
                 *sorted(glob.glob("/mnt/c/Users/*/Downloads")), os.path.expanduser("~")]
        return [d for d in dict.fromkeys(spots) if os.path.isdir(d) and os.access(d, os.R_OK)]

    def local_list(self, d: str) -> dict:
        places = self.places()
        d = os.path.abspath(os.path.expanduser(d or (places[0] if places else "/")))
        dirs, files = [], []
        with os.scandir(d) as it:
            for e in it:
                try:
                    if e.name.startswith("."):
                        continue
                    if e.is_dir():
                        dirs.append(e.name)
                    elif e.is_file() and e.name.lower().endswith(prof.INSTALLER_EXTS):
                        st = e.stat()
                        files.append({"name": e.name, "path": e.path, "size": st.st_size, "time": int(st.st_mtime)})
                except OSError:
                    continue  # fail-direction: an entry that cannot be read cannot be imported either
        files.sort(key=lambda x: -x["time"])
        return {"dir": d, "parent": os.path.dirname(d), "places": places,
                "dirs": sorted(dirs, key=str.lower)[:LOCAL_LIST_MAX], "files": files[:LOCAL_LIST_MAX],
                "more": max(0, len(files) - LOCAL_LIST_MAX)}

    def local_add(self, path: str) -> dict:
        if not path.lower().endswith(prof.INSTALLER_EXTS):
            raise ValueError("only installer files are imported from a folder")
        if not os.path.isfile(path):
            raise ValueError(f"{path} is not a file")
        with open(path, "rb") as f:
            return self._app(self.store_stream("apps", os.path.basename(path), f, os.path.getsize(path)),
                             source="import")

    def _app(self, rel: str, label: str = "", **more) -> dict:
        """A new, unsaved app entry; the page adds it to the profile and saves."""
        name = os.path.splitext(os.path.basename(rel))[0]
        app = {"file": rel, "label": label or name, "args": None, "enabled": True, **more}
        return {"app": app, "info": self.app_info(app)}

    def url_add(self, url: str) -> dict:
        """Download an installer from a pasted link."""
        if urllib.parse.urlparse(url).scheme != "https":
            raise ValueError("paste a link that starts with https://")
        with self._download(url) as r:
            name = r.headers.get_filename() or os.path.basename(
                urllib.parse.unquote(urllib.parse.urlparse(r.geturl()).path))
            if r.headers.get_content_type() in ("text/html", "application/xhtml+xml"):
                raise ValueError("that link opens a web page, not a file; copy the link of the download button")
            rel = self.store_stream("apps", name or "download", r, self._length(r))
        return self._app(rel, source="link", url=url)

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

    def gh_search(self, q: str, sort: str = "", page: int = 1) -> dict:
        params = {"q": q, "per_page": 25, "page": page}
        if sort in ("stars", "updated"):
            params["sort"] = sort            # otherwise GitHub's best match
        data = self._gh("/search/repositories", params)
        items = [{"full_name": it["full_name"], "description": it.get("description") or "",
                 "stars": it.get("stargazers_count", 0), "language": it.get("language") or "",
                 "html_url": it.get("html_url"), "license": (it.get("license") or {}).get("spdx_id") or "",
                 "updated": it.get("pushed_at", "")}
                 for it in data.get("items", [])]
        # GitHub serves the first 1,000 results of a search.
        return {"items": items, "total": data.get("total_count", 0),
                "more": page * 25 < min(data.get("total_count", 0), 1000)}

    def gh_releases(self, repo: str) -> list:
        if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repo):
            raise ValueError("repository must be owner/name")
        out = []
        for r in self._gh(f"/repos/{repo}/releases", {"per_page": 10}):
            assets = []
            for a in r.get("assets", []):
                score, note = rate_asset(a["name"], a.get("size", 0))
                assets.append({"name": a["name"], "size": a.get("size", 0), "digest": a.get("digest") or "",
                               "url": a["browser_download_url"], "score": score, "note": note, "best": False})
            assets.sort(key=lambda a: -a["score"])
            if assets and assets[0]["score"] > 0:
                assets[0]["best"] = True
            out.append({"tag": r.get("tag_name"), "name": r.get("name") or r.get("tag_name"),
                        "prerelease": r.get("prerelease", False), "published": r.get("published_at", ""),
                        "assets": assets})
        return out

    def gh_add(self, repo: str, url: str, name: str, label: str, digest: str = "") -> dict:
        u = urllib.parse.urlparse(url)
        if u.scheme != "https" or u.hostname not in ("github.com", "objects.githubusercontent.com",
                                                      "release-assets.githubusercontent.com"):
            raise ValueError("only GitHub release asset URLs are downloaded")
        with self._download(url) as r:
            rel = self.store_stream("apps", name, r, self._length(r), digest)
        return self._app(rel, label, source="github", repo=repo, asset=name, url=url)

    def _download(self, url: str):
        req = urllib.request.Request(url, headers={"User-Agent": "impossible-os-iso-studio"})
        r = urllib.request.urlopen(req, timeout=60)  # deadline: 60 s idle per read
        if urllib.parse.urlparse(r.geturl()).scheme != "https":
            r.close()
            raise ValueError("the download was redirected to an address that is not https")
        return r

    @staticmethod
    def _length(r) -> int | None:
        n = r.headers.get("Content-Length")
        return int(n) if n and n.isdigit() and not r.headers.get("Content-Encoding") else None

    # -- payload --------------------------------------------------------------

    def store_stream(self, kind: str, name: str, stream, length: int | None = None, digest: str = "") -> str:
        """Store a file under payload/<kind>/ and return its profile path. The
        whole file or nothing: a transfer cut short, or one whose sha256 is not
        the published one, is refused and leaves no file."""
        if kind not in KINDS:
            raise ValueError("unknown upload kind")
        if length is not None and length > UPLOAD_MAX:
            raise ValueError("file larger than 2 GiB")
        safe = prof.win_name(name)
        d = os.path.join(self.dir, "payload", kind)
        os.makedirs(d, exist_ok=True)
        base, ext = os.path.splitext(safe)
        total, sha = 0, hashlib.sha256()
        fd, tmp = tempfile.mkstemp(suffix=".part", dir=d)
        try:
            with os.fdopen(fd, "wb") as f:
                while length is None or total < length:
                    chunk = stream.read(1 << 20 if length is None else min(1 << 20, length - total))
                    if not chunk:
                        break
                    total += len(chunk)
                    if total > UPLOAD_MAX:
                        raise ValueError("file larger than 2 GiB")
                    sha.update(chunk)
                    f.write(chunk)
            if not total:
                raise ValueError(f"{name} is empty")
            if length is not None and total != length:
                raise ValueError(f"{name} stopped after {total} of {length} bytes; try again")
            if digest.startswith("sha256:") and digest[7:].lower() != sha.hexdigest():
                raise ValueError(f"{name} does not match the checksum GitHub publishes for it; not added")
            if kind in IMAGE_KINDS:
                named = tmp + ext.lower()
                os.rename(tmp, named)
                tmp = named
                prof.check_image(tmp, IMAGE_KINDS[kind], "picture", safe)
            os.chmod(tmp, 0o644)
            n = 1
            while True:         # link() refuses a taken name, so two uploads never share one
                dst = os.path.join(d, safe if n == 1 else f"{base}_{n}{ext}")
                try:
                    os.link(tmp, dst)
                    break
                except FileExistsError:
                    n += 1
        finally:
            os.unlink(tmp)
        return os.path.relpath(dst, self.dir).replace(os.sep, "/")

    def icon_names(self) -> list:
        d = os.path.join(REPO, "resources", "icons", "color", "48")
        return sorted(f[:-4] for f in os.listdir(d) if f.endswith(".png")) if os.path.isdir(d) else []

    # -- build ----------------------------------------------------------------

    def start_build(self, boot_test: bool) -> None:
        out = os.path.join(REPO, "build", "impossible-os-custom.iso")
        cmd = ["bash", os.path.join(REPO, "scripts", "make-iso.sh"), "--profile", self.dir, "--out", out]
        if boot_test:
            cmd.append("--boot-test")
        with self.lock:
            if self.build["running"]:
                raise ValueError("a build is already running")
            # A session of its own, so stop_build can end the whole process tree.
            # deadline: make-iso.sh and its boot-test timeouts bound it; stop_build ends it early
            self.proc = proc = subprocess.Popen(cmd, cwd=REPO, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                                stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                                                errors="replace", bufsize=1, start_new_session=True)
            self.build = {**self._idle_build(), "running": True, "began": time.monotonic()}

        def run():
            for line in proc.stdout:
                with self.lock:
                    log = self.build["log"] + line
                    cut = max(0, len(log) - LOG_MAX)
                    self.build["log"] = log[cut:]
                    self.build["start"] += cut
            rc = proc.wait()
            with self.lock:
                self.build.update(running=False, rc=rc, iso=self._iso_info(out) if rc == 0 else None,
                                  seconds=int(time.monotonic() - self.build["began"]))

        threading.Thread(target=run, daemon=True).start()

    @staticmethod
    def _iso_info(path: str) -> dict:
        sha = ""
        if os.path.isfile(path + ".sha256"):
            with open(path + ".sha256", encoding="ascii", errors="replace") as f:
                sha = f.read(64).strip()
        return {"path": path, "windows_path": windows_path(path), "size": os.path.getsize(path), "sha256": sha}

    def build_state(self, seen: int) -> dict:
        """The build's state, with the log from character `seen` on."""
        with self.lock:
            b = dict(self.build)
        if b["running"]:
            b["seconds"] = int(time.monotonic() - b["began"])
        end = b["start"] + len(b["log"])
        at = min(max(seen, b["start"]), end) if seen <= end else b["start"]
        b.update(log=b["log"][at - b["start"]:], start=at, end=end)
        del b["began"]
        return b

    def stop_build(self) -> bool:
        with self.lock:
            if not self.build["running"] or self.proc is None:
                return False
            self.build["cancelled"] = True
            proc = self.proc
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except ProcessLookupError:
            return False
        try:
            proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
        return True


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

        def _file(self, path, ctype, download=False):
            with open(path, "rb") as f:
                self.send_response(200)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(os.fstat(f.fileno()).st_size))
                self.send_header("X-Content-Type-Options", "nosniff")
                if download:
                    self.send_header("Content-Disposition", f'attachment; filename="{os.path.basename(path)}"')
                self.end_headers()
                shutil.copyfileobj(f, self.wfile, 1 << 20)

        def _body_json(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n > 8 << 20:
                raise ValueError("request too large")
            body = json.loads(self.rfile.read(n) or b"{}")
            if not isinstance(body, dict):
                raise ValueError("a JSON object was expected")
            return body

        def _refused(self) -> bool:
            """Answer and return True for a request that is not from this page."""
            # The Host must be this machine's loopback name: a site whose name
            # is re-pointed at 127.0.0.1 (DNS rebinding) sends its own name.
            host = self.headers.get("Host", "")
            origin = self.headers.get("Origin")
            if urllib.parse.urlsplit("//" + host).hostname not in ("127.0.0.1", "localhost", "::1"):
                self._json({"error": "open the studio at http://127.0.0.1"}, 403)
                return True
            if origin is not None and urllib.parse.urlparse(origin).netloc != host:
                self._json({"error": "cross-origin request refused"}, 403)
                return True
            return False

        def _answer(self, route):
            """Run one route; every failure becomes a JSON error the page shows."""
            try:
                if self._refused():
                    return
                u = urllib.parse.urlparse(self.path)
                q = {k: v[0] for k, v in urllib.parse.parse_qs(u.query).items()}
                if route(u.path, q) is NotImplemented:
                    self._json({"error": "not found"}, 404)
            except ConnectionError:
                self.close_connection = True         # the browser went away
            except urllib.error.HTTPError as e:
                host = urllib.parse.urlparse(e.url or "").hostname
                self._json({"error": gh_error(e) if host == "api.github.com"
                            else f"the download failed: {e.code} {e.reason}"}, 502)
            except (urllib.error.URLError, TimeoutError) as e:
                self._json({"error": f"network: {getattr(e, 'reason', e)}"}, 502)
            except (ValueError, prof.ProfileError, OSError) as e:
                self._json({"error": str(e)}, 400)
            except Exception as e:  # a bug here must reach the page, not hang it
                traceback.print_exc()
                self._json({"error": f"internal error: {type(e).__name__}: {e}"}, 500)

        def do_GET(self):
            self._answer(self._get)

        def do_PUT(self):
            self._answer(self._put)

        def do_POST(self):
            self._answer(self._post)

        def _get(self, path, q):
            if path in ("/", "/index.html"):
                return self._file(os.path.join(HERE, "static", "index.html"), "text/html; charset=utf-8")
            if path == "/api/profile":
                p = studio.load()
                return self._json({"profile": p, "app_info": [studio.app_info(a) for a in p["apps"]],
                                   "coverage": prof.COVERAGE, "icons": studio.icon_names(), "dir": studio.dir,
                                   "programs": studio.programs(p), "unused": studio.unused()})
            if path == "/api/check":
                return self._json(studio.check())
            if path == "/api/local":
                return self._json(studio.local_list(q.get("dir", "")))
            if path == "/api/github/search":
                return self._json(studio.gh_search(q.get("q", ""), q.get("sort", ""), int(q.get("page", "1"))))
            if path == "/api/github/releases":
                return self._json({"releases": studio.gh_releases(q.get("repo", ""))})
            if path == "/api/build":
                return self._json(studio.build_state(int(q.get("seen", "0"))))
            if path == "/api/iso":
                iso = studio.build_state(0)["iso"]
                if not iso:
                    return self._json({"error": "build an ISO first"}, 404)
                return self._file(iso["path"], "application/octet-stream", download=True)
            if path == "/api/icon":
                name, size = q.get("name", ""), q.get("size", "48")
                if not re.fullmatch(r"[a-z0-9_]{1,48}", name) or not size.isdigit():
                    return self._json({"error": "bad icon"}, 400)
                for ic in studio.load()["icons"]:
                    if ic.get("name") == name:
                        return self._file(prof._payload(studio.dir, ic.get("file", ""), name), "image/png")
                full = os.path.join(REPO, "resources", "icons", "color", size, name + ".png")
                if os.path.isfile(full):
                    return self._file(full, "image/png")
                return self._json({"error": "no such icon"}, 404)
            if path.startswith("/payload/"):
                full = prof._payload(studio.dir, urllib.parse.unquote(path.lstrip("/")), "file")
                ctype = {".png": "image/png", ".jpg": "image/jpeg", ".jpeg": "image/jpeg",
                         ".bmp": "image/bmp"}.get(os.path.splitext(full)[1].lower(), "application/octet-stream")
                return self._file(full, ctype)
            return NotImplemented

        def _put(self, path, _q):
            if path != "/api/profile":
                return NotImplemented
            p = self._body_json().get("profile")
            if not isinstance(p, dict) or p.get("schema") != prof.SCHEMA:
                return self._json({"error": "profile with schema 1 expected"}, 400)
            prof.merged(p)                          # refuses sections of the wrong shape
            with studio.lock:
                studio.save(p)
            return self._json(studio.check())

        def _post(self, path, q):
            if path == "/api/upload":
                n = int(self.headers.get("Content-Length") or 0)
                if n <= 0 or n > UPLOAD_MAX:
                    return self._json({"error": "empty or larger than 2 GiB"}, 400)
                kind = q.get("kind", "")
                rel = studio.store_stream(kind, q.get("name", "file"), self.rfile, n)
                return self._json(studio._app(rel, source="import") if kind == "apps"
                                  else {"file": rel, "size": n})
            if path == "/api/build/stop":
                return self._json({"stopped": studio.stop_build()})
            b = self._body_json()
            if path == "/api/local/add":
                return self._json(studio.local_add(str(b.get("path", ""))))
            if path == "/api/url/add":
                return self._json(studio.url_add(str(b.get("url", "")).strip()))
            if path == "/api/github/add":
                return self._json(studio.gh_add(str(b.get("repo", "")), str(b.get("url", "")),
                                                str(b.get("name") or "asset"), str(b.get("label") or ""),
                                                str(b.get("digest") or "")))
            if path == "/api/clean":
                return self._json(studio.clean([str(x) for x in b.get("files", [])]))
            if path == "/api/build":
                studio.start_build(bool(b.get("boot_test")))
                return self._json({"started": True})
            return NotImplemented

    return Handler


def open_browser(url: str) -> None:
    """Open the page when there is a desktop to open it on."""
    try:
        if shutil.which("wslview"):
            subprocess.run(["wslview", url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
        elif os.path.exists("/proc/sys/fs/binfmt_misc/WSLInterop") and shutil.which("explorer.exe"):
            subprocess.run(["explorer.exe", url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
        elif sys.platform in ("darwin", "win32") or os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
            webbrowser.open(url)
    except (OSError, subprocess.SubprocessError, webbrowser.Error):
        pass  # fail-direction: the address is already printed


def bind(port: int | None, studio: Studio) -> ThreadingHTTPServer:
    """The asked port, or the first free one from 8642."""
    for p in [port] if port is not None else range(8642, 8662):
        try:
            return ThreadingHTTPServer(("127.0.0.1", p), make_handler(studio))
        except OSError as e:
            err = e
    raise err


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="ISO Studio: edit an ISO profile and build the ISO.")
    ap.add_argument("--profile", default=os.path.join(REPO, "iso-profiles", "default"))
    ap.add_argument("--port", type=int, help="port to listen on (default: the first free one from 8642)")
    ap.add_argument("--no-open", action="store_true", help="do not open the page in the browser")
    a = ap.parse_args(argv)
    studio = Studio(a.profile)
    try:
        srv = bind(a.port, studio)
    except (OSError, OverflowError) as e:
        print(f"[iso-studio] cannot listen on port {a.port or 8642}: {e}. "
              "Is the studio already running? Try another --port.", file=sys.stderr)
        return 2
    url = f"http://127.0.0.1:{srv.server_address[1]}/"
    print(f"[iso-studio] profile {studio.dir}", file=sys.stderr)
    print(f"[iso-studio] open {url}  (Ctrl+C stops)", file=sys.stderr)
    if not a.no_open:
        threading.Thread(target=open_browser, args=(url,), daemon=True).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        studio.stop_build()
    return 0


if __name__ == "__main__":
    sys.exit(main())
