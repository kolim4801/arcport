/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit + scripted tests for the couch co-op leash/camera module (B-040).
 * Uses a fake map behind the arc_coop_world function pointers; no engine,
 * no rendering, no SDL. */
#include <stdio.h>
#include <string.h>
#include "coop/coop.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- fake map ---------------------------------------------------------- */
#define MW 40
#define MH 30
typedef struct { unsigned char wall[MH][MW]; } fake_map;

static int fake_walkable(void *ctx, int x, int y)
{
    const fake_map *m = (const fake_map *)ctx;
    if (x < 0 || y < 0 || x >= MW || y >= MH) return 0;
    return !m->wall[y][x];
}

static void map_clear(fake_map *m) { memset(m, 0, sizeof(*m)); }
static void map_wall(fake_map *m, int x, int y) { m->wall[y][x] = 1; }

static arc_coop_world make_world(fake_map *m)
{
    arc_coop_world w;
    w.ctx = m;
    w.walkable = fake_walkable;
    w.visible = NULL;              /* D-040 Chebyshev-radius fallback */
    w.map_w = MW;
    w.map_h = MH;
    return w;
}

/* run n ticks with fixed intents; assert the invariant on every tick */
static void run_rt(arc_coop_state *s, const arc_coop_world *w,
                   arc_coop_move p1, arc_coop_move p2, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        arc_coop_tick(s, p1, p2, w);
        EXPECT(arc_coop_invariant_ok(s, w));
    }
}

/* ---- tests ------------------------------------------------------------- */
static void test_cfg(void)
{
    arc_coop_cfg c = arc_coop_cfg_default();
    EXPECT(c.leash_radius_tiles == ARC_COOP_LEASH_RADIUS_TILES);
    EXPECT(c.view_w_tiles == ARC_COOP_VIEW_W_TILES);
    EXPECT(c.view_h_tiles == ARC_COOP_VIEW_H_TILES);
}

static void test_join_leave(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 20, 15);
    EXPECT(s.p2 == ARC_COOP_SPECTATE && s.slot == -1);
    EXPECT(arc_coop_invariant_ok(&s, &w));          /* vacuous while spectating */

    arc_coop_join(&s, 0, 22, 15, &w);               /* in range (dist 2 <= 7) */
    EXPECT(s.p2 == ARC_COOP_CONTROLLED && s.slot == 0);
    EXPECT(arc_coop_invariant_ok(&s, &w));

    arc_coop_leave(&s);
    EXPECT(s.p2 == ARC_COOP_SPECTATE && s.slot == -1);
}

static void test_join_snaps_to_walkable(void)
{
    fake_map m;
    memset(&m, 1, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 18, 15);
    m.wall[15][18] = 0;
    m.wall[13][24] = 0;
    m.wall[13][25] = 0;
    m.wall[14][22] = 0;
    m.wall[12][21] = 0;

    arc_coop_join(&s, 0, 24, 15, &w);
    EXPECT(s.p2x == 24 && s.p2y == 13);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED && s.slot == 0);

    arc_coop_join(&s, 0, 30, 15, &w);
    EXPECT(s.p2x == s.p1x && s.p2y == s.p1y);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
}

static void test_boundary_exact(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 20, 15);
    /* exactly at max radius => visible; one further => not. */
    EXPECT(arc_coop_in_visibility(&s, 20 + ARC_COOP_LEASH_RADIUS_TILES, 15, &w));
    EXPECT(!arc_coop_in_visibility(&s, 20 + ARC_COOP_LEASH_RADIUS_TILES + 1, 15, &w));

    /* companion at exactly max; P1 walks away one tile -> would be max+1 -> the
     * companion auto-follows so it never leaves visibility. */
    arc_coop_join(&s, 0, 20 + ARC_COOP_LEASH_RADIUS_TILES, 15, &w);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    int before = s.p2x;
    arc_coop_move left = { -1, 0 }, none = { 0, 0 };
    arc_coop_tick(&s, left, none, &w);              /* P1 steps away from comp */
    EXPECT(arc_coop_invariant_ok(&s, &w));
    EXPECT(s.p1x == 19);                            /* P1 did move */
    EXPECT(s.p2x == before - 1);                    /* companion followed one step */
}

static void test_boundary_clamp_p2(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 20, 15);
    arc_coop_join(&s, 0, 20 + ARC_COOP_LEASH_RADIUS_TILES, 15, &w);  /* at edge */
    arc_coop_move none = { 0, 0 }, right = { 1, 0 };
    arc_coop_tick(&s, none, right, &w);             /* P2 tries to step out */
    EXPECT(arc_coop_invariant_ok(&s, &w));
    EXPECT(s.p2x == 20 + ARC_COOP_LEASH_RADIUS_TILES);  /* clamped: did not move */
}

static void test_diagonal(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    int hh = ARC_COOP_VIEW_H_TILES / 2;              /* vertical half-extent (5) */
    arc_coop_init(&s, NULL, 20, 15);
    /* A diagonal offset that fits BOTH the radius and the on-screen viewport
     * (the radius 7 exceeds the viewport half-height 5, so use hh). */
    EXPECT(arc_coop_in_visibility(&s, 20 + hh, 15 + hh, &w));        /* (25,20) */
    EXPECT(!arc_coop_in_visibility(&s, 20 + hh + 1, 15 + hh + 1, &w)); /* (26,21) off screen */

    arc_coop_join(&s, 0, 20 + hh, 15 + hh, &w);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    arc_coop_move dl = { -1, -1 }, none = { 0, 0 };
    arc_coop_tick(&s, dl, none, &w);                 /* P1 moves diagonally away */
    EXPECT(arc_coop_invariant_ok(&s, &w));
    EXPECT(s.p1x == 19 && s.p1y == 14);
    EXPECT(s.p2x == 20 + hh - 1 && s.p2y == 15 + hh - 1);  /* diagonal follow */
}

static void test_diagonal_corner(void)
{
    fake_map m; map_clear(&m);
    /* Companion boxed in: every neighbour is a wall except the NW diagonal
     * (19,19), whose two intervening cardinals (19,20)+(20,19) are walls. The
     * companion must NOT cut that blocked corner (D-024: never move through a
     * wall) and has no other open tile, so it is genuinely stuck -> no movement
     * and the unreachable hint is raised. (Detour-but-reachable is covered by
     * test_detour_reachable.) */
    map_wall(&m, 20, 19); map_wall(&m, 20, 21);      /* N, S */
    map_wall(&m, 21, 20); map_wall(&m, 19, 20);      /* E, W */
    map_wall(&m, 21, 19); map_wall(&m, 21, 21);      /* NE, SE */
    map_wall(&m, 19, 21);                            /* SW; NW (19,19) left open */
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 10, 10);
    arc_coop_join(&s, 0, 20, 20, &w);                /* cheb 10 > 7 => REGROUP */
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    arc_coop_regroup(&s, &w);                        /* try to pull the party */
    EXPECT(s.p2x == 20 && s.p2y == 20);              /* did not cut the corner */
    EXPECT(s.p2 == ARC_COOP_REGROUP);                /* still not caught up */
    EXPECT(s.unreachable == 1);                      /* no valid step => hint */
}

static void test_detour_reachable(void)
{
    fake_map m; map_clear(&m);
    /* A single blocking tile sits on the direct line between the companion and
     * P1. A plain "step toward P1" is permanently stuck (every candidate is a
     * wall or a blocked corner), but a one-tile detour exists; the bounded
     * planner must route around it and regroup -- reachable, NOT unreachable
     * (finding 2). */
    map_wall(&m, 14, 15);                            /* wall directly west of the companion */
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_move none = { 0, 0 };
    int i;
    arc_coop_init(&s, NULL, 5, 15);
    arc_coop_join(&s, 0, 15, 15, &w);                /* dist 10 > 7 => REGROUP */
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    for (i = 0; i < 60 && s.p2 != ARC_COOP_CONTROLLED; i++) {
        arc_coop_tick(&s, none, none, &w);
        EXPECT(arc_coop_invariant_ok(&s, &w));
        EXPECT(fake_walkable(&m, s.p2x, s.p2y));     /* never stands in a wall */
    }
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);             /* detoured around and caught up */
    EXPECT(s.unreachable == 0);
    EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));
}

static void test_diagonal_corner_direct(void)
{
    /* Direct movement must honour the same corner rule as plan_step: a
     * diagonal step into a walkable tile is rejected when both intervening
     * cardinal tiles are walls (D-024/D-040: never move through a wall). */

    /* P1 intent. P1 at (20,15), the diagonal tile (19,14) is open but the two
     * cardinals (19,15) and (20,14) are walls -> P1 must stay put. */
    {
        fake_map m; map_clear(&m);
        map_wall(&m, 19, 15);                        /* west of P1 */
        map_wall(&m, 20, 14);                        /* north of P1 */
        arc_coop_world w = make_world(&m);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 20, 15);
        arc_coop_join(&s, 0, 21, 15, &w);            /* companion in range */
        arc_coop_move ul = { -1, -1 }, none = { 0, 0 };
        arc_coop_tick(&s, ul, none, &w);
        EXPECT(s.p1x == 20 && s.p1y == 15);          /* corner not cut */
        EXPECT(arc_coop_invariant_ok(&s, &w));
    }

    /* P1 single-blocked cardinal: only the west tile (19,15) is a wall, the
     * north (20,14) is open, yet the NW diagonal (19,14) is still refused
     * because one intervening cardinal is blocked (no corner cut). */
    {
        fake_map m; map_clear(&m);
        map_wall(&m, 19, 15);                        /* only west of P1 */
        arc_coop_world w = make_world(&m);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 20, 15);
        arc_coop_join(&s, 0, 21, 15, &w);
        arc_coop_move ul = { -1, -1 }, none = { 0, 0 };
        arc_coop_tick(&s, ul, none, &w);
        EXPECT(s.p1x == 20 && s.p1y == 15);          /* corner not cut */
        EXPECT(arc_coop_invariant_ok(&s, &w));
    }

    /* Controlled-P2 intent. P2 at (22,15), diagonal (21,14) open but both
     * cardinals (21,15) and (22,14) are walls -> P2 must stay put. */
    {
        fake_map m; map_clear(&m);
        map_wall(&m, 21, 15);                        /* west of P2 */
        map_wall(&m, 22, 14);                        /* north of P2 */
        arc_coop_world w = make_world(&m);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 20, 15);
        arc_coop_join(&s, 0, 22, 15, &w);            /* controlled, dist 2 */
        EXPECT(s.p2 == ARC_COOP_CONTROLLED);
        arc_coop_move none = { 0, 0 }, ul = { -1, -1 };
        arc_coop_tick(&s, none, ul, &w);
        EXPECT(s.p2x == 22 && s.p2y == 15);          /* corner not cut */
        EXPECT(arc_coop_invariant_ok(&s, &w));
    }

    /* P2 single-blocked cardinal: only the west tile (21,15) is a wall; the NW
     * diagonal (21,14) is still refused (one cardinal blocked => no corner cut). */
    {
        fake_map m; map_clear(&m);
        map_wall(&m, 21, 15);                        /* only west of P2 */
        arc_coop_world w = make_world(&m);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 20, 15);
        arc_coop_join(&s, 0, 22, 15, &w);
        EXPECT(s.p2 == ARC_COOP_CONTROLLED);
        arc_coop_move none = { 0, 0 }, ul = { -1, -1 };
        arc_coop_tick(&s, none, ul, &w);
        EXPECT(s.p2x == 22 && s.p2y == 15);          /* corner not cut */
        EXPECT(arc_coop_invariant_ok(&s, &w));
    }
}

static void test_follow_obstacle_boundary(void)
{
    fake_map m; map_clear(&m);
    /* Controlled companion at the leash boundary with a single wall on the
     * direct line between it and P1. Every legal detour step starts with the
     * companion staying at x>=17 (the wall blocks the west cardinal and both
     * west-diagonal corners), which is outside the *proposed* P1 tile's
     * visibility -- so naive auto-follow strands the party and P1 never moves.
     * The leash must instead hold P1 for a tick while the companion rounds the
     * obstacle inside P1's CURRENT visibility, then release P1 (codex finding). */
    map_wall(&m, 16, 15);                            /* between P1 and companion */
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_move left = { -1, 0 }, none = { 0, 0 };
    int i, start;
    arc_coop_init(&s, NULL, 10, 15);
    arc_coop_join(&s, 0, 17, 15, &w);                /* dist 7 => CONTROLLED, at edge */
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    start = s.p1x;
    /* hold P1, press left repeatedly: the party must make progress, not stall. */
    for (i = 0; i < 12; i++) {
        arc_coop_tick(&s, left, none, &w);
        EXPECT(arc_coop_invariant_ok(&s, &w));       /* leash never broken */
        EXPECT(fake_walkable(&m, s.p2x, s.p2y));     /* companion never in a wall */
    }
    EXPECT(s.p1x < start);                            /* P1 advanced (did not stall) */
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);             /* still leashed/controlled */
    EXPECT(s.unreachable == 0);                       /* not a genuine box-in */
    EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));
}

static void test_follow_open_no_drift(void)
{
    fake_map m; map_clear(&m);
    /* Open map, companion at the leash boundary due east of P1. As P1 walks
     * west the auto-follow step must head straight at P1 (not drift off-row via
     * a fixed diagonals-first bias), so P1 keeps moving and the leash never
     * spuriously holds. */
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_move left = { -1, 0 }, none = { 0, 0 };
    int r = ARC_COOP_LEASH_RADIUS_TILES;
    int i, prev;
    arc_coop_init(&s, NULL, 30, 15);
    arc_coop_join(&s, 0, 30 + r, 15, &w);            /* at the eastern edge */
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    prev = s.p1x;
    for (i = 0; i < 25; i++) {
        arc_coop_tick(&s, left, none, &w);
        EXPECT(arc_coop_invariant_ok(&s, &w));
        EXPECT(s.p1x == prev - 1);                    /* P1 advances every tick */
        EXPECT(s.p2y == 15);                          /* companion stays on P1's row */
        EXPECT(s.unreachable == 0);                   /* leash never spuriously holds */
        prev = s.p1x;
    }
}

static void test_both_apart(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 20, 15);
    arc_coop_join(&s, 0, 23, 15, &w);
    arc_coop_move left = { -1, 0 }, right = { 1, 0 };
    /* P1 pulls left, P2 pushes right every tick: the leash must keep the
     * companion inside visibility on every tick. */
    run_rt(&s, &w, left, right, 25);
    EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));
}

static void test_join_far(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 5, 15);
    arc_coop_join(&s, 0, 35, 15, &w);               /* far: dist 30 */
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    EXPECT(arc_coop_invariant_ok(&s, &w));          /* vacuous while regrouping */
    arc_coop_move none = { 0, 0 };
    int prev = 1 << 30, i;
    for (i = 0; i < 40 && s.p2 != ARC_COOP_CONTROLLED; i++) {
        arc_coop_tick(&s, none, none, &w);
        EXPECT(arc_coop_invariant_ok(&s, &w));
        int d = s.p2x - s.p1x;                       /* companion approaches P1 */
        EXPECT(d < prev);
        prev = d;
    }
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);            /* caught up, leash active */
    EXPECT(arc_coop_invariant_ok(&s, &w));
}

/* Large-distance regression (codex findings3): on a very wide map a far-away
 * join makes the planner's goal delta ~50000, so the squared direction scores
 * (dx*dx+dy*dy) overflow signed int unless widened to int64_t. Built against a
 * NULL-walkable world (every in-bounds tile open) so no huge wall array is
 * needed; run under UBSan this traps on the pre-fix signed overflow. */
static void test_large_distance(void)
{
    arc_coop_world w;
    arc_coop_state s;
    arc_coop_move none = { 0, 0 };
    int prev, i;
    w.ctx = NULL;
    w.walkable = NULL;                              /* all in-bounds tiles walkable */
    w.visible = NULL;                               /* D-040 Chebyshev fallback */
    w.map_w = 50002; w.map_h = 30;
    arc_coop_init(&s, NULL, 0, 15);
    arc_coop_join(&s, 0, 50000, 15, &w);            /* far across a wide map */
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    prev = s.p2x - s.p1x;
    for (i = 0; i < 64 && s.p2 != ARC_COOP_CONTROLLED; i++) {
        int d;
        arc_coop_tick(&s, none, none, &w);          /* exercises plan_step scores */
        EXPECT(arc_coop_invariant_ok(&s, &w));
        d = s.p2x - s.p1x;                          /* companion approaches P1 */
        EXPECT(d < prev);
        EXPECT(s.p2x >= 0 && s.p2x < w.map_w);
        prev = d;
    }
    /* Also drive the bounded regroup pull loop at long range. */
    arc_coop_regroup(&s, &w);
    EXPECT(s.p2x - s.p1x <= prev);
}

/* Wide-map tile-key regression (codex findings4): on a map wide enough that
 * y*map_w exceeds 32 bits, truncating the planner's visited key to int aliases
 * tiles whose rows differ by 2^32/map_w. map_w = 2^30 makes rows 4 apart
 * collide, so the visited set wrongly marks un-visited detour tiles as seen and
 * the catch-up BFS prunes the only route around a one-column wall -- the
 * companion stalls forever. With int64_t visited keys (and k1) there is no
 * alias, so the detour around the wall at x=19, y=13..17 is found and the
 * companion catches up. Walkability is a predicate, so the 2^30-wide map costs
 * no memory. map_w*map_h = 2^30*30 is far below ARC_COOP_MAP_MAX_TILES. */
static int wide_wall(void *ctx, int x, int y)
{
    (void)ctx;
    if (x == 19 && y >= 13 && y <= 17) return 0;   /* blocking column segment */
    return 1;                                       /* bounds handled by in_bounds */
}
static void test_wide_map_key(void)
{
    arc_coop_world w;
    arc_coop_state s;
    arc_coop_move none = { 0, 0 };
    int i;
    w.ctx = NULL;
    w.walkable = wide_wall;
    w.visible = NULL;                               /* D-040 Chebyshev fallback */
    w.map_w = 1073741824;                           /* 2^30: rows 4 apart alias as int */
    w.map_h = 30;
    EXPECT(arc_coop_map_valid(&w));                 /* valid: 2^30*30 << cap */
    arc_coop_init(&s, NULL, 10, 15);
    arc_coop_join(&s, 0, 20, 15, &w);               /* dist 10 > leash => REGROUP */
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    for (i = 0; i < 80 && s.p2 != ARC_COOP_CONTROLLED; i++) {
        arc_coop_tick(&s, none, none, &w);
        EXPECT(arc_coop_invariant_ok(&s, &w));
        EXPECT(!(s.p2x == 19 && s.p2y >= 13 && s.p2y <= 17));  /* never in the wall */
        EXPECT(s.p2x >= 0 && s.p2x < w.map_w);
    }
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);            /* detour found, caught up */
    EXPECT(s.unreachable == 0);
}

/* Map-dimension validation (findings4): reject non-positive dimensions and any
 * tile count beyond the documented maximum, and prove a rejected map makes the
 * sim a safe no-op instead of overflowing tile arithmetic. */
static void test_map_dim_validation(void)
{
    arc_coop_world w;
    arc_coop_state s;
    arc_coop_move right = { 1, 0 }, none = { 0, 0 };
    w.ctx = NULL; w.walkable = NULL; w.visible = NULL;
    w.map_w = 40; w.map_h = 30;
    EXPECT(arc_coop_map_valid(&w));
    EXPECT(!arc_coop_map_valid(NULL));
    w.map_w = 0;   EXPECT(!arc_coop_map_valid(&w));
    w.map_w = -3;  EXPECT(!arc_coop_map_valid(&w));
    w.map_w = 40;  w.map_h = 0;  EXPECT(!arc_coop_map_valid(&w));
    w.map_h = -1;  EXPECT(!arc_coop_map_valid(&w));
    /* Two near-INT_MAX dimensions: tile count far beyond the cap => rejected,
     * which is exactly the combination that would overflow map_w^2 + map_h^2. */
    w.map_w = 2000000000; w.map_h = 2000000000;
    EXPECT(!arc_coop_map_valid(&w));
    /* The rejected map must drive the sim without indexing/overflowing: nothing
     * is in bounds, so no one moves and the invariant holds vacuously. */
    arc_coop_init(&s, NULL, 0, 0);
    arc_coop_join(&s, 0, 5, 5, &w);
    EXPECT(s.p2 != ARC_COOP_CONTROLLED);            /* can't be controlled on no map */
    arc_coop_tick(&s, right, none, &w);
    EXPECT(s.p1x == 0 && s.p1y == 0);               /* held: no walkable tile */
    EXPECT(arc_coop_invariant_ok(&s, &w));
}

static void test_blocked_path(void)
{
    fake_map m; map_clear(&m);
    /* vertical wall at x=25 for all y; P1 west of it, companion east and boxed. */
    int y; for (y = 0; y < MH; y++) map_wall(&m, 25, y);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 24, 15);
    arc_coop_join(&s, 0, 26, 15, &w);               /* across the wall, dist 2 visible */
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    arc_coop_move left = { -1, 0 }, none = { 0, 0 };
    /* P1 walks west away from the walled-in companion. The companion cannot
     * follow through the wall, so once the gap would exceed the leash radius P1
     * is held at the boundary; the invariant holds on every tick. */
    int r = ARC_COOP_LEASH_RADIUS_TILES;
    run_rt(&s, &w, left, none, 15);
    EXPECT(s.p1x == 26 - r);                          /* held at boundary (dist == r) */
    EXPECT(s.p2x == 26);                              /* companion never crossed wall */
    EXPECT(s.unreachable == 1);                       /* hint raised */
}

static void test_unreachable_cleared(void)
{
    fake_map m; map_clear(&m);
    /* same walled layout as test_blocked_path */
    int y; for (y = 0; y < MH; y++) map_wall(&m, 25, y);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    int r = ARC_COOP_LEASH_RADIUS_TILES;
    arc_coop_init(&s, NULL, 24, 15);
    arc_coop_join(&s, 0, 26, 15, &w);
    arc_coop_move left = { -1, 0 }, right = { 1, 0 }, none = { 0, 0 };
    run_rt(&s, &w, left, none, 15);
    EXPECT(s.p1x == 26 - r);                          /* held at the boundary */
    EXPECT(s.unreachable == 1);                       /* hint raised while held */
    /* P1 steps back toward the companion; visibility is regained so the leash
     * is no longer holding anyone and the hint must clear. */
    arc_coop_tick(&s, right, none, &w);
    EXPECT(arc_coop_invariant_ok(&s, &w));
    EXPECT(s.p1x == 26 - r + 1);                      /* P1 moved back inside */
    EXPECT(s.unreachable == 0);                       /* hint cleared */
}

static void test_wait_here(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 24, 15);
    arc_coop_join(&s, 0, 25, 15, &w);
    arc_coop_wait_here(&s);                          /* release the slot */
    EXPECT(s.p2 == ARC_COOP_SPECTATE && s.slot == -1);
    /* with no leash, P1 may walk off freely without a soft-lock */
    arc_coop_move left = { -1, 0 }, none = { 0, 0 };
    run_rt(&s, &w, left, none, 10);
    EXPECT(s.p1x == 14);
}

static void test_regroup(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 5, 15);
    arc_coop_join(&s, 0, 35, 15, &w);               /* far => REGROUP */
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    arc_coop_regroup(&s, &w);                        /* pull the party */
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));
}

static void test_regroup_unsticks_controlled_companion(void)
{
    fake_map m; map_clear(&m);
    for (int y = 0; y < MH; y++) map_wall(&m, 25, y);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_move left = { -1, 0 }, none = { 0, 0 };
    arc_coop_init(&s, NULL, 26 - ARC_COOP_LEASH_RADIUS_TILES, 15);
    arc_coop_join(&s, 0, 26, 15, &w);
    arc_coop_tick(&s, left, none, &w);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED && s.unreachable);

    arc_coop_regroup(&s, &w);
    EXPECT(s.p2x == 26 && s.p2y == 15 && s.unreachable);

    m.wall[15][25] = 0;
    arc_coop_regroup(&s, &w);
    EXPECT(s.p2x == s.p1x + 2 && s.p2y == s.p1y);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED && !s.unreachable);
}

static void test_transition(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 5, 5);
    arc_coop_join(&s, 0, 6, 5, &w);
    /* whole party relocated together by the game */
    arc_coop_transition(&s, 30, 25, 31, 25, &w);
    EXPECT(s.p1x == 30 && s.p1y == 25 && s.p2x == 31 && s.p2y == 25);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    EXPECT(arc_coop_invariant_ok(&s, &w));
}

static void test_camera_clamp(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_cam c;
    int vw = ARC_COOP_VIEW_W_TILES, vh = ARC_COOP_VIEW_H_TILES;

    /* top-left corner: camera pinned to (0,0) */
    arc_coop_init(&s, NULL, 0, 0);
    arc_coop_move none = { 0, 0 };
    arc_coop_tick(&s, none, none, &w);
    c = arc_coop_camera(&s, &w);
    EXPECT(c.x == 0 && c.y == 0 && c.w == vw && c.h == vh);

    /* bottom-right corner: camera clamped to map edge */
    arc_coop_init(&s, NULL, MW - 1, MH - 1);
    arc_coop_tick(&s, none, none, &w);
    c = arc_coop_camera(&s, &w);
    EXPECT(c.x == MW - vw && c.y == MH - vh);

    /* centre: P1 centred in the viewport */
    arc_coop_init(&s, NULL, 20, 15);
    arc_coop_tick(&s, none, none, &w);
    c = arc_coop_camera(&s, &w);
    EXPECT(c.x == 20 - vw / 2 && c.y == 15 - vh / 2);
}

static void test_break(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 20, 15);
    arc_coop_join(&s, 0, 21, 15, &w);
    arc_coop_set_break(&s, 1);
    arc_coop_move left = { -1, 0 }, none = { 0, 0 };
    int p1x0 = s.p1x;
    arc_coop_tick(&s, left, none, &w);
    EXPECT(s.p1x == p1x0);                           /* paused: no movement */
    arc_coop_set_break(&s, 0);
    arc_coop_tick(&s, left, none, &w);
    EXPECT(s.p1x == p1x0 - 1);                        /* resumed */
}

static void test_turn_based(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 20, 15);
    arc_coop_join(&s, 0, 22, 15, &w);
    arc_coop_set_mode(&s, ARC_MODE_TURNBASED);
    EXPECT(s.turn == ARC_TURN_P1);

    arc_coop_move left = { -1, 0 }, right = { 1, 0 }, none = { 0, 0 };
    int p2x0 = s.p2x;
    arc_coop_tick(&s, none, right, &w);              /* P2 intent ignored on P1 turn */
    EXPECT(s.p2x == p2x0);

    int p1x0 = s.p1x;
    arc_coop_end_turn(&s);
    EXPECT(s.turn == ARC_TURN_P2);
    arc_coop_tick(&s, left, none, &w);               /* P1 intent ignored on P2 turn */
    EXPECT(s.p1x == p1x0);

    /* leash still holds in TB: companion at the edge, P1's turn, P1 walks away
     * -> no auto-follow on P1's turn, so P1 is held at the boundary. */
    arc_coop_init(&s, NULL, 20, 15);
    arc_coop_join(&s, 0, 20 + ARC_COOP_LEASH_RADIUS_TILES, 15, &w);
    arc_coop_set_mode(&s, ARC_MODE_TURNBASED);       /* turn = P1 */
    p1x0 = s.p1x;
    arc_coop_tick(&s, left, none, &w);               /* would push comp to max+1 */
    EXPECT(arc_coop_invariant_ok(&s, &w));
    EXPECT(s.p1x == p1x0);                            /* held */
}

static void test_visibility_viewport(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_cam c;
    int r  = ARC_COOP_LEASH_RADIUS_TILES;            /* 7 */
    int hh = ARC_COOP_VIEW_H_TILES / 2;              /* 5 */

    /* Centre of the map, camera unclamped. Horizontally the radius binds
     * (half-width 7 == radius); vertically the viewport binds (half-height 5 <
     * radius 7), so a tile within radius can still be off the top/bottom
     * (finding 1). */
    arc_coop_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_in_visibility(&s, 20 + r, 15, &w));          /* on screen, cheb 7 */
    EXPECT(!arc_coop_in_visibility(&s, 20 + r + 1, 15, &w));      /* out of range */
    EXPECT(arc_coop_in_visibility(&s, 20, 15 + hh, &w));         /* (20,20) last visible row */
    EXPECT(!arc_coop_in_visibility(&s, 20, 15 + hh + 1, &w));     /* (20,21) in range, off screen */

    /* Map edge: near the bottom the camera clamps, so the viewport shifts up
     * and a tile ABOVE P1 that is within radius falls off the top of screen. */
    arc_coop_init(&s, NULL, 20, 25);
    c = arc_coop_camera(&s, &w);
    EXPECT(c.y == MH - ARC_COOP_VIEW_H_TILES);                    /* clamped to bottom */
    EXPECT(arc_coop_in_visibility(&s, 20, 19, &w));             /* top visible row */
    EXPECT(!arc_coop_in_visibility(&s, 20, 18, &w));            /* cheb 7 but above screen */
}

static void test_turnbased_catchup(void)
{
    fake_map m; map_clear(&m);
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    arc_coop_move none = { 0, 0 };
    int p2x0;

    /* join-far during turn-based play, on P1's turn: the companion must NOT
     * catch up on P1's turn and only advances on its own turn (finding 3). */
    arc_coop_init(&s, NULL, 5, 15);
    arc_coop_set_mode(&s, ARC_MODE_TURNBASED);       /* turn = P1 */
    arc_coop_join(&s, 0, 35, 15, &w);                /* far => REGROUP */
    EXPECT(s.p2 == ARC_COOP_REGROUP && s.turn == ARC_TURN_P1);
    p2x0 = s.p2x;
    arc_coop_tick(&s, none, none, &w);               /* P1's turn: companion frozen */
    EXPECT(s.p2x == p2x0);
    arc_coop_end_turn(&s);
    EXPECT(s.turn == ARC_TURN_P2);
    arc_coop_tick(&s, none, none, &w);               /* P2's turn: catches up one step */
    EXPECT(s.p2x == p2x0 - 1);

    /* explicit regroup on P1's turn must not walk the companion either; on
     * P2's turn it may pull the party in. */
    arc_coop_init(&s, NULL, 5, 15);
    arc_coop_set_mode(&s, ARC_MODE_TURNBASED);       /* turn = P1 */
    arc_coop_join(&s, 0, 35, 15, &w);
    p2x0 = s.p2x;
    arc_coop_regroup(&s, &w);                        /* P1's turn: no companion move */
    EXPECT(s.p2x == p2x0);
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    arc_coop_end_turn(&s);
    arc_coop_regroup(&s, &w);                        /* P2's turn: pull in */
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);
    EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));

    /* post-transition in turn-based: the party is relocated far apart => the
     * companion regroups, frozen on P1's turn, advancing on its own turn. */
    arc_coop_init(&s, NULL, 5, 5);
    arc_coop_set_mode(&s, ARC_MODE_TURNBASED);       /* turn = P1 */
    arc_coop_join(&s, 0, 6, 5, &w);                  /* in range */
    arc_coop_transition(&s, 5, 15, 35, 15, &w);      /* split far apart */
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    p2x0 = s.p2x;
    arc_coop_tick(&s, none, none, &w);               /* P1's turn: frozen */
    EXPECT(s.p2x == p2x0);
    arc_coop_end_turn(&s);
    arc_coop_tick(&s, none, none, &w);               /* P2's turn: catches up */
    EXPECT(s.p2x == p2x0 - 1);
}

/* Scripted determinism: a mixed sequence of ticks + commands, hashed each tick.
 * Same script => identical trace hash (D-025/D-026). */
static unsigned long long run_script(void)
{
    fake_map m; map_clear(&m);
    int y; for (y = 10; y < 20; y++) map_wall(&m, 28, y);   /* a wall to path around */
    arc_coop_world w = make_world(&m);
    arc_coop_state s;
    unsigned long long trace = 1469598103934665603ULL;
    int step;
    arc_coop_init(&s, NULL, 10, 15);
    arc_coop_join(&s, 0, 12, 15, &w);
    for (step = 0; step < 200; step++) {
        arc_coop_move p1, p2;
        p1.dx = (step % 7 < 4) ? 1 : -1;
        p1.dy = (step % 5 < 2) ? 1 : -1;
        p2.dx = (step % 3) - 1;
        p2.dy = (step % 4) - 1;
        if (step == 40)  arc_coop_set_break(&s, 1);
        if (step == 45)  arc_coop_set_break(&s, 0);
        if (step == 70)  arc_coop_set_mode(&s, ARC_MODE_TURNBASED);
        if (step == 90)  arc_coop_end_turn(&s);
        if (step == 110) arc_coop_set_mode(&s, ARC_MODE_REALTIME);
        if (step == 130) arc_coop_regroup(&s, &w);
        if (step == 150) arc_coop_transition(&s, 20, 15, 21, 15, &w);
        arc_coop_tick(&s, p1, p2, &w);
        /* fold per-tick state into one trace hash */
        trace ^= arc_coop_hash(&s);
        trace *= 1099511628211ULL;
    }
    return trace;
}

static void test_determinism(void)
{
    unsigned long long a = run_script();
    unsigned long long b = run_script();
    EXPECT(a == b);                                  /* same script => same trace */
}

int main(void)
{
    test_cfg();
    test_join_leave();
    test_join_snaps_to_walkable();
    test_boundary_exact();
    test_boundary_clamp_p2();
    test_diagonal();
    test_diagonal_corner();
    test_detour_reachable();
    test_diagonal_corner_direct();
    test_follow_obstacle_boundary();
    test_follow_open_no_drift();
    test_both_apart();
    test_join_far();
    test_large_distance();
    test_wide_map_key();
    test_map_dim_validation();
    test_blocked_path();
    test_unreachable_cleared();
    test_wait_here();
    test_regroup();
    test_regroup_unsticks_controlled_companion();
    test_transition();
    test_camera_clamp();
    test_visibility_viewport();
    test_break();
    test_turn_based();
    test_turnbased_catchup();
    test_determinism();
    if (!fails) puts("coop: OK");
    return fails != 0;
}
