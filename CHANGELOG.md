# Changelog

All notable changes to NextGenM. Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), versions: [Semantic Versioning](https://semver.org/).
Changes to the network format also raise the protocol version (see `docs/PROTOCOL.md`).

## [Unreleased]

### Added
- The official central account server runs at `195.20.239.157` (UDP 27460 for consoles; website API at `https://195-20-239-157.sslip.io`). Clients use it and pin its key; game servers accept its tickets by default. Deploy files: `deploy/central/` (systemd unit, nginx block).
- Research notes: added `docs/research/PSXNET-GAME-INTERFACE.md` with psxnet's GTA VI game-interface facts (fingerprints, pose/CNPC layout, time/weather codec) marked proven or hypothesis, and translated `docs/research/PSXNET-0.5.0-BETA-RE.md` to English.
- Research notes: documented the embedded PSXNET bridge ELF and GTA VI game-interface findings in `docs/research/PSXNET-BRIDGE.md`.

### Fixed
- Website: when the login has expired (e.g. after the account server restarted), adding a server or changing the password now returns to the sign-in form instead of only showing "Please log in".
- PS5 launcher: the character-name step was blocked while connected (only Circle reached the menu); the menu now always takes the buttons.
- PS5 launcher: after a payload restart the app opens the menu again, which also drops an autoconnect connection ([#11](https://github.com/skbenni/NextGenM/issues/11)).
- PS5: a second NextGenM payload no longer starts. Before, the app could load its own copy next to a running one; both joined with the same account and kicked each other. The launcher port is now the lock (tried for 10 s), and the app loads its copy only after 3 s without an answer.
- PS5: a teleport (e.g. the server's spawn point) that arrives before GTA VI has loaded is done once the player has been there for 5 s, instead of being dropped. Joining through the launcher always hits this.

## [2.1.0] – 2026-12-15

**Protocol version 6** (encryption, more sync, central accounts): update server and payload together.

### Known issues
- PS5 launcher app: if the payload was already on a server through `autoconnect.txt`, opening the app could go straight back to the home screen and start GTA VI ([#11](https://github.com/skbenni/NextGenM/issues/11)). A fix is in this release but not yet tested on a console; delete `/data/nextgenm/autoconnect.txt` before using the app to be safe.
- The central account server is not online yet. Until it is, servers use their own accounts (`accounts = "local"`) automatically, and the website's account page says so.

### Security
- Client scripts: `load` accepted precompiled Lua bytecode, which Lua does not check – a server could reach any memory of a client. `load` now takes text only.
- Client scripts: the 2 s stop could be caught with `pcall`/`xpcall`/`coroutine.resume`, so a loop around `pcall` froze the client. The stop now passes through them (test included).
- Server: the per-IP rate counters were never removed, so packets with faked sender addresses grew the server's memory without end. Only the last second is kept now.
- Server: one player could fill the shared script event queue and so drop everyone else's events; each player may now send 50 script events per second.
- Server: after 10 wrong passwords an account refuses logins for 30 s, doubling with every further wrong one (before, a guesser could simply reconnect after the kick at 5 tries).
- Client: a server could make a client store any amount of files; a client now stores at most 512 MiB per server.

### Added
- **Central accounts** (`central/`, `ngm-central`): one NextGenM account for every server. The console logs in once and gets a signed ticket (Ed25519) that game servers check, so no server password is needed. `accounts = "central"` is the default, with a fallback to server accounts while no `central_key` is set. Modded servers let every player choose a first and last name (`character_names`).
- **Official server list**: owners add their servers from the website; the list comes from the central server.
- **Website** (`site/`, GitHub Pages): install guide for players and hosts, source code download, every release with its own changelog and direct downloads, the official server list, and an account page (create account, log in, add your server, change password). The password is turned into a key in the browser and never sent.
- PS5: **NextGenM launcher app** (title PPSA99450, `client/platforms/ps5-launcher/`). It shows login and server list in the style of GTA VI's pause menu, with its own on-screen keyboard. After a join it shows "Preparing assets and scripts" with the server's download, then starts GTA VI already joined. If the payload is not running, the app loads it through the ELF loader. Starting GTA VI normally stays single player. Install the title folder with ShadowMountPlus.
- Payload: line protocol for the launcher on 127.0.0.1:27461 (`ngm_ipc.h`: status, view, open, key, text, cancel, join, leave), with tests.
- **Encryption.** Everything after joining is encrypted and protected against changes: X25519 key exchange in HELLO/WELCOME, then ChaCha20-Poly1305 for every packet (new `SEALED` packet), per-direction keys, counters and a replay window. This covers account creation and login, chat, admin passwords and positions. The server has a long-term key (`data_dir/server_key`, created on first start, fingerprint in the log); clients remember it per server (`known_servers.txt`, like SSH) and refuse a changed key with a warning – in the menu pressing the server again trusts the new key, the simulator has `ngm-sim trust`. HELLO is padded to 1100 bytes (no amplification). Crypto in C for the console (`ngm_crypto.c`, X25519, ChaCha20-Poly1305, no dependencies), RustCrypto on the server; both tested against the RFC 7748/8439 vectors, against each other with fixed bytes, and with 400 random inputs against Python's `cryptography`.
- **More sync.** `PlayerState` carries the weapon in hand, health, armour, aim pitch, flags for aiming, shooting, crouching, reloading and dead, and for vehicles engine, lights, high beam, siren, horn, open door, destroyed, body and engine condition (255 = unknown).
- **View distance** for full servers: players within `near_distance` (300 m) get every update, up to `stream_distance` (1500 m) every `far_every`-th tick (4), farther ones none. `stream_distance = 0` turns it off.
- **Scripts:** `GetPlayerHealth`, `GetPlayerArmour`, `GetPlayerWeapon`, `IsPlayerAiming/Shooting/Jumping/Crouching/Reloading/Dead/InVehicle`, `GetPlayerVehicleState` on the server and (for players the client sees) in client scripts; events `ngm:playerDied`, `ngm:playerEnteredVehicle`, `ngm:playerLeftVehicle`.
- PS5: **jump and crouch sync.** The payload sends the player's jump (`IS_PED_JUMPING`) and crouch (the height of the ped's collision in the ped pool; `IS_PED_DUCKING` does not see it), every 100 ms. Other players' peds crouch and stand up with `FORCE_PED_MOTION_STATE` (checked every second, kept while walking) and jump with `TASK_JUMP` while they move; from standing they are put in the run state for the jump and back to idle when the game reports the landing. Without these natives (other game version) a jump is still guessed from the movement. Health, weapon, aiming and vehicle lights are sent as "unknown" until their game addresses are found.
- Simulator: `--known FILE`, `--weapon HEX`, prints the server's fingerprint and what it sees of others.
- CI: the interop test records the traffic and checks that a password, a chat line and the admin password are not readable on the wire, that the client's fingerprint is the server's, that a changed server key is refused and accepted after `trust`, and that weapon, health and car lights reach other players. Example configs are loaded in the tests.

### Changed
- Docker keeps `/var/lib/nextgenm` (accounts, bans, server key) in a volume.
- The account and admin password warnings about unencrypted traffic are gone (the traffic is encrypted now).

### Also in this release (protocol 4: accounts)
- **Accounts on both kinds of server** (`accounts = true`, default): before joining, every player logs in or creates an account once; until then they are not in the world. Each account gets a fixed id for save games (`GetPlayerAccountId`), bans and admins (`account:<id>`); the player's name is the account name. The password never leaves the client: PBKDF2-HMAC-SHA256 key, login by HMAC over a per-session nonce; the server stores the key in `data_dir/accounts.json`. A second login ends the first session; 5 wrong tries end the session; 180 s to log in.
- **Account screen** in the Online Mode menu (log in, create account with repeated password, leave), opening by itself; passwords marked as hidden input; logins remembered per server (`accounts_file`, keys only).
- PS5: `account.txt` (name, password) logs in or creates the account until the in-game menu is drawn; remembered in `accounts.txt`.
- Simulator: `--account`, `--password`; the menu test creates an account through the account screen.
- HMAC-SHA256 and PBKDF2 in the C core, tested against RFC vectors and the server.
- Pending messages (e.g. why) are sent before a player is kicked.
- **Admins, bans, whitelist.** Identifiers like on FiveM (`ip:…`, `name:…`); admins from `admins` in the config, `/login <password>` (`admin_password`) or the console (`admin <id>`). `kick`, `ban <id> [30m|2h|7d|perm] [reason]`, `unban <identifier|#n>`, `bans`, `whitelist on|off|add|remove|list` in the chat (admins) and the console. Bans and the whitelist are kept in `bans.json` / `whitelist.json` in the new `data_dir`. Banned players see the reason and the time left (REJECT reasons 6 and 7, no protocol change).
- Restricted resource commands (`RegisterCommand(…, true)`) work for admins in the chat.
- **Scripting:** `exports` between resources, a key/value store per resource (`SetResourceKvp…`/`GetResourceKvp…`, kept in `data_dir/kvp/`), `hot_reload` (resources restart when their files change), `BanPlayer`, `IsPlayerAdmin`, `GetPlayerIdentifiers`, `ExecuteCommand`.
- **Client scripts:** `RegisterCommand` (commands that run on the client), `ExecuteCommand`.
- CI: the interop test logs in an admin, bans a player and checks that they are thrown out and refused with the reason.

### Changed (protocol 4)
- The release workflow attaches its files to a release that was made by hand, and can be started by hand.

### Fixed
- `kick` also takes a player's name (`kick Jason`, `kick name:Jason`, case ignored, one player online must match); before only the id worked, which chat users do not see.
- PS5: the payload no longer dies at start when an earlier run left a vehicle behind. Removing leftovers read the vehicle with `gta6_veh_read(..., NULL, NULL, ...)`, which wrote through the NULL pitch/roll pointers. Proven on the console: with such an `entities.txt` every payload (also 2.0) died right after "Logging in"; without its vehicle line it started. `gta6_veh_read` now takes NULL for any output. Leftover peds are now also saved with their model and only deleted when that slot still holds it (as vehicles already were); lines from older payloads are skipped.
- PS5: a newly made ped without a script reference is removed and made again later instead of being moved by writing into it. Seen once right after a model change (`SetPlayerModel`), followed by a game crash; the cause is not proven.
- PS5: other players' cars drive like cars: the copy's engine runs, and while it points the right way it is driven through its wheels (`SET_VEHICLE_FORWARD_SPEED`, the wheels turn) with the front wheels steered from the sender's turn rate (`SET_VEHICLE_STEER_BIAS`), instead of the body being pushed. Only when it points more than about 6° off is it set as before. The steering direction (+ = left) is a hypothesis until seen on screen.
- PS5: other players' cars lag less and jump less. Measured on the console, a copy following a car at 12 m/s on a 60 m curve made only 7.6 m/s on average and jumped (set in place) 24 times in 20 s: it slows down between our pushes. Moving copies are now pushed every 50 ms instead of 100 ms, are only set in place when they are more than 6 m or 0.75 s of the sender's travel off (was a fixed 6 m, half a second at 12 m/s), and their rotation is only set when they point more than about 6° off. (The game's driver AI, `TASK_VEHICLE_DRIVE_TO_COORD` / `TASK_VEHICLE_DRIVE_WANDER`, did not move our copies in tests, so it is not used.)

## [2.0.0] – 2026-12-14

Everything since 0.1.0: vehicles and the game integration on the PS5, and the
server side for modding. **Protocol version 3: 0.x/1.x clients and servers
cannot join 2.0 ones – update server and payload together.**

### Added – servers
- **Two kinds of server.** `mode = "standard"`: everyone in one world, nothing to script or download. `mode = "modded"`: everything of standard plus scripts and downloads. The server list shows the kind. **One install script per kind**: `deploy/install-standard.sh` and `deploy/install-modded.sh` (running the other one switches an installed server over); Docker: `--build-arg NGM_MODE=modded`; example configs `deploy/server.toml` and `deploy/server-modded.toml` (`ngm-server --print-config-modded`).
- **Server name, description (up to 255 bytes) and logo** (PNG/JPEG up to 256 KiB, `logo = "logo.png"`) in the server list. Clients load the logo without a session, check its SHA-256 and cache it; logo requests are padded, so the server is no amplifier.
- **Lua resources like on a FiveM server** (modded servers, Lua 5.4): a folder with an `fxmanifest.lua` (`server_script(s)`, `client_script(s)`, `shared_script(s)`, `files` with `*`/`**` patterns). Events (`AddEventHandler`, `RegisterNetEvent`, `TriggerEvent`, `TriggerClientEvent`, `CancelEvent`), built-in events (`playerConnecting`, `playerJoining`, `playerDropped`, `chatMessage`, `onResourceStart/Stop`), `RegisterCommand` (chat `/commands` and the console, console-only commands), `CreateThread`/`Wait`/`SetTimeout`, player functions (`GetPlayers`, `GetPlayerName`, `GetPlayerCoords`, `GetPlayerVehicle`, `DropPlayer`, `SetPlayerModel`, `TeleportPlayer`, `SpawnVehicle`, `SendNotice`, `SendChatMessage`, …), `GetConvar`/`GetConvarInt` from `[convars]`, `LoadResourceFile`/`SaveResourceFile`, `json`. Every resource has its own Lua state; a call longer than 2 s is stopped; a broken resource is skipped. Guide: `docs/SCRIPTING.md`.
- **Example resources** `basic` (`/help`, `/players`, `/tp`, `/car`, `/me`, welcome message, join/leave messages) and `assets-demo` (files for clients, client and net events).
- **Downloads of resource files**: on joining a client gets the list (size, SHA-256), downloads what is not in its cache, checks every file and reports back; then `playerJoining` runs. Speed limit per player (`download_rate_kb`), total limit (`max_download_mb`), 64 MiB per file. Restarting a resource sends the new files to everyone online.
- **Chat**: reliable, in order, rate limited (`chat_per_10s`); scripts can hide messages.
- **Server console** (when run in a terminal): `players`, `say`, `kick`, `resources`, `start`/`stop`/`restart <resource>`, and every command a resource registered.

### Added – connection (protocol v3)
- **Reliable messages** (`REL`/`ACK`): numbered, acknowledged with a selective 32-bit mask, repeated with a timeout from the measured round trip, delivered in order. Used for chat, script events, notices, players leaving (was an unreliable packet) and the file list.
- **File transfer** (`FETCH`/`CHUNK`): 1 KiB chunks, up to 256 in flight, each missing chunk asked for again on its own when overdue; the server paces with a queue instead of dropping requests. Tested in CI through a proxy that loses 20 % of all packets (5 MB in ~6–9 s there, a few seconds without loss).
- **Faster**: default tick rate 30 (was 20), clients send 30 states per second; between full rounds (every second) snapshots carry only players whose state changed; bigger socket buffers (server 4 MiB, client 1 MiB); the server takes every waiting datagram before answering; clients ignore snapshots older than the last one (UDP reordering).
- `INFO` carries the logo, the downloads and the server kind; `ROSTER` the character model chosen by a script.

### Added – client core and simulator
- `ngm_client_send_chat`, `ngm_client_send_event`, `ngm_client_downloads`, `ngm_client_file_path`, `ngm_client_server_description`; a cache directory in the client config.
- `ngm_game_api`: `remote_spawn` gets the character model; new optional `chat`, `teleport`, `spawn_vehicle`, `server_event`, `file_ready`. Built-in client events `ngm:teleport`, `ngm:spawnVehicle`, `ngm:notify`.
- `ngm_sha256` (SHA-256) and `ngm_value` (script values) in C, tested against the Rust side.
- Server list: kind, description, downloads and the logo (`ngm_serverlist_set_cache`); menu: details and logo of the selected server, **Chat** in the pause menu, download progress.
- Simulator: `query --logo FILE`, `join --cache DIR --expect-files N --chat TEXT --event NAME [ARG]`.

### Added – client scripts
- **Client Lua on every client, the PS5 payload included**: `client_script`/`shared_script` files of a modded server are run once all files are downloaded, in manifest order, one Lua 5.4 state per resource (bundled, unchanged, `client/vendor/lua`). FiveM-like API: events (`RegisterNetEvent`, `TriggerServerEvent`, `onClientResourceStart`), threads, `PlayerPedId`, `GetEntityCoords`, `SetEntityCoords`, `SpawnVehicle`, `GetPlayers`, `ShowNotification`, `LoadResourceFile` (**downloaded assets**), `json`. Sandbox: no io/os/file loading, no precompiled chunks, 2 s per call, 64 MiB per resource; clients can turn it off.
- `FILE_ENTRY` says which files are client scripts (`kind`).
- The example `assets-demo` now runs a client script that reads the downloaded spawn points, moves the player and answers the server – checked in CI.

### Added – PS5
- Server features in the payload (written against the proven game functions, **not yet tested on the console**): teleport (also in a vehicle), a vehicle for the local player (`/car`), character models from `SetPlayerModel` (unknown ones fall back to Jason), chat and server events in the log, resource files in `/data/nextgenm/cache`, chat lines and `/commands` from `/data/nextgenm/chat.txt`.

### Added – earlier work since 0.1.0
- **Vehicles (protocol v2).** `PlayerState` carries the vehicle: model key, owner (0 = own vehicle), seat, pitch and roll; a SNAPSHOT holds at most 22 entries.
- Client core: `ngm_drive` (unit tested) moves another player's vehicle copy: the sender's velocity plus a pull toward the reported position, direct placement when more than 6 m off.
- **PS5: vehicles.** The local player's vehicle is sent (own vehicle: its position and rotation; someone's copy: their id). Other players' vehicles appear as copies of the right model, driven by `ngm_drive`; their peds are seated (driver or passenger), also in our own car; a copy whose driver seat we take becomes ours. Vehicle functions are checked at run time like the natives (ids, call chain, byte signature). Creation request, vehicle pool and delete as used by OpenLeonidaLoader's menu.
- **PS5: steering between snapshots.** The newest state of every other player is kept and its ped or vehicle is steered every 100 ms from it, dead-reckoned by its real age (before, every step used age 0 and ran only when a snapshot arrived).
- Client core: `ngm_client_keepalive()` sends a due ping without receiving; the PS5 payload calls it while a ped or vehicle creation waits for the game, so the server no longer times the console out during a slow creation.
- PS5: a vehicle copy the local player sits in is kept when its owner leaves (before, the player was thrown out). After a failed vehicle request the payload first takes a matching vehicle within 15 m that a late answer left behind, instead of asking again.
- PS5: a passenger that sends no vehicle model (model 0, owner set) is seated too; it was taken as on foot.
- PS5: the payload records the peds and vehicles it made in `/data/nextgenm/entities.txt`; a replaced payload removes the earlier one's leftovers in the same game process (a vehicle only if its slot still holds that model, never the one the player sits in).
- Server: a HELLO from the same IP with the same name and platform but a new port replaces the old session at once, so a restarted client no longer sees itself as a ghost for the timeout.
- Simulator: `--car MODEL_HEX` (drive a vehicle), `--ride OWNER_ID SEAT` (ride in someone's), `--speed`.
- **PS5: other players walk and run with the game's own animation.** Each update the client core (`ngm_loco`, unit tested) decides whether the character gets a new "go straight to" order (aimed 0.25 s ahead of the player, renewed only when that point moved, at a pace blended between the measured walk 1.5 m/s, run 4.9 m/s and sprint 6.3 m/s), a turn when standing, or a direct placement (more than 6 m off, or stuck for 2 s). Tested on the console: the character follows a second player walking a 3 m circle (measured radius 2.75–3.07 m, same angular speed), and the game keeps its feet on the ground.
- **PS5: characters are deleted** when their player leaves (the game's own entity removal; checked in the game's ped pool).
- **PS5: script natives called directly** on the game's script thread (`TASK_GO_STRAIGHT_TO_COORD`, `TASK_ACHIEVE_HEADING`, `SET_ENTITY_COORDS_NO_OFFSET`, `SET_ENTITY_HEADING`). Every handler is checked at run time against its native id, so a wrong address is refused instead of called.
- **PS5: game restart while running.** The payload notices that the game is gone (version signature checked every 2 s), finds the new process and makes the characters again; it waits for the player to be in the world before creating any.
- **PS5: other players visible in game** as a Jason character, made through GTA VI's creation queue (`gta6_ped.c`; route and adapter code from the GTA VI Web Menu by 0x6162 and XeMo, see README credits). Tested on the console with a server and a second player.
- PS5: the local player's facing is read from its matrix instead of being derived from movement.
- PS5: the payload logs to `/data/nextgenm/client.log` and writes its pid to `/data/nextgenm/client.pid`; `tools/ps5_redeploy.py` replaces a running payload.
- Simulator: `--at X Y Z` and `--radius R` make a test player walk around a chosen world point.
- **PS5: player position from GTA VI** (PPSA38500, only 01.002.001): the payload reads the local player's position and sends it to the server. All addresses are in `client/platforms/ps5/gta6_offsets.h`; a known value is checked first, so nothing is touched on any other game build.
- The game version reported to the server comes from the detected game (`ps5_game_version()`, 0 while the game is not running).
- **Research payload `ngm-probe`** (`client/platforms/ps5/probe/`, port 9050): read, search (values, position vectors, pointers), write, change page rights, call functions and system calls inside the game, allocate memory, resolve symbols, pattern search, threads/registers, breakpoints, notifications, start/close titles.
- **PC tools**: `tools/ngm_probe.py`, `tools/ngm_ptrchain.py`, `tools/ngm_watch.py` (restarts GTA VI after a crash).
- **Research notes** `docs/research/PPSA38500.md`: every claim marked proven (with evidence) or hypothesis.
- **CI** builds the PS5 payloads with the ps5-payload-sdk, and the third-party automation tool [PS5 DevLoop](https://github.com/griches/PS5_DevLoop) (GPL-3.0, unchanged, pinned commit) as artifact `ps5-devloop`.

### Changed
- **Protocol version 3** (was 1 in 0.1.0, 2 during development): update server and payload together.
- Default `tick_rate` 30, clients send 30 states per second.
- `description` may be 255 bytes (was 128).
- The systemd service gets `StateDirectory=nextgenm` (`/var/lib/nextgenm`, where a modded server keeps its resources).
- Releases contain the example resources, both install scripts and the PS5 payload.
- **The whole repository is now in English** (README, docs, changelog, payload messages).
- README: prominent notice that NextGenM is not affiliated with Rockstar Games or Take-Two Interactive and that we do not encourage obtaining the game illegally; credits for all third-party work.
- PS5 payload messages in English; the default player name is `PS5-Player`.
- CI: the runner's Microsoft package source is removed before `apt-get update` (it sometimes answered 403 and broke the build).
- PS5 build with `-std=gnu99` and `-DNGM_PS5=1`; math comes from the SDK's libc (no `-lm`).
- Shell scripts with LF line endings and the executable bit (`.gitattributes`); URLs point to `skbenni/NextGenM`.

### Fixed
- PS5: a finished game's pid could still be read (foreign data), so a game restart was never noticed.
- PS5: a failing order is logged once instead of every update.

### Known limitations
- Only GTA VI 01.002.001 on PS5.
- No **Online Mode** entry, chat box or on-screen notices in the game yet; connect with `autoconnect.txt`, chat with `chat.txt`, read `client.log`.
- New 3D models/textures/sounds are downloaded but cannot be loaded into the game yet (needs research into GTA VI's asset streaming); scripts use what the game has.
- The PS5 parts of the v2.0 server features are not yet tested on the console.
- `ngm-probe`'s `pwatch` (data watchpoint) never hit on the PS5 and is not reliable.

## [0.1.0] – 2026-12-13

First foundation: server, protocol and client core.

### Added
- **Protocol v1** (UDP, little-endian, at most 1200 bytes per packet) with a platform field (PS5, Xbox Series, PC) for later crossplay; spec in `docs/PROTOCOL.md`.
- **Rust crate `ngm-protocol`**: encode/decode of all packets, limits, name and value checks.
- **Server `ngm-server`**:
  - join with a session token, repeat of lost WELCOME packets, rejection with a reason (full, version, platform, name);
  - position relay at a configurable tick rate (default 20/s), split over several packets for many players;
  - player list (ROSTER) on join and every 2 s, leave/timeout notices;
  - server list query (QUERY/INFO): name, description, players, ping, platforms;
  - protection: token + address binding, sequence numbers, value ranges, rate limit for unauthenticated packets;
  - TOML config with validation, clean shutdown (players are told), logs without colour codes under systemd.
- **Ubuntu install** `deploy/install.sh` (release download with SHA-256 check, or build from source), hardened systemd service, ufw rule; `Dockerfile`.
- **C client core** (`client/core`, C99): protocol, non-blocking UDP (POSIX/Winsock, IPv4/IPv6, DNS), session client with remote players, server list (IP or domain, save/load, status query), Online Mode menu logic.
- **Game interface** `ngm_game.h`: the only part each platform has to implement.
- **PS5 payload skeleton** (`client/platforms/ps5`): network loop, `/data/nextgenm/` config, autoconnect for tests.
- **Desktop simulator** `ngm-sim` (query/join/menu) as a test client and reference implementation.
- **Tests**: Rust unit and UDP integration tests, C unit tests, interop test (Rust server + C clients with PS5 and PC ids).
- **CI** (GitHub Actions, Ubuntu): format, clippy, tests, interop, PS5 syntax check, shellcheck. **Release workflow** for Linux x86_64 and ARM64.

### Known limitations
- No encryption (planned for protocol v2).

[Unreleased]: https://github.com/skbenni/NextGenM/compare/v2.1.0...HEAD
[2.1.0]: https://github.com/skbenni/NextGenM/compare/v2.0.0...v2.1.0
[2.0.0]: https://github.com/skbenni/NextGenM/compare/v0.1.0...v2.0.0
[0.1.0]: https://github.com/skbenni/NextGenM/releases/tag/v0.1.0
