/* NextGenM network protocol v6 – C implementation. Spec: docs/PROTOCOL.md
 * Must stay byte-compatible with protocol/src/lib.rs (tested in CI). */
#ifndef NGM_PROTOCOL_H
#define NGM_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NGM_PROTOCOL_VERSION 6
#define NGM_DEFAULT_PORT 27450
#define NGM_HEADER_LEN 4
#define NGM_MAX_PACKET 1200
#define NGM_MAX_NAME_LEN 32
#define NGM_MAX_SNAPSHOT_ENTRIES 18
#define NGM_MAX_ROSTER_ENTRIES 16
#define NGM_MAX_STR 255
#define NGM_CHUNK_SIZE 1024
#define NGM_MAX_FETCH_COUNT 16
#define NGM_UNAUTH_FETCH_MIN_LEN 1100
#define NGM_LOGO_FILE_ID 0
#define NGM_MAX_MESSAGE_LEN 1180
#define NGM_MAX_EVENT_ARGS 900
#define NGM_SHA256_LEN 32
#define NGM_KEY_LEN 32        /* X25519 public key */
#define NGM_CONFIRM_LEN 16    /* key confirmation in WELCOME */
#define NGM_HELLO_MIN_LEN 1100 /* HELLO is zero-padded to this (anti-amplification) */
#define NGM_SEALED_HEADER_LEN 16 /* header + token u32 + counter u64 */
#define NGM_SEALED_OVERHEAD (NGM_SEALED_HEADER_LEN + 16)
#define NGM_MAX_DATAGRAM (NGM_MAX_PACKET + NGM_SEALED_OVERHEAD)
#define NGM_SERVER_FLAG_MODDED 0x01
#define NGM_FILE_KIND_DATA 0
#define NGM_FILE_KIND_CLIENT_SCRIPT 1 /* a shared/client script: clients run it, in manifest order */

enum ngm_platform {
    NGM_PLATFORM_UNKNOWN = 0,
    NGM_PLATFORM_PS5 = 1,
    NGM_PLATFORM_XBOX_SERIES = 2,
    NGM_PLATFORM_PC = 3
};

enum ngm_packet_type {
    NGM_PKT_HELLO = 0x01,
    NGM_PKT_WELCOME = 0x02,
    NGM_PKT_REJECT = 0x03,
    NGM_PKT_STATE = 0x10,
    NGM_PKT_SNAPSHOT = 0x11,
    NGM_PKT_ROSTER = 0x12,
    NGM_PKT_PING = 0x20,
    NGM_PKT_PONG = 0x21,
    NGM_PKT_BYE = 0x30,
    NGM_PKT_KICK = 0x31,
    NGM_PKT_QUERY = 0x40,
    NGM_PKT_INFO = 0x41,
    NGM_PKT_FETCH = 0x42,
    NGM_PKT_CHUNK = 0x43,
    NGM_PKT_REL = 0x50,
    NGM_PKT_ACK = 0x51,
    NGM_PKT_SEALED = 0x60, /* encrypted packet, see ngm_client.c and docs/PROTOCOL.md */
    NGM_PKT_ACCOUNT = 0x70,      /* to the central account server (inside SEALED) */
    NGM_PKT_ACCOUNT_REPLY = 0x71
};

/* Reliable message kinds (inside NGM_PKT_REL). */
enum ngm_msg_kind {
    NGM_MSG_PLAYER_LEFT = 0x01,
    NGM_MSG_CHAT = 0x02,
    NGM_MSG_EVENT = 0x03,
    NGM_MSG_SERVER_INFO = 0x04,
    NGM_MSG_FILE_ENTRY = 0x05,
    NGM_MSG_FILES_END = 0x06,
    NGM_MSG_FILES_READY = 0x07,
    NGM_MSG_NOTICE = 0x08,
    NGM_MSG_AUTH_CHALLENGE = 0x09,
    NGM_MSG_AUTH = 0x0A,
    NGM_MSG_AUTH_RESULT = 0x0B,
    NGM_MSG_AUTH_TICKET = 0x0C,   /* C->S: central ticket + proof */
    NGM_MSG_CHARACTER_ASK = 0x0D, /* S->C: choose a character name (modded servers) / accepted */
    NGM_MSG_CHARACTER = 0x0E      /* C->S: first and last name */
};

/* AUTH_CHALLENGE flags */
#define NGM_AUTH_FLAG_LOCAL 0x01   /* log in with an account of this server (AUTH) */
#define NGM_AUTH_FLAG_CENTRAL 0x02 /* log in with the central ticket (AUTH_TICKET) */
#define NGM_MAX_TICKET_LEN 256
/* CHARACTER_ASK status */
enum ngm_character_status {
    NGM_CHARACTER_OK = 0,
    NGM_CHARACTER_CHOOSE = 1,
    NGM_CHARACTER_INVALID = 2,
    NGM_CHARACTER_TAKEN = 3
};
/* Central account server (ACCOUNT ops). */
#define NGM_ACCOUNT_LOGIN 0
#define NGM_ACCOUNT_REGISTER 1
#define NGM_ACCOUNT_LIST 2
#define NGM_MAX_LIST_ENTRIES 3
#define NGM_CENTRAL_PORT 27460
#define NGM_CENTRAL_SALT "NextGenM central" /* 16 bytes, see NGM_AUTH_SALT_LEN */

/* Accounts (see docs/PROTOCOL.md). */
#define NGM_AUTH_ITERATIONS 20000
#define NGM_AUTH_SALT_LEN 16
#define NGM_AUTH_LOGIN 0
#define NGM_AUTH_REGISTER 1
enum ngm_auth_status {
    NGM_AUTH_STATUS_OK = 0,
    NGM_AUTH_STATUS_WRONG_PASSWORD = 1,
    NGM_AUTH_STATUS_UNKNOWN_ACCOUNT = 2,
    NGM_AUTH_STATUS_NAME_TAKEN = 3,
    NGM_AUTH_STATUS_INVALID_NAME = 4,
    NGM_AUTH_STATUS_TOO_MANY_TRIES = 5,
    NGM_AUTH_STATUS_BANNED = 6,
    NGM_AUTH_STATUS_NOT_WHITELISTED = 7,
    NGM_AUTH_STATUS_TICKET_INVALID = 8 /* central ticket invalid or expired: log in again */
};

enum ngm_reject_reason {
    NGM_REJECT_SERVER_FULL = 1,
    NGM_REJECT_PROTOCOL_MISMATCH = 2,
    NGM_REJECT_GAME_VERSION_MISMATCH = 3,
    NGM_REJECT_PLATFORM_NOT_ALLOWED = 4,
    NGM_REJECT_INVALID_NAME = 5,
    NGM_REJECT_BANNED = 6,         /* the message says why and for how long */
    NGM_REJECT_NOT_WHITELISTED = 7
};

enum ngm_leave_reason {
    NGM_LEAVE_QUIT = 0,
    NGM_LEAVE_TIMEOUT = 1,
    NGM_LEAVE_KICKED = 2,
    NGM_LEAVE_SERVER_SHUTDOWN = 3
};

/* Error codes (negative) used across the client. */
enum ngm_err {
    NGM_OK = 0,
    NGM_ERR_SHORT = -1,
    NGM_ERR_MAGIC = -2,
    NGM_ERR_VERSION = -3,
    NGM_ERR_TYPE = -4,
    NGM_ERR_STRING = -5,
    NGM_ERR_COUNT = -6,
    NGM_ERR_TRAILING = -7,
    NGM_ERR_SPACE = -8,
    NGM_ERR_ARG = -9,
    NGM_ERR_NET = -10,
    NGM_ERR_RESOLVE = -11,
    NGM_ERR_STATE = -12,
    NGM_ERR_UNIMPLEMENTED = -13,
    NGM_ERR_FULL = -14,
    NGM_ERR_IO = -15
};

#define NGM_FLAG_IN_VEHICLE 0x01
#define NGM_FLAG_SPRINTING 0x02
#define NGM_FLAG_JUMPING 0x04
#define NGM_FLAG_AIMING 0x08
#define NGM_FLAG_SHOOTING 0x10
#define NGM_FLAG_CROUCHING 0x20
#define NGM_FLAG_RELOADING 0x40
#define NGM_FLAG_DEAD 0x80

/* ngm_player_state.vehicle_flags */
#define NGM_VEH_ENGINE_ON 0x01
#define NGM_VEH_LIGHTS 0x02
#define NGM_VEH_HIGH_BEAM 0x04
#define NGM_VEH_SIREN 0x08
#define NGM_VEH_HORN 0x10
#define NGM_VEH_DOOR_OPEN 0x20
#define NGM_VEH_DESTROYED 0x40

#define NGM_UNKNOWN_U8 255 /* health/armour/damage the client does not know */

typedef struct ngm_player_state {
    float pos[3];
    float heading;
    float vel[3];
    uint8_t flags;
    /* Vehicle (only meaningful with NGM_FLAG_IN_VEHICLE). */
    uint64_t vehicle_model;  /* model key, 0 = on foot */
    uint16_t vehicle_owner;  /* player id whose vehicle this is; 0 = the sender's own
                                vehicle (then pos/heading/vel/pitch/roll describe it) */
    int8_t seat;             /* -1 = driver, 0.. = passenger seats */
    float pitch, roll;       /* vehicle rotation in radians */
    /* Protocol 5 */
    uint32_t weapon;         /* weapon in hand (model key), 0 = unarmed */
    uint8_t health, armour;  /* 0..100 or NGM_UNKNOWN_U8 */
    float aim_pitch;         /* camera/weapon up-down while aiming, radians */
    uint8_t vehicle_flags;   /* NGM_VEH_* */
    uint8_t vehicle_body, vehicle_engine; /* 0..100 or NGM_UNKNOWN_U8 */
} ngm_player_state;

/* Sets every protocol-5 value to "unknown" (call before filling a state). */
void ngm_state_init(ngm_player_state *s);

#define NGM_PLAYER_STATE_WIRE_LEN 61
#define NGM_SEAT_DRIVER (-1)

typedef struct ngm_snapshot_entry {
    uint16_t player_id;
    ngm_player_state state;
} ngm_snapshot_entry;

typedef struct ngm_roster_entry {
    uint16_t player_id;
    uint8_t platform;
    uint64_t model; /* character model chosen by a server script, 0 = default */
    char name[NGM_MAX_NAME_LEN + 1];
} ngm_roster_entry;

/* A decoded reliable message. */
typedef struct ngm_message {
    uint8_t kind;
    union {
        struct { uint16_t player_id; uint8_t reason; } player_left;
        struct { uint16_t from; char author[NGM_MAX_STR + 1]; char text[NGM_MAX_STR + 1]; } chat;
        struct { char name[NGM_MAX_STR + 1]; uint16_t args_len; uint8_t args[NGM_MAX_EVENT_ARGS]; } event;
        struct { char description[NGM_MAX_STR + 1]; uint32_t logo_size; uint8_t logo_sha256[NGM_SHA256_LEN]; } server_info;
        struct { uint32_t file_id, size; uint8_t sha256[NGM_SHA256_LEN]; uint8_t kind; char resource[NGM_MAX_STR + 1]; char path[NGM_MAX_STR + 1]; } file_entry;
        struct { uint16_t count; uint32_t total_size; } files_end;
        struct { uint16_t ok, failed; } files_ready;
        struct { char text[NGM_MAX_STR + 1]; } notice;
        struct { uint8_t flags; uint8_t salt[NGM_AUTH_SALT_LEN]; uint8_t nonce[32]; } auth_challenge;
        struct { uint8_t status; uint32_t account_id; char account[NGM_MAX_STR + 1]; char message[NGM_MAX_STR + 1]; } auth_result;
        struct { uint8_t status; char text[NGM_MAX_STR + 1]; } character_ask;
    } u;
} ngm_message;

/* An entry of the official server list (ACCOUNT_REPLY, op LIST). */
typedef struct ngm_listed_server {
    char name[65];
    char host[NGM_MAX_STR + 1];
    uint16_t port;
    uint8_t flags; /* NGM_SERVER_FLAG_* */
} ngm_listed_server;

/* Decoded server-to-client packet. */
typedef struct ngm_packet {
    uint8_t type;
    union {
        struct {
            uint32_t client_nonce; uint16_t player_id; uint32_t session_token; uint16_t tick_rate; uint16_t max_players; char server_name[NGM_MAX_STR + 1];
            uint8_t key_share[NGM_KEY_LEN], server_key[NGM_KEY_LEN], confirm[NGM_CONFIRM_LEN];
        } welcome;
        struct { uint32_t client_nonce; uint8_t reason; char message[NGM_MAX_STR + 1]; } reject;
        struct { uint32_t server_tick; uint8_t count; ngm_snapshot_entry entries[NGM_MAX_SNAPSHOT_ENTRIES]; } snapshot;
        struct { uint8_t count; ngm_roster_entry entries[NGM_MAX_ROSTER_ENTRIES]; } roster;
        struct { uint32_t ping_id; } pong;
        struct { uint8_t reason; char message[NGM_MAX_STR + 1]; } kick;
        struct {
            uint32_t nonce; uint16_t players; uint16_t max_players; uint32_t game_version; uint8_t platform_mask;
            char name[NGM_MAX_STR + 1]; char description[NGM_MAX_STR + 1];
            uint32_t logo_size; uint8_t logo_sha256[NGM_SHA256_LEN];
            uint16_t resource_files; uint32_t download_size; uint8_t flags;
            uint8_t server_key[NGM_KEY_LEN];
        } info;
        struct { uint32_t file_id, offset, total; uint16_t len; uint8_t data[NGM_CHUNK_SIZE]; } chunk;
        /* REL: the message stays encoded (msg/msg_len), decode it with
           ngm_decode_message once it is due (in order). */
        struct { uint32_t session_token; uint16_t seq; uint16_t msg_len; uint8_t msg[NGM_MAX_MESSAGE_LEN]; } rel;
        struct { uint32_t session_token; uint16_t next; uint32_t mask; } ack;
        struct {
            uint32_t request_id; uint8_t op, status;
            /* LOGIN / REGISTER */
            uint32_t account_id; char account[NGM_MAX_STR + 1]; char message[NGM_MAX_STR + 1];
            uint16_t ticket_len; uint8_t ticket[NGM_MAX_TICKET_LEN];
            /* LIST */
            uint16_t total; uint8_t count; ngm_listed_server entries[NGM_MAX_LIST_ENTRIES];
        } account_reply;
    } u;
} ngm_packet;

/* Encoders for client-to-server packets. Return length written, or < 0. */
/* HELLO: key_share is the client's one-time X25519 public key; the packet
   is padded to NGM_HELLO_MIN_LEN. */
int ngm_encode_hello(uint8_t *buf, size_t cap, uint8_t platform, uint32_t game_version, uint32_t client_nonce, const char *name,
                     const uint8_t key_share[NGM_KEY_LEN]);
int ngm_encode_state(uint8_t *buf, size_t cap, uint32_t session_token, uint32_t seq, const ngm_player_state *state);
int ngm_encode_ping(uint8_t *buf, size_t cap, uint32_t session_token, uint32_t ping_id);
int ngm_encode_bye(uint8_t *buf, size_t cap, uint32_t session_token);
int ngm_encode_query(uint8_t *buf, size_t cap, uint32_t nonce);
/* pad_to: zero-pad the packet to at least this many bytes (logo without a
   session: NGM_UNAUTH_FETCH_MIN_LEN). */
int ngm_encode_fetch(uint8_t *buf, size_t cap, uint32_t session_token, uint32_t file_id, uint32_t offset, uint8_t count, size_t pad_to);
/* msg: an encoded message (ngm_encode_msg_*). */
int ngm_encode_rel(uint8_t *buf, size_t cap, uint32_t session_token, uint16_t seq, const uint8_t *msg, size_t msg_len);
int ngm_encode_ack(uint8_t *buf, size_t cap, uint32_t session_token, uint16_t next, uint32_t mask);

/* Encoders for client-to-server messages. */
int ngm_encode_msg_chat(uint8_t *buf, size_t cap, const char *text);
int ngm_encode_msg_event(uint8_t *buf, size_t cap, const char *name, const uint8_t *args, size_t args_len);
int ngm_encode_msg_files_ready(uint8_t *buf, size_t cap, uint16_t ok, uint16_t failed);
int ngm_encode_msg_auth(uint8_t *buf, size_t cap, uint8_t mode, const char *account, const uint8_t proof[32]);
int ngm_encode_msg_auth_ticket(uint8_t *buf, size_t cap, const uint8_t *ticket, size_t ticket_len, const uint8_t proof[32]);
int ngm_encode_msg_character(uint8_t *buf, size_t cap, const char *first, const char *last);
/* To the central account server: op NGM_ACCOUNT_LOGIN/REGISTER (key = PBKDF2
   with NGM_CENTRAL_SALT, holder = X25519 public key the ticket is bound to). */
int ngm_encode_account_login(uint8_t *buf, size_t cap, uint32_t request_id, uint8_t op, const char *account,
                             const uint8_t key[32], const uint8_t holder[32]);
int ngm_encode_account_list(uint8_t *buf, size_t cap, uint32_t request_id, uint16_t start);

/* Decodes a server-to-client packet. On NGM_ERR_VERSION, *peer_version
 * (if non-NULL) receives the version from the header. */
int ngm_decode(const uint8_t *buf, size_t len, ngm_packet *out, uint8_t *peer_version);
/* Decodes one message (kind byte + body, as inside a REL packet). */
int ngm_decode_message(const uint8_t *buf, size_t len, ngm_message *out);

/* 1..32 bytes, no control chars, not only spaces. */
int ngm_name_is_valid(const char *name);
/* 1..255 bytes, no control chars, not only spaces. */
int ngm_chat_is_valid(const char *text);
/* Account names: 3–24 characters, letters, digits, _ and -. */
int ngm_account_name_is_valid(const char *name);
/* First or last name of a character: 2–16 characters, letters, single
   spaces, - and '; starts and ends with a letter. Non-ASCII (UTF-8) letters
   are allowed; the server makes the final check. */
int ngm_character_part_is_valid(const char *part);
int ngm_state_is_valid(const ngm_player_state *s);
const char *ngm_platform_name(uint8_t platform);
const char *ngm_strerror(int err);

#ifdef __cplusplus
}
#endif
#endif
