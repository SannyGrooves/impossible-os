"""What every SDK Studio command shares: where the SDK and the OS checkout are, and how to run a tool."""
import os
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools"
SIGN = "\u00a7"


class StudioError(Exception):
    """A command cannot do what was asked; the message says why and what to do."""


def local_config(root=ROOT):
    """The ignored .conclave/local.toml as a dict, or {} when there is none."""
    path = Path(root) / ".conclave/local.toml"
    try:
        return tomllib.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        return {}
    except (OSError, tomllib.TOMLDecodeError) as exc:
        raise StudioError(f"{path} cannot be read: {exc}") from None


def is_os_checkout(path):
    path = Path(path)
    return (path / "todo/imports.json").is_file() and (path / "scripts/imports.py").is_file()


def find_os(explicit=None, root=ROOT, env=None):
    """The Impossible OS checkout: --os, then IMPOSSIBLE_OS, then [studio] os in local.toml, then nearby.

    Nearby means the folder holding this SDK clone (a clone kept inside the OS checkout) or an
    impossible-os folder beside the clone. Returns (path, how it was found); raises when none is found.
    """
    env = os.environ if env is None else env
    named = [("--os", explicit), ("IMPOSSIBLE_OS", env.get("IMPOSSIBLE_OS")),
             (".conclave/local.toml [studio] os", local_config(root).get("studio", {}).get("os"))]
    for how, value in named:
        if value:
            path = Path(value).expanduser()
            if not is_os_checkout(path):
                raise StudioError(f"{how} names {path}, which is not an Impossible OS checkout "
                                  "(no todo/imports.json and scripts/imports.py)")
            return path.resolve(), how
    root = Path(root).resolve()
    for candidate, how in ((root.parent, "the folder holding the SDK"),
                           (root.parent / "impossible-os", "beside the SDK")):
        if is_os_checkout(candidate):
            return candidate, how
    raise StudioError("no Impossible OS checkout found: pass --os PATH, set IMPOSSIBLE_OS, "
                      "or set [studio] os in .conclave/local.toml")


def python():
    return sys.executable


def run(cmd, *, timeout, cwd=None, env=None, capture=True):
    """Run a command with a deadline; return CompletedProcess. Output is text when captured."""
    return subprocess.run(cmd, cwd=cwd, env=env, timeout=timeout, text=True,
                          capture_output=capture, encoding="utf-8" if capture else None,
                          errors="replace" if capture else None)


def tool(name, *args, timeout, cwd=None, env=None, capture=True):
    """Run one of the SDK's own Python tools with the interpreter running Studio."""
    return run([python(), "-B", str(TOOLS / name), *map(str, args)], timeout=timeout,
               cwd=cwd or ROOT, env=env, capture=capture)
