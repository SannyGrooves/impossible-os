#!/usr/bin/env python3
"""Install and verify the pinned toolchain and runtime sources, hash-checked. Stdlib only.

Host tools and verified source caches land in IMPOSSIBLE_TOOLS when set, otherwise
%LOCALAPPDATA%\\ImpossibleSDK on Windows and ~/.cache/impossible-sdk on Linux, so
every program shares one copy. In an SDK git checkout, pinned source trees are also
materialized into build/<name> unless --no-checkout is passed.
"""
import argparse
import errno
import hashlib
import json
import os
import platform
import re
import shutil
import stat
import sys
import tarfile
import tempfile
import time
import urllib.parse
import urllib.request
import uuid
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PIN_RECEIPT = ".bootstrap-pin.json"
_SAFE_NAME = re.compile(r"^[A-Za-z0-9._-]+$")
_SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
_RESERVED_SOURCE_NAMES = frozenset({"linux", "windows", "x64", "arm64", "site"})
_LOCK_TIMEOUT_S = 60.0


def host():
    return "windows" if os.name == "nt" else "linux"


def tools_root():
    if os.environ.get("IMPOSSIBLE_TOOLS"):
        return Path(os.environ["IMPOSSIBLE_TOOLS"])
    if host() == "windows":
        return Path(os.environ["LOCALAPPDATA"]) / "ImpossibleSDK"
    return Path.home() / ".cache" / "impossible-sdk"


def _validate_name(value, label):
    if not isinstance(value, str) or not _SAFE_NAME.fullmatch(value) or value in (".", ".."):
        raise ValueError(f"invalid {label}: {value!r}")
    return value


def _validate_relpath(value, label):
    if not isinstance(value, str) or not value or value.startswith(("/", "\\")) or "\\" in value or ":" in value:
        raise ValueError(f"invalid {label}: {value!r}")
    parts = value.split("/")
    if any(p in ("", ".", "..") for p in parts):
        raise ValueError(f"invalid {label}: {value!r}")
    return value


def _validate_sha256(value, label):
    if not isinstance(value, str) or not _SHA256_RE.fullmatch(value):
        raise ValueError(f"invalid {label}: expected 64 lowercase hex characters")
    return value


def _url_basename(url):
    parsed = urllib.parse.urlparse(url)
    return parsed.path.rsplit("/", 1)[-1] if "/" in parsed.path else ""


def _validate_url(value, label):
    if not isinstance(value, str) or not value:
        raise ValueError(f"invalid {label}: missing url")
    parsed = urllib.parse.urlparse(value)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise ValueError(f"invalid {label}: expected http(s) URL, got {value!r}")
    basename = _url_basename(value)
    if not basename or not _SAFE_NAME.fullmatch(basename) or basename in (".", ".."):
        raise ValueError(f"invalid {label}: missing archive filename in {value!r}")
    return value


def _validate_host_part(part):
    if not isinstance(part, dict):
        raise ValueError("host toolchain entry must be an object")
    _validate_name(part.get("name"), "component name")
    _validate_name(part.get("version"), "component version")
    _validate_url(part.get("url"), f"{part['name']} url")
    _validate_sha256(part.get("sha256"), f"{part['name']} sha256")
    _validate_relpath(part.get("probe"), f"{part['name']} probe")
    runs = part.get("runs")
    if not isinstance(runs, dict):
        raise ValueError(f"{part['name']}: missing runs mapping")
    for rel, digest in runs.items():
        _validate_relpath(rel, f"{part['name']} runs key")
        _validate_sha256(digest, f"{part['name']} runs[{rel}]")
    if "tree_sha256" in part:
        _validate_sha256(part.get("tree_sha256"), f"{part['name']} tree_sha256")
    return part


def _validate_source_part(part):
    if not isinstance(part, dict):
        raise ValueError("source pin entry must be an object")
    name = _validate_name(part.get("name"), "source name")
    if name.lower() in _RESERVED_SOURCE_NAMES:
        raise ValueError(f"invalid source name: {name!r} collides with a reserved build directory")
    _validate_name(part.get("version"), "source version")
    _validate_url(part.get("url"), f"{part['name']} url")
    _validate_sha256(part.get("sha256"), f"{part['name']} sha256")
    _validate_sha256(part.get("tree_sha256"), f"{part['name']} tree_sha256")
    _validate_relpath(part.get("probe"), f"{part['name']} probe")
    extract = part.get("extract")
    if not isinstance(extract, list) or not extract:
        raise ValueError(f"{part['name']}: missing non-empty extract list")
    for item in extract:
        _validate_name(item, f"{part['name']} extract entry")
    return part


def _manifest():
    data = json.loads((ROOT / "toolchain.json").read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError("toolchain.json must be a JSON object")
    return data


def components():
    data = _manifest()
    items = data.get(host())
    if not isinstance(items, list):
        raise ValueError(f"toolchain.json: missing {host()} list")
    return [_validate_host_part(p) for p in items]


def sources():
    data = _manifest()
    items = data.get("sources")
    if not isinstance(items, list) or not items:
        raise ValueError("toolchain.json: missing non-empty sources list")
    return [_validate_source_part(p) for p in items]


def _contained_child(base, child_name):
    _validate_name(child_name, "directory name")
    base_resolved = base.resolve()
    dest = (base / child_name).resolve()
    if dest.parent != base_resolved:
        raise ValueError(f"path {dest} escapes {base_resolved}")
    return base / child_name


def home(part):
    name = _validate_name(part.get("name"), "component name")
    version = _validate_name(part.get("version"), "component version")
    digest = _validate_sha256(part.get("sha256"), f"{name} sha256")
    return _contained_child(tools_root(), f"{name}-{version}-{digest[:8]}")


def ensure_llvm():
    """The installed llvm-mingw folder, for a host compiler of last resort; refuses when it is not installed.

    Tests and tools/check_control.py fall back to it on a machine with no cc, clang or gcc on PATH.
    It does not download: python tools/bootstrap.py installs it.
    """
    part = next((p for p in components() if p["name"] == "llvm-mingw"), None)
    if part is None:
        raise FileNotFoundError(f"toolchain.json lists no llvm-mingw for {host()}")
    folder = home(part)
    if not (folder / part["probe"]).is_file():
        raise FileNotFoundError(f"llvm-mingw is not installed at {folder}; run python tools/bootstrap.py")
    return folder


def checkout_dir(part):
    name = _validate_name(part.get("name"), "source name")
    return _contained_child(ROOT / "build", name)


def sha256(path):
    with open(path, "rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def tree_sha256(root_dir):
    """Deterministic SHA-256 over sorted POSIX relative paths, file contents, and symlink targets."""
    root = Path(root_dir)
    digest = hashlib.sha256()

    def _on_walk_error(err):
        raise ValueError(f"cannot inspect {err.filename or root}: {err}") from err

    for dirpath, dirnames, filenames in os.walk(root, followlinks=False, onerror=_on_walk_error):
        dirnames.sort()
        filenames.sort()
        dp = Path(dirpath)
        for name in sorted(list(dirnames) + list(filenames)):
            p = dp / name
            rel = p.relative_to(root).as_posix()
            if rel == PIN_RECEIPT:
                continue
            if p.is_symlink():
                target = os.readlink(p)
                digest.update(f"L\0{rel}\0{target}\0".encode("utf-8"))
            elif p.is_file():
                data = p.read_bytes()
                digest.update(f"F\0{rel}\0{len(data)}\0".encode("utf-8"))
                digest.update(data)
    return digest.hexdigest()


class _DirLock:
    """Interprocess file lock serializing directory publication, cleanup, and verification."""

    def __init__(self, lock_path, *, allow_readonly=False):
        self.lock_path = Path(lock_path)
        self.allow_readonly = allow_readonly
        self.handle = None

    def __enter__(self):
        if not self.allow_readonly:
            self.lock_path.parent.mkdir(parents=True, exist_ok=True)
        elif not self.lock_path.parent.is_dir():
            return self
        try:
            self.handle = open(self.lock_path, "a+b")
        except OSError as err:
            if self.allow_readonly and err.errno in (errno.EACCES, errno.EPERM, errno.EROFS):
                return self
            raise ValueError(f"could not open lock {self.lock_path}: {err}") from err
        if os.name == "nt":
            import msvcrt
            deadline = time.monotonic() + _LOCK_TIMEOUT_S
            while True:
                try:
                    self.handle.seek(0)
                    msvcrt.locking(self.handle.fileno(), msvcrt.LK_NBLCK, 1)
                    break
                except OSError as err:
                    if err.errno not in (errno.EACCES, errno.EDEADLK, errno.EAGAIN):
                        self.handle.close()
                        self.handle = None
                        raise ValueError(f"could not lock {self.lock_path}: {err}") from err
                    if time.monotonic() >= deadline:
                        self.handle.close()
                        self.handle = None
                        raise ValueError(f"timed out waiting for lock {self.lock_path}") from err
                    time.sleep(0.05)
        else:
            import fcntl
            try:
                fcntl.flock(self.handle.fileno(), fcntl.LOCK_EX)
            except OSError as err:
                self.handle.close()
                self.handle = None
                raise ValueError(f"could not lock {self.lock_path}: {err}") from err
        return self

    def __exit__(self, exc_type, exc, tb):
        if self.handle is not None:
            try:
                if os.name == "nt":
                    import msvcrt
                    self.handle.seek(0)
                    msvcrt.locking(self.handle.fileno(), msvcrt.LK_UNLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self.handle.fileno(), fcntl.LOCK_UN)
            finally:
                self.handle.close()
                self.handle = None


def _sweep_stale_artifacts(parent, target_name):
    """Best-effort cleanup of bootstrap's own abandoned stage/old directories and receipt temp files."""
    if not parent.is_dir():
        return
    esc = re.escape(target_name)
    dir_pat = re.compile(rf"^\.{esc}-(?:old|stage)-[1-9][0-9]*-[0-9a-f]{{8}}$", re.ASCII)
    file_pat = re.compile(rf"^\.{esc}-receipt-[1-9][0-9]*-[0-9a-f]{{8}}\.tmp$", re.ASCII)
    for entry in parent.iterdir():
        if entry.is_symlink():
            continue
        if dir_pat.fullmatch(entry.name) and entry.is_dir():
            shutil.rmtree(entry, ignore_errors=True)
        elif file_pat.fullmatch(entry.name) and entry.is_file():
            try:
                entry.unlink(missing_ok=True)
            except OSError as err:
                print(f"bootstrap: note: deferring removal of stale {entry.name}: {err}", file=sys.stderr)


def _rename_with_retry(src, dst):
    for attempt in range(20):
        try:
            src.rename(dst)
            return
        except PermissionError:
            if attempt == 19:
                raise
            time.sleep(0.05)


def _publish_staged_locked(stage, target):
    """Replace target with stage while holding the directory lock; never leaves target partial."""
    old = None
    if target.exists():
        old = target.parent / f".{target.name}-old-{os.getpid()}-{uuid.uuid4().hex[:8]}"
        try:
            _rename_with_retry(target, old)
        except OSError as err:
            shutil.rmtree(stage, ignore_errors=True)
            raise ValueError(f"could not replace {target}: {err}") from err
    try:
        _rename_with_retry(stage, target)
    except OSError as err:
        shutil.rmtree(stage, ignore_errors=True)
        rollback_note = ""
        if old is not None and old.exists():
            try:
                _rename_with_retry(old, target)
            except OSError as rb_err:
                rollback_note = f" (rollback from {old.name} also failed: {rb_err})"
        raise ValueError(f"could not publish {target}: {err}{rollback_note}") from err
    if old is not None:
        shutil.rmtree(old, ignore_errors=True)
    _sweep_stale_artifacts(target.parent, target.name)


def _read_receipt(folder):
    """Read and validate .bootstrap-pin.json; returns None if absent, raises on symlink or damage."""
    receipt = folder / PIN_RECEIPT
    if receipt.is_symlink():
        raise ValueError(f"refusing symlink receipt: {receipt}")
    if not receipt.exists():
        return None
    if not receipt.is_file():
        raise ValueError(f"invalid receipt (not a regular file): {receipt}")
    try:
        data = json.loads(receipt.read_text(encoding="utf-8"))
    except (OSError, ValueError) as err:
        raise ValueError(f"{receipt} is damaged: {err}") from err
    if not isinstance(data, dict) or not all(isinstance(data.get(k), str) for k in ("name", "version", "sha256")):
        raise ValueError(f"{receipt} is damaged: missing name, version, or sha256")
    return data


def _receipt_matches(data, part):
    return (
        data is not None
        and data.get("name") == part["name"]
        and data.get("version") == part["version"]
        and data.get("sha256") == part["sha256"]
    )


def _write_receipt(folder, part, *, staging_name=None):
    """Atomically publish a complete .bootstrap-pin.json; never follows symlinks or leaves partial data."""
    receipt = folder / PIN_RECEIPT
    if receipt.is_symlink():
        raise ValueError(f"refusing symlink receipt: {receipt}")
    if receipt.exists() and not receipt.is_file():
        raise ValueError(f"invalid receipt (not a regular file): {receipt}")
    payload = {"name": part["name"], "version": part["version"], "sha256": part["sha256"]}
    data = (json.dumps(payload, indent=2) + "\n").encode("utf-8")
    prefix = staging_name if staging_name is not None else folder.name
    tmp = folder.parent / f".{prefix}-receipt-{os.getpid()}-{uuid.uuid4().hex[:8]}.tmp"
    created = False
    try:
        flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0)
        fd = os.open(tmp, flags, 0o644)
        created = True
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        if receipt.is_symlink():
            raise ValueError(f"refusing symlink receipt: {receipt}")
        os.replace(tmp, receipt)
    except OSError as err:
        if created:
            tmp.unlink(missing_ok=True)
        raise ValueError(f"could not write {receipt}: {err}") from err
    except Exception:
        if created:
            tmp.unlink(missing_ok=True)
        raise


def _verify_receipt(folder, part):
    data = _read_receipt(folder)
    if data is None:
        raise ValueError(f"{folder} has no {PIN_RECEIPT} receipt for {part['name']} {part['version']}: run tools/bootstrap.py")
    if not _receipt_matches(data, part):
        raise ValueError(f"{folder} is not the pinned {part['name']} {part['version']} ({part['sha256'][:12]})")


def _verify_part_tree(target, part, hint=""):
    """Verify receipt, pinned runs hashes, and optional tree_sha256 under target."""
    _verify_receipt(target, part)
    for name, pinned in part.get("runs", {}).items():
        path = target / name
        if not path.is_file() or sha256(path) != pinned:
            suffix = f": {hint}" if hint else ""
            raise ValueError(f"{path} is not the pinned {part['name']} {part['version']}{suffix}")
    if "tree_sha256" in part:
        found_tree = tree_sha256(target)
        if found_tree != part["tree_sha256"]:
            raise ValueError(f"{target} tree sha256 is {found_tree}, the pin is {part['tree_sha256']}")


def verify_llvm(folder):
    """Verify an llvm-mingw root directly against the pinned receipt and executable/library hashes."""
    part = next(p for p in components() if p["name"] == "llvm-mingw")
    target = Path(folder)
    if not target.is_dir() or not (target / part["probe"]).is_file():
        raise ValueError(f"{target} is not a pinned llvm-mingw {part['version']} installation")
    _verify_part_tree(target, part)
    return target.resolve()


def installed(part):
    """Whether the pinned component is present and verified against toolchain.json."""
    target = home(part)
    if not target.is_dir() or not (target / part["probe"]).is_file():
        return False
    _verify_part_tree(target, part, hint=f"delete {target} and run this again")
    return True


def checkout_ready(part, target):
    """Whether a materialized checkout tree has a valid receipt and matches the pinned tree_sha256."""
    if not target.is_dir() or not (target / part["probe"]).is_file():
        return False
    _verify_receipt(target, part)
    return tree_sha256(target) == part["tree_sha256"]


def fetch(part, work, archives):
    name = _url_basename(part["url"])
    path = archives / name if archives and (archives / name).is_file() else work / name
    if not path.is_file():
        print(f"bootstrap: downloading {name}", flush=True)
        with urllib.request.urlopen(part["url"], timeout=300) as reply, open(path, "wb") as out:
            shutil.copyfileobj(reply, out)
    found = sha256(path)
    if found != part["sha256"]:
        raise ValueError(f"{name}: sha256 is {found}, the pin is {part['sha256']}")
    return path


def _extract_selected_tar(archive, out, prefixes):
    out.mkdir(parents=True, exist_ok=True)
    norm_prefixes = tuple(p.strip("/") for p in prefixes)
    with tarfile.open(archive) as bundle:
        members = bundle.getmembers()
        top_names = {m.name.split("/", 1)[0] for m in members if m.name and not m.name.startswith("/")}
        strip_top = (next(iter(top_names)) + "/") if len(top_names) == 1 else ""
        selected = []
        for m in members:
            rel = m.name[len(strip_top):] if strip_top and m.name.startswith(strip_top) else m.name
            rel = rel.lstrip("./")
            if not rel:
                continue
            head = rel.split("/", 1)[0]
            if any(rel == p or rel.startswith(p + "/") for p in norm_prefixes) and head:
                m.name = rel
                selected.append(m)
        bundle.extractall(out, members=selected, filter="data")


def _extract_zip_safe(archive, out):
    """Extract a ZIP archive validating every destination path once before writing or chmodding."""
    out.mkdir(parents=True, exist_ok=True)
    out_resolved = out.resolve()
    with zipfile.ZipFile(archive) as bundle:
        for info in bundle.infolist():
            mode = info.external_attr >> 16
            if stat.S_ISLNK(mode):
                raise ValueError(f"refusing symlink in ZIP archive: {info.filename}")
            raw = info.filename.replace("\\", "/")
            if not raw or raw.startswith("/") or ":" in raw:
                raise ValueError(f"unsafe ZIP member path: {info.filename}")
            parts = [p for p in raw.split("/") if p]
            if any(p in (".", "..") for p in parts):
                raise ValueError(f"unsafe ZIP member path: {info.filename}")
            if not parts:
                continue
            dest = (out / Path(*parts)).resolve()
            if not dest.is_relative_to(out_resolved):
                raise ValueError(f"ZIP member escapes extraction root: {info.filename}")
            if info.is_dir():
                dest.mkdir(parents=True, exist_ok=True)
                continue
            dest.parent.mkdir(parents=True, exist_ok=True)
            with bundle.open(info, "r") as src, open(dest, "wb") as dst:
                shutil.copyfileobj(src, dst)
            if mode and host() == "linux":
                dest.chmod(mode & 0o777)


def install(part, archives):
    target = home(part)
    target.parent.mkdir(parents=True, exist_ok=True)
    lock_path = target.parent / f".{part['name']}.lock"
    with _DirLock(lock_path):
        try:
            if installed(part):
                return
        except ValueError:
            pass  # Legacy or damaged installation: replace from verified archive via staged swap.
        with tempfile.TemporaryDirectory(dir=target.parent, prefix=f".{part['name']}-work-") as temp:
            work = Path(temp)
            archive = fetch(part, work, archives)
            out = work / "out"
            if "extract" in part:
                _extract_selected_tar(archive, out, part["extract"])
                top = out
            elif archive.suffix == ".zip":
                _extract_zip_safe(archive, out)
                entries = list(out.iterdir())
                top = entries[0] if len(entries) == 1 and entries[0].is_dir() else out
            else:
                with tarfile.open(archive) as bundle:
                    bundle.extractall(out, filter="data")
                entries = list(out.iterdir())
                top = entries[0] if len(entries) == 1 and entries[0].is_dir() else out

            if not (top / part["probe"]).is_file():
                raise ValueError(f"{part['name']}: the archive has no {part['probe']}")
            for name, pinned in part.get("runs", {}).items():
                path = top / name
                if not path.is_file() or sha256(path) != pinned:
                    raise ValueError(f"{part['name']}: extracted {name} does not match pinned sha256")
            if "tree_sha256" in part:
                found_tree = tree_sha256(top)
                if found_tree != part["tree_sha256"]:
                    raise ValueError(f"{part['name']}: extracted tree sha256 is {found_tree}, the pin is {part['tree_sha256']}")

            _write_receipt(top, part)
            stage = target.parent / f".{target.name}-stage-{os.getpid()}-{uuid.uuid4().hex[:8]}"
            top.rename(stage)
            _publish_staged_locked(stage, target)


def sync_checkout(part, target, *, cache_verified=False):
    """Materialize a verified source cache into target (e.g. build/llvm-runtimes) atomically."""
    src = home(part)
    home_lock = src.parent / f".{part['name']}.lock"
    target.parent.mkdir(parents=True, exist_ok=True)
    lock_path = target.parent / f".{target.name}.lock"
    with _DirLock(lock_path):
        receipt = target / PIN_RECEIPT
        if receipt.is_symlink():
            raise ValueError(f"refusing symlink receipt: {receipt}")
        if receipt.exists() and not receipt.is_file():
            raise ValueError(f"invalid receipt (not a regular file): {receipt}")
        if target.is_dir() and (target / part["probe"]).is_file() and tree_sha256(target) == part["tree_sha256"]:
            try:
                current = _read_receipt(target)
            except ValueError:
                current = None
            if not _receipt_matches(current, part):
                _write_receipt(target, part)
            _sweep_stale_artifacts(target.parent, target.name)
            return
        if target.exists():
            try:
                rdata = _read_receipt(target)
            except ValueError:
                rdata = None
            owned = rdata is not None and rdata.get("name") == part["name"]
            is_empty = target.is_dir() and not any(target.iterdir())
            if not owned and not is_empty:
                raise ValueError(f"refusing to replace {target}: directory has no valid {PIN_RECEIPT} receipt")
        stage = target.parent / f".{target.name}-stage-{os.getpid()}-{uuid.uuid4().hex[:8]}"
        try:
            with _DirLock(home_lock):
                if not cache_verified and not installed(part):
                    raise ValueError(f"{src} is not verified for {part['name']} {part['version']}")
                shutil.copytree(src, stage, symlinks=True, ignore=shutil.ignore_patterns(PIN_RECEIPT))
            found_tree = tree_sha256(stage)
            if found_tree != part["tree_sha256"]:
                raise ValueError(f"{stage} tree sha256 is {found_tree}, the pin is {part['tree_sha256']}")
            _write_receipt(stage, part, staging_name=target.name)
            _publish_staged_locked(stage, target)
        except Exception:
            shutil.rmtree(stage, ignore_errors=True)
            raise


def _should_materialize_checkout(args):
    if args.no_checkout:
        return False
    return (ROOT / ".git").exists()


def verify_bundled_fonts(root: Path = ROOT) -> int:
    """Verify bundled font files in fonts/ and their licence notices against fonts/manifest.json."""
    manifest_path = root / "fonts" / "manifest.json"
    if not manifest_path.is_file():
        raise ValueError(f"missing bundled font manifest: {manifest_path}")
    data = json.loads(manifest_path.read_text(encoding="utf-8"))
    fonts = data.get("fonts")
    licenses = data.get("licenses")
    if not isinstance(fonts, list) or not fonts:
        raise ValueError("fonts/manifest.json: missing non-empty fonts list")
    if not isinstance(licenses, list) or not licenses:
        raise ValueError("fonts/manifest.json: missing non-empty licenses list")
    for lic in licenses:
        want = _validate_sha256(lic.get("sha256"), "license sha256")
        for key in ("file", "copy"):
            rel = _validate_relpath(lic.get(key), f"license {key}")
            p = root / rel
            if not p.is_file() or p.is_symlink():
                raise ValueError(f"missing bundled font license: {rel}")
            got = hashlib.sha256(p.read_bytes().replace(b"\r\n", b"\n")).hexdigest()
            if got != want:
                raise ValueError(f"bundled font license {rel} sha256 mismatch: {got[:12]} != {want[:12]}")
    for entry in fonts:
        fn = _validate_relpath(entry.get("file"), "font file")
        want = _validate_sha256(entry.get("sha256"), f"font {fn} sha256")
        lic_rel = _validate_relpath(entry.get("license"), f"font {fn} license")
        if not (root / lic_rel).is_file():
            raise ValueError(f"bundled font {fn} references missing license {lic_rel}")
        fp = root / "fonts" / fn
        if not fp.is_file() or fp.is_symlink():
            raise ValueError(f"missing bundled font: fonts/{fn}")
        raw = fp.read_bytes()
        if entry.get("bytes") is not None and len(raw) != int(entry["bytes"]):
            raise ValueError(f"bundled font fonts/{fn} size mismatch: {len(raw)} != {entry['bytes']}")
        got = hashlib.sha256(raw).hexdigest()
        if got != want:
            raise ValueError(f"bundled font fonts/{fn} sha256 mismatch: {got[:12]} != {want[:12]}")
    return len(fonts)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archives", type=Path, help="folder of already downloaded archives (still hash-checked)")
    parser.add_argument("--check", action="store_true", help="verify installed tools and sources without downloading or writing")
    parser.add_argument("--no-checkout", action="store_true", help="skip materializing source trees into build/")
    parser.add_argument("--verify-llvm", type=Path, help="verify an llvm-mingw root against toolchain.json without downloading")
    parser.add_argument("--verify-fonts", action="store_true", help="verify bundled fonts/ and licenses/ against fonts/manifest.json")
    args = parser.parse_args()
    if args.verify_fonts:
        n_fonts = verify_bundled_fonts(ROOT)
        print(f"bootstrap: {n_fonts} bundled fonts verified")
        return 0
    if platform.machine().lower() not in ("x86_64", "amd64"):
        raise ValueError(f"the pinned tools need a 64-bit x86 host, this is {platform.machine()}")
    if args.verify_llvm is not None:
        verify_llvm(args.verify_llvm)
        return 0
    materialize = _should_materialize_checkout(args)
    host_parts = components()
    source_parts = sources()

    if args.check:
        for part in host_parts:
            target = home(part)
            with _DirLock(target.parent / f".{part['name']}.lock", allow_readonly=True):
                if not installed(part):
                    raise ValueError(f"{part['name']} {part['version']} is not installed in {target}")
        for part in source_parts:
            target = home(part)
            with _DirLock(target.parent / f".{part['name']}.lock", allow_readonly=True):
                if not installed(part):
                    raise ValueError(f"{part['name']} {part['version']} is not installed in {target}")
            if materialize:
                dest = checkout_dir(part)
                with _DirLock(dest.parent / f".{dest.name}.lock", allow_readonly=True):
                    if not checkout_ready(part, dest):
                        raise ValueError(f"{dest} does not match pinned {part['name']} {part['version']} ({part['tree_sha256'][:12]})")
        n_fonts = verify_bundled_fonts(ROOT)
        print(f"bootstrap: {len(host_parts)} tools, {len(source_parts)} source pins, and {n_fonts} bundled fonts verified")
        return 0

    for part in host_parts:
        target = home(part)
        with _DirLock(target.parent / f".{part['name']}.lock", allow_readonly=True):
            try:
                ready = installed(part)
            except ValueError:
                ready = False
        if not ready:
            install(part, args.archives)
        print(f"bootstrap: {part['name']} {part['version']} ready")

    for part in source_parts:
        target = home(part)
        with _DirLock(target.parent / f".{part['name']}.lock", allow_readonly=True):
            try:
                ready = installed(part)
            except ValueError:
                ready = False
        if not ready:
            install(part, args.archives)
        if materialize:
            sync_checkout(part, checkout_dir(part), cache_verified=True)
        print(f"bootstrap: {part['name']} {part['version']} ready")
    n_fonts = verify_bundled_fonts(ROOT)
    print(f"bootstrap: {n_fonts} bundled fonts verified")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError) as error:
        print(f"bootstrap: {error}", file=sys.stderr)
        raise SystemExit(1)
