/* PS5 game integration for GTA VI. See README.md in this folder. */
#ifndef NGM_GAME_PS5_H
#define NGM_GAME_PS5_H

#include "ngm_menu.h"

/* Game version of the running GTA VI (e.g. 1002001), 0 if not found/unsupported. */
uint32_t ps5_game_version(void);

/* Fills the ngm_game_api table with the PS5 implementation. */
void ps5_game_api(ngm_game_api *api);

/* Hooks the game's main/pause menu ("Online Modus" entry, input, drawing,
 * keyboard). Returns NGM_OK or NGM_ERR_UNIMPLEMENTED while the game offsets
 * are not known yet. */
int ps5_game_install_hooks(ngm_menu *menu);

/* Called every network tick: forwards pending menu input/keyboard text from
 * the game thread to the menu (thread hand-off). */
void ps5_game_poll(ngm_menu *menu, uint64_t now_ms);

#endif
