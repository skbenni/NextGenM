# PS5 Game-Thread Bridge

## Status

This document defines the integration contract for the PS5 command queue. The
queue implementation exists, but no GTA VI game-thread hook or command consumer
is implemented. No remote entity is created by the current PS5 port.

## Existing callback contract

`ngm_game_api.remote_spawn` is synchronous:

- Return `NGM_OK` (zero) only after the remote entity exists and is usable.
- Return a non-zero error while creation has not completed or has failed.
- The core sets its internal `remote.spawned` flag only after a zero return.
- While that flag is false, the core may call `remote_spawn` again on later
  snapshots.

Therefore, a callback must never return success merely because a SPAWN command
was copied into the queue. Doing so makes the core send UPDATE commands for an
entity that does not exist yet.

## Required asynchronous handshake

The bridge must maintain one lifecycle record per remote player ID, with states:

1. **IDLE** – no spawn is pending and no entity is known to exist.
2. **QUEUED** – exactly one SPAWN command has been published.
3. **RUNNING** – the game-thread consumer has taken the command and is executing
   the game-specific creation operation.
4. **READY** – the consumer confirms that a valid entity exists.
5. **FAILED** – creation failed; the next callback may retry.
6. **DESPAWN_QUEUED** – removal has been requested and must not be lost.

Callback behavior:

- IDLE: enqueue one SPAWN; transition to QUEUED; return non-zero.
- QUEUED/RUNNING: do not enqueue a duplicate; return non-zero.
- READY: return zero. The core can now mark the player as spawned.
- FAILED: enqueue a new attempt if capacity permits; transition to QUEUED;
  return non-zero.
- Despawn: publish a removal request and retire the lifecycle record only after
  the consumer has processed it, or use a separately guaranteed removal path.

Consumer behavior:

- Pop commands only from the verified game-thread context.
- Perform all game entity operations there, never in the network/payload context.
- Publish completion status only after the operation has actually succeeded or
  failed.
- Reject stale completions using a generation/token, not only the 16-bit player
  ID. A player may leave and a new session may reuse an ID while an old command
  is still in flight.

## Concurrency requirements

- The current queue is SPSC: exactly one producer and one consumer.
- The current payload loop is single-threaded and calls the menu/client update
  synchronously. A future network worker must not silently become a second
  producer.
- Lifecycle status shared between producer and consumer needs explicit
  acquire/release atomic access or a message-based acknowledgement path.
- Queue-full behavior must be explicit. SPAWN may be retried on a later
  snapshot; DESPAWN must not be silently discarded. UPDATE commands may be
  coalesced to the newest state rather than consuming unbounded queue capacity.
- Queue initialization and teardown must happen only when neither side is
  accessing it.

## Integration gate

Do not connect this bridge to real game calls until all of the following are
true:

- A GTA VI main/game-thread hook is identified for a supported build.
- The hook's thread identity is verified at runtime.
- The consumer is invoked from that hook and drains a bounded number of
  commands per frame.
- Spawn success means a real entity handle was created and stored.
- Update/despawn validate the stored handle and handle entity invalidation.
- Host tests cover duplicate spawn requests, delayed acknowledgement, failure
  and retry, stale acknowledgements, queue-full behavior, and leave-before-spawn.
- The PS5 SDK build and an in-game smoke test are completed.

Until then, the queue is infrastructure only. It is not evidence that remote
players can already be spawned or moved in GTA VI.
