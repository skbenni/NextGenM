#include "ngm_pad.h"
#include "ngm_loco.h"

#include <math.h>
#include <string.h>

#define DEADZONE 0.15f
#define TURN_RATE 2.5f     /* rad/s at full right stick */
#define AIM_RATE 1.5f      /* rad/s of aim pitch at full right stick */
#define AIM_MAX 1.2f
#define STEER_RATE 1.2f    /* rad/s at full lock and speed */
#define CAR_ACCEL 8.0f     /* m/s^2 at full throttle */
#define CAR_BRAKE 14.0f
#define CAR_REVERSE_ACCEL 4.0f
#define CAR_MAX_REVERSE 10.0f
#define CAR_DRAG 3.0f
#define WORLD_LIMIT 99999.0f

static float clampf(float v, float lo, float hi) {
    if (v != v) return 0.0f; /* NaN */
    return v < lo ? lo : v > hi ? hi : v;
}

void ngm_pad_init(ngm_pad *p, const float pos[3], float heading, uint64_t car_model, uint32_t weapon) {
    memset(p, 0, sizeof(*p));
    memcpy(p->pos, pos, sizeof(p->pos));
    p->heading = heading;
    p->car_model = car_model ? car_model : NGM_PAD_DEFAULT_CAR;
    p->vehicle_flags = NGM_VEH_ENGINE_ON;
    p->weapons[p->weapon_count++] = 0;
    p->weapons[p->weapon_count++] = NGM_PAD_PISTOL;
    if (weapon && weapon != NGM_PAD_PISTOL) p->weapons[p->weapon_count++] = weapon;
    p->weapon_index = weapon == 0 ? 0 : weapon == NGM_PAD_PISTOL ? 1 : 2;
}

void ngm_pad_step(ngm_pad *p, const ngm_pad_input *in, float dt, ngm_player_state *out) {
    uint32_t b = in->buttons, pressed = b & ~p->prev_buttons;
    float lx = clampf(in->lx, -1, 1), ly = clampf(in->ly, -1, 1), rx = clampf(in->rx, -1, 1), ry = clampf(in->ry, -1, 1);
    float l2 = (b & NGM_PAD_L2) ? 1.0f : clampf(in->l2, 0, 1), r2 = (b & NGM_PAD_R2) ? 1.0f : clampf(in->r2, 0, 1);
    float fx, fy, mag = sqrtf(lx * lx + ly * ly);
    uint8_t health = in->health > 100 ? 100 : in->health, cond = in->vehicle_condition > 100 ? 100 : in->vehicle_condition;
    int dead = health == 0, wrecked = cond == 0;
    dt = clampf(dt, 0, 0.25f);
    p->prev_buttons = b;
    if (mag < DEADZONE) mag = 0;
    if (mag > 1) mag = 1;

    ngm_state_init(out);
    out->health = health;
    out->armour = in->armour > 100 ? 100 : in->armour;
    if (dead) out->flags |= NGM_FLAG_DEAD;

    /* Toggles work at any time; vehicle bits are only sent in a vehicle. */
    if (pressed & NGM_PAD_UP) p->vehicle_flags ^= NGM_VEH_LIGHTS;
    if (pressed & NGM_PAD_DOWN) p->vehicle_flags ^= NGM_VEH_ENGINE_ON;
    if (pressed & NGM_PAD_RIGHT) p->vehicle_flags ^= NGM_VEH_SIREN;
    if (pressed & NGM_PAD_TOUCHPAD) p->vehicle_flags ^= NGM_VEH_HIGH_BEAM;
    if (pressed & NGM_PAD_R3) p->vehicle_flags ^= NGM_VEH_DOOR_OPEN;
    if (pressed & NGM_PAD_L1) p->weapon_index = (p->weapon_index + p->weapon_count - 1) % p->weapon_count;
    if (pressed & NGM_PAD_R1) p->weapon_index = (p->weapon_index + 1) % p->weapon_count;
    if ((pressed & NGM_PAD_TRIANGLE) && !dead) {
        p->in_vehicle = !p->in_vehicle;
        p->car_speed = 0;
        p->crouch = p->sprint = 0;
        p->jump_s = p->reload_s = 0;
    }
    out->weapon = p->weapons[p->weapon_index];
    fx = cosf(p->heading);
    fy = sinf(p->heading);

    if (p->in_vehicle) {
        int engine = (p->vehicle_flags & NGM_VEH_ENGINE_ON) && !wrecked;
        if (engine && r2 > 0) p->car_speed += CAR_ACCEL * r2 * dt;
        if (l2 > 0) p->car_speed -= (p->car_speed > 0.5f ? CAR_BRAKE : engine ? CAR_REVERSE_ACCEL : 0) * l2 * dt;
        if (r2 <= 0 && l2 <= 0) { /* rolling to a stop */
            float d = CAR_DRAG * dt;
            p->car_speed = fabsf(p->car_speed) <= d ? 0 : p->car_speed - (p->car_speed > 0 ? d : -d);
        }
        p->car_speed = clampf(p->car_speed, -CAR_MAX_REVERSE, NGM_PAD_MAX_CAR_SPEED);
        /* Steering needs speed, and turns the other way in reverse. */
        p->heading -= lx * STEER_RATE * clampf(p->car_speed / 8.0f, -1, 1) * dt;
        fx = cosf(p->heading);
        fy = sinf(p->heading);
        out->vel[0] = fx * p->car_speed;
        out->vel[1] = fy * p->car_speed;
        out->flags |= NGM_FLAG_IN_VEHICLE;
        out->vehicle_model = p->car_model;
        out->vehicle_owner = 0;
        out->seat = NGM_SEAT_DRIVER;
        out->vehicle_flags = (uint8_t)((p->vehicle_flags & (wrecked ? (uint8_t)~NGM_VEH_ENGINE_ON : 0xFF)) |
                                       ((b & NGM_PAD_LEFT) ? NGM_VEH_HORN : 0) | (wrecked ? NGM_VEH_DESTROYED : 0));
        out->vehicle_body = out->vehicle_engine = cond;
        p->aim_pitch = 0;
    } else if (!dead) {
        int aiming = l2 > 0.3f, shooting = r2 > 0.3f;
        float speed = 0;
        p->heading -= rx * TURN_RATE * dt;
        fx = cosf(p->heading);
        fy = sinf(p->heading);
        if (pressed & NGM_PAD_CIRCLE) p->crouch = !p->crouch;
        if (pressed & NGM_PAD_L3) p->sprint = !p->sprint;
        if (mag == 0) p->sprint = 0;
        if ((pressed & NGM_PAD_CROSS) && p->jump_s <= 0) p->jump_s = NGM_PAD_JUMP_S;
        if ((pressed & NGM_PAD_SQUARE) && out->weapon && p->reload_s <= 0) p->reload_s = NGM_PAD_RELOAD_S;
        if (mag > 0) {
            /* forward (fx, fy), right (fy, -fx); ly +1 = forward */
            float dx = (ly * fx + lx * fy) / mag, dy = (ly * fy - lx * fx) / mag;
            float len = sqrtf(dx * dx + dy * dy);
            speed = p->sprint && !p->crouch && !aiming ? NGM_LOCO_SPRINT_SPEED
                    : mag >= 0.75f && !aiming      ? NGM_LOCO_RUN_SPEED
                                                   : NGM_LOCO_WALK_SPEED;
            if (p->crouch) speed *= 0.6f;
            if (len > 0) {
                out->vel[0] = dx / len * speed;
                out->vel[1] = dy / len * speed;
            }
        }
        if (aiming) {
            p->aim_pitch = clampf(p->aim_pitch + ry * AIM_RATE * dt, -AIM_MAX, AIM_MAX);
            out->flags |= NGM_FLAG_AIMING;
            out->aim_pitch = p->aim_pitch;
        } else {
            p->aim_pitch = 0;
        }
        if (shooting && p->reload_s <= 0) out->flags |= NGM_FLAG_SHOOTING;
        if (p->sprint && speed >= NGM_LOCO_SPRINT_SPEED) out->flags |= NGM_FLAG_SPRINTING;
        if (p->crouch) out->flags |= NGM_FLAG_CROUCHING;
        if (p->jump_s > 0) out->flags |= NGM_FLAG_JUMPING;
        if (p->reload_s > 0) out->flags |= NGM_FLAG_RELOADING;
    }
    if (dead) p->car_speed = 0;

    p->pos[0] = clampf(p->pos[0] + out->vel[0] * dt, -WORLD_LIMIT, WORLD_LIMIT);
    p->pos[1] = clampf(p->pos[1] + out->vel[1] * dt, -WORLD_LIMIT, WORLD_LIMIT);
    p->heading = atan2f(sinf(p->heading), cosf(p->heading)); /* keep it in -pi..pi */
    memcpy(out->pos, p->pos, sizeof(out->pos));
    p->jump_s = p->jump_s > dt ? p->jump_s - dt : 0;
    p->reload_s = p->reload_s > dt ? p->reload_s - dt : 0;
    if (p->jump_s > 0) /* a small hop, so watchers see the height change too */
        out->pos[2] += 0.5f * sinf(3.14159265f * (1.0f - p->jump_s / NGM_PAD_JUMP_S));
    out->heading = p->heading;
}
