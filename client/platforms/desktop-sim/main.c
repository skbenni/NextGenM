/* NextGenM desktop simulator.
 *
 * A stand-in "game" for development and CI: it implements ngm_game_api with a
 * player that walks in a circle and prints what a real port would draw.
 * Real ports (PS5, later Xbox/PC) implement the same table against the game.
 *
 *   ngm-sim query <address>
 *   ngm-sim join  <address> <name> [--seconds N] [--expect N] [--platform ps5|xbox|pc]
 *   ngm-sim menu  <address> <name>      scripted walk through the "Online Modus" menu
 */
#include "ngm_menu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
static uint64_t now_ms(void) { return (uint64_t)GetTickCount64(); }
static void sleep_ms(unsigned ms) { Sleep(ms); }
#else
#  include <time.h>
static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}
static void sleep_ms(unsigned ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}
#endif

typedef struct sim {
    uint64_t start;
    float cx, cy;
    int spawned_total;
} sim;

static int g_verbose = 0;

static int sim_get_local_state(void *u, ngm_player_state *s) {
    sim *g = (sim *)u;
    float t = (float)(now_ms() - g->start) / 1000.0f;
    memset(s, 0, sizeof(*s));
    s->pos[0] = g->cx + 10.0f * cosf(t);
    s->pos[1] = g->cy + 10.0f * sinf(t);
    s->pos[2] = 30.0f;
    s->heading = t;
    s->vel[0] = -10.0f * sinf(t);
    s->vel[1] = 10.0f * cosf(t);
    return 1;
}

static int sim_remote_spawn(void *u, uint16_t id, const char *name, uint8_t platform, const ngm_player_state *s) {
    sim *g = (sim *)u;
    g->spawned_total++;
    printf("[spawn]   #%u %s (%s) bei %.1f %.1f %.1f\n", id, name, ngm_platform_name(platform), s->pos[0], s->pos[1], s->pos[2]);
    fflush(stdout);
    return 0;
}

static void sim_remote_update(void *u, uint16_t id, const ngm_player_state *s) {
    (void)u;
    if (g_verbose) printf("[update]  #%u %.1f %.1f %.1f\n", id, s->pos[0], s->pos[1], s->pos[2]);
}

static void sim_remote_despawn(void *u, uint16_t id) {
    (void)u;
    printf("[despawn] #%u\n", id);
    fflush(stdout);
}

static void sim_notify(void *u, const char *msg) {
    (void)u;
    printf("[hinweis] %s\n", msg);
    fflush(stdout);
}

static uint8_t parse_platform(const char *s) {
    if (!strcmp(s, "ps5")) return NGM_PLATFORM_PS5;
    if (!strcmp(s, "xbox")) return NGM_PLATFORM_XBOX_SERIES;
    if (!strcmp(s, "pc")) return NGM_PLATFORM_PC;
    return NGM_PLATFORM_UNKNOWN;
}

static ngm_client *make_client(sim *g, const char *name, uint8_t platform) {
    ngm_game_api api;
    ngm_client_config cfg;
    unsigned h = 0;
    const char *p;
    memset(&api, 0, sizeof(api));
    api.user = g;
    api.get_local_state = sim_get_local_state;
    api.remote_spawn = sim_remote_spawn;
    api.remote_update = sim_remote_update;
    api.remote_despawn = sim_remote_despawn;
    api.notify = sim_notify;
    memset(&cfg, 0, sizeof(cfg));
    cfg.platform = platform;
    cfg.game_version = 1;
    snprintf(cfg.name, sizeof(cfg.name), "%s", name);
    for (p = name; *p; p++) h = h * 31 + (unsigned char)*p;
    g->start = now_ms();
    g->cx = (float)(h % 200);
    g->cy = (float)((h / 200) % 200);
    return ngm_client_create(&cfg, &api);
}

static int cmd_query(const char *address) {
    static ngm_server_list list;
    const ngm_server_entry *e;
    uint64_t deadline;
    ngm_serverlist_init(&list);
    if (ngm_serverlist_add(&list, address) < 0) {
        fprintf(stderr, "Ungültige Adresse: %s\n", address);
        return 2;
    }
    ngm_serverlist_refresh(&list, now_ms());
    deadline = now_ms() + 5000;
    while (list.entries[0].status == NGM_SRV_QUERYING && now_ms() < deadline) {
        ngm_serverlist_update(&list, now_ms());
        sleep_ms(10);
    }
    e = &list.entries[0];
    if (e->status != NGM_SRV_ONLINE) {
        printf("%s:%u ist nicht erreichbar\n", e->host, (unsigned)e->port);
        ngm_serverlist_close(&list);
        return 1;
    }
    printf("Name:        %s\nBeschreibung:%s\nSpieler:     %u/%u\nPing:        %d ms\nSpielversion:%u\nPlattformen: %s%s%s\n",
           e->name, e->description, (unsigned)e->players, (unsigned)e->max_players, e->ping_ms, (unsigned)e->game_version,
           (e->platform_mask & (1 << NGM_PLATFORM_PS5)) ? "PS5 " : "", (e->platform_mask & (1 << NGM_PLATFORM_XBOX_SERIES)) ? "Xbox " : "",
           (e->platform_mask & (1 << NGM_PLATFORM_PC)) ? "PC" : "");
    ngm_serverlist_close(&list);
    return 0;
}

static int cmd_join(const char *address, const char *name, int seconds, int expect, uint8_t platform) {
    sim g;
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    ngm_client *c;
    uint64_t end;
    int i, ok;
    memset(&g, 0, sizeof(g));
    if (ngm_parse_address(address, host, sizeof(host), &port) != NGM_OK) {
        fprintf(stderr, "Ungültige Adresse: %s\n", address);
        return 2;
    }
    c = make_client(&g, name, platform);
    if (!c) {
        fprintf(stderr, "Ungültiger Name: %s\n", name);
        return 2;
    }
    if (ngm_client_connect(c, host, port, now_ms()) != NGM_OK) {
        fprintf(stderr, "Fehler: %s\n", ngm_client_last_error(c));
        ngm_client_destroy(c);
        return 1;
    }
    end = now_ms() + (uint64_t)seconds * 1000u;
    while (now_ms() < end) {
        ngm_client_update(c, now_ms());
        if (ngm_client_state(c) == NGM_CONN_DISCONNECTED) break;
        sleep_ms(10);
    }
    ok = ngm_client_state(c) == NGM_CONN_CONNECTED;
    printf("Status: %s, Spieler-ID %u, Ping %d ms, sichtbare Mitspieler: %d\n", ok ? "verbunden" : ngm_client_last_error(c),
           ngm_client_player_id(c), ngm_client_ping_ms(c), ngm_client_remote_count(c));
    for (i = 0; i < ngm_client_remote_count(c); i++) {
        ngm_remote_info r;
        if (ngm_client_remote(c, i, &r) == NGM_OK)
            printf("  #%u %-20s %-4s %s\n", r.id, r.name, ngm_platform_name(r.platform), r.spawned ? "sichtbar" : "wartet");
    }
    ok = ok && g.spawned_total >= expect;
    ngm_client_destroy(c);
    return ok ? 0 : 1;
}

static void print_view(ngm_menu *m, const char *step) {
    ngm_menu_view v;
    int i;
    ngm_menu_view_get(m, &v);
    printf("\n--- %s ---\n", step);
    if (!v.visible) {
        printf("(Menü geschlossen – Spieler ist in der Welt)\n");
        return;
    }
    printf("%s\n", v.title);
    for (i = 0; i < v.count; i++) printf(" %s %s\n", i == v.selected ? ">" : " ", v.lines[i]);
    if (v.status && *v.status) printf(" [%s]\n", v.status);
    if (v.wants_text) printf(" (Tastatur: %s)\n", v.text_prompt);
    fflush(stdout);
}

static void pump(ngm_menu *m, unsigned ms) {
    uint64_t end = now_ms() + ms;
    while (now_ms() < end) {
        ngm_menu_update(m, now_ms());
        sleep_ms(10);
    }
}

static int cmd_menu(const char *address, const char *name) {
    sim g;
    const char *path = "ngm-sim-servers.txt";
    ngm_client *c;
    ngm_menu *m;
    int ok;
    memset(&g, 0, sizeof(g));
    remove(path);
    c = make_client(&g, name, NGM_PLATFORM_PS5);
    if (!c) return 2;
    m = ngm_menu_create(c, path);
    if (!m) return 2;

    ngm_menu_open(m, now_ms());
    print_view(m, "Hauptmenü → \"Online Modus\"");
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    print_view(m, "\"+ Server hinzufügen\"");
    ngm_menu_text(m, address, now_ms());
    pump(m, 800);
    print_view(m, "Adresse eingegeben");
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    print_view(m, "Server ausgewählt");
    pump(m, 1500);
    print_view(m, "Nach dem Verbinden");
    ok = ngm_client_state(c) == NGM_CONN_CONNECTED;
    pump(m, 2500);
    ngm_menu_open(m, now_ms());
    print_view(m, "Pausemenü → \"Online Modus\"");
    ngm_menu_input(m, NGM_IN_DOWN, now_ms());
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    pump(m, 300);
    print_view(m, "\"Server verlassen\"");

    ngm_menu_destroy(m);
    ngm_client_destroy(c);
    remove(path);
    return ok ? 0 : 1;
}

static void usage(void) {
    fprintf(stderr,
            "NextGenM Desktop-Simulator\n"
            "  ngm-sim query <adresse>\n"
            "  ngm-sim join  <adresse> <name> [--seconds N] [--expect N] [--platform ps5|xbox|pc] [--verbose]\n"
            "  ngm-sim menu  <adresse> <name>\n");
}

int main(int argc, char **argv) {
    int rc, i, seconds = 10, expect = 0;
    uint8_t platform = NGM_PLATFORM_PC;
    if (argc < 3) { usage(); return 2; }
    if (ngm_net_init() != NGM_OK) { fprintf(stderr, "Netzwerk-Init fehlgeschlagen\n"); return 1; }
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (!strcmp(argv[1], "query")) {
        rc = cmd_query(argv[2]);
    } else if (!strcmp(argv[1], "join") && argc >= 4) {
        for (i = 4; i < argc; i++) {
            if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--platform") && i + 1 < argc) platform = parse_platform(argv[++i]);
            else if (!strcmp(argv[i], "--verbose")) g_verbose = 1;
            else { usage(); return 2; }
        }
        if (seconds <= 0 || seconds > 3600 || platform == NGM_PLATFORM_UNKNOWN) { usage(); return 2; }
        rc = cmd_join(argv[2], argv[3], seconds, expect, platform);
    } else if (!strcmp(argv[1], "menu") && argc >= 4) {
        rc = cmd_menu(argv[2], argv[3]);
    } else {
        usage();
        rc = 2;
    }
    ngm_net_shutdown();
    return rc;
}
