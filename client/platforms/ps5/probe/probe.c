/* ngm-probe – NextGenM research payload for the PS5.
 *
 * A small TCP debug server (port 9050) used to find the game data NextGenM
 * needs (local player position, functions). It only READS the memory of a
 * running process – it never writes to the game or to any game file.
 * Driven from the PC with tools/ngm_probe.py.
 *
 * Text protocol, one command per line:
 *   ps                         processes: pid title_id name
 *   maps <pid>                 memory regions: start end prot path
 *   base <pid> [handle]        module map base (handle 0 = eboot)
 *   read <pid> <addr> <len>    -> "OK <len>\n" + raw bytes (len <= 1 MiB)
 *   scan <pid> <lo> <hi>       new float scan over RW memory, value in [lo,hi], |v| >= 1
 *   vscan <pid> <lo> <hi> [w]  new vector scan: 16-byte aligned x,y in [lo,hi] (|x|,|y| >= 1),
 *                              -1000 < z < 5000; w=1: 4th float must be 0 or 1
 *   filter <op> [a] [b]        refine: changed | unchanged | inc | dec | range a b
 *   cands [n]                  first n candidates: addr value
 *   ptrscan <pid> <lo> <hi>    8-aligned qwords in readable memory with lo <= v < hi (max 4096)
 *   quit                       stop the payload
 * Answers end with "END\n" (lists) or "OK ..."/"ERR ..." lines. */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <netinet/in.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ps5/kernel.h>

#define PROBE_PORT 9050
#define MAX_READ (1u << 20)
#define CHUNK (1u << 20)
#define MAX_CANDS (12u * 1024u * 1024u)

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

typedef struct cand { uint64_t addr; float val, val2; } __attribute__((packed)) cand;

static cand *g_cands;
static size_t g_ncands;
static pid_t g_pid;
static uint8_t *g_chunk;

/* ------------------------------------------------------------ io */

static int g_fd = -1;

static int send_all(const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len) {
        ssize_t n = write(g_fd, p, len);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static void out(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) send_all(buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}

static int read_line(char *buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char c;
        ssize_t r = read(g_fd, &c, 1);
        if (r <= 0) return -1;
        if (c == '\n') break;
        if (c != '\r') buf[n++] = c;
    }
    buf[n] = 0;
    return (int)n;
}

/* ------------------------------------------------------------ helpers */

typedef struct region { uint64_t start, end; int prot; char path[128]; } region;

/* Returns a malloc'd array of regions (caller frees), count in *n. */
static region *get_maps(pid_t pid, size_t *n) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, pid};
    size_t len = 0, cap, cnt = 0;
    char *buf, *p;
    region *r;
    *n = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0) return NULL;
    len = len * 4 / 3; /* map may grow between calls */
    buf = malloc(len);
    if (!buf) return NULL;
    if (sysctl(mib, 4, buf, &len, NULL, 0) != 0) { free(buf); return NULL; }
    cap = len / sizeof(int) + 1;
    r = calloc(cap, sizeof(region));
    if (!r) { free(buf); return NULL; }
    for (p = buf; p < buf + len && cnt < cap;) {
        struct kinfo_vmentry *e = (struct kinfo_vmentry *)p;
        if (e->kve_structsize <= 0) break;
        r[cnt].start = e->kve_start;
        r[cnt].end = e->kve_end;
        r[cnt].prot = e->kve_protection;
        snprintf(r[cnt].path, sizeof(r[cnt].path), "%s", e->kve_path);
        cnt++;
        p += e->kve_structsize;
    }
    free(buf);
    *n = cnt;
    return r;
}

static int proc_read(pid_t pid, uint64_t addr, void *buf, size_t len) {
    return kernel_proc_copyout(pid, (intptr_t)addr, buf, len);
}

/* ------------------------------------------------------------ commands */

static void cmd_ps(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0;
    char *buf, *p;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0) { out("ERR sysctl %d\n", errno); return; }
    len = len * 4 / 3;
    buf = malloc(len);
    if (!buf) { out("ERR nomem\n"); return; }
    if (sysctl(mib, 4, buf, &len, NULL, 0) != 0) { free(buf); out("ERR sysctl %d\n", errno); return; }
    for (p = buf; p < buf + len;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        app_info_t ai;
        if (ki->ki_structsize <= 0) break;
        memset(&ai, 0, sizeof(ai));
        if (sceKernelGetAppInfo(ki->ki_pid, &ai) != 0) memset(&ai, 0, sizeof(ai));
        ai.title_id[9] = 0;
        out("%d %s %s %.1fMiB\n", ki->ki_pid, ai.title_id[0] ? ai.title_id : "-", ki->ki_comm,
            (double)ki->ki_size / (1024.0 * 1024.0));
        p += ki->ki_structsize;
    }
    free(buf);
    out("END\n");
}

static void cmd_maps(pid_t pid) {
    size_t n, i;
    region *r = get_maps(pid, &n);
    if (!r) { out("ERR vmmap %d\n", errno); return; }
    for (i = 0; i < n; i++)
        out("%012llx %012llx %c%c%c %s\n", (unsigned long long)r[i].start, (unsigned long long)r[i].end,
            (r[i].prot & 1) ? 'r' : '-', (r[i].prot & 2) ? 'w' : '-', (r[i].prot & 4) ? 'x' : '-', r[i].path);
    free(r);
    out("END\n");
}

static void cmd_base(pid_t pid, uint32_t handle) {
    intptr_t b = kernel_dynlib_mapbase_addr(pid, handle);
    out("OK %llx\n", (unsigned long long)b);
}

static void cmd_read(pid_t pid, uint64_t addr, size_t len) {
    uint8_t *buf;
    if (len == 0 || len > MAX_READ) { out("ERR len\n"); return; }
    buf = malloc(len);
    if (!buf) { out("ERR nomem\n"); return; }
    if (proc_read(pid, addr, buf, len) != 0) { free(buf); out("ERR read\n"); return; }
    out("OK %zu\n", len);
    send_all(buf, len);
    free(buf);
}

static int keep(float v, float lo, float hi) {
    return v == v && v >= lo && v <= hi && (v >= 1.0f || v <= -1.0f);
}

static void cmd_scan(pid_t pid, float lo, float hi) {
    size_t n, i, scanned = 0;
    region *r = get_maps(pid, &n);
    if (!r) { out("ERR vmmap %d\n", errno); return; }
    if (!g_cands) g_cands = malloc((size_t)MAX_CANDS * sizeof(cand));
    if (!g_cands) { free(r); out("ERR nomem\n"); return; }
    g_ncands = 0;
    g_pid = pid;
    for (i = 0; i < n && g_ncands < MAX_CANDS; i++) {
        uint64_t a;
        if ((r[i].prot & 3) != 3 || (r[i].prot & 4)) continue; /* rw-, no code */
        for (a = r[i].start; a < r[i].end && g_ncands < MAX_CANDS; a += CHUNK) {
            size_t len = (size_t)((r[i].end - a) < CHUNK ? (r[i].end - a) : CHUNK), k;
            if (proc_read(pid, a, g_chunk, len) != 0) continue;
            scanned += len;
            for (k = 0; k + 4 <= len && g_ncands < MAX_CANDS; k += 4) {
                float v;
                memcpy(&v, g_chunk + k, 4);
                if (keep(v, lo, hi)) {
                    g_cands[g_ncands].addr = a + k;
                    g_cands[g_ncands].val = v;
                    g_cands[g_ncands].val2 = 0;
                    g_ncands++;
                }
            }
        }
    }
    free(r);
    out("OK %zu candidates, %zu MiB scanned%s\n", g_ncands, scanned >> 20, g_ncands >= MAX_CANDS ? " (LIMIT)" : "");
}

static int in_xy(float v, float lo, float hi) {
    return v == v && v >= lo && v <= hi && (v >= 1.0f || v <= -1.0f);
}

static void cmd_vscan(pid_t pid, float lo, float hi, int strict_w) {
    size_t n, i, scanned = 0;
    region *r = get_maps(pid, &n);
    if (!r) { out("ERR vmmap %d\n", errno); return; }
    if (!g_cands) g_cands = malloc((size_t)MAX_CANDS * sizeof(cand));
    if (!g_cands) { free(r); out("ERR nomem\n"); return; }
    g_ncands = 0;
    g_pid = pid;
    for (i = 0; i < n && g_ncands < MAX_CANDS; i++) {
        uint64_t a;
        if ((r[i].prot & 3) != 3 || (r[i].prot & 4)) continue;
        for (a = r[i].start; a < r[i].end && g_ncands < MAX_CANDS; a += CHUNK) {
            size_t len = (size_t)((r[i].end - a) < CHUNK ? (r[i].end - a) : CHUNK), k;
            if (proc_read(pid, a, g_chunk, len) != 0) continue;
            scanned += len;
            for (k = (16 - (a & 15)) & 15; k + 16 <= len && g_ncands < MAX_CANDS; k += 16) {
                float v[4];
                memcpy(v, g_chunk + k, 16);
                if (!in_xy(v[0], lo, hi) || !in_xy(v[1], lo, hi)) continue;
                if (!(v[2] == v[2] && v[2] > -1000.0f && v[2] < 5000.0f)) continue;
                if (strict_w && !(v[3] == 0.0f || v[3] == 1.0f)) continue;
                g_cands[g_ncands].addr = a + k;
                g_cands[g_ncands].val = v[0];
                g_cands[g_ncands].val2 = v[1];
                g_ncands++;
            }
        }
    }
    free(r);
    out("OK %zu candidates, %zu MiB scanned%s\n", g_ncands, scanned >> 20, g_ncands >= MAX_CANDS ? " (LIMIT)" : "");
}

static void cmd_filter(const char *op, float a, float b) {
    size_t i, kept = 0;
    uint64_t win = 0, win_len = 0;
    int win_ok = 0;
    if (!g_ncands) { out("ERR no scan\n"); return; }
    for (i = 0; i < g_ncands; i++) {
        uint64_t addr = g_cands[i].addr;
        float old = g_cands[i].val, old2 = g_cands[i].val2, now, now2;
        int ok;
        if (!(win_len && addr >= win && addr + 8 <= win + win_len)) {
            win = addr & ~(uint64_t)0xFFFF;
            win_len = 0x10000;
            win_ok = proc_read(g_pid, win, g_chunk, (size_t)win_len) == 0;
        }
        if (!win_ok) continue;
        memcpy(&now, g_chunk + (addr - win), 4);
        memcpy(&now2, g_chunk + (addr - win) + 4, 4);
        if (now != now) continue;
        if (!strcmp(op, "changed")) ok = now != old || now2 != old2;
        else if (!strcmp(op, "unchanged")) ok = now == old && now2 == old2;
        else if (!strcmp(op, "inc")) ok = now > old;
        else if (!strcmp(op, "dec")) ok = now < old;
        else if (!strcmp(op, "range")) ok = now >= a && now <= b;
        else { out("ERR op\n"); return; }
        if (ok) {
            g_cands[kept].addr = addr;
            g_cands[kept].val = now;
            g_cands[kept].val2 = now2;
            kept++;
        }
    }
    g_ncands = kept;
    out("OK %zu candidates\n", g_ncands);
}

static void cmd_ptrscan(pid_t pid, uint64_t lo, uint64_t hi) {
    size_t n, i, found = 0;
    region *r = get_maps(pid, &n);
    if (!r) { out("ERR vmmap %d\n", errno); return; }
    for (i = 0; i < n && found < 4096; i++) {
        uint64_t a;
        if (!(r[i].prot & 1)) continue; /* readable (incl. read-only data) */
        for (a = r[i].start; a < r[i].end && found < 4096; a += CHUNK) {
            size_t len = (size_t)((r[i].end - a) < CHUNK ? (r[i].end - a) : CHUNK), k;
            if (proc_read(pid, a, g_chunk, len) != 0) continue;
            for (k = 0; k + 8 <= len && found < 4096; k += 8) {
                uint64_t v;
                memcpy(&v, g_chunk + k, 8);
                if (v >= lo && v < hi) {
                    out("%012llx %012llx\n", (unsigned long long)(a + k), (unsigned long long)v);
                    found++;
                }
            }
        }
    }
    free(r);
    out("END\n");
}

static void cmd_cands(size_t n) {
    size_t i;
    for (i = 0; i < n && i < g_ncands; i++)
        out("%012llx %f %f\n", (unsigned long long)g_cands[i].addr, (double)g_cands[i].val, (double)g_cands[i].val2);
    out("END\n");
}

/* ------------------------------------------------------------ main */

static int handle(char *line) {
    char cmd[16] = {0}, s1[32] = {0}, s2[32] = {0}, s3[32] = {0}, s4[32] = {0};
    int argc = sscanf(line, "%15s %31s %31s %31s %31s", cmd, s1, s2, s3, s4);
    if (argc <= 0) return 1;
    if (!strcmp(cmd, "ps")) cmd_ps();
    else if (!strcmp(cmd, "maps") && argc >= 2) cmd_maps((pid_t)atoi(s1));
    else if (!strcmp(cmd, "base") && argc >= 2) cmd_base((pid_t)atoi(s1), argc >= 3 ? (uint32_t)atoi(s2) : 0);
    else if (!strcmp(cmd, "read") && argc >= 4) cmd_read((pid_t)atoi(s1), strtoull(s2, NULL, 16), (size_t)strtoul(s3, NULL, 0));
    else if (!strcmp(cmd, "scan") && argc >= 4) cmd_scan((pid_t)atoi(s1), strtof(s2, NULL), strtof(s3, NULL));
    else if (!strcmp(cmd, "vscan") && argc >= 4) cmd_vscan((pid_t)atoi(s1), strtof(s2, NULL), strtof(s3, NULL), argc >= 5 && atoi(s4));
    else if (!strcmp(cmd, "filter") && argc >= 2) cmd_filter(s1, strtof(s2, NULL), strtof(s3, NULL));
    else if (!strcmp(cmd, "ptrscan") && argc >= 4) cmd_ptrscan((pid_t)atoi(s1), strtoull(s2, NULL, 16), strtoull(s3, NULL, 16));
    else if (!strcmp(cmd, "cands")) cmd_cands(argc >= 2 ? (size_t)atoi(s1) : 50);
    else if (!strcmp(cmd, "quit")) { out("OK bye\n"); return 0; }
    else out("ERR unknown command\n");
    return 1;
}

int main(void) {
    struct sockaddr_in sa;
    int srv, one = 1, running = 1;
    char line[256];

    g_chunk = malloc(CHUNK);
    if (!g_chunk) return 1;
    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(PROBE_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(srv, 1) != 0) {
        printf("[ngm-probe] Port %d belegt\n", PROBE_PORT);
        return 1;
    }
    printf("[ngm-probe] läuft auf Port %d\n", PROBE_PORT);
    while (running) {
        g_fd = accept(srv, NULL, NULL);
        if (g_fd < 0) continue;
        out("ngm-probe 1\n");
        while (read_line(line, sizeof(line)) >= 0)
            if (!(running = handle(line))) break;
        close(g_fd);
        g_fd = -1;
    }
    close(srv);
    free(g_cands);
    free(g_chunk);
    return 0;
}
