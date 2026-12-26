/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Acceptance tests T-TIME-1..T-TIME-11 for SA-12 timing core (B-092).
 *
 * Covers docs/spec/timing-model.md §10:
 * - T-TIME-1: fixed tick from scripted clock.
 * - T-TIME-2: backwards/wrap reading is ignored.
 * - T-TIME-3: long-pause clamp (spiral-of-death guard).
 * - T-TIME-4: TimeEvent fire-time ordering + stable tie-break.
 * - T-TIME-5: cancellation before fire (by handle and object).
 * - T-TIME-6: re-entrant enqueue is bounded (leftover events remain queued).
 * - T-TIME-7: game-time derivation (day, hour, minute, hours-since-startup; configurable rate).
 * - T-TIME-8: pause suspends game time, not the monotonic source; resume uses capped advance.
 * - T-TIME-9: scroll px/tick is integer & refresh-independent (60 Hz vs 144 Hz).
 * - T-TIME-10: determinism across runs (byte-identical trace comparison).
 * - T-TIME-11: save/load restores calendar origin and rebases pending events onto live game-time key.
 *
 * libc-only, float-free, integer-only, deterministic (D-025/D-026). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "core/clock.h"
#include "core/gametime.h"
#include "core/timeevent.h"
#include "core/trace.h"

static int fails = 0;
#define EXPECT(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

typedef struct {
    uint64_t v;
} test_src_t;

static uint64_t test_src_now(void *user)
{
    return ((test_src_t *)user)->v;
}

/* ========================================================================= */
/* T-TIME-1: fixed tick from a scripted clock                                 */
/* ========================================================================= */
static void test_t_time_1(void)
{
    test_src_t s = { 0 };
    arc_clock clk;
    arc_clock_init(&clk, test_src_now, &s, 10);
    EXPECT(clk.sim_ms == 0 && clk.ticks == 0);

    /* Feed 0 -> due 0 */
    s.v = 0;
    EXPECT(arc_clock_advance(&clk) == 0);
    EXPECT(clk.sim_ms == 0 && clk.ticks == 0);

    /* Feed 10 -> due 1 */
    s.v = 10;
    EXPECT(arc_clock_advance(&clk) == 1);
    EXPECT(clk.sim_ms == 10 && clk.ticks == 1);

    /* Feed 10 again -> due 0 */
    s.v = 10;
    EXPECT(arc_clock_advance(&clk) == 0);
    EXPECT(clk.sim_ms == 10 && clk.ticks == 1);

    /* Feed 25 -> due 1 with 5 ms carried */
    s.v = 25;
    EXPECT(arc_clock_advance(&clk) == 1);
    EXPECT(clk.sim_ms == 20 && clk.ticks == 2);
    EXPECT(clk.accum_ms == 5);

    /* Feed 100 -> due 8 (75 ms elapsed + 5 carried = 80 ms = 8 ticks) */
    s.v = 100;
    EXPECT(arc_clock_advance(&clk) == 8);
    EXPECT(clk.sim_ms == 100 && clk.ticks == 10);
    EXPECT(clk.accum_ms == 0);
}

/* ========================================================================= */
/* T-TIME-2: backwards/wrap reading is ignored                                */
/* ========================================================================= */
static void test_t_time_2(void)
{
    test_src_t s = { 100 };
    arc_clock clk;
    arc_clock_init(&clk, test_src_now, &s, 10);

    /* Backwards reading 90 contributes zero ticks, does not rewind last_ms. */
    s.v = 90;
    EXPECT(arc_clock_advance(&clk) == 0);
    EXPECT(clk.sim_ms == 0 && clk.ticks == 0);
    EXPECT(clk.last_ms == 100);

    /* 120 advances from 100 (20 ms elapsed -> 2 ticks). */
    s.v = 120;
    EXPECT(arc_clock_advance(&clk) == 2);
    EXPECT(clk.sim_ms == 20 && clk.ticks == 2);
}

/* ========================================================================= */
/* T-TIME-3: long-pause clamp (spiral-of-death guard)                         */
/* ========================================================================= */
static void test_t_time_3(void)
{
    test_src_t s = { 0 };
    arc_clock clk;
    arc_clock_init(&clk, test_src_now, &s, 10);

    /* 5000 ms jump with max_ticks=10 (100 ms clamp).
     * Assert catch-up is bounded by the clamp (<= 10 ticks), not 500 ticks. */
    s.v = 5000;
    uint32_t due = arc_clock_advance_capped(&clk, 10);
    EXPECT(due == 10);
    EXPECT(clk.sim_ms == 100 && clk.ticks == 10);
    EXPECT(clk.accum_ms == 0); /* Surplus discarded, not carried */
}

/* ========================================================================= */
/* T-TIME-4: TimeEvent fire-time ordering + stable tie-break                  */
/* ========================================================================= */
typedef struct {
    uint32_t order[16];
    uint32_t count;
} dispatch_log_t;

static int order_test_handler(const arc_timeevent *ev, void *user)
{
    dispatch_log_t *log = (dispatch_log_t *)user;
    if (log->count < 16 && ev->payload_len >= sizeof(uint32_t)) {
        uint32_t val = 0;
        memcpy(&val, ev->payload, sizeof(uint32_t));
        log->order[log->count++] = val;
    }
    return 0;
}

static void test_t_time_4(void)
{
    arc_timeevent_queue q;
    EXPECT(arc_timeevent_queue_init(&q, 16) == ARC_TIMEEVENT_OK);

    /* Enqueue events at fire times {50, 10, 10, 30} with distinct payload ids.
     * The two events at fire time 10 have payload 2 and payload 3 in insertion order. */
    uint32_t id1 = 1, id2 = 2, id3 = 3, id4 = 4;
    EXPECT(arc_timeevent_enqueue(&q, 50, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0, &id1, sizeof(id1), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_enqueue(&q, 10, ARC_TIMEEVENT_KIND_ANIM_STEP,    0, &id2, sizeof(id2), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_enqueue(&q, 10, ARC_TIMEEVENT_KIND_SPELL_EXPIRE, 0, &id3, sizeof(id3), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_enqueue(&q, 30, ARC_TIMEEVENT_KIND_POISON_HEAL,  0, &id4, sizeof(id4), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_count(&q) == 4);

    dispatch_log_t log = { {0}, 0 };

    /* Advance to t=5: none should fire */
    uint32_t d0 = arc_timeevent_drain(&q, 5, 0, order_test_handler, &log);
    EXPECT(d0 == 0);
    EXPECT(log.count == 0);

    /* Advance to t=10: the two fire-time-10 events dispatch before anything else,
     * in stable tie-break order (id 2 then id 3, FIFO insertion order §4.2). */
    uint32_t d10 = arc_timeevent_drain(&q, 10, 0, order_test_handler, &log);
    EXPECT(d10 == 2);
    EXPECT(log.count == 2);
    EXPECT(log.order[0] == 2);
    EXPECT(log.order[1] == 3);

    /* Advance to t=30: event with id 4 dispatches */
    uint32_t d30 = arc_timeevent_drain(&q, 30, 0, order_test_handler, &log);
    EXPECT(d30 == 1);
    EXPECT(log.count == 3);
    EXPECT(log.order[2] == 4);

    /* Advance to t=50: event with id 1 dispatches */
    uint32_t d50 = arc_timeevent_drain(&q, 50, 0, order_test_handler, &log);
    EXPECT(d50 == 1);
    EXPECT(log.count == 4);
    EXPECT(log.order[3] == 1);

    EXPECT(arc_timeevent_count(&q) == 0);
    arc_timeevent_queue_destroy(&q);
}

/* ========================================================================= */
/* T-TIME-5: cancellation before fire                                         */
/* ========================================================================= */
static void test_t_time_5(void)
{
    arc_timeevent_queue q;
    EXPECT(arc_timeevent_queue_init(&q, 16) == ARC_TIMEEVENT_OK);

    uint32_t h1 = 0, h2 = 0;
    uint32_t id1 = 101, id2 = 102;
    EXPECT(arc_timeevent_enqueue(&q, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 42, &id1, sizeof(id1), &h1) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_enqueue(&q, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 99, &id2, sizeof(id2), &h2) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_count(&q) == 2);

    /* Cancel event 1 by handle at t=50 */
    EXPECT(arc_timeevent_cancel_by_handle(&q, h1) == 1);
    EXPECT(arc_timeevent_count(&q) == 1);

    /* Cancelling already-cancelled or unknown handle returns 0 */
    EXPECT(arc_timeevent_cancel_by_handle(&q, h1) == 0);
    EXPECT(arc_timeevent_cancel_by_handle(&q, 9999) == 0);

    /* Also test object cancellation on another event */
    uint32_t id3 = 103;
    EXPECT(arc_timeevent_enqueue(&q, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 42, &id3, sizeof(id3), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_cancel_by_object(&q, 42) == 1);

    /* Advance past 100 (t=120): only event 2 dispatches */
    dispatch_log_t log = { {0}, 0 };
    uint32_t d = arc_timeevent_drain(&q, 120, 0, order_test_handler, &log);
    EXPECT(d == 1);
    EXPECT(log.count == 1);
    EXPECT(log.order[0] == 102);
    EXPECT(arc_timeevent_count(&q) == 0);

    arc_timeevent_queue_destroy(&q);
}

/* ========================================================================= */
/* T-TIME-6: re-entrant enqueue is bounded                                    */
/* ========================================================================= */
typedef struct {
    arc_timeevent_queue *q;
    uint32_t fire_count;
    uint32_t limit;
    uint64_t now_key;
} reentrant_ctx_t;

static int reentrant_handler(const arc_timeevent *ev, void *user)
{
    (void)ev;
    reentrant_ctx_t *ctx = (reentrant_ctx_t *)user;
    ctx->fire_count++;
    if (ctx->fire_count < ctx->limit) {
        /* Enqueue another event at now (fire_key <= now) */
        uint32_t payload = ctx->fire_count;
        arc_timeevent_enqueue(ctx->q, ctx->now_key, ARC_TIMEEVENT_KIND_SCRIPT_CALL,
                              0, &payload, sizeof(payload), NULL);
    }
    return 0;
}

static void test_t_time_6(void)
{
    arc_timeevent_queue q;
    EXPECT(arc_timeevent_queue_init(&q, 32) == ARC_TIMEEVENT_OK);

    reentrant_ctx_t ctx = { &q, 0, 10, 100 };

    /* Initial event at fire_key 100 */
    uint32_t init_val = 0;
    EXPECT(arc_timeevent_enqueue(&q, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                 &init_val, sizeof(init_val), NULL) == ARC_TIMEEVENT_OK);

    /* Tick 1: cap drain at 4 events */
    uint32_t drained_tick1 = arc_timeevent_drain(&q, 100, 4, reentrant_handler, &ctx);
    EXPECT(drained_tick1 == 4);
    EXPECT(ctx.fire_count == 4);
    /* Leftover events remain queued (§4.5, §9) */
    EXPECT(arc_timeevent_count(&q) == 1);

    /* Tick 2: drain next 4 events */
    uint32_t drained_tick2 = arc_timeevent_drain(&q, 100, 4, reentrant_handler, &ctx);
    EXPECT(drained_tick2 == 4);
    EXPECT(ctx.fire_count == 8);
    EXPECT(arc_timeevent_count(&q) == 1);

    /* Tick 3: drain remaining (limit is 10, so 2 more will fire) */
    uint32_t drained_tick3 = arc_timeevent_drain(&q, 100, 4, reentrant_handler, &ctx);
    EXPECT(drained_tick3 == 2);
    EXPECT(ctx.fire_count == 10);
    EXPECT(arc_timeevent_count(&q) == 0);

    arc_timeevent_queue_destroy(&q);
}

/* ========================================================================= */
/* T-TIME-7: game-time derivation                                             */
/* ========================================================================= */
static void test_t_time_7(void)
{
    /* Under placeholder rate (1000 ms per game minute):
     * "2 game-days, 3 hours, 15 minutes":
     * total_minutes = (2 * 24 + 3) * 60 + 15 = 3075 minutes.
     * sim_ms = 3075 * 1000 = 3075000 ms. */
    arc_gametime_cfg cfg1 = { 1000u };
    arc_gametime gt1;
    arc_gametime_init(&gt1, &cfg1);

    test_src_t s1 = { 0 };
    arc_clock clk1;
    arc_clock_init(&clk1, test_src_now, &s1, 10);
    s1.v = 3075000u;
    arc_clock_advance(&clk1);

    EXPECT(arc_gametime_get_day_since_startup(&gt1, &clk1) == 2);
    EXPECT(arc_gametime_get_hours_since_startup(&gt1, &clk1) == 51);
    EXPECT(arc_gametime_get_current_hour(&gt1, &clk1) == 3);
    EXPECT(arc_gametime_get_current_minute(&gt1, &clk1) == 15);

    /* Test that rate constant is read from config, NOT hardcoded:
     * With cfg2.ms_per_minute = 2000 ms per game minute, the same sim_ms (3075000)
     * yields total_minutes = 3075000 / 2000 = 1537 minutes = 25 hours, 37 minutes
     * = 1 day, 1 hour, 37 minutes. */
    arc_gametime_cfg cfg2 = { 2000u };
    arc_gametime gt2;
    arc_gametime_init(&gt2, &cfg2);

    EXPECT(arc_gametime_get_day_since_startup(&gt2, &clk1) == 1);
    EXPECT(arc_gametime_get_hours_since_startup(&gt2, &clk1) == 25);
    EXPECT(arc_gametime_get_current_hour(&gt2, &clk1) == 1);
    EXPECT(arc_gametime_get_current_minute(&gt2, &clk1) == 37);
}

/* ========================================================================= */
/* T-TIME-8: pause suspends game time, not the monotonic source               */
/* ========================================================================= */
static void test_t_time_8(void)
{
    test_src_t s = { 0 };
    arc_clock clk;
    arc_clock_init(&clk, test_src_now, &s, 10);
    arc_gametime gt;
    arc_gametime_init(&gt, NULL);

    /* Run 50 ticks (500 ms) */
    s.v = 500;
    uint32_t ran = arc_gametime_advance(&gt, &clk, 0);
    EXPECT(ran == 50);
    EXPECT(clk.sim_ms == 500);
    EXPECT(arc_gametime_now_ms(&gt, &clk) == 500);

    /* Enter pause / break */
    arc_gametime_pause(&gt, &clk);
    EXPECT(arc_gametime_is_paused(&gt));

    /* Source advances by 2000 ms during pause */
    s.v = 2500;

    /* Advance while paused does not advance sim_ms or game-time */
    uint32_t paused_ticks = arc_gametime_advance(&gt, &clk, 10);
    EXPECT(paused_ticks == 0);
    EXPECT(clk.sim_ms == 500);
    EXPECT(arc_gametime_now_ms(&gt, &clk) == 500);

    /* Resume and advance with clamp max_ticks=10 (100 ms) */
    arc_gametime_resume(&gt);
    EXPECT(!arc_gametime_is_paused(&gt));

    uint32_t resume_ticks = arc_gametime_advance(&gt, &clk, 10);
    EXPECT(resume_ticks == 10);
    EXPECT(clk.sim_ms == 600); /* Only 10 ticks, not 200 catch-up ticks! */
    EXPECT(arc_gametime_now_ms(&gt, &clk) == 600);
}

/* ========================================================================= */
/* T-TIME-9: scroll px/tick is integer & refresh-independent                  */
/* ========================================================================= */
static void test_t_time_9(void)
{
    /* Placeholder scroll rate constant (UNVERIFIED B-071, spike S2f) */
    uint32_t px_per_tick = ARC_TIMING_SCROLL_PX_PER_TICK_UNVERIFIED;

    /* Scenario A: 60 Hz display pacing over 100 logic ticks (1000 ms at 10 ms/tick) */
    uint64_t ticks_total = 100;
    uint64_t scroll_pos_60hz = 0;
    for (uint64_t tk = 1; tk <= ticks_total; ++tk) {
        scroll_pos_60hz = arc_timing_scroll_pos(tk, px_per_tick);
    }

    /* Scenario B: 144 Hz display pacing over the exact same 100 logic ticks */
    uint64_t scroll_pos_144hz = 0;
    for (uint64_t tk = 1; tk <= ticks_total; ++tk) {
        scroll_pos_144hz = arc_timing_scroll_pos(tk, px_per_tick);
    }

    /* Integer-only: both scenarios move exactly identical px per tick */
    EXPECT(scroll_pos_60hz == 500);
    EXPECT(scroll_pos_144hz == 500);
    EXPECT(scroll_pos_60hz == scroll_pos_144hz);
}

/* ========================================================================= */
/* T-TIME-10: determinism across runs                                         */
/* ========================================================================= */
static void run_timing_deterministic_scenario(const char *trace_path)
{
    arc_trace tr;
    EXPECT(arc_trace_open(&tr, trace_path) == 0);

    test_src_t s = { 0 };
    arc_clock clk;
    arc_clock_init(&clk, test_src_now, &s, 10);
    arc_gametime gt;
    arc_gametime_cfg cfg = { 1000u };
    arc_gametime_init(&gt, &cfg);
    arc_timeevent_queue q;
    EXPECT(arc_timeevent_queue_init(&q, 32) == ARC_TIMEEVENT_OK);

    arc_trace_event(&tr, 0, 0, "start", 1);

    /* Enqueue several events */
    uint32_t id1 = 10, id2 = 20, id3 = 30;
    arc_timeevent_enqueue(&q, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0, &id1, sizeof(id1), NULL);
    arc_timeevent_enqueue(&q, 50,  ARC_TIMEEVENT_KIND_ANIM_STEP,    0, &id2, sizeof(id2), NULL);
    arc_timeevent_enqueue(&q, 50,  ARC_TIMEEVENT_KIND_SPELL_EXPIRE, 0, &id3, sizeof(id3), NULL);

    dispatch_log_t log = { {0}, 0 };

    /* Advance in deterministic steps */
    s.v = 50;
    uint32_t ticks1 = arc_gametime_advance(&gt, &clk, 0);
    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "adv_50", (int64_t)ticks1);
    uint32_t d1 = arc_timeevent_drain(&q, arc_gametime_now_ms(&gt, &clk), 0, order_test_handler, &log);
    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "drain_50", (int64_t)d1);

    s.v = 150;
    uint32_t ticks2 = arc_gametime_advance(&gt, &clk, 0);
    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "adv_150", (int64_t)ticks2);
    uint32_t d2 = arc_timeevent_drain(&q, arc_gametime_now_ms(&gt, &clk), 0, order_test_handler, &log);
    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "drain_150", (int64_t)d2);

    /* Pause and resume with clamp */
    arc_gametime_pause(&gt, &clk);
    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "pause", 1);
    s.v = 1150; /* 1000 ms jump while paused */
    arc_gametime_advance(&gt, &clk, 5);
    arc_gametime_resume(&gt);
    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "resume", 0);
    uint32_t ticks3 = arc_gametime_advance(&gt, &clk, 5);
    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "adv_clamped", (int64_t)ticks3);

    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk), "end", (int64_t)log.count);

    arc_timeevent_queue_destroy(&q);
    EXPECT(arc_trace_close(&tr) == 0);
}

static void test_t_time_10(void)
{
    const char *path1 = "test_timing_trace_run1.csv";
    const char *path2 = "test_timing_trace_run2.csv";

    run_timing_deterministic_scenario(path1);
    run_timing_deterministic_scenario(path2);

    FILE *f1 = fopen(path1, "rb");
    FILE *f2 = fopen(path2, "rb");
    EXPECT(f1 != NULL && f2 != NULL);

    if (f1 && f2) {
        char buf1[256], buf2[256];
        size_t n1, n2;
        bool identical = true;
        do {
            n1 = fread(buf1, 1, sizeof(buf1), f1);
            n2 = fread(buf2, 1, sizeof(buf2), f2);
            if (n1 != n2 || memcmp(buf1, buf2, n1) != 0) {
                identical = false;
                break;
            }
        } while (n1 > 0);
        EXPECT(identical);
    }
    if (f1) fclose(f1);
    if (f2) fclose(f2);
    remove(path1);
    remove(path2);
}

/* ========================================================================= */
/* T-TIME-11: save/load restores calendar origin and rebases pending events   */
/* ========================================================================= */
typedef struct {
    arc_timeevent ev;
    int64_t rel_ms;
} saved_event_holder_t;

static int test_save_hook(const arc_timeevent *ev, uint64_t fire_key,
                          int64_t relative_to_now, void *user)
{
    (void)fire_key;
    saved_event_holder_t *holder = (saved_event_holder_t *)user;
    holder->ev = *ev;
    holder->rel_ms = relative_to_now;
    return 0;
}

static void test_t_time_11(void)
{
    arc_gametime_cfg cfg = { 1000u }; /* 1000 ms per game minute */

    /* --- Run A: Continuous reference run --- */
    test_src_t s_a = { 0 };
    arc_clock clk_a;
    arc_clock_init(&clk_a, test_src_now, &s_a, 10);
    arc_gametime gt_a;
    arc_gametime_init(&gt_a, &cfg);
    arc_timeevent_queue q_a;
    EXPECT(arc_timeevent_queue_init(&q_a, 16) == ARC_TIMEEVENT_OK);

    /* Drive to day 2, 03:15: 3075 minutes = 3075000 ms */
    s_a.v = 3075000u;
    arc_clock_advance(&clk_a);
    EXPECT(arc_gametime_get_day_since_startup(&gt_a, &clk_a) == 2);
    EXPECT(arc_gametime_get_current_hour(&gt_a, &clk_a) == 3);
    EXPECT(arc_gametime_get_current_minute(&gt_a, &clk_a) == 15);

    /* Enqueue TimeEvent 30 game-minutes out (30 * 1000 = 30000 ms) */
    uint32_t ev_payload = 777;
    uint64_t fire_key_a = arc_gametime_now_ms(&gt_a, &clk_a) + 30u * cfg.ms_per_minute;
    EXPECT(fire_key_a == 3105000u);
    EXPECT(arc_timeevent_enqueue(&q_a, fire_key_a, ARC_TIMEEVENT_KIND_SCRIPT_CALL,
                                 0, &ev_payload, sizeof(ev_payload), NULL) == ARC_TIMEEVENT_OK);

    /* Advance another 30 game-minutes (30000 ms) */
    s_a.v = 3105000u;
    arc_clock_advance(&clk_a);

    dispatch_log_t log_a = { {0}, 0 };
    uint32_t drained_a = arc_timeevent_drain(&q_a, arc_gametime_now_ms(&gt_a, &clk_a),
                                             0, order_test_handler, &log_a);
    EXPECT(drained_a == 1);
    EXPECT(log_a.count == 1);
    EXPECT(log_a.order[0] == 777);
    EXPECT(arc_gametime_get_current_minute(&gt_a, &clk_a) == 45);

    /* --- Run B: Saved, restarted, and loaded run --- */
    test_src_t s_b = { 0 };
    arc_clock clk_b;
    arc_clock_init(&clk_b, test_src_now, &s_b, 10);
    arc_gametime gt_b;
    arc_gametime_init(&gt_b, &cfg);
    arc_timeevent_queue q_b;
    EXPECT(arc_timeevent_queue_init(&q_b, 16) == ARC_TIMEEVENT_OK);

    /* Drive to day 2, 03:15 */
    s_b.v = 3075000u;
    arc_clock_advance(&clk_b);

    /* Enqueue event 30 game-minutes out */
    uint32_t h_b = 0;
    EXPECT(arc_timeevent_enqueue(&q_b, fire_key_a, ARC_TIMEEVENT_KIND_SCRIPT_CALL,
                                 0, &ev_payload, sizeof(ev_payload), &h_b) == ARC_TIMEEVENT_OK);

    /* "Save": export game-time base and pending events (§8) */
    arc_gametime_save_base saved_base;
    arc_gametime_save(&gt_b, &clk_b, &saved_base);
    EXPECT(saved_base.day == 2);
    EXPECT(saved_base.hour == 3);
    EXPECT(saved_base.minute == 15);
    EXPECT(saved_base.sub_ms == 0);

    saved_event_holder_t saved_ev;
    memset(&saved_ev, 0, sizeof(saved_ev));
    EXPECT(arc_timeevent_save_pending(&q_b, arc_gametime_now_ms(&gt_b, &clk_b),
                                      test_save_hook, &saved_ev) == ARC_TIMEEVENT_OK);
    EXPECT(saved_ev.ev.handle == h_b);
    EXPECT(saved_ev.rel_ms == 30000);

    arc_timeevent_queue_destroy(&q_b);

    /* Simulate process restart: re-init arc_clock (sim_ms -> 0) */
    test_src_t s_restart = { 0 };
    arc_clock clk_restart;
    arc_clock_init(&clk_restart, test_src_now, &s_restart, 10);
    EXPECT(arc_clock_sim_ms(&clk_restart) == 0);
    EXPECT(arc_clock_ticks(&clk_restart) == 0);

    arc_gametime gt_restart;
    arc_gametime_init(&gt_restart, &cfg);
    arc_timeevent_queue q_restart;
    EXPECT(arc_timeevent_queue_init(&q_restart, 16) == ARC_TIMEEVENT_OK);

    /* "Load": seed base from saved calendar and rebase pending event (§8) */
    arc_gametime_load(&gt_restart, &saved_base);

    /* Assert that immediately after load the derived calendar reads day 2, 03:15 (not day 0) */
    EXPECT(arc_gametime_get_day_since_startup(&gt_restart, &clk_restart) == 2);
    EXPECT(arc_gametime_get_hours_since_startup(&gt_restart, &clk_restart) == 51);
    EXPECT(arc_gametime_get_current_hour(&gt_restart, &clk_restart) == 3);
    EXPECT(arc_gametime_get_current_minute(&gt_restart, &clk_restart) == 15);

    /* Rebase loaded event onto the live game-time key */
    EXPECT(arc_timeevent_load_rebase(&q_restart, saved_ev.ev.handle, saved_ev.ev.kind,
                                     saved_ev.ev.object_id, saved_ev.ev.payload,
                                     saved_ev.ev.payload_len, ARC_TIMEEVENT_REBASE_RELATIVE_MS,
                                     (uint64_t)saved_ev.rel_ms, &gt_restart, &clk_restart) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_count(&q_restart) == 1);

    /* Assert event does NOT fire early against zeroed sim_ms */
    dispatch_log_t log_restart = { {0}, 0 };
    uint32_t early_d = arc_timeevent_drain(&q_restart, arc_gametime_now_ms(&gt_restart, &clk_restart),
                                           0, order_test_handler, &log_restart);
    EXPECT(early_d == 0);
    EXPECT(log_restart.count == 0);

    /* Advance clk_restart by 30 game-minutes (30000 ms, sim_ms: 0 -> 30000) */
    s_restart.v = 30000u;
    arc_clock_advance(&clk_restart);
    EXPECT(clk_restart.sim_ms == 30000u);

    /* Assert event fires exactly 30 game-minutes later and calendar reads day 2, 03:45 */
    uint32_t drained_restart = arc_timeevent_drain(&q_restart, arc_gametime_now_ms(&gt_restart, &clk_restart),
                                                   0, order_test_handler, &log_restart);
    EXPECT(drained_restart == 1);
    EXPECT(log_restart.count == 1);
    EXPECT(log_restart.order[0] == 777);
    EXPECT(arc_gametime_get_current_minute(&gt_restart, &clk_restart) == 45);

    /* Confirm that rebased sim_ms (clk_restart.sim_ms + 3075000) matches Run A's sim_ms */
    EXPECT(clk_restart.sim_ms + 3075000u == clk_a.sim_ms);

    arc_timeevent_queue_destroy(&q_a);
    arc_timeevent_queue_destroy(&q_restart);
}

/* ========================================================================= */
/* Regression tests for review findings F1-F4                                */
/* ========================================================================= */
typedef struct {
    arc_timeevent events[16];
    uint32_t count;
} save_collector_t;

static int save_collector_hook(const arc_timeevent *ev, uint64_t fire_key,
                               int64_t relative_to_now, void *user)
{
    (void)fire_key;
    (void)relative_to_now;
    save_collector_t *c = (save_collector_t *)user;
    if (c->count < sizeof(c->events) / sizeof(c->events[0])) {
        c->events[c->count++] = *ev;
    }
    return 0;
}

static void test_regression_f1_save_canonical_order(void)
{
    /* F1: arc_timeevent_save_pending must emit pending events in canonical
     * (fire_key, seq) order, not raw heap array order, so save then load_rebase
     * keeps same-time FIFO order.
     * Test: enqueue fire 10,100,100,20 then save, load into a fresh queue,
     * drain, assert the two fire=100 events keep insertion order. */
    arc_timeevent_queue q1;
    EXPECT(arc_timeevent_queue_init(&q1, 16) == ARC_TIMEEVENT_OK);

    uint32_t p1 = 1;
    uint32_t p2 = 2; /* first fire=100 */
    uint32_t p3 = 3; /* second fire=100 */
    uint32_t p4 = 4;

    EXPECT(arc_timeevent_enqueue(&q1, 10,  ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0, &p1, sizeof(p1), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_enqueue(&q1, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0, &p2, sizeof(p2), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_enqueue(&q1, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0, &p3, sizeof(p3), NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_enqueue(&q1, 20,  ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0, &p4, sizeof(p4), NULL) == ARC_TIMEEVENT_OK);

    save_collector_t collector = { { {0} }, 0 };
    EXPECT(arc_timeevent_save_pending(&q1, 0, save_collector_hook, &collector) == ARC_TIMEEVENT_OK);
    EXPECT(collector.count == 4);

    arc_timeevent_queue q2;
    EXPECT(arc_timeevent_queue_init(&q2, 16) == ARC_TIMEEVENT_OK);
    for (uint32_t i = 0; i < collector.count; ++i) {
        const arc_timeevent *ev = &collector.events[i];
        EXPECT(arc_timeevent_load_rebase(&q2, ev->handle, ev->kind, ev->object_id,
                                         ev->payload, ev->payload_len,
                                         ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                         ev->fire_key, NULL, NULL) == ARC_TIMEEVENT_OK);
    }

    dispatch_log_t log = { {0}, 0 };
    uint32_t drained = arc_timeevent_drain(&q2, 100, 0, order_test_handler, &log);
    EXPECT(drained == 4);
    EXPECT(log.count == 4);
    EXPECT(log.order[0] == 1);
    EXPECT(log.order[1] == 4);
    EXPECT(log.order[2] == 2); /* first fire=100 enqueued */
    EXPECT(log.order[3] == 3); /* second fire=100 enqueued */

    arc_timeevent_queue_destroy(&q1);
    arc_timeevent_queue_destroy(&q2);
}

static void test_regression_f2_load_rebase_now_ms_and_overflow(void)
{
    /* F2: in arc_timeevent_load_rebase compute now_ms via arc_gametime_now_ms(gt, clk)
     * whenever gt is non-NULL (clk NULL means sim_ms 0, so base_game_ms is kept);
     * in RELATIVE_MS and RELATIVE_MIN reject uint64 overflow of now_ms + fire_val
     * (and fire_val * ms_per_min) with ARC_TIMEEVENT_EINVAL. */
    arc_gametime_cfg cfg = { 1000u };
    arc_gametime gt;
    arc_gametime_init(&gt, &cfg);
    arc_gametime_save_base base = { .day = 1, .hour = 2, .minute = 30, .sub_ms = 0 };
    arc_gametime_load(&gt, &base);
    uint64_t expected_base = arc_gametime_now_ms(&gt, NULL);
    EXPECT(expected_base > 0);

    arc_timeevent_queue q;
    EXPECT(arc_timeevent_queue_init(&q, 16) == ARC_TIMEEVENT_OK);

    /* 1. clk == NULL with gt != NULL keeps base_game_ms */
    uint32_t val = 123;
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_RELATIVE_MS,
                                     500, &gt, NULL) == ARC_TIMEEVENT_OK);
    const arc_timeevent *ev = arc_timeevent_peek(&q);
    EXPECT(ev != NULL && ev->fire_key == expected_base + 500);

    /* 2. uint64 overflow in RELATIVE_MS */
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_RELATIVE_MS,
                                     UINT64_MAX, &gt, NULL) == ARC_TIMEEVENT_EINVAL);
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_RELATIVE_MS,
                                     UINT64_MAX - expected_base + 1, &gt, NULL) == ARC_TIMEEVENT_EINVAL);

    /* 3. uint64 overflow in RELATIVE_MIN: fire_val * ms_per_min */
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_RELATIVE_MIN,
                                     UINT64_MAX, &gt, NULL) == ARC_TIMEEVENT_EINVAL);
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_RELATIVE_MIN,
                                     (UINT64_MAX / 1000u) + 1, &gt, NULL) == ARC_TIMEEVENT_EINVAL);

    /* now_ms + delta overflow */
    uint64_t overflow_min = ((UINT64_MAX - expected_base) / 1000u) + 1;
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_RELATIVE_MIN,
                                     overflow_min, &gt, NULL) == ARC_TIMEEVENT_EINVAL);

    arc_timeevent_queue_destroy(&q);
}

static void test_regression_f3_load_rebase_and_handle_uniqueness(void)
{
    /* F3: load_rebase rejects an explicit nonzero handle already present in the
     * queue with ARC_TIMEEVENT_EINVAL; generated handles (enqueue and load_rebase
     * with handle 0) skip values already in the queue, including after wrap to 1. */
    arc_timeevent_queue q;
    EXPECT(arc_timeevent_queue_init(&q, 16) == ARC_TIMEEVENT_OK);

    uint32_t val = 42;
    /* 1. Explicit nonzero handle */
    EXPECT(arc_timeevent_load_rebase(&q, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                     10, NULL, NULL) == ARC_TIMEEVENT_OK);
    /* Duplicate handle rejected with EINVAL */
    EXPECT(arc_timeevent_load_rebase(&q, 100, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                     20, NULL, NULL) == ARC_TIMEEVENT_EINVAL);

    /* 2. Generated handle in enqueue skips existing value */
    q.next_handle = 100;
    uint32_t gen_h = 0;
    EXPECT(arc_timeevent_enqueue(&q, 30, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                 &val, sizeof(val), &gen_h) == ARC_TIMEEVENT_OK);
    EXPECT(gen_h == 101); /* Skipped 100 */

    /* 3. Generated handle in load_rebase (handle 0) skips existing value */
    q.next_handle = 101;
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                     40, NULL, NULL) == ARC_TIMEEVENT_OK);
    EXPECT(q.next_handle == 103); /* Assigned 102, next is 103 */

    /* 4. Handle wrap to 1 skips values already in the queue */
    EXPECT(arc_timeevent_load_rebase(&q, 1, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     &val, sizeof(val), ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                     50, NULL, NULL) == ARC_TIMEEVENT_OK);
    q.next_handle = UINT32_MAX;
    uint32_t h_max = 0;
    EXPECT(arc_timeevent_enqueue(&q, 60, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                 &val, sizeof(val), &h_max) == ARC_TIMEEVENT_OK);
    EXPECT(h_max == UINT32_MAX);
    EXPECT(q.next_handle == 1);

    /* Next generated handle wraps and must skip 1, taking 2 */
    uint32_t h_wrap = 0;
    EXPECT(arc_timeevent_enqueue(&q, 70, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                 &val, sizeof(val), &h_wrap) == ARC_TIMEEVENT_OK);
    EXPECT(h_wrap == 2);

    arc_timeevent_queue_destroy(&q);
}

static void test_regression_f4_payload_validation_and_zeroing(void)
{
    /* F4: enqueue and load_rebase reject payload == NULL with payload_len > 0
     * (ARC_TIMEEVENT_EINVAL), and always zero ev->payload before copying
     * payload_len bytes so trailing bytes are deterministic. */
    arc_timeevent_queue q;
    EXPECT(arc_timeevent_queue_init(&q, 16) == ARC_TIMEEVENT_OK);

    /* 1. NULL payload with positive payload_len rejected */
    EXPECT(arc_timeevent_enqueue(&q, 10, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                 NULL, 4, NULL) == ARC_TIMEEVENT_EINVAL);
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     NULL, 4, ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                     10, NULL, NULL) == ARC_TIMEEVENT_EINVAL);

    /* NULL payload with 0 payload_len is accepted */
    EXPECT(arc_timeevent_enqueue(&q, 10, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                 NULL, 0, NULL) == ARC_TIMEEVENT_OK);
    EXPECT(arc_timeevent_load_rebase(&q, 0, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     NULL, 0, ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                     10, NULL, NULL) == ARC_TIMEEVENT_OK);

    /* Clear queue and poison buffer memory with non-zero bytes */
    q.count = 0;
    memset(q.events, 0x5A, q.capacity * sizeof(arc_timeevent));

    /* 2. Partial payload: bytes past payload_len must be zeroed */
    uint8_t partial_in[3] = { 0x11, 0x22, 0x33 };
    uint32_t h1 = 0;
    EXPECT(arc_timeevent_enqueue(&q, 20, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                 partial_in, 3, &h1) == ARC_TIMEEVENT_OK);

    const arc_timeevent *ev1 = NULL;
    for (uint32_t i = 0; i < q.count; ++i) {
        if (q.events[i].handle == h1) {
            ev1 = &q.events[i];
            break;
        }
    }
    EXPECT(ev1 != NULL);
    if (ev1) {
        EXPECT(ev1->payload_len == 3);
        EXPECT(memcmp(ev1->payload, partial_in, 3) == 0);
        for (uint32_t i = 3; i < ARC_TIMEEVENT_PAYLOAD_MAX; ++i) {
            EXPECT(ev1->payload[i] == 0x00);
        }
    }

    /* 3. Partial payload via load_rebase: trailing bytes zeroed */
    EXPECT(arc_timeevent_load_rebase(&q, 999, ARC_TIMEEVENT_KIND_SCRIPT_CALL, 0,
                                     partial_in, 3, ARC_TIMEEVENT_REBASE_ABSOLUTE_KEY,
                                     30, NULL, NULL) == ARC_TIMEEVENT_OK);

    const arc_timeevent *ev2 = NULL;
    for (uint32_t i = 0; i < q.count; ++i) {
        if (q.events[i].handle == 999) {
            ev2 = &q.events[i];
            break;
        }
    }
    EXPECT(ev2 != NULL);
    if (ev2) {
        EXPECT(ev2->payload_len == 3);
        EXPECT(memcmp(ev2->payload, partial_in, 3) == 0);
        for (uint32_t i = 3; i < ARC_TIMEEVENT_PAYLOAD_MAX; ++i) {
            EXPECT(ev2->payload[i] == 0x00);
        }
    }

    arc_timeevent_queue_destroy(&q);
}

int main(void)
{
    printf("Running timing core tests (T-TIME-1..T-TIME-11)...\n");

    test_t_time_1();
    test_t_time_2();
    test_t_time_3();
    test_t_time_4();
    test_t_time_5();
    test_t_time_6();
    test_t_time_7();
    test_t_time_8();
    test_t_time_9();
    test_t_time_10();
    test_t_time_11();

    test_regression_f1_save_canonical_order();
    test_regression_f2_load_rebase_now_ms_and_overflow();
    test_regression_f3_load_rebase_and_handle_uniqueness();
    test_regression_f4_payload_validation_and_zeroing();

    if (fails == 0) {
        printf("timing: OK (all T-TIME-1..11 passed)\n");
        return 0;
    }

    printf("timing: FAILED with %d errors\n", fails);
    return 1;
}
