#include "ngm_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ngm_menu {
    ngm_client *client;
    ngm_server_list servers;
    char path[256];
    ngm_menu_screen screen;
    int selected;
    char status[320];
    char title[96];
    char lines[NGM_MENU_MAX_LINES][NGM_MENU_LINE_LEN];
    int line_count;
};

/* SERVERS screen layout: 0 = "+ Server hinzufügen", 1..count = servers, last = "Zurück". */
static int servers_line_count(const ngm_menu *m) { return m->servers.count + 2; }

static void set_status(ngm_menu *m, const char *s) { snprintf(m->status, sizeof(m->status), "%s", s ? s : ""); }

ngm_menu *ngm_menu_create(ngm_client *client, const char *servers_path) {
    ngm_menu *m;
    if (!client || !servers_path) return NULL;
    m = (ngm_menu *)calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->client = client;
    snprintf(m->path, sizeof(m->path), "%s", servers_path);
    ngm_serverlist_init(&m->servers);
    ngm_serverlist_load(&m->servers, m->path);
    m->screen = NGM_SCREEN_CLOSED;
    return m;
}

void ngm_menu_destroy(ngm_menu *m) {
    if (!m) return;
    ngm_serverlist_close(&m->servers);
    free(m);
}

void ngm_menu_open(ngm_menu *m, uint64_t now_ms) {
    if (!m) return;
    if (ngm_client_state(m->client) == NGM_CONN_CONNECTED) {
        m->screen = NGM_SCREEN_SESSION;
        m->selected = 0;
        set_status(m, "");
        return;
    }
    m->screen = NGM_SCREEN_SERVERS;
    m->selected = 0;
    set_status(m, m->servers.count ? "" : "Noch keine Server – füge einen mit IP oder Domain hinzu");
    ngm_serverlist_refresh(&m->servers, now_ms);
}

void ngm_menu_close(ngm_menu *m) {
    if (m) m->screen = NGM_SCREEN_CLOSED;
}

static void connect_selected(ngm_menu *m, int idx, uint64_t now_ms) {
    const ngm_server_entry *e = &m->servers.entries[idx];
    char msg[320];
    if (ngm_client_connect(m->client, e->host, e->port, now_ms) != NGM_OK) {
        set_status(m, ngm_client_last_error(m->client));
        return;
    }
    m->screen = NGM_SCREEN_CONNECTING;
    snprintf(msg, sizeof(msg), "Verbinde mit %s:%u …", e->host, (unsigned)e->port);
    set_status(m, msg);
}

void ngm_menu_input(ngm_menu *m, ngm_menu_input_t in, uint64_t now_ms) {
    int count;
    if (!m) return;
    switch (m->screen) {
    case NGM_SCREEN_SERVERS:
        count = servers_line_count(m);
        if (in == NGM_IN_UP) m->selected = (m->selected + count - 1) % count;
        else if (in == NGM_IN_DOWN) m->selected = (m->selected + 1) % count;
        else if (in == NGM_IN_BACK) ngm_menu_close(m);
        else if (in == NGM_IN_REFRESH) ngm_serverlist_refresh(&m->servers, now_ms);
        else if (in == NGM_IN_SECONDARY && m->selected >= 1 && m->selected <= m->servers.count) {
            ngm_serverlist_remove(&m->servers, m->selected - 1);
            ngm_serverlist_save(&m->servers, m->path);
            if (m->selected > m->servers.count) m->selected = m->servers.count;
            set_status(m, "Server entfernt");
        } else if (in == NGM_IN_ACCEPT) {
            if (m->selected == 0) {
                m->screen = NGM_SCREEN_ADD;
                set_status(m, "");
            } else if (m->selected <= m->servers.count) {
                connect_selected(m, m->selected - 1, now_ms);
            } else {
                ngm_menu_close(m);
            }
        }
        break;
    case NGM_SCREEN_ADD:
        if (in == NGM_IN_BACK) m->screen = NGM_SCREEN_SERVERS;
        break;
    case NGM_SCREEN_CONNECTING:
        if (in == NGM_IN_BACK) {
            ngm_client_disconnect(m->client);
            m->screen = NGM_SCREEN_SERVERS;
            set_status(m, "Abgebrochen");
        }
        break;
    case NGM_SCREEN_SESSION:
        /* 0 = Weiterspielen, 1 = Server verlassen */
        if (in == NGM_IN_UP || in == NGM_IN_DOWN) m->selected ^= 1;
        else if (in == NGM_IN_BACK || (in == NGM_IN_ACCEPT && m->selected == 0)) ngm_menu_close(m);
        else if (in == NGM_IN_ACCEPT && m->selected == 1) {
            ngm_client_disconnect(m->client);
            m->screen = NGM_SCREEN_SERVERS;
            m->selected = 0;
            set_status(m, "Server verlassen");
            ngm_serverlist_refresh(&m->servers, now_ms);
        }
        break;
    default:
        break;
    }
}

void ngm_menu_text(ngm_menu *m, const char *text, uint64_t now_ms) {
    int idx;
    if (!m || m->screen != NGM_SCREEN_ADD) return;
    m->screen = NGM_SCREEN_SERVERS;
    if (!text || !*text) return;
    idx = ngm_serverlist_add(&m->servers, text);
    if (idx < 0) {
        set_status(m, idx == NGM_ERR_SPACE ? "Serverliste ist voll" : "Ungültige Adresse – Beispiel: 203.0.113.5:27450 oder play.example.com");
        return;
    }
    if (ngm_serverlist_save(&m->servers, m->path) != NGM_OK) set_status(m, "Server hinzugefügt (konnte nicht gespeichert werden)");
    else set_status(m, "Server hinzugefügt");
    m->selected = idx + 1;
    ngm_serverlist_refresh(&m->servers, now_ms);
}

void ngm_menu_update(ngm_menu *m, uint64_t now_ms) {
    if (!m) return;
    ngm_client_update(m->client, now_ms);
    if (m->screen == NGM_SCREEN_SERVERS) ngm_serverlist_update(&m->servers, now_ms);
    if (m->screen == NGM_SCREEN_CONNECTING) {
        ngm_conn_state st = ngm_client_state(m->client);
        if (st == NGM_CONN_CONNECTED) {
            m->screen = NGM_SCREEN_CLOSED; /* back into the world */
            set_status(m, "");
        } else if (st == NGM_CONN_DISCONNECTED) {
            m->screen = NGM_SCREEN_SERVERS;
            set_status(m, ngm_client_last_error(m->client));
        }
    }
    if (m->screen == NGM_SCREEN_SESSION && ngm_client_state(m->client) != NGM_CONN_CONNECTED) {
        m->screen = NGM_SCREEN_SERVERS;
        m->selected = 0;
        set_status(m, ngm_client_last_error(m->client));
    }
}

static void server_line(const ngm_server_entry *e, char *out, size_t cap) {
    switch (e->status) {
    case NGM_SRV_ONLINE:
        snprintf(out, cap, "%s   %u/%u Spieler   %d ms", e->name, (unsigned)e->players, (unsigned)e->max_players, e->ping_ms);
        break;
    case NGM_SRV_QUERYING: snprintf(out, cap, "%s:%u   …", e->host, (unsigned)e->port); break;
    case NGM_SRV_OFFLINE: snprintf(out, cap, "%s:%u   offline", e->host, (unsigned)e->port); break;
    case NGM_SRV_BAD_ADDRESS: snprintf(out, cap, "%s:%u   Adresse nicht gefunden", e->host, (unsigned)e->port); break;
    default: snprintf(out, cap, "%s:%u", e->host, (unsigned)e->port); break;
    }
}

void ngm_menu_view_get(ngm_menu *m, ngm_menu_view *v) {
    int i;
    if (!m || !v) return;
    memset(v, 0, sizeof(*v));
    v->status = m->status;
    v->title = m->title;
    m->line_count = 0;
    switch (m->screen) {
    case NGM_SCREEN_CLOSED:
        return;
    case NGM_SCREEN_SERVERS:
    case NGM_SCREEN_ADD:
        snprintf(m->title, sizeof(m->title), "Online Modus – Server");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "+ Server hinzufügen");
        for (i = 0; i < m->servers.count; i++) server_line(&m->servers.entries[i], m->lines[m->line_count++], NGM_MENU_LINE_LEN);
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Zurück");
        if (m->screen == NGM_SCREEN_ADD) {
            v->wants_text = 1;
            v->text_prompt = "Server-Adresse (IP oder Domain, optional :Port)";
        }
        break;
    case NGM_SCREEN_CONNECTING:
        snprintf(m->title, sizeof(m->title), "Online Modus");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Abbrechen");
        break;
    case NGM_SCREEN_SESSION:
        snprintf(m->title, sizeof(m->title), "%s – %d Mitspieler – %d ms", ngm_client_server_name(m->client),
                 ngm_client_remote_count(m->client), ngm_client_ping_ms(m->client));
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Weiterspielen");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Server verlassen");
        break;
    }
    v->visible = 1;
    v->count = m->line_count;
    for (i = 0; i < m->line_count; i++) v->lines[i] = m->lines[i];
    v->selected = m->selected < m->line_count ? m->selected : 0;
}

ngm_menu_screen ngm_menu_screen_get(const ngm_menu *m) { return m ? m->screen : NGM_SCREEN_CLOSED; }
ngm_server_list *ngm_menu_servers(ngm_menu *m) { return m ? &m->servers : NULL; }
