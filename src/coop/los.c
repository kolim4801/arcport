/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "coop/los.h"

#include <stdint.h>

/* ---- sight-block predicate (D-074) -------------------------------------- */
/* The leash only has the walkable/blocked mask (SA-05 §3.8), so the co-op LOS
 * provider treats a blocked (non-walkable) tile as sight-blocking and an
 * off-map tile as blocking too. When no mask is supplied (walkable == NULL, the
 * "all in-bounds tiles open" convention of arc_coop_world) nothing blocks sight.
 * The move-vs-sight split and the real WallFlags bit are UNVERIFIED → B-072
 * (LOS-FLAG); the leash is correct under either since it also intersects with
 * range ∩ viewport (§9). */
static int blocks_sight(const arc_coop_los *los, int x, int y)
{
    if (x < 0 || y < 0 || x >= los->map_w || y >= los->map_h) return 1;
    if (!los->walkable) return 0;
    return los->walkable(los->ctx, x, y) == 0;
}

/* ---- deterministic integer supercover line (§5.2(2)) -------------------- */
/* 1 if the straight line from (x0,y0) to (x1,y1) is clear of sight-blocking
 * tiles, EXCLUDING both endpoints (you can see a target standing in/at a wall).
 * Eugen Dedu's integer supercover walk: every tile the segment crosses is
 * tested, and at a grid-corner crossing BOTH touched tiles are tested so a
 * sightline cannot slip diagonally between two walls. No heap, no float; the
 * walk length is bounded by the Chebyshev distance (<= R_base, already enforced
 * by the range check before this runs). */
static int line_clear(const arc_coop_los *los, int x0, int y0, int x1, int y1)
{
    int dx = x1 - x0, dy = y1 - y0;
    int xstep = dx < 0 ? -1 : 1;
    int ystep = dy < 0 ? -1 : 1;
    int x = x0, y = y0;
    /* 64-bit error terms: 2*d and err+errprev overflow int for map-scale
     * deltas near INT_MAX (codex review); tile coordinates stay int. */
    int64_t ddx, ddy, err, errprev;
    int i;

    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    ddx = 2 * (int64_t)dx; ddy = 2 * (int64_t)dy;

    if (ddx >= ddy) {                 /* x-dominant (includes dx==dy==0) */
        err = errprev = dx;
        for (i = 0; i < dx; i++) {
            x += xstep;
            err += ddy;
            if (err > ddx) {          /* step in y too: a corner crossing */
                y += ystep;
                err -= ddx;
                if (err + errprev < ddx) {
                    if (blocks_sight(los, x, y - ystep)) return 0;
                } else if (err + errprev > ddx) {
                    if (blocks_sight(los, x - xstep, y)) return 0;
                } else {              /* exact corner: test both touched tiles */
                    if (blocks_sight(los, x, y - ystep)) return 0;
                    if (blocks_sight(los, x - xstep, y)) return 0;
                }
            }
            if (x == x1 && y == y1) return 1;   /* endpoint: excluded, done */
            if (blocks_sight(los, x, y)) return 0;
            errprev = err;
        }
    } else {                          /* y-dominant */
        err = errprev = dy;
        for (i = 0; i < dy; i++) {
            y += ystep;
            err += ddx;
            if (err > ddy) {
                x += xstep;
                err -= ddy;
                if (err + errprev < ddy) {
                    if (blocks_sight(los, x - xstep, y)) return 0;
                } else if (err + errprev > ddy) {
                    if (blocks_sight(los, x, y - ystep)) return 0;
                } else {
                    if (blocks_sight(los, x - xstep, y)) return 0;
                    if (blocks_sight(los, x, y - ystep)) return 0;
                }
            }
            if (x == x1 && y == y1) return 1;
            if (blocks_sight(los, x, y)) return 0;
            errprev = err;
        }
    }
    return 1;
}

/* ---- API ---------------------------------------------------------------- */
void arc_coop_los_init(arc_coop_los *los, const arc_coop_world *base,
                       int sight_tiles)
{
    los->walkable = base ? base->walkable : 0;
    los->ctx      = base ? base->ctx : 0;
    los->map_w    = base ? base->map_w : 0;
    los->map_h    = base ? base->map_h : 0;
    los->sight_tiles = sight_tiles > 0 ? sight_tiles : ARC_COOP_LOS_SIGHT_TILES;
}

int arc_coop_los_visible(void *ctx, int cx, int cy, int tx, int ty)
{
    const arc_coop_los *los = (const arc_coop_los *)ctx;
    int adx, ady;

    if (!los || los->map_w <= 0 || los->map_h <= 0) return 0;
    if (tx < 0 || ty < 0 || tx >= los->map_w || ty >= los->map_h) return 0;
    if (cx < 0 || cy < 0 || cx >= los->map_w || cy >= los->map_h) return 0;

    /* (1) range — Chebyshev tile metric (matches the D-040 fallback). */
    adx = tx - cx; if (adx < 0) adx = -adx;
    ady = ty - cy; if (ady < 0) ady = -ady;
    if ((adx > ady ? adx : ady) > los->sight_tiles) return 0;

    /* (2) geometry — supercover line, endpoints excluded. */
    return line_clear(los, cx, cy, tx, ty);
}

/* Trampoline so the world's walkable routes through the same ctx the visible
 * hook uses. Mirrors the leash convention: a NULL base mask => every tile open.
 * Bounds are enforced by the leash's own in_bounds() before this is called. */
static int los_walkable(void *ctx, int x, int y)
{
    const arc_coop_los *los = (const arc_coop_los *)ctx;
    if (!los) return 0;
    return los->walkable ? (los->walkable(los->ctx, x, y) != 0) : 1;
}

arc_coop_world arc_coop_los_world(const arc_coop_los *los)
{
    arc_coop_world w;
    w.ctx      = (void *)los;
    w.walkable = los_walkable;
    w.visible  = arc_coop_los_visible;
    w.map_w    = los ? los->map_w : 0;
    w.map_h    = los ? los->map_h : 0;
    return w;
}
