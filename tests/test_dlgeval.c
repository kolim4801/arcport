/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-04 tests: fail-closed inline dialogue DSL evaluator
 * (docs/spec/fmt-dlg.md §6/§16.1-6, S7a -> B-069; audit #2).
 *
 * Covers EVERY documented condition token (`re` `ra` `gf` `lf` `qu`/`qb`)
 * on its true AND false path against real mock character/world state, every
 * action token (`gf` `lf` `qu`/`qb` `ru` `re` + the previously missing
 * `ba`/`tr`/`sc`/`wr` sub-UI hand-offs), and the fail-closed contract:
 * unknown tokens / malformed operands / unmodelled state discard the
 * condition (never the old silent `out_ok = 1` pass-through) and are counted
 * aggregate-only. Synthetic mock state; zero game data (LEGAL.md §3). */
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script/dlg.h"
#include "script/dlgeval.h"
#include "script/dlgrun.h"

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

/* --- synthetic mock world state ------------------------------------------- */

#define MOCK_GFLAGS 4096
#define MOCK_LFLAGS 128

typedef struct {
    int32_t reaction;
    int32_t pc_race;
    uint8_t gflags[MOCK_GFLAGS];
    uint8_t lflags[MOCK_LFLAGS];
    int32_t  quest_states[8];      /* qid 0..7, ARC_DLG_DSL_UNKNOWN = unm. */
    int32_t  has_item_id;
    int      has_met;
    int32_t  stat_val;
    int      is_waiting;
    int32_t  area_id;
    /* action sinks */
    int      gflag_writes, lflag_writes, quest_writes, rumor_writes, react_adjs;
    int      item_gives, map_marks, align_adjs, gold_adjs, joins;
    int32_t  last_gflag_idx, last_gflag_val;
    int32_t  last_lflag_idx, last_lflag_val;
    int32_t  last_quest_a, last_quest_b;
    int32_t  last_rumor;
    int32_t  last_react_adj;
    int32_t  last_give_item, last_mark_map, alignment, gold, last_join_slot;
    int32_t  level, aptitude, party_sz, skill_val, trained_id, trained_val;
    int32_t  last_xp, gvars[16], lvars[16], rumors[8], removed_id;
    uint64_t rep_mask, bless_mask;
    int      combat_started, waited, left_party, fate_granted;
} mock_world;

static int32_t mock_reaction(void *u) { return ((mock_world *)u)->reaction; }
static int32_t mock_race(void *u)     { return ((mock_world *)u)->pc_race; }
static int mock_has_item(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    return (w->has_item_id == id) ? 1 : 0;
}
static int mock_has_met(void *u) { return ((mock_world *)u)->has_met ? 1 : 0; }
static int32_t mock_pc_stat_check(void *u, int32_t idx) {
    mock_world *w = (mock_world *)u;
    return (idx >= 0 && idx < 20) ? w->stat_val : ARC_DLG_DSL_UNKNOWN;
}
static int mock_is_waiting(void *u) {
    int w = ((mock_world *)u)->is_waiting;
    return (w == 0 || w == 1) ? w : ARC_DLG_DSL_UNKNOWN;
}
static int32_t mock_area_id(void *u) {
    return ((mock_world *)u)->area_id;
}
static void mock_give_item(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    w->item_gives++;
    w->last_give_item = id;
}
static void mock_mark_map(void *u, int32_t a) {
    mock_world *w = (mock_world *)u;
    w->map_marks++;
    w->last_mark_map = a;
}
static void mock_align_adj(void *u, int32_t d) {
    mock_world *w = (mock_world *)u;
    w->align_adjs++;
    w->alignment += d;
}
static void mock_gold_adj(void *u, int32_t d) {
    mock_world *w = (mock_world *)u;
    w->gold_adjs++;
    w->gold += d;
}
static void mock_join_party(void *u, int32_t s) {
    mock_world *w = (mock_world *)u;
    w->joins++;
    w->last_join_slot = s;
}

static int mock_gflag_get(void *u, int32_t i) {
    mock_world *w = (mock_world *)u;
    if (i < 0 || i >= MOCK_GFLAGS) return ARC_DLG_DSL_UNKNOWN;
    return w->gflags[i] ? 1 : 0;
}
static int mock_lflag_get(void *u, int32_t i) {
    mock_world *w = (mock_world *)u;
    if (i < 0 || i >= MOCK_LFLAGS) return ARC_DLG_DSL_UNKNOWN;
    return w->lflags[i] ? 1 : 0;
}
static int32_t mock_quest_state(void *u, int32_t qid) {
    mock_world *w = (mock_world *)u;
    if (qid < 0 || qid >= 8) return ARC_DLG_DSL_UNKNOWN;
    return w->quest_states[qid];
}
static void mock_gflag_set(void *u, int32_t i, int v) {
    mock_world *w = (mock_world *)u;
    w->gflag_writes++;
    w->last_gflag_idx = i; w->last_gflag_val = v;
    if (i >= 0 && i < MOCK_GFLAGS) w->gflags[i] = (uint8_t)(v ? 1 : 0);
}
static void mock_lflag_set(void *u, int32_t i, int v) {
    mock_world *w = (mock_world *)u;
    w->lflag_writes++;
    w->last_lflag_idx = i; w->last_lflag_val = v;
    if (i >= 0 && i < MOCK_LFLAGS) w->lflags[i] = (uint8_t)(v ? 1 : 0);
}
static void mock_quest_set(void *u, int32_t a, int32_t b) {
    mock_world *w = (mock_world *)u;
    w->quest_writes++;
    w->last_quest_a = a; w->last_quest_b = b;
    if (a >= 0 && a < 8) w->quest_states[a] = b;
}
static void mock_rumor_set(void *u, int32_t r) {
    mock_world *w = (mock_world *)u;
    w->rumor_writes++;
    w->last_rumor = r;
}
static void mock_reaction_adj(void *u, int32_t d) {
    mock_world *w = (mock_world *)u;
    w->react_adjs++;
    w->last_react_adj = d;
    w->reaction += d;
}
static int32_t mock_pc_gold(void *u) { return ((mock_world *)u)->gold; }
static int32_t mock_pc_level(void *u) { return ((mock_world *)u)->level; }
static int32_t mock_pc_alignment(void *u) { return ((mock_world *)u)->alignment; }
static int32_t mock_pc_aptitude(void *u) { return ((mock_world *)u)->aptitude; }
static int mock_rumor_get(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    return (id >= 0 && id < 8 && w->rumors[id]) ? 1 : 0;
}
static int32_t mock_party_size(void *u) { return ((mock_world *)u)->party_sz; }
static int mock_has_follower(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    return (id == 6408 && w->joins > 0) ? 1 : 0;
}
static int mock_has_blessing(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    return (id >= 0 && id < 64) ? (int)((w->bless_mask >> (uint32_t)id) & 1ULL) : 0;
}
static int mock_has_reputation(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    return (id >= 0 && id < 64) ? (int)((w->rep_mask >> (uint32_t)id) & 1ULL) : 0;
}
static int32_t mock_gvar_get(void *u, int32_t i) {
    mock_world *w = (mock_world *)u;
    return (i >= 0 && i < 16) ? w->gvars[i] : 0;
}
static void mock_gvar_set(void *u, int32_t i, int32_t v) {
    mock_world *w = (mock_world *)u;
    if (i >= 0 && i < 16) w->gvars[i] = v;
}
static int32_t mock_lvar_get(void *u, int32_t i) {
    mock_world *w = (mock_world *)u;
    return (i >= 0 && i < 16) ? w->lvars[i] : 0;
}
static void mock_lvar_set(void *u, int32_t i, int32_t v) {
    mock_world *w = (mock_world *)u;
    if (i >= 0 && i < 16) w->lvars[i] = v;
}
static int32_t mock_skill_get(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    return (id == 0) ? w->skill_val : 0;
}
static void mock_skill_train(void *u, int32_t id, int32_t val) {
    mock_world *w = (mock_world *)u;
    w->trained_id = id;
    w->trained_val = val;
}
static void mock_give_xp(void *u, int32_t id) { ((mock_world *)u)->last_xp = id; }
static arc_dlg_runner *g_cancel_runner;
static void mock_start_combat_cancel(void *u)
{
    ((mock_world *)u)->combat_started++;
    if (g_cancel_runner) {
        (void)arc_dlg_runner_cancel(g_cancel_runner, ARC_DLGRUN_P1);
    }
}
static void mock_wait_party(void *u) { ((mock_world *)u)->waited++; }
static void mock_leave_party(void *u) { ((mock_world *)u)->left_party++; }
static void mock_rep_adj(void *u, int32_t id) {
    mock_world *w = (mock_world *)u;
    if (id >= 0 && id < 64) w->rep_mask |= (1ULL << (uint32_t)id);
}
static void mock_remove_item(void *u, int32_t id) { ((mock_world *)u)->removed_id = id; }
static void mock_apt_adj(void *u, int32_t d) { ((mock_world *)u)->aptitude += d; }
static void mock_fate_grant(void *u) { ((mock_world *)u)->fate_granted++; }

static void mock_env_fill(arc_dlg_dsl_env *e, mock_world *w) {
    memset(e, 0, sizeof *e);
    e->user = w;
    e->npc_reaction = mock_reaction;
    e->pc_race      = mock_race;
    e->gflag_get    = mock_gflag_get;
    e->lflag_get    = mock_lflag_get;
    e->quest_state  = mock_quest_state;
    e->gflag_set    = mock_gflag_set;
    e->lflag_set    = mock_lflag_set;
    e->quest_set    = mock_quest_set;
    e->rumor_set    = mock_rumor_set;
    e->reaction_adj = mock_reaction_adj;
    e->has_item     = mock_has_item;
    e->has_met      = mock_has_met;
    e->pc_stat_check= mock_pc_stat_check;
    e->give_item    = mock_give_item;
    e->mark_map     = mock_mark_map;
    e->align_adj    = mock_align_adj;
    e->gold_adj     = mock_gold_adj;
    e->join_party   = mock_join_party;
    e->is_waiting   = mock_is_waiting;
    e->area_id      = mock_area_id;
    e->pc_gold        = mock_pc_gold;
    e->pc_level       = mock_pc_level;
    e->pc_alignment   = mock_pc_alignment;
    e->pc_aptitude    = mock_pc_aptitude;
    e->rumor_get      = mock_rumor_get;
    e->party_size     = mock_party_size;
    e->has_follower   = mock_has_follower;
    e->has_blessing   = mock_has_blessing;
    e->has_reputation = mock_has_reputation;
    e->gvar_get       = mock_gvar_get;
    e->gvar_set       = mock_gvar_set;
    e->lvar_get       = mock_lvar_get;
    e->lvar_set       = mock_lvar_set;
    e->pc_skill_get   = mock_skill_get;
    e->pc_skill_train = mock_skill_train;
    e->give_xp        = mock_give_xp;
    e->start_combat   = mock_start_combat_cancel;
    e->wait_party     = mock_wait_party;
    e->leave_party    = mock_leave_party;
    e->reputation_adj = mock_rep_adj;
    e->remove_item    = mock_remove_item;
    e->aptitude_adj   = mock_apt_adj;
    e->fate_grant     = mock_fate_grant;
}

static int eval_str(const char *s, const arc_dlg_dsl_env *e,
                    arc_dlg_dsl_stats *st, int *ok)
{
    return arc_dlg_dsl_eval_cond(s, strlen(s), e, st, ok);
}

static int act_str(const char *s, const arc_dlg_dsl_env *e,
                   arc_dlg_dsl_stats *st, arc_dlg_subui *sub)
{
    return arc_dlg_dsl_exec_actions(s, strlen(s), e, st, sub);
}

/* --- ARC-04: every condition token, true AND false path ------------------- */

static void t_cond_tokens_true_false(void)
{
    arc_dlg_dsl_env e;
    mock_world w;
    memset(&w, 0, sizeof w);
    mock_env_fill(&e, &w);

    int ok = -1;
    /* re: reaction min (a >= 0) / max (a < 0) */
    w.reaction = 5;
    EXPECT(eval_str("re 5", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("re 4", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("re 6", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("re -5", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("re -4", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);

    /* ra: race gate against the REAL character race (mock = Half-Ogre 8) */
    w.pc_race = ARC_DLG_DSL_RACE_HALF_OGRE;
    EXPECT(eval_str("ra 8", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ra 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("ra -1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ra -8", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    /* a Human-only gate must NOT pass for a Half-Ogre PC (old code hardcoded
     * pc_race = 1 "Human default" and failed open for every non-human). */
    EXPECT(eval_str("ra 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);

    /* gf: global flag equality, both polarities + negative-index mirror */
    w.gflags[7] = 1;
    EXPECT(eval_str("gf 7 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("gf 7 0", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("gf 8 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("gf 8 0", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("gf -7 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);

    /* lf: NPC local flag equality, both polarities */
    w.lflags[3] = 1;
    EXPECT(eval_str("lf 3 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("lf 3 0", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("lf 4 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("lf 4 0", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);

    /* qu / qb: quest state == (a >= 0) / < (a < 0) */
    w.quest_states[5] = 2;
    EXPECT(eval_str("qu 5 2", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("qu 5 3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("qu -5 3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("qu -5 2", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("qb 5 2", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("qb -5 3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);

    /* comma-separated clauses AND together (whitespace + case tolerated) */
    w.reaction = 10; w.gflags[7] = 1; w.quest_states[5] = 2;
    EXPECT(eval_str("re 10, gf 7 1, qu 5 2", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("re 10, gf 7 0, qu 5 2", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("RE 10", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);

    /* retail compact `.dlg` syntax without space before numeric operand + extended opcodes */
    w.reaction = 62; w.gflags[2004] = 1; w.quest_states[1] = 2; w.pc_race = ARC_DLG_DSL_RACE_ELF;
    w.has_item_id = 5606; w.has_met = 0; w.stat_val = 4;
    EXPECT(eval_str("re62", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("re-61", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    w.reaction = 50;
    EXPECT(eval_str("re-61", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("gf2004 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ra2", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("qu-1 3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("in5606", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ni5606", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("ni9999", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("me 0", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ss 1 3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ss 1 5", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    w.is_waiting = 0; w.area_id = 1;
    EXPECT(eval_str("wa 0", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("wa 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("ar-21", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ar 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ar-1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 0);
    w.is_waiting = 1;
    EXPECT(eval_str("wa 1", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);

    /* empty span = always available (fmt-dlg.md §6) */
    EXPECT(eval_str("", &e, NULL, &ok) == ARC_DLGRUN_OK && ok == 1);
}

/* --- ARC-04: fail-closed — unknown / malformed / unmodelled state --------- */

static void t_cond_fail_closed(void)
{
    arc_dlg_dsl_env e;
    arc_dlg_dsl_stats st;
    mock_world w;
    memset(&w, 0, sizeof w);
    mock_env_fill(&e, &w);
    w.pc_race = ARC_DLG_DSL_RACE_HUMAN;
    w.quest_states[1] = 1;

    int ok = -1;
    /* unknown opcode: discarded + counted, never silently true */
    memset(&st, 0, sizeof st);
    ok = 1;
    EXPECT(eval_str("zz 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_tokens == 1 && st.cond_clauses == 1);
    /* opcode must still reject longer alphabetic words ("reaction 5" is NOT "re"),
     * while compact numeric form "re5" evaluates against real state */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("reaction 5", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_tokens == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("wait 0", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_tokens == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("area 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_tokens == 1);
    memset(&st, 0, sizeof st);
    w.reaction = 5;
    EXPECT(eval_str("re5", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(st.unknown_tokens == 0);
    /* one-char clause cannot be a known opcode */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("z 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_tokens == 1);
    /* unknown among true clauses discards the WHOLE condition */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("re 0, zz 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_tokens == 1);

    /* malformed: known opcode, operands do not parse */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("re", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("re xy", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("gf 5", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("qu 5", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("wa", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("ar", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.malformed_clauses == 1);

    /* unmodelled state: NULL accessor / host "unknown" sentinel */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("ra 1", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1); /* baseline */
    {
        arc_dlg_dsl_env partial = e;
        partial.pc_race = NULL; /* race not resolvable -> never guess Human */
        memset(&st, 0, sizeof st);
        EXPECT(eval_str("ra 1", &partial, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
        EXPECT(st.unknown_state == 1);
        EXPECT(eval_str("ra -2", &partial, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
        partial = e;
        partial.is_waiting = NULL;
        memset(&st, 0, sizeof st);
        EXPECT(eval_str("wa 0", &partial, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
        EXPECT(st.unknown_state == 1);
        partial = e;
        partial.area_id = NULL;
        memset(&st, 0, sizeof st);
        EXPECT(eval_str("ar-21", &partial, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
        EXPECT(st.unknown_state == 1);
    }
    w.is_waiting = -1;
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("wa 0", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_state == 1);
    w.is_waiting = 0;
    w.area_id = ARC_DLG_DSL_UNKNOWN;
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("ar 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_state == 1);
    w.area_id = 0;
    w.pc_race = ARC_DLG_DSL_RACE_UNKNOWN; /* unresolved race code */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("ra 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_state == 1);
    w.pc_race = ARC_DLG_DSL_RACE_HUMAN;

    /* OOB flag index: host reports unknown -> discard */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("gf 5000 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_state == 1);
    /* unmodelled quest id */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("qu 99 1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_state == 1);
    /* NULL env: every clause needing state fails closed */
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("re 0", NULL, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.unknown_state == 1);
    /* NULL out_ok is rejected */
    EXPECT(arc_dlg_dsl_eval_cond("re 0", 4, &e, NULL, NULL) == ARC_DLGRUN_EINVAL);
}

/* --- ARC-04: actions — known effects + previously-missing sub-UI hooks ----- */

typedef struct {
    int32_t arg, x, y;
    int result, calls;
} new_token_state;

static int32_t new_stat(void *u, int32_t idx) {
    new_token_state *s = (new_token_state *)u;
    s->arg = idx;
    return s->result;
}
static int new_has(void *u, int32_t id) {
    new_token_state *s = (new_token_state *)u;
    s->arg = id;
    return s->result;
}
static void new_one(void *u, int32_t arg) {
    new_token_state *s = (new_token_state *)u;
    s->arg = arg;
    s->calls++;
}
static void new_teleport(void *u, int32_t x, int32_t y) {
    new_token_state *s = (new_token_state *)u;
    s->x = x;
    s->y = y;
    s->calls++;
}
static void t_new_tokens(void)
{
    arc_dlg_dsl_env e;
    arc_dlg_dsl_stats st;
    arc_dlg_subui sub;
    new_token_state s;
    int ok;
    memset(&e, 0, sizeof e);
    memset(&s, 0, sizeof s);
    e.user = &s;
    EXPECT(eval_str("wp 3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    EXPECT(eval_str("iq 3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    EXPECT(eval_str("bl -3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    EXPECT(eval_str("cu 3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    EXPECT(eval_str("cu -3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    e.pc_stat_check = new_stat;
    e.has_blessing = new_has;
    e.has_curse = new_has;
    s.result = 5;
    EXPECT(eval_str("wp 5", &e, NULL, &ok) == ARC_DLGRUN_OK && ok && s.arg == 5);
    EXPECT(eval_str("iq 5", &e, NULL, &ok) == ARC_DLGRUN_OK && ok && s.arg == 4);
    s.result = 1;
    EXPECT(eval_str("bl 3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok && s.arg == 3);
    EXPECT(eval_str("cu 3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok && s.arg == 3);
    EXPECT(eval_str("cu -3", &e, NULL, &ok) == ARC_DLGRUN_OK && !ok && s.arg == 3);
    s.result = 0;
    EXPECT(eval_str("bl -3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok && s.arg == 3);
    EXPECT(eval_str("cu 3", &e, NULL, &ok) == ARC_DLGRUN_OK && !ok && s.arg == 3);
    EXPECT(eval_str("cu -3", &e, NULL, &ok) == ARC_DLGRUN_OK && ok && s.arg == 3);
    s.result = ARC_DLG_DSL_UNKNOWN;
    EXPECT(eval_str("wp 3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    EXPECT(eval_str("iq 3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    EXPECT(eval_str("bl -3", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    EXPECT(eval_str("cu -4", &e, NULL, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("te 12 -34", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(act_str("ti 45", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(act_str("sp -6", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(act_str("mv 7", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(st.unknown_state == 4 && st.act_applied == 0);
    e.teleport_pc = new_teleport;
    e.advance_time = new_one;
    e.cast_spell = new_one;
    e.play_movie = new_one;
    EXPECT(act_str("te 12 -34", &e, NULL, &sub) == ARC_DLGRUN_OK && s.calls == 1 && s.x == 12 && s.y == -34);
    EXPECT(act_str("ti 45", &e, NULL, &sub) == ARC_DLGRUN_OK && s.calls == 2 && s.arg == 45);
    EXPECT(act_str("sp -6", &e, NULL, &sub) == ARC_DLGRUN_OK && s.calls == 3 && s.arg == -6);
    EXPECT(act_str("mv 7", &e, NULL, &sub) == ARC_DLGRUN_OK && s.calls == 4 && s.arg == 7);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("te 1", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(act_str("ti", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(act_str("sp x", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(act_str("mv 1 2", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(st.malformed_clauses == 4 && s.calls == 4);
}

static void t_actions(void)
{
    arc_dlg_dsl_env e;
    arc_dlg_dsl_stats st;
    mock_world w;
    memset(&w, 0, sizeof w);
    mock_env_fill(&e, &w);

    arc_dlg_subui sub = ARC_DLGRUN_SUBUI_NONE;
    /* world-writing actions apply through the env */
    memset(&st, 0, sizeof st);
    EXPECT(act_str("gf 7 1", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(w.gflag_writes == 1 && w.last_gflag_idx == 7 && w.last_gflag_val == 1 && w.gflags[7] == 1);
    EXPECT(act_str("lf 3 1", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(w.lflag_writes == 1 && w.lflags[3] == 1);
    EXPECT(act_str("qu 5 2", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(w.quest_writes == 1 && w.last_quest_a == 5 && w.last_quest_b == 2 && w.quest_states[5] == 2);
    EXPECT(act_str("qb 6 4", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(w.quest_writes == 2 && w.quest_states[6] == 4);
    EXPECT(act_str("ru 9", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(w.rumor_writes == 1 && w.last_rumor == 9);
    EXPECT(act_str("re 5", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(w.react_adjs == 1 && w.reaction == 5);

    /* retail compact action opcodes + mm/al/$$/in/jo jump */
    int32_t jline = 0;
    EXPECT(arc_dlg_dsl_exec_actions_ex("mm1, in -2804, al+5, $$50, jo 0 74",
                                       strlen("mm1, in -2804, al+5, $$50, jo 0 74"),
                                       &e, &st, &sub, &jline) == ARC_DLGRUN_OK);
    EXPECT(w.map_marks == 1 && w.last_mark_map == 1);
    EXPECT(w.item_gives == 1 && w.last_give_item == -2804);
    EXPECT(w.alignment == 5 && w.gold == 50);
    EXPECT(w.joins == 1 && w.last_join_slot == 0 && jline == 74);

    jline = 0;
    memset(&st, 0, sizeof st);
    EXPECT(arc_dlg_dsl_exec_actions_ex("fl 240, uw 0 518, ce",
                                       strlen("fl 240, uw 0 518, ce"),
                                       &e, &st, &sub, &jline) == ARC_DLGRUN_OK);
    EXPECT(jline == 518 && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.act_applied == 3 && st.subui_requests == 0);
    jline = 99;
    EXPECT(arc_dlg_dsl_exec_actions_ex("uw 0", 4, &e, &st, &sub, &jline) == ARC_DLGRUN_OK);
    EXPECT(jline == 0 && sub == ARC_DLGRUN_SUBUI_NONE);

    /* sub-UI hand-offs: ba existed; tr/sc/wr were parsed-nowhere before
     * ARC-04 (runner kinds existed with no producer). */
    EXPECT(act_str("ba", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_BARTER);
    EXPECT(act_str("tr", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_TRAINING);
    EXPECT(act_str("sc", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_SCHEMATIC);
    EXPECT(act_str("wr", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_WRITTEN);
    EXPECT(st.subui_requests == 4);

    /* combined statement list: effects apply in order, last hand-off wins */
    memset(&w, 0, sizeof w);
    sub = ARC_DLGRUN_SUBUI_NONE;
    EXPECT(act_str("gf 7 1, re 5, wr", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(w.gflags[7] == 1 && w.reaction == 5 && sub == ARC_DLGRUN_SUBUI_WRITTEN);

    /* empty span: no effect */
    sub = ARC_DLGRUN_SUBUI_BARTER;
    EXPECT(act_str("", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_NONE);

    /* fail-closed: unknown action opcode is counted + signalled, sub-UI
     * discarded (the runner bumps unverified_actions and guesses nothing) */
    memset(&st, 0, sizeof st);
    sub = ARC_DLGRUN_SUBUI_NONE;
    EXPECT(act_str("zz 1", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.unknown_tokens == 1);
    /* exact-opcode rule: "trash" is NOT the training hand-off (gate
     * finding: prefix matching accepted unknown opcodes as known) */
    memset(&st, 0, sizeof st);
    sub = ARC_DLGRUN_SUBUI_NONE;
    EXPECT(act_str("trash 1", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.unknown_tokens == 1);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("center", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.unknown_tokens == 1);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("float 240", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.unknown_tokens == 1);
    /* parameterless hand-offs reject trailing garbage (gate finding:
     * "tr garbage" must not request the training UI) */
    memset(&st, 0, sizeof st);
    sub = ARC_DLGRUN_SUBUI_NONE;
    EXPECT(act_str("tr garbage", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("ba now", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("ce garbage", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("fl", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.malformed_clauses == 0);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("uw", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.malformed_clauses == 1);
    /* trailing whitespace after the opcode stays legal */
    memset(&st, 0, sizeof st);
    EXPECT(act_str("tr ", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_TRAINING);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("barter", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.unknown_tokens == 1);
    /* a world-mutating clause whose write callback is NULL is NEVER counted
     * as applied success (gate finding: missing accessor faked the write) */
    {
        arc_dlg_dsl_env partial = e;
        partial.gflag_set = NULL;
        memset(&st, 0, sizeof st);
        sub = ARC_DLGRUN_SUBUI_NONE;
        EXPECT(act_str("gf 7 1", &partial, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
        EXPECT(st.unknown_state == 1 && st.act_applied == 0 && sub == ARC_DLGRUN_SUBUI_NONE);
        partial = e;
        partial.reaction_adj = NULL;
        memset(&st, 0, sizeof st);
        EXPECT(act_str("re 5", &partial, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
        EXPECT(st.unknown_state == 1 && st.act_applied == 0);
        /* sub-UI hand-offs stay valid without any accessor */
        partial = e;
        partial.gflag_set = NULL; partial.lflag_set = NULL; partial.quest_set = NULL;
        partial.rumor_set = NULL; partial.reaction_adj = NULL;
        memset(&st, 0, sizeof st);
        EXPECT(act_str("tr", &partial, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_TRAINING);
    }
    /* malformed operand on a known opcode */
    memset(&st, 0, sizeof st);
    EXPECT(act_str("gf 7", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.malformed_clauses == 1);
    /* known effects before the unknown clause REMAIN applied (they were
     * deterministic), but the hand-off is withheld with the signal */
    memset(&w, 0, sizeof w);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("re 5, ba, zz 1", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(w.reaction == 5 && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.unknown_tokens == 1 && st.act_applied == 2);
    /* NULL out_subui is rejected */
    EXPECT(arc_dlg_dsl_exec_actions("re 5", 5, &e, NULL, NULL) == ARC_DLGRUN_EINVAL);
}

/* --- race code resolution from real character labels ----------------------- */

static void t_race_codes(void)
{
    EXPECT(arc_dlg_dsl_race_code("Male Human") == ARC_DLG_DSL_RACE_HUMAN);
    EXPECT(arc_dlg_dsl_race_code("Female Human") == ARC_DLG_DSL_RACE_HUMAN);
    EXPECT(arc_dlg_dsl_race_code("Male Elf") == ARC_DLG_DSL_RACE_ELF);
    EXPECT(arc_dlg_dsl_race_code("Female Elf") == ARC_DLG_DSL_RACE_ELF);
    EXPECT(arc_dlg_dsl_race_code("Female Half-Elf") == ARC_DLG_DSL_RACE_HALF_ELF);
    EXPECT(arc_dlg_dsl_race_code("Male Halfling") == ARC_DLG_DSL_RACE_HALFLING);
    EXPECT(arc_dlg_dsl_race_code("Male Gnome") == ARC_DLG_DSL_RACE_GNOME);
    EXPECT(arc_dlg_dsl_race_code("Male Dwarf") == ARC_DLG_DSL_RACE_DWARF);
    EXPECT(arc_dlg_dsl_race_code("Female Half-Orc") == ARC_DLG_DSL_RACE_HALF_ORC);
    EXPECT(arc_dlg_dsl_race_code("Male Half-Ogre") == ARC_DLG_DSL_RACE_HALF_OGRE);
    EXPECT(arc_dlg_dsl_race_code("human") == ARC_DLG_DSL_RACE_HUMAN);      /* no prefix */
    EXPECT(arc_dlg_dsl_race_code("MALE HALF-ORC") == ARC_DLG_DSL_RACE_HALF_ORC);
    EXPECT(arc_dlg_dsl_race_code("Elf") == ARC_DLG_DSL_RACE_ELF);
    EXPECT(arc_dlg_dsl_race_code("Martian") == ARC_DLG_DSL_RACE_UNKNOWN);
    EXPECT(arc_dlg_dsl_race_code("") == ARC_DLG_DSL_RACE_UNKNOWN);
    EXPECT(arc_dlg_dsl_race_code(NULL) == ARC_DLG_DSL_RACE_UNKNOWN);
}

/* --- runner integration: withholding is the visible fail-closed effect ---- */

static arc_dlg_dsl_env g_env;
static arc_dlg_dsl_stats g_st;

static int hook_eval_cond(void *user, const char *cond, size_t len, int *ok)
{
    (void)user;
    return arc_dlg_dsl_eval_cond(cond, len, &g_env, &g_st, ok);
}

static int hook_exec_actions(void *user, const char *acts, size_t len,
                             arc_dlg_subui *sub)
{
    (void)user;
    return arc_dlg_dsl_exec_actions(acts, len, &g_env, &g_st, sub);
}

static void t_runner_withholds_on_fail_closed(void)
{
    /* Invented fixture: NPC line 10 with three PC options —
     *   20: condition false against real state  -> withheld (evaluated)
     *   21: unknown token                       -> withheld (fail-closed)
     *   22: condition true                      -> offered */
    static const char *txt =
        "{10}{Hello.}{}{0}{}{0}{}\n"
        "{20}{A.}{}{1}{re 99}{0}{}\n"
        "{21}{B.}{}{1}{zz 1}{0}{}\n"
        "{22}{C.}{}{1}{re 0}{0}{}\n";
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(txt, strlen(txt), &d) == ARC_DLG_OK && d != NULL);
    if (!d) return;

    mock_world w;
    memset(&w, 0, sizeof w);
    mock_env_fill(&g_env, &w);
    memset(&g_st, 0, sizeof g_st);

    arc_dlg_runner r;
    arc_dlg_runner_hooks hooks;
    memset(&hooks, 0, sizeof hooks);
    hooks.eval_cond   = hook_eval_cond;
    hooks.exec_actions = hook_exec_actions;
    arc_dlg_runner_init(&r, &hooks);

    arc_dlg_pc pc;
    memset(&pc, 0, sizeof pc);
    pc.pc_int = 9;
    pc.pc_gender = ARC_DLGRUN_GENDER_MALE;
    EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, d, 10, 1, 2, &pc) == ARC_DLGRUN_OK);
    EXPECT(r.active == 1);
    EXPECT(r.offered_count == 1); /* only the true-condition option remains */
    EXPECT(r.offered[0] && r.offered[0]->num == 22);
    /* unknown-token discard shows up in BOTH telemetry layers */
    EXPECT(r.stats.unverified_conds == 1);
    EXPECT(g_st.unknown_tokens == 1);

    /* choosing the offered option runs its (empty) actions and ends */
    EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 0) == ARC_DLGRUN_OK);
    EXPECT(!r.active && r.end_reason == ARC_DLGRUN_END_RESPONSE_ZERO);
    arc_dlg_free(d);
}

static void t_retail_opcodes_and_barter_reply(void)
{
    mock_world w;
    arc_dlg_dsl_env e;
    arc_dlg_dsl_stats st;
    arc_dlg_subui sub = ARC_DLGRUN_SUBUI_NONE;
    int ok = 0;

    memset(&w, 0, sizeof w);
    w.gold = 250;
    w.level = 3;
    w.alignment = 25;
    w.aptitude = -40;
    w.party_sz = 2;
    w.joins = 1;
    w.skill_val = 18;
    w.quest_states[1] = 2;
    w.gvars[4] = 7;
    w.lvars[2] = 1;
    w.rumors[3] = 1;
    w.bless_mask = (1ULL << 5);
    w.rep_mask = (1ULL << 6);
    mock_env_fill(&e, &w);
    memset(&st, 0, sizeof st);

    EXPECT(eval_str("$$200", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("$$300", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("qa1 2", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("gv4 7", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("lc2 1", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("lv2", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("sk0 18", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("tr0 18", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ps 8", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ps - 2", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("pa 6408", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("pa-6408", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("ru 3", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("rq 3", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ha 5", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("rp 6", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("le 3", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("le + 5", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("ma 40", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("ta 1", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 0);
    EXPECT(eval_str("ma - 5", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 0);
    w.aptitude = 10;
    EXPECT(eval_str("ta + 10", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    w.aptitude = -40;
    w.stat_val = 12;
    EXPECT(eval_str("ss-11", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 0);
    w.stat_val = 0;
    EXPECT(eval_str("ss-11", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);

    memset(&st, 0, sizeof st);
    EXPECT(act_str("tr 0 3", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_NONE);
    EXPECT(st.subui_requests == 0 && w.trained_id == 0 && w.trained_val == 3);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("tr", &e, &st, &sub) == ARC_DLGRUN_OK && sub == ARC_DLGRUN_SUBUI_TRAINING);
    EXPECT(st.subui_requests == 1);
    EXPECT(act_str("gv 4 9, lc 2 5, rq 2, xp 3, ma + 200, ta + 50, co, wa, lv, fp, rp 8, ri 1020",
                   &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(w.gvars[4] == 9 && w.lvars[2] == 5 && w.last_rumor == 2 && w.last_xp == 3);
    EXPECT(w.aptitude == -190 && w.combat_started == 1 && w.waited == 1 && w.left_party == 1);
    EXPECT(w.fate_granted == 1 && (w.rep_mask & (1ULL << 8)) != 0 && w.removed_id == 1020);

    /* {B:} player reply & open_barter shortcut: shortcut resume must not re-run NPC actions or fail one-time entry conds */
    static const char *b_txt =
        "{1}{Welcome to my shop.}{}{0}{gf 1 0}{0}{gf 1 1, re 5}\n"
        "{10}{Let us trade.}{}{1}{}{0}{}\n"
        "{20}{B:}{}{1}{}{25}{}\n"
        "{25}{Farewell.}{}{0}{}{0}{re 7}\n"
        "{30}{Goodbye.}{}{1}{}{0}{}\n";
    arc_dlg *d = NULL;
    EXPECT(arc_dlg_parse(b_txt, strlen(b_txt), &d) == ARC_DLG_OK && d != NULL);
    if (d) {
        mock_world bw;
        memset(&bw, 0, sizeof bw);
        mock_env_fill(&g_env, &bw);
        memset(&g_st, 0, sizeof g_st);
        arc_dlg_runner r;
        arc_dlg_runner_hooks hooks;
        memset(&hooks, 0, sizeof hooks);
        hooks.eval_cond = hook_eval_cond;
        hooks.exec_actions = hook_exec_actions;
        arc_dlg_runner_init(&r, &hooks);
        arc_dlg_pc pc;
        memset(&pc, 0, sizeof pc);
        pc.pc_int = 10;
        pc.pc_gender = ARC_DLGRUN_GENDER_MALE;
        EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, d, 1, 1, 2, &pc) == ARC_DLGRUN_OK);
        EXPECT(r.stats.steps == 1 && bw.gflag_writes == 1 && bw.gflags[1] == 1 &&
               bw.react_adjs == 1 && bw.reaction == 5);
        EXPECT(arc_dlg_runner_open_barter(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);
        EXPECT(r.subui == ARC_DLGRUN_SUBUI_BARTER);
        EXPECT(arc_dlg_runner_close_subui(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);
        EXPECT(r.active && r.subui == ARC_DLGRUN_SUBUI_NONE && r.npc && r.npc->num == 1);
        EXPECT(r.stats.steps == 1 && bw.gflag_writes == 1 &&
               bw.react_adjs == 1 && bw.reaction == 5);
        EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, 1) == ARC_DLGRUN_OK);
        EXPECT(r.subui == ARC_DLGRUN_SUBUI_BARTER);
        EXPECT(arc_dlg_runner_close_subui(&r, ARC_DLGRUN_P1) == ARC_DLGRUN_OK);
        EXPECT(r.active && r.subui == ARC_DLGRUN_SUBUI_NONE && r.npc && r.npc->num == 25);
        EXPECT(r.stats.steps == 2 && bw.react_adjs == 2 && bw.reaction == 12);
        arc_dlg_free(d);
    }

    /* Regression: reject integer overflow, INT32_MIN, and trailing garbage; keep closed on cancel */
    memset(&st, 0, sizeof st);
    EXPECT(act_str("ta + 2147483648", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("gv 1 999999999999", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(act_str("gv 1 2junk", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED);
    EXPECT(st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    ok = 1;
    EXPECT(eval_str("re 5abc", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && ok == 0);
    EXPECT(st.malformed_clauses == 1);

    /* Combat cancels dialogue even when the reply requests barter. */
    {
        static const char *co_txt =
            "{1}{What do you want?}{}{0}{}{0}{}\n"
            "{10}{Prepare to die!}{}{1}{}{1}{co}\n"
            "{11}{Fight the merchant.}{}{1}{}{1}{co,ba}\n"
            "{12}{B:}{}{1}{}{1}{co}\n";
        arc_dlg *cod = NULL;
        EXPECT(arc_dlg_parse(co_txt, strlen(co_txt), &cod) == ARC_DLG_OK && cod != NULL);
        if (cod) {
            arc_dlg_runner r;
            arc_dlg_runner_hooks hooks;
            memset(&hooks, 0, sizeof hooks);
            mock_env_fill(&g_env, &w);
            hooks.eval_cond = hook_eval_cond;
            hooks.exec_actions = hook_exec_actions;
            arc_dlg_runner_init(&r, &hooks);
            g_cancel_runner = &r;
            arc_dlg_pc pc = { 10, ARC_DLGRUN_GENDER_MALE, 0 };
            for (int i = 0; i < 3; i++) {
                w.combat_started = 0;
                EXPECT(arc_dlg_runner_open(&r, ARC_DLGRUN_P1, cod, 1, 1, 2, &pc) == ARC_DLGRUN_OK);
                EXPECT(arc_dlg_runner_choose(&r, ARC_DLGRUN_P1, i) == ARC_DLGRUN_OK);
                EXPECT(w.combat_started == 1 && r.active == 0 && r.subui == ARC_DLGRUN_SUBUI_NONE);
            }
            g_cancel_runner = NULL;
            arc_dlg_free(cod);
        }
    }
}

static void t_signed_gaps_and_bare_fl(void)
{
    mock_world w = {0};
    arc_dlg_dsl_env e;
    arc_dlg_dsl_stats st = {0};
    arc_dlg_subui sub = ARC_DLGRUN_SUBUI_NONE;
    int ok = 0;
    mock_env_fill(&e, &w);

    EXPECT(act_str("re - 5", &e, &st, &sub) == ARC_DLGRUN_OK && w.reaction == -5);
    EXPECT(act_str("re + 10", &e, &st, &sub) == ARC_DLGRUN_OK && w.reaction == 5);
    EXPECT(act_str("$$ - 500", &e, &st, &sub) == ARC_DLGRUN_OK && w.gold == -500);
    EXPECT(act_str("al + 25", &e, &st, &sub) == ARC_DLGRUN_OK && w.alignment == 25);
    EXPECT(act_str("al - 10", &e, &st, &sub) == ARC_DLGRUN_OK && w.alignment == 15);
    EXPECT(act_str("fl", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(act_str("fl 3", &e, &st, &sub) == ARC_DLGRUN_OK);
    EXPECT(act_str("lv, fl", &e, &st, &sub) == ARC_DLGRUN_OK && w.left_party == 1);
    EXPECT(act_str("fl  ,co", &e, &st, &sub) == ARC_DLGRUN_OK && w.combat_started == 1);
    EXPECT(eval_str("re - 40", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("$$ - 99", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 1);
    EXPECT(eval_str("al - 10", &e, &st, &ok) == ARC_DLGRUN_OK && ok == 0);

    memset(&st, 0, sizeof st);
    EXPECT(act_str("fl junk", &e, &st, &sub) == ARC_DLGRUN_EUNVERIFIED && st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("co.fl 5", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok && st.unknown_tokens == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("lf1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok && st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("qu1", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok && st.malformed_clauses == 1);
    memset(&st, 0, sizeof st);
    w.lvars[1] = 1;
    EXPECT(eval_str("lc1", &e, &st, &ok) == ARC_DLGRUN_OK && ok && st.malformed_clauses == 0);
    memset(&st, 0, sizeof st);
    EXPECT(eval_str("99", &e, &st, &ok) == ARC_DLGRUN_EUNVERIFIED && !ok && st.unknown_tokens == 1);
}

int main(void)
{
    t_cond_tokens_true_false();
    t_cond_fail_closed();
    t_actions();
    t_new_tokens();
    t_race_codes();
    t_runner_withholds_on_fail_closed();
    t_retail_opcodes_and_barter_reply();
    t_signed_gaps_and_bare_fl();
    if (fails == 0) { printf("dlgeval: all tests passed\n"); return 0; }
    printf("dlgeval: %d FAILURES\n", fails);
    return 1;
}
