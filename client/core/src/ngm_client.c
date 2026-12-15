#include "ngm_crypto.h"
#include "ngm_client.h"
#include "ngm_central.h"
#include "ngm_net.h"
#include "ngm_script.h"
#include "ngm_serverlist.h"
#include "ngm_sha256.h"
#include "ngm_value.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <direct.h>
#  define ngm_mkdir(p) _mkdir(p)
#else
#  include <sys/stat.h>
#  define ngm_mkdir(p) mkdir((p), 0755)
#endif

#define HELLO_INTERVAL_MS 500
#define HELLO_MAX_TRIES 10
#define PING_INTERVAL_MS 1000
#define SERVER_TIMEOUT_MS 10000
#define REMOTE_TIMEOUT_MS 5000

/* reliable messages */
#define REL_OUT_SLOTS 128  /* queued at most */
#define REL_WINDOW 64      /* in flight at most (the server buffers as many) */
#define REL_GIVE_UP_MS 20000
/* downloads */
#define DL_WINDOW 256           /* chunks in flight at most (from the first missing one) */
#define DL_STALL_MS 15000       /* no progress at all: the file failed */
#define DL_NOTICE_MS 3000

typedef struct remote {
    int used;
    uint16_t id;
    uint8_t platform;
    uint64_t model;
    char name[NGM_MAX_NAME_LEN + 1];
    int has_name, has_state, spawned, announced;
    uint64_t spawned_model;
    ngm_player_state state;
    uint32_t last_tick;
    int has_tick;
    uint64_t last_seen_ms;
} remote;

typedef struct rel_out {
    uint16_t seq, len;
    int acked, sends;
    uint64_t first_ms, last_ms;
    uint8_t msg[NGM_MAX_MESSAGE_LEN];
} rel_out;

typedef struct rel_in {
    int have;
    uint16_t seq, len;
    uint8_t msg[NGM_MAX_MESSAGE_LEN];
} rel_in;

enum { DL_PENDING = 0, DL_DONE = 1, DL_FAILED = 2 };

typedef struct dl_file {
    uint32_t id, size;
    uint8_t sha[NGM_SHA256_LEN];
    uint8_t kind; /* NGM_FILE_KIND_* */
    char resource[65];
    char path[NGM_MAX_STR + 1];
    int state;
} dl_file;

struct ngm_client {
    ngm_client_config cfg;
    ngm_game_api game;
    ngm_conn_state state;
    ngm_sock sock;
    ngm_addr server;
    char error[160];
    char server_name[NGM_MAX_STR + 1];
    char server_description[NGM_MAX_STR + 1];

    uint32_t nonce, token, seq, ping_id;
    uint16_t player_id;
    int hello_tries;
    uint64_t last_hello_ms, last_state_ms, last_ping_ms, last_ping_sent_ms, last_rx_ms;
    int ping_ms;
    float srtt_ms;

    /* reliable channel */
    rel_out out[REL_OUT_SLOTS];
    int out_count;
    uint16_t out_next_seq;
    rel_in in[REL_WINDOW];
    uint16_t in_next;

    /* resource downloads */
    dl_file *files;
    int nfiles, manifest_done, manifest_open, ready_sent, failed_notice;
    uint64_t total_bytes, refused_bytes; /* refused: over NGM_MAX_DOWNLOAD_BYTES */
    int cur;            /* file being downloaded, -1 = none */
    FILE *fp;
    uint8_t *have;      /* per chunk: 0 = not asked for, 1 = asked for, 2 = here */
    uint32_t *sent;     /* per chunk: when it was asked for (ms, wrapping) */
    uint32_t nchunks, base, got_chunks;
    float dl_rtt_ms;    /* measured time from asking for a chunk to getting it */
    uint64_t last_progress_ms, started_ms, last_notice_ms, bytes_done;

    ngm_script *scripts; /* client scripts of the resources, NULL = none running */

    /* accounts */
    char host[NGM_MAX_STR + 1];
    uint16_t port;
    ngm_auth_state auth;
    uint8_t auth_salt[NGM_AUTH_SALT_LEN], auth_nonce[32];
    uint8_t pending_key[32];
    char pending_account[NGM_MAX_STR + 1];
    int pending_remember, pending_auto, auth_status;
    char auth_message[NGM_MAX_STR + 1];
    uint32_t account_id;
    char account_name[NGM_MAX_STR + 1];
    /* central login (protocol 6) */
    int auth_central;                    /* the server asked for the ticket */
    uint8_t ticket[NGM_MAX_TICKET_LEN], holder_secret[32];
    uint16_t ticket_len;
    /* character name (modded servers) */
    ngm_auth_state character;
    char character_message[NGM_MAX_STR + 1];

    /* encryption (protocol 5) */
    uint8_t my_secret[32], my_share[32]; /* one-time key of this connection */
    uint8_t key_c2s[32], key_s2c[32], server_key[32];
    int secure;                          /* keys set: everything goes sealed */
    int key_changed;                     /* last join stopped: the server's key changed */
    uint64_t send_counter, rx_top, rx_seen;
    int rx_any;

    remote remotes[NGM_MAX_REMOTE_PLAYERS];
};

/* Copies at most cap-1 bytes (truncating). */
static void copy_str(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void notify(ngm_client *c, const char *msg) {
    if (c->game.notify) c->game.notify(c->game.user, msg);
}

static void set_error(ngm_client *c, const char *msg) {
    snprintf(c->error, sizeof(c->error), "%s", msg);
}

/* ------------------------------------------------------------ encryption
 * Protocol 5 (docs/PROTOCOL.md, "Encryption"): after WELCOME every packet
 * travels inside a SEALED packet, ChaCha20-Poly1305 with per-session keys. */

static void send_raw(ngm_client *c, const uint8_t *buf, int len) {
    uint8_t sealed[NGM_MAX_DATAGRAM];
    if (len <= 0) return;
    if (!c->secure) {
        ngm_net_send(c->sock, &c->server, buf, (size_t)len);
        return;
    }
    if (len > NGM_MAX_PACKET) return;
    ngm_session_seal(sealed, c->key_c2s, 0, c->token, c->send_counter++, buf, (size_t)len);
    ngm_net_send(c->sock, &c->server, sealed, (size_t)len + NGM_SEALED_OVERHEAD);
}

/* Replay window: the last 64 counters, each accepted once. Returns 1 if new. */
static int replay_accept(uint64_t *top, uint64_t *seen, int *any, uint64_t counter) {
    uint64_t back;
    if (!*any) {
        *any = 1;
        *top = counter;
        *seen = 1;
    } else if (counter > *top) {
        back = counter - *top;
        *seen = back >= 64 ? 1 : (*seen << back) | 1;
        *top = counter;
    } else {
        back = *top - counter;
        if (back >= 64 || (*seen >> back) & 1u) return 0;
        *seen |= (uint64_t)1 << back;
    }
    return 1;
}

/* Opens a SEALED packet from the server into out. Returns the inner length,
   or -1 (not ours, changed on the way, or a replay). */
static int open_sealed(ngm_client *c, const uint8_t *buf, int n, uint8_t *out) {
    uint64_t counter = 0;
    int len;
    if (n < NGM_SEALED_OVERHEAD || buf[3] != NGM_PKT_SEALED) return -1;
    if (buf[4] != (uint8_t)c->token || buf[5] != (uint8_t)(c->token >> 8) || buf[6] != (uint8_t)(c->token >> 16) ||
        buf[7] != (uint8_t)(c->token >> 24))
        return -1;
    len = ngm_session_open(out, c->key_s2c, 1, buf, (size_t)n, &counter);
    if (len < 0) return -1;
    return replay_accept(&c->rx_top, &c->rx_seen, &c->rx_any, counter) ? len : -1;
}

/* Session keys from WELCOME. Returns 0, or -1 if they do not confirm. */
static int derive_keys(ngm_client *c, const uint8_t share[32], const uint8_t server_key[32], uint32_t token,
                       const uint8_t confirm[NGM_CONFIRM_LEN]) {
    if (ngm_session_keys(c->my_secret, share, server_key, token, confirm, c->key_c2s, c->key_s2c) != 0) return -1;
    memcpy(c->server_key, server_key, 32);
    return 0;
}

static void wipe_keys(ngm_client *c) {
    memset(c->my_secret, 0, sizeof(c->my_secret));
    memset(c->key_c2s, 0, sizeof(c->key_c2s));
    memset(c->key_s2c, 0, sizeof(c->key_s2c));
    c->secure = 0;
    c->send_counter = c->rx_top = c->rx_seen = 0;
    c->rx_any = 0;
}

/* Known server keys: "<host>:<port> <key hex>" per line.
   Returns 1 = known and the same, 0 = new (now stored), -1 = changed. */
static int pin_check(const ngm_client_config *cfg, const char *host, uint16_t port, const uint8_t key[32], int replace) {
    char where[300], line[400], w[300], hexkey[80], tmp[220];
    uint8_t known[32];
    int result = 0, i;
    FILE *f, *out;
    if (!cfg->known_servers_file[0]) return 1;
    snprintf(where, sizeof(where), "%s:%u", host, (unsigned)port);
    if (!replace && (f = fopen(cfg->known_servers_file, "r")) != NULL) {
        while (fgets(line, sizeof(line), f)) {
            if (sscanf(line, "%299s %79s", w, hexkey) != 2 || strcmp(w, where) || strlen(hexkey) != 64) continue;
            for (i = 0; i < 32; i++) {
                unsigned v;
                if (sscanf(hexkey + 2 * i, "%2x", &v) != 1) break;
                known[i] = (uint8_t)v;
            }
            if (i == 32) result = memcmp(known, key, 32) ? -1 : 1;
        }
        fclose(f);
        if (result) return result;
    }
    /* add (or replace) the entry */
    snprintf(tmp, sizeof(tmp), "%s.tmp", cfg->known_servers_file);
    if (!(out = fopen(tmp, "w"))) return 0;
    if ((f = fopen(cfg->known_servers_file, "r")) != NULL) {
        while (fgets(line, sizeof(line), f))
            if (sscanf(line, "%299s", w) == 1 && strcmp(w, where)) fputs(line, out);
        fclose(f);
    }
    fputs(where, out);
    fputc(' ', out);
    for (i = 0; i < 32; i++) fprintf(out, "%02x", key[i]);
    fputc('\n', out);
    fclose(out);
    remove(cfg->known_servers_file);
    rename(tmp, cfg->known_servers_file);
    return 0;
}

static void despawn_all(ngm_client *c) {
    int i;
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++) {
        remote *r = &c->remotes[i];
        if (r->used && r->spawned && c->game.remote_despawn) c->game.remote_despawn(c->game.user, r->id);
        memset(r, 0, sizeof(*r));
    }
}

static void dl_reset(ngm_client *c) {
    ngm_script_destroy(c->scripts); /* a new file list: the scripts start again when it is there */
    c->scripts = NULL;
    if (c->fp) fclose(c->fp);
    c->fp = NULL;
    free(c->have);
    free(c->sent);
    c->have = NULL;
    c->sent = NULL;
    free(c->files);
    c->files = NULL;
    c->nfiles = c->manifest_done = c->manifest_open = c->ready_sent = c->failed_notice = 0;
    c->total_bytes = c->bytes_done = c->refused_bytes = 0;
    c->cur = -1;
}

static void close_session(ngm_client *c, const char *reason) {
    despawn_all(c);
    dl_reset(c);
    ngm_net_close(c->sock);
    c->sock = NGM_SOCK_INVALID;
    c->state = NGM_CONN_DISCONNECTED;
    wipe_keys(c);
    c->ping_ms = -1;
    c->auth = NGM_AUTH_NONE;
    c->auth_central = 0;
    c->character = NGM_AUTH_NONE;
    memset(c->pending_key, 0, sizeof(c->pending_key));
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
    c->cfg.cache_dir[sizeof(c->cfg.cache_dir) - 1] = 0;
    if (!c->cfg.send_rate_hz) c->cfg.send_rate_hz = 30;
    if (c->cfg.send_rate_hz > 60) c->cfg.send_rate_hz = 60;
    c->game = *game;
    c->sock = NGM_SOCK_INVALID;
    c->ping_ms = -1;
    c->cur = -1;
    return c;
}

void ngm_client_destroy(ngm_client *c) {
    if (!c) return;
    ngm_client_disconnect(c);
    dl_reset(c);
    free(c);
}

int ngm_client_connect(ngm_client *c, const char *host, uint16_t port, uint64_t now_ms) {
    int rc;
    if (!c || !host) return NGM_ERR_ARG;
    if (c->state != NGM_CONN_DISCONNECTED) ngm_client_disconnect(c);
    c->error[0] = 0;
    c->server_name[0] = 0;
    c->server_description[0] = 0;
    rc = ngm_net_resolve(host, port ? port : NGM_DEFAULT_PORT, &c->server);
    if (rc != NGM_OK) {
        set_error(c, "Server address not found");
        return rc;
    }
    rc = ngm_net_open(&c->server, &c->sock);
    if (rc != NGM_OK) {
        set_error(c, "Network not available");
        return rc;
    }
    wipe_keys(c);
    c->key_changed = 0;
    if (ngm_random(c->my_secret, sizeof(c->my_secret)) != 0 || ngm_random(&c->nonce, sizeof(c->nonce)) != 0) {
        ngm_net_close(c->sock);
        c->sock = NGM_SOCK_INVALID;
        set_error(c, "No secure random numbers available");
        return NGM_ERR_IO;
    }
    ngm_x25519_base(c->my_share, c->my_secret);
    memset(c->server_key, 0, sizeof(c->server_key));
    c->token = 0;
    c->seq = 0;
    c->hello_tries = 0;
    c->last_hello_ms = 0;
    c->last_rx_ms = now_ms;
    c->out_count = 0;
    c->out_next_seq = 0;
    c->in_next = 0;
    memset(c->in, 0, sizeof(c->in));
    c->srtt_ms = 150.0f;
    dl_reset(c);
    snprintf(c->host, sizeof(c->host), "%s", host);
    c->port = port ? port : NGM_DEFAULT_PORT;
    c->auth = NGM_AUTH_NONE;
    c->auth_status = -1;
    c->auth_message[0] = 0;
    c->account_id = 0;
    c->account_name[0] = 0;
    c->auth_central = 0;
    c->character = NGM_AUTH_NONE;
    c->character_message[0] = 0;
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

/* ------------------------------------------------------------ reliable */

static int rel_send(ngm_client *c, const uint8_t *msg, int len) {
    rel_out *o;
    if (len <= 0) return len < 0 ? len : NGM_ERR_ARG;
    if (c->state != NGM_CONN_CONNECTED) return NGM_ERR_STATE;
    if (c->out_count >= REL_OUT_SLOTS) return NGM_ERR_FULL;
    o = &c->out[c->out_count++];
    memset(o, 0, sizeof(*o) - sizeof(o->msg));
    o->seq = c->out_next_seq++;
    o->len = (uint16_t)len;
    memcpy(o->msg, msg, (size_t)len);
    return NGM_OK;
}

static uint64_t rel_rto(ngm_client *c, int sends) {
    float base = c->srtt_ms * 2.0f + 20.0f, v;
    int i;
    if (base < 60.0f) base = 60.0f;
    v = base;
    for (i = 1; i < sends && i < 6; i++) v *= 2.0f;
    return (uint64_t)(v > 2000.0f ? 2000.0f : v);
}

/* Sends new and due messages; at most REL_WINDOW in flight. */
static void rel_poll(ngm_client *c, uint64_t now_ms) {
    uint8_t buf[NGM_MAX_PACKET];
    int i, n;
    for (i = 0; i < c->out_count && i < REL_WINDOW; i++) {
        rel_out *o = &c->out[i];
        if (o->acked) continue;
        if (o->sends && now_ms - o->last_ms < rel_rto(c, o->sends)) continue;
        n = ngm_encode_rel(buf, sizeof(buf), c->token, o->seq, o->msg, o->len);
        send_raw(c, buf, n);
        if (!o->sends) o->first_ms = now_ms;
        o->sends++;
        o->last_ms = now_ms;
    }
}

static int seq_before(uint16_t seq, uint16_t next) {
    uint16_t d = (uint16_t)(next - seq);
    return d != 0 && d < 0x8000;
}

static void rel_on_ack(ngm_client *c, uint16_t next, uint32_t mask, uint64_t now_ms) {
    int i, j = 0;
    for (i = 0; i < c->out_count; i++) {
        rel_out *o = &c->out[i];
        uint16_t ahead = (uint16_t)(o->seq - next - 1);
        if (o->sends && (seq_before(o->seq, next) || (ahead < 32 && (mask & (1u << ahead))))) {
            if (!o->acked && o->sends == 1) {
                float ms = (float)(now_ms - o->first_ms);
                c->srtt_ms = c->srtt_ms * 0.875f + ms * 0.125f;
            }
            o->acked = 1;
        }
    }
    for (i = 0; i < c->out_count; i++) { /* drop acknowledged ones, keep order */
        if (c->out[i].acked) continue;
        if (i != j) memcpy(&c->out[j], &c->out[i], sizeof(rel_out));
        j++;
    }
    c->out_count = j;
}

static void handle_message(ngm_client *c, const ngm_message *m, uint64_t now_ms);

static void rel_receive(ngm_client *c, uint16_t seq, const uint8_t *msg, uint16_t len, uint64_t now_ms) {
    uint8_t buf[32];
    uint32_t mask = 0;
    uint16_t ahead = (uint16_t)(seq - c->in_next);
    int i, n;
    if (!seq_before(seq, c->in_next) && ahead < REL_WINDOW) {
        rel_in *slot = &c->in[seq % REL_WINDOW];
        if (!slot->have) {
            slot->have = 1;
            slot->seq = seq;
            slot->len = len;
            memcpy(slot->msg, msg, len);
        }
    }
    /* Deliver what is due, in order. The ack goes out first: delivering can
       take long (a callback into the game). */
    {
        uint16_t next = c->in_next;
        while (c->in[next % REL_WINDOW].have && c->in[next % REL_WINDOW].seq == next) next++;
        mask = 0;
        for (i = 0; i < 32; i++) {
            uint16_t s = (uint16_t)(next + 1 + i);
            const rel_in *slot = &c->in[s % REL_WINDOW];
            if (slot->have && slot->seq == s) mask |= 1u << i;
        }
        n = ngm_encode_ack(buf, sizeof(buf), c->token, next, mask);
        send_raw(c, buf, n);
    }
    while (c->state == NGM_CONN_CONNECTED) {
        rel_in *slot = &c->in[c->in_next % REL_WINDOW];
        ngm_message *m;
        if (!slot->have || slot->seq != c->in_next) break;
        slot->have = 0;
        c->in_next++;
        m = (ngm_message *)malloc(sizeof(*m));
        if (!m) break;
        if (ngm_decode_message(slot->msg, slot->len, m) == NGM_OK) handle_message(c, m, now_ms);
        free(m);
    }
}

int ngm_client_send_chat(ngm_client *c, const char *text) {
    uint8_t buf[NGM_MAX_MESSAGE_LEN];
    if (!c || !ngm_chat_is_valid(text)) return NGM_ERR_ARG;
    /* a /command a client script registered runs here, not on the server */
    if (text[0] == '/' && c->scripts && ngm_script_command(c->scripts, text + 1) == 1) return NGM_OK;
    return rel_send(c, buf, ngm_encode_msg_chat(buf, sizeof(buf), text));
}

static int env_send_chat(void *u, const char *text) {
    ngm_client *c = (ngm_client *)u;
    uint8_t buf[NGM_MAX_MESSAGE_LEN];
    if (!ngm_chat_is_valid(text)) return NGM_ERR_ARG;
    return rel_send(c, buf, ngm_encode_msg_chat(buf, sizeof(buf), text));
}

int ngm_client_send_event(ngm_client *c, const char *name, const uint8_t *args, size_t args_len) {
    uint8_t buf[NGM_MAX_MESSAGE_LEN];
    if (!c || !name) return NGM_ERR_ARG;
    return rel_send(c, buf, ngm_encode_msg_event(buf, sizeof(buf), name, args, args_len));
}

/* ------------------------------------------------------------ accounts */

static void to_hex(const uint8_t *b, size_t n, char *out) {
    static const char h[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) { out[2 * i] = h[b[i] >> 4]; out[2 * i + 1] = h[b[i] & 15]; }
    out[2 * n] = 0;
}

static int from_hex(const char *s, uint8_t *b, size_t n) {
    size_t i;
    if (strlen(s) != 2 * n) return -1;
    for (i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1;
        b[i] = (uint8_t)v;
    }
    return 0;
}

/* Remembered logins: "<host>:<port> <salt hex> <account> <key hex>" per line. */
static int remember_find(const ngm_client *c, char *account, size_t cap, uint8_t key[32]) {
    char line[512], where[300], salt_hex[64], acc[64], key_hex[80], want_salt[40];
    FILE *f;
    int found = 0;
    if (!c->cfg.accounts_file[0] || !(f = fopen(c->cfg.accounts_file, "r"))) return 0;
    to_hex(c->auth_salt, NGM_AUTH_SALT_LEN, want_salt);
    snprintf(where, sizeof(where), "%s:%u", c->host, (unsigned)c->port);
    while (!found && fgets(line, sizeof(line), f)) {
        char w[300];
        if (sscanf(line, "%299s %63s %63s %79s", w, salt_hex, acc, key_hex) != 4) continue;
        if (strcmp(w, where) || strcmp(salt_hex, want_salt) || from_hex(key_hex, key, 32)) continue;
        snprintf(account, cap, "%s", acc);
        found = 1;
    }
    fclose(f);
    return found;
}

/* Rewrites the file without this server's entry, then adds `account` (if any). */
static void remember_store(const ngm_client *c, const char *account, const uint8_t key[32]) {
    char where[300], tmp[220], line[512], w[300];
    FILE *in, *out;
    if (!c->cfg.accounts_file[0]) return;
    snprintf(where, sizeof(where), "%s:%u", c->host, (unsigned)c->port);
    snprintf(tmp, sizeof(tmp), "%s.tmp", c->cfg.accounts_file);
    out = fopen(tmp, "w");
    if (!out) return;
    in = fopen(c->cfg.accounts_file, "r");
    if (in) {
        while (fgets(line, sizeof(line), in))
            if (sscanf(line, "%299s", w) == 1 && strcmp(w, where)) fputs(line, out);
        fclose(in);
    }
    if (account) {
        char salt_hex[40], key_hex[80];
        to_hex(c->auth_salt, NGM_AUTH_SALT_LEN, salt_hex);
        to_hex(key, 32, key_hex);
        fprintf(out, "%s %s %s %s\n", where, salt_hex, account, key_hex);
    }
    fclose(out);
    remove(c->cfg.accounts_file);
    rename(tmp, c->cfg.accounts_file);
}

static int send_auth(ngm_client *c, uint8_t mode, const char *account, const uint8_t key[32]) {
    uint8_t proof[32], msg[64], buf[NGM_MAX_MESSAGE_LEN];
    if (mode == NGM_AUTH_REGISTER) {
        memcpy(proof, key, 32);
    } else {
        memcpy(msg, c->auth_nonce, 32);
        msg[32] = (uint8_t)c->token; msg[33] = (uint8_t)(c->token >> 8);
        msg[34] = (uint8_t)(c->token >> 16); msg[35] = (uint8_t)(c->token >> 24);
        ngm_hmac_sha256(key, 32, msg, 36, proof);
    }
    memcpy(c->pending_key, key, 32);
    snprintf(c->pending_account, sizeof(c->pending_account), "%s", account);
    c->auth = NGM_AUTH_PENDING;
    return rel_send(c, buf, ngm_encode_msg_auth(buf, sizeof(buf), mode, account, proof));
}

int ngm_client_login(ngm_client *c, const char *account, const char *password, int create, int remember) {
    uint8_t salt[NGM_AUTH_SALT_LEN + 32], key[32];
    size_t n, i;
    if (!c || !password || !ngm_account_name_is_valid(account)) return NGM_ERR_ARG;
    if (c->auth != NGM_AUTH_NEEDED) return NGM_ERR_STATE;
    if (create && strlen(password) < 6) return NGM_ERR_ARG;
    if (!*password) return NGM_ERR_ARG;
    /* key = PBKDF2(password, server salt || lower-case account name) */
    memcpy(salt, c->auth_salt, NGM_AUTH_SALT_LEN);
    n = strlen(account);
    for (i = 0; i < n; i++) salt[NGM_AUTH_SALT_LEN + i] = (uint8_t)((account[i] >= 'A' && account[i] <= 'Z') ? account[i] + 32 : account[i]);
    ngm_pbkdf2_sha256(password, strlen(password), salt, NGM_AUTH_SALT_LEN + n, NGM_AUTH_ITERATIONS, key);
    c->pending_remember = remember;
    c->pending_auto = 0;
    return send_auth(c, create ? NGM_AUTH_REGISTER : NGM_AUTH_LOGIN, account, key);
}

/* AUTH_TICKET: the central ticket and proof = HMAC(X25519(holder secret,
   server key), nonce || token), so it only works for this server and session. */
static int send_ticket(ngm_client *c) {
    uint8_t shared[32], msg[36], proof[32], buf[NGM_MAX_MESSAGE_LEN], zero[32] = {0};
    ngm_x25519(shared, c->holder_secret, c->server_key);
    if (!memcmp(shared, zero, 32)) return NGM_ERR_ARG;
    memcpy(msg, c->auth_nonce, 32);
    msg[32] = (uint8_t)c->token; msg[33] = (uint8_t)(c->token >> 8);
    msg[34] = (uint8_t)(c->token >> 16); msg[35] = (uint8_t)(c->token >> 24);
    ngm_hmac_sha256(shared, 32, msg, 36, proof);
    memset(shared, 0, sizeof(shared));
    c->pending_remember = c->pending_auto = 0;
    c->auth = NGM_AUTH_PENDING;
    return rel_send(c, buf, ngm_encode_msg_auth_ticket(buf, sizeof(buf), c->ticket, c->ticket_len, proof));
}

int ngm_client_set_ticket(ngm_client *c, const uint8_t *ticket, size_t len, const uint8_t holder_secret[32]) {
    if (!c || len > NGM_MAX_TICKET_LEN || (len && (!ticket || !holder_secret))) return NGM_ERR_ARG;
    c->ticket_len = (uint16_t)len;
    if (len) {
        memcpy(c->ticket, ticket, len);
        memcpy(c->holder_secret, holder_secret, 32);
    } else {
        memset(c->holder_secret, 0, 32);
    }
    if (len && c->state == NGM_CONN_CONNECTED && c->auth_central && c->auth == NGM_AUTH_NEEDED) return send_ticket(c);
    return NGM_OK;
}

int ngm_client_auth_central(const ngm_client *c) { return c ? c->auth_central : 0; }
ngm_auth_state ngm_client_character_state(const ngm_client *c) { return c ? c->character : NGM_AUTH_NONE; }
const char *ngm_client_character_message(const ngm_client *c) { return c ? c->character_message : ""; }

int ngm_client_send_character(ngm_client *c, const char *first, const char *last) {
    uint8_t buf[NGM_MAX_MESSAGE_LEN];
    int rc;
    if (!c || !ngm_character_part_is_valid(first) || !ngm_character_part_is_valid(last)) return NGM_ERR_ARG;
    if (c->character != NGM_AUTH_NEEDED) return NGM_ERR_STATE;
    rc = rel_send(c, buf, ngm_encode_msg_character(buf, sizeof(buf), first, last));
    if (rc == NGM_OK) c->character = NGM_AUTH_PENDING;
    return rc;
}

static void on_character_ask(ngm_client *c, const ngm_message *m) {
    snprintf(c->character_message, sizeof(c->character_message), "%s", m->u.character_ask.text);
    c->character = m->u.character_ask.status == NGM_CHARACTER_OK ? NGM_AUTH_OK : NGM_AUTH_NEEDED;
    if (m->u.character_ask.status != NGM_CHARACTER_OK) notify(c, m->u.character_ask.text);
}

static void on_auth_challenge(ngm_client *c, const ngm_message *m) {
    char account[64];
    uint8_t key[32];
    memcpy(c->auth_salt, m->u.auth_challenge.salt, NGM_AUTH_SALT_LEN);
    memcpy(c->auth_nonce, m->u.auth_challenge.nonce, 32);
    c->auth = NGM_AUTH_NEEDED;
    if (m->u.auth_challenge.flags & NGM_AUTH_FLAG_CENTRAL) {
        c->auth_central = 1;
        if (c->ticket_len) {
            send_ticket(c);
            return;
        }
        notify(c, "This server needs your NextGenM account: log in");
        return;
    }
    if (remember_find(c, account, sizeof(account), key)) {
        char msg[96];
        c->pending_remember = 1;
        c->pending_auto = 1;
        snprintf(msg, sizeof(msg), "Logging in as %s", account);
        notify(c, msg);
        send_auth(c, NGM_AUTH_LOGIN, account, key);
        return;
    }
    notify(c, "This server needs an account: log in or create one");
}

static void on_auth_result(ngm_client *c, const ngm_message *m) {
    c->auth_status = m->u.auth_result.status;
    snprintf(c->auth_message, sizeof(c->auth_message), "%s", m->u.auth_result.message);
    if (m->u.auth_result.status == NGM_AUTH_STATUS_OK) {
        c->auth = NGM_AUTH_OK;
        c->account_id = m->u.auth_result.account_id;
        snprintf(c->account_name, sizeof(c->account_name), "%s", m->u.auth_result.account);
        if (c->pending_remember) remember_store(c, c->account_name, c->pending_key);
    } else {
        c->auth = NGM_AUTH_NEEDED; /* try again */
        if (m->u.auth_result.status == NGM_AUTH_STATUS_TICKET_INVALID) c->ticket_len = 0; /* log in again */
        if (c->pending_auto && (m->u.auth_result.status == NGM_AUTH_STATUS_WRONG_PASSWORD ||
                                m->u.auth_result.status == NGM_AUTH_STATUS_UNKNOWN_ACCOUNT))
            remember_store(c, NULL, NULL); /* the remembered login is no good any more */
    }
    c->pending_auto = 0;
    memset(c->pending_key, 0, sizeof(c->pending_key));
    if (m->u.auth_result.message[0]) notify(c, m->u.auth_result.message);
}

void ngm_client_forget_login(ngm_client *c) {
    if (c && c->host[0]) remember_store(c, NULL, NULL);
}

ngm_auth_state ngm_client_auth_state(const ngm_client *c) { return c ? c->auth : NGM_AUTH_NONE; }
int ngm_client_auth_status(const ngm_client *c) { return c ? c->auth_status : -1; }
const char *ngm_client_auth_message(const ngm_client *c) { return c ? c->auth_message : ""; }
uint32_t ngm_client_account_id(const ngm_client *c) { return c ? c->account_id : 0; }
const char *ngm_client_account_name(const ngm_client *c) { return c ? c->account_name : ""; }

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
    if (r->spawned && r->spawned_model != r->model) { /* a script changed the model */
        if (c->game.remote_despawn) c->game.remote_despawn(c->game.user, r->id);
        r->spawned = 0;
    }
    if (!r->spawned) {
        if (c->game.remote_spawn && c->game.remote_spawn(c->game.user, r->id, r->name, r->platform, r->model, &r->state) == 0) {
            char msg[80];
            r->spawned = 1;
            r->spawned_model = r->model;
            if (!r->announced) {
                r->announced = 1;
                snprintf(msg, sizeof(msg), "%s joined", r->name);
                notify(c, msg);
            }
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

/* ------------------------------------------------------------ downloads */

static void cache_path(const ngm_client *c, const dl_file *f, const char *suffix, char *out, size_t cap) {
    char hex[65];
    ngm_sha256_hex(f->sha, hex);
    snprintf(out, cap, "%s/%s%s", c->cfg.cache_dir, hex, suffix);
}

static int file_sha(const char *path, uint32_t size, uint8_t out[32]) {
    FILE *f = fopen(path, "rb");
    ngm_sha256 s;
    uint8_t buf[4096];
    size_t n;
    uint64_t total = 0;
    if (!f) return NGM_ERR_IO;
    ngm_sha256_init(&s);
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        ngm_sha256_update(&s, buf, n);
        total += n;
    }
    fclose(f);
    if (total != size) return NGM_ERR_IO;
    ngm_sha256_final(&s, out);
    return NGM_OK;
}

static void dl_finish_file(ngm_client *c, dl_file *f, int ok) {
    char local[300];
    f->state = ok ? DL_DONE : DL_FAILED;
    if (ok) {
        c->bytes_done += f->size;
        cache_path(c, f, "", local, sizeof(local));
        if (c->game.file_ready) c->game.file_ready(c->game.user, f->resource, f->path, local);
    } else {
        char msg[sizeof(f->resource) + sizeof(f->path) + 32];
        snprintf(msg, sizeof(msg), "Could not download %s/%s", f->resource, f->path);
        notify(c, msg);
    }
}

static void dl_close_current(ngm_client *c) {
    if (c->fp) fclose(c->fp);
    c->fp = NULL;
    free(c->have);
    free(c->sent);
    c->have = NULL;
    c->sent = NULL;
    c->cur = -1;
}

static void dl_fetch(ngm_client *c, uint32_t first, uint32_t count) {
    uint8_t buf[64];
    int n = ngm_encode_fetch(buf, sizeof(buf), c->token, c->files[c->cur].id, first * NGM_CHUNK_SIZE, (uint8_t)count, 0);
    send_raw(c, buf, n);
}

/* Asks for every chunk in the window that was never asked for, or whose
 * answer is overdue (lost on the way, or the server's speed limit dropped
 * the request) – each missing chunk on its own, like TCP's selective acks.
 * Neighbouring chunks go into one FETCH. */
static void dl_request(ngm_client *c, uint64_t now_ms) {
    uint32_t i, end = c->base + DL_WINDOW, run = 0, run_start = 0, now = (uint32_t)now_ms;
    uint32_t rto = (uint32_t)(c->dl_rtt_ms * 1.5f) + 30u;
    if (rto < 60u) rto = 60u;
    if (rto > 2000u) rto = 2000u;
    if (end > c->nchunks) end = c->nchunks;
    for (i = c->base; i < end; i++) {
        int due = c->have[i] == 0 || (c->have[i] == 1 && now - c->sent[i] >= rto);
        if (due) {
            if (!run) run_start = i;
            c->have[i] = 1;
            c->sent[i] = now;
            if (++run == NGM_MAX_FETCH_COUNT) {
                dl_fetch(c, run_start, run);
                run = 0;
            }
        } else if (run) {
            dl_fetch(c, run_start, run);
            run = 0;
        }
    }
    if (run) dl_fetch(c, run_start, run);
}

/* Starts the next file that is not done; files already in the cache are done at once. */
static void dl_next(ngm_client *c, uint64_t now_ms) {
    int i;
    char path[300];
    for (i = 0; i < c->nfiles; i++) {
        dl_file *f = &c->files[i];
        uint8_t sha[32];
        if (f->state != DL_PENDING) continue;
        if (!c->cfg.cache_dir[0]) {
            dl_finish_file(c, f, 0);
            continue;
        }
        cache_path(c, f, "", path, sizeof(path));
        if (file_sha(path, f->size, sha) == NGM_OK && memcmp(sha, f->sha, 32) == 0) {
            dl_finish_file(c, f, 1); /* cached */
            continue;
        }
        cache_path(c, f, ".part", path, sizeof(path));
        c->fp = fopen(path, "wb+");
        c->nchunks = (f->size + NGM_CHUNK_SIZE - 1) / NGM_CHUNK_SIZE;
        c->have = (uint8_t *)calloc(c->nchunks ? c->nchunks : 1, 1);
        c->sent = (uint32_t *)calloc(c->nchunks ? c->nchunks : 1, sizeof(uint32_t));
        if (!c->fp || !c->have || !c->sent) {
            dl_close_current(c);
            dl_finish_file(c, f, 0);
            continue;
        }
        c->cur = i;
        c->base = c->got_chunks = 0;
        if (c->dl_rtt_ms <= 0.0f) c->dl_rtt_ms = c->ping_ms > 0 ? (float)c->ping_ms : 150.0f;
        c->last_progress_ms = c->started_ms = now_ms;
        if (f->size == 0) return; /* finished in dl_check_done */
        dl_request(c, now_ms);
        return;
    }
}

static void dl_check_done(ngm_client *c) {
    dl_file *f = &c->files[c->cur];
    char part[300], final[300];
    uint8_t sha[32];
    int ok;
    if (c->base < c->nchunks) return;
    fclose(c->fp);
    c->fp = NULL;
    cache_path(c, f, ".part", part, sizeof(part));
    cache_path(c, f, "", final, sizeof(final));
    ok = file_sha(part, f->size, sha) == NGM_OK && memcmp(sha, f->sha, 32) == 0;
    if (ok) {
        remove(final);
        ok = rename(part, final) == 0;
    } else {
        remove(part);
    }
    dl_close_current(c);
    dl_finish_file(c, f, ok);
}

static void dl_on_chunk(ngm_client *c, uint32_t file_id, uint32_t offset, uint32_t total, const uint8_t *data, uint16_t len, uint64_t now_ms) {
    dl_file *f;
    uint32_t idx, want;
    if (c->cur < 0) return;
    f = &c->files[c->cur];
    if (file_id != f->id || total != f->size || offset % NGM_CHUNK_SIZE) return;
    idx = offset / NGM_CHUNK_SIZE;
    if (idx >= c->nchunks) return;
    want = f->size - offset < NGM_CHUNK_SIZE ? f->size - offset : NGM_CHUNK_SIZE;
    if (len != want || c->have[idx] == 2) return;
    if (fseek(c->fp, (long)offset, SEEK_SET) != 0 || fwrite(data, 1, len, c->fp) != len) {
        dl_close_current(c);
        dl_finish_file(c, f, 0);
        return;
    }
    if (c->have[idx] == 1) { /* round trip of this chunk (asked again: from the last time) */
        float ms = (float)((uint32_t)now_ms - c->sent[idx]);
        c->dl_rtt_ms = c->dl_rtt_ms * 0.9f + ms * 0.1f;
    }
    c->have[idx] = 2;
    c->got_chunks++;
    c->last_progress_ms = now_ms;
    while (c->base < c->nchunks && c->have[c->base] == 2) c->base++;
    dl_check_done(c);
    if (c->cur >= 0) dl_request(c, now_ms);
}

/* ---- client scripts: what the script host may use ---- */

static int env_send_event(void *u, const char *name, const uint8_t *args, size_t len) {
    return ngm_client_send_event((ngm_client *)u, name, args, len);
}
static int env_file_path(void *u, const char *res, const char *path, char *out, size_t cap) {
    return ngm_client_file_path((ngm_client *)u, res, path, out, cap);
}
static uint16_t env_server_id(void *u) { return ((ngm_client *)u)->player_id; }
static int env_players(void *u, uint16_t *ids, int max) {
    ngm_client *c = (ngm_client *)u;
    int i, n = 0;
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS && n < max; i++)
        if (c->remotes[i].used && c->remotes[i].has_name) ids[n++] = c->remotes[i].id;
    return n;
}
static const char *env_player_name(void *u, uint16_t id) {
    ngm_client *c = (ngm_client *)u;
    int i;
    if (id == c->player_id) return c->cfg.name;
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++)
        if (c->remotes[i].used && c->remotes[i].has_name && c->remotes[i].id == id) return c->remotes[i].name;
    return NULL;
}

static int env_player_state(void *u, uint16_t id, ngm_player_state *out) {
    ngm_client *c = (ngm_client *)u;
    int i;
    if (id == c->player_id) {
        ngm_state_init(out);
        return c->game.get_local_state && c->game.get_local_state(c->game.user, out);
    }
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++)
        if (c->remotes[i].used && c->remotes[i].has_state && c->remotes[i].id == id) {
            *out = c->remotes[i].state;
            return 1;
        }
    return 0;
}

/* All files are there: run the resources' client scripts, in manifest order. */
static void scripts_start(ngm_client *c) {
    ngm_script_env env;
    int i, loaded = 0;
    if (c->cfg.no_client_scripts || c->scripts) return;
    for (i = 0; i < c->nfiles && !loaded; i++) loaded = c->files[i].kind == NGM_FILE_KIND_CLIENT_SCRIPT;
    if (!loaded) return;
    memset(&env, 0, sizeof(env));
    env.user = c;
    env.send_event = env_send_event;
    env.file_path = env_file_path;
    env.server_id = env_server_id;
    env.players = env_players;
    env.player_name = env_player_name;
    env.player_state = env_player_state;
    env.send_chat = env_send_chat;
    c->scripts = ngm_script_create(&c->game, &env);
    if (!c->scripts) return;
    loaded = 0;
    for (i = 0; i < c->nfiles; i++) {
        const dl_file *f = &c->files[i];
        char path[300];
        FILE *fp;
        char *code;
        long size;
        if (f->kind != NGM_FILE_KIND_CLIENT_SCRIPT || f->state != DL_DONE) continue;
        cache_path(c, f, "", path, sizeof(path));
        fp = fopen(path, "rb");
        if (!fp) continue;
        code = (char *)malloc(f->size + 1);
        size = code ? (long)fread(code, 1, f->size, fp) : 0;
        fclose(fp);
        if (code && size == (long)f->size && ngm_script_load(c->scripts, f->resource, f->path, code, f->size) == NGM_OK) loaded++;
        free(code);
    }
    ngm_script_started(c->scripts);
    if (loaded) {
        char msg[96];
        snprintf(msg, sizeof(msg), "Client scripts running: %d (%d resources)", loaded, ngm_script_resources(c->scripts));
        notify(c, msg);
    }
}

static void dl_update(ngm_client *c, uint64_t now_ms) {
    int i, done = 0, failed = 0;
    if (!c->manifest_done) return;
    if (c->cur >= 0) {
        if (c->files[c->cur].size == 0) {
            dl_check_done(c);
        } else if (now_ms - c->last_progress_ms >= DL_STALL_MS) {
            dl_file *f = &c->files[c->cur];
            char part[300];
            cache_path(c, f, ".part", part, sizeof(part));
            dl_close_current(c);
            remove(part);
            dl_finish_file(c, f, 0);
        } else {
            dl_request(c, now_ms); /* overdue chunks */
        }
    }
    if (c->cur < 0) dl_next(c, now_ms);
    for (i = 0; i < c->nfiles; i++) {
        done += c->files[i].state == DL_DONE;
        failed += c->files[i].state == DL_FAILED;
    }
    if (c->cur >= 0 && now_ms - c->last_notice_ms >= DL_NOTICE_MS) {
        char msg[128];
        c->last_notice_ms = now_ms;
        snprintf(msg, sizeof(msg), "Downloading server files: %d/%d (%.1f/%.1f MB)", done + failed, c->nfiles,
                 (double)(c->bytes_done + (uint64_t)c->got_chunks * NGM_CHUNK_SIZE) / 1048576.0, (double)c->total_bytes / 1048576.0);
        notify(c, msg);
    }
    if (c->cur < 0 && done + failed == c->nfiles && !c->ready_sent) {
        uint8_t buf[16];
        if (rel_send(c, buf, ngm_encode_msg_files_ready(buf, sizeof(buf), (uint16_t)done, (uint16_t)failed)) == NGM_OK) {
            c->ready_sent = 1;
            scripts_start(c);
            if (c->nfiles) {
                char msg[128];
                snprintf(msg, sizeof(msg), failed ? "Server files: %d ready, %d failed" : "Server files ready (%d)", done, failed);
                notify(c, msg);
            }
        }
    }
}

static void dl_on_entry(ngm_client *c, const ngm_message *m) {
    dl_file *f;
    if (c->manifest_done || !c->manifest_open) { /* a new manifest (resource restarted) */
        dl_reset(c);
        c->manifest_open = 1;
    }
    if (c->nfiles >= NGM_MAX_DOWNLOAD_FILES) return;
    if (!c->files) {
        c->files = (dl_file *)calloc(NGM_MAX_DOWNLOAD_FILES, sizeof(dl_file));
        if (!c->files) return;
    }
    f = &c->files[c->nfiles++];
    memset(f, 0, sizeof(*f));
    f->id = m->u.file_entry.file_id;
    f->size = m->u.file_entry.size;
    f->kind = m->u.file_entry.kind;
    memcpy(f->sha, m->u.file_entry.sha256, NGM_SHA256_LEN);
    copy_str(f->resource, sizeof(f->resource), m->u.file_entry.resource); /* resource names are short */
    snprintf(f->path, sizeof(f->path), "%s", m->u.file_entry.path);
    if (f->size > NGM_MAX_DOWNLOAD_BYTES - c->total_bytes) { /* over this client's limit: not stored */
        f->state = DL_FAILED;
        c->refused_bytes += f->size;
        return;
    }
    c->total_bytes += f->size;
}

static void dl_on_end(ngm_client *c, uint64_t now_ms) {
    if (!c->manifest_open) dl_reset(c); /* empty manifest */
    c->manifest_open = 0;
    c->manifest_done = 1;
    c->ready_sent = 0;
    if (c->nfiles && c->cfg.cache_dir[0]) {
        char msg[128];
        ngm_mkdir(c->cfg.cache_dir);
        snprintf(msg, sizeof(msg), "This server has %d files (%.1f MB)", c->nfiles, (double)c->total_bytes / 1048576.0);
        notify(c, msg);
        if (c->refused_bytes) {
            snprintf(msg, sizeof(msg), "%.1f MB of server files are over this client's limit of %u MB and are not downloaded",
                     (double)c->refused_bytes / 1048576.0, NGM_MAX_DOWNLOAD_BYTES >> 20);
            notify(c, msg);
        }
    } else if (c->nfiles) {
        notify(c, "This server offers files, but downloads are off on this client");
    }
    c->last_notice_ms = now_ms;
}

/* ------------------------------------------------------------ packets */

static const char *reject_text(uint8_t reason) {
    switch (reason) {
    case NGM_REJECT_SERVER_FULL: return "Server is full";
    case NGM_REJECT_PROTOCOL_MISMATCH: return "Protocol version mismatch – update the mod";
    case NGM_REJECT_GAME_VERSION_MISMATCH: return "Your game version does not match the server";
    case NGM_REJECT_PLATFORM_NOT_ALLOWED: return "Your platform is not allowed on this server";
    case NGM_REJECT_INVALID_NAME: return "Invalid player name";
    case NGM_REJECT_NOT_WHITELISTED: return "This server is whitelisted";
    default: return "The server refused the connection";
    }
}

static void builtin_event(ngm_client *c, const ngm_message *m) {
    ngm_args a;
    const char *name = m->u.event.name;
    if (ngm_args_open(&a, m->u.event.args, m->u.event.args_len) < 0) return;
    if (!strcmp(name, "ngm:teleport")) {
        double v[4] = {0, 0, 0, NAN};
        float pos[3];
        int i, n = a.count < 4 ? a.count : 4;
        if (n < 3) return;
        for (i = 0; i < n; i++)
            if (ngm_args_number(&a, &v[i]) != 0) return;
        for (i = 0; i < 3; i++) pos[i] = (float)v[i];
        if (fabs(v[0]) >= 100000.0 || fabs(v[1]) >= 100000.0 || fabs(v[2]) >= 100000.0) return;
        if (c->game.teleport) c->game.teleport(c->game.user, pos, (float)v[3]);
    } else if (!strcmp(name, "ngm:spawnVehicle")) {
        char hex[32];
        char *end;
        unsigned long long model;
        if (ngm_args_string(&a, hex, sizeof(hex)) != 0) return;
        model = strtoull(hex, &end, 16);
        if (end == hex || *end || !model) return;
        if (c->game.spawn_vehicle) c->game.spawn_vehicle(c->game.user, (uint64_t)model);
    } else if (!strcmp(name, "ngm:notify")) {
        char text[NGM_MAX_STR + 1];
        if (ngm_args_string(&a, text, sizeof(text)) == 0) notify(c, text);
    } else {
        if (c->scripts) ngm_script_server_event(c->scripts, name, m->u.event.args, m->u.event.args_len);
        if (c->game.server_event) c->game.server_event(c->game.user, name, m->u.event.args, m->u.event.args_len);
    }
}

static void handle_message(ngm_client *c, const ngm_message *m, uint64_t now_ms) {
    switch (m->kind) {
    case NGM_MSG_PLAYER_LEFT: {
        remote *r = find_remote(c, m->u.player_left.player_id, 0, now_ms);
        if (r) drop_remote(c, r, m->u.player_left.reason == NGM_LEAVE_TIMEOUT ? "lost the connection" : "left the server");
        break;
    }
    case NGM_MSG_CHAT:
        if (c->game.chat) {
            c->game.chat(c->game.user, m->u.chat.from, m->u.chat.author, m->u.chat.text);
        } else {
            char msg[2 * NGM_MAX_STR + 8];
            snprintf(msg, sizeof(msg), "%s: %s", m->u.chat.author, m->u.chat.text);
            notify(c, msg);
        }
        break;
    case NGM_MSG_NOTICE:
        notify(c, m->u.notice.text);
        break;
    case NGM_MSG_SERVER_INFO:
        snprintf(c->server_description, sizeof(c->server_description), "%s", m->u.server_info.description);
        break;
    case NGM_MSG_EVENT:
        builtin_event(c, m);
        break;
    case NGM_MSG_FILE_ENTRY:
        dl_on_entry(c, m);
        break;
    case NGM_MSG_FILES_END:
        dl_on_end(c, now_ms);
        break;
    case NGM_MSG_AUTH_CHALLENGE:
        on_auth_challenge(c, m);
        break;
    case NGM_MSG_AUTH_RESULT:
        on_auth_result(c, m);
        break;
    case NGM_MSG_CHARACTER_ASK:
        on_character_ask(c, m);
        break;
    default:
        break;
    }
}

static void handle_packet(ngm_client *c, const ngm_packet *p, uint64_t now_ms) {
    int i;
    char msg[NGM_MAX_STR + 64];
    switch (p->type) {
    case NGM_PKT_WELCOME:
        if (c->state == NGM_CONN_CONNECTING && p->u.welcome.client_nonce == c->nonce) {
            int pin;
            if (derive_keys(c, p->u.welcome.key_share, p->u.welcome.server_key, p->u.welcome.session_token,
                            p->u.welcome.confirm) != 0)
                break; /* not from the real server (or broken): wait for the right one */
            pin = pin_check(&c->cfg, c->host, c->port, p->u.welcome.server_key, 0);
            if (pin < 0) {
                char fp[40];
                c->key_changed = 1;
                ngm_key_fingerprint(p->u.welcome.server_key, fp);
                snprintf(msg, sizeof(msg), "WARNING: the server's key changed (now %.19s...). Someone may be in between. Ask the server owner.", fp);
                close_session(c, msg);
                break;
            }
            c->secure = 1;
            c->state = NGM_CONN_CONNECTED;
            c->player_id = p->u.welcome.player_id;
            c->token = p->u.welcome.session_token;
            snprintf(c->server_name, sizeof(c->server_name), "%s", p->u.welcome.server_name);
            c->last_state_ms = c->last_ping_ms = 0;
            snprintf(msg, sizeof(msg), "Connected to %s", c->server_name);
            notify(c, msg);
        }
        break;
    case NGM_PKT_REJECT:
        if (c->state == NGM_CONN_CONNECTING && p->u.reject.client_nonce == c->nonce) {
            /* bans and whitelists: the server's text says why and how long */
            if ((p->u.reject.reason == NGM_REJECT_BANNED || p->u.reject.reason == NGM_REJECT_NOT_WHITELISTED) && p->u.reject.message[0])
                snprintf(msg, sizeof(msg), "%s", p->u.reject.message);
            else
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
            /* UDP may reorder: never go back to an older state */
            if (r->has_tick && (uint32_t)(r->last_tick - p->u.snapshot.server_tick) < 0x80000000u &&
                r->last_tick != p->u.snapshot.server_tick)
                continue;
            r->last_tick = p->u.snapshot.server_tick;
            r->has_tick = 1;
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
            r->model = e->model;
            r->has_name = 1;
            sync_remote(c, r);
        }
        break;
    case NGM_PKT_PONG:
        if (p->u.pong.ping_id == c->ping_id && c->last_ping_sent_ms)
            c->ping_ms = (int)(now_ms - c->last_ping_sent_ms);
        break;
    case NGM_PKT_KICK:
        snprintf(msg, sizeof(msg), "Disconnected by the server: %s", p->u.kick.message);
        close_session(c, msg);
        break;
    case NGM_PKT_REL:
        if (c->state == NGM_CONN_CONNECTED && p->u.rel.session_token == c->token)
            rel_receive(c, p->u.rel.seq, p->u.rel.msg, p->u.rel.msg_len, now_ms);
        break;
    case NGM_PKT_ACK:
        if (c->state == NGM_CONN_CONNECTED && p->u.ack.session_token == c->token)
            rel_on_ack(c, p->u.ack.next, p->u.ack.mask, now_ms);
        break;
    case NGM_PKT_CHUNK:
        if (c->state == NGM_CONN_CONNECTED)
            dl_on_chunk(c, p->u.chunk.file_id, p->u.chunk.offset, p->u.chunk.total, p->u.chunk.data, p->u.chunk.len, now_ms);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------ update */

void ngm_client_update(ngm_client *c, uint64_t now_ms) {
    uint8_t buf[NGM_MAX_DATAGRAM + 1], inner[NGM_MAX_PACKET];
    ngm_addr from;
    ngm_packet *pkt;
    int n, i;
    if (!c || c->state == NGM_CONN_DISCONNECTED) return;

    pkt = (ngm_packet *)malloc(sizeof(ngm_packet)); /* a few KB, keep it off small payload stacks */
    if (!pkt) return;
    /* Receive everything that is waiting. */
    while (c->state != NGM_CONN_DISCONNECTED && (n = ngm_net_recv(c->sock, buf, sizeof(buf), &from)) > 0) {
        uint8_t peer_version = 0;
        int rc;
        if (!ngm_addr_equal(&from, &c->server) || n > NGM_MAX_DATAGRAM) continue;
        if (c->secure) {
            /* after WELCOME only sealed packets of this session count */
            if (n < NGM_HEADER_LEN || buf[2] != NGM_PROTOCOL_VERSION) continue;
            n = open_sealed(c, buf, n, inner);
            if (n < 0) continue;
            rc = ngm_decode(inner, (size_t)n, pkt, &peer_version);
            if (rc == NGM_OK && (pkt->type == NGM_PKT_WELCOME || pkt->type == NGM_PKT_SEALED)) continue;
        } else {
            if (n > NGM_MAX_PACKET) continue;
            rc = ngm_decode(buf, (size_t)n, pkt, &peer_version);
            /* before WELCOME: only the handshake answers */
            if (rc == NGM_OK && pkt->type != NGM_PKT_WELCOME && pkt->type != NGM_PKT_REJECT) continue;
        }
        if (rc == NGM_ERR_VERSION && c->state == NGM_CONN_CONNECTING) {
            char msg[96];
            snprintf(msg, sizeof(msg), "Protocol version mismatch (server v%u, mod v%u)", peer_version, NGM_PROTOCOL_VERSION);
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
                close_session(c, "Server does not answer");
                return;
            }
            n = ngm_encode_hello(buf, sizeof(buf), c->cfg.platform, c->cfg.game_version, c->nonce, c->cfg.name, c->my_share);
            send_raw(c, buf, n);
            c->hello_tries++;
            c->last_hello_ms = now_ms;
        }
        return;
    }

    /* Connected */
    if (now_ms - c->last_rx_ms >= SERVER_TIMEOUT_MS) {
        close_session(c, "Lost the connection to the server");
        return;
    }
    if (c->out_count && c->out[0].sends && now_ms - c->out[0].first_ms >= REL_GIVE_UP_MS) {
        close_session(c, "The server does not confirm our messages");
        return;
    }
    if (now_ms - c->last_state_ms >= 1000u / c->cfg.send_rate_hz) {
        ngm_player_state s;
        ngm_state_init(&s);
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
    dl_update(c, now_ms);
    if (c->scripts) ngm_script_tick(c->scripts, now_ms);
    if (c->state != NGM_CONN_CONNECTED) return; /* a script may have disconnected us */
    rel_poll(c, now_ms);
    for (i = 0; i < NGM_MAX_REMOTE_PLAYERS; i++) {
        remote *r = &c->remotes[i];
        if (r->used && now_ms - r->last_seen_ms >= REMOTE_TIMEOUT_MS) drop_remote(c, r, "is no longer visible");
    }
}

void ngm_client_keepalive(ngm_client *c, uint64_t now_ms) {
    uint8_t buf[64];
    int n;
    if (!c || c->state != NGM_CONN_CONNECTED || now_ms - c->last_ping_ms < PING_INTERVAL_MS) return;
    n = ngm_encode_ping(buf, sizeof(buf), c->token, ++c->ping_id);
    send_raw(c, buf, n);
    c->last_ping_ms = c->last_ping_sent_ms = now_ms;
}

/* ------------------------------------------------------------ getters */

void ngm_client_server_fingerprint(const ngm_client *c, char *out, size_t cap) {
    char fp[40];
    if (!out || !cap) return;
    out[0] = 0;
    if (!c || !c->secure) return;
    ngm_key_fingerprint(c->server_key, fp);
    snprintf(out, cap, "%s", fp);
}

int ngm_client_trust_new_key(const ngm_client_config *cfg, const char *host, uint16_t port) {
    /* Forget the stored key; the next join stores the new one. */
    char where[300], line[400], w[300], tmp[220];
    FILE *in, *out;
    if (!cfg || !host || !cfg->known_servers_file[0]) return NGM_ERR_ARG;
    snprintf(where, sizeof(where), "%s:%u", host, (unsigned)(port ? port : NGM_DEFAULT_PORT));
    snprintf(tmp, sizeof(tmp), "%s.tmp", cfg->known_servers_file);
    if (!(in = fopen(cfg->known_servers_file, "r"))) return NGM_OK;
    if (!(out = fopen(tmp, "w"))) {
        fclose(in);
        return NGM_ERR_IO;
    }
    while (fgets(line, sizeof(line), in))
        if (sscanf(line, "%299s", w) == 1 && strcmp(w, where)) fputs(line, out);
    fclose(in);
    fclose(out);
    remove(cfg->known_servers_file);
    rename(tmp, cfg->known_servers_file);
    return NGM_OK;
}

void ngm_client_config_of(const ngm_client *c, ngm_client_config *out) {
    if (c && out) *out = c->cfg;
}

int ngm_client_key_changed(const ngm_client *c) { return c ? c->key_changed : 0; }

ngm_conn_state ngm_client_state(const ngm_client *c) { return c ? c->state : NGM_CONN_DISCONNECTED; }
const char *ngm_client_last_error(const ngm_client *c) { return c ? c->error : ""; }
const char *ngm_client_server_name(const ngm_client *c) { return c ? c->server_name : ""; }
const char *ngm_client_server_description(const ngm_client *c) { return c ? c->server_description : ""; }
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
            out->model = r->model;
            snprintf(out->name, sizeof(out->name), "%s", r->name);
            out->spawned = r->spawned;
            out->state = r->state;
            return NGM_OK;
        }
    }
    return NGM_ERR_ARG;
}

void ngm_client_downloads(const ngm_client *c, ngm_download_info *out) {
    int i;
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!c) return;
    out->files_total = c->nfiles;
    out->bytes_total = c->total_bytes;
    out->bytes_done = c->bytes_done + (c->cur >= 0 ? (uint64_t)c->got_chunks * NGM_CHUNK_SIZE : 0);
    if (out->bytes_done > out->bytes_total) out->bytes_done = out->bytes_total;
    for (i = 0; i < c->nfiles; i++) {
        out->files_done += c->files[i].state == DL_DONE;
        out->files_failed += c->files[i].state == DL_FAILED;
    }
    out->ready = c->manifest_done && c->ready_sent;
}

int ngm_client_file_path(const ngm_client *c, const char *resource, const char *path, char *out, size_t cap) {
    int i;
    if (!c || !resource || !path || !out || !cap) return NGM_ERR_ARG;
    for (i = 0; i < c->nfiles; i++) {
        const dl_file *f = &c->files[i];
        if (f->state == DL_DONE && !strcmp(f->resource, resource) && !strcmp(f->path, path)) {
            cache_path(c, f, "", out, cap);
            return NGM_OK;
        }
    }
    return NGM_ERR_ARG;
}

/* ------------------------------------------------------------ central account server
 * See ngm_central.h. One short encrypted session per job batch: HELLO,
 * WELCOME, then ACCOUNT requests (each repeated until its reply arrives),
 * BYE. */

#define CENTRAL_RETRY_MS 500
#define CENTRAL_TRIES 10

struct ngm_central {
    ngm_client_config cfg;
    int enabled, official;
    char host[NGM_MAX_STR + 1];
    uint16_t port;
    /* saved login */
    char account[NGM_MAX_STR + 1];
    uint32_t account_id, ticket_gen;
    uint8_t key[32], ticket[NGM_MAX_TICKET_LEN], holder_secret[32];
    uint16_t ticket_len;
    int has_key;
    /* jobs */
    int want_login, want_list, job_auto;
    uint8_t job_op, job_key[32], job_holder[32];
    char job_account[NGM_MAX_STR + 1];
    uint16_t list_next;
    ngm_listed_server list[NGM_CENTRAL_MAX_LIST], fresh[NGM_CENTRAL_MAX_LIST];
    int list_count, fresh_count;
    uint32_t list_gen;
    /* connection: 0 = closed, 1 = HELLO sent, 2 = session */
    int conn, tries;
    ngm_sock sock;
    ngm_addr addr;
    uint8_t my_secret[32], my_share[32], c2s[32], s2c[32];
    uint32_t nonce, token, req_id;
    uint64_t send_counter, rx_top, rx_seen, last_send_ms;
    int rx_any;
    ngm_central_state state;
    int status;
    char message[NGM_MAX_STR + 1];
};

/* Saved login: "<account> <id> <key hex> <holder secret hex> <ticket hex>". */
static void central_save(const ngm_central *z) {
    char tmp[220], hexbuf[2 * NGM_MAX_TICKET_LEN + 1];
    FILE *f;
    if (!z->cfg.central_file[0]) return;
    if (!z->has_key) {
        remove(z->cfg.central_file);
        return;
    }
    snprintf(tmp, sizeof(tmp), "%s.tmp", z->cfg.central_file);
    if (!(f = fopen(tmp, "w"))) return;
    fprintf(f, "%s %u ", z->account, (unsigned)z->account_id);
    to_hex(z->key, 32, hexbuf);
    fprintf(f, "%s ", hexbuf);
    to_hex(z->holder_secret, 32, hexbuf);
    fprintf(f, "%s ", hexbuf);
    to_hex(z->ticket, z->ticket_len, hexbuf);
    fprintf(f, "%s\n", z->ticket_len ? hexbuf : "-");
    fclose(f);
    remove(z->cfg.central_file);
    rename(tmp, z->cfg.central_file);
}

static void central_load(ngm_central *z) {
    char line[2 * NGM_MAX_TICKET_LEN + 400], acc[64], key[80], holder[80], ticket[2 * NGM_MAX_TICKET_LEN + 2];
    unsigned id;
    size_t n;
    FILE *f;
    if (!z->cfg.central_file[0] || !(f = fopen(z->cfg.central_file, "r"))) return;
    if (fgets(line, sizeof(line), f) && sscanf(line, "%63s %u %79s %79s %513s", acc, &id, key, holder, ticket) == 5 &&
        ngm_account_name_is_valid(acc) && !from_hex(key, z->key, 32) && !from_hex(holder, z->holder_secret, 32)) {
        n = strlen(ticket) / 2;
        z->ticket_len = 0;
        if (strcmp(ticket, "-") && n <= NGM_MAX_TICKET_LEN && !from_hex(ticket, z->ticket, n)) z->ticket_len = (uint16_t)n;
        snprintf(z->account, sizeof(z->account), "%s", acc);
        z->account_id = id;
        z->has_key = 1;
        z->ticket_gen++;
    }
    fclose(f);
}

ngm_central *ngm_central_create(const ngm_client_config *cfg) {
    ngm_central *z;
    if (!cfg) return NULL;
    z = (ngm_central *)calloc(1, sizeof(*z));
    if (!z) return NULL;
    z->cfg = *cfg;
    z->sock = NGM_SOCK_INVALID;
    z->status = -1;
    z->official = !cfg->central_address[0];
    z->enabled = strcmp(cfg->central_address, "off") != 0 &&
                 ngm_parse_address_port(z->official ? NGM_CENTRAL_ADDRESS : cfg->central_address, z->host, sizeof(z->host),
                                        &z->port, NGM_CENTRAL_PORT) == NGM_OK;
    central_load(z);
    return z;
}

static void central_close(ngm_central *z) {
    uint8_t buf[16], sealed[64];
    int n, i;
    if (z->conn == 2) {
        n = ngm_encode_bye(buf, sizeof(buf), z->token);
        for (i = 0; i < 2; i++) {
            ngm_session_seal(sealed, z->c2s, 0, z->token, z->send_counter++, buf, (size_t)n);
            ngm_net_send(z->sock, &z->addr, sealed, (size_t)n + NGM_SEALED_OVERHEAD);
        }
    }
    ngm_net_close(z->sock);
    z->sock = NGM_SOCK_INVALID;
    z->conn = 0;
    memset(z->my_secret, 0, 32);
    memset(z->c2s, 0, 32);
    memset(z->s2c, 0, 32);
}

void ngm_central_destroy(ngm_central *z) {
    if (!z) return;
    central_close(z);
    free(z);
}

int ngm_central_enabled(const ngm_central *z) { return z ? z->enabled : 0; }

static int central_start(ngm_central *z) {
    if (z->state == NGM_CENTRAL_BUSY) return NGM_OK;
    if (!z->enabled) return NGM_ERR_STATE;
    if (ngm_net_resolve(z->host, z->port, &z->addr) != NGM_OK) {
        z->state = NGM_CENTRAL_FAILED;
        snprintf(z->message, sizeof(z->message), "NextGenM accounts: server not found");
        return NGM_ERR_RESOLVE;
    }
    if (ngm_net_open(&z->addr, &z->sock) != NGM_OK || ngm_random(z->my_secret, 32) || ngm_random(&z->nonce, 4)) {
        central_close(z);
        z->state = NGM_CENTRAL_FAILED;
        snprintf(z->message, sizeof(z->message), "Network not available");
        return NGM_ERR_NET;
    }
    ngm_x25519_base(z->my_share, z->my_secret);
    z->conn = 1;
    z->tries = 0;
    z->last_send_ms = 0;
    z->send_counter = z->rx_top = z->rx_seen = 0;
    z->rx_any = 0;
    z->state = NGM_CENTRAL_BUSY;
    return NGM_OK;
}

static int central_job_login(ngm_central *z, uint8_t op, const char *account, const uint8_t key[32], int is_auto) {
    if (ngm_random(z->job_holder, 32)) return NGM_ERR_IO;
    z->job_op = op;
    snprintf(z->job_account, sizeof(z->job_account), "%s", account);
    memcpy(z->job_key, key, 32);
    z->job_auto = is_auto;
    z->want_login = 1;
    z->req_id++; /* a new request: a late answer to the one before is ignored */
    z->tries = 0;
    z->last_send_ms = 0;
    return NGM_OK;
}

int ngm_central_refresh(ngm_central *z, uint64_t now_ms) {
    (void)now_ms;
    if (!z || !z->enabled) return NGM_ERR_STATE;
    if (z->has_key && !z->want_login) central_job_login(z, NGM_ACCOUNT_LOGIN, z->account, z->key, 1);
    z->want_list = 1;
    z->list_next = 0;
    z->fresh_count = 0;
    z->req_id++;
    z->tries = 0;
    z->last_send_ms = 0;
    return central_start(z);
}

int ngm_central_login(ngm_central *z, const char *account, const char *password, int create, uint64_t now_ms) {
    uint8_t salt[NGM_AUTH_SALT_LEN + 32], key[32];
    size_t n, i;
    int rc;
    (void)now_ms;
    if (!z || !password || !*password || !ngm_account_name_is_valid(account)) return NGM_ERR_ARG;
    if (create && strlen(password) < 6) return NGM_ERR_ARG;
    if (!z->enabled) return NGM_ERR_STATE;
    /* key = PBKDF2(password, NGM_CENTRAL_SALT || lower-case account name), as for game servers */
    memcpy(salt, NGM_CENTRAL_SALT, NGM_AUTH_SALT_LEN);
    n = strlen(account);
    for (i = 0; i < n; i++) salt[NGM_AUTH_SALT_LEN + i] = (uint8_t)((account[i] >= 'A' && account[i] <= 'Z') ? account[i] + 32 : account[i]);
    ngm_pbkdf2_sha256(password, strlen(password), salt, NGM_AUTH_SALT_LEN + n, NGM_AUTH_ITERATIONS, key);
    z->status = -1;
    z->message[0] = 0;
    rc = central_job_login(z, create ? NGM_ACCOUNT_REGISTER : NGM_ACCOUNT_LOGIN, account, key, 0);
    memset(key, 0, sizeof(key));
    return rc == NGM_OK ? central_start(z) : rc;
}

void ngm_central_logout(ngm_central *z) {
    if (!z) return;
    z->has_key = 0;
    z->ticket_len = 0;
    z->account[0] = 0;
    z->account_id = 0;
    memset(z->key, 0, 32);
    memset(z->holder_secret, 0, 32);
    z->ticket_gen++;
    central_save(z);
}

static void central_fail(ngm_central *z, const char *msg) {
    central_close(z);
    z->want_login = z->want_list = 0;
    z->state = NGM_CENTRAL_FAILED;
    snprintf(z->message, sizeof(z->message), "%s", msg);
    if (z->status < 0) z->status = NGM_AUTH_STATUS_TOO_MANY_TRIES; /* a login waiting for an answer gets one */
}

static void central_send(ngm_central *z, uint64_t now_ms) {
    uint8_t buf[NGM_MAX_DATAGRAM], sealed[NGM_MAX_DATAGRAM];
    int n;
    if (z->conn == 1) {
        n = ngm_encode_hello(buf, sizeof(buf), z->cfg.platform, z->cfg.game_version, z->nonce, z->cfg.name, z->my_share);
        if (n > 0) ngm_net_send(z->sock, &z->addr, buf, (size_t)n);
    } else {
        uint8_t holder[32];
        if (z->want_login) {
            ngm_x25519_base(holder, z->job_holder);
            n = ngm_encode_account_login(buf, NGM_MAX_PACKET, z->req_id, z->job_op, z->job_account, z->job_key, holder);
        } else {
            n = ngm_encode_account_list(buf, NGM_MAX_PACKET, z->req_id, z->list_next);
        }
        if (n <= 0) return;
        ngm_session_seal(sealed, z->c2s, 0, z->token, z->send_counter++, buf, (size_t)n);
        ngm_net_send(z->sock, &z->addr, sealed, (size_t)n + NGM_SEALED_OVERHEAD);
    }
    z->tries++;
    z->last_send_ms = now_ms;
}

static void central_on_reply(ngm_central *z, const ngm_packet *p) {
    int i;
    if (p->u.account_reply.request_id != z->req_id) return;
    z->req_id++;
    z->tries = 0;
    z->last_send_ms = 0; /* the next request right away */
    if (z->want_login && p->u.account_reply.op != NGM_ACCOUNT_LIST) {
        z->want_login = 0;
        z->status = p->u.account_reply.status;
        snprintf(z->message, sizeof(z->message), "%s", p->u.account_reply.message);
        if (p->u.account_reply.status == NGM_AUTH_STATUS_OK && p->u.account_reply.ticket_len) {
            snprintf(z->account, sizeof(z->account), "%s", p->u.account_reply.account);
            z->account_id = p->u.account_reply.account_id;
            memcpy(z->key, z->job_key, 32);
            memcpy(z->holder_secret, z->job_holder, 32);
            memcpy(z->ticket, p->u.account_reply.ticket, p->u.account_reply.ticket_len);
            z->ticket_len = p->u.account_reply.ticket_len;
            z->has_key = 1;
            z->ticket_gen++;
            central_save(z);
        } else if (z->job_auto && (z->status == NGM_AUTH_STATUS_WRONG_PASSWORD || z->status == NGM_AUTH_STATUS_UNKNOWN_ACCOUNT)) {
            ngm_central_logout(z); /* the password was changed: the saved login is no good any more */
            snprintf(z->message, sizeof(z->message), "Your saved login is no longer valid – log in again");
        }
        memset(z->job_key, 0, 32);
    } else if (z->want_list && p->u.account_reply.op == NGM_ACCOUNT_LIST) {
        for (i = 0; i < p->u.account_reply.count && z->fresh_count < NGM_CENTRAL_MAX_LIST; i++)
            z->fresh[z->fresh_count++] = p->u.account_reply.entries[i];
        z->list_next = (uint16_t)(z->list_next + p->u.account_reply.count);
        if (!p->u.account_reply.count || z->list_next >= p->u.account_reply.total || z->fresh_count >= NGM_CENTRAL_MAX_LIST) {
            z->want_list = 0;
            memcpy(z->list, z->fresh, sizeof(z->list));
            z->list_count = z->fresh_count;
            z->list_gen++;
        }
    }
}

void ngm_central_update(ngm_central *z, uint64_t now_ms) {
    uint8_t buf[NGM_MAX_DATAGRAM + 1], inner[NGM_MAX_PACKET];
    ngm_addr from;
    ngm_packet *pkt;
    int n;
    if (!z || z->state != NGM_CENTRAL_BUSY) return;
    pkt = (ngm_packet *)malloc(sizeof(ngm_packet));
    if (!pkt) return;
    while (z->conn && (n = ngm_net_recv(z->sock, buf, sizeof(buf), &from)) > 0) {
        uint64_t counter = 0;
        if (!ngm_addr_equal(&from, &z->addr) || n > NGM_MAX_DATAGRAM || n < NGM_HEADER_LEN) continue;
        if (z->conn == 1) {
            if (ngm_decode(buf, (size_t)n, pkt, NULL) != NGM_OK) {
                if (buf[2] != NGM_PROTOCOL_VERSION && buf[3] == NGM_PKT_REJECT) {
                    central_fail(z, "NextGenM accounts: protocol version mismatch – please update");
                    break;
                }
                continue;
            }
            if (pkt->type == NGM_PKT_REJECT && pkt->u.reject.client_nonce == z->nonce) {
                central_fail(z, pkt->u.reject.message);
                break;
            }
            if (pkt->type != NGM_PKT_WELCOME || pkt->u.welcome.client_nonce != z->nonce) continue;
            if (ngm_session_keys(z->my_secret, pkt->u.welcome.key_share, pkt->u.welcome.server_key, pkt->u.welcome.session_token,
                                 pkt->u.welcome.confirm, z->c2s, z->s2c) != 0)
                continue;
            {
                uint8_t pin[32];
                int bad;
                if (z->official && strlen(NGM_CENTRAL_KEY) == 64 && !from_hex(NGM_CENTRAL_KEY, pin, 32))
                    bad = memcmp(pin, pkt->u.welcome.server_key, 32) != 0;
                else
                    bad = pin_check(&z->cfg, z->host, z->port, pkt->u.welcome.server_key, 0) < 0;
                if (bad) {
                    central_fail(z, "WARNING: the key of the NextGenM account server changed. Someone may be in between – not logging in.");
                    break;
                }
            }
            z->token = pkt->u.welcome.session_token;
            z->conn = 2;
            z->tries = 0;
            z->last_send_ms = 0;
            continue;
        }
        n = buf[3] == NGM_PKT_SEALED && buf[2] == NGM_PROTOCOL_VERSION && n >= NGM_SEALED_OVERHEAD &&
                    ((uint32_t)buf[4] | (uint32_t)buf[5] << 8 | (uint32_t)buf[6] << 16 | (uint32_t)buf[7] << 24) == z->token
                ? ngm_session_open(inner, z->s2c, 1, buf, (size_t)n, &counter)
                : -1;
        if (n < 0 || !replay_accept(&z->rx_top, &z->rx_seen, &z->rx_any, counter)) continue;
        if (ngm_decode(inner, (size_t)n, pkt, NULL) == NGM_OK && pkt->type == NGM_PKT_ACCOUNT_REPLY) central_on_reply(z, pkt);
    }
    free(pkt);
    if (z->state != NGM_CENTRAL_BUSY) return;
    if (z->conn == 2 && !z->want_login && !z->want_list) {
        central_close(z);
        z->state = NGM_CENTRAL_IDLE;
        return;
    }
    if (z->last_send_ms == 0 || now_ms - z->last_send_ms >= CENTRAL_RETRY_MS) {
        if (z->tries >= CENTRAL_TRIES) {
            central_fail(z, "NextGenM accounts do not answer – try again later");
            return;
        }
        central_send(z, now_ms);
    }
}

ngm_central_state ngm_central_state_get(const ngm_central *z) { return z ? z->state : NGM_CENTRAL_IDLE; }
int ngm_central_status(const ngm_central *z) { return z ? z->status : -1; }
const char *ngm_central_message(const ngm_central *z) { return z ? z->message : ""; }
int ngm_central_logged_in(const ngm_central *z) { return z && z->has_key && z->ticket_len; }
const char *ngm_central_account(const ngm_central *z) { return z ? z->account : ""; }
uint32_t ngm_central_account_id(const ngm_central *z) { return z ? z->account_id : 0; }
uint32_t ngm_central_ticket_generation(const ngm_central *z) { return z ? z->ticket_gen : 0; }
int ngm_central_list_count(const ngm_central *z) { return z ? z->list_count : 0; }
uint32_t ngm_central_list_generation(const ngm_central *z) { return z ? z->list_gen : 0; }

size_t ngm_central_ticket(const ngm_central *z, const uint8_t **ticket, uint8_t holder_secret[32]) {
    if (!z || !z->ticket_len) return 0;
    if (ticket) *ticket = z->ticket;
    if (holder_secret) memcpy(holder_secret, z->holder_secret, 32);
    return z->ticket_len;
}

const ngm_listed_server *ngm_central_list(const ngm_central *z, int i) {
    return z && i >= 0 && i < z->list_count ? &z->list[i] : NULL;
}
