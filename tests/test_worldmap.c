/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-18 world-map travel core tests (B-087, docs/spec/worldmap.md §9). Every
 * fixture is invented and independent of game data: areas A/B/C, maps 10/20/30,
 * route A->B length 30, rate 2 min/unit, checks at 10/20/30, threshold 25,
 * candidates X:3/Y:1, seed tape [40,12,1,88] with bounds [100,100,4,100]. These
 * test the provisional interfaces and port invariants, NOT original-engine
 * parity. Pure, integer-only, no SDL, no game bytes. */
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "game/worldmap.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- the seeded result tape (§9): a finite test double ------------------ */
/* Each draw pops the next value and ASSERTS its requested bound matches the
 * fixture bound, exactly as the spec requires ("every draw verifies its
 * requested bound"). Over-draw or a wrong bound is a hard test failure. */
typedef struct {
    const uint32_t *vals;
    const uint32_t *bounds;
    int n, cursor;
} tape;

static uint32_t tape_draw(void *ctx, uint32_t bound)
{
    tape *t = (tape *)ctx;
    if (t->cursor >= t->n) { printf("FAIL tape over-draw\n"); fails++; return 0; }
    if (bound != t->bounds[t->cursor]) {
        printf("FAIL tape bound: got %u want %u at %d\n",
               bound, t->bounds[t->cursor], t->cursor);
        fails++;
    }
    return t->vals[t->cursor++];
}

/* ---- encounter table hook (§4.3): the fixture's X:3 / Y:1 candidates ----- */
#define ID_X 7
#define ID_Y 9
static arc_wm_candidate xy_cands[2] = {
    { ID_X, 3, 1 }, { ID_Y, 1, 1 }
};
static arc_wm_status xy_resolve(void *ud, const arc_wm_enc_ctx *ctx,
                                arc_wm_enc_table *out)
{
    (void)ud; (void)ctx;
    out->threshold = 25;
    out->cands = xy_cands;
    out->ncand = 2;
    return ARC_WM_OK;
}
/* An unresolved schema source (§2/§4): returns unsupported, no table. */
static arc_wm_status unsup_resolve(void *ud, const arc_wm_enc_ctx *ctx,
                                   arc_wm_enc_table *out)
{
    (void)ud; (void)ctx; (void)out;
    return ARC_WM_EUNSUPPORTED;
}

/* ---- trace collector (§9/§12) ------------------------------------------- */
typedef struct { arc_wm_trace_tag tag; int64_t a, b; } trec;
typedef struct { trec r[64]; int n; } tbuf;
static void trace_emit(void *ud, arc_wm_trace_tag tag, int64_t a, int64_t b)
{
    tbuf *tb = (tbuf *)ud;
    if (tb->n < 64) { tb->r[tb->n].tag = tag; tb->r[tb->n].a = a;
                      tb->r[tb->n].b = b; tb->n++; }
}

/* Shared route builders. */
static const int32_t seg30[1] = { 30 };
static const int64_t checks30[3] = { 10, 20, 30 };

static arc_wm_journey_cfg base_cfg(tape *t, tbuf *tb)
{
    arc_wm_journey_cfg c;
    memset(&c, 0, sizeof c);
    c.segments = seg30; c.nseg = 1;
    c.rate_num = 2; c.rate_den = 1;
    c.checks = checks30; c.ncheck = 3;
    c.trigger_bound = 100;
    c.enc.resolve = xy_resolve;
    c.rng.draw = tape_draw; c.rng.ctx = t;
    if (tb) { c.trace.emit = trace_emit; c.trace.ud = tb; }
    return c;
}

/* ===================== T-WM-1 graph / discovery ========================= */
static void test_graph_discovery(void)
{
    static const int32_t mapsA[1] = { 10 }, mapsB[1] = { 20 }, mapsC[1] = { 30 };
    arc_wm_area areas[3] = {
        { 1, 0, 0, mapsA, 1 }, { 2, 5, 0, mapsB, 1 }, { 3, 9, 0, mapsC, 1 }
    };
    uint8_t known[1];
    arc_wm_graph g;

    EXPECT(arc_wm_graph_init(&g, areas, 3, known) == ARC_WM_OK);
    /* Distinct area and local-map ids (areas 1/2/3 != maps 10/20/30). */
    EXPECT(arc_wm_area_index(&g, 2) == 1);
    EXPECT(arc_wm_area_index(&g, 99) == -1);

    /* A initially known (we mark it), B/C unknown. */
    EXPECT(arc_wm_mark_known(&g, 1) == ARC_WM_OK);
    EXPECT(arc_wm_is_known(&g, 1));
    EXPECT(!arc_wm_is_known(&g, 2));

    /* Marking B twice is idempotent (same result, still exactly known). */
    EXPECT(arc_wm_mark_known(&g, 2) == ARC_WM_OK);
    EXPECT(arc_wm_mark_known(&g, 2) == ARC_WM_OK);
    EXPECT(arc_wm_is_known(&g, 2));
    EXPECT(arc_wm_mark_known(&g, 42) == ARC_WM_ENOTFOUND);

    /* Unknown C rejected ONLY under the KNOWN_ONLY fixture policy (S18b); the
     * default ANY policy must not reject it as incompatible. */
    EXPECT(arc_wm_can_select(&g, 3, ARC_WM_SELECT_ANY) == ARC_WM_OK);
    EXPECT(arc_wm_can_select(&g, 3, ARC_WM_SELECT_KNOWN_ONLY) == ARC_WM_EBLOCKED);
    EXPECT(arc_wm_can_select(&g, 2, ARC_WM_SELECT_KNOWN_ONLY) == ARC_WM_OK);
    EXPECT(arc_wm_can_select(&g, 42, ARC_WM_SELECT_KNOWN_ONLY) == ARC_WM_ENOTFOUND);

    /* Finding 5: NULL graph returns ARC_WM_EINVAL, invalid policy returns ARC_WM_EINVAL. */
    EXPECT(arc_wm_mark_known(NULL, 1) == ARC_WM_EINVAL);
    EXPECT(arc_wm_can_select(NULL, 1, ARC_WM_SELECT_ANY) == ARC_WM_EINVAL);
    EXPECT(arc_wm_can_select(&g, 1, (arc_wm_select_policy)-1) == ARC_WM_EINVAL);
    EXPECT(arc_wm_can_select(&g, 1, (arc_wm_select_policy)2) == ARC_WM_EINVAL);
    EXPECT(arc_wm_can_select(&g, 1, (arc_wm_select_policy)99) == ARC_WM_EINVAL);
}

/* ===================== T-WM-2 time (no encounters) ====================== */
static void test_time_no_encounter(void)
{
    tape t = { 0, 0, 0, 0 };
    arc_wm_journey j;
    arc_wm_journey_cfg c = base_cfg(&t, NULL);
    arc_wm_advance_result ar;

    /* No encounter source => no rolls; 30 * 2 = 60 minutes. */
    c.enc.resolve = NULL;
    c.checks = NULL; c.ncheck = 0;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 30, &ar) == ARC_WM_OK);
    EXPECT(ar == ARC_WM_ADV_ARRIVED);
    EXPECT(j.minutes == 60);

    /* Equivalent split updates give an identical total (T-WM-2b floor property). */
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 7, &ar) == ARC_WM_OK && ar == ARC_WM_ADV_PROGRESS);
    EXPECT(arc_wm_travel_advance(&j, 13, &ar) == ARC_WM_OK && ar == ARC_WM_ADV_PROGRESS);
    EXPECT(arc_wm_travel_advance(&j, 50, &ar) == ARC_WM_OK); /* clamps to 10 left */
    EXPECT(ar == ARC_WM_ADV_ARRIVED);
    EXPECT(j.minutes == 60 && j.pos == 30);
}

/* An unresolved encounter schema (§2/§4): the roll returns unsupported BEFORE
 * any draw or movement. Neither RNG nor travel state is mutated. */
static void test_unsupported_encounter(void)
{
    tape t = { 0, 0, 0, 0 };          /* zero-length tape: any draw is a failure */
    arc_wm_journey j;
    arc_wm_journey_cfg c = base_cfg(&t, NULL);
    arc_wm_advance_result ar;

    /* Case 1: resolve hook returns ARC_WM_EUNSUPPORTED */
    c.enc.resolve = unsup_resolve;     /* schema source unresolved               */
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 30, &ar) == ARC_WM_EUNSUPPORTED);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(j.state == ARC_WM_TRAVELLING);
    EXPECT(t.cursor == 0);             /* not a single draw consumed              */

    /* Case 2: NULL resolve hook with ncheck > 0 returns ARC_WM_EUNSUPPORTED */
    c.enc.resolve = NULL;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 30, &ar) == ARC_WM_EUNSUPPORTED);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(j.state == ARC_WM_TRAVELLING);
    EXPECT(t.cursor == 0);
}

/* ===================== T-WM-2b fractional rate ========================== */
static void test_fractional_rate(void)
{
    tape t = { 0, 0, 0, 0 };
    static const int32_t seg5[1] = { 5 };
    arc_wm_journey j;
    arc_wm_journey_cfg c;
    arc_wm_advance_result ar;

    memset(&c, 0, sizeof c);
    c.segments = seg5; c.nseg = 1;
    c.rate_num = 3; c.rate_den = 2;      /* 3/2 game-minutes per unit            */
    c.trigger_bound = 100;
    c.rng.draw = tape_draw; c.rng.ctx = &t;

    /* One update of length 5: floor(15/2) = 7 minutes, remainder 1. */
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 5, &ar) == ARC_WM_OK && ar == ARC_WM_ADV_ARRIVED);
    EXPECT(j.minutes == 7 && j.rem == 1);

    /* Split 3 then 2: 4 (rem 1) then 3 (rem 1) = 7 minutes, remainder 1. */
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 3, &ar) == ARC_WM_OK);
    EXPECT(j.minutes == 4 && j.rem == 1);
    EXPECT(arc_wm_travel_advance(&j, 2, &ar) == ARC_WM_OK && ar == ARC_WM_ADV_ARRIVED);
    EXPECT(j.minutes == 7 && j.rem == 1);
}

/* ===================== T-WM-3 + T-WM-4 seeded interrupt / resume ========= */
static void test_interrupt_resume(void)
{
    static const uint32_t v[4] = { 40, 12, 1, 88 };
    static const uint32_t b[4] = { 100, 100, 4, 100 };
    tape t = { v, b, 4, 0 };
    tbuf tb = { {{0,0,0}}, 0 };
    arc_wm_journey j;
    arc_wm_journey_cfg c = base_cfg(&t, &tb);
    arc_wm_advance_result ar;

    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);

    /* T-WM-3: check 1 at 20 min misses (draw 40), check 2 at 40 min triggers
     * (draw 12), pick draw 1 selects X; stop at distance 20 / 40 minutes. */
    EXPECT(arc_wm_travel_advance(&j, 30, &ar) == ARC_WM_OK);
    EXPECT(ar == ARC_WM_ADV_ENCOUNTER);
    EXPECT(j.state == ARC_WM_ENCOUNTER);
    EXPECT(j.pos == 20 && j.minutes == 40);
    EXPECT(j.enc_selected == ID_X);

    /* T-WM-4: resume, remaining distance 10 costs 20 minutes; check 3 draws 88
     * and misses; arrival total 60 minutes; the tape is exhausted exactly once. */
    EXPECT(arc_wm_travel_resume(&j) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 100, &ar) == ARC_WM_OK); /* clamps to 10     */
    EXPECT(ar == ARC_WM_ADV_ARRIVED);
    EXPECT(j.pos == 30 && j.minutes == 60);
    EXPECT(t.cursor == 4);   /* every tape value consumed, no over-draw          */
}

/* ===================== T-WM-5 weights =================================== */
/* Drive one always-triggering check (threshold 100) with a controlled pick. */
static arc_wm_candidate w_cands[2];
static int32_t w_ncand, w_threshold;
static arc_wm_status w_resolve(void *ud, const arc_wm_enc_ctx *ctx,
                               arc_wm_enc_table *out)
{
    (void)ud; (void)ctx;
    out->threshold = w_threshold; out->cands = w_cands; out->ncand = w_ncand;
    return ARC_WM_OK;
}

static int32_t pick_select(uint32_t trigger, uint32_t pick, uint32_t pbound)
{
    uint32_t vals[2] = { trigger, pick };
    uint32_t bnds[2] = { 100, pbound };
    tape t = { vals, bnds, 2, 0 };
    static const int32_t seg10[1] = { 10 };
    static const int64_t ck[1] = { 10 };
    arc_wm_journey j;
    arc_wm_journey_cfg c;
    arc_wm_advance_result ar;

    memset(&c, 0, sizeof c);
    c.segments = seg10; c.nseg = 1;
    c.rate_num = 1; c.rate_den = 1;
    c.checks = ck; c.ncheck = 1;
    c.trigger_bound = 100;
    c.enc.resolve = w_resolve;
    c.rng.draw = tape_draw; c.rng.ctx = &t;
    if (arc_wm_journey_start(&j, &c) != ARC_WM_OK) return INT32_MIN;
    if (arc_wm_travel_advance(&j, 10, &ar) != ARC_WM_OK) return INT32_MIN;
    EXPECT(ar == ARC_WM_ADV_ENCOUNTER);
    return j.enc_selected;
}

static void test_weights(void)
{
    /* X:3 / Y:1, total 4: bounded picks 0/1/2/3 yield X/X/X/Y. */
    w_cands[0] = (arc_wm_candidate){ ID_X, 3, 1 };
    w_cands[1] = (arc_wm_candidate){ ID_Y, 1, 1 };
    w_ncand = 2; w_threshold = 100;
    EXPECT(pick_select(0, 0, 4) == ID_X);
    EXPECT(pick_select(0, 1, 4) == ID_X);
    EXPECT(pick_select(0, 2, 4) == ID_X);
    EXPECT(pick_select(0, 3, 4) == ID_Y);

    /* Gated X (ineligible) leaves Y, total 1: pick draw bound is 1, selects Y. */
    w_cands[0] = (arc_wm_candidate){ ID_X, 3, 0 };
    w_cands[1] = (arc_wm_candidate){ ID_Y, 1, 1 };
    EXPECT(pick_select(0, 0, 1) == ID_Y);

    /* Empty / zero-weight eligible set selects nothing and consumes NO pick draw:
     * only the single trigger draw (bound 100) is requested. */
    {
        uint32_t vals[1] = { 0 }, bnds[1] = { 100 };
        tape t = { vals, bnds, 1, 0 };
        static const int32_t seg10[1] = { 10 };
        static const int64_t ck[1] = { 10 };
        arc_wm_journey j; arc_wm_journey_cfg c; arc_wm_advance_result ar;
        w_cands[0] = (arc_wm_candidate){ ID_X, 0, 1 };
        w_cands[1] = (arc_wm_candidate){ ID_Y, 0, 1 };
        memset(&c, 0, sizeof c);
        c.segments = seg10; c.nseg = 1; c.rate_num = 1; c.rate_den = 1;
        c.checks = ck; c.ncheck = 1; c.trigger_bound = 100;
        c.enc.resolve = w_resolve; c.rng.draw = tape_draw; c.rng.ctx = &t;
        EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
        EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_OK);
        EXPECT(ar == ARC_WM_ADV_ENCOUNTER);           /* triggered               */
        EXPECT(j.enc_selected == ARC_WM_NO_MAP);      /* but nothing selected    */
        EXPECT(t.cursor == 1);                        /* no pick draw consumed   */
    }
    /* Overflow of the weight sum is covered by test_weight_overflow below. */
}

/* A standalone overflow check using a dedicated 3-candidate resolver. */
static arc_wm_candidate of_cands[3] = {
    { 1, INT32_MAX, 1 }, { 2, INT32_MAX, 1 }, { 3, INT32_MAX, 1 }
};
static arc_wm_status of_resolve(void *ud, const arc_wm_enc_ctx *ctx,
                                arc_wm_enc_table *out)
{
    (void)ud; (void)ctx;
    out->threshold = 100; out->cands = of_cands; out->ncand = 3;
    return ARC_WM_OK;
}
static void test_weight_overflow(void)
{
    uint32_t vals[1] = { 0 }, bnds[1] = { 100 };
    tape t = { vals, bnds, 1, 0 };
    static const int32_t seg10[1] = { 10 };
    static const int64_t ck[1] = { 10 };
    arc_wm_journey j; arc_wm_journey_cfg c; arc_wm_advance_result ar;
    memset(&c, 0, sizeof c);
    c.segments = seg10; c.nseg = 1; c.rate_num = 1; c.rate_den = 1;
    c.checks = ck; c.ncheck = 1; c.trigger_bound = 100;
    c.enc.resolve = of_resolve; c.rng.draw = tape_draw; c.rng.ctx = &t;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    /* 3 * INT32_MAX exceeds the UINT32_MAX pick bound => ERANGE during table
     * validation before drawing tdraw. State is completely unmutated. */
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(t.cursor == 0);
    EXPECT(j.pos == 0);
    EXPECT(j.minutes == 0);
    EXPECT(j.rem == 0);
    EXPECT(j.next_check == 0);
    EXPECT(j.state == ARC_WM_TRAVELLING);

    /* A subsequent advance does NOT bypass the check; still fails and leaves j untouched. */
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(j.pos == 0);
    EXPECT(j.minutes == 0);
    EXPECT(j.rem == 0);
    EXPECT(j.next_check == 0);
    EXPECT(j.state == ARC_WM_TRAVELLING);
}

/* ===================== T-WM-6 scheduling ================================ */
static void test_scheduling(void)
{
    static const uint32_t v[4] = { 40, 12, 1, 88 };
    static const uint32_t b[4] = { 100, 100, 4, 100 };
    static const int64_t ev[1] = { 30 };    /* event at minute 30               */
    tape t = { v, b, 4, 0 };
    tbuf tb = { {{0,0,0}}, 0 };
    arc_wm_journey j;
    arc_wm_journey_cfg c = base_cfg(&t, &tb);
    arc_wm_advance_result ar;
    int ei = -1, ci = -1, k;

    c.events = ev; c.nevent = 1;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 30, &ar) == ARC_WM_OK);

    /* The injected event (minute 30) fires BEFORE the check at distance 20
     * (minute 40) in the trace. */
    for (k = 0; k < tb.n; k++) {
        if (tb.r[k].tag == ARC_WM_TR_EVENT && tb.r[k].a == 30) ei = k;
        if (tb.r[k].tag == ARC_WM_TR_CHECK && tb.r[k].a == 20) ci = k;
    }
    EXPECT(ei >= 0 && ci >= 0 && ei < ci);
}

/* ===================== T-WM-7 teleport ================================== */
static void test_teleport(void)
{
    static const int32_t deny[1] = { 30 };
    arc_wm_teleport_policy pol = { 1, deny, 1 };     /* resolved, deny dst {30}  */

    EXPECT(arc_wm_teleport_check(&pol, 10, 30, ARC_WM_TP_SCRIPT) == ARC_WM_EBLOCKED);
    EXPECT(arc_wm_teleport_check(&pol, 10, 20, ARC_WM_TP_SCRIPT) == ARC_WM_OK);
    EXPECT(arc_wm_teleport_check(&pol, 10, 30, ARC_WM_TP_SPELL)  == ARC_WM_EBLOCKED);

    /* Unresolved real schema => unsupported, never an empty deny-set. */
    {
        arc_wm_teleport_policy un = { 0, NULL, 0 };
        EXPECT(arc_wm_teleport_check(&un, 10, 30, ARC_WM_TP_ITEM) == ARC_WM_EUNSUPPORTED);
        EXPECT(arc_wm_teleport_check(&un, 10, 20, ARC_WM_TP_ITEM) == ARC_WM_EUNSUPPORTED);
    }
    /* Ordinary walking/world travel never routes through this policy (the port
     * only calls it for the teleport causes), so "walking to 30" is allowed by
     * construction — there is no call here. */
}

/* ===================== T-WM-10 co-op gate =============================== */
static void test_coop_gate(void)
{
    static const uint32_t v[4] = { 40, 12, 1, 88 };
    static const uint32_t b[4] = { 100, 100, 4, 100 };
    tape t = { v, b, 4, 0 };
    arc_wm_journey j;
    arc_wm_journey_cfg c = base_cfg(&t, NULL);
    arc_wm_advance_result ar;
    int p1_confirms;

    /* P1 owns the travel UI; every P2 action except global break is ignored. */
    EXPECT(arc_wm_ui_accepts(1, ARC_WM_UI_OPEN));
    EXPECT(arc_wm_ui_accepts(1, ARC_WM_UI_CONFIRM));
    EXPECT(!arc_wm_ui_accepts(0, ARC_WM_UI_OPEN));
    EXPECT(!arc_wm_ui_accepts(0, ARC_WM_UI_NAVIGATE));
    EXPECT(!arc_wm_ui_accepts(0, ARC_WM_UI_CONFIRM));
    EXPECT(!arc_wm_ui_accepts(0, ARC_WM_UI_CANCEL));
    EXPECT(!arc_wm_ui_accepts(0, ARC_WM_UI_CLOSE));
    EXPECT(arc_wm_ui_accepts(0, ARC_WM_UI_BREAK));  /* either player keeps break  */
    EXPECT(arc_wm_ui_accepts(1, ARC_WM_UI_BREAK));

    /* Replay a mixed input stream: only an accepted P1 confirm starts travel; a
     * stream of dropped P2 inputs consumes no RNG (cursor stays 0). */
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    p1_confirms = 0;
    {
        struct { int p1; arc_wm_ui_action a; } stream[5] = {
            { 0, ARC_WM_UI_OPEN }, { 0, ARC_WM_UI_CONFIRM },
            { 0, ARC_WM_UI_NAVIGATE }, { 1, ARC_WM_UI_CONFIRM },
            { 0, ARC_WM_UI_CONFIRM }
        };
        int s;
        for (s = 0; s < 5; s++) {
            if (!arc_wm_ui_accepts(stream[s].p1, stream[s].a)) continue;
            if (stream[s].a == ARC_WM_UI_CONFIRM && p1_confirms == 0) {
                p1_confirms++;
                EXPECT(arc_wm_travel_advance(&j, 30, &ar) == ARC_WM_OK);
            }
        }
    }
    EXPECT(p1_confirms == 1);               /* P1 transitions exactly once        */
    /* Three rolls happened for the single P1 journey (check1 miss, check2
     * trigger, pick); P2 noise never consumed a draw. */
    EXPECT(t.cursor == 3);
    EXPECT(ar == ARC_WM_ADV_ENCOUNTER);
}

/* ===================== T-WM-11 bounds =================================== */
static void test_bounds(void)
{
    tape t = { 0, 0, 0, 0 };
    arc_wm_journey j;
    arc_wm_journey_cfg c = base_cfg(&t, NULL);
    arc_wm_advance_result ar;
    static const int32_t neg[1] = { -5 };
    static const int64_t badck[2] = { 20, 10 };   /* not ascending               */

    /* graph: duplicate ids / sentinel id / out-of-range count / bad nmaps. */
    {
        arc_wm_area dup[2] = { { 1,0,0,NULL,0 }, { 1,0,0,NULL,0 } };
        arc_wm_area sen[1] = { { ARC_WM_NO_AREA,0,0,NULL,0 } };
        arc_wm_area bad[1] = { { 1,0,0,NULL,-1 } };
        uint8_t k[1];
        arc_wm_graph g;
        EXPECT(arc_wm_graph_init(&g, dup, 2, k) == ARC_WM_ERANGE);
        EXPECT(arc_wm_graph_init(&g, sen, 1, k) == ARC_WM_ERANGE);
        EXPECT(arc_wm_graph_init(&g, bad, 1, k) == ARC_WM_ERANGE);
        EXPECT(arc_wm_graph_init(&g, NULL, -1, k) == ARC_WM_ERANGE);
        EXPECT(arc_wm_graph_init(&g, NULL, ARC_WM_MAX_AREAS + 1, k) == ARC_WM_ERANGE);
        EXPECT(arc_wm_graph_init(NULL, dup, 2, k) == ARC_WM_EINVAL);
    }

    /* journey_start: invalid rate / trigger bound / segment / check / rng. */
    { arc_wm_journey_cfg x = c; x.rate_den = 0;
      EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_ERANGE); }
    { arc_wm_journey_cfg x = c; x.rate_num = -1;
      EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_ERANGE); }
    { arc_wm_journey_cfg x = c; x.trigger_bound = 0;
      EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_ERANGE); }
    { arc_wm_journey_cfg x = c; x.segments = neg; x.nseg = 1; x.checks = NULL;
      x.ncheck = 0; EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_ERANGE); }
    { arc_wm_journey_cfg x = c; x.checks = badck; x.ncheck = 2;
      EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_ERANGE); }
    { arc_wm_journey_cfg x = c; x.nseg = ARC_WM_MAX_SEGMENTS + 1;
      EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_ERANGE); }
    { arc_wm_journey_cfg x = c; x.rng.draw = NULL;
      EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_EINVAL); }
    EXPECT(arc_wm_journey_start(NULL, &c) == ARC_WM_EINVAL);
    EXPECT(arc_wm_journey_start(&j, NULL) == ARC_WM_EINVAL);

    /* advance: negative distance / wrong state. */
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, -1, &ar) == ARC_WM_EINVAL);
    EXPECT(arc_wm_travel_advance(&j, 1, NULL) == ARC_WM_EINVAL);
    EXPECT(arc_wm_travel_resume(&j) == ARC_WM_ESTATE);       /* not in encounter  */
    EXPECT(arc_wm_travel_cancel(&j) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 1, &ar) == ARC_WM_ESTATE); /* cancelled      */

    /* teleport: oversized deny-set / NULL policy. */
    { arc_wm_teleport_policy p = { 1, NULL, ARC_WM_MAX_DENYSET + 1 };
      EXPECT(arc_wm_teleport_check(&p, 0, 0, ARC_WM_TP_SCRIPT) == ARC_WM_ERANGE);
      EXPECT(arc_wm_teleport_check(NULL, 0, 0, ARC_WM_TP_SCRIPT) == ARC_WM_EINVAL); }

    /* charge-time overflow: a huge rate * remaining distance is rejected without mutation. */
    { arc_wm_journey_cfg x = c; x.rate_num = INT64_MAX; x.checks = NULL;
      x.ncheck = 0;
      EXPECT(arc_wm_journey_start(&j, &x) == ARC_WM_OK);
      EXPECT(arc_wm_travel_advance(&j, 30, &ar) == ARC_WM_ERANGE);
      EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0); }
}

/* ===================== Malformed adapter outputs / draws ================ */
static arc_wm_candidate bad_cands_pool[2];
static int32_t bad_ncand = 0, bad_threshold = 0;
static const arc_wm_candidate *bad_cands_ptr = NULL;

static arc_wm_status malformed_resolve(void *ud, const arc_wm_enc_ctx *ctx,
                                       arc_wm_enc_table *out)
{
    (void)ud; (void)ctx;
    out->threshold = bad_threshold;
    out->cands = bad_cands_ptr;
    out->ncand = bad_ncand;
    return ARC_WM_OK;
}

static void test_malformed_adapter_outputs(void)
{
    tape t = { 0, 0, 0, 0 };
    static const int32_t seg10[1] = { 10 };
    static const int64_t ck[1] = { 10 };
    arc_wm_journey j;
    arc_wm_journey_cfg c;
    arc_wm_advance_result ar;

    memset(&c, 0, sizeof c);
    c.segments = seg10; c.nseg = 1;
    c.rate_num = 1; c.rate_den = 1;
    c.checks = ck; c.ncheck = 1;
    c.trigger_bound = 100;
    c.enc.resolve = malformed_resolve;
    c.rng.draw = tape_draw; c.rng.ctx = &t;

    /* 1. ncand < 0 (Finding 2 & 3: fails before RNG draw or state mutation) */
    bad_ncand = -1; bad_cands_ptr = bad_cands_pool; bad_threshold = 25;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(j.state == ARC_WM_TRAVELLING);
    EXPECT(t.cursor == 0);

    /* 2. ncand > ARC_WM_MAX_CANDIDATES */
    bad_ncand = ARC_WM_MAX_CANDIDATES + 1; bad_cands_ptr = bad_cands_pool; bad_threshold = 25;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(t.cursor == 0);

    /* 3. ncand > 0 && NULL cands */
    bad_ncand = 1; bad_cands_ptr = NULL; bad_threshold = 25;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_EINVAL);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(t.cursor == 0);

    /* 4. Negative weight */
    bad_cands_pool[0] = (arc_wm_candidate){ 1, -1, 1 };
    bad_ncand = 1; bad_cands_ptr = bad_cands_pool; bad_threshold = 25;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(t.cursor == 0);

    /* 5. Invalid threshold: negative */
    bad_cands_pool[0] = (arc_wm_candidate){ 1, 10, 1 };
    bad_ncand = 1; bad_cands_ptr = bad_cands_pool; bad_threshold = -1;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(t.cursor == 0);

    /* 6. Invalid threshold: > trigger_bound */
    bad_threshold = c.trigger_bound + 1;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(t.cursor == 0);

    /* 7. Candidate id == ARC_WM_NO_MAP (Finding 4) */
    bad_cands_pool[0] = (arc_wm_candidate){ ARC_WM_NO_MAP, 10, 1 };
    bad_ncand = 1; bad_cands_ptr = bad_cands_pool; bad_threshold = 25;
    EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
    EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
    EXPECT(t.cursor == 0);

    /* 8. Out-of-bounds tdraw from RNG (Finding 4): draw >= trigger_bound */
    {
        uint32_t val[1] = { 100 }, bnd[1] = { 100 };
        tape bad_t = { val, bnd, 1, 0 };
        bad_cands_pool[0] = (arc_wm_candidate){ 1, 10, 1 };
        bad_ncand = 1; bad_cands_ptr = bad_cands_pool; bad_threshold = 25;
        c.rng.ctx = &bad_t;
        EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
        EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
        EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
        EXPECT(bad_t.cursor == 1);
    }

    /* 9. Out-of-bounds pick from RNG (Finding 4): pick >= total_w */
    {
        uint32_t val[2] = { 10, 10 }, bnd[2] = { 100, 10 };
        tape bad_t = { val, bnd, 2, 0 };
        bad_cands_pool[0] = (arc_wm_candidate){ 1, 10, 1 };
        bad_ncand = 1; bad_cands_ptr = bad_cands_pool; bad_threshold = 25;
        c.rng.ctx = &bad_t;
        EXPECT(arc_wm_journey_start(&j, &c) == ARC_WM_OK);
        EXPECT(arc_wm_travel_advance(&j, 10, &ar) == ARC_WM_ERANGE);
        EXPECT(j.pos == 0 && j.minutes == 0 && j.rem == 0 && j.next_check == 0);
        EXPECT(bad_t.cursor == 2);
    }
}

/* ===================== T-WM-12 determinism + golden ===================== */
/* The golden decision trace for the fixture journey (A->B, events=[30]):
 * check@10 draws 40 (miss) -> event@30 -> check@20 draws 12 (trigger) ->
 * pick 1 selects X -> check@30 draws 88 (miss) -> arrive at 60 min / 30 dist.
 * Integer-only ⇒ identical on x86_64 and aarch64 (the arm64 VM ctest gate runs
 * the same comparison; see B-087 remaining work). */
static const trec GOLDEN[6] = {
    { ARC_WM_TR_CHECK,   10, 40 },
    { ARC_WM_TR_EVENT,   30,  0 },
    { ARC_WM_TR_CHECK,   20, 12 },
    { ARC_WM_TR_TRIGGER,  1, ID_X },
    { ARC_WM_TR_CHECK,   30, 88 },
    { ARC_WM_TR_ARRIVE,  60, 30 }
};

/* Run the fixture journey, optionally splitting each advance into 1-unit steps
 * and injecting dropped P2 noise between steps; fill `tb` with the trace. */
static void run_fixture(tbuf *tb, int split)
{
    static const uint32_t v[4] = { 40, 12, 1, 88 };
    static const uint32_t b[4] = { 100, 100, 4, 100 };
    static const int64_t ev[1] = { 30 };
    tape t = { v, b, 4, 0 };
    arc_wm_journey j;
    arc_wm_journey_cfg c = base_cfg(&t, tb);
    arc_wm_advance_result ar = ARC_WM_ADV_PROGRESS;
    int guard = 0;

    c.events = ev; c.nevent = 1;
    if (arc_wm_journey_start(&j, &c) != ARC_WM_OK) { printf("FAIL start\n"); fails++; return; }

    while (j.state == ARC_WM_TRAVELLING || j.state == ARC_WM_ENCOUNTER) {
        if (++guard > 1000) { printf("FAIL no progress\n"); fails++; return; }
        if (j.state == ARC_WM_ENCOUNTER) { arc_wm_travel_resume(&j); continue; }
        /* P2 noise between frames must never touch the journey. */
        (void)arc_wm_ui_accepts(0, ARC_WM_UI_CONFIRM);
        if (arc_wm_travel_advance(&j, split ? 1 : 100, &ar) != ARC_WM_OK) {
            printf("FAIL advance\n"); fails++; return;
        }
        if (ar == ARC_WM_ADV_ARRIVED) break;
    }
}

static int trace_eq(const tbuf *tb, const trec *g, int n)
{
    int k;
    if (tb->n != n) return 0;
    for (k = 0; k < n; k++)
        if (tb->r[k].tag != g[k].tag || tb->r[k].a != g[k].a ||
            tb->r[k].b != g[k].b) return 0;
    return 1;
}

static void test_determinism(void)
{
    tbuf a = { {{0,0,0}}, 0 }, b2 = { {{0,0,0}}, 0 }, s = { {{0,0,0}}, 0 };

    run_fixture(&a, 0);
    run_fixture(&b2, 0);
    run_fixture(&s, 1);    /* split into 1-unit frame updates + P2 noise         */

    EXPECT(trace_eq(&a, GOLDEN, 6));                 /* equals the golden trace   */
    EXPECT(a.n == b2.n && trace_eq(&b2, a.r, a.n));  /* replay is byte-identical  */
    EXPECT(s.n == a.n && trace_eq(&s, a.r, a.n));    /* split/noise preserve it   */
}

/* ===================== T-WM-8 staged area transition ==================== */
typedef struct {
    /* Synthetic SA-10 loader state */
    const char *staged_dir;
    const char *active_dir;
    int         open_calls, view_calls;
    int         last_vx, last_vy, last_vw, last_vh;
    uint64_t    map_w, map_h;
    int         fail_resolve, fail_open_rc, fail_view_rc, block_tile;
    int32_t     entry_p1x, entry_p1y, entry_p2x, entry_p2y;

    /* Staging / publication counters */
    arc_wm_status fail_preserve;
    arc_wm_status fail_state;
    int32_t       fail_hook_id;
    arc_wm_status fail_hook_status;
    int           preserve_calls, state_calls, resolve_hook_calls;
    int           abort_calls, publish_calls;
    arc_wm_party  last_published;

    /* Step-4 hook execution log */
    struct {
        arc_wm_hook_kind kind;
        int32_t          id, dst_area, dst_map;
    } hlog[16];
    int nhlog;

    arc_wm_sa10_adapter sa10;
} trans_fixture;

static arc_wm_status tf_resolve_entry(void *ud, int32_t dst_area, int32_t dst_map,
                                      int32_t entry_id, const char **out_dir,
                                      arc_wm_entry_pos *out_pos)
{
    trans_fixture *tf = (trans_fixture *)ud;
    (void)dst_area; (void)entry_id;
    if (tf->fail_resolve) return ARC_WM_ENOTFOUND;
    if (dst_map == 20) *out_dir = "maps\\area_b";
    else if (dst_map == 30) *out_dir = "maps\\area_c";
    else return ARC_WM_ENOTFOUND;
    out_pos->p1_x = tf->entry_p1x;
    out_pos->p1_y = tf->entry_p1y;
    out_pos->p2_x = tf->entry_p2x;
    out_pos->p2_y = tf->entry_p2y;
    return ARC_WM_OK;
}

static int tf_sa10_open(void *loader, const char *map_dir)
{
    trans_fixture *tf = (trans_fixture *)loader;
    tf->open_calls++;
    if (tf->fail_open_rc < 0) return tf->fail_open_rc;
    tf->staged_dir = map_dir;
    return 0;
}

static int tf_sa10_view(void *loader, int x0, int y0, int w, int h)
{
    trans_fixture *tf = (trans_fixture *)loader;
    tf->view_calls++;
    if (tf->fail_view_rc < 0) return tf->fail_view_rc;
    tf->last_vx = x0; tf->last_vy = y0;
    tf->last_vw = w;  tf->last_vh = h;
    return 4;
}

static uint64_t tf_sa10_width(const void *loader)
{
    return ((const trans_fixture *)loader)->map_w;
}
static uint64_t tf_sa10_height(const void *loader)
{
    return ((const trans_fixture *)loader)->map_h;
}
static int tf_sa10_walkable(const void *loader, int tx, int ty)
{
    const trans_fixture *tf = (const trans_fixture *)loader;
    (void)tx; (void)ty;
    return !tf->block_tile;
}

static arc_wm_status tf_preserve(void *ud, int32_t src_area, int32_t src_map)
{
    trans_fixture *tf = (trans_fixture *)ud;
    (void)src_area; (void)src_map;
    tf->preserve_calls++;
    return tf->fail_preserve;
}

static arc_wm_status tf_stage_map(void *ud, int32_t dst_area, int32_t dst_map,
                                  int32_t entry_id, arc_wm_entry_pos *out_pos)
{
    trans_fixture *tf = (trans_fixture *)ud;
    return arc_wm_sa10_stage_map(&tf->sa10, dst_area, dst_map, entry_id, out_pos);
}

static arc_wm_status tf_stage_state(void *ud, int32_t dst_area, int32_t dst_map,
                                    const arc_wm_entry_pos *pos)
{
    trans_fixture *tf = (trans_fixture *)ud;
    (void)dst_area; (void)dst_map; (void)pos;
    tf->state_calls++;
    return tf->fail_state;
}

static arc_wm_status tf_resolve_hook(void *ud, const arc_wm_trans_hook *hook,
                                     int32_t dst_area, int32_t dst_map)
{
    trans_fixture *tf = (trans_fixture *)ud;
    (void)dst_area; (void)dst_map;
    tf->resolve_hook_calls++;
    if (tf->fail_hook_status != ARC_WM_OK && hook->id == tf->fail_hook_id)
        return tf->fail_hook_status;
    return ARC_WM_OK;
}

static void tf_abort(void *ud)
{
    trans_fixture *tf = (trans_fixture *)ud;
    tf->staged_dir = NULL;
    tf->abort_calls++;
}

static void tf_publish(void *ud, const arc_wm_party *party)
{
    trans_fixture *tf = (trans_fixture *)ud;
    tf->active_dir = tf->staged_dir;
    tf->staged_dir = NULL;
    tf->publish_calls++;
    tf->last_published = *party;
}

static void tf_hook_fn(void *ud, arc_wm_hook_kind kind, int32_t id,
                       int32_t dst_area, int32_t dst_map)
{
    trans_fixture *tf = (trans_fixture *)ud;
    if (tf->nhlog < 16) {
        tf->hlog[tf->nhlog].kind     = kind;
        tf->hlog[tf->nhlog].id       = id;
        tf->hlog[tf->nhlog].dst_area = dst_area;
        tf->hlog[tf->nhlog].dst_map  = dst_map;
        tf->nhlog++;
    }
}

static void init_trans_fixture(trans_fixture *tf)
{
    memset(tf, 0, sizeof(*tf));
    tf->active_dir = "maps\\area_a";
    tf->map_w = 64; tf->map_h = 64;
    tf->entry_p1x = 14; tf->entry_p1y = 18;
    tf->entry_p2x = 15; tf->entry_p2y = 18;
    tf->sa10.loader        = tf;
    tf->sa10.ud            = tf;
    tf->sa10.resolve_entry = tf_resolve_entry;
    tf->sa10.open          = tf_sa10_open;
    tf->sa10.view          = tf_sa10_view;
    tf->sa10.width         = tf_sa10_width;
    tf->sa10.height        = tf_sa10_height;
    tf->sa10.walkable      = tf_sa10_walkable;
    tf->sa10.view_w        = 15;
    tf->sa10.view_h        = 11;
    tf->sa10.check_p2_pos  = 1;
}

static void test_transition(void)
{
    static const int32_t mapsA[1] = { 10 }, mapsB[1] = { 20 }, mapsC[1] = { 30 };
    arc_wm_area areas[3] = {
        { 1, 0, 0, mapsA, 1 }, { 2, 5, 0, mapsB, 1 }, { 3, 9, 0, mapsC, 1 }
    };
    uint8_t known[1];
    arc_wm_graph g;
    arc_wm_party party;
    trans_fixture tf;
    arc_wm_trans_ops ops;
    arc_wm_trans_hook hooks[3];
    arc_wm_trans_req req;

    EXPECT(arc_wm_graph_init(&g, areas, 3, known) == ARC_WM_OK);
    EXPECT(arc_wm_mark_known(&g, 1) == ARC_WM_OK);
    g.cur_area = 1; g.cur_map = 10;

    party.area_id = 1; party.map_id = 10;
    party.p1_x = 5;    party.p1_y = 6;
    party.p2_x = 5;    party.p2_y = 7;
    party.p2_present = 1;
    party.transitions = 0;

    init_trans_fixture(&tf);
    memset(&ops, 0, sizeof(ops));
    ops.ud              = &tf;
    ops.preserve_source = tf_preserve;
    ops.stage_map       = tf_stage_map;
    ops.stage_state     = tf_stage_state;
    ops.resolve_hook    = tf_resolve_hook;
    ops.abort_staging   = tf_abort;
    ops.publish         = tf_publish;

    hooks[0] = (arc_wm_trans_hook){ ARC_WM_HOOK_DISCOVERY, ARC_WM_NO_AREA, tf_hook_fn, &tf };
    hooks[1] = (arc_wm_trans_hook){ ARC_WM_HOOK_FOG,       200,            tf_hook_fn, &tf };
    hooks[2] = (arc_wm_trans_hook){ ARC_WM_HOOK_SCRIPT,    27,             tf_hook_fn, &tf };

    req.dst_area = 2;
    req.dst_map  = 20;
    req.entry_id = 0;
    req.hooks    = hooks;
    req.nhooks   = 3;

    /* 1. Injected SA-10 map-load failure during staging (corrupt map open) =>
     * reported during staging, source retained, no publication, no hooks. */
    tf.fail_open_rc = -2;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_ERANGE);
    EXPECT(g.cur_area == 1 && g.cur_map == 10);
    EXPECT(!arc_wm_is_known(&g, 2));
    EXPECT(party.area_id == 1 && party.map_id == 10);
    EXPECT(party.p1_x == 5 && party.p1_y == 6 && party.p2_x == 5 && party.p2_y == 7);
    EXPECT(party.transitions == 0);
    EXPECT(tf.publish_calls == 0 && tf.nhlog == 0 && tf.abort_calls == 1);
    EXPECT(strcmp(tf.active_dir, "maps\\area_a") == 0);
    tf.fail_open_rc = 0;

    /* 2. Injected SA-10 sector-view failure / blocked entry tile / out-of-bounds
     * entry coordinates during staging => all retain source without publishing. */
    tf.fail_view_rc = -2;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_ERANGE);
    EXPECT(g.cur_area == 1 && g.cur_map == 10 && party.transitions == 0);
    EXPECT(tf.publish_calls == 0 && tf.nhlog == 0);
    tf.fail_view_rc = 0;

    tf.block_tile = 1;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_EBLOCKED);
    EXPECT(g.cur_area == 1 && g.cur_map == 10 && party.transitions == 0);
    EXPECT(tf.publish_calls == 0 && tf.nhlog == 0);
    tf.block_tile = 0;

    tf.entry_p1x = 99;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_ERANGE);
    EXPECT(g.cur_area == 1 && g.cur_map == 10 && party.transitions == 0);
    EXPECT(tf.publish_calls == 0 && tf.nhlog == 0);
    tf.entry_p1x = 14;

    /* 3. Injected source-preservation failure (step 1) => aborts before stage_map. */
    tf.fail_preserve = ARC_WM_ERANGE;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_ERANGE);
    EXPECT(g.cur_area == 1 && g.cur_map == 10 && party.transitions == 0);
    EXPECT(tf.publish_calls == 0 && tf.nhlog == 0);
    tf.fail_preserve = ARC_WM_OK;

    /* 4. Injected destination-state failure (step 2b: SA-17 / SA-12 decode) =>
     * reported during staging, staged map aborted, source retained, no hooks. */
    tf.fail_state = ARC_WM_ERANGE;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_ERANGE);
    EXPECT(g.cur_area == 1 && g.cur_map == 10 && !arc_wm_is_known(&g, 2));
    EXPECT(party.area_id == 1 && party.map_id == 10 && party.transitions == 0);
    EXPECT(tf.publish_calls == 0 && tf.nhlog == 0 && tf.staged_dir == NULL);
    tf.fail_state = ARC_WM_OK;

    /* 5. Injected hook-resolution failure (step 2c) => reported during staging,
     * source retained, no publication, no step-4 hooks executed. */
    tf.fail_hook_id     = 27;
    tf.fail_hook_status = ARC_WM_EUNSUPPORTED;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_EUNSUPPORTED);
    EXPECT(g.cur_area == 1 && g.cur_map == 10 && !arc_wm_is_known(&g, 2));
    EXPECT(party.area_id == 1 && party.map_id == 10 && party.transitions == 0);
    EXPECT(tf.publish_calls == 0 && tf.nhlog == 0 && tf.staged_dir == NULL);
    tf.fail_hook_status = ARC_WM_OK;

    /* 6. Successful transition to Area B (map 20): moves whole party (P1 + P2)
     * atomically once, publishes once, and invokes hooks in exact order. */
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_OK);
    EXPECT(g.cur_area == 2 && g.cur_map == 20);
    EXPECT(arc_wm_is_known(&g, 2));
    EXPECT(party.area_id == 2 && party.map_id == 20);
    EXPECT(party.p1_x == 14 && party.p1_y == 18);
    EXPECT(party.p2_x == 15 && party.p2_y == 18);
    EXPECT(party.transitions == 1);
    EXPECT(tf.publish_calls == 1);
    EXPECT(strcmp(tf.active_dir, "maps\\area_b") == 0);
    EXPECT(tf.nhlog == 3);
    EXPECT(tf.hlog[0].kind == ARC_WM_HOOK_DISCOVERY && tf.hlog[0].dst_map == 20);
    EXPECT(tf.hlog[1].kind == ARC_WM_HOOK_FOG       && tf.hlog[1].id == 200);
    EXPECT(tf.hlog[2].kind == ARC_WM_HOOK_SCRIPT    && tf.hlog[2].id == 27);

    /* 7. Zero-hook transition to Area C (map 30): does NOT auto-discover C or
     * auto-fire NewSector (§6). */
    req.dst_area = 3; req.dst_map = 30;
    req.hooks = NULL; req.nhooks = 0;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_OK);
    EXPECT(g.cur_area == 3 && g.cur_map == 30 && party.transitions == 2);
    EXPECT(!arc_wm_is_known(&g, 3));
    EXPECT(tf.publish_calls == 2 && tf.nhlog == 3);

    /* 8. Invalid transition args/targets fail before staging callbacks. */
    req.dst_area = 99; req.dst_map = 30;
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_ENOTFOUND);
    req.dst_area = 3; req.dst_map = 20; /* map 20 is not in Area C's maps */
    EXPECT(arc_wm_transition(&g, &party, &req, &ops) == ARC_WM_ENOTFOUND);
    EXPECT(party.transitions == 2 && tf.publish_calls == 2);
}

/* ===================== T-WM-9 persistence =============================== */
static void test_persistence(void)
{
    static const int32_t mapsA[1] = { 10 }, mapsB[1] = { 20 }, mapsC[1] = { 30 };
    arc_wm_area areas[3] = {
        { 1, 0, 0, mapsA, 1 }, { 2, 5, 0, mapsB, 1 }, { 3, 9, 0, mapsC, 1 }
    };
    static const uint32_t v[4] = { 40, 12, 1, 88 };
    static const uint32_t b[4] = { 100, 100, 4, 100 };
    static const int64_t ev[1] = { 30 };
    static const uint8_t vanilla_init[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF
    };
    uint8_t vanilla_buf[16];
    uint8_t known1[1], known2[1];
    arc_wm_graph g1, g2;
    tape t1 = { v, b, 4, 0 }, t2 = { v, b, 4, 0 };
    arc_wm_journey j1, j2;
    arc_wm_journey_cfg c1;
    arc_wm_advance_result ar;
    arc_wm_enc_hist hist1[2] = { { ID_X, 1, 15 }, { ID_Y, 2, 0 } };
    arc_wm_enc_hist hist2[4];
    arc_wm_enc_state es1, es2;
    int32_t seg_buf[4];
    int64_t ck_buf[4], ev_buf[4];
    arc_wm_save_src src;
    arc_wm_save_dst dst;
    uint8_t blob[512], blob2[512];
    size_t need_len = 0, need_len2 = 0, vlen_out = 0, k;
    const uint8_t *vraw_out = NULL;
    int has_j = 0, has_e = 0;

    memcpy(vanilla_buf, vanilla_init, sizeof(vanilla_buf));

    /* Set up graph (A & B known, C unknown; party in A / map 10). */
    EXPECT(arc_wm_graph_init(&g1, areas, 3, known1) == ARC_WM_OK);
    EXPECT(arc_wm_mark_known(&g1, 1) == ARC_WM_OK);
    EXPECT(arc_wm_mark_known(&g1, 2) == ARC_WM_OK);
    g1.cur_area = 1; g1.cur_map = 10;

    /* Advance fixture journey to check 2 encounter suspension (T-WM-3 state). */
    c1 = base_cfg(&t1, NULL);
    c1.events = ev; c1.nevent = 1;
    c1.enc.ctx = (arc_wm_enc_ctx){ 3, 4, 5, 6 };
    EXPECT(arc_wm_journey_start(&j1, &c1) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j1, 30, &ar) == ARC_WM_OK);
    EXPECT(ar == ARC_WM_ADV_ENCOUNTER && j1.pos == 20 && j1.minutes == 40);
    EXPECT(t1.cursor == 3 && j1.enc_selected == ID_X);

    es1.rng_seed   = 1234u;
    es1.rng_cursor = t1.cursor;
    es1.active_id  = j1.enc_selected;
    es1.hist       = hist1;
    es1.nhist      = 2;

    src.graph       = &g1;
    src.journey     = &j1;
    src.enc         = &es1;
    src.vanilla_raw = vanilla_buf;
    src.vanilla_len = sizeof(vanilla_buf);

    /* Size query + short-buffer rejection (with guard bytes verifying no write
     * past cap even when many fields follow the first overflow) + full pack. */
    EXPECT(arc_wm_save_pack(&src, NULL, 0, &need_len) == ARC_WM_OK);
    EXPECT(need_len > 0 && need_len <= sizeof(blob));
    for (k = 0; k < need_len; k++) {
        size_t g;
        int guard_ok = 1;
        memset(blob2, 0xA5, sizeof(blob2));
        need_len2 = 0;
        EXPECT(arc_wm_save_pack(&src, blob2, k, &need_len2) == ARC_WM_ERANGE);
        EXPECT(need_len2 == need_len);
        for (g = k; g < sizeof(blob2); g++) {
            if (blob2[g] != 0xA5u) { guard_ok = 0; break; }
        }
        EXPECT(guard_ok);
    }
    EXPECT(arc_wm_save_pack(&src, blob, sizeof(blob), &need_len2) == ARC_WM_OK);
    EXPECT(need_len2 == need_len);

    /* Unpack into fresh caller-owned structures. */
    EXPECT(arc_wm_graph_init(&g2, areas, 3, known2) == ARC_WM_OK);
    memset(&j2, 0, sizeof(j2));
    memset(&es2, 0, sizeof(es2));
    memset(&dst, 0, sizeof(dst));
    dst.graph           = &g2;
    dst.journey         = &j2;
    dst.has_journey_out = &has_j;
    dst.segments        = seg_buf; dst.seg_cap   = 4;
    dst.checks          = ck_buf;  dst.check_cap = 4;
    dst.events          = ev_buf;  dst.event_cap = 4;
    dst.enc_hook.resolve= xy_resolve;
    dst.rng_hook.draw   = tape_draw; dst.rng_hook.ctx = &t2;
    dst.enc             = &es2;
    dst.has_enc_out     = &has_e;
    dst.hist            = hist2;   dst.hist_cap  = 4;
    dst.vanilla_raw_out = &vraw_out;
    dst.vanilla_len_out = &vlen_out;

    EXPECT(arc_wm_save_unpack(blob, need_len, &dst) == ARC_WM_OK);
    EXPECT(has_j == 1 && has_e == 1);

    /* Known set + current place round-tripped. */
    EXPECT(arc_wm_is_known(&g2, 1) && arc_wm_is_known(&g2, 2));
    EXPECT(!arc_wm_is_known(&g2, 3));
    EXPECT(g2.cur_area == 1 && g2.cur_map == 10);

    /* Route / cursor / remainder / encounter state round-tripped. */
    EXPECT(j2.state == ARC_WM_ENCOUNTER);
    EXPECT(j2.total == 30 && j2.pos == 20 && j2.minutes == 40 && j2.rem == 0);
    EXPECT(j2.next_check == 2 && j2.next_event == 1);
    EXPECT(j2.enc_selected == ID_X);
    EXPECT(j2.cfg.enc.ctx.terrain == 3 && j2.cfg.enc.ctx.party == 6);
    EXPECT(es2.rng_seed == 1234u && es2.rng_cursor == 3 && es2.active_id == ID_X);
    EXPECT(es2.nhist == 2);
    EXPECT(es2.hist[0].candidate_id == ID_X && es2.hist[0].count == 1 &&
           es2.hist[0].cooldown_minutes == 15);
    EXPECT(es2.hist[1].candidate_id == ID_Y && es2.hist[1].count == 2 &&
           es2.hist[1].cooldown_minutes == 0);

    /* Opaque vanilla payload is byte-identical and source vanilla_buf untouched. */
    EXPECT(vlen_out == sizeof(vanilla_init) && vraw_out != NULL);
    EXPECT(memcmp(vraw_out, vanilla_init, sizeof(vanilla_init)) == 0);
    EXPECT(memcmp(vanilla_buf, vanilla_init, sizeof(vanilla_init)) == 0);

    /* Re-packing the unpacked state produces a byte-identical blob. */
    {
        arc_wm_save_src src2 = { &g2, &j2, &es2, vraw_out, vlen_out };
        EXPECT(arc_wm_save_pack(&src2, blob2, sizeof(blob2), &need_len2) == ARC_WM_OK);
        EXPECT(need_len2 == need_len && memcmp(blob, blob2, need_len) == 0);
    }

    /* Resume the deserialized journey from the restored RNG cursor: completes
     * T-WM-4 identically (check 3 draws 88, arrives at 60 min / 30 dist). */
    t2.cursor = es2.rng_cursor;
    EXPECT(arc_wm_travel_resume(&j2) == ARC_WM_OK);
    EXPECT(arc_wm_travel_advance(&j2, 100, &ar) == ARC_WM_OK);
    EXPECT(ar == ARC_WM_ADV_ARRIVED && j2.pos == 30 && j2.minutes == 60);
    EXPECT(t2.cursor == 4);

    /* Fractional-rate remainder (3/2) survives save -> load -> resume (T-WM-2b). */
    {
        static const int32_t seg5[1] = { 5 };
        tape tf1 = { 0, 0, 0, 0 }, tf2 = { 0, 0, 0, 0 };
        arc_wm_journey jf1, jf2;
        arc_wm_journey_cfg cf;
        uint8_t fblob[256];
        size_t flen = 0;

        memset(&cf, 0, sizeof(cf));
        cf.segments = seg5; cf.nseg = 1;
        cf.rate_num = 3; cf.rate_den = 2;
        cf.trigger_bound = 100;
        cf.rng.draw = tape_draw; cf.rng.ctx = &tf1;

        EXPECT(arc_wm_journey_start(&jf1, &cf) == ARC_WM_OK);
        EXPECT(arc_wm_travel_advance(&jf1, 3, &ar) == ARC_WM_OK);
        EXPECT(jf1.pos == 3 && jf1.minutes == 4 && jf1.rem == 1);

        src.journey = &jf1; src.enc = NULL;
        src.vanilla_raw = NULL; src.vanilla_len = 0;
        EXPECT(arc_wm_save_pack(&src, fblob, sizeof(fblob), &flen) == ARC_WM_OK);

        dst.journey = &jf2; dst.enc = NULL;
        dst.rng_hook.ctx = &tf2;
        EXPECT(arc_wm_save_unpack(fblob, flen, &dst) == ARC_WM_OK);
        EXPECT(jf2.pos == 3 && jf2.minutes == 4 && jf2.rem == 1);
        EXPECT(arc_wm_travel_advance(&jf2, 2, &ar) == ARC_WM_OK);
        EXPECT(ar == ARC_WM_ADV_ARRIVED && jf2.pos == 5 &&
               jf2.minutes == 7 && jf2.rem == 1);
    }

    /* Truncation / corruption / trailing-byte checks leave dst untouched. */
    dst.journey = &j2; dst.enc = &es2;
    g2.cur_area = 1; g2.cur_map = 10;
    for (k = 0; k < need_len; k++) {
        EXPECT(arc_wm_save_unpack(blob, k, &dst) != ARC_WM_OK);
        EXPECT(g2.cur_area == 1 && g2.cur_map == 10);
    }
    blob[need_len] = 0x00;
    EXPECT(arc_wm_save_unpack(blob, need_len + 1, &dst) == ARC_WM_ERANGE);

    memcpy(blob2, blob, need_len);
    blob2[0] ^= 0xFFu; /* bad magic */
    EXPECT(arc_wm_save_unpack(blob2, need_len, &dst) == ARC_WM_EINVAL);

    memcpy(blob2, blob, need_len);
    blob2[4] = 99u;    /* unsupported version */
    EXPECT(arc_wm_save_unpack(blob2, need_len, &dst) == ARC_WM_EUNSUPPORTED);

    /* Non-zero unused high bits in saved known bitset rejected. */
    memcpy(blob2, blob, need_len);
    blob2[32] |= 0x80u; /* known byte is at offset 32 (8 hdr + 12 graph + 12 area ids) */
    EXPECT(arc_wm_save_unpack(blob2, need_len, &dst) == ARC_WM_ERANGE);

    /* Insufficient caller array capacities rejected without mutating dst. */
    dst.seg_cap = 0; /* journey has 1 segment */
    EXPECT(arc_wm_save_unpack(blob, need_len, &dst) == ARC_WM_ERANGE);
    dst.seg_cap = 4;

    dst.check_cap = 2; /* journey has 3 checks */
    EXPECT(arc_wm_save_unpack(blob, need_len, &dst) == ARC_WM_ERANGE);
    dst.check_cap = 4;

    dst.hist_cap = 1; /* enc has 2 history entries */
    EXPECT(arc_wm_save_unpack(blob, need_len, &dst) == ARC_WM_ERANGE);
    dst.hist_cap = 4;

    /* Corrupt journey time/remainder invariant rejected by pack. */
    j2.rem = 1; /* rate_num=2, rate_den=1 => rem must be 0 */
    src.journey = &j2; src.enc = &es2;
    EXPECT(arc_wm_save_pack(&src, blob2, sizeof(blob2), &need_len2) == ARC_WM_ERANGE);
}

int main(void)
{
    test_graph_discovery();
    test_time_no_encounter();
    test_unsupported_encounter();
    test_fractional_rate();
    test_interrupt_resume();
    test_weights();
    test_weight_overflow();
    test_scheduling();
    test_teleport();
    test_transition();
    test_persistence();
    test_coop_gate();
    test_bounds();
    test_malformed_adapter_outputs();
    test_determinism();
    if (fails) { printf("test_worldmap: %d FAILED\n", fails); return 1; }
    printf("test_worldmap: OK\n");
    return 0;
}
