/* Bounded single-producer/single-consumer queue for PS5 game commands.
 *
 * Producer: payload/network update context.
 * Consumer: a verified GTA VI game-thread hook (not implemented yet).
 *
 * The queue is deliberately SPSC. Do not call push from multiple threads or
 * pop from multiple threads. GCC/Clang __atomic builtins provide the required
 * acquire/release ordering without changing the project's C99 language mode.
 */
#ifndef NGM_PS5_GAME_QUEUE_H
#define NGM_PS5_GAME_QUEUE_H

#include "ngm_game.h"

#include <stdint.h>

#define PS5_GAME_QUEUE_CAPACITY 256u
#define PS5_GAME_QUEUE_NAME_LEN 33u
#define PS5_GAME_QUEUE_MSG_LEN 128u

typedef enum ps5_game_command_type {
    PS5_GAME_CMD_SPAWN = 1,
    PS5_GAME_CMD_UPDATE = 2,
    PS5_GAME_CMD_DESPAWN = 3,
    PS5_GAME_CMD_NOTIFY = 4
} ps5_game_command_type;

typedef struct ps5_game_command {
    ps5_game_command_type type;
    uint16_t player_id;
    uint32_t generation; /* rejects acknowledgements from an older player lifecycle */
    uint8_t platform;
    char name[PS5_GAME_QUEUE_NAME_LEN];
    ngm_player_state state;
    char message[PS5_GAME_QUEUE_MSG_LEN];
} ps5_game_command;

typedef struct ps5_game_queue {
    uint32_t read_pos;
    uint32_t write_pos;
    ps5_game_command items[PS5_GAME_QUEUE_CAPACITY];
} ps5_game_queue;

void ps5_game_queue_init(ps5_game_queue *queue);

/* Returns 1 when queued, 0 when full or arguments are invalid. */
int ps5_game_queue_push(ps5_game_queue *queue, const ps5_game_command *command);

/* Returns 1 when an item was read, 0 when empty or arguments are invalid. */
int ps5_game_queue_pop(ps5_game_queue *queue, ps5_game_command *command);

#endif
