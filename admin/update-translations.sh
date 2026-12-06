#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
shopt -s nullglob
case "${1:-}" in
    "") history=(-no-obsolete) ;;
    --keep-obsolete) history=(-disable-heuristic sametext -disable-heuristic similartext) ;;
    *) echo "Usage: $0 [--keep-obsolete]" >&2; exit 2 ;;
esac

# Prefer Qt 6 on Debian/Ubuntu even when Qt 5 is also installed.
if [[ -z "${LUPDATE:-}" ]]; then
    if [[ -x /usr/lib/qt6/bin/lupdate ]]; then
        LUPDATE=/usr/lib/qt6/bin/lupdate
    elif command -v lupdate6 >/dev/null; then
        LUPDATE=lupdate6
    else
        LUPDATE=lupdate
    fi
fi
if ! command -v "$LUPDATE" >/dev/null; then
    echo "Qt 6 lupdate not found; install Qt Linguist tools or set LUPDATE." >&2
    exit 1
fi

# Options must precede directories: lupdate scans them as it parses arguments.
# Exclude GJS (GNOME Shell); our QML JavaScript helpers have no Qt translations.
options=(-extensions cpp,h,ui,qml -I libanykeep -I plugins/xmpppubsub "${history[@]}")
desktop_catalogs=(translations/anykeep_*.ts)
mobile_catalogs=(src/mobile/translations/anykeep_mobile_*.ts)

# Include all plugins, both Plasma applets and the mobile shell in the shared
# catalog regardless of which CMake targets are enabled.
"$LUPDATE" "${options[@]}" libanykeep plugins src -ts "${desktop_catalogs[@]}"

# Retain existing mobile translations of shared QML as well as shell strings.
# The mobile translator is installed after the shared translator.
"$LUPDATE" "${options[@]}" src/mobile libanykeep/qml -ts "${mobile_catalogs[@]}"
