/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Scripted couch co-op integration demo (B-011 / B-046 / D-046).
 *
 * Runs the deterministic placeholder scene (arccore) with TWO controllable
 * markers (P1 the PC, P2 a companion) driven by the co-op session glue
 * (src/coop/session) over the leash sim (src/coop/coop) and a single shared
 * camera (D-024/D-035 — one sim, one camera, one 960x600 surface). P2's marker
 * and a leash-state debug overlay are drawn compositor-free into the same ARGB
 * surface (src/coop/overlay); it does NOT depend on the unmerged m2/render-gles
 * renderer.
 *
 * A fixed script of synthetic device + move events (a second gamepad hot-plug
 * join, break, turn-based toggle, regroup, map transition, and a P2 drop that
 * hands the companion back to AI/follow) drives it, so the exact same sequence
 * replays identically with no real hardware (D-025/D-026): the trace is
 * byte-identical across runs and architectures, and the window/screenshot paths
 * show the same state. The co-op logic advances on the fixed-ms logic clock
 * (B-008), one leash step per logic tick (D-024). */
#ifndef ARCPORT_COOP_DEMO_H
#define ARCPORT_COOP_DEMO_H
#include <stdint.h>
#include "core/compositor.h" /* arc_surface */
#include "core/clock.h"      /* arc_time_fn (live wall-clock source) */
#include "input/event.h"     /* arc_input_event (live pad events) */
#include "input/detect.h"    /* arc_pad_roster (live roster for the SDL adapter) */

typedef struct arc_coop_demo arc_coop_demo;

/* Co-op overhead counters (B-046), observational only (never on the sim path). */
typedef struct {
    uint64_t coop_ticks;      /* leash ticks advanced */
    uint64_t p2active_ticks;  /* ticks with a companion under P2 control */
    uint64_t hold_ticks;      /* ticks the leash held P1 (unreachable hint up) */
    uint64_t p2_moves;        /* ticks the companion changed tile */
    uint64_t joins;           /* P2 hot-plug joins */
    uint64_t leaves;          /* P2 hot-plug drops (companion -> AI/follow) */
} arc_coop_counters;

/* Create/destroy a stepping context (holds the fake map, session + camera).
 * render_w/h are the internal surface size. Returns NULL on allocation failure. */
arc_coop_demo *arc_coop_demo_create(int render_w, int render_h);
void arc_coop_demo_destroy(arc_coop_demo *d);

/* Advance the scripted sim up to frame `frame` (0-based, must be non-decreasing
 * across calls) and compose the scene for that frame plus the co-op overlay into
 * `s` (a caller-owned arc_surface), marking the surface dirty so the present
 * backend uploads it. Signature matches arc_frame_compose_fn so it can be used
 * directly as the present-path compositor producer (software + GLES2). */
void arc_coop_demo_compose(void *d, arc_surface *s, uint64_t frame);

/* Counters accumulated so far. */
arc_coop_counters arc_coop_demo_counters(const arc_coop_demo *d);

/* ---- live input mode (B-056 part a) --------------------------------------
 * The interactive window (--coop --window) drives the SAME demo scene + leash,
 * but from real pads on a wall-clock-driven clock instead of the fixed script.
 * The scripted/trace/screenshot paths above are untouched (frame-indexed,
 * byte-identical, D-025/D-026); these entry points are only used by the live
 * window frontend (src/platform/coop_live_sdl.c). */

/* Switch the demo to live mode: re-base arc_clock on the monotonic wall-clock
 * source `src` (bounded catch-up per present frame) and place the default
 * companion beside P1 so a second-pad hot-plug can join immediately. Call once,
 * before the first compose, after create. */
void arc_coop_demo_set_live(arc_coop_demo *d, arc_time_fn src, void *user);

/* Live compose (arc_frame_compose_fn): advance the leash by real elapsed time
 * with bounded catch-up (ARC_COOP_LIVE_MAX_CATCHUP_TICKS), applying the current
 * live move intents, then draw the scene + co-op overlay. `frame` indexes only
 * the placeholder scene animation, never the sim clock. */
void arc_coop_demo_compose_live(void *d, arc_surface *s, uint64_t frame);

/* A pad connected/disconnected (stable instance id): route into the roster +
 * leash via the live translation layer. Returns the player slot or
 * ARC_INPUT_NO_PLAYER. */
int arc_coop_demo_pad_added(arc_coop_demo *d, int32_t instance_id);
int arc_coop_demo_pad_removed(arc_coop_demo *d, int32_t instance_id);

/* Feed one translated abstract pad event (axis/button) into the live state. */
void arc_coop_demo_feed(arc_coop_demo *d, const arc_input_event *e);

/* The session pad roster, for the SDL adapter's player resolution + hotplug
 * edge tracking (arc_input_sdl_set_roster). */
const arc_pad_roster *arc_coop_demo_roster(const arc_coop_demo *d);

/* Headless scripted run writing a CSV trace (B-041 shape + co-op counter rows)
 * to `path` ("-" = stdout). frames <= 0 => the full scripted length. Returns 0
 * on success. */
int arc_coop_demo_trace(const char *path, int frames, int render_w, int render_h);

/* Scripted length (frames) that covers every event in the demo script. */
int arc_coop_demo_frames(void);

#endif /* ARCPORT_COOP_DEMO_H */
