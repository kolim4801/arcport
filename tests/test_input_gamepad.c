/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "input/gamepad.h"
static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static arc_action buf[256];
static arc_action_queue q;
static arc_bindings b;

static void reset(void) { arc_action_queue_init(&q, buf, 256); }
static int cnt(uint8_t t) { int n = 0; for (int i = 0; i < q.len; i++) if (q.buf[i].type == t) n++; return n; }
static arc_action *last(uint8_t t) { arc_action *r = NULL; for (int i = 0; i < q.len; i++) if (q.buf[i].type == t) r = &q.buf[i]; return r; }

static arc_input_event axis(int code, int val) { arc_input_event e = {0}; e.type = ARC_EV_PAD_AXIS; e.code = (uint16_t)code; e.value = val; return e; }
static arc_input_event btn(int code, int down) { arc_input_event e = {0}; e.type = ARC_EV_PAD_BUTTON; e.code = (uint16_t)code; e.value = down; return e; }

int main(void)
{
    arc_bindings_defaults(&b);

    /* deadzone: small tilt produces no cursor movement */
    {
        arc_pad p; arc_pad_init(&p, ARC_P1, 960, 600);
        reset();
        arc_input_event e = axis(ARC_PAD_AXIS_RX, 4000); arc_pad_feed(&p, &e, &b, &q);
        arc_pad_update(&p, 0, &b, &q);
        arc_pad_update(&p, 16, &b, &q);
        EXPECT(cnt(ARC_ACT_CURSOR) == 0 && p.cx == 480);
    }

    /* full tilt: cursor moves right, CURSOR emitted */
    {
        arc_pad p; arc_pad_init(&p, ARC_P1, 960, 600);
        reset();
        arc_input_event e = axis(ARC_PAD_AXIS_RX, 32767); arc_pad_feed(&p, &e, &b, &q);
        for (uint32_t t = 0; t <= 64; t += 16) arc_pad_update(&p, t, &b, &q);
        EXPECT(p.cx > 480 && cnt(ARC_ACT_CURSOR) > 0);
        EXPECT(last(ARC_ACT_CURSOR)->player == ARC_P1);
    }

    /* acceleration: ramp makes the accelerating pad travel further than a flat one */
    {
        arc_bindings flat; arc_bindings_defaults(&flat);
        flat.tune.accel_step = 0; flat.tune.accel_max = 256; /* no acceleration */
        arc_pad pa; arc_pad_init(&pa, ARC_P1, 960, 600);
        arc_pad pf; arc_pad_init(&pf, ARC_P1, 960, 600);
        arc_input_event e = axis(ARC_PAD_AXIS_RX, 32767);
        reset(); arc_pad_feed(&pa, &e, &b, &q);
        reset(); arc_pad_feed(&pf, &e, &flat, &q);
        for (uint32_t t = 0; t <= 15 * 16; t += 16) {
            reset(); arc_pad_update(&pa, t, &b, &q);
            reset(); arc_pad_update(&pf, t, &flat, &q);
        }
        EXPECT(pa.cx > pf.cx && pf.cx > 480);
        EXPECT(pa.ramp > 256);
        /* release resets the ramp */
        arc_input_event z = axis(ARC_PAD_AXIS_RX, 0); reset(); arc_pad_feed(&pa, &z, &b, &q);
        arc_pad_update(&pa, 15 * 16 + 16, &b, &q);
        EXPECT(pa.ramp == 256);
    }

    /* clamp at the right edge */
    {
        arc_pad p; arc_pad_init(&p, ARC_P1, 960, 600);
        reset();
        arc_input_event e = axis(ARC_PAD_AXIS_RX, 32767); arc_pad_feed(&p, &e, &b, &q);
        for (uint32_t t = 0; t <= 4000; t += 16) arc_pad_update(&p, t, &b, &q);
        EXPECT(p.cx == 959);
    }

    /* primary via A + drag while moving + release */
    {
        arc_pad p; arc_pad_init(&p, ARC_P1, 960, 600);
        reset();
        arc_input_event d = btn(ARC_PAD_A, 1); arc_pad_feed(&p, &d, &b, &q);
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1);
        arc_input_event e = axis(ARC_PAD_AXIS_RX, 32767); arc_pad_feed(&p, &e, &b, &q);
        for (uint32_t t = 0; t <= 48; t += 16) arc_pad_update(&p, t, &b, &q);
        EXPECT(cnt(ARC_ACT_DRAG_BEGIN) == 1 && cnt(ARC_ACT_CURSOR) == 0);
        arc_input_event u = btn(ARC_PAD_A, 0); arc_pad_feed(&p, &u, &b, &q);
        EXPECT(cnt(ARC_ACT_DRAG_END) == 1);
    }

    /* discrete buttons and the RB modifier layer */
    {
        arc_pad p; arc_pad_init(&p, ARC_P1, 960, 600);
        reset();
        arc_input_event e;
        e = btn(ARC_PAD_B, 1); arc_pad_feed(&p, &e, &b, &q);
        { arc_action *a = last(ARC_ACT_HOTKEY); EXPECT(a && a->code == ARC_CMD_ESC); }
        e = btn(ARC_PAD_X, 1); arc_pad_feed(&p, &e, &b, &q);
        { arc_action *a = last(ARC_ACT_MENU); EXPECT(a && a->code == ARC_CMD_INVENTORY); }
        /* hold RB, press X -> quicksave; RB itself emits nothing */
        reset();
        e = btn(ARC_PAD_RB, 1); arc_pad_feed(&p, &e, &b, &q);
        EXPECT(q.len == 0);
        e = btn(ARC_PAD_X, 1); arc_pad_feed(&p, &e, &b, &q);
        { arc_action *a = last(ARC_ACT_HOTKEY); EXPECT(a && a->code == ARC_CMD_QUICKSAVE); }
    }

    /* left stick scrolls the camera */
    {
        arc_pad p; arc_pad_init(&p, ARC_P1, 960, 600);
        reset();
        arc_input_event e = axis(ARC_PAD_AXIS_LX, 32767); arc_pad_feed(&p, &e, &b, &q);
        arc_pad_update(&p, 0, &b, &q);
        arc_pad_update(&p, 64, &b, &q);
        arc_action *sc = last(ARC_ACT_SCROLL);
        EXPECT(sc && sc->x > 0);
    }

    /* determinism: identical scripts -> identical cursor */
    {
        arc_pad p1, p2; arc_pad_init(&p1, ARC_P1, 960, 600); arc_pad_init(&p2, ARC_P1, 960, 600);
        arc_input_event e = axis(ARC_PAD_AXIS_RX, 20000);
        reset(); arc_pad_feed(&p1, &e, &b, &q);
        reset(); arc_pad_feed(&p2, &e, &b, &q);
        for (uint32_t t = 0; t <= 200; t += 16) {
            reset(); arc_pad_update(&p1, t, &b, &q);
            reset(); arc_pad_update(&p2, t, &b, &q);
        }
        EXPECT(p1.cx == p2.cx && p1.cy == p2.cy && p1.cx_sub == p2.cx_sub);
    }

    if (!fails) puts("input_gamepad: OK");
    return fails != 0;
}
