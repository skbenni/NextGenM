#include "ngm_client.h"
#include "ngm_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HELLO_INTERVAL_MS 500
#define HELLO_MAX_TRIES 10
#define PING_INTERVAL_MS 1000
#define SERVER_TIMEOUT_MS 10000
#define REMOTE_TIMEOUT_MS 5000

typedef struct remote {
    int used;
    uint16_t id;
    uint8_t platform;
    char name[NGM_MAX_NAME_LEN + 1];
    int has_name, has_state, spawned;
    ngm_player_state state;
    uint64_t last_seen_ms;
} remote;

struct ngm_client {
    ngm_client_config cfg;
    ngm_game_api game;
    ngm_conn_state state;
    ngm_sock sock;
    ngm_addr server;
    char error[160];
    char server_name[NGM_MAX_STR + 1];

    uint32_t nonce, token, seq, ping_id;
    uint16_t player_id;
    int hello_tries;
    uint64_t last_hello_ms, last_state_ms, last_ping_ms, last_ping_sent_ms, last_rx_ms;
    int ping_ms;
    uint32_t rng;

    remote remotes[NGM_MAX_REMOTE_PLAYERS];
};

static uint32_t next_rand(ngm_client *c) {
    /* xorshift32 – only used for nonces, not for security. */
    uint32_t x = c->rng ? c->rng : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return c->rng = x;
}

static void notify(ngm_client *c, const char *msg) {
    if (c->game.notify) c->game.notify(c->game.user, msg);
}

static void set_error(ngm_client *c, const char *msg) {
    snprintf(c->error, sizeof(c->error), "%s", msg);
}

static void send_raw(ngm_client *c, const uint8_t *buf, int len) {
    if (len > 0) ngm_net_send(c->sock, &c->server, buf, (size_t)len);
}

static void despawn_all(ngm_client *c) {
    int i;
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++) {
        remote *r = &c->remotes[i];
        if (r->used && r->spawned && c->game.remote_despawn) c->game.remote_despawn(c->game.user, r->id);
        memset(r, 0, sizeof(*r));
    }
}

static void close_session(ngm_client *c, const char *reason) {
    despawn_all(c);
    ngm_net_close(c->sock);
    c->sock = NGM_SOCK_INVALID;
    c->state = NGM_CONN_DISCONNECTED;
    c->ping_ms = -1;
    if (reason) {
        set_error(c, reason);
        notify(c, reason);
    }
}

ngm_client *ngm_client_create(const ngm_client_config *cfg, const ngm_game_api *game) {
    ngm_client *c;
    if (!cfg || !game || !ngm_name_is_valid(cfg->name)) return NULL;
    c = (ngm_client *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->cfg = *cfg;
    if (!c->cfg.send_rate_hz) c->cfg.send_rate_hz = 20;
    if (c->cfg.send_rate_hz > 60) c->cfg.send_rate_hz = 60;
    c->game = *game;
    c->sock = NGM_SOCK_INVALID;
    c->ping_ms = -1;
    c->rng = (uint32_t)(uintptr_t)c ^ 0xA5A5F00Du;
    return c;
}

void ngm_client_destroy(ngm_client *c) {
    if (!c) return;
    ngm_client_disconnect(c);
    free(c);
}

int ngm_client_connect(ngm_client *c, const char *host, uint16_t port, uint64_t now_ms) {
    int rc;
    if (!c || !host) return NGM_ERR_ARG;
    if (c->state != NGM_CONN_DISCONNECTED) ngm_client_disconnect(c);
    c->error[0] = 0;
    c->server_name[0] = 0;
    rc = ngm_net_resolve(host, port ? port : NGM_DEFAULT_PORT, &c->server);
    if (rc != NGM_OK) {
        set_error(c, "Serveradresse nicht gefunden");
        return rc;
    }
    rc = ngm_net_open(&c->server, &c->sock);
    if (rc != NGM_OK) {
        set_error(c, "Netzwerk nicht verfügbar");
        return rc;
    }
    c->rng ^= (uint32_t)now_ms * 2654435761u;
    c->nonce = next_rand(c);
    c->token = 0;
    c->seq = 0;
    c->hello_tries = 0;
    c->last_hello_ms = 0;
    c->last_rx_ms = now_ms;
    c->state = NGM_CONN_CONNECTING;
    return NGM_OK;
}

void ngm_client_disconnect(ngm_client *c) {
    uint8_t buf[16];
    int n, i;
    if (!c || c->state == NGM_CONN_DISCONNECTED) return;
    if (c->state == NGM_CONN_CONNECTED) {
        n = ngm_encode_bye(buf, sizeof(buf), c->token);
        for (i = 0; i < 2; i++) send_raw(c, buf, n); /* UDP: send twice */
    }
    close_session(c, NULL);
}

/* ------------------------------------------------------------ remotes */

static remote *find_remote(ngm_client *c, uint16_t id, int create, uint64_t now_ms) {
    int i, free_slot = -1;
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++) {
        if (c->remotes[i].used && c->remotes[i].id == id) return &c->remotes[i];
        if (!c->remotes[i].used && free_slot < 0) free_slot = i;
    }
    if (!create || free_slot < 0) return NULL;
    memset(&c->remotes[free_slot], 0, sizeof(remote));
    c->remotes[free_slot].used = 1;
    c->remotes[free_slot].id = id;
    c->remotes[free_slot].last_seen_ms = now_ms;
    return &c->remotes[free_slot];
}

static void sync_remote(ngm_client *c, remote *r) {
    if (!r->has_state || !r->has_name) return;
    if (!r->spawned) {
        if (c->game.remote_spawn && c->game.remote_spawn(c->game.user, r->id, r->name, r->platform, &r->state) == 0) {
            char msg[80];
            r->spawned = 1;
            snprintf(msg, sizeof(msg), "%s ist beigetreten", r->name);
            notify(c, msg);
        }
    } else if (c->game.remote_update) {
        c->game.remote_update(c->game.user, r->id, &r->state);
    }
}

static void drop_remote(ngm_client *c, remote *r, const char *why) {
    if (r->spawned) {
        char msg[80];
        if (c->game.remote_despawn) c->game.remote_despawn(c->game.user, r->id);
        snprintf(msg, sizeof(msg), "%s %s", r->name, why);
        notify(c, msg);
    }
    memset(r, 0, sizeof(*r));
}

/* ------------------------------------------------------------ packets */

static const char *reject_text(uint8_t reason) {
    switch (reason) {
    case NGM_REJECT_SERVER_FULL: return "Server ist voll";
    case NGM_REJECT_PROTOCOL_MISMATCH: return "Protokollversion passt nicht – Mod aktualisieren";
    case NGM_REJECT_GAME_VERSION_MISMATCH: return "Deine Spielversion passt nicht zum Server";
    case NGM_REJECT_PLATFORM_NOT_ALLOWED: return "Deine Plattform ist auf diesem Server nicht erlaubt";
    case NGM_REJECT_INVALID_NAME: return "Ungültiger Spielername";
    default: return "Server hat die Verbindung abgelehnt";
    }
}

static void handle_packet(ngm_client *c, const ngm_packet *p, uint64_t now_ms) {
    int i;
    char msg[NGM_MAX_STR + 64];
    switch (p->type) {
    case NGM_PKT_WELCOME:
        if (c->state == NGM_CONN_CONNECTING && p->u.welcome.client_nonce == c->nonce) {
            c->state = NGM_CONN_CONNECTED;
            c->player_id = p->u.welcome.player_id;
            c->token = p->u.welcome.session_token;
            snprintf(c->server_name, sizeof(c->server_name), "%s", p->u.welcome.server_name);
            c->last_state_ms = c->last_ping_ms = 0;
            snprintf(msg, sizeof(msg), "Verbunden mit %s", c->server_name);
            notify(c, msg);
        }
        break;
    case NGM_PKT_REJECT:
        if (c->state == NGM_CONN_CONNECTING && p->u.reject.client_nonce == c->nonce) {
            snprintf(msg, sizeof(msg), "%s", reject_text(p->u.reject.reason));
            close_session(c, msg);
        }
        break;
    case NGM_PKT_SNAPSHOT:
        if (c->state != NGM_CONN_CONNECTED) break;
        for (i = 0; i < p->u.snapshot.count; i++) {
            const ngm_snapshot_entry *e = &p->u.snapshot.entries[i];
            remote *r;
            if (e->player_id == c->player_id || !ngm_state_is_valid(&e->state)) continue;
            r = find_remote(c, e->player_id, 1, now_ms);
            if (!r) continue;
            r->state = e->state;
            r->has_state = 1;
            r->last_seen_ms = now_ms;
            sync_remote(c, r);
        }
        break;
    case NGM_PKT_ROSTER:
        if (c->state != NGM_CONN_CONNECTED) break;
        for (i = 0; i < p->u.roster.count; i++) {
            const ngm_roster_entry *e = &p->u.roster.entries[i];
            remote *r;
            if (e->player_id == c->player_id) continue;
            r = find_remote(c, e->player_id, 1, now_ms);
            if (!r) continue;
            snprintf(r->name, sizeof(r->name), "%s", e->name);
            r->platform = e->platform;
            r->has_name = 1;
            sync_remote(c, r);
        }
        break;
    case NGM_PKT_PLAYER_LEFT: {
        remote *r = find_remote(c, p->u.player_left.player_id, 0, now_ms);
        if (r) drop_remote(c, r, p->u.player_left.reason == NGM_LEAVE_TIMEOUT ? "hat die Verbindung verloren" : "hat den Server verlassen");
        break;
    }
    case NGM_PKT_PONG:
        if (p->u.pong.ping_id == c->ping_id && c->last_ping_sent_ms)
            c->ping_ms = (int)(now_ms - c->last_ping_sent_ms);
        break;
    case NGM_PKT_KICK:
        snprintf(msg, sizeof(msg), "Vom Server getrennt: %s", p->u.kick.message);
        close_session(c, msg);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------ update */

void ngm_client_update(ngm_client *c, uint64_t now_ms) {
    uint8_t buf[NGM_MAX_PACKET + 1];
    ngm_addr from;
    ngm_packet *pkt;
    int n, i;
    if (!c || c->state == NGM_CONN_DISCONNECTED) return;

    pkt = (ngm_packet *)malloc(sizeof(ngm_packet)); /* ~1.6 KB, keep it off small payload stacks */
    if (!pkt) return;
    /* Receive everything that is waiting. */
    while (c->state != NGM_CONN_DISCONNECTED && (n = ngm_net_recv(c->sock, buf, sizeof(buf), &from)) > 0) {
        uint8_t peer_version = 0;
        int rc;
        if (!ngm_addr_equal(&from, &c->server) || n > NGM_MAX_PACKET) continue;
        rc = ngm_decode(buf, (size_t)n, pkt, &peer_version);
        if (rc == NGM_ERR_VERSION && c->state == NGM_CONN_CONNECTING) {
            char msg[96];
            snprintf(msg, sizeof(msg), "Protokollversion passt nicht (Server v%u, Mod v%u)", peer_version, NGM_PROTOCOL_VERSION);
            close_session(c, msg);
            break;
        }
        if (rc != NGM_OK) continue;
        c->last_rx_ms = now_ms;
        handle_packet(c, pkt, now_ms);
    }
    free(pkt);
    if (c->state == NGM_CONN_DISCONNECTED) return;

    if (c->state == NGM_CONN_CONNECTING) {
        if (c->last_hello_ms == 0 || now_ms - c->last_hello_ms >= HELLO_INTERVAL_MS) {
            if (c->hello_tries >= HELLO_MAX_TRIES) {
                close_session(c, "Server antwortet nicht");
                return;
            }
            n = ngm_encode_hello(buf, sizeof(buf), c->cfg.platform, c->cfg.game_version, c->nonce, c->cfg.name);
            send_raw(c, buf, n);
            c->hello_tries++;
            c->last_hello_ms = now_ms;
        }
        return;
    }

    /* Connected */
    if (now_ms - c->last_rx_ms >= SERVER_TIMEOUT_MS) {
        close_session(c, "Verbindung zum Server verloren");
        return;
    }
    if (now_ms - c->last_state_ms >= 1000u / c->cfg.send_rate_hz) {
        ngm_player_state s;
        memset(&s, 0, sizeof(s));
        if (c->game.get_local_state && c->game.get_local_state(c->game.user, &s) && ngm_state_is_valid(&s)) {
            n = ngm_encode_state(buf, sizeof(buf), c->token, ++c->seq, &s);
            send_raw(c, buf, n);
        }
        c->last_state_ms = now_ms;
    }
    if (now_ms - c->last_ping_ms >= PING_INTERVAL_MS) {
        n = ngm_encode_ping(buf, sizeof(buf), c->token, ++c->ping_id);
        send_raw(c, buf, n);
        c->last_ping_ms = c->last_ping_sent_ms = now_ms;
    }
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++) {
        remote *r = &c->remotes[i];
        if (r->used && now_ms - r->last_seen_ms >= REMOTE_TIMEOUT_MS) drop_remote(c, r, "ist nicht mehr sichtbar");
    }
}

/* ------------------------------------------------------------ getters */

ngm_conn_state ngm_client_state(const ngm_client *c) { return c ? c->state : NGM_CONN_DISCONNECTED; }
const char *ngm_client_last_error(const ngm_client *c) { return c ? c->error : ""; }
const char *ngm_client_server_name(const ngm_client *c) { return c ? c->server_name : ""; }
uint16_t ngm_client_player_id(const ngm_client *c) { return c ? c->player_id : 0; }
int ngm_client_ping_ms(const ngm_client *c) { return c ? c->ping_ms : -1; }

int ngm_client_remote_count(const ngm_client *c) {
    int i, n = 0;
    if (!c) return 0;
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++) n += c->remotes[i].used && c->remotes[i].has_name;
    return n;
}

int ngm_client_remote(const ngm_client *c, int index, ngm_remote_info *out) {
    int i, n = 0;
    if (!c || !out || index < 0) return NGM_ERR_ARG;
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++) {
        const remote *r = &c->remotes[i];
        if (!r->used || !r->has_name) continue;
        if (n++ == index) {
            out->id = r->id;
            out->platform = r->platform;
            snprintf(out->name, sizeof(out->name), "%s", r->name);
            out->spawned = r->spawned;
            out->state = r->state;
            return NGM_OK;
        }
    }
    return NGM_ERR_ARG;
}
