#!/usr/bin/env bash
# End-to-end test: Rust server + C clients (PS5 and PC platform ids) over UDP.
# Usage: scripts/interop-test.sh <ngm-server> <ngm-sim>
set -euo pipefail
SERVER="$1"; SIM="$2"
PORT=27499
LOG="$(mktemp -d)"
# shellcheck disable=SC2329  # called via trap
cleanup() { kill "$SP" 2>/dev/null || true; rm -rf "$LOG"; }

printf 'port = %s\nname = "CI"\n' "$PORT" > "$LOG/server.toml"
"$SERVER" --config "$LOG/server.toml" > "$LOG/server.log" 2>&1 &
SP=$!
trap cleanup EXIT
sleep 1

"$SIM" query "127.0.0.1:$PORT"
"$SIM" join "127.0.0.1:$PORT" Lucia --platform ps5 --seconds 5 --expect 1 > "$LOG/a.log" 2>&1 & A=$!
"$SIM" join "localhost:$PORT" Jason --platform pc --seconds 5 --expect 1 > "$LOG/b.log" 2>&1 & B=$!
"$SIM" menu "127.0.0.1:$PORT" MenuTester > "$LOG/menu.log" 2>&1 & M=$!

rc=0
wait "$A" || rc=1
wait "$B" || rc=1
wait "$M" || rc=1
for f in a b menu server; do echo "==== $f"; cat "$LOG/$f.log"; done
grep -q "Jason (PC)" "$LOG/a.log" || { echo "Lucia hat Jason nicht gesehen"; rc=1; }
grep -q "Lucia (PS5)" "$LOG/b.log" || { echo "Jason hat Lucia nicht gesehen"; rc=1; }
[ $rc -eq 0 ] && echo "Interop-Test bestanden"
exit $rc
