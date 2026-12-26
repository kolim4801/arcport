/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Game calendar and time derivation on top of arc_clock (SA-12, B-092).
 *
 * Implements the buildable game-time half of docs/spec/timing-model.md §2 and §8:
 * - Derives day, hour, minute, and hours-since-startup from sim_ms plus a seeded
 *   saved calendar base.
 * - Game-minute rate is a configuration parameter with a named default constant
 *   marked UNVERIFIED (B-071, spike S2b), never hardcoded in callers.
 * - The persisted time origin is game time (day/hour/minute/sub_ms), not sim_ms;
 *   on load the base is seeded from the save and live queries rebase off sim_ms.
 * - Handles pause/break: game time does not advance while paused, and resume
 *   uses capped advance to prevent unbounded catch-up bursts.
 *
 * Integer-only, float-free, libc-only, deterministic (D-025/D-026). Error codes
 * not aborts. */
#ifndef ARCPORT_GAMETIME_H
#define ARCPORT_GAMETIME_H

#include <stdint.h>
#include <stdbool.h>
#include "core/clock.h"

/* Status error codes (error codes not aborts). */
#define ARC_GAMETIME_OK      0
#define ARC_GAMETIME_EINVAL -2

/* UNVERIFIED (B-071, spike S2b): placeholder simulated ms per game minute.
 * In the original, the real-time to game-time conversion rate is an engine
 * constant/config observed via clock widget advancement under Proton.
 * Kept as a configurable constant, never hardcoded in callers. */
#define ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED 1000u

/* Calendar conversion constants (facts from SA-06 opcodes and solar calendar):
 * 60 minutes per hour, 24 hours per day, 1440 minutes per day. */
#define ARC_GAMETIME_MINUTES_PER_HOUR 60u
#define ARC_GAMETIME_HOURS_PER_DAY    24u
#define ARC_GAMETIME_MINUTES_PER_DAY  (ARC_GAMETIME_MINUTES_PER_HOUR * ARC_GAMETIME_HOURS_PER_DAY)

/* UNVERIFIED (B-071, spike S2f): placeholder scroll pixels per logic tick.
 * Derived from HighRes ScrollFPS 60 / ScrollDist 30. Exact conversion is
 * unverified; integer-only logic tick movement is guaranteed (D-007). */
#define ARC_TIMING_SCROLL_PX_PER_TICK_UNVERIFIED 5u

/* Configuration for game-time rate. */
typedef struct {
    uint32_t ms_per_minute; /* sim ms per game minute (>0). Defaults to
                             * ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED if 0. */
} arc_gametime_cfg;

/* Calendar breakdown representing in-game date/time (§2). */
typedef struct {
    uint32_t day;    /* Day number (days since campaign startup, 0-indexed) */
    uint32_t hour;   /* Current hour of day (0..23) */
    uint32_t minute; /* Current minute of hour (0..59) */
    uint32_t sub_ms; /* Remainder within the current minute in milliseconds */
} arc_gametime_calendar;

/* Saved game-time base for save/load hooks (SA-12 §8). */
typedef struct {
    uint32_t day;
    uint32_t hour;
    uint32_t minute;
    uint32_t sub_ms;
} arc_gametime_save_base;

/* Live game-time state (libc-only, caller-owned, zero-heap). */
typedef struct {
    arc_gametime_cfg cfg;
    uint64_t         base_game_ms;        /* seeded base in canonical game ms */
    bool             paused;
    uint64_t         pause_frozen_sim_ms; /* sim_ms when pause started */
    uint64_t         paused_accum_ms;     /* accumulated sim_ms discarded or frozen during pause */
} arc_gametime;

/* Initialise game-time with configuration.
 * If cfg is NULL, default values (ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED) are used. */
void arc_gametime_init(arc_gametime *gt, const arc_gametime_cfg *cfg);

/* Seed the base game-time calendar (e.g. on new game or load). */
void arc_gametime_seed_base(arc_gametime *gt, const arc_gametime_save_base *base);

/* Export current game time as a save base for persistence (§8). */
void arc_gametime_save(const arc_gametime *gt, const arc_clock *clk, arc_gametime_save_base *out);

/* Import a saved base into gt, resetting within-run offsets (for load, §8). */
void arc_gametime_load(arc_gametime *gt, const arc_gametime_save_base *in);

/* Pause and resume controls (§7, §8). */
void arc_gametime_pause(arc_gametime *gt, const arc_clock *clk);
void arc_gametime_resume(arc_gametime *gt);
void arc_gametime_resume_clock(arc_gametime *gt, const arc_clock *clk);
bool arc_gametime_is_paused(const arc_gametime *gt);

/* Advances clock with capped advance and updates game-time.
 * If paused, does not advance clock and returns 0 ticks.
 * On resume/running, uses arc_clock_advance_capped(clk, max_ticks) (or advance if max_ticks==0). */
uint32_t arc_gametime_advance(arc_gametime *gt, arc_clock *clk, uint32_t max_ticks);

/* Returns canonical game-time in ms corresponding to current clock / sim_ms. */
uint64_t arc_gametime_now_ms(const arc_gametime *gt, const arc_clock *clk);
uint64_t arc_gametime_now_ms_from_sim(const arc_gametime *gt, uint64_t sim_ms);

/* Calendar accessors corresponding to Arcanum SA-06 opcodes (§2). */
uint32_t arc_gametime_get_day_since_startup(const arc_gametime *gt, const arc_clock *clk);
uint32_t arc_gametime_get_hours_since_startup(const arc_gametime *gt, const arc_clock *clk);
uint32_t arc_gametime_get_current_hour(const arc_gametime *gt, const arc_clock *clk);
uint32_t arc_gametime_get_current_minute(const arc_gametime *gt, const arc_clock *clk);

/* Conversion functions between calendar and canonical game-time key. */
uint64_t arc_gametime_calendar_to_ms(const arc_gametime *gt, uint32_t day, uint32_t hour,
                                     uint32_t minute, uint32_t sub_ms);
void arc_gametime_ms_to_calendar(const arc_gametime *gt, uint64_t game_ms,
                                 arc_gametime_calendar *out);

/* Helper to compute scroll offset in integer pixels over elapsed logic ticks.
 * Independent of presentation refresh rate (D-007, §6/§7). */
static inline uint64_t arc_timing_scroll_pos(uint64_t ticks, uint32_t px_per_tick)
{
    return ticks * (uint64_t)px_per_tick;
}

#endif
