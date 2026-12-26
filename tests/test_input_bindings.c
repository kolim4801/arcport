/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "input/bindings.h"
static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    arc_bindings b;
    arc_bindings_defaults(&b);

    /* compiled-in claw defaults */
    EXPECT(b.pad[ARC_PAD_A].type == ARC_ACT_PRIMARY_DOWN);
    EXPECT(b.pad[ARC_PAD_RT].type == ARC_ACT_PRIMARY_DOWN);
    EXPECT(b.pad[ARC_PAD_LT].type == ARC_ACT_SECONDARY_DOWN);
    EXPECT(b.pad[ARC_PAD_X].type == ARC_ACT_MENU && b.pad[ARC_PAD_X].code == ARC_CMD_INVENTORY);
    EXPECT(b.pad[ARC_PAD_B].type == ARC_ACT_HOTKEY && b.pad[ARC_PAD_B].code == ARC_CMD_ESC);
    EXPECT(b.pad_mod[ARC_PAD_X].type == ARC_ACT_HOTKEY && b.pad_mod[ARC_PAD_X].code == ARC_CMD_QUICKSAVE);
    EXPECT(b.pad_mod[ARC_PAD_Y].code == ARC_CMD_QUICKLOAD);
    EXPECT(b.pad_mod[ARC_PAD_DPAD_UP].type == ARC_ACT_MENU && b.pad_mod[ARC_PAD_DPAD_UP].code == ARC_CMD_CHARACTER);
    EXPECT(b.mod_button == ARC_PAD_RB);
    EXPECT(b.key[ARC_KEY_F7].type == ARC_ACT_HOTKEY && b.key[ARC_KEY_F7].code == ARC_CMD_QUICKSAVE);
    EXPECT(b.key[ARC_KEY_SPACE].type == ARC_ACT_PAUSE);
    EXPECT(b.key[ARC_KEY_UP].type == ARC_ACT_SCROLL && b.key[ARC_KEY_UP].code == 1);
    EXPECT(b.mouse[ARC_MOUSE_RIGHT].type == ARC_ACT_SECONDARY_DOWN);
    EXPECT(b.tune.deadzone == 8000);

    /* overrides via text config */
    char err[128];
    const char *cfg =
        "# comment line\n"
        "\n"
        "pad.a = secondary\n"
        "key.f7 = hotkey:quickload\n"
        "tune.deadzone = 4000\n"
        "pad.modifier = lb\n"
        "pad_mod.x = none\n"
        "key.up = scroll:left\n"
        "mouse.middle = menu:journal\n";
    int rc = arc_bindings_parse(&b, cfg, err, sizeof err);
    EXPECT(rc == 0);
    EXPECT(b.pad[ARC_PAD_A].type == ARC_ACT_SECONDARY_DOWN);
    EXPECT(b.key[ARC_KEY_F7].code == ARC_CMD_QUICKLOAD);
    EXPECT(b.tune.deadzone == 4000);
    EXPECT(b.mod_button == ARC_PAD_LB);
    EXPECT(b.pad_mod[ARC_PAD_X].type == ARC_ACT_NONE);
    EXPECT(b.key[ARC_KEY_UP].type == ARC_ACT_SCROLL && b.key[ARC_KEY_UP].code == 3);
    EXPECT(b.mouse[ARC_MOUSE_MIDDLE].type == ARC_ACT_MENU && b.mouse[ARC_MOUSE_MIDDLE].code == ARC_CMD_JOURNAL);

    /* error cases return -1 */
    arc_bindings bb;
    arc_bindings_defaults(&bb);
    EXPECT(arc_bindings_parse(&bb, "pad.bogus = primary\n", err, sizeof err) == -1);
    EXPECT(arc_bindings_parse(&bb, "key.f7 = hotkey\n", err, sizeof err) == -1);      /* missing cmd */
    EXPECT(arc_bindings_parse(&bb, "pad.a = scroll:up\n", err, sizeof err) == -1);    /* scroll only on keys */
    EXPECT(arc_bindings_parse(&bb, "foo.bar = primary\n", err, sizeof err) == -1);    /* bad scope */
    EXPECT(arc_bindings_parse(&bb, "pad.a primary\n", err, sizeof err) == -1);        /* no '=' */
    EXPECT(arc_bindings_parse(&bb, "tune.deadzone = xx\n", err, sizeof err) == -1);   /* not int */
    EXPECT(arc_bindings_parse(&bb, "pad.a = primary:inventory\n", err, sizeof err) == -1); /* extra cmd */

    /* keys cannot bind primary/secondary clicks (no cursor source); codex #3 */
    EXPECT(arc_bindings_parse(&bb, "key.enter = primary\n", err, sizeof err) == -1);
    EXPECT(arc_bindings_parse(&bb, "key.enter = secondary\n", err, sizeof err) == -1);
    /* pad/mouse still accept them */
    EXPECT(arc_bindings_parse(&bb, "pad.a = primary\n", err, sizeof err) == 0);
    EXPECT(arc_bindings_parse(&bb, "mouse.left = secondary\n", err, sizeof err) == 0);

    /* tune range validation (codex #1 / CodeRabbit): out-of-range is rejected and
       the field keeps its prior (valid) value, so later integer math stays safe. */
    {
        arc_bindings tb; arc_bindings_defaults(&tb);
        EXPECT(arc_bindings_parse(&tb, "tune.deadzone = -1\n", err, sizeof err) == -1);
        EXPECT(arc_bindings_parse(&tb, "tune.deadzone = 40000\n", err, sizeof err) == -1);
        EXPECT(arc_bindings_parse(&tb, "tune.scroll_deadzone = -5\n", err, sizeof err) == -1);
        EXPECT(arc_bindings_parse(&tb, "tune.accel_step = 2147483647\n", err, sizeof err) == -1);
        EXPECT(arc_bindings_parse(&tb, "tune.accel_step = -1\n", err, sizeof err) == -1);
        EXPECT(arc_bindings_parse(&tb, "tune.accel_max = 100\n", err, sizeof err) == -1); /* below 256 floor */
        EXPECT(arc_bindings_parse(&tb, "tune.scroll_div = 0\n", err, sizeof err) == -1);  /* divisor */
        EXPECT(arc_bindings_parse(&tb, "tune.deadzone = 99999999999999999999\n", err, sizeof err) == -1); /* ERANGE */
        EXPECT(tb.tune.deadzone == 8000 && tb.tune.accel_step == 8 &&
               tb.tune.accel_max == 512 && tb.tune.scroll_div == 4096);
        /* in-range values still apply */
        EXPECT(arc_bindings_parse(&tb, "tune.deadzone = 0\n", err, sizeof err) == 0 && tb.tune.deadzone == 0);
        EXPECT(arc_bindings_parse(&tb, "tune.deadzone = 32767\n", err, sizeof err) == 0 && tb.tune.deadzone == 32767);
        EXPECT(arc_bindings_parse(&tb, "key.t = menu:inventory\nkey.9 = hotkey:quicksave\nkey.0 = hotkey:quickload\n", err, sizeof err) == 0);
        EXPECT(tb.key[ARC_KEY_T].type == ARC_ACT_MENU && tb.key[ARC_KEY_T].code == ARC_CMD_INVENTORY);
        EXPECT(tb.key[ARC_KEY_9].type == ARC_ACT_HOTKEY && tb.key[ARC_KEY_9].code == ARC_CMD_QUICKSAVE);
        EXPECT(tb.key[ARC_KEY_0].type == ARC_ACT_HOTKEY && tb.key[ARC_KEY_0].code == ARC_CMD_QUICKLOAD);
    }

    if (!fails) puts("input_bindings: OK");
    return fails != 0;
}
