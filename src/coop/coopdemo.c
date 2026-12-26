/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "coop/coopdemo.h"
#include "coop/session.h"
#include "coop/overlay.h"
#include "coop/live_input.h"
#include "coop/los.h"
#include "core/scene.h"
#include "core/clock.h"
#include "core/trace.h"
#include <stdlib.h>
#include <string.h>

/* Fake demo map (tiles). A vertical wall segment with a one-tile gap forces the
 * bounded detour planner (regroup / catch-up) to route around it, so the leash
 * behaviour is visible in the overlay and exercised by the trace. */
#define DEMO_MW 40
#define DEMO_MH 30
#define DEMO_FRAME_MS 16u          /* wall ms/frame at the 60 Hz cap (as arccore demo) */
#define DEMO_P2_PAD   2            /* synthetic second-gamepad instance id */
#define DEMO_P1_PAD   1            /* synthetic first-gamepad instance id */
#define DEMO_FRAMES   240          /* covers every scripted event */

struct arc_coop_demo {
    unsigned char wall[DEMO_MH][DEMO_MW];
    arc_coop_los los;              /* SA-13 LOS provider over the wall mask (B-051) */
    arc_coop_world world;
    arc_coop_session sess;
    arc_clock clk;
    uint64_t clk_ms;               /* scripted ms time source backing arc_clock */
    uint64_t next_frame;           /* next frame index to advance */
    arc_coop_counters ctr;
    int prev_p2x, prev_p2y;
    arc_coop_live live;            /* live-mode pad -> move translation (B-056) */
    int live_mode;                 /* 0 scripted (default), 1 live wall-clock */
};

static uint64_t demo_now(void *user) { return *(uint64_t *)user; }

static int demo_walkable(void *ctx, int x, int y)
{
    const struct arc_coop_demo *d = (const struct arc_coop_demo *)ctx;
    if (x < 0 || y < 0 || x >= DEMO_MW || y >= DEMO_MH) return 0;
    return !d->wall[y][x];
}

/* Per-frame scripted move intents (pure function of the frame index). */
static void script_moves(uint64_t f, arc_coop_move *p1, arc_coop_move *p2)
{
    /* P1 sweeps right for 20 frames, left for 20, with a gentle vertical weave. */
    p1->dx = ((f / 20) % 2) ? -1 : 1;
    p1->dy = (f % 10 < 3) ? 1 : (f % 10 < 6 ? -1 : 0);
    /* P2 pushes outward against the leash so the clamp/hold is exercised. */
    p2->dx = (int)(f % 3) - 1;
    p2->dy = (f % 5 < 2) ? 1 : -1;
}

/* Apply the scheduled device/mode events at the START of frame `f` (once).
 * Emits an event row when tracing (tr may be NULL). */
static void script_events(struct arc_coop_demo *d, uint64_t f, arc_trace *tr,
                          uint64_t tick, uint64_t sim_ms)
{
    switch (f) {
    case 10: /* first gamepad -> P1 (the PC's pad) */
        arc_coop_session_device_added(&d->sess, DEMO_P1_PAD, &d->world);
        if (tr) arc_trace_event(tr, tick, sim_ms, "p1pad", 1);
        break;
    case 30: /* second gamepad -> P2 joins, taking a companion beside P1
              * (synthetic demo placement; real games pass the NPC's tile) */
        arc_coop_session_set_companion(&d->sess, d->sess.coop.p1x + 1,
                                       d->sess.coop.p1y, &d->world);
        if (arc_coop_session_device_added(&d->sess, DEMO_P2_PAD, &d->world) == ARC_P2) {
            d->ctr.joins++;
            if (tr) arc_trace_event(tr, tick, sim_ms, "p2join", d->sess.default_slot);
        }
        break;
    case 70: arc_coop_set_break(&d->sess.coop, 1); if (tr) arc_trace_event(tr, tick, sim_ms, "break", 1); break;
    case 80: arc_coop_set_break(&d->sess.coop, 0); if (tr) arc_trace_event(tr, tick, sim_ms, "break", 0); break;
    case 100: arc_coop_set_mode(&d->sess.coop, ARC_MODE_TURNBASED);  if (tr) arc_trace_event(tr, tick, sim_ms, "mode", 1); break;
    case 120: arc_coop_end_turn(&d->sess.coop);                      if (tr) arc_trace_event(tr, tick, sim_ms, "endturn", d->sess.coop.turn); break;
    case 140: arc_coop_set_mode(&d->sess.coop, ARC_MODE_REALTIME);   if (tr) arc_trace_event(tr, tick, sim_ms, "mode", 0); break;
    case 150: /* P1's pad unplugged: stable hotplug, P2 keeps its companion */
        arc_coop_session_device_removed(&d->sess, DEMO_P1_PAD, &d->world);
        if (tr) arc_trace_event(tr, tick, sim_ms, "p1drop", 0);
        break;
    case 170: arc_coop_regroup(&d->sess.coop, &d->world);            if (tr) arc_trace_event(tr, tick, sim_ms, "regroup", 0); break;
    case 190: arc_coop_transition(&d->sess.coop, 20, 15, 34, 15, &d->world); if (tr) arc_trace_event(tr, tick, sim_ms, "transition", 0); break;
    case 210: /* P2's pad unplugged: companion returns to AI/follow */
        if (arc_coop_session_device_removed(&d->sess, DEMO_P2_PAD, &d->world) == ARC_P2) {
            d->ctr.leaves++;
            if (tr) arc_trace_event(tr, tick, sim_ms, "p2leave", 0);
        }
        break;
    default: break;
    }
}

/* Advance the sim through exactly frame `f`: apply its events, then one leash
 * step per due logic tick with the frame's scripted intents. tr may be NULL. */
static void advance_frame(struct arc_coop_demo *d, uint64_t f, arc_trace *tr)
{
    arc_coop_move p1, p2;
    uint32_t due, i;

    script_events(d, f, tr, arc_clock_ticks(&d->clk), arc_clock_sim_ms(&d->clk));
    script_moves(f, &p1, &p2);

    d->clk_ms = (f + 1) * DEMO_FRAME_MS;
    due = arc_clock_advance(&d->clk);
    for (i = 0; i < due; i++) {
        uint64_t tk = arc_clock_ticks(&d->clk) - due + i + 1;
        int moved;
        arc_coop_session_tick(&d->sess, p1, p2, &d->world);
        d->ctr.coop_ticks++;
        if (arc_coop_session_p2_active(&d->sess)) d->ctr.p2active_ticks++;
        if (d->sess.coop.unreachable) d->ctr.hold_ticks++;
        moved = (d->sess.coop.p2x != d->prev_p2x) || (d->sess.coop.p2y != d->prev_p2y);
        if (moved) d->ctr.p2_moves++;
        d->prev_p2x = d->sess.coop.p2x; d->prev_p2y = d->sess.coop.p2y;
        if (tr) arc_trace_event(tr, tk, tk * ARC_LOGIC_TICK_MS, "tick", 0);
    }
}

arc_coop_demo *arc_coop_demo_create(int render_w, int render_h)
{
    struct arc_coop_demo *d;
    int y;
    (void)render_w; (void)render_h;
    d = calloc(1, sizeof(*d));
    if (!d) return NULL;

    for (y = 10; y < 20; y++) d->wall[y][22] = 1; /* wall with a gap below y=20 */

    {
        /* Wire the leash to the SA-13 LOS set (B-051): the LOS provider reasons
         * over the same wall mask, so the vertical wall now OCCLUDES the leash's
         * visibility set (the D-040 radius fallback saw straight through it). */
        arc_coop_world base;
        base.ctx = d;
        base.walkable = demo_walkable;
        base.visible = NULL;
        base.map_w = DEMO_MW;
        base.map_h = DEMO_MH;
        arc_coop_los_init(&d->los, &base, 0);     /* default R_base (radius 7) */
        d->world = arc_coop_los_world(&d->los);   /* ctx=&d->los, walkable+visible via LOS */
    }

    arc_coop_session_init(&d->sess, NULL, 12, 15);
    d->prev_p2x = d->sess.coop.p2x;
    d->prev_p2y = d->sess.coop.p2y;

    d->clk_ms = 0;
    arc_clock_init(&d->clk, demo_now, &d->clk_ms, ARC_LOGIC_TICK_MS);
    d->next_frame = 0;
    arc_coop_live_init(&d->live, ARC_COOP_STICK_DEADZONE);
    d->live_mode = 0;
    return d;
}

void arc_coop_demo_destroy(arc_coop_demo *d) { free(d); }

void arc_coop_demo_compose(void *ctx, arc_surface *s, uint64_t frame)
{
    struct arc_coop_demo *d = (struct arc_coop_demo *)ctx;
    if (!d || !s || !s->px || s->w <= 0 || s->h <= 0) return;
    while (d->next_frame <= frame) {
        advance_frame(d, d->next_frame, NULL);
        d->next_frame++;
    }
    /* Paint directly into the surface's pixels: the placeholder scene repaints
     * the whole frame, then the compositor-free co-op overlay goes on top. */
    arc_scene_render(s->px, s->w, s->h, (int)frame);
    arc_coop_overlay_draw(s->px, s->w, s->h, &d->sess.coop, &d->world);
    /* The scene rewrites every pixel each frame, so the honest dirty region is
     * the whole surface; the present backend still does one upload/frame. */
    arc_surface_dirty_all(s);
}

arc_coop_counters arc_coop_demo_counters(const arc_coop_demo *d) { return d->ctr; }

int arc_coop_demo_frames(void) { return DEMO_FRAMES; }

/* ---- live input mode (B-056 part a) -------------------------------------- */

void arc_coop_demo_set_live(arc_coop_demo *d, arc_time_fn src, void *user)
{
    if (!d) return;
    d->live_mode = 1;
    /* Re-base the logic clock on the real wall clock (base captured now). The
     * scripted ms source (clk_ms) is left unused in live mode. */
    arc_clock_init(&d->clk, src, user, ARC_LOGIC_TICK_MS);
    /* Default companion beside P1 so a second-pad hot-plug joins immediately
     * (a real game would pass the NPC's actual tile, like script_events does). */
    arc_coop_session_set_companion(&d->sess, d->sess.coop.p1x + 1,
                                   d->sess.coop.p1y, &d->world);
}

int arc_coop_demo_pad_added(arc_coop_demo *d, int32_t instance_id)
{
    int pl = arc_coop_live_pad_added(&d->live, &d->sess, instance_id, &d->world);
    if (pl == ARC_P2) d->ctr.joins++;
    return pl;
}

int arc_coop_demo_pad_removed(arc_coop_demo *d, int32_t instance_id)
{
    int pl = arc_coop_live_pad_removed(&d->live, &d->sess, instance_id, &d->world);
    if (pl == ARC_P2) d->ctr.leaves++;
    return pl;
}

void arc_coop_demo_feed(arc_coop_demo *d, const arc_input_event *e)
{
    arc_coop_live_feed(&d->live, e);
}

const arc_pad_roster *arc_coop_demo_roster(const arc_coop_demo *d)
{
    return &d->sess.roster;
}

void arc_coop_demo_compose_live(void *ctx, arc_surface *s, uint64_t frame)
{
    struct arc_coop_demo *d = (struct arc_coop_demo *)ctx;
    arc_coop_move p1, p2;
    uint32_t due, i;
    if (!d || !s || !s->px || s->w <= 0 || s->h <= 0) return;

    /* Hold the frame's intents for the whole catch-up window: ticks within one
     * present frame share the input snapshot (events were polled before it). */
    p1 = arc_coop_live_move(&d->live, ARC_P1);
    p2 = arc_coop_live_move(&d->live, ARC_P2);

    /* Advance by real elapsed time, bounded so a slow present cannot slow the
     * sim (B-056). The scripted paths use arc_clock_advance (frame-indexed). */
    due = arc_clock_advance_capped(&d->clk, ARC_COOP_LIVE_MAX_CATCHUP_TICKS);
    for (i = 0; i < due; i++) {
        int moved;
        arc_coop_session_tick(&d->sess, p1, p2, &d->world);
        d->ctr.coop_ticks++;
        if (arc_coop_session_p2_active(&d->sess)) d->ctr.p2active_ticks++;
        if (d->sess.coop.unreachable) d->ctr.hold_ticks++;
        moved = (d->sess.coop.p2x != d->prev_p2x) || (d->sess.coop.p2y != d->prev_p2y);
        if (moved) d->ctr.p2_moves++;
        d->prev_p2x = d->sess.coop.p2x; d->prev_p2y = d->sess.coop.p2y;
    }

    arc_scene_render(s->px, s->w, s->h, (int)frame);
    arc_coop_overlay_draw(s->px, s->w, s->h, &d->sess.coop, &d->world);
    arc_surface_dirty_all(s);
}

int arc_coop_demo_trace(const char *path, int frames, int render_w, int render_h)
{
    struct arc_coop_demo *d;
    arc_trace tr;
    uint32_t *buf;
    int f, n;

    if (render_w <= 0 || render_h <= 0) return -1;
    n = frames > 0 ? frames : DEMO_FRAMES;

    d = arc_coop_demo_create(render_w, render_h);
    if (!d) return -1;
    buf = malloc((size_t)render_w * render_h * sizeof(uint32_t));
    if (!buf) { arc_coop_demo_destroy(d); return -1; }
    if (arc_trace_open(&tr, path) != 0) { free(buf); arc_coop_demo_destroy(d); return -1; }

    arc_trace_event(&tr, 0, 0, "start", (int64_t)render_w * 10000 + render_h);

    for (f = 0; f < n; f++) {
        advance_frame(d, (uint64_t)f, &tr);
        arc_scene_render(buf, render_w, render_h, f);
        arc_coop_overlay_draw(buf, render_w, render_h, &d->sess.coop, &d->world);
        arc_trace_event(&tr, arc_clock_ticks(&d->clk), arc_clock_sim_ms(&d->clk),
                        "frame", (int64_t)arc_scene_checksum(buf, render_w, render_h));
        /* Co-op state signature per frame: deterministic integer hash of the
         * leash sim (D-025/D-026) + a packed leash-state code. */
        arc_trace_event(&tr, arc_clock_ticks(&d->clk), arc_clock_sim_ms(&d->clk),
                        "coophash", (int64_t)arc_coop_hash(&d->sess.coop));
        arc_trace_event(&tr, arc_clock_ticks(&d->clk), arc_clock_sim_ms(&d->clk),
                        "coop", (int64_t)d->sess.coop.p2 * 100
                              + d->sess.coop.unreachable * 10
                              + arc_coop_session_p2_active(&d->sess));
    }

    arc_trace_event(&tr, arc_clock_ticks(&d->clk), arc_clock_sim_ms(&d->clk),
                    "p2ticks", (int64_t)d->ctr.p2active_ticks);
    arc_trace_event(&tr, arc_clock_ticks(&d->clk), arc_clock_sim_ms(&d->clk),
                    "holds", (int64_t)d->ctr.hold_ticks);
    arc_trace_event(&tr, arc_clock_ticks(&d->clk), arc_clock_sim_ms(&d->clk),
                    "end", (int64_t)arc_clock_ticks(&d->clk));

    int rc = arc_trace_close(&tr);
    free(buf);
    arc_coop_demo_destroy(d);
    return rc;
}
