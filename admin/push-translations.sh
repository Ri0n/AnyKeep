#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
if [[ "${1:-}" != source ]]; then
    echo "Usage: $0 source [resource IDs]" >&2
    echo "Publish target translations from an isolated, reviewed upload directory (see admin/README.md)." >&2
    exit 2
fi
shift
# Do not forward arbitrary options that could enable target uploads or force.
for resource in "$@"; do
    if [[ "$resource" == -* ]]; then
        echo "Unexpected option: $resource" >&2
        exit 2
    fi
done
if [[ "$(git branch --show-current)" != master ]]; then
    echo "Switch to master before publishing translations to the production Transifex resources." >&2
    exit 1
fi
if [[ -n "$(git status --porcelain -- .tx translations src/mobile/translations)" ]]; then
    echo "Commit translation and configuration changes before publishing." >&2
    exit 1
fi
exec tx push --source "$@"
