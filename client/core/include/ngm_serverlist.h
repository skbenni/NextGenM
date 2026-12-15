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

typedef enum ngm_logo_state {
    NGM_LOGO_NONE = 0,    /* the server has no logo (or not asked yet) */
    NGM_LOGO_LOADING,
    NGM_LOGO_READY,       /* logo/logo_len hold the checked PNG or JPEG */
    NGM_LOGO_FAILED
} ngm_logo_state;

typedef struct ngm_server_entry {
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    ngm_server_status status;
    /* valid when status == NGM_SRV_ONLINE */
    char name[65];
    char description[NGM_MAX_STR + 1];
    uint16_t players, max_players;
    uint32_t game_version;
    uint8_t platform_mask;
    uint8_t flags;              /* NGM_SERVER_FLAG_MODDED */
    uint16_t resource_files;    /* files a modded server makes clients download */
    uint32_t download_size;
    int ping_ms;
    /* 1 = from the official list of the central server (not saved, not removable) */
    int official;
    /* server logo (loaded after INFO, kept in the cache directory) */
    ngm_logo_state logo_state;
    uint32_t logo_size;
    uint8_t logo_sha256[NGM_SHA256_LEN];
    uint8_t *logo;
    uint32_t logo_len;
    /* internal */
    ngm_sock sock;
    ngm_addr addr;
    uint32_t nonce;
    uint64_t sent_ms;
    int tries;
    uint8_t *logo_have;
    uint32_t logo_chunks, logo_got;
    uint64_t logo_req_ms, logo_start_ms;
} ngm_server_entry;

typedef struct ngm_server_list {
    ngm_server_entry entries[NGM_MAX_SERVERS];
    int count;
    uint32_t rng;
    char cache_dir[200]; /* where logos are kept, "" = not kept */
} ngm_server_list;

/* Parses "host", "host:port", "1.2.3.4:27450", "[::1]:27450" or a bare IPv6.
 * Missing port = NGM_DEFAULT_PORT. Returns NGM_OK or NGM_ERR_ARG. */
int ngm_parse_address(const char *in, char *host, size_t host_cap, uint16_t *port);
/* The same with another default port. */
int ngm_parse_address_port(const char *in, char *host, size_t host_cap, uint16_t *port, uint16_t default_port);

void ngm_serverlist_init(ngm_server_list *l);
/* Adds an address; returns its index (existing index for duplicates) or < 0. */
int ngm_serverlist_add(ngm_server_list *l, const char *address);
int ngm_serverlist_remove(ngm_server_list *l, int index);
/* One "host:port" per line, '#' starts a comment. Missing file = empty list. */
int ngm_serverlist_load(ngm_server_list *l, const char *path);
int ngm_serverlist_save(const ngm_server_list *l, const char *path);
/* Replaces the official entries (ngm_central_list) with `list`; servers the
   player saved stay as they are. Official entries are never saved. */
void ngm_serverlist_set_official(ngm_server_list *l, const ngm_listed_server *list, int count);
/* Sends QUERY to every server (resolves DNS: blocking). */
void ngm_serverlist_refresh(ngm_server_list *l, uint64_t now_ms);
/* Reads INFO answers, retries and marks timeouts. Call often. */
void ngm_serverlist_update(ngm_server_list *l, uint64_t now_ms);
/* Closes sockets and frees logos. */
void ngm_serverlist_close(ngm_server_list *l);
/* Keep downloaded logos in this directory (created if missing). */
void ngm_serverlist_set_cache(ngm_server_list *l, const char *dir);
/* "Standard" or "Modded" (from the INFO flags). */
const char *ngm_server_kind(const ngm_server_entry *e);

#ifdef __cplusplus
}
#endif
#endif
