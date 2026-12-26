/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Co-op SA-13 line-of-sight visibility provider (B-051).
 *
 * A small, deterministic, integer-only `can_see` provider that plugs into the
 * leash's `arc_coop_world.visible` hook (coop.h / D-040), replacing the D-040
 * Chebyshev-radius fallback with a real line-of-sight set per
 * docs/spec/los-visibility.md §5. It reasons over the walkable/blocked mask the
 * leash already consumes (`arc_coop_world.walkable`, SA-05 §3.8) — the only
 * sight signal available to the leash until real map data / `WallFlags` land
 * (B-064/B-072). No new on-disk data, no real map needed to test (§13).
 *
 * `tile_visible(obs, t)` (the *tile* query of §5.2, no object identity) is true
 * iff, evaluated in this order:
 *   1. Range: Chebyshev `tile_dist(obs, t) <= R_base`. Chebyshev matches the
 *      D-040 fallback; the exact original metric is UNVERIFIED (LOS-METRIC).
 *      The range check runs first so the geometry walk is bounded by R_base.
 *   2. Geometry: a deterministic integer supercover line from obs to t is clear
 *      of sight-blocking tiles; the two endpoints are EXCLUDED (§5.2(2): you can
 *      see a target standing in/at a wall). A blocked (non-walkable) tile is
 *      taken to block sight (D-074) — the leash has no separate sight predicate.
 *   3. Light: folded into the range term; this provider holds no other term.
 *
 * This is the *tile* query only — a prowling/invisible object (§5.2(4)) never
 * enters it, so object identity can never shrink or grow the leash set.
 *
 * UNVERIFIED (pending B-072 LOS-RANGE + SA-11), isolated behind named
 * constants so matching the oracle is a tuning change, not a rewrite:
 *   - the base sight range `ARC_COOP_LOS_SIGHT_TILES` (reuses the D-040 radius 7);
 *   - the on-screen tile extent stays the leash's `ARC_COOP_VIEW_W/H_TILES`
 *     (15x11), applied by the leash's viewport intersection, not here (§9).
 *
 * Integer math only (no float, D-026), no heap, O(R_base) per query (§5.3).
 */
#ifndef ARCPORT_COOP_LOS_H
#define ARCPORT_COOP_LOS_H

#include "coop/coop.h"

/* Provisional base sight range in tiles for the co-op LOS provider. Reuses the
 * D-040 Chebyshev radius (7) as a placeholder rather than inventing a value;
 * UNVERIFIED pending B-072 (LOS-RANGE) — see los-visibility.md §9. */
#define ARC_COOP_LOS_SIGHT_TILES ARC_COOP_LEASH_RADIUS_TILES

/* An LOS provider bound over a walkable/blocked-mask world. Holds the base
 * world's walkable predicate + map size and the base sight range; the sight-
 * blocking predicate is `!walkable` (D-074). Caller-allocated, no heap. */
typedef struct {
    int (*walkable)(void *ctx, int x, int y); /* from the base arc_coop_world */
    void *ctx;                                /* from the base arc_coop_world */
    int map_w, map_h;
    int sight_tiles;                          /* R_base in tiles (> 0) */
} arc_coop_los;

/* Bind an LOS provider to a base world's walkable mask + dimensions.
 * sight_tiles <= 0 selects ARC_COOP_LOS_SIGHT_TILES. A NULL base yields an
 * empty provider (no map => nothing visible). */
void arc_coop_los_init(arc_coop_los *los, const arc_coop_world *base,
                       int sight_tiles);

/* `arc_coop_world.visible`-compatible callback: 1 iff tile (tx,ty) is
 * `tile_visible` from an observer at (cx,cy) per §5.2 (range then geometry).
 * `ctx` must point to an initialised arc_coop_los. Strict boolean (§3). */
int arc_coop_los_visible(void *ctx, int cx, int cy, int tx, int ty);

/* Build an arc_coop_world that routes BOTH `walkable` (forwarded to the base
 * mask) and `visible` (LOS) through `los`, with the map size copied from it.
 * This is the one call a caller makes to swap the D-040 radius fallback for the
 * SA-13 LOS set without touching the leash. `los` must outlive the world. */
arc_coop_world arc_coop_los_world(const arc_coop_los *los);

#endif
