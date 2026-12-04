#!/bin/sh

set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
project_dir=$(CDPATH= cd -- "$script_dir/.." && pwd)
profile=${ANYKEEP_DEB_PROFILE:-qt6}

case "${1-}" in
  -h|--help)
    echo "Usage: $0 [qt6|qt6-noble] [gbp buildpackage arguments...]"
    exit 0
    ;;
  qt6|qt6-noble)
    profile=$1
    shift
    ;;
esac

case "$profile" in
  qt6|qt6-noble)
    ;;
  *)
    echo "Usage: $0 [qt6|qt6-noble] [gbp buildpackage arguments...]" >&2
    exit 2
    ;;
esac

cd "$project_dir"

sudo apt-get install -y git-buildpackage ccache
"$project_dir/packaging/build-deb" "$profile" -- sudo apt-get build-dep -y ./

# Match the package version to the Git-derived CMake library version without
# leaving changes to the tracked changelog (including pre-existing local edits).
changelog_backup=$(mktemp)
cp -p debian/changelog "$changelog_backup"
restore_changelog()
{
    cp -p "$changelog_backup" "$project_dir/debian/changelog"
    rm -f "$changelog_backup"
}
trap restore_changelog EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

python3 "$project_dir/.github/scripts/sync_debian_changelog_version.py"

export QT_SELECT=6
# Do not exec: the EXIT trap must restore the original changelog.
"$project_dir/packaging/build-deb" "$profile" -- \
  gbp buildpackage --git-ignore-branch --git-ignore-new -us -uc -j10 "$@"
