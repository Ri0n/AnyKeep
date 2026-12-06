#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
if [[ "$(git branch --show-current)" != master ]]; then
    echo "Switch to master before publishing translations to the production Transifex resources." >&2
    exit 1
fi
if [[ -n "$(git status --porcelain -- .tx translations src/mobile/translations)" ]]; then
    echo "Commit translation and configuration changes before publishing." >&2
    exit 1
fi
exec tx push -s -t -a "$@"
