/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-09 Magick and Tech core rules (docs/spec/magick-tech.md), B-125 / D-130.
 *
 * Integer-only, float-free (D-025/D-026), libc-only rules module:
 * - MES Rules-table re-parsers for magictech.mes and schematic.mes.
 * - Raw token retention & fail-safe arity handling (T-MT-1..3).
 * - Fatigue cost, free casts, floor policy (block vs collapse) (T-MT-4).
 * - Maintained spell set & fixed-tick fatigue drain with auto-drop (T-MT-5).
 * - Timed effects with SA-12 TimeEvent scheduling & exact-once expiry (T-MT-6).
 * - Aptitude integer maths, deltas, sector bias & cross-penalty (T-MT-7).
 * - Object round-trip & opaque-container fallback on unknown wire types (T-MT-8).
 * - Tech crafting & SA-19 co-op MagicTech routing (T-MT-9).
 */
#ifndef ARCPORT_GAME_MAGICTECH_H
#define ARCPORT_GAME_MAGICTECH_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/mes.h"
#include "fmt/pro.h"
#include "fmt/object.h"
#include "core/timeevent.h"
#include "coop/owned.h"
#include "game/inventory.h"
#include "game/combat.h"

/* --- Return / error codes ------------------------------------------------- */
enum {
    ARC_MT_OK         =  0,
    ARC_MT_EINVAL     = -1,
    ARC_MT_ERANGE     = -2,
    ARC_MT_EFULL      = -3,
    ARC_MT_EARITY     = -4, /* unmapped / wrong column count */
    ARC_MT_ENOFATIGUE = -5,
    ARC_MT_EDENIED    = -6,
    ARC_MT_ENOENT     = -7,
    ARC_MT_ESTOP      = -8, /* unknown wire type / unmappable boundary stop */
    ARC_MT_ESTATE     = -9, /* caster/target in a state that cannot act     */
    ARC_MT_ESKILL     = -10, /* ARC-10: crafter tech rank below the gate    */
    ARC_MT_ENOTLEARNED = -11, /* ARC-10: schematic not in the learned set   */
};
const char *arc_mt_strerror(int code);

/* --- Enumerations --------------------------------------------------------- */
typedef enum {
    ARC_MT_DUR_INSTANTANEOUS = 1,
    ARC_MT_DUR_TIMED         = 2,
    ARC_MT_DUR_MAINTAINED    = 3,
    ARC_MT_DUR_PERMANENT     = 4,
} arc_mt_duration_kind;

typedef enum {
    ARC_MT_TARGET_SELF   = 0,
    ARC_MT_TARGET_SINGLE = 1,
    ARC_MT_TARGET_POINT  = 2,
    ARC_MT_TARGET_AREA   = 3,
    ARC_MT_TARGET_LINE   = 4,
} arc_mt_target_kind;

typedef enum {
    ARC_MT_RESIST_NONE  = 0,
    ARC_MT_RESIST_MAGIC = 1,
} arc_mt_resist_kind;

/* --- MES Rules-table row representations (§3.2, §3.3) --------------------- */
#define ARC_MT_SPELL_COLS 9

typedef struct {
    int32_t     spell_index;
    int32_t     fatigue_cost;
    int32_t     maintain_cost;
    int32_t     target_kind;
    int32_t     range;
    int32_t     duration_kind;
    int32_t     duration;
    int32_t     resist_kind;
    int32_t     effect_id;
    int32_t     min_aptitude;

    /* Raw retention & status (T-MT-1, T-MT-3) */
    int         status;             /* ARC_MT_OK or ARC_MT_EARITY */
    int         decoded;            /* 1 if 9 columns decoded, 0 if arity error */
    int         unmapped;           /* 1 if arity error or extra unmapped columns */
    int         has_unmapped_extra; /* 1 if >9 ints present */
    const char *raw_text;           /* verbatim text pointer into MES entry */
    size_t      raw_len;            /* verbatim text length */
    const char *extra_raw;          /* span of trailing extra tokens */
    size_t      extra_len;          /* length of extra span */
} arc_mt_spell;

typedef struct {
    int32_t     schematic_index;
    int32_t     ingredient_a;
    int32_t     ingredient_b;
    int32_t     result_proto;
    int32_t     ints[3];

    /* Raw retention & status (T-MT-2) */
    int         status;             /* ARC_MT_OK or ARC_MT_EARITY */
    int         decoded;            /* 1 if 3 ints decoded, 0 otherwise */
    int         unmapped;           /* 1 if arity mismatch */
    const char *raw_text;           /* verbatim text pointer */
    size_t      raw_len;
} arc_mt_schematic;

/* Parse one spell mechanics row from an arc_mes_entry (T-MT-1, T-MT-3). */
int arc_mt_parse_spell_entry(const arc_mes_entry *entry, arc_mt_spell *out);

/* Parse one 3-integer schematic tuple from an arc_mes_entry (T-MT-2). */
int arc_mt_parse_schematic_entry(const arc_mes_entry *entry, arc_mt_schematic *out);

/* Reproduce {index}{raw_text}\n byte-for-byte into buf (T-MT-1, T-MT-3). */
int arc_mt_write_mes_line(int32_t index, const char *raw_text, size_t raw_len,
                          char *buf, size_t cap);

/* --- ARC-30: census-confirmed Rules-table key ranges (spec §10.1) ---------- */
/* rules\magictech.mes: 25 magick/tech scale-threshold rows under keys
 * 10..34 (census §10.1 — NOT per-spell cast rows; the per-spell mechanics
 * grammar is spelllist.mes, MT-SPELLTBL/MT-S1 unverified). */
#define ARC_MT_THRESHOLD_FIRST_KEY 10
#define ARC_MT_THRESHOLD_COUNT     25
/* Aptitude-axis domain for one threshold (§4: community bounds ~= -100..+100;
 * MT-APT may widen them — the picker keeps the documented bounds and never
 * guesses past the axis it partitions). */
#define ARC_MT_THRESHOLD_MIN       (-100)
#define ARC_MT_THRESHOLD_MAX       100
/* rules\schematic.mes: 7-entry record groups [K..K+6] with bases
 * K % 10 == 0 inside key range [2000..6076] (census §10.1: 889 entries
 * = exactly 127 groups of 7). */
#define ARC_MT_SCHEM_KEY_MIN       2000
#define ARC_MT_SCHEM_KEY_MAX       6076
#define ARC_MT_SCHEM_GROUP_SIZE    7

/* ARC-30: fail-closed picker for one magictech.mes threshold row — the
 * entry must exist under exactly want_key (census range 10..34), carry
 * exactly ONE int token (arity 1: "a core magic/tech scale threshold") and
 * sit on the §4 aptitude axis. Returns 1 on adoption, 0 otherwise. */
int arc_mt_pick_threshold_row(const arc_mes_entry *e, int32_t want_key,
                              int32_t *out);

/* ARC-39: evaluate cross-discipline failure probability (0..100) from the
 * 25 magictech.mes scale thresholds (keys 10..34) for signed aptitude (+magick
 * .. -tech) and action polarity (`is_tech_action`: 1=tech craft, 0=spell).
 * Returns 0 when aligned or neutral; falls back to |aptitude| when NULL. */
int arc_mt_threshold_band(const int32_t *thresholds, size_t count,
                          int32_t aptitude, int is_tech_action);

/* ARC-30: fail-closed picker for one schematic.mes 7-entry record group
 * (census §10.1). entries[j] must be the rules\schematic.mes entry under
 * key group_base+j (the CALLER owns the MES lookup — this module stays
 * entry-based, it never calls into the fmt layer). group_base must be a
 * documented group base (K % 10 == 0, within
 * [ARC_MT_SCHEM_KEY_MIN .. ARC_MT_SCHEM_KEY_MAX - 6]) and ALL seven
 * entries must be non-NULL and pass arc_mt_pick_schematic_row (3-int
 * arity, positive protos, own-key match) — one invalid member fails the
 * whole group. The head entry (K) supplies the adopted recipe triple;
 * which of the 7 entries carries the recipe is MT-SCHEMTBL-open, so the
 * head is only read after the FULL group validated. Returns 1 on
 * adoption, 0 otherwise. */
int arc_mt_pick_schematic_group(
    const arc_mes_entry *const entries[ARC_MT_SCHEM_GROUP_SIZE],
    int32_t group_base, arc_mt_schematic *out);

/* --- Fatigue cost, Maintained Drain & Effects state (§5, §6) -------------- */
#define ARC_MT_MAX_CRITTERS   32
#define ARC_MT_MAX_MAINTAINED 8
#define ARC_MT_MAX_EFFECTS    16
#define ARC_MT_EFFECT_RAW_MAX 32

enum {
    ARC_MT_FLOOR_BLOCK    = 0, /* return ARC_MT_ENOFATIGUE when fatigue < cost */
    ARC_MT_FLOOR_COLLAPSE = 1, /* clamp fatigue to 0 and set collapsed = 1 */
};

typedef struct {
    int32_t  effect_id;
    int32_t  spell_index;
    uint32_t caster_id;
    int32_t  duration_kind;
    uint32_t timeevent_handle;
    uint8_t  raw_extra[ARC_MT_EFFECT_RAW_MAX];
    size_t   raw_extra_len;
    int      active;
} arc_mt_effect;

typedef struct {
    int32_t  spell_index;
    uint32_t target_id;
    int32_t  maintain_cost;
    int32_t  effect_id;
    int      active;
    uint32_t link_ids[8]; /* ARC-09: sustained combat effect ids (or the
                           * summon actor ids) to remove on drop — a hold
                           * over an area keeps every link, not just the
                           * last one                                              */
    uint32_t link_n;
    int      fx_kind;      /* ARC_MT_FX_* the hold sustains                       */
    int32_t  magnitude;    /* ARC-09: rank-scaled magnitude — DAMAGE holds
                            * re-apply this on every PAID drain tick          */
    int      dmg_type;     /* ARC-09: typed damage of the drain tick             */
    int      no_resist;    /* ARC-09: 1 => drain damage skips the resist roll    */
} arc_mt_maintained;

typedef struct {
    uint32_t          critter_id;
    int32_t           fatigue;
    int               collapsed;
    int32_t           aptitude;
    int32_t           resist_threshold; /* 0..100 chance of resisting */
    arc_mt_effect     effects[ARC_MT_MAX_EFFECTS];
    arc_mt_maintained maintained[ARC_MT_MAX_MAINTAINED];
    int               alive;
} arc_mt_critter;

/* --- ARC-10 (audit #4 part 2): learned tech schematics --------------------- */
/* Clean-room cap: synthetic schematic_index keys 1..64 (no game data). */
#define ARC_MT_KNOWN_SCHEMATICS_MAX   64
#define ARC_MT_KNOWN_SCHEMATICS_BYTES ((ARC_MT_KNOWN_SCHEMATICS_MAX + 7) / 8)

typedef struct arc_mt_state arc_mt_state;

typedef int (*arc_mt_resist_fn)(void *user, uint32_t caster_id, uint32_t target_id,
                                int32_t resist_kind, uint64_t *prng_state);

struct arc_mt_state {
    arc_mt_critter   critters[ARC_MT_MAX_CRITTERS];
    int              floor_policy;
    uint64_t         prng_state;
    arc_mt_resist_fn resist_hook;
    void            *resist_user;
    uint32_t         next_summon_id; /* ARC-09: summon actor id allocator   */
    uint32_t         drain_accum_ms; /* ARC-09: sub-second maintain-drain
                                      * accumulator — one drain per full
                                      * campaign second, tick-agnostic     */
    /* ARC-10 (audit #4 part 2): learned schematic bitmap, key is the
     * schematic_index (1..MAX). Persistent player state: hosts round-trip
     * it through their save sidecar via the pack/unpack helpers below.    */
    uint8_t          known_schematics[ARC_MT_KNOWN_SCHEMATICS_BYTES];
};

void arc_mt_state_init(arc_mt_state *st, int floor_policy, uint64_t prng_seed);

/* Mark schematic `schematic_index` (1..ARC_MT_KNOWN_SCHEMATICS_MAX) as
 * learned. ARC_MT_EINVAL on a NULL state or out-of-range index. */
int arc_mt_learn_schematic(arc_mt_state *st, int32_t schematic_index);

/* 1 iff the state has learned `schematic_index` (0 on NULL/out-of-range). */
int arc_mt_knows_schematic(const arc_mt_state *st, int32_t schematic_index);

/* Number of learned schematics (0..ARC_MT_KNOWN_SCHEMATICS_MAX). */
int arc_mt_known_schematic_count(const arc_mt_state *st);

/* Serialize / restore the learned bitmap for save-load round-trips.
 * unpack REPLACES the bitmap (fail-closed: ARC_MT_EINVAL on short buffers,
 * leaving the state untouched). */
int arc_mt_pack_known_schematics(const arc_mt_state *st, uint8_t *buf,
                                 size_t cap, size_t *out_len);
int arc_mt_unpack_known_schematics(arc_mt_state *st, const uint8_t *buf,
                                   size_t len);
int  arc_mt_critter_add(arc_mt_state *st, uint32_t critter_id, int32_t initial_fatigue,
                        int32_t initial_aptitude);
arc_mt_critter *arc_mt_critter_get(arc_mt_state *st, uint32_t critter_id);
const arc_mt_critter *arc_mt_critter_get_const(const arc_mt_state *st, uint32_t critter_id);

/* Cast a spell with fatigue deduction, resistance check and duration handling (T-MT-4..6). */
int arc_mt_cast_spell(arc_mt_state *st, uint32_t caster_id, uint32_t target_id,
                      const arc_mt_spell *spell, int free_cast, int unresistable,
                      arc_timeevent_queue *tq, uint64_t now_key);

/* Drain maintain_cost per maintained spell on fixed tick; auto-drop on fatigue 0 (T-MT-5). */
int arc_mt_tick_maintained(arc_mt_state *st);

/* Stop a maintained spell explicitly (SAT 130). */
int arc_mt_stop_spell(arc_mt_state *st, uint32_t caster_id, int32_t spell_index);

/* Effect manipulation (T-MT-6) */
int arc_mt_add_effect(arc_mt_state *st, uint32_t target_id, const arc_mt_effect *eff);
int arc_mt_remove_effect(arc_mt_state *st, uint32_t target_id, int32_t effect_id);
const arc_mt_effect *arc_mt_get_effect(const arc_mt_state *st, uint32_t target_id, int32_t effect_id);
int arc_mt_has_effect(const arc_mt_state *st, uint32_t target_id, int32_t effect_id);

/* TimeEvent callback handler for ARC_TIMEEVENT_KIND_SPELL_EXPIRE (T-MT-6). */
int arc_mt_timeevent_handler(const arc_timeevent *ev, void *user);

/* Effect record serialization for round-trip testing (T-MT-6). */
int arc_mt_pack_effect(const arc_mt_effect *eff, uint8_t *buf, size_t cap, size_t *out_len);
int arc_mt_unpack_effect(arc_mt_effect *eff, const uint8_t *buf, size_t len);

/* --- Aptitude Integer Maths & Cross-Penalty (§4, T-MT-7) ------------------- */
typedef struct {
    int32_t magick_delta;
    int32_t tech_delta;
    int32_t apt_min;
    int32_t apt_max;
} arc_mt_aptitude_config;

int arc_mt_adjust_aptitude(arc_mt_state *st, uint32_t critter_id, int is_magick,
                           const arc_mt_aptitude_config *cfg, int32_t *out_new_apt);

int32_t arc_mt_effective_aptitude(int32_t critter_aptitude, int32_t sector_adjustment,
                                  const arc_mt_aptitude_config *cfg);

typedef int (*arc_mt_penalty_curve_fn)(void *user, int32_t aptitude, int is_tech_action);

int arc_mt_check_cross_penalty(int32_t aptitude, int is_tech_action,
                               arc_mt_penalty_curve_fn curve, void *user,
                               uint64_t *prng_state);

/* Helper for PRNG */
uint32_t arc_mt_splitmix32(uint64_t *state);

/* --- ARC-21 (audit #4): rules wiring, fate store & skill rolls ---------- */

/* Stored fate effects — bit order matches the rendered fate_ui list
 * (0 = "Full heal now" resolves immediately and is never stored). */
#define ARC_MT_FATE_CHOICES 12
enum {
    ARC_MT_FATE_GOOD_REACTION     = 1,
    ARC_MT_FATE_CRIT_ATTACK       = 2,
    ARC_MT_FATE_CRITFAIL_INCOMING = 3,
    ARC_MT_FATE_RESIST_MAGICK     = 4,
    ARC_MT_FATE_MAX_SPELL         = 5,
    ARC_MT_FATE_GAMBLING_CRIT     = 6,
    ARC_MT_FATE_HEAL_CRIT         = 7,
    ARC_MT_FATE_PICKPOCKET_CRIT   = 8,
    ARC_MT_FATE_REPAIR_CRIT       = 9,
    ARC_MT_FATE_PICKLOCKS_CRIT    = 10,
    ARC_MT_FATE_DISARM_CRIT       = 11,
};

void arc_mt_fate_set(uint32_t *pending, int idx);
/* Returns 1 exactly once per stored bit (atomically consumes it). */
int  arc_mt_fate_take(uint32_t *pending, int idx);

/* Port rule (original curve UNVERIFIED — B-081 family): 4 HP base + 2 HP
 * per Heal rank; a fate critical resolves at the rank-5 maximum. */
#define ARC_MT_SKILL_HEAL_BASE      4
#define ARC_MT_SKILL_HEAL_PER_RANK  2
#define ARC_MT_SKILL_HEAL_MAX_RANK  5
int32_t arc_mt_skill_heal_amount(int heal_rank, int fate_crit);

/* Deterministic d20 skill check on the splitmix32 PRNG: -1 untrained,
 * 2 critical success (natural 0 or fate bit), 1 success (d20 < 2+3*rank),
 * 0 failure. A zero PRNG state self-seeds fixed (determinism pins). */
int arc_mt_skill_roll(uint64_t *prng, int rank, int fate_crit);

/* ARC-21 fail-closed Rules-row pickers (magick-tech.md §2): accept a row
 * only when it parses with full arity AND no unmapped extra tokens AND is
 * keyed by its own MES index AND every value stays inside the documented
 * domain (spell) / is a full positive proto triple (schematic). Accepted
 * rows are copied with raw spans cleared (the host frees the MES buffer
 * after selection — no dangling verbatim pointers). */
int arc_mt_pick_spell_row(const arc_mes_entry *e, int32_t want_index,
                          arc_mt_spell *out);
int arc_mt_pick_schematic_row(const arc_mes_entry *e, int32_t want_index,
                              arc_mt_schematic *out);

/* --- Object Round-Trip & Opaque-Container Fallback (§7.1, T-MT-8) --------- */
int arc_mt_preserve_object_payload(const uint8_t *src, size_t src_len,
                                   int has_container_boundary, size_t container_len,
                                   arc_pro_wire_resolver resolver, void *resolver_user,
                                   uint8_t *out_buf, size_t out_cap, size_t *out_len,
                                   int *out_is_opaque);

/* --- Tech Crafting & SA-19 Co-op MagicTech Routing (§7.4, §8, T-MT-9) ----- */
typedef int32_t (*arc_mt_item_proto_fn)(const arc_inv_world *w, int32_t item_handle, void *user);

int arc_mt_craft_schematic(arc_inv_world *w, int32_t crafter_handle,
                           const arc_mt_schematic *schem,
                           arc_mt_item_proto_fn proto_fn, void *proto_user,
                           int32_t *out_result_handle);

/* ARC-10 (audit #4 part 2): learned- and skill-gated crafting. Refuses with
 * ARC_MT_ENOTLEARNED when `st` has not learned schem->schematic_index (a
 * NULL `st` skips the learned gate) and with ARC_MT_ESKILL while
 * crafter_skill_rank < required_skill_rank. On success commits the same
 * atomic arc_mt_craft_schematic transaction (all-or-nothing consume).      */
int arc_mt_craft_schematic_checked(arc_inv_world *w, int32_t crafter_handle,
                                   const arc_mt_schematic *schem,
                                   const arc_mt_state *st,
                                   int required_skill_rank, int crafter_skill_rank,
                                   arc_mt_item_proto_fn proto_fn, void *proto_user,
                                   int32_t *out_result_handle);

typedef enum {
    ARC_MT_ORIGIN_PLAYER = 0,
    ARC_MT_ORIGIN_SIM    = 1,
} arc_mt_origin;

typedef enum {
    ARC_MT_ACTION_CAST = 0,
    ARC_MT_ACTION_CRAFT,
    ARC_MT_ACTION_USE_ITEM,
    ARC_MT_ACTION_PROGRESSION_BUY,
    ARC_MT_ACTION_DIALOGUE_CHOICE,
} arc_mt_action_kind;

typedef struct {
    uint32_t       p1_pc_id;
    uint32_t       p2_companion_id;
    int            is_turn_based;
    uint32_t       current_turn_critter;
    arc_coop_owned *coop_gate;
    uint32_t       denied_count;
} arc_mt_coop;

void arc_mt_coop_init(arc_mt_coop *coop, uint32_t p1_pc, uint32_t p2_comp,
                      int turn_based, arc_coop_owned *gate);

int arc_mt_coop_route(arc_mt_coop *coop, int player, uint32_t actor_critter_id,
                      arc_mt_action_kind action, arc_mt_origin origin);

int arc_mt_coop_craft(arc_mt_coop *coop, int player, uint32_t crafter_id,
                      arc_inv_world *w, int32_t crafter_handle,
                      const arc_mt_schematic *schem,
                      arc_mt_item_proto_fn proto_fn, void *proto_user,
                      int32_t *out_result_handle);

/* --- ARC-09 (audit #4 part 1): data-driven spell effects on combat actors --
 * The quick-cast input flow used to print "Cast X (-N FT)" while mutating
 * nothing but the HUD fatigue copy. The bridge below runs the REAL pipeline:
 * an arc_mt_spell rules row plus a caller-supplied effect table (clean-room
 * synthetic values mirroring the rollout UI data) resolves targets by
 * target_kind & side polarity, debits the ARC-03 combat actor's fatigue pool
 * (the single authority while the actor is registered), and applies the
 * effect rows through the combat engine — damage via the typed damage
 * resolver, heals via the pool healers, buffs as timed combat effects that
 * the shared TimeEvent queue expires, summons as newly registered actors.
 * Hostility is engine-derived: actors on opposite sides (party P1/P2 vs AI)
 * are hostile, same-side actors are not — no guessed branch, no callback. */

/* Dedicated summon actor id space (engine-internal, clean-room): never
 * collides with map mob ids, PC/P2 combat ids or objact handles, and ids
 * are never re-issued after a removal. */
#define ARC_MT_SUMMON_ID_BASE 0x80000001u

typedef enum {
    ARC_MT_FX_NONE    = 0, /* pure utility: validated cast, no stat change   */
    ARC_MT_FX_DAMAGE  = 1, /* typed damage through arc_combat_apply_damage   */
    ARC_MT_FX_HEAL_HP = 2,
    ARC_MT_FX_HEAL_FT = 3,
    ARC_MT_FX_BUFF    = 4, /* timed BUFF_TOHIT / BUFF_DMG combat effect      */
    ARC_MT_FX_SUMMON  = 5, /* register a summon actor on the caster's side   */
    ARC_MT_FX_UNLOCK       = 6,  /* world utility: unlock door/container */
    ARC_MT_FX_TELEPORT     = 7,  /* world utility: teleport caster/target */
    ARC_MT_FX_CHARM        = 8,  /* switch a hostile to the caster's controller */
    ARC_MT_FX_STUN         = 9,  /* knock a hostile unconscious */
    ARC_MT_FX_INVIS        = 10, /* host-visible flag, optionally maintained */
    ARC_MT_FX_DISINTEGRATE = 11, /* kill a hostile, respecting invulnerability */
    ARC_MT_FX_RESURRECT    = 12, /* revive a dead ally and restore HP/fatigue */
    ARC_MT_FX_DISPEL       = 13, /* remove combat effects and break concentration */
} arc_mt_fx_kind;

typedef struct {
    int32_t      effect_id;    /* matches arc_mt_spell.effect_id (1st wins) */
    arc_mt_fx_kind kind;
    int32_t      magnitude;    /* base magnitude at caster rank 1           */
    int32_t      per_rank;     /* added per rank above 1                    */
    int          dmg_type;     /* ARC_DMG_* (DAMAGE kind)                   */
    int          buff_to_hit;  /* BUFF: 1 -> BUFF_TOHIT else BUFF_DMG       */
    uint32_t     duration_ms;  /* BUFF lifetime (0 = permanent)             */
    int32_t      summon_hp;    /* SUMMON: base hp of the summoned actor     */
    int32_t      summon_dmg;   /* SUMMON: base damage of the summoned actor */
} arc_mt_spell_fx;

/* arc_mt_cast_spell_on_combat out_flags bits */
enum {
    ARC_MT_CAST_APPLIED   = 1u << 0, /* at least one effect landed          */
    ARC_MT_CAST_STOPPED   = 1u << 1, /* maintained spell toggled OFF (free) */
    ARC_MT_CAST_COLLAPSED = 1u << 2, /* floor-policy collapse knocked the
                                      * caster out while paying the cost   */
    ARC_MT_CAST_UNLOCKED      = 1u << 3,
    ARC_MT_CAST_TELEPORTED    = 1u << 4,
    ARC_MT_CAST_CHARMED       = 1u << 5,
    ARC_MT_CAST_STUNNED       = 1u << 6,
    ARC_MT_CAST_INVIS         = 1u << 7,
    ARC_MT_CAST_DISINTEGRATED = 1u << 8,
    ARC_MT_CAST_RESURRECTED   = 1u << 9,
    ARC_MT_CAST_DISPELLED     = 1u << 10,
};

/* Cast `spell` from the registered combat actor `caster_id`.
 *  - target_id: anchor target (SELF spells require the caster itself;
 *    SINGLE/POINT/LINE validate side polarity against the effect kind —
 *    damage needs a hostile, heals/buffs need a friendly).
 *  - area_targets/area_count: ARC_MT_TARGET_AREA expands over this
 *    caller-computed candidate list (geometry is app-owned), enforcing the
 *    same polarity per entry.
 *  - caster_rank scales magnitude (+per_rank per rank above 1).
 * Fatigue is debited from the caster's combat actor; ARC_MT_ENOFATIGUE /
 * ARC_MT_FLOOR_COLLAPSE follow mt->floor_policy. A maintained spell being
 * re-cast by its own caster stops it at zero cost (concentration toggle). */
int arc_mt_cast_spell_on_combat(arc_combat *cb, arc_mt_state *mt,
                                uint32_t caster_id, uint32_t target_id,
                                int32_t caster_rank, const arc_mt_spell *spell,
                                const arc_mt_spell_fx *fx_table, size_t fx_count,
                                const uint32_t *area_targets, size_t area_count,
                                int free_cast, uint32_t *out_flags);

/* Fixed-tick maintain drain on the combat-actor fatigue pool (the mt_state
 * critter registry only tracks which spells are held). `elapsed_ms` is the
 * caller's logic-tick length; the drain fires ONCE per full campaign second
 * accumulated from it (a 10 ms logic tick must not drain 100x per second).
 * Unpayable drains and unconscious/dead/gone casters auto-drop every
 * maintained spell. Returns the number of drains paid. */
int arc_mt_combat_tick_maintained(arc_combat *cb, arc_mt_state *mt,
                                  uint32_t elapsed_ms);

/* Full arena reset: drop EVERY caster's maintained spell without touching
 * the combat engine — every sustained link (timed effect / summon actor)
 * died with the removed actors, so no hold may keep draining fatigue for
 * effects that no longer exist. Returns the number of dropped holds. */
int arc_mt_break_all_concentration(arc_mt_state *mt);

/* Concentration break: drop EVERY maintained spell of `caster_id` (damage,
 * knockout, death), removing sustained combat effects / summon actors when
 * `cb` is non-NULL. Returns the number of dropped spells. */
int arc_mt_break_concentration(arc_combat *cb, arc_mt_state *mt, uint32_t caster_id);

/* Drop a single maintained spell of `caster_id` by spell_index, removing its
 * linked combat effects / summon actors when `cb` is non-NULL. Returns
 * ARC_MT_OK when stopped, ARC_MT_ENOENT if not held, ARC_MT_EINVAL on NULL. */
int arc_mt_combat_stop_spell(arc_combat *cb, arc_mt_state *mt,
                             uint32_t caster_id, int32_t spell_index);

#endif /* ARCPORT_GAME_MAGICTECH_H */
