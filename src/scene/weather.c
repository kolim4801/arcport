/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "weather.h"

static uint64_t drop_hash(uint64_t x)
{
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static int wrap(int64_t value, int extent)
{
    int64_t result = value % extent;
    return (int)(result < 0 ? result + extent : result);
}

void arc_weather_init(arc_weather *w, uint64_t seed)
{
    if (w) {
        w->kind = ARC_WEATHER_CLEAR;
        w->override_active = 0;
        w->seed = seed;
    }
}

void arc_weather_set(arc_weather *w, arc_weather_kind kind)
{
    if (w) {
        w->kind = kind;
        w->override_active = 1;
    }
}

void arc_weather_clear_override(arc_weather *w)
{
    if (w) w->override_active = 0;
}

void arc_weather_update(arc_weather *w, uint64_t sim_ms)
{
    uint64_t phase;
    if (!w || w->override_active) return;
    phase = sim_ms % UINT64_C(240000);
    w->kind = phase < 170000 ? ARC_WEATHER_CLEAR :
              phase < 215000 ? ARC_WEATHER_LIGHT_RAIN : ARC_WEATHER_HEAVY_RAIN;
}

size_t arc_weather_build_drops(const arc_weather *w, uint64_t time_us, int screen_w, int screen_h, int cam_ox, int cam_oy, int indoor, arc_weather_drop *out, size_t cap)
{
    size_t i, count;
    int heavy;
    uint64_t t_ms;
    if (!w || !out || !cap || indoor || w->kind == ARC_WEATHER_CLEAR ||
        screen_w <= 0 || screen_h <= 0) return 0;
    heavy = w->kind == ARC_WEATHER_HEAVY_RAIN;
    count = heavy ? 64u : 28u;
    if (count > cap) count = cap;
    if (count > ARC_WEATHER_MAX_DROPS) count = ARC_WEATHER_MAX_DROPS;
    t_ms = time_us / 1000u;
    for (i = 0; i < count; ++i) {
        uint64_t hash = drop_hash(w->seed + (uint64_t)i);
        out[i].x = wrap((int64_t)(hash % (uint64_t)screen_w) - (int64_t)(t_ms / 6u) - cam_ox, screen_w);
        out[i].y = wrap((int64_t)((hash >> 32) % (uint64_t)screen_h) + (int64_t)(t_ms / 2u) - cam_oy, screen_h);
        out[i].w = 2;
        out[i].h = heavy ? 14 : 10;
        out[i].argb = heavy ? 0x55A8C4E0u : 0x4098B4D0u;
    }
    return count;
}

void arc_weather_ambient_tint(const arc_weather *w, int indoor, uint8_t *r, uint8_t *g, uint8_t *b)
{
    int heavy;
    if (!w || indoor || w->kind == ARC_WEATHER_CLEAR || !r || !g || !b) return;
    heavy = w->kind == ARC_WEATHER_HEAVY_RAIN;
    *r = (uint8_t)((unsigned)*r * (heavy ? 195u : 230u) / 255u);
    *g = (uint8_t)((unsigned)*g * (heavy ? 204u : 234u) / 255u);
    *b = (uint8_t)((unsigned)*b * (heavy ? 222u : 244u) / 255u);
}
