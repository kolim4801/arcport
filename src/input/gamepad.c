/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input/gamepad.h"

void arc_pad_init(arc_pad *s, uint8_t player, int render_w, int render_h)
{
    for (int i = 0; i < ARC_PAD_AXIS_COUNT; i++) s->axis[i] = 0;
    s->player = player;
    s->render_w = render_w > 0 ? render_w : 960;
    s->render_h = render_h > 0 ? render_h : 600;
    s->cx = (int16_t)(s->render_w / 2);
    s->cy = (int16_t)(s->render_h / 2);
    s->cx_sub = (int64_t)s->cx << 8;
    s->cy_sub = (int64_t)s->cy << 8;
    s->ramp = 256;
    s->scroll_ax = s->scroll_ay = 0;
    s->last_ms = 0;
    s->btn_primary = s->btn_secondary = 0;
    s->mod_held = s->dragging = s->have_last = 0;
}

static void emit(arc_action_queue *out, uint8_t player, uint8_t type,
                 uint16_t code, int16_t x, int16_t y)
{
    arc_action a = { type, player, code, x, y };
    arc_action_push(out, a);
}

/* B-114: the P2 pad's primary (A/RT) is the companion-target input. Its
 * PRIMARY_DOWN/UP carry ARC_PRIM_MOD_SHIFT — the same bit a shift-held mouse
 * click freezes (B-112) — so realmap_ctl routes the confirm to the companion
 * instead of P1. While P2 holds primary, stick motion keeps emitting CURSOR
 * actions rather than entering the drag state, so the release confirms at the
 * final cursor pixel ("right stick aims, A confirms"). */
static int pad_orders_companion(const arc_pad *s)
{
    return s->player == ARC_P2;
}

/* Deadzoned, normalised stick magnitude 0..256 (integer). */
static int32_t axis_norm(int32_t a, int32_t dz)
{
    int32_t m = (a < 0 ? -a : a) - dz;
    if (m <= 0) return 0;
    int32_t range = 32767 - dz;
    if (range < 1) range = 1;
    if (m > range) m = range;
    return m * 256 / range;
}

void arc_pad_feed(arc_pad *s, const arc_input_event *e,
                  const arc_bindings *b, arc_action_queue *out)
{
    if (e->type == ARC_EV_PAD_AXIS) {
        if (e->code < ARC_PAD_AXIS_COUNT) s->axis[e->code] = e->value;
        return;
    }
    if (e->type != ARC_EV_PAD_BUTTON || e->code >= ARC_PAD_BTN_COUNT) return;

    uint16_t code = e->code;
    if (code == b->mod_button) { s->mod_held = (uint8_t)(e->value != 0); return; }

    uint32_t bit = 1u << code;
    const arc_bind *bind = s->mod_held ? &b->pad_mod[code] : &b->pad[code];

    if (e->value) { /* down edge */
        switch (bind->type) {
        case ARC_ACT_PRIMARY_DOWN:
            if (s->btn_primary == 0) emit(out, s->player, ARC_ACT_PRIMARY_DOWN,
                                          pad_orders_companion(s) ? ARC_PRIM_MOD_SHIFT : 0,
                                          s->cx, s->cy);
            s->btn_primary |= bit;
            break;
        case ARC_ACT_SECONDARY_DOWN:
            if (s->btn_secondary == 0) emit(out, s->player, ARC_ACT_SECONDARY_DOWN, 0, s->cx, s->cy);
            s->btn_secondary |= bit;
            break;
        case ARC_ACT_MENU:
        case ARC_ACT_HOTKEY:
            emit(out, s->player, bind->type, bind->code, 0, 0);
            break;
        case ARC_ACT_PAUSE:
            emit(out, s->player, ARC_ACT_PAUSE, 0, 0, 0);
            break;
        default: break;
        }
    } else { /* up edge: release whichever role this physical button held */
        if (s->btn_primary & bit) {
            s->btn_primary &= ~bit;
            if (s->btn_primary == 0) {
                /* P2 never enters the drag state (see arc_pad_update), so its
                 * release always confirms the companion target (B-114). */
                if (s->dragging) { s->dragging = 0; emit(out, s->player, ARC_ACT_DRAG_END, 0, s->cx, s->cy); }
                else emit(out, s->player, ARC_ACT_PRIMARY_UP,
                          pad_orders_companion(s) ? ARC_PRIM_MOD_SHIFT : 0,
                          s->cx, s->cy);
            }
        }
        if (s->btn_secondary & bit) {
            s->btn_secondary &= ~bit;
            if (s->btn_secondary == 0) emit(out, s->player, ARC_ACT_SECONDARY_UP, 0, s->cx, s->cy);
        }
    }
}

void arc_pad_update(arc_pad *s, uint32_t now_ms,
                    const arc_bindings *b, arc_action_queue *out)
{
    uint32_t dt;
    if (!s->have_last) { s->have_last = 1; s->last_ms = now_ms; dt = 0; }
    else { dt = now_ms - s->last_ms; s->last_ms = now_ms; }
    if (dt > 100) dt = 100; /* clamp long gaps (pause); tests use fixed dt */

    const arc_pad_tuning *t = &b->tune;

    int32_t nx = axis_norm(s->axis[ARC_PAD_AXIS_RX], t->deadzone);
    int32_t ny = axis_norm(s->axis[ARC_PAD_AXIS_RY], t->deadzone);
    if (nx > 0 || ny > 0) {
        /* Accumulate in 64-bit, then clamp: a hostile/large accel_step would
         * overflow a 32-bit ramp before the cap could apply (UB). The bindings
         * parser already bounds accel_step/accel_max, so for valid tunings this
         * is bit-identical to the plain 32-bit add -- determinism holds. */
        int64_t next_ramp = (int64_t)s->ramp + t->accel_step;
        if (next_ramp > t->accel_max) next_ramp = t->accel_max;
        if (next_ramp < 256) next_ramp = 256;
        s->ramp = (int32_t)next_ramp;
    } else {
        s->ramp = 256;
    }

    if (dt > 0) {
        int sx = s->axis[ARC_PAD_AXIS_RX] < 0 ? -1 : 1;
        int sy = s->axis[ARC_PAD_AXIS_RY] < 0 ? -1 : 1;
        int64_t vx = (int64_t)nx * t->cursor_speed / 256;
        int64_t vy = (int64_t)ny * t->cursor_speed / 256;
        vx = vx * s->ramp / 256;
        vy = vy * s->ramp / 256;
        s->cx_sub += (int64_t)sx * vx * dt;
        s->cy_sub += (int64_t)sy * vy * dt;
        int64_t maxx = (int64_t)(s->render_w - 1) << 8;
        int64_t maxy = (int64_t)(s->render_h - 1) << 8;
        if (s->cx_sub < 0) s->cx_sub = 0;
        if (s->cx_sub > maxx) s->cx_sub = maxx;
        if (s->cy_sub < 0) s->cy_sub = 0;
        if (s->cy_sub > maxy) s->cy_sub = maxy;
    }

    int16_t px = (int16_t)(s->cx_sub >> 8);
    int16_t py = (int16_t)(s->cy_sub >> 8);
    if (px != s->cx || py != s->cy) {
        s->cx = px; s->cy = py;
        if (s->btn_primary && !pad_orders_companion(s)) {
            if (!s->dragging) { s->dragging = 1; emit(out, s->player, ARC_ACT_DRAG_BEGIN, 0, px, py); }
            else emit(out, s->player, ARC_ACT_DRAG_MOVE, 0, px, py);
        } else {
            emit(out, s->player, ARC_ACT_CURSOR, 0, px, py);
        }
    }

    /* Camera scroll from the left stick (arrow-key equivalent). */
    if (dt > 0) {
        int32_t sxn = axis_norm(s->axis[ARC_PAD_AXIS_LX], t->scroll_deadzone);
        int32_t syn = axis_norm(s->axis[ARC_PAD_AXIS_LY], t->scroll_deadzone);
        int ssx = s->axis[ARC_PAD_AXIS_LX] < 0 ? -1 : 1;
        int ssy = s->axis[ARC_PAD_AXIS_LY] < 0 ? -1 : 1;
        s->scroll_ax += ssx * sxn * (int32_t)dt;
        s->scroll_ay += ssy * syn * (int32_t)dt;
    }
    int16_t stepx = 0, stepy = 0;
    if (t->scroll_div > 0) {
        stepx = (int16_t)(s->scroll_ax / t->scroll_div);
        s->scroll_ax -= (int32_t)stepx * t->scroll_div;
        stepy = (int16_t)(s->scroll_ay / t->scroll_div);
        s->scroll_ay -= (int32_t)stepy * t->scroll_div;
    }
    if (stepx || stepy) emit(out, s->player, ARC_ACT_SCROLL, 1, stepx, stepy);
}
