/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Headless GPU renderer tests using only synthetic art. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/artsynth.h"
#include "platform/gpu_fx.h"
#include "platform/gpu_sdl.h"
#include "platform/gpu_shader.h"
#include "platform/gpu_upscale.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); ++fails; \
} } while (0)

typedef struct {
    uint8_t *tile, *obj, *player, *stress;
    size_t tile_len, obj_len, player_len, stress_len;
    unsigned batch;
    int water_tiles;
    size_t count;
    arc_scene_obj objects[400];
} fixture;

static int mem_source_read(void *ctx, const char *path, void **data, size_t *size)
{
    const fixture *f = ctx;
    const uint8_t *src = NULL;
    size_t len = 0;
    if (strcmp(path, "art\\tile\\synth_tile.art") == 0 ||
        strcmp(path, "art\\tile\\water0a.art") == 0) {
        src = f->tile; len = f->tile_len;
    } else if (strcmp(path, "art\\scenery\\synth_obj.art") == 0) {
        src = f->obj; len = f->obj_len;
    } else if (strcmp(path, "art\\critter\\synth_player.art") == 0) {
        src = f->player; len = f->player_len;
    } else if (strncmp(path, "art\\stress\\s_", 13) == 0) {
        src = f->stress; len = f->stress_len;
    }
    if (!src) { return -1; }
    *data = malloc(len);
    if (!*data) { return -1; }
    memcpy(*data, src, len);
    *size = len;
    return 0;
}

static uint32_t tile_at(void *ctx, int x, int y)
{
    (void)ctx; (void)x; (void)y;
    return 0;
}

static uint64_t constant_view_gen(void *ctx) { return 42u + (uint64_t)((fixture *)ctx)->water_tiles; }

static size_t object_count(void *ctx) { return ((fixture *)ctx)->count; }
static int object_at(void *ctx, size_t i, arc_scene_obj *out)
{
    fixture *f = ctx;
    if (i >= f->count) { return -1; }
    *out = f->objects[i];
    return 0;
}

static uint32_t roof_at(void *ctx, int x, int y)
{
    (void)ctx;
    return x == 4 && y == 4 ? 0x20000001u : ARC_SCENE_UNMAPPED_ID;
}

static size_t light_count(void *ctx) { (void)ctx; return 1; }
static int light_at(void *ctx, size_t i, arc_scene_light *out)
{
    (void)ctx;
    if (i != 0) { return -1; }
    *out = (arc_scene_light){ .tx = 4, .ty = 4, .r = 255, .g = 180, .b = 100 };
    return 0;
}

static int resolve_art(void *ctx, arc_scene_art_kind kind, uint32_t id,
                       char *path, size_t cap, uint32_t *frame, uint32_t *rot)
{
    if (((fixture *)ctx)->water_tiles && kind == ARC_SCENE_ART_TILE) {
        int n = snprintf(path, cap, "art\\tile\\water0a.art");
        *frame = 0;
        return n < 0 || (size_t)n >= cap ? -1 : 0;
    }
    if (kind == ARC_SCENE_ART_OBJECT && id >= 0x30000000u && id < 0x30000800u) {
        int n = snprintf(path, cap, "art\\stress\\s_%04u.art", id - 0x30000000u);
        *frame = 0; *rot = 0;
        return n < 0 || (size_t)n >= cap ? -1 : 0;
    }
    return arc_scene_default_resolve_art(ctx, kind, id, path, cap, frame, rot);
}

static uint32_t read_rgb(SDL_Renderer *ren, int x, int y)
{
    SDL_Rect rect = { x, y, 1, 1 };
    uint32_t pixel = 0;
    EXPECT(SDL_RenderReadPixels(ren, &rect, SDL_PIXELFORMAT_ARGB8888, &pixel, 4) == 0);
    return pixel & 0x00ffffffu;
}

static int test_raster_label(void *ctx, const char *text, uint32_t argb,
                             uint32_t *rgba_out, int max_w, int max_h,
                             int *out_w, int *out_h)
{
    (void)ctx; (void)text;
    if (!rgba_out || max_w < 8 || max_h < 8 || !out_w || !out_h) { return -1; }
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            rgba_out[y * max_w + x] = (argb & 0x00FFFFFFu) | 0xFF000000u;
        }
    }
    *out_w = 8;
    *out_h = 8;
    return 0;
}

static int test_raster_oversized_label(void *ctx, const char *text, uint32_t argb,
                                      uint32_t *rgba_out, int max_w, int max_h,
                                      int *out_w, int *out_h)
{
    (void)text;
    int *calls = ctx;
    ++*calls;
    *out_w = 300;
    *out_h = 40;
    if (max_w < 300 || max_h < 40) { return 1; }
    for (int y = 0; y < 40; ++y) {
        for (int x = 0; x < 300; ++x) {
            rgba_out[y * max_w + x] = (argb & 0x00FFFFFFu) | 0xFF000000u;
        }
    }
    return 0;
}

int main(void)
{
    fixture f = {0};
    SDL_Window *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_RendererInfo info = {0};
    arc_gpu_ctx g = {0};
    arc_artres *ar = NULL;
    uint32_t *hud_px = NULL;
    arc_surface hud;
    arc_scene sc;
    arc_scene_cfg cfg = {0};
    arc_gpu_stats stats;
    uint64_t hits;
    int video = 0;

    f.tile = arc_art_synth(4, 16, 16, &f.tile_len);
    f.obj = arc_art_synth(4, 10, 10, &f.obj_len);
    f.player = arc_art_synth(2, 8, 12, &f.player_len);
    f.stress = arc_art_synth(1, 4, 4, &f.stress_len);
    hud_px = calloc(320u * 240u, sizeof *hud_px);
    EXPECT(f.tile && f.obj && f.player && f.stress && hud_px);
    if (fails) { goto cleanup; }
    arc_map_source src = { &f, mem_source_read, NULL, NULL, NULL };
    ar = arc_artres_new(src, 4u * 1024u * 1024u, 0);
    EXPECT(ar != NULL);
    if (!ar) { goto cleanup; }

    EXPECT(SDL_setenv("SDL_VIDEODRIVER", "dummy", 1) == 0);
    EXPECT(SDL_Init(SDL_INIT_VIDEO) == 0);
    if (fails) { goto cleanup; }
    video = 1;
    win = SDL_CreateWindow("GPU test", SDL_WINDOWPOS_UNDEFINED,
                           SDL_WINDOWPOS_UNDEFINED, 320, 240, SDL_WINDOW_HIDDEN);
    EXPECT(win != NULL);
    if (!win) { goto cleanup; }
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE | SDL_RENDERER_TARGETTEXTURE);
    EXPECT(ren != NULL);
    if (!ren) { goto cleanup; }
    EXPECT(SDL_GetRendererInfo(ren, &info) == 0);
    EXPECT((info.flags & SDL_RENDERER_TARGETTEXTURE) != 0);
    EXPECT(arc_gpu_ctx_init(NULL, ren, 320, 240) != 0);
    EXPECT(arc_gpu_ctx_init(&g, NULL, 320, 240) != 0);
    EXPECT(arc_gpu_ctx_init(&g, ren, 0, 240) != 0);
    EXPECT(arc_gpu_ctx_init(&g, ren, 320, 0) != 0);
    EXPECT(arc_gpu_ctx_init(&g, ren, 320, 240) == 0);
    if (!g.ren) { goto cleanup; }
    EXPECT(arc_gpu_present_cached(&g, NULL) == -1);

    cfg.prov.ctx = &f;
    cfg.prov.map_w = 16; cfg.prov.map_h = 16;
    cfg.prov.tile = tile_at;
    cfg.prov.object_count = object_count; cfg.prov.object_at = object_at;
    cfg.prov.resolve_art = resolve_art; cfg.prov.roof = roof_at;
    cfg.prov.light_count = light_count; cfg.prov.light_at = light_at;
    cfg.artres = ar;
    cfg.proj.tile_w_px = 80; cfg.proj.tile_h_px = 40;
    cfg.proj.origin_x_px = 160; cfg.proj.origin_y_px = 20;
    cfg.proj.iso_mode = 1;
    cfg.view_w = 8; cfg.view_h = 8;
    cfg.p1x = 2; cfg.p1y = 2; cfg.p2x = 3; cfg.p2y = 2;
    cfg.p2_active = 1; cfg.draw_markers = 1;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    if (fails) { goto cleanup; }

    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    EXPECT(g.byte_budget == 4u * 1024u * 1024u);
    sc.proj.origin_x_px += 15; sc.proj.origin_y_px -= 9;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.ground_cache_rebuilds == 1 && stats.ground_cache_hits >= 1);
    EXPECT(stats.frames == 2 && arc_artres_pinned(ar) == 0);
    EXPECT(stats.idle_skips == 0);
    EXPECT(arc_gpu_present_cached(&g, &(arc_rect){0, 0, 320, 240}) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.frames == 3 && stats.idle_skips == 1);

    sc.proj.origin_x_px = 160 + ARC_GPU_GROUND_MARGIN_X + 10;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.ground_cache_shifts >= 1 && g.ground_valid == 1);
    hits = stats.ground_cache_hits;
    ++sc.proj.origin_x_px;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.ground_cache_hits > hits);

    sc.prov.view_gen = constant_view_gen;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    uint64_t rebuilds = stats.ground_cache_rebuilds;
    ++sc.ground_cache_gen;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.ground_cache_rebuilds == rebuilds + 1);
    sc.prov.view_gen = NULL;

    arc_gpu_ctx_set_budget(&g, 64u);
    ++sc.ground_cache_gen;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == -1);
    EXPECT(g.ground_valid == 0);
    EXPECT(arc_gpu_present_cached(&g, NULL) == -1);
    arc_gpu_ctx_set_budget(&g, 0u);
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    EXPECT(g.ground_valid == 1);

    sc.proj.iso_mode = 0; sc.proj.origin_x_px = 0; sc.proj.origin_y_px = 0;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);

    sc.proj.iso_mode = 1; sc.proj.origin_x_px = 160; sc.proj.origin_y_px = 20;
    f.count = 2;
    f.objects[0] = (arc_scene_obj){ .tx = 3, .ty = 3, .art_id = 0x10000001u,
                                   .object_type = 1 };
    f.objects[1] = (arc_scene_obj){ .tx = 4, .ty = 3, .art_id = 2,
                                   .object_type = 3,
                                   .object_flags = ARC_SCENE_OBJ_FLAG_BLEND_ADD };
    sc.enable_roofs = 1; sc.enable_lighting = 1;
    sc.ambient_r = 60; sc.ambient_g = 80; sc.ambient_b = 120;
    arc_scene_set_p2_overlay(&sc, 1, 160, 120, 1, sc.coop.p1x, sc.coop.p1y);
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.light_passes >= 1 && arc_artres_pinned(ar) == 0);

    arc_surface_init(&hud, hud_px, 320, 240);
    arc_surface_fill_rect(&hud, (arc_rect){0, 0, 20, 20}, 0xffabcdefu);
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, &hud, 1) == 0);
    arc_gpu_ctx_get_stats(&g, &stats); EXPECT(stats.hud_uploads == 1);
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, &hud, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats); EXPECT(stats.hud_uploads == 1);
    arc_surface_fill_rect(&hud, (arc_rect){30, 30, 10, 10}, 0xff123456u);
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, &hud, 1) == 0);
    arc_gpu_ctx_get_stats(&g, &stats); EXPECT(stats.hud_uploads == 2);

    const arc_gpu_overlay_rect world_rects[] = {
        { 150, 110, 16, 16, 0xff0000ffu },
        { 150, 110, 4, 4, 0x80ff0000u }
    };
    arc_gpu_frame_overlays ov = {
        .world_rects = world_rects, .world_rect_count = 2,
        .cursor_active = 1, .cursor_x = 12, .cursor_y = 12
    };
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, NULL, &hud, 0, &ov) == 0);
    EXPECT(read_rgb(ren, 155, 115) == 0x0000ffu);
    uint32_t blended = read_rgb(ren, 151, 111);
    uint32_t blue = blended & 0xffu;
    EXPECT((blended >> 16) >= 127u && (blended >> 16) <= 128u &&
           (blended & 0xff00u) == 0u && blue >= 126u && blue <= 128u);
    EXPECT(read_rgb(ren, 12, 12) == 0xffd866u);
    EXPECT(read_rgb(ren, 4, 12) == 0xffd866u);
    EXPECT(read_rgb(ren, 16, 12) == 0xffd866u);
    EXPECT(read_rgb(ren, 12, 4) == 0xffd866u);
    EXPECT(read_rgb(ren, 12, 16) == 0xffd866u);
    EXPECT(read_rgb(ren, 13, 12) == 0xabcdefu);

    const uint32_t cursor_px[16] = { [0] = 0xff00ff00u, [15] = 0xff0000ffu };
    ov.cursor_px = cursor_px;
    ov.cursor_w = 4;
    ov.cursor_h = 4;
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, NULL, &hud, 0, &ov) == 0);
    EXPECT(read_rgb(ren, 12, 12) == 0x00ff00u);
    EXPECT(read_rgb(ren, 13, 12) == 0xabcdefu);
    EXPECT(read_rgb(ren, 15, 15) == 0x0000ffu);

    const arc_rect bar = { -2, 230, 22, 12 };
    const arc_rect center = { 155, 115, 1, 1 };
    ov.cursor_active = 0;
    ov.hud_upload_rects = &bar;
    ov.hud_upload_rect_count = 1;
    arc_surface_fill_rect(&hud, bar, 0xffaa3300u);
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, NULL, &hud, 1, &ov) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.hud_uploads == 3 && stats.hud_subrect_uploads == 0);

    arc_surface_fill_rect(&hud, bar, 0xffaa5500u);
    arc_surface_fill_rect(&hud, center, 0xfffafafau);
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, NULL, &hud, 1, &ov) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.hud_uploads == 3 && stats.hud_subrect_uploads == 1);
    EXPECT(read_rgb(ren, 0, 239) == 0xaa5500u);
    EXPECT(read_rgb(ren, center.x, center.y) == 0x0000ffu);

    ov.hud_upload_rects = NULL;
    ov.hud_upload_rect_count = 0;
    arc_surface_fill_rect(&hud, center, 0xfffafafau);
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, NULL, &hud, 1, &ov) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.hud_uploads == 4);
    EXPECT(read_rgb(ren, center.x, center.y) == 0xfafafau);

    /* Clear the modal pixel while reporting only the bar as dirty. */
    hud_px[(size_t)center.y * (size_t)hud.w + (size_t)center.x] = 0;
    arc_surface_fill_rect(&hud, bar, 0xffaa7700u);
    ov.hud_upload_rects = &bar;
    ov.hud_upload_rect_count = 1;
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, NULL, &hud, 1, &ov) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.hud_uploads == 5 && stats.hud_subrect_uploads == 1);
    EXPECT(read_rgb(ren, center.x, center.y) == 0x0000ffu);
    EXPECT(read_rgb(ren, 0, 239) == 0xaa7700u);

    sc.enable_roofs = 0; sc.enable_lighting = 0;
    f.count = 400;
    for (unsigned batch = 0; batch < 3; ++batch) {
        for (unsigned i = 0; i < 400; ++i) {
            f.objects[i] = (arc_scene_obj){ .tx = 3, .ty = 3,
                .art_id = 0x30000000u + batch * 400u + i,
                .object_type = 3, .arrival_order = i };
        }
        EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    }
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.tex_evictions > 0);
    hits = stats.tex_hits;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.tex_hits > hits && arc_artres_pinned(ar) == 0);

    uint64_t misses_before = stats.tex_misses;
    arc_gpu_ctx_set_budget(&g, 2048u);
    arc_gpu_ctx_get_stats(&g, &stats);
    uint64_t ev_after_set = stats.tex_evictions;
    f.count = 40;
    for (unsigned i = 0; i < 40; ++i) {
        f.objects[i] = (arc_scene_obj){ .tx = 3, .ty = 3,
            .art_id = 0x30000000u + 1200u + i,
            .object_type = 3, .arrival_order = i };
    }
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(g.used_bytes <= 2048u && stats.tex_misses >= misses_before + 40u && stats.tex_evictions > ev_after_set);
    arc_gpu_ctx_set_budget(&g, 0u);

    free(f.stress);
    f.stress = arc_art_synth(1, 32, 32, &f.stress_len);
    EXPECT(f.stress != NULL);
    if (!f.stress) { goto cleanup; }
    arc_gpu_ctx_set_budget(&g, 96u * 1024u * 1024u);
    f.count = 8;
    for (unsigned i = 0; i < 8; ++i) {
        f.objects[i] = (arc_scene_obj){ .tx = 3, .ty = 3,
            .art_id = 0x30000000u + 1240u + i,
            .object_type = 3, .arrival_order = i };
    }
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(g.atlas_count >= 1 && g.atlas_bytes > 0);
    EXPECT(stats.atlas_hits >= 1 && stats.batches >= 1);
    EXPECT(g.used_bytes + g.atlas_bytes <= g.byte_budget);
    hits = stats.atlas_hits;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.atlas_hits > hits);

    arc_gpu_ctx_set_budget(&g, 256u * 1024u);
    EXPECT(g.atlas_count == 0 && g.atlas_bytes == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    ev_after_set = stats.tex_evictions;
    f.count = 200;
    for (unsigned i = 0; i < 200; ++i) {
        f.objects[i] = (arc_scene_obj){ .tx = 3, .ty = 3,
            .art_id = 0x30000000u + 1300u + i,
            .object_type = 3, .arrival_order = i };
    }
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(g.used_bytes <= 256u * 1024u && stats.tex_evictions > ev_after_set);

    /* A continuous isometric pan should shift, rather than rebuild, ground. */
    arc_gpu_ctx_destroy(&g);
    EXPECT(arc_gpu_ctx_init(&g, ren, 320, 240) == 0);
    if (!g.ren) { goto cleanup; }
    cfg.prov.map_w = 128; cfg.prov.map_h = 128;
    cfg.p1x = 20; cfg.p1y = 20; cfg.p2_active = 0;
    cfg.proj.iso_mode = 1;
    cfg.proj.tile_w_px = 80; cfg.proj.tile_h_px = 40;
    cfg.proj.origin_x_px = 160; cfg.proj.origin_y_px = 20;
    cfg.view_w = 8; cfg.view_h = 8;
    EXPECT(arc_scene_init(&sc, &cfg) == 0);
    sc.enable_roofs = 0; sc.enable_lighting = 0;
    f.count = 0;
    for (int i = 0; i <= 12; ++i) {
        sc.coop.p1x = 20 + i * 2; sc.coop.p1y = 20 + i * 2;
        EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    }
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.ground_cache_rebuilds == 1 && stats.ground_cache_shifts >= 2);

    /* Identical lighting reuses the grid; changing ambient invalidates it. */
    sc.coop.p1x = 20; sc.coop.p1y = 20;
    sc.enable_lighting = 1;
    sc.ambient_r = 160; sc.ambient_g = 150; sc.ambient_b = 140;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    hits = stats.light_cache_hits;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.light_cache_hits == hits + 1);
    hits = stats.light_cache_hits;
    sc.ambient_r = 120;
    EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.light_cache_hits == hits);

    /* Fill one atlas page, then recycle it on a later frame. */
    arc_gpu_ctx_destroy(&g);
    EXPECT(arc_gpu_ctx_init(&g, ren, 320, 240) == 0);
    if (!g.ren) { goto cleanup; }
    free(f.stress);
    f.stress = arc_art_synth(1, 256, 256, &f.stress_len);
    EXPECT(f.stress != NULL);
    if (!f.stress) { goto cleanup; }
    arc_gpu_ctx_set_budget(&g, 32u * 1024u * 1024u);
    sc.enable_lighting = 0;
    sc.coop.p1x = 20; sc.coop.p1y = 20;
    f.count = 12;
    for (unsigned frame = 0; frame < 6; ++frame) {
        for (unsigned i = 0; i < 12; ++i) {
            f.objects[i] = (arc_scene_obj){ .tx = 20, .ty = 20,
                .art_id = 0x30000000u + 1600u + frame * 12u + i,
                .object_type = 3, .arrival_order = i };
        }
        EXPECT(arc_gpu_render_scene(&g, &sc, NULL, NULL, 0) == 0);
    }
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.atlas_recycles >= 1);

    /* A 2x destination supports sub-pixel offsets and cached presentation. */
    arc_gpu_ctx_destroy(&g);
    EXPECT(arc_gpu_ctx_init(&g, ren, 320, 240) == 0);
    if (!g.ren) { goto cleanup; }
    f.count = 0; sc.enable_lighting = 0; sc.enable_roofs = 0;
    arc_rect dst2x = { 0, 0, 640, 480 };
    arc_gpu_frame_overlays ov3 = {0};
    ov3.cam_sub_x_fp = 16384; ov3.cam_sub_y_fp = -8192; ov3.p1_sub_x_fp = 8192;
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov3) == 0);
    EXPECT(g.scene_w == 640 && g.scene_h == 480 && g.scene_valid == 1);
    EXPECT(arc_gpu_present_cached(&g, &dst2x) == 0);

    /* Moving and fading a floating label reuses its cached raster. */
    arc_gpu_float_label lbl = { .x_fp = 160 * 65536, .y_fp = 120 * 65536,
        .argb = 0xFFFF4422u, .alpha = 255u, .key_hash = 0x123456789ABCDEF0ULL,
        .text = "-12" };
    ov3.float_labels = &lbl; ov3.float_label_count = 1;
    ov3.raster_label = test_raster_label; ov3.raster_label_ctx = NULL;
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov3) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.label_misses == 1 && stats.label_hits == 0);
    lbl.y_fp -= 4 * 65536; lbl.alpha = 180u;
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov3) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(stats.label_misses == 1 && stats.label_hits == 1);

    /* Oversized labels retry once, then reuse the cached texture. */
    int oversized_calls = 0;
    lbl.key_hash = 0x123456789ABCDEF1ULL;
    lbl.text = "Oversized label";
    ov3.raster_label = test_raster_oversized_label;
    ov3.raster_label_ctx = &oversized_calls;
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov3) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(oversized_calls == 2);
    EXPECT(stats.label_misses == 2 && stats.label_hits == 1);
    lbl.y_fp -= 4 * 65536; lbl.alpha = 120u;
    EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov3) == 0);
    arc_gpu_ctx_get_stats(&g, &stats);
    EXPECT(oversized_calls == 2);
    EXPECT(stats.label_misses == 2 && stats.label_hits == 2);

    /* Step 6: sprite upscaling and quality effects. */
    {
        uint32_t sprite[16] = {0}, scaled[64], smooth[64];
        int blended = 0;
        for (int i = 0; i < 4; ++i) { sprite[i * 5] = 0xffffffffu; }
        arc_gpu_upscale_scale2x(sprite, 4, 4, scaled);
        arc_gpu_upscale_xbrz2x(sprite, 4, 4, smooth);
        EXPECT(scaled[7] == 0u && scaled[56] == 0u);
        EXPECT(smooth[7] == 0u && smooth[56] == 0u);
        for (int i = 0; i < 4; ++i) {
            /* At the bottom-right edge, clamping makes F and H white. */
            EXPECT(scaled[(i * 2) * 8 + i * 2] == (i == 3 ? 0u : 0xffffffffu));
            EXPECT(smooth[(i * 2) * 8 + i * 2] >> 24);
        }
        for (int i = 0; i < 64; ++i) {
            if (smooth[i] != 0u && smooth[i] != 0xffffffffu) { blended = 1; }
        }
        EXPECT(blended);

        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_CLASSIC);
        EXPECT(arc_gpu_ctx_get_quality(&g) == ARC_GPU_QUALITY_CLASSIC);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ENHANCED);
        EXPECT(arc_gpu_ctx_get_quality(&g) == ARC_GPU_QUALITY_ENHANCED);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ULTRA);
        EXPECT(arc_gpu_ctx_get_quality(&g) == ARC_GPU_QUALITY_ULTRA);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_CLASSIC);
        EXPECT(arc_gpu_ctx_get_quality(&g) == ARC_GPU_QUALITY_CLASSIC);
        arc_gpu_ctx_set_crt(&g, 1);
        EXPECT(arc_gpu_ctx_get_crt(&g) == 1);
        arc_gpu_ctx_set_crt(&g, 0);
        EXPECT(arc_gpu_ctx_get_crt(&g) == 0);

        arc_scene_light light = { .tx = 4, .ty = 4, .r = 255, .g = 180, .b = 100 };
        arc_gpu_hit_flash hit = { .tx = 4, .ty = 4, .dur_ms = 500, .argb = 0xffff4040u };
        arc_gpu_burst burst = { .tx = 4, .ty = 4, .dur_ms = 500, .kind = 1 };
        arc_gpu_frame_overlays ov6 = { .time_of_day_min = 390, .weather_kind = 2,
            .indoor = 0, .dyn_lights = &light, .dyn_light_count = 1,
            .hit_flashes = &hit, .hit_flash_count = 1, .fx_bursts = &burst,
            .fx_burst_count = 1, .shake_x_fp = 65536 };
        uint32_t *pixels = malloc(2u * 640u * 480u * sizeof *pixels);
        EXPECT(pixels != NULL);
        sc.proj.iso_mode = 1; sc.enable_lighting = 1;
        sc.coop.p1x = 4; sc.coop.p1y = 4;
        f.count = 1;
        f.objects[0] = (arc_scene_obj){ .tx = 4, .ty = 4, .art_id = 0x20000001u };
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ULTRA);
        for (int i = 0; i < 3; ++i) {
            sc.anim_time_ms = i == 0 ? 0u : (i == 1 ? 80u : 300u);
            EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov6) == 0);
            EXPECT(g.ground_scale == 2);
        }
        if (pixels) {
            EXPECT(SDL_SetRenderTarget(ren, g.scene_tex) == 0);
            EXPECT(SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, pixels, 640 * 4) == 0);
            EXPECT(SDL_SetRenderTarget(ren, NULL) == 0);
            arc_gpu_ctx_set_crt(&g, 1);
            EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov6) == 0);
            EXPECT(SDL_SetRenderTarget(ren, g.scene_tex) == 0);
            EXPECT(SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888,
                                        pixels + 640u * 480u, 640 * 4) == 0);
            EXPECT(SDL_SetRenderTarget(ren, NULL) == 0);
            EXPECT(memcmp(pixels, pixels + 640u * 480u, 640u * 480u * sizeof *pixels) != 0);
            free(pixels);
        }
        arc_gpu_ctx_set_crt(&g, 0);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ENHANCED);
        EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &ov6) == 0);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_CLASSIC);
        EXPECT(arc_gpu_ctx_get_quality(&g) == ARC_GPU_QUALITY_CLASSIC);
    }

    {
        arc_gpu_ctx_set_async_upscale(&g, 1);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ULTRA);
        for (int i = 0; i < 3; ++i) {
            sc.anim_time_ms += 20;
            EXPECT(arc_gpu_render_scene(&g, &sc, &dst2x, NULL, 0) == 0);
            SDL_Delay(5);
        }
        arc_gpu_ctx_set_async_upscale(&g, 0);
        arc_gpu_ctx_set_async_upscale(&g, 1);
        EXPECT(arc_gpu_render_scene(&g, &sc, &dst2x, NULL, 0) == 0);
        arc_gpu_ctx_set_async_upscale(&g, 0);
    }
    {
        arc_gpu_decal decals[2] = { { 4, 4, 200, 4000, 0 }, { 5, 4, 300, 8000, 1 } };
        arc_gpu_beam_arc beam = { 2, 2, 6, 6, 100, 400, 0xFF8FD8FFu };
        arc_gpu_frame_overlays effects = { .time_of_day_min = 420, .weather_kind = 0,
            .indoor = 0, .decals = decals, .decal_count = 2,
            .beams = &beam, .beam_count = 1 };
        f.water_tiles = 1;
        sc.ground_cache_gen++;
        f.count = 1;
        f.objects[0] = (arc_scene_obj){ .tx = 4, .ty = 4, .art_id = 0x20000001u, .object_type = 3u };
        sc.proj.iso_mode = 1;
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ULTRA);
        EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &effects) == 0);
        EXPECT(g.fx && g.fx->water_count > 0u);
        effects.weather_kind = 2;
        sc.proj.iso_mode = 0;
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ENHANCED);
        EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &effects) == 0);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_CLASSIC);
        EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, NULL, 0, &effects) == 0);
        f.water_tiles = 0;
        sc.ground_cache_gen++;
        sc.proj.iso_mode = 1;
    }
    {
        arc_gpu_frame_overlays hud_ov = {0};
        arc_rect sub = { 8, 8, 24, 16 };
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_ULTRA);
        EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, &hud, 1, &hud_ov) == 0);
        EXPECT(g.hud_tex_scale == 2);
        hud_ov.hud_upload_rects = &sub;
        hud_ov.hud_upload_rect_count = 1;
        EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, &hud, 1, &hud_ov) == 0);
        EXPECT(g.hud_tex_scale == 2);
        arc_gpu_ctx_set_quality(&g, ARC_GPU_QUALITY_CLASSIC);
        EXPECT(arc_gpu_render_scene_ex(&g, &sc, &dst2x, &hud, 1, &hud_ov) == 0);
        EXPECT(g.hud_tex_scale == 1);
    }
    {
        arc_gpu_shader *sh = arc_gpu_shader_create();
        arc_gpu_shader_params sp = {0};
        EXPECT(sh != NULL);
        EXPECT(arc_gpu_shader_ready(sh, ren) < 0);
        EXPECT(arc_gpu_shader_present_world(sh, ren, g.scene_tex, g.scene_w, g.scene_h, &sp) < 0);
        arc_gpu_shader_destroy(sh);
        arc_gpu_shader_destroy(NULL);
    }

cleanup:
    arc_gpu_ctx_destroy(&g);
    arc_gpu_ctx_destroy(&g);
    if (ren) { SDL_DestroyRenderer(ren); }
    if (win) { SDL_DestroyWindow(win); }
    if (video) { SDL_Quit(); }
    arc_artres_free(ar);
    free(hud_px); free(f.stress); free(f.player); free(f.obj); free(f.tile);
    if (fails) { return 1; }
    puts("test_gpu_sdl: OK");
    return 0;
}
