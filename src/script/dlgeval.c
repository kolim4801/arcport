/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-04: fail-closed inline dialogue DSL evaluator — implementation.
 * See src/script/dlgeval.h for the token table and the fail-closed contract
 * (docs/spec/fmt-dlg.md §6/§16.1-6, S7a -> B-069; LEGAL.md §3 aggregate-only
 * telemetry). */
#include "script/dlgeval.h"

#include <string.h>

/* --- small helpers -------------------------------------------------------- */

static int clause_trailing_ok(const char *p, const char *end)
{
    while (p < end) {
        if (*p != ' ' && *p != '\t') return 0;
        p++;
    }
    return 1;
}

static int parse_dsl_int(const char **p, const char *end, int32_t *out)
{
    const char *s = *p;
    while (s < end && (*s == ' ' || *s == '\t')) s++;
    if (s >= end) return 0;
    int64_t sign = 1;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') { s++; }
    if (s >= end || *s < '0' || *s > '9') return 0;
    int64_t val = 0;
    while (s < end && *s >= '0' && *s <= '9') {
        val = val * 10 + (int64_t)(*s - '0');
        if (val > (int64_t)INT32_MAX) return 0;
        s++;
    }
    int64_t res = val * sign;
    if (res <= (int64_t)INT32_MIN || res > (int64_t)INT32_MAX) return 0;
    *out = (int32_t)res;
    *p = s;
    return 1;
}

static int parse_dsl_signed_gap_int(const char **p, const char *end, int32_t *out)
{
    const char *s = *p;
    while (s < end && (*s == ' ' || *s == '\t')) s++;
    if (s >= end) return 0;
    int64_t sign = 1;
    if (*s == '-' || *s == '+') {
        sign = (*s == '-') ? -1 : 1;
        s++;
        while (s < end && (*s == ' ' || *s == '\t')) s++;
    }
    if (s >= end || *s < '0' || *s > '9') return 0;
    int64_t val = 0;
    while (s < end && *s >= '0' && *s <= '9') {
        val = val * 10 + (int64_t)(*s - '0');
        if (val > (int64_t)INT32_MAX) return 0;
        s++;
    }
    int64_t res = val * sign;
    if (res <= (int64_t)INT32_MIN || res > (int64_t)INT32_MAX) return 0;
    *out = (int32_t)res;
    *p = s;
    return 1;
}

static int parse_dsl_int_end(const char **p, const char *end, int32_t *out)
{
    return parse_dsl_int(p, end, out) && clause_trailing_ok(*p, end);
}

static int parse_dsl_signed_gap_int_end(const char **p, const char *end, int32_t *out)
{
    return parse_dsl_signed_gap_int(p, end, out) && clause_trailing_ok(*p, end);
}

/* Lower-cased first two bytes of the clause opcode (ASCII only). */
static void clause_opcode(const char *p, const char *clause_end,
                          char *c0, char *c1)
{
    if (clause_end - p >= 1 && p[0] >= 'A' && p[0] <= 'Z') *c0 = (char)(p[0] + 32);
    else if (clause_end - p >= 1)                          *c0 = p[0];
    else                                                   *c0 = '\0';
    if (clause_end - p >= 2 && p[1] >= 'A' && p[1] <= 'Z') *c1 = (char)(p[1] + 32);
    else if (clause_end - p >= 2)                          *c1 = p[1];
    else                                                   *c1 = '\0';
}

/* An opcode is EXACTLY the two letters `p[0..1]`: the next byte must be a
 * separator (space/tab) or the clause end. `trash`/`re5`/`reaction` are NOT
 * `tr`/`re` (ARC-04 gate finding: prefix matching accepted unknown opcodes
 * as known tokens). */
static int opcode_is_exact(const char *p, const char *clause_end)
{
    if (clause_end - p < 2) return 0;
    return (p + 2 == clause_end) || p[2] == ' ' || p[2] == '\t';
}

/* Parameterized 2-character opcodes may omit whitespace before a signed/unsigned
 * integer operand in real retail `.dlg` files (e.g. `re62`, `re-61`,
 * `gf2004 1`, `ru2013`, `mm1`, `$$50`), while still rejecting longer alphabetic
 * words (`reaction`, `trash`, `barter`). */
static int opcode_is_param(const char *p, const char *clause_end)
{
    if (clause_end - p < 2) return 0;
    if (p + 2 == clause_end) return 1;
    char c = p[2];
    return c == ' ' || c == '\t' || c == '+' || c == '-' || (c >= '0' && c <= '9');
}

/* --- conditions ----------------------------------------------------------- */

/* Verdict of one condition clause. */
enum {
    COND_TRUE = 1,
    COND_FALSE = 0,
    COND_UNKNOWN_OP = -1,  /* opcode not in the known set                */
    COND_MALFORMED = -2,   /* known opcode, operand did not parse        */
    COND_UNKNOWN_STATE = -3 /* NULL accessor / host reported "unknown"   */
};

static int eval_cond_clause(char c0, char c1, const char *argp,
                            const char *clause_end, const arc_dlg_dsl_env *env)
{
    int32_t a = 0, b = 0;
    if (c0 == 'r' && c1 == 'e') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->npc_reaction) return COND_UNKNOWN_STATE;
        int32_t r = env->npc_reaction(env->user);
        if (r == ARC_DLG_DSL_UNKNOWN)  return COND_UNKNOWN_STATE;
        return (a >= 0) ? (r >= a) : (r <= -a);
    }
    if (c0 == 'r' && c1 == 'a') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->pc_race)    return COND_UNKNOWN_STATE;
        int32_t race = env->pc_race(env->user);
        if (race <= ARC_DLG_DSL_RACE_UNKNOWN) {
            /* real character race unresolved -> never guess "Human" */
            return COND_UNKNOWN_STATE;
        }
        return (a >= 0) ? (race == a) : (race != -a);
    }
    if (c0 == 'g' && c1 == 'f') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
        if (!env || !env->gflag_get)  return COND_UNKNOWN_STATE;
        int bit = env->gflag_get(env->user, (a < 0) ? -a : a);
        if (bit != 0 && bit != 1)     return COND_UNKNOWN_STATE;
        return ((bit != 0) == (b != 0)) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'l' && c1 == 'f') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
        if (!env || !env->lflag_get)  return COND_UNKNOWN_STATE;
        int bit = env->lflag_get(env->user, (a < 0) ? -a : a);
        if (bit != 0 && bit != 1)     return COND_UNKNOWN_STATE;
        return ((bit != 0) == (b != 0)) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'q' && (c1 == 'u' || c1 == 'b')) {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
        if (!env || !env->quest_state) return COND_UNKNOWN_STATE;
        int32_t qs = env->quest_state(env->user, (a < 0) ? -a : a);
        if (qs == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return ((a >= 0) ? (qs == b) : (qs < b)) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'i' && c1 == 'n') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->has_item) return COND_UNKNOWN_STATE;
        int has = env->has_item(env->user, a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (has != 0) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'n' && c1 == 'i') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->has_item) return COND_UNKNOWN_STATE;
        int has = env->has_item(env->user, a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (has == 0) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'm' && c1 == 'e') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->has_met) return COND_UNKNOWN_STATE;
        int met = env->has_met(env->user);
        if (met == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return ((met != 0) == (a != 0)) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 's' && c1 == 's') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        int has_thresh = 0;
        while (argp < clause_end && (*argp == ' ' || *argp == '\t')) argp++;
        if (argp < clause_end) {
            if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
            has_thresh = 1;
        }
        if (!env || !env->pc_stat_check) return COND_UNKNOWN_STATE;
        int32_t idx = (a < 0 && !has_thresh) ? -a : a;
        int32_t sv = env->pc_stat_check(env->user, idx);
        if (sv == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        if (has_thresh) return (sv >= b) ? COND_TRUE : COND_FALSE;
        return (a >= 0) ? ((sv != 0) ? COND_TRUE : COND_FALSE)
                        : ((sv == 0) ? COND_TRUE : COND_FALSE);
    }
    if (c0 == 'w' && c1 == 'a') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->is_waiting) return COND_UNKNOWN_STATE;
        int w = env->is_waiting(env->user);
        if (w != 0 && w != 1) return COND_UNKNOWN_STATE;
        return ((w != 0) == (a != 0)) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'a' && c1 == 'r') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->area_id) return COND_UNKNOWN_STATE;
        int32_t area = env->area_id(env->user);
        if (area == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (area == a) : (area != -a);
    }
    if (c0 == '$' && c1 == '$') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->pc_gold) return COND_UNKNOWN_STATE;
        int32_t g = env->pc_gold(env->user);
        if (g == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (g >= a) : (g <= -a);
    }
    if (c0 == 'q' && c1 == 'a') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
        if (!env || !env->quest_state) return COND_UNKNOWN_STATE;
        int32_t qs = env->quest_state(env->user, (a < 0) ? -a : a);
        if (qs == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return ((a >= 0) ? (qs >= b) : (qs < b)) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'g' && c1 == 'v') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
        if (!env || !env->gvar_get) return COND_UNKNOWN_STATE;
        int32_t v = env->gvar_get(env->user, (a < 0) ? -a : a);
        if (v == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return ((a >= 0) ? (v == b) : (v != b)) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'l' && (c1 == 'c' || c1 == 'v')) {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        int has_b = 0;
        while (argp < clause_end && (*argp == ' ' || *argp == '\t')) argp++;
        if (argp < clause_end) {
            if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
            has_b = 1;
        }
        if (!env || !env->lvar_get) return COND_UNKNOWN_STATE;
        int32_t v = env->lvar_get(env->user, (a < 0) ? -a : a);
        if (v == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        if (has_b) return ((a >= 0) ? (v == b) : (v != b)) ? COND_TRUE : COND_FALSE;
        return (a >= 0) ? ((v != 0) ? COND_TRUE : COND_FALSE)
                        : ((v == 0) ? COND_TRUE : COND_FALSE);
    }
    if ((c0 == 's' && c1 == 'k') || (c0 == 't' && c1 == 'r')) {
        if (!parse_dsl_int(&argp, clause_end, &a)) return COND_MALFORMED;
        int has_b = 0;
        while (argp < clause_end && (*argp == ' ' || *argp == '\t')) argp++;
        if (argp < clause_end) {
            if (!parse_dsl_int_end(&argp, clause_end, &b)) return COND_MALFORMED;
            has_b = 1;
        }
        if (!env || !env->pc_skill_get) return COND_UNKNOWN_STATE;
        int32_t sv = env->pc_skill_get(env->user, (a < 0) ? -a : a);
        if (sv == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        if (has_b) return (b >= 0) ? (sv >= b) : (sv <= -b);
        return (a >= 0) ? (sv != 0) : (sv == 0);
    }
    if (c0 == 'r' && (c1 == 'u' || c1 == 'q')) {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->rumor_get) return COND_UNKNOWN_STATE;
        int has = env->rumor_get(env->user, (a < 0) ? -a : a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (has != 0) : (has == 0);
    }
    if (c0 == 'p' && c1 == 's') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->party_size) return COND_UNKNOWN_STATE;
        int32_t ps = env->party_size(env->user);
        if (ps == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (ps < a) : (ps >= -a);
    }
    if ((c0 == 'p' && c1 == 'a') || (c0 == 'f' && c1 == 'o')) {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->has_follower) return COND_UNKNOWN_STATE;
        int has = env->has_follower(env->user, (a < 0) ? -a : a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (has != 0) : (has == 0);
    }
    if (c0 == 'h' && c1 == 'a') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->has_blessing) return COND_UNKNOWN_STATE;
        int has = env->has_blessing(env->user, (a < 0) ? -a : a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (has != 0) : (has == 0);
    }
    if ((c0 == 'b' && c1 == 'l') || (c0 == 'c' && c1 == 'u')) {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (a == INT32_MIN) return COND_MALFORMED;
        if (!env || (c0 == 'b' ? !env->has_blessing : !env->has_curse))
            return COND_UNKNOWN_STATE;
        int has = (c0 == 'b') ? env->has_blessing(env->user, (a < 0) ? -a : a)
                              : env->has_curse(env->user, (a < 0) ? -a : a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (has != 0) : (has == 0);
    }
    if (c0 == 'r' && c1 == 'p') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->has_reputation) return COND_UNKNOWN_STATE;
        int has = env->has_reputation(env->user, (a < 0) ? -a : a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (has != 0) : (has == 0);
    }
    if (c0 == 'i' && c1 == 'a') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->has_item) return COND_UNKNOWN_STATE;
        int has = env->has_item(env->user, (a < 0) ? -a : a);
        if (has == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (has != 0) : (has == 0);
    }
    if (c0 == 'n' && c1 == 'a') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->npc_reaction) return COND_UNKNOWN_STATE;
        int32_t r = env->npc_reaction(env->user);
        if (r == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (r >= a) ? COND_TRUE : COND_FALSE;
    }
    if (c0 == 'l' && c1 == 'e') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->pc_level) return COND_UNKNOWN_STATE;
        int32_t lv = env->pc_level(env->user);
        if (lv == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (lv >= a) : (lv <= -a);
    }
    if (c0 == 'a' && c1 == 'l') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->pc_alignment) return COND_UNKNOWN_STATE;
        int32_t al = env->pc_alignment(env->user);
        if (al == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (al >= a) : (al <= a);
    }
    if ((c0 == 'm' && c1 == 'a') || (c0 == 't' && c1 == 'a')) {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->pc_aptitude) return COND_UNKNOWN_STATE;
        int32_t apt = env->pc_aptitude(env->user);
        if (apt == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        int32_t val = (c0 == 'm') ? ((apt < 0) ? -apt : 0) : ((apt > 0) ? apt : 0);
        return (a >= 0) ? (val >= a) : (val <= -a);
    }
    if ((c0 == 's' && c1 == 't') || (c0 == 'c' && c1 == 'n') ||
        (c0 == 'd' && c1 == 'x') || (c0 == 'b' && c1 == 'e') ||
        (c0 == 'p' && c1 == 'e') || (c0 == 'c' && c1 == 'h') ||
        (c0 == 'w' && c1 == 'p') || (c0 == 'i' && c1 == 'q')) {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return COND_MALFORMED;
        if (!env || !env->pc_stat_check) return COND_UNKNOWN_STATE;
        int32_t sidx = (c0 == 's') ? 0 : (c0 == 'c' && c1 == 'n') ? 1
                     : (c0 == 'd') ? 2 : (c0 == 'b') ? 3
                     : (c0 == 'i') ? 4 : (c0 == 'w') ? 5
                     : (c0 == 'p') ? 6 : 7;
        int32_t sv = env->pc_stat_check(env->user, sidx);
        if (sv == ARC_DLG_DSL_UNKNOWN) return COND_UNKNOWN_STATE;
        return (a >= 0) ? (sv >= a) : (sv <= -a);
    }
    return COND_UNKNOWN_OP;
}

int arc_dlg_dsl_eval_cond(const char *cond, size_t cond_len,
                          const arc_dlg_dsl_env *env,
                          arc_dlg_dsl_stats *stats, int *out_ok)
{
    if (!out_ok) return ARC_DLGRUN_EINVAL;
    *out_ok = 0;
    if (!cond && cond_len > 0) return ARC_DLGRUN_EINVAL;
    if (cond_len == 0) { *out_ok = 1; return ARC_DLGRUN_OK; } /* §6: no gate */

    const char *p = cond;
    const char *end = cond + cond_len;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == ',')) p++;
        if (p >= end) break;
        const char *clause_end = p;
        while (clause_end < end && *clause_end != ',') clause_end++;

        char c0, c1;
        clause_opcode(p, clause_end, &c0, &c1);
        int v = opcode_is_param(p, clause_end)
                    ? eval_cond_clause(c0, c1, p + 2, clause_end, env)
                    : COND_UNKNOWN_OP;
        if (stats) stats->cond_clauses++;
        if (v == COND_TRUE) {
            p = clause_end + 1;
            continue;
        }
        if (v == COND_FALSE) {
            if (stats) stats->cond_eval_false++;
            *out_ok = 0;
            return ARC_DLGRUN_OK; /* evaluated against real state: false */
        }
        /* ARC-04 fail-closed: unknown opcode / malformed operands /
         * unmodelled state -> discard the WHOLE condition, count it, signal
         * EUNVERIFIED (never the old silent pass-through). */
        if (stats) {
            if (v == COND_UNKNOWN_OP)    stats->unknown_tokens++;
            else if (v == COND_MALFORMED) stats->malformed_clauses++;
            else                          stats->unknown_state++;
        }
        *out_ok = 0;
        return ARC_DLGRUN_EUNVERIFIED;
    }
    *out_ok = 1;
    return ARC_DLGRUN_OK;
}

/* --- actions --------------------------------------------------------------- */

/* Apply one action clause. Returns 0 applied, 1 malformed operands,
 * 2 unknown opcode, 3 unmodelled state (required write callback NULL). */
static int exec_act_clause(char c0, char c1, const char *argp,
                           const char *clause_end, arc_dlg_subui *subui,
                           int32_t *out_jump_line, const arc_dlg_dsl_env *env)
{
    int32_t a = 0, b = 0;
    if (c0 == 't' && c1 == 'e') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        if (!env || !env->teleport_pc) return 3;
        env->teleport_pc(env->user, a, b);
        return 0;
    }
    if ((c0 == 't' && c1 == 'i') || (c0 == 's' && c1 == 'p') ||
        (c0 == 'm' && c1 == 'v')) {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        if (!env) return 3;
        if (c0 == 't') {
            if (!env->advance_time) return 3;
            env->advance_time(env->user, a);
        } else if (c0 == 's') {
            if (!env->cast_spell) return 3;
            env->cast_spell(env->user, a);
        } else {
            if (!env->play_movie) return 3;
            env->play_movie(env->user, a);
        }
        return 0;
    }
    if (c0 == 'g' && c1 == 'f') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        if (!env || !env->gflag_set) return 3; /* never fake the write */
        env->gflag_set(env->user, a, (b != 0));
        return 0;
    }
    if (c0 == 'l' && c1 == 'f') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        if (!env || !env->lflag_set) return 3;
        env->lflag_set(env->user, a, (b != 0));
        return 0;
    }
    if (c0 == 'q' && (c1 == 'u' || c1 == 'b')) {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        if (!env || !env->quest_set) return 3;
        env->quest_set(env->user, a, b);
        return 0;
    }
    if (c0 == 'r' && c1 == 'u') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->rumor_set) return 3;
        env->rumor_set(env->user, a);
        return 0;
    }
    if (c0 == 'r' && c1 == 'e') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->reaction_adj) return 3;
        env->reaction_adj(env->user, a);
        return 0;
    }
    if (c0 == 'i' && c1 == 'n') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->give_item) return 3;
        env->give_item(env->user, a);
        return 0;
    }
    if (c0 == 'm' && c1 == 'm') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->mark_map) return 3;
        env->mark_map(env->user, a);
        return 0;
    }
    if (c0 == 'a' && c1 == 'l') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->align_adj) return 3;
        env->align_adj(env->user, a);
        return 0;
    }
    if (c0 == '$' && c1 == '$') {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->gold_adj) return 3;
        env->gold_adj(env->user, a);
        return 0;
    }
    if (c0 == 'j' && c1 == 'o') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        int has_jump = 0;
        while (argp < clause_end && (*argp == ' ' || *argp == '\t')) argp++;
        if (argp < clause_end) {
            if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
            has_jump = 1;
        }
        if (!env || !env->join_party) return 3;
        env->join_party(env->user, a);
        if (has_jump && b > 0 && out_jump_line) *out_jump_line = b;
        return 0;
    }
    if (c0 == 'f' && c1 == 'l') {
        if (!clause_trailing_ok(argp, clause_end) &&
            !parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        return 0;
    }
    if (c0 == 'u' && c1 == 'w') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        int has_jump = 0;
        while (argp < clause_end && (*argp == ' ' || *argp == '\t')) argp++;
        if (argp < clause_end) {
            if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
            has_jump = 1;
        }
        (void)a;
        if (has_jump && b > 0 && out_jump_line) *out_jump_line = b;
        return 0;
    }
    if (c0 == 'g' && c1 == 'v') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        if (!env || !env->gvar_set) return 3;
        env->gvar_set(env->user, a, b);
        return 0;
    }
    if (c0 == 'l' && c1 == 'c') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        if (!env || !env->lvar_set) return 3;
        env->lvar_set(env->user, a, b);
        return 0;
    }
    if (c0 == 'x' && c1 == 'p') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->give_xp) return 3;
        env->give_xp(env->user, a);
        return 0;
    }
    if (c0 == 'r' && c1 == 'q') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->rumor_set) return 3;
        env->rumor_set(env->user, a);
        return 0;
    }
    if (c0 == 'r' && c1 == 'p') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->reputation_adj) return 3;
        env->reputation_adj(env->user, a);
        return 0;
    }
    if (c0 == 's' && c1 == 's') {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        int has_b = 0;
        while (argp < clause_end && (*argp == ' ' || *argp == '\t')) argp++;
        if (argp < clause_end) {
            if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
            has_b = 1;
        }
        if (!env || !env->pc_skill_train) return 3;
        env->pc_skill_train(env->user, a, has_b ? b : 1);
        return 0;
    }
    if ((c0 == 'm' && c1 == 'a') || (c0 == 't' && c1 == 'a')) {
        if (!parse_dsl_signed_gap_int_end(&argp, clause_end, &a)) return 1;
        if (!env || !env->aptitude_adj) return 3;
        env->aptitude_adj(env->user, (c0 == 'm') ? -a : a);
        return 0;
    }
    if (c0 == 't' && c1 == 'r') {
        const char *q = argp;
        while (q < clause_end && (*q == ' ' || *q == '\t')) q++;
        if (q == clause_end) {
            *subui = ARC_DLGRUN_SUBUI_TRAINING;
            return 0;
        }
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        if (!env || !env->pc_skill_train) return 3;
        env->pc_skill_train(env->user, a, b);
        return 0;
    }
    if (c0 == 'c' && c1 == 'o') {
        for (const char *q = argp; q < clause_end; q++) {
            if (*q != ' ' && *q != '\t') return 1;
        }
        if (!env || !env->start_combat) return 3;
        env->start_combat(env->user);
        return 0;
    }
    if (c0 == 'w' && c1 == 'a') {
        for (const char *q = argp; q < clause_end; q++) {
            if (*q != ' ' && *q != '\t') return 1;
        }
        if (!env || !env->wait_party) return 3;
        env->wait_party(env->user);
        return 0;
    }
    if (c0 == 'l' && c1 == 'v') {
        for (const char *q = argp; q < clause_end; q++) {
            if (*q != ' ' && *q != '\t') return 1;
        }
        if (!env || !env->leave_party) return 3;
        env->leave_party(env->user);
        return 0;
    }
    if (c0 == 'f' && c1 == 'p') {
        for (const char *q = argp; q < clause_end; q++) {
            if (*q != ' ' && *q != '\t') return 1;
        }
        if (!env || !env->fate_grant) return 3;
        env->fate_grant(env->user);
        return 0;
    }
    if (c0 == 'r' && c1 == 'i') {
        const char *q = argp;
        while (q < clause_end && (*q == ' ' || *q == '\t')) q++;
        int has_a = 0;
        if (q < clause_end) {
            if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
            has_a = 1;
        }
        if (!env || !env->remove_item) return 3;
        env->remove_item(env->user, has_a ? a : 0);
        return 0;
    }
    if ((c0 == 's' && c1 == 'o') || (c0 == 's' && c1 == 'u') ||
        (c0 == 'n' && c1 == 'k') || (c0 == 'i' && c1 == 'i') ||
        (c0 == 'c' && c1 == 'e')) {
        for (const char *q = argp; q < clause_end; q++) {
            if (*q != ' ' && *q != '\t') return 1;
        }
        return 0;
    }
    if ((c0 == 'e' && c1 == 't') || (c0 == 'n' && c1 == 'p')) {
        if (!parse_dsl_int(&argp, clause_end, &a)) return 1;
        if (!parse_dsl_int_end(&argp, clause_end, &b)) return 1;
        return 0;
    }
    if (c0 == 'o' && c1 == 'r') {
        if (!parse_dsl_int_end(&argp, clause_end, &a)) return 1;
        return 0;
    }
    /* Sub-UI hand-offs need no state accessor — they only request the §8
     * hand-off; the runner/host owns whether it can be served. They are
     * parameterless: anything but trailing whitespace after the opcode is a
     * malformed clause (fail-closed, gate finding: `tr garbage` must not
     * request the training UI). */
    if ((c0 == 'b' && c1 == 'a') ||
        (c0 == 's' && c1 == 'c') || (c0 == 'w' && c1 == 'r')) {
        for (const char *q = argp; q < clause_end; q++) {
            if (*q != ' ' && *q != '\t') return 1;
        }
        if (c0 == 'b')      *subui = ARC_DLGRUN_SUBUI_BARTER;
        else if (c0 == 's') *subui = ARC_DLGRUN_SUBUI_SCHEMATIC;
        else                *subui = ARC_DLGRUN_SUBUI_WRITTEN;
        return 0;
    }
    return 2; /* unknown opcode */
}

int arc_dlg_dsl_exec_actions_ex(const char *actions, size_t actions_len,
                                const arc_dlg_dsl_env *env,
                                arc_dlg_dsl_stats *stats,
                                arc_dlg_subui *out_subui,
                                int32_t *out_jump_line)
{
    if (!out_subui) return ARC_DLGRUN_EINVAL;
    *out_subui = ARC_DLGRUN_SUBUI_NONE;
    if (out_jump_line) *out_jump_line = 0;
    if (!actions && actions_len > 0) return ARC_DLGRUN_EINVAL;
    if (actions_len == 0) return ARC_DLGRUN_OK; /* §6: no effect */

    arc_dlg_subui subui = ARC_DLGRUN_SUBUI_NONE;
    const char *p = actions;
    const char *end = actions + actions_len;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == ',')) p++;
        if (p >= end) break;
        const char *clause_end = p;
        while (clause_end < end && *clause_end != ',') clause_end++;

        char c0, c1;
        clause_opcode(p, clause_end, &c0, &c1);
        if (stats) stats->act_clauses++;
        int is_subui = (c0 == 'b' && c1 == 'a') || (c0 == 's' && c1 == 'c') ||
                       (c0 == 'w' && c1 == 'r');
        int is_exact = is_subui || (c0 == 'c' && c1 == 'e') || (c0 == 'c' && c1 == 'o') ||
                       (c0 == 'w' && c1 == 'a') || (c0 == 'l' && c1 == 'v') ||
                       (c0 == 'f' && c1 == 'p') || (c0 == 's' && c1 == 'o') ||
                       (c0 == 's' && c1 == 'u') || (c0 == 'n' && c1 == 'k') ||
                       (c0 == 'i' && c1 == 'i');
        int op_ok = is_exact ? opcode_is_exact(p, clause_end)
                             : opcode_is_param(p, clause_end);
        int rc = 2;
        arc_dlg_subui clause_subui = ARC_DLGRUN_SUBUI_NONE;
        if (op_ok) {
            rc = exec_act_clause(c0, c1, p + 2, clause_end, &clause_subui,
                                 out_jump_line, env);
        }
        if (rc == 0) {
            if (stats) stats->act_applied++;
            if (clause_subui != ARC_DLGRUN_SUBUI_NONE) {
                subui = clause_subui;
                if (stats) stats->subui_requests++;
            }
        } else if (rc == 1) {
            /* ARC-04 fail-closed: known opcode, operands did not parse —
             * discard the clause, count it, never guess an effect. */
            if (stats) stats->malformed_clauses++;
            *out_subui = ARC_DLGRUN_SUBUI_NONE;
            return ARC_DLGRUN_EUNVERIFIED;
        } else if (rc == 3) {
            /* required write callback is NULL: the effect cannot be applied
             * — report it, never count it as success (gate finding 1). */
            if (stats) stats->unknown_state++;
            *out_subui = ARC_DLGRUN_SUBUI_NONE;
            return ARC_DLGRUN_EUNVERIFIED;
        } else {
            /* unknown opcode: silently vanishing is audit #2's fail-open bug
             * — count + signal so the runner bumps unverified_actions. */
            if (stats) stats->unknown_tokens++;
            *out_subui = ARC_DLGRUN_SUBUI_NONE;
            return ARC_DLGRUN_EUNVERIFIED;
        }
        p = clause_end + 1;
    }
    *out_subui = subui;
    return ARC_DLGRUN_OK;
}

int arc_dlg_dsl_exec_actions(const char *actions, size_t actions_len,
                             const arc_dlg_dsl_env *env,
                             arc_dlg_dsl_stats *stats,
                             arc_dlg_subui *out_subui)
{
    return arc_dlg_dsl_exec_actions_ex(actions, actions_len, env, stats,
                                       out_subui, NULL);
}

/* --- race resolution -------------------------------------------------------- */

static int ascii_ieq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return 0;
    }
    return 1;
}

int arc_dlg_dsl_race_code(const char *race_gender)
{
    static const struct { const char *word; int code; } k_races[] = {
        { "human",     ARC_DLG_DSL_RACE_HUMAN     },
        { "elf",       ARC_DLG_DSL_RACE_ELF       },
        { "half-elf",  ARC_DLG_DSL_RACE_HALF_ELF  },
        { "halfling",  ARC_DLG_DSL_RACE_HALFLING  },
        { "gnome",     ARC_DLG_DSL_RACE_GNOME     },
        { "dwarf",     ARC_DLG_DSL_RACE_DWARF     },
        { "half-orc",  ARC_DLG_DSL_RACE_HALF_ORC  },
        { "half-ogre", ARC_DLG_DSL_RACE_HALF_OGRE }
    };
    if (!race_gender) return ARC_DLG_DSL_RACE_UNKNOWN;

    /* Skip a leading gender word ("Male " / "Female "); the race word is the
     * tail after the last space. */
    const char *race_word = race_gender;
    const char *sp = strrchr(race_gender, ' ');
    if (sp) race_word = sp + 1;
    size_t len = strlen(race_word);
    if (len == 0) return ARC_DLG_DSL_RACE_UNKNOWN;
    for (size_t i = 0; i < sizeof k_races / sizeof k_races[0]; i++) {
        if (strlen(k_races[i].word) == len &&
            ascii_ieq(race_word, k_races[i].word, len)) {
            return k_races[i].code;
        }
    }
    return ARC_DLG_DSL_RACE_UNKNOWN;
}
