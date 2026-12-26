/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "input/touch.h"
static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static arc_action buf[64];
static arc_action_queue q;

static void reset(void) { arc_action_queue_init(&q, buf, 64); }
static int cnt(uint8_t t) { int n = 0; for (int i = 0; i < q.len; i++) if (q.buf[i].type == t) n++; return n; }

static arc_input_event tev(int phase, int id, int x, int y, uint32_t t)
{
    arc_input_event e = {0};
    e.type = ARC_EV_TOUCH; e.code = (uint16_t)phase; e.value = id;
    e.x = x; e.y = y; e.t_ms = t;
    return e;
}

int main(void)
{
    /* tap = left click (quick, no move, within hold window) */
    {
        arc_touch s; arc_touch_init(&s, ARC_P1, 960, 600);
        reset();
        arc_input_event d = tev(ARC_TOUCH_DOWN, 1, 100, 100, 0); arc_touch_feed(&s, &d, &q);
        arc_touch_update(&s, 50, &q);
        arc_input_event u = tev(ARC_TOUCH_UP, 1, 100, 100, 50); arc_touch_feed(&s, &u, &q);
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1 && cnt(ARC_ACT_PRIMARY_UP) == 1);
        EXPECT(cnt(ARC_ACT_DRAG_BEGIN) == 0 && cnt(ARC_ACT_SECONDARY_DOWN) == 0);
    }

    /* hold (>=0.2s) then move = drag */
    {
        arc_touch s; arc_touch_init(&s, ARC_P1, 960, 600);
        reset();
        arc_input_event d = tev(ARC_TOUCH_DOWN, 1, 100, 100, 0); arc_touch_feed(&s, &d, &q);
        arc_touch_update(&s, 100, &q); /* not yet */
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 0);
        arc_touch_update(&s, 250, &q); /* hold threshold crossed -> press */
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1);
        arc_input_event m = tev(ARC_TOUCH_MOVE, 1, 140, 130, 260); arc_touch_feed(&s, &m, &q);
        EXPECT(cnt(ARC_ACT_DRAG_BEGIN) == 1);
        arc_input_event u = tev(ARC_TOUCH_UP, 1, 140, 130, 300); arc_touch_feed(&s, &u, &q);
        EXPECT(cnt(ARC_ACT_DRAG_END) == 1);
    }

    /* quick move before hold = immediate drag (not a tap) */
    {
        arc_touch s; arc_touch_init(&s, ARC_P1, 960, 600);
        reset();
        arc_input_event d = tev(ARC_TOUCH_DOWN, 1, 100, 100, 0); arc_touch_feed(&s, &d, &q);
        arc_input_event m = tev(ARC_TOUCH_MOVE, 1, 140, 100, 20); arc_touch_feed(&s, &m, &q);
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1 && cnt(ARC_ACT_DRAG_BEGIN) == 1);
        arc_input_event u = tev(ARC_TOUCH_UP, 1, 140, 100, 40); arc_touch_feed(&s, &u, &q);
        EXPECT(cnt(ARC_ACT_DRAG_END) == 1 && cnt(ARC_ACT_PRIMARY_UP) == 0);
    }

    /* two-finger tap (second finger within window) = right click */
    {
        arc_touch s; arc_touch_init(&s, ARC_P1, 960, 600);
        reset();
        arc_input_event d0 = tev(ARC_TOUCH_DOWN, 1, 100, 100, 0); arc_touch_feed(&s, &d0, &q);
        arc_input_event d1 = tev(ARC_TOUCH_DOWN, 2, 120, 110, 100); arc_touch_feed(&s, &d1, &q);
        arc_input_event u0 = tev(ARC_TOUCH_UP, 1, 100, 100, 150); arc_touch_feed(&s, &u0, &q);
        EXPECT(cnt(ARC_ACT_SECONDARY_DOWN) == 1 && cnt(ARC_ACT_SECONDARY_UP) == 1);
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 0);
        /* the trailing finger's lift is ignored (no extra actions) */
        reset();
        arc_input_event u1 = tev(ARC_TOUCH_UP, 2, 120, 110, 160); arc_touch_feed(&s, &u1, &q);
        EXPECT(q.len == 0);
    }

    /* second finger after the window -> NOT a two-finger right click */
    {
        arc_touch s; arc_touch_init(&s, ARC_P1, 960, 600);
        reset();
        arc_input_event d0 = tev(ARC_TOUCH_DOWN, 1, 100, 100, 0); arc_touch_feed(&s, &d0, &q);
        arc_input_event d1 = tev(ARC_TOUCH_DOWN, 2, 120, 110, 400); arc_touch_feed(&s, &d1, &q); /* > 330 */
        EXPECT(cnt(ARC_ACT_SECONDARY_DOWN) == 0);
    }

    /* once the per-tick update() arms the hold press (at hold_ms), the two-finger
       window is closed even though two_finger_ms (330) has not elapsed: the armed
       primary press cannot be retracted. Effective window = min(hold_ms, two_finger_ms). */
    {
        arc_touch s; arc_touch_init(&s, ARC_P1, 960, 600);
        reset();
        arc_input_event d0 = tev(ARC_TOUCH_DOWN, 1, 100, 100, 0); arc_touch_feed(&s, &d0, &q);
        arc_touch_update(&s, 250, &q); /* hold threshold (200) crossed -> press armed */
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1);
        arc_input_event d1 = tev(ARC_TOUCH_DOWN, 2, 120, 110, 300); arc_touch_feed(&s, &d1, &q); /* <330 but pressed */
        EXPECT(cnt(ARC_ACT_SECONDARY_DOWN) == 0); /* not recognised: press already committed */
        EXPECT(s.two_finger == 0);
    }

    /* queue overflow: edge actions survive by superseding a trailing motion; a
       motion action that overflows is simply dropped; `dropped` counts both. */
    {
        arc_action small[2];
        arc_action_queue sq; arc_action_queue_init(&sq, small, 2);
        arc_action cur = { ARC_ACT_CURSOR, ARC_P1, 0, 1, 1 };
        arc_action_push(&sq, cur);
        arc_action_push(&sq, cur);                 /* full: [CURSOR, CURSOR] */
        EXPECT(sq.len == 2 && sq.dropped == 0);
        arc_action up = { ARC_ACT_PRIMARY_UP, ARC_P1, 0, 2, 2 };
        arc_action_push(&sq, up);                  /* full + edge -> overwrite trailing motion */
        EXPECT(sq.dropped == 1 && sq.len == 2 && sq.buf[1].type == ARC_ACT_PRIMARY_UP);
        arc_action cur2 = { ARC_ACT_CURSOR, ARC_P1, 0, 3, 3 };
        arc_action_push(&sq, cur2);                /* full + motion -> just dropped */
        EXPECT(sq.dropped == 2 && sq.buf[1].type == ARC_ACT_PRIMARY_UP);
        arc_action up2 = { ARC_ACT_SECONDARY_UP, ARC_P1, 0, 4, 4 };
        arc_action_push(&sq, up2);                 /* edge when no trailing motion -> dropped, not clobbering an edge */
        EXPECT(sq.dropped == 3 && sq.buf[1].type == ARC_ACT_PRIMARY_UP);
    }

    /* arc_action_push_pair is atomic: a press/release pair is queued together or
       dropped together, so overflow can never strand a down without its up. */
    {
        arc_action two[2];
        arc_action_queue pq; arc_action_queue_init(&pq, two, 2);
        arc_action down = { ARC_ACT_PRIMARY_DOWN, ARC_P1, 0, 1, 1 };
        arc_action up   = { ARC_ACT_PRIMARY_UP,   ARC_P1, 0, 1, 1 };
        arc_action_push_pair(&pq, down, up);          /* empty: both land */
        EXPECT(pq.len == 2 && pq.dropped == 0);
        EXPECT(pq.buf[0].type == ARC_ACT_PRIMARY_DOWN && pq.buf[1].type == ARC_ACT_PRIMARY_UP);
        arc_action_push_pair(&pq, down, up);          /* full of edges, no motion -> both dropped */
        EXPECT(pq.len == 2 && pq.dropped == 2);
        EXPECT(pq.buf[0].type == ARC_ACT_PRIMARY_DOWN && pq.buf[1].type == ARC_ACT_PRIMARY_UP);
    }

    /* a pair evicts trailing motion to make room, but only enough for the whole pair */
    {
        arc_action three[3];
        arc_action_queue pq; arc_action_queue_init(&pq, three, 3);
        arc_action edge = { ARC_ACT_PRIMARY_UP, ARC_P1, 0, 0, 0 };
        arc_action cur  = { ARC_ACT_CURSOR, ARC_P1, 0, 5, 5 };
        arc_action_push(&pq, edge);
        arc_action_push(&pq, cur);                    /* [UP, CURSOR] */
        arc_action d = { ARC_ACT_SECONDARY_DOWN, ARC_P1, 0, 2, 2 };
        arc_action u = { ARC_ACT_SECONDARY_UP,   ARC_P1, 0, 2, 2 };
        arc_action_push_pair(&pq, d, u);              /* evict the 1 trailing CURSOR to fit */
        EXPECT(pq.len == 3 && pq.dropped == 1);
        EXPECT(pq.buf[0].type == ARC_ACT_PRIMARY_UP);
        EXPECT(pq.buf[1].type == ARC_ACT_SECONDARY_DOWN && pq.buf[2].type == ARC_ACT_SECONDARY_UP);
    }

    /* end-to-end: a tap into a queue with no room for the pair drops BOTH edges
       (never a lone PRIMARY_DOWN). Before the atomic pair push this stuck a button. */
    {
        arc_touch s; arc_touch_init(&s, ARC_P1, 960, 600);
        arc_action one[1];
        arc_action_queue sq; arc_action_queue_init(&sq, one, 1);
        arc_input_event d = tev(ARC_TOUCH_DOWN, 1, 100, 100, 0); arc_touch_feed(&s, &d, &sq);
        arc_input_event u = tev(ARC_TOUCH_UP, 1, 100, 100, 50); arc_touch_feed(&s, &u, &sq);
        int down_n = 0, up_n = 0;
        for (int i = 0; i < sq.len; i++) {
            if (sq.buf[i].type == ARC_ACT_PRIMARY_DOWN) down_n++;
            if (sq.buf[i].type == ARC_ACT_PRIMARY_UP) up_n++;
        }
        EXPECT(down_n == up_n); /* no press without its release */
    }

    if (!fails) puts("input_touch: OK");
    return fails != 0;
}
