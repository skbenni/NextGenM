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
#define NGM_MAX_DOWNLOAD_FILES 4096
/* Most a client stores for one server; larger offers are refused (console storage). */
#define NGM_MAX_DOWNLOAD_BYTES (512u * 1024u * 1024u)

typedef enum ngm_conn_state {
    NGM_CONN_DISCONNECTED = 0,
    NGM_CONN_CONNECTING = 1,
    NGM_CONN_CONNECTED = 2
} ngm_conn_state;

typedef enum ngm_auth_state {
    NGM_AUTH_NONE = 0,    /* not connected, or the server has no accounts */
    NGM_AUTH_NEEDED,      /* the server asks: log in or create an account (show the account screen) */
    NGM_AUTH_PENDING,     /* sent, waiting for the answer */
    NGM_AUTH_OK           /* logged in: in the world */
} ngm_auth_state;

typedef struct ngm_client_config {
    uint8_t platform;        /* enum ngm_platform */
    uint32_t game_version;   /* build of the game, set by the platform port */
    char name[NGM_MAX_NAME_LEN + 1];
    uint16_t send_rate_hz;   /* STATE packets per second, 0 = 30 */
    /* Where resource files of modded servers are kept (created if missing),
       e.g. "/data/nextgenm/cache". Empty = no downloads (files count as failed). */
    char cache_dir[200];
    /* 1 = do not run the client scripts of modded servers (they are still
       downloaded). Default 0: they run, sandboxed (docs/SCRIPTING.md). */
    int no_client_scripts;
    /* Remembered logins ("stay logged in"), e.g. "/data/nextgenm/accounts.txt".
       Empty = never remembered. Holds a key derived from the password, never
       the password itself. */
    char accounts_file[200];
    /* Keys of servers seen before ("trust on first use", like SSH), e.g.
       "/data/nextgenm/known_servers.txt". If a server's key changes, joining
       stops with a warning (someone may be in between). Empty = no check. */
    char known_servers_file[200];
    /* Central account server (protocol 6), "host[:port]". Empty = the
       official one (NGM_CENTRAL_ADDRESS in ngm_central.h), "off" = none. */
    char central_address[262];
    /* Saved central login, e.g. "/data/nextgenm/central.txt": account name,
       a key derived from the password, the current ticket and its secret.
       Empty = not saved (log in every time). Several processes (launcher
       app, payload) may share it. */
    char central_file[200];
} ngm_client_config;

typedef struct ngm_remote_info {
    uint16_t id;
    uint8_t platform;
    uint64_t model;
    char name[NGM_MAX_NAME_LEN + 1];
    int spawned;
    ngm_player_state state;
} ngm_remote_info;

typedef struct ngm_download_info {
    int files_total, files_done, files_failed;
    uint64_t bytes_total, bytes_done;
    int ready; /* every file is there (or failed) and the server knows */
} ngm_download_info;

typedef struct ngm_client ngm_client;

/* Fingerprint of the connected server's key ("" before WELCOME), see
   ngm_key_fingerprint. out needs 40 bytes. */
void ngm_client_server_fingerprint(const ngm_client *c, char *out, size_t cap);
/* After a "key changed" warning: trust the new key of host:port from now on
   (only when the server owner confirms they changed it). */
int ngm_client_trust_new_key(const ngm_client_config *cfg, const char *host, uint16_t port);
/* The configuration the client was created with. */
void ngm_client_config_of(const ngm_client *c, ngm_client_config *out);
/* 1 if the last join stopped because the server's key changed. */
int ngm_client_key_changed(const ngm_client *c);

ngm_client *ngm_client_create(const ngm_client_config *cfg, const ngm_game_api *game);
void ngm_client_destroy(ngm_client *c);

/* Starts joining host:port (host = IP or domain). Resolves DNS (blocking).
 * Progress happens in ngm_client_update. */
int ngm_client_connect(ngm_client *c, const char *host, uint16_t port, uint64_t now_ms);

/* Call often (every 5–20 ms) with a monotonic millisecond clock. */
void ngm_client_update(ngm_client *c, uint64_t now_ms);

/* Only sends a ping when one is due, so the server does not time us out.
   Safe to call from inside a game callback that blocks for seconds
   (ngm_client_update is not); receiving waits for the next update. */
void ngm_client_keepalive(ngm_client *c, uint64_t now_ms);

/* Leaves the server and despawns all remote players. */
void ngm_client_disconnect(ngm_client *c);

/* Sends a chat line (or "/command args") – reliable. */
int ngm_client_send_chat(ngm_client *c, const char *text);
/* Triggers a server event (a script's RegisterNetEvent) – reliable.
   args: built with ngm_args_begin/... (ngm_value.h), may be NULL/0. */
int ngm_client_send_event(ngm_client *c, const char *name, const uint8_t *args, size_t args_len);

/* Accounts: when ngm_client_auth_state() is NGM_AUTH_NEEDED, log in (create = 0)
   or create the account (create = 1, password at least 6 characters).
   remember = 1 logs in by itself next time. The password never leaves the
   client (docs/PROTOCOL.md). Returns NGM_OK or < 0. */
int ngm_client_login(ngm_client *c, const char *account, const char *password, int create, int remember);
ngm_auth_state ngm_client_auth_state(const ngm_client *c);
/* 1 if the connected server wants the central login (NGM_AUTH_NEEDED then
   means: log in at the central server, see ngm_central.h). */
int ngm_client_auth_central(const ngm_client *c);
/* Central login: the ticket from the central server and the secret it is
   bound to (ngm_central_ticket, or handed over from another process). Kept
   for every later join; sent by itself when a server asks for it. NULL/0
   forgets it. Returns NGM_OK or < 0. */
int ngm_client_set_ticket(ngm_client *c, const uint8_t *ticket, size_t len, const uint8_t holder_secret[32]);
/* Character names on modded servers: NGM_AUTH_NEEDED = the server asks the
   player to choose a first and last name (message says why), then
   ngm_client_send_character; NGM_AUTH_OK = accepted (message = the name). */
ngm_auth_state ngm_client_character_state(const ngm_client *c);
const char *ngm_client_character_message(const ngm_client *c);
int ngm_client_send_character(ngm_client *c, const char *first, const char *last);
/* The server's last answer (NGM_AUTH_STATUS_*, -1 = none) and its text. */
int ngm_client_auth_status(const ngm_client *c);
const char *ngm_client_auth_message(const ngm_client *c);
uint32_t ngm_client_account_id(const ngm_client *c);
const char *ngm_client_account_name(const ngm_client *c);
/* Forgets the remembered login for the current server (e.g. "log out"). */
void ngm_client_forget_login(ngm_client *c);

ngm_conn_state ngm_client_state(const ngm_client *c);
/* Human-readable reason for the last disconnect/failure ("" if none). */
const char *ngm_client_last_error(const ngm_client *c);
const char *ngm_client_server_name(const ngm_client *c);
const char *ngm_client_server_description(const ngm_client *c);
uint16_t ngm_client_player_id(const ngm_client *c);
/* Round-trip time in ms, -1 if unknown. */
int ngm_client_ping_ms(const ngm_client *c);
/* Number of known remote players; ngm_client_remote(c, i, &out) for i < count. */
int ngm_client_remote_count(const ngm_client *c);
int ngm_client_remote(const ngm_client *c, int index, ngm_remote_info *out);
void ngm_client_downloads(const ngm_client *c, ngm_download_info *out);
/* Local path of a downloaded resource file ("resource", "data/x.json"). */
int ngm_client_file_path(const ngm_client *c, const char *resource, const char *path, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
