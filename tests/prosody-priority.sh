#!/usr/bin/env bash
set -euo pipefail
umask 077
test -x "$1"
dir=$(mktemp -d)
trap 'if [[ -n ${pid:-} ]]; then kill "$pid" || true; wait "$pid" || true; fi; rm -rf "$dir"' EXIT
mkdir "$dir/data"
openssl req -newkey rsa:2048 -nodes -x509 -days 1 -subj /CN=local.test \
  -addext subjectAltName=DNS:local.test -keyout "$dir/key.pem" -out "$dir/cert.pem" 2>/dev/null
cat > "$dir/prosody.cfg.lua" <<EOF
data_path = "$dir/data"
pidfile = "$dir/prosody.pid"
interfaces = { "127.0.0.1" }
c2s_ports = { 15222 }
s2s_ports = {}
modules_enabled = { "disco"; "roster"; "saslauth"; "tls"; "pep"; "smacks"; "ping"; }
modules_disabled = { "s2s" }
c2s_require_encryption = true
authentication = "internal_hashed"
pep_max_items = 10000
log = { info = "*console" }
VirtualHost "local.test"
ssl = { key = "$dir/key.pem"; certificate = "$dir/cert.pem" }
EOF
export ANYKEEP_LIVE_PASSWORD=$(openssl rand -hex 20)
export ANYKEEP_LIVE_CA="$dir/cert.pem"
export QT_QPA_PLATFORM=offscreen QSG_RHI_BACKEND=software
dpkg-query -W prosody
for name in zero negative; do
  prosodyctl --config "$dir/prosody.cfg.lua" register "$name" local.test "$ANYKEEP_LIVE_PASSWORD"
done
prosody -F --config "$dir/prosody.cfg.lua" &
pid=$!
for i in {1..50}; do
  kill -0 "$pid"
  if (echo >/dev/tcp/127.0.0.1/15222) 2>/dev/null; then break; fi
  sleep 0.2
done
result=0
for priority in 0 -1; do
  echo "Testing presence priority $priority"
  export ANYKEEP_TEST_PRIORITY="$priority"
  export XDG_DATA_HOME="$dir/profile$priority"
  timeout 240 "$1" prosodyPriority -v1 || result=1
done
exit "$result"
