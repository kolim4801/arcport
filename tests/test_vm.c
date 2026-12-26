/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR VM tests: fire synthetic scripts through a mock host (SA-06 §13), incl.
 * the §12 door-trap behaviour, firm opcodes, Goto + bounded step cap, and the
 * UNVERIFIED / unknown-opcode census paths. No game data (LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script/scr.h"
#include "script/vm.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- byte-buffer builder (shared shape with test_scr.c) --- */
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
    uint8_t d[40] = {0};
    size_t dl = desc ? strlen(desc) : 0; if (dl > 40) { dl = 40; }
    memcpy(d, desc, dl);
    bu32(x, 0); bu32(x, 0); bput(x, d, 40);
    bu32(x, flags); bi32(x, num); bi32(x, num); bi32(x, 0);
}
static void put_op44(buf *x, int32_t type, const uint8_t ot[8], const int32_t ov[8])
{
    bi32(x, type);
    for (int j = 0; j < 8; j++) { bu8(x, ot ? ot[j] : 0); }
    for (int j = 0; j < 8; j++) { bi32(x, ov ? ov[j] : 0); }
}
static void put_entry(buf *x,
                      int32_t ct, const uint8_t *cot, const int32_t *cov,
                      int32_t tt, const uint8_t *tot, const int32_t *tov,
                      int32_t et, const uint8_t *eot, const int32_t *eov)
{
    put_op44(x, ct, cot, cov);
    put_op44(x, tt, tot, tov);
    put_op44(x, et, eot, eov);
}

/* --- mock host --- */
typedef struct {
    int32_t gvar[256]; int gflag[256];
    int32_t lvar[256]; int lflag[256];
    int32_t pcvar[256]; int pcflag[256];
    int32_t counter[64];
    int32_t story;
    uint32_t rng;
    int32_t last_float_msg, last_float_obj, last_print, last_dlg, last_dlg_line;
    int float_calls, print_calls, dlg_calls, rng_calls;
    int uv_cond_calls, uv_act_calls;
    int uv_cond_result;   /* value the UNVERIFIED condition callback returns     */
} mock;

static int idx_ok(int32_t i, int n) { return i >= 0 && i < n; }

static int32_t h_get_gvar(void *u, int32_t i) { mock *m = u; return idx_ok(i, 256) ? m->gvar[i] : 0; }
static void    h_set_gvar(void *u, int32_t i, int32_t v) { mock *m = u; if (idx_ok(i, 256)) { m->gvar[i] = v; } }
static int     h_get_gflag(void *u, int32_t i) { mock *m = u; return idx_ok(i, 256) ? m->gflag[i] : 0; }
static void    h_set_gflag(void *u, int32_t i, int s) { mock *m = u; if (idx_ok(i, 256)) { m->gflag[i] = s ? 1 : 0; } }
static int32_t h_get_lvar(void *u, int32_t i) { mock *m = u; return idx_ok(i, 256) ? m->lvar[i] : 0; }
static void    h_set_lvar(void *u, int32_t i, int32_t v) { mock *m = u; if (idx_ok(i, 256)) { m->lvar[i] = v; } }
static int     h_get_lflag(void *u, int32_t i) { mock *m = u; return idx_ok(i, 256) ? m->lflag[i] : 0; }
static void    h_set_lflag(void *u, int32_t i, int s) { mock *m = u; if (idx_ok(i, 256)) { m->lflag[i] = s ? 1 : 0; } }
static int32_t h_get_counter(void *u, int32_t i) { mock *m = u; return idx_ok(i, 64) ? m->counter[i] : 0; }
static void    h_set_counter(void *u, int32_t i, int32_t v) { mock *m = u; if (idx_ok(i, 64)) { m->counter[i] = v; } }
static int32_t h_get_story(void *u) { mock *m = u; return m->story; }
static void    h_set_story(void *u, int32_t v) { mock *m = u; m->story = v; }

static void h_float(void *u, int32_t msg, int32_t obj) { mock *m = u; m->last_float_msg = msg; m->last_float_obj = obj; m->float_calls++; }
static void h_print(void *u, int32_t msg) { mock *m = u; m->last_print = msg; m->print_calls++; }
static void h_dlg(void *u, int32_t d, int32_t line, int32_t tr, int32_t at)
{ (void)tr; (void)at; mock *m = u; m->last_dlg = d; m->last_dlg_line = line; m->dlg_calls++; }
static int32_t h_random(void *u, int32_t lo, int32_t hi)
{
    mock *m = u; m->rng_calls++;
    m->rng = m->rng * 1103515245u + 12345u;
    int32_t span = hi - lo + 1;
    if (span <= 0) { return lo; }
    return lo + (int32_t)((m->rng >> 16) % (uint32_t)span);
}
static int h_eval_cond(void *u, const arc_vm_call *call, int *out)
{ (void)call; mock *m = u; m->uv_cond_calls++; *out = m->uv_cond_result; return 1; }
/* ARC-19: hosts CONFIRM unverified effects — 1 = handled (ACT_NEXT goes on),
 * 0/NULL = nobody implemented it and the VM fails closed (ACT_HALT). */
static int h_run_act(void *u, const arc_vm_call *call) { (void)call; mock *m = u; m->uv_act_calls++; return 1; }

static arc_vm_host make_host(mock *m)
{
    arc_vm_host h;
    memset(&h, 0, sizeof h);
    h.user = m;
    h.get_global_var = h_get_gvar;  h.set_global_var = h_set_gvar;
    h.get_global_flag = h_get_gflag; h.set_global_flag = h_set_gflag;
    h.get_local_var = h_get_lvar;   h.set_local_var = h_set_lvar;
    h.get_local_flag = h_get_lflag; h.set_local_flag = h_set_lflag;
    h.get_counter = h_get_counter;  h.set_counter = h_set_counter;
    h.get_story_state = h_get_story; h.set_story_state = h_set_story;
    h.float_line = h_float;  h.print_line = h_print;  h.dialog_start = h_dlg;
    h.random = h_random;
    h.eval_condition = h_eval_cond;  h.run_action = h_run_act;
    return h;
}

/* Build the §12 door trap. */
static void build_door_trap(buf *x)
{
    put_prefix(x, "door trap", SF_NONMAGICAL_TRAP | SF_AUTO_REMOVING, 2);
    put_entry(x, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
    uint8_t num_tag[8] = { SVT_NUMBER, 0 };
    int32_t two[8]  = { 2, 0 };
    int32_t hund[8] = { 100, 0 };
    put_entry(x, SCT_LOCAL_FLAG, num_tag, two,
              SAT_FLOAT_LINE, num_tag, hund,
              SAT_SET_LOCAL_FLAG, num_tag, two);
}

static void t_door_trap(void)
{
    buf x = {0}; build_door_trap(&x);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);

    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);

    /* Examine (entry 0, empty slot): nothing happens, default still runs. */
    arc_vm_result r = arc_vm_fire(&vm, SAP_EXAMINE, 42 /*triggerer*/, 7 /*attachee*/);
    EXPECT(r.fired && r.run_default && m.float_calls == 0 && m.lflag[2] == 0);

    /* Use (first time): local flag 2 clear -> else -> SetLocalFlag[2]. */
    r = arc_vm_fire(&vm, SAP_USE, 42, 7);
    EXPECT(r.fired && r.run_default && r.steps == 1);
    EXPECT(m.lflag[2] == 1 && m.float_calls == 0);

    /* Use (second time): flag now set -> then -> FloatLine(100) on attachee 7. */
    r = arc_vm_fire(&vm, SAP_USE, 42, 7);
    EXPECT(r.fired && m.float_calls == 1);
    EXPECT(m.last_float_msg == 100 && m.last_float_obj == 7);

    /* An attachment point with no entry: nothing fires, default runs. */
    r = arc_vm_fire(&vm, SAP_HEARTBEAT, 42, 7);
    EXPECT(!r.fired && r.run_default && r.steps == 0);

    arc_scr_free(s); free(x.b);
}

static void t_door_trap_no_host(void)   /* NULL host must never crash */
{
    buf x = {0}; build_door_trap(&x);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    arc_vm vm; arc_vm_init(&vm, s, NULL);
    arc_vm_result r = arc_vm_fire(&vm, SAP_USE, 1, 2);
    EXPECT(r.fired && r.run_default);   /* getters default 0 -> else branch     */
    arc_scr_free(s); free(x.b);
}

static void t_firm_opcodes(void)
{
    /* entry0: True -> then AssignNum gvar[0]=42
     * entry1: True -> then Add gvar[0] += 8   (=> 50)
     * entry2: Eq(gvar[0], 50) -> then SetGlobalFlag[5] else ReturnAndSkipDefault
     * entry3: Le(gvar[0], 49) -> then DoNothing else ReturnAndSkipDefault */
    buf x = {0};
    put_prefix(&x, "firm", 0, 4);
    uint8_t gv_num[8] = { SVT_GLOBAL_VAR, SVT_NUMBER, 0 };
    int32_t a_42[8] = { 0 /*gvar idx 0*/, 42, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, gv_num, a_42, SAT_DO_NOTHING, NULL, NULL);
    int32_t a_8[8] = { 0, 8, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ADD, gv_num, a_8, SAT_DO_NOTHING, NULL, NULL);
    int32_t eq50[8] = { 0, 50, 0 };
    int32_t gf5[8] = { 5, 0 };
    uint8_t gf_tag[8] = { SVT_NUMBER, 0 };   /* flag index literal */
    put_entry(&x, SCT_EQ, gv_num, eq50, SAT_SET_GLOBAL_FLAG, gf_tag, gf5, SAT_RETURN_AND_SKIP_DEFAULT, NULL, NULL);
    int32_t le49[8] = { 0, 49, 0 };
    put_entry(&x, SCT_LE, gv_num, le49, SAT_DO_NOTHING, NULL, NULL, SAT_RETURN_AND_SKIP_DEFAULT, NULL, NULL);

    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);

    arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(m.gvar[0] == 42);
    arc_vm_fire(&vm, 1, 0, 0);
    EXPECT(m.gvar[0] == 50);
    arc_vm_result r = arc_vm_fire(&vm, 2, 0, 0);   /* Eq true -> SetGlobalFlag 5 */
    EXPECT(m.gflag[5] == 1 && r.run_default == 1);
    r = arc_vm_fire(&vm, 3, 0, 0);                 /* Le(50,49) false -> Return/Skip */
    EXPECT(r.run_default == 0);

    arc_scr_free(s); free(x.b);
}

static void t_goto(void)
{
    /* entry0: True -> Goto(2);  entry1: unused;  entry2: True -> SetGlobalFlag[9] */
    buf x = {0};
    put_prefix(&x, "goto", 0, 3);
    uint8_t num[8] = { SVT_NUMBER, 0 };
    int32_t t2[8] = { 2, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_GOTO, num, t2, SAT_DO_NOTHING, NULL, NULL);
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
    int32_t g9[8] = { 9, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_SET_GLOBAL_FLAG, num, g9, SAT_DO_NOTHING, NULL, NULL);

    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_result r = arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(m.gflag[9] == 1 && r.steps == 2);
    arc_scr_free(s); free(x.b);

    /* Goto cycle is bounded by ARC_VM_MAX_STEPS (no infinite loop). */
    buf y = {0};
    put_prefix(&y, "cycle", 0, 2);
    int32_t t1[8] = { 1, 0 }, t0[8] = { 0, 0 };
    put_entry(&y, SCT_TRUE, NULL, NULL, SAT_GOTO, num, t1, SAT_DO_NOTHING, NULL, NULL);
    put_entry(&y, SCT_TRUE, NULL, NULL, SAT_GOTO, num, t0, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s2 = NULL;
    EXPECT(arc_scr_parse(y.b, y.n, &s2) == ARC_SCR_OK);
    arc_vm vm2; arc_vm_init(&vm2, s2, &h);
    r = arc_vm_fire(&vm2, 0, 0, 0);
    EXPECT(r.steps == ARC_VM_MAX_STEPS && vm2.step_cap_hits == 1);
    arc_scr_free(s2); free(y.b);

    /* Goto to an out-of-range target stops cleanly, default runs. */
    buf z = {0};
    put_prefix(&z, "badgoto", 0, 1);
    int32_t big[8] = { 999, 0 };
    put_entry(&z, SCT_TRUE, NULL, NULL, SAT_GOTO, num, big, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s3 = NULL;
    EXPECT(arc_scr_parse(z.b, z.n, &s3) == ARC_SCR_OK);
    arc_vm vm3; arc_vm_init(&vm3, s3, &h);
    r = arc_vm_fire(&vm3, 0, 0, 0);
    EXPECT(r.run_default == 1 && r.steps == 1);
    EXPECT(r.halted == 1 && vm3.halts == 1 && vm3.act_failclosed == 1);
    arc_scr_free(s3); free(z.b);
}

static void t_unknown_and_unverified(void)
{
    /* entry0: cond 9999 (unknown) -> else SetGlobalFlag[7]; then act 8888 (unknown)
     * entry1: cond HasGold (UNVERIFIED) -> then Attack (UNVERIFIED) else DoNothing */
    buf x = {0};
    put_prefix(&x, "census", 0, 2);
    uint8_t num[8] = { SVT_NUMBER, 0 };
    int32_t g7[8] = { 7, 0 };
    put_entry(&x, 9999 /*unknown cond*/, NULL, NULL,
              8888 /*unknown act*/, NULL, NULL,
              SAT_SET_GLOBAL_FLAG, num, g7);
    put_entry(&x, SCT_HAS_GOLD, NULL, NULL, SAT_DO_NOTHING /*placeholder*/, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);

    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    m.uv_cond_result = 1;                 /* HasGold -> true via host */
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);

    /* Unknown condition opcode HALTS the entry (SA-06 §11 / T-SCR-6): neither
     * then nor else runs, so SetGlobalFlag[7] must NOT fire; the engine default
     * still runs. (Codex finding 3 — the old test asserted the else side-effect.) */
    arc_vm_result r = arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(r.fired && r.halted && r.run_default == 1 && m.gflag[7] == 0);
    EXPECT(vm.cond_unknown == 1 && vm.act_unknown == 0 && vm.halts == 1);

    /* UNVERIFIED condition (HasGold) routes to host; true -> then DoNothing. */
    r = arc_vm_fire(&vm, 1, 0, 0);
    EXPECT(vm.cond_unverified[SCT_HAS_GOLD] == 1 && m.uv_cond_calls == 1);
    EXPECT(r.fired && r.run_default);

    /* Now make the unknown then-action reachable: cond True. */
    buf y = {0};
    put_prefix(&y, "unkact", 0, 1);
    put_entry(&y, SCT_TRUE, NULL, NULL, 8888, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s2 = NULL;
    EXPECT(arc_scr_parse(y.b, y.n, &s2) == ARC_SCR_OK);
    arc_vm vm2; arc_vm_init(&vm2, s2, &h);
    arc_vm_fire(&vm2, 0, 0, 0);
    EXPECT(vm2.act_unknown == 1);
    arc_scr_free(s2); free(y.b);

    /* UNVERIFIED action (Attack=36) routes to host + counts. */
    buf z = {0};
    put_prefix(&z, "uvact", 0, 1);
    put_entry(&z, SCT_TRUE, NULL, NULL, 36 /*Attack*/, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s3 = NULL;
    EXPECT(arc_scr_parse(z.b, z.n, &s3) == ARC_SCR_OK);
    arc_vm vm3; arc_vm_init(&vm3, s3, &h);
    int before = m.uv_act_calls;
    arc_vm_fire(&vm3, 0, 0, 0);
    EXPECT(vm3.act_unverified[36] == 1 && m.uv_act_calls == before + 1);
    EXPECT(vm3.act_failclosed == 0 && vm3.halts == 0);   /* host confirmed    */
    arc_scr_free(s3); free(z.b);

    /* ARC-19: a KNOWN-but-unimplemented action nobody handles (no host
     * run_action) FAILS CLOSED — the entry halts, never silently continues
     * with ACT_NEXT as if a pseudo-effect had run. Census still counts it. */
    buf z2 = {0};
    put_prefix(&z2, "uvactfc", 0, 1);
    put_entry(&z2, SCT_TRUE, NULL, NULL, 36 /*Attack*/, NULL, NULL,
              SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s4 = NULL;
    EXPECT(arc_scr_parse(z2.b, z2.n, &s4) == ARC_SCR_OK);
    arc_vm_host h4 = make_host(&m);
    h4.run_action = NULL;   /* nobody implements SAT 36 for this host        */
    arc_vm vm4; arc_vm_init(&vm4, s4, &h4);
    int before4 = m.uv_act_calls;
    arc_vm_fire(&vm4, 0, 0, 0);
    EXPECT(vm4.act_unverified[36] == 1 && vm4.act_failclosed == 1);
    EXPECT(vm4.halts >= 1);          /* ARC-19: the entry actually halted    */
    EXPECT(m.uv_act_calls == before4);   /* no host touch -> no pseudo-effect */
    arc_scr_free(s4); free(z2.b);

    arc_scr_free(s); free(x.b);
}

static void t_random_and_story(void)
{
    /* entry0: True -> Random(gvar[1], lo=10, hi=10)  (deterministic => 10)
     * entry1: True -> SetStoryState(from gvar[1])
     * entry2: True -> GetStoryState into gvar[2] */
    buf x = {0};
    put_prefix(&x, "rng", 0, 3);
    uint8_t rnd_tags[8] = { SVT_GLOBAL_VAR, SVT_NUMBER, SVT_NUMBER, 0 };
    int32_t rnd_vals[8] = { 1 /*dest gvar1*/, 10 /*lo*/, 10 /*hi*/, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_RANDOM, rnd_tags, rnd_vals, SAT_DO_NOTHING, NULL, NULL);
    uint8_t gv1[8] = { SVT_GLOBAL_VAR, 0 };
    int32_t v1[8] = { 1, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_SET_STORY_STATE, gv1, v1, SAT_DO_NOTHING, NULL, NULL);
    int32_t v2[8] = { 2, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_GET_STORY_STATE, gv1, v2, SAT_DO_NOTHING, NULL, NULL);

    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(m.gvar[1] == 10 && m.rng_calls == 1);
    arc_vm_fire(&vm, 1, 0, 0);
    EXPECT(m.story == 10);
    arc_vm_fire(&vm, 2, 0, 0);
    EXPECT(m.gvar[2] == 10);
    arc_scr_free(s); free(x.b);
}

static void t_counter_scope(void)   /* COUNTER scope read/write via host */
{
    buf x = {0};
    put_prefix(&x, "ctr", 0, 1);
    uint8_t c_num[8] = { SVT_COUNTER, SVT_NUMBER, 0 };
    int32_t cv[8] = { 3 /*counter idx 3*/, 77, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, c_num, cv, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(m.counter[3] == 77);
    arc_scr_free(s); free(x.b);
}

/* Codex finding 1: Add/Subtract/Multiply wrap (two's complement), no UB. One
 * entry per op so the ci-asan build proves UBSan-clean. */
static void t_arith_overflow(void)
{
    uint8_t gv_num[8] = { SVT_GLOBAL_VAR, SVT_NUMBER, 0 };
    struct { int32_t op, seed, rhs, want; } cases[] = {
        { SAT_ADD,      2147483647, 1,          (int32_t)0x80000000 }, /* INT_MAX+1 */
        { SAT_SUBTRACT, (int32_t)0x80000000, 1, 2147483647 },          /* INT_MIN-1 */
        { SAT_MULTIPLY, 65536, 65536,          0 },                    /* 2^32 wrap */
        { SAT_MULTIPLY, 2147483647, 2,         -2 },
    };
    for (unsigned k = 0; k < sizeof cases / sizeof *cases; k++) {
        buf x = {0};
        put_prefix(&x, "arith", 0, 2);
        int32_t seed[8] = { 0, cases[k].seed, 0 };
        put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, gv_num, seed, SAT_DO_NOTHING, NULL, NULL);
        int32_t rhs[8] = { 0, cases[k].rhs, 0 };
        put_entry(&x, SCT_TRUE, NULL, NULL, cases[k].op, gv_num, rhs, SAT_DO_NOTHING, NULL, NULL);
        arc_scr *s = NULL;
        EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
        mock m; memset(&m, 0, sizeof m);
        arc_vm_host h = make_host(&m);
        arc_vm vm; arc_vm_init(&vm, s, &h);
        arc_vm_fire(&vm, 0, 0, 0);     /* seed gvar[0] */
        arc_vm_fire(&vm, 1, 0, 0);     /* op */
        EXPECT(m.gvar[0] == cases[k].want);
        arc_scr_free(s); free(x.b);
    }
}

/* Codex finding 1: Divide is defined for /0 (leave dest) and INT_MIN/-1. */
static void t_div_defined(void)
{
    uint8_t gv_num[8] = { SVT_GLOBAL_VAR, SVT_NUMBER, 0 };
    /* x/0 leaves dest unchanged. */
    buf a = {0};
    put_prefix(&a, "div0", 0, 2);
    int32_t seed[8] = { 0, 123, 0 };
    put_entry(&a, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, gv_num, seed, SAT_DO_NOTHING, NULL, NULL);
    int32_t zero[8] = { 0, 0, 0 };
    put_entry(&a, SCT_TRUE, NULL, NULL, SAT_DIVIDE, gv_num, zero, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(a.b, a.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_fire(&vm, 0, 0, 0); arc_vm_fire(&vm, 1, 0, 0);
    EXPECT(m.gvar[0] == 123);
    arc_scr_free(s); free(a.b);

    /* INT_MIN / -1 == INT_MIN (wrapped), no trap. */
    buf b = {0};
    put_prefix(&b, "divov", 0, 2);
    int32_t imin[8] = { 0, (int32_t)0x80000000, 0 };
    put_entry(&b, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, gv_num, imin, SAT_DO_NOTHING, NULL, NULL);
    int32_t mone[8] = { 0, -1, 0 };
    put_entry(&b, SCT_TRUE, NULL, NULL, SAT_DIVIDE, gv_num, mone, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s2 = NULL;
    EXPECT(arc_scr_parse(b.b, b.n, &s2) == ARC_SCR_OK);
    mock m2; memset(&m2, 0, sizeof m2);
    arc_vm_host h2 = make_host(&m2);
    arc_vm vm2; arc_vm_init(&vm2, s2, &h2);
    arc_vm_fire(&vm2, 0, 0, 0); arc_vm_fire(&vm2, 1, 0, 0);
    EXPECT(m2.gvar[0] == (int32_t)0x80000000);
    arc_scr_free(s2); free(b.b);
}

/* Codex finding 5: the SFO selector is the operand TYPE TAG, not its value. */
static void t_focus_tag(void)
{
    arc_scr_operands ops; memset(&ops, 0, sizeof ops);
    ops.type[0] = SFO_ATTACHEE;   /* tag selects Attachee */
    ops.value[0] = 0;             /* value is NOT the selector */
    arc_vm vm; arc_vm_init(&vm, NULL, NULL);
    arc_vm_call call = { 0, 0, 0, /*triggerer*/111, /*attachee*/222, &ops, &vm };
    EXPECT(arc_vm_focus(&call, 0) == 222);   /* attachee, not triggerer (bug) */
    ops.type[1] = SFO_TRIGGERER;
    EXPECT(arc_vm_focus(&call, 1) == 111);
}

/* Codex finding 4: a firm opcode with an unresolvable operand tag STOPS the
 * entry instead of treating the raw value as a literal. */
static void t_unresolved_stop(void)
{
    buf x = {0};
    put_prefix(&x, "unres", 0, 1);
    /* AssignNum: dest gvar[0], value slot has an UNKNOWN tag (99) -> unresolved. */
    uint8_t bad[8] = { SVT_GLOBAL_VAR, 99 /*unknown SVT*/, 0 };
    int32_t v[8] = { 0, 4242, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, bad, v, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_result r = arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(r.halted && m.gvar[0] == 0 && vm.operand_unresolved == 1);
    arc_scr_free(s); free(x.b);

    /* A writable-DEST slot carrying a NUMBER tag is not writable -> halt. */
    buf y = {0};
    put_prefix(&y, "unres2", 0, 1);
    uint8_t num2[8] = { SVT_NUMBER, SVT_NUMBER, 0 };
    int32_t vv[8] = { 5, 9, 0 };
    put_entry(&y, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, num2, vv, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s2 = NULL;
    EXPECT(arc_scr_parse(y.b, y.n, &s2) == ARC_SCR_OK);
    arc_vm vm2; arc_vm_init(&vm2, s2, &h);
    arc_vm_result r2 = arc_vm_fire(&vm2, 0, 0, 0);
    EXPECT(r2.halted && vm2.operand_unresolved == 1);
    arc_scr_free(s2); free(y.b);
}

/* host override that swaps AssignNum's slots: dest=slot1, value=slot0. */
static int sig_swap(void *u, int is_action, int32_t op, arc_vm_opkind sig[8])
{
    (void)u;
    if (is_action && op == SAT_ASSIGN_NUM) {
        for (int i = 0; i < 8; i++) { sig[i] = ARC_OPK_NONE; }
        sig[0] = ARC_OPK_VALUE; sig[1] = ARC_OPK_DEST;
        return 1;
    }
    return 0;
}

/* Codex finding 4: the host can OVERRIDE the provisional operand signature. */
static void t_signature_override(void)
{
    buf x = {0};
    put_prefix(&x, "sigov", 0, 1);
    /* slot0 = NUMBER 7, slot1 = GLOBAL_VAR idx 2. Default sig would treat slot0
     * as dest (a NUMBER -> unresolved); the override makes slot1 the dest. */
    uint8_t tags[8] = { SVT_NUMBER, SVT_GLOBAL_VAR, 0 };
    int32_t vals[8] = { 7, 2, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, tags, vals, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    h.operand_signature = sig_swap;
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_result r = arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(!r.halted && m.gvar[2] == 7 && vm.operand_unresolved == 0);
    arc_scr_free(s); free(x.b);
}

/* An UNVERIFIED condition with no host handler halts (never guesses a branch). */
static void t_unverified_cond_halts(void)
{
    buf x = {0};
    put_prefix(&x, "uvhalt", 0, 1);
    uint8_t num[8] = { SVT_NUMBER, 0 };
    int32_t g3[8] = { 3, 0 };
    put_entry(&x, SCT_HAS_GOLD, NULL, NULL, SAT_SET_GLOBAL_FLAG, num, g3, SAT_SET_GLOBAL_FLAG, num, g3);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    h.eval_condition = NULL;   /* host does not resolve HasGold */
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_result r = arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(r.halted && m.gflag[3] == 0 && vm.cond_unverified[SCT_HAS_GOLD] == 1);
    arc_scr_free(s); free(x.b);
}

/* --- B-065a: census-derived candidate signature table (SA-06 §14.2) ------- */

/* The §14.2 rows folded into arc_vm_candidate_signature are keyed by opcode
 * number (doc UNVERIFIED -> B-062 S1d). Spot rows + row counts are transcribed
 * from docs/spec/script-vm.md §14.2. */
static void t_candidate_table_shape(void)
{
    arc_vm_opkind sig[ARC_SCR_NOPERANDS];

    /* spot rows straight from §14.2 */
    EXPECT(arc_vm_candidate_signature(0, 3, sig) == 1);            /* 0:V       */
    EXPECT(sig[0] == ARC_OPK_VALUE);
    EXPECT(arc_vm_candidate_signature(0, 6, sig) == 1);            /* 0:F 1:V 2:V */
    EXPECT(sig[0] == ARC_OPK_FOCUS && sig[1] == ARC_OPK_VALUE && sig[2] == ARC_OPK_VALUE);
    EXPECT(arc_vm_candidate_signature(0, 52, sig) == 1);           /* 0:F only  */
    EXPECT(sig[0] == ARC_OPK_FOCUS && sig[1] == ARC_OPK_NONE);
    EXPECT(arc_vm_candidate_signature(1, 12, sig) == 1);           /* 4:F 6:F, 7:V */
    EXPECT(sig[4] == ARC_OPK_FOCUS && sig[6] == ARC_OPK_FOCUS && sig[7] == ARC_OPK_VALUE && sig[3] == ARC_OPK_NONE);
    EXPECT(arc_vm_candidate_signature(1, 141, sig) == 1);          /* all 8 V   */
    for (int j = 0; j < ARC_SCR_NOPERANDS; j++) { EXPECT(sig[j] == ARC_OPK_VALUE); }

    /* no-row / no-clean-slot opcodes (§14.2 marks them "—") */
    EXPECT(arc_vm_candidate_signature(0, 0, sig) == 0 && sig[0] == ARC_OPK_NONE);
    EXPECT(arc_vm_candidate_signature(0, 1, sig) == 0);
    EXPECT(arc_vm_candidate_signature(1, 0, sig) == 0);
    EXPECT(arc_vm_candidate_signature(1, 1, sig) == 0);
    EXPECT(arc_vm_candidate_signature(1, 2, sig) == 0);

    /* out of range: never a row, never a guess */
    EXPECT(arc_vm_candidate_signature(0, -1, sig) == 0);
    EXPECT(arc_vm_candidate_signature(0, SCT_COUNT, sig) == 0);
    EXPECT(arc_vm_candidate_signature(1, SAT_COUNT, sig) == 0);
    EXPECT(arc_vm_candidate_signature(1, 200, sig) == 0);

    /* row counts match §14.2 (47 SCT + 130 SAT clean-slot rows); candidates
     * are VALUE/FOCUS/NONE only — they never claim a writable DEST or a firm
     * INDEX (that would promote an UNVERIFIED row). */
    int sct_rows = 0, sat_rows = 0;
    for (int32_t op = 0; op < SCT_COUNT; op++) {
        if (arc_vm_candidate_signature(0, op, sig)) {
            sct_rows++;
            for (int j = 0; j < ARC_SCR_NOPERANDS; j++) {
                EXPECT(sig[j] == ARC_OPK_NONE || sig[j] == ARC_OPK_VALUE ||
                       sig[j] == ARC_OPK_FOCUS);
            }
        }
    }
    for (int32_t op = 0; op < SAT_COUNT; op++) {
        if (arc_vm_candidate_signature(1, op, sig)) {
            sat_rows++;
            for (int j = 0; j < ARC_SCR_NOPERANDS; j++) {
                EXPECT(sig[j] == ARC_OPK_NONE || sig[j] == ARC_OPK_VALUE ||
                       sig[j] == ARC_OPK_FOCUS);
            }
        }
    }
    EXPECT(sct_rows == 47 && sat_rows == 130);
}

/* The candidate table is a pure lookup: it never mutates VM state and never
 * feeds the firm interpreter (the §12 firm shapes are untouched by the fold). */
static void t_candidate_firm_untouched(void)
{
    arc_vm_opkind sig[ARC_SCR_NOPERANDS], cand[ARC_SCR_NOPERANDS];

    arc_vm_default_signature(0, SCT_LOCAL_FLAG, sig);
    EXPECT(sig[0] == ARC_OPK_INDEX);
    arc_vm_default_signature(1, SAT_ASSIGN_NUM, sig);
    EXPECT(sig[0] == ARC_OPK_DEST && sig[1] == ARC_OPK_VALUE);

    buf x = {0};
    put_prefix(&x, "candpure", 0, 1);
    uint8_t num[8] = { SVT_NUMBER, 0 };
    int32_t g3[8] = { 3, 0 };
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_SET_GLOBAL_FLAG, num, g3, SAT_SET_GLOBAL_FLAG, num, g3);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    arc_vm_host h = make_host(&m);
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_result r0 = arc_vm_fire(&vm, 0, 0, 0);
    unsigned long fires0 = vm.fires, steps0 = vm.steps_total, halts0 = vm.halts;
    for (int i = 0; i < 200; i++) {
        (void)arc_vm_candidate_signature(0, SCT_LOCAL_FLAG, cand);
        (void)arc_vm_candidate_signature(1, 12, cand);
    }
    EXPECT(vm.fires == fires0 && vm.steps_total == steps0 && vm.halts == halts0);
    arc_vm_result r1 = arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(r1.fired == r0.fired && r1.steps == r0.steps && !r1.halted && m.gflag[3] == 1);
    arc_scr_free(s); free(x.b);
}

/* B-065d host pattern: an UNVERIFIED condition driven through the candidate
 * signature. SCT 20 is §14.2 row n=678: slot0 F (focus), slot1 V (value). The
 * host resolves slot0 via arc_vm_focus and slot1 via arc_vm_value per the
 * candidate kinds; the VM still counts the opcode UNVERIFIED and never
 * interprets it itself. */
typedef struct { int saw_focus, saw_value; } cand_host;

static cand_host *g_cand_host;   /* single-threaded test: callback user is the mock */

static int h_cand_eval(void *u, const arc_vm_call *call, int *out)
{
    cand_host *ch = g_cand_host; (void)u;
    arc_vm_opkind sig[ARC_SCR_NOPERANDS];
    if (!arc_vm_candidate_signature(call->is_action, call->opcode, sig)) { return 0; }
    if (sig[0] == ARC_OPK_FOCUS) { ch->saw_focus = 1; (void)arc_vm_focus(call, 0); }
    if (sig[1] == ARC_OPK_VALUE && arc_vm_value(call, 1) == 42) {
        ch->saw_value = 1; *out = 1; return 1;
    }
    return 0;
}

static void t_candidate_host_roundtrip(void)
{
    buf x = {0};
    put_prefix(&x, "candrt", 0, 1);
    uint8_t tags[8] = { SFO_TRIGGERER, SVT_NUMBER, 0 }; /* slot0 F-focus tag, slot1 V */
    int32_t vals[8] = { 0, 42 };
    uint8_t act_t[8] = { SVT_NUMBER, 0 };          /* firm INDEX slot: raw literal 3 */
    int32_t act_v[8] = { 3, 0 };
    put_entry(&x, 20, tags, vals, SAT_SET_GLOBAL_FLAG, act_t, act_v, SAT_SET_GLOBAL_FLAG, act_t, act_v);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    mock m; memset(&m, 0, sizeof m);
    cand_host ch = { 0, 0 };
    g_cand_host = &ch;
    arc_vm_host h = make_host(&m);
    h.eval_condition = h_cand_eval;
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_result r = arc_vm_fire(&vm, 0, 0, 0);
    EXPECT(!r.halted && r.fired && ch.saw_focus && ch.saw_value);
    EXPECT(m.gflag[3] == 1);                       /* then-branch ran          */
    EXPECT(vm.cond_unverified[20] == 1);           /* still counted UNVERIFIED */
    arc_scr_free(s); free(x.b);
}

typedef struct {
    uint32_t count;
    uint32_t iter_calls;
    uint32_t body_calls;
    int32_t seen[3];
    int break_loop;
} loop_host;

static int h_iter_next(void *u, int32_t set_kind, int32_t triggerer,
                       int32_t attachee, uint32_t iter_idx, int32_t *elem_out)
{
    loop_host *loop = u;
    EXPECT(set_kind == SFO_EVERYONE_IN_PARTY && triggerer == 42 && attachee == 7);
    EXPECT(iter_idx == loop->iter_calls);
    loop->iter_calls++;
    if (iter_idx >= loop->count) { return 0; }
    *elem_out = 101 + (int32_t)iter_idx;
    return 1;
}

static int h_loop_body(void *u, const arc_vm_call *call)
{
    loop_host *loop = u;
    EXPECT(call->opcode == SAT_ATTACK);
    if (loop->body_calls < 3u) {
        loop->seen[loop->body_calls] = arc_vm_focus(call, 0);
    }
    loop->body_calls++;
    return 1;
}

static int32_t h_loop_focus(void *u, int sfo, int32_t triggerer, int32_t attachee)
{
    (void)u; (void)sfo; (void)triggerer; (void)attachee;
    return 777;
}

static int h_break_loop(void *u, int32_t idx)
{
    loop_host *loop = u;
    (void)idx;
    return loop->break_loop;
}

static void t_loop(void)
{
    buf x = {0};
    uint8_t set_tag[8] = { SFO_EVERYONE_IN_PARTY };
    uint8_t loop_tag[8] = { SFO_CURRENT_LOOPED_OBJECT };
    put_prefix(&x, "loop", 0, 5);
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_LOOP_FOR, set_tag, NULL, SAT_DO_NOTHING, NULL, NULL);
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ATTACK, loop_tag, NULL, SAT_DO_NOTHING, NULL, NULL);
    put_entry(&x, SCT_GLOBAL_FLAG, NULL, NULL, SAT_LOOP_BREAK, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
    put_entry(&x, SCT_LOCAL_FLAG, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_LOOP_END, NULL, NULL);
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_RETURN_AND_SKIP_DEFAULT, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);

    loop_host loop = { .count = 3u };
    arc_vm_host h = { .user = &loop, .get_global_flag = h_break_loop };
    arc_vm vm;
    arc_vm_init(&vm, s, &h);
    arc_scr_operands ops = {0};
    ops.type[0] = SFO_CURRENT_LOOPED_OBJECT;
    arc_vm_call call = { 0, 0, 0, 42, 7, &ops, &vm };
    EXPECT(arc_vm_focus(&call, 0) == 0);
    arc_vm_result r = arc_vm_fire(&vm, 0, 42, 7);
    EXPECT(r.halted && r.run_default && r.steps == 1);
    EXPECT(vm.halts == 1 && vm.act_failclosed == 1 && vm.act_unverified[SAT_LOOP_FOR] == 1);

    h.iter_next = h_iter_next;
    h.run_action = h_loop_body;
    arc_vm_init(&vm, s, &h);
    r = arc_vm_fire(&vm, 0, 42, 7);
    EXPECT(!r.halted && !r.run_default && r.steps == 11);
    EXPECT(loop.iter_calls == 4u && loop.body_calls == 3u);
    EXPECT(loop.seen[0] == 101 && loop.seen[1] == 102 && loop.seen[2] == 103);
    EXPECT(vm.looped_obj == 0 && vm.act_failclosed == 0);

    loop = (loop_host){ .count = 3u, .break_loop = 1 };
    h.resolve_focus = h_loop_focus;
    EXPECT(arc_vm_focus(&call, 0) == 777);
    r = arc_vm_fire(&vm, 0, 42, 7);
    EXPECT(!r.halted && !r.run_default && r.steps == 4);
    EXPECT(loop.iter_calls == 1u && loop.body_calls == 1u && loop.seen[0] == 101);
    EXPECT(vm.looped_obj == 0);

    loop = (loop_host){0};
    r = arc_vm_fire(&vm, 0, 42, 7);
    EXPECT(!r.halted && !r.run_default && r.steps == 2);
    EXPECT(loop.iter_calls == 1u && loop.body_calls == 0u && vm.looped_obj == 0);
    arc_scr_free(s); free(x.b);
}

static void t_loop_end_other_branch(void)
{
    buf x = {0};
    uint8_t set_tag[8] = { SFO_EVERYONE_IN_PARTY };
    put_prefix(&x, "loopbranch", 0, 3);
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_LOOP_FOR, set_tag, NULL, SAT_DO_NOTHING, NULL, NULL);
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_LOOP_END, NULL, NULL);
    put_entry(&x, SCT_TRUE, NULL, NULL, SAT_ATTACK, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    loop_host loop = { .count = 1u };
    arc_vm_host h = { .user = &loop, .iter_next = h_iter_next, .run_action = h_loop_body };
    arc_vm vm; arc_vm_init(&vm, s, &h);
    arc_vm_result r = arc_vm_fire(&vm, 0, 42, 7);
    EXPECT(r.halted == 1 && vm.halts == 1 && vm.act_failclosed == 1 && loop.body_calls == 0u);
    EXPECT(r.steps == 2 && vm.looped_obj == 0);
    arc_scr_free(s); free(x.b);
}

static int h_iter_unsupported(void *u, int32_t kind, int32_t triggerer,
                              int32_t attachee, uint32_t *cursor, int32_t *elem)
{
    (void)u; (void)kind; (void)triggerer; (void)attachee; (void)cursor; (void)elem;
    return -1;
}

static void t_loop_failclosed(void)
{
    for (int unmatched = 0; unmatched < 2; unmatched++) {
        buf x = {0};
        uint8_t tag[8] = { SFO_EVERYONE_IN_PARTY };
        put_prefix(&x, "loopfail", 0, unmatched ? 1 : 2);
        put_entry(&x, SCT_TRUE, NULL, NULL, unmatched ? SAT_LOOP_BREAK : SAT_LOOP_FOR,
                  tag, NULL, SAT_DO_NOTHING, NULL, NULL);
        if (!unmatched)
            put_entry(&x, SCT_TRUE, NULL, NULL, SAT_LOOP_END, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
        arc_scr *s = NULL;
        EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
        arc_vm_host h = { .iter_step = h_iter_unsupported };
        arc_vm vm; arc_vm_init(&vm, s, &h);
        arc_vm_result r = arc_vm_fire(&vm, 0, 42, 7);
        EXPECT(r.halted == 1 && r.run_default == 1 && vm.halts == 1 && vm.act_failclosed == 1);
        arc_scr_free(s); free(x.b);
    }
}

int main(void)
{
    t_door_trap();
    t_door_trap_no_host();
    t_firm_opcodes();
    t_goto();
    t_unknown_and_unverified();
    t_random_and_story();
    t_counter_scope();
    t_arith_overflow();
    t_div_defined();
    t_focus_tag();
    t_unresolved_stop();
    t_signature_override();
    t_unverified_cond_halts();
    t_candidate_table_shape();
    t_candidate_firm_untouched();
    t_candidate_host_roundtrip();
    t_loop();
    t_loop_end_other_branch();
    t_loop_failclosed();
    if (fails) { printf("test_vm: %d FAILED\n", fails); return 1; }
    printf("test_vm: OK\n");
    return 0;
}
