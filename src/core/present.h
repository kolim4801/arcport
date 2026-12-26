/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Presentation geometry: internal render size -> output size, "fit" (letterbox, keep aspect).
 * Default parity with the handheld: 960x600 -> 1920x1200, fit, linear (DECISIONS D-006). */
#ifndef ARCPORT_PRESENT_H
#define ARCPORT_PRESENT_H
typedef struct { int x, y, w, h; } arc_rect;
enum arc_filter { ARC_FILTER_LINEAR = 0, ARC_FILTER_NEAREST = 1 };
typedef struct {
    int render_w, render_h, out_w, out_h;
    enum arc_filter filter;
} arc_present_cfg;
arc_present_cfg arc_present_default(void);
arc_rect arc_present_fit(int render_w, int render_h, int out_w, int out_h);
#endif
