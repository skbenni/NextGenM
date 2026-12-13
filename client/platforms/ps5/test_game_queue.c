/* Host-side tests for the PS5 queue and spawn acknowledgement bridge. */
#include "game_bridge.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

static int test_queue(void) {
    ps5_game_queue q;
    ps5_game_command in, out;
    unsigned i;
    ps5_game_queue_init(&q);
    CHECK(!ps5_game_queue_pop(&q, &out));
    memset(&in, 0, sizeof(in));
    in.type = PS5_GAME_CMD_SPAWN;
    in.player_id = 42;
    in.generation = 17;
    snprintf(in.name, sizeof(in.name), "QueueTester");
    in.state.pos[0] = 123.5f;
    CHECK(ps5_game_queue_push(&q, &in));
    CHECK(ps5_game_queue_pop(&q, &out));
    CHECK(out.type == PS5_GAME_CMD_SPAWN && out.player_id == 42);
    CHECK(out.generation == 17);
    CHECK(strcmp(out.name, "QueueTester") == 0 && out.state.pos[0] == 123.5f);
    CHECK(!ps5_game_queue_pop(&q, &out));
    for (i = 0; i < PS5_GAME_QUEUE_CAPACITY; i++) {
        in.player_id = (uint16_t)i;
        CHECK(ps5_game_queue_push(&q, &in));
    }
    CHECK(!ps5_game_queue_push(&q, &in));
    for (i = 0; i < PS5_GAME_QUEUE_CAPACITY; i++) {
        CHECK(ps5_game_queue_pop(&q, &out));
        CHECK(out.player_id == (uint16_t)i);
    }
    CHECK(!ps5_game_queue_pop(&q, &out));
    for (i = 0; i < PS5_GAME_QUEUE_CAPACITY * 3u; i++) {
        in.player_id = (uint16_t)i;
        CHECK(ps5_game_queue_push(&q, &in));
        CHECK(ps5_game_queue_pop(&q, &out));
        CHECK(out.player_id == (uint16_t)i);
    }
    return 0;
}

static int test_spawn_bridge(void) {
    ps5_game_queue q;
    ps5_game_bridge bridge;
    ps5_game_command cmd;
    ngm_player_state state;
    uint32_t first_generation;

    memset(&state, 0, sizeof(state));
    ps5_game_queue_init(&q);
    ps5_game_bridge_init(&bridge, &q);

    CHECK(ps5_game_bridge_request_spawn(&bridge, 42, "BridgeTester",
                                        NGM_PLATFORM_PS5, &state) == NGM_ERR_UNIMPLEMENTED);
    CHECK(ps5_game_bridge_request_spawn(&bridge, 42, "BridgeTester",
                                        NGM_PLATFORM_PS5, &state) == NGM_ERR_UNIMPLEMENTED);
    CHECK(ps5_game_bridge_take_command(&bridge, &cmd));
    CHECK(cmd.type == PS5_GAME_CMD_SPAWN && cmd.player_id == 42);
    first_generation = cmd.generation;
    CHECK(!ps5_game_bridge_take_command(&bridge, &cmd)); /* duplicate suppressed */
    CHECK(ps5_game_bridge_complete_spawn(&bridge, 42, first_generation, 1));
    CHECK(ps5_game_bridge_request_spawn(&bridge, 42, "BridgeTester",
                                        NGM_PLATFORM_PS5, &state) == NGM_OK);

    CHECK(ps5_game_bridge_request_spawn(&bridge, 7, "RetryTester",
                                        NGM_PLATFORM_PS5, &state) == NGM_ERR_UNIMPLEMENTED);
    CHECK(ps5_game_bridge_take_command(&bridge, &cmd));
    first_generation = cmd.generation;
    CHECK(ps5_game_bridge_complete_spawn(&bridge, 7, first_generation, 0));
    CHECK(ps5_game_bridge_request_spawn(&bridge, 7, "RetryTester",
                                        NGM_PLATFORM_PS5, &state) == NGM_ERR_UNIMPLEMENTED);
    CHECK(ps5_game_bridge_take_command(&bridge, &cmd));
    CHECK(cmd.generation != first_generation);
    CHECK(!ps5_game_bridge_complete_spawn(&bridge, 7, first_generation, 1));
    CHECK(ps5_game_bridge_complete_spawn(&bridge, 7, cmd.generation, 1));
    CHECK(ps5_game_bridge_request_spawn(&bridge, 7, "RetryTester",
                                        NGM_PLATFORM_PS5, &state) == NGM_OK);

    /* A full queue must not leave a phantom pending request. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = PS5_GAME_CMD_NOTIFY;
    while (ps5_game_queue_push(&q, &cmd)) { }
    CHECK(ps5_game_bridge_request_spawn(&bridge, 99, "FullQueue",
                                        NGM_PLATFORM_PS5, &state) == NGM_ERR_SPACE);
    while (ps5_game_queue_pop(&q, &cmd)) { }
    CHECK(ps5_game_bridge_request_spawn(&bridge, 99, "FullQueue",
                                        NGM_PLATFORM_PS5, &state) == NGM_ERR_UNIMPLEMENTED);
    CHECK(ps5_game_bridge_take_command(&bridge, &cmd));
    CHECK(cmd.player_id == 99);
    return 0;
}

int main(void) {
    CHECK(test_queue() == 0);
    CHECK(test_spawn_bridge() == 0);
    puts("PS5 game queue and spawn bridge tests passed");
    return 0;
}
