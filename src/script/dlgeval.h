/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-04: fail-closed inline dialogue DSL evaluator (fmt-dlg.md §6, S7a).
 *
 * Evaluates the non-empty `conditions` / `actions` expression spans of a
 * `.dlg` entry against REAL character / world state supplied by the host
 * through accessors — never against hardcoded defaults. The token set is the
 * port's established provisional 2-letter encoding (B-132, UNVERIFIED -> S7a
 * / B-069; census fmt-dlg.md §16.1-6: comma-separated clauses, whitespace-
 * separated integer operands, alphabetic opcodes):
 *
 *   conditions: `re a`  NPC->PC reaction  (a >= 0: reaction >= a;
 *                                          a <  0: reaction <= -a)
 *               `ra a`  PC race gate      (a >= 0: race == a; a < 0: race != -a;
 *                                          race resolved from the REAL selected
 *                                          character, never hardcoded Human)
 *               `gf i b` global flag i == (b != 0)
 *               `lf i b` NPC local flag i == (b != 0)
 *               `qu a b` / `qb a b` quest state (a >= 0: state(abs(a)) == b;
 *                                               a <  0: state(abs(a)) <  b)
 *               `in id` / `ni id` PC has / lacks item prototype id
 *               `me b`   PC has met NPC == (b != 0)
 *               `ss n [v]` social / persuasion stat check
 *   actions:    `gf i b` set global flag, `lf i b` set local flag,
 *               `qu a b` / `qb a b` set quest state, `ru a` set rumor a,
 *               `re a` adjust reaction by a, `in id` give/take item id,
 *               `mm id` mark world map area id, `al d` adjust alignment,
 *               `$$ d` adjust gold, `jo s [line]` companion join (+ jump),
 *               and the sub-UI hand-offs `ba`, `tr`, `sc`, `wr`
 *               (ARC_DLGRUN_SUBUI_*, fmt-dlg.md §8).
 *
 * FAIL-CLOSED contract (ARC-04, audit #2): an unknown opcode, a clause whose
 * integer operands do not parse, or a state accessor that is NULL / reports
 * "unknown" NEVER passes silently. `arc_dlg_dsl_eval_cond` discards the
 * condition (`*out_ok = 0`) and returns ARC_DLGRUN_EUNVERIFIED (the dlgrun
 * runner then withholds the option and bumps `unverified_conds`);
 * `arc_dlg_dsl_exec_actions` returns ARC_DLGRUN_EUNVERIFIED so the runner
 * bumps `unverified_actions` and applies no guessed effect. Every discard is
 * counted in `arc_dlg_dsl_stats` (aggregate-only telemetry — no clause text,
 * token bytes or operand values are retained or emitted, LEGAL.md §3).
 *
 * Contract: pure C11, 100% libc-only (arcscript stays free of VFS/SDL/zlib,
 * D-054), integer-only / float-free (D-026), zero heap, error codes not
 * aborts (D-044), deterministic.
 */
#ifndef ARCPORT_SCRIPT_DLGEVAL_H
#define ARCPORT_SCRIPT_DLGEVAL_H

#include <stddef.h>
#include <stdint.h>

#include "script/dlgrun.h"

/* Host state accessors. Every callback is optional; a NULL (or an accessor
 * returning the documented "unknown" sentinel) makes every clause that needs
 * it FAIL-CLOSED — never a guessed default. Indices are passed through
 * verbatim; range policy belongs to the host (OOB hosts report "unknown"). */
typedef struct {
    void    *user;

    /* PC / NPC state reads (conditions). Return ARC_DLG_DSL_UNKNOWN when the
     * value is not modelled; `pc_race` returns 0 for an unresolvable race. */
    int32_t (*npc_reaction)(void *user);          /* current reaction        */
    int32_t (*pc_race)(void *user);               /* ARC_DLG_DSL_RACE_* code */
    int     (*gflag_get)(void *user, int32_t idx);/* 0/1, or ARC_DLG_DSL_UNKNOWN */
    int     (*lflag_get)(void *user, int32_t idx);/* 0/1, or ARC_DLG_DSL_UNKNOWN */

    /* Quest store reads (conditions). */
    int32_t (*quest_state)(void *user, int32_t qid); /* state, or
                                                        ARC_DLG_DSL_UNKNOWN */

    /* World writes (actions). Hosts apply their own range checks. */
    void    (*gflag_set)(void *user, int32_t idx, int val);
    void    (*lflag_set)(void *user, int32_t idx, int val);
    void    (*quest_set)(void *user, int32_t a, int32_t b);
    void    (*rumor_set)(void *user, int32_t rid);
    void    (*reaction_adj)(void *user, int32_t delta);

    /* Extended condition reads & world writes (optional; NULL fails closed). */
    int     (*has_item)(void *user, int32_t proto_id); /* 0/1 or UNKNOWN */
    int     (*has_met)(void *user);                    /* 0/1 or UNKNOWN */
    int32_t (*pc_stat_check)(void *user, int32_t idx); /* value or UNKNOWN */
    void    (*give_item)(void *user, int32_t proto_id);
    void    (*mark_map)(void *user, int32_t area_id);
    void    (*align_adj)(void *user, int32_t delta);
    void    (*gold_adj)(void *user, int32_t delta);
    void    (*join_party)(void *user, int32_t slot);
    int     (*is_waiting)(void *user);                 /* 0/1 or UNKNOWN */
    int32_t (*area_id)(void *user);                    /* area id or UNKNOWN */

    /* Extended retail .dlg DSL hooks (optional; NULL fails closed when hit). */
    int32_t (*pc_gold)(void *user);
    int32_t (*pc_level)(void *user);
    int32_t (*pc_alignment)(void *user);
    int32_t (*pc_aptitude)(void *user);
    int     (*rumor_get)(void *user, int32_t rid);
    int32_t (*party_size)(void *user);
    int     (*has_follower)(void *user, int32_t proto_id);
    int     (*has_blessing)(void *user, int32_t id);
    int     (*has_reputation)(void *user, int32_t rep_id);
    int32_t (*gvar_get)(void *user, int32_t idx);
    void    (*gvar_set)(void *user, int32_t idx, int32_t val);
    int32_t (*lvar_get)(void *user, int32_t idx);
    void    (*lvar_set)(void *user, int32_t idx, int32_t val);
    int32_t (*pc_skill_get)(void *user, int32_t skill_id);
    void    (*pc_skill_train)(void *user, int32_t skill_id, int32_t val);
    void    (*give_xp)(void *user, int32_t xp_idx);
    void    (*start_combat)(void *user);
    void    (*wait_party)(void *user);
    void    (*leave_party)(void *user);
    void    (*reputation_adj)(void *user, int32_t rep_id);
    void    (*remove_item)(void *user, int32_t proto_id);
    void    (*aptitude_adj)(void *user, int32_t delta);
    void    (*fate_grant)(void *user);
    int     (*has_curse)(void *user, int32_t id);
    void    (*teleport_pc)(void *user, int32_t x, int32_t y);
    void    (*advance_time)(void *user, int32_t minutes);
    void    (*cast_spell)(void *user, int32_t spell_id);
    void    (*play_movie)(void *user, int32_t movie_id);
} arc_dlg_dsl_env;

/* Provisional PC race codes for `ra` (encoding UNVERIFIED -> S7e/B-069; the
 * codes follow the character-creation race order). 0 = unknown/unresolved. */
enum {
    ARC_DLG_DSL_RACE_UNKNOWN  = 0,
    ARC_DLG_DSL_RACE_HUMAN    = 1,
    ARC_DLG_DSL_RACE_ELF      = 2,
    ARC_DLG_DSL_RACE_HALF_ELF = 3,
    ARC_DLG_DSL_RACE_HALFLING = 4,
    ARC_DLG_DSL_RACE_GNOME    = 5,
    ARC_DLG_DSL_RACE_DWARF    = 6,
    ARC_DLG_DSL_RACE_HALF_ORC = 7,
    ARC_DLG_DSL_RACE_HALF_OGRE= 8
};

/* "Unknown / unmodelled" sentinel for int accessors (distinct from every
 * valid flag bit / quest state / reaction value the host may report). */
#define ARC_DLG_DSL_UNKNOWN INT32_MIN

/* Aggregate-only telemetry (LEGAL.md §3: counts, never token text/values). */
typedef struct {
    uint64_t cond_clauses;      /* condition clauses parsed                 */
    uint64_t cond_eval_false;   /* clauses whose real-state check was false */
    uint64_t act_clauses;       /* action clauses parsed                    */
    uint64_t act_applied;       /* action clauses applied via env writes    */
    uint64_t subui_requests;    /* sub-UI hand-off clauses (ba/tr/sc/wr)    */
    uint64_t unknown_tokens;    /* clauses discarded: opcode not known      */
    uint64_t malformed_clauses; /* clauses discarded: operand parse failed  */
    uint64_t unknown_state;     /* clauses discarded: accessor NULL/unknown */
} arc_dlg_dsl_stats;

/* Evaluate a non-empty `conditions` span clause-by-clause (AND semantics;
 * `,` separates clauses, fmt-dlg.md §16.1-6).
 *
 * Returns ARC_DLGRUN_OK with `*out_ok` = 1 (all clauses true) / 0 (a clause
 * was false against real state).
 * FAIL-CLOSED: on an unknown opcode, an operand that does not parse, or a
 * NULL/unknown state accessor, the WHOLE condition is discarded:
 * `*out_ok = 0`, the matching stats counter bumps, and
 * ARC_DLGRUN_EUNVERIFIED is returned so the dlgrun runner withholds the
 * option and bumps `unverified_conds` (never a silent pass-through).
 * `cond_len == 0` is `*out_ok = 1` / ARC_DLGRUN_OK (fmt-dlg.md §6). */
int arc_dlg_dsl_eval_cond(const char *cond, size_t cond_len,
                          const arc_dlg_dsl_env *env,
                          arc_dlg_dsl_stats *stats, int *out_ok);

/* Execute a non-empty `actions` span. Known clauses apply their env writes
 * in order; `ba`/`tr`/`sc`/`wr` set `*out_subui` (pre-initialised to NONE by
 * the caller; later hand-off clauses overwrite earlier ones).
 * FAIL-CLOSED: on an unknown opcode (the opcode must be EXACTLY the two
 * letters — `trash` is not `tr`), an unparseable operand, or a NULL write
 * callback for a world-mutating clause (gf/lf/qu/qb/ru/re — never fake the
 * write), the clause is discarded (stats counter bumps, no guessed effect)
 * and ARC_DLGRUN_EUNVERIFIED is returned so the runner bumps
 * `unverified_actions` and ignores `*out_subui`. Sub-UI hand-offs
 * (ba/tr/sc/wr) need no accessor — they only request the §8 hand-off.
 * Clauses applied before the discard remain applied (they were
 * deterministic, known effects).
 * `actions_len == 0` leaves `*out_subui = NONE`, returns ARC_DLGRUN_OK. */
int arc_dlg_dsl_exec_actions(const char *actions, size_t actions_len,
                             const arc_dlg_dsl_env *env,
                             arc_dlg_dsl_stats *stats,
                             arc_dlg_subui *out_subui);

/* Extended variant that also reports an action-driven NPC line jump (e.g.
 * `jo <slot> <goto_line>` when `out_jump_line != NULL`). */
int arc_dlg_dsl_exec_actions_ex(const char *actions, size_t actions_len,
                                const arc_dlg_dsl_env *env,
                                arc_dlg_dsl_stats *stats,
                                arc_dlg_subui *out_subui,
                                int32_t *out_jump_line);

/* Resolve a character-creation race/gender label ("Male Human",
 * "Female Half-Elf", ...) to an ARC_DLG_DSL_RACE_* code (0 = unknown).
 * Case-insensitive race word match; the gender prefix is skipped. */
int arc_dlg_dsl_race_code(const char *race_gender);

#endif /* ARCPORT_SCRIPT_DLGEVAL_H */
