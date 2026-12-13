/* ngm-probe – NextGenM research payload for the PS5.
 *
 * A TCP debug server (port 9050) used to find and drive the game parts NextGenM
 * needs. Driven from the PC with tools/ngm_probe.py. Several clients can be
 * connected at once (one thread each, commands run one at a time); a dead or
 * stuck client no longer blocks the probe.
 *
 * Numbers: <pid> and <tid> decimal, <addr>/<lo>/<hi> hex (with or without 0x),
 * <len>/<size> and call/syscall arguments C style (123, 0x7b). A call argument
 * "f:1.5" is a float/double (xmm0..7).
 *
 * Text protocol, one command per line:
 *   help                       this list
 *   ps                         processes: pid title_id name size
 *   maps <pid>                 memory regions: start end prot path
 *   base <pid> [handle]        module map base (handle 0 = eboot)
 *   threads <pid>              threads: tid name
 *   read <pid> <addr> <len>    -> "OK <len>\n" + raw bytes (len <= 1 MiB)
 *   write <pid> <addr> <hex>   write bytes given as hex text
 *   writebin <pid> <addr> <len>  then exactly <len> raw bytes follow (<= 16 MiB)
 *   protect <pid> <addr> <len> <prot>  change page rights (prot: r=1 w=2 x=4)
 *   dlsym <pid> <module> <symbol>      address of a symbol (module e.g. libkernel.sprx)
 *   find <pid> <lo> <hi> <pattern>     byte pattern, hex with ?? wildcards (max 4096 hits)
 *   regs <pid> [tid]           registers of a thread (stops the game briefly)
 *   call <pid> <addr> [args..] [@tid]  call a function in the process, max 12 integer
 *                              + 8 float args -> "OK rax xmm0"; times out after 10 s
 *   syscall <pid> <nr> [a1..a6] [@tid] system call inside the process -> "OK rax"
 *   alloc <pid> <size> [prot]  mmap anonymous memory inside the process -> "OK addr"
 *   bp <pid> <addr> [ms] [stack]  wait (default 30 s) until code at addr runs once: registers,
 *                              backtrace and stack bytes of that thread, then continue
 *   notify <text>              on-screen notification
 *   scan <pid> <lo> <hi>       new float scan over RW memory, value in [lo,hi], |v| >= 1
 *   vscan <pid> <lo> <hi> [w]  new vector scan: 16-byte aligned x,y in [lo,hi] (|x|,|y| >= 1),
 *                              -1000 < z < 5000; w=1: 4th float must be 0 or 1
 *   filter <op> [a] [b]        refine: changed | unchanged | inc | dec | range a b
 *   cands [n]                  first n candidates: addr value
 *   ptrscan <pid> <lo> <hi>    8-aligned qwords in readable memory with lo <= v < hi (max 4096)
 *   quit                       stop the payload
 * Answers end with "END\n" (lists) or are one "OK ..."/"ERR ..." line.
 *
 * call/syscall/regs attach to the game with ptrace and stop it while they run.
 * A called function runs on the chosen thread (default: the first one, the
 * game's main thread) at whatever point it was stopped – only call functions
 * that are safe there. */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <netinet/in.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <machine/reg.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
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
#define MAX_WRITE (16u << 20)
#define MAX_LINE (64u * 1024u)
#define MAX_TOK 24
#define CALL_TIMEOUT_MS 10000

#define HELP_TEXT \
    " help                       this list\n" \
    " ps                         processes: pid title_id name size\n" \
    " maps <pid>                 memory regions: start end prot path\n" \
    " base <pid> [handle]        module map base (handle 0 = eboot)\n" \
    " threads <pid>              threads: tid name\n" \
    " read <pid> <addr> <len>    -> \"OK <len>\\n\" + raw bytes (len <= 1 MiB)\n" \
    " write <pid> <addr> <hex>   write bytes given as hex text\n" \
    " writebin <pid> <addr> <len>  then exactly <len> raw bytes follow (<= 16 MiB)\n" \
    " protect <pid> <addr> <len> <prot>  change page rights (prot: r=1 w=2 x=4)\n" \
    " dlsym <pid> <module> <symbol>      address of a symbol (module e.g. libkernel.sprx)\n" \
    " find <pid> <lo> <hi> <pattern>     byte pattern, hex with ?? wildcards (max 4096 hits)\n" \
    " regs <pid> [tid]           registers of a thread (stops the game briefly)\n" \
    " call <pid> <addr> [args..] [@tid]  call a function in the process, max 12 integer\n" \
    "                            + 8 float args -> \"OK rax xmm0\"; times out after 10 s\n" \
    " syscall <pid> <nr> [a1..a6] [@tid] system call inside the process -> \"OK rax\"\n" \
    " alloc <pid> <size> [prot]  mmap anonymous memory inside the process -> \"OK addr\"\n" \
    " bp <pid> <addr> [ms] [stack]  wait (default 30 s) until code at addr runs once: registers,\n" \
    "                              backtrace and stack bytes of that thread, then continue\n" \
    " notify <text>              on-screen notification\n" \
    " scan <pid> <lo> <hi>       new float scan over RW memory, value in [lo,hi], |v| >= 1\n" \
    " vscan <pid> <lo> <hi> [w]  new vector scan: 16-byte aligned x,y in [lo,hi] (|x|,|y| >= 1),\n" \
    "                            -1000 < z < 5000; w=1: 4th float must be 0 or 1\n" \
    " filter <op> [a] [b]        refine: changed | unchanged | inc | dec | range a b\n" \
    " cands [n]                  first n candidates: addr value\n" \
    " ptrscan <pid> <lo> <hi>    8-aligned qwords in readable memory with lo <= v < hi (max 4096)\n" \
    " quit                       stop the payload\n"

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

/* Reads one line from fd; -1 on error/EOF or if the line is too long. */
static int read_line(int fd, char *buf, size_t cap) {
    size_t n = 0;
    for (;;) {
        char c;
        ssize_t r = read(fd, &c, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        if (c == '\n') break;
        if (c == '\r') continue;
        if (n + 1 >= cap) return -1;
        buf[n++] = c;
    }
    buf[n] = 0;
    return (int)n;
}

static int read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len) {
        ssize_t r = read(fd, p, len);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p += r;
        len -= (size_t)r;
    }
    return 0;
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

/* ------------------------------------------------------------ write / process control */

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static uint64_t parse_hex(const char *s) { return strtoull(s, NULL, 16); }
static uint64_t parse_num(const char *s) { return strtoull(s, NULL, 0); }

static void cmd_write(pid_t pid, uint64_t addr, const char *hex) {
    size_t n = strlen(hex), i;
    uint8_t *buf;
    if (n == 0 || (n & 1)) { out("ERR hex\n"); return; }
    buf = malloc(n / 2);
    if (!buf) { out("ERR nomem\n"); return; }
    for (i = 0; i < n / 2; i++) {
        int hi = hexval(hex[2 * i]), lo = hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) { free(buf); out("ERR hex\n"); return; }
        buf[i] = (uint8_t)(hi << 4 | lo);
    }
    if (kernel_proc_copyin(pid, buf, (intptr_t)addr, n / 2) != 0) out("ERR write\n");
    else out("OK %zu\n", n / 2);
    free(buf);
}

/* The data follows the command line on the same connection. It is always
 * consumed, even if the write fails, so the protocol stays in sync. */
static int cmd_writebin(int fd, pid_t pid, uint64_t addr, size_t len) {
    uint8_t *buf;
    if (len == 0 || len > MAX_WRITE) { out("ERR len\n"); return -1; } /* stream unusable */
    buf = malloc(len);
    if (!buf) { out("ERR nomem\n"); return -1; }
    if (read_exact(fd, buf, len) != 0) { free(buf); return -1; }
    if (kernel_proc_copyin(pid, buf, (intptr_t)addr, len) != 0) out("ERR write\n");
    else out("OK %zu\n", len);
    free(buf);
    return 0;
}

static void cmd_protect(pid_t pid, uint64_t addr, size_t len, int prot) {
    int r = kernel_mprotect(pid, (intptr_t)addr, len, prot);
    if (r != 0) out("ERR protect %d\n", r);
    else out("OK\n");
}

static void cmd_dlsym(pid_t pid, const char *module, const char *sym) {
    uint32_t handle = 0;
    intptr_t a;
    if (kernel_dynlib_handle(pid, module, &handle) != 0) { out("ERR module\n"); return; }
    a = kernel_dynlib_dlsym(pid, handle, sym);
    if (!a) out("ERR symbol\n");
    else out("OK %llx\n", (unsigned long long)a);
}

/* Pattern "48 8b 05 ?? ?? ?? ??" or "488b05????????". */
static void cmd_find(pid_t pid, uint64_t lo, uint64_t hi, const char *pat) {
    uint8_t want[256], mask[256];
    size_t plen = 0, n, i, found = 0;
    const char *s = pat;
    region *r;
    while (*s) {
        int a, b;
        if (*s == ' ') { s++; continue; }
        if (!s[1] || plen >= sizeof(want)) { out("ERR pattern\n"); return; }
        if (s[0] == '?' && s[1] == '?') { want[plen] = 0; mask[plen++] = 0; s += 2; continue; }
        a = hexval(s[0]);
        b = hexval(s[1]);
        if (a < 0 || b < 0) { out("ERR pattern\n"); return; }
        want[plen] = (uint8_t)(a << 4 | b);
        mask[plen++] = 0xFF;
        s += 2;
    }
    if (!plen) { out("ERR pattern\n"); return; }
    r = get_maps(pid, &n);
    if (!r) { out("ERR vmmap %d\n", errno); return; }
    for (i = 0; i < n && found < 4096; i++) {
        uint64_t a, s0 = r[i].start > lo ? r[i].start : lo, e0 = r[i].end < hi ? r[i].end : hi;
        if (s0 >= e0) continue;
        /* chunks overlap by plen-1 bytes so matches across chunk borders are found */
        for (a = s0; a < e0 && found < 4096; a += CHUNK - plen) {
            size_t len = (size_t)((e0 - a) < CHUNK ? (e0 - a) : CHUNK), k, j;
            if (len < plen) break;
            if (proc_read(pid, a, g_chunk, len) != 0) continue;
            for (k = 0; k + plen <= len && found < 4096; k++) {
                for (j = 0; j < plen; j++)
                    if ((g_chunk[k + j] & mask[j]) != want[j]) break;
                if (j == plen) {
                    out("%012llx\n", (unsigned long long)(a + k));
                    found++;
                }
            }
            if (len < CHUNK) break;
        }
    }
    free(r);
    out("END\n");
}

/* ptrace needs a debugger auth id on the PS5; it is set only for the call. */
static int sys_ptrace(int req, pid_t pid, caddr_t addr, int data) {
    pid_t me = getpid();
    uint64_t authid = kernel_get_ucred_authid(me);
    int ret, err;
    if (!authid || kernel_set_ucred_authid(me, 0x4800000000010003ull) != 0) return -1;
    ret = ptrace(req, pid, addr, data);
    err = errno;
    kernel_set_ucred_authid(me, authid);
    errno = err;
    return ret;
}

static int pt_attach(pid_t pid) {
    int st;
    if (sys_ptrace(PT_ATTACH, pid, NULL, 0) != 0) return -1;
    if (waitpid(pid, &st, 0) < 0) { sys_ptrace(PT_DETACH, pid, (caddr_t)1, 0); return -1; }
    return 0;
}

static void pt_detach(pid_t pid) { sys_ptrace(PT_DETACH, pid, (caddr_t)1, 0); }

/* Threads of an attached process (sysctl has no thread list on the PS5). */
static int get_threads(pid_t pid, lwpid_t *tids, int cap) {
    int n = sys_ptrace(PT_GETNUMLWPS, pid, NULL, 0);
    if (n <= 0) return -1;
    if (n > cap) n = cap;
    return sys_ptrace(PT_GETLWPLIST, pid, (caddr_t)tids, n);
}

static void cmd_threads(pid_t pid) {
    static lwpid_t tids[2048];
    static char names[2048][24];
    int n, i;
    if (pt_attach(pid) != 0) { out("ERR attach %d\n", errno); return; }
    n = get_threads(pid, tids, 2048);
    for (i = 0; i < n; i++) {
        struct ptrace_lwpinfo li;
        names[i][0] = 0;
        if (sys_ptrace(PT_LWPINFO, tids[i], (caddr_t)&li, sizeof(li)) == 0)
            snprintf(names[i], sizeof(names[i]), "%s", li.pl_tdname);
    }
    pt_detach(pid);
    if (n < 0) { out("ERR lwplist %d\n", errno); return; }
    for (i = 0; i < n; i++) out("%d %s\n", (int)tids[i], names[i][0] ? names[i] : "-");
    out("END\n");
}

/* Default thread for calls: the process's main thread (lowest thread id).
 * The process must be attached. */
static lwpid_t pick_tid(pid_t pid, lwpid_t want) {
    static lwpid_t tids[2048];
    lwpid_t best = 0;
    int n, i;
    if (want > 0) return want;
    n = get_threads(pid, tids, 2048);
    for (i = 0; i < n; i++)
        if (!best || tids[i] < best) best = tids[i];
    return best ? best : (lwpid_t)pid;
}



static uint64_t ms_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

/* An int3 in the game's code, used as return address of injected calls. */
static pid_t g_trap_pid;
static uint64_t g_trap;

static uint64_t find_trap(pid_t pid) {
    uint64_t a;
    if (g_trap && g_trap_pid == pid) return g_trap;
    for (a = 0x400000; a < 0x400000 + 0x4000000; a += 0x10000) {
        size_t k;
        if (proc_read(pid, a, g_chunk, 0x10000) != 0) continue;
        for (k = 0; k < 0x10000; k++)
            if (g_chunk[k] == 0xCC) {
                g_trap = a + k;
                g_trap_pid = pid;
                return g_trap;
            }
    }
    return 0;
}

typedef struct call_args {
    uint64_t i[12];
    int ni;
    double f[8];
    int nf;
} call_args;

/* Runs code inside the attached process on thread tid: sets rip/args, makes
 * the code return to an int3 and resumes the process until it gets there.
 * Registers (incl. FPU/SSE) of the thread are restored afterwards.
 * syscall_nr >= 0: rip points to a "syscall" instruction, rax = nr, r10 = 4th arg. */
static int run_in_proc(pid_t pid, lwpid_t tid, uint64_t rip, long syscall_nr, const call_args *a, uint64_t *rax,
                       double *xmm0) {
    struct reg bak, r;
    struct fpreg fbak, f;
    uint64_t trap = find_trap(pid), sp, stack[7];
    uint64_t t0;
    int st, k, done = 0, nstack;
    if (!trap) return -2;
    if (sys_ptrace(PT_GETREGS, tid, (caddr_t)&bak, 0) != 0) return -3;
    if (sys_ptrace(PT_GETFPREGS, tid, (caddr_t)&fbak, 0) != 0) return -3;
    r = bak;
    f = fbak;
    r.r_rip = (register_t)rip;
    r.r_rdi = (register_t)a->i[0];
    r.r_rsi = (register_t)a->i[1];
    r.r_rdx = (register_t)a->i[2];
    if (syscall_nr >= 0) {
        r.r_r10 = (register_t)a->i[3];
        r.r_rax = (register_t)syscall_nr;
    } else {
        r.r_rcx = (register_t)a->i[3];
        r.r_rax = (register_t)a->nf; /* varargs: number of vector registers */
    }
    r.r_r8 = (register_t)a->i[4];
    r.r_r9 = (register_t)a->i[5];
    for (k = 0; k < a->nf; k++) {
        memset(f.fpr_xacc[k], 0, 16);
        memcpy(f.fpr_xacc[k], &a->f[k], 8);
    }
    /* new frame below the red zone; at entry rsp % 16 == 8 like after a call */
    nstack = a->ni > 6 ? a->ni - 6 : 0;
    sp = (((uint64_t)bak.r_rsp - 0x1000) & ~(uint64_t)15) - 8 - 8 * (uint64_t)((nstack + 1) & ~1);
    stack[0] = trap;
    for (k = 0; k < nstack; k++) stack[1 + k] = a->i[6 + k];
    if (kernel_proc_copyin(pid, stack, (intptr_t)sp, 8 * (size_t)(1 + nstack)) != 0) return -4;
    r.r_rsp = (register_t)sp;
    if (sys_ptrace(PT_SETFPREGS, tid, (caddr_t)&f, 0) != 0) return -5;
    if (sys_ptrace(PT_SETREGS, tid, (caddr_t)&r, 0) != 0) {
        sys_ptrace(PT_SETFPREGS, tid, (caddr_t)&fbak, 0);
        return -5;
    }
    if (sys_ptrace(PT_CONTINUE, pid, (caddr_t)1, 0) != 0) {
        sys_ptrace(PT_SETREGS, tid, (caddr_t)&bak, 0);
        sys_ptrace(PT_SETFPREGS, tid, (caddr_t)&fbak, 0);
        return -6;
    }
    t0 = ms_now();
    while (!done) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w < 0 && errno != EINTR) break;
        if (w == pid && WIFSTOPPED(st)) {
            struct reg now;
            if (sys_ptrace(PT_GETREGS, tid, (caddr_t)&now, 0) == 0 && WSTOPSIG(st) == SIGTRAP &&
                (uint64_t)now.r_rip == trap + 1) {
                *rax = (uint64_t)now.r_rax;
                if (xmm0) {
                    struct fpreg fn;
                    *xmm0 = 0;
                    if (sys_ptrace(PT_GETFPREGS, tid, (caddr_t)&fn, 0) == 0) memcpy(xmm0, fn.fpr_xacc[0], 8);
                }
                done = 1;
                break;
            }
            /* some other stop (signal of the game itself): pass it on */
            sys_ptrace(PT_CONTINUE, pid, (caddr_t)1, WSTOPSIG(st) == SIGSTOP ? 0 : WSTOPSIG(st));
            continue;
        }
        if (w == pid && (WIFEXITED(st) || WIFSIGNALED(st))) return -7; /* game crashed */
        if (ms_now() - t0 > CALL_TIMEOUT_MS) {
            kill(pid, SIGSTOP);
            waitpid(pid, &st, 0);
            break;
        }
        usleep(200);
    }
    sys_ptrace(PT_SETREGS, tid, (caddr_t)&bak, 0);
    sys_ptrace(PT_SETFPREGS, tid, (caddr_t)&fbak, 0);
    return done ? 0 : -8;
}

static const char *run_err(int e) {
    switch (e) {
    case -1: return "attach";
    case -2: return "no int3 found";
    case -3: return "getregs";
    case -4: return "stack";
    case -5: return "setregs";
    case -6: return "continue";
    case -7: return "process died";
    case -8: return "timeout (process state may be broken)";
    default: return "?";
    }
}

/* argv: args after <pid> <addr>, may end with @tid; "f:x" are floats */
static int parse_call_args(int argc, char **argv, call_args *a, lwpid_t *tid, int max_int, int allow_float) {
    int k;
    memset(a, 0, sizeof(*a));
    *tid = 0;
    for (k = 0; k < argc; k++) {
        if (argv[k][0] == '@') *tid = (lwpid_t)atoi(argv[k] + 1);
        else if (argv[k][0] == 'f' && argv[k][1] == ':') {
            if (!allow_float || a->nf >= 8) return -1;
            a->f[a->nf++] = strtod(argv[k] + 2, NULL);
        } else {
            if (a->ni >= max_int) return -1;
            a->i[a->ni++] = parse_num(argv[k]);
        }
    }
    return 0;
}

static void cmd_call(pid_t pid, uint64_t addr, int argc, char **argv) {
    call_args a;
    lwpid_t tid;
    uint64_t rax = 0;
    double x0 = 0;
    int e;
    if (parse_call_args(argc, argv, &a, &tid, 12, 1) != 0) { out("ERR args\n"); return; }
    if (pt_attach(pid) != 0) { out("ERR attach %d\n", errno); return; }
    tid = pick_tid(pid, tid);
    e = run_in_proc(pid, tid, addr, -1, &a, &rax, &x0);
    pt_detach(pid);
    if (e) out("ERR %s\n", run_err(e));
    else out("OK %llx %g\n", (unsigned long long)rax, x0);
}

/* A "syscall" instruction inside libkernel of the process (the getpid
 * wrapper, NID HoLVWNanBBc). */
static uint64_t find_syscall_insn(pid_t pid) {
    uint8_t code[64];
    uint64_t f = (uint64_t)kernel_dynlib_resolve(pid, 0x1, "HoLVWNanBBc");
    size_t k;
    if (!f) f = (uint64_t)kernel_dynlib_resolve(pid, 0x2001, "HoLVWNanBBc");
    if (!f || proc_read(pid, f, code, sizeof(code)) != 0) return 0;
    for (k = 0; k + 1 < sizeof(code); k++)
        if (code[k] == 0x0F && code[k + 1] == 0x05) return f + k;
    return 0;
}

static int do_syscall(pid_t pid, lwpid_t tid, long nr, const call_args *a, uint64_t *rax) {
    uint64_t sc = find_syscall_insn(pid);
    int e;
    if (!sc) return -2;
    if (pt_attach(pid) != 0) return -1;
    e = run_in_proc(pid, pick_tid(pid, tid), sc, nr, a, rax, NULL);
    pt_detach(pid);
    return e;
}

static void cmd_syscall(pid_t pid, long nr, int argc, char **argv) {
    call_args a;
    lwpid_t tid;
    uint64_t rax = 0;
    int e;
    if (parse_call_args(argc, argv, &a, &tid, 6, 0) != 0) { out("ERR args\n"); return; }
    e = do_syscall(pid, tid, nr, &a, &rax);
    if (e == -2) out("ERR no syscall instruction\n");
    else if (e) out("ERR %s\n", run_err(e));
    else out("OK %llx\n", (unsigned long long)rax);
}

static void cmd_alloc(pid_t pid, size_t size, int prot) {
    call_args a;
    uint64_t rax = 0;
    int e;
    memset(&a, 0, sizeof(a));
    a.i[0] = 0;
    a.i[1] = (size + 0x3FFF) & ~(size_t)0x3FFF;
    a.i[2] = PROT_READ | PROT_WRITE;
    a.i[3] = MAP_ANON | MAP_PRIVATE;
    a.i[4] = (uint64_t)-1;
    a.ni = 6;
    e = do_syscall(pid, 0, SYS_mmap, &a, &rax);
    if (e) { out("ERR %s\n", e == -2 ? "no syscall instruction" : run_err(e)); return; }
    if ((int64_t)rax == -1 || rax == 0) { out("ERR mmap\n"); return; }
    if (prot != (PROT_READ | PROT_WRITE) && kernel_mprotect(pid, (intptr_t)rax, a.i[1], prot) != 0) {
        out("ERR protect (memory at %llx stays rw)\n", (unsigned long long)rax);
        return;
    }
    out("OK %llx\n", (unsigned long long)rax);
}

static void cmd_regs(pid_t pid, lwpid_t want) {
    struct reg r;
    lwpid_t tid;
    if (pt_attach(pid) != 0) { out("ERR attach %d\n", errno); return; }
    tid = pick_tid(pid, want);
    if (sys_ptrace(PT_GETREGS, tid, (caddr_t)&r, 0) != 0) { pt_detach(pid); out("ERR getregs %d\n", errno); return; }
    pt_detach(pid);
    out("tid %d\n", (int)tid);
    out("rip %llx rsp %llx rbp %llx\n", (unsigned long long)r.r_rip, (unsigned long long)r.r_rsp,
        (unsigned long long)r.r_rbp);
    out("rax %llx rbx %llx rcx %llx rdx %llx\n", (unsigned long long)r.r_rax, (unsigned long long)r.r_rbx,
        (unsigned long long)r.r_rcx, (unsigned long long)r.r_rdx);
    out("rsi %llx rdi %llx r8 %llx r9 %llx\n", (unsigned long long)r.r_rsi, (unsigned long long)r.r_rdi,
        (unsigned long long)r.r_r8, (unsigned long long)r.r_r9);
    out("r10 %llx r11 %llx r12 %llx r13 %llx\n", (unsigned long long)r.r_r10, (unsigned long long)r.r_r11,
        (unsigned long long)r.r_r12, (unsigned long long)r.r_r13);
    out("r14 %llx r15 %llx rflags %llx\n", (unsigned long long)r.r_r14, (unsigned long long)r.r_r15,
        (unsigned long long)r.r_rflags);
    out("END\n");
}

/* Breakpoint: waits until any thread executes <addr>, then reports that
 * thread's registers, a frame-pointer backtrace and the top of its stack,
 * restores the code and lets the game continue. Only one hit is caught. */
static void cmd_bp(pid_t pid, uint64_t addr, uint64_t timeout_ms, size_t stack_bytes) {
    uint8_t orig, cc = 0xCC;
    uint64_t page = addr & ~(uint64_t)0x3FFF, t0;
    int prot = 4, st, hit = 0, err = 0;
    size_t n, i;
    struct reg r;
    lwpid_t tid = 0;
    region *m = get_maps(pid, &n);
    if (!m) { out("ERR vmmap %d\n", errno); return; }
    for (i = 0; i < n; i++)
        if (addr >= m[i].start && addr < m[i].end) prot = m[i].prot;
    free(m);
    if (stack_bytes > 0x2000) stack_bytes = 0x2000;
    if (proc_read(pid, addr, &orig, 1) != 0) { out("ERR read\n"); return; }
    if (orig == 0xCC) { out("ERR already int3\n"); return; }
    if (pt_attach(pid) != 0) { out("ERR attach %d\n", errno); return; }
    if (kernel_mprotect(pid, (intptr_t)page, 0x4000, 7) != 0 || kernel_proc_copyin(pid, &cc, (intptr_t)addr, 1) != 0) {
        kernel_mprotect(pid, (intptr_t)page, 0x4000, prot);
        pt_detach(pid);
        out("ERR cannot patch code\n");
        return;
    }
    if (sys_ptrace(PT_CONTINUE, pid, (caddr_t)1, 0) != 0) err = 1;
    t0 = ms_now();
    while (!err && !hit) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w < 0 && errno != EINTR) { err = 2; break; }
        if (w == pid && (WIFEXITED(st) || WIFSIGNALED(st))) { out("ERR process died\n"); return; }
        if (w == pid && WIFSTOPPED(st)) {
            struct ptrace_lwpinfo li;
            if (sys_ptrace(PT_LWPINFO, pid, (caddr_t)&li, sizeof(li)) == 0 &&
                sys_ptrace(PT_GETREGS, li.pl_lwpid, (caddr_t)&r, 0) == 0 && WSTOPSIG(st) == SIGTRAP &&
                (uint64_t)r.r_rip == addr + 1) {
                tid = li.pl_lwpid;
                hit = 1;
                break;
            }
            sys_ptrace(PT_CONTINUE, pid, (caddr_t)1, WSTOPSIG(st) == SIGSTOP ? 0 : WSTOPSIG(st));
            continue;
        }
        if (ms_now() - t0 > timeout_ms) {
            kill(pid, SIGSTOP);
            waitpid(pid, &st, 0);
            break;
        }
        usleep(500);
    }
    /* the process is stopped here (hit, timeout or error): undo the patch */
    kernel_proc_copyin(pid, &orig, (intptr_t)addr, 1);
    kernel_mprotect(pid, (intptr_t)page, 0x4000, prot);
    /* Other threads may have hit the int3 at the same time: they stop with
     * rip = addr+1 and a pending SIGTRAP. Rewind them, report the stop to
     * nobody (continue with signal 0) and drain for a short while, so no
     * stray SIGTRAP reaches the game after we detach (that would kill it). */
    {
        static lwpid_t tids[2048];
        int nt = get_threads(pid, tids, 2048), k;
        for (k = 0; k < nt; k++) {
            struct reg o;
            if (tids[k] == tid) continue;
            if (sys_ptrace(PT_GETREGS, tids[k], (caddr_t)&o, 0) == 0 && (uint64_t)o.r_rip == addr + 1) {
                o.r_rip = (register_t)addr;
                sys_ptrace(PT_SETREGS, tids[k], (caddr_t)&o, 0);
            }
        }
    }
    if (hit) {
        uint64_t rbp = (uint64_t)r.r_rbp, stk[0x400];
        int k;
        r.r_rip = (register_t)addr; /* re-execute the original instruction */
        sys_ptrace(PT_SETREGS, tid, (caddr_t)&r, 0);
        out("hit tid %d\n", (int)tid);
        out("rip %llx rsp %llx rbp %llx\n", (unsigned long long)addr, (unsigned long long)r.r_rsp,
            (unsigned long long)r.r_rbp);
        out("rdi %llx rsi %llx rdx %llx rcx %llx r8 %llx r9 %llx\n", (unsigned long long)r.r_rdi,
            (unsigned long long)r.r_rsi, (unsigned long long)r.r_rdx, (unsigned long long)r.r_rcx,
            (unsigned long long)r.r_r8, (unsigned long long)r.r_r9);
        out("rax %llx rbx %llx r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx\n",
            (unsigned long long)r.r_rax, (unsigned long long)r.r_rbx, (unsigned long long)r.r_r10,
            (unsigned long long)r.r_r11, (unsigned long long)r.r_r12, (unsigned long long)r.r_r13,
            (unsigned long long)r.r_r14, (unsigned long long)r.r_r15);
        /* at function entry the return address is at [rsp]; then follow rbp */
        {
            uint64_t ret = 0;
            proc_read(pid, (uint64_t)r.r_rsp, &ret, 8);
            out("bt %llx\n", (unsigned long long)ret);
        }
        for (k = 0; k < 24 && rbp; k++) {
            uint64_t fr[2];
            if (proc_read(pid, rbp, fr, 16) != 0) break;
            out("bt %llx\n", (unsigned long long)fr[1]);
            if (fr[0] <= rbp) break;
            rbp = fr[0];
        }
        if (stack_bytes && proc_read(pid, (uint64_t)r.r_rsp, stk, stack_bytes) == 0)
            for (k = 0; k < (int)(stack_bytes / 8); k++)
                out("stk +%03x %llx\n", k * 8, (unsigned long long)stk[k]);
    }
    /* drain: let the game run 300 ms under our control, swallow late traps */
    {
        uint64_t d0 = ms_now();
        if (sys_ptrace(PT_CONTINUE, pid, (caddr_t)1, 0) == 0) {
            while (ms_now() - d0 < 300) {
                pid_t w = waitpid(pid, &st, WNOHANG);
                if (w == pid && WIFSTOPPED(st)) {
                    struct ptrace_lwpinfo li;
                    int sig = WSTOPSIG(st);
                    if (sys_ptrace(PT_LWPINFO, pid, (caddr_t)&li, sizeof(li)) == 0 && sig == SIGTRAP) {
                        struct reg o;
                        if (sys_ptrace(PT_GETREGS, li.pl_lwpid, (caddr_t)&o, 0) == 0 && (uint64_t)o.r_rip == addr + 1) {
                            o.r_rip = (register_t)addr;
                            sys_ptrace(PT_SETREGS, li.pl_lwpid, (caddr_t)&o, 0);
                        }
                        sig = 0;
                    }
                    sys_ptrace(PT_CONTINUE, pid, (caddr_t)1, sig == SIGSTOP ? 0 : sig);
                } else if (w == pid) {
                    out("ERR process died\n");
                    return;
                }
                usleep(500);
            }
            kill(pid, SIGSTOP);
            for (;;) { /* wait for our SIGSTOP; pass anything else on */
                if (waitpid(pid, &st, 0) != pid || !WIFSTOPPED(st) || WSTOPSIG(st) == SIGSTOP) break;
                sys_ptrace(PT_CONTINUE, pid, (caddr_t)1, WSTOPSIG(st) == SIGTRAP ? 0 : WSTOPSIG(st));
            }
        }
    }
    pt_detach(pid);
    if (hit) out("END\n");
    else if (err) out("ERR continue/wait %d\n", err);
    else out("ERR timeout (no hit)\n");
}

typedef struct notify_request {
    char useless[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static void cmd_notify(const char *text) {
    notify_request_t req;
    memset(&req, 0, sizeof(req));
    snprintf(req.message, sizeof(req.message), "%s", text);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
    out("OK\n");
}

/* ------------------------------------------------------------ main */

static void cmd_help(void) {
    const char *p = HELP_TEXT;
    send_all(p, strlen(p));
    out("END\n");
}

/* Returns 0 to stop the payload, -1 to drop the client, 1 to go on. */
static int handle(int fd, char *line) {
    char *argv[MAX_TOK], *rest = NULL, *p = line;
    int argc = 0;
    const char *cmd;
    pid_t pid;
    /* "notify" keeps the rest of the line as one argument */
    while (*p && argc < MAX_TOK) {
        while (*p == ' ' || *p == '\t') *p++ = 0;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (argc == 1 && !strcmp(argv[0], "notify")) {
            if (*p) {
                *p++ = 0;
                rest = p;
            }
            break;
        }
    }
    if (argc == 0) return 1;
    cmd = argv[0];
    pid = argc >= 2 ? (pid_t)atoi(argv[1]) : 0;
    if (!strcmp(cmd, "help")) cmd_help();
    else if (!strcmp(cmd, "ps")) cmd_ps();
    else if (!strcmp(cmd, "maps") && argc >= 2) cmd_maps(pid);
    else if (!strcmp(cmd, "base") && argc >= 2) cmd_base(pid, argc >= 3 ? (uint32_t)atoi(argv[2]) : 0);
    else if (!strcmp(cmd, "threads") && argc >= 2) cmd_threads(pid);
    else if (!strcmp(cmd, "read") && argc >= 4) cmd_read(pid, parse_hex(argv[2]), (size_t)parse_num(argv[3]));
    else if (!strcmp(cmd, "write") && argc >= 4) {
        /* hex may contain spaces: join everything after <addr> */
        char hex[MAX_LINE];
        size_t n = 0;
        int k;
        for (k = 3; k < argc; k++) {
            size_t l = strlen(argv[k]);
            if (n + l >= sizeof(hex)) { out("ERR len\n"); return 1; }
            memcpy(hex + n, argv[k], l);
            n += l;
        }
        hex[n] = 0;
        cmd_write(pid, parse_hex(argv[2]), hex);
    } else if (!strcmp(cmd, "writebin") && argc >= 4) {
        if (cmd_writebin(fd, pid, parse_hex(argv[2]), (size_t)parse_num(argv[3])) != 0) return -1;
    } else if (!strcmp(cmd, "protect") && argc >= 5)
        cmd_protect(pid, parse_hex(argv[2]), (size_t)parse_num(argv[3]), (int)parse_num(argv[4]));
    else if (!strcmp(cmd, "dlsym") && argc >= 4) cmd_dlsym(pid, argv[2], argv[3]);
    else if (!strcmp(cmd, "find") && argc >= 5) {
        char pat[1024];
        size_t n = 0;
        int k;
        for (k = 4; k < argc; k++) {
            size_t l = strlen(argv[k]);
            if (n + l >= sizeof(pat)) { out("ERR pattern\n"); return 1; }
            memcpy(pat + n, argv[k], l);
            n += l;
        }
        pat[n] = 0;
        cmd_find(pid, parse_hex(argv[2]), parse_hex(argv[3]), pat);
    } else if (!strcmp(cmd, "regs") && argc >= 2) cmd_regs(pid, argc >= 3 ? (lwpid_t)atoi(argv[2]) : 0);
    else if (!strcmp(cmd, "call") && argc >= 3) cmd_call(pid, parse_hex(argv[2]), argc - 3, argv + 3);
    else if (!strcmp(cmd, "syscall") && argc >= 3) cmd_syscall(pid, (long)parse_num(argv[2]), argc - 3, argv + 3);
    else if (!strcmp(cmd, "alloc") && argc >= 3)
        cmd_alloc(pid, (size_t)parse_num(argv[2]), argc >= 4 ? (int)parse_num(argv[3]) : PROT_READ | PROT_WRITE);
    else if (!strcmp(cmd, "bp") && argc >= 3)
        cmd_bp(pid, parse_hex(argv[2]), argc >= 4 ? parse_num(argv[3]) : 30000, argc >= 5 ? (size_t)parse_num(argv[4]) : 0x100);
    else if (!strcmp(cmd, "notify")) cmd_notify(rest ? rest : "");
    else if (!strcmp(cmd, "scan") && argc >= 4) cmd_scan(pid, strtof(argv[2], NULL), strtof(argv[3], NULL));
    else if (!strcmp(cmd, "vscan") && argc >= 4)
        cmd_vscan(pid, strtof(argv[2], NULL), strtof(argv[3], NULL), argc >= 5 && atoi(argv[4]));
    else if (!strcmp(cmd, "filter") && argc >= 2)
        cmd_filter(argv[1], argc >= 3 ? strtof(argv[2], NULL) : 0, argc >= 4 ? strtof(argv[3], NULL) : 0);
    else if (!strcmp(cmd, "ptrscan") && argc >= 4) cmd_ptrscan(pid, parse_hex(argv[2]), parse_hex(argv[3]));
    else if (!strcmp(cmd, "cands")) cmd_cands(argc >= 2 ? (size_t)atoi(argv[1]) : 50);
    else if (!strcmp(cmd, "quit")) { out("OK bye\n"); return 0; }
    else out("ERR unknown command (try help)\n");
    return 1;
}

/* One thread per client; commands of all clients run one at a time.
 * The mutex is initialised in main (no static initialiser on the PS5). */
static pthread_mutex_t g_lock;

/* Small log for diagnosis, readable over FTP: /data/nextgenm/probe.log */
static void plog(const char *fmt, ...) {
    FILE *f = fopen("/data/nextgenm/probe.log", "a");
    va_list ap;
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void *client_thread(void *arg) {
    int fd = (int)(intptr_t)arg, r = 1;
    char *line = malloc(MAX_LINE);
    struct timeval tv = {30, 0};
    plog("client %d: thread start", fd);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)); /* dead PC must not block us */
    pthread_mutex_lock(&g_lock);
    g_fd = fd;
    out("ngm-probe 2\n");
    pthread_mutex_unlock(&g_lock);
    while (line && read_line(fd, line, MAX_LINE) >= 0) {
        pthread_mutex_lock(&g_lock);
        g_fd = fd;
        r = handle(fd, line);
        g_fd = -1;
        pthread_mutex_unlock(&g_lock);
        if (r <= 0) break;
    }
    plog("client %d: closed (%d)", fd, r);
    free(line);
    close(fd);
    if (r == 0) exit(0);
    return NULL;
}

int main(void) {
    struct sockaddr_in sa;
    int srv, one = 1;

    signal(SIGPIPE, SIG_IGN);
    mkdir("/data/nextgenm", 0777);
    plog("ngm-probe 2 start, pid %d", (int)getpid());
    if (pthread_mutex_init(&g_lock, NULL) != 0) { plog("mutex init failed"); return 1; }
    g_chunk = malloc(CHUNK);
    if (!g_chunk) return 1;
    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(PROBE_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(srv, 8) != 0) {
        printf("[ngm-probe] Port %d belegt\n", PROBE_PORT);
        return 1;
    }
    printf("[ngm-probe] läuft auf Port %d\n", PROBE_PORT);
    for (;;) {
        pthread_t th;
        pthread_attr_t at;
        int fd = accept(srv, NULL, NULL), e;
        if (fd < 0) continue;
        plog("accept %d", fd);
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
        pthread_attr_init(&at);
        pthread_attr_setstacksize(&at, 1u << 20);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        e = pthread_create(&th, &at, client_thread, (void *)(intptr_t)fd);
        pthread_attr_destroy(&at);
        if (e != 0) {
            plog("pthread_create failed (%d), serving inline", e);
            client_thread((void *)(intptr_t)fd);
        }
    }
}
