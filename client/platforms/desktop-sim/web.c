/* ngm-sim web: one player steered live from a browser page.
 *
 * A tiny HTTP server (one request per connection, handled in the network
 * loop) serves the embedded controller page (web_page.html) and a small API:
 *   GET  /                 the page
 *   GET  /api/status       JSON: connection, own state, visible players, log
 *   POST /api/join         form: name, account, password, x, y, z, car, weapon (hex)
 *   POST /api/input        "lx ly rx ry l2 r2 buttons health armour vehicle_condition", answers the status
 *   POST /api/chat         the chat line or /command as the body
 *   POST /api/leave
 * The player is a normal client (ngm_client): same handshake, encryption and
 * protocol as every other port. ngm_pad.c maps the controller to its state. */
#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
typedef SOCKET web_sock;
#  define WEB_BAD INVALID_SOCKET
#  define web_close closesocket
#  define WEB_NOSIGNAL 0
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <sys/time.h>
#  include <unistd.h>
typedef int web_sock;
#  define WEB_BAD (-1)
#  define web_close close
#  define WEB_NOSIGNAL MSG_NOSIGNAL
#endif

#include "sim.h"
#include "ngm_pad.h"
#include "ngm_serverlist.h"
#include "web_page.h" /* generated from web_page.html by CMake */

#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_LINES 24
#define INPUT_TIMEOUT_MS 500u /* no input for this long (tab closed, network gone): let go of the controls */
#define MAX_REQUEST 8192

static struct {
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    const char *known, *cache;
    ngm_client *c;
    ngm_pad pad;
    ngm_pad_input in;
    ngm_player_state st;
    uint64_t last_input, last_step;
    int auth_step;
    char name[NGM_MAX_NAME_LEN + 1], account[33], password[64];
    char error[200];
    char log[LOG_LINES][240];
    unsigned log_count;
} W;

static volatile sig_atomic_t g_stop;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

static void log_line(const char *fmt, ...) {
    va_list ap;
    char *line = W.log[W.log_count++ % LOG_LINES];
    va_start(ap, fmt);
    vsnprintf(line, sizeof(W.log[0]), fmt, ap);
    va_end(ap);
    printf("%s\n", line);
    fflush(stdout);
}

/* ---- game interface: the player is whatever the pad made of it ---- */

static int web_get_local_state(void *u, ngm_player_state *out) {
    (void)u;
    *out = W.st;
    return 1;
}

static int web_remote_spawn(void *u, uint16_t id, const char *name, uint8_t platform, uint64_t model, const ngm_player_state *s) {
    (void)u; (void)model;
    log_line("[spawn] #%u %s (%s) at %.1f %.1f %.1f", id, name, ngm_platform_name(platform), s->pos[0], s->pos[1], s->pos[2]);
    return 0;
}

static void web_remote_update(void *u, uint16_t id, const ngm_player_state *s) { (void)u; (void)id; (void)s; }
static void web_remote_despawn(void *u, uint16_t id) { (void)u; log_line("[despawn] #%u", id); }
static void web_notify(void *u, const char *msg) { (void)u; log_line("[notice] %s", msg); }

static void web_chat(void *u, uint16_t from, const char *author, const char *text) {
    (void)u;
    log_line("[chat] %s%s: %s", author, from ? "" : " (server)", text);
}

static int web_teleport(void *u, const float pos[3], float heading) {
    (void)u;
    memcpy(W.pad.pos, pos, sizeof(W.pad.pos));
    if (!isnan(heading)) W.pad.heading = heading;
    log_line("[teleport] %.1f %.1f %.1f", pos[0], pos[1], pos[2]);
    return 0;
}

static int web_spawn_vehicle(void *u, uint64_t model) {
    (void)u;
    W.pad.car_model = model;
    W.pad.in_vehicle = 1;
    W.pad.car_speed = 0;
    log_line("[vehicle] spawn %016llX", (unsigned long long)model);
    return 0;
}

static void web_server_event(void *u, const char *name, const uint8_t *args, size_t len) {
    (void)u; (void)args;
    log_line("[event] %s (%u bytes)", name, (unsigned)len);
}

static void web_file_ready(void *u, const char *resource, const char *path, const char *local) {
    (void)u; (void)local;
    log_line("[file] %s/%s", resource, path);
}

static void leave(void) {
    if (!W.c) return;
    ngm_client_disconnect(W.c);
    ngm_client_destroy(W.c);
    W.c = NULL;
    log_line("[leave] disconnected");
}

/* ---- small text helpers ---- */

static int hexval(char ch) {
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
}

/* Value of `key` in an x-www-form-urlencoded body, decoded; "" if missing. */
static void form_get(const char *body, const char *key, char *out, size_t cap) {
    size_t klen = strlen(key), n = 0;
    const char *p = body;
    out[0] = 0;
    while (p && *p) {
        if (!strncmp(p, key, klen) && p[klen] == '=') {
            for (p += klen + 1; *p && *p != '&' && n + 1 < cap; p++) {
                if (*p == '+') out[n++] = ' ';
                else if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
                    out[n++] = (char)(hexval(p[1]) * 16 + hexval(p[2]));
                    p += 2;
                } else out[n++] = *p;
            }
            out[n] = 0;
            return;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
}

/* Parses a world coordinate; 0 on a valid number. */
static int parse_coord(const char *s, float *out) {
    char *end;
    double v = strtod(s, &end);
    if (!*s || *end || !(v > -99999.0 && v < 99999.0)) return -1;
    *out = (float)v;
    return 0;
}

/* Parses an optional hex key ("" = 0, "0x" prefix allowed); 0 on success. */
static int parse_hex(const char *s, uint64_t *out) {
    char *end;
    *out = 0;
    if (!*s) return 0;
    *out = strtoull(s, &end, 16);
    return *end || s[0] == '-' ? -1 : 0;
}

static int do_join(const char *body) {
    char x[32], y[32], z[32], car[32], weapon[32];
    float pos[3];
    uint64_t car_model, weapon_key;
    ngm_game_api api;
    ngm_client_config cfg;
    form_get(body, "name", W.name, sizeof(W.name));
    form_get(body, "account", W.account, sizeof(W.account));
    form_get(body, "password", W.password, sizeof(W.password));
    form_get(body, "x", x, sizeof(x));
    form_get(body, "y", y, sizeof(y));
    form_get(body, "z", z, sizeof(z));
    form_get(body, "car", car, sizeof(car));
    form_get(body, "weapon", weapon, sizeof(weapon));
    if (parse_coord(x, &pos[0]) || parse_coord(y, &pos[1]) || parse_coord(z, &pos[2])) {
        snprintf(W.error, sizeof(W.error), "Position: three numbers between -99999 and 99999");
        return -1;
    }
    if (parse_hex(car, &car_model) || parse_hex(weapon, &weapon_key) || weapon_key > 0xFFFFFFFFull) {
        snprintf(W.error, sizeof(W.error), "Car model and weapon are hex keys (weapon at most 8 digits)");
        return -1;
    }
    leave();
    memset(&api, 0, sizeof(api));
    api.get_local_state = web_get_local_state;
    api.remote_spawn = web_remote_spawn;
    api.remote_update = web_remote_update;
    api.remote_despawn = web_remote_despawn;
    api.notify = web_notify;
    api.chat = web_chat;
    api.teleport = web_teleport;
    api.spawn_vehicle = web_spawn_vehicle;
    api.server_event = web_server_event;
    api.file_ready = web_file_ready;
    memset(&cfg, 0, sizeof(cfg));
    cfg.platform = NGM_PLATFORM_PC;
    cfg.game_version = 1;
    snprintf(cfg.name, sizeof(cfg.name), "%s", W.name);
    snprintf(cfg.cache_dir, sizeof(cfg.cache_dir), "%s", W.cache);
    snprintf(cfg.known_servers_file, sizeof(cfg.known_servers_file), "%s", W.known);
    W.c = ngm_client_create(&cfg, &api);
    if (!W.c) {
        snprintf(W.error, sizeof(W.error), "Invalid name (1-32 bytes, no control characters)");
        return -1;
    }
    ngm_pad_init(&W.pad, pos, 0, car_model, (uint32_t)weapon_key);
    memset(&W.in, 0, sizeof(W.in));
    W.in.health = 100;
    W.in.vehicle_condition = 100;
    W.auth_step = 0;
    W.last_step = W.last_input = now_ms();
    ngm_pad_step(&W.pad, &W.in, 0, &W.st);
    W.error[0] = 0;
    if (ngm_client_connect(W.c, W.host, W.port, now_ms()) != NGM_OK) {
        snprintf(W.error, sizeof(W.error), "%s", ngm_client_last_error(W.c));
        ngm_client_destroy(W.c);
        W.c = NULL;
        return -1;
    }
    log_line("[join] %s to %s:%u at %.1f %.1f %.1f", W.name, W.host, (unsigned)W.port, pos[0], pos[1], pos[2]);
    return 0;
}

static int do_input(const char *body) {
    ngm_pad_input in;
    unsigned buttons, health, armour, cond;
    memset(&in, 0, sizeof(in));
    if (sscanf(body, "%f %f %f %f %f %f %u %u %u %u", &in.lx, &in.ly, &in.rx, &in.ry, &in.l2, &in.r2, &buttons, &health, &armour,
               &cond) != 10)
        return -1;
    in.buttons = buttons;
    in.health = (uint8_t)(health > 100 ? 100 : health);
    in.armour = (uint8_t)(armour > 100 ? 100 : armour);
    in.vehicle_condition = (uint8_t)(cond > 100 ? 100 : cond);
    W.in = in;
    W.last_input = now_ms();
    return 0;
}

/* ---- JSON status ---- */

typedef struct { char *buf; size_t cap, len; } jbuf;

static void jprintf(jbuf *j, const char *fmt, ...) {
    va_list ap;
    int n;
    if (j->len >= j->cap) return;
    va_start(ap, fmt);
    n = vsnprintf(j->buf + j->len, j->cap - j->len, fmt, ap);
    va_end(ap);
    if (n > 0) j->len = j->len + (size_t)n < j->cap ? j->len + (size_t)n : j->cap;
}

static void jstr(jbuf *j, const char *s) {
    jprintf(j, "\"");
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') jprintf(j, "\\%c", ch);
        else if (ch < 0x20) jprintf(j, "\\u%04x", ch);
        else jprintf(j, "%c", ch);
    }
    jprintf(j, "\"");
}

static size_t status_json(char *buf, size_t cap) {
    jbuf j = {buf, cap - 1, 0};
    const char *state = "idle";
    char flags[160], fp[40] = "";
    unsigned i, first;
    int k;
    if (W.c) {
        ngm_conn_state cs = ngm_client_state(W.c);
        ngm_auth_state as = ngm_client_auth_state(W.c);
        state = cs == NGM_CONN_DISCONNECTED ? "disconnected"
                : cs == NGM_CONN_CONNECTING ? "connecting"
                : as == NGM_AUTH_NEEDED || as == NGM_AUTH_PENDING ? "login"
                                                                  : "connected";
        if (cs == NGM_CONN_DISCONNECTED && !W.error[0]) snprintf(W.error, sizeof(W.error), "%s", ngm_client_last_error(W.c));
        ngm_client_server_fingerprint(W.c, fp, sizeof(fp));
    }
    jprintf(&j, "{\"state\":\"%s\",\"error\":", state);
    jstr(&j, W.error);
    jprintf(&j, ",\"address\":");
    jstr(&j, W.host);
    jprintf(&j, ",\"port\":%u,\"name\":", (unsigned)W.port);
    jstr(&j, W.name);
    if (W.c) {
        ngm_player_state *s = &W.st;
        jprintf(&j, ",\"server\":");
        jstr(&j, ngm_client_server_name(W.c));
        jprintf(&j, ",\"fingerprint\":\"%s\",\"id\":%u,\"ping\":%d,\"auth\":", fp, ngm_client_player_id(W.c), ngm_client_ping_ms(W.c));
        jstr(&j, ngm_client_auth_state(W.c) == NGM_AUTH_OK ? ngm_client_account_name(W.c) : ngm_client_auth_message(W.c));
        sim_flags_text(s, flags, sizeof(flags));
        jprintf(&j,
                ",\"pos\":[%.2f,%.2f,%.2f],\"heading\":%.3f,\"speed\":%.2f,\"aim\":%.2f,\"flags\":\"%s\",\"weapon\":\"%08X\","
                "\"health\":%u,\"armour\":%u,\"vehicle\":\"%016llX\",\"players\":[",
                s->pos[0], s->pos[1], s->pos[2], s->heading, sqrtf(s->vel[0] * s->vel[0] + s->vel[1] * s->vel[1]), s->aim_pitch, flags,
                (unsigned)s->weapon, s->health, s->armour, (unsigned long long)(s->flags & NGM_FLAG_IN_VEHICLE ? s->vehicle_model : 0));
        for (k = 0; k < ngm_client_remote_count(W.c) && k < 64; k++) {
            ngm_remote_info r;
            if (ngm_client_remote(W.c, k, &r) != NGM_OK) continue;
            sim_flags_text(&r.state, flags, sizeof(flags));
            jprintf(&j, "%s{\"id\":%u,\"name\":", k ? "," : "", r.id);
            jstr(&j, r.name);
            jprintf(&j, ",\"platform\":\"%s\",\"pos\":[%.1f,%.1f,%.1f],\"flags\":\"%s\",\"weapon\":\"%08X\"}", ngm_platform_name(r.platform),
                    r.state.pos[0], r.state.pos[1], r.state.pos[2], flags, (unsigned)r.state.weapon);
        }
        jprintf(&j, "]");
    }
    jprintf(&j, ",\"log\":[");
    first = W.log_count > LOG_LINES ? W.log_count - LOG_LINES : 0;
    for (i = first; i < W.log_count; i++) {
        if (i > first) jprintf(&j, ",");
        jstr(&j, W.log[i % LOG_LINES]);
    }
    jprintf(&j, "]}");
    buf[j.len] = 0;
    return j.len;
}

/* ---- HTTP ---- */

static void send_all(web_sock s, const char *p, size_t n) {
    while (n) {
        int k = send(s, p, (int)(n > 65536 ? 65536 : n), WEB_NOSIGNAL);
        if (k <= 0) return;
        p += k;
        n -= (size_t)k;
    }
}

static void respond(web_sock s, int code, const char *type, const char *body, size_t len) {
    char head[512];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\nContent-Security-Policy: default-src 'self'; script-src 'unsafe-inline'; "
                     "style-src 'unsafe-inline'; frame-ancestors 'none'\r\nConnection: close\r\n\r\n",
                     code, code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 403 ? "Forbidden" : "Not Found", type, (unsigned)len);
    send_all(s, head, (size_t)n);
    send_all(s, body, len);
}

/* Value of header `name` (case-insensitive) in the request head, copied to out. */
static int header(const char *head, const char *name, char *out, size_t cap) {
    size_t nlen = strlen(name), i;
    const char *p = strstr(head, "\r\n");
    while (p && p[2] != '\r') {
        p += 2;
        for (i = 0; i < nlen && p[i] && (p[i] | 0x20) == (name[i] | 0x20); i++) {}
        if (i == nlen && p[nlen] == ':') {
            size_t n = 0;
            for (p += nlen + 1; *p == ' '; p++) {}
            while (*p && *p != '\r' && n + 1 < cap) out[n++] = *p++;
            out[n] = 0;
            return 1;
        }
        p = strstr(p, "\r\n");
    }
    out[0] = 0;
    return 0;
}

static int host_is_local(const char *host) {
    static const char *const ok[] = {"127.0.0.1", "localhost", "[::1]"};
    size_t i, n;
    for (i = 0; i < 3; i++) {
        n = strlen(ok[i]);
        if (!strncmp(host, ok[i], n) && (host[n] == 0 || host[n] == ':')) return 1;
    }
    return 0;
}

static void serve(web_sock s, int loopback_only) {
    static char req[MAX_REQUEST + 1], out[65536];
    char value[128], *body, *path;
    size_t len = 0, want = 0;
    int post;
    /* shortcut: one blocking request at a time with a short timeout; fine for one browser, not for many viewers */
#ifdef _WIN32
    u_long nb = 0;
    DWORD tmo = 300;
    ioctlsocket(s, FIONBIO, &nb);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof(tmo));
#else
    struct timeval tmo = {0, 300000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tmo, sizeof(tmo));
#endif
    for (;;) {
        int k = recv(s, req + len, (int)(MAX_REQUEST - len), 0);
        if (k <= 0) return;
        len += (size_t)k;
        req[len] = 0;
        body = strstr(req, "\r\n\r\n");
        if (body) {
            /* header() stops at the blank line: the head is cut only after the loop,
               so a body arriving in a later recv() still finds it */
            header(req, "Content-Length", value, sizeof(value));
            want = (size_t)(body + 4 - req) + (size_t)strtoul(value, NULL, 10);
            if (want > MAX_REQUEST) { respond(s, 400, "text/plain", "too big", 7); return; }
            if (len >= want) break;
        }
        if (len >= MAX_REQUEST) { respond(s, 400, "text/plain", "too big", 7); return; }
    }
    body[2] = 0; /* end of the head, keeps the last header's "\r\n" */
    body += 4;
    req[want] = 0;
    post = !strncmp(req, "POST ", 5);
    if (!post && strncmp(req, "GET ", 4)) { respond(s, 400, "text/plain", "bad method", 10); return; }
    path = req + (post ? 5 : 4);
    path[strcspn(path, " ?\r")] = 0;
    /* A page on another site must not drive the player: the custom header forces a CORS preflight
       (never answered), and the Host check stops DNS rebinding when we listen on loopback only. */
    header(path + strlen(path) + 1, "Host", value, sizeof(value));
    if (loopback_only && !host_is_local(value)) { respond(s, 403, "text/plain", "forbidden", 9); return; }
    if (post && (!header(path + strlen(path) + 1, "X-NGM", value, sizeof(value)) || strcmp(value, "1"))) {
        respond(s, 403, "text/plain", "forbidden", 9);
        return;
    }
    if (!post && !strcmp(path, "/")) {
        respond(s, 200, "text/html; charset=utf-8", (const char *)ngm_web_page, sizeof(ngm_web_page));
        return;
    }
    if (post && !strcmp(path, "/api/join")) do_join(body);
    else if (post && !strcmp(path, "/api/input")) {
        if (do_input(body)) { respond(s, 400, "text/plain", "bad input", 9); return; }
    } else if (post && !strcmp(path, "/api/chat")) {
        if (!W.c) snprintf(W.error, sizeof(W.error), "Not connected");
        else log_line("[send] chat \"%s\": %s", body, ngm_strerror(ngm_client_send_chat(W.c, body)));
    } else if (post && !strcmp(path, "/api/leave")) {
        leave();
        W.error[0] = 0;
    } else if (post || strcmp(path, "/api/status")) {
        respond(s, 404, "text/plain", "not found", 9);
        return;
    }
    respond(s, 200, "application/json", out, status_json(out, sizeof(out)));
}

int cmd_web(const char *address, const char *listen_addr, uint16_t port, const char *known_file, const char *cache_dir) {
    struct sockaddr_in sa;
    web_sock ls;
    int one = 1, loopback;
    memset(&W, 0, sizeof(W));
    if (ngm_parse_address(address, W.host, sizeof(W.host), &W.port) != NGM_OK) {
        fprintf(stderr, "Invalid address: %s\n", address);
        return 2;
    }
    W.known = known_file;
    W.cache = cache_dir;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, listen_addr, &sa.sin_addr) != 1) {
        fprintf(stderr, "--listen needs an IPv4 address, e.g. 127.0.0.1 or 0.0.0.0\n");
        return 2;
    }
    loopback = (ntohl(sa.sin_addr.s_addr) >> 24) == 127;
    ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == WEB_BAD) return 1;
#ifndef _WIN32 /* on Windows SO_REUSEADDR would let a second process steal the port */
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
#else
    (void)one;
#endif
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ls, 16) != 0) {
        fprintf(stderr, "Cannot listen on %s:%u (in use?)\n", listen_addr, (unsigned)port);
        web_close(ls);
        return 1;
    }
    printf("Web controller: http://%s:%u/  (server %s:%u)\n", loopback ? "127.0.0.1" : listen_addr, (unsigned)port, W.host,
           (unsigned)W.port);
    if (!loopback) printf("Warning: anyone who can reach this address can steer the player and sees its password.\n");
    fflush(stdout);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    while (!g_stop) {
        fd_set rd;
        struct timeval tv = {0, 10000};
        uint64_t t = now_ms();
        if (W.c) {
            if (t - W.last_input > INPUT_TIMEOUT_MS) {
                uint8_t h = W.in.health, a = W.in.armour, v = W.in.vehicle_condition;
                memset(&W.in, 0, sizeof(W.in));
                W.in.health = h;
                W.in.armour = a;
                W.in.vehicle_condition = v;
            }
            ngm_pad_step(&W.pad, &W.in, (float)(t - W.last_step) / 1000.0f, &W.st);
            W.last_step = t;
            ngm_client_update(W.c, t);
            sim_auth(W.c, W.account, W.name, W.password, &W.auth_step);
        }
        FD_ZERO(&rd);
        FD_SET(ls, &rd);
        if (select((int)ls + 1, &rd, NULL, NULL, &tv) > 0) {
            web_sock s = accept(ls, NULL, NULL);
            if (s != WEB_BAD) {
                serve(s, loopback);
#ifdef _WIN32
                shutdown(s, SD_SEND);
#else
                shutdown(s, SHUT_WR);
#endif
                web_close(s);
            }
        }
    }
    printf("Stopping\n");
    leave();
    web_close(ls);
    return 0;
}
