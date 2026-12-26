/* SPDX-License-Identifier: GPL-3.0-or-later */
/* See condlive.h (ARC-19). */
#include "script/condlive.h"

#include "map/objfield.h"

/* Map the ArcNET ObjectFlags bits with a documented §5.1 status counterpart
 * onto ARC_COF_* (cond.h). Every other bit is intentionally dropped — the
 * builder never invents status it does not track. */
static uint32_t cof_from_oflags(uint32_t f)
{
    uint32_t cof = 0;
    if (f & ARC_OBJ_FLAG_OFF)          { cof |= ARC_COF_SWITCHED_OFF; }
    if (f & ARC_OBJ_FLAG_INVISIBLE)    { cof |= ARC_COF_INVISIBLE;    }
    if (f & ARC_OBJ_FLAG_SHRUNK)       { cof |= ARC_COF_SHRUNK;       }
    if (f & ARC_OBJ_FLAG_INVULNERABLE) { cof |= ARC_COF_INVULNERABLE; }
    return cof;
}

int arc_cond_live_fill(arc_cond_world *w, const arc_condlive_src *src)
{
    if (!w || !src) { return 0; }
    arc_cond_world_init(w);
    if (src->have_time) {
        w->hour = src->hour;
        w->coverage |= ARC_CWC_TIME;
    }
    if (src->have_party) {
        arc_cond_obj *pc = arc_cond_add_object(w, src->pc_handle);
        if (pc) {
            pc->gold = src->pc_gold;
            if (src->pc_dead) { pc->flags |= ARC_COF_DEAD; }
            pc->tile_x = src->pc_tx;
            pc->tile_y = src->pc_ty;
            for (int i = 0; i < src->pc_item_count && i < ARC_COND_SET_ITEM; i++) {
                pc->items[i] = src->pc_items[i];
            }
            w->coverage |= ARC_CWC_OBJECTS | ARC_CWC_POSITIONS;
        }
        arc_cond_obj *p2 = arc_cond_add_object(w, src->p2_handle);
        if (p2) {
            if (src->p2_following) { p2->flags |= ARC_COF_FOLLOWING_PC; }
            if (src->p2_dead)      { p2->flags |= ARC_COF_DEAD; }
            p2->tile_x = src->p2_tx;
            p2->tile_y = src->p2_ty;
            w->coverage |= ARC_CWC_OBJECTS | ARC_CWC_POSITIONS;
        }
    }
    for (int i = 0; i < src->obj_count; i++) {
        /* destroyed / handle-less entries are not world state: skipped      */
        if (src->objs[i].handle == 0 ||
            (src->objs[i].oflags & ARC_OBJ_FLAG_DESTROYED)) { continue; }
        arc_cond_obj *o = arc_cond_add_object(w, src->objs[i].handle);
        if (!o) { break; }   /* table full: bounded, fail-closed (cond.h)   */
        o->flags |= cof_from_oflags(src->objs[i].oflags);
        o->tile_x = src->objs[i].tx;
        o->tile_y = src->objs[i].ty;
        w->coverage |= ARC_CWC_OBJECTS | ARC_CWC_POSITIONS;
    }
    return 1;
}
