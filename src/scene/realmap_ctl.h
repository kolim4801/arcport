/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Action-driven real-map controller (B-105, D-124).
 *
 * Consumes arc_action items (mkb, touch, gamepad) and advances the real-map
 * scene on a fixed logic tick:
 *   - ARC_ACT_SCROLL -> pan camera by tiles (non-coop) or feed P1/P2 move in coop
 *   - ARC_ACT_DRAG_BEGIN/MOVE/END -> pixel camera pan with tile folds (non-coop)
 *   - ARC_ACT_PRIMARY_UP (click/tap) -> in coop: set P1 move target (click-to-move);
 *     a shift-held click (ARC_PRIM_MOD_SHIFT) orders the P2 companion instead,
 *     clamped to visible+walkable tiles (B-112); the P2 pad's A-confirm emits
 *     the same bit from its virtual cursor (B-114); without coop: recenter camera
 *   - ARC_ACT_SECONDARY -> clear P1/P2 move targets
 *   - Tick: in coop, P1/P2 step one tile toward their targets (A* waypoints over
 *     the walk grid when attached, else arc_coop_plan_step)
 *
 * Pure C, no SDL, no heap per tick, O(1) per action.
 */
#ifndef ARCPORT_SCENE_REALMAP_CTL_H
#define ARCPORT_SCENE_REALMAP_CTL_H

#include <stdint.h>
#include "scene/scene.h"
#include "input/action.h"
#include "coop/coop.h"
#include "map/walkgrid.h"
#include "map/astar.h"

typedef struct {
    uint64_t p1_tile_steps;
    uint64_t p1_blocked_steps;
    uint64_t p2_tile_steps;     /* P2 companion steps taken (target or direct, B-112) */
    uint64_t p2_blocked_steps;  /* P2 intents held by walls/leash (B-112) */
    uint64_t clicks;
    uint64_t drags;
    uint64_t scrolls;
    uint64_t astar_ok;          /* A* queries that produced a path (B-107, P1+P2) */
    uint64_t astar_fail;        /* bounded A* failures (no path/budget/...) */
    uint64_t walk_restamps;     /* walk-window re-stamps, hysteresis (B-108) */
    uint64_t p1_slides;         /* P1 direct intents deflected onto an axis (B-110) */
    uint64_t p2_slides;         /* P2 direct intents deflected onto an axis (B-110) */
} arc_realmap_stats;

typedef int (*arc_realmap_set_center_fn)(void *ctx, int tx, int ty);

/* B-108 lazy walk-window migration: called once per coop tick with the
 * camera centre. Returns 1 after the window was re-stamped (the owner must
 * have re-attached it via arc_realmap_ctl_set_astar before returning), 0
 * when the stamp was kept, -1 on failure. */
typedef int (*arc_realmap_walk_migrate_fn)(void *ctx, int cx, int cy);

typedef struct {
    arc_scene                  *scene;
    void                       *center_ctx;
    arc_realmap_set_center_fn   set_center;
    int                         coop;
    int                         p1_walk;    /* 1 = 1P avatar walking without P2 */
    int                         center_tx;
    int                         center_ty;
    /* Screen-origin remainder; iso folds use full 80x40 screen steps, so
     * -tile_w < pan_px < tile_w and -tile_h < pan_py < tile_h. */
    int32_t                     pan_px;
    int32_t                     pan_py;
    /* Opt-in live scroll speed along a tile's screen X axis (pixels/tick).
     * Zero keeps discrete action/tick tile steps, including scripted replay. */
    int                         scroll_speed_px;
    int                         scroll_ease;  /* 1 = Q8.8 easing when scroll_speed_px > 0 */
    int32_t                     pan_vx_fp;    /* Q8.8 pixel velocity X */
    int32_t                     pan_vy_fp;    /* Q8.8 pixel velocity Y */
    int                         pan_scrolled_this_tick;

    /* Click-to-move target */
    int                         has_target;
    int                         target_tx;
    int                         target_ty;

    /* P2 companion click-to-move (B-112): a shift-held click (ARC_PRIM_MOD_SHIFT)
     * orders P2's companion instead of P1. The target is clamped to the first
     * walkable tile inside the camera rect found in deterministic Chebyshev
     * rings around the click (COUCH-COOP-PLAN rule 1: visible + walkable); a
     * direct P2 move intent (pad stick/dpad or arrow keys) clears it, and the
     * leash in arc_coop_tick keeps the companion inside P1's visibility. */
    int                         p2_has_target;
    int                         p2_target_tx;
    int                         p2_target_ty;

    /* Drag state */
    int                         press_down;
    int                         dragging;
    int                         drag_start_x; /* last consumed pointer pixel */
    int                         drag_start_y;

    /* Manual move intents from keyboard (WASD = P1, Arrows = P2) */
    arc_coop_move               kb_move[ARC_PLAYER_COUNT];

    /* Optional A* click-to-move over a walk grid (B-107). `grid` is borrowed
     * and stamped by the caller (load-time derivation, B-106); grid (0,0)
     * is the map-absolute tile (grid_ox, grid_oy). `astar` is a borrowed
     * caller-owned static pool. While a stamped path is being followed the
     * per-tick loader preloads of the legacy planner are skipped (the grid
     * answers walkability without sector residency). NULL grid = legacy
     * per-tick greedy planner (B-105 behaviour). */
    const arc_walk_grid        *grid;
    int                         grid_ox;
    int                         grid_oy;
    arc_astar_ctx              *astar;
    int                         has_path;
    int                         path_len;
    int                         path_idx;
    int                         path_sx;    /* plan start tile (waypoint 0 predecessor) */
    int                         path_sy;
    int32_t                     path_x[ARC_ASTAR_MAX_NODES];
    int32_t                     path_y[ARC_ASTAR_MAX_NODES];

    /* P2 companion A* path (B-112): same waypoint model as P1's, planned from
     * the companion tile; a window re-stamp (B-108) invalidates both. */
    int                         p2_has_path;
    int                         p2_path_len;
    int                         p2_path_idx;
    int                         p2_path_sx;
    int                         p2_path_sy;
    int32_t                     p2_path_x[ARC_ASTAR_MAX_NODES];
    int32_t                     p2_path_y[ARC_ASTAR_MAX_NODES];

    /* Optional lazy window migration (B-108): when set, called once per
     * coop tick with the camera centre so the owner can re-stamp the walk
     * window once the centre reaches its outer quarter band. A re-stamp
     * (return 1) invalidates any stamped path; a pending target is then
     * re-planned against the fresh window on the same tick. */
    arc_realmap_walk_migrate_fn walk_migrate;
    void                       *walk_migrate_ctx;

    /* Cumulative statistics */
    arc_realmap_stats           stats;
} arc_realmap_ctl;

/* Enable A* click-to-move over `grid` (borrowed; grid-local tile (0,0) is the
 * map-absolute tile (ox, oy)) using the caller-owned static pool `astar`.
 * Passing grid = NULL restores the legacy per-tick planner. */
void arc_realmap_ctl_set_astar(arc_realmap_ctl *ctl,
                               const arc_walk_grid *grid, int ox, int oy,
                               arc_astar_ctx *astar);

/* Enable lazy walk-window migration (B-108): `fn` is called with `ctx` and
 * the camera centre once per coop tick (NULL fn disables it). The callback
 * re-attaches a re-stamped grid via arc_realmap_ctl_set_astar itself. */
void arc_realmap_ctl_set_walk_migrate(arc_realmap_ctl *ctl,
                                      arc_realmap_walk_migrate_fn fn, void *ctx);

/* Initialize controller over `scene` (coop=1 if co-op active). */
void arc_realmap_ctl_init(arc_realmap_ctl *ctl, arc_scene *scene, int coop,
                          int center_tx, int center_ty,
                          arc_realmap_set_center_fn set_center, void *center_ctx);

/* Enable or disable P1 avatar walking (click-to-move, WASD/arrows, A*) even
 * when 2P co-op (`coop`) is disabled. */
void arc_realmap_ctl_set_p1_walk(arc_realmap_ctl *ctl, int enabled);

/* Consume one engine action item. */
void arc_realmap_ctl_action(arc_realmap_ctl *ctl, const arc_action *a);

/* Advance one logic tick with live gamepad stick/dpad moves for P1 and P2.
 * Direct move intents (pad stick/dpad or keyboard) whose exact diagonal tile
 * is blocked in the attached walk grid are wall-slid onto their walkable axis
 * component (B-110): the player glides along a wall instead of stalling on
 * every blocked diagonal. Straight intents are never rotated, the full step
 * always stays preferred, and without a grid the raw intent (B-105) is kept. */
void arc_realmap_ctl_tick(arc_realmap_ctl *ctl, arc_coop_move pad_p1, arc_coop_move pad_p2);

/* Retrieve cumulative stats. */
void arc_realmap_ctl_get_stats(const arc_realmap_ctl *ctl, arc_realmap_stats *out);

#endif /* ARCPORT_SCENE_REALMAP_CTL_H */
