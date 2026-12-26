/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Live engine-state -> §5.1 condition-world builder (ARC-19, audit #1).
 *
 * arc_cond_live_fill maps the LIVE session state a host actually tracks
 * (game clock, party gold/HP/presence, party tile positions, real PC item
 * instances, script spawns, map mobs) into the arc_cond_world view used by
 * script/cond.c — so conditions evaluate against HOST DATA instead of an
 * empty time-only snapshot. COVERAGE-HONEST (ARC-05): an ARC_CWC_* bit is
 * only set when the corresponding group was truthfully filled; groups the
 * caller does not supply (sectors, monstergen/rewield, LOS feeds...) stay
 * unmarked and their conditions keep the caller's fail-closed chain. Pure,
 * deterministic, integer-only, zero heap (D-025/D-026). No game data. */
#ifndef ARCPORT_SCRIPT_CONDLIVE_H
#define ARCPORT_SCRIPT_CONDLIVE_H

#include <stdint.h>

#include "script/cond.h"

/* One live world object (script spawn or map mob). `oflags` carries the
 * engine's REAL ArcNET ObjectFlags bits (map/objfield.h); only bits with a
 * documented ARC_COF_* counterpart are mapped, everything else is dropped
 * (never guessed). */
typedef struct {
    int32_t  handle;   /* host object handle (unique id space)              */
    int32_t  tx, ty;   /* real world tile position                          */
    uint32_t oflags;   /* ARC_OBJ_FLAG_* bits (map/objfield.h)              */
} arc_condlive_obj;

/* What the host truthfully tracks this frame. Pointers are borrowed (read
 * during the fill only); all fields optional — zeroed groups are simply not
 * covered. */
typedef struct {
    int      have_time;                  /* hour is real                     */
    int      hour;                       /* game clock 0..23                 */
    int      have_party;                 /* party state below is real        */
    int32_t  pc_handle, p2_handle;       /* PC / companion object handles    */
    int32_t  pc_gold;                    /* HasGold for the PC               */
    int      pc_dead, p2_dead;           /* ObjIsDead from live HP           */
    int      p2_following;               /* IsFollowingPc for the companion  */
    int32_t  pc_tx, pc_ty, p2_tx, p2_ty; /* live walk tiles (WithinRange)    */
    const int32_t *pc_items;             /* .pro ids REALLY carried (ARC-01) */
    int      pc_item_count;
    const arc_condlive_obj *objs;        /* live spawns + map mobs           */
    int      obj_count;
} arc_condlive_src;

/* (Re)build `*w` from `src`. Always answers 1 (the view is filled to the
 * extent the source allows); a NULL w/src answers 0. Bounded: at most
 * ARC_COND_MAX_OBJECTS objects land in the table — excess engine entries
 * simply do not match (fail-closed bounded set, cond.h). */
int arc_cond_live_fill(arc_cond_world *w, const arc_condlive_src *src);

#endif /* ARCPORT_SCRIPT_CONDLIVE_H */
