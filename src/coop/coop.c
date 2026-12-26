/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "coop/coop.h"
#include <stdint.h>
#include <string.h>

/* Bounded detour planner (finding 2). Fixed node budget + open-addressing
 * visited set: no per-tick heap, O(budget) worst case, VIM1S-lean (D-035). */
#define COOP_PATH_MAX_NODES 512
#define COOP_PATH_HASH      1024   /* power of two, > MAX_NODES (load <= 0.5) */

/* ---- integer helpers (no float, D-026) --------------------------------- */
static int iabs_(int v) { return v < 0 ? -v : v; }
static int imax_(int a, int b) { return a > b ? a : b; }
static int imin_(int a, int b) { return a < b ? a : b; }
static int iclamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int cheb(int dx, int dy) { dx = iabs_(dx); dy = iabs_(dy); return dx > dy ? dx : dy; }

/* Reject maps whose dimensions would let tile-index or squared-distance
 * arithmetic overflow int64_t (findings4). map_w/map_h are int (<= INT_MAX), so
 * a single huge dimension is still safe; it is two large dimensions at once that
 * push map_w^2 + map_h^2 toward INT64_MAX, so the tile-count cap is what makes
 * every key and planner score representable. */
int arc_coop_map_valid(const arc_coop_world *w)
{
    if (!w || w->map_w <= 0 || w->map_h <= 0) return 0;
    return (int64_t)w->map_w * (int64_t)w->map_h <= ARC_COOP_MAP_MAX_TILES;
}

static int in_bounds(const arc_coop_world *w, int x, int y)
{
    if (!arc_coop_map_valid(w)) return 0;   /* rejected map => no tile in bounds */
    return x >= 0 && y >= 0 && x < w->map_w && y < w->map_h;
}

static int walkable(const arc_coop_world *w, int x, int y)
{
    if (!in_bounds(w, x, y)) return 0;
    return w->walkable ? (w->walkable(w->ctx, x, y) != 0) : 1;
}

static int snap_to_walkable(const arc_coop_world *w, int *x, int *y)
{
    for (int r = 1; r <= 3; r++) {
        for (int dy = -r; dy <= r; dy++) {
            for (int dx = -r; dx <= r; dx++) {
                if (cheb(dx, dy) != r) continue;
                int64_t nx = (int64_t)*x + dx, ny = (int64_t)*y + dy;
                if (nx < 0 || nx >= w->map_w || ny < 0 || ny >= w->map_h) continue;
                if (!walkable(w, (int)nx, (int)ny)) continue;
                *x = (int)nx;
                *y = (int)ny;
                return 1;
            }
        }
    }
    return 0;
}

/* Is the single step (dx,dy) in {-1,0,1}^2 from (x,y) a valid tile move? The
 * destination must be walkable, and a diagonal step requires BOTH intervening
 * cardinal tiles walkable so a blocked corner is never cut / no move passes
 * through a wall (D-024/D-040). Shared by plan_step and the direct P1/P2
 * movement checks so the corner rule is enforced uniformly. O(1). */
static int step_walkable(const arc_coop_world *w, int x, int y, int dx, int dy)
{
    if (!walkable(w, x + dx, y + dy)) return 0;
    return !(dx && dy)
        || (walkable(w, x + dx, y) && walkable(w, x, y + dy));
}

/* Top-left (vx,vy) + size (vw,vh) of the on-screen viewport for a viewer at
 * (cx,cy): the view rect centred on the viewer and clamped to the map edges.
 * Shared by the camera and the visibility test so both agree on what is on
 * screen; depends only on (cx,cy), so it is valid for a *proposed* P1 tile. */
static void viewport_for(const arc_coop_cfg *cfg, const arc_coop_world *w,
                         int cx, int cy, int *vx, int *vy, int *vw, int *vh)
{
    int cw = imin_(cfg->view_w_tiles, w->map_w);
    int ch = imin_(cfg->view_h_tiles, w->map_h);
    *vw = cw; *vh = ch;
    *vx = iclamp(cx - cw / 2, 0, imax_(0, w->map_w - cw));
    *vy = iclamp(cy - ch / 2, 0, imax_(0, w->map_h - ch));
}

/* Visibility of (x,y) from a viewer at (cx,cy). Per D-017/D-024 the co-op
 * visibility set is the PC's visibility *intersected with the on-screen
 * viewport* ("LOS n on-screen"). LOS/radius alone is not enough: with the
 * defaults the radius (7) exceeds the viewport half-height (5), so a tile can
 * be within range yet off the top/bottom of the screen. We therefore require
 * (x,y) to lie inside the clamped viewport for (cx,cy) AND pass the real LOS
 * hook (SA-13) when provided, else the D-040 Chebyshev-radius fallback. */
static int visible_from(const arc_coop_state *s, const arc_coop_world *w,
                        int cx, int cy, int x, int y)
{
    int vx, vy, vw, vh;
    if (!in_bounds(w, x, y)) return 0;
    viewport_for(&s->cfg, w, cx, cy, &vx, &vy, &vw, &vh);
    if (x < vx || y < vy || x >= vx + vw || y >= vy + vh) return 0;  /* off screen */
    if (w->visible) return w->visible(w->ctx, cx, cy, x, y) != 0;
    return cheb(cx - x, cy - y) <= s->cfg.leash_radius_tiles;
}

/* Open-addressing visited set over packed tile keys. Keys are stored as key+1
 * so 0 means "empty" (one memset clears the table). The table is sized larger
 * than the node budget, so it never fills and the probe always terminates.
 * Returns 1 if the key was newly inserted, 0 if already present. */
static int visited_add(int64_t *tab, int64_t key)
{
    int64_t k1 = key + 1;
    unsigned h = (unsigned)key & (COOP_PATH_HASH - 1);
    for (;;) {
        if (tab[h] == 0)  { tab[h] = k1; return 1; }
        if (tab[h] == k1) return 0;
        h = (h + 1) & (COOP_PATH_HASH - 1);
    }
}

/* Deterministic bounded path planner (finding 2). A greedy "step toward the
 * target" gets permanently stuck behind a single blocking tile even when a
 * detour exists, so this does a breadth-first search from (fromx,fromy) and
 * returns the FIRST step of a shortest walkable path toward (tx,ty):
 *   - diagonal steps still obey the no-corner-cut rule (step_walkable);
 *   - if the goal is reached within the node budget, the first step of the
 *     shortest path to it is returned;
 *   - otherwise the first step toward the explored tile closest (Chebyshev) to
 *     the target is returned, so the companion makes progress each tick and
 *     rounds obstacles over successive ticks;
 *   - 0 (and the original tile) only when no walkable step makes progress, i.e.
 *     the target is genuinely unreachable from here (boxed in).
 * Fixed stack arrays (no heap), <= COOP_PATH_MAX_NODES tiles expanded. */
int arc_coop_plan_step(const arc_coop_world *w, int fromx, int fromy,
                      int tx, int ty, int *ox, int *oy)
{
    static const signed char DIR[8][2] = {
        { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 },     /* diagonals */
        { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 }        /* cardinals */
    };
    int qx[COOP_PATH_MAX_NODES], qy[COOP_PATH_MAX_NODES];
    signed char qfx[COOP_PATH_MAX_NODES], qfy[COOP_PATH_MAX_NODES];
    int64_t vis[COOP_PATH_HASH];
    int ord[8], j;
    int64_t score[8];
    int head = 0, tail = 0, i;
    int bestfx = 0, bestfy = 0, bestd;
    int gx = tx - fromx, gy = ty - fromy;

    *ox = fromx; *oy = fromy;
    if (fromx == tx && fromy == ty) return 0;
    /* Reject an unusable map before the squared-distance scores below could
     * overflow int64_t; an invalid map has no walkable tiles anyway. */
    if (!arc_coop_map_valid(w)) return 0;

    /* Explore the directions that point most toward the target first, so among
     * several equal-length shortest paths the recorded first step heads at the
     * target rather than defaulting to the fixed table order (which drifts the
     * companion off P1's row in open terrain and spuriously trips the leash).
     * Stable insertion sort on squared distance from each step to the goal:
     * deterministic, ties broken by table index, no heap. */
    for (i = 0; i < 8; i++) {
        int64_t ex = (int64_t)gx - DIR[i][0], ey = (int64_t)gy - DIR[i][1];
        score[i] = ex * ex + ey * ey;
        ord[i] = i;
    }
    for (i = 1; i < 8; i++) {
        int o = ord[i];
        for (j = i; j > 0 && score[ord[j - 1]] > score[o]; j--) ord[j] = ord[j - 1];
        ord[j] = o;
    }

    bestd = cheb(gx, gy);
    memset(vis, 0, sizeof(vis));
    qx[0] = fromx; qy[0] = fromy; qfx[0] = 0; qfy[0] = 0; tail = 1;
    visited_add(vis, (int64_t)fromy * w->map_w + fromx);

    while (head < tail) {
        int idx = head++;
        int cx = qx[idx], cy = qy[idx];
        int is_start = (idx == 0);
        for (i = 0; i < 8; i++) {
            int dx = DIR[ord[i]][0], dy = DIR[ord[i]][1];
            int nx, ny, nd;
            signed char nfx, nfy;
            if (!step_walkable(w, cx, cy, dx, dy)) continue;
            if (tail >= COOP_PATH_MAX_NODES) break;               /* budget spent */
            nx = cx + dx; ny = cy + dy;
            if (!visited_add(vis, (int64_t)ny * w->map_w + nx)) continue;
            /* First step of the path to this node: the move out of the start
             * tile (start has no first step; children inherit their parent's). */
            nfx = is_start ? (signed char)dx : qfx[idx];
            nfy = is_start ? (signed char)dy : qfy[idx];
            if (nx == tx && ny == ty) {                           /* goal reached */
                *ox = fromx + nfx; *oy = fromy + nfy; return 1;
            }
            nd = cheb(tx - nx, ty - ny);
            if (nd < bestd) { bestd = nd; bestfx = nfx; bestfy = nfy; }
            qx[tail] = nx; qy[tail] = ny; qfx[tail] = nfx; qfy[tail] = nfy; tail++;
        }
        if (tail >= COOP_PATH_MAX_NODES) break;
    }
    if (bestfx == 0 && bestfy == 0) return 0;                     /* unreachable */
    *ox = fromx + bestfx; *oy = fromy + bestfy;
    return 1;
}

static void update_camera(arc_coop_state *s, const arc_coop_world *w)
{
    int vw, vh;
    viewport_for(&s->cfg, w, s->p1x, s->p1y, &s->cam_x, &s->cam_y, &vw, &vh);
}

/* ---- API --------------------------------------------------------------- */
arc_coop_cfg arc_coop_cfg_default(void)
{
    arc_coop_cfg c = { ARC_COOP_LEASH_RADIUS_TILES,
                       ARC_COOP_VIEW_W_TILES, ARC_COOP_VIEW_H_TILES };
    return c;
}

void arc_coop_init(arc_coop_state *s, const arc_coop_cfg *cfg, int p1x, int p1y)
{
    memset(s, 0, sizeof(*s));
    s->cfg  = cfg ? *cfg : arc_coop_cfg_default();
    s->p1x  = p1x; s->p1y = p1y;
    s->p2x  = p1x; s->p2y = p1y;
    s->p2   = ARC_COOP_SPECTATE;
    s->slot = -1;
    s->mode = ARC_MODE_REALTIME;
    s->turn = ARC_TURN_P1;
}

void arc_coop_join(arc_coop_state *s, int slot, int p2x, int p2y,
                   const arc_coop_world *w)
{
    if (arc_coop_map_valid(w) && !walkable(w, p2x, p2y)
        && !snap_to_walkable(w, &p2x, &p2y) && walkable(w, s->p1x, s->p1y)) {
        p2x = s->p1x;
        p2y = s->p1y;
    }
    s->slot = slot;
    s->p2x = p2x; s->p2y = p2y;
    s->unreachable = 0;
    s->p2 = visible_from(s, w, s->p1x, s->p1y, p2x, p2y)
          ? ARC_COOP_CONTROLLED : ARC_COOP_REGROUP;
    update_camera(s, w);
}

void arc_coop_leave(arc_coop_state *s)
{
    s->p2 = ARC_COOP_SPECTATE;
    s->slot = -1;
    s->unreachable = 0;
}

void arc_coop_wait_here(arc_coop_state *s)
{
    /* Release the slot: the companion reverts to a normal NPC follower, so the
     * leash cannot soft-lock P1 (D-024). */
    s->p2 = ARC_COOP_SPECTATE;
    s->slot = -1;
    s->unreachable = 0;
}

void arc_coop_regroup(arc_coop_state *s, const arc_coop_world *w)
{
    int steps = 0;
    if (s->p2 == ARC_COOP_SPECTATE) return;
    /* Moving the companion is still a companion action: respect the global
     * break and, in turn-based mode, the companion's turn ownership (finding
     * 3). When it is not P2's turn we only mark it for catch-up so the pull
     * happens on P2's own turn via arc_coop_tick; nothing moves now. */
    if (s->paused ||
        (s->mode == ARC_MODE_TURNBASED && s->turn != ARC_TURN_P2)) {
        if (!visible_from(s, w, s->p1x, s->p1y, s->p2x, s->p2y))
            s->p2 = ARC_COOP_REGROUP;
        update_camera(s, w);
        return;
    }
    while (steps < ARC_COOP_REGROUP_MAX_STEPS
           && !visible_from(s, w, s->p1x, s->p1y, s->p2x, s->p2y)) {
        int fx, fy;
        if (!arc_coop_plan_step(w, s->p2x, s->p2y, s->p1x, s->p1y, &fx, &fy)) {
            s->unreachable = 1;
            break;
        }
        s->p2x = fx; s->p2y = fy;
        steps++;
    }
    if (s->p2 == ARC_COOP_CONTROLLED && s->unreachable) {
        int unstick = 0;
        while (steps < ARC_COOP_REGROUP_MAX_STEPS && unstick < 32
               && cheb(s->p1x - s->p2x, s->p1y - s->p2y) > 2) {
            int fx, fy;
            if (!arc_coop_plan_step(w, s->p2x, s->p2y, s->p1x, s->p1y, &fx, &fy))
                break;
            s->p2x = fx; s->p2y = fy;
            steps++;
            unstick++;
        }
        if (cheb(s->p1x - s->p2x, s->p1y - s->p2y) <= 2)
            s->unreachable = 0;
    }
    if (visible_from(s, w, s->p1x, s->p1y, s->p2x, s->p2y)) {
        if (s->p2 == ARC_COOP_REGROUP) s->unreachable = 0;
        s->p2 = ARC_COOP_CONTROLLED;
    } else {
        s->p2 = ARC_COOP_REGROUP;
    }
    update_camera(s, w);
}

void arc_coop_set_break(arc_coop_state *s, int paused) { s->paused = paused ? 1 : 0; }

void arc_coop_set_mode(arc_coop_state *s, arc_coop_mode m)
{
    s->mode = m;
    if (m == ARC_MODE_REALTIME) s->turn = ARC_TURN_P1;
}

void arc_coop_end_turn(arc_coop_state *s)
{
    if (s->mode == ARC_MODE_TURNBASED)
        s->turn = (s->turn == ARC_TURN_P1) ? ARC_TURN_P2 : ARC_TURN_P1;
}

void arc_coop_transition(arc_coop_state *s, int p1x, int p1y, int p2x, int p2y,
                         const arc_coop_world *w)
{
    s->p1x = p1x; s->p1y = p1y;
    s->p2x = p2x; s->p2y = p2y;
    s->unreachable = 0;
    if (s->p2 != ARC_COOP_SPECTATE) {
        s->p2 = visible_from(s, w, p1x, p1y, p2x, p2y)
              ? ARC_COOP_CONTROLLED : ARC_COOP_REGROUP;
    }
    update_camera(s, w);
}

void arc_coop_tick(arc_coop_state *s, arc_coop_move p1, arc_coop_move p2,
                   const arc_coop_world *w)
{
    s->tick++;
    if (!s->paused) {
        int p1turn = (s->mode == ARC_MODE_REALTIME) || (s->turn == ARC_TURN_P1);
        int p2turn = (s->mode == ARC_MODE_REALTIME) || (s->turn == ARC_TURN_P2);

        p1.dx = iclamp(p1.dx, -1, 1); p1.dy = iclamp(p1.dy, -1, 1);
        p2.dx = iclamp(p2.dx, -1, 1); p2.dy = iclamp(p2.dy, -1, 1);

        /* P2 companion intent: clamped to visible + walkable tiles. */
        if (s->p2 == ARC_COOP_CONTROLLED && p2turn && (p2.dx || p2.dy)) {
            int nx = s->p2x + p2.dx, ny = s->p2y + p2.dy;
            if (step_walkable(w, s->p2x, s->p2y, p2.dx, p2.dy)
                && visible_from(s, w, s->p1x, s->p1y, nx, ny)) {
                s->p2x = nx; s->p2y = ny;
            }
            /* else: blocked at the boundary (held). */
        }

        /* P1 intent with the leash. */
        if (p1turn && (p1.dx || p1.dy)) {
            int nx = s->p1x + p1.dx, ny = s->p1y + p1.dy;
            if (step_walkable(w, s->p1x, s->p1y, p1.dx, p1.dy)) {
                if (s->p2 != ARC_COOP_CONTROLLED) {
                    s->p1x = nx; s->p1y = ny;           /* no active leash */
                } else if (visible_from(s, w, nx, ny, s->p2x, s->p2y)) {
                    s->p1x = nx; s->p1y = ny;           /* companion still visible */
                    s->unreachable = 0;                 /* leash no longer holding */
                } else if (s->mode == ARC_MODE_REALTIME) {
                    int fx, fy;                         /* auto-follow one step */
                    if (arc_coop_plan_step(w, s->p2x, s->p2y, nx, ny, &fx, &fy)
                        && visible_from(s, w, nx, ny, fx, fy)) {
                        s->p1x = nx; s->p1y = ny;       /* companion follows into view */
                        s->p2x = fx; s->p2y = fy;
                        s->unreachable = 0;
                    } else if (arc_coop_plan_step(w, s->p2x, s->p2y, s->p1x, s->p1y, &fx, &fy)
                               && visible_from(s, w, s->p1x, s->p1y, fx, fy)) {
                        /* An obstacle sits between the party at the boundary:
                         * hold P1 and let the companion take one detour step
                         * toward P1 that stays inside P1's CURRENT visibility,
                         * rounding the obstacle over successive ticks until a
                         * follow step opens up (never leaves the leash). */
                        s->p2x = fx; s->p2y = fy;
                        s->unreachable = 0;
                    } else {
                        s->unreachable = 1;             /* leash holds P1: boxed in */
                    }
                }
                /* turn-based: companion moves only on its own turn, so a P1 move
                 * that would break visibility is held at the boundary. */
            }
            /* else: blocked by wall/edge. */
        }

        /* Out-of-range catch-up (join-far / post-transition): the companion
         * steps toward P1 on valid tiles (bounded detour planner), never
         * through walls. It is a companion action, so in turn-based mode it
         * only advances on P2's own turn (finding 3); pause is already handled
         * by the enclosing !paused guard. Control stays suspended until the
         * companion is back in visibility, so the leash invariant holds. */
        if (s->p2 == ARC_COOP_REGROUP && p2turn) {
            int fx, fy;
            if (arc_coop_plan_step(w, s->p2x, s->p2y, s->p1x, s->p1y, &fx, &fy)) {
                s->p2x = fx; s->p2y = fy;
                s->unreachable = 0;
            } else {
                s->unreachable = 1;
            }
            if (visible_from(s, w, s->p1x, s->p1y, s->p2x, s->p2y))
                s->p2 = ARC_COOP_CONTROLLED;
        }
    }
    update_camera(s, w);
}

int arc_coop_in_visibility(const arc_coop_state *s, int x, int y,
                           const arc_coop_world *w)
{
    return visible_from(s, w, s->p1x, s->p1y, x, y);
}

int arc_coop_invariant_ok(const arc_coop_state *s, const arc_coop_world *w)
{
    if (s->p2 != ARC_COOP_CONTROLLED) return 1;
    return visible_from(s, w, s->p1x, s->p1y, s->p2x, s->p2y);
}

arc_coop_cam arc_coop_camera(const arc_coop_state *s, const arc_coop_world *w)
{
    arc_coop_cam c;
    viewport_for(&s->cfg, w, s->p1x, s->p1y, &c.x, &c.y, &c.w, &c.h);
    return c;
}

static void fnv(unsigned long long *h, long long v)
{
    int i;
    for (i = 0; i < 8; i++) {
        *h ^= (unsigned long long)(v & 0xff);
        *h *= 1099511628211ULL;
        v = (long long)((unsigned long long)v >> 8);
    }
}

unsigned long long arc_coop_hash(const arc_coop_state *s)
{
    unsigned long long h = 1469598103934665603ULL;
    fnv(&h, s->p1x); fnv(&h, s->p1y);
    fnv(&h, s->p2x); fnv(&h, s->p2y);
    fnv(&h, s->p2);  fnv(&h, s->slot);
    fnv(&h, s->mode); fnv(&h, s->turn);
    fnv(&h, s->paused); fnv(&h, s->cam_x); fnv(&h, s->cam_y);
    fnv(&h, s->unreachable);
    fnv(&h, (long long)s->tick);
    return h;
}
