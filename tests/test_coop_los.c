/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tests for the SA-13 LOS visibility provider wired into the co-op leash
 * (B-051, docs/spec/los-visibility.md). Synthetic in-memory grids only — no
 * engine, no rendering, no SDL, no game data (§13). Covers:
 *   - the can_see geometry/range contract (§5.2, the §12 worked example);
 *   - LOS blocks visibility behind a wall where the D-040 radius fallback would
 *     not (the point of B-051);
 *   - T-LOS-9: the co-op clamp invariant holds every tick with the LOS hook;
 *   - determinism: a scripted LOS run is byte-identical twice (D-025/D-026). */
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "coop/coop.h"
#include "coop/los.h"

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

/* A base world over the mask (radius fallback) and the LOS world over it. */
static arc_coop_world radius_world(fake_map *m)
{
    arc_coop_world w;
    w.ctx = m; w.walkable = fake_walkable; w.visible = NULL; /* D-040 fallback */
    w.map_w = MW; w.map_h = MH;
    return w;
}
static arc_coop_world los_world(fake_map *m, arc_coop_los *los, int sight)
{
    arc_coop_world base = radius_world(m);
    arc_coop_los_init(los, &base, sight);
    return arc_coop_los_world(los);          /* ctx=los, walkable+visible via LOS */
}

/* ---- the can_see contract (§5.2 / §12) --------------------------------- */
static void test_can_see_range(void)
{
    /* Open lit grid, base range R: visible iff Chebyshev dist <= R, no geometry
     * blocking. (§5.2(1), T-LOS-1.) */
    fake_map m; map_clear(&m);
    arc_coop_los los; arc_coop_world w = los_world(&m, &los, 5);
    void *c = w.ctx;
    int tx, ty, seen;
    for (ty = 0; ty < MH; ty++) {
        for (tx = 0; tx < MW; tx++) {
            int adx = tx - 20, ady = ty - 15;
            int cheb;
            if (adx < 0) adx = -adx;
            if (ady < 0) ady = -ady;
            cheb = adx > ady ? adx : ady;
            seen = arc_coop_los_visible(c, 20, 15, tx, ty);
            EXPECT(seen == (cheb <= 5));
        }
    }
}

static void test_can_see_wall(void)
{
    /* The §12 worked example: a sight-blocking wall down column x=3, y=1..5;
     * observer at (1,3); R large so range never gates (§12/T-LOS-2). */
    fake_map m; map_clear(&m);
    arc_coop_los los; arc_coop_world w = los_world(&m, &los, 10);
    void *c = w.ctx;
    int y;
    for (y = 1; y <= 5; y++) map_wall(&m, 3, y);

    EXPECT(!arc_coop_los_visible(c, 1, 3, 4, 3)); /* line crosses wall (3,3) */
    EXPECT( arc_coop_los_visible(c, 1, 3, 2, 2)); /* open, no blocker */
    EXPECT( arc_coop_los_visible(c, 1, 3, 3, 3)); /* endpoint IS the wall (excluded) */
    EXPECT(!arc_coop_los_visible(c, 1, 3, 6, 7)); /* line crosses (3,5) wall */
    EXPECT(!arc_coop_los_visible(c, 1, 3, 5, 0)); /* line crosses (3,1) wall */
    EXPECT( arc_coop_los_visible(c, 1, 3, 1, 6)); /* straight down west of wall */
}

static void test_endpoint_exclusion(void)
{
    /* A wall on the TARGET tile does not hide it (you see a thing at a wall); a
     * wall on an INTERMEDIATE tile blocks. (§5.2(2), T-LOS-3.) */
    fake_map m; map_clear(&m);
    arc_coop_los los; arc_coop_world w = los_world(&m, &los, 10);
    void *c = w.ctx;

    map_wall(&m, 6, 5);                     /* target tile itself */
    EXPECT(arc_coop_los_visible(c, 5, 5, 6, 5));    /* adjacent, endpoint excluded */

    map_clear(&m);
    map_wall(&m, 6, 5);                     /* intermediate between (5,5) and (7,5) */
    EXPECT(!arc_coop_los_visible(c, 5, 5, 7, 5));
}

/* ---- LOS blocks where the radius fallback would not (the B-051 point) -- */
static void test_los_vs_radius(void)
{
    /* P1 at (20,15); target at (24,15) is Chebyshev 4 (<= 7) AND inside the
     * 15x11 viewport, so the D-040 radius fallback counts it visible. A wall at
     * (22,15) sits on the sightline, so SA-13 LOS must NOT. */
    fake_map m; map_clear(&m);
    map_wall(&m, 22, 15);
    arc_coop_state s;
    arc_coop_init(&s, NULL, 20, 15);

    {   /* radius fallback: sees through the wall */
        arc_coop_world rw = radius_world(&m);
        EXPECT(arc_coop_in_visibility(&s, 24, 15, &rw));
    }
    {   /* SA-13 LOS: the wall occludes */
        arc_coop_los los; arc_coop_world lw = los_world(&m, &los, 0);
        EXPECT(!arc_coop_in_visibility(&s, 24, 15, &lw));
        /* a target on the near side of the wall is still visible under LOS */
        EXPECT(arc_coop_in_visibility(&s, 21, 15, &lw));
    }
}

/* ---- T-LOS-9: co-op clamp invariant with the LOS hook ------------------ */
static void run_rt(arc_coop_state *s, const arc_coop_world *w,
                   arc_coop_move p1, arc_coop_move p2, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        arc_coop_tick(s, p1, p2, w);
        EXPECT(arc_coop_invariant_ok(s, w));
    }
}

static void test_clamp_invariant(void)
{
    arc_coop_move left = { -1, 0 }, right = { 1, 0 }, none = { 0, 0 };

    /* (a) open field, both players pulling apart: companion stays inside the
     * LOS ∩ viewport set every tick. */
    {
        fake_map m; map_clear(&m);
        arc_coop_los los; arc_coop_world w = los_world(&m, &los, 0);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 20, 15);
        arc_coop_join(&s, 0, 22, 15, &w);
        EXPECT(s.p2 == ARC_COOP_CONTROLLED);
        run_rt(&s, &w, left, right, 25);
        EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));
    }

    /* (b) P1 runs away with the companion at the leash boundary (open terrain,
     * no wall on the sightline): the companion auto-follows straight at P1 and
     * never leaves the LOS ∩ viewport set. With no occluder between them the
     * LOS set reduces to range ∩ viewport, so the hold/follow behaviour (D-040)
     * is unchanged by the hook — the invariant holds every tick. */
    {
        fake_map m; map_clear(&m);
        arc_coop_los los; arc_coop_world w = los_world(&m, &los, 0);
        arc_coop_state s;
        int r = ARC_COOP_LEASH_RADIUS_TILES;
        int i, prev;
        arc_coop_init(&s, NULL, 30, 15);
        arc_coop_join(&s, 0, 30 + r, 15, &w);          /* at the eastern boundary */
        EXPECT(s.p2 == ARC_COOP_CONTROLLED);
        prev = s.p1x;
        for (i = 0; i < 20; i++) {
            arc_coop_tick(&s, left, none, &w);
            EXPECT(arc_coop_invariant_ok(&s, &w));
            EXPECT(s.p1x == prev - 1);                 /* P1 advances every tick */
            EXPECT(s.p2y == 15);                       /* companion stays on P1's row */
            prev = s.p1x;
        }
        EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));
    }

    /* (c) blocked path: a full vertical wall between P1 and the companion. Under
     * LOS the companion across the wall is NOT visible, so it never becomes
     * CONTROLLED and the invariant holds (vacuously) while it is boxed in —
     * exactly the wall-occlusion B-051 wires in. */
    {
        fake_map m; map_clear(&m);
        int y;
        arc_coop_los los; arc_coop_world w;
        arc_coop_state s;
        for (y = 0; y < MH; y++) map_wall(&m, 25, y);
        w = los_world(&m, &los, 0);
        arc_coop_init(&s, NULL, 24, 15);
        arc_coop_join(&s, 0, 26, 15, &w);              /* across the wall */
        EXPECT(s.p2 == ARC_COOP_REGROUP);              /* LOS: wall occludes */
        run_rt(&s, &w, left, none, 15);
        EXPECT(s.p2x == 26);                           /* never crossed the wall */
        EXPECT(s.p2 != ARC_COOP_CONTROLLED);
    }

    /* (d) regroup pull on an open map: companion catches up into the LOS set. */
    {
        fake_map m; map_clear(&m);
        arc_coop_los los; arc_coop_world w = los_world(&m, &los, 0);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 5, 15);
        arc_coop_join(&s, 0, 35, 15, &w);              /* far => REGROUP */
        EXPECT(s.p2 == ARC_COOP_REGROUP);
        arc_coop_regroup(&s, &w);
        EXPECT(s.p2 == ARC_COOP_CONTROLLED);
        EXPECT(arc_coop_in_visibility(&s, s.p2x, s.p2y, &w));
    }

    /* (e) map transition moves the whole party together; invariant holds. */
    {
        fake_map m; map_clear(&m);
        arc_coop_los los; arc_coop_world w = los_world(&m, &los, 0);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 5, 5);
        arc_coop_join(&s, 0, 6, 5, &w);
        arc_coop_transition(&s, 30, 25, 31, 25, &w);
        EXPECT(s.p1x == 30 && s.p2x == 31);
        EXPECT(s.p2 == ARC_COOP_CONTROLLED);
        EXPECT(arc_coop_invariant_ok(&s, &w));
    }

    /* (f) `wait here` releases the slot: per T-LOS-9 the clamp applies only
     * while P2-controlled, so assert the slot is RELEASED (not that the
     * companion stays inside the set). */
    {
        fake_map m; map_clear(&m);
        arc_coop_los los; arc_coop_world w = los_world(&m, &los, 0);
        arc_coop_state s;
        arc_coop_init(&s, NULL, 24, 15);
        arc_coop_join(&s, 0, 25, 15, &w);
        arc_coop_wait_here(&s);
        EXPECT(s.p2 == ARC_COOP_SPECTATE && s.slot == -1);
        run_rt(&s, &w, left, none, 10);                /* P1 free, no soft-lock */
        EXPECT(s.p1x == 14);
    }
}

/* ---- determinism ------------------------------------------------------- */
static unsigned long long run_script_los(void)
{
    fake_map m; map_clear(&m);
    arc_coop_los los; arc_coop_world w;
    arc_coop_state s;
    unsigned long long trace = 1469598103934665603ULL;
    int step, y;
    for (y = 10; y < 20; y++) map_wall(&m, 28, y);     /* a wall to occlude + path around */
    w = los_world(&m, &los, 0);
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
        EXPECT(arc_coop_invariant_ok(&s, &w));         /* invariant holds throughout */
        trace ^= arc_coop_hash(&s);
        trace *= 1099511628211ULL;
    }
    return trace;
}

static void test_determinism(void)
{
    unsigned long long a = run_script_los();
    unsigned long long b = run_script_los();
    EXPECT(a == b);                                    /* same script => same trace */
}

/* ---- overflow boundary (codex review of #51) ---------------------------- */
/* Map-scale deltas near INT_MAX must not overflow the line walk's error terms
 * (UBSan in ci-local). A blocker next to the viewer keeps the walk to 1 step. */
static int big_walkable(void *ctx, int x, int y)
{
    (void)ctx;
    return !((x == 1 && y == 0) || (x == 0 && y == 1));
}
static void test_overflow_boundary(void)
{
    arc_coop_world base;
    arc_coop_los los;
    base.ctx = NULL; base.walkable = big_walkable; base.visible = NULL;
    base.map_w = INT_MAX; base.map_h = INT_MAX;
    arc_coop_los_init(&los, &base, INT_MAX);
    EXPECT(arc_coop_los_visible(&los, 0, 0, INT_MAX - 1, 0) == 0); /* x-dominant */
    EXPECT(arc_coop_los_visible(&los, 0, 0, 1, INT_MAX - 1) == 0); /* y-dominant */
    EXPECT(arc_coop_los_visible(&los, 0, 0, 1, 0) == 1);  /* endpoint excluded */
}

int main(void)
{
    test_can_see_range();
    test_can_see_wall();
    test_endpoint_exclusion();
    test_los_vs_radius();
    test_clamp_invariant();
    test_determinism();
    test_overflow_boundary();
    if (!fails) puts("coop_los: OK");
    return fails != 0;
}
