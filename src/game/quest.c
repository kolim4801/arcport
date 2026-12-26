/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-14 quest, rumor, newspaper, and logbook projection core
 * (docs/spec/quests.md), B-121 / D-126 (Role: impl).
 *
 * 100% libc-only, integer-only (no FPU, D-025/D-026), zero-heap, zero-abort.
 */
#include "game/quest.h"

#include <limits.h>
#include <string.h>

/* ---- little-endian & wrapping helpers (UBSan-clean, C11-strict) --------- */

static int32_t u32_to_i32_exact(uint32_t u)
{
    if (u <= (uint32_t)INT32_MAX) {
        return (int32_t)u;
    }
    return INT32_MIN + (int32_t)(u - (uint32_t)INT32_MAX - UINT32_C(1));
}

static int32_t read_i32_le(const uint8_t b[4])
{
    uint32_t u = (uint32_t)b[0]
               | ((uint32_t)b[1] << 8)
               | ((uint32_t)b[2] << 16)
               | ((uint32_t)b[3] << 24);
    return u32_to_i32_exact(u);
}

static void write_i32_le(uint8_t b[4], int32_t v)
{
    uint32_t u = (uint32_t)v;
    b[0] = (uint8_t)(u & 0xFFu);
    b[1] = (uint8_t)((u >> 8) & 0xFFu);
    b[2] = (uint8_t)((u >> 16) & 0xFFu);
    b[3] = (uint8_t)((u >> 24) & 0xFFu);
}

/* ---- error strings ------------------------------------------------------ */

const char *arc_quest_strerror(int code)
{
    switch (code) {
    case ARC_QUEST_OK:          return "ok";
    case ARC_QUEST_EINVAL:      return "invalid argument";
    case ARC_QUEST_ERANGE:      return "value or buffer out of range";
    case ARC_QUEST_EFULL:       return "quest or newspaper table full";
    case ARC_QUEST_EDENIED:     return "denied by co-op story ownership";
    case ARC_QUEST_EUNVERIFIED: return "unverified or unhandled opcode";
    case ARC_QUEST_ENOENT:      return "entry not found";
    default:                    return "unknown error";
    }
}

/* ---- configuration & lifecycle ------------------------------------------ */

static int slot_valid(int s)
{
    return s >= 0 && s < 8;
}

static int cfg_valid(const arc_quest_cfg *c)
{
    if (!c) {
        return 0;
    }
    if (c->state_min > c->state_max) {
        return 0;
    }
    if (c->range_policy != ARC_QUEST_RANGE_REJECT &&
        c->range_policy != ARC_QUEST_RANGE_CLAMP) {
        return 0;
    }
    if (c->unbotch_policy != ARC_QUEST_UNBOTCH_SHARED &&
        c->unbotch_policy != ARC_QUEST_UNBOTCH_PC_ONLY) {
        return 0;
    }
    if (c->newspaper_limit < 1u ||
        c->newspaper_limit > (uint32_t)ARC_QUEST_MAX_NEWSPAPER) {
        return 0;
    }
    if (c->newspaper_policy != ARC_QUEST_NEWS_RING &&
        c->newspaper_policy != ARC_QUEST_NEWS_REJECT) {
        return 0;
    }
    if (c->data2_quest_min_id > c->data2_quest_max_id) {
        return 0;
    }
    if (!slot_valid(c->vm_slots.sct_pc_id_slot) ||
        !slot_valid(c->vm_slots.sct_pc_state_slot) ||
        !slot_valid(c->vm_slots.sct_global_id_slot) ||
        !slot_valid(c->vm_slots.sct_global_state_slot) ||
        !slot_valid(c->vm_slots.sct_rumor_known_slot) ||
        !slot_valid(c->vm_slots.sct_rumor_quelled_slot) ||
        !slot_valid(c->vm_slots.sat_pc_id_slot) ||
        !slot_valid(c->vm_slots.sat_pc_state_slot) ||
        !slot_valid(c->vm_slots.sat_global_id_slot) ||
        !slot_valid(c->vm_slots.sat_global_state_slot) ||
        !slot_valid(c->vm_slots.sat_story_state_slot) ||
        !slot_valid(c->vm_slots.sat_rumor_set_slot) ||
        !slot_valid(c->vm_slots.sat_rumor_quell_slot) ||
        !slot_valid(c->vm_slots.sat_xp_arg0_slot) ||
        !slot_valid(c->vm_slots.sat_xp_arg1_slot) ||
        !slot_valid(c->vm_slots.sat_news_queue_slot) ||
        !slot_valid(c->vm_slots.sat_news_headline_slot) ||
        !slot_valid(c->vm_slots.sat_unbotch_id_slot)) {
        return 0;
    }
    return 1;
}

void arc_quest_cfg_default(arc_quest_cfg *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof *cfg);
    cfg->state_min               = ARC_QUEST_DEFAULT_STATE_MIN;
    cfg->state_max               = ARC_QUEST_DEFAULT_STATE_MAX;
    cfg->unset_default           = ARC_QUEST_DEFAULT_UNSET_STATE;
    cfg->botch_state             = ARC_QUEST_DEFAULT_BOTCH_STATE;
    cfg->range_policy            = ARC_QUEST_RANGE_REJECT;
    cfg->unbotch_policy          = ARC_QUEST_UNBOTCH_SHARED;
    cfg->sticky_botch            = 1;
    cfg->quelled_counts_as_known = 0;
    cfg->logbook_min_state       = 0;
    cfg->logbook_include_botched = 0;
    cfg->newspaper_limit         = (uint32_t)ARC_QUEST_MAX_NEWSPAPER;
    cfg->newspaper_policy        = ARC_QUEST_NEWS_RING;
    cfg->data2_quest_min_id      = ARC_QUEST_DATA2_ID_BASE;
    cfg->data2_quest_max_id      = ARC_QUEST_DATA2_DEFAULT_MAX_ID;
    cfg->data2_id_offset         = 0;

    /* SA-06 §14.2 candidate operand slots (UNVERIFIED -> B-062 S1d / B-074). */
    cfg->vm_slots.sct_pc_id_slot         = 1;
    cfg->vm_slots.sct_pc_state_slot      = 2;
    cfg->vm_slots.sct_global_id_slot     = 0;
    cfg->vm_slots.sct_global_state_slot  = 1;
    cfg->vm_slots.sct_rumor_known_slot   = 1;
    cfg->vm_slots.sct_rumor_quelled_slot = 0;
    cfg->vm_slots.sat_pc_id_slot         = 1;
    cfg->vm_slots.sat_pc_state_slot      = 2;
    cfg->vm_slots.sat_global_id_slot     = 0;
    cfg->vm_slots.sat_global_state_slot  = 1;
    cfg->vm_slots.sat_story_state_slot   = 0;
    cfg->vm_slots.sat_rumor_set_slot     = 0;
    cfg->vm_slots.sat_rumor_quell_slot   = 0;
    cfg->vm_slots.sat_xp_arg0_slot       = 0;
    cfg->vm_slots.sat_xp_arg1_slot       = 1;
    cfg->vm_slots.sat_news_queue_slot    = 0;
    cfg->vm_slots.sat_news_headline_slot = 0;
    cfg->vm_slots.sat_unbotch_id_slot    = 1;
}

int arc_quest_init(arc_quest_store *st, const arc_quest_cfg *cfg)
{
    arc_quest_cfg eff;
    if (!st) {
        return ARC_QUEST_EINVAL;
    }
    if (cfg) {
        if (!cfg_valid(cfg)) {
            return ARC_QUEST_EINVAL;
        }
        eff = *cfg;
    } else {
        arc_quest_cfg_default(&eff);
    }
    memset(st, 0, sizeof *st);
    st->cfg = eff;
    return ARC_QUEST_OK;
}

int arc_quest_set_active_pc(arc_quest_store *st, unsigned pc_slot)
{
    if (!st || pc_slot >= (unsigned)ARC_QUEST_MAX_PCS) {
        return ARC_QUEST_EINVAL;
    }
    st->active_pc = pc_slot;
    return ARC_QUEST_OK;
}

unsigned arc_quest_active_pc(const arc_quest_store *st)
{
    return st ? st->active_pc : 0u;
}

void arc_quest_reset_stats(arc_quest_store *st)
{
    if (!st) {
        return;
    }
    st->actions_applied   = 0u;
    st->p2_denied         = 0u;
    st->range_errors      = 0u;
    st->unverified_ops    = 0u;
    st->quest_xp_awards   = 0u;
    st->newspaper_queued  = 0u;
    st->newspaper_evicted = 0u;
    st->headlines_floated = 0u;
}

/* ---- internal table helpers --------------------------------------------- */

static const arc_quest_entry *find_quest_const(const arc_quest_entry *tab,
                                               uint32_t count,
                                               int32_t id)
{
    uint32_t i;
    if (count > (uint32_t)ARC_QUEST_MAX_ENTRIES) {
        count = (uint32_t)ARC_QUEST_MAX_ENTRIES;
    }
    for (i = 0u; i < count; i++) {
        if (tab[i].id == id) {
            return &tab[i];
        }
    }
    return NULL;
}

static arc_quest_entry *find_quest_mut(arc_quest_entry *tab,
                                       uint32_t count,
                                       int32_t id)
{
    uint32_t i;
    if (count > (uint32_t)ARC_QUEST_MAX_ENTRIES) {
        count = (uint32_t)ARC_QUEST_MAX_ENTRIES;
    }
    for (i = 0u; i < count; i++) {
        if (tab[i].id == id) {
            return &tab[i];
        }
    }
    return NULL;
}

static int write_quest_table(arc_quest_store *st,
                             arc_quest_entry *tab,
                             uint32_t *count,
                             int32_t id,
                             int32_t raw_state)
{
    int32_t state = raw_state;
    arc_quest_entry *e;

    if (*count > (uint32_t)ARC_QUEST_MAX_ENTRIES) {
        return ARC_QUEST_EINVAL;
    }
    if (state < st->cfg.state_min || state > st->cfg.state_max) {
        if (st->cfg.range_policy == ARC_QUEST_RANGE_REJECT) {
            st->range_errors++;
            return ARC_QUEST_ERANGE;
        }
        if (state < st->cfg.state_min) {
            state = st->cfg.state_min;
        } else {
            state = st->cfg.state_max;
        }
    }

    e = find_quest_mut(tab, *count, id);
    if (e) {
        e->state = state;
        e->dirty = 1u;
        if (state == st->cfg.botch_state) {
            e->botched = 1u;
        } else if (!st->cfg.sticky_botch) {
            e->botched = 0u;
        }
        return ARC_QUEST_OK;
    }

    if (*count >= (uint32_t)ARC_QUEST_MAX_ENTRIES) {
        return ARC_QUEST_EFULL;
    }
    tab[*count].id      = id;
    tab[*count].state   = state;
    tab[*count].botched = (state == st->cfg.botch_state) ? 1u : 0u;
    tab[*count].dirty   = 1u;
    (*count)++;
    return ARC_QUEST_OK;
}

static int unbotch_quest(arc_quest_store *st, int32_t id)
{
    arc_quest_entry *pe;
    if (st->active_pc >= (unsigned)ARC_QUEST_MAX_PCS) {
        return ARC_QUEST_EINVAL;
    }
    if (st->pc_count[st->active_pc] > (uint32_t)ARC_QUEST_MAX_ENTRIES) {
        return ARC_QUEST_EINVAL;
    }
    if (st->cfg.unbotch_policy == ARC_QUEST_UNBOTCH_SHARED &&
        st->global_count > (uint32_t)ARC_QUEST_MAX_ENTRIES) {
        return ARC_QUEST_EINVAL;
    }
    pe = find_quest_mut(st->pc_quests[st->active_pc],
                        st->pc_count[st->active_pc],
                        id);
    if (pe) {
        pe->botched = 0u;
    }
    if (st->cfg.unbotch_policy == ARC_QUEST_UNBOTCH_SHARED) {
        arc_quest_entry *ge = find_quest_mut(st->global_quests,
                                             st->global_count,
                                             id);
        if (ge) {
            ge->botched = 0u;
        }
    }
    return ARC_QUEST_OK;
}

static int write_rumor(arc_quest_store *st,
                       int32_t rumor_id,
                       arc_rumor_state rstate)
{
    uint32_t i;
    if (st->rumor_count > (uint32_t)ARC_QUEST_MAX_RUMORS) {
        return ARC_QUEST_EINVAL;
    }
    for (i = 0u; i < st->rumor_count; i++) {
        if (st->rumors[i].id == rumor_id) {
            st->rumors[i].state = (uint8_t)rstate;
            return ARC_QUEST_OK;
        }
    }
    if (st->rumor_count >= (uint32_t)ARC_QUEST_MAX_RUMORS) {
        return ARC_QUEST_EFULL;
    }
    st->rumors[st->rumor_count].id    = rumor_id;
    st->rumors[st->rumor_count].state = (uint8_t)rstate;
    st->rumor_count++;
    return ARC_QUEST_OK;
}

static int enqueue_newspaper(arc_quest_store *st, int32_t story_id)
{
    uint32_t lim = st->cfg.newspaper_limit;
    if (lim == 0u || lim > (uint32_t)ARC_QUEST_MAX_NEWSPAPER) {
        return ARC_QUEST_EINVAL;
    }
    if (st->newspaper_count < lim) {
        uint32_t tail = (st->newspaper_head + st->newspaper_count) % lim;
        st->newspaper_ring[tail] = story_id;
        st->newspaper_count++;
        st->newspaper_queued++;
        return ARC_QUEST_OK;
    }
    if (st->cfg.newspaper_policy == ARC_QUEST_NEWS_REJECT) {
        return ARC_QUEST_EFULL;
    }
    st->newspaper_ring[st->newspaper_head] = story_id;
    st->newspaper_head = (st->newspaper_head + 1u) % lim;
    st->newspaper_queued++;
    st->newspaper_evicted++;
    return ARC_QUEST_OK;
}

/* ---- opcode-only mutation & condition evaluation ------------------------ */

int arc_quest_exec_action(arc_quest_store *st,
                          int32_t opcode,
                          int32_t arg0,
                          int32_t arg1,
                          arc_quest_origin origin)
{
    int rc;

    if (!st) {
        return ARC_QUEST_EINVAL;
    }
    if (origin == ARC_QUEST_ORIGIN_P2) {
        st->p2_denied++;
        return ARC_QUEST_EDENIED;
    }
    if (origin != ARC_QUEST_ORIGIN_SIM && origin != ARC_QUEST_ORIGIN_P1) {
        return ARC_QUEST_EINVAL;
    }

    switch (opcode) {
    case ARC_QUEST_SAT_SET_PC_QUEST_STATE:
        if (st->active_pc >= (unsigned)ARC_QUEST_MAX_PCS) {
            return ARC_QUEST_EINVAL;
        }
        rc = write_quest_table(st,
                               st->pc_quests[st->active_pc],
                               &st->pc_count[st->active_pc],
                               arg0,
                               arg1);
        break;
    case ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE:
        rc = write_quest_table(st,
                               st->global_quests,
                               &st->global_count,
                               arg0,
                               arg1);
        break;
    case ARC_QUEST_SAT_GET_STORY_STATE:
        rc = ARC_QUEST_OK;
        break;
    case ARC_QUEST_SAT_SET_STORY_STATE:
        st->story_state = arg0;
        rc = ARC_QUEST_OK;
        break;
    case ARC_QUEST_SAT_SET_RUMOR:
        rc = write_rumor(st, arg0, ARC_RUMOR_KNOWN);
        break;
    case ARC_QUEST_SAT_QUELL_RUMOR:
        rc = write_rumor(st, arg0, ARC_RUMOR_QUELLED);
        break;
    case ARC_QUEST_SAT_GIVE_QUEST_XP:
        st->quest_xp_awards++;
        if (st->cfg.give_quest_xp) {
            st->cfg.give_quest_xp(st->cfg.cb_user, arg0, arg1);
        }
        rc = ARC_QUEST_OK;
        break;
    case ARC_QUEST_SAT_QUEUE_NEWSPAPER:
        rc = enqueue_newspaper(st, arg0);
        break;
    case ARC_QUEST_SAT_FLOAT_NEWSPAPER_HEADLINE:
        st->last_headline_id = arg0;
        st->has_headline     = 1u;
        st->headlines_floated++;
        if (st->cfg.headline_cb) {
            st->cfg.headline_cb(st->cfg.cb_user, arg0);
        }
        rc = ARC_QUEST_OK;
        break;
    case ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED:
        rc = unbotch_quest(st, arg0);
        break;
    default:
        st->unverified_ops++;
        return ARC_QUEST_EUNVERIFIED;
    }

    if (rc == ARC_QUEST_OK) {
        st->actions_applied++;
    }
    return rc;
}

int arc_quest_eval_cond(const arc_quest_store *st,
                        int32_t opcode,
                        int32_t arg0,
                        int32_t arg1,
                        int *out_truth)
{
    arc_rumor_state rs;

    if (!st || !out_truth) {
        return ARC_QUEST_EINVAL;
    }
    *out_truth = 0;

    switch (opcode) {
    case ARC_QUEST_SCT_PC_QUEST_STATE:
        if (st->active_pc >= (unsigned)ARC_QUEST_MAX_PCS) {
            return ARC_QUEST_EINVAL;
        }
        *out_truth = (arc_quest_pc_state(st, st->active_pc, arg0) == arg1) ? 1 : 0;
        return ARC_QUEST_OK;
    case ARC_QUEST_SCT_GLOBAL_QUEST_STATE:
        *out_truth = (arc_quest_global_state(st, arg0) == arg1) ? 1 : 0;
        return ARC_QUEST_OK;
    case ARC_QUEST_SCT_RUMOR_KNOWN:
        rs = arc_quest_rumor_state(st, arg0);
        if (rs == ARC_RUMOR_KNOWN ||
            (rs == ARC_RUMOR_QUELLED && st->cfg.quelled_counts_as_known)) {
            *out_truth = 1;
        }
        return ARC_QUEST_OK;
    case ARC_QUEST_SCT_RUMOR_QUELLED:
        rs = arc_quest_rumor_state(st, arg0);
        *out_truth = (rs == ARC_RUMOR_QUELLED) ? 1 : 0;
        return ARC_QUEST_OK;
    default:
        return ARC_QUEST_EUNVERIFIED;
    }
}

int arc_quest_vm_eval_cond(const arc_quest_store *st,
                           int32_t opcode,
                           arc_quest_vm_val_fn val_at,
                           void *ud,
                           int *out_truth)
{
    int32_t a0 = 0, a1 = 0;

    if (!st || !val_at || !out_truth) {
        return ARC_QUEST_EINVAL;
    }
    switch (opcode) {
    case ARC_QUEST_SCT_PC_QUEST_STATE:
        a0 = val_at(ud, st->cfg.vm_slots.sct_pc_id_slot);
        a1 = val_at(ud, st->cfg.vm_slots.sct_pc_state_slot);
        break;
    case ARC_QUEST_SCT_GLOBAL_QUEST_STATE:
        a0 = val_at(ud, st->cfg.vm_slots.sct_global_id_slot);
        a1 = val_at(ud, st->cfg.vm_slots.sct_global_state_slot);
        break;
    case ARC_QUEST_SCT_RUMOR_KNOWN:
        a0 = val_at(ud, st->cfg.vm_slots.sct_rumor_known_slot);
        break;
    case ARC_QUEST_SCT_RUMOR_QUELLED:
        a0 = val_at(ud, st->cfg.vm_slots.sct_rumor_quelled_slot);
        break;
    default:
        *out_truth = 0;
        return ARC_QUEST_EUNVERIFIED;
    }
    return arc_quest_eval_cond(st, opcode, a0, a1, out_truth);
}

int arc_quest_vm_run_action(arc_quest_store *st,
                            int32_t opcode,
                            arc_quest_vm_val_fn val_at,
                            void *ud,
                            arc_quest_origin origin)
{
    int32_t a0 = 0, a1 = 0;

    if (!st || !val_at) {
        return ARC_QUEST_EINVAL;
    }
    switch (opcode) {
    case ARC_QUEST_SAT_SET_PC_QUEST_STATE:
        a0 = val_at(ud, st->cfg.vm_slots.sat_pc_id_slot);
        a1 = val_at(ud, st->cfg.vm_slots.sat_pc_state_slot);
        break;
    case ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE:
        a0 = val_at(ud, st->cfg.vm_slots.sat_global_id_slot);
        a1 = val_at(ud, st->cfg.vm_slots.sat_global_state_slot);
        break;
    case ARC_QUEST_SAT_GET_STORY_STATE:
        break;
    case ARC_QUEST_SAT_SET_STORY_STATE:
        a0 = val_at(ud, st->cfg.vm_slots.sat_story_state_slot);
        break;
    case ARC_QUEST_SAT_SET_RUMOR:
        a0 = val_at(ud, st->cfg.vm_slots.sat_rumor_set_slot);
        break;
    case ARC_QUEST_SAT_QUELL_RUMOR:
        a0 = val_at(ud, st->cfg.vm_slots.sat_rumor_quell_slot);
        break;
    case ARC_QUEST_SAT_GIVE_QUEST_XP:
        a0 = val_at(ud, st->cfg.vm_slots.sat_xp_arg0_slot);
        a1 = val_at(ud, st->cfg.vm_slots.sat_xp_arg1_slot);
        break;
    case ARC_QUEST_SAT_QUEUE_NEWSPAPER:
        a0 = val_at(ud, st->cfg.vm_slots.sat_news_queue_slot);
        break;
    case ARC_QUEST_SAT_FLOAT_NEWSPAPER_HEADLINE:
        a0 = val_at(ud, st->cfg.vm_slots.sat_news_headline_slot);
        break;
    case ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED:
        a0 = val_at(ud, st->cfg.vm_slots.sat_unbotch_id_slot);
        break;
    default:
        break;
    }
    return arc_quest_exec_action(st, opcode, a0, a1, origin);
}

/* ---- read-only getters -------------------------------------------------- */

int arc_quest_has_global(const arc_quest_store *st, int32_t id)
{
    if (!st) {
        return 0;
    }
    return find_quest_const(st->global_quests, st->global_count, id) != NULL;
}

int32_t arc_quest_global_state(const arc_quest_store *st, int32_t id)
{
    const arc_quest_entry *e;
    if (!st) {
        return 0;
    }
    e = find_quest_const(st->global_quests, st->global_count, id);
    return e ? e->state : st->cfg.unset_default;
}

int arc_quest_has_pc(const arc_quest_store *st, unsigned pc_slot, int32_t id)
{
    if (!st || pc_slot >= (unsigned)ARC_QUEST_MAX_PCS) {
        return 0;
    }
    return find_quest_const(st->pc_quests[pc_slot],
                            st->pc_count[pc_slot],
                            id) != NULL;
}

int32_t arc_quest_pc_state(const arc_quest_store *st,
                           unsigned pc_slot,
                           int32_t id)
{
    const arc_quest_entry *e;
    if (!st) {
        return 0;
    }
    if (pc_slot >= (unsigned)ARC_QUEST_MAX_PCS) {
        return st->cfg.unset_default;
    }
    e = find_quest_const(st->pc_quests[pc_slot], st->pc_count[pc_slot], id);
    return e ? e->state : st->cfg.unset_default;
}

int arc_quest_is_botched(const arc_quest_store *st,
                         arc_quest_scope scope,
                         unsigned pc_slot,
                         int32_t id)
{
    const arc_quest_entry *e = NULL;
    if (!st) {
        return 0;
    }
    if (scope == ARC_QUEST_SCOPE_GLOBAL) {
        e = find_quest_const(st->global_quests, st->global_count, id);
    } else if (scope == ARC_QUEST_SCOPE_PC &&
               pc_slot < (unsigned)ARC_QUEST_MAX_PCS) {
        e = find_quest_const(st->pc_quests[pc_slot], st->pc_count[pc_slot], id);
    }
    return (e && e->botched) ? 1 : 0;
}

arc_rumor_state arc_quest_rumor_state(const arc_quest_store *st,
                                      int32_t rumor_id)
{
    uint32_t i, lim;
    if (!st) {
        return ARC_RUMOR_UNKNOWN;
    }
    lim = st->rumor_count > (uint32_t)ARC_QUEST_MAX_RUMORS
        ? (uint32_t)ARC_QUEST_MAX_RUMORS
        : st->rumor_count;
    for (i = 0u; i < lim; i++) {
        if (st->rumors[i].id == rumor_id) {
            return (arc_rumor_state)st->rumors[i].state;
        }
    }
    return ARC_RUMOR_UNKNOWN;
}

int32_t arc_quest_story_state(const arc_quest_store *st)
{
    return st ? st->story_state : 0;
}

size_t arc_quest_newspaper_count(const arc_quest_store *st)
{
    return st ? (size_t)st->newspaper_count : 0u;
}

int arc_quest_newspaper_at(const arc_quest_store *st,
                           size_t idx,
                           int32_t *out_story_id)
{
    uint32_t lim, pos;
    if (!st || !out_story_id) {
        return ARC_QUEST_EINVAL;
    }
    lim = st->cfg.newspaper_limit;
    if (lim == 0u || lim > (uint32_t)ARC_QUEST_MAX_NEWSPAPER) {
        return ARC_QUEST_EINVAL;
    }
    if (idx >= (size_t)st->newspaper_count) {
        return ARC_QUEST_ENOENT;
    }
    pos = (st->newspaper_head + (uint32_t)idx) % lim;
    *out_story_id = st->newspaper_ring[pos];
    return ARC_QUEST_OK;
}

int arc_quest_last_headline(const arc_quest_store *st, int32_t *out_headline_id)
{
    if (!st || !out_headline_id) {
        return ARC_QUEST_EINVAL;
    }
    if (!st->has_headline) {
        return ARC_QUEST_ENOENT;
    }
    *out_headline_id = st->last_headline_id;
    return ARC_QUEST_OK;
}

int arc_quest_ui_allowed(arc_quest_origin origin)
{
    return origin == ARC_QUEST_ORIGIN_P1 ? 1 : 0;
}

/* ---- pure read-only logbook projection (§7, §8, §10) -------------------- */

int arc_quest_default_text_filter(void *user,
                                  arc_quest_text_kind kind,
                                  int32_t id,
                                  const char *src,
                                  char *dst,
                                  size_t dst_cap)
{
    size_t n;
    (void)user;
    (void)kind;
    (void)id;
    if (!src || !dst || dst_cap == 0u) {
        return 0;
    }
    n = strlen(src);
    if (n >= dst_cap) {
        n = dst_cap - 1u;
    }
    if (n > 0u) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
    return 1;
}

static void project_quest_row(const arc_quest_store *st,
                              const arc_quest_entry *e,
                              arc_quest_scope scope,
                              unsigned pc_slot,
                              arc_quest_text_kind tkind,
                              arc_quest_mes_fn mes_lookup,
                              arc_quest_text_filter_fn filt,
                              void *user,
                              arc_quest_logbook_view *out)
{
    arc_quest_logbook_quest *q;
    const char *raw;

    if (e->state < st->cfg.logbook_min_state &&
        !(st->cfg.logbook_include_botched && e->botched)) {
        return;
    }
    if (out->quest_count >= (size_t)ARC_QUEST_LOGBOOK_QUESTS) {
        return;
    }

    q = &out->quests[out->quest_count++];
    q->scope   = scope;
    q->pc_slot = pc_slot;
    q->id      = e->id;
    q->state   = e->state;
    q->botched = e->botched;

    raw = mes_lookup ? mes_lookup(user, tkind, e->id, e->state) : NULL;
    if (raw) {
        if (filt(user, tkind, e->id, raw, q->text, sizeof q->text)) {
            q->text[sizeof q->text - 1u] = '\0';
            q->has_text = 1u;
        } else {
            q->text[0] = '\0';
            q->text_suppressed = 1u;
        }
    }
}

int arc_quest_logbook_build(const arc_quest_store *st,
                            arc_quest_mes_fn mes_lookup,
                            arc_quest_text_filter_fn text_filter,
                            void *user,
                            arc_quest_logbook_view *out)
{
    arc_quest_text_filter_fn filt;
    uint32_t i;

    if (!st || !out) {
        return ARC_QUEST_EINVAL;
    }
    if (st->active_pc >= (unsigned)ARC_QUEST_MAX_PCS ||
        st->global_count > (uint32_t)ARC_QUEST_MAX_ENTRIES ||
        st->pc_count[st->active_pc] > (uint32_t)ARC_QUEST_MAX_ENTRIES ||
        st->rumor_count > (uint32_t)ARC_QUEST_MAX_RUMORS) {
        return ARC_QUEST_EINVAL;
    }
    memset(out, 0, sizeof *out);
    out->story_state = st->story_state;
    filt = text_filter ? text_filter : arc_quest_default_text_filter;

    for (i = 0u; i < st->global_count; i++) {
        project_quest_row(st,
                          &st->global_quests[i],
                          ARC_QUEST_SCOPE_GLOBAL,
                          0u,
                          ARC_QUEST_TEXT_GLOBAL_QUEST,
                          mes_lookup,
                          filt,
                          user,
                          out);
    }

    if (st->active_pc < (unsigned)ARC_QUEST_MAX_PCS) {
        unsigned pc = st->active_pc;
        for (i = 0u; i < st->pc_count[pc]; i++) {
            project_quest_row(st,
                              &st->pc_quests[pc][i],
                              ARC_QUEST_SCOPE_PC,
                              pc,
                              ARC_QUEST_TEXT_PC_QUEST,
                              mes_lookup,
                              filt,
                              user,
                              out);
        }
    }

    /* §7 Rumors tab: known, non-quelled rumors only. */
    for (i = 0u; i < st->rumor_count; i++) {
        const arc_rumor_entry *r = &st->rumors[i];
        arc_quest_logbook_rumor * dst;
        const char *raw;

        if (r->state != (uint8_t)ARC_RUMOR_KNOWN) {
            continue;
        }
        if (out->rumor_count >= (size_t)ARC_QUEST_MAX_RUMORS) {
            break;
        }
        dst = &out->rumors[out->rumor_count++];
        dst->id = r->id;
        raw = mes_lookup
            ? mes_lookup(user, ARC_QUEST_TEXT_RUMOR, r->id, (int32_t)r->state)
            : NULL;
        if (raw) {
            if (filt(user, ARC_QUEST_TEXT_RUMOR, r->id, raw,
                     dst->text, sizeof dst->text)) {
                dst->text[sizeof dst->text - 1u] = '\0';
                dst->has_text = 1u;
            } else {
                dst->text[0] = '\0';
                dst->text_suppressed = 1u;
            }
        }
    }

    return ARC_QUEST_OK;
}

/* ---- SA-17 `data2.sav` & `.gsi` persistence ----------------------------- */

int arc_quest_pack_data2(const arc_quest_store *st,
                         uint8_t *buf,
                         size_t cap,
                         size_t *out_len)
{
    int32_t out_states[ARC_QUEST_MAX_RAW_DATA2 + ARC_QUEST_MAX_ENTRIES];
    int32_t out_ids[ARC_QUEST_MAX_RAW_DATA2 + ARC_QUEST_MAX_ENTRIES];
    uint8_t emitted[ARC_QUEST_MAX_ENTRIES];
    size_t npairs = 0u;
    size_t needed;
    uint32_t i, j;

    if (!st || !out_len) {
        return ARC_QUEST_EINVAL;
    }
    if (!buf && cap != 0u) {
        return ARC_QUEST_EINVAL;
    }
    if (st->data2_raw_count > (uint32_t)ARC_QUEST_MAX_RAW_DATA2 ||
        st->global_count > (uint32_t)ARC_QUEST_MAX_ENTRIES) {
        return ARC_QUEST_EINVAL;
    }

    memset(emitted, 0, sizeof emitted);

    /* 1. Emit loaded `data2.sav` frame in original order, refreshing quest
     *    rows from live `global_quests` and keeping unknown/UAP rows verbatim.*/
    for (i = 0u; i < st->data2_raw_count; i++) {
        const arc_quest_raw_pair *rp = &st->data2_raw[i];
        int32_t s = rp->state;

        if (rp->is_quest) {
            int64_t qid64 = (int64_t)rp->on_disk_id -
                            (int64_t)st->cfg.data2_id_offset;
            if (qid64 >= (int64_t)INT32_MIN && qid64 <= (int64_t)INT32_MAX) {
                int32_t qid = (int32_t)qid64;
                for (j = 0u; j < st->global_count; j++) {
                    if (st->global_quests[j].id == qid) {
                        if (st->global_quests[j].dirty) {
                            s = st->global_quests[j].state;
                        }
                        emitted[j] = 1u;
                        break;
                    }
                }
            }
        }
        out_states[npairs] = s;
        out_ids[npairs]    = rp->on_disk_id;
        npairs++;
    }

    /* 2. Append newly created global quests not present in `data2_raw`. */
    for (j = 0u; j < st->global_count; j++) {
        int64_t disk64;
        if (emitted[j]) {
            continue;
        }
        disk64 = (int64_t)st->global_quests[j].id +
                 (int64_t)st->cfg.data2_id_offset;
        if (disk64 < (int64_t)INT32_MIN || disk64 > (int64_t)INT32_MAX) {
            return ARC_QUEST_ERANGE;
        }
        out_states[npairs] = st->global_quests[j].state;
        out_ids[npairs]    = (int32_t)disk64;
        npairs++;
    }

    needed = npairs * 8u;
    *out_len = needed;
    if (!buf) {
        return ARC_QUEST_OK;
    }
    if (cap < needed) {
        return ARC_QUEST_ERANGE;
    }

    for (i = 0u; i < (uint32_t)npairs; i++) {
        write_i32_le(buf + (size_t)i * 8u,      out_states[i]);
        write_i32_le(buf + (size_t)i * 8u + 4u, out_ids[i]);
    }
    return ARC_QUEST_OK;
}

int arc_quest_unpack_data2(arc_quest_store *st,
                           const uint8_t *buf,
                           size_t len)
{
    arc_quest_raw_pair tmp_raw[ARC_QUEST_MAX_RAW_DATA2];
    arc_quest_entry    tmp_quests[ARC_QUEST_MAX_ENTRIES];
    uint32_t tmp_qcount = 0u;
    size_t npairs, i;

    if (!st || (len > 0u && !buf) || (len % 8u) != 0u) {
        return ARC_QUEST_EINVAL;
    }
    npairs = len / 8u;
    if (npairs > (size_t)ARC_QUEST_MAX_RAW_DATA2) {
        return ARC_QUEST_EFULL;
    }

    for (i = 0u; i < npairs; i++) {
        int32_t state   = read_i32_le(buf + i * 8u);
        int32_t disk_id = read_i32_le(buf + i * 8u + 4u);
        int in_part = (disk_id >= st->cfg.data2_quest_min_id &&
                       disk_id <= st->cfg.data2_quest_max_id &&
                       state >= st->cfg.state_min &&
                       state <= st->cfg.state_max);

        tmp_raw[i].state      = state;
        tmp_raw[i].on_disk_id = disk_id;
        tmp_raw[i].is_quest   = 0u;

        if (in_part) {
            int64_t qid64 = (int64_t)disk_id - (int64_t)st->cfg.data2_id_offset;
            arc_quest_entry *existing;
            if (qid64 < (int64_t)INT32_MIN || qid64 > (int64_t)INT32_MAX) {
                return ARC_QUEST_ERANGE;
            }
            existing = find_quest_mut(tmp_quests, tmp_qcount, (int32_t)qid64);
            if (existing) {
                existing->state   = state;
                existing->botched = (state == st->cfg.botch_state) ? 1u : 0u;
                existing->dirty   = 0u;
            } else {
                if (tmp_qcount >= (uint32_t)ARC_QUEST_MAX_ENTRIES) {
                    return ARC_QUEST_EFULL;
                }
                tmp_quests[tmp_qcount].id      = (int32_t)qid64;
                tmp_quests[tmp_qcount].state   = state;
                tmp_quests[tmp_qcount].botched =
                    (state == st->cfg.botch_state) ? 1u : 0u;
                tmp_quests[tmp_qcount].dirty   = 0u;
                tmp_qcount++;
            }
            tmp_raw[i].is_quest = 1u;
        }
    }

    memset(st->global_quests, 0, sizeof st->global_quests);
    memset(st->data2_raw, 0, sizeof st->data2_raw);
    if (tmp_qcount > 0u) {
        memcpy(st->global_quests,
               tmp_quests,
               (size_t)tmp_qcount * sizeof(arc_quest_entry));
    }
    if (npairs > 0u) {
        memcpy(st->data2_raw,
               tmp_raw,
               npairs * sizeof(arc_quest_raw_pair));
    }
    st->global_count    = tmp_qcount;
    st->data2_raw_count = (uint32_t)npairs;
    return ARC_QUEST_OK;
}

int arc_quest_export_gsi_story(const arc_quest_store *st,
                               int32_t *out_story_state)
{
    if (!st || !out_story_state) {
        return ARC_QUEST_EINVAL;
    }
    *out_story_state = st->story_state;
    return ARC_QUEST_OK;
}

int arc_quest_import_gsi_story(arc_quest_store *st,
                               int32_t gsi_story_state)
{
    if (!st) {
        return ARC_QUEST_EINVAL;
    }
    st->story_state = gsi_story_state;
    return ARC_QUEST_OK;
}
