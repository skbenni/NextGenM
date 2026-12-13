/* The interface every platform port implements (PS5, later Xbox/PC).
 *
 * The client core never touches game memory itself. Everything that depends
 * on a specific game build – reading the local player, creating characters
 * for other players, showing text – goes through this table. A new platform
 * only has to fill it in; protocol, menu and server stay identical, which is
 * what makes crossplay possible. */
#ifndef NGM_GAME_H
#define NGM_GAME_H

#include "ngm_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ngm_game_api {
    void *user;

    /* Fills *out with the local player's world state. Returns 1 if the
     * player currently exists in the world, 0 otherwise (loading, menus). */
    int (*get_local_state)(void *user, ngm_player_state *out);

    /* Creates a visible character for another player. Returns 0 on success.
     * If it fails, the core retries on the next snapshot. */
    int (*remote_spawn)(void *user, uint16_t id, const char *name, uint8_t platform, const ngm_player_state *s);

    /* New network state for a spawned remote player (about tick_rate per second).
     * The port should interpolate between updates for smooth movement. */
    void (*remote_update)(void *user, uint16_t id, const ngm_player_state *s);

    /* Removes the character of a remote player. */
    void (*remote_despawn)(void *user, uint16_t id);

    /* Optional: short on-screen notification. May be NULL. */
    void (*notify)(void *user, const char *msg);
} ngm_game_api;

#ifdef __cplusplus
}
#endif
#endif
