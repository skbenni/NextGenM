#include "game_bridge.h"

#include <string.h>

static int load_status(const ps5_game_bridge_slot *slot) {
    return __atomic_load_n(&slot->status, __ATOMIC_ACQUIRE);
}

static int find_slot(ps5_game_bridge *bridge, uint16_t player_id, int *free_slot) {
    unsigned i;
    *free_slot = -1;
    for (i = 0; i < PS5_GAME_BRIDGE_SLOTS; i++) {
        ps5_game_bridge_slot *slot = &bridge->slots[i];
        int status = load_status(slot);
        uint16_t id = __atomic_load_n(&slot->player_id, __ATOMIC_RELAXED);
        if (status != PS5_GAME_SPAWN_IDLE && id == player_id) return (int)i;
        if ((status == PS5_GAME_SPAWN_IDLE || status == PS5_GAME_SPAWN_FAILED) &&
            *free_slot < 0) *free_slot = (int)i;
    }
    return -1;
}

void ps5_game_bridge_init(ps5_game_bridge *bridge, ps5_game_queue *queue) {
    if (!bridge) return;
    memset(bridge, 0, sizeof(*bridge));
    bridge->queue = queue;
}

int ps5_game_bridge_request_spawn(ps5_game_bridge *bridge, uint16_t player_id,
                                  const char *name, uint8_t platform,
                                  const ngm_player_state *state) {
    ps5_game_command command;
    ps5_game_bridge_slot *slot;
    uint32_t generation;
    int free_slot, index, status;

    if (!bridge || !bridge->queue || !name || !state) return NGM_ERR_ARG;
    index = find_slot(bridge, player_id, &free_slot);
    if (index >= 0) {
        slot = &bridge->slots[index];
        status = load_status(slot);
        if (status == PS5_GAME_SPAWN_READY) return NGM_OK;
        if (status == PS5_GAME_SPAWN_QUEUED) return NGM_ERR_UNIMPLEMENTED;
    } else {
        if (free_slot < 0) return NGM_ERR_SPACE;
        slot = &bridge->slots[free_slot];
        index = free_slot;
    }

    generation = __atomic_load_n(&slot->generation, __ATOMIC_RELAXED) + 1u;
    if (generation == 0) generation = 1u;
    __atomic_store_n(&slot->player_id, player_id, __ATOMIC_RELAXED);
    __atomic_store_n(&slot->generation, generation, __ATOMIC_RELAXED);
    __atomic_store_n(&slot->status, PS5_GAME_SPAWN_QUEUED, __ATOMIC_RELEASE);

    memset(&command, 0, sizeof(command));
    command.type = PS5_GAME_CMD_SPAWN;
    command.player_id = player_id;
    command.generation = generation;
    command.platform = platform;
    strncpy(command.name, name, sizeof(command.name) - 1u);
    command.state = *state;

    if (!ps5_game_queue_push(bridge->queue, &command)) {
        __atomic_store_n(&slot->status, PS5_GAME_SPAWN_FAILED, __ATOMIC_RELEASE);
        return NGM_ERR_SPACE;
    }
    return NGM_ERR_UNIMPLEMENTED;
}

int ps5_game_bridge_take_command(ps5_game_bridge *bridge, ps5_game_command *out) {
    if (!bridge || !bridge->queue || !out) return 0;
    return ps5_game_queue_pop(bridge->queue, out);
}

int ps5_game_bridge_complete_spawn(ps5_game_bridge *bridge,
                                   uint16_t player_id, uint32_t generation,
                                   int success) {
    unsigned i;
    if (!bridge || generation == 0) return 0;
    for (i = 0; i < PS5_GAME_BRIDGE_SLOTS; i++) {
        ps5_game_bridge_slot *slot = &bridge->slots[i];
        if (__atomic_load_n(&slot->player_id, __ATOMIC_RELAXED) != player_id)
            continue;
        if (__atomic_load_n(&slot->generation, __ATOMIC_RELAXED) != generation)
            continue;
        if (load_status(slot) != PS5_GAME_SPAWN_QUEUED) return 0;
        __atomic_store_n(&slot->status,
                         success ? PS5_GAME_SPAWN_READY : PS5_GAME_SPAWN_FAILED,
                         __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}
