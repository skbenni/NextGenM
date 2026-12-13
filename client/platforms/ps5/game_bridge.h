/* Spawn request/acknowledgement bridge between the payload and game thread.
 * One producer calls request_spawn; one game-thread consumer calls take_command
 * and complete_spawn. This module does not invoke GTA VI functions.
 */
#ifndef NGM_PS5_GAME_BRIDGE_H
#define NGM_PS5_GAME_BRIDGE_H

#include "game_queue.h"

#define PS5_GAME_BRIDGE_SLOTS 256u

typedef struct ps5_game_bridge_slot {
    uint16_t player_id;
    uint32_t generation;
    int status;
} ps5_game_bridge_slot;

typedef struct ps5_game_bridge {
    ps5_game_queue *queue;
    ps5_game_bridge_slot slots[PS5_GAME_BRIDGE_SLOTS];
} ps5_game_bridge;

enum ps5_game_spawn_status {
    PS5_GAME_SPAWN_IDLE = 0,
    PS5_GAME_SPAWN_QUEUED = 1,
    PS5_GAME_SPAWN_READY = 2,
    PS5_GAME_SPAWN_FAILED = 3
};

void ps5_game_bridge_init(ps5_game_bridge *bridge, ps5_game_queue *queue);

/* Core callback adapter: NGM_OK only after game-thread acknowledgement. */
int ps5_game_bridge_request_spawn(ps5_game_bridge *bridge, uint16_t player_id,
                                  const char *name, uint8_t platform,
                                  const ngm_player_state *state);

/* Game-thread side: dequeue one command and acknowledge its real result. */
int ps5_game_bridge_take_command(ps5_game_bridge *bridge, ps5_game_command *out);
int ps5_game_bridge_complete_spawn(ps5_game_bridge *bridge,
                                   uint16_t player_id, uint32_t generation,
                                   int success);

#endif
