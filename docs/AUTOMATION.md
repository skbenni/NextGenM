# Driving the PS5 automatically (tests without a person at the console)

Tested on 2026-12-13/14, firmware 13.60.

| What | Tool | Command |
|---|---|---|
| Start / close the game | `ngm-probe` (port 9050) | `tools/ngm_probe.py <ip> cmd "launch PPSA38500"`, `cmd kill`, `cmd app` |
| Restart after a crash | `tools/ngm_watch.py` | `python tools/ngm_watch.py <ip>` (log: `~/nextgenm-logs/watch.log`) |
| Replace the NextGenM payload | `tools/ps5_redeploy.py` | `python tools/ps5_redeploy.py <ip> nextgenm.elf` |
| Read the payload's log | FTP (port 2121) | `/data/nextgenm/client.log` |
| Use the controller | [PS5 DevLoop](https://github.com/griches/PS5_DevLoop) (port 9112, GPL-3.0, separate tool) | `tools/ps5loop.py open`, `seq right cross wait:1000`, `close` |
| Screenshot | PS5 DevLoop | `tools/ps5loop.py shot` → `captures/shot-*.jpg` |
| A second player | desktop simulator | `ngm-sim join <server> Tester --at X Y Z --radius 3` |

Setup:

1. Get the payloads from CI: `gh run download <run> -D ~/nextgenm-payloads` (artifacts `ps5-payloads`, `ps5-devloop`).
2. Replace the probe: `tools/ngm_probe.py <ip> cmd quit`, then `deploy …/ngm-probe.elf`.
3. Load DevLoop: `tools/ngm_probe.py <ip> deploy …/ps5loop.elf`. Its PC side is a clone at the same commit (`118000a`) with `.env` containing `PS5_HOST=<ip>`.

Notes:

- `ps5loop.py open` disconnects the real controller; the PS button brings it back.
- `shot` holds Create for 1.2 s and deletes the picture from the gallery afterwards. Without HDR it is a JPEG. The resize step needs ImageMagick (`magick`); without it the original is kept.
- `cmd kill` answers `ERR kill 80940017` but the game still closes; wait about 12 s before `launch`, otherwise the console shows "cannot start".
- After a launch the game continues the last save into the world by itself (about 45 s).
- When the game camera turns cinematic (idle), a short push on the right stick brings the play camera back.

## Web controller

A desktop-simulator player that you steer live from a browser, for testing what other players (a PS5, another sim) see without a console in your hands:

```sh
./client/build/ngm-sim web 127.0.0.1:27450              # then open http://127.0.0.1:8080/
./client/build/ngm-sim web play.example.com --port 8090 --listen 0.0.0.0   # reachable from a phone on the LAN
```

The page creates the player (name, optional account and password, spawn position, car model and weapon as hex keys) and joins the server as a normal client – same handshake, encryption and protocol as the console; "Join again" replaces the player, PS or "Leave server" disconnects. Options: `--port N` (8080), `--listen ADDR` (127.0.0.1), `--known FILE`, `--cache DIR`, `--verbose`.

| Input | On foot | In a vehicle |
|---|---|---|
| Left stick | move: light push walks, full push runs | X steers |
| Right stick | X turns, Y aims up/down while aiming | – |
| L3 (tap the stick) / R3 | sprint on/off / – | – / door open on/off |
| Cross / Circle / Square | jump / crouch on/off / reload | – |
| Triangle | get in (form's car, default `1A57DBC37E9F7092`) | get out |
| L2 / R2 | aim / shoot | brake, reverse / throttle (up to 40 m/s) |
| L1 / R1 | previous / next weapon: unarmed, `A2719263`, the form's weapon | same |
| D-pad up / down / left / right | vehicle lights / engine / horn (held) / siren | same |
| Touchpad | high beam | same |
| Options / Create / PS | chat box (chat and /commands) / debug view / leave the server | same |
| Sliders | health (0 = dead), armour, vehicle condition (0 = destroyed) | |

Every flag of `PlayerState` (docs/PROTOCOL.md) can be set this way. Sticks work by touch (both at once) and mouse, buttons by touch, mouse and Tab + Space; a gamepad (browser Gamepad API) and the keyboard work too: WASD move, J/L turn, I/K aim, Space jump, C crouch, R reload, F car, Z aim, X shoot, Q/E weapon, Shift sprint, V door, arrows D-pad, G high beam, T chat, F2 debug, Home leave. Without input for 0.5 s (tab closed) the player stops.

A watcher shows what arrives: `ngm-sim join <server> Watcher --verbose` prints a `[change]` line whenever another player's flags, weapon, health, armour or vehicle change.

Security: by default the page is reachable only from this PC. With `--listen 0.0.0.0` anyone on the network can steer the player and read the password typed into the page (plain HTTP). Only one page should steer at a time.
