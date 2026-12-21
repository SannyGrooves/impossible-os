"""Tests for GPU tier shader bytecode format, tools/shaders.py, and impossible_add_shader."""
import ctypes
import hashlib
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import bootstrap
import shaders
import tiers as tiers_mod

CANONICAL_VS = """\
cbuffer Constants : register(b0) {
    float4x4 mvp;
};
struct VSIn {
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
};
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
VSOut main(VSIn i) {
    VSOut o;
    o.pos = mul(mvp, float4(i.pos, 0.0, 1.0));
    o.uv = i.uv;
    return o;
}
"""

CANONICAL_PS = """\
Texture2D tex : register(t0);
SamplerState smp : register(s0);
cbuffer Tint : register(b0) {
    float4 color;
};
struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
float4 main(PSIn i) : SV_TARGET {
    return tex.Sample(smp, i.uv) * color;
}
"""

# Shared cross-host golden SHA-256 digests of the DXBC bytes emitted by vkd3d-2.2
# for CANONICAL_VS (vs_5_0:main) and CANONICAL_PS (ps_5_0:main). Both Linux and
# Windows must produce these exact digests byte for byte.
GOLDEN_VS_SHA256 = "329233564b72ec323586fe4c26800cc0f735970849db5b1ebdfddced5a8f3f98"
GOLDEN_PS_SHA256 = "b65552d4a67feb086a7e719593bf014657e60ecd8770ae4d32143616675a828b"


def _run_kill_tree(cmd, *, cwd=None, env=None, timeout=180):
    """Run cmd and kill its entire process tree on timeout or error."""
    import private_desktop
    if cmd and private_desktop.is_windows_exe(cmd[0]):
        return private_desktop.run(cmd, cwd=cwd, env=env, timeout=timeout, capture_output=True, text=True)
    popen_kw = {
        "cwd": cwd,
        "env": env,
        "stdin": subprocess.DEVNULL,
        "stdout": subprocess.PIPE,
        "stderr": subprocess.PIPE,
        "text": True,
    }
    if os.name == "nt":
        popen_kw["creationflags"] = subprocess.CREATE_NO_WINDOW | subprocess.CREATE_NEW_PROCESS_GROUP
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
            popen_kw["pass_fds"] = (pgid_fd,)

        def _preexec():
            os.setsid()
            if pgid_fd is not None:
                try:
                    os.write(pgid_fd, f"{os.getpid()}\n".encode("ascii"))
                except OSError:
                    pass
                try:
                    os.close(pgid_fd)
                except OSError:
                    pass
            try:
                libc = ctypes.CDLL("libc.so.6")
                libc.prctl(1, signal.SIGKILL, 0, 0, 0)
                if os.getppid() != parent_pid:
                    os._exit(128 + signal.SIGKILL)
            except OSError:
                pass

        popen_kw["preexec_fn"] = _preexec
    proc = subprocess.Popen(cmd, **popen_kw)
    try:
        out, err = proc.communicate(timeout=timeout)
        return subprocess.CompletedProcess(cmd, proc.returncode, out, err)
    except BaseException:
        try:
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdin=subprocess.DEVNULL,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    creationflags=subprocess.CREATE_NO_WINDOW,
                    timeout=15,
                )
            else:
                os.killpg(proc.pid, signal.SIGKILL)
        except OSError:
            pass
        try:
            proc.wait(timeout=10)
        except Exception:
            pass
        raise


def _parse_c_bytes(c_text, symbol):
    m = re.search(rf"const\s+unsigned\s+char\s+{re.escape(symbol)}\[(\d+)\]\s*=\s*\{{(.*?)\}};", c_text, re.S)
    if not m:
        raise AssertionError(f"could not find C array {symbol} in generated output")
    declared_len = int(m.group(1))
    vals = [int(tok, 16) for tok in re.findall(r"0x([0-9a-fA-F]+)u", m.group(2))]
    if len(vals) != declared_len:
        raise AssertionError(f"{symbol}: declared {declared_len} bytes, parsed {len(vals)}")
    return bytes(vals)


def _build_container(chunks, *, with_checksum=True, version=(1, 0), magic=b"DXBC"):
    """Build a synthetic DXBC/DXIL container from [(fourcc_bytes, payload_bytes), ...]."""
    chunk_count = len(chunks)
    header_size = 32 + 4 * chunk_count
    offsets = []
    body = bytearray()
    for fourcc, payload in chunks:
        offsets.append(header_size + len(body))
        body += fourcc
        body += struct.pack("<I", len(payload))
        body += payload
    total_size = header_size + len(body)
    after_sum = struct.pack("<HHII", version[0], version[1], total_size, chunk_count)
    after_sum += b"".join(struct.pack("<I", off) for off in offsets)
    after_sum += bytes(body)
    checksum = shaders.dxbc_checksum(after_sum) if with_checksum else (b"\x00" * 16)
    return magic + checksum + after_sum


def _windows_host_available():
    if os.name == "nt":
        return True
    try:
        res = _run_kill_tree(["cmd.exe", "/c", "exit", "0"], timeout=10)
        return res.returncode == 0
    except OSError:
        return False


class Shaders(unittest.TestCase):
    def test_tier_format_and_docs_agreement(self):
        spec = tiers_mod.shader_format()
        self.assertEqual(spec["tier"], 6)
        self.assertEqual(spec["format"], "DXBC")
        self.assertEqual(spec["model"], "5.0")
        self.assertEqual(spec["profiles"], ["vs_5_0", "ps_5_0"])

        tiers_doc = tiers_mod.load()
        gpu_tier = next(t for t in tiers_doc["tiers"] if t["tier"] == 6)
        for token in ("DXBC", "5.0", "vs_5_0", "ps_5_0"):
            self.assertIn(token, gpu_tier["about"])

        workloads = (ROOT / "docs" / "gpu-workloads.md").read_text(encoding="utf-8")
        for token in ("DXBC", "5.0", "vs_5_0", "ps_5_0"):
            self.assertIn(token, workloads)

        with self.assertRaises(tiers_mod.TiersError):
            tiers_mod.shader_format(tier=5)

        # Prose contradicting structured profiles (P3 #11) and missing about must fail.
        raw_tiers = json.loads((ROOT / "abi" / "tiers.json").read_text(encoding="utf-8"))
        bad_prose = json.loads(json.dumps(raw_tiers))
        bad_prose["tiers"][6]["about"] = bad_prose["tiers"][6]["about"].replace("vs_5_0", "cs_5_0")
        with self.assertRaises(tiers_mod.TiersError):
            tiers_mod.load_data(bad_prose, source="<bad-prose>")
        no_about = json.loads(json.dumps(raw_tiers))
        del no_about["tiers"][6]["about"]
        with self.assertRaises(tiers_mod.TiersError):
            tiers_mod.load_data(no_about, source="<no-about>")

        # C23 keywords refused as shader symbols (P3 #12).
        for kw in ("typeof", "typeof_unqual", "_BitInt", "constexpr", "nullptr"):
            with self.assertRaises(shaders.ShaderError):
                shaders._validate_symbol(kw)

    def test_bytecode_refusal_and_internally_consistent_tier_mutation(self):
        with tempfile.TemporaryDirectory() as tmp_str:
            tmp = Path(tmp_str)
            vs_hlsl = tmp / "quad_vs.hlsl"
            ps_hlsl = tmp / "quad_ps.hlsl"
            vs_c = tmp / "quad_vs.c"
            ps_c = tmp / "quad_ps.c"
            vs_hlsl.write_text(CANONICAL_VS, encoding="utf-8", newline="\n")
            ps_hlsl.write_text(CANONICAL_PS, encoding="utf-8", newline="\n")

            meta_vs = shaders.compile_hlsl(vs_hlsl, vs_c, "vs_5_0", "quad_vs")
            meta_ps = shaders.compile_hlsl(ps_hlsl, ps_c, "ps_5_0", "quad_ps")
            vs_bytes = _parse_c_bytes(vs_c.read_text(encoding="utf-8"), "quad_vs")
            ps_bytes = _parse_c_bytes(ps_c.read_text(encoding="utf-8"), "quad_ps")

            # Cross-host byte-for-byte equality against shared golden digests.
            self.assertEqual(meta_vs["sha256"], GOLDEN_VS_SHA256)
            self.assertEqual(meta_ps["sha256"], GOLDEN_PS_SHA256)
            self.assertEqual(hashlib.sha256(vs_bytes).hexdigest(), GOLDEN_VS_SHA256)
            self.assertEqual(hashlib.sha256(ps_bytes).hexdigest(), GOLDEN_PS_SHA256)

            # Internally consistent tier mutation: Tier 6 changed to DXBC 4.0 (vs_4_0, ps_4_0).
            raw_tiers = json.loads((ROOT / "abi" / "tiers.json").read_text(encoding="utf-8"))
            gpu_40 = json.loads(json.dumps(raw_tiers))
            gpu_40["tiers"][6]["about"] = gpu_40["tiers"][6]["about"].replace("5.0 (vs_5_0, ps_5_0)", "4.0 (vs_4_0, ps_4_0)")
            gpu_40["tiers"][6]["shaders"] = {"format": "DXBC", "model": "4.0", "profiles": ["vs_4_0", "ps_4_0"]}
            tiers_40 = tmp / "tiers_40.json"
            tiers_40.write_text(json.dumps(gpu_40, indent=2) + "\n", encoding="utf-8")
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(vs_bytes, tiers_path=tiers_40)
            self.assertIn("5.0", str(ctx.exception))
            self.assertIn("4.0", str(ctx.exception))

            # Internally consistent format mutation: Tier 6 changed to SPIRV 5.0.
            gpu_spv = json.loads(json.dumps(raw_tiers))
            gpu_spv["tiers"][6]["about"] = gpu_spv["tiers"][6]["about"].replace("DXBC", "SPIRV")
            gpu_spv["tiers"][6]["shaders"] = {"format": "SPIRV", "model": "5.0", "profiles": ["vs_5_0", "ps_5_0"]}
            tiers_spv = tmp / "tiers_spv.json"
            tiers_spv.write_text(json.dumps(gpu_spv, indent=2) + "\n", encoding="utf-8")
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(vs_bytes, tiers_path=tiers_spv)
            self.assertIn("DXBC", str(ctx.exception))
            self.assertIn("SPIRV", str(ctx.exception))

            # Missing shaders record on Tier 6 fails.
            gpu_missing = json.loads(json.dumps(raw_tiers))
            del gpu_missing["tiers"][6]["shaders"]
            tiers_missing = tmp / "tiers_missing.json"
            tiers_missing.write_text(json.dumps(gpu_missing, indent=2) + "\n", encoding="utf-8")
            with self.assertRaises(shaders.ShaderError):
                shaders.validate_bytecode(vs_bytes, tiers_path=tiers_missing)

            # Profile absent from tier (cs_5_0) fails with profile named.
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(vs_bytes, expected_profile="cs_5_0")
            self.assertIn("cs_5_0", str(ctx.exception))

            # Real SM 4.0 bytecode compiled with vkd3d-compiler is refused naming 4.0 and 5.0.
            compiler = shaders.ensure_compiler()
            vs40_dxbc = tmp / "vs40.dxbc"
            res40 = _run_kill_tree([str(compiler), "--profile", "vs_4_0", "--entry", "main", "--output", str(vs40_dxbc), str(vs_hlsl)])
            self.assertEqual(res40.returncode, 0, res40.stderr + res40.stdout)
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(vs40_dxbc.read_bytes())
            self.assertIn("4.0", str(ctx.exception))
            self.assertIn("5.0", str(ctx.exception))

            # Synthetic DXIL container (SM 6.0 vs_6_0) is refused naming DXIL and 6.0 before checksum.
            dxil_hdr = struct.pack("<IIIIII", (1 << 16) | (6 << 4) | 0, 6, 0x4C495844, 0x100, 16, 0)
            dxil_container = _build_container([(b"DXIL", dxil_hdr)], with_checksum=False)
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(dxil_container)
            self.assertIn("DXIL", str(ctx.exception))
            self.assertIn("6.0", str(ctx.exception))

            # Conflicting executable chunks (SHEX + SHDR) are refused.
            shex_payload = struct.pack("<II", (1 << 16) | (5 << 4) | 0, 2)
            shdr_payload = struct.pack("<II", (1 << 16) | (4 << 4) | 0, 2)
            conflict = _build_container([(b"SHEX", shex_payload), (b"SHDR", shdr_payload)])
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(conflict)
            self.assertIn("multiple conflicting", str(ctx.exception))

            # Truncated container, wrong magic, wrong stage, and 1-bit checksum corruption.
            with self.assertRaises(shaders.ShaderError):
                shaders.validate_bytecode(vs_bytes[:16])
            with self.assertRaises(shaders.ShaderError):
                shaders.validate_bytecode(b"NOPE" + vs_bytes[4:])
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(ps_bytes, expected_profile="vs_5_0")
            self.assertIn("ps_5_0", str(ctx.exception))
            corrupted = bytearray(vs_bytes)
            corrupted[4] ^= 0x01
            with self.assertRaises(shaders.ShaderError) as ctx:
                shaders.validate_bytecode(bytes(corrupted))
            self.assertIn("checksum", str(ctx.exception))

            # Output/depfile aliasing input, consumed include, or each other must be refused without overwriting (P1 #3).
            orig_vs_text = vs_hlsl.read_text(encoding="utf-8")
            with self.assertRaises(shaders.ShaderError):
                shaders.compile_hlsl(vs_hlsl, vs_hlsl, "vs_5_0", "quad_vs")
            self.assertEqual(vs_hlsl.read_text(encoding="utf-8"), orig_vs_text)
            with self.assertRaises(shaders.ShaderError):
                shaders.compile_hlsl(vs_hlsl, tmp / "ok.c", "vs_5_0", "quad_vs", depfile=vs_hlsl)
            self.assertEqual(vs_hlsl.read_text(encoding="utf-8"), orig_vs_text)
            same_out = tmp / "same_out.c"
            with self.assertRaises(shaders.ShaderError):
                shaders.compile_hlsl(vs_hlsl, same_out, "vs_5_0", "quad_vs", depfile=same_out)
            self.assertFalse(same_out.exists())
            inc_file = tmp / "inc.hlsli"
            inc_file.write_text("float4 helper() { return float4(1,0,0,1); }\n", encoding="utf-8")
            inc_src = tmp / "with_inc.hlsl"
            inc_src.write_text('#include "inc.hlsli"\nfloat4 main() : SV_TARGET { return helper(); }\n', encoding="utf-8")
            with self.assertRaises(shaders.ShaderError):
                shaders.compile_hlsl(inc_src, inc_file, "ps_5_0", "inc_ps")
            self.assertIn("helper", inc_file.read_text(encoding="utf-8"))
            with self.assertRaises(shaders.ShaderError):
                shaders.compile_hlsl(inc_src, tmp / "inc_ok.c", "ps_5_0", "inc_ps", depfile=inc_file)
            self.assertIn("helper", inc_file.read_text(encoding="utf-8"))

    def test_compiler_cache_readonly_check_damage_repair_and_recipe_isolation(self):
        # Recipe isolation: flag-only change (P1 #2) and bison/flex version changes alter recipe_sha256 and cache_dir.
        base_spec = shaders._build_commands_spec(bootstrap.host())
        alt_spec = {**base_spec, "common_cc_flags": [*base_spec["common_cc_flags"], "-fno-strict-aliasing"]}
        if bootstrap.host() == "linux":
            base_tools = {"cc": "/usr/bin/cc", "bison": "/usr/bin/bison", "flex": "/usr/bin/flex",
                          "cc_ver": "cc 1.0", "bison_ver": "bison 3.8.2", "flex_ver": "flex 2.6.4"}
            r0 = shaders.compiler_recipe(host_name="linux", linux_tools=base_tools, build_spec=base_spec)
            r_flag = shaders.compiler_recipe(host_name="linux", linux_tools=base_tools, build_spec=alt_spec)
            r_bison = shaders.compiler_recipe(host_name="linux", linux_tools={**base_tools, "bison_ver": "bison 3.9.0"})
            r_flex = shaders.compiler_recipe(host_name="linux", linux_tools={**base_tools, "flex_ver": "flex 2.7.0"})
            self.assertNotEqual(r0["recipe_sha256"], r_flag["recipe_sha256"])
            self.assertNotEqual(r0["cache_dir"], r_flag["cache_dir"])
            self.assertNotEqual(r0["recipe_sha256"], r_bison["recipe_sha256"])
            self.assertNotEqual(r0["cache_dir"], r_bison["cache_dir"])
            self.assertNotEqual(r0["recipe_sha256"], r_flex["recipe_sha256"])
            self.assertNotEqual(r0["cache_dir"], r_flex["cache_dir"])
        else:
            r0 = shaders.compiler_recipe(host_name="windows", build_spec=base_spec)
            r_flag = shaders.compiler_recipe(host_name="windows", build_spec=alt_spec)
            self.assertNotEqual(r0["recipe_sha256"], r_flag["recipe_sha256"])
            self.assertNotEqual(r0["cache_dir"], r_flag["cache_dir"])

        # Isolated tools root (including a space in the path to exercise Windows/Linux space handling).
        with tempfile.TemporaryDirectory() as tmp_str:
            iso_tools = Path(tmp_str) / "tools with spaces"
            iso_tools.mkdir(parents=True)
            env = {**os.environ, "IMPOSSIBLE_TOOLS": str(iso_tools)}

            # Offline check on empty cache must fail AND leave directory completely untouched (zero lock files).
            before_empty = sorted(p.name for p in iso_tools.iterdir())
            res_empty = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "check-compiler"], env=env)
            self.assertNotEqual(res_empty.returncode, 0)
            after_empty = sorted(p.name for p in iso_tools.iterdir())
            self.assertEqual(before_empty, after_empty)

            # Seed verified pins into the isolated tools root by copying the already-verified machine cache.
            real_vkd3d = bootstrap.home(shaders._vkd3d_part())
            self.assertTrue(real_vkd3d.is_dir(), "run tools/bootstrap.py first")
            shutil.copytree(real_vkd3d, iso_tools / real_vkd3d.name, symlinks=True)
            if bootstrap.host() == "windows":
                for name in ("llvm-mingw", "winflexbison"):
                    real_p = bootstrap.home(shaders._host_part(name))
                    shutil.copytree(real_p, iso_tools / real_p.name, symlinks=True)

            # Cold build inside isolated tools root with spaces in path.
            res_build = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "ensure-compiler"], env=env, timeout=240)
            self.assertEqual(res_build.returncode, 0, res_build.stderr + res_build.stdout)
            built_exe = Path(res_build.stdout.strip())
            self.assertTrue(built_exe.is_file(), f"missing built compiler: {built_exe}")
            self.assertTrue(built_exe.resolve().is_relative_to(iso_tools.resolve()))

            # Offline check succeeds and creates no extra files.
            before_ok = sorted(p.name for p in iso_tools.iterdir())
            res_ok = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "check-compiler"], env=env)
            self.assertEqual(res_ok.returncode, 0, res_ok.stderr + res_ok.stdout)
            self.assertEqual(before_ok, sorted(p.name for p in iso_tools.iterdir()))

            # Damage cached compiler executable: offline check fails without modifying files, ensure-compiler repairs it.
            orig_bytes = built_exe.read_bytes()
            built_exe.write_bytes(b"damaged" + orig_bytes[7:])
            before_dmg = sorted(p.name for p in iso_tools.iterdir())
            res_dmg = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "check-compiler"], env=env)
            self.assertNotEqual(res_dmg.returncode, 0)
            self.assertIn("damaged", res_dmg.stderr)
            self.assertEqual(before_dmg, sorted(p.name for p in iso_tools.iterdir()))

            res_rep = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "ensure-compiler"], env=env, timeout=240)
            self.assertEqual(res_rep.returncode, 0, res_rep.stderr + res_rep.stdout)
            res_ok2 = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "check-compiler"], env=env)
            self.assertEqual(res_ok2.returncode, 0, res_ok2.stderr + res_ok2.stdout)

            # On Linux, dropping execute bit fails check-compiler and ensure-compiler repairs it (P2 #10).
            if bootstrap.host() != "windows":
                built_exe.chmod(0o644)
                res_noexec = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "check-compiler"], env=env)
                self.assertNotEqual(res_noexec.returncode, 0)
                self.assertIn("not executable", res_noexec.stderr)
                res_fix_exec = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "ensure-compiler"], env=env, timeout=240)
                self.assertEqual(res_fix_exec.returncode, 0, res_fix_exec.stderr + res_fix_exec.stdout)
                res_ok3 = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "check-compiler"], env=env)
                self.assertEqual(res_ok3.returncode, 0, res_ok3.stderr + res_ok3.stdout)

            # Tamper with a pinned vkd3d source file and remove cached compiler: ensure-compiler must REFUSE.
            shutil.rmtree(built_exe.parent)
            tampered_src = iso_tools / real_vkd3d.name / "libs/vkd3d-shader/dxbc.c"
            tampered_src.write_bytes(tampered_src.read_bytes() + b"\n/* tampered */\n")
            res_refuse = _run_kill_tree([sys.executable, "-B", str(ROOT / "tools/shaders.py"), "ensure-compiler"], env=env)
            self.assertNotEqual(res_refuse.returncode, 0)
            self.assertIn("vkd3d", res_refuse.stderr)
            self.assertFalse(built_exe.exists())

    @unittest.skipUnless(bootstrap.host() == "linux", "clean Linux non-GPU bootstrap check")
    def test_clean_linux_non_gpu_bootstrap_without_cc_bison_flex(self):
        # Verify cold --archives bootstrap AND a real hello-console build succeed on Linux with
        # cc, gcc, clang, bison, and flex completely absent from PATH (P2 #9).
        with tempfile.TemporaryDirectory() as tmp_str:
            tmp = Path(tmp_str)
            bin_dir = tmp / "clean_bin"
            bin_dir.mkdir()
            for tool in ("git", "sh", "dirname", "basename", "readlink", "env"):
                found = shutil.which(tool)
                if found:
                    os.symlink(found, bin_dir / tool)
            clean_path_env = {
                k: v for k, v in os.environ.items()
                if k.upper() not in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS",
                                     "CMAKE_TOOLCHAIN_FILE", "CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER")
            }
            clean_path_env["PATH"] = str(bin_dir)

            # Part 1: Cold --archives bootstrap in an isolated repo + empty tools root.
            mini_repo = tmp / "mini_sdk"
            (mini_repo / "tools").mkdir(parents=True)
            shutil.copy2(ROOT / "tools/bootstrap.py", mini_repo / "tools/bootstrap.py")
            shutil.copytree(ROOT / "fonts", mini_repo / "fonts")
            shutil.copytree(ROOT / "licenses", mini_repo / "licenses")
            archives = tmp / "archives"
            archives.mkdir()
            src_stage = tmp / "vk_stage" / "vkd3d-2.2"
            (src_stage / "programs/vkd3d-compiler").mkdir(parents=True)
            (src_stage / "programs/vkd3d-compiler/main.c").write_text("int main(void){return 0;}\n", encoding="utf-8")
            src_tar = archives / "vkd3d-2.2.tar.xz"
            with tarfile.open(src_tar, "w:xz") as tf:
                tf.add(src_stage, arcname="vkd3d-2.2")
            src_tree_sha = bootstrap.tree_sha256(src_stage)
            tool_stage = tmp / "tool_stage" / "dummy-1.0"
            tool_stage.mkdir(parents=True)
            (tool_stage / "probe.bin").write_bytes(b"ok")
            tool_tar = archives / "dummy-1.0.tar.xz"
            with tarfile.open(tool_tar, "w:xz") as tf:
                tf.add(tool_stage, arcname="dummy-1.0")
            manifest = {
                "linux": [{
                    "name": "dummy", "version": "1.0", "probe": "probe.bin",
                    "runs": {"probe.bin": bootstrap.sha256(tool_stage / "probe.bin")},
                    "url": "https://example.invalid/dummy-1.0.tar.xz",
                    "sha256": bootstrap.sha256(tool_tar),
                }],
                "windows": [],
                "sources": [{
                    "name": "vkd3d", "version": "2.2", "probe": "programs/vkd3d-compiler/main.c",
                    "extract": ["programs"],
                    "tree_sha256": src_tree_sha,
                    "url": "https://example.invalid/vkd3d-2.2.tar.xz",
                    "sha256": bootstrap.sha256(src_tar),
                }],
            }
            (mini_repo / "toolchain.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            cold_tools = tmp / "cold_tools"
            cold_env = {**clean_path_env, "IMPOSSIBLE_TOOLS": str(cold_tools)}
            res_cold = _run_kill_tree(
                [sys.executable, "-B", str(mini_repo / "tools/bootstrap.py"),
                 "--archives", str(archives), "--no-checkout"],
                env=cold_env, timeout=60,
            )
            self.assertEqual(res_cold.returncode, 0, res_cold.stderr + res_cold.stdout)
            res_chk = _run_kill_tree(
                [sys.executable, "-B", str(mini_repo / "tools/bootstrap.py"),
                 "--check", "--no-checkout"],
                env=cold_env, timeout=60,
            )
            self.assertEqual(res_chk.returncode, 0, res_chk.stderr + res_chk.stdout)

            # Part 2: Build a real hello-console program with host cc/bison/flex absent from PATH.
            part = {p["name"]: p for p in bootstrap.components()}
            src_part = {p["name"]: p for p in bootstrap.sources()}
            cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
            ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])
            llvm_dir = str(bootstrap.home(part["llvm-mingw"]))
            runtimes_dir = str(bootstrap.home(src_part["llvm-runtimes"]))
            hello_src = tmp / "hello_app"
            hello_src.mkdir()
            (hello_src / "main.c").write_text(
                '#include <impossible/base.h>\nint im_main(void) { return 0; }\n', encoding="utf-8"
            )
            (hello_src / "CMakeLists.txt").write_text(
                f'cmake_minimum_required(VERSION 3.25)\n'
                f'project(hello_clean LANGUAGES C)\n'
                f'include("{ROOT.as_posix()}/cmake/ImpossibleSDK.cmake")\n'
                f'impossible_add_program(hello_clean CONSOLE TIER 0 SOURCES main.c)\n',
                encoding="utf-8",
            )
            hello_bld = tmp / "hello_build"
            r_cfg = _run_kill_tree([
                cmake_exe, "-S", str(hello_src), "-B", str(hello_bld), "-G", "Ninja",
                f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                f"-DIMPOSSIBLE_LLVM={llvm_dir}",
                f"-DIMPOSSIBLE_LLVM_RUNTIMES={runtimes_dir}",
                f"-DPython3_EXECUTABLE={sys.executable}",
                "-DCMAKE_BUILD_TYPE=Release",
            ], env=clean_path_env, timeout=180)
            self.assertEqual(r_cfg.returncode, 0, r_cfg.stderr + r_cfg.stdout)
            r_bld = _run_kill_tree([cmake_exe, "--build", str(hello_bld), "--target", "hello_clean"], env=clean_path_env, timeout=180)
            self.assertEqual(r_bld.returncode, 0, r_bld.stderr + r_bld.stdout)
            self.assertTrue((hello_bld / "hello_clean.exe").is_file())

    def test_cmake_impossible_add_shader_reproducibility_depfile_and_warp(self):
        part = {p["name"]: p for p in bootstrap.components()}
        src_part = {p["name"]: p for p in bootstrap.sources()}
        cmake_exe = str(bootstrap.home(part["cmake"]) / part["cmake"]["probe"])
        ninja_exe = str(bootstrap.home(part["ninja"]) / part["ninja"]["probe"])
        llvm_dir = str(bootstrap.home(part["llvm-mingw"]))
        runtimes_dir = str(bootstrap.home(src_part["llvm-runtimes"]))

        with tempfile.TemporaryDirectory() as tmp_str:
            tmp = Path(tmp_str)
            # Include an accented directory name to exercise wide Windows UTF-16/UTF-8 path round-trip (P2 #6).
            proj = tmp / "shader_app_caf\u00e9"
            (proj / "shaders" / "effects").mkdir(parents=True)

            # Initially ONLY shaders/color.hlsli exists; shaders/effects/pass.hlsli includes "color.hlsli"
            # and falls back to shaders/color.hlsli. Later we add shaders/effects/color.hlsli to test shadowing (P1 #1).
            # Inactive #if 0 branch includes a nonexistent file (must be ignored).
            (proj / "shaders" / "color.hlsli").write_text(
                "float4 pick_color() { return float4(0.0, 0.0, 1.0, 1.0); }\n",
                encoding="utf-8", newline="\n",
            )
            (proj / "shaders" / "effects" / "pass.hlsli").write_text(
                '#include "color.hlsli"\n'
                "#if 0\n"
                '#include "does_not_exist.hlsli"\n'
                "#endif\n",
                encoding="utf-8", newline="\n",
            )
            # Exercise CMake truthy-name edge cases ENTRY OFF and SYMBOL OFF (P2 #8).
            (proj / "shaders" / "off_vs.hlsl").write_text(
                CANONICAL_VS.replace("VSOut main(", "VSOut OFF(")
                + "\nVSOut main(VSIn i) { VSOut o; o.pos = float4(0,0,0,1); o.uv = i.uv; return o; }\n",
                encoding="utf-8", newline="\n",
            )
            (proj / "shaders" / "quad_vs.hlsl").write_text(
                CANONICAL_VS.replace("VSOut main(", "VSOut vs_entry("),
                encoding="utf-8", newline="\n",
            )
            (proj / "shaders" / "quad_ps.hlsl").write_text(
                '#include "effects/pass.hlsli"\n'
                "struct PSIn { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
                "float4 main(PSIn i) : SV_TARGET { return pick_color(); }\n",
                encoding="utf-8", newline="\n",
            )
            (proj / "main.c").write_text(
                '#include <impossible/base.h>\n'
                'extern const unsigned char quad_vs_bytes[];\n'
                'extern const unsigned int quad_vs_bytes_size;\n'
                'extern const unsigned char quad_ps_bytes[];\n'
                'extern const unsigned int quad_ps_bytes_size;\n'
                'extern const unsigned char OFF[];\n'
                'extern const unsigned int OFF_size;\n'
                'int im_main(void) {\n'
                '    return (quad_vs_bytes_size > 32u && quad_ps_bytes_size > 32u && OFF_size == quad_vs_bytes_size\n'
                '            && quad_vs_bytes[0] == \'D\' && quad_ps_bytes[0] == \'D\') ? 0 : 1;\n'
                '}\n',
                encoding="utf-8", newline="\n",
            )
            (proj / "warp_probe.c").write_text(
                '#define COBJMACROS\n'
                '#include <d3d11.h>\n'
                'extern const unsigned char quad_vs_bytes[];\n'
                'extern const unsigned int quad_vs_bytes_size;\n'
                'extern const unsigned char quad_ps_bytes[];\n'
                'extern const unsigned int quad_ps_bytes_size;\n'
                'int main(void) {\n'
                '    D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0;\n'
                '    D3D_FEATURE_LEVEL got = 0;\n'
                '    ID3D11Device *dev = NULL;\n'
                '    ID3D11DeviceContext *ctx = NULL;\n'
                '    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, &want, 1, D3D11_SDK_VERSION, &dev, &got, &ctx);\n'
                '    if (FAILED(hr)) return 10;\n'
                '    if (got != D3D_FEATURE_LEVEL_11_0) { ID3D11DeviceContext_Release(ctx); ID3D11Device_Release(dev); return 11; }\n'
                '    ID3D11VertexShader *vs = NULL;\n'
                '    ID3D11PixelShader *ps = NULL;\n'
                '    HRESULT hvs = ID3D11Device_CreateVertexShader(dev, quad_vs_bytes, quad_vs_bytes_size, NULL, &vs);\n'
                '    HRESULT hps = ID3D11Device_CreatePixelShader(dev, quad_ps_bytes, quad_ps_bytes_size, NULL, &ps);\n'
                '    if (vs) ID3D11VertexShader_Release(vs);\n'
                '    if (ps) ID3D11PixelShader_Release(ps);\n'
                '    ID3D11DeviceContext_Release(ctx);\n'
                '    ID3D11Device_Release(dev);\n'
                '    if (hvs != S_OK) return 12;\n'
                '    if (hps != S_OK) return 13;\n'
                '    return 0;\n'
                '}\n',
                encoding="utf-8", newline="\n",
            )
            (proj / "CMakeLists.txt").write_text(
                f'cmake_minimum_required(VERSION 3.25)\n'
                f'project(shader_app LANGUAGES C)\n'
                f'include("{ROOT.as_posix()}/cmake/ImpossibleSDK.cmake")\n'
                f'impossible_add_program(shader_ship CONSOLE TIER 0 SOURCES main.c)\n'
                f'impossible_add_shader(shader_ship SOURCE shaders/quad_vs.hlsl PROFILE vs_5_0 SYMBOL quad_vs_bytes ENTRY vs_entry)\n'
                f'impossible_add_shader(shader_ship SOURCE shaders/quad_ps.hlsl PROFILE ps_5_0 SYMBOL quad_ps_bytes)\n'
                f'impossible_add_shader(shader_ship SOURCE shaders/off_vs.hlsl PROFILE vs_5_0 SYMBOL OFF ENTRY OFF)\n',
                encoding="utf-8", newline="\n",
            )

            clean_env = {k: v for k, v in os.environ.items()
                         if k.upper() not in ("CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS",
                                              "CMAKE_TOOLCHAIN_FILE", "CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER")}

            def configure_and_build(bdir, target):
                cfg = _run_kill_tree([
                    cmake_exe, "-S", str(proj), "-B", str(bdir), "-G", "Ninja",
                    f"-DCMAKE_MAKE_PROGRAM={ninja_exe}",
                    f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/toolchain.cmake'}",
                    f"-DIMPOSSIBLE_LLVM={llvm_dir}",
                    f"-DIMPOSSIBLE_LLVM_RUNTIMES={runtimes_dir}",
                    f"-DPython3_EXECUTABLE={sys.executable}",
                    "-DCMAKE_BUILD_TYPE=Release",
                ], env=clean_env, timeout=240)
                self.assertEqual(cfg.returncode, 0, cfg.stderr + cfg.stdout)
                bld = _run_kill_tree([cmake_exe, "--build", str(bdir), "--target", target], env=clean_env, timeout=240)
                return bld

            b1 = tmp / "build_a"
            b2 = tmp / "build_b"
            r1 = configure_and_build(b1, "shader_ship")
            self.assertEqual(r1.returncode, 0, r1.stderr + r1.stdout)
            r2 = configure_and_build(b2, "shader_ship")
            self.assertEqual(r2.returncode, 0, r2.stderr + r2.stdout)

            # Reproducibility across two independent build directories (.c and .o identical).
            for sym in ("quad_vs_bytes", "quad_ps_bytes"):
                c1 = (b1 / "generated/shaders/shader_ship" / f"{sym}.c").read_bytes()
                c2 = (b2 / "generated/shaders/shader_ship" / f"{sym}.c").read_bytes()
                self.assertEqual(c1, c2, f"{sym}.c differed across independent builds")

            # Verify build/objects.json records both shader objects with source and matching SHA-256.
            objs1 = json.loads((b1 / "objects.json").read_text(encoding="utf-8"))["objects"]
            objs2 = json.loads((b2 / "objects.json").read_text(encoding="utf-8"))["objects"]
            for sym in ("quad_vs_bytes", "quad_ps_bytes"):
                e1 = next((v for v in objs1 if v.get("source") == f"build/generated/shaders/shader_ship/{sym}.c"), None)
                e2 = next((v for v in objs2 if v.get("source") == f"build/generated/shaders/shader_ship/{sym}.c"), None)
                self.assertIsNotNone(e1, f"{sym}.c not recorded in build_a/objects.json")
                self.assertIsNotNone(e2, f"{sym}.c not recorded in build_b/objects.json")
                self.assertEqual(e1["sha256"], e2["sha256"], f"{sym}.o sha256 differed across builds")

            # Verify ENTRY OFF compiled OFF() (identical bytecode to quad_vs_bytes), not main() (P2 #8).
            vs_bytes_off = _parse_c_bytes((b1 / "generated/shaders/shader_ship/OFF.c").read_text(encoding="utf-8"), "OFF")
            vs_bytes_ref = _parse_c_bytes((b1 / "generated/shaders/shader_ship/quad_vs_bytes.c").read_text(encoding="utf-8"), "quad_vs_bytes")
            self.assertEqual(vs_bytes_off, vs_bytes_ref, "ENTRY OFF compiled wrong entry point")

            # Shadowing include creation test (P1 #1): create shaders/effects/color.hlsli beside pass.hlsli.
            # Incremental build must pick up the new shadowing file and match a clean build byte for byte.
            ps_c_fallback = (b1 / "generated/shaders/shader_ship/quad_ps_bytes.c").read_bytes()
            exe_fallback = (b1 / "shader_ship.exe").read_bytes()
            (proj / "shaders" / "effects" / "color.hlsli").write_text(
                "float4 pick_color() { return float4(1.0, 0.0, 0.0, 1.0); }\n",
                encoding="utf-8", newline="\n",
            )
            r_shadow = _run_kill_tree([cmake_exe, "--build", str(b1), "--target", "shader_ship"], env=clean_env, timeout=180)
            self.assertEqual(r_shadow.returncode, 0, r_shadow.stderr + r_shadow.stdout)
            ps_c_shadow = (b1 / "generated/shaders/shader_ship/quad_ps_bytes.c").read_bytes()
            exe_shadow = (b1 / "shader_ship.exe").read_bytes()
            self.assertNotEqual(ps_c_fallback, ps_c_shadow, "creating shadowing include did not regenerate quad_ps_bytes.c")
            self.assertNotEqual(exe_fallback, exe_shadow, "creating shadowing include did not relink shader_ship.exe")
            b_clean_shadow = tmp / "build_clean_shadow"
            r_cs = configure_and_build(b_clean_shadow, "shader_ship")
            self.assertEqual(r_cs.returncode, 0, r_cs.stderr + r_cs.stdout)
            self.assertEqual(ps_c_shadow, (b_clean_shadow / "generated/shaders/shader_ship/quad_ps_bytes.c").read_bytes())

            # Incremental edit of the winning nested include (effects/color.hlsli).
            ps_c_before = ps_c_shadow
            exe_before = exe_shadow
            (proj / "shaders" / "effects" / "color.hlsli").write_text(
                "float4 pick_color() { return float4(0.25, 0.75, 0.5, 1.0); }\n",
                encoding="utf-8", newline="\n",
            )
            r_inc = _run_kill_tree([cmake_exe, "--build", str(b1), "--target", "shader_ship"], env=clean_env, timeout=180)
            self.assertEqual(r_inc.returncode, 0, r_inc.stderr + r_inc.stdout)
            ps_c_after = (b1 / "generated/shaders/shader_ship/quad_ps_bytes.c").read_bytes()
            exe_after = (b1 / "shader_ship.exe").read_bytes()
            self.assertNotEqual(ps_c_before, ps_c_after, "nested include edit did not regenerate quad_ps_bytes.c")
            self.assertNotEqual(exe_before, exe_after, "nested include edit did not update linked shader_ship.exe")

            # Symlink retargeting test (P1 #1, on Linux): retarget symlink without touching old target.
            if bootstrap.host() != "windows":
                sym_a = proj / "shaders" / "effects" / "sym_a.hlsli"
                sym_b = proj / "shaders" / "effects" / "sym_b.hlsli"
                sym_a.write_text("float4 pick_color() { return float4(0.1, 0.2, 0.3, 1.0); }\n", encoding="utf-8")
                sym_b.write_text("float4 pick_color() { return float4(0.9, 0.8, 0.7, 1.0); }\n", encoding="utf-8")
                color_path = proj / "shaders" / "effects" / "color.hlsli"
                color_path.unlink()
                os.symlink(sym_a.name, color_path)
                r_sym1 = _run_kill_tree([cmake_exe, "--build", str(b1), "--target", "shader_ship"], env=clean_env, timeout=180)
                self.assertEqual(r_sym1.returncode, 0, r_sym1.stderr + r_sym1.stdout)
                ps_sym1 = (b1 / "generated/shaders/shader_ship/quad_ps_bytes.c").read_bytes()
                color_path.unlink()
                os.symlink(sym_b.name, color_path)
                r_sym2 = _run_kill_tree([cmake_exe, "--build", str(b1), "--target", "shader_ship"], env=clean_env, timeout=180)
                self.assertEqual(r_sym2.returncode, 0, r_sym2.stderr + r_sym2.stdout)
                ps_sym2 = (b1 / "generated/shaders/shader_ship/quad_ps_bytes.c").read_bytes()
                self.assertNotEqual(ps_sym1, ps_sym2, "retargeting symlink include did not regenerate quad_ps_bytes.c")
                b_clean_sym = tmp / "build_clean_sym"
                r_csym = configure_and_build(b_clean_sym, "shader_ship")
                self.assertEqual(r_csym.returncode, 0, r_csym.stderr + r_csym.stdout)
                self.assertEqual(ps_sym2, (b_clean_sym / "generated/shaders/shader_ship/quad_ps_bytes.c").read_bytes())
                color_path.unlink()
                color_path.write_text("float4 pick_color() { return float4(0.25, 0.75, 0.5, 1.0); }\n", encoding="utf-8")

            # Failed recompile followed by successful retry.
            (proj / "shaders" / "effects" / "color.hlsli").write_text(
                "float4 pick_color() { return SYNTAX_ERROR; }\n",
                encoding="utf-8", newline="\n",
            )
            r_fail = _run_kill_tree([cmake_exe, "--build", str(b1), "--target", "shader_ship"], env=clean_env, timeout=180)
            self.assertNotEqual(r_fail.returncode, 0)
            (proj / "shaders" / "effects" / "color.hlsli").write_text(
                "float4 pick_color() { return float4(0.5, 0.5, 0.5, 1.0); }\n",
                encoding="utf-8", newline="\n",
            )
            r_retry = _run_kill_tree([cmake_exe, "--build", str(b1), "--target", "shader_ship"], env=clean_env, timeout=180)
            self.assertEqual(r_retry.returncode, 0, r_retry.stderr + r_retry.stdout)

            # Execute shipping program and WARP D3D11CreateDevice(FL 11_0) probe when Windows host is available.
            if _windows_host_available():
                r_ship = _run_kill_tree([str(b1 / "shader_ship.exe")], timeout=30)
                self.assertEqual(r_ship.returncode, 0, r_ship.stderr + r_ship.stdout)
                cc_exe = Path(llvm_dir) / ("bin/x86_64-w64-mingw32-clang.exe" if os.name == "nt" else "bin/x86_64-w64-mingw32-clang")
                warp_exe = b1 / "shader_warp.exe"
                r_warp_bld = _run_kill_tree([
                    str(cc_exe), "-O2",
                    str(proj / "warp_probe.c"),
                    str(b1 / "generated/shaders/shader_ship/quad_vs_bytes.c"),
                    str(b1 / "generated/shaders/shader_ship/quad_ps_bytes.c"),
                    "-ld3d11", "-o", str(warp_exe),
                ], env=clean_env, timeout=120)
                self.assertEqual(r_warp_bld.returncode, 0, r_warp_bld.stderr + r_warp_bld.stdout)
                r_warp = _run_kill_tree([str(warp_exe)], timeout=30)
                self.assertEqual(r_warp.returncode, 0, f"WARP shader creation failed rc={r_warp.returncode}: {r_warp.stderr}{r_warp.stdout}")


if __name__ == "__main__":
    unittest.main()
