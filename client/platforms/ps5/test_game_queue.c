/* Host-side tests for the PS5 SPSC command queue. */
#include "game_queue.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

int main(void) {
    ps5_game_queue q;
    ps5_game_command in, out;
    unsigned i;

    ps5_game_queue_init(&q);
    CHECK(!ps5_game_queue_pop(&q, &out));
    memset(&in, 0, sizeof(in));
    in.type = PS5_GAME_CMD_SPAWN;
    in.player_id = 42;
    snprintf(in.name, sizeof(in.name), "QueueTester");
    in.state.pos[0] = 123.5f;
    CHECK(ps5_game_queue_push(&q, &in));
    memset(&out, 0, sizeof(out));
    CHECK(ps5_game_queue_pop(&q, &out));
    CHECK(out.type == PS5_GAME_CMD_SPAWN);
    CHECK(out.player_id == 42);
    CHECK(strcmp(out.name, "QueueTester") == 0);
    CHECK(out.state.pos[0] == 123.5f);
    CHECK(!ps5_game_queue_pop(&q, &out));

    for (i = 0; i < PS5_GAME_QUEUE_CAPACITY; i++) {
        in.player_id = (uint16_t)i;
        CHECK(ps5_game_queue_push(&q, &in));
    }
    CHECK(!ps5_game_queue_push(&q, &in)); /* full must fail, never overwrite */
    for (i = 0; i < PS5_GAME_QUEUE_CAPACITY; i++) {
        CHECK(ps5_game_queue_pop(&q, &out));
        CHECK(out.player_id == (uint16_t)i);
    }
    CHECK(!ps5_game_queue_pop(&q, &out));

    /* Exercise index wrap-around while preserving FIFO order. */
    for (i = 0; i < PS5_GAME_QUEUE_CAPACITY * 3u; i++) {
        in.player_id = (uint16_t)i;
        CHECK(ps5_game_queue_push(&q, &in));
        CHECK(ps5_game_queue_pop(&q, &out));
        CHECK(out.player_id == (uint16_t)i);
    }

    puts("PS5 game queue tests passed");
    return 0;
}
