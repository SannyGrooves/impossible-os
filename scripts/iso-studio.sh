#!/usr/bin/env bash
# ISO Studio: a local web page for customising the install ISO (apps to
# install, GitHub apps, theme, system icons, default apps, power, audio,
# package manager, registry and environment variables).
#   bash scripts/iso-studio.sh [--port N] [--profile DIR] [--no-open]
# It listens on 127.0.0.1 only and opens your browser unless --no-open. Build from the page, or from a shell with
#   bash scripts/make-iso.sh --profile iso-profiles/default
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
exec python3 -I tools/iso-studio/studio.py "$@"
