/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-08 Real-Time & Turn-Based Combat Core (docs/spec/combat.md, B-123, D-069).
 *
 * Deterministic, integer-only, float-free (D-025/D-026) combat core for Arcanum.
 * Implements the runtime model of docs/spec/combat.md:
 * - Two modes (RT and TB) sharing one AP economy and one damage resolver (§1, §2).
 * - Action-point gating and cost table (§3).
 * - Speed-derived initiative, Whos_Turn_Set, and round management (§4).
 * - Real-time attack cadence scheduled via SA-12 TimeEvent queue (§5).
 * - To-hit resolution with seeded PRNG and critical hit/miss bands (§6, §9).
 * - Typed damage pipeline with DR, resistance, and unresistable bypass (§7, §8).
 * - Fatigue exhaustion knocking out (unconscious) vs lethal damage dying/death (§11, §12).
 * - Script attachment point hooks (Hit, Miss, Crit, TakingDamage, Dying) (§13).
 * - Co-op turn ownership (P1 PC, P2 companion, AI), break, and leash (§14).
 * - Synthetic TB clock and event draining (§15, §18).
 *
 * Libc-only, zero per-tick heap allocations, bounded caller-allocated state.
 * Never aborts or exits. Configurable constants cite B-079.
 */
#ifndef ARCPORT_GAME_COMBAT_H
#define ARCPORT_GAME_COMBAT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "core/timeevent.h"
#include "coop/owned.h"
#include "script/scr.h"

/* Error codes */
#define ARC_COMBAT_OK             0
#define ARC_COMBAT_EINVAL        -1
#define ARC_COMBAT_ERANGE        -2
#define ARC_COMBAT_EFULL         -3
#define ARC_COMBAT_ENOAP         -4
#define ARC_COMBAT_EDENIED       -5
#define ARC_COMBAT_ESTATE        -6
#define ARC_COMBAT_EUNKNOWN_DMG  -7
#define ARC_COMBAT_ENOAMMO        -8

const char *arc_combat_strerror(int code);

#define ARC_COMBAT_ARCANUM_SPEED_CAP 30

/* Melee damage modifier. STR 1..20 uses the classic lookup curve, lower
 * values give -4, and each point above 20 adds 4 to +14 (saturates). */
int32_t arc_combat_arcanum_str_dmg_bonus(int32_t strength);

/* Speed floors at 1. DX 20 and above adds 5 Speed, capped at 30. */
int32_t arc_combat_arcanum_dx_speed(int32_t dexterity);

/* Clamp resistance to 0..100 and apply it as a percentage first, rounding
 * down. Then subtract nonnegative flat DR and floor damage at zero. */
int32_t arc_combat_arcanum_mitigate(int32_t raw_damage, int32_t dr,
                                  int32_t resist_pct);

/* Combat modes (§1) */
#define ARC_COMBAT_MODE_NONE 0
#define ARC_COMBAT_MODE_RT   1
#define ARC_COMBAT_MODE_TB   2

/* Controller types (§14) */
#define ARC_COMBAT_CTRL_NONE 0
#define ARC_COMBAT_CTRL_P1   1
#define ARC_COMBAT_CTRL_P2   2
#define ARC_COMBAT_CTRL_AI   3

/* Called shot body locations */
#define ARC_COMBAT_SHOT_TORSO 0
#define ARC_COMBAT_SHOT_HEAD  1
#define ARC_COMBAT_SHOT_ARM   2
#define ARC_COMBAT_SHOT_LEG   3

/* Damage types (§8) */
#define ARC_DMG_NORMAL     0
#define ARC_DMG_FIRE       1
#define ARC_DMG_ELECTRICAL 2
#define ARC_DMG_POISON     3
#define ARC_DMG_FATIGUE    4
#define ARC_COMBAT_MAX_DAMAGE_TYPES 8

/* Action types (§3.2) */
typedef enum {
    ARC_COMBAT_ACTION_NONE = 0,
    ARC_COMBAT_ACTION_MOVE,
    ARC_COMBAT_ACTION_ATTACK,
    ARC_COMBAT_ACTION_RELOAD,
    ARC_COMBAT_ACTION_ITEM,
    ARC_COMBAT_ACTION_SPELL,
    ARC_COMBAT_ACTION_STAND,
    ARC_COMBAT_ACTION_COUNT
} arc_combat_action_type;

/* Roll outcome (§6, §9) */
typedef enum {
    ARC_COMBAT_ROLL_CRIT_MISS = 0,
    ARC_COMBAT_ROLL_MISS      = 1,
    ARC_COMBAT_ROLL_HIT       = 2,
    ARC_COMBAT_ROLL_CRIT_HIT  = 3
} arc_combat_roll_result;

/* TimeEvent kinds for combat */
#define ARC_TIMEEVENT_KIND_COMBAT_EFFECT   101u
#define ARC_TIMEEVENT_KIND_COMBAT_RECHARGE 102u

/* Bounded array limits */
#define ARC_COMBAT_MAX_ACTORS 32
#define ARC_COMBAT_MAX_EFFECTS_PER_ACTOR 16
#define ARC_COMBAT_NAME_MAX 16
#define ARC_COMBAT_TRACE_MAX 4096

/* Effect types (§13) */
typedef enum {
    ARC_COMBAT_EFFECT_BUFF_TOHIT = 1,
    ARC_COMBAT_EFFECT_BUFF_DMG   = 2,
    ARC_COMBAT_EFFECT_POISON     = 3
} arc_combat_effect_type;

/* One timed combat effect */
typedef struct {
    uint32_t id;
    int active;
    uint32_t actor_id;
    arc_combat_effect_type type;
    int32_t val;
    int dmg_type;
    uint32_t interval_ms;
    uint64_t expire_time_ms;
    uint32_t te_handle;
} arc_combat_effect;

/* Combatant actor */
typedef struct {
    uint32_t id;
    char name[ARC_COMBAT_NAME_MAX];
    int controller; /* ARC_COMBAT_CTRL_* */
    int active;

    /* Stats & Pools */
    int32_t speed;
    int32_t ap;
    int32_t max_ap;
    int32_t ap_refill_override; /* >0 overrides ap_from_speed (e.g. §18 PC=5, Thug=4) */

    int32_t hp;
    int32_t max_hp;
    int32_t fatigue;
    int32_t max_fatigue;

    /* Defenses */
    int32_t dr[ARC_COMBAT_MAX_DAMAGE_TYPES];
    int32_t resist[ARC_COMBAT_MAX_DAMAGE_TYPES]; /* percentage 0..100 */

    /* Status flags */
    int unconscious;    /* fatigue == 0 */
    int dead;           /* hp <= 0 */
    int invulnerable;   /* clamps hp at 1 */
    int weapon_dropped; /* dropped weapon on crit miss */

    /* Combat modifiers */
    int32_t to_hit_mod;
    int32_t dmg_mod;
    int32_t base_damage;
    int dmg_type;
    int32_t attack_cost_ap;
    int32_t attack_range;
    int32_t armor_class;
    int32_t range_penalty_per_tile;
    int32_t crit_miss_mod;
    int32_t fatigue_damage;
    int32_t called_shot;
    int32_t weapon_hp;
    int32_t weapon_max_hp;
    int32_t backstab_bonus_pct;

    /* Position */
    int x, y;

    /* Timed effects */
    arc_combat_effect effects[ARC_COMBAT_MAX_EFFECTS_PER_ACTOR];

    /* ARC-03 (audit #3): kill XP award carried as actor data so the app layer
     * never bakes a flat bounty. >0 = rules data (measured xp_critter table);
     * <=0 = engine derives deterministically from max_hp (see kill_xp). */
    int32_t xp_bounty;
} arc_combat_actor;

/* Scripted roll tape double */
typedef struct {
    const uint32_t *rolls;
    uint32_t count;
    uint32_t cursor;
} arc_combat_roll_tape;

arc_combat_roll_tape arc_combat_roll_tape_create(const uint32_t *rolls, uint32_t count);
uint32_t arc_combat_roll_tape_draw(void *user, uint32_t bound);

/* Combat configuration */
typedef struct {
    int default_mode;

    /* AP pool from speed (CB-AP) */
    int32_t ap_base;
    int32_t ap_per_speed;
    int32_t (*ap_from_speed)(void *user, int32_t speed);
    void *ap_user;
    int carry_over_ap; /* default 0 = discard unspent AP on turn end */

    /* Action costs (CB-APCOST) */
    int32_t cost_move;
    int32_t cost_attack;
    int32_t cost_reload;
    int32_t cost_item;
    int32_t cost_spell;
    int32_t cost_stand;

    /* Synthetic TB clock increments in ms (CB-APTIME) */
    uint32_t tb_ms_per_ap;     /* default 100 */
    uint32_t tb_end_turn_ms;   /* default 100 */
    uint32_t tb_round_wrap_ms; /* default 0 */

    /* RT recharge cadence (CB-APTIME) */
    uint32_t rt_recharge_ms_per_ap; /* default 100 */

    /* Roll bands 0..99 (CB-TOHIT, CB-CRIT, CB-FUMBLE) */
    int32_t crit_miss_max;   /* default 4: 0..4 */
    int32_t miss_max;        /* default 24: 5..24 */
    int32_t hit_max;         /* default 94: 25..94 */
    int32_t crit_multiplier; /* default 2 */

    /* PRNG seam */
    uint32_t (*roll_fn)(void *user, uint32_t bound);
    void *rng_user;
    uint32_t splitmix_seed;

    /* Hook callback (CB-HOOKS) */
    void (*on_hook)(void *user, int sap, uint32_t recipient_id);
    void *hook_user;

    /* Leash / visibility callback */
    int (*can_move_visible)(void *user, uint32_t actor_id, int x, int y);
    void *leash_user;

    /* Co-op gate */
    arc_coop_owned *coop_gate;

    /* Unhandled TimeEvent callback for shared queues (C-1) */
    arc_timeevent_handler_fn unhandled_te_fn;
    void                    *unhandled_te_user;
} arc_combat_cfg;

arc_combat_cfg arc_combat_default_cfg(void);

/* Combat state */
typedef struct arc_combat {
    arc_combat_cfg cfg;
    int mode;
    int paused;

    uint64_t sim_time_ms;
    uint32_t current_round;
    uint32_t current_actor_id;
    uint32_t turn_order[ARC_COMBAT_MAX_ACTORS];
    uint32_t turn_order_count;
    uint32_t turn_order_idx;

    arc_combat_actor actors[ARC_COMBAT_MAX_ACTORS];
    uint32_t actor_count;

    arc_timeevent_queue *time_queue;

    uint32_t next_effect_id;
    uint32_t unknown_dmg_stops;
    uint32_t p2_denied;

    /* Trace buffer for §18 and determinism verification */
    char trace[ARC_COMBAT_TRACE_MAX];
    size_t trace_len;
} arc_combat;

/* Lifecycle & Management */
int  arc_combat_init(arc_combat *c, const arc_combat_cfg *cfg, arc_timeevent_queue *te_q);
int  arc_combat_add_actor(arc_combat *c, const arc_combat_actor *actor);
arc_combat_actor *arc_combat_get_actor(arc_combat *c, uint32_t actor_id);
const arc_combat_actor *arc_combat_get_actor_const(const arc_combat *c, uint32_t actor_id);
uint32_t arc_combat_actor_count(const arc_combat *c);

/* ARC-03 (audit #3): data-driven actor construction so the --game session
 * registers PC, companion, and mob actors from real state instead of fixed
 * formulas. The engine stays the single authority for initiative, AP gating,
 * to-hit/damage resolution, and death. */
typedef struct {
    int      controller;      /* ARC_COMBAT_CTRL_*                              */
    int32_t  speed;           /* initiative (turn order) + AP derivation         */
    int32_t  ap_refill;       /* per-turn AP pool (>0 overrides ap_from_speed)   */
    int32_t  hp, max_hp;      /* hp <=0 starts at max_hp                         */
    int32_t  fatigue, max_fatigue;
    int32_t  base_damage;     /* stat/weapon-derived base; engine rolls the rest */
    int32_t  dmg_mod;
    int32_t  to_hit_mod;
    int32_t  dr_normal;       /* DR vs ARC_DMG_NORMAL                           */
    int32_t  dr_fire;
    int32_t  dr_electrical;
    int32_t  dr_poison;
    int32_t  dr_fatigue;
    int32_t  attack_cost_ap;  /* <=0 -> cfg.cost_attack                          */
    int32_t  attack_range;    /* <=0 -> unconstrained; >0 enforces tile reach    */
    int32_t  armor_class;
    int32_t  range_penalty_per_tile;
    int32_t  crit_miss_mod;
    int32_t  fatigue_damage;
    int32_t  called_shot;
    int32_t  weapon_hp;       /* <0 -> weapon_max_hp; 0 = broken when weapon_max_hp > 0 */
    int32_t  weapon_max_hp;   /* <=0 -> unbreakable / unused                    */
    int32_t  backstab_bonus_pct; /* >0: multiplies base damage by (100+pct)/100 on hit */
    int32_t  xp_bounty;       /* kill XP (<=0 -> derived from max_hp)            */
} arc_combat_fighter_desc;

int  arc_combat_actor_from_desc(arc_combat_actor *out, uint32_t id,
                                const char *name,
                                const arc_combat_fighter_desc *d);

/* Kill XP for defeating `a`: xp_bounty when rules data is present, else a
 * deterministic derivation scaled by the critter's real pool (difficulty
 * proxy — no flat constant). Clean-room placeholder until measured
 * Rules\xp_critter.mes tables are loadable (docs/spec/combat.md §2,
 * owner-blocked real data). */
int32_t arc_combat_kill_xp(const arc_combat_actor *a);

/* Deactivate an actor (arena recycling for map changes / travel). Subsequent
 * get_actor lookups miss; the id may be re-registered later. */
int  arc_combat_remove_actor(arc_combat *c, uint32_t actor_id);

/* Mode & TB flow */
int  arc_combat_set_mode(arc_combat *c, int mode);
int  arc_combat_get_mode(const arc_combat *c);
int  arc_combat_tb_start(arc_combat *c);
int  arc_combat_tb_end(arc_combat *c);
int  arc_combat_whos_turn_set(arc_combat *c, uint32_t actor_id);
uint32_t arc_combat_current_actor(const arc_combat *c);
uint32_t arc_combat_current_round(const arc_combat *c);
uint64_t arc_combat_sim_time(const arc_combat *c);
int  arc_combat_end_turn(arc_combat *c, int player_id, uint32_t actor_id);

/* Actions */
int  arc_combat_move(arc_combat *c, int player_id, uint32_t actor_id, int dx, int dy);
int  arc_combat_attack(arc_combat *c, int player_id, uint32_t attacker_id, uint32_t target_id, int unresistable);
int  arc_combat_reload(arc_combat *c, int player_id, uint32_t actor_id);
int  arc_combat_use_item(arc_combat *c, int player_id, uint32_t actor_id);
int  arc_combat_cast_spell(arc_combat *c, int player_id, uint32_t actor_id);
int  arc_combat_stand(arc_combat *c, int player_id, uint32_t actor_id);

/* Damage & health */
int  arc_combat_apply_damage(arc_combat *c, uint32_t attacker_id, uint32_t target_id,
                             int dmg_type, int32_t base_dmg, int32_t mod,
                             int is_crit, int unresistable, int32_t *out_applied);
int  arc_combat_heal_hp(arc_combat *c, uint32_t actor_id, int32_t amount);
int  arc_combat_heal_fatigue(arc_combat *c, uint32_t actor_id, int32_t amount);
int  arc_combat_toggle_invulnerability(arc_combat *c, uint32_t actor_id);
int  arc_combat_is_dead(const arc_combat *c, uint32_t actor_id);
int  arc_combat_is_unconscious(const arc_combat *c, uint32_t actor_id);
int  arc_combat_is_invulnerable(const arc_combat *c, uint32_t actor_id);

/* Timed effects */
int  arc_combat_add_effect(arc_combat *c, uint32_t actor_id,
                           arc_combat_effect_type type, int32_t val, int dmg_type,
                           uint32_t interval_ms, uint32_t duration_ms,
                           uint32_t *out_effect_id);
int  arc_combat_remove_effect(arc_combat *c, uint32_t effect_id);
int  arc_combat_handle_timeevent(arc_combat *c, const arc_timeevent *ev);
uint32_t arc_combat_drain_events(arc_combat *c, uint32_t max_drain);

/* Co-op controls */
void arc_combat_set_break(arc_combat *c, int paused);
int  arc_combat_is_broken(const arc_combat *c);
uint32_t arc_combat_p2_denied_count(const arc_combat *c);

/* Real-time cadence */
int  arc_combat_rt_tick(arc_combat *c, uint64_t sim_ms);

/* Trace & statistics */
const char *arc_combat_get_trace(const arc_combat *c);
void arc_combat_clear_trace(arc_combat *c);
uint32_t arc_combat_unknown_dmg_stops(const arc_combat *c);

#endif /* ARCPORT_GAME_COMBAT_H */
