# NextGenM 
## Note: I am not updating this anymore active because i dont have so much time if you wanne make PRs i still merge it 

**An open multiplayer platform for GTA VI, in the spirit of FiveM.**
Anyone can run their own server (for example on an Ubuntu VPS). On PS5, players open the **NextGenM** app from the home screen, add or select a server, and the launcher starts GTA VI already connected.

Two kinds of server:

- **Standard** – everyone in one world. Nothing to script, nothing to download.
- **Modded** – plus Lua resources like on a FiveM server (events, commands, threads, `fxmanifest.lua`) and files that clients download, checked and cached; client scripts run on every client, also on the PS5. Guide: [docs/SCRIPTING.md](docs/SCRIPTING.md).

Both provide a name, description and optional logo for server lists.

> [!CAUTION]
> ## ⚠️ Unofficial fan project – not made by Rockstar Games
> - **NextGenM is not affiliated with, endorsed, sponsored or approved by Rockstar Games, Take-Two Interactive or their partners in any way.** "Grand Theft Auto", "GTA" and "GTA VI" are trademarks of Take-Two Interactive.
> - **We do not encourage anyone to obtain the game illegally.** You need **your own, legally purchased** copy of GTA VI. Do not ask here for game copies, dumps, keys or download links; such requests will be deleted.
> - **This repository contains no game files, no game assets and no game code**, and none are distributed.
> - Meant for single-player saves and your own servers only. Do not use it with Rockstar's online services, to cheat, or to harm other people.
> - Use at your own risk: mods can damage saves or crash the game.

## Status

Game build supported so far: **GTA VI PPSA38500 01.002.001 on PS5** (jailbroken console).

| Part | Status |
|---|---|
| Network protocol v6 (UDP, platform neutral, reliable messages, file transfer, **encrypted**) | ✅ done, documented ([docs/PROTOCOL.md](docs/PROTOCOL.md)) |
| Server `ngm-server` (Rust): lobby, position relay, server list, timeouts, chat, console | ✅ done, tested |
| Server: **standard** and **modded** mode, name, description, **logo** | ✅ done, tested |
| Server: **Lua resources** like FiveM (fxmanifest, events, commands, threads, convars, files) | ✅ done, tested ([docs/SCRIPTING.md](docs/SCRIPTING.md)) |
| **Downloads** of resource files: SHA-256 checked, cached, speed limit, works with packet loss | ✅ done, tested (20 % loss in CI) |
| **Client scripts** (Lua 5.4, sandboxed) run on every client, use downloaded files (`LoadResourceFile`) | ✅ done, tested (desktop + CI), built into the PS5 payload |
| **Accounts** on both server kinds: log in / create once before joining, fixed account ids for save games, password never sent | ✅ done, tested (CI); the PS5 launcher handles account prompts; `account.txt` is only for direct payload use |
| **Encryption**: everything after joining (X25519 + ChaCha20-Poly1305), server key remembered like SSH, warning if it changes | ✅ done, tested (CI checks that passwords and chat are unreadable on the wire) |
| **More sync**: weapon, health, armour, aiming/shooting/crouching/dead, vehicle lights/siren/condition, view distance for many players, script functions and events for all of it | ✅ server, protocol, client core and scripts done, tested; PS5: jumping (from movement) only – the game addresses of the rest are still unknown |
| **Admins, bans, whitelist**: `/login`, `kick`/`ban`/`unban`/`bans`/`whitelist` in chat and console, kept on disk | ✅ done, tested (CI) |
| Scripting: `exports`, KVP store, hot reload, client commands, `BanPlayer`, `ExecuteCommand` | ✅ done, tested |
| Install on Ubuntu (systemd) – one script per server kind, Docker | ✅ |
| Client core (C): connect, player sync, server list, shared menu logic (with chat), movement logic, downloads | ✅ done, tested |
| Desktop simulator (test client without the game) | ✅ |
| PS5 payload: network, config, optional autoconnect, log file | ✅ tested on the console |
| PS5 launcher app: add/select servers, log in, prepare downloads, start GTA VI into the selected server | ✅ implemented; see [launcher guide](client/platforms/ps5-launcher/README.md) |
| PS5: read the local player (position, facing) | ✅ |
| PS5: show other players as characters (Jason for now) | ✅ seen on the console |
| PS5: characters walk and run with the game's own animation | ✅ tested on the console |
| PS5: characters are deleted when a player leaves | ✅ tested on the console |
| PS5: survives a game restart (finds the new game, makes the characters again) | ✅ tested on the console |
| PS5: vehicles (see others drive, ride along, they ride with you) | ✅ tested on the console (creating a vehicle can still fail now and then, see research notes) |
| PS5: teleport, vehicles and character models from scripts, chat (log + `chat.txt`), file cache | ✅ written, not yet tested on the console |
| PS5: native **Online Mode** entry inside GTA VI, chat box, notifications on screen | 🔜 planned; not needed to join through the NextGenM launcher |
| PS5: new 3D models/textures in the game | 🔜 research needed (see [docs/SCRIPTING.md](docs/SCRIPTING.md#what-the-console-can-do-with-downloaded-files--honestly)) |
| Xbox / PC | 🔜 prepared (same protocol, same client core) |

What works in game today: join a server, see the other players walk, run and drive, and ride along in each other's cars. Version 2.0 adds the server side for modding (scripts, commands, downloads) and its first uses on the console (teleport, vehicles, character models) – see the roadmap in [CHANGELOG.md](CHANGELOG.md).

## Try it on a PS5

1. Install a server (below) and note its address, or choose one from the official server list.
2. Install and open the **NextGenM** app from the PS5 home screen (setup and requirements: [launcher guide](client/platforms/ps5-launcher/README.md)).
3. Choose **+ Add server** and enter its IP/domain and optional port, or select a listed server. Log in or create an account if prompted; you can continue without a central account, though a server may require its own account.
4. The launcher connects and downloads any required files, then starts GTA VI. The game joins the selected server; starting GTA VI normally from the home screen still starts single player.

The payload's `autoconnect.txt`, `account.txt` and `chat.txt` remain available for direct/manual payload testing, but are not needed for the launcher flow. Details: [PS5 payload guide](client/platforms/ps5/README.md).

## Install a server (Ubuntu / Debian)

**Standard server** (everyone in one world):

```sh
curl -fsSL https://raw.githubusercontent.com/skbenni/NextGenM/main/deploy/install-standard.sh | sudo bash
```

**Modded server** (scripts and downloads, with two example resources):

```sh
curl -fsSL https://raw.githubusercontent.com/skbenni/NextGenM/main/deploy/install-modded.sh | sudo bash
```

The scripts install `ngm-server` to `/opt/nextgenm`, create `/etc/nextgenm/server.toml`, set up the systemd service `nextgenm` and open UDP port **27450** in `ufw` (if active). The modded one puts the resources into `/var/lib/nextgenm/resources`. Running the other script later switches the server over (the config is kept). Without a release they build from source.

Name, description and logo: `name`, `description` and `logo = "logo.png"` (a PNG or JPEG next to the config, at most 256 KiB) in `server.toml`.

Admins: `admins = ["name:You"]` or `admin_password` (then `/login <password>` in the chat); bans and the whitelist: see [docs/SCRIPTING.md](docs/SCRIPTING.md#admins-bans-whitelist).

```sh
sudo nano /etc/nextgenm/server.toml     # name, description, max players ...
sudo systemctl restart nextgenm
journalctl -u nextgenm -f               # logs
```

Server at home behind a router: forward **UDP 27450**.

Encryption needs nothing to set up. On the first start the server creates its key (`/var/lib/nextgenm/server_key`) and logs its fingerprint. Players remember it on their first join. Keep that file when you move or reinstall the server: with a new key, every player gets a warning that the key changed (which is also what a man in the middle would cause).

**Docker:**

```sh
docker build -t nextgenm .                                          # standard
docker build -t nextgenm-modded --build-arg NGM_MODE=modded .       # modded
docker run -d --name nextgenm -p 27450:27450/udp -v nextgenm-data:/var/lib/nextgenm nextgenm
```

**By hand:**

```sh
cargo build --release -p ngm-server
./target/release/ngm-server --print-config > server.toml          # or --print-config-modded
./target/release/ngm-server --config server.toml                  # console: type help
```

## Launcher and in-game menus

On PS5, add or select the server in the **NextGenM** home-screen app before GTA VI starts. The launcher prepares the connection and downloads server files, then starts GTA VI already joined. A native **Online Mode** entry in GTA VI's main or pause menu, with in-game chat and notices, is not implemented yet and is not required for this launcher flow.

The shared menu logic is implemented in `client/core/src/ngm_menu.c` and can be tried without a console:

```sh
cmake -S client -B client/build && cmake --build client/build
./client/build/ngm-sim menu 127.0.0.1 Tester            # walk through the menu
./client/build/ngm-sim join 127.0.0.1 Lucia --platform ps5
./client/build/ngm-sim join 127.0.0.1 Lucia --at -2270 -5709 4.5 --radius 3   # walk in a circle there
./client/build/ngm-sim query play.example.com --logo logo.png
./client/build/ngm-sim join 127.0.0.1 Lucia --cache ./cache --chat "/players" --event assets-demo:hello "Hi"
```

## Layout

```
protocol/            Rust: protocol (encode/decode)                 ─┐ same format,
client/core/         C: protocol, client, server list, menu, movement ─┘ tested against each other in CI
server/              Rust: ngm-server (lobby, Lua scripting in server/src/script)
client/platforms/
  ps5/               PS5 payload (ps5-payload-sdk)
  desktop-sim/       test client and reference implementation of the game interface
deploy/              install-standard.sh, install-modded.sh, systemd service, example configs,
                     example resources (deploy/resources)
docs/                protocol, scripting, architecture, research notes, console automation
tools/               PC helpers for the PS5 (probe, redeploy, watchdog)
```

Details and the way to Xbox/PC crossplay: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).
How the game was researched (with evidence for every claim): [docs/research/PPSA38500.md](docs/research/PPSA38500.md).

## Development

```sh
cargo test --all                                   # protocol + server + central
cmake -S client -B client/build && cmake --build client/build && ctest --test-dir client/build
cargo build --release -p ngm-server -p ngm-central
scripts/interop-test.sh target/release/ngm-server client/build/ngm-sim target/release/ngm-central
```

PS5 payloads are built in CI (GitHub Actions). Every change is listed in [CHANGELOG.md](CHANGELOG.md).

## License

MIT, see [LICENSE](LICENSE). Some parts carry extra conditions from their sources (below).

### Credits and third-party work

- **Creating characters on PS5** (`client/platforms/ps5/gta6_ped.c`: the route through the game's creation queue, the call cave, the call stub and the creation adapter) comes from the
  [GTA VI Web Menu](https://github.com/firmanjml/gta6-web-menu), which builds on
  [GTA VI Live Mods](https://github.com/0xOthmanGTA/GTA6-Live-Mods) by **0x6162** and
  [Basic Menu](https://github.com/OnlyMoisties/basic-menu-src) by **XeMo**. Thank you!
  Their conditions apply to these parts as well: credit, the project stays public and open source, no selling.
- **Native names and ids**: the GTA VI NativeDB from [ScriptHook VI](https://github.com/modpapi/scripthook-vi) (CC BY 4.0), as shipped with [ViceHook](https://github.com/0x000NULL/vicehook). The handler addresses for our build were found in our own analysis and are checked at run time.
- **How other players' characters are walked** (one "go straight" order aimed ahead, pace from speed, snap only when far): learned from the analysis of LeonidaMenu v0.6 in [GotTwoApples](https://github.com/TideOPL/GotTwoApples) (`docs/research/leonida/NOTES.md`) by TideOPL and contributors. Our code is written from scratch; no GotTwoApples code is used.
- **Native call context, game addresses and the vehicle route** (creation request, vehicle pool, delete) learned from [OpenLeonidaLoader](https://github.com/bizkut/OpenLeonidaLoader) by bizkut; every address re-checked against our own dump and tested on the console. No code is copied.
- Console automation: [PS5 DevLoop](https://github.com/griches/PS5_DevLoop).
- [Lua](https://www.lua.org/) 5.4.7 (MIT), bundled unchanged in `client/vendor/lua` for client scripts.
- Server scripting: Lua 5.4 through [mlua](https://github.com/mlua-rs/mlua); the resource format (`fxmanifest.lua`) and the script API names follow [FiveM](https://docs.fivem.net/) so FiveM scripters feel at home. No FiveM code is used.
