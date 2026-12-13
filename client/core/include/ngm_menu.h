/* "Online Modus" menu logic, independent of how a platform draws it.
 *
 * The platform port:
 *   1. adds an "Online Modus" entry to the game's main menu and calls
 *      ngm_menu_open() when it is chosen,
 *   2. forwards button presses with ngm_menu_input(),
 *   3. draws ngm_menu_view() every frame while view.visible is set,
 *   4. opens the system keyboard when view.wants_text is set and passes the
 *      result to ngm_menu_text() (NULL = cancelled),
 *   5. calls ngm_menu_update() regularly from the payload update context.
 *      PS5 note: the current port runs this in main.c's payload loop; it is
 *      not yet separated from game callbacks by a thread-safe queue. */
#ifndef NGM_MENU_H
#define NGM_MENU_H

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
    NGM_SCREEN_SESSION     /* connected; menu opened again from the pause menu */
} ngm_menu_screen;

typedef struct ngm_menu_view {
    int visible;
    const char *title;
    int count;
    const char *lines[NGM_MENU_MAX_LINES];
    int selected;
    const char *status;      /* hint/error line, may be "" */
    int wants_text;          /* platform should open the keyboard */
    const char *text_prompt;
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

#ifdef __cplusplus
}
#endif
#endif
