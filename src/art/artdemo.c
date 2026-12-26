/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Decoded-ART cache present-path demo — see artdemo.h. */
#include "art/artdemo.h"

#include <stdlib.h>
#include <string.h>

#include "art/artres.h"
#include "art/artsynth.h"

#define DEMO_FRAMES 128u   /* distinct synth frames (the cacheable key space) */
#define DEMO_SPR    48u    /* sprite side in pixels */
#define DEMO_WINDOW 3u     /* frames visible (pinned) per present frame */
#define DEMO_PATH   "demo\\sprite.art"

static const uint32_t COL_BG = 0xff101828u;

struct arc_art_demo {
    uint8_t   *art;   /* synth .art bytes (the whole key space) */
    size_t     artlen;
    arc_artres *res;  /* the live decoded-ART cache */
    int        w, h;
};

/* In-memory source: every path resolves to the one synth art. */
static int demo_src_read(void *ctx, const char *path, void **data, size_t *size)
{
    arc_art_demo *d = (arc_art_demo *)ctx;
    (void)path;
    void *p = malloc(d->artlen);
    if (!p) { return -1; }
    memcpy(p, d->art, d->artlen);
    *data = p;
    *size = d->artlen;
    return 0;
}

arc_art_demo *arc_art_demo_create(int render_w, int render_h, size_t budget_bytes)
{
    if (render_w <= 0 || render_h <= 0) { return NULL; }
    arc_art_demo *d = (arc_art_demo *)calloc(1, sizeof *d);
    if (!d) { return NULL; }
    d->w = render_w;
    d->h = render_h;
    d->art = arc_art_synth(DEMO_FRAMES, DEMO_SPR, DEMO_SPR, &d->artlen);
    if (!d->art) { free(d); return NULL; }
    arc_map_source src = { d, demo_src_read, NULL, NULL, NULL };
    d->res = arc_artres_new(src, budget_bytes, 0);
    if (!d->res) { free(d->art); free(d); return NULL; }
    return d;
}

void arc_art_demo_destroy(arc_art_demo *d)
{
    if (!d) { return; }
    arc_artres_free(d->res);
    free(d->art);
    free(d);
}

/* Blit a decoded ARGB frame at (dx,dy), clipped to the surface, skipping fully
 * transparent (alpha 0) pixels. The demo is not perf-critical; the real
 * renderer path uses the compositor primitives (compositor.h). */
static void blit_argb(arc_surface *s, const uint32_t *px, int pw, int ph, int dx, int dy)
{
    for (int y = 0; y < ph; y++) {
        int sy = dy + y;
        if (sy < 0 || sy >= s->h) { continue; }
        for (int x = 0; x < pw; x++) {
            int sx = dx + x;
            if (sx < 0 || sx >= s->w) { continue; }
            uint32_t c = px[(size_t)y * pw + x];
            if ((c >> 24) == 0) { continue; }   /* transparent */
            s->px[(size_t)sy * s->w + sx] = c;
        }
    }
}

void arc_art_demo_compose(void *ctx, arc_surface *s, uint64_t frame)
{
    arc_art_demo *d = (arc_art_demo *)ctx;
    arc_surface_fill(s, COL_BG);

    /* A scrolling window of DEMO_WINDOW frames is the visible (pinned) set. */
    arc_artres_view_begin(d->res);
    int y = (s->h - (int)DEMO_SPR) / 2;
    for (uint32_t i = 0; i < DEMO_WINDOW; i++) {
        uint32_t fr = (uint32_t)((frame + i) % DEMO_FRAMES);
        uint32_t pw = 0, ph = 0;
        const uint32_t *px = arc_artres_use(d->res, DEMO_PATH, fr, &pw, &ph);
        if (!px) { continue; }
        int x = 16 + (int)i * ((int)DEMO_SPR + 16);
        blit_argb(s, px, (int)pw, (int)ph, x, y);
    }
    arc_artres_view_end(d->res);

    arc_surface_dirty_all(s); /* demo repaints the whole surface each frame */
}

int arc_art_demo_art_stats(void *ctx, arc_cache_stats *out)
{
    arc_art_demo *d = (arc_art_demo *)ctx;
    if (!d || !out) { return -1; }
    arc_artres_cache_stats(d->res, out);
    return 0;
}
