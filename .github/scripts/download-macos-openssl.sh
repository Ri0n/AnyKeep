#!/usr/bin/env bash
# Download the exact OpenSSL SDK selected by the resolved QCA release.
set -euo pipefail
gh api -H 'Accept: application/vnd.github.raw+json' \
  "repos/psi-im/qca/contents/dependencies.lock.json?ref=$QCA_TAG" > qca-dependencies.json
read -r version revision digest target < <(python3 - <<'PY'
import json
lock = json.load(open("qca-dependencies.json"))["macos_openssl"]
print(lock["version"], lock["revision"], lock["sha256"], lock["deployment_target"])
PY
)
tag="deps-openssl-$version-$revision"
asset="${tag#deps-}-macos-$ARCH.tar.gz"
mkdir -p openssl-sdk openssl-download
gh release download "$tag" --repo psi-im/qca -p "$asset" -p "$asset.sha256" -D openssl-download
(cd openssl-download && sha256sum -c "$asset.sha256")
tar -xzf "openssl-download/$asset" -C openssl-sdk
grep -Fx "openssl=$version" openssl-sdk/openssl-bundle.txt
grep -Fx "macos-deployment-target=$target" openssl-sdk/openssl-bundle.txt
grep -Fx "arch=$ARCH" openssl-sdk/openssl-bundle.txt
grep -Fx "source-sha256=$digest" openssl-sdk/openssl-bundle.txt
grep -Fx "linkage=shared" openssl-sdk/openssl-bundle.txt
test -f openssl-sdk/include/openssl/ssl.h
test -f qca-sdk/lib/libcrypto.3.dylib
test -f qca-sdk/lib/libssl.3.dylib
printf '%s\n' "$target" > macos-target.txt
