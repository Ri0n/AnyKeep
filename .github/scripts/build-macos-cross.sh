#!/usr/bin/env bash
# Build, deploy and package the application with target libraries only.
set -euo pipefail
target=$(cat macos-target.txt)
case "$ARCH" in arm64|x86_64) ;; *) exit 2 ;; esac
sdks=(/osxcross/SDK/MacOSX*.sdk)
test "${#sdks[@]}" -eq 1
sdk="${sdks[0]}"
export MACOSX_DEPLOYMENT_TARGET="$target"
# Fail before compiling the application if a locked SDK cannot support
# the intended deployment target or architecture.
mapfile -t iris_libraries < <(find iris-sdk/lib -maxdepth 1 -type f -name 'libiris-qt6*.dylib')
mapfile -t qca_libraries < <(find qca-sdk/lib -maxdepth 1 -type f -name 'libqca3-qt6.*.*.*.dylib')
test "${#iris_libraries[@]}" -gt 0
test "${#qca_libraries[@]}" -gt 0
python3 /opt/ci-toolkit/osxcross/macos_macho.py "$ARCH" "$target" \
  "${iris_libraries[@]}" "${qca_libraries[@]}" \
  qca-sdk/lib/libcrypto.3.dylib qca-sdk/lib/libssl.3.dylib \
  openssl-sdk/lib/libcrypto.3.dylib openssl-sdk/lib/libssl.3.dylib
# Preserve the compiler and target-only CMake discovery for libarchive.
ANYKEEP_OSXCROSS_ARCH="$ARCH" bash .github/scripts/build-libarchive-sdk.sh \
  -DZLIB_INCLUDE_DIR="$sdk/usr/include" \
  -DZLIB_LIBRARY="$sdk/usr/lib/libz.tbd" \
  -DICONV_INCLUDE_DIR="$sdk/usr/include" \
  -DLIBICONV_PATH="$sdk/usr/lib/libiconv.tbd"

# Some release ZIP tools omit dylib aliases. Restore the conventional QCA
# aliases needed by its exported CMake target and Mach-O load records.
shopt -s nullglob
qca_versions=(qca-sdk/lib/libqca3-qt6.*.*.*.dylib)
test "${#qca_versions[@]}" -eq 1
for alias in libqca3-qt6.3.dylib libqca3-qt6.dylib; do
  if [[ ! -e "qca-sdk/lib/$alias" ]]; then
    ln -s "$(basename "${qca_versions[0]}")" "qca-sdk/lib/$alias"
  fi
done
keychain="/opt/qtkeychain/$ARCH"
read -r keychain_version keychain_commit < <(python3 - <<'PY'
import json
with open("dependencies.lock.json", encoding="utf-8") as f:
    keychain = json.load(f)["qtkeychain"]
print(keychain["version"], keychain["commit"])
PY
)
metadata="$keychain/share/ci-toolkit/qtkeychain/sdk.txt"
grep -Fx "version=$keychain_version" "$metadata"
grep -Fx "commit=$keychain_commit" "$metadata"
grep -Fx "arch=$ARCH" "$metadata"
# The package deployment target must not be older than the SDK's.
keychain_min=$(sed -n 's/^min-macos=//p' "$metadata")
[[ "$keychain_min" =~ ^[0-9]+\.[0-9]+(\.[0-9]+)?$ ]]
test "$(printf '%s\n' "$keychain_min" "$target" | sort -V | head -n 1)" = "$keychain_min"
test -f "$keychain/lib/cmake/Qt6Keychain/Qt6KeychainConfig.cmake"
test -f "$keychain/lib/libqt6keychain.a"
export OSXCROSS_EXTRA_ROOTS="$PWD/qca-sdk;$PWD/iris-sdk;$PWD/openssl-sdk;$PWD/libarchive-sdk"
export OSXCROSS_BUILD_DIR="$PWD/build/package"
bash /opt/ci-toolkit/osxcross/configure.sh "$ARCH" "$target" \
  -DZLIB_INCLUDE_DIR="$sdk/usr/include" \
  -DZLIB_LIBRARY="$sdk/usr/lib/libz.tbd" \
  -DIconv_INCLUDE_DIR="$sdk/usr/include" \
  -DIconv_LIBRARY="$sdk/usr/lib/libiconv.tbd" \
  -DLibArchive_INCLUDE_DIR="$PWD/libarchive-sdk/include" \
  -DLibArchive_LIBRARY="$PWD/libarchive-sdk/lib/libarchive.a" \
  -DOPENSSL_ROOT_DIR="$PWD/openssl-sdk" \
  -DOPENSSL_INCLUDE_DIR="$PWD/openssl-sdk/include" \
  -DOPENSSL_CRYPTO_LIBRARY="$PWD/qca-sdk/lib/libcrypto.3.dylib" \
  -DOPENSSL_SSL_LIBRARY="$PWD/qca-sdk/lib/libssl.3.dylib" \
  -DOPENSSL_USE_STATIC_LIBS=OFF \
  -DANYKEEP_XMPP_BACKEND=IRIS \
  -DANYKEEP_QCA_SDK_ROOT="$PWD/qca-sdk" \
  -DANYKEEP_IRIS_SDK_ROOT="$PWD/iris-sdk" \
  -DANYKEEP_QTKEYCHAIN_SDK_ROOT="$keychain" \
  -DANYKEEP_BUILD_BUNDLED_QCA=OFF \
  -DANYKEEP_BUILD_BUNDLED_IRIS=OFF \
  -DANYKEEP_BUILD_BUNDLED_QXMPP=OFF \
  -DANYKEEP_BUILD_BUNDLED_QCORO=OFF \
  -DANYKEEP_BUILD_BUNDLED_QTKEYCHAIN=OFF \
  -DANYKEEP_INSTALL_PREBUILT_SDK_RUNTIME=ON \
  -DBUILD_TESTING=OFF
cmake --build build/package --parallel 4
cmake --install build/package --prefix "$PWD/stage"

app="$PWD/stage/anykeep.app"
test -d "$app"
frameworks="$app/Contents/Frameworks"
# Use the same canonical PlugIns directory as Qt and QCA. A separate
# lowercase plugins directory would collide on case-insensitive APFS,
# changing the signed resource paths when the DMG is mounted.
app_plugins="$app/Contents/PlugIns/anykeep"
providers="$app/Contents/PlugIns/qca3-qt6/crypto"
mkdir -p "$frameworks" "$app_plugins" "$providers" "$app/Contents/Resources/licenses"
find stage/lib -maxdepth 1 \( -type f -o -type l \) -name 'libanykeep*.dylib' -exec cp -a {} "$frameworks/" \;
if [[ -d stage/lib/anykeep ]]; then
  cp -a stage/lib/anykeep/. "$app_plugins/"
fi
# The toolkit resolves @rpath dylibs in Frameworks. Move both versioned
# libraries and their aliases, keeping the CPU modules beside localwhisper
# for the plugin's runtime selection.
whisper_cpu="$app_plugins/whisper-cpu"
if [[ -d "$whisper_cpu" ]]; then
  for library in whisper ggml ggml-base; do
    mv "$whisper_cpu/libanykeep-$library".*.dylib "$frameworks/"
  done
  test -s "$whisper_cpu/ggml-cpu-x64.so"
fi
find qca-sdk/lib -maxdepth 1 \( -type f -o -type l \) -name 'libqca*.dylib*' -exec cp -a {} "$frameworks/" \;
find iris-sdk/lib -maxdepth 1 \( -type f -o -type l \) -name 'libiris*.dylib*' -exec cp -a {} "$frameworks/" \;
find qca-sdk/lib/qca3-qt6/crypto -maxdepth 1 -type f -name '*.dylib' -exec cp -a {} "$providers/" \;
cp -a qca-sdk/lib/libcrypto.3.dylib qca-sdk/lib/libssl.3.dylib "$frameworks/"
cp qca-sdk/share/licenses/qca3/openssl/OpenSSL-LICENSE.txt "$app/Contents/Resources/licenses/"
test -s "$providers/libqca-ossl.dylib"
test -s "$frameworks/libqca3-qt6.3.dylib"
test -n "$(find "$frameworks" -type f -name 'libiris*.dylib' -print -quit)"
test -n "$(find "$frameworks" -type f -name 'libanykeep*.dylib' -print -quit)"
install_name_tool=$(sed -n 's/^CMAKE_INSTALL_NAME_TOOL:FILEPATH=//p' build/package/CMakeCache.txt)
test -x "$install_name_tool"
args=("$app" /opt/qt-target/current "$ARCH" "$target" "$install_name_tool"
      --qt-host /opt/qt-host/current --qml-root "$PWD/libanykeep/qml"
      --qml-module QtQuick.Controls --sqlite)
python3 /opt/ci-toolkit/osxcross/deploy.py "${args[@]}"
# The toolkit stages the entire QtQuick import tree, including unused styles
# which depend on Qt Widgets. The desktop explicitly selects Fusion instead.
# Remove the unused widget-backed style modules and their frameworks before
# signing; the toolkit's final audit rejects any unresolved Mach-O imports.
qml="$app/Contents/Resources/qml/QtQuick"
rm -rf "$app/Contents/PlugIns/styles"
rm -rf "$qml/Controls/Native" "$qml/Controls/macOS" "$qml/Controls/Windows" "$qml/NativeStyle"
for module in QtQuickControls2Native QtQuickControls2Macos QtQuickControls2MacOSStyleImpl \
              QtQuickControls2Windows QtQuickControls2WindowsStyleImpl QtQuickNativeStyle \
              QtWidgets QtQuickWidgets QtPrintSupport; do
  rm -rf "$frameworks/$module.framework"
done
if find "$app/Contents" -name 'QtWidgets.framework' -o -name 'QtQuickWidgets.framework' -o -name 'QtPrintSupport.framework' | grep -q .; then
  echo "Unexpected Qt Widgets framework in app bundle" >&2
  exit 1
fi
# Reject collisions before signing: a case-sensitive Linux staging tree
# must survive packaging into a macOS disk image unchanged.
python3 - "$app" <<'PY'
import os
import sys
import unicodedata

for directory, dirs, files in os.walk(sys.argv[1]):
    seen = {}
    for name in dirs + files:
        key = unicodedata.normalize("NFD", name).casefold()
        if key in seen:
            raise SystemExit(f"Case-insensitive bundle path collision: {directory}/{seen[key]} and {name}")
        seen[key] = name
PY
rcodesign sign "$app"
python3 /opt/ci-toolkit/osxcross/deploy.py "${args[@]}" --verify-only

# Use the DMG writer provided by the pinned ci-toolkit osxcross image.
# It generates a compressed read-only HFS+ image with an Applications link,
# without mounting anything or requiring a privileged container.
dmg="$PWD/anykeep-macos-$ARCH.dmg"
zapp dmg --no-config --app "$app" --title AnyKeep --format udzo --out "$dmg"
test -s "$dmg"
# Check the UDIF trailer on Linux. The PR packaging workflow also mounts
# the shipped image on macOS and verifies its contents with Apple tooling.
python3 - "$dmg" <<'PYDMG'
from pathlib import Path
import sys

path = Path(sys.argv[1])
with path.open("rb") as stream:
    stream.seek(-512, 2)
    if stream.read(4) != b"koly":
        raise SystemExit(f"Missing UDIF trailer: {path}")
print(path, path.stat().st_size, "bytes")
PYDMG
