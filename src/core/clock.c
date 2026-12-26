/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 199309L /* clock_gettime, CLOCK_MONOTONIC under -std=c11 */
#include "core/clock.h"
#include <time.h>

uint64_t arc_time_monotonic_ms(void *unused)
{
    (void)unused;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t arc_time_monotonic_us(void *unused)
{
    (void)unused;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000) + (uint64_t)ts.tv_nsec / UINT64_C(1000);
}

void arc_clock_init(arc_clock *c, arc_time_fn source, void *user, uint32_t tick_ms)
{
    c->source = source;
    c->user = user;
    c->tick_ms = tick_ms ? tick_ms : ARC_LOGIC_TICK_MS;
    c->base_ms = source ? source(user) : 0;
    c->last_ms = c->base_ms;
    c->accum_ms = 0;
    c->sim_ms = 0;
    c->ticks = 0;
}

uint32_t arc_clock_advance(arc_clock *c)
{
    uint64_t now = c->source ? c->source(c->user) : c->last_ms;
    if (now > c->last_ms) {
        c->accum_ms += now - c->last_ms;
        c->last_ms = now; /* keep last_ms monotonic: a backwards reading is ignored */
    }

    uint32_t due = 0;
    while (c->accum_ms >= c->tick_ms) {
        c->accum_ms -= c->tick_ms;
        c->sim_ms += c->tick_ms;
        c->ticks += 1;
        due += 1;
    }
    return due;
}

uint32_t arc_clock_advance_capped(arc_clock *c, uint32_t max_ticks)
{
    uint64_t now = c->source ? c->source(c->user) : c->last_ms;
    if (now > c->last_ms) {
        c->accum_ms += now - c->last_ms;
        c->last_ms = now; /* backwards reading ignored (as in arc_clock_advance) */
    }

    uint32_t due = 0;
    while (c->accum_ms >= c->tick_ms) {
        if (max_ticks != 0 && due >= max_ticks) {
            /* Backlog exceeds the cap: drop the whole-tick surplus but keep the
             * sub-tick remainder so the tick cadence stays phase-correct. The
             * sim does not try to replay the stall (bounded catch-up, B-056). */
            c->accum_ms %= c->tick_ms;
            break;
        }
        c->accum_ms -= c->tick_ms;
        c->sim_ms += c->tick_ms;
        c->ticks += 1;
        due += 1;
    }
    return due;
}

uint64_t arc_clock_frame_deadline(uint64_t base_ms, uint64_t frame, uint32_t hz)
{
    if (hz == 0) return base_ms;
    return base_ms + (frame * 1000u) / hz;
}
