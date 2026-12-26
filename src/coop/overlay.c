/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "coop/overlay.h"
#include <stddef.h>

/* Marker colours (ARGB8888, opaque). P1 = PC (blue), P2 = companion (orange),
 * matching docs/plan/coop.md "P2 cursor: own sprite colour". */
#define COL_P1        0xFF3060FFu
#define COL_P2        0xFFFF8000u
#define COL_BOUNDARY  0xFF40C0FFu   /* leash visibility edge (cyan) */
#define COL_SPECTATE  0xFF808080u
#define COL_REGROUP   0xFFFFD000u
#define COL_CONTROL   0xFF30C030u
#define COL_UNREACH   0xFFE02020u

static int imin_(int a, int b) { return a < b ? a : b; }

/* 1 if tile (tx,ty) lies inside the camera viewport. Checked BEFORE any
 * tile->pixel conversion so distant tiles never overflow int arithmetic
 * (cam.x + cam.w <= map_w, so the sums below cannot overflow). */
static int in_cam(arc_coop_cam cam, int tx, int ty)
{
    return tx >= cam.x && ty >= cam.y && tx - cam.x < cam.w && ty - cam.y < cam.h;
}

static void put_px(uint32_t *buf, int w, int h, int x, int y, uint32_t c)
{
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    buf[(size_t)y * w + x] = c;
}

/* Fill the pixel rect [x,x+rw) x [y,y+rh), clipped to the surface. */
static void fill_rect(uint32_t *buf, int w, int h, int x, int y, int rw, int rh,
                      uint32_t c)
{
    int yy, xx;
    for (yy = y; yy < y + rh; yy++) {
        if (yy < 0 || yy >= h) continue;
        for (xx = x; xx < x + rw; xx++) {
            if (xx < 0 || xx >= w) continue;
            buf[(size_t)yy * w + xx] = c;
        }
    }
}

/* 1px outline of the pixel rect [x,x+rw) x [y,y+rh), clipped. */
static void frame_rect(uint32_t *buf, int w, int h, int x, int y, int rw, int rh,
                       uint32_t c)
{
    int i;
    if (rw <= 0 || rh <= 0) return;
    for (i = x; i < x + rw; i++) { put_px(buf, w, h, i, y, c); put_px(buf, w, h, i, y + rh - 1, c); }
    for (i = y; i < y + rh; i++) { put_px(buf, w, h, x, i, c); put_px(buf, w, h, x + rw - 1, i, c); }
}

/* Dim a colour by half, channels only. */
static uint32_t dim(uint32_t c)
{
    return 0xFF000000u | ((c >> 1) & 0x007F7F7Fu);
}

/* State swatch colour for the current leash state (unreachable overrides). */
static uint32_t state_colour(const arc_coop_state *s)
{
    if (s->unreachable) return ((s->tick & 8u) != 0u) ? dim(COL_UNREACH) : COL_UNREACH;
    switch (s->p2) {
    case ARC_COOP_CONTROLLED: return COL_CONTROL;
    case ARC_COOP_REGROUP:    return COL_REGROUP;
    default:                  return COL_SPECTATE;
    }
}

void arc_coop_overlay_draw(uint32_t *buf, int w, int h,
                           const arc_coop_state *s, const arc_coop_world *w2)
{
    arc_coop_cam cam;
    int cw, ch, inset, mw, mh, sw;
    uint32_t sc;

    if (!buf || w <= 0 || h <= 0 || !s) return;
    if (!arc_coop_map_valid(w2)) return;

    cam = arc_coop_camera(s, w2);
    if (cam.w <= 0 || cam.h <= 0) return;

    /* Tile cell size in pixels (floor; the camera viewport may not divide the
     * surface exactly — remainder pixels are left as scene). */
    cw = w / cam.w;
    ch = h / cam.h;
    if (cw <= 0 || ch <= 0) return;
    inset = imin_(cw, ch) / 4; /* marker inset inside its cell */
    sc = state_colour(s);
    if (s->paused) sc = dim(sc);

    /* Leash visibility boundary: outline every on-screen tile that is on the
     * edge of P1's current visibility (a visible tile with a non-visible
     * 4-neighbour). O(viewport), no heap, deterministic. */
    {
        int ty, tx;
        for (ty = 0; ty < cam.h; ty++) {
            for (tx = 0; tx < cam.w; tx++) {
                int gx = cam.x + tx, gy = cam.y + ty;
                int px = tx * cw, py = ty * ch;
                if (!arc_coop_in_visibility(s, gx, gy, w2)) continue;
                if (!arc_coop_in_visibility(s, gx - 1, gy, w2) ||
                    !arc_coop_in_visibility(s, gx + 1, gy, w2) ||
                    !arc_coop_in_visibility(s, gx, gy - 1, w2) ||
                    !arc_coop_in_visibility(s, gx, gy + 1, w2))
                    frame_rect(buf, w, h, px, py, cw, ch, COL_BOUNDARY);
            }
        }
    }

    /* P1 marker (always drawn). */
    mw = cw - 2 * inset; if (mw < 1) mw = 1;
    mh = ch - 2 * inset; if (mh < 1) mh = 1;
    if (in_cam(cam, s->p1x, s->p1y))
        fill_rect(buf, w, h, (s->p1x - cam.x) * cw + inset,
                  (s->p1y - cam.y) * ch + inset, mw, mh,
                  s->paused ? dim(COL_P1) : COL_P1);

    /* P2 companion marker: only when a slot is assigned (not while spectating,
     * when there is no companion under P2 control), and only when on-screen:
     * a REGROUP companion may be arbitrarily far away. */
    if (s->p2 != ARC_COOP_SPECTATE && in_cam(cam, s->p2x, s->p2y)) {
        int x = (s->p2x - cam.x) * cw + inset;
        int y = (s->p2y - cam.y) * ch + inset;
        uint32_t c2 = (s->p2 == ARC_COOP_CONTROLLED) ? COL_P2 : dim(COL_P2);
        if (s->paused) c2 = dim(c2);
        if (s->unreachable) {
            int left = x > 0 ? x - 1 : 0;
            int top = y > 0 ? y - 1 : 0;
            int right = x + mw < w ? x + mw + 1 : w;
            int bottom = y + mh < h ? y + mh + 1 : h;
            frame_rect(buf, w, h, left, top, right - left, bottom - top, sc);
        }
        fill_rect(buf, w, h, x, y, mw, mh, c2);
    }

    /* Leash-state swatch, top-left corner. */
    sw = imin_(w, h) / 20; if (sw < 4) sw = 4;
    fill_rect(buf, w, h, 2, 2, sw, sw, sc);
    frame_rect(buf, w, h, 2, 2, sw, sw, 0xFF000000u);
}
