/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input/mouse_kbd.h"

void arc_mkb_init(arc_mkb *s, uint8_t player)
{
    s->player = player;
    s->cx = s->cy = 0;
    s->btn_primary = 0;
    s->btn_secondary = 0;
    s->dragging = 0;
    s->lshift = 0;
    s->prim_mod = 0;
    s->scroll_keys = 0;
}

/* Scroll direction code (1=up 2=down 3=left 4=right) -> direction bit (0..3). */
static uint8_t scroll_bit(uint16_t dir)
{
    return (dir >= 1 && dir <= 4) ? (uint8_t)(1u << (dir - 1)) : 0;
}

static void emit(arc_action_queue *out, uint8_t player, uint8_t type,
                 uint16_t code, int16_t x, int16_t y)
{
    arc_action a = { type, player, code, x, y };
    arc_action_push(out, a);
}

/* Emit a bound discrete action (menu/hotkey/pause) on a key/button down. Scroll
 * is handled separately as a held state (see arc_mkb_feed/arc_mkb_update). */
static void emit_bind(arc_action_queue *out, uint8_t player, const arc_bind *bind)
{
    switch (bind->type) {
    case ARC_ACT_MENU:
    case ARC_ACT_HOTKEY:
        emit(out, player, bind->type, bind->code, 0, 0);
        break;
    case ARC_ACT_PAUSE:
        emit(out, player, ARC_ACT_PAUSE, 0, 0, 0);
        break;
    default: break;
    }
}

void arc_mkb_feed(arc_mkb *s, const arc_input_event *e,
                  const arc_bindings *b, arc_action_queue *out)
{
    switch (e->type) {
    case ARC_EV_MOUSE_MOTION:
        s->cx = (int16_t)e->x;
        s->cy = (int16_t)e->y;
        if (s->btn_primary) {
            if (!s->dragging) { s->dragging = 1; emit(out, s->player, ARC_ACT_DRAG_BEGIN, 0, s->cx, s->cy); }
            else emit(out, s->player, ARC_ACT_DRAG_MOVE, 0, s->cx, s->cy);
        } else {
            emit(out, s->player, ARC_ACT_CURSOR, 0, s->cx, s->cy);
        }
        break;

    case ARC_EV_MOUSE_BUTTON: {
        if (e->code >= ARC_MOUSE_BTN_COUNT) break;
        /* Button events carry their own render-space coordinates (the SDL adapter
         * maps them). Adopt them before emitting so a click lands at the pointer
         * even with no preceding motion -- otherwise the first click targets the
         * init position (0,0) and clicks after a viewport change use stale coords
         * (codex review). */
        s->cx = (int16_t)e->x;
        s->cy = (int16_t)e->y;
        const arc_bind *bind = &b->mouse[e->code];
        uint8_t bit = (uint8_t)(1u << e->code);
        /* A click pressed while shift is held keeps addressing P2 until release:
         * the modifier is sampled on the down edge and repeated on the up edge,
         * so releasing shift mid-click cannot flip the routing (B-112). */
        uint16_t prim_mod = (uint16_t)(s->lshift ? ARC_PRIM_MOD_SHIFT : 0);
        if (e->value) { /* down edge */
            if (bind->type == ARC_ACT_PRIMARY_DOWN) {
                /* Emit DOWN only on the first physical button to take the role;
                 * further buttons bound to primary just join the mask so the role
                 * stays held until the last of them releases (codex, as the
                 * gamepad translator does). */
                if (s->btn_primary == 0) {
                    emit(out, s->player, ARC_ACT_PRIMARY_DOWN, prim_mod, s->cx, s->cy);
                    s->prim_mod = (uint8_t)prim_mod;
                }
                s->btn_primary |= bit;
            } else if (bind->type == ARC_ACT_SECONDARY_DOWN) {
                if (s->btn_secondary == 0) emit(out, s->player, ARC_ACT_SECONDARY_DOWN, 0, s->cx, s->cy);
                s->btn_secondary |= bit;
            } else {
                emit_bind(out, s->player, bind);
            }
        } else { /* up edge: release whichever role this physical button held */
            if (s->btn_primary & bit) {
                s->btn_primary &= (uint8_t)~bit;
                if (s->btn_primary == 0) {
                    if (s->dragging) { s->dragging = 0; emit(out, s->player, ARC_ACT_DRAG_END, 0, s->cx, s->cy); }
                    else emit(out, s->player, ARC_ACT_PRIMARY_UP, s->prim_mod, s->cx, s->cy);
                }
            }
            if (s->btn_secondary & bit) {
                s->btn_secondary &= (uint8_t)~bit;
                if (s->btn_secondary == 0) emit(out, s->player, ARC_ACT_SECONDARY_UP, 0, s->cx, s->cy);
            }
        }
        break;
    }

    case ARC_EV_MOUSE_WHEEL:
        emit(out, s->player, ARC_ACT_SCROLL, 0, (int16_t)e->x, (int16_t)e->y);
        break;

    case ARC_EV_KEY: {
        if (e->code >= ARC_KEY_COUNT) break;
        /* Track the physical left-shift state on both edges so primary clicks
         * can carry ARC_PRIM_MOD_SHIFT (B-112); the bound action still fires. */
        if (e->code == ARC_KEY_LSHIFT) s->lshift = e->value ? 1 : 0;
        const arc_bind *bind = &b->key[e->code];
        uint64_t kbit = UINT64_C(1) << e->code;
        if (bind->type == ARC_ACT_SCROLL) {
            /* Scroll is a held state. Track the physical key, not the direction:
             * two keys bound to the same direction must both be released before
             * scrolling stops (codex). arc_mkb_update derives the live direction
             * set from the held keys each tick. */
            if (e->value) s->scroll_keys |= kbit;
            else          s->scroll_keys &= ~kbit;
            break;
        }
        if (!e->value) break; /* other keys: down edge only */
        emit_bind(out, s->player, bind);
        break;
    }

    default:
        break;
    }
}

void arc_mkb_update(arc_mkb *s, uint32_t now_ms,
                    const arc_bindings *b, arc_action_queue *out)
{
    (void)now_ms;
    if (!s->scroll_keys) return;
    /* Fold every held scroll key into its bound direction. Deriving directions
     * from the physical keys here (rather than a shared direction mask) is what
     * keeps two keys bound to the same direction independent (codex). */
    uint8_t dirs = 0;
    for (uint16_t k = 0; k < ARC_KEY_COUNT; k++) {
        if (!(s->scroll_keys & (UINT64_C(1) << k))) continue;
        if (b->key[k].type == ARC_ACT_SCROLL) dirs |= scroll_bit(b->key[k].code);
    }
    if (!dirs) return;
    int16_t dx = 0, dy = 0;
    if (dirs & (1u << 0)) dy -= 1; /* up */
    if (dirs & (1u << 1)) dy += 1; /* down */
    if (dirs & (1u << 2)) dx -= 1; /* left */
    if (dirs & (1u << 3)) dx += 1; /* right */
    if (dx || dy) emit(out, s->player, ARC_ACT_SCROLL, 0, dx, dy);
}
