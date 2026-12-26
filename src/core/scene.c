/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/scene.h"
#include <stddef.h>

static inline uint32_t border_pixel(int x, int y)
{
    return (((x >> 3) + (y >> 3)) & 1) ? 0xffc8c8c8u : 0xff282828u;
}

void arc_scene_render(uint32_t *argb_buf, int w, int h, int frame)
{
    if (!argb_buf || w <= 0 || h <= 0) return;
    /* Horizontal red / vertical green gradient, a frame-advanced blue wash, and
     * a moving vertical bar + a 16 px checkerboard border so scaling/filtering
     * and fit-rect geometry are visible and deterministic. */
    int bar = frame % w;
    int wm1 = w - 1 > 0 ? w - 1 : 1;
    int hm1 = h - 1 > 0 ? h - 1 : 1;
    uint8_t b = (uint8_t)((unsigned)frame * 4u);
    uint8_t r_lut[2048];
    if (w <= 32 || h <= 32 || w > (int)sizeof(r_lut)) {
        for (int y = 0; y < h; y++) {
            uint32_t *row = argb_buf + (size_t)y * w;
            uint8_t g = (uint8_t)(((uint64_t)y * 255) / hm1);
            uint32_t base_gb = 0xff000000u | ((uint32_t)g << 8) | b;
            for (int x = 0; x < w; x++) {
                if (x < 16 || y < 16 || x >= w - 16 || y >= h - 16) {
                    row[x] = border_pixel(x, y);
                } else if (x == bar) {
                    row[x] = 0xffffffffu;
                } else {
                    uint8_t r = (uint8_t)(((uint64_t)x * 255) / wm1);
                    row[x] = base_gb | ((uint32_t)r << 16);
                }
            }
        }
        return;
    }

    for (int x = 0; x < w; x++) {
        r_lut[x] = (uint8_t)((x * 255) / wm1);
    }
    for (int y = 0; y < h; y++) {
        uint32_t *row = argb_buf + (size_t)y * w;
        if (y < 16 || y >= h - 16) {
            for (int x = 0; x < w; x++) {
                row[x] = border_pixel(x, y);
            }
            continue;
        }
        uint8_t g = (uint8_t)(((uint64_t)y * 255) / hm1);
        uint32_t base_gb = 0xff000000u | ((uint32_t)g << 8) | b;
        for (int x = 16; x < w - 16; x++) {
            row[x] = base_gb | ((uint32_t)r_lut[x] << 16);
        }
        if (bar >= 16 && bar < w - 16) {
            row[bar] = 0xffffffffu;
        }
        for (int x = 0; x < 16; x++) {
            row[x] = border_pixel(x, y);
        }
        for (int x = w - 16; x < w; x++) {
            row[x] = border_pixel(x, y);
        }
    }
}

uint32_t arc_scene_checksum(const uint32_t *argb_buf, int w, int h)
{
    uint32_t hsh = 2166136261u; /* FNV-1a 32 offset basis */
    if (!argb_buf || w <= 0 || h <= 0) return hsh;
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) {
        uint32_t px = argb_buf[i];
        uint8_t bytes[4] = { (uint8_t)(px >> 24), (uint8_t)(px >> 16),
                             (uint8_t)(px >> 8), (uint8_t)px };
        for (int k = 0; k < 4; k++) {
            hsh ^= bytes[k];
            hsh *= 16777619u; /* FNV prime */
        }
    }
    return hsh;
}
