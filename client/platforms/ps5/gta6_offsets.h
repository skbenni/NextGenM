/* Memory locations in GTA VI (PS5), found with ngm-probe.
 * See docs/research/PPSA38500.md for how they were found and verified.
 * Everything here is READ only, at runtime, from the running game process. */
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
} gta6_offsets;

/* The executable is loaded at a fixed base (0x400000), so static data
 * addresses are stable for a given game version. */
static const gta6_offsets GTA6_OFFSETS[] = {
    {"PPSA38500", "01.002.001", 1002001, 0x0E0D9000ull, 0x0A6889D0ull, 0x0E0D9050ull},
};

#define GTA6_OFFSETS_COUNT (sizeof(GTA6_OFFSETS) / sizeof(GTA6_OFFSETS[0]))

#endif
