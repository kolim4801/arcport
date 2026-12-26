/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_SCENE_WEATHER_H
#define ARCPORT_SCENE_WEATHER_H

#include <stddef.h>
#include <stdint.h>

#define ARC_WEATHER_MAX_DROPS 64u

typedef enum { ARC_WEATHER_CLEAR = 0, ARC_WEATHER_LIGHT_RAIN = 1, ARC_WEATHER_HEAVY_RAIN = 2 } arc_weather_kind;
typedef struct { int x, y, w, h; uint32_t argb; } arc_weather_drop;
typedef struct { arc_weather_kind kind; int override_active; uint64_t seed; } arc_weather;

void arc_weather_init(arc_weather *w, uint64_t seed);
void arc_weather_set(arc_weather *w, arc_weather_kind kind);
void arc_weather_clear_override(arc_weather *w);
void arc_weather_update(arc_weather *w, uint64_t sim_ms);
size_t arc_weather_build_drops(const arc_weather *w, uint64_t time_us, int screen_w, int screen_h, int cam_ox, int cam_oy, int indoor, arc_weather_drop *out, size_t cap);
void arc_weather_ambient_tint(const arc_weather *w, int indoor, uint8_t *r, uint8_t *g, uint8_t *b);

#endif
