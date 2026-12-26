/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scene/weather.h"

#include <assert.h>
#include <stdint.h>

int main(void)
{
    arc_weather weather;
    arc_weather_drop drops[ARC_WEATHER_MAX_DROPS], same[ARC_WEATHER_MAX_DROPS];
    (void)same;
    size_t i, count;
    uint8_t r, g, b;

    arc_weather_init(&weather, 42);
    assert(arc_weather_build_drops(&weather, 0, 960, 600, 0, 0, 0, drops, 64) == 0);
    r = g = b = 255;
    arc_weather_ambient_tint(&weather, 0, &r, &g, &b);
    assert(r == 255 && g == 255 && b == 255);

    arc_weather_set(&weather, ARC_WEATHER_LIGHT_RAIN);
    count = arc_weather_build_drops(&weather, 120000, 960, 600, 1000, -900, 0, drops, 64);
    assert(count == 28);
    assert(arc_weather_build_drops(&weather, 120000, 960, 600, 1000, -900, 0, same, 64) == count);
    for (i = 0; i < count; ++i) {
        assert(drops[i].x >= 0 && drops[i].x < 960 && drops[i].y >= 0 && drops[i].y < 600);
        assert(drops[i].x == same[i].x && drops[i].y == same[i].y);
        assert(drops[i].w == same[i].w && drops[i].h == same[i].h && drops[i].argb == same[i].argb);
    }
    assert(arc_weather_build_drops(&weather, 180000, 960, 600, 1000, -900, 0, same, 64) == count);
    assert(drops[0].x != same[0].x && drops[0].y != same[0].y);
    r = g = b = 255;
    arc_weather_ambient_tint(&weather, 0, &r, &g, &b);
    assert(r < 255 && g < 255 && b < 255 && b >= g && g >= r);

    arc_weather_set(&weather, ARC_WEATHER_HEAVY_RAIN);
    assert(arc_weather_build_drops(&weather, 0, 960, 600, 0, 0, 0, drops, 64) == 64);
    for (i = 0; i < 64; ++i)
        assert(drops[i].x >= 0 && drops[i].x < 960 && drops[i].y >= 0 && drops[i].y < 600);
    assert(arc_weather_build_drops(&weather, 0, 960, 600, 0, 0, 0, drops, 7) == 7);
    r = g = b = 255;
    arc_weather_ambient_tint(&weather, 0, &r, &g, &b);
    assert(r < 255 && g < 255 && b < 255 && b >= g && g >= r);
    assert(arc_weather_build_drops(&weather, 0, 960, 600, 0, 0, 1, drops, 64) == 0);
    r = g = b = 255;
    arc_weather_ambient_tint(&weather, 1, &r, &g, &b);
    assert(r == 255 && g == 255 && b == 255);

    arc_weather_update(&weather, 0);
    assert(weather.kind == ARC_WEATHER_HEAVY_RAIN);
    arc_weather_clear_override(&weather);
    arc_weather_update(&weather, 169999);
    assert(weather.kind == ARC_WEATHER_CLEAR);
    arc_weather_update(&weather, 170000);
    assert(weather.kind == ARC_WEATHER_LIGHT_RAIN);
    arc_weather_update(&weather, 215000);
    assert(weather.kind == ARC_WEATHER_HEAVY_RAIN);
    arc_weather_update(&weather, 240000);
    assert(weather.kind == ARC_WEATHER_CLEAR);
    return 0;
}
