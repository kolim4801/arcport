#ifndef ARCPORT_GPU_SHADER_H
#define ARCPORT_GPU_SHADER_H
#include <SDL.h>
#include <stddef.h>
#include <stdint.h>
typedef struct arc_gpu_shader arc_gpu_shader;
typedef struct arc_gpu_shader_light {
    float u, v, radius_uv, intensity;
    float r, g, b, is_fire;
} arc_gpu_shader_light;
typedef struct arc_gpu_shader_params {
    float time_s, sun_x, sun_y, sun_z, sun_r, sun_g, sun_b;
    float wetness, grade_warm, grade_cool, vignette;
    int ultra, light_count;
    arc_gpu_shader_light lights[4];
} arc_gpu_shader_params;
arc_gpu_shader *arc_gpu_shader_create(void);
void arc_gpu_shader_destroy(arc_gpu_shader *s);
int arc_gpu_shader_is_es(const arc_gpu_shader *s);
int arc_gpu_shader_ready(arc_gpu_shader *s, SDL_Renderer *ren);
int arc_gpu_shader_present_world(arc_gpu_shader *s, SDL_Renderer *ren,
                                 SDL_Texture *world_tex, int dst_w, int dst_h,
                                 const arc_gpu_shader_params *params);
#endif
