/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR condition evaluator: all 53 SCT_* opcodes against engine state (ARC-05,
 * docs/spec/script-vm.md §5.1 — names are facts, effects UNVERIFIED unless a
 * spec section is cited; every inference below is NAMED as such).
 *
 * The D-054 VM keeps condition opcodes whose effect is not fully determined by
 * the §6 variable model out of the firm interpreter and routes them to the
 * host's eval_condition callback. This module IS that host half (B-062): a
 * complete, deterministic, integer-only (D-025/D-026) evaluation of every SCT
 * in 0..52 against an explicit, caller-maintained engine-state view — no
 * stub-true/stub-false: a condition answers from the bound state, and state
 * that is absent (object not in the table, index out of bounds) evaluates
 * FALSE, fail-closed, which is a real answer about the world, not a guess.
 *
 * Ownership split (ARC-05, campaign composition order):
 *   - quest store (SA-14): SCT 6/7 (Pc/GlobalQuestState) and 40/41 (rumors).
 *     arc_cond_eval does NOT duplicate quest state — it returns 0 (not mine)
 *     for those four so the quest store stays the single authority.
 *   - this module: every other SCT in 0..52, including the five the VM treats
 *     as firm (0/3/4/5/43) so direct hosts (e.g. a DSL bridge) get one total
 *     evaluator; through arc_vm_fire the firm interpreter answers first.
 *
 * OPERAND CONVENTION (SA-06 §4; the per-opcode signature is not in the file).
 * Slot 0 is the SFO focus object (resolved through arc_vm_focus -> the host's
 * resolve_focus), slots 1..2 are SVT scalars read via arc_vm_value (against
 * the live §6 scopes), matching the campaign host's existing hook convention
 * (campaign.c eval_has_gold: focus slot 0, amount slot 1). Flag-index operands
 * (LocalFlag/GlobalFlag/SectorIsBlocked) read the RAW value[0]/value[1] word,
 * exactly like the firm interpreter's ARC_OPK_INDEX slots. */
#ifndef ARCPORT_SCRIPT_COND_H
#define ARCPORT_SCRIPT_COND_H

#include <stdint.h>

#include "script/scr.h"
#include "script/vm.h"

/* --- per-object status bits (boolean state; effect names per §5.1) --------- */
enum {
    ARC_COF_MET_PC          = 1u <<  0,  /* ObjMetPcBefore (10)                  */
    ARC_COF_BAD_ASSOCIATES  = 1u <<  1,  /* ObjHasBadAssociates (11)             */
    ARC_COF_POLYMORPHED     = 1u <<  2,  /* ObjIsPolymorphed (12)                */
    ARC_COF_SHRUNK          = 1u <<  3,  /* ObjIsShrunk (13)                     */
    ARC_COF_BODY_SPELL      = 1u <<  4,  /* ObjHasBodySpell (14)                 */
    ARC_COF_INVISIBLE       = 1u <<  5,  /* ObjIsInvisible (15)                  */
    ARC_COF_MIRROR_IMAGE    = 1u <<  6,  /* ObjHasMirrorImage (16)               */
    ARC_COF_FOLLOWING_PC    = 1u <<  7,  /* IsFollowingPc (18)                   */
    ARC_COF_DEAD            = 1u <<  8,  /* ObjIsDead (22)                       */
    ARC_COF_CAN_OPEN_CONT   = 1u <<  9,  /* ObjCanOpenContainer (24)             */
    ARC_COF_SURRENDERED     = 1u << 10,  /* ObjHasSurrendered (25)               */
    ARC_COF_IN_DIALOG       = 1u << 11,  /* ObjIsInDialog (26)                   */
    ARC_COF_SWITCHED_OFF    = 1u << 12,  /* ObjIsSwitchedOff (27)                */
    ARC_COF_INVULNERABLE    = 1u << 13,  /* ObjIsInvulnerable (30)               */
    ARC_COF_IN_COMBAT       = 1u << 14,  /* ObjIsInCombat (31)                   */
    ARC_COF_OPEN            = 1u << 15,  /* ObjIsOpen (36)                       */
    ARC_COF_ANIMAL          = 1u << 16,  /* ObjIsAnimal (37)                     */
    ARC_COF_UNDEAD          = 1u << 17,  /* ObjIsUndead (38)                     */
    ARC_COF_JILTED          = 1u << 18,  /* ObjJilted (39)                       */
    ARC_COF_BUSTED          = 1u << 19,  /* ObjIsBusted (42)                     */
    ARC_COF_CAN_OPEN_PORTAL = 1u << 20,  /* CanOpenPortal (44)                   */
    ARC_COF_IDENTIFIED      = 1u << 21,  /* Identified (47, item objects)        */
    ARC_COF_PROWLING        = 1u << 22,  /* Prowling (51)                        */
    ARC_COF_WAITING_LEADER  = 1u << 23,  /* WaitingForLeader (52)                */
};

/* Bounded per-object sets (fixed capacity, zero heap). Excess engine entries
 * simply do not match — fail-closed, counted by nothing here (aggregate
 * census lives in the campaign/VM telemetry). */
#define ARC_COND_SET_SMALL  4   /* bless / curse ids                        */
#define ARC_COND_SET_SPELL  8   /* active spell effects / known spells      */
#define ARC_COND_SET_ITEM   8   /* carried / wieldable item proto ids       */
#define ARC_COND_SET_LOS    4   /* seen / heard object handles (SA-13 feed) */
#define ARC_COND_SET_COLL   4   /* mastered spell-college ids               */

typedef struct {
    int32_t handle;                       /* host object handle (0 = unused)  */
    uint32_t flags;                       /* ARC_COF_* bits                   */
    int32_t gold;                         /* HasGold (2)                      */
    int32_t name_id;                      /* ObjIsNamed (20)                  */
    int32_t monster_type;                 /* ObjIsMonsterOfType (19)          */
    int32_t reputation;                   /* ObjHasReputation (33)            */
    int32_t location_id;                  /* ObjIsAtLocation (32)             */
    int32_t tile_x, tile_y;               /* ObjWithinRange (34)              */
    int32_t followers, follower_cap;      /* ObjHasMaxFollowers (23)          */
    int32_t wield_proto;                  /* ObjIsWieldingItem (21)           */
    int32_t bless[ARC_COND_SET_SMALL];    /* ObjHasBless (8): 0 terminates    */
    int32_t curse[ARC_COND_SET_SMALL];    /* ObjHasCurse (9)                  */
    int32_t spells[ARC_COND_SET_SPELL];   /* ObjIsInfluencedBySpell (35)      */
    int32_t known[ARC_COND_SET_SPELL];    /* KnowsSpell (48)                  */
    int32_t items[ARC_COND_SET_ITEM];     /* ObjHasItemNamed (17)             */
    int32_t colleges[ARC_COND_SET_COLL];  /* MasteredSpellCollege (49)        */
    int32_t sees[ARC_COND_SET_LOS];       /* ObjCanSeeObj (28), SA-13 feed    */
    int32_t hears[ARC_COND_SET_LOS];      /* ObjCanHearObj (29)               */
} arc_cond_obj;

#define ARC_COND_MAX_OBJECTS 32
#define ARC_COND_MAX_SECTORS 16   /* SectorIsBlocked (45) bit space          */

/* --- coverage bits (ARC-05 gate): what the builder truthfully filled ------- */
enum {
    ARC_CWC_TIME      = 1u << 0,   /* hour is real (Daytime)                */
    ARC_CWC_GOLD      = 1u << 1,   /* per-object gold is real (HasGold)     */
    ARC_CWC_OBJECTS   = 1u << 2,   /* registered objects carry full state   */
    ARC_CWC_POSITIONS = 1u << 3,   /* tile_x/tile_y are real (WithinRange)  */
    ARC_CWC_SECTORS   = 1u << 4,   /* sector_blocked bits are real          */
    ARC_CWC_WORLD     = 1u << 5,   /* monstergen/rewield flags are real     */
    ARC_CWC_OBJ_EXTRA = 1u << 6,   /* per-object fields BEYOND the live
                                    * ObjectFlags subset are real: bless/
                                    * curse sets, names, types, wielding,
                                    * reputation, LOS/ears, spell influence.
                                    * ARC-19 (review P1): a live snapshot
                                    * (script/condlive) answers ONLY the
                                    * subset it truthfully maps — these
                                    * conditions stay UNANSWERED until a
                                    * host fills the extra fields.          */
    ARC_CWC_ALL       = 0x7Fu,
};

/* The engine-state view. Maintained by the host (campaign builder callback /
 * tests); read-only here. Integer-only, float-free (D-025). `coverage` marks
 * the ARC_CWC_* groups the builder truthfully filled: a condition needing an
 * unmarked group is NOT answered (arc_cond_eval returns 0), so the caller's
 * fail-closed chain (ext hook -> unresolved halt) runs — never a FALSE
 * invented from empty slots, and never fabricated (0,0) positions. */
typedef struct {
    unsigned      coverage;                 /* ARC_CWC_* mask               */
    int          hour;                    /* Daytime (1): game clock 0..23    */
    int          monstergen_disabled;     /* MonstergenDisabled (46)          */
    int          rewield_pass;            /* ItemsAreBeingRewielded (50)      */
    uint16_t     sector_blocked;          /* SectorIsBlocked (45) bit i       */
    arc_cond_obj objects[ARC_COND_MAX_OBJECTS];
    int          object_count;
} arc_cond_world;

/* Zero the view (no objects, hour 0, nothing blocked). */
void arc_cond_world_init(arc_cond_world *w);

/* Register (or overwrite, when `handle` is already present) one object slot.
 * Returns 0 on success, -1 when the table is full and `handle` is new. The
 * slot is returned for the caller to fill; entries are value-copied. */
arc_cond_obj *arc_cond_add_object(arc_cond_world *w, int32_t handle);

/* Evaluate the condition `call` describes against `w`.
 * Returns 1 and sets *out (0/1) when this opcode is one of the 53 and the
 * world view answers it; returns 0 when the opcode belongs to another owner
 * (SCT 6/7/40/41 -> quest store) or is outside 0..52 — the caller then keeps
 * its own fail-closed path. Never aborts (D-044), never guesses. */
int arc_cond_eval(const arc_vm_call *call, const arc_cond_world *w, int *out);

#endif /* ARCPORT_SCRIPT_COND_H */
