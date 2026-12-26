/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_GPU_POST_H
#define ARCPORT_GPU_POST_H

#include "platform/gpu_fx.h"
#include "platform/gpu_sdl.h"

typedef struct arc_gpu_post_state arc_gpu_post_state;

arc_gpu_post_state *arc_gpu_post_create(void);
void arc_gpu_post_destroy(arc_gpu_post_state *p);
void arc_gpu_post_reset(arc_gpu_post_state *p);

int arc_gpu_post_render_bloom(arc_gpu_post_state *p, arc_gpu_fx_state *fx,
                             SDL_Renderer *ren, SDL_Texture *scene_tex,
                             int render_w, int render_h, int scene_w, int scene_h,
                             float scale_x, float scale_y, float cam_sub_x, float cam_sub_y,
                             const arc_scene *sc, arc_coop_cam cam, uint32_t anim_time_ms,
                             const arc_gpu_frame_overlays *ov, int ultra);
int arc_gpu_post_grade_and_vignette(arc_gpu_post_state *p, arc_gpu_fx_state *fx,
                                   SDL_Renderer *ren, int scene_w, int scene_h,
                                   const arc_gpu_frame_overlays *ov, int ultra);
int arc_gpu_post_crt(arc_gpu_post_state *p, arc_gpu_fx_state *fx, SDL_Renderer *ren,
                     int scene_w, int scene_h);

#endif /* ARCPORT_GPU_POST_H */
