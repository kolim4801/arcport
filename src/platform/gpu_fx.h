/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_GPU_FX_H
#define ARCPORT_GPU_FX_H

#include "platform/gpu_sdl.h"

#define ARC_GPU_ROOF_FADE_CAP 1024u

/* Shadow bounds and emissive centers are in logical scene pixels. */
typedef struct arc_gpu_shadow_item {
    float x, y, w, h;
    uint8_t alpha;
} arc_gpu_shadow_item;

typedef struct arc_gpu_emissive_item {
    float x, y, r;
    uint8_t cr, cg, cb, alpha;
} arc_gpu_emissive_item;

typedef struct arc_gpu_fx_state {
    SDL_Texture *shadow_tex, *glow_tex, *ring_tex, *vignette_tex, *crt_tex;
    SDL_Texture *cloud_tex, *smoke_tex, *grain_tex;

    uint8_t used[ARC_GPU_ROOF_FADE_CAP];
    int32_t gx[ARC_GPU_ROOF_FADE_CAP], gy[ARC_GPU_ROOF_FADE_CAP];
    float alpha[ARC_GPU_ROOF_FADE_CAP];
    uint64_t stamp[ARC_GPU_ROOF_FADE_CAP], seq;
    const void *prov_ctx;
    uint64_t map_gen;
    int any_roof_fading;

    float light_f[ARC_SCENE_LIGHT_VW * ARC_SCENE_LIGHT_VH * 3];
    int light_blend_valid, light_w, light_h;
    int light_cam_x, light_cam_y;
    const void *light_prov_ctx;
    uint64_t light_map_gen;
    int any_light_fading;

    uint32_t last_anim_ms;
    int has_last_anim;
    float dt_s;
    arc_gpu_emissive_item emissives[ARC_GPU_MAX_EMISSIVES];
    size_t emissive_count;
    arc_gpu_water_pt water_pts[ARC_GPU_MAX_WATER];
    size_t water_count;
    int has_live_fx;

    SDL_Vertex vertices[ARC_GPU_BATCH_MAX_QUADS * 4u];
    int indices[ARC_GPU_BATCH_MAX_QUADS * 6u];
} arc_gpu_fx_state;

arc_gpu_fx_state *arc_gpu_fx_create(void);
void arc_gpu_fx_destroy(arc_gpu_fx_state *fx);
void arc_gpu_fx_begin_frame(arc_gpu_fx_state *fx, uint32_t anim_time_ms);
void arc_gpu_fx_reset_world(arc_gpu_fx_state *fx);
int arc_gpu_fx_ensure_textures(arc_gpu_fx_state *fx, SDL_Renderer *ren);
void arc_gpu_fx_sun_shadow_params(uint16_t time_of_day_min, int indoor,
                                  float *skew_x, float *skew_y, float *strength);
int arc_gpu_fx_draw_shadows(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                            float scale_x, float scale_y,
                            const arc_gpu_shadow_item *items, size_t count,
                            float skew_x, float skew_y);
float arc_gpu_fx_update_roof_alpha(arc_gpu_fx_state *fx, const void *prov_ctx,
                                   uint64_t map_gen, int gx, int gy, int hidden);
void arc_gpu_fx_blend_light_grid(arc_gpu_fx_state *fx, const void *prov_ctx,
                                 uint64_t map_gen, int cam_x, int cam_y,
                                 const arc_scene_light_grid *grid, uint32_t *out_argb);
void arc_gpu_fx_light_flicker(uint32_t anim_time_ms, int32_t tx, int32_t ty,
                              float *intensity_mul, float *radius_mul);
int arc_gpu_fx_draw_glows(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                          float scale_x, float scale_y,
                          const arc_gpu_emissive_item *items, size_t count);
int arc_gpu_fx_draw_atmosphere(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                               int render_w, int render_h, float scale_x, float scale_y,
                               float cam_sub_x, float cam_sub_y, const arc_scene *sc,
                               arc_coop_cam cam, uint32_t anim_time_ms,
                               const arc_gpu_frame_overlays *ov, int ultra);
int arc_gpu_fx_draw_ground_extras(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                                 int render_w, int render_h, float scale_x, float scale_y,
                                 float cam_sub_x, float cam_sub_y, const arc_scene *sc,
                                 arc_coop_cam cam, uint32_t anim_time_ms,
                                 const arc_gpu_frame_overlays *ov, int ultra);
int arc_gpu_fx_draw_clouds_and_beams(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                                    int render_w, int render_h, float scale_x, float scale_y,
                                    float cam_sub_x, float cam_sub_y, const arc_scene *sc,
                                    arc_coop_cam cam, uint32_t anim_time_ms,
                                    const arc_gpu_frame_overlays *ov, int ultra);
void arc_gpu_fx_record_water(arc_gpu_fx_state *fx, int32_t tx, int32_t ty);
int arc_gpu_fx_is_near_water(const arc_gpu_fx_state *fx, int32_t tx, int32_t ty);
void arc_gpu_fx_record_emissive(arc_gpu_fx_state *fx, float x, float y, float r,
                                uint8_t cr, uint8_t cg, uint8_t cb, uint8_t alpha);
int arc_gpu_fx_needs_redraw(const arc_gpu_fx_state *fx);

#endif /* ARCPORT_GPU_FX_H */
