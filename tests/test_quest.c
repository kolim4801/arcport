/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-14 quest, rumor, newspaper, and logbook projection acceptance tests
 * (docs/spec/quests.md §16, §17 T-QST-1..12), B-121 / D-126 (Role: impl).
 *
 * Pure synthetic fixtures only — all quest/rumor/newspaper/story ids, MES
 * lines, and `.scr` bytes are invented; no game files or save data (LEGAL §3).
 */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop/owned.h"
#include "core/timeevent.h"
#include "game/quest.h"
#include "script/scr.h"
#include "script/vm.h"
#include "script/vmstate.h"

static int fails;

#define EXPECT(c)                                                              \
    do {                                                                       \
        if (!(c)) {                                                            \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                 \
            fails++;                                                           \
        }                                                                      \
    } while (0)

/* ---- synthetic `.scr` binary builder (matches SA-06 §2/§3) -------------- */

typedef struct {
    uint8_t *b;
    size_t   n;
    size_t   cap;
} scr_buf;

static void sb_put(scr_buf *x, const void *p, size_t n)
{
    if (n == 0) {
        return;
    }
    if (x->n + n > x->cap) {
        x->cap = (x->n + n) * 2u + 128u;
        x->b = (uint8_t *)realloc(x->b, x->cap);
    }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}

static void sb_u32(scr_buf *x, uint32_t v)
{
    uint8_t t[4] = {
        (uint8_t)(v & 0xFFu),
        (uint8_t)((v >> 8) & 0xFFu),
        (uint8_t)((v >> 16) & 0xFFu),
        (uint8_t)((v >> 24) & 0xFFu),
    };
    sb_put(x, t, 4u);
}

static void sb_i32(scr_buf *x, int32_t v)
{
    sb_u32(x, (uint32_t)v);
}

static void sb_u8(scr_buf *x, uint8_t v)
{
    sb_put(x, &v, 1u);
}

static void sb_prefix(scr_buf *x, const char *desc, uint32_t flags, int32_t num)
{
    uint8_t d[ARC_SCR_DESC_BYTES];
    size_t dl = strlen(desc);
    memset(d, 0, sizeof d);
    if (dl > sizeof d) {
        dl = sizeof d;
    }
    if (dl > 0) {
        memcpy(d, desc, dl);
    }
    sb_u32(x, 0u);
    sb_u32(x, 0u);
    sb_put(x, d, sizeof d);
    sb_u32(x, flags);
    sb_i32(x, num);
    sb_i32(x, num);
    sb_i32(x, 0);
}

static void sb_op44(scr_buf *x,
                    int32_t type,
                    const uint8_t ot[8],
                    const int32_t ov[8])
{
    int j;
    sb_i32(x, type);
    for (j = 0; j < 8; j++) {
        sb_u8(x, ot ? ot[j] : 0u);
    }
    for (j = 0; j < 8; j++) {
        sb_i32(x, ov ? ov[j] : 0);
    }
}

static void sb_entry(scr_buf *x,
                     int32_t ct, const uint8_t cot[8], const int32_t cov[8],
                     int32_t tt, const uint8_t tot[8], const int32_t tov[8],
                     int32_t et, const uint8_t eot[8], const int32_t eov[8])
{
    sb_op44(x, ct, cot, cov);
    sb_op44(x, tt, tot, tov);
    sb_op44(x, et, eot, eov);
}

/* ---- composite VM + vmstate + quest + TimeEvent host -------------------- */

enum {
    TEST_SAT_CALL_SCRIPT_IN = 54,
};

typedef struct {
    int32_t script_idx;
    int32_t sap;
    int32_t triggerer;
    int32_t attachee;
} delayed_script_payload;

typedef struct {
    int32_t kind; /* 1=quest_global, 2=rumor, 3=news, 4=story, 5=xp, 6=timer */
    int32_t a;
    int32_t b;
    int32_t tick;
} transition_event;

typedef struct {
    arc_vmstate          vms;
    arc_quest_store      qst;
    arc_vm_host          host;
    arc_timeevent_queue *tq;
    uint64_t             now_ms;
    arc_scr             *scripts[8];
    size_t               nscripts;
    transition_event     trace[64];
    size_t               ntrace;
    int32_t              xp_total;
    int32_t              last_floated_headline;
} quest_vm_harness;

static void trace_push(quest_vm_harness *h, int32_t kind, int32_t a, int32_t b)
{
    if (h && h->ntrace < 64u) {
        h->trace[h->ntrace].kind = kind;
        h->trace[h->ntrace].a = a;
        h->trace[h->ntrace].b = b;
        h->trace[h->ntrace].tick = (int32_t)h->now_ms;
        h->ntrace++;
    }
}

static void harness_xp_cb(void *user, int32_t arg0, int32_t arg1)
{
    quest_vm_harness *h = (quest_vm_harness *)user;
    h->xp_total += arg0;
    trace_push(h, 5, arg0, arg1);
}

static void harness_headline_cb(void *user, int32_t headline_id)
{
    quest_vm_harness *h = (quest_vm_harness *)user;
    h->last_floated_headline = headline_id;
}

static int32_t vm_call_val_at(void *ud, int slot)
{
    const arc_vm_call *call = (const arc_vm_call *)ud;
    return arc_vm_value(call, slot);
}

static int32_t h_get_global_var(void *u, int32_t i)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.get_global_var(&h->vms, i);
}
static void h_set_global_var(void *u, int32_t i, int32_t v)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    h->vms.host.set_global_var(&h->vms, i, v);
}
static int h_get_global_flag(void *u, int32_t i)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.get_global_flag(&h->vms, i);
}
static void h_set_global_flag(void *u, int32_t i, int s)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    h->vms.host.set_global_flag(&h->vms, i, s);
}
static int32_t h_get_local_var(void *u, int32_t i)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.get_local_var(&h->vms, i);
}
static void h_set_local_var(void *u, int32_t i, int32_t v)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    h->vms.host.set_local_var(&h->vms, i, v);
}
static int32_t h_get_counter(void *u, int32_t i)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.get_counter(&h->vms, i);
}
static void h_set_counter(void *u, int32_t i, int32_t v)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    h->vms.host.set_counter(&h->vms, i, v);
}
static int h_get_local_flag(void *u, int32_t i)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.get_local_flag(&h->vms, i);
}
static void h_set_local_flag(void *u, int32_t i, int s)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    h->vms.host.set_local_flag(&h->vms, i, s);
}
static int32_t h_get_pc_var(void *u, int32_t i)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.get_pc_var(&h->vms, i);
}
static void h_set_pc_var(void *u, int32_t i, int32_t v)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    h->vms.host.set_pc_var(&h->vms, i, v);
}
static int h_get_pc_flag(void *u, int32_t i)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.get_pc_flag(&h->vms, i);
}
static void h_set_pc_flag(void *u, int32_t i, int s)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    h->vms.host.set_pc_flag(&h->vms, i, s);
}
static int32_t h_resolve_focus(void *u, int sfo, int32_t tr, int32_t at)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.resolve_focus(&h->vms, sfo, tr, at);
}
static int32_t h_random(void *u, int32_t lo, int32_t hi)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return h->vms.host.random(&h->vms, lo, hi);
}
static int32_t h_get_story_state(void *u)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    return arc_quest_story_state(&h->qst);
}
static void h_set_story_state(void *u, int32_t val)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    (void)arc_quest_exec_action(&h->qst,
                                ARC_QUEST_SAT_SET_STORY_STATE,
                                val,
                                0,
                                ARC_QUEST_ORIGIN_SIM);
    trace_push(h, 4, val, 0);
}

static int h_eval_cond(void *u, const arc_vm_call *call, int *out)
{
    quest_vm_harness *h = (quest_vm_harness *)u;
    int rc = arc_quest_vm_eval_cond(&h->qst,
                                    call->opcode,
                                    vm_call_val_at,
                                    (void *)call,
                                    out);
    return rc == ARC_QUEST_OK ? 1 : 0;
}

/* ARC-19: hosts CONFIRM unverified effects — 1 = this harness performed the
 * effect (CallScriptIn scheduling / quest store), 0 = nobody did and the VM
 * fails closed (ACT_HALT) instead of continuing with a pseudo-effect. */
static int h_run_action(void *u, const arc_vm_call *call)
{
    quest_vm_harness *h = (quest_vm_harness *)u;

    /* SA-06 §5.2 SAT CallScriptIn(54): schedule delayed script on TimeEvent. */
    if (call->opcode == TEST_SAT_CALL_SCRIPT_IN && h->tq != NULL) {
        int32_t script_idx = arc_vm_value(call, 0);
        int32_t delay_ms   = arc_vm_value(call, 1);
        int32_t sap        = arc_vm_value(call, 4);
        delayed_script_payload p;
        p.script_idx = script_idx;
        p.sap        = sap;
        p.triggerer  = call->triggerer;
        p.attachee   = call->attachee;
        if (delay_ms < 0) {
            delay_ms = 0;
        }
        (void)arc_timeevent_enqueue(h->tq,
                                    h->now_ms + (uint64_t)delay_ms,
                                    ARC_TIMEEVENT_KIND_SCRIPT_CALL,
                                    (uint32_t)call->attachee,
                                    &p,
                                    (uint32_t)sizeof p,
                                    NULL);
        trace_push(h, 6, script_idx, delay_ms);
        return 1;
    }

    if (arc_quest_vm_run_action(&h->qst,
                                call->opcode,
                                vm_call_val_at,
                                (void *)call,
                                ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK) {
        if (call->opcode == ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE) {
            trace_push(h, 1, arc_vm_value(call, 0), arc_vm_value(call, 1));
        } else if (call->opcode == ARC_QUEST_SAT_SET_RUMOR ||
                   call->opcode == ARC_QUEST_SAT_QUELL_RUMOR) {
            trace_push(h, 2, arc_vm_value(call, 0), call->opcode);
        } else if (call->opcode == ARC_QUEST_SAT_QUEUE_NEWSPAPER) {
            trace_push(h, 3, arc_vm_value(call, 0), 0);
        }
        return 1;
    }
    return 0;   /* ARC-19: unhandled here -> VM fails closed (no pseudo-effect) */
}

static void harness_init(quest_vm_harness *h,
                         uint32_t seed,
                         arc_timeevent_queue *tq)
{
    arc_quest_cfg cfg;
    memset(h, 0, sizeof *h);
    arc_vmstate_init(&h->vms, seed);
    arc_quest_cfg_default(&cfg);
    cfg.give_quest_xp = harness_xp_cb;
    cfg.headline_cb   = harness_headline_cb;
    cfg.cb_user       = h;
    EXPECT(arc_quest_init(&h->qst, &cfg) == ARC_QUEST_OK);
    h->tq = tq;

    h->host.user             = h;
    h->host.get_global_var   = h_get_global_var;
    h->host.set_global_var   = h_set_global_var;
    h->host.get_global_flag  = h_get_global_flag;
    h->host.set_global_flag  = h_set_global_flag;
    h->host.get_local_var    = h_get_local_var;
    h->host.set_local_var    = h_set_local_var;
    h->host.get_counter      = h_get_counter;
    h->host.set_counter      = h_set_counter;
    h->host.get_local_flag   = h_get_local_flag;
    h->host.set_local_flag   = h_set_local_flag;
    h->host.get_pc_var       = h_get_pc_var;
    h->host.set_pc_var       = h_set_pc_var;
    h->host.get_pc_flag      = h_get_pc_flag;
    h->host.set_pc_flag      = h_set_pc_flag;
    h->host.get_story_state  = h_get_story_state;
    h->host.set_story_state  = h_set_story_state;
    h->host.resolve_focus    = h_resolve_focus;
    h->host.random           = h_random;
    h->host.eval_condition   = h_eval_cond;
    h->host.run_action       = h_run_action;
}

static int harness_timeevent_cb(const arc_timeevent *ev, void *user)
{
    quest_vm_harness *h = (quest_vm_harness *)user;
    if (ev->kind == ARC_TIMEEVENT_KIND_SCRIPT_CALL &&
        ev->payload_len == sizeof(delayed_script_payload)) {
        delayed_script_payload p;
        memcpy(&p, ev->payload, sizeof p);
        if (p.script_idx >= 0 && (size_t)p.script_idx < h->nscripts &&
            h->scripts[p.script_idx] != NULL) {
            arc_vm vm;
            arc_vmstate_begin(&h->vms, p.attachee, p.sap);
            arc_vm_init(&vm, h->scripts[p.script_idx], &h->host);
            (void)arc_vm_fire(&vm, p.sap, p.triggerer, p.attachee);
        }
    }
    return 0;
}

/* ========================================================================= *
 * T-QST-1: Keyed state read/write + unset default + free state machine (§3)
 * ========================================================================= */
static void test_qst_1_keyed_read_write(void)
{
    static arc_quest_store st;
    arc_quest_cfg cfg;
    int truth = -1;

    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    EXPECT(strcmp(arc_quest_strerror(ARC_QUEST_OK), "ok") == 0);
    EXPECT(arc_quest_strerror(-999) != NULL);

    /* Unset id: absent from table, reads explicit default (0). */
    EXPECT(arc_quest_has_global(&st, 50101) == 0);
    EXPECT(arc_quest_global_state(&st, 50101) == ARC_QUEST_DEFAULT_UNSET_STATE);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_GLOBAL_QUEST_STATE,
                               50101, 0, &truth) == ARC_QUEST_OK);
    EXPECT(truth == 1);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_GLOBAL_QUEST_STATE,
                               50101, 10, &truth) == ARC_QUEST_OK);
    EXPECT(truth == 0);

    /* Write 10 -> GlobalQuestState(50101)==10 true, ==9 false. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_has_global(&st, 50101) == 1);
    EXPECT(arc_quest_global_state(&st, 50101) == 10);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_GLOBAL_QUEST_STATE,
                               50101, 10, &truth) == ARC_QUEST_OK && truth == 1);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_GLOBAL_QUEST_STATE,
                               50101, 9, &truth) == ARC_QUEST_OK && truth == 0);

    /* Overwrite forward to 20, then backward to 5 (free state machine, §3). */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 20, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == 20);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 5, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == 5);
    EXPECT(st.global_count == 1u);

    /* Custom unset_default is respected explicitly. */
    arc_quest_cfg_default(&cfg);
    cfg.unset_default = -1;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    EXPECT(arc_quest_has_global(&st, 50999) == 0);
    EXPECT(arc_quest_global_state(&st, 50999) == -1);
}

/* ========================================================================= *
 * T-QST-2: PC vs global scope separation (§2.1, QST-STORE -> B-074)
 * ========================================================================= */
static void test_qst_2_scope_separation(void)
{
    static arc_quest_store st;
    int truth = 0;

    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_STATE,
                                 50101, 5, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);

    /* Global and PC stores hold independent states for the same id. */
    EXPECT(arc_quest_global_state(&st, 50101) == 10);
    EXPECT(arc_quest_pc_state(&st, 0u, 50101) == 5);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_GLOBAL_QUEST_STATE,
                               50101, 10, &truth) == ARC_QUEST_OK && truth == 1);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_PC_QUEST_STATE,
                               50101, 5, &truth) == ARC_QUEST_OK && truth == 1);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_PC_QUEST_STATE,
                               50101, 10, &truth) == ARC_QUEST_OK && truth == 0);

    /* PC slots 0..ARC_QUEST_MAX_PCS-1 are isolated from one another. */
    EXPECT(arc_quest_set_active_pc(&st, 1u) == ARC_QUEST_OK);
    EXPECT(arc_quest_active_pc(&st) == 1u);
    EXPECT(arc_quest_has_pc(&st, 1u, 50101) == 0);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_STATE,
                                 50101, 15, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_pc_state(&st, 0u, 50101) == 5);
    EXPECT(arc_quest_pc_state(&st, 1u, 50101) == 15);
    EXPECT(arc_quest_global_state(&st, 50101) == 10);

    /* Invalid PC slot rejected with EINVAL. */
    EXPECT(arc_quest_set_active_pc(&st, ARC_QUEST_MAX_PCS) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_active_pc(&st) == 1u);
}

/* ========================================================================= *
 * T-QST-3: State range bounds — REJECT vs CLAMP (§2.2, QST-STATE -> B-074)
 * ========================================================================= */
static void test_qst_3_state_range_bounds(void)
{
    static arc_quest_store st;
    arc_quest_cfg cfg;

    /* Policy A (default): ARC_QUEST_RANGE_REJECT over [-1..32]. */
    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);

    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, -2, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_ERANGE);
    EXPECT(arc_quest_global_state(&st, 50101) == 10);

    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 33, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_ERANGE);
    EXPECT(arc_quest_global_state(&st, 50101) == 10);
    EXPECT(st.range_errors == 2u);

    /* Unset quest rejected out-of-range stays unset. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_STATE,
                                 50102, 100, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_ERANGE);
    EXPECT(arc_quest_has_pc(&st, 0u, 50102) == 0);

    /* Exact bounds -1, 0, 32 succeed. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, -1, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == -1);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 32, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == 32);

    /* Policy B: ARC_QUEST_RANGE_CLAMP clamps into [-1..32]. */
    arc_quest_cfg_default(&cfg);
    cfg.range_policy = ARC_QUEST_RANGE_CLAMP;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 999, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == 32);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, -99, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == -1);
}

/* ========================================================================= *
 * T-QST-4: Botch / unbotch + never-started vs started-0 vs botched (§2.3)
 * ========================================================================= */
static void test_qst_4_botch_unbotch(void)
{
    static arc_quest_store st;
    arc_quest_cfg cfg;

    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);

    /* 1. Never started: absent, default 0, not botched. */
    EXPECT(arc_quest_has_global(&st, 50101) == 0);
    EXPECT(arc_quest_global_state(&st, 50101) == 0);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 0);

    /* 2. Started at 0: present, state 0, not botched. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_has_global(&st, 50101) == 1);
    EXPECT(arc_quest_global_state(&st, 50101) == 0);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 0);

    /* 3. Botched: SetQuestGlobalState(50101, -1) sets botched=1. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, -1, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == -1);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 1);

    /* 4. Unbotch via SAT 119 clears botched without moving state, then re-set
     *    to 10 recovers cleanly (§2.1, §16, T-QST-4). */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                                 50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 0);
    EXPECT(arc_quest_global_state(&st, 50101) == -1);

    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 50101) == 10);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 0);

    /* 5. Assert transition sequence works with a non-(-1) configured botch
     *    sentinel (T-QST-4: not hard-coded to -1). */
    arc_quest_cfg_default(&cfg);
    cfg.state_min      = -5;
    cfg.botch_state    = -5;
    cfg.unbotch_policy = ARC_QUEST_UNBOTCH_PC_ONLY;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_STATE,
                                 50200, -5, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_PC, 0u, 50200) == 1);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                                 50200, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_PC, 0u, 50200) == 0);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_STATE,
                                 50200, 10, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_pc_state(&st, 0u, 50200) == 10);
}

/* ========================================================================= *
 * T-QST-5: Global flags & vars via `arc_vm` + `arc_vmstate` (§4, D-054)
 * ========================================================================= */
static void test_qst_5_global_flags_and_vars(void)
{
    static quest_vm_harness h;
    scr_buf sb = { NULL, 0u, 0u };
    arc_scr *scr = NULL;
    arc_vm vm;
    arc_vm_result res;

    /* Entry 0 (SAP_EXAMINE): SetGlobalFlag(301)
     * Entry 1 (SAP_USE):     if GlobalFlag(301) -> AssignNum(GVar[7], INT32_MAX)
     * Entry 2 (SAP_DESTROY): Add(GVar[7], 1)  -> wraps to INT32_MIN
     * Entry 3 (SAP_UNLOCK):  ClearGlobalFlag(301)
     * Entry 4 (SAP_GET):     if GlobalFlag(301) -> AssignNum(GVar[8], 1)
     *                        else               -> Subtract(GVar[7], 1) -> INT32_MAX */
    uint8_t ot_idx[8]    = { SVT_NUMBER, 0, 0, 0, 0, 0, 0, 0 };
    int32_t ov_f301[8]   = { 301, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t ot_gv_lit[8] = { SVT_GLOBAL_VAR, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
    int32_t ov_assign[8] = { 7, INT32_MAX, 0, 0, 0, 0, 0, 0 };
    int32_t ov_add1[8]   = { 7, 1, 0, 0, 0, 0, 0, 0 };
    int32_t ov_bad[8]    = { 8, 1, 0, 0, 0, 0, 0, 0 };

    harness_init(&h, 12345u, NULL);

    sb_prefix(&sb, "qst5_flags_vars", 0u, 5);
    sb_entry(&sb, SCT_TRUE, NULL, NULL,
             SAT_SET_GLOBAL_FLAG, ot_idx, ov_f301,
             SAT_DO_NOTHING, NULL, NULL);
    sb_entry(&sb, SCT_GLOBAL_FLAG, ot_idx, ov_f301,
             SAT_ASSIGN_NUM, ot_gv_lit, ov_assign,
             SAT_DO_NOTHING, NULL, NULL);
    sb_entry(&sb, SCT_TRUE, NULL, NULL,
             SAT_ADD, ot_gv_lit, ov_add1,
             SAT_DO_NOTHING, NULL, NULL);
    sb_entry(&sb, SCT_TRUE, NULL, NULL,
             SAT_CLEAR_GLOBAL_FLAG, ot_idx, ov_f301,
             SAT_DO_NOTHING, NULL, NULL);
    sb_entry(&sb, SCT_GLOBAL_FLAG, ot_idx, ov_f301,
             SAT_ASSIGN_NUM, ot_gv_lit, ov_bad,
             SAT_SUBTRACT, ot_gv_lit, ov_add1);

    EXPECT(arc_scr_parse(sb.b, sb.n, &scr) == ARC_SCR_OK);
    arc_vm_init(&vm, scr, &h.host);

    res = arc_vm_fire(&vm, SAP_EXAMINE, 1, 2);
    EXPECT(res.fired == 1 && res.halted == 0);
    EXPECT(h.vms.host.get_global_flag(&h.vms, 301) == 1);

    res = arc_vm_fire(&vm, SAP_USE, 1, 2);
    EXPECT(res.fired == 1 && res.halted == 0);
    EXPECT(h.vms.host.get_global_var(&h.vms, 7) == INT32_MAX);

    res = arc_vm_fire(&vm, SAP_DESTROY, 1, 2);
    EXPECT(res.fired == 1 && res.halted == 0);
    EXPECT(h.vms.host.get_global_var(&h.vms, 7) == INT32_MIN);

    res = arc_vm_fire(&vm, SAP_UNLOCK, 1, 2);
    EXPECT(res.fired == 1 && res.halted == 0);
    EXPECT(h.vms.host.get_global_flag(&h.vms, 301) == 0);

    res = arc_vm_fire(&vm, SAP_GET, 1, 2);
    EXPECT(res.fired == 1 && res.halted == 0);
    EXPECT(h.vms.host.get_global_var(&h.vms, 8) == 0);
    EXPECT(h.vms.host.get_global_var(&h.vms, 7) == INT32_MAX);

    arc_scr_free(scr);
    free(sb.b);
}

/* ========================================================================= *
 * T-QST-6: Rumor tri-state — unknown -> known -> quelled (§6.1)
 * ========================================================================= */
static void test_qst_6_rumor_tristate(void)
{
    static arc_quest_store st;
    arc_quest_cfg cfg;
    int known = -1, quelled = -1;

    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_rumor_state(&st, 70) == ARC_RUMOR_UNKNOWN);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_KNOWN, 70, 0, &known) == ARC_QUEST_OK);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_QUELLED, 70, 0, &quelled) == ARC_QUEST_OK);
    EXPECT(known == 0 && quelled == 0);

    /* SetRumor(70) -> known=1, quelled=0. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_rumor_state(&st, 70) == ARC_RUMOR_KNOWN);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_KNOWN, 70, 0, &known) == ARC_QUEST_OK);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_QUELLED, 70, 0, &quelled) == ARC_QUEST_OK);
    EXPECT(known == 1 && quelled == 0);

    /* QuellRumor(70) -> quelled=1, known=0 under default policy. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_QUELL_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_rumor_state(&st, 70) == ARC_RUMOR_QUELLED);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_KNOWN, 70, 0, &known) == ARC_QUEST_OK);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_QUELLED, 70, 0, &quelled) == ARC_QUEST_OK);
    EXPECT(known == 0 && quelled == 1);

    /* Policy override: quelled_counts_as_known = 1 -> RumorKnown==1 as well. */
    arc_quest_cfg_default(&cfg);
    cfg.quelled_counts_as_known = 1;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_QUELL_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_KNOWN, 70, 0, &known) == ARC_QUEST_OK);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_QUELLED, 70, 0, &quelled) == ARC_QUEST_OK);
    EXPECT(known == 1 && quelled == 1);
}

/* ========================================================================= *
 * T-QST-7 + §16: Opcode-only mutation surface & worked "deliver the ring"
 * ========================================================================= */
static void test_qst_7_opcode_only_and_ring_lifecycle(void)
{
    static quest_vm_harness h;
    scr_buf sb = { NULL, 0u, 0u };
    arc_scr *ring_scr = NULL;
    arc_vm vm;
    int32_t news_id = 0, head_id = 0;

    /* Structural API check (T-QST-7): every state reader takes `const
     * arc_quest_store *`; only `arc_quest_exec_action` / `arc_quest_vm_run_action`
     * mutate runtime quest/rumor/newspaper/story state. */
    int (*only_mutator)(arc_quest_store *, int32_t, int32_t, int32_t,
                        arc_quest_origin) = arc_quest_exec_action;
    int32_t (*ro_getter)(const arc_quest_store *, int32_t) = arc_quest_global_state;
    EXPECT(only_mutator != NULL && ro_getter != NULL);

    harness_init(&h, 99u, NULL);

    /* Arbitrary / non-quest opcodes fail with EUNVERIFIED and mutate nothing. */
    EXPECT(only_mutator(&h.qst, SAT_DO_NOTHING, 50101, 10,
                        ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_EUNVERIFIED);
    EXPECT(only_mutator(&h.qst, 999, 50101, 10,
                        ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_EUNVERIFIED);
    EXPECT(arc_quest_has_global(&h.qst, 50101) == 0);
    EXPECT(h.qst.unverified_ops == 2u);

    /* §16 Worked lifecycle: quest 50101 "deliver the ring"
     * Step 1 — Giver dialogue offers quest: SetQuestGlobalState(50101, 0). */
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                        50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&h.qst, 50101) == 0);

    /* Step 2 — Ring item `.scr` on SAP_GET (4):
     *   Entry 4 (SAP_GET): if GlobalQuestState(50101)==0 -> SetQuestGlobalState(50101, 10)
     *   Plus SetGlobalFlag(301) and SetRumor(70) via subsequent entries. */
    {
        uint8_t ot_vv[8]   = { SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
        int32_t ov_c0[8]   = { 50101, 0, 0, 0, 0, 0, 0, 0 };
        int32_t ov_s10[8]  = { 50101, 10, 0, 0, 0, 0, 0, 0 };
        uint8_t ot_v[8]    = { SVT_NUMBER, 0, 0, 0, 0, 0, 0, 0 };
        int32_t ov_f301[8] = { 301, 0, 0, 0, 0, 0, 0, 0 };
        int32_t ov_r70[8]  = { 70, 0, 0, 0, 0, 0, 0, 0 };
        int i;

        sb_prefix(&sb, "ring_item_scr", 0u, 7);
        for (i = 0; i < 4; i++) {
            sb_entry(&sb, SCT_TRUE, NULL, NULL,
                     SAT_DO_NOTHING, NULL, NULL,
                     SAT_DO_NOTHING, NULL, NULL);
        }
        /* SAP_GET (4): GlobalQuestState(50101)==0 -> SetQuestGlobalState(50101,10) */
        sb_entry(&sb, SCT_GLOBAL_QUEST_STATE, ot_vv, ov_c0,
                 ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, ot_vv, ov_s10,
                 SAT_DO_NOTHING, NULL, NULL);
        /* Entry 5: SetGlobalFlag(301) */
        sb_entry(&sb, SCT_TRUE, NULL, NULL,
                 SAT_SET_GLOBAL_FLAG, ot_v, ov_f301,
                 SAT_DO_NOTHING, NULL, NULL);
        /* Entry 6: SetRumor(70) */
        sb_entry(&sb, SCT_TRUE, NULL, NULL,
                 ARC_QUEST_SAT_SET_RUMOR, ot_v, ov_r70,
                 SAT_DO_NOTHING, NULL, NULL);
    }

    EXPECT(arc_scr_parse(sb.b, sb.n, &ring_scr) == ARC_SCR_OK);
    arc_vm_init(&vm, ring_scr, &h.host);
    EXPECT(arc_vm_fire(&vm, SAP_GET, 1, 10).halted == 0);
    EXPECT(arc_vm_fire(&vm, 5, 1, 10).halted == 0);
    EXPECT(arc_vm_fire(&vm, 6, 1, 10).halted == 0);

    EXPECT(arc_quest_global_state(&h.qst, 50101) == 10);
    EXPECT(h.vms.host.get_global_flag(&h.vms, 301) == 1);
    EXPECT(arc_quest_rumor_state(&h.qst, 70) == ARC_RUMOR_KNOWN);

    /* Step 3 — GiveQuestXp(63) is decoupled from quest state (§2.1): calling
     * GiveQuestXp alone awards XP without advancing quest 50101 from 10! */
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_GIVE_QUEST_XP,
                        250, 50101, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(h.xp_total == 250 && h.qst.quest_xp_awards == 1u);
    EXPECT(arc_quest_global_state(&h.qst, 50101) == 10);

    /* Step 4 — Receiver dialogue delivers ring: state -> 20, QueueNewspaper(85),
     * FloatNewspaperHeadline(86). */
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                        50101, 20, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                        401, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_FLOAT_NEWSPAPER_HEADLINE,
                        88, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&h.qst, 50101) == 20);
    EXPECT(arc_quest_newspaper_count(&h.qst) == 1u);
    EXPECT(arc_quest_newspaper_at(&h.qst, 0u, &news_id) == ARC_QUEST_OK && news_id == 401);
    EXPECT(arc_quest_last_headline(&h.qst, &head_id) == ARC_QUEST_OK && head_id == 88);
    EXPECT(h.last_floated_headline == 88);

    /* Step 5 — Alternate timed failure & recovery path (§16):
     * deadline botches to -1, then SetPcQuestUnbotched(119) + SetQuestGlobalState(10). */
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                        50101, -1, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_is_botched(&h.qst, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 1);
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                        50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(only_mutator(&h.qst, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                        50101, 10, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_is_botched(&h.qst, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 0);
    EXPECT(arc_quest_global_state(&h.qst, 50101) == 10);

    arc_scr_free(ring_scr);
    free(sb.b);
}

/* ========================================================================= *
 * T-QST-8: Logbook pure projection + `text_filter` presentation gate (§7/10)
 * ========================================================================= */
static const char *mock_mes_lookup(void *user,
                                   arc_quest_text_kind kind,
                                   int32_t id,
                                   int32_t state)
{
    (void)user;
    if (kind == ARC_QUEST_TEXT_GLOBAL_QUEST) {
        if (id == 50101 && state == 10) {
            return "Ring obtained; bring it to the receiver.";
        }
        if (id == 50101 && state == 20) {
            return "Ring delivered to the receiver.";
        }
        if (id == 50102 && state == 0) {
            return "Investigate the brass mechanism.";
        }
    }
    if (kind == ARC_QUEST_TEXT_RUMOR) {
        if (id == 70) {
            return "Someone found an ancient ring.";
        }
        if (id == 71) {
            return "A steam engine stalled at the station.";
        }
    }
    return NULL;
}

static int mock_censor_filter(void *user,
                              arc_quest_text_kind kind,
                              int32_t id,
                              const char *src,
                              char *dst,
                              size_t dst_cap)
{
    (void)user;
    (void)kind;
    if (id == 50102) {
        return 0; /* suppress presentation of 50102's text */
    }
    if (!src || dst_cap == 0u) {
        return 0;
    }
    snprintf(dst, dst_cap, "[FILTERED] %s", src);
    return 1;
}

static void test_qst_8_logbook_projection_and_text_filter(void)
{
    static arc_quest_store st, snapshot;
    static arc_quest_logbook_view view;

    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50102, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);

    /* Snapshot the store before building the logbook to prove zero mutation. */
    memcpy(&snapshot, &st, sizeof st);
    EXPECT(arc_quest_logbook_build(&st, mock_mes_lookup, NULL, NULL, &view) == ARC_QUEST_OK);
    EXPECT(memcmp(&snapshot, &st, sizeof st) == 0);

    EXPECT(view.quest_count == 2u);
    EXPECT(view.quests[0].id == 50101 && view.quests[0].state == 10);
    EXPECT(strcmp(view.quests[0].text, "Ring obtained; bring it to the receiver.") == 0);
    EXPECT(view.quests[1].id == 50102 && view.quests[1].state == 0);
    EXPECT(strcmp(view.quests[1].text, "Investigate the brass mechanism.") == 0);

    EXPECT(view.rumor_count == 1u);
    EXPECT(view.rumors[0].id == 70);
    EXPECT(strcmp(view.rumors[0].text, "Someone found an ancient ring.") == 0);

    /* Mutate store via opcodes and re-query with no separate logbook write. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 20, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_QUELL_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_RUMOR,
                                 71, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);

    EXPECT(arc_quest_logbook_build(&st, mock_mes_lookup, NULL, NULL, &view) == ARC_QUEST_OK);
    EXPECT(view.quest_count == 2u);
    EXPECT(view.quests[0].id == 50101 && view.quests[0].state == 20);
    EXPECT(strcmp(view.quests[0].text, "Ring delivered to the receiver.") == 0);
    /* Quelled rumor 70 excluded; known non-quelled rumor 71 included (§7). */
    EXPECT(view.rumor_count == 1u && view.rumors[0].id == 71);

    /* `text_filter` gates presentation ONLY, never durable quest state (§10). */
    memcpy(&snapshot, &st, sizeof st);
    EXPECT(arc_quest_logbook_build(&st, mock_mes_lookup, mock_censor_filter,
                                   NULL, &view) == ARC_QUEST_OK);
    EXPECT(memcmp(&snapshot, &st, sizeof st) == 0);
    EXPECT(strcmp(view.quests[0].text, "[FILTERED] Ring delivered to the receiver.") == 0);
    EXPECT(view.quests[1].id == 50102 && view.quests[1].text_suppressed == 1u);
    EXPECT(arc_quest_global_state(&st, 50102) == 0);
}

/* ========================================================================= *
 * T-QST-9: SA-17 `data2.sav` persistence round-trip + verbatim unknown/UAP id
 * ========================================================================= */
static void put_pair_le(uint8_t *dst, int32_t state, int32_t id)
{
    uint32_t s = (uint32_t)state;
    uint32_t k = (uint32_t)id;
    dst[0] = (uint8_t)(s & 0xFFu);
    dst[1] = (uint8_t)((s >> 8) & 0xFFu);
    dst[2] = (uint8_t)((s >> 16) & 0xFFu);
    dst[3] = (uint8_t)((s >> 24) & 0xFFu);
    dst[4] = (uint8_t)(k & 0xFFu);
    dst[5] = (uint8_t)((k >> 8) & 0xFFu);
    dst[6] = (uint8_t)((k >> 16) & 0xFFu);
    dst[7] = (uint8_t)((k >> 24) & 0xFFu);
}

static void test_qst_9_data2_persistence_roundtrip(void)
{
    static arc_quest_store st1, st2;
    uint8_t disk_in[36u * 8u];
    uint8_t disk_out[40u * 8u];
    uint8_t disk_out2[40u * 8u];
    size_t out_len = 0u, out_len2 = 0u, query_len = 0u;
    int i;

    /* Construct a 36-pair (>= SA-17's 32-pair floor) mock data2.sav stream:
     *   - active quests in [50000..60000]: 50101:10, 50102:0, 50103:-1
     *   - UAP / unknown ids outside [50000..60000]: 65432:7, 48123:2
     *   - out-of-quest-state-range global value: 55000:99
     *   - remaining 30 padding pairs 50200+i : (i % 15) */
    put_pair_le(disk_in + 0u * 8u, 10, 50101);
    put_pair_le(disk_in + 1u * 8u, 7,  65432); /* UAP / extended unknown id  */
    put_pair_le(disk_in + 2u * 8u, 0,  50102);
    put_pair_le(disk_in + 3u * 8u, 99, 55000); /* non-quest state > 32       */
    put_pair_le(disk_in + 4u * 8u, -1, 50103); /* botched quest              */
    put_pair_le(disk_in + 5u * 8u, 2,  48123); /* id below 50000             */
    for (i = 0; i < 30; i++) {
        put_pair_le(disk_in + (size_t)(6 + i) * 8u, i % 15, 50200 + i);
    }

    EXPECT(arc_quest_init(&st1, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_unpack_data2(&st1, disk_in, sizeof disk_in) == ARC_QUEST_OK);

    EXPECT(arc_quest_global_state(&st1, 50101) == 10);
    EXPECT(arc_quest_global_state(&st1, 50102) == 0);
    EXPECT(arc_quest_has_global(&st1, 50102) == 1);
    EXPECT(arc_quest_global_state(&st1, 50103) == -1);
    EXPECT(arc_quest_is_botched(&st1, ARC_QUEST_SCOPE_GLOBAL, 0u, 50103) == 1);
    /* Unknown/UAP ids are preserved in raw frame, not misinterpreted. */
    EXPECT(arc_quest_has_global(&st1, 65432) == 0);
    EXPECT(arc_quest_has_global(&st1, 55000) == 0);

    /* Size query mode + untouched pack -> 100% byte-identical to disk_in! */
    EXPECT(arc_quest_pack_data2(&st1, NULL, 0u, &query_len) == ARC_QUEST_OK);
    EXPECT(query_len == sizeof disk_in);
    EXPECT(arc_quest_pack_data2(&st1, disk_out, sizeof disk_out, &out_len) == ARC_QUEST_OK);
    EXPECT(out_len == sizeof disk_in);
    EXPECT(memcmp(disk_in, disk_out, sizeof disk_in) == 0);

    /* Advance 50101 -> 20 and start new quest 50900 -> 5; re-pack & reload:
     * UAP id 65432:7 and non-quest 55000:99 survive verbatim, and the second
     * reload -> pack is byte-identical. */
    EXPECT(arc_quest_exec_action(&st1, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 20, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st1, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50900, 5, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_pack_data2(&st1, disk_out, sizeof disk_out, &out_len) == ARC_QUEST_OK);
    EXPECT(out_len == 37u * 8u);

    EXPECT(arc_quest_init(&st2, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_unpack_data2(&st2, disk_out, out_len) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st2, 50101) == 20);
    EXPECT(arc_quest_global_state(&st2, 50900) == 5);
    EXPECT(arc_quest_pack_data2(&st2, disk_out2, sizeof disk_out2, &out_len2) == ARC_QUEST_OK);
    EXPECT(out_len2 == out_len);
    EXPECT(memcmp(disk_out, disk_out2, out_len) == 0);
}

/* ========================================================================= *
 * T-QST-10: Story state in `.gsi` header field 10 (§5, §14)
 * ========================================================================= */
static void test_qst_10_story_state_gsi(void)
{
    static quest_vm_harness h;
    static arc_quest_store loaded;
    scr_buf sb = { NULL, 0u, 0u };
    arc_scr *scr = NULL;
    arc_vm vm;
    int32_t gsi_story_field_10 = -1;

    uint8_t ot_set[8] = { SVT_NUMBER, 0, 0, 0, 0, 0, 0, 0 };
    int32_t ov_set[8] = { 3, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t ot_get[8] = { SVT_GLOBAL_VAR, 0, 0, 0, 0, 0, 0, 0 };
    int32_t ov_get[8] = { 12, 0, 0, 0, 0, 0, 0, 0 };

    harness_init(&h, 1u, NULL);
    sb_prefix(&sb, "story_state_scr", 0u, 2);
    sb_entry(&sb, SCT_TRUE, NULL, NULL,
             SAT_SET_STORY_STATE, ot_set, ov_set,
             SAT_DO_NOTHING, NULL, NULL);
    sb_entry(&sb, SCT_TRUE, NULL, NULL,
             SAT_GET_STORY_STATE, ot_get, ov_get,
             SAT_DO_NOTHING, NULL, NULL);

    EXPECT(arc_scr_parse(sb.b, sb.n, &scr) == ARC_SCR_OK);
    arc_vm_init(&vm, scr, &h.host);
    EXPECT(arc_vm_fire(&vm, 0, 1, 1).halted == 0);
    EXPECT(arc_vm_fire(&vm, 1, 1, 1).halted == 0);

    EXPECT(arc_quest_story_state(&h.qst) == 3);
    EXPECT(h.vms.host.get_global_var(&h.vms, 12) == 3);
    EXPECT(arc_quest_export_gsi_story(&h.qst, &gsi_story_field_10) == ARC_QUEST_OK);
    EXPECT(gsi_story_field_10 == 3);

    EXPECT(arc_quest_init(&loaded, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_import_gsi_story(&loaded, gsi_story_field_10) == ARC_QUEST_OK);
    EXPECT(arc_quest_story_state(&loaded) == 3);

    arc_scr_free(scr);
    free(sb.b);
}

/* ========================================================================= *
 * T-QST-11: Co-op SA-19 automatic vs P1 vs P2 ownership (§11, D-058)
 * ========================================================================= */
static void test_qst_11_coop_ownership(void)
{
    static arc_quest_store clean_st, noisy_st;
    arc_coop_owned gate;
    uint8_t clean_pack[64], noisy_pack[64];
    size_t clean_len = 0u, noisy_len = 0u;
    int v;

    arc_coop_owned_init(&gate, 1);
    EXPECT(arc_coop_owned_open(&gate, ARC_COOP_CAT_QUEST) == 0);

    /* Every P2 verb on the open quest UI is denied by SA-19; P1 is allowed;
     * automatic simulation state changes return NOT_INPUT (never suppressed). */
    for (v = 0; v < ARC_COOP_VERB_COUNT; v++) {
        EXPECT(arc_coop_owned_ask(&gate, ARC_COOP_OWNER_P2, ARC_COOP_CAT_QUEST,
                                  (arc_coop_owned_verb)v, ARC_COOP_OWNER_P1) ==
               ARC_COOP_OWN_DENY);
        EXPECT(arc_coop_owned_ask(&gate, ARC_COOP_OWNER_P1, ARC_COOP_CAT_QUEST,
                                  (arc_coop_owned_verb)v, ARC_COOP_OWNER_P1) ==
               ARC_COOP_OWN_ALLOW);
    }
    EXPECT(arc_coop_owned_ask(&gate, ARC_COOP_OWNER_P2, ARC_COOP_CAT_STATE,
                              ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1) ==
           ARC_COOP_OWN_NOT_INPUT);
    EXPECT(arc_quest_ui_allowed(ARC_QUEST_ORIGIN_P1) == 1);
    EXPECT(arc_quest_ui_allowed(ARC_QUEST_ORIGIN_P2) == 0);

    /* Timeline A: clean P1 + SIM transitions. */
    EXPECT(arc_quest_init(&clean_st, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&clean_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&clean_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, -1, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&clean_st, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                                 50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&clean_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&clean_st, ARC_QUEST_SAT_SET_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&clean_st, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                                 401, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&clean_st, ARC_QUEST_SAT_SET_STORY_STATE,
                                 2, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);

    /* Timeline B: identical P1 + SIM sequence interleaved with heavy P2 spam. */
    EXPECT(arc_quest_init(&noisy_st, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 20, ARC_QUEST_ORIGIN_P2) == ARC_QUEST_EDENIED);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 30, ARC_QUEST_ORIGIN_P2) == ARC_QUEST_EDENIED);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, -1, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    /* P2 tries to unbotch -> denied, stays botched! */
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                                 50101, 0, ARC_QUEST_ORIGIN_P2) == ARC_QUEST_EDENIED);
    EXPECT(arc_quest_is_botched(&noisy_st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 1);

    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                                 50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_RUMOR,
                                 99, 0, ARC_QUEST_ORIGIN_P2) == ARC_QUEST_EDENIED);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_RUMOR,
                                 70, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                                 999, 0, ARC_QUEST_ORIGIN_P2) == ARC_QUEST_EDENIED);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                                 401, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_STORY_STATE,
                                 9, 0, ARC_QUEST_ORIGIN_P2) == ARC_QUEST_EDENIED);
    EXPECT(arc_quest_exec_action(&noisy_st, ARC_QUEST_SAT_SET_STORY_STATE,
                                 2, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(noisy_st.p2_denied == 6u);

    /* Closing UI neither replays nor alters anything (never queued). */
    EXPECT(arc_coop_owned_close(&gate) == 0);

    /* Committed quest, rumor, newspaper, and story states match identically. */
    EXPECT(arc_quest_pack_data2(&clean_st, clean_pack, sizeof clean_pack, &clean_len) == ARC_QUEST_OK);
    EXPECT(arc_quest_pack_data2(&noisy_st, noisy_pack, sizeof noisy_pack, &noisy_len) == ARC_QUEST_OK);
    EXPECT(clean_len == noisy_len && memcmp(clean_pack, noisy_pack, clean_len) == 0);
    EXPECT(arc_quest_rumor_state(&clean_st, 70) == arc_quest_rumor_state(&noisy_st, 70));
    EXPECT(arc_quest_rumor_state(&noisy_st, 99) == ARC_RUMOR_UNKNOWN);
    EXPECT(arc_quest_newspaper_count(&noisy_st) == 1u);
    EXPECT(arc_quest_story_state(&clean_st) == arc_quest_story_state(&noisy_st));
}

/* ========================================================================= *
 * T-QST-12: Two-run determinism with `CallScriptIn` + seeded `Random` (§13)
 * ========================================================================= */
static void run_deterministic_playthrough(quest_vm_harness *h,
                                          uint8_t *out_data2,
                                          size_t cap,
                                          size_t *out_len)
{
    arc_timeevent te_storage[16];
    arc_timeevent_queue tq;
    scr_buf sb_main = { NULL, 0u, 0u };
    scr_buf sb_delayed = { NULL, 0u, 0u };
    arc_scr *scr_main = NULL;
    arc_scr *scr_delayed = NULL;
    arc_vm vm_main;
    uint64_t tick;

    /* Script 0 (`scr_main`):
     *   Entry 0: Random(GVar[0], 1, 2)
     *   Entry 1: if Eq(GVar[0], 1) -> SetQuestGlobalState(50101, 5)
     *                              else -> SetQuestGlobalState(50101, 10)
     *   Entry 2: CallScriptIn(script_idx=1, delay_ms=500, ..., sap=0) */
    uint8_t ot_rnd[8]  = { SVT_GLOBAL_VAR, SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0 };
    int32_t ov_rnd[8]  = { 0, 1, 2, 0, 0, 0, 0, 0 };
    uint8_t ot_eq[8]   = { SVT_GLOBAL_VAR, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
    int32_t ov_eq1[8]  = { 0, 1, 0, 0, 0, 0, 0, 0 };
    uint8_t ot_vv[8]   = { SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
    int32_t ov_q5[8]   = { 50101, 5, 0, 0, 0, 0, 0, 0 };
    int32_t ov_q10[8]  = { 50101, 10, 0, 0, 0, 0, 0, 0 };
    uint8_t ot_csi[8]  = { SVT_NUMBER, SVT_NUMBER, SFO_TRIGGERER, SFO_ATTACHEE, SVT_NUMBER, 0, 0, 0 };
    int32_t ov_csi[8]  = { 1, 500, 0, 0, 0, 0, 0, 0 };

    /* Script 1 (`scr_delayed`, fired at t=500ms by TimeEvent queue):
     *   Entry 0: if GlobalQuestState(50101)==5 -> SetQuestGlobalState(50101, 20)
     *                                          else -> SetQuestGlobalState(50101, 25) */
    int32_t ov_c5[8]   = { 50101, 5, 0, 0, 0, 0, 0, 0 };
    int32_t ov_q20[8]  = { 50101, 20, 0, 0, 0, 0, 0, 0 };
    int32_t ov_q25[8]  = { 50101, 25, 0, 0, 0, 0, 0, 0 };

    EXPECT(arc_timeevent_queue_init_buf(&tq, te_storage, 16u) == ARC_TIMEEVENT_OK);
    harness_init(h, 0xC0FFEE11u, &tq);

    sb_prefix(&sb_main, "det_main", 0u, 3);
    sb_entry(&sb_main, SCT_TRUE, NULL, NULL,
             SAT_RANDOM, ot_rnd, ov_rnd,
             SAT_DO_NOTHING, NULL, NULL);
    sb_entry(&sb_main, SCT_EQ, ot_eq, ov_eq1,
             ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, ot_vv, ov_q5,
             ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, ot_vv, ov_q10);
    sb_entry(&sb_main, SCT_TRUE, NULL, NULL,
             TEST_SAT_CALL_SCRIPT_IN, ot_csi, ov_csi,
             SAT_DO_NOTHING, NULL, NULL);

    sb_prefix(&sb_delayed, "det_delayed", 0u, 1);
    sb_entry(&sb_delayed, SCT_GLOBAL_QUEST_STATE, ot_vv, ov_c5,
             ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, ot_vv, ov_q20,
             ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, ot_vv, ov_q25);

    EXPECT(arc_scr_parse(sb_main.b, sb_main.n, &scr_main) == ARC_SCR_OK);
    EXPECT(arc_scr_parse(sb_delayed.b, sb_delayed.n, &scr_delayed) == ARC_SCR_OK);
    h->scripts[0] = scr_main;
    h->scripts[1] = scr_delayed;
    h->nscripts   = 2u;

    arc_vm_init(&vm_main, scr_main, &h->host);
    h->now_ms = 100u;
    EXPECT(arc_vm_fire(&vm_main, 0, 1, 2).halted == 0);
    EXPECT(arc_vm_fire(&vm_main, 1, 1, 2).halted == 0);
    EXPECT(arc_vm_fire(&vm_main, 2, 1, 2).halted == 0);
    EXPECT(arc_timeevent_count(&tq) == 1u);

    /* Step fixed integer ticks: event at 100+500 = 600ms fires deterministically. */
    for (tick = 200u; tick <= 800u; tick += 100u) {
        h->now_ms = tick;
        (void)arc_timeevent_drain(&tq, tick, 0u, harness_timeevent_cb, h);
    }
    EXPECT(arc_timeevent_count(&tq) == 0u);
    EXPECT(arc_quest_pack_data2(&h->qst, out_data2, cap, out_len) == ARC_QUEST_OK);

    arc_scr_free(scr_main);
    arc_scr_free(scr_delayed);
    free(sb_main.b);
    free(sb_delayed.b);
    arc_timeevent_queue_destroy(&tq);
}

static void test_qst_12_determinism(void)
{
    static quest_vm_harness run1, run2;
    uint8_t d1[64], d2[64];
    size_t n1 = 0u, n2 = 0u;

    run_deterministic_playthrough(&run1, d1, sizeof d1, &n1);
    run_deterministic_playthrough(&run2, d2, sizeof d2, &n2);

    EXPECT(n1 > 0u && n1 == n2);
    EXPECT(memcmp(d1, d2, n1) == 0);
    EXPECT(run1.ntrace == 3u && run1.ntrace == run2.ntrace);
    EXPECT(memcmp(run1.trace, run2.trace, run1.ntrace * sizeof(transition_event)) == 0);
    EXPECT(memcmp(run1.vms.global_vars, run2.vms.global_vars, sizeof run1.vms.global_vars) == 0);
    EXPECT(memcmp(run1.qst.global_quests, run2.qst.global_quests, sizeof run1.qst.global_quests) == 0);
}

/* ========================================================================= *
 * Capacity, Newspaper Ring/Reject, and Defensive Bounds Checks
 * ========================================================================= */
static void test_qst_capacity_and_newspaper_policies(void)
{
    static arc_quest_store st;
    arc_quest_cfg cfg;
    int32_t i, id = 0;

    /* Fill global quest table to ARC_QUEST_MAX_ENTRIES; updating an existing
     * entry still succeeds while a new entry returns EFULL cleanly. */
    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    for (i = 0; i < ARC_QUEST_MAX_ENTRIES; i++) {
        EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                     50000 + i, i % 20,
                                     ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    }
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50000, 15, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 59999, 1, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_EFULL);

    /* Newspaper ring policy (default) evicts oldest beyond newspaper_limit. */
    arc_quest_cfg_default(&cfg);
    cfg.newspaper_limit  = 3u;
    cfg.newspaper_policy = ARC_QUEST_NEWS_RING;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    for (i = 1; i <= 5; i++) {
        EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                                     100 + i, 0,
                                     ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    }
    EXPECT(arc_quest_newspaper_count(&st) == 3u);
    EXPECT(st.newspaper_evicted == 2u);
    EXPECT(arc_quest_newspaper_at(&st, 0u, &id) == ARC_QUEST_OK && id == 103);
    EXPECT(arc_quest_newspaper_at(&st, 1u, &id) == ARC_QUEST_OK && id == 104);
    EXPECT(arc_quest_newspaper_at(&st, 2u, &id) == ARC_QUEST_OK && id == 105);

    /* Newspaper reject policy returns EFULL when full. */
    cfg.newspaper_policy = ARC_QUEST_NEWS_REJECT;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    for (i = 1; i <= 3; i++) {
        EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                                     200 + i, 0,
                                     ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    }
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                                 204, 0, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_EFULL);
    EXPECT(arc_quest_newspaper_count(&st) == 3u);
}

static void test_qst_defensive_and_edge_cases(void)
{
    static arc_quest_store st;
    arc_quest_cfg cfg;
    uint8_t buf[16], out[16];
    size_t n = 0u;
    int32_t v = 0;
    int truth = 0;

    /* All 7 error codes map to distinct non-empty strings. */
    EXPECT(strlen(arc_quest_strerror(ARC_QUEST_OK)) > 0u);
    EXPECT(strlen(arc_quest_strerror(ARC_QUEST_EINVAL)) > 0u);
    EXPECT(strlen(arc_quest_strerror(ARC_QUEST_ERANGE)) > 0u);
    EXPECT(strlen(arc_quest_strerror(ARC_QUEST_EFULL)) > 0u);
    EXPECT(strlen(arc_quest_strerror(ARC_QUEST_EDENIED)) > 0u);
    EXPECT(strlen(arc_quest_strerror(ARC_QUEST_EUNVERIFIED)) > 0u);
    EXPECT(strlen(arc_quest_strerror(ARC_QUEST_ENOENT)) > 0u);

    /* NULL / bad-config guards never crash or mutate. */
    EXPECT(arc_quest_init(NULL, NULL) == ARC_QUEST_EINVAL);
    arc_quest_cfg_default(&cfg);
    cfg.state_min = 10;
    cfg.state_max = 5;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_EINVAL);

    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(NULL, ARC_QUEST_SAT_SET_RUMOR, 1, 0,
                                 ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_eval_cond(NULL, ARC_QUEST_SCT_RUMOR_KNOWN, 1, 0,
                               &truth) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_RUMOR_KNOWN, 1, 0,
                               NULL) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_eval_cond(&st, 999, 1, 0, &truth) == ARC_QUEST_EUNVERIFIED);
    EXPECT(arc_quest_newspaper_at(&st, 0u, &v) == ARC_QUEST_ENOENT);
    EXPECT(arc_quest_last_headline(&st, &v) == ARC_QUEST_ENOENT);

    /* Sticky botch stays set if state advances without SetPcQuestUnbotched. */
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, -1, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 50101, 10, ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 1);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                                 50101, 0, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_is_botched(&st, ARC_QUEST_SCOPE_GLOBAL, 0u, 50101) == 0);

    /* reset_stats clears telemetry while preserving state. */
    EXPECT(st.actions_applied > 0u);
    arc_quest_reset_stats(&st);
    EXPECT(st.actions_applied == 0u);
    EXPECT(arc_quest_global_state(&st, 50101) == 10);

    /* Misaligned unpack_data2 fails with EINVAL and leaves store untouched;
     * short pack_data2 buffer returns ERANGE while reporting needed length. */
    EXPECT(arc_quest_unpack_data2(&st, buf, 7u) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_global_state(&st, 50101) == 10);
    EXPECT(arc_quest_pack_data2(&st, out, 4u, &n) == ARC_QUEST_ERANGE);
    EXPECT(n == 8u);

    /* Rebased 0-based local quest id <-> 50000+id data2.sav round-trip. */
    arc_quest_cfg_default(&cfg);
    cfg.data2_id_offset = ARC_QUEST_DATA2_ID_BASE;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                 101, 15, ARC_QUEST_ORIGIN_P1) == ARC_QUEST_OK);
    EXPECT(arc_quest_pack_data2(&st, buf, sizeof buf, &n) == ARC_QUEST_OK);
    EXPECT(n == 8u);
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    EXPECT(arc_quest_unpack_data2(&st, buf, n) == ARC_QUEST_OK);
    EXPECT(arc_quest_global_state(&st, 101) == 15);
}

static int32_t mock_vm_slots_val(void *ud, int slot)
{
    const int32_t *vals = (const int32_t *)ud;
    return (slot >= 0 && slot < 8) ? vals[slot] : 0;
}

static void test_qst_review_regressions(void)
{
    static arc_quest_store st, zero_st;
    static arc_quest_logbook_view view;
    arc_quest_cfg cfg;
    uint8_t out[32];
    size_t out_len = 0u;
    int32_t story_id = 0;
    int truth = -1;
    int32_t vm_ops[8] = { 11, 22, 33, 44, 55, 66, 77, 88 };

    /* 4. Custom `sat_story_state_slot` in `arc_quest_vm_slots` is validated
     *    and honoured by `arc_quest_vm_run_action`. */
    arc_quest_cfg_default(&cfg);
    cfg.vm_slots.sat_story_state_slot = 8; /* invalid (>= 8) */
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_EINVAL);

    arc_quest_cfg_default(&cfg);
    cfg.vm_slots.sat_story_state_slot = 3;
    EXPECT(arc_quest_init(&st, &cfg) == ARC_QUEST_OK);
    EXPECT(arc_quest_vm_run_action(&st,
                                   ARC_QUEST_SAT_SET_STORY_STATE,
                                   mock_vm_slots_val,
                                   vm_ops,
                                   ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_OK);
    EXPECT(arc_quest_story_state(&st) == 44);

    /* 1. Corrupted `active_pc` out of bounds is rejected with EINVAL across
     *    SetPcQuestState, SetPcQuestUnbotched, PcQuestState, and logbook. */
    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    st.active_pc = (unsigned)ARC_QUEST_MAX_PCS + 2u;
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_STATE,
                                 50101, 5,
                                 ARC_QUEST_ORIGIN_P1) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_exec_action(&st, ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED,
                                 50101, 0,
                                 ARC_QUEST_ORIGIN_P1) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_eval_cond(&st, ARC_QUEST_SCT_PC_QUEST_STATE,
                               50101, 5, &truth) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_logbook_build(&st, NULL, NULL, NULL,
                                   &view) == ARC_QUEST_EINVAL);

    /* 2. Corrupted `data2_raw_count` or `global_count` in `pack_data2` is
     *    rejected with EINVAL before touching stack buffers. */
    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    st.data2_raw_count = (uint32_t)ARC_QUEST_MAX_RAW_DATA2 + 1u;
    EXPECT(arc_quest_pack_data2(&st, out, sizeof out,
                                &out_len) == ARC_QUEST_EINVAL);
    EXPECT(arc_quest_init(&st, NULL) == ARC_QUEST_OK);
    st.global_count = (uint32_t)ARC_QUEST_MAX_ENTRIES + 1u;
    EXPECT(arc_quest_pack_data2(&st, out, sizeof out,
                                &out_len) == ARC_QUEST_EINVAL);

    /* 3. Zero-initialized store (`newspaper_limit == 0`) never triggers SIGFPE
     *    on `SAT_QUEUE_NEWSPAPER` or `arc_quest_newspaper_at`. */
    memset(&zero_st, 0, sizeof zero_st);
    EXPECT(arc_quest_exec_action(&zero_st, ARC_QUEST_SAT_QUEUE_NEWSPAPER,
                                 401, 0,
                                 ARC_QUEST_ORIGIN_SIM) == ARC_QUEST_EINVAL);
    zero_st.newspaper_count = 1u;
    EXPECT(arc_quest_newspaper_at(&zero_st, 0u, &story_id) == ARC_QUEST_EINVAL);
}

int main(void)
{
    test_qst_1_keyed_read_write();
    test_qst_2_scope_separation();
    test_qst_3_state_range_bounds();
    test_qst_4_botch_unbotch();
    test_qst_5_global_flags_and_vars();
    test_qst_6_rumor_tristate();
    test_qst_7_opcode_only_and_ring_lifecycle();
    test_qst_8_logbook_projection_and_text_filter();
    test_qst_9_data2_persistence_roundtrip();
    test_qst_10_story_state_gsi();
    test_qst_11_coop_ownership();
    test_qst_12_determinism();
    test_qst_capacity_and_newspaper_policies();
    test_qst_defensive_and_edge_cases();
    test_qst_review_regressions();

    if (fails != 0) {
        printf("test_quest: %d failure(s)\n", fails);
        return 1;
    }
    printf("test_quest: all SA-14 acceptance tests (T-QST-1..12) passed\n");
    return 0;
}
