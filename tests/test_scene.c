/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-088 co-op + renderer live map scene tests (synthetic only, no game data).
 *
 * Covers:
 *   1. Visible-tile culling touches ONLY on-screen tiles (and culls off-screen
 *      objects before art resolution).
 *   2. Golden checksum of a small rendered scene.
 *   3. Camera follows the co-op shared camera and clamps to map edges.
 *   4. Leash uses the map walkable provider (blocked tile stops P2 and holds
 *      P1 at the leash boundary; LOS queries walkable()).
 *   5. Art pass pins are released per frame (pinned == 0 after every frame,
 *      resident bytes <= budget under eviction pressure).
 *   6. Determinism (same inputs -> identical pixel buffer, checksum, and
 *      co-op state hash across independent runs).
 *   7. Unresolved art (unmapped ID, missing .art, corrupt .art, out-of-range
 *      frame, NULL artres) -> defined fallback swatch, never crash.
 *   8. Thin arc_map_loader -> arc_scene_provider adapter (src/map/mapscene)
 *      over synthetic in-memory map.prp + .sec fixtures (tiles, SEC blocked
 *      bitmask feeding leash, sector light art_id).
 *   9. arc_map_demo driver (--map-demo backing module) frame stepping, replay,
 *      and cache stats. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/artres.h"
#include "art/artsynth.h"
#include "core/artcache.h"
#include "core/compositor.h"
#include "core/scene.h"
#include "fmt/sec.h"
#include "map/maploader.h"
#include "map/mapscene.h"
#include "map/mapsource.h"
#include "scene/mapdemo.h"
#include "scene/scene.h"

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

/* ---- In-memory file source for arc_artres & arc_map_loader --------------- */
typedef struct {
    const char    *path;
    const uint8_t *data;
    size_t         len;
} mem_entry;

typedef struct {
    const mem_entry *entries;
    size_t           count;
    uint64_t         reads;
} mem_source_ctx;

static int mem_source_read(void *ctx, const char *path, void **data, size_t *size)
{
    mem_source_ctx *m = (mem_source_ctx *)ctx;
    if (!m || !path || !data || !size) { return -1; }
    m->reads++;
    for (size_t i = 0; i < m->count; i++) {
        if (strcmp(path, m->entries[i].path) == 0) {
            size_t len = m->entries[i].len;
            void *p = malloc(len ? len : 1);
            if (!p) { return -1; }
            if (len) { memcpy(p, m->entries[i].data, len); }
            *data = p;
            *size = len;
            return 0;
        }
    }
    return -1;
}

/* ---- Synthetic test map provider ----------------------------------------- */
#define TMAP_W 32
#define TMAP_H 24
#define TMAP_MAX_OBJS 16

typedef struct {
    int            w, h;
    uint32_t       tiles[TMAP_H][TMAP_W];
    uint8_t        blocked[TMAP_H][TMAP_W];
    uint32_t       tile_hits[TMAP_H][TMAP_W];
    uint32_t       oob_tile_hits;
    arc_scene_obj  objs[TMAP_MAX_OBJS];
    size_t         obj_count;
    uint32_t       resolve_calls;
} test_map;

static void test_map_init(test_map *m, int w, int h)
{
    memset(m, 0, sizeof *m);
    m->w = w;
    m->h = h;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            m->tiles[y][x] = (uint32_t)((x + y * 2) & 3);
        }
    }
}

static void test_map_clear_hits(test_map *m)
{
    memset(m->tile_hits, 0, sizeof m->tile_hits);
    m->oob_tile_hits = 0;
    m->resolve_calls = 0;
}

static uint32_t test_map_tile(void *ctx, int tx, int ty)
{
    test_map *m = (test_map *)ctx;
    if (tx < 0 || ty < 0 || tx >= m->w || ty >= m->h) {
        m->oob_tile_hits++;
        return 0;
    }
    m->tile_hits[ty][tx]++;
    return m->tiles[ty][tx];
}

static int test_map_walkable(void *ctx, int tx, int ty)
{
    const test_map *m = (const test_map *)ctx;
    if (tx < 0 || ty < 0 || tx >= m->w || ty >= m->h) { return 0; }
    return m->blocked[ty][tx] == 0;
}

static size_t test_map_obj_count(void *ctx)
{
    const test_map *m = (const test_map *)ctx;
    return m->obj_count;
}

static int test_map_obj_at(void *ctx, size_t idx, arc_scene_obj *out)
{
    const test_map *m = (const test_map *)ctx;
    if (idx >= m->obj_count) { return -1; }
    *out = m->objs[idx];
    return 0;
}

static int counting_resolver(void *ctx,
                             arc_scene_art_kind kind,
                             uint32_t id,
                             char *path_out,
                             size_t path_cap,
                             uint32_t *frame_out,
                             uint32_t *rotation_out)
{
    test_map *m = (test_map *)ctx;
    if (m) { m->resolve_calls++; }
    return arc_scene_default_resolve_art(ctx, kind, id, path_out, path_cap, frame_out, rotation_out);
}

/* 1. Visible-tile culling touches ONLY on-screen tiles. */
static void test_visible_tile_culling(arc_artres *ar)
{
    test_map m;
    test_map_init(&m, TMAP_W, TMAP_H);

    /* Place one on-screen object and two off-screen objects. */
    m.objs[0] = (arc_scene_obj){ 10,  8, 0, 0, 1u, 3u, 0u, 0u, 0u }; /* on-screen */
    m.objs[1] = (arc_scene_obj){  0,  0, 0, 0, 2u, 3u, 0u, 0u, 1u }; /* off-screen top-left */
    m.objs[2] = (arc_scene_obj){ 30, 22, 0, 0, 3u, 3u, 0u, 0u, 2u }; /* off-screen bottom-right */
    m.obj_count = 3;

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx          = &m;
    cfg.prov.map_w        = TMAP_W;
    cfg.prov.map_h        = TMAP_H;
    cfg.prov.tile         = test_map_tile;
    cfg.prov.walkable     = test_map_walkable;
    cfg.prov.object_count = test_map_obj_count;
    cfg.prov.object_at    = test_map_obj_at;
    cfg.prov.resolve_art  = counting_resolver;
    cfg.artres            = ar;
    cfg.proj.tile_w_px    = 16;
    cfg.proj.tile_h_px    = 16;
    cfg.view_w            = 8;
    cfg.view_h            = 6;
    cfg.p1x               = 10;
    cfg.p1y               = 8;
    cfg.p2x               = 11;
    cfg.p2y               = 8;
    cfg.p2_active         = 1;
    cfg.draw_markers      = 0;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    arc_coop_cam cam = arc_scene_camera(&sc);
    EXPECT(cam.x == 6 && cam.y == 5 && cam.w == 8 && cam.h == 6);

    uint32_t pix[128 * 96];
    arc_surface surf;
    arc_surface_init(&surf, pix, 128, 96);

    test_map_clear_hits(&m);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(m.oob_tile_hits == 0);

    for (int y = 0; y < TMAP_H; y++) {
        for (int x = 0; x < TMAP_W; x++) {
            int in_cam = (x >= cam.x && x < cam.x + cam.w &&
                          y >= cam.y && y < cam.y + cam.h);
            if (in_cam) {
                EXPECT(m.tile_hits[y][x] == 1u);
            } else {
                EXPECT(m.tile_hits[y][x] == 0u);
            }
        }
    }

    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);
    EXPECT(st.tiles_queried == (uint64_t)(cam.w * cam.h));
    EXPECT(st.objs_considered == 3u);
    EXPECT(st.objs_culled == 2u);
    EXPECT(st.obj_sprites_drawn == 1u);
    /* Exactly 48 visible tiles + 1 visible object resolved (off-screen objects
     * were culled before resolve_art). */
    EXPECT(m.resolve_calls == (uint32_t)(cam.w * cam.h + 1));
}

/* 2. Golden checksum of a small scene. */
static void test_golden_scene_checksum(arc_artres *ar)
{
    test_map m;
    test_map_init(&m, 8, 6);
    m.objs[0] = (arc_scene_obj){ 2, 1, 0, 0, 1u, 3u, 0u, 0u, 0u };
    m.obj_count = 1;

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx          = &m;
    cfg.prov.map_w        = 8;
    cfg.prov.map_h        = 6;
    cfg.prov.tile         = test_map_tile;
    cfg.prov.walkable     = test_map_walkable;
    cfg.prov.object_count = test_map_obj_count;
    cfg.prov.object_at    = test_map_obj_at;
    cfg.prov.resolve_art  = arc_scene_default_resolve_art;
    cfg.artres            = ar;
    cfg.proj.tile_w_px    = 16;
    cfg.proj.tile_h_px    = 16;
    cfg.view_w            = 4;
    cfg.view_h            = 3;
    cfg.p1x               = 1;
    cfg.p1y               = 1;
    cfg.p2x               = 2;
    cfg.p2y               = 2;
    cfg.p2_active         = 1;
    cfg.draw_markers      = 1;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    enum { GW = 64, GH = 48 };
    uint32_t pix[GW * GH];
    memset(pix, 0, sizeof pix);
    arc_surface surf;
    arc_surface_init(&surf, pix, GW, GH);

    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    uint32_t sum = arc_scene_checksum(pix, GW, GH);
    EXPECT(sum == 0xcc7dfe71u);
    if (sum != 0xcc7dfe71u) {
        printf("  test_scene golden checksum = 0x%08xu\n", sum);
    }
}

/* 2b. Visible P2 target-cursor overlay (B-116): the B-114 aim reticle and
 * the confirmed companion target tile render as deterministic compositor
 * markers on top of the frame. An INACTIVE overlay must stay byte-identical
 * to the pre-overlay renderer (scene-hash stable); an active overlay must be
 * deterministic across two identically-driven scenes and draw its exact
 * marker colours at the projected positions. */
static void test_p2_target_overlay(arc_artres *ar)
{
    enum { OW = 64, OH = 48 };

    test_map m;
    test_map_init(&m, 8, 6);

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx          = &m;
    cfg.prov.map_w        = 8;
    cfg.prov.map_h        = 6;
    cfg.prov.tile         = test_map_tile;
    cfg.prov.walkable     = test_map_walkable;
    cfg.prov.resolve_art  = arc_scene_default_resolve_art;
    cfg.artres            = ar;
    cfg.proj.tile_w_px    = 16;
    cfg.proj.tile_h_px    = 16;
    cfg.view_w            = 4;
    cfg.view_h            = 3;
    cfg.p1x               = 1;
    cfg.p1y               = 1;
    cfg.p2x               = 2;
    cfg.p2y               = 2;
    cfg.p2_active         = 1;
    cfg.draw_markers      = 1;

    /* Baseline: overlay off. */
    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    uint32_t base[OW * OH];
    arc_surface surf;
    arc_surface_init(&surf, base, OW, OH);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    const uint32_t base_sum = arc_scene_checksum(base, OW, OH);

    /* Scene-hash stability: clearing the overlay restores the exact
     * baseline frame, and an off-camera target tile draws nothing. */
    arc_scene_set_p2_overlay(&sc, 1, 44, 8, 1, 2, 1);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(arc_scene_checksum(base, OW, OH) != base_sum);
    arc_scene_set_p2_overlay(&sc, 1, 44, 8, 1, 30, 20); /* target off-camera */
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    arc_scene_set_p2_overlay(&sc, 0, 0, 0, 0, 0, 0);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(arc_scene_checksum(base, OW, OH) == base_sum);

    /* Exact marker pixels: aim crosshair at (44, 8), target tile (2, 1). */
    arc_scene_set_p2_overlay(&sc, 1, 44, 8, 1, 2, 1);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(base[8 * OW + 44] == ARC_SCENE_P2_CURSOR_COLOR);  /* centre dot  */
    EXPECT(base[8 * OW + 37] == ARC_SCENE_P2_CURSOR_COLOR);  /* left arm    */
    EXPECT(base[8 * OW + 49] == ARC_SCENE_P2_CURSOR_COLOR);  /* right arm   */
    EXPECT(base[3 * OW + 44] == ARC_SCENE_P2_CURSOR_COLOR);  /* up arm      */
    EXPECT(base[13 * OW + 44] == ARC_SCENE_P2_CURSOR_COLOR); /* down arm    */
    EXPECT(base[8 * OW + 40] != ARC_SCENE_P2_CURSOR_COLOR);  /* arm gap     */

    arc_coop_cam cam = arc_scene_camera(&sc);
    int tsx = 0, tsy = 0;
    arc_scene_tile_to_screen(&sc.proj, cam, 2, 1, 0, 0, &tsx, &tsy);
    EXPECT(base[tsy * OW + tsx] == ARC_SCENE_P2_TARGET_COLOR);         /* TL corner */
    EXPECT(base[tsy * OW + tsx + 3] == ARC_SCENE_P2_TARGET_COLOR);     /* TL arm    */
    EXPECT(base[(tsy + 15) * OW + tsx + 15] == ARC_SCENE_P2_TARGET_COLOR); /* BR corner */

    /* Clipped positions render without error (fill_rect clips). */
    arc_scene_set_p2_overlay(&sc, 1, 0, 0, 1, 2, 1);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    arc_scene_set_p2_overlay(&sc, 1, OW - 1, OH - 1, 1, 2, 1);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    /* Determinism: a second, identically-driven scene renders the same
     * active-overlay frame byte-identically. */
    arc_scene sc2;
    EXPECT(arc_scene_init(&sc2, &cfg) == 0);
    uint32_t second[OW * OH];
    arc_surface surf2;
    arc_surface_init(&surf2, second, OW, OH);
    arc_scene_set_p2_overlay(&sc, 1, 44, 8, 1, 2, 1);
    arc_scene_set_p2_overlay(&sc2, 1, 44, 8, 1, 2, 1);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(arc_scene_render_frame(&sc2, &surf2) == 0);
    EXPECT(arc_scene_checksum(base, OW, OH) == arc_scene_checksum(second, OW, OH));
    EXPECT(memcmp(base, second, sizeof base) == 0);
}

/* 3. Camera follows the co-op shared camera and clamps at map edges. */
static void test_camera_follow_and_clamp(arc_artres *ar)
{
    test_map m;
    test_map_init(&m, TMAP_W, TMAP_H);

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx       = &m;
    cfg.prov.map_w     = TMAP_W;
    cfg.prov.map_h     = TMAP_H;
    cfg.prov.tile      = test_map_tile;
    cfg.prov.walkable  = test_map_walkable;
    cfg.artres         = ar;
    cfg.proj.tile_w_px = 16;
    cfg.proj.tile_h_px = 16;
    cfg.view_w         = 15;
    cfg.view_h         = 11;
    cfg.p1x            = 1;
    cfg.p1y            = 1;
    cfg.p2_active      = 0; /* P2 spectating so P1 can traverse entire map freely */
    cfg.draw_markers   = 1;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    /* Top-left corner: camera clamps to (0, 0). */
    arc_coop_cam c0 = arc_scene_camera(&sc);
    EXPECT(c0.x == 0 && c0.y == 0 && c0.w == 15 && c0.h == 11);

    uint32_t pix[240 * 176];
    arc_surface surf;
    arc_surface_init(&surf, pix, 240, 176);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    uint32_t sum_tl = arc_scene_checksum(pix, 240, 176);

    /* Step P1 to (15, 12) in the interior: camera centers on P1 -> (8, 7). */
    arc_coop_move idle = { 0, 0 };
    for (int i = 0; i < 14; i++) {
        arc_coop_move r = { 1, 0 };
        (void)arc_scene_step(&sc, r, idle);
    }
    for (int i = 0; i < 11; i++) {
        arc_coop_move d = { 0, 1 };
        (void)arc_scene_step(&sc, d, idle);
    }
    EXPECT(sc.coop.p1x == 15 && sc.coop.p1y == 12);
    arc_coop_cam cmid = arc_scene_camera(&sc);
    arc_coop_world w = arc_scene_coop_world(&sc);
    arc_coop_cam cexp = arc_coop_camera(&sc.coop, &w);
    EXPECT(cmid.x == cexp.x && cmid.y == cexp.y);
    EXPECT(cmid.x == 15 - 15 / 2 && cmid.y == 12 - 11 / 2);

    test_map_clear_hits(&m);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    uint32_t sum_mid = arc_scene_checksum(pix, 240, 176);
    EXPECT(sum_mid != sum_tl);
    EXPECT(m.tile_hits[cmid.y][cmid.x] == 1u);
    EXPECT(m.tile_hits[0][0] == 0u);

    /* Step P1 all the way to bottom-right corner (31, 23): camera clamps to
     * (TMAP_W - 15, TMAP_H - 11) = (17, 13). */
    for (int i = 0; i < 20; i++) {
        (void)arc_scene_step(&sc, (arc_coop_move){ 1, 0 }, idle);
        (void)arc_scene_step(&sc, (arc_coop_move){ 0, 1 }, idle);
    }
    EXPECT(sc.coop.p1x == TMAP_W - 1 && sc.coop.p1y == TMAP_H - 1);
    arc_coop_cam cbr = arc_scene_camera(&sc);
    EXPECT(cbr.x == TMAP_W - 15 && cbr.y == TMAP_H - 11);
}

/* 4. Leash uses the map walkable provider (blocked tile stops P2 and holds P1). */
static void test_leash_uses_map_walkable(arc_artres *ar)
{
    test_map m;
    test_map_init(&m, TMAP_W, TMAP_H);

    /* Surround P2 at (5, 5) on the right so P2 cannot step right into (6, 5)
     * and cannot detour around (6, 0..TMAP_H-1) when P1 pulls the leash. */
    for (int y = 0; y < TMAP_H; y++) {
        m.blocked[y][6] = 1;
    }

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx     = &m;
    cfg.prov.map_w   = TMAP_W;
    cfg.prov.map_h   = TMAP_H;
    cfg.prov.tile    = test_map_tile;
    cfg.prov.walkable = test_map_walkable;
    cfg.artres       = ar;
    cfg.view_w       = 7;
    cfg.view_h       = 7;
    cfg.leash_radius = 2;
    cfg.p1x          = 5;
    cfg.p1y          = 4;
    cfg.p2x          = 5;
    cfg.p2y          = 5;
    cfg.p2_active    = 1;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(sc.coop.p2 == ARC_COOP_CONTROLLED);

    /* P2 tries to step right into blocked tile (6, 5): stopped by walkable(). */
    arc_coop_move idle = { 0, 0 };
    arc_coop_move p2_right = { 1, 0 };
    arc_scene_step_res r1 = arc_scene_step(&sc, idle, p2_right);
    EXPECT(r1.p2_blocked == 1 && r1.p2_moved == 0);
    EXPECT(sc.coop.p2x == 5 && sc.coop.p2y == 5);

    /* Move P1 left to (3, 4) so P2 at (5, 5) is at the right boundary of
     * leash_radius = 2. Now unblock column 6, and instead block column 4 so P2
     * cannot follow P1 left across x = 4! */
    (void)arc_scene_step(&sc, (arc_coop_move){ -1, 0 }, idle);
    (void)arc_scene_step(&sc, (arc_coop_move){ -1, 0 }, idle);
    EXPECT(sc.coop.p1x == 3 && sc.coop.p1y == 4);
    for (int y = 0; y < TMAP_H; y++) {
        m.blocked[y][6] = 0;
        m.blocked[y][4] = 1;
    }
    /* Wall at x=4 blocks LOS between P1(3,4) and P2(5,5). */
    EXPECT(arc_scene_los(&sc) == 0);

    /* P1 tries to step further left to (2, 4): held because P2 is blocked by
     * column 4 and cannot stay in visibility! */
    arc_scene_step_res r2 = arc_scene_step(&sc, (arc_coop_move){ -1, 0 }, idle);
    EXPECT(r2.p1_blocked == 1 && r2.p1_moved == 0);
    EXPECT(sc.coop.p1x == 3 && sc.coop.p1y == 4);

    /* Clear the wall at x=4: now LOS is restored and P2 can step left to (4, 5). */
    for (int y = 0; y < TMAP_H; y++) {
        m.blocked[y][4] = 0;
    }
    EXPECT(arc_scene_los(&sc) == 1);
    arc_scene_step_res r3 = arc_scene_step(&sc, idle, (arc_coop_move){ -1, 0 });
    EXPECT(r3.p2_blocked == 0 && r3.p2_moved == 1);
    EXPECT(sc.coop.p2x == 4 && sc.coop.p2y == 5);
}

/* 5. Art pass pins released per frame (pinned == 0, resident <= budget). */
static void test_art_pins_released_and_budget(const mem_entry *ents, size_t nents)
{
    mem_source_ctx mctx = { ents, nents, 0 };
    arc_map_source src = { &mctx, mem_source_read, NULL, NULL, NULL };

    /* Each 16x16 frame blob is sizeof(art_blob)=8 + 256*4 = 1032 bytes.
     * A 2400-byte budget holds at most 2 frames at once, while a frame of the
     * scene touches 4 tile frames + object frames -> forces eviction across
     * frames and verifies pins are always released at the end of each frame. */
    arc_artres *tight_ar = arc_artres_new(src, 2400, 0);
    EXPECT(tight_ar != NULL);

    test_map m;
    test_map_init(&m, 16, 16);
    m.objs[0] = (arc_scene_obj){ 2, 2, 0, 0, 0u, 3u, 0u, 0u, 0u };
    m.objs[1] = (arc_scene_obj){ 3, 2, 0, 0, 1u, 3u, 0u, 0u, 1u };
    m.obj_count = 2;

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx          = &m;
    cfg.prov.map_w        = 16;
    cfg.prov.map_h        = 16;
    cfg.prov.tile         = test_map_tile;
    cfg.prov.walkable     = test_map_walkable;
    cfg.prov.object_count = test_map_obj_count;
    cfg.prov.object_at    = test_map_obj_at;
    cfg.artres            = tight_ar;
    cfg.proj.tile_w_px    = 16;
    cfg.proj.tile_h_px    = 16;
    cfg.view_w            = 4;
    cfg.view_h            = 4;
    cfg.p1x               = 2;
    cfg.p1y               = 2;
    cfg.p2x               = 3;
    cfg.p2y               = 2;
    cfg.p2_active         = 1;
    cfg.draw_markers      = 1;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    uint32_t pix[64 * 64];
    arc_surface surf;
    arc_surface_init(&surf, pix, 64, 64);

    for (int f = 0; f < 16; f++) {
        EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
        EXPECT(arc_artres_pinned(tight_ar) == 0);

        arc_cache_stats cs;
        arc_artres_cache_stats(tight_ar, &cs);
        EXPECT(cs.pinned == 0);
        EXPECT(cs.bytes <= cs.budget);
        EXPECT(cs.peak_bytes <= cs.budget);

        arc_coop_move step = { (f & 1) ? 1 : 0, (f & 1) ? 0 : 1 };
        (void)arc_scene_step(&sc, step, step);
    }

    arc_cache_stats final_cs;
    arc_artres_cache_stats(tight_ar, &final_cs);
    EXPECT(final_cs.pinned == 0);
    EXPECT(final_cs.bytes <= final_cs.budget);
    EXPECT(final_cs.peak_bytes <= final_cs.budget);
    EXPECT(final_cs.inserts > 0);

    arc_artres_free(tight_ar);
}

/* 6. Determinism: same inputs -> identical checksum, pixels, and co-op hash. */
static void test_determinism(const mem_entry *ents, size_t nents)
{
    mem_source_ctx mctx_a = { ents, nents, 0 };
    mem_source_ctx mctx_b = { ents, nents, 0 };
    arc_map_source src_a = { &mctx_a, mem_source_read, NULL, NULL, NULL };
    arc_map_source src_b = { &mctx_b, mem_source_read, NULL, NULL, NULL };

    arc_artres *ar_a = arc_artres_new(src_a, 64u * 1024u, 0);
    arc_artres *ar_b = arc_artres_new(src_b, 64u * 1024u, 0);
    EXPECT(ar_a && ar_b);

    test_map ma, mb;
    test_map_init(&ma, TMAP_W, TMAP_H);
    test_map_init(&mb, TMAP_W, TMAP_H);
    ma.blocked[6][8] = 1;
    mb.blocked[6][8] = 1;
    ma.objs[0] = (arc_scene_obj){ 5, 5, 2, -1, 1u, 3u, 0u, 0u, 0u };
    mb.objs[0] = (arc_scene_obj){ 5, 5, 2, -1, 1u, 3u, 0u, 0u, 0u };
    ma.obj_count = mb.obj_count = 1;

    arc_scene_cfg ca, cb;
    memset(&ca, 0, sizeof ca);
    ca.prov.ctx          = &ma;
    ca.prov.map_w        = TMAP_W;
    ca.prov.map_h        = TMAP_H;
    ca.prov.tile         = test_map_tile;
    ca.prov.walkable     = test_map_walkable;
    ca.prov.object_count = test_map_obj_count;
    ca.prov.object_at    = test_map_obj_at;
    ca.proj.tile_w_px    = 16;
    ca.proj.tile_h_px    = 16;
    ca.view_w            = 8;
    ca.view_h            = 6;
    ca.p1x               = 4;
    ca.p1y               = 4;
    ca.p2x               = 5;
    ca.p2y               = 4;
    ca.p2_active         = 1;
    ca.draw_markers      = 1;
    cb = ca;
    cb.prov.ctx = &mb;
    ca.artres   = ar_a;
    cb.artres   = ar_b;

    arc_scene sca, scb;
    EXPECT(arc_scene_init(&sca, &ca) == 0);
    EXPECT(arc_scene_init(&scb, &cb) == 0);

    uint32_t pix_a[128 * 96], pix_b[128 * 96];
    arc_surface sa, sb;
    arc_surface_init(&sa, pix_a, 128, 96);
    arc_surface_init(&sb, pix_b, 128, 96);

    for (int f = 0; f < 25; f++) {
        arc_coop_move p1 = { (f % 3) - 1, ((f / 3) % 3) - 1 };
        arc_coop_move p2 = { ((f + 1) % 3) - 1, (f % 2) };
        (void)arc_scene_step(&sca, p1, p2);
        (void)arc_scene_step(&scb, p1, p2);

        EXPECT(arc_scene_render_frame(&sca, &sa) == 0);
        EXPECT(arc_scene_render_frame(&scb, &sb) == 0);

        EXPECT(arc_coop_hash(&sca.coop) == arc_coop_hash(&scb.coop));
        EXPECT(arc_scene_checksum(pix_a, 128, 96) ==
               arc_scene_checksum(pix_b, 128, 96));
        EXPECT(memcmp(pix_a, pix_b, sizeof pix_a) == 0);
    }

    arc_artres_free(ar_a);
    arc_artres_free(ar_b);
}

/* Custom resolver that exercises missing, corrupt, OOR frame, and unmapped IDs. */
static int bad_art_resolver(void *ctx,
                            arc_scene_art_kind kind,
                            uint32_t id,
                            char *path_out,
                            size_t path_cap,
                            uint32_t *frame_out,
                            uint32_t *rotation_out)
{
    (void)ctx;
    (void)kind;
    if (rotation_out) { *rotation_out = 0; }
    switch (id & 3u) {
    case 0:
        return -1; /* unmapped ID */
    case 1:
        snprintf(path_out, path_cap, "%s", "art\\does_not_exist.art");
        *frame_out = 0;
        return 0;
    case 2:
        snprintf(path_out, path_cap, "%s", "art\\corrupt.art");
        *frame_out = 0;
        return 0;
    default:
        snprintf(path_out, path_cap, "%s", "art\\tile\\synth_tile.art");
        *frame_out = 999u; /* out-of-range frame */
        return 0;
    }
}

/* 7. Unresolved art -> defined fallback, not crash. */
static void test_unresolved_art_fallback(arc_artres *ar)
{
    test_map m;
    test_map_init(&m, 4, 4);
    m.tiles[0][0] = ARC_SCENE_UNMAPPED_ID;
    m.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, ARC_SCENE_UNMAPPED_ID, 3u, 0u, 0u, 0u };
    m.objs[1] = (arc_scene_obj){ 2, 1, 0, 0, 2u, 3u, 0u, 0u, 1u };
    m.obj_count = 2;

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx          = &m;
    cfg.prov.map_w        = 4;
    cfg.prov.map_h        = 4;
    cfg.prov.tile         = test_map_tile;
    cfg.prov.walkable     = test_map_walkable;
    cfg.prov.object_count = test_map_obj_count;
    cfg.prov.object_at    = test_map_obj_at;
    cfg.prov.resolve_art  = bad_art_resolver;
    cfg.artres            = ar;
    cfg.proj.tile_w_px    = 16;
    cfg.proj.tile_h_px    = 16;
    cfg.view_w            = 4;
    cfg.view_h            = 4;
    cfg.p1x               = 0;
    cfg.p1y               = 0;
    cfg.p2x               = 1;
    cfg.p2y               = 0;
    cfg.p2_active         = 1;
    cfg.draw_markers      = 1;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    uint32_t pix[64 * 64];
    memset(pix, 0, sizeof pix);
    arc_surface surf;
    arc_surface_init(&surf, pix, 64, 64);

    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(arc_artres_pinned(ar) == 0);

    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);
    /* All 16 tiles + 2 objects + 2 player sprites fell back cleanly. */
    EXPECT(st.fallback_draws == 20u);
    EXPECT(st.last_frame_fallbacks == 20u);
    /* Top-left pixel of tile (0,0) has the defined fallback tile border colour. */
    EXPECT(pix[0] == ARC_SCENE_FALLBACK_TILE_EDGE);

    /* Also test with artres == NULL (pure fallback mode). */
    cfg.artres = NULL;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    arc_scene_get_stats(&sc, &st);
    EXPECT(st.fallback_draws == 20u);
}

/* ---- 8. Thin arc_map_loader -> arc_scene_provider adapter test ----------- */
typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
} byte_buf;

static void bb_put(byte_buf *b, const void *src, size_t n)
{
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->len + n) { nc *= 2; }
        uint8_t *p = (uint8_t *)realloc(b->buf, nc);
        if (!p) { return; }
        b->buf = p;
        b->cap = nc;
    }
    memcpy(b->buf + b->len, src, n);
    b->len += n;
}

static void bb_u32(byte_buf *b, uint32_t v)
{
    uint8_t le[4] = {
        (uint8_t)(v & 0xFFu),
        (uint8_t)((v >> 8) & 0xFFu),
        (uint8_t)((v >> 16) & 0xFFu),
        (uint8_t)((v >> 24) & 0xFFu),
    };
    bb_put(b, le, 4);
}

static void bb_u64(byte_buf *b, uint64_t v)
{
    bb_u32(b, (uint32_t)(v & 0xFFFFFFFFu));
    bb_u32(b, (uint32_t)(v >> 32));
}

/* Build a minimal valid v0xAA0004 .sec with customizable light records */
static uint8_t *build_synth_sec_ex(uint32_t light_count, uint32_t light_tx, uint32_t light_ty,
                                   uint32_t art_id, size_t *len_out)
{
    byte_buf b = { NULL, 0, 0 };

    bb_u32(&b, light_count);
    for (uint32_t i = 0; i < light_count; i++) {
        bb_u64(&b, 0ull);                                             /* +0x00 obj_handle */
        bb_u64(&b, ((uint64_t)light_ty << 32) | (uint64_t)light_tx); /* +0x08 tile_loc */
        bb_u32(&b, 0u);                                               /* +0x10 offset_x */
        bb_u32(&b, 0u);                                               /* +0x14 offset_y */
        bb_u32(&b, 0u);                                               /* +0x18 flags */
        bb_u32(&b, art_id);                                           /* +0x1C art_id */
        bb_u32(&b, 0x00FF8040u);                                      /* +0x20 R,B,G,pad */
        bb_u32(&b, 0u);                                               /* +0x24 tint_color */
        bb_u32(&b, 0u);                                               /* +0x28 palette */
        bb_u32(&b, 0u);                                               /* +0x2C reserved */
    }

    /* 4096 ground tiles (64x64 u32). */
    for (unsigned ty = 0; ty < ARC_SEC_SIDE; ty++) {
        for (unsigned tx = 0; tx < ARC_SEC_SIDE; tx++) {
            bb_u32(&b, (tx + ty) & 3u);
        }
    }

    /* Roof flag != 0 -> no roofs. */
    bb_u32(&b, 1u);
    /* Version = 0xAA0004 (ARC_SEC_VER_FULL). */
    bb_u32(&b, (uint32_t)ARC_SEC_VER_FULL);
    /* tile_script_count = 0. */
    bb_u32(&b, 0u);
    /* sector script (12 bytes of 0). */
    for (int i = 0; i < 3; i++) { bb_u32(&b, 0u); }
    /* townmap/sound block 0003 (24 bytes of 0). */
    for (int i = 0; i < 6; i++) { bb_u32(&b, 0u); }

    /* 512-byte blocked bitmask: mark tile (4, 2) as blocked. */
    uint8_t mask[ARC_SEC_BLOCKMASK_BYTES];
    memset(mask, 0, sizeof mask);
    unsigned blk_idx = 2u * ARC_SEC_SIDE + 4u;
    mask[blk_idx >> 3] |= (uint8_t)(1u << (blk_idx & 7u));
    bb_put(&b, mask, sizeof mask);

    /* 0 objects at EOF-4. */
    bb_u32(&b, 0u);

    *len_out = b.len;
    return b.buf;
}

static uint8_t *build_synth_sec(size_t *len_out)
{
    return build_synth_sec_ex(1u, 3u, 2u, 2u, len_out);
}

static void test_maploader_scene_adapter(const uint8_t *tile_art, size_t tile_art_len,
                                         const uint8_t *obj_art, size_t obj_art_len,
                                         const uint8_t *plr_art, size_t plr_art_len)
{
    uint8_t prp[24];
    memset(prp, 0, sizeof prp);
    /* map.prp (24 bytes): baseTerrainType(4) + stamp(4) + limit_x(8) + limit_y(8). */
    prp[8]  = 64;
    prp[16] = 64;

    size_t sec_len = 0;
    uint8_t *sec_bytes = build_synth_sec(&sec_len);
    EXPECT(sec_bytes != NULL && sec_len > 0);

    mem_entry ents[] = {
        { "maps\\test\\map.prp",             prp,       sizeof prp   },
        { "maps\\test\\0.sec",               sec_bytes, sec_len      },
        { "art\\tile\\synth_tile.art",       tile_art,  tile_art_len },
        { "art\\scenery\\synth_obj.art",     obj_art,   obj_art_len  },
        { "art\\critter\\synth_player.art",  plr_art,   plr_art_len  },
    };
    mem_source_ctx mctx = { ents, sizeof ents / sizeof ents[0], 0 };
    arc_map_source src = { &mctx, mem_source_read, NULL, NULL, NULL };

    arc_map_loader *loader = arc_map_loader_new(src, 1024u * 1024u);
    EXPECT(loader != NULL);
    EXPECT(arc_map_loader_open(loader, "maps\\test") == 0);

    arc_artres *ar = arc_artres_new(src, 1024u * 1024u, 0);
    EXPECT(ar != NULL);

    arc_map_scene_adapter ad;
    arc_scene_provider prov;
    EXPECT(arc_map_scene_adapter_init(&ad, loader, NULL, NULL, NULL, &prov) == 0);
    EXPECT(prov.map_w == 64 && prov.map_h == 64);

    arc_scene_cfg scfg;
    memset(&scfg, 0, sizeof scfg);
    scfg.prov            = prov;
    scfg.artres          = ar;
    scfg.proj.tile_w_px  = 16;
    scfg.proj.tile_h_px  = 16;
    scfg.view_w          = 8;
    scfg.view_h          = 6;
    scfg.p1x             = 2;
    scfg.p1y             = 2;
    scfg.p2x             = 3;
    scfg.p2y             = 2;
    scfg.p2_active       = 1;
    scfg.draw_markers    = 1;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &scfg) == 0);

    uint32_t pix[128 * 96];
    arc_surface surf;
    arc_surface_init(&surf, pix, 128, 96);

    /* Render frame: adapter_view pins sector (0,0), renders 48 ground tiles +
     * the 1 sector light sprite at (3,2). */
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);
    EXPECT(st.tiles_queried == 48u);
    EXPECT(st.tile_sprites_drawn == 48u);
    EXPECT(st.obj_sprites_drawn == 1u);
    EXPECT(st.fallback_draws == 0u);

    /* P2 at (3,2) tries to step right into tile (4,2) which is marked blocked
     * in the .sec blocked bitmask -> stopped by adapter_walkable! */
    arc_coop_move idle = { 0, 0 };
    arc_coop_move right = { 1, 0 };
    arc_scene_step_res sr = arc_scene_step(&sc, idle, right);
    EXPECT(sr.p2_blocked == 1 && sr.p2_moved == 0);
    EXPECT(sc.coop.p2x == 3 && sc.coop.p2y == 2);

    arc_map_scene_adapter_destroy(&ad);
    arc_artres_free(ar);
    arc_map_loader_free(loader);
    free(sec_bytes);
}

/* ---- 9. arc_map_demo (--map-demo backing module) test -------------------- */
static void test_map_demo_driver(void)
{
    arc_map_demo *d = arc_map_demo_create(320, 200, 512u * 1024u);
    EXPECT(d != NULL);

    uint32_t pix0[320 * 200];
    uint32_t pix8[320 * 200];
    uint32_t pix0_again[320 * 200];
    arc_surface s0, s8, s0b;
    arc_surface_init(&s0, pix0, 320, 200);
    arc_surface_init(&s8, pix8, 320, 200);
    arc_surface_init(&s0b, pix0_again, 320, 200);

    arc_map_demo_compose(d, &s0, 0);
    for (uint64_t f = 1; f <= 8; f++) {
        arc_map_demo_compose(d, &s8, f);
    }
    /* Choreography stepped P1/P2 by frame 8, changing the rendered surface. */
    EXPECT(arc_scene_checksum(pix0, 320, 200) !=
           arc_scene_checksum(pix8, 320, 200));

    arc_cache_stats cs;
    EXPECT(arc_map_demo_art_stats(d, &cs) == 0);
    EXPECT(cs.pinned == 0);
    EXPECT(cs.bytes <= cs.budget);
    EXPECT(cs.hits > 0 && cs.misses > 0);

    /* Rewinding to frame 0 resets deterministically and matches initial frame 0. */
    arc_map_demo_compose(d, &s0b, 0);
    EXPECT(arc_scene_checksum(pix0, 320, 200) ==
           arc_scene_checksum(pix0_again, 320, 200));

    arc_map_demo_destroy(d);
}

/* ---- 10. Iso culling, view failure, and UBSan overflow tests ------------- */
static uint32_t culling_test_tile(void *ctx, int tx, int ty)
{
    (void)ctx; (void)tx; (void)ty;
    /* Type 11 (facade) */
    return (11u << 28) | 123u;
}

static int unmapped_resolver(void *ctx, arc_scene_art_kind kind, uint32_t id,
                             char *path_out, size_t path_cap, uint32_t *frame_out,
                             uint32_t *rotation_out)
{
    (void)ctx; (void)kind; (void)id; (void)path_out; (void)path_cap; (void)frame_out; (void)rotation_out;
    return -1; /* unmapped */
}

static int failing_view_cb(void *ctx, int tx, int ty, int tw, int th)
{
    (void)ctx; (void)tx; (void)ty; (void)tw; (void)th;
    return -4; /* ARC_FMT_ERANGE */
}

static void test_iso_culling_and_overflow(void)
{
    uint32_t pix[100 * 100];
    arc_surface surf;
    arc_surface_init(&surf, pix, 100, 100);

    /* 1. Off-screen unmapped facade near the edge is culled, not counted as fallback.
     * In iso mode, dx = sx - 39.
     * With origin_x_px = -46, rx = 0, ry = 0: sx = -46.
     * dx = -46 - 39 = -85.
     * With fallback tw_px = 80, x1 = -85 + 80 = -5 <= 0.
     * Under the old 256 bound, dx + 256 = 171 > 0 (not culled, falsely counted fallback).
     * With the fix, fallback rect 80x40 is used for culling, so it is culled and NOT counted as fallback! */
    arc_scene sc;
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.map_w = 4;
    cfg.prov.map_h = 4;
    cfg.prov.tile  = culling_test_tile;
    cfg.prov.resolve_art = unmapped_resolver;
    cfg.proj.iso_mode = 1;
    cfg.proj.tile_w_px = 80;
    cfg.proj.tile_h_px = 40;
    cfg.proj.origin_x_px = -46;
    cfg.proj.origin_y_px = 20;
    cfg.view_w = 1;
    cfg.view_h = 1;
    cfg.p1x = 0;
    cfg.p1y = 0;

    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);
    EXPECT(st.tiles_culled == 1);
    EXPECT(st.fallback_draws == 0);

    /* 2. Provider view failure propagation */
    cfg.prov.view = failing_view_cb;
    EXPECT(arc_scene_init(&sc, &cfg) != 0 || arc_scene_render_frame(&sc, &surf) != 0);

    /* 3. Huge frame dims / coordinates must not trip UBSan signed overflow */
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.map_w = 4;
    cfg.prov.map_h = 4;
    cfg.prov.tile  = culling_test_tile;
    cfg.prov.resolve_art = unmapped_resolver;
    cfg.proj.iso_mode = 1;
    cfg.proj.tile_w_px = 80;
    cfg.proj.tile_h_px = 40;
    cfg.proj.origin_x_px = 2000000000;
    cfg.proj.origin_y_px = 2000000000;
    cfg.view_w = 2;
    cfg.view_h = 1;
    cfg.p1x = 0;
    cfg.p1y = 0;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    /* 4. Distinct arts recording and overflow beyond ARC_SCENE_DISTINCT_CAP (512) */
    {
        arc_scene_distinct_arts dt;
        memset(&dt, 0, sizeof dt);
        char path_buf[64];
        for (int i = 0; i < 520; i++) {
            snprintf(path_buf, sizeof path_buf, "art\\distinct_%d.art", i);
            arc_scene_distinct_record(&dt, path_buf);
        }
        EXPECT(dt.count == ARC_SCENE_DISTINCT_CAP);
        EXPECT(dt.overflow == 8);

        /* Duplicate of an already recorded path must not increase count or overflow */
        arc_scene_distinct_record(&dt, "art\\distinct_10.art");
        arc_scene_distinct_record(&dt, "ART/DISTINCT_10.ART");
        EXPECT(dt.count == ARC_SCENE_DISTINCT_CAP);
        EXPECT(dt.overflow == 8);

        /* Another distinct path must bump overflow */
        arc_scene_distinct_record(&dt, "art\\distinct_9999.art");
        EXPECT(dt.count == ARC_SCENE_DISTINCT_CAP);
        EXPECT(dt.overflow == 9);
    }
}

/* ---- 11. Draw-order sort triple and flat object order (B-100 fix2, Item 1) - */
typedef struct {
    uint32_t drawn[16];
    size_t   count;
} order_trace_ctx;

typedef struct {
    order_trace_ctx trace;
    arc_scene_obj   objs[8];
    size_t          obj_count;
} order_test_prov_ctx;

static int order_trace_resolve_art(void *ctx, arc_scene_art_kind kind, uint32_t id,
                                   char *path_out, size_t cap, uint32_t *frame_out,
                                   uint32_t *rotation_out)
{
    (void)rotation_out;
    order_test_prov_ctx *pctx = (order_test_prov_ctx *)ctx;
    if (kind == ARC_SCENE_ART_OBJECT && pctx && pctx->trace.count < 16) {
        pctx->trace.drawn[pctx->trace.count++] = id;
    }
    if (frame_out) { *frame_out = 0; }
    if (path_out && cap > 0) { path_out[0] = '\0'; }
    return 1; /* unresolved -> triggers fallback swatch; resolver is invoked in draw order */
}

static size_t order_test_obj_count_cb(void *ctx) {
    return ((order_test_prov_ctx *)ctx)->obj_count;
}
static int order_test_obj_at_cb(void *ctx, size_t i, arc_scene_obj *out) {
    *out = ((order_test_prov_ctx *)ctx)->objs[i];
    return 0;
}
static uint32_t order_test_tile_cb(void *ctx, int tx, int ty) {
    (void)ctx; (void)tx; (void)ty;
    return 0;
}

static void test_draw_order_wps_and_flat(void)
{
    /* W/P/S triple on one tile per ArcNET EditorMapFloorRenderBuilder.cs:2562-2610:
     * Wall (0): rot in 2..5 (rot=2) -> primary=-2, secondary=38
     * Portal (1): rot in 0,1,6,7 (rot=0) -> primary=-40, secondary=0
     * Scenery (3): non-flat -> primary=-20, secondary=20
     */
    const uint32_t W_AID = 0x00000001u | (2u << 11);
    const uint32_t P_AID = 0x10000002u | (0u << 11);
    const uint32_t S_AID = 0x30000003u;

    const arc_scene_obj W = { 2, 2, 0, 0, W_AID, 0u /* Wall */, 0u, 0u, 0u };
    const arc_scene_obj P = { 2, 2, 0, 0, P_AID, 1u /* Portal */, 0u, 0u, 0u };
    const arc_scene_obj S = { 2, 2, 0, 0, S_AID, 3u /* Scenery */, 0u, 0u, 0u };

    /* All 6 permutations of arrival order */
    const arc_scene_obj perms[6][3] = {
        { W, P, S }, /* 0: [W, P, S] -> [S, W, P] */
        { W, S, P }, /* 1: [W, S, P] -> [P, S, W] */
        { P, W, S }, /* 2: [P, W, S] -> [S, W, P] */
        { P, S, W }, /* 3: [P, S, W] -> [W, P, S] */
        { S, W, P }, /* 4: [S, W, P] -> [P, S, W] */
        { S, P, W }, /* 5: [S, P, W] -> [W, P, S] */
    };

    const uint32_t expected[6][3] = {
        { S_AID, W_AID, P_AID },
        { P_AID, S_AID, W_AID },
        { S_AID, W_AID, P_AID },
        { W_AID, P_AID, S_AID },
        { P_AID, S_AID, W_AID },
        { W_AID, P_AID, S_AID },
    };

    uint32_t px[128 * 128];
    arc_surface surf;
    arc_surface_init(&surf, px, 128, 128);

    for (int p = 0; p < 6; p++) {
        order_test_prov_ctx ctx;
        memset(&ctx, 0, sizeof ctx);
        for (int i = 0; i < 3; i++) {
            ctx.objs[i] = perms[p][i];
            ctx.objs[i].arrival_order = (uint32_t)i;
        }
        ctx.obj_count = 3;

        arc_scene_cfg cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.prov.ctx = &ctx;
        cfg.prov.map_w = 16;
        cfg.prov.map_h = 16;
        cfg.prov.tile = order_test_tile_cb;
        cfg.prov.object_count = order_test_obj_count_cb;
        cfg.prov.object_at = order_test_obj_at_cb;
        cfg.prov.resolve_art = order_trace_resolve_art;
        cfg.proj.iso_mode = 1;
        cfg.proj.tile_w_px = 80;
        cfg.proj.tile_h_px = 40;
        cfg.proj.origin_x_px = 64;
        cfg.proj.origin_y_px = 30;
        cfg.view_w = 8;
        cfg.view_h = 8;

        arc_scene sc;
        EXPECT(arc_scene_init(&sc, &cfg) == 0);
        EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
        EXPECT(ctx.trace.count == 3);
        EXPECT(ctx.trace.drawn[0] == expected[p][0]);
        EXPECT(ctx.trace.drawn[1] == expected[p][1]);
        EXPECT(ctx.trace.drawn[2] == expected[p][2]);
    }

    /* Flat objects on two tiles draw in base_draw_order:
     * Tile 1 at (2, 3): base_draw_order = ((3 + 2) * 10_000_000) + 3 = 50_000_003
     * Tile 2 at (1, 2): base_draw_order = ((2 + 1) * 10_000_000) + 2 = 30_000_002
     * F1 arrives first (arrival_order=0) on Tile 1.
     * F2 arrives second (arrival_order=1) on Tile 2.
     * In sorted draw order, F2 must draw before F1 because F2 has smaller base_draw_order.
     */
    {
        order_test_prov_ctx ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.objs[0] = (arc_scene_obj){ 2, 3, 0, 0, 0x40000001u, 3u, ARC_SCENE_OBJ_FLAG_FLAT, 0u, 0u };
        ctx.objs[1] = (arc_scene_obj){ 1, 2, 0, 0, 0x40000002u, 3u, ARC_SCENE_OBJ_FLAG_FLAT, 0u, 1u };
        ctx.obj_count = 2;

        arc_scene_cfg cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.prov.ctx = &ctx;
        cfg.prov.map_w = 16;
        cfg.prov.map_h = 16;
        cfg.prov.tile = order_test_tile_cb;
        cfg.prov.object_count = order_test_obj_count_cb;
        cfg.prov.object_at = order_test_obj_at_cb;
        cfg.prov.resolve_art = order_trace_resolve_art;
        cfg.proj.iso_mode = 1;
        cfg.proj.tile_w_px = 80;
        cfg.proj.tile_h_px = 40;
        cfg.proj.origin_x_px = 64;
        cfg.proj.origin_y_px = 30;
        cfg.view_w = 8;
        cfg.view_h = 8;

        arc_scene sc;
        EXPECT(arc_scene_init(&sc, &cfg) == 0);
        EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
        EXPECT(ctx.trace.count == 2);
        EXPECT(ctx.trace.drawn[0] == 0x40000002u); /* Tile 2 draws first */
        EXPECT(ctx.trace.drawn[1] == 0x40000001u); /* Tile 1 draws second */
    }
}

/* ---- 12. Embedded critter rotation selects blob (B-100 fix2, Item 2) ------- */
static int critter_test_resolver(void *ctx, arc_scene_art_kind kind, uint32_t id,
                                 char *path_out, size_t path_cap, uint32_t *frame_out,
                                 uint32_t *rotation_out)
{
    (void)ctx;
    if (frame_out) { *frame_out = 0; }
    if (rotation_out) { *rotation_out = (id >> 11) & 7u; }
    if (kind == ARC_SCENE_ART_OBJECT) {
        snprintf(path_out, path_cap, "art\\critter\\test_crit.art");
        return 0;
    }
    snprintf(path_out, path_cap, "art\\tile\\synth_tile.art");
    return 0;
}

static void test_critter_rotation_blob_selection(const uint8_t *tile_art, size_t tile_art_len)
{
    /* Build an 8-direction synthetic art (8 frames, 8x8 pixels) */
    size_t art_len = 0;
    uint8_t *art_bytes = arc_art_synth(8, 8, 8, &art_len);
    EXPECT(art_bytes != NULL);

    /* Clear ART_FLAG_STATIC so rotations=8 is derived for critter art */
    art_bytes[0] = 0; art_bytes[1] = 0; art_bytes[2] = 0; art_bytes[3] = 0;
    /* Set frame_count = 1 on disk (8 * 1 = 8 frames) */
    art_bytes[0x20] = 1; art_bytes[0x21] = 0; art_bytes[0x22] = 0; art_bytes[0x23] = 0;

    mem_entry ents[] = {
        { "art\\tile\\synth_tile.art",   tile_art,  tile_art_len },
        { "art\\critter\\test_crit.art", art_bytes, art_len      },
    };
    mem_source_ctx mctx = { ents, 2, 0 };
    arc_map_source src = { &mctx, mem_source_read, NULL, NULL, NULL };
    arc_artres *ar = arc_artres_new(src, 1024 * 1024, 0);
    EXPECT(ar != NULL);

    /* Critter AID with rotation 5 (type 2, rotation 5): (2u << 28) | (5u << 11) | 1u */
    const uint32_t crit_aid = (2u << 28) | (5u << 11) | 1u;

    test_map m;
    test_map_init(&m, 8, 8);
    m.objs[0] = (arc_scene_obj){ 2, 2, 0, 0, crit_aid, 2u /* Critter */, 0u, 0u, 0u };
    m.obj_count = 1;

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx = &m;
    cfg.prov.map_w = 8;
    cfg.prov.map_h = 8;
    cfg.prov.tile = test_map_tile;
    cfg.prov.object_count = test_map_obj_count;
    cfg.prov.object_at = test_map_obj_at;
    cfg.prov.resolve_art = critter_test_resolver;
    cfg.artres = ar;
    cfg.proj.tile_w_px = 16;
    cfg.proj.tile_h_px = 16;
    cfg.view_w = 8;
    cfg.view_h = 8;
    cfg.p1x = 2;
    cfg.p1y = 2;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    uint32_t px[128 * 128];
    memset(px, 0, sizeof px);
    arc_surface surf;
    arc_surface_init(&surf, px, 128, 128);

    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    /* Blob 5 pixel (0, 0) has palette index 5 -> ARGB 0xFF0F0A05 */
    int found_blob5 = 0;
    for (size_t i = 0; i < 128 * 128; i++) {
        if (px[i] == 0xFF0F0A05u) {
            found_blob5 = 1;
            break;
        }
    }
    EXPECT(found_blob5 == 1);

    arc_artres_free(ar);
    free(art_bytes);
}

/* ---- 13. Sprite fallback and pin-overflow stats (B-100 fix2, Item 3) ------- */
static int pin_test_resolver(void *ctx, arc_scene_art_kind kind, uint32_t id,
                             char *path_out, size_t path_cap, uint32_t *frame_out,
                             uint32_t *rotation_out)
{
    (void)ctx;
    if (rotation_out) { *rotation_out = 0; }
    if (kind == ARC_SCENE_ART_TILE) {
        snprintf(path_out, path_cap, "art\\tile\\big.art");
        if (frame_out) { *frame_out = id & 0x1FFu; } /* tiles map to frames 0..511 */
        return 0;
    }
    /* Object */
    snprintf(path_out, path_cap, "art\\tile\\big.art");
    if (frame_out) { *frame_out = 515u; } /* frame 515 exceeds 512 pin limit */
    return 0;
}

static uint32_t pin_test_tile_cb(void *ctx, int tx, int ty)
{
    (void)ctx;
    /* Map 24x24 tiles to unique indices 0..575 */
    return (uint32_t)(ty * 24 + tx);
}

static void test_sprite_fallback_and_pin_overflow(void)
{
    size_t big_art_len = 0;
    uint8_t *big_art = arc_art_synth(520, 4, 4, &big_art_len);
    EXPECT(big_art != NULL);

    mem_entry ents[] = {
        { "art\\tile\\big.art", big_art, big_art_len },
    };
    mem_source_ctx mctx = { ents, 1, 0 };
    arc_map_source src = { &mctx, mem_source_read, NULL, NULL, NULL };
    arc_artres *ar = arc_artres_new(src, 10 * 1024 * 1024, 0);
    EXPECT(ar != NULL);

    test_map m;
    test_map_init(&m, 24, 24);
    /* 1 object at (2, 2) */
    m.objs[0] = (arc_scene_obj){ 2, 2, 0, 0, 1u, 3u, 0u, 0u, 0u };
    m.obj_count = 1;

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx = &m;
    cfg.prov.map_w = 24;
    cfg.prov.map_h = 24;
    cfg.prov.tile = pin_test_tile_cb;
    cfg.prov.object_count = test_map_obj_count;
    cfg.prov.object_at = test_map_obj_at;
    cfg.prov.resolve_art = pin_test_resolver;
    cfg.artres = ar;
    cfg.proj.tile_w_px = 8;
    cfg.proj.tile_h_px = 8;
    cfg.view_w = 24;
    cfg.view_h = 24;
    cfg.p1x = 12;
    cfg.p1y = 12;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    uint32_t px[192 * 192];
    arc_surface surf;
    arc_surface_init(&surf, px, 192, 192);

    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);
    EXPECT(st.pin_overflow >= 1u);
    EXPECT(st.object_fallbacks >= 1u);
    EXPECT(st.object_fallbacks_parse == 0u);
    EXPECT(st.object_fallbacks >= st.object_fallbacks_parse);

    arc_artres_free(ar);
    free(big_art);
}

/* ---- 14. Mapscene view filtering and cumulative stats (B-100 fix2, Item 6) - */
static void test_mapscene_view_filtering_and_accumulation(const uint8_t *tile_art, size_t tile_art_len,
                                                          const uint8_t *obj_art, size_t obj_art_len)
{
    uint8_t prp[24];
    memset(prp, 0, sizeof prp);
    prp[8]  = 128; /* limit_x = 128 tiles (2 sectors wide) */
    prp[16] = 64;  /* limit_y = 64 tiles */

    size_t sec0_len = 0;
    uint8_t *sec0_bytes = build_synth_sec_ex(1u, 3u, 2u, 2u, &sec0_len);
    EXPECT(sec0_bytes != NULL && sec0_len > 0);

    /* Sector 1 (sx=1, sy=0): 5000 lights at tile (60, 60) -> global tile (124, 60) */
    size_t sec1_len = 0;
    uint8_t *sec1_bytes = build_synth_sec_ex(5000u, 60u, 60u, 2u, &sec1_len);
    EXPECT(sec1_bytes != NULL && sec1_len > 0);

    mem_entry ents[] = {
        { "maps\\filter\\map.prp",         prp,        sizeof prp   },
        { "maps\\filter\\0.sec",           sec0_bytes, sec0_len     },
        { "maps\\filter\\1.sec",           sec1_bytes, sec1_len     },
        { "art\\tile\\synth_tile.art",     tile_art,   tile_art_len },
        { "art\\scenery\\synth_obj.art",   obj_art,    obj_art_len  },
    };
    mem_source_ctx mctx = { ents, sizeof ents / sizeof ents[0], 0 };
    arc_map_source src = { &mctx, mem_source_read, NULL, NULL, NULL };

    arc_map_loader *loader = arc_map_loader_new(src, 10 * 1024u * 1024u);
    EXPECT(loader != NULL);
    EXPECT(arc_map_loader_open(loader, "maps\\filter") == 0);

    arc_artres *ar = arc_artres_new(src, 1024u * 1024u, 0);
    EXPECT(ar != NULL);

    arc_map_scene_adapter ad;
    arc_scene_provider prov;
    EXPECT(arc_map_scene_adapter_init(&ad, loader, NULL, NULL, NULL, &prov) == 0);

    arc_scene_cfg scfg;
    memset(&scfg, 0, sizeof scfg);
    scfg.prov            = prov;
    scfg.artres          = ar;
    scfg.proj.tile_w_px  = 16;
    scfg.proj.tile_h_px  = 16;
    /* Camera view touching both sector 0 and sector 1: tx=0, ty=0, view_w=65, view_h=10 */
    scfg.view_w          = 65;
    scfg.view_h          = 10;
    scfg.p1x             = 2;
    scfg.p1y             = 2;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &scfg) == 0);

    uint32_t pix[128 * 64];
    arc_surface surf;
    arc_surface_init(&surf, pix, 128, 64);

    /* Frame 1: off-window sector with 5000 lights is filtered out; does not overflow ad->objs
     * and visible light in sector 0 is collected and drawn. */
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    arc_scene_stats st1;
    arc_scene_get_stats(&sc, &st1);
    EXPECT(st1.obj_sprites_drawn == 1u);
    EXPECT(ad.objects_overflow == 0u);

    /* Frame 2: verify cumulative stats across 2 frames */
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    arc_scene_stats st2;
    arc_scene_get_stats(&sc, &st2);
    EXPECT(st2.obj_sprites_drawn == 2u);
    EXPECT(ad.objects_overflow == 0u);

    /* Test objects_overflow when in-window objects exceed ARC_MAP_SCENE_MAX_OBJS (4096):
     * View at tile (120, 55, 10, 10) in sector 1 (where 5000 lights are inside the window) */
    ad.obj_count = 0;
    int v_rc = prov.view(prov.ctx, 120, 55, 10, 10);
    EXPECT(v_rc == 0);
    EXPECT(ad.obj_count == ARC_MAP_SCENE_MAX_OBJS);
    EXPECT(ad.objects_overflow == (5000u - ARC_MAP_SCENE_MAX_OBJS));

    arc_map_scene_adapter_destroy(&ad);
    arc_artres_free(ar);
    arc_map_loader_free(loader);
    free(sec0_bytes);
    free(sec1_bytes);
}

typedef struct {
    test_map        base;
    arc_scene_light light;
} roof_light_ctx;

static uint32_t test_rl_roof(void *ctx, int tx, int ty)
{
    (void)ctx;
    int cx = tx & ~3;
    int cy = ty & ~3;
    if ((cx == 4 && cy == 4) || (cx == 8 && cy == 4) || (cx == 12 && cy == 12)) {
        return 0xA0100001u;
    }
    return 0xFFFFFFFFu;
}

static size_t test_rl_light_count(void *ctx)
{
    (void)ctx;
    return 1u;
}

static int test_rl_light_at(void *ctx, size_t idx, arc_scene_light *out)
{
    const roof_light_ctx *rl = (const roof_light_ctx *)ctx;
    if (!rl || !out || idx != 0u) { return -1; }
    *out = rl->light;
    return 0;
}

static void test_roof_cutaway_and_lighting(arc_artres *ar)
{
    roof_light_ctx ctx;
    test_map_init(&ctx.base, TMAP_W, TMAP_H);
    ctx.base.tiles[2][2]   = 0u;
    ctx.base.tiles[18][22] = 0u;
    ctx.light = (arc_scene_light){ 2, 2, 0, 0, 0u, 255u, 200u, 120u };

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx         = &ctx.base;
    cfg.prov.map_w       = TMAP_W;
    cfg.prov.map_h       = TMAP_H;
    cfg.prov.tile        = test_map_tile;
    cfg.prov.walkable    = test_map_walkable;
    cfg.prov.roof        = test_rl_roof;
    cfg.prov.light_count = test_rl_light_count;
    cfg.prov.light_at    = test_rl_light_at;
    cfg.artres           = ar;
    cfg.proj.tile_w_px   = 16;
    cfg.proj.tile_h_px   = 16;
    cfg.view_w           = 24;
    cfg.view_h           = 20;
    cfg.p1x              = 4;
    cfg.p1y              = 4;

    arc_scene sc;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(sc.enable_roofs == 0 && sc.enable_lighting == 0);

    size_t npx = 384u * 320u;
    uint32_t *pix0 = (uint32_t *)malloc(npx * sizeof(uint32_t));
    uint32_t *pix1 = (uint32_t *)malloc(npx * sizeof(uint32_t));
    EXPECT(pix0 && pix1);
    arc_surface s0, s1;
    arc_surface_init(&s0, pix0, 384, 320);
    arc_surface_init(&s1, pix1, 384, 320);

    /* Default opt-out: neither roofs nor lighting runs. */
    EXPECT(arc_scene_render_frame(&sc, &s0) == 0);
    arc_scene_stats st0;
    arc_scene_get_stats(&sc, &st0);
    EXPECT(st0.objects_drawn == 0u);

    /* Enable roofs with P1 at (4, 4): connected cells (4,4)+(8,4) cut away,
     * disconnected cell (12,12) drawn. */
    arc_scene_set_roofs(&sc, 1);
    EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
    EXPECT(sc.roof_cache_valid == 1);
    arc_scene_stats st1;
    arc_scene_get_stats(&sc, &st1);
    EXPECT(st1.objects_drawn == 1u);

    /* Stay in cell (4,4): the connected pair stays hidden and (12,12) draws. */
    sc.coop.p1x = 5;
    sc.coop.p1y = 5;
    EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
    EXPECT(sc.roof_cache_valid == 1);
    EXPECT(sc.stats.objects_drawn == st1.objects_drawn + 1u);

    /* Move P1 to (12, 12): cell (12,12) cut away, connected pair (4,4)+(8,4) drawn. */
    sc.coop.p1x = 12;
    sc.coop.p1y = 12;
    EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
    arc_scene_stats st2;
    arc_scene_get_stats(&sc, &st2);
    EXPECT(st2.objects_drawn == 4u);

    /* Move P1 outside all roofs (0, 0) with focus at (12, 12): only (12,12) cut away;
     * (4,4)+(8,4) remain drawn (no sidewalk roof stripping, focus fades target building). */
    sc.coop.p1x = 0;
    sc.coop.p1y = 0;
    arc_scene_set_roof_focus(&sc, 1, 12, 12);
    EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
    arc_scene_stats st3;
    arc_scene_get_stats(&sc, &st3);
    EXPECT(st3.objects_drawn == 6u);
    arc_scene_set_roof_focus(&sc, 0, 0, 0);

    sc.coop.p1x = 4;
    sc.coop.p1y = 4;
    arc_scene_set_roofs(&sc, 0);
    arc_scene_light_grid lg;
    arc_scene_set_lighting(&sc, 0, 60u, 60u, 80u);
    EXPECT(arc_scene_compute_light_grid(&sc, 384, 320, arc_scene_camera(&sc), &lg) == 0);

    sc.prov.light_count = NULL;
    arc_scene_set_lighting(&sc, 1, 255u, 255u, 255u);
    EXPECT(arc_scene_compute_light_grid(&sc, 384, 320, arc_scene_camera(&sc), &lg) == 0);

    /* Dim ambient and a point light at (2,2) require modulation. */
    sc.prov.light_count = cfg.prov.light_count;
    arc_scene_set_lighting(&sc, 1, 60u, 60u, 80u);
    EXPECT(arc_scene_compute_light_grid(&sc, 384, 320, arc_scene_camera(&sc), &lg) == 1);
    EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
    uint32_t near_lit = pix1[(2 * 16 + 8) * 384 + (2 * 16 + 8)];
    uint32_t far_lit  = pix1[(18 * 16 + 8) * 384 + (22 * 16 + 8)];
    uint32_t unlit    = pix0[(2 * 16 + 8) * 384 + (2 * 16 + 8)];
    uint32_t nr = (near_lit >> 16) & 0xFFu;
    uint32_t fr = (far_lit >> 16) & 0xFFu;
    uint32_t ur = (unlit >> 16) & 0xFFu;
    EXPECT(nr > fr);
    EXPECT(fr <= ur);
    EXPECT(memcmp(pix0, pix1, npx * sizeof(uint32_t)) != 0);

    free(pix0);
    free(pix1);
}

static const arc_scene_light bit_exact_lights[] = {
    { 1, 1, 8, 0, 0u, 205u, 65u, 10u },
    { 6, 0, 8, 5, 0u, 15u, 180u, 90u },
    { 4, 3, 0, 0, 0u, 10u, 30u, 85u },
};

static size_t test_bit_exact_light_count(void *ctx)
{
    (void)ctx;
    return sizeof bit_exact_lights / sizeof bit_exact_lights[0];
}

static int test_bit_exact_light_at(void *ctx, size_t idx, arc_scene_light *out)
{
    if (idx >= test_bit_exact_light_count(ctx)) { return -1; }
    *out = bit_exact_lights[idx];
    return 0;
}

static void test_lighting_bit_exact(arc_artres *ar)
{
    static const int sizes[][2] = { {133, 67}, {131, 3}, {5, 17}, {1, 1} };
    test_map ctx;
    test_map_init(&ctx, TMAP_W, TMAP_H);

    arc_scene_cfg cfg = {0};
    cfg.prov.ctx = &ctx;
    cfg.prov.map_w = TMAP_W;
    cfg.prov.map_h = TMAP_H;
    cfg.prov.tile = test_map_tile;
    cfg.prov.light_count = test_bit_exact_light_count;
    cfg.prov.light_at = test_bit_exact_light_at;
    cfg.artres = ar;
    cfg.proj.tile_w_px = 16;
    cfg.proj.tile_h_px = 16;

    arc_scene sc;
    int rc = arc_scene_init(&sc, &cfg);
    EXPECT(rc == 0);
    if (rc != 0) { return; }

    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        int w = sizes[s][0], h = sizes[s][1];
        size_t npx = (size_t)w * (size_t)h;
        size_t bytes = npx * sizeof(uint32_t);
        uint32_t *pix_ref = malloc(3u * bytes);
        EXPECT(pix_ref != NULL);
        if (!pix_ref) { return; }
        uint32_t *pix_unlit = pix_ref + npx;
        uint32_t *pix_lit = pix_unlit + npx;
        arc_surface ref, lit;
        arc_surface_init(&ref, pix_ref, w, h);
        arc_surface_init(&lit, pix_lit, w, h);

        arc_scene_set_lighting(&sc, 0, 60u, 110u, 180u);
        rc = arc_scene_render_frame(&sc, &ref);
        EXPECT(rc == 0);
        if (rc != 0) { free(pix_ref); return; }
        memcpy(pix_unlit, pix_ref, bytes);

        arc_scene_light_grid grid;
        arc_scene_set_lighting(&sc, 1, 60u, 110u, 180u);
        rc = arc_scene_compute_light_grid(&sc, w, h, arc_scene_camera(&sc), &grid);
        EXPECT(rc == 1);
        if (rc != 1) { free(pix_ref); return; }

        const uint8_t *channels[] = { grid.vr, grid.vg, grid.vb };
        for (int y = 0; y < h; y++) {
            uint32_t fy = (uint32_t)(y % grid.bsize);
            uint32_t iy = (uint32_t)grid.bsize - fy;
            size_t top = (size_t)(y / grid.bsize) * (size_t)grid.vw;
            size_t bottom = top + (size_t)grid.vw;
            for (int x = 0; x < w; x++) {
                uint32_t fx = (uint32_t)(x % grid.bsize);
                uint32_t ix = (uint32_t)grid.bsize - fx;
                size_t gx = (size_t)(x / grid.bsize);
                size_t i = (size_t)y * (size_t)w + (size_t)x;
                uint32_t pixel = pix_ref[i];
                uint32_t result = pixel & 0xFF000000u;

                /* Round vertically first and keep the full cell size at clipped edges. */
                for (unsigned c = 0; c < 3u; c++) {
                    const uint8_t *v = channels[c];
                    uint32_t left = (v[top + gx] * iy + v[bottom + gx] * fy) >> grid.bshift;
                    uint32_t right = (v[top + gx + 1u] * iy + v[bottom + gx + 1u] * fy) >> grid.bshift;
                    uint32_t m = (left * ix + right * fx) >> grid.bshift;
                    unsigned shift = 16u - 8u * c;
                    uint32_t value = (pixel >> shift) & 0xFFu;
                    result |= ((value * (m + (m >> 7))) >> 8) << shift;
                }
                pix_ref[i] = result;
            }
        }

        rc = arc_scene_render_frame(&sc, &lit);
        EXPECT(rc == 0);
        if (rc != 0) { free(pix_ref); return; }
        EXPECT(memcmp(pix_ref, pix_lit, bytes) == 0);
        EXPECT(memcmp(pix_unlit, pix_lit, bytes) != 0);
        for (size_t i = 0; i < npx; i++) {
            EXPECT((pix_unlit[i] >> 24) == (pix_lit[i] >> 24));
        }
        free(pix_ref);
    }
}

static void test_light_grid_opts(void)
{
    test_map ctx;
    test_map_init(&ctx, TMAP_W, TMAP_H);
    arc_scene_cfg cfg = {0};
    cfg.prov.ctx = &ctx;
    cfg.prov.map_w = TMAP_W;
    cfg.prov.map_h = TMAP_H;
    cfg.prov.tile = test_map_tile;
    cfg.prov.light_count = test_bit_exact_light_count;
    cfg.prov.light_at = test_bit_exact_light_at;
    cfg.proj.tile_w_px = 16;
    cfg.proj.tile_h_px = 16;

    arc_scene sc;
    int rc = arc_scene_init(&sc, &cfg);
    EXPECT(rc == 0);
    if (rc != 0) { return; }
    arc_coop_cam cam = { 0, 0, TMAP_W, TMAP_H };
    arc_scene_light_grid g1, g2;
    /* Both grids leave unused vertex storage untouched. */
    memset(&g1, 0, sizeof g1);
    memset(&g2, 0, sizeof g2);
    arc_scene_set_lighting(&sc, 1, 16u, 24u, 32u);
    EXPECT(arc_scene_compute_light_grid_ex(&sc, 960, 600, cam, NULL, &g1) == 1);
    EXPECT(arc_scene_compute_light_grid(&sc, 960, 600, cam, &g2) == 1);
    EXPECT(memcmp(&g1, &g2, sizeof g1) == 0);

    arc_scene_light_opts opts = { .min_bshift = 3 };
    EXPECT(arc_scene_compute_light_grid_ex(&sc, 960, 600, cam, &opts, &g1) == 1);
    EXPECT(g1.bsize == 8 && g1.vw == 121 && g1.vh == 76);

    sc.prov.light_count = NULL;
    sc.prov.light_at = NULL;
    const arc_scene_light light = { .tx = 2, .ty = 2, .r = 160u, .g = 96u, .b = 48u };
    opts = (arc_scene_light_opts){ .extra_lights = &light, .extra_light_count = 1u };
    EXPECT(arc_scene_compute_light_grid(&sc, 64, 64, cam, &g1) == 1);
    EXPECT(arc_scene_compute_light_grid_ex(&sc, 64, 64, cam, &opts, &g2) == 1);
    /* The 16-pixel grid has five vertices per row. The light is at (2,2). */
    size_t lit = 2u * 5u + 2u;
    EXPECT(g1.vr[lit] == 16u && g1.vg[lit] == 24u && g1.vb[lit] == 32u);
    EXPECT(g2.vr[lit] > g1.vr[lit] && g2.vg[lit] > g1.vg[lit] && g2.vb[lit] > g1.vb[lit]);

    arc_fow fow;
    arc_fow_init(&fow);
    arc_fow_update(&fow, 2, 2, 0, 0, 0, 1, NULL, NULL);
    arc_scene_set_lighting(&sc, 0, 255u, 255u, 255u);
    arc_scene_set_fow(&sc, &fow, 1);
    opts = (arc_scene_light_opts){ .smooth_fow = 1 };
    EXPECT(arc_scene_compute_light_grid(&sc, 64, 64, cam, &g1) == 1);
    EXPECT(arc_scene_compute_light_grid_ex(&sc, 64, 64, cam, &opts, &g2) == 1);
    size_t visible = 2u * 5u + 3u;
    size_t unseen = visible + 1u;
    EXPECT(g1.vr[visible] == 255u && g1.vr[unseen] == 20u);
    EXPECT(g2.vr[visible] == 226u && g2.vr[unseen] == 49u);
    arc_fow_destroy(&fow);
}

static void test_light_raycast_shadows(void)
{
    roof_light_ctx ctx;
    test_map_init(&ctx.base, TMAP_W, TMAP_H);
    ctx.light = (arc_scene_light){ .tx = 7, .ty = 10, .r = 255u, .g = 192u, .b = 128u };
    for (int y = 0; y < TMAP_H; y++) {
        ctx.base.blocked[y][10] = ctx.base.blocked[y][11] = (y != 10);
    }
    ctx.base.blocked[10][7] = ctx.base.blocked[10][8] = 1; /* Wall sconce. */

    arc_scene_cfg cfg = {0};
    cfg.prov.ctx = &ctx;
    cfg.prov.map_w = TMAP_W;
    cfg.prov.map_h = TMAP_H;
    cfg.prov.tile = test_map_tile;
    cfg.prov.walkable = test_map_walkable;
    cfg.prov.light_count = test_rl_light_count;
    cfg.prov.light_at = test_rl_light_at;
    cfg.proj.tile_w_px = cfg.proj.tile_h_px = 16;
    cfg.enable_lighting = 1;

    arc_scene sc;
    int rc = arc_scene_init(&sc, &cfg);
    EXPECT(rc == 0);
    if (rc != 0) { return; }
    arc_coop_cam cam = { 0, 0, 16, 16 };
    arc_scene_light_grid legacy = {0}, lit = {0};
    arc_scene_light_opts opts = {0};
    EXPECT(arc_scene_compute_light_grid(&sc, 256, 256, cam, &legacy) == 1);
    EXPECT(arc_scene_compute_light_grid_ex(&sc, 256, 256, cam, &opts, &lit) == 1);
    size_t count = (size_t)legacy.vw * (size_t)legacy.vh;
    EXPECT(memcmp(legacy.vr, lit.vr, count) == 0);
    EXPECT(memcmp(legacy.vg, lit.vg, count) == 0);
    EXPECT(memcmp(legacy.vb, lit.vb, count) == 0);

    opts.raycast_shadows = 1;
    EXPECT(arc_scene_compute_light_grid_ex(&sc, 256, 256, cam, &opts, &lit) == 1);
    int clear = 6 * lit.vw + 7, doorway = 10 * lit.vw + 12;
    int penumbra = 8 * lit.vw + 11, shadow = 6 * lit.vw + 13;
    EXPECT(lit.vr[clear] > 128u && lit.vr[clear] == legacy.vr[clear]);
    EXPECT(lit.vr[doorway] > 64u && lit.vr[doorway] == legacy.vr[doorway]);
    EXPECT(lit.vr[penumbra] == 25u && lit.vr[penumbra] < legacy.vr[penumbra]);
    EXPECT(legacy.vr[shadow] > 0u);
    EXPECT(lit.vr[shadow] == 0u && lit.vg[shadow] == 0u && lit.vb[shadow] == 0u);
}

static uint32_t ground_cache_test_tile(void *ctx, int tx, int ty)
{
    (void)ctx;
    /* Keep the tile pattern distinct after a (+4,-4) camera move. */
    return (uint32_t)((tx + 2 * ty + tx / 4) & 3);
}

static void test_iso_ground_cache(arc_artres *ar)
{
    test_map ctx;
    test_map_init(&ctx, TMAP_W, TMAP_H);

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx       = &ctx;
    cfg.prov.map_w     = TMAP_W;
    cfg.prov.map_h     = TMAP_H;
    cfg.prov.tile      = test_map_tile;
    cfg.prov.walkable  = test_map_walkable;
    cfg.artres         = ar;
    cfg.proj.iso_mode  = 1;
    cfg.proj.tile_w_px = 80;
    cfg.proj.tile_h_px = 40;
    cfg.proj.origin_x_px = 160;
    cfg.proj.origin_y_px = 20;
    cfg.view_w         = TMAP_W;
    cfg.view_h         = TMAP_H;
    cfg.p1x            = TMAP_W / 2;
    cfg.p1y            = TMAP_H / 2;

    arc_scene sc_ref, sc_gc;
    EXPECT(arc_scene_init(&sc_ref, &cfg) == 0);
    EXPECT(arc_scene_init(&sc_gc, &cfg) == 0);

    arc_scene_ground_cache gc;
    memset(&gc, 0, sizeof gc);
    sc_gc.ground_cache = &gc;
    sc_gc.ground_cache_gen = 1u;

    const int w = 320, h = 240;
    size_t npx = (size_t)w * (size_t)h;
    uint32_t *pix_ref = (uint32_t *)malloc(npx * sizeof(uint32_t));
    uint32_t *pix_gc  = (uint32_t *)malloc(npx * sizeof(uint32_t));
    EXPECT(pix_ref && pix_gc);

    arc_surface s_ref, s_gc;
    arc_surface_init(&s_ref, pix_ref, w, h);
    arc_surface_init(&s_gc,  pix_gc,  w, h);

    /* 1. Initial render (cache miss -> fills cache): bit-identical to uncached. */
    EXPECT(arc_scene_render_frame(&sc_ref, &s_ref) == 0);
    EXPECT(arc_scene_render_frame(&sc_gc,  &s_gc)  == 0);
    EXPECT(memcmp(pix_ref, pix_gc, npx * sizeof(uint32_t)) == 0);
    EXPECT(gc.valid == 1);
    uint64_t q1 = sc_gc.stats.tiles_queried;
    EXPECT(q1 > 0u);

    /* 2. Sub-tile origin shift within ±margin hits cache (zero tile queries) and stays bit-identical. */
    sc_ref.proj.origin_x_px += 23;
    sc_ref.proj.origin_y_px -= 11;
    sc_gc.proj.origin_x_px  += 23;
    sc_gc.proj.origin_y_px  -= 11;
    memset(pix_gc, 0, npx * sizeof(uint32_t));
    EXPECT(arc_scene_render_frame(&sc_ref, &s_ref) == 0);
    EXPECT(arc_scene_render_frame(&sc_gc,  &s_gc)  == 0);
    EXPECT(sc_gc.stats.tiles_queried == q1);
    EXPECT(memcmp(pix_ref, pix_gc, npx * sizeof(uint32_t)) == 0);

    /* 3. Generation bump invalidates cache cleanly and re-renders. */
    sc_gc.ground_cache_gen = 2u;
    EXPECT(arc_scene_render_frame(&sc_gc, &s_gc) == 0);
    EXPECT(sc_gc.stats.tiles_queried > q1);
    EXPECT(memcmp(pix_ref, pix_gc, npx * sizeof(uint32_t)) == 0);

    arc_scene_ground_cache_destroy(&gc);
    EXPECT(gc.px == NULL && gc.valid == 0);

    /* Even with 80x40 tile bounds, only camera-relative indices 1..12 can
     * contribute to the 320x240 surface at origin (160,-160). */
    cfg.prov.ctx = NULL;
    cfg.prov.map_w = 64;
    cfg.prov.map_h = 64;
    cfg.prov.tile = ground_cache_test_tile;
    cfg.prov.walkable = NULL;
    cfg.proj.origin_y_px = -160;
    cfg.view_w = 24;
    cfg.view_h = 24;
    cfg.p1x = 32;
    cfg.p1y = 32;
    EXPECT(arc_scene_init(&sc_ref, &cfg) == 0);
    EXPECT(arc_scene_init(&sc_gc, &cfg) == 0);
    sc_gc.ground_cache = &gc;
    sc_gc.ground_cache_gen = 1u;

    EXPECT(arc_scene_render_frame(&sc_ref, &s_ref) == 0);
    EXPECT(arc_scene_render_frame(&sc_gc, &s_gc) == 0);
    EXPECT(memcmp(pix_ref, pix_gc, npx * sizeof(uint32_t)) == 0);
    EXPECT(gc.valid == 1);
    uint64_t full_queries = sc_gc.stats.tiles_queried;
    uint64_t full_drawn = sc_gc.stats.tile_sprites_drawn;
    EXPECT(full_queries > 0u);

    /* (+1,-1) translates the image by (+80,0), within the cache margin. */
    sc_ref.coop.p1x += 1;
    sc_ref.coop.p1y -= 1;
    sc_gc.coop.p1x += 1;
    sc_gc.coop.p1y -= 1;
    EXPECT(arc_scene_render_frame(&sc_ref, &s_ref) == 0);
    EXPECT(arc_scene_render_frame(&sc_gc, &s_gc) == 0);
    EXPECT(sc_gc.stats.tiles_queried == full_queries);
    EXPECT(memcmp(pix_ref, pix_gc, npx * sizeof(uint32_t)) == 0);

    /* (+4,-4) from the cache anchor exceeds the pixel margin by 80 pixels
     * while staying within the eight-tile pad. */
    sc_ref.coop.p1x += 3;
    sc_ref.coop.p1y -= 3;
    sc_gc.coop.p1x += 3;
    sc_gc.coop.p1y -= 3;
    uint64_t q_before_shift = sc_gc.stats.tiles_queried;
    uint64_t drawn_before_shift = sc_gc.stats.tile_sprites_drawn;
    EXPECT(arc_scene_render_frame(&sc_ref, &s_ref) == 0);
    EXPECT(arc_scene_render_frame(&sc_gc, &s_gc) == 0);
    uint64_t shift_drawn = sc_gc.stats.tile_sprites_drawn - drawn_before_shift;
    EXPECT(shift_drawn > 0u && shift_drawn < full_drawn);
    EXPECT(sc_gc.stats.tiles_queried > q_before_shift);
    EXPECT(memcmp(pix_ref, pix_gc, npx * sizeof(uint32_t)) == 0);

    arc_scene_ground_cache_destroy(&gc);
    free(pix_ref);
    free(pix_gc);
}

static void test_merge_sorted_objects(void)
{
    arc_scene_obj original[30] = {0}, st_sorted[30], dyn[6] = {0};
    arc_scene_obj merged[36], ref[36];
    for (size_t i = 0; i < 30; ++i) {
        original[i].tx = (int32_t)(i / 5);
        original[i].ty = (int32_t)((i / 5) * 2);
        original[i].art_id = (uint32_t)(i + 1);
        original[i].object_type = (i % 5 == 0) ? 0u : (i % 5 == 1) ? 1u : 3u;
        original[i].object_flags = (i % 5 == 2) ? ARC_SCENE_OBJ_FLAG_FLAT : 0u;
        original[i].scenery_flags = (i % 5 == 3) ? 0x200u : 0u;
        original[i].arrival_order = (uint32_t)i;
    }
    for (size_t i = 0; i < 6; ++i) {
        dyn[i].tx = (i < 3) ? (int32_t)i : (int32_t)i * 3 - 10;
        dyn[i].ty = (i < 3) ? (int32_t)i * 2 : (int32_t)i * 4 - 15;
        dyn[i].art_id = (uint32_t)(100 + i);
        dyn[i].object_type = (i % 2 == 0) ? 4u : 6u;
        dyn[i].arrival_order = (uint32_t)(30 + i);
    }
    for (int iso = 0; iso <= 1; ++iso) {
        memcpy(st_sorted, original, sizeof st_sorted);
        EXPECT(arc_scene_sort_objects(st_sorted, 30, iso) == 0);
        memcpy(ref, st_sorted, sizeof st_sorted);
        memcpy(ref + 30, dyn, sizeof dyn);
        EXPECT(arc_scene_sort_objects(ref, 36, iso) == 0);
        EXPECT(arc_scene_merge_sorted_objects(st_sorted, 30, dyn, 6, iso, merged, 36) == 0);
        EXPECT(memcmp(merged, ref, sizeof merged) == 0);
        EXPECT(arc_scene_merge_sorted_objects(st_sorted, 30, NULL, 0, iso, merged, 36) == 0);
        EXPECT(memcmp(merged, st_sorted, sizeof st_sorted) == 0);
        memcpy(ref, dyn, sizeof dyn);
        EXPECT(arc_scene_sort_objects(ref, 6, iso) == 0);
        EXPECT(arc_scene_merge_sorted_objects(NULL, 0, dyn, 6, iso, merged, 36) == 0);
        EXPECT(memcmp(merged, ref, sizeof dyn) == 0);
        EXPECT(arc_scene_merge_sorted_objects(st_sorted, 30, dyn, 6, iso, merged, 35) == -1);

        /* Duplicate arrivals on an untouched tile force the full-sort fallback. */
        memcpy(st_sorted, original, sizeof st_sorted);
        st_sorted[25].arrival_order = st_sorted[26].arrival_order;
        EXPECT(arc_scene_sort_objects(st_sorted, 30, iso) == 0);
        memcpy(ref, st_sorted, sizeof st_sorted);
        memcpy(ref + 30, dyn, sizeof dyn);
        EXPECT(arc_scene_sort_objects(ref, 36, iso) == 0);
        EXPECT(arc_scene_merge_sorted_objects(st_sorted, 30, dyn, 6, iso, merged, 36) == 0);
        EXPECT(memcmp(merged, ref, sizeof merged) == 0);
    }
}

int main(void)
{
    size_t tile_len = 0, obj_len = 0, plr_len = 0;
    uint8_t *tile_art = arc_art_synth(4, 16, 16, &tile_len);
    uint8_t *obj_art  = arc_art_synth(4, 10, 10, &obj_len);
    uint8_t *plr_art  = arc_art_synth(2,  8, 12, &plr_len);
    EXPECT(tile_art && obj_art && plr_art);

    uint8_t corrupt_art[32];
    memset(corrupt_art, 0xEE, sizeof corrupt_art);

    mem_entry ents[] = {
        { "art\\tile\\synth_tile.art",      tile_art,    tile_len           },
        { "art\\scenery\\synth_obj.art",    obj_art,     obj_len            },
        { "art\\critter\\synth_player.art", plr_art,     plr_len            },
        { "art\\corrupt.art",               corrupt_art, sizeof corrupt_art },
    };
    mem_source_ctx mctx = { ents, sizeof ents / sizeof ents[0], 0 };
    arc_map_source src = { &mctx, mem_source_read, NULL, NULL, NULL };

    arc_artres *ar = arc_artres_new(src, 1024u * 1024u, 0);
    EXPECT(ar != NULL);

    test_visible_tile_culling(ar);
    test_golden_scene_checksum(ar);
    test_p2_target_overlay(ar);
    test_camera_follow_and_clamp(ar);
    test_leash_uses_map_walkable(ar);
    test_art_pins_released_and_budget(ents, sizeof ents / sizeof ents[0]);
    test_determinism(ents, sizeof ents / sizeof ents[0]);
    test_unresolved_art_fallback(ar);
    test_maploader_scene_adapter(tile_art, tile_len, obj_art, obj_len,
                                 plr_art, plr_len);
    test_map_demo_driver();
    test_iso_culling_and_overflow();
    test_draw_order_wps_and_flat();
    test_critter_rotation_blob_selection(tile_art, tile_len);
    test_sprite_fallback_and_pin_overflow();
    test_mapscene_view_filtering_and_accumulation(tile_art, tile_len, obj_art, obj_len);
    test_roof_cutaway_and_lighting(ar);
    test_lighting_bit_exact(ar);
    test_light_grid_opts();
    test_light_raycast_shadows();
    test_iso_ground_cache(ar);
    test_merge_sorted_objects();

    arc_artres_free(ar);
    free(tile_art);
    free(obj_art);
    free(plr_art);

    if (fails) {
        printf("test_scene: %d FAIL\n", fails);
        return 1;
    }
    puts("test_scene: OK");
    return 0;
}
