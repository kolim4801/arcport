/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic live map-scene demo driver for `arcport --map-demo` (B-088, D-090). */
#include "scene/mapdemo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/artres.h"
#include "art/artsynth.h"
#include "core/artcache.h"
#include "core/compositor.h"
#include "map/mapsource.h"

#define DEMO_MAP_W    32
#define DEMO_MAP_H    32
#define DEMO_OBJ_CNT  8
#define DEMO_ART_CNT  3

typedef struct {
    const char *path;
    uint8_t    *bytes;
    size_t      len;
} demo_art_file;

struct arc_map_demo {
    int            render_w;
    int            render_h;
    uint32_t       tiles[DEMO_MAP_H][DEMO_MAP_W];
    uint8_t        blocked[DEMO_MAP_H][DEMO_MAP_W];
    arc_scene_obj  objs[DEMO_OBJ_CNT];
    demo_art_file  arts[DEMO_ART_CNT];
    arc_artres    *artres;
    arc_scene      scene;
    uint64_t       sim_frame;
    int            has_stepped;
};

static int demo_src_read(void *ctx, const char *path, void **data, size_t *size)
{
    const arc_map_demo *d = (const arc_map_demo *)ctx;
    if (!d || !path || !data || !size) { return -1; }
    for (int i = 0; i < DEMO_ART_CNT; i++) {
        if (d->arts[i].path && d->arts[i].bytes &&
            strcmp(path, d->arts[i].path) == 0) {
            void *copy = malloc(d->arts[i].len ? d->arts[i].len : 1);
            if (!copy) { return -1; }
            memcpy(copy, d->arts[i].bytes, d->arts[i].len);
            *data = copy;
            *size = d->arts[i].len;
            return 0;
        }
    }
    return -1;
}

static uint32_t demo_tile_at(void *ctx, int tx, int ty)
{
    const arc_map_demo *d = (const arc_map_demo *)ctx;
    if (!d || tx < 0 || ty < 0 || tx >= DEMO_MAP_W || ty >= DEMO_MAP_H) {
        return 0;
    }
    return d->tiles[ty][tx];
}

static int demo_walkable_at(void *ctx, int tx, int ty)
{
    const arc_map_demo *d = (const arc_map_demo *)ctx;
    if (!d || tx < 0 || ty < 0 || tx >= DEMO_MAP_W || ty >= DEMO_MAP_H) {
        return 0;
    }
    return d->blocked[ty][tx] == 0;
}

static size_t demo_obj_count(void *ctx)
{
    (void)ctx;
    return DEMO_OBJ_CNT;
}

static int demo_obj_at(void *ctx, size_t idx, arc_scene_obj *out)
{
    const arc_map_demo *d = (const arc_map_demo *)ctx;
    if (!d || !out || idx >= DEMO_OBJ_CNT) { return -1; }
    *out = d->objs[idx];
    return 0;
}

static void init_map_layout(arc_map_demo *d)
{
    for (int y = 0; y < DEMO_MAP_H; y++) {
        for (int x = 0; x < DEMO_MAP_W; x++) {
            uint32_t t = (uint32_t)((x + y * 3) & 3);
            if (y == 5 || x == 12) { t = 1u; }
            d->tiles[y][x] = t;

            int blk = (x == 0 || y == 0 ||
                       x == DEMO_MAP_W - 1 || y == DEMO_MAP_H - 1);
            if (x == 14 && y >= 3 && y <= 8 && y != 5) {
                blk = 1;
            }
            d->blocked[y][x] = (uint8_t)blk;
        }
    }

    static const arc_scene_obj k_objs[DEMO_OBJ_CNT] = {
        {  4,  3, 0, 0, 0u, 3u, 0u, 0u, 0u },
        { 10,  4, 0, 0, 1u, 3u, 0u, 0u, 1u },
        { 13,  7, 0, 0, 2u, 3u, 0u, 0u, 2u },
        {  6,  9, 0, 0, 3u, 3u, 0u, 0u, 3u },
        { 18,  5, 0, 0, 0u, 3u, 0u, 0u, 4u },
        { 22, 11, 0, 0, 1u, 3u, 0u, 0u, 5u },
        { 25, 16, 0, 0, 2u, 3u, 0u, 0u, 6u },
        { 28, 22, 0, 0, 3u, 3u, 0u, 0u, 7u },
    };
    memcpy(d->objs, k_objs, sizeof k_objs);
}

static void reset_scene_state(arc_map_demo *d)
{
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.ctx          = d;
    cfg.prov.map_w        = DEMO_MAP_W;
    cfg.prov.map_h        = DEMO_MAP_H;
    cfg.prov.tile         = demo_tile_at;
    cfg.prov.walkable     = demo_walkable_at;
    cfg.prov.view         = NULL;
    cfg.prov.object_count = demo_obj_count;
    cfg.prov.object_at    = demo_obj_at;
    cfg.prov.resolve_art  = arc_scene_default_resolve_art;
    cfg.artres            = d->artres;
    cfg.view_w            = ARC_COOP_VIEW_W_TILES;
    cfg.view_h            = ARC_COOP_VIEW_H_TILES;
    cfg.leash_radius      = ARC_COOP_LEASH_RADIUS_TILES;
    cfg.p1x               = 6;
    cfg.p1y               = 5;
    cfg.p2x               = 7;
    cfg.p2y               = 6;
    cfg.p2_active         = 1;
    cfg.draw_markers      = 1;

    (void)arc_scene_init(&d->scene, &cfg);
    d->sim_frame = 0;
    d->has_stepped = 0;
}

static void script_cmds_for_frame(uint64_t f, arc_coop_move *p1, arc_coop_move *p2)
{
    memset(p1, 0, sizeof *p1);
    memset(p2, 0, sizeof *p2);
    if (f == 0 || (f & 3u) != 0) { return; }

    uint64_t step = f >> 2;
    switch (step & 15u) {
    case 1: case 2: case 3: case 4: case 5: case 6:
        p1->dx = 1;
        p2->dx = 1;
        break;
    case 7: case 8:
        p1->dx = 1;
        p2->dy = -1;
        break;
    case 9: case 10: case 11: case 12:
        p1->dy = 1;
        p2->dy = 1;
        break;
    default:
        p1->dx = -1;
        p2->dx = -1;
        break;
    }
}

arc_map_demo *arc_map_demo_create(int render_w, int render_h, size_t budget_bytes)
{
    if (render_w <= 0 || render_h <= 0) { return NULL; }
    arc_map_demo *d = (arc_map_demo *)calloc(1, sizeof *d);
    if (!d) { return NULL; }
    d->render_w = render_w;
    d->render_h = render_h;

    init_map_layout(d);

    d->arts[0].path  = "art\\tile\\synth_tile.art";
    d->arts[0].bytes = arc_art_synth(4, ARC_SCENE_TILE_W_PX,
                                     ARC_SCENE_TILE_H_PX, &d->arts[0].len);
    d->arts[1].path  = "art\\scenery\\synth_obj.art";
    d->arts[1].bytes = arc_art_synth(4, 24, 24, &d->arts[1].len);
    d->arts[2].path  = "art\\critter\\synth_player.art";
    d->arts[2].bytes = arc_art_synth(2, 20, 28, &d->arts[2].len);

    if (!d->arts[0].bytes || !d->arts[1].bytes || !d->arts[2].bytes) {
        arc_map_demo_destroy(d);
        return NULL;
    }

    arc_map_source src = { d, demo_src_read, NULL, NULL, NULL };
    d->artres = arc_artres_new(src, budget_bytes, 0);
    if (!d->artres) {
        arc_map_demo_destroy(d);
        return NULL;
    }

    reset_scene_state(d);
    return d;
}

void arc_map_demo_destroy(arc_map_demo *d)
{
    if (!d) { return; }
    arc_artres_free(d->artres);
    for (int i = 0; i < DEMO_ART_CNT; i++) {
        free(d->arts[i].bytes);
    }
    free(d);
}

static void step_one_frame(arc_map_demo *d, uint64_t f)
{
    arc_coop_move p1, p2;
    script_cmds_for_frame(f, &p1, &p2);
    if (p1.dx || p1.dy || p2.dx || p2.dy) {
        (void)arc_scene_step(&d->scene, p1, p2);
    }
}

void arc_map_demo_compose(void *ctx, arc_surface *s, uint64_t frame)
{
    arc_map_demo *d = (arc_map_demo *)ctx;
    if (!d || !s) { return; }

    if (d->has_stepped && frame < d->sim_frame) {
        reset_scene_state(d);
    }
    if (!d->has_stepped) {
        d->has_stepped = 1;
        d->sim_frame = 0;
        step_one_frame(d, 0);
    }
    while (d->sim_frame < frame) {
        d->sim_frame++;
        step_one_frame(d, d->sim_frame);
    }

    (void)arc_scene_render_frame(&d->scene, s);
}

int arc_map_demo_art_stats(void *ctx, arc_cache_stats *out)
{
    const arc_map_demo *d = (const arc_map_demo *)ctx;
    if (!d || !out) { return -1; }
    arc_artres_cache_stats(d->artres, out);
    return 0;
}

void arc_map_demo_print_stats(const arc_map_demo *d, void *out_stream)
{
    if (!d || !out_stream) { return; }
    FILE *fp = (FILE *)out_stream;

    arc_scene_stats ss;
    arc_scene_get_stats(&d->scene, &ss);
    arc_coop_cam cam = arc_scene_camera(&d->scene);
    int los = arc_scene_los(&d->scene);
    unsigned long long chash = arc_coop_hash(&d->scene.coop);

    fprintf(fp,
        "[stats] map_demo=on frames=%llu tiles=%llu tile_spr=%llu objs=%llu "
        "objs_culled=%llu player_spr=%llu fallbacks=%llu cam=%d,%d,%dx%d "
        "p1=%d,%d p2=%d,%d los=%d hash=0x%016llx\n",
        (unsigned long long)ss.frames_rendered,
        (unsigned long long)ss.tiles_queried,
        (unsigned long long)ss.tile_sprites_drawn,
        (unsigned long long)ss.obj_sprites_drawn,
        (unsigned long long)ss.objs_culled,
        (unsigned long long)ss.player_sprites_drawn,
        (unsigned long long)ss.fallback_draws,
        cam.x, cam.y, cam.w, cam.h,
        d->scene.coop.p1x, d->scene.coop.p1y,
        d->scene.coop.p2x, d->scene.coop.p2y,
        los, chash);
}

const arc_scene *arc_map_demo_scene(const arc_map_demo *d)
{
    return d ? &d->scene : NULL;
}
