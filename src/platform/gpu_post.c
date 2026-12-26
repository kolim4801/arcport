/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/gpu_post.h"

#include <stdlib.h>

#define POST_MAX_EMISSIVES 96u

struct arc_gpu_post_state {
    SDL_Texture *bloom_a, *bloom_b;
    int bw, bh;
    int failed;
    SDL_Texture *crt_screen_tex;
    int crt_h;
};

arc_gpu_post_state *arc_gpu_post_create(void)
{
    return calloc(1, sizeof(arc_gpu_post_state));
}

static void post_free_fbo(arc_gpu_post_state *p)
{
    if (p->bloom_a) { SDL_DestroyTexture(p->bloom_a); }
    if (p->bloom_b) { SDL_DestroyTexture(p->bloom_b); }
    p->bloom_a = NULL;
    p->bloom_b = NULL;
    p->bw = 0;
    p->bh = 0;
}

void arc_gpu_post_reset(arc_gpu_post_state *p)
{
    if (!p) { return; }
    post_free_fbo(p);
    if (p->crt_screen_tex) { SDL_DestroyTexture(p->crt_screen_tex); }
    p->crt_screen_tex = NULL;
    p->crt_h = 0;
    p->failed = 0;
}

void arc_gpu_post_destroy(arc_gpu_post_state *p)
{
    if (!p) { return; }
    arc_gpu_post_reset(p);
    free(p);
}

static SDL_Texture *post_create_fbo(SDL_Renderer *ren, int w, int h)
{
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_TARGET, w, h);
    if (!tex) { return NULL; }
    if (SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear) < 0 ||
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE) < 0) {
        SDL_DestroyTexture(tex);
        return NULL;
    }
    return tex;
}

static int post_ensure_fbo(arc_gpu_post_state *p, SDL_Renderer *ren, int render_w, int render_h)
{
    int bw = render_w / 4;
    int bh = render_h / 4;
    if (bw < 64) { bw = 64; }
    if (bh < 48) { bh = 48; }
    if (p->bw == bw && p->bh == bh) { return 0; }

    post_free_fbo(p);
    p->bloom_a = post_create_fbo(ren, bw, bh);
    if (p->bloom_a) { p->bloom_b = post_create_fbo(ren, bw, bh); }
    if (!p->bloom_b) {
        post_free_fbo(p);
        p->failed = 1;
        return -1;
    }
    p->bw = bw;
    p->bh = bh;
    return 0;
}

static int post_emissive_visible(arc_gpu_emissive_item item, int w, int h)
{
    return item.alpha && item.r > 0.0f &&
           item.x + item.r > 0.0f && item.x - item.r < (float)w &&
           item.y + item.r > 0.0f && item.y - item.r < (float)h;
}

static size_t post_gather_emissives(arc_gpu_emissive_item items[POST_MAX_EMISSIVES],
                                    const arc_gpu_fx_state *fx, const arc_scene *sc,
                                    arc_coop_cam cam, float sub_x, float sub_y,
                                    int w, int h, uint32_t anim_time_ms,
                                    const arc_gpu_frame_overlays *ov)
{
    static const uint32_t burst_colors[] = {
        0xFFFFCB79u, 0xFFFF712Eu, 0xFFBD89FFu, 0xFF8FCFFFu, 0xFF80FFA0u
    };
    size_t n = 0;
    int iso = sc->proj.iso_mode;

    /* Keep room for transient sources when many map lights are visible. */
    for (size_t i = 0; i < fx->emissive_count && i < ARC_GPU_MAX_EMISSIVES &&
                       n < POST_MAX_EMISSIVES; ++i) {
        if (post_emissive_visible(fx->emissives[i], w, h)) { items[n++] = fx->emissives[i]; }
    }
    if (ov && ov->fx_bursts) {
        int tw, th;
        arc_scene_proj_dims(&sc->proj, &tw, &th);
        for (size_t i = 0; i < ov->fx_burst_count && i < ARC_GPU_MAX_BURSTS &&
                           n < POST_MAX_EMISSIVES; ++i) {
            const arc_gpu_burst *burst = &ov->fx_bursts[i];
            if (burst->age_ms >= burst->dur_ms) { continue; }
            if (sc->enable_fow && sc->fow &&
                arc_fow_tile_state(sc->fow, burst->tx, burst->ty) != ARC_FOW_VISIBLE) { continue; }
            unsigned kind = burst->kind < sizeof burst_colors / sizeof *burst_colors
                ? burst->kind : 0u;
            uint32_t argb = burst->argb ? burst->argb : burst_colors[kind];
            float t = (float)burst->age_ms / (float)burst->dur_ms;
            float fade = 1.0f - t;
            int x, y;
            arc_scene_tile_to_screen(&sc->proj, cam, burst->tx, burst->ty,
                                     iso ? 0 : tw / 2, iso ? 0 : th / 2, &x, &y);
            arc_gpu_emissive_item item = {
                (float)x + sub_x, (float)y + sub_y, 45.0f + 65.0f * t,
                (uint8_t)(argb >> 16), (uint8_t)(argb >> 8), (uint8_t)argb,
                (uint8_t)((float)(argb >> 24) * fade * fade)
            };
            if (post_emissive_visible(item, w, h)) { items[n++] = item; }
        }
    }
    if (!sc->enable_lighting) { return n; }

    size_t dynamic_count = ov && ov->dyn_lights ? ov->dyn_light_count : 0u;
    size_t static_count = sc->prov.light_count && sc->prov.light_at
        ? sc->prov.light_count(sc->prov.ctx) : 0u;
    const size_t counts[] = { dynamic_count, static_count };
    for (size_t source = 0; source < sizeof counts / sizeof *counts; ++source) {
        int is_static = source == 1u;
        for (size_t i = 0; i < counts[source] && n < POST_MAX_EMISSIVES; ++i) {
            arc_scene_light light;
            if (is_static) {
                if (sc->prov.light_at(sc->prov.ctx, i, &light) != 0) { continue; }
                if (sc->enable_fow && sc->fow &&
                    arc_fow_tile_state(sc->fow, light.tx, light.ty) == ARC_FOW_UNSEEN) { continue; }
            } else {
                light = ov->dyn_lights[i];
                if (sc->enable_fow && sc->fow &&
                    arc_fow_tile_state(sc->fow, light.tx, light.ty) != ARC_FOW_VISIBLE) { continue; }
            }
            if ((light.flags & ARC_SCENE_LIGHT_FLAG_NO_HALO) != 0u) { continue; }
            if ((light.r | light.g | light.b) == 0) { continue; }

            int x, y;
            arc_scene_tile_to_screen(&sc->proj, cam, light.tx, light.ty,
                                     light.offset_x, light.offset_y, &x, &y);
            float r = is_static ? (iso ? 96.0f : 60.0f) : (iso ? 88.0f : 56.0f);
            arc_gpu_emissive_item item = {
                (float)x + sub_x, (float)y + sub_y + (iso ? 20.0f : 0.0f), r,
                light.r, light.g, light.b, 58
            };
            if (!post_emissive_visible(item, w, h)) { continue; }
            if (is_static) {
                float imul;
                arc_gpu_fx_light_flicker(anim_time_ms, light.tx, light.ty, &imul, NULL);
                item.alpha = (uint8_t)(56.0f * imul);
            }
            items[n++] = item;
        }
    }
    return n;
}

static int post_blur(SDL_Renderer *ren, SDL_Texture *dst, SDL_Texture *src,
                     int w, int h, int vertical)
{
    static const float weights[] = { 0.12f, 0.22f, 0.32f, 0.22f, 0.12f };
    SDL_Vertex verts[5 * 4];
    int indices[5 * 6];
    for (int i = 0; i < 5; ++i) {
        float offset = (float)(i - 2);
        /* Shift the quad so the UVs stay in range. The target clips the outer taps. */
        float x = vertical ? 0.0f : offset;
        float y = vertical ? offset : 0.0f;
        SDL_Color color = { 255, 255, 255, (Uint8)(weights[i] * 255.0f) };
        int v = i * 4;
        verts[v] = (SDL_Vertex){ { x, y }, color, { 0.0f, 0.0f } };
        verts[v + 1] = (SDL_Vertex){ { x + (float)w, y }, color, { 1.0f, 0.0f } };
        verts[v + 2] = (SDL_Vertex){ { x + (float)w, y + (float)h }, color, { 1.0f, 1.0f } };
        verts[v + 3] = (SDL_Vertex){ { x, y + (float)h }, color, { 0.0f, 1.0f } };
        int k = i * 6;
        indices[k] = v;
        indices[k + 1] = v + 1;
        indices[k + 2] = v + 2;
        indices[k + 3] = v;
        indices[k + 4] = v + 2;
        indices[k + 5] = v + 3;
    }
    if (SDL_SetRenderTarget(ren, dst) < 0 || SDL_RenderClear(ren) < 0) { return -1; }
    int rc = SDL_SetTextureBlendMode(src, SDL_BLENDMODE_ADD);
    if (rc == 0) { rc = SDL_RenderGeometry(ren, src, verts, 20, indices, 30); }
    if (SDL_SetTextureBlendMode(src, SDL_BLENDMODE_NONE) < 0) { rc = -1; }
    return rc;
}

int arc_gpu_post_render_bloom(arc_gpu_post_state *p, arc_gpu_fx_state *fx,
                             SDL_Renderer *ren, SDL_Texture *scene_tex,
                             int render_w, int render_h, int scene_w, int scene_h,
                             float scale_x, float scale_y, float cam_sub_x, float cam_sub_y,
                             const arc_scene *sc, arc_coop_cam cam, uint32_t anim_time_ms,
                             const arc_gpu_frame_overlays *ov, int ultra)
{
    if (!p || !fx || !fx->glow_tex || !ren || !scene_tex || !sc || p->failed ||
        render_w <= 0 || render_h <= 0 || scene_w <= 0 || scene_h <= 0) { return 0; }
    /* Emissive positions already use logical scene pixels. */
    (void)scale_x;
    (void)scale_y;
    arc_gpu_emissive_item items[POST_MAX_EMISSIVES];
    size_t n = post_gather_emissives(items, fx, sc, cam, cam_sub_x, cam_sub_y,
                                     render_w, render_h, anim_time_ms, ov);
    if (n == 0u) { return 0; }
    if (post_ensure_fbo(p, ren, render_w, render_h) < 0) { return -1; }
    float bsx = (float)p->bw / (float)render_w;
    float bsy = (float)p->bh / (float)render_h;

    SDL_Color saved;
    if (SDL_GetRenderDrawColor(ren, &saved.r, &saved.g, &saved.b, &saved.a) < 0) { return -1; }
    if (SDL_SetRenderTarget(ren, p->bloom_a) < 0) {
        (void)SDL_SetRenderTarget(ren, scene_tex);
        return -1;
    }
    int rc = SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    if (rc == 0) { rc = SDL_RenderClear(ren); }
    if (rc == 0) { rc = arc_gpu_fx_draw_glows(fx, ren, bsx, bsy, items, n); }
    if (rc == 0 && ultra) {
        rc = post_blur(ren, p->bloom_b, p->bloom_a, p->bw, p->bh, 0);
        if (rc == 0) { rc = post_blur(ren, p->bloom_a, p->bloom_b, p->bw, p->bh, 1); }
    }
    if (SDL_SetRenderTarget(ren, scene_tex) < 0) { rc = -1; }
    if (SDL_SetRenderDrawColor(ren, saved.r, saved.g, saved.b, saved.a) < 0) { rc = -1; }
    if (rc < 0) { return rc; }

    rc = SDL_SetTextureBlendMode(p->bloom_a, SDL_BLENDMODE_ADD);
    if (rc == 0) { rc = SDL_SetTextureAlphaMod(p->bloom_a, ultra ? 145 : 95); }
    if (rc == 0) { rc = SDL_RenderCopy(ren, p->bloom_a, NULL, NULL); }
    if (SDL_SetTextureAlphaMod(p->bloom_a, 255) < 0) { rc = -1; }
    if (SDL_SetTextureBlendMode(p->bloom_a, SDL_BLENDMODE_NONE) < 0) { rc = -1; }
    if (rc == 0) { fx->has_live_fx = 1; }
    return rc;
}

int arc_gpu_post_grade_and_vignette(arc_gpu_post_state *p, arc_gpu_fx_state *fx,
                                   SDL_Renderer *ren, int scene_w, int scene_h,
                                   const arc_gpu_frame_overlays *ov, int ultra)
{
    if (!p || !fx || !ren || scene_w <= 0 || scene_h <= 0) { return 0; }
    SDL_Rect dst = { 0, 0, scene_w, scene_h };
    int minute = ov ? ov->time_of_day_min : UINT16_MAX;
    int is_night = minute <= 270 || (minute >= 1260 && minute <= 1439);
    SDL_Color time_tint = { 0, 0, 0, 0 };
    SDL_Color rain_tint = { 150, 185, 225, 0 };
    if (ov && !ov->indoor && minute != UINT16_MAX) {
        if ((minute >= 330 && minute <= 450) || (minute >= 1050 && minute <= 1170)) {
            int center = minute <= 450 ? 390 : 1110;
            int strength = 60 - abs(minute - center);
            time_tint = (SDL_Color){ 255, 170, 90, (Uint8)((ultra ? 28 : 18) * strength / 60) };
        } else if (is_night) {
            time_tint = (SDL_Color){ 65, 110, 255, ultra ? 24 : 16 };
        }
        if (ov->weather_kind >= 2) { rain_tint.a = 18; }
    }

    if (time_tint.a || rain_tint.a) {
        SDL_Color saved;
        SDL_BlendMode blend;
        if (SDL_GetRenderDrawColor(ren, &saved.r, &saved.g, &saved.b, &saved.a) < 0 ||
            SDL_GetRenderDrawBlendMode(ren, &blend) < 0) { return -1; }
        int rc = SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_ADD);
        const SDL_Color tints[] = { time_tint, rain_tint };
        for (size_t i = 0; rc == 0 && i < sizeof tints / sizeof *tints; ++i) {
            SDL_Color tint = tints[i];
            if (!tint.a) { continue; }
            rc = SDL_SetRenderDrawColor(ren, tint.r, tint.g, tint.b, tint.a);
            if (rc == 0) { rc = SDL_RenderFillRect(ren, &dst); }
        }
        if (SDL_SetRenderDrawColor(ren, saved.r, saved.g, saved.b, saved.a) < 0) { rc = -1; }
        if (SDL_SetRenderDrawBlendMode(ren, blend) < 0) { rc = -1; }
        if (rc < 0) { return rc; }
    }

    if (!fx->vignette_tex) { return 0; }
    int alpha = (ultra ? 135 : 100) + ((ov && (ov->indoor || is_night)) ? 25 : 0);
    if (alpha > 220) { alpha = 220; }
    int rc = SDL_SetTextureAlphaMod(fx->vignette_tex, (Uint8)alpha);
    if (rc == 0) { rc = SDL_RenderCopy(ren, fx->vignette_tex, NULL, &dst); }
    if (SDL_SetTextureAlphaMod(fx->vignette_tex, 255) < 0) { rc = -1; }
    return rc;
}

int arc_gpu_post_crt(arc_gpu_post_state *p, arc_gpu_fx_state *fx, SDL_Renderer *ren,
                     int scene_w, int scene_h)
{
    if (!p || !fx || !fx->crt_tex || !ren || scene_w <= 0 || scene_h <= 0) { return 0; }
    if (p->crt_h != scene_h) {
        SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_STREAMING, 1, scene_h);
        if (!tex) { return -1; }
        void *pixels;
        int pitch;
        if (SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest) < 0 ||
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_MOD) < 0 ||
            SDL_LockTexture(tex, NULL, &pixels, &pitch) < 0) {
            SDL_DestroyTexture(tex);
            return -1;
        }
        for (int y = 0; y < scene_h; ++y) {
            Uint32 *row = (Uint32 *)((Uint8 *)pixels + (size_t)y * (size_t)pitch);
            *row = (y & 2) ? 0xFFD8D8D8u : 0xFFFFFFFFu;
        }
        SDL_UnlockTexture(tex);
        if (p->crt_screen_tex) { SDL_DestroyTexture(p->crt_screen_tex); }
        p->crt_screen_tex = tex;
        p->crt_h = scene_h;
    }
    SDL_Rect dst = { 0, 0, scene_w, scene_h };
    return SDL_RenderCopy(ren, p->crt_screen_tex, NULL, &dst);
}
