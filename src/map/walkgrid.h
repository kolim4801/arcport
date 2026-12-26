/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tile-walkability grid derived at sector-load time (B-106, D-125).
 *
 * The SEC blocked-tile bitmask (SA-05 §3.8, fmt-mob-sec.md) is "the only
 * tile-level blocking in the .sec" — but it only records terrain/facade
 * blocking baked at save time. Static world geometry placed as objects
 * (walls, portals, solid scenery) must ALSO block movement; the original
 * engine folds both into its runtime `wallcheck` (fmt-mob-sec.md §7,
 * spike MS-WALLCHECK: behaviour-only, no on-disk form; exact retail rule
 * UNVERIFIED until SA-13/real-data observation).
 *
 * Clean-room derivation rule implemented here (integer-exact, deterministic):
 * a tile is BLOCKED iff
 *   (a) its SEC §3.8 blockmask bit is set, OR
 *   (b) a sector object sits on it that
 *       - is static world geometry: objectType Wall (0), Portal (1) or
 *         Scenery (3) (ArcNET ObjectType.cs; critters/items/projectiles are
 *         dynamic and NEVER baked into the static grid), and
 *       - has a resolved Location (ObjectField 1) inside the grid, and
 *       - does NOT carry ObjectFlags (ObjectField 18) NO_BLOCK (0x400),
 *         OFF (0x2), DESTROYED (0x1) or INVENTORY (0x1000): an explicitly
 *         non-blocking, absent/switched-off, destroyed or carried object is
 *         not an obstacle (ArcNET ObjectFlags.cs, objfield.h D-115).
 *
 * The grid is a plain row-major bitset (u32 words) sized by the caller (e.g.
 * one grid over the resident view window, stamped once per sector as it
 * becomes resident — the load-time derivation; A* pathing on top is the
 * follow-up slice). Object raw Location words in [0,64) are read as
 * sector-relative and offset by the stamp origin, anything else as
 * map-absolute (the same interpretation as the object renderer, D-115).
 *
 * Libc-only, integer-only, no heap on queries; O(tiles) per stamped sector.
 */
#ifndef ARCPORT_MAP_WALKGRID_H
#define ARCPORT_MAP_WALKGRID_H

#include <stdint.h>

#include "fmt/sec.h"
#include "map/objfield.h"
#include "map/proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ObjectFlags that suppress an object's movement blocking (see header rule). */
#define ARC_WALK_OBJ_FLAGS_NO_BLOCKING ( \
    ARC_OBJ_FLAG_NO_BLOCK   |            /* explicitly non-blocking          */ \
    ARC_OBJ_FLAG_OFF        |            /* switched off / absent            */ \
    ARC_OBJ_FLAG_DESTROYED  |            /* destroyed                        */ \
    ARC_OBJ_FLAG_INVENTORY )             /* carried, not world geometry      */

typedef struct {
    uint32_t w, h;              /* grid size in tiles                        */
    uint32_t *words;            /* ceil(w*h/32) blocked bits, row-major      */
    /* Derivation stats (accumulate across stamps until _clear).            */
    uint32_t blocked_tiles;     /* bits currently set (0->1 transitions)     */
    uint32_t mask_blocked;      /* blocked bits contributed by SEC masks     */
    uint32_t objs_seen;         /* objects decoded + fields resolved         */
    uint32_t objs_blocking;     /* blocking objects stamped inside the grid
                                   (a tile already blocked still counts)     */
    uint32_t objs_skip_type;    /* not Wall/Portal/Scenery                   */
    uint32_t objs_skip_flags;   /* ARC_WALK_OBJ_FLAGS_NO_BLOCKING set        */
    uint32_t objs_skip_noloc;   /* Location (field 1) not resolved           */
    uint32_t objs_out_of_grid;  /* blocking object whose tile is outside     */
    uint32_t objs_field_error;  /* field resolution hard failure             */
    uint32_t objs_decode_fail;  /* arc_sec_object_at hard failure            */
} arc_walk_grid;

/* Allocate the w*h bitset (all walkable). Returns 0 on success, -1 on
 * invalid args or allocation failure (w/h up to 1<<24 each, w*h <= 1<<28). */
int  arc_walk_grid_init(arc_walk_grid *g, uint32_t w, uint32_t h);
void arc_walk_grid_free(arc_walk_grid *g);

/* Reset every bit and every stat counter (the grid is reusable per window). */
void arc_walk_grid_clear(arc_walk_grid *g);

/* The blocking predicate of header rule (b): 1 iff the resolved object is
 * static blocking geometry with unsuppressed flags. Exposed for the A* /
 * collision follow-up and tests; location/bounds are the caller's check. */
int arc_walk_obj_blocks(const arc_map_obj_fields *f);

/* Stamp one resolved object's tile (map-absolute tx/ty; ignored when outside
 * the grid, counted in objs_out_of_grid when it blocks). Counts through the
 * same stats as _stamp_sector. */
void arc_walk_grid_stamp_object(arc_walk_grid *g, const arc_map_obj_fields *f,
                                int tx, int ty);

/* Load-time derivation: stamp the §3.8 blockmask (when the sector carries
 * one, arc_sec_has_blockmask) and every object record of sector `s` into the
 * grid at tile origin (ox, oy) (objects with raw Location in [0,64) are read
 * sector-relative, else map-absolute — header rule). `protos` may be NULL
 * (inline fields only). Tolerant like the SEC reader: a failed object decode
 * or field resolve is counted (objs_decode_fail / objs_field_error), never
 * fatal. Returns 0, or -1 on invalid args. */
int arc_walk_grid_stamp_sector(arc_walk_grid *g, const arc_sec *s,
                               arc_proto_registry *protos, int ox, int oy);

/* Windowed variant for real maps: stamps blockmask and type-11 facade tiles
 * (`bit 0 == 0` = blocked, e.g. mountain cliffs) relative to `(ox, oy)`, and
 * maps map-absolute object Locations (`tx >= 64 || ty >= 64`) relative to the
 * walk window origin `(win_ox, win_oy)`. */
int arc_walk_grid_stamp_sector_at(arc_walk_grid *g, const arc_sec *s,
                                  arc_proto_registry *protos,
                                  int ox, int oy, int win_ox, int win_oy);

/* Clear a single tile's blocked bit (e.g. opening an interactive portal). */
void arc_walk_grid_clear_tile(arc_walk_grid *g, int tx, int ty);

/* 1 iff the tile's blocked bit is set. Out-of-grid reads 0 (not KNOWN
 * blocked — mirrors arc_map_blocked; the grid only covers what was stamped). */
int arc_walk_grid_blocked(const arc_walk_grid *g, int tx, int ty);

/* Pathing query: 1 iff in bounds AND not blocked. Out-of-bounds reads 0
 * (NOT walkable) — unlike the streaming loader's residency-tolerant
 * arc_map_walkable, a grid has authoritative bounds. */
int arc_walk_grid_walkable(const arc_walk_grid *g, int tx, int ty);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_MAP_WALKGRID_H */
