#!/usr/bin/env bash
# End-to-end test: Rust server + C clients (PS5 and PC platform ids) over UDP.
#   1. standard server: two players see each other, menu flow
#   2. modded server: logo in the server list, example resources (scripts,
#      chat commands, events, teleport), file downloads with SHA-256 check
#   3. the same download through a proxy that loses 20 % of all packets
#   4. encryption, 5. central accounts (tickets, character names, launcher hand-over)
# Sections 1–4 use server accounts (accounts = "local"); 5 the central server.
# Usage: scripts/interop-test.sh <ngm-server> <ngm-sim> <ngm-central>
set -euo pipefail
SERVER="$1"; SIM="$2"; CENTRAL="$3"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LOG="$(mktemp -d)"
PIDS=()
# shellcheck disable=SC2329  # called via trap
cleanup() { for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null || true; done; rm -rf "$LOG"; }
trap cleanup EXIT
rc=0
fail() { echo "FAIL: $*"; rc=1; }

# ------------------------------------------------------------ 1. standard
printf 'port = 27499\nname = "CI"\naccounts = "local"\ndata_dir = "%s"\n' "$LOG/standard-data" > "$LOG/standard.toml"
"$SERVER" --config "$LOG/standard.toml" > "$LOG/standard.log" 2>&1 &
PIDS+=($!)
sleep 1
"$SIM" query "127.0.0.1:27499" | tee "$LOG/query.log"
grep -q "Kind:        Standard" "$LOG/query.log" || fail "standard server not shown as Standard"
"$SIM" join "127.0.0.1:27499" Lucia --platform ps5 --seconds 9 --expect 1 > "$LOG/a.log" 2>&1 & A=$!
"$SIM" join "localhost:27499" Jason --platform pc --seconds 9 --expect 1 > "$LOG/b.log" 2>&1 & B=$!
"$SIM" menu "127.0.0.1:27499" MenuTester > "$LOG/menu.log" 2>&1 & M=$!
wait "$A" || fail "Lucia"
wait "$B" || fail "Jason"
wait "$M" || fail "menu"
grep -q "Jason (PC)" "$LOG/a.log" || fail "Lucia did not see Jason"
grep -q "Lucia (PS5)" "$LOG/b.log" || fail "Jason did not see Lucia"
grep -q "MenuTester: Hello from the menu" "$LOG/a.log" || fail "chat from the menu did not arrive"
# accounts: every player got one; the menu created its account through the UI
grep -q "Account: Lucia (id" "$LOG/a.log" || fail "Lucia has no account"
grep -q "Account MenuTester created" "$LOG/menu.log" || fail "account screen in the menu"
"$SIM" join "127.0.0.1:27499" Lucia --seconds 2 --password wrong-password > "$LOG/wrongpw.log" 2>&1 && fail "wrong password accepted"
grep -q "Wrong password" "$LOG/wrongpw.log" || fail "wrong password not reported"

# ------------------------------------------------------------ 2. modded
mkdir -p "$LOG/modded"
cp -r "$ROOT/deploy/resources" "$LOG/modded/resources"
mkdir -p "$LOG/modded/resources/big/data"
head -c 1500000 /dev/urandom > "$LOG/modded/resources/big/data/blob.bin"
printf "files { 'data/*' }\n" > "$LOG/modded/resources/big/fxmanifest.lua"
printf '\x89PNG\r\n\x1a\n' > "$LOG/modded/logo.png"
head -c 5000 /dev/urandom >> "$LOG/modded/logo.png"
cat > "$LOG/modded/server.toml" <<TOML
mode = "modded"
port = 27498
accounts = "local"
character_names = false
admin_password = "ci-admin-pass"
data_dir = "data"
name = "CI Modded"
description = "Scripts and downloads"
logo = "logo.png"
[convars]
motd = "Welcome to CI"
TOML
"$SERVER" --config "$LOG/modded/server.toml" > "$LOG/modded.log" 2>&1 &
PIDS+=($!)
sleep 1
"$SIM" query "127.0.0.1:27498" --logo "$LOG/logo-got.png" | tee "$LOG/mquery.log"
grep -q "Kind:        Modded" "$LOG/mquery.log" || fail "modded server not shown as Modded"
grep -q "Downloads:   3 files" "$LOG/mquery.log" || fail "server list does not show the downloads"
cmp -s "$LOG/logo-got.png" "$LOG/modded/logo.png" || fail "logo differs"
"$SIM" join "127.0.0.1:27498" Lucia --platform ps5 --seconds 6 --expect 1 --cache "$LOG/cache-a" --expect-files 3 \
  --chat "/players" --chat "Hallo" --chat "/tp 1 2 3" --event assets-demo:hello "from CI" > "$LOG/ma.log" 2>&1 & A=$!
"$SIM" join "127.0.0.1:27498" Jason --platform pc --seconds 6 --expect 1 --cache "$LOG/cache-b" --expect-files 3 > "$LOG/mb.log" 2>&1 & B=$!
wait "$A" || fail "modded: Lucia"
wait "$B" || fail "modded: Jason"
grep -q "Welcome to CI" "$LOG/ma.log" || fail "playerJoining script did not run"
grep -q "Lucia, #. Jason\|Jason, #. Lucia" "$LOG/ma.log" || fail "/players command"
grep -q "\[chat\]    Lucia: Hallo" "$LOG/mb.log" || fail "chat did not reach Jason"
grep -q "\[teleport\] 1.0 2.0 3.0" "$LOG/ma.log" || fail "/tp did not teleport"
grep -q "assets-demo:spawn" "$LOG/ma.log" || fail "client event did not arrive"
grep -q "Lucia says: from CI" "$LOG/modded.log" || fail "client event did not reach the server script"
# admins and bans: Lucia logs in and bans Victim, who is thrown out and refused
"$SIM" join "127.0.0.1:27498" Victim --seconds 8 > "$LOG/victim.log" 2>&1 & V=$!
sleep 1.5
"$SIM" join "127.0.0.1:27498" Lucia --seconds 3 --chat "/bans" --chat "/login ci-admin-pass" --chat "/ban name:Victim 1h testing bans" --chat "/bans" > "$LOG/admin.log" 2>&1 || fail "admin session"
wait "$V" && fail "Victim was not removed"
grep -q "/bans is only for admins" "$LOG/admin.log" || fail "admin command allowed without login"
grep -q "You are an admin now" "$LOG/admin.log" || fail "/login"
grep -q "#1 Victim (name:victim)" "$LOG/admin.log" || fail "/bans list"
grep -q "Banned for 1 h 0 min: testing bans" "$LOG/victim.log" || fail "Victim did not see why"
"$SIM" join "127.0.0.1:27498" Victim --seconds 2 > "$LOG/victim2.log" 2>&1 && fail "banned Victim could join again"
grep -q "You are banned for .*: testing bans" "$LOG/victim2.log" || fail "ban reason not shown on joining"
[ -s "$LOG/modded/data/bans.json" ] || fail "bans.json not written"
# the client script ran, used the downloaded file, moved the player and answered
grep -q "Client scripts running" "$LOG/ma.log" || fail "client scripts did not start"
grep -q "2 spawn points from the downloaded file" "$LOG/ma.log" || fail "client script did not read the downloaded file"
grep -q "\[teleport\] -22[67]0.0" "$LOG/ma.log" || fail "client script did not move the player"
grep -q "Lucia says: loaded 2 spawn points" "$LOG/modded.log" || fail "client script did not answer the server"

# ------------------------------------------------------------ 3. 20 % loss
python3 "$ROOT/scripts/lossy_proxy.py" 27497 27498 0.20 40 > "$LOG/proxy.log" &
PIDS+=($!)
sleep 0.5
"$SIM" join "127.0.0.1:27497" Lossy --seconds 25 --cache "$LOG/cache-c" --expect-files 3 \
  --chat "eins" --chat "zwei" --chat "drei" > "$LOG/mc.log" 2>&1 || fail "download through 20 % loss"
"$SIM" join "127.0.0.1:27498" Witness --seconds 3 > /dev/null 2>&1 || true

# ------------------------------------------------------------ 4. encryption and sync
# Everything after joining is encrypted: a password, a chat line and an
# admin password must not appear in what goes over the wire.
printf 'port = 27496\nname = "CI Secure"\naccounts = "local"\nadmin_password = "geheim-admin-77"\ndata_dir = "%s"\n' "$LOG/secure-data" > "$LOG/secure.toml"
"$SERVER" --config "$LOG/secure.toml" > "$LOG/secure.log" 2>&1 &
SECURE=$!; PIDS+=("$SECURE")
python3 "$ROOT/scripts/lossy_proxy.py" 27495 27496 0 14 "$LOG/wire.bin" > "$LOG/proxy2.log" &
PIDS+=($!)
sleep 1
"$SIM" join "127.0.0.1:27495" Lucia --seconds 9 --expect 1 --known "$LOG/known.txt" --password "sehr-geheim-99" \
  --chat "streng vertraulich 4711" --chat "/login geheim-admin-77" > "$LOG/s1.log" 2>&1 & S1=$!
"$SIM" join "127.0.0.1:27495" Jason --seconds 9 --expect 1 --known "$LOG/known.txt" --weapon A2719263 --car 1A57DBC37E9F7092 \
  > "$LOG/s2.log" 2>&1 & S2=$!
wait "$S1" || fail "Lucia (encrypted)"
wait "$S2" || fail "Jason (encrypted)"
sleep 0.5
grep -q "You are an admin now" "$LOG/s1.log" || fail "admin login over the encrypted connection"
grep -q "streng vertraulich 4711" "$LOG/s2.log" || fail "chat did not arrive encrypted"
[ -s "$LOG/wire.bin" ] || fail "nothing recorded on the wire"
for secret in "sehr-geheim-99" "streng vertraulich" "geheim-admin-77" "CI Secure"; do
  if grep -aq "$secret" "$LOG/wire.bin"; then
    # the server name is public (server list, WELCOME); the rest must not be
    [ "$secret" = "CI Secure" ] || fail "'$secret' readable on the wire"
  elif [ "$secret" = "CI Secure" ]; then fail "test broken: the public server name should be visible"; fi
done
# the key the clients pinned is the server's
FP=$(grep -o 'fingerprint=[0-9a-f:]*' "$LOG/secure.log" | head -1 | cut -d= -f2)
[ -n "$FP" ] || fail "server did not log its key fingerprint"
grep -q "Encrypted: server key $FP" "$LOG/s1.log" || fail "client fingerprint differs from the server's"
[ "$(wc -l < "$LOG/known.txt")" = 1 ] || fail "known_servers file should have one line"
# more sync: Lucia sees Jason's weapon, health and car lights
grep -q "Jason health 100 armour 0 weapon A2719263.* lights" "$LOG/s1.log" || fail "weapon/health/vehicle state not synced"
# a new server key (reinstall or someone in between) is refused until trusted
"$SIM" join "127.0.0.1:27496" Lucia --seconds 2 --known "$LOG/known.txt" --password "sehr-geheim-99" > /dev/null 2>&1 \
  || fail "direct join"
kill "$SECURE"; wait "$SECURE" 2>/dev/null || true
rm "$LOG/secure-data/server_key"
"$SERVER" --config "$LOG/secure.toml" > "$LOG/secure2.log" 2>&1 &
PIDS+=($!)
sleep 1
"$SIM" join "127.0.0.1:27496" Lucia --seconds 3 --known "$LOG/known.txt" --password "sehr-geheim-99" > "$LOG/s3.log" 2>&1 \
  && fail "a changed server key was accepted"
grep -q "server's key changed" "$LOG/s3.log" || fail "no warning about the changed key"
"$SIM" trust "127.0.0.1:27496" --known "$LOG/known.txt" > /dev/null || fail "trust"
"$SIM" join "127.0.0.1:27496" Lucia --seconds 3 --known "$LOG/known.txt" --password "sehr-geheim-99" > "$LOG/s4.log" 2>&1 \
  || fail "join after trusting the new key"

# ------------------------------------------------------------ 5. central accounts
"$CENTRAL" --data "$LOG/central" --print-keys > "$LOG/keys.txt"
CKEY=$(head -1 "$LOG/keys.txt" | awk '{print $NF}')
"$CENTRAL" --data "$LOG/central" --udp 127.0.0.1:27490 --http 127.0.0.1:27489 > "$LOG/central.log" 2>&1 &
PIDS+=($!)
mkdir -p "$LOG/cmod"
cp -r "$ROOT/deploy/resources" "$LOG/cmod/resources"
printf 'mode = "modded"\nport = 27488\nname = "CI Central"\ndata_dir = "data"\ncentral_key = "%s"\n' "$CKEY" > "$LOG/cmod/server.toml"
"$SERVER" --config "$LOG/cmod/server.toml" > "$LOG/cmod.log" 2>&1 &
PIDS+=($!)
printf 'port = 27487\nname = "CI Central Std"\ndata_dir = "%s"\ncentral_key = "%s"\n' "$LOG/cstd-data" "$CKEY" > "$LOG/cstd.toml"
"$SERVER" --config "$LOG/cstd.toml" > "$LOG/cstd.log" 2>&1 &
PIDS+=($!)
sleep 1
# one account (created on the first login) for both servers; a name only on the modded one
"$SIM" join "127.0.0.1:27488" Lucia --central 127.0.0.1:27490 --password "lucia-pw-1" --character "Lucia Caminos" \
  --seconds 4 --cache "$LOG/cache-d" > "$LOG/c1.log" 2>&1 || fail "central: modded join"
grep -q "Account created" "$LOG/c1.log" || fail "central: account not created"
grep -q "\[character\] Lucia Caminos" "$LOG/c1.log" || fail "central: character name not accepted"
"$SIM" join "127.0.0.1:27487" Lucia --central 127.0.0.1:27490 --password "lucia-pw-1" --seconds 3 > "$LOG/c2.log" 2>&1 \
  || fail "central: standard join with the same account"
grep -q "Logged in" "$LOG/c2.log" || fail "central: second login"
grep -q "\[character\]" "$LOG/c2.log" && fail "central: a standard server asked for a character"
"$SIM" join "127.0.0.1:27487" Lucia --central 127.0.0.1:27490 --password "wrong-pw-1" --seconds 2 > "$LOG/c3.log" 2>&1 \
  && fail "central: wrong password accepted"
grep -q "Wrong password" "$LOG/c3.log" || fail "central: wrong password not reported"
# the launcher: account, pick the server, character name, then the "game" joins with the ticket
"$SIM" launcher "127.0.0.1:27488" Jason --central 127.0.0.1:27490 --character "Jason Duval" > "$LOG/launcher.log" 2>&1 \
  || fail "central: launcher flow"
grep -q 'character "Jason Duval"' "$LOG/launcher.log" || fail "central: launcher did not hand over the character"
grep -q "\[game\] joined" "$LOG/launcher.log" || fail "central: game could not join with the handed-over ticket"
grep -q "name=Jason Duval" "$LOG/cmod.log" || fail "central: character name not on the server"
# website API: log in with the browser's key, list a server, see it in the public list
KEY=$(python3 -c "import hashlib;print(hashlib.pbkdf2_hmac('sha256',b'lucia-pw-1',b'NextGenM central'+b'lucia',20000).hex())")
TOKEN=$(curl -sf -X POST http://127.0.0.1:27489/api/login -H 'Content-Type: application/json' \
  -d "{\"name\":\"Lucia\",\"key\":\"$KEY\"}" | python3 -c "import sys,json;print(json.load(sys.stdin)['token'])") || fail "central: web login"
curl -sf -X POST http://127.0.0.1:27489/api/servers -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' \
  -d '{"name":"CI Central","host":"127.0.0.1","port":27488,"mode":"modded"}' > /dev/null || fail "central: add server"
curl -sf http://127.0.0.1:27489/api/servers | grep -q '"port":27488' || fail "central: public server list"

for f in query.log a.log b.log menu.log wrongpw.log standard.log mquery.log ma.log mb.log mc.log admin.log victim.log victim2.log modded.log s1.log s2.log s3.log secure.log central.log c1.log c2.log c3.log launcher.log cmod.log; do
  echo "==== $f"; grep -v '^\[update' "$LOG/$f" || true
done
[ $rc -eq 0 ] && echo "Interop test passed"
exit $rc
