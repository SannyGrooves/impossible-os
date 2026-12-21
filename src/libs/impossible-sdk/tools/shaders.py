#!/usr/bin/env python3
"""Compile HLSL shaders into validated, deterministic C byte arrays in the GPU tier's format. Stdlib only."""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import bootstrap
import tiers as tiers_mod

COMPILER_RECEIPT = ".vkd3d-compiler-pin.json"
_RECIPE_VERSION = "1"
_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_C_KEYWORDS = frozenset({
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break",
    "case", "catch", "char", "char8_t", "char16_t", "char32_t", "class", "compl", "concept",
    "const", "consteval", "constexpr", "constinit", "const_cast", "continue", "co_await",
    "co_return", "co_yield", "decltype", "default", "delete", "do", "double", "dynamic_cast",
    "else", "enum", "explicit", "export", "extern", "false", "float", "for", "friend", "goto",
    "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "not", "not_eq",
    "nullptr", "operator", "or", "or_eq", "private", "protected", "public", "register",
    "reinterpret_cast", "requires", "restrict", "return", "short", "signed", "sizeof", "static",
    "static_assert", "static_cast", "struct", "switch", "template", "this", "thread_local",
    "throw", "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using",
    "virtual", "void", "volatile", "wchar_t", "while", "xor", "xor_eq", "_Bool", "_Complex",
    "_Imaginary", "_Static_assert", "_Alignas", "_Alignof", "_Atomic", "_Generic", "_Noreturn",
    "_Thread_local", "typeof", "typeof_unqual", "_BitInt", "_Decimal32", "_Decimal64", "_Decimal128",
    "__typeof", "__typeof__",
})

_PROG_TYPES = {
    0: "ps",
    1: "vs",
    2: "gs",
    3: "hs",
    4: "ds",
    5: "cs",
}

_VKD3D_SOURCES = (
    "libs/vkd3d-common/debug.c",
    "libs/vkd3d-common/error.c",
    "libs/vkd3d-common/memory.c",
    "libs/vkd3d-common/string.c",
    "libs/vkd3d-shader/checksum.c",
    "libs/vkd3d-shader/d3d_asm.c",
    "libs/vkd3d-shader/d3dbc.c",
    "libs/vkd3d-shader/dxbc.c",
    "libs/vkd3d-shader/dxil.c",
    "libs/vkd3d-shader/fx.c",
    "libs/vkd3d-shader/glsl.c",
    "libs/vkd3d-shader/hlsl.c",
    "libs/vkd3d-shader/hlsl_codegen.c",
    "libs/vkd3d-shader/hlsl_constant_ops.c",
    "libs/vkd3d-shader/ir.c",
    "libs/vkd3d-shader/msl.c",
    "libs/vkd3d-shader/tpf.c",
    "libs/vkd3d-shader/vkd3d_shader_main.c",
)

_SPIRV_STUB = (
    '#include "vkd3d_shader_private.h"\n'
    'int spirv_parse(const struct vkd3d_shader_compile_info *c, uint64_t f, '
    'struct vkd3d_shader_message_context *m, struct vsir_program *p) '
    '{ (void)c; (void)f; (void)m; (void)p; return VKD3D_ERROR_NOT_IMPLEMENTED; }\n'
    'int spirv_compile(struct vsir_program *p, uint64_t f, '
    'const struct vkd3d_shader_compile_info *c, struct vkd3d_shader_code *o, '
    'struct vkd3d_shader_message_context *m) '
    '{ (void)p; (void)f; (void)c; (void)o; (void)m; return VKD3D_ERROR_NOT_IMPLEMENTED; }\n'
    'int spirv_compile_arguments(struct vsir_program *p, uint64_t f, '
    'const struct vkd3d_shader_compile_info *c, struct vkd3d_shader_code *o, '
    'struct vkd3d_shader_message_context *m) '
    '{ (void)p; (void)f; (void)c; (void)o; (void)m; return VKD3D_ERROR_NOT_IMPLEMENTED; }\n'
)


class ShaderError(ValueError):
    """Raised when shader compilation, validation, or compiler verification fails."""


def _config_h_text(version, host_name):
    lines = [
        f'#define PACKAGE_VERSION "{version}"',
        "#define HAVE_BUILTIN_CLZ 1",
        "#define HAVE_BUILTIN_POPCOUNT 1",
        "#define HAVE_SYNC_ADD_AND_FETCH 1",
        "#define HAVE_SYNC_SUB_AND_FETCH 1",
        "#define HAVE_SYNC_BOOL_COMPARE_AND_SWAP 1",
        "#define HAVE_SYNC_VAL_COMPARE_AND_SWAP 1",
        "#define HAVE_ATOMIC_LOAD_N 1",
        "#define HAVE_ATOMIC_STORE_N 1",
        "#define HAVE_ATOMIC_EXCHANGE_N 1",
        "#define HAVE_ATOMIC_COMPARE_EXCHANGE_N 1",
        "#define HAVE_ATOMIC_ADD_FETCH 1",
        "#define HAVE_ATOMIC_SUB_FETCH 1",
    ]
    if host_name != "windows":
        lines.append("#define HAVE_PTHREAD_H 1")
    return "\n".join(lines) + "\n"


def _md5_transform(buf, block):
    a, b, c, d = buf
    x = struct.unpack("<16I", block)

    def rotl(v, s):
        v &= 0xFFFFFFFF
        return ((v << s) | (v >> (32 - s))) & 0xFFFFFFFF

    def step(f, w, xx, y, z, data, s):
        return (rotl((w + f(xx, y, z) + data) & 0xFFFFFFFF, s) + xx) & 0xFFFFFFFF

    f1 = lambda xx, y, z: (z ^ (xx & (y ^ z))) & 0xFFFFFFFF
    f2 = lambda xx, y, z: (y ^ (z & (xx ^ y))) & 0xFFFFFFFF
    f3 = lambda xx, y, z: (xx ^ y ^ z) & 0xFFFFFFFF
    f4 = lambda xx, y, z: (y ^ (xx | (~z & 0xFFFFFFFF))) & 0xFFFFFFFF

    a = step(f1, a, b, c, d, x[0] + 0xD76AA478, 7)
    d = step(f1, d, a, b, c, x[1] + 0xE8C7B756, 12)
    c = step(f1, c, d, a, b, x[2] + 0x242070DB, 17)
    b = step(f1, b, c, d, a, x[3] + 0xC1BDCEEE, 22)
    a = step(f1, a, b, c, d, x[4] + 0xF57C0FAF, 7)
    d = step(f1, d, a, b, c, x[5] + 0x4787C62A, 12)
    c = step(f1, c, d, a, b, x[6] + 0xA8304613, 17)
    b = step(f1, b, c, d, a, x[7] + 0xFD469501, 22)
    a = step(f1, a, b, c, d, x[8] + 0x698098D8, 7)
    d = step(f1, d, a, b, c, x[9] + 0x8B44F7AF, 12)
    c = step(f1, c, d, a, b, x[10] + 0xFFFF5BB1, 17)
    b = step(f1, b, c, d, a, x[11] + 0x895CD7BE, 22)
    a = step(f1, a, b, c, d, x[12] + 0x6B901122, 7)
    d = step(f1, d, a, b, c, x[13] + 0xFD987193, 12)
    c = step(f1, c, d, a, b, x[14] + 0xA679438E, 17)
    b = step(f1, b, c, d, a, x[15] + 0x49B40821, 22)

    a = step(f2, a, b, c, d, x[1] + 0xF61E2562, 5)
    d = step(f2, d, a, b, c, x[6] + 0xC040B340, 9)
    c = step(f2, c, d, a, b, x[11] + 0x265E5A51, 14)
    b = step(f2, b, c, d, a, x[0] + 0xE9B6C7AA, 20)
    a = step(f2, a, b, c, d, x[5] + 0xD62F105D, 5)
    d = step(f2, d, a, b, c, x[10] + 0x02441453, 9)
    c = step(f2, c, d, a, b, x[15] + 0xD8A1E681, 14)
    b = step(f2, b, c, d, a, x[4] + 0xE7D3FBC8, 20)
    a = step(f2, a, b, c, d, x[9] + 0x21E1CDE6, 5)
    d = step(f2, d, a, b, c, x[14] + 0xC33707D6, 9)
    c = step(f2, c, d, a, b, x[3] + 0xF4D50D87, 14)
    b = step(f2, b, c, d, a, x[8] + 0x455A14ED, 20)
    a = step(f2, a, b, c, d, x[13] + 0xA9E3E905, 5)
    d = step(f2, d, a, b, c, x[2] + 0xFCEFA3F8, 9)
    c = step(f2, c, d, a, b, x[7] + 0x676F02D9, 14)
    b = step(f2, b, c, d, a, x[12] + 0x8D2A4C8A, 20)

    a = step(f3, a, b, c, d, x[5] + 0xFFFA3942, 4)
    d = step(f3, d, a, b, c, x[8] + 0x8771F681, 11)
    c = step(f3, c, d, a, b, x[11] + 0x6D9D6122, 16)
    b = step(f3, b, c, d, a, x[14] + 0xFDE5380C, 23)
    a = step(f3, a, b, c, d, x[1] + 0xA4BEEA44, 4)
    d = step(f3, d, a, b, c, x[4] + 0x4BDECFA9, 11)
    c = step(f3, c, d, a, b, x[7] + 0xF6BB4B60, 16)
    b = step(f3, b, c, d, a, x[10] + 0xBEBFBC70, 23)
    a = step(f3, a, b, c, d, x[13] + 0x289B7EC6, 4)
    d = step(f3, d, a, b, c, x[0] + 0xEAA127FA, 11)
    c = step(f3, c, d, a, b, x[3] + 0xD4EF3085, 16)
    b = step(f3, b, c, d, a, x[6] + 0x04881D05, 23)
    a = step(f3, a, b, c, d, x[9] + 0xD9D4D039, 4)
    d = step(f3, d, a, b, c, x[12] + 0xE6DB99E5, 11)
    c = step(f3, c, d, a, b, x[15] + 0x1FA27CF8, 16)
    b = step(f3, b, c, d, a, x[2] + 0xC4AC5665, 23)

    a = step(f4, a, b, c, d, x[0] + 0xF4292244, 6)
    d = step(f4, d, a, b, c, x[7] + 0x432AFF97, 10)
    c = step(f4, c, d, a, b, x[14] + 0xAB9423A7, 15)
    b = step(f4, b, c, d, a, x[5] + 0xFC93A039, 21)
    a = step(f4, a, b, c, d, x[12] + 0x655B59C3, 6)
    d = step(f4, d, a, b, c, x[3] + 0x8F0CCC92, 10)
    c = step(f4, c, d, a, b, x[10] + 0xFFEFF47D, 15)
    b = step(f4, b, c, d, a, x[1] + 0x85845DD1, 21)
    a = step(f4, a, b, c, d, x[8] + 0x6FA87E4F, 6)
    d = step(f4, d, a, b, c, x[15] + 0xFE2CE6E0, 10)
    c = step(f4, c, d, a, b, x[6] + 0xA3014314, 15)
    b = step(f4, b, c, d, a, x[13] + 0x4E0811A1, 21)
    a = step(f4, a, b, c, d, x[4] + 0xF7537E82, 6)
    d = step(f4, d, a, b, c, x[11] + 0xBD3AF235, 10)
    c = step(f4, c, d, a, b, x[2] + 0x2AD7D2BB, 15)
    b = step(f4, b, c, d, a, x[9] + 0xEB86D391, 21)

    return [
        (buf[0] + a) & 0xFFFFFFFF,
        (buf[1] + b) & 0xFFFFFFFF,
        (buf[2] + c) & 0xFFFFFFFF,
        (buf[3] + d) & 0xFFFFFFFF,
    ]


def dxbc_checksum(payload):
    """Compute the 16-byte DXBC container digest over bytes[20:] using DXBC's MD5 padding."""
    buf = [0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476]
    total_len = len(payload)
    bit_len = (total_len * 8) & 0xFFFFFFFF
    full = (total_len // 64) * 64
    for off in range(0, full, 64):
        buf = _md5_transform(buf, payload[off:off + 64])
    rem = payload[full:]
    block = bytearray(64)
    block[:len(rem)] = rem
    block[len(rem)] = 0x80
    count = len(rem) + 1
    padding = 64 - count
    if padding < 8:
        buf = _md5_transform(buf, bytes(block))
        block = bytearray(64)
    else:
        block[4:4 + count] = block[0:count]
        block[4 + count:] = b"\x00" * (64 - (4 + count))
    struct.pack_into("<I", block, 0, bit_len)
    struct.pack_into("<I", block, 60, ((bit_len >> 2) | 1) & 0xFFFFFFFF)
    buf = _md5_transform(buf, bytes(block))
    return struct.pack("<4I", *buf)


def validate_bytecode(data, *, expected_profile=None, tiers_path=tiers_mod.DEFAULT_PATH):
    """Validate shader bytecode against the GPU tier's declared format, shader model, and profiles."""
    if not isinstance(data, (bytes, bytearray)):
        raise ShaderError("shader bytecode must be bytes")
    raw = bytes(data)
    try:
        spec = tiers_mod.shader_format(path=tiers_path)
    except tiers_mod.TiersError as err:
        raise ShaderError(f"cannot read shader tier contract: {err}") from None
    req_tier = spec["tier"]
    req_format = spec["format"]
    req_model = spec["model"]
    req_profiles = spec["profiles"]

    if expected_profile is not None and expected_profile not in req_profiles:
        raise ShaderError(
            f"shader profile {expected_profile!r} is not allowed by tier {req_tier} "
            f"(requires {req_format} {req_model}, profiles: {', '.join(req_profiles)})"
        )

    if len(raw) < 32:
        raise ShaderError(
            f"shader bytecode is truncated ({len(raw)} bytes; minimum DXBC container header is 32 bytes; "
            f"tier {req_tier} requires {req_format} {req_model})"
        )
    magic = raw[:4]
    if magic != b"DXBC":
        magic_desc = magic.decode("ascii", errors="replace") if all(32 <= b < 127 for b in magic) else magic.hex()
        raise ShaderError(
            f"shader bytecode has unsupported container magic {magic_desc!r}; "
            f"tier {req_tier} requires {req_format} {req_model}"
        )

    ver_major, ver_minor, total_size, chunk_count = struct.unpack_from("<HHII", raw, 20)
    if (ver_major, ver_minor) != (1, 0):
        raise ShaderError(
            f"shader container version {ver_major}.{ver_minor} is unsupported (expected 1.0); "
            f"tier {req_tier} requires {req_format} {req_model}"
        )
    if total_size != len(raw):
        raise ShaderError(
            f"shader container declared size {total_size} does not match actual size {len(raw)}"
        )
    table_end = 32 + 4 * chunk_count
    if chunk_count == 0 or table_end > len(raw):
        raise ShaderError(
            f"shader container has invalid chunk table (chunk_count={chunk_count}, size={len(raw)})"
        )

    offsets = [struct.unpack_from("<I", raw, 32 + 4 * i)[0] for i in range(chunk_count)]
    spans = []
    chunks = []
    for idx, off in enumerate(offsets):
        if off < table_end or off + 8 > len(raw):
            raise ShaderError(f"shader container chunk {idx} header at offset {off} is out of bounds")
        fourcc = raw[off:off + 4]
        chunk_size = struct.unpack_from("<I", raw, off + 4)[0]
        end = off + 8 + chunk_size
        if end > len(raw):
            raise ShaderError(
                f"shader container chunk {fourcc.decode('ascii', errors='replace')!r} at offset {off} "
                f"declares {chunk_size} bytes past end of container ({len(raw)})"
            )
        spans.append((off, end, fourcc))
        chunks.append((fourcc, off + 8, chunk_size))

    spans.sort(key=lambda item: item[0])
    for i in range(1, len(spans)):
        if spans[i][0] < spans[i - 1][1]:
            raise ShaderError("shader container has overlapping chunks")

    # Inspect executable chunks before checksum so wrong-format/wrong-version inputs always name their version.
    dxil_chunks = [c for c in chunks if c[0] in (b"DXIL", b"ILDB")]
    dxbc_chunks = [c for c in chunks if c[0] in (b"SHEX", b"SHDR")]

    if dxil_chunks:
        fourcc, payload_off, chunk_size = dxil_chunks[0]
        ver_label = "unknown"
        if chunk_size >= 24:
            prog_ver = struct.unpack_from("<I", raw, payload_off)[0]
            p_type = (prog_ver >> 16) & 0xFFFF
            p_maj = (prog_ver >> 4) & 0xF
            p_min = prog_ver & 0xF
            stage = _PROG_TYPES.get(p_type, f"type{p_type}")
            ver_label = f"{stage}_{p_maj}_{p_min} (version {p_maj}.{p_min})"
        raise ShaderError(
            f"shader bytecode format DXIL {ver_label} (chunk {fourcc.decode('ascii')}) is not allowed; "
            f"tier {req_tier} requires {req_format} {req_model}"
        )

    if not dxbc_chunks:
        raise ShaderError(
            f"shader container has no executable DXBC chunk (SHEX/SHDR); "
            f"tier {req_tier} requires {req_format} {req_model}"
        )
    if len(dxbc_chunks) > 1:
        names = ", ".join(c[0].decode("ascii") for c in dxbc_chunks)
        raise ShaderError(
            f"shader container has multiple conflicting executable chunks ({names}); "
            f"tier {req_tier} requires exactly one {req_format} {req_model} payload"
        )

    fourcc, payload_off, chunk_size = dxbc_chunks[0]
    if chunk_size < 8 or (chunk_size % 4) != 0:
        raise ShaderError(f"shader chunk {fourcc.decode('ascii')} has invalid size {chunk_size}")
    ver_tok, declared_dwords = struct.unpack_from("<II", raw, payload_off)
    if declared_dwords * 4 != chunk_size:
        raise ShaderError(
            f"shader chunk {fourcc.decode('ascii')} declared token length {declared_dwords * 4} "
            f"does not match chunk size {chunk_size}"
        )
    p_type = (ver_tok >> 16) & 0xFFFF
    p_maj = (ver_tok >> 4) & 0xF
    p_min = ver_tok & 0xF
    stage = _PROG_TYPES.get(p_type)
    found_model = f"{p_maj}.{p_min}"
    found_profile = f"{stage}_{p_maj}_{p_min}" if stage else f"type{p_type}_{p_maj}_{p_min}"

    if req_format != "DXBC":
        raise ShaderError(
            f"shader bytecode format DXBC {found_profile} (version {found_model}) does not match "
            f"tier {req_tier} required format {req_format} {req_model}"
        )
    if found_model != req_model:
        raise ShaderError(
            f"shader bytecode version {found_model} ({found_profile}) does not match "
            f"tier {req_tier} required {req_format} {req_model}"
        )
    if found_profile not in req_profiles:
        raise ShaderError(
            f"shader bytecode profile {found_profile} (version {found_model}) is not in "
            f"tier {req_tier} allowed profiles ({', '.join(req_profiles)})"
        )
    if expected_profile is not None and found_profile != expected_profile:
        raise ShaderError(
            f"shader bytecode profile {found_profile} does not match requested profile {expected_profile}"
        )

    stored_sum = raw[4:20]
    computed_sum = dxbc_checksum(raw[20:])
    if stored_sum != computed_sum:
        raise ShaderError(
            f"shader DXBC checksum mismatch (header {stored_sum.hex()}, computed {computed_sum.hex()})"
        )

    return {
        "format": "DXBC",
        "model": found_model,
        "profile": found_profile,
        "size": len(raw),
        "sha256": hashlib.sha256(raw).hexdigest(),
    }


def _find_linux_tool(names, env_var=None):
    if env_var and os.environ.get(env_var):
        p = Path(os.environ[env_var])
        if p.is_file():
            return str(p)
        raise ShaderError(f"{env_var}={p} does not exist")
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    return None


def _tool_version_line(exe):
    try:
        res = subprocess.run([exe, "--version"], capture_output=True, text=True, timeout=15)
    except OSError as err:
        raise ShaderError(f"cannot run {exe} --version: {err}") from None
    out = (res.stdout or res.stderr or "").strip().splitlines()
    return out[0].strip() if out else ""


def _vkd3d_part():
    for part in bootstrap.sources():
        if part["name"] == "vkd3d":
            return part
    raise ShaderError("toolchain.json is missing the pinned 'vkd3d' source entry")


def _host_part(name):
    for part in bootstrap.components():
        if part["name"] == name:
            return part
    raise ShaderError(f"toolchain.json is missing the pinned '{name}' host tool for {bootstrap.host()}")


def _build_commands_spec(host_name):
    """Single source of truth for generator and compiler flags, hashed into recipe_sha256 and run by ensure_compiler."""
    bison_flags = ["-d"]
    flex_flags = []
    common_cc_flags = [
        "-O2",
        "-w",
        "-DLIBVKD3D_SHADER_SOURCE",
        "-DVKD3D_DEBUG_ENV=VKD3D_SHADER_DEBUG",
    ]
    if host_name == "windows":
        host_cc_flags = ["-D__USE_MINGW_ANSI_STDIO=1", "-municode"]
        host_link_flags = ["-static", "-lm"]
    else:
        host_cc_flags = ["-D_GNU_SOURCE"]
        host_link_flags = ["-lm", "-lpthread"]
    return {
        "bison_flags": bison_flags,
        "flex_flags": flex_flags,
        "common_cc_flags": common_cc_flags,
        "host_cc_flags": host_cc_flags,
        "host_link_flags": host_link_flags,
    }


def compiler_recipe(host_name=None, linux_tools=None, build_spec=None):
    """Return the deterministic cache key and metadata for the host shader compiler."""
    h = host_name or bootstrap.host()
    vkd3d = _vkd3d_part()
    driver_path = ROOT / "tools" / "vkd3d_driver.c"
    if not driver_path.is_file():
        raise ShaderError(f"missing shader compiler driver: {driver_path}")
    driver_sha256 = bootstrap.sha256(driver_path)
    cfg_text = _config_h_text(vkd3d["version"], h)
    cmd_spec = build_spec if build_spec is not None else _build_commands_spec(h)

    payload = {
        "recipe_version": _RECIPE_VERSION,
        "host": h,
        "machine": platform.machine().lower(),
        "vkd3d_version": vkd3d["version"],
        "vkd3d_sha256": vkd3d["sha256"],
        "vkd3d_tree_sha256": vkd3d["tree_sha256"],
        "driver_sha256": driver_sha256,
        "sources": list(_VKD3D_SOURCES),
        "config_h": cfg_text,
        "spirv_stub": _SPIRV_STUB,
        "build_commands": cmd_spec,
    }
    resolved_linux = None
    if h == "windows":
        llvm = _host_part("llvm-mingw")
        wfb = _host_part("winflexbison")
        payload["llvm_sha256"] = llvm["sha256"]
        payload["winflexbison_sha256"] = wfb["sha256"]
        payload["winflexbison_tree_sha256"] = wfb.get("tree_sha256", "")
    else:
        if linux_tools is not None:
            cc_exe, bison_exe, flex_exe = linux_tools["cc"], linux_tools["bison"], linux_tools["flex"]
            cc_ver, bison_ver, flex_ver = linux_tools["cc_ver"], linux_tools["bison_ver"], linux_tools["flex_ver"]
        else:
            cc_exe = _find_linux_tool(("cc", "clang", "gcc"), env_var="IMPOSSIBLE_HOST_CC")
            bison_exe = _find_linux_tool(("bison",), env_var="IMPOSSIBLE_HOST_BISON")
            flex_exe = _find_linux_tool(("flex",), env_var="IMPOSSIBLE_HOST_FLEX")
            missing = [n for n, v in (("cc", cc_exe), ("bison", bison_exe), ("flex", flex_exe)) if not v]
            if missing:
                raise ShaderError(
                    f"building Tier 6 shaders on Linux requires {', '.join(missing)} "
                    f"(install them or build on Windows where toolchain.json pins winflexbison and llvm-mingw)"
                )
            cc_ver = _tool_version_line(cc_exe)
            bison_ver = _tool_version_line(bison_exe)
            flex_ver = _tool_version_line(flex_exe)
        payload["host_cc"] = cc_ver
        payload["host_bison"] = bison_ver
        payload["host_flex"] = flex_ver
        resolved_linux = {"cc": cc_exe, "bison": bison_exe, "flex": flex_exe}

    recipe_hash = hashlib.sha256(json.dumps(payload, sort_keys=True).encode("utf-8")).hexdigest()
    exe_rel = "vkd3d-compiler.exe" if h == "windows" else "vkd3d-compiler"
    cache_dir = bootstrap.tools_root() / f"vkd3d-compiler-{vkd3d['version']}-{recipe_hash[:12]}-{h}"
    return {
        "host": h,
        "vkd3d": vkd3d,
        "recipe_sha256": recipe_hash,
        "cache_dir": cache_dir,
        "exe_rel": exe_rel,
        "exe_path": cache_dir / exe_rel,
        "config_h": cfg_text,
        "build_commands": cmd_spec,
        "linux_tools": resolved_linux,
    }


def _cached_compiler_status(spec):
    """Strictly read-only check returning (exe_path, None) if valid or (None, reason) if missing/damaged."""
    cache_dir = spec["cache_dir"]
    if cache_dir.is_symlink() or not cache_dir.is_dir():
        return None, f"cached shader compiler is not installed in {cache_dir}"
    receipt = cache_dir / COMPILER_RECEIPT
    if receipt.is_symlink():
        return None, f"refusing symlink compiler receipt: {receipt}"
    if not receipt.is_file():
        return None, f"cached shader compiler has no {COMPILER_RECEIPT} receipt in {cache_dir}"
    try:
        data = json.loads(receipt.read_text(encoding="utf-8"))
    except (OSError, ValueError) as err:
        return None, f"{receipt} is damaged: {err}"
    if not isinstance(data, dict):
        return None, f"{receipt} is damaged: expected JSON object"
    expected_fields = {
        "name": "vkd3d-compiler",
        "version": spec["vkd3d"]["version"],
        "host": spec["host"],
        "recipe_sha256": spec["recipe_sha256"],
        "vkd3d_tree_sha256": spec["vkd3d"]["tree_sha256"],
        "exe_rel": spec["exe_rel"],
    }
    for k, want in expected_fields.items():
        if data.get(k) != want:
            return None, f"{receipt} mismatch on {k}: found {data.get(k)!r}, expected {want!r}"
    exe_sha = data.get("exe_sha256")
    if not isinstance(exe_sha, str) or len(exe_sha) != 64:
        return None, f"{receipt} is damaged: invalid exe_sha256"
    exe_path = cache_dir / spec["exe_rel"]
    if exe_path.is_symlink() or not exe_path.is_file():
        return None, f"cached shader compiler executable is missing: {exe_path}"
    if spec["host"] != "windows" and not os.access(exe_path, os.X_OK):
        return None, f"cached shader compiler {exe_path} is not executable"
    actual_sha = bootstrap.sha256(exe_path)
    if actual_sha != exe_sha:
        return None, f"cached shader compiler {exe_path} is damaged (sha256 {actual_sha}, receipt {exe_sha})"
    return exe_path, None


def _verify_cached_compiler_readonly(spec):
    """Strictly read-only verification of the cached compiler receipt and executable SHA-256."""
    exe_path, reason = _cached_compiler_status(spec)
    if exe_path is None:
        raise ShaderError(reason)
    return exe_path


def check_compiler():
    """Verify the cached shader compiler offline without creating lock files or modifying the cache."""
    spec = compiler_recipe()
    return _verify_cached_compiler_readonly(spec)


def _write_receipt_atomic(folder, payload):
    receipt = folder / COMPILER_RECEIPT
    data = (json.dumps(payload, indent=2, sort_keys=True) + "\n").encode("utf-8")
    tmp = folder / f".{COMPILER_RECEIPT}.{os.getpid()}.{uuid.uuid4().hex[:8]}.tmp"
    try:
        tmp.write_bytes(data)
        os.replace(tmp, receipt)
    except Exception:
        tmp.unlink(missing_ok=True)
        raise


def _verify_build_inputs(spec):
    """Verify actual vkd3d source tree (and pinned Windows tools) immediately before building or repairing."""
    vkd3d = spec["vkd3d"]
    try:
        if not bootstrap.installed(vkd3d):
            raise ShaderError(
                f"pinned vkd3d {vkd3d['version']} source is not installed in {bootstrap.home(vkd3d)}: "
                "run tools/bootstrap.py"
            )
    except ValueError as err:
        raise ShaderError(f"pinned vkd3d source verification failed: {err}") from None
    vkd3d_dir = bootstrap.home(vkd3d)

    if spec["host"] == "windows":
        llvm = _host_part("llvm-mingw")
        wfb = _host_part("winflexbison")
        for part in (llvm, wfb):
            try:
                if not bootstrap.installed(part):
                    raise ShaderError(
                        f"pinned {part['name']} {part['version']} is not installed in {bootstrap.home(part)}: "
                        "run tools/bootstrap.py"
                    )
            except ValueError as err:
                raise ShaderError(f"pinned {part['name']} verification failed: {err}") from None
        return vkd3d_dir, bootstrap.home(llvm), bootstrap.home(wfb)
    return vkd3d_dir, None, None


def _run_checked(cmd, *, cwd=None, env=None, label="command"):
    res = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL)
    if res.returncode != 0:
        detail = (res.stderr or res.stdout or "").strip()
        raise ShaderError(f"{label} failed (rc={res.returncode}): {detail}")
    return res


def ensure_compiler():
    """Return the verified path to the cached vkd3d shader compiler, building or repairing it under lock."""
    spec = compiler_recipe()
    cache_dir = spec["cache_dir"]
    cache_dir.parent.mkdir(parents=True, exist_ok=True)
    lock_path = cache_dir.parent / f".{cache_dir.name}.lock"
    with bootstrap._DirLock(lock_path):
        cached_exe, _ = _cached_compiler_status(spec)
        if cached_exe is not None:
            return cached_exe

        vkd3d_dir, llvm_dir, wfb_dir = _verify_build_inputs(spec)
        with tempfile.TemporaryDirectory(dir=cache_dir.parent, prefix=".vkd3d-build-") as temp:
            work = Path(temp)
            gen = work / "gen"
            stage = work / "stage"
            gen.mkdir(parents=True, exist_ok=True)
            stage.mkdir(parents=True, exist_ok=True)

            (gen / "config.h").write_text(spec["config_h"], encoding="utf-8", newline="\n")
            (gen / "vkd3d_version.h").write_text(
                f'#define VKD3D_VCS_ID "vkd3d-{spec["vkd3d"]["version"]}"\n', encoding="utf-8", newline="\n"
            )
            (gen / "spirv_stub.c").write_text(_SPIRV_STUB, encoding="utf-8", newline="\n")

            if spec["host"] == "windows":
                bison_exe = str(wfb_dir / "win_bison.exe")
                flex_exe = str(wfb_dir / "win_flex.exe")
                gen_env = {**os.environ, "BISON_PKGDATADIR": str(wfb_dir / "data")}
            else:
                bison_exe = spec["linux_tools"]["bison"]
                flex_exe = spec["linux_tools"]["flex"]
                gen_env = None

            cmd_spec = spec["build_commands"]
            _run_checked(
                [bison_exe, *cmd_spec["bison_flags"], "-o", str(gen / "preproc.tab.c"), str(vkd3d_dir / "libs/vkd3d-shader/preproc.y")],
                env=gen_env, label="bison preproc.y",
            )
            _run_checked(
                [flex_exe, *cmd_spec["flex_flags"], "-o", str(gen / "preproc.yy.c"), str(vkd3d_dir / "libs/vkd3d-shader/preproc.l")],
                env=gen_env, label="flex preproc.l",
            )
            _run_checked(
                [bison_exe, *cmd_spec["bison_flags"], "-o", str(gen / "hlsl.tab.c"), str(vkd3d_dir / "libs/vkd3d-shader/hlsl.y")],
                env=gen_env, label="bison hlsl.y",
            )
            _run_checked(
                [flex_exe, *cmd_spec["flex_flags"], "-o", str(gen / "hlsl.yy.c"), str(vkd3d_dir / "libs/vkd3d-shader/hlsl.l")],
                env=gen_env, label="flex hlsl.l",
            )

            c_sources = [str(vkd3d_dir / rel) for rel in _VKD3D_SOURCES] + [
                str(gen / "spirv_stub.c"),
                str(gen / "hlsl.tab.c"),
                str(gen / "hlsl.yy.c"),
                str(gen / "preproc.tab.c"),
                str(gen / "preproc.yy.c"),
                str(ROOT / "tools" / "vkd3d_driver.c"),
            ]
            out_exe = stage / spec["exe_rel"]
            include_flags = [
                f"-I{gen}",
                f"-I{vkd3d_dir / 'include'}",
                f"-I{vkd3d_dir / 'include/private'}",
                f"-I{vkd3d_dir / 'libs/vkd3d-shader'}",
            ]
            cc = str(llvm_dir / "bin/x86_64-w64-mingw32-clang.exe") if spec["host"] == "windows" else spec["linux_tools"]["cc"]
            cmd = [
                cc,
                *cmd_spec["common_cc_flags"],
                *include_flags,
                *cmd_spec["host_cc_flags"],
                *c_sources,
                *cmd_spec["host_link_flags"],
                "-o", str(out_exe),
            ]

            _run_checked(cmd, label="build vkd3d-compiler")
            _run_checked([str(out_exe), "--version"], label="probe vkd3d-compiler")

            exe_sha = bootstrap.sha256(out_exe)
            _write_receipt_atomic(stage, {
                "name": "vkd3d-compiler",
                "version": spec["vkd3d"]["version"],
                "host": spec["host"],
                "recipe_sha256": spec["recipe_sha256"],
                "vkd3d_tree_sha256": spec["vkd3d"]["tree_sha256"],
                "exe_rel": spec["exe_rel"],
                "exe_sha256": exe_sha,
            })
            pub_stage = cache_dir.parent / f".{cache_dir.name}-stage-{os.getpid()}-{uuid.uuid4().hex[:8]}"
            stage.rename(pub_stage)
            bootstrap._publish_staged_locked(pub_stage, cache_dir)

        return _verify_cached_compiler_readonly(spec)


def _validate_symbol(symbol):
    if not isinstance(symbol, str) or not _IDENT_RE.fullmatch(symbol) or symbol in _C_KEYWORDS:
        raise ShaderError(f"invalid C symbol identifier: {symbol!r}")
    return symbol


def _escape_depfile_path(path_str):
    norm = Path(os.path.abspath(str(path_str))).as_posix()
    return norm.replace("$", "$$").replace(" ", "\\ ")


def _depfile_paths(raw_paths):
    """Preserve symlink paths themselves AND include their resolved targets so retargeting triggers rebuilds."""
    out = []
    seen = set()
    for p in raw_paths:
        abs_p = os.path.abspath(str(p))
        for cand in (abs_p, os.path.realpath(abs_p)):
            norm = Path(cand).as_posix()
            if norm not in seen:
                seen.add(norm)
                out.append(norm.replace("$", "$$").replace(" ", "\\ "))
    return out


def _write_text_atomic(path, text):
    p = Path(path)
    encoded = text.encode("utf-8")
    if p.is_file() and not p.is_symlink() and p.read_bytes() == encoded:
        return
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.parent / f".{p.name}.{os.getpid()}.{uuid.uuid4().hex[:8]}.tmp"
    try:
        tmp.write_bytes(encoded)
        os.replace(tmp, p)
    except Exception:
        tmp.unlink(missing_ok=True)
        raise


def format_c_array(bytecode, symbol, profile, meta):
    """Format validated bytecode as a deterministic, headerless C byte array."""
    _validate_symbol(symbol)
    lines = [
        f"/* Generated by tools/shaders.py ({meta['format']} {meta['model']}, profile {profile}). Do not edit. */",
        f"const unsigned char {symbol}[{len(bytecode)}] = {{",
    ]
    for off in range(0, len(bytecode), 12):
        chunk = bytecode[off:off + 12]
        row = ", ".join(f"0x{b:02x}u" for b in chunk)
        comma = "," if off + 12 < len(bytecode) else ""
        lines.append(f"    {row}{comma}")
    lines.append("};")
    lines.append(f"const unsigned int {symbol}_size = {len(bytecode)}u;")
    return "\n".join(lines) + "\n"


def compile_hlsl(input_path, output_path, profile, symbol, *, entry="main", depfile=None,
                 tiers_path=tiers_mod.DEFAULT_PATH):
    """Compile one .hlsl source to validated DXBC and emit a deterministic C array (and optional Ninja depfile)."""
    _validate_symbol(symbol)
    if not isinstance(entry, str) or not _IDENT_RE.fullmatch(entry):
        raise ShaderError(f"invalid HLSL entry point identifier: {entry!r}")
    src = Path(os.path.abspath(str(input_path)))
    if not src.is_file():
        raise ShaderError(f"shader source does not exist: {src}")

    out_c = Path(os.path.abspath(str(output_path)))
    out_c_real = Path(os.path.realpath(out_c))
    src_real = Path(os.path.realpath(src))
    if out_c_real == src_real:
        raise ShaderError(f"refusing to overwrite shader source {src} with --output {out_c}")
    dep_real = None
    if depfile is not None:
        dep_real = Path(os.path.realpath(os.path.abspath(str(depfile))))
        if dep_real == src_real:
            raise ShaderError(f"refusing to overwrite shader source {src} with --depfile {depfile}")
        if dep_real == out_c_real:
            raise ShaderError(f"refusing --depfile {depfile} aliasing --output {out_c}")

    # Validate tier contract before running the compiler so invalid profiles fail immediately.
    try:
        spec = tiers_mod.shader_format(path=tiers_path)
    except tiers_mod.TiersError as err:
        raise ShaderError(f"cannot read shader tier contract: {err}") from None
    if profile not in spec["profiles"]:
        raise ShaderError(
            f"shader profile {profile!r} is not allowed by tier {spec['tier']} "
            f"(requires {spec['format']} {spec['model']}, profiles: {', '.join(spec['profiles'])})"
        )

    compiler = ensure_compiler()
    out_c.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(dir=out_c.parent, prefix=".shader-work-") as temp:
        work = Path(temp)
        dxbc_file = work / "out.dxbc"
        deps_raw = work / "deps.txt"
        cmd = [
            str(compiler),
            "--profile", profile,
            "--entry", entry,
            "--output", str(dxbc_file),
            "--deps-out", str(deps_raw),
            str(src),
        ]
        _run_checked(cmd, label=f"compile {src.name} ({profile}:{entry})")
        bytecode = dxbc_file.read_bytes()
        dep_lines = [line.strip() for line in deps_raw.read_text(encoding="utf-8").splitlines() if line.strip()]

    for dep in dep_lines:
        d_real = Path(os.path.realpath(dep))
        if out_c_real == d_real:
            raise ShaderError(f"refusing to overwrite consumed shader input {dep} with --output {out_c}")
        if dep_real is not None and dep_real == d_real:
            raise ShaderError(f"refusing to overwrite consumed shader input {dep} with --depfile {depfile}")

    meta = validate_bytecode(bytecode, expected_profile=profile, tiers_path=tiers_path)
    c_text = format_c_array(bytecode, symbol, profile, meta)
    _write_text_atomic(out_c, c_text)

    if depfile is not None:
        dep_target = _escape_depfile_path(out_c)
        deps_escaped = " ".join(_depfile_paths(dep_lines))
        _write_text_atomic(depfile, f"{dep_target}: {deps_escaped}\n")

    return meta


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_comp = sub.add_parser("compile", help="compile an HLSL shader to a checked C byte array")
    p_comp.add_argument("--input", required=True, type=Path, help="input .hlsl file")
    p_comp.add_argument("--output", required=True, type=Path, help="output generated .c file")
    p_comp.add_argument("--profile", required=True, help="shader profile (e.g. vs_5_0, ps_5_0)")
    p_comp.add_argument("--symbol", required=True, help="C array symbol name")
    p_comp.add_argument("--entry", default="main", help="HLSL entry point name (default: main)")
    p_comp.add_argument("--depfile", type=Path, help="optional Ninja Makefile depfile output")
    p_comp.add_argument("--tiers", type=Path, default=tiers_mod.DEFAULT_PATH, help="path to abi/tiers.json")

    p_chk = sub.add_parser("check-bytecode", help="validate a compiled shader bytecode file against abi/tiers.json")
    p_chk.add_argument("--input", required=True, type=Path, help="compiled bytecode file")
    p_chk.add_argument("--profile", help="optional expected shader profile")
    p_chk.add_argument("--tiers", type=Path, default=tiers_mod.DEFAULT_PATH, help="path to abi/tiers.json")

    sub.add_parser("check-compiler", help="verify the cached shader compiler offline without writing")
    sub.add_parser("ensure-compiler", help="build or verify the cached shader compiler and print its path")

    args = parser.parse_args(argv)
    try:
        if args.command == "compile":
            meta = compile_hlsl(
                args.input, args.output, args.profile, args.symbol,
                entry=args.entry, depfile=args.depfile, tiers_path=args.tiers,
            )
            print(f"shaders: {args.symbol} ({meta['format']} {meta['profile']}, {meta['size']} bytes, {meta['sha256'][:12]})")
        elif args.command == "check-bytecode":
            if not args.input.is_file():
                raise ShaderError(f"bytecode file does not exist: {args.input}")
            meta = validate_bytecode(args.input.read_bytes(), expected_profile=args.profile, tiers_path=args.tiers)
            print(f"shaders: ok ({meta['format']} {meta['profile']}, {meta['size']} bytes)")
        elif args.command == "check-compiler":
            exe = check_compiler()
            print(f"shaders: compiler verified ({exe})")
        elif args.command == "ensure-compiler":
            exe = ensure_compiler()
            print(str(exe))
    except (ShaderError, OSError, ValueError) as err:
        print(f"shaders: {err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
