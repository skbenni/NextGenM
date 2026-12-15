#include "ngm_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ngm_menu {
    ngm_client *client;
    ngm_central *central;
    ngm_server_list servers;
    char path[256];
    ngm_menu_screen screen;
    int selected;
    char status[320];
    char title[96];
    char lines[NGM_MENU_MAX_LINES][NGM_MENU_LINE_LEN];
    int line_count;
    char detail[NGM_MAX_STR + 128];
    /* ACCOUNT and LOGIN screens: step 0 = choose, 1 = name, 2 = password, 3 = repeat (create) */
    int acc_step, acc_create;
    char acc_name[NGM_MAX_NAME_LEN + 1];
    char acc_pw[128];
    /* LOGIN: waiting for the central server's answer */
    int login_wait;
    /* the player chose "Continue without account" */
    int skipped;
    /* the LOGIN screen opened because the connected server asks for it */
    int login_server;
    /* CHARACTER screen: step 0 = choose, 1 = first name, 2 = last name */
    int chr_step;
    char chr_first[64];
    /* last ticket / official list handed on */
    uint32_t ticket_gen, list_gen;
    /* launcher mode: prepare, then NGM_SCREEN_READY with this request */
    int launcher;
    ngm_join_request join;
    /* 1-based server entry whose join stopped because its key changed:
       pressing accept on it once more trusts the new key */
    int key_warning;
};

/* ACCOUNT / LOGIN screens: 0 = Log in, 1 = Create account, 2 = Leave server / Continue without account. */
#define ACCOUNT_LINES 3
/* SESSION screen: 0 = Resume, 1 = Chat, 2 = Leave server. */
#define SESSION_LINES 3
/* CHARACTER screen: 0 = Choose a name, 1 = Leave server. */
#define CHARACTER_LINES 2

static void acc_clear(ngm_menu *m) {
    memset(m->acc_pw, 0, sizeof(m->acc_pw)); /* do not keep the password around */
    m->acc_step = 0;
}

static int central_on(const ngm_menu *m) { return ngm_central_enabled(m->central); }

/* SERVERS screen layout: 0 = "+ Add server", 1..count = servers,
   then (with central accounts) the account line, last = "Back". */
static int account_line(const ngm_menu *m) { return central_on(m) ? m->servers.count + 1 : -1; }
static int servers_line_count(const ngm_menu *m) { return m->servers.count + 2 + (central_on(m) ? 1 : 0); }

static void set_status(ngm_menu *m, const char *s) { snprintf(m->status, sizeof(m->status), "%s", s ? s : ""); }

ngm_menu *ngm_menu_create(ngm_client *client, const char *servers_path) {
    ngm_menu *m;
    ngm_client_config cfg;
    if (!client || !servers_path) return NULL;
    m = (ngm_menu *)calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->client = client;
    ngm_client_config_of(client, &cfg);
    m->central = ngm_central_create(&cfg);
    snprintf(m->path, sizeof(m->path), "%s", servers_path);
    ngm_serverlist_init(&m->servers);
    ngm_serverlist_load(&m->servers, m->path);
    m->screen = NGM_SCREEN_CLOSED;
    m->ticket_gen = (uint32_t)-1; /* hand the saved ticket on at the first update */
    return m;
}

void ngm_menu_destroy(ngm_menu *m) {
    if (!m) return;
    ngm_serverlist_close(&m->servers);
    ngm_central_destroy(m->central);
    free(m);
}

static void show_servers(ngm_menu *m, const char *status, uint64_t now_ms) {
    m->login_server = 0;
    m->screen = NGM_SCREEN_SERVERS;
    m->selected = 0;
    set_status(m, status ? status : (m->servers.count ? "" : "No servers yet – add one by IP or domain"));
    ngm_serverlist_refresh(&m->servers, now_ms);
}

void ngm_menu_open(ngm_menu *m, uint64_t now_ms) {
    if (!m) return;
    if (ngm_client_state(m->client) == NGM_CONN_CONNECTED) {
        m->screen = NGM_SCREEN_SESSION;
        m->selected = 0;
        set_status(m, "");
        return;
    }
    if (central_on(m)) ngm_central_refresh(m->central, now_ms); /* official list, fresh ticket */
    if (central_on(m) && !ngm_central_logged_in(m->central) && !m->skipped) {
        m->screen = NGM_SCREEN_LOGIN;
        m->selected = 0;
        acc_clear(m);
        set_status(m, "Log in with your NextGenM account – one account for every server");
        return;
    }
    show_servers(m, NULL, now_ms);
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
    memset(&m->join, 0, sizeof(m->join));
    snprintf(m->join.host, sizeof(m->join.host), "%s", e->host);
    m->join.port = e->port;
    snprintf(m->join.server_name, sizeof(m->join.server_name), "%.*s", (int)sizeof(m->join.server_name) - 1, e->status == NGM_SRV_ONLINE || e->official ? e->name : e->host);
    m->join.flags = e->flags;
    m->screen = NGM_SCREEN_CONNECTING;
    snprintf(msg, sizeof(msg), "Connecting to %s:%u …", e->host, (unsigned)e->port);
    set_status(m, msg);
}

static void leave(ngm_menu *m, const char *why, uint64_t now_ms) {
    ngm_client_disconnect(m->client);
    acc_clear(m);
    m->chr_step = 0;
    show_servers(m, why, now_ms);
}

/* Up/down/accept on a list screen; returns the accepted line or -1. */
static int list_nav(ngm_menu *m, ngm_menu_input_t in, int count) {
    if (in == NGM_IN_UP) m->selected = (m->selected + count - 1) % count;
    else if (in == NGM_IN_DOWN) m->selected = (m->selected + 1) % count;
    else if (in == NGM_IN_ACCEPT) return m->selected;
    return -1;
}

void ngm_menu_input(ngm_menu *m, ngm_menu_input_t in, uint64_t now_ms) {
    int count, line;
    if (!m) return;
    switch (m->screen) {
    case NGM_SCREEN_SERVERS:
        count = servers_line_count(m);
        if (m->key_warning) {
            int entry = m->key_warning;
            m->key_warning = 0;
            if (in == NGM_IN_ACCEPT && m->selected == entry && entry <= m->servers.count) {
                const ngm_server_entry *e = &m->servers.entries[entry - 1];
                ngm_client_config cfg;
                ngm_client_config_of(m->client, &cfg);
                ngm_client_trust_new_key(&cfg, e->host, e->port);
                connect_selected(m, entry - 1, now_ms);
                break;
            }
            set_status(m, "Kept the old key");
            if (in == NGM_IN_ACCEPT) break;
        }
        if (in == NGM_IN_BACK) ngm_menu_close(m);
        else if (in == NGM_IN_REFRESH) {
            ngm_serverlist_refresh(&m->servers, now_ms);
            if (central_on(m)) ngm_central_refresh(m->central, now_ms);
        } else if (in == NGM_IN_SECONDARY && m->selected >= 1 && m->selected <= m->servers.count) {
            if (m->servers.entries[m->selected - 1].official) {
                set_status(m, "Servers of the official list cannot be removed");
                break;
            }
            ngm_serverlist_remove(&m->servers, m->selected - 1);
            ngm_serverlist_save(&m->servers, m->path);
            if (m->selected > m->servers.count) m->selected = m->servers.count;
            set_status(m, "Server removed");
        } else if ((line = list_nav(m, in, count)) >= 0) {
            if (line == 0) {
                m->screen = NGM_SCREEN_ADD;
                set_status(m, "");
            } else if (line <= m->servers.count) {
                connect_selected(m, line - 1, now_ms);
            } else if (line == account_line(m)) {
                if (ngm_central_logged_in(m->central)) {
                    ngm_central_logout(m->central);
                    set_status(m, "Logged out");
                } else {
                    m->screen = NGM_SCREEN_LOGIN;
                    m->selected = 0;
                    acc_clear(m);
                    set_status(m, "");
                }
            } else {
                ngm_menu_close(m);
            }
        }
        break;
    case NGM_SCREEN_ADD:
        if (in == NGM_IN_BACK) m->screen = NGM_SCREEN_SERVERS;
        break;
    case NGM_SCREEN_CONNECTING:
        if (in == NGM_IN_BACK) leave(m, "Cancelled", now_ms);
        break;
    case NGM_SCREEN_READY:
        if (in == NGM_IN_BACK || in == NGM_IN_ACCEPT) show_servers(m, "", now_ms);
        break;
    case NGM_SCREEN_SESSION:
        if ((line = list_nav(m, in, SESSION_LINES)) == 0 || in == NGM_IN_BACK) ngm_menu_close(m);
        else if (line == 1) {
            m->screen = NGM_SCREEN_CHAT;
            set_status(m, "");
        } else if (line == 2) {
            leave(m, "Left the server", now_ms);
        }
        break;
    case NGM_SCREEN_CHAT:
        if (in == NGM_IN_BACK) m->screen = NGM_SCREEN_SESSION;
        break;
    case NGM_SCREEN_ACCOUNT:
    case NGM_SCREEN_LOGIN:
        if (m->acc_step) { /* typing: Back returns to the choice */
            if (in == NGM_IN_BACK) acc_clear(m);
            break;
        }
        if (m->login_wait || ngm_client_auth_state(m->client) == NGM_AUTH_PENDING) break;
        line = list_nav(m, in, ACCOUNT_LINES);
        if (line == 0 || line == 1) {
            m->acc_create = line == 1;
            m->acc_step = 1;
            set_status(m, "");
        } else if (in == NGM_IN_BACK || line == 2) {
            if (m->screen == NGM_SCREEN_ACCOUNT || m->login_server) {
                leave(m, "Left the server", now_ms);
            } else { /* LOGIN before the server list: continue without an account */
                m->skipped = 1;
                acc_clear(m);
                show_servers(m, NULL, now_ms);
            }
        }
        break;
    case NGM_SCREEN_CHARACTER:
        if (m->chr_step) {
            if (in == NGM_IN_BACK) m->chr_step = 0;
            break;
        }
        if (ngm_client_character_state(m->client) == NGM_AUTH_PENDING) break;
        line = list_nav(m, in, CHARACTER_LINES);
        if (line == 0) {
            m->chr_step = 1;
            set_status(m, "");
        } else if (line == 1 || in == NGM_IN_BACK) {
            leave(m, "Left the server", now_ms);
        }
        break;
    default:
        break;
    }
}

static void acc_text(ngm_menu *m, const char *text, uint64_t now_ms) {
    int rc;
    if (!text) { /* keyboard cancelled */
        acc_clear(m);
        return;
    }
    switch (m->acc_step) {
    case 1:
        if (!ngm_account_name_is_valid(text)) {
            set_status(m, "Account names: 3–24 letters, digits, _ or -");
            return; /* ask again */
        }
        snprintf(m->acc_name, sizeof(m->acc_name), "%s", text);
        m->acc_step = 2;
        set_status(m, "");
        return;
    case 2:
        if (m->acc_create && strlen(text) < 6) {
            set_status(m, "The password needs at least 6 characters");
            return;
        }
        snprintf(m->acc_pw, sizeof(m->acc_pw), "%s", text);
        if (m->acc_create) {
            m->acc_step = 3;
            set_status(m, "");
            return;
        }
        break;
    case 3:
        if (strcmp(text, m->acc_pw) != 0) {
            memset(m->acc_pw, 0, sizeof(m->acc_pw));
            m->acc_step = 2;
            set_status(m, "The passwords differ – again");
            return;
        }
        break;
    default:
        return;
    }
    if (m->screen == NGM_SCREEN_LOGIN) {
        rc = ngm_central_login(m->central, m->acc_name, m->acc_pw, m->acc_create, now_ms);
        m->login_wait = rc == NGM_OK;
    } else {
        rc = ngm_client_login(m->client, m->acc_name, m->acc_pw, m->acc_create, 1);
    }
    acc_clear(m);
    if (rc == NGM_OK) set_status(m, m->acc_create ? "Creating the account …" : "Logging in …");
    else set_status(m, m->screen == NGM_SCREEN_LOGIN ? ngm_central_message(m->central) : "Could not send – try again");
    if (m->screen == NGM_SCREEN_LOGIN && rc != NGM_OK && !*m->status) set_status(m, "Could not log in – try again");
}

static void chr_text(ngm_menu *m, const char *text) {
    if (!text) {
        m->chr_step = 0;
        return;
    }
    if (!ngm_character_part_is_valid(text)) {
        set_status(m, "2–16 letters (also space, - and ')");
        return; /* ask again */
    }
    if (m->chr_step == 1) {
        snprintf(m->chr_first, sizeof(m->chr_first), "%s", text);
        m->chr_step = 2;
        set_status(m, "");
        return;
    }
    m->chr_step = 0;
    set_status(m, ngm_client_send_character(m->client, m->chr_first, text) == NGM_OK ? "Asking the server …"
                                                                                      : "Could not send – try again");
}

void ngm_menu_text(ngm_menu *m, const char *text, uint64_t now_ms) {
    int idx;
    if (m && (m->screen == NGM_SCREEN_ACCOUNT || m->screen == NGM_SCREEN_LOGIN)) {
        acc_text(m, text, now_ms);
        return;
    }
    if (m && m->screen == NGM_SCREEN_CHARACTER) {
        chr_text(m, text);
        return;
    }
    if (m && m->screen == NGM_SCREEN_CHAT) {
        m->screen = NGM_SCREEN_SESSION;
        if (!text || !*text) return;
        set_status(m, ngm_client_send_chat(m->client, text) == NGM_OK ? "Sent" : "Could not send (1–255 characters)");
        return;
    }
    if (!m || m->screen != NGM_SCREEN_ADD) return;
    m->screen = NGM_SCREEN_SERVERS;
    if (!text || !*text) return;
    idx = ngm_serverlist_add(&m->servers, text);
    if (idx < 0) {
        set_status(m, idx == NGM_ERR_SPACE ? "Server list is full" : "Invalid address – example: 203.0.113.5:27450 or play.example.com");
        return;
    }
    m->servers.entries[idx].official = 0; /* saved by the player now */
    if (ngm_serverlist_save(&m->servers, m->path) != NGM_OK) set_status(m, "Server added (could not be saved)");
    else set_status(m, "Server added");
    m->selected = idx + 1;
    ngm_serverlist_refresh(&m->servers, now_ms);
}

/* Central login: hand new tickets and lists on, follow a login's answer. */
static void central_update(ngm_menu *m, uint64_t now_ms) {
    const uint8_t *ticket = NULL;
    uint8_t secret[32];
    size_t len;
    int i, n;
    if (!central_on(m)) return;
    ngm_central_update(m->central, now_ms);
    if (ngm_central_ticket_generation(m->central) != m->ticket_gen) {
        m->ticket_gen = ngm_central_ticket_generation(m->central);
        len = ngm_central_ticket(m->central, &ticket, secret);
        ngm_client_set_ticket(m->client, ticket, len, len ? secret : NULL); /* sends it if a server waits for it */
        memset(secret, 0, sizeof(secret));
    }
    if (ngm_central_list_generation(m->central) != m->list_gen) {
        ngm_listed_server list[NGM_CENTRAL_MAX_LIST];
        m->list_gen = ngm_central_list_generation(m->central);
        n = ngm_central_list_count(m->central);
        for (i = 0; i < n; i++) list[i] = *ngm_central_list(m->central, i);
        ngm_serverlist_set_official(&m->servers, list, n);
        if (m->selected >= servers_line_count(m)) m->selected = 0;
        if (m->screen == NGM_SCREEN_SERVERS) ngm_serverlist_refresh(&m->servers, now_ms);
    }
    if (m->login_wait && ngm_central_status(m->central) >= 0) {
        m->login_wait = 0;
        if (ngm_central_status(m->central) != NGM_AUTH_STATUS_OK) {
            set_status(m, ngm_central_message(m->central));
        } else if (ngm_client_state(m->client) == NGM_CONN_CONNECTED) {
            set_status(m, "Logging in to the server …"); /* the ticket went out above */
        } else if (m->screen == NGM_SCREEN_LOGIN) {
            char msg[320];
            snprintf(msg, sizeof(msg), "Logged in as %s", ngm_central_account(m->central));
            show_servers(m, msg, now_ms);
        }
    } else if (m->login_wait && ngm_central_state_get(m->central) == NGM_CENTRAL_FAILED) {
        m->login_wait = 0;
        set_status(m, ngm_central_message(m->central));
    }
}

/* Launcher: everything is prepared – leave the server, hand the join over. */
static void finish_prepare(ngm_menu *m) {
    const uint8_t *ticket = NULL;
    size_t len = ngm_central_ticket(m->central, &ticket, m->join.holder_secret);
    m->join.ticket_len = (uint16_t)len;
    if (len) memcpy(m->join.ticket, ticket, len);
    snprintf(m->join.account, sizeof(m->join.account), "%s", len ? ngm_central_account(m->central) : "");
    m->join.central_account_id = len ? ngm_central_account_id(m->central) : 0;
    if (ngm_client_character_state(m->client) == NGM_AUTH_OK)
        snprintf(m->join.character, sizeof(m->join.character), "%s", ngm_client_character_message(m->client));
    ngm_client_disconnect(m->client);
    m->screen = NGM_SCREEN_READY;
    m->selected = 0;
    set_status(m, "Ready – starting the game");
}

void ngm_menu_update(ngm_menu *m, uint64_t now_ms) {
    if (!m) return;
    ngm_client_update(m->client, now_ms);
    central_update(m, now_ms);
    if (m->screen == NGM_SCREEN_SERVERS) ngm_serverlist_update(&m->servers, now_ms);
    if (ngm_client_state(m->client) == NGM_CONN_CONNECTED) {
        ngm_auth_state a = ngm_client_auth_state(m->client);
        ngm_menu_screen want = ngm_client_auth_central(m->client) ? NGM_SCREEN_LOGIN : NGM_SCREEN_ACCOUNT;
        if (a == NGM_AUTH_NEEDED && m->screen != want && !m->login_wait) {
            /* the server asks for an account: the menu opens itself */
            const char *why = ngm_client_auth_message(m->client);
            m->screen = want;
            m->login_server = 1;
            m->selected = 0;
            acc_clear(m);
            set_status(m, *why ? why : want == NGM_SCREEN_LOGIN ? "This server needs your NextGenM account – log in"
                                                                  : "This server needs an account – log in or create one");
        } else if (m->screen == want && a == NGM_AUTH_NEEDED && m->acc_step == 0 && !m->login_wait &&
                   ngm_client_auth_status(m->client) > 0) {
            set_status(m, ngm_client_auth_message(m->client)); /* wrong password etc. */
        } else if ((m->screen == NGM_SCREEN_ACCOUNT || m->screen == NGM_SCREEN_LOGIN) && a == NGM_AUTH_OK) {
            acc_clear(m);
            m->login_server = 0;
            m->screen = m->launcher ? NGM_SCREEN_CONNECTING : NGM_SCREEN_CLOSED; /* logged in: on */
            set_status(m, "");
        }
        if (ngm_client_character_state(m->client) == NGM_AUTH_NEEDED && m->screen != NGM_SCREEN_CHARACTER) {
            m->screen = NGM_SCREEN_CHARACTER;
            m->selected = 0;
            m->chr_step = 0;
            set_status(m, ngm_client_character_message(m->client));
        } else if (m->screen == NGM_SCREEN_CHARACTER) {
            ngm_auth_state cs = ngm_client_character_state(m->client);
            if (cs == NGM_AUTH_OK) {
                m->screen = m->launcher ? NGM_SCREEN_CONNECTING : NGM_SCREEN_CLOSED;
                set_status(m, "");
            } else if (cs == NGM_AUTH_NEEDED && m->chr_step == 0 && strcmp(m->status, "Asking the server …") == 0) {
                set_status(m, ngm_client_character_message(m->client)); /* invalid or taken */
            }
        }
    }
    if (m->screen == NGM_SCREEN_CONNECTING) {
        ngm_conn_state st = ngm_client_state(m->client);
        ngm_auth_state a = ngm_client_auth_state(m->client);
        ngm_auth_state cs = ngm_client_character_state(m->client);
        int settled = st == NGM_CONN_CONNECTED && a != NGM_AUTH_NEEDED && a != NGM_AUTH_PENDING && cs != NGM_AUTH_NEEDED &&
                      cs != NGM_AUTH_PENDING;
        if (settled && m->launcher) {
            ngm_download_info d;
            ngm_client_downloads(m->client, &d);
            if (d.ready) finish_prepare(m);
        } else if (settled) {
            m->screen = NGM_SCREEN_CLOSED; /* back into the world */
            set_status(m, "");
        } else if (st == NGM_CONN_DISCONNECTED) {
            m->screen = NGM_SCREEN_SERVERS;
            if (ngm_client_key_changed(m->client)) {
                char msg[320];
                m->key_warning = m->selected;
                snprintf(msg, sizeof(msg), "%.200s Press again only if the owner confirmed a new key.",
                         ngm_client_last_error(m->client));
                set_status(m, msg);
            } else {
                set_status(m, ngm_client_last_error(m->client));
            }
        }
    }
    if ((m->screen == NGM_SCREEN_SESSION || m->screen == NGM_SCREEN_CHAT || m->screen == NGM_SCREEN_ACCOUNT ||
         m->screen == NGM_SCREEN_CHARACTER || (m->screen == NGM_SCREEN_LOGIN && m->login_server)) &&
        ngm_client_state(m->client) != NGM_CONN_CONNECTED) {
        acc_clear(m);
        m->chr_step = 0;
        m->screen = NGM_SCREEN_SERVERS;
        m->selected = 0;
        set_status(m, ngm_client_last_error(m->client));
    }
}

static void server_line(const ngm_server_entry *e, char *out, size_t cap) {
    switch (e->status) {
    case NGM_SRV_ONLINE:
        snprintf(out, cap, "%s   [%s]   %u/%u players   %d ms", e->name, ngm_server_kind(e), (unsigned)e->players,
                 (unsigned)e->max_players, e->ping_ms);
        break;
    case NGM_SRV_QUERYING: snprintf(out, cap, "%s   …", e->official ? e->name : e->host); break;
    case NGM_SRV_OFFLINE: snprintf(out, cap, "%s   offline", e->official ? e->name : e->host); break;
    case NGM_SRV_BAD_ADDRESS: snprintf(out, cap, "%s:%u   address not found", e->host, (unsigned)e->port); break;
    default: snprintf(out, cap, "%s:%u", e->host, (unsigned)e->port); break;
    }
}

static void download_detail(ngm_menu *m, ngm_menu_view *v) {
    ngm_download_info d;
    ngm_client_downloads(m->client, &d);
    if (d.files_total && !d.ready) {
        snprintf(m->detail, sizeof(m->detail), "Downloading server files: %d/%d (%.1f/%.1f MB)", d.files_done + d.files_failed,
                 d.files_total, (double)d.bytes_done / 1048576.0, (double)d.bytes_total / 1048576.0);
        v->detail = m->detail;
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
        snprintf(m->title, sizeof(m->title), "Online Mode – Servers");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "+ Add server");
        for (i = 0; i < m->servers.count; i++) server_line(&m->servers.entries[i], m->lines[m->line_count++], NGM_MENU_LINE_LEN);
        if (central_on(m)) {
            if (ngm_central_logged_in(m->central))
                snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Log out (%s)", ngm_central_account(m->central));
            else
                snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Log in / create a NextGenM account");
        }
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Back");
        if (m->selected >= 1 && m->selected <= m->servers.count) {
            const ngm_server_entry *e = &m->servers.entries[m->selected - 1];
            const char *list = e->official ? "Official list – " : "";
            if (e->status == NGM_SRV_ONLINE) {
                if (e->resource_files)
                    snprintf(m->detail, sizeof(m->detail), "%s%s server – %s – %u files to download (%.1f MB)", list,
                             ngm_server_kind(e), e->description, (unsigned)e->resource_files, (double)e->download_size / 1048576.0);
                else
                    snprintf(m->detail, sizeof(m->detail), "%s%s server – %s", list, ngm_server_kind(e), e->description);
                v->detail = m->detail;
                if (e->logo_state == NGM_LOGO_READY) {
                    v->logo = e->logo;
                    v->logo_len = e->logo_len;
                }
            } else if (e->official) {
                snprintf(m->detail, sizeof(m->detail), "Official list – %s:%u", e->host, (unsigned)e->port);
                v->detail = m->detail;
            }
        }
        if (m->screen == NGM_SCREEN_ADD) {
            v->wants_text = 1;
            v->text_prompt = "Server address (IP or domain, optional :port)";
        }
        break;
    case NGM_SCREEN_CONNECTING:
        snprintf(m->title, sizeof(m->title), "%s",
                 m->launcher && ngm_client_state(m->client) == NGM_CONN_CONNECTED ? "Preparing assets and scripts" : "Online Mode");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Cancel");
        download_detail(m, v);
        break;
    case NGM_SCREEN_READY:
        snprintf(m->title, sizeof(m->title), "Ready – %s", m->join.server_name);
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Back to the servers");
        break;
    case NGM_SCREEN_ACCOUNT:
    case NGM_SCREEN_LOGIN: {
        static const char *prompts[4] = {"", "Account name (3–24 letters, digits, _ -)", "Password", "Repeat the password"};
        int connected = m->screen == NGM_SCREEN_ACCOUNT || m->login_server;
        if (m->screen == NGM_SCREEN_LOGIN)
            snprintf(m->title, sizeof(m->title), "NextGenM account");
        else
            snprintf(m->title, sizeof(m->title), "Account – %s", ngm_client_server_name(m->client));
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Log in");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Create account");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "%s", connected ? "Leave server" : "Continue without account");
        snprintf(m->detail, sizeof(m->detail), "%s",
                 m->screen == NGM_SCREEN_LOGIN
                     ? "One account for every NextGenM server; you can also create it on the website. The password never leaves your console."
                     : "Your account belongs to this server: it keeps your progress. The password never leaves your console.");
        v->detail = m->detail;
        if (m->acc_step >= 1 && m->acc_step <= 3) {
            v->wants_text = 1;
            v->text_prompt = prompts[m->acc_step];
            v->text_secret = m->acc_step >= 2;
        }
        break;
    }
    case NGM_SCREEN_CHARACTER:
        snprintf(m->title, sizeof(m->title), "Your character – %s", ngm_client_server_name(m->client));
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Choose a name");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Leave server");
        snprintf(m->detail, sizeof(m->detail), "%s",
                 "On this server you play a character with a first and last name of your choice. Others see this name.");
        v->detail = m->detail;
        if (m->chr_step) {
            v->wants_text = 1;
            v->text_prompt = m->chr_step == 1 ? "First name (2–16 letters)" : "Last name (2–16 letters)";
        }
        break;
    case NGM_SCREEN_SESSION:
    case NGM_SCREEN_CHAT:
        snprintf(m->title, sizeof(m->title), "%s – players: %d – %d ms", ngm_client_server_name(m->client),
                 ngm_client_remote_count(m->client), ngm_client_ping_ms(m->client));
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Resume");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Chat");
        snprintf(m->lines[m->line_count++], NGM_MENU_LINE_LEN, "Leave server");
        download_detail(m, v);
        if (!v->detail && *ngm_client_server_description(m->client)) v->detail = ngm_client_server_description(m->client);
        if (m->screen == NGM_SCREEN_CHAT) {
            v->wants_text = 1;
            v->text_prompt = "Chat message or /command";
        }
        break;
    }
    v->visible = 1;
    v->count = m->line_count;
    for (i = 0; i < m->line_count; i++) v->lines[i] = m->lines[i];
    v->selected = m->selected < m->line_count ? m->selected : 0;
}

ngm_menu_screen ngm_menu_screen_get(const ngm_menu *m) { return m ? m->screen : NGM_SCREEN_CLOSED; }
ngm_server_list *ngm_menu_servers(ngm_menu *m) { return m ? &m->servers : NULL; }
ngm_central *ngm_menu_central(ngm_menu *m) { return m ? m->central : NULL; }
void ngm_menu_set_launcher(ngm_menu *m, int on) {
    if (m) m->launcher = on != 0;
}

int ngm_menu_join_request(const ngm_menu *m, ngm_join_request *out) {
    if (!m || !out || m->screen != NGM_SCREEN_READY) return NGM_ERR_STATE;
    *out = m->join;
    return NGM_OK;
}
