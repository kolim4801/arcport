/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-065(d)-host: concrete SA-06 §6 / SA-14 variable-scope host callbacks.
 * See vmstate.h for the contract; every rule here is either firm spec shape
 * (§4/§6/§7.2) or a NAMED candidate behind a bounds check — nothing guessed. */
#include <stddef.h>

#include "script/scr.h"
#include "script/vmstate.h"

/* --- bit helpers (global/local/PC flag words) ------------------------------ */
static int flag_get(const uint32_t *w, unsigned words, int32_t idx)
{
    if (idx < 0 || (uint32_t)idx >= words * 32u) { return 0; }
    return (w[idx >> 5] >> (idx & 31)) & 1u;
}

static void flag_set(uint32_t *w, unsigned words, int32_t idx, int set)
{
    if (idx < 0 || (uint32_t)idx >= words * 32u) { return; }
    if (set) { w[idx >> 5] |=  1u << (idx & 31); }
    else     { w[idx >> 5] &= ~(1u << (idx & 31)); }
}

/* --- deterministic PRNG (SA-06 §11 — seeded, never rand()) ----------------- */
static uint32_t splitmix32(uint32_t *s)
{
    *s += 0x9E3779B9u;
    uint32_t z = *s;
    z ^= z >> 16; z *= 0x21F0AAADu;
    z ^= z >> 15; z *= 0x735A2D97u;
    z ^= z >> 15;
    return z;
}

/* --- instance table -------------------------------------------------------- */
static arc_vmstate_inst *inst_find(arc_vmstate *st, int32_t attachee, int sap)
{
    for (unsigned i = 0; i < ARC_VMSTATE_INSTANCES; i++) {
        arc_vmstate_inst *in = &st->inst[i];
        if (in->live && in->attachee == attachee && in->sap == sap) { return in; }
    }
    return NULL;
}

arc_vmstate_inst *arc_vmstate_instance(arc_vmstate *st, int32_t attachee, int sap)
{
    return st ? inst_find(st, attachee, sap) : NULL;
}

void arc_vmstate_begin(arc_vmstate *st, int32_t attachee, int sap)
{
    if (!st) { return; }
    st->begins++;
    arc_vmstate_inst *in = inst_find(st, attachee, sap);
    if (!in) {                                   /* FIFO slot (deterministic)   */
        in = &st->inst[st->inst_head];
        if (in->live) { st->inst_recycled++; }
        in->attachee = attachee;
        in->sap      = sap;
        in->live     = 1;
        for (int i = 0; i < ARC_VMSTATE_COUNTERS; i++)    { in->counters[i] = 0; }
        for (int i = 0; i < ARC_VMSTATE_LOCAL_VARS; i++)  { in->local_vars[i] = 0; }
        for (int i = 0; i < ARC_VMSTATE_LOCAL_FLAG_WORDS; i++) { in->local_flags[i] = 0; }
        in->local_obj = 0;
        in->extra_obj = 0;
        st->inst_head = (st->inst_head + 1u) % ARC_VMSTATE_INSTANCES;
    }
    st->cur = in;
}

/* --- scope callbacks (SVT §6) ---------------------------------------------- */
static int32_t cb_get_global_var(void *u, int32_t i)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    if (i < 0 || i >= ARC_VMSTATE_GLOBAL_VARS) { st->oob++; return 0; }
    return st->global_vars[i];
}

static void cb_set_global_var(void *u, int32_t i, int32_t v)
{
    arc_vmstate *st = u;
    if (!st) { return; }
    st->sets++;
    if (i < 0 || i >= ARC_VMSTATE_GLOBAL_VARS) { st->oob++; return; }
    st->global_vars[i] = v;
}

static int cb_get_global_flag(void *u, int32_t i)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    if (i < 0 || (uint32_t)i >= ARC_VMSTATE_GLOBAL_FLAGS) { st->oob++; return 0; }
    return flag_get(st->global_flags, ARC_VMSTATE_GLOBAL_FLAG_WORDS, i);
}

static void cb_set_global_flag(void *u, int32_t i, int set)
{
    arc_vmstate *st = u;
    if (!st) { return; }
    st->sets++;
    if (i < 0 || (uint32_t)i >= ARC_VMSTATE_GLOBAL_FLAGS) { st->oob++; return; }
    flag_set(st->global_flags, ARC_VMSTATE_GLOBAL_FLAG_WORDS, i, set);
}

/* Local scope rides the fire context selected by arc_vmstate_begin. */
static arc_vmstate_inst *ctx(arc_vmstate *st)
{
    if (!st) { return NULL; }
    if (!st->cur) { st->ctx_misses++; }
    return st->cur;
}

static int32_t cb_get_local_var(void *u, int32_t i)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    arc_vmstate_inst *in = ctx(st);
    if (!in) { return 0; }
    if (i < 0 || i >= ARC_VMSTATE_LOCAL_VARS) { st->oob++; return 0; }
    return in->local_vars[i];
}

static void cb_set_local_var(void *u, int32_t i, int32_t v)
{
    arc_vmstate *st = u;
    arc_vmstate_inst *in = ctx(st);
    if (!in) { return; }
    st->sets++;
    if (i < 0 || i >= ARC_VMSTATE_LOCAL_VARS) { st->oob++; return; }
    in->local_vars[i] = v;
}

static int32_t cb_get_counter(void *u, int32_t i)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    arc_vmstate_inst *in = ctx(st);
    if (!in) { return 0; }
    if (i < 0 || i >= ARC_VMSTATE_COUNTERS) { st->oob++; return 0; }
    return in->counters[i];
}

static void cb_set_counter(void *u, int32_t i, int32_t v)
{
    arc_vmstate *st = u;
    arc_vmstate_inst *in = ctx(st);
    if (!in) { return; }
    st->sets++;
    if (i < 0 || i >= ARC_VMSTATE_COUNTERS) { st->oob++; return; }
    in->counters[i] = v;
}

static int cb_get_local_flag(void *u, int32_t i)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    arc_vmstate_inst *in = ctx(st);
    if (!in) { return 0; }
    if (i < 0 || (uint32_t)i >= ARC_VMSTATE_LOCAL_FLAGS) { st->oob++; return 0; }
    return flag_get(in->local_flags, ARC_VMSTATE_LOCAL_FLAG_WORDS, i);
}

static void cb_set_local_flag(void *u, int32_t i, int set)
{
    arc_vmstate *st = u;
    arc_vmstate_inst *in = ctx(st);
    if (!in) { return; }
    st->sets++;
    if (i < 0 || (uint32_t)i >= ARC_VMSTATE_LOCAL_FLAGS) { st->oob++; return; }
    flag_set(in->local_flags, ARC_VMSTATE_LOCAL_FLAG_WORDS, i, set);
}

/* PC scope addresses the active PC slot (which one an opcode means is
 * UNVERIFIED (B-062) — the binding is engine policy via set_active_pc). */
static int32_t cb_get_pc_var(void *u, int32_t i)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    if (i < 0 || i >= ARC_VMSTATE_PC_VARS) { st->oob++; return 0; }
    return st->pc_vars[st->active_pc][i];
}

static void cb_set_pc_var(void *u, int32_t i, int32_t v)
{
    arc_vmstate *st = u;
    if (!st) { return; }
    st->sets++;
    if (i < 0 || i >= ARC_VMSTATE_PC_VARS) { st->oob++; return; }
    st->pc_vars[st->active_pc][i] = v;
}

static int cb_get_pc_flag(void *u, int32_t i)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    if (i < 0 || (uint32_t)i >= ARC_VMSTATE_PC_FLAGS) { st->oob++; return 0; }
    return flag_get(st->pc_flags[st->active_pc], ARC_VMSTATE_PC_FLAG_WORDS, i);
}

static void cb_set_pc_flag(void *u, int32_t i, int set)
{
    arc_vmstate *st = u;
    if (!st) { return; }
    st->sets++;
    if (i < 0 || (uint32_t)i >= ARC_VMSTATE_PC_FLAGS) { st->oob++; return; }
    flag_set(st->pc_flags[st->active_pc], ARC_VMSTATE_PC_FLAG_WORDS, i, set);
}

static int32_t cb_get_story_state(void *u)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    st->gets++;
    return st->story_state;
}

static void cb_set_story_state(void *u, int32_t v)
{
    arc_vmstate *st = u;
    if (!st) { return; }
    st->sets++;
    st->story_state = v;
}

/* --- focus resolution (firm subset only, §4) -------------------------------- */
static int32_t cb_resolve_focus(void *u, int sfo, int32_t triggerer, int32_t attachee)
{
    arc_vmstate *st = u;
    if (!st) { return 0; }
    switch (sfo) {
    case SFO_TRIGGERER:   st->focus_hits++; return triggerer;
    case SFO_ATTACHEE:    st->focus_hits++; return attachee;
    case SFO_PLAYER:      st->focus_hits++; return st->pc_handle[st->active_pc];
    case SFO_LOCAL_OBJECT:
        st->focus_hits++;
        return st->cur ? st->cur->local_obj : 0;
    case SFO_EXTRA_OBJECT:
        st->focus_hits++;
        return st->cur ? st->cur->extra_obj : 0;
    default:              st->focus_misses++; return 0;  /* set sel. -> B-065c */
    }
}

/* --- seeded PRNG callback (Random(37)) -------------------------------------- */
static int32_t cb_random(void *u, int32_t lo, int32_t hi)
{
    arc_vmstate *st = u;
    if (!st) { return lo; }
    st->rng_draws++;
    if (hi < lo) { int32_t t = lo; lo = hi; hi = t; }   /* inclusive range      */
    /* Unsigned span arithmetic: (uint32_t)hi - (uint32_t)lo can never overflow
     * (wrap is defined), so even a full 2^31-spanning range stays UB-free.
     * span == 0 means the whole uint32 domain — use the raw draw.            */
    uint32_t span = (uint32_t)hi - (uint32_t)lo + 1u;
    uint32_t d    = splitmix32(&st->rng);
    uint32_t off  = (span == 0u) ? d : d % span;
    return (int32_t)((uint32_t)lo + off);
}

/* --- host wiring ------------------------------------------------------------ */
void arc_vmstate_fill_host(arc_vm_host *out, arc_vmstate *st)
{
    if (!out) { return; }
    out->user             = st;
    out->get_global_var   = cb_get_global_var;
    out->set_global_var   = cb_set_global_var;
    out->get_global_flag  = cb_get_global_flag;
    out->set_global_flag  = cb_set_global_flag;
    out->get_local_var    = cb_get_local_var;
    out->set_local_var    = cb_set_local_var;
    out->get_counter      = cb_get_counter;
    out->set_counter      = cb_set_counter;
    out->get_local_flag   = cb_get_local_flag;
    out->set_local_flag   = cb_set_local_flag;
    out->get_pc_var       = cb_get_pc_var;
    out->set_pc_var       = cb_set_pc_var;
    out->get_pc_flag      = cb_get_pc_flag;
    out->set_pc_flag      = cb_set_pc_flag;
    out->get_story_state  = cb_get_story_state;
    out->set_story_state  = cb_set_story_state;
    out->resolve_focus    = cb_resolve_focus;
    out->random           = cb_random;
    /* operand_signature / float_line / print_line / dialog_start /
     * eval_condition / run_action stay NULL: effect bridges and the B-065a
     * candidate-signature override are composed by the engine host. */
}

void arc_vmstate_init(arc_vmstate *st, uint32_t seed)
{
    if (!st) { return; }
    for (unsigned i = 0; i < ARC_VMSTATE_INSTANCES; i++) { st->inst[i].live = 0; }
    st->inst_head = 0;
    st->cur = NULL;
    st->rng = seed;
    st->active_pc = 0;
    for (int i = 0; i < ARC_VMSTATE_GLOBAL_VARS; i++) { st->global_vars[i] = 0; }
    for (int i = 0; i < ARC_VMSTATE_GLOBAL_FLAG_WORDS; i++) {
        st->global_flags[i] = 0;
    }
    st->story_state = 0;
    for (int p = 0; p < ARC_VMSTATE_MAX_PCS; p++) {
        st->pc_handle[p] = 0;
        for (int i = 0; i < ARC_VMSTATE_PC_VARS; i++) { st->pc_vars[p][i] = 0; }
        for (int i = 0; i < ARC_VMSTATE_PC_FLAG_WORDS; i++) {
            st->pc_flags[p][i] = 0;
        }
    }
    arc_vmstate_reset_stats(st);
    arc_vmstate_fill_host(&st->host, st);
}

const arc_vm_host *arc_vmstate_host(const arc_vmstate *st)
{
    return st ? &st->host : NULL;
}

void arc_vmstate_set_pc(arc_vmstate *st, unsigned slot, int32_t handle)
{
    if (!st || slot >= ARC_VMSTATE_MAX_PCS) { return; }
    st->pc_handle[slot] = handle;
}

void arc_vmstate_set_active_pc(arc_vmstate *st, unsigned slot)
{
    if (!st || slot >= ARC_VMSTATE_MAX_PCS) { return; }
    st->active_pc = slot;
}

void arc_vmstate_reset_stats(arc_vmstate *st)
{
    if (!st) { return; }
    st->begins = st->inst_recycled = 0;
    st->gets = st->sets = st->oob = 0;
    st->ctx_misses = 0;
    st->focus_hits = st->focus_misses = 0;
    st->rng_draws = 0;
}
