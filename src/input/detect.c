/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input/detect.h"

arc_mode_decision arc_detect_decide(const arc_device_inventory *inv)
{
    arc_mode_decision d;
    if (inv->pads > 0) {
        d.primary = ARC_MODE_CONTROLLER;
        d.coactive = 1u << ARC_MODE_CONTROLLER;
        if (inv->touch) d.coactive |= 1u << ARC_MODE_TOUCH; /* handheld (D-018) */
    } else if (inv->touch) {
        d.primary = ARC_MODE_TOUCH;
        d.coactive = 1u << ARC_MODE_TOUCH;
    } else {
        d.primary = ARC_MODE_MKB;
        d.coactive = 1u << ARC_MODE_MKB;
    }
    /* mouse+keyboard, if present, is always available alongside the primary. */
    if (inv->mouse || inv->keyboard) d.coactive |= 1u << ARC_MODE_MKB;
    return d;
}

void arc_pad_roster_init(arc_pad_roster *r)
{
    for (int i = 0; i < ARC_PLAYER_COUNT; i++) r->pad_id[i] = ARC_INPUT_NO_PLAYER;
}

int arc_pad_roster_player_of(const arc_pad_roster *r, int32_t instance_id)
{
    if (instance_id == ARC_INPUT_NO_PLAYER) return ARC_INPUT_NO_PLAYER; /* sentinel never owns a slot */
    for (int i = 0; i < ARC_PLAYER_COUNT; i++)
        if (r->pad_id[i] == instance_id) return i;
    return ARC_INPUT_NO_PLAYER;
}

int arc_pad_roster_add(arc_pad_roster *r, int32_t instance_id)
{
    if (instance_id == ARC_INPUT_NO_PLAYER) return ARC_INPUT_NO_PLAYER; /* reserved sentinel */
    if (arc_pad_roster_player_of(r, instance_id) != ARC_INPUT_NO_PLAYER)
        return ARC_INPUT_NO_PLAYER; /* already assigned */
    for (int i = 0; i < ARC_PLAYER_COUNT; i++) {
        if (r->pad_id[i] == ARC_INPUT_NO_PLAYER) {
            r->pad_id[i] = instance_id;
            return i;
        }
    }
    return ARC_INPUT_NO_PLAYER; /* full */
}

int arc_pad_roster_remove(arc_pad_roster *r, int32_t instance_id)
{
    int p = arc_pad_roster_player_of(r, instance_id);
    if (p != ARC_INPUT_NO_PLAYER) r->pad_id[p] = ARC_INPUT_NO_PLAYER;
    return p;
}

int arc_pad_roster_count(const arc_pad_roster *r)
{
    int n = 0;
    for (int i = 0; i < ARC_PLAYER_COUNT; i++)
        if (r->pad_id[i] != ARC_INPUT_NO_PLAYER) n++;
    return n;
}
