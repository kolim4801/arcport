/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for live couch co-op input (B-056 part a): the SDL-free
 * translation layer (arc_coop_live) + the wall-clock bounded catch-up driving
 * the live demo. Synthetic device/axis/button events + an injected ms clock —
 * no SDL, no real hardware (D-025/D-026). */
#include <stdio.h>
#include <stdlib.h>
#include "coop/live_input.h"
#include "coop/coopdemo.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static arc_coop_world open_world(void)
{
    arc_coop_world w;
    w.ctx = NULL; w.walkable = NULL; w.visible = NULL;
    w.map_w = 40; w.map_h = 30;
    return w;
}

static arc_input_event axis(int player, int code, int value)
{
    arc_input_event e = { 0 };
    e.type = ARC_EV_PAD_AXIS; e.device = (uint8_t)player;
    e.code = (uint16_t)code; e.value = value;
    return e;
}
static arc_input_event button(int player, int code, int down)
{
    arc_input_event e = { 0 };
    e.type = ARC_EV_PAD_BUTTON; e.device = (uint8_t)player;
    e.code = (uint16_t)code; e.value = down;
    return e;
}

/* Deadzone + dpad -> move intent (the core SDL-free mapping). */
static void test_move_mapping(void)
{
    arc_coop_live L;
    arc_coop_live_init(&L, 0); /* default deadzone */
    EXPECT(L.deadzone == ARC_COOP_STICK_DEADZONE);

    arc_coop_move m = arc_coop_live_move(&L, ARC_P1);
    EXPECT(m.dx == 0 && m.dy == 0);               /* neutral */

    /* Below the deadzone reads as neutral; past it snaps to +/-1. */
    arc_input_event e = axis(ARC_P1, ARC_PAD_AXIS_LX, 5000);
    arc_coop_live_feed(&L, &e);
    m = arc_coop_live_move(&L, ARC_P1);
    EXPECT(m.dx == 0);
    e = axis(ARC_P1, ARC_PAD_AXIS_LX, 30000);
    arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dx == 1);
    e = axis(ARC_P1, ARC_PAD_AXIS_LX, -30000);
    arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dx == -1);

    /* +Y (stick pushed down) is south (+dy). */
    e = axis(ARC_P1, ARC_PAD_AXIS_LY, 30000);
    arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dy == 1);
    e = axis(ARC_P1, ARC_PAD_AXIS_LY, -30000);
    arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dy == -1);

    /* Dpad overrides the stick on its axis. Stick full right, dpad left -> left. */
    e = axis(ARC_P1, ARC_PAD_AXIS_LX, 30000); arc_coop_live_feed(&L, &e);
    e = button(ARC_P1, ARC_PAD_DPAD_LEFT, 1);  arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dx == -1);
    /* Both left+right held cancel to 0 regardless of the stick. */
    e = button(ARC_P1, ARC_PAD_DPAD_RIGHT, 1); arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dx == 0);
    /* Releasing both dpad directions falls back to the stick (still full right). */
    e = button(ARC_P1, ARC_PAD_DPAD_LEFT, 0);  arc_coop_live_feed(&L, &e);
    e = button(ARC_P1, ARC_PAD_DPAD_RIGHT, 0); arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dx == 1);

    /* Per-player isolation: P2 state is independent and starts neutral. */
    EXPECT(arc_coop_live_move(&L, ARC_P2).dx == 0 && arc_coop_live_move(&L, ARC_P2).dy == 0);
    e = axis(ARC_P2, ARC_PAD_AXIS_LY, 30000); arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P2).dy == 1);
    EXPECT(arc_coop_live_move(&L, ARC_P1).dx == 1); /* P1 unchanged */
}

/* Pad add/remove ordering + hot-plug routed through the live layer. */
static void test_pad_add_remove(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_live L;
    arc_coop_live_init(&L, 0);
    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));

    EXPECT(arc_coop_live_pad_added(&L, &s, 10, &w) == ARC_P1);
    EXPECT(arc_coop_live_pad_added(&L, &s, 11, &w) == ARC_P2);
    EXPECT(arc_coop_session_p2_active(&s));
    /* A third pad has nowhere to go. */
    EXPECT(arc_coop_live_pad_added(&L, &s, 12, &w) == ARC_INPUT_NO_PLAYER);

    /* P2 drop returns the companion to AI/follow (spectate). */
    EXPECT(arc_coop_live_pad_removed(&L, &s, 11, &w) == ARC_P2);
    EXPECT(!arc_coop_session_p2_active(&s));
    EXPECT(s.coop.p2 == ARC_COOP_SPECTATE);
}

/* P1-pad drop keeps P2 (stable hotplug, D-039). */
static void test_p1_drop_keeps_p2(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_live L;
    arc_coop_live_init(&L, 0);
    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));
    arc_coop_live_pad_added(&L, &s, 1, &w);     /* P1 */
    arc_coop_live_pad_added(&L, &s, 2, &w);     /* P2 */
    int p2x = s.coop.p2x, p2y = s.coop.p2y;

    EXPECT(arc_coop_live_pad_removed(&L, &s, 1, &w) == ARC_P1);
    EXPECT(arc_coop_session_p2_active(&s));
    EXPECT(s.coop.p2x == p2x && s.coop.p2y == p2y);
    /* The freed P1 slot is taken by the next pad without renumbering P2. */
    EXPECT(arc_coop_live_pad_added(&L, &s, 3, &w) == ARC_P1);
    EXPECT(arc_coop_session_p2_active(&s));
}

/* Unplugging a pad clears its move state so nothing stays stuck. */
static void test_removal_clears_move(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_live L;
    arc_coop_live_init(&L, 0);
    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));
    arc_coop_live_pad_added(&L, &s, 1, &w);     /* P1 */
    arc_coop_live_pad_added(&L, &s, 2, &w);     /* P2 */

    arc_input_event e = axis(ARC_P2, ARC_PAD_AXIS_LX, 30000);
    arc_coop_live_feed(&L, &e);
    EXPECT(arc_coop_live_move(&L, ARC_P2).dx == 1);
    arc_coop_live_pad_removed(&L, &s, 2, &w);
    EXPECT(arc_coop_live_move(&L, ARC_P2).dx == 0); /* reset on unplug */
}

/* Wall-clock stepping with bounded catch-up, exercised through the live demo. */
static uint64_t g_ms;
static uint64_t ms_src(void *u) { (void)u; return g_ms; }

static void test_live_clock_catchup(void)
{
    uint32_t *buf = malloc((size_t)64 * 48 * sizeof(uint32_t));
    arc_surface sf;
    arc_coop_demo *d;
    arc_coop_counters c;
    EXPECT(buf != NULL);
    arc_surface_init(&sf, buf, 64, 48);

    /* Normal pace: 50 ms of wall time at the 10 ms tick = 5 whole ticks. */
    d = arc_coop_demo_create(960, 600);
    EXPECT(d != NULL);
    g_ms = 0;
    arc_coop_demo_set_live(d, ms_src, NULL); /* base captured at 0 */
    EXPECT(arc_coop_demo_pad_added(d, 100) == ARC_P1);
    EXPECT(arc_coop_demo_pad_added(d, 200) == ARC_P2);
    { arc_input_event e = axis(ARC_P2, ARC_PAD_AXIS_LX, 30000);
      arc_coop_demo_feed(d, &e); }                 /* P2 pushes right */
    g_ms = 50;
    arc_coop_demo_compose_live(d, &sf, 0);
    c = arc_coop_demo_counters(d);
    EXPECT(c.coop_ticks == 5);
    EXPECT(c.p2active_ticks == 5);                 /* companion under P2 the whole time */
    EXPECT(c.p2_moves > 0);                        /* right-stick actually moved it */
    arc_coop_demo_destroy(d);

    /* A long stall is bounded: 1000 ms of backlog folds to the cap, not 100 ticks
     * (a slow present never slows the sim, B-056). */
    d = arc_coop_demo_create(960, 600);
    EXPECT(d != NULL);
    g_ms = 0;
    arc_coop_demo_set_live(d, ms_src, NULL);
    g_ms = 1000;
    arc_coop_demo_compose_live(d, &sf, 0);
    c = arc_coop_demo_counters(d);
    EXPECT(c.coop_ticks == ARC_COOP_LIVE_MAX_CATCHUP_TICKS);
    /* The dropped backlog does not accumulate: a further 50 ms yields 5 more. */
    g_ms = 1050;
    arc_coop_demo_compose_live(d, &sf, 1);
    c = arc_coop_demo_counters(d);
    EXPECT(c.coop_ticks == ARC_COOP_LIVE_MAX_CATCHUP_TICKS + 5);
    arc_coop_demo_destroy(d);

    free(buf);
}

int main(void)
{
    test_move_mapping();
    test_pad_add_remove();
    test_p1_drop_keeps_p2();
    test_removal_clears_move();
    test_live_clock_catchup();
    if (!fails) puts("coop_live: OK");
    return fails != 0;
}
