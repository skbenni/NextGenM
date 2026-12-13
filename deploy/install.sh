#!/usr/bin/env bash
# NextGenM Server – Installation auf Ubuntu/Debian (systemd).
#
#   curl -fsSL https://raw.githubusercontent.com/testaccount2109/NextGenM/main/deploy/install.sh | sudo bash
#
# oder aus einem geklonten Repo:  sudo ./deploy/install.sh
#
# Optionen (Umgebungsvariablen):
#   NGM_VERSION=v0.1.0   bestimmte Release-Version statt der neuesten
#   NGM_FROM_SOURCE=1    aus dem Quellcode bauen (installiert Rust, falls nötig)
set -euo pipefail

REPO="testaccount2109/NextGenM"
PREFIX=/opt/nextgenm
CONF_DIR=/etc/nextgenm
SERVICE=/etc/systemd/system/nextgenm.service

die() { echo "Fehler: $*" >&2; exit 1; }
info() { echo "==> $*"; }

[ "$(id -u)" -eq 0 ] || die "bitte mit sudo ausführen"
command -v systemctl >/dev/null || die "systemd wird benötigt"

# Run from a cloned repo? (When piped through bash there is no script file.)
SRC_ROOT=""
if [ -n "${BASH_SOURCE[0]:-}" ] && [ -f "${BASH_SOURCE[0]}" ]; then
  SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  if [ -f "$SCRIPT_DIR/../Cargo.toml" ] && [ -d "$SCRIPT_DIR/../server" ]; then SRC_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"; fi
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

get_binary() {
  local arch target url
  arch="$(uname -m)"
  case "$arch" in
    x86_64) target="x86_64-unknown-linux-gnu" ;;
    aarch64|arm64) target="aarch64-unknown-linux-gnu" ;;
    *) die "Architektur $arch wird nicht als fertiges Paket angeboten – NGM_FROM_SOURCE=1 verwenden" ;;
  esac
  if [ -n "${NGM_VERSION:-}" ]; then
    url="https://github.com/$REPO/releases/download/$NGM_VERSION/ngm-server-$target.tar.gz"
  else
    url="https://github.com/$REPO/releases/latest/download/ngm-server-$target.tar.gz"
  fi
  info "lade $url"
  curl -fsSL "$url" -o "$TMP/ngm.tar.gz" || return 1
  curl -fsSL "$url.sha256" -o "$TMP/ngm.tar.gz.sha256" || die "Prüfsumme fehlt im Release"
  (cd "$TMP" && echo "$(cut -d' ' -f1 ngm.tar.gz.sha256)  ngm.tar.gz" | sha256sum -c --quiet) || die "Prüfsumme stimmt nicht"
  tar -xzf "$TMP/ngm.tar.gz" -C "$TMP"
  [ -x "$TMP/ngm-server" ] || die "Archiv enthält kein ngm-server"
  BIN="$TMP/ngm-server"
}

build_from_source() {
  local root="$SRC_ROOT"
  if [ -z "$root" ]; then
    command -v git >/dev/null || { apt-get update -q && apt-get install -yq git; }
    git clone --depth 1 "https://github.com/$REPO.git" "$TMP/src"
    root="$TMP/src"
  fi
  if ! command -v cargo >/dev/null; then
    info "installiere Build-Werkzeuge und Rust"
    apt-get update -q && apt-get install -yq build-essential curl
    curl -fsSL https://sh.rustup.rs | sh -s -- -y --profile minimal
    # shellcheck disable=SC1091
    . "$HOME/.cargo/env"
  fi
  info "baue ngm-server (kann einige Minuten dauern)"
  (cd "$root" && cargo build --release -p ngm-server)
  BIN="$root/target/release/ngm-server"
}

BIN=""
if [ "${NGM_FROM_SOURCE:-0}" = "1" ]; then
  build_from_source
elif ! get_binary; then
  info "kein fertiges Release gefunden – baue aus dem Quellcode"
  build_from_source
fi

info "installiere nach $PREFIX"
id nextgenm >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin nextgenm
install -d -m 0755 "$PREFIX" "$CONF_DIR"
install -m 0755 "$BIN" "$PREFIX/ngm-server"

if [ ! -f "$CONF_DIR/server.toml" ]; then
  "$PREFIX/ngm-server" --print-config > "$CONF_DIR/server.toml"
  info "Konfiguration angelegt: $CONF_DIR/server.toml"
else
  info "bestehende Konfiguration bleibt: $CONF_DIR/server.toml"
fi
chmod 0644 "$CONF_DIR/server.toml"

if [ -n "$SRC_ROOT" ] && [ -f "$SRC_ROOT/deploy/nextgenm.service" ]; then
  install -m 0644 "$SRC_ROOT/deploy/nextgenm.service" "$SERVICE"
else
  curl -fsSL "https://raw.githubusercontent.com/$REPO/main/deploy/nextgenm.service" -o "$SERVICE"
  chmod 0644 "$SERVICE"
fi

PORT="$(sed -n 's/^[[:space:]]*port[[:space:]]*=[[:space:]]*\([0-9]\+\).*/\1/p' "$CONF_DIR/server.toml" | head -1)"
PORT="${PORT:-27450}"
if command -v ufw >/dev/null && ufw status 2>/dev/null | grep -q "Status: active"; then
  info "öffne UDP-Port $PORT in ufw"
  ufw allow "$PORT/udp" >/dev/null
fi

systemctl daemon-reload
systemctl enable --now nextgenm.service
systemctl restart nextgenm.service
sleep 1
systemctl --no-pager --lines=5 status nextgenm.service || true

cat <<MSG

NextGenM-Server läuft auf UDP-Port $PORT.
  Konfiguration:  $CONF_DIR/server.toml   (danach: sudo systemctl restart nextgenm)
  Logs:           journalctl -u nextgenm -f
  Im Spiel:       Online Modus → Server hinzufügen → <IP-oder-Domain>:$PORT
Hinter einem Router muss UDP $PORT an diesen Server weitergeleitet werden.
MSG
