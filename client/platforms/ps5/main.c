/* NextGenM PS5 payload entry point.
 *
 * Runs the network side of NextGenM on its own thread. Load it with a payload
 * loader on a jailbroken PS5 while the game runs.
 *
 * Until the game hooks exist (game_ps5.c), you can test networking from the
 * console: put a server address into /data/nextgenm/autoconnect.txt and the
 * payload joins that server on start (you appear in the server's player list
 * and the log shows other players). */
#include "game_ps5.h"
#include "gta6_ped.h"

#include "ngm_ipc.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <sys/socket.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NGM_DATA_DIR "/data/nextgenm"
#define NGM_SERVERS_FILE NGM_DATA_DIR "/servers.txt"
#define NGM_AUTOCONNECT_FILE NGM_DATA_DIR "/autoconnect.txt"
#define NGM_NAME_FILE NGM_DATA_DIR "/name.txt"
#define NGM_LOG_FILE NGM_DATA_DIR "/client.log" /* readable over FTP; new each start */
#define NGM_PID_FILE NGM_DATA_DIR "/client.pid" /* lets tools stop this payload */
#define NGM_CACHE_DIR NGM_DATA_DIR "/cache"    /* resource files of modded servers, logos */
#define NGM_CHAT_FILE NGM_DATA_DIR "/chat.txt" /* lines put here (e.g. over FTP) are sent as chat */
#define NGM_ACCOUNT_FILE NGM_DATA_DIR "/account.txt"   /* line 1: account name, line 2: password */
#define NGM_ACCOUNTS_FILE NGM_DATA_DIR "/accounts.txt" /* remembered logins (keys, no passwords) */
#define NGM_KNOWN_SERVERS_FILE NGM_DATA_DIR "/known_servers.txt" /* server keys seen before (delete a line to trust a new key) */


static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

/* While a ped or vehicle is being created (seconds at worst) the server
   must still hear from us. */
static void keep_alive(void *client) { ngm_client_keepalive((ngm_client *)client, now_ms()); }

static void read_line(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    out[0] = 0;
    if (!f) return;
    if (fgets(out, (int)cap, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

/* Until the game has a chat box: every line of chat.txt is sent (chat or
   /command), then the file is removed. */
static void chat_file_poll(ngm_client *client) {
    char line[NGM_MAX_STR + 2];
    FILE *f;
    if (ngm_client_state(client) != NGM_CONN_CONNECTED) return;
    f = fopen(NGM_CHAT_FILE, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) printf("[NextGenM] chat.txt: \"%s\" %s\n", line, ngm_strerror(ngm_client_send_chat(client, line)));
    }
    fclose(f);
    remove(NGM_CHAT_FILE);
}

/* Accounts, until the in-game menu draws the account screen: account.txt
   holds name and password. Log in; an unknown account is created. Once it
   worked the login is remembered (accounts.txt) and happens by itself. */
static void account_poll(ngm_client *client) {
    static int step;             /* 0 = nothing sent, 1 = login sent, 2 = create sent, 3 = given up */
    static int told;
    char name[64], pw[128];
    FILE *f;
    ngm_auth_state a = ngm_client_auth_state(client);
    if (a == NGM_AUTH_NONE || a == NGM_AUTH_OK) {
        step = 0;
        told = 0;
        return;
    }
    if (a != NGM_AUTH_NEEDED) return;
    f = fopen(NGM_ACCOUNT_FILE, "r");
    if (!f) {
        if (!told) printf("[NextGenM] this server needs an account: put your account name (line 1) and password (line 2) into %s\n", NGM_ACCOUNT_FILE);
        told = 1;
        return;
    }
    name[0] = pw[0] = 0;
    if (fgets(name, sizeof(name), f)) name[strcspn(name, "\r\n")] = 0;
    if (fgets(pw, sizeof(pw), f)) pw[strcspn(pw, "\r\n")] = 0;
    fclose(f);
    if (step == 0) {
        step = 1;
        printf("[NextGenM] account: log in as %s: %s\n", name, ngm_strerror(ngm_client_login(client, name, pw, 0, 1)));
    } else if (step == 1 && ngm_client_auth_status(client) == NGM_AUTH_STATUS_UNKNOWN_ACCOUNT) {
        step = 2;
        printf("[NextGenM] account: create %s: %s\n", name, ngm_strerror(ngm_client_login(client, name, pw, 1, 1)));
    } else if (step < 3) {
        step = 3;
        printf("[NextGenM] account: %s – fix %s and reconnect\n", ngm_client_auth_message(client), NGM_ACCOUNT_FILE);
    }
    memset(pw, 0, sizeof(pw));
}

static void autoconnect_try(ngm_client *client, const char *address) {
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    if (ngm_parse_address(address, host, sizeof(host), &port) == NGM_OK &&
        ngm_client_connect(client, host, port, now_ms()) == NGM_OK)
        printf("[NextGenM] autoconnect to %s:%u\n", host, (unsigned)port);
    else
        printf("[NextGenM] autoconnect.txt: %s\n", ngm_client_last_error(client));
}

/* ------------------------------------------------ launcher app (IPC) */

/* The launcher app talks to us on 127.0.0.1 (see ngm_ipc.h): it asks to
   join a server; we connect at once (files download before the game runs)
   and start GTA VI once they are there. Started normally, GTA VI stays
   single player. */
static int g_ipc_listen = -1, g_ipc_conn = -1;
static char g_ipc_buf[NGM_IPC_LINE_MAX];
static size_t g_ipc_len;
static int g_autoconnect_off; /* the launcher took over */
static int g_launch_pending; /* the launcher is up: start the game once a server is joined (see launch_poll) */
static int g_launched;        /* this session started the game */

static void ipc_open(void) {
    struct sockaddr_in a;
    int one = 1;
    g_ipc_listen = socket(AF_INET, SOCK_STREAM, 0);
    if (g_ipc_listen < 0) return;
    setsockopt(g_ipc_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(NGM_IPC_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* never reachable from the network */
    if (bind(g_ipc_listen, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(g_ipc_listen, 2) != 0) {
        printf("[NextGenM] launcher port %d not available\n", NGM_IPC_PORT);
        close(g_ipc_listen);
        g_ipc_listen = -1;
        return;
    }
    fcntl(g_ipc_listen, F_SETFL, fcntl(g_ipc_listen, F_GETFL) | O_NONBLOCK);
}

static void ipc_answer(const char *line) {
    size_t n = strlen(line);
    if (g_ipc_conn >= 0 && send(g_ipc_conn, line, n, 0) != (ssize_t)n) {
        close(g_ipc_conn);
        g_ipc_conn = -1;
    }
}

static void ipc_line(ngm_client *client, ngm_menu *menu, const char *line, int game_running) {
    static ngm_ipc_args a; /* text up to a line: not on the small stack */
    static char out[NGM_IPC_LINE_MAX * (NGM_MENU_MAX_LINES + 8)];
    ngm_menu_view v;
    uint64_t t = now_ms();
    switch (ngm_ipc_parse(line, &a)) {
    case NGM_IPC_STATUS:
        ngm_ipc_status(client, game_running, out, sizeof(out));
        ipc_answer(out);
        return;
    case NGM_IPC_VIEW:
        ngm_menu_view_get(menu, &v);
        ngm_ipc_view(&v, out, sizeof(out));
        ipc_answer(out);
        return;
    case NGM_IPC_OPEN:
        /* The launcher is a big app, so GTA VI is closed (or closing: the
           game check can lag a few seconds). It replaces autoconnect: drop
           that connection; only a server picked in the list starts the game. */
        ngm_client_disconnect(client);
        g_autoconnect_off = 1;
        ngm_menu_open(menu, t);
        g_launch_pending = 1;
        g_launched = 0;
        break;
    case NGM_IPC_KEY:
        ngm_menu_input(menu, (ngm_menu_input_t)a.key, t);
        break;
    case NGM_IPC_TEXT:
        ngm_menu_text(menu, a.text, t);
        break;
    case NGM_IPC_CANCEL:
        ngm_menu_text(menu, NULL, t);
        break;
    case NGM_IPC_JOIN:
        ngm_client_disconnect(client);
        if (ngm_client_connect(client, a.host, a.port, t) != NGM_OK) {
            snprintf(out, sizeof(out), "err %s\n", ngm_client_last_error(client));
            ipc_answer(out);
            return;
        }
        printf("[NextGenM] launcher: join %s:%u\n", a.host, (unsigned)a.port);
        g_launch_pending = 1;
        g_launched = 0;
        break;
    case NGM_IPC_LEAVE:
        ngm_client_disconnect(client);
        g_launch_pending = 0;
        g_launched = 0;
        break;
    default:
        ipc_answer("err unknown command\n");
        return;
    }
    ipc_answer("ok\n");
}

static void ipc_poll(ngm_client *client, ngm_menu *menu, int game_running) {
    if (g_ipc_listen < 0) return;
    if (g_ipc_conn < 0) {
        g_ipc_conn = accept(g_ipc_listen, NULL, NULL);
        if (g_ipc_conn < 0) return;
        fcntl(g_ipc_conn, F_SETFL, fcntl(g_ipc_conn, F_GETFL) | O_NONBLOCK);
        g_ipc_len = 0;
    }
    for (;;) {
        char *nl;
        ssize_t n = recv(g_ipc_conn, g_ipc_buf + g_ipc_len, sizeof(g_ipc_buf) - 1 - g_ipc_len, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
            close(g_ipc_conn);
            g_ipc_conn = -1;
            return;
        }
        if (n < 0) return;
        g_ipc_len += (size_t)n;
        g_ipc_buf[g_ipc_len] = 0;
        while ((nl = strchr(g_ipc_buf, '\n')) != NULL) {
            *nl = 0;
            ipc_line(client, menu, g_ipc_buf, game_running);
            if (g_ipc_conn < 0) return;
            g_ipc_len -= (size_t)(nl + 1 - g_ipc_buf);
            memmove(g_ipc_buf, nl + 1, g_ipc_len + 1);
        }
        if (g_ipc_len >= sizeof(g_ipc_buf) - 1) { /* a line that never ends */
            close(g_ipc_conn);
            g_ipc_conn = -1;
            return;
        }
    }
}

/* Starts the game once the files are there; ends the session when the
   game started for it is closed. */
static void launch_poll(ngm_client *client, int game_running) {
    ngm_download_info d;
    /* pending stays while the player picks a server or logs in; it acts on the
       first connection that has all its files */
    /* 1 = wait for a new connection, 2 = it is under way: an old one never starts the game */
    if (g_launch_pending == 1 && ngm_client_state(client) != NGM_CONN_CONNECTED) g_launch_pending = 2;
    if (g_launch_pending == 2 && ngm_client_state(client) == NGM_CONN_CONNECTED) {
        ngm_client_downloads(client, &d);
        if (d.ready) {
            int err = ps5_game_launch();
            printf("[NextGenM] launcher: start GTA VI: %s (%x)\n", err ? "failed" : "ok", (unsigned)err);
            g_launch_pending = 0;
            g_launched = !err;
        }
    }
    if (g_launched && game_running) g_launched = 2;
    if (g_launched == 2 && !game_running) { /* the player quit the game */
        printf("[NextGenM] launcher: game closed, leaving the server\n");
        ngm_client_disconnect(client);
        g_launched = 0;
    }
}

int main(void) {
    ngm_game_api api;
    ngm_client_config cfg;
    ngm_client *client;
    ngm_menu *menu;
    char autoconnect[300];
    int hooks;

    mkdir(NGM_DATA_DIR, 0755);
    if (freopen(NGM_LOG_FILE, "w", stdout)) setvbuf(stdout, NULL, _IOLBF, 0); /* no console log on PS5 */
    {
        FILE *f = fopen(NGM_PID_FILE, "w");
        if (f) {
            fprintf(f, "%d\n", (int)getpid());
            fclose(f);
        }
    }
    if (ngm_net_init() != NGM_OK) {
        printf("[NextGenM] network not available\n");
        return 1;
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.platform = NGM_PLATFORM_PS5;
    cfg.game_version = ps5_game_version();
    if (!cfg.game_version) cfg.game_version = ps5_game_supported_version(); /* the launcher connects first */
    read_line(NGM_NAME_FILE, cfg.name, sizeof(cfg.name));
    if (!ngm_name_is_valid(cfg.name)) snprintf(cfg.name, sizeof(cfg.name), "PS5-Player");
    snprintf(cfg.cache_dir, sizeof(cfg.cache_dir), "%s", NGM_CACHE_DIR);
    snprintf(cfg.accounts_file, sizeof(cfg.accounts_file), "%s", NGM_ACCOUNTS_FILE);
    snprintf(cfg.known_servers_file, sizeof(cfg.known_servers_file), "%s", NGM_KNOWN_SERVERS_FILE);

    ps5_game_api(&api);
    client = ngm_client_create(&cfg, &api);
    menu = client ? ngm_menu_create(client, NGM_SERVERS_FILE) : NULL;
    if (!menu) {
        printf("[NextGenM] start failed\n");
        return 1;
    }
    gta6_set_idle(keep_alive, client);
    ngm_serverlist_set_cache(ngm_menu_servers(menu), NGM_CACHE_DIR);

    hooks = ps5_game_install_hooks(menu);
    printf("[NextGenM] loaded as \"%s\", game menu hooks: %s\n", cfg.name,
           hooks == NGM_OK ? "active" : "not yet (autoconnect only)");

    read_line(NGM_AUTOCONNECT_FILE, autoconnect, sizeof(autoconnect));
    if (autoconnect[0]) autoconnect_try(client, autoconnect);

    ipc_open();

    for (;;) {
        uint64_t t = now_ms();
        static uint64_t last_game_check;
        static int game_running;
        if (t - last_game_check >= 1000) { /* finding the game walks the process list */
            last_game_check = t;
            game_running = ps5_game_version() != 0;
        }
        ipc_poll(client, menu, game_running);
        launch_poll(client, game_running);
        static uint64_t last_try;
        /* autoconnect: connect again after a lost connection (e.g. a game restart) */
        if (autoconnect[0] && !g_autoconnect_off && ngm_client_state(client) == NGM_CONN_DISCONNECTED &&
            t - last_try >= 10000) {
            last_try = t;
            autoconnect_try(client, autoconnect);
        }
        {
            static uint64_t last_chat;
            if (t - last_chat >= 1000) {
                last_chat = t;
                chat_file_poll(client);
            }
            account_poll(client);
        }
        ps5_game_poll(menu, t);
        ngm_menu_update(menu, t);
        ps5_game_set_player_id(ngm_client_player_id(client));
        usleep(10 * 1000);
    }
    /* not reached: the payload lives as long as the game process */
}
