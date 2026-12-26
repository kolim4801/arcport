/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Mouse + keyboard translator (B-007).
 *
 * Pure: abstract events + bindings -> engine actions. Holds only small integer
 * edge state (cursor position, button-held, drag-in-progress). m+kb always drives
 * P1 (coop.md routing table). */
#ifndef ARCPORT_INPUT_MOUSE_KBD_H
#define ARCPORT_INPUT_MOUSE_KBD_H
#include "input/action.h"
#include "input/event.h"
#include "input/bindings.h"

typedef struct {
    uint8_t player;        /* tag for emitted actions (ARC_P1) */
    int16_t cx, cy;        /* last cursor position (render space) */
    uint8_t btn_primary;   /* physical buttons held that map to primary (bit = arc_mouse_btn) */
    uint8_t btn_secondary; /* physical buttons held that map to secondary */
    uint8_t dragging;      /* drag in progress (primary held + moved) */
    uint8_t lshift;        /* left shift held: primary clicks carry ARC_PRIM_MOD_SHIFT (B-112) */
    uint8_t prim_mod;      /* modifier bits sampled at PRIMARY_DOWN, repeated on PRIMARY_UP */
    uint64_t scroll_keys;  /* physical keys held that are bound to scroll (bit = arc_key) */
} arc_mkb;

void arc_mkb_init(arc_mkb *s, uint8_t player);

/* Translate one abstract event into zero or more actions appended to `out`. */
void arc_mkb_feed(arc_mkb *s, const arc_input_event *e,
                  const arc_bindings *b, arc_action_queue *out);

/* Per-tick update (fixed logic clock). Emits a camera-scroll step for every
 * arrow direction currently held, so a held arrow scrolls continuously (the
 * gamepad's left stick already scrolls per tick in arc_pad_update). Call once
 * per logic tick after feeding that tick's events. */
void arc_mkb_update(arc_mkb *s, uint32_t now_ms,
                    const arc_bindings *b, arc_action_queue *out);

#endif /* ARCPORT_INPUT_MOUSE_KBD_H */
