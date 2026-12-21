#!/usr/bin/env python3
"""Prove a repository on Windows, from WSL: python3 tools/prove.py <repository folder>

Builds the committed work in WSL, copies the committed tree and built programs
to a Windows-local scratch folder (under paths.scratch in .conclave/local.toml
or R:\\scratch), runs Windows' own Python tests there, and cleans up the copy
afterwards. Kept for reproducing a red Windows CI job or when CI cannot answer.
"""
import argparse
import errno
import os
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK / "tools"))
import app_build
import private_desktop


def git(folder, *arguments):
    done = subprocess.run(["git", "-C", str(folder), *arguments], capture_output=True, text=True, timeout=300)
    if done.returncode:
        raise SystemExit(f"error: git {arguments[0]} in {folder}: {done.stderr.strip()}")
    return done.stdout.strip()


def committed(folder):
    if git(folder, "status", "--porcelain"):
        raise SystemExit(f"error: {folder} has uncommitted changes, and a proof is of a commit")
    return git(folder, "rev-parse", "--short", "HEAD")


def there(path):
    """The Windows spelling of a path."""
    return subprocess.run(["wslpath", "-w", str(path)], capture_output=True, text=True, check=True, timeout=30).stdout.strip()


def _from_windows_path(raw):
    """Convert a Windows path to a WSL path when running on WSL, else return Path(raw)."""
    text = str(raw).strip()
    if os.name != "nt" and ((len(text) >= 2 and text[1] == ":") or text.startswith("\\\\")):
        return Path(subprocess.run(["wslpath", "-u", text], capture_output=True, text=True, check=True, timeout=30).stdout.strip())
    return Path(text)


def _read_scratch_setting(folder):
    """Return paths.scratch from .conclave/local.toml in folder or SDK, or None."""
    candidates = [Path(folder) / ".conclave/local.toml"]
    if Path(folder).resolve() != SDK:
        candidates.append(SDK / ".conclave/local.toml")
    for cfg in candidates:
        if not cfg.is_file():
            continue
        data = tomllib.loads(cfg.read_text(encoding="utf-8"))
        paths = data.get("paths")
        if isinstance(paths, dict) and isinstance(paths.get("scratch"), str) and paths["scratch"].strip():
            return paths["scratch"].strip()
    return None


def windows_scratch_root(folder):
    """Resolve the Windows-local scratch folder for staging prove.py copies."""
    configured = _read_scratch_setting(folder)
    if configured:
        root = _from_windows_path(configured)
    elif Path("/mnt/r/scratch").is_dir() or Path("/mnt/r").is_dir():
        root = Path("/mnt/r/scratch")
    else:
        root = Path("/mnt/c/Windows/Temp")
    root.mkdir(parents=True, exist_ok=True)
    return root


def _ignore_copy(_directory, names):
    return [n for n in names if n in ("__pycache__", ".pytest_cache", ".mypy_cache") or n.endswith(".pyc")]


def _handle_remove_readonly(func, path, _exc):
    try:
        os.chmod(path, stat.S_IWRITE | stat.S_IREAD | stat.S_IEXEC)
    except OSError:
        pass
    func(path)


def stage_for_windows(folder, sdk, scratch_root, commit):
    """Copy the committed tree and built programs to a Windows-local scratch folder."""
    folder = Path(folder).resolve()
    sdk = Path(sdk).resolve()
    scratch = Path(scratch_root)
    scratch.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=f"impossible-prove-{folder.name}-{commit}-", dir=str(scratch)))
    try:
        local_folder = stage / folder.name
        shutil.copytree(folder, local_folder, ignore=_ignore_copy)
        if sdk == folder:
            local_sdk = local_folder
        else:
            local_sdk = stage / "sdk"
            shutil.copytree(sdk, local_sdk, ignore=_ignore_copy)
        return stage, local_folder, local_sdk
    except BaseException:
        cleanup_stage(stage)
        raise


def cleanup_stage(stage):
    """Remove a staged Windows-local scratch copy, handling read-only git objects."""
    stage = Path(stage)
    if stage.exists():
        shutil.rmtree(stage, onexc=_handle_remove_readonly)


def _git_safe_dir(win_path):
    """Format a Windows path for git safe.directory (%(prefix)/ only for UNC paths)."""
    normalised = win_path.replace("\\", "/")
    if win_path.startswith("\\\\"):
        return f"%(prefix)/{normalised}"
    return normalised


def _descendants_linux(root_pid):
    """Return all descendant PIDs of root_pid (across setsid/process-group boundaries) via /proc."""
    children = {}
    try:
        entries = os.listdir("/proc")
    except OSError:
        return []
    for name in entries:
        if not name.isdigit():
            continue
        pid = int(name)
        try:
            stat_text = Path(f"/proc/{pid}/stat").read_text(encoding="ascii", errors="ignore")
            rparen = stat_text.rfind(")")
            if rparen == -1:
                continue
            ppid = int(stat_text[rparen + 2:].split()[1])
        except (OSError, ValueError, IndexError):
            continue
        children.setdefault(ppid, []).append(pid)
    found = []
    stack = list(children.get(root_pid, ()))
    seen = set()
    while stack:
        pid = stack.pop()
        if pid in seen:
            continue
        seen.add(pid)
        found.append(pid)
        stack.extend(children.get(pid, ()))
    return found


def _kill_tree_linux(root_pid, extra_pgids=()):
    """Stop and kill root_pid, its original process group, extra_pgids, and every /proc descendant."""
    pids = set()
    pgids = {root_pid, *extra_pgids}
    # Freeze the tree before killing so children are not reparented to init mid-walk.
    for _ in range(3):
        current = {root_pid, *_descendants_linux(root_pid)}
        for pid in current:
            try:
                pgids.add(os.getpgid(pid))
            except OSError as exc:
                if exc.errno != errno.ESRCH:
                    raise
            try:
                os.kill(pid, signal.SIGSTOP)
            except OSError as exc:
                if exc.errno != errno.ESRCH:
                    raise
        if current <= pids:
            break
        pids |= current
    for pgid in pgids:
        try:
            os.killpg(pgid, signal.SIGKILL)
        except OSError as exc:
            if exc.errno != errno.ESRCH:
                raise
    for pid in pids:
        try:
            os.kill(pid, signal.SIGKILL)
        except OSError as exc:
            if exc.errno != errno.ESRCH:
                raise


def _drain_pgid_pipe(r_fd):
    """Read newline-delimited nested PGIDs from an already-open non-blocking pipe (zero new FDs)."""
    chunks = []
    while True:
        try:
            data = os.read(r_fd, 4096)
        except BlockingIOError:
            break
        except OSError as exc:
            if exc.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                break
            raise
        if not data:
            break
        chunks.append(data)
    pgids = set()
    for token in b"".join(chunks).split():
        try:
            val = int(token)
        except ValueError:
            continue
        if val > 0:
            pgids.add(val)
    return pgids


def _run_tree(cmd, *, timeout, cwd=None, env=None, stdin=None, check=False):
    """Run cmd in its own process group and kill the whole descendant tree on timeout or interruption."""
    r_fd, w_fd = os.pipe()
    os.set_blocking(r_fd, False)
    child_env = dict(os.environ if env is None else env)
    child_env["IMPOSSIBLE_TREE_PGID_FD"] = str(w_fd)
    try:
        proc = subprocess.Popen(cmd, cwd=cwd, env=child_env, stdin=stdin, start_new_session=True, pass_fds=(w_fd,))
    except BaseException:
        os.close(r_fd)
        os.close(w_fd)
        raise
    os.close(w_fd)
    try:
        try:
            rc = proc.wait(timeout=timeout)
        except BaseException:
            # First send SIGTERM to the root group so cooperative helpers can clean up cleanly.
            try:
                os.killpg(proc.pid, signal.SIGTERM)
            except OSError as exc:
                if exc.errno != errno.ESRCH:
                    raise
            try:
                proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                pass
            raise
    finally:
        # Always drain registered nested PGIDs and clean up both the root PGID and any
        # nested session PGIDs on every exit path (including abrupt SIGKILL rc=-9).
        try:
            nested_pgids = _drain_pgid_pipe(r_fd)
            _kill_tree_linux(proc.pid, extra_pgids=nested_pgids)
            if proc.poll() is None:
                proc.wait(timeout=10)
        finally:
            os.close(r_fd)
    if check and rc != 0:
        raise subprocess.CalledProcessError(rc, cmd)
    return rc


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    folder = parser.parse_args().folder.resolve()
    commit = committed(folder)
    builder = [str(SDK / "tools/build.py")] if folder == SDK else [str(SDK / "tools/app_build.py"), str(folder)]
    _run_tree([sys.executable, *builder, "--no-test"], check=True, timeout=1800)
    if folder == SDK:  # what needs the pinned compiler or Linux TSan runs where it is
        _run_tree([sys.executable, "-m", "unittest",
                   "tests.test_ui.Portable", "tests.test_parts.PortableParts",
                   "tests.test_parts.CxxThreading.test_cxx_threading_tsan",
                   "tests.test_thread.ThreadSanitizerHost",
                   "tests.test_worker.WorkerThreadSanitizerHost",
                   "tests.test_seed.TestBuildPathToolchain",
                   "tests.test_shaders"],
                  cwd=SDK, check=True, timeout=600)
    sdk = SDK if folder == SDK else app_build.sdk_at(app_build.pinned(folder))  # what the program was built with
    scratch_root = windows_scratch_root(folder)
    stage, local_folder, local_sdk = stage_for_windows(folder, sdk, scratch_root, commit)
    try:
        safe_dirs = [_git_safe_dir(there(local_folder))]
        if local_sdk != local_folder:
            safe_dirs.append(_git_safe_dir(there(local_sdk)))
        winui_dir = Path(os.environ.get("IMPOSSIBLE_WINUI", Path.home() / ".cache/impossible-sdk/winui"))
        if winui_dir.is_dir():
            safe_dirs.append(_git_safe_dir(there(winui_dir)))
        wslenv_parts = ["IMPOSSIBLE_BUILD", "IMPOSSIBLE_SDK_DIR", "PYTHONDONTWRITEBYTECODE", "GIT_CONFIG_COUNT"]
        env = {**os.environ, "IMPOSSIBLE_BUILD": there(local_folder / "build/linux"), "IMPOSSIBLE_SDK_DIR": there(local_sdk),
               "PYTHONDONTWRITEBYTECODE": "1", "GIT_CONFIG_COUNT": str(len(safe_dirs))}
        for i, safe_dir in enumerate(safe_dirs):
            env[f"GIT_CONFIG_KEY_{i}"] = "safe.directory"
            env[f"GIT_CONFIG_VALUE_{i}"] = safe_dir
            wslenv_parts.extend([f"GIT_CONFIG_KEY_{i}", f"GIT_CONFIG_VALUE_{i}"])
        wslenv = ":".join(wslenv_parts)
        if os.environ.get("IMPOSSIBLE_WINDOWS_TOOLS"):
            env["IMPOSSIBLE_TOOLS"] = os.environ["IMPOSSIBLE_WINDOWS_TOOLS"]
            wslenv += ":IMPOSSIBLE_TOOLS"
        if winui_dir.is_dir():
            env["IMPOSSIBLE_WINUI"] = there(winui_dir)
            wslenv += ":IMPOSSIBLE_WINUI"
        nuget_dir = Path(os.environ.get("NUGET_PACKAGES", Path.home() / ".nuget/packages"))
        if nuget_dir.is_dir():
            env["NUGET_PACKAGES"] = there(nuget_dir)
            wslenv += ":NUGET_PACKAGES"
        if os.environ.get("IMPOSSIBLE_REQUIRE_MIXED_DPI"):
            env["IMPOSSIBLE_REQUIRE_MIXED_DPI"] = os.environ["IMPOSSIBLE_REQUIRE_MIXED_DPI"]
            wslenv += ":IMPOSSIBLE_REQUIRE_MIXED_DPI"
        env["WSLENV"] = wslenv
        if folder == SDK:
            # Ensure Windows-side pinned tools (including winflexbison and vkd3d) are installed and verified
            # before Windows Python discovers tests that invoke native Windows compilers.
            _run_tree(["python.exe", "-B", there(local_sdk / "tools/bootstrap.py"), "--no-checkout"],
                      cwd="/mnt/c/Windows/Temp", env=env, check=True, timeout=1800, stdin=subprocess.DEVNULL)
            _run_tree(["python.exe", "-B", there(local_sdk / "tools/bootstrap.py"), "--check", "--no-checkout"],
                      cwd="/mnt/c/Windows/Temp", env=env, check=True, timeout=600, stdin=subprocess.DEVNULL)
        if private_desktop.should_use_private_desktop(env):
            rc = private_desktop.run(
                ["python.exe", "-B", "-m", "unittest", "discover", "-s", there(local_folder / "tests"), "-v"],
                cwd="/mnt/c/Windows/Temp", env=env, timeout=7200,
            ).returncode
        else:
            rc = _run_tree(["python.exe", "-B", "-m", "unittest", "discover", "-s", there(local_folder / "tests"), "-v"],
                           cwd="/mnt/c/Windows/Temp", env=env, timeout=7200, stdin=subprocess.DEVNULL)
    finally:
        cleanup_stage(stage)
    if committed(folder) != commit:
        raise SystemExit("error: the repository moved on during the proof")
    print(f"{'proved' if rc == 0 else 'NOT proved'} on Windows: {folder.name} {commit}")
    return rc


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode)
