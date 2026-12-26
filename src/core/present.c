/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/present.h"
arc_present_cfg arc_present_default(void)
{
    arc_present_cfg c = { 960, 600, 1920, 1200, ARC_FILTER_LINEAR };
    return c;
}
arc_rect arc_present_fit(int rw, int rh, int ow, int oh)
{
    arc_rect r = { 0, 0, ow, oh };
    if (rw <= 0 || rh <= 0 || ow <= 0 || oh <= 0) { r.w = r.h = 0; return r; }
    /* compare aspect ratios with integer math: rw/rh vs ow/oh */
    long long a = (long long)ow * rh, b = (long long)oh * rw;
    if (a > b) { r.w = (int)(b / rh); r.x = (ow - r.w) / 2; }      /* pillarbox */
    else if (a < b) { r.h = (int)(a / rw); r.y = (oh - r.h) / 2; } /* letterbox */
    return r;
}
