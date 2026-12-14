/* Memory locations in GTA VI (PS5), found with ngm-probe.
 * See docs/research/PPSA38500.md for how they were found and verified.
 * Read at runtime from the running game process; gta6_ped.c also writes
 * (hook, call mailbox, ped positions). */
#ifndef NGM_GTA6_OFFSETS_H
#define NGM_GTA6_OFFSETS_H

#include <stdint.h>

typedef struct gta6_offsets {
    const char *title_id;
    const char *version;       /* contentVersion of param.json */
    uint32_t game_version;     /* sent to the server, e.g. 1002001 */
    uint64_t sig_addr;         /* address of a known vtable pointer ... */
    uint64_t sig_value;        /* ... and its expected value (version check) */
    uint64_t player_pos;       /* float x, y, z: local player position */
    /* Ped creation (gta6_ped.c). Method and addresses from the GTA VI Web Menu
     * (0x6162, XeMo), each checked against our own dump; see docs/research. */
    struct {
        uint64_t player_ped;     /* pointer to the player's ped */
        uint64_t script_site;    /* PLAYER_PED_ID handler: hooked to run our calls on the script thread */
        uint64_t script_cave;    /* free code bytes for the hook (91) */
        uint64_t thunk;          /* free code bytes for the SysV call stub (55) */
        uint64_t adapter;        /* free code bytes for the creation adapter (244 of 320) */
        uint64_t mailbox;        /* free bss (256 bytes) */
        uint64_t queue_fn;       /* raw creation queue */
        uint64_t alloc_fn;       /* game allocator (size, align) */
        uint64_t free_fn;        /* game free (checked only) */
        uint64_t stream_request; /* model streaming: request, ready a/b, release, context */
        uint64_t stream_ready_a;
        uint64_t stream_ready_b;
        uint64_t stream_release;
        uint64_t stream_ctx;
        uint64_t archetype_map;  /* model hash -> model id */
    } ped;
    /* Script natives, called directly: handler(ctx). Each handler is checked at
     * run time against its native id (its error path writes that id), so a
     * wrong address is refused instead of called. Names and ids: GTA VI
     * NativeDB (ScriptHook VI, CC BY 4.0); addresses found in our dump. */
    struct {
        uint64_t ref_of;           /* entity -> 16-byte script reference (fn(ent, out, 2), from PLAYER_PED_ID) */
        uint64_t delete_entity;    /* removes an entity (fn(ent) -> bool; what DELETE_PED calls for the owner) */
        uint64_t go_straight;      /* TASK_GO_STRAIGHT_TO_COORD */
        uint64_t achieve_heading;  /* TASK_ACHIEVE_HEADING */
        uint64_t coords_no_offset; /* SET_ENTITY_COORDS_NO_OFFSET */
        uint64_t set_heading;      /* SET_ENTITY_HEADING */
        uint64_t does_exist;       /* DOES_ENTITY_EXIST */
        uint64_t delete_ped;       /* DELETE_PED handler: only to check delete_entity (call at +0x103) */
        uint64_t jump;             /* TASK_JUMP (optional, with the three below: jump and crouch sync) */
        uint64_t motion;           /* FORCE_PED_MOTION_STATE */
        uint64_t is_jumping;       /* IS_PED_JUMPING */
        uint64_t ped_pool;         /* pointer to the ped pool (entries, stride, count); entry +8 = ped */
    } nat;
    /* Vehicles. Creation request, pool and delete function as used by
     * OpenLeonidaLoader's menu (github.com/bizkut/OpenLeonidaLoader), each
     * checked against our dump and tested on the console; see docs/research. */
    struct {
        uint64_t pool;            /* pointer to the vehicle pool (entries, stride, count, flags) */
        uint64_t create;          /* creation request fn(request, result, &status): status 5 = done, 1 = later */
        uint64_t remove;          /* deferred vehicle delete fn(veh) -> bool (what DELETE_VEHICLE queues) */
        uint64_t ptr_of;          /* 16-byte script reference -> entity (fn(&ref), called by DELETE_VEHICLE +0x54) */
        uint64_t layout;          /* vehicle layout by entity id; called by DELETE_VEHICLE +0x11D and remove +0xF */
        uint64_t delete_vehicle;  /* DELETE_VEHICLE handler: only to check ptr_of and layout */
        uint64_t using;           /* GET_VEHICLE_PED_IS_USING */
        uint64_t seat_using;      /* GET_SEAT_PED_IS_USING */
        uint64_t into_vehicle;    /* SET_PED_INTO_VEHICLE */
        uint64_t set_rotation;    /* SET_ENTITY_ROTATION */
        uint64_t set_velocity;    /* SET_ENTITY_VELOCITY */
        uint64_t request_model;   /* REQUEST_MODEL */
        uint64_t model_unneeded;  /* SET_MODEL_AS_NO_LONGER_NEEDED */
        uint64_t engine_on;       /* SET_VEHICLE_ENGINE_ON (optional, with the two below: driving look) */
        uint64_t forward_speed;   /* SET_VEHICLE_FORWARD_SPEED */
        uint64_t steer_bias;      /* SET_VEHICLE_STEER_BIAS */
        uint8_t create_sig[16];   /* first bytes of `create` in this build */
    } veh;
} gta6_offsets;

/* Native ids, the same on every platform and version. */
#define GTA6_NAT_TASK_GO_STRAIGHT_TO_COORD 0xB0E190742894A84Bull
#define GTA6_NAT_TASK_ACHIEVE_HEADING 0x6780E0C26C46C5C8ull
#define GTA6_NAT_SET_ENTITY_COORDS_NO_OFFSET 0x53E25C7ADC65CCAEull
#define GTA6_NAT_SET_ENTITY_HEADING 0xBA3B9AE430D463F9ull
#define GTA6_NAT_DOES_ENTITY_EXIST 0xD1F0E9882BD42914ull
#define GTA6_NAT_DELETE_PED 0x066C9A3A33F10EBFull
#define GTA6_NAT_PLAYER_PED_ID 0x6471F11FF69D8A77ull
#define GTA6_NAT_TASK_JUMP 0xFB1F984EF51BF79Eull
#define GTA6_NAT_FORCE_PED_MOTION_STATE 0xB0A8F2350D769A2Full
#define GTA6_NAT_IS_PED_JUMPING 0xFF5F4068312543A6ull
/* Motion states: joaat of the name (crouch_idle is a constant in the handler). */
#define GTA6_MOTION_IDLE 0x9072A713u
#define GTA6_MOTION_RUN 0xFFF7E7A4u
#define GTA6_MOTION_CROUCH_IDLE 0x43FB099Eu
/* A ped's pool entry: collision object +0x850, its height float +0xA8
   (0.936 standing, 0.618 crouched, measured on Jason). */
#define GTA6_PED_COLLISION 0x850
#define GTA6_COLLISION_HEIGHT 0xA8
#define GTA6_NAT_DELETE_VEHICLE 0x73B58F071DF56F62ull
#define GTA6_NAT_GET_VEHICLE_PED_IS_USING 0xE5D157829F6B52FEull
#define GTA6_NAT_GET_SEAT_PED_IS_USING 0xDDD5FF1AB18934A8ull
#define GTA6_NAT_SET_PED_INTO_VEHICLE 0x61E3F9C208A4F29Dull
#define GTA6_NAT_SET_ENTITY_ROTATION 0x0121BBE16337CEB2ull
#define GTA6_NAT_SET_ENTITY_VELOCITY 0x91692E90E3664484ull
#define GTA6_NAT_REQUEST_MODEL 0x9DB903CF05D701C5ull
#define GTA6_NAT_SET_MODEL_AS_NO_LONGER_NEEDED 0xD742B065B5269106ull
#define GTA6_NAT_SET_VEHICLE_ENGINE_ON 0x3465D18749B305EBull
#define GTA6_NAT_SET_VEHICLE_FORWARD_SPEED 0x60ED09180606D50Bull
#define GTA6_NAT_SET_VEHICLE_STEER_BIAS 0x1611B03C7B2551EEull

/* The executable is loaded at a fixed base (0x400000), so static data
 * addresses are stable for a given game version. */
static const gta6_offsets GTA6_OFFSETS[] = {
    {"PPSA38500", "01.002.001", 1002001, 0x0E0D9000ull, 0x0A6889D0ull, 0x0E0D9050ull,
     {0x0E0DBCB0ull, 0x0707C1D0ull, 0x0936BD00ull, 0x0936BD60ull, 0x093698C0ull, 0x0EBC7E00ull,
      0x02EF2290ull, 0x009D0100ull, 0x007A4CA0ull, 0x01D08520ull, 0x00A93730ull, 0x00A85DF0ull,
      0x00AB9DA0ull, 0x0D064B30ull, 0x0E961800ull},
     {0x00C962F0ull, 0x02CD2150ull, 0x071308A0ull, 0x07129CD0ull, 0x06F69AE0ull, 0x06F5FA60ull, 0x06F5D230ull,
      0x07033B20ull, 0x0711A130ull, 0x07043EC0ull, 0x070373F0ull, 0x0C5687E8ull},
     {0x0DC27180ull, 0x071DD370ull, 0x02CCA6B0ull, 0x00ACCC70ull, 0x00422430ull, 0x07192340ull, 0x06EEEB50ull,
      0x06EECD00ull, 0x06EED140ull, 0x06F61090ull, 0x06F61490ull, 0x070D1E10ull, 0x070D6590ull, 0x0719ABF0ull, 0x071A6830ull, 0x0719E720ull,
      {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xEC}}},
};

#define GTA6_OFFSETS_COUNT (sizeof(GTA6_OFFSETS) / sizeof(GTA6_OFFSETS[0]))

#endif
