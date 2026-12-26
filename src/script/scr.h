/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR compiled-event-script reader (SA-06, docs/spec/script-vm.md), B-033/B-062.
 *
 * A `.scr` is a fixed-size record table: a 64-byte prefix followed by
 * `num_entries` x 132-byte condition/then-action/else-action entries (each
 * action 44 bytes, each condition/action carrying 8 (op_type u8, op_value i32)
 * operand slots). This reader validates the byte layout (SA-06 §2-§3) with
 * strict bounds checks and returns error codes (never aborts), mirroring the
 * src/fmt readers (D-044).
 *
 * Operands are kept as RAW (op_type, op_value) pairs: the per-opcode operand
 * signature (which slot is an SVT value vs an SFO focus object) is the central
 * unknown of this spike (SA-06 §4 / B-062, spike S1a) and is NOT encoded in the
 * file, so the reader never interprets them — exactly as the ART reader keeps a
 * file-order frame index (A6) and the PRO reader stops on an unknown bit (P1).
 * Interpretation lives in vm.{c,h} behind a documented, provisional convention.
 *
 * The parsed script owns a copy of the input bytes, so it stays valid after the
 * caller frees its buffer, and entries are decoded on demand (zero heap per
 * decode) into caller-supplied structs — the VM touches no heap per fire. */
#ifndef ARCPORT_SCRIPT_SCR_H
#define ARCPORT_SCRIPT_SCR_H

#include <stddef.h>
#include <stdint.h>

/* Return codes. 0 on success, negative on failure (never abort, D-044). */
enum {
    ARC_SCR_OK     =  0,
    ARC_SCR_EINVAL = -1,  /* NULL / bad argument                               */
    ARC_SCR_ETRUNC = -2,  /* buffer too small / entries run past the end       */
    ARC_SCR_ERANGE = -3,  /* num_entries negative / size accounting impossible  */
    ARC_SCR_ENOMEM = -4,  /* allocation failed (owns a copy of the file)       */
};
const char *arc_scr_strerror(int code);   /* short static string, never NULL   */

/* --- byte-layout constants (SA-06 §2-§3; facts) --------------------------- */
#define ARC_SCR_PREFIX_BYTES   64     /* 0x40: fixed prefix, entries start here */
#define ARC_SCR_ENTRY_BYTES    132    /* 0x84: one ScriptCondition entry        */
#define ARC_SCR_ACTION_BYTES   44     /* 0x2C: one ScriptAction                 */
#define ARC_SCR_NOPERANDS      8      /* operand slots per condition/action     */
#define ARC_SCR_DESC_BYTES     40     /* description[40] field width            */

/* --- SCT: condition opcodes (SA-06 §5.1; names facts, effects UNVERIFIED) -- */
enum {
    SCT_TRUE = 0, SCT_DAYTIME, SCT_HAS_GOLD, SCT_LOCAL_FLAG, SCT_EQ, SCT_LE,
    SCT_PC_QUEST_STATE, SCT_GLOBAL_QUEST_STATE, SCT_OBJ_HAS_BLESS,
    SCT_OBJ_HAS_CURSE, SCT_OBJ_MET_PC_BEFORE, SCT_OBJ_HAS_BAD_ASSOCIATES,
    SCT_OBJ_IS_POLYMORPHED, SCT_OBJ_IS_SHRUNK, SCT_OBJ_HAS_BODY_SPELL,
    SCT_OBJ_IS_INVISIBLE, SCT_OBJ_HAS_MIRROR_IMAGE, SCT_OBJ_HAS_ITEM_NAMED,
    SCT_IS_FOLLOWING_PC, SCT_OBJ_IS_MONSTER_OF_TYPE, SCT_OBJ_IS_NAMED,
    SCT_OBJ_IS_WIELDING_ITEM, SCT_OBJ_IS_DEAD, SCT_OBJ_HAS_MAX_FOLLOWERS,
    SCT_OBJ_CAN_OPEN_CONTAINER, SCT_OBJ_HAS_SURRENDERED, SCT_OBJ_IS_IN_DIALOG,
    SCT_OBJ_IS_SWITCHED_OFF, SCT_OBJ_CAN_SEE_OBJ, SCT_OBJ_CAN_HEAR_OBJ,
    SCT_OBJ_IS_INVULNERABLE, SCT_OBJ_IS_IN_COMBAT, SCT_OBJ_IS_AT_LOCATION,
    SCT_OBJ_HAS_REPUTATION, SCT_OBJ_WITHIN_RANGE, SCT_OBJ_IS_INFLUENCED_BY_SPELL,
    SCT_OBJ_IS_OPEN, SCT_OBJ_IS_ANIMAL, SCT_OBJ_IS_UNDEAD, SCT_OBJ_JILTED,
    SCT_RUMOR_KNOWN, SCT_RUMOR_QUELLED, SCT_OBJ_IS_BUSTED, SCT_GLOBAL_FLAG,
    SCT_CAN_OPEN_PORTAL, SCT_SECTOR_IS_BLOCKED, SCT_MONSTERGEN_DISABLED,
    SCT_IDENTIFIED, SCT_KNOWS_SPELL, SCT_MASTERED_SPELL_COLLEGE,
    SCT_ITEMS_ARE_BEING_REWIELDED, SCT_PROWLING, SCT_WAITING_FOR_LEADER,
    SCT_COUNT    /* 53: one past the last defined SCT (0..52) */
};

/* --- SAT: action opcodes (SA-06 §5.2; names facts, effects UNVERIFIED) ----
 * Only the symbolic names needed by the VM's firm opcodes are given constants;
 * the full numeric range 0..141 is validated by SAT_COUNT. */
enum {
    SAT_DO_NOTHING = 0,
    SAT_RETURN_AND_SKIP_DEFAULT = 1,
    SAT_RETURN_AND_RUN_DEFAULT = 2,
    SAT_GOTO = 3,
    SAT_DIALOG = 4,
    SAT_SET_LOCAL_FLAG = 8,
    SAT_CLEAR_LOCAL_FLAG = 9,
    SAT_ASSIGN_NUM = 10,
    SAT_ADD = 11,
    SAT_SUBTRACT = 12,
    SAT_MULTIPLY = 13,
    SAT_DIVIDE = 14,
    SAT_LOOP_FOR = 18,
    SAT_LOOP_END = 19,
    SAT_LOOP_BREAK = 20,
    SAT_FLOAT_LINE = 23,
    SAT_PRINT_LINE = 24,
    SAT_RANDOM = 37,
    SAT_GET_STORY_STATE = 42,
    SAT_SET_STORY_STATE = 43,
    /* ARC-07 (audit #1 part 3): quest/story/world + actor actions with a real
     * engine subsystem behind them. Values are the SA-06 §5.2 table positions
     * (docs/spec/script-vm.md §5.2). */
    SAT_REMOVE_THIS_SCRIPT = 5,
    SAT_CRITTER_FOLLOW = 21,
    SAT_CRITTER_DISBAND = 22,
    SAT_GET_REACTION = 29,
    SAT_SET_REACTION = 30,
    SAT_ADJUST_REACTION = 31,
    SAT_ATTACK = 36,
    SAT_CAST_SPELL = 48,
    SAT_CAST_SPELL_ON = 61,
    SAT_ADD_REPUTATION = 72,
    SAT_REMOVE_REPUTATION = 73,
    SAT_GET_DAY_SINCE_STARTUP = 96,
    SAT_GET_CURRENT_HOUR = 97,
    SAT_GET_CURRENT_MINUTE = 98,
    SAT_GET_HOURS_SINCE_STARTUP = 105,
    SAT_GET_HIT_POINTS = 107,
    SAT_GET_FATIGUE_POINTS = 108,
    SAT_UNFOG_TOWNMAP = 113,
    SAT_GRANT_ONE_FATE_POINT = 117,
    SAT_HEAL_POISON = 128,
    SAT_START_SCHEMATIC_UI = 129,
    SAT_STOP_SPELL = 130,
    SAT_SET_FACTION = 134,
    SAT_SET_GLOBAL_FLAG = 100,
    SAT_CLEAR_GLOBAL_FLAG = 101,
    SAT_COUNT = 142   /* one past the last defined SAT (0..141) */
};

/* --- SVT: value-type operand tag (SA-06 §4) -------------------------------- */
enum {
    SVT_COUNTER = 0, SVT_GLOBAL_VAR = 1, SVT_LOCAL_VAR = 2, SVT_NUMBER = 3,
    SVT_GLOBAL_FLAG = 4, SVT_PC_VAR = 5, SVT_PC_FLAG = 6
};

/* --- SFO: focus-object operand tag (SA-06 §4) ------------------------------ */
enum {
    SFO_TRIGGERER = 0, SFO_ATTACHEE = 1, SFO_EVERY_FOLLOWER, SFO_ANY_FOLLOWER,
    SFO_EVERYONE_IN_PARTY, SFO_ANYONE_IN_PARTY, SFO_EVERYONE_IN_TEAM,
    SFO_ANYONE_IN_TEAM, SFO_EVERYONE_IN_VICINITY, SFO_ANYONE_IN_VICINITY,
    SFO_CURRENT_LOOPED_OBJECT, SFO_LOCAL_OBJECT, SFO_EXTRA_OBJECT,
    SFO_EVERYONE_IN_GROUP, SFO_ANYONE_IN_GROUP, SFO_EVERY_SCENERY_IN_VICINITY,
    SFO_ANY_SCENERY_IN_VICINITY, SFO_EVERY_CONTAINER_IN_VICINITY,
    SFO_ANY_CONTAINER_IN_VICINITY, SFO_EVERY_PORTAL_IN_VICINITY,
    SFO_ANY_PORTAL_IN_VICINITY, SFO_PLAYER, SFO_EVERY_ITEM_IN_VICINITY,
    SFO_ANY_ITEM_IN_VICINITY, SFO_COUNT   /* 24 */
};

/* --- SAP: attachment points (SA-06 §7.1) ----------------------------------- */
enum {
    SAP_EXAMINE = 0, SAP_USE, SAP_DESTROY, SAP_UNLOCK, SAP_GET, SAP_DROP,
    SAP_THROW, SAP_HIT, SAP_MISS, SAP_DIALOG, SAP_FIRST_HEARTBEAT,
    SAP_CATCHING_THIEF_PC, SAP_DYING, SAP_ENTER_COMBAT, SAP_EXIT_COMBAT,
    SAP_START_COMBAT, SAP_END_COMBAT, SAP_BUY_OBJECT, SAP_RESURRECT,
    SAP_HEARTBEAT, SAP_LEADER_KILLING, SAP_INSERT_ITEM, SAP_WILL_KOS,
    SAP_TAKING_DAMAGE, SAP_WIELD_ON, SAP_WIELD_OFF, SAP_CRITTER_HITS,
    SAP_NEW_SECTOR, SAP_REMOVE_ITEM, SAP_LEADER_SLEEPING, SAP_BUST,
    SAP_DIALOG_OVERRIDE, SAP_TRANSFER, SAP_CAUGHT_THIEF, SAP_CRITICAL_HIT,
    SAP_CRITICAL_MISS, SAP_COUNT   /* 36 */
};

/* --- SF: script behaviour flags (SA-06 §8, field at 0x30) ------------------ */
enum {
    SF_NONMAGICAL_TRAP = 0x0001, SF_MAGICAL_TRAP = 0x0002,
    SF_AUTO_REMOVING = 0x0004, SF_DEATH_SPEECH = 0x0008,
    SF_SURRENDER_SPEECH = 0x0010, SF_RADIUS_TWO = 0x0020,
    SF_RADIUS_THREE = 0x0040, SF_RADIUS_FIVE = 0x0080,
    SF_TELEPORT_TRIGGER = 0x0100,
    SF_KNOWN_MASK = 0x01FF   /* bits above 8 are undefined (§8) -> flag them    */
};

/* 8 operand slots: a type tag + a value, kept verbatim (SA-06 §4). */
typedef struct {
    uint8_t type[ARC_SCR_NOPERANDS];     /* SVT_* or SFO_* (opcode-specific)    */
    int32_t value[ARC_SCR_NOPERANDS];
} arc_scr_operands;

/* ScriptAction (44 bytes, SA-06 §3.2). */
typedef struct {
    int32_t          type;   /* SAT_* (read as i32; may exceed SAT_COUNT)       */
    arc_scr_operands ops;
} arc_scr_action;

/* ScriptCondition entry (132 bytes, SA-06 §3.1). */
typedef struct {
    int32_t          cond_type;   /* SCT_* (read as i32; may exceed SCT_COUNT)  */
    arc_scr_operands cond;
    arc_scr_action   then_act;
    arc_scr_action   else_act;
} arc_scr_entry;

/* GameObjectScript: the 12-byte object->script attachment element (SA-06 §7.2,
 * = SA-04 §3 ScriptArray element). Durable per-attachment local state. */
typedef struct {
    uint32_t counters;   /* packed local counters/flags (packing UNVERIFIED)    */
    int32_t  flags;      /* per-attachment flags (semantics UNVERIFIED)         */
    int32_t  script_id;  /* script number to run on this point (0 = none)       */
} arc_gos;

/* Read a 12-byte GameObjectScript from buf. Returns ARC_SCR_OK / ETRUNC. */
int arc_gos_parse(const uint8_t *buf, size_t len, arc_gos *out);

typedef struct arc_scr arc_scr;

/* Parse buf/len. On success (*out set), returns ARC_SCR_OK. On a bounds/range
 * error returns a negative code and *out is NULL. The parser owns a copy of the
 * bytes; free with arc_scr_free. */
int  arc_scr_parse(const uint8_t *buf, size_t len, arc_scr **out);
void arc_scr_free(arc_scr *s);

/* Header accessors (SA-06 §2.1). description is NUL-terminated, <= 40 chars. */
const char *arc_scr_description(const arc_scr *s);
uint32_t    arc_scr_flags(const arc_scr *s);         /* SF_* behaviour bits     */
int32_t     arc_scr_num_entries(const arc_scr *s);
int32_t     arc_scr_max_entries(const arc_scr *s);
uint32_t    arc_scr_hdr_flags(const arc_scr *s);     /* runtime scratch (0 disk)*/
uint32_t    arc_scr_hdr_counters(const arc_scr *s);
int32_t     arc_scr_ptr(const arc_scr *s);           /* x86 pointer slot (0 disk)*/
size_t      arc_scr_total(const arc_scr *s);         /* copied byte length      */
size_t      arc_scr_trailing(const arc_scr *s);      /* bytes past the entries  */

/* Decode entry i (0 <= i < num_entries) into *out. Zero heap. */
int arc_scr_entry_at(const arc_scr *s, int32_t i, arc_scr_entry *out);

/* True if the entry is the empty/unused slot (cond True + both actions
 * DoNothing, all operands zero) — SA-06 §3.2. */
int arc_scr_entry_is_empty(const arc_scr_entry *e);

/* Serialize to buf (capacity cap). Writes a NORMALISED prefix (hdr_flags /
 * hdr_counters / ptr = 0, max_entries == num_entries) and the entry region
 * verbatim, per SA-06 §2.1. Returns the number of bytes the script needs; if
 * that exceeds cap (or s is NULL) nothing is written and the needed size is
 * still returned (0 when s is NULL). */
size_t arc_scr_write(const arc_scr *s, uint8_t *buf, size_t cap);

/* SF-flag helpers (SA-06 §8). */
int arc_scr_is_trap(const arc_scr *s);          /* NONMAGICAL or MAGICAL trap   */
int arc_scr_trigger_radius(const arc_scr *s);   /* 2 / 3 / 5 tiles, else 0      */
int arc_scr_has_unknown_flag_bits(const arc_scr *s); /* any bit > 8 set (§8)    */

#endif /* ARCPORT_SCRIPT_SCR_H */
