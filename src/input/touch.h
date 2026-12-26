/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Touch translator (B-007, D-011, D-039).
 *
 * Gestures (arcanum-claw touch rules, docs/settings-inventory.md):
 *   - tap               = left click (down then up, within hold time, no move)
 *   - hold then move    = drag (press after ~0.2 s, or as soon as it moves)
 *   - two-finger tap    = right click (second finger within the two-finger window)
 *
 * Window note: the two-finger window is effectively min(hold_ms, two_finger_ms).
 * Once the single-finger hold arms a primary press at hold_ms (~0.2 s), that press
 * has already been emitted and cannot be retracted (the action model has no cancel),
 * so a later second finger is ignored. A two-finger tap must therefore land its
 * second finger before the hold threshold; in practice both fingers land together.
 *
 * All timing is integer milliseconds taken from the fixed clock (event t_ms /
 * update now_ms), never wall-float, so gesture edges are deterministic
 * (D-025/D-026). Positions are already in render space.
 *
 * Per tick: feed() each touch event, then update() once with the current time so
 * a held finger arms the drag press even when no new event arrives. */
#ifndef ARCPORT_INPUT_TOUCH_H
#define ARCPORT_INPUT_TOUCH_H
#include "input/action.h"
#include "input/event.h"

typedef struct {
    uint8_t  player;
    int32_t  render_w, render_h;
    uint32_t hold_ms;       /* long-press/hold threshold (default 200) */
    uint32_t two_finger_ms; /* two-finger tap window (default 330; capped by hold_ms, see header) */
    int32_t  slop;          /* movement px that turns a tap into a drag (default 8) */

    uint8_t  active;        /* a first finger is down */
    int32_t  f0_id, f1_id;  /* tracked finger ids (f1 = -1 if none) */
    uint32_t t_down;        /* first-finger down time (ms) */
    int16_t  down_x, down_y;
    int16_t  cur_x, cur_y;
    uint8_t  pressed;       /* primary press emitted (drag/hold path) */
    uint8_t  dragging;
    uint8_t  two_finger;    /* recognised two-finger (right-click) gesture */
    uint8_t  moved;         /* moved beyond slop */
} arc_touch;

void arc_touch_init(arc_touch *s, uint8_t player, int render_w, int render_h);

void arc_touch_feed(arc_touch *s, const arc_input_event *e, arc_action_queue *out);

/* Arm the hold-drag press once the hold threshold passes with no lift. */
void arc_touch_update(arc_touch *s, uint32_t now_ms, arc_action_queue *out);

#endif /* ARCPORT_INPUT_TOUCH_H */
