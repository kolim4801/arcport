/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include "core/clock.h"
#include "core/scene.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint64_t v; } src_t;
static uint64_t src_now(void *u) { return ((src_t *)u)->v; }

int main(void)
{
    src_t s = { 1000 };
    arc_clock c;
    arc_clock_init(&c, src_now, &s, 10);
    EXPECT(arc_clock_sim_ms(&c) == 0 && arc_clock_ticks(&c) == 0);
    EXPECT(c.base_ms == 1000);

    /* No tick until a full tick_ms has elapsed. */
    s.v = 1009; EXPECT(arc_clock_advance(&c) == 0);
    EXPECT(arc_clock_sim_ms(&c) == 0);
    s.v = 1010; EXPECT(arc_clock_advance(&c) == 1);
    EXPECT(arc_clock_sim_ms(&c) == 10 && arc_clock_ticks(&c) == 1);

    /* 25 ms more -> 2 whole ticks, 5 ms carried. */
    s.v = 1035; EXPECT(arc_clock_advance(&c) == 2);
    EXPECT(arc_clock_sim_ms(&c) == 30 && arc_clock_ticks(&c) == 3);

    /* A backwards reading contributes nothing (no rewind). */
    s.v = 1030; EXPECT(arc_clock_advance(&c) == 0);
    EXPECT(arc_clock_sim_ms(&c) == 30 && arc_clock_ticks(&c) == 3);

    /* A large jump folds into many ticks, carried remainder preserved (5 ms). */
    s.v = 2035; EXPECT(arc_clock_advance(&c) == 100);
    EXPECT(arc_clock_sim_ms(&c) == 1030 && arc_clock_ticks(&c) == 103);

    /* Bounded catch-up (B-056): advance_capped never runs more than max_ticks
     * and drops the backlog so a slow present cannot slow the sim. */
    src_t cs = { 1000 };
    arc_clock cc;
    arc_clock_init(&cc, src_now, &cs, 10);
    /* 1000 ms of backlog (100 ticks) capped to 8: 8 run, 92 + remainder dropped. */
    cs.v = 2000;
    EXPECT(arc_clock_advance_capped(&cc, 8) == 8);
    EXPECT(arc_clock_ticks(&cc) == 8 && arc_clock_sim_ms(&cc) == 80);
    EXPECT(cc.accum_ms == 0);                       /* surplus discarded, not carried */
    /* No lingering backlog: a fresh 50 ms yields exactly 5 ticks. */
    cs.v = 2050;
    EXPECT(arc_clock_advance_capped(&cc, 8) == 5);
    EXPECT(arc_clock_ticks(&cc) == 13);
    /* Under the cap it behaves like advance: 25 ms -> 2 ticks, 5 ms carried. */
    cs.v = 2075;
    EXPECT(arc_clock_advance_capped(&cc, 8) == 2);
    EXPECT(cc.accum_ms == 5 && arc_clock_ticks(&cc) == 15);
    /* max_ticks 0 means no cap (== arc_clock_advance). */
    cs.v = 3075;
    EXPECT(arc_clock_advance_capped(&cc, 0) == 100);
    EXPECT(arc_clock_ticks(&cc) == 115);

    /* tick_ms 0 falls back to the default. */
    arc_clock d;
    s.v = 0;
    arc_clock_init(&d, src_now, &s, 0);
    EXPECT(d.tick_ms == ARC_LOGIC_TICK_MS);

    /* Frame deadlines are derived from the index (no drift), integer math. */
    EXPECT(arc_clock_frame_deadline(1000, 0, 60) == 1000);
    EXPECT(arc_clock_frame_deadline(1000, 1, 60) == 1016);  /* 1000/60 = 16 */
    EXPECT(arc_clock_frame_deadline(1000, 60, 60) == 2000); /* exactly 1 s */
    EXPECT(arc_clock_frame_deadline(500, 10, 0) == 500);    /* hz 0 guarded */

    /* Scene checksum is deterministic per frame and changes across frames. */
    int w = 64, h = 48;
    uint32_t *a = malloc((size_t)w * h * 4), *b = malloc((size_t)w * h * 4);
    arc_scene_render(a, w, h, 7);
    arc_scene_render(b, w, h, 7);
    EXPECT(arc_scene_checksum(a, w, h) == arc_scene_checksum(b, w, h));
    arc_scene_render(b, w, h, 8);
    EXPECT(arc_scene_checksum(a, w, h) != arc_scene_checksum(b, w, h));
    free(a); free(b);

    if (!fails) puts("clock: OK");
    return fails != 0;
}
