#include "game_queue.h"

#include <string.h>

void ps5_game_queue_init(ps5_game_queue *queue) {
    if (!queue) return;
    memset(queue, 0, sizeof(*queue));
}

int ps5_game_queue_push(ps5_game_queue *queue, const ps5_game_command *command) {
    uint32_t write_pos, read_pos;
    if (!queue || !command) return 0;

    write_pos = __atomic_load_n(&queue->write_pos, __ATOMIC_RELAXED);
    read_pos = __atomic_load_n(&queue->read_pos, __ATOMIC_ACQUIRE);
    if ((uint32_t)(write_pos - read_pos) >= PS5_GAME_QUEUE_CAPACITY) return 0;

    queue->items[write_pos % PS5_GAME_QUEUE_CAPACITY] = *command;
    __atomic_store_n(&queue->write_pos, write_pos + 1u, __ATOMIC_RELEASE);
    return 1;
}

int ps5_game_queue_pop(ps5_game_queue *queue, ps5_game_command *command) {
    uint32_t read_pos, write_pos;
    if (!queue || !command) return 0;

    read_pos = __atomic_load_n(&queue->read_pos, __ATOMIC_RELAXED);
    write_pos = __atomic_load_n(&queue->write_pos, __ATOMIC_ACQUIRE);
    if (read_pos == write_pos) return 0;

    *command = queue->items[read_pos % PS5_GAME_QUEUE_CAPACITY];
    __atomic_store_n(&queue->read_pos, read_pos + 1u, __ATOMIC_RELEASE);
    return 1;
}
