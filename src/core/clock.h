/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Integer-millisecond game clock with a fixed logic tick (B-008).
 *
 * The logic tick advances in whole fixed-length steps that are independent of
 * the display refresh rate (DECISIONS D-007: original drives logic off
 * timeGetTime, not vsync). All state is integer so the resulting trace is
 * bit-identical across x86_64 and aarch64 (D-025/D-026: no float in sim state).
 *
 * The millisecond time source is injected: the real build wraps a monotonic OS
 * clock (arc_time_monotonic_ms) or SDL_GetTicks; tests inject a scripted source
 * for deterministic, repeatable runs. */
#ifndef ARCPORT_CLOCK_H
#define ARCPORT_CLOCK_H
#include <stdint.h>

/* Monotonic millisecond time source. `user` is an opaque caller context. */
typedef uint64_t (*arc_time_fn)(void *user);

/* Placeholder logic-tick length (100 Hz). The exact original tick is a spec
 * fact refined by B-003; the harness only needs a fixed integer step. */
#define ARC_LOGIC_TICK_MS 10u

/* Presentation cap: the display is paced to this rate (D-006), decoupled from
 * the logic tick above. */
#define ARC_PRESENT_HZ 60u

typedef struct {
    arc_time_fn source;   /* injected ms time source */
    void       *user;     /* opaque arg for source */
    uint32_t    tick_ms;  /* fixed logic tick length in ms (>0) */
    uint64_t    base_ms;  /* source reading captured at reset */
    uint64_t    last_ms;  /* last raw source reading */
    uint64_t    accum_ms; /* observed real ms not yet consumed by a tick */
    uint64_t    sim_ms;   /* simulated time, advanced only in whole ticks */
    uint64_t    ticks;    /* logic ticks run since reset */
} arc_clock;

/* A real monotonic millisecond source backed by clock_gettime(CLOCK_MONOTONIC);
 * libc-only so the headless build has a real clock without SDL. */
uint64_t arc_time_monotonic_ms(void *unused);

/* Monotonic microsecond source backed by clock_gettime(CLOCK_MONOTONIC);
 * integer-only and libc-only for render-side interpolation and camera damping. */
uint64_t arc_time_monotonic_us(void *unused);

/* Initialise/reset. tick_ms falls back to ARC_LOGIC_TICK_MS when 0. */
void arc_clock_init(arc_clock *c, arc_time_fn source, void *user, uint32_t tick_ms);

/* Sample the source, fold newly elapsed real time into whole logic ticks, and
 * return how many ticks are now due. sim_ms and ticks advance accordingly. A
 * non-monotonic (backwards) reading contributes zero rather than rewinding. */
uint32_t arc_clock_advance(arc_clock *c);

/* Bounded-catch-up variant for live (wall-clock) play (B-056): like
 * arc_clock_advance but never runs more than max_ticks ticks in one call. When
 * the real-time backlog exceeds max_ticks the surplus — both the extra whole
 * ticks and the sub-tick remainder beyond them — is DISCARDED, so a slow present
 * frame can never snowball into a slow-motion catch-up spiral (the sim keeps
 * real pace instead of replaying seconds of backlog). sim_ms/ticks advance by
 * exactly the ticks returned. max_ticks == 0 means no cap (== arc_clock_advance).
 * The scripted/frame-indexed demo + --trace still use arc_clock_advance so they
 * stay byte-identical (D-025/D-026). */
uint32_t arc_clock_advance_capped(arc_clock *c, uint32_t max_ticks);

static inline uint64_t arc_clock_sim_ms(const arc_clock *c) { return c->sim_ms; }
static inline uint64_t arc_clock_ticks(const arc_clock *c) { return c->ticks; }

/* Absolute deadline (ms, same base as the source) for presenting frame index
 * `frame` at `hz`. Computed from the index, not accumulated, so it never drifts
 * and uses only integer math. */
uint64_t arc_clock_frame_deadline(uint64_t base_ms, uint64_t frame, uint32_t hz);

#endif
