"""The site's own checks see what they are there to see."""
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap

BUILD = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / bootstrap.host()))
CLANG = next(bootstrap.home(p) for p in bootstrap.components() if p["name"] == "llvm-mingw") / "bin" / ("clang.exe" if os.name == "nt" else "clang")
KEEP = ("abi", "brand", "cmake", "docs", "fonts", "include", "parts", "reference", "samples", "scripts", "site", "src", "tests", "todo", "tools", "ui", ".conclave", ".github", "licenses")


@unittest.skipUnless(CLANG.is_file() and not str(ROOT).startswith("\\\\"), "needs the pinned compiler: the build in WSL or on Windows runs this")
class Site(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.copy = Path(cls.folder.name, "sdk")
        # Clone local history (isolated from ROOT, no hardlinks for cross-drive Windows temp dirs) so stamped receipt SHAs resolve.
        safe_dir = str(ROOT.resolve()).replace("\\", "/")
        if safe_dir.startswith("//"):
            safe_dir = f"%(prefix)/{safe_dir}"
        subprocess.run(["git", "-c", f"safe.directory={safe_dir}", "clone", "-q", "--no-hardlinks", "--no-checkout", str(ROOT), str(cls.copy)],
                       check=True, capture_output=True, timeout=60)
        skip = shutil.ignore_patterns("__pycache__", "node_modules", "build")
        for name in KEEP:
            shutil.copytree(ROOT / name, cls.copy / name, ignore=skip)
        for path in ROOT.iterdir():
            if path.is_file() and path.name != ".git":  # a worktree's .git leads to the real repository
                shutil.copy2(path, cls.copy)
        cls.git("config", "user.name", "test")
        cls.git("config", "user.email", "test@example.invalid")
        cls.git("config", "core.autocrlf", "false")
        cls.commit()

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    @classmethod
    def git(cls, *command):
        subprocess.run(["git", "-c", "core.hooksPath=/nowhere", *command], cwd=cls.copy, check=True, capture_output=True, timeout=60)

    @classmethod
    def commit(cls):
        cls.git("add", "-A")
        cls.git("commit", "-q", "--allow-empty", "-m", "x")

    def build(self, *more, examples=False):
        command = [sys.executable, "-B", str(ROOT / "tools/site/build.py"), "--root", str(self.copy), "--no-run", *(() if examples else ("--no-examples",)), *(more or ("--check",))]
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8", start_new_session=os.name != "nt",
                                   env={**os.environ, "IMPOSSIBLE_BUILD": str(BUILD), "PYTHONIOENCODING": "utf-8"})
        try:
            out, err = process.communicate(timeout=600)
        except subprocess.TimeoutExpired:  # the compiler it started goes too
            if os.name == "nt":
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(process.pid)], capture_output=True, timeout=60)
            else:
                os.killpg(process.pid, signal.SIGKILL)
            process.communicate()
            raise
        return subprocess.CompletedProcess(command, process.returncode, out, err)

    def change(self, path, old, new):
        file = self.copy / path
        text = file.read_text(encoding="utf-8")
        self.assertIn(old, text, path)
        self.addCleanup(file.write_text, text, encoding="utf-8", newline="\n")
        file.write_text(text.replace(old, new, 1), encoding="utf-8", newline="\n")

    def refused(self, says, **how):
        done = self.build(**how)
        self.assertEqual(done.returncode, 1, done.stdout)
        self.assertIn(says, done.stderr)

    def test_as_it_is_it_passes_twice_alike(self):
        sites = []
        for name in ("one", "two"):
            out = Path(self.folder.name, name)
            done = self.build("--out", str(out))
            self.assertEqual(done.returncode, 0, done.stderr)
            sites.append({p.relative_to(out).as_posix(): p.read_bytes() for p in out.rglob("*") if p.is_file()})
        self.assertEqual(sites[0], sites[1])
        self.assertIn("docs/api-file.html", sites[0])

    def test_an_example_that_does_not_build(self):
        self.change("docs/guide/first-window.md", "im_window_run(&window, false)", "im_window_open(&window)")
        self.refused("an example does not build", examples=True)

    def test_an_example_above_its_tier(self):
        self.change("docs/guide/first-window.md", "window tier=1", "window tier=0")
        self.refused("an example does not build", examples=True)

    def test_code_that_no_longer_is_in_its_file(self):
        self.change("samples/window/main.c", "if (event->kind != IM_POINTER_MOVE) return false;", "if (event->kind == IM_KEY_DOWN) return false;")
        self.refused("this part is not in samples/window/main.c")

    def test_code_nobody_checks(self):
        self.change("docs/guide/first-window.md", "```c program=first_window window tier=1", "```c")
        self.refused("say program=, project= or from=")

    def test_a_function_without_a_comment(self):
        self.change("include/impossible/file.h", "/* Deletes a file, not a folder. */\n", "")
        self.refused("im_delete has no comment above it")

    def test_a_function_does_not_take_its_neighbours_comment(self):
        self.change("include/impossible/file.h", "im_result im_delete(const char *path);", "im_result im_delete(const char *path);\nim_result im_delete_all(const char *path);")
        self.refused("im_delete_all has no comment of its own")

    def test_a_new_header_is_read(self):
        path = self.copy / "include/impossible/extra.h"
        self.addCleanup(path.unlink)
        path.write_text("/* Impossible SDK: more. Tier 0. */\n#pragma once\n\nvoid im_more(void);\n", encoding="utf-8", newline="\n")
        self.refused("im_more has no comment above it")

    def test_a_value_without_a_comment(self):
        self.change("include/impossible/file.h", "/* Deletes a file, not a folder. */", "#define IM_MOST 4\n\n/* Deletes a file, not a folder. */")
        self.refused("IM_MOST has no comment above it")

    def test_cplusplus_guards_preserve_base_header_docs(self):
        import html as html_mod
        import re

        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            done = self.build("--out", str(out))
            self.assertEqual(done.returncode, 0, done.stderr + done.stdout)
            page = (out / "docs/api-base.html").read_text(encoding="utf-8")
            self.assertEqual(page.count('id="memcpy"'), 1, "memcpy should appear exactly once in api-base.html")
            sec_m = re.search(r'<section class="fn"><h2 id="memcpy">.*?</section>', page, re.S)
            self.assertIsNotNone(sec_m, "missing memcpy section in api-base.html")
            sec_html = sec_m.group(0)
            pre_m = re.search(r"<pre[^>]*>(.*?)</pre>", sec_html, re.S)
            self.assertIsNotNone(pre_m, "missing code block in memcpy section")
            code_text = html_mod.unescape(re.sub(r"<[^>]+>", "", pre_m.group(1)))
            self.assertIn("IM_MEMORY void *memcpy(IM_MEMORY void *restrict to, const IM_MEMORY void *restrict from, size_t bytes);", code_text)
            self.assertNotIn('extern "C"', code_text)
            self.assertNotIn("#endif", code_text)
            self.assertRegex(
                sec_html,
                r"<p><code>memmove</code>\s*:\s*Copies between places that may overlap\.</p>",
            )

        # Labeled closing directive (#endif /* __cplusplus */) and nested #if inside the C #else branch
        # must preserve every declaration and never leak stray #endif lines into the rendered code.
        self.change(
            "include/impossible/base.h",
            '#ifdef __cplusplus\nextern "C" {\n#endif',
            '#ifdef __cplusplus\nextern "C" {\n#endif /* __cplusplus */',
        )
        self.change(
            "include/impossible/base.h",
            "#else\nIM_MEMORY void *memcpy(IM_MEMORY void *restrict to, const IM_MEMORY void *restrict from, size_t bytes);\n#endif",
            "#else\n#if defined(__clang__)\nIM_MEMORY void *memcpy(IM_MEMORY void *restrict to, const IM_MEMORY void *restrict from, size_t bytes);\n#endif\n#endif /* __cplusplus */",
        )
        with tempfile.TemporaryDirectory() as folder2:
            out2 = Path(folder2)
            done2 = self.build("--out", str(out2))
            self.assertEqual(done2.returncode, 0, done2.stderr + done2.stdout)
            page2 = (out2 / "docs/api-base.html").read_text(encoding="utf-8")
            sec_m2 = re.search(r'<section class="fn"><h2 id="memcpy">.*?</section>', page2, re.S)
            self.assertIsNotNone(sec_m2)
            pre_m2 = re.search(r"<pre[^>]*>(.*?)</pre>", sec_m2.group(0), re.S)
            self.assertIsNotNone(pre_m2)
            code_text2 = html_mod.unescape(re.sub(r"<[^>]+>", "", pre_m2.group(1)))
            self.assertIn("IM_MEMORY void *memcpy(IM_MEMORY void *restrict to, const IM_MEMORY void *restrict from, size_t bytes);", code_text2)
            self.assertNotIn("#endif", code_text2)
            self.assertNotIn("#if", code_text2)
            self.assertRegex(
                sec_m2.group(0),
                r"<p><code>memmove</code>\s*:\s*Copies between places that may overlap\.</p>",
            )

    def test_toolchain_page_and_search_index_list_llvm_runtimes(self):
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            done = self.build("--out", str(out))
            self.assertEqual(done.returncode, 0, done.stderr + done.stdout)
            page = (out / "docs/toolchain.html").read_text(encoding="utf-8")
            self.assertIn("llvm-runtimes", page)
            self.assertIn('id="sources"', page)
            self.assertIn("python tools/bootstrap.py --check", page)
            index = json.loads((out / "docs/search.json").read_text(encoding="utf-8"))
            matches = [
                rec for rec in index
                if "toolchain.html" in rec.get("u", "")
                and any("llvm-runtimes" in str(rec.get(k, "")) for k in ("h", "t", "x"))
            ]
            self.assertTrue(matches, f"no search record for toolchain.html mentions llvm-runtimes: {index[:5]}")
            for rec in matches:
                if "#" in rec["u"]:
                    anchor = rec["u"].split("#", 1)[1]
                    self.assertIn(f'id="{anchor}"', page, f"search anchor #{anchor} missing from docs/toolchain.html")

    def test_indented_code_is_refused(self):
        self.change("docs/guide/adding.md", "## What does a change need?", "Text.\n\n    int wrong code\n\n## What does a change need?")
        self.refused("indented code is not checked")

    def test_an_example_twice_or_with_a_path_for_a_name(self):
        self.change("docs/guide/drawing.md", "program=drawn_button", "program=first_window")
        self.refused("a second program called first_window", examples=True)
        self.change("docs/guide/text-and-files.md", "program=copy_file", "program=../copy_file")
        self.refused("not a name for an example")

    def test_a_quoted_file_is_named_as_a_source(self):
        self.change("docs/guide/button.md", ",tests/fixtures/control_shots.c", "")
        self.refused("quotes tests/fixtures/control_shots.c and does not name it")

    def test_a_link_written_another_way(self):
        self.change("site/home.html", '<a class="btn" href="docs/api-base.html">', "<a class='btn' href='docs/api-bases.html'>")
        self.refused("leads nowhere: docs/api-bases.html")

    def test_whole_addresses_of_our_own(self):
        self.change("docs/guide/adding.md", "(site:contributing.html)", "(https://sdk.impossibleos.co/docs/contribute.html)")
        self.refused("leads nowhere: /docs/contribute.html")
        self.change("docs/guide/drawing.md", "(site:controls.html)", "(https://github.com/rizonesoft/ImpossibleSDK/blob/main/ui/none.h)")
        self.refused("no such file: ui/none.h")

    def test_a_link_that_runs_something(self):
        self.change("site/status.json", "(include/impossible/window.h)", "(javascript:alert)")
        self.refused("no link a page may have")

    def test_a_row_without_a_proof(self):
        self.change("site/status.json", '["tests.test_seed.Samples.test_console", "tests.test_seed.Samples.test_base"]', "[]")
        self.refused("a row has an area, what you get, and either tests or work lists")

    def test_the_readme_has_another_size_or_start(self):
        readme = (self.copy / "README.md").read_text(encoding="utf-8")
        match = re.search(r"The console sample is \d+ KB", readme)
        self.assertIsNotNone(match, "README.md missing console sample size")
        self.change("README.md", match.group(0), "The console sample is 300 KB")
        self.refused("README.md: the small part")
        self.change("README.md", "cd SDK", "cd impossible")
        self.refused("README.md: the start part")

    def test_a_partial_site_is_not_written(self):
        done = subprocess.run([sys.executable, "-B", str(ROOT / "tools/site/build.py"), "--no-run", "--out", str(Path(self.folder.name, "part"))],
                              capture_output=True, text=True, encoding="utf-8", timeout=60)
        self.assertEqual(done.returncode, 2)

    def test_nothing_built_is_not_the_live_site(self):
        done = subprocess.run([sys.executable, "-B", str(ROOT / "tools/site/live.py"), "same", str(Path(self.folder.name, "nowhere")), "--base", "http://127.0.0.1:9"],
                              capture_output=True, text=True, encoding="utf-8", timeout=60)
        self.assertIn("holds no built site", done.stderr)

    def test_a_new_function_reaches_its_page(self):
        self.change("include/impossible/file.h", "/* Deletes a file, not a folder. */", "/* Says hello. */\nvoid im_hello(void);\n\n/* Deletes a file, not a folder. */")
        out = Path(self.folder.name, "new")
        self.assertEqual(self.build("--out", str(out)).returncode, 0)
        self.assertIn('id="im_hello"', (out / "docs/api-file.html").read_text(encoding="utf-8"))

    def test_a_link_to_a_function_that_is_gone(self):
        self.change("ui/draw.h", "void im_fill(", "void im_paint(")
        self.refused("no such part: api-draw.html#im_fill")

    def test_links_that_lead_nowhere(self):
        self.change("docs/guide/drawing.md", "(site:controls.html)", "(site:control.html)")
        self.refused("leads nowhere: control.html")

    def test_a_link_to_a_file_that_is_gone(self):
        self.change("docs/guide/impossible-os.md", "interface-and-apps-design.md)", "interface-design.md)")
        self.refused("no such file")

    def test_a_command_or_option_that_is_gone(self):
        self.change("docs/guide/own-program.md", "--label Hello", "--title Hello")
        self.refused("tools/new_app.py has no --title")
        self.change("docs/guide/install.md", "python tools/bootstrap.py", "python tools/setup.py")
        self.refused("no such command: tools/setup.py")

    def test_the_readme_says_something_else(self):
        readme = self.copy / "README.md"
        original_readme = readme.read_bytes()
        self.addCleanup(readme.write_bytes, original_readme)
        self.change("project.json", "Sound out and in", "Sound in and out")
        self.refused("README.md: the tiers part is not what the code says")
        self.assertEqual(self.build("--sync").returncode, 0)
        self.assertEqual(self.build().returncode, 0)

    def test_a_row_that_works_names_a_test_that_is_there(self):
        self.change("site/status.json", "Samples.test_console", "Samples.test_consoles")
        self.refused("no such test: tests.test_seed.Samples.test_consoles")

    def test_a_described_file_that_is_gone(self):
        self.change("docs/guide/testing.md", ",tools/prove.py,", ",tools/proof.py,")
        self.refused("describes a file that is not there")

    def test_a_page_left_behind_is_listed_and_published(self):
        out = Path(self.folder.name, "behind")
        self.change("tools/contribute.py", "import argparse", "import argparse  # changed")
        self.assertEqual(self.build("--out", str(out)).returncode, 0)
        page = (out / "docs/adding.html").read_text(encoding="utf-8")
        self.assertIn("Review needed", page)
        self.assertIn("Review needed", (out / "docs/status.html").read_text(encoding="utf-8"))
        self.assertNotIn("Review needed", (out / "docs/drawing.html").read_text(encoding="utf-8"))

    def test_a_folder_that_is_no_site_is_left_alone(self):
        out = Path(self.folder.name, "mine")
        out.mkdir()
        (out / "keep.txt").write_text("x")
        (out / "CNAME").write_text("example.invalid\n")
        self.assertEqual(self.build("--out", str(out)).returncode, 1)
        self.assertTrue((out / "keep.txt").is_file())

    def test_part_header_including_declared_part_generates_api_page(self):
        demo_dir = self.copy / "parts/demo"
        demo_dir.mkdir(parents=True, exist_ok=True)
        self.addCleanup(shutil.rmtree, demo_dir, True)
        (demo_dir / "demo.h").write_text(
            "/* Demo decoder header. */\n"
            "#pragma once\n"
            '#include "image.h"\n'
            "/* Decode a demo picture into out. */\n"
            "im_image_error im_demo_decode(im_image *out);\n",
            encoding="utf-8",
            newline="\n",
        )
        manifest = self.copy / "parts.json"
        original = manifest.read_text(encoding="utf-8")
        self.addCleanup(manifest.write_text, original, encoding="utf-8", newline="\n")
        data = json.loads(original)
        data["parts"].append({"name": "demo", "folder": "parts/demo", "depends": ["image"], "sources": []})
        manifest.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8", newline="\n")

        out = Path(self.folder.name, "demo_part_site")
        done = self.build("--out", str(out))
        self.assertEqual(done.returncode, 0, done.stderr)
        page = (out / "docs/api-demo.html").read_text(encoding="utf-8")
        self.assertIn("im_demo_decode", page)

    def test_tiers_page_publishes_about_resolved_and_methods(self):
        tiers_file = self.copy / "abi/tiers.json"
        original = tiers_file.read_text(encoding="utf-8")
        self.addCleanup(tiers_file.write_text, original, encoding="utf-8", newline="\n")
        data = json.loads(original)
        data["about"] = "DISTINCTIVE_THREE_KINDS_ABOUT: functions, resolved, and methods."
        data["tiers"][5]["resolved"] = {"dwmapi.dll": ["DwmSetWindowAttribute"]}
        data["tiers"][5]["methods"] = {"ID3D11Device": ["CreateBuffer"]}
        tiers_file.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8", newline="\n")

        out = Path(self.folder.name, "tiers_kinds_site")
        done = self.build("--out", str(out))
        self.assertEqual(done.returncode, 0, done.stderr)
        page = (out / "docs/tiers.html").read_text(encoding="utf-8")
        self.assertIn("DISTINCTIVE_THREE_KINDS_ABOUT: functions, resolved, and methods.", page)
        self.assertIn("<th>Resolved at run time</th>", page)
        self.assertIn("<tr><td><code>dwmapi.dll</code></td><td class=\"fnl\"><code>DwmSetWindowAttribute</code></td></tr>", page)
        self.assertIn("<th>Interface</th><th>Methods</th>", page)
        self.assertIn("<tr><td><code>ID3D11Device</code></td><td class=\"fnl\"><code>CreateBuffer</code></td></tr>", page)

    def test_gpu_tier_published_on_tiers_page_and_home_drawer_matches_distinct_total(self):
        out = Path(self.folder.name, "gpu_tier_site")
        done = self.build("--out", str(out))
        self.assertEqual(done.returncode, 0, done.stderr)
        tiers_page = (out / "docs/tiers.html").read_text(encoding="utf-8")
        gpu_start = tiers_page.find('<h2 id="tier-6">Tier 6: GPU</h2>')
        self.assertNotEqual(gpu_start, -1, "tiers.html missing Tier 6: GPU heading")
        next_h2 = tiers_page.find("<h2 ", gpu_start + 1)
        gpu_section = tiers_page[gpu_start:] if next_h2 == -1 else tiers_page[gpu_start:next_h2]
        self.assertIn("Programs never import d3d11.dll or dxgi.dll directly", gpu_section)
        self.assertIn("every GPU feature has a CPU path", gpu_section)
        self.assertIn("<tr><td><code>d3d11.dll</code></td><td class=\"fnl\"><code>D3D11CreateDevice</code></td></tr>", gpu_section)
        self.assertIn("<tr><td><code>dxgi.dll</code></td><td class=\"fnl\"><code>CreateDXGIFactory1</code></td></tr>", gpu_section)

        # Derive expected distinct static import totals directly from abi/tiers.json, bounded by each asserted tier.
        raw_abi = json.loads((self.copy / "abi/tiers.json").read_text(encoding="utf-8"))
        distinct_upto = lambda n: len({
            (dll.lower(), fn)
            for tier in raw_abi["tiers"]
            if tier["tier"] <= n
            for dll, fns in tier["functions"].items()
            for fn in fns
        })
        desktop_total = distinct_upto(5)
        gpu_total = distinct_upto(6)
        self.assertEqual(gpu_total, desktop_total)

        # Homepage drawer buttons and JSON payload match the ABI's distinct cumulative total.
        home = (out / "index.html").read_text(encoding="utf-8")
        drawer_buttons = re.findall(r'<button type="button" class="drawer"[^>]*>.*?</button>', home, re.S)
        self.assertEqual(len(drawer_buttons), len(raw_abi["tiers"]))
        gpu_indices = [i for i, b in enumerate(drawer_buttons) if '<span class="num">6</span>' in b]
        self.assertEqual(gpu_indices, [6], "homepage must render a Tier 6 GPU drawer button at index 6")
        gpu_btn = drawer_buttons[gpu_indices[0]]
        self.assertIn("GPU", gpu_btn)
        self.assertIn('<span class="cnt">0</span>', gpu_btn)

        match = re.search(r'<script type="application/json" id="tiers">(.*?)</script>', home, re.S)
        self.assertIsNotNone(match, "home page missing #tiers JSON payload")
        drawer_data = json.loads(match.group(1))
        self.assertEqual(len(drawer_data), len(raw_abi["tiers"]))
        desktop, gpu = drawer_data[5], drawer_data[6]
        self.assertEqual(gpu["n"], "GPU")
        self.assertEqual(desktop["total"], desktop_total)
        self.assertEqual(gpu["total"], gpu_total)
        self.assertEqual(gpu["added"], 0)
        self.assertEqual(gpu["r"], {"d3d11.dll": ["D3D11CreateDevice"], "dxgi.dll": ["CreateDXGIFactory1"]})
        self.assertIn(f"{gpu_total} functions with the tiers before it.", gpu_section)

        # Execute the real site/app.js drawer click and symbol search handlers against the built site.
        node_bin = shutil.which("node")
        self.assertIsNotNone(node_bin, "node is required to execute site/app.js drawer and search checks")
        app_js = (out / "app.js").read_text(encoding="utf-8")
        harness = (
            "const makeEl = (tag) => ({ tagName: tag, textContent: '', children: [], attrs: {}, "
            "classList: { toggle() {} }, setAttribute(k, v) { this.attrs[k] = v; }, "
            "replaceChildren(...c) { this.children = c; }, append(...c) { this.children.push(...c); } });\n"
            "const byId = { tiers: Object.assign(makeEl('script'), { textContent: process.argv[1] }), "
            "tn: makeEl('h3'), td: makeEl('p'), tf: makeEl('div'), tc: makeEl('code'), "
            "theme: makeEl('button'), menu: makeEl('button'), tools: makeEl('div'), "
            "q: makeEl('input'), results: makeEl('div') };\n"
            f"const drawers = Array.from({{ length: {len(drawer_buttons)} }}, () => makeEl('button'));\n"
            "const cmp = makeEl('input'); const cmpBox = { style: { setProperty() {} } };\n"
            "global.document = { documentElement: { dataset: { base: '' } }, "
            "querySelector: (s) => s === '.cmp' ? cmpBox : (s.startsWith('#') ? byId[s.slice(1)] || null : null), "
            "querySelectorAll: (s) => s === '.drawer' ? drawers : [], createElement: (t) => makeEl(t), "
            "getElementById: (id) => byId[id] || null, activeElement: { tagName: 'BODY' }, addEventListener() {} };\n"
            "global.addEventListener = () => {}; global.location = { pathname: '/' };\n"
            "byId.cmp = cmp;\n"
            + app_js +
            f"\ndrawers[{gpu_indices[0]}].onclick();\n"
            "const texts = byId.tf.children.map(c => c.textContent);\n"
            "console.log(JSON.stringify({ tn: byId.tn.textContent, td: byId.td.textContent, texts }));\n"
        )
        res = subprocess.run([node_bin, "-e", harness, match.group(1)], capture_output=True, text=True, timeout=30)
        self.assertEqual(res.returncode, 0, res.stderr + res.stdout)
        rendered = json.loads(res.stdout)
        self.assertEqual(rendered["tn"], "Tier 6: GPU")
        self.assertEqual(rendered["td"], f"{gpu_total} functions in all. This drawer lists:")
        self.assertIn("D3D11CreateDevice", rendered["texts"])
        self.assertIn("CreateDXGIFactory1", rendered["texts"])

        # Verify site search (/) finds docs/tiers.html#tier-6 for both GPU resolved exports independently of the 240-char excerpt.
        search_path = out / "docs/search.json"
        search_harness = (
            "const fs = require('fs');\n"
            "const makeEl = (tag) => ({ tagName: tag, textContent: '', value: '', hidden: true, children: [], "
            "attrs: {}, dataset: {}, classList: { toggle() {}, contains() { return false; } }, "
            "setAttribute(k, v) { this.attrs[k] = v; }, removeAttribute(k) { delete this.attrs[k]; }, "
            "replaceChildren(...c) { this.children = c; }, append(...c) { this.children.push(...c); } });\n"
            "const byId = { theme: makeEl('button'), menu: makeEl('button'), tools: makeEl('div'), "
            "q: makeEl('input'), results: makeEl('ul') };\n"
            "global.document = { documentElement: { dataset: { base: '' } }, "
            "querySelector: (s) => s.startsWith('#') ? byId[s.slice(1)] || null : null, "
            "querySelectorAll: () => [], createElement: (t) => makeEl(t), "
            "getElementById: (id) => byId[id] || null, activeElement: { tagName: 'BODY' }, addEventListener() {} };\n"
            "global.addEventListener = () => {}; global.location = { pathname: '/' };\n"
            "global.fetch = async (url) => {\n"
            "  if (url !== 'docs/search.json') throw new Error('unexpected search URL: ' + url);\n"
            "  return { json: async () => JSON.parse(fs.readFileSync(process.argv[1], 'utf8')) };\n"
            "};\n"
            + app_js +
            "\n(async () => {\n"
            "  const out = {};\n"
            "  for (const q of ['D3D11CreateDevice', 'CreateDXGIFactory1', 'DXBC', 'vs_5_0', 'ps_5_0']) {\n"
            "    byId.q.value = q;\n"
            "    await byId.q.oninput();\n"
            "    out[q] = byId.results.children.map(c => c.dataset.url);\n"
            "  }\n"
            "  console.log(JSON.stringify(out));\n"
            "})();\n"
        )
        res_s = subprocess.run([node_bin, "-e", search_harness, str(search_path)], capture_output=True, text=True, timeout=30)
        self.assertEqual(res_s.returncode, 0, res_s.stderr + res_s.stdout)
        hits = json.loads(res_s.stdout)
        for query in ("D3D11CreateDevice", "CreateDXGIFactory1", "DXBC", "vs_5_0", "ps_5_0"):
            self.assertIn("docs/tiers.html#tier-6", hits[query])


if __name__ == "__main__":
    unittest.main()
