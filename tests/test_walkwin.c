/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Migrating walk-window unit tests (B-108, the B-107 follow-up). The map is
 * a synthetic in-memory 256x256 install (4x4 sectors, one blockmask tile per
 * sector) — larger than one ARC_WALKWIN_SIZE window; no game data (LEGAL
 * §3). Covers:
 *   - initial stamp: clamped window geometry + B-106 blockmask bits;
 *   - hysteresis: the keep band (middle half) never re-stamps, the outer
 *     quarter band re-centres + re-stamps exactly once;
 *   - thrash guard: a map smaller than the window never re-stamps (the
 *     re-centred origin clamps to the current one);
 *   - allocation reuse: the grid words pointer is stable across re-stamps
 *     (zero-heap steady state);
 *   - walk beyond the first window: a target outside the initial window is
 *     unplannable (EGOAL), then succeeds via A* after the camera-driven
 *     re-stamp (the lazy-migration loop mirrors arc_realmap_ctl_tick);
 *   - determinism: the full init -> migrate -> walk sequence repeated over a
 *     fresh loader is byte-identical (grid words, stats, path, tick count). */
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/mapkey.h"
#include "fmt/sec.h"
#include "map/maploader.h"
#include "map/mapscene.h"
#include "map/walkgrid.h"
#include "map/walkwin.h"
#include "map/astar.h"
#include "synthetic_install.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- growable buffer + synthetic map.prp / .sec (test_maploader.c shape) */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu64(buf *x, uint64_t v) { for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)(v >> (8 * i)); bput(x, &c, 1); } }
static void bzeros(buf *x, size_t n) { while (n--) { uint8_t z = 0; bput(x, &z, 1); } }

/* FULL sector: 0 lights, constant tiles, roofs, gated blocks, blockmask with
 * the single tile (blk_tx, blk_ty) set, 0 objects. */
static buf make_sec(uint32_t tileword, unsigned blk_tx, unsigned blk_ty)
{
    buf x = {0};
    bu32(&x, 0);
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&x, tileword); }
    bu32(&x, 0);
    for (unsigned i = 0; i < 256; i++) { bu32(&x, 0xABCD0000u + i); }
    bi32(&x, ARC_SEC_VER_FULL);
    bi32(&x, 0);
    bzeros(&x, ARC_SEC_SECTORSCRIPT_SIZE);
    bzeros(&x, ARC_SEC_0003_SIZE);
    uint8_t mask[ARC_SEC_BLOCKMASK_BYTES] = {0};
    unsigned idx = blk_ty * 64u + blk_tx;
    mask[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    bput(&x, mask, sizeof mask);
    bi32(&x, 0);
    return x;
}

static buf make_prp(uint64_t limit_x, uint64_t limit_y)
{
    buf x = {0};
    bu32(&x, 0);
    bu32(&x, 0);
    bu64(&x, limit_x);
    bu64(&x, limit_y);
    return x;
}

/* ---- in-memory map source (path -> bytes) ---- */
#define SRC_MAX 64
typedef struct { char path[600]; buf data; } src_entry;
typedef struct { src_entry e[SRC_MAX]; size_t n; } mem_src;

static void mem_add(mem_src *s, const char *path, buf data)
{
    EXPECT(s->n < SRC_MAX);
    snprintf(s->e[s->n].path, sizeof s->e[s->n].path, "%s", path);
    s->e[s->n].data = data;
    s->n++;
}
static int mem_read(void *ctx, const char *path, void **out, size_t *size)
{
    mem_src *s = (mem_src *)ctx;
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->e[i].path, path) == 0) {
            void *p = malloc(s->e[i].data.n ? s->e[i].data.n : 1);
            if (!p) { return -1; }
            memcpy(p, s->e[i].data.b, s->e[i].data.n);
            *out = p;
            *size = s->e[i].data.n;
            return 0;
        }
    }
    return -1;
}
static void mem_free(mem_src *s)
{
    for (size_t i = 0; i < s->n; i++) { free(s->e[i].data.b); }
}

/* 256x256 map (4x4 sectors), blockmask tile at sector-local (60,60). */
static void build_big_map(mem_src *s)
{
    const char *dir = "maps\\big";
    char p[600];
    char pp[600];
    snprintf(pp, sizeof pp, "%s\\map.prp", dir);
    mem_add(s, pp, make_prp(256, 256));
    for (uint32_t sy = 0; sy < 4; sy++) {
        for (uint32_t sx = 0; sx < 4; sx++) {
            EXPECT(arc_map_sector_path(dir, sx, sy, p, sizeof p) == 0);
            mem_add(s, p, make_sec(0x2A, 60, 60));
        }
    }
}

static arc_map_loader *open_loader(mem_src *s)
{
    arc_map_source ms = { s, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL);
    EXPECT(arc_map_loader_open(m, "maps\\big") == ARC_FMT_OK);
    return m;
}

/* The lazy-migration walk loop (mirrors arc_realmap_ctl_tick: migrate with
 * the camera centre, then A*-plan; a bounded failure falls back to one
 * greedy step). Returns ticks used; arrival via out_cx/out_cy. */
static int walk_to(arc_walk_win *w, arc_astar_ctx *c,
                   int cx, int cy, int tx, int ty,
                   int *out_cx, int *out_cy, uint64_t *restamps,
                   int32_t *px, int32_t *py)
{
    int ticks = 0;
    while ((cx != tx || cy != ty) && ticks < 400) {
        if (arc_walk_win_migrate(w, cx, cy) == 1) { (*restamps)++; }
        int len = 0;
        int rc = arc_astar_find(c, &w->grid, cx - w->ox, cy - w->oy,
                                tx - w->ox, ty - w->oy,
                                px, py, ARC_ASTAR_MAX_NODES, &len);
        if (rc == ARC_ASTAR_OK && len > 0) {
            cx = px[0] + w->ox;
            cy = py[0] + w->oy;
        } else {
            cx += (tx > cx) - (tx < cx);
            cy += (ty > cy) - (ty < cy);
        }
        ticks++;
    }
    *out_cx = cx;
    *out_cy = cy;
    return ticks;
}

static void t_hysteresis_and_stamp(void)
{
    mem_src src = {0};
    build_big_map(&src);
    arc_map_loader *m = open_loader(&src);
    if (!m) { mem_free(&src); return; }

    static arc_walk_win w;
    EXPECT(arc_walk_win_init(&w, m, 32, 32) == 0);
    EXPECT(w.ox == 0 && w.oy == 0);
    EXPECT(w.w == ARC_WALKWIN_SIZE && w.h == ARC_WALKWIN_SIZE);
    EXPECT(w.restamps == 0);
    /* B-106 blockmask bits: sector-local (60,60) in sectors (0,0) and (1,0). */
    EXPECT(arc_walk_grid_blocked(&w.grid, 60, 60) == 1);
    EXPECT(arc_walk_grid_blocked(&w.grid, 64 + 60, 60) == 1);
    EXPECT(arc_walk_grid_walkable(&w.grid, 0, 0) == 1);
    uint32_t blk0 = w.grid.blocked_tiles;

    /* Keep band = middle half [48,144) on both axes: no re-stamp. */
    EXPECT(arc_walk_win_migrate(&w, 96, 96) == 0);
    EXPECT(arc_walk_win_migrate(&w, 143, 143) == 0);
    EXPECT(w.restamps == 0);

    /* Outer quarter band: re-centre on the camera, one re-stamp, same
     * allocation (zero-heap steady state). */
    uint32_t *words0 = w.grid.words;
    EXPECT(arc_walk_win_migrate(&w, 144, 100) == 1);
    EXPECT(w.ox == 144 - 96 && w.oy == 100 - 96);
    EXPECT(w.restamps == 1);
    EXPECT(w.grid.words == words0);
    /* Same blockmask rule in the migrated window: sector (0,0) local (60,60)
     * is map (60,60) -> grid (12,56); sector (2,1) local (60,60) is map
     * (188,124) -> grid (140,120). */
    EXPECT(arc_walk_grid_blocked(&w.grid, 60 - w.ox, 60 - w.oy) == 1);
    EXPECT(arc_walk_grid_blocked(&w.grid, 188 - w.ox, 124 - w.oy) == 1);
    EXPECT(w.grid.blocked_tiles == blk0);          /* same rule, same count */

    arc_walk_win_free(&w);
    arc_map_loader_free(m);
    mem_free(&src);
}

static void t_small_map_guard(void)
{
    mem_src src = {0};
    mem_add(&src, "maps\\big\\map.prp", make_prp(64, 64));
    char p[600];
    EXPECT(arc_map_sector_path("maps\\big", 0, 0, p, sizeof p) == 0);
    mem_add(&src, p, make_sec(0x2A, 60, 60));

    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL);
    EXPECT(arc_map_loader_open(m, "maps\\big") == ARC_FMT_OK);

    static arc_walk_win w;
    EXPECT(arc_walk_win_init(&w, m, 32, 32) == 0);
    EXPECT(w.w == 64 && w.h == 64 && w.ox == 0 && w.oy == 0);
    uint32_t *words0 = w.grid.words;
    /* The re-centred origin clamps to the current one: never re-stamps. */
    EXPECT(arc_walk_win_migrate(&w, 63, 63) == 0);
    EXPECT(arc_walk_win_migrate(&w, 0, 0) == 0);
    EXPECT(arc_walk_win_migrate(&w, 63, 32) == 0);
    EXPECT(arc_walk_win_migrate(&w, 32, 63) == 0);
    EXPECT(w.restamps == 0);
    EXPECT(w.grid.words == words0);

    arc_walk_win_free(&w);
    arc_map_loader_free(m);
    mem_free(&src);
}

static void t_walk_beyond_window_deterministic(void)
{
    mem_src src = {0};
    build_big_map(&src);
    arc_map_loader *m1 = open_loader(&src);
    arc_map_loader *m2 = open_loader(&src);
    if (!m1 || !m2) { mem_free(&src); return; }

    static arc_walk_win w1, w2;
    static arc_astar_ctx c1, c2;
    static int32_t px1[ARC_ASTAR_MAX_NODES], py1[ARC_ASTAR_MAX_NODES];
    static int32_t px2[ARC_ASTAR_MAX_NODES], py2[ARC_ASTAR_MAX_NODES];

    EXPECT(arc_walk_win_init(&w1, m1, 32, 32) == 0);
    /* Target (220,120) lies beyond the initial [0,192) window: unplannable. */
    int len0 = 0;
    EXPECT(arc_astar_find(&c1, &w1.grid, 100, 100, 220, 120,
                          px1, py1, ARC_ASTAR_MAX_NODES, &len0)
           == ARC_ASTAR_EGOAL);

    uint64_t restamps1 = 0;
    int x1, y1;
    int ticks1 = walk_to(&w1, &c1, 100, 100, 220, 120, &x1, &y1,
                         &restamps1, px1, py1);
    EXPECT(x1 == 220 && y1 == 120);                 /* arrived after re-stamp */
    EXPECT(restamps1 >= 1);
    EXPECT(w1.ox + (int)w1.w > 220);                /* final window covers it */

    /* Byte-identical repeat over a fresh loader. */
    EXPECT(arc_walk_win_init(&w2, m2, 32, 32) == 0);
    uint64_t restamps2 = 0;
    int x2, y2;
    int ticks2 = walk_to(&w2, &c2, 100, 100, 220, 120, &x2, &y2,
                         &restamps2, px2, py2);
    EXPECT(ticks1 == ticks2);
    EXPECT(restamps1 == restamps2);
    EXPECT(x1 == x2 && y1 == y2);
    EXPECT(w1.ox == w2.ox && w1.oy == w2.oy && w1.w == w2.w && w1.h == w2.h);
    size_t words_bytes = ((size_t)w1.w * w1.h + 31u) / 32u * 4u;
    EXPECT(memcmp(w1.grid.words, w2.grid.words, words_bytes) == 0);
    EXPECT(w1.grid.blocked_tiles == w2.grid.blocked_tiles);
    EXPECT(w1.grid.mask_blocked == w2.grid.mask_blocked);
    EXPECT(w1.restamps == w2.restamps);
    EXPECT(memcmp(px1, px2, sizeof px1) == 0);
    EXPECT(memcmp(py1, py2, sizeof py1) == 0);

    arc_walk_win_free(&w1);
    arc_walk_win_free(&w2);
    arc_map_loader_free(m1);
    arc_map_loader_free(m2);
    mem_free(&src);
}

static void t_door_toggle_persists_across_migrate(void)
{
    mem_src src = {0};
    build_big_map(&src);
    arc_map_loader *m = open_loader(&src);
    if (!m) { mem_free(&src); return; }

    static arc_walk_win w;
    EXPECT(arc_walk_win_init(&w, m, 32, 32) == 0);
    EXPECT(arc_walk_grid_blocked(&w.grid, 60, 60) == 1);
    EXPECT(arc_walk_win_is_door_open(&w, 60, 60) == 0);

    EXPECT(arc_walk_win_toggle_door(&w, INT_MIN, 60) == -1);
    EXPECT(arc_walk_win_toggle_door(&w, 60, INT_MIN) == -1);
    EXPECT(arc_walk_win_toggle_door(&w, -1, 60) == -1);
    EXPECT(arc_walk_win_toggle_door(&w, 60, -1) == -1);
    EXPECT(arc_walk_win_toggle_door(&w, (int)arc_map_loader_width(m), 60) == -1);
    EXPECT(arc_walk_win_toggle_door(&w, 60, (int)arc_map_loader_height(m)) == -1);

    /* Open door clears the blocked bit immediately and persists across migrate */
    EXPECT(arc_walk_win_toggle_door(&w, 60, 60) == 1);
    EXPECT(arc_walk_win_is_door_open(&w, 60, 60) == 1);
    EXPECT(arc_walk_grid_blocked(&w.grid, 60, 60) == 0);

    EXPECT(arc_walk_win_migrate(&w, 144, 100) == 1);
    EXPECT(arc_walk_win_is_door_open(&w, 60, 60) == 1);
    EXPECT(arc_walk_grid_blocked(&w.grid, 60 - w.ox, 60 - w.oy) == 0);

    /* Second toggle closes the door and restores blocked state */
    EXPECT(arc_walk_win_toggle_door(&w, 60, 60) == 0);
    EXPECT(arc_walk_win_is_door_open(&w, 60, 60) == 0);
    EXPECT(arc_walk_grid_blocked(&w.grid, 60 - w.ox, 60 - w.oy) == 1);

    /* Clear doors removes open overrides after re-opening */
    EXPECT(arc_walk_win_toggle_door(&w, 60, 60) == 1);
    EXPECT(arc_walk_grid_blocked(&w.grid, 60 - w.ox, 60 - w.oy) == 0);
    arc_walk_win_clear_doors(&w);
    EXPECT(arc_walk_win_is_door_open(&w, 60, 60) == 0);
    EXPECT(arc_walk_grid_blocked(&w.grid, 60 - w.ox, 60 - w.oy) == 1);

    arc_walk_win_free(&w);
    arc_map_loader_free(m);
    mem_free(&src);
}

static int count_obj_art(void *user, const arc_obj *obj, uint32_t *art_id)
{
    (void)obj;
    (*(size_t *)user)++;
    *art_id = 0x20001u;
    return 0;
}

static void t_open_portal_skipped_and_found_via_walkwin(void)
{
    synth_buf objs = {0};
    synth_put_instance_ex(&objs, ARC_OBJ_TYPE_PORTAL, 1, 0x20001u, 1, 10, 10, 1, 0, 100);

    buf sec = {0};
    bu32(&sec, 0);
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&sec, 0x2A); }
    bu32(&sec, 0);
    for (unsigned i = 0; i < 256; i++) { bu32(&sec, 0xABCD0000u + i); }
    bi32(&sec, ARC_SEC_VER_FULL);
    bi32(&sec, 0);
    bzeros(&sec, ARC_SEC_SECTORSCRIPT_SIZE);
    bzeros(&sec, ARC_SEC_0003_SIZE);
    bzeros(&sec, ARC_SEC_BLOCKMASK_BYTES);
    if (objs.b && objs.n) { bput(&sec, objs.b, objs.n); }
    bi32(&sec, 1);

    mem_src src = {0};
    mem_add(&src, "maps\\portal\\map.prp", make_prp(64, 64));
    mem_add(&src, "maps\\portal\\0.sec", sec);

    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL && arc_map_loader_open(m, "maps\\portal") == ARC_FMT_OK);
    if (!m) { free(objs.b); mem_free(&src); return; }

    static arc_walk_win w;
    EXPECT(arc_walk_win_init(&w, m, 32, 32) == 0);
    arc_map_scene_adapter ad;
    arc_scene_provider prov;
    EXPECT(arc_map_scene_adapter_init(&ad, m, NULL, NULL, NULL, &prov) == 0);
    ad.include_objects = 1;
    ad.walk_win = &w;

    int fx = -1, fy = -1;
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0);
    EXPECT(ad.obj_count == 1 && ad.objs[0].object_type == ARC_OBJ_TYPE_PORTAL);
    EXPECT(arc_walk_win_find_open_door_near(&w, 10, 10, 2, &fx, &fy) == 0);

    EXPECT(arc_walk_win_toggle_door(&w, 10, 10) == 1);
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0);
    EXPECT(ad.obj_count == 0);
    EXPECT(arc_walk_win_find_open_door_near(&w, 11, 10, 2, &fx, &fy) == 1 &&
           fx == 10 && fy == 10);
    EXPECT(arc_walk_win_find_open_door_near(&w, 15, 10, 2, &fx, &fy) == 0);

    EXPECT(arc_walk_win_toggle_door(&w, 10, 10) == 0);
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0);
    EXPECT(ad.obj_count == 1 && ad.objs[0].object_type == ARC_OBJ_TYPE_PORTAL);
    EXPECT(arc_walk_win_find_open_door_near(&w, 10, 10, 2, &fx, &fy) == 0);

    size_t seen = ad.total_objs_seen;
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0);
    EXPECT(ad.total_objs_seen == seen); /* unchanged views do not rebuild */

    arc_scene_obj mob = {.tx = 12, .ty = 12, .art_id = 11};
    arc_scene_obj extra = {.tx = 13, .ty = 13, .art_id = 22};
    ad.mob_objs = &mob; ad.mob_count = 1;
    ad.extra_objs = &extra; ad.extra_count = 1;
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0);
    EXPECT(ad.obj_count == 3 && ad.extra_start == 2);
    mob.tx = 14; mob.art_id = 33; mob.object_flags = ARC_SCENE_OBJ_FLAG_FLAT;
    extra.ty = 15; extra.art_id = 44; extra.offset_x = 7;
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0);
    EXPECT(ad.objs[1].tx == 14 && ad.objs[1].art_id == 33 &&
           ad.objs[1].object_flags == ARC_SCENE_OBJ_FLAG_FLAT);
    EXPECT(ad.objs[2].ty == 15 && ad.objs[2].art_id == 44 && ad.objs[2].offset_x == 7);
    ad.skip_mob_active = 1; ad.skip_mob_tx = 14; ad.skip_mob_ty = 12;
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0);
    EXPECT(ad.obj_count == 2 && ad.extra_start == 1);
    ad.ground_only = 1;
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0 && ad.obj_count == 0);
    ad.ground_only = 0;
    EXPECT(prov.view(prov.ctx, 0, 0, 64, 64) == 0 && ad.obj_count == 2);

    ad.include_objects = 0;
    ad.obj_art = count_obj_art;
    size_t parses = 0;
    ad.user = &parses;
    EXPECT(prov.view(prov.ctx, 0, 0, 32, 32) == 0);
    EXPECT(parses == 1 && ad.obj_count == 1);
    EXPECT(prov.view(prov.ctx, 1, 1, 32, 32) == 0);
    EXPECT(parses == 1); /* camera movement copies cached parsed objects */
    EXPECT(arc_map_loader_view(m, 0, 0, 0, 0) == 0);
    EXPECT(prov.view(prov.ctx, 1, 1, 32, 32) == 0);
    EXPECT(parses == 2 && ad.obj_count == 1); /* loader generation invalidates */

    arc_map_scene_adapter_destroy(&ad);
    arc_map_scene_adapter_destroy(&ad);
    arc_walk_win_free(&w);
    arc_map_loader_free(m);
    free(objs.b);
    mem_free(&src);
}

int main(void)
{
    t_hysteresis_and_stamp();
    t_small_map_guard();
    t_walk_beyond_window_deterministic();
    t_door_toggle_persists_across_migrate();
    t_open_portal_skipped_and_found_via_walkwin();
    if (fails == 0) { printf("walkwin: all tests passed\n"); }
    else { printf("walkwin: %d FAILURES\n", fails); }
    return fails == 0 ? 0 : 1;
}
