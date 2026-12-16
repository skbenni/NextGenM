# GTA VI modding and multiplayer research

**Reviewed:** 2026-12-16
**Scope:** public GitHub repositories, source code, documentation, and selected pull-request discussions. This is a source-based comparison, not a claim that every GTA VI repository on GitHub was found. GitHub search is indexed and incomplete; repositories with no verifiable implementation are not treated as proof that a feature works.

## Summary for NextGenM

- **Passenger state is already representable in NextGenM's wire format.** `vehicle_owner` identifies whose car is authoritative and `seat` identifies the driver's or passenger's seat. Server script events also expose vehicle entry/exit. The hard part is the game adapter: mapping the wire seat to the game's seat numbering, creating/finding the right car, and keeping the player in that seat without the game's own jacking/seat-selection tasks undoing it. See [our protocol](PROTOCOL.md#player-fields-version-5), [scripting API](SCRIPTING.md), and [`ngm_game_api`](../client/core/include/ngm_game.h).
- **Clock and weather are not part of NextGenM's current `PlayerState` or game API.** The clean pattern in other projects is a separate server-owned world state, delivered on join and on changes, with clients extrapolating time locally and applying corrections on the game thread. Weather needs an explicit target and transition state, not just a one-time native call.
- **Proximity voice is implementable without a GTA-native audio API.** VI-MP sends 20 ms Opus frames over its game UDP connection and server-routes proximity, channel and named-target listeners. The server enforces range/rate limits; the client handles PTT/VAD, jitter, packet-loss concealment and spatial playback. ReVIved-MP's fork has an alternative plugin architecture with WASAPI, 3D panning and radio voice, but upstream voice is still on the roadmap.
- **Other public projects expose useful alternatives:** ProjectVI's timestamped `WORLD` packet, Altify MP's client-hosted world and entity-selection hysteresis, and Sawgrass's per-bucket world state and ambient-population policy. These complement the ReVIved-MP/VI-MP approaches below; none makes its implementation portable across game builds.
- **Do not copy native hashes or memory offsets between ports/builds.** The sources below target different GTA VI builds and launch layers. Keep the platform/build-specific calls behind `ngm_game_api`; add multiplayer policy and wire state to the platform-neutral core/server.

## ReVIved-MP (formerly SixM)

**Most directly relevant source implementation:** [ReVIved-MP](https://github.com/ReVIvedMP/ReVIved-MP); [SixM is archived and says it moved here](https://github.com/ReVIvedMP/SixM).

### Weather: source state, server authority, and correction

The protocol's `WorldWeather` event carries `(prev, next, blend)`: both weather hashes and the blend fraction currently used by the game. Each client reports its local state every five seconds. The server chooses one authority (ambient-world host, otherwise the lowest player ID), relays only that authority's state, caches the latest value, and sends it to late joiners. This avoids clients independently deciding the weather. See [`docs/protocol.md`](https://github.com/ReVIvedMP/ReVIved-MP/blob/60ea182faa435df8e221008595c40b3746dcb779/docs/protocol.md) and the [Event 15 task / two-game test record](https://github.com/ReVIvedMP/ReVIved-MP/blob/60ea182faa435df8e221008595c40b3746dcb779/tasks/a113-weather-sync-event-15-wor-e85f.md).

In [`client/src/game/dedicated.rs`](https://github.com/ReVIvedMP/ReVIved-MP/blob/60ea182faa435df8e221008595c40b3746dcb779/client/src/game/dedicated.rs#L4542), the game side:

1. Reads `GET_CURR_WEATHER_STATE` once per second into the previous hash, next hash, and blend fraction.
2. Consumes the latest network-authority state and calls `SET_CURR_WEATHER_STATE` only when a hash differs or the blend fraction differs by more than `0.03`.
3. Publishes the state it observed/applied back to the session.

The protocol description records a two-game test in which the joining game followed three successive host weather changes. The implementation is build-specific; the hashes and native argument layout are not portable.

### Clock: infer the game's pace between server updates

The client caches the last server clock value and its local monotonic receive time. Clock updates arrive every 30 seconds; between them the client estimates real seconds per game-minute from successive server samples, advances the server time locally, and compares the game clock at most every 700 ms. It corrects when the difference reaches a minute, rather than resetting the clock on every network packet. `REVIVED_CLOCK_SYNC=0` disables this behavior. See [`dedicated.rs`](https://github.com/ReVIvedMP/ReVIved-MP/blob/60ea182faa435df8e221008595c40b3746dcb779/client/src/game/dedicated.rs#L7755) and the `Clock` event in [`client/src/core/session.rs`](https://github.com/ReVIvedMP/ReVIved-MP/blob/60ea182faa435df8e221008595c40b3746dcb779/client/src/core/session.rs).

### Passenger seat and vehicle ownership

The local reader follows the game's entity/component tables to find the player's vehicle and seat. `vehicle.rs` documents the observed ECS components and scans the vehicle seat manager; it encodes the driver as `0`, any other seat as `seat-index + 1`, and uses `0xff` when it cannot read the seat. The wire protocol distinguishes the sender's own car from another player's car, so a passenger does not become an accidental second owner of the vehicle. See [`client/src/game/vehicle.rs`](https://github.com/ReVIvedMP/ReVIved-MP/blob/60ea182faa435df8e221008595c40b3746dcb779/client/src/game/vehicle.rs).

On the receiving side, `dedicated.rs` converts that representation back to the native's seat numbering (`seat - 2`), checks that the seat exists and is free, and falls back to the first free passenger seat. It verifies that the ped ended up in the intended car and records moved/no-seat counters. A documented off-by-one error previously put a front passenger in the wrong slot and could close the second game; the correction is explicit in the implementation and [A92 findings](https://github.com/ReVIvedMP/ReVIved-MP/blob/60ea182faa435df8e221008595c40b3746dcb779/docs/findings/a92-grey-areas.md#8-passengers-bikes-boats-aircraft).

`docs/ideas.md` still contains an older passenger idea, so treat that file as a backlog snapshot, not the current feature status. Prefer the code and the A125 implementation notes.

### Fork / not-yet-main work

At review time, [PR #3](https://github.com/ReVIvedMP/ReVIved-MP/pull/3) was open from the `TeamViceM/ReVIved-MP` fork against `main`. Its code rejects non-finite/out-of-world player or vehicle positions before the server stores and relays state, and filters invalid vehicle positions before creating a copy. It does not alter the wire format. This is a useful review-time finding: validate both player and attached vehicle transforms before any client acts on them.

## VI:MP

**Project:** [VI-MP](https://github.com/VI-MP/VI-MP), a separate GTA VI multiplayer implementation. Its sync document explicitly distinguishes the *design* from features verified in the game.

### World synchronization

[`client/worldsync.h`](https://github.com/VI-MP/VI-MP/blob/main/client/worldsync.h) applies a server `WORLD` blob containing hour/minute/second, clock mode and rate, weather ID, and weather blend duration. The server sends it when a client joins, every 30 seconds, and when world settings change. The client:

- Extrapolates the server's minute using the elapsed local time and configured milliseconds per game-minute.
- Checks the game clock once a second; it calls `SET_CLOCK_TIME` only when forced, frozen, or at least two minutes off.
- Uses the game's clock-scale native when available and `PAUSE_CLOCK` for a frozen clock.
- Sets a weather target and, when supported, advances `SET_CURR_WEATHER_STATE` every frame for the configured blend duration; otherwise it switches directly.
- Yields clock/weather control for ten seconds after a resource changes the world, then resumes server control.

The resource-yield behavior is important when a trainer, script resource, and multiplayer world policy can all write the same game state. See also the server-side clock mode and scale changes in [PR #142](https://github.com/VI-MP/VI-MP/pull/142). That PR's own test notes say its server simulation passed but it did **not** test in-game clock convergence.

### Vehicles and actual passenger behavior

The [sync design](https://github.com/VI-MP/VI-MP/blob/main/docs/SYNC-V2.md) treats the vehicle as its own network entity owned by its driver. A player's vehicle node references the vehicle ID and seat; enter/leave are separate events. The receiving game creates/moves the vehicle first, then seats the player copy. Its mirror test reports both seat match and vehicle-copy distance. This ownership split prevents each passenger from sending competing transforms for the same car.

The development PRs contain the most useful passenger failure reports and experiments:

- [PR #104](https://github.com/VI-MP/VI-MP/pull/104): the game started a carjack after a passenger had sat down, even with no key pressed. The fix watches `IS_PED_JACKING` and the preceding task, clears the task, and re-seats the ped; it warps into a moving car rather than trying to walk after it. The PR reports bot-driven 20-second tests, but says it was **not tested with two real players**.
- [PR #182](https://github.com/VI-MP/VI-MP/pull/182): subsequent bot tests found that a remote driver's copy must be made the vehicle's exclusive driver while another player rides along. It also details task cadence and jump/aiming corrections. Passenger tests report 4/4 parked and 4/4 moving in VODKA; these are controlled bot/game tests, not a public-service load test.
- [PR #157](https://github.com/VI-MP/VI-MP/pull/157): a passenger's exit order had to be repeated until the ped was actually out; the guard must not resume and force it back into the seat mid-exit. Its body says the decision tests passed but it was not built into the client or tried in game.
- [PR #199](https://github.com/VI-MP/VI-MP/pull/199): a passenger's copy was asked to drive-by, but the task did nothing because the copy had no weapon. The proposed fix gives/draws the weapon on an aiming passenger copy. The PR explicitly says the fix was **not tested in game**.

These PRs came from contributor forks and target `develop`, not `main`. Their details are valuable leads, but check whether a specific change has been promoted to the default branch before assuming it is shipped.

## LuzLink: two-player co-op and shared world state

[LuzLink](https://github.com/acuteflower/luzlink) is a two-player story-mode co-op project using a host/P2P model, not a public dedicated-server architecture. Its code shows two useful patterns beyond player snapshots:

- [`core/src/vehicles.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/vehicles.cpp) encodes seat claim/grant/deny/release actions with a vehicle ID, sequence, seat, and reason; the decoder validates the action, reserved byte, and seat range. Its `Boarding::step` state machine waits for the requested seat, then falls back to a warp if boarding cannot complete or the vehicle is moving too fast for the walk-in path.
- [`core/src/vehowner.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/vehowner.cpp) models vehicle actions as sequenced request/ack events. The vehicle owner decides whether to grant a takeover and can reject it when the vehicle is unknown, mission-pinned, player-driven, locked, or lacks an NPC driver. A short owner-side yield window lets the accepted seat/driver change complete without racing the previous owner.
- [`core/src/worldstate.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/worldstate.cpp) uses host snapshots and sequenced diffs for IPL/interior-set changes, with epochs to distinguish a fresh world and a guest baseline so local state can be restored when leaving. This is world-state synchronization, **not** evidence of time/weather synchronization.

Its release notes advertise passenger boarding fallbacks and collision guards, but the source above is the evidence for the owner arbitration and world-state protocol. The repository had no open GitHub issues at review time.

## In-game menus and native access

### OpenLeonidaLoader / Leonida Menu (PS5)

[OpenLeonidaLoader](https://github.com/bizkut/OpenLeonidaLoader) reconstructs the Leonida PS5 menu for a specific build (`PPSA38500 01.002.001`). Its [`hooks.c`](https://github.com/bizkut/OpenLeonidaLoader/blob/main/LeonidaMenu/src/hooks.c) includes [`hook_world.inc`](https://github.com/bizkut/OpenLeonidaLoader/blob/main/LeonidaMenu/src/hook_world.inc) from the game's script hook. The hook runs `time_tick`, `wind_tick`, and `water_tick` as part of the per-frame script update:

- `time_tick` reads the game's clock fields, tracks local console time through loader-supplied time conversion functions, calls `SET_CLOCK_TIME` for sync/manual requests, and repeatedly sets a saved time when freeze is enabled.
- Weather controls call native handlers for a chosen weather/reset. Wind and cloud controls also save and patch the current/next/extra weather rows directly, then restore the originals when disabled.
- Water controls find the water parameter hash in the game's sorted index, save the original parameters and weather-row hashes, apply a preset, and restore them on exit.

This is a local menu/hook, not multiplayer synchronization. Its raw addresses, structures, and hashes are tied to the PS5 build and must not be copied into NextGenM's other platform adapters.

### ViceHook / ViceMenu (PC Xbox build)

[ViceHook](https://github.com/0x000NULL/vicehook) explicitly supports offline story mode only. Its README and [`src/core.cpp`](https://github.com/0x000NULL/vicehook/blob/main/src/core.cpp) describe a different integration boundary: locate the mapped game image, bind native handlers by their native IDs, detour the frequently called `PLAYER_PED_ID` handler, and tick `.asi`/Lua plugin code on the game's script-update path. Native calls are guarded and logged. This is a reusable model for a PC plugin API, but not a multiplayer protocol or permission to write game memory from the platform-neutral network core.

### Other menu repositories

[`leonida-pc`](https://github.com/wiktorekdev/leonida-pc) is a PC installer/port for Leonida Menu v0.6 on LarpCity and says ViceOnline is not working/not ported. Its [`map_v06.tsv`](https://github.com/wiktorekdev/leonida-pc/blob/main/tools/data/map_v06.tsv) records PS5-menu to Xbox offsets, including timecycle/weather rows; it is an address map, not a standalone multiplayer implementation.

## More niche source findings

### Ambient NPCs and shared population

VI:MP's [`client/npcsync.h`](https://github.com/VI-MP/VI-MP/blob/main/client/npcsync.h) does not rely on GTA Online's unavailable network objects. Each client claims nearby ambient peds as ordinary synchronized entities, sends appearance/pose/health nodes, and remote clients create mission-entity copies. The code scans every 250 ms, sorts candidates by distance, excludes players, remote copies, dead peds, mission entities, and peds in vehicles that are not themselves shared, and drops owned peds after they leave the radius plus a 20 m margin. Claims unanswered for 10 seconds are released. The server handshake provides a per-client cap; the documented defaults are 120 m and 24 NPCs, subject to server limits.

Optional layers are separately negotiated: `NPC_HIT`/`NPC_HURT` sends damage to the NPC's owner, who applies it and publishes health at most four times a second; reaction nodes mirror states such as fleeing, cowering, or hands-up; outfit nodes are sampled at most once per 100 ms and reread every 15 seconds. The source explicitly lists knockback/push without damage as not synchronized. With `players_only` and `world_sweep`, local ambient NPCs are removed only after the shareable set is full, so players nearby see the same crowd rather than duplicate locally generated populations. These are distinct from mission peds, which are excluded from cleanup and ownership.

LuzLink's [`core/src/population.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/population.cpp) takes a different approach for ambient peds and traffic: it switches between `NearShared` and `SplitLocal` using separate enter/leave distances and hold times, budgets ambient entities against high-priority network slots, and scales that budget down under congestion. Guest cleanup candidates must be ordinary ambient peds/vehicles—not protected, mission, shared, occupied, or indoor-scenario entities—and are selected off-screen first, then farthest away, with a per-scan limit. The two designs illustrate different options: synchronize a bounded nearby set, or suppress/trim duplicate local populations while carefully preserving protected entities.

### Wanted levels, police, and crime position

LuzLink's [`wanted.h`](https://github.com/acuteflower/luzlink/blob/main/core/include/luzlink/wanted.h) and [`wanted.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/wanted.cpp) define `Off`, `Proximity`, and `Always` policies. In the default proximity mode, a crime is coupled when players are in the same vehicle or within a configurable radius (default 120 m); the guest reports crime stars, spotted state, same-vehicle state, and optional crime coordinates, while the host authoritatively publishes wanted state. During a coupled chase, the guest suppresses its duplicate local police dispatch and the host can share cops and target the guest. The coordinate report lets the host update the incident's last-seen position rather than only copying a star count.

The edge behavior is explicit: an already-active chase can join when players stay within the smaller of 55 m or 45% of the configured radius for two seconds; separation beyond the radius plus a default 60 m must persist for three seconds before decoupling. Decoupling preserves each player's current stars and lets each game resume local dispatch. The implementation uses sequence checks, a 1.5 s apply grace, a 3 s state heartbeat, and cooldowns for crime reports (400 ms), bringing existing heat (2 s), and re-coupling after a split (5 s). This is a useful model for police state, not evidence that arbitrary GTA VI story missions are synchronized.

### Story, cutscene, objective, and save coordination

LuzLink's [`storycoop.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/storycoop.cpp) defines independent cutscene operations (`Start`, `End`, `SkipVote`, `SkipCommit`, and guest status) and story-state fields for scene hash/time, spectator camera position/rotation/FOV, companion task hints, and objective position. Separate events carry objective/world blips, checkpoint resets, companion hints, spectator mode, story digests, and save-stage status. Decoders reject unknown flag bits, invalid enum values, non-finite/out-of-world vectors, and trailing or oversized payloads.

[`mission.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/mission.cpp) tracks host mission start/heartbeat/end, invite/reply, guest conflict, objectives, and save checkpoints. It infers a mission from game signals (mission flag/HUD, or a cutscene with mission entities), debounces start for 600 ms and end for 1.5 s, and heartbeats every two seconds; a 32-entry ring rejects repeated event tags. A passed host mission can request an atomic guest `CoopProfile` save and wait for an acknowledgment/digest. These are protocol and state-machine mechanisms: they coordinate signals and persistence, but do not by themselves prove that different clients can execute the same mission scripts deterministically in-game.

### Phone trades and failure recovery

[`core/src/phonetrade.cpp`](https://github.com/acuteflower/luzlink/blob/main/core/src/phonetrade.cpp) models phone transfers of bank cash, pocket cash, weapons, and ammo as transaction IDs and escrow entries. On receipt, the engine immediately emits a cash-apply action; weapons and ammo wait for explicit acceptance in the phone UI. BuckMe bank transfers are map-wide, while other transfers require configured proximity unless the players are in the same vehicle (or the limit means “everywhere”). Payloads are bounded and validated, requests are rate-limited, and duplicate transaction IDs replay their cached result instead of crediting twice.

The sender's local debit is a distinct `PendingDebit` step; only after the game-side debit succeeds does the engine create an in-flight offer. Decline, timeout, disconnect, or failed receiver application produces a rollback action. Active outgoing escrow is serialized in a CRC32-protected `LZPT` ledger; recovery rolls back any recovered pending entries rather than assuming the remote side committed. This is an unusually useful pattern for any UI-driven money/inventory feature where the game can close or a peer can disconnect between debit and credit.

### Vehicle identity bug found in current VI:MP main

VI:MP's [16 December parked-vehicle fix](https://github.com/VI-MP/VI-MP/commit/9ee24170) addresses a subtle ownership failure. Previously, entering a local car could match any remote vehicle of the same model within 4 m; in a derby or crash between identical cars, the client could mistake another player's occupied car for one of its own parked cars and request its driver seat. The fix only matches remote vehicles explicitly classified as parked traffic, rejects vehicles with a player occupant, and excludes the local player's own vehicles. The server independently ignores a `VEHICLE` node that claims a seat another player still holds. A simulation test reproduces the collision, asserts that the original owner/driver is unchanged, and then verifies that ownership can transfer after that driver exits. See [`client/trafficsync.h`](https://github.com/VI-MP/VI-MP/blob/main/client/trafficsync.h), [`server/src/lib.rs`](https://github.com/VI-MP/VI-MP/blob/main/server/src/lib.rs), and [`server/tests/sim.rs`](https://github.com/VI-MP/VI-MP/blob/main/server/tests/sim.rs).

### NUI rendered into the game and pause behavior

VI:MP's current [`docs/NUI.md`](https://github.com/VI-MP/VI-MP/blob/main/docs/NUI.md) describes the existing WebView2 helper window. A newer [PR #147](https://github.com/VI-MP/VI-MP/pull/147) adds an opt-in in-game renderer: a helper renders WebView2 pages into a three-slot shared-memory buffer; the game plugin hooks D3D12/DXGI swap-chain and command-queue methods, selects the game's queue, uploads changed rectangles, and draws a blended quad before `Present`. It hooks input messages rather than polling keys and falls back frame → overlay → helper window on unsupported formats, device loss, missing presents, or exceptions. [PR #203](https://github.com/VI-MP/VI-MP/pull/203) merged this into `develop` as always-on, but VI:MP's default branch is still `main`; the PR explicitly says the renderer, queue selection, and drawing had not been tested against GTA VI. Treat it as a detailed implementation experiment, not a verified in-game integration.

The same project has two distinct pause approaches. Current [`client/pausekeep.h`](https://github.com/VI-MP/VI-MP/blob/main/client/pausekeep.h) keeps a multiplayer script running under the menu, detects a stopped game clock, and repeatedly asks the game to unpause while players are connected. Its optional `pause_block` is much more build-sensitive: it first verifies exact bytes and game build 1.0.2.1, then patches two pause-related code sites; if the signatures differ, it leaves the game untouched. A separate [open fork PR #178](https://github.com/VI-MP/VI-MP/pull/178) proposes a server-controlled custom pause menu by intercepting Escape and opening selected frontend menus. Its author reports testing Escape-to-custom-menu and the settings button in build 1.0.2.1, but not opening the game's multiplayer pause menu; the PR is not merged.

### HUD text, health reads, prompts, and map markers

VI:MP's [`docs/CLIENT-API.md`](https://github.com/VI-MP/VI-MP/blob/main/docs/CLIENT-API.md) documents 6,829 GTA VI native entries for Xbox build 1.0.2.1. Named natives are available to Lua using FiveM-style PascalCase; `Citizen.InvokeNative` is also available, but `vimp.asi` only accepts native IDs in its build-specific [`natives_fivem.inc`](https://github.com/VI-MP/VI-MP/blob/main/client/natives_fivem.inc). A client resource can read the local player's health and maximum health directly:

```lua
local ped = PlayerPedId()
local health = GetEntityHealth(ped)
local maximum = GetEntityMaxHealth(ped, false)
```

The maximum matters: the native health value is not a portable 0–100 percentage. Check `ped ~= 0`, `maximum > 0`, and death state before drawing a ratio. For another player, VI:MP exposes `GetPlayerPed(playerIdx)`; it returns `0` when that player is outside the client's streaming range, so a missing ped is not zero health. The actual native calls appear in VI:MP's [NPC/combat code](https://github.com/VI-MP/VI-MP/blob/main/client/npcsync.h) and in ViceHook's [menu self-test](https://github.com/0x000NULL/vicehook/blob/main/menu/menu.cpp), which prints `GET_ENTITY_HEALTH` alongside `GET_ENTITY_MAX_HEALTH`.

For plain text without a web page, VI:MP's experimental Lua drawing API (`resource_drawing=1`, disabled by default) queues `DrawVimpText`, `MeasureVimpText`, and `DrawVimpRect` commands. Positions and sizes use 1080p design pixels scaled by `ui_scale`; text is UTF-8 but limited to 256 bytes, only the `plain` font is accepted, and all resources share a 256-command-per-frame limit. Resources must redraw every frame; commands are cleared on the next frame and when a resource stops. Draws are composed after the built-in HUD and voice UI, before settings and F8. The implementation validates finite/ranged arguments and errors when drawing is disabled or over budget; see the [release note](https://github.com/VI-MP/VI-MP/blob/main/docs/releases/v0.3.3-beta.3.md) and [`client/scripts.cpp`](https://github.com/VI-MP/VI-MP/blob/main/client/scripts.cpp).

For an actual GTA VI interaction prompt, `UiPromptRegisterBegin` → `UiPromptSetControlAction` → `UiPromptSetText` → `UiPromptSetStandardMode` → `UiPromptRegisterEnd` uses the game's bottom-right prompt UI. VI:MP automatically attaches script prompts to its group, adds them to the prompt manager each frame, and deletes them when the resource stops. Text can be a plain string or an existing game label hash; the action setter returns one of four control slots or `4` when refused. This is different from drawing a custom HUD panel.

ViceHook's plugin SDK offers another boundary: `drawRect`, `drawText`, `drawImage`, `getTextWidth`, and `showNotification`. Its [`src/overlay.cpp`](https://github.com/0x000NULL/vicehook/blob/main/src/overlay.cpp) says this is not a GTA drawing native: Direct2D/DirectWrite paints a transparent, click-through layered window over the game (with a software/GDI text fallback), and the list is repainted only where it changes. Coordinates are normalized to the window; draw each frame. This avoids changing the game's UI, but it is a separate window and does not work over exclusive-fullscreen mode.

For map/minimap UI, ViceHook's `mapMarkerAdd`, `mapMarkerAddForEntity`, `mapMarkerMove`, `mapMarkerRemove`, and `mapMarkerName` wrap the game's blip functions. A marker can sit at a coordinate or follow an entity (the plugin updates the latter each frame); a name is a hash of an existing game text label, not arbitrary text. Markers are removed on plugin reload and the calls are script-thread-only. The project includes in-game self-test logs for position and entity-follow behavior on Larp and VIctory.

Other non-sync hooks include ViceHook's `phoneAppAdd`/`phoneAppRemove` (a tile on the game's phone; the label and screen require a UI mod made from game files), `getVehicleParts`/`addVehiclePart`/`removeVehiclePart`, and `nativeWatch` (observes calls made by game scripts). These APIs have different thread/lifecycle requirements: model spawning, weapon changes, markers, and vehicle-part changes require the game script fiber; a `nativeWatch` callback can arrive on several game threads and must return immediately without calling natives. The [plugin reference](https://github.com/0x000NULL/vicehook/blob/main/docs/PLUGINS.md) documents these limits.

### Small but important plugin edge cases

ViceHook has open reports for two easily missed integration hazards: [issue #58](https://github.com/0x000NULL/vicehook/issues/58) says map-marker natives are refused off the game script thread even though one API can still return success, and the marker collection is walked concurrently without a lock; [issue #59](https://github.com/0x000NULL/vicehook/issues/59) describes a phone UI focus flag that remains stale after the phone closes until another focus event arrives. These are reports, not landed fixes. They reinforce two adapter rules: surface a rejected native call instead of returning success-shaped state, and observe lifecycle/close events as well as open/focus events.

## Additional world simulation and editor projects

### ProjectVI: timestamped world snapshot

[ProjectVI](https://github.com/Tronkster/ProjectVI) defines a dedicated server-to-client `WORLD` message with server time, in-game seconds after midnight, clock scale, weather name, and blend duration. The server sends it on join and on world-state changes; clients extrapolate the clock locally rather than requiring a packet every tick. Its protocol specifically says a clock-only change must not restart an in-progress weather blend. The C# world API constrains the clock scale and transition duration and raises a weather-changed callback only when the weather actually changes. This is a useful wire-contract example, but the project's own notes distinguish protocol/bot tests from in-game verification and target a different runtime/build.

### Altify MP: host-owned world and stable entity selection

[Altify MP](https://github.com/Altify-Developing/altify-mp) uses a player host for shared time, weather, peds, and traffic; it has no host migration, so the session ends when the host leaves. Its entity selector chooses nearby vehicles/peds within a fixed budget, ranks by distance to any player, retains already-streamed entities with a 10 m grace distance, and delays network-ID reuse for five seconds after despawn. The README reports shared car riding but incomplete shared driving and says real players across real routers had not been tested. Its loopback/bot tests cover loss and jitter, but do not replace real-network gameplay tests.

### Sawgrass: routing buckets and ambient-population policy

[Sawgrass](https://github.com/grass-mp/sawgrass) documents a server-authoritative ECS, interest management, ownership, and routing buckets with separate clock/weather per bucket. Its [ambient-population note](https://github.com/grass-mp/sawgrass/blob/main/docs/ambient-population.md) recommends suppressing local random peds/traffic and showing network-owned entities instead of trying to replicate each client's independently generated population. The tradeoffs it cites are nondeterminism, duplicate entities, ownership hand-offs, and bandwidth. Its README reports large bot/load-test targets, but also says the client/server implementation is unpublished and in-game behavior is not fully human-verified; treat scale and gameplay claims as project-reported.

### Public ReVIved-MP fork experiments

Forks add distinct ideas that are not necessarily part of upstream:

- [Mathiasrex2003's fork](https://github.com/Mathiasrex2003/ReVIved-MP/blob/main/server/src/worldsim.rs) adds an optional virtual ambient host that generates deterministic orbiting cars and peds around a player cluster and relays them at 10 Hz. The source notes they lack drivers, parked state, outfits, and police behavior; tests are server-side harnesses, not gameplay verification.
- [DefiledSpec's fork](https://github.com/DefiledSpec/ReVIved-MP/blob/main/docs/PLUGIN-ARCHITECTURE.md) adds resource/plugin hosting, client scripts/native bridge, WebView UI, and proximity/radio voice. Its architecture targets a 0.3 ms game-thread budget and moves HTTP, audio, and UI work off that thread. This is fork-only.
- [criminalist's older divergent fork](https://github.com/criminalist/ReVIved-MP) contains commits describing per-frame processing caps and applying vehicle appearance on spawn rather than waiting for polling. It is substantially behind upstream, so these are historical implementation lessons rather than current upstream features.

These are observations of public branches/commits; GitHub does not expose uncommitted local working-tree changes. Fork branch and commit counts can change after the review date.

### Scene and object editors

[ProjectShades](https://github.com/nass01900/ProjectShades) advertises a PC Scene Studio with props/NPCs, saved scenes, free camera, keyframe sequencing, Lua addons, and world time/weather/water controls. Its scripting guidance requires yielding with `wait()` rather than running an unbounded loop. The project marks features experimental; this is a trainer/editor feature list, not evidence of multiplayer synchronization.

[VIctoryTrainer's world-editor preview](https://github.com/Keel62155/VIctoryTrainer/blob/main/WORLD-EDITOR-2.2.0.md) describes bounded object tracking, grouped transforms, collision/visibility/freeze controls, duplicate/attach/detach, undo/redo, and import/export of model keys and transforms. Its notes flag the preview as unverified in gameplay, omit undo for spawn/delete/attachments, and warn that grouped operations may partially apply. This suggests separating approved, persistent network object state from the editor's local manipulations rather than blindly broadcasting native calls.

[VI-Patch](https://github.com/ZiZc3/VI-Patch) reports a weather-fix option for PS5 build `01.002.001` and warns against enabling two weather-fix variants simultaneously. It also lists camera and visual-effect toggles; these are local menu capabilities, not a sync protocol.

## What this means for NextGenM

### Reading health and showing a persistent HUD

NextGenM already has `health` and `armour` in `PlayerState` (0–100, `255` unknown), and its Lua API exposes `GetPlayerHealth(id)` / `GetPlayerArmour(id)` as `nil` when the game port cannot read them. However, the current PS5 adapter explicitly initializes those values as unknown because it has not established the GTA VI addresses for health or armour; the protocol field alone does not mean the value is implemented. A port should first use a supported native where available, or verify its own build-specific reader, then normalize `health / maximum` to 0–100 and preserve the unknown sentinel when the read is unavailable.

The current `ngm_game_api` has a short-lived `notify` callback but no persistent HUD drawing callback. Keep native reads and rendering in the game/platform adapter: `get_local_state` fills the values for network/scripts, while an optional frame/UI callback (or a resource UI layer) would be needed for a health bar that stays on screen. Choose among game-native prompts for interaction hints, a per-frame lightweight text/rectangle API for small HUDs, and NUI for full HTML menus; these have different fullscreen, focus, and cleanup behavior.

### Weapons, inventory, outfits, cameras, and animation

VI:MP exposes GTA VI inventory-style weapons rather than assuming the GTA V weapon model. Its public Lua wrapper uses `WEAPONSPEC_*` names or joaat hashes, offers `GiveWeaponToPed(ped, weapon, ammo)`, and reports a request as accepted/refused/unknown instead of pretending it was acquired. The underlying native table contains inventory APIs for item GUID/ID lookup, collection/count, equipped-slot, ammo-in-clip, weapon attachment, weapon-object tint, removal, and drop behavior. This is important for a roleplay implementation: “weapon present,” “weapon in hand,” equipped inventory item, reserve ammo, and clip ammo are separate states.

For appearance, VI:MP has a two-level outfit model. `SetPlayerOutfit(items)` replaces a player's outfit with at most 64 MetaPed item hashes and reads the local ped back into `{hash, variant, category}` entries. The experimental piece/item functions change or remove one occupied slot and require separate `outfit_edit`, `outfit_piece`, `outfit_sync`, and `outfit_body` settings. Outfit reads occur periodically, and the project documents waiting for the game to stream the appearance before deciding that an edit succeeded. Implementations should not infer a successful item change from the native request alone; expose a pending/accepted/failed state and reread the actual outfit.

For cameras and cutscenes, the native table exposes `CreateCamera`/`CreateCameraWithParams`, gameplay-camera position/rotation/FOV, scripted camera activation/interpolation, `RenderScriptCams`, and cutscene weapon visibility. It also exposes entity/ped animations, animation dictionaries/sets, animation scenes, facial animations, scripted anim seats, and task-based reload/shoot/playback APIs. This is sufficient for a first-party adapter to implement a cinematic, first-person/third-person override, a mission cutscene, or a synchronized spectator camera. LuzLink goes one level higher by transporting spectator camera position/rotation/FOV and cutscene scene hash/playback time over its protocol, which is useful when a remote client must follow a host's cinematic state rather than creating the camera independently.

Vehicle appearance is similarly catalog-based. ViceHook reports every vehicle part as a 32-bit catalogue id rather than only a paint or wheel native; `getVehicleParts` enumerates owned/current parts, while `addVehiclePart`/`removeVehiclePart` replace or remove parts, including preset-backed parts that some native add/remove calls reject. Vehicle and prop previews are cacheable images, but the preview catalogue is external to the game API and must not be mistaken for game state.

### Saves and destructive story operations

ViceHook's save API does not delete or write save files directly. `holdGameSaves(ms)` delays story save operations and the free-roam autosave, `dropHeldSaves(bits)` removes queued operations, and `autosaveRunning()` reports whether the free-roam autosave is queued or writing. Pause-menu saves are explicitly not held. This is a useful guard around expensive model changes or state transitions: it allows the game to finish a player-character change before an autosave captures it, and warns that flow jumps may trigger real autosaves.

ViceHook also exposes `getFlowState`/`setFlowRunning`/`getFlowActiveNodes` and reports story mode under mission context. `setFlowRunning(true)` is refused while a mission is active or the flow is busy, and flow jumps from inside missions can leave a mission script in an inconsistent state. Therefore a NextGenM resource API should treat story-flow control as privileged, build-gated, and mutually exclusive with mission coordination; it should be based on a fresh flow snapshot and never assumed to be portable across builds.

LuzLink shows a protocol-side save pattern: mission completion can stage a guest `CoopProfile`, send a save-checkpoint sequence/reason/flow digest, and wait for an accepted acknowledgment containing a profile digest. It also maintains a save guard sentinel and staged-file hashes outside the mission state machine, and its decoder validates operation and save enums. This is crash-safe coordination, not a general save serialization format: NextGenM must decide whether user-owned roleplay profiles belong in server accounts and resource databases or in game save slots, and must prevent one client's save/rollback from overwriting another's.

### Recommended NextGenM integration boundary

1. Add game-adapter APIs for health/armor normalization, weapon/inventory reads and grants, outfit reads and edits, vehicle catalog parts, camera control, and animation/task application. Keep build/native identifiers behind the adapter; scripts should receive small stable values such as item keys, inventory GUIDs, and states.
2. Add explicit asynchronous states: `pending`, `accepted`, `failed`, and `confirmed_after_readback`. Async vehicle creation and outfit/weapon changes already require waiting several frames or streaming cycles.
3. Represent the full weapon state only if the adapter can read it: weapon key in hand, weapon GUID/item, reserve ammo, clip ammo, ammunition type, tint, and attachments. Do not invent a GTA V inventory layer for GTA VI.
4. Gate story/save and camera operations behind server permissions and platform support. Verify the build signature before native or memory access, and preserve the unknown/unsupported result instead of returning success-shaped values.
5. Keep multiplayer authority separate: the server can authorize a skin, weapon, vehicle, or save checkpoint, while the game adapter performs the build-specific read/write and reports a confirmed result.

### Clock and weather

1. Add a **separate world-state message**, rather than overloading `PlayerState`: include a server timestamp or minute-of-day, clock mode/rate, and weather target plus transition progress/duration. Cache the authoritative state server-side and include it on join.
2. Pick one authority (prefer server configuration; otherwise elect one stable world host). Do not accept every client's weather as an equal writer. ReVIved-MP's ambient-host/lowest-ID fallback is one concrete election policy.
3. Extrapolate between snapshots using a monotonic local clock. Correct clock drift only past a threshold; distinguish fixed, frozen, real-time, and per-client/off modes.
4. Apply the state only through a platform/game-thread callback. Add a yield/ownership rule for script resources and menus so they do not fight the server.
5. Test two actual game instances for late join, clock wrap at midnight, pause/frozen clocks, repeated weather transitions, and resource override/resume. Protocol unit tests alone do not prove native behavior.
6. Choose an explicit ambient population model (local suppression, client-hosted areas, or server simulation) and make the scope per routing bucket/world instance where needed. Define selection hysteresis and delayed network-ID reuse to avoid stream churn and stale-ID collisions.

### Passenger seats

1. Keep the existing `vehicle_owner` and `seat` representation. Resolve the vehicle owner/car before seating the remote player, and only the vehicle owner should publish its transform.
2. Define one canonical seat numbering at the protocol boundary and convert in exactly one game-adapter helper. Test driver, front passenger, rear passenger, invalid/unknown seat, occupied seat, and a two-seat vehicle. ReVIved-MP documents the cost of a one-slot conversion error.
3. Check model seat capacity and current occupancy before calling the native; choose a deterministic free-seat fallback or report that no seat is available.
4. Handle the game's autonomous tasks explicitly: prevent remote peds from jacking the driver, let a passenger exit until the game confirms it, and do not let an empty-car default move a player out of a valid passenger seat.
5. Add a reproducible two-game/bot test with a 20-second seated interval, both parked and moving; assert the passenger remains in the same car/seat and the driver stays seated. Add a separate real-player test before calling it production-ready.

### Existing integration boundary

`ngm_game_api` is intentionally narrow and platform-specific; it currently has callbacks for local state, remote spawn/update/despawn, notifications, teleport, and vehicle spawning, but no world clock/weather callback. Add any world/seat application API there (or in a closely related game-thread interface), not inside the network core. NextGenM's protocol and scripting APIs already expose vehicle ownership/seat and entry/exit events, so the passenger work is primarily adapter correctness and runtime verification. See [`ngm_game.h`](../client/core/include/ngm_game.h), [architecture](ARCHITECTURE.md), and [protocol vehicle fields](PROTOCOL.md#vehicle-fields-meaningful-only-with-bit-0).

## Additional pull-request and fork audit

This section separates reviewed code and test reports from PR/fork claims. Open PRs are not evidence of a merged NextGenM feature unless their code is promoted to a default branch.

### VI-MP open PR findings

- [VI-MP PR #176](https://github.com/VI-MP/VI-MP/pull/176) proposes server custom maps and streamed files in parallel: `.rmp`/IMZ Map Editor XML is loaded per client near the player; streamed archives are listed, SHA-256 checked and revision-gated. It also proposes `CreateObject`/`CreateObjectNoOffset` and model-name lookup. The map side has in-game tests for prop placement and streamed `.ztd` binding, but later commits are Linux/build-only.
- [VI-MP PR #158](https://github.com/VI-MP/VI-MP/pull/158) proposes lost-pose recovery and player interpolation changes. Its netbench reports reduced latency and event delay, but the PR says it was not built into `vimp.asi` or tried in game.
- [VI-MP PR #185](https://github.com/VI-MP/VI-MP/pull/185) removes 36 client experiment switches and enables phase 1-6 world/entity sync by feature handshake. It affects vehicles, traffic, parked cars, NPC reactions, objects, crime, wanted, weapons, reloads, drive-bys, loadout, bikes/boats/aircraft, deformation and projectiles. The Rust/simulator tests pass; the PR explicitly reports no C++ build or in-game test.
- [VI-MP PR #184](https://github.com/VI-MP/VI-MP/pull/184) adds `SetPedBodyShape`/`SupportsBodyShape` for 36 body controls plus character size. It has one local in-game test on the local and a non-default ped, but explicitly lacks two-player remote-copy verification and other-build support.
- [VI-MP PR #178](https://github.com/VI-MP/VI-MP/pull/178) adds opt-in custom pause menus and frontend-menu opening. Escape interception and the GTA settings menu were tested in build `1.0.2.1`; opening the GTA multiplayer pause menu itself was not tested.
- [VI-MP PR #210](https://github.com/VI-MP/VI-MP/pull/210) proposes a guarded experimental resurrection panel. It is opt-in on both client and server, but multiplayer, water, vehicle and current-develop integration safety remain untested. Its test report explicitly describes the feature as not establishing collision, save, control or multiplayer safety.
- [VI-MP PR #141](https://github.com/VI-MP/VI-MP/pull/141) proposes HTTPS/manifest/hash validation for an optional server base save in an isolated client data folder. The PR does not ship a save and explicitly says it cannot guarantee bypassing the prologue; it reports synthetic HTTPS tests but no real save/deployment/game test.
- [VI-MP PR #191](https://github.com/VI-MP/VI-MP/pull/191) proposes a spatial interest grid for the server. It preserves the existing scan/hysteresis output but finds visible entities by routing bucket and 8 neighboring cells; full scan remains the fallback for dense areas. No gameplay test is claimed.
- [VI-MP PR #179](https://github.com/VI-MP/VI-MP/pull/179) and [PR #190](https://github.com/VI-MP/VI-MP/pull/190) add resource-facing lifecycle and HTTP helpers: `ExecuteCommand("quit")` and FiveM-style `PerformHttpRequest`/`PerformHttpRequestAwait`. The HTTP implementation limits requests to HTTP(S), 30 seconds, 16 MiB responses and 256 waiting requests, and performs network work outside the game/server resource tick.

### Proximity voice chat

- VI-MP already has a source implementation for proximity voice, not only a roadmap entry. [`docs/VOICE.md`](https://github.com/VI-MP/VI-MP/blob/main/docs/VOICE.md) describes 20 ms Opus frames on the existing game UDP connection. The client captures 48 kHz mono audio, encodes at 32 kbit/s with in-band error correction, buffers jitter, conceals lost frames, and mixes speakers in stereo relative to distance and camera side. The server routes each frame to channel listeners, explicitly named players, and players inside a proximity range. It caps proximity at 100 m and a speaker at 75 frames per second.
- The implementation supports push-to-talk, open-microphone voice activity detection, configurable input/output devices, microphone/speaker gain, echo monitoring, a voice HUD/talking indicators, and server acknowledgements that report how many players heard a frame. It also exposes FiveM Mumble-compatible natives for channels, listen channels, targets, talker proximity, per-speaker volume, radio submixes, mute state and talking state. This makes pma-voice-style resources possible without inventing a new voice protocol.
- [`client/voice_test.cpp`](https://github.com/VI-MP/VI-MP/blob/main/client/voice_test.cpp) provides two-client tests for channel isolation, distance in/out of range, named-player targeting and 20% packet loss; it also has device self-test and live-tone modes. The test uses the real `vimp-server` and a 440 Hz tone, but it is a Windows/audio-build test rather than a full multiplayer gameplay capture.
- [`tools/fetch-opus.ps1`](https://github.com/VI-MP/VI-MP/blob/main/tools/fetch-opus.ps1) downloads and SHA-256 verifies libopus `1.5.2`; the build uses it from source instead of copying an unsigned binary. This is a practical dependency pattern for NextGenM: pin and verify codec binaries/source, and keep codec state outside platform-neutral networking.
- The DefiledSpec ReVIved-MP fork proposes a parallel plugin voice architecture in [`crates/revived-voice/src/lib.rs`](https://github.com/DefiledSpec/ReVIved-MP/blob/main/crates/revived-voice/src/lib.rs). [`spatial.rs`](https://github.com/DefiledSpec/ReVIved-MP/blob/main/crates/revived-voice/src/spatial.rs) implements RMS voice activity detection, cosine distance rolloff, equal-power stereo panning and a 2 m full-volume zone. [`jitter.rs`](https://github.com/DefiledSpec/ReVIved-MP/blob/main/crates/revived-voice/src/jitter.rs) reorders 20 ms UDP frames, starts at 60 ms playout, holds up to 12 frames, and fades concealed missing frames. [`server/tests/voice.rs`](https://github.com/DefiledSpec/ReVIved-MP/blob/main/server/tests/voice.rs) checks 25 m proximity, configurable 150 m shout range, radio channels across 500 m, and server mute behavior end-to-end. It is fork-only and should not be assumed to interoperate with upstream ReVIved-MP.
- ReVIved-MP's [`ROADMAP.md`](https://github.com/ReVIvedMP/ReVIved-MP/blob/main/docs/ROADMAP.md) still marks voice as planned rather than default-branch complete. LuzLink has no source-backed proximity-voice implementation in the reviewed tree; VI-MP and the DefiledSpec fork are the two concrete public implementations found for GTA VI.

Recommended NextGenM voice boundary:

1. Add a platform-neutral voice route containing mode (`proximity`, `channel`, `named-target`, `radio`), range, muted state and listener/speaker identities. Keep codec and audio-device handles behind the game/audio adapter.
2. Route audio frames outside normal serialized `PlayerState`; use unreliable 20 ms datagrams and bounded sequence numbering, while preserving a channel/routing-bucket check server-side.
3. Normalize microphone, VAD, PTT and device selection into server-authorized resource settings. Never trust a client to report its own range; enforce a server maximum and reject non-finite/missing player positions.
4. Use a jitter buffer with packet-loss concealment and a short start delay rather than immediate per-datagram playback. Mix outside the network/game-thread hot path.
5. Reuse the same 3D camera right-vector/position source as local HUD and map logic. Separate flat radio volume/submix from geometric proximity volume.
6. Test a real two-player voice session for in/out of range, channel leakage, mute, reconnect, packet loss, routing-bucket changes, device changes, speaking indicators and server/script control.

### ReVIved-MP fork implementation findings

- [Mathiasrex2003/ReVIved-MP](https://github.com/Mathiasrex2003/ReVIved-MP) contains a server-side `world_sim` mode. [`worldsim.rs`](https://github.com/Mathiasrex2003/ReVIved-MP/blob/main/server/src/worldsim.rs) deterministically assigns splitmix64 seeds, orbits cars and peds around a player cluster, and relays entities at 10 Hz. Its own source explicitly omits seated/driving cars, parked state, outfits, and police behavior; tests are server simulations, not in-game proof.
- The same fork has host-area ambient synchronization in [`ambient.rs`](https://github.com/Mathiasrex2003/ReVIved-MP/blob/main/server/src/ambient.rs): parked entities receive extra relay capacity, moving traffic is preferred, and stale traffic is removed while parked cars persist for a longer grace period. This is a more detailed fallback policy for population/interest implementation, not a verified GTA VI client implementation.
- The fork's server includes PvP policy in [`pvp.rs`](https://github.com/Mathiasrex2003/ReVIved-MP/blob/main/server/src/pvp.rs): `off`, `opt-in`, `on`, and team modes; passive state; a 2-minute passive lock after damage; and persistent passive/team choices while a recent rejoin lock is active. The implementation has server simulation coverage and can inform NextGenM permissions/duel rules, but does not prove native hit enforcement.
- The fork's permission system in [`perms.rs`](https://github.com/Mathiasrex2003/ReVIved-MP/blob/main/server/src/perms.rs) defines role/ACL nodes for trainer, player, world and vehicle actions, with cooldown buckets and role-hierarchy checks. It is useful for a server API or resource permission model, but is fork-only and not part of the upstream protocol.
- [DefiledSpec/ReVIved-MP](https://github.com/DefiledSpec/ReVIved-MP) proposes a resource/plugin architecture in [`docs/CREATING-RESOURCES.md`](https://github.com/DefiledSpec/ReVIved-MP/blob/main/docs/CREATING-RESOURCES.md) and [`docs/PLUGIN-ARCHITECTURE.md`](https://github.com/DefiledSpec/ReVIved-MP/blob/main/docs/PLUGIN-ARCHITECTURE.md). It uses sandboxed server/client Luau, SHA-256 HTTP resource sync, bounded RPC, StateBags, WebView2 UI, and proximity/radio voice. It budgets normal game-thread work at 0.3 ms and moves HTTP, UI and DSP work off-thread. The fork's plugin protocol is additional wire work and must not be assumed to interoperate with upstream ReVIved-MP.
- [TeamViceM/ReVIved-MP](https://github.com/TeamViceM/ReVIved-MP) currently compares identical to upstream `main` and does not provide a separate implementation in this review snapshot. Its open PR against upstream is a separate upstream fix for invalid player/vehicle positions, not evidence of fork-only behavior.
- [criminalist/ReVIved-MP](https://github.com/criminalist/ReVIved-MP) and other fork branches contain historical divergent commits. They are valuable only if their exact commit adds a verifiable pattern; they should not be treated as current main/default-branch features.

### Additional fork and branch evidence

- [`VALOU3336/VI-MP_custom_mapping`](https://github.com/VALOU3336/VI-MP_custom_mapping) is 362 commits behind VI-MP main but has a small ahead delta for custom map/mapping launcher support. Its changed files add mapping configuration and docs, with no evidence of a production-tested multiplayer implementation.
- ViceHook forks include a mac-oriented fork and feature branches; [afkarxyz/vicehook](https://github.com/afkarxyz/vicehook/tree/feat/optional-previews) has an optional-previews branch, but a branch name alone is not enough to establish preview or vehicle behavior. Review exact diffs and native build checks before documenting a feature.
- `SixM` descendants and archived forks are not counted as separate implementations when they point to ReVIved-MP or contain no corresponding source/test evidence.

## Repositories discovered but not used as implementation evidence

The public repository searches also surfaced `ViceLink-Optimized`, `gta6-online`, `gta6-modding-sdk`, `ML6`, `GTA6Lens`, and several menu/asset projects. Their repository descriptions/topics are not enough to establish working multiplayer clock, weather, or passenger behavior; inspect a specific source file and test report before relying on them. `SixM` is not counted as a separate active implementation because its repository is archived and points users to ReVIved-MP.
