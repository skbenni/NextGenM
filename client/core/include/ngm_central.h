/* Client of the central account server (protocol 6, docs/CENTRAL.md):
 * one NextGenM account for every server. Logs in or creates the account,
 * keeps the login ticket (saved in ngm_client_config.central_file) and
 * fetches the official server list. Talks the normal encrypted protocol
 * (HELLO/WELCOME, SEALED) over UDP; nothing blocks except DNS and the
 * password key derivation. Implemented in ngm_client.c.
 * Not thread-safe: use it from one thread. */
#ifndef NGM_CENTRAL_H
#define NGM_CENTRAL_H

#include "ngm_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The official central server. Set both when it runs (see docs/CENTRAL.md):
   the address and its server key (64 hex digits, "ngm-central --print-keys").
   With a key the client refuses any other server at that address. ".invalid"
   never resolves, so until then central login is simply unavailable. */
#define NGM_CENTRAL_ADDRESS "central.invalid"
#define NGM_CENTRAL_KEY ""
#define NGM_CENTRAL_MAX_LIST 64

typedef enum ngm_central_state {
    NGM_CENTRAL_IDLE = 0, /* nothing to do */
    NGM_CENTRAL_BUSY,     /* talking to the central server */
    NGM_CENTRAL_FAILED    /* the last attempt failed: ngm_central_message says why */
} ngm_central_state;

typedef struct ngm_central ngm_central;

/* Uses cfg->central_address, central_file, known_servers_file, platform, name. */
ngm_central *ngm_central_create(const ngm_client_config *cfg);
void ngm_central_destroy(ngm_central *z);
/* 0 if central accounts are off (central_address "off"). */
int ngm_central_enabled(const ngm_central *z);

/* Background work, e.g. when the menu opens: fetch the official server list
   and, with a saved login, a fresh ticket. */
int ngm_central_refresh(ngm_central *z, uint64_t now_ms);
/* Log in (create = 0) or create the account (create = 1, password at least
   6 characters). The password never leaves the client. Progress in
   ngm_central_update; the answer in ngm_central_status/_message. */
int ngm_central_login(ngm_central *z, const char *account, const char *password, int create, uint64_t now_ms);
/* Forgets the saved login and the ticket. */
void ngm_central_logout(ngm_central *z);
void ngm_central_update(ngm_central *z, uint64_t now_ms);

ngm_central_state ngm_central_state_get(const ngm_central *z);
/* Answer to the last ngm_central_login: NGM_AUTH_STATUS_*, -1 = none yet. */
int ngm_central_status(const ngm_central *z);
const char *ngm_central_message(const ngm_central *z);

/* Logged in: a ticket is there (it may have expired; servers then answer
   NGM_AUTH_STATUS_TICKET_INVALID). */
int ngm_central_logged_in(const ngm_central *z);
const char *ngm_central_account(const ngm_central *z);
uint32_t ngm_central_account_id(const ngm_central *z);
/* The ticket and the secret it is bound to: what ngm_client_set_ticket
   needs. Valid 24 h from when it was issued (refreshed by every login and
   ngm_central_refresh). Returns its length, 0 = none. */
size_t ngm_central_ticket(const ngm_central *z, const uint8_t **ticket, uint8_t holder_secret[32]);
/* Changes whenever a new ticket arrives (or it is forgotten). */
uint32_t ngm_central_ticket_generation(const ngm_central *z);

/* The official server list (after a refresh). */
int ngm_central_list_count(const ngm_central *z);
const ngm_listed_server *ngm_central_list(const ngm_central *z, int index);
/* Changes whenever a new list arrived. */
uint32_t ngm_central_list_generation(const ngm_central *z);

#ifdef __cplusplus
}
#endif
#endif
