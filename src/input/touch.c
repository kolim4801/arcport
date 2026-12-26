/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input/touch.h"

void arc_touch_init(arc_touch *s, uint8_t player, int render_w, int render_h)
{
    s->player = player;
    s->render_w = render_w > 0 ? render_w : 960;
    s->render_h = render_h > 0 ? render_h : 600;
    s->hold_ms = 200;
    s->two_finger_ms = 330;
    s->slop = 8;
    s->active = 0;
    s->f0_id = s->f1_id = -1;
    s->t_down = 0;
    s->down_x = s->down_y = s->cur_x = s->cur_y = 0;
    s->pressed = s->dragging = s->two_finger = s->moved = 0;
}

static void emit(arc_action_queue *out, uint8_t player, uint8_t type,
                 int16_t x, int16_t y)
{
    arc_action a = { type, player, 0, x, y };
    arc_action_push(out, a);
}

/* A click is a down+up at one point; push it atomically so overflow can never
 * strand the down without its up (which would leave the button stuck). */
static void emit_click(arc_action_queue *out, uint8_t player, uint8_t down,
                       uint8_t up, int16_t x, int16_t y)
{
    arc_action a = { down, player, 0, x, y };
    arc_action b = { up,   player, 0, x, y };
    arc_action_push_pair(out, a, b);
}

static void reset(arc_touch *s)
{
    s->active = 0;
    s->f0_id = s->f1_id = -1;
    s->pressed = s->dragging = s->two_finger = s->moved = 0;
}

static void begin_press(arc_touch *s, arc_action_queue *out)
{
    emit(out, s->player, ARC_ACT_PRIMARY_DOWN, s->down_x, s->down_y);
    s->pressed = 1;
}

void arc_touch_feed(arc_touch *s, const arc_input_event *e, arc_action_queue *out)
{
    if (e->type != ARC_EV_TOUCH) return;
    int32_t id = e->value;
    int16_t x = (int16_t)e->x, y = (int16_t)e->y;

    switch (e->code) {
    case ARC_TOUCH_DOWN:
        if (!s->active) {
            s->active = 1;
            s->f0_id = id;
            s->f1_id = -1;
            s->t_down = e->t_ms;
            s->down_x = s->cur_x = x;
            s->down_y = s->cur_y = y;
            s->pressed = s->dragging = s->two_finger = s->moved = 0;
            emit(out, s->player, ARC_ACT_CURSOR, x, y);
        } else if (s->f1_id < 0 && id != s->f0_id && !s->pressed && !s->moved &&
                   /* !pressed caps the effective window at hold_ms: an armed hold
                      press cannot be retracted, so a later 2nd finger is ignored. */
                   (e->t_ms - s->t_down) <= s->two_finger_ms) {
            s->two_finger = 1;
            s->f1_id = id;
        }
        break;

    case ARC_TOUCH_MOVE:
        if (!s->active || id != s->f0_id) break;
        s->cur_x = x; s->cur_y = y;
        if (!s->moved) {
            int dx = x - s->down_x, dy = y - s->down_y;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            if (dx > s->slop || dy > s->slop) s->moved = 1;
        }
        if (s->two_finger) break; /* movement ignored during right-click gesture */
        if (!s->pressed && s->moved) begin_press(s, out);
        if (s->pressed) {
            if (!s->dragging) { s->dragging = 1; emit(out, s->player, ARC_ACT_DRAG_BEGIN, x, y); }
            else emit(out, s->player, ARC_ACT_DRAG_MOVE, x, y);
        } else {
            emit(out, s->player, ARC_ACT_CURSOR, x, y);
        }
        break;

    case ARC_TOUCH_UP:
        if (!s->active) break;
        if (s->two_finger && (id == s->f0_id || id == s->f1_id)) {
            emit_click(out, s->player, ARC_ACT_SECONDARY_DOWN, ARC_ACT_SECONDARY_UP,
                       s->down_x, s->down_y);
            reset(s);
            break;
        }
        if (id != s->f0_id) break;
        if (s->pressed) {
            if (s->dragging) emit(out, s->player, ARC_ACT_DRAG_END, s->cur_x, s->cur_y);
            else emit(out, s->player, ARC_ACT_PRIMARY_UP, s->cur_x, s->cur_y);
        } else {
            /* no press armed -> a tap (quick, little movement) = left click */
            emit_click(out, s->player, ARC_ACT_PRIMARY_DOWN, ARC_ACT_PRIMARY_UP,
                       s->down_x, s->down_y);
        }
        reset(s);
        break;

    default:
        break;
    }
}

void arc_touch_update(arc_touch *s, uint32_t now_ms, arc_action_queue *out)
{
    if (s->active && !s->two_finger && !s->pressed && !s->moved &&
        (now_ms - s->t_down) >= s->hold_ms) {
        begin_press(s, out); /* hold threshold reached: arm the drag press */
    }
}
