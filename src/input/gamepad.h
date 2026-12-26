/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Gamepad translator: virtual cursor + button map (B-007, D-011, D-039).
 *
 * The right stick drives an on-screen cursor; the left stick scrolls the camera
 * (the arcanum-claw mapping, docs/settings-inventory.md). All cursor/scroll math
 * is integer (subpixel fixed-point, x256) so the path is bit-identical across
 * architectures (D-025/D-026) — no float in action state.
 *
 * Buttons are looked up in the bindings, with a hold-modifier layer (RB) for the
 * second function set. A and RT both map to primary; holding primary while the
 * cursor moves becomes a drag.
 *
 * B-114: on the P2 pad the right-stick cursor doubles as the companion target
 * cursor — its primary edges carry ARC_PRIM_MOD_SHIFT (the shift-click routing
 * bit, B-112) and stick motion while primary is held keeps emitting CURSOR
 * instead of dragging, so releasing A confirms the companion target at the
 * final cursor pixel. The P1 pad keeps the plain click/drag model.
 *
 * Usage per logic tick: feed() each pending event, then call update() once with
 * the current fixed-clock time to integrate stick motion into cursor/scroll
 * actions. One instance per player (couch co-op routes pad->player, detect.h). */
#ifndef ARCPORT_INPUT_GAMEPAD_H
#define ARCPORT_INPUT_GAMEPAD_H
#include "input/action.h"
#include "input/event.h"
#include "input/bindings.h"

typedef struct {
    uint8_t  player;
    int32_t  render_w, render_h;
    int32_t  axis[ARC_PAD_AXIS_COUNT]; /* latest raw stick values */
    int64_t  cx_sub, cy_sub;           /* cursor position, subpixels (x256) */
    int16_t  cx, cy;                   /* last emitted cursor pixel */
    int32_t  ramp;                     /* acceleration ramp, x256 (>=256) */
    int32_t  scroll_ax, scroll_ay;     /* sub-step scroll accumulators */
    uint32_t last_ms;
    uint32_t btn_primary;              /* bitmask: buttons currently holding primary */
    uint32_t btn_secondary;            /* bitmask: buttons currently holding secondary */
    uint8_t  mod_held;                 /* modifier button down */
    uint8_t  dragging;                 /* primary held + cursor moved */
    uint8_t  have_last;                /* last_ms valid */
} arc_pad;

void arc_pad_init(arc_pad *s, uint8_t player, int render_w, int render_h);

/* Feed one abstract event (pad buttons/axes). Cursor motion is produced by
 * update(), not here. */
void arc_pad_feed(arc_pad *s, const arc_input_event *e,
                  const arc_bindings *b, arc_action_queue *out);

/* Integrate stick state up to `now_ms` (fixed clock) into cursor/scroll/drag
 * actions. Call once per logic tick after feeding events. */
void arc_pad_update(arc_pad *s, uint32_t now_ms,
                    const arc_bindings *b, arc_action_queue *out);

#endif /* ARCPORT_INPUT_GAMEPAD_H */
