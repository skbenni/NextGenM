# PS5 Game-Thread Bridge

## Status

The bounded SPSC command queue and a first spawn request/acknowledgement
bridge are implemented. The bridge is host-testable and is included in both
the PS5 payload source list and the CMake host-test target.

The bridge currently supports SPAWN lifecycle states **IDLE**, **QUEUED**,
**READY**, and **FAILED**. The consumer takes a command and reports completion
with the command's player ID and generation. A separate RUNNING state,
DESPAWN lifecycle, and GTA VI game-thread hook are not implemented. No remote
entity is created by the current PS5 port.

## Existing callback contract

`ngm_game_api.remote_spawn` is synchronous:

- Return `NGM_OK` (zero) only after the remote entity exists and is usable.
- Return a non-zero error while creation has not completed or has failed.
- The core sets its internal `remote.spawned` flag only after a zero return.
- While that flag is false, the core may call `remote_spawn` again on later
  snapshots.

The bridge's `ps5_game_bridge_request_spawn` follows that contract: it returns
`NGM_ERR_UNIMPLEMENTED` while a request is pending, and `NGM_OK` only after
the consumer acknowledges success. Queue insertion alone is never reported as
a successful spawn.

## Implemented handshake

1. **IDLE** – no spawn is pending.
2. **QUEUED** – one SPAWN command has been published.
3. **READY** – the consumer acknowledged successful creation.
4. **FAILED** – creation or queue insertion failed; a later callback may retry.

Duplicate requests while QUEUED do not enqueue another command. A failed
attempt gets a new 32-bit generation. The completion API checks both player ID
and generation, rejecting stale acknowledgements from an earlier lifecycle.
Queue-full returns `NGM_ERR_SPACE` and leaves the slot retryable.

Consumer integration:

- `ps5_game_bridge_take_command` dequeues a command.
- The eventual game-thread consumer must perform the actual game operation.
- It must call `ps5_game_bridge_complete_spawn` only after it knows whether
  creation really succeeded.
- The bridge itself does not call game functions and does not prove that the
  caller is on GTA VI's game thread.

## Concurrency requirements

- The queue is SPSC: exactly one producer and one consumer.
- The current payload loop is single-threaded and calls the menu/client update
  synchronously. A future network worker must not silently become a second
  producer.
- Slot status, player ID, and generation use acquire/release or atomic accesses.
- Queue initialization and teardown must happen only when neither side is
  accessing it.
- READY slots currently remain allocated. A lifecycle-safe DESPAWN/retire path
  is required before supporting player-ID reuse across many join/leave cycles.

## Remaining integration gates

- Implement and test DESPAWN, slot retirement, leave-before-spawn, and stale
  command cancellation.
- Add an explicit RUNNING/processing state if the game consumer needs it.
- Identify a GTA VI main/game-thread hook for a supported build and verify its
  thread identity at runtime.
- Drain a bounded number of commands per frame from that verified hook.
- Store and validate real entity handles; handle entity invalidation.
- Connect the bridge to the PS5 `ngm_game_api` callbacks only after the above
  lifecycle semantics are complete.
- Complete host tests, the PS5 SDK build, and an in-game smoke test.

Until those gates are met, this is asynchronous spawn infrastructure only. It
does not mean remote players can already be spawned or moved in GTA VI.
