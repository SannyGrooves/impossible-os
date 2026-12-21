#!/usr/bin/env python3
"""Fetch the pinned WinUI references that the tests compare against.

CI and a developer machine use the same steps, so a local run of the suite sees what CI sees:

- the WinUI source sparse checkout pinned in tools/winui/pin.json, by default in
  ~/.cache/impossible-sdk/winui (IMPOSSIBLE_WINUI overrides it, as the tests read it);
- the Microsoft.WindowsAppSDK.WinUI NuGet package pinned in reference/packages.lock.json, by default
  in ~/.nuget/packages (NUGET_PACKAGES overrides it), whose generic.xaml must match reference/package.json.

    python3 tools/winui/fetch.py [sources] [package]     fetch what is missing (both by default)
    python3 tools/winui/fetch.py --check [sources] [package]   report only; exit 1 if anything is missing

A checkout at another commit is replaced only in the default cache folder; anywhere else it is
refused, so a folder of your own named by IMPOSSIBLE_WINUI is never deleted.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_SOURCES = Path.home() / ".cache/impossible-sdk/winui"
SPARSE_DIRS = ("controls/dev/CommonStyles", "dxaml/xcp/dxaml/themes")
PACKAGE_ID = "microsoft.windowsappsdk.winui"
PACKAGE_MEMBERS = (
    "runtimes-framework/win-x64/native/Microsoft.ui.xaml.dll",
    "lib/native/Microsoft.UI/Themes/generic.xaml",
)
NUGET_URL = "https://api.nuget.org/v3-flatcontainer/{id}/{ver}/{id}.{ver}.nupkg"
GIT_TIMEOUT = 900  # seconds; a blob-less depth-1 fetch of two folders takes well under a minute


class FetchError(Exception):
    """A pinned reference could not be fetched or did not match its pin."""


def load_pins(root=ROOT):
    """Return the source pin and the package pin, refusing when the package files disagree."""
    pin = json.loads((Path(root) / "tools/winui/pin.json").read_text(encoding="utf-8"))
    lock = json.loads((Path(root) / "reference/packages.lock.json").read_text(encoding="utf-8"))
    pkg = json.loads((Path(root) / "reference/package.json").read_text(encoding="utf-8"))
    deps = next(iter(lock["dependencies"].values()))
    info = deps["Microsoft.WindowsAppSDK.WinUI"]
    version = info["resolved"]
    if version != pkg["winui_component"]["version"]:
        raise FetchError(f"WinUI version mismatch: lock={version} != package.json={pkg['winui_component']['version']}")
    package_pin = {
        "version": version,
        "generic_xaml_sha256": pkg["generic_xaml_sha256"],
    }
    return pin, package_pin


def sources_dir():
    return Path(os.environ.get("IMPOSSIBLE_WINUI") or DEFAULT_SOURCES)


def packages_root():
    return Path(os.environ.get("NUGET_PACKAGES") or Path.home() / ".nuget/packages")


def _git(args, run=subprocess.run, cwd=None, check=True):
    return run(["git", *args], cwd=cwd, check=check, capture_output=True, text=True, timeout=GIT_TIMEOUT)


def sources_head(dst, run=subprocess.run):
    """Return the commit checked out in dst, or None when dst is not a readable checkout."""
    dst = Path(dst)
    if not (dst / ".git").exists():
        return None
    res = _git(["-c", f"safe.directory={dst.as_posix()}", "-C", str(dst), "rev-parse", "HEAD"], run=run, check=False)
    return res.stdout.strip() if res.returncode == 0 else None


def fetch_sources(dst, pin, run=subprocess.run, default_dir=DEFAULT_SOURCES):
    """Make dst a sparse checkout of the pinned commit; return 'present' or 'fetched'."""
    dst = Path(dst)
    head = sources_head(dst, run=run)
    if head == pin["commit"]:
        return "present"
    if dst.exists() and any(dst.iterdir()) and dst.resolve() != Path(default_dir).resolve():
        raise FetchError(f"{dst} holds {head or 'something that is not a checkout'}, not the pinned "
                         f"{pin['commit']}; it is not the default cache folder, so it is left alone")
    dst.parent.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix=dst.name + ".partial-", dir=dst.parent))
    try:
        _git(["init", "-q", str(staging)], run=run)
        _git(["-C", str(staging), "remote", "add", "origin", pin["repository"]], run=run)
        _git(["-C", str(staging), "sparse-checkout", "init", "--cone"], run=run)
        _git(["-C", str(staging), "sparse-checkout", "set", *SPARSE_DIRS], run=run)
        _git(["-C", str(staging), "fetch", "-q", "--filter=blob:none", "--depth", "1", "origin", pin["commit"]], run=run)
        _git(["-C", str(staging), "-c", "advice.detachedHead=false", "checkout", "-q", pin["commit"]], run=run)
        got = sources_head(staging, run=run)
        if got != pin["commit"]:
            raise FetchError(f"checkout ended at {got}, not the pinned {pin['commit']}")
        if dst.exists():
            shutil.rmtree(dst)
        os.replace(staging, dst)
    except subprocess.CalledProcessError as exc:
        raise FetchError(f"git {' '.join(exc.cmd[1:3])} failed: {(exc.stderr or '').strip()}") from exc
    finally:
        if staging.exists():
            shutil.rmtree(staging, ignore_errors=True)
    return "fetched"


def package_dir(root, package_pin):
    return Path(root) / PACKAGE_ID / package_pin["version"]


def package_ok(root, package_pin):
    """True when both package files are installed and generic.xaml matches its pinned hash."""
    dst = package_dir(root, package_pin)
    dll, gx = (dst / m for m in PACKAGE_MEMBERS)
    if not (dll.is_file() and gx.is_file()):
        return False
    return hashlib.sha256(gx.read_bytes()).hexdigest() == package_pin["generic_xaml_sha256"]


def _download(url, path):
    with urllib.request.urlopen(url, timeout=300) as response, open(path, "wb") as out:  # deadline: 300 s per read
        shutil.copyfileobj(response, out)


def fetch_package(root, package_pin, download=_download):
    """Install the two pinned package files under root; return 'present' or 'fetched'."""
    if package_ok(root, package_pin):
        return "present"
    dst = package_dir(root, package_pin)
    dst.mkdir(parents=True, exist_ok=True)
    staging = Path(tempfile.mkdtemp(prefix="fetch-", dir=dst))
    try:
        nupkg = staging / "package.nupkg"
        download(NUGET_URL.format(id=PACKAGE_ID, ver=package_pin["version"]), nupkg)
        # The lock file's contentHash is not compared: for a package nuget.org has signed, NuGet hashes the
        # archive without its signature entry, which a plain hash of the download cannot reproduce. The
        # pinned generic.xaml hash below is what the tests depend on, and what CI checked before this script.
        with zipfile.ZipFile(nupkg) as zf:
            for member in PACKAGE_MEMBERS:
                zf.extract(member, staging / "out")
        gx = staging / "out" / PACKAGE_MEMBERS[1]
        got_gx = hashlib.sha256(gx.read_bytes()).hexdigest()
        if got_gx != package_pin["generic_xaml_sha256"]:
            raise FetchError(f"generic.xaml sha256 {got_gx} != pinned {package_pin['generic_xaml_sha256']}")
        for member in PACKAGE_MEMBERS:
            target = dst / member
            target.parent.mkdir(parents=True, exist_ok=True)
            os.replace(staging / "out" / member, target)
    finally:
        shutil.rmtree(staging, ignore_errors=True)
    return "fetched"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("what", nargs="*", choices=("sources", "package"), default=None)
    parser.add_argument("--check", action="store_true", help="report only, fetch nothing")
    args = parser.parse_args(argv)
    what = args.what or ["sources", "package"]
    try:
        pin, package_pin = load_pins()
    except FetchError as exc:
        print(f"winui fetch: {exc}", file=sys.stderr)
        return 1
    missing = 0
    for item in what:
        if item == "sources":
            dst = sources_dir()
            if args.check:
                head = sources_head(dst)
                ok = head == pin["commit"]
                print(f"winui sources: {'present' if ok else 'missing'} at {dst} (pin {pin['commit'][:12]})")
                missing += not ok
                continue
            try:
                state = fetch_sources(dst, pin)
            except FetchError as exc:
                print(f"winui sources: {exc}", file=sys.stderr)
                return 1
            print(f"winui sources: {state} at {dst} (pin {pin['commit'][:12]})")
        else:
            root = packages_root()
            if args.check:
                ok = package_ok(root, package_pin)
                print(f"winui package: {'present' if ok else 'missing'} at {package_dir(root, package_pin)}")
                missing += not ok
                continue
            try:
                state = fetch_package(root, package_pin)
            except (FetchError, OSError, zipfile.BadZipFile) as exc:
                print(f"winui package: {exc}", file=sys.stderr)
                return 1
            print(f"winui package: {state} at {package_dir(root, package_pin)}")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
