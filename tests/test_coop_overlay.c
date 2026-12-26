/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for the compositor-free co-op overlay (B-011 / D-046). Draws into
 * a small ARGB buffer and checks: it stays in bounds (ASan), is deterministic,
 * marks P1 (and P2 when controlled), and no-ops on an invalid map. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "coop/overlay.h"
#include "coop/coop.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define W 120
#define H 90

static arc_coop_world open_world(void)
{
    arc_coop_world w;
    w.ctx = NULL; w.walkable = NULL; w.visible = NULL;
    w.map_w = 40; w.map_h = 30;
    return w;
}

/* Count pixels differing from the flat fill, as a cheap "overlay drew" probe. */
static int changed(const uint32_t *buf, uint32_t fill)
{
    int i, n = 0;
    for (i = 0; i < W * H; i++) if (buf[i] != fill) n++;
    return n;
}

/* A REGROUP companion far off-screen on a very wide map must be skipped
 * before tile->pixel conversion (no signed overflow; UBSan in ci-local). */
static void test_distant_companion(void)
{
    enum { BW = 960, BH = 600 };
    uint32_t *buf = malloc(sizeof(uint32_t) * BW * BH);
    arc_coop_world w = open_world();
    arc_coop_state s;
    int i, p2px = 0;
    w.map_w = 50000000;
    arc_coop_init(&s, NULL, 0, 15);
    arc_coop_join(&s, 0, 40000000, 15, &w);
    EXPECT(s.p2 == ARC_COOP_REGROUP);
    for (i = 0; i < BW * BH; i++) buf[i] = 0xFF101010u;
    arc_coop_overlay_draw(buf, BW, BH, &s, &w);
    for (i = 0; i < BW * BH; i++)
        if (buf[i] == 0xFFFF8000u || buf[i] == 0xFF7F4000u) p2px++;
    EXPECT(p2px == 0);                 /* off-screen: no P2 marker drawn */
    free(buf);
}

int main(void)
{
    uint32_t *a = malloc(sizeof(uint32_t) * W * H);
    uint32_t *b = malloc(sizeof(uint32_t) * W * H);
    arc_coop_world w = open_world();
    arc_coop_state s;
    const uint32_t FILL = 0xFF101010u;
    int i;
    test_distant_companion();

    if (!a || !b) { free(a); free(b); puts("overlay: OOM"); return 1; }

    /* Controlled co-op: companion beside P1. Overlay must draw into the buffer. */
    arc_coop_init(&s, NULL, 20, 15);
    arc_coop_join(&s, 0, 21, 15, &w);
    EXPECT(s.p2 == ARC_COOP_CONTROLLED);

    for (i = 0; i < W * H; i++) a[i] = FILL;
    arc_coop_overlay_draw(a, W, H, &s, &w);
    EXPECT(changed(a, FILL) > 0);               /* something was drawn */

    /* Deterministic: a second identical draw yields identical pixels. */
    for (i = 0; i < W * H; i++) b[i] = FILL;
    arc_coop_overlay_draw(b, W, H, &s, &w);
    EXPECT(memcmp(a, b, sizeof(uint32_t) * W * H) == 0);

    /* Invalid map => no-op (buffer unchanged). */
    {
        arc_coop_world bad = w; bad.map_w = 0;
        for (i = 0; i < W * H; i++) b[i] = FILL;
        arc_coop_overlay_draw(b, W, H, &s, &bad);
        EXPECT(changed(b, FILL) == 0);
    }

    /* Spectating (no companion) draws fewer coloured pixels than controlled:
     * the P2 marker is absent. Compare non-fill counts. */
    {
        arc_coop_state sp;
        int ctrl, spec;
        uint32_t *c = malloc(sizeof(uint32_t) * W * H);
        if (c) {
            arc_coop_init(&sp, NULL, 20, 15);   /* spectate, no slot */
            for (i = 0; i < W * H; i++) c[i] = FILL;
            arc_coop_overlay_draw(c, W, H, &sp, &w);
            spec = changed(c, FILL);
            ctrl = changed(a, FILL);
            EXPECT(ctrl > spec);                /* controlled draws the P2 marker too */
            free(c);
        }
    }

    /* Unreachable pulses both the swatch and the P2 border every eight ticks. */
    arc_coop_cam cam = arc_coop_camera(&s, &w);
    int cw = W / cam.w, ch = H / cam.h;
    int inset = (cw < ch ? cw : ch) / 4;
    int p2x = (s.p2x - cam.x) * cw + inset;
    int p2y = (s.p2y - cam.y) * ch + inset;
    int border = (p2y - 1) * W + p2x;
    s.unreachable = 1;
    s.tick = 0;
    for (i = 0; i < W * H; i++) a[i] = FILL;
    arc_coop_overlay_draw(a, W, H, &s, &w);
    EXPECT(a[3 * W + 3] == 0xFFE02020u);
    EXPECT(a[border] == 0xFFE02020u);
    EXPECT(a[p2y * W + p2x] == 0xFFFF8000u);

    s.tick = 8;
    for (i = 0; i < W * H; i++) b[i] = FILL;
    arc_coop_overlay_draw(b, W, H, &s, &w);
    EXPECT(b[3 * W + 3] == 0xFF701010u);
    EXPECT(b[border] == 0xFF701010u);
    EXPECT(b[p2y * W + p2x] == a[p2y * W + p2x]);

    s.tick = 16;
    for (i = 0; i < W * H; i++) b[i] = FILL;
    arc_coop_overlay_draw(b, W, H, &s, &w);
    EXPECT(memcmp(a, b, sizeof(uint32_t) * W * H) == 0);

    free(a); free(b);
    if (!fails) puts("coop_overlay: OK");
    return fails != 0;
}
