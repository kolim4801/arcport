/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-065(d)-host tests: the concrete SA-06 §6 / SA-14 variable-scope host
 * layer (arc_vmstate) driving the UNCHANGED headless VM (D-054). Every
 * script byte here is invented — no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script/scr.h"
#include "script/vm.h"
#include "script/vmstate.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- byte-buffer builder (same shape as tests/test_scrvfs.c) --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }

static void put_prefix(buf *x, const char *desc, uint32_t flags, int32_t num)
{
    bu32(x, 0);                                   /* hdr_flags   */
    bu32(x, 0);                                   /* hdr_counters*/
    uint8_t d[40] = {0};
    size_t dl = strlen(desc); if (dl > 40) { dl = 40; }
    memcpy(d, desc, dl);
    bput(x, d, 40);                               /* description */
    bu32(x, flags);                               /* flags       */
    bi32(x, num);                                 /* num_entries */
    bi32(x, num);                                 /* max_entries */
    bi32(x, 0);                                   /* ptr         */
}
static void put_op44(buf *x, int32_t type, const uint8_t ot[8], const int32_t ov[8])
{
    bi32(x, type);
    for (int j = 0; j < 8; j++) { bu8(x, ot ? ot[j] : 0); }
    for (int j = 0; j < 8; j++) { bi32(x, ov ? ov[j] : 0); }
}
/* Entry with BOTH cond and then-action operands (test_scrvfs's put_entry has
 * condition operands only as zero bytes). */
static void put_entry2(buf *x, int32_t ct, const uint8_t *cot, const int32_t *cov,
                       int32_t tt, const uint8_t *tot, const int32_t *tov,
                       int32_t et)
{
    put_op44(x, ct, cot, cov);                    /* condition   */
    put_op44(x, tt, tot, tov);                    /* then-action */
    put_op44(x, et, NULL, NULL);                  /* else-action */
}

/* --- t1: init + host wiring ------------------------------------------------ */
static void dummy_dialog(void *u, int32_t a, int32_t b, int32_t c, int32_t d)
{ (void)u; (void)a; (void)b; (void)c; (void)d; }

static void t_init_host(void)
{
    static arc_vmstate st;
    arc_vmstate_init(&st, 1);
    const arc_vm_host *h = arc_vmstate_host(&st);
    EXPECT(h != NULL);
    EXPECT(h->user == &st);
    EXPECT(h->get_global_var && h->set_global_var);
    EXPECT(h->get_global_flag && h->set_global_flag);
    EXPECT(h->get_local_var && h->set_local_var);
    EXPECT(h->get_counter && h->set_counter);
    EXPECT(h->get_local_flag && h->set_local_flag);
    EXPECT(h->get_pc_var && h->set_pc_var && h->get_pc_flag && h->set_pc_flag);
    EXPECT(h->get_story_state && h->set_story_state);
    EXPECT(h->resolve_focus && h->random);
    /* Effect bridges stay NULL for composition (dialog = the B-065d bridge). */
    EXPECT(h->dialog_start == NULL && h->float_line == NULL && h->print_line == NULL);
    EXPECT(h->eval_condition == NULL && h->run_action == NULL);
    EXPECT(h->operand_signature == NULL);
    EXPECT(st.story_state == 0 && st.begins == 0 && st.gets == 0 && st.sets == 0);
    /* fill_host composes the same callbacks into a foreign struct. */
    arc_vm_host other;
    memset(&other, 0, sizeof other);
    other.dialog_start = dummy_dialog;            /* keep foreign fields       */
    arc_vmstate_fill_host(&other, &st);
    EXPECT(other.user == &st && other.get_counter != NULL);
    EXPECT(other.dialog_start == dummy_dialog);   /* untouched                 */
}

/* --- t2: global scope + OOB ------------------------------------------------ */
static void t_global(void)
{
    static arc_vmstate st;
    arc_vmstate_init(&st, 7);
    const arc_vm_host *h = arc_vmstate_host(&st);

    h->set_global_var(st.host.user, 10, 41);
    EXPECT(h->get_global_var(st.host.user, 10) == 41);
    h->set_global_flag(st.host.user, 77, 1);
    EXPECT(h->get_global_flag(st.host.user, 77) == 1);
    h->set_global_flag(st.host.user, 77, 0);
    EXPECT(h->get_global_flag(st.host.user, 77) == 0);
    EXPECT(st.oob == 0);

    /* Out of bounds: read 0 / write dropped, counted as data facts. */
    EXPECT(h->get_global_var(st.host.user, ARC_VMSTATE_GLOBAL_VARS) == 0);
    h->set_global_var(st.host.user, -1, 5);
    EXPECT(h->get_global_var(st.host.user, 10) == 41);   /* untouched          */
    EXPECT(h->get_global_flag(st.host.user, ARC_VMSTATE_GLOBAL_FLAGS) == 0);
    h->set_global_flag(st.host.user, ARC_VMSTATE_GLOBAL_FLAGS, 1);
    EXPECT(st.oob == 4);

    /* Story state roundtrip. */
    h->set_story_state(st.host.user, 3);
    EXPECT(h->get_story_state(st.host.user) == 3);

    /* NULL store: pure mock, never crashes. */
    EXPECT(h->get_global_var(NULL, 10) == 0);
    h->set_global_var(NULL, 10, 5);
    h->set_global_flag(NULL, 3, 1);
}

/* --- t3: local scope per (attachee, sap) + FIFO recycle -------------------- */
static void t_local(void)
{
    static arc_vmstate st;
    arc_vmstate_init(&st, 7);
    const arc_vm_host *h = arc_vmstate_host(&st);

    /* No fire context yet: reads 0, counted as ctx misses. */
    EXPECT(h->get_counter(st.host.user, 0) == 0);
    h->set_counter(st.host.user, 0, 9);            /* dropped                  */
    EXPECT(st.ctx_misses == 2);

    arc_vmstate_begin(&st, 9, SAP_USE);
    h->set_counter(st.host.user, 3, 41);
    h->set_local_var(st.host.user, 5, -7);
    h->set_local_flag(st.host.user, 9, 1);
    arc_vmstate_inst *in = arc_vmstate_instance(&st, 9, SAP_USE);
    EXPECT(in != NULL);
    EXPECT(in->counters[3] == 41 && in->local_vars[5] == -7);
    EXPECT(h->get_local_flag(st.host.user, 9) == 1);

    /* Same attachee, different attachment point: isolated scope (§7.2). */
    arc_vmstate_begin(&st, 9, SAP_DESTROY);
    EXPECT(h->get_counter(st.host.user, 3) == 0);
    h->set_counter(st.host.user, 3, 1);
    in = arc_vmstate_instance(&st, 9, SAP_USE);
    EXPECT(in != NULL && in->counters[3] == 41);   /* untouched                */

    /* Re-begin keeps state; another attachee is separate. */
    arc_vmstate_begin(&st, 9, SAP_USE);
    EXPECT(h->get_counter(st.host.user, 3) == 41);
    arc_vmstate_begin(&st, 10, SAP_USE);
    EXPECT(h->get_counter(st.host.user, 3) == 0);

    /* FIFO recycle: overflow the bounded table deterministically. */
    for (int i = 0; i < ARC_VMSTATE_INSTANCES + 4; i++) {
        arc_vmstate_begin(&st, 100 + i, SAP_HEARTBEAT);
        h->set_counter(st.host.user, 0, 100 + i);
    }
    EXPECT(st.inst_recycled == 7);                /* deterministic FIFO trace */
    EXPECT(arc_vmstate_instance(&st, 9, SAP_USE) == NULL);   /* oldest gone   */
    EXPECT(arc_vmstate_instance(&st, 100, SAP_HEARTBEAT) == NULL);
    in = arc_vmstate_instance(&st, 100 + ARC_VMSTATE_INSTANCES + 3,
                              SAP_HEARTBEAT);
    EXPECT(in != NULL && in->counters[0] == 100 + ARC_VMSTATE_INSTANCES + 3);
}

/* --- t4: PC scope (active slot) + focus resolution -------------------------- */
static void t_pc_focus(void)
{
    static arc_vmstate st;
    arc_vmstate_init(&st, 7);
    const arc_vm_host *h = arc_vmstate_host(&st);

    arc_vmstate_set_pc(&st, 0, 100);
    arc_vmstate_set_pc(&st, 1, 200);
    EXPECT(arc_vmstate_host(&st) == &st.host);

    h->set_pc_var(st.host.user, 3, 9);
    h->set_pc_flag(st.host.user, 4, 1);
    arc_vmstate_set_active_pc(&st, 1);
    EXPECT(h->get_pc_var(st.host.user, 3) == 0);   /* slot 1 independent       */
    h->set_pc_var(st.host.user, 3, 11);
    arc_vmstate_set_active_pc(&st, 0);
    EXPECT(h->get_pc_var(st.host.user, 3) == 9);
    EXPECT(h->get_pc_flag(st.host.user, 4) == 1);
    arc_vmstate_set_active_pc(&st, 1);
    EXPECT(h->get_pc_var(st.host.user, 3) == 11);

    /* Focus: firm subset resolves; set selectors stay unresolved (B-065c). */
    EXPECT(h->resolve_focus(st.host.user, SFO_TRIGGERER, 7, 9) == 7);
    EXPECT(h->resolve_focus(st.host.user, SFO_ATTACHEE, 7, 9) == 9);
    EXPECT(h->resolve_focus(st.host.user, SFO_PLAYER, 7, 9) == 200);   /* slot 1 */
    arc_vmstate_set_active_pc(&st, 0);
    EXPECT(h->resolve_focus(st.host.user, SFO_PLAYER, 7, 9) == 100);
    arc_vmstate_begin(&st, 5, SAP_USE);
    arc_vmstate_inst *in = arc_vmstate_instance(&st, 5, SAP_USE);
    EXPECT(in != NULL);
    in->local_obj = 55;
    in->extra_obj = 66;
    EXPECT(h->resolve_focus(st.host.user, SFO_LOCAL_OBJECT, 7, 5) == 55);
    EXPECT(h->resolve_focus(st.host.user, SFO_EXTRA_OBJECT, 7, 5) == 66);
    uint64_t miss0 = st.focus_misses;
    EXPECT(h->resolve_focus(st.host.user, SFO_EVERY_FOLLOWER, 7, 5) == 0);
    EXPECT(h->resolve_focus(st.host.user, 99, 7, 5) == 0);
    EXPECT(st.focus_misses == miss0 + 2);
    EXPECT(st.focus_hits == 6);
}

/* --- t5: seeded PRNG (Random 37) -------------------------------------------- */
static void t_random(void)
{
    static arc_vmstate a, b;
    arc_vmstate_init(&a, 1234);
    arc_vmstate_init(&b, 1234);
    int32_t sa[8], sb[8];
    int same_seq = 1;
    for (int i = 0; i < 8; i++) {
        sa[i] = a.host.random(&a, -5, 5);
        sb[i] = b.host.random(&b, -5, 5);
        if (sa[i] != sb[i]) { same_seq = 0; }
        if (sa[i] < -5 || sa[i] > 5) { EXPECT(0); }
    }
    EXPECT(same_seq == 1);                        /* same seed -> same stream  */

    arc_vmstate_init(&b, 99);
    int differs = 0;
    for (int i = 0; i < 8; i++) {
        if (b.host.random(&b, -5, 5) != sa[i]) { differs = 1; }
    }
    EXPECT(differs == 1);                         /* other seed -> other stream*/

    arc_vmstate_init(&a, 5);
    EXPECT(a.host.random(&a, 4, 4) == 4);         /* inclusive, lo == hi       */
    int32_t r = a.host.random(&a, 10, 2);         /* swapped range            */
    EXPECT(r >= 2 && r <= 10);
    EXPECT(a.rng_draws == 2);
    EXPECT(a.host.random(NULL, 1, 2) == 1);       /* NULL store mock          */
}

/* --- t6: end-to-end — the UNCHANGED VM over the concrete state layer -------- */
static void t_vm_end_to_end(void)
{
    /* Invented 8-entry script (entries indexed by attachment point, §7.1).
     * DEST/value slots carry (tag, index-or-literal) pairs: slot 0 of an
     * arithmetic action is the DESTINATION scope+index, slot 1 the SOURCE. */
    buf x = {0};
    put_prefix(&x, "vmstate", 0, 8);

    uint8_t gvar2_n41[8] = { SVT_GLOBAL_VAR, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
    uint8_t dest_gv[8]   = { SVT_GLOBAL_VAR, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
    uint8_t dest_ctr1[8] = { SVT_COUNTER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
    uint8_t dest_ctr0[8] = { SVT_COUNTER, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t idx_tag[8]  = { SVT_NUMBER, 0, 0, 0, 0, 0, 0, 0 };
    int32_t cmp_2_41[8] = { 2, 41, 0, 0, 0, 0, 0, 0 };
    int32_t asn_2_41[8] = { 2, 41, 0, 0, 0, 0, 0, 0 };
    int32_t add_2_7[8]  = { 2, 7, 0, 0, 0, 0, 0, 0 };
    int32_t asn_1_m3[8] = { 1, -3, 0, 0, 0, 0, 0, 0 };
    int32_t gf5[8]      = { 5, 0, 0, 0, 0, 0, 0, 0 };
    int32_t lf3[8]      = { 3, 0, 0, 0, 0, 0, 0, 0 };

    put_entry2(&x, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING);
    put_entry2(&x, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, dest_gv, asn_2_41, SAT_DO_NOTHING);
    put_entry2(&x, SCT_EQ, gvar2_n41, cmp_2_41, SAT_ADD, dest_gv, add_2_7, SAT_DO_NOTHING);
    put_entry2(&x, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING);
    put_entry2(&x, SCT_TRUE, NULL, NULL, SAT_GET_STORY_STATE, dest_ctr0, NULL, SAT_DO_NOTHING);
    put_entry2(&x, SCT_GLOBAL_FLAG, idx_tag, gf5, SAT_SET_LOCAL_FLAG, idx_tag, lf3, SAT_DO_NOTHING);
    put_entry2(&x, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING);
    put_entry2(&x, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, dest_ctr1, asn_1_m3, SAT_DO_NOTHING);

    arc_scr *scr = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &scr) == ARC_SCR_OK);
    free(x.b);
    if (!scr) { return; }

    static arc_vmstate st;
    arc_vmstate_init(&st, 42);
    const arc_vm_host *h = arc_vmstate_host(&st);
    arc_vm vm;
    arc_vm_init(&vm, scr, h);
    arc_vm_result r;

    /* [1] Use: global var set through the state layer. */
    arc_vmstate_begin(&st, 9, SAP_USE);
    r = arc_vm_fire(&vm, SAP_USE, 7, 9);
    EXPECT(r.fired == 1 && r.halted == 0);
    EXPECT(st.global_vars[2] == 41);

    /* [2] Destroy: EQ sees the value [1] wrote; ADD accumulates. */
    arc_vmstate_begin(&st, 9, SAP_DESTROY);
    r = arc_vm_fire(&vm, SAP_DESTROY, 7, 9);
    EXPECT(r.fired == 1 && r.halted == 0);
    EXPECT(st.global_vars[2] == 48);

    /* Cond GlobalFlag(5) is FALSE first -> else; after the engine sets the
     * flag, the SAME fire takes the then-branch and sets the attachment-local
     * flag: state carries across fires through the store. */
    arc_vmstate_begin(&st, 9, SAP_DROP);
    r = arc_vm_fire(&vm, SAP_DROP, 7, 9);
    EXPECT(r.fired == 1 && r.halted == 0);
    arc_vmstate_inst *in = arc_vmstate_instance(&st, 9, SAP_DROP);
    EXPECT(in != NULL && (in->local_flags[0] & (1u << 3)) == 0);
    h->set_global_flag(st.host.user, 5, 1);
    arc_vmstate_begin(&st, 9, SAP_DROP);
    r = arc_vm_fire(&vm, SAP_DROP, 7, 9);
    EXPECT(r.fired == 1 && r.halted == 0);
    in = arc_vmstate_instance(&st, 9, SAP_DROP);
    EXPECT(in != NULL && (in->local_flags[0] & (1u << 3)) != 0);

    /* [7] Hit: counter write into the (9, Hit) attachment scope. */
    arc_vmstate_begin(&st, 9, SAP_HIT);
    r = arc_vm_fire(&vm, SAP_HIT, 7, 9);
    EXPECT(r.fired == 1 && r.halted == 0);
    in = arc_vmstate_instance(&st, 9, SAP_HIT);
    EXPECT(in != NULL && in->counters[1] == -3);

    /* [4] Get: GetStoryState reads the store into counter[0]. */
    h->set_story_state(st.host.user, 77);
    arc_vmstate_begin(&st, 9, SAP_GET);
    r = arc_vm_fire(&vm, SAP_GET, 7, 9);
    EXPECT(r.fired == 1 && r.halted == 0);
    in = arc_vmstate_instance(&st, 9, SAP_GET);
    EXPECT(in != NULL && in->counters[0] == 77);

    EXPECT(vm.cond_unverified[SCT_GLOBAL_FLAG] == 0);  /* firm cond, no census */
    EXPECT(st.oob == 0);                               /* every access in range */
    arc_vmstate_reset_stats(&st);
    EXPECT(st.gets == 0 && st.begins == 0);
    EXPECT(st.global_vars[2] == 48);                   /* state survives reset */
    arc_scr_free(scr);
}

int main(void)
{
    t_init_host();
    t_global();
    t_local();
    t_pc_focus();
    t_random();
    t_vm_end_to_end();
    if (fails) { printf("vmstate: %d FAIL\n", fails); return 1; }
    printf("vmstate: OK\n");
    return 0;
}
