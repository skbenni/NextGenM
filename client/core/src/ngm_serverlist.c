#include "ngm_serverlist.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QUERY_RETRY_MS 700
#define QUERY_TRIES 3

/* Copies src into dst, truncating at a UTF-8 character boundary. */
static void copy_utf8(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int host_char_ok(char ch, int ipv6) {
    unsigned char c = (unsigned char)ch;
    if (isalnum(c) || c == '.' || c == '-') return 1;
    return ipv6 && (c == ':' || c == '%');
}

static int parse_port(const char *s, uint16_t *port) {
    unsigned long v = 0;
    if (!*s) return 0;
    for (; *s; s++) {
        if (!isdigit((unsigned char)*s)) return 0;
        v = v * 10 + (unsigned long)(*s - '0');
        if (v > 65535) return 0;
    }
    if (v == 0) return 0;
    *port = (uint16_t)v;
    return 1;
}

int ngm_parse_address(const char *in, char *host, size_t host_cap, uint16_t *port) {
    char buf[NGM_MAX_HOST_LEN + 16];
    char *s, *end, *colon;
    size_t n, i;
    int ipv6 = 0;
    if (!in || !host || !port || host_cap == 0) return NGM_ERR_ARG;
    while (isspace((unsigned char)*in)) in++;
    n = strlen(in);
    while (n && isspace((unsigned char)in[n - 1])) n--;
    if (n == 0 || n >= sizeof(buf)) return NGM_ERR_ARG;
    memcpy(buf, in, n);
    buf[n] = 0;
    s = buf;
    *port = NGM_DEFAULT_PORT;

    if (*s == '[') { /* [ipv6]:port */
        end = strchr(s, ']');
        if (!end) return NGM_ERR_ARG;
        *end = 0;
        s++;
        ipv6 = 1;
        if (end[1] == ':') {
            if (!parse_port(end + 2, port)) return NGM_ERR_ARG;
        } else if (end[1] != 0) {
            return NGM_ERR_ARG;
        }
    } else {
        colon = strchr(s, ':');
        if (colon && strchr(colon + 1, ':')) {
            ipv6 = 1; /* bare IPv6 literal, no port */
        } else if (colon) {
            *colon = 0;
            if (!parse_port(colon + 1, port)) return NGM_ERR_ARG;
        }
    }
    n = strlen(s);
    if (n == 0 || n > NGM_MAX_HOST_LEN || n >= host_cap) return NGM_ERR_ARG;
    for (i = 0; i < n; i++)
        if (!host_char_ok(s[i], ipv6)) return NGM_ERR_ARG;
    if (!ipv6 && (s[0] == '-' || s[0] == '.' || s[n - 1] == '-')) return NGM_ERR_ARG;
    for (i = 0; i <= n; i++) host[i] = (char)tolower((unsigned char)s[i]);
    return NGM_OK;
}

void ngm_serverlist_init(ngm_server_list *l) {
    int i;
    memset(l, 0, sizeof(*l));
    for (i = 0; i < NGM_MAX_SERVERS; i++) l->entries[i].sock = NGM_SOCK_INVALID;
    l->rng = (uint32_t)(uintptr_t)l ^ 0x5bd1e995u;
}

int ngm_serverlist_add(ngm_server_list *l, const char *address) {
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    int i, rc;
    ngm_server_entry *e;
    if (!l) return NGM_ERR_ARG;
    rc = ngm_parse_address(address, host, sizeof(host), &port);
    if (rc != NGM_OK) return rc;
    for (i = 0; i < l->count; i++)
        if (l->entries[i].port == port && strcmp(l->entries[i].host, host) == 0) return i;
    if (l->count >= NGM_MAX_SERVERS) return NGM_ERR_SPACE;
    e = &l->entries[l->count];
    memset(e, 0, sizeof(*e));
    e->sock = NGM_SOCK_INVALID;
    snprintf(e->host, sizeof(e->host), "%s", host);
    e->port = port;
    e->ping_ms = -1;
    return l->count++;
}

int ngm_serverlist_remove(ngm_server_list *l, int index) {
    if (!l || index < 0 || index >= l->count) return NGM_ERR_ARG;
    ngm_net_close(l->entries[index].sock);
    memmove(&l->entries[index], &l->entries[index + 1], (size_t)(l->count - index - 1) * sizeof(ngm_server_entry));
    l->count--;
    l->entries[l->count].sock = NGM_SOCK_INVALID;
    return NGM_OK;
}

int ngm_serverlist_load(ngm_server_list *l, const char *path) {
    char line[NGM_MAX_HOST_LEN + 32];
    FILE *f;
    if (!l || !path) return NGM_ERR_ARG;
    f = fopen(path, "r");
    if (!f) return NGM_OK; /* first start: no file yet */
    while (fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) ngm_serverlist_add(l, line); /* ignore invalid lines */
    }
    fclose(f);
    return NGM_OK;
}

int ngm_serverlist_save(const ngm_server_list *l, const char *path) {
    FILE *f;
    int i, ok;
    if (!l || !path) return NGM_ERR_ARG;
    f = fopen(path, "w");
    if (!f) return NGM_ERR_NET;
    fprintf(f, "# NextGenM Serverliste: eine Adresse pro Zeile (host:port)\n");
    for (i = 0; i < l->count; i++) {
        const ngm_server_entry *e = &l->entries[i];
        if (strchr(e->host, ':')) fprintf(f, "[%s]:%u\n", e->host, (unsigned)e->port);
        else fprintf(f, "%s:%u\n", e->host, (unsigned)e->port);
    }
    ok = !ferror(f);
    return (fclose(f) == 0 && ok) ? NGM_OK : NGM_ERR_NET;
}

static void send_query(ngm_server_list *l, ngm_server_entry *e, uint64_t now_ms) {
    uint8_t buf[16];
    int n;
    uint32_t x = l->rng ? l->rng : 1u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    l->rng = x;
    e->nonce = x;
    n = ngm_encode_query(buf, sizeof(buf), e->nonce);
    if (n > 0) ngm_net_send(e->sock, &e->addr, buf, (size_t)n);
    e->sent_ms = now_ms;
    e->tries++;
}

void ngm_serverlist_refresh(ngm_server_list *l, uint64_t now_ms) {
    int i;
    if (!l) return;
    l->rng ^= (uint32_t)now_ms * 2654435761u;
    for (i = 0; i < l->count; i++) {
        ngm_server_entry *e = &l->entries[i];
        ngm_net_close(e->sock);
        e->sock = NGM_SOCK_INVALID;
        e->tries = 0;
        if (ngm_net_resolve(e->host, e->port, &e->addr) != NGM_OK || ngm_net_open(&e->addr, &e->sock) != NGM_OK) {
            e->status = NGM_SRV_BAD_ADDRESS;
            continue;
        }
        e->status = NGM_SRV_QUERYING;
        send_query(l, e, now_ms);
    }
}

void ngm_serverlist_update(ngm_server_list *l, uint64_t now_ms) {
    uint8_t buf[NGM_MAX_PACKET + 1];
    ngm_addr from;
    ngm_packet *pkt;
    int i, n;
    if (!l) return;
    pkt = (ngm_packet *)malloc(sizeof(*pkt));
    if (!pkt) return;
    for (i = 0; i < l->count; i++) {
        ngm_server_entry *e = &l->entries[i];
        if (e->status != NGM_SRV_QUERYING) continue;
        while ((n = ngm_net_recv(e->sock, buf, sizeof(buf), &from)) > 0) {
            if (n > NGM_MAX_PACKET || !ngm_addr_equal(&from, &e->addr)) continue;
            if (ngm_decode(buf, (size_t)n, pkt, NULL) != NGM_OK || pkt->type != NGM_PKT_INFO || pkt->u.info.nonce != e->nonce) continue;
            copy_utf8(e->name, sizeof(e->name), pkt->u.info.name);
            copy_utf8(e->description, sizeof(e->description), pkt->u.info.description);
            e->players = pkt->u.info.players;
            e->max_players = pkt->u.info.max_players;
            e->game_version = pkt->u.info.game_version;
            e->platform_mask = pkt->u.info.platform_mask;
            e->ping_ms = (int)(now_ms - e->sent_ms);
            e->status = NGM_SRV_ONLINE;
            break;
        }
        if (e->status == NGM_SRV_QUERYING && now_ms - e->sent_ms >= QUERY_RETRY_MS) {
            if (e->tries >= QUERY_TRIES) e->status = NGM_SRV_OFFLINE;
            else send_query(l, e, now_ms);
        }
        if (e->status != NGM_SRV_QUERYING) {
            ngm_net_close(e->sock);
            e->sock = NGM_SOCK_INVALID;
        }
    }
    free(pkt);
}

void ngm_serverlist_close(ngm_server_list *l) {
    int i;
    if (!l) return;
    for (i = 0; i < l->count; i++) {
        ngm_net_close(l->entries[i].sock);
        l->entries[i].sock = NGM_SOCK_INVALID;
    }
}
