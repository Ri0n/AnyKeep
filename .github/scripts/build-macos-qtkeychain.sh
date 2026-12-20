#!/usr/bin/env bash
# Native macOS CI still runs on Apple hardware; use the same locked source as
# the toolkit image without publishing or downloading a separate SDK release.
set -euo pipefail
read -r version commit < <(python3 - <<'PY'
import json
with open("dependencies.lock.json", encoding="utf-8") as f:
    keychain = json.load(f)["qtkeychain"]
print(keychain["version"], keychain["commit"])
PY
)
[[ "$commit" =~ ^[0-9a-f]{40}$ ]]
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
curl -fsSL --retry 5 --retry-all-errors \
    "https://github.com/frankosterfeld/qtkeychain/archive/$commit.tar.gz" -o "$work/source.tar.gz"
mkdir "$work/source"
tar -xzf "$work/source.tar.gz" --strip-components=1 -C "$work/source"
grep -F "set(QTKEYCHAIN_VERSION $version)" "$work/source/CMakeLists.txt"
cmake -S "$work/source" -B "$work/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=14.4 \
    -DCMAKE_INSTALL_PREFIX="$PWD/qtkeychain-sdk" \
    -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_INSTALL_INCLUDEDIR=include \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF -DBUILD_WITH_QT6=ON \
    -DBUILD_TEST_APPLICATION=OFF -DBUILD_TRANSLATIONS=OFF -DLIBSECRET_SUPPORT=OFF
cmake --build "$work/build" --parallel 4
cmake --install "$work/build"
test -f qtkeychain-sdk/lib/libqt6keychain.a
test -f qtkeychain-sdk/include/qt6keychain/keychain.h
test -f qtkeychain-sdk/lib/cmake/Qt6Keychain/Qt6KeychainConfig.cmake
mkdir -p qtkeychain-sdk/licenses
cp "$work/source/COPYING" qtkeychain-sdk/licenses/COPYING
