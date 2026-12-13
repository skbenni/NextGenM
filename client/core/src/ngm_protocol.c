#include "ngm_protocol.h"

#include <math.h>
#include <string.h>

/* ------------------------------------------------------------ writer */

typedef struct { uint8_t *buf; size_t cap, pos; int err; } wr;

static void w_bytes(wr *w, const void *p, size_t n) {
    if (w->err) return;
    if (n > w->cap - w->pos) { w->err = NGM_ERR_SPACE; return; }
    memcpy(w->buf + w->pos, p, n);
    w->pos += n;
}
static void w_u8(wr *w, uint8_t v) { w_bytes(w, &v, 1); }
static void w_u32(wr *w, uint32_t v) {
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    w_bytes(w, b, 4);
}
static void w_f32(wr *w, float f) { uint32_t v; memcpy(&v, &f, 4); w_u32(w, v); }
static void w_str(wr *w, const char *s) {
    size_t n = strlen(s);
    if (n > NGM_MAX_STR) { w->err = NGM_ERR_STRING; return; }
    w_u8(w, (uint8_t)n);
    w_bytes(w, s, n);
}
static void w_state(wr *w, const ngm_player_state *s) {
    int i;
    for (i = 0; i < 3; i++) w_f32(w, s->pos[i]);
    w_f32(w, s->heading);
    for (i = 0; i < 3; i++) w_f32(w, s->vel[i]);
    w_u8(w, s->flags);
}
static void w_header(wr *w, uint8_t type) {
    w_u8(w, 'N'); w_u8(w, 'G'); w_u8(w, NGM_PROTOCOL_VERSION); w_u8(w, type);
}
static int w_done(wr *w) { return w->err ? w->err : (int)w->pos; }

int ngm_encode_hello(uint8_t *buf, size_t cap, uint8_t platform, uint32_t game_version, uint32_t client_nonce, const char *name) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !name) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_HELLO);
    w_u8(&w, platform);
    w_u32(&w, game_version);
    w_u32(&w, client_nonce);
    w_str(&w, name);
    return w_done(&w);
}

int ngm_encode_state(uint8_t *buf, size_t cap, uint32_t token, uint32_t seq, const ngm_player_state *s) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !s) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_STATE);
    w_u32(&w, token);
    w_u32(&w, seq);
    w_state(&w, s);
    return w_done(&w);
}

int ngm_encode_ping(uint8_t *buf, size_t cap, uint32_t token, uint32_t ping_id) {
    wr w = {buf, cap, 0, 0};
    if (!buf) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_PING);
    w_u32(&w, token);
    w_u32(&w, ping_id);
    return w_done(&w);
}

int ngm_encode_bye(uint8_t *buf, size_t cap, uint32_t token) {
    wr w = {buf, cap, 0, 0};
    if (!buf) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_BYE);
    w_u32(&w, token);
    return w_done(&w);
}

int ngm_encode_query(uint8_t *buf, size_t cap, uint32_t nonce) {
    wr w = {buf, cap, 0, 0};
    if (!buf) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_QUERY);
    w_u32(&w, nonce);
    return w_done(&w);
}

/* ------------------------------------------------------------ reader */

typedef struct { const uint8_t *buf; size_t len, pos; int err; } rd;

static const uint8_t *r_take(rd *r, size_t n) {
    const uint8_t *p;
    if (r->err) return NULL;
    if (n > r->len - r->pos) { r->err = NGM_ERR_SHORT; return NULL; }
    p = r->buf + r->pos;
    r->pos += n;
    return p;
}
static uint8_t r_u8(rd *r) { const uint8_t *p = r_take(r, 1); return p ? p[0] : 0; }
static uint16_t r_u16(rd *r) { const uint8_t *p = r_take(r, 2); return p ? (uint16_t)(p[0] | (p[1] << 8)) : 0; }
static uint32_t r_u32(rd *r) {
    const uint8_t *p = r_take(r, 4);
    return p ? (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24) : 0;
}
static float r_f32(rd *r) { uint32_t v = r_u32(r); float f; memcpy(&f, &v, 4); return f; }
/* Reads a str into dst (cap includes NUL). Longer strings than cap-1 are an error. */
static void r_str(rd *r, char *dst, size_t cap) {
    size_t n = r_u8(r);
    const uint8_t *p = r_take(r, n);
    if (!p) { dst[0] = 0; return; }
    if (n >= cap) { r->err = NGM_ERR_STRING; dst[0] = 0; return; }
    if (memchr(p, 0, n)) { r->err = NGM_ERR_STRING; dst[0] = 0; return; }
    memcpy(dst, p, n);
    dst[n] = 0;
}
static void r_state(rd *r, ngm_player_state *s) {
    int i;
    for (i = 0; i < 3; i++) s->pos[i] = r_f32(r);
    s->heading = r_f32(r);
    for (i = 0; i < 3; i++) s->vel[i] = r_f32(r);
    s->flags = r_u8(r);
}

int ngm_decode(const uint8_t *buf, size_t len, ngm_packet *out, uint8_t *peer_version) {
    rd r = {buf, len, NGM_HEADER_LEN, 0};
    unsigned i, n;
    if (!buf || !out) return NGM_ERR_ARG;
    if (len < NGM_HEADER_LEN) return NGM_ERR_SHORT;
    if (buf[0] != 'N' || buf[1] != 'G') return NGM_ERR_MAGIC;
    if (buf[2] != NGM_PROTOCOL_VERSION) {
        if (peer_version) *peer_version = buf[2];
        return NGM_ERR_VERSION;
    }
    memset(out, 0, sizeof(*out));
    out->type = buf[3];
    switch (out->type) {
    case NGM_PKT_WELCOME:
        out->u.welcome.client_nonce = r_u32(&r);
        out->u.welcome.player_id = r_u16(&r);
        out->u.welcome.session_token = r_u32(&r);
        out->u.welcome.tick_rate = r_u16(&r);
        out->u.welcome.max_players = r_u16(&r);
        r_str(&r, out->u.welcome.server_name, sizeof(out->u.welcome.server_name));
        break;
    case NGM_PKT_REJECT:
        out->u.reject.client_nonce = r_u32(&r);
        out->u.reject.reason = r_u8(&r);
        r_str(&r, out->u.reject.message, sizeof(out->u.reject.message));
        break;
    case NGM_PKT_SNAPSHOT:
        out->u.snapshot.server_tick = r_u32(&r);
        n = r_u8(&r);
        if (n > NGM_MAX_SNAPSHOT_ENTRIES) return NGM_ERR_COUNT;
        out->u.snapshot.count = (uint8_t)n;
        for (i = 0; i < n; i++) {
            out->u.snapshot.entries[i].player_id = r_u16(&r);
            r_state(&r, &out->u.snapshot.entries[i].state);
        }
        break;
    case NGM_PKT_ROSTER:
        n = r_u8(&r);
        if (n > NGM_MAX_ROSTER_ENTRIES) return NGM_ERR_COUNT;
        out->u.roster.count = (uint8_t)n;
        for (i = 0; i < n; i++) {
            ngm_roster_entry *e = &out->u.roster.entries[i];
            e->player_id = r_u16(&r);
            e->platform = r_u8(&r);
            r_str(&r, e->name, sizeof(e->name));
        }
        break;
    case NGM_PKT_PLAYER_LEFT:
        out->u.player_left.player_id = r_u16(&r);
        out->u.player_left.reason = r_u8(&r);
        break;
    case NGM_PKT_PONG:
        out->u.pong.ping_id = r_u32(&r);
        break;
    case NGM_PKT_KICK:
        out->u.kick.reason = r_u8(&r);
        r_str(&r, out->u.kick.message, sizeof(out->u.kick.message));
        break;
    case NGM_PKT_INFO:
        out->u.info.nonce = r_u32(&r);
        out->u.info.players = r_u16(&r);
        out->u.info.max_players = r_u16(&r);
        out->u.info.game_version = r_u32(&r);
        out->u.info.platform_mask = r_u8(&r);
        r_str(&r, out->u.info.name, sizeof(out->u.info.name));
        r_str(&r, out->u.info.description, sizeof(out->u.info.description));
        break;
    default:
        return NGM_ERR_TYPE;
    }
    if (r.err) return r.err;
    if (r.pos != len) return NGM_ERR_TRAILING;
    return NGM_OK;
}

/* ------------------------------------------------------------ helpers */

int ngm_name_is_valid(const char *name) {
    size_t i, n;
    int non_space = 0;
    if (!name) return 0;
    n = strlen(name);
    if (n == 0 || n > NGM_MAX_NAME_LEN) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f) return 0;
        if (c != ' ') non_space = 1;
    }
    return non_space;
}

static int ok_f(float v, float lim) { return isfinite(v) && fabsf(v) < lim; }

int ngm_state_is_valid(const ngm_player_state *s) {
    int i;
    if (!s || !isfinite(s->heading)) return 0;
    for (i = 0; i < 3; i++)
        if (!ok_f(s->pos[i], 100000.0f) || !ok_f(s->vel[i], 1000.0f)) return 0;
    return 1;
}

const char *ngm_platform_name(uint8_t p) {
    switch (p) {
    case NGM_PLATFORM_PS5: return "PS5";
    case NGM_PLATFORM_XBOX_SERIES: return "Xbox";
    case NGM_PLATFORM_PC: return "PC";
    default: return "?";
    }
}

const char *ngm_strerror(int err) {
    switch (err) {
    case NGM_OK: return "OK";
    case NGM_ERR_SHORT: return "Paket zu kurz";
    case NGM_ERR_MAGIC: return "kein NextGenM-Paket";
    case NGM_ERR_VERSION: return "Protokollversion passt nicht";
    case NGM_ERR_TYPE: return "unbekannter Pakettyp";
    case NGM_ERR_STRING: return "ungültiger Text";
    case NGM_ERR_COUNT: return "zu viele Einträge";
    case NGM_ERR_TRAILING: return "überzählige Bytes";
    case NGM_ERR_SPACE: return "Puffer zu klein";
    case NGM_ERR_ARG: return "ungültiges Argument";
    case NGM_ERR_NET: return "Netzwerkfehler";
    case NGM_ERR_RESOLVE: return "Adresse nicht gefunden";
    case NGM_ERR_STATE: return "falscher Zustand";
    case NGM_ERR_UNIMPLEMENTED: return "noch nicht implementiert";
    default: return "unbekannter Fehler";
    }
}
