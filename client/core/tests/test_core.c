/* Unit tests for the C client core (no network needed). */
#include "ngm_crypto.h"
#include "ngm_menu.h"
#include "ngm_loco.h"
#include "ngm_drive.h"
#include "ngm_sha256.h"
#include "ngm_value.h"
#include "ngm_script.h"
#include <time.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void test_wire_layout(void) {
    /* Same bytes as protocol/src/lib.rs::wire_layout_is_stable */
    const uint8_t expect[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x01, 1, 4, 3, 2, 1, 0xDD, 0xCC, 0xBB, 0xAA, 2, 'a', 'b'};
    /* Vehicle block, same bytes as the Rust test: model, owner 7, seat -1, pitch 0.25, roll -0.5 */
    const uint8_t veh[] = {0x92, 0x70, 0x9F, 0x7E, 0xC3, 0xDB, 0x57, 0x1A, 7, 0, 0xFF,
                           0x00, 0x00, 0x80, 0x3E, 0x00, 0x00, 0x00, 0xBF};
    /* Protocol 5 tail: weapon, health 80, armour unknown, aim pitch -0.125, lights+engine, body 55, engine 100 */
    const uint8_t tail[] = {0x63, 0x92, 0x71, 0xA2, 80, 255, 0x00, 0x00, 0x00, 0xBE, 0x03, 55, 100};
    uint8_t buf[NGM_HELLO_MIN_LEN + 8], snap[128], share[32];
    ngm_player_state s;
    ngm_packet *p = (ngm_packet *)malloc(sizeof(*p));
    int n, i, zeros = 1;
    memset(share, 0x5A, sizeof(share));
    n = ngm_encode_hello(buf, sizeof(buf), NGM_PLATFORM_PS5, 0x01020304, 0xAABBCCDD, "ab", share);
    CHECK(n == NGM_HELLO_MIN_LEN);
    CHECK(memcmp(buf, expect, sizeof(expect)) == 0 && memcmp(buf + 16, share, 32) == 0);
    for (i = 48; i < n; i++) zeros &= buf[i] == 0;
    CHECK(zeros);
    ngm_state_init(&s);
    CHECK(s.health == NGM_UNKNOWN_U8 && s.vehicle_engine == NGM_UNKNOWN_U8 && ngm_state_is_valid(&s));
    s.pos[0] = 1; s.pos[1] = 2; s.pos[2] = 3; s.heading = 1.5f;
    s.vel[0] = 0.1f; s.vel[1] = 0.2f; s.vel[2] = 0.3f; s.flags = 3;
    s.vehicle_model = 0x1A57DBC37E9F7092ull; s.vehicle_owner = 7; s.seat = -1; s.pitch = 0.25f; s.roll = -0.5f;
    s.weapon = 0xA2719263u; s.health = 80; s.aim_pitch = -0.125f;
    s.vehicle_flags = NGM_VEH_ENGINE_ON | NGM_VEH_LIGHTS; s.vehicle_body = 55; s.vehicle_engine = 100;
    n = ngm_encode_state(buf, sizeof(buf), 1, 2, &s);
    CHECK(n == NGM_HEADER_LEN + 8 + NGM_PLAYER_STATE_WIRE_LEN);
    CHECK(memcmp(buf + n - sizeof(tail) - sizeof(veh), veh, sizeof(veh)) == 0);
    CHECK(memcmp(buf + n - sizeof(tail), tail, sizeof(tail)) == 0);
    s.health = 101;
    CHECK(!ngm_state_is_valid(&s));
    s.health = 80;
    s.aim_pitch = 5.0f;
    CHECK(!ngm_state_is_valid(&s));
    s.aim_pitch = -0.125f;
    /* The same state inside a SNAPSHOT decodes back to every field. */
    {
        const uint8_t head[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x11, 9, 0, 0, 0, 1, 5, 0};
        memcpy(snap, head, sizeof(head));
        memcpy(snap + sizeof(head), buf + NGM_HEADER_LEN + 8, NGM_PLAYER_STATE_WIRE_LEN);
        CHECK(ngm_decode(snap, sizeof(head) + NGM_PLAYER_STATE_WIRE_LEN, p, NULL) == NGM_OK);
        CHECK(p->u.snapshot.count == 1 && p->u.snapshot.entries[0].player_id == 5);
        CHECK(p->u.snapshot.entries[0].state.vehicle_model == 0x1A57DBC37E9F7092ull);
        CHECK(p->u.snapshot.entries[0].state.vehicle_owner == 7 && p->u.snapshot.entries[0].state.seat == -1);
        CHECK(p->u.snapshot.entries[0].state.pitch == 0.25f && p->u.snapshot.entries[0].state.roll == -0.5f);
        CHECK(p->u.snapshot.entries[0].state.weapon == 0xA2719263u && p->u.snapshot.entries[0].state.health == 80);
        CHECK(p->u.snapshot.entries[0].state.armour == 255 && p->u.snapshot.entries[0].state.aim_pitch == -0.125f);
        CHECK(p->u.snapshot.entries[0].state.vehicle_flags == 3 && p->u.snapshot.entries[0].state.vehicle_body == 55);
    }
    CHECK(ngm_encode_hello(buf, 5, NGM_PLATFORM_PS5, 0, 0, "ab", share) == NGM_ERR_SPACE);
    CHECK(ngm_encode_hello(buf, 100, NGM_PLATFORM_PS5, 0, 0, "ab", share) == NGM_ERR_SPACE);
    free(p);
}

static void test_decode(void) {
    /* WELCOME nonce=42 id=3 token=0xDEADBEEF tick=20 max=32 name="Test", key share 1s, server key 2s, confirm 3s */
    uint8_t welcome[23 + 32 + 32 + 16] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x02, 42, 0, 0, 0, 3, 0, 0xEF, 0xBE, 0xAD, 0xDE, 20, 0, 32, 0, 4, 'T', 'e', 's', 't'};
    ngm_packet *p = (ngm_packet *)malloc(sizeof(*p));
    uint8_t v = 0;
    size_t i;
    memset(welcome + 23, 1, 32);
    memset(welcome + 55, 2, 32);
    memset(welcome + 87, 3, 16);
    CHECK(ngm_decode(welcome, sizeof(welcome), p, NULL) == NGM_OK);
    CHECK(p->u.welcome.key_share[31] == 1 && p->u.welcome.server_key[0] == 2 && p->u.welcome.confirm[15] == 3);
    CHECK(p->type == NGM_PKT_WELCOME && p->u.welcome.client_nonce == 42 && p->u.welcome.player_id == 3);
    CHECK(p->u.welcome.session_token == 0xDEADBEEFu && p->u.welcome.tick_rate == 20);
    CHECK(strcmp(p->u.welcome.server_name, "Test") == 0);
    for (i = 0; i < sizeof(welcome); i++) CHECK(ngm_decode(welcome, i, p, NULL) < 0); /* truncation */
    {
        uint8_t longer[sizeof(welcome) + 1];
        memcpy(longer, welcome, sizeof(welcome));
        longer[sizeof(welcome)] = 0;
        CHECK(ngm_decode(longer, sizeof(longer), p, NULL) == NGM_ERR_TRAILING);
        longer[2] = 9;
        CHECK(ngm_decode(longer, sizeof(longer), p, &v) == NGM_ERR_VERSION && v == 9);
        longer[0] = 'X';
        CHECK(ngm_decode(longer, sizeof(longer), p, NULL) == NGM_ERR_MAGIC);
    }
    {
        /* SNAPSHOT with an absurd count must be rejected */
        const uint8_t snap[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x11, 0, 0, 0, 0, 200};
        CHECK(ngm_decode(snap, sizeof(snap), p, NULL) == NGM_ERR_COUNT);
        /* ROSTER name longer than 32 bytes (id 1, PS5, model, name) */
        uint8_t ro[64] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x12, 1, 1, 0, 1, 0x5D, 0xB7, 0x45, 0x15, 0xE4, 0xDA, 0xF1, 0xFB, 33};
        memset(ro + 17, 'x', 33);
        CHECK(ngm_decode(ro, 17 + 33, p, NULL) == NGM_ERR_STRING);
        ro[16] = 2;
        CHECK(ngm_decode(ro, 17 + 2, p, NULL) == NGM_OK && p->u.roster.entries[0].model == 0xFBF1DAE41545B75Dull);
    }
    free(p);
}

static void test_v3_packets(void) {
    /* Same bytes as protocol/src/tests.rs::wire_layout_is_stable */
    const uint8_t rel_chat[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x50, 4, 3, 2, 1, 6, 5, 0x02, 0, 0, 0, 2, 'h', 'i'};
    const uint8_t ack[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x51, 1, 0, 0, 0, 2, 0, 3, 0, 0, 0};
    uint8_t buf[NGM_MAX_PACKET], msg[64];
    ngm_packet *p = (ngm_packet *)malloc(sizeof(*p));
    ngm_message *m = (ngm_message *)malloc(sizeof(*m));
    int n = ngm_encode_msg_chat(msg, sizeof(msg), "hi");
    CHECK(n == 7);
    n = ngm_encode_rel(buf, sizeof(buf), 0x01020304, 0x0506, msg, (size_t)n);
    CHECK(n == (int)sizeof(rel_chat) && memcmp(buf, rel_chat, sizeof(rel_chat)) == 0);
    n = ngm_encode_ack(buf, sizeof(buf), 1, 2, 3);
    CHECK(n == (int)sizeof(ack) && memcmp(buf, ack, sizeof(ack)) == 0);

    /* a REL as the server sends it: keeps the message for in-order delivery */
    CHECK(ngm_decode(rel_chat, sizeof(rel_chat), p, NULL) == NGM_OK && p->type == NGM_PKT_REL);
    CHECK(p->u.rel.session_token == 0x01020304u && p->u.rel.seq == 0x0506 && p->u.rel.msg_len == 7);
    CHECK(ngm_decode_message(p->u.rel.msg, p->u.rel.msg_len, m) == NGM_OK && m->kind == NGM_MSG_CHAT);
    CHECK(strcmp(m->u.chat.text, "hi") == 0 && m->u.chat.from == 0);
    CHECK(ngm_decode(rel_chat, 10, p, NULL) < 0); /* no message */
    CHECK(ngm_decode_message(p->u.rel.msg, 6, m) < 0);

    /* FILE_ENTRY, CHUNK */
    {
        uint8_t fe[128] = {0x05, 3, 0, 0, 0, 99, 0, 0, 0};
        size_t k = 9;
        memset(fe + k, 9, 32);
        k += 32;
        fe[k++] = NGM_FILE_KIND_CLIENT_SCRIPT;
        fe[k++] = 4; memcpy(fe + k, "cars", 4); k += 4;
        fe[k++] = 5; memcpy(fe + k, "a.txt", 5); k += 5;
        CHECK(ngm_decode_message(fe, k, m) == NGM_OK && m->kind == NGM_MSG_FILE_ENTRY);
        CHECK(m->u.file_entry.file_id == 3 && m->u.file_entry.size == 99 && m->u.file_entry.sha256[31] == 9);
        CHECK(m->u.file_entry.kind == NGM_FILE_KIND_CLIENT_SCRIPT);
        CHECK(!strcmp(m->u.file_entry.resource, "cars") && !strcmp(m->u.file_entry.path, "a.txt"));
    }
    {
        const uint8_t ch[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x43, 2, 0, 0, 0, 0, 8, 0, 0, 0x88, 0x13, 0, 0, 3, 0, 1, 2, 3};
        CHECK(ngm_decode(ch, sizeof(ch), p, NULL) == NGM_OK && p->type == NGM_PKT_CHUNK);
        CHECK(p->u.chunk.file_id == 2 && p->u.chunk.offset == 2048 && p->u.chunk.total == 5000 && p->u.chunk.len == 3);
        CHECK(p->u.chunk.data[2] == 3);
    }
    /* FETCH: padded without a session, never larger than a packet */
    n = ngm_encode_fetch(buf, sizeof(buf), 0, NGM_LOGO_FILE_ID, 1024, 1, NGM_UNAUTH_FETCH_MIN_LEN);
    CHECK(n == NGM_UNAUTH_FETCH_MIN_LEN && buf[3] == NGM_PKT_FETCH && buf[12] == 0 && buf[13] == 4 && buf[16] == 1);
    CHECK(ngm_encode_fetch(buf, sizeof(buf), 5, 1, 0, 17, 0) == NGM_ERR_ARG);
    /* EVENT with arguments */
    {
        uint8_t args[64];
        ngm_args_writer w;
        ngm_args_begin(&w, args, sizeof(args));
        ngm_args_add_number(&w, 5);
        ngm_args_add_string(&w, "hi");
        ngm_args_add_bool(&w, 1);
        n = ngm_args_end(&w);
        {
            /* Same bytes as protocol/src/value.rs::wire_layout_is_stable */
            const uint8_t expect[] = {6, 3, 0, 3, 5, 0, 0, 0, 5, 2, 0, 'h', 'i', 2};
            CHECK(n == (int)sizeof(expect) && memcmp(args, expect, sizeof(expect)) == 0);
        }
        n = ngm_encode_msg_event(msg, sizeof(msg), "res:ev", args, (size_t)n);
        CHECK(n > 0 && ngm_decode_message(msg, (size_t)n, m) == NGM_OK && m->kind == NGM_MSG_EVENT);
        CHECK(!strcmp(m->u.event.name, "res:ev") && m->u.event.args_len == 14);
    }
    free(m);
    free(p);
}

static void test_values(void) {
    uint8_t buf[128];
    char s[32];
    double d;
    ngm_args a;
    ngm_args_writer w;
    int n;
    ngm_args_begin(&w, buf, sizeof(buf));
    ngm_args_add_number(&w, -2270.5);
    ngm_args_add_number(&w, 4);
    ngm_args_add_string(&w, "1A57DBC37E9F7092");
    ngm_args_add_nil(&w);
    ngm_args_add_string(&w, "12.5");
    n = ngm_args_end(&w);
    CHECK(n > 0);
    CHECK(ngm_args_open(&a, buf, (size_t)n) == 5);
    CHECK(ngm_args_number(&a, &d) == 0 && d == -2270.5);
    CHECK(ngm_args_string(&a, s, sizeof(s)) == 0 && strcmp(s, "4") == 0);
    CHECK(ngm_args_string(&a, s, sizeof(s)) == 0 && strcmp(s, "1A57DBC37E9F7092") == 0);
    CHECK(ngm_args_peek(&a) == NGM_VAL_NIL && ngm_args_skip(&a) == 0);
    CHECK(ngm_args_number(&a, &d) == 0 && d == 12.5);
    CHECK(ngm_args_peek(&a) == -1);
    CHECK(ngm_args_open(&a, buf, (size_t)n - 1) < 0); /* truncated */
    CHECK(ngm_args_open(&a, NULL, 0) == 0);
    {
        /* nested values are skipped, deep nesting refused */
        const uint8_t nested[] = {6, 2, 0, 7, 1, 0, 5, 1, 0, 'x', 6, 1, 0, 3, 1, 0, 0, 0, 3, 9, 0, 0, 0};
        uint8_t deep[80];
        int i;
        CHECK(ngm_args_open(&a, nested, sizeof(nested)) == 2);
        CHECK(ngm_args_skip(&a) == 0 && ngm_args_number(&a, &d) == 0 && d == 9);
        for (i = 0; i < 25; i++) { deep[3 * i] = 6; deep[3 * i + 1] = 1; deep[3 * i + 2] = 0; }
        CHECK(ngm_args_open(&a, deep, 75) < 0);
    }
}

static void test_sha256(void) {
    uint8_t d[32];
    char hex[65];
    ngm_sha256 s;
    static char big[1000001];
    ngm_sha256_digest("abc", 3, d);
    ngm_sha256_hex(d, hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    ngm_sha256_digest("", 0, d);
    ngm_sha256_hex(d, hex);
    CHECK(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    ngm_sha256_digest("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d);
    ngm_sha256_hex(d, hex);
    CHECK(strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
    /* HMAC (RFC 4231 #2), PBKDF2 and the account key/proof (same values in server/src/accounts.rs) */
    ngm_hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d);
    ngm_sha256_hex(d, hex);
    CHECK(strcmp(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843") == 0);
    ngm_pbkdf2_sha256("password", 8, "salt", 4, 1, d);
    ngm_sha256_hex(d, hex);
    CHECK(strcmp(hex, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b") == 0);
    ngm_pbkdf2_sha256("password", 8, "salt", 4, 4096, d);
    ngm_sha256_hex(d, hex);
    CHECK(strcmp(hex, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a") == 0);
    {
        uint8_t salt[21], msg[36];
        int i;
        for (i = 0; i < 16; i++) salt[i] = (uint8_t)(i + 1);
        memcpy(salt + 16, "benni", 5);
        ngm_pbkdf2_sha256("geheim-123", 10, salt, 21, NGM_AUTH_ITERATIONS, d);
        ngm_sha256_hex(d, hex);
        CHECK(strcmp(hex, "c5a607128d33bc5186d3cb4041027cfbe8dc2ff49304fa0efb1c5b59ceb67cd9") == 0);
        memset(msg, 9, 32);
        msg[32] = 77; msg[33] = 0; msg[34] = 0; msg[35] = 0;
        ngm_hmac_sha256(d, 32, msg, 36, d);
        ngm_sha256_hex(d, hex);
        CHECK(strcmp(hex, "4fe5d6458a8f76673daba56a6f6012ee0c206bbf7664513c37ba397b375a4dc3") == 0);
    }
    CHECK(ngm_account_name_is_valid("Benni_99") && !ngm_account_name_is_valid("ab") && !ngm_account_name_is_valid("a b c"));
    memset(big, 'a', 1000000);
    ngm_sha256_init(&s); /* in uneven pieces */
    ngm_sha256_update(&s, big, 1);
    ngm_sha256_update(&s, big, 63);
    ngm_sha256_update(&s, big, 999936);
    ngm_sha256_final(&s, d);
    ngm_sha256_hex(d, hex);
    CHECK(strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
}

/* ---- client scripts ---- */
static char g_sent_name[64], g_notice[128];
static uint8_t g_sent_args[NGM_MAX_EVENT_ARGS];
static size_t g_sent_len;
static int g_sent_count, g_teleports;
static float g_tp[3];

static int fs_send(void *u, const char *name, const uint8_t *args, size_t len) {
    (void)u;
    snprintf(g_sent_name, sizeof(g_sent_name), "%s", name);
    memcpy(g_sent_args, args, len);
    g_sent_len = len;
    g_sent_count++;
    return 0;
}
static int fs_path(void *u, const char *res, const char *path, char *out, size_t cap) {
    (void)u;
    if (strcmp(res, "demo") || strcmp(path, "data/spawn.json")) return -1;
    snprintf(out, cap, "ngm_test_asset.json");
    return 0;
}
static uint16_t fs_id(void *u) { (void)u; return 7; }
static int fs_local(void *u, ngm_player_state *s) {
    (void)u;
    memset(s, 0, sizeof(*s));
    s->pos[0] = 10; s->pos[1] = 20; s->pos[2] = 30;
    return 1;
}
static int fs_teleport(void *u, const float pos[3], float h) {
    (void)u; (void)h;
    memcpy(g_tp, pos, sizeof(g_tp));
    g_teleports++;
    return 0;
}
static void fs_notify(void *u, const char *m) { (void)u; snprintf(g_notice, sizeof(g_notice), "%s", m); }
static int g_chat_sent;
static char g_chat_text[128];
static int fs_chat(void *u, const char *t) { (void)u; g_chat_sent++; snprintf(g_chat_text, sizeof(g_chat_text), "%s", t); return 0; }

static int fs_state(void *u, uint16_t id, ngm_player_state *out) {
    (void)u;
    if (id != 4) return 0;
    ngm_state_init(out);
    out->health = 0;
    out->weapon = 0xA2719263u;
    out->flags = NGM_FLAG_AIMING | NGM_FLAG_IN_VEHICLE;
    out->vehicle_flags = NGM_VEH_SIREN;
    out->vehicle_body = 40;
    return 1;
}

static void test_client_scripts(void) {
    ngm_game_api game;
    ngm_script_env env;
    ngm_script *s;
    uint8_t args[64];
    ngm_args_writer w;
    ngm_args a;
    char text[64];
    double d;
    int n;
    FILE *f = fopen("ngm_test_asset.json", "wb");
    const char *code =
        "local spawns = json.decode(LoadResourceFile('demo', 'data/spawn.json'))\n"
        "RegisterNetEvent('demo:go', function(i)\n"
        "  local p = spawns[i]\n"
        "  SetEntityCoords(PlayerPedId(), p.x, p.y, p.z)\n"
        "  TriggerEvent('demo:local', i)\n"
        "end)\n"
        "AddEventHandler('demo:local', function(i)\n"
        "  local c = GetEntityCoords(PlayerPedId())\n"
        "  TriggerServerEvent('demo:arrived', i, GetPlayerServerId(PlayerId()), c.x, { tag = 'ok' })\n"
        "end)\n"
        "AddEventHandler('demo:notNet', function() ShowNotification('should not run') end)\n"
        "AddEventHandler('onClientResourceStart', function(r) ShowNotification('started ' .. r) end)\n"
        "CreateThread(function() Wait(100) ShowNotification(json.encode({ a = { 1, 2 } }) .. tostring(io) .. tostring(os)) end)\n"
        "RegisterCommand('where', function(_, args, raw) ShowNotification(raw .. '|' .. #args .. '|' .. args[2]) ExecuteCommand('hello server') end)\n";
    if (f) { fputs("[{\"x\": 1.5, \"y\": 2, \"z\": 3}, {\"x\": -2270, \"y\": -5709, \"z\": 4.5}]", f); fclose(f); }
    memset(&game, 0, sizeof(game));
    game.get_local_state = fs_local;
    game.teleport = fs_teleport;
    game.notify = fs_notify;
    memset(&env, 0, sizeof(env));
    env.send_event = fs_send;
    env.file_path = fs_path;
    env.server_id = fs_id;
    env.send_chat = fs_chat;
    env.player_state = fs_state;
    s = ngm_script_create(&game, &env);
    CHECK(s != NULL);
    CHECK(ngm_script_load(s, "demo", "client.lua", code, strlen(code)) == NGM_OK);
    CHECK(ngm_script_load(s, "broken", "c.lua", "this is not lua", 15) < 0);
    CHECK(ngm_script_resources(s) == 2);
    ngm_script_started(s);
    CHECK(strcmp(g_notice, "started broken") == 0 || strcmp(g_notice, "started demo") == 0);

    /* a server event a script registered: uses the downloaded asset */
    ngm_args_begin(&w, args, sizeof(args));
    ngm_args_add_number(&w, 2);
    n = ngm_args_end(&w);
    CHECK(ngm_script_server_event(s, "demo:go", args, (size_t)n) == 1);
    CHECK(g_teleports == 1 && g_tp[0] == -2270.0f && g_tp[2] == 4.5f);
    /* ... which triggered a local event, which sent a server event */
    CHECK(g_sent_count == 1 && strcmp(g_sent_name, "demo:arrived") == 0);
    CHECK(ngm_args_open(&a, g_sent_args, g_sent_len) == 4);
    CHECK(ngm_args_number(&a, &d) == 0 && d == 2);
    CHECK(ngm_args_number(&a, &d) == 0 && d == 7);
    CHECK(ngm_args_number(&a, &d) == 0 && d == 10);
    CHECK(ngm_args_peek(&a) == NGM_VAL_MAP);
    /* not registered with RegisterNetEvent: the server cannot trigger it */
    g_notice[0] = 0;
    CHECK(ngm_script_server_event(s, "demo:notNet", NULL, 0) == 0 && g_notice[0] == 0);
    /* threads, json, and no io/os in the sandbox */
    ngm_script_tick(s, 1000);
    ngm_script_tick(s, 1050);
    CHECK(g_notice[0] == 0);
    ngm_script_tick(s, 1100);
    CHECK(strcmp(g_notice, "{\"a\":[1,2]}nilnil") == 0);
    /* an endless loop is stopped, and the host keeps working */
    {
        const char *loop = "RegisterNetEvent('spin', function() while true do end end)";
        clock_t t0 = clock();
        CHECK(ngm_script_load(s, "spin", "c.lua", loop, strlen(loop)) == NGM_OK);
        ngm_script_server_event(s, "spin", NULL, 0);
        CHECK((clock() - t0) / CLOCKS_PER_SEC < 6);
        CHECK(ngm_script_server_event(s, "demo:go", args, (size_t)n) == 1 && g_teleports == 2);
    }
    /* ... also when the loop catches the stop with pcall */
    {
        const char *loop = "RegisterNetEvent('spin2', function() while true do pcall(function() while true do end end) end end)";
        clock_t t0 = clock();
        CHECK(ngm_script_load(s, "spin2", "c.lua", loop, strlen(loop)) == NGM_OK);
        ngm_script_server_event(s, "spin2", NULL, 0);
        CHECK((clock() - t0) / CLOCKS_PER_SEC < 6);
    }
    /* client commands run locally; unknown ones belong to the server */
    g_sent_count = 0;
    CHECK(ngm_script_command(s, "Where a b") == 1);
    CHECK(strcmp(g_notice, "Where a b|2|b") == 0);
    CHECK(g_chat_sent == 1 && strcmp(g_chat_text, "/hello server") == 0);
    CHECK(ngm_script_command(s, "kick 3") == 0);
    /* sync values of other players (protocol 5) */
    {
        const char *sync =
            "RegisterCommand('who', function()\n"
            "  local v = GetPlayerVehicleState(4)\n"
            "  ShowNotification(table.concat({ tostring(GetPlayerHealth(4)), tostring(GetPlayerArmour(4)),\n"
            "    GetPlayerWeapon(4), tostring(IsPlayerAiming(4)), tostring(IsPlayerDead(4)), tostring(IsPlayerJumping(4)),\n"
            "    tostring(v.siren), tostring(v.lights), tostring(v.bodyHealth), tostring(v.engineHealth),\n"
            "    tostring(GetPlayerHealth(5)), tostring(GetPlayerVehicleState(5)) }, ' '))\n"
            "end)";
        CHECK(ngm_script_load(s, "sync", "c.lua", sync, strlen(sync)) == NGM_OK);
        CHECK(ngm_script_command(s, "who") == 1);
        CHECK(strcmp(g_notice, "0 nil 0xA2719263 true true false true false 40 nil nil nil") == 0);
    }
    /* binary chunks are refused */
    CHECK(ngm_script_load(s, "bin", "c.lua", "\x1bLua", 4) < 0);
    {
        const char *dump = "RegisterCommand('bc', function()\n"
                           "  local f, err = load(string.dump(function() return 1 end))\n"
                           "  ShowNotification(tostring(f) .. ' ' .. tostring(err ~= nil))\n"
                           "end)";
        CHECK(ngm_script_load(s, "bc", "c.lua", dump, strlen(dump)) == NGM_OK);
        CHECK(ngm_script_command(s, "bc") == 1 && strcmp(g_notice, "nil true") == 0);
    }
    (void)text;
    ngm_script_destroy(s);
    remove("ngm_test_asset.json");
}

static void test_validation(void) {
    ngm_player_state s;
    memset(&s, 0, sizeof(s));
    CHECK(ngm_name_is_valid("Lucia"));
    CHECK(!ngm_name_is_valid(""));
    CHECK(!ngm_name_is_valid("   "));
    CHECK(!ngm_name_is_valid("a\tb"));
    CHECK(!ngm_name_is_valid("123456789012345678901234567890123"));
    CHECK(ngm_chat_is_valid("Hallo"));
    CHECK(!ngm_chat_is_valid(" "));
    CHECK(!ngm_chat_is_valid("a\nb"));
    CHECK(ngm_state_is_valid(&s));
    s.pos[0] = NAN;
    CHECK(!ngm_state_is_valid(&s));
    s.pos[0] = 200000.0f;
    CHECK(!ngm_state_is_valid(&s));
}

static void test_parse_address(void) {
    char host[256];
    uint16_t port;
    CHECK(ngm_parse_address("play.example.com", host, sizeof(host), &port) == NGM_OK && strcmp(host, "play.example.com") == 0 && port == NGM_DEFAULT_PORT);
    CHECK(ngm_parse_address("  203.0.113.5:30000 ", host, sizeof(host), &port) == NGM_OK && strcmp(host, "203.0.113.5") == 0 && port == 30000);
    CHECK(ngm_parse_address("Server.Example.COM:1", host, sizeof(host), &port) == NGM_OK && strcmp(host, "server.example.com") == 0 && port == 1);
    CHECK(ngm_parse_address("[::1]:27451", host, sizeof(host), &port) == NGM_OK && strcmp(host, "::1") == 0 && port == 27451);
    CHECK(ngm_parse_address("2001:db8::1", host, sizeof(host), &port) == NGM_OK && port == NGM_DEFAULT_PORT);
    CHECK(ngm_parse_address("", host, sizeof(host), &port) != NGM_OK);
    CHECK(ngm_parse_address("host:0", host, sizeof(host), &port) != NGM_OK);
    CHECK(ngm_parse_address("host:70000", host, sizeof(host), &port) != NGM_OK);
    CHECK(ngm_parse_address("host:12a", host, sizeof(host), &port) != NGM_OK);
    CHECK(ngm_parse_address("bad host", host, sizeof(host), &port) != NGM_OK);
    CHECK(ngm_parse_address("evil/../x", host, sizeof(host), &port) != NGM_OK);
    CHECK(ngm_parse_address("[::1", host, sizeof(host), &port) != NGM_OK);
    CHECK(ngm_parse_address("-host", host, sizeof(host), &port) != NGM_OK);
}

static void test_serverlist_persistence(void) {
    static ngm_server_list a, b;
    const char *path = "ngm_test_servers.txt";
    ngm_serverlist_init(&a);
    CHECK(ngm_serverlist_add(&a, "one.example.com") == 0);
    CHECK(ngm_serverlist_add(&a, "10.0.0.2:30000") == 1);
    CHECK(ngm_serverlist_add(&a, "ONE.example.com:27450") == 0); /* duplicate */
    CHECK(ngm_serverlist_add(&a, "[::1]:5") == 2);
    CHECK(ngm_serverlist_add(&a, "bad host") < 0);
    CHECK(a.count == 3);
    CHECK(ngm_serverlist_save(&a, path) == NGM_OK);
    ngm_serverlist_init(&b);
    CHECK(ngm_serverlist_load(&b, path) == NGM_OK);
    CHECK(b.count == 3);
    CHECK(strcmp(b.entries[2].host, "::1") == 0 && b.entries[2].port == 5);
    CHECK(ngm_serverlist_remove(&b, 0) == NGM_OK && b.count == 2 && strcmp(b.entries[0].host, "10.0.0.2") == 0);
    CHECK(ngm_serverlist_remove(&b, 5) != NGM_OK);
    remove(path);
    ngm_serverlist_init(&b);
    CHECK(ngm_serverlist_load(&b, "does-not-exist.txt") == NGM_OK && b.count == 0);
}

static int fake_state(void *u, ngm_player_state *s) { (void)u; memset(s, 0, sizeof(*s)); return 1; }

static void test_menu_flow(void) {
    const char *path = "ngm_test_menu.txt";
    ngm_game_api api;
    ngm_client_config cfg;
    ngm_client *c;
    ngm_menu *m;
    ngm_menu_view v;
    remove(path);
    memset(&api, 0, sizeof(api));
    api.get_local_state = fake_state;
    memset(&cfg, 0, sizeof(cfg));
    cfg.platform = NGM_PLATFORM_PS5;
    snprintf(cfg.name, sizeof(cfg.name), "Tester");
    snprintf(cfg.central_address, sizeof(cfg.central_address), "off"); /* central: test_central_menu */
    CHECK(ngm_client_create(&cfg, NULL) == NULL);
    c = ngm_client_create(&cfg, &api);
    CHECK(c != NULL);
    m = ngm_menu_create(c, path);
    CHECK(m != NULL);

    ngm_menu_view_get(m, &v);
    CHECK(!v.visible);
    ngm_menu_open(m, 1000);
    ngm_menu_view_get(m, &v);
    CHECK(v.visible && v.count == 2 && v.selected == 0); /* "+ Add server", "Back" */

    ngm_menu_input(m, NGM_IN_ACCEPT, 1000);
    ngm_menu_view_get(m, &v);
    CHECK(v.wants_text);
    ngm_menu_text(m, "not a host!", 1000);
    ngm_menu_view_get(m, &v);
    CHECK(!v.wants_text && v.count == 2 && strstr(v.status, "Invalid address") != NULL);

    ngm_menu_input(m, NGM_IN_ACCEPT, 1000);
    ngm_menu_text(m, "127.0.0.1:1", 1000);
    ngm_menu_view_get(m, &v);
    CHECK(v.count == 3 && v.selected == 1);
    CHECK(ngm_menu_servers(m)->count == 1);

    /* Up from the first entry wraps to "Back", which closes the menu. */
    ngm_menu_input(m, NGM_IN_UP, 1000);
    ngm_menu_input(m, NGM_IN_UP, 1000);
    ngm_menu_input(m, NGM_IN_ACCEPT, 1000);
    CHECK(ngm_menu_screen_get(m) == NGM_SCREEN_CLOSED);

    /* The list survives a restart */
    ngm_menu_destroy(m);
    m = ngm_menu_create(c, path);
    CHECK(ngm_menu_servers(m)->count == 1);
    ngm_menu_open(m, 2000);
    ngm_menu_input(m, NGM_IN_DOWN, 2000);
    ngm_menu_input(m, NGM_IN_SECONDARY, 2000);
    CHECK(ngm_menu_servers(m)->count == 0);

    /* keepalive: no effect without a connection, and NULL-safe */
    ngm_client_keepalive(NULL, 5000);
    ngm_client_keepalive(c, 5000);
    CHECK(ngm_client_state(c) == NGM_CONN_DISCONNECTED);

    ngm_menu_destroy(m);
    ngm_client_destroy(c);
    remove(path);
}

static void test_drive(void) {
    ngm_player_state s;
    ngm_drive_cmd c;
    float car[3] = {0, 0, 0};
    memset(&s, 0, sizeof(s));
    s.flags = NGM_FLAG_IN_VEHICLE;
    s.vehicle_model = 1;
    s.heading = 0.5f; s.pitch = 0.1f; s.roll = -0.2f;
    /* parked and in place: nothing to do */
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_NONE);
    /* moving, in place: same velocity, rotation follows */
    s.vel[0] = 10;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_PUSH);
    CHECK(c.vel[0] == 10 && c.vel[1] == 0 && c.heading == 0.5f && c.pitch == 0.1f && c.roll == -0.2f);
    /* 1 m behind: pulled forward by NGM_DRIVE_PULL */
    s.pos[0] = 1;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_PUSH && fabsf(c.vel[0] - (10 + NGM_DRIVE_PULL)) < 1e-4f);
    /* the pull is capped */
    s.pos[0] = 5.9f;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_PUSH && fabsf(c.vel[0] - (10 + NGM_DRIVE_MAX_PULL)) < 1e-3f);
    /* dead reckoning: 0.3 s old at 10 m/s puts the target 3 m ahead */
    s.pos[0] = 0;
    CHECK(ngm_drive_step(car, &s, 0.3f, &c) == NGM_DRIVE_PUSH && fabsf(c.vel[0] - (10 + 3 * NGM_DRIVE_PULL)) < 1e-3f);
    /* age is capped: 10 s old is treated as NGM_DRIVE_MAX_AGE_S */
    CHECK(ngm_drive_step(car, &s, 10.0f, &c) == NGM_DRIVE_PUSH && fabsf(c.vel[0] - (10 + 5 * NGM_DRIVE_PULL * 0.8f)) < 1e-3f);
    /* far off: snap to the target (at 10 m/s the limit is 7.5 m) */
    s.pos[1] = 7;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_PUSH);
    s.pos[1] = 8;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_SNAP && c.pos[1] == 8 && c.vel[0] == 10);
    /* fast: 20 m behind at 30 m/s is pulled, 25 m is placed */
    s.vel[0] = 30; s.pos[1] = 0; s.pos[0] = 20;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_PUSH);
    s.pos[0] = 25;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_SNAP);
    s.vel[0] = 10; s.pos[0] = 0;
    /* parked but displaced: pulled back */
    s.vel[0] = 0; s.pos[1] = 0; s.pos[0] = 1;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_PUSH && c.vel[0] > 0);
    /* bad input */
    s.pitch = NAN;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_NONE);
    s.pitch = 0; car[2] = NAN;
    CHECK(ngm_drive_step(car, &s, 0, &c) == NGM_DRIVE_NONE);
    CHECK(ngm_drive_step(NULL, &s, 0, &c) == NGM_DRIVE_NONE && ngm_drive_step(car, NULL, 0, &c) == NGM_DRIVE_NONE);
}

static void test_loco(void) {
    ngm_loco l;
    ngm_loco_cmd c;
    ngm_player_state s;
    float ped[3] = {0, 0, 0};
    memset(&s, 0, sizeof(s));

    CHECK(ngm_loco_blend(0.0f) == 0.0f);
    CHECK(fabsf(ngm_loco_blend(NGM_LOCO_WALK_SPEED) - 1.0f) < 1e-5f);
    CHECK(fabsf(ngm_loco_blend(NGM_LOCO_RUN_SPEED) - 2.0f) < 1e-5f);
    CHECK(ngm_loco_blend(100.0f) == 3.0f);
    CHECK(ngm_loco_blend(3.2f) > 1.0f && ngm_loco_blend(3.2f) < 2.0f);

    /* standing next to the character, same heading: nothing to do */
    ngm_loco_reset(&l);
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 1000, &c) == NGM_LOCO_NONE);

    /* far away: snap to the player */
    s.pos[0] = 20.0f;
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 1000, &c) == NGM_LOCO_SNAP && c.target[0] == 20.0f);

    /* walking +x at 1.4 m/s: order aimed ahead, blend at least 1 */
    s.pos[0] = 1.0f;
    s.vel[0] = 1.4f;
    ngm_loco_reset(&l);
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 1000, &c) == NGM_LOCO_WALK);
    CHECK(c.target[0] > 1.0f && c.blend >= 1.0f && c.blend < 1.5f);
    /* same aim point soon after: no new order (no task spam) */
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 1050, &c) == NGM_LOCO_NONE);
    /* aim moved 2 m, but only 50 ms later: still wait */
    s.pos[0] = 3.0f;
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 1050, &c) == NGM_LOCO_NONE);
    /* after the minimum interval: renew */
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 1200, &c) == NGM_LOCO_WALK);
    /* refreshed at least once a second even without change */
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 2300, &c) == NGM_LOCO_WALK);

    /* dead reckoning: a 400 ms old sample is carried forward */
    ngm_loco_reset(&l);
    s.pos[0] = 0.0f;
    s.vel[0] = 2.0f;
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 400, 5000, &c) == NGM_LOCO_WALK);
    CHECK(fabsf(c.target[0] - (0.8f + 0.5f)) < 1e-4f);

    /* stopped 2 m away: walk there once, then wait */
    s.vel[0] = 0.0f;
    s.pos[0] = 2.0f;
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 6000, &c) == NGM_LOCO_WALK && c.blend == 1.0f);
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 6100, &c) == NGM_LOCO_NONE);

    /* standing on the spot, facing elsewhere: turn once */
    ngm_loco_reset(&l);
    s.pos[0] = 0.0f;
    s.heading = 1.5f;
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 7000, &c) == NGM_LOCO_TURN && c.heading == 1.5f);
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 7100, &c) == NGM_LOCO_NONE);
    /* angles wrap: -3.1 and 3.1 are close */
    s.heading = 3.1f;
    ngm_loco_reset(&l);
    CHECK(ngm_loco_step(&l, ped, -3.1f, &s, 0, 8000, &c) == NGM_LOCO_NONE);

    /* stuck: 3 m off and not moving for 2 s while the player walks: snap */
    ngm_loco_reset(&l);
    s.heading = 0.0f;
    s.pos[0] = 3.0f;
    s.pos[1] = 0.0f;
    s.vel[0] = 0.0f;
    s.vel[1] = 1.4f;
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 10000, &c) == NGM_LOCO_WALK);
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 11000, &c) != NGM_LOCO_SNAP);
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 12100, &c) == NGM_LOCO_SNAP);
    /* but a character that makes progress is left to walk */
    ngm_loco_reset(&l);
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 20000, &c) == NGM_LOCO_WALK);
    {
        float moved[3] = {1.0f, 0.0f, 0.0f};
        CHECK(ngm_loco_step(&l, moved, 0.0f, &s, 0, 22100, &c) != NGM_LOCO_SNAP);
    }

    /* broken input is ignored */
    s.pos[1] = NAN;
    CHECK(ngm_loco_step(&l, ped, 0.0f, &s, 0, 9000, &c) == NGM_LOCO_NONE);
}

static void hex(uint8_t *out, const char *h) {
    size_t i;
    for (i = 0; h[2 * i]; i++) {
        unsigned v;
        sscanf(h + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static void test_crypto(void) {
    /* RFC 7748 section 6.1 */
    uint8_t a[32], apub[32], b[32], bpub[32], s1[32], s2[32], want[32];
    hex(a, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    hex(b, "5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
    ngm_x25519_base(apub, a);
    ngm_x25519_base(bpub, b);
    hex(want, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    CHECK(memcmp(apub, want, 32) == 0);
    hex(want, "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    CHECK(memcmp(bpub, want, 32) == 0);
    ngm_x25519(s1, a, bpub);
    ngm_x25519(s2, b, apub);
    hex(want, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    CHECK(memcmp(s1, want, 32) == 0 && memcmp(s2, want, 32) == 0);

    /* RFC 8439 section 2.8.2 */
    {
        static const char pt[] = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
        uint8_t key[32], nonce[12], aad[12], out[sizeof(pt) - 1 + 16], back[sizeof(pt)], exp[sizeof(pt) - 1 + 16];
        size_t n = sizeof(pt) - 1, i;
        for (i = 0; i < 32; i++) key[i] = (uint8_t)(0x80 + i);
        hex(nonce, "070000004041424344454647");
        hex(aad, "50515253c0c1c2c3c4c5c6c7");
        hex(exp, "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d26586cec64b61161ae10b594f09e26a7e902ecbd0600691");
        ngm_aead_seal(out, key, nonce, aad, sizeof(aad), (const uint8_t *)pt, n);
        CHECK(memcmp(out, exp, sizeof(exp)) == 0);
        CHECK(ngm_aead_open(back, key, nonce, aad, sizeof(aad), out, sizeof(out)) == 0);
        CHECK(memcmp(back, pt, n) == 0);
        out[5] ^= 1; /* any flipped bit fails */
        CHECK(ngm_aead_open(back, key, nonce, aad, sizeof(aad), out, sizeof(out)) == -1);
        out[5] ^= 1;
        aad[0] ^= 1;
        CHECK(ngm_aead_open(back, key, nonce, aad, sizeof(aad), out, sizeof(out)) == -1);
        CHECK(ngm_aead_open(back, key, nonce, aad, sizeof(aad), out, 15) == -1);
    }
    /* Session: same keys and bytes as protocol/src/secure.rs (shared_session) */
    {
        uint8_t lt[32], ot[32], cs[32], share[32], skey[32], confirm[16], c2s[32], s2c[32], sealed[64], back[16];
        uint8_t want_c2s[32], want_sealed[41];
        uint64_t ctr = 0;
        static const uint8_t inner[] = {'N', 'G', 5, 0x20, 'h', 'e', 'l', 'l', 'o'};
        memset(lt, 0x11, 32); memset(ot, 0x22, 32); memset(cs, 0x33, 32);
        ngm_x25519_base(share, ot);
        ngm_x25519_base(skey, lt);
        hex(confirm, "f7d860e75eb74af6790b9df92adf4f26");
        hex(want_c2s, "6172fb7d28f29cb952d8aad48d1f01e8c2ce4bd5f262213a5b4469d30612ca96");
        hex(want_sealed, "4e470660040302010700000000000000d5ff62e4060bff53436b124bc868af66f464f8aa54a85a4a99");
        CHECK(ngm_session_keys(cs, share, skey, 0x01020304, confirm, c2s, s2c) == 0);
        CHECK(memcmp(c2s, want_c2s, 32) == 0);
        ngm_session_seal(sealed, c2s, 0, 0x01020304, 7, inner, sizeof(inner));
        CHECK(memcmp(sealed, want_sealed, sizeof(want_sealed)) == 0);
        CHECK(ngm_session_open(back, c2s, 0, sealed, sizeof(want_sealed), &ctr) == (int)sizeof(inner) && ctr == 7);
        CHECK(memcmp(back, inner, sizeof(inner)) == 0);
        CHECK(ngm_session_open(back, c2s, 1, sealed, sizeof(want_sealed), &ctr) == -1); /* wrong direction */
        confirm[0] ^= 1;
        CHECK(ngm_session_keys(cs, share, skey, 0x01020304, confirm, c2s, s2c) == -1);
        memset(share, 0, 32);
        CHECK(ngm_session_keys(cs, share, skey, 0x01020304, confirm, c2s, s2c) == -1);
        {
            char fp[40];
            ngm_key_fingerprint(skey, fp);
            CHECK(strlen(fp) == 39 && fp[4] == ':' && fp[34] == ':');
        }
    }
    CHECK(ngm_random(s1, 32) == 0 && ngm_random(s2, 32) == 0 && memcmp(s1, s2, 32) != 0);
}

/* Protocol 6: central accounts, tickets, character names (same bytes as protocol/src/tests.rs). */
static void test_central_protocol(void) {
    uint8_t buf[NGM_MAX_PACKET], key[32], holder[32], proof[32], msg[36];
    ngm_packet *p = (ngm_packet *)malloc(sizeof(ngm_packet));
    ngm_message mm;
    int n;
    {
        const uint8_t want[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x70, 1, 2, 3, 4, NGM_ACCOUNT_LIST, 2, 1};
        n = ngm_encode_account_list(buf, sizeof(buf), 0x04030201, 0x0102);
        CHECK(n == (int)sizeof(want) && memcmp(buf, want, sizeof(want)) == 0);
    }
    memset(key, 1, 32);
    memset(holder, 2, 32);
    n = ngm_encode_account_login(buf, sizeof(buf), 9, NGM_ACCOUNT_REGISTER, "Benni", key, holder);
    CHECK(n == 4 + 4 + 1 + 6 + 64 && buf[3] == NGM_PKT_ACCOUNT && buf[8] == NGM_ACCOUNT_REGISTER && buf[9] == 5);
    CHECK(ngm_encode_account_login(buf, sizeof(buf), 9, NGM_ACCOUNT_LIST, "Benni", key, holder) == NGM_ERR_ARG);
    {   /* ACCOUNT_REPLY: login with a 3-byte ticket, then a list page */
        const uint8_t login[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x71, 9, 0, 0, 0, NGM_ACCOUNT_LOGIN, 0, 4, 0, 0, 0,
                                 2, 'B', 'e', 2, 'h', 'i', 3, 0, 7, 8, 9};
        const uint8_t list[] = {'N', 'G', NGM_PROTOCOL_VERSION, 0x71, 1, 0, 0, 0, NGM_ACCOUNT_LIST, 0, 5, 0, 1,
                                1, 'A', 3, 'a', '.', 'b', 0x3A, 0x6B, 1};
        CHECK(p && ngm_decode(login, sizeof(login), p, NULL) == NGM_OK && p->type == NGM_PKT_ACCOUNT_REPLY);
        CHECK(p->u.account_reply.request_id == 9 && p->u.account_reply.account_id == 4 &&
              strcmp(p->u.account_reply.account, "Be") == 0 && p->u.account_reply.ticket_len == 3 && p->u.account_reply.ticket[2] == 9);
        CHECK(ngm_decode(list, sizeof(list), p, NULL) == NGM_OK && p->u.account_reply.total == 5 && p->u.account_reply.count == 1);
        CHECK(strcmp(p->u.account_reply.entries[0].host, "a.b") == 0 && p->u.account_reply.entries[0].port == 27450 &&
              p->u.account_reply.entries[0].flags == NGM_SERVER_FLAG_MODDED);
        CHECK(ngm_decode(list, sizeof(list) - 1, p, NULL) != NGM_OK);
    }
    free(p);
    {   /* messages */
        const uint8_t ask[] = {NGM_MSG_CHARACTER_ASK, NGM_CHARACTER_TAKEN, 2, 'n', 'o'};
        CHECK(ngm_decode_message(ask, sizeof(ask), &mm) == NGM_OK && mm.u.character_ask.status == NGM_CHARACTER_TAKEN &&
              strcmp(mm.u.character_ask.text, "no") == 0);
        n = ngm_encode_msg_character(buf, sizeof(buf), "Lucia", "Caminos");
        CHECK(n == 1 + 6 + 8 && buf[0] == NGM_MSG_CHARACTER && buf[1] == 5);
        memset(proof, 6, 32);
        n = ngm_encode_msg_auth_ticket(buf, sizeof(buf), key, 3, proof);
        CHECK(n == 1 + 2 + 3 + 32 && buf[0] == NGM_MSG_AUTH_TICKET && buf[1] == 3 && buf[2] == 0);
        CHECK(ngm_encode_msg_auth_ticket(buf, sizeof(buf), key, 0, proof) == NGM_ERR_ARG);
    }
    {   /* ticket proof = HMAC(shared, nonce || token LE), same vector as protocol/src/ticket.rs */
        uint8_t shared[32], want[32];
        memset(shared, 3, 32);
        memset(msg, 4, 32);
        msg[32] = 4; msg[33] = 3; msg[34] = 2; msg[35] = 1;
        ngm_hmac_sha256(shared, 32, msg, 36, proof);
        hex(want, "4cfd1cdce3733ea8c6c1e5a622d761adacbbbc7bb731f53e589ae727cbbbd52d");
        CHECK(memcmp(proof, want, 32) == 0);
    }
    /* character names: same cases as the Rust test */
    CHECK(ngm_character_part_is_valid("Lucia") && ngm_character_part_is_valid("Jean-Luc") && ngm_character_part_is_valid("O'Neil"));
    CHECK(ngm_character_part_is_valid("Mary Ann") && ngm_character_part_is_valid("M\xc3\xbcller") && ngm_character_part_is_valid("Jo"));
    CHECK(!ngm_character_part_is_valid("") && !ngm_character_part_is_valid("J") && !ngm_character_part_is_valid("Lucia1"));
    CHECK(!ngm_character_part_is_valid("-Lu") && !ngm_character_part_is_valid("Lu-") && !ngm_character_part_is_valid("Mary  Ann"));
    CHECK(!ngm_character_part_is_valid("a--b") && !ngm_character_part_is_valid("Abcdefghijklmnopq") && !ngm_character_part_is_valid("Lu_cia"));
}

/* Official servers, the saved central login and the LOGIN screen (no server needed). */
static void test_central_menu(void) {
    const char *path = "ngm_test_central_servers.txt", *login = "ngm_test_central.txt";
    ngm_game_api api;
    ngm_client_config cfg;
    ngm_client *c;
    ngm_menu *m;
    ngm_menu_view v;
    ngm_central *z;
    ngm_server_list l;
    ngm_listed_server off[2];
    ngm_join_request jr;
    const uint8_t *t = NULL;
    uint8_t secret[32];
    FILE *f;
    remove(path);
    remove(login);

    /* official entries: shown, never saved, a saved server stays the player's */
    ngm_serverlist_init(&l);
    CHECK(ngm_serverlist_add(&l, "mine.example:1") == 0);
    memset(off, 0, sizeof(off));
    snprintf(off[0].name, sizeof(off[0].name), "Official One");
    snprintf(off[0].host, sizeof(off[0].host), "one.example");
    off[0].port = 27450;
    off[0].flags = NGM_SERVER_FLAG_MODDED;
    snprintf(off[1].host, sizeof(off[1].host), "mine.example");
    off[1].port = 1;
    ngm_serverlist_set_official(&l, off, 2);
    CHECK(l.count == 2 && !l.entries[0].official && l.entries[1].official && strcmp(l.entries[1].name, "Official One") == 0);
    ngm_serverlist_set_official(&l, off, 2); /* again: replaced, not doubled */
    CHECK(l.count == 2);
    CHECK(ngm_serverlist_save(&l, path) == NGM_OK);
    ngm_serverlist_close(&l);
    ngm_serverlist_init(&l);
    ngm_serverlist_load(&l, path);
    CHECK(l.count == 1 && strcmp(l.entries[0].host, "mine.example") == 0);
    ngm_serverlist_close(&l);
    remove(path);

    /* a saved login is loaded; logging out deletes it */
    f = fopen(login, "w");
    CHECK(f != NULL);
    if (f) {
        fprintf(f, "Benni 7 %064d %064d 0a0b0c\n", 1, 2);
        fclose(f);
    }
    memset(&cfg, 0, sizeof(cfg));
    cfg.platform = NGM_PLATFORM_PS5;
    snprintf(cfg.name, sizeof(cfg.name), "Tester");
    snprintf(cfg.central_address, sizeof(cfg.central_address), "127.0.0.1:1");
    snprintf(cfg.central_file, sizeof(cfg.central_file), "%s", login);
    z = ngm_central_create(&cfg);
    CHECK(z && ngm_central_enabled(z) && ngm_central_logged_in(z) && strcmp(ngm_central_account(z), "Benni") == 0);
    CHECK(ngm_central_account_id(z) == 7 && ngm_central_ticket(z, &t, secret) == 3 && t[1] == 0x0b && secret[31] == 2);
    CHECK(ngm_central_login(z, "x", "password", 0, 0) == NGM_ERR_ARG);
    CHECK(ngm_central_login(z, "Benni", "short", 1, 0) == NGM_ERR_ARG);
    ngm_central_logout(z);
    CHECK(!ngm_central_logged_in(z) && (f = fopen(login, "r")) == NULL);
    if (f) fclose(f);
    ngm_central_destroy(z);
    snprintf(cfg.central_address, sizeof(cfg.central_address), "off");
    z = ngm_central_create(&cfg);
    CHECK(z && !ngm_central_enabled(z) && ngm_central_refresh(z, 0) != NGM_OK);
    ngm_central_destroy(z);

    /* menu: no login yet -> LOGIN screen; continue without -> servers with an account line */
    snprintf(cfg.central_address, sizeof(cfg.central_address), "127.0.0.1:1");
    memset(&api, 0, sizeof(api));
    c = ngm_client_create(&cfg, &api);
    m = ngm_menu_create(c, path);
    CHECK(m && ngm_menu_central(m) != NULL);
    ngm_menu_open(m, 1000);
    ngm_menu_view_get(m, &v);
    CHECK(ngm_menu_screen_get(m) == NGM_SCREEN_LOGIN && v.count == 3 && strcmp(v.lines[2], "Continue without account") == 0);
    ngm_menu_input(m, NGM_IN_ACCEPT, 1000); /* Log in: name, password */
    ngm_menu_view_get(m, &v);
    CHECK(v.wants_text && !v.text_secret);
    ngm_menu_text(m, "Benni", 1000);
    ngm_menu_view_get(m, &v);
    CHECK(v.wants_text && v.text_secret);
    ngm_menu_text(m, NULL, 1000); /* cancelled */
    ngm_menu_input(m, NGM_IN_UP, 1000);
    ngm_menu_input(m, NGM_IN_ACCEPT, 1000);
    ngm_menu_view_get(m, &v);
    CHECK(ngm_menu_screen_get(m) == NGM_SCREEN_SERVERS && v.count == 3 && strstr(v.lines[1], "Log in") != NULL);
    CHECK(ngm_menu_join_request(m, &jr) == NGM_ERR_STATE);
    ngm_menu_set_launcher(m, 1);
    ngm_menu_close(m);
    ngm_menu_open(m, 2000); /* skipped once: straight to the servers */
    CHECK(ngm_menu_screen_get(m) == NGM_SCREEN_SERVERS);
    ngm_menu_destroy(m);
    ngm_client_destroy(c);
    remove(path);
}

int main(void) {
    if (ngm_net_init() != NGM_OK) return 2;
    test_wire_layout();
    test_decode();
    test_v3_packets();
    test_values();
    test_sha256();
    test_crypto();
    test_client_scripts();
    test_validation();
    test_parse_address();
    test_serverlist_persistence();
    test_menu_flow();
    test_central_protocol();
    test_central_menu();
    test_loco();
    test_drive();
    ngm_net_shutdown();
    if (failures) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    printf("All C core tests passed\n");
    return 0;
}
