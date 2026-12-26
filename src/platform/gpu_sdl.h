/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_GPU_SDL_H
#define ARCPORT_GPU_SDL_H

#include <SDL.h>
#include <stdint.h>
#include <stddef.h>

#include "scene/scene.h"
#include "art/artres.h"
#include "core/compositor.h"
#include "core/present.h"

#define ARC_GPU_TEX_CACHE_CAP 1024u
#define ARC_GPU_TEX_BYTE_BUDGET (96u * 1024u * 1024u)
#define ARC_GPU_TEX_BUCKET_CAP 2048u
#define ARC_GPU_GROUND_MARGIN_X 240
#define ARC_GPU_GROUND_MARGIN_Y 120
#define ARC_GPU_ATLAS_MAX_PAGES   6u
#define ARC_GPU_ATLAS_DIM         2048
#define ARC_GPU_ATLAS_MAX_SPRITE  512u
#define ARC_GPU_BATCH_MAX_QUADS   256u
#define ARC_GPU_TILE_RESOLVE_CAP 512u
#define ARC_GPU_LABEL_CACHE_CAP 32u
#define ARC_GPU_LABEL_MAX_W 256
#define ARC_GPU_LABEL_MAX_H 32
#define ARC_GPU_MAX_DYN_LIGHTS  16u
#define ARC_GPU_MAX_HIT_FLASHES 8u
#define ARC_GPU_MAX_BURSTS      12u
#define ARC_GPU_MAX_EMISSIVES   32u
#define ARC_GPU_MAX_BEAMS        8u
#define ARC_GPU_MAX_DECALS       32u
#define ARC_GPU_MAX_WATER        96u

typedef struct arc_gpu_water_pt {
    int32_t tx, ty;
} arc_gpu_water_pt;

typedef enum arc_gpu_quality {
    ARC_GPU_QUALITY_CLASSIC  = 0,
    ARC_GPU_QUALITY_ENHANCED = 1,
    ARC_GPU_QUALITY_ULTRA    = 2
} arc_gpu_quality;

typedef struct arc_gpu_atlas_page {
    SDL_Texture *tex;
    int cur_x, cur_y, row_h;
    size_t bytes;
    uint64_t last_used_frame;
} arc_gpu_atlas_page;

typedef struct arc_gpu_overlay_rect {
    int x, y, w, h;
    uint32_t argb;
} arc_gpu_overlay_rect;

typedef struct arc_gpu_float_label {
    int32_t x_fp;      /* Q16.16 logical center X */
    int32_t y_fp;      /* Q16.16 logical center Y */
    uint32_t argb;     /* Text RGB. Opacity comes from alpha. */
    uint8_t alpha;     /* Hardware texture alpha modulation, 0..255 */
    uint64_t key_hash; /* Hash of (text, argb) */
    const char *text;  /* Borrowed NUL-terminated string */
} arc_gpu_float_label;

typedef struct arc_gpu_hit_flash {
    int32_t tx, ty;
    uint16_t age_ms, dur_ms;
    uint8_t is_player; /* 0 = object/NPC, 1 = P1, 2 = P2 */
    uint32_t argb;
} arc_gpu_hit_flash;

typedef struct arc_gpu_burst {
    int32_t tx, ty;
    uint16_t age_ms, dur_ms;
    uint8_t kind; /* 0 = spark, 1 = fire, 2 = arcane, 3 = lightning, 4 = heal */
    uint32_t argb;
} arc_gpu_burst;

typedef struct arc_gpu_beam_arc {
    int32_t from_tx, from_ty, to_tx, to_ty;
    uint16_t age_ms, dur_ms;
    uint32_t argb;
} arc_gpu_beam_arc;

typedef struct arc_gpu_decal {
    int32_t tx, ty;
    uint16_t age_ms, dur_ms;
    uint8_t kind; /* 0=footprint, 1=scorch_fire, 2=scorch_arcane, 3=scorch_lightning */
} arc_gpu_decal;

/*
 * Return 0 after writing row-major ARGB8888 pixels to rgba_out with a stride
 * of max_w uint32_t pixels and setting *out_w and *out_h.
 * Return 1 if the measured size exceeds max_w or max_h. Set *out_w and
 * *out_h to the required pixel dimensions without writing pixels so the
 * caller can retry with an exact-sized temporary buffer.
 * Return < 0 on error or to skip the label.
 */
typedef int (*arc_gpu_label_raster_fn)(void *ctx, const char *text, uint32_t argb,
                                       uint32_t *rgba_out, int max_w, int max_h,
                                       int *out_w, int *out_h);

typedef struct arc_gpu_label_entry {
    int used;
    uint64_t key_hash;
    uint32_t argb;
    int w, h;
    uint64_t last_used_frame;
    SDL_Texture *tex;
} arc_gpu_label_entry;

typedef struct arc_gpu_frame_overlays {
    const arc_gpu_overlay_rect *world_rects;
    size_t world_rect_count;
    int cursor_active;
    int cursor_x, cursor_y;
    const uint32_t *cursor_px;
    int cursor_w, cursor_h;
    const arc_rect *hud_upload_rects;
    size_t hud_upload_rect_count;
    int32_t cam_sub_x_fp, cam_sub_y_fp;
    int32_t p1_sub_x_fp, p1_sub_y_fp;
    int32_t p2_sub_x_fp, p2_sub_y_fp;
    const arc_gpu_float_label *float_labels;
    size_t float_label_count;
    arc_gpu_label_raster_fn raster_label;
    void *raster_label_ctx;
    uint16_t time_of_day_min; /* 0..1439, 0xFFFFu = unset/noon */
    uint8_t weather_kind;    /* 0 = clear, 1 = light rain, 2 = heavy rain */
    uint8_t indoor;
    const arc_scene_light *dyn_lights;
    size_t dyn_light_count;
    const arc_gpu_hit_flash *hit_flashes;
    size_t hit_flash_count;
    const arc_gpu_burst *fx_bursts;
    size_t fx_burst_count;
    int32_t shake_x_fp, shake_y_fp;
    const arc_gpu_beam_arc *beams;
    size_t beam_count;
    const arc_gpu_decal *decals;
    size_t decal_count;
} arc_gpu_frame_overlays;

typedef struct arc_gpu_stats {
    uint64_t frames, ground_cache_hits, ground_cache_rebuilds, tex_hits,
        tex_misses, tex_evictions, draws, light_passes, hud_uploads;
    uint64_t idle_skips, hud_subrect_uploads;
    uint64_t ground_cache_shifts;
    uint64_t batches, atlas_hits;
    uint64_t light_cache_hits, atlas_recycles;
    uint64_t label_hits, label_misses;
} arc_gpu_stats;

typedef struct arc_gpu_tex_entry {
    int used;
    uint64_t art_path_id;
    uint32_t frame;
    uint8_t pal_id;
    uint8_t pending_upscale; /* 0 = done, 1 = in flight, 2 = retry, 3 = suppressed. */
    uint32_t upscale_fail_epoch;
    uint8_t is_ground_tile;
    uint16_t w, h;
    uint16_t tex_w, tex_h;
    SDL_Texture *tex;
    size_t bytes;
    int atlas_page; /* -1 owns tex; atlas entries have NULL tex and zero bytes. */
    uint16_t atlas_x, atlas_y;
    int lru_prev, lru_next;
    int hash_next;
} arc_gpu_tex_entry;

typedef struct arc_gpu_tile_resolve_entry {
    int valid;
    int res_ok;
    uint8_t is_water;
    uint32_t tile_word;
    uint32_t frame;
    uint64_t gen;
    const void *prov_ctx;
    arc_scene_art_resolver resolver;
    char path[ARC_SCENE_PATH_MAX];
} arc_gpu_tile_resolve_entry;

struct arc_gpu_draw_state;
struct arc_gpu_fx_state;
struct arc_gpu_post_state;
struct arc_gpu_async;
struct arc_gpu_shader;

typedef struct arc_gpu_ctx {
    SDL_Renderer *ren; /* Borrowed; never destroyed. */
    int render_w, render_h;
    int scene_w, scene_h;
    int in_scene_target;
    arc_gpu_quality quality;
    int crt_enabled;
    int ground_scale;
    int ground_scale_2x_failed;
    struct arc_gpu_draw_state *draw;
    struct arc_gpu_fx_state *fx;
    struct arc_gpu_post_state *post;
    struct arc_gpu_async *async;
    int async_upscale;
    uint8_t async_ground_retry;
    uint8_t ground_upscale_dirty;
    SDL_Texture *scene_tex;
    SDL_Texture *world_tex;
    struct arc_gpu_shader *shader;
    int scene_valid;
    SDL_Texture *ground_tex;
    SDL_Texture *ground_tex_alt;
    int ground_valid, ground_tw, ground_th, ground_cam_x, ground_cam_y,
        ground_cam_w, ground_cam_h, ground_anchor_ox, ground_anchor_oy,
        ground_rx0, ground_ry0, ground_rx1, ground_ry1;
    uint64_t ground_map_gen;
    uint64_t ground_scene_gen;
    const void *ground_prov_ctx;
    SDL_Texture *light_tex;
    int light_w, light_h;
    int light_valid;
    uint64_t light_sig;
    SDL_Rect light_dst;
    uint32_t light_px[ARC_SCENE_LIGHT_VW * ARC_SCENE_LIGHT_VH];
    arc_gpu_tile_resolve_entry tile_resolve_cache[ARC_GPU_TILE_RESOLVE_CAP];
    int water_cache_valid, water_cache_cam_x, water_cache_cam_y;
    int water_cache_fow_enabled, water_cache_x0, water_cache_y0, water_cache_x1, water_cache_y1;
    uint64_t water_cache_gen, water_cache_fow_gen;
    const void *water_cache_prov, *water_cache_fow, *water_cache_artres;
    arc_scene_art_resolver water_cache_resolver;
    uint32_t (*water_cache_tile)(void *ctx, int tx, int ty);
    arc_gpu_water_pt water_cache[ARC_GPU_MAX_WATER];
    size_t water_cache_count;
    SDL_Texture *hud_tex;
    int hud_w, hud_h;
    int hud_tex_scale;
    int hud_scale_2x_failed;
    int hud_was_full;
    uint32_t *hud_crop_scratch;
    size_t hud_crop_cap;
    SDL_Texture *cursor_tex;
    uint64_t cursor_hash;
    int cursor_hash_valid;
    int cursor_w, cursor_h;
    arc_gpu_tex_entry *entries;
    size_t cap;
    int *buckets;
    size_t bucket_cap;
    int lru_head, lru_tail, free_head;
    size_t used_count;
    size_t byte_budget, used_bytes;
    uint32_t budget_epoch;
    int budget_override;
    arc_gpu_atlas_page atlas[ARC_GPU_ATLAS_MAX_PAGES];
    size_t atlas_count;
    size_t atlas_bytes;
    uint32_t *upscale_scratch;
    size_t upscale_scratch_cap;
    uint32_t *pad_scratch;
    size_t pad_scratch_cap;
    arc_scene_obj *objs_scratch;
    size_t objs_scratch_cap;
    SDL_Texture *batch_tex;
    SDL_BlendMode batch_blend;
    int batch_indices[ARC_GPU_BATCH_MAX_QUADS * 6u];
    size_t batch_quads;
    arc_gpu_label_entry labels[ARC_GPU_LABEL_CACHE_CAP];
    uint32_t *label_scratch;
    uint32_t *label_dyn_scratch;
    size_t label_dyn_cap;
    arc_gpu_stats stats;
} arc_gpu_ctx;

int arc_gpu_ctx_init(arc_gpu_ctx *g, SDL_Renderer *ren, int render_w, int render_h);
void arc_gpu_ctx_set_quality(arc_gpu_ctx *g, arc_gpu_quality quality);
void arc_gpu_ctx_set_async_upscale(arc_gpu_ctx *g, int enable);
arc_gpu_quality arc_gpu_ctx_get_quality(const arc_gpu_ctx *g);
void arc_gpu_ctx_set_crt(arc_gpu_ctx *g, int enable);
int arc_gpu_ctx_get_crt(const arc_gpu_ctx *g);
void arc_gpu_ctx_set_budget(arc_gpu_ctx *g, size_t budget_bytes);
int arc_gpu_render_scene(arc_gpu_ctx *g, arc_scene *sc, const arc_rect *dst_rect,
                         arc_surface *hud_surf, int hud_dirty);
int arc_gpu_render_scene_ex(arc_gpu_ctx *g, arc_scene *sc, const arc_rect *dst_rect,
                            arc_surface *hud_surf, int hud_dirty,
                            const arc_gpu_frame_overlays *ov);
int arc_gpu_present_cached(arc_gpu_ctx *g, const arc_rect *dst_rect);
int arc_gpu_needs_redraw(const arc_gpu_ctx *g);
void arc_gpu_ctx_get_stats(const arc_gpu_ctx *g, arc_gpu_stats *out);
void arc_gpu_ctx_destroy(arc_gpu_ctx *g);

#endif /* ARCPORT_GPU_SDL_H */
