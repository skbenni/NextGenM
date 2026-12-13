/* NextGenM network protocol v1 – C implementation. Spec: docs/PROTOCOL.md
 * Must stay byte-compatible with protocol/src/lib.rs (tested in CI). */
#ifndef NGM_PROTOCOL_H
#define NGM_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NGM_PROTOCOL_VERSION 1
#define NGM_DEFAULT_PORT 27450
#define NGM_HEADER_LEN 4
#define NGM_MAX_PACKET 1200
#define NGM_MAX_NAME_LEN 32
#define NGM_MAX_SNAPSHOT_ENTRIES 32
#define NGM_MAX_ROSTER_ENTRIES 16
#define NGM_MAX_STR 255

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
    NGM_PKT_PLAYER_LEFT = 0x13,
    NGM_PKT_PING = 0x20,
    NGM_PKT_PONG = 0x21,
    NGM_PKT_BYE = 0x30,
    NGM_PKT_KICK = 0x31,
    NGM_PKT_QUERY = 0x40,
    NGM_PKT_INFO = 0x41
};

enum ngm_reject_reason {
    NGM_REJECT_SERVER_FULL = 1,
    NGM_REJECT_PROTOCOL_MISMATCH = 2,
    NGM_REJECT_GAME_VERSION_MISMATCH = 3,
    NGM_REJECT_PLATFORM_NOT_ALLOWED = 4,
    NGM_REJECT_INVALID_NAME = 5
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
    NGM_ERR_UNIMPLEMENTED = -13
};

#define NGM_FLAG_IN_VEHICLE 0x01
#define NGM_FLAG_SPRINTING 0x02
#define NGM_FLAG_JUMPING 0x04

typedef struct ngm_player_state {
    float pos[3];
    float heading;
    float vel[3];
    uint8_t flags;
} ngm_player_state;

#define NGM_PLAYER_STATE_WIRE_LEN 29

typedef struct ngm_snapshot_entry {
    uint16_t player_id;
    ngm_player_state state;
} ngm_snapshot_entry;

typedef struct ngm_roster_entry {
    uint16_t player_id;
    uint8_t platform;
    char name[NGM_MAX_NAME_LEN + 1];
} ngm_roster_entry;

/* Decoded server-to-client packet. */
typedef struct ngm_packet {
    uint8_t type;
    union {
        struct { uint32_t client_nonce; uint16_t player_id; uint32_t session_token; uint16_t tick_rate; uint16_t max_players; char server_name[NGM_MAX_STR + 1]; } welcome;
        struct { uint32_t client_nonce; uint8_t reason; char message[NGM_MAX_STR + 1]; } reject;
        struct { uint32_t server_tick; uint8_t count; ngm_snapshot_entry entries[NGM_MAX_SNAPSHOT_ENTRIES]; } snapshot;
        struct { uint8_t count; ngm_roster_entry entries[NGM_MAX_ROSTER_ENTRIES]; } roster;
        struct { uint16_t player_id; uint8_t reason; } player_left;
        struct { uint32_t ping_id; } pong;
        struct { uint8_t reason; char message[NGM_MAX_STR + 1]; } kick;
        struct { uint32_t nonce; uint16_t players; uint16_t max_players; uint32_t game_version; uint8_t platform_mask; char name[NGM_MAX_STR + 1]; char description[NGM_MAX_STR + 1]; } info;
    } u;
} ngm_packet;

/* Encoders for client-to-server packets. Return length written, or < 0. */
int ngm_encode_hello(uint8_t *buf, size_t cap, uint8_t platform, uint32_t game_version, uint32_t client_nonce, const char *name);
int ngm_encode_state(uint8_t *buf, size_t cap, uint32_t session_token, uint32_t seq, const ngm_player_state *state);
int ngm_encode_ping(uint8_t *buf, size_t cap, uint32_t session_token, uint32_t ping_id);
int ngm_encode_bye(uint8_t *buf, size_t cap, uint32_t session_token);
int ngm_encode_query(uint8_t *buf, size_t cap, uint32_t nonce);

/* Decodes a server-to-client packet. On NGM_ERR_VERSION, *peer_version
 * (if non-NULL) receives the version from the header. */
int ngm_decode(const uint8_t *buf, size_t len, ngm_packet *out, uint8_t *peer_version);

/* 1..32 bytes, no control chars, not only spaces. */
int ngm_name_is_valid(const char *name);
int ngm_state_is_valid(const ngm_player_state *s);
const char *ngm_platform_name(uint8_t platform);
const char *ngm_strerror(int err);

#ifdef __cplusplus
}
#endif
#endif
