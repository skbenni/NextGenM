/* Controller input -> PlayerState for the simulator's web controller.
 *
 * Pure logic, no I/O: the web page sends stick axes and button bits, and
 * ngm_pad_step turns them into the player's state at each tick (position
 * integrated from velocity and heading, toggles on button presses). */
#ifndef NGM_PAD_H
#define NGM_PAD_H

#include "ngm_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Button bits, in the order of the browser's standard gamepad mapping. */
enum {
    NGM_PAD_CROSS = 1u << 0,    /* jump */
    NGM_PAD_CIRCLE = 1u << 1,   /* crouch on/off */
    NGM_PAD_SQUARE = 1u << 2,   /* reload */
    NGM_PAD_TRIANGLE = 1u << 3, /* enter / leave a vehicle */
    NGM_PAD_L1 = 1u << 4,       /* previous weapon */
    NGM_PAD_R1 = 1u << 5,       /* next weapon */
    NGM_PAD_L2 = 1u << 6,       /* aim; in a vehicle: brake / reverse */
    NGM_PAD_R2 = 1u << 7,       /* shoot; in a vehicle: throttle */
    NGM_PAD_CREATE = 1u << 8,   /* page only: debug overlay */
    NGM_PAD_OPTIONS = 1u << 9,  /* page only: chat box */
    NGM_PAD_L3 = 1u << 10,      /* sprint on/off */
    NGM_PAD_R3 = 1u << 11,      /* vehicle door open / closed */
    NGM_PAD_UP = 1u << 12,      /* vehicle lights */
    NGM_PAD_DOWN = 1u << 13,    /* vehicle engine */
    NGM_PAD_LEFT = 1u << 14,    /* horn (held) */
    NGM_PAD_RIGHT = 1u << 15,   /* siren */
    NGM_PAD_PS = 1u << 16,      /* page only: disconnect */
    NGM_PAD_TOUCHPAD = 1u << 17 /* high beam */
};

#define NGM_PAD_DEFAULT_CAR 0x1A57DBC37E9F7092ull
#define NGM_PAD_PISTOL 0xA2719263u
#define NGM_PAD_MAX_CAR_SPEED 40.0f /* m/s */
#define NGM_PAD_JUMP_S 0.8f
#define NGM_PAD_RELOAD_S 1.5f

typedef struct ngm_pad_input {
    float lx, ly;    /* left stick, -1..1; ly +1 = forward */
    float rx, ry;    /* right stick; rx +1 = turn right, ry +1 = aim up */
    float l2, r2;    /* triggers 0..1 */
    uint32_t buttons; /* NGM_PAD_* */
    uint8_t health, armour, vehicle_condition; /* 0..100 */
} ngm_pad_input;

typedef struct ngm_pad {
    float pos[3], heading, aim_pitch;
    float car_speed;      /* m/s along the heading, negative = reverse */
    float jump_s, reload_s;
    uint32_t prev_buttons;
    int crouch, sprint, in_vehicle;
    uint8_t vehicle_flags; /* toggled bits (engine, lights, high beam, siren, door) */
    uint64_t car_model;
    uint32_t weapons[3];
    int weapon_count, weapon_index;
} ngm_pad;

/* Player at pos facing heading; car_model 0 = NGM_PAD_DEFAULT_CAR, weapon 0 = unarmed. */
void ngm_pad_init(ngm_pad *p, const float pos[3], float heading, uint64_t car_model, uint32_t weapon);

/* Advance dt seconds (clamped to 0..0.25) with input `in` and write the state to send. */
void ngm_pad_step(ngm_pad *p, const ngm_pad_input *in, float dt, ngm_player_state *out);

#ifdef __cplusplus
}
#endif
#endif
