/* PS5 implementation of ngm_game_api – THE PART THAT STILL NEEDS GAME RESEARCH.
 *
 * Everything here depends on the exact GTA VI build running on the console:
 * function addresses, structure layouts and how to create a character. None of
 * that is public, so every function below is a clearly marked stub. They are
 * safe: they never touch game memory, so the payload can already be loaded
 * and tested for networking (see autoconnect in main.c).
 *
 * To finish the port, for ONE game build (set NGM_PS5_GAME_VERSION):
 *   1. get_local_state  – find the local player entity, read position,
 *                         heading, velocity, vehicle/sprint flags.
 *   2. remote_spawn     – create a ped with a default model at the given
 *                         position, disable its AI, keep a handle per id.
 *   3. remote_update    – move/rotate that ped (interpolate between updates
 *                         using state->vel; the network sends ~20 Hz).
 *   4. remote_despawn   – delete the ped.
 *   5. hooks            – add an "Online Modus" item to the main menu, draw
 *                         ngm_menu_view, forward buttons, open the system
 *                         keyboard for the server address.
 * Game calls must run on the game's main thread. The network thread
 * (main.c) must only queue work; see the TODO in ps5_game_poll. */
#include "game_ps5.h"

#include <stdio.h>
#include <string.h>

static int ps5_get_local_state(void *user, ngm_player_state *out) {
    (void)user;
    (void)out;
    /* TODO(game): read local player. Returning 0 = "not in the world":
     * the client then sends no position, which is always safe. */
    return 0;
}

static int ps5_remote_spawn(void *user, uint16_t id, const char *name, uint8_t platform, const ngm_player_state *s) {
    (void)user;
    (void)s;
    /* TODO(game): create a ped for this player (on the game thread). */
    printf("[NextGenM] spawn #%u %s (%s) – Spiel-Hook fehlt noch\n", id, name, ngm_platform_name(platform));
    return 0; /* report success so the core does not retry every tick */
}

static void ps5_remote_update(void *user, uint16_t id, const ngm_player_state *s) {
    (void)user;
    (void)id;
    (void)s;
    /* TODO(game): move the ped. */
}

static void ps5_remote_despawn(void *user, uint16_t id) {
    (void)user;
    printf("[NextGenM] despawn #%u\n", id);
    /* TODO(game): delete the ped. */
}

static void ps5_notify(void *user, const char *msg) {
    (void)user;
    /* TODO(system): show an on-screen notification. For now: payload log. */
    printf("[NextGenM] %s\n", msg);
}

void ps5_game_api(ngm_game_api *api) {
    memset(api, 0, sizeof(*api));
    api->get_local_state = ps5_get_local_state;
    api->remote_spawn = ps5_remote_spawn;
    api->remote_update = ps5_remote_update;
    api->remote_despawn = ps5_remote_despawn;
    api->notify = ps5_notify;
}

int ps5_game_install_hooks(ngm_menu *menu) {
    (void)menu;
    /* TODO(game): install menu/input/draw hooks for the supported game build. */
    return NGM_ERR_UNIMPLEMENTED;
}

void ps5_game_poll(ngm_menu *menu, uint64_t now_ms) {
    (void)menu;
    (void)now_ms;
    /* TODO(game): drain a lock-free queue filled by the game-thread hooks:
     *   button  -> ngm_menu_input(menu, ..., now_ms)
     *   "Online Modus" chosen -> ngm_menu_open(menu, now_ms)
     *   keyboard result -> ngm_menu_text(menu, text, now_ms)
     * and publish ngm_menu_view for the draw hook. */
}
