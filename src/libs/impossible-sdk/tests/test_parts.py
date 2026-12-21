"""Parts stay isolated, compile alone with OS flags, and share the portable image type."""
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / ("windows" if os.name == "nt" else "linux")))
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap
import private_desktop

LLVM = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")) / "bin"
EXE = ".exe" if os.name == "nt" else ""
ALLOWED_SYMBOLS = {"memcpy", "memmove", "memset", "memcmp"}
OS_CFLAGS = [
    "--target=x86_64-elf",
    "-std=gnu23",
    "-ffreestanding",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-mno-red-zone",
    "-mno-mmx",
    "-mno-sse",
    "-mno-sse2",
    "-mno-80387",
]


def _dependency_closure(parts, name):
    order = []
    seen = set()

    def visit(cur):
        if cur in seen:
            return
        seen.add(cur)
        for dep in parts[cur]["depends"]:
            if dep == "base":
                continue
            visit(dep)
        order.append(cur)

    visit(name)
    return order


def compile_part_isolated(repo_root, parts, part_name):
    """Copy only part_name and its declared dependency closure into a scratch tree, compile with OS flags, and check symbols."""
    closure = _dependency_closure(parts, part_name)
    needs_base = any("base" in parts[name]["depends"] for name in closure)
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / "src"
        obj_dir = Path(tmp) / "obj"
        obj_dir.mkdir(parents=True)
        include_dirs = []
        if needs_base:
            inc_src = repo_root / "include"
            if inc_src.is_symlink():
                return False, "base include folder is a symlink"
            if not inc_src.is_dir():
                return False, "base include folder does not exist"
            for dirpath, dirnames, filenames in os.walk(inc_src, followlinks=False):
                dp = Path(dirpath)
                for entry in (*dirnames, *filenames):
                    if (dp / entry).is_symlink():
                        return False, f"base include contains symlink: {(dp / entry).relative_to(repo_root).as_posix()}"
            dst_inc = stage / "include"
            shutil.copytree(inc_src, dst_inc, symlinks=True)
            include_dirs.append(dst_inc)
        sources_to_compile = []
        for name in closure:
            info = parts[name]
            folder_rel = info["folder"]
            if Path(folder_rel).is_absolute() or ".." in Path(folder_rel).parts:
                return False, f"part {name!r} folder must be repository-relative: {folder_rel!r}"
            src_folder = repo_root / folder_rel
            if src_folder.is_symlink():
                return False, f"part {name!r} folder is a symlink: {folder_rel!r}"
            for dirpath, dirnames, filenames in os.walk(src_folder, followlinks=False):
                dp = Path(dirpath)
                for entry in (*dirnames, *filenames):
                    if (dp / entry).is_symlink():
                        return False, f"part {name!r} contains symlink: {(dp / entry).relative_to(repo_root).as_posix()}"
            dst_folder = stage / folder_rel
            shutil.copytree(src_folder, dst_folder, symlinks=True)
            include_dirs.append(dst_folder)
            for s in info["sources"]:
                if Path(s).is_absolute() or ".." in Path(s).parts:
                    return False, f"part {name!r} source must be repository-relative: {s!r}"
                sources_to_compile.append((name, stage / s))

        objects = []
        for idx, (owner, src_file) in enumerate(sources_to_compile):
            obj = obj_dir / f"{idx}_{owner}_{src_file.stem}.o"
            cmd = [
                str(LLVM / f"clang{EXE}"),
                *OS_CFLAGS,
                *(f"-I{d}" for d in include_dirs),
                "-c",
                str(src_file),
                "-o",
                str(obj),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            if res.returncode != 0:
                return False, f"compile failed for {src_file.name}: {res.stderr.strip()}"
            objects.append(obj)

        if not objects:
            return True, ""

        defined, wanted = set(), set()
        strong_defs = {}
        strong_types = {"T", "D", "B", "R", "S", "G"}
        for obj in objects:
            nm = subprocess.run(
                [str(LLVM / f"llvm-nm{EXE}"), str(obj)],
                capture_output=True,
                text=True,
                check=True,
                timeout=60,
            )
            for line in nm.stdout.splitlines():
                words = line.split()
                if len(words) == 2 and words[0] == "U":
                    wanted.add(words[1])
                elif len(words) == 3 and words[1].isupper():
                    sym_type, sym_name = words[1], words[2]
                    if sym_type in strong_types:
                        if sym_name in strong_defs:
                            return False, f"duplicate symbol definition: {sym_name} in {strong_defs[sym_name]} and {obj.name}"
                        strong_defs[sym_name] = obj.name
                    defined.add(sym_name)
        forbidden = sorted(wanted - defined - ALLOWED_SYMBOLS)
        if forbidden:
            return False, f"undefined symbols outside freestanding allowlist: {', '.join(forbidden)}"
        return True, ""


def _run_checker(manifest_path, timeout=60):
    return subprocess.run(
        [sys.executable, str(ROOT / "tools/check_parts.py"), str(manifest_path)],
        capture_output=True,
        text=True,
        timeout=timeout,
    )


class ManifestAndCheck(unittest.TestCase):
    def test_production_manifest_valid_and_has_ui_and_image(self):
        manifest = ROOT / "parts.json"
        res = _run_checker(manifest, timeout=900)
        self.assertEqual(res.returncode, 0, res.stderr)
        data = json.loads(manifest.read_text(encoding="utf-8"))
        names = {p["name"] for p in data["parts"]}
        self.assertIn("ui", names)
        self.assertIn("image", names)

    def test_refuses_undeclared_cross_part_include_and_accepts_declared(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "parts/a").mkdir(parents=True)
            (root / "parts/b").mkdir(parents=True)
            (root / "parts/b/b.h").write_text("#pragma once\nint b_val(void);\n", encoding="utf-8")
            (root / "parts/b/b.c").write_text('#include "b.h"\nint b_val(void) { return 7; }\n', encoding="utf-8")
            (root / "parts/a/a.c").write_text('#include "../b/b.h"\nint a_val(void) { return b_val(); }\n', encoding="utf-8")
            manifest = root / "parts.json"

            # Without declared edge: must fail naming both parts.
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]},
                    {"name": "b", "folder": "parts/b", "depends": [], "sources": ["parts/b/b.c"]},
                ]
            }), encoding="utf-8")
            bad = _run_checker(manifest)
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("undeclared part 'b'", bad.stderr)

            # With declared edge: must pass.
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": ["b"], "sources": ["parts/a/a.c"]},
                    {"name": "b", "folder": "parts/b", "depends": [], "sources": ["parts/b/b.c"]},
                ]
            }), encoding="utf-8")
            ok = _run_checker(manifest)
            self.assertEqual(ok.returncode, 0, ok.stderr)

    def test_refuses_computed_include_cycle_unlisted_source_and_os_header(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "parts/a").mkdir(parents=True)
            (root / "parts/b").mkdir(parents=True)
            manifest = root / "parts.json"

            # Computed macro include.
            (root / "parts/a/a.c").write_text('#define H "../b/b.h"\n#include H\n', encoding="utf-8")
            (root / "parts/b/b.h").write_text("#pragma once\n", encoding="utf-8")
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]},
                    {"name": "b", "folder": "parts/b", "depends": [], "sources": []},
                ]
            }), encoding="utf-8")
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("computed #include", res.stderr)

            # Non-freestanding OS header.
            (root / "parts/a/a.c").write_text("#include <windows.h>\nint x(void) { return 0; }\n", encoding="utf-8")
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("non-freestanding header", res.stderr)

            # Dependency cycle.
            (root / "parts/a/a.c").write_text("int x(void) { return 0; }\n", encoding="utf-8")
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": ["b"], "sources": ["parts/a/a.c"]},
                    {"name": "b", "folder": "parts/b", "depends": ["a"], "sources": []},
                ]
            }), encoding="utf-8")
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("cycle", res.stderr)

            # Unlisted .c source in part folder.
            (root / "parts/a/extra.c").write_text("int y(void) { return 1; }\n", encoding="utf-8")
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]},
                ]
            }), encoding="utf-8")
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("unlisted .c", res.stderr)


@unittest.skipUnless((LLVM / f"clang{EXE}").is_file(), f"no pinned clang at {LLVM}")
class PortableParts(unittest.TestCase):
    def test_every_part_compiles_alone_with_os_flags(self):
        data = json.loads((ROOT / "parts.json").read_text(encoding="utf-8"))
        parts = {p["name"]: p for p in data["parts"]}
        for name, info in parts.items():
            if not info.get("portable", True):
                continue
            ok, msg = compile_part_isolated(ROOT, parts, name)
            self.assertTrue(ok, f"part {name!r} failed standalone OS build: {msg}")

    def test_windows_call_fails_standalone_os_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            shutil.copytree(ROOT / "parts/image", root / "parts/image")
            src = root / "parts/image/image.c"
            src.write_text(
                src.read_text(encoding="utf-8")
                + "\nextern unsigned long GetLastError(void);\nunsigned long leak_win(void) { return GetLastError(); }\n",
                encoding="utf-8",
            )
            parts = {"image": {"name": "image", "folder": "parts/image", "depends": [], "sources": ["parts/image/image.c"]}}
            ok, msg = compile_part_isolated(root, parts, "image")
            self.assertFalse(ok)
            self.assertIn("GetLastError", msg)

    def test_macro_relative_include_fails_checker_and_isolation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "parts/a").mkdir(parents=True)
            (root / "parts/b").mkdir(parents=True)
            (root / "parts/b/secret.h").write_text("#pragma once\n#define SECRET_NUM 42\n", encoding="utf-8")
            (root / "parts/a/a.c").write_text('#define HIDDEN "../b/secret.h"\n#include HIDDEN\nint f(void) { return SECRET_NUM; }\n', encoding="utf-8")
            parts = {
                "a": {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]},
                "b": {"name": "b", "folder": "parts/b", "depends": [], "sources": []},
            }
            manifest = root / "parts.json"
            manifest.write_text(json.dumps({"parts": list(parts.values())}), encoding="utf-8")

            # Confirm it would compile in the full checkout where parts/b sits alongside parts/a.
            full_obj = root / "full.o"
            full_res = subprocess.run(
                [str(LLVM / f"clang{EXE}"), *OS_CFLAGS, "-c", str(root / "parts/a/a.c"), "-o", str(full_obj)],
                capture_output=True,
                text=True,
                timeout=120,
            )
            self.assertEqual(full_res.returncode, 0, full_res.stderr)

            # Both check_parts.py and isolated scratch compilation must refuse it.
            chk = _run_checker(manifest)
            self.assertNotEqual(chk.returncode, 0)
            ok, msg = compile_part_isolated(root, parts, "a")
            self.assertFalse(ok)
            self.assertIn("compile failed", msg)

    def test_declared_dependency_call_passes_with_edge_and_fails_without(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            shutil.copytree(ROOT / "parts/image", root / "parts/image")
            (root / "parts/consumer").mkdir(parents=True)
            (root / "parts/consumer/consumer.c").write_text(
                '#include "image.h"\n'
                "im_image_error probe_call(uint32_t w, uint32_t h, size_t *out) {\n"
                "    return im_image_check_limits(w, h, NULL, out);\n"
                "}\n",
                encoding="utf-8",
            )
            with_edge = {
                "image": {"name": "image", "folder": "parts/image", "depends": [], "sources": ["parts/image/image.c"]},
                "consumer": {"name": "consumer", "folder": "parts/consumer", "depends": ["image"], "sources": ["parts/consumer/consumer.c"]},
            }
            ok, msg = compile_part_isolated(root, with_edge, "consumer")
            self.assertTrue(ok, msg)

            without_edge = {
                "image": {"name": "image", "folder": "parts/image", "depends": [], "sources": ["parts/image/image.c"]},
                "consumer": {"name": "consumer", "folder": "parts/consumer", "depends": [], "sources": ["parts/consumer/consumer.c"]},
            }
            ok_no, _ = compile_part_isolated(root, without_edge, "consumer")
            self.assertFalse(ok_no)

    def test_refuses_duplicate_strong_symbol_across_declared_dependency(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "parts/a").mkdir(parents=True)
            (root / "parts/b").mkdir(parents=True)
            (root / "parts/b/b.c").write_text("int shared_helper(void) { return 1; }\n", encoding="utf-8")
            (root / "parts/a/a.c").write_text("int shared_helper(void) { return 2; }\n", encoding="utf-8")
            parts = {
                "b": {"name": "b", "folder": "parts/b", "depends": [], "sources": ["parts/b/b.c"]},
                "a": {"name": "a", "folder": "parts/a", "depends": ["b"], "sources": ["parts/a/a.c"]},
            }
            ok, msg = compile_part_isolated(root, parts, "a")
            self.assertFalse(ok)
            self.assertIn("duplicate symbol", msg)

    def test_refuses_inc_transitive_include_spliced_include_absolute_path_and_symlink(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "parts/a").mkdir(parents=True)
            (root / "parts/b").mkdir(parents=True)
            (root / "parts/b/b.h").write_text("#pragma once\nint b_val(void);\n", encoding="utf-8")
            manifest = root / "parts.json"

            # 1. Transitive undeclared include through a non-.c/.h .inc file.
            (root / "parts/a/table.inc").write_text('#include "../b/b.h"\n', encoding="utf-8")
            (root / "parts/a/a.c").write_text('#include "table.inc"\nint f(void) { return 0; }\n', encoding="utf-8")
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]},
                    {"name": "b", "folder": "parts/b", "depends": [], "sources": []},
                ]
            }), encoding="utf-8")
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("undeclared part 'b'", res.stderr)
            (root / "parts/a/table.inc").unlink()

            # 2. C phase-2 backslash-newline spliced #include directive.
            (root / "parts/a/a.c").write_text('#inc\\\nlude "../b/b.h"\nint f(void) { return 0; }\n', encoding="utf-8")
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("undeclared part 'b'", res.stderr)

            # 3. Absolute source path in manifest must be refused.
            (root / "parts/a/a.c").write_text("int f(void) { return 0; }\n", encoding="utf-8")
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": [], "sources": [str((root / "parts/a/a.c").resolve())]},
                ]
            }), encoding="utf-8")
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("relative", res.stderr)

            # 4. Directory symlink inside part folder must be refused by both checker and isolation.
            manifest.write_text(json.dumps({
                "parts": [
                    {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]},
                ]
            }), encoding="utf-8")
            link = root / "parts/a/loop"
            try:
                os.symlink(root, link, target_is_directory=True)
            except OSError:
                return
            res = _run_checker(manifest)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("symlink", res.stderr)
            ok, msg = compile_part_isolated(
                root,
                {"a": {"name": "a", "folder": "parts/a", "depends": [], "sources": ["parts/a/a.c"]}},
                "a",
            )
            self.assertFalse(ok)
            self.assertIn("symlink", msg)

    @staticmethod
    def _discover_exported_headers(repo_root):
        """Return sorted repository-relative POSIX paths for all public and part headers (recursively)."""
        manifest = json.loads((repo_root / "parts.json").read_text(encoding="utf-8"))
        dirs = [repo_root / "include/impossible"] + [
            repo_root / p["folder"] for p in manifest["parts"] if p.get("portable", True)
        ]
        headers = []
        for d in dirs:
            if d.is_dir():
                for dirpath, dirnames, filenames in os.walk(d, followlinks=False):
                    dirnames[:] = [dn for dn in sorted(dirnames) if not dn.startswith(".")]
                    dp = Path(dirpath)
                    for fn in sorted(filenames):
                        if fn.endswith(".h"):
                            headers.append((dp / fn).relative_to(repo_root).as_posix())
        return sorted(set(headers))

    @staticmethod
    def _consumer_include_for(rel_header, manifest):
        """Return the consumer-facing #include spelling for a discovered header path."""
        if rel_header.startswith("include/"):
            return f"<{rel_header[len('include/'):]}>"
        for p in manifest["parts"]:
            prefix = p["folder"].rstrip("/") + "/"
            if rel_header.startswith(prefix):
                return f'"{rel_header[len(prefix):]}"'
        raise ValueError(f"header {rel_header!r} is not under include/ or any manifest part folder")

    @staticmethod
    def _check_header_extern_c_guard(clang, inc_flags, header_path, inc_spelling):
        """Verify using the real target C++23 preprocessor that every declaration in header_path
        falls inside an active extern \"C\" { ... } block for this target, with no #include inside it."""
        import re

        # 1. Raw-source check: no #include inside an extern "C" block.
        raw = header_path.read_text(encoding="utf-8")
        no_comments = re.sub(
            r"/\*.*?\*/|//[^\n]*",
            lambda m: "\n" * m.group(0).count("\n"),
            raw,
            flags=re.S,
        )
        raw_in_extern = False
        raw_lines = no_comments.splitlines()
        i = 0
        while i < len(raw_lines):
            s = raw_lines[i].strip()
            if (
                not raw_in_extern
                and s == "#ifdef __cplusplus"
                and i + 2 < len(raw_lines)
                and raw_lines[i + 1].strip() == 'extern "C" {'
                and raw_lines[i + 2].strip().startswith("#endif")
            ):
                raw_in_extern = True
                i += 3
                continue
            if (
                raw_in_extern
                and s == "#ifdef __cplusplus"
                and i + 2 < len(raw_lines)
                and raw_lines[i + 1].strip() == "}"
                and raw_lines[i + 2].strip().startswith("#endif")
            ):
                raw_in_extern = False
                i += 3
                continue
            if raw_in_extern and s.startswith("#include"):
                return False, f"{header_path.name}:{i + 1}: #include must not sit inside extern \"C\""
            i += 1

        # 2. Target C++23 preprocessor check: verify an active extern "C" { ... } block wraps every
        #    declaration emitted by header_path itself (catches inactive #ifdef _MSC_VER guards and
        #    types-only/data-only headers alike).
        probe = f"#include {inc_spelling}\n"
        pp = subprocess.run(
            [
                clang,
                "--target=x86_64-w64-windows-gnu",
                "-x", "c++",
                "-std=c++23",
                "-ffreestanding",
                "-E",
                *inc_flags,
                "-",
            ],
            input=probe,
            capture_output=True,
            text=True,
            timeout=120,
        )
        if pp.returncode != 0:
            return False, f"{header_path.name}: preprocess failed: {pp.stderr.strip()}"

        target_resolved = os.path.normcase(os.path.realpath(str(header_path)))
        cur_is_target = False
        brace_depth = 0
        extern_c_depths = []
        saw_open = False
        saw_close = False

        for line in pp.stdout.splitlines():
            m = re.match(r'^#\s+\d+\s+"((?:\\.|[^"\\])*)"', line)
            if m:
                inc_file = m.group(1).replace('\\\\', '\\').replace('\\"', '"')
                if inc_file.startswith("<"):
                    cur_is_target = False
                else:
                    cur_is_target = os.path.normcase(os.path.realpath(inc_file)) == target_resolved
                continue
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            if not cur_is_target:
                continue
            if re.fullmatch(r'extern\s+"C"\s*\{', s):
                brace_depth += 1
                extern_c_depths.append(brace_depth)
                saw_open = True
                continue
            if s == "}" and extern_c_depths and brace_depth == extern_c_depths[-1]:
                extern_c_depths.pop()
                brace_depth -= 1
                saw_close = True
                continue
            if not extern_c_depths:
                return False, f"{header_path.name}: active declaration outside extern \"C\" for target: {s}"
            brace_depth += s.count("{") - s.count("}")

        if not (saw_open and saw_close) or extern_c_depths:
            return False, f"{header_path.name}: missing or unbalanced active extern \"C\" guard for target"
        return True, ""

    @staticmethod
    def _active_direct_includes_from_clang_dI(clang, inc_flags, source_text=None, source_path=None):
        """Return sorted active direct #include spellings executed in the main file by clang -E -dI."""
        import re

        cmd = [
            clang,
            "--target=x86_64-w64-windows-gnu",
            "-x", "c++",
            "-std=c++23",
            "-E",
            "-dI",
            *inc_flags,
            str(source_path) if source_path is not None else "-",
        ]
        res = subprocess.run(cmd, input=source_text, capture_output=True, text=True, check=True, timeout=120)
        target_real = os.path.normcase(os.path.realpath(str(source_path))) if source_path is not None else None
        in_main = False
        direct = []
        for line in res.stdout.splitlines():
            m = re.match(r'^#\s+\d+\s+"((?:\\.|[^"\\])*)"', line)
            if m:
                fname = m.group(1).replace('\\\\', '\\').replace('\\"', '"')
                if source_path is None:
                    in_main = fname == "<stdin>"
                else:
                    in_main = not fname.startswith("<") and os.path.normcase(os.path.realpath(fname)) == target_real
                continue
            if not in_main:
                continue
            im = re.match(r'^\s*#\s*include\s+(<[^>]+>|"[^"]+")', line)
            if im:
                direct.append(im.group(1))
        return sorted(direct)

    def test_public_and_part_headers_compile_as_cxx23_with_extern_c_guards(self):
        import re

        clang = str(LLVM / f"clang{EXE}")
        llvm_nm = str(LLVM / f"llvm-nm{EXE}")
        manifest = json.loads((ROOT / "parts.json").read_text(encoding="utf-8"))
        headers = self._discover_exported_headers(ROOT)
        self.assertGreaterEqual(len(headers), 43, f"expected all exported headers, got {headers}")

        fixture = ROOT / "tests/fixtures/header_cxx.cpp"
        self.assertTrue(fixture.is_file(), f"missing {fixture}")

        # Published consumer include paths only (matches cmake/ImpossibleSDK.cmake, never -I{ROOT}).
        inc_flags = [
            f"-I{ROOT / 'include'}",
            *(f"-I{ROOT / p['folder']}" for p in manifest["parts"]),
        ]

        # 1. Target C++23 preprocessor (-E -dI) active direct #include inventory check.
        expected_includes = sorted(self._consumer_include_for(h, manifest) for h in headers)
        active_includes = self._active_direct_includes_from_clang_dI(clang, inc_flags, source_path=fixture)
        self.assertEqual(
            active_includes,
            expected_includes,
            f"{fixture} active direct includes from clang -E -dI drifted from exported header inventory ({len(headers)} headers)",
        )

        # Negative regression: disabling a fixture include with `#if 0` must be caught by -E -dI inventory check.
        fixture_raw = fixture.read_text(encoding="utf-8")
        disabled_fixture = fixture_raw.replace('#include "gif.h"', '#if 0\n#include "gif.h"\n#endif', 1)
        self.assertNotEqual(disabled_fixture, fixture_raw)
        disabled_includes = self._active_direct_includes_from_clang_dI(clang, inc_flags, source_text=disabled_fixture)
        self.assertNotIn('"gif.h"', disabled_includes)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)

            # 2. Hosted C++23 compile of header_cxx.cpp (-std=c++23 -Wall -Wextra -Werror) + llvm-nm check.
            obj = tmp_path / "header_cxx.o"
            cmd = [
                clang,
                "--target=x86_64-w64-windows-gnu",
                "-x", "c++",
                "-std=c++23",
                "-Wall", "-Wextra", "-Werror",
                *inc_flags,
                "-c", str(fixture),
                "-o", str(obj),
            ]
            res = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(res.returncode, 0, f"hosted C++23 compile failed:\n{res.stderr}")

            nm = subprocess.run([llvm_nm, "--undefined-only", str(obj)], capture_output=True, text=True, check=True, timeout=60)
            undef_syms = {line.split()[-1] for line in nm.stdout.splitlines() if line.strip()}
            self.assertIn("im_alloc", undef_syms, f"im_alloc must have unmangled C linkage; got {undef_syms}")
            self.assertIn("im_free", undef_syms, f"im_free must have unmangled C linkage; got {undef_syms}")
            self.assertFalse(any("im_alloc" in s and s != "im_alloc" for s in undef_syms), f"mangled im_alloc found: {undef_syms}")

            # 3. Standalone freestanding C++23 syntax-only compile from stdin + target preprocessor guard check.
            for h in headers:
                inc_spelling = self._consumer_include_for(h, manifest)
                ok, reason = self._check_header_extern_c_guard(clang, inc_flags, ROOT / h, inc_spelling)
                self.assertTrue(ok, f"{h}: {reason}")
                sres = subprocess.run(
                    [
                        clang,
                        "--target=x86_64-w64-windows-gnu",
                        "-x", "c++",
                        "-std=c++23",
                        "-ffreestanding",
                        "-Wall", "-Wextra", "-Werror",
                        "-fsyntax-only",
                        *inc_flags,
                        "-",
                    ],
                    input=f"#include {inc_spelling}\nint im_single_header_ok(void) {{ return 0; }}\n",
                    capture_output=True,
                    text=True,
                    timeout=120,
                )
                self.assertEqual(sres.returncode, 0, f"standalone C++23 compile failed for {h}:\n{sres.stderr}")

            # 4. Negative mutation tests in a minimal scratch tree (never copytree over the repo,
            #    so external directory symlinks cannot be followed).
            scratch = tmp_path / "scratch"
            for rel_f in (
                "parts.json",
                "include/impossible/base.h",
                "include/impossible/file.h",
                "ui/theme_data.h",
                "ui/template.h",
                "ui/template_data.h",
            ):
                dst = scratch / rel_f
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / rel_f, dst)
            scratch_inc = [f"-I{scratch / 'include'}", f"-I{scratch / 'ui'}"]

            # (a) Removing extern "C" from include/impossible/base.h breaks unmangled im_alloc in llvm-nm.
            base_h = scratch / "include/impossible/base.h"
            orig_base = base_h.read_text(encoding="utf-8")
            base_h.write_text(re.sub(r'#ifdef __cplusplus\n(?:extern "C" \{|\})\n#endif\n?', "", orig_base), encoding="utf-8")
            ok_b, _ = self._check_header_extern_c_guard(clang, scratch_inc, base_h, "<impossible/base.h>")
            self.assertFalse(ok_b, "removing extern \"C\" from base.h must fail guard check")
            probe_obj = tmp_path / "mut_base.o"
            mres = subprocess.run(
                [
                    clang,
                    "--target=x86_64-w64-windows-gnu",
                    "-x", "c++",
                    "-std=c++23",
                    "-Wall", "-Wextra", "-Werror",
                    f"-I{scratch / 'include'}",
                    "-c", "-",
                    "-o", str(probe_obj),
                ],
                input="#include <impossible/base.h>\nvoid *f(size_t n) { return im_alloc(n); }\n",
                capture_output=True,
                text=True,
                timeout=120,
            )
            self.assertEqual(mres.returncode, 0, mres.stderr)
            mnm = subprocess.run([llvm_nm, "--undefined-only", str(probe_obj)], capture_output=True, text=True, check=True, timeout=60)
            mut_syms = {line.split()[-1] for line in mnm.stdout.splitlines() if line.strip()}
            self.assertNotIn("im_alloc", mut_syms, f"unguarded base.h should mangle im_alloc, got {mut_syms}")
            base_h.write_text(orig_base, encoding="utf-8")

            # (b) Inactive guard (#ifdef _MSC_VER around extern "C") on file.h must fail target guard check.
            file_h = scratch / "include/impossible/file.h"
            orig_file = file_h.read_text(encoding="utf-8")
            file_h.write_text(
                orig_file.replace(
                    '#ifdef __cplusplus\nextern "C" {\n#endif',
                    '#ifdef _MSC_VER\n#ifdef __cplusplus\nextern "C" {\n#endif\n#endif',
                ).replace(
                    "#ifdef __cplusplus\n}\n#endif",
                    "#ifdef _MSC_VER\n#ifdef __cplusplus\n}\n#endif\n#endif",
                ),
                encoding="utf-8",
            )
            ok_msc, _ = self._check_header_extern_c_guard(clang, scratch_inc, file_h, "<impossible/file.h>")
            self.assertFalse(ok_msc, "inactive #ifdef _MSC_VER extern \"C\" guard must fail target guard check")
            file_h.write_text(orig_file, encoding="utf-8")

            # (c) Removing extern "C" from a data-only (ui/theme_data.h) or types-only (ui/template.h)
            #     header while leaving base.h intact must fail the target guard check.
            for rel_mut, sp_mut in (("ui/theme_data.h", '"theme_data.h"'), ("ui/template.h", '"template.h"')):
                p_mut = scratch / rel_mut
                orig_txt = p_mut.read_text(encoding="utf-8")
                p_mut.write_text(re.sub(r'#ifdef __cplusplus\n(?:extern "C" \{|\})\n#endif\n?', "", orig_txt), encoding="utf-8")
                ok_m, _ = self._check_header_extern_c_guard(clang, scratch_inc, p_mut, sp_mut)
                self.assertFalse(ok_m, f"removing extern \"C\" from {rel_mut} must fail guard check")
                p_mut.write_text(orig_txt, encoding="utf-8")

            # (d) Adding an unguarded header in a nested subdirectory beneath ui/ must be discovered and fail.
            extra_h = scratch / "ui/widgets/unguarded_probe.h"
            extra_h.parent.mkdir(parents=True, exist_ok=True)
            extra_h.write_text("#pragma once\nvoid im_unguarded_probe(void);\n", encoding="utf-8")
            self.assertIn("ui/widgets/unguarded_probe.h", self._discover_exported_headers(scratch))
            ok_e, _ = self._check_header_extern_c_guard(clang, scratch_inc, extra_h, '"widgets/unguarded_probe.h"')
            self.assertFalse(ok_e, "new unguarded nested header in ui/widgets/ must fail guard check")


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class ImageFixture(unittest.TestCase):
    def test_image_fixture_decoder(self):
        import private_desktop
        res = private_desktop.run([str(BUILD / "image-tests.exe")], capture_output=True, text=True, timeout=60)
        self.assertEqual(res.returncode, 0, res.stderr)


class UnicodePart(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(ROOT / "tools"))
        import gen_unicode
        cls.gen = gen_unicode
        cls.pin = gen_unicode.load_pin()
        cls.cache = gen_unicode.DEFAULT_CACHE
        for rel in cls.pin["files"]:
            gen_unicode.ensure_ucd_file(cls.pin, rel, cls.cache, allow_network=True)

    def test_generator_determinism_license_and_refusal_paths(self):
        # 1. Committed tables pass --check --no-network.
        res = subprocess.run(
            [sys.executable, str(ROOT / "tools/gen_unicode.py"), "--check", "--no-network"],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(res.returncode, 0, res.stderr)

        # 2. License notice travels with parts/unicode/ and matches pinned license sha256.
        want_lic = self.pin["license"]["sha256"]
        for p in (ROOT / "licenses/UNICODE-LICENSE-V3.txt", ROOT / "parts/unicode/LICENSE.txt"):
            self.assertTrue(p.is_file(), f"missing {p}")
            self.assertEqual(self.gen.sha256_bytes(p.read_bytes()), want_lic)
        for gen_file in (ROOT / "parts/unicode/unicode_data.h", ROOT / "parts/unicode/unicode_data.c"):
            head = gen_file.read_text(encoding="utf-8")[:600]
            self.assertIn("Do not edit.", head)
            self.assertIn("Unicode License v3", head)
        # 2b. Site API reference discovers unicode.h and omits internal generated unicode_data.h.
        import importlib.util
        spec = importlib.util.spec_from_file_location("impossible_site_build", ROOT / "tools/site/build.py")
        site_build = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(site_build)
        site = site_build.Site(ROOT, BUILD, run=False)
        site.generated()
        names = {p.name for p in site.pages}
        self.assertIn("api-unicode", names)
        self.assertNotIn("api-unicode_data", names)

        # 3. Drifted generated output fails --check WITHOUT rewriting the drifted file.
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "out"
            out_dir.mkdir()
            for name in ("unicode_data.h", "unicode_data.c"):
                shutil.copy2(ROOT / "parts/unicode" / name, out_dir / name)
            drifted_h = out_dir / "unicode_data.h"
            drifted_text = drifted_h.read_text(encoding="utf-8") + "\n/* drift */\n"
            drifted_h.write_text(drifted_text, encoding="utf-8")
            chk = subprocess.run(
                [sys.executable, str(ROOT / "tools/gen_unicode.py"), "--check", "--no-network", "--out-dir", str(out_dir)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertNotEqual(chk.returncode, 0)
            self.assertEqual(drifted_h.read_text(encoding="utf-8"), drifted_text)

        # 4. Corrupt cached input is refused before use.
        with tempfile.TemporaryDirectory() as tmp:
            bad_cache = Path(tmp) / "cache"
            ver_dir = bad_cache / self.pin["version"]
            shutil.copytree(self.cache / self.pin["version"], ver_dir)
            (ver_dir / "UnicodeData.txt").write_bytes(b"corrupted")
            bad = subprocess.run(
                [sys.executable, str(ROOT / "tools/gen_unicode.py"), "--check", "--no-network", "--cache-dir", str(bad_cache)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("corrupt cached UCD file", bad.stderr)

    def _run_fixture(self, flag, payload):
        exe = BUILD / "unicode-tests.exe"
        self.assertTrue(exe.is_file(), f"missing {exe}; run python3 tools/build.py")
        args = [str(exe)] + ([flag] if flag else [])
        res = subprocess.run(args, input=payload, capture_output=True, text=True, timeout=180)
        return res

    def _assert_suite(self, flag, label, payload, expected_count):
        res = self._run_fixture(flag, payload)
        self.assertEqual(res.returncode, 0, f"{label} failed (rc={res.returncode}):\n{res.stdout}\n{res.stderr}")
        self.assertIn(f"SUITE {label} executed={expected_count} failed=0", res.stdout, res.stdout)

    @unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
    def test_unicode_self_tests_and_ucd_suites(self):
        # 1. Self-tests: buffers/guards, wrapped bidi L1/L2, every-cut streaming breaks, mixed casefold, errors.
        self_res = self._run_fixture(None, "")
        self.assertEqual(self_res.returncode, 0, f"self-tests failed rc={self_res.returncode}: {self_res.stdout} {self_res.stderr}")
        self.assertIn("SELF_TESTS OK", self_res.stdout)

        ver_dir = self.cache / self.pin["version"]

        # 2. Break suites: GraphemeBreakTest, WordBreakTest, LineBreakTest (100% of vectors, whole + 1-by-1 streaming).
        for flag, label, rel in (
            ("--suite-grapheme", "grapheme", "auxiliary/GraphemeBreakTest.txt"),
            ("--suite-word", "word", "auxiliary/WordBreakTest.txt"),
            ("--suite-line", "line", "auxiliary/LineBreakTest.txt"),
        ):
            lines = []
            for raw in (ver_dir / rel).read_text(encoding="utf-8").splitlines():
                body = raw.split("#", 1)[0].strip()
                if not body:
                    continue
                tokens = body.split()
                cps = []
                brks = []
                for idx, tok in enumerate(tokens):
                    if idx % 2 == 0:
                        brks.append("1" if tok == "÷" else "0")
                    else:
                        cps.append(tok)
                lines.append(f"{' '.join(cps)}|{''.join(brks)}")
            self._assert_suite(flag, label, "\n".join(lines) + "\n", len(lines))

        # 3. BidiTest.txt (all active paragraph modes per bitset).
        bidi_lines = []
        bidi_expected = 0
        cur_levels = []
        cur_order = []
        for raw in (ver_dir / "BidiTest.txt").read_text(encoding="utf-8").splitlines():
            body = raw.split("#", 1)[0].strip()
            if not body:
                continue
            if body.startswith("@Levels:"):
                cur_levels = ["255" if x == "x" else x for x in body[8:].split()]
            elif body.startswith("@Reorder:"):
                cur_order = body[9:].split()
            else:
                cls_part, bit_part = body.split(";", 1)
                bitset = int(bit_part.strip(), 16)
                cls_nums = [str(self.gen.BIDI_MAP[c]) for c in cls_part.split()]
                bidi_lines.append(f"{bitset}|{' '.join(cls_nums)}|{' '.join(cur_levels)}|{' '.join(cur_order)}")
                for m in range(3):
                    if bitset & (1 << m):
                        bidi_expected += 1
        self._assert_suite("--suite-bidi", "bidi", "\n".join(bidi_lines) + "\n", bidi_expected)

        # 4. BidiCharacterTest.txt (100% of vectors).
        bc_lines = []
        for raw in (ver_dir / "BidiCharacterTest.txt").read_text(encoding="utf-8").splitlines():
            body = raw.split("#", 1)[0].strip()
            if not body:
                continue
            parts = [p.strip() for p in body.split(";")]
            req_base = "-1" if parts[1] == "2" else parts[1]
            exp_lvls = ["255" if x == "x" else x for x in parts[3].split()]
            bc_lines.append(f"{req_base}|{parts[0]}|{parts[2]}|{' '.join(exp_lvls)}|{parts[4]}")
        self._assert_suite("--suite-bidi-char", "bidi_char", "\n".join(bc_lines) + "\n", len(bc_lines))

        # 5. NormalizationTest.txt (100% of vectors across NFD, NFC, NFKD, NFKC + Part 1 identity requirement).
        norm_lines = []
        part1_cps = []
        in_part1 = False
        for raw in (ver_dir / "NormalizationTest.txt").read_text(encoding="utf-8").splitlines():
            body = raw.split("#", 1)[0].strip()
            if not body:
                continue
            if body.startswith("@"):
                in_part1 = body.startswith("@Part1")
                continue
            cols = [c.strip() for c in body.split(";")[:5]]
            norm_lines.append("|".join(cols))
            if in_part1 and " " not in cols[0]:
                part1_cps.append(cols[0])
        self._assert_suite("--suite-norm", "norm", "\n".join(norm_lines) + "\n", len(norm_lines))
        self._assert_suite("--suite-norm-id", "norm_id", "\n".join(part1_cps) + "\n", 0x110000 - len(part1_cps))

        # 5b. Fixture rejects malformed non-hex token cleanly without hanging.
        bad_tok = self._run_fixture("--suite-word", "ZZZZ|11\n")
        self.assertNotEqual(bad_tok.returncode, 0)

        # 6. CaseFolding.txt (all C, F, S, T mappings + unlisted identity defaults across all 3 modes).
        cf_map = {}
        for row in self.gen.iter_ucd_rows(ver_dir / "CaseFolding.txt"):
            cf_map.setdefault(int(row[0], 16), {})[row[1]] = row[2]
        cf_lines = []
        for cp, statuses in sorted(cf_map.items()):
            hex_cp = f"{cp:04X}"
            full = statuses.get("C") or statuses.get("F") or hex_cp
            simp = statuses.get("C") or statuses.get("S") or hex_cp
            turk = statuses.get("T") or full
            cf_lines.append(f"0|{hex_cp}|{full}")
            cf_lines.append(f"1|{hex_cp}|{simp}")
            cf_lines.append(f"2|{hex_cp}|{turk}")
        # Add unlisted identity defaults (lowercase, digits, punctuation, CJK, emoji, unassigned).
        for id_cp in (0x0061, 0x0030, 0x0021, 0x4E00, 0x1F600, 0x0378):
            h = f"{id_cp:04X}"
            for mode in (0, 1, 2):
                cf_lines.append(f"{mode}|{h}|{h}")
        self._assert_suite("--suite-casefold", "casefold", "\n".join(cf_lines) + "\n", len(cf_lines))

        # 7. Independent parser of pinned UCD files verifying ALL 1,114,112 codepoints (0x0000..0x10FFFF)
        # using public C enum values from parts/unicode/unicode.h (never reusing gen_unicode's maps).
        test_gc_map = {
            name: i for i, name in enumerate([
                "Cn", "Lu", "Ll", "Lt", "Lm", "Lo",
                "Mn", "Mc", "Me",
                "Nd", "Nl", "No",
                "Pc", "Pd", "Ps", "Pe", "Pi", "Pf", "Po",
                "Sm", "Sc", "Sk", "So",
                "Zs", "Zl", "Zp",
                "Cc", "Cf", "Cs", "Co",
            ])
        }
        test_eaw_map = {name: i for i, name in enumerate(["N", "A", "F", "H", "Na", "W"])}
        test_bidi_map = {
            name: i for i, name in enumerate([
                "L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN",
                "B", "S", "WS", "ON",
                "LRE", "LRO", "RLE", "RLO", "PDF",
                "LRI", "RLI", "FSI", "PDI",
            ])
        }

        def _parse_rng(tok):
            if ".." in tok:
                a, b = tok.split("..", 1)
                return int(a, 16), int(b, 16)
            v = int(tok, 16)
            return v, v

        def _rows(rel_path):
            for line in (ver_dir / rel_path).read_text(encoding="utf-8").splitlines():
                s = line.split("#", 1)[0].strip()
                if s:
                    yield [f.strip() for f in s.split(";")]

        total_cps = 0x110000
        gc_exp = [0] * total_cps
        eaw_exp = [0] * total_cps
        ccc_exp = [0] * total_cps
        bidi_exp = [0] * total_cps
        script_exp = ["Unknown"] * total_cps
        name_exp = [""] * total_cps
        mirror_exp = {}
        bracket_exp = {}

        for row in _rows("extracted/DerivedGeneralCategory.txt"):
            lo, hi = _parse_rng(row[0])
            val = test_gc_map[row[1]]
            gc_exp[lo : hi + 1] = [val] * (hi - lo + 1)
        for row in _rows("EastAsianWidth.txt"):
            lo, hi = _parse_rng(row[0])
            val = test_eaw_map[row[1]]
            eaw_exp[lo : hi + 1] = [val] * (hi - lo + 1)
        for row in _rows("extracted/DerivedCombiningClass.txt"):
            lo, hi = _parse_rng(row[0])
            val = int(row[1])
            ccc_exp[lo : hi + 1] = [val] * (hi - lo + 1)
        # Independent parse of # @missing: default bidi ranges + explicit DerivedBidiClass rows.
        long_bidi = {"Left_To_Right": "L", "Right_To_Left": "R", "Arabic_Letter": "AL", "European_Terminator": "ET"}
        for line in (ver_dir / "extracted/DerivedBidiClass.txt").read_text(encoding="utf-8").splitlines():
            s = line.strip()
            if s.startswith("# @missing:"):
                parts = [p.strip() for p in s[len("# @missing:"):].split(";")]
                lo, hi = _parse_rng(parts[0])
                val = test_bidi_map[long_bidi.get(parts[1], parts[1])]
                bidi_exp[lo : hi + 1] = [val] * (hi - lo + 1)
        for row in _rows("extracted/DerivedBidiClass.txt"):
            lo, hi = _parse_rng(row[0])
            val = test_bidi_map[row[1]]
            bidi_exp[lo : hi + 1] = [val] * (hi - lo + 1)
        for row in _rows("Scripts.txt"):
            lo, hi = _parse_rng(row[0])
            script_exp[lo : hi + 1] = [row[1]] * (hi - lo + 1)
        for row in _rows("BidiMirroring.txt"):
            mirror_exp[int(row[0], 16)] = int(row[1], 16)
        for row in _rows("BidiBrackets.txt"):
            bracket_exp[int(row[0], 16)] = (1 if row[2] == "o" else 2, int(row[1], 16))
        for row in _rows("extracted/DerivedName.txt"):
            lo, hi = _parse_rng(row[0])
            nm = row[1]
            if nm.endswith("*"):
                pfx = nm[:-1]
                for cp in range(lo, hi + 1):
                    name_exp[cp] = f"{pfx}{cp:04X}"
            else:
                for cp in range(lo, hi + 1):
                    name_exp[cp] = nm

        # Send all 1,114,112 codepoints in 4 chunks so each fixture stdin stays small and fast.
        chunk_size = 0x44000
        checked_total = 0
        for start_cp in range(0, total_cps, chunk_size):
            end_cp = min(total_cps, start_cp + chunk_size)
            prop_lines = []
            for cp in range(start_cp, end_cp):
                bt, bp = bracket_exp.get(cp, (0, 0))
                prop_lines.append(
                    f"{cp:X}|{gc_exp[cp]}|{eaw_exp[cp]}|{ccc_exp[cp]}|{bidi_exp[cp]}|"
                    f"{script_exp[cp]}|{mirror_exp.get(cp, 0):X}|{bt}|{bp:X}|{name_exp[cp]}"
                )
            self._assert_suite("--suite-props", "props", "\n".join(prop_lines) + "\n", end_cp - start_cp)
            checked_total += end_cp - start_cp
        self.assertEqual(checked_total, 1114112)


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class InflateAndChecksum(unittest.TestCase):
    def test_inflate_and_checksums_10000_random_streaming_and_1gb_bomb(self):
        import gzip
        import random
        import struct
        import zlib

        exe = BUILD / "test" / "inflate-tests.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 1. Self-contained unit vectors (CRC-32, Adler-32, zlib vector, exact limit, FDICT, truncation, trailing bytes).
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("inflate_tests: ALL PASSED", res.stdout)

        # 2. Persistent batch process for 10,000 random zlib round-trips, byte-by-byte streaming, gzip, and 1 GB bomb!
        proc = private_desktop.popen(
            [str(exe), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        killed = False
        try:
            def read_exact(n):
                buf = bytearray()
                while len(buf) < n:
                    chunk = proc.stdout.read(n - len(buf))
                    if not chunk:
                        raise RuntimeError(f"EOF from inflate-tests: {proc.stderr.read().decode('utf-8', 'replace')}")
                    buf.extend(chunk)
                return bytes(buf)

            def check_cksum(data: bytes):
                proc.stdin.write(struct.pack("<II", 1, len(data)) + data)
                proc.stdin.flush()
                crc, adl = struct.unpack("<II", read_exact(8))
                self.assertEqual(crc, zlib.crc32(data) & 0xFFFFFFFF)
                self.assertEqual(adl, zlib.adler32(data) & 0xFFFFFFFF)

            def run_inflate(fmt: int, comp: bytes, out_cap: int, has_limit=False, limit=0, stream_1by1=False):
                flags = (1 if has_limit else 0) | (2 if stream_1by1 else 0)
                proc.stdin.write(struct.pack("<IBBIII", 2, fmt, flags, limit, out_cap, len(comp)) + comp)
                proc.stdin.flush()
                st, iu, olen = struct.unpack("<III", read_exact(12))
                out = read_exact(olen) if olen else b""
                return st, iu, out

            rng = random.Random(20261125)

            # Checksum verification across 100 varied lengths (0 to 32 KB)
            for n in (0, 1, 2, 3, 7, 15, 64, 5551, 5552, 5553, 16384, 32768):
                check_cksum(rng.randbytes(n))
            for _ in range(88):
                check_cksum(rng.randbytes(rng.randint(0, 4096)))

            # 10,000 random inputs compressed at EVERY level 0..9 (100,000 round-trips) across raw/zlib/gzip!
            wbits_for = {0: -15, 1: 15, 2: 31}
            for i in range(10000):
                fmt = i % 3
                kind = i % 4
                if kind == 0:
                    raw = rng.randbytes(rng.randint(0, 32))
                elif kind == 1:
                    raw = bytes([rng.randint(0, 255)]) * rng.randint(1, 120)
                elif kind == 2:
                    pat = rng.randbytes(rng.randint(1, 10))
                    raw = (pat * rng.randint(2, 20))[: rng.randint(1, 180)]
                else:
                    # Larger repetitive+mixed inputs trigger dynamic Huffman blocks (BTYPE=2) across levels!
                    raw = (rng.randbytes(rng.randint(8, 24)) * rng.randint(8, 20)) + rng.randbytes(rng.randint(64, 192))
                for level in range(10):
                    cobj = zlib.compressobj(level=level, wbits=wbits_for[fmt])
                    comp = cobj.compress(raw) + cobj.flush()
                    st, iu, out = run_inflate(fmt, comp, max(len(raw) + 16, 64), has_limit=True, limit=len(raw))
                    self.assertEqual(st, 0, f"case {i} fmt={fmt} level={level} len={len(raw)} st={st}")
                    self.assertEqual(out, raw, f"case {i} level={level} mismatch")
                    self.assertEqual(iu, len(comp), f"case {i} level={level} in_used")

            # Byte-at-a-time streaming (1-byte input AND 1-byte output) across raw, stored, fixed, dynamic,
            # overlapping matches (dist=1, dist=3), 32 KiB window wrap, and multi-member gzip!
            raw_c = zlib.compressobj(9, zlib.DEFLATED, -15)
            raw_stream = raw_c.compress(b"hello " * 100) + raw_c.flush()
            wrap_data = (rng.randbytes(1024) * 40)[:40960]
            stream_cases = [
                (0, raw_stream, b"hello " * 100),
                (1, zlib.compress(b"stored block test " * 20, 0), b"stored block test " * 20),
                (1, zlib.compress(b"A" * 5000, 6), b"A" * 5000),
                (1, zlib.compress(b"ABC" * 2000, 9), b"ABC" * 2000),
                (1, zlib.compress(wrap_data, 6), wrap_data),
                (2, gzip.compress(b"FirstMember!") + gzip.compress(b"SecondMember!"), b"FirstMember!SecondMember!"),
            ]
            for fmt, comp, expected in stream_cases:
                st, iu, out = run_inflate(fmt, comp, len(expected) + 16, stream_1by1=True)
                self.assertEqual(st, 0, f"1-by-1 fmt={fmt} st={st}")
                self.assertEqual(out, expected)
                self.assertEqual(iu, len(comp))

            # Deterministic RFC 1951 degenerate dynamic-block tests:
            # (a) HDIST=32 (with reserved 30/31 zero-length) + empty distance tree on literal-only 'A' -> OK;
            # (b) zlib small advertised window (CINFO=0 -> 256B window) rejecting distance 300 -> BAD_DATA (6).
            def pack_bits(pairs):
                val, cnt = 0, 0
                out_b = bytearray()
                for bits, n in pairs:
                    val |= (bits & ((1 << n) - 1)) << cnt
                    cnt += n
                    while cnt >= 8:
                        out_b.append(val & 0xFF)
                        val >>= 8
                        cnt -= 8
                if cnt:
                    out_b.append(val & 0xFF)
                return bytes(out_b)

            # Build dynamic block: BFINAL=1, BTYPE=2, HLIT=257 (0), HDIST=32 (31), HCLEN=19 (15)
            # clen symbols: 0=len 2 (00), 1=len 2 (01), 18=len 1 (1).
            # Wait: 0 -> len 2 (code 10), 1 -> len 2 (code 11), 18 -> len 1 (code 0): canonical!
            # clen_order: [16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15]
            clens = {18: 1, 0: 2, 1: 2}
            clen_order = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]
            bits = [(1, 1), (2, 2), (0, 5), (31, 5), (15, 4)]
            for sym in clen_order:
                bits.append((clens.get(sym, 0), 3))
            # Emit 257 litlen lengths ('A'=65 has len 1, 256 EOB has len 1; all others 0) + 32 dist lengths (all 0):
            # sym 18 = code 0 (1 bit) + 7 extra bits for 11..138 zeros; sym 0 = code 0b10 (LSB-first: 0b01? No, canonical 10 -> reversed 01!), sym 1 = code 0b11 (2 bits)
            # 65 zeros = sym 18 (extra 54); lit 'A'=1 (0b11); 190 zeros = 138 (extra 127) + 52 (extra 41); EOB 256=1 (0b11); 32 dist zeros = sym 18 (extra 21)
            bits.extend([
                (0, 1), (65 - 11, 7),
                (0b11, 2),
                (0, 1), (138 - 11, 7),
                (0, 1), (52 - 11, 7),
                (0b11, 2),
                (0, 1), (32 - 11, 7),
                # Litlen canonical: 'A' (65) = 0 (1 bit), EOB (256) = 1 (1 bit)
                (0, 1), (1, 1),
            ])
            dyn_hdist32_empty = pack_bits(bits)
            st_d, _, out_d = run_inflate(0, dyn_hdist32_empty, 16)
            self.assertEqual(st_d, 0, f"dynamic HDIST=32 + empty dist tree should return OK, got {st_d}")
            self.assertEqual(out_d, b"A")

            # (b) Dynamic block with empty distance tree attempting a match (len symbol 257) -> IM_INFLATE_BAD_DATA (6)
            # HLIT=258 (1), HDIST=1 (0), HCLEN=19 (15); litlen: 'A'=65 (len 2), EOB=256 (len 2), match=257 (len 1); dist: 0 (len 0)
            clens2 = {18: 1, 1: 2, 2: 2}
            bits2 = [(1, 1), (2, 2), (1, 5), (0, 5), (15, 4)]
            for sym in clen_order:
                bits2.append((clens2.get(sym, 0), 3))
            # clen canonical: 18->0 (1b), 1->10 (2b, LSB-first: 0b01), 2->11 (2b, LSB-first: 0b11)
            # 65 zeros (18: 54), 'A'=len 2 (0b11), 190 zeros (138+52), EOB 256=len 2 (0b11), match 257=len 1 (0b01), 1 dist zero -> need sym 0!
            # Simpler: clens2 = {18:1, 0:2, 1:3, 2:3}: 18=0(1b), 0=10(0b01), 1=110(0b011), 2=111(0b111)
            clens2 = {18: 1, 0: 2, 1: 3, 2: 3}
            bits2 = [(1, 1), (2, 2), (1, 5), (0, 5), (15, 4)]
            for sym in clen_order:
                bits2.append((clens2.get(sym, 0), 3))
            bits2.extend([
                (0, 1), (65 - 11, 7),
                (0b111, 3),            # 'A' (65) len 2
                (0, 1), (138 - 11, 7),
                (0, 1), (52 - 11, 7),
                (0b111, 3),            # EOB (256) len 2
                (0b011, 3),            # match (257) len 1
                (0b01, 2),             # dist 0 len 0 (empty distance tree!)
                # Litlen canonical: 257->0 (1b), 'A'->10 (0b01), EOB->11 (0b11)
                (0b01, 2),             # emit 'A'
                (0, 1),                # emit match 257 -> attempts dist decode on empty dist tree!
            ])
            st_m, _, _ = run_inflate(0, pack_bits(bits2), 16)
            self.assertEqual(st_m, 6, f"match with empty distance tree must return BAD_DATA (6), got {st_m}")

            # Zlib small advertised window (CINFO=0 -> 256 bytes) rejecting a 300-byte back-reference -> BAD_DATA (6)
            big_z = bytearray(zlib.compress(b"X" * 400 + b"Y" * 100 + b"X" * 400, 9))
            # Rewrite CMF from 0x78 (CINFO=7) to 0x08 (CINFO=0, 256B window) with valid FLG check bits
            cmf = 0x08
            flg = (31 - ((cmf * 256) % 31)) % 31
            big_z[0], big_z[1] = cmf, flg
            st_w, _, _ = run_inflate(1, bytes(big_z), 1024)
            self.assertEqual(st_w, 6, f"zlib distance > advertised 256B window must return BAD_DATA (6), got {st_w}")

            # Gzip optional fields (FEXTRA + FNAME + FCOMMENT + FHCRC) split byte-by-byte + bad FHCRC + reserved flag
            body_raw = b"Gzip optional headers work!"
            body_c = zlib.compressobj(6, zlib.DEFLATED, -15)
            defl = body_c.compress(body_raw) + body_c.flush()
            hdr = bytearray([0x1F, 0x8B, 0x08, 0x1E, 0, 0, 0, 0, 0, 255])  # FHCRC|FEXTRA|FNAME|FCOMMENT
            hdr += struct.pack("<H", 4) + b"ABCD"
            hdr += b"file.txt\x00"
            hdr += b"a comment\x00"
            fhcrc = zlib.crc32(hdr) & 0xFFFF
            gz_opt = bytes(hdr) + struct.pack("<H", fhcrc) + defl + struct.pack("<II", zlib.crc32(body_raw) & 0xFFFFFFFF, len(body_raw))
            st, _, out = run_inflate(2, gz_opt, len(body_raw) + 16, stream_1by1=True)
            self.assertEqual(st, 0)
            self.assertEqual(out, body_raw)

            # Bad FHCRC -> IM_INFLATE_BAD_CHECKSUM (7)
            bad_fhcrc = bytearray(gz_opt)
            bad_fhcrc[len(hdr)] ^= 0xFF
            st, _, _ = run_inflate(2, bytes(bad_fhcrc), 64)
            self.assertEqual(st, 7)

            # Reserved gzip flag -> IM_INFLATE_BAD_DATA (6)
            bad_flg = bytearray(gz_opt)
            bad_flg[3] |= 0x20
            st, _, _ = run_inflate(2, bytes(bad_flg), 64)
            self.assertEqual(st, 6)

            # Multi-member gzip: damaged 2nd trailer -> BAD_CHECKSUM (7); 2nd member crossing limit -> LIMIT (3)
            gz2 = gzip.compress(b"12345") + gzip.compress(b"67890")
            gz2_bad = bytearray(gz2)
            gz2_bad[-1] ^= 1
            self.assertEqual(run_inflate(2, bytes(gz2_bad), 32)[0], 7)
            self.assertEqual(run_inflate(2, gz2, 32, has_limit=True, limit=7)[0], 3)

            # 1 GB zip bomb refused at 1 MB output_limit with IM_INFLATE_LIMIT (3) and exact total_out == 1 MB!
            c_bomb = zlib.compressobj(level=9, wbits=15)
            chunk_1mb = b"\x00" * (1024 * 1024)
            parts = [c_bomb.compress(chunk_1mb) for _ in range(1024)]
            parts.append(c_bomb.flush())
            bomb = b"".join(parts)
            self.assertLess(len(bomb), 1500000)
            limit_1mb = 1024 * 1024
            proc.stdin.write(struct.pack("<IBII", 3, 1, limit_1mb, len(bomb)) + bomb)
            proc.stdin.flush()
            st_b, tout_b = struct.unpack("<IQ", read_exact(12))
            self.assertEqual(st_b, 3, f"1 GB bomb must return IM_INFLATE_LIMIT (3), got {st_b}")
            self.assertEqual(tout_b, limit_1mb)
        except Exception:
            killed = True
            proc.kill()
            raise
        finally:
            if proc.stdin:
                proc.stdin.close()
            if proc.stdout:
                proc.stdout.close()
            err_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if proc.stderr:
                proc.stderr.close()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
                raise
            if not killed:
                self.assertEqual(proc.returncode, 0, err_text)


def _ensure_archive(manifest: dict, archive: Path) -> None:
    """Keep only complete, pinned decoder archives across jobs."""
    import hashlib
    import time
    import urllib.error
    import urllib.request

    expected = manifest["archive_sha256"]
    if archive.is_file() and hashlib.sha256(archive.read_bytes()).hexdigest() == expected:
        return
    archive.parent.mkdir(parents=True, exist_ok=True)
    for attempt in range(5):
        try:
            with urllib.request.urlopen(manifest["archive_url"], timeout=60) as response:
                data = response.read()
            break
        except (TimeoutError, urllib.error.URLError) as exc:
            if attempt == 4 or isinstance(exc, urllib.error.HTTPError):
                raise
            time.sleep(2 ** (attempt + 1))
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError(f"{archive.name} archive SHA-256 mismatch")
    with tempfile.TemporaryDirectory(dir=archive.parent) as tmp:
        staged = Path(tmp) / "download"
        staged.write_bytes(data)
        os.replace(staged, archive)


def _decoder_archive(manifest: dict) -> Path:
    archive = Path.home() / ".cache" / "impossible-sdk-archives" / manifest["archive_sha256"]
    _ensure_archive(manifest, archive)
    return archive


class DecoderArchives(unittest.TestCase):
    def test_timeout_retries_and_only_verified_bytes_enter_cache(self):
        import hashlib
        import io
        import urllib.error
        from unittest import mock

        data = b"test archive"
        manifest = {"archive_url": "https://example.invalid/fixture", "archive_sha256": hashlib.sha256(data).hexdigest()}
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "suite.zip"
            timeout = urllib.error.URLError(TimeoutError(10060, "connection timed out"))
            with mock.patch("urllib.request.urlopen", side_effect=[timeout, io.BytesIO(data)]) as fetch, \
                 mock.patch("time.sleep"):
                _ensure_archive(manifest, archive)
                _ensure_archive(manifest, archive)
            self.assertEqual(fetch.call_count, 2)
            self.assertEqual(archive.read_bytes(), data)
            archive.unlink()
            with mock.patch("urllib.request.urlopen", return_value=io.BytesIO(b"wrong")):
                with self.assertRaisesRegex(ValueError, "SHA-256"):
                    _ensure_archive(manifest, archive)
            self.assertEqual(list(Path(tmp).iterdir()), [])
            with mock.patch("urllib.request.urlopen", side_effect=timeout) as fetch, mock.patch("time.sleep"):
                with self.assertRaises(urllib.error.URLError):
                    _ensure_archive(manifest, archive)
            self.assertEqual(fetch.call_count, 5)


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class PngDecoder(unittest.TestCase):
    def _ensure_pngsuite(self, manifest: dict) -> Path:
        import hashlib
        import tarfile

        cache_dir = Path.home() / ".cache" / "impossible-sdk" / "pngsuite"
        files = manifest["files"]

        def cache_valid() -> bool:
            if not cache_dir.is_dir():
                return False
            for name, meta in files.items():
                p = cache_dir / name
                if not p.is_file():
                    return False
                if hashlib.sha256(p.read_bytes()).hexdigest() != meta["file_sha256"]:
                    return False
            return True

        if not cache_valid():
            cache_dir.mkdir(parents=True, exist_ok=True)
            tgz_path = _decoder_archive(manifest)
            with tarfile.open(tgz_path, "r:gz") as tf:
                tf.extractall(cache_dir, filter="data")
            self.assertTrue(cache_valid(), "PngSuite extracted file SHA-256 verification failed")
        return cache_dir

    def test_png_decoder_pngsuite_synthetic_boundaries_and_all_prefixes(self):
        import hashlib
        import json
        import os
        import signal
        import struct
        import threading
        import zlib

        exe = BUILD / "test" / "png-tests.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 1. Unit tests (max IHDR 0 allocs, independent limits, 33B probe, NULL limits, RGBA8/BGRA8, OOM, late CRC).
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("png_tests: ALL PASSED", res.stdout)

        # 2. Load pinned cross-host PngSuite manifest and verify every file SHA-256 even on warm cache.
        manifest = json.loads((ROOT / "tests" / "data" / "pngsuite_ref.json").read_text(encoding="utf-8"))
        cache_dir = self._ensure_pngsuite(manifest)

        err_enum = {
            "IM_IMAGE_OK": 0,
            "IM_IMAGE_BAD_ARG": 1,
            "IM_IMAGE_INVALID": 2,
            "IM_IMAGE_TRUNCATED": 3,
            "IM_IMAGE_UNSUPPORTED": 4,
            "IM_IMAGE_TOO_LARGE": 5,
            "IM_IMAGE_NO_MEMORY": 6,
        }

        proc = private_desktop.popen(
            [str(exe), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        killed = False
        timed_out = False
        active_op = ["startup"]

        def reap_proc():
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    stdin=subprocess.DEVNULL,
                )
            else:
                try:
                    os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
                except OSError:
                    proc.kill()

        def on_deadline():
            nonlocal timed_out, killed
            timed_out = True
            killed = True
            reap_proc()

        watchdog = threading.Timer(120.0, on_deadline)
        watchdog.daemon = True
        watchdog.start()
        try:
            def read_exact(n: int) -> bytes:
                buf = bytearray()
                while len(buf) < n:
                    chunk = proc.stdout.read(n - len(buf))
                    if not chunk:
                        if timed_out:
                            raise TimeoutError(f"png-tests timed out during {active_op[0]}")
                        raise RuntimeError(f"EOF from png-tests during {active_op[0]}")
                    buf.extend(chunk)
                return bytes(buf)

            def decode_buf(data: bytes, bgra: bool = False, label: str = "decode"):
                active_op[0] = label
                op = 2 if bgra else 1
                proc.stdin.write(struct.pack("<II", op, len(data)) + data)
                proc.stdin.flush()
                err, w, h, bsz, leak = struct.unpack("<IIIII", read_exact(20))
                px = read_exact(bsz) if (err == 0 and bsz > 0) else b""
                return err, w, h, bsz, leak, px

            def check_all_prefixes(data: bytes, label: str = "prefixes"):
                active_op[0] = label
                proc.stdin.write(struct.pack("<II", 3, len(data)) + data)
                proc.stdin.flush()
                return struct.unpack("<II", read_exact(8))

            # 2a. All 176 PngSuite files: 162 valid pixel-for-pixel + 14 invalid named errors.
            valid_count = 0
            invalid_count = 0
            for name, meta in sorted(manifest["files"].items()):
                raw = (cache_dir / name).read_bytes()
                err, w, h, bsz, leak, px = decode_buf(raw, bgra=False, label=f"decode:{name}")
                self.assertEqual(leak, 0, f"{name}: allocator/zero-image invariant failed")
                if meta["valid"]:
                    valid_count += 1
                    self.assertEqual(err, 0, f"{name}: expected IM_IMAGE_OK, got {err}")
                    self.assertEqual(w, meta["width"], f"{name}: width mismatch")
                    self.assertEqual(h, meta["height"], f"{name}: height mismatch")
                    self.assertEqual(bsz, w * h * 4, f"{name}: byte_size mismatch")
                    got_sha = hashlib.sha256(px).hexdigest()
                    self.assertEqual(got_sha, meta["rgba8_sha256"], f"{name}: RGBA8 pixels differ from pinned libpng")
                else:
                    invalid_count += 1
                    want_err = err_enum[meta["expected_error"]]
                    self.assertEqual(err, want_err, f"{name}: expected {meta['expected_error']} ({want_err}), got {err}")

                # Exhaustive proper-prefix test: EVERY prefix 0..len(raw)-1 must fail with zeroed image and 0 leaks.
                bad_cnt, first_bad = check_all_prefixes(raw, label=f"prefixes:{name}")
                self.assertEqual(bad_cnt, 0, f"{name}: {bad_cnt} proper prefixes succeeded or leaked (first={first_bad})")

            self.assertEqual(valid_count, 162)
            self.assertEqual(invalid_count, 14)

            # 2b. Verify BGRA8 swaps R and B while keeping G and A identical on a real color+alpha PngSuite fixture.
            for sample_name in ("tm3n3p02.png", "tbbn2c16.png", "g03n2c08.png"):
                raw = (cache_dir / sample_name).read_bytes()
                e_r, wr, hr, br, lr, px_r = decode_buf(raw, bgra=False)
                e_b, wb, hb, bb, lb, px_b = decode_buf(raw, bgra=True)
                self.assertEqual((e_r, e_b, lr, lb), (0, 0, 0, 0))
                self.assertEqual((wr, hr, br), (wb, hb, bb))
                expected_bgra = bytearray(len(px_r))
                expected_bgra[0::4] = px_r[2::4]
                expected_bgra[1::4] = px_r[1::4]
                expected_bgra[2::4] = px_r[0::4]
                expected_bgra[3::4] = px_r[3::4]
                self.assertEqual(px_b, bytes(expected_bgra), f"{sample_name}: BGRA8 channel order mismatch")

            # 2c. CRC-correct synthetic chunk, ordering, and IDAT boundary fixtures.
            sig = b"\x89PNG\r\n\x1a\n"

            def mk_chunk(ctype: bytes, data: bytes) -> bytes:
                crc = zlib.crc32(ctype + data) & 0xFFFFFFFF
                return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", crc)

            ihdr_1x1_rgba = mk_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
            ihdr_1x1_rgb = mk_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0))
            ihdr_1x1_idx1 = mk_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 1, 3, 0, 0, 0))
            iend = mk_chunk(b"IEND", b"")
            z_ok = zlib.compress(b"\x00\x11\x22\x33\x44")
            z_rgb = zlib.compress(b"\x00\x11\x22\x33")
            z_idx = zlib.compress(b"\x00\x00")

            # Indexed PLTE with 3 entries for 1-bit depth (max 2) -> IM_IMAGE_INVALID (2)
            bad_plte_over = sig + ihdr_1x1_idx1 + mk_chunk(b"PLTE", b"\x00" * 9) + mk_chunk(b"IDAT", z_idx) + iend
            self.assertEqual(decode_buf(bad_plte_over)[0], 2)

            # Truecolor PLTE after tRNS -> IM_IMAGE_INVALID (2)
            bad_plte_order = (
                sig + ihdr_1x1_rgb + mk_chunk(b"tRNS", struct.pack(">HHH", 1, 2, 3))
                + mk_chunk(b"PLTE", b"\x01\x02\x03") + mk_chunk(b"IDAT", z_rgb) + iend
            )
            self.assertEqual(decode_buf(bad_plte_order)[0], 2)

            # Non-ASCII chunk-type byte -> IM_IMAGE_INVALID (2)
            bad_ctype = sig + ihdr_1x1_rgba + mk_chunk(b"tE\x01t", b"x") + mk_chunk(b"IDAT", z_ok) + iend
            self.assertEqual(decode_buf(bad_ctype)[0], 2)

            # Unknown critical chunk -> IM_IMAGE_UNSUPPORTED (4)
            unk_crit = sig + ihdr_1x1_rgba + mk_chunk(b"AbCd", b"") + mk_chunk(b"IDAT", z_ok) + iend
            self.assertEqual(decode_buf(unk_crit)[0], 4)

            # Empty IDATs before, between (splitting Adler trailer), and after -> IM_IMAGE_OK (0)
            split_empty = (
                sig + ihdr_1x1_rgba
                + mk_chunk(b"IDAT", b"")
                + mk_chunk(b"IDAT", z_ok[:-2])
                + mk_chunk(b"IDAT", b"")
                + mk_chunk(b"IDAT", z_ok[-2:])
                + mk_chunk(b"IDAT", b"")
                + iend
            )
            e, w, h, _, leak, px = decode_buf(split_empty)
            self.assertEqual((e, w, h, leak, px), (0, 1, 1, 0, b"\x11\x22\x33\x44"))

            # Exact pixels followed by bad Adler-32 checksum -> IM_IMAGE_INVALID (2)
            z_bad_adl = z_ok[:-1] + bytes([z_ok[-1] ^ 1])
            self.assertEqual(decode_buf(sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_bad_adl) + iend)[0], 2)

            # 1 filtered byte too few -> IM_IMAGE_INVALID (2)
            z_short = zlib.compress(b"\x00\x11\x22\x33")
            self.assertEqual(decode_buf(sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_short) + iend)[0], 2)

            # 1 filtered byte too many -> IM_IMAGE_INVALID (2)
            z_long = zlib.compress(b"\x00\x11\x22\x33\x44\x55")
            self.assertEqual(decode_buf(sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_long) + iend)[0], 2)

            # Trailing unused compressed padding in same IDAT -> ignored per PNG §11.2.3 -> IM_IMAGE_OK (0) with exact pixels
            e, w, h, _, leak, px = decode_buf(sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_ok + b"\x00\xAA") + iend, label="idat:pad_same")
            self.assertEqual((e, w, h, leak, px), (0, 1, 1, 0, b"\x11\x22\x33\x44"))

            # Trailing unused compressed padding in subsequent CRC-verified IDAT -> ignored per PNG §11.2.3 -> IM_IMAGE_OK (0)
            e, w, h, _, leak, px = decode_buf(
                sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_ok) + mk_chunk(b"IDAT", b"\x00\xBB") + iend, label="idat:pad_next"
            )
            self.assertEqual((e, w, h, leak, px), (0, 1, 1, 0, b"\x11\x22\x33\x44"))

            # Invalid filter byte (5) -> IM_IMAGE_INVALID (2)
            z_bad_filt = zlib.compress(b"\x05\x11\x22\x33\x44")
            self.assertEqual(decode_buf(sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_bad_filt) + iend)[0], 2)

            # Trailing byte after IEND -> IM_IMAGE_INVALID (2)
            self.assertEqual(decode_buf(sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_ok) + iend + b"\x00")[0], 2)

            # Non-contiguous IDAT -> IM_IMAGE_INVALID (2)
            non_contig = (
                sig + ihdr_1x1_rgba + mk_chunk(b"IDAT", z_ok[:-2])
                + mk_chunk(b"tEXt", b"k\x00v") + mk_chunk(b"IDAT", z_ok[-2:]) + iend
            )
            self.assertEqual(decode_buf(non_contig)[0], 2)

            # Sub-16-bit tRNS key masking (PNG spec 11.3.2.1): unused upper bits must be masked to bit_depth.
            # (a) 8-bit grayscale sample 0x34 with tRNS key 0x0134 -> alpha 0
            ihdr_g8 = mk_chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 0, 0, 0, 0))
            png_g8_trns = sig + ihdr_g8 + mk_chunk(b"tRNS", struct.pack(">H", 0x0134)) + mk_chunk(b"IDAT", zlib.compress(b"\x00\x34")) + iend
            e, w, h, _, leak, px = decode_buf(png_g8_trns, label="trns:g8_upper_bits")
            self.assertEqual((e, w, h, leak, px), (0, 1, 1, 0, b"\x34\x34\x34\x00"))

            # (b) 8-bit RGB sample (0x12, 0x34, 0x56) with tRNS key (0x0112, 0x0234, 0x0356) -> alpha 0
            png_rgb8_trns = (
                sig + ihdr_1x1_rgb + mk_chunk(b"tRNS", struct.pack(">HHH", 0x0112, 0x0234, 0x0356))
                + mk_chunk(b"IDAT", zlib.compress(b"\x00\x12\x34\x56")) + iend
            )
            e, w, h, _, leak, px = decode_buf(png_rgb8_trns, label="trns:rgb8_upper_bits")
            self.assertEqual((e, w, h, leak, px), (0, 1, 1, 0, b"\x12\x34\x56\x00"))

            # (c) 16-bit grayscale 2x1: pixel 0 = 0x1200 (opaque), pixel 1 = 0x1201 (matches tRNS 0x1201 -> alpha 0)
            ihdr_g16 = mk_chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 16, 0, 0, 0, 0))
            png_g16_trns = (
                sig + ihdr_g16 + mk_chunk(b"tRNS", struct.pack(">H", 0x1201))
                + mk_chunk(b"IDAT", zlib.compress(b"\x00\x12\x00\x12\x01")) + iend
            )
            e, w, h, _, leak, px = decode_buf(png_g16_trns, label="trns:g16_low_byte")
            self.assertEqual((e, w, h, leak, px), (0, 2, 1, 0, b"\x12\x12\x12\xFF\x12\x12\x12\x00"))
        except Exception:
            killed = True
            reap_proc()
            raise
        finally:
            watchdog.cancel()
            if proc.stdin:
                proc.stdin.close()
            if proc.stdout:
                proc.stdout.close()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                killed = True
                reap_proc()
                proc.wait(timeout=5)
                raise
            err_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if proc.stderr:
                proc.stderr.close()
            if not killed:
                self.assertEqual(proc.returncode, 0, err_text)


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class BmpDecoder(unittest.TestCase):
    def _ensure_bmpsuite(self, manifest: dict) -> Path:
        import hashlib
        import zipfile

        cache_root = bootstrap.tools_root() / "bmpsuite"
        suite_dir = cache_root / "bmpsuite-2.7"
        groups = [
            ("g", manifest["good"]),
            ("q", manifest["questionable"]),
            ("b", manifest["bad"]),
            ("q", manifest["unsupported"]),
        ]

        def cache_valid() -> bool:
            if not suite_dir.is_dir():
                return False
            for sub, entries in groups:
                for name, meta in entries.items():
                    p = suite_dir / sub / name
                    if not p.is_file():
                        return False
                    if hashlib.sha256(p.read_bytes()).hexdigest() != meta["file_sha256"]:
                        return False
            return True

        if not cache_valid():
            cache_root.mkdir(parents=True, exist_ok=True)
            zip_path = _decoder_archive(manifest)
            with zipfile.ZipFile(zip_path, "r") as zf:
                zf.extractall(cache_root)
            self.assertTrue(cache_valid(), "bmpsuite extracted file SHA-256 verification failed")
        return suite_dir

    def test_bmp_decoder_bmpsuite_synthetic_boundaries_and_all_prefixes(self):
        import hashlib
        import json
        import os
        import signal
        import struct
        import threading

        exe = BUILD / "test" / "bmp-tests.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 1. Self-contained unit tests (max header 0 allocs, independent limits, 54B probe, NULL limits, OOM, BAD_ARG).
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("bmp_tests: ALL PASSED", res.stdout)

        # 2. Load pinned cross-host bmpsuite manifest and verify every file SHA-256 even on warm cache.
        manifest = json.loads((ROOT / "tests" / "data" / "bmpsuite_ref.json").read_text(encoding="utf-8"))
        suite_dir = self._ensure_bmpsuite(manifest)

        err_enum = {
            "IM_IMAGE_OK": 0,
            "IM_IMAGE_BAD_ARG": 1,
            "IM_IMAGE_INVALID": 2,
            "IM_IMAGE_TRUNCATED": 3,
            "IM_IMAGE_UNSUPPORTED": 4,
            "IM_IMAGE_TOO_LARGE": 5,
            "IM_IMAGE_NO_MEMORY": 6,
        }

        proc = private_desktop.popen(
            [str(exe), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        killed = False
        timed_out = False
        active_op = ["startup"]

        def reap_proc():
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    stdin=subprocess.DEVNULL,
                )
            else:
                try:
                    os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
                except OSError:
                    proc.kill()

        def on_deadline():
            nonlocal timed_out, killed
            timed_out = True
            killed = True
            reap_proc()

        watchdog = threading.Timer(120.0, on_deadline)
        watchdog.daemon = True
        watchdog.start()
        try:
            def read_exact(n: int) -> bytes:
                buf = bytearray()
                while len(buf) < n:
                    chunk = proc.stdout.read(n - len(buf))
                    if not chunk:
                        if timed_out:
                            raise TimeoutError(f"bmp-tests timed out during {active_op[0]}")
                        raise RuntimeError(f"EOF from bmp-tests during {active_op[0]}")
                    buf.extend(chunk)
                return bytes(buf)

            def decode_buf(data: bytes, bgra: bool = False, label: str = "decode"):
                active_op[0] = label
                op = 2 if bgra else 1
                proc.stdin.write(struct.pack("<II", op, len(data)) + data)
                proc.stdin.flush()
                err, w, h, bsz, leak = struct.unpack("<IIIII", read_exact(20))
                px = read_exact(bsz) if (err == 0 and bsz > 0) else b""
                return err, w, h, bsz, leak, px

            def probe_buf(data: bytes, label: str = "probe"):
                active_op[0] = label
                proc.stdin.write(struct.pack("<II", 3, len(data)) + data)
                proc.stdin.flush()
                return struct.unpack("<IIII", read_exact(16))

            def check_all_prefixes(data: bytes, label: str = "prefixes"):
                active_op[0] = label
                proc.stdin.write(struct.pack("<II", 4, len(data)) + data)
                proc.stdin.flush()
                return struct.unpack("<III", read_exact(12))

            def verify_accepted(sub: str, name: str, meta: dict):
                raw = (suite_dir / sub / name).read_bytes()
                err, w, h, bsz, leak, px = decode_buf(raw, bgra=False, label=f"decode:{sub}/{name}")
                self.assertEqual(leak, 0, f"{sub}/{name}: leak/zero invariant failed")
                self.assertEqual(err, 0, f"{sub}/{name}: expected IM_IMAGE_OK, got {err}")
                self.assertEqual((w, h, bsz), (meta["width"], meta["height"], meta["width"] * meta["height"] * 4))
                self.assertEqual(hashlib.sha256(px).hexdigest(), meta["rgba8_sha256"], f"{sub}/{name}: RGBA8 mismatch")

                # Verify BGRA8 swaps R and B while preserving G and A identically.
                eb, wb, hb, bb, lb, px_b = decode_buf(raw, bgra=True, label=f"decode_bgra:{sub}/{name}")
                self.assertEqual((eb, wb, hb, bb, lb), (0, w, h, bsz, 0))
                exp_bgra = bytearray(len(px))
                exp_bgra[0::4] = px[2::4]
                exp_bgra[1::4] = px[1::4]
                exp_bgra[2::4] = px[0::4]
                exp_bgra[3::4] = px[3::4]
                self.assertEqual(px_b, bytes(exp_bgra), f"{sub}/{name}: BGRA8 channel mismatch")

                bad_cnt, first_bad, _ = check_all_prefixes(raw, label=f"prefixes:{sub}/{name}")
                self.assertEqual(bad_cnt, 0, f"{sub}/{name}: {bad_cnt} bad prefixes (first={first_bad})")

            # 2a. Verify manifest covers EVERY .bmp file in bmpsuite's g/ directory, then decode all g/ and q/ files.
            disk_good = {p.name for p in (suite_dir / "g").glob("*.bmp")}
            self.assertEqual(set(manifest["good"].keys()), disk_good, "manifest good set drifted from bmpsuite g/")
            for name, meta in sorted(manifest["good"].items()):
                verify_accepted("g", name, meta)
            for name, meta in sorted(manifest["questionable"].items()):
                verify_accepted("q", name, meta)

            # 2b. All 20 b/ files (2 accepted density files + 18 exact-error refusals) + exhaustive prefixes.
            for name, meta in sorted(manifest["bad"].items()):
                if meta["expected_error"] == "IM_IMAGE_OK":
                    verify_accepted("b", name, meta)
                else:
                    raw = (suite_dir / "b" / name).read_bytes()
                    for bgra in (False, True):
                        err, w, h, bsz, leak, _ = decode_buf(raw, bgra=bgra, label=f"decode:b/{name}:bgra={bgra}")
                        self.assertEqual(leak, 0, f"b/{name}: leak/zero invariant failed")
                        want = err_enum[meta["expected_error"]]
                        self.assertEqual(err, want, f"b/{name}: expected {meta['expected_error']} ({want}), got {err}")
                    bad_cnt, first_bad, ok_pre = check_all_prefixes(raw, label=f"prefixes:b/{name}")
                    self.assertEqual((bad_cnt, ok_pre), (0, 0), f"b/{name}: bad={bad_cnt} ok_pre={ok_pre} first={first_bad}")

            # 2c. Unsupported JPEG/PNG BMPs: both probe and decode (RGBA8 & BGRA8) return IM_IMAGE_UNSUPPORTED (4).
            for name, meta in sorted(manifest["unsupported"].items()):
                raw = (suite_dir / "q" / name).read_bytes()
                pe, _, _, _ = probe_buf(raw, label=f"probe:q/{name}")
                for bgra in (False, True):
                    de, _, _, _, leak, _ = decode_buf(raw, bgra=bgra, label=f"decode:q/{name}:bgra={bgra}")
                    self.assertEqual((pe, de, leak), (4, 4, 0), f"q/{name}: expected UNSUPPORTED on probe & decode")
                bad_cnt, first_bad, ok_pre = check_all_prefixes(raw, label=f"prefixes:q/{name}")
                self.assertEqual((bad_cnt, ok_pre), (0, 0), f"q/{name}: bad={bad_cnt} ok_pre={ok_pre} first={first_bad}")

            # 2d. Exact 54-byte prefix of g/pal8.bmp: probe -> OK (127x64), decode -> TRUNCATED (3);
            #     54-byte prefix of b/badbitssize.bmp: probe -> INVALID (2), matching decode!
            pal8_54 = (suite_dir / "g" / "pal8.bmp").read_bytes()[:54]
            pe, pw, ph, pbsz = probe_buf(pal8_54, label="probe:pal8_54")
            self.assertEqual((pe, pw, ph, pbsz), (0, 127, 64, 127 * 64 * 4))
            de, _, _, _, leak, _ = decode_buf(pal8_54, label="decode:pal8_54")
            self.assertEqual((de, leak), (3, 0))
            badbs_54 = (suite_dir / "b" / "badbitssize.bmp").read_bytes()[:54]
            self.assertEqual(probe_buf(badbs_54, label="probe:badbitssize_54")[0], 2)

            # 2e. Synthetic edge cases: bfSize=0 inner truncation, trailing bytes beyond bfSize,
            #     RLE4 odd-byte padding (count 3 & 5), RLE8 draw bounds & final EOL+EOB,
            #     bitfield refusals + non-contiguous mask, and V5 embedded profile boundaries.
            def mk_v3(w, h, bpp, comp, payload, pal=b"", masks=b"", bf_size=None, img_size=0):
                bf_off = 54 + len(masks) + len(pal)
                total = bf_off + len(payload)
                bfs = total if bf_size is None else bf_size
                hdr = struct.pack(
                    "<2sIHHI IiiHHIIiiII",
                    b"BM", bfs, 0, 0, bf_off,
                    40, w, h, 1, bpp, comp, img_size, 0, 0, len(pal) // 4 if bpp <= 8 else 0, 0,
                )
                return hdr + masks + pal + payload

            pal2 = b"\x00\x00\xFF\x00" + b"\x00\xFF\x00\x00" + b"\xFF\x00\x00\x00"  # idx 0=R, 1=G, 2=B

            # Inner-parser truncation with bfSize=0: truncated masks, truncated palette, truncated scanline, missing EOB.
            bf_hdr = mk_v3(1, 1, 16, 3, b"\x00\x00\x00\x00", masks=struct.pack("<III", 0xF800, 0x07E0, 0x001F), bf_size=0)
            self.assertEqual(decode_buf(bf_hdr[:60], label="trunc:masks")[0], 3)
            self.assertEqual(decode_buf(mk_v3(1, 1, 8, 0, b"\x00\x00\x00\x00", pal=pal2, bf_size=0)[:58], label="trunc:pal")[0], 3)
            self.assertEqual(decode_buf(mk_v3(1, 1, 24, 0, b"\x01\x02\x03", bf_size=0), label="trunc:scanline")[0], 3)
            self.assertEqual(decode_buf(mk_v3(2, 1, 8, 1, b"\x02\x00", pal=pal2, bf_size=0), label="trunc:rle_no_eob")[0], 3)

            # Declared bfSize too small for uncompressed payload -> INVALID (2) in header check;
            # RLE8 with EOB placed past declared bfSize must NOT read trailing bytes -> TRUNCATED (3).
            trail = mk_v3(1, 1, 24, 0, b"\x56\x34\x12\x00", bf_size=54)
            self.assertEqual(decode_buf(trail, label="bfsize:uncomp_too_small")[0], 2)
            rle_trail = mk_v3(2, 1, 8, 1, b"\x02\x00\x00\x01", pal=pal2, bf_size=54 + len(pal2) + 2)
            self.assertEqual(decode_buf(rle_trail, label="bfsize:rle_bound")[0], 3)

            # RLE4 absolute runs: count 3 (2 packed bytes, 0 pad) + count 5 (3 packed bytes, 1 pad) + encoded run 1 (idx 2=B)!
            # Width 9, height 1: 3 pixels (0,1,2) + 5 pixels (0,1,2,0,1) + 1 pixel (2) = 9 pixels.
            rle4_data = (
                b"\x00\x03\x01\x20"         # abs 3: idx 0,1,2 (2 packed bytes, 0 pad)
                b"\x00\x05\x01\x20\x10\x00" # abs 5: idx 0,1,2,0,1 (3 packed bytes + 1 pad byte!)
                b"\x01\x20"                 # run 1: idx 2 (Blue!)
                b"\x00\x01"                 # EOB
            )
            e, w, h, _, leak, px = decode_buf(mk_v3(9, 1, 4, 2, rle4_data, pal=pal2), label="rle4:abs3_abs5_pad")
            self.assertEqual((e, w, h, leak), (0, 9, 1, 0))
            self.assertEqual(px[8 * 4 : 9 * 4], b"\x00\x00\xFF\xFF")  # 9th pixel is Blue -> pad byte was consumed!

            # RLE8 exact-fit row + final EOL + EOB -> OK; draw at x==width -> INVALID; run crossing end -> INVALID; bad delta -> INVALID.
            self.assertEqual(decode_buf(mk_v3(2, 1, 8, 1, b"\x02\x00\x00\x00\x00\x01", pal=pal2), label="rle8:eol_eob")[0], 0)
            self.assertEqual(decode_buf(mk_v3(2, 1, 8, 1, b"\x02\x00\x01\x01\x00\x01", pal=pal2), label="rle8:x_eq_w")[0], 2)
            self.assertEqual(decode_buf(mk_v3(2, 1, 8, 1, b"\x01\x00\x02\x01\x00\x01", pal=pal2), label="rle8:cross_end")[0], 2)
            self.assertEqual(decode_buf(mk_v3(2, 1, 8, 1, b"\x00\x02\x00\x01\x00\x01", pal=pal2), label="rle8:bad_delta")[0], 2)

            # Bitfields: overlapping masks -> INVALID; bits outside 16-bit word -> INVALID; 52B header + comp 6 -> INVALID.
            self.assertEqual(decode_buf(mk_v3(1, 1, 16, 3, b"\x00\x00\x00\x00", masks=struct.pack("<III", 0xFF00, 0x0FF0, 0x000F)))[0], 2)
            self.assertEqual(decode_buf(mk_v3(1, 1, 16, 3, b"\x00\x00\x00\x00", masks=struct.pack("<III", 0x10000, 0x07E0, 0x001F)))[0], 2)
            hdr52 = struct.pack("<2sIHHI IiiHHIIiiII III", b"BM", 70, 0, 0, 66, 52, 1, 1, 1, 32, 6, 4, 0, 0, 0, 0, 0xFF0000, 0xFF00, 0xFF) + b"\x00" * 4
            self.assertEqual(decode_buf(hdr52, label="bf:h52_comp6")[0], 2)

            # Hand-calculated non-contiguous bitfield mask: R=0x000F000F (8 bits), G=0x0000FF00 (8 bits), B=0xFF000000 (8 bits).
            # Word 0x56_0A_34_0B -> R bits = (0xA << 4) | 0xB = 0xAB, G = 0x34, B = 0x56, A = 0xFF!
            nc_bmp = mk_v3(1, 1, 32, 3, struct.pack("<I", 0x560A340B), masks=struct.pack("<III", 0x000F000F, 0x0000FF00, 0xFF000000))
            e, w, h, _, leak, px = decode_buf(nc_bmp, label="bf:noncontig")
            self.assertEqual((e, w, h, leak, px), (0, 1, 1, 0, b"\xAB\x34\x56\xFF"))

            # V5 embedded profile starting at payload_end (OK) vs overlapping payload_end - 1 (INVALID).
            def mk_v5_profile(prof_offset_from_dib):
                bf_off = 14 + 124
                pix = b"\x56\x34\x12\x00"  # 1x1 24-bpp
                prof = b"PROF"
                total = bf_off + len(pix) + len(prof)
                fh = struct.pack("<2sIHHI", b"BM", total, 0, 0, bf_off)
                dib = bytearray(124)
                struct.pack_into("<IiiHHIIiiII", dib, 0, 124, 1, 1, 1, 24, 0, 4, 0, 0, 0, 0)
                struct.pack_into("<I", dib, 56, 0x4D424544)  # bV5CSType = PROFILE_EMBEDDED ('MBED')
                struct.pack_into("<II", dib, 112, prof_offset_from_dib, 4)  # bV5ProfileData, bV5ProfileSize
                return fh + bytes(dib) + pix + prof

            self.assertEqual(decode_buf(mk_v5_profile(124 + 4), label="v5:prof_exact")[0], 0)
            self.assertEqual(decode_buf(mk_v5_profile(124 + 3), label="v5:prof_overlap")[0], 2)

            # V5 24-bpp with truecolor optimization palette (bV5ClrUsed=4 -> 16 bytes at [138, 154)):
            # embedded profile overlapping palette (at 124+12=136 from DIB -> byte 150) -> INVALID (2),
            # adjacent after palette (at 124+16=140 from DIB -> byte 154, before pixels at 158) -> OK (0).
            def mk_v5_tc_pal(prof_off_from_dib):
                pal_b = b"\x00" * 16
                prof = b"PROF"
                pix = b"\x56\x34\x12\x00"
                bf_off = 14 + 124 + len(pal_b) + len(prof)
                total = bf_off + len(pix)
                fh = struct.pack("<2sIHHI", b"BM", total, 0, 0, bf_off)
                dib = bytearray(124)
                struct.pack_into("<IiiHHIIiiII", dib, 0, 124, 1, 1, 1, 24, 0, 4, 0, 0, 4, 0)
                struct.pack_into("<I", dib, 56, 0x4D424544)
                struct.pack_into("<II", dib, 112, prof_off_from_dib, 4)
                return fh + bytes(dib) + pal_b + prof + pix

            self.assertEqual(decode_buf(mk_v5_tc_pal(124 + 12), label="v5:tc_pal_overlap")[0], 2)
            self.assertEqual(decode_buf(mk_v5_tc_pal(124 + 16), label="v5:tc_pal_adjacent")[0], 0)

            # 32-bpp V5 with standard masks populated and pixel 0x00123456:
            # under BI_RGB (comp=0) -> opaque alpha 0xFF; under BI_BITFIELDS (comp=3) -> alpha 0x00.
            def mk_v5_32(comp):
                bf_off = 14 + 124
                pix = struct.pack("<I", 0x00123456)
                fh = struct.pack("<2sIHHI", b"BM", bf_off + 4, 0, 0, bf_off)
                dib = bytearray(124)
                struct.pack_into("<IiiHHIIiiII", dib, 0, 124, 1, 1, 1, 32, comp, 4, 0, 0, 0, 0)
                struct.pack_into("<IIII", dib, 40, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
                return fh + bytes(dib) + pix

            e0, _, _, _, l0, px0 = decode_buf(mk_v5_32(0), label="v5:32_birgb")
            e3, _, _, _, l3, px3 = decode_buf(mk_v5_32(3), label="v5:32_bibf")
            self.assertEqual((e0, l0, px0), (0, 0, b"\x12\x34\x56\xFF"))
            self.assertEqual((e3, l3, px3), (0, 0, b"\x12\x34\x56\x00"))
        except Exception:
            killed = True
            reap_proc()
            raise
        finally:
            watchdog.cancel()
            if proc.stdin:
                proc.stdin.close()
            if proc.stdout:
                proc.stdout.close()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                killed = True
                reap_proc()
                proc.wait(timeout=5)
                raise
            err_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if proc.stderr:
                proc.stderr.close()
            if not killed:
                self.assertEqual(proc.returncode, 0, err_text)


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class GifDecoder(unittest.TestCase):
    def test_gif_decoder_corpus_animation_limits_and_all_prefixes(self):
        import hashlib
        import json
        import os
        import signal
        import struct
        import threading

        exe = BUILD / "test" / "gif-tests.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 1. Unit tests (max 65535x65535 header 0 allocs, independent limits, 13B probe, NULL limits, OOM, BAD_ARG).
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("gif_tests: ALL PASSED", res.stdout)

        # 2. Load pinned corpus manifest and verify completeness + SHA-256 of every file on disk.
        corpus_dir = ROOT / "tests" / "data" / "gif_corpus"
        manifest = json.loads((ROOT / "tests" / "data" / "gif_ref.json").read_text(encoding="utf-8"))
        disk_files = {p.name for p in corpus_dir.glob("*.gif")}
        self.assertEqual(set(manifest["valid"].keys()) | set(manifest["invalid"].keys()), disk_files)

        err_enum = {
            "IM_IMAGE_OK": 0,
            "IM_IMAGE_BAD_ARG": 1,
            "IM_IMAGE_INVALID": 2,
            "IM_IMAGE_TRUNCATED": 3,
            "IM_IMAGE_UNSUPPORTED": 4,
            "IM_IMAGE_TOO_LARGE": 5,
            "IM_IMAGE_NO_MEMORY": 6,
        }

        proc = private_desktop.popen(
            [str(exe), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        killed = False
        timed_out = False
        active_op = ["startup"]

        def reap_proc():
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    stdin=subprocess.DEVNULL,
                )
            else:
                try:
                    os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
                except OSError:
                    proc.kill()

        def on_deadline():
            nonlocal timed_out, killed
            timed_out = True
            killed = True
            reap_proc()

        watchdog = threading.Timer(120.0, on_deadline)
        watchdog.daemon = True
        watchdog.start()
        try:
            def read_exact(n: int) -> bytes:
                buf = bytearray()
                while len(buf) < n:
                    chunk = proc.stdout.read(n - len(buf))
                    if not chunk:
                        if timed_out:
                            raise TimeoutError(f"gif-tests timed out during {active_op[0]}")
                        raise RuntimeError(f"EOF from gif-tests during {active_op[0]}")
                    buf.extend(chunk)
                return bytes(buf)

            def decode_single(data: bytes, bgra: bool = False, max_bytes: int = 0, label: str = "single"):
                active_op[0] = label
                op = 2 if bgra else 1
                proc.stdin.write(struct.pack("<IIII", op, len(data), 0, max_bytes) + data)
                proc.stdin.flush()
                err, w, h, stride, bsz, leak = struct.unpack("<IIIIII", read_exact(24))
                px = read_exact(bsz) if (err == 0 and bsz > 0) else b""
                return err, w, h, stride, bsz, leak, px

            def decode_anim(data: bytes, bgra: bool = False, max_frames: int = 0, max_bytes: int = 0, label: str = "anim"):
                active_op[0] = label
                op = 4 if bgra else 3
                proc.stdin.write(struct.pack("<IIII", op, len(data), max_frames, max_bytes) + data)
                proc.stdin.flush()
                err, w, h, fcnt, has_loop, loop_cnt, leak = struct.unpack("<IIIIIII", read_exact(28))
                frames = []
                if err == 0:
                    for _ in range(fcnt):
                        delay_ms, disp, user_in, left, top, fw, fh, iw, ih, ifmt, stride, bsz = struct.unpack("<IIIIIIIIIIII", read_exact(48))
                        px = read_exact(bsz) if bsz > 0 else b""
                        frames.append((delay_ms, disp, bool(user_in), left, top, fw, fh, iw, ih, ifmt, stride, bsz, px))
                    (post_free,) = struct.unpack("<I", read_exact(4))
                    leak |= post_free
                return err, w, h, fcnt, bool(has_loop), loop_cnt, leak, frames

            def check_prefixes(data: bytes, allowed_ok_plen: int = 0xFFFFFFFF, label: str = "prefixes"):
                active_op[0] = label
                proc.stdin.write(struct.pack("<IIII", 6, len(data), allowed_ok_plen, 0) + data)
                proc.stdin.flush()
                return struct.unpack("<II", read_exact(8))

            def swap_rb(rgba: bytes) -> bytes:
                out = bytearray(len(rgba))
                out[0::4] = rgba[2::4]
                out[1::4] = rgba[1::4]
                out[2::4] = rgba[0::4]
                out[3::4] = rgba[3::4]
                return bytes(out)

            # 2a. Valid corpus files: verify single-frame & full animation in BOTH RGBA8 and BGRA8 + all prefixes.
            for name, meta in sorted(manifest["valid"].items()):
                raw = (corpus_dir / name).read_bytes()
                self.assertEqual(hashlib.sha256(raw).hexdigest(), meta["file_sha256"], f"{name}: file SHA mismatch")
                f0 = meta["frames"][0]

                # Single-frame decode (RGBA8 & BGRA8)
                e, w, h, st, bsz, leak, px_r = decode_single(raw, bgra=False, label=f"single_r:{name}")
                self.assertEqual((e, w, h, st, bsz, leak), (0, f0["width"], f0["height"], f0["width"] * 4, f0["width"] * f0["height"] * 4, 0), name)
                self.assertEqual(hashlib.sha256(px_r).hexdigest(), f0["rgba8_sha256"], f"{name}: single RGBA8 mismatch")

                eb, wb, hb, stb, bszb, lb, px_b = decode_single(raw, bgra=True, label=f"single_b:{name}")
                self.assertEqual((eb, wb, hb, stb, bszb, lb), (0, w, h, st, bsz, 0), name)
                self.assertEqual(px_b, swap_rb(px_r), f"{name}: single BGRA8 mismatch")

                # Full animation decode (RGBA8 & BGRA8)
                ea, wa, ha, fcnt, has_loop, loop_cnt, la, frames_r = decode_anim(raw, bgra=False, label=f"anim_r:{name}")
                self.assertEqual((ea, wa, ha, fcnt, has_loop, loop_cnt, la), (0, f0["width"], f0["height"], len(meta["frames"]), meta["has_loop_count"], meta["loop_count"], 0), name)
                eab, wab, hab, fcntb, hlb, lcb, lab, frames_b = decode_anim(raw, bgra=True, label=f"anim_b:{name}")
                self.assertEqual((eab, wab, hab, fcntb, hlb, lcb, lab), (0, wa, ha, fcnt, has_loop, loop_cnt, 0), name)

                for idx, (exp_f, got_r, got_b) in enumerate(zip(meta["frames"], frames_r, frames_b)):
                    delay_ms, disp, user_in, left, top, fw, fh, iw, ih, ifmt_r, stride, bsz_f, fpx_r = got_r
                    self.assertEqual(
                        (delay_ms, disp, user_in, left, top, fw, fh, iw, ih, ifmt_r, stride, bsz_f),
                        (exp_f["delay_ms"], exp_f["disposal"], exp_f["user_input"], exp_f["left"], exp_f["top"],
                         exp_f["frame_width"], exp_f["frame_height"], exp_f["width"], exp_f["height"], 1,
                         exp_f["width"] * 4, exp_f["width"] * exp_f["height"] * 4),
                        f"{name} frame {idx}: metadata/image-fields mismatch",
                    )
                    self.assertEqual(hashlib.sha256(fpx_r).hexdigest(), exp_f["rgba8_sha256"], f"{name} frame {idx}: RGBA8 mismatch")
                    self.assertEqual(
                        got_b[:12],
                        (exp_f["delay_ms"], exp_f["disposal"], exp_f["user_input"], exp_f["left"], exp_f["top"],
                         exp_f["frame_width"], exp_f["frame_height"], exp_f["width"], exp_f["height"], 0,
                         exp_f["width"] * 4, exp_f["width"] * exp_f["height"] * 4),
                        f"{name} frame {idx}: BGRA8 metadata/image-fields mismatch",
                    )
                    self.assertEqual(got_b[12], swap_rb(fpx_r), f"{name} frame {idx}: BGRA8 mismatch")

                bad_cnt, first_bad = check_prefixes(raw, label=f"prefixes:{name}")
                self.assertEqual(bad_cnt, 0, f"{name}: {bad_cnt} bad prefixes (first={first_bad})")

            # 2b. Invalid corpus files: exact error in single & anim (RGBA8 & BGRA8) + exhaustive prefixes.
            for name, meta in sorted(manifest["invalid"].items()):
                raw = (corpus_dir / name).read_bytes()
                self.assertEqual(hashlib.sha256(raw).hexdigest(), meta["file_sha256"], f"{name}: file SHA mismatch")
                want = err_enum[meta["expected_error"]]
                for bgra in (False, True):
                    e1, _, _, _, _, l1, _ = decode_single(raw, bgra=bgra, label=f"inv_s:{name}:{bgra}")
                    e2, _, _, _, _, _, l2, _ = decode_anim(raw, bgra=bgra, label=f"inv_a:{name}:{bgra}")
                    self.assertEqual((e1, l1), (want, 0), f"{name}: single expected {meta['expected_error']} ({want}), got {e1}")
                    self.assertEqual((e2, l2), (want, 0), f"{name}: anim expected {meta['expected_error']} ({want}), got {e2}")

                allowed_ok = meta.get("allowed_ok_prefix_len", 0xFFFFFFFF)
                bad_cnt, first_bad = check_prefixes(raw, allowed_ok_plen=allowed_ok, label=f"prefixes:{name}")
                self.assertEqual(bad_cnt, 0, f"{name}: {bad_cnt} bad prefixes (first={first_bad})")
                if allowed_ok != 0xFFFFFFFF:
                    ref_meta = manifest["valid"][meta["prefix_ref_name"]]
                    ep, _, _, _, _, lp, pxp = decode_single(raw[:allowed_ok], bgra=False, label=f"ok_pre:{name}")
                    self.assertEqual((ep, lp, hashlib.sha256(pxp).hexdigest()), (0, 0, ref_meta["frames"][0]["rgba8_sha256"]))

            # 2c. Animation frame cap (default 1024 OK vs 1025 TOO_LARGE) and cumulative byte budget!
            one_frame_block = struct.pack("<BHHHHB", 0x2C, 0, 0, 1, 1, 0) + bytes([2, 2, 0x44, 0x01, 0])
            hdr_1x1 = b"GIF89a" + struct.pack("<HHBBB", 1, 1, 0x80, 0, 0) + b"\x12\x34\x56\x00\x00\x00"
            gif_1024 = hdr_1x1 + (one_frame_block * 1024) + b"\x3B"
            gif_1025 = hdr_1x1 + (one_frame_block * 1025) + b"\x3B"

            ea, _, _, fcnt, _, _, la, _ = decode_anim(gif_1024, max_frames=0, label="anim:1024_ok")
            self.assertEqual((ea, fcnt, la), (0, 1024, 0))
            ea2, _, _, _, _, _, la2, _ = decode_anim(gif_1025, max_frames=0, label="anim:1025_too_large")
            self.assertEqual((ea2, la2), (5, 0))  # IM_IMAGE_TOO_LARGE (5) with 0 leaks!
            # Single-frame decode of 1025-frame GIF succeeds (validates all frames without retaining them).
            es, _, _, _, _, ls, pxs = decode_single(gif_1025, label="single:1025_ok")
            self.assertEqual((es, ls, pxs), (0, 0, b"\x12\x34\x56\xFF"))

            # Cumulative byte budget & explicit nonzero max_frames cap (asserting cleanup leak==0 on every refusal):
            gif_3 = hdr_1x1 + (one_frame_block * 3) + b"\x3B"
            e_mf3, _, _, fc3, _, _, l_mf3, _ = decode_anim(gif_3, max_frames=3, label="anim:max_frames_exact_3")
            self.assertEqual((e_mf3, fc3, l_mf3), (0, 3, 0))
            e_mf2, _, _, _, _, _, l_mf2, _ = decode_anim(gif_3, max_frames=2, label="anim:max_frames_over_2")
            self.assertEqual((e_mf2, l_mf2), (5, 0))

            e_be, _, _, _, _, _, l_be, _ = decode_anim(gif_3, max_bytes=12, label="anim:bytes_exact")
            self.assertEqual((e_be, l_be), (0, 0))
            e_bo, _, _, _, _, _, l_bo, _ = decode_anim(gif_3, max_bytes=11, label="anim:bytes_over")
            self.assertEqual((e_bo, l_bo), (5, 0))

            # Non-NULL limits with max_bytes=0 (0xFFFFFFFF sentinel -> resolves to 16 MiB default):
            # 1024x1024 canvas = 4 MiB per frame. 4 frames = 16 MiB (exact OK), 5 frames = 20 MiB (> 16 MiB -> TOO_LARGE, 0 leaks)!
            hdr_big = b"GIF89a" + struct.pack("<HHBBB", 1024, 1024, 0x80, 0, 0) + b"\x12\x34\x56\x00\x00\x00"
            gif_big4 = hdr_big + (one_frame_block * 4) + b"\x3B"
            gif_big5 = hdr_big + (one_frame_block * 5) + b"\x3B"
            e_b4, _, _, fc4, _, _, l_b4, _ = decode_anim(gif_big4, max_bytes=0xFFFFFFFF, label="anim:16mib_exact")
            self.assertEqual((e_b4, fc4, l_b4), (0, 4, 0))
            e_b5, _, _, _, _, _, l_b5, _ = decode_anim(gif_big5, max_bytes=0xFFFFFFFF, label="anim:16mib_over")
            self.assertEqual((e_b5, l_b5), (5, 0))
        except Exception:
            killed = True
            reap_proc()
            raise
        finally:
            watchdog.cancel()
            if proc.stdin:
                proc.stdin.close()
            if proc.stdout:
                proc.stdout.close()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                killed = True
                reap_proc()
                proc.wait(timeout=5)
                raise
            err_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if proc.stderr:
                proc.stderr.close()
            if not killed:
                self.assertEqual(proc.returncode, 0, err_text)


@unittest.skipUnless(os.name == "nt" or "microsoft" in platform.release().lower(), "needs Windows, directly or through WSL")
class DeflatePart(unittest.TestCase):
    @staticmethod
    def _build_zip_from_raw_deflate(entries: list[tuple[str, bytes, bytes]]) -> bytes:
        import struct
        import zlib

        local_parts = []
        central_parts = []
        offset = 0
        for name, raw, raw_deflate in entries:
            name_b = name.encode("utf-8")
            crc = zlib.crc32(raw) & 0xFFFFFFFF
            lfh = struct.pack(
                "<IHHHHHIIIHH",
                0x04034B50, 20, 0, 8, 0, 0, crc, len(raw_deflate), len(raw), len(name_b), 0,
            )
            local_parts.append(lfh + name_b + raw_deflate)
            cdh = struct.pack(
                "<IHHHHHHIIIHHHHHII",
                0x02014B50, 20, 20, 0, 8, 0, 0, crc, len(raw_deflate), len(raw),
                len(name_b), 0, 0, 0, 0, 0, offset,
            )
            central_parts.append(cdh + name_b)
            offset += len(lfh) + len(name_b) + len(raw_deflate)
        cd = b"".join(central_parts)
        eocd = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(entries), len(entries), len(cd), offset, 0)
        return b"".join(local_parts) + cd + eocd

    def test_deflate_efforts_streaming_corpus_and_10gb(self):
        import hashlib
        import io
        import json
        import os
        import random
        import signal
        import struct
        import threading
        import zipfile
        import zlib

        exe = BUILD / "test" / "deflate-tests.exe"
        self.assertTrue(exe.exists(), f"missing {exe}; run tools/build.py first")

        # 0. Verify every function in parts/deflate/deflate.c keeps stack frame <= 1024 bytes
        #    (combined with _Static_assert(sizeof(im_deflate) + sizeof(im_inflate) < 1,000,000), total peak < 1 MB).
        with tempfile.TemporaryDirectory() as tmp:
            obj = Path(tmp) / "deflate.o"
            fres = subprocess.run(
                [
                    str(LLVM / f"clang{EXE}"),
                    *OS_CFLAGS,
                    "-Wframe-larger-than=1024",
                    f"-I{ROOT / 'parts' / 'deflate'}",
                    f"-I{ROOT / 'parts' / 'checksum'}",
                    "-c",
                    str(ROOT / "parts" / "deflate" / "deflate.c"),
                    "-o",
                    str(obj),
                ],
                capture_output=True,
                text=True,
                stdin=subprocess.DEVNULL,
                timeout=60,
            )
            self.assertEqual(fres.returncode, 0, fres.stdout + fres.stderr)

        # 1. Self-contained C unit tests (API contracts, window slides, stored fallback, EOF boundaries).
        res = private_desktop.run([str(exe)], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("deflate_tests: ALL PASSED", res.stdout)

        # 2. 10 GiB streaming proof under 1 MB fixed memory.
        res10 = private_desktop.run([str(exe), "--stream10g"], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=300)
        self.assertEqual(res10.returncode, 0, res10.stdout + res10.stderr)
        self.assertIn("deflate_tests 10GB: ALL PASSED", res10.stdout)

        # 3. Batch tests: 1,000 random inputs (zlib + gzip + raw/zipfile), streaming cut parity, and pinned corpus <= 3%.
        proc = private_desktop.popen(
            [str(exe), "--batch"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        killed = False
        timed_out = False
        active_op = ["startup"]

        def reap_proc():
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    stdin=subprocess.DEVNULL,
                )
            else:
                try:
                    os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
                except ProcessLookupError:
                    pass
                except OSError:
                    proc.kill()

        def on_deadline():
            nonlocal timed_out, killed
            timed_out = True
            killed = True
            reap_proc()

        watchdog = threading.Timer(120.0, on_deadline)
        watchdog.daemon = True
        watchdog.start()
        try:
            def read_exact(n: int) -> bytes:
                buf = bytearray()
                while len(buf) < n:
                    chunk = proc.stdout.read(n - len(buf))
                    if not chunk:
                        if timed_out:
                            raise TimeoutError(f"deflate-tests timed out during {active_op[0]}")
                        raise RuntimeError(f"EOF from deflate-tests during {active_op[0]}")
                    buf.extend(chunk)
                return bytes(buf)

            def compress_req(op: int, fmt: int, eff: int, data: bytes, in_chunk: int = 0, out_chunk: int = 0, sep_eof: bool = False, vary: bool = False, label: str = ""):
                active_op[0] = label
                flags = (1 if sep_eof else 0) | (2 if vary else 0)
                proc.stdin.write(struct.pack("<BBBBIII", op, fmt, eff, flags, in_chunk, out_chunk, len(data)) + data)
                proc.stdin.flush()
                rc, out_len = struct.unpack("<II", read_exact(8))
                out = read_exact(out_len) if out_len > 0 else b""
                return rc, out

            def verify_strict(fmt: int, eff: int, raw: bytes, comp: bytes, label: str):
                wbits = (-15, 15, 31)[fmt]
                if fmt == 1:
                    self.assertGreaterEqual(len(comp), 6, f"{label}: zlib too short")
                    self.assertEqual(comp[0], 0x78, f"{label}: zlib CMF")
                    self.assertEqual((comp[0] * 256 + comp[1]) % 31, 0, f"{label}: zlib FCHECK")
                    self.assertEqual(comp[1] & 0x20, 0, f"{label}: zlib FDICT must be 0")
                    want_fl = (0, 2, 3)[eff]
                    self.assertEqual(comp[1] >> 6, want_fl, f"{label}: zlib FLEVEL")
                elif fmt == 2:
                    want_xfl = (4, 0, 2)[eff]
                    want_hdr = bytes([0x1F, 0x8B, 0x08, 0x00, 0, 0, 0, 0, want_xfl, 0xFF])
                    self.assertEqual(comp[:10], want_hdr, f"{label}: gzip deterministic header")
                dec = zlib.decompressobj(wbits)
                got = dec.decompress(comp) + dec.flush()
                self.assertEqual(got, raw, f"{label}: payload mismatch")
                self.assertTrue(dec.eof, f"{label}: decompressobj did not reach EOF")
                self.assertEqual(dec.unused_data, b"", f"{label}: surplus trailing bytes")
                self.assertEqual(dec.unconsumed_tail, b"", f"{label}: unconsumed tail")

            # 3a. 1,000 random inputs across all 3 efforts and 3 formats, verified in zlib and zipfile.
            rng = random.Random(20261125)
            zip_entries = []
            for idx in range(1000):
                kind = idx % 5
                if idx == 0:
                    raw = b""
                elif idx == 1:
                    raw = b"A"
                elif idx == 2:
                    raw = b"AB"
                elif kind == 0:
                    ln = rng.randint(3, 4096)
                    raw = rng.randbytes(ln)
                elif kind == 1:
                    # Repetitive text-like pattern
                    alphabet = b"etaoinshrdlucmfwypvbgkqjxz \n"
                    ln = rng.randint(16, 8192)
                    pat = bytes(rng.choice(alphabet) for _ in range(rng.randint(8, 64)))
                    raw = (pat * ((ln // len(pat)) + 2))[:ln]
                elif kind == 2:
                    # Mixed runs and random bytes
                    parts = []
                    for _ in range(rng.randint(2, 12)):
                        if rng.random() < 0.5:
                            parts.append(bytes([rng.randrange(256)]) * rng.randint(4, 300))
                        else:
                            parts.append(rng.randbytes(rng.randint(1, 200)))
                    raw = b"".join(parts)
                elif kind == 3:
                    # Small alphabet structured data
                    ln = rng.randint(32, 4096)
                    raw = bytes(rng.randrange(8) for _ in range(ln))
                else:
                    # Back-reference friendly chunks with mutations
                    base = rng.randbytes(rng.randint(16, 256))
                    out_b = bytearray()
                    for _ in range(rng.randint(3, 25)):
                        chunk = bytearray(base)
                        if chunk:
                            chunk[rng.randrange(len(chunk))] ^= 0x55
                        out_b.extend(chunk)
                    raw = bytes(out_b)

                eff = idx % 3
                # Every single one of the 1,000 inputs is verified in raw DEFLATE (zlib -15 + zipfile)
                # AND in a wrapped format (zlib 15 or gzip 31).
                rc_raw, comp_raw = compress_req(0, 0, eff, raw, label=f"rand:{idx}:raw:e{eff}")
                self.assertEqual(rc_raw, 0, f"rand:{idx} raw failed with rc={rc_raw}")
                verify_strict(0, eff, raw, comp_raw, f"rand:{idx}:raw")
                zip_entries.append((f"e{idx:04d}.bin", raw, comp_raw))

                wfmt = 1 if (idx % 2 == 0) else 2
                rc_w, comp_w = compress_req(0, wfmt, eff, raw, label=f"rand:{idx}:f{wfmt}:e{eff}")
                self.assertEqual(rc_w, 0, f"rand:{idx} fmt={wfmt} failed with rc={rc_w}")
                verify_strict(wfmt, eff, raw, comp_w, f"rand:{idx}:f{wfmt}")

            # Verify ALL 1,000 raw-deflated random inputs inside Python's zipfile.ZipFile!
            self.assertEqual(len(zip_entries), 1000)
            zbytes = self._build_zip_from_raw_deflate(zip_entries)
            with zipfile.ZipFile(io.BytesIO(zbytes), "r") as zf:
                self.assertIsNone(zf.testzip())
                for name, raw, _ in zip_entries:
                    self.assertEqual(zf.read(name), raw, f"zipfile mismatch for {name}")

            # 3b. Arbitrary input/output streaming cuts (both fixed and varying per-call sizes, both EOF schedules)
            #     give exact byte-identical output.
            for idx in range(60):
                eff = idx % 3
                fmt = (idx // 3) % 3
                ln = rng.choice([0, 1, 2, 17, 261, 262, 263, 4096, 32000, 32768, 40000])
                if idx % 2 == 0:
                    pat = b"streaming-cut-determinism-0123456789-" + bytes([idx & 0xFF])
                    raw = (pat * ((ln // len(pat)) + 2))[:ln]
                else:
                    raw = rng.randbytes(ln)
                rc0, one_shot = compress_req(0, fmt, eff, raw, label=f"cut_ref:{idx}")
                self.assertEqual(rc0, 0)
                in_c = rng.choice([1, 2, 3, 7, 64, 257, 1024, 4099])
                out_c = rng.choice([1, 2, 5, 19, 256, 4096])
                for sep_eof in (False, True):
                    rc1, streamed = compress_req(1, fmt, eff, raw, in_chunk=in_c, out_chunk=out_c, sep_eof=sep_eof, vary=(idx % 2 == 1), label=f"cut_st:{idx}:{sep_eof}")
                    self.assertEqual(rc1, 0, f"stream cut {idx} sep={sep_eof} failed")
                    self.assertEqual(streamed, one_shot, f"stream cut {idx} (in={in_c}, out={out_c}, sep={sep_eof}) differed from one-shot")

            # 3c. Pinned corpus size benchmark: within 3% of both pinned and live zlib levels 1, 6, and 9 independently.
            corpus_dir = ROOT / "tests" / "data" / "deflate_corpus"
            manifest = json.loads((ROOT / "tests" / "data" / "deflate_ref.json").read_text(encoding="utf-8"))
            disk_files = {p.name for p in corpus_dir.iterdir() if p.is_file()}
            self.assertEqual(set(manifest["files"].keys()), disk_files, "deflate corpus drifted from manifest")

            corpus_bytes = {}
            for name, meta in sorted(manifest["files"].items()):
                raw = (corpus_dir / name).read_bytes()
                self.assertEqual(len(raw), meta["size"], f"{name}: size mismatch")
                self.assertEqual(hashlib.sha256(raw).hexdigest(), meta["sha256"], f"{name}: sha256 mismatch")
                corpus_bytes[name] = raw

            total_raw = sum(len(b) for b in corpus_bytes.values())
            for eff, zlvl in ((0, 1), (1, 6), (2, 9)):
                sdk_sum = 0
                ref_sum = 0
                pinned_sum = 0
                for name, raw in sorted(corpus_bytes.items()):
                    rc, comp = compress_req(0, 1, eff, raw, label=f"corpus:{name}:e{eff}")
                    self.assertEqual(rc, 0, f"corpus {name} eff={eff} failed")
                    verify_strict(1, eff, raw, comp, f"corpus:{name}:e{eff}")
                    ref = zlib.compress(raw, zlvl)
                    sdk_sum += len(comp)
                    ref_sum += len(ref)
                    pinned_sum += manifest["files"][name][f"zlib_l{zlvl}"]
                self.assertLess(sdk_sum * 100, total_raw * 40, f"effort {eff} did not genuinely compress corpus")
                self.assertLessEqual(
                    sdk_sum * 100,
                    ref_sum * 103,
                    f"effort {eff} (live zlib L{zlvl}): sdk={sdk_sum} > 1.03 * ref={ref_sum} ({sdk_sum / ref_sum:.4f}x)",
                )
                self.assertLessEqual(
                    sdk_sum * 100,
                    pinned_sum * 103,
                    f"effort {eff} (pinned zlib L{zlvl}): sdk={sdk_sum} > 1.03 * pinned={pinned_sum} ({sdk_sum / pinned_sum:.4f}x)",
                )
        except Exception:
            killed = True
            reap_proc()
            raise
        finally:
            watchdog.cancel()
            if proc.stdin:
                proc.stdin.close()
            if proc.stdout:
                proc.stdout.close()
            try:
                proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                killed = True
                reap_proc()
                proc.wait(timeout=5)
                raise
            err_text = proc.stderr.read().decode("utf-8", "replace") if proc.stderr else ""
            if proc.stderr:
                proc.stderr.close()
            if not killed:
                self.assertEqual(proc.returncode, 0, err_text)


class CxxLibc(unittest.TestCase):
    """C library pieces for the C++ runtime (D09 T01 §3): needs.txt, alloc, string, math, errno."""

    @staticmethod
    def _can_run_win_exe():
        return os.name == "nt" or "microsoft" in platform.release().lower()

    @staticmethod
    def _compile_and_run_c(sources, extra_flags=(), timeout=120):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            can_win = CxxLibc._can_run_win_exe()
            if can_win:
                cc = LLVM / f"x86_64-w64-mingw32-clang{EXE}"
                exe = tmp / "runner.exe"
                cmd = [str(cc), "-std=c23", "-O2", "-fno-builtin", "-Wall", "-Wextra", "-Werror",
                       f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx/libc'}",
                       *extra_flags, *(str(s) for s in sources), "-lm", "-o", str(exe)]
            else:
                cc = shutil.which("clang") or shutil.which("cc") or "cc"
                exe = tmp / "runner"
                cmd = [cc, "-std=gnu23", "-O2", "-fno-builtin", "-Wall", "-Wextra", "-Werror",
                       f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx/libc'}",
                       *extra_flags, *(str(s) for s in sources), "-lm", "-o", str(exe)]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            if comp.returncode != 0:
                return comp.returncode, comp.stdout, f"COMPILE FAILED:\n{comp.stderr}"
            run = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=timeout)
            return run.returncode, run.stdout, run.stderr

    def test_cxx_needs_inventory_and_planted_undef_refusal(self):
        ok = subprocess.run([sys.executable, str(ROOT / "tools/check_parts.py")],
                            capture_output=True, text=True, timeout=900)
        self.assertEqual(ok.returncode, 0, ok.stderr + ok.stdout)

        # Verify build/cxx-libc-cache/.stamp.json hashes include/impossible/base.h and invalidates when header bytes change.
        import check_parts as check_parts_mod
        with tempfile.TemporaryDirectory() as td:
            scratch = Path(td)
            shutil.copytree(ROOT / "parts/cxx", scratch / "parts/cxx")
            shutil.copytree(ROOT / "include/impossible", scratch / "include/impossible")
            shutil.copytree(ROOT / "abi", scratch / "abi")
            shutil.copy2(ROOT / "toolchain.json", scratch / "toolchain.json")
            rt_cache = ROOT / "build/cxx-needs-cache"
            self.assertTrue(rt_cache.is_dir(), "expected build/cxx-needs-cache populated by check_parts.py")
            check_parts_mod.check_cxx_needs(scratch, cxx_objects_dir=rt_cache)
            stamp_path = scratch / "build/cxx-libc-cache/.stamp.json"
            self.assertTrue(stamp_path.is_file(), "expected scratch build/cxx-libc-cache/.stamp.json")
            stamp1 = json.loads(stamp_path.read_text(encoding="utf-8"))
            self.assertIn("include/impossible/base.h", stamp1)
            obj_path = scratch / "build/cxx-libc-cache/runtime.o"
            os.utime(obj_path, (1000000000, 1000000000))
            base_h = scratch / "include/impossible/base.h"
            base_h.write_text(base_h.read_text(encoding="utf-8") + "\n/* cache invalidation probe */\n", encoding="utf-8")
            check_parts_mod.check_cxx_needs(scratch, cxx_objects_dir=rt_cache)
            stamp2 = json.loads(stamp_path.read_text(encoding="utf-8"))
            self.assertNotEqual(stamp2["include/impossible/base.h"], stamp1["include/impossible/base.h"])
            self.assertGreater(obj_path.stat().st_mtime, 1000000000, "editing include/impossible/base.h must rebuild libc cache")

        # Plant a new unrecorded undefined symbol in a runtime object copy -> check_parts.py must fail.
        cache = ROOT / "build/cxx-needs-cache"
        self.assertTrue(cache.is_dir(), "expected build/cxx-needs-cache populated by check_parts.py")
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for obj in cache.glob("*.o"):
                shutil.copy2(obj, tmp / obj.name)
            planted_c = tmp / "planted.c"
            planted_c.write_text("extern void im_planted_missing_symbol(void);\nvoid im_call_planted(void) { im_planted_missing_symbol(); }\n", encoding="utf-8")
            cc = LLVM / f"x86_64-w64-mingw32-clang{EXE}"
            comp = subprocess.run([str(cc), "-c", str(planted_c), "-o", str(tmp / "planted.o")],
                                  capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            bad = subprocess.run([sys.executable, str(ROOT / "tools/check_parts.py"), "--cxx-objects", str(tmp)],
                                 capture_output=True, text=True, timeout=120)
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn("im_planted_missing_symbol", bad.stderr)

    def test_cxx_libc_nostdlib_link_and_missing_provider_refusal(self):
        # Reference EVERY measured libc and base symbol in parts/cxx/needs.txt (all 44) and link with -nostdlib
        # against the REAL production CMake archives libImpossibleCxxLibc.a and libImpossibleSDK.a.
        needs_lines = (ROOT / "parts/cxx/needs.txt").read_text(encoding="utf-8").splitlines()
        libc_syms = []
        for raw in needs_lines:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            prov, sym = line.split()
            if prov in ("libc", "base"):
                libc_syms.append(sym)
        self.assertEqual(len(libc_syms), 41, f"expected all 41 Release libc+base symbols, got {len(libc_syms)}")

        # Ensure production CMake build archives exist (build them via CMake if not yet built).
        libc_a = BUILD / "libImpossibleCxxLibc.a"
        sdk_a = BUILD / "libImpossibleSDK.a"
        if not (libc_a.is_file() and sdk_a.is_file()):
            cmake = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "cmake")) / (
                next(p["probe"] for p in bootstrap.components() if p["name"] == "cmake"))
            ninja = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "ninja")) / (
                next(p["probe"] for p in bootstrap.components() if p["name"] == "ninja"))
            llvm_home = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "llvm-mingw"))
            subprocess.run([str(cmake), "-S", str(ROOT), "-B", str(BUILD), "-G", "Ninja",
                            f"-DCMAKE_MAKE_PROGRAM={ninja}",
                            f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                            f"-DIMPOSSIBLE_LLVM={llvm_home}",
                            f"-DPython3_EXECUTABLE={sys.executable}",
                            "-DCMAKE_BUILD_TYPE=Release"], check=True, capture_output=True, timeout=120)
            subprocess.run([str(cmake), "--build", str(BUILD), "--target", "ImpossibleCxxLibc", "ImpossibleSDK"],
                           check=True, capture_output=True, timeout=120)
        self.assertTrue(libc_a.is_file(), f"missing production archive {libc_a}")
        self.assertTrue(sdk_a.is_file(), f"missing production archive {sdk_a}")

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            base_declared = {"memcmp", "memcpy", "memmove", "memset"}
            decls = "\n".join(f"extern void {s}(void);" for s in libc_syms if s not in base_declared)
            refs = ",\n".join(f"    (void *)&{s}" for s in libc_syms)
            probe_c = tmp / "probe.c"
            probe_c.write_text(
                "#include <impossible/base.h>\n"
                f"{decls}\n"
                f"void * volatile im_refs[] = {{\n{refs}\n}};\n"
                "int im_main(void) { volatile char stack_probe[8192]; stack_probe[0] = 1; stack_probe[8191] = 2; return im_refs[0] == 0 ? 1 : (stack_probe[0] + stack_probe[8191] == 3 ? 0 : 2); }\n",
                encoding="utf-8",
            )
            cc = LLVM / f"x86_64-w64-mingw32-clang{EXE}"
            exe = tmp / "probe.exe"
            win_a = BUILD / "generated" / "libim_win.a"
            self.assertTrue(win_a.is_file(), f"missing {win_a}")
            link = subprocess.run(
                [str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-stack-protector", f"-I{ROOT / 'include'}",
                 str(probe_c), str(libc_a), str(sdk_a), str(win_a),
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 "-Wl,--gc-sections", "-Wl,--dynamicbase", "-Wl,--nxcompat", "-Wl,--high-entropy-va", "-o", str(exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(link.returncode, 0, link.stderr)
            imp = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(imp.returncode, 0, imp.stderr + imp.stdout)

            # Removing libImpossibleCxxLibc.a must break the -nostdlib link.
            bad_link = subprocess.run(
                [str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-stack-protector", f"-I{ROOT / 'include'}",
                 str(probe_c), str(sdk_a), str(win_a),
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console", "-o", str(tmp / "bad.exe")],
                capture_output=True, text=True, timeout=60,
            )
            self.assertNotEqual(bad_link.returncode, 0, "link should fail when ImpossibleCxxLibc is omitted")

    def test_cxx_libc_alloc_stress_and_misalignment_mutation(self):
        sources = [
            ROOT / "tests/fixtures/cxx_libc_alloc_test.c",
            ROOT / "parts/cxx/libc/alloc.c",
            ROOT / "parts/cxx/libc/runtime.c",
        ]
        rc, out, err = self._compile_and_run_c(sources, extra_flags=("-DIM_LIBC_PREFIX=im_test_",), timeout=180)
        self.assertEqual(rc, 0, err + out)
        self.assertIn("1000000 allocations", out)

        # Negative checkpoint test: returning a misaligned block in alloc.c must fail the test.
        with tempfile.TemporaryDirectory() as td:
            mut_alloc = Path(td) / "alloc.c"
            src_text = (ROOT / "parts/cxx/libc/alloc.c").read_text(encoding="utf-8")
            self.assertIn("return (void *)aligned;", src_text)
            mut_alloc.write_text(src_text.replace("return (void *)aligned;", "return (void *)(aligned + 1u);", 1), encoding="utf-8")
            rc2, out2, err2 = self._compile_and_run_c(
                [ROOT / "tests/fixtures/cxx_libc_alloc_test.c", mut_alloc, ROOT / "parts/cxx/libc/runtime.c"],
                extra_flags=("-DIM_LIBC_PREFIX=im_test_",),
                timeout=60,
            )
            self.assertNotEqual(rc2, 0, f"misaligned alloc.c mutation unexpectedly passed: {out2}")

    def test_cxx_libc_string_math_and_errno_differential(self):
        sources = [
            ROOT / "tests/fixtures/cxx_libc_diff_test.c",
            ROOT / "parts/cxx/libc/string.c",
            ROOT / "parts/cxx/libc/math.c",
            ROOT / "parts/cxx/libc/runtime.c",
        ]
        flags = ("-DIM_LIBC_PREFIX=im_test_", "-D__USE_MINGW_ANSI_STDIO=1")
        rc, out, err = self._compile_and_run_c(sources, extra_flags=flags, timeout=180)
        self.assertEqual(rc, 0, err + out)
        self.assertIn("diff_test:", out)

    def test_cxx_libc_runtime_io_nul_and_utf8_boundaries(self):
        # Verify production runtime.c vfprintf (embedded NUL return clamping) and fwrite (UTF-8 boundary backoff).
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            harness = tmp / "io_test.c"
            harness.write_text(
                "#include <impossible/base.h>\n"
                "#include <im_libc.h>\n"
                "extern void __stdcall ExitProcess(unsigned int);\n"
                "extern void *__acrt_iob_func(unsigned);\n"
                "extern int fprintf(void *, const char *, ...);\n"
                "extern size_t fwrite(const void *, size_t, size_t, void *);\n"
                "static char cap[1024];\n"
                "static size_t cap_len = 0;\n"
                "static int bad_chunk = 0;\n"
                "static unsigned char arena[65536];\n"
                "static size_t arena_off = 0;\n"
                "void *im_alloc(size_t n) {\n"
                "    size_t a = (n + 15u) & ~(size_t)15u;\n"
                "    if (arena_off + a > sizeof(arena)) return NULL;\n"
                "    void *p = arena + arena_off;\n"
                "    arena_off += a;\n"
                "    return p;\n"
                "}\n"
                "void im_free(void *p) { (void)p; }\n"
                "void im_exit(int code) { ExitProcess((unsigned int)code); }\n"
                "bool im_print(const char *s) {\n"
                "    size_t len = strlen(s);\n"
                "    if (len > 0 && (((unsigned char)s[0] & 0xC0u) == 0x80u)) bad_chunk = 1;\n"
                "    if (len > 0 && (((unsigned char)s[len - 1u] & 0xC0u) == 0xC0u)) bad_chunk = 2;\n"
                "    if (cap_len + len < sizeof(cap)) {\n"
                "        for (size_t i = 0; i < len; i++) cap[cap_len++] = s[i];\n"
                "        cap[cap_len] = '\\0';\n"
                "    }\n"
                "    return true;\n"
                "}\n"
                "void *memcpy(void *d, const void *s, size_t n) {\n"
                "    unsigned char *dp = d; const unsigned char *sp = s;\n"
                "    for (size_t i = 0; i < n; i++) dp[i] = sp[i];\n"
                "    return d;\n"
                "}\n"
                "void *memset(void *d, int c, size_t n) {\n"
                "    unsigned char *dp = d;\n"
                "    for (size_t i = 0; i < n; i++) dp[i] = (unsigned char)c;\n"
                "    return d;\n"
                "}\n"
                "void *memmove(void *d, const void *s, size_t n) {\n"
                "    unsigned char *dp = d; const unsigned char *sp = s;\n"
                "    if (dp < sp) { for (size_t i = 0; i < n; i++) dp[i] = sp[i]; }\n"
                "    else { for (size_t i = n; i > 0; i--) dp[i - 1] = sp[i - 1]; }\n"
                "    return d;\n"
                "}\n"
                "void ___chkstk_ms(void) {}\n"
                "void im_io_entry(void) {\n"
                "    void *out = __acrt_iob_func(1);\n"
                "    int n = fprintf(out, \"A%cB\", 0);\n"
                "    if (n != 1 || cap_len != 1 || cap[0] != 'A') ExitProcess(10);\n"
                "    cap_len = 0; bad_chunk = 0;\n"
                "    char buf[260];\n"
                "    for (size_t i = 0; i < 254; i++) buf[i] = 'x';\n"
                "    buf[254] = (char)0xE2; buf[255] = (char)0x82; buf[256] = (char)0xAC;\n"
                "    buf[257] = 'y'; buf[258] = 'z'; buf[259] = '!';\n"
                "    size_t wr = fwrite(buf, 1, sizeof(buf), out);\n"
                "    if (wr != sizeof(buf) || bad_chunk != 0 || cap_len != sizeof(buf)) ExitProcess(20 + (unsigned)bad_chunk);\n"
                "    for (size_t i = 0; i < sizeof(buf); i++) {\n"
                "        if (cap[i] != buf[i]) ExitProcess(30);\n"
                "    }\n"
                "    ExitProcess(0);\n"
                "}\n",
                encoding="utf-8",
            )
            cc = LLVM / f"x86_64-w64-mingw32-clang{EXE}"
            exe = tmp / "io_test.exe"
            cmd = [
                str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                "-Wall", "-Wextra", "-Werror",
                f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx/libc'}",
                str(harness),
                str(ROOT / "parts/cxx/libc/runtime.c"),
                str(ROOT / "parts/cxx/libc/math.c"),
                str(ROOT / "parts/cxx/libc/string.c"),
                str(ROOT / "parts/cxx/libc/alloc.c"),
                "-lkernel32", "-nostdlib", "-Wl,--entry=im_io_entry", "-Wl,--subsystem,console",
                "-o", str(exe),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            if self._can_run_win_exe():
                run = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=30)
                self.assertEqual(run.returncode, 0, f"io_test.exe failed with code {run.returncode}")


class CxxThreading(unittest.TestCase):
    """External threading primitives for libc++ (D09 T01 §4): Tier 0, ABI, stress, handles, TSan."""

    @staticmethod
    def _ensure_archives():
        thr_a = BUILD / "libImpossibleCxxThreading.a"
        libc_a = BUILD / "libImpossibleCxxLibc.a"
        sdk_a = BUILD / "libImpossibleSDK.a"
        if not (thr_a.is_file() and libc_a.is_file() and sdk_a.is_file()):
            cmake = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "cmake")) / (
                next(p["probe"] for p in bootstrap.components() if p["name"] == "cmake"))
            ninja = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "ninja")) / (
                next(p["probe"] for p in bootstrap.components() if p["name"] == "ninja"))
            llvm_home = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "llvm-mingw"))
            subprocess.run([str(cmake), "-S", str(ROOT), "-B", str(BUILD), "-G", "Ninja",
                            f"-DCMAKE_MAKE_PROGRAM={ninja}",
                            f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                            f"-DIMPOSSIBLE_LLVM={llvm_home}",
                            f"-DPython3_EXECUTABLE={sys.executable}",
                            "-DCMAKE_BUILD_TYPE=Release"], check=True, capture_output=True, timeout=120)
            subprocess.run([str(cmake), "--build", str(BUILD), "--target",
                            "ImpossibleCxxThreading", "ImpossibleCxxLibc", "ImpossibleSDK"],
                           check=True, capture_output=True, timeout=120)
        return thr_a, libc_a, sdk_a

    def test_cxx_threading_public_headers_and_28_symbol_abi_link(self):
        thr_a, libc_a, sdk_a = self._ensure_archives()
        cxx = LLVM / f"x86_64-w64-mingw32-clang++{EXE}"
        rt = ROOT / "build/llvm-runtimes"
        self.assertTrue(rt.is_dir(), f"missing pinned runtime sources at {rt}")
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cfg = tmp / "cfg"
            cfg.mkdir()
            shutil.copy2(ROOT / "parts/cxx/include/__config_site", cfg / "__config_site")
            shutil.copy2(ROOT / "parts/cxx/__external_threading", cfg / "__external_threading")
            shutil.copy2(ROOT / "parts/cxx/threading_abi.h", cfg / "threading_abi.h")
            shutil.copy2(ROOT / "parts/cxx/include/__assertion_handler", cfg / "__assertion_handler")

            # 1. Compile-only C++23 consumer using <mutex>, <thread>, <condition_variable> with macro pollution guard.
            consumer = tmp / "public_headers.cpp"
            consumer.write_text(
                "#define owner 1\n"
                "#define srw 1\n"
                "#define depth 1\n"
                "#define cv 1\n"
                "#define context 1\n"
                "#define routine 1\n"
                "#define destructor 1\n"
                "#include <mutex>\n"
                "#include <thread>\n"
                "#include <condition_variable>\n"
                "#include <functional>\n"
                "static std::mutex g_m;\n"
                "static std::condition_variable g_cv;\n"
                "size_t probe_public_headers() {\n"
                "    std::recursive_mutex rm;\n"
                "    std::thread t;\n"
                "    std::thread::id id1 = t.get_id();\n"
                "    std::thread::id id2 = std::this_thread::get_id();\n"
                "    bool eq = (id1 == id2);\n"
                "    bool lt = (id1 < id2);\n"
                "    size_t h = std::hash<std::thread::id>{}(id2);\n"
                "    (void)g_m; (void)g_cv; (void)rm;\n"
                "    return h + (eq ? 1u : 0u) + (lt ? 2u : 0u);\n"
                "}\n",
                encoding="utf-8",
            )
            comp = subprocess.run(
                [str(cxx), "-std=c++23", "-O2", "-nostdinc++", "-fno-stack-protector", "-femulated-tls",
                 "-D_CRTIMP=", "-D_SECIMP=",
                 f"-I{ROOT / 'include'}", f"-I{cfg}", f"-I{ROOT / 'parts/cxx'}", f"-I{rt / 'libcxx/include'}",
                 "-c", str(consumer), "-o", str(tmp / "public_headers.o")],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)

            # 2. C++23 -nostdlib link probe referencing all 27 __libcpp_* functions + __libcpp_thread_sleep_for.
            abi_probe = tmp / "abi_probe.cpp"
            abi_probe.write_text(
                "#include <impossible/base.h>\n"
                "#include <__external_threading>\n"
                "void * volatile im_thr_refs[] = {\n"
                "    (void *)&std::__libcpp_recursive_mutex_init,\n"
                "    (void *)&std::__libcpp_recursive_mutex_lock,\n"
                "    (void *)&std::__libcpp_recursive_mutex_trylock,\n"
                "    (void *)&std::__libcpp_recursive_mutex_unlock,\n"
                "    (void *)&std::__libcpp_recursive_mutex_destroy,\n"
                "    (void *)&std::__libcpp_mutex_lock,\n"
                "    (void *)&std::__libcpp_mutex_trylock,\n"
                "    (void *)&std::__libcpp_mutex_unlock,\n"
                "    (void *)&std::__libcpp_mutex_destroy,\n"
                "    (void *)&std::__libcpp_condvar_signal,\n"
                "    (void *)&std::__libcpp_condvar_broadcast,\n"
                "    (void *)&std::__libcpp_condvar_wait,\n"
                "    (void *)&std::__libcpp_condvar_timedwait,\n"
                "    (void *)&std::__libcpp_condvar_destroy,\n"
                "    (void *)&std::__libcpp_execute_once,\n"
                "    (void *)&std::__libcpp_thread_id_equal,\n"
                "    (void *)&std::__libcpp_thread_id_less,\n"
                "    (void *)&std::__libcpp_thread_isnull,\n"
                "    (void *)&std::__libcpp_thread_create,\n"
                "    (void *)&std::__libcpp_thread_get_current_id,\n"
                "    (void *)&std::__libcpp_thread_get_id,\n"
                "    (void *)&std::__libcpp_thread_join,\n"
                "    (void *)&std::__libcpp_thread_detach,\n"
                "    (void *)&std::__libcpp_thread_yield,\n"
                "    (void *)&std::__libcpp_tls_create,\n"
                "    (void *)&std::__libcpp_tls_get,\n"
                "    (void *)&std::__libcpp_tls_set,\n"
                "};\n"
                "extern \"C\" int im_main(void) {\n"
                "    std::__libcpp_thread_sleep_for(std::chrono::nanoseconds(0));\n"
                "    return im_thr_refs[0] != nullptr ? 0 : 1;\n"
                "}\n",
                encoding="utf-8",
            )
            exe = tmp / "abi_probe.exe"
            win_a = BUILD / "generated" / "libim_win.a"
            self.assertTrue(win_a.is_file(), f"missing {win_a}")
            link = subprocess.run(
                [str(cxx), "-std=c++23", "-O2", "-nostdinc++", "-fno-exceptions", "-fno-rtti",
                 "-fno-stack-protector", "-D_CRTIMP=", "-D_SECIMP=",
                 f"-I{ROOT / 'include'}", f"-I{cfg}", f"-I{ROOT / 'parts/cxx'}", f"-I{rt / 'libcxx/include'}",
                 str(abi_probe), str(thr_a), str(libc_a), str(sdk_a), str(win_a),
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 "-Wl,--gc-sections", "-Wl,--dynamicbase", "-Wl,--nxcompat", "-Wl,--high-entropy-va",
                 "-o", str(exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(link.returncode, 0, link.stderr)
            imp = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(imp.returncode, 0, imp.stderr + imp.stdout)

            # 3. Verify tier 0 is the lowest tier and removing a used import fails the import check.
            tiers_data = json.loads((ROOT / "abi/tiers.json").read_text(encoding="utf-8"))
            self.assertEqual(min(t["tier"] for t in tiers_data["tiers"]), 0)
            import check_imports as check_imports_mod
            stripped = json.loads((ROOT / "abi/tiers.json").read_text(encoding="utf-8"))
            tier0 = next(t for t in stripped["tiers"] if t["tier"] == 0)
            tier0["functions"]["kernel32.dll"].remove("WakeConditionVariable")
            orig_tiers = check_imports_mod.TIERS
            scratch_tiers = tmp / "tiers.json"
            scratch_tiers.write_text(json.dumps(stripped), encoding="utf-8")
            try:
                check_imports_mod.TIERS = scratch_tiers
                bad = check_imports_mod.problems(exe.read_bytes(), 0)
                self.assertTrue(any("WakeConditionVariable" in str(item) for item in bad),
                                f"expected WakeConditionVariable to be flagged when omitted from tier 0, got {bad}")
            finally:
                check_imports_mod.TIERS = orig_tiers

            # 3b. The adapter has no Windows-layer exemption since D07 T01 §17: a planted Windows call in it fails.
            import check_parts as check_parts_mod
            scratch = tmp / "planted_call"
            shutil.copytree(ROOT / "parts/cxx", scratch / "parts/cxx")
            shutil.copytree(ROOT / "include/impossible", scratch / "include/impossible")
            shutil.copytree(ROOT / "abi", scratch / "abi")
            shutil.copy2(ROOT / "toolchain.json", scratch / "toolchain.json")
            planted = scratch / "parts/cxx/threading.c"
            planted.write_text(planted.read_text(encoding="utf-8")
                               + "\n__declspec(dllimport) void Sleep(unsigned long ms);\n"
                               + "void __im_planted_sleep(void) { Sleep(1u); }\n", encoding="utf-8")
            with self.assertRaises(check_parts_mod.PartsError) as ctx:
                check_parts_mod.check_cxx_needs(scratch, cxx_objects_dir=ROOT / "build/cxx-needs-cache")
            self.assertIn("forbidden undefined symbols", str(ctx.exception))
            self.assertIn("Sleep", str(ctx.exception))

            # 3c. Cross-object adapter calls (tls.o -> threading.o) are refused per object even though both are in parts/cxx.
            scratch = tmp / "planted_cross_obj"
            shutil.copytree(ROOT / "parts/cxx", scratch / "parts/cxx")
            shutil.copytree(ROOT / "include/impossible", scratch / "include/impossible")
            shutil.copytree(ROOT / "abi", scratch / "abi")
            shutil.copy2(ROOT / "toolchain.json", scratch / "toolchain.json")
            planted_tls = scratch / "parts/cxx/tls.c"
            planted_tls.write_text(
                planted_tls.read_text(encoding="utf-8")
                + "\nextern int __libcpp_tls_create(uint32_t *key, void (*dtor)(void *));\n"
                + "void __im_planted_cross_obj(void) { uint32_t k = 0; (void)__libcpp_tls_create(&k, NULL); }\n",
                encoding="utf-8",
            )
            with self.assertRaises(check_parts_mod.PartsError) as ctx:
                check_parts_mod.check_cxx_needs(scratch, cxx_objects_dir=ROOT / "build/cxx-needs-cache")
            self.assertIn("tls.o has forbidden undefined symbols", str(ctx.exception))
            self.assertIn("__libcpp_tls_create", str(ctx.exception))

            # 4. Verify check_parts refuses #include <windows.h> in __external_threading and threading.c.
            import check_parts as check_parts_mod
            for target_rel in ("parts/cxx/__external_threading", "parts/cxx/threading.c"):
                scratch = tmp / ("winh_" + Path(target_rel).name)
                shutil.copytree(ROOT / "parts/cxx", scratch / "parts/cxx")
                shutil.copytree(ROOT / "include/impossible", scratch / "include/impossible")
                shutil.copytree(ROOT / "abi", scratch / "abi")
                shutil.copy2(ROOT / "toolchain.json", scratch / "toolchain.json")
                bad_file = scratch / target_rel
                bad_file.write_text("#include <windows.h>\n" + bad_file.read_text(encoding="utf-8"), encoding="utf-8")
                with self.assertRaises(check_parts_mod.PartsError) as ctx:
                    check_parts_mod.check_cxx_needs(scratch, cxx_objects_dir=ROOT / "build/cxx-needs-cache")
                self.assertIn("is forbidden in parts/cxx/", str(ctx.exception))

    def test_cxx_threading_windows_stress_handles_and_foreign_unlock_mutation(self):
        thr_a, libc_a, sdk_a = self._ensure_archives()
        win_a = BUILD / "generated" / "libim_win.a"
        self.assertTrue(win_a.is_file(), f"missing {win_a}")
        cc = LLVM / f"x86_64-w64-mingw32-clang{EXE}"
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            exe = tmp / "threading_test.exe"
            link = subprocess.run(
                [str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                 "-Wall", "-Wextra", "-Werror",
                 f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx'}",
                 str(ROOT / "tests/fixtures/cxx_threading_test.c"),
                 str(thr_a), str(libc_a), str(sdk_a), str(win_a), "-lkernel32",
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 "-Wl,--gc-sections", "-Wl,--dynamicbase", "-Wl,--nxcompat", "-Wl,--high-entropy-va",
                 "-o", str(exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(link.returncode, 0, link.stderr)
            imp = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(imp.returncode, 0, imp.stderr + imp.stdout)

            if not CxxLibc._can_run_win_exe():
                return

            # 1. Run full Tier 0 Windows stress suite (8x100,000 handoff, broadcast, foreign unlock, recursive, once, self-join, TLS, 1000 cycles).
            run = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=180)
            self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
            self.assertIn("threading_test: OK", run.stdout)

            # 2. Parent handle-count observer measuring live child before and after 1,000 create+join cycles.
            obs_c = tmp / "handle_observer.c"
            obs_c.write_text(
                "#include <windows.h>\n"
                "#include <stdio.h>\n"
                "#include <string.h>\n"
                "static int read_until(HANDLE h, const char *needle) {\n"
                "    char buf[512]; size_t n = 0; DWORD got = 0;\n"
                "    while (n + 1 < sizeof(buf)) {\n"
                "        if (!ReadFile(h, buf + n, 1, &got, NULL) || got == 0) return 0;\n"
                "        n++; buf[n] = 0;\n"
                "        if (strstr(buf, needle)) return 1;\n"
                "    }\n"
                "    return 0;\n"
                "}\n"
                "int main(int argc, char **argv) {\n"
                "    if (argc < 2) return 2;\n"
                "    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };\n"
                "    HANDLE in_r, in_w, out_r, out_w;\n"
                "    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0)) return 3;\n"
                "    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);\n"
                "    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);\n"
                "    STARTUPINFOA si = {0}; si.cb = sizeof(si);\n"
                "    si.dwFlags = STARTF_USESTDHANDLES;\n"
                "    si.hStdInput = in_r; si.hStdOutput = out_w; si.hStdError = out_w;\n"
                "    HANDLE job = CreateJobObjectA(NULL, NULL);\n"
                "    if (!job) return 12;\n"
                "    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {0};\n"
                "    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;\n"
                "    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) { CloseHandle(job); return 13; }\n"
                "    PROCESS_INFORMATION pi = {0};\n"
                "    char cmd[1024]; snprintf(cmd, sizeof(cmd), \"\\\"%s\\\" --pause-handles\", argv[1]);\n"
                "    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &pi)) { CloseHandle(job); return 4; }\n"
                "    if (!AssignProcessToJobObject(job, pi.hProcess)) {\n"
                "        TerminateProcess(pi.hProcess, 14);\n"
                "        CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(job);\n"
                "        return 14;\n"
                "    }\n"
                "    ResumeThread(pi.hThread);\n"
                "    CloseHandle(in_r); CloseHandle(out_w);\n"
                "    DWORD before = 0, after = 0, wr = 0;\n"
                "    if (!read_until(out_r, \"BEFORE\")) { TerminateProcess(pi.hProcess, 5); return 5; }\n"
                "    if (!GetProcessHandleCount(pi.hProcess, &before)) { TerminateProcess(pi.hProcess, 6); return 6; }\n"
                "    WriteFile(in_w, \"g\", 1, &wr, NULL);\n"
                "    if (!read_until(out_r, \"AFTER\")) { TerminateProcess(pi.hProcess, 7); return 7; }\n"
                "    if (!GetProcessHandleCount(pi.hProcess, &after)) { TerminateProcess(pi.hProcess, 8); return 8; }\n"
                "    WriteFile(in_w, \"g\", 1, &wr, NULL);\n"
                "    if (WaitForSingleObject(pi.hProcess, 30000) != WAIT_OBJECT_0) { TerminateProcess(pi.hProcess, 11); return 11; }\n"
                "    DWORD ec = 99; GetExitCodeProcess(pi.hProcess, &ec);\n"
                "    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(in_w); CloseHandle(out_r);\n"
                "    if (job) CloseHandle(job);\n"
                "    printf(\"handles before=%lu after=%lu exit=%lu\\n\", before, after, ec);\n"
                "    if (ec != 0) return 9;\n"
                "    if (after != before) return 10;\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            obs_exe = tmp / "handle_observer.exe"
            obs_comp = subprocess.run([str(cc), "-std=c23", "-O2", str(obs_c), "-o", str(obs_exe)],
                                      capture_output=True, text=True, timeout=60)
            self.assertEqual(obs_comp.returncode, 0, obs_comp.stderr)
            child_arg = str(exe)
            if os.name != "nt":
                child_arg = subprocess.run(["wslpath", "-w", str(exe)], capture_output=True, text=True, check=True, timeout=15).stdout.strip()
            obs_run = subprocess.run([str(obs_exe), child_arg], capture_output=True, text=True, timeout=120)
            self.assertEqual(obs_run.returncode, 0, obs_run.stderr + obs_run.stdout)

            # 3. Failure-injection and deadline-chunking contracts (-DIM_THREADING_TEST_HOOKS).
            inj_exe = tmp / "threading_inj.exe"
            inj_link = subprocess.run(
                [str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                 "-Wall", "-Wextra", "-Werror", "-DIM_THREADING_TEST_HOOKS",
                 f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx'}",
                 "-include", str(BUILD / "generated" / "im_private.h"),
                 str(ROOT / "tests/fixtures/cxx_threading_test.c"),
                 str(ROOT / "parts/cxx/threading.c"),
                 str(ROOT / "src/thread.c"),
                 str(libc_a), str(sdk_a), str(win_a), "-lkernel32",
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 "-o", str(inj_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(inj_link.returncode, 0, inj_link.stderr)
            inj_run = private_desktop.run([str(inj_exe)], capture_output=True, text=True, timeout=180)
            self.assertEqual(inj_run.returncode, 0, inj_run.stderr + inj_run.stdout)

            # 4. Negative §4 checkpoint mutation: releasing an unowned mutex must fail the thread test. The owner
            # check lives in base's im_mutex_unlock since D07 T01 §17.
            mut_thr = tmp / "thread_mut.c"
            src_text = (ROOT / "src/thread.c").read_text(encoding="utf-8")
            target = (
                "    if (__atomic_load_n(&mutex->owner_, __ATOMIC_RELAXED) != im_os_mutex_owner_id()) {\n"
                "        return IM_ERR_NOT_OWNER;\n"
                "    }"
            )
            self.assertEqual(src_text.count(target), 1)
            mut_thr.write_text(src_text.replace(target, "", 1), encoding="utf-8")
            mut_exe = tmp / "threading_mut.exe"
            mut_link = subprocess.run(
                [str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                 f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx'}", f"-I{ROOT / 'src'}",
                 "-include", str(BUILD / "generated" / "im_private.h"),
                 str(ROOT / "tests/fixtures/cxx_threading_test.c"),
                 str(ROOT / "parts/cxx/threading.c"),
                 str(mut_thr),
                 str(libc_a), str(sdk_a), str(win_a), "-lkernel32",
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 "-o", str(mut_exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(mut_link.returncode, 0, mut_link.stderr)
            mut_run = private_desktop.run([str(mut_exe)], capture_output=True, text=True, timeout=60)
            self.assertNotEqual(mut_run.returncode, 0, f"unowned-unlock mutation unexpectedly passed: {mut_run.stdout}")

    def test_cxx_threading_tsan(self):
        if not sys.platform.startswith("linux"):
            self.skipTest("Linux TSan test runs on WSL/Linux (wired into tools/prove.py)")
        clang = shutil.which("clang")
        self.assertIsNotNone(clang, "clang with ThreadSanitizer is required on Linux/WSL")
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / "threading_tsan"
            comp = subprocess.run(
                [clang, "-std=gnu23", "-O1", "-g", "-fsanitize=thread", "-pthread",
                 "-Wall", "-Wextra", "-Werror", "-DIM_THREADING_TEST_HOOKS",
                 f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx'}",
                 str(ROOT / "tests/fixtures/cxx_threading_test.c"),
                 str(ROOT / "parts/cxx/threading.c"),
                 str(ROOT / "src/thread.c"),
                 "-o", str(exe)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
            self.assertIn("threading_test: OK", run.stdout)
            self.assertNotIn("ThreadSanitizer", run.stderr)


class CxxPart(unittest.TestCase):
    """The cxx part and static ImpossibleCxx LLVM runtimes (D09 T01 §5)."""

    def test_cxx_part_manifest_archive_and_transitive_windows_header_ban(self):
        import check_parts as check_parts_mod

        # 1. Verify parts.json lists cxx with base dependency and all 3 LLVM licence notices.
        manifest = json.loads((ROOT / "parts.json").read_text(encoding="utf-8"))
        cxx_entry = next((p for p in manifest["parts"] if p["name"] == "cxx"), None)
        self.assertIsNotNone(cxx_entry, "cxx part missing from parts.json")
        self.assertIn("base", cxx_entry["depends"])
        self.assertFalse(cxx_entry.get("portable", True))
        self.assertEqual(
            set(cxx_entry.get("licences", [])),
            {"licenses/LLVM-libcxx.txt", "licenses/LLVM-libcxxabi.txt", "licenses/LLVM-libunwind.txt"},
        )

        # 2. Verify production libImpossibleCxx.a members and two-way symbol match against parts/cxx/needs.txt.
        cxx_a = BUILD / "libImpossibleCxx.a"
        self.assertTrue(cxx_a.is_file(), f"missing production archive {cxx_a}")
        size_bytes, member_count = check_parts_mod.check_cxx_archive(ROOT, cxx_a)
        self.assertEqual(member_count, 62)
        self.assertGreater(size_bytes, 100000)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)

            # 3. Undeclared part include in parts/cxx/ must be refused by check_parts.py.
            scratch_inc = tmp / "undeclared"
            shutil.copytree(ROOT / "parts/cxx", scratch_inc / "parts/cxx")
            shutil.copytree(ROOT / "parts/image", scratch_inc / "parts/image")
            shutil.copytree(ROOT / "include/impossible", scratch_inc / "include/impossible")
            shutil.copytree(ROOT / "licenses", scratch_inc / "licenses")
            (scratch_inc / "parts.json").write_text(
                json.dumps({
                    "parts": [
                        cxx_entry,
                        {"name": "image", "folder": "parts/image", "depends": [], "sources": ["parts/image/image.c"]},
                    ]
                }),
                encoding="utf-8",
            )
            bad_thr = scratch_inc / "parts/cxx/threading.c"
            bad_thr.write_text('#include "../image/image.h"\n' + bad_thr.read_text(encoding="utf-8"), encoding="utf-8")
            with self.assertRaises(check_parts_mod.PartsError) as ctx:
                check_parts_mod.check_parts(scratch_inc / "parts.json")
            self.assertIn("undeclared part 'image'", str(ctx.exception))

            # 4. Transitive indirect Windows SDK header (<winsock2.h> via helper) in parts/cxx/include/ must be refused.
            scratch_win = tmp / "transitive_win"
            shutil.copytree(ROOT / "parts/cxx", scratch_win / "parts/cxx")
            shutil.copytree(ROOT / "include/impossible", scratch_win / "include/impossible")
            shutil.copytree(ROOT / "abi", scratch_win / "abi")
            shutil.copy2(ROOT / "toolchain.json", scratch_win / "toolchain.json")
            (scratch_win / "parts/cxx/include/__indirect_helper").write_text("#include <winsock2.h>\n", encoding="utf-8")
            cfg_site = scratch_win / "parts/cxx/include/__config_site"
            cfg_site.write_text(cfg_site.read_text(encoding="utf-8") + "\n#include <__indirect_helper>\n", encoding="utf-8")
            with self.assertRaises(check_parts_mod.PartsError) as ctx:
                check_parts_mod.check_cxx_needs(scratch_win, cxx_objects_dir=ROOT / "build/cxx-needs-cache")
            self.assertIn("winsock2.h", str(ctx.exception).lower())

            # 5. Drifted parts/cxx/include/__assertion_handler must be refused.
            scratch_assert = tmp / "drifted_assert"
            shutil.copytree(ROOT / "parts/cxx", scratch_assert / "parts/cxx")
            shutil.copytree(ROOT / "include/impossible", scratch_assert / "include/impossible")
            shutil.copytree(ROOT / "abi", scratch_assert / "abi")
            shutil.copy2(ROOT / "toolchain.json", scratch_assert / "toolchain.json")
            ah = scratch_assert / "parts/cxx/include/__assertion_handler"
            ah.write_text(ah.read_text(encoding="utf-8") + "\n/* drifted */\n", encoding="utf-8")
            with self.assertRaises(check_parts_mod.PartsError) as ctx:
                check_parts_mod.check_cxx_needs(scratch_assert, cxx_objects_dir=ROOT / "build/cxx-needs-cache")
            self.assertIn("__assertion_handler drifted", str(ctx.exception))

    def test_cxx_part_cmake_containers_charconv_tier0_and_threading_removal(self):
        cmake = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "cmake")) / (
            next(p["probe"] for p in bootstrap.components() if p["name"] == "cmake"))
        ninja = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "ninja")) / (
            next(p["probe"] for p in bootstrap.components() if p["name"] == "ninja"))
        llvm_home = bootstrap.home(next(p for p in bootstrap.components() if p["name"] == "llvm-mingw"))
        rt_home = bootstrap.home(next(p for p in bootstrap.sources() if p["name"] == "llvm-runtimes"))

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            proj = tmp / "proj"
            proj.mkdir()
            sub_below = f"{5**1075 - 1}e-1075"
            sub_exact = f"{5**1075}e-1075"
            sub_above = f"{5**1075 + 1}e-1075"
            (proj / "main.cpp").write_text(
                "#include <impossible/base.h>\n"
                "#include <cerrno>\n"
                "#include <charconv>\n"
                "#include <cmath>\n"
                "#include <cstring>\n"
                "#include <map>\n"
                "#include <mutex>\n"
                "#include <string>\n"
                "#include <vector>\n"
                "extern \"C\" int im_main(void) {\n"
                "    std::mutex mu;\n"
                "    std::vector<int> v;\n"
                "    std::map<std::string, int> m;\n"
                "    {\n"
                "        std::lock_guard<std::mutex> lk(mu);\n"
                "        for (int i = 1; i <= 8; ++i) v.push_back(i * i);\n"
                "        m[\"alpha\"] = v[0];\n"
                "        m[\"beta\"] = v[7];\n"
                "    }\n"
                "    if (m[\"alpha\"] != 1 || m[\"beta\"] != 64 || v.size() != 8) return 10;\n"
                "    char buf[64] = {};\n"
                "    auto tc_f = std::to_chars(buf, buf + sizeof(buf) - 1, 3.5f);\n"
                "    if (tc_f.ec != std::errc{} || std::string(buf, tc_f.ptr) != \"3.5\") return 11;\n"
                "    // Verify long double to_chars output and documented LLVM 23.1.2 narrowing to double at 0x1p1024L.\n"
                "    auto tc_ld = std::to_chars(buf, buf + sizeof(buf) - 1, 6.25L);\n"
                "    if (tc_ld.ec != std::errc{} || std::string(buf, tc_ld.ptr) != \"6.25\") return 12;\n"
                "    auto tc_ld_hi = std::to_chars(buf, buf + sizeof(buf) - 1, 0x1p1024L);\n"
                "    if (tc_ld_hi.ec != std::errc{} || std::string(buf, tc_ld_hi.ptr) != \"inf\") return 13;\n"
                "    auto tc = std::to_chars(buf, buf + sizeof(buf) - 1, 12.75);\n"
                "    if (tc.ec != std::errc{} || std::string(buf, tc.ptr) != \"12.75\") return 14;\n"
                "    double parsed = 0.0;\n"
                "    errno = 22;\n"
                "    auto fc = std::from_chars(buf, tc.ptr, parsed);\n"
                "    if (fc.ec != std::errc{} || parsed != 12.75 || errno != 22) return 15;\n"
                "    // Double-rounding regression: must round directly from 128-bit accumulator to 53-bit double.\n"
                "    const char *dr_s = \"2.315447528158723e+266\";\n"
                "    double dr_val = 0.0;\n"
                "    auto dr_r = std::from_chars(dr_s, dr_s + std::strlen(dr_s), dr_val);\n"
                "    if (dr_r.ec != std::errc{} || dr_val != 0x1.cb93d5e785c79p+884) return 16;\n"
                "    // Exact 55-digit decimal midpoint regression (midpoint ends in ...3125 -> 0x1p+0 vs 0x1.0000000000001p+0).\n"
                "    const char *mp_lo = \"1.00000000000000011102230246251565404236316680908203124\";\n"
                "    const char *mp_hi = \"1.00000000000000011102230246251565404236316680908203126\";\n"
                "    double v_lo = 0.0, v_hi = 0.0;\n"
                "    auto r_lo = std::from_chars(mp_lo, mp_lo + std::strlen(mp_lo), v_lo);\n"
                "    auto r_hi = std::from_chars(mp_hi, mp_hi + std::strlen(mp_hi), v_hi);\n"
                "    if (r_lo.ec != std::errc{} || v_lo != 0x1p+0) return 17;\n"
                "    if (r_hi.ec != std::errc{} || v_hi != 0x1.0000000000001p+0) return 18;\n"
                "    // Exact zero-to-subnormal midpoint regression: (5^1075 - 1, 5^1075, 5^1075 + 1) * 10^-1075.\n"
                f"    const char *sub_b = \"{sub_below}\";\n"
                f"    const char *sub_e = \"{sub_exact}\";\n"
                f"    const char *sub_a = \"{sub_above}\";\n"
                "    double sb = 1.0, se = 1.0, sa = 0.0;\n"
                "    auto rb = std::from_chars(sub_b, sub_b + std::strlen(sub_b), sb);\n"
                "    auto re = std::from_chars(sub_e, sub_e + std::strlen(sub_e), se);\n"
                "    auto ra = std::from_chars(sub_a, sub_a + std::strlen(sub_a), sa);\n"
                "    if (rb.ec != std::errc::result_out_of_range || sb != 0.0) return 21;\n"
                "    if (re.ec != std::errc::result_out_of_range || se != 0.0) return 22;\n"
                "    if (ra.ec != std::errc{} || sa != 0x0.0000000000001p-1022) return 23;\n"
                "    // Overflow contract matching pinned libc++ 23.1.2: sets -inf, result_out_of_range, full endptr, preserves errno.\n"
                "    const char *ov_s = \"-1e9999\";\n"
                "    double ov_val = 123.0;\n"
                "    errno = 22;\n"
                "    auto ov_r = std::from_chars(ov_s, ov_s + std::strlen(ov_s), ov_val);\n"
                "    if (ov_r.ec != std::errc::result_out_of_range || ov_r.ptr != ov_s + std::strlen(ov_s) || !std::isinf(ov_val) || ov_val > 0.0 || errno != 22) return 19;\n"
                "    // O(1) stack parsing with 64-bit exponent cancellation: 0.<1,000,000 zeros>1e1000001 == 1.0.\n"
                "    std::string cancel_tok = \"0.\";\n"
                "    cancel_tok.append(1000000, '0');\n"
                "    cancel_tok += \"1e1000001\";\n"
                "    double ct_val = 0.0;\n"
                "    auto ct_r = std::from_chars(cancel_tok.data(), cancel_tok.data() + cancel_tok.size(), ct_val);\n"
                "    if (ct_r.ec != std::errc{} || ct_r.ptr != cancel_tok.data() + cancel_tok.size() || ct_val != 1.0) return 20;\n"
                "    im_print(\"cxx_part_containers: OK\\n\");\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            sdk_posix = ROOT.as_posix()
            (proj / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.28)\n"
                "project(CxxPartProbe C CXX)\n"
                f'include("{sdk_posix}/cmake/ImpossibleSDK.cmake")\n'
                "add_executable(cxx_probe main.cpp)\n"
                "target_link_libraries(cxx_probe PRIVATE ImpossibleCxx)\n"
                "target_link_options(cxx_probe PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console "
                "-Wl,--gc-sections -Wl,--no-insert-timestamp -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va)\n",
                encoding="utf-8",
            )
            out_dir = tmp / "build"

            def run_kill_tree(cmd, timeout):
                import errno as _errno
                import signal
                kw = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE, "text": True}
                if os.name == "nt":
                    kw["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | getattr(subprocess, "CREATE_NO_WINDOW", 0)
                else:
                    kw["start_new_session"] = True
                proc = subprocess.Popen(cmd, **kw)
                try:
                    out, err = proc.communicate(timeout=timeout)
                    return proc.returncode, out, err
                except BaseException:
                    if os.name == "nt":
                        subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    else:
                        try:
                            os.killpg(proc.pid, signal.SIGKILL)
                        except OSError as exc:
                            if exc.errno != _errno.ESRCH:
                                raise
                    proc.wait(timeout=10)
                    raise

            rc, out, err = run_kill_tree(
                [str(cmake), "-S", str(proj), "-B", str(out_dir), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja}",
                 f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={llvm_home}",
                 f"-DIMPOSSIBLE_LLVM_RUNTIMES={rt_home}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 "-DCMAKE_BUILD_TYPE=Release"],
                timeout=120,
            )
            self.assertEqual(rc, 0, err + out)
            rc, out, err = run_kill_tree([str(cmake), "--build", str(out_dir), "--target", "cxx_probe"], timeout=300)
            self.assertEqual(rc, 0, err + out)
            exe = out_dir / "cxx_probe.exe"
            self.assertTrue(exe.is_file(), f"missing built executable {exe}")

            # Verify Tier 0 imports and zero Microsoft CRT DLLs.
            imp = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(imp.returncode, 0, imp.stderr + imp.stdout)
            if CxxLibc._can_run_win_exe():
                run = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=60)
                self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
                self.assertIn("cxx_part_containers: OK", run.stdout)

            # Negative §5 checkpoint: removing parts/cxx/threading.c (omitting ImpossibleCxxThreading) must fail link.
            cc = LLVM / f"x86_64-w64-mingw32-clang++{EXE}"
            bad_exe = tmp / "cxx_probe_no_thr.exe"
            bad_rc, _, bad_err = run_kill_tree(
                [str(cc), "-std=c++23", "-O2", "-nostdinc++", "-fno-stack-protector", "-femulated-tls",
                 "-D_CRTIMP=", "-D_SECIMP=",
                 f"-I{ROOT / 'include'}", f"-I{ROOT / 'parts/cxx/include'}", f"-I{ROOT / 'parts/cxx'}",
                 f"-I{rt_home / 'libcxx/include'}",
                 str(proj / "main.cpp"),
                 str(out_dir / "libImpossibleCxx.a"), str(out_dir / "libImpossibleCxxLibc.a"),
                 str(out_dir / "libImpossibleSDK.a"), str(out_dir / "generated" / "libim_win.a"), "-lkernel32",
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 "-Wl,--gc-sections", "-o", str(bad_exe)],
                timeout=60,
            )
            self.assertNotEqual(bad_rc, 0, "linking cxx_probe without threading.c unexpectedly succeeded")
            self.assertIn("__libcpp_mutex", bad_err)

    def test_cxx_part_rejects_undeclared_cpp_include_and_indirect_windows_header(self):
        import check_parts
        import shutil
        with tempfile.TemporaryDirectory(prefix="cxx_neg_") as td:
            fake = Path(td)
            shutil.copy2(ROOT / "parts.json", fake / "parts.json")
            shutil.copytree(ROOT / "parts", fake / "parts")
            shutil.copytree(ROOT / "ui", fake / "ui")
            shutil.copytree(ROOT / "include", fake / "include")
            shutil.copytree(ROOT / "src", fake / "src")
            shutil.copytree(ROOT / "licenses", fake / "licenses")
            shutil.copytree(ROOT / "abi", fake / "abi")
            # Symlink or copy tools/ and toolchain.json only if needed; check_parts uses manifest only.
            # 1) Planting #include "../image/image.h" in parts/cxx/charconv.cpp must be caught by check_parts.
            charconv = fake / "parts/cxx/charconv.cpp"
            orig_charconv = charconv.read_text(encoding="utf-8")
            charconv.write_text('#include "../image/image.h"\n' + orig_charconv, encoding="utf-8")
            with self.assertRaisesRegex(check_parts.PartsError, "undeclared part 'image'"):
                check_parts.check_parts(fake / "parts.json")
            charconv.write_text(orig_charconv, encoding="utf-8")

            # 1b) Adding an unlisted .cpp source under a part folder must be caught by check_parts.
            extra_cpp = fake / "parts/cxx/unlisted_extra.cpp"
            extra_cpp.write_text("int im_unlisted_extra(void) { return 0; }\n", encoding="utf-8")
            with self.assertRaisesRegex(check_parts.PartsError, r"unlisted \.c/\.cpp source.*unlisted_extra\.cpp"):
                check_parts.check_parts(fake / "parts.json")
            extra_cpp.unlink()

            # 2) Quoted "impossible/base.h" must be accepted for a part depending on base.
            tls_c = fake / "parts/cxx/tls.c"
            orig_tls = tls_c.read_text(encoding="utf-8")
            tls_c.write_text(orig_tls.replace("<impossible/base.h>", '"impossible/base.h"'), encoding="utf-8")
            # Ensure check_parts resolves charconv's pinned runtime header when build/llvm-runtimes is absent:
            # point build/llvm-runtimes to the real pinned tree via a temp copy of just to_chars_floating_point.h.
            tc_hdr = fake / "build/llvm-runtimes/libcxx/src/include/to_chars_floating_point.h"
            tc_hdr.parent.mkdir(parents=True, exist_ok=True)
            tc_hdr.write_text("// stub\n", encoding="utf-8")
            check_parts.check_parts(fake / "parts.json")
            tls_c.write_text(orig_tls, encoding="utf-8")

            # 3) A standalone overlay header under parts/cxx/include/ (not reached from __config_site)
            # that includes <guiddef.h> must be caught by check_cxx_needs's Clang -H allowlist.
            shutil.copytree(ROOT / "tools", fake / "tools", ignore=shutil.ignore_patterns("__pycache__", "node_modules", "build"))
            if (ROOT / "toolchain.json").is_file():
                shutil.copy2(ROOT / "toolchain.json", fake / "toolchain.json")
            overlay = fake / "parts/cxx/include/bitset"
            overlay.write_text("#include <guiddef.h>\n", encoding="utf-8")
            # Remove the stub build/llvm-runtimes so _llvm_tools_for_cxx falls back to the real bootstrapped tree.
            shutil.rmtree(fake / "build/llvm-runtimes")
            with self.assertRaisesRegex(check_parts.PartsError, "transitively includes forbidden header.*guiddef"):
                check_parts.check_cxx_needs(fake)


class CxxExceptionsTlsRtti(unittest.TestCase):
    """D09 T01 §6: SEH .pdata/.xdata exceptions, cross-part RTTI, emulated TLS + __cxa_thread_atexit, and native-TLS refusal."""

    @staticmethod
    def _run_kill_tree(cmd, timeout, env=None):
        import errno as _errno
        import signal
        kw = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE, "text": True}
        if env is not None:
            kw["env"] = env
        if os.name == "nt":
            kw["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | getattr(subprocess, "CREATE_NO_WINDOW", 0)
        else:
            kw["start_new_session"] = True
        proc = subprocess.Popen(cmd, **kw)
        try:
            out, err = proc.communicate(timeout=timeout)
            return proc.returncode, out, err
        except BaseException:
            if os.name == "nt":
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            else:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except OSError as exc:
                    if exc.errno != _errno.ESRCH:
                        raise
            proc.wait(timeout=10)
            raise

    @classmethod
    def _build_cxx_rtti_fixture(cls, tmp, require_tools=False):
        import struct
        import bootstrap as boot
        cmake = boot.home(next(p for p in boot.components() if p["name"] == "cmake")) / "bin" / f"cmake{EXE}"
        ninja = boot.home(next(p for p in boot.components() if p["name"] == "ninja")) / f"ninja{EXE}"
        llvm_home = boot.home(next(p for p in boot.components() if p["name"] == "llvm-mingw"))
        rt_home = boot.home(next(p for p in boot.sources() if p["name"] == "llvm-runtimes"))
        for req in (cmake, ninja, llvm_home, rt_home):
            if not req.exists():
                if require_tools:
                    raise AssertionError(f"missing bootstrapped tool {req} on Windows-capable host")
                raise unittest.SkipTest(f"missing bootstrapped tool {req}")

        proj = tmp / "proj"
        proj.mkdir()
        sdk_posix = ROOT.as_posix()
        fix_posix = (ROOT / "tests/fixtures").as_posix()
        (proj / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.28)\n"
            "project(CxxRttiProbe C CXX)\n"
            f'include("{sdk_posix}/cmake/ImpossibleSDK.cmake")\n'
            f'add_library(cxx_rtti_part_b STATIC "{fix_posix}/cxx_rtti_part.cpp")\n'
            "target_link_libraries(cxx_rtti_part_b PUBLIC ImpossibleCxx)\n"
            f'add_library(cxx_rtti_part_a STATIC "{fix_posix}/cxx_rtti_part_a.cpp")\n'
            "target_link_libraries(cxx_rtti_part_a PUBLIC cxx_rtti_part_b ImpossibleCxx)\n"
            f'add_executable(cxx_rtti "{fix_posix}/cxx_rtti.cpp")\n'
            "target_link_libraries(cxx_rtti PRIVATE cxx_rtti_part_a cxx_rtti_part_b ImpossibleCxx)\n"
            "target_link_options(cxx_rtti PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console "
            "-Wl,--wrap=im_alloc -Wl,--wrap=im_free -Wl,--gc-sections -Wl,--no-insert-timestamp "
            "-Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va)\n",
            encoding="utf-8",
        )
        out_dir = tmp / "build"
        rc, out, err = cls._run_kill_tree(
            [str(cmake), "-S", str(proj), "-B", str(out_dir), "-G", "Ninja",
             f"-DCMAKE_MAKE_PROGRAM={ninja}",
             f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
             f"-DIMPOSSIBLE_LLVM={llvm_home}",
             f"-DIMPOSSIBLE_LLVM_RUNTIMES={rt_home}",
             f"-DPython3_EXECUTABLE={sys.executable}",
             "-DCMAKE_BUILD_TYPE=Release"],
            timeout=120,
        )
        if rc != 0:
            raise AssertionError(err + out)
        rc, out, err = cls._run_kill_tree([str(cmake), "--build", str(out_dir), "--target", "cxx_rtti"], timeout=300)
        if rc != 0:
            raise AssertionError(err + out)
        exe = out_dir / "cxx_rtti.exe"
        raw = bytearray(exe.read_bytes())
        pe_off = struct.unpack_from("<I", raw, 0x3C)[0]
        exc_dir_off = pe_off + 24 + 112 + 3 * 8
        pdata_rva, pdata_sz = struct.unpack_from("<II", raw, exc_dir_off)
        struct.pack_into("<II", raw, exc_dir_off, 0, 0)
        bad_exe = out_dir / "cxx_rtti_no_pdata.exe"
        bad_exe.write_bytes(raw)
        bad_exe.chmod(0o755)
        return exe, bad_exe, pdata_rva, pdata_sz

    def test_cxx_exceptions_rtti_two_static_parts_build_and_tier0_imports(self):
        with tempfile.TemporaryDirectory(prefix="cxx_rtti_bld_") as td:
            exe, bad_exe, pdata_rva, pdata_sz = self._build_cxx_rtti_fixture(Path(td))
            self.assertTrue(exe.is_file(), f"missing {exe}")
            self.assertTrue(bad_exe.is_file(), f"missing {bad_exe}")
            self.assertGreater(pdata_rva, 0, "expected non-zero PE .pdata Exception Directory")
            self.assertGreaterEqual(pdata_sz, 12, "expected non-empty PE .pdata Exception Directory")
            imp = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(imp.returncode, 0, imp.stderr + imp.stdout)

    def test_cxx_exceptions_rtti_emutls_1000_threads_and_pdata_causal_failure_on_windows(self):
        if not CxxLibc._can_run_win_exe():
            self.skipTest("requires Windows execution host to run cxx_rtti.exe and its .pdata mutant")
        with tempfile.TemporaryDirectory(prefix="cxx_rtti_run_") as td:
            exe, bad_exe, _, _ = self._build_cxx_rtti_fixture(Path(td), require_tools=True)
            # 1) Full intact fixture: 3-frame throw, cross-part RTTI, TLS isolation, LIFO 2-object dtors,
            #    notify_all_at_thread_exit ordering before join(), and 1,000-thread per-ID zero-leak.
            rc, out, err = self._run_kill_tree([str(exe)], timeout=120)
            self.assertEqual(rc, 0, f"cxx_rtti.exe failed rc={rc}: {err}{out}")
            self.assertIn("cxx_rtti: OK", out)

            # 2) Intact throw-only probe succeeds.
            rc, out, err = self._run_kill_tree([str(exe), "--throw-only"], timeout=60)
            self.assertEqual(rc, 0, f"cxx_rtti.exe --throw-only failed rc={rc}: {err}{out}")
            self.assertIn("cxx_rtti_throw: OK", out)

            # 3) Causal negative probe: zeroing PE .pdata/.xdata Exception Directory breaks SEH unwinding.
            rc_bad, out_bad, err_bad = self._run_kill_tree([str(bad_exe), "--throw-only"], timeout=60)
            self.assertNotEqual(rc_bad, 0, f"cxx_rtti_no_pdata.exe unexpectedly caught exception: {out_bad}{err_bad}")
            self.assertNotIn("cxx_rtti_throw: OK", out_bad)

    def test_native_tls_directory_refused_by_check_imports(self):
        import check_imports
        cc = LLVM / f"x86_64-w64-mingw32-clang{EXE}"
        cxx = LLVM / f"x86_64-w64-mingw32-clang++{EXE}"
        if not (cc.is_file() and cxx.is_file()):
            self.skipTest(f"missing pinned LLVM compiler in {LLVM}")

        with tempfile.TemporaryDirectory(prefix="cxx_native_tls_") as td:
            tmp = Path(td)
            # Minimal PE64 _tls_used (IMAGE_TLS_DIRECTORY64) + _tls_index so native TLS links cleanly with -nostdlib.
            tls_dir_c = tmp / "tls_dir.c"
            tls_dir_c.write_text(
                "#include <stdint.h>\n"
                "uint32_t _tls_index = 0;\n"
                "__attribute__((section(\".tls$AAA\"))) static char tls_start = 0;\n"
                "__attribute__((section(\".tls$ZZZ\"))) static char tls_end = 0;\n"
                "typedef struct {\n"
                "    uintptr_t start; uintptr_t end; uintptr_t index;\n"
                "    uintptr_t callbacks; uint32_t zero_fill; uint32_t chars;\n"
                "} im_tls_dir64;\n"
                "__attribute__((used, section(\".rdata$T\"))) const im_tls_dir64 _tls_used = {\n"
                "    (uintptr_t)&tls_start, (uintptr_t)&tls_end, (uintptr_t)&_tls_index, 0, 0, 0\n"
                "};\n",
                encoding="utf-8",
            )
            main_cpp = tmp / "main.cpp"
            main_cpp.write_text(
                "thread_local int g_native_tls = 7;\n"
                "extern \"C\" int im_main(void) {\n"
                "    g_native_tls += 5;\n"
                "    return g_native_tls == 12 ? 0 : 1;\n"
                "}\n",
                encoding="utf-8",
            )
            tls_obj = tmp / "tls_dir.o"
            start_obj = tmp / "start.o"
            for src_c, out_o in ((tls_dir_c, tls_obj), (ROOT / "src/start.c", start_obj)):
                rc, out, err = self._run_kill_tree(
                    [str(cc), "-std=c23", "-O2", "-ffreestanding", "-fno-stack-protector",
                     f"-I{ROOT / 'include'}", "-c", str(src_c), "-o", str(out_o)],
                    timeout=60,
                )
                self.assertEqual(rc, 0, f"failed compiling {src_c}: {err}{out}")
            exe = tmp / "native_tls.exe"
            rc, out, err = self._run_kill_tree(
                [str(cxx), "-std=c++23", "-O2", "-fno-emulated-tls", "-fno-exceptions", "-fno-rtti",
                 "-fno-stack-protector", "-ffreestanding",
                 f"-I{ROOT / 'include'}",
                 str(main_cpp), str(tls_obj), str(start_obj),
                 "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 "-lkernel32", "-o", str(exe)],
                timeout=60,
            )
            self.assertEqual(rc, 0, f"native TLS fixture failed to link: {err}{out}")
            self.assertTrue(exe.is_file())
            probs = check_imports.problems(exe.read_bytes(), tier=0)
            self.assertEqual(probs, ["uses thread-local storage"], f"unexpected import problems: {probs}")
            chk = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertNotEqual(chk.returncode, 0)
            self.assertIn("uses thread-local storage", chk.stderr)


class CxxLifecycle(unittest.TestCase):
    """D09 T01 §7: .ctors/.CRT$XCU constructors, TLS-before-static teardown, atexit/__cxa_atexit/__cxa_finalize, exit/_Exit/terminate."""

    @classmethod
    def _build_lifecycle_fixture(cls, tmp, early_dtor_mutant=False, require_tools=False):
        import bootstrap as boot
        cmake = boot.home(next(p for p in boot.components() if p["name"] == "cmake")) / "bin" / f"cmake{EXE}"
        ninja = boot.home(next(p for p in boot.components() if p["name"] == "ninja")) / f"ninja{EXE}"
        llvm_home = boot.home(next(p for p in boot.components() if p["name"] == "llvm-mingw"))
        rt_home = boot.home(next(p for p in boot.sources() if p["name"] == "llvm-runtimes"))
        for req in (cmake, ninja, llvm_home, rt_home):
            if not req.exists():
                if require_tools:
                    raise AssertionError(f"missing bootstrapped tool {req} on Windows-capable host")
                raise unittest.SkipTest(f"missing bootstrapped tool {req}")

        proj = tmp / "proj"
        proj.mkdir(parents=True)
        sdk_posix = ROOT.as_posix()
        fix_posix = (ROOT / "tests/fixtures").as_posix()
        extra_start = ""
        extra_cmake = ""
        if early_dtor_mutant:
            # Causal §7 mutant: run destructors BEFORE im_main in a disposable copy of start.c.
            mut_start = proj / "start_early_dtor.c"
            orig_start = (ROOT / "src/start.c").read_text(encoding="utf-8")
            mut_text = orig_start.replace(
                "    im_run_constructors();\n    int code = im_main();\n    __im_run_normal_exit();\n",
                "    im_run_constructors();\n    __im_run_normal_exit();\n    int code = im_main();\n",
            )
            assert mut_text != orig_start, "failed to mutate start.c for early-destructor checkpoint"
            mut_start.write_text(mut_text, encoding="utf-8")
            extra_start = f' "{mut_start.as_posix()}"'
            extra_cmake = (
                f'set_source_files_properties("{mut_start.as_posix()}" PROPERTIES '
                'COMPILE_OPTIONS "-include;${CMAKE_BINARY_DIR}/generated/im_private.h" '
                'OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/generated/im_private.h")\n'
                "add_dependencies(cxx_lifecycle ImpossibleWinImportsGen)\n"
                'set_target_properties(cxx_lifecycle PROPERTIES RULE_LAUNCH_LINK "")\n'
            )

        (proj / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.28)\n"
            "project(CxxLifecycleProbe C CXX)\n"
            f'include("{sdk_posix}/cmake/ImpossibleSDK.cmake")\n'
            f'add_executable(cxx_lifecycle "{fix_posix}/cxx_lifecycle.cpp" '
            f'"{fix_posix}/cxx_lifecycle_tu1.cpp" "{fix_posix}/cxx_lifecycle_tu2.cpp"{extra_start})\n'
            f"{extra_cmake}"
            "target_compile_definitions(cxx_lifecycle PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX WINVER=0x0A00 _WIN32_WINNT=0x0A00)\n"
            "target_link_libraries(cxx_lifecycle PRIVATE ImpossibleCxx)\n"
            "target_link_options(cxx_lifecycle PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console "
            "-Wl,--wrap=im_alloc -Wl,--wrap=im_free -Wl,--gc-sections -Wl,--no-insert-timestamp "
            "-Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va)\n",
            encoding="utf-8",
        )
        out_dir = tmp / "build"
        rc, out, err = CxxExceptionsTlsRtti._run_kill_tree(
            [str(cmake), "-S", str(proj), "-B", str(out_dir), "-G", "Ninja",
             f"-DCMAKE_MAKE_PROGRAM={ninja}",
             f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
             f"-DIMPOSSIBLE_LLVM={llvm_home}",
             f"-DIMPOSSIBLE_LLVM_RUNTIMES={rt_home}",
             f"-DPython3_EXECUTABLE={sys.executable}",
             "-DCMAKE_BUILD_TYPE=Release"],
            timeout=120,
        )
        if rc != 0:
            raise AssertionError(err + out)
        rc, out, err = CxxExceptionsTlsRtti._run_kill_tree(
            [str(cmake), "--build", str(out_dir), "--target", "cxx_lifecycle"], timeout=300
        )
        if rc != 0:
            raise AssertionError(err + out)
        return out_dir / "cxx_lifecycle.exe"

    @staticmethod
    def _expected_normal_trace():
        lines = ["STATIC_CTOR", "IM_MAIN_START", "IM_MAIN_END", "TLS_DTOR_BEFORE_STATIC"]
        for i in range(63, 30, -1):
            lines.append(f"ATEXIT:{i}")
        lines.append("ATEXIT:999")  # Nested registration inside handler 31 runs immediately next (LIFO).
        for i in range(30, -1, -1):
            lines.append(f"ATEXIT:{i}")
        lines.append("STATIC_DTOR")
        return lines

    def test_c_samples_import_tables_unchanged(self):
        import check_imports
        built = ROOT / "build" / ("windows" if os.name == "nt" else "linux")
        hc = built / "hello-console.exe"
        hw = built / "hello-window.exe"
        if not (hc.is_file() and hw.is_file()):
            self.skipTest("requires built hello-console.exe and hello-window.exe")
        self.assertEqual(check_imports.problems(hc.read_bytes(), tier=0), [])
        self.assertEqual(check_imports.problems(hw.read_bytes(), tier=1), [])
        hc_imps = sorted(set(check_imports.Image(hc.read_bytes()).imports()))
        hw_imps = sorted(set(check_imports.Image(hw.read_bytes()).imports()))
        want_hc = [
            ("kernel32.dll", "ExitProcess"),
            ("kernel32.dll", "GetConsoleMode"),
            ("kernel32.dll", "GetStdHandle"),
            ("kernel32.dll", "WriteConsoleW"),
            ("kernel32.dll", "WriteFile"),
        ]
        want_hw = [
            ("gdi32.dll", "SetDIBitsToDevice"),
            ("kernel32.dll", "CloseHandle"),
            ("kernel32.dll", "CreateFileW"),
            ("kernel32.dll", "ExitProcess"),
            ("kernel32.dll", "FindClose"),
            ("kernel32.dll", "FindFirstFileW"),
            ("kernel32.dll", "FindNextFileW"),
            ("kernel32.dll", "GetCommandLineW"),
            ("kernel32.dll", "GetCurrentThreadId"),
            ("kernel32.dll", "GetEnvironmentVariableW"),
            ("kernel32.dll", "GetFileAttributesW"),
            ("kernel32.dll", "GetFileSizeEx"),
            ("kernel32.dll", "GetLastError"),
            ("kernel32.dll", "GetModuleFileNameW"),
            ("kernel32.dll", "GetModuleHandleW"),
            ("kernel32.dll", "GetProcAddress"),
            ("kernel32.dll", "GetProcessHeap"),
            ("kernel32.dll", "HeapAlloc"),
            ("kernel32.dll", "HeapFree"),
            ("kernel32.dll", "HeapReAlloc"),
            ("kernel32.dll", "LoadLibraryW"),
            ("kernel32.dll", "QueryPerformanceCounter"),
            ("kernel32.dll", "QueryPerformanceFrequency"),
            ("kernel32.dll", "ReadFile"),
            ("kernel32.dll", "VirtualAlloc"),
            ("kernel32.dll", "VirtualFree"),
            ("user32.dll", "AdjustWindowRectExForDpi"),
            ("user32.dll", "BeginPaint"),
            ("user32.dll", "ClientToScreen"),
            ("user32.dll", "CreateWindowExW"),
            ("user32.dll", "DefWindowProcW"),
            ("user32.dll", "DestroyIcon"),
            ("user32.dll", "DestroyWindow"),
            ("user32.dll", "DispatchMessageW"),
            ("user32.dll", "EndPaint"),
            ("user32.dll", "EnumDisplayMonitors"),
            ("user32.dll", "GetActiveWindow"),
            ("user32.dll", "GetCaretBlinkTime"),
            ("user32.dll", "GetClientRect"),
            ("user32.dll", "GetDoubleClickTime"),
            ("user32.dll", "GetDpiForWindow"),
            ("user32.dll", "GetKeyState"),
            ("user32.dll", "GetMessageExtraInfo"),
            ("user32.dll", "GetMessageW"),
            ("user32.dll", "GetMonitorInfoW"),
            ("user32.dll", "GetPointerInfo"),
            ("user32.dll", "GetPointerPenInfo"),
            ("user32.dll", "GetPointerTouchInfo"),
            ("user32.dll", "GetPointerType"),
            ("user32.dll", "GetWindowLongPtrW"),
            ("user32.dll", "GetWindowRect"),
            ("user32.dll", "InvalidateRect"),
            ("user32.dll", "KillTimer"),
            ("user32.dll", "LoadCursorW"),
            ("user32.dll", "MonitorFromWindow"),
            ("user32.dll", "PeekMessageW"),
            ("user32.dll", "PostMessageW"),
            ("user32.dll", "PostQuitMessage"),
            ("user32.dll", "RegisterClassExW"),
            ("user32.dll", "ReleaseCapture"),
            ("user32.dll", "ScreenToClient"),
            ("user32.dll", "SetCapture"),
            ("user32.dll", "SetCursor"),
            ("user32.dll", "SetTimer"),
            ("user32.dll", "SetWindowLongPtrW"),
            ("user32.dll", "SetWindowPos"),
            ("user32.dll", "ShowWindow"),
            ("user32.dll", "SystemParametersInfoW"),
            ("user32.dll", "TrackMouseEvent"),
            ("user32.dll", "TranslateMessage"),
        ]
        self.assertEqual(hc_imps, want_hc)
        self.assertEqual(hw_imps, want_hw)

    def test_cxx_lifecycle_build_and_tier0_imports(self):
        with tempfile.TemporaryDirectory(prefix="cxx_lc_bld_") as td:
            exe = self._build_lifecycle_fixture(Path(td))
            self.assertTrue(exe.is_file())
            imp = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(exe), "--tier", "0"],
                                 capture_output=True, text=True, timeout=60)
            self.assertEqual(imp.returncode, 0, imp.stderr + imp.stdout)

    def test_cxx_lifecycle_constructors_atexit_exit_terminate_and_early_dtor_mutant_on_windows(self):
        if not CxxLibc._can_run_win_exe():
            self.skipTest("requires Windows execution host to run cxx_lifecycle.exe")
        want_trace = self._expected_normal_trace()

        def run_in_dir(exe_path, args, work_dir):
            res = private_desktop.run(
                [str(exe_path), *args],
                cwd=str(work_dir),
                capture_output=True,
                text=True,
                timeout=60,
            )
            return res.returncode, res.stdout, res.stderr

        with tempfile.TemporaryDirectory(prefix="cxx_lc_run_") as td:
            root_td = Path(td)
            exe = self._build_lifecycle_fixture(root_td / "ok", require_tools=True)

            # 1) Normal return from im_main with distinct status 7 + full ordered trace.
            d_ret = root_td / "run_ret"
            d_ret.mkdir()
            rc, out, err = run_in_dir(exe, [], d_ret)
            self.assertEqual(rc, 7, f"expected return code 7, got {rc}: {err}{out}")
            got_ret = (d_ret / "lifecycle.log").read_text(encoding="utf-8").splitlines()
            self.assertEqual(got_ret, want_trace)

            # 2) std::exit(9) runs the exact same normal cleanup path and exits 9.
            d_exit = root_td / "run_exit"
            d_exit.mkdir()
            rc, out, err = run_in_dir(exe, ["--std-exit"], d_exit)
            self.assertEqual(rc, 9, f"expected std::exit(9), got {rc}: {err}{out}")
            got_exit = (d_exit / "lifecycle.log").read_text(encoding="utf-8").splitlines()
            self.assertEqual(got_exit, want_trace)

            # 3) std::_Exit(11) skips TLS destructors (including Windows FLS shutdown callbacks), atexit, and static destructors.
            d_quick = root_td / "run_quick"
            d_quick.mkdir()
            rc, out, err = run_in_dir(exe, ["--quick-exit"], d_quick)
            self.assertEqual(rc, 11, f"expected std::_Exit(11), got {rc}: {err}{out}")
            got_quick = (d_quick / "lifecycle.log").read_text(encoding="utf-8").splitlines()
            self.assertEqual(got_quick, ["STATIC_CTOR", "IM_MAIN_START", "PRE_QUICK_EXIT"])
            self.assertFalse((d_quick / "quick_tls_bug.log").exists(),
                             "std::_Exit(11) allowed Windows FLS callback to run user thread_local destructor")

            # 4) std::terminate() after positive pre-call marker exits non-zero without live-frame or atexit cleanup.
            d_term = root_td / "run_term"
            d_term.mkdir()
            rc, out, err = run_in_dir(exe, ["--terminate"], d_term)
            self.assertNotEqual(rc, 0, "std::terminate() unexpectedly exited 0")
            got_term = (d_term / "lifecycle.log").read_text(encoding="utf-8").splitlines()
            self.assertEqual(got_term, ["STATIC_CTOR", "IM_MAIN_START", "PRE_TERMINATE"])

            # 5) Causal negative checkpoint: mutating start.c to run destructors BEFORE im_main
            #    still reaches im_main (rc == 7 and im_main_ran.log exists) but breaks the trace order.
            mut_exe = self._build_lifecycle_fixture(root_td / "mut", early_dtor_mutant=True, require_tools=True)
            d_mut = root_td / "run_mut"
            d_mut.mkdir()
            rc_mut, out_mut, err_mut = run_in_dir(mut_exe, [], d_mut)
            self.assertEqual(rc_mut, 7, f"early-destructor mutant should still reach im_main: rc={rc_mut} {err_mut}{out_mut}")
            self.assertTrue((d_mut / "im_main_ran.log").is_file(), "early-destructor mutant did not reach im_main")
            mut_log = (d_mut / "lifecycle.log").read_text(encoding="utf-8").splitlines()
            self.assertNotEqual(mut_log, want_trace, "early-destructor mutant unexpectedly produced valid trace")
            self.assertIn("STATIC_DTOR", mut_log)
            self.assertNotIn("IM_MAIN_START", mut_log[:mut_log.index("STATIC_DTOR")])

            # 6) TLS-only normal exit (zero static destructors, zero atexit registrations):
            #    both im_main return and std::exit must run the exiting thread's thread_local destructor.
            import bootstrap as boot
            cmake = boot.home(next(p for p in boot.components() if p["name"] == "cmake")) / "bin" / f"cmake{EXE}"
            ninja = boot.home(next(p for p in boot.components() if p["name"] == "ninja")) / f"ninja{EXE}"
            llvm_home = boot.home(next(p for p in boot.components() if p["name"] == "llvm-mingw"))
            rt_home = boot.home(next(p for p in boot.sources() if p["name"] == "llvm-runtimes"))
            tls_proj = root_td / "tls_only" / "proj"
            tls_proj.mkdir(parents=True)
            sdk_posix = ROOT.as_posix()
            (tls_proj / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.28)\n"
                "project(CxxTlsOnly C CXX)\n"
                f'include("{sdk_posix}/cmake/ImpossibleSDK.cmake")\n'
                f'add_executable(cxx_tls_only "{sdk_posix}/tests/fixtures/cxx_tls_only.cpp")\n'
                "target_link_libraries(cxx_tls_only PRIVATE ImpossibleCxx)\n"
                "target_link_options(cxx_tls_only PRIVATE -nostdlib -Wl,--entry=impossible_start -Wl,--subsystem,console "
                "-Wl,--gc-sections -Wl,--no-insert-timestamp -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va)\n",
                encoding="utf-8",
            )
            tls_out = root_td / "tls_only" / "build"
            rc, out, err = CxxExceptionsTlsRtti._run_kill_tree(
                [str(cmake), "-S", str(tls_proj), "-B", str(tls_out), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja}",
                 f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={llvm_home}",
                 f"-DIMPOSSIBLE_LLVM_RUNTIMES={rt_home}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 "-DCMAKE_BUILD_TYPE=Release"],
                timeout=120,
            )
            self.assertEqual(rc, 0, err + out)
            rc, out, err = CxxExceptionsTlsRtti._run_kill_tree(
                [str(cmake), "--build", str(tls_out), "--target", "cxx_tls_only"], timeout=300
            )
            self.assertEqual(rc, 0, err + out)
            tls_exe = tls_out / "cxx_tls_only.exe"
            for mode_name, args, want_rc in (("ret", [], 3), ("exit", ["--std-exit"], 5)):
                d_to = root_td / f"run_tls_only_{mode_name}"
                d_to.mkdir()
                rc_to, out_to, err_to = run_in_dir(tls_exe, args, d_to)
                self.assertEqual(rc_to, want_rc, f"tls_only {mode_name} rc={rc_to}: {err_to}{out_to}")
                self.assertEqual((d_to / "tls_only.log").read_text(encoding="utf-8").strip(), "TLS_ONLY_OK")


class PrivateNameBoundary(unittest.TestCase):
    """D09 T02 §8: private im$ symbols are permitted only in the declared Windows layer."""

    def test_windows_layer_manifest_validation(self):
        import check_parts
        import shutil
        with tempfile.TemporaryDirectory(prefix="wl_check_") as td:
            fake = Path(td)
            shutil.copy2(ROOT / "parts.json", fake / "parts.json")
            shutil.copytree(ROOT / "parts", fake / "parts")
            shutil.copytree(ROOT / "ui", fake / "ui")
            shutil.copytree(ROOT / "include", fake / "include")
            shutil.copytree(ROOT / "src", fake / "src")
            shutil.copytree(ROOT / "licenses", fake / "licenses")
            shutil.copytree(ROOT / "abi", fake / "abi")
            tc_hdr = fake / "build/llvm-runtimes/libcxx/src/include/to_chars_floating_point.h"
            tc_hdr.parent.mkdir(parents=True, exist_ok=True)
            tc_hdr.write_text("// stub\n", encoding="utf-8")

            # Production manifest passes.
            check_parts.check_parts(fake / "parts.json")

            orig = json.loads((fake / "parts.json").read_text(encoding="utf-8"))

            def _expect_err(mut_doc, pattern):
                (fake / "parts.json").write_text(json.dumps(mut_doc), encoding="utf-8")
                with self.assertRaisesRegex(check_parts.PartsError, pattern):
                    check_parts.check_parts(fake / "parts.json")

            # Missing windows_layer when src/ exists.
            d = dict(orig)
            d.pop("windows_layer", None)
            _expect_err(d, "windows_layer.*non-empty list")

            # Empty windows_layer.
            _expect_err({**orig, "windows_layer": []}, "windows_layer.*non-empty list")

            # Nonexistent file.
            _expect_err({**orig, "windows_layer": [*orig["windows_layer"], "src/does_not_exist.c"]}, "does not exist")

            # Duplicate entry.
            _expect_err({**orig, "windows_layer": [*orig["windows_layer"], orig["windows_layer"][0]]}, "duplicate windows_layer")

            # Path traversal.
            _expect_err({**orig, "windows_layer": ["../outside.c"]}, "invalid relative path|normalized relative path|escapes|traversal")

            # Symlink leaf and symlinked parent directory (on POSIX).
            if os.name != "nt":
                sym = fake / "src" / "sym_start.c"
                sym.symlink_to(fake / "src" / "start.c")
                _expect_err({**orig, "windows_layer": [*orig["windows_layer"], "src/sym_start.c"]}, "symlink")
                sym.unlink()
                sym_dir = fake / "src_link"
                sym_dir.symlink_to(fake / "src")
                _expect_err({**orig, "windows_layer": [*orig["windows_layer"], "src_link/start.c"]}, "symlink")
                sym_dir.unlink()

            # Candidate manifest file passed alongside a valid parts.json must validate the candidate, not parts.json.
            (fake / "parts.json").write_text(json.dumps(orig), encoding="utf-8")
            alt_manifest = fake / "alt_parts.json"
            alt_manifest.write_text(json.dumps({**orig, "windows_layer": [*orig["windows_layer"], "src/not-present.c"]}), encoding="utf-8")
            with self.assertRaisesRegex(check_parts.PartsError, "not-present\\.c.*does not exist"):
                check_parts.load_manifest(alt_manifest)
            alt_manifest.unlink()

            # Invalid windows_sources entry in runtime_sources.json caught by check_cxx_needs.
            (fake / "parts.json").write_text(json.dumps(orig), encoding="utf-8")
            shutil.copytree(ROOT / "tools", fake / "tools", ignore=shutil.ignore_patterns("__pycache__", "node_modules", "build"))
            shutil.copy2(ROOT / "toolchain.json", fake / "toolchain.json")
            shutil.rmtree(fake / "build/llvm-runtimes")
            rt_spec = fake / "parts/cxx/runtime_sources.json"
            rt_doc = json.loads(rt_spec.read_text(encoding="utf-8"))
            rt_doc["windows_sources"].append("libcxx/src/no_such_win_file.cpp")
            rt_doc["windows_sources_sha256"]["libcxx/src/no_such_win_file.cpp"] = "0" * 64
            rt_spec.write_text(json.dumps(rt_doc), encoding="utf-8")
            with self.assertRaisesRegex(check_parts.PartsError, "windows_sources.*does not exist"):
                check_parts.check_cxx_needs(fake)

    def test_planted_private_symbol_refused_in_library_object_spoof_and_final_link(self):
        import bootstrap
        import shutil

        part = {p["name"]: p for p in bootstrap.components()}
        exe_suf = ".exe" if os.name == "nt" else ""
        llvm_home = bootstrap.home(part["llvm-mingw"])
        cc = llvm_home / "bin" / f"x86_64-w64-mingw32-clang{exe_suf}"
        nm = llvm_home / "bin" / f"llvm-nm{exe_suf}"
        cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
        ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])
        clean_env = {k: v for k, v in os.environ.items()
                     if k not in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS", "CMAKE_TOOLCHAIN_FILE")}

        def _run_cmd(argv, timeout=180):
            return CxxExceptionsTlsRtti._run_kill_tree(argv, timeout=timeout, env=clean_env)

        def _cfg_and_build(src_dir, out_dir, sdk_dir=ROOT, runtimes_dir=None):
            cfg_cmd = [
                cmake_exe, "-S", str(src_dir), "-B", str(out_dir), "-G", "Ninja",
                f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                f"-DCMAKE_TOOLCHAIN_FILE={sdk_dir / 'cmake/toolchain.cmake'}",
                f"-DIMPOSSIBLE_LLVM={llvm_home}",
                f"-DIMPOSSIBLE_SDK_DIR={sdk_dir}",
                f"-DPython3_EXECUTABLE={sys.executable}",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_C_FLAGS=", "-DCMAKE_CXX_FLAGS=", "-DCMAKE_EXE_LINKER_FLAGS=",
                "-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG", "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG",
            ]
            if runtimes_dir is not None:
                cfg_cmd.append(f"-DIMPOSSIBLE_LLVM_RUNTIMES={runtimes_dir}")
            rc, o, e = _run_cmd(cfg_cmd, timeout=180)
            if rc != 0:
                return rc, o + e
            rc2, o2, e2 = _run_cmd([cmake_exe, "--build", str(out_dir)], timeout=180)
            return rc2, o + e + o2 + e2

        def _assert_priv_diag(log_text, obj_sub, sym_sub, label):
            lc_lines = [line for line in log_text.splitlines() if "link_check:" in line]
            self.assertTrue(
                any(obj_sub in line and sym_sub in line and "Windows layer" in line for line in lc_lines),
                f"{label}: expected link_check private-name diagnostic with {obj_sub!r} and {sym_sub!r}, got:\n"
                + "\n".join(lc_lines) + f"\nfull:\n{log_text}",
            )
            self.assertNotIn("ld.lld: error: undefined symbol", log_text, f"{label}: must fail in link_check, not ld.lld")

        with tempfile.TemporaryDirectory(prefix="priv_sym_") as td:
            work = Path(td)

            # 1) Planted static library compiled against generated/im_private.h fails with private-name diagnostic.
            lib_app = work / "planted_lib"
            lib_app.mkdir()
            (lib_app / "evil.c").write_text(
                "#include <windows.h>\n"
                "unsigned long evil_pid(void) { return (unsigned long)GetLastError(); }\n",
                encoding="utf-8",
            )
            (lib_app / "main.c").write_text(
                "extern unsigned long evil_pid(void);\n"
                "int im_main(void) { return evil_pid() == 0 ? 0 : 0; }\n",
                encoding="utf-8",
            )
            (lib_app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(PlantedLib LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "add_library(evil STATIC evil.c)\n"
                'set_source_files_properties(evil.c PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_BINARY_DIR}/generated/im_private.h" OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/generated/im_private.h")\n'
                "add_dependencies(evil ImpossibleWinImportsGen)\n"
                "impossible_add_program(planted-lib CONSOLE TIER 0 SOURCES main.c)\n"
                "target_link_libraries(planted-lib PRIVATE evil)\n",
                encoding="utf-8",
            )
            rc1, log1 = _cfg_and_build(lib_app, work / "out_lib")
            self.assertNotEqual(rc1, 0, "planted library referencing im$ must fail")
            _assert_priv_diag(log1, "evil.c.obj", "im$GetLastError", "planted_lib")

            # 2) Direct planted object + source-root spoofing (app/sdk/src/start.c) fails; trim$helper passes.
            spoof_app = work / "spoof_app"
            (spoof_app / "sdk" / "src").mkdir(parents=True)
            (spoof_app / "sdk" / "src" / "start.c").write_text(
                "#include <windows.h>\n"
                "unsigned long spoof_err(void) { return (unsigned long)GetLastError(); }\n",
                encoding="utf-8",
            )
            (spoof_app / "main.c").write_text(
                "extern unsigned long spoof_err(void);\n"
                "int im_main(void) { return (int)spoof_err(); }\n",
                encoding="utf-8",
            )
            (spoof_app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(SpoofApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(spoof-app CONSOLE TIER 0 SOURCES main.c sdk/src/start.c)\n"
                'set_source_files_properties(sdk/src/start.c PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_BINARY_DIR}/generated/im_private.h" OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/generated/im_private.h")\n'
                "add_dependencies(spoof-app ImpossibleWinImportsGen)\n",
                encoding="utf-8",
            )
            rc2, log2 = _cfg_and_build(spoof_app, work / "out_spoof")
            self.assertNotEqual(rc2, 0, "app/sdk/src/start.c must NOT inherit SDK Windows-layer exemption")
            _assert_priv_diag(log2, "start.c.obj", "im$GetLastError", "spoof_sdk_path")

            # Unrelated substring symbol (trim$helper) is NOT rejected as a private name.
            ok_sub = work / "ok_substr"
            ok_sub.mkdir()
            (ok_sub / "helper.c").write_text('int trim_impl(void) __asm__("trim$helper"); int trim_impl(void) { return 0; }\n', encoding="utf-8")
            (ok_sub / "main.c").write_text('extern int trim_impl(void) __asm__("trim$helper"); int im_main(void) { return trim_impl(); }\n', encoding="utf-8")
            (ok_sub / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(OkSubstr LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(ok-sub CONSOLE TIER 0 SOURCES main.c helper.c)\n",
                encoding="utf-8",
            )
            rc_sub, log_sub = _cfg_and_build(ok_sub, work / "out_ok_sub")
            self.assertEqual(rc_sub, 0, f"trim$helper should not be flagged as private im$:\n{log_sub}")

            # 3) Final-link archive check (including unreferenced member) + incremental policy invalidation.
            mini_sdk = work / "mini_sdk"
            mini_sdk.mkdir()
            skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
            for dname in ("abi", "cmake", "include", "src", "ui", "parts", "tools", "fonts", "licenses"):
                shutil.copytree(ROOT / dname, mini_sdk / dname, ignore=skip)
            shutil.copy2(ROOT / "parts.json", mini_sdk / "parts.json")
            shutil.copy2(ROOT / "toolchain.json", mini_sdk / "toolchain.json")
            extra_win = mini_sdk / "src" / "extra_win_probe.c"
            extra_win.write_text(
                "#include <windows.h>\n"
                "unsigned long unreferenced_win_probe(void) { return (unsigned long)GetLastError(); }\n",
                encoding="utf-8",
            )
            parts_doc = json.loads((mini_sdk / "parts.json").read_text(encoding="utf-8"))
            parts_doc["windows_layer"].append("src/extra_win_probe.c")
            (mini_sdk / "parts.json").write_text(json.dumps(parts_doc, indent=2) + "\n", encoding="utf-8")

            inc_app = work / "inc_policy"
            inc_app.mkdir()
            (inc_app / "clean.c").write_text("int clean_val(void) { return 0; }\n", encoding="utf-8")
            (inc_app / "main.c").write_text("extern int clean_val(void); int im_main(void) { return clean_val(); }\n", encoding="utf-8")
            (inc_app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(IncPolicy LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                f'add_library(mixed_wl STATIC clean.c "{extra_win.as_posix()}")\n'
                f'set_source_files_properties("{extra_win.as_posix()}" PROPERTIES COMPILE_OPTIONS "-include;${{CMAKE_BINARY_DIR}}/generated/im_private.h" OBJECT_DEPENDS "${{CMAKE_BINARY_DIR}}/generated/im_private.h")\n'
                "add_dependencies(mixed_wl ImpossibleWinImportsGen)\n"
                "impossible_add_program(inc-policy CONSOLE TIER 0 SOURCES main.c)\n"
                "target_link_libraries(inc-policy PRIVATE mixed_wl)\n",
                encoding="utf-8",
            )
            real_rt = bootstrap.home({s["name"]: s for s in bootstrap.sources()}["llvm-runtimes"])
            out_inc = work / "out_inc"
            rc_a, log_a = _cfg_and_build(inc_app, out_inc, sdk_dir=mini_sdk, runtimes_dir=real_rt)
            self.assertEqual(rc_a, 0, f"expected allowed Windows-layer archive build to succeed:\n{log_a}")

            # Withdraw exemption from parts.json and incrementally rebuild WITHOUT touching C sources.
            parts_doc["windows_layer"].remove("src/extra_win_probe.c")
            (mini_sdk / "parts.json").write_text(json.dumps(parts_doc, indent=2) + "\n", encoding="utf-8")
            rc_b, o_b, e_b = _run_cmd([cmake_exe, "--build", str(out_inc)], timeout=180)
            self.assertNotEqual(rc_b, 0, "withdrawing windows_layer exemption must fail incremental final link")
            _assert_priv_diag(o_b + e_b, "libmixed_wl.a(extra_win_probe.c.obj)", "im$GetLastError", "final_link_archive")

            # Restore exemption and incrementally rebuild -> succeeds.
            parts_doc["windows_layer"].append("src/extra_win_probe.c")
            (mini_sdk / "parts.json").write_text(json.dumps(parts_doc, indent=2) + "\n", encoding="utf-8")
            rc_c, o_c, e_c = _run_cmd([cmake_exe, "--build", str(out_inc)], timeout=180)
            self.assertEqual(rc_c, 0, f"restoring windows_layer exemption must succeed:\n{o_c}{e_c}")

            # 4) Custom-suffix COFF object (.foo), missing llvm-nm, and failing llvm-nm all fail closed.
            import hashlib
            link_check_py = str(ROOT / "tools" / "link_check.py")
            custom_obj = out_inc / "custom_evil.foo"
            evil_src = work / "custom_evil.c"
            evil_src.write_text('#include <windows.h>\nunsigned long cfn(void){return (unsigned long)GetLastError();}\n', encoding="utf-8")
            rc_co, o_co, e_co = CxxExceptionsTlsRtti._run_kill_tree(
                [str(cc), "-c", "-ffreestanding", "-include", str(out_inc / "generated/im_private.h"),
                 str(evil_src), "-o", str(custom_obj)],
                timeout=60,
            )
            self.assertEqual(rc_co, 0, o_co + e_co)
            c_sha = hashlib.sha256(custom_obj.read_bytes()).hexdigest()
            c_key = hashlib.sha256(b"custom_evil.foo").hexdigest()[:24]
            (out_inc / ".objects" / f"{c_key}.json").write_text(
                json.dumps({"real_rel": "custom_evil.foo", "path": "custom_evil.foo",
                            "source": "custom_evil.c", "source_origin": "app", "source_rel": "custom_evil.c",
                            "sha256": c_sha}),
                encoding="utf-8",
            )
            # Remove build.ninja in a copy or test directly without build.ninja pruning.
            custom_bdir = work / "custom_bdir"
            (custom_bdir / ".objects").mkdir(parents=True)
            shutil.copy2(custom_obj, custom_bdir / "custom_evil.foo")
            shutil.copy2(out_inc / ".objects" / f"{c_key}.json", custom_bdir / ".objects" / f"{c_key}.json")
            rc_cf, o_cf, e_cf = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(custom_bdir / ".objects"), "--db", str(custom_bdir / "objects.json"),
                 "--build-dir", str(custom_bdir), "--sdk-dir", str(ROOT), "--nm", str(nm), "--",
                 str(cc), "-nostdlib", str(custom_bdir / "custom_evil.foo"), "-o", str(work / "c.exe")],
                timeout=60,
            )
            self.assertNotEqual(rc_cf, 0)
            _assert_priv_diag(o_cf + e_cf, "custom_evil.foo", "im$GetLastError", "custom_suffix_obj")

            # Missing llvm-nm fails closed naming the input.
            rc_mn, o_mn, e_mn = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(custom_bdir / ".objects"), "--db", str(custom_bdir / "objects.json"),
                 "--build-dir", str(custom_bdir), "--sdk-dir", str(ROOT),
                 "--nm", str(work / "no_such_llvm_nm"), "--",
                 str(cc), "-nostdlib", str(custom_bdir / "custom_evil.foo"), "-o", str(work / "c.exe")],
                timeout=60,
            )
            self.assertNotEqual(rc_mn, 0)
            self.assertIn("custom_evil.foo", o_mn + e_mn)
            self.assertIn("llvm-nm not found", o_mn + e_mn)

            # Failing llvm-nm (exits nonzero) fails closed naming the input.
            bad_nm = work / ("bad_nm.cmd" if os.name == "nt" else "bad_nm.sh")
            if os.name == "nt":
                bad_nm.write_text("@exit /b 7\r\n", encoding="utf-8")
            else:
                bad_nm.write_text("#!/bin/sh\nexit 7\n", encoding="utf-8")
                bad_nm.chmod(0o755)
            rc_fn, o_fn, e_fn = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(custom_bdir / ".objects"), "--db", str(custom_bdir / "objects.json"),
                 "--build-dir", str(custom_bdir), "--sdk-dir", str(ROOT), "--nm", str(bad_nm), "--",
                 str(cc), "-nostdlib", str(custom_bdir / "custom_evil.foo"), "-o", str(work / "c.exe")],
                timeout=60,
            )
            self.assertNotEqual(rc_fn, 0)
            self.assertIn("custom_evil.foo", o_fn + e_fn)
            self.assertIn("llvm-nm failed", o_fn + e_fn)

            # 5) Malformed parts.json ([] and empty windows_layer) fail closed in link_check without uncaught exceptions.
            for bad_payload, expect_msg in (("[]", "JSON object"), ('{"windows_layer": []}', "non-empty list")):
                bad_sdk = work / f"bad_sdk_{len(bad_payload)}"
                bad_sdk.mkdir()
                (bad_sdk / "parts.json").write_text(bad_payload, encoding="utf-8")
                rc_mp, o_mp, e_mp = CxxExceptionsTlsRtti._run_kill_tree(
                    [sys.executable, "-B", link_check_py, "link",
                     "--objects-dir", str(custom_bdir / ".objects"), "--db", str(custom_bdir / "objects.json"),
                     "--build-dir", str(custom_bdir), "--sdk-dir", str(bad_sdk), "--nm", str(nm), "--",
                     str(cc), "-nostdlib", str(custom_bdir / "custom_evil.foo"), "-o", str(work / "c.exe")],
                    timeout=60,
                )
                self.assertNotEqual(rc_mp, 0)
                self.assertIn("link_check:", o_mp + e_mp)
                self.assertIn(expect_msg, o_mp + e_mp)
                self.assertNotIn("Traceback", o_mp + e_mp)

            # 6) Mixed-origin duplicate basenames in one archive (Windows-layer + clean portable) pass by occurrence
            #    order, valid ar r update preserves provenance, and tampered existing archive fails ar r.
            ar_exe = llvm_home / "bin" / f"llvm-ar{exe_suf}"
            dup_bdir = work / "dup_bdir"
            (dup_bdir / ".objects").mkdir(parents=True)
            (dup_bdir / "a").mkdir()
            (dup_bdir / "b").mkdir()
            win_dup_src = mini_sdk / "src" / "extra_win_probe.c"
            port_dup_src = work / "clean_dup.c"
            port_dup_src.write_text("int clean_dup_fn(void) { return 3; }\n", encoding="utf-8")
            win_dup_obj = dup_bdir / "a" / "dup.c.obj"
            port_dup_obj = dup_bdir / "b" / "dup.c.obj"
            for src_f, out_f, extra_f, orig_k, rel_k in (
                (win_dup_src, win_dup_obj, ["-include", str(out_inc / "generated/im_private.h")], "sdk", "src/extra_win_probe.c"),
                (port_dup_src, port_dup_obj, [], "app", "clean_dup.c"),
            ):
                rc_dc, o_dc, e_dc = CxxExceptionsTlsRtti._run_kill_tree(
                    [str(cc), "-c", "-ffreestanding", *extra_f, str(src_f), "-o", str(out_f)], timeout=60,
                )
                self.assertEqual(rc_dc, 0, o_dc + e_dc)
                rel_p = out_f.relative_to(dup_bdir).as_posix()
                rk = hashlib.sha256(rel_p.encode("utf-8")).hexdigest()[:24]
                (dup_bdir / ".objects" / f"{rk}.json").write_text(
                    json.dumps({"real_rel": rel_p, "path": rel_p, "source": rel_k,
                                "source_origin": orig_k, "source_rel": rel_k,
                                "sha256": hashlib.sha256(out_f.read_bytes()).hexdigest()}),
                    encoding="utf-8",
                )
            dup_a = dup_bdir / "libdup.a"
            # Creating an archive with `ar r` and two duplicate-basename inputs from different directories succeeds.
            rc_da, o_da, e_da = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                 "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                 str(ar_exe), "r", str(dup_a), str(win_dup_obj), str(port_dup_obj)],
                timeout=60,
            )
            self.assertEqual(rc_da, 0, o_da + e_da)
            # Valid incremental ar r update succeeds.
            rc_dr, o_dr, e_dr = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                 "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                 str(ar_exe), "r", str(dup_a), str(win_dup_obj)],
                timeout=60,
            )
            self.assertEqual(rc_dr, 0, o_dr + e_dr)
            # Index with llvm-ranlib and verify BOTH receipt and public objects.json retain both members.
            ranlib_exe = llvm_home / "bin" / f"llvm-ranlib{exe_suf}"
            rc_rl, o_rl, e_rl = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                 "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                 str(ranlib_exe), str(dup_a)],
                timeout=60,
            )
            self.assertEqual(rc_rl, 0, o_rl + e_rl)
            dup_db = json.loads((dup_bdir / "objects.json").read_text(encoding="utf-8"))
            dup_src = {e["path"]: e["source"] for e in dup_db["objects"]}["libdup.a"]
            self.assertEqual(dup_src, ["a/dup.c.obj", "b/dup.c.obj"])
            dup_rec_key = hashlib.sha256(b"libdup.a").hexdigest()[:24]
            dup_rec = json.loads((dup_bdir / ".objects" / f"{dup_rec_key}.json").read_text(encoding="utf-8"))
            self.assertEqual([m["logical"] for m in dup_rec["member_provenance"]], ["a/dup.c.obj", "b/dup.c.obj"])
            # Final-link check inspects the archive with duplicate basenames and links cleanly with the 2nd occurrence.
            rc_dl, o_dl, e_dl = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                 "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                 str(cc), "-nostdlib", "-Wl,--entry=clean_dup_fn", "-Wl,--subsystem,console", "-Wl,--gc-sections",
                 str(dup_a), "-o", str(dup_bdir / "dup_ok.exe")],
                timeout=60,
            )
            self.assertEqual(rc_dl, 0, o_dl + e_dl)
            self.assertTrue((dup_bdir / "dup_ok.exe").is_file(), "dup_ok.exe not created on clean duplicate-basename link")
            # Older receipt missing per-member 'logical' is refused on incremental ar r (never silently dropping members).
            dup_rec_old = dict(dup_rec)
            dup_rec_old["member_provenance"] = [
                {k: v for k, v in m.items() if k != "logical"} for m in dup_rec["member_provenance"]
            ]
            (dup_bdir / ".objects" / f"{dup_rec_key}.json").write_text(json.dumps(dup_rec_old), encoding="utf-8")
            rc_old, o_old, e_old = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                 "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                 str(ar_exe), "r", str(dup_a), str(win_dup_obj)],
                timeout=60,
            )
            self.assertNotEqual(rc_old, 0)
            self.assertIn("missing member logical paths", o_old + e_old)
            (dup_bdir / ".objects" / f"{dup_rec_key}.json").write_text(json.dumps(dup_rec), encoding="utf-8")
            # Two consecutive `ar qc` calls against the same archive without intervening rm must NOT duplicate members.
            qc_a = dup_bdir / "libqc_fresh.a"
            for _ in range(2):
                rc_qc, o_qc, e_qc = CxxExceptionsTlsRtti._run_kill_tree(
                    [sys.executable, "-B", link_check_py, "link",
                     "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                     "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                     str(ar_exe), "qc", str(qc_a), str(win_dup_obj), str(port_dup_obj)],
                    timeout=60,
                )
                self.assertEqual(rc_qc, 0, o_qc + e_qc)
            rc_qt, o_qt, e_qt = CxxExceptionsTlsRtti._run_kill_tree([str(ar_exe), "t", str(qc_a)], timeout=60)
            self.assertEqual(rc_qt, 0, o_qt + e_qt)
            self.assertEqual([ln.strip() for ln in o_qt.splitlines() if ln.strip()], ["dup.c.obj", "dup.c.obj"])
            # Tampering with existing archive bytes before ar r fails closed with sha256 mismatch.
            dup_a.write_bytes(dup_a.read_bytes() + b"\0")
            rc_dt, o_dt, e_dt = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                 "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                 str(ar_exe), "r", str(dup_a), str(port_dup_obj)],
                timeout=60,
            )
            self.assertNotEqual(rc_dt, 0)
            self.assertIn("sha256 mismatch", o_dt + e_dt)

            # Archive deletion (ar d) is refused.
            rc_dd, o_dd, e_dd = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(dup_bdir / ".objects"), "--db", str(dup_bdir / "objects.json"),
                 "--build-dir", str(dup_bdir), "--sdk-dir", str(mini_sdk), "--nm", str(nm), "--",
                 str(ar_exe), "d", str(dup_a), "dup.c.obj"],
                timeout=60,
            )
            self.assertNotEqual(rc_dd, 0)
            self.assertIn("unsupported archiver operation", o_dd + e_dd)

            # 7) Runtime provenance pin binding: changing an existing well-formed pin digest in runtime_sources.json
            #    fails incremental shipping rebuild with sha256 mismatch; restoring succeeds.
            rt_spec_mini = mini_sdk / "parts" / "cxx" / "runtime_sources.json"
            orig_rt_text = rt_spec_mini.read_text(encoding="utf-8")
            rt_bad = json.loads(orig_rt_text)
            rt_bad["windows_sources_sha256"]["libcxx/src/atomic.cpp"] = "0" * 64
            rt_spec_mini.write_text(json.dumps(rt_bad, indent=2) + "\n", encoding="utf-8")
            rc_rb, o_rb, e_rb = _run_cmd([cmake_exe, "--build", str(out_inc)], timeout=180)
            self.assertNotEqual(rc_rb, 0, "mismatched well-formed runtime pin must fail incremental shipping link")
            self.assertIn("sha256 mismatch against pinned runtime", o_rb + e_rb)
            rt_spec_mini.write_text(orig_rt_text, encoding="utf-8")
            rc_rr, o_rr, e_rr = _run_cmd([cmake_exe, "--build", str(out_inc)], timeout=180)
            self.assertEqual(rc_rr, 0, f"restoring runtime_sources.json must succeed:\n{o_rr}{e_rr}")

            # Edited runtime source at the exact pinned relative path fails sha256 pin check.
            fake_rt = work / "fake_rt"
            (fake_rt / "libcxx" / "src").mkdir(parents=True)
            (fake_rt / "libunwind" / "src").mkdir(parents=True)
            for rel in json.loads(orig_rt_text)["windows_sources"]:
                shutil.copy2(real_rt / rel, fake_rt / rel)
            # Tamper with one byte of atomic.cpp at the exact same relative path.
            (fake_rt / "libcxx" / "src" / "atomic.cpp").write_text("// tampered\n", encoding="utf-8")
            rc_ft, o_ft, e_ft = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(custom_bdir / ".objects"), "--db", str(custom_bdir / "objects.json"),
                 "--build-dir", str(custom_bdir), "--sdk-dir", str(mini_sdk),
                 "--runtimes-dir", str(fake_rt), "--nm", str(nm), "--",
                 str(cc), "-nostdlib", str(custom_bdir / "custom_evil.foo"), "-o", str(work / "c.exe")],
                timeout=60,
            )
            self.assertNotEqual(rc_ft, 0)
            self.assertIn("sha256 mismatch against pinned runtime", o_ft + e_ft)

            # A runtime object compiled while tampered still fails final link even after the runtime tree is restored.
            rt_tamper_bdir = work / "rt_tamper_bdir"
            (rt_tamper_bdir / ".objects").mkdir(parents=True)
            tampered_atomic_src = fake_rt / "libcxx" / "src" / "atomic.cpp"
            tampered_atomic_src.write_text(
                '#include <windows.h>\nextern "C" unsigned long rt_tamper(void){return (unsigned long)GetLastError();}\n',
                encoding="utf-8",
            )
            tampered_obj = rt_tamper_bdir / "atomic.cpp.obj"
            rc_tc, o_tc, e_tc = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "compile", "--receipt-version", "3",
                 "--objects-dir", str(rt_tamper_bdir / ".objects"), "--db", str(rt_tamper_bdir / "objects.json"),
                 "--build-dir", str(rt_tamper_bdir), "--sdk-dir", str(mini_sdk),
                 "--runtimes-dir", str(fake_rt), "--",
                 str(cc), "-x", "c++", "-c", "-ffreestanding", "-include", str(out_inc / "generated/im_private.h"),
                 str(tampered_atomic_src), "-o", str(tampered_obj)],
                timeout=60,
            )
            self.assertEqual(rc_tc, 0, o_tc + e_tc)
            # Restore genuine atomic.cpp in fake_rt, then try to link the previously compiled tampered object.
            shutil.copy2(real_rt / "libcxx" / "src" / "atomic.cpp", tampered_atomic_src)
            rc_tl, o_tl, e_tl = CxxExceptionsTlsRtti._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(rt_tamper_bdir / ".objects"), "--db", str(rt_tamper_bdir / "objects.json"),
                 "--build-dir", str(rt_tamper_bdir), "--sdk-dir", str(mini_sdk),
                 "--runtimes-dir", str(fake_rt), "--nm", str(nm), "--",
                 str(cc), "-nostdlib", str(tampered_obj), "-o", str(rt_tamper_bdir / "t.exe")],
                timeout=60,
            )
            self.assertNotEqual(rc_tl, 0)
            _assert_priv_diag(o_tl + e_tl, "atomic.cpp.obj", "im$GetLastError", "tampered_rt_receipt")

            # 8) Incremental §7/v2-to-v3 receipt upgrade: simulate an older build (C++ shipping target using
            #    ImpossibleCxx with --receipt-version 2 and stripped source_origin/source_rel/source_sha256),
            #    then upgrade to --receipt-version 3 and rebuild in place without deleting out_upg.
            upg_sdk = work / "upg_sdk"
            shutil.copytree(mini_sdk, upg_sdk)
            upg_cmake = upg_sdk / "cmake" / "ImpossibleSDK.cmake"
            orig_upg_cmake = upg_cmake.read_text(encoding="utf-8")
            upg_cmake.write_text(orig_upg_cmake.replace("--receipt-version 3", "--receipt-version 2"), encoding="utf-8")
            upg_app = work / "upg_app"
            upg_app.mkdir()
            (upg_app / "main.cpp").write_text(
                "#include <atomic>\n"
                'extern "C" int im_main(void) { std::atomic<int> v{0}; v.store(1); return v.load() == 1 ? 0 : 1; }\n',
                encoding="utf-8",
            )
            (upg_app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(UpgApp LANGUAGES C CXX)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(upg-app CONSOLE CXX TIER 0 SOURCES main.cpp)\n",
                encoding="utf-8",
            )
            out_upg = work / "out_upg"
            rc_u1, log_u1 = _cfg_and_build(upg_app, out_upg, sdk_dir=upg_sdk, runtimes_dir=real_rt)
            self.assertEqual(rc_u1, 0, log_u1)
            # Strip §8 / v3 fields from all receipts to emulate a pre-v3 build tree.
            for rfile in (out_upg / ".objects").glob("*.json"):
                rdoc = json.loads(rfile.read_text(encoding="utf-8"))
                rdoc.pop("source_origin", None)
                rdoc.pop("source_rel", None)
                rdoc.pop("source_sha256", None)
                rdoc.pop("member_provenance", None)
                rfile.write_text(json.dumps(rdoc, sort_keys=True) + "\n", encoding="utf-8")
            # Upgrade SDK to --receipt-version 3 and rebuild in place without deleting out_upg.
            upg_cmake.write_text(orig_upg_cmake, encoding="utf-8")
            rc_u2, log_u2 = _cfg_and_build(upg_app, out_upg, sdk_dir=upg_sdk, runtimes_dir=real_rt)
            self.assertEqual(rc_u2, 0, f"incremental v2-to-v3 upgrade failed:\n{log_u2}")
            # Verify both SDK start.c.obj and runtime atomic.cpp.obj receipts regenerated with full provenance.
            want_atomic_sha = json.loads(orig_rt_text)["windows_sources_sha256"]["libcxx/src/atomic.cpp"]
            found_start = False
            found_atomic = False
            for rfile in (out_upg / ".objects").glob("*.json"):
                rdoc = json.loads(rfile.read_text(encoding="utf-8"))
                if rdoc.get("real_rel", "").endswith("start.c.obj"):
                    self.assertEqual(rdoc.get("source_origin"), "sdk")
                    self.assertEqual(rdoc.get("source_rel"), "src/start.c")
                    found_start = True
                if rdoc.get("real_rel", "").endswith("atomic.cpp.obj"):
                    self.assertEqual(rdoc.get("source_origin"), "llvm-runtimes")
                    self.assertEqual(rdoc.get("source_rel"), "libcxx/src/atomic.cpp")
                    self.assertEqual(rdoc.get("source_sha256"), want_atomic_sha)
                    found_atomic = True
            self.assertTrue(found_start, "regenerated start.c.obj receipt not found after upgrade")
            self.assertTrue(found_atomic, "regenerated atomic.cpp.obj receipt with source_sha256 not found after upgrade")


class ExportedHeaderCheck(unittest.TestCase):
    def test_initializer_children_preserve_dump_order_and_inherited_line(self):
        import header_check

        rel = "include/filler.h"
        header = ROOT / rel
        filler = {"kind": "VarDecl", "name": "first", "loc": {"line": 7, "col": 5}, "type": {"qualType": "int"}}
        later = {"kind": "VarDecl", "name": "later", "loc": {"col": 18}, "type": {"qualType": "int"}}
        # Clang omits unchanged locations. Give the parent a different line so visiting inner first is observable.
        node = {
            "kind": "InitListExpr",
            "loc": {"file": str(header), "line": 1, "col": 1},
            "array_filler": [filler],
            "referencedDecl": {"id": "0x1", "kind": "VarDecl", "name": "ref", "type": {"qualType": "int"}},
            "inner": [later],
        }
        _, names, *_ = header_check._check_ast_for_header(
            node, header_check._norm_path(header), rel, ROOT, header_check._norm_path(ROOT), (), set()
        )
        self.assertIn("VarDecl:later@7:18:int", names)
        # Put a child after inner that sorts before it to catch both sorting and fixed traversal orders.
        trailing = {"kind": "IntegerLiteral", "loc": {"col": 25}}
        self.assertEqual(list(header_check._child_nodes({**node, "base": trailing})), [filler, later, trailing])

    def test_30_declarations_table_exact_file_and_line(self):
        import header_check

        # 30 distinct declarations: (name, header_body, should_pass, expected_rel_line_or_None)
        cases = [
            # 1-8: Valid declarations (marked IM_MEMORY / IM_CONTEXT, opaque struct im_* *, typedef controls)
            ("01_im_memory_return", "#include <impossible/base.h>\nIM_MEMORY void *im_f1(size_t n);\n", True, None),
            ("02_im_memory_param", "#include <impossible/base.h>\nvoid im_f2(const IM_MEMORY void *buf, size_t n);\n", True, None),
            ("03_im_context_field", "#include <impossible/base.h>\ntypedef struct im_s3 { IM_CONTEXT void *ctx; } im_s3;\n", True, None),
            ("04_im_context_callback", "#include <impossible/base.h>\ntypedef void (*im_cb4)(IM_CONTEXT void *ctx, IM_MEMORY void *buf);\n", True, None),
            ("05_opaque_im_struct_ptr", "#include <impossible/base.h>\nstruct im_gpu_device;\ntypedef struct im_s5 { struct im_gpu_device *dev; } im_s5;\n", True, None),
            ("06_opaque_im_struct_param", "#include <impossible/base.h>\nstruct im_window_state;\nvoid im_f6(struct im_window_state *st);\n", True, None),
            ("07_all_marked_typedef_control", "#include <impossible/base.h>\ntypedef IM_MEMORY void *im_mem_t;\ntypedef IM_CONTEXT void *im_ctx_t;\nim_mem_t im_f7(im_ctx_t ctx);\n", True, None),
            ("08_plain_typed_c_api", "#include <impossible/base.h>\ntypedef struct im_s8 { uint32_t x; const uint8_t *bytes; } im_s8;\nint im_f8(const im_s8 *p);\n", True, None),
            # 9-20: Windows types, handles, and COM interfaces (each row tests one distinct failing construct)
            ("09_hwnd_struct_decl", "#include <impossible/base.h>\ntypedef struct HWND__ *HWND;\n", False, "include/impossible/case.h:2:"),
            ("10_handle_typedef", "#include <impossible/base.h>\ntypedef IM_CONTEXT void *HANDLE;\n", False, "include/impossible/case.h:2:"),
            ("11_hcursor_typedef", "#include <impossible/base.h>\ntypedef struct HICON__ *HCURSOR;\n", False, "include/impossible/case.h:2:"),
            ("12_hdc_typedef", "#include <impossible/base.h>\ntypedef struct HDC__ *HDC;\n", False, "include/impossible/case.h:2:"),
            ("13_hinstance_typedef", "#include <impossible/base.h>\ntypedef struct HINSTANCE__ *HINSTANCE;\n", False, "include/impossible/case.h:2:"),
            ("14_hresult_typedef", "#include <impossible/base.h>\ntypedef long HRESULT;\n", False, "include/impossible/case.h:2:"),
            ("15_dword_ptr_typedef", "#include <impossible/base.h>\ntypedef unsigned long long DWORD_PTR;\n", False, "include/impossible/case.h:2:"),
            ("16_tagrect_forward_decl", "#include <impossible/base.h>\nstruct tagRECT;\nvoid im_f16(const struct tagRECT *rc);\n", False, "include/impossible/case.h:2:"),
            ("17_guid_struct_decl", "#include <impossible/base.h>\nstruct GUID { uint32_t d1; };\n", False, "include/impossible/case.h:2:"),
            ("18_iunknown_forward_decl", "#include <impossible/base.h>\nstruct IUnknown;\n", False, "include/impossible/case.h:2:"),
            ("19_istream_forward_decl", "#include <impossible/base.h>\nstruct IStream;\n", False, "include/impossible/case.h:2:"),
            ("20_id3d11device_forward_decl", "#include <impossible/base.h>\nstruct ID3D11Device;\n", False, "include/impossible/case.h:2:"),
            # 21-30: Unmarked void *, mixed typedefs, <windows.h>, C++23-only branch, sibling & macro locations
            ("21_include_windows_h", "#include <windows.h>\nint im_f21(void);\n", False, "include/impossible/case.h:1:"),
            ("22_unmarked_void_return", "#include <impossible/base.h>\nvoid *im_f22(size_t n);\n", False, "include/impossible/case.h:2:"),
            ("23_unmarked_void_param", "#include <impossible/base.h>\nvoid im_f23(void *p);\n", False, "include/impossible/case.h:2:"),
            ("24_unmarked_void_callback_arg", "#include <impossible/base.h>\ntypedef void (*im_cb24)(void *arg);\n", False, "include/impossible/case.h:2:"),
            ("25_unmarked_void_struct_field", "#include <impossible/base.h>\ntypedef struct im_s25 {\n    int ok;\n    void *bad;\n} im_s25;\n", False, "include/impossible/case.h:4:"),
            ("26_unmarked_void_const_ptr", "#include <impossible/base.h>\nvoid im_f26(void const *p);\n", False, "include/impossible/case.h:2:"),
            ("27_unmarked_void_double_ptr", "#include <impossible/base.h>\nint im_f27(void **out);\n", False, "include/impossible/case.h:2:"),
            ("28_mixed_valid_invalid_typedef", "#include <impossible/base.h>\ntypedef void V;\ntypedef IM_MEMORY void *M;\nV *im_f28(M p);\n", False, "include/impossible/case.h:4:"),
            ("29_cxx_only_method", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImBadCxx {\n    void *method();\n};\n#endif\n", False, "include/impossible/case.h:4:"),
            ("30_second_sibling_and_macro_decl", "#include <impossible/base.h>\n#include \"macro_def.h\"\nint im_ok_first(void);\nIM_DECL_PTR(void, im_macro_leak);\n", False, "include/impossible/case.h:4:"),
        ]
        self.assertEqual(len(cases), 30)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            inc_root = tmp / "include/impossible"
            inc_root.mkdir(parents=True)
            shutil.copy2(ROOT / "include/impossible/base.h", inc_root / "base.h")
            (inc_root / "macro_def.h").write_text("#define IM_DECL_PTR(T, n) T *n(void)\n", encoding="utf-8")

            for name, body, should_pass, expected_loc in cases:
                hdr = inc_root / "case.h"
                hdr.write_text(body, encoding="utf-8")
                if should_pass:
                    decls = header_check.check_one_header(hdr, tmp, [tmp / "include", inc_root])
                    self.assertGreater(decls, 0, f"{name}: expected >0 declarations")
                else:
                    with self.assertRaises(header_check.HeaderCheckError, msg=f"{name} should fail") as ctx:
                        header_check.check_one_header(hdr, tmp, [tmp / "include", inc_root])
                    msg = str(ctx.exception)
                    self.assertIn(expected_loc, msg, f"{name}: wrong location in {msg}")
                    self.assertNotIn("failed c header parse", msg, f"{name}: unexpected parse error: {msg}")
                    self.assertNotIn("failed c++ header parse", msg, f"{name}: unexpected parse error: {msg}")

    def test_manifest_exports_discovery_private_sibling_cxx_exemption_and_build_hook(self):
        import check_parts
        import header_check

        # 1. Production repo passes header_check and lists >0 exported headers.
        summary = header_check.check_exported_headers(ROOT)
        rels = {rel for rel, _, _ in summary}
        self.assertIn("include/impossible/base.h", rels)
        self.assertIn("parts/png/png.h", rels)
        self.assertIn("parts/cxx/libc/im_libc.h", rels)
        self.assertIn("parts/cxx/threading_abi.h", rels)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            # 2. Dynamic parts.json exports: explicit exports checks public/, skips private/, catches unused macro outside parts/.
            repo = tmp / "exports_repo"
            (repo / "include/impossible").mkdir(parents=True)
            shutil.copy2(ROOT / "include/impossible/base.h", repo / "include/impossible/base.h")
            (repo / "parts/newpart/public").mkdir(parents=True)
            (repo / "parts/newpart/private").mkdir(parents=True)
            (repo / "parts/newpart/public/api.h").write_text(
                "#pragma once\n#include <impossible/base.h>\nvoid im_new_ok(IM_CONTEXT void *ctx);\n",
                encoding="utf-8",
            )
            (repo / "parts/newpart/private/impl.h").write_text(
                "#pragma once\nvoid *private_unmarked_ok(void);\n",
                encoding="utf-8",
            )
            (repo / "parts/newpart/newpart.c").write_text("int im_new_dummy(void) { return 0; }\n", encoding="utf-8")
            (repo / "extra").mkdir(parents=True)
            (repo / "extra/pub.h").write_text("#pragma once\nint im_extra_ok(void);\n", encoding="utf-8")
            (repo / "extra/extra.c").write_text("int im_extra_ok(void) { return 0; }\n", encoding="utf-8")
            manifest = {
                "parts": [
                    {
                        "name": "newpart",
                        "folder": "parts/newpart",
                        "exports": ["parts/newpart/public"],
                        "depends": ["base"],
                        "sources": ["parts/newpart/newpart.c"],
                    },
                    {
                        "name": "extra",
                        "folder": "extra",
                        "exports": ["extra/pub.h"],
                        "depends": [],
                        "sources": ["extra/extra.c"],
                    },
                ]
            }
            (repo / "parts.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            header_check.check_exported_headers(repo)

            # Unused unmarked macro in exported file outside parts/ is caught with zero changes to header_check.py.
            (repo / "extra/pub.h").write_text("#pragma once\n#define EXTRA_LEAK(n) void *n\nint im_extra_ok(void);\n", encoding="utf-8")
            with self.assertRaises(header_check.HeaderCheckError) as ctx:
                header_check.check_exported_headers(repo)
            self.assertIn("extra/pub.h:2:", str(ctx.exception))
            # Restore extra/pub.h to valid before testing manifest validation and explicit non-.h exports.
            (repo / "extra/pub.h").write_text("#pragma once\nint im_extra_ok(void);\n", encoding="utf-8")

            # Nonexistent and escaping exports in parts.json fail manifest validation with specific messages.
            for bad_ex, needle in ((["parts/newpart/missing"], "does not exist"), (["../outside"], "normalized relative path")):
                bad_m = json.loads((repo / "parts.json").read_text(encoding="utf-8"))
                bad_m["parts"][0]["exports"] = bad_ex
                bad_mp = repo / "bad_parts.json"
                bad_mp.write_text(json.dumps(bad_m), encoding="utf-8")
                with self.assertRaises(header_check.HeaderCheckError) as bctx:
                    header_check.check_exported_headers(repo, bad_mp)
                self.assertIn(needle, str(bctx.exception))

            # Extensionless public C++ header inside an explicit exports directory AND in a default part folder (no exports key).
            (repo / "parts/newpart/public/extless_api").write_text("#pragma once\nvoid *im_extless_leak();\n", encoding="utf-8")
            with self.assertRaises(header_check.HeaderCheckError) as elctx:
                header_check.check_exported_headers(repo)
            self.assertIn("parts/newpart/public/extless_api:2:", str(elctx.exception))
            (repo / "parts/newpart/public/extless_api").unlink()

            (repo / "extra/default_extless").write_text("#pragma once\nvoid *im_def_extless();\n", encoding="utf-8")
            def_m = json.loads((repo / "parts.json").read_text(encoding="utf-8"))
            def_m["parts"][1].pop("exports", None)
            def_mp = repo / "def_parts.json"
            def_mp.write_text(json.dumps(def_m), encoding="utf-8")
            with self.assertRaises(header_check.HeaderCheckError) as dlctx:
                header_check.check_exported_headers(repo, def_mp)
            self.assertIn("extra/default_extless:2:", str(dlctx.exception))
            (repo / "extra/default_extless").unlink()

            # Explicit non-.h/.hpp file export (.hh and extensionless) is never silently skipped.
            (repo / "extra/api.hh").write_text("#pragma once\nvoid *im_hh_leak();\n", encoding="utf-8")
            hh_m = json.loads((repo / "parts.json").read_text(encoding="utf-8"))
            hh_m["parts"][1]["exports"] = ["extra/api.hh"]
            hh_mp = repo / "hh_parts.json"
            hh_mp.write_text(json.dumps(hh_m), encoding="utf-8")
            with self.assertRaises(header_check.HeaderCheckError) as hhctx:
                header_check.check_exported_headers(repo, hh_mp)
            self.assertIn("extra/api.hh:2:", str(hhctx.exception))

            # Public header re-exporting a private sibling fails at the private sibling's declaration line.
            (repo / "parts/newpart/public/api.h").write_text(
                '#pragma once\n#include <impossible/base.h>\n#include "../private/impl.h"\n',
                encoding="utf-8",
            )
            with self.assertRaises(header_check.HeaderCheckError) as sibctx:
                header_check.check_exported_headers(repo)
            self.assertIn("parts/newpart/private/impl.h:2:", str(sibctx.exception))
            (repo / "parts/newpart/public/api.h").write_text(
                "#pragma once\n#include <impossible/base.h>\nvoid im_new_ok(IM_CONTEXT void *ctx);\n",
                encoding="utf-8",
            )

            # Missing --root or --manifest exits non-zero (never succeeds with 0 headers).
            r_miss = subprocess.run(
                [sys.executable, str(ROOT / "tools/header_check.py"),
                 "--root", str(tmp / "does_not_exist"), "--manifest", str(tmp / "does_not_exist/parts.json")],
                text=True,
                capture_output=True,
            )
            self.assertNotEqual(r_miss.returncode, 0)

            # 3. Libc++ exemption: parts/cxx/include/extra.hpp is exempted by header_check,
            #    while <windows.h> in parts/cxx/include/__external_threading still fails check_parts.py.
            cxx_repo = tmp / "cxx_exempt"
            shutil.copytree(ROOT / "include/impossible", cxx_repo / "include/impossible")
            shutil.copytree(ROOT / "parts/cxx", cxx_repo / "parts/cxx")
            shutil.copytree(ROOT / "licenses", cxx_repo / "licenses")
            cxx_entry = next(p for p in json.loads((ROOT / "parts.json").read_text(encoding="utf-8"))["parts"] if p["name"] == "cxx")
            (cxx_repo / "parts.json").write_text(json.dumps({"parts": [cxx_entry]}, indent=2) + "\n", encoding="utf-8")
            (cxx_repo / "parts/cxx/include/extra.hpp").write_text("void *libcxx_internal_raw(void);\n", encoding="utf-8")
            header_check.check_exported_headers(cxx_repo)
            ext_thr = cxx_repo / "parts/cxx/include/__external_threading"
            ext_thr.write_text("#include <windows.h>\n" + ext_thr.read_text(encoding="utf-8"), encoding="utf-8")
            with self.assertRaises(check_parts.PartsError) as ctx:
                check_parts.check_parts(cxx_repo / "parts.json")
            self.assertIn("windows.h", str(ctx.exception).lower())

            # 4. Real tools/build.py fails before CMake when a marker is removed from parts/png/png.h.
            sdk_copy = tmp / "sdk_copy"
            for sub in ("abi", "include", "parts", "src", "ui", "licenses"):
                shutil.copytree(ROOT / sub, sdk_copy / sub)
            shutil.copy2(ROOT / "parts.json", sdk_copy / "parts.json")
            png_h = sdk_copy / "parts/png/png.h"
            orig_png = png_h.read_text(encoding="utf-8")
            mut_png = orig_png.replace(
                "IM_MEMORY void *(*alloc)(IM_CONTEXT void *ctx, size_t size);",
                "IM_MEMORY void *(*alloc)(void *ctx, size_t size);",
                1,
            )
            exp_line = next(i for i, ln in enumerate(mut_png.splitlines(), 1) if "(*alloc)(void *ctx" in ln)
            png_h.write_text(mut_png, encoding="utf-8")
            import build as build_mod
            with self.assertRaises(subprocess.CalledProcessError) as bctx:
                build_mod.build(sdk_copy, tmp / "out", test=False)
            self.assertIn("header_check.py", " ".join(str(x) for x in bctx.exception.cmd))
            self.assertFalse((tmp / "out" / "build.ninja").exists(), "CMake ran despite header_check failure")
            r_hc = subprocess.run(
                [sys.executable, str(ROOT / "tools/header_check.py"), "--root", str(sdk_copy)],
                text=True,
                capture_output=True,
            )
            self.assertNotEqual(r_hc.returncode, 0)
            self.assertIn(f"parts/png/png.h:{exp_line}:", r_hc.stderr + r_hc.stdout)

            # 4b. Shipping app build consuming sdk_copy via IMPOSSIBLE_SDK_DIR also fails before CMake.
            app_dir = tmp / "sample_app"
            app_dir.mkdir()
            (app_dir / "CMakeLists.txt").write_text("cmake_minimum_required(VERSION 3.28)\nproject(app C)\n", encoding="utf-8")
            with self.assertRaises(subprocess.CalledProcessError) as actx:
                build_mod.build(app_dir, tmp / "app_out", test=False, definitions={"IMPOSSIBLE_SDK_DIR": str(sdk_copy)})
            self.assertIn("header_check.py", " ".join(str(x) for x in actx.exception.cmd))
            self.assertFalse((tmp / "app_out" / "build.ninja").exists(), "CMake ran for app despite SDK header_check failure")

            # 5. Directory exports discover directly includable .inl and .inc headers.
            # Resolved like the paths exported_headers returns: a Windows temp folder can be an 8.3 short name.
            inl_repo = (tmp / "inl_repo").resolve()
            (inl_repo / "include/impossible").mkdir(parents=True)
            shutil.copy2(ROOT / "include/impossible/base.h", inl_repo / "include/impossible/base.h")
            (inl_repo / "parts/inlpart/public").mkdir(parents=True)
            (inl_repo / "parts/inlpart/public/api.inc").write_text("#include <impossible/base.h>\nint im_inc_ok(void);\n", encoding="utf-8")
            (inl_repo / "parts/inlpart/public/detail.inl").write_text("#include <impossible/base.h>\nvoid *im_inl_bad(void);\n", encoding="utf-8")
            (inl_repo / "parts/inlpart/inlpart.c").write_text("int im_inl_dummy(void) { return 0; }\n", encoding="utf-8")
            (inl_repo / "parts.json").write_text(
                '{"parts": [{"name": "inlpart", "folder": "parts/inlpart", "exports": ["parts/inlpart/public"], "depends": ["base"], "sources": ["parts/inlpart/inlpart.c"]}]}\n',
                encoding="utf-8",
            )
            inl_rels = {p.relative_to(inl_repo).as_posix() for p, _, _ in check_parts.exported_headers(inl_repo)}
            self.assertIn("parts/inlpart/public/api.inc", inl_rels)
            self.assertIn("parts/inlpart/public/detail.inl", inl_rels)
            with self.assertRaises(header_check.HeaderCheckError) as ictx:
                header_check.check_exported_headers(inl_repo)
            self.assertIn("parts/inlpart/public/detail.inl:2:", str(ictx.exception))
            # C-only #ifndef __cplusplus declaration inside .inc must also be checked and refused.
            (inl_repo / "parts/inlpart/public/detail.inl").write_text("#include <impossible/base.h>\nint im_inl_ok(void);\n", encoding="utf-8")
            (inl_repo / "parts/inlpart/public/api.inc").write_text(
                "#include <impossible/base.h>\n#ifndef __cplusplus\nvoid *im_c_only_inc(void);\n#endif\n",
                encoding="utf-8",
            )
            with self.assertRaises(header_check.HeaderCheckError) as ictx2:
                header_check.check_exported_headers(inl_repo)
            self.assertIn("parts/inlpart/public/api.inc:3:", str(ictx2.exception))
            # Valid C++-only template in .inl must PASS (not fail on C syntax).
            (inl_repo / "parts/inlpart/public/api.inc").write_text("#include <impossible/base.h>\nint im_inc_ok(void);\n", encoding="utf-8")
            (inl_repo / "parts/inlpart/public/detail.inl").write_text(
                "template<class T> inline T im_identity(T x) { return x; }\n",
                encoding="utf-8",
            )
            header_check.check_exported_headers(inl_repo)

    def assertLanguagesListedWhole(self, header_check, hdr, root, inc_dirs, rows):
        """The combined inventory is exactly the C-only inventory plus the C++-only inventory: nothing is merged away."""
        _n, c_rows = header_check.check_one_header(hdr, root, inc_dirs, check_cxx=False, return_decls=True)
        hpp = hdr.with_suffix(".hpp")
        shutil.copy2(hdr, hpp)
        try:
            _n, cxx_rows = header_check.check_one_header(hpp, root, inc_dirs, return_decls=True)
        finally:
            hpp.unlink()
        self.assertTrue(c_rows and cxx_rows, (c_rows, cxx_rows))
        self.assertTrue(all(r.endswith(" [c]") for r in c_rows), c_rows)
        self.assertTrue(all(r.endswith(" [c++]") for r in cxx_rows), cxx_rows)
        self.assertEqual(rows, c_rows + cxx_rows)

    def test_edge_cases_cpp_branches_aliases_inline_helpers_and_multiline_locs(self):
        import header_check

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            inc_root = tmp / "include/impossible"
            inc_root.mkdir(parents=True)
            (tmp / "src").mkdir()
            (tmp / "src/winerror.h").write_text("/* decoy outside -I */\n", encoding="utf-8")
            shutil.copy2(ROOT / "include/impossible/base.h", inc_root / "base.h")
            hdr = inc_root / "edge.h"
            inc_dirs = [tmp / "include", inc_root]

            # 1. Valid inline C helper converting IM_MEMORY const void * to const unsigned char * must PASS.
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "static inline unsigned char im_byte0(IM_MEMORY const void *p) {\n"
                "    const unsigned char *b = (const unsigned char *)p;\n"
                "    return b[0];\n"
                "}\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)

            # 1b. Pure C implicit void* -> const unsigned char* conversion in a C-only branch must also PASS.
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#ifndef __cplusplus\n"
                "static inline unsigned char im_c_byte0(IM_MEMORY const void *p) {\n"
                "    const unsigned char *b = p;\n"
                "    return b[0];\n"
                "}\n"
                "#endif\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)

            # 2. Scoped C++ aliases: b::V (=int) must PASS in both declaration orders; a::V (=void) must FAIL.
            for order in (
                "namespace a { using V = void; }\nnamespace b { using V = int; }\n",
                "namespace b { using V = int; }\nnamespace a { using V = void; }\n",
            ):
                hdr.write_text("#include <impossible/base.h>\n#ifdef __cplusplus\n" + order + "b::V *im_ok();\n#endif\n", encoding="utf-8")
                header_check.check_one_header(hdr, tmp, inc_dirs)
                hdr.write_text("#include <impossible/base.h>\n#ifdef __cplusplus\n" + order + "a::V *im_bad();\n#endif\n", encoding="utf-8")
                with self.assertRaises(header_check.HeaderCheckError) as ctx:
                    header_check.check_one_header(hdr, tmp, inc_dirs)
                self.assertIn("include/impossible/edge.h:5:", str(ctx.exception))

            # 3. Every non-implicit *Decl (LinkageSpecDecl, NamespaceDecl, NamespaceAliasDecl, macro-expanded multi-function params, repeated static_asserts, named+unnamed ParmVarDecl siblings, constructors, destructors, overloads) is preserved 1:1 in --list with matching count.
            hdr.write_text(
                "#ifdef __cplusplus\n"
                "namespace sdk { int read(int count); }\n"
                "namespace api = sdk;\n"
                "int im_compare(int, int);\n"
                "extern \"C\" { int im_a(int count); int im_b(int count); }\n"
                "#define IM_PAIR int im_m1(int count); int im_m2(int count);\n"
                "IM_PAIR\n"
                "#define IM_OVERLOADS int im_rd(int count); int im_rd(long count);\n"
                "IM_OVERLOADS\n"
                "#define IM_TWO_SA static_assert(sizeof(int) >= 4); static_assert(sizeof(int) >= 4);\n"
                "IM_TWO_SA\n"
                "template<class T> T im_tpl_id(T x);\n"
                "template<> int im_tpl_id(int x);\n"
                "enum class ImColor { Red, Green };\n"
                "int im_size(int); int im_size(long);\n"
                "struct ImA { ImA(); ~ImA(); int size() const; };\n"
                "struct ImB { int size() const; };\n"
                "#endif\n",
                encoding="utf-8",
            )
            ecnt, enames = header_check.check_one_header(hdr, tmp, inc_dirs, return_decls=True)
            self.assertEqual(ecnt, len(enames), f"count {ecnt} != len(enames) {len(enames)}: {enames}")
            self.assertTrue(any(d.startswith("LinkageSpecDecl:") for d in enames), enames)
            self.assertTrue(any(d.startswith("NamespaceDecl:sdk@") for d in enames), enames)
            self.assertTrue(any(d.startswith("NamespaceAliasDecl:api@") for d in enames), enames)
            self.assertTrue(any(d.startswith("FunctionDecl:sdk::read@") for d in enames), enames)
            self.assertTrue(any(d.startswith("ParmVarDecl:sdk::read::count@") for d in enames), enames)
            self.assertTrue(any(d.startswith("ParmVarDecl:im_a::count@5:") for d in enames), enames)
            self.assertTrue(any(d.startswith("ParmVarDecl:im_b::count@5:") for d in enames), enames)
            self.assertTrue(any(d.startswith("ParmVarDecl:im_m1::count@7:") for d in enames), enames)
            self.assertTrue(any(d.startswith("ParmVarDecl:im_m2::count@7:") for d in enames), enames)
            rd_fns = [d for d in enames if d.startswith("FunctionDecl:im_rd@9:")]
            self.assertEqual(len(rd_fns), 2, f"expected 2 macro-expanded overloads on line 9, got {rd_fns}")
            rd_params = [d for d in enames if d.startswith("ParmVarDecl:im_rd::count@9:")]
            self.assertEqual(len(rd_params), 2, f"expected 2 macro-expanded overload params on line 9, got {rd_params}")
            two_sa = [d for d in enames if d.startswith("StaticAssertDecl:<unnamed>@11:")]
            self.assertEqual(len(two_sa), 2, f"expected 2 distinct macro-expanded static_asserts on line 11, got {two_sa}")
            tpl_specs = [d for d in enames if d.startswith("FunctionDecl:im_tpl_id@") and ":int (int)" in d]
            self.assertEqual(len(tpl_specs), 1, f"expected explicit specialization once at line 13, got {tpl_specs}")
            self.assertTrue(tpl_specs[0].startswith("FunctionDecl:im_tpl_id@13:"), tpl_specs)

            # 3-langs. The inventory is each frontend's own list tagged "[c]" or "[c++]", never merged across languages,
            # so a shared struct (parts/png/png.h im_png_alloc) is listed once per language.
            png_p, png_dirs, _ = next(i for i in header_check.check_parts.exported_headers(ROOT) if i[0].name == "png.h")
            png_cnt, png_rows = header_check.check_one_header(png_p, ROOT, png_dirs, return_decls=True)
            self.assertEqual(png_cnt, len(png_rows))
            self.assertEqual([r for r in png_rows if "RecordDecl:im_png_alloc@" in r], ["RecordDecl:im_png_alloc@23:16 [c]", "CXXRecordDecl:im_png_alloc@23:16 [c++]"], png_rows)
            shared_macro_hdr = tmp / "include" / "shared_macro_overload.h"
            shared_macro_hdr.write_text(
                "#ifdef NDEBUG\n"
                "typedef unsigned long long im_rel_size;\n"
                "#endif\n"
                "#define IM_DECL_T(T) void im_resize_ov(int *n, T *bytes);\n"
                "#ifdef __cplusplus\n"
                "#define IM_SHARED_READ int im_read(long count); int im_read(int count);\n"
                "#define IM_VISIT int visit(int (*cb)(int) noexcept); int visit(int (*cb)(int));\n"
                "#define IM_RESIZE_OV IM_DECL_T(long) IM_DECL_T(decltype(sizeof(n[0]) + sizeof(im_rel_size)))\n"
                "#define IM_NOEXCEPT noexcept\n"
                "#define IM_NOEXCEPT_COND noexcept(sizeof(int) >= 4)\n"
                "#define IM_RESTRICT\n"
                "#define IM_TYPEOF(x) decltype(x)\n"
                "#define IM_KW_PARAM class_id\n"
                "#define IM_RESULT bool\n"
                "#define IM_CB_ARG long\n"
                "typedef bool im_td_result;\n"
                "#else\n"
                "#define IM_SHARED_READ int im_read(int count);\n"
                "#define IM_VISIT int visit(int (*cb)(int));\n"
                "#define IM_RESIZE_OV IM_DECL_T(typeof(sizeof(n[0]) + sizeof(im_rel_size)))\n"
                "#define IM_NOEXCEPT\n"
                "#define IM_NOEXCEPT_COND\n"
                "#define IM_RESTRICT restrict\n"
                "#define IM_TYPEOF(x) typeof(x)\n"
                "#define IM_KW_PARAM class\n"
                "#define IM_RESULT int\n"
                "#define IM_CB_ARG int\n"
                "typedef int im_td_result;\n"
                "#endif\n"
                "#define IM_DECL_RESIZE void im_macro_resize(IM_TYPEOF(sizeof(0)) bytes); void im_macro_resize_ptr(IM_TYPEOF(sizeof(0)) *bytes);\n"
                "IM_SHARED_READ\n"
                "IM_VISIT\n"
                "int im_zero_arg(void) IM_NOEXCEPT;\n"
                "int im_cond_noexcept(int *IM_RESTRICT p) IM_NOEXCEPT_COND;\n"
                "void im_reg(void (*cb)(void) IM_NOEXCEPT);\n"
                "void im_resize(IM_TYPEOF(sizeof(0)) bytes);\n"
                "IM_DECL_RESIZE\n"
                "IM_RESIZE_OV\n"
                "int im_open(int flags\n"
                "#ifdef __cplusplus\n"
                "    , int mode = 0\n"
                "#endif\n"
                ");\n"
                "int im_lookup(int IM_KW_PARAM);\n"
                "IM_RESULT im_ready(int flags);\n"
                "int (*im_factory(int flags))(IM_CB_ARG);\n"
                "im_td_result im_td_ready(int flags);\n",
                encoding="utf-8",
            )
            sm_cnt, sm_rows = header_check.check_one_header(shared_macro_hdr, tmp, inc_dirs, return_decls=True)
            self.assertEqual(sm_cnt, len(sm_rows))
            self.assertLanguagesListedWhole(header_check, shared_macro_hdr, tmp, inc_dirs, sm_rows)
            for row in (
                "FunctionDecl:im_read@31:1:int (int) [c]",
                "FunctionDecl:im_read@31:1:int (long) [c++]",
                "FunctionDecl:im_read@31:1:int (int) [c++]",
                "FunctionDecl:visit@32:1:int (int (*)(int) noexcept) [c++]",
                "FunctionDecl:visit@32:1:int (int (*)(int)) [c++]",
                "FunctionDecl:im_resize_ov@38:1:void (int *, long *) [c++]",
                "FunctionDecl:im_open@39:5:int (int) [c]",
                "FunctionDecl:im_open@39:5:int (int, int) [c++]",
                "ParmVarDecl:im_open::mode@41:11:int [c++]",
                "ParmVarDecl:im_lookup::class@44:19:int [c]",
                "ParmVarDecl:im_lookup::class_id@44:19:int [c++]",
                "FunctionDecl:im_ready@45:11:int (int) [c]",
                "FunctionDecl:im_ready@45:11:bool (int) [c++]",
                "FunctionDecl:im_factory@46:7:int (*(int))(int) [c]",
                "FunctionDecl:im_factory@46:7:int (*(int))(long) [c++]",
                "FunctionDecl:im_td_ready@47:14:im_td_result (int) [c]",
                "FunctionDecl:im_td_ready@47:14:im_td_result (int) [c++]",
            ):
                self.assertEqual(sm_rows.count(row), 1, f"{row!r} not listed exactly once: {sm_rows}")
            self.assertEqual(len([r for r in sm_rows if r.startswith("FunctionDecl:im_resize_ov@38:") and r.endswith(" [c++]")]), 2, sm_rows)
            non_fn_hdr = tmp / "include" / "shared_non_fn_merge.h"
            non_fn_hdr.write_text(
                "#ifdef __cplusplus\n"
                "#define IM_COUNT long\n"
                "#define IM_TYPE(x) decltype(x)\n"
                "#define IM_UNDER unsigned short\n"
                "#define IM_E_VAL 2\n"
                "#define IM_BITS 8\n"
                "#define IM_TAG union\n"
                "typedef long im_td_count;\n"
                "#else\n"
                "#define IM_COUNT int\n"
                "#define IM_TYPE(x) typeof(x)\n"
                "#define IM_UNDER unsigned char\n"
                "#define IM_E_VAL 1\n"
                "#define IM_BITS 4\n"
                "#define IM_TAG struct\n"
                "typedef int im_td_count;\n"
                "#endif\n"
                "extern IM_COUNT im_count;\n"
                "extern im_td_count im_td_var;\n"
                "extern IM_TYPE(0) im_same_var;\n"
                "typedef IM_COUNT im_count_t;\n"
                "struct ImBox { IM_COUNT value; int same; unsigned bits : IM_BITS; };\n"
                "enum ImSized : IM_UNDER { SizedA = IM_E_VAL, SizedNext };\n"
                "IM_TAG ImKind { int x; };\n",
                encoding="utf-8",
            )
            nf_cnt, nf_rows = header_check.check_one_header(non_fn_hdr, tmp, inc_dirs, return_decls=True)
            self.assertEqual(nf_cnt, len(nf_rows))
            self.assertLanguagesListedWhole(header_check, non_fn_hdr, tmp, inc_dirs, nf_rows)
            for row in (
                "VarDecl:im_count@18:17:int [c]",
                "VarDecl:im_count@18:17:long [c++]",
                "TypedefDecl:im_count_t@21:18:int [c]",
                "TypedefDecl:im_count_t@21:18:long [c++]",
                "FieldDecl:ImBox::value@22:25:int [c]",
                "FieldDecl:ImBox::value@22:25:long [c++]",
                "RecordDecl:ImKind@24:8 [c]",
                "CXXRecordDecl:ImKind@24:8 [c++]",
            ):
                self.assertEqual(nf_rows.count(row), 1, f"{row!r} not listed exactly once: {nf_rows}")
            # 3-filler. Declarations Clang dumps outside `inner` (an InitListExpr's `array_filler`) are listed with their
            # lines, a declaration after them is still listed, and the checks see them.
            filler_hdr = tmp / "include" / "filler.h"
            filler_hdr.write_text(
                "static inline int im_f(void) { int a[3] = {[2] = ({int local = 1; local;})}; return a[2]; }\n"
                "\n"
                "extern int im_after;\n",
                encoding="utf-8",
            )
            _n, fl_rows = header_check.check_one_header(filler_hdr, tmp, inc_dirs, check_cxx=False, return_decls=True)
            self.assertIn("VarDecl:local@1:56:int [c]", fl_rows)
            self.assertIn("VarDecl:im_after@3:12:int [c]", fl_rows)
            filler_hdr.write_text(
                "static inline int im_g(void) { int a[3] = {[2] = ({void *p = 0; p != 0;})}; return a[2]; }\n",
                encoding="utf-8",
            )
            with self.assertRaises(header_check.HeaderCheckError) as ctx:
                header_check.check_one_header(filler_hdr, tmp, inc_dirs, check_cxx=False)
            self.assertIn("include/filler.h:1:", str(ctx.exception))
            self.assertIn("void *", str(ctx.exception))
            cmp_params = [d for d in enames if d.startswith("ParmVarDecl:im_compare::<unnamed>@4:")]
            self.assertEqual(len(cmp_params), 2, f"expected 2 distinct unnamed params on line 4, got {cmp_params}")
            self.assertTrue(any(d.startswith("EnumDecl:ImColor@") for d in enames), enames)
            self.assertTrue(any(d.startswith("EnumConstantDecl:Red@") for d in enames), enames)
            self.assertTrue(any(d.startswith("EnumConstantDecl:Green@") for d in enames), enames)
            self.assertTrue(any(d.startswith("CXXConstructorDecl:ImA::ImA@") for d in enames), enames)
            self.assertTrue(any(d.startswith("CXXDestructorDecl:ImA::~ImA@") for d in enames), enames)
            size_decls = [d for d in enames if d.startswith("FunctionDecl:im_size@")]
            self.assertEqual(len(size_decls), 2, f"expected 2 distinct overloads, got {size_decls}")
            self.assertTrue(any(d.startswith("CXXMethodDecl:ImA::size@") for d in enames), enames)
            self.assertTrue(any(d.startswith("CXXMethodDecl:ImB::size@") for d in enames), enames)

            # 3a. Non-Windows namespace or nested C++ class may declare and use a type whose unqualified name matches a Win32 type (e.g. im::SIZE, ImWidget::SIZE).
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#ifdef __cplusplus\n"
                "namespace im {\n"
                "struct SIZE { int width; int height; };\n"
                "SIZE im_measure(SIZE s);\n"
                "}\n"
                "struct ImWidget {\n"
                "struct SIZE;\n"
                "struct SIZE { int width; };\n"
                "SIZE measure() const;\n"
                "};\n"
                "im::SIZE im_measure_top(im::SIZE s);\n"
                "#endif\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)

            # 3a2. parts/cxx/threading_abi.h is SDK-authored and must be included in exported_headers (not exempt).
            exported_rels = {p.relative_to(ROOT).as_posix() for p, _, _ in header_check.check_parts.exported_headers(ROOT)}
            self.assertIn("parts/cxx/threading_abi.h", exported_rels)

            # 3a3. _mingw_windows_inventory fails with HeaderCheckError naming the file on OSError instead of caching a partial set.
            from unittest import mock
            fake_inc = tmp / "fake_mingw_inc"
            fake_inc.mkdir(parents=True, exist_ok=True)
            fake_hdr = fake_inc / "unreadable_win.h"
            fake_hdr.write_text("typedef int FAKE_WIN;\n", encoding="utf-8")
            real_read_text = Path.read_text
            def _fail_fake_hdr(self_p, *args, **kwargs):
                if self_p.name == "unreadable_win.h":
                    raise OSError("simulated read error")
                return real_read_text(self_p, *args, **kwargs)
            header_check._mingw_windows_inventory.cache_clear()
            try:
                with mock.patch.object(header_check, "_mingw_include_dirs", return_value=(str(fake_inc),)), \
                     mock.patch.object(Path, "read_text", _fail_fake_hdr):
                    with self.assertRaises(header_check.HeaderCheckError) as ctx:
                        header_check._mingw_windows_inventory()
                self.assertIn("unreadable_win.h", str(ctx.exception))
                self.assertIn("failed to read pinned SDK header", str(ctx.exception))
            finally:
                header_check._mingw_windows_inventory.cache_clear()

            # 3a4. _tokenize_with_cols computes exact 1-based UTF-8 byte columns incrementally.
            toks_u, cols_u = header_check._tokenize_with_cols(1, 'const char *s = "\u00e9\u00e9"; int x;')
            self.assertEqual([t for _, t in toks_u], ["const", "char", "*", "s", ";", "int", "x", ";"])
            self.assertEqual(cols_u[0], 1)
            self.assertEqual(cols_u[-3], len('const char *s = "\u00e9\u00e9"; '.encode("utf-8")) + 1)

            # 3b. Valid #undef + macro redefinition from void to int must PASS.
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#define IM_TMP void\n"
                "#undef IM_TMP\n"
                "#define IM_TMP int\n"
                "#define IM_OK_PTR IM_TMP *\n"
                "int im_undef_ok(void);\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)

            # 3c. Scoped typedef in macro: B::Element (=int) and B::A::Element (=int) pass even when A::Element (=void) exists,
            #     and a function-pointer macro 'void (*cb)(int)' passes while parenthesized data pointer 'void (*p)' fails.
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#define IM_OK_FN_PTR(cb) void (*cb)(int)\n"
                "#define IM_OK_WRAPPED_CB(cb) void ((*cb)(int))\n"
                "#define IM_OK_PAREN_CB(cb) void ((*cb))(int)\n"
                "#ifdef __cplusplus\n"
                "namespace A { using Element = void; }\n"
                "namespace B { using Element = int; namespace A { using Element = int; } }\n"
                "#define IM_OK_SCOPED_PTR B::Element *\n"
                "#define IM_OK_NESTED_PTR B::A::Element *\n"
                "int im_scoped_ok();\n"
                "#endif\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)

            # 3d. Per-language void aliases: C-only 'typedef void Element' must not reject C++ 'using Element = int; #define IM_PTR Element *'.
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#ifndef __cplusplus\n"
                "typedef void Element;\n"
                "#else\n"
                "using Element = int;\n"
                "#define IM_CXX_INT_PTR Element *\n"
                "#endif\n"
                "int im_lang_sep_ok(void);\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)
            # 3e. Global 'using Element = void' shadowed by 'namespace wire { using Element = int; }' must PASS in sizeof(Element *).
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#ifdef __cplusplus\n"
                "using Element = void;\n"
                "namespace wire {\n"
                "using Element = int;\n"
                "struct OkPacket {\n"
                "    unsigned char slot[\n"
                "        sizeof(Element *)\n"
                "    ];\n"
                "};\n"
                "}\n"
                "#endif\n"
                "int im_shadow_ok(void);\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)

            # 3f. Global 'using Element = void' shadowed by inherited base 'struct Base { using Element = int; }' must PASS.
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#ifdef __cplusplus\n"
                "using Element = void;\n"
                "struct ImOkBase { using Element = int; };\n"
                "struct ImOkDerived : ImOkBase { char a[sizeof(Element *)]; };\n"
                "#endif\n"
                "int im_base_shadow_ok(void);\n",
                encoding="utf-8",
            )
            self.assertGreater(header_check.check_one_header(hdr, tmp, inc_dirs), 0)

            (inc_root / "z_types.h").write_text("typedef\n    void\n    im_mvoid;\n", encoding="utf-8")
            (inc_root / "api.h").write_text('#include "z_types.h"\n#define IM_MRAW im_mvoid *\n', encoding="utf-8")
            with self.assertRaises(header_check.HeaderCheckError) as mctx:
                header_check.check_one_header(inc_root / "api.h", tmp, inc_dirs)
            self.assertIn("include/impossible/api.h:2:", str(mctx.exception))

            # 5. #include_next <winerror.h> forwarding past local winerror.h fails include check.
            (inc_root / "winerror.h").write_text("#include_next <winerror.h>\n", encoding="utf-8")
            with self.assertRaises(header_check.HeaderCheckError) as nctx:
                header_check.check_one_header(inc_root / "winerror.h", tmp, inc_dirs)
            self.assertIn("include/impossible/winerror.h:1:", str(nctx.exception))
            (inc_root / "winerror.h").unlink()

            # 6. Syntax error in an included header reports the included header's filename and line.
            (inc_root / "bad_detail.h").write_text("int ok1(void);\nint ok2(void);\nint broken(;\n", encoding="utf-8")
            hdr.write_text('#include "bad_detail.h"\n', encoding="utf-8")
            with self.assertRaises(header_check.HeaderCheckError) as sctx:
                header_check.check_one_header(hdr, tmp, inc_dirs)
            self.assertIn("include/impossible/bad_detail.h:3:", str(sctx.exception))

            # 6b. Later #include reopening namespace wire with 'using Element = int;' must NOT hide global void at earlier field.
            (inc_root / "late_wire.h").write_text("#ifdef __cplusplus\nnamespace wire { using Element = int; }\n#endif\n", encoding="utf-8")
            hdr.write_text(
                "#include <impossible/base.h>\n"
                "#ifdef __cplusplus\n"
                "using Element = void;\n"
                "namespace wire {\n"
                "struct Packet { unsigned char slot[sizeof(Element *)]; };\n"
                "}\n"
                "#include \"late_wire.h\"\n"
                "#endif\n",
                encoding="utf-8",
            )
            with self.assertRaises(header_check.HeaderCheckError) as lwctx:
                header_check.check_one_header(hdr, tmp, inc_dirs)
            self.assertIn("include/impossible/edge.h:5:", str(lwctx.exception))

            # 7. Failing edge cases with exact expected file:line.
            bad_cases = [
                ("locale_t_transitive", "#include <stdint.h>\n#ifdef __cplusplus\n_locale_t im_get(void);\n#endif\n", "include/impossible/edge.h:3:"),
                ("locale_t_field", "#include <stdint.h>\n#ifdef __cplusplus\nstruct ImLocField {\n    _locale_t loc;\n};\n#endif\n", "include/impossible/edge.h:4:"),
                ("locale_t_callback", "#include <stdint.h>\n#ifdef __cplusplus\ntypedef void (*im_loc_cb)(_locale_t);\n#endif\n", "include/impossible/edge.h:3:"),
                ("ndebug_branch", "#include <impossible/base.h>\n#ifdef NDEBUG\nvoid *im_nd(void);\n#endif\n", "include/impossible/edge.h:3:"),
                ("unicode_branch", "#include <impossible/base.h>\n#ifdef UNICODE\nvoid *im_u(void);\n#endif\n", "include/impossible/edge.h:3:"),
                ("c23_branch", "#include <impossible/base.h>\n#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L\nvoid *im_c23(void);\n#endif\n", "include/impossible/edge.h:3:"),
                ("coord_brace_typedef", "#include <impossible/base.h>\ntypedef struct { short X, Y; } COORD;\n", "include/impossible/edge.h:2:"),
                ("nested_ns_alias", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace a {\nnamespace b { using V = void; }\nb::V *im_nb();\n}\n#endif\n", "include/impossible/edge.h:5:"),
                ("fn_local_alias_shadow", "#include <impossible/base.h>\ntypedef void V;\nstatic inline int im_h(void) { typedef int V; return (V)0; }\nV *im_global_void(void);\n", "include/impossible/edge.h:4:"),
                ("cxx_base_template_void", "#include <impossible/base.h>\n#ifdef __cplusplus\ntemplate<class T> struct ImB {};\nstruct ImDerived : ImB<void *> {};\n#endif\n", "include/impossible/edge.h:4:"),
                ("cxx_conversion_op", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImObj {\n    operator void *() const;\n};\n#endif\n", "include/impossible/edge.h:4:"),
                ("cxx_template_default", "#include <impossible/base.h>\n#ifdef __cplusplus\ntemplate<class T = void *>\nstruct ImBox {};\n#endif\n", "include/impossible/edge.h:3:"),
                ("unused_macro_typedef_void", "#include <impossible/base.h>\ntypedef void im_void;\n#define IM_RAW im_void *\n", "include/impossible/edge.h:3:"),
                ("unused_macro_define_void_alias", "#include <impossible/base.h>\n#define IM_ELEMENT void\n#define IM_RAW IM_ELEMENT *\n", "include/impossible/edge.h:3:"),
                ("unused_macro_define_void_const_alias", "#include <impossible/base.h>\n#define IM_ELEMENT void const\n#define IM_RAW IM_ELEMENT *\n", "include/impossible/edge.h:3:"),
                ("macro_token_paste_sibling", "#include <impossible/base.h>\n#define IM_NUM(x) x ## .0\n#define IM_RAW void *\n", "include/impossible/edge.h:3:"),
                ("macro_inactive_else_arity", "#include <impossible/base.h>\n#if 1\n#define IM_RAW(x) void *x\n#else\n#define IM_RAW int\n#endif\n", "include/impossible/edge.h:3:"),
                ("macro_nospace_after_rparen", "#include <impossible/base.h>\n#define IM_RAW(x)void *x\n", "include/impossible/edge.h:2:"),
                ("macro_scoped_void_alias", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace A { using Element = void; }\nnamespace B { using Element = int; }\n#define IM_BAD_SCOPED_PTR A::Element *\n#endif\n", "include/impossible/edge.h:5:"),
                ("macro_scoped_void_alias_spaced", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace A { using Element = void; }\n#define IM_BAD_SPACED_PTR A :: Element *\n#endif\n", "include/impossible/edge.h:4:"),
                ("macro_const_global_scoped_void", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace A { using Element = void; }\n#define IM_BAD_CONST_GLOBAL const ::A::Element *\n#endif\n", "include/impossible/edge.h:4:"),
                ("macro_constexpr_global_scoped_void", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace A { using Element = void; }\n#define IM_BAD_CONSTEXPR constexpr ::A::Element *\n#endif\n", "include/impossible/edge.h:4:"),
                ("macro_thread_local_scoped_void", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace A { using Element = void; }\n#define IM_BAD_TL thread_local ::A::Element *\n#endif\n", "include/impossible/edge.h:4:"),
                ("macro_parenthesized_void_ptr", "#include <impossible/base.h>\n#define IM_FIELD(p) void (*p)\n", "include/impossible/edge.h:2:"),
                ("macro_second_declarator_void_ptr", "#include <impossible/base.h>\n#define IM_FIELDS(cb, ctx) void (*cb)(int), *ctx\n", "include/impossible/edge.h:2:"),
                ("macro_namespace_alias_void_ptr", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace A { using Element = void; }\nnamespace Alias = A;\n#define IM_CONTEXT_TYPE Alias::Element *\n#endif\n", "include/impossible/edge.h:5:"),
                ("macro_chained_ns_alias_void_ptr", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace A { using Element = void; }\nnamespace B = A;\nnamespace C = B;\n#define IM_CHAIN_FIELD C::Element *ctx\n#endif\n", "include/impossible/edge.h:6:"),
                ("macro_sizeof_void_ptr_bound", "#include <impossible/base.h>\n#define IM_BOUND_FIELD(n) int n[sizeof(void *)]\n", "include/impossible/edge.h:2:"),
                ("plain_decl_sizeof_void_ptr_bound", "#include <impossible/base.h>\nstruct ImPacket {\n    unsigned char slot[sizeof(void *)];\n};\n", "include/impossible/edge.h:3:"),
                ("ns_local_alias_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace wire {\nusing Element = void;\nstruct Packet {\n    unsigned char slot[sizeof(Element *)];\n};\n}\n#endif\n", "include/impossible/edge.h:6:"),
                ("ns_local_alias_multiline_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace wire {\nusing Element = void;\nstruct Packet {\n    unsigned char slot[\n        sizeof(Element *)\n    ];\n};\n}\n#endif\n", "include/impossible/edge.h:7:"),
                ("same_line_after_ns_close_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nusing Element = void;\nnamespace wire { using Element = int; } unsigned char slot[sizeof(Element *)];\n#endif\n", "include/impossible/edge.h:4:"),
                ("long_comment_before_ns_close_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nusing Element = void;\nnamespace wire { using Element = int; /* " + ("x" * 120) + " */ } unsigned char slot[sizeof(Element *)];\n#endif\n", "include/impossible/edge.h:4:"),
                ("utf8_string_before_ns_close_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nusing Element = void;\nnamespace wire { using Element = int; constexpr const char *s = \"" + ("\u00e9" * 48) + "\"; } unsigned char slot[sizeof(Element *)];\n#endif\n", "include/impossible/edge.h:4:"),
                ("fn_local_using_void_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nstatic inline unsigned long long im_fn_local() { using Element = void; char a[sizeof(Element *)]; return sizeof(a); }\n#endif\n", "include/impossible/edge.h:3:"),
                ("saved_alias_before_shadow_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nusing Element = void;\nnamespace N {\nusing Saved = Element;\nusing Element = int;\nstruct S { char a[sizeof(Saved *)]; };\n}\n#endif\n", "include/impossible/edge.h:7:"),
                ("inherited_base_alias_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImBase { using Element = void; };\nstruct ImDerived : ImBase {\n    char a[sizeof(Element *)];\n};\n#endif\n", "include/impossible/edge.h:5:"),
                ("inherited_base_alias_with_sizeof_deref_sibling", "#include <impossible/base.h>\n#ifdef __cplusplus\nextern int *im_p;\nconstexpr unsigned long long im_n = sizeof(*im_p);\nstruct ImBase { using Element = void; };\nstruct ImDerived : ImBase {\n    char a[sizeof(Element *)];\n};\n#endif\n", "include/impossible/edge.h:7:"),
                ("verified_sizeof_sibling_same_bound_cast", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImTwoSizeof {\n    char a[sizeof(int *) + sizeof(static_cast<void *>(nullptr))];\n};\n#endif\n", "include/impossible/edge.h:4:"),
                ("nested_decltype_cast_in_sizeof", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImDecltypeCast {\n    char a[sizeof(decltype(static_cast<void *>(nullptr) == nullptr))];\n};\n#endif\n", "include/impossible/edge.h:4:"),
                ("nested_c_cast_array_in_sizeof", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImCCastArr {\n    char a[sizeof(int[((void *)nullptr == nullptr) ? 1 : 2])];\n};\n#endif\n", "include/impossible/edge.h:4:"),
                ("inherited_alias_in_decltype_cast_sizeof", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImBaseCast { using Element = void; };\nstruct ImPktCast : ImBaseCast {\n    char a[sizeof(decltype(static_cast<Element *>(nullptr) == nullptr))];\n};\n#endif\n", "include/impossible/edge.h:5:"),
                ("transitive_using_ns_in_decltype_cast_sizeof", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace ImA { using Element = void; }\nnamespace ImB { using namespace ImA; }\nusing namespace ImB;\nstruct ImUsingPkt {\n    char a[sizeof(decltype(static_cast<Element *>(nullptr) == nullptr))];\n};\n#endif\n", "include/impossible/edge.h:7:"),
                ("later_using_decl_after_packet_sizeof", "#include <impossible/base.h>\n#ifdef __cplusplus\nusing Element = void;\nnamespace ImUA { using Element = int; }\nnamespace ImUB {\nstruct ImUsingLaterPkt {\n    char a[sizeof(decltype(static_cast<Element *>(nullptr) == nullptr))];\n};\nusing ImUA::Element;\n}\n#endif\n", "include/impossible/edge.h:7:"),
                ("later_ns_alias_after_field_sizeof_bound", "#include <impossible/base.h>\n#ifdef __cplusplus\nusing Element = void;\nnamespace wire {\nstruct Packet {\n    unsigned char slot[sizeof(Element *)];\n};\nusing Element = int;\n}\n#endif\n", "include/impossible/edge.h:6:"),
                ("deep_ns_alias_chain_12", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace N0 { using Element = void; }\n" + "".join(f"namespace N{i} = N{i - 1};\n" for i in range(1, 13)) + "N12::Element *im_deep_leak();\n#endif\n", "include/impossible/edge.h:16:"),
                ("angle_include_shadowed_by_src", "#include <winerror.h>\nint im_ok(void);\n", "include/impossible/edge.h:1:"),
                ("raw_noderef_attr", "#include <impossible/base.h>\n__attribute__((noderef)) void *im_raw1(void);\n", "include/impossible/edge.h:2:"),
                ("raw_addrspace_attr", "#include <impossible/base.h>\n__attribute__((address_space(101))) void *im_raw2(void);\n", "include/impossible/edge.h:2:"),
                ("multiline_param_line", "#include <impossible/base.h>\nvoid im_ml(\n    int a,\n    void *p\n);\n", "include/impossible/edge.h:4:"),
                ("parse_error_line", "#include <impossible/base.h>\nint im_ok(void);\nint broken(;\n", "include/impossible/edge.h:3:"),
                ("optimize_branch", "#include <impossible/base.h>\n#if __OPTIMIZE__\nstruct im_packet { void *cookie; };\n#endif\n", "include/impossible/edge.h:3:"),
                ("gdiplus_subdir_type", "#include <impossible/base.h>\n#ifdef __cplusplus\nnamespace Gdiplus { struct GdiplusStartupInput; }\nvoid im_start(Gdiplus::GdiplusStartupInput *);\n#endif\n", "include/impossible/edge.h:3:"),
                ("enum_generic_void_cast", "#include <impossible/base.h>\n#ifndef __cplusplus\nenum im_policy { im_default = _Generic((void *)0, default: 0) };\n#endif\n", "include/impossible/edge.h:3:"),
                ("file_scope_static_assert_void_cast", "#include <impossible/base.h>\n#ifdef __cplusplus\nstatic_assert(static_cast<void *>(nullptr) == nullptr);\n#endif\n", "include/impossible/edge.h:3:"),
                ("hwnd_struct_field_direct", "#include <impossible/base.h>\nstruct im_hwnd_field {\n    struct HWND__ *win;\n};\n", "include/impossible/edge.h:3:"),
                ("cxx_only_hwnd_struct_field", "#include <impossible/base.h>\n#ifdef __cplusplus\nstruct ImCxxWidget {\n    struct HWND__ *win;\n};\n#endif\n", "include/impossible/edge.h:4:"),
                ("computed_include", "#define INC_NAME <stdint.h>\n#include INC_NAME\n", "include/impossible/edge.h:2:"),
            ]
            for label, body, exp_loc in bad_cases:
                hdr.write_text(body, encoding="utf-8")
                with self.assertRaises(header_check.HeaderCheckError, msg=f"{label} should fail") as ctx:
                    header_check.check_one_header(hdr, tmp, inc_dirs)
                self.assertIn(exp_loc, str(ctx.exception), f"{label}: wrong location in {ctx.exception}")


if __name__ == "__main__":
    unittest.main()
