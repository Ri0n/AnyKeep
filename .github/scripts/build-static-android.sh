#!/usr/bin/env bash
set -euo pipefail
build=build/android-arm64-v8a
export PATH="$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH"
python3 -m unittest discover -s .github/scripts -p 'test_inspect_android_apk.py'
python3 -m unittest discover -s .github/scripts -p 'test_xmpp_qml_theme.py'
python3 -m venv "$RUNNER_TEMP/anykeep-conan"
export PATH="$RUNNER_TEMP/anykeep-conan/bin:$PATH"
pip install 'conan>=2,<3' cmake==3.31.6
grep -Fx "$(jq -r .qtkeychain.android_source.commit dependencies.lock.json)" "$SDK/qtkeychain/QTKEYCHAIN-SDK-COMMIT.txt"
grep -Fx "$(jq -r .qt.toolchain_version dependencies.lock.json)" "$SDK/qtkeychain/QT-SDK-VERSION.txt"
grep -Fx "$(jq -r .qt.toolchain_version dependencies.lock.json)" "$SDK/qca/QT-SDK-VERSION.txt"
grep -Fx "$(jq -r .qca.commit dependencies.lock.json)" "$SDK/qca/QCA-SDK-COMMIT.txt"
grep -Fx "$(jq -r '.cyrus_sasl | "\(.version)-\(.revision) \(.sha256["android-arm64-v8a"])"' dependencies.lock.json)" "$SDK/sasl/sasl.lock"
# Prevent host OpenSSL private dependencies from leaking into the Android link.
export PKG_CONFIG_LIBDIR="$SDK/lib/pkgconfig"
unset PKG_CONFIG_PATH
cmake -DCMAKE_TOOLCHAIN_FILE="$SDK/lib/cmake/Qt6/qt.toolchain.cmake" -S . -B "$build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE="-DNDEBUG -Os -ffunction-sections -fdata-sections" \
  -DQT_HOST_PATH="$QT_ROOT_DIR" -DANDROID_STL=c++_static -DANDROID_PLATFORM=android-28 \
  -DOPENSSL_ROOT_DIR="$SDK" -DOPENSSL_USE_STATIC_LIBS=ON -DFFMPEG_DIR="$SDK" \
  -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
  -DANYKEEP_BUILD_MOBILE=ON -DANYKEEP_USE_CONAN=ON -DANYKEEP_XMPP_BACKEND=IRIS \
  -DANYKEEP_QTKEYCHAIN_SDK_ROOT="$SDK/qtkeychain" -DANYKEEP_ALLOW_SOURCE_DEPENDENCY_FALLBACKS=ON \
  -DANYKEEP_QCA_SDK_ROOT="$SDK/qca" -DANYKEEP_BUILD_BUNDLED_QCA=OFF -DANYKEEP_BUILD_BUNDLED_IRIS=ON -DBUILD_TESTING=OFF
cmake --build "$build" --target anykeep_mobile --parallel 4
test ! -d "$build/_deps/qca"
for archive in libqca-ossl.a libqca-cyrus-sasl.a libsasl2.a; do
  grep -Fq "$archive(" "$build/app.map" || { echo "::error::Missing $archive"; exit 1; }
done
if grep -Fq 'libqca-android.a(' "$build/app.map"; then
  echo "::error::Unexpected QCA Android provider in XMPP APK"
  exit 1
fi
if grep -Eq "/qmltooling/|libQt6(Widgets|Test|QuickControls2(FluentWinUI3|Imagine|Fusion|Universal))" "$build/app.map"; then
  echo "::error::Unexpected desktop style or tooling in static APK"
  exit 1
fi
ccache --show-stats
for plugin in QAndroidIntegrationPlugin QTlsBackendOpenSSL QAndroidMediaPlugin QFFmpegMediaPlugin QtQuickControls2MaterialStylePlugin QtQuickControls2BasicStylePlugin QGifPlugin qca_ossl qca_cyrus_sasl; do
  grep -Fq "qt_static_plugin_${plugin}()" "$build/app.map" || { echo "Missing $plugin"; exit 1; }
done
app=$(find "$build" -name libanykeep_arm64-v8a.so -print -quit)
llvm-strip --strip-unneeded "$app" -o "$build/application.so"
stat --format="%s bytes in static application" "$build/application.so"
llvm-readelf -d "$build/application.so" | grep NEEDED
tools=$(find "$ANDROID_SDK_ROOT/build-tools" -name aapt | sort -V | tail -1)
ndk="$ANDROID_SDK_ROOT/ndk/27.2.12479018"
if [[ ! -e "$ndk" ]]; then ln -s "$ANDROID_NDK_ROOT" "$ndk"; fi
python3 "$SDK/package.py" "$SDK" "$build" "$build/android-build" "$(basename "$(dirname "$tools")")" src/mobile
(cd "$build/android-build" && bash gradlew assembleRelease)
apk="$build/android-build/build/outputs/apk/release/android-build-release-unsigned.apk"
"$tools" dump permissions "$apk" | tee "$build/permissions.txt"
for permission in INTERNET ACCESS_NETWORK_STATE RECORD_AUDIO; do
  grep -Fq "name='android.permission.$permission'" "$build/permissions.txt"
done
