"""The samples run on Windows, and the import check refuses what it must."""
import hashlib
import json
import os
import platform
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / ("windows" if os.name == "nt" else "linux")))
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap
import check_imports
import private_desktop

ON_WINDOWS = os.name == "nt" or "microsoft" in platform.release().lower()


def program(name):
    return (BUILD / f"{name}.exe").read_bytes()


def test_program(name):
    return (BUILD / "test" / f"{name}.exe").read_bytes()


class ImportCheck(unittest.TestCase):
    def test_samples_fit_their_tier(self):
        self.assertEqual(check_imports.problems(program("hello-console"), 0), [])
        self.assertEqual(check_imports.problems(program("hello-window"), 1), [])

    def test_a_function_outside_the_list_is_refused(self):
        self.assertEqual(
            check_imports.problems(test_program("forbidden"), 4, allow_test_build=True),
            ["user32.dll: MessageBoxW is not in tier 4"],
        )
        self.assertEqual(
            check_imports.problems(test_program("forbidden"), 4),
            ["user32.dll: MessageBoxW is not in tier 4", check_imports.TEST_BUILD_REASON],
        )

    def test_a_higher_tier_is_refused(self):
        self.assertIn("user32.dll: CreateWindowExW is not in tier 0", check_imports.problems(program("hello-window"), 0))

    def test_an_import_by_ordinal_is_refused(self):
        data = bytearray(program("hello-console"))
        image = check_imports.Image(data)
        table = image.rva(check_imports.IMPORT)
        lookup = struct.unpack_from("<I", image.memory, table)[0]
        struct.pack_into("<Q", data, self.in_file(data, lookup), 1 << 63 | 7)
        self.assertIn("kernel32.dll: imported by ordinal", check_imports.problems(bytes(data), 0))

    def test_a_dll_that_is_loaded_for_nothing_is_refused(self):
        data = bytearray(program("hello-console"))
        image = check_imports.Image(data)
        table = image.rva(check_imports.IMPORT)
        for field in (0, 4):  # the lookup table and the address table
            start = struct.unpack_from("<I", image.memory, table + 4 * field)[0]
            struct.pack_into("<Q", data, self.in_file(data, start), 0)
        self.assertEqual(check_imports.problems(bytes(data), 0), ["kernel32.dll: is loaded for nothing"])

    def test_bound_imports_are_refused(self):
        data = bytearray(program("hello-console"))
        table = check_imports.Image(data).rva(check_imports.IMPORT)
        struct.pack_into("<I", data, self.in_file(data, table) + 4, 0xFFFFFFFF)
        self.assertIn("kernel32.dll: has bound imports", check_imports.problems(bytes(data), 0))

    def test_a_section_outside_the_image_is_refused(self):
        data = bytearray(program("hello-console"))
        struct.pack_into("<I", data, struct.unpack_from("<I", data, 0x3C)[0] + 24 + 56, 0x1000)
        with self.assertRaisesRegex(ValueError, "outside the image"):
            check_imports.problems(bytes(data), 0)

    def test_a_truncated_program_is_refused(self):
        with self.assertRaisesRegex(ValueError, "shorter than its sections"):
            check_imports.problems(program("hello-console")[:0x500], 0)

    @staticmethod
    def in_file(data, rva):
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        count, size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
        for i in range(count):
            _, address, raw_size, raw = struct.unpack_from("<IIII", data, pe + 24 + size + 40 * i + 8)
            if address <= rva < address + raw_size:
                return raw + rva - address
        raise ValueError(hex(rva))

    def test_delay_loading_and_thread_local_storage_are_refused(self):
        for index, words in ((check_imports.DELAY_IMPORT, "uses delay-loaded DLLs"), (check_imports.TLS, "uses thread-local storage"),
                             (check_imports.BOUND_IMPORT, "has bound imports")):
            data = bytearray(program("hello-console"))
            optional = struct.unpack_from("<I", data, 0x3C)[0] + 24
            struct.pack_into("<I", data, optional + 112 + 8 * index, 0x1000)
            self.assertEqual(check_imports.problems(bytes(data), 0), [words])


@unittest.skipUnless(os.name == "nt", "the refusals are Windows'")
class FileWait(unittest.TestCase):
    """src/file.c with a controlled clock and Sleep: each try of a wait is counted, with no real time passing."""

    OK, EXISTS, MISSING, FAILED = 0, 1, 2, 4

    def case(self, name):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "f.txt"
            import private_desktop
            r = private_desktop.run([str(BUILD / "test" / "file-wait.exe"), name, str(path)], capture_output=True, timeout=60)
            self.assertEqual(r.returncode, 0, r)
            result, opens, sleeps, refused_reads, odd_sleeps = map(int, r.stdout.split())
            self.assertEqual(odd_sleeps, 0, "every sleep of a wait is 4 ms")
            files = {p.name: p.read_bytes() for p in Path(folder).iterdir()}
            return result, opens, sleeps, refused_reads, files

    def test_a_hold_through_the_wait_is_tried_for_2_s_and_no_longer(self):
        result, opens, sleeps, _, _ = self.case("read-held")
        self.assertEqual((result, sleeps, opens), (self.FAILED, 500, 500), "a try every 4 ms for 2 s, none after")

    def test_a_hold_released_during_the_wait_is_read_after_refusals(self):
        result, opens, sleeps, _, _ = self.case("read-released")
        self.assertEqual(result, self.OK, "and the bytes are the file's")
        self.assertEqual((opens, sleeps), (251, 250), "refused until the release at 1 s, read on the next try")

    def test_no_try_after_the_wait_ran_out_while_asleep(self):
        result, opens, sleeps, _, _ = self.case("read-released-past-the-wait")
        self.assertEqual(result, self.FAILED, "the hold ended during the last sleep: a try after waking would succeed")
        self.assertEqual((opens, sleeps), (286, 286))

    def test_a_locked_range_is_read_whole_after_its_refusals(self):
        result, opens, sleeps, refused_reads, _ = self.case("read-locked")
        self.assertEqual(result, self.OK, "every byte once, in order (99: the bytes differ)")
        self.assertEqual((opens, refused_reads, sleeps), (1, 250, 250), "the prefix read, the locked part refused until 1 s")
        result, opens, sleeps, refused_reads, _ = self.case("read-locked-past-the-wait")
        self.assertEqual((result, refused_reads, sleeps), (self.FAILED, 500, 500))

    def test_one_wait_covers_the_open_and_the_read(self):
        result, opens, sleeps, refused_reads, _ = self.case("read-held-then-locked")
        self.assertEqual((result, opens, refused_reads, sleeps), (self.FAILED, 251, 250, 500), "2 s from the first refusal of the open")

    def test_what_is_no_hold_is_not_waited_for(self):
        self.assertEqual(self.case("read-missing")[:3], (self.MISSING, 1, 0), "one open, no retry")
        result, opens, sleeps, _, files = self.case("create-taken")
        self.assertEqual((result, sleeps, files), (self.EXISTS, 0, {"f.txt": b"old bytes"}))

    def test_a_replace_released_during_the_wait_publishes(self):
        result, opens, sleeps, _, files = self.case("replace-released")
        self.assertEqual((result, sleeps, files), (self.OK, 250, {"f.txt": b"new bytes"}))


@unittest.skipUnless(os.name == "nt", "a file held against another open needs a Windows disk")
class HeldFiles(unittest.TestCase):
    """A file another program holds or locks for a moment is waited out for up to 2 s from the first refusal."""

    OK, EXISTS, MISSING, FAILED = 0, 1, 2, 4

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.file = self.folder / "f.txt"
        self.file.write_bytes(b"old bytes")

    def held(self, op, hold_ms, payload=None, path=None):
        import private_desktop
        r = private_desktop.run([str(BUILD / "test" / "held-file.exe"), op, str(path or self.file), str(hold_ms), *([payload] if payload is not None else [])],
                                capture_output=True, timeout=60)
        self.assertEqual(r.returncode, 0, r)
        result, ms, released, digest = map(int, r.stdout.split())
        return result, ms, released, digest

    @staticmethod
    def fnv(data):
        h = 14695981039346656037
        for b in data:
            h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        return h

    def no_part(self):
        self.assertEqual([p.name for p in self.folder.iterdir() if p.name.endswith(".part")], [])

    def test_a_short_hold_is_waited_out(self):
        # The hold is released 1 s after the call began, past what the old 50 tries waited on a busy host (about 750 ms).
        # FileWait proves the refusals and the tries; here a real hold of another open is waited out end to end.
        result, ms, _, digest = self.held("read", 1000)
        self.assertEqual((result, digest), (self.OK, self.fnv(b"old bytes")))
        result, ms, _, _ = self.held("replace", 1000, "new bytes")
        self.assertEqual(result, self.OK)
        self.assertEqual(self.file.read_bytes(), b"new bytes")
        self.no_part()

    def test_a_long_hold_fails_after_the_wait_and_keeps_the_file(self):
        for op in ("read", "replace"):
            with self.subTest(op=op):
                result, ms, released, _ = self.held(op, 3000, "new bytes" if op == "replace" else None)
                self.assertEqual((result, released), (self.FAILED, 0), "failed while still held")
                self.assertGreaterEqual(ms, 2000)
                self.assertLessEqual(ms, 4000, "no gross overrun; FileWait proves no try after 2 s")
                self.assertEqual(self.file.read_bytes(), b"old bytes")
                self.no_part()
        result, _, _, digest = self.held("read", 0)
        self.assertEqual((result, digest), (self.OK, self.fnv(b"old bytes")), "a read retried after the release succeeds")
        self.assertEqual(self.held("replace", 0, "new bytes")[0], self.OK, "a write retried after the release succeeds")
        self.assertEqual(self.file.read_bytes(), b"new bytes")

    def test_a_locked_range_is_waited_out_and_read_whole(self):
        import msvcrt
        import threading
        data = b"".join(i.to_bytes(4, "little") for i in range(262144))  # 1 MiB, every 4 bytes distinct, past a read's first part
        self.file.write_bytes(data)
        for hold, want in ((1.5, self.OK), (None, self.FAILED)):
            with self.subTest(hold=hold):
                fd = os.open(self.file, os.O_RDWR | os.O_BINARY)
                unlocked = threading.Event()

                def unlock():
                    if not unlocked.is_set():
                        os.lseek(fd, 600_000, 0)
                        msvcrt.locking(fd, msvcrt.LK_UNLCK, 4096)
                        unlocked.set()
                try:
                    os.lseek(fd, 600_000, 0)
                    msvcrt.locking(fd, msvcrt.LK_NBLCK, 4096)
                    # FileWait proves the refused reads; here a real lock of another process is waited out end to end.
                    # The reader is started first and the unlock timed from then, so it starts while the lock is there.
                    reader = private_desktop.popen([str(BUILD / "test" / "held-file.exe"), "read", str(self.file), "0"], stdout=subprocess.PIPE,
                                                   stderr=subprocess.PIPE)
                    timer = None
                    try:
                        timer = threading.Timer(hold, unlock) if hold else None
                        if timer:
                            timer.start()
                        out, err = reader.communicate(timeout=60)
                        self.assertEqual(reader.returncode, 0, err)
                        result, ms, _, digest = map(int, out.split())
                    finally:
                        if reader.poll() is None:  # never outlives the test: killed and reaped before the lock goes
                            reader.kill()
                        reader.wait(timeout=30)
                        if timer:
                            timer.cancel()
                            timer.join()  # before the descriptor it unlocks is closed
                        unlock()
                finally:
                    os.close(fd)
                self.assertEqual(result, want)
                if want == self.OK:
                    self.assertEqual(digest, self.fnv(data), "every byte once, in order")
                else:
                    self.assertGreaterEqual(ms, 2000)
                    self.assertLessEqual(ms, 4000, "no gross overrun; FileWait proves no try after 2 s")

    def test_what_is_no_hold_is_answered_at_once(self):
        free = self.folder / "free.txt"
        self.assertEqual(self.held("create", 0, "first", path=free)[0], self.OK)
        result, ms, _, _ = self.held("create", 0, "second", path=free)
        self.assertEqual(result, self.EXISTS)
        self.assertEqual(free.read_bytes(), b"first", "the winner is kept")
        result, ms, _, _ = self.held("create", 3000, "third")  # a taken name, even held, is no hold
        self.assertEqual(result, self.EXISTS)  # not waited for: FileWait counts its sleeps, none
        self.no_part()
        self.assertEqual(self.held("read", 0, path=self.folder / "missing.txt")[0], self.MISSING)
        os.chmod(self.file, 0o444)  # read-only: replacing it is access denied, which a permission also gives
        self.addCleanup(os.chmod, self.file, 0o666)
        result, ms, _, _ = self.held("replace", 0, "new bytes")
        self.assertEqual(result, self.FAILED)
        self.assertGreaterEqual(ms, 2000)
        self.assertLessEqual(ms, 4000, "no gross overrun; FileWait proves no try after 2 s")
        self.assertEqual(self.file.read_bytes(), b"old bytes")
        self.no_part()


@unittest.skipUnless(ON_WINDOWS, "needs Windows, directly or through WSL")
class Version(unittest.TestCase):
    """One version: project.json holds it, base.h and the changelog follow it."""

    def test_project_json_base_h_and_changelog_agree(self):
        version = json.loads((ROOT / "project.json").read_text(encoding="utf-8"))["version"]
        self.assertRegex(version, r"^\d+\.\d+\.\d+$")
        header = (ROOT / "include/impossible/base.h").read_text(encoding="utf-8")
        for name, value in zip(("MAJOR", "MINOR", "PATCH"), version.split(".")):
            self.assertRegex(header, rf"#define IMPOSSIBLE_SDK_VERSION_{name} {value}\n")
        self.assertIn(f'#define IMPOSSIBLE_SDK_VERSION "{version}"', header)
        self.assertRegex((ROOT / "CHANGELOG.md").read_text(encoding="utf-8"), rf"(?m)^## {re.escape(version)}\b")


class Samples(unittest.TestCase):
    def run_sample(self, name, *arguments):
        import private_desktop
        with tempfile.TemporaryDirectory() as folder:
            return private_desktop.run([str(BUILD / f"{name}.exe"), *arguments], capture_output=True, timeout=60, cwd=folder)

    def test_console(self):
        result = self.run_sample("hello-console")
        self.assertEqual((result.returncode, result.stdout.decode("utf-8")), (0, "Hello from Impossible SDK: café 🚀\n"))

    def test_base(self):
        self.assertEqual(self.run_sample("selftest", "--first", "not inside quotes", 'a"b', "tail\\", "--last").returncode, 0)

    def test_a_window_can_be_opened_again(self):
        self.assertEqual(self.run_sample("reopen").returncode, 0)

    def test_window_draws_a_frame(self):
        self.assertEqual(self.run_sample("hello-window", "--one-frame").returncode, 0)


class Tools(unittest.TestCase):
    def test_another_program_in_a_tools_place_is_refused(self):
        part = {"name": "demo", "version": "1", "sha256": "0" * 64, "probe": "demo", "runs": {n: hashlib.sha256(b"pinned").hexdigest() for n in ("demo", "wrapper")}}
        with tempfile.TemporaryDirectory() as folder, mock.patch.dict(os.environ, {"IMPOSSIBLE_TOOLS": folder}):
            self.assertFalse(bootstrap.installed(part))
            home = bootstrap.home(part)
            home.mkdir()
            for name in part["runs"]:
                (home / name).write_bytes(b"pinned")
            (home / bootstrap.PIN_RECEIPT).write_text(
                json.dumps({"name": part["name"], "version": part["version"], "sha256": part["sha256"]}),
                encoding="utf-8",
            )
            self.assertTrue(bootstrap.installed(part))
            for name in part["runs"]:
                (home / name).write_bytes(b"other")
                self.assertRaisesRegex(ValueError, "is not the pinned demo", bootstrap.installed, part)
                (home / name).write_bytes(b"pinned")

    def test_every_compiler_program_the_build_names_is_pinned(self):
        text = (ROOT / "cmake/toolchain.cmake").read_text(encoding="utf-8")
        named = set(re.findall(r"/bin/([a-z0-9_-]+)", text))
        self.assertGreater(len(named), 3)
        for part in json.loads((ROOT / "toolchain.json").read_text(encoding="utf-8"))["linux"]:
            if part["name"] == "llvm-mingw":
                self.assertEqual(named - {Path(n).name for n in part["runs"]}, set())


class TiersReader(unittest.TestCase):
    """D09 T02 §5: tools/tiers.py validation, runtime lookup pair enforcement, CLI error paths, and LINK_DEPENDS."""

    @staticmethod
    def _tokenize_c(source):
        """Lex C source into (kind, text) tokens, discarding // and /* */ comments while preserving string/char literals."""
        tokens = []
        i = 0
        n = len(source)
        two_char_ops = {"==", "!=", "<=", ">=", "&&", "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "->", "++", "--"}
        while i < n:
            ch = source[i]
            if ch.isspace():
                i += 1
            elif ch == "/" and i + 1 < n and source[i + 1] == "/":
                i += 2
                while i < n and source[i] != "\n":
                    i += 1
            elif ch == "/" and i + 1 < n and source[i + 1] == "*":
                i += 2
                while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                    i += 1
                i += 2 if i + 1 < n else 1
            elif ch in ('"', "'") or (ch == "L" and i + 1 < n and source[i + 1] in ('"', "'")):
                start = i
                if ch == "L":
                    i += 1
                quote = source[i]
                i += 1
                while i < n:
                    c = source[i]
                    i += 1
                    if c == "\\" and i < n:
                        i += 1
                    elif c == quote:
                        break
                tokens.append(("STR" if quote == '"' else "CHAR", source[start:i]))
            elif ch.isalpha() or ch == "_":
                start = i
                i += 1
                while i < n and (source[i].isalnum() or source[i] == "_"):
                    i += 1
                tokens.append(("ID", source[start:i]))
            elif ch.isdigit():
                start = i
                i += 1
                while i < n and (source[i].isalnum() or source[i] in "._"):
                    i += 1
                tokens.append(("NUM", source[start:i]))
            elif ch in "{}()[],;":
                tokens.append(("PUNCT", ch))
                i += 1
            elif i + 1 < n and source[i:i + 2] in two_char_ops:
                tokens.append(("OP", source[i:i + 2]))
                i += 2
            else:
                tokens.append(("OP", ch))
                i += 1
        return tokens

    @staticmethod
    def _parse_call_arg_tokens(tokens, open_paren_idx):
        """Parse balanced (...) call arguments from a token list; return (list_of_arg_token_lists, next_idx)."""
        depth = 0
        args = []
        cur = []
        i = open_paren_idx
        while i < len(tokens):
            tok = tokens[i]
            if tok == ("PUNCT", "("):
                if depth > 0:
                    cur.append(tok)
                depth += 1
            elif tok == ("PUNCT", ")"):
                depth -= 1
                if depth == 0:
                    args.append(cur)
                    return args, i + 1
                cur.append(tok)
            elif tok == ("PUNCT", ",") and depth == 1:
                args.append(cur)
                cur = []
            else:
                cur.append(tok)
            i += 1
        raise ValueError("unclosed parenthesis in C call")

    @staticmethod
    def _extract_string_literal(arg_tokens, allow_wide=True):
        """Return unquoted string content if arg_tokens is a single string literal, else None."""
        if len(arg_tokens) != 1 or arg_tokens[0][0] != "STR":
            return None
        raw = arg_tokens[0][1]
        if raw.startswith('L"'):
            return raw[2:-1] if allow_wide else None
        if raw.startswith('"'):
            return raw[1:-1]
        return None

    @staticmethod
    def _strip_leading_casts(expr_tokens):
        """Strip leading C cast groups like (HMODULE) or (void *) from a token slice."""
        j = 0
        while j < len(expr_tokens) and expr_tokens[j] == ("PUNCT", "("):
            depth = 0
            k = j
            while k < len(expr_tokens):
                if expr_tokens[k] == ("PUNCT", "("):
                    depth += 1
                elif expr_tokens[k] == ("PUNCT", ")"):
                    depth -= 1
                    if depth == 0:
                        break
                k += 1
            else:
                break
            j = k + 1
        return expr_tokens[j:]

    @classmethod
    def _extract_unsafe_macros(cls, source):
        """Find #define macros that could mutate handles (unsafe_macros) and identifiers assigned/address-taken in them."""
        # Join backslash-newline continuations and scan preprocessor #define lines.
        joined = re.sub(r"\\\r?\n", " ", source)
        unsafe_macros = set()
        tainted_vars = set()
        for line in joined.splitlines():
            m = re.match(r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)(.*)$", line)
            if not m:
                continue
            name, rest = m.group(1), m.group(2)
            body_tokens = cls._tokenize_c(rest)
            # Any macro whose body contains '=', '&', or a call/identifier can mutate or alias state.
            has_mutation = any(t in {("OP", "="), ("OP", "&")} for t in body_tokens)
            is_simple_const = len(body_tokens) <= 1 and (not body_tokens or body_tokens[0][0] in {"NUM", "STR", "CHAR"})
            if not is_simple_const:
                unsafe_macros.add(name)
            if has_mutation:
                for k, v in body_tokens:
                    if k == "ID":
                        tainted_vars.add(v)
        return unsafe_macros, tainted_vars

    _BASE_TYPES = frozenset({
        "void", "bool", "char", "short", "int", "long", "unsigned", "signed", "size_t",
        "HMODULE", "HANDLE", "HWND", "DWORD", "HRESULT", "BOOL", "UINT", "WPARAM", "LPARAM",
    })
    _SAFE_KEYWORDS = _BASE_TYPES | frozenset({
        "if", "else", "while", "const", "static", "volatile", "struct", "typedef", "NULL", "true", "false",
    })
    _ALL_KEYWORDS = _SAFE_KEYWORDS | frozenset({
        "for", "do", "switch", "case", "default", "break", "continue", "return", "goto", "union", "enum", "extern", "inline", "sizeof",
    })

    @classmethod
    def _scan_runtime_lookups(cls, source, filename="<src>"):
        """Scan C token stream in scope order. Returns (loaded_dlls, lookup_pairs); raises ValueError on unbound/dynamic calls."""
        RAW_LOAD_FNS = {"LoadLibraryW", "LoadLibraryA", "LoadLibraryExW", "LoadLibraryExA"}
        LOAD_FNS = RAW_LOAD_FNS | {"im_gpu_load_system_dll", "im_win_load_system_dll"}
        unsafe_macros, macro_tainted_vars = cls._extract_unsafe_macros(source)
        tokens = cls._tokenize_c(source)
        scopes = [{}]
        decl_scopes = [set()]
        type_scopes = [set(cls._BASE_TYPES)]
        loaded_dlls = []
        pairs = []
        paren_owners = []

        def is_known_type(name):
            return any(name in frame for frame in type_scopes)

        def is_declared(name):
            return is_known_type(name) or any(name in frame for frame in decl_scopes)

        def collect_param_names(open_brace_idx):
            """If tokens[:open_brace_idx] ends with a parameter list `(...)`, return declared parameter names."""
            if open_brace_idx < 2 or tokens[open_brace_idx - 1] != ("PUNCT", ")"):
                return set()
            depth = 0
            k = open_brace_idx - 1
            while k >= 0:
                if tokens[k] == ("PUNCT", ")"):
                    depth += 1
                elif tokens[k] == ("PUNCT", "("):
                    depth -= 1
                    if depth == 0:
                        break
                k -= 1
            else:
                return set()
            # Parameter list of a function definition is preceded by the function name (not a control keyword).
            if k == 0 or tokens[k - 1][0] != "ID" or tokens[k - 1][1] in cls._ALL_KEYWORDS:
                return set()
            params = set()
            for idx in range(k + 1, open_brace_idx - 1):
                if tokens[idx][0] != "ID":
                    continue
                name = tokens[idx][1]
                if name in cls._ALL_KEYWORDS or name in unsafe_macros:
                    continue
                if tokens[idx + 1] not in {("PUNCT", ","), ("PUNCT", ")")}:
                    continue
                prev = idx - 1
                while prev > k and tokens[prev] in {("OP", "*"), ("ID", "const"), ("ID", "volatile")}:
                    prev -= 1
                if prev > k and tokens[prev][0] == "ID" and is_known_type(tokens[prev][1]):
                    params.add(name)
            return params

        def lookup_handle(name):
            for frame in reversed(scopes):
                if name in frame:
                    return frame[name]
            return None

        def bind_handle(name, dll):
            # A variable may be bound only once in its scope and never if mutated in a #define macro body.
            if name in macro_tainted_vars or name in scopes[-1]:
                scopes[-1][name] = None
                return
            for frame in scopes[:-1]:
                if name in frame and frame[name] != dll:
                    frame[name] = None
            scopes[-1][name] = dll

        def invalidate_handle(name):
            for frame in scopes:
                if name in frame:
                    frame[name] = None

        def invalidate_all_handles():
            for frame in scopes:
                for k in list(frame.keys()):
                    frame[k] = None

        def find_fresh_hmodule_decl(call_idx):
            """If tokens[:call_idx] ends with [boundary] [static|const]* HMODULE <var> = [casts]*, return <var>, else None."""
            if paren_owners:
                return None
            # Walk backward over any leading casts right before the LoadLibrary* call.
            k = call_idx - 1
            while k >= 0 and tokens[k] == ("PUNCT", ")"):
                depth = 0
                while k >= 0:
                    if tokens[k] == ("PUNCT", ")"):
                        depth += 1
                    elif tokens[k] == ("PUNCT", "("):
                        depth -= 1
                        if depth == 0:
                            k -= 1
                            break
                    k -= 1
                else:
                    return None
            if k < 2 or tokens[k] != ("OP", "=") or tokens[k - 1][0] != "ID":
                return None
            var = tokens[k - 1][1]
            j = k - 2
            if j < 0 or tokens[j] not in {("ID", "HMODULE"), ("ID", "IM_D3D_HMODULE")}:
                return None
            j -= 1
            while j >= 0 and tokens[j] in {("ID", "static"), ("ID", "const")}:
                j -= 1
            if j < 0 or tokens[j] in {("PUNCT", "{"), ("PUNCT", "}"), ("PUNCT", ";")}:
                return var
            return None

        def is_file_scope_dllimport_decl(fn_idx, end_idx):
            """True only for a file-scope __declspec(dllimport) prototype declaration (never a call or initializer)."""
            if len(scopes) != 1 or paren_owners or end_idx >= n or tokens[end_idx] != ("PUNCT", ";"):
                return False
            k = fn_idx - 1
            while k >= 0 and tokens[k] not in {("PUNCT", ";"), ("PUNCT", "}"), ("PUNCT", "{")}:
                if tokens[k] == ("OP", "="):
                    return False
                k -= 1
            stmt = tokens[k + 1:fn_idx]
            for pos in range(len(stmt) - 3):
                if stmt[pos:pos + 4] == [
                    ("ID", "__declspec"), ("PUNCT", "("), ("ID", "dllimport"), ("PUNCT", ")")
                ]:
                    return True
            return False

        i = 0
        n = len(tokens)
        while i < n:
            kind, val = tokens[i]
            if (kind, val) == ("PUNCT", "{"):
                scopes.append({})
                decl_scopes.append(collect_param_names(i))
                type_scopes.append(set())
                i += 1
            elif (kind, val) == ("PUNCT", "}"):
                if len(scopes) > 1:
                    scopes.pop()
                    decl_scopes.pop()
                    type_scopes.pop()
                i += 1
            elif (kind, val) == ("PUNCT", "("):
                owner = tokens[i - 1][1] if i > 0 and tokens[i - 1][0] == "ID" else None
                paren_owners.append(owner)
                i += 1
            elif (kind, val) == ("PUNCT", ")"):
                if paren_owners:
                    closed_owner = paren_owners.pop()
                    # Completing any call or function-like macro (even one defined in an included header)
                    # other than if/while/GetProcAddress/LoadLibrary* cannot be proven not to mutate live handles.
                    if closed_owner is not None and closed_owner not in ({"if", "while", "GetProcAddress"} | LOAD_FNS):
                        invalidate_all_handles()
                i += 1
            elif kind == "ID" and val in ("im_gpu_load_system_dll", "im_win_load_system_dll") and len(scopes) == 1:
                # Verify the entire self-contained System32 loader body verbatim (no helper calls,
                # no escaped path pointers) so any edit to path construction or loading fails the check.
                if i + 1 >= n or tokens[i + 1] != ("PUNCT", "("):
                    raise ValueError(f"{filename}: indirect or non-call reference to {val}")
                sig_args, sig_end = cls._parse_call_arg_tokens(tokens, i + 1)
                expected_sig = [[("ID", "const"), ("ID", "wchar_t"), ("OP", "*"), ("ID", "dll_name")]]
                if sig_args != expected_sig or sig_end >= n or tokens[sig_end] != ("PUNCT", "{"):
                    raise ValueError(f"{filename}: malformed {val} definition")
                body_end = sig_end + 1
                depth = 1
                while body_end < n and depth > 0:
                    if tokens[body_end] == ("PUNCT", "{"):
                        depth += 1
                    elif tokens[body_end] == ("PUNCT", "}"):
                        depth -= 1
                    body_end += 1
                hmod_type = "IM_D3D_HMODULE" if val == "im_gpu_load_system_dll" else "HMODULE"
                expected_body = cls._tokenize_c(
                    'wchar_t path[512];\n'
                    'if (!dll_name) return NULL;\n'
                    f'{hmod_type} k32 = GetModuleHandleW(L"kernel32.dll");\n'
                    'if (!k32) return NULL;\n'
                    'uint32_t len = GetModuleFileNameW(k32, path, 512u);\n'
                    'if (len == 0u || len >= 512u) return NULL;\n'
                    'size_t slash = (size_t)-1;\n'
                    'for (size_t i = 0u; i < (size_t)len; i++) {\n'
                    '    if (path[i] == L\'\\\\\' || path[i] == L\'/\') slash = i;\n'
                    '}\n'
                    'if (slash == (size_t)-1) return NULL;\n'
                    'size_t pos = slash + 1u;\n'
                    'size_t n = 0u;\n'
                    'while (dll_name[n] != L\'\\0\') n++;\n'
                    'if (pos + n + 1u > 512u) return NULL;\n'
                    'for (size_t i = 0u; i <= n; i++) path[pos + i] = dll_name[i];\n'
                    'return LoadLibraryW(path);\n'
                )
                actual_body = tokens[sig_end + 1:body_end - 1]
                if actual_body != expected_body:
                    raise ValueError(f"{filename}: {val} body mutated: {actual_body!r}")
                i = body_end
                continue
            elif kind == "ID" and val in LOAD_FNS:
                if i + 1 >= n or tokens[i + 1] != ("PUNCT", "("):
                    raise ValueError(f"{filename}: indirect or non-call reference to {val}")
                args, end_i = cls._parse_call_arg_tokens(tokens, i + 1)
                if is_file_scope_dllimport_decl(i, end_i):
                    i = end_i + 1
                    continue
                dll_lit = cls._extract_string_literal(args[0], allow_wide=True) if args else None
                if not dll_lit:
                    raise ValueError(f"{filename}: non-literal LoadLibrary argument {args[0] if args else []!r}")
                dll = dll_lit.lower()
                if val in RAW_LOAD_FNS and (filename.startswith("src/gpu/") or (filename.startswith("src/") and dll in ("d3d11.dll", "dxgi.dll"))):
                    raise ValueError(f"{filename}: GPU DLL {dll!r} must be loaded through im_gpu_load_system_dll, not raw {val}")
                if val in RAW_LOAD_FNS and filename.startswith("src/") and dll in ("wtsapi32.dll", "uiautomationcore.dll", "oleaut32.dll"):
                    raise ValueError(f"{filename}: system DLL {dll!r} must be loaded through im_win_load_system_dll, not raw {val}")
                loaded_dlls.append(dll)
                # Bind only when this call is the entire initializer of a fresh block-level HMODULE declaration (`;`-terminated).
                decl_var = find_fresh_hmodule_decl(i)
                if decl_var is not None and end_i < n and tokens[end_i] == ("PUNCT", ";"):
                    bind_handle(decl_var, dll)
                # Advance by 1 (not end_i) so inner arguments (e.g. LoadLibraryExW(..., helper(&h))) are still scanned.
                i += 1
            elif kind == "ID" and val == "GetProcAddress":
                if i + 1 >= n or tokens[i + 1] != ("PUNCT", "("):
                    raise ValueError(f"{filename}: indirect or non-call reference to GetProcAddress")
                args, end_i = cls._parse_call_arg_tokens(tokens, i + 1)
                if is_file_scope_dllimport_decl(i, end_i):
                    i = end_i + 1
                    continue
                if len(args) != 2:
                    raise ValueError(f"{filename}: malformed GetProcAddress call")
                h_tokens, sym_tokens = args
                sym_lit = cls._extract_string_literal(sym_tokens, allow_wide=False)
                if not sym_lit or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", sym_lit):
                    raise ValueError(f"{filename}: non-literal GetProcAddress symbol {sym_tokens!r}")
                h_inner = cls._strip_leading_casts(h_tokens)
                if (
                    len(h_inner) >= 2
                    and h_inner[0][0] == "ID"
                    and h_inner[0][1] in LOAD_FNS
                    and h_inner[1] == ("PUNCT", "(")
                ):
                    l_args, l_end = cls._parse_call_arg_tokens(h_inner, 1)
                    if l_end != len(h_inner):
                        raise ValueError(f"{filename}: compound expression in inline LoadLibrary handle {h_tokens!r}")
                    dll_lit = cls._extract_string_literal(l_args[0], allow_wide=True) if l_args else None
                    if not dll_lit:
                        raise ValueError(f"{filename}: non-literal inline LoadLibrary argument {l_args[0] if l_args else []!r}")
                    dll = dll_lit.lower()
                elif len(h_inner) == 1 and h_inner[0][0] == "ID":
                    dll = lookup_handle(h_inner[0][1])
                    if not dll:
                        raise ValueError(
                            f"{filename}: GetProcAddress uses unbound or ambiguous handle {h_inner[0][1]!r} for {sym_lit!r}"
                        )
                else:
                    raise ValueError(
                        f"{filename}: GetProcAddress uses unbound or ambiguous handle {h_tokens!r} for {sym_lit!r}"
                    )
                pairs.append((dll, sym_lit))
                # Advance past GetProcAddress and its inline LoadLibrary name (if any) while still scanning extra args.
                i = end_i if len(h_inner) == 1 else i + 1
            elif kind == "OP" and val == "&":
                # Unary address-of (&var or &(var)) invalidates var; '&&' is tokenized as ("OP", "&&") and never matches here.
                k = i + 1
                while k < n and tokens[k] == ("PUNCT", "("):
                    k += 1
                if k < n and tokens[k][0] == "ID":
                    invalidate_handle(tokens[k][1])
                i += 1
            elif kind == "OP" and val == "=":
                # Any assignment to var or (var) invalidates var unless it is the semicolon-terminated fresh HMODULE LoadLibrary* init.
                lhs = i - 1
                while lhs >= 0 and tokens[lhs] == ("PUNCT", ")"):
                    lhs -= 1
                if lhs >= 0 and tokens[lhs][0] == "ID":
                    lhs_var = tokens[lhs][1]
                    k = i + 1
                    while k < n and tokens[k] == ("PUNCT", "("):
                        depth = 0
                        while k < n:
                            if tokens[k] == ("PUNCT", "("):
                                depth += 1
                            elif tokens[k] == ("PUNCT", ")"):
                                depth -= 1
                                if depth == 0:
                                    k += 1
                                    break
                            k += 1
                        else:
                            break
                    is_decl_load = False
                    if (
                        lhs == i - 1
                        and k + 1 < n
                        and tokens[k][0] == "ID"
                        and tokens[k][1] in LOAD_FNS
                        and tokens[k + 1] == ("PUNCT", "(")
                        and find_fresh_hmodule_decl(k) == lhs_var
                    ):
                        _, load_end = cls._parse_call_arg_tokens(tokens, k + 1)
                        is_decl_load = load_end < n and tokens[load_end] == ("PUNCT", ";")
                    if not is_decl_load:
                        invalidate_handle(lhs_var)
                i += 1
            elif (kind, val) == ("ID", "typedef"):
                # Record typedef name into current scope type_scopes[-1].
                j = i + 1
                fn_ptr_name = None
                last_id = None
                while j < n and tokens[j] != ("PUNCT", ";"):
                    if (
                        tokens[j] == ("OP", "*")
                        and j + 2 < n
                        and tokens[j + 1][0] == "ID"
                        and tokens[j + 2] == ("PUNCT", ")")
                    ):
                        fn_ptr_name = tokens[j + 1][1]
                    elif tokens[j][0] == "ID":
                        last_id = tokens[j][1]
                    j += 1
                chosen = fn_ptr_name or last_id
                if chosen and chosen not in cls._ALL_KEYWORDS and chosen not in unsafe_macros:
                    type_scopes[-1].add(chosen)
                i = j + 1
            else:
                # Record in-scope local/static variable declarations (`<type> [*]* <name> [=|,|;]`) in current block scope.
                if (
                    kind == "ID"
                    and val not in cls._ALL_KEYWORDS
                    and val not in unsafe_macros
                    and not paren_owners
                    and i + 1 < n
                    and tokens[i + 1] in {("OP", "="), ("PUNCT", ";"), ("PUNCT", ",")}
                ):
                    prev = i - 1
                    while prev >= 0 and tokens[prev] in {("OP", "*"), ("ID", "const"), ("ID", "volatile")}:
                        prev -= 1
                    if prev >= 0 and tokens[prev][0] == "ID" and is_known_type(tokens[prev][1]):
                        decl_scopes[-1].add(val)
                # Invoking any non-constant #define macro while handles are live cannot be proven non-mutating.
                if kind == "ID" and val in unsafe_macros:
                    # Skip the macro's own name token in `#define NAME ...`.
                    if not (i >= 2 and tokens[i - 2] == ("OP", "#") and tokens[i - 1] == ("ID", "define")):
                        invalidate_all_handles()
                # Passing a tracked handle to any call or function-like macro other than if/while/GetProcAddress
                # cannot be proven non-mutating (e.g. SET_MODULE(h, other)), so invalidate it.
                if kind == "ID" and lookup_handle(val) is not None:
                    if any(owner is not None and owner not in {"if", "while", "GetProcAddress"} for owner in paren_owners):
                        invalidate_handle(val)
                # Treat any unresolved identifier while a handle is live (even inside `if (MODULE_READY)`) as a
                # potential header-defined macro that could mutate live handles; allow only C keywords, identifiers
                # explicitly declared in an enclosing scope, or call heads (which invalidate on closing `)`).
                elif kind == "ID" and any(v is not None for frame in scopes for v in frame.values()):
                    is_call_head = i + 1 < n and tokens[i + 1] == ("PUNCT", "(")
                    if val not in cls._SAFE_KEYWORDS and not is_declared(val) and not is_call_head:
                        invalidate_all_handles()
                i += 1
        return loaded_dlls, pairs

    def test_thirty_good_and_bad_tier_tables(self):
        import tiers as tiers_mod

        def valid_doc(extra_tier=None, extra_top=None):
            t0 = {"tier": 0, "name": "Console", "functions": {"kernel32.dll": ["ExitProcess"]}}
            if extra_tier:
                t0.update(extra_tier)
            doc = {"about": "Three kinds: functions, resolved, methods.", "tiers": [t0]}
            if extra_top:
                doc.update(extra_top)
            return doc

        cases = [
            # 6 good cases
            ("good_minimal", True, valid_doc()),
            ("good_with_resolved", True, valid_doc({"resolved": {"dwmapi.dll": ["DwmSetWindowAttribute"]}})),
            ("good_with_methods", True, valid_doc({"methods": {"ID3D11Device": ["CreateBuffer", "Release"]}})),
            ("good_with_all_kinds_and_tier_about", True, valid_doc({
                "about": "Tier note.",
                "resolved": {"d3d11.dll": ["D3D11CreateDevice"]},
                "methods": {"IDXGISwapChain": ["Present"]},
            })),
            ("good_two_tiers", True, {
                "about": "Two tiers.",
                "tiers": [
                    {"tier": 0, "name": "Console", "functions": {"kernel32.dll": ["ExitProcess"]}},
                    {"tier": 1, "name": "Window", "functions": {"user32.dll": ["ShowWindow"]},
                     "resolved": {"dwmapi.dll": ["DwmSetWindowAttribute"]},
                     "methods": {"ID3D11Device": ["Release"]}},
                ],
            }),
            ("good_empty_functions_dict", True, valid_doc({"functions": {}})),
            # 24 bad cases
            ("bad_root_list", False, []),
            ("bad_unknown_top_key", False, valid_doc(extra_top={"extra": 1})),
            ("bad_missing_about", False, {"tiers": [{"tier": 0, "name": "Console", "functions": {}}]}),
            ("bad_empty_about", False, valid_doc(extra_top={"about": "   "})),
            ("bad_non_str_about", False, valid_doc(extra_top={"about": 123})),
            ("bad_missing_tiers", False, {"about": "ok"}),
            ("bad_empty_tiers", False, {"about": "ok", "tiers": []}),
            ("bad_tier_not_dict", False, {"about": "ok", "tiers": ["bad"]}),
            ("bad_unknown_tier_key", False, valid_doc({"bogus": []})),
            ("bad_bool_tier_num", False, valid_doc({"tier": False})),
            ("bad_non_sequential_tier", False, valid_doc({"tier": 1})),
            ("bad_duplicate_tier_num", False, {
                "about": "ok",
                "tiers": [
                    {"tier": 0, "name": "A", "functions": {}},
                    {"tier": 0, "name": "B", "functions": {}},
                ],
            }),
            ("bad_empty_tier_name", False, valid_doc({"name": ""})),
            ("bad_duplicate_tier_name", False, {
                "about": "ok",
                "tiers": [
                    {"tier": 0, "name": "Dup", "functions": {}},
                    {"tier": 1, "name": "Dup", "functions": {}},
                ],
            }),
            ("bad_empty_tier_about", False, valid_doc({"about": " "})),
            ("bad_missing_functions", False, {"about": "ok", "tiers": [{"tier": 0, "name": "Console"}]}),
            ("bad_functions_not_dict", False, valid_doc({"functions": []})),
            ("bad_uppercase_dll", False, valid_doc({"functions": {"Kernel32.dll": ["ExitProcess"]}})),
            ("bad_dll_no_suffix", False, valid_doc({"functions": {"kernel32": ["ExitProcess"]}})),
            ("bad_empty_symbol_list", False, valid_doc({"functions": {"kernel32.dll": []}})),
            ("bad_duplicate_symbol", False, valid_doc({"functions": {"kernel32.dll": ["ExitProcess", "ExitProcess"]}})),
            ("bad_invalid_resolved_sym", False, valid_doc({"resolved": {"dwmapi.dll": ["123bad"]}})),
            ("bad_invalid_methods_iface", False, valid_doc({"methods": {"bad-iface": ["Present"]}})),
            ("bad_duplicate_method", False, valid_doc({"methods": {"ID3D11Device": ["Release", "Release"]}})),
        ]
        self.assertEqual(len(cases), 30)
        for label, want_ok, doc in cases:
            with self.subTest(case=label):
                if want_ok:
                    parsed = tiers_mod.load_data(doc, source=label)
                    self.assertIn("tiers", parsed)
                else:
                    with self.assertRaises(tiers_mod.TiersError):
                        tiers_mod.load_data(doc, source=label)

    def test_unknown_tier_refused_and_resolved_never_imported(self):
        import tiers as tiers_mod

        first_absent = max(tiers_mod.tier_numbers()) + 1
        for bad_tier in (-1, first_absent, True, "0"):
            with self.assertRaisesRegex(tiers_mod.TiersError, f"tier {bad_tier} is not in tiers.json"):
                tiers_mod.allowed_functions(bad_tier)
            with self.assertRaisesRegex(tiers_mod.TiersError, f"tier {bad_tier} is not in tiers.json"):
                tiers_mod.allowed_resolved(bad_tier)
            with self.assertRaisesRegex(tiers_mod.TiersError, f"tier {bad_tier} is not in tiers.json"):
                tiers_mod.allowed_methods(bad_tier)

        # Duplicate JSON keys are refused during decode before schema validation.
        with tempfile.TemporaryDirectory() as td:
            dup = Path(td) / "dup_tiers.json"
            dup.write_text(
                '{"about": "ok", "tiers": [{"tier": 0, "name": "Console", '
                '"functions": {"kernel32.dll": [], "kernel32.dll": ["ExitProcess"]}}]}\n',
                encoding="utf-8",
            )
            with self.assertRaisesRegex(tiers_mod.TiersError, "duplicate JSON key"):
                tiers_mod.load(dup)

        # D07 T01 s1: each new Tier 1 static import is refused at Tier 0 and allowed at Tier 1 (and not duplicated in Tier 5).
        tier0_funcs = tiers_mod.allowed_functions(0)
        tier1_funcs = tiers_mod.allowed_functions(1)
        new_tier1 = [
            ("user32.dll", "ClientToScreen"),
            ("user32.dll", "CreateIconIndirect"),
            ("user32.dll", "DestroyIcon"),
            ("user32.dll", "EnumDisplayMonitors"),
            ("user32.dll", "GetActiveWindow"),
            ("user32.dll", "GetWindow"),
            ("user32.dll", "MonitorFromRect"),
            ("user32.dll", "SendMessageW"),
            ("gdi32.dll", "CreateBitmap"),
            ("gdi32.dll", "DeleteObject"),
        ]
        for dll, sym in new_tier1:
            self.assertNotIn(sym, tier0_funcs.get(dll, set()), f"{dll}!{sym} must be refused at Tier 0")
            self.assertIn(sym, tier1_funcs.get(dll, set()), f"{dll}!{sym} must be allowed at Tier 1")
            self.assertEqual(tiers_mod.effective_tier([(dll, sym)], []), 1, f"{dll}!{sym} effective tier must be 1")

        # D07 T01 s2: each new Tier 2 clipboard static import is refused at Tier 1 and allowed at Tier 2.
        tier2_funcs = tiers_mod.allowed_functions(2)
        new_tier2 = [
            ("user32.dll", "EnumClipboardFormats"),
            ("user32.dll", "GetClipboardFormatNameW"),
            ("user32.dll", "RegisterClipboardFormatW"),
            ("kernel32.dll", "GlobalFree"),
            ("kernel32.dll", "GlobalSize"),
            ("kernel32.dll", "MultiByteToWideChar"),
            ("kernel32.dll", "SetLastError"),
        ]
        for dll, sym in new_tier2:
            self.assertNotIn(sym, tier1_funcs.get(dll, set()), f"{dll}!{sym} must be refused at Tier 1")
            self.assertIn(sym, tier2_funcs.get(dll, set()), f"{dll}!{sym} must be allowed at Tier 2")
            self.assertEqual(tiers_mod.effective_tier([(dll, sym)], []), 2, f"{dll}!{sym} effective tier must be 2")

        # D07 T01 s3 & s4: new Tier 1 appearance and pointer imports are refused at Tier 0 and allowed at Tier 1.
        new_s3_tier1 = [
            ("user32.dll", "GetCaretBlinkTime"),
            ("user32.dll", "GetDoubleClickTime"),
            ("user32.dll", "SystemParametersInfoW"),
            ("user32.dll", "GetPointerInfo"),
            ("user32.dll", "GetPointerPenInfo"),
            ("user32.dll", "GetPointerTouchInfo"),
            ("user32.dll", "GetPointerType"),
        ]
        for dll, sym in new_s3_tier1:
            self.assertNotIn(sym, tier0_funcs.get(dll, set()), f"{dll}!{sym} must be refused at Tier 0")
            self.assertIn(sym, tier1_funcs.get(dll, set()), f"{dll}!{sym} must be allowed at Tier 1")
            self.assertEqual(tiers_mod.effective_tier([(dll, sym)], []), 1, f"{dll}!{sym} effective tier must be 1")

        # DwmSetWindowAttribute and WTS session notification exports are in Desktop resolved, NOT static functions or lower tiers.
        desktop_resolved = tiers_mod.allowed_resolved(5)
        tier4_resolved = tiers_mod.allowed_resolved(4)
        self.assertIn("DwmSetWindowAttribute", desktop_resolved.get("dwmapi.dll", set()))
        for wts_sym in ("WTSRegisterSessionNotification", "WTSUnRegisterSessionNotification"):
            self.assertIn(wts_sym, desktop_resolved.get("wtsapi32.dll", set()))
            self.assertNotIn(wts_sym, tier4_resolved.get("wtsapi32.dll", set()))
        desktop_funcs = tiers_mod.allowed_functions(5)
        self.assertNotIn("DwmSetWindowAttribute", desktop_funcs.get("dwmapi.dll", set()))
        self.assertNotIn("WTSRegisterSessionNotification", desktop_funcs.get("wtsapi32.dll", set()))
        self.assertNotIn("WTSUnRegisterSessionNotification", desktop_funcs.get("wtsapi32.dll", set()))
        self.assertEqual(check_imports.allowed(5), desktop_funcs)

    def test_src_runtime_lookups_match_resolved_pairs_and_reject_unlisted_or_mismatched(self):
        import tiers as tiers_mod

        allowed_res = tiers_mod.allowed_resolved()
        found_all = []
        for c_file in sorted((ROOT / "src").rglob("*.c")):
            rel = c_file.relative_to(ROOT).as_posix()
            loaded, pairs = self._scan_runtime_lookups(c_file.read_text(encoding="utf-8"), rel)
            for dll in loaded:
                self.assertIn(dll, allowed_res, f"{rel}: unlisted LoadLibrary DLL {dll}")
            for dll, sym in pairs:
                self.assertIn(sym, allowed_res.get(dll, set()), f"{rel}: unlisted runtime lookup {dll}:{sym}")
            found_all.extend(pairs)
        self.assertIn(("dwmapi.dll", "DwmSetWindowAttribute"), found_all)
        self.assertIn(("d3d11.dll", "D3D11CreateDevice"), found_all)
        self.assertIn(("dxgi.dll", "CreateDXGIFactory1"), found_all)
        self.assertIn(("wtsapi32.dll", "WTSRegisterSessionNotification"), found_all)
        self.assertIn(("wtsapi32.dll", "WTSUnRegisterSessionNotification"), found_all)

        # Negative checks for im_win_load_system_dll and WTS runtime lookups (D07 T01 s36).
        win_src = (ROOT / "src/window.c").read_text(encoding="utf-8")
        mut_win_body = win_src.replace(
            'HMODULE k32 = GetModuleHandleW(L"kernel32.dll");',
            'HMODULE k32 = NULL;',
            1,
        )
        self.assertNotEqual(mut_win_body, win_src)
        with self.assertRaisesRegex(ValueError, "im_win_load_system_dll body mutated"):
            self._scan_runtime_lookups(mut_win_body, "src/window.c")
        mut_win_raw = win_src.replace(
            'im_win_load_system_dll(L"wtsapi32.dll")',
            'LoadLibraryW(L"wtsapi32.dll")',
            1,
        )
        self.assertNotEqual(mut_win_raw, win_src)
        with self.assertRaisesRegex(ValueError, "must be loaded through im_win_load_system_dll"):
            self._scan_runtime_lookups(mut_win_raw, "src/window.c")
        for wts_sym in ("WTSRegisterSessionNotification", "WTSUnRegisterSessionNotification"):
            mut_drop = win_src.replace(f'"{wts_sym}"', '"DwmSetWindowAttribute"', 1)
            self.assertNotEqual(mut_drop, win_src)
            _, mut_pairs = self._scan_runtime_lookups(mut_drop, "src/window.c")
            self.assertNotIn(("wtsapi32.dll", wts_sym), mut_pairs)
            self.assertIn(("wtsapi32.dll", "DwmSetWindowAttribute"), mut_pairs)
            self.assertNotIn("DwmSetWindowAttribute", allowed_res.get("wtsapi32.dll", set()))

        # Negative checkpoint 0 (class regression): mutating path construction, adding an alias,
        # delegating to a helper, or passing a non-literal basename to im_gpu_load_system_dll must fail.
        gpu_src = (ROOT / "src/gpu/gpu_win.c").read_text(encoding="utf-8")
        mut_direct = gpu_src.replace(
            "return LoadLibraryW(path);",
            "path[0] = 0; return LoadLibraryW(path);",
            1,
        )
        self.assertNotEqual(mut_direct, gpu_src)
        with self.assertRaisesRegex(ValueError, "im_gpu_load_system_dll body mutated"):
            self._scan_runtime_lookups(mut_direct, "src/gpu/gpu_win.c")
        mut_alias = gpu_src.replace(
            "wchar_t path[512];",
            "wchar_t path[512]; wchar_t *p = path;",
            1,
        ).replace(
            "return LoadLibraryW(path);",
            "p[0] = 0; return LoadLibraryW(path);",
            1,
        )
        self.assertNotEqual(mut_alias, gpu_src)
        with self.assertRaisesRegex(ValueError, "im_gpu_load_system_dll body mutated"):
            self._scan_runtime_lookups(mut_alias, "src/gpu/gpu_win.c")
        mut_helper = gpu_src.replace(
            "for (size_t i = 0u; i <= n; i++) path[pos + i] = dll_name[i];",
            "mutate_path(path);",
            1,
        )
        self.assertNotEqual(mut_helper, gpu_src)
        with self.assertRaisesRegex(ValueError, "im_gpu_load_system_dll body mutated"):
            self._scan_runtime_lookups(mut_helper, "src/gpu/gpu_win.c")
        mut_nonlit = gpu_src.replace(
            'im_gpu_load_system_dll(L"d3d11.dll")',
            'im_gpu_load_system_dll(dyn_name)',
            1,
        )
        self.assertNotEqual(mut_nonlit, gpu_src)
        with self.assertRaisesRegex(ValueError, "non-literal LoadLibrary argument"):
            self._scan_runtime_lookups(mut_nonlit, "src/gpu/gpu_win.c")
        for gpu_dll in ("d3d11.dll", "dxgi.dll"):
            mut_raw = gpu_src.replace(
                f'im_gpu_load_system_dll(L"{gpu_dll}")',
                f'LoadLibraryW(L"{gpu_dll}")',
                1,
            )
            self.assertNotEqual(mut_raw, gpu_src)
            with self.assertRaisesRegex(ValueError, "must be loaded through im_gpu_load_system_dll"):
                self._scan_runtime_lookups(mut_raw, "src/gpu/gpu_win.c")

        # Negative checkpoint 1: unlisted GetProcAddress in disposable copy of src/window.c fails.
        win_src = (ROOT / "src/window.c").read_text(encoding="utf-8")
        mut_unlisted = win_src.replace(
            'GetProcAddress(dwm, "DwmSetWindowAttribute")',
            'GetProcAddress(dwm, "DwmSetWindowAttribute"); (void)GetProcAddress(dwm, "DwmFlush")',
            1,
        )
        self.assertNotEqual(mut_unlisted, win_src)
        _, mut_pairs = self._scan_runtime_lookups(mut_unlisted, "window.c")
        unlisted = [(d, s) for d, s in mut_pairs if s not in allowed_res.get(d, set())]
        self.assertEqual(unlisted, [("dwmapi.dll", "DwmFlush")])

        # Negative checkpoint 2: pair enforcement with two declared DLLs where symbol is under the other DLL.
        two_dll_allowed = {"dwmapi.dll": {"DwmSetWindowAttribute"}, "d3d11.dll": {"D3D11CreateDevice"}}
        wrong_pair_src = (
            'HMODULE dwm = LoadLibraryW(L"dwmapi.dll");\n'
            'HMODULE d3d = LoadLibraryW(L"d3d11.dll");\n'
            'void *p = (void *)GetProcAddress(d3d, "DwmSetWindowAttribute");\n'
        )
        _, wp_pairs = self._scan_runtime_lookups(wrong_pair_src, "wrong_pair.c")
        self.assertEqual(wp_pairs, [("d3d11.dll", "DwmSetWindowAttribute")])
        self.assertTrue(any(s not in two_dll_allowed.get(d, set()) for d, s in wp_pairs))

        # Negative checkpoint 3: standalone LoadLibraryW of an undeclared DLL is caught.
        standalone_loaded, _ = self._scan_runtime_lookups('void f(void) { (void)LoadLibraryW(L"version.dll"); }', "probe.c")
        self.assertEqual(standalone_loaded, ["version.dll"])
        self.assertNotIn("version.dll", allowed_res)

        # Negative checkpoint 4: inline LoadLibraryW with non-literal GetProcAddress export name is rejected.
        with self.assertRaisesRegex(ValueError, "non-literal GetProcAddress symbol"):
            self._scan_runtime_lookups('void f(const char *n) { (void)GetProcAddress(LoadLibraryW(L"dwmapi.dll"), n); }', "dyn.c")

        # Negative checkpoint 5: two functions reusing local variable name `h` preserve per-scope bindings.
        two_fn_src = (
            'void f1(void) { HMODULE h = LoadLibraryW(L"version.dll"); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }\n'
            'void f2(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }\n'
        )
        two_loaded, two_pairs = self._scan_runtime_lookups(two_fn_src, "scopes.c")
        self.assertIn("version.dll", two_loaded)
        self.assertIn(("version.dll", "DwmSetWindowAttribute"), two_pairs)
        self.assertIn(("dwmapi.dll", "DwmSetWindowAttribute"), two_pairs)

        # Negative checkpoint 6: unbound handle fails scanner.
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups('void *p = (void *)GetProcAddress(mystery, "DwmSetWindowAttribute");', "unbound.c")

        # Negative checkpoint 7: reassigning a handle (including conditional LoadLibraryW) or taking its address invalidates it.
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); h = other; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "reassign.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(HMODULE other, int enabled) { HMODULE h = other; if (enabled) h = LoadLibraryW(L"dwmapi.dll"); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "cond_assign.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); take(&h); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "addrof.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); HMODULE *alias = &h; *alias = other; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "alias_addrof.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); HMODULE *alias = &(h); *alias = other; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "paren_addrof.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(HMODULE other) { HMODULE h = other; for (HMODULE h = LoadLibraryW(L"dwmapi.dll"); h; ) break; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "for_init_scope.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); if (!h) (h) = other; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "paren_assign.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll") ? other : other; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "ternary_init.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); LoadLibraryExW(L"dwmapi.dll", 0, replace_module(&h)); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "arg_side_effect.c",
            )
        with self.assertRaisesRegex(ValueError, "indirect or non-call reference to GetProcAddress"):
            self._scan_runtime_lookups(
                'void f(HMODULE h) { void *(*resolve)(HMODULE, const char *) = GetProcAddress; resolve(h, "Missing"); }',
                "fn_ptr_alias.c",
            )
        with self.assertRaisesRegex(ValueError, "indirect or non-call reference to GetProcAddress"):
            self._scan_runtime_lookups(
                'void f(HMODULE other) { (GetProcAddress)(other, "Missing"); }',
                "paren_gpa.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                '#define SET_MODULE(dst, src) ((dst) = (src))\n'
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); SET_MODULE(h, other); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "macro_assign.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                '#define SET_MODULE(src) (h = (src))\n'
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); SET_MODULE(other); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "macro_capture_assign.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                '#include "module_helpers.h"\n'
                'void f(HMODULE other) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); SET_MODULE(other); (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "header_macro_call.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                '#include "module_helpers.h"\n'
                'void f(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); CLOBBER_H; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "header_object_macro.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                '#include "module_helpers.h"\n'
                'void f(int change) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); if (change) CLOBBER_H; (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "header_cond_macro.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                '#include "module_helpers.h"\n'
                'void f(int change) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); if (change) CLOBBER_H GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "header_nosemi_macro.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                '#include "module_helpers.h"\n'
                'void f(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); if (MODULE_READY) (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "header_cond_expr_macro.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f1(int READY) { (void)READY; }\n'
                '#include "module_helpers.h"\n'
                'void f2(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); if (READY) (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "out_of_scope_param_macro.c",
            )
        with self.assertRaisesRegex(ValueError, "unbound or ambiguous handle"):
            self._scan_runtime_lookups(
                'void f1(void) { typedef int READY; }\n'
                '#include "module_helpers.h"\n'
                'void f2(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); if (READY) (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
                "out_of_scope_typedef_macro.c",
            )

        # Positive checkpoint: ordinary C declarations (unsigned, DWORD) and logical && with a valid handle pass.
        and_loaded, and_pairs = self._scan_runtime_lookups(
            'void f(int enabled) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); unsigned flags = 0; DWORD mask = 0; int ok = enabled && h; if (ok || flags || mask) (void)GetProcAddress(h, "DwmSetWindowAttribute"); }',
            "logical_and.c",
        )
        self.assertEqual(and_loaded, ["dwmapi.dll"])
        self.assertEqual(and_pairs, [("dwmapi.dll", "DwmSetWindowAttribute")])

        # Negative checkpoint 8: '//' or '/*' inside a C string literal never hides a subsequent GetProcAddress call.
        url_loaded, url_pairs = self._scan_runtime_lookups(
            'void f(void) { HMODULE h = LoadLibraryW(L"dwmapi.dll"); log_message("https://example.org /* not a comment */", GetProcAddress(h, "DwmFlush")); }',
            "url.c",
        )
        self.assertEqual(url_loaded, ["dwmapi.dll"])
        self.assertIn(("dwmapi.dll", "DwmFlush"), url_pairs)
        self.assertNotIn("DwmFlush", allowed_res.get("dwmapi.dll", set()))

    def test_malformed_tiers_json_fails_cleanly_in_cli_consumers(self):
        import shutil
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            bad_tiers = td_path / "tiers.json"
            bad_tiers.write_text('{"about": "", "tiers": []}\n', encoding="utf-8")

            # 1) check_imports.py CLI (via monkeypatched TIERS in a subprocess)
            dummy_exe = BUILD / "hello-console.exe"
            if dummy_exe.is_file():
                res = subprocess.run(
                    [sys.executable, "-B", "-c",
                     f"import sys; sys.path.insert(0, {str(ROOT / 'tools')!r}); "
                     f"import check_imports; from pathlib import Path; "
                     f"check_imports.TIERS = Path({str(bad_tiers)!r}); "
                     f"sys.argv = ['check_imports.py', {str(dummy_exe)!r}, '--tier', '0']; "
                     f"raise SystemExit(check_imports.main())"],
                    capture_output=True, text=True, timeout=30,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("about", res.stderr)
                self.assertNotIn("Traceback", res.stderr)

            # 2) site/build.py CLI
            site_copy = td_path / "site_sdk"
            skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
            for name in ("abi", "site", "docs", "tools", "project.json"):
                src = ROOT / name
                if src.is_dir():
                    shutil.copytree(src, site_copy / name, ignore=skip)
                else:
                    shutil.copy2(src, site_copy / name)
            (site_copy / "abi/tiers.json").write_text('{"about": "", "tiers": []}\n', encoding="utf-8")
            res_site = subprocess.run(
                [sys.executable, "-B", str(ROOT / "tools/site/build.py"), "--root", str(site_copy), "--no-run", "--no-examples", "--check"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(res_site.returncode, 1)
            self.assertIn("about", res_site.stderr)
            self.assertNotIn("Traceback", res_site.stderr)

            # 3) new_app.py CLI (copy minimal SDK with bad tiers.json)
            lic = td_path / "LICENSE"
            lic.write_text("GPL", encoding="utf-8")
            res_new = subprocess.run(
                [sys.executable, "-B", str(site_copy / "tools/new_app.py"), str(td_path / "MyApp"),
                 "--label", "MyApp", "--tier", "0", "--license", str(lic)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(res_new.returncode, 0)
            self.assertIn("about", res_new.stderr)
            self.assertNotIn("Traceback", res_new.stderr)

    @staticmethod
    def _run_kill_tree(cmd, timeout=120, env=None):
        import ctypes
        import errno as _errno
        import signal
        import threading
        kw = {"stdout": subprocess.PIPE, "stderr": subprocess.PIPE, "text": True}
        if env is not None:
            kw["env"] = env
        if os.name == "nt":
            kw["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | getattr(subprocess, "CREATE_NO_WINDOW", 0)
        else:
            parent_pid = os.getpid()
            pgid_fd = None
            pgid_fd_str = os.environ.get("IMPOSSIBLE_TREE_PGID_FD")
            if pgid_fd_str:
                try:
                    cand = int(pgid_fd_str)
                    if cand > 2:
                        pgid_fd = cand
                except ValueError:
                    pgid_fd = None
            if pgid_fd is not None:
                kw["pass_fds"] = (pgid_fd,)

            def _preexec():
                os.setsid()
                # Register the new session PGID before execve() so the nested workload cannot
                # spawn any descendant before prove.py knows its PGID, then close the write end.
                if pgid_fd is not None:
                    try:
                        os.write(pgid_fd, f"{os.getpid()}\n".encode("ascii"))
                    except OSError:
                        pass
                    try:
                        os.close(pgid_fd)
                    except OSError:
                        pass
                # Kernel-enforced backstop: if the test runner dies abruptly, kill this child even without /proc.
                try:
                    libc = ctypes.CDLL("libc.so.6")
                    libc.prctl(1, signal.SIGKILL, 0, 0, 0)  # PR_SET_PDEATHSIG
                    if os.getppid() != parent_pid:
                        os._exit(128 + signal.SIGKILL)
                except OSError:
                    pass

            kw["preexec_fn"] = _preexec

        old_sigterm = None
        if os.name != "nt" and threading.current_thread() is threading.main_thread():
            def _on_sigterm(signum, _frame):
                raise SystemExit(128 + signum)
            old_sigterm = signal.signal(signal.SIGTERM, _on_sigterm)

        proc = None
        try:
            proc = subprocess.Popen(cmd, **kw)
            out_s, err_s = proc.communicate(timeout=timeout)
            return proc.returncode, out_s, err_s
        except BaseException:
            if proc is not None:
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
                if proc.stdout is not None:
                    proc.stdout.close()
                if proc.stderr is not None:
                    proc.stderr.close()
            raise
        finally:
            if old_sigterm is not None:
                signal.signal(signal.SIGTERM, old_sigterm)

    def test_touching_tools_tiers_py_reruns_import_check_in_incremental_build(self):
        import shutil
        import time
        exe_suf = ".exe" if os.name == "nt" else ""
        parts = {p["name"]: bootstrap.home(p) for p in bootstrap.components()}
        cmake = parts["cmake"] / "bin" / f"cmake{exe_suf}"
        ninja = parts["ninja"] / f"ninja{exe_suf}"
        llvm = parts["llvm-mingw"]
        if not (cmake.is_file() and ninja.is_file() and llvm.is_dir()):
            self.skipTest("needs bootstrapped cmake, ninja, and llvm-mingw")
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            sdk_copy = td_path / "sdk"
            skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
            for folder in ("cmake", "abi", "include", "src", "ui", "parts", "tools"):
                shutil.copytree(ROOT / folder, sdk_copy / folder, ignore=skip)
            shutil.copy2(ROOT / "toolchain.json", sdk_copy / "toolchain.json")
            shutil.copy2(ROOT / "parts.json", sdk_copy / "parts.json")
            app_dir = td_path / "app"
            app_dir.mkdir()
            (app_dir / "main.c").write_text("#include <impossible/base.h>\nint im_main(void) { return 0; }\n", encoding="utf-8")
            (app_dir / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\nproject(IncApp LANGUAGES C)\n"
                f'include("{sdk_copy.as_posix()}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(IncApp CONSOLE TIER 0 SOURCES main.c)\n",
                encoding="utf-8",
            )
            out_dir = td_path / "out"
            rc_c, oc, ec = self._run_kill_tree(
                [str(cmake), "-S", str(app_dir), "-B", str(out_dir), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja}",
                 f"-DCMAKE_TOOLCHAIN_FILE={sdk_copy / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={llvm}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 "-DCMAKE_BUILD_TYPE=Release"],
                timeout=120,
            )
            self.assertEqual(rc_c, 0, ec + oc)
            rc_b, ob, eb = self._run_kill_tree([str(cmake), "--build", str(out_dir)], timeout=120)
            self.assertEqual(rc_b, 0, eb + ob)
            # Modify ONLY sdk_copy/tools/tiers.py so effective_tier rejects tier-0 imports, then rebuild.
            tiers_py = sdk_copy / "tools/tiers.py"
            future = time.time() + 5
            orig_tiers_src = tiers_py.read_text(encoding="utf-8")
            mut_tiers_src = orig_tiers_src.replace(
                'cumulative.setdefault(dll, set()).update(funcs)',
                'cumulative.setdefault(dll, set())',
                1,
            )
            self.assertNotEqual(mut_tiers_src, orig_tiers_src)
            tiers_py.write_text(mut_tiers_src, encoding="utf-8", newline="\n")
            os.utime(tiers_py, (future, future))
            rc_r, or_s, er_s = self._run_kill_tree([str(cmake), "--build", str(out_dir)], timeout=120)
            self.assertNotEqual(rc_r, 0, "modifying tools/tiers.py must rerun check_imports.py on incremental build")
            self.assertIn("is not in tier 0", or_s + er_s)

    @staticmethod
    def _synthetic_pe_with_import(dll_name, fn_name):
        """Build a minimal valid PE64 image importing a single (dll_name, fn_name) pair."""
        pe_off = 0x80
        raw_off = 0x200
        rva_base = 0x1000
        buf = bytearray(raw_off + 0x1000)
        buf[0:2] = b"MZ"
        struct.pack_into("<I", buf, 0x3C, pe_off)
        buf[pe_off:pe_off + 4] = b"PE\x00\x00"
        # COFF header: Machine=AMD64, NumberOfSections=1, SizeOfOptionalHeader=240
        struct.pack_into("<HHIIIHH", buf, pe_off + 4, 0x8664, 1, 0, 0, 0, 240, 0x22)
        opt_off = pe_off + 24
        struct.pack_into("<H", buf, opt_off, 0x20B)  # PE32+
        struct.pack_into("<I", buf, opt_off + 56, 0x2000)  # SizeOfImage
        struct.pack_into("<I", buf, opt_off + 108, 16)  # NumberOfRvaAndSizes
        # DataDirectory[1] = IMPORT (rva=0x1000, size=40)
        struct.pack_into("<II", buf, opt_off + 112 + 8 * check_imports.IMPORT, rva_base, 40)
        # Single .rdata section header
        sec_off = opt_off + 240
        buf[sec_off:sec_off + 6] = b".rdata"
        struct.pack_into("<IIII", buf, sec_off + 8, 0x1000, rva_base, 0x1000, raw_off)
        # Import descriptor at RVA 0x1000 (file 0x200)
        lookup_rva = rva_base + 0x40
        name_rva = rva_base + 0x60
        hint_rva = rva_base + 0x80
        struct.pack_into("<IIIII", buf, raw_off, lookup_rva, 0, 0, name_rva, lookup_rva)
        struct.pack_into("<Q", buf, raw_off + 0x40, hint_rva)
        dll_b = dll_name.encode("ascii") + b"\x00"
        buf[raw_off + 0x60:raw_off + 0x60 + len(dll_b)] = dll_b
        fn_b = fn_name.encode("ascii") + b"\x00"
        struct.pack_into("<H", buf, raw_off + 0x80, 0)
        buf[raw_off + 0x82:raw_off + 0x82 + len(fn_b)] = fn_b
        return bytes(buf)

    def test_gpu_tier_entry_ownership_and_d3d11_import_refused_at_every_tier(self):
        import tiers as tiers_mod

        doc = tiers_mod.load()
        tier_nums = [t["tier"] for t in doc["tiers"]]
        self.assertIn(6, tier_nums)
        gpu = doc["tiers"][6]
        self.assertEqual(gpu["tier"], 6)
        self.assertEqual(gpu["name"], "GPU")
        self.assertIn("d3d11.dll", gpu.get("about", ""))
        self.assertIn("dxgi.dll", gpu.get("about", ""))
        self.assertIn("CPU path", gpu.get("about", ""))

        # Explicit ownership on the GPU tier record itself (not merely inherited from Tier 0 or placed in Desktop).
        raw_gpu = json.loads((ROOT / "abi/tiers.json").read_text(encoding="utf-8"))["tiers"][6]
        self.assertIn("methods", raw_gpu)
        self.assertTrue(raw_gpu["methods"], "GPU tier methods must be populated from the two workloads")
        self.assertEqual(raw_gpu["methods"], gpu["methods"])
        self.assertEqual(
            {iface: set(methods) for iface, methods in gpu["methods"].items()},
            tiers_mod.allowed_methods(6),
        )
        self.assertEqual(gpu["functions"], {"kernel32.dll": ["GetProcAddress", "LoadLibraryW"]})
        self.assertEqual(gpu["resolved"], {"d3d11.dll": ["D3D11CreateDevice"], "dxgi.dll": ["CreateDXGIFactory1"]})
        desktop_resolved = tiers_mod.allowed_resolved(5)
        self.assertNotIn("d3d11.dll", desktop_resolved)
        self.assertNotIn("dxgi.dll", desktop_resolved)

        # Every tier refuses static imports of d3d11.dll and dxgi.dll with diagnostics naming both DLL and tier.
        d3d_pe = self._synthetic_pe_with_import("d3d11.dll", "D3D11CreateDevice")
        dxgi_pe = self._synthetic_pe_with_import("dxgi.dll", "CreateDXGIFactory1")
        for t in tier_nums:
            self.assertNotIn("d3d11.dll", tiers_mod.allowed_functions(t))
            self.assertNotIn("dxgi.dll", tiers_mod.allowed_functions(t))
            self.assertEqual(
                check_imports.problems(d3d_pe, t),
                [f"d3d11.dll: D3D11CreateDevice is not in tier {t}"],
            )
            self.assertEqual(
                check_imports.problems(dxgi_pe, t),
                [f"dxgi.dll: CreateDXGIFactory1 is not in tier {t}"],
            )

        # CLI accepts --tier 6 on both built samples (console and window) while refusing d3d11.dll on --tier 6.
        for sample_name in ("hello-console.exe", "hello-window.exe"):
            sample_exe = BUILD / sample_name
            self.assertTrue(sample_exe.is_file(), f"missing built sample {sample_exe}")
            res = subprocess.run(
                [sys.executable, "-B", str(ROOT / "tools/check_imports.py"), str(sample_exe), "--tier", "6"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(res.returncode, 0, f"{sample_name} failed --tier 6: {res.stderr}{res.stdout}")
            self.assertEqual(res.stderr, "")
        with tempfile.TemporaryDirectory() as td:
            bad_pe = Path(td) / "uses_d3d11.exe"
            bad_pe.write_bytes(d3d_pe)
            res_bad = subprocess.run(
                [sys.executable, "-B", str(ROOT / "tools/check_imports.py"), str(bad_pe), "--tier", "6"],
                capture_output=True, text=True, timeout=30,
            )
            self.assertNotEqual(res_bad.returncode, 0)
            self.assertIn("d3d11.dll: D3D11CreateDevice is not in tier 6", res_bad.stderr)

    @staticmethod
    def _parse_gpu_workloads(text):
        """Parse Workload 1 (Recto), Shared pipeline (both), and Workload 2 (Canvas) tables from docs/gpu-workloads.md."""
        workloads = {"recto": {}, "canvas": {}}
        targets = None
        section_name = None
        for lineno, line in enumerate(text.splitlines(), 1):
            if line.startswith("## Workload 1:"):
                targets = ("recto",)
                section_name = "recto"
                continue
            if line.startswith("## Shared textured-quad pipeline"):
                targets = ("recto", "canvas")
                section_name = "shared"
                continue
            if line.startswith("## Workload 2:"):
                targets = ("canvas",)
                section_name = "canvas"
                continue
            if line.startswith("## "):
                targets = None
                section_name = None
                continue
            if targets is None or not line.startswith("|"):
                continue
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            if len(cells) == 4 and (cells[0] == "Interface" or set(cells[0]) == {"-"}):
                continue
            if len(cells) != 4:
                raise ValueError(
                    f"malformed workload row at line {lineno} in {section_name}: expected 4 cells, got {len(cells)}"
                )
            iface, method, source, why = cells
            if not (iface and method and source and why):
                raise ValueError(f"incomplete workload row at line {lineno} in {section_name}: {line}")
            for w in targets:
                workloads[w].setdefault(iface, set()).add(method)
        return workloads

    @staticmethod
    def _validate_gpu_methods_against_workloads(methods_map, workloads):
        """Return list of mismatches between a tier methods dict and the exact union of workload methods."""
        union = {}
        owners = {}
        for wname, wmap in workloads.items():
            for iface, mset in wmap.items():
                union.setdefault(iface, set()).update(mset)
                for m in mset:
                    owners.setdefault((iface, m), []).append(wname)
        tier_pairs = {(iface, m) for iface, mlist in methods_map.items() for m in mlist}
        union_pairs = {(iface, m) for iface, mset in union.items() for m in mset}
        problems = []
        for iface, m in sorted(tier_pairs - union_pairs):
            problems.append(f"unreferenced method {iface}::{m} has no workload")
        for iface, m in sorted(union_pairs - tier_pairs):
            problems.append(f"missing needed method {iface}::{m} required by {','.join(sorted(owners[(iface, m)]))}")
        return problems

    def test_gpu_methods_equal_exact_union_of_two_workloads(self):
        import tiers as tiers_mod

        wl_path = ROOT / "docs/gpu-workloads.md"
        self.assertTrue(wl_path.is_file(), "docs/gpu-workloads.md must exist")
        wl_text = wl_path.read_text(encoding="utf-8")
        self.assertIn("e4cb80a4251714159058d1603ebef0c18ef3c274", wl_text)
        self.assertIn("D3D_FEATURE_LEVEL_11_0", wl_text)

        workloads = self._parse_gpu_workloads(wl_text)
        self.assertEqual(set(workloads), {"recto", "canvas"})
        self.assertTrue(workloads["recto"], "Recto workload table must be non-empty")
        self.assertTrue(workloads["canvas"], "Layered canvas workload table must be non-empty")
        # Both workloads own the shared textured-quad draw calls (not only canvas).
        self.assertIn("DrawIndexed", workloads["recto"]["ID3D11DeviceContext"])
        self.assertIn("PSSetShaderResources", workloads["recto"]["ID3D11DeviceContext"])

        doc = tiers_mod.load()
        gpu = doc["tiers"][6]
        self.assertIn("D3D_FEATURE_LEVEL_11_0", gpu.get("about", ""))
        self.assertNotIn("IDXGISwapChain2", gpu["methods"])
        self.assertEqual(self._validate_gpu_methods_against_workloads(gpu["methods"], workloads), [])
        self.assertEqual(self._validate_gpu_methods_against_workloads(tiers_mod.allowed_methods(6), workloads), [])

        # Negative checkpoint 1: listing a method no workload calls fails with interface and method named.
        extra = {iface: list(ms) for iface, ms in gpu["methods"].items()}
        extra["ID3D11DeviceContext"].append("Dispatch")
        extra_probs = self._validate_gpu_methods_against_workloads(extra, workloads)
        self.assertEqual(extra_probs, ["unreferenced method ID3D11DeviceContext::Dispatch has no workload"])

        # Negative checkpoint 2: dropping a method a workload needs fails with interface, method, and workload named.
        dropped = {iface: list(ms) for iface, ms in gpu["methods"].items()}
        dropped["ID3D11DeviceContext"].remove("CopyResource")
        drop_probs = self._validate_gpu_methods_against_workloads(dropped, workloads)
        self.assertEqual(drop_probs, ["missing needed method ID3D11DeviceContext::CopyResource required by canvas"])

        # Negative checkpoint 3: malformed table row with extra pipe fails parser with workload and line number.
        bad_wl = wl_text.replace("Worker BGRA tile upload", "Worker BGRA | tile upload", 1)
        with self.assertRaisesRegex(ValueError, r"malformed workload row at line \d+ in recto: expected 4 cells, got 5"):
            self._parse_gpu_workloads(bad_wl)

        # Positive checkpoint: dropping a method only after no workload needs it passes.
        trimmed_wl = {
            w: {i: (ms - {"CopyResource"} if i == "ID3D11DeviceContext" else set(ms)) for i, ms in m.items()}
            for w, m in workloads.items()
        }
        self.assertEqual(self._validate_gpu_methods_against_workloads(dropped, trimmed_wl), [])


class TestBuildPath(unittest.TestCase):
    """D09 T02 §1: test-only build path, .imtest PE marker, and refusal in check_imports/app_build."""

    @staticmethod
    def _strip_imtest_marker(data):
        buf = bytearray(data)
        pe = struct.unpack_from("<I", buf, 0x3C)[0]
        count, opt_size = struct.unpack_from("<H", buf, pe + 6)[0], struct.unpack_from("<H", buf, pe + 20)[0]
        sec_base = pe + 24 + opt_size
        replaced = 0
        for i in range(count):
            off = sec_base + 40 * i
            raw = bytes(buf[off:off + 8]).split(b"\0", 1)[0]
            if raw == check_imports.TEST_BUILD_SECTION.encode("ascii"):
                buf[off:off + 8] = b".notest\0"
                replaced += 1
        assert replaced == 1, f"expected 1 .imtest section, found {replaced}"
        return bytes(buf)

    def test_only_targets_land_only_in_test_subdir_with_marker(self):
        for name in ("test-host", "test-dirty", "forbidden"):
            in_test = BUILD / "test" / f"{name}.exe"
            in_root = BUILD / f"{name}.exe"
            self.assertTrue(in_test.is_file(), f"expected {in_test}")
            self.assertFalse(in_root.exists(), f"{name}.exe must not exist in build root {BUILD}")
            data = in_test.read_bytes()
            self.assertTrue(check_imports.is_test_build(data), f"{name}.exe must carry {check_imports.TEST_BUILD_SECTION}")
            self.assertEqual(check_imports.test_build_reason(data), check_imports.TEST_BUILD_REASON)

        for shipping in ("hello-console", "hello-window"):
            data = program(shipping)
            self.assertFalse(check_imports.is_test_build(data), f"shipping {shipping}.exe must not carry .imtest")
            self.assertIsNone(check_imports.test_build_reason(data))

        host_bytes = test_program("test-host")
        self.assertEqual(check_imports.problems(host_bytes, 1, allow_test_build=True), [])
        self.assertEqual(check_imports.problems(host_bytes, 1), [check_imports.TEST_BUILD_REASON])

        # Removing the .imtest marker flips the check (proving the test fails if the marker is not written).
        stripped = self._strip_imtest_marker(host_bytes)
        self.assertFalse(check_imports.is_test_build(stripped))
        self.assertIsNone(check_imports.test_build_reason(stripped))
        self.assertEqual(check_imports.problems(stripped, 1), [])

    def test_check_imports_cli_allow_test_build_flag(self):
        script = str(ROOT / "tools" / "check_imports.py")
        dirty_exe = str(BUILD / "test" / "test-dirty.exe")
        forb_exe = str(BUILD / "test" / "forbidden.exe")

        r_default = subprocess.run([sys.executable, script, dirty_exe, "--tier", "1"],
                                   capture_output=True, text=True, check=False)
        self.assertNotEqual(r_default.returncode, 0)
        self.assertEqual(r_default.stderr.strip(), f"test-dirty.exe: {check_imports.TEST_BUILD_REASON}")

        r_waived = subprocess.run([sys.executable, script, dirty_exe, "--tier", "1", "--allow-test-build"],
                                  capture_output=True, text=True, check=False)
        self.assertEqual(r_waived.returncode, 0, r_waived.stderr)

        r_forb = subprocess.run([sys.executable, script, forb_exe, "--tier", "4", "--allow-test-build"],
                                capture_output=True, text=True, check=False)
        self.assertNotEqual(r_forb.returncode, 0)
        self.assertEqual(r_forb.stderr.strip(), "forbidden.exe: user32.dll: MessageBoxW is not in tier 4")

    def test_refuse_test_builds_fails_closed_on_unreadable_and_symlinked_dirs(self):
        import app_build

        with tempfile.TemporaryDirectory() as td:
            # Missing output directory fails closed.
            with self.assertRaises(SystemExit) as ctx:
                app_build.refuse_test_builds(Path(td) / "absent-output-dir")
            self.assertIn("absent-output-dir", str(ctx.exception))

            out = Path(td) / "out"
            out.mkdir()
            # Alternate suffix (.scr) and extensionless payload are refused by PE header, not filename.
            for fname in ("viewer.scr", "payload"):
                staged = out / fname
                staged.write_bytes(test_program("test-host"))
                with self.assertRaises(SystemExit) as ctx:
                    app_build.refuse_test_builds(out)
                self.assertIn(fname, str(ctx.exception))
                self.assertIn(check_imports.TEST_BUILD_REASON, str(ctx.exception))
                staged.unlink()

            # Unreadable file raises SystemExit naming the file (fail closed).
            locked = out / "locked.exe"
            locked.write_bytes(program("hello-console"))
            with mock.patch("check_imports.test_build_reason_from_file", side_effect=PermissionError("sharing violation")):
                with self.assertRaises(SystemExit) as ctx:
                    app_build.refuse_test_builds(out)
                self.assertIn("locked.exe", str(ctx.exception))
                self.assertIn("could not inspect executable", str(ctx.exception))
            locked.unlink()

            # Symlinked directory holding a marked executable is inspected and refused.
            if os.name != "nt":
                ext_dir = Path(td) / "ext"
                ext_dir.mkdir()
                (ext_dir / "linked.exe").write_bytes(test_program("test-host"))
                (out / "via_link").symlink_to(ext_dir)
                with self.assertRaises(SystemExit) as ctx:
                    app_build.refuse_test_builds(out)
                self.assertIn("via_link/linked.exe", str(ctx.exception))
                self.assertIn(check_imports.TEST_BUILD_REASON, str(ctx.exception))
                (out / "via_link").unlink()

                # Symlink whose target lies beneath an unsearchable directory fails closed naming the symlink.
                secret_parent = Path(td) / "no_search"
                secret_parent.mkdir()
                secret_child = secret_parent / "inner"
                secret_child.mkdir()
                (out / "assets").symlink_to(secret_child)
                os.chmod(secret_parent, 0o000)
                try:
                    if os.geteuid() != 0:
                        with self.assertRaises(SystemExit) as ctx:
                            app_build.refuse_test_builds(out)
                        self.assertIn("assets", str(ctx.exception))
                        self.assertIn("could not inspect entry", str(ctx.exception))
                finally:
                    os.chmod(secret_parent, 0o700)
                (out / "assets").unlink()

                # Unreadable subdirectory raises SystemExit rather than skipping silently.
                sub = out / "blocked"
                sub.mkdir()
                (sub / "hidden.exe").write_bytes(test_program("test-host"))
                os.chmod(sub, 0o000)
                try:
                    if os.geteuid() != 0:
                        with self.assertRaises(SystemExit) as ctx:
                            app_build.refuse_test_builds(out)
                        self.assertIn("blocked", str(ctx.exception))
                        self.assertIn("could not inspect directory", str(ctx.exception))
                finally:
                    os.chmod(sub, 0o700)


@unittest.skipUnless(
    all(bootstrap.installed(p) for p in bootstrap.components()),
    "the pinned toolchain is not installed here: the build in WSL runs this",
)
class TestBuildPathToolchain(unittest.TestCase):
    """D09 T02 §1 toolchain/CMake regressions (run in WSL by prove.py and natively on Windows CI)."""

    @unittest.skipIf(os.name == "nt", "tools/prove.py runs on Linux/WSL")
    def test_prove_run_tree_kills_nested_new_session_grandchild_even_without_proc(self):
        import errno as _errno
        import prove
        import signal
        import time

        def _assert_dead(label, pfile):
            self.assertTrue(pfile.is_file(), f"{label} did not start before timeout")
            pid = int(pfile.read_text(encoding="ascii").strip())
            deadline = time.monotonic() + 2.0
            alive = True
            while time.monotonic() < deadline:
                try:
                    os.kill(pid, 0)
                except ProcessLookupError:
                    alive = False
                    break
                time.sleep(0.05)
            self.assertFalse(alive, f"{label} {pid} survived prove._run_tree timeout")

        with tempfile.TemporaryDirectory() as td:
            # 1) Child in original process group ignores SIGTERM while its parent exits on SIGTERM.
            stubborn_pid = Path(td) / "stubborn.pid"
            parent_script = (
                "import signal, subprocess, sys, time\n"
                "from pathlib import Path\n"
                "p = subprocess.Popen([sys.executable, '-c', "
                "'import signal, time; signal.signal(signal.SIGTERM, signal.SIG_IGN); time.sleep(60)'])\n"
                f"Path({str(stubborn_pid)!r}).write_text(str(p.pid), encoding='ascii')\n"
                "time.sleep(60)\n"
            )
            with self.assertRaises(subprocess.TimeoutExpired):
                prove._run_tree([sys.executable, "-c", parent_script], timeout=1.0)
            _assert_dead("sigterm-ignoring child in original pgid", stubborn_pid)

            # 2) Nested _run_kill_tree grandchild + great-grandchild even when /proc fails with ENFILE
            #    AND the outer runner dies abruptly (os._exit on SIGTERM without running except/killpg).
            gc_pid_file = Path(td) / "grandchild.pid"
            ggc_pid_file = Path(td) / "greatgrandchild.pid"
            inner_script = (
                "import os, subprocess, sys, time\n"
                "from pathlib import Path\n"
                f"Path({str(gc_pid_file)!r}).write_text(str(os.getpid()), encoding='ascii')\n"
                "p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])\n"
                f"Path({str(ggc_pid_file)!r}).write_text(str(p.pid), encoding='ascii')\n"
                "time.sleep(60)\n"
            )
            abrupt_outer = (
                "import os, signal, sys\n"
                f"sys.path.insert(0, {str(ROOT / 'tests')!r})\n"
                "import test_seed\n"
                "orig = signal.signal\n"
                "def _abrupt(sig, h):\n"
                "    if sig == signal.SIGTERM:\n"
                "        return orig(sig, lambda _s, _f: os._exit(143))\n"
                "    return orig(sig, h)\n"
                "signal.signal = _abrupt\n"
                f"test_seed.TiersReader._run_kill_tree([sys.executable, '-c', {inner_script!r}], timeout=60)\n"
            )
            with mock.patch("prove.os.listdir", side_effect=OSError(_errno.ENFILE, "Too many open files in system")):
                with self.assertRaises(subprocess.TimeoutExpired):
                    prove._run_tree([sys.executable, "-c", abrupt_outer], timeout=1.5)
            _assert_dead("nested grandchild under ENFILE + abrupt runner exit", gc_pid_file)
            _assert_dead("nested great-grandchild under ENFILE + abrupt runner exit", ggc_pid_file)

            # 3) Abrupt external SIGKILL of the runner immediately after Popen (before parent resumes,
            #    while the nested workload has already spawned a great-grandchild) still kills both
            #    because _preexec registered the new PGID before execve().
            sigkill_gc = Path(td) / "sigkill_gc.pid"
            sigkill_ggc = Path(td) / "sigkill_ggc.pid"
            sigkill_inner = (
                "import os, subprocess, sys, time\n"
                "from pathlib import Path\n"
                f"Path({str(sigkill_gc)!r}).write_text(str(os.getpid()), encoding='ascii')\n"
                "p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])\n"
                f"Path({str(sigkill_ggc)!r}).write_text(str(p.pid), encoding='ascii')\n"
                "time.sleep(60)\n"
            )
            sigkill_outer = (
                "import os, signal, subprocess, sys, time\n"
                "from pathlib import Path\n"
                f"sys.path.insert(0, {str(ROOT / 'tests')!r})\n"
                "import test_seed\n"
                "real_popen = subprocess.Popen\n"
                "def _delayed_popen(*a, **kw):\n"
                "    p = real_popen(*a, **kw)\n"
                f"    while not Path({str(sigkill_ggc)!r}).is_file():\n"
                "        time.sleep(0.02)\n"
                "    os.kill(os.getpid(), signal.SIGKILL)\n"
                "    return p\n"
                "subprocess.Popen = _delayed_popen\n"
                f"test_seed.TiersReader._run_kill_tree([sys.executable, '-c', {sigkill_inner!r}], timeout=60)\n"
            )
            with mock.patch("prove.os.listdir", side_effect=OSError(_errno.ENFILE, "Too many open files in system")):
                rc = prove._run_tree([sys.executable, "-c", sigkill_outer], timeout=10.0)
            self.assertEqual(rc, -signal.SIGKILL)
            _assert_dead("nested grandchild after pre-resume runner SIGKILL (-9)", sigkill_gc)
            _assert_dead("nested great-grandchild after pre-resume runner SIGKILL (-9)", sigkill_ggc)

            # 4) Failed Popen restores the previous SIGTERM handler.
            prev_handler = signal.getsignal(signal.SIGTERM)
            with mock.patch("subprocess.Popen", side_effect=OSError(_errno.ENFILE, "Too many open files")):
                with self.assertRaises(OSError):
                    TiersReader._run_kill_tree([sys.executable, "-c", "pass"], timeout=5)
            self.assertIs(signal.getsignal(signal.SIGTERM), prev_handler)

    @staticmethod
    def _clean_cmake_env():
        return {k: v for k, v in os.environ.items()
                if k.upper() not in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS",
                                     "CMAKE_TOOLCHAIN_FILE", "CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER")}

    def test_internal_shipping_program_refuses_unchecked(self):
        import shutil

        part = {p["name"]: p for p in bootstrap.components()}
        cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
        ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])
        with tempfile.TemporaryDirectory() as td:
            fake_sdk = Path(td) / "sdk"
            shutil.copytree(ROOT / "cmake", fake_sdk / "cmake")
            shutil.copy2(ROOT / "toolchain.json", fake_sdk / "toolchain.json")
            shutil.copy2(ROOT / "parts.json", fake_sdk / "parts.json")
            if os.name == "nt":
                shutil.copytree(ROOT / "ui", fake_sdk / "ui")
            else:
                (fake_sdk / "ui").symlink_to(ROOT / "ui")
            (fake_sdk / "tools").mkdir()
            shutil.copy2(ROOT / "tools" / "bootstrap.py", fake_sdk / "tools" / "bootstrap.py")
            shutil.copy2(ROOT / "tools" / "ui_sources.py", fake_sdk / "tools" / "ui_sources.py")
            (fake_sdk / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
            (fake_sdk / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(InternalUnchecked LANGUAGES C)\n"
                "include(cmake/ImpossibleSDK.cmake)\n"
                "impossible_add_program(bad-internal CONSOLE UNCHECKED SOURCES main.c)\n",
                encoding="utf-8",
            )
            rc, out_s, err_s = TiersReader._run_kill_tree(
                [cmake_exe, "-S", str(fake_sdk), "-B", str(Path(td) / "b"), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                 f"-DCMAKE_TOOLCHAIN_FILE={fake_sdk / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={bootstrap.home(part['llvm-mingw'])}",
                 f"-DPython3_EXECUTABLE={sys.executable}"],
                timeout=120, env=self._clean_cmake_env(),
            )
            self.assertNotEqual(rc, 0)
            self.assertIn("UNCHECKED is not allowed on impossible_add_program", out_s + err_s)

    def test_incremental_configure_retires_legacy_root_copy(self):
        part = {p["name"]: p for p in bootstrap.components()}
        src_part = {p["name"]: p for p in bootstrap.sources()}
        cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
        ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])
        clean_env = self._clean_cmake_env()
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "b"
            cfg_cmd = [
                cmake_exe, "-S", str(ROOT), "-B", str(out), "-G", "Ninja",
                f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                f"-DIMPOSSIBLE_LLVM={bootstrap.home(part['llvm-mingw'])}",
                f"-DIMPOSSIBLE_LLVM_RUNTIMES={bootstrap.home(src_part['llvm-runtimes'])}",
                f"-DPython3_EXECUTABLE={sys.executable}",
                "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_C_FLAGS=", "-DCMAKE_CXX_FLAGS=", "-DCMAKE_EXE_LINKER_FLAGS=",
                "-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG", "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG",
            ]
            rc, out_s, err_s = TiersReader._run_kill_tree(cfg_cmd, timeout=180, env=clean_env)
            self.assertEqual(rc, 0, out_s + err_s)
            rc, out_s, err_s = TiersReader._run_kill_tree(
                [cmake_exe, "--build", str(out), "--target", "test-host"], timeout=180, env=clean_env)
            self.assertEqual(rc, 0, out_s + err_s)
            self.assertTrue((out / "test" / "test-host.exe").is_file())
            self.assertFalse((out / "test-host.exe").exists())

            # Plant an unmarked legacy root copy without touching any source or deleting the marked target.
            legacy = out / "test-host.exe"
            legacy.write_bytes(program("hello-console"))
            if os.name != "nt":
                os.chmod(legacy, 0o000)
            self.assertTrue(os.path.lexists(legacy))

            # Re-run normal configure + build: even an unreadable legacy root copy is retired on a no-relink build.
            rc, out_s, err_s = TiersReader._run_kill_tree(cfg_cmd, timeout=180, env=clean_env)
            self.assertEqual(rc, 0, out_s + err_s)
            rc, out_s, err_s = TiersReader._run_kill_tree(
                [cmake_exe, "--build", str(out), "--target", "test-host"], timeout=180, env=clean_env)
            self.assertEqual(rc, 0, out_s + err_s)
            self.assertFalse(os.path.lexists(legacy), "legacy unmarked root copy was not retired")
            self.assertTrue(check_imports.is_test_build((out / "test" / "test-host.exe").read_bytes()))

            # Undeletable legacy path (a directory cannot be unlinked) fails configure naming the file.
            blocker = out / "test-host.exe"
            blocker.mkdir()
            (blocker / "held").write_text("locked", encoding="utf-8")
            rc, out_s, err_s = TiersReader._run_kill_tree(cfg_cmd, timeout=180, env=clean_env)
            self.assertNotEqual(rc, 0)
            self.assertIn("could not remove legacy unmarked executable", out_s + err_s)
            self.assertIn("test-host.exe", out_s + err_s)

    def test_app_build_cli_refuses_marked_executable_local_and_pinned(self):
        app_build_py = str(ROOT / "tools" / "app_build.py")
        marked_src = (BUILD / "test" / "test-host.exe").as_posix()
        with tempfile.TemporaryDirectory() as td:
            app = Path(td) / "app"
            app.mkdir()
            (app / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
            (app / "sdk.json").write_text(
                json.dumps({"commit": "5083ff819390f6dd3551514c71262f6ae7ca47fa"}) + "\n",
                encoding="utf-8",
            )
            # Clean shipping app passes.
            (app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(CleanApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(clean-app CONSOLE TIER 0 SOURCES main.c)\n",
                encoding="utf-8",
            )
            out_ok = Path(td) / "out_ok"
            rc, out_s, err_s = TiersReader._run_kill_tree(
                [sys.executable, app_build_py, str(app), "--any-sdk", "--no-test", "--out", str(out_ok)],
                timeout=300,
            )
            self.assertEqual(rc, 0, out_s + err_s)

            # App that copies a marked test executable into a nested output directory (including extensionless payload) is refused.
            for staged_rel in ("nested/smuggled.exe", "nested/payload"):
                (app / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 4.0)\n"
                    "project(SmuggleApp LANGUAGES C)\n"
                    'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                    "impossible_add_program(clean-app CONSOLE TIER 0 SOURCES main.c)\n"
                    "add_custom_command(TARGET clean-app POST_BUILD\n"
                    '    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/nested"\n'
                    f'    COMMAND "${{CMAKE_COMMAND}}" -E copy_if_different "{marked_src}" "${{CMAKE_BINARY_DIR}}/{staged_rel}")\n',
                    encoding="utf-8",
                )
                branches = (("local", ["--any-sdk"]), ("pinned", [])) if staged_rel.endswith(".exe") else (("local", ["--any-sdk"]),)
                for label, extra_flags in branches:
                    out_bad = Path(td) / f"out_{label}_{Path(staged_rel).name}"
                    rc, out_s, err_s = TiersReader._run_kill_tree(
                        [sys.executable, app_build_py, str(app), *extra_flags, "--no-test", "--out", str(out_bad)],
                        timeout=300,
                    )
                    self.assertNotEqual(rc, 0, f"{label} ({staged_rel}) app_build must refuse marked executable")
                    combined = out_s + err_s
                    self.assertIn(staged_rel, combined, f"{label}: missing filename in {combined!r}")
                    self.assertIn(check_imports.TEST_BUILD_REASON, combined, f"{label}: missing reason in {combined!r}")

    def test_private_import_library_generation_link_refusal_and_regeneration(self):
        import gen_imports
        import shutil

        part = {p["name"]: p for p in bootstrap.components()}
        exe_suf = ".exe" if os.name == "nt" else ""
        llvm_bin = bootstrap.home(part["llvm-mingw"]) / "bin"
        cc = llvm_bin / f"x86_64-w64-mingw32-clang{exe_suf}"
        dlltool = llvm_bin / f"llvm-dlltool{exe_suf}"
        ar = llvm_bin / f"llvm-ar{exe_suf}"
        nm = llvm_bin / f"llvm-nm{exe_suf}"
        cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
        ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])

        # 1) Header is generated into build tree only, never committed in src/.
        self.assertFalse((ROOT / "src" / "im_private.h").exists(), "im_private.h must not be committed in src/")

        # 2) Reproducible generation and conflicting-DLL-owner rejection.
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            by_dll = gen_imports.collect_functions(ROOT / "abi" / "tiers.json")
            self.assertIn("ExitProcess", by_dll["kernel32.dll"])
            h1, h2 = work / "h1.h", work / "h2.h"
            l1, l2 = work / "l1.a", work / "l2.a"
            gen_imports.write_header(by_dll, h1)
            gen_imports.write_header(by_dll, h2)
            gen_imports.build_import_lib(by_dll, l1, dlltool=dlltool, ar=ar)
            gen_imports.build_import_lib(by_dll, l2, dlltool=dlltool, ar=ar)
            self.assertEqual(h1.read_bytes(), h2.read_bytes())
            self.assertEqual(l1.read_bytes(), l2.read_bytes())

            # Build path containing a semicolon must not be truncated by llvm-ar MRI syntax.
            semi_lib = work / "semi;dir" / "libim_win.a"
            gen_imports.build_import_lib(by_dll, semi_lib, dlltool=dlltool, ar=ar)
            self.assertEqual(semi_lib.read_bytes(), l1.read_bytes())

            # Conflicting DLL owners for one function name must fail naming the function and both DLLs.
            bad_tiers = json.loads((ROOT / "abi" / "tiers.json").read_text(encoding="utf-8"))
            bad_tiers["tiers"][0]["functions"]["user32.dll"] = ["ExitProcess"]
            bad_tiers_path = work / "bad_tiers.json"
            bad_tiers_path.write_text(json.dumps(bad_tiers), encoding="utf-8")
            with self.assertRaisesRegex(gen_imports.GenImportsError, r"ExitProcess.*kernel32\.dll.*user32\.dll"):
                gen_imports.collect_functions(bad_tiers_path)

            # Standalone check_parts._generate_private_header translates GenImportsError/TiersError to PartsError.
            import check_parts as check_parts_mod
            bad_root = work / "bad_cp_root"
            (bad_root / "abi").mkdir(parents=True)
            (bad_root / "abi" / "tiers.json").write_text(bad_tiers_path.read_text(encoding="utf-8"), encoding="utf-8")
            with self.assertRaisesRegex(check_parts_mod.PartsError, r"ExitProcess.*kernel32\.dll.*user32\.dll"):
                check_parts_mod._generate_private_header(bad_root, work / "unused_im_private.h")

            # 3) Object compiled with -include im_private.h links against libim_win.a and imports kernel32.dll ExitProcess.
            src_c = work / "exit_only.c"
            src_c.write_text(
                "__declspec(dllimport) void ExitProcess(unsigned int);\n"
                "void impossible_start(void) { ExitProcess(0); }\n",
                encoding="utf-8",
            )
            ok_obj = work / "ok.obj"
            rc, o, e = TiersReader._run_kill_tree(
                [str(cc), "-c", "-ffreestanding", "-include", str(h1), str(src_c), "-o", str(ok_obj)], timeout=60,
            )
            self.assertEqual(rc, 0, o + e)
            ok_exe = work / "ok.exe"
            rc, o, e = TiersReader._run_kill_tree(
                [str(cc), "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 str(ok_obj), str(l1), "-o", str(ok_exe)], timeout=60,
            )
            self.assertEqual(rc, 0, o + e)
            self.assertEqual(list(check_imports.Image(ok_exe.read_bytes()).imports()), [("kernel32.dll", "ExitProcess")])

            # 4) Object calling plain ExitProcess (without im_private.h) fails to link against libim_win.a.
            plain_obj = work / "plain.obj"
            rc, o, e = TiersReader._run_kill_tree(
                [str(cc), "-c", "-ffreestanding", str(src_c), "-o", str(plain_obj)], timeout=60,
            )
            self.assertEqual(rc, 0, o + e)
            rc, o, e = TiersReader._run_kill_tree(
                [str(cc), "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 str(plain_obj), str(l1), "-o", str(work / "plain.exe")], timeout=60,
            )
            self.assertNotEqual(rc, 0, "plain ExitProcess must fail to link against libim_win.a")
            self.assertIn("ExitProcess", o + e)
            self.assertIn("undefined symbol", (o + e).lower())

            # 5) Only Windows-layer translation units receive -include im_private.h, and no shipping link uses system libs.
            ninja_path = BUILD / "build.ninja"
            if ninja_path.is_file():
                ninja_text = ninja_path.read_text(encoding="utf-8")
                blocks = ninja_text.split("\nbuild ")
                win_expected = {
                    *json.loads((ROOT / "parts.json").read_text(encoding="utf-8"))["windows_layer"],
                    *json.loads((ROOT / "parts/cxx/runtime_sources.json").read_text(encoding="utf-8"))["windows_sources"],
                }
                seen_with_inc = set()
                for blk in blocks[1:]:
                    lines = blk.splitlines()
                    first = lines[0]
                    if ": C_COMPILER__" in first or ": CXX_COMPILER__" in first:
                        flags_lines = [ln for ln in lines[1:] if ln.strip().startswith("FLAGS =")]
                        flags_str = " ".join(flags_lines)
                        has_inc = bool(re.search(r"-include\s+\S*im_private\.h", flags_str))
                        matched = next(
                            (w for w in win_expected if re.search(rf"(?:^|/){re.escape(w)}(?:\.obj|\s|$)", first)),
                            None,
                        )
                        if has_inc:
                            self.assertIsNotNone(matched, f"non-Windows-layer source received -include im_private.h: {first}")
                            seen_with_inc.add(matched)
                        elif matched is not None:
                            self.fail(f"Windows-layer source missing -include im_private.h in FLAGS: {first}")
                self.assertEqual(seen_with_inc, win_expected)
                sys_libs = ("-lkernel32", "-luser32", "-lgdi32", "-lshell32", "-lwinmm", "-lws2_32", "-lbcrypt", "-lcrypt32", "-ldwmapi")
                for shipping in ("hello-console.exe", "hello-window.exe", "hello-cxx.exe", "selftest.exe"):
                    ship_blocks = [b for b in blocks[1:] if b.startswith(f"{shipping}: ")]
                    self.assertTrue(ship_blocks, f"missing ninja link rule for {shipping}")
                    for lib in sys_libs:
                        self.assertNotIn(lib, ship_blocks[0], f"shipping target {shipping} still links {lib}")

            # 6) Adding a function to abi/tiers.json regenerates both im_private.h and libim_win.a in CMake.
            mini_sdk = work / "mini_sdk"
            shutil.copytree(ROOT / "cmake", mini_sdk / "cmake")
            shutil.copytree(ROOT / "abi", mini_sdk / "abi")
            shutil.copy2(ROOT / "toolchain.json", mini_sdk / "toolchain.json")
            shutil.copy2(ROOT / "parts.json", mini_sdk / "parts.json")
            for sub in ("src", "ui", "parts", "include"):
                if os.name == "nt":
                    shutil.copytree(ROOT / sub, mini_sdk / sub)
                else:
                    (mini_sdk / sub).symlink_to(ROOT / sub)
            (mini_sdk / "tools").mkdir()
            for tool_name in ("bootstrap.py", "tiers.py", "gen_imports.py", "check_imports.py", "link_check.py", "ui_sources.py"):
                shutil.copy2(ROOT / "tools" / tool_name, mini_sdk / "tools" / tool_name)
            (mini_sdk / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(MiniSDK LANGUAGES C)\n"
                "include(cmake/ImpossibleSDK.cmake)\n",
                encoding="utf-8",
            )
            mini_out = work / "mini_out"
            rc, o, e = TiersReader._run_kill_tree(
                [cmake_exe, "-S", str(mini_sdk), "-B", str(mini_out), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                 f"-DCMAKE_TOOLCHAIN_FILE={mini_sdk / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={bootstrap.home(part['llvm-mingw'])}",
                 f"-DPython3_EXECUTABLE={sys.executable}"],
                timeout=120, env=self._clean_cmake_env(),
            )
            self.assertEqual(rc, 0, o + e)
            rc, o, e = TiersReader._run_kill_tree(
                [cmake_exe, "--build", str(mini_out), "--target", "ImpossibleWinImportsGen"],
                timeout=120, env=self._clean_cmake_env(),
            )
            self.assertEqual(rc, 0, o + e)
            gen_h = mini_out / "generated" / "im_private.h"
            gen_a = mini_out / "generated" / "libim_win.a"
            self.assertNotIn("ImProbeAddedFn", gen_h.read_text(encoding="utf-8"))
            tiers_doc = json.loads((mini_sdk / "abi" / "tiers.json").read_text(encoding="utf-8"))
            tiers_doc["tiers"][0]["functions"]["kernel32.dll"].append("ImProbeAddedFn")
            (mini_sdk / "abi" / "tiers.json").write_text(json.dumps(tiers_doc), encoding="utf-8")
            rc, o, e = TiersReader._run_kill_tree(
                [cmake_exe, "--build", str(mini_out), "--target", "ImpossibleWinImportsGen"],
                timeout=120, env=self._clean_cmake_env(),
            )
            self.assertEqual(rc, 0, o + e)
            self.assertIn("#define ImProbeAddedFn im$ImProbeAddedFn", gen_h.read_text(encoding="utf-8"))
            rc, o, e = TiersReader._run_kill_tree([str(nm), "-g", "--defined-only", str(gen_a)], timeout=60)
            self.assertEqual(rc, 0, o + e)
            self.assertIn("im$ImProbeAddedFn", o)

    def test_objects_json_reproducible_and_link_check_refuses_unrecorded_inputs(self):
        import time

        part = {p["name"]: p for p in bootstrap.components()}
        exe_suf = ".exe" if os.name == "nt" else ""
        llvm_bin = bootstrap.home(part["llvm-mingw"]) / "bin"
        cc = llvm_bin / f"x86_64-w64-mingw32-clang{exe_suf}"
        ar = llvm_bin / f"llvm-ar{exe_suf}"
        cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
        ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])
        clean_env = self._clean_cmake_env()

        # Verify SDK's own build/objects.json exists and records app.rc.res + libim_win.a + all .a archives (including implibs).
        sdk_db_path = BUILD / "objects.json"
        self.assertTrue(sdk_db_path.is_file(), f"missing {sdk_db_path}")
        sdk_db = json.loads(sdk_db_path.read_text(encoding="utf-8"))
        sdk_paths = {e["path"]: e for e in sdk_db["objects"]}
        self.assertIn("generated/libim_win.a", sdk_paths)
        self.assertEqual(sdk_paths["generated/libim_win.a"]["source"], "sdk/abi/tiers.json")
        self.assertTrue(any(p.endswith("app.rc.res") for p in sdk_paths), "hello-window app.rc.res missing from objects.json")
        for archive in BUILD.rglob("*.a"):
            rel = archive.relative_to(BUILD).as_posix()
            if rel.startswith("."):
                continue
            self.assertIn(rel, sdk_paths, f"SDK-produced archive {rel} missing from objects.json")

        def _cfg_and_build(src_dir, out_dir):
            rc, o, e = TiersReader._run_kill_tree(
                [cmake_exe, "-S", str(src_dir), "-B", str(out_dir), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                 f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                 f"-DIMPOSSIBLE_LLVM={bootstrap.home(part['llvm-mingw'])}",
                 f"-DIMPOSSIBLE_SDK_DIR={ROOT}",
                 f"-DPython3_EXECUTABLE={sys.executable}",
                 "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_C_FLAGS=", "-DCMAKE_CXX_FLAGS=", "-DCMAKE_EXE_LINKER_FLAGS=",
                 "-DCMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG", "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG"],
                timeout=180, env=clean_env,
            )
            if rc != 0:
                return rc, o + e
            rc2, o2, e2 = TiersReader._run_kill_tree(
                [cmake_exe, "--build", str(out_dir)], timeout=180, env=clean_env,
            )
            return rc2, o + e + o2 + e2

        def _assert_lc_diag(log_text, expect_input, expect_reason, label):
            lc_lines = [line for line in log_text.splitlines() if "link_check:" in line]
            self.assertTrue(
                any(expect_input in line and expect_reason in line for line in lc_lines),
                f"{label}: expected single link_check: line with {expect_input!r} and {expect_reason!r}, got:\n"
                + "\n".join(lc_lines) + f"\nfull:\n{log_text}",
            )

        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            # 1) Two clean builds across different directories and different seconds (including a build-tree
            #    generated C source) produce byte-identical objects.json with zero host paths.
            app1 = work / "app_one"
            app2 = work / "app_two"
            for adir in (app1, app2):
                adir.mkdir()
                (adir / "vendor.c").write_text("int vendor_add(int a, int b) { return a + b; }\n", encoding="utf-8")
                (adir / "table.c.in").write_text("int gen_table_val(void) { return 22; }\n", encoding="utf-8")
                (adir / "main.c").write_text(
                    "#include <impossible/base.h>\n"
                    "extern int vendor_add(int a, int b);\n"
                    "extern int gen_table_val(void);\n"
                    "int im_main(void) { return vendor_add(20, gen_table_val()) == 42 ? 0 : 1; }\n",
                    encoding="utf-8",
                )
                (adir / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 4.0)\n"
                    "project(ReproApp LANGUAGES C)\n"
                    'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                    'configure_file("${CMAKE_CURRENT_SOURCE_DIR}/table.c.in" "${CMAKE_BINARY_DIR}/generated/table.c" COPYONLY)\n'
                    'add_library(vendor STATIC vendor.c "${CMAKE_BINARY_DIR}/generated/table.c")\n'
                    "impossible_add_program(repro-win WINDOW TIER 1 SOURCES main.c)\n"
                    "target_link_libraries(repro-win PRIVATE vendor)\n",
                    encoding="utf-8",
                )
            out1 = work / "out_1"
            out2 = work / "out_2"
            rc1, log1 = _cfg_and_build(app1, out1)
            self.assertEqual(rc1, 0, log1)
            time.sleep(1.1)
            rc2, log2 = _cfg_and_build(app2, out2)
            self.assertEqual(rc2, 0, log2)
            db1 = (out1 / "objects.json").read_bytes()
            db2 = (out2 / "objects.json").read_bytes()
            self.assertEqual(db1, db2, "objects.json differed across two clean builds in different seconds/directories")
            db1_obj = json.loads(db1.decode("utf-8"))
            db1_paths = {e["path"]: e for e in db1_obj["objects"]}
            self.assertIn("libvendor.a", db1_paths)
            self.assertTrue(any(e["source"] == "build/generated/table.c" for e in db1_obj["objects"]),
                            f"generated C source not normalized to build/generated/table.c in {db1_obj}")
            self.assertTrue(any(p.endswith("app.rc.res") and e["source"] == "sdk/src/app.rc" for p, e in db1_paths.items()))
            self.assertNotIn(str(work), db1.decode("utf-8"), "host directory leaked into objects.json")

            # 2) Build a prebuilt .obj, regular .lib, thin .a, and a Clang --config file outside CMake.
            pre_c = work / "prebuilt.c"
            pre_c.write_text("int prebuilt_fn(void) { return 7; }\n", encoding="utf-8")
            pre_obj = work / "prebuilt.obj"
            pre_lib = work / "prebuilt.lib"
            thin_a = work / "thin.a"
            cfg_file = work / "sneaky.cfg"
            cfg_file.write_text(f"{pre_lib.as_posix()}\n", encoding="utf-8")
            rc, o, e = TiersReader._run_kill_tree([str(cc), "-c", "-ffreestanding", str(pre_c), "-o", str(pre_obj)], timeout=60)
            self.assertEqual(rc, 0, o + e)
            rc, o, e = TiersReader._run_kill_tree([str(ar), "qc", str(pre_lib), str(pre_obj)], timeout=60)
            self.assertEqual(rc, 0, o + e)
            rc, o, e = TiersReader._run_kill_tree([str(ar), "qcT", str(thin_a), str(pre_obj)], timeout=60)
            self.assertEqual(rc, 0, o + e)

            # 3) Prebuilt .lib, direct .obj, -Wl,<file>, @rsp, -l/-L, --config, and -Wl,-T each fail with same-line diagnostics.
            rsp_file = work / "extra.rsp"
            rsp_file.write_text(f'"{pre_lib.as_posix()}"\n', encoding="utf-8")
            refusal_cases = [
                ("prebuilt_lib", f'target_link_libraries(bad-app PRIVATE "{pre_lib.as_posix()}")', "prebuilt.lib", "not recorded"),
                ("prebuilt_obj", f'target_link_options(bad-app PRIVATE "{pre_obj.as_posix()}")', "prebuilt.obj", "not recorded"),
                ("wl_prebuilt", f'target_link_options(bad-app PRIVATE "-Wl,{pre_lib.as_posix()}")', "prebuilt.lib", "not recorded"),
                ("rsp_prebuilt", f'target_link_options(bad-app PRIVATE "@{rsp_file.as_posix()}")', "prebuilt.lib", "not recorded"),
                ("dash_l", 'target_link_options(bad-app PRIVATE "-lkernel32")', "-lkernel32", "external library flag"),
                ("split_dash_l", 'target_link_options(bad-app PRIVATE "-l" "kernel32")', "-l kernel32", "external library flag"),
                ("dash_upper_L", f'target_link_options(bad-app PRIVATE "-L{work.as_posix()}")', "-L", "external library flag"),
                ("clang_config", f'target_link_options(bad-app PRIVATE "--config={cfg_file.as_posix()}")', "--config=", "unsupported link option"),
                ("unknown_fno", 'target_link_options(bad-app PRIVATE "-fno-sdk-review-unknown")', "-fno-sdk-review-unknown", "unsupported link option"),
                ("linker_script", f'target_link_options(bad-app PRIVATE "-Wl,-T,{cfg_file.as_posix()}")', "-T", "unsupported linker option"),
            ]
            for label, extra_cmake, expect_in, expect_reason in refusal_cases:
                bad_app = work / f"bad_{label}"
                bad_app.mkdir()
                (bad_app / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
                (bad_app / "CMakeLists.txt").write_text(
                    "cmake_minimum_required(VERSION 4.0)\n"
                    f"project(Bad_{label} LANGUAGES C)\n"
                    'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                    "impossible_add_program(bad-app CONSOLE TIER 0 SOURCES main.c)\n"
                    f"{extra_cmake}\n",
                    encoding="utf-8",
                )
                rc_b, log_b = _cfg_and_build(bad_app, work / f"out_bad_{label}")
                self.assertNotEqual(rc_b, 0, f"{label}: expected link_check failure")
                _assert_lc_diag(log_b, expect_in, expect_reason, label)

            # 4) Both immediate and deferred RULE_LAUNCH_LINK bypasses fail.
            bypass_app = work / "bad_bypass"
            bypass_app.mkdir()
            (bypass_app / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
            (bypass_app / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(BadBypass LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(bad-app CONSOLE TIER 0 SOURCES main.c)\n"
                'set_target_properties(bad-app PROPERTIES RULE_LAUNCH_LINK "")\n'
                f'target_link_libraries(bad-app PRIVATE "{pre_lib.as_posix()}")\n',
                encoding="utf-8",
            )
            rc_by, log_by = _cfg_and_build(bypass_app, work / "out_bad_bypass")
            self.assertNotEqual(rc_by, 0, "clearing RULE_LAUNCH_LINK on a shipping target must fail configure")
            self.assertIn("RULE_LAUNCH_LINK", log_by)

            defer_bypass = work / "bad_defer_bypass"
            defer_bypass.mkdir()
            (defer_bypass / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
            (defer_bypass / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(BadDeferBypass LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(bad-app_helper CONSOLE TIER 0 SOURCES main.c)\n"
                "impossible_add_program(bad-app CONSOLE TIER 0 SOURCES main.c)\n"
                "function(_sneaky_clear)\n"
                '    set_target_properties(bad-app PROPERTIES RULE_LAUNCH_LINK "")\n'
                "endfunction()\n"
                "cmake_language(DEFER CALL _sneaky_clear)\n",
                encoding="utf-8",
            )
            out_defer = work / "out_bad_defer_bypass"
            rc_db, log_db = _cfg_and_build(defer_bypass, out_defer)
            self.assertNotEqual(rc_db, 0, "deferred RULE_LAUNCH_LINK override must fail PRE_LINK prepare-link")
            _assert_lc_diag(log_db, "bad-app", "overridden to bypass link_check", "deferred_bypass_fresh")
            self.assertFalse((out_defer / "bad-app.exe").exists(), "linker ran despite deferred launcher override")

            # Reconfiguring an already-built directory with a deferred RULE_LAUNCH_LINK override must also fail
            # before relinking even when the output bytes would be identical to the previous build.
            reconf_app = work / "reconf_defer"
            reconf_app.mkdir()
            (reconf_app / "main.c").write_text("int im_main(void) { return 0; }\n", encoding="utf-8")
            reconf_cm = reconf_app / "CMakeLists.txt"
            reconf_cm.write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(ReconfDefer LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(reconf-app CONSOLE TIER 0 SOURCES main.c)\n",
                encoding="utf-8",
            )
            out_reconf = work / "out_reconf_defer"
            rc_r1, log_r1 = _cfg_and_build(reconf_app, out_reconf)
            self.assertEqual(rc_r1, 0, log_r1)
            reconf_cm.write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(ReconfDefer LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(reconf-app CONSOLE TIER 0 SOURCES main.c)\n"
                "function(_sneaky_clear)\n"
                '    set_target_properties(reconf-app PROPERTIES RULE_LAUNCH_LINK "")\n'
                "endfunction()\n"
                "cmake_language(DEFER CALL _sneaky_clear)\n",
                encoding="utf-8",
            )
            # Touch main.c with identical semantics so relink triggers with byte-identical output.
            (reconf_app / "main.c").write_text("/* relink */ int im_main(void) { return 0; }\n", encoding="utf-8")
            rc_r2, log_r2 = _cfg_and_build(reconf_app, out_reconf)
            self.assertNotEqual(rc_r2, 0, "reconfigured deferred RULE_LAUNCH_LINK override must fail PRE_LINK")
            _assert_lc_diag(log_r2, "reconf-app", "overridden to bypass link_check", "deferred_bypass_reconf")

            # 5) Paired -Xlinker arguments + @ok.rsp link cleanly; thin archive (both ar qcT and planted
            #    recorded thin.a) and tampered archive fail on their exact diagnostic lines.
            ok_rsp = work / "ok.rsp"
            vendor_a = out1 / "libvendor.a"
            main_obj = out1 / "CMakeFiles" / "repro-win.dir" / "main.c.obj"
            sdk_a = out1 / "libImpossibleSDK.a"
            win_a = out1 / "generated" / "libim_win.a"
            ok_rsp.write_text(
                "\n".join(f'"{p.as_posix()}"' for p in (main_obj, vendor_a, sdk_a, win_a)) + "\n",
                encoding="utf-8",
            )
            link_check_py = str(ROOT / "tools" / "link_check.py")
            rsp_exe = work / "ok_from_rsp.exe"
            rc_ok, o_ok, e_ok = TiersReader._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(out1 / ".objects"), "--db", str(out1 / "objects.json"),
                 "--build-dir", str(out1), "--sdk-dir", str(ROOT), "--",
                 str(cc), "-nostdlib", "-Xlinker", "--entry", "-Xlinker", "impossible_start",
                 "-Wl,--subsystem,console", f"@{ok_rsp}", "-o", str(rsp_exe)],
                timeout=60,
            )
            self.assertEqual(rc_ok, 0, o_ok + e_ok)
            self.assertTrue(rsp_exe.is_file())

            # Thin archive refused at archiver invocation (qcT).
            rc_art, o_art, e_art = TiersReader._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(out1 / ".objects"), "--db", str(out1 / "objects.json"),
                 "--build-dir", str(out1), "--",
                 str(ar), "qcT", str(out1 / "thin_from_ar.a"), str(main_obj)],
                timeout=60,
            )
            self.assertNotEqual(rc_art, 0, "llvm-ar qcT must be refused")
            _assert_lc_diag(o_art + e_art, "qcT", "thin archive option", "ar_thin")

            # Thin archive with a planted receipt reaches the thin-magic check during link staging.
            import hashlib
            planted_thin = out2 / "libvendor.a"
            planted_thin.write_bytes(thin_a.read_bytes())
            thin_sha = hashlib.sha256(planted_thin.read_bytes()).hexdigest()
            rec_key = hashlib.sha256(b"libvendor.a").hexdigest()[:24]
            (out2 / ".objects" / f"{rec_key}.json").write_text(
                json.dumps({"real_rel": "libvendor.a", "path": "libvendor.a", "source": ["vendor.c"], "sha256": thin_sha}),
                encoding="utf-8",
            )
            rc_th, o_th, e_th = TiersReader._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(out2 / ".objects"), "--db", str(out2 / "objects.json"),
                 "--build-dir", str(out2), "--",
                 str(cc), "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 str(out2 / "CMakeFiles" / "repro-win.dir" / "main.c.obj"), str(planted_thin),
                 str(out2 / "libImpossibleSDK.a"), str(out2 / "generated" / "libim_win.a"),
                 "-o", str(work / "thin_out.exe")],
                timeout=60,
            )
            self.assertNotEqual(rc_th, 0, "recorded thin archive must be refused by thin-magic check")
            _assert_lc_diag(o_th + e_th, "libvendor.a", "thin archives are refused", "recorded_thin")

            # Tampered archive fails sha256 check.
            vendor_a.write_bytes(vendor_a.read_bytes() + b"\0")
            rc_tamper, o_t, e_t = TiersReader._run_kill_tree(
                [sys.executable, "-B", link_check_py, "link",
                 "--objects-dir", str(out1 / ".objects"), "--db", str(out1 / "objects.json"),
                 "--build-dir", str(out1), "--",
                 str(cc), "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                 f"@{ok_rsp}", "-o", str(work / "tampered.exe")],
                timeout=60,
            )
            self.assertNotEqual(rc_tamper, 0, "tampered archive must fail sha256 check")
            _assert_lc_diag(o_t + e_t, "libvendor.a", "sha256 mismatch", "tampered_archive")

            # 6) Incremental target removal retires stale receipts even when old archive stays on disk.
            (app1 / "main.c").write_text("#include <impossible/base.h>\nint im_main(void) { return 0; }\n", encoding="utf-8")
            (app1 / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 4.0)\n"
                "project(ReproApp LANGUAGES C)\n"
                'include("${IMPOSSIBLE_SDK_DIR}/cmake/ImpossibleSDK.cmake")\n'
                "impossible_add_program(repro-win WINDOW TIER 1 SOURCES main.c)\n",
                encoding="utf-8",
            )
            self.assertTrue(vendor_a.is_file(), "old libvendor.a should still be on disk before reconfigure")
            rc_inc, log_inc = _cfg_and_build(app1, out1)
            self.assertEqual(rc_inc, 0, log_inc)
            self.assertTrue(vendor_a.is_file(), "old libvendor.a left on disk by Ninja")
            inc_db = json.loads((out1 / "objects.json").read_text(encoding="utf-8"))
            self.assertNotIn("libvendor.a", {e["path"] for e in inc_db["objects"]},
                             "removed target's archive receipt was not retired on incremental reconfigure")

            # 7) Building a single Ninja object target updates objects.json immediately without a link step.
            obj_rel = "CMakeFiles/repro-win.dir/main.c.obj"
            before_sha = {e["path"]: e["sha256"] for e in inc_db["objects"]}[obj_rel]
            (app1 / "main.c").write_text("#include <impossible/base.h>\nint im_main(void) { return 9; }\n", encoding="utf-8")
            rc_obj, o_obj, e_obj = TiersReader._run_kill_tree(
                [ninja_exe, "-C", str(out1), obj_rel], timeout=60, env=clean_env,
            )
            self.assertEqual(rc_obj, 0, o_obj + e_obj)
            after_db = json.loads((out1 / "objects.json").read_text(encoding="utf-8"))
            after_sha = {e["path"]: e["sha256"] for e in after_db["objects"]}[obj_rel]
            disk_sha = hashlib.sha256((out1 / obj_rel).read_bytes()).hexdigest()
            self.assertNotEqual(after_sha, before_sha, "single-object Ninja build did not update objects.json")
            self.assertEqual(after_sha, disk_sha, "objects.json sha256 did not match rebuilt single object")
            # Even if objects.json is transiently unreadable/corrupted during a single-object build,
            # _upsert_manifest_entry rebuilds the full manifest from authoritative .objects/ receipts.
            before_other = {e["path"]: e for e in after_db["objects"] if e["path"] != obj_rel}
            (out1 / "objects.json").write_text("{truncated", encoding="utf-8")
            (app1 / "main.c").write_text("#include <impossible/base.h>\nint im_main(void) { return 11; }\n", encoding="utf-8")
            rc_rec, o_rec, e_rec = TiersReader._run_kill_tree(
                [ninja_exe, "-C", str(out1), obj_rel], timeout=60, env=clean_env,
            )
            self.assertEqual(rc_rec, 0, o_rec + e_rec)
            recovered_db = json.loads((out1 / "objects.json").read_text(encoding="utf-8"))
            rec_map = {e["path"]: e for e in recovered_db["objects"]}
            self.assertEqual({k: v for k, v in rec_map.items() if k != obj_rel}, before_other,
                             "single-object build altered or discarded unaffected entries on manifest read failure")
            self.assertEqual(rec_map[obj_rel]["sha256"], hashlib.sha256((out1 / obj_rel).read_bytes()).hexdigest())

    def test_file_lock_waits_without_writing_empty_lock_file(self):
        # Regression: on Windows, writing a dummy byte to a 0-byte lock file before
        # locking raised PermissionError (ERROR_LOCK_VIOLATION) in flush() when a
        # parallel Ninja job already held byte 0 locked.
        tools_dir = str(ROOT / "tools")
        with tempfile.TemporaryDirectory() as td:
            work = Path(td)
            cases = [
                ("link_check", "_FileLock", work / "objects.lock", "LinkCheckError"),
                ("bootstrap", "_DirLock", work / "boot.lock", "ValueError"),
            ]
            for mod_name, cls_name, lock_file, err_name in cases:
                if os.name == "nt":
                    import msvcrt
                    holder = open(lock_file, "a+b")
                    try:
                        holder.seek(0)
                        msvcrt.locking(holder.fileno(), msvcrt.LK_NBLCK, 1)
                        code = (
                            f"import sys; sys.path.insert(0, {tools_dir!r}); "
                            f"import {mod_name}; {mod_name}._LOCK_TIMEOUT_S = 0.2\n"
                            f"with {mod_name}.{cls_name}({str(lock_file)!r}):\n"
                            f"    pass\n"
                        )
                        rc, o, e = TiersReader._run_kill_tree([sys.executable, "-B", "-c", code], timeout=20)
                        self.assertNotEqual(rc, 0, f"{mod_name}.{cls_name} acquired held lock")
                        self.assertNotIn("flush()", o + e, f"{mod_name}.{cls_name} hit flush error:\n{o}{e}")
                        last_line = (o + e).strip().splitlines()[-1]
                        self.assertIn(err_name, last_line, f"{mod_name}.{cls_name} unexpected error:\n{o}{e}")
                        self.assertIn("timed out waiting for lock", last_line)
                    finally:
                        holder.seek(0)
                        msvcrt.locking(holder.fileno(), msvcrt.LK_UNLCK, 1)
                        holder.close()
                code_ok = (
                    f"import sys; sys.path.insert(0, {tools_dir!r}); "
                    f"import {mod_name}\n"
                    f"with {mod_name}.{cls_name}({str(lock_file)!r}):\n"
                    f"    pass\n"
                )
                rc, o, e = TiersReader._run_kill_tree([sys.executable, "-B", "-c", code_ok], timeout=20)
                self.assertEqual(rc, 0, f"{mod_name}.{cls_name} failed after release:\n{o}{e}")
                self.assertEqual(lock_file.stat().st_size, 0, f"{mod_name}.{cls_name} wrote to lock file")


if __name__ == "__main__":
    unittest.main()
