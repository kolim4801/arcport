/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "input/detect.h"
static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int has(unsigned mask, arc_input_mode m) { return (mask & (1u << m)) != 0; }

int main(void)
{
    /* detection policy (D-011 table) */
    arc_device_inventory handheld = { .pads = 1, .touch = 1, .keyboard = 0, .mouse = 0 };
    arc_mode_decision d = arc_detect_decide(&handheld);
    EXPECT(d.primary == ARC_MODE_CONTROLLER);
    EXPECT(has(d.coactive, ARC_MODE_CONTROLLER) && has(d.coactive, ARC_MODE_TOUCH)); /* D-018 */

    arc_device_inventory padonly = { .pads = 2, .touch = 0, .keyboard = 0, .mouse = 0 };
    d = arc_detect_decide(&padonly);
    EXPECT(d.primary == ARC_MODE_CONTROLLER && !has(d.coactive, ARC_MODE_TOUCH));

    arc_device_inventory touchonly = { .pads = 0, .touch = 1, .keyboard = 0, .mouse = 0 };
    d = arc_detect_decide(&touchonly);
    EXPECT(d.primary == ARC_MODE_TOUCH);

    arc_device_inventory desktop = { .pads = 0, .touch = 0, .keyboard = 1, .mouse = 1 };
    d = arc_detect_decide(&desktop);
    EXPECT(d.primary == ARC_MODE_MKB && has(d.coactive, ARC_MODE_MKB));

    /* pad kbd present alongside controller stays co-active */
    arc_device_inventory padkbd = { .pads = 1, .touch = 0, .keyboard = 1, .mouse = 1 };
    d = arc_detect_decide(&padkbd);
    EXPECT(d.primary == ARC_MODE_CONTROLLER && has(d.coactive, ARC_MODE_MKB));

    /* 2-player pad assignment */
    arc_pad_roster r;
    arc_pad_roster_init(&r);
    EXPECT(arc_pad_roster_add(&r, 100) == ARC_P1);
    EXPECT(arc_pad_roster_add(&r, 200) == ARC_P2);
    EXPECT(arc_pad_roster_add(&r, 300) == ARC_INPUT_NO_PLAYER); /* full */
    EXPECT(arc_pad_roster_add(&r, 100) == ARC_INPUT_NO_PLAYER); /* dup */
    EXPECT(arc_pad_roster_player_of(&r, 200) == ARC_P2);
    EXPECT(arc_pad_roster_count(&r) == 2);

    /* hotplug: remove P1, P2 stays P2, new pad takes freed slot P1 */
    EXPECT(arc_pad_roster_remove(&r, 100) == ARC_P1);
    EXPECT(arc_pad_roster_player_of(&r, 200) == ARC_P2);     /* unchanged */
    EXPECT(arc_pad_roster_count(&r) == 1);
    EXPECT(arc_pad_roster_add(&r, 400) == ARC_P1);           /* lowest free */
    EXPECT(arc_pad_roster_player_of(&r, 400) == ARC_P1);
    EXPECT(arc_pad_roster_remove(&r, 999) == ARC_INPUT_NO_PLAYER); /* unknown */

    /* the sentinel must never match an empty slot nor be assignable (slots hold -1) */
    arc_pad_roster s;
    arc_pad_roster_init(&s);
    EXPECT(arc_pad_roster_player_of(&s, ARC_INPUT_NO_PLAYER) == ARC_INPUT_NO_PLAYER);
    EXPECT(arc_pad_roster_add(&s, ARC_INPUT_NO_PLAYER) == ARC_INPUT_NO_PLAYER);
    EXPECT(arc_pad_roster_count(&s) == 0);            /* add must not have filled a slot */
    EXPECT(arc_pad_roster_remove(&s, ARC_INPUT_NO_PLAYER) == ARC_INPUT_NO_PLAYER);

    if (!fails) puts("input_detect: OK");
    return fails != 0;
}
