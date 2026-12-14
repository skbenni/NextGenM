# Scripting – modded servers

A NextGenM server runs in one of two modes (`mode` in `server.toml`):

| | **standard** | **modded** |
|---|---|---|
| What | everyone in one world | everything of standard, plus scripts and downloads |
| Scripts (Lua resources) | – | ✅ like on a FiveM server |
| Files clients download | – | ✅ checked (SHA-256) and cached |
| Install | `deploy/install-standard.sh` | `deploy/install-modded.sh` |
| Docker | `docker build -t nextgenm .` | `docker build -t nextgenm-modded --build-arg NGM_MODE=modded .` |

Both show a name, a description and a logo in the in-game server list.

## Resources

A resource is a folder in `resources_dir` (default `resources/` next to the config; the modded installer uses `/var/lib/nextgenm/resources`). It needs an `fxmanifest.lua` – the same format as FiveM:

```lua
fx_version 'cerulean'
game 'gta6'
author 'You'
description 'What it does'
version '1.0.0'

shared_script 'config.lua'        -- runs on the server AND is downloaded by clients
server_scripts { 'server/*.lua' } -- runs on the server
client_script 'client.lua'        -- downloaded by clients
files {                           -- downloaded by clients
    'data/*.json',
    'stream/**',                  -- ** = any sub folders
}
```

Unknown manifest entries (`ui_page`, `data_file`, `lua54`, …) are accepted and ignored. The older `__resource.lua` name works too.

`resources = ["basic", "cars"]` in the config starts these in this order; an empty list starts every folder (alphabetically). A resource with an error is logged and skipped; the others run.

Two example resources come with the server (`deploy/resources/`):

- **basic** – `/help`, `/players`, `/tp x y z`, `/car <model key>`, `/me`, a welcome message (`motd` convar), join/leave messages, `announce` (console only).
- **assets-demo** – files for clients (a client script, a JSON file), reading the same file on the server, a client event, a net event from clients.

## Accounts

Both kinds of server have accounts (`accounts = true`, the default): before joining, every player logs in – or creates an account once – in the in-game account screen. The account belongs to this server and gets a fixed **account id**. Scripts use it for anything that should outlive a session:

```lua
AddEventHandler('playerJoining', function()
    local acc = GetPlayerAccountId(source)      -- 1, 2, 3 … (nil without accounts)
    local save = json.decode(GetResourceKvpString('save:' .. acc) or '{}')
    SendNotice(source, ('Welcome back, %s – level %d'):format(GetPlayerName(source), save.level or 1))
end)

AddEventHandler('playerDropped', function()
    local acc = GetPlayerAccountId(source)
    SetResourceKvp('save:' .. acc, json.encode({ level = 5 }))
end)
```

The player's name in game is the account name. Accounts are kept in `data_dir/accounts.json`; the password is never sent or stored (see docs/PROTOCOL.md, *Accounts*). `account:<id>` works as an identifier for `admins`, `ban` and the whitelist.

## Admins, bans, whitelist

Players are recognised by **identifiers**, as on FiveM: `account:12`, `ip:203.0.113.5` and `name:benni` (names in lower case). With accounts, `account:` and `name:` are protected by the password; `ip:` can be shared (one home network).

**Admins** are named in `server.toml` (`admins = ["name:Benni", "ip:192.168.1.10"]`), log in with `/login <password>` (`admin_password`, at least 8 characters; the chat is encrypted), or are made admin from the console (`admin <id>`, until they leave).

| Command (chat: admins only; console: always) | |
|---|---|
| `kick <id\|name> [reason]` | a name (or `name:…`) must match exactly one player online, case ignored |
| `ban <id> [30m\|2h\|7d\|perm] [reason]` | bans the player's name **and** address; only that player is thrown out |
| `ban name:X …` / `ban ip:… …` | bans exactly this identifier (also offline) |
| `unban <ip:…\|name:…\|#n>` | lifts the whole ban |
| `bans` | active bans, numbered |
| `whitelist add\|remove <id\|identifier>`, `whitelist list`, `whitelist on\|off` | `on`/`off` lasts until a restart; `whitelist = true` in `server.toml` keeps it |

A banned player sees the reason and how long the ban lasts when they try to join. Bans and the whitelist are kept in `bans.json` and `whitelist.json` in `data_dir`. Restricted commands of resources (`RegisterCommand(name, fn, true)`) are allowed for admins in the chat.

## Server console

When the server runs in a terminal (not under systemd), type:

| Command | |
|---|---|
| `help` | the list |
| `players` | who is online (id, name, platform, address) |
| `say <text>` | chat message from "Server" |
| `kick`, `ban`, `unban`, `bans`, `whitelist`, `admin <id>` | see *Admins, bans, whitelist* |
| `resources` | running resources |
| `start` / `stop` / `restart <name>` | (re)load a resource; clients get the new files |
| any other word | a command a resource registered (`source` = 0) |

## The script API

Every resource runs in its own Lua 5.4 state (standard libraries `string`, `table`, `math`, `os`, `io`, `coroutine`, `utf8`, `package`, plus `debug.traceback` and `json`). Scripts run with the rights of the server process – install only resources you trust (as on FiveM). A handler that runs longer than 2 seconds is stopped (endless loops cannot freeze the server); a resource may use up to 256 MiB.

### Events

```lua
AddEventHandler('playerJoining', function(name)
    print(name .. ' is in the world, id ' .. source)
end)
```

`source` is the player id the event is about (0 = the server). Built-in events:

| Event | Arguments | When |
|---|---|---|
| `playerConnecting` | name | the server accepted the player |
| `playerJoining` | name | the player has all resource files (is in the world) |
| `playerDropped` | reason | the player left (`GetPlayerName(source)` still works here) |
| `chatMessage` | author, text | someone wrote in the chat – `CancelEvent()` hides it |
| `onResourceStart` / `onResourceStop` | resource name | a resource (re)started / stops |
| `ngm:playerDied` | – | the player's health went to 0 (or it reports dead) |
| `ngm:playerEnteredVehicle` | model (`"0x…"`), seat (−1 = driver), owner id (0 = own vehicle) | the player got into a vehicle |
| `ngm:playerLeftVehicle` | – | the player got out |

| Function | |
|---|---|
| `AddEventHandler(name, fn)` → handle | handle an event |
| `RemoveEventHandler(handle)` | |
| `RegisterNetEvent(name [, fn])` | allow clients to send this event (others are refused) |
| `TriggerEvent(name, ...)` | run handlers in all resources (right after the current handler) |
| `TriggerClientEvent(name, target, ...)` | send to a player (`target` = id) or everyone (-1); arguments ≤ 900 bytes |
| `CancelEvent()`, `WasEventCanceled()` | |

### Commands

```lua
RegisterCommand('heal', function(source, args, raw)
    SendChatMessage(source, 'Server', 'You typed: ' .. raw)
end)
RegisterCommand('restartall', function() ... end, true) -- true = admins and the console only
```

Players type `/heal 50` in the chat. `source` is 0 when typed in the server console.

### Threads and timers

```lua
CreateThread(function()
    while true do
        Wait(60000)
        SendNotice(-1, 'One more minute passed')
    end
end)
SetTimeout(5000, function() print('5 s later') end)
```

`Wait(ms)` only works inside `CreateThread`/`SetTimeout` (as in FiveM); the server resumes threads every tick (1/`tick_rate` s). `GetGameTimer()` = milliseconds since the scripts started. `Citizen.CreateThread`, `Citizen.Wait`, `Citizen.SetTimeout` work too.

### Players

| Function | Returns |
|---|---|
| `GetPlayers()` | list of ids |
| `GetNumPlayerIndices()`, `GetMaxPlayers()` | |
| `DoesPlayerExist(id)` | true / nil |
| `GetPlayerName(id)`, `GetPlayerPlatform(id)` (`ps5`, `xbox`, `pc`), `GetPlayerEndpoint(id)` (IP) | |
| `GetPlayerCoords(id)` | `{x=, y=, z=}` or nil before the first position |
| `GetPlayerHeading(id)` (radians), `GetPlayerSpeed(id)` (m/s) | |
| `GetPlayerVehicle(id)` | model key (`"0x…"`) of the vehicle, nil on foot |
| `GetPlayerModel(id)` | the model set with `SetPlayerModel`, nil = default |
| `GetPlayerHealth(id)`, `GetPlayerArmour(id)` | 0–100, **nil = unknown** (the client could not read it) |
| `GetPlayerWeapon(id)` | weapon key (`"0x…"`) in hand, nil = unarmed |
| `IsPlayerAiming(id)`, `IsPlayerShooting(id)`, `IsPlayerJumping(id)`, `IsPlayerCrouching(id)`, `IsPlayerReloading(id)`, `IsPlayerDead(id)`, `IsPlayerInVehicle(id)` | true / false |
| `GetPlayerVehicleState(id)` | nil on foot, else `{model, owner, seat, engineOn, lights, highBeam, siren, horn, doorOpen, destroyed, bodyHealth, engineHealth}` (healths 0–100 or nil) |
| `DropPlayer(id, reason)` | kicks the player |
| `BanPlayer(id, duration, reason)` | `duration`: minutes, or `"30m"`, `"2h"`, `"7d"`, `"perm"`; bans name and address |
| `IsPlayerAdmin(id)` | true for admins |
| `GetPlayerIdentifiers(id)` | `{"ip:…", "name:…", "account:…"}` |
| `GetPlayerAccountId(id)` | the account id (nil on a server without accounts) |
| `SetPlayerModel(id, model)` | how the player looks for everyone else (64-bit ped model key as hex text; nil = default). Unknown models fall back to the default on the console |
| `SendNotice(target, text)` | on-screen notice (-1 = everyone) |
| `SendChatMessage(target, author, text)` | chat line (-1 = everyone) |
| `TeleportPlayer(target, x, y, z [, heading])` | moves the player (or the car it drives) |
| `SpawnVehicle(target, model)` | a vehicle next to the player, the player at the wheel |

### Server, settings, files

| Function | |
|---|---|
| `GetServerName()`, `GetCurrentResourceName()` | |
| `GetConvar(name, default)`, `GetConvarInt(name, default)` | values from `[convars]` in `server.toml` |
| `LoadResourceFile(resource, path)` → text or nil | read a file of a resource |
| `SaveResourceFile(resource, path, data)` → true/false | write one (e.g. a small database as JSON); paths cannot leave the resource |
| `json.encode(value)`, `json.decode(text)` | |
| `print(...)` | to the server log, with the resource name (`^1` color codes are removed) |
| `ExecuteCommand(line)` | runs a server console line (`"say Hello"`, `"restart cars"`) |
| `SetResourceKvp(key, text)`, `SetResourceKvpInt`, `SetResourceKvpFloat`, `GetResourceKvpString/Int/Float(key)`, `DeleteResourceKvp(key)` | a small store per resource, kept in `data_dir/kvp/<resource>.json` – survives restarts |

### Exports

A resource offers functions to others:

```lua
-- resource "bank"
exports('pay', function(playerId, amount) ... return true end)

-- any other resource
local ok = exports.bank:pay(source, 50)      -- or exports['bank']:pay(...)
```

Arguments and results travel as plain values (numbers, strings, booleans, tables). A call to a resource that is not running is an error in the caller.

### Hot reload

`hot_reload = true` in `server.toml`: a resource restarts by itself when one of its files changes, and clients get changed files at once. Handy while writing scripts.

## Files for clients (assets)

Everything in `client_script(s)`, `shared_script(s)` and `files` is offered to every client of a modded server:

1. On joining the client gets the list (name, size, SHA-256) and downloads what is not in its cache yet – unchanged files are never downloaded twice, also not on other servers.
2. Each file is checked against its SHA-256 before it is used.
3. When everything is there, the server runs `playerJoining`.

Limits: 64 MiB per file, `max_download_mb` (default 512 MiB) in all, `download_rate_kb` per player (default 4 MiB/s). The server list shows how much a server makes you download.

On the PS5 the files land in `/data/nextgenm/cache/` (name = SHA-256).

### What the console can do with downloaded files – honestly

| | today | |
|---|---|---|
| **Client Lua** (`client_script`, `shared_script`) | ✅ downloaded, checked **and run** on every client (PS5 payload included) | sandboxed Lua 5.4, see *Client scripts* below |
| Data files (JSON, text, configs) | ✅ client scripts read them with `LoadResourceFile` | `json.decode` built in |
| Server logo in the server list | ✅ loaded, checked, cached | drawn once the in-game menu exists |
| Character models that **exist in the game** | ✅ `SetPlayerModel` (server) | any ped model key the game knows |
| Vehicles that exist in the game | ✅ `SpawnVehicle` (server and client) | |
| Positions, teleports | ✅ `GetEntityCoords`, `SetEntityCoords` (client) | |
| **New 3D models, textures, sounds** (`stream/`) | ❌ not yet | the files are downloaded, but GTA VI's asset formats and streaming are not researched; loading own models into the game needs that research first |

So: resources, server and client scripts, commands, events and file downloads work today, also on the console. The game itself only shows what it already has (models, vehicles, places). Truly new content inside the game needs further reverse engineering of GTA VI and is on the roadmap.

## Client scripts

Files listed as `client_script(s)` or `shared_script(s)` are run by every client once all files of the server are downloaded – in manifest order, each resource in its own Lua 5.4 state. The sandbox has `string`, `table`, `math`, `coroutine`, `utf8` and `json`, but **no** `io`, `os`, `require`, `dofile`, `loadfile`; precompiled chunks are refused (also through `load`); a call longer than 2 s is stopped, and `pcall` cannot catch that stop; a resource may use 64 MiB. A client stores at most 512 MiB of files per server; files beyond that are not downloaded. Clients can turn client scripts off (`no_client_scripts`); the files are still downloaded.

```lua
local data = json.decode(LoadResourceFile(GetCurrentResourceName(), 'data/spawnpoints.json'))

RegisterNetEvent('myres:spawn', function(i)          -- the server may trigger only registered events
    local p = data[i]
    SetEntityCoords(PlayerPedId(), p.x, p.y, p.z, p.heading)
    ShowNotification('Welcome!')
    TriggerServerEvent('myres:spawned', i)            -- RegisterNetEvent('myres:spawned') on the server
end)
```

| Function | |
|---|---|
| `AddEventHandler`, `RemoveEventHandler`, `RegisterNetEvent`, `TriggerEvent`, `CancelEvent` | as on the server; `onClientResourceStart(name)` when a resource's scripts ran |
| `TriggerServerEvent(name, ...)` | to the server's `RegisterNetEvent` handlers (`source` = this player) |
| `CreateThread`, `Wait`, `SetTimeout`, `GetGameTimer`, `Citizen.*` | |
| `PlayerPedId()`, `PlayerId()`, `GetPlayerServerId(PlayerId())` | the local player; its id on the server |
| `GetEntityCoords(ped)` → `{x, y, z}`, `GetEntityHeading(ped)`, `IsPedInAnyVehicle(ped)` | the local player |
| `SetEntityCoords(ped, x, y, z [, heading])` | teleport (the vehicle too, when driving) |
| `SpawnVehicle(model)` | a vehicle at the player, player at the wheel |
| `GetPlayers()` / `GetActivePlayers()`, `GetPlayerName(id)` | ids of everyone on the server (own id first) |
| `GetPlayerHealth(id)`, `GetPlayerArmour(id)`, `GetPlayerWeapon(id)`, `IsPlayerAiming(id)`, `IsPlayerShooting(id)`, `IsPlayerJumping(id)`, `IsPlayerCrouching(id)`, `IsPlayerDead(id)`, `GetPlayerVehicleState(id)` | as on the server, for any player this client sees (nearby, see the view distance) and itself |
| `ShowNotification(text)` | on-screen notice (the console's log until it has one) |
| `RegisterCommand(name, fn)` | a `/command` that runs **on this client** (the server never sees it) |
| `ExecuteCommand(line)` | a client command, or else sent to the server as `/line` |
| `LoadResourceFile(resource, path)` | contents of a downloaded file of that resource |
| `GetCurrentResourceName()`, `vector3(x, y, z)`, `json.encode/decode`, `print` | `print` goes to the client log |

## Client side (for ports)

Server events go to the client scripts first and then to `ngm_game_api.server_event` (arguments: `ngm_args_open` in `ngm_value.h`). A port sends events with `ngm_client_send_event` and chat lines or `/commands` with `ngm_client_send_chat`. The built-in client events (`ngm:teleport`, `ngm:spawnVehicle`, `ngm:notify`) are handled by the client core.

Try everything without a console:

```sh
ngm-sim query  127.0.0.1 --logo logo.png
ngm-sim join   127.0.0.1 Lucia --cache ./cache --chat "/players" --chat "Hi" --event assets-demo:hello "Hallo"
```
