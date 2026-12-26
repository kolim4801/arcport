/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "coop/live_input.h"

void arc_coop_live_init(arc_coop_live *L, int32_t deadzone)
{
    for (int i = 0; i < ARC_PLAYER_COUNT; i++) {
        L->lx[i] = 0;
        L->ly[i] = 0;
        L->dpad[i] = 0;
    }
    L->deadzone = deadzone > 0 ? deadzone : ARC_COOP_STICK_DEADZONE;
}

/* Drop a slot back to neutral (a pad joined or dropped: no stuck movement). */
static void clear_slot(arc_coop_live *L, int player)
{
    if (player >= 0 && player < ARC_PLAYER_COUNT) {
        L->lx[player] = 0;
        L->ly[player] = 0;
        L->dpad[player] = 0;
    }
}

int arc_coop_live_pad_added(arc_coop_live *L, arc_coop_session *s,
                            int32_t instance_id, const arc_coop_world *w)
{
    int player = arc_coop_session_device_added(s, instance_id, w);
    clear_slot(L, player);
    return player;
}

int arc_coop_live_pad_removed(arc_coop_live *L, arc_coop_session *s,
                              int32_t instance_id, const arc_coop_world *w)
{
    int player = arc_coop_session_device_removed(s, instance_id, w);
    clear_slot(L, player);
    return player;
}

void arc_coop_live_feed(arc_coop_live *L, const arc_input_event *e)
{
    int p = e->device;
    if (p < 0 || p >= ARC_PLAYER_COUNT) return;

    if (e->type == ARC_EV_PAD_AXIS) {
        if (e->code == ARC_PAD_AXIS_LX) L->lx[p] = (int16_t)e->value;
        else if (e->code == ARC_PAD_AXIS_LY) L->ly[p] = (int16_t)e->value;
        /* right stick drives the cursor elsewhere (gamepad.c), not movement */
    } else if (e->type == ARC_EV_PAD_BUTTON) {
        int bit;
        switch (e->code) {
        case ARC_PAD_DPAD_UP:    bit = ARC_COOP_DPAD_UP;    break;
        case ARC_PAD_DPAD_DOWN:  bit = ARC_COOP_DPAD_DOWN;  break;
        case ARC_PAD_DPAD_LEFT:  bit = ARC_COOP_DPAD_LEFT;  break;
        case ARC_PAD_DPAD_RIGHT: bit = ARC_COOP_DPAD_RIGHT; break;
        default: return; /* other buttons are not movement */
        }
        if (e->value) L->dpad[p] |= (uint8_t)(1u << bit);
        else          L->dpad[p] &= (uint8_t)~(1u << bit);
    }
}

arc_coop_move arc_coop_live_move(const arc_coop_live *L, int player)
{
    arc_coop_move m = { 0, 0 };
    if (player < 0 || player >= ARC_PLAYER_COUNT) return m;

    int dz = L->deadzone;
    int x = L->lx[player], y = L->ly[player];
    if (x > dz) m.dx = 1; else if (x < -dz) m.dx = -1;
    if (y > dz) m.dy = 1; else if (y < -dz) m.dy = -1; /* +Y (stick down) = south */

    /* Digital dpad is authoritative on an axis when pressed: exactly one of a
     * pair sets the direction; both pressed cancel; neither keeps the stick. */
    unsigned d = L->dpad[player];
    int left  = d & (1u << ARC_COOP_DPAD_LEFT);
    int right = d & (1u << ARC_COOP_DPAD_RIGHT);
    int up    = d & (1u << ARC_COOP_DPAD_UP);
    int down  = d & (1u << ARC_COOP_DPAD_DOWN);
    if (left && !right) m.dx = -1; else if (right && !left) m.dx = 1; else if (left && right) m.dx = 0;
    if (up && !down)    m.dy = -1; else if (down && !up)    m.dy = 1; else if (up && down)    m.dy = 0;
    return m;
}
