/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/gpu_fx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

#define FX_PI 3.14159265358979323846f
#define FX_TAU (2.0f * FX_PI)

static float fx_unit(float v)
{
    return fminf(1.0f, fmaxf(0.0f, v));
}

static uint32_t fx_hash(uint32_t seed)
{
    seed ^= seed >> 16;
    seed *= UINT32_C(0x7feb352d);
    seed ^= seed >> 15;
    seed *= UINT32_C(0x846ca68b);
    return seed ^ (seed >> 16);
}

static uint32_t fx_tile_seed(int32_t x, int32_t y)
{
    return fx_hash((uint32_t)x ^ (uint32_t)y * UINT32_C(0x9e3779b9));
}

static float fx_random(uint32_t seed)
{
    return (float)(fx_hash(seed) >> 8) * (1.0f / 16777216.0f);
}

arc_gpu_fx_state *arc_gpu_fx_create(void)
{
    arc_gpu_fx_state *fx = calloc(1, sizeof *fx);
    if (!fx) { return NULL; }

    for (size_t i = 0; i < ARC_GPU_BATCH_MAX_QUADS; ++i) {
        int base = (int)(4u * i);
        int *idx = &fx->indices[6u * i];
        idx[0] = base;
        idx[1] = base + 1;
        idx[2] = base + 2;
        idx[3] = base;
        idx[4] = base + 2;
        idx[5] = base + 3;
    }
    return fx;
}

void arc_gpu_fx_destroy(arc_gpu_fx_state *fx)
{
    if (!fx) { return; }
    if (fx->shadow_tex) { SDL_DestroyTexture(fx->shadow_tex); }
    if (fx->glow_tex) { SDL_DestroyTexture(fx->glow_tex); }
    if (fx->ring_tex) { SDL_DestroyTexture(fx->ring_tex); }
    if (fx->vignette_tex) { SDL_DestroyTexture(fx->vignette_tex); }
    if (fx->crt_tex) { SDL_DestroyTexture(fx->crt_tex); }
    if (fx->cloud_tex) { SDL_DestroyTexture(fx->cloud_tex); }
    if (fx->smoke_tex) { SDL_DestroyTexture(fx->smoke_tex); }
    if (fx->grain_tex) { SDL_DestroyTexture(fx->grain_tex); }
    free(fx);
}

void arc_gpu_fx_begin_frame(arc_gpu_fx_state *fx, uint32_t anim_time_ms)
{
    if (!fx) { return; }
    uint32_t elapsed = anim_time_ms - fx->last_anim_ms;
    fx->dt_s = 0.0f;
    if (!fx->has_last_anim) {
        fx->dt_s = 0.016f;
    } else if (elapsed > 0 && elapsed <= UINT32_MAX / 2u) {
        fx->dt_s = fminf(0.1f, (float)elapsed / 1000.0f);
    }
    fx->last_anim_ms = anim_time_ms;
    fx->has_last_anim = 1;
    fx->emissive_count = 0;
    fx->water_count = 0;
    fx->any_roof_fading = 0;
    fx->any_light_fading = 0;
    fx->has_live_fx = 0;
}

static void fx_clear_roofs(arc_gpu_fx_state *fx)
{
    memset(fx->used, 0, sizeof fx->used);
    fx->seq = 0;
    fx->any_roof_fading = 0;
}

void arc_gpu_fx_reset_world(arc_gpu_fx_state *fx)
{
    if (!fx) { return; }
    fx_clear_roofs(fx);
    fx->prov_ctx = NULL;
    fx->map_gen = 0;
    fx->light_blend_valid = 0;
    fx->light_prov_ctx = NULL;
    fx->light_map_gen = 0;
    fx->any_light_fading = 0;
}

void arc_gpu_fx_record_water(arc_gpu_fx_state *fx, int32_t tx, int32_t ty)
{
    if (!fx || fx->water_count >= ARC_GPU_MAX_WATER) { return; }
    for (size_t i = 0; i < fx->water_count; ++i) {
        if (fx->water_pts[i].tx == tx && fx->water_pts[i].ty == ty) { return; }
    }
    fx->water_pts[fx->water_count++] = (arc_gpu_water_pt){ tx, ty };
}

int arc_gpu_fx_is_near_water(const arc_gpu_fx_state *fx, int32_t tx, int32_t ty)
{
    if (!fx) { return 0; }
    for (size_t i = 0; i < fx->water_count; ++i) {
        int64_t dx = (int64_t)fx->water_pts[i].tx - tx;
        int64_t dy = (int64_t)fx->water_pts[i].ty - ty;
        if (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1) { return 1; }
    }
    return 0;
}

typedef enum fx_texture_kind {
    FX_SHADOW, FX_GLOW, FX_RING, FX_VIGNETTE, FX_CRT, FX_CLOUD, FX_SMOKE, FX_GRAIN
} fx_texture_kind;

static float fx_smooth(float t)
{
    return t * t * (3.0f - 2.0f * t);
}

static float fx_cloud_noise(int x, int y, int cells)
{
    float u = (float)(x * cells) / 127.0f, v = (float)(y * cells) / 127.0f;
    int ix = (int)u, iy = (int)v;
    float sx = fx_smooth(u - (float)ix), sy = fx_smooth(v - (float)iy);
    int x0 = ix % cells, x1 = (ix + 1) % cells;
    int y0 = iy % cells, y1 = (iy + 1) % cells;
    float a = fx_random(fx_tile_seed(x0, y0) + (uint32_t)cells);
    float b = fx_random(fx_tile_seed(x1, y0) + (uint32_t)cells);
    float c = fx_random(fx_tile_seed(x0, y1) + (uint32_t)cells);
    float d = fx_random(fx_tile_seed(x1, y1) + (uint32_t)cells);
    float top = a + (b - a) * sx, bottom = c + (d - c) * sx;
    return top + (bottom - top) * sy;
}

static uint32_t fx_texture_pixel(fx_texture_kind kind, float dx, float dy, int x, int y)
{
    float r2 = dx * dx + dy * dy;
    uint32_t rgb = 0xFFFFFFu;
    float alpha = 255.0f;
    switch (kind) {
    case FX_SHADOW:
        rgb = 0x0A0C14u;
        alpha = expf(-r2 * 3.2f) * 190.0f;
        break;
    case FX_GLOW:
        alpha *= 0.55f * expf(-r2 * 9.0f) + 0.45f * powf(fmaxf(0.0f, 1.0f - sqrtf(r2)), 2.2f);
        break;
    case FX_RING: {
        float band = fx_unit(1.0f - fabsf(sqrtf(r2) - 0.68f) / 0.18f);
        alpha *= band * band * (3.0f - 2.0f * band);
        break;
    }
    case FX_VIGNETTE:
        rgb = 0;
        alpha = powf(fx_unit((sqrtf(r2) - 0.45f) / 0.65f), 1.8f) * 185.0f;
        break;
    case FX_CRT:
        rgb = (y & 1) ? 0xD4D8DCu : 0xFFFFFFu;
        break;
    case FX_CLOUD: {
        float noise = 0.62f * fx_cloud_noise(x, y, 4) + 0.27f * fx_cloud_noise(x, y, 8) +
                      0.11f * fx_cloud_noise(x, y, 16);
        rgb = 0;
        alpha = 95.0f * fx_smooth(fx_unit((noise - 0.27f) / 0.48f));
        break;
    }
    case FX_SMOKE: {
        float edge = fx_smooth(fx_unit(1.0f - r2));
        float swirl = sinf(13.0f * r2 + 5.0f * dx - 7.0f * dy);
        alpha = 255.0f * edge * (0.90f + 0.10f * swirl);
        break;
    }
    case FX_GRAIN: {
        float noise = fx_random(fx_tile_seed(x % 63, y % 63));
        rgb = (255u - (uint32_t)(4.0f * noise * noise + 0.5f)) * 0x010101u;
        break;
    }
    }
    return ((uint32_t)(alpha + 0.5f) << 24) | rgb;
}

int arc_gpu_fx_ensure_textures(arc_gpu_fx_state *fx, SDL_Renderer *ren)
{
    if (!fx || !ren) { return -1; }
    const struct {
        SDL_Texture **slot;
        int w, h;
        fx_texture_kind kind;
        SDL_BlendMode blend;
        SDL_ScaleMode filter;
    } textures[] = {
        { &fx->shadow_tex, 64, 32, FX_SHADOW, SDL_BLENDMODE_BLEND, SDL_ScaleModeLinear },
        { &fx->glow_tex, 64, 64, FX_GLOW, SDL_BLENDMODE_ADD, SDL_ScaleModeLinear },
        { &fx->ring_tex, 64, 32, FX_RING, SDL_BLENDMODE_BLEND, SDL_ScaleModeLinear },
        { &fx->vignette_tex, 256, 160, FX_VIGNETTE, SDL_BLENDMODE_BLEND, SDL_ScaleModeLinear },
        { &fx->crt_tex, 4, 4, FX_CRT, SDL_BLENDMODE_MOD, SDL_ScaleModeNearest },
        { &fx->cloud_tex, 128, 128, FX_CLOUD, SDL_BLENDMODE_BLEND, SDL_ScaleModeLinear },
        { &fx->smoke_tex, 64, 64, FX_SMOKE, SDL_BLENDMODE_BLEND, SDL_ScaleModeLinear },
        { &fx->grain_tex, 64, 64, FX_GRAIN, SDL_BLENDMODE_MOD, SDL_ScaleModeLinear }
    };
    for (size_t i = 0; i < sizeof textures / sizeof textures[0]; ++i) {
        if (*textures[i].slot) { continue; }
        int w = textures[i].w, h = textures[i].h;
        SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_STREAMING, w, h);
        if (!tex) { return -1; }

        void *pixels;
        int pitch;
        if (SDL_SetTextureBlendMode(tex, textures[i].blend) < 0 ||
            SDL_SetTextureScaleMode(tex, textures[i].filter) < 0 ||
            SDL_LockTexture(tex, NULL, &pixels, &pitch) < 0) {
            SDL_DestroyTexture(tex);
            return -1;
        }
        for (int y = 0; y < h; ++y) {
            float dy = (2.0f * (float)y + 1.0f) / (float)h - 1.0f;
            uint32_t *row = (uint32_t *)((uint8_t *)pixels + (size_t)y * (size_t)pitch);
            for (int x = 0; x < w; ++x) {
                float dx = (2.0f * (float)x + 1.0f) / (float)w - 1.0f;
                row[x] = fx_texture_pixel(textures[i].kind, dx, dy, x, y);
            }
        }
        SDL_UnlockTexture(tex);
        *textures[i].slot = tex;
    }
    return 0;
}

void arc_gpu_fx_sun_shadow_params(uint16_t time_of_day_min, int indoor,
                                  float *skew_x, float *skew_y, float *strength)
{
    float x = 0.0f, y = 0.0f, a = 0.52f;
    if (!indoor && (time_of_day_min == UINT16_MAX ||
                    (time_of_day_min >= 360u && time_of_day_min <= 1140u))) {
        float phase = time_of_day_min == UINT16_MAX ? 0.5f
            : ((float)time_of_day_min - 360.0f) / 780.0f;
        float elevation = sinf(FX_PI * phase);
        x = 1.15f * cosf(FX_PI * phase);
        y = 0.10f - 0.32f * elevation;
        a = 0.45f + 0.40f * elevation;
    }
    if (skew_x) { *skew_x = x; }
    if (skew_y) { *skew_y = y; }
    if (strength) { *strength = a; }
}

float arc_gpu_fx_update_roof_alpha(arc_gpu_fx_state *fx, const void *prov_ctx,
                                   uint64_t map_gen, int gx, int gy, int hidden)
{
    float target = hidden ? 0.0f : 1.0f;
    if (!fx) { return target; }
    if (fx->prov_ctx != prov_ctx || fx->map_gen != map_gen) {
        fx_clear_roofs(fx);
        fx->prov_ctx = prov_ctx;
        fx->map_gen = map_gen;
    }

    /* Probe for the tile or the first hole. A full table evicts its oldest tile. */
    size_t mask = ARC_GPU_ROOF_FADE_CAP - 1u;
    size_t start = fx_tile_seed(gx, gy) & mask;
    size_t slot = start, oldest = start;
    for (size_t i = 0; i < ARC_GPU_ROOF_FADE_CAP; ++i) {
        slot = (start + i) & mask;
        if (!fx->used[slot] || (fx->gx[slot] == gx && fx->gy[slot] == gy)) { break; }
        if (fx->stamp[slot] < fx->stamp[oldest]) { oldest = slot; }
        if (i + 1u == ARC_GPU_ROOF_FADE_CAP) { slot = oldest; }
    }

    float alpha = target;
    if (fx->used[slot] && fx->gx[slot] == gx && fx->gy[slot] == gy) {
        alpha = fx->alpha[slot] + (target - fx->alpha[slot]) * (5.0f * fx->dt_s);
        if (fabsf(alpha - target) <= 0.01f) { alpha = target; }
    }
    fx->used[slot] = 1;
    fx->gx[slot] = gx;
    fx->gy[slot] = gy;
    fx->alpha[slot] = alpha;
    fx->stamp[slot] = ++fx->seq;
    if (alpha > 0.01f && alpha < 0.99f) { fx->any_roof_fading = 1; }
    return alpha;
}

void arc_gpu_fx_blend_light_grid(arc_gpu_fx_state *fx, const void *prov_ctx,
                                 uint64_t map_gen, int cam_x, int cam_y,
                                 const arc_scene_light_grid *grid, uint32_t *out_argb)
{
    if (!fx || !grid || !out_argb) { return; }
    int w = grid->vw, h = grid->vh;
    fx->any_light_fading = 0;
    if (w <= 0 || w > ARC_SCENE_LIGHT_VW || h <= 0 || h > ARC_SCENE_LIGHT_VH) {
        fx->light_blend_valid = 0;
        return;
    }
    int snap = !fx->light_blend_valid || fx->light_w != w || fx->light_h != h ||
               fx->light_prov_ctx != prov_ctx || fx->light_map_gen != map_gen ||
               fx->light_cam_x != cam_x || fx->light_cam_y != cam_y;
    float blend = snap ? 1.0f : fminf(1.0f, fx->dt_s * 6.0f);
    const uint8_t *channels[] = { grid->vr, grid->vg, grid->vb };
#if defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__SSE2__)
    if (!snap) {
        int total = w * h * 3;
        int j = 0;
        for (; j + 4 <= total; j += 4) {
            float targets[4], values[4];
            for (int k = 0; k < 4; ++k) {
                int idx = j + k;
                targets[k] = channels[idx % 3][idx / 3];
            }
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
            float32x4_t target = vld1q_f32(targets);
            float32x4_t cur = vld1q_f32(&fx->light_f[j]);
            float32x4_t next = vaddq_f32(cur, vmulq_n_f32(vsubq_f32(target, cur), blend));
            uint32x4_t fading = vcgtq_f32(vabsq_f32(vsubq_f32(target, next)), vdupq_n_f32(1.0f));
            next = vbslq_f32(fading, next, target);
            vst1q_f32(&fx->light_f[j], next);
            vst1q_f32(values, next);
            uint32_t masks[4];
            vst1q_u32(masks, fading);
            if (masks[0] | masks[1] | masks[2] | masks[3]) { fx->any_light_fading = 1; }
#else
            __m128 target = _mm_loadu_ps(targets);
            __m128 cur = _mm_loadu_ps(&fx->light_f[j]);
            __m128 next = _mm_add_ps(cur, _mm_mul_ps(_mm_sub_ps(target, cur), _mm_set1_ps(blend)));
            __m128 diff = _mm_andnot_ps(_mm_set1_ps(-0.0f), _mm_sub_ps(target, next));
            __m128 fading = _mm_cmpgt_ps(diff, _mm_set1_ps(1.0f));
            next = _mm_or_ps(_mm_and_ps(fading, next), _mm_andnot_ps(fading, target));
            _mm_storeu_ps(&fx->light_f[j], next);
            _mm_storeu_ps(values, next);
            if (_mm_movemask_ps(fading)) { fx->any_light_fading = 1; }
#endif
            for (int k = 0; k < 4; ++k) {
                int idx = j + k, pixel = idx / 3, channel = idx % 3;
                uint32_t value = (uint32_t)(fminf(255.0f, fmaxf(0.0f, values[k])) + 0.5f);
                if (channel == 0) { out_argb[pixel] = 0xFF000000u; }
                out_argb[pixel] |= value << (16 - 8 * channel);
            }
        }
        for (; j < total; ++j) {
            int pixel = j / 3, channel = j % 3;
            float target = channels[channel][pixel];
            float cur = fx->light_f[j];
            float next = cur + (target - cur) * blend;
            if (fabsf(target - next) > 1.0f) { fx->any_light_fading = 1; }
            else { next = target; }
            fx->light_f[j] = next;
            if (channel == 0) { out_argb[pixel] = 0xFF000000u; }
            out_argb[pixel] |= (uint32_t)(fminf(255.0f, fmaxf(0.0f, next)) + 0.5f)
                               << (16 - 8 * channel);
        }
    } else
#endif
    for (int i = 0; i < w * h; ++i) {
        uint32_t argb = 0xFFu;
        for (int c = 0; c < 3; ++c) {
            float target = channels[c][i];
            float *cur = &fx->light_f[3 * i + c];
            float next = snap ? target : *cur + (target - *cur) * blend;
            if (fabsf(target - next) > 1.0f) {
                fx->any_light_fading = 1;
            } else {
                next = target;
            }
            *cur = next;
            argb = (argb << 8) | (uint32_t)(next + 0.5f);
        }
        out_argb[i] = argb;
    }
    fx->light_blend_valid = 1;
    fx->light_w = w;
    fx->light_h = h;
    fx->light_cam_x = cam_x;
    fx->light_cam_y = cam_y;
    fx->light_prov_ctx = prov_ctx;
    fx->light_map_gen = map_gen;
}

void arc_gpu_fx_light_flicker(uint32_t anim_time_ms, int32_t tx, int32_t ty,
                              float *intensity_mul, float *radius_mul)
{
    uint32_t seed = fx_tile_seed(tx, ty);
    float a = (float)(anim_time_ms % 2000u) * (FX_TAU / 2000.0f);
    float b = (float)(anim_time_ms % 625u) * (FX_TAU / 625.0f);
    float wave = 0.65f * sinf(a + FX_TAU * fx_random(seed)) +
                 0.35f * sinf(b + FX_TAU * fx_random(seed + 1u));
    if (intensity_mul) { *intensity_mul = 1.0f + 0.08f * wave; }
    if (radius_mul) { *radius_mul = 1.0f + 0.05f * wave; }
}

typedef struct fx_batch {
    arc_gpu_fx_state *fx;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    float sx, sy;
    size_t count;
} fx_batch;

static int fx_flush(fx_batch *batch)
{
    size_t count = batch->count;
    if (count == 0u) { return 0; }
    batch->count = 0;
    return SDL_RenderGeometry(batch->ren, batch->tex, batch->fx->vertices,
                              (int)(count * 4u), batch->fx->indices, (int)(count * 6u));
}

/* The two axes are half extents in logical pixels, before output scaling. */
static int fx_quad(fx_batch *batch, float x, float y, SDL_FPoint u, SDL_FPoint v,
                   SDL_Color color, uint8_t tail_alpha)
{
    if (batch->count == ARC_GPU_BATCH_MAX_QUADS && fx_flush(batch) < 0) { return -1; }
    SDL_Vertex *out = &batch->fx->vertices[batch->count++ * 4u];
    out[0] = (SDL_Vertex){ { (x - u.x - v.x) * batch->sx, (y - u.y - v.y) * batch->sy },
                           color, { 0.0f, 0.0f } };
    out[1] = (SDL_Vertex){ { (x + u.x - v.x) * batch->sx, (y + u.y - v.y) * batch->sy },
                           color, { 1.0f, 0.0f } };
    color.a = tail_alpha;
    out[2] = (SDL_Vertex){ { (x + u.x + v.x) * batch->sx, (y + u.y + v.y) * batch->sy },
                           color, { 1.0f, 1.0f } };
    out[3] = (SDL_Vertex){ { (x - u.x + v.x) * batch->sx, (y - u.y + v.y) * batch->sy },
                           color, { 0.0f, 1.0f } };
    return 0;
}

static int fx_sprite(fx_batch *batch, float x, float y, float rx, float ry, SDL_Color color)
{
    return fx_quad(batch, x, y, (SDL_FPoint){ rx, 0.0f }, (SDL_FPoint){ 0.0f, ry },
                   color, color.a);
}

int arc_gpu_fx_draw_shadows(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                            float scale_x, float scale_y,
                            const arc_gpu_shadow_item *items, size_t count,
                            float skew_x, float skew_y)
{
    if (!fx || !fx->shadow_tex || !items || !count) { return 0; }
    fx_batch batch = { fx, ren, fx->shadow_tex, scale_x, scale_y, 0 };
    for (size_t i = 0; i < count; ++i) {
        const arc_gpu_shadow_item *item = &items[i];
        float rx = item->w * 0.5f, ry = item->h * 0.5f;
        SDL_Color color = { 255, 255, 255, item->alpha };
        if (skew_x != 0.0f || skew_y != 0.0f) {
            float dx = rx * skew_x, dy = item->h * skew_y;
            SDL_Color cast = { 255, 255, 255, (uint8_t)(item->alpha / 2u) };
            if (fx_quad(&batch, item->x + dx, item->y + dy,
                        (SDL_FPoint){ rx, 0.0f }, (SDL_FPoint){ dx, ry + dy },
                        cast, cast.a) < 0) { return -1; }
        }
        if (fx_sprite(&batch, item->x, item->y, rx, ry, color) < 0) { return -1; }
    }
    return fx_flush(&batch);
}

int arc_gpu_fx_draw_glows(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                         float scale_x, float scale_y,
                         const arc_gpu_emissive_item *items, size_t count)
{
    if (count == 0u) { return 0; }
    /* Texture creation sets glow_tex to SDL_BLENDMODE_ADD. */
    if (!fx || !ren || !fx->glow_tex || !items) { return -1; }
    fx_batch batch = { fx, ren, fx->glow_tex, scale_x, scale_y, 0 };
    for (size_t i = 0; i < count; ++i) {
        const arc_gpu_emissive_item *item = &items[i];
        if (!(item->r > 0.0f) || !item->alpha) { continue; }
        SDL_Color color = { item->cr, item->cg, item->cb, item->alpha };
        if (fx_sprite(&batch, item->x, item->y, item->r, item->r, color) < 0) { return -1; }
    }
    return fx_flush(&batch);
}

static float fx_phase(uint32_t now, uint32_t period, uint32_t seed)
{
    return (float)((now % period + seed % period) % period) / (float)period;
}

static int fx_rain_pass(fx_batch *batch, float w, float h, uint32_t now,
                        int heavy, int ultra)
{
    for (unsigned layer = 0; layer < 2u; ++layer) {
        unsigned count = (heavy ? 48u : 26u) + layer * 12u + (ultra ? 12u : 0u);
        float slant = layer ? 0.33f : 0.23f;
        float length = layer ? 20.0f : 12.0f;
        for (unsigned i = 0; i < count; ++i) {
            uint32_t seed = fx_hash(layer * 256u + i + 1u);
            uint32_t period = (layer ? 590u : 900u) + seed % 270u;
            float phase = fx_phase(now, period, fx_hash(seed));
            const float impact = 0.78f;
            float x = fx_random(seed + 1u) * w;
            float y = (0.12f + 0.88f * fx_random(seed + 2u)) * h;
            if (batch->tex) {
                if (phase < impact) { continue; }
                float t = (phase - impact) / (1.0f - impact);
                float r = 2.0f + (layer ? 7.0f : 5.0f) * t;
                SDL_Color color = { 175, 205, 235, (uint8_t)(95.0f * (1.0f - t)) };
                if (fx_sprite(batch, x, y, r, r * 0.44f, color) < 0) { return -1; }
            } else {
                if (phase >= impact) { continue; }
                float fall = (y + length) * (1.0f - phase / impact);
                SDL_Color color = { 160, 192, 225, layer ? 148 : 91 };
                SDL_FPoint across = { layer ? 0.70f : 0.45f, -0.15f };
                SDL_FPoint along = { -slant * length * 0.5f, -length * 0.5f };
                if (fx_quad(batch, x - slant * fall + along.x, y - fall + along.y,
                            across, along, color, 0) < 0) { return -1; }
            }
        }
    }
    return fx_flush(batch);
}

static int fx_draw_rain(fx_batch *batch, float w, float h, uint32_t now, int heavy, int ultra)
{
    SDL_BlendMode previous;
    if (SDL_GetRenderDrawBlendMode(batch->ren, &previous) < 0 ||
        SDL_SetRenderDrawBlendMode(batch->ren, SDL_BLENDMODE_BLEND) < 0) { return -1; }
    int rc = fx_rain_pass(batch, w, h, now, heavy, ultra);
    if (SDL_SetRenderDrawBlendMode(batch->ren, previous) < 0 || rc < 0) { return -1; }
    batch->tex = batch->fx->ring_tex;
    return fx_rain_pass(batch, w, h, now, heavy, ultra);
}

static int fx_draw_embers(fx_batch *batch, float w, float h, uint32_t now)
{
    unsigned count = 0;
    for (size_t i = 0; i < batch->fx->emissive_count && count < 60u; ++i) {
        const arc_gpu_emissive_item *e = &batch->fx->emissives[i];
        if (e->cr <= e->cg || e->cg <= e->cb ||
            e->x < -16.0f || e->x > w + 16.0f || e->y < -8.0f || e->y > h + 40.0f) {
            continue;
        }
        batch->fx->has_live_fx = 1;
        for (unsigned j = 0; j < 5u && count < 60u; ++j, ++count) {
            uint32_t seed = fx_hash((uint32_t)i * 5u + j + 1u);
            float t = fx_phase(now, 950u + seed % 650u, fx_hash(seed));
            float sway = sinf(t * FX_TAU + FX_TAU * fx_random(seed + 1u));
            float x = e->x + 5.0f * sway + (fx_random(seed + 2u) - 0.5f) * 10.0f * t;
            float y = e->y - t * (16.0f + 23.0f * fx_random(seed + 3u));
            float r = 1.3f + 1.3f * (1.0f - t);
            SDL_Color color = { 255, 164, 64, (uint8_t)(e->alpha * sinf(t * FX_PI)) };
            if (fx_sprite(batch, x, y, r, r, color) < 0) { return -1; }
        }
    }
    return 0;
}

static int fx_draw_motes(fx_batch *batch, float w, float h, uint32_t now, int night, int ultra)
{
    unsigned count = ultra ? 32u : 18u;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t seed = fx_hash(i + 4096u);
        float phase = FX_TAU * fx_phase(now, 4800u + seed % 6500u, seed);
        float drift = night ? 14.0f : 8.0f;
        float x = fx_random(seed + 1u) * w + drift * sinf(phase);
        float y = fx_random(seed + 2u) * h + drift * 0.65f * cosf(phase);
        float pulse = 0.5f + 0.5f * sinf(phase * (night ? 3.0f : 1.0f));
        float r = night ? 2.0f + 1.8f * pulse : 1.5f + fx_random(seed + 3u);
        SDL_Color color = night ? (SDL_Color){ 200, 247, 110, (uint8_t)(18.0f + 215.0f * pulse * pulse) }
                                : (SDL_Color){ 255, 230, 170, (uint8_t)(28.0f + 66.0f * pulse) };
        if (fx_sprite(batch, x, y, r, r, color) < 0) { return -1; }
    }
    batch->fx->has_live_fx = 1;
    return 0;
}

static int fx_tile_visible(const arc_scene *sc, int32_t tx, int32_t ty);

static int fx_draw_bursts(fx_batch *batch, const arc_scene *sc, arc_coop_cam cam,
                          float sub_x, float sub_y, const arc_gpu_frame_overlays *ov)
{
    static const uint32_t colors[] = {
        0xFFFFCB79u, 0xFFFF712Eu, 0xFFBD89FFu, 0xFF8FCFFFu, 0xFF80FFA0u
    };
    static const unsigned sparks[] = { 8u, 11u, 12u, 14u, 10u };
    int tw, th;
    arc_scene_proj_dims(&sc->proj, &tw, &th);
    for (size_t i = 0; i < ov->fx_burst_count && i < ARC_GPU_MAX_BURSTS; ++i) {
        const arc_gpu_burst *burst = &ov->fx_bursts[i];
        if (burst->age_ms >= burst->dur_ms) { continue; }
        if (!fx_tile_visible(sc, burst->tx, burst->ty)) { continue; }
        unsigned kind = burst->kind < sizeof colors / sizeof colors[0] ? burst->kind : 0u;
        uint32_t argb = burst->argb ? burst->argb : colors[kind];
        uint8_t alpha = (uint8_t)(argb >> 24);
        if (!alpha) { continue; }

        int sx, sy;
        arc_scene_tile_to_screen(&sc->proj, cam, burst->tx, burst->ty,
                                 sc->proj.iso_mode ? 0 : tw / 2,
                                 sc->proj.iso_mode ? 0 : th / 2, &sx, &sy);
        float x = (float)sx + sub_x, y = (float)sy + sub_y - 10.0f;
        float t = (float)burst->age_ms / (float)burst->dur_ms;
        float fade = 1.0f - t;
        SDL_Color color = { (uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb,
                            (uint8_t)(alpha * fade * fade) };
        float r = 9.0f + 28.0f * t;
        if (fx_sprite(batch, x, y, r, r, color) < 0) { return -1; }

        uint32_t seed = fx_tile_seed(burst->tx, burst->ty) + kind;
        color.a = (uint8_t)(alpha * fade);
        for (unsigned j = 0; j < sparks[kind]; ++j) {
            float angle = FX_TAU * ((float)j + fx_random(seed + j)) / (float)sparks[kind];
            float dx = cosf(angle), dy = sinf(angle);
            float distance = 4.0f + t * (2.0f - t) * (15.0f + 32.0f * fx_random(seed + j + 16u));
            float streak = 2.0f + 4.0f * fade;
            if (fx_quad(batch, x + dx * distance, y + dy * distance * 0.65f + 8.0f * t * t,
                        (SDL_FPoint){ dx * streak, dy * streak },
                        (SDL_FPoint){ -dy * 1.6f, dx * 1.6f }, color, color.a) < 0) { return -1; }
        }
        batch->fx->has_live_fx = 1;
    }
    return 0;
}

int arc_gpu_fx_draw_atmosphere(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                              int render_w, int render_h, float scale_x, float scale_y,
                              float cam_sub_x, float cam_sub_y, const arc_scene *sc,
                              arc_coop_cam cam, uint32_t anim_time_ms,
                              const arc_gpu_frame_overlays *ov, int ultra)
{
    /* Call only at ARC_GPU_QUALITY_ENHANCED or higher. */
    if (!fx || !ren || !sc || render_w <= 0 || render_h <= 0) { return -1; }
    int outdoor = !ov || !ov->indoor;
    int rain = outdoor && ov && ov->weather_kind;
    int motes = outdoor && !rain;
    int bursts = ov && ov->fx_bursts && ov->fx_burst_count;
    if ((motes || fx->emissive_count || bursts) && !fx->glow_tex) { return -1; }
    float w = (float)render_w, h = (float)render_h;
    fx_batch batch = { fx, ren, NULL, scale_x, scale_y, 0 };
    if (rain) {
        if (!fx->ring_tex ||
            fx_draw_rain(&batch, w, h, anim_time_ms, ov->weather_kind >= 2u, ultra) < 0) {
            return -1;
        }
        fx->has_live_fx = 1;
    }
    batch.tex = fx->glow_tex;
    if (fx_draw_embers(&batch, w, h, anim_time_ms) < 0) { return -1; }
    if (motes) {
        uint16_t minute = ov ? ov->time_of_day_min : UINT16_MAX;
        int night = minute != UINT16_MAX && (minute < 360u || minute > 1140u);
        if (fx_draw_motes(&batch, w, h, anim_time_ms, night, ultra) < 0) { return -1; }
    }
    if (bursts && fx_draw_bursts(&batch, sc, cam, cam_sub_x, cam_sub_y, ov) < 0) { return -1; }
    return fx_flush(&batch);
}

typedef struct fx_view {
    const arc_scene *sc;
    arc_coop_cam cam;
    float w, h, sub_x, sub_y;
    int tw, th;
} fx_view;

static fx_view fx_make_view(const arc_scene *sc, arc_coop_cam cam, int w, int h,
                            float sub_x, float sub_y)
{
    fx_view view = { sc, cam, (float)w, (float)h, sub_x, sub_y, 0, 0 };
    arc_scene_proj_dims(&sc->proj, &view.tw, &view.th);
    return view;
}

static SDL_FPoint fx_project(const fx_view *view, int32_t tx, int32_t ty, int ox, int oy)
{
    int sx, sy;
    arc_scene_tile_to_screen(&view->sc->proj, view->cam, tx, ty, ox, oy, &sx, &sy);
    return (SDL_FPoint){ (float)sx + view->sub_x, (float)sy + view->sub_y };
}

static SDL_FPoint fx_tile_center(const fx_view *view, int32_t tx, int32_t ty)
{
    int iso = view->sc->proj.iso_mode;
    return fx_project(view, tx, ty, iso ? 0 : view->tw / 2, view->th / 2);
}

static int fx_tile_visible(const arc_scene *sc, int32_t tx, int32_t ty)
{
    return !sc->enable_fow || !sc->fow || arc_fow_tile_state(sc->fow, tx, ty) == ARC_FOW_VISIBLE;
}

static int fx_beam_segment_visible(const fx_view *view, SDL_FPoint mid,
                                   SDL_FPoint axis, SDL_FPoint along)
{
    if (!view->sc->enable_fow || !view->sc->fow) { return 1; }

    float slen = 2.0f * sqrtf(along.x * along.x + along.y * along.y);
    if (!isfinite(slen) || slen > 65536.0f) { return 0; }
    float raw = slen / 16.0f;
    int steps = raw >= 64.0f ? 64 : (raw < 1.0f ? 1 : (int)ceilf(raw));
    for (int i = 0; i <= steps; ++i) {
        float t = -1.0f + 2.0f * (float)i / (float)steps;
        for (int j = -1; j <= 1; ++j) {
            SDL_FPoint pt = { mid.x + t * along.x + (float)j * axis.x,
                              mid.y + t * along.y + (float)j * axis.y };
            float sx = pt.x - view->sub_x, sy = pt.y - view->sub_y;
            if (!isfinite(sx) || !isfinite(sy) || sx < -1e6f || sx > 1e6f ||
                sy < -1e6f || sy > 1e6f) { return 0; }
            int tx, ty;
            int rc = arc_scene_screen_to_tile(&view->sc->proj, view->cam,
                                              (int)lroundf(sx), (int)lroundf(sy), &tx, &ty);
            if (rc != 0 || !fx_tile_visible(view->sc, tx, ty)) { return 0; }
        }
    }
    return 1;
}

static int fx_in_view(const fx_view *view, SDL_FPoint p, float margin)
{
    return p.x >= -margin && p.x <= view->w + margin &&
           p.y >= -margin && p.y <= view->h + margin;
}

static int fx_clip_seg_to_view(const fx_view *view, SDL_FPoint p0, SDL_FPoint p1,
                               float margin, SDL_FPoint *c0, SDL_FPoint *c1)
{
    float start[2] = { p0.x, p0.y };
    float delta[2] = { p1.x - p0.x, p1.y - p0.y };
    float high[2] = { view->w + margin, view->h + margin };
    float lo = 0.0f, hi = 1.0f;
    for (int i = 0; i < 2; ++i) {
        if (!isfinite(start[i]) || !isfinite(delta[i]) || !isfinite(high[i])) { return 0; }
        if (delta[i] == 0.0f) {
            if (start[i] < -margin || start[i] > high[i]) { return 0; }
        } else {
            float a = (-margin - start[i]) / delta[i];
            float b = (high[i] - start[i]) / delta[i];
            if (a > b) { float t = a; a = b; b = t; }
            if (a > lo) { lo = a; }
            if (b < hi) { hi = b; }
            if (lo > hi) { return 0; }
        }
    }
    *c0 = (SDL_FPoint){ p0.x + lo * delta[0], p0.y + lo * delta[1] };
    *c1 = (SDL_FPoint){ p0.x + hi * delta[0], p0.y + hi * delta[1] };
    return 1;
}

static int fx_draw_world_tiles(fx_batch *batch, const fx_view *view, float min_size,
                               float drift_x, float drift_y, uint8_t alpha)
{
    const arc_scene_proj *proj = &view->sc->proj;
    double cx = view->cam.x, cy = view->cam.y;
    double world_x = proj->iso_mode ? (cy - cx) * (view->tw / 2) : cx * view->tw;
    double world_y = proj->iso_mode ? (cx + cy) * (view->th / 2) : cy * view->th;
    float size = fmaxf(min_size, fmaxf(view->w, view->h));
    double phase_x = fmod(world_x - proj->origin_x_px - view->sub_x - drift_x * size, size);
    double phase_y = fmod(world_y - proj->origin_y_px - view->sub_y - drift_y * size, size);
    float x0 = (float)(phase_x < 0.0 ? -phase_x - size : -phase_x);
    float y0 = (float)(phase_y < 0.0 ? -phase_y - size : -phase_y);
    SDL_Color color = { 255, 255, 255, alpha };
    for (float y = y0; y < view->h; y += size) {
        for (float x = x0; x < view->w; x += size) {
            float cx0 = fmaxf(x, 0.0f), cy0 = fmaxf(y, 0.0f);
            float cx1 = fminf(x + size, view->w), cy1 = fminf(y + size, view->h);
            if (cx1 <= cx0 || cy1 <= cy0) { continue; }
            float u0 = (cx0 - x) / size, v0 = (cy0 - y) / size;
            float u1 = (cx1 - x) / size, v1 = (cy1 - y) / size;
            if (batch->count == ARC_GPU_BATCH_MAX_QUADS && fx_flush(batch) < 0) { return -1; }
            SDL_Vertex *out = &batch->fx->vertices[batch->count++ * 4u];
            out[0] = (SDL_Vertex){ { cx0 * batch->sx, cy0 * batch->sy }, color, { u0, v0 } };
            out[1] = (SDL_Vertex){ { cx1 * batch->sx, cy0 * batch->sy }, color, { u1, v0 } };
            out[2] = (SDL_Vertex){ { cx1 * batch->sx, cy1 * batch->sy }, color, { u1, v1 } };
            out[3] = (SDL_Vertex){ { cx0 * batch->sx, cy1 * batch->sy }, color, { u0, v1 } };
        }
    }
    return fx_flush(batch);
}

static int fx_draw_decals(fx_batch *batch, const fx_view *view, const arc_gpu_frame_overlays *ov)
{
    static const SDL_Color colors[] = {
        { 29, 23, 21, 100 }, { 51, 30, 24, 164 }, { 38, 124, 132, 144 }, { 95, 55, 134, 152 }
    };
    if (!ov || !ov->decals || !ov->decal_count) { return 0; }
    if (!batch->tex) { return -1; }
    for (size_t i = 0; i < ov->decal_count && i < ARC_GPU_MAX_DECALS; ++i) {
        const arc_gpu_decal *decal = &ov->decals[i];
        if (decal->age_ms >= decal->dur_ms || decal->kind >= sizeof colors / sizeof *colors ||
            !fx_tile_visible(view->sc, decal->tx, decal->ty)) { continue; }
        SDL_FPoint p = fx_tile_center(view, decal->tx, decal->ty);
        if (!fx_in_view(view, p, 20.0f)) { continue; }
        SDL_Color color = colors[decal->kind];
        color.a = (uint8_t)(color.a * (1.0f - (float)decal->age_ms / decal->dur_ms));
        float rx = decal->kind ? 18.0f : 5.0f, ry = decal->kind ? 9.0f : 3.0f;
        if (fx_sprite(batch, p.x, p.y, rx, ry, color) < 0) { return -1; }
        batch->fx->has_live_fx = 1;
    }
    return fx_flush(batch);
}

static int fx_draw_water(fx_batch *batch, const fx_view *view, uint32_t now)
{
    arc_gpu_fx_state *fx = batch->fx;
    for (size_t i = 0; i < fx->water_count; ++i) {
        arc_gpu_water_pt pt = fx->water_pts[i];
        if (!fx_tile_visible(view->sc, pt.tx, pt.ty)) { continue; }
        SDL_FPoint p = fx_tile_center(view, pt.tx, pt.ty);
        if (!fx_in_view(view, p, 24.0f)) { continue; }
        float phase = FX_TAU * fx_phase(now, 2400u, fx_tile_seed(pt.tx, pt.ty));
        SDL_Color color = { 164, 222, 255, (uint8_t)(28.0f + 16.0f * sinf(phase)) };
        if (fx_sprite(batch, p.x + 8.0f * cosf(phase), p.y + 3.0f * sinf(phase),
                      12.0f, 3.0f, color) < 0) { return -1; }
        fx->has_live_fx = 1;
    }
    return 0;
}

static int fx_draw_light_extras(fx_batch *batch, const fx_view *view, uint32_t now,
                                const arc_gpu_frame_overlays *ov, int smoke)
{
    const arc_scene *sc = view->sc;
    if (!sc->enable_lighting) { return 0; }
    size_t dynamic_count = ov && ov->dyn_lights ? ov->dyn_light_count : 0u;
    size_t counts[] = {
        dynamic_count < ARC_GPU_MAX_DYN_LIGHTS ? dynamic_count : ARC_GPU_MAX_DYN_LIGHTS,
        sc->prov.light_count && sc->prov.light_at ? sc->prov.light_count(sc->prov.ctx) : 0u
    };
    unsigned drawn = 0, cap = smoke ? 28u : ARC_GPU_MAX_EMISSIVES;
    for (size_t source = 0; source < sizeof counts / sizeof *counts && drawn < cap; ++source) {
        for (size_t i = 0; i < counts[source] && drawn < cap; ++i) {
            arc_scene_light light;
            if (source == 0u) {
                light = ov->dyn_lights[i];
            } else if (sc->prov.light_at(sc->prov.ctx, i, &light) != 0) {
                continue;
            }
            if (!(light.r | light.g | light.b) || !fx_tile_visible(sc, light.tx, light.ty)) { continue; }
            /* The light descriptor has no fire type. Match warm orange sources. */
            if (smoke && !(light.r >= 96u && light.r > light.g &&
                           light.g > light.b && light.r >= light.b + 32u)) { continue; }

            SDL_FPoint p = fx_project(view, light.tx, light.ty, light.offset_x, light.offset_y);
            if (!fx_in_view(view, p, smoke ? 74.0f : 24.0f)) { continue; }
            if (!batch->tex) { return -1; }
            uint32_t seed = fx_tile_seed(light.tx, light.ty);
            float phase = fx_phase(now, smoke ? 2400u : 1700u, seed);
            if (smoke) {
                for (unsigned j = 0; j < 3u && drawn < cap; ++j, ++drawn) {
                    float t = phase + (float)j / 3.0f;
                    t -= floorf(t);
                    float x = p.x + (5.0f + 9.0f * t) * sinf(FX_TAU * t + FX_TAU * fx_random(seed));
                    float y = p.y - 8.0f - 52.0f * t;
                    float r = 7.0f + 12.0f * t;
                    SDL_Color color = { 129, 121, 113, (uint8_t)(38.0f * sinf(FX_PI * t)) };
                    if (fx_sprite(batch, x, y, r, r * 0.78f, color) < 0) { return -1; }
                }
            } else {
                float strength = arc_gpu_fx_is_near_water(batch->fx, light.tx, light.ty) ? 42.0f : 29.0f;
                SDL_Color color = { light.r, light.g, light.b,
                                    (uint8_t)(strength * (0.65f + 0.35f * sinf(FX_TAU * phase))) };
                if (fx_sprite(batch, p.x + 5.0f * cosf(FX_TAU * phase), p.y + 9.0f,
                              21.0f, 4.0f, color) < 0) { return -1; }
                ++drawn;
            }
            batch->fx->has_live_fx = 1;
        }
    }
    return 0;
}

int arc_gpu_fx_draw_ground_extras(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                                 int render_w, int render_h, float scale_x, float scale_y,
                                 float cam_sub_x, float cam_sub_y, const arc_scene *sc,
                                 arc_coop_cam cam, uint32_t anim_time_ms,
                                 const arc_gpu_frame_overlays *ov, int ultra)
{
    if (!fx || !ren || !sc || render_w <= 0 || render_h <= 0) { return -1; }
    fx_view view = fx_make_view(sc, cam, render_w, render_h, cam_sub_x, cam_sub_y);
    fx_batch batch = { fx, ren, fx->grain_tex, scale_x, scale_y, 0 };
    if (ultra && (!batch.tex || fx_draw_world_tiles(&batch, &view, 512.0f, 0.0f, 0.0f, 255) < 0)) {
        return -1;
    }
    batch.tex = fx->smoke_tex;
    if (fx_draw_decals(&batch, &view, ov) < 0) { return -1; }
    batch.tex = fx->glow_tex;
    if (fx->water_count && (!batch.tex || fx_draw_water(&batch, &view, anim_time_ms) < 0)) { return -1; }
    if (ov && ov->weather_kind > 0u && !ov->indoor &&
        fx_draw_light_extras(&batch, &view, anim_time_ms, ov, 0) < 0) { return -1; }
    return fx_flush(&batch);
}

int arc_gpu_fx_draw_clouds_and_beams(arc_gpu_fx_state *fx, SDL_Renderer *ren,
                                    int render_w, int render_h, float scale_x, float scale_y,
                                    float cam_sub_x, float cam_sub_y, const arc_scene *sc,
                                    arc_coop_cam cam, uint32_t anim_time_ms,
                                    const arc_gpu_frame_overlays *ov, int ultra)
{
    if (!fx || !ren || !sc || render_w <= 0 || render_h <= 0) { return -1; }
    fx_view view = fx_make_view(sc, cam, render_w, render_h, cam_sub_x, cam_sub_y);
    int outdoor = !ov || !ov->indoor;
    uint16_t tod = ov ? ov->time_of_day_min : UINT16_MAX;
    int daytime = tod == UINT16_MAX || (tod >= 360u && tod <= 1140u);
    uint8_t weather = ov ? ov->weather_kind : 0u;
    fx_batch batch = { fx, ren, NULL, scale_x, scale_y, 0 };

    if (outdoor && daytime) {
        if (!fx->cloud_tex) { return -1; }
        batch.tex = fx->cloud_tex;
        float drift_x = (float)(anim_time_ms % 60000u) / 60000.0f;
        float drift_y = (float)(anim_time_ms % 225000u) / 225000.0f;
        uint8_t alpha = weather > 0u ? 68u : (ultra ? 46u : 38u);
        if (fx_draw_world_tiles(&batch, &view, 768.0f, drift_x, drift_y, alpha) < 0) { return -1; }
        fx->has_live_fx = 1;
    }

    batch.tex = fx->smoke_tex;
    if (fx_draw_light_extras(&batch, &view, anim_time_ms, ov, 1) < 0 ||
        fx_flush(&batch) < 0) { return -1; }

    if (outdoor && weather == 0u && tod != UINT16_MAX &&
        ((tod >= 360u && tod <= 540u) || (tod >= 960u && tod <= 1140u))) {
        if (!fx->glow_tex) { return -1; }
        batch.tex = fx->glow_tex;
        int is_dawn = tod <= 540u;
        float phase = is_dawn ? (float)(tod - 360u) / 180.0f : (float)(tod - 960u) / 180.0f;
        float env = sinf(FX_PI * phase);
        float slant = is_dawn ? 0.42f : -0.42f;
        SDL_FPoint v = { slant * view.h * 0.65f, view.h * 0.65f };
        SDL_Color color = { 255, 215, 130, (uint8_t)(env * (ultra ? 38.0f : 28.0f)) };
        unsigned rays = ultra ? 4u : 3u;
        for (unsigned i = 0; i < rays; ++i) {
            float x = view.w * (0.20f + 0.60f * ((float)i + 0.5f) / (float)rays);
            SDL_FPoint u = { view.w * (0.045f + 0.015f * (float)(i & 1u)), 0.0f };
            if (fx_quad(&batch, x, view.h * 0.45f, u, v, color, 0u) < 0) { return -1; }
        }
        if (fx_flush(&batch) < 0) { return -1; }
        fx->has_live_fx = 1;
    }

    if (outdoor && weather >= 2u) {
        uint32_t pm = anim_time_ms % 7500u;
        float flash = 0.0f;
        if (pm < 90u) {
            flash = 1.0f - (float)pm / 90.0f;
        } else if (pm >= 130u && pm < 240u) {
            flash = 0.72f * (1.0f - (float)(pm - 130u) / 110.0f);
        }
        if (flash > 0.0f) {
            if (!fx->glow_tex) { return -1; }
            batch.tex = fx->glow_tex;
            SDL_Color color = { 190, 220, 255, (uint8_t)(75.0f * flash) };
            if (fx_sprite(&batch, view.w * 0.5f, view.h * 0.5f,
                          view.w * 0.75f, view.h * 0.75f, color) < 0 ||
                fx_flush(&batch) < 0) { return -1; }
        }
        fx->has_live_fx = 1;
    }

    if (ov && ov->beams && ov->beam_count > 0u) {
        if (!fx->glow_tex) { return -1; }
        batch.tex = fx->glow_tex;
        for (size_t i = 0; i < ov->beam_count && i < ARC_GPU_MAX_BEAMS; ++i) {
            const arc_gpu_beam_arc *b = &ov->beams[i];
            if (b->age_ms >= b->dur_ms) { continue; }
            SDL_FPoint p0 = fx_tile_center(&view, b->from_tx, b->from_ty);
            SDL_FPoint p1 = fx_tile_center(&view, b->to_tx, b->to_ty);
            SDL_FPoint c0, c1;
            if (!fx_clip_seg_to_view(&view, p0, p1, 64.0f, &c0, &c1)) { continue; }
            p0 = c0;
            p1 = c1;

            float fade = 1.0f - (float)b->age_ms / (float)b->dur_ms;
            float dx = p1.x - p0.x, dy = p1.y - p0.y;
            float len = sqrtf(dx * dx + dy * dy);
            if (len < 1.0f) { continue; }
            float nx = -dy / len, ny = dx / len;
            float jitter = fminf(28.0f, len * 0.28f);
            uint32_t seed = (uint32_t)i * 31u + (anim_time_ms / 50u) * 97u;
            SDL_FPoint pts[8];
            pts[0] = p0;
            pts[7] = p1;
            for (unsigned k = 1; k < 7u; ++k) {
                float t = (float)k / 7.0f;
                float offset = (fx_random(fx_hash(seed + (uint32_t)k)) - 0.5f) * jitter;
                pts[k] = (SDL_FPoint){ p0.x + dx * t + nx * offset,
                                      p0.y + dy * t + ny * offset };
            }

            SDL_Color outer = { 95, 195, 255, (uint8_t)(210.0f * fade) };
            if (b->argb) {
                outer = (SDL_Color){ (uint8_t)(b->argb >> 16), (uint8_t)(b->argb >> 8),
                                     (uint8_t)b->argb, (uint8_t)((float)(b->argb >> 24) * fade) };
            }
            SDL_Color core = { 235, 248, 255, (uint8_t)(255.0f * fade) };
            for (unsigned k = 0; k < 7u; ++k) {
                SDL_FPoint along = { (pts[k + 1u].x - pts[k].x) * 0.5f,
                                     (pts[k + 1u].y - pts[k].y) * 0.5f };
                SDL_FPoint mid = { pts[k].x + along.x, pts[k].y + along.y };
                float slen = sqrtf(along.x * along.x + along.y * along.y);
                if (slen == 0.0f) { continue; }
                SDL_FPoint perp = { -along.y / slen, along.x / slen };
                SDL_FPoint outer_axis = { perp.x * 5.5f, perp.y * 5.5f };
                SDL_FPoint core_axis = { perp.x * 1.8f, perp.y * 1.8f };
                if (!fx_beam_segment_visible(&view, mid, outer_axis, along)) { continue; }
                if (fx_quad(&batch, mid.x, mid.y, outer_axis, along, outer, outer.a) < 0 ||
                    fx_quad(&batch, mid.x, mid.y, core_axis, along, core, core.a) < 0) { return -1; }
                fx->has_live_fx = 1;
            }
        }
        if (fx_flush(&batch) < 0) { return -1; }
    }
    return 0;
}

void arc_gpu_fx_record_emissive(arc_gpu_fx_state *fx, float x, float y, float r,
                               uint8_t cr, uint8_t cg, uint8_t cb, uint8_t alpha)
{
    if (!fx || !(r > 0.0f) || !alpha || fx->emissive_count >= ARC_GPU_MAX_EMISSIVES) { return; }
    fx->emissives[fx->emissive_count++] = (arc_gpu_emissive_item){ x, y, r, cr, cg, cb, alpha };
}

int arc_gpu_fx_needs_redraw(const arc_gpu_fx_state *fx)
{
    return fx && (fx->any_roof_fading || fx->any_light_fading || fx->has_live_fx);
}
