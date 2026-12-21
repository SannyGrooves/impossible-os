# Skills and Connectors for Impossible OS Development

Scanned from `sannygrooves/impossible-os` on 2026-12-21: `CLAUDE.md`, `.claude/` (skills, agents, hooks, settings), `.mcp.json`, `.agents/`, `.conclave/`, `helio.conf`, `.github/workflows/`, `scripts/setup.sh` and `todo/imports.json`.

This file lists what the repository's AI development system uses, what each piece is for, and what a contributor working from this fork actually needs. Section 8 lists what is missing in a cloud or fork setup and what to do about it.

---

## 1. Quick answer: the minimum set

| Need | What | Why it is required |
|---|---|---|
| Required | **Claude Code** with this repo's `.claude/` directory | Every skill, agent and hook below lives there and loads automatically. |
| Required | **`superpowers` plugin** (`superpowers@claude-plugins-official`) | 49 references to `superpowers:receiving-code-review` across the repo skills; `verification-before-completion` and `systematic-debugging` are mandatory triggers in `CLAUDE.md`. |
| Required | **GitHub connector** (the `gh` CLI plus the Claude GitHub App on the repo) | Push, CI status (`ci-wait.py`, `gh run list`), PRs, the `gh-query-runner` agent. |
| Required | **Two project MCP servers**: `todo-graph` and `lsp-bridge` (in `.mcp.json`) | Roadmap queries and code intelligence; both start from the repo with `python3`. |
| Required | **Host toolchain**: clang-19, ld.lld-19, llvm tools 19, nasm, make, gcc, python3, QEMU, OVMF, mtools, dosfstools (`bash scripts/setup.sh`) | Nothing builds or boots without it. |
| Strongly recommended | **Codex CLI** with `model = "gpt-6.3-astra"` in `~/.codex/config.toml` | The pinned external reviewer. The section-commit gate wants a Codex review receipt before a section can be stamped. |
| Optional | `feature-dev` plugin (enabled in `.claude/settings.json`), Antigravity CLI (`agy`), ccache, bosun | Helpers, a second writer engine, build speed, push-gate queueing. |
| Operator-only | Heliograph (`helio`), Cadence/Telegram (Oliver), the watcher, on-call runners, sibling repos SDK/Brand/Fonts | Tied to the upstream operator's machine; not reachable from a fork. |

---

## 2. Repository skills (`.claude/skills/`, 32 skills)

These load in Claude Code from the repo and in Antigravity through `.agents/skills.json`. `CLAUDE.md` and `.claude/skills/README.md` hold the canonical catalog.

### 2.1 TODO / roadmap workflow

| Skill | Use it when |
|---|---|
| `implement-todo-section` | Building one `## N.` section of a `todo/` file end to end (plan review, build, tests, Codex passes, commit). The main shipping path. |
| `implement-todo-item` | Only one `[ ]` item or a `[/]` partial is left in a section. |
| `implement-ssdt-range` | Implementing and registering a block of syscall (SSDT) entries. |
| `implement-unit-tests` | A TODO's `## Unit Tests` section, or any new `src/kernel/test/test_*.c`. |
| `create-todo` | A new TODO file is needed (correct domain, number, Implementation Order table, XREFs, docs page). |
| `validate-todo-file` | Structural check of a TODO after creation or large edits. |
| `gap-audit-todo` | Win11/Linux parity and cross-TODO overlap audit (runs `codex-gap-audit` as a mandatory second pass). |
| `todo-pipeline` | Validate, then gap-audit, then validate again, before implementing a TODO. |
| `complete-todo-file` | Closing out a TODO, or a "any loose ends in TODO-XX?" sweep. |
| `overnight-sequencer` | The unattended run started by `bash scripts/run.sh start`; drives the whole roadmap. |
| `overnight-todo-runner` | Superseded interactive fallback that drives one TODO file. |
| `watch-lanes` | Only in the watcher session; checks and steers the run. |

### 2.2 Review and verification

| Skill | Use it when |
|---|---|
| `review-todo-section` | Mandatory right after a section-ship commit; runs the Codex passes and writes the stamps. |
| `verify-todo-section` | Re-auditing an already shipped section (downgrade-only). |
| `quality-review-section` | "Is it done right?": standards, optimisation, Win11/Linux parity. |
| `audit-ssdt` | Checking syscall registrations against the master tables. |

Shared references in the same folder: `three-pass-review.md` (how to run the plan, round, performance and completion passes) and `codex-prompt-shape.md`.

### 2.3 Codex dispatch (need the Codex CLI)

| Skill | Purpose |
|---|---|
| `codex-design-review` | Review a plan before writing code. |
| `codex-adversarial-review-section` | Adversarial review loop on one section (cap 20, or 55 for kernel and boot). |
| `codex-review-todo` | Adversarial review of every implemented section in a TODO. |
| `codex-fix-review` | Fix findings and re-review until clean. |
| `codex-gap-audit` | Red-team a gap-audit inventory. |
| `codex-consistency-audit` | Constants, struct offsets and API contracts agree across files. |
| `codex-perf-review` | Hot-path performance review (ISRs, spinlocks, allocations). |
| `codex-test-coverage` | Untested paths and missing boundary tests. |
| `codex-impact-analysis` | Who breaks if a signature, struct or constant changes. |

### 2.4 Domain code quality (auto-load by path; mandatory per `CLAUDE.md`)

| Skill | Path that triggers it |
|---|---|
| `boot-code-quality` | `src/boot/` |
| `kernel-code-quality` | `src/kernel/`, `include/kernel/` |
| `desktop-code-quality` | `src/desktop/` (placeholder) |
| `shell-code-quality` | `src/shell/` (placeholder) |
| `userland-code-quality` | `user/`, `src/apps/` (placeholder) |

The three placeholders are thin. If this fork moves toward audio or DAW work in user space, `userland-code-quality` and `desktop-code-quality` are the first skills worth filling in.

### 2.5 Debugging

| Skill | Purpose |
|---|---|
| `debug-session` | Hypothesis-driven debugging of a crash, hang or failing test, with Codex validation before the fix. |
| `diagnose-serial-log` | Full serial-log audit: crashes, races, leaks, performance, policy and regression against a baseline. |

---

## 3. Specialist agents (`.claude/agents/`, 20 agents)

All are read-only advisers; the main session makes every edit, commit and Codex dispatch. Model pins follow `CLAUDE.md` (Sonnet by default, Opus only for the kernel auditor, Haiku for the GitHub query runner), all at `effort: medium`.

| Agent | Model | Used for |
|---|---|---|
| `kernel-explorer` | sonnet | Kernel/boot call paths before implementing or debugging. |
| `section-context-mapper` | sonnet | Context package for non-kernel sections. |
| `concurrency-evidence-mapper` | sonnet | Lock, atomic, IRQ and refcount inventory (no verdicts). |
| `kernel-quality-auditor` | opus | SMP and bare-metal review of kernel diffs. |
| `boot-quality-auditor` | sonnet | UEFI gate walk on boot diffs. |
| `review-evidence-mapper` | sonnet | Evidence map before a Codex review. |
| `diagnostic-digester` | sonnet | Digest of a failing build, test or smoke log. |
| `serial-log-auditor` | sonnet | Sweep of every serial/boot log. |
| `todo-hygiene-auditor` | sonnet | Fuzzy TODO residue at close-out. |
| `todo-validation-mapper` | sonnet | Structural TODO evidence map. |
| `xref-dependency-mapper` | sonnet | Status of cross-TODO dependencies. |
| `ssdt-auditor` | sonnet | Syscall registration mismatches. |
| `test-coverage-mapper` | sonnet | Brief for writing unit tests. |
| `doc-sync-auditor` | sonnet | Docs and `CLAUDE.md` drift after a change. |
| `spec-research-analyst` | sonnet | UEFI, ACPI, PCIe, NVMe, Intel SDM and other spec citations (needs WebSearch/WebFetch). |
| `web-research-analyst` | sonnet | Toolchain, QEMU/KVM/WHPX, WSL and CI research (needs WebSearch/WebFetch). |
| `overnight-log-explorer` | sonnet | Cost and behaviour digest of run transcripts. |
| `checks-runner` (runner) | sonnet | Deprecated for green runs; verbatim verification output only. |
| `git-historian` (runner) | sonnet | Read-only "when did this change" history digs. |
| `gh-query-runner` (runner) | haiku | Read-only GitHub queries (CI runs, PRs, releases). |

---

## 4. Plugins

| Plugin | Status in this repo | Skills it provides that the repo relies on |
|---|---|---|
| `superpowers@claude-plugins-official` | Load-bearing; must stay installed. Not listed in the project `settings.json`, so install it at user level. | `receiving-code-review` (in all Codex skills), `verification-before-completion`, `systematic-debugging`, `test-driven-development`, `dispatching-parallel-agents`, `writing-plans`, `requesting-code-review`, `finishing-a-development-branch`. |
| `feature-dev@claude-plugins-official` | Enabled in `.claude/settings.json`. | `code-explorer` agent (referenced by `implement-todo-section` step 3). The `/feature-dev` command is not a shipping path here because it skips the review gates. |
| `explanatory-output-style@claude-plugins-official` | Optional (SessionStart style hook only). | None. |
| `firecrawl` | Removed 2026-04-27. | Do not reinstall. |

---

## 5. MCP servers and connectors

### 5.1 Project MCP servers (in the repo, no account needed)

| Server | Started by | Gives you |
|---|---|---|
| `todo-graph` | `python3 scripts/todo-graph/mcp_server.py` | Read-only roadmap queries (`ready`, `backlinks`, `code`, ...). Fallback when not loaded: `python3 scripts/todo-graph/query.py <verb>`. |
| `lsp-bridge` | `python3 scripts/lsp-mcp/bridge.py --warm-start=c,py` | `definition`, `references` and other LSP queries. Behind it: `clangd-19`, `pyright-langserver`, `bash-language-server`, `asm-lsp`, and `pwsh` for PowerShell. |

Both are also declared for Antigravity in `.agents/plugins/impossible-os-mcp/mcp_config.json`.

### 5.2 External services and connectors

| Connector / service | Used for | Needed by a fork? |
|---|---|---|
| **GitHub** (`gh` CLI, Claude GitHub App, Actions) | Pushes, CI status, PRs, Pages deploy, release builds. Workflows use only `GITHUB_TOKEN` and standard `actions/*` steps. | Yes. Connect at https://claude.ai/connect-github and install the Claude GitHub App on the fork. |
| **Codex CLI, GPT-6.3 Astra** | The only pinned reviewer (`.conclave/reviewers.toml`), run read-only through `scripts/codex-dispatch.sh`. Writers never pass `--model` or `--effort`. | Yes, if you keep the review gates. Needs an OpenAI/Codex account and `~/.codex/config.toml`. Without it, sections cannot get stamp receipts. |
| **Antigravity CLI (`agy`)** | Second, interchangeable writer engine; also gives "plan advice" (Gemini 4 Neon for a Claude writer). Not a reviewer. | Optional. |
| **Heliograph (`helio`)** | Messages and jobs between this repo's sessions and the sibling repos (`helio.conf`: project `impossible`, lane `main`). | No; operator machine only. The `heliograph_inbox` hook should be harmless when it is absent. |
| **Cadence / Telegram (Oliver Grant)** | Alerts and questions to the operator (`scripts/overnight/notify.sh`). | No; operator-only. |
| **Sibling repositories** SDK (`impossible/apps`), Brand, Fonts and the app repos (Calculator, Browser, FTP, SSH, Mail, ...) | Pinned imports listed in `todo/imports.json` and `.conclave/on-call.toml`. | Only for sections that import them; they are not on GitHub under this fork. |
| **Web search / fetch** | The two research agents. | Yes; built into Claude Code. |
| **GitHub Pages site** (impossibleos.co, GTM, PayPal donate link in `project.json`) | The upstream public docs site. | No; it belongs to the upstream project. |

---

## 6. Harness hooks (`.claude/settings.json`, about 65 hook registrations)

These enforce the rules in `CLAUDE.md`. A contributor does not invoke them; they need `python3` and run automatically.

- **PreToolUse (26):** domain quality routing, Unicode dash block, bare section refs, test side-effect ban, TODO line length, Codex model-flag block, section-commit gate, `cd`-prefix reminder, attended-repair guard, run-phase guard, agent result cache, and more.
- **PostToolUse (23):** post-commit unit-test and boot-smoke advisories, Codex review receipt recording, TODO format checks, test wiring reminders, `todo-graph` cache rewrite.
- **SessionStart / UserPromptSubmit / Stop / SubagentStop / PreCompact (15):** session brief, offload router, overnight guard, Heliograph inbox, stop audit.

Git-time hooks live separately in `.githooks/` (`bash scripts/install-hooks.sh`): pre-commit lint, post-commit `COUNT.md`, pre-push CI-parity suite, static analysis, identity gate and the runner control-plane suite.

---

## 7. Host toolchain and dev tools

Installed and checked by `bash scripts/setup.sh` (verify with `--verify`, versions with `--versions`):

| Tool | Role |
|---|---|
| clang-19, ld.lld-19, llvm-objcopy-19, llvm-ar-19, llvm-nm-19, llvm-addr2line-19 | Compiler, linker, binutils, crash symbolisation. |
| nasm (2.15.05+) | Assembler. |
| make, gawk, gcc (host tools) | Build system and host utilities. |
| python3 (3.11+), pytest, ruff | Tooling, runner tests, lint Check 35. |
| qemu-system-x86_64, qemu-img, OVMF 4M (`/usr/share/OVMF/`) | Boot tests, smoke matrix, release images. |
| mtools, dosfstools | FAT image creation. |
| clangd-19, clang-tidy, pyright, bash-language-server, asm-lsp, pwsh | `lsp-bridge` and `scripts/static-analysis.sh`. |
| ccache (optional), bosun (optional) | Build cache, pre-push job queue. |
| libFuzzer with ASan/UBSan (clang) | `bash tools/fuzz/run.sh`. |
| Docker or Podman (optional) | `CI_CONTAINER=1` runs. |

The devcontainer (`.devcontainer/`, Ubuntu 24.04) runs `scripts/setup.sh` on create, which is the easiest way to get all of this.

---

## 8. Install status in the Claude Code cloud environment

Installed and checked on 2026-12-21 (`bash scripts/setup.sh --verify` exits 0, every required and optional tool reports OK):

| Item | State | Notes |
|---|---|---|
| Toolchain: clang-19, lld, llvm tools, nasm, gawk, QEMU, OVMF, mtools, dosfstools, pytest | Installed by `scripts/setup.sh` | `gawk` was missing from `scripts/setup-deps.sh`'s package lists even though `setup.sh` requires it; it is now in all three distro lists. |
| clangd-19, clang-tidy-19, ccache, bear | Installed (apt) | For `lsp-bridge` and `scripts/static-analysis.sh`. |
| bash-language-server, asm-lsp, pyright, pwsh + PowerShellEditorServices | Installed | npm, `cargo install asm-lsp`, the Microsoft apt repo, and the PSES zip from GitHub releases (the PowerShell Gallery is blocked here). |
| Python `mcp` SDK | Installed | Needed by the `todo-graph` MCP server. |
| Codex CLI | Installed (`codex-cli 0.179.0`) | Not signed in. Run `codex login` and set `model = "gpt-6.3-astra"` in `~/.codex/config.toml`; the API host may also need allowing in the environment's network settings. |
| Git hooks | Installed (`bash scripts/install-hooks.sh`) | Pre-push build/test step left off (the default). |
| Build and tests | `bash scripts/build.sh`: `=== BUILD OK ===`; `TIMEOUT=500 bash scripts/test.sh QUIET=1`: 98,105 kernel + 17 user-mode tests passed | No `/dev/kvm` here, so tests run on TCG and need `TIMEOUT` above the 60 s default. |
| `superpowers` plugin | Available at user level | Keep it installed wherever you work. |
| Heliograph, Cadence, watcher, on-call runners | Not available | Ignore; they serve the upstream operator's multi-repo setup. |
| Sibling repos (SDK, Brand, Fonts, apps) | Not reachable from this fork | Sections that import them stay parked unless you fork those too. |

Cloud containers are temporary, so these installs disappear with the session. To keep them, put `bash scripts/setup.sh` and the extra installs above in the environment's setup script.

---|---|---|
| clang-19, QEMU, OVMF | Not installed (`nasm`, `gh`, `node`, `ruff` are). | Add `bash scripts/setup.sh` to the cloud environment's setup script, or work in the devcontainer locally. |
| Codex CLI and `~/.codex/config.toml` | Not installed. | Install Codex and pin `gpt-6.3-astra`, or record in `todo/answers.md` that this fork runs without the Codex gates. Without it, `review-todo-section` cannot produce stamp receipts. |
| `superpowers` plugin | Available in this session at user level. | Keep it installed wherever you work. |
| Heliograph, Cadence, watcher, on-call runners | Not available. | Ignore; these serve the upstream operator's multi-repo setup. |
| Sibling repos (SDK, Brand, Fonts, apps) | Not reachable from this fork. | Sections that import them stay parked unless you fork those too. |
| Branch policy | `CLAUDE.md` says to develop on `main`; cloud sessions here push to `claude/...` branches. | Merge those branches into `main` yourself, or ask sessions to push to `main`. |
| Network allowlist | Package hosts, GitHub and npm/PyPI are reachable; OpenAI may not be. | Allow the Codex API host in the environment's network settings if you add Codex. |

---

## 9. Typical flow, and the skills it touches

1. Pick work: `python3 scripts/todo-plan.py --next 5` (or `mcp__todo-graph__ready`).
2. Prepare the TODO if needed: `/todo-pipeline` (uses `validate-todo-file`, `gap-audit-todo`, `codex-gap-audit`).
3. Build: `/implement-todo-section` (pulls in `kernel-code-quality` or `boot-code-quality`, `kernel-explorer` or `section-context-mapper`, `codex-design-review`).
4. Test: `bash scripts/build.sh`, `bash scripts/test.sh`, `bash scripts/test-smoke-matrix.sh`; on failure, `superpowers:systematic-debugging`, then `/debug-session` or `/diagnose-serial-log`.
5. Review and stamp: `/review-todo-section` (Codex round, performance and completion passes; `superpowers:receiving-code-review` for each finding; `superpowers:verification-before-completion` before the stamp).
6. Push, then wait for CI to go green: `python3 scripts/overnight/ci-wait.py .`.
