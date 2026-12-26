/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/gametime.h"
#include <string.h>

void arc_gametime_init(arc_gametime *gt, const arc_gametime_cfg *cfg)
{
    if (!gt) return;
    memset(gt, 0, sizeof(*gt));
    if (cfg && cfg->ms_per_minute > 0) {
        gt->cfg = *cfg;
    } else {
        gt->cfg.ms_per_minute = ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED;
    }
}

void arc_gametime_seed_base(arc_gametime *gt, const arc_gametime_save_base *base)
{
    arc_gametime_load(gt, base);
}

void arc_gametime_save(const arc_gametime *gt, const arc_clock *clk, arc_gametime_save_base *out)
{
    if (!out) return;
    uint64_t sim_ms = clk ? arc_clock_sim_ms(clk) : 0;
    uint64_t now_ms = arc_gametime_now_ms_from_sim(gt, sim_ms);
    arc_gametime_calendar cal;
    arc_gametime_ms_to_calendar(gt, now_ms, &cal);
    out->day = cal.day;
    out->hour = cal.hour;
    out->minute = cal.minute;
    out->sub_ms = cal.sub_ms;
}

void arc_gametime_load(arc_gametime *gt, const arc_gametime_save_base *in)
{
    if (!gt) return;
    if (in) {
        gt->base_game_ms = arc_gametime_calendar_to_ms(gt, in->day, in->hour, in->minute, in->sub_ms);
    } else {
        gt->base_game_ms = 0;
    }
    gt->paused = false;
    gt->pause_frozen_sim_ms = 0;
    gt->paused_accum_ms = 0;
}

void arc_gametime_pause(arc_gametime *gt, const arc_clock *clk)
{
    if (!gt || gt->paused) return;
    gt->paused = true;
    gt->pause_frozen_sim_ms = clk ? arc_clock_sim_ms(clk) : 0;
}

void arc_gametime_resume(arc_gametime *gt)
{
    if (!gt || !gt->paused) return;
    gt->paused = false;
}

void arc_gametime_resume_clock(arc_gametime *gt, const arc_clock *clk)
{
    if (!gt || !gt->paused) return;
    if (clk) {
        uint64_t sim = arc_clock_sim_ms(clk);
        if (sim > gt->pause_frozen_sim_ms) {
            gt->paused_accum_ms += (sim - gt->pause_frozen_sim_ms);
        }
    }
    gt->paused = false;
}

bool arc_gametime_is_paused(const arc_gametime *gt)
{
    return gt ? gt->paused : false;
}

uint32_t arc_gametime_advance(arc_gametime *gt, arc_clock *clk, uint32_t max_ticks)
{
    if (!gt || !clk) return 0;
    if (gt->paused) {
        /* Game time does not advance while paused (§7/§8). */
        return 0;
    }
    if (max_ticks > 0) {
        return arc_clock_advance_capped(clk, max_ticks);
    }
    return arc_clock_advance(clk);
}

uint64_t arc_gametime_now_ms(const arc_gametime *gt, const arc_clock *clk)
{
    uint64_t sim_ms = clk ? arc_clock_sim_ms(clk) : 0;
    return arc_gametime_now_ms_from_sim(gt, sim_ms);
}

uint64_t arc_gametime_now_ms_from_sim(const arc_gametime *gt, uint64_t sim_ms)
{
    if (!gt) return 0;
    uint64_t effective_sim;
    if (gt->paused) {
        effective_sim = (gt->pause_frozen_sim_ms >= gt->paused_accum_ms) ?
                        (gt->pause_frozen_sim_ms - gt->paused_accum_ms) : 0;
    } else {
        effective_sim = (sim_ms >= gt->paused_accum_ms) ?
                        (sim_ms - gt->paused_accum_ms) : 0;
    }
    return gt->base_game_ms + effective_sim;
}

uint32_t arc_gametime_get_day_since_startup(const arc_gametime *gt, const arc_clock *clk)
{
    arc_gametime_calendar cal;
    arc_gametime_ms_to_calendar(gt, arc_gametime_now_ms(gt, clk), &cal);
    return cal.day;
}

uint32_t arc_gametime_get_hours_since_startup(const arc_gametime *gt, const arc_clock *clk)
{
    uint32_t ms_per_min = (gt && gt->cfg.ms_per_minute > 0) ?
                          gt->cfg.ms_per_minute : ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED;
    uint64_t total_minutes = arc_gametime_now_ms(gt, clk) / ms_per_min;
    return (uint32_t)(total_minutes / ARC_GAMETIME_MINUTES_PER_HOUR);
}

uint32_t arc_gametime_get_current_hour(const arc_gametime *gt, const arc_clock *clk)
{
    arc_gametime_calendar cal;
    arc_gametime_ms_to_calendar(gt, arc_gametime_now_ms(gt, clk), &cal);
    return cal.hour;
}

uint32_t arc_gametime_get_current_minute(const arc_gametime *gt, const arc_clock *clk)
{
    arc_gametime_calendar cal;
    arc_gametime_ms_to_calendar(gt, arc_gametime_now_ms(gt, clk), &cal);
    return cal.minute;
}

uint64_t arc_gametime_calendar_to_ms(const arc_gametime *gt, uint32_t day, uint32_t hour,
                                     uint32_t minute, uint32_t sub_ms)
{
    uint64_t total_minutes = ((uint64_t)day * ARC_GAMETIME_HOURS_PER_DAY + hour) *
                             ARC_GAMETIME_MINUTES_PER_HOUR + minute;
    uint32_t ms_per_min = (gt && gt->cfg.ms_per_minute > 0) ?
                          gt->cfg.ms_per_minute : ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED;
    return total_minutes * (uint64_t)ms_per_min + sub_ms;
}

void arc_gametime_ms_to_calendar(const arc_gametime *gt, uint64_t game_ms,
                                 arc_gametime_calendar *out)
{
    if (!out) return;
    uint32_t ms_per_min = (gt && gt->cfg.ms_per_minute > 0) ?
                          gt->cfg.ms_per_minute : ARC_GAMETIME_MS_PER_MINUTE_UNVERIFIED;
    uint64_t total_minutes = game_ms / ms_per_min;
    out->sub_ms = (uint32_t)(game_ms % ms_per_min);
    out->minute = (uint32_t)(total_minutes % ARC_GAMETIME_MINUTES_PER_HOUR);
    uint64_t total_hours = total_minutes / ARC_GAMETIME_MINUTES_PER_HOUR;
    out->hour = (uint32_t)(total_hours % ARC_GAMETIME_HOURS_PER_DAY);
    out->day = (uint32_t)(total_hours / ARC_GAMETIME_HOURS_PER_DAY);
}
