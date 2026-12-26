/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "core/present.h"
static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
int main(void)
{
    arc_present_cfg c = arc_present_default();
    EXPECT(c.render_w == 960 && c.render_h == 600 && c.out_w == 1920 && c.out_h == 1200);
    EXPECT(c.filter == ARC_FILTER_LINEAR);
    arc_rect r = arc_present_fit(960, 600, 1920, 1200); /* exact 2x */
    EXPECT(r.x == 0 && r.y == 0 && r.w == 1920 && r.h == 1200);
    r = arc_present_fit(800, 600, 1920, 1200); /* 4:3 -> pillarbox */
    EXPECT(r.w == 1600 && r.h == 1200 && r.x == 160 && r.y == 0);
    r = arc_present_fit(960, 600, 1920, 1080); /* 16:10 on 16:9 */
    EXPECT(r.h == 1080 && r.w == 1728 && r.x == 96);
    if (!fails) puts("present: OK");
    return fails != 0;
}
