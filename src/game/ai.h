/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-16 follower & enemy/NPC AI decision layer (B-124, D-129, docs/spec/ai.md).
 *
 * Integer-only, float-free, zero per-tick heap, libc-only (D-025/D-026).
 * Pure simulation module: follower/enemy/NPC AI decision logic, target
 * selection, morale/flee, schedules/standpoints via TimeEvent, and co-op P2
 * ownership hand-off.
 */
#ifndef ARCPORT_GAME_AI_H
#define ARCPORT_GAME_AI_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "coop/coop.h"
#include "core/timeevent.h"
#include "core/gametime.h"
#include "script/vm.h"

/* Status / error codes (docs/spec/ai.md §16). */
#define ARC_AI_OK         0
#define ARC_AI_EINVAL    -1
#define ARC_AI_ERANGE    -2
#define ARC_AI_EFULL     -3
#define ARC_AI_ECAP      -4 /* follower cap reached */
#define ARC_AI_EDENIED   -5 /* P2 owns slot / action denied */
#define ARC_AI_ENOPATH   -6 /* target unreachable / no valid path */
#define ARC_AI_EHALT     -7 /* script halted on unknown opcode */

/* Named Provisional Constants (docs/spec/ai.md §14, B-080). */
#define ARC_AI_FOLLOW_DIST_TILES         2  /* AI-FOLLOWDIST */
#define ARC_AI_FLEE_HP_PCT_DEFAULT      20  /* AI-FLEE / AI-MORALE: flee when hp*100 < max_hp*20 */
#define ARC_AI_HOSTILE_REACTION_THRESH   0  /* AI-REACT: reaction < thresh is hostile */
#define ARC_AI_STANDPOINT_NONE           0
#define ARC_AI_STANDPOINT_DAY            1
#define ARC_AI_STANDPOINT_NIGHT          2
#define ARC_AI_MAX_CRITTERS             64

/* Follower party commands (docs/spec/ai.md §3.3, T-AI-3). */
typedef enum {
    ARC_AI_CMD_FOLLOW = 0,        /* "come closer" / default follow */
    ARC_AI_CMD_ATTACK = 1,        /* explicit attack order */
    ARC_AI_CMD_STAND_ATTACK = 2,  /* holds tile, still auto-attacks reachable hostiles */
    ARC_AI_CMD_WAIT_HERE = 3      /* WaitingForLeader, holds tile, does not follow */
} arc_ai_cmd;

/* Decisions evaluated in exact order (docs/spec/ai.md §5, §6, §16 T-AI-6). */
typedef enum {
    ARC_AI_DECISION_NONE = 0,
    ARC_AI_DECISION_SURRENDERED = 1, /* surrendered critter does not attack or flee */
    ARC_AI_DECISION_FLEE = 2,        /* morale broken: paths away from threat */
    ARC_AI_DECISION_ATTACK = 3,      /* attacks target (or moves toward target if not holding tile) */
    ARC_AI_DECISION_MOVE = 4,        /* moving/pathing toward leader or standpoint */
    ARC_AI_DECISION_IDLE = 5,        /* waiting for leader, holding tile, or parked at standpoint */
    ARC_AI_DECISION_P2_OWNED = 6     /* suspended while P2 controls companion slot */
} arc_ai_decision;

/* Forward declaration */
struct arc_ai_critter;

/* Configuration for AI tuning and hooks. */
typedef struct arc_ai_cfg {
    int follow_dist_tiles;           /* default: ARC_AI_FOLLOW_DIST_TILES (2) */
    int flee_hp_pct;                 /* default: ARC_AI_FLEE_HP_PCT_DEFAULT (20) */
    int hostile_reaction_thresh;     /* default: ARC_AI_HOSTILE_REACTION_THRESH (0) */
    int auto_attack;                 /* default: 1 */
    int auto_switch;                 /* default: 1 */
    int follower_skills_enabled;     /* default: 1 */
    int dist_weight;                 /* default: 100 */
    int hp_weight;                   /* default: 0 */
    int max_target_range;            /* default: 20 (0 => 20) */
    /* Hook for leader max followers (AI-FOLLOWCAP, default: charisma / 4). */
    int (*max_followers)(const struct arc_ai_critter *leader);
} arc_ai_cfg;

/* Hostility / KOS hook interface (§8, §15, T-AI-5). */
typedef struct arc_ai_hostility_hook {
    void *ctx;
    /* Optional mock/script override for will_kos:
     * returns 1 for hostile, 0 for not-hostile/no-override. */
    int (*will_kos)(void *ctx, const struct arc_ai_critter *observer,
                    const struct arc_ai_critter *target);
} arc_ai_hostility_hook;

/* Standpoint definition */
typedef struct arc_ai_standpoint {
    int day_x, day_y;
    int night_x, night_y;
    int active;                      /* ARC_AI_STANDPOINT_NONE/DAY/NIGHT */
} arc_ai_standpoint;

/* Caller-allocated Critter AI state (no heap per tick). */
typedef struct arc_ai_critter {
    uint32_t id;                     /* object ID (> 0) */
    int x, y;                        /* current tile position */
    int hp, max_hp;
    int fatigue, max_fatigue;
    int charisma;
    int faction;                     /* 0 = neutral / un-decoded; non-zero = faction ID */
    int reaction_known;              /* 1 if reaction is known/decoded, 0 if un-decoded/absent */
    int reaction;                    /* reaction value towards observer/player */
    int is_pc;                       /* 1 if player character */
    int is_dead;                     /* 1 if dead (excluded from targeting) */
    int is_surrendered;              /* 1 if surrendered (SCT_OBJ_HAS_SURRENDERED) */
    int is_invisible;                /* 1 if invisible / prowling */
    int is_exempt_flee;              /* 1 if exempt from morale flee (undead/construct) */
    int is_fleeing;                  /* 1 if currently fleeing */

    /* Follower state */
    uint32_t leader_id;              /* 0 if not following; >0 if following leader */
    uint32_t follower_count;         /* number of active followers (if leader) */
    arc_ai_cmd cmd;                  /* follower command */
    int waiting_for_leader;          /* 1 if SCT_WAITING_FOR_LEADER */

    /* Combat & Targeting */
    int combat;                      /* 1 if in combat */
    uint32_t target_id;              /* current target object ID (0 = none) */
    int attack_range;                /* weapon reach in tiles (default 1) */

    /* Co-op */
    int p2_controlled;               /* 1 if currently driven by P2 */

    /* Standpoint schedule */
    arc_ai_standpoint standpoint;
    int is_parked;                   /* 1 if parked at standpoint post */

    /* Script VM attachment (optional) */
    arc_vm *vm;

    /* Telemetry / performance metrics */
    uint32_t path_queries;           /* number of path planner calls */
    uint32_t script_halts;           /* number of script halts on unknown opcodes */
} arc_ai_critter;

/* Result of an arc_ai_decide pass */
typedef struct arc_ai_decision_result {
    arc_ai_decision decision;
    int next_x, next_y;              /* step tile if moving/fleeing */
    uint32_t target_id;              /* target ID if attacking */
    int status;                      /* ARC_AI_OK or error code */
} arc_ai_decision_result;

/* Payload stored in TimeEvent for ARC_TIMEEVENT_KIND_AI_SCHEDULE */
typedef struct arc_ai_schedule_payload {
    uint32_t critter_id;
    uint32_t standpoint;             /* ARC_AI_STANDPOINT_DAY or NIGHT */
    uint32_t hour;
} arc_ai_schedule_payload;

/* Optional system state container for multiple critters and co-op bridge */
typedef struct arc_ai_state {
    arc_ai_cfg cfg;
    arc_coop_state *coop;           /* optional linked co-op state */
    arc_ai_critter *critters[ARC_AI_MAX_CRITTERS];
    int critter_count;
} arc_ai_state;

/* Return human-readable string for error code. */
const char *arc_ai_strerror(int code);

/* Return default configuration. */
arc_ai_cfg arc_ai_cfg_default(void);

/* Initialize a critter struct with safe defaults. */
void arc_ai_critter_init(arc_ai_critter *c, uint32_t id, int x, int y);

/* Initialize an AI system state. */
void arc_ai_state_init(arc_ai_state *s, const arc_ai_cfg *cfg, arc_coop_state *coop);

/* Register a critter pointer with the state. */
int arc_ai_register_critter(arc_ai_state *s, arc_ai_critter *c);

/* Look up a critter by object ID in the state. */
arc_ai_critter *arc_ai_find_critter(arc_ai_state *s, uint32_t id);

/* Follower cap resolver (§3.2, AI-FOLLOWCAP, default: charisma / 4). */
int arc_ai_max_followers(const arc_ai_critter *leader, const arc_ai_cfg *cfg);

/* Test if leader is at follower capacity (SCT 23 ObjHasMaxFollowers). */
int arc_ai_has_max_followers(const arc_ai_critter *leader, const arc_ai_cfg *cfg);

/* Add follower to leader (SAT 21 CritterFollow). Returns ARC_AI_OK or ARC_AI_ECAP. */
int arc_ai_critter_follow(arc_ai_critter *leader, arc_ai_critter *follower, const arc_ai_cfg *cfg);

/* Remove follower from leader (SAT 22 CritterDisband). Returns ARC_AI_OK. */
int arc_ai_critter_disband(arc_ai_critter *leader, arc_ai_critter *follower);

/* Set follower command (§3.3, T-AI-3). */
int arc_ai_set_command(arc_ai_critter *follower, arc_ai_cmd cmd);

/* Hostility check (§8, T-AI-5). Safe default: absent reaction/faction => NOT hostile.
 * Same non-zero faction => NEVER hostile. will_kos override takes precedence. */
int arc_ai_is_hostile(const arc_ai_critter *observer,
                      const arc_ai_critter *target,
                      const arc_ai_cfg *cfg,
                      const arc_ai_hostility_hook *hook);

/* Target selection (§4, T-AI-4). Deterministic integer scored scan with ascending
 * object_id tie-break. Excludes dead, self, out-of-LOS, non-hostile, out-of-range. */
uint32_t arc_ai_pick_target(const arc_ai_critter *chooser,
                            const arc_ai_critter * const candidates[],
                            int num_candidates,
                            const arc_ai_cfg *cfg,
                            const arc_coop_world *world,
                            const arc_ai_hostility_hook *hook,
                            int (*can_see)(void *ctx, int ox, int oy, int tx, int ty),
                            void *can_see_ctx);

/* Decision evaluation (§5, §6, §16 T-AI-6).
 * Evaluates in exact order:
 *   1. surrendered -> ARC_AI_DECISION_SURRENDERED
 *   2. morale / flee -> ARC_AI_DECISION_FLEE (paths away from threat)
 *   3. target / attack -> ARC_AI_DECISION_ATTACK (or moves toward target unless STAND_ATTACK)
 *   4. move / follow / schedule -> ARC_AI_DECISION_MOVE or IDLE (zero path work once parked).
 */
arc_ai_decision_result arc_ai_decide(arc_ai_critter *c,
                                     const arc_ai_critter * const candidates[],
                                     int num_candidates,
                                     const arc_coop_world *world,
                                     const arc_ai_cfg *cfg,
                                     const arc_ai_hostility_hook *hook,
                                     int (*can_see)(void *ctx, int ox, int oy, int tx, int ty),
                                     void *can_see_ctx);

/* Script step integration (§10, T-AI-7). Fires SAP on attached VM.
 * If script halts on unknown opcode (res.halted == 1), records script_halts++
 * and returns ARC_AI_EHALT to trigger fallback to default AI. */
int arc_ai_step_script(arc_ai_critter *c, int sap, int32_t triggerer, int32_t attachee);

/* Co-op P2 slot release (§11, T-AI-8).
 * Atomically releases P2 control without moving the companion.
 * explicit_wait != 0 sets WAIT_HERE; explicit_wait == 0 sets FOLLOW. */
int arc_ai_release_p2_slot(arc_ai_state *ai, uint32_t companion_id, int explicit_wait);

/* Standpoint scheduling via TimeEvent (§7, §14, T-AI-9).
 * Enqueues ARC_TIMEEVENT_KIND_AI_SCHEDULE event for hour H. */
int arc_ai_schedule_standpoint(arc_timeevent_queue *q,
                               const arc_gametime *gt,
                               uint32_t day,
                               uint32_t hour,
                               uint32_t critter_id,
                               uint32_t standpoint,
                               uint32_t *out_handle);

/* Handle an ARC_TIMEEVENT_KIND_AI_SCHEDULE event when drained from queue. */
int arc_ai_apply_schedule_event(arc_ai_critter *c, const arc_timeevent *ev);

/* Deterministic integer trace hash (FNV-1a, D-025/D-026, T-AI-10). */
uint64_t arc_ai_critter_hash(const arc_ai_critter *c);

#endif /* ARCPORT_GAME_AI_H */
