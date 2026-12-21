#!/usr/bin/env python3
"""Check every exported header via the pinned Clang JSON AST for Windows types and unmarked void *.

    python3 tools/header_check.py [--root DIR] [--manifest parts.json] [--list]
"""
import argparse
import functools
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import bootstrap
import check_parts

# Core Windows SDK scalar, struct, handle, and COM interface names that must never appear in exported headers.
_CORE_WIN_TYPES = frozenset({
    "BOOL", "BYTE", "WORD", "DWORD", "QWORD", "UINT", "ULONG", "LONG", "SHORT", "USHORT",
    "WPARAM", "LPARAM", "LRESULT", "HRESULT", "NTSTATUS", "LSTATUS", "ATOM", "COLORREF",
    "DWORD_PTR", "ULONG_PTR", "UINT_PTR", "INT_PTR", "LONG_PTR", "SIZE_T", "SSIZE_T",
    "LPCWSTR", "LPWSTR", "LPCSTR", "LPSTR", "LPCTSTR", "LPTSTR", "LPCVOID", "LPVOID", "PVOID",
    "HANDLE", "HWND", "HCURSOR", "HDC", "HINSTANCE", "HMODULE", "HFONT", "HBITMAP", "HBRUSH",
    "HPEN", "HICON", "HRGN", "HMENU", "HPALETTE", "HGLOBAL", "HLOCAL", "HRSRC", "HKEY",
    "HMONITOR", "HHOOK", "HDWP", "HWINEVENTHOOK", "HGDIOBJ", "HTHEME", "HIMAGELIST", "HRAWINPUT",
    "HWND__", "HICON__", "HDC__", "HINSTANCE__", "HMENU__", "HBRUSH__", "HFONT__", "HBITMAP__",
    "HRGN__", "HPEN__", "HPALETTE__", "HMONITOR__", "HHOOK__", "HKEY__",
    "GUID", "IID", "CLSID", "UUID", "REFGUID", "REFIID", "REFCLSID", "LARGE_INTEGER", "ULARGE_INTEGER",
    "RECT", "tagRECT", "POINT", "tagPOINT", "SIZE", "tagSIZE", "MSG", "tagMSG", "PAINTSTRUCT",
    "WNDCLASSEXW", "WNDCLASSW", "CREATESTRUCTW",
    "BITMAPINFO", "BITMAPINFOHEADER", "CRITICAL_SECTION", "SRWLOCK", "CONDITION_VARIABLE",
    "SECURITY_ATTRIBUTES", "OVERLAPPED", "FILETIME", "SYSTEMTIME", "WIN32_FIND_DATAW",
    "IUnknown", "IDispatch", "IStream", "ISequentialStream", "IPersist", "IMoniker", "IBindCtx",
    "IEnumUnknown", "IClassFactory", "IMalloc", "IDataObject", "IDropTarget", "IDropSource",
})

_DECL_KINDS = frozenset({
    "NamespaceDecl", "FunctionDecl", "ParmVarDecl", "FieldDecl", "TypedefDecl", "TypeAliasDecl",
    "RecordDecl", "CXXRecordDecl", "EnumDecl", "EnumConstantDecl", "StaticAssertDecl",
    "CXXMethodDecl", "CXXConstructorDecl", "CXXDestructorDecl", "CXXConversionDecl",
    "TemplateTypeParmDecl", "NonTypeTemplateParmDecl", "VarDecl",
})

_FUNC_DECL_KINDS = frozenset({
    "FunctionDecl", "CXXMethodDecl", "CXXConstructorDecl", "CXXDestructorDecl", "CXXConversionDecl",
})
_INCLUDE_KIND_RE = re.compile(r"^\s*(?:#|%:)\s*(include_next|include|import)\b\s*(.*)$")

# Only accept the SDK's own IM_MEMORY / IM_CONTEXT markers preserved by Clang's macro-attributed type.
_MARKER_ATTR_RE = re.compile(r"\b(?:IM_MEMORY|IM_CONTEXT)\b")
_QUAL_WORDS = frozenset({
    "const", "volatile", "restrict", "_Atomic", "__restrict", "__restrict__",
    "struct", "union", "enum", "class",
})
_BUILTIN_WORDS = frozenset({
    "void", "char", "short", "int", "long", "signed", "unsigned", "float", "double",
    "bool", "_Bool", "wchar_t", "char8_t", "char16_t", "char32_t", "va_list", "__gnuc_va_list",
    "size_t", "ssize_t", "ptrdiff_t", "intptr_t", "uintptr_t", "max_align_t",
    "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "int_least8_t", "int_least16_t", "int_least32_t", "int_least64_t",
    "uint_least8_t", "uint_least16_t", "uint_least32_t", "uint_least64_t",
    "int_fast8_t", "int_fast16_t", "int_fast32_t", "int_fast64_t",
    "uint_fast8_t", "uint_fast16_t", "uint_fast32_t", "uint_fast64_t",
    "intmax_t", "uintmax_t", "nullptr_t", "FILE", "fpos_t", "time_t", "clock_t", "div_t", "ldiv_t", "lldiv_t",
    "IM_MEMORY", "IM_CONTEXT",
})
_TYPE_TOK_RE = re.compile(r"(?:::)?[A-Za-z_][A-Za-z0-9_]*(?:::[A-Za-z_][A-Za-z0-9_]*)*|\*|[()\[\],;]")

# Shipping compile definitions from cmake/ImpossibleSDK.cmake + Release (-O3 -DNDEBUG).
_SHIPPING_DEFINES = (
    "-O3",
    "-DNDEBUG",
    "-DUNICODE",
    "-D_UNICODE",
    "-DWIN32_LEAN_AND_MEAN",
    "-DNOMINMAX",
    "-DWINVER=0x0A00",
    "-D_WIN32_WINNT=0x0A00",
)


class HeaderCheckError(Exception):
    """Raised when an exported header violates the Windows-type or untyped-pointer contract."""


@functools.lru_cache(maxsize=4096)
def _norm_path(p):
    return os.path.normcase(os.path.realpath(str(p)))


def _pinned_llvm():
    part = next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")
    return bootstrap.home(part)


def _pinned_compilers():
    llvm = _pinned_llvm()
    suf = ".exe" if os.name == "nt" else ""
    return (
        llvm / f"bin/x86_64-w64-mingw32-clang{suf}",
        llvm / f"bin/x86_64-w64-mingw32-clang++{suf}",
    )


def _mingw_include_dirs():
    llvm = _pinned_llvm()
    dirs = []
    for rel in ("x86_64-w64-mingw32/include", "include"):
        d = llvm / rel
        if d.is_dir():
            dirs.append(_norm_path(d))
    return tuple(dirs)


@functools.lru_cache(maxsize=1)
def _mingw_windows_inventory():
    """Extract Windows handle, tag, typedef, COM interface, and namespace names from pinned MinGW SDK headers."""
    names = set(_CORE_WIN_TYPES)
    namespaces = {"Gdiplus", "Windows", "Microsoft", "ABI", "D2D1", "DirectX", "Direct3D11", "WRL"}
    pat_handle = re.compile(r"\bDECLARE_HANDLE\s*\(\s*(H[A-Z][A-Za-z0-9_]*)\s*\)")
    pat_iface = re.compile(
        r"\b(?:DECLARE_INTERFACE_?|MIDL_INTERFACE)\s*\(\s*(?:\"[^\"]*\"\s*\)\s*(?:struct|class)\s+)?(I[A-Z][A-Za-z0-9_]*)"
    )
    pat_struct_iface = re.compile(r"\b(?:interface|struct)\s+(I[A-Z][A-Za-z0-9_]{2,}|tag[A-Z][A-Za-z0-9_]+|_[A-Z][A-Z0-9_]{2,})\b")
    pat_subdir_record = re.compile(r"\b(?:struct|class|enum)\s+([A-Z][A-Za-z0-9_]{2,})\b")
    pat_typedef = re.compile(r"\btypedef\b[^;{}]*?\b([A-Za-z_][A-Za-z0-9_]{2,})\s*;")
    pat_brace_typedef = re.compile(r"\}\s*([A-Za-z_*,\s]+?)\s*;")
    pat_ns = re.compile(r"\bnamespace\s+([A-Z][A-Za-z0-9_]*)\b")
    for inc_dir in _mingw_include_dirs():
        base = Path(inc_dir)
        for hdr in sorted(base.rglob("*.h")):
            rel_parts = hdr.relative_to(base).parts
            if any(p.lower() == "c++" for p in rel_parts[:-1]):
                continue
            lname = hdr.name.lower()
            if len(rel_parts) == 1 and lname in check_parts.FREESTANDING_HEADERS:
                continue
            try:
                text = hdr.read_text(encoding="utf-8", errors="ignore")
            except OSError as err:
                raise HeaderCheckError(f"{hdr}:1: failed to read pinned SDK header: {err}") from err
            is_subdir = len(rel_parts) > 1
            for hname in pat_handle.findall(text):
                names.add(hname)
                names.add(f"{hname}__")
            names.update(pat_iface.findall(text))
            names.update(pat_struct_iface.findall(text))
            namespaces.update(pat_ns.findall(text))
            if is_subdir:
                for nm in pat_subdir_record.findall(text):
                    if nm not in _BUILTIN_WORDS and nm not in _QUAL_WORDS and not nm.startswith(("im_", "IM_")):
                        names.add(nm)
            # Collect Windows/Win32/COM/CRT typedefs from Windows SDK headers (including '} COORD, *PCOORD;').
            cands = list(pat_typedef.findall(text))
            for tail in pat_brace_typedef.findall(text):
                for part in tail.split(","):
                    tok = part.strip().lstrip("*").strip()
                    if len(tok) >= 3 and tok.isidentifier():
                        cands.append(tok)
            for nm in cands:
                if nm in _BUILTIN_WORDS or nm in _QUAL_WORDS or nm.startswith(("im_", "IM_")):
                    continue
                if is_subdir or nm.isupper() or nm.startswith(("_", "LP", "PC", "PFN", "ID3D", "IDXGI", "ID2D", "IDWrite", "IWIC")):
                    names.add(nm)
    names -= _BUILTIN_WORDS
    names -= _QUAL_WORDS
    return frozenset(names), frozenset(namespaces)


def _mingw_windows_type_names():
    return _mingw_windows_inventory()[0]


def _mingw_windows_namespaces():
    return _mingw_windows_inventory()[1]


def _is_mingw_non_freestanding(norm_file, mingw_dirs):
    if not norm_file:
        return False
    for d in mingw_dirs:
        if norm_file == d or norm_file.startswith(d + os.sep):
            name = os.path.basename(norm_file).lower()
            if name in check_parts.FREESTANDING_HEADERS:
                return False
            return True
    return False


def _resolve_include_like_clang(cur, kind, inc, inc_dirs, root, *, is_next=False):
    """Resolve an #include or #include_next directive using Clang's exact search path."""
    resolved_dirs = [Path(d).resolve() for d in inc_dirs]
    if is_next:
        cur_res = cur.resolve()
        start = 0
        for idx, d in enumerate(resolved_dirs):
            if (d / inc).resolve() == cur_res:
                start = idx + 1
                break
        search = resolved_dirs[start:]
    else:
        search = ([cur.parent.resolve()] if kind == '"' else []) + resolved_dirs
    for d in search:
        cand = (d / inc).resolve()
        if cand.is_file() and check_parts.is_within(cand, root):
            if is_next and cand == cur.resolve():
                continue
            return cand
    return None


def _check_header_includes(header_path, root, inc_dirs):
    """Reject any non-freestanding external header included directly or transitively by an exported header."""
    root = Path(root).resolve()
    seen = set()
    stack = [Path(header_path).resolve()]
    while stack:
        cur = stack.pop()
        if cur in seen or not cur.is_file():
            continue
        seen.add(cur)
        rel = cur.relative_to(root).as_posix()
        try:
            lines = check_parts._logical_lines_for_file(cur, rel)
        except check_parts.PartsError as err:
            raise HeaderCheckError(str(err)) from err
        for lineno, line in lines:
            dm = _INCLUDE_KIND_RE.match(line)
            if not dm:
                continue
            is_next = dm.group(1) == "include_next"
            rest = dm.group(2).strip()
            hm = re.match(r'^([<"])([^>"]+)[>"]', rest)
            if not hm:
                raise HeaderCheckError(f"{rel}:{lineno}: computed or malformed #include directive {rest!r}")
            kind, inc = hm.group(1), hm.group(2)
            target = _resolve_include_like_clang(cur, kind, inc, inc_dirs, root, is_next=is_next)
            if target is not None:
                if target not in seen:
                    stack.append(target)
                continue
            if kind == "<" and inc in check_parts.FREESTANDING_HEADERS:
                continue
            raise HeaderCheckError(
                f"{rel}:{lineno}: exported header must not include non-freestanding external header <{inc}>"
            )
    return sorted(seen)


def _resolve_ns_prefix(parts, scope, ns_aliases, seen=None):
    """Expand leading NamespaceAliasDecl prefixes in a qualified name tuple with cycle detection (no depth cap)."""
    if not parts or not ns_aliases:
        return parts
    seen = seen if seen is not None else set()
    for prefix_len in range(len(parts) - 1, 0, -1):
        prefix = parts[:prefix_len]
        for i in range(len(scope), -1, -1):
            key = scope[:i] + prefix
            target = ns_aliases.get(key)
            if target is not None and key not in seen:
                return _resolve_ns_prefix(target + parts[prefix_len:], (), ns_aliases, seen | {key})
    return parts


def _lookup_scoped_alias(tok, scope, typedef_map, ns_aliases=None):
    """Resolve a C/C++ typedef or using-alias token with full nested-namespace, namespace-alias, and block-scope awareness."""
    if tok.startswith("::"):
        parts = tuple(p for p in tok.split("::") if p)
        parts = _resolve_ns_prefix(parts, (), ns_aliases)
        return typedef_map.get(parts)
    parts = tuple(p for p in tok.split("::") if p)
    resolved = _resolve_ns_prefix(parts, scope, ns_aliases)
    for cand in (parts, resolved):
        for i in range(len(scope), -1, -1):
            val = typedef_map.get(scope[:i] + cand)
            if val is not None:
                return val
    return None


def _expand_type_aliases(type_str, typedef_map, scope=(), depth=0, seen=None, ns_aliases=None):
    """Recursively expand scoped typedef/using aliases in a Clang qualType string while preserving markers."""
    if not type_str or depth > 12:
        return type_str
    seen = seen or set()
    toks = _TYPE_TOK_RE.findall(type_str)
    out = []
    changed = False
    for tok in toks:
        if tok in _BUILTIN_WORDS or tok in _QUAL_WORDS or tok in seen:
            out.append(tok)
            continue
        target = _lookup_scoped_alias(tok, scope, typedef_map, ns_aliases)
        if target is not None:
            target_qt, target_scope = target
            expanded = _expand_type_aliases(target_qt, typedef_map, target_scope, depth + 1, seen | {tok}, ns_aliases)
            out.append(expanded)
            changed = True
        else:
            out.append(tok)
    if not changed:
        return type_str
    return " ".join(out)


def _find_unmarked_void_ptr(type_str):
    """Return True if type_str contains any 'void ... *' (or parenthesized 'void (*)') lacking IM_MEMORY or IM_CONTEXT."""
    if "void" not in type_str or "*" not in type_str:
        return False
    toks = _TYPE_TOK_RE.findall(type_str)
    n = len(toks)
    for i, tok in enumerate(toks):
        if tok != "void":
            continue
        j = i + 1
        marked = False
        paren_depth = 0
        while j < n and (toks[j] in _QUAL_WORDS or _MARKER_ATTR_RE.fullmatch(toks[j]) or toks[j] == "("):
            if _MARKER_ATTR_RE.fullmatch(toks[j]):
                marked = True
            elif toks[j] == "(":
                paren_depth += 1
            j += 1
        if j >= n or toks[j] != "*":
            continue
        # If '(' appeared before '*', distinguish function pointer ('void (*)(int)', 'void ((*)(int))',
        # 'void ((*))(int)') from parenthesized data pointer ('void (*)', 'void ((*))').
        if paren_depth > 0:
            open_cnt = paren_depth
            fwd = j + 1
            is_fn_ptr = False
            while fwd < n and open_cnt > 0:
                if toks[fwd] == "(":
                    open_cnt += 1
                elif toks[fwd] == ")":
                    open_cnt -= 1
                    if fwd + 1 < n and toks[fwd + 1] == "(":
                        is_fn_ptr = True
                        break
                fwd += 1
            if is_fn_ptr:
                continue
        k = i - 1
        while k >= 0 and (toks[k] in _QUAL_WORDS or _MARKER_ATTR_RE.fullmatch(toks[k])):
            if _MARKER_ATTR_RE.fullmatch(toks[k]):
                marked = True
            k -= 1
        if not marked:
            return True
    return False


def _find_windows_type_token(type_str, win_names, win_namespaces=frozenset(), scope=(), local_nonwin_names=frozenset()):
    """Return the first forbidden Windows/COM type name in type_str, or None."""
    if not type_str:
        return None
    pub_scope = tuple(s for s in scope if not s.startswith("<"))
    for tok in _TYPE_TOK_RE.findall(type_str):
        if "::" in tok:
            is_global = tok.startswith("::")
            parts = [p for p in tok.split("::") if p]
            if not parts:
                continue
            if len(parts) >= 2 and parts[0] not in win_namespaces:
                continue
            if is_global and len(parts) == 1:
                leaf = parts[0]
            else:
                leaf = parts[-1]
        else:
            leaf = tok
            # If declared in an enclosing non-Windows namespace (e.g. namespace im { struct SIZE {}; }), allow it.
            if local_nonwin_names:
                matched_local = False
                for depth in range(len(pub_scope), 0, -1):
                    if (pub_scope[:depth], leaf) in local_nonwin_names:
                        matched_local = True
                        break
                if matched_local:
                    continue
        if leaf in win_names:
            return leaf
    return None


def _advance_loc_obj(obj, loc_state):
    """Advance loc_state in Clang JSONNodeDumper order (spellingLoc then expansionLoc, or plain loc)."""
    if not isinstance(obj, dict) or not obj:
        return loc_state["file"], loc_state["line"], loc_state["col"]
    if "spellingLoc" in obj or "expansionLoc" in obj:
        sp = obj.get("spellingLoc")
        if isinstance(sp, dict):
            if sp.get("file"):
                loc_state["file"] = sp["file"]
            if isinstance(sp.get("line"), int):
                loc_state["line"] = sp["line"]
            if isinstance(sp.get("col"), int):
                loc_state["col"] = sp["col"]
        ex = obj.get("expansionLoc")
        if isinstance(ex, dict):
            if ex.get("file"):
                loc_state["file"] = ex["file"]
            if isinstance(ex.get("line"), int):
                loc_state["line"] = ex["line"]
            if isinstance(ex.get("col"), int):
                loc_state["col"] = ex["col"]
        return loc_state["file"], loc_state["line"], loc_state["col"]
    if obj.get("file"):
        loc_state["file"] = obj["file"]
    if isinstance(obj.get("line"), int):
        loc_state["line"] = obj["line"]
    if isinstance(obj.get("col"), int):
        loc_state["col"] = obj["col"]
    return loc_state["file"], loc_state["line"], loc_state["col"]


def _child_nodes(node):
    """Yield every AST child of a Clang JSON node in dump order.

    Children live in `inner` and in other keys that hold whole nodes, such as an InitListExpr's `array_filler`,
    which Clang dumps before `inner`. Locations are delta-encoded in dump order, so every walk visits children
    in that order (the init list's own closing location follows its filler, so later lines were already right;
    the order keeps each filler node's own location right). A declaration reference (`decl`, `referencedDecl`, `ownedTagDecl`) carries no location or
    children and is not a child.
    """
    for key, val in node.items():
        if key == "inner":
            for child in val:
                if isinstance(child, dict):
                    yield child
            continue
        items = val if isinstance(val, list) else (val,)
        for child in items:
            if isinstance(child, dict) and "kind" in child and ("range" in child or "loc" in child or "inner" in child):
                yield child


def _resolve_node_loc(node, loc_state):
    """Return (file, line, col, begin_pos, end_pos) for an AST node and advance loc_state in Clang dump order."""
    # Clang JSONNodeDumper emits loc, then range.begin, then range.end, updating a single
    # (LastLocFilename, LastLocLine) cursor across every SourceLocation in dump order.
    file_path, line, col = _advance_loc_obj(node.get("loc"), loc_state)
    begin_pos = (line, col)
    end_pos = (line, col)
    rng = node.get("range")
    if isinstance(rng, dict):
        _, b_ln, b_col = _advance_loc_obj(rng.get("begin"), loc_state)
        _, e_ln, e_col = _advance_loc_obj(rng.get("end"), loc_state)
        if b_ln:
            begin_pos = (b_ln, b_col)
        if e_ln:
            end_pos = (e_ln, e_col)
    return file_path, line, col, begin_pos, end_pos


def _rel_if_in_repo(raw_file, norm_file, root, root_norm):
    """Return POSIX relative path if norm_file is inside root_norm (and not exempt libc++), else None."""
    if not norm_file or not (norm_file == root_norm or norm_file.startswith(root_norm + os.sep)):
        return None
    try:
        rel = Path(raw_file).resolve().relative_to(root).as_posix()
    except ValueError:
        return None
    if check_parts._is_exempt_cxx_header(rel):
        return None
    return rel


def _check_ast_for_header(ast_root, target_norm, target_rel, root, root_norm, mingw_dirs, win_names, *, check_stdin_probes=None):
    """Walk the Clang JSON AST in dump order and validate all repo declarations exposed by target_norm."""
    loc_state = {"file": None, "line": 0, "col": 0}
    typedef_map = {}
    typedef_positions = {}
    ns_id_to_scope = {}
    raw_ns_aliases = {}
    win_decl_ids = set()
    ast_win_names = set()
    target_decls = []
    scope_ranges = []
    rel_cache = {}

    all_ast_decls = []
    seen_ast_ids = set()
    decl_ctx_scope = {}
    if isinstance(ast_root, dict) and ast_root.get("id"):
        decl_ctx_scope[ast_root["id"]] = ((), ())

    def collect(node, scope=(), ns_scope=()):
        if not isinstance(node, dict):
            return
        raw_file, line, col, begin_pos, end_pos = _resolve_node_loc(node, loc_state)
        norm_file = _norm_path(raw_file) if raw_file and not raw_file.startswith("<") else None
        kind = node.get("kind", "")
        nid = node.get("id")
        name = node.get("name") or ""
        pctx = node.get("parentDeclContextId")
        sem_scope, sem_ns_scope = decl_ctx_scope.get(pctx, (scope, ns_scope)) if pctx else (scope, ns_scope)
        if kind in ("NamespaceDecl", "NamespaceAliasDecl") and nid and name:
            ns_id_to_scope[nid] = sem_scope + (name,)
        if kind == "NamespaceAliasDecl" and name:
            aliased = node.get("aliasedNamespace")
            if isinstance(aliased, dict) and aliased.get("id"):
                raw_ns_aliases[sem_scope + (name,)] = aliased["id"]
        if _is_mingw_non_freestanding(norm_file, mingw_dirs) and name not in _BUILTIN_WORDS:
            if nid:
                win_decl_ids.add(nid)
            if name and kind in ("TypedefDecl", "TypeAliasDecl", "RecordDecl", "CXXRecordDecl", "EnumDecl"):
                ast_win_names.add(name)

        rel = None
        if check_stdin_probes is not None and raw_file == "<stdin>":
            rel = check_stdin_probes[0]
            line = check_stdin_probes[1]
        elif norm_file is not None:
            if norm_file not in rel_cache:
                rel_cache[norm_file] = _rel_if_in_repo(raw_file, norm_file, root, root_norm)
            rel = rel_cache[norm_file]

        if kind in ("TypedefDecl", "TypeAliasDecl"):
            tinfo = node.get("type") or {}
            qt = tinfo.get("qualType", "")
            if name and qt and name not in _BUILTIN_WORDS:
                tkey = sem_scope + (name,)
                typedef_map[tkey] = (qt, sem_scope)
                typedef_positions[tkey] = (rel, (line, col))

        if (
            rel == target_rel
            and kind.endswith("Decl")
            and kind != "TranslationUnitDecl"
            and not node.get("isImplicit")
            and (node.get("loc") or node.get("range"))
            and (not nid or nid not in seen_ast_ids)
        ):
            if nid:
                seen_ast_ids.add(nid)
            all_ast_decls.append((kind, name, line, col, node, sem_scope))

        child_ns_scope = (sem_ns_scope + (name,)) if (kind == "NamespaceDecl" and name) else sem_ns_scope
        if kind in ("NamespaceDecl", "RecordDecl", "CXXRecordDecl") and name:
            child_scope = sem_scope + (name,)
            if nid:
                decl_ctx_scope[nid] = (child_scope, child_ns_scope)
            if rel is not None and begin_pos[0] and end_pos[0] and end_pos >= begin_pos:
                pub_child = tuple(s for s in child_scope if not s.startswith("<"))
                if pub_child:
                    scope_ranges.append((rel, begin_pos, end_pos, pub_child))
        elif kind in _FUNC_DECL_KINDS:
            child_scope = sem_scope + (f"<fn:{name or '<unnamed>'}:{nid or line}>",)
            if nid:
                decl_ctx_scope[nid] = (child_scope, child_ns_scope)
        elif kind == "CompoundStmt":
            child_scope = sem_scope + (f"<{kind}:{nid or line}>",)
        else:
            child_scope = sem_scope
            if nid and kind in ("NamespaceDecl", "LinkageSpecDecl", "EnumDecl"):
                decl_ctx_scope[nid] = (child_scope, child_ns_scope)

        # For function declarations, visit ParmVarDecl children before the enclosing FunctionDecl so a
        # bad parameter on a later line reports the parameter's exact file:line rather than the prototype's line 1.
        is_func = kind in _FUNC_DECL_KINDS
        if rel is not None and kind in _DECL_KINDS and not is_func:
            target_decls.append((kind, name, line, node, rel, sem_scope, sem_ns_scope))
        for child in _child_nodes(node):
            collect(child, child_scope, child_ns_scope)
        if rel is not None and is_func:
            target_decls.append((kind, name, line, node, rel, sem_scope, sem_ns_scope))

    collect(ast_root)

    ns_aliases = {k: ns_id_to_scope[tid] for k, tid in raw_ns_aliases.items() if tid in ns_id_to_scope}
    eff_win_names = win_names | ast_win_names
    win_namespaces = _mingw_windows_namespaces()
    local_nonwin_names = set()
    for kind, name, _, node, _, scope, ns_scope in target_decls:
        if kind in ("RecordDecl", "CXXRecordDecl", "EnumDecl", "TypedefDecl", "TypeAliasDecl") and name:
            pub_scope = tuple(s for s in scope if not s.startswith("<"))
            if ns_scope and ns_scope[0] not in win_namespaces:
                local_nonwin_names.add((pub_scope, name))
            elif pub_scope and pub_scope[0] not in win_namespaces and (
                kind in ("CXXRecordDecl", "TypedefDecl", "TypeAliasDecl") or node.get("completeDefinition")
            ):
                local_nonwin_names.add((pub_scope, name))

    def check_referenced_win_ids(node, rel, line, decl_name, scope):
        if not isinstance(node, dict):
            return
        for key in ("decl", "ownedTagDecl"):
            ref = node.get(key)
            if isinstance(ref, dict) and ref.get("id") in win_decl_ids:
                raise HeaderCheckError(
                    f"{rel}:{line}: declaration {decl_name!r} uses Windows-header type {ref.get('name', '?')!r}"
                )
        # Also validate type arguments embedded in declaration expressions such as 'sizeof(void *)' or casts.
        nkind = node.get("kind", "")
        if nkind == "UnaryExprOrTypeTraitExpr" and isinstance(node.get("argType"), dict):
            check_type_info(node["argType"], rel, line, decl_name, scope)
        elif nkind in (
            "CStyleCastExpr", "CXXStaticCastExpr", "CXXReinterpretCastExpr",
            "CXXFunctionalCastExpr", "CXXConstCastExpr",
        ) and isinstance(node.get("type"), dict):
            check_type_info(node["type"], rel, line, decl_name, scope)
        for child in _child_nodes(node):
            if child.get("kind") not in _DECL_KINDS:
                check_referenced_win_ids(child, rel, line, decl_name, scope)

    def check_type_info(tinfo, rel, line, decl_name, scope):
        raw_qt = tinfo.get("qualType", "")
        desug_qt = tinfo.get("desugaredQualType", "")
        exp_qt = _expand_type_aliases(raw_qt, typedef_map, scope, ns_aliases=ns_aliases)
        exp_desug = _expand_type_aliases(desug_qt, typedef_map, scope, ns_aliases=ns_aliases) if desug_qt else ""

        for ts in (raw_qt, desug_qt, exp_qt, exp_desug):
            win_tok = _find_windows_type_token(ts, eff_win_names, win_namespaces, scope, local_nonwin_names)
            if win_tok:
                raise HeaderCheckError(
                    f"{rel}:{line}: declaration {decl_name!r} exposes Windows/COM type {win_tok!r} in {raw_qt!r}"
                )

        if _find_unmarked_void_ptr(raw_qt) or _find_unmarked_void_ptr(exp_qt) or (
            exp_desug and _find_unmarked_void_ptr(exp_desug)
        ):
            raise HeaderCheckError(
                f"{rel}:{line}: declaration {decl_name!r} exposes unmarked 'void *' in {raw_qt!r} "
                f"(mark with IM_MEMORY or IM_CONTEXT)"
            )

    # Build complete 1:1 inventory of every non-implicit *Decl AST node in target_rel.
    # Include enclosing function name for ParmVarDecl and a per-pass occurrence ordinal whenever
    # multiple distinct AST nodes share identical (kind, qual_name, line, col, qt) (e.g. macro expansions),
    # so emission never drops a declaration. Each language pass keeps its own inventory (see check_one_header).
    _TYPED_LABEL_KINDS = _FUNC_DECL_KINDS | {"ParmVarDecl", "VarDecl", "FieldDecl", "TypedefDecl", "TypeAliasDecl"}
    decl_names = []
    label_counts = {}
    for kind, name, line, col, node, scope in all_ast_decls:
        pub_parts = []
        for s in scope:
            if s.startswith("<fn:"):
                fn_name = s[4:].rsplit(":", 1)[0]
                if kind == "ParmVarDecl" and fn_name:
                    pub_parts.append(fn_name)
            elif not s.startswith("<"):
                pub_parts.append(s)
        type_info = node.get("type") or {}
        qt = type_info.get("qualType", "")
        disp = name or "<unnamed>"
        qual_name = "::".join((*pub_parts, disp)) if pub_parts else disp
        loc_tag = f"{line}:{col}"
        base_label = (
            f"{kind}:{qual_name}@{loc_tag}:{qt}"
            if kind in _TYPED_LABEL_KINDS and qt
            else f"{kind}:{qual_name}@{loc_tag}"
        )
        occ = label_counts.get(base_label, 0) + 1
        label_counts[base_label] = occ
        label = base_label if occ == 1 else f"{base_label}#{occ}"
        decl_names.append(label)

    for kind, name, line, node, rel, scope, ns_scope in target_decls:
        pub_scope = tuple(s for s in scope if not s.startswith("<"))
        if kind == "NamespaceDecl":
            continue
        if kind == "StaticAssertDecl":
            check_referenced_win_ids(node, rel, line, "static_assert", scope)
            continue
        is_sdk_scoped_def = (
            (bool(ns_scope) and ns_scope[0] not in win_namespaces)
            or (
                bool(pub_scope)
                and pub_scope[0] not in win_namespaces
                and (kind in ("CXXRecordDecl", "TypedefDecl", "TypeAliasDecl") or bool(node.get("completeDefinition")))
            )
        )
        in_win_or_global_ns = not is_sdk_scoped_def
        if kind in ("RecordDecl", "CXXRecordDecl", "EnumDecl"):
            if node.get("isImplicit"):
                continue
            if in_win_or_global_ns and name in eff_win_names:
                raise HeaderCheckError(
                    f"{rel}:{line}: exported header must not declare Windows/COM type {name!r}"
                )
            if kind == "CXXRecordDecl":
                for base in node.get("bases", ()):
                    if isinstance(base, dict) and isinstance(base.get("type"), dict):
                        check_type_info(base["type"], rel, line, name or "base", scope)
            continue
        if kind in ("TypedefDecl", "TypeAliasDecl") and in_win_or_global_ns and name in eff_win_names:
            raise HeaderCheckError(
                f"{rel}:{line}: exported header must not declare Windows/COM type {name!r}"
            )
        if kind == "TemplateTypeParmDecl":
            default_arg = node.get("defaultArg")
            if isinstance(default_arg, dict) and isinstance(default_arg.get("type"), dict):
                check_type_info(default_arg["type"], rel, line, name or "template parameter", scope)
            continue

        tinfo = node.get("type") or {}
        check_type_info(tinfo, rel, line, name, scope)
        check_referenced_win_ids(node, rel, line, name, scope)

    # Collect all typedef/using aliases whose Clang-expanded type is 'void' and all declared namespace/record scope names,
    # plus exact (rel, begin_line, end_line, scope) ranges so multi-line sizeof/alignof/[...] operands resolve in scope.
    void_aliases = {"void"}
    scope_names = set()
    for alias_key in ns_aliases:
        for seg in alias_key:
            scope_names.add(seg)
    for key, (qt, tscope) in typedef_map.items():
        if any(seg.startswith("<") for seg in key):
            continue
        for seg in key[:-1]:
            scope_names.add(seg)
        exp = _expand_type_aliases(qt, typedef_map, tscope, ns_aliases=ns_aliases)
        toks = [t for t in _TYPE_TOK_RE.findall(exp) if t not in _QUAL_WORDS]
        if toks == ["void"]:
            qname = "::".join(key)
            void_aliases.add(qname)
            void_aliases.add("::" + qname)
            for alias_key, target_scope in ns_aliases.items():
                if key[:len(target_scope)] == target_scope and len(key) > len(target_scope):
                    aq = "::".join(alias_key + key[len(target_scope):])
                    void_aliases.add(aq)
                    void_aliases.add("::" + aq)

    scope_ctx = (typedef_map, typedef_positions, ns_aliases, scope_ranges)
    return len(decl_names), decl_names, void_aliases, scope_names, scope_ctx


def _extract_clang_error_loc(stderr, root, fallback_rel):
    """Extract the first compiler error's relative file, line number, and message."""
    root = Path(root).resolve()
    root_norm = _norm_path(root)
    for ln in stderr.splitlines():
        if "error:" in ln:
            m = re.match(r"^(.*?):(\d+):\d+:\s*error:\s*(.+)$", ln.strip())
            if m:
                raw_path, line_s, msg = m.group(1), m.group(2), m.group(3).strip()
                err_rel = fallback_rel
                if raw_path and not raw_path.startswith("<"):
                    norm_p = _norm_path(raw_path)
                    if norm_p == root_norm or norm_p.startswith(root_norm + os.sep):
                        try:
                            err_rel = Path(raw_path).resolve().relative_to(root).as_posix()
                        except ValueError:
                            err_rel = fallback_rel
                return err_rel, int(line_s), msg
            return fallback_rel, 1, ln.strip()
    first = (stderr.strip().splitlines() or ["clang failed"])[0]
    return fallback_rel, 1, first


def _run_clang_ast(compiler, lang, std_flag, extra_flags, header_path, inc_dirs, root, rel):
    """Compile an include-wrapper TU for header_path and return the parsed Clang JSON AST."""
    wrapper = f'#include "{Path(header_path).resolve().as_posix()}"\n'
    cmd = [
        str(compiler),
        std_flag,
        *extra_flags,
        *_SHIPPING_DEFINES,
        "-DIM_MEMORY=__attribute__((noderef))",
        "-DIM_CONTEXT=__attribute__((noderef))",
        "-Wno-noderef",
        "-Wno-incompatible-library-redeclaration",
        "-Wno-unused-function",
        "-Xclang", "-ast-dump=json",
        "-fsyntax-only",
        "-x", lang,
        *(f"-I{d}" for d in inc_dirs),
        "-",
    ]
    res = subprocess.run(cmd, input=wrapper, text=True, encoding="utf-8", errors="replace", capture_output=True)
    if res.returncode != 0:
        err_rel, err_line, msg = _extract_clang_error_loc(res.stderr, root, rel)
        raise HeaderCheckError(f"{err_rel}:{err_line}: failed {lang} header parse: {msg}")
    try:
        return json.loads(res.stdout)
    except json.JSONDecodeError as err:
        raise HeaderCheckError(f"{rel}:1: invalid Clang JSON AST output: {err}") from err


_LINE_MARKER_RE = re.compile(r'^#\s+(\d+)\s+"([^"]+)"')
_DD_DEFINE_RE = re.compile(r"^#define\s+([A-Za-z_][A-Za-z0-9_]*)(?:\(([^)]*)\))?(?:\s+(.*))?$")
_DD_UNDEF_RE = re.compile(r"^#undef\s+([A-Za-z_][A-Za-z0-9_]*)\s*$")


def _collect_active_macros_via_clang_dd(compiler, lang, std_flag, extra_flags, hp, inc_dirs, root, root_norm):
    """Run Clang -E -dD to collect ONLY active #define macros in non-exempt repo headers with exact file:line & arity."""
    wrapper = f'#include "{hp.resolve().as_posix()}"\n'
    cmd = [
        str(compiler),
        std_flag,
        *extra_flags,
        *_SHIPPING_DEFINES,
        "-E", "-dD",
        "-x", lang,
        *(f"-I{d}" for d in inc_dirs),
        "-",
    ]
    res = subprocess.run(cmd, input=wrapper, text=True, encoding="utf-8", errors="replace", capture_output=True)
    if res.returncode != 0:
        err_rel, err_line, msg = _extract_clang_error_loc(res.stderr, root, hp.relative_to(root).as_posix())
        raise HeaderCheckError(f"{err_rel}:{err_line}: failed {lang} macro discovery (rc={res.returncode}): {msg}")
    macros = {}
    cur_rel = None
    cur_line = 0
    for raw_ln in res.stdout.splitlines():
        lm = _LINE_MARKER_RE.match(raw_ln)
        if lm:
            cur_line = int(lm.group(1))
            fstr = lm.group(2)
            if fstr.startswith("<"):
                cur_rel = None
            else:
                cur_rel = _rel_if_in_repo(fstr, _norm_path(fstr), root, root_norm)
            continue
        um = _DD_UNDEF_RE.match(raw_ln)
        if um:
            macros.pop(um.group(1), None)
            cur_line += 1
            continue
        dm = _DD_DEFINE_RE.match(raw_ln)
        if dm and cur_rel is not None:
            name, params, body = dm.group(1), dm.group(2), (dm.group(3) or "").strip()
            if name not in ("IM_MEMORY", "IM_CONTEXT"):
                if not body:
                    macros.pop(name, None)
                else:
                    if params is None:
                        pcount = None
                    else:
                        plist = [p.strip() for p in params.split(",") if p.strip()]
                        pcount = len(plist)
                    macros[name] = (cur_rel, cur_line, pcount, body)
        cur_line += 1
    return macros


def _scope_for_pos(hrel, pos, scope_ranges):
    """Return the deepest enclosing (namespace/record) scope tuple covering (hrel, (line, col))."""
    best = ()
    for srel, b_pos, e_pos, sc in scope_ranges:
        if srel == hrel and b_pos <= pos <= e_pos and len(sc) >= len(best):
            best = sc
    return best


def _aliases_for_pos(base_void_aliases, hrel, pos, scope, typedef_map, typedef_positions, ns_aliases):
    """Resolve active unqualified void aliases at (hrel, pos) in 'scope', ignoring aliases declared later in the same file."""
    if not scope:
        return base_void_aliases
    # Filter typedef_map to declarations visible at (hrel, pos) (not declared after pos in the same file).
    visible_td = {}
    for k, v in typedef_map.items():
        drel, dpos = typedef_positions.get(k, (None, (0, 0)))
        if drel == hrel and dpos > pos:
            continue
        visible_td[k] = v
    eff = set(base_void_aliases)
    for key in visible_td:
        if any(seg.startswith("<") for seg in key):
            continue
        leaf = key[-1]
        hit = _lookup_scoped_alias(leaf, scope, visible_td, ns_aliases)
        if hit is not None:
            exp = _expand_type_aliases(hit[0], visible_td, hit[1], ns_aliases=ns_aliases)
            toks = [t for t in _TYPE_TOK_RE.findall(exp) if t not in _QUAL_WORDS]
            if toks == ["void"]:
                eff.add(leaf)
            else:
                eff.discard(leaf)
    return eff


def _check_macro_expr_subtokens(hrel, toks, void_aliases, scope_names):
    """Check type operands inside sizeof(...)/alignof(...)/[...] that Clang folds away from FieldDecl ASTs."""
    n = len(toks)
    i = 0
    while i < n:
        _, tok = toks[i]
        if tok in ("sizeof", "alignof", "_Alignof") and i + 1 < n and toks[i + 1][1] == "(":
            depth = 1
            j = i + 2
            while j < n and depth > 0:
                if toks[j][1] == "(":
                    depth += 1
                elif toks[j][1] == ")":
                    depth -= 1
                j += 1
            sub = toks[i + 2 : j - 1]
            try:
                check_parts._check_untyped_void_tokens(hrel, sub, void_aliases, scope_names)
            except check_parts.PartsError as err:
                raise HeaderCheckError(str(err)) from err
            i = j
            continue
        if tok == "[":
            depth = 1
            j = i + 1
            while j < n and depth > 0:
                if toks[j][1] == "[":
                    depth += 1
                elif toks[j][1] == "]":
                    depth -= 1
                j += 1
            sub = toks[i + 1 : j - 1]
            try:
                check_parts._check_untyped_void_tokens(hrel, sub, void_aliases, scope_names)
            except check_parts.PartsError as err:
                raise HeaderCheckError(str(err)) from err
            i = j
            continue
        i += 1


def _probe_macro_in_clang_ast(compiler, lang, std_flag, extra_flags, hp, inc_dirs, root, root_norm, mingw_dirs, win_names, inv, hrel, lineno):
    """Try parsing a macro invocation as a C/C++ declaration or type in Clang's own AST; return True if Clang parsed it."""
    inc_line = f'#include "{hp.resolve().as_posix()}"\n'
    probes = (
        f"struct __im_mprobe {{ {inv}; }};\n",
        f"{inv} __im_mvar = 0;\n",
        f"{inv} __im_mvar;\n",
        f"{inv};\n",
    )
    base_cmd = [
        str(compiler),
        std_flag,
        *extra_flags,
        *_SHIPPING_DEFINES,
        "-DIM_MEMORY=__attribute__((noderef))",
        "-DIM_CONTEXT=__attribute__((noderef))",
        "-Wno-noderef",
        "-Wno-incompatible-library-redeclaration",
        "-Wno-unused-function",
        "-Xclang", "-ast-dump=json",
        "-fsyntax-only",
        "-x", lang,
        *(f"-I{d}" for d in inc_dirs),
        "-",
    ]
    for probe in probes:
        res = subprocess.run(base_cmd, input=inc_line + probe, text=True, encoding="utf-8", errors="replace", capture_output=True)
        if res.returncode != 0:
            continue
        try:
            ast = json.loads(res.stdout)
        except json.JSONDecodeError:
            continue
        _check_ast_for_header(
            ast,
            _norm_path(hp),
            hp.relative_to(root).as_posix(),
            root,
            root_norm,
            mingw_dirs,
            win_names,
            check_stdin_probes=(hrel, lineno),
        )
        return True
    return False


def _check_macros_via_clang_pp(compiler, lang, std_flag, extra_flags, hp, inc_dirs, root, root_norm, mingw_dirs, void_aliases, scope_names, win_names):
    """Expand every active macro via Clang -E -dD + -E -P and judge declaration/type macros in Clang's own AST."""
    macros = _collect_active_macros_via_clang_dd(compiler, lang, std_flag, extra_flags, hp, inc_dirs, root, root_norm)
    if not macros:
        return
    ordered = list(macros.items())
    invs = []
    lines = [
        f'#include "{hp.resolve().as_posix()}"',
        "#undef IM_MEMORY",
        "#define IM_MEMORY __IM_MEMORY_TAG__",
        "#undef IM_CONTEXT",
        "#define IM_CONTEXT __IM_CONTEXT_TAG__",
    ]
    for idx, (name, (_, _, pcount, _)) in enumerate(ordered):
        if pcount is None:
            inv = name
        else:
            args = ", ".join(f"__im_arg{i}__" for i in range(pcount))
            inv = f"{name}({args})"
        invs.append(inv)
        lines.append(f"#ifdef {name}")
        lines.append(f"__IM_MSTART__ {idx}")
        lines.append(inv)
        lines.append("__IM_MEND__")
        lines.append("#endif")
    wrapper = "\n".join(lines) + "\n"
    cmd = [
        str(compiler),
        std_flag,
        *extra_flags,
        *_SHIPPING_DEFINES,
        "-E", "-P",
        "-x", lang,
        *(f"-I{d}" for d in inc_dirs),
        "-",
    ]
    res = subprocess.run(cmd, input=wrapper, text=True, encoding="utf-8", errors="replace", capture_output=True)
    # Always inspect emitted expansions even if an unrelated macro (e.g. token-pasting x ## .0) had a pp error.
    expanded_by_idx = {}
    pat = re.compile(r"__IM_MSTART__\s+(\d+)\s*(.*?)\s*__IM_MEND__", re.DOTALL)
    for m in pat.finditer(res.stdout):
        expanded_by_idx[int(m.group(1))] = m.group(2).strip()
    for idx, (_, (hrel, lineno, _, raw_body)) in enumerate(ordered):
        text = expanded_by_idx.get(idx) or raw_body
        if not text:
            continue
        toks = check_parts._tokenize_c_text(lineno, text)
        has_star = any(t == "*" for _, t in toks)
        has_win = any(t.rsplit("::", 1)[-1] in win_names for _, t in toks)
        if not (has_star or has_win):
            continue
        # Primary path: let Clang's own parser & semantic analyzer judge declaration- or type-shaped macros.
        if _probe_macro_in_clang_ast(
            compiler, lang, std_flag, extra_flags, hp, inc_dirs, root, root_norm, mingw_dirs, win_names, invs[idx], hrel, lineno
        ):
            # Also check type operands inside sizeof(...)/alignof(...)/[...] that Clang constant-folds in FieldDecl.
            _check_macro_expr_subtokens(hrel, toks, void_aliases, scope_names)
            continue
        # Fallback for non-declaration expression fragments (e.g. casts).
        try:
            check_parts._check_untyped_void_tokens(hrel, toks, void_aliases, scope_names)
        except check_parts.PartsError as err:
            raise HeaderCheckError(str(err)) from err
        for tline, tok in toks:
            leaf = tok.rsplit("::", 1)[-1]
            if leaf in win_names:
                raise HeaderCheckError(f"{hrel}:{tline}: macro exposes Windows/COM type {leaf!r}")


def _tokenize_with_cols(lineno, text):
    """Tokenize a source line into ([(lineno, tok), ...], [utf8_byte_col, ...]) with 1-based UTF-8 byte columns."""
    toks = []
    cols = []
    last_idx = 0
    byte_col = 1
    for m in check_parts._C_TOKEN_RE.finditer(text):
        start = m.start()
        byte_col += len(text[last_idx:start].encode("utf-8"))
        last_idx = start
        tok = m.group(0)
        if tok[0] in ('"', "'"):
            continue
        toks.append((lineno, tok))
        cols.append(byte_col)
    return toks, cols


def _collect_clean_pp_scope_ctx(compiler, lang, std_flag, extra_flags, clean_pp):
    """Run Clang JSON AST directly on clean_pp so scope_ranges and typedef_positions share exact (pp_line, pp_col) coordinates."""
    cmd = [
        str(compiler),
        std_flag,
        *extra_flags,
        "-D__IM_MEMORY_TAG__=",
        "-D__IM_CONTEXT_TAG__=",
        "-Wno-incompatible-library-redeclaration",
        "-Wno-unused-function",
        "-Xclang", "-ast-dump=json",
        "-fsyntax-only",
        "-x", lang,
        "-",
    ]
    res = subprocess.run(cmd, input=clean_pp, text=True, encoding="utf-8", errors="replace", capture_output=True)
    if res.returncode != 0:
        raise HeaderCheckError(f"<preprocessed>:1: failed {lang} scope-context AST parse (rc={res.returncode})")
    ast_root = json.loads(res.stdout)
    loc_state = {"file": None, "line": 0, "col": 0}
    typedef_map = {}
    typedef_positions = {}
    ns_id_to_scope = {}
    raw_ns_aliases = {}
    record_bases = {}
    using_directives = {}
    using_shadows = {}
    td_id_to_qt = {}
    scope_ranges = []

    def walk(node, scope=()):
        if not isinstance(node, dict):
            return
        raw_file, line, col, begin_pos, end_pos = _resolve_node_loc(node, loc_state)
        kind = node.get("kind", "")
        nid = node.get("id")
        name = node.get("name") or ""
        if kind in ("NamespaceDecl", "NamespaceAliasDecl") and nid and name:
            ns_id_to_scope[nid] = scope + (name,)
        if kind == "NamespaceAliasDecl" and name:
            aliased = node.get("aliasedNamespace")
            if isinstance(aliased, dict) and aliased.get("id"):
                raw_ns_aliases[scope + (name,)] = aliased["id"]
        if kind == "UsingDirectiveDecl":
            nom = node.get("nominatedNamespace")
            if isinstance(nom, dict) and nom.get("id"):
                using_directives.setdefault(scope, []).append(((line, col), nom["id"]))
        if kind == "UsingShadowDecl":
            tgt = node.get("target")
            if isinstance(tgt, dict) and tgt.get("id") and tgt.get("name"):
                # Map 'using A::Element;' at the using-declaration's own (line, col); advance loc_state over
                # target children without recording the target's earlier line in this importing scope.
                using_shadows.setdefault(scope + (tgt["name"],), []).append(((line, col), tgt["id"]))
            def _drain_locs(n):
                if isinstance(n, dict):
                    _resolve_node_loc(n, loc_state)
                    for c in _child_nodes(n):
                        _drain_locs(c)
            for ch in _child_nodes(node):
                _drain_locs(ch)
            return
        if kind in ("TypedefDecl", "TypeAliasDecl"):
            tinfo = node.get("type") or {}
            # Use Clang's point-of-declaration desugaredQualType so later shadowing in the same scope never alters it.
            qt = tinfo.get("desugaredQualType") or tinfo.get("qualType", "")
            if name and qt and name not in _BUILTIN_WORDS:
                tkey = scope + (name,)
                typedef_map.setdefault(tkey, []).append(((line, col), qt, scope))
                typedef_positions[tkey] = ("<pp>", (line, col))
                if nid:
                    td_id_to_qt[nid] = (qt, scope)
        if kind in ("NamespaceDecl", "RecordDecl", "CXXRecordDecl") and name:
            child_scope = scope + (name,)
            if kind == "CXXRecordDecl":
                for base in node.get("bases", ()):
                    if isinstance(base, dict) and isinstance(base.get("type"), dict):
                        bqt = base["type"].get("desugaredQualType") or base["type"].get("qualType", "")
                        bparts = tuple(p for p in re.sub(r"\b(?:struct|class|const|volatile)\b", "", bqt).strip().split("::") if p)
                        if bparts:
                            record_bases.setdefault(child_scope, []).append((bparts, scope))
            if raw_file == "<stdin>" and begin_pos[0] and end_pos[0] and end_pos >= begin_pos:
                scope_ranges.append(("<pp>", begin_pos, end_pos, child_scope))
        elif kind in _FUNC_DECL_KINDS or kind == "CompoundStmt":
            child_scope = scope + (f"<{kind}:{nid or line}>",)
            if raw_file == "<stdin>" and begin_pos[0] and end_pos[0] and end_pos >= begin_pos:
                scope_ranges.append(("<pp>", begin_pos, end_pos, child_scope))
        else:
            child_scope = scope
        for ch in _child_nodes(node):
            walk(ch, child_scope)

    walk(ast_root)
    for tkey, items in using_shadows.items():
        for dpos, tid in items:
            if tid in td_id_to_qt:
                qt, tscope = td_id_to_qt[tid]
                typedef_map.setdefault(tkey, []).append((dpos, qt, tscope))
    ns_aliases = {k: ns_id_to_scope[tid] for k, tid in raw_ns_aliases.items() if tid in ns_id_to_scope}
    resolved_using = {
        sc: [(dpos, ns_id_to_scope[tid]) for dpos, tid in items if tid in ns_id_to_scope]
        for sc, items in using_directives.items()
    }
    return typedef_map, ns_aliases, scope_ranges, record_bases, resolved_using


def _lookup_with_inheritance(leaf, scope, pos, visible_td, ns_aliases, record_bases, using_directives):
    """Look up an unqualified alias in 'scope', walking enclosing scopes, base classes, and transitive using-directives."""
    def search_bases(rec_scope, visited):
        if rec_scope in visited:
            return None
        visited.add(rec_scope)
        val = visible_td.get(rec_scope + (leaf,))
        if val is not None:
            return val
        for bparts, bctx in record_bases.get(rec_scope, ()):
            resolved = _resolve_ns_prefix(bparts, bctx, ns_aliases)
            for j in range(len(bctx), -1, -1):
                cand = bctx[:j] + resolved
                hit = search_bases(cand, visited)
                if hit is not None:
                    return hit
            hit = search_bases(resolved, visited)
            if hit is not None:
                return hit
        return None

    def search_using(ns_scope, visited):
        if ns_scope in visited:
            return None
        visited.add(ns_scope)
        val = visible_td.get(ns_scope + (leaf,))
        if val is not None:
            return val
        for dpos, target_ns in using_directives.get(ns_scope, ()):
            if dpos <= pos:
                hit = search_using(target_ns, visited)
                if hit is not None:
                    return hit
        return None

    for i in range(len(scope), -1, -1):
        cur = scope[:i]
        val = visible_td.get(cur + (leaf,))
        if val is not None:
            return val
        if cur in record_bases:
            hit = search_bases(cur, set())
            if hit is not None:
                return hit
        for dpos, target_ns in using_directives.get(cur, ()):
            if dpos <= pos:
                hit = search_using(target_ns, set())
                if hit is not None:
                    return hit
    return None


def _aliases_for_pp_pos(base_void_aliases, pos, scope, pp_typedef_map, ns_aliases, record_bases=None, using_directives=None):
    """Resolve active unqualified void aliases at linear TU position 'pos' in 'scope' (exact TU ordering)."""
    record_bases = record_bases or {}
    using_directives = using_directives or {}
    # Build visible typedef map using only definitions with dpos <= pos in the single linear preprocessed TU.
    visible_td = {}
    for k, defs in pp_typedef_map.items():
        latest = None
        for dpos, qt, tscope in defs:
            if dpos <= pos:
                latest = (qt, tscope)
        if latest is not None:
            visible_td[k] = latest
    eff = set(base_void_aliases)
    # Re-evaluate every visible leaf name in 'scope' (including inherited bases, using-directives, and function/block scopes).
    seen_leaves = {k[-1] for k in visible_td}
    for leaf in seen_leaves:
        hit = _lookup_with_inheritance(leaf, scope, pos, visible_td, ns_aliases, record_bases, using_directives)
        if hit is not None:
            exp = _expand_type_aliases(hit[0], visible_td, hit[1], ns_aliases=ns_aliases)
            toks = [t for t in _TYPE_TOK_RE.findall(exp) if t not in _QUAL_WORDS]
            if toks == ["void"]:
                eff.add(leaf)
            else:
                eff.discard(leaf)
    return eff


def _collect_cxx_sizeof_alignof_edits(clean_lines, pp_line_to_orig):
    """Find repo-line unmarked sizeof/alignof(<operand-with-*>) spans for Clang C++23 template resolution."""
    full = "\n".join(clean_lines) + "\n"
    line_starts = [0]
    for ln in clean_lines:
        line_starts.append(line_starts[-1] + len(ln) + 1)

    import bisect

    def pos_to_ppline_col(char_idx):
        ln = bisect.bisect_right(line_starts, char_idx)
        line_start = line_starts[ln - 1]
        col = len(full[line_start:char_idx].encode("utf-8")) + 1
        return (ln, col)

    kw_re = re.compile(r"\b(sizeof|alignof)\s*\(")
    edits = []
    probe_id = 1
    pos = 0
    while True:
        m = kw_re.search(full, pos)
        if not m:
            break
        pp_ln, start_col = pos_to_ppline_col(m.start())
        if pp_ln not in pp_line_to_orig:
            pos = m.end()
            continue
        depth = 1
        i = m.end()
        n = len(full)
        in_str = None
        while i < n and depth > 0:
            ch = full[i]
            if in_str:
                if ch == "\\" and i + 1 < n:
                    i += 2
                    continue
                if ch == in_str:
                    in_str = None
            else:
                if ch in ('"', "'"):
                    in_str = ch
                elif ch == "(":
                    depth += 1
                elif ch == ")":
                    depth -= 1
            i += 1
        if depth != 0:
            pos = m.end()
            continue
        operand = full[m.end() : i - 1]
        stripped = operand.lstrip()
        # A C++ type-id never begins with unary '*' (e.g. sizeof(*p)); skip marked operands.
        if (
            "*" in operand
            and not stripped.startswith("*")
            and "__IM_MEMORY_TAG__" not in operand
            and "__IM_CONTEXT_TAG__" not in operand
        ):
            fn = "::__im_sz" if m.group(1) == "sizeof" else "::__im_al"
            op_ppline, _ = pos_to_ppline_col(m.end() + (len(operand) - len(stripped)))
            orig_loc = pp_line_to_orig.get(op_ppline, pp_line_to_orig[pp_ln])
            end_pos = pos_to_ppline_col(i - 1)
            # Only exempt a Clang-verified operand from fallback scanning when it is a pure pointer/alias type-id
            # (identifiers, '::', '*', '&', whitespace only: no '(', '[', '<', casts, array bounds, or expressions).
            is_simple_type_id = bool(re.fullmatch(r"[\sA-Za-z0-9_:*&]+", operand))
            edits.append((probe_id, m.start(), i, f"{fn}<{operand}, {probe_id}>()", orig_loc, (pp_ln, start_col), end_pos, not is_simple_type_id))
            probe_id += 1
        pos = i
    return full, edits


def _build_cxx_probe_source(full, edits):
    parts = [
        "template<class _ImT, unsigned long long _ImId> consteval unsigned long long __im_sz() { return sizeof(_ImT); }\n",
        "template<class _ImT, unsigned long long _ImId> consteval unsigned long long __im_al() { return alignof(_ImT); }\n",
    ]
    last = 0
    for _, s, e, rep, _, _, _, _ in edits:
        parts.append(full[last:s])
        parts.append(rep)
        last = e
    parts.append(full[last:])
    return "".join(parts)


def _validate_cxx_template_ast(ast_root, probe_meta, win_names):
    """Validate every __im_sz / __im_al specialization in Clang's AST and return verified probe IDs."""
    verified_ids = set()
    for node in ast_root.get("inner", ()):
        if node.get("kind") != "FunctionTemplateDecl" or node.get("name") not in ("__im_sz", "__im_al"):
            continue
        for spec in node.get("inner", ()):
            if spec.get("kind") != "FunctionDecl":
                continue
            targs = [c for c in spec.get("inner", ()) if c.get("kind") == "TemplateArgument"]
            if len(targs) < 2 or not isinstance(targs[0].get("type"), dict):
                continue
            pid = targs[1].get("value")
            if pid not in probe_meta:
                continue
            orig_rel, orig_line = probe_meta[pid]
            raw_qt = targs[0]["type"].get("qualType", "")
            desug_qt = targs[0]["type"].get("desugaredQualType", "")
            for ts in (raw_qt, desug_qt):
                win_tok = _find_windows_type_token(ts, win_names)
                if win_tok:
                    raise HeaderCheckError(
                        f"{orig_rel}:{orig_line}: sizeof/alignof operand exposes Windows/COM type {win_tok!r} in {raw_qt!r}"
                    )
            if _find_unmarked_void_ptr(raw_qt) or (desug_qt and _find_unmarked_void_ptr(desug_qt)):
                raise HeaderCheckError(
                    f"{orig_rel}:{orig_line}: sizeof/alignof operand exposes unmarked 'void *' in {raw_qt!r} "
                    f"(mark with IM_MEMORY or IM_CONTEXT)"
                )
            verified_ids.add(pid)
    return verified_ids


def _check_cxx_sizeof_via_clang_template(compiler, std_flag, extra_flags, clean_lines, pp_line_to_orig, win_names):
    """Resolve C++23 sizeof/alignof(<type *>) operands via Clang template instantiation; return verified (begin_pos, end_pos) spans."""
    full, edits = _collect_cxx_sizeof_alignof_edits(clean_lines, pp_line_to_orig)
    if not edits:
        return []
    cmd = [
        str(compiler),
        std_flag,
        *extra_flags,
        "-D__IM_MEMORY_TAG__=",
        "-D__IM_CONTEXT_TAG__=",
        "-Wno-incompatible-library-redeclaration",
        "-Wno-unused-function",
        "-Xclang", "-ast-dump=json",
        "-fsyntax-only",
        "-x", "c++",
        "-",
    ]
    probe_meta = {pid: orig_loc for pid, _, _, _, orig_loc, _, _, _ in edits}
    verified_spans = []
    # Try all probes in one Clang call first; if an expression operand (e.g. sizeof(a * b)) rejects the batch,
    # isolate each probe individually so one expression operand never disables checking any other sizeof(T *).
    res = subprocess.run(cmd, input=_build_cxx_probe_source(full, edits), text=True, encoding="utf-8", errors="replace", capture_output=True)
    if res.returncode == 0:
        ok_ids = _validate_cxx_template_ast(json.loads(res.stdout), probe_meta, win_names)
        for pid, _, _, _, _, b_pos, e_pos, has_nested_expr in edits:
            if pid in ok_ids and not has_nested_expr:
                verified_spans.append((b_pos, e_pos))
        return verified_spans
    for item in edits:
        pid, _, _, _, orig_loc, b_pos, e_pos, has_nested_expr = item
        r_one = subprocess.run(cmd, input=_build_cxx_probe_source(full, [item]), text=True, encoding="utf-8", errors="replace", capture_output=True)
        if r_one.returncode != 0:
            continue
        ok_ids = _validate_cxx_template_ast(json.loads(r_one.stdout), {pid: orig_loc}, win_names)
        if pid in ok_ids and not has_nested_expr:
            verified_spans.append((b_pos, e_pos))
    return verified_spans


def _check_header_expr_subtokens(compiler, lang, std_flag, extra_flags, hp, inc_dirs, root, root_norm, void_aliases, scope_names, win_names=frozenset()):
    """Check Clang-folded type operands (sizeof/alignof/[...]) in one unified linear preprocessed TU coordinate space."""
    wrapper = f'#include "{hp.resolve().as_posix()}"\n'
    cmd = [
        str(compiler),
        std_flag,
        *extra_flags,
        *_SHIPPING_DEFINES,
        "-DIM_MEMORY=__IM_MEMORY_TAG__",
        "-DIM_CONTEXT=__IM_CONTEXT_TAG__",
        "-E",
        "-x", lang,
        *(f"-I{d}" for d in inc_dirs),
        "-",
    ]
    res = subprocess.run(cmd, input=wrapper, text=True, encoding="utf-8", errors="replace", capture_output=True)
    if res.returncode != 0:
        err_rel, err_line, msg = _extract_clang_error_loc(res.stderr, root, hp.relative_to(root).as_posix())
        raise HeaderCheckError(f"{err_rel}:{err_line}: failed {lang} header preprocess (rc={res.returncode}): {msg}")

    # Replace '# <line> "<file>"' markers with blank lines so clean_pp line numbers match Clang's AST on clean_pp 1:1.
    clean_lines = []
    pp_line_to_orig = {}
    repo_toks = []
    repo_cols = []
    cur_rel = None
    cur_orig_line = 0
    for pp_lineno, raw_ln in enumerate(res.stdout.splitlines(), 1):
        lm = _LINE_MARKER_RE.match(raw_ln)
        if lm:
            cur_orig_line = int(lm.group(1))
            fstr = lm.group(2)
            cur_rel = None if fstr.startswith("<") else _rel_if_in_repo(fstr, _norm_path(fstr), root, root_norm)
            clean_lines.append("")
            continue
        clean_lines.append(raw_ln)
        if cur_rel is not None:
            pp_line_to_orig[pp_lineno] = (cur_rel, cur_orig_line)
            if raw_ln.strip() and not raw_ln.lstrip().startswith("#"):
                ltoks, lcols = _tokenize_with_cols(pp_lineno, raw_ln)
                repo_toks.extend(ltoks)
                repo_cols.extend(lcols)
        cur_orig_line += 1

    # Fast path: skip AST scope-context build if no repo token contains '[' or sizeof/alignof with '*'.
    if not any(t == "*" for _, t in repo_toks):
        return
    if not any(t in ("[", "sizeof", "alignof", "_Alignof") for _, t in repo_toks):
        return

    # For C++23, first resolve every sizeof/alignof(<type *>) operand via Clang's own C++23 name lookup (handles
    # inherited aliases, using-directives, templates, shadowing, UTF-8, comments, and includes natively).
    clang_verified_spans = []
    if lang == "c++":
        clang_verified_spans = _check_cxx_sizeof_via_clang_template(
            compiler, std_flag, extra_flags, clean_lines, pp_line_to_orig, win_names
        )

    def _in_verified_span(tok_pos):
        return any(b_pos <= tok_pos <= e_pos for b_pos, e_pos in clang_verified_spans)

    clean_pp = "\n".join(clean_lines) + "\n"
    pp_typedef_map, pp_ns_aliases, pp_scope_ranges, pp_record_bases, pp_using_dirs = _collect_clean_pp_scope_ctx(
        compiler, lang, std_flag, extra_flags, clean_pp
    )

    n = len(repo_toks)
    i = 0
    while i < n:
        _, tok = repo_toks[i]
        sub_start = None
        sub_end = None
        if tok in ("sizeof", "alignof", "_Alignof") and i + 1 < n and repo_toks[i + 1][1] == "(":
            depth = 1
            j = i + 2
            while j < n and depth > 0:
                if repo_toks[j][1] == "(":
                    depth += 1
                elif repo_toks[j][1] == ")":
                    depth -= 1
                j += 1
            sub_start, sub_end = i + 2, j - 1
            i = j
        elif tok == "[":
            depth = 1
            j = i + 1
            while j < n and depth > 0:
                if repo_toks[j][1] == "[":
                    depth += 1
                elif repo_toks[j][1] == "]":
                    depth -= 1
                j += 1
            sub_start, sub_end = i + 1, j - 1
            i = j
        else:
            i += 1
            continue

        if sub_start is None or sub_start >= sub_end:
            continue
        # Exclude only tokens inside the exact (begin_pos..end_pos) spans Clang already verified; keep all other
        # tokens in the same bound (e.g. a sibling sizeof(static_cast<void *>(nullptr)) on the same line).
        rem_idxs = [k for k in range(sub_start, sub_end) if not _in_verified_span((repo_toks[k][0], repo_cols[k]))]
        sub = [repo_toks[k] for k in rem_idxs]
        if not any(t == "*" for _, t in sub):
            continue
        first_idx = rem_idxs[0]
        pp_ln = repo_toks[first_idx][0]
        pos = (pp_ln, repo_cols[first_idx])
        sc = _scope_for_pos("<pp>", pos, pp_scope_ranges)
        eff_aliases = _aliases_for_pp_pos(
            void_aliases, pos, sc, pp_typedef_map, pp_ns_aliases, pp_record_bases, pp_using_dirs
        )
        orig_rel, orig_line = pp_line_to_orig.get(pp_ln, (hp.relative_to(root).as_posix(), 1))
        orig_sub = [(pp_line_to_orig.get(ln, (orig_rel, orig_line))[1], t) for ln, t in sub]
        try:
            check_parts._check_untyped_void_tokens(orig_rel, orig_sub, eff_aliases, scope_names)
        except check_parts.PartsError as err:
            raise HeaderCheckError(str(err)) from err


def check_one_header(header_path, root, inc_dirs=None, *, check_cxx=True, return_decls=False):
    """Check a single exported header in GNU23 freestanding (for .h) and C++23, returning declaration count."""
    root = Path(root).resolve()
    root_norm = _norm_path(root)
    hp = Path(header_path).resolve()
    rel = hp.relative_to(root).as_posix()
    target_norm = _norm_path(hp)
    inc_dirs = list(inc_dirs) if inc_dirs is not None else [d for d in (root / "include", hp.parent) if d.is_dir()]

    win_names = _mingw_windows_type_names()

    # 1. Static include-edge check using Clang's exact include search rules (including #include_next).
    _check_header_includes(hp, root, inc_dirs)

    cc, cxx = _pinned_compilers()
    mingw_dirs = _mingw_include_dirs()
    all_decl_names = []
    c_void_aliases = {"void"}
    c_scope_names = set()
    c_scope_ctx = ({}, {}, {}, ())
    cxx_void_aliases = {"void"}
    cxx_scope_names = set()
    cxx_scope_ctx = ({}, {}, {}, ())

    # 2. GNU23 freestanding AST check (matching shipping C_STANDARD 23 + C_EXTENSIONS ON + NDEBUG) for .h/.inc/.inl headers.
    #    For .inc/.inl, a C-only parse error falls back to the C++23 pass so valid C++ inline templates are accepted,
    #    while any C-valid .inc/.inl still receives full C AST, macro, and expression checks.
    #    The declaration inventory is each frontend's own list, tagged with its language ("[c]", "[c++]"), and is
    #    never merged across languages: a C and a C++ declaration are not judged "the same", so no distinct
    #    declaration can be dropped by a cross-language identity rule.
    suf = hp.suffix.lower()
    is_c_header = suf == ".h"
    is_dual_inc = suf in (".inc", ".inl")
    c_parsed = False
    if is_c_header or is_dual_inc:
        try:
            ast_c = _run_clang_ast(cc, "c", "-std=gnu23", ["-ffreestanding"], hp, inc_dirs, root, rel)
            c_parsed = True
        except HeaderCheckError as err:
            if not (is_dual_inc and "failed c header parse:" in str(err)):
                raise
        if c_parsed:
            _cnt, names, c_void_aliases, c_scope_names, c_scope_ctx = _check_ast_for_header(ast_c, target_norm, rel, root, root_norm, mingw_dirs, win_names)
            all_decl_names.extend(f"{dn} [c]" for dn in names)

    # 3. C++23 AST check for shared .h, .hpp, .hh, .hxx, .inl, .inc, and extensionless headers.
    if check_cxx or not is_c_header:
        ast_cxx = _run_clang_ast(cxx, "c++", "-std=c++23", [], hp, inc_dirs, root, rel)
        _cnt, names, cxx_void_aliases, cxx_scope_names, cxx_scope_ctx = _check_ast_for_header(ast_cxx, target_norm, rel, root, root_norm, mingw_dirs, win_names)
        all_decl_names.extend(f"{dn} [c++]" for dn in names)

    # 4. Active macro-expansion check + Clang-folded expression operand check (sizeof/alignof/[...]).
    if c_parsed:
        _check_macros_via_clang_pp(cc, "c", "-std=gnu23", ["-ffreestanding"], hp, inc_dirs, root, root_norm, mingw_dirs, c_void_aliases, c_scope_names, win_names)
        _check_header_expr_subtokens(cc, "c", "-std=gnu23", ["-ffreestanding"], hp, inc_dirs, root, root_norm, c_void_aliases, c_scope_names, win_names)
    if check_cxx or not is_c_header:
        _check_macros_via_clang_pp(cxx, "c++", "-std=c++23", [], hp, inc_dirs, root, root_norm, mingw_dirs, cxx_void_aliases, cxx_scope_names, win_names)
        _check_header_expr_subtokens(cxx, "c++", "-std=c++23", [], hp, inc_dirs, root, root_norm, cxx_void_aliases, cxx_scope_names, win_names)

    if return_decls:
        return len(all_decl_names), all_decl_names
    return len(all_decl_names)


def check_exported_headers(root, manifest_path=None, *, list_decls=False):
    """Check every exported header discovered from include/ and parts.json."""
    root = Path(root).resolve()
    try:
        items = check_parts.exported_headers(root, manifest_path)
    except check_parts.PartsError as err:
        raise HeaderCheckError(str(err)) from err
    if not items:
        raise HeaderCheckError(f"{root}: no exported headers discovered")
    summary = []
    for hp, inc_dirs, owner in items:
        rel = hp.relative_to(root).as_posix()
        decls, names = check_one_header(hp, root, inc_dirs, return_decls=True)
        summary.append((rel, owner, decls))
        if list_decls:
            listed = ", ".join(names) if names else "(none)"
            print(f"  {rel} ({owner}): {decls} declarations: {listed}")
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT, help="repository root (default: SDK root)")
    parser.add_argument("--manifest", type=Path, default=None, help="parts.json path (default: <root>/parts.json)")
    parser.add_argument("--list", action="store_true", help="print each checked header and declaration count")
    args = parser.parse_args()
    try:
        summary = check_exported_headers(args.root, args.manifest, list_decls=args.list)
    except HeaderCheckError as err:
        print(f"header_check: FAIL: {err}", file=sys.stderr)
        return 1
    print(f"header_check: {len(summary)} exported headers ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
