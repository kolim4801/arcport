/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/compose.h"

#define SPR_W 24
#define SPR_H 24
#define HEADER_H 48

static const uint32_t COL_BG  = 0xff101828u; /* field (sprite lives here) */
static const uint32_t COL_BAR = 0xff804020u; /* top header bar */

/* 24x24 palette-indexed sprite: a filled diamond. Index 0 is the transparency
 * key (the corners), index 1 the body — so the indexed blit's key path is
 * exercised every frame. */
static const uint32_t SPR_PAL[256] = {
    [0] = 0x00000000u,      /* key (transparent) */
    [1] = 0xffd0c040u,      /* body */
    [2] = 0xff402000u,      /* outline */
};

static uint8_t spr_idx[SPR_H][SPR_W];
static int spr_built;

static void build_sprite(void)
{
    if (spr_built) return;
    const int cx = SPR_W / 2, cy = SPR_H / 2, r = SPR_W / 2;
    for (int y = 0; y < SPR_H; y++)
        for (int x = 0; x < SPR_W; x++) {
            int man = (x < cx ? cx - x : x - cx) + (y < cy ? cy - y : y - cy);
            uint8_t v = 0;                 /* key */
            if (man < r) v = 1;            /* body */
            else if (man == r) v = 2;      /* outline edge */
            spr_idx[y][x] = v;
        }
    spr_built = 1;
}

/* Deterministic sprite position for a frame (ping-pong so adjacent frames stay
 * close and the dirty rect stays small). */
static void sprite_pos(const arc_surface *s, int frame, int *x, int *y)
{
    int span = s->w - SPR_W;
    if (span < 1) span = 1;
    int64_t f = frame < 0 ? 0 : frame;
    /* widened: frame may be any non-negative int (e.g. --frame INT_MAX) */
    int t = (int)((f * 3) % ((int64_t)2 * span));
    *x = t < span ? t : 2 * span - t;
    *y = (s->h > HEADER_H + SPR_H) ? (s->h * 2) / 3 : 0;
}

/* Restore the static background (field + header bar) inside r. */
static void restore_bg(arc_surface *s, arc_rect r)
{
    arc_surface_fill_rect(s, r, COL_BG);
    int x0 = r.x > 0 ? r.x : 0, y0 = r.y > 0 ? r.y : 0;
    int x1 = r.x + r.w < s->w ? r.x + r.w : s->w;
    int y1 = r.y + r.h < HEADER_H ? r.y + r.h : HEADER_H;
    if (x1 > x0 && y1 > y0) {
        arc_rect bar = { x0, y0, x1 - x0, y1 - y0 };
        arc_surface_fill_rect(s, bar, COL_BAR);
    }
}

static void draw_background(arc_surface *s)
{
    arc_surface_fill(s, COL_BG);
    arc_rect bar = { 0, 0, s->w, HEADER_H };
    arc_surface_fill_rect(s, bar, COL_BAR);
}

void arc_compose_init(arc_surface *s)
{
    build_sprite();
    draw_background(s);
    int x, y;
    sprite_pos(s, 0, &x, &y);
    arc_indexed spr = { &spr_idx[0][0], SPR_W, SPR_H, SPR_PAL, 1, 0 };
    arc_surface_blit_indexed(s, &spr, x, y);
}

void arc_compose_frame(arc_surface *s, int frame)
{
    build_sprite();
    if (frame > 0) { /* erase previous footprint back to the field colour */
        int px, py;
        sprite_pos(s, frame - 1, &px, &py);
        arc_rect old = { px, py, SPR_W, SPR_H };
        restore_bg(s, old);
    }
    int x, y;
    sprite_pos(s, frame, &x, &y);
    arc_indexed spr = { &spr_idx[0][0], SPR_W, SPR_H, SPR_PAL, 1, 0 };
    arc_surface_blit_indexed(s, &spr, x, y);
}

void arc_compose_render(uint32_t *buf, int w, int h, int frame)
{
    if (!buf || w <= 0 || h <= 0) return;
    arc_surface s;
    arc_surface_init(&s, buf, w, h);
    /* O(1) in frame: static background + sprite at the frame's position. The
     * incremental path restores the exact background under the old footprint,
     * so this is bit-identical to the presentation loop (tested). */
    build_sprite();
    draw_background(&s);
    int x, y;
    sprite_pos(&s, frame, &x, &y);
    arc_indexed spr = { &spr_idx[0][0], SPR_W, SPR_H, SPR_PAL, 1, 0 };
    arc_surface_blit_indexed(&s, &spr, x, y);
}
