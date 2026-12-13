/* PS5 implementation of ngm_game_api – THE PART THAT STILL NEEDS GAME RESEARCH.
 *
 * Everything here depends on the exact GTA VI build running on the console:
 * function addresses, structure layouts and how to create a character. None of
 * that is public, so every function below is a clearly marked stub. They are
 * safe: they never touch game memory, so the payload can already be loaded
 * and tested for networking (see autoconnect in main.c).
 *
 * To finish the port, for ONE game build (set NGM_PS5_GAME_VERSION):
 *   1. get_local_state  – DONE for 01.002.001 (position from a static global,
 *                         velocity/heading derived). TODO: read the entity directly.
 *   2. remote_spawn     – create a ped with a default model at the given
 *                         position, disable its AI, keep a handle per id.
 *   3. remote_update    – move/rotate that ped (interpolate between updates
 *                         using state->vel; the network sends ~20 Hz).
 *   4. remote_despawn   – delete the ped.
 *   5. hooks            – add an "Online Modus" item to the main menu, draw
 *                         ngm_menu_view, forward buttons, open the system
 *                         keyboard for the server address.
 * Game calls must run on the game's main thread. CURRENT STATUS: main.c
 * currently calls ngm_menu_update() and the game API callbacks synchronously
 * from the same payload loop. No game-thread queue or GTA VI hook exists yet.
 * Do not add real game calls until that handoff is implemented and verified. */
#include "game_ps5.h"
#include "gta6_offsets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef NGM_PS5 /* real console build */
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <ps5/kernel.h>
#endif

/* ------------------------------------------------------------ game process */

typedef struct game_state {
    int pid;                     /* -1 = not found */
    const gta6_offsets *off;
    uint64_t last_search_ms;
    int have_prev;
    float prev[3];
    uint64_t prev_ms;
    float heading;
} game_state;

static game_state g_game = {-1, NULL, 0, 0, {0, 0, 0}, 0, 0};

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

#ifdef NGM_PS5
static int game_read(uint64_t addr, void *buf, size_t len) {
    return kernel_proc_copyout(g_game.pid, (intptr_t)addr, buf, len);
}

/* Finds the running GTA VI process and a matching offset table (by checking
 * a known vtable pointer). Never writes anything. */
static void find_game(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0, i;
    char *buf, *p;
    g_game.pid = -1;
    g_game.off = NULL;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0) return;
    len = len * 4 / 3;
    buf = malloc(len);
    if (!buf) return;
    if (sysctl(mib, 4, buf, &len, NULL, 0) == 0) {
        for (p = buf; p < buf + len;) {
            struct kinfo_proc *ki = (struct kinfo_proc *)p;
            if (ki->ki_structsize <= 0) break;
            if (!strcmp(ki->ki_comm, "eboot.bin")) {
                for (i = 0; i < GTA6_OFFSETS_COUNT; i++) {
                    uint64_t v = 0;
                    g_game.pid = ki->ki_pid;
                    if (game_read(GTA6_OFFSETS[i].sig_addr, &v, 8) == 0 && v == GTA6_OFFSETS[i].sig_value) {
                        g_game.off = &GTA6_OFFSETS[i];
                        printf("[NextGenM] GTA VI %s gefunden (PID %d)\n", g_game.off->version, g_game.pid);
                        free(buf);
                        return;
                    }
                }
                g_game.pid = -1;
            }
            p += ki->ki_structsize;
        }
    }
    free(buf);
}
#else
static int game_read(uint64_t addr, void *buf, size_t len) { (void)addr; (void)buf; (void)len; return -1; }
static void find_game(void) {}
#endif

uint32_t ps5_game_version(void) {
    if (!g_game.off) find_game();
    return g_game.off ? g_game.off->game_version : 0;
}

/* Reads the local player. Position comes straight from the game; velocity
 * and heading are derived from consecutive samples until the player entity
 * itself is mapped (see docs/research/PPSA38500.md). */
static int ps5_get_local_state(void *user, ngm_player_state *out) {
    float pos[3];
    uint64_t now = mono_ms();
    (void)user;
    if (!g_game.off) {
        if (now - g_game.last_search_ms < 2000) return 0;
        g_game.last_search_ms = now;
        find_game();
        if (!g_game.off) return 0;
    }
    if (game_read(g_game.off->player_pos, pos, sizeof(pos)) != 0) {
        g_game.off = NULL; /* game closed or restarted */
        g_game.have_prev = 0;
        return 0;
    }
    if (!(isfinite(pos[0]) && isfinite(pos[1]) && isfinite(pos[2])) || (pos[0] == 0 && pos[1] == 0)) return 0;

    memset(out, 0, sizeof(*out));
    memcpy(out->pos, pos, sizeof(pos));
    if (g_game.have_prev && now > g_game.prev_ms) {
        float dt = (float)(now - g_game.prev_ms) / 1000.0f;
        int i;
        for (i = 0; i < 3; i++) out->vel[i] = (pos[i] - g_game.prev[i]) / dt;
        if (fabsf(out->vel[0]) > 999 || fabsf(out->vel[1]) > 999 || fabsf(out->vel[2]) > 999)
            memset(out->vel, 0, sizeof(out->vel)); /* teleport/respawn */
        if (out->vel[0] * out->vel[0] + out->vel[1] * out->vel[1] > 0.25f)
            g_game.heading = atan2f(out->vel[1], out->vel[0]);
        if (out->vel[0] * out->vel[0] + out->vel[1] * out->vel[1] > 30.0f) out->flags |= NGM_FLAG_SPRINTING;
    }
    out->heading = g_game.heading;
    memcpy(g_game.prev, pos, sizeof(pos));
    g_game.prev_ms = now;
    g_game.have_prev = 1;
    return 1;
}

static int ps5_remote_spawn(void *user, uint16_t id, const char *name, uint8_t platform, const ngm_player_state *s) {
    (void)user;
    (void)s;
    /* TODO(game): create a ped for this player (on the game thread). */
    printf("[NextGenM] spawn #%u %s (%s) – Spiel-Hook fehlt noch\n", id, name, ngm_platform_name(platform));
    /* Do not report success until an actual in-game entity exists. */
    return NGM_ERR_UNIMPLEMENTED;
}

static void ps5_remote_update(void *user, uint16_t id, const ngm_player_state *s) {
    (void)user;
    (void)id;
    (void)s;
    /* TODO(game): move the ped. */
}

static void ps5_remote_despawn(void *user, uint16_t id) {
    (void)user;
    printf("[NextGenM] despawn #%u\n", id);
    /* TODO(game): delete the ped. */
}

static void ps5_notify(void *user, const char *msg) {
    (void)user;
    /* TODO(system): show an on-screen notification. For now: payload log. */
    printf("[NextGenM] %s\n", msg);
}

void ps5_game_api(ngm_game_api *api) {
    memset(api, 0, sizeof(*api));
    api->get_local_state = ps5_get_local_state;
    api->remote_spawn = ps5_remote_spawn;
    api->remote_update = ps5_remote_update;
    api->remote_despawn = ps5_remote_despawn;
    api->notify = ps5_notify;
}

int ps5_game_install_hooks(ngm_menu *menu) {
    (void)menu;
    /* TODO(game): install menu/input/draw hooks for the supported game build. */
    return NGM_ERR_UNIMPLEMENTED;
}

void ps5_game_poll(ngm_menu *menu, uint64_t now_ms) {
    (void)menu;
    (void)now_ms;
    /* TODO(game): drain a lock-free queue filled by the game-thread hooks:
     *   button  -> ngm_menu_input(menu, ..., now_ms)
     *   "Online Modus" chosen -> ngm_menu_open(menu, now_ms)
     *   keyboard result -> ngm_menu_text(menu, text, now_ms)
     * and publish ngm_menu_view for the draw hook. */
}
