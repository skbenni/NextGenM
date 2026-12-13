/* Unit tests for the C client core (no network needed). */
#include "ngm_menu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void test_wire_layout(void) {
    /* Same bytes as protocol/src/lib.rs::wire_layout_is_stable */
    const uint8_t expect[] = {'N', 'G', 1, 0x01, 1, 4, 3, 2, 1, 0xDD, 0xCC, 0xBB, 0xAA, 2, 'a', 'b'};
    uint8_t buf[64];
    ngm_player_state s = {{1, 2, 3}, 1.5f, {0.1f, 0.2f, 0.3f}, 3};
    int n = ngm_encode_hello(buf, sizeof(buf), NGM_PLATFORM_PS5, 0x01020304, 0xAABBCCDD, "ab");
    CHECK(n == (int)sizeof(expect));
    CHECK(memcmp(buf, expect, sizeof(expect)) == 0);
    CHECK(ngm_encode_state(buf, sizeof(buf), 1, 2, &s) == NGM_HEADER_LEN + 8 + NGM_PLAYER_STATE_WIRE_LEN);
    CHECK(ngm_encode_hello(buf, 5, NGM_PLATFORM_PS5, 0, 0, "ab") == NGM_ERR_SPACE);
}

static void test_decode(void) {
    /* WELCOME nonce=42 id=3 token=0xDEADBEEF tick=20 max=32 name="Test" */
    const uint8_t welcome[] = {'N', 'G', 1, 0x02, 42, 0, 0, 0, 3, 0, 0xEF, 0xBE, 0xAD, 0xDE, 20, 0, 32, 0, 4, 'T', 'e', 's', 't'};
    ngm_packet *p = (ngm_packet *)malloc(sizeof(*p));
    uint8_t v = 0;
    size_t i;
    CHECK(ngm_decode(welcome, sizeof(welcome), p, NULL) == NGM_OK);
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
        const uint8_t snap[] = {'N', 'G', 1, 0x11, 0, 0, 0, 0, 200};
        CHECK(ngm_decode(snap, sizeof(snap), p, NULL) == NGM_ERR_COUNT);
        /* ROSTER name longer than 32 bytes */
        uint8_t ro[64] = {'N', 'G', 1, 0x12, 1, 1, 0, 1, 33};
        memset(ro + 9, 'x', 33);
        CHECK(ngm_decode(ro, 9 + 33, p, NULL) == NGM_ERR_STRING);
    }
    free(p);
}

static void test_validation(void) {
    ngm_player_state s;
    memset(&s, 0, sizeof(s));
    CHECK(ngm_name_is_valid("Lucia"));
    CHECK(!ngm_name_is_valid(""));
    CHECK(!ngm_name_is_valid("   "));
    CHECK(!ngm_name_is_valid("a\tb"));
    CHECK(!ngm_name_is_valid("123456789012345678901234567890123"));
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
    CHECK(ngm_client_create(&cfg, NULL) == NULL);
    c = ngm_client_create(&cfg, &api);
    CHECK(c != NULL);
    m = ngm_menu_create(c, path);
    CHECK(m != NULL);

    ngm_menu_view_get(m, &v);
    CHECK(!v.visible);
    ngm_menu_open(m, 1000);
    ngm_menu_view_get(m, &v);
    CHECK(v.visible && v.count == 2 && v.selected == 0); /* "+ hinzufügen", "Zurück" */

    ngm_menu_input(m, NGM_IN_ACCEPT, 1000);
    ngm_menu_view_get(m, &v);
    CHECK(v.wants_text);
    ngm_menu_text(m, "not a host!", 1000);
    ngm_menu_view_get(m, &v);
    CHECK(!v.wants_text && v.count == 2 && strstr(v.status, "Ungültige") != NULL);

    ngm_menu_input(m, NGM_IN_ACCEPT, 1000);
    ngm_menu_text(m, "127.0.0.1:1", 1000);
    ngm_menu_view_get(m, &v);
    CHECK(v.count == 3 && v.selected == 1);
    CHECK(ngm_menu_servers(m)->count == 1);

    /* Up from the first entry wraps to "Zurück", which closes the menu. */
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

    ngm_menu_destroy(m);
    ngm_client_destroy(c);
    remove(path);
}

int main(void) {
    if (ngm_net_init() != NGM_OK) return 2;
    test_wire_layout();
    test_decode();
    test_validation();
    test_parse_address();
    test_serverlist_persistence();
    test_menu_flow();
    ngm_net_shutdown();
    if (failures) {
        fprintf(stderr, "%d Test(s) fehlgeschlagen\n", failures);
        return 1;
    }
    printf("Alle C-Kern-Tests bestanden\n");
    return 0;
}
