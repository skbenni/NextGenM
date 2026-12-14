/* Creating and moving characters ("peds") in GTA VI on PS5, from the payload.
 *
 * Method: the game's own raw creation queue, as found by the GTA VI Web Menu
 * (github.com/firmanjml/gta6-web-menu, 0x6162 and XeMo; see README credits),
 * re-implemented here. A spawned ped keeps positions we write, so the
 * server alone decides where it stands. See docs/research/PPSA38500.md. */
#ifndef NGM_GTA6_PED_H
#define NGM_GTA6_PED_H

#include <stdint.h>

#include "gta6_offsets.h"

/* Jason (player_story000_01). Every remote player is Jason for now; any other
 * ped model hash works the same way (skin = model hash). */
#define GTA6_MODEL_JASON 0xFBF1DAE41545B75Dull

/* Creates a ped of `model_hash` at world position `pos` facing `heading`
 * (radians, atan2(y, x)). Blocks until the game reports the new ped (at most
 * about 16 s). Returns the ped's address in the game, 0 on failure. Must not
 * run while another call is in flight (the payload is single-threaded). */
uint64_t gta6_ped_spawn(int pid, const gta6_offsets *o, uint64_t model_hash, const float pos[3], float heading);

/* Moves/turns a ped created above. 0 on success. */
int gta6_ped_place(int pid, uint64_t ped, const float pos[3], float heading);

/* --- driving a ped with the game's own tasks (natives) ---
 * A script reference is the 16-byte handle natives take for an entity. */
typedef struct gta6_ref {
    uint8_t b[16];
} gta6_ref;

/* Checks every native handler and helper in o->nat against the running game
 * (once per process). 0 when all match; afterwards the calls below work. */
int gta6_natives_ready(int pid, const gta6_offsets *o);

int gta6_ped_ref(int pid, const gta6_offsets *o, uint64_t ped, gta6_ref *out);

/* Reads a ped's world position and heading (radians, atan2(y, x)). 0 on success. */
int gta6_ped_read(int pid, uint64_t ped, float pos[3], float *heading);

/* Lets the game walk the ped straight to target at move blend 1..3 (walk, run,
 * sprint), facing `heading` (radians, atan2 convention) at the end, or keeping
 * its direction when heading is not finite. */
int gta6_ped_walk(int pid, const gta6_offsets *o, const gta6_ref *r, const float target[3], float blend, float heading);

/* Turns a standing ped to `heading` (radians, atan2 convention). */
int gta6_ped_turn(int pid, const gta6_offsets *o, const gta6_ref *r, float heading);

/* Puts a ped directly at pos facing heading (for large corrections). */
int gta6_ped_snap(int pid, const gta6_offsets *o, const gta6_ref *r, const float pos[3], float heading);

/* Jump and crouch. gta6_pose_ready: 1 when the natives and the ped pool
   match this game (checked once per process). */
int gta6_pose_ready(int pid, const gta6_offsets *o);
/* Whether a ped is jumping (IS_PED_JUMPING) / crouched (its collision is
   low). ped is its address. 0 on success. */
int gta6_ped_pose(int pid, const gta6_offsets *o, const gta6_ref *r, uint64_t ped, int *jumping, int *ducking);
/* Makes a ped jump. Works only while it moves; see game_ps5.c for standing. */
int gta6_ped_jump(int pid, const gta6_offsets *o, const gta6_ref *r);
/* Forces a motion state (GTA6_MOTION_*): crouch_idle crouches, idle stands up. */
int gta6_ped_motion(int pid, const gta6_offsets *o, const gta6_ref *r, uint32_t state);

/* Removes a ped from the game. 0 when the game reported it removed. */
int gta6_ped_delete(int pid, const gta6_offsets *o, uint64_t ped);

/* --- vehicles ---
 * Checks o->veh against the running game (once per process, after
 * gta6_natives_ready). 0 when everything matches. */
int gta6_vehicles_ready(int pid, const gta6_offsets *o);

/* Creates a vehicle of `model` (64-bit model key) at pos facing heading
 * (radians, atan2 convention). Blocks up to about 7 s. Returns the vehicle's
 * address in the game, 0 on failure. */
uint64_t gta6_veh_spawn(int pid, const gta6_offsets *o, uint64_t model, const float pos[3], float heading);

/* Removes a vehicle (the game deletes it at its next chance). */
int gta6_veh_delete(int pid, const gta6_offsets *o, uint64_t veh);
/* The nearest vehicle of this model within radius metres of pos that is not
   in skip[0..nskip): a creation that answered late leaves one behind. 0 if none. */
uint64_t gta6_veh_find(int pid, const gta6_offsets *o, uint64_t model, const float pos[3], float radius,
                       const uint64_t *skip, int nskip);

/* Reads a vehicle's position, heading (atan2 convention), pitch and roll
 * (radians) and model key from its memory; heading, pitch, roll and model
 * may be NULL. 0 on success. */
int gta6_veh_read(int pid, uint64_t veh, float pos[3], float *heading, float *pitch, float *roll, uint64_t *model);

/* The vehicle a ped is in (0 when on foot) and its seat (-1 = driver). */
int gta6_ped_vehicle(int pid, const gta6_offsets *o, const gta6_ref *ped, uint64_t *veh, int *seat);

/* Puts a ped straight into a seat (-1 = driver). */
int gta6_ped_into(int pid, const gta6_offsets *o, const gta6_ref *ped, const gta6_ref *veh, int seat);

/* Sets a vehicle's rotation (pitch, roll, heading; heading in atan2
 * convention) and velocity; with pos != NULL it is first placed there. A
 * heading that is not finite leaves the rotation alone. */
int gta6_veh_move(int pid, const gta6_offsets *o, const gta6_ref *veh, const float *pos, float pitch, float roll,
                  float heading, const float vel[3]);

/* Whether the engine, forward speed and steer natives are bound. */
int gta6_veh_can_look(int pid);
/* Starts a vehicle's engine at once. */
int gta6_veh_engine(int pid, const gta6_offsets *o, const gta6_ref *veh);
/* Drives a vehicle forward at speed (m/s, through its wheels: they turn)
   with the front wheels at steer (-1..1, + = left [hypothesis]). */
int gta6_veh_wheels(int pid, const gta6_offsets *o, const gta6_ref *veh, float speed, float steer);

/* Model key of an entity (ped or vehicle), 0 when unreadable. */
uint64_t gta6_entity_model(int pid, uint64_t ent);

/* Last error text (for the payload log). */
const char *gta6_ped_error(void);

/* Called now and then while a creation waits for the game (seconds at
   worst), so the caller can keep its server connection alive. Must not
   create or remove entities. NULL turns it off. */
void gta6_set_idle(void (*fn)(void *), void *user);

#endif
