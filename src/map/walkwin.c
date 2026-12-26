/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "map/walkwin.h"

#include <string.h>

/* Clamped window geometry for a camera at (cx, cy) on a mw x mh map. */
static void win_origin(uint64_t mw, uint64_t mh, int cx, int cy,
                       int *ox, int *oy, uint32_t *w, uint32_t *h)
{
    uint64_t gw = mw < ARC_WALKWIN_SIZE ? mw : ARC_WALKWIN_SIZE;
    uint64_t gh = mh < ARC_WALKWIN_SIZE ? mh : ARC_WALKWIN_SIZE;
    int nx = cx - (int)(gw / 2);
    int ny = cy - (int)(gh / 2);
    if (nx < 0) nx = 0;
    if (ny < 0) ny = 0;
    if (nx + (int)gw > (int)mw) nx = (int)mw - (int)gw;
    if (ny + (int)gh > (int)mh) ny = (int)mh - (int)gh;
    *ox = nx;
    *oy = ny;
    *w = (uint32_t)gw;
    *h = (uint32_t)gh;
}

/* Stamp every sector covering the window at (win->ox, win->oy) into the
 * (cleared) grid — the B-106 attach loop, sector order fixed row-major for
 * determinism. The caller guarantees the sectors are already resident. */
static void win_stamp(arc_walk_win *win)
{
    arc_proto_registry *protos = arc_map_loader_protos(win->loader);
    int sx0 = win->ox / 64, sy0 = win->oy / 64;
    int sx1 = (win->ox + (int)win->w - 1) / 64;
    int sy1 = (win->oy + (int)win->h - 1) / 64;
    for (int sy = sy0; sy <= sy1; sy++) {
        for (int sx = sx0; sx <= sx1; sx++) {
            const arc_sec *sec =
                arc_map_loader_sector_sec(win->loader, (uint32_t)sx, (uint32_t)sy);
            if (sec) {
                arc_walk_grid_stamp_sector_at(&win->grid, sec, protos,
                                              sx * 64 - win->ox,
                                              sy * 64 - win->oy,
                                              win->ox, win->oy);
            }
        }
    }
    for (int i = 0; i < win->open_door_count; i++) {
        int64_t lx = (int64_t)win->open_doors_tx[i] - (int64_t)win->ox;
        int64_t ly = (int64_t)win->open_doors_ty[i] - (int64_t)win->oy;
        if (lx >= 0 && ly >= 0 && (uint64_t)lx < win->w && (uint64_t)ly < win->h) {
            arc_walk_grid_clear_tile(&win->grid, (int)lx, (int)ly);
        }
    }
}

int arc_walk_win_init(arc_walk_win *w, arc_map_loader *loader, int cx, int cy)
{
    if (!w || !loader) return -1;
    memset(w, 0, sizeof *w);
    uint64_t mw = arc_map_loader_width(loader);
    uint64_t mh = arc_map_loader_height(loader);
    if (mw == 0 || mh == 0) return -1;

    win_origin(mw, mh, cx, cy, &w->ox, &w->oy, &w->w, &w->h);
    w->loader = loader;
    if (arc_walk_grid_init(&w->grid, w->w, w->h) != 0) {
        memset(w, 0, sizeof *w);
        return -1;
    }
    if (arc_map_loader_view(loader, w->ox, w->oy, (int)w->w, (int)w->h) < 0) {
        arc_walk_win_free(w);
        return -1;
    }
    win_stamp(w);
    return 0;
}

void arc_walk_win_free(arc_walk_win *w)
{
    if (!w) return;
    arc_walk_grid_free(&w->grid);
    w->loader = NULL;
    w->ox = w->oy = 0;
    w->w = w->h = 0;
}

int arc_walk_win_migrate(arc_walk_win *w, int cx, int cy)
{
    if (!w || !w->loader || w->grid.w == 0) return -1;

    /* Keep band: the middle half of the window on both axes. */
    uint32_t qw = w->w / 4, qh = w->h / 4;
    if (cx >= w->ox + (int)qw && cx < w->ox + (int)(w->w - qw) &&
        cy >= w->oy + (int)qh && cy < w->oy + (int)(w->h - qh)) {
        return 0;
    }

    uint64_t mw = arc_map_loader_width(w->loader);
    uint64_t mh = arc_map_loader_height(w->loader);
    if (mw == 0 || mh == 0) return -1;
    int nx, ny;
    uint32_t nw, nh;
    win_origin(mw, mh, cx, cy, &nx, &ny, &nw, &nh);
    if (nx == w->ox && ny == w->oy) return 0;    /* thrash guard (clamped)  */

    /* Resident sectors FIRST; only a successful view clears + re-stamps, so
     * a failure leaves the old window bits and origin fully intact. */
    if (arc_map_loader_view(w->loader, nx, ny, (int)nw, (int)nh) < 0) {
        return -1;
    }
    int old_ox = w->ox, old_oy = w->oy;
    w->ox = nx;
    w->oy = ny;
    arc_walk_grid_clear(&w->grid);               /* reuse the allocation    */
    win_stamp(w);
    if (w->ox != old_ox || w->oy != old_oy) w->restamps++;
    return 1;
}

int arc_walk_win_is_door_open(const arc_walk_win *w, int tx, int ty)
{
    if (!w) return 0;
    for (int i = 0; i < w->open_door_count; i++) {
        if (w->open_doors_tx[i] == tx && w->open_doors_ty[i] == ty) {
            return 1;
        }
    }
    return 0;
}

int arc_walk_win_find_open_door_near(const arc_walk_win *w,
                                     int tx, int ty, int max_dist,
                                     int *out_tx, int *out_ty)
{
    if (!w || max_dist < 0) return 0;
    int64_t best_d = (int64_t)max_dist + 1;
    int found = 0;
    int best_x = 0, best_y = 0;
    for (int i = 0; i < w->open_door_count; i++) {
        int64_t dx = (int64_t)w->open_doors_tx[i] - (int64_t)tx;
        if (dx < 0) dx = -dx;
        int64_t dy = (int64_t)w->open_doors_ty[i] - (int64_t)ty;
        if (dy < 0) dy = -dy;
        int64_t d = (dx > dy) ? dx : dy;
        if (d <= (int64_t)max_dist && d < best_d) {
            best_d = d;
            best_x = w->open_doors_tx[i];
            best_y = w->open_doors_ty[i];
            found = 1;
        }
    }
    if (found) {
        if (out_tx) *out_tx = best_x;
        if (out_ty) *out_ty = best_y;
    }
    return found;
}

int arc_walk_win_toggle_door(arc_walk_win *w, int tx, int ty)
{
    if (!w || !w->grid.words || !w->loader) return -1;
    if (tx < 0 || ty < 0 || (uint64_t)tx >= arc_map_loader_width(w->loader) ||
        (uint64_t)ty >= arc_map_loader_height(w->loader)) return -1;
    for (int i = 0; i < w->open_door_count; i++) {
        if (w->open_doors_tx[i] == tx && w->open_doors_ty[i] == ty) {
            for (int j = i + 1; j < w->open_door_count; j++) {
                w->open_doors_tx[j - 1] = w->open_doors_tx[j];
                w->open_doors_ty[j - 1] = w->open_doors_ty[j];
            }
            w->open_door_count--;
            arc_walk_grid_clear(&w->grid);
            win_stamp(w);
            return 0;
        }
    }
    if (w->open_door_count >= ARC_WALKWIN_MAX_OPEN_DOORS) {
        return -1;
    }
    w->open_doors_tx[w->open_door_count] = tx;
    w->open_doors_ty[w->open_door_count] = ty;
    w->open_door_count++;
    int64_t lx = (int64_t)tx - (int64_t)w->ox;
    int64_t ly = (int64_t)ty - (int64_t)w->oy;
    if (lx >= 0 && ly >= 0 && (uint64_t)lx < w->w && (uint64_t)ly < w->h) {
        arc_walk_grid_clear_tile(&w->grid, (int)lx, (int)ly);
    }
    return 1;
}

void arc_walk_win_clear_doors(arc_walk_win *w)
{
    if (!w) return;
    if (w->open_door_count > 0) {
        w->open_door_count = 0;
        if (w->loader && w->grid.words) {
            arc_walk_grid_clear(&w->grid);
            win_stamp(w);
        }
    }
}
