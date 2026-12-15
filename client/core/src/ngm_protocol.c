#include "ngm_protocol.h"

#include <math.h>
#include <string.h>

/* ------------------------------------------------------------ writer */
/* Protocol v5, see docs/PROTOCOL.md. */

typedef struct { uint8_t *buf; size_t cap, pos; int err; } wr;

static void w_bytes(wr *w, const void *p, size_t n) {
    if (w->err) return;
    if (n > w->cap - w->pos) { w->err = NGM_ERR_SPACE; return; }
    memcpy(w->buf + w->pos, p, n);
    w->pos += n;
}
static void w_u8(wr *w, uint8_t v) { w_bytes(w, &v, 1); }
static void w_u16(wr *w, uint16_t v) { w_u8(w, (uint8_t)v); w_u8(w, (uint8_t)(v >> 8)); }
static void w_u32(wr *w, uint32_t v) {
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    w_bytes(w, b, 4);
}
static void w_u64(wr *w, uint64_t v) { w_u32(w, (uint32_t)v); w_u32(w, (uint32_t)(v >> 32)); }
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
    w_u64(w, s->vehicle_model);
    w_u16(w, s->vehicle_owner);
    w_u8(w, (uint8_t)s->seat);
    w_f32(w, s->pitch);
    w_f32(w, s->roll);
    w_u32(w, s->weapon);
    w_u8(w, s->health);
    w_u8(w, s->armour);
    w_f32(w, s->aim_pitch);
    w_u8(w, s->vehicle_flags);
    w_u8(w, s->vehicle_body);
    w_u8(w, s->vehicle_engine);
}
static void w_header(wr *w, uint8_t type) {
    w_u8(w, 'N'); w_u8(w, 'G'); w_u8(w, NGM_PROTOCOL_VERSION); w_u8(w, type);
}
static int w_done(wr *w) { return w->err ? w->err : (int)w->pos; }

int ngm_encode_hello(uint8_t *buf, size_t cap, uint8_t platform, uint32_t game_version, uint32_t client_nonce, const char *name,
                     const uint8_t key_share[NGM_KEY_LEN]) {
    static const uint8_t zero[64] = {0};
    wr w = {buf, cap, 0, 0};
    if (!buf || !name || !key_share) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_HELLO);
    w_u8(&w, platform);
    w_u32(&w, game_version);
    w_u32(&w, client_nonce);
    w_str(&w, name);
    w_bytes(&w, key_share, NGM_KEY_LEN);
    while (!w.err && w.pos < NGM_HELLO_MIN_LEN) {
        size_t n = NGM_HELLO_MIN_LEN - w.pos;
        w_bytes(&w, zero, n < sizeof(zero) ? n : sizeof(zero));
    }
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

int ngm_encode_fetch(uint8_t *buf, size_t cap, uint32_t token, uint32_t file_id, uint32_t offset, uint8_t count, size_t pad_to) {
    wr w = {buf, cap, 0, 0};
    if (!buf || count == 0 || count > NGM_MAX_FETCH_COUNT || pad_to > NGM_MAX_PACKET) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_FETCH);
    w_u32(&w, token);
    w_u32(&w, file_id);
    w_u32(&w, offset);
    w_u8(&w, count);
    while (!w.err && w.pos < pad_to) w_u8(&w, 0);
    return w_done(&w);
}

int ngm_encode_rel(uint8_t *buf, size_t cap, uint32_t token, uint16_t seq, const uint8_t *msg, size_t msg_len) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !msg || msg_len == 0 || msg_len > NGM_MAX_MESSAGE_LEN) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_REL);
    w_u32(&w, token);
    w_u16(&w, seq);
    w_bytes(&w, msg, msg_len);
    if (!w.err && w.pos > NGM_MAX_PACKET) return NGM_ERR_SPACE;
    return w_done(&w);
}

int ngm_encode_ack(uint8_t *buf, size_t cap, uint32_t token, uint16_t next, uint32_t mask) {
    wr w = {buf, cap, 0, 0};
    if (!buf) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_ACK);
    w_u32(&w, token);
    w_u16(&w, next);
    w_u32(&w, mask);
    return w_done(&w);
}

int ngm_encode_msg_chat(uint8_t *buf, size_t cap, const char *text) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !text) return NGM_ERR_ARG;
    w_u8(&w, NGM_MSG_CHAT);
    w_u16(&w, 0);
    w_str(&w, "");
    w_str(&w, text);
    return w_done(&w);
}

int ngm_encode_msg_event(uint8_t *buf, size_t cap, const char *name, const uint8_t *args, size_t args_len) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !name || !*name || args_len > NGM_MAX_EVENT_ARGS || (args_len && !args)) return NGM_ERR_ARG;
    w_u8(&w, NGM_MSG_EVENT);
    w_str(&w, name);
    w_u16(&w, (uint16_t)args_len);
    if (args_len) w_bytes(&w, args, args_len);
    return w_done(&w);
}

int ngm_encode_msg_auth(uint8_t *buf, size_t cap, uint8_t mode, const char *account, const uint8_t proof[32]) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !account || !proof) return NGM_ERR_ARG;
    w_u8(&w, NGM_MSG_AUTH);
    w_u8(&w, mode);
    w_str(&w, account);
    w_bytes(&w, proof, 32);
    return w_done(&w);
}

int ngm_encode_msg_auth_ticket(uint8_t *buf, size_t cap, const uint8_t *ticket, size_t ticket_len, const uint8_t proof[32]) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !ticket || !proof || ticket_len == 0 || ticket_len > NGM_MAX_TICKET_LEN) return NGM_ERR_ARG;
    w_u8(&w, NGM_MSG_AUTH_TICKET);
    w_u16(&w, (uint16_t)ticket_len);
    w_bytes(&w, ticket, ticket_len);
    w_bytes(&w, proof, 32);
    return w_done(&w);
}

int ngm_encode_msg_character(uint8_t *buf, size_t cap, const char *first, const char *last) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !first || !last) return NGM_ERR_ARG;
    w_u8(&w, NGM_MSG_CHARACTER);
    w_str(&w, first);
    w_str(&w, last);
    return w_done(&w);
}

int ngm_encode_account_login(uint8_t *buf, size_t cap, uint32_t request_id, uint8_t op, const char *account,
                             const uint8_t key[32], const uint8_t holder[32]) {
    wr w = {buf, cap, 0, 0};
    if (!buf || !account || !key || !holder || op > NGM_ACCOUNT_REGISTER) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_ACCOUNT);
    w_u32(&w, request_id);
    w_u8(&w, op);
    w_str(&w, account);
    w_bytes(&w, key, 32);
    w_bytes(&w, holder, 32);
    return w_done(&w);
}

int ngm_encode_account_list(uint8_t *buf, size_t cap, uint32_t request_id, uint16_t start) {
    wr w = {buf, cap, 0, 0};
    if (!buf) return NGM_ERR_ARG;
    w_header(&w, NGM_PKT_ACCOUNT);
    w_u32(&w, request_id);
    w_u8(&w, NGM_ACCOUNT_LIST);
    w_u16(&w, start);
    return w_done(&w);
}

int ngm_encode_msg_files_ready(uint8_t *buf, size_t cap, uint16_t ok, uint16_t failed) {
    wr w = {buf, cap, 0, 0};
    if (!buf) return NGM_ERR_ARG;
    w_u8(&w, NGM_MSG_FILES_READY);
    w_u16(&w, ok);
    w_u16(&w, failed);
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
static uint64_t r_u64(rd *r) { uint64_t lo = r_u32(r); return lo | ((uint64_t)r_u32(r) << 32); }
static void r_copy(rd *r, void *dst, size_t n) { const uint8_t *p = r_take(r, n); if (p) memcpy(dst, p, n); }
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
    s->vehicle_model = r_u64(r);
    s->vehicle_owner = r_u16(r);
    s->seat = (int8_t)r_u8(r);
    s->pitch = r_f32(r);
    s->roll = r_f32(r);
    s->weapon = r_u32(r);
    s->health = r_u8(r);
    s->armour = r_u8(r);
    s->aim_pitch = r_f32(r);
    s->vehicle_flags = r_u8(r);
    s->vehicle_body = r_u8(r);
    s->vehicle_engine = r_u8(r);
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
        r_copy(&r, out->u.welcome.key_share, NGM_KEY_LEN);
        r_copy(&r, out->u.welcome.server_key, NGM_KEY_LEN);
        r_copy(&r, out->u.welcome.confirm, NGM_CONFIRM_LEN);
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
            e->model = r_u64(&r);
            r_str(&r, e->name, sizeof(e->name));
        }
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
        out->u.info.logo_size = r_u32(&r);
        r_copy(&r, out->u.info.logo_sha256, NGM_SHA256_LEN);
        out->u.info.resource_files = r_u16(&r);
        out->u.info.download_size = r_u32(&r);
        out->u.info.flags = r_u8(&r);
        r_copy(&r, out->u.info.server_key, NGM_KEY_LEN);
        break;
    case NGM_PKT_CHUNK:
        out->u.chunk.file_id = r_u32(&r);
        out->u.chunk.offset = r_u32(&r);
        out->u.chunk.total = r_u32(&r);
        out->u.chunk.len = r_u16(&r);
        if (out->u.chunk.len > NGM_CHUNK_SIZE) return NGM_ERR_COUNT;
        r_copy(&r, out->u.chunk.data, out->u.chunk.len);
        break;
    case NGM_PKT_REL:
        out->u.rel.session_token = r_u32(&r);
        out->u.rel.seq = r_u16(&r);
        if (r.err) return r.err;
        if (len - r.pos == 0 || len - r.pos > NGM_MAX_MESSAGE_LEN) return NGM_ERR_SHORT;
        out->u.rel.msg_len = (uint16_t)(len - r.pos);
        r_copy(&r, out->u.rel.msg, out->u.rel.msg_len);
        break;
    case NGM_PKT_ACK:
        out->u.ack.session_token = r_u32(&r);
        out->u.ack.next = r_u16(&r);
        out->u.ack.mask = r_u32(&r);
        break;
    case NGM_PKT_ACCOUNT_REPLY:
        out->u.account_reply.request_id = r_u32(&r);
        out->u.account_reply.op = r_u8(&r);
        out->u.account_reply.status = r_u8(&r);
        if (out->u.account_reply.op == NGM_ACCOUNT_LIST) {
            out->u.account_reply.total = r_u16(&r);
            n = r_u8(&r);
            if (n > NGM_MAX_LIST_ENTRIES) return NGM_ERR_COUNT;
            out->u.account_reply.count = (uint8_t)n;
            for (i = 0; i < n; i++) {
                ngm_listed_server *e = &out->u.account_reply.entries[i];
                r_str(&r, e->name, sizeof(e->name));
                r_str(&r, e->host, sizeof(e->host));
                e->port = r_u16(&r);
                e->flags = r_u8(&r);
            }
        } else if (out->u.account_reply.op <= NGM_ACCOUNT_REGISTER) {
            out->u.account_reply.account_id = r_u32(&r);
            r_str(&r, out->u.account_reply.account, sizeof(out->u.account_reply.account));
            r_str(&r, out->u.account_reply.message, sizeof(out->u.account_reply.message));
            n = r_u16(&r);
            if (n > NGM_MAX_TICKET_LEN) return NGM_ERR_COUNT;
            out->u.account_reply.ticket_len = (uint16_t)n;
            r_copy(&r, out->u.account_reply.ticket, n);
        } else {
            return NGM_ERR_TYPE;
        }
        break;
    default:
        return NGM_ERR_TYPE;
    }
    if (r.err) return r.err;
    if (r.pos != len) return NGM_ERR_TRAILING;
    return NGM_OK;
}

int ngm_decode_message(const uint8_t *buf, size_t len, ngm_message *out) {
    rd r = {buf, len, 0, 0};
    if (!buf || !out) return NGM_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->kind = r_u8(&r);
    switch (out->kind) {
    case NGM_MSG_PLAYER_LEFT:
        out->u.player_left.player_id = r_u16(&r);
        out->u.player_left.reason = r_u8(&r);
        break;
    case NGM_MSG_CHAT:
        out->u.chat.from = r_u16(&r);
        r_str(&r, out->u.chat.author, sizeof(out->u.chat.author));
        r_str(&r, out->u.chat.text, sizeof(out->u.chat.text));
        break;
    case NGM_MSG_EVENT:
        r_str(&r, out->u.event.name, sizeof(out->u.event.name));
        out->u.event.args_len = r_u16(&r);
        if (out->u.event.args_len > NGM_MAX_EVENT_ARGS) return NGM_ERR_COUNT;
        r_copy(&r, out->u.event.args, out->u.event.args_len);
        break;
    case NGM_MSG_SERVER_INFO:
        r_str(&r, out->u.server_info.description, sizeof(out->u.server_info.description));
        out->u.server_info.logo_size = r_u32(&r);
        r_copy(&r, out->u.server_info.logo_sha256, NGM_SHA256_LEN);
        break;
    case NGM_MSG_FILE_ENTRY:
        out->u.file_entry.file_id = r_u32(&r);
        out->u.file_entry.size = r_u32(&r);
        r_copy(&r, out->u.file_entry.sha256, NGM_SHA256_LEN);
        out->u.file_entry.kind = r_u8(&r);
        r_str(&r, out->u.file_entry.resource, sizeof(out->u.file_entry.resource));
        r_str(&r, out->u.file_entry.path, sizeof(out->u.file_entry.path));
        break;
    case NGM_MSG_FILES_END:
        out->u.files_end.count = r_u16(&r);
        out->u.files_end.total_size = r_u32(&r);
        break;
    case NGM_MSG_FILES_READY:
        out->u.files_ready.ok = r_u16(&r);
        out->u.files_ready.failed = r_u16(&r);
        break;
    case NGM_MSG_NOTICE:
        r_str(&r, out->u.notice.text, sizeof(out->u.notice.text));
        break;
    case NGM_MSG_AUTH_CHALLENGE:
        out->u.auth_challenge.flags = r_u8(&r);
        r_copy(&r, out->u.auth_challenge.salt, NGM_AUTH_SALT_LEN);
        r_copy(&r, out->u.auth_challenge.nonce, 32);
        break;
    case NGM_MSG_AUTH_RESULT:
        out->u.auth_result.status = r_u8(&r);
        out->u.auth_result.account_id = r_u32(&r);
        r_str(&r, out->u.auth_result.account, sizeof(out->u.auth_result.account));
        r_str(&r, out->u.auth_result.message, sizeof(out->u.auth_result.message));
        break;
    case NGM_MSG_CHARACTER_ASK:
        out->u.character_ask.status = r_u8(&r);
        r_str(&r, out->u.character_ask.text, sizeof(out->u.character_ask.text));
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

int ngm_account_name_is_valid(const char *n) {
    size_t i, len;
    if (!n) return 0;
    len = strlen(n);
    if (len < 3 || len > 24) return 0;
    for (i = 0; i < len; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return 1;
}

int ngm_character_part_is_valid(const char *p) {
    size_t i, len, chars = 0;
    int prev_letter = 0;
    if (!p) return 0;
    len = strlen(p);
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        int letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
        if (!letter && c != ' ' && c != '-' && c != '\'') return 0;
        if (i == 0 && !letter) return 0;
        if (!letter && !prev_letter) return 0; /* no "--" or "  " */
        if ((c & 0xC0) != 0x80) chars++;        /* count UTF-8 characters, not bytes */
        prev_letter = letter;
    }
    return chars >= 2 && chars <= 16 && prev_letter;
}

int ngm_chat_is_valid(const char *text) {
    size_t i, n;
    int non_space = 0;
    if (!text) return 0;
    n = strlen(text);
    if (n == 0 || n > NGM_MAX_STR) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x20 || c == 0x7f) return 0;
        if (c != ' ') non_space = 1;
    }
    return non_space;
}

static int ok_f(float v, float lim) { return isfinite(v) && fabsf(v) < lim; }

static int ok_pct(uint8_t v) { return v <= 100 || v == NGM_UNKNOWN_U8; }

int ngm_state_is_valid(const ngm_player_state *s) {
    int i;
    if (!s || !isfinite(s->heading) || !isfinite(s->pitch) || !isfinite(s->roll)) return 0;
    if (!isfinite(s->aim_pitch) || fabsf(s->aim_pitch) > 4.0f) return 0;
    if (!ok_pct(s->health) || !ok_pct(s->armour) || !ok_pct(s->vehicle_body) || !ok_pct(s->vehicle_engine)) return 0;
    for (i = 0; i < 3; i++)
        if (!ok_f(s->pos[i], 100000.0f) || !ok_f(s->vel[i], 1000.0f)) return 0;
    return 1;
}

void ngm_state_init(ngm_player_state *s) {
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->health = s->armour = s->vehicle_body = s->vehicle_engine = NGM_UNKNOWN_U8;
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
    case NGM_ERR_SHORT: return "packet too short";
    case NGM_ERR_MAGIC: return "not a NextGenM packet";
    case NGM_ERR_VERSION: return "protocol version mismatch";
    case NGM_ERR_TYPE: return "unknown packet type";
    case NGM_ERR_STRING: return "invalid text";
    case NGM_ERR_COUNT: return "too many entries";
    case NGM_ERR_TRAILING: return "trailing bytes";
    case NGM_ERR_SPACE: return "buffer too small";
    case NGM_ERR_ARG: return "invalid argument";
    case NGM_ERR_NET: return "network error";
    case NGM_ERR_RESOLVE: return "address not found";
    case NGM_ERR_STATE: return "wrong state";
    case NGM_ERR_UNIMPLEMENTED: return "not implemented yet";
    case NGM_ERR_FULL: return "queue full";
    case NGM_ERR_IO: return "file error";
    default: return "unknown error";
    }
}
