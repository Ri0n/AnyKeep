#!/usr/bin/env bash
# Build the pinned ZIP transport SDK outside AnyKeep's CMake configure.
set -euo pipefail
read -r version checksum < <(python3 - <<'PY'
import json
with open('dependencies.lock.json', encoding='utf-8') as f:
    archive = json.load(f)['libarchive']
print(archive['version'], archive['sha256'])
PY
)
curl --fail --location --retry 5 --retry-all-errors \
  "https://github.com/libarchive/libarchive/releases/download/v${version}/libarchive-${version}.tar.xz" \
  -o libarchive-source.tar.xz
python3 - "$checksum" <<'PY'
import hashlib
import sys
with open('libarchive-source.tar.xz', 'rb') as f:
    digest = hashlib.sha256()
    for chunk in iter(lambda: f.read(1024 * 1024), b''):
        digest.update(chunk)
    if digest.hexdigest() != sys.argv[1]:
        raise SystemExit('libarchive source checksum mismatch')
PY
mkdir -p libarchive-source
tar -xJf libarchive-source.tar.xz --strip-components=1 -C libarchive-source
if [[ -n "${ANYKEEP_OSXCROSS_ARCH:-}" ]]; then
  export OSXCROSS_SOURCE_DIR="$PWD/libarchive-source"
  export OSXCROSS_BUILD_DIR="$PWD/libarchive-build"
  configure=(bash /opt/ci-toolkit/osxcross/configure.sh "$ANYKEEP_OSXCROSS_ARCH" "$(cat macos-target.txt)")
else
  configure=(cmake -S libarchive-source -B libarchive-build -G Ninja)
fi
"${configure[@]}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
  -DCMAKE_INSTALL_PREFIX="$PWD/libarchive-sdk" \
  -DCMAKE_INSTALL_LIBDIR=lib \
  -DBUILD_SHARED_LIBS=OFF \
  -DENABLE_ZLIB=ON \
  -DENABLE_OPENSSL=OFF -DENABLE_MBEDTLS=OFF -DENABLE_NETTLE=OFF \
  -DENABLE_LIBB2=OFF -DENABLE_LZ4=OFF -DENABLE_LZO=OFF \
  -DENABLE_LZMA=OFF -DENABLE_ZSTD=OFF -DENABLE_BZip2=OFF \
  -DENABLE_LIBXML2=OFF -DENABLE_EXPAT=OFF -DENABLE_LIBGCC=OFF \
  -DENABLE_PCREPOSIX=OFF -DENABLE_PCRE2POSIX=OFF \
  -DENABLE_ACL=OFF -DENABLE_XATTR=OFF \
  -DENABLE_TAR=OFF -DENABLE_CPIO=OFF -DENABLE_CAT=OFF -DENABLE_UNZIP=OFF \
  -DENABLE_TEST=OFF -DENABLE_WERROR=OFF "$@"
cmake --build libarchive-build --parallel 4
cmake --install libarchive-build
test -f libarchive-sdk/include/archive.h
test -f libarchive-sdk/lib/libarchive.a
