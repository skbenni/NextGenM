/* "Online Mode" menu logic, independent of how a platform draws it.
 *
 * Used in game (the menu opens from the game's menus and joins there) or in
 * a launcher app (ngm_menu_set_launcher): log in, pick a server, prepare it
 * (account, character name, downloads) and hand the join to the game
 * process (ngm_menu_join_request). See docs/ARCHITECTURE.md, "Menu".
 *
 * The platform port:
 *   1. adds an "Online Mode" entry to the game's main menu and calls
 *      ngm_menu_open() when it is chosen,
 *   2. forwards button presses with ngm_menu_input(),
 *   3. draws ngm_menu_view() every frame while view.visible is set,
 *   4. opens the system keyboard when view.wants_text is set and passes the
 *      result to ngm_menu_text() (NULL = cancelled),
 *   5. calls ngm_menu_update() regularly from the network thread. */
#ifndef NGM_MENU_H
#define NGM_MENU_H

#include "ngm_central.h"
#include "ngm_client.h"
#include "ngm_serverlist.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NGM_MENU_MAX_LINES (NGM_MAX_SERVERS + 4)
#define NGM_MENU_LINE_LEN 128

typedef enum ngm_menu_input_t {
    NGM_IN_UP,
    NGM_IN_DOWN,
    NGM_IN_ACCEPT,    /* Cross / A / Enter */
    NGM_IN_BACK,      /* Circle / B / Esc */
    NGM_IN_SECONDARY, /* Square / X / Del: remove selected server */
    NGM_IN_REFRESH    /* Triangle / Y / F5 */
} ngm_menu_input_t;

typedef enum ngm_menu_screen {
    NGM_SCREEN_CLOSED,
    NGM_SCREEN_SERVERS,
    NGM_SCREEN_ADD,        /* waiting for keyboard input */
    NGM_SCREEN_CONNECTING,
    NGM_SCREEN_SESSION,    /* connected; menu opened again from the pause menu */
    NGM_SCREEN_CHAT,       /* connected, waiting for keyboard input (chat line or /command) */
    NGM_SCREEN_ACCOUNT,    /* the server needs an account: log in / create one (opens by itself) */
    /* protocol 6 */
    NGM_SCREEN_LOGIN,      /* NextGenM account (central): log in / create / continue without */
    NGM_SCREEN_CHARACTER,  /* a modded server asks for a first and last name (opens by itself) */
    NGM_SCREEN_READY       /* launcher: the server is prepared, ngm_menu_join_request is set */
} ngm_menu_screen;

/* What the game process needs to join the server the player picked in the
   launcher. The ticket (with its secret) logs in on that server (and any other); it
   is valid for 24 h after it was issued, so hand it over right away. Treat holder_secret like a password: pass it only to a local
   process. */
typedef struct ngm_join_request {
    char host[NGM_MAX_HOST_LEN + 1];
    uint16_t port;
    char server_name[65];
    uint8_t flags;                /* NGM_SERVER_FLAG_MODDED */
    char account[NGM_MAX_STR + 1];  /* central account, "" = none */
    uint32_t central_account_id;
    char character[NGM_MAX_STR + 1]; /* name chosen on a modded server, "" = none/known before */
    uint16_t ticket_len;          /* 0 = no central login */
    uint8_t ticket[NGM_MAX_TICKET_LEN];
    uint8_t holder_secret[32];
} ngm_join_request;

typedef struct ngm_menu_view {
    int visible;
    const char *title;
    int count;
    const char *lines[NGM_MENU_MAX_LINES];
    int selected;
    const char *status;      /* hint/error line, may be "" */
    int wants_text;          /* platform should open the keyboard */
    const char *text_prompt;
    int text_secret;         /* the keyboard should hide what is typed (password) */
    /* SERVERS screen: the selected server's details ("" / NULL if none) */
    const char *detail;             /* kind, description, downloads */
    const uint8_t *logo;            /* PNG or JPEG bytes, NULL while not loaded */
    uint32_t logo_len;
} ngm_menu_view;

typedef struct ngm_menu ngm_menu;

/* servers_path: where the server list is stored (e.g. "/data/nextgenm/servers.txt"). */
ngm_menu *ngm_menu_create(ngm_client *client, const char *servers_path);
void ngm_menu_destroy(ngm_menu *m);

void ngm_menu_open(ngm_menu *m, uint64_t now_ms);
void ngm_menu_close(ngm_menu *m);
void ngm_menu_input(ngm_menu *m, ngm_menu_input_t in, uint64_t now_ms);
void ngm_menu_text(ngm_menu *m, const char *text, uint64_t now_ms);
void ngm_menu_update(ngm_menu *m, uint64_t now_ms);
void ngm_menu_view_get(ngm_menu *m, ngm_menu_view *out);
ngm_menu_screen ngm_menu_screen_get(const ngm_menu *m);
ngm_server_list *ngm_menu_servers(ngm_menu *m);
/* The central account client the menu uses (NULL if it could not be created). */
ngm_central *ngm_menu_central(ngm_menu *m);
/* Launcher mode (default 0 = in game): picking a server prepares it (login,
   character name, downloads into cache_dir), then leaves it again and shows
   NGM_SCREEN_READY instead of entering the world. */
void ngm_menu_set_launcher(ngm_menu *m, int on);
/* On NGM_SCREEN_READY: what to hand to the game process. NGM_OK or
   NGM_ERR_STATE. */
int ngm_menu_join_request(const ngm_menu *m, ngm_join_request *out);

#ifdef __cplusplus
}
#endif
#endif
