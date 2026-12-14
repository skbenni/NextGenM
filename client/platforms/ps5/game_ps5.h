/* PS5 game integration for GTA VI. See README.md in this folder. */
#ifndef NGM_GAME_PS5_H
#define NGM_GAME_PS5_H

#include "ngm_menu.h"

/* Game version of the running GTA VI (e.g. 1002001), 0 if not found/unsupported. */
uint32_t ps5_game_version(void);

/* The build these offsets support, also when the game is not running yet
 * (the launcher connects before it starts the game). */
uint32_t ps5_game_supported_version(void);

/* Starts GTA VI (PPSA38500) for the foreground user. 0 or an error code. */
int ps5_game_launch(void);

/* Our player id on the server (0 = not connected), so a remote player who
 * rides in our vehicle can be seated in it. */
void ps5_game_set_player_id(uint16_t id);

/* Fills the ngm_game_api table with the PS5 implementation. */
void ps5_game_api(ngm_game_api *api);

/* Hooks the game's main/pause menu ("Online Mode" entry, input, drawing,
 * keyboard). Returns NGM_OK or NGM_ERR_UNIMPLEMENTED while the game offsets
 * are not known yet. */
int ps5_game_install_hooks(ngm_menu *menu);

/* Called every network tick: forwards pending menu input/keyboard text from
 * the game thread to the menu (thread hand-off). */
void ps5_game_poll(ngm_menu *menu, uint64_t now_ms);

#endif
