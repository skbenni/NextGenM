/* Line protocol between the NextGenM launcher app and the payload, over TCP
 * on 127.0.0.1:NGM_IPC_PORT. The payload holds the menu (ngm_menu: login,
 * server list); the app only draws it and sends the buttons. One command per
 * line:
 *
 *   status        -> "status <conn> <game> <files_done> <files_total>
 *                     <bytes_done> <bytes_total> <ready> <text>"
 *   view          -> the menu: "title <t>", "selected <n>", "status <s>",
 *                    "detail <d>", "prompt <secret 0|1> <text>" (only when it
 *                    wants text), one "line <text>" per entry, then "end"
 *   open          -> "ok": open the menu (server list)
 *   key <n>       -> "ok": a button, n = ngm_menu_input_t
 *   text <utf8>   -> "ok": what the player typed
 *   cancel        -> "ok": the keyboard was closed without text
 *   join <host> <port> -> "ok" | "err <text>": connect to that server
 *   leave         -> "ok": disconnect
 *
 * After a join from the launcher, the payload starts GTA VI once the server's
 * files are there. conn: 0 disconnected, 1 connecting, 2 connected; game: 1
 * while GTA VI runs; ready: 1 once every file is there; text: the last error
 * or the server name. Text never contains a line break.
 */
#ifndef NGM_IPC_H
#define NGM_IPC_H

#include <stddef.h>
#include <stdint.h>

#include "ngm_client.h"
#include "ngm_menu.h"
#include "ngm_serverlist.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NGM_IPC_PORT 27461
#define NGM_IPC_LINE_MAX 512

typedef enum ngm_ipc_cmd {
    NGM_IPC_BAD = 0,
    NGM_IPC_STATUS,
    NGM_IPC_VIEW,
    NGM_IPC_OPEN,
    NGM_IPC_KEY,
    NGM_IPC_TEXT,
    NGM_IPC_CANCEL,
    NGM_IPC_JOIN,
    NGM_IPC_LEAVE
} ngm_ipc_cmd;

typedef struct ngm_ipc_args {
    char host[NGM_MAX_HOST_LEN + 1]; /* join */
    uint16_t port;                   /* join */
    int key;                         /* key: a valid ngm_menu_input_t */
    char text[NGM_IPC_LINE_MAX];     /* text */
} ngm_ipc_args;

/* Parses one line (with or without its trailing newline). */
ngm_ipc_cmd ngm_ipc_parse(const char *line, ngm_ipc_args *args);
/* The answer to "status", newline included. Returns its length. */
size_t ngm_ipc_status(const ngm_client *c, int game_running, char *out, size_t cap);
/* The answer to "view", "end\n" included. Returns its length; lines that do
   not fit are left out, "end" always fits when cap >= 16. */
size_t ngm_ipc_view(const ngm_menu_view *v, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
