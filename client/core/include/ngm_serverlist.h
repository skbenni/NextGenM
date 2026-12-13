/* Saved servers ("host[:port]"), with live status via QUERY/INFO. */
#ifndef NGM_SERVERLIST_H
#define NGM_SERVERLIST_H

#include "ngm_net.h"
#include "ngm_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NGM_MAX_SERVERS 64
#define NGM_MAX_HOST_LEN 253

typedef enum ngm_server_status {
    NGM_SRV_UNKNOWN = 0,
    NGM_SRV_QUERYING,
    NGM_SRV_ONLINE,
    NGM_SRV_OFFLINE,
    NGM_SRV_BAD_ADDRESS
} ngm_server_status;

typedef struct ngm_server_entry {
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    ngm_server_status status;
    /* valid when status == NGM_SRV_ONLINE */
    char name[65];
    char description[129];
    uint16_t players, max_players;
    uint32_t game_version;
    uint8_t platform_mask;
    int ping_ms;
    /* internal */
    ngm_sock sock;
    ngm_addr addr;
    uint32_t nonce;
    uint64_t sent_ms;
    int tries;
} ngm_server_entry;

typedef struct ngm_server_list {
    ngm_server_entry entries[NGM_MAX_SERVERS];
    int count;
    uint32_t rng;
} ngm_server_list;

/* Parses "host", "host:port", "1.2.3.4:27450", "[::1]:27450" or a bare IPv6.
 * Missing port = NGM_DEFAULT_PORT. Returns NGM_OK or NGM_ERR_ARG. */
int ngm_parse_address(const char *in, char *host, size_t host_cap, uint16_t *port);

void ngm_serverlist_init(ngm_server_list *l);
/* Adds an address; returns its index (existing index for duplicates) or < 0. */
int ngm_serverlist_add(ngm_server_list *l, const char *address);
int ngm_serverlist_remove(ngm_server_list *l, int index);
/* One "host:port" per line, '#' starts a comment. Missing file = empty list. */
int ngm_serverlist_load(ngm_server_list *l, const char *path);
int ngm_serverlist_save(const ngm_server_list *l, const char *path);
/* Sends QUERY to every server (resolves DNS: blocking). */
void ngm_serverlist_refresh(ngm_server_list *l, uint64_t now_ms);
/* Reads INFO answers, retries and marks timeouts. Call often. */
void ngm_serverlist_update(ngm_server_list *l, uint64_t now_ms);
/* Closes sockets. */
void ngm_serverlist_close(ngm_server_list *l);

#ifdef __cplusplus
}
#endif
#endif
