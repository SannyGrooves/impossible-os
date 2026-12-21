#!/usr/bin/env python3
"""Private local visual-test page builder and scheduler for Impossible SDK.

Builds only the stored-reference visual comparison tests from an isolated clean
detached checkout of the newest green main push, runs them through Bosun on the
private desktop (never touching the active working tree or showing windows on
screen), and atomically updates build/<host>/visual with commit SHA, UTC build
timestamp, PASS/FAIL badge, and behind-main status. Zero CI uploads or Pages
publishing.
"""
import argparse
import contextlib
import datetime
import hashlib
import json
import os
import re
import shlex
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import uuid
import zlib
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
TESTS_DIR = ROOT / "tests"
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import frames

STORE_MARKER = ".impossible-visual-store"
COMPLETE_MARKER = ".complete"
PUBLISHED_MARKER = ".impossible-visual-published"
VISUAL_TARGET = "control-shots"
VISUAL_TESTS = (
    "test_ui.Drawing.test_rounded_clips_and_group_opacity_100_to_300",
    "test_ui.Drawing.test_buttons_match_real_winui",
    "test_ui.Drawing.test_all_stored_controls_match_winui",
)
MAX_RELEASES = 2
CREATE_NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000)


class VisualPageError(RuntimeError):
    """Base error for private visual page operations."""


class LockBusyError(VisualPageError):
    """Raised when another updater instance holds the store lock."""


class UnsupportedHostError(VisualPageError):
    """Raised on standalone Linux without WSL/Windows execution support."""


class MissingBosunError(VisualPageError):
    """Raised when Bosun is required but cannot be found."""


class StoreBoundaryError(VisualPageError):
    """Raised when the configured store path violates safety boundaries."""


class InfraFailureError(VisualPageError):
    """Raised when build, launcher, or dump validation fails before a valid comparison."""


def _utc_now():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _host_platform():
    return "windows" if os.name == "nt" else "linux"


def repo_key(repo_root):
    """Return a stable short identifier for repo_root."""
    resolved = os.path.realpath(str(Path(repo_root)))
    return hashlib.sha256(resolved.encode("utf-8")).hexdigest()[:12]


def _store_pointer_path(repo_root=ROOT):
    """Return the external pointer file recording a custom --store for repo_root."""
    key = repo_key(repo_root)
    if os.name == "nt":
        local_app = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
        return Path(local_app) / "ImpossibleSDKVisual" / f"{key}.store-path"
    xdg_state = os.environ.get("XDG_STATE_HOME") or str(Path.home() / ".local" / "state")
    return Path(xdg_state) / "impossible-sdk-visual" / f"{key}.store-path"


def _record_configured_store(repo_root, store):
    """Persist the resolved store path so non-visual builds can restore build/<host>/visual after cleans."""
    ptr = _store_pointer_path(repo_root)
    try:
        frames._atomic_write_bytes(ptr, (os.path.realpath(str(store)) + "\n").encode("utf-8"))
    except OSError as exc:
        sys.stderr.write(f"visual_page: could not record store pointer {ptr}: {exc}\n")


def resolve_configured_store(repo_root=ROOT, *, store=None):
    """Resolve store in order: explicit arg, IMPOSSIBLE_VISUAL_STORE, recorded custom pointer, default."""
    if store is not None:
        return Path(store)
    override = os.environ.get("IMPOSSIBLE_VISUAL_STORE", "").strip()
    if override:
        return Path(override)
    ptr = _store_pointer_path(repo_root)
    if ptr.is_file():
        try:
            recorded = ptr.read_text(encoding="utf-8", errors="replace").strip()
            if recorded and (Path(recorded) / STORE_MARKER).is_file():
                return Path(recorded)
        except OSError as exc:
            sys.stderr.write(f"visual_page: could not read store pointer {ptr}: {exc}\n")
    return default_store_root(repo_root)
def default_store_root(repo_root=ROOT):
    """Return the default persistent store path outside all CI caches and the repo."""
    override = os.environ.get("IMPOSSIBLE_VISUAL_STORE", "").strip()
    if override:
        return Path(override)
    key = repo_key(repo_root)
    if os.name == "nt":
        local_app = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
        return Path(local_app) / "ImpossibleSDKVisual" / key
    xdg_state = os.environ.get("XDG_STATE_HOME") or str(Path.home() / ".local" / "state")
    return Path(xdg_state) / "impossible-sdk-visual" / key


def _paths_overlap(a, b):
    """Return True if resolved path a is equal to, inside, or an ancestor of resolved path b."""
    pa = Path(os.path.realpath(str(a)))
    pb = Path(os.path.realpath(str(b)))
    return pa == pb or pa.is_relative_to(pb) or pb.is_relative_to(pa)


def _forbidden_store_roots(repo_root):
    repo_root = Path(repo_root)
    roots = [
        repo_root,
        repo_root / ".git",
        repo_root / "build",
        Path.home() / ".cache" / "impossible-sdk",
        Path.home() / "AppData" / "Local" / "ImpossibleSDK",
    ]
    local_app = os.environ.get("LOCALAPPDATA")
    if local_app:
        roots.append(Path(local_app) / "ImpossibleSDK")
    return roots


def validate_store_root(store, repo_root=ROOT):
    """Validate that store is disjoint from the repo, build tree, CI caches, and unowned dirs."""
    store = Path(store)
    if store.is_symlink():
        raise StoreBoundaryError(f"visual store path must not be a symlink: {store}")
    resolved = Path(os.path.realpath(str(store)))
    for forbidden in _forbidden_store_roots(repo_root):
        if _paths_overlap(resolved, forbidden):
            raise StoreBoundaryError(
                f"visual store {resolved} overlaps forbidden path {os.path.realpath(str(forbidden))}"
            )
    if resolved.exists():
        if not resolved.is_dir():
            raise StoreBoundaryError(f"visual store path is not a directory: {resolved}")
        marker = resolved / STORE_MARKER
        entries = list(resolved.iterdir())
        if entries and not marker.is_file():
            raise StoreBoundaryError(
                f"refusing to use pre-existing non-empty directory without {STORE_MARKER}: {resolved}"
            )
    else:
        resolved.mkdir(parents=True, exist_ok=True)
    marker = resolved / STORE_MARKER
    expected_repo = os.path.realpath(str(repo_root))
    if not marker.is_file():
        marker.write_text(f"repo={expected_repo}\n", encoding="utf-8")
    else:
        recorded = ""
        for line in marker.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("repo="):
                recorded = line.split("=", 1)[1].strip()
                break
        if recorded != expected_repo:
            raise StoreBoundaryError(
                f"visual store {resolved} belongs to repository {recorded or '<unknown>'}, not {expected_repo}"
            )
    return resolved


@contextlib.contextmanager
def store_lock(store, *, nonblocking=True):
    """Acquire an exclusive lock on <store>/updater.lock."""
    store = Path(store)
    store.mkdir(parents=True, exist_ok=True)
    lock_path = store / "updater.lock"
    fp = open(lock_path, "a+b")
    try:
        if os.name == "nt":
            import msvcrt
            mode = msvcrt.LK_NBLCK if nonblocking else msvcrt.LK_LOCK
            try:
                msvcrt.locking(fp.fileno(), mode, 1)
            except OSError as exc:
                raise LockBusyError(f"updater lock busy: {lock_path}") from exc
        else:
            import fcntl
            flags = fcntl.LOCK_EX | (fcntl.LOCK_NB if nonblocking else 0)
            try:
                fcntl.flock(fp.fileno(), flags)
            except BlockingIOError as exc:
                raise LockBusyError(f"updater lock busy: {lock_path}") from exc
        yield lock_path
    finally:
        try:
            if os.name == "nt":
                import msvcrt
                fp.seek(0)
                msvcrt.locking(fp.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                import fcntl
                fcntl.flock(fp.fileno(), fcntl.LOCK_UN)
        except OSError as exc:
            sys.stderr.write(f"visual_page: unlock failed on {lock_path}: {exc}\n")
        fp.close()


def is_wsl_with_windows_interop():
    """Return True on WSL when wslpath and Windows python.exe interop are available."""
    if os.name == "nt":
        return False
    try:
        proc_ver = Path("/proc/version").read_text(encoding="utf-8", errors="ignore").lower()
    except OSError:
        return False
    return "microsoft" in proc_ver and bool(shutil.which("wslpath")) and bool(shutil.which("python.exe"))


def ensure_supported_host():
    """Refuse standalone Linux without WSL/Windows execution support."""
    if os.name == "nt":
        return
    if is_wsl_with_windows_interop():
        return
    raise UnsupportedHostError(
        "visual_page requires Windows or WSL with Windows interop; standalone Linux cannot run Windows visual tests"
    )


def resolve_bosun(env=None):
    """Resolve the absolute path to bosun, checking PATH and $HOME/bin/bosun."""
    environ = os.environ if env is None else env
    path_str = environ.get("PATH", "")
    found = shutil.which("bosun", path=path_str)
    if found:
        return found
    candidate = Path.home() / "bin" / ("bosun.exe" if os.name == "nt" else "bosun")
    if candidate.is_file() and os.access(candidate, os.X_OK):
        return str(candidate)
    return None


def _kill_process_tree(proc):
    if proc.poll() is not None:
        return
    if os.name == "nt":
        subprocess.run(
            ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            creationflags=CREATE_NO_WINDOW,
        )
    else:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError as exc:
            sys.stderr.write(f"visual_page: process group {proc.pid} already exited: {exc}\n")
    try:
        proc.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        proc.kill()


def _run_tree_kill(cmd, *, cwd=None, env=None, timeout=600, capture_output=True):
    """Run a subprocess in its own process group and kill the whole tree on timeout or cancellation."""
    kwargs = {
        "cwd": str(cwd) if cwd else None,
        "env": env,
        "stdin": subprocess.DEVNULL,
    }
    if capture_output:
        kwargs["stdout"] = subprocess.PIPE
        kwargs["stderr"] = subprocess.PIPE
        kwargs["text"] = True
    if os.name == "nt":
        kwargs["creationflags"] = CREATE_NO_WINDOW | getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
    else:
        kwargs["start_new_session"] = True
    proc = subprocess.Popen(cmd, **kwargs)
    try:
        stdout, stderr = proc.communicate(timeout=timeout)
        return subprocess.CompletedProcess(cmd, proc.returncode, stdout, stderr)
    except BaseException:
        _kill_process_tree(proc)
        raise


def _redact_url_creds(text):
    """Strip userinfo credentials from any URL before logging or persisting error messages."""
    return re.sub(r"([a-zA-Z][a-zA-Z0-9+.-]*://)[^/\s@]+@", r"\1***@", str(text or ""))


def _git_output(cwd, args, *, timeout=120):
    cp = _run_tree_kill(["git", *args], cwd=cwd, timeout=timeout)
    if cp.returncode != 0:
        safe_args = " ".join(_redact_url_creds(a) for a in args)
        safe_err = _redact_url_creds((cp.stderr or "").strip())
        raise InfraFailureError(f"git {safe_args} failed ({cp.returncode}): {safe_err}")
    return cp.stdout.strip()


def parse_github_slug(remote_url):
    """Extract 'owner/repo' from a GitHub HTTPS or SSH remote URL, or return None."""
    url = str(remote_url or "").strip()
    m = re.search(r"github\.com[:/]([^/\s]+/[^/\s]+?)(?:\.git)?$", url)
    return m.group(1) if m else None


def sync_isolated_checkout(store, repo_root, *, remote_url=None):
    """Clone or fetch origin/main into <store>/repo without touching repo_root."""
    store = Path(store)
    checkout = store / "repo"
    if remote_url is None:
        remote_url = _git_output(repo_root, ["remote", "get-url", "origin"])
    if not (checkout / ".git").exists():
        if checkout.exists():
            shutil.rmtree(checkout)
        clone_args = ["clone", "--no-checkout", "--origin", "origin"]
        if (Path(repo_root) / ".git").exists():
            clone_args.extend(["--reference-if-able", str(repo_root), "--dissociate"])
        clone_args.extend([remote_url, str(checkout)])
        _git_output(store, clone_args, timeout=300)
    else:
        _git_output(checkout, ["remote", "set-url", "origin", remote_url])
    _git_output(checkout, ["fetch", "--prune", "origin", "main"], timeout=300)
    main_sha = _git_output(checkout, ["rev-parse", "origin/main"])
    # A push can merge a newer green origin/main as its second parent.
    ancestry_raw = _git_output(checkout, ["rev-list", "--topo-order", "origin/main"])
    ancestry = [line.strip() for line in ancestry_raw.splitlines() if line.strip()]
    return checkout, main_sha, ancestry, remote_url


def checkout_clean_commit(checkout, commit_sha):
    """Detached-checkout commit_sha in the isolated repo and clean untracked files."""
    _git_output(checkout, ["checkout", "--detach", "--force", commit_sha], timeout=120)
    _git_output(checkout, ["clean", "-ffdx"], timeout=120)
    subject = _git_output(checkout, ["log", "-1", "--format=%s", commit_sha])
    return subject


def select_newest_green_commit(runs, ancestry):
    """Select the newest commit in origin/main ancestry with a green push build.yml run.

    Filters strictly to event=='push', headBranch=='main', status=='completed',
    conclusion=='success', and orders strictly by ancestry index (origin/main tip first),
    so older reruns, out-of-order completions, and PR runs never displace a newer commit.
    """
    green_by_sha = {}
    for run in runs or ():
        if not isinstance(run, dict):
            continue
        if str(run.get("event") or "").lower() != "push":
            continue
        if str(run.get("headBranch") or "") != "main":
            continue
        if str(run.get("status") or "").lower() != "completed":
            continue
        if str(run.get("conclusion") or "").lower() != "success":
            continue
        sha = str(run.get("headSha") or "").strip().lower()
        if not sha:
            continue
        run_id = run.get("databaseId")
        prev = green_by_sha.get(sha)
        if prev is None or (int(run_id or 0) > int(prev.get("databaseId") or 0)):
            green_by_sha[sha] = run
    for sha in ancestry:
        key = sha.strip().lower()
        if key in green_by_sha:
            chosen = green_by_sha[key]
            return key, chosen.get("databaseId")
    return None, None


def fetch_green_runs(repo_slug, *, max_pages=10):
    """Fetch completed push runs of build.yml on main via paginated GitHub API."""
    if not repo_slug:
        raise InfraFailureError("could not determine GitHub owner/repo slug from origin remote")
    gh = shutil.which("gh")
    if not gh:
        raise InfraFailureError("gh CLI not found on PATH")
    runs = []
    for page in range(1, max(1, int(max_pages)) + 1):
        endpoint = (
            f"repos/{repo_slug}/actions/workflows/build.yml/runs"
            f"?branch=main&event=push&status=completed&per_page=100&page={page}"
        )
        cp = _run_tree_kill([gh, "api", endpoint], timeout=60)
        if cp.returncode != 0:
            raise InfraFailureError(f"gh api {endpoint} failed ({cp.returncode}): {_redact_url_creds(cp.stderr.strip())}")
        try:
            data = json.loads(cp.stdout or "{}")
        except ValueError as exc:
            raise InfraFailureError(f"gh api returned invalid JSON: {exc}") from exc
        page_runs = data.get("workflow_runs") if isinstance(data, dict) else None
        if not isinstance(page_runs, list):
            raise InfraFailureError("gh api response missing workflow_runs list")
        for r in page_runs:
            if not isinstance(r, dict):
                continue
            runs.append({
                "databaseId": r.get("id"),
                "headSha": r.get("head_sha"),
                "headBranch": r.get("head_branch"),
                "event": r.get("event"),
                "status": r.get("status"),
                "conclusion": r.get("conclusion"),
                "createdAt": r.get("created_at"),
                "updatedAt": r.get("updated_at"),
            })
        if len(page_runs) < 100 or any(
            str(r.get("conclusion") or "").lower() == "success" for r in page_runs if isinstance(r, dict)
        ):
            break
    return runs


LEGACY_CASE_IDS = frozenset({
    "button-Normal-Dark", "button-PointerOver-Dark", "button-Pressed-Dark", "button-Disabled-Dark",
    "button-Normal-Light", "button-PointerOver-Light", "button-Pressed-Light", "button-Disabled-Light",
    "accent-Normal-Dark", "accent-PointerOver-Dark", "accent-Pressed-Dark", "accent-Disabled-Dark",
    "accent-Normal-Light", "accent-PointerOver-Light", "accent-Pressed-Light", "accent-Disabled-Light",
    "probe-r4-s1", "probe-r8-s1", "probe-r16-s1",
    "probe-r4-s15", "probe-r8-s15", "probe-r16-s15",
    "probe-r4-s2", "probe-r8-s2", "probe-r16-s2",
    "probe-asym-s1",
})


def expected_visual_cases(checkout):
    """Return dict[(test_name, case_name), (expected_w, expected_h)] covering every raster stored case."""
    cases = {
        ("test_rounded_clips_and_group_opacity_100_to_300", "probe-r8-s1_0"): (64, 64),
        ("test_rounded_clips_and_group_opacity_100_to_300", "probe-r8-s1_5"): (96, 96),
        ("test_rounded_clips_and_group_opacity_100_to_300", "probe-r8-s2_0"): (128, 128),
    }
    cases_json = Path(checkout) / "tests" / "reference" / "cases.json"
    if not cases_json.is_file():
        raise InfraFailureError(f"missing reference manifest: {cases_json}")
    manifest = json.loads(cases_json.read_text(encoding="utf-8"))
    for c in manifest.get("cases", []):
        if c.get("basis") == "compiled-template" or not c.get("file"):
            continue
        cid = c.get("id") or c.get("name")
        w = int(c.get("width") or 0)
        h = int(c.get("height") or 0)
        dims = (w, h) if (w > 0 and h > 0) else None
        if cid in LEGACY_CASE_IDS:
            if c.get("control") == "probe":
                case_name = c.get("id") or c["name"]
            else:
                case_name = c.get("id") or f"{c['control']} {c['state']} {c['theme']}"
            cases[("test_buttons_match_real_winui", case_name)] = dims
        else:
            cases[("test_all_stored_controls_match_winui", cid)] = dims
    return cases


def _verify_png_file(png_path, expected_dims=None):
    """Decode and verify PNG signature, chunk CRCs, IHDR dimensions, and zlib IDAT payload."""
    try:
        data = png_path.read_bytes()
    except OSError as exc:
        raise InfraFailureError(f"cannot read visual PNG {png_path}: {exc}") from exc
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        raise InfraFailureError(f"invalid PNG header in {png_path}")
    pos = 8
    width = height = bit_depth = color_type = None
    idat_parts = []
    saw_iend = False
    while pos + 12 <= len(data):
        clen = struct.unpack(">I", data[pos:pos + 4])[0]
        ctype = data[pos + 4:pos + 8]
        cend = pos + 8 + clen
        if cend + 4 > len(data):
            raise InfraFailureError(f"truncated PNG chunk {ctype!r} in {png_path}")
        cdata = data[pos + 8:cend]
        crc_stored = struct.unpack(">I", data[cend:cend + 4])[0]
        crc_calc = zlib.crc32(ctype + cdata) & 0xFFFFFFFF
        if crc_stored != crc_calc:
            raise InfraFailureError(f"corrupt PNG CRC in chunk {ctype!r} of {png_path}")
        if ctype == b"IHDR":
            if clen != 13:
                raise InfraFailureError(f"invalid IHDR length in {png_path}")
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", cdata)
            if width <= 0 or height <= 0 or comp != 0 or filt != 0 or interlace != 0:
                raise InfraFailureError(f"unsupported IHDR parameters in {png_path}")
        elif ctype == b"IDAT":
            idat_parts.append(cdata)
        elif ctype == b"IEND":
            saw_iend = True
            pos = cend + 4
            break
        pos = cend + 4
    if not saw_iend or width is None or not idat_parts:
        raise InfraFailureError(f"incomplete PNG structure in {png_path}")
    if expected_dims is not None and (width, height) != expected_dims:
        raise InfraFailureError(
            f"PNG dimension mismatch in {png_path}: got {width}x{height}, expected {expected_dims[0]}x{expected_dims[1]}"
        )
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None or bit_depth != 8:
        raise InfraFailureError(f"unsupported PNG color_type={color_type} bit_depth={bit_depth} in {png_path}")
    try:
        raw = zlib.decompress(b"".join(idat_parts))
    except zlib.error as exc:
        raise InfraFailureError(f"corrupt PNG zlib stream in {png_path}: {exc}") from exc
    expected_raw = height * (1 + width * channels)
    if len(raw) != expected_raw:
        raise InfraFailureError(
            f"truncated PNG scanlines in {png_path}: got {len(raw)} bytes, expected {expected_raw}"
        )
    stride = 1 + width * channels
    for row in range(height):
        filt_byte = raw[row * stride]
        if filt_byte > 4:
            raise InfraFailureError(
                f"invalid PNG scanline filter byte {filt_byte} at row {row} in {png_path}"
            )
    return width, height


def validate_staged_visual_dump(staging_dir, run_id, expected_cases):
    """Validate run_id, exact expected case inventory (no missing/extra/duplicate), and decodable PNG triplets."""
    staging_dir = Path(staging_dir)
    manifest_path = staging_dir / "manifest.json"
    if not manifest_path.is_file():
        raise InfraFailureError(f"visual tests produced no manifest.json in {staging_dir}")
    try:
        loaded = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise InfraFailureError(f"corrupt manifest.json in {staging_dir}: {exc}") from exc
    if not isinstance(loaded, dict) or loaded.get("run_id") != run_id:
        raise InfraFailureError(
            f"manifest run_id mismatch: expected {run_id!r}, got {loaded.get('run_id') if isinstance(loaded, dict) else None!r}"
        )
    entries = loaded.get("entries")
    if not isinstance(entries, list):
        raise InfraFailureError("manifest.json missing entries list")
    expected_dims_map = expected_cases if isinstance(expected_cases, dict) else {k: None for k in expected_cases}
    expected_keys = set(expected_dims_map.keys())
    seen = set()
    failed_cases = []
    for entry in entries:
        if not isinstance(entry, dict):
            raise InfraFailureError("manifest entry is not an object")
        key = (str(entry.get("test") or ""), str(entry.get("case") or ""))
        if key in seen:
            raise InfraFailureError(f"duplicate visual dump entry for {key[0]}::{key[1]}")
        seen.add(key)
        if not entry.get("passed"):
            failed_cases.append(f"{key[0]}::{key[1]}")
        case_dir = staging_dir / str(entry.get("test_dir") or "") / str(entry.get("case_dir") or "")
        exp_dims = expected_dims_map.get(key)
        triplet_dims = None
        for png_name in ("ours.png", "reference.png", "diff.png"):
            png_path = case_dir / png_name
            if not png_path.is_file():
                raise InfraFailureError(f"missing visual PNG {png_path}")
            dims = _verify_png_file(png_path, expected_dims=exp_dims)
            if triplet_dims is None:
                triplet_dims = dims
            elif dims != triplet_dims:
                raise InfraFailureError(f"mismatched triplet dimensions in {case_dir}: {png_name} is {dims} != {triplet_dims}")
    missing = sorted(expected_keys - seen)
    if missing:
        raise InfraFailureError(f"incomplete visual dump: missing {len(missing)} expected cases (first: {missing[:3]})")
    extra = sorted(seen - expected_keys)
    if extra:
        raise InfraFailureError(f"unexpected extra visual dump cases: {len(extra)} (first: {extra[:3]})")
    return loaded, failed_cases


def build_clean_test_env(base_env, *, checkout, iso_build, staging_dir, run_id):
    """Build child environment stripping CI/visible overrides so §32 private desktop runs invisibly."""
    env = dict(base_env)
    for k in ("CI", "GITHUB_ACTIONS", "IMPOSSIBLE_VISIBLE_DESKTOP", "IMPOSSIBLE_DISPLAY", "IMPOSSIBLE_PRIVATE_DESKTOP_ACTIVE"):
        env.pop(k, None)
    env["IMPOSSIBLE_BUILD"] = str(iso_build)
    env["IMPOSSIBLE_SDK_DIR"] = str(checkout)
    env["IMPOSSIBLE_VISUAL_DUMP"] = "1"
    env["IMPOSSIBLE_VISUAL_DUMP_RUN_ID"] = str(run_id)
    env["IMPOSSIBLE_VISUAL_DIR"] = str(staging_dir)
    return env


def run_visual_build_and_tests(
    checkout,
    iso_build,
    staging_dir,
    run_id,
    *,
    use_bosun=True,
    env=None,
    timeout=600,
):
    """Build only control-shots and run only the stored-reference visual tests."""
    checkout = Path(checkout)
    iso_build = Path(iso_build)
    staging_dir = Path(staging_dir)
    staging_dir.mkdir(parents=True, exist_ok=True)
    base_env = os.environ if env is None else env
    child_env = build_clean_test_env(
        base_env,
        checkout=checkout,
        iso_build=iso_build,
        staging_dir=staging_dir,
        run_id=run_id,
    )

    if use_bosun:
        bosun_bin = resolve_bosun(base_env)
        if not bosun_bin:
            raise MissingBosunError("bosun executable not found on PATH or ~/bin/bosun")
        # Admission can take longer than the job. The admitted worker owns the deadline.
        worker = (
            "import sys, os\n"
            "sys.path.insert(0, sys.argv[1])\n"
            "from visual_page import _visual_job, Path\n"
            "rc, output = _visual_job(Path.cwd(), Path(os.environ['IMPOSSIBLE_BUILD']), "
            "Path(os.environ['IMPOSSIBLE_VISUAL_DIR']), os.environ, float(sys.argv[2]))\n"
            "print(output)\n"
            # Reserve a distinct exit for a completed comparison with failed assertions.
            "sys.exit(42 if rc == 1 else rc)\n"
        )
        cmd = [bosun_bin, "run", "--", sys.executable, "-B", "-c", worker, str(TOOLS_DIR), str(timeout)]
        result = _run_tree_kill(cmd, cwd=checkout, env=child_env, timeout=None)
        output = "\n".join(part for part in (result.stdout, result.stderr) if part)
        if result.returncode not in (0, 42):
            raise InfraFailureError(f"visual job failed ({result.returncode}): {output[-2000:]}")
        return (1 if result.returncode == 42 else 0), output

    return _visual_job(checkout, iso_build, staging_dir, child_env, timeout)


def _visual_job(checkout, iso_build, staging_dir, child_env, timeout):
    deadline = time.monotonic() + timeout
    # 1. Configure & build only the visual comparison target using the detached checkout's build.py contract
    # (falling back to this repo's tools/build.py when an older commit lacks targets= support).
    build_code = (
        "import inspect, sys\n"
        "from pathlib import Path\n"
        "root, out, target, helper_tools = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], Path(sys.argv[4])\n"
        "sys.path.insert(0, str(root / 'tools'))\n"
        "import build as b\n"
        "if 'targets' in inspect.signature(b.build).parameters:\n"
        "    b.build(root, out, test=False, targets=[target])\n"
        "else:\n"
        "    sys.modules.pop('build', None)\n"
        "    sys.path.insert(0, str(helper_tools))\n"
        "    import build as hb\n"
        "    hb.build(root, out, test=False, targets=[target])\n"
    )
    build_cmd = [sys.executable, "-B", "-c", build_code, str(checkout), str(iso_build), VISUAL_TARGET, str(TOOLS_DIR)]
    cp_build = _run_tree_kill(build_cmd, cwd=checkout, env=child_env, timeout=max(0, deadline - time.monotonic()))
    if cp_build.returncode != 0:
        tail = (cp_build.stderr or cp_build.stdout or "")[-2000:]
        raise InfraFailureError(f"isolated {VISUAL_TARGET} build failed ({cp_build.returncode}): {tail}")

    exe_path = iso_build / "test" / f"{VISUAL_TARGET}.exe"
    if not exe_path.is_file():
        raise InfraFailureError(f"expected visual binary missing after build: {exe_path}")
    if not _paths_overlap(exe_path, iso_build):
        raise InfraFailureError(f"visual binary escapes isolated build dir: {exe_path}")

    # 2. Run ONLY the stored-reference visual comparison tests from the detached checkout's tests/ cwd,
    # ensuring even legacy checkouts route control-shots.exe through tools/private_desktop.py.
    iso_visual = iso_build / "visual"
    if iso_visual.exists() or iso_visual.is_symlink():
        shutil.rmtree(iso_visual, ignore_errors=True)
    test_runner_code = (
        "import os, subprocess, sys, unittest\n"
        "from pathlib import Path\n"
        "helper_tools = Path(sys.argv[1])\n"
        "tests = sys.argv[2:]\n"
        "sys.path.insert(0, str(helper_tools))\n"
        "import private_desktop\n"
        "_orig_run = subprocess.run\n"
        "def _wrapped_run(cmd, *a, **kw):\n"
        "    if isinstance(cmd, (list, tuple)) and cmd and str(cmd[0]).lower().endswith('control-shots.exe'):\n"
        "        return private_desktop.run(cmd, *a, **kw)\n"
        "    return _orig_run(cmd, *a, **kw)\n"
        "subprocess.run = _wrapped_run\n"
        "suite = unittest.defaultTestLoader.loadTestsFromNames(tests)\n"
        "res = unittest.TextTestRunner(verbosity=2).run(suite)\n"
        "raise SystemExit(0 if res.wasSuccessful() else 1)\n"
    )
    ut_cmd = [sys.executable, "-B", "-c", test_runner_code, str(TOOLS_DIR), *VISUAL_TESTS]
    cp_test = _run_tree_kill(ut_cmd, cwd=checkout / "tests", env=child_env, timeout=max(0, deadline - time.monotonic()))
    if not (staging_dir / "manifest.json").is_file() and (iso_visual / "manifest.json").is_file():
        shutil.rmtree(staging_dir, ignore_errors=True)
        os.replace(iso_visual, staging_dir)
    combined_out = "\n".join(p for p in (cp_test.stdout, cp_test.stderr) if p).strip()
    return cp_test.returncode, combined_out


def _atomic_symlink_replace(link_path, target_str):
    """Atomically replace link_path with a symlink pointing to target_str on POSIX."""
    link_path = Path(link_path)
    link_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_link = link_path.parent / f".{link_path.name}.tmp.{os.getpid()}.{uuid.uuid4().hex[:8]}"
    try:
        os.symlink(target_str, tmp_link)
        os.replace(tmp_link, link_path)
    except OSError:
        if tmp_link.is_symlink() or tmp_link.exists():
            tmp_link.unlink(missing_ok=True)
        raise


def _swap_directory_fallback(target_path, source_dir):
    """Atomic directory copy-and-swap with backup+rollback (used on WSL and Windows fallback)."""
    target_path = Path(target_path)
    source_dir = Path(source_dir)
    target_path.parent.mkdir(parents=True, exist_ok=True)
    staged_copy = target_path.parent / f".{target_path.name}.copy.{os.getpid()}.{uuid.uuid4().hex[:8]}"
    backup_dir = target_path.parent / f".{target_path.name}.backup.{os.getpid()}.{uuid.uuid4().hex[:8]}"
    shutil.copytree(source_dir, staged_copy, symlinks=False)
    moved_old = False
    old_symlink_target = None
    try:
        if target_path.is_symlink():
            old_symlink_target = os.readlink(target_path)
            target_path.unlink()
        elif target_path.exists():
            os.replace(target_path, backup_dir)
            moved_old = True
        os.replace(staged_copy, target_path)
    except OSError:
        if staged_copy.exists():
            shutil.rmtree(staged_copy, ignore_errors=True)
        if old_symlink_target is not None and not target_path.exists() and not target_path.is_symlink():
            try:
                os.symlink(old_symlink_target, target_path)
            except OSError as rb_exc:
                sys.stderr.write(f"visual_page: symlink rollback failed for {target_path}: {rb_exc}\n")
        elif moved_old and backup_dir.exists() and not target_path.exists():
            try:
                os.replace(backup_dir, target_path)
            except OSError as rb_exc:
                sys.stderr.write(f"visual_page: rollback failed for {target_path}: {rb_exc}\n")
        raise
    if moved_old and backup_dir.exists():
        shutil.rmtree(backup_dir, ignore_errors=True)


def _read_published_marker(directory):
    marker = Path(directory) / PUBLISHED_MARKER
    if not marker.is_file():
        return None
    try:
        return marker.read_text(encoding="utf-8", errors="replace").strip()
    except OSError:
        return None


def ensure_visual_link(store, repo_root, *, build_dir=None):
    """Ensure <build_dir>/visual points to <store>/current without losing the previous page."""
    store = Path(store)
    current = store / "current"
    if not (current / "index.html").is_file():
        return False
    if build_dir is None:
        build_dir = Path(repo_root) / "build" / _host_platform()
    else:
        build_dir = Path(build_dir)
    build_dir.mkdir(parents=True, exist_ok=True)
    target = build_dir / "visual"

    if os.name == "nt":
        # Try symlink first; fall back to atomic backup+swap directory copy if symlink privilege
        # is absent or store/repo span different drive letters (ValueError from os.path.relpath).
        try:
            rel = os.path.relpath(str(current), str(target.parent))
            if target.is_symlink() and os.readlink(target) == rel:
                return True
            if target.exists() and not target.is_symlink():
                cur_id = _read_published_marker(current)
                tgt_id = _read_published_marker(target)
                if cur_id and tgt_id == cur_id:
                    return True
                _swap_directory_fallback(target, current)
                return True
            _atomic_symlink_replace(target, rel)
            return True
        except (OSError, ValueError):
            cur_id = _read_published_marker(current)
            tgt_id = _read_published_marker(target)
            if target.is_dir() and not target.is_symlink() and cur_id and tgt_id == cur_id:
                return True
            _swap_directory_fallback(target, current)
            return True

    if is_wsl_with_windows_interop():
        # Windows blocks remote-to-remote symlinks over \\wsl.localhost by default, so publish a real
        # directory with real files at build/linux/visual and copy only when PUBLISHED_MARKER changes.
        cur_id = _read_published_marker(current)
        tgt_id = _read_published_marker(target)
        if target.is_dir() and not target.is_symlink() and cur_id and tgt_id == cur_id:
            return True
        _swap_directory_fallback(target, current)
        return True

    rel = os.path.relpath(str(current), str(target.parent))
    if target.is_symlink() and os.readlink(target) == rel:
        return True
    if target.exists() and not target.is_symlink():
        # Migrate legacy real directory safely: rename aside, install atomic symlink, then delete legacy.
        legacy = target.parent / f".visual-legacy-{os.getpid()}-{uuid.uuid4().hex[:8]}"
        os.replace(target, legacy)
        try:
            _atomic_symlink_replace(target, rel)
        except OSError:
            if not target.exists() and legacy.exists():
                os.replace(legacy, target)
            raise
        shutil.rmtree(legacy, ignore_errors=True)
        return True
    _atomic_symlink_replace(target, rel)
    return True


def restore_link_if_available(repo_root=ROOT, build_dir=None, *, store=None):
    """Restore build/<host>/visual from the external store if missing (called by tools/build.py)."""
    try:
        st = resolve_configured_store(repo_root, store=store)
        if not (st / STORE_MARKER).is_file():
            return False
        bdir = Path(build_dir) if build_dir is not None else (Path(repo_root) / "build" / _host_platform())
        target = bdir / "visual"
        if target.exists() or target.is_symlink():
            return False
        return ensure_visual_link(st, repo_root, build_dir=bdir)
    except OSError:
        return False


def recover_store(store, repo_root, *, build_dir=None):
    """Clean incomplete staging/releases and reconcile any interrupted legacy migration."""
    store = Path(store)
    staging_root = store / "staging"
    if staging_root.is_dir():
        for child in list(staging_root.iterdir()):
            shutil.rmtree(child, ignore_errors=True)
    releases_root = store / "releases"
    if releases_root.is_dir():
        for child in list(releases_root.iterdir()):
            if child.is_dir() and not (child / COMPLETE_MARKER).is_file():
                shutil.rmtree(child, ignore_errors=True)
    bdir = Path(build_dir) if build_dir is not None else (Path(repo_root) / "build" / _host_platform())
    if bdir.is_dir():
        target = bdir / "visual"
        for copy_tmp in sorted(bdir.glob(".visual.copy.*")):
            shutil.rmtree(copy_tmp, ignore_errors=True)
        for backup_dir in sorted(bdir.glob(".visual.backup.*")):
            if not target.exists() and not target.is_symlink():
                os.replace(backup_dir, target)
            else:
                shutil.rmtree(backup_dir, ignore_errors=True)
        for legacy in sorted(bdir.glob(".visual-legacy-*")):
            if not target.exists() and not target.is_symlink():
                if (store / "current" / "index.html").is_file():
                    ensure_visual_link(store, repo_root, build_dir=bdir)
                    shutil.rmtree(legacy, ignore_errors=True)
                else:
                    os.replace(legacy, target)
            else:
                shutil.rmtree(legacy, ignore_errors=True)


def prune_releases(store, *, keep=MAX_RELEASES):
    """Retain the active current release and the newest previous complete releases up to keep."""
    store = Path(store)
    releases_root = store / "releases"
    if not releases_root.is_dir():
        return
    current = store / "current"
    current_real = os.path.realpath(str(current)) if current.exists() else None
    complete = [
        p for p in releases_root.iterdir()
        if p.is_dir() and (p / COMPLETE_MARKER).is_file()
    ]
    complete.sort(key=lambda p: (p.stat().st_mtime, p.name), reverse=True)
    kept = set()
    if current_real:
        kept.add(current_real)
    for p in complete:
        if len(kept) >= max(1, int(keep)):
            break
        kept.add(os.path.realpath(str(p)))
    for p in complete:
        if os.path.realpath(str(p)) not in kept:
            shutil.rmtree(p, ignore_errors=True)


def promote_staged_release(store, staging_dir, run_id, repo_root, *, build_dir=None):
    """Mark staging_dir complete, move to releases/<run_id>, atomically swap current & visual link."""
    store = Path(store)
    staging_dir = Path(staging_dir)
    releases_root = store / "releases"
    releases_root.mkdir(parents=True, exist_ok=True)
    release_dir = releases_root / run_id
    (staging_dir / PUBLISHED_MARKER).write_text(f"{run_id}\n", encoding="utf-8")
    (staging_dir / COMPLETE_MARKER).write_text(_utc_now() + "\n", encoding="utf-8")
    os.replace(staging_dir, release_dir)

    current = store / "current"
    if os.name == "nt":
        try:
            _atomic_symlink_replace(current, os.path.relpath(str(release_dir), str(store)))
        except OSError:
            _swap_directory_fallback(current, release_dir)
    else:
        _atomic_symlink_replace(current, os.path.relpath(str(release_dir), str(store)))

    ensure_visual_link(store, repo_root, build_dir=build_dir)
    _record_configured_store(repo_root, store)
    prune_releases(store, keep=MAX_RELEASES)
    return release_dir


def refresh_metadata_release(store, repo_root, *, main_sha, ci_run_id=None, build_dir=None):
    """Create a new immutable release copying PNGs from current with updated behind-main / ci_run_id metadata."""
    store = Path(store)
    current = store / "current"
    manifest_path = current / "manifest.json"
    if not manifest_path.is_file():
        return None
    loaded = json.loads(manifest_path.read_text(encoding="utf-8"))
    meta = dict(loaded.get("meta") or {})
    commit = str(meta.get("commit") or "")
    behind_main = bool(commit and main_sha and commit.lower() != main_sha.lower())
    run_id_changed = (ci_run_id is not None and meta.get("ci_run_id") != ci_run_id)
    if meta.get("main_sha") == main_sha and bool(meta.get("behind_main")) == behind_main and not run_id_changed:
        return None

    new_run_id = f"meta-{uuid.uuid4().hex[:12]}"
    staging_dir = store / "staging" / new_run_id
    staging_dir.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(current, staging_dir, ignore=shutil.ignore_patterns(COMPLETE_MARKER, PUBLISHED_MARKER))
    meta["main_sha"] = main_sha
    meta["main_short"] = main_sha[:7]
    meta["behind_main"] = behind_main
    if ci_run_id is not None:
        meta["ci_run_id"] = ci_run_id
    frames.render_visual_index(staging_dir, meta=meta)
    return promote_staged_release(store, staging_dir, new_run_id, repo_root, build_dir=build_dir)


def _state_path(store):
    return Path(store) / "state.json"


def read_state(store):
    path = _state_path(store)
    if not path.is_file():
        return {}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def write_state(store, state):
    path = _state_path(store)
    payload = json.dumps(state, indent=2, sort_keys=True).encode("utf-8")
    frames._atomic_write_bytes(path, payload)


def read_published_meta(store):
    manifest = Path(store) / "current" / "manifest.json"
    if not manifest.is_file():
        return None
    try:
        loaded = json.loads(manifest.read_text(encoding="utf-8"))
        if isinstance(loaded, dict) and isinstance(loaded.get("meta"), dict):
            return loaded["meta"]
    except (OSError, ValueError) as exc:
        sys.stderr.write(f"visual_page: could not read {manifest}: {exc}\n")
    return None


def update_visual_page(
    repo_root=ROOT,
    *,
    store=None,
    build_dir=None,
    commit=None,
    force=False,
    use_bosun=True,
    fetch_runs_fn=None,
    run_tests_fn=None,
    remote_url=None,
    skip_host_check=False,
):
    """Run one update cycle: discover newest green main commit, build/test if needed, publish."""
    repo_root = Path(repo_root).resolve()
    if not skip_host_check:
        ensure_supported_host()
    st = validate_store_root(store if store is not None else default_store_root(repo_root), repo_root)
    state = read_state(st)
    now = _utc_now()

    with store_lock(st, nonblocking=True):
        recover_store(st, repo_root, build_dir=build_dir)
        try:
            checkout, main_sha, ancestry, resolved_remote = sync_isolated_checkout(st, repo_root, remote_url=remote_url)
            slug = parse_github_slug(resolved_remote)
            runs = (fetch_runs_fn or fetch_green_runs)(slug)
            if commit:
                req_sha = _git_output(checkout, ["rev-parse", commit]).lower()
                if req_sha not in {a.lower() for a in ancestry}:
                    raise InfraFailureError(f"commit {req_sha[:7]} is not on origin/main history")
                green_sha, ci_run_id = select_newest_green_commit(runs, [req_sha])
                if not green_sha:
                    raise InfraFailureError(f"commit {req_sha[:7]} has no completed green push build.yml run on main")
            else:
                green_sha, ci_run_id = select_newest_green_commit(runs, ancestry)

            if not green_sha:
                state.update({
                    "last_attempt_at": now,
                    "last_outcome": "no_green_commit",
                    "last_error": "no completed successful push build.yml run found on origin/main",
                    "main_sha": main_sha,
                })
                write_state(st, state)
                return {"action": "no_green_commit", "main_sha": main_sha, "state": state}

            published = read_published_meta(st) or {}
            published_commit = str(published.get("commit") or "").lower()
            if not force and published_commit == green_sha:
                refreshed = refresh_metadata_release(
                    st, repo_root, main_sha=main_sha, ci_run_id=ci_run_id, build_dir=build_dir
                )
                ensure_visual_link(st, repo_root, build_dir=build_dir)
                behind_main = green_sha != main_sha.lower()
                state.update({
                    "last_attempt_at": now,
                    "last_outcome": "metadata_refreshed" if refreshed else "up_to_date",
                    "last_error": "",
                    "published_commit": green_sha,
                    "published_status": published.get("overall_status", "PASS"),
                    "main_sha": main_sha,
                    "behind_main": behind_main,
                    "ci_run_id": ci_run_id or published.get("ci_run_id"),
                })
                write_state(st, state)
                return {
                    "action": "metadata_refreshed" if refreshed else "up_to_date",
                    "status": published.get("overall_status", "PASS"),
                    "commit": green_sha,
                    "main_sha": main_sha,
                    "behind_main": behind_main,
                    "state": state,
                }

            subject = checkout_clean_commit(checkout, green_sha)
            expected = expected_visual_cases(checkout)
            run_id = f"{green_sha[:8]}-{uuid.uuid4().hex[:8]}"
            staging_dir = st / "staging" / run_id
            iso_build = st / "build"

            runner = run_tests_fn or run_visual_build_and_tests
            test_rc, test_output = runner(
                checkout,
                iso_build,
                staging_dir,
                run_id,
                use_bosun=use_bosun,
            )
            try:
                _, failed_cases = validate_staged_visual_dump(staging_dir, run_id, expected)
            except InfraFailureError as exc:
                if test_rc and test_output:
                    raise InfraFailureError(f"{exc}\n{test_output[-2000:]}") from exc
                raise

            # Re-check origin/main after generation in case a newer push landed during the run.
            try:
                _git_output(checkout, ["fetch", "--prune", "origin", "main"], timeout=60)
                latest_main = _git_output(checkout, ["rev-parse", "origin/main"])
            except VisualPageError:
                latest_main = main_sha

            overall_status = "FAIL" if (test_rc != 0 or failed_cases) else "PASS"
            failure_summary = ""
            if overall_status == "FAIL":
                summary_lines = []
                if failed_cases:
                    summary_lines.append("Failed visual cases: " + ", ".join(failed_cases))
                if test_output:
                    summary_lines.append(test_output[-2500:])
                failure_summary = "\n".join(summary_lines).strip()

            meta = {
                "commit": green_sha,
                "commit_short": green_sha[:7],
                "commit_subject": subject,
                "built_at": _utc_now(),
                "ci_run_id": ci_run_id,
                "overall_status": overall_status,
                "test_exit_code": int(test_rc),
                "failure_summary": failure_summary,
                "main_sha": latest_main,
                "main_short": latest_main[:7],
                "behind_main": (green_sha != latest_main.lower()),
            }
            frames.render_visual_index(staging_dir, meta=meta)
            release_dir = promote_staged_release(st, staging_dir, run_id, repo_root, build_dir=build_dir)

            state.update({
                "last_attempt_at": now,
                "last_outcome": "published_fail" if overall_status == "FAIL" else "published_pass",
                "last_error": "",
                "published_commit": green_sha,
                "published_status": overall_status,
                "published_at": meta["built_at"],
                "main_sha": latest_main,
                "behind_main": meta["behind_main"],
                "ci_run_id": ci_run_id,
                "release_dir": str(release_dir),
            })
            write_state(st, state)
            return {
                "action": "published",
                "status": overall_status,
                "commit": green_sha,
                "main_sha": latest_main,
                "behind_main": meta["behind_main"],
                "release_dir": str(release_dir),
                "state": state,
            }
        except (VisualPageError, OSError, subprocess.SubprocessError) as exc:
            err_msg = _redact_url_creds(str(exc))
            state.update({
                "last_attempt_at": now,
                "last_outcome": "infra_error",
                "last_error": err_msg,
            })
            write_state(st, state)
            if isinstance(exc, VisualPageError):
                raise
            raise InfraFailureError(err_msg) from exc


# --- Scheduling (WSL/POSIX user crontab & native Windows Task Scheduler) ---

def _cron_markers(repo_root):
    key = repo_key(repo_root)
    return (
        f"# impossible-sdk-visual-page:{key}:begin",
        f"# impossible-sdk-visual-page:{key}:end",
    )


def _cron_path_value():
    dirs = []

    def add_dir(d):
        if d and d not in dirs:
            dirs.append(d)

    for exe_name in ("bosun", "gh", "git", "python.exe"):
        found = shutil.which(exe_name)
        if found:
            add_dir(str(Path(found).parent))
    add_dir(str(Path(sys.executable).parent))
    for base in (str(Path.home() / "bin"), str(Path.home() / ".local" / "bin"), "/usr/local/bin", "/usr/bin", "/bin"):
        add_dir(base)
    for extra in ("/mnt/c/Windows/System32", "/mnt/c/Windows"):
        if Path(extra).is_dir():
            add_dir(extra)
    return ":".join(dirs)


def build_cron_block(repo_root, store, *, interval_minutes=2, python_bin=None):
    """Build the tagged crontab block with explicit PATH and shell-quoted repo/store paths."""
    begin, end = _cron_markers(repo_root)
    script = Path(repo_root).resolve() / "tools" / "visual_page.py"
    py = python_bin or sys.executable
    log_path = Path(store) / "update.log"
    path_val = _cron_path_value()
    cmd = (
        f"PATH={shlex.quote(path_val)} "
        f"{shlex.quote(str(py))} {shlex.quote(str(script))} update --quiet "
        f"--repo {shlex.quote(str(Path(repo_root).resolve()))} "
        f"--store {shlex.quote(str(Path(store)))} "
        f">> {shlex.quote(str(log_path))} 2>&1"
    )
    return f"{begin}\n*/{int(interval_minutes)} * * * * {cmd}\n{end}\n"


def _strip_cron_block(text, begin, end):
    lines = text.splitlines(keepends=True)
    out = []
    skipping = False
    for line in lines:
        stripped = line.strip()
        if stripped == begin:
            if skipping:
                raise InfraFailureError("nested visual-page crontab begin marker; refusing to modify crontab")
            skipping = True
            continue
        if stripped == end:
            if skipping:
                skipping = False
                continue
        if not skipping:
            out.append(line)
    if skipping:
        raise InfraFailureError("unterminated visual-page crontab block (missing end marker); refusing to truncate crontab")
    return "".join(out)


def _read_crontab_default():
    try:
        cp = _run_tree_kill(["crontab", "-l"], timeout=30)
    except FileNotFoundError as exc:
        raise InfraFailureError("crontab executable not found on PATH") from exc
    if cp.returncode == 0:
        return cp.stdout
    err = (cp.stderr or "").lower()
    if cp.returncode == 1 and ("no crontab for" in err or not err.strip()):
        return ""
    raise InfraFailureError(f"crontab -l failed ({cp.returncode}): {cp.stderr.strip()}")


def _write_crontab_default(content):
    try:
        proc = subprocess.run(["crontab", "-"], input=content, text=True, capture_output=True, timeout=30)
    except FileNotFoundError as exc:
        raise InfraFailureError("crontab executable not found on PATH") from exc
    if proc.returncode != 0:
        raise InfraFailureError(f"crontab install failed ({proc.returncode}): {proc.stderr.strip()}")


def _windows_task_name(repo_root):
    return f"ImpossibleSDKVisualPage_{repo_key(repo_root)}"


def install_schedule(
    repo_root=ROOT,
    *,
    store=None,
    interval_minutes=2,
    backend=None,
    read_crontab_fn=None,
    write_crontab_fn=None,
    schtasks_fn=None,
):
    """Install the per-repo local schedule idempotently and verify read-back."""
    repo_root = Path(repo_root).resolve()
    st = validate_store_root(store if store is not None else default_store_root(repo_root), repo_root)
    use_schtasks = (backend == "schtasks") or (
        backend is None and os.name == "nt" and read_crontab_fn is None and write_crontab_fn is None
    )
    if use_schtasks:
        task_name = _windows_task_name(repo_root)
        script = repo_root / "tools" / "visual_page.py"
        tr = f'"{sys.executable}" "{script}" update --quiet --repo "{repo_root}" --store "{st}"'
        runner = schtasks_fn or (lambda args: _run_tree_kill(["schtasks", *args], timeout=30))
        cp = runner(["/Create", "/F", "/SC", "MINUTE", "/MO", str(int(interval_minutes)), "/TN", task_name, "/TR", tr])
        if cp.returncode != 0:
            raise InfraFailureError(f"schtasks /Create failed: {cp.stderr}")
        chk = runner(["/Query", "/TN", task_name])
        if chk.returncode != 0:
            raise InfraFailureError(f"schtasks read-back failed for {task_name}")
        _record_configured_store(repo_root, st)
        return {"backend": "schtasks", "task_name": task_name, "installed": True}

    reader = read_crontab_fn or _read_crontab_default
    writer = write_crontab_fn or _write_crontab_default
    begin, end = _cron_markers(repo_root)
    existing = reader()
    cleaned = _strip_cron_block(existing, begin, end)
    if cleaned and not cleaned.endswith("\n"):
        cleaned += "\n"
    block = build_cron_block(repo_root, st, interval_minutes=interval_minutes)
    updated = cleaned + block
    writer(updated)
    verified = reader()
    if begin not in verified or end not in verified:
        raise InfraFailureError("crontab read-back did not contain installed visual-page entry")
    _record_configured_store(repo_root, st)
    return {"backend": "crontab", "marker": begin, "installed": True}


def uninstall_schedule(
    repo_root=ROOT,
    *,
    backend=None,
    read_crontab_fn=None,
    write_crontab_fn=None,
    schtasks_fn=None,
):
    """Remove only this repo's schedule entry and verify read-back."""
    repo_root = Path(repo_root).resolve()
    use_schtasks = (backend == "schtasks") or (
        backend is None and os.name == "nt" and read_crontab_fn is None and write_crontab_fn is None
    )
    if use_schtasks:
        task_name = _windows_task_name(repo_root)
        runner = schtasks_fn or (lambda args: _run_tree_kill(["schtasks", *args], timeout=30))
        runner(["/Delete", "/F", "/TN", task_name])
        chk = runner(["/Query", "/TN", task_name])
        if chk.returncode == 0:
            raise InfraFailureError(f"schtasks task still present after delete: {task_name}")
        return {"backend": "schtasks", "task_name": task_name, "installed": False}

    reader = read_crontab_fn or _read_crontab_default
    writer = write_crontab_fn or _write_crontab_default
    begin, end = _cron_markers(repo_root)
    existing = reader()
    cleaned = _strip_cron_block(existing, begin, end)
    writer(cleaned)
    verified = reader()
    if begin in verified or end in verified:
        raise InfraFailureError("crontab read-back still contains visual-page entry after uninstall")
    return {"backend": "crontab", "marker": begin, "installed": False}


def get_status(repo_root=ROOT, *, store=None, build_dir=None, backend=None, read_crontab_fn=None, schtasks_fn=None):
    """Return structured status for the visual page store, published release, link, and schedule."""
    repo_root = Path(repo_root).resolve()
    st = Path(store) if store is not None else default_store_root(repo_root)
    bdir = Path(build_dir) if build_dir is not None else (repo_root / "build" / _host_platform())
    link_path = bdir / "visual"
    state = read_state(st)
    published = read_published_meta(st)
    link_ok = (link_path / "index.html").is_file()
    scheduled = False
    use_schtasks = (backend == "schtasks") or (
        backend is None and os.name == "nt" and read_crontab_fn is None
    )
    if use_schtasks:
        try:
            task_name = _windows_task_name(repo_root)
            runner = schtasks_fn or (lambda args: _run_tree_kill(["schtasks", *args], timeout=30))
            scheduled = runner(["/Query", "/TN", task_name]).returncode == 0
        except (VisualPageError, OSError, subprocess.SubprocessError):
            scheduled = False
    else:
        try:
            begin, _ = _cron_markers(repo_root)
            scheduled = begin in (read_crontab_fn or _read_crontab_default)()
        except (VisualPageError, OSError, subprocess.SubprocessError):
            scheduled = False
    healthy = bool(
        published
        and link_ok
        and state.get("last_outcome") not in ("infra_error", "no_green_commit")
    )
    return {
        "healthy": healthy,
        "store": str(st),
        "visual_link": str(link_path),
        "link_ok": link_ok,
        "scheduled": scheduled,
        "published": published,
        "state": state,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    for name in ("update", "status", "restore-link", "install-schedule", "uninstall-schedule"):
        sp = sub.add_parser(name)
        sp.add_argument("--repo", type=Path, default=ROOT, help="SDK repository path")
        sp.add_argument("--store", type=Path, default=None, help="persistent visual store outside repo and caches")
        sp.add_argument("--build-dir", type=Path, default=None, help="override build/<host> directory for visual link")
        if name == "update":
            sp.add_argument("--commit", default=None, help="explicit commit SHA to build instead of polling CI")
            sp.add_argument("--force", action="store_true", help="rebuild even if published commit matches")
            sp.add_argument("--no-bosun", action="store_true", help="bypass bosun run -- (for unit tests)")
            sp.add_argument("--quiet", action="store_true", help="suppress routine up-to-date output")
            sp.add_argument("--strict-exit", action="store_true", help="exit 2 when published visual status is FAIL")
        elif name == "status":
            sp.add_argument("--json", action="store_true", help="emit JSON status")
        elif name == "install-schedule":
            sp.add_argument("--interval", type=int, default=2, help="poll interval in minutes (default 2)")

    args = parser.parse_args(argv)
    try:
        if args.command == "update":
            res = update_visual_page(
                args.repo,
                store=args.store,
                build_dir=args.build_dir,
                commit=args.commit,
                force=args.force,
                use_bosun=not args.no_bosun,
            )
            if not args.quiet or res.get("action") == "published":
                print(json.dumps(res, indent=2))
            if args.strict_exit and res.get("status") == "FAIL":
                return 2
            return 0
        if args.command == "status":
            st = get_status(args.repo, store=args.store, build_dir=args.build_dir)
            if args.json:
                print(json.dumps(st, indent=2))
            else:
                pub = st.get("published") or {}
                print(
                    f"healthy={st['healthy']} link_ok={st['link_ok']} scheduled={st['scheduled']} "
                    f"commit={pub.get('commit_short', 'none')} status={pub.get('overall_status', 'none')} "
                    f"behind_main={pub.get('behind_main', False)} last_outcome={st['state'].get('last_outcome', 'never')}"
                )
                if st["state"].get("last_error"):
                    print(f"last_error: {st['state']['last_error']}")
            return 0 if st["healthy"] else 1
        if args.command == "restore-link":
            st_root = resolve_configured_store(args.repo, store=args.store)
            ok = ensure_visual_link(st_root, args.repo, build_dir=args.build_dir)
            if not ok:
                sys.stderr.write("visual_page: no published release available to link\n")
                return 1
            print("visual_page: link restored")
            return 0
        if args.command == "install-schedule":
            res = install_schedule(args.repo, store=args.store, interval_minutes=args.interval)
            print(json.dumps(res))
            return 0
        if args.command == "uninstall-schedule":
            res = uninstall_schedule(args.repo)
            print(json.dumps(res))
            return 0
    except LockBusyError as exc:
        if getattr(args, "quiet", False):
            return 0
        sys.stderr.write(f"visual_page: {exc}\n")
        return 3
    except VisualPageError as exc:
        sys.stderr.write(f"visual_page: {exc}\n")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
