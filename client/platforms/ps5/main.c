/* NextGenM PS5 payload entry point.
 *
 * Runs the NextGenM payload update loop. The current implementation is a
 * single loop; a separate network worker and verified game-thread handoff
 * have not been implemented yet. Load it with a payload
 * loader on a jailbroken PS5 while the game runs.
 *
 * Until the game hooks exist (game_ps5.c), you can test networking from the
 * console: put a server address into /data/nextgenm/autoconnect.txt and the
 * payload joins that server on start (you appear in the server's player list
 * and the log shows other players). */
#include "game_ps5.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NGM_DATA_DIR "/data/nextgenm"
#define NGM_SERVERS_FILE NGM_DATA_DIR "/servers.txt"
#define NGM_AUTOCONNECT_FILE NGM_DATA_DIR "/autoconnect.txt"
#define NGM_NAME_FILE NGM_DATA_DIR "/name.txt"


static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

static void read_line(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    out[0] = 0;
    if (!f) return;
    if (fgets(out, (int)cap, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

int main(void) {
    ngm_game_api api;
    ngm_client_config cfg;
    ngm_client *client;
    ngm_menu *menu;
    char autoconnect[300];
    int hooks;

    mkdir(NGM_DATA_DIR, 0755);
    if (ngm_net_init() != NGM_OK) {
        printf("[NextGenM] Netzwerk nicht verfügbar\n");
        return 1;
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.platform = NGM_PLATFORM_PS5;
    cfg.game_version = ps5_game_version(); /* 0 if the game is not running yet */
    read_line(NGM_NAME_FILE, cfg.name, sizeof(cfg.name));
    if (!ngm_name_is_valid(cfg.name)) snprintf(cfg.name, sizeof(cfg.name), "PS5-Spieler");

    ps5_game_api(&api);
    client = ngm_client_create(&cfg, &api);
    menu = client ? ngm_menu_create(client, NGM_SERVERS_FILE) : NULL;
    if (!menu) {
        printf("[NextGenM] Start fehlgeschlagen\n");
        return 1;
    }

    hooks = ps5_game_install_hooks(menu);
    printf("[NextGenM] geladen als \"%s\" – Spiel-Hooks: %s\n", cfg.name,
           hooks == NGM_OK ? "aktiv" : "fehlen noch (nur Netzwerk-Test)");

    read_line(NGM_AUTOCONNECT_FILE, autoconnect, sizeof(autoconnect));
    if (autoconnect[0]) {
        char host[NGM_MAX_HOST_LEN + 1];
        uint16_t port;
        if (ngm_parse_address(autoconnect, host, sizeof(host), &port) == NGM_OK &&
            ngm_client_connect(client, host, port, now_ms()) == NGM_OK)
            printf("[NextGenM] verbinde automatisch mit %s:%u\n", host, (unsigned)port);
        else
            printf("[NextGenM] autoconnect.txt: %s\n", ngm_client_last_error(client));
    }

    for (;;) {
        uint64_t t = now_ms();
        ps5_game_poll(menu, t);
        ngm_menu_update(menu, t);
        usleep(10 * 1000);
    }
    /* not reached: the payload lives as long as the game process */
}
