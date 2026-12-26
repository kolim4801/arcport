/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-07 dialogue conversation flow runner + SA-19 co-op story-UI gate.
 * See script/dlgrun.h, docs/spec/fmt-dlg.md (§4–§15) and
 * docs/spec/player-owned-actions.md (B-122 / D-127, D-058). */
#include "script/dlgrun.h"

#include <string.h>

const char *arc_dlg_runner_strerror(int code)
{
    switch (code) {
    case ARC_DLGRUN_OK:          return "ok";
    case ARC_DLGRUN_EINVAL:      return "invalid argument";
    case ARC_DLGRUN_ENOENT:      return "dialogue entry not found";
    case ARC_DLGRUN_ENOT_NPC:    return "target entry is not an NPC line";
    case ARC_DLGRUN_ESTATE:      return "invalid dialogue runner state";
    case ARC_DLGRUN_EDENIED:     return "denied by SA-19 story-UI ownership";
    case ARC_DLGRUN_EUNVERIFIED: return "unverified dialogue DSL expression";
    default:                     return "unknown error";
    }
}

void arc_dlg_runner_init(arc_dlg_runner *r, const arc_dlg_runner_hooks *hooks)
{
    if (!r) { return; }
    memset(r, 0, sizeof *r);
    if (hooks) { r->hooks = *hooks; }
}

void arc_dlg_runner_reset_stats(arc_dlg_runner *r)
{
    if (!r) { return; }
    memset(&r->stats, 0, sizeof r->stats);
}

/* Locate `target`'s index in `dlg` (binary search by `num`, then pointer scan
 * across equal-`num` entries). Strict ISO C11: compares pointers only for
 * equality (`==`). */
static int find_entry_index(const arc_dlg *dlg, const arc_dlg_entry *target,
                            size_t *out_idx)
{
    if (!dlg || !target) { return 0; }
    size_t count = arc_dlg_count(dlg);
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const arc_dlg_entry *e = arc_dlg_at(dlg, mid);
        if (e && e->num < target->num) { lo = mid + 1; }
        else                           { hi = mid; }
    }
    for (size_t i = lo; i < count; i++) {
        const arc_dlg_entry *e = arc_dlg_at(dlg, i);
        if (!e || e->num != target->num) { break; }
        if (e == target) {
            if (out_idx) { *out_idx = i; }
            return 1;
        }
    }
    for (size_t i = 0; i < count; i++) {
        if (arc_dlg_at(dlg, i) == target) {
            if (out_idx) { *out_idx = i; }
            return 1;
        }
    }
    return 0;
}

/* S7b provisional default (-> B-069): contiguous PC-option entries (`iq != 0`)
 * strictly after `current_npc` in ascending-`num` order up to the next NPC
 * entry (`iq == 0`), matching fmt-dlg.md §14. */
size_t arc_dlg_runner_default_group_replies(const arc_dlg *dlg,
                                            const arc_dlg_entry *current_npc,
                                            const arc_dlg_entry **out,
                                            size_t cap)
{
    if (!dlg || !current_npc || (!out && cap > 0)) { return 0; }
    size_t idx = 0;
    if (!find_entry_index(dlg, current_npc, &idx)) { return 0; }

    size_t count = arc_dlg_count(dlg);
    size_t written = 0;
    for (size_t i = idx + 1; i < count; i++) {
        const arc_dlg_entry *e = arc_dlg_at(dlg, i);
        if (!e || e->iq == 0) { break; }
        if (written >= cap) { break; }
        out[written++] = e;
    }
    return written;
}

/* S7d provisional default (-> B-069): `entry_iq > 0` requires
 * `pc_int >= entry_iq`; negative `entry_iq` ("dumb-only" candidate, §16.1)
 * requires `pc_int <= -entry_iq` (widened to int64_t so INT_MIN cannot
 * overflow). `entry_iq == 0` is an NPC line. */
int arc_dlg_runner_default_iq_gate(int pc_int, int entry_iq)
{
    if (entry_iq > 0) { return pc_int >= entry_iq; }
    if (entry_iq < 0) { return (int64_t)pc_int <= -(int64_t)entry_iq; }
    return 0;
}

/* S7e provisional default (-> B-069): empty or 0 gender accepts any PC; a
 * non-zero gate requires `entry->gender == pc_gender`. */
int arc_dlg_runner_default_gender_gate(int pc_gender,
                                       const arc_dlg_entry *entry)
{
    if (!entry) { return 0; }
    return entry->gender_str_len == 0 ||
           entry->gender == 0 ||
           entry->gender == pc_gender;
}

/* Non-empty Field-5 spans on retail NPC lines (`iq == 0`) frequently store a
 * bare integer voice-file index (e.g. `1`, `2`, `3`) rather than a condition
 * DSL expression (fmt-dlg.md §6). Treat pure unsigned ASCII integers (with
 * optional horizontal whitespace) as voice IDs, while non-numeric strings still
 * route through `arc_dlg_runner_check_cond` and fail closed. */
static int is_numeric_voice_id(const char *s, size_t n)
{
    if (!s || n == 0) { return 0; }
    size_t i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) { i++; }
    size_t digits = 0;
    while (i < n && s[i] >= '0' && s[i] <= '9') { digits++; i++; }
    while (i < n && (s[i] == ' ' || s[i] == '\t')) { i++; }
    return digits > 0 && i == n;
}

/* S7a fail-safe condition seam (-> B-069): never guess true on an unhooked or
 * unrecognised non-empty condition string. */
int arc_dlg_runner_check_cond(arc_dlg_runner *r, const arc_dlg_entry *entry,
                              int *out_ok)
{
    if (!r || !entry || !out_ok) { return ARC_DLGRUN_EINVAL; }
    *out_ok = 0;
    if (entry->conditions_len == 0) {
        *out_ok = 1;
        return ARC_DLGRUN_OK;
    }
    if (!r->hooks.eval_cond) {
        r->stats.unverified_conds++;
        return ARC_DLGRUN_EUNVERIFIED;
    }
    int cond_ok = 0;
    int rc = r->hooks.eval_cond(r->hooks.user, entry->conditions,
                                entry->conditions_len, &cond_ok);
    if (rc != 0) {
        r->stats.unverified_conds++;
        *out_ok = 0;
        return ARC_DLGRUN_EUNVERIFIED;
    }
    *out_ok = (cond_ok != 0);
    return ARC_DLGRUN_OK;
}

static int valid_subui(arc_dlg_subui sub)
{
    return sub >= ARC_DLGRUN_SUBUI_NONE && sub <= ARC_DLGRUN_SUBUI_WRITTEN;
}

static int run_actions_with_jump(arc_dlg_runner *r, const arc_dlg_entry *entry,
                                 arc_dlg_subui *out_subui,
                                 int32_t *out_jump_line)
{
    if (out_subui) { *out_subui = ARC_DLGRUN_SUBUI_NONE; }
    if (out_jump_line) { *out_jump_line = 0; }
    if (!r || !entry) { return ARC_DLGRUN_EINVAL; }
    if (entry->actions_len == 0) { return ARC_DLGRUN_OK; }
    if (!r->hooks.exec_actions_jump && !r->hooks.exec_actions) {
        r->stats.unverified_actions++;
        return ARC_DLGRUN_EUNVERIFIED;
    }
    arc_dlg_subui sub = ARC_DLGRUN_SUBUI_NONE;
    int32_t jump_line = 0;
    int rc = r->hooks.exec_actions_jump
        ? r->hooks.exec_actions_jump(r->hooks.user, entry->actions,
                                     entry->actions_len, &sub, &jump_line)
        : r->hooks.exec_actions(r->hooks.user, entry->actions,
                                entry->actions_len, &sub);
    if (rc != 0 || !valid_subui(sub)) {
        r->stats.unverified_actions++;
        return ARC_DLGRUN_EUNVERIFIED;
    }
    if (out_subui) { *out_subui = sub; }
    if (out_jump_line) { *out_jump_line = jump_line; }
    return ARC_DLGRUN_OK;
}

/* S7a / §8 fail-safe action seam (-> B-069): never fabricate effects on an
 * unhooked or unrecognised non-empty actions string. */
int arc_dlg_runner_run_actions(arc_dlg_runner *r, const arc_dlg_entry *entry,
                               arc_dlg_subui *out_subui)
{
    return run_actions_with_jump(r, entry, out_subui, NULL);
}

/* SA-19 (§11, D-058, T-DLG-8) player-ownership check: P1 owns story dialogue
 * and dialogue-reached sub-UIs; P2 is always denied with ARC_DLGRUN_EDENIED
 * and zero queueing. Calls `hooks.gate_ask` first when installed so an
 * attached `arc_coop_owned` updates its session counters. */
static int check_player_gate(arc_dlg_runner *r, int player,
                             arc_dlg_subui subui, arc_dlg_verb verb)
{
    if (player != ARC_DLGRUN_P1 && player != ARC_DLGRUN_P2) {
        return ARC_DLGRUN_EINVAL;
    }
    if (verb < ARC_DLGRUN_VERB_NAV || verb > ARC_DLGRUN_VERB_SHORTCUT) {
        return ARC_DLGRUN_EINVAL;
    }
    int verdict = ARC_DLGRUN_GATE_ALLOW;
    if (r->hooks.gate_ask) {
        verdict = r->hooks.gate_ask(r->hooks.user, player, subui, verb);
    }
    if (player == ARC_DLGRUN_P2 || verdict != ARC_DLGRUN_GATE_ALLOW) {
        if (player == ARC_DLGRUN_P2) { r->stats.p2_denied++; }
        return ARC_DLGRUN_EDENIED;
    }
    return ARC_DLGRUN_OK;
}

static void close_active_clean(arc_dlg_runner *r, arc_dlg_end_reason reason)
{
    r->active        = 0;
    r->offered_count = 0;
    r->selected      = 0;
    r->end_reason    = reason;
    r->stats.ended++;
    if (r->hooks.gate_close) { r->hooks.gate_close(r->hooks.user); }
}

static void enter_subui(arc_dlg_runner *r, arc_dlg_subui sub, int resume_num)
{
    r->active          = 0;
    r->offered_count   = 0;
    r->selected        = 0;
    r->subui           = sub;
    r->resume_num      = resume_num;
    r->resume_same_npc = 0;
    r->end_reason      = ARC_DLGRUN_END_SUBUI;
    r->stats.ended++;
    if (sub == ARC_DLGRUN_SUBUI_BARTER) {
        r->stats.barter_transfers++;
    }
    if (r->hooks.gate_open) {
        r->hooks.gate_open(r->hooks.user, sub);
    }
}

/* Enter verified NPC entry `npc` (`npc->iq == 0`, `npc->conditions` already
 * checked): optionally run NPC actions (`run_actions != 0`), gather + filter
 * candidate PC replies, and auto-exit with END_NO_REPLIES if none survive. */
static int enter_npc_ex(arc_dlg_runner *r, const arc_dlg_entry *npc,
                        int run_actions)
{
    r->npc           = npc;
    r->offered_count = 0;
    r->selected      = 0;
    if (run_actions) {
        r->stats.steps++;

        arc_dlg_subui sub = ARC_DLGRUN_SUBUI_NONE;
        (void)arc_dlg_runner_run_actions(r, npc, &sub);
        if (!r->active && r->subui == ARC_DLGRUN_SUBUI_NONE) {
            return ARC_DLGRUN_OK;
        }
        if (sub != ARC_DLGRUN_SUBUI_NONE) {
            enter_subui(r, sub, 0);
            return ARC_DLGRUN_OK;
        }
    }

    const arc_dlg_entry *cands[ARC_DLGRUN_MAX_CANDIDATES];
    size_t ncand = r->hooks.group_replies
        ? r->hooks.group_replies(r->hooks.user, r->dlg, npc, cands,
                                 ARC_DLGRUN_MAX_CANDIDATES)
        : arc_dlg_runner_default_group_replies(r->dlg, npc, cands,
                                               ARC_DLGRUN_MAX_CANDIDATES);
    if (ncand > ARC_DLGRUN_MAX_CANDIDATES) {
        ncand = ARC_DLGRUN_MAX_CANDIDATES;
    }

    for (size_t i = 0; i < ncand; i++) {
        const arc_dlg_entry *cand = cands[i];
        if (!cand || cand->iq == 0) { continue; }

        int iq_ok = r->hooks.iq_gate
            ? r->hooks.iq_gate(r->hooks.user, r->pc.pc_int, cand->iq)
            : arc_dlg_runner_default_iq_gate(r->pc.pc_int, cand->iq);
        if (!iq_ok) { continue; }

        int gen_ok = r->hooks.gender_gate
            ? r->hooks.gender_gate(r->hooks.user, r->pc.pc_gender, cand)
            : arc_dlg_runner_default_gender_gate(r->pc.pc_gender, cand);
        if (!gen_ok) { continue; }

        int cond_ok = 0;
        (void)arc_dlg_runner_check_cond(r, cand, &cond_ok);
        if (!cond_ok) { continue; }

        if (r->offered_count < ARC_DLGRUN_MAX_OFFERED) {
            size_t idx = 0;
            (void)find_entry_index(r->dlg, cand, &idx);
            r->offered[r->offered_count]     = cand;
            r->offered_idx[r->offered_count] = idx;
            r->offered_count++;
        }
    }

    if (r->offered_count == 0) {
        close_active_clean(r, ARC_DLGRUN_END_NO_REPLIES);
        return ARC_DLGRUN_OK;
    }

    r->active     = 1;
    r->end_reason = ARC_DLGRUN_END_NONE;
    return ARC_DLGRUN_OK;
}

static int enter_npc(arc_dlg_runner *r, const arc_dlg_entry *npc)
{
    return enter_npc_ex(r, npc, 1);
}

int arc_dlg_runner_open(arc_dlg_runner *r, int player, const arc_dlg *dlg,
                        int start_num, int32_t triggerer, int32_t attachee,
                        const arc_dlg_pc *pc)
{
    if (!r || !dlg) { return ARC_DLGRUN_EINVAL; }

    int grc = check_player_gate(r, player, ARC_DLGRUN_SUBUI_NONE,
                                ARC_DLGRUN_VERB_CONFIRM);
    if (grc != ARC_DLGRUN_OK) { return grc; }

    const arc_dlg_entry *start_npc = arc_dlg_find(dlg, start_num);
    if (!start_npc) { return ARC_DLGRUN_ENOENT; }
    if (start_npc->iq != 0) { return ARC_DLGRUN_ENOT_NPC; }

    if (start_npc->conditions_len > 0 &&
        !is_numeric_voice_id(start_npc->conditions, start_npc->conditions_len)) {
        int npc_ok = 0;
        int crc = arc_dlg_runner_check_cond(r, start_npc, &npc_ok);
        if (crc != ARC_DLGRUN_OK || !npc_ok) {
            return ARC_DLGRUN_EUNVERIFIED;
        }
    }

    arc_dlg_pc zero_pc = { 0, 0, 0 };
    r->dlg           = dlg;
    r->dlg_num       = 0;
    r->triggerer     = triggerer;
    r->attachee      = attachee;
    r->pc            = pc ? *pc : zero_pc;
    r->npc           = NULL;
    r->offered_count = 0;
    r->selected      = 0;
    r->active          = 1;
    r->end_reason      = ARC_DLGRUN_END_NONE;
    r->subui           = ARC_DLGRUN_SUBUI_NONE;
    r->resume_num      = 0;
    r->resume_same_npc = 0;
    r->stats.starts++;

    if (r->hooks.gate_open) {
        r->hooks.gate_open(r->hooks.user, ARC_DLGRUN_SUBUI_NONE);
    }
    return enter_npc(r, start_npc);
}

int arc_dlg_runner_nav(arc_dlg_runner *r, int player, int delta)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }

    int grc = check_player_gate(r, player, ARC_DLGRUN_SUBUI_NONE,
                                ARC_DLGRUN_VERB_NAV);
    if (grc != ARC_DLGRUN_OK) { return grc; }
    if (!r->active || r->offered_count == 0) { return ARC_DLGRUN_ESTATE; }

    int64_t next = (int64_t)r->selected + (int64_t)delta;
    if (next < 0) { next = 0; }
    if (next >= (int64_t)r->offered_count) {
        next = (int64_t)r->offered_count - 1;
    }
    r->selected = (int)next;
    return ARC_DLGRUN_OK;
}

static int choose_with_verb(arc_dlg_runner *r, int player, int option_idx,
                            arc_dlg_verb verb)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }

    int grc = check_player_gate(r, player, ARC_DLGRUN_SUBUI_NONE, verb);
    if (grc != ARC_DLGRUN_OK) { return grc; }
    if (!r->active) { return ARC_DLGRUN_ESTATE; }
    if (option_idx < 0 || (size_t)option_idx >= r->offered_count) {
        return ARC_DLGRUN_ESTATE;
    }

    const arc_dlg_entry *opt = r->offered[option_idx];
    r->selected = option_idx;
    r->stats.picks++;

    arc_dlg_subui sub = ARC_DLGRUN_SUBUI_NONE;
    int32_t jump_line = 0;
    (void)run_actions_with_jump(r, opt, &sub, &jump_line);
    if (!r->active && r->subui == ARC_DLGRUN_SUBUI_NONE) {
        return ARC_DLGRUN_OK;
    }
    if (sub == ARC_DLGRUN_SUBUI_NONE && opt->str && opt->str_len >= 2) {
        size_t si = 0;
        while (si < opt->str_len &&
               (opt->str[si] == ' ' || opt->str[si] == '\t' || opt->str[si] == '{')) {
            si++;
        }
        if (si + 1 < opt->str_len &&
            (opt->str[si] == 'B' || opt->str[si] == 'b') &&
            opt->str[si + 1] == ':') {
            sub = ARC_DLGRUN_SUBUI_BARTER;
        }
    }
    int next_num = opt->response_val;
    if (next_num == 0 && jump_line > 0) {
        next_num = (int)jump_line;
    }
    if (sub != ARC_DLGRUN_SUBUI_NONE) {
        enter_subui(r, sub, next_num);
        return ARC_DLGRUN_OK;
    }

    if (next_num == 0) {
        r->npc = NULL;
        close_active_clean(r, ARC_DLGRUN_END_RESPONSE_ZERO);
        return ARC_DLGRUN_OK;
    }

    const arc_dlg_entry *next_npc = arc_dlg_find(r->dlg, next_num);
    if (!next_npc) {
        r->stats.dangling_jumps++;
        close_active_clean(r, ARC_DLGRUN_END_CLOSED);
        return ARC_DLGRUN_ENOENT;
    }
    if (next_npc->iq != 0) {
        close_active_clean(r, ARC_DLGRUN_END_CLOSED);
        return ARC_DLGRUN_ENOT_NPC;
    }
    if (next_npc->conditions_len > 0 &&
        !is_numeric_voice_id(next_npc->conditions, next_npc->conditions_len)) {
        int npc_ok = 0;
        int crc = arc_dlg_runner_check_cond(r, next_npc, &npc_ok);
        if (crc != ARC_DLGRUN_OK || !npc_ok) {
            close_active_clean(r, ARC_DLGRUN_END_CLOSED);
            return ARC_DLGRUN_EUNVERIFIED;
        }
    }
    return enter_npc(r, next_npc);
}

int arc_dlg_runner_choose(arc_dlg_runner *r, int player, int option_idx)
{
    return choose_with_verb(r, player, option_idx, ARC_DLGRUN_VERB_CONFIRM);
}

int arc_dlg_runner_confirm(arc_dlg_runner *r, int player)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }
    return choose_with_verb(r, player, r->selected, ARC_DLGRUN_VERB_CONFIRM);
}

int arc_dlg_runner_shortcut(arc_dlg_runner *r, int player, int option_idx)
{
    return choose_with_verb(r, player, option_idx, ARC_DLGRUN_VERB_SHORTCUT);
}

int arc_dlg_runner_cancel(arc_dlg_runner *r, int player)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }

    arc_dlg_subui surface = (r->subui != ARC_DLGRUN_SUBUI_NONE)
        ? r->subui : ARC_DLGRUN_SUBUI_NONE;
    int grc = check_player_gate(r, player, surface, ARC_DLGRUN_VERB_CANCEL);
    if (grc != ARC_DLGRUN_OK) { return grc; }

    if (r->active) {
        close_active_clean(r, ARC_DLGRUN_END_CLOSED);
        return ARC_DLGRUN_OK;
    }
    if (r->subui != ARC_DLGRUN_SUBUI_NONE) {
        r->subui           = ARC_DLGRUN_SUBUI_NONE;
        r->resume_num      = 0;
        r->resume_same_npc = 0;
        r->end_reason      = ARC_DLGRUN_END_CLOSED;
        if (r->hooks.gate_close) { r->hooks.gate_close(r->hooks.user); }
        return ARC_DLGRUN_OK;
    }
    return ARC_DLGRUN_ESTATE;
}

int arc_dlg_runner_open_barter(arc_dlg_runner *r, int player)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }

    int grc = check_player_gate(r, player, ARC_DLGRUN_SUBUI_NONE,
                                ARC_DLGRUN_VERB_SHORTCUT);
    if (grc != ARC_DLGRUN_OK) { return grc; }
    if (!r->active) { return ARC_DLGRUN_ESTATE; }

    enter_subui(r, ARC_DLGRUN_SUBUI_BARTER, r->npc ? r->npc->num : 0);
    r->resume_same_npc = (r->npc != NULL) ? 1 : 0;
    return ARC_DLGRUN_OK;
}

int arc_dlg_runner_subui_act(arc_dlg_runner *r, int player, arc_dlg_verb verb)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }
    arc_dlg_subui surface = (r->subui != ARC_DLGRUN_SUBUI_NONE)
        ? r->subui : ARC_DLGRUN_SUBUI_NONE;
    int grc = check_player_gate(r, player, surface, verb);
    if (grc != ARC_DLGRUN_OK) { return grc; }
    if (r->subui == ARC_DLGRUN_SUBUI_NONE) { return ARC_DLGRUN_ESTATE; }
    return ARC_DLGRUN_OK;
}

int arc_dlg_runner_close_subui(arc_dlg_runner *r, int player)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }
    arc_dlg_subui surface = (r->subui != ARC_DLGRUN_SUBUI_NONE)
        ? r->subui : ARC_DLGRUN_SUBUI_NONE;
    int grc = check_player_gate(r, player, surface, ARC_DLGRUN_VERB_CANCEL);
    if (grc != ARC_DLGRUN_OK) { return grc; }
    if (r->subui == ARC_DLGRUN_SUBUI_NONE) { return ARC_DLGRUN_ESTATE; }

    int resume         = r->resume_num;
    int same_npc       = r->resume_same_npc;
    r->subui           = ARC_DLGRUN_SUBUI_NONE;
    r->resume_num      = 0;
    r->resume_same_npc = 0;

    if (resume == 0) {
        r->end_reason = ARC_DLGRUN_END_CLOSED;
        if (r->hooks.gate_close) { r->hooks.gate_close(r->hooks.user); }
        return ARC_DLGRUN_OK;
    }

    const arc_dlg_entry *next_npc = arc_dlg_find(r->dlg, resume);
    if (!next_npc) {
        r->stats.dangling_jumps++;
        r->end_reason = ARC_DLGRUN_END_CLOSED;
        if (r->hooks.gate_close) { r->hooks.gate_close(r->hooks.user); }
        return ARC_DLGRUN_ENOENT;
    }
    if (next_npc->iq != 0) {
        r->end_reason = ARC_DLGRUN_END_CLOSED;
        if (r->hooks.gate_close) { r->hooks.gate_close(r->hooks.user); }
        return ARC_DLGRUN_ENOT_NPC;
    }
    if (!same_npc && next_npc->conditions_len > 0 &&
        !is_numeric_voice_id(next_npc->conditions, next_npc->conditions_len)) {
        int npc_ok = 0;
        int crc = arc_dlg_runner_check_cond(r, next_npc, &npc_ok);
        if (crc != ARC_DLGRUN_OK || !npc_ok) {
            r->end_reason = ARC_DLGRUN_END_CLOSED;
            if (r->hooks.gate_close) { r->hooks.gate_close(r->hooks.user); }
            return ARC_DLGRUN_EUNVERIFIED;
        }
    }
    r->active     = 1;
    r->end_reason = ARC_DLGRUN_END_NONE;
    if (r->hooks.gate_open) {
        r->hooks.gate_open(r->hooks.user, ARC_DLGRUN_SUBUI_NONE);
    }
    return enter_npc_ex(r, next_npc, !same_npc);
}

int arc_dlg_runner_transfer_merchant(arc_dlg_runner *r)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }
    r->stats.barter_transfers++;
    if (r->hooks.gate_open) {
        r->hooks.gate_open(r->hooks.user, ARC_DLGRUN_SUBUI_BARTER);
    }
    return ARC_DLGRUN_OK;
}

int arc_dlg_runner_break(arc_dlg_runner *r, int player)
{
    if (!r) { return ARC_DLGRUN_EINVAL; }
    if (player != ARC_DLGRUN_P1 && player != ARC_DLGRUN_P2) {
        return ARC_DLGRUN_EINVAL;
    }
    int was_open = r->active || (r->subui != ARC_DLGRUN_SUBUI_NONE);
    if (r->hooks.gate_break) {
        r->hooks.gate_break(r->hooks.user);
    }
    if (was_open) {
        int was_active   = r->active;
        r->active          = 0;
        r->subui           = ARC_DLGRUN_SUBUI_NONE;
        r->resume_num      = 0;
        r->resume_same_npc = 0;
        r->offered_count   = 0;
        r->selected      = 0;
        r->end_reason    = ARC_DLGRUN_END_BREAK;
        r->stats.breaks++;
        if (was_active) { r->stats.ended++; }
    }
    return ARC_DLGRUN_OK;
}

const char *arc_dlg_runner_npc_text(const arc_dlg_runner *r, size_t *len_out)
{
    if (len_out) { *len_out = 0; }
    if (!r || !r->npc) { return NULL; }

    size_t len = 0;
    const char *txt = NULL;
    if (r->hooks.select_npc_text) {
        txt = r->hooks.select_npc_text(r->hooks.user, r->npc, &r->pc, &len);
    } else {
        int is_female = (r->pc.pc_is_female != 0) ||
                        (r->pc.pc_gender == ARC_DLGRUN_GENDER_FEMALE);
        if (is_female && r->npc->gender_str_len > 0) {
            txt = r->npc->gender_str;
            len = r->npc->gender_str_len;
        } else {
            txt = r->npc->str;
            len = r->npc->str_len;
        }
    }
    if (len_out) { *len_out = len; }
    return txt;
}

const arc_dlg_entry *arc_dlg_runner_option_at(const arc_dlg_runner *r,
                                              size_t idx)
{
    if (!r || idx >= r->offered_count) { return NULL; }
    return r->offered[idx];
}

const char *arc_dlg_runner_option_text(const arc_dlg_runner *r, size_t idx,
                                       size_t *len_out)
{
    if (len_out) { *len_out = 0; }
    const arc_dlg_entry *e = arc_dlg_runner_option_at(r, idx);
    if (!e) { return NULL; }
    if (len_out) { *len_out = e->str_len; }
    return e->str;
}

void arc_dlg_vm_bridge_init(arc_dlg_vm_bridge *b, arc_dlg_runner *r,
                            arc_dlg_runner_source src, const arc_dlg_pc *pc)
{
    if (!b) { return; }
    memset(b, 0, sizeof *b);
    b->runner = r;
    b->src    = src;
    if (pc) { b->pc = *pc; }
    b->player = ARC_DLGRUN_P1;
}

void arc_dlg_vm_bridge_close(arc_dlg_vm_bridge *b)
{
    if (!b) { return; }
    if (b->runner && (b->runner->active ||
                      b->runner->subui != ARC_DLGRUN_SUBUI_NONE)) {
        (void)arc_dlg_runner_cancel(b->runner, ARC_DLGRUN_P1);
    }
    if (b->pinned && b->src.release) {
        b->src.release(b->src.store, b->pinned);
    }
    b->pinned = NULL;
}

void arc_dlg_runner_vm_dialog_start(void *user, int32_t dlg, int32_t line,
                                    int32_t triggerer, int32_t attachee)
{
    arc_dlg_vm_bridge *b = user;
    if (!b || !b->runner) { return; }
    b->requests++;

    if (!b->src.acquire) {
        b->unresolved++;
        b->last_rc = ARC_DLGRUN_ENOENT;
        return;
    }

    const arc_dlg *parsed = NULL;
    void *new_pin = NULL;
    if (b->src.acquire(b->src.store, dlg, &parsed, &new_pin) != 0 || !parsed) {
        b->unresolved++;
        b->last_rc = ARC_DLGRUN_ENOENT;
        return;
    }

    int player = b->player ? b->player : ARC_DLGRUN_P1;
    int rc = arc_dlg_runner_open(b->runner, player, parsed, (int)line,
                                 triggerer, attachee, &b->pc);
    if (rc != ARC_DLGRUN_OK) {
        if (new_pin && b->src.release) {
            b->src.release(b->src.store, new_pin);
        }
        b->open_errors++;
        b->last_rc = rc;
        return;
    }

    if (b->pinned && b->src.release) {
        b->src.release(b->src.store, b->pinned);
    }
    b->pinned          = new_pin;
    b->runner->dlg_num = dlg;
    b->opened++;
    b->last_rc         = ARC_DLGRUN_OK;
}
