/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-19 tests (audit #1): the live condition-world builder (script/condlive)
 * maps real host state into the §5.1 view — game clock, party gold/HP/
 * presence/tiles, real PC item instances, spawn ObjectFlags — and marks ONLY
 * the coverage groups it truthfully filled. Conditions then answer from HOST
 * DATA via arc_cond_eval, and uncovered groups stay UNANSWERED (fail-closed
 * chain, ARC-05). Synthetic data only (LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "script/scr.h"
#include "script/vm.h"
#include "script/cond.h"
#include "script/condlive.h"
#include "map/objfield.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Evaluate one SCT against `w` with focus handle `h`, scalar operands v1/v2. */
static int cond_ev(int32_t sct, int32_t h, int32_t v1, int32_t v2,
                   const arc_cond_world *w, int *out)
{
    arc_scr_operands ops;
    memset(&ops, 0, sizeof ops);
    ops.type[0]  = (uint8_t)SFO_TRIGGERER;   /* focus selector = TYPE TAG (§4) */
    ops.value[0] = h;
    ops.type[1]  = (uint8_t)SVT_NUMBER;
    ops.value[1] = v1;
    ops.type[2]  = (uint8_t)SVT_NUMBER;
    ops.value[2] = v2;
    arc_vm_call call;
    memset(&call, 0, sizeof call);
    call.is_action = 0;
    call.opcode    = sct;
    call.triggerer = h;
    call.ops       = &ops;
    return arc_cond_eval(&call, w, out);
}

static void t_empty_source_covers_nothing(void)
{
    arc_cond_world w;
    arc_condlive_src src;
    memset(&src, 0, sizeof src);
    EXPECT(arc_cond_live_fill(&w, &src) == 1);
    EXPECT(w.coverage == 0 && w.object_count == 0);
    /* uncovered groups stay UNANSWERED — the fail-closed chain (ARC-05)    */
    int out = -1;
    EXPECT(cond_ev(SCT_DAYTIME, 1, 0, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_HAS_GOLD, 1, 0, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_SECTOR_IS_BLOCKED, 1, 0, 0, &w, &out) == 0);
}

static void t_party_live_data(void)
{
    arc_condlive_src src;
    memset(&src, 0, sizeof src);
    int32_t items[2] = { 11, 37 };
    src.have_time = 1; src.hour = 9;
    src.have_party = 1;
    src.pc_handle = 1; src.p2_handle = 2;
    src.pc_gold = 250;
    src.p2_dead = 1;
    src.p2_following = 1;
    src.pc_tx = 10; src.pc_ty = 20;
    src.p2_tx = 11; src.p2_ty = 21;
    src.pc_items = items; src.pc_item_count = 2;
    arc_cond_world w;
    EXPECT(arc_cond_live_fill(&w, &src) == 1);
    EXPECT(w.coverage == (ARC_CWC_TIME | ARC_CWC_OBJECTS |
                          ARC_CWC_POSITIONS));
    EXPECT(w.hour == 9 && w.object_count == 2);
    int out = -1;
    /* time / gold / items / following / dead all answer from HOST DATA      */
    EXPECT(cond_ev(SCT_DAYTIME, 1, 0, 0, &w, &out) == 1 && out == 1);
    /* ARC-19 review: GOLD coverage is NOT claimed by the live world (only
     * the PC tracks gold; the party hook answers PC HasGold first) - HasGold
     * stays UNANSWERED here, never a false from zeroed spawn gold. */
    EXPECT(cond_ev(SCT_HAS_GOLD, 1, 200, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_HAS_GOLD, 1, 251, 0, &w, &out) == 0);
    /* ARC-19 review: items are PC-pack data (party hook answers first) -
     * the live world leaves item queries UNANSWERED for every object. */
    EXPECT(cond_ev(SCT_OBJ_HAS_ITEM_NAMED, 1, 37, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_OBJ_HAS_ITEM_NAMED, 1, 99, 0, &w, &out) == 0);
    /* following = party-tracked state (party hook answers first) - the
     * live world leaves following queries UNANSWERED for every object. */
    EXPECT(cond_ev(SCT_IS_FOLLOWING_PC, 2, 0, 0, &w, &out) == 0);
    /* dead = live HP: party data only (party hook answers first) - the
     * live world leaves dead queries UNANSWERED for every object. */
    EXPECT(cond_ev(SCT_OBJ_IS_DEAD, 2, 0, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_OBJ_IS_DEAD, 1, 0, 0, &w, &out) == 0);
    /* positions are REAL: Chebyshev/Euclidean range from live tiles         */
    EXPECT(cond_ev(SCT_OBJ_WITHIN_RANGE, 1, 2, 1, &w, &out) == 1 && out == 0);
    EXPECT(cond_ev(SCT_OBJ_WITHIN_RANGE, 1, 2, 2, &w, &out) == 1 && out == 1);
    /* sectors stay uncovered even with a full party: UNANSWERED             */
    EXPECT(cond_ev(SCT_SECTOR_IS_BLOCKED, 1, 0, 0, &w, &out) == 0);
    /* ARC-19 review P1: EXTRA per-object state (LOS feeds, bless/curse sets,
     * names, types...) is NOT truthfully tracked by the live snapshot —
     * those conditions stay UNANSWERED, never a false from zeroed slots.    */
    EXPECT(cond_ev(SCT_OBJ_CAN_SEE_OBJ, 1, 2, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_OBJ_IS_NAMED, 1, 5, 0, &w, &out) == 0);
}

static void t_obj_flags_and_destroyed(void)
{
    arc_condlive_obj objs[3];
    memset(objs, 0, sizeof objs);
    objs[0].handle = 0x1040; objs[0].tx = 5; objs[0].ty = 6;
    objs[0].oflags = ARC_OBJ_FLAG_INVISIBLE | ARC_OBJ_FLAG_OFF |
                     (1u << 31);                        /* undocumented bit   */
    objs[1].handle = 0x1080; objs[1].tx = 7; objs[1].ty = 8;
    objs[1].oflags = ARC_OBJ_FLAG_DESTROYED;            /* not world state   */
    objs[2].handle = 0x10C0; objs[2].tx = 9; objs[2].ty = 10;
    objs[2].oflags = ARC_OBJ_FLAG_SHRUNK | ARC_OBJ_FLAG_INVULNERABLE;
    arc_condlive_src src;
    memset(&src, 0, sizeof src);
    src.objs = objs; src.obj_count = 3;
    arc_cond_world w;
    EXPECT(arc_cond_live_fill(&w, &src) == 1);
    EXPECT(w.coverage == (ARC_CWC_OBJECTS | ARC_CWC_POSITIONS));
    EXPECT(w.object_count == 2);   /* destroyed entry skipped                */
    int out = -1;
    /* ARC-19 review: status FLAG conditions are world-global coverage - the
     * live world does not track them for EVERY object (party carries no
     * oflags), so they stay UNANSWERED even for spawns with real flags.
     * The documented oflags mapping still fills the fields for future
     * hosts; raw undocumented bits (bit 31) are dropped. */
    EXPECT(cond_ev(SCT_OBJ_IS_INVISIBLE, 0x1040, 0, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_OBJ_IS_SWITCHED_OFF, 0x1040, 0, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_OBJ_IS_SHRUNK, 0x10C0, 0, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_OBJ_IS_INVULNERABLE, 0x10C0, 0, 0, &w, &out) == 0);
    EXPECT(cond_ev(SCT_OBJ_IS_INVISIBLE, 0x1080, 0, 0, &w, &out) == 0);
    /* positions ARE real for every registered object: WithinRange answers */
    EXPECT(cond_ev(SCT_OBJ_WITHIN_RANGE, 0x1040, 0x10C0, 6, &w, &out) == 1 && out == 1);
    EXPECT(cond_ev(SCT_OBJ_WITHIN_RANGE, 0x1040, 0x10C0, 3, &w, &out) == 1 && out == 0);
}

static void t_object_table_is_bounded(void)
{
    arc_condlive_obj objs[ARC_COND_MAX_OBJECTS + 8];
    memset(objs, 0, sizeof objs);
    for (int i = 0; i < ARC_COND_MAX_OBJECTS + 8; i++) {
        objs[i].handle = 0x2000 + (int32_t)i;
        objs[i].tx = i; objs[i].ty = i;
    }
    arc_condlive_src src;
    memset(&src, 0, sizeof src);
    src.objs = objs; src.obj_count = ARC_COND_MAX_OBJECTS + 8;
    arc_cond_world w;
    EXPECT(arc_cond_live_fill(&w, &src) == 1);
    EXPECT(w.object_count == ARC_COND_MAX_OBJECTS);   /* bounded, fail-closed */
    EXPECT(w.coverage == (ARC_CWC_OBJECTS | ARC_CWC_POSITIONS));
}

int main(void)
{
    t_empty_source_covers_nothing();
    t_party_live_data();
    t_obj_flags_and_destroyed();
    t_object_table_is_bounded();
    if (fails) { printf("test_condlive: %d FAILED\n", fails); return 1; }
    printf("test_condlive: OK\n");
    return 0;
}
