/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for the couch co-op session glue (B-011 / D-046): device->player
 * assignment, second-gamepad hot-plug join/leave, stable hotplug, and the P2
 * drop that hands the companion back to AI/follow. Synthetic device + move
 * events only; no SDL, no real hardware (D-025/D-026). */
#include <stdio.h>
#include "coop/session.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* All-walkable 40x30 world (walkable=NULL => every in-bounds tile walkable). */
static arc_coop_world open_world(void)
{
    arc_coop_world w;
    w.ctx = NULL; w.walkable = NULL; w.visible = NULL;
    w.map_w = 40; w.map_h = 30;
    return w;
}

static void test_assignment_and_join(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));
    EXPECT(s.coop.p2 == ARC_COOP_SPECTATE && s.coop.slot == -1);
    EXPECT(!arc_coop_session_p2_active(&s));

    /* First gamepad => P1 (the PC's pad); co-op not engaged yet. */
    EXPECT(arc_coop_session_device_added(&s, 10, &w) == ARC_P1);
    EXPECT(s.coop.p2 == ARC_COOP_SPECTATE);
    EXPECT(!arc_coop_session_p2_active(&s));

    /* Second gamepad => P2 joins, controlling a companion beside P1 (in range). */
    EXPECT(arc_coop_session_device_added(&s, 11, &w) == ARC_P2);
    EXPECT(s.coop.p2 == ARC_COOP_CONTROLLED && s.coop.slot == 0);
    EXPECT(s.coop.p2x == 21 && s.coop.p2y == 15);
    EXPECT(arc_coop_session_p2_active(&s));

    /* A third gamepad has no slot; duplicate ids are rejected. */
    EXPECT(arc_coop_session_device_added(&s, 12, &w) == ARC_INPUT_NO_PLAYER);
    EXPECT(arc_coop_session_device_added(&s, 11, &w) == ARC_INPUT_NO_PLAYER);
}

static void test_p2_drop_returns_companion(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));
    arc_coop_session_device_added(&s, 1, &w);   /* P1 */
    arc_coop_session_device_added(&s, 2, &w);   /* P2 joins */
    EXPECT(arc_coop_session_p2_active(&s));

    /* P2's gamepad unplugged => companion returns to AI/follow (spectate). */
    EXPECT(arc_coop_session_device_removed(&s, 2, &w) == ARC_P2);
    EXPECT(s.coop.p2 == ARC_COOP_SPECTATE && s.coop.slot == -1);
    EXPECT(!arc_coop_session_p2_active(&s));

    /* P2 can rejoin on reconnect. */
    EXPECT(arc_coop_session_device_added(&s, 2, &w) == ARC_P2);
    EXPECT(arc_coop_session_p2_active(&s));
}

static void test_stable_hotplug_p1_drop(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_move none = { 0, 0 }, right = { 1, 0 };
    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));
    arc_coop_session_device_added(&s, 1, &w);   /* P1 */
    arc_coop_session_device_added(&s, 2, &w);   /* P2 joins */
    int p2x = s.coop.p2x, p2y = s.coop.p2y;
    int slot = s.coop.slot;

    /* Removing P1's pad frees only P1's slot; P2 keeps its companion (D-039). */
    EXPECT(arc_coop_session_device_removed(&s, 1, &w) == ARC_P1);
    EXPECT(arc_coop_session_p2_active(&s));
    EXPECT(s.coop.p2 == ARC_COOP_CONTROLLED && s.coop.slot == slot);
    EXPECT(arc_pad_roster_player_of(&s.roster, 2) == ARC_P2);
    EXPECT(s.coop.p2x == p2x && s.coop.p2y == p2y);
    arc_coop_session_tick(&s, none, right, &w);
    EXPECT(s.coop.p2x == p2x + 1 && s.coop.p2y == p2y);

    /* The now-free P1 slot is taken by the next gamepad (no renumber of P2). */
    EXPECT(arc_coop_session_device_added(&s, 3, &w) == ARC_P1);
    EXPECT(arc_coop_session_p2_active(&s));
}

static void test_tick_routing(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_move right = { 1, 0 }, none = { 0, 0 };

    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));
    arc_coop_session_device_added(&s, 1, &w);   /* P1 */
    arc_coop_session_device_added(&s, 2, &w);   /* P2 joins at (21,15) */
    int before = s.coop.p2x;
    arc_coop_session_tick(&s, none, right, &w); /* P2 steps right (in range) */
    EXPECT(s.coop.p2x == before + 1);

    /* After P2 drops, its move intent is ignored (companion not under P2). */
    arc_coop_session_device_removed(&s, 2, &w);
    int after = s.coop.p2x;
    arc_coop_session_tick(&s, none, right, &w);
    EXPECT(s.coop.p2x == after);                /* unchanged: no P2 control */
}

static void test_join_far_regroup(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_move none = { 0, 0 };
    int i;
    arc_coop_session_init(&s, NULL, 5, 15);
    EXPECT(arc_coop_session_set_companion(&s, 30, 15, &w)); /* far away */
    arc_coop_session_device_added(&s, 1, &w);    /* P1 */
    EXPECT(arc_coop_session_device_added(&s, 2, &w) == ARC_P2);
    EXPECT(s.coop.p2 == ARC_COOP_REGROUP);       /* out of range => catch-up */
    arc_coop_session_tick(&s, none, none, &w);
    EXPECT(s.coop.p2 == ARC_COOP_REGROUP && s.coop.p2x == 29);
    EXPECT(s.companion_known && s.companion_x == 29 && s.companion_y == 15);
    for (i = 0; i < 60 && s.coop.p2 != ARC_COOP_CONTROLLED; i++)
        arc_coop_session_tick(&s, none, none, &w);
    EXPECT(s.coop.p2 == ARC_COOP_CONTROLLED);    /* caught up under the leash */
}

/* Walkable everywhere except one blocked column x == 21 (east of P1). */
static int block_col21(void *ctx, int x, int y) { (void)ctx; (void)y; return x != 21; }

static void test_join_uses_actual_tile(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    w.walkable = block_col21;
    arc_coop_session_init(&s, NULL, 20, 15);
    /* No known companion: P2 takes the roster slot but spectates. */
    arc_coop_session_device_added(&s, 1, &w);
    EXPECT(arc_coop_session_device_added(&s, 2, &w) == ARC_P2);
    EXPECT(!arc_coop_session_p2_active(&s));
    arc_coop_session_device_removed(&s, 2, &w);
    /* Blocked / off-map tiles are rejected; never placed into a wall. */
    EXPECT(!arc_coop_session_set_companion(&s, 21, 15, &w));
    EXPECT(!arc_coop_session_set_companion(&s, 40, 15, &w));
    EXPECT(!arc_coop_session_set_companion(&s, -1, 15, &w));
    EXPECT(arc_coop_session_set_companion(&s, 20, 16, &w));
    EXPECT(arc_coop_session_device_added(&s, 2, &w) == ARC_P2);
    EXPECT(s.coop.p2x == 20 && s.coop.p2y == 16);
}

static void test_map_edge_join(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_session_init(&s, NULL, 39, 15);      /* P1 on the east edge */
    arc_coop_session_device_added(&s, 1, &w);
    EXPECT(arc_coop_session_set_companion(&s, 38, 15, &w));
    EXPECT(arc_coop_session_device_added(&s, 2, &w) == ARC_P2);
    EXPECT(s.coop.p2x == 38 && s.coop.p2x < w.map_w);
}

static void test_reconnect_no_teleport(void)
{
    arc_coop_world w = open_world();
    arc_coop_session s;
    arc_coop_move none = { 0, 0 }, down = { 0, 1 };
    arc_coop_session_init(&s, NULL, 20, 15);
    EXPECT(arc_coop_session_set_companion(&s, 21, 15, &w));
    arc_coop_session_device_added(&s, 1, &w);
    arc_coop_session_device_added(&s, 2, &w);
    arc_coop_session_tick(&s, none, down, &w);   /* companion -> (21,16) */
    arc_coop_session_tick(&s, none, down, &w);   /* companion -> (21,17) */
    EXPECT(s.coop.p2x == 21 && s.coop.p2y == 17);
    EXPECT(s.companion_known && s.companion_x == 21 && s.companion_y == 17);
    EXPECT(arc_coop_session_device_removed(&s, 2, &w) == ARC_P2);
    EXPECT(s.coop.p2 == ARC_COOP_SPECTATE);
    arc_coop_session_tick(&s, none, down, &w);
    EXPECT(s.companion_known && s.companion_x == 21 && s.companion_y == 17);
    EXPECT(arc_coop_session_device_added(&s, 3, &w) == ARC_P2);
    EXPECT(s.coop.p2 == ARC_COOP_CONTROLLED);
    EXPECT(s.coop.p2x == 21 && s.coop.p2y == 17);
}

int main(void)
{
    test_join_uses_actual_tile();
    test_map_edge_join();
    test_reconnect_no_teleport();
    test_assignment_and_join();
    test_p2_drop_returns_companion();
    test_stable_hotplug_p1_drop();
    test_tick_routing();
    test_join_far_regroup();
    if (!fails) puts("coop_session: OK");
    return fails != 0;
}
