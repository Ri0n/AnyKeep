#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
case "${1:-}" in
    source) mode=--source ;;
    *) echo "Usage: $0 source [resource IDs]" >&2
       echo "Publish target translations from an isolated, reviewed upload directory (see admin/README.md)." >&2
       exit 2 ;;
esac
shift
# Do not forward arbitrary options that could enable target uploads or force.
for resource in "$@"; do
    case "$resource" in
        o:rion:p:anykeep:r:ad3aa8e1d8064a38907c4731de6d7948|o:rion:p:anykeep:r:ddf1633a0e1074b98a0ad511c40ce794) ;;
        *) echo "Unknown resource: $resource" >&2; exit 2 ;;
    esac
done
if [[ "$(git branch --show-current)" != master ]]; then
    echo "Switch to master before publishing translations to the production Transifex resources." >&2
    exit 1
fi
if [[ -n "$(git status --porcelain -- .tx translations src/mobile/translations)" ]]; then
    echo "Commit translation and configuration changes before publishing." >&2
    exit 1
fi
exec tx push "$mode" "$@"
