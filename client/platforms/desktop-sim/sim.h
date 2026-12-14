/* Shared between the simulator's commands (main.c) and its web controller (web.c). */
#ifndef NGM_SIM_H
#define NGM_SIM_H

#include "ngm_client.h"

#include <stddef.h>
#include <stdint.h>

extern int g_verbose;
uint64_t now_ms(void);
void sleep_ms(unsigned ms);
void sim_auth(ngm_client *c, const char *account, const char *player, const char *password, int *step);
void sim_flags_text(const ngm_player_state *s, char *out, size_t cap);

/* ngm-sim web: serve the controller page and run one player from it. */
int cmd_web(const char *address, const char *listen_addr, uint16_t port, const char *known_file, const char *cache_dir);

#endif
