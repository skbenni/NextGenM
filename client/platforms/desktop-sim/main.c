/* NextGenM desktop simulator.
 *
 * A stand-in "game" for development and CI: it implements ngm_game_api with a
 * player that walks in a circle and prints what a real port would draw.
 * Real ports (PS5, later Xbox/PC) implement the same table against the game.
 *
 *   ngm-sim query <address> [--logo FILE] [--cache DIR]
 *   ngm-sim join  <address> <name> [--seconds N] [--expect N] [--platform ps5|xbox|pc]
 *                 [--at X Y Z] [--radius R]   walk around this world point (e.g. next to
 *                                            a console player, to see the figure in game)
 *                 [--cache DIR] [--expect-files N]   download resource files of a modded server
 *                 [--chat TEXT]... [--event NAME [ARG]]   talk to server scripts
 *   ngm-sim menu  <address> <name>      scripted walk through the "Online Mode" menu
 *   ngm-sim launcher <address> <name> --central ADDR [--character "First Last"]
 *                 the launcher app's flow: account, server, prepare, then a
 *                 second client joins with the handed-over ticket (as the game would)
 */
#include "ngm_menu.h"
#include "ngm_value.h"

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
    float cx, cy, cz, radius;
    int spawned_total;
} sim;

static int g_verbose = 0;
static int g_have_at = 0;
static float g_at[3], g_radius = 10.0f;
static float g_speed = 1.4f;            /* m/s along the circle */
static uint64_t g_car_model = 0;        /* --car: drive our own vehicle of this model */
static int g_ride_owner = 0, g_ride_seat = 0; /* --ride: passenger in another player's vehicle */
static const char *g_cache = "";        /* --cache: where resource files go */
static const char *g_chat[8];           /* --chat: lines to send after joining */
static int g_chat_count = 0;
static const char *g_event = NULL, *g_event_arg = NULL; /* --event NAME [ARG] */
static int g_files_ready = 0;
static const char *g_account = NULL, *g_password = NULL; /* --account / --password */
static const char *g_known = ""; /* --known FILE: pinned server keys */
static uint32_t g_weapon = 0;   /* --weapon HEX: hold it and aim now and then */
static const char *g_central = NULL;   /* --central ADDR: log in there (NextGenM account) */
static const char *g_character = NULL; /* --character "First Last": on modded servers */

/* The account name the sim uses: --account, else the player name made valid. */
static void sim_account(const char *player, char acc[33], char pw[64]) {
    size_t i, n = 0;
    const char *src = g_account ? g_account : player;
    for (i = 0; src[i] && n < 24; i++) {
        char ch = src[i];
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') acc[n++] = ch;
    }
    while (n < 3) acc[n++] = '_';
    acc[n] = 0;
    snprintf(pw, 64, "%s", g_password ? g_password : "");
    if (!pw[0]) snprintf(pw, 64, "sim-%s-pw", acc);
}

/* Character name: --character "First Last" when the server asks. */
static void sim_character(ngm_client *c) {
    static int sent;
    char first[64];
    const char *sp;
    if (ngm_client_character_state(c) != NGM_AUTH_NEEDED) {
        if (ngm_client_character_state(c) == NGM_AUTH_OK && sent != 2) {
            printf("[character] %s\n", ngm_client_character_message(c));
            sent = 2;
        }
        return;
    }
    if (sent == 1 || !g_character || !(sp = strchr(g_character, ' '))) {
        if (sent != 3) printf("[character] asked: %s\n", ngm_client_character_message(c));
        sent = 3;
        return;
    }
    snprintf(first, sizeof(first), "%.*s", (int)(sp - g_character), g_character);
    printf("[character] choose %s: %s\n", g_character, ngm_strerror(ngm_client_send_character(c, first, sp + 1)));
    sent = 1;
}

/* --central: log in (or create the account) at the central server, give the ticket to the client. */
static int sim_central_login(ngm_client *c, const char *player) {
    ngm_client_config cfg;
    ngm_central *z;
    char acc[33], pw[64];
    const uint8_t *t;
    uint8_t secret[32];
    size_t len;
    int create, ok = 0;
    ngm_client_config_of(c, &cfg);
    z = ngm_central_create(&cfg);
    sim_account(player, acc, pw);
    for (create = 0; z && create < 2 && !ok; create++) {
        uint64_t end = now_ms() + 8000;
        if (ngm_central_login(z, acc, pw, create, now_ms()) != NGM_OK) break;
        while (ngm_central_status(z) < 0 && now_ms() < end) {
            ngm_central_update(z, now_ms());
            sleep_ms(10);
        }
        printf("[central] %s %s: %s\n", create ? "create" : "log in as", acc, ngm_central_message(z));
        ok = ngm_central_status(z) == NGM_AUTH_STATUS_OK;
        if (!ok && ngm_central_status(z) != NGM_AUTH_STATUS_UNKNOWN_ACCOUNT) break;
    }
    if (ok) {
        len = ngm_central_ticket(z, &t, secret);
        ngm_client_set_ticket(c, t, len, secret);
        printf("[central] ticket for %s (id %u), %u bytes\n", ngm_central_account(z), (unsigned)ngm_central_account_id(z), (unsigned)len);
    }
    ngm_central_destroy(z);
    return ok;
}

/* Accounts: log in, or create the account when the server does not know it.
   Without --account: the player name (made valid), password "sim-<name>-pw". */
static void sim_auth(ngm_client *c, const char *player) {
    static int step; /* 0 = nothing sent, 1 = login sent, 2 = register sent */
    static char acc[33], pw[64];
    if (ngm_client_auth_state(c) != NGM_AUTH_NEEDED) {
        if (ngm_client_auth_state(c) == NGM_AUTH_NONE) step = 0;
        return;
    }
    if (ngm_client_auth_central(c)) { /* the ticket goes out by itself; without one we cannot log in */
        if (step != 3) printf("[account] the server wants a NextGenM account: %s\n", ngm_client_auth_message(c));
        step = 3;
        return;
    }
    if (!acc[0]) sim_account(player, acc, pw);
    if (step == 0) {
        step = 1;
        printf("[account] log in as %s: %s\n", acc, ngm_strerror(ngm_client_login(c, acc, pw, 0, 0)));
    } else if (step == 1 && ngm_client_auth_status(c) == NGM_AUTH_STATUS_UNKNOWN_ACCOUNT) {
        step = 2;
        printf("[account] create %s: %s\n", acc, ngm_strerror(ngm_client_login(c, acc, pw, 1, 0)));
    } else if (step < 3) {
        step = 3; /* wrong password etc.: give up, the server decides */
        printf("[account] failed: %s\n", ngm_client_auth_message(c));
    }
}

static int sim_get_local_state(void *u, ngm_player_state *s) {
    sim *g = (sim *)u;
    float t = (float)(now_ms() - g->start) / 1000.0f;
    float w = g_speed / g->radius;
    ngm_state_init(s);
    s->health = 100;
    s->armour = 0;
    if (g_weapon) {
        s->weapon = g_weapon;
        if ((int)t % 4 >= 2) { /* aim for 2 of every 4 seconds */
            s->flags |= NGM_FLAG_AIMING;
            s->aim_pitch = 0.1f;
        }
    }
    t *= w;
    s->pos[0] = g->cx + g->radius * cosf(t);
    s->pos[1] = g->cy + g->radius * sinf(t);
    s->pos[2] = g->cz;
    s->vel[0] = -g->radius * w * sinf(t);
    s->vel[1] = g->radius * w * cosf(t);
    s->heading = atan2f(s->vel[1], s->vel[0]);
    if (g_car_model) {
        s->flags |= NGM_FLAG_IN_VEHICLE;
        s->vehicle_model = g_car_model;
        s->seat = NGM_SEAT_DRIVER;
        s->vehicle_flags = NGM_VEH_ENGINE_ON | NGM_VEH_LIGHTS;
        s->vehicle_body = s->vehicle_engine = 100;
    } else if (g_ride_owner) {
        s->flags |= NGM_FLAG_IN_VEHICLE;
        s->vehicle_owner = (uint16_t)g_ride_owner;
        s->seat = (int8_t)g_ride_seat;
    }
    return 1;
}

static int sim_remote_spawn(void *u, uint16_t id, const char *name, uint8_t platform, uint64_t model, const ngm_player_state *s) {
    sim *g = (sim *)u;
    g->spawned_total++;
    if (model)
        printf("[spawn]   #%u %s (%s) model %016llX at %.1f %.1f %.1f\n", id, name, ngm_platform_name(platform),
               (unsigned long long)model, s->pos[0], s->pos[1], s->pos[2]);
    else
        printf("[spawn]   #%u %s (%s) at %.1f %.1f %.1f\n", id, name, ngm_platform_name(platform), s->pos[0], s->pos[1], s->pos[2]);
    fflush(stdout);
    return 0;
}

static void sim_chat(void *u, uint16_t from, const char *author, const char *text) {
    (void)u;
    printf("[chat]    %s%s: %s\n", author, from ? "" : " (server)", text);
}

static int sim_teleport(void *u, const float pos[3], float heading) {
    sim *g = (sim *)u;
    printf("[teleport] %.1f %.1f %.1f%s\n", pos[0], pos[1], pos[2], isnan(heading) ? "" : " (heading set)");
    g->cx = pos[0];
    g->cy = pos[1];
    g->cz = pos[2];
    return 0;
}

static int sim_spawn_vehicle(void *u, uint64_t model) {
    (void)u;
    printf("[vehicle] spawn %016llX\n", (unsigned long long)model);
    g_car_model = model;
    return 0;
}

static void sim_server_event(void *u, const char *name, const uint8_t *args, size_t len) {
    ngm_args a;
    char text[256];
    int i, n;
    (void)u;
    n = ngm_args_open(&a, args, len);
    printf("[event]   %s(", name);
    for (i = 0; i < n; i++) {
        if (ngm_args_peek(&a) == NGM_VAL_STR || ngm_args_peek(&a) == NGM_VAL_INT || ngm_args_peek(&a) == NGM_VAL_NUM) {
            ngm_args_string(&a, text, sizeof(text));
            printf("%s%s", i ? ", " : "", text);
        } else {
            printf("%s<type %d>", i ? ", " : "", ngm_args_peek(&a));
            ngm_args_skip(&a);
        }
    }
    printf(")\n");
}

static void sim_file_ready(void *u, const char *resource, const char *path, const char *local) {
    (void)u;
    g_files_ready++;
    printf("[file]    %s/%s -> %s\n", resource, path, local);
}

static void sim_remote_update(void *u, uint16_t id, const ngm_player_state *s) {
    (void)u;
    if (!g_verbose) return;
    if (s->flags & NGM_FLAG_IN_VEHICLE)
        printf("[update]  #%u %.1f %.1f %.1f in vehicle %016llx owner %u seat %d\n", id, s->pos[0], s->pos[1], s->pos[2],
               (unsigned long long)s->vehicle_model, s->vehicle_owner, s->seat);
    else
        printf("[update]  #%u %.1f %.1f %.1f\n", id, s->pos[0], s->pos[1], s->pos[2]);
}

static void sim_remote_despawn(void *u, uint16_t id) {
    (void)u;
    printf("[despawn] #%u\n", id);
    fflush(stdout);
}

static void sim_notify(void *u, const char *msg) {
    (void)u;
    printf("[notice] %s\n", msg);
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
    api.chat = sim_chat;
    api.teleport = sim_teleport;
    api.spawn_vehicle = sim_spawn_vehicle;
    api.server_event = sim_server_event;
    api.file_ready = sim_file_ready;
    memset(&cfg, 0, sizeof(cfg));
    cfg.platform = platform;
    snprintf(cfg.cache_dir, sizeof(cfg.cache_dir), "%s", g_cache);
    snprintf(cfg.known_servers_file, sizeof(cfg.known_servers_file), "%s", g_known);
    snprintf(cfg.central_address, sizeof(cfg.central_address), "%s", g_central ? g_central : "off");
    cfg.game_version = 1;
    snprintf(cfg.name, sizeof(cfg.name), "%s", name);
    for (p = name; *p; p++) h = h * 31 + (unsigned char)*p;
    g->start = now_ms();
    g->cx = g_have_at ? g_at[0] : (float)(h % 200);
    g->cy = g_have_at ? g_at[1] : (float)((h / 200) % 200);
    g->cz = g_have_at ? g_at[2] : 30.0f;
    g->radius = g_radius;
    return ngm_client_create(&cfg, &api);
}

static int cmd_query(const char *address, const char *logo_out) {
    static ngm_server_list list;
    const ngm_server_entry *e;
    uint64_t deadline;
    ngm_serverlist_init(&list);
    if (g_cache[0]) ngm_serverlist_set_cache(&list, g_cache);
    if (ngm_serverlist_add(&list, address) < 0) {
        fprintf(stderr, "Invalid address: %s\n", address);
        return 2;
    }
    ngm_serverlist_refresh(&list, now_ms());
    deadline = now_ms() + 5000;
    while ((list.entries[0].status == NGM_SRV_QUERYING || list.entries[0].logo_state == NGM_LOGO_LOADING) && now_ms() < deadline) {
        ngm_serverlist_update(&list, now_ms());
        sleep_ms(10);
    }
    e = &list.entries[0];
    if (e->status != NGM_SRV_ONLINE) {
        printf("%s:%u is not reachable\n", e->host, (unsigned)e->port);
        ngm_serverlist_close(&list);
        return 1;
    }
    printf("Name:        %s\nKind:        %s\nDescription: %s\nPlayers:     %u/%u\nPing:        %d ms\nGame version:%u\nPlatforms:   %s%s%s\n",
           e->name, ngm_server_kind(e), e->description, (unsigned)e->players, (unsigned)e->max_players, e->ping_ms, (unsigned)e->game_version,
           (e->platform_mask & (1 << NGM_PLATFORM_PS5)) ? "PS5 " : "", (e->platform_mask & (1 << NGM_PLATFORM_XBOX_SERIES)) ? "Xbox " : "",
           (e->platform_mask & (1 << NGM_PLATFORM_PC)) ? "PC" : "");
    printf("Downloads:   %u files, %.1f MB\n", (unsigned)e->resource_files, (double)e->download_size / 1048576.0);
    if (e->logo_size == 0) printf("Logo:        none\n");
    else if (e->logo_state == NGM_LOGO_READY) printf("Logo:        %u bytes, checked\n", (unsigned)e->logo_len);
    else printf("Logo:        %u bytes, could not be loaded\n", (unsigned)e->logo_size);
    if (logo_out && e->logo_state == NGM_LOGO_READY) {
        FILE *f = fopen(logo_out, "wb");
        if (!f || fwrite(e->logo, 1, e->logo_len, f) != e->logo_len) {
            fprintf(stderr, "cannot write %s\n", logo_out);
            if (f) fclose(f);
            ngm_serverlist_close(&list);
            return 1;
        }
        fclose(f);
        printf("Logo saved:  %s\n", logo_out);
    } else if (logo_out) {
        ngm_serverlist_close(&list);
        return 1;
    }
    ngm_serverlist_close(&list);
    return 0;
}

static int cmd_join(const char *address, const char *name, int seconds, int expect, uint8_t platform, int expect_files) {
    sim g;
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    ngm_client *c;
    uint64_t end;
    int i, ok;
    memset(&g, 0, sizeof(g));
    if (ngm_parse_address(address, host, sizeof(host), &port) != NGM_OK) {
        fprintf(stderr, "Invalid address: %s\n", address);
        return 2;
    }
    c = make_client(&g, name, platform);
    if (!c) {
        fprintf(stderr, "Invalid name: %s\n", name);
        return 2;
    }
    if (g_central && !sim_central_login(c, name)) {
        ngm_client_destroy(c);
        return 1;
    }
    if (ngm_client_connect(c, host, port, now_ms()) != NGM_OK) {
        fprintf(stderr, "Error: %s\n", ngm_client_last_error(c));
        ngm_client_destroy(c);
        return 1;
    }
    end = now_ms() + (uint64_t)seconds * 1000u;
    {
        int sent = 0;
        uint64_t connected_at = 0;
        while (now_ms() < end) {
            ngm_client_update(c, now_ms());
            if (ngm_client_state(c) == NGM_CONN_DISCONNECTED) break;
            sim_auth(c, name);
            sim_character(c);
            if (ngm_client_state(c) == NGM_CONN_CONNECTED && !connected_at &&
                (ngm_client_auth_state(c) == NGM_AUTH_OK || ngm_client_auth_state(c) == NGM_AUTH_NONE))
                connected_at = now_ms();
            /* talk to the scripts a moment after joining, one line every 300 ms */
            if (connected_at && sent < g_chat_count + (g_event ? 1 : 0) && now_ms() - connected_at >= 800u + 300u * (unsigned)sent) {
                if (sent < g_chat_count) {
                    printf("[send]    chat \"%s\": %s\n", g_chat[sent], ngm_strerror(ngm_client_send_chat(c, g_chat[sent])));
                } else {
                    uint8_t args[256];
                    ngm_args_writer w;
                    int n;
                    ngm_args_begin(&w, args, sizeof(args));
                    if (g_event_arg) {
                        char *e;
                        double d = strtod(g_event_arg, &e);
                        if (*g_event_arg && !*e) ngm_args_add_number(&w, d);
                        else ngm_args_add_string(&w, g_event_arg);
                    }
                    n = ngm_args_end(&w);
                    printf("[send]    event %s: %s\n", g_event, ngm_strerror(ngm_client_send_event(c, g_event, args, n > 0 ? (size_t)n : 0)));
                }
                sent++;
            }
            sleep_ms(10);
        }
    }
    ok = ngm_client_state(c) == NGM_CONN_CONNECTED;
    printf("Status: %s, player id %u, ping %d ms, visible players: %d\n", ok ? "connected" : ngm_client_last_error(c),
           ngm_client_player_id(c), ngm_client_ping_ms(c), ngm_client_remote_count(c));
    if (ok) {
        char fp[40];
        int k;
        ngm_client_server_fingerprint(c, fp, sizeof(fp));
        printf("Encrypted: server key %s\n", fp[0] ? fp : "(none)");
        for (k = 0; k < ngm_client_remote_count(c); k++) {
            ngm_remote_info r;
            if (ngm_client_remote(c, k, &r) != NGM_OK) continue;
            printf("[remote]  #%u %s health %u armour %u weapon %08X%s%s\n", r.id, r.name, r.state.health, r.state.armour,
                   (unsigned)r.state.weapon, r.state.flags & NGM_FLAG_AIMING ? " aiming" : "",
                   r.state.vehicle_flags & NGM_VEH_LIGHTS ? " lights" : "");
        }
    }
    if (ngm_client_auth_state(c) == NGM_AUTH_OK)
        printf("Account: %s (id %u)\n", ngm_client_account_name(c), (unsigned)ngm_client_account_id(c));
    else if (ngm_client_auth_state(c) != NGM_AUTH_NONE) {
        printf("Account: not logged in (%s)\n", ngm_client_auth_message(c));
        ok = 0;
    }
    {
        ngm_download_info d;
        ngm_client_downloads(c, &d);
        if (d.files_total || expect_files)
            printf("Downloads: %d/%d files ready, %d failed, %.1f MB, %s\n", d.files_done, d.files_total, d.files_failed,
                   (double)d.bytes_total / 1048576.0, d.ready ? "reported to the server" : "not finished");
        if (expect_files && (d.files_done < expect_files || !d.ready || g_files_ready < expect_files)) ok = 0;
    }
    for (i = 0; i < ngm_client_remote_count(c); i++) {
        ngm_remote_info r;
        if (ngm_client_remote(c, i, &r) == NGM_OK)
            printf("  #%u %-20s %-4s %s\n", r.id, r.name, ngm_platform_name(r.platform), r.spawned ? "visible" : "waiting");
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
        printf("(menu closed – player is in the world)\n");
        return;
    }
    printf("%s\n", v.title);
    for (i = 0; i < v.count; i++) printf(" %s %s\n", i == v.selected ? ">" : " ", v.lines[i]);
    if (v.status && *v.status) printf(" [%s]\n", v.status);
    if (v.detail && *v.detail) printf(" (%s)\n", v.detail);
    if (v.logo) printf(" [logo: %u bytes]\n", (unsigned)v.logo_len);
    if (v.wants_text) printf(" (keyboard%s: %s)\n", v.text_secret ? ", hidden" : "", v.text_prompt);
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
    print_view(m, "Main menu → \"Online Mode\"");
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    print_view(m, "\"+ Add server\"");
    ngm_menu_text(m, address, now_ms());
    pump(m, 800);
    print_view(m, "Address entered");
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    print_view(m, "Server selected");
    pump(m, 1500);
    print_view(m, "After connecting");
    if (ngm_menu_screen_get(m) == NGM_SCREEN_ACCOUNT) { /* the server needs an account */
        char acc[33];
        size_t i, n = 0;
        for (i = 0; name[i] && n < 20; i++)
            if ((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z') || (name[i] >= '0' && name[i] <= '9')) acc[n++] = name[i];
        while (n < 3) acc[n++] = '_';
        acc[n] = 0;
        ngm_menu_input(m, NGM_IN_DOWN, now_ms());   /* "Create account" */
        ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
        print_view(m, "\"Create account\"");
        ngm_menu_text(m, acc, now_ms());
        print_view(m, "Name entered");
        ngm_menu_text(m, "menu-pass-1", now_ms());
        ngm_menu_text(m, "menu-pass-2", now_ms());   /* typo: asked again */
        print_view(m, "Passwords differ");
        ngm_menu_text(m, "menu-pass-1", now_ms());
        ngm_menu_text(m, "menu-pass-1", now_ms());
        pump(m, 1500);
        print_view(m, "After creating the account");
    }
    ok = ngm_client_state(c) == NGM_CONN_CONNECTED && ngm_client_auth_state(c) != NGM_AUTH_NEEDED;
    pump(m, 2500);
    ngm_menu_open(m, now_ms());
    print_view(m, "Pause menu → \"Online Mode\"");
    ngm_menu_input(m, NGM_IN_DOWN, now_ms());
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    print_view(m, "\"Chat\"");
    ngm_menu_text(m, "Hello from the menu", now_ms());
    pump(m, 500);
    print_view(m, "Chat sent");
    ngm_menu_input(m, NGM_IN_DOWN, now_ms());
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    pump(m, 300);
    print_view(m, "\"Leave server\"");

    ngm_menu_destroy(m);
    ngm_client_destroy(c);
    remove(path);
    return ok ? 0 : 1;
}

/* The launcher app's flow (ngm_menu in launcher mode), then the "game" joins
   with what the launcher handed over. */
static int cmd_launcher(const char *address, const char *name) {
    sim g;
    const char *path = "ngm-sim-launcher-servers.txt";
    ngm_client *c, *game;
    ngm_menu *m;
    ngm_join_request jr;
    char acc[33], pw[64], first[64];
    const char *sp;
    uint64_t end;
    int ok = 0;
    memset(&g, 0, sizeof(g));
    remove(path);
    c = make_client(&g, name, NGM_PLATFORM_PS5);
    if (!c) return 2;
    m = ngm_menu_create(c, path);
    if (!m) return 2;
    ngm_menu_set_launcher(m, 1);
    sim_account(name, acc, pw);

    ngm_menu_open(m, now_ms());
    print_view(m, "Launcher started");
    ngm_menu_input(m, NGM_IN_DOWN, now_ms()); /* "Create account" */
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    ngm_menu_text(m, acc, now_ms());
    ngm_menu_text(m, pw, now_ms());
    ngm_menu_text(m, pw, now_ms());
    print_view(m, "Account entered");
    for (end = now_ms() + 8000; now_ms() < end && ngm_menu_screen_get(m) == NGM_SCREEN_LOGIN;) pump(m, 50);
    pump(m, 1500); /* official list */
    print_view(m, "Logged in");
    if (ngm_menu_screen_get(m) != NGM_SCREEN_SERVERS) goto done;
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms()); /* "+ Add server" */
    ngm_menu_text(m, address, now_ms());
    pump(m, 800);
    print_view(m, "Server added");
    ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
    for (end = now_ms() + 15000; now_ms() < end;) {
        ngm_menu_screen s;
        pump(m, 50);
        s = ngm_menu_screen_get(m);
        if (s == NGM_SCREEN_CHARACTER) {
            ngm_menu_view v;
            ngm_menu_view_get(m, &v);
            if (v.wants_text || !g_character || !(sp = strchr(g_character, ' '))) continue;
            print_view(m, "The server asks for a character");
            snprintf(first, sizeof(first), "%.*s", (int)(sp - g_character), g_character);
            ngm_menu_input(m, NGM_IN_ACCEPT, now_ms());
            ngm_menu_text(m, first, now_ms());
            ngm_menu_text(m, sp + 1, now_ms());
            pump(m, 300);
            print_view(m, "Name sent");
        } else if (s != NGM_SCREEN_CONNECTING) {
            break;
        }
    }
    print_view(m, "Prepared");
    if (ngm_menu_join_request(m, &jr) != NGM_OK) goto done;
    printf("[launcher] join %s:%u (%s) as %s, character \"%s\", ticket %u bytes\n", jr.host, (unsigned)jr.port, jr.server_name,
           jr.account, jr.character, (unsigned)jr.ticket_len);

    /* the game process: a new client with only the request */
    game = make_client(&g, name, NGM_PLATFORM_PS5);
    if (!game) goto done;
    ngm_client_set_ticket(game, jr.ticket, jr.ticket_len, jr.holder_secret);
    if (ngm_client_connect(game, jr.host, jr.port, now_ms()) == NGM_OK) {
        for (end = now_ms() + 6000; now_ms() < end && ngm_client_auth_state(game) != NGM_AUTH_OK;) {
            ngm_client_update(game, now_ms());
            sleep_ms(10);
        }
        pump(m, 0);
        ok = ngm_client_auth_state(game) == NGM_AUTH_OK && ngm_client_character_state(game) != NGM_AUTH_NEEDED;
        printf("[game] %s: account %s (id %u)\n", ok ? "joined" : "failed", ngm_client_account_name(game),
               (unsigned)ngm_client_account_id(game));
    }
    ngm_client_destroy(game);
done:
    ngm_menu_destroy(m);
    ngm_client_destroy(c);
    remove(path);
    return ok ? 0 : 1;
}

static void usage(void) {
    fprintf(stderr,
            "NextGenM desktop simulator\n"
            "  ngm-sim query <address> [--logo FILE] [--cache DIR]\n"
            "  ngm-sim join  <address> <name> [--seconds N] [--expect N] [--platform ps5|xbox|pc] [--verbose]\n"
            "                [--at X Y Z] [--radius R] [--speed M/S]\n"
            "                [--car MODEL_HEX | --ride OWNER_ID SEAT]   drive a vehicle / ride in someone's\n"
            "                [--cache DIR] [--expect-files N]   download a modded server's files\n"
            "                [--chat TEXT]... [--event NAME [ARG]]   chat, /commands, server events\n"
            "                [--account NAME] [--password PW]   log in (created if unknown); default: the name\n"
            "                [--known FILE]   remember server keys there, warn if one changes\n"
            "                [--weapon HEX]   hold this weapon, aim every other 2 s\n"
            "  ngm-sim trust <address> --known FILE   accept a server's new key\n"
            "                [--central ADDR] [--character \"First Last\"]   NextGenM account, character name\n"
            "  ngm-sim menu  <address> <name>\n"
            "  ngm-sim launcher <address> <name> --central ADDR [--character \"First Last\"] [--account NAME] [--password PW]\n");
}

int main(int argc, char **argv) {
    int rc, i, seconds = 10, expect = 0, expect_files = 0;
    uint8_t platform = NGM_PLATFORM_PC;
    if (argc < 3) { usage(); return 2; }
    if (ngm_net_init() != NGM_OK) { fprintf(stderr, "Network init failed\n"); return 1; }
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (!strcmp(argv[1], "query")) {
        const char *logo = NULL;
        for (i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--logo") && i + 1 < argc) logo = argv[++i];
            else if (!strcmp(argv[i], "--cache") && i + 1 < argc) g_cache = argv[++i];
            else { usage(); return 2; }
        }
        rc = cmd_query(argv[2], logo);
    } else if (!strcmp(argv[1], "join") && argc >= 4) {
        for (i = 4; i < argc; i++) {
            if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--platform") && i + 1 < argc) platform = parse_platform(argv[++i]);
            else if (!strcmp(argv[i], "--verbose")) g_verbose = 1;
            else if (!strcmp(argv[i], "--at") && i + 3 < argc) {
                g_at[0] = (float)atof(argv[i + 1]);
                g_at[1] = (float)atof(argv[i + 2]);
                g_at[2] = (float)atof(argv[i + 3]);
                g_have_at = 1;
                i += 3;
            } else if (!strcmp(argv[i], "--radius") && i + 1 < argc) g_radius = (float)atof(argv[++i]);
            else if (!strcmp(argv[i], "--speed") && i + 1 < argc) g_speed = (float)atof(argv[++i]);
            else if (!strcmp(argv[i], "--car") && i + 1 < argc) g_car_model = strtoull(argv[++i], NULL, 16);
            else if (!strcmp(argv[i], "--cache") && i + 1 < argc) g_cache = argv[++i];
            else if (!strcmp(argv[i], "--account") && i + 1 < argc) g_account = argv[++i];
            else if (!strcmp(argv[i], "--known") && i + 1 < argc) g_known = argv[++i];
            else if (!strcmp(argv[i], "--weapon") && i + 1 < argc) g_weapon = (uint32_t)strtoul(argv[++i], NULL, 16);
            else if (!strcmp(argv[i], "--password") && i + 1 < argc) g_password = argv[++i];
            else if (!strcmp(argv[i], "--central") && i + 1 < argc) g_central = argv[++i];
            else if (!strcmp(argv[i], "--character") && i + 1 < argc) g_character = argv[++i];
            else if (!strcmp(argv[i], "--expect-files") && i + 1 < argc) expect_files = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--chat") && i + 1 < argc && g_chat_count < 8) g_chat[g_chat_count++] = argv[++i];
            else if (!strcmp(argv[i], "--event") && i + 1 < argc) {
                g_event = argv[++i];
                if (i + 1 < argc && strncmp(argv[i + 1], "--", 2) != 0) g_event_arg = argv[++i];
            }
            else if (!strcmp(argv[i], "--ride") && i + 2 < argc) {
                g_ride_owner = atoi(argv[i + 1]);
                g_ride_seat = atoi(argv[i + 2]);
                i += 2;
            }
            else { usage(); return 2; }
        }
        if (seconds <= 0 || seconds > 3600 || platform == NGM_PLATFORM_UNKNOWN || !(g_radius >= 0.5f && g_radius <= 1000.0f) ||
            !(g_speed > 0.0f && g_speed <= 100.0f) || (g_car_model && g_ride_owner) || g_ride_owner < 0 ||
            g_ride_owner > 65535 || g_ride_seat < -1 || g_ride_seat > 15) {
            usage();
            return 2;
        }
        rc = cmd_join(argv[2], argv[3], seconds, expect, platform, expect_files);
    } else if (!strcmp(argv[1], "trust") && argc == 5 && !strcmp(argv[3], "--known")) {
        ngm_client_config cfg;
        char host[256];
        uint16_t port = 0;
        memset(&cfg, 0, sizeof(cfg));
        snprintf(cfg.known_servers_file, sizeof(cfg.known_servers_file), "%s", argv[4]);
        rc = ngm_parse_address(argv[2], host, sizeof(host), &port) == NGM_OK &&
                     ngm_client_trust_new_key(&cfg, host, port) == NGM_OK
                 ? 0
                 : 1;
        printf(rc ? "Could not update %s\n" : "The next join stores the new key (%s)\n", argv[4]);
    } else if (!strcmp(argv[1], "menu") && argc >= 4) {
        rc = cmd_menu(argv[2], argv[3]);
    } else if (!strcmp(argv[1], "launcher") && argc >= 4) {
        for (i = 4; i < argc; i++) {
            if (!strcmp(argv[i], "--central") && i + 1 < argc) g_central = argv[++i];
            else if (!strcmp(argv[i], "--character") && i + 1 < argc) g_character = argv[++i];
            else if (!strcmp(argv[i], "--account") && i + 1 < argc) g_account = argv[++i];
            else if (!strcmp(argv[i], "--password") && i + 1 < argc) g_password = argv[++i];
            else if (!strcmp(argv[i], "--known") && i + 1 < argc) g_known = argv[++i];
        }
        rc = g_central ? cmd_launcher(argv[2], argv[3]) : 2;
    } else {
        usage();
        rc = 2;
    }
    ngm_net_shutdown();
    return rc;
}
