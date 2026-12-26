/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Migrating walkability window (B-108, the documented B-107 follow-up).
 *
 * B-107 stamped ONE fixed ARC_WALKWIN_SIZE x ARC_WALKWIN_SIZE tile window
 * around the start centre; once the camera walked off it, A* click-to-move
 * silently degraded to the legacy greedy planner. This module owns that
 * window and re-stamps it lazily ("wanderndes Grid"):
 *
 *   - Hysteresis: while the camera centre stays inside the middle half of
 *     the window (the keep band [w/4, 3w/4) x [h/4, 3h/4)), nothing happens.
 *     When it reaches the outer quarter band on either axis, the window is
 *     re-centred on the camera and re-stamped — so a re-stamp buys at least
 *     w/4 tiles of travel in every direction and never thrashes.
 *   - Thrash guard: if the re-centred origin clamps to the current origin
 *     (map smaller than the window, camera in a corner), the stamp is kept
 *     as-is and no work is done.
 *   - Zero-heap steady state: the arc_walk_grid allocation from _init is
 *     reused by every re-stamp (arc_walk_grid_clear + re-stamp); the only
 *     heap churn is the loader's own lazy sector decode inside
 *     arc_map_loader_view(), which is off the hot path by design (D-053).
 *   - Atomicity: sectors are made resident FIRST; only a successful view is
 *     followed by the clear + re-stamp, so a failing view leaves the old
 *     window (bits AND origin) fully intact.
 *
 * Stamping itself is the unmodified B-106 load-time derivation
 * (arc_walk_grid_stamp_sector per resident sector, fixed row-major sector
 * order) — integer-only, deterministic, byte-identical on repeat.
 */
#ifndef ARCPORT_MAP_WALKWIN_H
#define ARCPORT_MAP_WALKWIN_H

#include <stdint.h>

#include "map/maploader.h"
#include "map/walkgrid.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Window edge in tiles (B-107 value; 3x3 sectors at 64 tiles each). */
#define ARC_WALKWIN_SIZE 192u
#define ARC_WALKWIN_MAX_OPEN_DOORS 128

typedef struct {
    arc_walk_grid   grid;       /* stamped window bitset (alloc reused)      */
    arc_map_loader *loader;     /* borrowed sector source for re-stamps      */
    int             ox, oy;     /* window origin, map-absolute               */
    uint32_t        w, h;       /* window size (<= ARC_WALKWIN_SIZE, map)    */
    uint64_t        restamps;   /* successful re-stamps since _init          */
    int32_t         open_doors_tx[ARC_WALKWIN_MAX_OPEN_DOORS];
    int32_t         open_doors_ty[ARC_WALKWIN_MAX_OPEN_DOORS];
    int             open_door_count;
} arc_walk_win;

/* Stamp the initial window centred on camera tile (cx, cy). Clamps the
 * origin to the map and the size to min(map, ARC_WALKWIN_SIZE). Allocates
 * the grid ONCE. Returns 0 on success, -1 on failure (win left zeroed;
 * _free may still be called). */
int  arc_walk_win_init(arc_walk_win *w, arc_map_loader *loader, int cx, int cy);

/* Release the grid allocation (the loader stays borrowed). */
void arc_walk_win_free(arc_walk_win *w);

/* Lazy migration with hysteresis (header rule). Returns 1 when the window
 * was re-stamped around (cx, cy), 0 when the keep band / thrash guard kept
 * the current stamp, and -1 on a hard loader failure (window unchanged). */
int  arc_walk_win_migrate(arc_walk_win *w, int cx, int cy);

/* Toggle an interactive portal/door at map tile (tx, ty). Opened doors clear
 * their walkgrid blocking bit immediately and remain cleared across window
 * re-stamps until toggled closed or cleared. Returns 1 when now open, 0 when
 * now closed, -1 on invalid args or full open-door registry. */
int  arc_walk_win_toggle_door(arc_walk_win *w, int tx, int ty);

/* Query whether map tile (tx, ty) has an opened door recorded. */
int  arc_walk_win_is_door_open(const arc_walk_win *w, int tx, int ty);

/* Find the closest opened door to (tx, ty) within Chebyshev distance <= max_dist.
 * Returns 1 if found (writing *out_tx / *out_ty when non-NULL), 0 otherwise. */
int  arc_walk_win_find_open_door_near(const arc_walk_win *w,
                                      int tx, int ty, int max_dist,
                                      int *out_tx, int *out_ty);

/* Reset all open-door overrides (e.g. map change / save load). */
void arc_walk_win_clear_doors(arc_walk_win *w);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_MAP_WALKWIN_H */
