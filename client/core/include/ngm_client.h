/* Session client: joins a server and keeps remote players in sync.
 * Not thread-safe: call all functions from one (network) thread. */
#ifndef NGM_CLIENT_H
#define NGM_CLIENT_H

#include "ngm_game.h"
#include "ngm_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NGM_MAX_REMOTE_PLAYERS 256

typedef enum ngm_conn_state {
    NGM_CONN_DISCONNECTED = 0,
    NGM_CONN_CONNECTING = 1,
    NGM_CONN_CONNECTED = 2
} ngm_conn_state;

typedef struct ngm_client_config {
    uint8_t platform;        /* enum ngm_platform */
    uint32_t game_version;   /* build of the game, set by the platform port */
    char name[NGM_MAX_NAME_LEN + 1];
    uint16_t send_rate_hz;   /* STATE packets per second, 0 = 20 */
} ngm_client_config;

typedef struct ngm_remote_info {
    uint16_t id;
    uint8_t platform;
    char name[NGM_MAX_NAME_LEN + 1];
    int spawned;
    ngm_player_state state;
} ngm_remote_info;

typedef struct ngm_client ngm_client;

ngm_client *ngm_client_create(const ngm_client_config *cfg, const ngm_game_api *game);
void ngm_client_destroy(ngm_client *c);

/* Starts joining host:port (host = IP or domain). Resolves DNS (blocking).
 * Progress happens in ngm_client_update. */
int ngm_client_connect(ngm_client *c, const char *host, uint16_t port, uint64_t now_ms);

/* Call often (every 5–20 ms) with a monotonic millisecond clock. */
void ngm_client_update(ngm_client *c, uint64_t now_ms);

/* Leaves the server and despawns all remote players. */
void ngm_client_disconnect(ngm_client *c);

ngm_conn_state ngm_client_state(const ngm_client *c);
/* Human-readable reason for the last disconnect/failure ("" if none). */
const char *ngm_client_last_error(const ngm_client *c);
const char *ngm_client_server_name(const ngm_client *c);
uint16_t ngm_client_player_id(const ngm_client *c);
/* Round-trip time in ms, -1 if unknown. */
int ngm_client_ping_ms(const ngm_client *c);
/* Number of known remote players; ngm_client_remote(c, i, &out) for i < count. */
int ngm_client_remote_count(const ngm_client *c);
int ngm_client_remote(const ngm_client *c, int index, ngm_remote_info *out);

#ifdef __cplusplus
}
#endif
#endif
