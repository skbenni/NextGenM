/* Creating and moving peds in GTA VI from the payload. See gta6_ped.h.
 *
 * How a call reaches the game (proven on PPSA38500 01.002.001, PID 189/201):
 *   - A 5-byte jmp at the start of PLAYER_PED_ID (which scripts call every
 *     frame on the script thread) enters a small cave. If the mailbox flag is
 *     5, the cave calls mailbox.fn(mailbox + 0x10) and sets the flag to 2.
 *     Creating peds from another thread crashed the game (Web Menu notes).
 *   - A SysV call stub lets the mailbox call ordinary functions.
 *   - The creation adapter (Web Menu, tools/stub/ped_create.c) queues the
 *     creation job and receives the new ped through the engine's callback.
 * Credits: GTA VI Web Menu (github.com/firmanjml/gta6-web-menu), built on
 * GTA VI Live Mods by 0x6162 (github.com/0xOthmanGTA/GTA6-Live-Mods) and
 * Basic Menu by XeMo (github.com/OnlyMoisties/basic-menu-src). */
#include "gta6_ped.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NGM_PS5
#include <time.h>
#include <unistd.h>
#include <ps5/kernel.h>
#endif

#define BASE 0x400000ull
#define MB_FLAG_IDLE 0u
#define MB_FLAG_DONE 2u
#define MB_FLAG_SCRIPT 5u
#define MB_ARGS 0x40
#define MB_RET 0xC0
#define MB_SCRATCH 0x90 /* model request handle; args stay below it */
/* Native calls use the rest of the mailbox page: its mapping ends at +0x200
 * (proven: maps), and +0x100..+0x200 was always zero in the game. */
#define MB_NCTX 0x100 /* native context, 0x48 bytes */
#define MB_NARGS 0x150 /* native arguments, 0x60 bytes */
#define MB_NRET 0x1B0 /* native result, 0x20 bytes */
#define MB_NOUT 0x1E0 /* 16-byte script reference out */
#define MB_END 0x200
#define CODE_PROT 4      /* the game's code mapping is execute-only (maps: "--x") */
#define JOB_SIZE 0x240
#define JOB_DESC 0x40
#define JOB_CALLBACKS 0x1B0

/* Offsets inside the adapter, from the Web Menu's generated header. */
#define AD_CREATED 0x9D
#define AD_COPY 0xCE
#define AD_DROP 0xD9
#define AD_READY 0xEE

static char g_err[160];

const char *gta6_ped_error(void) { return g_err; }

/* Waits inside a creation can take seconds: let the caller keep its
   connection alive meanwhile (see gta6_set_idle). */
static void (*g_idle)(void *);
static void *g_idle_user;
void gta6_set_idle(void (*fn)(void *), void *user) {
    g_idle = fn;
    g_idle_user = user;
}
#ifdef NGM_PS5
static void idle_wait(unsigned us) {
    if (g_idle) g_idle(g_idle_user);
    usleep(us);
}
#endif

static void set_err(const char *msg) { snprintf(g_err, sizeof(g_err), "%s", msg); }

static const uint8_t SITE_ORIG[6] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57};

static const uint8_t THUNK_CODE[55] = {
    0x53, 0x48, 0x89, 0xFB, 0x48, 0x8B, 0x03, 0xFF, 0x70, 0x40, 0xFF, 0x70, 0x38, 0x48, 0x8B, 0x78, 0x08, 0x48, 0x8B,
    0x70, 0x10, 0x48, 0x8B, 0x50, 0x18, 0x48, 0x8B, 0x48, 0x20, 0x4C, 0x8B, 0x40, 0x28, 0x4C, 0x8B, 0x48, 0x30, 0x48,
    0x8B, 0x00, 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x10, 0x48, 0x8B, 0x4B, 0x08, 0x48, 0x89, 0x01, 0x5B, 0xC3};

static const uint8_t ADAPTER_CODE[244] = {
    0x41, 0x55, 0x41, 0x54, 0x49, 0x89, 0xfc, 0x55, 0x53, 0x51, 0x48, 0x8b, 0x07, 0x48, 0x8b, 0x28, 0x48, 0x8b, 0x58,
    0x10, 0x48, 0x8d, 0xbd, 0x10, 0x6f, 0x6b, 0x0e, 0x48, 0x8d, 0x85, 0x50, 0x10, 0x00, 0x00, 0xff, 0xd0, 0x49, 0x8b,
    0x04, 0x24, 0x48, 0x83, 0x78, 0x08, 0x00, 0x74, 0x22, 0xf0, 0xff, 0x4b, 0x14, 0x75, 0x0e, 0x48, 0x8b, 0x03, 0x48,
    0x89, 0xdf, 0x48, 0x05, 0xa0, 0x4c, 0x3a, 0x00, 0xff, 0xd0, 0x49, 0x8b, 0x44, 0x24, 0x08, 0x48, 0xc7, 0x00, 0x01,
    0x00, 0x00, 0x00, 0xeb, 0x35, 0x48, 0x83, 0xc4, 0x80, 0x48, 0x8d, 0xb3, 0xb0, 0x01, 0x00, 0x00, 0xb9, 0x20, 0x00,
    0x00, 0x00, 0x48, 0x89, 0xe7, 0x48, 0x8d, 0x85, 0x90, 0x22, 0xaf, 0x02, 0xf3, 0xa5, 0xbe, 0x01, 0x00, 0x00, 0x00,
    0x48, 0x8d, 0x7b, 0x40, 0xff, 0xd0, 0x48, 0x83, 0xec, 0x80, 0x89, 0xc1, 0x49, 0x8b, 0x44, 0x24, 0x08, 0x48, 0x89,
    0x08, 0x5a, 0x48, 0x8d, 0x85, 0x00, 0x10, 0x00, 0x00, 0x48, 0x8d, 0xbd, 0x10, 0x6f, 0x6b, 0x0e, 0x5b, 0x5d, 0x41,
    0x5c, 0x41, 0x5d, 0xff, 0xe0, 0x48, 0x8b, 0x07, 0x89, 0xf1, 0x48, 0x89, 0x50, 0x08, 0x48, 0xf7, 0xda, 0x48, 0x89,
    0x48, 0x18, 0x19, 0xd2, 0x83, 0xc2, 0x02, 0x89, 0x50, 0x10, 0xc3, 0x48, 0x8b, 0x07, 0x89, 0xf1, 0x48, 0x89, 0x48,
    0x18, 0x8b, 0x50, 0x10, 0x85, 0xd2, 0x75, 0x07, 0xc7, 0x40, 0x10, 0x02, 0x00, 0x00, 0x00, 0xc3, 0x48, 0x8b, 0x06,
    0x48, 0x89, 0x07, 0xf0, 0xff, 0x40, 0x14, 0xc3, 0x48, 0x8b, 0x3f, 0xf0, 0xff, 0x4f, 0x14, 0x75, 0x0b, 0x48, 0x8b,
    0x07, 0x48, 0x05, 0xa0, 0x4c, 0x3a, 0x00, 0xff, 0xe0, 0xc3, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3};

static void put32(uint8_t *b, size_t off, uint32_t v) { memcpy(b + off, &v, 4); }
static void put64(uint8_t *b, size_t off, uint64_t v) { memcpy(b + off, &v, 8); }

/* The packed position the game uses: local float x, y, z, then int16 sector
 * x, y; world = sector * 32 + local, sector truncated toward zero (as the
 * game stores the player). Fills 16 bytes. */
static void pack_pos(uint8_t *b, const float pos[3]) {
    int16_t sx = (int16_t)(pos[0] / 32.0f), sy = (int16_t)(pos[1] / 32.0f);
    float local[3] = {pos[0] - 32.0f * sx, pos[1] - 32.0f * sy, pos[2]};
    memcpy(b, local, 12);
    memcpy(b + 12, &sx, 2);
    memcpy(b + 14, &sy, 2);
}

/* Rotation rows as the game stores them (checked on the player): right =
 * (sin h, -cos h, 0), forward = (cos h, sin h, 0), up = (0, 0, 1). The 4th
 * float of each row is kept from `old` (its meaning is unknown). */
static void rot_rows(uint8_t *rows, const uint8_t *old, float heading) {
    float s = sinf(heading), c = cosf(heading);
    float r[12] = {s, -c, 0, 0, c, s, 0, 0, 0, 0, 1, 0};
    int i;
    for (i = 0; i < 3; i++) {
        if (old) memcpy(&r[4 * i + 3], old + 16 * i + 12, 4);
    }
    memcpy(rows, r, sizeof(r));
}

#ifdef NGM_PS5

static uint64_t ms_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

static int rd(int pid, uint64_t a, void *b, size_t n) { return kernel_proc_copyout(pid, (intptr_t)a, b, n); }
static int wr(int pid, uint64_t a, const void *b, size_t n) {
    return kernel_proc_copyin(pid, (void *)b, (intptr_t)a, n);
}
static uint64_t rd64(int pid, uint64_t a) {
    uint64_t v = 0;
    return rd(pid, a, &v, 8) == 0 ? v : 0;
}

static int wr_verified(int pid, uint64_t a, const void *b, size_t n) {
    uint8_t chk[320];
    if (n > sizeof(chk) || wr(pid, a, b, n) != 0 || rd(pid, a, chk, n) != 0) return -1;
    return memcmp(chk, b, n) == 0 ? 0 : -1;
}

/* Writes into the execute-only code mapping: one 16 KiB page made writable,
 * written, verified and set back to execute-only. */
static int wr_code(int pid, uint64_t a, const void *b, size_t n) {
    uint64_t page = a & ~0x3FFFull;
    int rc;
    if (((a + n - 1) & ~0x3FFFull) != page) return -1;
    if (kernel_mprotect(pid, (intptr_t)page, 0x4000, 7) != 0) return -1;
    rc = wr_verified(pid, a, b, n);
    kernel_mprotect(pid, (intptr_t)page, 0x4000, CODE_PROT);
    return rc;
}

static int all_zero_or(const uint8_t *cur, const uint8_t *want, size_t n) {
    size_t i;
    if (memcmp(cur, want, n) == 0) return 1;
    for (i = 0; i < n; i++)
        if (cur[i]) return 0;
    return 1;
}

static void build_cave(uint8_t *c, const gta6_offsets *o) {
    static const uint8_t body[63] = {
        0x83, 0x38, MB_FLAG_SCRIPT, 0x75, 0x3A,                                           /* cmp [rax],5 ; jne out */
        0x53, 0x57, 0x56, 0x52, 0x51, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53,     /* push */
        0x48, 0x89, 0xC3, 0xB8, MB_FLAG_SCRIPT, 0, 0, 0, 0xBA, 0x03, 0, 0, 0,             /* rbx=rax eax=5 edx=3 */
        0xF0, 0x0F, 0xB1, 0x13, 0x75, 0x0D,                                               /* lock cmpxchg ; jne */
        0x48, 0x8D, 0x7B, 0x10, 0xFF, 0x53, 0x08,                                         /* call [rbx+8](rbx+16) */
        0xC7, 0x03, MB_FLAG_DONE, 0, 0, 0,                                                /* [rbx]=2 */
        0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x59, 0x5A, 0x5E, 0x5F, 0x5B};    /* pop */
    uint64_t back = o->ped.script_site + 6;
    c[0] = 0x48;
    c[1] = 0xB8; /* mov rax, mailbox */
    memcpy(c + 2, &o->ped.mailbox, 8);
    memcpy(c + 10, body, sizeof(body));
    memcpy(c + 73, SITE_ORIG, 6); /* the displaced instructions */
    c[79] = 0x48;
    c[80] = 0xB8;
    memcpy(c + 81, &back, 8);
    c[89] = 0xFF;
    c[90] = 0xE0; /* jmp rax */
}

/* Installs hook, call stub and adapter once per game process. */
static int ensure_hook(int pid, const gta6_offsets *o) {
    static int hooked_pid = -1;
    uint8_t site[6], jmp[5], cave[91], cur[244];
    int32_t rel = (int32_t)(o->ped.script_cave - (o->ped.script_site + 5));
    uint32_t idle = MB_FLAG_IDLE;
    if (hooked_pid == pid) return 0;
    jmp[0] = 0xE9;
    memcpy(jmp + 1, &rel, 4);
    build_cave(cave, o);
    if (rd(pid, o->ped.script_site, site, 6) != 0) return set_err("hook: site not readable"), -1;
    if (memcmp(site, jmp, 5) == 0) {
        if (rd(pid, o->ped.script_cave, cur, 91) != 0 || memcmp(cur, cave, 91) != 0)
            return set_err("hook: foreign code in the cave"), -1;
        hooked_pid = pid;
        return 0;
    }
    if (memcmp(site, SITE_ORIG, 6) != 0) return set_err("hook: unexpected bytes (another patch?)"), -1;
    if (rd(pid, o->ped.script_cave, cur, 91) != 0 || !all_zero_or(cur, cave, 91) ||
        rd(pid, o->ped.thunk, cur, 55) != 0 || !all_zero_or(cur, THUNK_CODE, 55) ||
        rd(pid, o->ped.adapter, cur, 244) != 0 || !all_zero_or(cur, ADAPTER_CODE, 244))
        return set_err("hook: target area not empty"), -1;
    if (wr(pid, o->ped.mailbox, &idle, 4) != 0 || wr_code(pid, o->ped.script_cave, cave, 91) != 0 ||
        wr_code(pid, o->ped.thunk, THUNK_CODE, 55) != 0 || wr_code(pid, o->ped.adapter, ADAPTER_CODE, 244) != 0 ||
        wr_code(pid, o->ped.script_site, jmp, 5) != 0) /* last: only now can the game enter the cave */
        return set_err("hook: write failed"), -1;
    hooked_pid = pid;
    return 0;
}

/* fn(mailbox + 0x10) on the script thread; returns ret[0] in *out. */
static int mb_call(int pid, const gta6_offsets *o, uint64_t fn, const uint64_t *args, int n, uint64_t *out) {
    uint64_t mb = o->ped.mailbox, t0;
    uint8_t argbuf[MB_SCRATCH - MB_ARGS] = {0}, ret[0x40] = {0};
    struct {
        uint64_t fn, args, ret;
        uint32_t argc, nret;
    } head = {fn, mb + MB_ARGS, mb + MB_RET, (uint32_t)n, 1};
    uint32_t flag = 0, go = MB_FLAG_SCRIPT;
    if (n * 8 > (int)sizeof(argbuf)) return -1;
    if (rd(pid, mb, &flag, 4) != 0 || (flag != MB_FLAG_IDLE && flag != MB_FLAG_DONE))
        return set_err("mailbox busy"), -1;
    memcpy(argbuf, args, 8 * (size_t)n);
    if (wr(pid, mb + MB_ARGS, argbuf, sizeof(argbuf)) != 0 || wr(pid, mb + MB_RET, ret, sizeof(ret)) != 0 ||
        wr(pid, mb + 8, &head, sizeof(head)) != 0 || wr(pid, mb, &go, 4) != 0)
        return set_err("mailbox: write failed"), -1;
    t0 = ms_now();
    while (ms_now() - t0 < 3000) {
        if (rd(pid, mb, &flag, 4) != 0) return -1;
        if (flag == MB_FLAG_DONE) return out ? rd(pid, mb + MB_RET, out, 8) : 0;
        idle_wait(1000);
    }
    if (flag == MB_FLAG_SCRIPT) { /* never taken: withdraw it */
        uint32_t idle = MB_FLAG_IDLE;
        wr(pid, mb, &idle, 4);
        return set_err("game did not take the call (paused or in a menu?)"), -1;
    }
    return set_err("call did not finish in the game"), -1;
}

static int call_fn(int pid, const gta6_offsets *o, uint64_t fn, const uint64_t *a, int n, uint64_t *out) {
    uint64_t args[9] = {fn};
    int i;
    for (i = 0; i < n && i < 8; i++) args[1 + i] = a[i];
    return mb_call(pid, o, o->ped.thunk, args, 9, out);
}

/* model hash -> model id through the archetype map (Basic Menu LookupModel). */
static int model_lookup(int pid, const gta6_offsets *o, uint64_t hash, uint32_t *model) {
    uint8_t bucket[0x58];
    uint32_t nbuckets = 0, n, i;
    uint64_t keys, vals, overflow;
    uint16_t noverflow;
    uint64_t map = o->ped.archetype_map;
    if (rd(pid, map + 4, &nbuckets, 4) != 0 || !nbuckets) return -1;
    if (rd(pid, map + 8 + (hash % nbuckets) * sizeof(bucket), bucket, sizeof(bucket)) != 0) return -1;
    memcpy(&n, bucket + 4, 4);
    memcpy(&keys, bucket + 8, 8);
    memcpy(&vals, bucket + 0x18, 8);
    memcpy(&overflow, bucket + 0x48, 8);
    memcpy(&noverflow, bucket + 0x50, 2);
    for (i = 0; i < n && i < 4096 && keys && vals; i++) {
        if (rd64(pid, keys + 8ull * i) == hash) return rd(pid, vals + 4ull * i, model, 4);
    }
    for (i = 0; i < noverflow && overflow; i++) {
        if (rd64(pid, overflow + 16ull * i) == hash) return rd(pid, overflow + 16ull * i + 8, model, 4);
    }
    return 1;
}

uint64_t gta6_ped_spawn(int pid, const gta6_offsets *o, uint64_t model_hash, const float pos[3], float heading) {
    const uint64_t scr = o->ped.mailbox + MB_SCRATCH;
    struct {
        uint64_t request, model;
        uint8_t aux[16];
        uint64_t hash;
        uint32_t magic, pad;
    } s;
    uint8_t job[JOB_SIZE], player_rows[48];
    uint64_t block = 0, out = 0, ped = 0, t0, player;
    uint32_t model = 0, status = 0;
    int loaded = 0;
    g_err[0] = 0;
    if (ensure_hook(pid, o) != 0) return 0;
    if (model_lookup(pid, o, model_hash, &model) != 0) return set_err("unknown model"), 0;

    /* 1. request the model and wait until it is loaded */
    memset(&s, 0, sizeof(s));
    s.model = model;
    s.hash = model_hash;
    s.magic = 0x4E505356u;
    if (wr(pid, scr, &s, sizeof(s)) != 0) return set_err("request not writable"), 0;
    {
        uint64_t a[8] = {scr, scr + 8, o->ped.stream_ctx, 0, 9, 1, 0, scr + 0x10};
        if (call_fn(pid, o, o->ped.stream_request, a, 8, NULL) != 0) return 0;
    }
    t0 = ms_now();
    while (ms_now() - t0 < 6000) {
        uint16_t req = 0;
        uint64_t ra = 0, rb = 0;
        if (rd(pid, scr, &req, 2) != 0) break;
        if ((req & 0x3FFF) && call_fn(pid, o, o->ped.stream_ready_a, &scr, 1, &ra) == 0 && (ra & 0xFF) &&
            call_fn(pid, o, o->ped.stream_ready_b, &scr, 1, &rb) == 0 && (rb & 0xFF)) {
            loaded = 1;
            break;
        }
        idle_wait(30 * 1000);
    }
    if (!loaded) {
        set_err("model not loaded");
        goto release;
    }
    rd(pid, scr + 8, &s.model, 8); /* the id as the streamer encoded it */

    /* 2. the job block: header, creation descriptor, callbacks */
    {
        uint64_t a[2] = {JOB_SIZE, 16};
        if (call_fn(pid, o, o->ped.alloc_fn, a, 2, &block) != 0 || !block) {
            set_err("no memory in the game");
            goto release;
        }
    }
    player = rd64(pid, o->ped.player_ped);
    if (!player || rd(pid, player + 0x40, player_rows, sizeof(player_rows)) != 0) memset(player_rows, 0, 48);
    memset(job, 0, sizeof(job));
    put64(job, 0, BASE);
    put32(job, 20, 1); /* our reference */
    put64(job, 32, block);
    {
        uint8_t *d = job + JOB_DESC;
        float p4[4] = {pos[0], pos[1], pos[2] + 0.15f, 0};
        static const uint8_t tail[16] = {0xff, 0xff, 1, 0, 0, 0, 0, 0, 0xff, 0xff, 1, 0, 0xff, 0xff, 0xff, 0xff};
        d[0] = 1;
        put32(d, 4, 7);
        d[8] = 6;
        put32(d, 12, (uint32_t)s.model);
        rot_rows(d + 0x10, player_rows, heading);
        memcpy(d + 0x40, p4, 16);
        d[0x61] = d[0x62] = d[0x63] = d[0x64] = d[0x6d] = d[0x73] = 1;
        put64(d, 0x78, 0xdffffffffull);
        put64(d, 0xa4, 0x10);
        put32(d, 0x10c, 0x1FFFF);
        put64(d, 0x128, 0xffffffff0001ffffull);
        memcpy(d + 0x15c, tail, 16);
    }
    put64(job, JOB_CALLBACKS, block + 32);
    put64(job, JOB_CALLBACKS + 8, o->ped.adapter + AD_CREATED);
    put64(job, JOB_CALLBACKS + 16, o->ped.adapter + AD_COPY);
    put64(job, JOB_CALLBACKS + 24, o->ped.adapter + AD_DROP);
    put64(job, JOB_CALLBACKS + 0x48, o->ped.adapter + AD_READY);
    if (wr(pid, block, job, sizeof(job)) != 0) {
        set_err("job not writable");
        goto release;
    }

    /* 3. queue it and wait for the engine's callback */
    {
        uint64_t a[3] = {BASE, 0, block};
        if (mb_call(pid, o, o->ped.adapter, a, 3, &out) != 0) goto release;
    }
    if ((uint32_t)out == 0xFFFFFFFFu) {
        set_err("queue refused the model");
    } else {
        t0 = ms_now();
        while (ms_now() - t0 < 6000) {
            if (rd(pid, block + 16, &status, 4) != 0) break;
            if (status) break;
            idle_wait(20 * 1000);
        }
        if (status == 1) rd(pid, block + 8, &ped, 8);
        else set_err(status ? "game reported a creation error" : "no answer within 6 s");
    }
    {
        uint64_t a[3] = {BASE, 1, block}; /* drop our reference; the job keeps its own */
        mb_call(pid, o, o->ped.adapter, a, 3, NULL);
    }
release:
    call_fn(pid, o, o->ped.stream_release, &scr, 1, NULL);
    memset(&s, 0, sizeof(s));
    wr(pid, scr, &s, sizeof(s));
    return ped;
}

int gta6_ped_place(int pid, uint64_t ped, const float pos[3], float heading) {
    uint8_t m[64], old[48];
    if (!ped || rd(pid, ped + 0x40, old, sizeof(old)) != 0) return -1;
    rot_rows(m, old, heading);
    pack_pos(m + 48, pos);
    return wr(pid, ped + 0x40, m, sizeof(m));
}

/* ------------------------------------------------------------ natives
 * ABI (proven on 01.002.001): handler(ctx) on the script thread with
 * ctx = {args*, result*, i32 argc, u32 0, 0x30 zero bytes}. Each handler reads
 * its arguments at fixed offsets of the args block (read from its code). */

static int g_nat_pid = -1;

/* A handler is genuine if its "argc < 0" error path writes its native id:
 * cmp dword [rdi+0x10],0 ; (a move) ; js cold ; ... cold: mov r64, imm64(id). */
static int native_has_id(int pid, uint64_t h, uint64_t id) {
    uint8_t code[0x60], cold[16];
    int i, k;
    if (rd(pid, h, code, sizeof(code)) != 0) return 0;
    for (i = 0; i + 4 <= (int)sizeof(code); i++) {
        int64_t tgt = 0;
        int j;
        if (code[i] != 0x83 || code[i + 1] != 0x7F || code[i + 2] != 0x10 || code[i + 3] != 0x00) continue;
        for (j = i + 4; j < i + 16 && !tgt; j++) { /* the js may follow a register move */
            if (j + 2 <= (int)sizeof(code) && code[j] == 0x78) tgt = (int64_t)h + j + 2 + (int8_t)code[j + 1];
            else if (j + 6 <= (int)sizeof(code) && code[j] == 0x0F && code[j + 1] == 0x88) {
                int32_t rel;
                memcpy(&rel, code + j + 2, 4);
                tgt = (int64_t)h + j + 6 + rel;
            }
        }
        if (!tgt) return 0;
        if (rd(pid, (uint64_t)tgt, cold, sizeof(cold)) != 0) return 0;
        for (k = 0; k + 10 <= (int)sizeof(cold); k++) {
            uint64_t v;
            if ((cold[k] != 0x48 && cold[k] != 0x49) || cold[k + 1] < 0xB8 || cold[k + 1] > 0xBF) continue;
            memcpy(&v, cold + k + 2, 8);
            return v == id;
        }
        return 0;
    }
    return 0;
}

/* `call target` (E8 rel32) at site? */
static int calls_at(int pid, uint64_t site, uint64_t target) {
    uint8_t c[5];
    int32_t rel;
    if (rd(pid, site, c, 5) != 0 || c[0] != 0xE8) return 0;
    memcpy(&rel, c + 1, 4);
    return site + 5 + (int64_t)rel == target;
}

int gta6_natives_ready(int pid, const gta6_offsets *o) {
    const struct {
        uint64_t h, id;
        const char *name;
    } want[] = {
        {o->nat.go_straight, GTA6_NAT_TASK_GO_STRAIGHT_TO_COORD, "TASK_GO_STRAIGHT_TO_COORD"},
        {o->nat.achieve_heading, GTA6_NAT_TASK_ACHIEVE_HEADING, "TASK_ACHIEVE_HEADING"},
        {o->nat.coords_no_offset, GTA6_NAT_SET_ENTITY_COORDS_NO_OFFSET, "SET_ENTITY_COORDS_NO_OFFSET"},
        {o->nat.set_heading, GTA6_NAT_SET_ENTITY_HEADING, "SET_ENTITY_HEADING"},
        {o->nat.does_exist, GTA6_NAT_DOES_ENTITY_EXIST, "DOES_ENTITY_EXIST"},
        {o->nat.delete_ped, GTA6_NAT_DELETE_PED, "DELETE_PED"},
        {o->ped.script_site, GTA6_NAT_PLAYER_PED_ID, "PLAYER_PED_ID"},
    };
    size_t i;
    if (g_nat_pid == pid) return 0;
    if (ensure_hook(pid, o) != 0) return -1;
    for (i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        if (!native_has_id(pid, want[i].h, want[i].id)) {
            snprintf(g_err, sizeof(g_err), "native %s does not match this game version", want[i].name);
            return -1;
        }
    }
    if (!calls_at(pid, o->ped.script_site + 0x48, o->nat.ref_of))
        return set_err("reference function not found (PLAYER_PED_ID+0x48)"), -1;
    if (!calls_at(pid, o->nat.delete_ped + 0x103, o->nat.delete_entity))
        return set_err("delete function not found (DELETE_PED+0x103)"), -1;
    g_nat_pid = pid;
    return 0;
}

static int native_call(int pid, const gta6_offsets *o, uint64_t h, const void *args, size_t len, int argc,
                       void *ret, size_t retlen) {
    const uint64_t mb = o->ped.mailbox;
    uint8_t a[MB_NRET - MB_NARGS] = {0}, r[MB_NOUT - MB_NRET] = {0}, ctx[0x48] = {0};
    uint64_t p;
    if (len > sizeof(a) || retlen > sizeof(r) || g_nat_pid != pid) return -1;
    memcpy(a, args, len);
    p = mb + MB_NARGS;
    memcpy(ctx, &p, 8);
    p = mb + MB_NRET;
    memcpy(ctx + 8, &p, 8);
    memcpy(ctx + 0x10, &argc, 4);
    if (wr(pid, mb + MB_NARGS, a, sizeof(a)) != 0 || wr(pid, mb + MB_NRET, r, sizeof(r)) != 0 ||
        wr(pid, mb + MB_NCTX, ctx, sizeof(ctx)) != 0)
        return set_err("native: write failed"), -1;
    p = mb + MB_NCTX;
    if (call_fn(pid, o, h, &p, 1, NULL) != 0) return -1;
    return ret && retlen ? rd(pid, mb + MB_NRET, ret, retlen) : 0;
}

/* Game heading (radians, 0 = facing +y) from our atan2 convention (0 = +x), proven
 * with GET_ENTITY_HEADING: forward at 114.98 deg read back 0.4359 rad. */
static float game_heading(float h) { return h - 1.57079633f; }

int gta6_ped_ref(int pid, const gta6_offsets *o, uint64_t ped, gta6_ref *out) {
    const uint64_t dst = o->ped.mailbox + MB_NOUT;
    uint64_t a[3] = {ped, dst, 2};
    static const uint8_t zero[16];
    if (!ped || g_nat_pid != pid) return -1;
    if (wr(pid, dst, zero, 16) != 0 || call_fn(pid, o, o->nat.ref_of, a, 3, NULL) != 0 || rd(pid, dst, out->b, 16) != 0)
        return -1;
    return memcmp(out->b, zero, 16) ? 0 : (set_err("no reference"), -1);
}

int gta6_ped_read(int pid, uint64_t ped, float pos[3], float *heading) {
    uint8_t m[64];
    float f[2];
    int16_t sec[2];
    if (!ped || rd(pid, ped + 0x40, m, sizeof(m)) != 0) return -1;
    memcpy(f, m + 0x10, 8); /* forward row (cos h, sin h) */
    *heading = atan2f(f[1], f[0]);
    memcpy(pos, m + 0x30, 12);
    memcpy(sec, m + 0x3C, 4);
    pos[0] += 32.0f * sec[0];
    pos[1] += 32.0f * sec[1];
    return 0;
}

int gta6_ped_walk(int pid, const gta6_offsets *o, const gta6_ref *r, const float target[3], float blend, float heading) {
    /* TASK_GO_STRAIGHT_TO_COORD args (from its handler): ref +0, target +0x10,
     * blend +0x20, timeout +0x24, flag +0x28, +0x2C (0.25 as LeonidaMenu), heading +0x30 */
    uint8_t a[0x60] = {0};
    float v[4] = {target[0], target[1], target[2], 0}, f;
    int32_t timeout = -1;
    memcpy(a, r->b, 16);
    memcpy(a + 0x10, v, 16);
    f = blend < 0.0f ? 0.0f : blend > 3.0f ? 3.0f : blend;
    memcpy(a + 0x20, &f, 4);
    memcpy(a + 0x24, &timeout, 4);
    f = 0.25f;
    memcpy(a + 0x2C, &f, 4);
    f = isfinite(heading) ? game_heading(heading) : 40000.0f; /* 40000: no final heading */
    memcpy(a + 0x30, &f, 4);
    return native_call(pid, o, o->nat.go_straight, a, sizeof(a), 12, NULL, 0);
}

int gta6_ped_turn(int pid, const gta6_offsets *o, const gta6_ref *r, float heading) {
    /* TASK_ACHIEVE_HEADING: ref +0, heading +0x10, timeout ms +0x18 */
    uint8_t a[0x20] = {0};
    float f = game_heading(heading);
    int32_t ms = 1500;
    memcpy(a, r->b, 16);
    memcpy(a + 0x10, &f, 4);
    memcpy(a + 0x18, &ms, 4);
    return native_call(pid, o, o->nat.achieve_heading, a, sizeof(a), 4, NULL, 0);
}

int gta6_ped_snap(int pid, const gta6_offsets *o, const gta6_ref *r, const float pos[3], float heading) {
    /* SET_ENTITY_COORDS_NO_OFFSET: ref +0, pos +0x10, flags +0x20/+0x28/+0x30, +0x38;
     * SET_ENTITY_HEADING: ref +0, heading +0x10 */
    uint8_t a[0x40] = {0}, b[0x18] = {0};
    float v[4] = {pos[0], pos[1], pos[2], 0}, f = game_heading(heading);
    memcpy(a, r->b, 16);
    memcpy(a + 0x10, v, 16);
    memcpy(b, r->b, 16);
    memcpy(b + 0x10, &f, 4);
    if (native_call(pid, o, o->nat.coords_no_offset, a, sizeof(a), 8, NULL, 0) != 0) return -1;
    return native_call(pid, o, o->nat.set_heading, b, sizeof(b), 3, NULL, 0);
}

/* Jump and crouch (TASK_JUMP 0x0711A130, TASK_DUCK 0x07119D80, IS_PED_JUMPING
   0x070373F0, IS_PED_DUCKING 0x07039200): checked once per game process, on
   first use; without them the rest works as before. */
static int g_pose_pid = -1, g_pose_bad_pid = -1;

int gta6_pose_ready(int pid, const gta6_offsets *o) {
    if (g_pose_pid == pid) return 1;
    if (g_pose_bad_pid == pid || g_nat_pid != pid) return 0;
    if (native_has_id(pid, o->nat.jump, GTA6_NAT_TASK_JUMP) && native_has_id(pid, o->nat.motion, GTA6_NAT_FORCE_PED_MOTION_STATE) &&
        native_has_id(pid, o->nat.is_jumping, GTA6_NAT_IS_PED_JUMPING) && rd64(pid, o->nat.ped_pool)) {
        g_pose_pid = pid;
        return 1;
    }
    g_pose_bad_pid = pid;
    set_err("jump/crouch natives do not match this game version");
    return 0;
}

/* The ped's pool entry, cached per ped (a pool walk reads 180 slots). */
static struct {
    uint64_t ped, entry;
} g_entry[16];

static uint64_t ped_entry(int pid, const gta6_offsets *o, uint64_t ped) {
    uint64_t pool = rd64(pid, o->nat.ped_pool), ents;
    uint32_t sc[2]; /* stride, count */
    unsigned k = (unsigned)(ped >> 6) & 15;
    if (g_entry[k].ped == ped && rd64(pid, g_entry[k].entry + 8) == ped) return g_entry[k].entry;
    g_entry[k].ped = 0;
    if (!pool || !(ents = rd64(pid, pool)) || rd(pid, pool + 8, sc, 8) != 0 || sc[0] < 0x10 || sc[1] > 4096) return 0;
    for (uint32_t i = 0; i < sc[1]; i++) {
        uint64_t e = ents + (uint64_t)i * sc[0];
        if (rd64(pid, e + 8) == ped) {
            g_entry[k].ped = ped;
            g_entry[k].entry = e;
            return e;
        }
    }
    return 0;
}

int gta6_ped_pose(int pid, const gta6_offsets *o, const gta6_ref *r, uint64_t ped, int *jumping, int *ducking) {
    uint64_t v = 0, e, col; /* IS_PED_JUMPING: ref +0, 8-byte bool result */
    float h = 0;
    if (!gta6_pose_ready(pid, o) || native_call(pid, o, o->nat.is_jumping, r->b, 16, 2, &v, 8) != 0) return -1;
    *jumping = v != 0;
    /* IS_PED_DUCKING never reports the player's crouch; the collision height does. */
    if (!(e = ped_entry(pid, o, ped)) || !(col = rd64(pid, e + GTA6_PED_COLLISION)) ||
        rd(pid, col + GTA6_COLLISION_HEIGHT, &h, 4) != 0 || !(h > 0.3f && h < 1.5f))
        return set_err("crouch height not found"), -1;
    *ducking = h < 0.8f;
    return 0;
}

int gta6_ped_jump(int pid, const gta6_offsets *o, const gta6_ref *r) {
    uint8_t a[0x20] = {0}; /* the handler reads only the ref (+0) */
    if (!gta6_pose_ready(pid, o)) return -1;
    memcpy(a, r->b, 16);
    return native_call(pid, o, o->nat.jump, a, sizeof(a), 3, NULL, 0);
}

int gta6_ped_motion(int pid, const gta6_offsets *o, const gta6_ref *r, uint32_t state) {
    uint8_t a[0x30] = {0}; /* ref +0, state hash +0x10, then three cells left 0 */
    if (!gta6_pose_ready(pid, o)) return -1;
    memcpy(a, r->b, 16);
    memcpy(a + 0x10, &state, 4);
    return native_call(pid, o, o->nat.motion, a, sizeof(a), 6, NULL, 0);
}

int gta6_ped_delete(int pid, const gta6_offsets *o, uint64_t ped) {
    uint64_t ok = 0;
    if (!ped || g_nat_pid != pid) return -1;
    if (call_fn(pid, o, o->nat.delete_entity, &ped, 1, &ok) != 0) return -1;
    return (ok & 0xFF) ? 0 : (set_err("game refused the delete"), -1);
}

/* ------------------------------------------------------------ vehicles
 * Proven on 01.002.001 (docs/research/PPSA38500.md): the creation request
 * makes a vehicle at the requested place (status 5 = done), the new vehicle
 * appears in the vehicle pool, SET_PED_INTO_VEHICLE seats a ped, rotation is
 * in radians, and `remove` deletes it. Method from OpenLeonidaLoader's menu. */

static int g_veh_pid = -1;
static int g_look_pid = -1; /* engine, forward speed and steer natives checked for this game process */
static int g_vbuf_pid = -1;
static uint64_t g_vbuf; /* 0x200 bytes of game memory for the creation request */

int gta6_vehicles_ready(int pid, const gta6_offsets *o) {
    const struct {
        uint64_t h, id;
        const char *name;
    } want[] = {
        {o->veh.delete_vehicle, GTA6_NAT_DELETE_VEHICLE, "DELETE_VEHICLE"},
        {o->veh.using, GTA6_NAT_GET_VEHICLE_PED_IS_USING, "GET_VEHICLE_PED_IS_USING"},
        {o->veh.seat_using, GTA6_NAT_GET_SEAT_PED_IS_USING, "GET_SEAT_PED_IS_USING"},
        {o->veh.into_vehicle, GTA6_NAT_SET_PED_INTO_VEHICLE, "SET_PED_INTO_VEHICLE"},
        {o->veh.set_rotation, GTA6_NAT_SET_ENTITY_ROTATION, "SET_ENTITY_ROTATION"},
        {o->veh.set_velocity, GTA6_NAT_SET_ENTITY_VELOCITY, "SET_ENTITY_VELOCITY"},
        {o->veh.request_model, GTA6_NAT_REQUEST_MODEL, "REQUEST_MODEL"},
        {o->veh.model_unneeded, GTA6_NAT_SET_MODEL_AS_NO_LONGER_NEEDED, "SET_MODEL_AS_NO_LONGER_NEEDED"},
    };
    uint8_t sig[16];
    uint64_t pool;
    size_t i;
    if (g_veh_pid == pid) return 0;
    if (g_nat_pid != pid) return set_err("natives not ready"), -1;
    for (i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        if (!native_has_id(pid, want[i].h, want[i].id)) {
            snprintf(g_err, sizeof(g_err), "native %s does not match this game version", want[i].name);
            return -1;
        }
    }
    if (!calls_at(pid, o->veh.delete_vehicle + 0x54, o->veh.ptr_of))
        return set_err("reference lookup not found (DELETE_VEHICLE+0x54)"), -1;
    if (!calls_at(pid, o->veh.delete_vehicle + 0x11D, o->veh.layout) || !calls_at(pid, o->veh.remove + 0xF, o->veh.layout))
        return set_err("vehicle delete function does not match"), -1;
    if (rd(pid, o->veh.create, sig, sizeof(sig)) != 0 || memcmp(sig, o->veh.create_sig, sizeof(sig)) != 0)
        return set_err("vehicle creation function does not match"), -1;
    pool = rd64(pid, o->veh.pool);
    if (!pool) return set_err("no vehicle pool"), -1;
    g_veh_pid = pid;
    g_look_pid = native_has_id(pid, o->veh.engine_on, GTA6_NAT_SET_VEHICLE_ENGINE_ON) &&
                         native_has_id(pid, o->veh.forward_speed, GTA6_NAT_SET_VEHICLE_FORWARD_SPEED) &&
                         native_has_id(pid, o->veh.steer_bias, GTA6_NAT_SET_VEHICLE_STEER_BIAS)
                     ? pid
                     : -1;
    return 0;
}

int gta6_veh_can_look(int pid) { return g_veh_pid == pid && g_look_pid == pid; }

/* Argument layouts read from the handlers (0x0719ABF0, 0x071A6830, 0x0719E720):
   vehicle +0, then 8-byte cells. */
int gta6_veh_engine(int pid, const gta6_offsets *o, const gta6_ref *veh) {
    uint8_t a[0x28] = {0};
    int32_t yes = 1;
    if (!gta6_veh_can_look(pid)) return -1;
    memcpy(a, veh->b, 16);
    memcpy(a + 0x10, &yes, 4); /* on */
    memcpy(a + 0x18, &yes, 4); /* instantly */
    return native_call(pid, o, o->veh.engine_on, a, sizeof(a), 5, NULL, 0);
}

int gta6_veh_wheels(int pid, const gta6_offsets *o, const gta6_ref *veh, float speed, float steer) {
    uint8_t a[0x20] = {0};
    if (!gta6_veh_can_look(pid)) return -1;
    memcpy(a, veh->b, 16);
    memcpy(a + 0x10, &speed, 4);
    if (native_call(pid, o, o->veh.forward_speed, a, sizeof(a), 4, NULL, 0) != 0) return -1;
    memset(a + 0x10, 0, 0x10);
    memcpy(a + 0x10, &steer, 4);
    return native_call(pid, o, o->veh.steer_bias, a, 0x18, 3, NULL, 0);
}

/* Used slots of the vehicle pool as a bitmap (up to 4096 slots). */
typedef struct veh_pool {
    uint64_t items;
    uint32_t stride, count;
    uint8_t used[512];
} veh_pool;

static int pool_read(int pid, const gta6_offsets *o, veh_pool *p) {
    static uint32_t flags[4096];
    uint8_t h[0x28];
    uint64_t pool = rd64(pid, o->veh.pool), fl;
    uint32_t i;
    if (!pool || rd(pid, pool, h, sizeof(h)) != 0) return -1;
    memcpy(&p->items, h, 8);
    memcpy(&p->stride, h + 8, 4);
    memcpy(&p->count, h + 12, 4);
    memcpy(&fl, h + 0x20, 8);
    if (!p->items || !fl || p->count > 4096 || p->stride < 0xA0) return -1;
    if (rd(pid, fl, flags, 4ull * p->count) != 0) return -1;
    memset(p->used, 0, sizeof(p->used));
    for (i = 0; i < p->count; i++)
        if ((flags[i] & 0x1FFFF) == 0x1FFFF) p->used[i >> 3] |= (uint8_t)(1u << (i & 7));
    return 0;
}

static uint64_t veh_model(int pid, uint64_t veh) {
    uint64_t info = rd64(pid, veh + 0x20);
    return info ? rd64(pid, info + 0x60) : 0;
}
/* the same archetype field holds a ped's model (checked on the player) */
uint64_t gta6_entity_model(int pid, uint64_t ent) { return ent ? veh_model(pid, ent) : 0; }

uint64_t gta6_veh_find(int pid, const gta6_offsets *o, uint64_t model, const float pos[3], float radius,
                       const uint64_t *skip, int nskip) {
    static veh_pool p;
    uint64_t best = 0;
    float best_d = radius * radius;
    uint32_t i;
    int k;
    if (g_veh_pid != pid || pool_read(pid, o, &p) != 0) return 0;
    for (i = 0; i < p.count; i++) {
        uint64_t v = p.items + (uint64_t)i * p.stride;
        float vp[3], h, d;
        if (!(p.used[i >> 3] & (1u << (i & 7))) || veh_model(pid, v) != model) continue;
        for (k = 0; k < nskip && skip[k] != v; k++) {}
        if (k < nskip || gta6_veh_read(pid, v, vp, &h, NULL, NULL, NULL) != 0) continue;
        d = (vp[0] - pos[0]) * (vp[0] - pos[0]) + (vp[1] - pos[1]) * (vp[1] - pos[1]);
        if (d <= best_d) {
            best_d = d;
            best = v;
        }
    }
    return best;
}

uint64_t gta6_veh_spawn(int pid, const gta6_offsets *o, uint64_t model, const float pos[3], float heading) {
    static veh_pool before, after;
    uint8_t req[0xA0] = {0}, zero[0x60] = {0};
    uint64_t t0, ret = 0, veh = 0, a[3];
    int32_t status = 0, minus1 = -1;
    float f;
    uint32_t i;
    g_err[0] = 0;
    if (g_veh_pid != pid) return set_err("vehicles not ready"), 0;
    if (g_vbuf_pid != pid) {
        uint64_t sz[2] = {0x200, 16};
        g_vbuf = 0;
        if (call_fn(pid, o, o->ped.alloc_fn, sz, 2, &g_vbuf) != 0 || !g_vbuf) return set_err("no memory in the game"), 0;
        g_vbuf_pid = pid;
    }
    { /* REQUEST_MODEL(model, false) */
        uint64_t m[2] = {model, 0};
        if (native_call(pid, o, o->veh.request_model, m, sizeof(m), 2, NULL, 0) != 0) return 0;
    }
    if (pool_read(pid, o, &before) != 0) return set_err("vehicle pool not readable"), 0;
    put64(req, 0, model);
    memcpy(req + 0x1C, &minus1, 4);
    memcpy(req + 0x20, pos, 12);
    f = game_heading(heading);
    memcpy(req + 0x30, &f, 4);
    req[0x3A] = 1;
    req[0x45] = 1;
    f = 3.0f;
    memcpy(req + 0x54, &f, 4);
    a[0] = g_vbuf;
    a[1] = g_vbuf + 0xA0;
    a[2] = g_vbuf + 0x100;
    t0 = ms_now();
    for (;;) { /* status 1: the model is still loading, ask again */
        status = 0;
        if (wr(pid, g_vbuf, req, sizeof(req)) != 0 || wr(pid, g_vbuf + 0xA0, zero, sizeof(zero)) != 0 ||
            wr(pid, g_vbuf + 0x100, &status, 4) != 0)
            return set_err("request not writable"), 0;
        if (call_fn(pid, o, o->veh.create, a, 3, &ret) != 0) goto done;
        rd(pid, g_vbuf + 0x100, &status, 4);
        if (status == 5 && (int32_t)ret != -1) break;
        if (status != 1 || ms_now() - t0 > 10000) {
            snprintf(g_err, sizeof(g_err), "vehicle request refused (status %d)", (int)status);
            goto done;
        }
        idle_wait(30 * 1000);
    }
    t0 = ms_now();
    while (!veh && ms_now() - t0 < 8000) { /* the new vehicle: a newly used slot with our model */
        if (pool_read(pid, o, &after) == 0 && after.items == before.items && after.stride == before.stride) {
            for (i = 0; i < after.count && !veh; i++) {
                uint64_t v = after.items + (uint64_t)i * after.stride;
                if (!(after.used[i >> 3] & (1u << (i & 7))) || (i < before.count && (before.used[i >> 3] & (1u << (i & 7)))))
                    continue;
                if (veh_model(pid, v) == model) veh = v;
            }
        }
        if (!veh) idle_wait(30 * 1000);
    }
    if (!veh) set_err("vehicle did not appear");
done:
    native_call(pid, o, o->veh.model_unneeded, &model, 8, 1, NULL, 0);
    return veh;
}

int gta6_veh_delete(int pid, const gta6_offsets *o, uint64_t veh) {
    uint64_t ok = 0;
    if (!veh || g_veh_pid != pid) return -1;
    if (call_fn(pid, o, o->veh.remove, &veh, 1, &ok) != 0) return -1;
    return (ok & 0xFF) ? 0 : (set_err("game refused the delete"), -1);
}

int gta6_veh_read(int pid, uint64_t veh, float pos[3], float *heading, float *pitch, float *roll, uint64_t *model) {
    uint8_t m[64];
    float r[3], f[3], u[3];
    int16_t sec[2];
    if (!veh || rd(pid, veh + 0x40, m, sizeof(m)) != 0) return -1;
    memcpy(r, m, 12);        /* right */
    memcpy(f, m + 0x10, 12); /* forward */
    memcpy(u, m + 0x20, 12); /* up */
    memcpy(pos, m + 0x30, 12);
    memcpy(sec, m + 0x3C, 4);
    pos[0] += 32.0f * sec[0];
    pos[1] += 32.0f * sec[1];
    /* matches GET_ENTITY_ROTATION to 4 digits (checked on the console) */
    {
        float hd = atan2f(f[1], f[0]), pt = asinf(f[2] > 1.0f ? 1.0f : f[2] < -1.0f ? -1.0f : f[2]),
              rl = atan2f(-r[2], u[2]);
        if (heading) *heading = hd; /* any of these may be NULL */
        if (pitch) *pitch = pt;
        if (roll) *roll = rl;
        if (model) *model = veh_model(pid, veh);
        return isfinite(hd) && isfinite(pt) && isfinite(rl) ? 0 : -1;
    }
}

int gta6_ped_vehicle(int pid, const gta6_offsets *o, const gta6_ref *ped, uint64_t *veh, int *seat) {
    uint8_t a[0x18] = {0}, ref[16];
    static const uint8_t zero[16];
    int32_t st = 0;
    *veh = 0;
    *seat = 0;
    if (g_veh_pid != pid) return -1;
    memcpy(a, ped->b, 16); /* GET_VEHICLE_PED_IS_USING(ped, false) */
    if (native_call(pid, o, o->veh.using, a, sizeof(a), 3, ref, 16) != 0) return -1;
    if (!memcmp(ref, zero, 16)) return 0;
    {
        uint64_t p = o->ped.mailbox + MB_NOUT;
        if (wr(pid, p, ref, 16) != 0 || call_fn(pid, o, o->veh.ptr_of, &p, 1, veh) != 0) return -1;
    }
    if (native_call(pid, o, o->veh.seat_using, ped->b, 16, 2, &st, 4) != 0) return -1;
    *seat = st;
    return 0;
}

int gta6_ped_into(int pid, const gta6_offsets *o, const gta6_ref *ped, const gta6_ref *veh, int seat) {
    uint8_t a[0x28] = {0};
    int64_t s64 = seat;
    if (g_veh_pid != pid) return -1;
    memcpy(a, ped->b, 16); /* SET_PED_INTO_VEHICLE: ped +0, vehicle +0x10, seat +0x20 */
    memcpy(a + 0x10, veh->b, 16);
    memcpy(a + 0x20, &s64, 8);
    return native_call(pid, o, o->veh.into_vehicle, a, sizeof(a), 5, NULL, 0);
}

int gta6_veh_move(int pid, const gta6_offsets *o, const gta6_ref *veh, const float *pos, float pitch, float roll,
                  float heading, const float vel[3]) {
    uint8_t a[0x40] = {0};
    float v[4] = {0, 0, 0, 0};
    int64_t order = 2, yes = 1;
    if (g_veh_pid != pid) return -1;
    if (pos) { /* SET_ENTITY_COORDS_NO_OFFSET: ref +0, pos +0x10 */
        memcpy(a, veh->b, 16);
        memcpy(v, pos, 12);
        memcpy(a + 0x10, v, 16);
        if (native_call(pid, o, o->nat.coords_no_offset, a, sizeof(a), 8, NULL, 0) != 0) return -1;
        memset(a, 0, sizeof(a));
    }
    if (!isfinite(heading)) goto velocity;
    /* SET_ENTITY_ROTATION: ref +0, (pitch, roll, yaw) radians +0x10, order +0x20, bool +0x28 */
    memcpy(a, veh->b, 16);
    v[0] = pitch;
    v[1] = roll;
    v[2] = game_heading(heading);
    v[3] = 0;
    memcpy(a + 0x10, v, 16);
    memcpy(a + 0x20, &order, 8);
    memcpy(a + 0x28, &yes, 8);
    if (native_call(pid, o, o->veh.set_rotation, a, 0x30, 6, NULL, 0) != 0) return -1;
velocity:
    /* SET_ENTITY_VELOCITY: ref +0, vector +0x10 */
    memset(a, 0, sizeof(a));
    memcpy(a, veh->b, 16);
    memcpy(v, vel, 12);
    v[3] = 0;
    memcpy(a + 0x10, v, 16);
    return native_call(pid, o, o->veh.set_velocity, a, 0x20, 4, NULL, 0);
}

#else /* desktop builds: nothing to touch */

uint64_t gta6_ped_spawn(int pid, const gta6_offsets *o, uint64_t model_hash, const float pos[3], float heading) {
    (void)pid; (void)o; (void)model_hash; (void)pos; (void)heading;
    set_err("PS5 only");
    return 0;
}

int gta6_ped_place(int pid, uint64_t ped, const float pos[3], float heading) {
    (void)pid; (void)ped; (void)pos; (void)heading;
    return -1;
}

int gta6_natives_ready(int pid, const gta6_offsets *o) { (void)pid; (void)o; set_err("PS5 only"); return -1; }
int gta6_ped_ref(int pid, const gta6_offsets *o, uint64_t ped, gta6_ref *out) {
    (void)pid; (void)o; (void)ped; (void)out;
    return -1;
}
int gta6_ped_read(int pid, uint64_t ped, float pos[3], float *heading) {
    (void)pid; (void)ped; (void)pos; (void)heading;
    return -1;
}
int gta6_ped_walk(int pid, const gta6_offsets *o, const gta6_ref *r, const float target[3], float blend, float heading) {
    (void)pid; (void)o; (void)r; (void)target; (void)blend; (void)heading;
    return -1;
}
int gta6_ped_turn(int pid, const gta6_offsets *o, const gta6_ref *r, float heading) {
    (void)pid; (void)o; (void)r; (void)heading;
    return -1;
}
int gta6_ped_snap(int pid, const gta6_offsets *o, const gta6_ref *r, const float pos[3], float heading) {
    (void)pid; (void)o; (void)r; (void)pos; (void)heading;
    return -1;
}
int gta6_ped_delete(int pid, const gta6_offsets *o, uint64_t ped) {
    (void)pid; (void)o; (void)ped;
    return -1;
}

int gta6_vehicles_ready(int pid, const gta6_offsets *o) { (void)pid; (void)o; set_err("PS5 only"); return -1; }
int gta6_pose_ready(int pid, const gta6_offsets *o) { (void)pid; (void)o; return 0; }
int gta6_ped_pose(int pid, const gta6_offsets *o, const gta6_ref *r, uint64_t ped, int *jumping, int *ducking) {
    (void)pid; (void)o; (void)r; (void)ped; *jumping = *ducking = 0;
    return -1;
}
int gta6_ped_jump(int pid, const gta6_offsets *o, const gta6_ref *r) { (void)pid; (void)o; (void)r; return -1; }
int gta6_ped_motion(int pid, const gta6_offsets *o, const gta6_ref *r, uint32_t state) {
    (void)pid; (void)o; (void)r; (void)state;
    return -1;
}
uint64_t gta6_veh_spawn(int pid, const gta6_offsets *o, uint64_t model, const float pos[3], float heading) {
    (void)pid; (void)o; (void)model; (void)pos; (void)heading;
    return 0;
}
int gta6_veh_delete(int pid, const gta6_offsets *o, uint64_t veh) { (void)pid; (void)o; (void)veh; return -1; }
uint64_t gta6_veh_find(int pid, const gta6_offsets *o, uint64_t model, const float pos[3], float radius,
                       const uint64_t *skip, int nskip) {
    (void)pid; (void)o; (void)model; (void)pos; (void)radius; (void)skip; (void)nskip;
    return 0;
}
int gta6_veh_read(int pid, uint64_t veh, float pos[3], float *heading, float *pitch, float *roll, uint64_t *model) {
    (void)pid; (void)veh; (void)pos; (void)heading; (void)pitch; (void)roll; (void)model;
    return -1;
}
uint64_t gta6_entity_model(int pid, uint64_t ent) { (void)pid; (void)ent; return 0; }
int gta6_veh_can_look(int pid) { (void)pid; return 0; }
int gta6_veh_engine(int pid, const gta6_offsets *o, const gta6_ref *veh) { (void)pid; (void)o; (void)veh; return -1; }
int gta6_veh_wheels(int pid, const gta6_offsets *o, const gta6_ref *veh, float speed, float steer) {
    (void)pid; (void)o; (void)veh; (void)speed; (void)steer;
    return -1;
}
int gta6_ped_vehicle(int pid, const gta6_offsets *o, const gta6_ref *ped, uint64_t *veh, int *seat) {
    (void)pid; (void)o; (void)ped;
    *veh = 0;
    *seat = 0;
    return -1;
}
int gta6_ped_into(int pid, const gta6_offsets *o, const gta6_ref *ped, const gta6_ref *veh, int seat) {
    (void)pid; (void)o; (void)ped; (void)veh; (void)seat;
    return -1;
}
int gta6_veh_move(int pid, const gta6_offsets *o, const gta6_ref *veh, const float *pos, float pitch, float roll,
                  float heading, const float vel[3]) {
    (void)pid; (void)o; (void)veh; (void)pos; (void)pitch; (void)roll; (void)heading; (void)vel;
    return -1;
}

#endif
