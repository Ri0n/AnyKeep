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
ANYKEEP_PROSODY_PASSWORD=$(openssl rand -hex 20)
ANYKEEP_FIRST_PASSWORD=$(openssl rand -hex 20)
ANYKEEP_SECOND_PASSWORD=$(openssl rand -hex 20)
export ANYKEEP_PROSODY_PASSWORD ANYKEEP_FIRST_PASSWORD ANYKEEP_SECOND_PASSWORD
export ANYKEEP_PROSODY_CA="$dir/cert.pem"
export QT_QPA_PLATFORM=offscreen QSG_RHI_BACKEND=software XDG_DATA_HOME="$dir/profile"
prosodyctl --config "$dir/prosody.cfg.lua" register notes local.test "$ANYKEEP_PROSODY_PASSWORD"
prosodyctl --config "$dir/prosody.cfg.lua" register first local.test "$ANYKEEP_FIRST_PASSWORD"
prosodyctl --config "$dir/prosody.cfg.lua" register second local.test "$ANYKEEP_SECOND_PASSWORD"
prosody -F --config "$dir/prosody.cfg.lua" &
pid=$!
for i in {1..50}; do
  kill -0 "$pid"
  if (echo >/dev/tcp/127.0.0.1/15222) 2>/dev/null; then
    timeout 240 "$1" recoverKeyAndSyncNotes -v1
    # Exercise QtKeychain without ever touching a developer's desktop session.
    export HOME="$dir/home" XDG_CONFIG_HOME="$dir/config" XDG_RUNTIME_DIR="$dir/runtime"
    export XDG_CURRENT_DESKTOP=GNOME
    mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$XDG_RUNTIME_DIR"
    unset GNOME_KEYRING_CONTROL GNOME_KEYRING_PID DBUS_SESSION_BUS_ADDRESS
    timeout 240 dbus-run-session -- bash -euc '
      openssl rand -hex 24 | gnome-keyring-daemon --unlock --components=secrets
      gnome-keyring-daemon --start --components=secrets
      export ANYKEEP_PROSODY_ISOLATED_KEYRING=1
      exec "$1" independentStorageInstances -v1
    ' _ "$1"
    exit 0
  fi
  sleep 0.2
done
echo "Prosody did not start on loopback" >&2
exit 1
