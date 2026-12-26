/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Script-created map objects — implementation (ARC-06, audit #1 part 2). */
#include "game/objact.h"

#include <string.h>

#include "map/objfield.h"

void arc_objact_init(arc_objact_table *t)
{
    if (!t) return;
    memset(t, 0, sizeof *t);
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        t->objs[i].map_slot = -1;
    }
}

static arc_objact_obj *live(arc_objact_table *t, int32_t handle)
{
    int i = arc_objact_find(t, handle);
    return (i >= 0) ? &t->objs[i] : NULL;
}

int arc_objact_find(const arc_objact_table *t, int32_t handle)
{
    if (!t || !ARC_OBJACT_HANDLE(handle)) return -1;
    uint32_t h = (uint32_t)handle;
    int slot = (int)(h & 0x3Fu);                    /* slot bits 0..5        */
    const arc_objact_obj *o = &t->objs[slot];
    if (!o->active || o->handle != handle) return -1;   /* stale generation */
    return slot;
}

int32_t arc_objact_spawn(arc_objact_table *t, int32_t proto_id, uint32_t art_id,
                         int32_t tx, int32_t ty)
{
    if (!t) return 0;
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        arc_objact_obj *o = &t->objs[i];
        if (o->active) continue;
        uint32_t gen = o->gen + 1u;                     /* bump generation   */
        if (gen > ARC_OBJACT_MAX_GEN) continue;  /* slot retired: no wrap-al.
                                                  * (gate P2) — a stale handle
                                                  * must NEVER become valid  */
        memset(o, 0, sizeof *o);
        o->active   = 1;
        o->gen      = gen;
        o->handle   = (int32_t)(ARC_OBJACT_HANDLE_BASE |
                                (gen << 6) | (uint32_t)i);
        o->proto_id = proto_id;
        o->art_id   = art_id;
        o->tx       = tx;
        o->ty       = ty;
        o->flags    = ARC_OBJ_FLAG_DYNAMIC;   /* script-spawned, not static  */
        o->map_slot = -1;
        t->spawned++;
        return o->handle;
    }
    return 0;                                            /* full: fail closed */
}

int arc_objact_get(const arc_objact_table *t, int32_t handle, arc_objact_obj *out)
{
    int i = arc_objact_find(t, handle);
    if (i < 0 || !out) return -1;
    *out = t->objs[i];
    return 0;
}

int arc_objact_destroy(arc_objact_table *t, int32_t handle)
{
    arc_objact_obj *o = live(t, handle);
    if (!o) return -1;
    o->flags |= ARC_OBJ_FLAG_DESTROYED;
    o->active = 0;                 /* gen stays; next spawn bumps it         */
    t->destroyed++;
    return 0;
}

int arc_objact_teleport(arc_objact_table *t, int32_t handle, int32_t tx, int32_t ty)
{
    arc_objact_obj *o = live(t, handle);
    if (!o) return -1;
    o->tx = tx;
    o->ty = ty;
    o->flags |= ARC_OBJ_FLAG_TELEPORTED;
    t->teleports++;
    return 0;
}

int arc_objact_set_flags(arc_objact_table *t, int32_t handle,
                         uint32_t set_mask, uint32_t clear_mask)
{
    arc_objact_obj *o = live(t, handle);
    if (!o) return -1;
    o->flags = (o->flags | set_mask) & ~clear_mask;
    t->flag_writes++;
    return 0;
}

int arc_objact_toggle_flags(arc_objact_table *t, int32_t handle, uint32_t mask)
{
    arc_objact_obj *o = live(t, handle);
    if (!o) return -1;
    o->flags ^= mask;
    t->flag_writes++;
    return 0;
}

int arc_objact_set_locked(arc_objact_table *t, int32_t handle, int locked)
{
    arc_objact_obj *o = live(t, handle);
    if (!o) return -1;
    o->locked = locked ? 1u : 0u;
    t->flag_writes++;
    return 0;
}

int arc_objact_change_art(arc_objact_table *t, int32_t handle, uint32_t art_id)
{
    arc_objact_obj *o = live(t, handle);
    if (!o) return -1;
    o->art_id = art_id;
    t->art_changes++;
    return 0;
}

int arc_objact_note_sound(arc_objact_table *t, int32_t handle)
{
    if (!live(t, handle)) return -1;
    t->sounds_played++;
    return 0;
}

int arc_objact_count(const arc_objact_table *t)
{
    if (!t) return 0;
    int n = 0;
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        if (t->objs[i].active) n++;
    }
    return n;
}
