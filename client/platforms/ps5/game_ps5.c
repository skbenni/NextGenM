/* PS5 implementation of ngm_game_api for GTA VI.
 *
 * Everything here depends on the exact GTA VI build running on the console
 * (gta6_offsets.h); an unknown build is detected and left alone. Remote
 * players are created and moved in the game (gta6_ped.c): this WRITES into
 * the game process (a hook, a call mailbox and ped positions).
 *
 * To finish the port, for ONE game build (set NGM_PS5_GAME_VERSION):
 *   1. get_local_state  – DONE for 01.002.001 (position from a static global,
 *                         heading from the player's matrix, velocity derived).
 *   2. remote_spawn     – DONE: Jason ped via the game's creation queue
 *                         (gta6_ped.c).
 *   3. remote_update    – DONE: the game walks the ped (TASK_GO_STRAIGHT_TO_COORD,
 *                         pace from speed, see ngm_loco), direct placement only when far.
 *   4. remote_despawn   – DONE: deletes the ped (and its vehicle copy).
 *   vehicles            – DONE: the local player's vehicle (own or someone's
 *                         copy) is sent; other players' vehicles are copied
 *                         (right model), driven by velocity + pull (ngm_drive),
 *                         and peds are seated in them, also in our own car.
 *   server features     – teleport (ngm:teleport), a vehicle for the local
 *                         player (ngm:spawnVehicle), a character model chosen
 *                         by a script (SetPlayerModel), chat and server events
 *                         in the log, resource files in /data/nextgenm/cache.
 *                         Written against the same proven functions as above;
 *                         not yet tested on the console.
 *   5. hooks            – add an "Online Mode" item to the main menu, draw
 *                         ngm_menu_view, forward buttons, open the system
 *                         keyboard for the server address.
 * Game calls must run on the game's main thread. The network thread
 * (main.c) must only queue work; see the TODO in ps5_game_poll. */
#include "game_ps5.h"
#include "gta6_offsets.h"
#include "gta6_ped.h"
#include "ngm_drive.h"
#include "ngm_loco.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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
    uint64_t last_verify_ms;
    int have_prev;
    float prev[3];
    uint64_t prev_ms;
    float heading;
} game_state;

static game_state g_game = {-1, NULL, 0, 0, 0, {0, 0, 0}, 0, 0};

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
                        printf("[NextGenM] GTA VI %s found (pid %d)\n", g_game.off->version, g_game.pid);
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

/* shortcut: the first table is the one supported build; read the installed
   version from param.json once a second build is supported. */
uint32_t ps5_game_supported_version(void) { return GTA6_OFFSETS[0].game_version; }

#ifdef NGM_PS5
typedef struct app_launch_ctx {
    uint32_t structsize;
    uint32_t user_id;
    uint32_t app_opt;
    uint64_t crash_report;
    uint32_t check_flag;
} app_launch_ctx_t;
int sceUserServiceInitialize(void *);
int sceUserServiceGetForegroundUser(uint32_t *user_id);
int sceSystemServiceLaunchApp(const char *title_id, char **argv, app_launch_ctx_t *ctx);
int sceSystemServiceGetAppIdOfRunningBigApp(void);
int sceSystemServiceKillApp(int app_id, int how, int reason, int core_dump);

int ps5_game_launch(void) {
    static int init = -1;
    app_launch_ctx_t ctx;
    char *argv[1] = {NULL};
    int err, app;
    if (init != 0) init = sceUserServiceInitialize(NULL);
    memset(&ctx, 0, sizeof(ctx));
    if ((err = sceUserServiceGetForegroundUser(&ctx.user_id)) != 0) return err;
    app = sceSystemServiceGetAppIdOfRunningBigApp(); /* the launcher app: one big app at a time */
    if (app > 0) {
        if ((err = sceSystemServiceKillApp(app, -1, 0, 0)) != 0) return err;
        sleep(2);
    }
    err = sceSystemServiceLaunchApp(GTA6_OFFSETS[0].title_id, argv, &ctx);
    return err < 0 ? err : 0;
}
#else
int ps5_game_launch(void) { return -1; }
#endif

uint32_t ps5_game_version(void) {
    if (!g_game.off) find_game();
    return g_game.off ? g_game.off->game_version : 0;
}

static void local_vehicle(uint64_t now, ngm_player_state *out, float pos[3], float *heading);
static void local_pose(uint64_t now, ngm_player_state *out);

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
    if (now - g_game.last_verify_ms >= 2000) {
        /* Reading a finished game's pid can still succeed with foreign data
         * (proven after a restart), so check the version signature again. */
        uint64_t v = 0;
        g_game.last_verify_ms = now;
        if (game_read(g_game.off->sig_addr, &v, 8) != 0 || v != g_game.off->sig_value) {
            printf("[NextGenM] game (pid %d) is gone, searching again\n", g_game.pid);
            g_game.off = NULL;
            g_game.pid = -1;
            g_game.have_prev = 0;
            return 0;
        }
    }
    if (game_read(g_game.off->player_pos, pos, sizeof(pos)) != 0) {
        g_game.off = NULL; /* game closed or restarted */
        g_game.have_prev = 0;
        return 0;
    }
    if (!(isfinite(pos[0]) && isfinite(pos[1]) && isfinite(pos[2])) || (pos[0] == 0 && pos[1] == 0)) return 0;

    /* Health, weapon, aiming and vehicle condition: their game addresses are
     * not known yet, so they go out as "unknown" (other players see defaults). */
    ngm_state_init(out);
    { /* the player's own facing, from its matrix (proven layout, gta6_ped_read) */
        uint64_t ped = 0;
        float ppos[3], h;
        if (game_read(g_game.off->ped.player_ped, &ped, 8) == 0 && ped &&
            gta6_ped_read(g_game.pid, ped, ppos, &h) == 0 && isfinite(h))
            g_game.heading = h;
    }
    local_vehicle(now, out, pos, &g_game.heading); /* in our own vehicle: its position and rotation */
    memcpy(out->pos, pos, sizeof(pos));
    if (g_game.have_prev && now > g_game.prev_ms) {
        float dt = (float)(now - g_game.prev_ms) / 1000.0f;
        int i;
        for (i = 0; i < 3; i++) out->vel[i] = (pos[i] - g_game.prev[i]) / dt;
        if (fabsf(out->vel[0]) > 999 || fabsf(out->vel[1]) > 999 || fabsf(out->vel[2]) > 999)
            memset(out->vel, 0, sizeof(out->vel)); /* teleport/respawn */
        if (!(out->flags & NGM_FLAG_IN_VEHICLE) && out->vel[0] * out->vel[0] + out->vel[1] * out->vel[1] > 30.0f)
            out->flags |= NGM_FLAG_SPRINTING;
    }
    local_pose(now, out);
    out->heading = g_game.heading;
    memcpy(g_game.prev, pos, sizeof(pos));
    g_game.prev_ms = now;
    g_game.have_prev = 1;
    return 1;
}

/* ------------------------------------------------------------ remote players
 * Every remote player is a Jason ped created through the game's creation
 * queue (gta6_ped.c). The game walks it: each update ngm_loco decides whether
 * it gets a new "go straight to" order (aimed a little ahead, at a pace from
 * the player's speed), a turn, or - when far off - a direct placement. A ped
 * whose player left is deleted. Without the natives (unknown handlers) the
 * ped is placed directly instead, as before. */

#define MAX_PEDS 32
#define STEP_MS 100           /* steer remotes this often between snapshots */
#define STEP_MAX_AGE_MS 2000  /* not from a state older than this: the player is gone */

typedef struct remote_ped {
    uint64_t ped;   /* address in the game, 0 = slot unused */
    uint16_t id;    /* remote player id */
    gta6_ref ref;   /* script reference for natives */
    int have_ref;
    int fails; /* orders failed in a row (log only the first) */
    ngm_loco loco;
    /* the copy of this player's own vehicle (0 = none) */
    uint64_t car, car_model;
    gta6_ref car_ref;
    uint64_t car_try_ms; /* last creation attempt */
    uint64_t snap_log_ms; /* vehicle copy set in place: counted, logged every 10 s */
    float yaw_rate;       /* the sender's turn rate (rad/s), from its last two states */
    int engine_on;        /* engine of the copy started */
    int snaps;
    int car_fails;
    /* the vehicle we seated the ped in (0 = on foot) */
    uint64_t seated;
    int seat;
    uint64_t seat_check_ms;
    /* the newest network state, kept so the ped and its vehicle are steered
       between snapshots too (dead reckoning from its age) */
    ngm_player_state last;
    uint64_t last_ms, step_ms;
    int have_last;
    /* jump and crouch */
    int was_jumping, was_crouching;
    uint64_t jump_ms, duck_ms, pose_ms;
    int stand_jump; /* jump from standing: 1 run state set, 2 the game reports it jumping, 3 landed */
    int pose_seen; /* what the ped reports: bit 0 jumping, bit 1 ducking, bit 2 read once (logged on change) */
} remote_ped;

/* The local player's vehicle, polled every 500 ms (natives). */
static struct {
    int pid;
    uint64_t ped;      /* player ped the reference belongs to */
    gta6_ref ref;
    uint64_t veh;      /* 0 = on foot */
    gta6_ref veh_ref;
    int seat;
    uint64_t poll_ms;
    uint64_t pose_ms; /* jump/crouch polled every 100 ms */
    int jumping, ducking;
} g_local = {-1, 0, {{0}}, 0, {{0}}, 0, 0, 0, 0, 0};

static uint16_t g_my_id; /* our player id on the server (for "riding in our car") */

void ps5_game_set_player_id(uint16_t id) { g_my_id = id; }

static remote_ped g_peds[MAX_PEDS];
static int g_peds_pid = -1;
static uint64_t g_models[MAX_PEDS]; /* model chosen by the server, by id (for re-creating after a restart) */

/* What we created, on disk: when this payload is replaced while the game keeps
   running, the next one removes our leftovers instead of leaving them standing. */
#define ENTITIES_FILE "/data/nextgenm/entities.txt"
static int g_entities_dirty, g_leftovers_pid = -1;
static uint64_t g_entities_saved_ms;
static int g_natives_ok = 0; /* 1 = natives checked for this process, -1 = unusable */
static int g_vehicles_ok = 0; /* same for the vehicle functions */

static void entities_save(void) {
    FILE *f = fopen(ENTITIES_FILE, "w");
    int i;
    if (!f) return;
    fprintf(f, "pid %d\n", g_game.pid);
    for (i = 0; i < MAX_PEDS; i++) {
        if (g_peds[i].ped)
            fprintf(f, "ped %llx %llx\n", (unsigned long long)g_peds[i].ped,
                    (unsigned long long)gta6_entity_model(g_game.pid, g_peds[i].ped));
        if (g_peds[i].car) fprintf(f, "veh %llx %llx\n", (unsigned long long)g_peds[i].car,
                                   (unsigned long long)g_peds[i].car_model);
    }
    fclose(f);
}

/* Once per game process: delete what an earlier payload left in it. */
static void leftovers_remove(void) {
    FILE *f;
    char kind[8];
    unsigned long long a, model;
    int pid = -1, peds = 0, vehs = 0;
    uint64_t player = 0, player_veh = 0;
    g_leftovers_pid = g_game.pid;
    f = fopen(ENTITIES_FILE, "r");
    if (!f) return;
    if (fscanf(f, "pid %d\n", &pid) != 1 || pid != g_game.pid) { /* another game process: all gone already */
        fclose(f);
        return;
    }
    if (game_read(g_game.off->ped.player_ped, &player, 8) == 0 && player) {
        gta6_ref ref;
        int seat;
        if (gta6_ped_ref(g_game.pid, g_game.off, player, &ref) == 0)
            gta6_ped_vehicle(g_game.pid, g_game.off, &ref, &player_veh, &seat);
    }
    while (fscanf(f, "%7s %llx", kind, &a) == 2) {
        if (!strcmp(kind, "ped")) {
            /* only if that slot still holds a ped of the model we made (an old
               address deleted blindly killed the payload); lines without a
               model (older payloads) are skipped */
            if (fscanf(f, "%*[ ]%llx", &model) == 1 && model && a && a != player &&
                gta6_entity_model(g_game.pid, a) == model && gta6_ped_delete(g_game.pid, g_game.off, a) == 0)
                peds++;
        } else if (!strcmp(kind, "veh") && fscanf(f, " %llx", &model) == 1) {
            uint64_t m = 0;
            float p[3], h;
            /* only if that slot still holds our model, and never the one we sit in */
            if (a && a != player_veh && gta6_veh_read(g_game.pid, a, p, &h, NULL, NULL, &m) == 0 && m == model) {
                printf("[NextGenM] leftover vehicle 0x%llx at %.0f %.0f: deleting\n", a, p[0], p[1]);
                if (gta6_veh_delete(g_game.pid, g_game.off, a) == 0) vehs++;
            }
        }
    }
    fclose(f);
    if (peds || vehs) printf("[NextGenM] removed leftovers of an earlier run: %d peds, %d vehicles\n", peds, vehs);
    g_entities_dirty = 1;
}

static void peds_check_process(void) {
    if (g_peds_pid != g_game.pid) { /* game restarted: old addresses are gone */
        memset(g_peds, 0, sizeof(g_peds));
        g_peds_pid = g_game.pid;
        g_natives_ok = 0;
        g_vehicles_ok = 0;
        memset(&g_local, 0, sizeof(g_local));
        g_local.pid = -1;
    }
    if (!g_natives_ok && g_game.off) {
        g_natives_ok = gta6_natives_ready(g_game.pid, g_game.off) == 0 ? 1 : -1;
        if (g_natives_ok < 0) printf("[NextGenM] natives unavailable, placing peds directly: %s\n", gta6_ped_error());
    }
    if (!g_vehicles_ok && g_natives_ok > 0) {
        g_vehicles_ok = gta6_vehicles_ready(g_game.pid, g_game.off) == 0 ? 1 : -1;
        if (g_vehicles_ok < 0) printf("[NextGenM] vehicles unavailable: %s\n", gta6_ped_error());
    }
    if (g_leftovers_pid != g_game.pid && g_vehicles_ok > 0) leftovers_remove();
}

/* Peds can only be made while the local player is in the world (the script
 * thread that runs our calls is idle while loading). */
static int player_in_world(void) {
    uint64_t ped = 0;
    return g_game.off && game_read(g_game.off->ped.player_ped, &ped, 8) == 0 && ped != 0;
}

static remote_ped *ped_of(uint16_t id) {
    int i;
    for (i = 0; i < MAX_PEDS; i++)
        if (g_peds[i].ped && g_peds[i].id == id) return &g_peds[i];
    return NULL;
}

static int ps5_remote_spawn(void *user, uint16_t id, const char *name, uint8_t platform, uint64_t model,
                            const ngm_player_state *s) {
    int i;
    remote_ped *r = NULL;
    (void)user;
    if (!model) model = GTA6_MODEL_JASON; /* a server script may choose another character */
    if (!g_game.off) return -1;
    peds_check_process();
    if (ped_of(id)) return 0;
    if (!player_in_world()) return -1; /* the core asks again with the next update */
    { /* creating blocks the payload for seconds when the game does not answer:
         after a failure wait before the next try, so the connection stays alive */
        static uint64_t fail_ms[MAX_PEDS];
        uint64_t now = mono_ms();
        if (fail_ms[id % MAX_PEDS] && now - fail_ms[id % MAX_PEDS] < 15000) return -1;
        fail_ms[id % MAX_PEDS] = 0;
        for (i = 0; i < MAX_PEDS && !r; i++)
            if (!g_peds[i].ped) r = &g_peds[i];
        if (!r) return -1;
        memset(r, 0, sizeof(*r));
        r->ped = gta6_ped_spawn(g_game.pid, g_game.off, model, s->pos, s->heading);
        if (!r->ped && model != GTA6_MODEL_JASON) { /* unknown to this game: the default instead */
            printf("[NextGenM] #%u %s: model %016llx not available (%s), using Jason\n", id, name,
                   (unsigned long long)model, gta6_ped_error());
            r->ped = gta6_ped_spawn(g_game.pid, g_game.off, GTA6_MODEL_JASON, s->pos, s->heading);
        }
        if (!r->ped) {
            fail_ms[id % MAX_PEDS] = mono_ms();
            printf("[NextGenM] #%u %s: ped not created: %s\n", id, name, gta6_ped_error());
            g_game.last_verify_ms = 0; /* maybe the game is gone: check now */
            return -1;
        }
    }
    r->id = id;
    g_models[id % MAX_PEDS] = model;
    g_entities_dirty = 1;
    ngm_loco_reset(&r->loco);
    if (g_natives_ok > 0) {
        /* a fresh ped can take a moment to get its script reference; without
           one it is not touched (writing into a ped the game is still setting
           up is the likeliest cause of a crash seen once after a model change) */
        int tries;
        for (tries = 0; tries < 5 && !r->have_ref; tries++) {
            if (tries) usleep(100 * 1000);
            r->have_ref = gta6_ped_ref(g_game.pid, g_game.off, r->ped, &r->ref) == 0;
        }
        if (!r->have_ref) {
            printf("[NextGenM] #%u %s: new ped 0x%llx has no reference, removed: %s\n", id, name,
                   (unsigned long long)r->ped, gta6_ped_error());
            gta6_ped_delete(g_game.pid, g_game.off, r->ped);
            memset(r, 0, sizeof(*r));
            return -1;
        }
    }
    printf("[NextGenM] #%u %s (%s): ped 0x%llx%s\n", id, name, ngm_platform_name(platform),
           (unsigned long long)r->ped, r->have_ref ? "" : " (no reference: placed directly)");
    return 0;
}

/* ------------------------------------------------------------ vehicles */

static remote_ped *car_owner(uint64_t veh) {
    int i;
    for (i = 0; i < MAX_PEDS && veh; i++)
        if (g_peds[i].ped && g_peds[i].car == veh) return &g_peds[i];
    return NULL;
}

static void car_forget(remote_ped *r, int remove) {
    int i;
    if (!r->car) return;
    for (i = 0; i < MAX_PEDS; i++) /* peds seated in it are handled again on their next update */
        if (g_peds[i].seated == r->car) g_peds[i].seated = 0;
    if (remove && g_local.pid == g_game.pid && g_local.veh == r->car) {
        remove = 0; /* we sit in it: leave it to us instead of throwing us out */
        printf("[NextGenM] #%u: vehicle kept, we are in it\n", r->id);
    }
    if (remove && gta6_veh_delete(g_game.pid, g_game.off, r->car) != 0)
        printf("[NextGenM] #%u: vehicle not deleted: %s\n", r->id, gta6_ped_error());
    r->car = 0;
    r->car_model = 0;
    r->engine_on = 0;
    g_entities_dirty = 1;
}

/* The local player's vehicle (polled) and, for our own vehicle, its state in
 * place of the player's: position, heading, pitch, roll. A copy of someone
 * else's vehicle is reported as theirs (owner id); when we take its driver
 * seat it becomes ours. */
static void local_vehicle(uint64_t now, ngm_player_state *out, float pos[3], float *heading) {
    remote_ped *owner;
    peds_check_process();
    if (g_vehicles_ok <= 0) return;
    if (now - g_local.poll_ms >= 500) {
        uint64_t ped = 0, veh = 0;
        int seat = 0;
        g_local.poll_ms = now;
        if (game_read(g_game.off->ped.player_ped, &ped, 8) != 0 || !ped) return;
        if (g_local.pid != g_game.pid || g_local.ped != ped) { /* new process or player ped */
            g_local.pid = -1;
            if (gta6_ped_ref(g_game.pid, g_game.off, ped, &g_local.ref) != 0) return;
            g_local.pid = g_game.pid;
            g_local.ped = ped;
        }
        if (gta6_ped_vehicle(g_game.pid, g_game.off, &g_local.ref, &veh, &seat) != 0) return;
        if (veh != g_local.veh) {
            g_local.veh = 0;
            if (veh && gta6_ped_ref(g_game.pid, g_game.off, veh, &g_local.veh_ref) != 0) return;
            if (veh) printf("[NextGenM] in a vehicle (seat %d)\n", seat);
            else printf("[NextGenM] on foot\n");
        }
        g_local.veh = veh;
        g_local.seat = seat;
    }
    if (!g_local.veh) return;
    owner = car_owner(g_local.veh);
    if (owner && g_local.seat == NGM_SEAT_DRIVER) { /* we drive someone's copy: it is ours now */
        printf("[NextGenM] we took the copy of #%u's vehicle\n", owner->id);
        car_forget(owner, 0);
        owner = NULL;
    }
    out->flags |= NGM_FLAG_IN_VEHICLE;
    out->seat = (int8_t)g_local.seat;
    if (owner) {
        out->vehicle_owner = owner->id;
        out->vehicle_model = owner->car_model;
        return;
    }
    {
        float vpos[3], h, pitch, roll;
        uint64_t model = 0;
        if (gta6_veh_read(g_game.pid, g_local.veh, vpos, &h, &pitch, &roll, &model) != 0) return;
        memcpy(pos, vpos, sizeof(vpos));
        *heading = h;
        out->pitch = pitch;
        out->roll = roll;
        out->vehicle_model = model;
    }
}

/* A moving copy slows down between our pushes, so it is pushed more often
 * than a walking ped is steered; its rotation is only set when it points
 * more than this far (radians) off, one call less per step. */
#define STEP_VEH_MS 50
#define VEH_TURN_SET 0.1f
#define VEH_WHEELBASE 2.7f /* m, a typical car: turn rate -> front wheel angle */
#define VEH_MAX_LOCK 0.6f  /* rad, full steer [hypothesis] */

/* Handles a remote player who is in a vehicle. Returns 1 when the ped is (or
 * is being) seated, 0 to let it walk instead. */
static int remote_vehicle(remote_ped *r, const ngm_player_state *s, uint32_t age_ms) {
    const int pid = g_game.pid;
    const gta6_offsets *o = g_game.off;
    uint64_t now = mono_ms(), target = 0;
    const gta6_ref *tref = NULL;

    if (!(s->flags & NGM_FLAG_IN_VEHICLE) || (s->vehicle_owner == 0 && !s->vehicle_model)) {
        if (r->seated) { /* got out: put the ped next to where the player is now */
            r->seated = 0;
            ngm_loco_reset(&r->loco);
            gta6_ped_snap(pid, o, &r->ref, s->pos, s->heading);
        }
        return 0; /* their vehicle copy stays parked */
    }

    if (s->vehicle_owner == 0) { /* their own vehicle: our copy of it */
        float cpos[3], h, pitch, roll;
        ngm_drive_cmd c;
        if (r->car && r->car_model != s->vehicle_model) car_forget(r, 1);
        if (!r->car) {
            if (r->car_fails && now - r->car_try_ms < 15000) return r->seated != 0;
            r->car_try_ms = now;
            if (r->car_fails) { /* the last request may have answered late: take that vehicle */
                uint64_t skip[MAX_PEDS + 1];
                int n = 0, i;
                for (i = 0; i < MAX_PEDS; i++)
                    if (g_peds[i].ped && g_peds[i].car) skip[n++] = g_peds[i].car;
                if (g_local.pid == pid && g_local.veh) skip[n++] = g_local.veh;
                r->car = gta6_veh_find(pid, o, s->vehicle_model, s->pos, 15.0f, skip, n);
                if (r->car) printf("[NextGenM] #%u: took the vehicle a late request left: 0x%llx\n", r->id,
                                   (unsigned long long)r->car);
            }
            if (!r->car) r->car = gta6_veh_spawn(pid, o, s->vehicle_model, s->pos, s->heading);
            if (r->car && gta6_ped_ref(pid, o, r->car, &r->car_ref) != 0) {
                gta6_veh_delete(pid, o, r->car);
                r->car = 0;
            }
            if (!r->car) {
                if (r->car_fails++ == 0)
                    printf("[NextGenM] #%u: vehicle %016llx not created: %s\n", r->id,
                           (unsigned long long)s->vehicle_model, gta6_ped_error());
                return 0;
            }
            r->car_fails = 0;
            r->car_model = s->vehicle_model;
            g_entities_dirty = 1;
            printf("[NextGenM] #%u: vehicle %016llx -> 0x%llx\n", r->id, (unsigned long long)s->vehicle_model,
                   (unsigned long long)r->car);
        }
        if (gta6_veh_read(pid, r->car, cpos, &h, &pitch, &roll, NULL) == 0) {
            int a = ngm_drive_step(cpos, s, (float)age_ms / 1000.0f, &c);
            if (a == NGM_DRIVE_SNAP) r->snaps++;
            if (now - r->snap_log_ms >= 10000) {
                if (r->snaps) printf("[NextGenM] #%u: vehicle set in place %d times in 10 s\n", r->id, r->snaps);
                r->snaps = 0;
                r->snap_log_ms = now;
            }
            float turn = c.heading - h;
            while (turn > 3.14159265f) turn -= 6.2831853f;
            while (turn < -3.14159265f) turn += 6.2831853f;
            if (gta6_veh_can_look(pid) && !r->engine_on && gta6_veh_engine(pid, o, &r->car_ref) == 0) r->engine_on = 1;
            if (a == NGM_DRIVE_PUSH && fabsf(turn) < VEH_TURN_SET && gta6_veh_can_look(pid)) {
                /* pointing the right way: drive it through its wheels (they turn and
                   steer) instead of pushing the body */
                float fwd = c.vel[0] * cosf(h) + c.vel[1] * sinf(h), v = fabsf(fwd);
                float steer = atanf(VEH_WHEELBASE * r->yaw_rate / (v > 1.0f ? v : 1.0f)) / VEH_MAX_LOCK;
                if (fwd < 0) steer = -steer;
                steer = steer > 1.0f ? 1.0f : steer < -1.0f ? -1.0f : steer;
                if (gta6_veh_wheels(pid, o, &r->car_ref, fwd, steer) != 0 && r->fails++ == 0)
                    printf("[NextGenM] #%u: vehicle order failed: %s\n", r->id, gta6_ped_error());
            } else if (a != NGM_DRIVE_NONE &&
                gta6_veh_move(pid, o, &r->car_ref, a == NGM_DRIVE_SNAP ? c.pos : NULL, c.pitch, c.roll,
                              a == NGM_DRIVE_PUSH && fabsf(turn) < VEH_TURN_SET ? NAN : c.heading, c.vel) != 0 &&
                r->fails++ == 0)
                printf("[NextGenM] #%u: vehicle order failed: %s\n", r->id, gta6_ped_error());
        }
        target = r->car;
        tref = &r->car_ref;
    } else if (s->vehicle_owner == g_my_id) { /* riding in our vehicle */
        if (g_local.veh && g_local.pid == pid && s->seat != g_local.seat) {
            target = g_local.veh;
            tref = &g_local.veh_ref;
        }
    } else { /* riding in a third player's vehicle: in our copy of it */
        remote_ped *ow = ped_of(s->vehicle_owner);
        if (ow && ow->car) {
            target = ow->car;
            tref = &ow->car_ref;
        }
    }
    if (!target) return 0;

    if (r->seated != target || r->seat != s->seat || now - r->seat_check_ms >= 2000) {
        uint64_t in = 0;
        int seat = 0;
        r->seat_check_ms = now;
        if (r->seated == target && r->seat == s->seat &&
            gta6_ped_vehicle(pid, o, &r->ref, &in, &seat) == 0 && in == target && seat == s->seat)
            return 1; /* still seated */
        if (gta6_ped_into(pid, o, &r->ref, tref, s->seat) != 0) {
            printf("[NextGenM] #%u: not seated: %s\n", r->id, gta6_ped_error());
            r->seated = 0;
            return 0;
        }
        if (r->seated != target) printf("[NextGenM] #%u: seated in 0x%llx, seat %d\n", r->id, (unsigned long long)target, s->seat);
        r->seated = target;
        r->seat = s->seat;
    }
    return 1;
}

static void remote_step(remote_ped *r, uint32_t age_ms);

#define JUMP_HOLD_MS 700 /* no walk orders this long after a jump */
#define CROUCH_CHECK_MS 1000 /* how often a crouching ped is checked (and crouched again) */
#define STAND_SPEED 1.0f /* m/s: below this a jump counts as one from standing */
#define STAND_JUMP_MS 1200 /* longest a standing jump keeps the run state */

/* Jump and crouch of a ped on foot, from the player's flags. Returns 1 while
   a fresh jump should not get a walk order.
   TASK_JUMP works only on a ped that moves [proven: standing peds did not
   jump, walking/running/sprinting ones did]. From standing, the ped is put in
   the run state for the jump and back to idle when it lands [proven on a
   remote ped: jump flag, +0.16 m, 0.07 m moved; idle before the landing
   cancels the jump]. */
static int remote_pose(remote_ped *r, const ngm_player_state *s) {
    int jumping = !!(s->flags & NGM_FLAG_JUMPING), crouching = !!(s->flags & NGM_FLAG_CROUCHING);
    uint64_t now = r->step_ms;
    if (!gta6_pose_ready(g_game.pid, g_game.off)) return 0;
    if (jumping && !r->was_jumping) {
        int standing = hypotf(s->vel[0], s->vel[1]) < STAND_SPEED;
        if (standing) gta6_ped_motion(g_game.pid, g_game.off, &r->ref, GTA6_MOTION_RUN);
        if (gta6_ped_jump(g_game.pid, g_game.off, &r->ref) == 0) {
            r->jump_ms = now;
            r->stand_jump = standing;
        } else {
            printf("[NextGenM] #%u: jump failed: %s\n", r->id, gta6_ped_error());
            if (standing) gta6_ped_motion(g_game.pid, g_game.off, &r->ref, GTA6_MOTION_IDLE);
        }
    }
    if (crouching != r->was_crouching) {
        printf("[NextGenM] #%u: %s\n", r->id, crouching ? "crouches" : "stands up");
        gta6_ped_motion(g_game.pid, g_game.off, &r->ref, crouching ? GTA6_MOTION_CROUCH_IDLE : GTA6_MOTION_IDLE);
        r->duck_ms = now;
    }
    r->was_jumping = jumping;
    r->was_crouching = crouching;
    if (now - r->pose_ms >= (jumping || r->stand_jump ? 50u : 250u)) {
        int j = 0, d = 0, seen;
        r->pose_ms = now;
        if (gta6_ped_pose(g_game.pid, g_game.off, &r->ref, r->ped, &j, &d) == 0) {
            if ((seen = j | d << 1 | 4) != r->pose_seen) { /* log what the game reports for the ped (proof) */
                printf("[NextGenM] #%u: ped reports jumping=%d ducking=%d\n", r->id, j, d);
                r->pose_seen = seen;
            }
            if (r->stand_jump == 1 && j) r->stand_jump = 2;
            if (r->stand_jump == 2 && !j) r->stand_jump = 3; /* landed */
            /* crouch lost (a snap, a jump): crouch again; standing up likewise */
            if (!j && !r->stand_jump && d != crouching && now - r->duck_ms >= CROUCH_CHECK_MS) {
                gta6_ped_motion(g_game.pid, g_game.off, &r->ref, crouching ? GTA6_MOTION_CROUCH_IDLE : GTA6_MOTION_IDLE);
                r->duck_ms = now;
            }
        }
    }
    /* landed, or no landing seen in time: out of the run state */
    if (r->stand_jump == 3 || (r->stand_jump && now - r->jump_ms > STAND_JUMP_MS)) {
        gta6_ped_motion(g_game.pid, g_game.off, &r->ref, crouching ? GTA6_MOTION_CROUCH_IDLE : GTA6_MOTION_IDLE);
        r->stand_jump = 0;
        r->duck_ms = now;
    }
    return r->stand_jump || (r->jump_ms && now - r->jump_ms < JUMP_HOLD_MS);
}

static void ps5_remote_update(void *user, uint16_t id, const ngm_player_state *s) {
    remote_ped *r;
    (void)user;
    if (!g_game.off) return;
    peds_check_process();
    r = ped_of(id);
    if (!r) { /* lost with a game restart: make it again, at most every 3 s */
        static uint64_t last_try[MAX_PEDS];
        uint64_t now = mono_ms();
        if (now - last_try[id % MAX_PEDS] < 3000) return;
        last_try[id % MAX_PEDS] = now;
        ps5_remote_spawn(user, id, "(again)", NGM_PLATFORM_UNKNOWN, g_models[id % MAX_PEDS], s);
        return;
    }
    if (r->have_last) { /* turn rate for the copy's steering */
        uint64_t dt = mono_ms() - r->last_ms;
        float d = s->heading - r->last.heading;
        while (d > 3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        if (dt > 0 && dt < 1000) r->yaw_rate = d * 1000.0f / (float)dt;
    }
    r->last = *s;
    r->last_ms = mono_ms();
    r->have_last = 1;
    remote_step(r, 0);
}

/* Steers one remote player's ped (or vehicle) toward its state, age_ms after
   the state arrived: on every snapshot and, between them, from ps5_game_poll. */
static void remote_step(remote_ped *r, uint32_t age_ms) {
    const ngm_player_state *s = &r->last;
    float pos[3], heading;
    ngm_loco_cmd c;
    int rc = 0;
    uint16_t id = r->id;
    r->step_ms = mono_ms();
    if (!r->have_ref || gta6_ped_read(g_game.pid, r->ped, pos, &heading) != 0) {
        gta6_ped_place(g_game.pid, r->ped, s->pos, s->heading);
        return;
    }
    if (g_vehicles_ok > 0 && remote_vehicle(r, s, age_ms)) return; /* seated: the vehicle moves it */
    if (remote_pose(r, s)) return; /* mid-jump: a walk order now would cut the jump short [hypothesis] */
    switch (ngm_loco_step(&r->loco, pos, heading, s, age_ms, (uint32_t)r->step_ms, &c)) {
    case NGM_LOCO_WALK:
        rc = gta6_ped_walk(g_game.pid, g_game.off, &r->ref, c.target, c.blend, c.heading);
        break;
    case NGM_LOCO_TURN:
        rc = gta6_ped_turn(g_game.pid, g_game.off, &r->ref, c.heading);
        break;
    case NGM_LOCO_SNAP:
        rc = gta6_ped_snap(g_game.pid, g_game.off, &r->ref, c.target, c.heading);
        break;
    default:
        break;
    }
    if (rc != 0) { /* order not taken: try again next update */
        ngm_loco_reset(&r->loco);
        if (r->fails++ == 0) printf("[NextGenM] #%u: order failed: %s\n", id, gta6_ped_error());
        g_game.last_verify_ms = 0; /* maybe the game is gone: check now */
    } else if (r->fails) {
        printf("[NextGenM] #%u: orders work again (%d failed)\n", id, r->fails);
        r->fails = 0;
    }
}

static void ps5_remote_despawn(void *user, uint16_t id) {
    remote_ped *r;
    (void)user;
    peds_check_process();
    r = ped_of(id);
    printf("[NextGenM] despawn #%u\n", id);
    if (!r) return;
    car_forget(r, 1);
    g_entities_dirty = 1;
    if (g_natives_ok > 0 && gta6_ped_delete(g_game.pid, g_game.off, r->ped) == 0) {
        memset(r, 0, sizeof(*r));
        return;
    }
    /* could not delete: put it out of sight and forget it */
    {
        static const float park[3] = {0.0f, 0.0f, -300.0f};
        printf("[NextGenM] #%u: delete failed (%s), parked\n", id, gta6_ped_error());
        gta6_ped_place(g_game.pid, r->ped, park, 0);
        memset(r, 0, sizeof(*r));
    }
}

static void ps5_notify(void *user, const char *msg) {
    (void)user;
    /* TODO(system): show an on-screen notification. For now: payload log. */
    printf("[NextGenM] %s\n", msg);
}

static void ps5_chat(void *user, uint16_t from, const char *author, const char *text) {
    (void)user;
    /* TODO(game): draw a chat box. For now: payload log (client.log). */
    printf("[chat] %s%s: %s\n", author, from ? "" : " (server)", text);
}

/* The local player's script reference (for natives), fetched when needed. */
static int local_ref(void) {
    uint64_t ped = 0;
    if (!g_game.off || g_natives_ok <= 0) return -1;
    if (game_read(g_game.off->ped.player_ped, &ped, 8) != 0 || !ped) return -1;
    if (g_local.pid == g_game.pid && g_local.ped == ped) return 0;
    if (gta6_ped_ref(g_game.pid, g_game.off, ped, &g_local.ref) != 0) return -1;
    g_local.pid = g_game.pid;
    g_local.ped = ped;
    g_local.veh = 0; /* polled again by local_vehicle */
    return 0;
}

/* Our own jump (IS_PED_JUMPING) and crouch (collision height), polled
   every 100 ms. Without them: a jump guessed from rising fast, no crouch. */
static void local_pose(uint64_t now, ngm_player_state *out) {
    if (out->flags & NGM_FLAG_IN_VEHICLE) return;
    if (g_natives_ok > 0 && gta6_pose_ready(g_game.pid, g_game.off)) {
        if (now - g_local.pose_ms >= 100 && local_ref() == 0) {
            int j = 0, d = 0;
            g_local.pose_ms = now;
            if (gta6_ped_pose(g_game.pid, g_game.off, &g_local.ref, g_local.ped, &j, &d) == 0) {
                if (j != g_local.jumping || d != g_local.ducking)
                    printf("[NextGenM] we: jumping=%d ducking=%d\n", j, d);
                g_local.jumping = j;
                g_local.ducking = d;
            }
        }
        if (g_local.jumping) out->flags |= NGM_FLAG_JUMPING;
        if (g_local.ducking) out->flags |= NGM_FLAG_CROUCHING;
        return;
    }
    if (out->vel[2] > 2.5f) out->flags |= NGM_FLAG_JUMPING; /* a guess from the movement */
}

/* ngm:teleport from a server script: the player, or the vehicle it drives. */
static int ps5_teleport(void *user, const float pos[3], float heading) {
    (void)user;
    peds_check_process();
    if (local_ref() != 0) {
        printf("[NextGenM] teleport: player not available\n");
        return -1;
    }
    if (!isfinite(heading)) heading = g_game.heading;
    if (g_vehicles_ok > 0 && g_local.veh && g_local.seat == NGM_SEAT_DRIVER) {
        static const float still[3] = {0, 0, 0};
        if (gta6_veh_move(g_game.pid, g_game.off, &g_local.veh_ref, pos, 0, 0, heading, still) == 0) return 0;
    }
    if (gta6_ped_snap(g_game.pid, g_game.off, &g_local.ref, pos, heading) != 0) {
        printf("[NextGenM] teleport failed: %s\n", gta6_ped_error());
        return -1;
    }
    g_game.have_prev = 0; /* no huge velocity from the jump */
    printf("[NextGenM] teleported to %.1f %.1f %.1f\n", pos[0], pos[1], pos[2]);
    return 0;
}

/* ngm:spawnVehicle: a vehicle next to the player, the player at the wheel.
 * The previous one we made this way is removed (no pile of cars). */
static uint64_t g_own_car;
static int g_own_car_pid = -1;

static int ps5_spawn_vehicle(void *user, uint64_t model) {
    float pos[3], at[3];
    gta6_ref vref;
    uint64_t veh;
    (void)user;
    peds_check_process();
    if (g_vehicles_ok <= 0 || local_ref() != 0 || game_read(g_game.off->player_pos, pos, sizeof(pos)) != 0) {
        printf("[NextGenM] spawnVehicle: vehicles not available\n");
        return -1;
    }
    at[0] = pos[0] + 3.0f * cosf(g_game.heading);
    at[1] = pos[1] + 3.0f * sinf(g_game.heading);
    at[2] = pos[2] + 0.5f;
    veh = gta6_veh_spawn(g_game.pid, g_game.off, model, at, g_game.heading);
    if (!veh || gta6_ped_ref(g_game.pid, g_game.off, veh, &vref) != 0) {
        printf("[NextGenM] spawnVehicle %016llx failed: %s\n", (unsigned long long)model, gta6_ped_error());
        if (veh) gta6_veh_delete(g_game.pid, g_game.off, veh);
        return -1;
    }
    if (g_own_car && g_own_car_pid == g_game.pid && g_own_car != g_local.veh) gta6_veh_delete(g_game.pid, g_game.off, g_own_car);
    g_own_car = veh;
    g_own_car_pid = g_game.pid;
    if (gta6_ped_into(g_game.pid, g_game.off, &g_local.ref, &vref, NGM_SEAT_DRIVER) != 0)
        printf("[NextGenM] spawnVehicle: could not seat the player: %s\n", gta6_ped_error());
    printf("[NextGenM] vehicle %016llx -> 0x%llx\n", (unsigned long long)model, (unsigned long long)veh);
    return 0;
}

static void ps5_server_event(void *user, const char *name, const uint8_t *args, size_t len) {
    (void)user;
    (void)args;
    /* No client Lua on the console yet: other events are only logged. */
    printf("[NextGenM] server event %s (%u bytes of arguments)\n", name, (unsigned)len);
}

static void ps5_file_ready(void *user, const char *resource, const char *path, const char *local) {
    (void)user;
    printf("[NextGenM] file %s/%s ready: %s\n", resource, path, local);
}

void ps5_game_api(ngm_game_api *api) {
    memset(api, 0, sizeof(*api));
    api->get_local_state = ps5_get_local_state;
    api->remote_spawn = ps5_remote_spawn;
    api->remote_update = ps5_remote_update;
    api->remote_despawn = ps5_remote_despawn;
    api->notify = ps5_notify;
    api->chat = ps5_chat;
    api->teleport = ps5_teleport;
    api->spawn_vehicle = ps5_spawn_vehicle;
    api->server_event = ps5_server_event;
    api->file_ready = ps5_file_ready;
}

int ps5_game_install_hooks(ngm_menu *menu) {
    (void)menu;
    /* TODO(game): install menu/input/draw hooks for the supported game build. */
    return NGM_ERR_UNIMPLEMENTED;
}

void ps5_game_poll(ngm_menu *menu, uint64_t now_ms) {
    int i;
    uint64_t now = mono_ms();
    (void)menu;
    (void)now_ms;
    if (g_entities_dirty && g_game.off && now - g_entities_saved_ms >= 1000) {
        g_entities_dirty = 0;
        g_entities_saved_ms = now;
        entities_save();
    }
    /* between snapshots: keep steering every remote from its last state */
    if (g_game.off)
        for (i = 0; i < MAX_PEDS; i++) {
            remote_ped *r = &g_peds[i];
            if (r->ped && r->have_last && now - r->step_ms >= (r->car && r->seated == r->car ? STEP_VEH_MS : STEP_MS) &&
                now - r->last_ms < STEP_MAX_AGE_MS)
                remote_step(r, (uint32_t)(now - r->last_ms));
        }
    /* TODO(game): drain a lock-free queue filled by the game-thread hooks:
     *   button  -> ngm_menu_input(menu, ..., now_ms)
     *   "Online Mode" chosen -> ngm_menu_open(menu, now_ms)
     *   keyboard result -> ngm_menu_text(menu, text, now_ms)
     * and publish ngm_menu_view for the draw hook. */
}
