#include "ngm_ipc.h"

#include <stdio.h>
#include <string.h>

/* Copies src into dst and turns line breaks into spaces: one item = one line. */
static void one_line(char *dst, size_t cap, const char *src) {
    size_t i;
    if (dst != src) snprintf(dst, cap, "%s", src ? src : "");
    for (i = 0; dst[i]; i++)
        if (dst[i] == '\n' || dst[i] == '\r') dst[i] = ' ';
}

ngm_ipc_cmd ngm_ipc_parse(const char *line, ngm_ipc_args *a) {
    char cmd[16], host[NGM_MAX_HOST_LEN + 2], extra[2];
    unsigned port = 0;
    int n, key;
    size_t len;
    if (!line || !a) return NGM_IPC_BAD;
    memset(a, 0, sizeof(*a));
    if (!strncmp(line, "text ", 5)) {
        snprintf(a->text, sizeof(a->text), "%s", line + 5);
        len = strlen(a->text);
        while (len && (a->text[len - 1] == '\n' || a->text[len - 1] == '\r')) a->text[--len] = 0;
        one_line(a->text, sizeof(a->text), a->text); /* a password may end in a space: keep it */
        return NGM_IPC_TEXT;
    }
    n = sscanf(line, "%15s %254s %u %1s", cmd, host, &port, extra);
    if (n == 1 && !strcmp(cmd, "status")) return NGM_IPC_STATUS;
    if (n == 1 && !strcmp(cmd, "view")) return NGM_IPC_VIEW;
    if (n == 1 && !strcmp(cmd, "open")) return NGM_IPC_OPEN;
    if (n == 1 && !strcmp(cmd, "cancel")) return NGM_IPC_CANCEL;
    if (n == 1 && !strcmp(cmd, "leave")) return NGM_IPC_LEAVE;
    if (n == 2 && !strcmp(cmd, "key") && sscanf(host, "%d%1s", &key, extra) == 1 && key >= NGM_IN_UP &&
        key <= NGM_IN_REFRESH) {
        a->key = key;
        return NGM_IPC_KEY;
    }
    if (n == 3 && !strcmp(cmd, "join") && port >= 1 && port <= 65535 && strlen(host) <= NGM_MAX_HOST_LEN) {
        uint16_t p;
        /* the host must pass the same check as a typed address */
        if (ngm_parse_address(host, a->host, sizeof(a->host), &p) != NGM_OK) return NGM_IPC_BAD;
        a->port = (uint16_t)port;
        return NGM_IPC_JOIN;
    }
    return NGM_IPC_BAD;
}

size_t ngm_ipc_status(const ngm_client *c, int game_running, char *out, size_t cap) {
    ngm_download_info d;
    char text[128];
    int n;
    memset(&d, 0, sizeof(d));
    text[0] = 0;
    if (c) {
        ngm_client_downloads(c, &d);
        one_line(text, sizeof(text),
                 ngm_client_state(c) == NGM_CONN_DISCONNECTED ? ngm_client_last_error(c) : ngm_client_server_name(c));
    }
    n = snprintf(out, cap, "status %d %d %d %d %llu %llu %d %s\n", c ? (int)ngm_client_state(c) : 0, game_running ? 1 : 0,
                 d.files_done, d.files_total, (unsigned long long)d.bytes_done, (unsigned long long)d.bytes_total,
                 d.ready ? 1 : 0, text);
    if (n < 0) return 0;
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

/* Appends "<key> <text>\n" if it fits with room for "end\n". */
static void put(char *out, size_t cap, size_t *len, const char *key, const char *text) {
    char line[NGM_MENU_LINE_LEN * 2 + 32];
    char clean[NGM_MENU_LINE_LEN * 2];
    size_t n;
    one_line(clean, sizeof(clean), text);
    n = (size_t)snprintf(line, sizeof(line), "%s %s\n", key, clean);
    if (*len + n + 5 > cap) return;
    memcpy(out + *len, line, n + 1);
    *len += n;
}

size_t ngm_ipc_view(const ngm_menu_view *v, char *out, size_t cap) {
    size_t len = 0;
    char num[32];
    int i;
    if (!out || cap < 16) return 0;
    out[0] = 0;
    if (v && v->visible) {
        put(out, cap, &len, "title", v->title);
        snprintf(num, sizeof(num), "%d", v->selected);
        put(out, cap, &len, "selected", num);
        put(out, cap, &len, "status", v->status);
        put(out, cap, &len, "detail", v->detail);
        if (v->wants_text) {
            char p[NGM_MENU_LINE_LEN + 4];
            snprintf(p, sizeof(p), "%d %s", v->text_secret ? 1 : 0, v->text_prompt ? v->text_prompt : "");
            put(out, cap, &len, "prompt", p);
        }
        for (i = 0; i < v->count && i < NGM_MENU_MAX_LINES; i++) put(out, cap, &len, "line", v->lines[i]);
    }
    memcpy(out + len, "end\n", 5);
    return len + 4;
}
