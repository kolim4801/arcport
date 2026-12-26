/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Headless real map render and projection acceptance tests (B-099, D-113).
 *
 * Synthetic fixtures only (no game data):
 *   1. Projection math & anchor placement for 80x40 isometric diamond.
 *   2. Horizontal blit flip (arc_surface_blit_argb_hflip) with transparency & clipping.
 *   3. Draw order in iso_mode (diagonal sort order per ArcNET).
 *   4. End-to-end headless render tool on a synthetic install:
 *      - arcport-fmt render <install> --map-index 0 (deterministic checksum, 0 fallbacks)
 *      - arcport-fmt render <install> --map-index 0 --size 320x240 --out out.png (PNG written)
 *      - arcport-fmt render <install> --map-index 1 (fallback draws counted)
 *      - arcport-fmt census render <install> (per-map lines + totals line)
 *      - Error paths: bad syntax (rc 2), out-of-range map index (rc 1)
 *
 * Usage: test_map_render <path-to-arcport-fmt> <scratch-dir>
 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "art/artsynth.h"
#include "art/tileaid.h"
#include "core/compositor.h"
#include "fmt/fmt.h"
#include "fmt/object.h"
#include "map/mapscene.h"
#include "map/maploader.h"
#include "map/mapsource_vfs.h"
#include "map/objfield.h"
#include "scene/scene.h"
#include "vfs/vfs.h"

static int fails = 0;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- 1. Projection and Anchor Tests ------------------------------------- */

static void test_projection_math(void)
{
    /* Effective dimensions */
    arc_scene_proj proj_iso = { 0, 0, 0, 0, 1, 0, 0 };
    int tw = 0, th = 0;
    arc_scene_proj_dims(&proj_iso, &tw, &th);
    EXPECT(tw == 80);
    EXPECT(th == 40);

    /* Synthetic default untouched */
    arc_scene_proj proj_synth = { 0, 0, 0, 0, 0, 0, 0 };
    arc_scene_proj_dims(&proj_synth, &tw, &th);
    EXPECT(tw == 64);
    EXPECT(th == 54);

    /* Explicit override respected */
    arc_scene_proj proj_custom = { 100, 50, 0, 0, 1, 0, 0 };
    arc_scene_proj_dims(&proj_custom, &tw, &th);
    EXPECT(tw == 100);
    EXPECT(th == 50);

    /* Coordinate projection: ArcNET 2:1 isometric diamond orientation
     * tileCenterX = (ry - rx) * 40
     * tileCenterY = (rx + ry) * 20 */
    arc_coop_cam cam = { 10, 10, 30, 30 };
    proj_iso.origin_x_px = 480;
    proj_iso.origin_y_px = 280;

    int sx = 0, sy = 0;

    /* Center tile (10, 10): rx=0, ry=0 -> apex (480, 280), diamond center (480, 300) */
    arc_scene_tile_to_screen(&proj_iso, cam, 10, 10, 0, 0, &sx, &sy);
    EXPECT(sx == 480);
    EXPECT(sy == 280);

    /* Anchor rule: sprite top-left at (sx - 39, sy) */
    int dx = sx - 39;
    int dy = sy;
    EXPECT(dx == 441);
    EXPECT(dy == 280);
    /* Diamond center is at (dx + 39, dy + 20) = (480, 300) */
    EXPECT(dx + 39 == 480);
    EXPECT(dy + 20 == 300);

    /* Tile (11, 10): rx=1, ry=0 -> rx increases -> screen X decreases by 40, Y increases by 20 */
    arc_scene_tile_to_screen(&proj_iso, cam, 11, 10, 0, 0, &sx, &sy);
    EXPECT(sx == 440);
    EXPECT(sy == 300);

    /* Tile (10, 11): rx=0, ry=1 -> ry increases -> screen X increases by 40, Y increases by 20 */
    arc_scene_tile_to_screen(&proj_iso, cam, 10, 11, 0, 0, &sx, &sy);
    EXPECT(sx == 520);
    EXPECT(sy == 300);

    /* Tile (11, 11): rx=1, ry=1 -> screen X unchanged (480), Y increases by 40 (320) */
    arc_scene_tile_to_screen(&proj_iso, cam, 11, 11, 0, 0, &sx, &sy);
    EXPECT(sx == 480);
    EXPECT(sy == 320);
}

/* ---- 2. Horizontal Blit Flip Tests --------------------------------------- */

static void test_hflip(void)
{
    uint32_t surf_px[64];
    memset(surf_px, 0, sizeof surf_px);
    arc_surface s;
    arc_surface_init(&s, surf_px, 8, 8);

    /* 4x2 source bitmap:
     * row 0: 0xFF111111, 0xFF222222, 0xFF333333, 0xFF444444
     * row 1: 0xFF555555, 0x00000000 (transparent), 0xFF777777, 0xFF888888 */
    const uint32_t src[8] = {
        0xFF111111u, 0xFF222222u, 0xFF333333u, 0xFF444444u,
        0xFF555555u, 0x00000000u, 0xFF777777u, 0xFF888888u
    };

    arc_surface_blit_argb_hflip(&s, src, 4, 2, 2, 2);

    /* Row 2 in surface at columns 2..5:
     * should be reversed row 0: 44, 33, 22, 11 */
    EXPECT(surf_px[2 * 8 + 2] == 0xFF444444u);
    EXPECT(surf_px[2 * 8 + 3] == 0xFF333333u);
    EXPECT(surf_px[2 * 8 + 4] == 0xFF222222u);
    EXPECT(surf_px[2 * 8 + 5] == 0xFF111111u);

    /* Row 3 in surface at columns 2..5:
     * should be reversed row 1: 88, 77, untouched (0), 55 */
    EXPECT(surf_px[3 * 8 + 2] == 0xFF888888u);
    EXPECT(surf_px[3 * 8 + 3] == 0xFF777777u);
    EXPECT(surf_px[3 * 8 + 4] == 0x00000000u); /* transparent pixel skipped */
    EXPECT(surf_px[3 * 8 + 5] == 0xFF555555u);

    /* Boundary clipping test: blit partially off-screen at dx = -2 */
    memset(surf_px, 0, sizeof surf_px);
    arc_surface_blit_argb_hflip(&s, src, 4, 2, -2, 0);
    /* Columns 0..1 should receive the right side of the flipped image:
     * Flipped row 0 is [44, 33, 22, 11]. At dx = -2, visible columns are index 2 and 3 -> 22, 11. */
    EXPECT(surf_px[0] == 0xFF222222u);
    EXPECT(surf_px[1] == 0xFF111111u);
    EXPECT(surf_px[2] == 0x00000000u);
}

/* ---- 3. Draw Order Tests ------------------------------------------------ */

typedef struct {
    int log_x[256];
    int log_y[256];
    size_t count;
} order_logger;

static uint32_t log_tile_provider(void *ctx, int tx, int ty)
{
    order_logger *lg = (order_logger *)ctx;
    if (lg && lg->count < 256) {
        lg->log_x[lg->count] = tx;
        lg->log_y[lg->count] = ty;
        lg->count++;
    }
    return 0;
}

static void test_draw_order(void)
{
    order_logger lg;
    memset(&lg, 0, sizeof lg);

    arc_scene sc;
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx   = &lg;
    cfg.prov.map_w = 16;
    cfg.prov.map_h = 16;
    cfg.prov.tile  = log_tile_provider;
    cfg.proj.iso_mode = 1;
    cfg.view_w = 4;
    cfg.view_h = 4;
    cfg.p1x = 2;
    cfg.p1y = 2;

    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    uint32_t px[64 * 64];
    arc_surface surf;
    arc_surface_init(&surf, px, 64, 64);

    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(lg.count == 16); /* 4x4 viewport */

    /* Verify ascending order of ArcNET sort key: (tx + ty) * 10_000_000 + ty */
    long prev_key = -1;
    for (size_t i = 0; i < lg.count; i++) {
        long key = (long)(lg.log_x[i] + lg.log_y[i]) * 10000000L + (long)lg.log_y[i];
        EXPECT(key > prev_key);
        prev_key = key;
    }
}

/* ---- 3b. Distinct Art Normalization Tests -------------------------------- */

typedef struct {
    const uint8_t *data;
    size_t len;
} mem_art_source;

static int mem_art_read(void *ctx, const char *path, void **buf_out, size_t *len_out)
{
    (void)path;
    mem_art_source *m = (mem_art_source *)ctx;
    if (!m || !m->data || !m->len) { return -1; }
    void *copy = malloc(m->len);
    if (!copy) { return -1; }
    memcpy(copy, m->data, m->len);
    *buf_out = copy;
    *len_out = m->len;
    return 0;
}

static uint32_t norm_tile_provider(void *ctx, int tx, int ty)
{
    (void)ctx;
    return (uint32_t)(tx + ty);
}

static int norm_art_resolver(void *ctx, arc_scene_art_kind kind, uint32_t id,
                             char *path_out, size_t path_cap, uint32_t *frame_out,
                             uint32_t *rotation_out)
{
    (void)ctx;
    if (rotation_out) { *rotation_out = 0; }
    if (kind != ARC_SCENE_ART_TILE) { return -1; }
    *frame_out = 0;
    if (id == 0) {
        snprintf(path_out, path_cap, "art/tile/TEST.art");
    } else {
        snprintf(path_out, path_cap, "art\\tile\\test.art");
    }
    return 0;
}

static void test_distinct_art_normalization(void)
{
    size_t art_len = 0;
    uint8_t *art = arc_art_synth(1, 80, 40, &art_len);
    EXPECT(art != NULL);

    mem_art_source src = { art, art_len };
    arc_map_source ms = { &src, mem_art_read, NULL, NULL, NULL };
    arc_artres *ar = arc_artres_new(ms, 64 * 1024 * 1024, 0);
    EXPECT(ar != NULL);

    arc_scene sc;
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.map_w = 4;
    cfg.prov.map_h = 4;
    cfg.prov.tile  = norm_tile_provider;
    cfg.prov.resolve_art = norm_art_resolver;
    cfg.artres = ar;
    cfg.proj.iso_mode = 1;
    cfg.proj.tile_w_px = 80;
    cfg.proj.tile_h_px = 40;
    cfg.view_w = 2;
    cfg.view_h = 1;
    cfg.p1x = 0;
    cfg.p1y = 0;

    uint32_t px[320 * 200];
    arc_surface surf;
    arc_surface_init(&surf, px, 320, 200);

    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);
    /* "art/tile/TEST.art" and "art\tile\test.art" must normalize to the same distinct art */
    EXPECT(st.last_frame_distinct_arts == 1);

    arc_artres_free(ar);
    free(art);
}

/* ---- 3c. Screen-Bounds Culling & Facade Pin Overflow Tests ---------------- */

static uint32_t facade_tile_provider(void *ctx, int tx, int ty)
{
    (void)ctx;
    /* Facade ArtID: type 11, facade_number = 0, frame = (tx + ty * 32) % 600 */
    uint32_t frame = (uint32_t)((tx + ty * 32) % 600);
    arc_facade_aid aid;
    memset(&aid, 0, sizeof aid);
    aid.art_type = ARC_AID_TYPE_FACADE;
    aid.facade_number = 0;
    aid.frame = frame;
    uint32_t word = 0;
    (void)arc_facade_aid_encode(&aid, &word);
    return word;
}

static int facade_art_resolver(void *ctx, arc_scene_art_kind kind, uint32_t id,
                               char *path_out, size_t path_cap, uint32_t *frame_out,
                               uint32_t *rotation_out)
{
    (void)ctx;
    if (rotation_out) { *rotation_out = 0; }
    if (kind != ARC_SCENE_ART_TILE) { return -1; }
    arc_facade_aid aid;
    if (arc_facade_aid_decode(id, &aid) != 0) { return -1; }
    snprintf(path_out, path_cap, "art\\facade\\facade0.art");
    *frame_out = aid.frame;
    return 0;
}

static void test_culling_and_facade_pin_overflow(void)
{
    size_t art_len = 0;
    /* 600 frames: exceeds ARC_ARTRES_MAX_VISIBLE (512) */
    uint8_t *art = arc_art_synth(600, 80, 40, &art_len);
    EXPECT(art != NULL);

    mem_art_source src = { art, art_len };
    arc_map_source ms = { &src, mem_art_read, NULL, NULL, NULL };
    arc_artres *ar = arc_artres_new(ms, 64 * 1024 * 1024, 0);
    EXPECT(ar != NULL);

    arc_scene sc;
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.map_w = 64;
    cfg.prov.map_h = 64;
    cfg.prov.tile  = facade_tile_provider;
    cfg.prov.resolve_art = facade_art_resolver;
    cfg.artres = ar;
    cfg.proj.iso_mode = 1;
    cfg.proj.tile_w_px = 80;
    cfg.proj.tile_h_px = 40;
    cfg.view_w = 32;
    cfg.view_h = 32; /* 32x32 = 1024 tiles queried */
    cfg.p1x = 16;
    cfg.p1y = 16;

    /* Surface 160x100: only central tiles are on screen, majority are culled */
    uint32_t px[160 * 100];
    arc_surface surf;
    arc_surface_init(&surf, px, 160, 100);

    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);

    EXPECT(st.tiles_queried == 1024);
    EXPECT(st.tiles_culled > 512);
    EXPECT(st.tile_sprites_drawn > 0);
    EXPECT(st.tiles_culled + st.tile_sprites_drawn == st.tiles_queried);
    EXPECT(st.fallback_draws == 0);
    EXPECT(st.pin_overflow == 0);

    arc_artres_free(ar);
    free(art);
}

/* ---- 3d. Object Sprite Pass Tests (B-100, D-115) ------------------------- */
typedef struct {
    arc_scene_obj objs[8];
    size_t obj_count;
} test_obj_scene_ctx;

static size_t test_obj_count_cb(void *ctx) {
    return ((test_obj_scene_ctx *)ctx)->obj_count;
}

static int test_obj_at_cb(void *ctx, size_t idx, arc_scene_obj *out) {
    test_obj_scene_ctx *c = (test_obj_scene_ctx *)ctx;
    if (idx >= c->obj_count) return -1;
    *out = c->objs[idx];
    return 0;
}

static uint32_t blank_tile_cb(void *ctx, int tx, int ty) {
    (void)ctx; (void)tx; (void)ty;
    return 0;
}

static int test_obj_art_resolver(void *ctx, arc_scene_art_kind kind, uint32_t id,
                                char *path_out, size_t path_cap, uint32_t *frame_out,
                                uint32_t *rotation_out) {
    (void)ctx;
    if (rotation_out) *rotation_out = (id >> 11) & 7u;
    if (kind == ARC_SCENE_ART_OBJECT) {
        if (id == ((4u << 28) | 6u)) {
            snprintf(path_out, path_cap, "art/scenery/corrupt.art");
        } else {
            snprintf(path_out, path_cap, "art/scenery/synth_obj.art");
        }
        if (frame_out) *frame_out = 0;
        return 0;
    }
    return -1;
}

static int test_obj_art_read(void *ctx, const char *path, void **buf_out, size_t *len_out)
{
    if (path && strstr(path, "corrupt")) {
        char *bad = (char *)malloc(16);
        if (!bad) return -1;
        memset(bad, 0, 16);
        *buf_out = bad;
        *len_out = 16;
        return 0;
    }
    return mem_art_read(ctx, path, buf_out, len_out);
}

static void test_object_sprite_pass(void)
{
    size_t art_len = 0;
    uint8_t *art = arc_art_synth(1, 80, 40, &art_len);
    EXPECT(art != NULL);

    mem_art_source src = { art, art_len };
    arc_map_source ms = { &src, test_obj_art_read, NULL, NULL, NULL };
    arc_artres *ar = arc_artres_new(ms, 64 * 1024 * 1024, 0);
    EXPECT(ar != NULL);

    test_obj_scene_ctx octx;
    memset(&octx, 0, sizeof octx);

    /* Object 0: UnderAllScenery at (1, 1), type=3, scenery_flags=0x200 */
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (4u << 28) | 1u, 3u, 0u, 0x200u, 0u };

    /* Object 1: Flat at (1, 1), type=3, flags=0x4 */
    octx.objs[1] = (arc_scene_obj){ 1, 1, 0, 0, (4u << 28) | 2u, 3u, 0x4u, 0u, 1u };

    /* Object 2: Normal Scenery at (1, 1), type=3 */
    octx.objs[2] = (arc_scene_obj){ 1, 1, 0, 0, (4u << 28) | 3u, 3u, 0u, 0u, 2u };

    /* Object 3: Skipped object at (1, 1), flags=ARC_SCENE_OBJ_FLAG_OFF (0x02) */
    octx.objs[3] = (arc_scene_obj){ 1, 1, 0, 0, (4u << 28) | 4u, 3u, ARC_SCENE_OBJ_FLAG_OFF, 0u, 3u };

    /* Object 4: Off-screen object at (50, 50) */
    octx.objs[4] = (arc_scene_obj){ 50, 50, 0, 0, (4u << 28) | 5u, 3u, 0u, 0u, 4u };

    /* Object 5: Object with corrupt ART file at (1, 1) -> object_fallbacks_parse */
    octx.objs[5] = (arc_scene_obj){ 1, 1, 0, 0, (4u << 28) | 6u, 3u, 0u, 0u, 5u };

    octx.obj_count = 6;

    arc_scene sc;
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx = &octx;
    cfg.prov.map_w = 64;
    cfg.prov.map_h = 64;
    cfg.prov.tile  = blank_tile_cb;
    cfg.prov.object_count = test_obj_count_cb;
    cfg.prov.object_at = test_obj_at_cb;
    cfg.prov.resolve_art = test_obj_art_resolver;
    cfg.artres = ar;
    cfg.proj.iso_mode = 1;
    cfg.proj.tile_w_px = 80;
    cfg.proj.tile_h_px = 40;
    cfg.proj.origin_x_px = 160;
    cfg.proj.origin_y_px = 100;
    cfg.view_w = 4;
    cfg.view_h = 4;
    cfg.p1x = 1;
    cfg.p1y = 1;

    uint32_t px[320 * 200];
    arc_surface surf;
    arc_surface_init(&surf, px, 320, 200);

    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);

    arc_scene_stats st;
    arc_scene_get_stats(&sc, &st);

    /* 6 objects considered:
     * - Object 3 skipped by OFF flag (objects_skipped = 1)
     * - Object 4 culled (objs_culled / objects_culled = 1)
     * - Objects 0, 1, 2 drawn as valid sprites (obj_sprites_drawn = 3)
     * - Object 5 header parse fails -> fallback swatch drawn (object_fallbacks_parse = 1)
     * - Total valid sprites drawn = 3
     */
    EXPECT(st.objs_considered == 6u);
    EXPECT(st.objects_skipped == 1u);
    EXPECT(st.objects_culled >= 1u);
    EXPECT(st.objects_drawn == 3u);
    EXPECT(st.obj_sprites_drawn == 3u);
    EXPECT(st.object_fallbacks == 1u);
    EXPECT(st.object_fallbacks_parse == 1u);

    arc_artres_free(ar);
    free(art);
}

/* ---- 4. Synthetic Install End-to-End Render Tool Tests ------------------ */

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bu64(buf *x, uint64_t v) { for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)(v >> (8 * i)); bput(x, &c, 1); } }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bi16(buf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
static void bu16(buf *x, uint16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)(v >> 8)); }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }

static void put_instance_ex(buf *x, uint32_t type, int has_aid, uint32_t aid,
                            int has_loc, int32_t tx, int32_t ty,
                            int has_flags, uint32_t flags,
                            int32_t proto_num)
{
    bu32(x, 0x00000077);                                                /* version */
    bu8(x, 1); bu8(x, 0); bzeros(x, 6); bi32(x, proto_num); bzeros(x, 12);   /* protoId A */
    bu8(x, 2); bu8(x, 0); bzeros(x, 6); bi32(x, 0); bzeros(x, 12);     /* objectId GUID */
    bu32(x, type);                                                      /* objectType */
    bi16(x, 1);                                                         /* propCollectionItems = 1 */

    unsigned blen = (type == 15 || type == 16) ? 20 : ((type >= 5 && type <= 14) ? 16 : 12);
    uint8_t b0 = (has_aid ? 0x01 : 0x00) | (has_loc ? 0x02 : 0x00);
    uint8_t b2 = (has_flags ? 0x04 : 0x00);

    bu8(x, b0);
    bu8(x, 0x00);
    bu8(x, b2);
    bzeros(x, blen - 3);

    if (has_aid) {
        bu32(x, aid);
    }
    if (has_loc) {
        bu8(x, 1);
        bu32(x, (uint32_t)tx);
        bu32(x, (uint32_t)ty);
    }
    if (has_flags) {
        bu32(x, flags);
    }
}

static void put_instance(buf *x, uint32_t type, uint32_t aid, uint32_t flags)
{
    put_instance_ex(x, type, 1, aid, 1, 32, 32, 1, flags, 100);
}

/* ---- 3e. Wall & Portal Hotspot Placement Tests (ArcNET EditorMapRenderSprite.cs) */
static void test_wall_portal_hotspot(void)
{
    /* 1-frame synthetic ART: 80x100, hotspot cx=20, cy=10 */
    size_t art_len = 0;
    uint8_t *art = arc_art_synth(1, 80, 100, &art_len);
    EXPECT(art != NULL);
    uint8_t *fh = art + 132 + 1024;
    fh[12] = 20; fh[13] = 0; fh[14] = 0; fh[15] = 0; /* center_x = 20 */
    fh[16] = 10; fh[17] = 0; fh[18] = 0; fh[19] = 0; /* center_y = 10 */

    uint8_t *pix_art = fh + 28;
    memset(pix_art, 1, 80 * 100);
    for (int y = 0; y < 100; y++) {
        pix_art[y * 80 + 79] = 2; /* Rightmost column has index 2 */
    }

    mem_art_source src = { art, art_len };
    arc_map_source ms = { &src, test_obj_art_read, NULL, NULL, NULL };
    arc_artres *ar = arc_artres_new(ms, 64 * 1024 * 1024, 0);
    EXPECT(ar != NULL);

    test_obj_scene_ctx octx;
    memset(&octx, 0, sizeof octx);

    arc_scene sc;
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx   = &octx;
    cfg.prov.map_w = 16;
    cfg.prov.map_h = 16;
    cfg.prov.tile  = blank_tile_cb;
    cfg.prov.object_count = test_obj_count_cb;
    cfg.prov.object_at    = test_obj_at_cb;
    cfg.prov.resolve_art = test_obj_art_resolver;
    cfg.artres = ar;
    cfg.proj.iso_mode = 1;
    cfg.proj.origin_x_px = 480;
    cfg.proj.origin_y_px = 280;
    cfg.view_w = 4;
    cfg.view_h = 4;
    cfg.p1x = 1;
    cfg.p1y = 1;

    EXPECT(arc_scene_init(&sc, &cfg) == 0);

    static uint32_t px[960 * 600];
    arc_surface surf;
    arc_surface_init(&surf, px, 960, 600);

    /* Tile (1, 1): anchor_x = 480, anchor_y = 340 */
    uint32_t col_left = 0xFF030201u;  /* index 1 */
    uint32_t col_right = 0xFF060402u; /* index 2 */

    /* Case A: Wall (type 1, rot 0 < 2, mirror 0): art_id = (1u << 28)
     * adjusted_cx = cx - 40 = 20 - 40 = -20
     * adjusted_cy = cy + 20 = 10 + 20 = 30
     * Expected dx = anchor_x - adjusted_cx = 480 - (-20) = 500
     * Expected dy = anchor_y - adjusted_cy = 340 - 30 = 310 */
    octx.obj_count = 1;
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (1u << 28), 1u, 0u, 0u, 0u };
    memset(px, 0, sizeof px);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(px[310 * 960 + 500] == col_left);
    EXPECT(px[310 * 960 + 579] == col_right);
    EXPECT(px[309 * 960 + 500] != col_left);
    EXPECT(px[310 * 960 + 499] != col_left);

    /* Case B: Wall (type 1, rot 0 < 2, mirror 1): art_id = (1u << 28) | 1u
     * adjusted_cx = 80 - (-20) - 2 = 98
     * Expected dx = 480 - 98 = 382, dy = 310
     * Horizontal flip: left dest col gets right src col (col_right) and vice versa */
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (1u << 28) | 1u, 1u, 0u, 0u, 0u };
    memset(px, 0, sizeof px);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(px[310 * 960 + 382] == col_right);
    EXPECT(px[310 * 960 + 461] == col_left);
    EXPECT(px[309 * 960 + 382] != col_right);
    EXPECT(px[310 * 960 + 381] != col_right);

    /* Case C: Additive blending (ARC_SCENE_OBJ_FLAG_BLEND_ADD) */
    octx.obj_count = 0;
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    uint32_t bg_500 = px[310 * 960 + 500];
    EXPECT(bg_500 != 0);

    octx.obj_count = 1;
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (1u << 28), 1u, ARC_SCENE_OBJ_FLAG_BLEND_ADD, 0u, 0u };
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    uint32_t exp_r = ((bg_500 >> 16) & 0xFFu) + ((col_left >> 16) & 0xFFu);
    uint32_t exp_g = ((bg_500 >> 8) & 0xFFu) + ((col_left >> 8) & 0xFFu);
    uint32_t exp_b = (bg_500 & 0xFFu) + (col_left & 0xFFu);
    uint32_t exp_add = 0xFF000000u | (exp_r << 16) | (exp_g << 8) | exp_b;
    EXPECT(px[310 * 960 + 500] == exp_add);
    EXPECT(px[310 * 960 + 500] != col_left);

    /* Case D: Wall (type 1, rot 3 where 2 <= rot <= 5): art_id = (1u << 28) | (3u << 11)
     * adjusted_cx = 20, adjusted_cy = 10 -> dx = 480 - 20 = 460, dy = 340 - 10 = 330 */
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (1u << 28) | (3u << 11), 1u, 0u, 0u, 0u };
    memset(px, 0, sizeof px);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(px[330 * 960 + 460] == col_left);
    EXPECT(px[330 * 960 + 539] == col_right);
    EXPECT(px[329 * 960 + 460] != col_left);
    EXPECT(px[330 * 960 + 459] != col_left);

    /* Case E: Portal (type 3, rot 0, mirror 0): art_id = (3u << 28)
     * Expected dx = 500, dy = 310 */
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (3u << 28), 3u, 0u, 0u, 0u };
    memset(px, 0, sizeof px);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(px[310 * 960 + 500] == col_left);
    EXPECT(px[310 * 960 + 579] == col_right);

    /* Case F: Portal (type 3, rot 0, mirror 1): art_id = (3u << 28) | 1u
     * Expected dx = 382, dy = 310 */
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (3u << 28) | 1u, 3u, 0u, 0u, 0u };
    memset(px, 0, sizeof px);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(px[310 * 960 + 382] == col_right);
    EXPECT(px[310 * 960 + 461] == col_left);

    /* Case G: Portal (type 3, rot 3): art_id = (3u << 28) | (3u << 11)
     * Expected dx = 460, dy = 330 */
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (3u << 28) | (3u << 11), 3u, 0u, 0u, 0u };
    memset(px, 0, sizeof px);
    EXPECT(arc_scene_render_frame(&sc, &surf) == 0);
    EXPECT(px[330 * 960 + 460] == col_left);

    arc_artres_free(ar);
    free(art);
}

/* In-memory map source for test_terrain_fallback_tile */
#define TEST_TERR_SRC_MAX 16
typedef struct {
    char path[256];
    uint8_t *data;
    size_t len;
} test_terr_entry;

typedef struct {
    test_terr_entry files[TEST_TERR_SRC_MAX];
    size_t count;
} test_terr_src;

static void test_terr_src_add(test_terr_src *s, const char *path, const void *data, size_t len)
{
    EXPECT(s->count < TEST_TERR_SRC_MAX);
    snprintf(s->files[s->count].path, sizeof s->files[s->count].path, "%s", path);
    s->files[s->count].data = (uint8_t *)malloc(len ? len : 1);
    if (len && data) memcpy(s->files[s->count].data, data, len);
    s->files[s->count].len = len;
    s->count++;
}

static void test_terr_src_free(test_terr_src *s)
{
    for (size_t i = 0; i < s->count; i++) {
        free(s->files[i].data);
    }
    s->count = 0;
}

static int test_terr_src_read(void *ctx, const char *path, void **out, size_t *size)
{
    test_terr_src *s = (test_terr_src *)ctx;
    for (size_t i = 0; i < s->count; i++) {
        const char *p1 = s->files[i].path;
        const char *p2 = path;
        int match = 1;
        while (*p1 && *p2) {
            char c1 = (*p1 == '/') ? '\\' : *p1;
            char c2 = (*p2 == '/') ? '\\' : *p2;
            if (c1 != c2) { match = 0; break; }
            p1++; p2++;
        }
        if (match && *p1 == '\0' && *p2 == '\0') {
            void *copy = malloc(s->files[i].len ? s->files[i].len : 1);
            if (!copy) return -1;
            if (s->files[i].len) memcpy(copy, s->files[i].data, s->files[i].len);
            *out = copy;
            *size = s->files[i].len;
            return 0;
        }
    }
    return -1;
}

static void test_terrain_fallback_tile(void)
{
    test_terr_src tsrc;
    memset(&tsrc, 0, sizeof tsrc);

    /* 1. terrain\terrain.mes */
    const char mes_data[] = "{0}{drt}\n{1}{grass /b}\n";
    test_terr_src_add(&tsrc, "terrain\\terrain.mes", mes_data, strlen(mes_data));

    /* 2. terrain\drt\0.sec (fill tile = 0x11112222u) */
    buf sec0 = {0};
    bu32(&sec0, 0);
    for (int i = 0; i < 4096; i++) bu32(&sec0, 0x11112222u);
    bu32(&sec0, 1);
    bu32(&sec0, 0x00AA0000u);
    bu32(&sec0, 0);
    test_terr_src_add(&tsrc, "terrain\\drt\\0.sec", sec0.b, sec0.n);
    free(sec0.b);

    /* 3. terrain\drt to grass\1.sec (fill tile = 0x33334444u) */
    buf sec1 = {0};
    bu32(&sec1, 0);
    for (int i = 0; i < 4096; i++) bu32(&sec1, 0x33334444u);
    bu32(&sec1, 1);
    bu32(&sec1, 0x00AA0000u);
    bu32(&sec1, 0);
    test_terr_src_add(&tsrc, "terrain\\drt to grass\\1.sec", sec1.b, sec1.n);
    free(sec1.b);

    /* 4. maps\testmap\map.prp (128x128 tiles) */
    buf prp = {0};
    bu32(&prp, 0); bu32(&prp, 0); bu64(&prp, 128); bu64(&prp, 128);
    test_terr_src_add(&tsrc, "maps\\testmap\\map.prp", prp.b, prp.n);
    free(prp.b);

    /* 5. maps\testmap\terrain.tdf (2 cols x 2 rows) */
    buf tdf = {0};
    bu64(&tdf, 0x3F99999Au); /* SIMPLE sentinel */
    bu64(&tdf, 2);           /* rows */
    bu64(&tdf, 2);           /* cols */
    bu64(&tdf, 0);           /* baseType */
    bu16(&tdf, 0);           /* (0, 0): base 0, sec 0, edge 0 => terrain\drt\0.sec */
    bu16(&tdf, (1u << 6) | (1u << 2)); /* (1, 0): base 0, sec 1, edge 1 => terrain\drt to grass\1.sec */
    bu16(&tdf, 0);           /* (0, 1) */
    bu16(&tdf, 0);           /* (1, 1) */
    test_terr_src_add(&tsrc, "maps\\testmap\\terrain.tdf", tdf.b, tdf.n);
    free(tdf.b);

    /* 6. maps\testmap\0.sec: sector (0, 0), tile (12, 12) = 0x99999999u, others 0 */
    buf msec = {0};
    bu32(&msec, 0);
    for (int i = 0; i < 4096; i++) {
        if (i == 12 * 64 + 12) bu32(&msec, 0x99999999u);
        else bu32(&msec, 0u);
    }
    bu32(&msec, 1);
    bu32(&msec, 0x00AA0000u);
    bu32(&msec, 0);
    test_terr_src_add(&tsrc, "maps\\testmap\\0.sec", msec.b, msec.n);
    free(msec.b);

    /* 7. Loader + Adapter test */
    arc_map_source ms = { &tsrc, test_terr_src_read, NULL, NULL, NULL };
    arc_map_loader *loader = arc_map_loader_new(ms, 0);
    EXPECT(loader != NULL);
    EXPECT(arc_map_loader_open(loader, "maps\\testmap") == ARC_FMT_OK);
    EXPECT(arc_map_loader_view(loader, 0, 0, 64, 64) == 1);

    arc_map_scene_adapter ad;
    arc_scene_provider prov;
    EXPECT(arc_map_scene_adapter_init(&ad, loader, NULL, NULL, NULL, &prov) == 0);

    /* Painted tile in resident map sector: reads from map sector directly */
    EXPECT(arc_map_tile(loader, 12, 12) == 0x99999999u);
    EXPECT(prov.tile(prov.ctx, 12, 12) == 0x99999999u);

    /* Unpainted tile (0) in resident map sector: falls back to terrain */
    EXPECT(arc_map_tile(loader, 5, 5) == 0u);
    EXPECT(arc_map_terrain_tile(loader, 5, 5) == 0x11112222u);
    EXPECT(prov.tile(prov.ctx, 5, 5) == 0x11112222u);

    /* Absent map sector (1, 0) at tx=74, ty=10: falls back to transition terrain */
    EXPECT(arc_map_tile(loader, 74, 10) == 0u);
    EXPECT(arc_map_terrain_tile(loader, 74, 10) == 0x33334444u);
    EXPECT(prov.tile(prov.ctx, 74, 10) == 0x33334444u);

    /* Out of bounds checks */
    EXPECT(arc_map_terrain_tile(loader, -1, 0) == 0u);
    EXPECT(prov.tile(prov.ctx, -1, 0) == 0u);
    EXPECT(arc_map_terrain_tile(loader, 500, 500) == 0u);
    EXPECT(prov.tile(prov.ctx, 500, 500) == 0u);

    arc_map_scene_adapter_destroy(&ad);
    arc_map_loader_free(loader);
    test_terr_src_free(&tsrc);
}

static const char *g_scratch;

static void write_file(const char *rel, const void *data, size_t len)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_scratch, rel);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write file %s\n", path); fails++; return; }
    if (len && data) { fwrite(data, 1, len, f); }
    fclose(f);
}

static void make_dir(const char *rel)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_scratch, rel);
    mkdir(path, 0755);
}

static char *run_capture(const char *cmd, int *exit_code)
{
    char out_path[1024];
    snprintf(out_path, sizeof out_path, "%s/cmd_out.txt", g_scratch);
    char full_cmd[2048];
    snprintf(full_cmd, sizeof full_cmd, "%s > \"%s\" 2>&1", cmd, out_path);
    int rc = system(full_cmd);
    if (exit_code) { *exit_code = WEXITSTATUS(rc); }

    FILE *f = fopen(out_path, "rb");
    if (!f) { return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *res = (char *)malloc((size_t)n + 1);
    if (res) {
        size_t r = fread(res, 1, (size_t)n, f);
        res[r] = '\0';
    }
    fclose(f);
    return res;
}

static void test_synthetic_install_render(const char *tool, const char *scratch)
{
    g_scratch = scratch;
    mkdir(g_scratch, 0755);

    make_dir("data");
    make_dir("data/maps");
    make_dir("data/maps/map0");
    make_dir("data/maps/map1");
    make_dir("data/art");
    make_dir("data/art/tile");
    make_dir("data/art/facade");
    make_dir("data/art/portal");

    /* 1. Name tables */
    const char tilename_mes[] =
        "{0}{drt0}\n"
        "{1}{grass}\n"
        "{2}{dirt}\n";
    write_file("data/art/tile/tilename.mes", tilename_mes, strlen(tilename_mes));

    const char facadename_mes[] =
        "{0}{facade0}\n";
    write_file("data/art/facade/facadename.mes", facadename_mes, strlen(facadename_mes));

    const char portal_mes[] =
        "{1001}{door_oak01.art}\n";
    write_file("data/art/portal/portal.mes", portal_mes, strlen(portal_mes));

    /* 2. Synthetic ART files */
    size_t art_len = 0;
    uint8_t *tile_art = arc_art_synth(1, 80, 40, &art_len);
    EXPECT(tile_art != NULL);
    write_file("data/art/tile/drt0bse0a.art", tile_art, art_len);
    write_file("data/art/facade/facade0.art", tile_art, art_len);
    /* Only write fallback door_oakD1.art (primary door_oak01.art intentionally missing) */
    write_file("data/art/portal/door_oakD1.art", tile_art, art_len);
    free(tile_art);

    /* 3. map0: dimensions 64x64, all tiles mapped to valid drt0bse0a.art */
    {
        buf x = {0};
        bu32(&x, 3); bu32(&x, 0); bu64(&x, 64); bu64(&x, 64);
        write_file("data/maps/map0/map.prp", x.b, x.n);
        free(x.b);
    }
    {
        buf x = {0};
        bu64(&x, 0x3F99999Au); bu64(&x, 1); bu64(&x, 1); bu64(&x, 0); bzeros(&x, 2);
        write_file("data/maps/map0/terrain.tdf", x.b, x.n);
        free(x.b);
    }
    {
        /* Valid sector with 2 lights and 4096 tile words of valid drt0 base tile (0x000001C0u) */
        buf x = {0};
        bu32(&x, 2); /* 2 lights */
        /* Light 1 */
        bu64(&x, -1);
        bu64(&x, ((uint64_t)32 << 32) | 32); /* tile (32, 32) */
        bu32(&x, 0); bu32(&x, 0);
        bu32(&x, 0);
        bu32(&x, 0x90000001u);
        bu8(&x, 255); bu8(&x, 200); bu8(&x, 200); bu8(&x, 0);
        bu32(&x, 0xFFFFFFFFu);
        bu32(&x, 0); bu32(&x, 0);
        /* Light 2 */
        bu64(&x, -1);
        bu64(&x, ((uint64_t)33 << 32) | 33); /* tile (33, 33) */
        bu32(&x, 0); bu32(&x, 0);
        bu32(&x, 0);
        bu32(&x, 0x90000002u);
        bu8(&x, 255); bu8(&x, 200); bu8(&x, 200); bu8(&x, 0);
        bu32(&x, 0xFFFFFFFFu);
        bu32(&x, 0); bu32(&x, 0);
        for (int i = 0; i < 4096; i++) {
            bu32(&x, 0x000001C0u);
        }
        bu32(&x, 1); bu32(&x, 0x00AA0000u);
        /* 1 object: damaged oak door (portal fallback chain) */
        put_instance(&x, 3 /* portal */, (3u << 28) | 0x200u /* damaged portal */, 0 /* flags */);
        bu32(&x, 1); /* declared object count at end of .sec */
        write_file("data/maps/map0/0.sec", x.b, x.n);
        free(x.b);
    }

    /* 4. map1: dimensions 64x64, tiles contain unmapped IDs to trigger fallbacks */
    {
        buf x = {0};
        bu32(&x, 3); bu32(&x, 0); bu64(&x, 64); bu64(&x, 64);
        write_file("data/maps/map1/map.prp", x.b, x.n);
        free(x.b);
    }
    {
        buf x = {0};
        bu64(&x, 0x3F99999Au); bu64(&x, 1); bu64(&x, 1); bu64(&x, 0); bzeros(&x, 2);
        write_file("data/maps/map1/terrain.tdf", x.b, x.n);
        free(x.b);
    }
    {
        /* Sector with unmapped tile words (num1=50, not in tilename.mes) */
        buf x = {0};
        bu32(&x, 0);
        for (int i = 0; i < 4096; i++) {
            bu32(&x, 0x0C8001C0u); /* num1 = 50 */
        }
        bu32(&x, 1); bu32(&x, 0x00AA0000u); bu32(&x, 0);
        write_file("data/maps/map1/0.sec", x.b, x.n);
        free(x.b);
    }

    /* ---- A. Test single render on map0 (0 fallbacks, deterministic checksum) ---- */
    char cmd[2048];
    int code = 0;
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0", tool, scratch);
    char *out1 = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out1 != NULL);
    EXPECT(strstr(out1, "render: map_index=0 dims=960x600") != NULL);
    EXPECT(strstr(out1, "tiles_culled=") != NULL);
    EXPECT(strstr(out1, "fallback_draws=0") != NULL);
    EXPECT(strstr(out1, "distinct_arts=1") != NULL);
    EXPECT(strstr(out1, "checksum=0x") != NULL);

    /* Second run must produce byte-identical checksum */
    char *out2 = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out2 != NULL);
    EXPECT(strcmp(out1, out2) == 0);

    /* Extract checksum string to ensure it's non-zero */
    char *cs_pos = strstr(out1, "checksum=0x");
    EXPECT(cs_pos != NULL);
    if (cs_pos) {
        EXPECT(strcmp(cs_pos, "checksum=0x0000000000000000\n") != 0);
    }
    free(out1);
    free(out2);

    /* Test direct in-process render on map0 (has 2 lights) asserting fallback_draws==0
     * and no fallback pixels appear. */
    char err[256];
    arc_vfs *v = arc_vfs_open(scratch, err, sizeof err);
    EXPECT(v != NULL);
    if (v) {
        arc_map_source ms = arc_map_source_vfs(v);
        EXPECT(ms.read != NULL);
        arc_map_loader *loader = arc_map_loader_new(ms, 32 * 1024 * 1024);
        EXPECT(loader != NULL);
        EXPECT(arc_map_loader_open(loader, "maps\\map0") == 0);
        arc_artres *artres = arc_artres_new(ms, 32 * 1024 * 1024, 0);
        EXPECT(artres != NULL);

        arc_real_map_scene rms;
        EXPECT(arc_real_map_scene_init(&rms, loader, ms, artres, 320, 240, 32, 32) == 0);
        uint32_t *px = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
        EXPECT(px != NULL);
        arc_surface surf;
        arc_surface_init(&surf, px, 320, 240);
        EXPECT(arc_real_map_scene_render(&rms, &surf) == 0);

        arc_scene_stats st;
        arc_real_map_scene_get_stats(&rms, &st);
        EXPECT(st.fallback_draws == 0);

        /* Assert no object fallback color pixels appeared */
        for (size_t i = 0; i < 320 * 240; i++) {
            uint32_t c = px[i];
            for (uint32_t k = 0; k < 8; k++) {
                uint32_t obj_col = ARC_SCENE_FALLBACK_OBJ_COLOR ^ (k * 0x0004080Cu);
                EXPECT(c != obj_col);
            }
        }
        arc_real_map_scene_destroy(&rms);

        /* Test in-process render with objects on map0 (B-100 Bug 1):
         * Only fallback door_oakD1.art exists in data/art/portal; primary door_oak01.art is missing.
         * Verifies real_map_resolve_art uses real_map_exists_cb backed by map source to find
         * the fallback door_oakD1.art and renders the sprite with 0 fallbacks (not a fallback swatch). */
        arc_real_map_scene rms_obj;
        EXPECT(arc_real_map_scene_init_ex(&rms_obj, loader, ms, artres, 320, 240, 32, 32, 1) == 0);
        memset(px, 0, 320 * 240 * sizeof(uint32_t));
        EXPECT(arc_real_map_scene_render(&rms_obj, &surf) == 0);
        arc_scene_stats st_obj;
        arc_real_map_scene_get_stats(&rms_obj, &st_obj);
        EXPECT(st_obj.objects_drawn == 1);
        EXPECT(st_obj.obj_sprites_drawn == 1);
        EXPECT(st_obj.object_fallbacks == 0);
        EXPECT(st_obj.object_fallbacks_parse == 0);
        EXPECT(st_obj.fallback_draws == 0);

        for (size_t i = 0; i < 320 * 240; i++) {
            uint32_t c = px[i];
            for (uint32_t k = 0; k < 8; k++) {
                uint32_t obj_col = ARC_SCENE_FALLBACK_OBJ_COLOR ^ (k * 0x0004080Cu);
                EXPECT(c != obj_col);
            }
        }
        arc_real_map_scene_destroy(&rms_obj);

        free(px);
        arc_artres_free(artres);
        arc_map_loader_free(loader);
        arc_map_source_vfs_free(&ms);
        arc_vfs_close(v);
    }

    /* ---- B. Test render with --size and --out PNG ---- */
    char png_path[1024];
    snprintf(png_path, sizeof png_path, "%s/rendered.png", scratch);
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --size 320x240 --out \"%s\"",
             tool, scratch, png_path);
    char *out_png = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_png != NULL);
    EXPECT(strstr(out_png, "dims=320x240") != NULL);
    free(out_png);

    /* Verify PNG file was written and is non-empty */
    FILE *pf = fopen(png_path, "rb");
    EXPECT(pf != NULL);
    if (pf) {
        fseek(pf, 0, SEEK_END);
        long psz = ftell(pf);
        EXPECT(psz > 100);
        fclose(pf);
    }

    /* PNG write failure on unwritable path */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --size 320x240 --out \"%s/nonexistent_dir_fail/out.png\"",
             tool, scratch, scratch);
    char *out_png_fail = run_capture(cmd, &code);
    EXPECT(code != 0);
    EXPECT(out_png_fail != NULL);
    EXPECT(strstr(out_png_fail, "failed to write PNG") != NULL);
    free(out_png_fail);

    /* ---- C. Test single render on map1 (unmapped tiles -> fallback_draws > 0) ---- */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 1", tool, scratch);
    char *out_map1 = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_map1 != NULL);
    EXPECT(strstr(out_map1, "render: map_index=1") != NULL);
    EXPECT(strstr(out_map1, "fallback_draws=0") == NULL); /* Must have fallbacks */
    free(out_map1);

    /* ---- D. Test census render ---- */
    snprintf(cmd, sizeof cmd, "\"%s\" census render \"%s\"", tool, scratch);
    char *out_census = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_census != NULL);
    EXPECT(strstr(out_census, "census render: map_index=0") != NULL);
    EXPECT(strstr(out_census, "census render: map_index=1") != NULL);
    EXPECT(strstr(out_census, "tiles_culled=") != NULL);
    EXPECT(strstr(out_census, "distinct_overflow=0") != NULL);
    EXPECT(strstr(out_census, "census render totals: maps_rendered=2") != NULL);
    EXPECT(strstr(out_census, "sum_tiles_culled=") != NULL);
    EXPECT(strstr(out_census, "sum_distinct_overflow=0") != NULL);
    EXPECT(strstr(out_census, "maps_blank=") != NULL);
    EXPECT(strstr(out_census, "maps_with_fallbacks=1") != NULL);
    free(out_census);

    /* ---- D2. Test render and census render with --objects ---- */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --objects", tool, scratch);
    char *out_obj = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_obj != NULL);
    EXPECT(strstr(out_obj, "objects_drawn=1") != NULL);
    EXPECT(strstr(out_obj, "objects_culled=0") != NULL);
    EXPECT(strstr(out_obj, "objects_skipped=0") != NULL);
    EXPECT(strstr(out_obj, "object_fallbacks=0") != NULL);
    EXPECT(strstr(out_obj, "object_fallbacks_parse=0") != NULL);
    EXPECT(strstr(out_obj, "objects_overflow=0") != NULL);
    EXPECT(strstr(out_obj, "objects_field_error=0") != NULL);
    EXPECT(strstr(out_obj, "fallback_draws=0") != NULL);
    free(out_obj);

    snprintf(cmd, sizeof cmd, "\"%s\" census render \"%s\" --objects", tool, scratch);
    char *out_census_obj = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_census_obj != NULL);
    EXPECT(strstr(out_census_obj, "sum_objects_drawn=1") != NULL);
    EXPECT(strstr(out_census_obj, "sum_objects_culled=0") != NULL);
    EXPECT(strstr(out_census_obj, "sum_objects_skipped=0") != NULL);
    EXPECT(strstr(out_census_obj, "sum_object_fallbacks=0") != NULL);
    EXPECT(strstr(out_census_obj, "sum_object_fallbacks_parse=0") != NULL);
    EXPECT(strstr(out_census_obj, "sum_objects_overflow=0") != NULL);
    EXPECT(strstr(out_census_obj, "sum_objects_field_error=0") != NULL);
    free(out_census_obj);

    /* ---- E. Error handling ---- */
    /* Out of range map index -> code 1 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 99", tool, scratch);
    char *out_err = run_capture(cmd, &code);
    EXPECT(code != 0);
    free(out_err);

    /* Non-numeric map index -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index abc", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --map-index") != NULL);
    free(out_err);

    /* Negative map index -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index -1", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --map-index") != NULL);
    free(out_err);

    /* Trailing junk on map index -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0junk", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --map-index") != NULL);
    free(out_err);

    /* Overflow on map index -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 999999999999999999999999999999", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --map-index") != NULL);
    free(out_err);

    /* Trailing junk on --center -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --center 10,20junk", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --center") != NULL);
    free(out_err);

    /* Negative coordinate on --center -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --center -1,20", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --center") != NULL);
    free(out_err);

    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --center 10,-5", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --center") != NULL);
    free(out_err);

    /* Trailing junk on --size -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --size 320x240junk", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --size") != NULL);
    free(out_err);

    /* Zero dimension on --size -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --size 0x240", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --size") != NULL);
    free(out_err);

    /* Negative dimension on --size -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --size -100x100", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --size") != NULL);
    free(out_err);

    /* Dimension > 8192 on --size -> code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --size 9000x240", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    EXPECT(strstr(out_err, "invalid --size") != NULL);
    free(out_err);

    /* Valid non-negative --center works */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --center 10,10", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(strstr(out_err, "render: map_index=0") != NULL);
    free(out_err);

    /* Missing --map-index -> usage code 2 */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\"", tool, scratch);
    out_err = run_capture(cmd, &code);
    EXPECT(code == 2);
    free(out_err);
}

/* ---- 5. Acceptance tests for B-100 fix3 (Items 1, 4, 5) ----------------- */
static void test_b100_fix3_regressions(const char *tool, const char *scratch)
{
    char fix3_scratch[1024];
    snprintf(fix3_scratch, sizeof fix3_scratch, "%s/fix3_scratch", scratch);
    mkdir(fix3_scratch, 0755);
    const char *orig_scratch = g_scratch;
    g_scratch = fix3_scratch;

    make_dir("data");
    make_dir("data/maps");
    make_dir("data/maps/map0");
    make_dir("data/art");
    make_dir("data/art/tile");
    make_dir("data/art/facade");
    make_dir("data/art/critter");
    make_dir("data/art/critter/HMM");
    make_dir("data/proto");

    /* Tile and facade tables */
    const char tilename_mes[] = "{0}{drt0}\n";
    write_file("data/art/tile/tilename.mes", tilename_mes, strlen(tilename_mes));

    const char facadename_mes[] = "{0}{facade0}\n";
    write_file("data/art/facade/facadename.mes", facadename_mes, strlen(facadename_mes));

    /* Tile art (1 frame, 80x40) */
    size_t tile_len = 0;
    uint8_t *tile_art = arc_art_synth(1, 80, 40, &tile_len);
    EXPECT(tile_art != NULL);
    write_file("data/art/tile/drt0bse0a.art", tile_art, tile_len);
    free(tile_art);

    /* Multi-direction critter art: 8 directions (8 frames, 8x8), frame_count=1 per direction */
    size_t crit_len = 0;
    uint8_t *crit_art = arc_art_synth(8, 8, 8, &crit_len);
    EXPECT(crit_art != NULL);
    /* Clear ART_FLAG_STATIC so rotations=8 is derived for critter art */
    crit_art[0] = 0; crit_art[1] = 0; crit_art[2] = 0; crit_art[3] = 0;
    /* Set frame_count = 1 on disk (8 directions * 1 frame = 8 frames) */
    crit_art[0x20] = 1; crit_art[0x21] = 0; crit_art[0x22] = 0; crit_art[0x23] = 0;
    write_file("data/art/critter/HMM/HMMUWXAa.art", crit_art, crit_len);
    free(crit_art);

    /* Corrupt prototype file (4 zero bytes -> ARC_FMT_EBADHEADER) */
    uint8_t corrupt_proto[4] = { 0, 0, 0, 0 };
    write_file("data/proto/000100 - Corrupt.pro", corrupt_proto, sizeof(corrupt_proto));

    /* Map files */
    {
        buf prp = {0};
        bu32(&prp, 3); bu32(&prp, 0); bu64(&prp, 64); bu64(&prp, 64);
        write_file("data/maps/map0/map.prp", prp.b, prp.n);
        free(prp.b);
    }
    {
        buf tdf = {0};
        bu64(&tdf, 0x3F99999Au); bu64(&tdf, 1); bu64(&tdf, 1); bu64(&tdf, 0); bzeros(&tdf, 2);
        write_file("data/maps/map0/terrain.tdf", tdf.b, tdf.n);
        free(tdf.b);
    }
    {
        buf sec = {0};
        bu32(&sec, 0); /* 0 lights */
        for (int i = 0; i < 4096; i++) { bu32(&sec, 0x000001C0u); }
        bu32(&sec, 1); bu32(&sec, 0x00AA0000u);

        /* 1. Item 1: Nibble-0 aid that resolves through critter fallback with rotation 5.
         *    aid: type 0 (tile), gender 1 (male), rotation 5 -> 0x08002800u.
         *    Resolves to art\critter\HMM\HMMUWXAa.art with rotation 5. */
        put_instance_ex(&sec, ARC_OBJ_TYPE_SCENERY, 1, (0u << 28) | (1u << 27) | (5u << 11),
                        1, 32, 32, 1, 0, 1);

        /* 2. Item 4: Object with no inline AID referencing corrupt proto 100.
         *    Injected proto resolve failure must cause field error and skip the object. */
        put_instance_ex(&sec, ARC_OBJ_TYPE_SCENERY, 0, 0,
                        1, 32, 32, 1, 0, 100);

        /* 3. Item 5: Not-drawn object in margin (tx=10, ty=10).
         *    Camera strict window is [16, 48) x [16, 48).
         *    10 is in margin [0, 64), outside strict window -> must NOT count in objects_skipped. */
        put_instance_ex(&sec, ARC_OBJ_TYPE_SCENERY, 1, (4u << 28) | 1u,
                        1, 10, 10, 1, ARC_OBJ_FLAG_OFF, 1);

        /* 4. Item 5: Not-drawn object in strict window (tx=25, ty=25).
         *    25 is in [16, 48) -> MUST count in objects_skipped. */
        put_instance_ex(&sec, ARC_OBJ_TYPE_SCENERY, 1, (4u << 28) | 1u,
                        1, 25, 25, 1, ARC_OBJ_FLAG_OFF, 1);

        bu32(&sec, 4); /* declared object count */
        write_file("data/maps/map0/0.sec", sec.b, sec.n);
        free(sec.b);
    }

    /* Verify in-process render */
    char err[256];
    arc_vfs *v = arc_vfs_open(fix3_scratch, err, sizeof err);
    EXPECT(v != NULL);
    if (v) {
        arc_map_source ms = arc_map_source_vfs(v);
        arc_map_loader *loader = arc_map_loader_new(ms, 32 * 1024 * 1024);
        EXPECT(loader != NULL);
        EXPECT(arc_map_loader_open(loader, "maps\\map0") == 0);
        arc_artres *artres = arc_artres_new(ms, 32 * 1024 * 1024, 0);
        EXPECT(artres != NULL);

        arc_real_map_scene rms;
        EXPECT(arc_real_map_scene_init_ex(&rms, loader, ms, artres, 320, 240, 32, 32, 1) == 0);
        uint32_t *px = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
        EXPECT(px != NULL);
        arc_surface surf;
        arc_surface_init(&surf, px, 320, 240);
        EXPECT(arc_real_map_scene_render(&rms, &surf) == 0);

        arc_scene_stats st;
        arc_real_map_scene_get_stats(&rms, &st);

        /* Item 4: Injected proto resolve failure increments objects_field_error and skips object */
        EXPECT(st.objects_field_error == 1);

        /* Item 5: Exactly 1 skipped object (window object counted, margin object ignored) */
        EXPECT(st.objects_skipped == 1);

        /* Repeated frames and camera motion within a sector must not reparse
         * or multiply its errors; newly strict-window skips count once. */
        EXPECT(arc_real_map_scene_render(&rms, &surf) == 0);
        arc_scene_stats repeated;
        arc_real_map_scene_get_stats(&rms, &repeated);
        EXPECT(repeated.objects_field_error == 1 && repeated.objects_skipped == 1);
        EXPECT(rms.prov.view(rms.prov.ctx, 0, 0, 16, 16) == 0);
        EXPECT(rms.adapter.objects_field_error == 1 && rms.adapter.objects_skipped == 2);
        EXPECT(rms.prov.view(rms.prov.ctx, 16, 16, 32, 32) == 0);
        EXPECT(rms.adapter.objects_field_error == 1 && rms.adapter.objects_skipped == 2);

        /* Item 1: Exactly 1 object drawn (Object 1) */
        EXPECT(st.objects_drawn == 1);

        /* Item 1: Assert direction 5 was drawn (pixel 0xFF0F0A05u from blob 5), not direction 0 */
        int found_dir5 = 0;
        int found_dir0 = 0;
        for (size_t i = 0; i < 320 * 240; i++) {
            if (px[i] == 0xFF0F0A05u) { found_dir5 = 1; }
            if (px[i] == 0xFF000000u) { found_dir0 = 1; }
        }
        EXPECT(found_dir5 == 1);
        EXPECT(found_dir0 == 0);

        free(px);
        arc_real_map_scene_destroy(&rms);
        arc_artres_free(artres);
        arc_map_loader_free(loader);
        arc_map_source_vfs_free(&ms);
        arc_vfs_close(v);
    }

    /* CLI tests on fix3_scratch */
    char cmd[2048];
    int code = 0;

    /* render --objects */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --size 320x240 --objects", tool, fix3_scratch);
    char *out_render = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_render != NULL);
    EXPECT(strstr(out_render, "objects_drawn=1") != NULL);
    EXPECT(strstr(out_render, "objects_skipped=1") != NULL);
    EXPECT(strstr(out_render, "objects_field_error=1") != NULL);
    free(out_render);

    /* census render --objects */
    snprintf(cmd, sizeof cmd, "\"%s\" census render \"%s\" --objects", tool, fix3_scratch);
    char *out_census = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_census != NULL);
    EXPECT(strstr(out_census, "sum_objects_drawn=1") != NULL);
    EXPECT(strstr(out_census, "sum_objects_skipped=2") != NULL);
    EXPECT(strstr(out_census, "sum_objects_field_error=1") != NULL);
    free(out_census);

    /* census objart */
    snprintf(cmd, sizeof cmd, "\"%s\" census objart \"%s\"", tool, fix3_scratch);
    char *out_objart = run_capture(cmd, &code);
    EXPECT(code == 0);
    EXPECT(out_objart != NULL);
    EXPECT(strstr(out_objart, "field_errors=1") != NULL);
    free(out_objart);

    g_scratch = orig_scratch;
}

static int test_path_eq_ci(const char *a, const char *b)
{
    if (!a || !b) {
        return 0;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void write_synth_critter_art(const char *rel_path, uint32_t frame_count)
{
    size_t len = 0;
    uint8_t *art = arc_art_synth(8u * frame_count, 8, 8, &len);
    EXPECT(art != NULL);
    if (!art) {
        return;
    }
    art[0] = 0;
    art[1] = 0;
    art[2] = 0;
    art[3] = 0;
    art[0x20] = (uint8_t)frame_count;
    art[0x21] = 0;
    art[0x22] = 0;
    art[0x23] = 0;
    write_file(rel_path, art, len);
    free(art);
}

static void test_player_walk_art_fallback(const char *scratch)
{
    char pw_scratch[1024];
    snprintf(pw_scratch, sizeof pw_scratch, "%s/player_walk_fb", scratch);
    mkdir(pw_scratch, 0755);
    const char *orig_scratch = g_scratch;
    g_scratch = pw_scratch;

    make_dir("data");
    make_dir("data/maps");
    make_dir("data/maps/map0");
    make_dir("data/art");
    make_dir("data/art/tile");
    make_dir("data/art/facade");
    make_dir("data/art/critter");
    make_dir("data/art/critter/HMM");
    make_dir("data/art/critter/HMF");

    const char tilename_mes[] = "{0}{drt0}\n";
    write_file("data/art/tile/tilename.mes", tilename_mes, strlen(tilename_mes));

    const char facadename_mes[] = "{0}{facade0}\n";
    write_file("data/art/facade/facadename.mes", facadename_mes, strlen(facadename_mes));

    size_t tile_len = 0;
    uint8_t *tile_art = arc_art_synth(1, 80, 40, &tile_len);
    EXPECT(tile_art != NULL);
    if (tile_art) {
        write_file("data/art/tile/drt0bse0a.art", tile_art, tile_len);
        free(tile_art);
    }

    {
        buf prp = {0};
        bu32(&prp, 3); bu32(&prp, 0); bu64(&prp, 64); bu64(&prp, 64);
        write_file("data/maps/map0/map.prp", prp.b, prp.n);
        free(prp.b);
    }
    {
        buf tdf = {0};
        bu64(&tdf, 0x3F99999Au); bu64(&tdf, 1); bu64(&tdf, 1); bu64(&tdf, 0); bzeros(&tdf, 2);
        write_file("data/maps/map0/terrain.tdf", tdf.b, tdf.n);
        free(tdf.b);
    }
    {
        buf sec = {0};
        bu32(&sec, 0); /* 0 lights */
        for (int i = 0; i < 4096; i++) { bu32(&sec, 0x000001C0u); }
        bu32(&sec, 1); bu32(&sec, 0x00AA0000u);
        bu32(&sec, 0); /* 0 objects */
        write_file("data/maps/map0/0.sec", sec.b, sec.n);
        free(sec.b);
    }

    /* Strictly synthetic critter ARTs (intentionally no HMMV1XBb.art) */
    write_synth_critter_art("data/art/critter/HMM/HMMV1XBa.art", 1u);
    write_synth_critter_art("data/art/critter/HMM/HMMV1XAb.art", 4u);
    write_synth_critter_art("data/art/critter/HMF/HMFV1XAg.art", 4u);

    char err[256];
    arc_vfs *v = arc_vfs_open(pw_scratch, err, sizeof err);
    EXPECT(v != NULL);
    if (v) {
        arc_map_source ms = arc_map_source_vfs(v);
        arc_map_loader *loader = arc_map_loader_new(ms, 32 * 1024 * 1024);
        EXPECT(loader != NULL);
        EXPECT(arc_map_loader_open(loader, "maps\\map0") == 0);
        arc_artres *artres = arc_artres_new(ms, 32 * 1024 * 1024, 0);
        EXPECT(artres != NULL);

        arc_real_map_scene rms;
        EXPECT(arc_real_map_scene_init_ex(&rms, loader, ms, artres, 320, 240, 32, 32, 1) == 0);

        char path[ARC_SCENE_PATH_MAX];
        uint32_t frame = 0, rot = 0;
        int rc = -1;

        /* a) Walk fallback from missing HMMV1XBb.art -> HMMV1XAb.art */
        rms.p1_base_aid = 0x28102001u;
        rms.p1_rot = 5u;
        rms.p1_anim = 1u;
        rms.p1_frame = 3u;
        rc = rms.prov.resolve_art(rms.prov.ctx, ARC_SCENE_ART_PLAYER, 1u,
                                  path, sizeof path, &frame, &rot);
        EXPECT(rc == 0);
        EXPECT(test_path_eq_ci(path, "art\\critter\\HMM\\HMMV1XAb.art"));
        EXPECT(frame == 3u);
        EXPECT(rot == 5u);

        /* b) Idle resolves directly to HMMV1XBa.art */
        rms.p1_base_aid = 0x28102001u;
        rms.p1_rot = 0u;
        rms.p1_anim = 0u;
        rms.p1_frame = 0u;
        rc = rms.prov.resolve_art(rms.prov.ctx, ARC_SCENE_ART_PLAYER, 1u,
                                  path, sizeof path, &frame, &rot);
        EXPECT(rc == 0);
        EXPECT(test_path_eq_ci(path, "art\\critter\\HMM\\HMMV1XBa.art"));
        EXPECT(frame == 0u);
        EXPECT(rot == 0u);

        /* c) Female walk fallback -> HMFV1XAg.art */
        rms.p1_base_aid = 0x20102001u;
        rms.p1_rot = 6u;
        rms.p1_anim = 1u;
        rms.p1_frame = 2u;
        rc = rms.prov.resolve_art(rms.prov.ctx, ARC_SCENE_ART_PLAYER, 1u,
                                  path, sizeof path, &frame, &rot);
        EXPECT(rc == 0);
        EXPECT(test_path_eq_ci(path, "art\\critter\\HMF\\HMFV1XAg.art"));
        EXPECT(frame == 2u);
        EXPECT(rot == 6u);

        /* d) Missing race/gender walk fallback -> HMMV1XAb.art */
        rms.p1_base_aid = 0x2B102001u;
        rms.p1_rot = 7u;
        rms.p1_anim = 1u;
        rms.p1_frame = 2u;
        rc = rms.prov.resolve_art(rms.prov.ctx, ARC_SCENE_ART_PLAYER, 1u,
                                  path, sizeof path, &frame, &rot);
        EXPECT(rc == 0);
        EXPECT(test_path_eq_ci(path, "art\\critter\\HMM\\HMMV1XAb.art"));
        EXPECT(frame == 2u);
        EXPECT(rot == 7u);

        /* Render one frame with draw_markers enabled */
        rms.scene.draw_markers = 1;
        uint32_t *px = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
        EXPECT(px != NULL);
        if (px) {
            arc_surface surf;
            arc_surface_init(&surf, px, 320, 240);
            rc = arc_real_map_scene_render(&rms, &surf);
            EXPECT(rc == 0);
            free(px);
        }

        arc_real_map_scene_destroy(&rms);
        arc_artres_free(artres);
        arc_map_loader_free(loader);
        arc_map_source_vfs_free(&ms);
        arc_vfs_close(v);
    }

    g_scratch = orig_scratch;
}

static void test_locomotion_step_ms_1to1(void)
{
    arc_art art;
    arc_art_frame frames[80];
    memset(&art, 0, sizeof art);
    memset(frames, 0, sizeof frames);
    art.hdr.flags = ARC_ART_FLAG_CRITTER;
    art.hdr.rotations = 8u;
    art.hdr.frame_count = 10u;
    art.hdr.frames = 80u;

    /* HMM walk: 17 fps, 10f -> 588ms cycle; dir 1 total=60 => NE~549ms; dir 0 total_dy=-30 => N=784ms */
    art.hdr.frame_rate = 17u;
    for (uint32_t f = 0u; f < 10u; f++) {
        frames[1u * 10u + f].delta_x = 6;
        frames[0u * 10u + f].delta_y = -3;
    }
    uint32_t hmm_ne = arc_art_locomotion_step_ms(&art, frames, 80u, 1u, -1, 0, 1u);
    uint32_t hmm_n  = arc_art_locomotion_step_ms(&art, frames, 80u, 0u, -1, -1, 1u);
    EXPECT(hmm_ne >= 540u && hmm_ne <= 560u);
    EXPECT(hmm_n  >= 770u && hmm_n  <= 800u);

    /* HMM run: 20 fps, 10f -> 500ms cycle; dir 1 total=170 => NE~165ms; dir 0 total_dy=-85 => N~235ms */
    memset(frames, 0, sizeof frames);
    art.hdr.frame_rate = 20u;
    for (uint32_t f = 0u; f < 10u; f++) {
        frames[1u * 10u + f].delta_x = 17;
        frames[0u * 10u + f].delta_y = (f & 1u) ? -9 : -8;
    }
    uint32_t run_ne = arc_art_locomotion_step_ms(&art, frames, 80u, 1u, -1, 0, 6u);
    uint32_t run_n  = arc_art_locomotion_step_ms(&art, frames, 80u, 0u, -1, -1, 6u);
    EXPECT(run_ne >= 160u && run_ne <= 175u);
    EXPECT(run_n  >= 230u && run_n  <= 245u);

    /* DFM walk: 17 fps, 10f, total=40 => NE~824ms, N~1176ms */
    memset(frames, 0, sizeof frames);
    art.hdr.frame_rate = 17u;
    for (uint32_t f = 0u; f < 10u; f++) {
        frames[1u * 10u + f].delta_x = 4;
        frames[0u * 10u + f].delta_y = -2;
    }
    uint32_t dfm_ne = arc_art_locomotion_step_ms(&art, frames, 80u, 1u, -1, 0, 1u);
    uint32_t dfm_n  = arc_art_locomotion_step_ms(&art, frames, 80u, 0u, -1, -1, 1u);
    EXPECT(dfm_ne >= 810u && dfm_ne <= 840u);
    EXPECT(dfm_n  >= 1160u && dfm_n <= 1195u);

    /* HGM walk: 17 fps, 10f, total=80 => NE~412ms, N~588ms */
    memset(frames, 0, sizeof frames);
    for (uint32_t f = 0u; f < 10u; f++) {
        frames[1u * 10u + f].delta_x = 8;
        frames[0u * 10u + f].delta_y = -4;
    }
    uint32_t hgm_ne = arc_art_locomotion_step_ms(&art, frames, 80u, 1u, -1, 0, 1u);
    uint32_t hgm_n  = arc_art_locomotion_step_ms(&art, frames, 80u, 0u, -1, -1, 1u);
    EXPECT(hgm_ne >= 405u && hgm_ne <= 420u);
    EXPECT(hgm_n  >= 575u && hgm_n <= 600u);

    /* Fallback without ART stays in [80, 1500] ms */
    uint32_t fb_walk = arc_art_locomotion_step_ms(NULL, NULL, 0u, 1u, -1, 0, 1u);
    uint32_t fb_run  = arc_art_locomotion_step_ms(NULL, NULL, 0u, 1u, -1, 0, 6u);
    EXPECT(fb_walk >= 80u && fb_walk <= 1500u);
    EXPECT(fb_run  >= 80u && fb_run  <= 1500u && fb_run < fb_walk);
}

static void test_scenery_auto_animate(void)
{
    size_t art_len = 0u;
    uint8_t *art = arc_art_synth(4u, 24u, 24u, &art_len);
    EXPECT(art != NULL);
    if (!art) return;

    mem_art_source src = { art, art_len };
    arc_map_source ms = { &src, test_obj_art_read, NULL, NULL, NULL };
    arc_artres *ar = arc_artres_new(ms, 64u * 1024u * 1024u, 0);
    EXPECT(ar != NULL);

    test_obj_scene_ctx octx;
    memset(&octx, 0, sizeof octx);
    octx.objs[0] = (arc_scene_obj){ 1, 1, 0, 0, (4u << 28) | 1u, 3u, 0u, 0u, 0u };
    octx.obj_count = 1u;

    arc_scene sc;
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx = &octx;
    cfg.prov.map_w = 64;
    cfg.prov.map_h = 64;
    cfg.prov.tile = blank_tile_cb;
    cfg.prov.object_count = test_obj_count_cb;
    cfg.prov.object_at = test_obj_at_cb;
    cfg.prov.resolve_art = test_obj_art_resolver;
    cfg.artres = ar;
    cfg.proj.iso_mode = 1;
    cfg.proj.tile_w_px = 80;
    cfg.proj.tile_h_px = 40;
    cfg.proj.origin_x_px = 160;
    cfg.proj.origin_y_px = 100;
    cfg.view_w = 4;
    cfg.view_h = 4;
    cfg.p1x = 1;
    cfg.p1y = 1;

    uint32_t *px0 = (uint32_t *)malloc(320u * 200u * sizeof(uint32_t));
    uint32_t *px1 = (uint32_t *)malloc(320u * 200u * sizeof(uint32_t));
    EXPECT(px0 != NULL && px1 != NULL);
    if (px0 && px1) {
        arc_surface s0, s1;
        arc_surface_init(&s0, px0, 320, 200);
        arc_surface_init(&s1, px1, 320, 200);
        EXPECT(arc_scene_init(&sc, &cfg) == 0);

        arc_scene_set_anim_time_ms(&sc, 0u);
        EXPECT(arc_scene_render_frame(&sc, &s0) == 0);
        arc_scene_set_anim_time_ms(&sc, 100u);
        EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
        EXPECT(memcmp(px0, px1, 320u * 200u * sizeof(uint32_t)) != 0);

        /* Static frame 0 stays frozen even when anim_time_ms == 0 */
        arc_scene_set_anim_time_ms(&sc, 0u);
        EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
        EXPECT(memcmp(px0, px1, 320u * 200u * sizeof(uint32_t)) == 0);

        /* NO_AUTO_ANIMATE-set EyeCandy (type 14, scenery_flags=1) does NOT auto-loop */
        octx.objs[0].art_id = (14u << 28) | 1u;
        octx.objs[0].scenery_flags = 1u;
        arc_scene_set_anim_time_ms(&sc, 100u);
        EXPECT(arc_scene_render_frame(&sc, &s0) == 0);
        arc_scene_set_anim_time_ms(&sc, 300u);
        EXPECT(arc_scene_render_frame(&sc, &s1) == 0);
        EXPECT(memcmp(px0, px1, 320u * 200u * sizeof(uint32_t)) == 0);
    }
    free(px0);
    free(px1);
    arc_artres_free(ar);
    free(art);
}

static void test_all_races_all_anims_resolution(const char *scratch)
{
    char ar_scratch[1024];
    snprintf(ar_scratch, sizeof ar_scratch, "%s/all_races_res", scratch);
    mkdir(ar_scratch, 0755);
    const char *orig_scratch = g_scratch;
    g_scratch = ar_scratch;

    make_dir("data");
    make_dir("data/maps");
    make_dir("data/maps/map0");
    make_dir("data/art");
    make_dir("data/art/tile");
    make_dir("data/art/facade");
    make_dir("data/art/critter");

    static const char * const k_races[] = { "HMM", "HMF", "DFM", "GHM", "HGM", "EFM" };
    static const char k_anims[] = { 'a', 'b', 'd', 'f', 'g', 'h', 'j', 'k', 'm', 'n', 'o', 'u' };
    for (size_t ri = 0u; ri < sizeof k_races / sizeof k_races[0]; ri++) {
        char dpath[128];
        snprintf(dpath, sizeof dpath, "data/art/critter/%s", k_races[ri]);
        make_dir(dpath);
        for (size_t ai = 0u; ai < sizeof k_anims; ai++) {
            char apath[192];
            snprintf(apath, sizeof apath, "data/art/critter/%s/%sV1XA%c.art",
                     k_races[ri], k_races[ri], k_anims[ai]);
            write_synth_critter_art(apath, 4u);
            if (k_anims[ai] == 'a' || k_anims[ai] == 'u' || k_anims[ai] == 'n') {
                snprintf(apath, sizeof apath, "data/art/critter/%s/%sV1XB%c.art",
                         k_races[ri], k_races[ri], k_anims[ai]);
                write_synth_critter_art(apath, 4u);
            }
        }
    }

    const char tilename_mes[] = "{0}{drt0}\n";
    write_file("data/art/tile/tilename.mes", tilename_mes, strlen(tilename_mes));
    const char facadename_mes[] = "{0}{facade0}\n";
    write_file("data/art/facade/facadename.mes", facadename_mes, strlen(facadename_mes));
    size_t tile_len = 0u;
    uint8_t *tile_art = arc_art_synth(1u, 80u, 40u, &tile_len);
    EXPECT(tile_art != NULL);
    if (tile_art) {
        write_file("data/art/tile/drt0bse0a.art", tile_art, tile_len);
        free(tile_art);
    }
    {
        buf prp = {0};
        bu32(&prp, 3); bu32(&prp, 0); bu64(&prp, 64); bu64(&prp, 64);
        write_file("data/maps/map0/map.prp", prp.b, prp.n);
        free(prp.b);
    }
    {
        buf tdf = {0};
        bu64(&tdf, 0x3F99999Au); bu64(&tdf, 1); bu64(&tdf, 1); bu64(&tdf, 0); bzeros(&tdf, 2);
        write_file("data/maps/map0/terrain.tdf", tdf.b, tdf.n);
        free(tdf.b);
    }
    {
        buf sec = {0};
        bu32(&sec, 0);
        for (int i = 0; i < 4096; i++) { bu32(&sec, 0x000001C0u); }
        bu32(&sec, 1); bu32(&sec, 0x00AA0000u);
        bu32(&sec, 0);
        write_file("data/maps/map0/0.sec", sec.b, sec.n);
        free(sec.b);
    }

    char err[256];
    arc_vfs *v = arc_vfs_open(ar_scratch, err, sizeof err);
    EXPECT(v != NULL);
    if (v) {
        arc_map_source ms = arc_map_source_vfs(v);
        arc_map_loader *loader = arc_map_loader_new(ms, 32u * 1024u * 1024u);
        arc_artres *artres = arc_artres_new(ms, 32u * 1024u * 1024u, 0);
        arc_real_map_scene rms;
        EXPECT(loader != NULL && artres != NULL);
        EXPECT(loader && arc_map_loader_open(loader, "maps\\map0") == 0);
        EXPECT(arc_real_map_scene_init_ex(&rms, loader, ms, artres, 320, 240, 32, 32, 1) == 0);

        static const uint32_t k_race_bases[] = {
            0x28100000u, /* HMM */
            0x20100000u, /* HMF */
            0x29100000u, /* DFM */
            0x2A100000u, /* GHM */
            0x2B100000u, /* HGM */
            0x2C100000u  /* EFM */
        };
        static const uint8_t k_anim_codes[] = { 0u, 1u, 3u, 5u, 6u, 7u, 9u, 10u, 12u, 13u, 14u, 20u };
        for (size_t ri = 0u; ri < sizeof k_races / sizeof k_races[0]; ri++) {
            for (size_t ai = 0u; ai < sizeof k_anim_codes; ai++) {
                uint8_t anim = k_anim_codes[ai];
                char path[ARC_SCENE_PATH_MAX];
                uint32_t frame = 0u, rot = 0u;
                rms.p1_base_aid = k_race_bases[ri];
                rms.p1_rot = 3u;
                rms.p1_anim = anim;
                rms.p1_frame = 1u;
                rms.p1_use_weapon = 1u;
                rms.p1_weapon = (anim == 20u || anim == 13u) ? 1u : 0u;
                EXPECT(rms.prov.resolve_art(rms.prov.ctx, ARC_SCENE_ART_PLAYER, 1u,
                                            path, sizeof path, &frame, &rot) == 0);
                EXPECT(strstr(path, k_races[ri]) != NULL);
            }
        }

        arc_real_map_scene_destroy(&rms);
        arc_artres_free(artres);
        arc_map_loader_free(loader);
        arc_map_source_vfs_free(&ms);
        arc_vfs_close(v);
    }

    g_scratch = orig_scratch;
}

int main(int argc, char **argv)
{
    test_projection_math();
    test_hflip();
    test_draw_order();
    test_distinct_art_normalization();
    test_culling_and_facade_pin_overflow();
    test_object_sprite_pass();
    test_wall_portal_hotspot();
    test_terrain_fallback_tile();
    test_locomotion_step_ms_1to1();
    test_scenery_auto_animate();

    if (argc == 3) {
        test_synthetic_install_render(argv[1], argv[2]);
        test_b100_fix3_regressions(argv[1], argv[2]);
        test_player_walk_art_fallback(argv[2]);
        test_all_races_all_anims_resolution(argv[2]);
    }

    if (fails) {
        printf("test_map_render: %d FAILED\n", fails);
        return 1;
    }
    printf("test_map_render: OK\n");
    return 0;
}
