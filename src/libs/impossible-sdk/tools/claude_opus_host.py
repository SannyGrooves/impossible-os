#!/usr/bin/env python3
"""Exit 0 only when the current session is a Claude Opus runner (never Gemini/Neon or Codex).

todo/plan.json probes `claude-opus` with this script so `query ready --have auto` and
`resolve --have auto` hold Claude-Opus-reserved sections (such as D01 T02 §15 and §16)
out of Gemini (Antigravity/Neon) and Codex runs automatically.
"""
import os
import sys

NON_CLAUDE_VARS = (
    "ANTIGRAVITY_CONVERSATION_ID",
    "ANTIGRAVITY_AGENT",
    "CODEX_THREAD_ID",
    "CODEX_RUNNER_SESSION",
    "CODEX_RUNNER_ROOT",
    "CODEX_SANDBOX",
)


def is_claude_opus(env=None):
    env = os.environ if env is None else env
    for key in NON_CLAUDE_VARS:
        if env.get(key):
            return False
    run_engine = env.get("RUN_ENGINE", "").strip().lower()
    if run_engine and run_engine != "claude":
        return False
    in_claude = env.get("CLAUDECODE") == "1" or bool(env.get("CLAUDE_CODE_SESSION_ID", "").strip())
    if not in_claude:
        return False
    model = (env.get("ANTHROPIC_MODEL") or env.get("CLAUDE_MODEL") or "").strip().lower()
    if model and "opus" not in model:
        return False
    return True


def main():
    return 0 if is_claude_opus() else 1


if __name__ == "__main__":
    sys.exit(main())
