"""Pinned toolchain and runtime source bootstrap, verification, and recovery (tools/bootstrap.py)."""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap

EXPECTED_RUNTIME_ROOTS = {"cmake", "libcxx", "libcxxabi", "libunwind", "runtimes"}


def _make_runtime_tarball(work_dir, archive_path, version_marker="v1"):
    """Create a synthetic llvm-project tarball with the 5 allowed folders plus excluded siblings."""
    stage = work_dir / f"src_{version_marker}"
    top = stage / "llvm-project-test.src"
    files = {
        "libcxx/CMakeLists.txt": f"# libcxx {version_marker}\n",
        "libcxx/src/vector.cpp": f"int libcxx_sym_{version_marker}(void) {{ return 1; }}\n",
        "libcxx/include/__config": f"#define TEST_VER_{version_marker} 1\n",
        "libcxxabi/CMakeLists.txt": f"# libcxxabi {version_marker}\n",
        "libunwind/CMakeLists.txt": f"# libunwind {version_marker}\n",
        "runtimes/CMakeLists.txt": f"# runtimes {version_marker}\n",
        "runtimes/cmake/Modules/HandleOutOfTreeLLVM.cmake": "# mod\n",
        "cmake/Modules/CMakePolicy.cmake": "# policy\n",
        # Excluded siblings that must never be extracted:
        "libcxx-extra/README.txt": "must not be extracted\n",
        "clang/CMakeLists.txt": "must not be extracted\n",
    }
    for rel, content in files.items():
        p = top / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8", newline="\n")

    # Compute expected tree_sha256 over the 5 allowed folders only.
    expected_tree = work_dir / f"expected_{version_marker}"
    for rel, content in files.items():
        if rel.split("/", 1)[0] in EXPECTED_RUNTIME_ROOTS:
            p = expected_tree / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8", newline="\n")
    tree_hash = bootstrap.tree_sha256(expected_tree)

    with tarfile.open(archive_path, "w:xz") as tf:
        tf.add(top, arcname="llvm-project-test.src")
    arc_hash = hashlib.sha256(archive_path.read_bytes()).hexdigest()
    return arc_hash, tree_hash


def _make_host_tool_zip(archive_path, tool_bytes=b"pinned-tool", support_bytes=b"clean-support"):
    with zipfile.ZipFile(archive_path, "w") as zf:
        zf.writestr("demo-1/bin/demo", tool_bytes)
        zf.writestr("demo-1/share/module.cmake", support_bytes)
    arc_hash = hashlib.sha256(archive_path.read_bytes()).hexdigest()
    tool_hash = hashlib.sha256(tool_bytes).hexdigest()
    return arc_hash, tool_hash


class EnsureLlvm(unittest.TestCase):
    """The host compiler of last resort that tests and check_control.py fall back to."""

    def test_it_names_the_installed_pin_and_refuses_a_missing_one(self):
        part = next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(bootstrap, "tools_root", lambda: Path(tmp)):
            with self.assertRaisesRegex(FileNotFoundError, "run python tools/bootstrap.py"):
                bootstrap.ensure_llvm()
            probe = bootstrap.home(part) / part["probe"]
            probe.parent.mkdir(parents=True)
            probe.write_bytes(b"")
            self.assertEqual(bootstrap.ensure_llvm(), bootstrap.home(part))

    def test_its_callers_reach_it(self):
        for rel in ("tests/test_ui.py", "tools/check_control.py"):
            self.assertIn("ensure_llvm()", (ROOT / rel).read_text(encoding="utf-8"), rel)


class BootstrapTest(unittest.TestCase):
    def _make_repo(self, tmp, manifest):
        repo = tmp / "repo"
        (repo / ".git").mkdir(parents=True)
        (repo / "tools").mkdir(parents=True)
        shutil.copy2(ROOT / "tools/bootstrap.py", repo / "tools/bootstrap.py")
        shutil.copytree(ROOT / "fonts", repo / "fonts")
        shutil.copytree(ROOT / "licenses", repo / "licenses")
        (repo / "toolchain.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        return repo

    def _run(self, repo, tools_dir, *args):
        env = {**os.environ, "IMPOSSIBLE_TOOLS": str(tools_dir)}
        return subprocess.run(
            [sys.executable, str(repo / "tools/bootstrap.py"), *args],
            env=env, capture_output=True, text=True, timeout=120,
        )

    def test_selective_extraction_warm_offline_and_checkout_recovery(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            arc_dir = tmp / "archives"
            arc_dir.mkdir()
            arc = arc_dir / "llvm-test.tar.xz"
            arc_sha, tree_sha = _make_runtime_tarball(tmp, arc, "v1")
            manifest = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree_sha,
                    "url": "http://127.0.0.1:1/llvm-test.tar.xz",
                    "sha256": arc_sha,
                }],
            }
            repo = self._make_repo(tmp, manifest)
            tools_dir = tmp / "tools"

            # Cold install from local archive.
            res = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertEqual(res.returncode, 0, res.stderr)
            checkout = repo / "build/llvm-runtimes"
            self.assertEqual({p.name for p in checkout.iterdir() if p.name != bootstrap.PIN_RECEIPT}, EXPECTED_RUNTIME_ROOTS)
            self.assertFalse((checkout / "libcxx-extra").exists())
            self.assertFalse((checkout / "clang").exists())
            chk = self._run(repo, tools_dir, "--check")
            self.assertEqual(chk.returncode, 0, chk.stderr)

            # Warm offline run: remove archive completely (URL is unreachable 127.0.0.1:1).
            arc.unlink()
            res2 = self._run(repo, tools_dir)
            self.assertEqual(res2.returncode, 0, res2.stderr)
            self.assertNotIn("downloading", res2.stdout)

            # Deleting only the checkout mirror recovers offline from the verified cache.
            shutil.rmtree(checkout)
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            res3 = self._run(repo, tools_dir)
            self.assertEqual(res3.returncode, 0, res3.stderr)
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)

    def test_cold_bad_archive_refused_without_publishing(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            arc_dir = tmp / "archives"
            arc_dir.mkdir()
            arc = arc_dir / "llvm-test.tar.xz"
            arc_sha, tree_sha = _make_runtime_tarball(tmp, arc, "v1")
            arc.write_bytes(arc.read_bytes() + b"corrupt")
            manifest = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree_sha,
                    "url": "http://127.0.0.1:1/llvm-test.tar.xz",
                    "sha256": arc_sha,
                }],
            }
            repo = self._make_repo(tmp, manifest)
            tools_dir = tmp / "tools"

            res = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("sha256 is", res.stderr)
            self.assertFalse((tools_dir / f"llvm-runtimes-23.1.2-{arc_sha[:8]}").exists())
            self.assertFalse((repo / "build/llvm-runtimes").exists())

    def test_source_tampering_and_cache_corruption_recovery(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            arc_dir = tmp / "archives"
            arc_dir.mkdir()
            arc = arc_dir / "llvm-test.tar.xz"
            arc_sha, tree_sha = _make_runtime_tarball(tmp, arc, "v1")
            manifest = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree_sha,
                    "url": "http://127.0.0.1:1/llvm-test.tar.xz",
                    "sha256": arc_sha,
                }],
            }
            repo = self._make_repo(tmp, manifest)
            tools_dir = tmp / "tools"
            self.assertEqual(self._run(repo, tools_dir, "--archives", str(arc_dir)).returncode, 0)

            checkout = repo / "build/llvm-runtimes"
            cache = tools_dir / f"llvm-runtimes-23.1.2-{arc_sha[:8]}"

            # 1. Modified .cpp in checkout fails --check (preserve exact LF bytes on Windows).
            cpp = checkout / "libcxx/src/vector.cpp"
            orig_cpp = cpp.read_bytes()
            cpp.write_bytes(b"int tampered(void) { return 0; }\n")
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            cpp.write_bytes(orig_cpp)
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)

            # 2. Missing header in checkout fails --check.
            hdr = checkout / "libcxx/include/__config"
            orig_hdr = hdr.read_bytes()
            hdr.unlink()
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            hdr.write_bytes(orig_hdr)

            # 3. Added file in checkout fails --check.
            extra = checkout / "libcxx/extra.cpp"
            extra.write_text("// extra\n", encoding="utf-8")
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            extra.unlink()
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)

            # 4. Corrupted cache header fails --check, then normal bootstrap repairs cache from verified archive.
            (cache / "libcxx/include/__config").unlink()
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            repair = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertEqual(repair.returncode, 0, repair.stderr)
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)

    def test_changed_pin_preserving_8char_prefix_and_legacy_host_migration(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            arc_dir = tmp / "archives"
            arc_dir.mkdir()
            tool_zip = arc_dir / "demo.zip"
            tool_sha, exe_sha = _make_host_tool_zip(tool_zip)
            src_tar = arc_dir / "llvm-test.tar.xz"
            src_sha, tree_sha = _make_runtime_tarball(tmp, src_tar, "v1")
            host_key = bootstrap.host()
            host_part = {
                "name": "demo",
                "version": "1.0",
                "probe": "bin/demo",
                "runs": {"bin/demo": exe_sha},
                "url": "http://127.0.0.1:1/demo.zip",
                "sha256": tool_sha,
            }
            manifest = {
                "windows": [host_part] if host_key == "windows" else [],
                "linux": [host_part] if host_key == "linux" else [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree_sha,
                    "url": "http://127.0.0.1:1/llvm-test.tar.xz",
                    "sha256": src_sha,
                }],
            }
            repo = self._make_repo(tmp, manifest)
            tools_dir = tmp / "tools"

            # Legacy host install: matching runs executable, modified non-runs file, NO .bootstrap-pin.json.
            legacy_dir = tools_dir / f"demo-1.0-{tool_sha[:8]}"
            (legacy_dir / "bin").mkdir(parents=True)
            (legacy_dir / "share").mkdir(parents=True)
            (legacy_dir / "bin/demo").write_bytes(b"pinned-tool")
            (legacy_dir / "share/module.cmake").write_bytes(b"tampered-support")
            chk_legacy = self._run(repo, tools_dir, "--check")
            self.assertNotEqual(chk_legacy.returncode, 0)
            self.assertFalse((legacy_dir / bootstrap.PIN_RECEIPT).exists(), "--check must never write a receipt")

            # Normal bootstrap replaces legacy install via staged reinstall (fixing the tampered non-runs file).
            res = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual((legacy_dir / "share/module.cmake").read_bytes(), b"clean-support")
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)

            # Mutate host sha256 while preserving its first 8 hex chars -> --check must fail.
            mut_host_sha = tool_sha[:8] + ("0" if tool_sha[8] != "0" else "1") + tool_sha[9:]
            m_host = json.loads((repo / "toolchain.json").read_text(encoding="utf-8"))
            m_host[host_key][0]["sha256"] = mut_host_sha
            (repo / "toolchain.json").write_text(json.dumps(m_host), encoding="utf-8")
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)

            # Restore host sha256, mutate source sha256 preserving first 8 hex chars -> --check must fail.
            mut_src_sha = src_sha[:8] + ("0" if src_sha[8] != "0" else "1") + src_sha[9:]
            m_src = json.loads(json.dumps(manifest))
            m_src["sources"][0]["sha256"] = mut_src_sha
            (repo / "toolchain.json").write_text(json.dumps(m_src), encoding="utf-8")
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)

    def test_pin_upgrade_and_interrupted_checkout_recovery(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            arc_dir = tmp / "archives"
            arc_dir.mkdir()
            arc1 = arc_dir / "llvm-v1.tar.xz"
            arc2 = arc_dir / "llvm-v2.tar.xz"
            sha1, tree1 = _make_runtime_tarball(tmp, arc1, "v1")
            sha2, tree2 = _make_runtime_tarball(tmp, arc2, "v2")
            manifest = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree1,
                    "url": "http://127.0.0.1:1/llvm-v1.tar.xz",
                    "sha256": sha1,
                }],
            }
            repo = self._make_repo(tmp, manifest)
            tools_dir = tmp / "tools"
            self.assertEqual(self._run(repo, tools_dir, "--archives", str(arc_dir)).returncode, 0)

            # Upgrade pin to v2 -> stale v1 checkout is replaced atomically.
            manifest["sources"][0].update({"url": "http://127.0.0.1:1/llvm-v2.tar.xz", "sha256": sha2, "tree_sha256": tree2})
            (repo / "toolchain.json").write_text(json.dumps(manifest), encoding="utf-8")
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            up = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertEqual(up.returncode, 0, up.stderr)
            self.assertIn("v2", (repo / "build/llvm-runtimes/libcxx/CMakeLists.txt").read_text(encoding="utf-8"))
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)

            # Seed interrupted replacement state (public checkout absent, abandoned stage + old dirs present).
            checkout = repo / "build/llvm-runtimes"
            old_dir = repo / "build/.llvm-runtimes-old-99999-deadbeef"
            stage_dir = repo / "build/.llvm-runtimes-stage-99999-cafebabe"
            checkout.rename(old_dir)
            stage_dir.mkdir()
            (stage_dir / "partial.txt").write_text("partial\n", encoding="utf-8")
            arc2.unlink()

            # Offline retry publishes verified tree and cleans up both abandoned directories.
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            rec = self._run(repo, tools_dir)
            self.assertEqual(rec.returncode, 0, rec.stderr)
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            self.assertFalse(old_dir.exists())
            self.assertFalse(stage_dir.exists())

    def test_failed_replace_preserves_existing_target_and_retries(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            target = tmp / "llvm-runtimes"
            target.mkdir()
            (target / "marker.txt").write_text("existing-v1\n", encoding="utf-8")

            stage1 = tmp / ".llvm-runtimes-stage-1"
            stage1.mkdir()
            (stage1 / "marker.txt").write_text("new-v2\n", encoding="utf-8")

            with mock.patch.object(bootstrap, "_rename_with_retry", side_effect=PermissionError("locked")):
                with self.assertRaisesRegex(ValueError, "could not replace"):
                    bootstrap._publish_staged_locked(stage1, target)
            self.assertEqual((target / "marker.txt").read_text(encoding="utf-8"), "existing-v1\n")
            self.assertFalse(stage1.exists())

            stage2 = tmp / ".llvm-runtimes-stage-2"
            stage2.mkdir()
            (stage2 / "marker.txt").write_text("new-v2\n", encoding="utf-8")
            bootstrap._publish_staged_locked(stage2, target)
            self.assertEqual((target / "marker.txt").read_text(encoding="utf-8"), "new-v2\n")
            self.assertFalse(stage2.exists())

    def test_publish_rollback_restores_target_when_second_rename_fails(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            target = tmp / "llvm-runtimes"
            target.mkdir()
            (target / "marker.txt").write_text("existing-v1\n", encoding="utf-8")
            stage = tmp / ".llvm-runtimes-stage-fail"
            stage.mkdir()
            (stage / "marker.txt").write_text("new-v2\n", encoding="utf-8")

            real_rename = bootstrap._rename_with_retry
            calls = {"n": 0}

            def fail_second(src, dst):
                calls["n"] += 1
                if calls["n"] == 2:
                    raise PermissionError("second rename locked")
                return real_rename(src, dst)

            with mock.patch.object(bootstrap, "_rename_with_retry", side_effect=fail_second):
                with self.assertRaisesRegex(ValueError, "could not publish"):
                    bootstrap._publish_staged_locked(stage, target)

            self.assertEqual(calls["n"], 3, "expected target->old, failed stage->target, and rollback old->target")
            self.assertEqual((target / "marker.txt").read_text(encoding="utf-8"), "existing-v1\n")
            self.assertFalse(stage.exists())
            self.assertEqual(list(tmp.glob(".llvm-runtimes-old-*")), [])

    def test_manifest_schema_path_traversal_and_unsafe_zip_refused(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            tools_dir = tmp / "tools"
            victim = tmp / "victim"
            victim.mkdir()
            (victim / "keep.txt").write_text("important\n", encoding="utf-8")

            # 1. Source name with parent traversal is refused before touching victim.
            bad_name = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "../../victim",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx"],
                    "tree_sha256": "0" * 64,
                    "url": "http://127.0.0.1:1/x.tar.xz",
                    "sha256": "0" * 64,
                }],
            }
            repo = self._make_repo(tmp, bad_name)
            res = self._run(repo, tools_dir)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("invalid source name", res.stderr)
            self.assertTrue((victim / "keep.txt").is_file())

            # 2. Missing tree_sha256 fails both normal and --check modes.
            no_tree = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx"],
                    "url": "http://127.0.0.1:1/x.tar.xz",
                    "sha256": "0" * 64,
                }],
            }
            (repo / "toolchain.json").write_text(json.dumps(no_tree), encoding="utf-8")
            self.assertNotEqual(self._run(repo, tools_dir, "--check", "--no-checkout").returncode, 0)
            self.assertNotEqual(self._run(repo, tools_dir, "--no-checkout").returncode, 0)

            # 3. Missing sources list fails --check.
            (repo / "toolchain.json").write_text(json.dumps({"windows": [], "linux": []}), encoding="utf-8")
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)

            # 4. Reserved build output name (e.g. "linux") is refused without touching build/linux.
            build_linux = repo / "build/linux"
            build_linux.mkdir(parents=True, exist_ok=True)
            (build_linux / "output.exe").write_bytes(b"exe")
            bad_reserved = json.loads(json.dumps(bad_name))
            bad_reserved["sources"][0]["name"] = "linux"
            (repo / "toolchain.json").write_text(json.dumps(bad_reserved), encoding="utf-8")
            res_res = self._run(repo, tools_dir)
            self.assertNotEqual(res_res.returncode, 0)
            self.assertIn("reserved build directory", res_res.stderr)
            self.assertTrue((build_linux / "output.exe").is_file())

            # 5. Malformed URL without slash or scheme fails cleanly (no IndexError).
            bad_url = json.loads(json.dumps(bad_name))
            bad_url["sources"][0]["name"] = "llvm-runtimes"
            bad_url["sources"][0]["url"] = "not-a-url"
            (repo / "toolchain.json").write_text(json.dumps(bad_url), encoding="utf-8")
            res_url = self._run(repo, tools_dir)
            self.assertNotEqual(res_url.returncode, 0)
            self.assertIn("invalid llvm-runtimes url", res_url.stderr)
            self.assertNotIn("IndexError", res_url.stderr)

            # 6. Unowned non-empty checkout directory (even if it contains the probe file) is refused without deleting it.
            arc_dir = tmp / "unowned_arc"
            arc_dir.mkdir()
            arc = arc_dir / "llvm-test.tar.xz"
            arc_sha, tree_sha = _make_runtime_tarball(tmp, arc, "v1")
            good_manifest = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree_sha,
                    "url": "http://127.0.0.1:1/llvm-test.tar.xz?download=1",
                    "sha256": arc_sha,
                }],
            }
            (repo / "toolchain.json").write_text(json.dumps(good_manifest), encoding="utf-8")
            unowned = repo / "build/llvm-runtimes"
            (unowned / "libcxx").mkdir(parents=True, exist_ok=True)
            (unowned / "libcxx/CMakeLists.txt").write_text("# local developer edits\n", encoding="utf-8")
            (unowned / "user_file.txt").write_text("do-not-delete\n", encoding="utf-8")
            res_own = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertNotEqual(res_own.returncode, 0)
            self.assertIn("receipt", res_own.stderr)
            self.assertTrue((unowned / "user_file.txt").is_file())

            # 6b. Removing the unowned dir lets bootstrap succeed (also proving ?download=1 query URL resolves to llvm-test.tar.xz),
            # and removing only .bootstrap-pin.json from a verified checkout adopts it and rewrites the receipt.
            shutil.rmtree(unowned)
            res_ok = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertEqual(res_ok.returncode, 0, res_ok.stderr)
            (unowned / bootstrap.PIN_RECEIPT).unlink()
            res_adopt = self._run(repo, tools_dir)
            self.assertEqual(res_adopt.returncode, 0, res_adopt.stderr)
            self.assertTrue((unowned / bootstrap.PIN_RECEIPT).is_file())

            # 7. Unsafe ZIP member path is refused before writing outside extraction root.
            bad_zip = tmp / "bad.zip"
            with zipfile.ZipFile(bad_zip, "w") as zf:
                zf.writestr("../escape.txt", b"boom")
            with self.assertRaisesRegex(ValueError, "unsafe ZIP member path"):
                bootstrap._extract_zip_safe(bad_zip, tmp / "extract_out")
            self.assertFalse((tmp / "escape.txt").exists())

    def test_symlink_receipt_and_cache_lock_failure_refused(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            arc_dir = tmp / "archives"
            arc_dir.mkdir()
            arc = arc_dir / "llvm-test.tar.xz"
            arc_sha, tree_sha = _make_runtime_tarball(tmp, arc, "v1")
            manifest = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree_sha,
                    "url": "http://127.0.0.1:1/llvm-test.tar.xz",
                    "sha256": arc_sha,
                }],
            }
            repo = self._make_repo(tmp, manifest)
            tools_dir = tmp / "tools"
            self.assertEqual(self._run(repo, tools_dir, "--archives", str(arc_dir)).returncode, 0)
            checkout = repo / "build/llvm-runtimes"

            # 1. Symlink receipt checks (when symlinks are supported by the OS).
            outside_new = tmp / "outside_new.json"
            outside_existing = tmp / "outside_existing.json"
            outside_existing.write_text('{"name":"llvm-runtimes"}\n', encoding="utf-8")
            receipt = checkout / bootstrap.PIN_RECEIPT
            receipt.unlink()
            try:
                os.symlink(outside_new, receipt)
                symlinks_ok = True
            except OSError:
                symlinks_ok = False
            if symlinks_ok:
                # 1a. Dangling symlink receipt in verified checkout is refused by BOTH --check and normal sync.
                chk_dang = self._run(repo, tools_dir, "--check")
                self.assertNotEqual(chk_dang.returncode, 0)
                self.assertIn("symlink receipt", chk_dang.stderr)
                res_dang = self._run(repo, tools_dir)
                self.assertNotEqual(res_dang.returncode, 0)
                self.assertIn("symlink receipt", res_dang.stderr)
                self.assertFalse(outside_new.exists())

                # 1b. Symlink receipt to existing regular file in modified checkout is refused by BOTH --check and sync.
                receipt.unlink()
                os.symlink(outside_existing, receipt)
                local_edit = checkout / "libcxx/local_edit.txt"
                local_edit.write_text("keep-me\n", encoding="utf-8")
                chk_link = self._run(repo, tools_dir, "--check")
                self.assertNotEqual(chk_link.returncode, 0)
                self.assertIn("symlink receipt", chk_link.stderr)
                res_link = self._run(repo, tools_dir)
                self.assertNotEqual(res_link.returncode, 0)
                self.assertIn("symlink receipt", res_link.stderr)
                self.assertTrue(local_edit.is_file())
                local_edit.unlink()
                receipt.unlink()

            # 1c. Interrupted adoption (empty/truncated receipt on a verified tree): --check fails,
            # atomic retry heals the receipt, and a subsequent check succeeds.
            receipt.write_bytes(b"")
            self.assertNotEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            res_heal = self._run(repo, tools_dir)
            self.assertEqual(res_heal.returncode, 0, res_heal.stderr)
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)

            # 1d. Failed atomic receipt write leaves no partial receipt or temp file behind,
            # an exclusive-create collision preserves the pre-existing file untouched, and
            # an abandoned sibling receipt temp file from a SIGKILLed adoption never blocks retry.
            receipt.unlink()
            with mock.patch("os.replace", side_effect=OSError("disk full")):
                with self.assertRaisesRegex(ValueError, "could not write"):
                    bootstrap._write_receipt(checkout, manifest["sources"][0])
            self.assertFalse(receipt.exists())
            self.assertEqual(list(checkout.parent.glob(f".{checkout.name}-receipt-*.tmp")), [])

            colliding = checkout.parent / f".{checkout.name}-receipt-{os.getpid()}-deadbeef.tmp"
            colliding.write_text("preexisting\n", encoding="utf-8")
            with mock.patch.object(bootstrap.uuid, "uuid4", return_value=mock.Mock(hex="deadbeef00000000")):
                with self.assertRaisesRegex(ValueError, "could not write"):
                    bootstrap._write_receipt(checkout, manifest["sources"][0])
            self.assertTrue(colliding.is_file(), "FileExistsError must never delete a pre-existing file")
            # Retry adoption succeeds even with the abandoned sibling receipt temp present, and sweeps it,
            # while leaving unrelated sibling diagnostic files/dirs untouched.
            diag_file = checkout.parent / f".{checkout.name}-stage-notes"
            diag_dir = checkout.parent / f".{checkout.name}-receipt-backup"
            zero_pid_dir = checkout.parent / f".{checkout.name}-stage-0123-deadbeef"
            uni_pid_dir = checkout.parent / f".{checkout.name}-stage-\u0661-deadbeef"
            diag_file.write_text("user notes\n", encoding="utf-8")
            diag_dir.mkdir()
            (diag_dir / "keep.txt").write_text("backup\n", encoding="utf-8")
            zero_pid_dir.mkdir()
            uni_pid_dir.mkdir()
            res_retry = self._run(repo, tools_dir)
            self.assertEqual(res_retry.returncode, 0, res_retry.stderr)
            self.assertEqual(self._run(repo, tools_dir, "--check").returncode, 0)
            self.assertFalse(colliding.exists())
            self.assertTrue(diag_file.is_file(), "unrelated sibling file must not be deleted")
            self.assertTrue((diag_dir / "keep.txt").is_file(), "unrelated sibling dir must not be deleted")
            self.assertTrue(zero_pid_dir.is_dir(), "leading-zero PID near-match must not be deleted")
            self.assertTrue(uni_pid_dir.is_dir(), "Unicode digit PID near-match must not be deleted")
            diag_file.unlink()
            shutil.rmtree(diag_dir)
            shutil.rmtree(zero_pid_dir)
            shutil.rmtree(uni_pid_dir)

            # Locked stale receipt temp defers cleanup instead of failing an already-succeeded adoption.
            locked_tmp = checkout.parent / f".{checkout.name}-receipt-99999-aabbccdd.tmp"
            locked_tmp.write_text("locked\n", encoding="utf-8")
            real_unlink = Path.unlink

            def deny_locked_unlink(self_path, *args, **kwargs):
                if self_path == locked_tmp:
                    raise PermissionError("sharing violation")
                return real_unlink(self_path, *args, **kwargs)

            with mock.patch.object(Path, "unlink", deny_locked_unlink):
                bootstrap._sweep_stale_artifacts(checkout.parent, checkout.name)
            self.assertTrue(locked_tmp.is_file())
            locked_tmp.unlink()

            # 1e. Unowned directory containing only a .bootstrap-pin.json.*.tmp file is refused
            # without deleting that file or replacing the directory.
            shutil.rmtree(checkout)
            checkout.mkdir()
            stray_tmp = checkout / f".{bootstrap.PIN_RECEIPT}.99999.abcd1234.tmp"
            stray_tmp.write_text("keep\n", encoding="utf-8")
            res_stray = self._run(repo, tools_dir)
            self.assertNotEqual(res_stray.returncode, 0)
            self.assertIn("receipt", res_stray.stderr)
            self.assertTrue(stray_tmp.is_file(), "refused sync must preserve every original entry")
            stray_tmp.unlink()

            # 1f. Unreadable extra subdirectory under checkout fails BOTH --check and sync.
            self.assertEqual(self._run(repo, tools_dir).returncode, 0)
            if os.name != "nt" and os.geteuid() != 0:
                unreadable = checkout / "extra_unreadable"
                unreadable.mkdir()
                unreadable.chmod(0o000)
                try:
                    chk_unr = self._run(repo, tools_dir, "--check")
                    self.assertNotEqual(chk_unr.returncode, 0)
                    self.assertIn("cannot inspect", chk_unr.stderr)
                    res_unr = self._run(repo, tools_dir)
                    self.assertNotEqual(res_unr.returncode, 0)
                    self.assertIn("cannot inspect", res_unr.stderr)
                finally:
                    unreadable.chmod(0o755)
                    shutil.rmtree(unreadable)

            # 2. Denying cache lock open during sync_checkout fails before copying anything.
            shutil.rmtree(checkout)
            part = manifest["sources"][0]
            lock_path = tools_dir / f".{part['name']}.lock"
            real_open = open

            def deny_cache_lock(file, *args, **kwargs):
                if Path(file) == lock_path:
                    raise PermissionError(13, "denied", str(file))
                return real_open(file, *args, **kwargs)

            with mock.patch.dict(os.environ, {"IMPOSSIBLE_TOOLS": str(tools_dir)}):
                with mock.patch("builtins.open", side_effect=deny_cache_lock):
                    with self.assertRaisesRegex(ValueError, "could not open lock"):
                        bootstrap.sync_checkout(part, checkout, cache_verified=True)
            self.assertFalse(checkout.exists())
            self.assertEqual(list((repo / "build").glob(".llvm-runtimes-stage-*")), [])

    def test_missing_bundled_fonts_fails_bootstrap_and_check(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            arc_dir = tmp / "archives"
            arc_dir.mkdir()
            arc = arc_dir / "llvm-test.tar.xz"
            arc_sha, tree_sha = _make_runtime_tarball(tmp, arc, "v1")
            tools_dir = tmp / "tools"
            manifest = {
                "windows": [],
                "linux": [],
                "sources": [{
                    "name": "llvm-runtimes",
                    "version": "23.1.2",
                    "probe": "libcxx/CMakeLists.txt",
                    "extract": ["libcxx", "libcxxabi", "libunwind", "runtimes", "cmake"],
                    "tree_sha256": tree_sha,
                    "url": "http://127.0.0.1:1/llvm-test.tar.xz",
                    "sha256": arc_sha,
                }],
            }
            repo = self._make_repo(tmp, manifest)
            res_ok = self._run(repo, tools_dir, "--archives", str(arc_dir))
            self.assertEqual(res_ok.returncode, 0, res_ok.stderr)
            chk_ok = self._run(repo, tools_dir, "--check")
            self.assertEqual(chk_ok.returncode, 0, chk_ok.stderr)

            shutil.rmtree(repo / "fonts")
            for args in ((), ("--check",)):
                res = self._run(repo, tools_dir, *args)
                self.assertNotEqual(res.returncode, 0, f"bootstrap {args} accepted missing fonts/")
                self.assertIn("missing bundled font manifest", res.stderr)


if __name__ == "__main__":
    unittest.main()
