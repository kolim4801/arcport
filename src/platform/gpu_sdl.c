/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/gpu_sdl.h"
#include "platform/gpu_async.h"
#include "platform/gpu_fx.h"
#include "platform/gpu_post.h"
#include "platform/gpu_shader.h"
#include "platform/gpu_upscale.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

typedef struct {
    int x0, y0, x1, y1;
} gpu_bounds;

typedef struct {
    SDL_Texture *tex;
    float x, y, sway;
    uint32_t w, h;
    int32_t tx, ty;
    int atlas_page;
    uint16_t atlas_x, atlas_y, tex_w, tex_h;
    SDL_RendererFlip flip;
    SDL_BlendMode blend;
    union {
        SDL_Color tint;
        uint32_t fill;
    } color;
    SDL_Color flash;
    uint8_t lit, casts_shadow, owns_tex, reflect;
} gpu_drawn_sprite;

typedef struct {
    gpu_drawn_sprite *items;
    size_t count, capacity;
    size_t last_use[ARC_GPU_TEX_CACHE_CAP]; /* Standalone texture's last queued draw, plus one. */
} gpu_entity_queue;

struct arc_gpu_draw_state {
    float scale_x, scale_y;
    float cam_sub_x, cam_sub_y;
    float p1_sub_x, p1_sub_y;
    gpu_entity_queue *entities;
    float p2_sub_x, p2_sub_y;
    SDL_Vertex batch_verts[ARC_GPU_BATCH_MAX_QUADS * 4u];
};

static void gpu_clear_tex_cache(arc_gpu_ctx *g);

static float gpu_clamp_sub(int32_t value)
{
    if (value < -65536) { value = -65536; }
    if (value > 65536) { value = 65536; }
    return (float)value / 65536.0f;
}

static float gpu_clamp_shake(int32_t value)
{
    return fmaxf(-12.0f, fminf(12.0f, (float)value / 65536.0f));
}

void arc_gpu_ctx_destroy(arc_gpu_ctx *g)
{
    if (!g) { return; }
    arc_gpu_async_destroy(g->async);
    gpu_clear_tex_cache(g);
    if (g->scene_tex) { SDL_DestroyTexture(g->scene_tex); }
    if (g->world_tex) { SDL_DestroyTexture(g->world_tex); }
    if (g->ground_tex) { SDL_DestroyTexture(g->ground_tex); }
    if (g->ground_tex_alt) { SDL_DestroyTexture(g->ground_tex_alt); }
    if (g->light_tex) { SDL_DestroyTexture(g->light_tex); }
    if (g->hud_tex) { SDL_DestroyTexture(g->hud_tex); }
    if (g->cursor_tex) { SDL_DestroyTexture(g->cursor_tex); }
    for (size_t i = 0; i < ARC_GPU_LABEL_CACHE_CAP; ++i) {
        if (g->labels[i].tex) { SDL_DestroyTexture(g->labels[i].tex); }
    }
    free(g->label_scratch);
    free(g->label_dyn_scratch);
    free(g->hud_crop_scratch);
    free(g->objs_scratch);
    free(g->pad_scratch);
    free(g->upscale_scratch);
    free(g->draw);
    free(g->entries);
    free(g->buckets);
    arc_gpu_fx_destroy(g->fx);
    arc_gpu_post_destroy(g->post);
    arc_gpu_shader_destroy(g->shader);
    memset(g, 0, sizeof *g);
}

int arc_gpu_ctx_init(arc_gpu_ctx *g, SDL_Renderer *ren, int render_w, int render_h)
{
    if (!g || !ren || render_w <= 0 || render_h <= 0) { return -1; }
    if ((size_t)render_w > (size_t)INT_MAX / 4u ||
        (size_t)render_h > SIZE_MAX / ((size_t)render_w * 4u)) { return -1; }
    memset(g, 0, sizeof *g);
    g->ren = ren;
    g->render_w = render_w;
    g->render_h = render_h;
    g->scene_w = render_w;
    g->scene_h = render_h;
    g->quality = ARC_GPU_QUALITY_CLASSIC;
    g->async = NULL;
    g->async_upscale = 0;
    g->crt_enabled = 0;
    g->ground_scale = 1;
    g->cap = ARC_GPU_TEX_CACHE_CAP;
    g->byte_budget = ARC_GPU_TEX_BYTE_BUDGET;
    g->used_bytes = 0u;
    g->budget_override = 0;
    g->bucket_cap = ARC_GPU_TEX_BUCKET_CAP;
    g->lru_head = g->lru_tail = -1;
    g->free_head = 0;
    g->entries = calloc(g->cap, sizeof *g->entries);
    g->buckets = malloc(g->bucket_cap * sizeof *g->buckets);
    g->draw = calloc(1, sizeof *g->draw);
    g->fx = arc_gpu_fx_create();
    g->post = arc_gpu_post_create();
    g->shader = arc_gpu_shader_create();
    if (!g->entries || !g->buckets || !g->draw || !g->fx || !g->post) { goto fail; }
    g->draw->scale_x = 1.0f;
    g->draw->scale_y = 1.0f;

    for (size_t i = 0; i < g->cap; ++i) {
        g->entries[i].lru_next = i + 1 < g->cap ? (int)(i + 1) : -1;
    }
    for (size_t i = 0; i < g->bucket_cap; ++i) {
        g->buckets[i] = -1;
    }
    g->scene_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                     SDL_TEXTUREACCESS_TARGET, render_w, render_h);
    if (!g->scene_tex ||
        SDL_SetTextureScaleMode(g->scene_tex, SDL_ScaleModeLinear) < 0 ||
        SDL_SetTextureBlendMode(g->scene_tex, SDL_BLENDMODE_NONE) < 0) {
        goto fail;
    }
    return 0;

fail:
    arc_gpu_ctx_destroy(g);
    return -1;
}

static size_t gpu_bucket(const arc_gpu_ctx *g, uint64_t art_path_id,
                         uint32_t frame, uint8_t pal_id, uint32_t w, uint32_t h)
{
    const uint64_t prime = UINT64_C(1099511628211);
    uint64_t hash = UINT64_C(14695981039346656037);
    hash = (hash ^ art_path_id) * prime;
    hash = (hash ^ frame) * prime;
    hash = (hash ^ pal_id) * prime;
    hash = (hash ^ w) * prime;
    hash = (hash ^ h) * prime;
    hash ^= hash >> 32;
    return (size_t)(hash % g->bucket_cap);
}

static void gpu_lru_unlink(arc_gpu_ctx *g, int index)
{
    const arc_gpu_tex_entry *e = &g->entries[index];
    if (e->lru_prev >= 0) {
        g->entries[e->lru_prev].lru_next = e->lru_next;
    } else {
        g->lru_head = e->lru_next;
    }
    if (e->lru_next >= 0) {
        g->entries[e->lru_next].lru_prev = e->lru_prev;
    } else {
        g->lru_tail = e->lru_prev;
    }
}

static void gpu_lru_push(arc_gpu_ctx *g, int index)
{
    arc_gpu_tex_entry *e = &g->entries[index];
    e->lru_prev = -1;
    e->lru_next = g->lru_head;
    if (g->lru_head >= 0) {
        g->entries[g->lru_head].lru_prev = index;
    } else {
        g->lru_tail = index;
    }
    g->lru_head = index;
}

static void gpu_batch_discard(arc_gpu_ctx *g)
{
    g->batch_quads = 0;
    g->batch_tex = NULL;
}

static int gpu_batch_flush(arc_gpu_ctx *g)
{
    SDL_Texture *tex = g->batch_tex;
    SDL_BlendMode blend = g->batch_blend;
    size_t quads = g->batch_quads;
    gpu_batch_discard(g);
    if (quads == 0u || !tex) { return 0; }

    if (SDL_SetTextureBlendMode(tex, blend) < 0) { return -1; }
    int rc = SDL_RenderGeometry(g->ren, tex, g->draw->batch_verts, (int)(quads * 4u),
                                g->batch_indices, (int)(quads * 6u));
    if (blend != SDL_BLENDMODE_BLEND &&
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND) < 0) { return -1; }
    if (rc < 0) { return -1; }
    g->stats.batches++;
    g->stats.draws++;
    return 0;
}

static int gpu_batch_push_quad_ex_f(arc_gpu_ctx *g, const arc_gpu_tex_entry *e, float fx, float fy,
                                    uint32_t w, uint32_t h, SDL_RendererFlip flip,
                                    SDL_BlendMode blend, const SDL_Color c[4],
                                    float top_dx, float top_dy)
{
    SDL_Texture *tex = e->atlas_page >= 0 ? g->atlas[e->atlas_page].tex : e->tex;
    if (g->batch_quads > 0u &&
        (g->batch_tex != tex || g->batch_blend != blend ||
         g->batch_quads >= ARC_GPU_BATCH_MAX_QUADS)) {
        if (gpu_batch_flush(g) != 0) { return -1; }
    }
    g->batch_tex = tex;
    g->batch_blend = blend;

    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    if (e->atlas_page >= 0) {
        g->atlas[e->atlas_page].last_used_frame = g->stats.frames + 1u;
        const float inv = 1.0f / (float)ARC_GPU_ATLAS_DIM;
        u0 = (float)e->atlas_x * inv;
        v0 = (float)e->atlas_y * inv;
        u1 = (float)(e->atlas_x + (e->tex_w ? e->tex_w : e->w)) * inv;
        v1 = (float)(e->atlas_y + (e->tex_h ? e->tex_h : e->h)) * inv;
        g->stats.atlas_hits++;
    }
    if (flip & SDL_FLIP_HORIZONTAL) {
        float u = u0;
        u0 = u1;
        u1 = u;
    }
    if (flip & SDL_FLIP_VERTICAL) {
        float v = v0;
        v0 = v1;
        v1 = v;
    }

    float fw = (float)w, fh = (float)h;
    float sx = g->in_scene_target ? g->draw->scale_x : (float)g->ground_scale;
    float sy = g->in_scene_target ? g->draw->scale_y : (float)g->ground_scale;
    fx *= sx;
    fy *= sy;
    fw *= sx;
    fh *= sy;
    float x1 = fx + fw, y1 = fy + fh;
    top_dx *= sx;
    top_dy *= sy;
    int base = (int)(g->batch_quads * 4u);
    SDL_Vertex *v = &g->draw->batch_verts[base];
    v[0] = (SDL_Vertex){ { fx + top_dx, fy + top_dy }, c[0], { u0, v0 } };
    v[1] = (SDL_Vertex){ { x1 + top_dx, fy + top_dy }, c[1], { u1, v0 } };
    v[2] = (SDL_Vertex){ { x1, y1 }, c[2], { u1, v1 } };
    v[3] = (SDL_Vertex){ { fx, y1 }, c[3], { u0, v1 } };
    int *idx = &g->batch_indices[g->batch_quads * 6u];
    idx[0] = base;
    idx[1] = base + 1;
    idx[2] = base + 2;
    idx[3] = base;
    idx[4] = base + 2;
    idx[5] = base + 3;
    g->batch_quads++;
    return 0;
}

static int gpu_batch_push_rgba_f(arc_gpu_ctx *g, const arc_gpu_tex_entry *e, float fx, float fy,
                                 uint32_t w, uint32_t h, SDL_RendererFlip flip,
                                 SDL_BlendMode blend, SDL_Color color)
{
    const SDL_Color c[4] = { color, color, color, color };
    return gpu_batch_push_quad_ex_f(g, e, fx, fy, w, h, flip, blend, c, 0.0f, 0.0f);
}

static int gpu_batch_push_f(arc_gpu_ctx *g, const arc_gpu_tex_entry *e, float fx, float fy,
                            uint32_t w, uint32_t h, SDL_RendererFlip flip, SDL_BlendMode blend)
{
    const SDL_Color white = { 255, 255, 255, 255 };
    return gpu_batch_push_rgba_f(g, e, fx, fy, w, h, flip, blend, white);
}

static int gpu_batch_push(arc_gpu_ctx *g, const arc_gpu_tex_entry *e, int x, int y,
                          uint32_t w, uint32_t h, SDL_RendererFlip flip, SDL_BlendMode blend)
{
    return gpu_batch_push_f(g, e, (float)x, (float)y, w, h, flip, blend);
}

static void gpu_remove_entry(arc_gpu_ctx *g, int index)
{
    arc_gpu_tex_entry *e = &g->entries[index];
    gpu_lru_unlink(g, index);
    size_t old_bucket = gpu_bucket(g, e->art_path_id, e->frame, e->pal_id, e->w, e->h);
    int *link = &g->buckets[old_bucket];
    while (*link != index) { link = &g->entries[*link].hash_next; }
    *link = e->hash_next;
    g->used_bytes -= e->bytes;
    g->used_count--;
    memset(e, 0, sizeof *e);
    e->lru_next = g->free_head;
    g->free_head = index;
}

static int gpu_evict(arc_gpu_ctx *g, int index)
{
    const arc_gpu_tex_entry *e = &g->entries[index];
    int rc = 0;
    if (e->atlas_page < 0 && e->tex) {
        /* Atlas slots stay intact until page teardown. Standalone textures can die here. */
        if (e->tex == g->batch_tex) { rc = gpu_batch_flush(g); }
        gpu_entity_queue *queue = g->draw->entities;
        if (queue && queue->last_use[index]) {
            queue->items[queue->last_use[index] - 1u].owns_tex = 1u;
            queue->last_use[index] = 0u;
        } else {
            SDL_DestroyTexture(e->tex);
        }
    }
    gpu_remove_entry(g, index);
    g->stats.tex_evictions++;
    return rc;
}

static int gpu_evict_tail(arc_gpu_ctx *g)
{
    return g->lru_tail < 0 ? 0 : gpu_evict(g, g->lru_tail);
}

static int gpu_trim_budget(arc_gpu_ctx *g, size_t target_bytes, const arc_gpu_tex_entry *keep)
{
    int rc = 0;
    for (int i = g->lru_tail; i >= 0 && g->used_bytes > target_bytes;) {
        const arc_gpu_tex_entry *e = &g->entries[i];
        int prev = e->lru_prev;
        if (e != keep && e->atlas_page < 0 && gpu_evict(g, i) != 0) { rc = -1; }
        i = prev;
    }
    return rc;
}

static void gpu_atlas_clear(arc_gpu_ctx *g)
{
    (void)gpu_batch_flush(g);
    if (g->entries) {
        for (size_t i = 0; i < g->cap; ++i) {
            if (g->entries[i].used && g->entries[i].atlas_page >= 0) {
                gpu_remove_entry(g, (int)i);
            }
        }
    }
    for (size_t p = 0; p < g->atlas_count; ++p) {
        SDL_DestroyTexture(g->atlas[p].tex);
    }
    memset(g->atlas, 0, sizeof g->atlas);
    g->atlas_count = 0u;
    g->atlas_bytes = 0u;
}

static void gpu_clear_tex_cache(arc_gpu_ctx *g)
{
    g->async_ground_retry = 0;
    g->ground_upscale_dirty = 0;
    gpu_atlas_clear(g);
    g->free_head = -1;
    if (g->entries) {
        for (size_t i = g->cap; i > 0u; --i) {
            arc_gpu_tex_entry *e = &g->entries[i - 1u];
            if (e->tex) { SDL_DestroyTexture(e->tex); }
            *e = (arc_gpu_tex_entry){ .lru_next = g->free_head };
            g->free_head = (int)(i - 1u);
        }
    }
    if (g->buckets) {
        for (size_t i = 0; i < g->bucket_cap; ++i) { g->buckets[i] = -1; }
    }
    g->lru_head = g->lru_tail = -1;
    g->used_count = g->used_bytes = 0u;
    g->ground_valid = g->light_valid = g->scene_valid = g->water_cache_valid = 0;
}

void arc_gpu_ctx_set_quality(arc_gpu_ctx *g, arc_gpu_quality quality)
{
    if (!g) { return; }
    int preset = (int)quality;
    if (preset < ARC_GPU_QUALITY_CLASSIC) { preset = ARC_GPU_QUALITY_CLASSIC; }
    if (preset > ARC_GPU_QUALITY_ULTRA) { preset = ARC_GPU_QUALITY_ULTRA; }
    quality = (arc_gpu_quality)preset;
    if (g->quality != quality) {
        g->budget_epoch++;
        if (g->async) { arc_gpu_async_invalidate(g->async); }
        gpu_clear_tex_cache(g);
        arc_gpu_fx_reset_world(g->fx);
        arc_gpu_post_reset(g->post);
        g->quality = quality;
        g->ground_scale_2x_failed = 0;
    }
}

void arc_gpu_ctx_set_async_upscale(arc_gpu_ctx *g, int enable)
{
    if (!g) { return; }
    enable = !!enable;
    if (g->async_upscale != enable) {
        if (g->async) { arc_gpu_async_invalidate(g->async); }
        gpu_clear_tex_cache(g);
    }
    g->async_upscale = enable;
    if (g->async_upscale && !g->async) { g->async = arc_gpu_async_create(); }
}

arc_gpu_quality arc_gpu_ctx_get_quality(const arc_gpu_ctx *g)
{
    return g ? g->quality : ARC_GPU_QUALITY_CLASSIC;
}

void arc_gpu_ctx_set_crt(arc_gpu_ctx *g, int enable)
{
    if (!g) { return; }
    enable = !!enable;
    if (g->crt_enabled != enable) {
        g->crt_enabled = enable;
        g->scene_valid = 0;
    }
}

int arc_gpu_ctx_get_crt(const arc_gpu_ctx *g)
{
    return g ? g->crt_enabled : 0;
}

int arc_gpu_needs_redraw(const arc_gpu_ctx *g)
{
    if (g && g->async_upscale && g->async &&
        (g->ground_upscale_dirty || g->async_ground_retry ||
         arc_gpu_async_pending_count(g->async) > 0)) {
        return 1;
    }
    return g && g->quality >= ARC_GPU_QUALITY_ENHANCED && arc_gpu_fx_needs_redraw(g->fx);
}

static int gpu_ensure_u32_buf(uint32_t **buf, size_t *cap, size_t need)
{
    if (need <= *cap) { return 1; }
    if (need > SIZE_MAX / sizeof **buf) { return 0; }
    uint32_t *next = realloc(*buf, need * sizeof **buf);
    if (!next) { return 0; }
    *buf = next;
    *cap = need;
    return 1;
}

#define GPU_ATLAS_MIN_BUDGET (32u * 1024u * 1024u)

static size_t gpu_atlas_budget(const arc_gpu_ctx *g)
{
    if (g->quality >= ARC_GPU_QUALITY_ENHANCED) {
        return g->byte_budget / 4u * 3u + g->byte_budget % 4u * 3u / 4u;
    }
    return g->byte_budget / 2u;
}

static size_t gpu_standalone_budget(const arc_gpu_ctx *g)
{
    return g->byte_budget > g->atlas_bytes ? g->byte_budget - g->atlas_bytes : 0u;
}

static int gpu_apply_budget(arc_gpu_ctx *g)
{
    g->budget_epoch++;
    if (g->byte_budget < GPU_ATLAS_MIN_BUDGET || g->atlas_bytes > gpu_atlas_budget(g)) {
        gpu_atlas_clear(g);
    }
    return gpu_trim_budget(g, gpu_standalone_budget(g), NULL);
}

void arc_gpu_ctx_set_budget(arc_gpu_ctx *g, size_t budget_bytes)
{
    if (!g) { return; }
    if (budget_bytes > 0u) {
        g->byte_budget = budget_bytes;
        g->budget_override = 1;
    } else {
        g->byte_budget = ARC_GPU_TEX_BYTE_BUDGET;
        g->budget_override = 0;
    }
    (void)gpu_apply_budget(g);
}

static int gpu_atlas_pack(arc_gpu_ctx *g, arc_gpu_tex_entry *e, const uint32_t *px,
                          const arc_gpu_tex_entry *keep)
{
    if (e->tex_w > ARC_GPU_ATLAS_MAX_SPRITE || e->tex_h > ARC_GPU_ATLAS_MAX_SPRITE ||
        g->byte_budget < GPU_ATLAS_MIN_BUDGET) { return 0; }

    int pad = g->quality >= ARC_GPU_QUALITY_ENHANCED;
    int sw = (int)e->tex_w + 1 + pad, sh = (int)e->tex_h + 1 + pad;
    if (sw > ARC_GPU_ATLAS_DIM || sh > ARC_GPU_ATLAS_DIM) { return 0; }
    SDL_Rect sub = { 0, 0, e->tex_w, e->tex_h };
    if (pad) {
        size_t need = (size_t)sw * (size_t)sh;
        if (!gpu_ensure_u32_buf(&g->pad_scratch, &g->pad_scratch_cap, need)) { return 0; }
        memset(g->pad_scratch, 0, need * sizeof *g->pad_scratch);
        for (size_t row = 0; row < e->tex_h; ++row) {
            memcpy(g->pad_scratch + (row + 1u) * (size_t)sw + 1u, px + row * e->tex_w,
                   e->tex_w * sizeof *px);
            g->pad_scratch[(row + 1u) * (size_t)sw] = px[row * e->tex_w] & 0x00FFFFFFu;
            g->pad_scratch[(row + 1u) * (size_t)sw + e->tex_w + 1u] =
                px[row * e->tex_w + e->tex_w - 1u] & 0x00FFFFFFu;
        }
        for (size_t col = 0; col < e->tex_w; ++col) {
            g->pad_scratch[col + 1u] = px[col] & 0x00FFFFFFu;
            g->pad_scratch[((size_t)e->tex_h + 1u) * (size_t)sw + col + 1u] =
                px[((size_t)e->tex_h - 1u) * e->tex_w + col] & 0x00FFFFFFu;
        }
        g->pad_scratch[0] = px[0] & 0x00FFFFFFu;
        g->pad_scratch[e->tex_w + 1u] = px[e->tex_w - 1u] & 0x00FFFFFFu;
        g->pad_scratch[((size_t)e->tex_h + 1u) * (size_t)sw] =
            px[((size_t)e->tex_h - 1u) * e->tex_w] & 0x00FFFFFFu;
        g->pad_scratch[((size_t)e->tex_h + 1u) * (size_t)sw + e->tex_w + 1u] =
            px[(size_t)e->tex_h * e->tex_w - 1u] & 0x00FFFFFFu;
        px = g->pad_scratch;
        sub.w = sw;
        sub.h = sh;
    }
    size_t p;
    int x = 0, y = 0;
    for (p = 0; p < g->atlas_count; ++p) {
        const arc_gpu_atlas_page *page = &g->atlas[p];
        if (page->cur_x + sw <= ARC_GPU_ATLAS_DIM && page->cur_y + sh <= ARC_GPU_ATLAS_DIM) {
            x = page->cur_x;
            y = page->cur_y;
            break;
        }
        if (page->cur_y + page->row_h + sh <= ARC_GPU_ATLAS_DIM) {
            y = page->cur_y + page->row_h;
            break;
        }
    }

    int new_page = p == g->atlas_count;
    int recycled = 0;
    const size_t page_bytes = (size_t)ARC_GPU_ATLAS_DIM * (size_t)ARC_GPU_ATLAS_DIM * 4u;
    uint64_t frame = g->stats.frames + 1u;
    if (new_page && (p >= ARC_GPU_ATLAS_MAX_PAGES ||
                     page_bytes > gpu_standalone_budget(g) ||
                     g->atlas_bytes + page_bytes > gpu_atlas_budget(g))) {
        size_t victim = g->atlas_count;
        uint64_t oldest = frame;
        for (size_t i = 0; i < g->atlas_count; ++i) {
            if (keep && keep->atlas_page == (int)i) { continue; }
            if (g->atlas[i].last_used_frame < oldest) {
                victim = i;
                oldest = g->atlas[i].last_used_frame;
            }
        }
        if (victim == g->atlas_count) { return 0; }
        arc_gpu_atlas_page *page = &g->atlas[victim];
        if (g->batch_tex == page->tex && gpu_batch_flush(g) != 0) { return -1; }
        for (size_t i = 0; i < g->cap; ++i) {
            if (g->entries[i].used && g->entries[i].atlas_page == (int)victim) {
                gpu_remove_entry(g, (int)i);
            }
        }
        page->cur_x = page->cur_y = page->row_h = 0;
        new_page = 0;
        recycled = 1;
        p = victim;
        x = y = 0;
    }
    if (new_page) {
        if (gpu_trim_budget(g, gpu_standalone_budget(g) - page_bytes, keep) != 0) { return -1; }
        SDL_Texture *tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_STATIC,
                                             ARC_GPU_ATLAS_DIM, ARC_GPU_ATLAS_DIM);
        if (!tex) { return 0; }
        if (SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND) < 0) {
            SDL_DestroyTexture(tex);
            return 0;
        }
        (void)SDL_SetTextureScaleMode(tex, pad ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
        g->atlas[p] = (arc_gpu_atlas_page){ .tex = tex, .bytes = page_bytes };
    }

    arc_gpu_atlas_page *page = &g->atlas[p];
    sub.x = x;
    sub.y = y;
    if (SDL_UpdateTexture(page->tex, &sub, px, sub.w * 4) < 0) {
        if (new_page) {
            SDL_DestroyTexture(page->tex);
            *page = (arc_gpu_atlas_page){0};
        }
        return 0;
    }
    if (new_page) {
        g->atlas_count++;
        g->atlas_bytes += page->bytes;
    }
    if (recycled) { g->stats.atlas_recycles++; }
    page->last_used_frame = frame;
    if (y != page->cur_y) { page->row_h = 0; }
    page->cur_x = x + sw;
    page->cur_y = y;
    if (sh > page->row_h) { page->row_h = sh; }
    e->atlas_page = (int)p;
    e->atlas_x = (uint16_t)(x + pad);
    e->atlas_y = (uint16_t)(y + pad);
    return 1;
}

static int gpu_upload_tex(arc_gpu_ctx *g, arc_gpu_tex_entry *entry, const uint32_t *px,
                          const arc_gpu_tex_entry *keep)
{
    int packed = gpu_atlas_pack(g, entry, px, keep);
    if (packed != 0) { return packed > 0; }

    size_t avail = gpu_standalone_budget(g);
    size_t tex_bytes = (size_t)entry->tex_w * entry->tex_h * 4u;
    size_t old_bytes = keep ? keep->bytes : 0u;
    if (tex_bytes > avail || gpu_trim_budget(g, avail - (tex_bytes - old_bytes), keep) != 0) {
        return 0;
    }
    SDL_Texture *tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STATIC, entry->tex_w, entry->tex_h);
    if (!tex) { return 0; }
    if (SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND) < 0 ||
        SDL_UpdateTexture(tex, NULL, px, entry->tex_w * 4) < 0) {
        SDL_DestroyTexture(tex);
        return 0;
    }
    (void)SDL_SetTextureScaleMode(tex, g->quality >= ARC_GPU_QUALITY_ENHANCED
                                  ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
    entry->tex = tex;
    entry->bytes = tex_bytes;
    return 1;
}

static int gpu_find_tex(const arc_gpu_ctx *g, size_t bucket, uint64_t art_path_id,
                        uint32_t frame, uint8_t pal_id, uint32_t w, uint32_t h)
{
    for (int i = g->buckets[bucket]; i >= 0; i = g->entries[i].hash_next) {
        const arc_gpu_tex_entry *e = &g->entries[i];
        if (e->art_path_id == art_path_id && e->frame == frame &&
            e->pal_id == pal_id && e->w == w && e->h == h) { return i; }
    }
    return -1;
}

static void gpu_drain_async_upscales(arc_gpu_ctx *g)
{
    const uint64_t start = SDL_GetPerformanceCounter();
    const uint64_t budget = SDL_GetPerformanceFrequency() / 500u; /* 2 ms */
    arc_gpu_async_result res;
    for (int n = 0; n < 16 && arc_gpu_async_pop_done(g->async, &res); ++n) {
        size_t bucket = gpu_bucket(g, res.art_path_id, res.frame, res.pal_id, res.w, res.h);
        int index = gpu_find_tex(g, bucket, res.art_path_id, res.frame, res.pal_id, res.w, res.h);
        if (index >= 0 && g->entries[index].pending_upscale == 1u) {
            arc_gpu_tex_entry *e = &g->entries[index];
            SDL_Texture *old_tex = e->tex;
            int old_atlas_page = e->atlas_page;
            size_t old_bytes = e->bytes;
            arc_gpu_tex_entry upload = { .tex_w = res.tex_w, .tex_h = res.tex_h, .atlas_page = -1 };
            e->pending_upscale = 3u;
            e->upscale_fail_epoch = g->budget_epoch;
            /* Keep the 1x entry through any eviction during the upload. */
            if (res.px_2x && gpu_batch_flush(g) == 0 &&
                gpu_upload_tex(g, &upload, res.px_2x, e)) {
                e->pending_upscale = 0u;
                e->tex = upload.tex;
                e->atlas_page = upload.atlas_page;
                e->atlas_x = upload.atlas_x;
                e->atlas_y = upload.atlas_y;
                e->tex_w = upload.tex_w;
                e->tex_h = upload.tex_h;
                e->bytes = upload.bytes;
                g->used_bytes += e->bytes;
                if (old_atlas_page < 0 && old_tex) {
                    g->used_bytes -= old_bytes;
                    SDL_DestroyTexture(old_tex);
                }
                g->scene_valid = 0;
                if (e->is_ground_tile) { g->ground_upscale_dirty = 1; }
            }
        }
        free(res.px_2x);
        if (SDL_GetPerformanceCounter() - start >= budget) { break; }
    }
    if (arc_gpu_async_pending_count(g->async) == 0 &&
        (g->ground_upscale_dirty || g->async_ground_retry)) {
        g->ground_upscale_dirty = 0;
        g->async_ground_retry = 0;
        g->ground_valid = g->scene_valid = 0;
    }
}

static const arc_gpu_tex_entry *gpu_get_tex(arc_gpu_ctx *g, uint64_t art_path_id,
                                            uint32_t frame, uint8_t pal_id,
                                            uint32_t w, uint32_t h, const uint32_t *px,
                                            int is_ground)
{
    if (w == 0u || h == 0u || w > 65535u || h > 65535u || !px ||
        (size_t)w > (size_t)INT_MAX / 4u ||
        (size_t)h > SIZE_MAX / ((size_t)w * 4u)) { return NULL; }
    size_t bucket = gpu_bucket(g, art_path_id, frame, pal_id, w, h);
    int index = gpu_find_tex(g, bucket, art_path_id, frame, pal_id, w, h);
    if (index >= 0) {
        arc_gpu_tex_entry *e = &g->entries[index];
        if (is_ground) { e->is_ground_tile = 1; }
        if (g->async_upscale && g->async && g->quality >= ARC_GPU_QUALITY_ENHANCED &&
            (e->pending_upscale == 2u || (e->pending_upscale == 3u &&
             e->upscale_fail_epoch != g->budget_epoch)) && w <= 256u && h <= 256u) {
            e->pending_upscale = arc_gpu_async_enqueue(g->async, art_path_id, frame, pal_id,
                                  (uint16_t)w, (uint16_t)h,
                                  g->quality == ARC_GPU_QUALITY_ULTRA ? 2u : 1u, px) ? 1u : 2u;
            if (e->is_ground_tile && e->pending_upscale == 2u) { g->async_ground_retry = 1; }
        }
        gpu_lru_unlink(g, index);
        gpu_lru_push(g, index);
        g->stats.tex_hits++;
        return e;
    }

    const uint32_t *upload_px = px;
    uint32_t tex_w = w, tex_h = h;
    int upscale = g->quality >= ARC_GPU_QUALITY_ENHANCED && w <= 256u && h <= 256u;
    int defer_upscale = upscale && g->async_upscale && g->async;
    if (upscale && !defer_upscale &&
        gpu_ensure_u32_buf(&g->upscale_scratch, &g->upscale_scratch_cap,
                           (size_t)w * 2u * (size_t)h * 2u)) {
        if (g->quality == ARC_GPU_QUALITY_ULTRA) {
            arc_gpu_upscale_xbrz2x(px, w, h, g->upscale_scratch);
        } else {
            arc_gpu_upscale_scale2x(px, w, h, g->upscale_scratch);
        }
        upload_px = g->upscale_scratch;
        tex_w = w * 2u;
        tex_h = h * 2u;
    }
    arc_gpu_tex_entry entry = {
        .used = 1, .art_path_id = art_path_id, .frame = frame, .pal_id = pal_id,
        .w = (uint16_t)w, .h = (uint16_t)h, .tex_w = (uint16_t)tex_w, .tex_h = (uint16_t)tex_h,
        .atlas_page = -1, .is_ground_tile = is_ground != 0
    };
    if (!gpu_upload_tex(g, &entry, upload_px, NULL)) { return NULL; }

    if (g->used_count >= g->cap && gpu_evict_tail(g) != 0) {
        if (entry.tex) { SDL_DestroyTexture(entry.tex); }
        return NULL;
    }
    index = g->free_head;
    if (index < 0) {
        if (entry.tex) { SDL_DestroyTexture(entry.tex); }
        return NULL;
    }
    g->free_head = g->entries[index].lru_next;

    if (defer_upscale) {
        entry.pending_upscale = arc_gpu_async_enqueue(g->async, art_path_id, frame, pal_id,
                                                     (uint16_t)w, (uint16_t)h,
                                                     g->quality == ARC_GPU_QUALITY_ULTRA ? 2u : 1u,
                                                     px) ? 1u : 2u;
        if (entry.is_ground_tile && entry.pending_upscale == 2u) { g->async_ground_retry = 1; }
    }
    entry.hash_next = g->buckets[bucket];
    g->entries[index] = entry;
    g->buckets[bucket] = index;
    gpu_lru_push(g, index);
    g->used_count++;
    g->used_bytes += entry.bytes;
    g->stats.tex_misses++;
    return &g->entries[index];
}

static int gpu_set_color(SDL_Renderer *ren, uint32_t argb)
{
    return SDL_SetRenderDrawColor(ren, (uint8_t)(argb >> 16), (uint8_t)(argb >> 8),
                                  (uint8_t)argb, (uint8_t)(argb >> 24));
}

static int gpu_fill_rect(SDL_Renderer *ren, int x, int y, int w, int h, uint32_t argb)
{
    SDL_Rect rect = { x, y, w, h };
    if (gpu_set_color(ren, argb) < 0) { return -1; }
    return SDL_RenderFillRect(ren, &rect);
}

static int gpu_fill(arc_gpu_ctx *g, int x, int y, int w, int h, uint32_t argb)
{
    if (gpu_batch_flush(g) != 0) { return -1; }
    if (gpu_fill_rect(g->ren, x, y, w, h, argb) < 0) { return -1; }
    g->stats.draws++;
    return 0;
}

static int gpu_fill_scene_f(arc_gpu_ctx *g, float fx, float fy, float fw, float fh,
                            uint32_t argb)
{
    const float int_limit = -(float)INT_MIN;
    if ((!g->in_scene_target ||
         (g->draw->scale_x == 1.0f && g->draw->scale_y == 1.0f)) &&
        fx >= -int_limit && fx < int_limit && fy >= -int_limit && fy < int_limit &&
        fw >= -int_limit && fw < int_limit && fh >= -int_limit && fh < int_limit &&
        fx == (float)(int)fx && fy == (float)(int)fy) {
        return gpu_fill(g, (int)fx, (int)fy, (int)fw, (int)fh, argb);
    }

    float scale_x = g->in_scene_target ? g->draw->scale_x : 1.0f;
    float scale_y = g->in_scene_target ? g->draw->scale_y : 1.0f;
    SDL_FRect dst = { fx * scale_x, fy * scale_y, fw * scale_x, fh * scale_y };
    if (gpu_batch_flush(g) != 0 || gpu_set_color(g->ren, argb) < 0 ||
        SDL_RenderFillRectF(g->ren, &dst) < 0) { return -1; }
    g->stats.draws++;
    return 0;
}

static int gpu_copy_scaled(arc_gpu_ctx *g, SDL_Texture *tex, const SDL_Rect *rect)
{
    if (g->draw->scale_x == 1.0f && g->draw->scale_y == 1.0f) {
        return SDL_RenderCopy(g->ren, tex, NULL, rect);
    }
    SDL_FRect dst = {
        (float)rect->x * g->draw->scale_x, (float)rect->y * g->draw->scale_y,
        (float)rect->w * g->draw->scale_x, (float)rect->h * g->draw->scale_y
    };
    return SDL_RenderCopyF(g->ren, tex, NULL, &dst);
}

static int gpu_set_target(arc_gpu_ctx *g, SDL_Texture *tex)
{
    if (gpu_batch_flush(g) != 0) { return -1; }
    if (SDL_SetRenderTarget(g->ren, tex) < 0) { return -1; }
    g->in_scene_target = (tex == g->scene_tex || (g->world_tex && tex == g->world_tex));
    return 0;
}

static int gpu_set_clip(arc_gpu_ctx *g, const SDL_Rect *rect)
{
    if (gpu_batch_flush(g) != 0) { return -1; }
    return SDL_RenderSetClipRect(g->ren, rect);
}

static int gpu_clamp_tile(int64_t coord, int limit)
{
    if (coord <= 0 || limit <= 0) { return 0; }
    return coord < limit ? (int)coord : limit;
}

static void gpu_compute_iso_bounds(const arc_scene *sc, int surf_w, int surf_h,
                                    arc_coop_cam cam, int *x0, int *y0,
                                    int *x1, int *y1)
{
    int tw, th;
    arc_scene_proj_dims(&sc->proj, &tw, &th);
    int64_t half_w = tw / 2;
    int64_t half_h = th / 2;
    if (half_w == 0 || half_h == 0) {
        *x0 = gpu_clamp_tile((int64_t)cam.x - 4, sc->prov.map_w);
        *y0 = gpu_clamp_tile((int64_t)cam.y - 4, sc->prov.map_h);
        *x1 = gpu_clamp_tile((int64_t)cam.x + cam.w + 4, sc->prov.map_w);
        *y1 = gpu_clamp_tile((int64_t)cam.y + cam.h + 4, sc->prov.map_h);
        return;
    }

    int64_t min_x = INT64_MAX, min_y = INT64_MAX;
    int64_t max_x = INT64_MIN, max_y = INT64_MIN;
    int64_t den = 2 * half_w * half_h;
    for (int corner = 0; corner < 4; ++corner) {
        int64_t sx = (corner & 1) ? surf_w : 0;
        int64_t sy = (corner & 2) ? surf_h : 0;
        int64_t u = (sy - sc->proj.origin_y_px) * half_w;
        int64_t v = (sx - sc->proj.origin_x_px) * half_h;
        int64_t rx = u - v;
        int64_t ry = u + v;
        if (rx < min_x) { min_x = rx; }
        if (rx > max_x) { max_x = rx; }
        if (ry < min_y) { min_y = ry; }
        if (ry > max_y) { max_y = ry; }
    }
    /* Round the lower edges down and the upper edges up before padding. */
    *x0 = gpu_clamp_tile(cam.x + min_x / den - (min_x % den < 0) - 4, sc->prov.map_w);
    *y0 = gpu_clamp_tile(cam.y + min_y / den - (min_y % den < 0) - 4, sc->prov.map_h);
    *x1 = gpu_clamp_tile(cam.x + max_x / den + (max_x % den > 0) + 4, sc->prov.map_w);
    *y1 = gpu_clamp_tile(cam.y + max_y / den + (max_y % den > 0) + 4, sc->prov.map_h);
}

static int gpu_visible(int64_t x, int64_t y, uint32_t w, uint32_t h, int sw, int sh)
{
    return x < sw && y < sh && x + w > 0 && y + h > 0;
}

static int gpu_visible_scene(const arc_gpu_ctx *g, float x, float y, uint32_t w, uint32_t h)
{
    return x < (float)g->render_w && y < (float)g->render_h &&
           x + (float)w > 0.0f && y + (float)h > 0.0f;
}

static int gpu_visible_deformed(const arc_gpu_ctx *g, float x, float y, uint32_t w, uint32_t h,
                                float top_dx, float top_dy)
{
    float right = x + (float)w, bottom = y + (float)h;
    return fminf(x, x + top_dx) < (float)g->render_w &&
           fminf(y, y + top_dy) < (float)g->render_h &&
           fmaxf(right, right + top_dx) > 0.0f &&
           fmaxf(bottom, bottom + top_dy) > 0.0f;
}

static const arc_gpu_tex_entry *gpu_art_tex(arc_gpu_ctx *g, arc_scene *sc,
                                            const arc_artres_parsed *pa, uint32_t frame,
                                            uint8_t pal, uint32_t *w, uint32_t *h,
                                            int is_ground, int *gpu_err)
{
    if (gpu_err) { *gpu_err = 0; }
    if (!pa) { return NULL; }
    uint64_t id = arc_artres_parsed_id(pa);
    uint64_t rejects = arc_artres_pass_rejects(sc->artres);
    const uint32_t *px = arc_artres_use_parsed_spans(sc->artres, pa, frame, pal, w, h,
                                                     NULL, NULL, NULL, NULL);
    if (!px && arc_artres_pass_rejects(sc->artres) > rejects) {
        sc->stats.pin_overflow++;
    }
    const arc_gpu_tex_entry *e = gpu_get_tex(g, id, frame, pal, *w, *h, px, is_ground);
    if (!e && px && *w > 0u && *h > 0u && gpu_err) { *gpu_err = 1; }
    return e;
}

static int gpu_tile_path_is_water(const char path[ARC_SCENE_PATH_MAX])
{
    char lower[ARC_SCENE_PATH_MAX];
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') { base = p + 1; }
    }
    const char *ext = strrchr(base, '.');
    size_t i = 0;
    for (; i + 1u < sizeof lower && base[i] && base + i != ext; ++i) {
        char ch = base[i];
        lower[i] = ch >= 'A' && ch <= 'Z' ? (char)(ch + ('a' - 'A')) : ch;
    }
    lower[i] = '\0';
    if (strstr(lower, "water") || strstr(lower, "river") || strstr(lower, "pond") ||
        strstr(lower, "lake") || strstr(lower, "canal") || strstr(lower, "ocean") ||
        strstr(lower, "brook") || strstr(lower, "creek")) { return 1; }
    for (const char *p = lower; *p; ++p) {
        if (p != lower && p[-1] >= 'a' && p[-1] <= 'z') { continue; }
        if (strncmp(p, "sea", 3) == 0 && (p[3] < 'a' || p[3] > 'z')) { return 1; }
        if ((strncmp(p, "wtr", 3) == 0 || strncmp(p, "wat", 3) == 0) &&
            p[3] >= '0' && p[3] <= '9') { return 1; }
    }
    return 0;
}

static int gpu_resolve_tile_cached(arc_gpu_ctx *g, const arc_scene *sc,
                                   arc_scene_art_resolver resolver, uint64_t eff_gen,
                                   uint32_t tile_word, char path_out[ARC_SCENE_PATH_MAX],
                                   uint32_t *frame_out, int *is_water_out)
{
    uint32_t slot = (tile_word ^ (tile_word >> 12) ^ (tile_word >> 21)) &
                    (ARC_GPU_TILE_RESOLVE_CAP - 1u);
    arc_gpu_tile_resolve_entry *entry = &g->tile_resolve_cache[slot];
    if (!entry->valid || entry->tile_word != tile_word || entry->gen != eff_gen ||
        entry->prov_ctx != sc->prov.ctx || entry->resolver != resolver) {
        entry->tile_word = tile_word;
        entry->gen = eff_gen;
        entry->prov_ctx = sc->prov.ctx;
        entry->resolver = resolver;
        entry->frame = 0;
        entry->res_ok = resolver(sc->prov.ctx, ARC_SCENE_ART_TILE, tile_word,
                                 entry->path, sizeof entry->path, &entry->frame, NULL) == 0;
        entry->is_water = (uint8_t)(entry->res_ok && gpu_tile_path_is_water(entry->path));
        entry->valid = 1;
    }
    if (entry->res_ok) {
        if (path_out) { memcpy(path_out, entry->path, sizeof entry->path); }
        if (frame_out) { *frame_out = entry->frame; }
    }
    if (is_water_out) { *is_water_out = entry->is_water; }
    return entry->res_ok;
}

static void gpu_collect_visible_water(arc_gpu_ctx *g, const arc_scene *sc,
                                      arc_scene_art_resolver resolver, uint64_t eff_gen,
                                      arc_coop_cam cam, gpu_bounds view)
{
    if (!g->fx || !sc->artres || !sc->prov.tile) {
        g->water_cache_valid = 0;
        return;
    }
    uint64_t fow_gen = sc->fow ? sc->fow->generation : 0u;
    if (g->water_cache_valid && g->water_cache_cam_x == cam.x &&
        g->water_cache_cam_y == cam.y && g->water_cache_gen == eff_gen &&
        g->water_cache_prov == sc->prov.ctx && g->water_cache_fow_enabled == sc->enable_fow &&
        g->water_cache_fow_gen == fow_gen && g->water_cache_fow == sc->fow &&
        g->water_cache_artres == sc->artres && g->water_cache_resolver == resolver &&
        g->water_cache_tile == sc->prov.tile &&
        g->water_cache_x0 == view.x0 && g->water_cache_y0 == view.y0 &&
        g->water_cache_x1 == view.x1 && g->water_cache_y1 == view.y1) {
        g->fx->water_count = g->water_cache_count;
        memcpy(g->fx->water_pts, g->water_cache,
               g->water_cache_count * sizeof g->water_cache[0]);
        return;
    }
    for (int ty = view.y0; ty < view.y1 && g->fx->water_count < ARC_GPU_MAX_WATER; ++ty) {
        for (int tx = view.x0; tx < view.x1 && g->fx->water_count < ARC_GPU_MAX_WATER; ++tx) {
            if (sc->enable_fow && sc->fow &&
                arc_fow_tile_state(sc->fow, tx, ty) != ARC_FOW_VISIBLE) { continue; }
            uint32_t tile_word = sc->prov.tile(sc->prov.ctx, tx, ty);
            int is_water = 0;
            if (gpu_resolve_tile_cached(g, sc, resolver, eff_gen, tile_word, NULL, NULL,
                                        &is_water) && is_water) {
                arc_gpu_fx_record_water(g->fx, tx, ty);
            }
        }
    }
    g->water_cache_cam_x = cam.x;
    g->water_cache_cam_y = cam.y;
    g->water_cache_gen = eff_gen;
    g->water_cache_prov = sc->prov.ctx;
    g->water_cache_fow_enabled = sc->enable_fow;
    g->water_cache_fow_gen = fow_gen;
    g->water_cache_fow = sc->fow;
    g->water_cache_artres = sc->artres;
    g->water_cache_resolver = resolver;
    g->water_cache_tile = sc->prov.tile;
    g->water_cache_x0 = view.x0;
    g->water_cache_y0 = view.y0;
    g->water_cache_x1 = view.x1;
    g->water_cache_y1 = view.y1;
    g->water_cache_count = g->fx->water_count;
    memcpy(g->water_cache, g->fx->water_pts,
           g->water_cache_count * sizeof g->water_cache[0]);
    g->water_cache_valid = 1;
}

static int gpu_fill_tile(arc_gpu_ctx *g, int x, int y, int w, int h, uint32_t argb)
{
    if (!g->in_scene_target) {
        int gs = g->ground_scale;
        if (gs > 1) { return gpu_fill(g, x * gs, y * gs, w * gs, h * gs, argb); }
        return gpu_fill(g, x, y, w, h, argb);
    }
    return gpu_fill_scene_f(g, (float)x + g->draw->cam_sub_x,
                            (float)y + g->draw->cam_sub_y, w, h, argb);
}

static int gpu_draw_tile(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                          arc_coop_cam cam, int tw, int th, int tx, int ty,
                          const SDL_Rect *clip, uint64_t eff_gen)
{
    int dx, dy;
    int iso = sc->proj.iso_mode;
    int margin_x = iso ? ARC_GPU_GROUND_MARGIN_X : 0;
    int margin_y = iso ? ARC_GPU_GROUND_MARGIN_Y : 0;
    int target_w = g->render_w + 2 * margin_x;
    int target_h = g->render_h + 2 * margin_y;
    arc_scene_tile_to_screen(&sc->proj, cam, tx, ty,
                             iso ? margin_x - 39 : 0, margin_y, &dx, &dy);

    uint32_t tile_word = sc->prov.tile(sc->prov.ctx, tx, ty);
    sc->stats.tiles_queried++;
    uint32_t type = tile_word >> 28;
    if (iso && type == 0u && !gpu_visible(dx, dy, (uint32_t)tw, (uint32_t)th,
                                         target_w, target_h)) {
        sc->stats.tiles_culled++;
        return 0;
    }
    if (clip && type == 0u &&
        !gpu_visible((int64_t)dx - clip->x, (int64_t)dy - clip->y,
                     (uint32_t)tw, (uint32_t)th, clip->w, clip->h)) {
        return 0;
    }

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 0;
    const arc_artres_parsed *pa = NULL;
    int resolved = sc->artres && gpu_resolve_tile_cached(g, sc, resolver, eff_gen,
                                                         tile_word, path, &frame, NULL);
    if (resolved) { pa = arc_artres_touch_parsed(sc->artres, path); }
    uint32_t w = (uint32_t)tw, h = (uint32_t)th;
    if (iso && type != 0u) {
        arc_artres_parsed_frame_metrics(pa, frame, &w, &h, NULL, NULL);
        if (!gpu_visible(dx, dy, w, h, target_w, target_h)) {
            sc->stats.tiles_culled++;
            return 0;
        }
    }

    int gpu_err = 0;
    const arc_gpu_tex_entry *e = gpu_art_tex(g, sc, pa, frame, UINT8_MAX, &w, &h, 1, &gpu_err);
    if (e) {
        if (!iso) {
            uint32_t base = 0xFF1C241Cu ^ ((tile_word & 3u) * 0x00040604u);
            if (gpu_fill_tile(g, dx, dy, tw, th, base) != 0) { return -1; }
        }
        int mirror = iso && type == 0u && (tile_word & 1u);
        SDL_RendererFlip flip = mirror ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE;
        int rc = g->in_scene_target
            ? gpu_batch_push_f(g, e, (float)dx + g->draw->cam_sub_x,
                               (float)dy + g->draw->cam_sub_y, w, h, flip, SDL_BLENDMODE_BLEND)
            : gpu_batch_push(g, e, dx, dy, w, h, flip, SDL_BLENDMODE_BLEND);
        if (rc != 0) { return -1; }
        sc->stats.tile_sprites_drawn++;
        return 0;
    }
    if (gpu_err != 0) {
        gpu_batch_discard(g);
        return -1;
    }

    if (gpu_fill_tile(g, dx, dy, tw, th, ARC_SCENE_FALLBACK_TILE_EDGE) != 0) { return -1; }
    if (tw > 2 && th > 2) {
        uint32_t tint = ((tile_word & 0x0Fu) * 0x00050307u) & 0x003F3F3Fu;
        if (gpu_fill_tile(g, dx + 1, dy + 1, tw - 2, th - 2,
                          ARC_SCENE_FALLBACK_TILE_FILL ^ tint) != 0) { return -1; }
    }
    sc->stats.fallback_draws++;
    return 0;
}

static int gpu_draw_ground_ao(arc_gpu_ctx *g, const arc_scene *sc, arc_coop_cam cam,
                              int tw, int th, gpu_bounds tiles, const SDL_Rect *clip)
{
    if (gpu_batch_flush(g) != 0) { return -1; }
    if (g->in_scene_target || g->quality < ARC_GPU_QUALITY_ENHANCED ||
        !sc->proj.iso_mode || !sc->prov.walkable || !g->fx || !g->fx->shadow_tex) {
        return 0;
    }

    static const int offsets[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    arc_gpu_shadow_item items[128];
    size_t n = 0;
    const float gs = (float)g->ground_scale;
    for (int ty = tiles.y0; ty < tiles.y1; ++ty) {
        for (int tx = tiles.x0; tx < tiles.x1; ++tx) {
            int dx, dy;
            arc_scene_tile_to_screen(&sc->proj, cam, tx, ty, ARC_GPU_GROUND_MARGIN_X - 39,
                                     ARC_GPU_GROUND_MARGIN_Y, &dx, &dy);
            if (!gpu_visible((int64_t)dx - clip->x, (int64_t)dy - clip->y,
                             (uint32_t)tw, (uint32_t)th, clip->w, clip->h) ||
                (sc->prov.tile(sc->prov.ctx, tx, ty) >> 28) != 0u ||
                !sc->prov.walkable(sc->prov.ctx, tx, ty)) { continue; }

            for (size_t edge = 0; edge < 4u; ++edge) {
                int ox = offsets[edge][0], oy = offsets[edge][1];
                int nx = tx + ox, ny = ty + oy;
                if (nx < 0 || nx >= sc->prov.map_w || ny < 0 || ny >= sc->prov.map_h ||
                    sc->prov.walkable(sc->prov.ctx, nx, ny)) { continue; }

                /* Inset the edge shadows within the tile bounds used for strip culling. */
                items[n++] = (arc_gpu_shadow_item){
                    (float)dx + (0.5f + 0.21f * (float)(oy - ox)) * (float)tw,
                    (float)dy + (0.5f + 0.25f * (float)(ox + oy)) * (float)th,
                    0.575f * (float)tw, 0.5f * (float)th, 46u
                };
                if (n == sizeof items / sizeof items[0]) {
                    if (arc_gpu_fx_draw_shadows(g->fx, g->ren, gs, gs,
                                                items, n, 0.0f, 0.0f) < 0) { return -1; }
                    n = 0;
                }
            }
        }
    }
    return arc_gpu_fx_draw_shadows(g->fx, g->ren, gs, gs, items, n, 0.0f, 0.0f);
}

static int gpu_draw_ground(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                           arc_coop_cam cam, int tw, int th, gpu_bounds view,
                           gpu_bounds ground, uint64_t eff_gen, SDL_Texture *world_target)
{
    if (!sc->proj.iso_mode) {
        if (gpu_set_target(g, world_target) < 0 ||
            gpu_set_color(g->ren, ARC_SCENE_BG_COLOR) < 0 ||
            SDL_RenderClear(g->ren) < 0) {
            return -1;
        }
        for (int ty = view.y0; ty < view.y1; ++ty) {
            for (int tx = view.x0; tx < view.x1; ++tx) {
                if (gpu_draw_tile(g, sc, resolver, cam, tw, th, tx, ty, NULL, eff_gen) != 0) {
                    return -1;
                }
            }
        }
        return gpu_batch_flush(g);
    }

    const int mx = ARC_GPU_GROUND_MARGIN_X, my = ARC_GPU_GROUND_MARGIN_Y;
    if (g->render_w > INT_MAX - 2 * mx || g->render_h > INT_MAX - 2 * my) {
        return -1;
    }
    int gw = g->render_w + 2 * mx, gh = g->render_h + 2 * my;
    int want_gscale = 1;
    if (!g->ground_scale_2x_failed && g->quality == ARC_GPU_QUALITY_ULTRA &&
        (int64_t)g->scene_w >= (int64_t)g->render_w + g->render_w / 2 &&
        gw <= INT_MAX / 2 && gh <= INT_MAX / 2) {
        SDL_RendererInfo info;
        if (SDL_GetRendererInfo(g->ren, &info) == 0 &&
            (info.max_texture_width == 0 || info.max_texture_width >= gw * 2) &&
            (info.max_texture_height == 0 || info.max_texture_height >= gh * 2)) {
            want_gscale = 2;
        }
    }
    if (!g->ground_tex || g->ground_scale != want_gscale) {
        for (;;) {
            int pw = gw * want_gscale, ph = gh * want_gscale;
            SDL_Texture *t = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                               SDL_TEXTUREACCESS_TARGET, pw, ph);
            SDL_Texture *alt = t ? SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                                     SDL_TEXTUREACCESS_TARGET, pw, ph) : NULL;
            if (alt && SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE) == 0 &&
                SDL_SetTextureBlendMode(alt, SDL_BLENDMODE_NONE) == 0) {
                if (g->ground_tex) { SDL_DestroyTexture(g->ground_tex); }
                if (g->ground_tex_alt) { SDL_DestroyTexture(g->ground_tex_alt); }
                g->ground_tex = t;
                g->ground_tex_alt = alt;
                g->ground_valid = 0;
                break;
            }
            if (alt) { SDL_DestroyTexture(alt); }
            if (t) { SDL_DestroyTexture(t); }
            if (want_gscale == 1) { return -1; }
            g->ground_scale_2x_failed = 1;
            want_gscale = 1;
            if (g->ground_tex && g->ground_tex_alt && g->ground_scale == 1) { break; }
        }
        g->ground_scale = want_gscale;
    }
    int gs = g->ground_scale;

    int64_t dcam_x = (int64_t)cam.x - g->ground_cam_x;
    int64_t dcam_y = (int64_t)cam.y - g->ground_cam_y;
    int64_t wdx64 = (int64_t)sc->proj.origin_x_px - g->ground_anchor_ox -
                    (dcam_y - dcam_x) * (tw / 2);
    int64_t wdy64 = (int64_t)sc->proj.origin_y_px - g->ground_anchor_oy -
                    (dcam_x + dcam_y) * (th / 2);
    int meta_ok = g->ground_valid && g->ground_tex_alt &&
                  g->ground_tw == tw && g->ground_th == th &&
                  g->ground_cam_w == cam.w && g->ground_cam_h == cam.h &&
                  g->ground_map_gen == eff_gen && g->ground_scene_gen == sc->ground_cache_gen &&
                  g->ground_prov_ctx == sc->prov.ctx;
    int bounds_ok = view.x0 >= g->ground_rx0 && view.y0 >= g->ground_ry0 &&
                    view.x1 <= g->ground_rx1 && view.y1 <= g->ground_ry1;
    int hit = meta_ok && bounds_ok && wdx64 >= -mx && wdx64 <= mx && wdy64 >= -my && wdy64 <= my;
    int can_shift = meta_ok && !hit && (wdx64 != 0 || wdy64 != 0) &&
                    wdx64 > -(int64_t)gw && wdx64 < (int64_t)gw &&
                    wdy64 > -(int64_t)gh && wdy64 < (int64_t)gh;
    if (can_shift) {
        int sdx = (int)wdx64, sdy = (int)wdy64;
        int abs_dx = sdx < 0 ? -sdx : sdx, abs_dy = sdy < 0 ? -sdy : sdy;
        int copy_w = gw - abs_dx, copy_h = gh - abs_dy;
        int dst_y = sdy > 0 ? sdy : 0;
        SDL_Rect csrc = { sdx < 0 ? abs_dx * gs : 0, sdy < 0 ? abs_dy * gs : 0,
                          copy_w * gs, copy_h * gs };
        SDL_Rect cdst = { sdx > 0 ? sdx * gs : 0, dst_y * gs, copy_w * gs, copy_h * gs };
        uint64_t pin_overflow = sc->stats.pin_overflow;
        uint64_t fb0 = sc->stats.fallback_draws;
        if (gpu_set_target(g, g->ground_tex_alt) < 0 ||
            gpu_set_color(g->ren, 0xFF000000u) < 0 ||
            SDL_RenderClear(g->ren) < 0 ||
            SDL_RenderCopy(g->ren, g->ground_tex, &csrc, &cdst) < 0) {
            goto shift_fail;
        }

        SDL_Rect strips[2];
        int n_strips = 0;
        if (sdy > 0) {
            strips[n_strips++] = (SDL_Rect){ 0, 0, gw, sdy };
        } else if (sdy < 0) {
            strips[n_strips++] = (SDL_Rect){ 0, gh + sdy, gw, -sdy };
        }
        if (sdx > 0) {
            strips[n_strips++] = (SDL_Rect){ 0, dst_y, sdx, copy_h };
        } else if (sdx < 0) {
            strips[n_strips++] = (SDL_Rect){ gw + sdx, dst_y, -sdx, copy_h };
        }

        int64_t half_w = tw / 2, half_h = th / 2;
        for (int i = 0; i < n_strips; ++i) {
            const SDL_Rect *strip = &strips[i];
            SDL_Rect pstrip = { strip->x * gs, strip->y * gs, strip->w * gs, strip->h * gs };
            if (gpu_set_clip(g, &pstrip) < 0 ||
                gpu_set_color(g->ren, 0xFF000000u) < 0 ||
                SDL_RenderFillRect(g->ren, &pstrip) < 0) {
                goto shift_fail;
            }
            int sx0 = ground.x0, sy0 = ground.y0, sx1 = ground.x1, sy1 = ground.y1;
            if (half_w != 0 && half_h != 0) {
                int64_t min_x = INT64_MAX, min_y = INT64_MAX;
                int64_t max_x = INT64_MIN, max_y = INT64_MIN;
                int64_t den = 2 * half_w * half_h;
                for (int corner = 0; corner < 4; ++corner) {
                    int64_t sx = (int64_t)strip->x - mx + 39 + ((corner & 1) ? strip->w : 0);
                    int64_t sy = (int64_t)strip->y - my + ((corner & 2) ? strip->h : 0);
                    int64_t u = (sy - sc->proj.origin_y_px) * half_w;
                    int64_t v = (sx - sc->proj.origin_x_px) * half_h;
                    int64_t rx = u - v, ry = u + v;
                    if (rx < min_x) { min_x = rx; }
                    if (rx > max_x) { max_x = rx; }
                    if (ry < min_y) { min_y = ry; }
                    if (ry > max_y) { max_y = ry; }
                }
                sx0 = gpu_clamp_tile(cam.x + min_x / den - (min_x % den < 0) - 3, ground.x1);
                sy0 = gpu_clamp_tile(cam.y + min_y / den - (min_y % den < 0) - 3, ground.y1);
                sx1 = gpu_clamp_tile(cam.x + max_x / den + (max_x % den > 0) + 3, ground.x1);
                sy1 = gpu_clamp_tile(cam.y + max_y / den + (max_y % den > 0) + 3, ground.y1);
                if (sx0 < ground.x0) { sx0 = ground.x0; }
                if (sy0 < ground.y0) { sy0 = ground.y0; }
                if (sx1 < ground.x0) { sx1 = ground.x0; }
                if (sy1 < ground.y0) { sy1 = ground.y0; }
            }
            if (sx0 >= sx1 || sy0 >= sy1) { continue; }
            int64_t first = (int64_t)sx0 + sy0;
            int64_t last = (int64_t)sx1 + sy1 - 2;
            for (int64_t diag = first; diag <= last; ++diag) {
                int64_t ty0 = diag - ((int64_t)sx1 - 1);
                int64_t ty1 = diag - sx0 + 1;
                if (ty0 < sy0) { ty0 = sy0; }
                if (ty1 > sy1) { ty1 = sy1; }
                for (int64_t ty = ty0; ty < ty1; ++ty) {
                    if (gpu_draw_tile(g, sc, resolver, cam, tw, th,
                                      (int)(diag - ty), (int)ty, strip, eff_gen) != 0) {
                        goto shift_fail;
                    }
                }
            }
            if (gpu_draw_ground_ao(g, sc, cam, tw, th,
                                   (gpu_bounds){ sx0, sy0, sx1, sy1 }, strip) < 0) {
                goto shift_fail;
            }
        }
        if (gpu_set_clip(g, NULL) < 0) { goto shift_fail; }

        SDL_Texture *previous = g->ground_tex;
        g->ground_tex = g->ground_tex_alt;
        g->ground_tex_alt = previous;
        g->ground_rx0 = ground.x0;
        g->ground_ry0 = ground.y0;
        g->ground_rx1 = ground.x1;
        g->ground_ry1 = ground.y1;
        g->ground_anchor_ox = sc->proj.origin_x_px;
        g->ground_anchor_oy = sc->proj.origin_y_px;
        g->ground_cam_x = cam.x;
        g->ground_cam_y = cam.y;
        g->ground_valid = (sc->stats.pin_overflow == pin_overflow &&
                           sc->stats.fallback_draws == fb0);
        wdx64 = wdy64 = 0;
        g->stats.ground_cache_shifts++;
    } else if (!hit) {
        g->ground_upscale_dirty = 0;
        g->ground_valid = 0;
        if (gpu_set_target(g, g->ground_tex) < 0 ||
            gpu_set_color(g->ren, 0xFF000000u) < 0 ||
            SDL_RenderClear(g->ren) < 0) {
            return -1;
        }
        uint64_t pin_overflow = sc->stats.pin_overflow;
        uint64_t fb0 = sc->stats.fallback_draws;
        if (ground.x0 < ground.x1 && ground.y0 < ground.y1) {
            int64_t first = (int64_t)ground.x0 + ground.y0;
            int64_t last = (int64_t)ground.x1 + ground.y1 - 2;
            for (int64_t diag = first; diag <= last; ++diag) {
                int64_t ty0 = diag - (ground.x1 - 1);
                int64_t ty1 = diag - ground.x0 + 1;
                if (ty0 < ground.y0) { ty0 = ground.y0; }
                if (ty1 > ground.y1) { ty1 = ground.y1; }
                for (int64_t ty = ty0; ty < ty1; ++ty) {
                    if (gpu_draw_tile(g, sc, resolver, cam, tw, th,
                                      (int)(diag - ty), (int)ty, NULL, eff_gen) != 0) {
                        return -1;
                    }
                }
            }
        }
        const SDL_Rect full = { 0, 0, gw, gh };
        if (gpu_draw_ground_ao(g, sc, cam, tw, th, ground, &full) < 0) { return -1; }
        g->ground_rx0 = ground.x0;
        g->ground_ry0 = ground.y0;
        g->ground_rx1 = ground.x1;
        g->ground_ry1 = ground.y1;
        g->ground_anchor_ox = sc->proj.origin_x_px;
        g->ground_anchor_oy = sc->proj.origin_y_px;
        g->ground_cam_x = cam.x;
        g->ground_cam_y = cam.y;
        g->ground_cam_w = cam.w;
        g->ground_cam_h = cam.h;
        g->ground_tw = tw;
        g->ground_th = th;
        g->ground_map_gen = eff_gen;
        g->ground_scene_gen = sc->ground_cache_gen;
        g->ground_prov_ctx = sc->prov.ctx;
        g->ground_valid = (sc->stats.pin_overflow == pin_overflow &&
                           sc->stats.fallback_draws == fb0);
        wdx64 = wdy64 = 0;
        g->stats.ground_cache_rebuilds++;
    }

    if (gpu_set_target(g, world_target) < 0) { return -1; }
    SDL_Rect src = { mx - (int)wdx64, my - (int)wdy64, g->render_w, g->render_h };
    float sub_x = g->draw->cam_sub_x, sub_y = g->draw->cam_sub_y;
    int exact = sub_x == 0.0f && sub_y == 0.0f &&
                g->scene_w == g->render_w * gs && g->scene_h == g->render_h * gs;
    (void)SDL_SetTextureScaleMode(g->ground_tex, exact ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    if (exact) {
        src = (SDL_Rect){ src.x * gs, src.y * gs, src.w * gs, src.h * gs };
        if (SDL_RenderCopy(g->ren, g->ground_tex, &src, NULL) < 0) { return -1; }
    } else {
        src.x--;
        src.y--;
        src.w += 2;
        src.h += 2;
        int dx_l = -1, dy_l = -1;
        if (src.x < 0) { src.w += src.x; dx_l -= src.x; src.x = 0; }
        if (src.y < 0) { src.h += src.y; dy_l -= src.y; src.y = 0; }
        if (src.w > gw - src.x) { src.w = gw - src.x; }
        if (src.h > gh - src.y) { src.h = gh - src.y; }
        float dx = (float)dx_l + sub_x, dy = (float)dy_l + sub_y;
        /* A clamped cache edge can expose pixels from the previous frame. */
        if ((dx > 0.0f || dy > 0.0f || dx + (float)src.w < (float)g->render_w ||
             dy + (float)src.h < (float)g->render_h) &&
            (gpu_set_color(g->ren, 0xFF000000u) < 0 || SDL_RenderClear(g->ren) < 0)) {
            return -1;
        }
        SDL_FRect dst = {
            dx * g->draw->scale_x, dy * g->draw->scale_y,
            (float)src.w * g->draw->scale_x, (float)src.h * g->draw->scale_y
        };
        src = (SDL_Rect){ src.x * gs, src.y * gs, src.w * gs, src.h * gs };
        if (SDL_RenderCopyF(g->ren, g->ground_tex, &src, &dst) < 0) { return -1; }
    }
    g->stats.draws++;
    if (hit) { g->stats.ground_cache_hits++; }
    return 0;

shift_fail:
    gpu_batch_discard(g);
    (void)gpu_set_clip(g, NULL);
    g->ground_valid = 0;
    return -1;
}

static int gpu_object_in_view(arc_scene *sc, const arc_scene_obj *obj,
                              gpu_bounds view, int margin)
{
    sc->stats.objs_considered++;
    if (obj->tx < view.x0 - margin || obj->tx >= (int64_t)view.x1 + margin ||
        obj->ty < view.y0 - margin || obj->ty >= (int64_t)view.y1 + margin) {
        sc->stats.objs_culled++;
        sc->stats.objects_culled++;
        return 0;
    }
    if (obj->object_flags & ARC_SCENE_OBJ_FLAGS_NOT_DRAWN) {
        sc->stats.objects_skipped++;
        return 0;
    }
    return 1;
}

static int gpu_inline_players(const arc_gpu_ctx *g, const arc_scene *sc)
{
    return g->quality >= ARC_GPU_QUALITY_ENHANCED && sc->proj.iso_mode && sc->draw_markers;
}

static int gpu_player_in_view(arc_coop_cam cam, int tx, int ty)
{
    return tx >= cam.x && tx < (int64_t)cam.x + cam.w &&
           ty >= cam.y && ty < (int64_t)cam.y + cam.h;
}

static void gpu_player_body_rect(const arc_gpu_ctx *g, const arc_scene *sc,
                                 arc_coop_cam cam, int tx, int ty, uint32_t player_id,
                                 SDL_FRect *out)
{
    int p1 = player_id == 1u;
    int sx, sy;
    arc_scene_tile_to_screen(&sc->proj, cam, tx, ty,
                             p1 ? sc->p1_off_x : sc->p2_off_x,
                             p1 ? sc->p1_off_y : sc->p2_off_y, &sx, &sy);
    float sub_x = g->draw->cam_sub_x + (p1 ? g->draw->p1_sub_x : g->draw->p2_sub_x);
    float sub_y = g->draw->cam_sub_y + (p1 ? g->draw->p1_sub_y : g->draw->p2_sub_y);
    if (!p1 && tx == sc->coop.p1x && ty == sc->coop.p1y) {
        sub_x += 32.0f;
        sub_y += 16.0f;
    }
    *out = (SDL_FRect){ (float)sx - 18.0f + sub_x, (float)sy - 50.0f + sub_y,
                       36.0f, 66.0f };
}

static int gpu_object_visible_fow(const arc_scene *sc, const arc_scene_obj *obj)
{
    if (!sc->enable_fow || !sc->fow) { return 1; }
    uint8_t fs = arc_fow_tile_state(sc->fow, obj->tx, obj->ty);
    if (obj->object_type == 15u || obj->object_type == 16u || obj->object_type == 4u) {
        return fs == ARC_FOW_VISIBLE;
    }
    return fs != ARC_FOW_UNSEEN;
}

static int gpu_object_standing(const arc_scene_obj *obj)
{
    return !(obj->object_flags & ARC_SCENE_OBJ_FLAG_FLAT) &&
           !(obj->object_type == 3u && (obj->scenery_flags & ARC_SCENE_SCENERY_FLAG_UNDER_ALL));
}

static int gpu_object_additive(const arc_scene_obj *obj)
{
    uint32_t type = obj->art_id >> 28;
    return (obj->object_flags & ARC_SCENE_OBJ_FLAG_BLEND_ADD) != 0u || type == 9u ||
           (type == 14u && ((obj->art_id >> 8) & 1u) != 0u);
}

static int gpu_draw_shadows(arc_gpu_ctx *g, const arc_scene *sc, arc_coop_cam cam,
                            float skew_x, float skew_y, float strength,
                            const arc_scene_obj *objs, size_t count)
{
    if (!g->fx || !g->fx->shadow_tex) { return 0; }
    arc_gpu_shadow_item items[256];
    size_t n = 0;
    if (sc->draw_markers) {
        unsigned players = sc->coop.p2 != ARC_COOP_SPECTATE ? 2u : 1u;
        for (unsigned id = 1u; id <= players; ++id) {
            int tx = id == 1u ? sc->coop.p1x : sc->coop.p2x;
            int ty = id == 1u ? sc->coop.p1y : sc->coop.p2y;
            if (!gpu_player_in_view(cam, tx, ty)) { continue; }
            SDL_FRect body;
            gpu_player_body_rect(g, sc, cam, tx, ty, id, &body);
            items[n++] = (arc_gpu_shadow_item){ body.x + 18.0f, body.y + 70.0f, 42.0f, 18.0f,
                                               (uint8_t)(165.0f * strength) };
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const arc_scene_obj *obj = &objs[i];
        unsigned type = obj->object_type;
        if ((type != 15u && type != 16u && type != 2u && type != 3u) ||
            (obj->object_flags & ARC_SCENE_OBJ_FLAGS_NOT_DRAWN) ||
            !gpu_object_standing(obj) || gpu_object_additive(obj) ||
            !gpu_object_visible_fow(sc, obj)) { continue; }
        int sx, sy;
        arc_scene_tile_to_screen(&sc->proj, cam, obj->tx, obj->ty,
                                 obj->offset_x, obj->offset_y, &sx, &sy);
        float x = (float)sx + g->draw->cam_sub_x, y = (float)sy + 20.0f + g->draw->cam_sub_y;
        float w = type == 3u ? 58.0f : (type == 2u ? 38.0f : 40.0f);
        if (!gpu_visible_scene(g, x - w * 0.5f, y - w * 0.21f,
                               (uint32_t)w, (uint32_t)(w * 0.42f))) { continue; }
        items[n++] = (arc_gpu_shadow_item){ x, y, w, w * 0.42f,
                                           (uint8_t)(145.0f * strength) };
        if (n == 256u) {
            int rc = arc_gpu_fx_draw_shadows(g->fx, g->ren, g->draw->scale_x, g->draw->scale_y,
                                             items, n, skew_x, skew_y);
            if (rc < 0) { return rc; }
            n = 0u;
        }
    }
    if (n > 0u) {
        return arc_gpu_fx_draw_shadows(g->fx, g->ren, g->draw->scale_x, g->draw->scale_y,
                                       items, n, skew_x, skew_y);
    }
    return 0;
}

typedef struct {
    const arc_scene *sc;
    arc_coop_cam cam;
    int tw, th;
    float skew_x, skew_y, strength;
    int indoor;
    uint16_t tod_min;
    uint32_t anim_time_ms;
} gpu_entity_light;

static void gpu_build_entity_colors(const gpu_entity_light *light, SDL_Color base,
                                    SDL_Color out[4])
{
    uint16_t tod_min = light->tod_min;
    out[0] = out[1] = (SDL_Color){ 232u, 239u, 250u, base.a };
    if (!light->indoor && (tod_min == UINT16_MAX || (tod_min >= 360u && tod_min <= 1140u))) {
        float side = light->skew_x * (1.0f / 1.15f);
        for (size_t i = 0; i < 2u; ++i) {
            float warm = light->strength * (0.65f + (i == 0u ? side : -side) * 0.35f);
            out[i] = (SDL_Color){ (Uint8)(238.0f + 17.0f * warm),
                                  (Uint8)(241.0f + 10.0f * warm),
                                  (Uint8)(250.0f - 18.0f * warm), base.a };
        }
    }

    out[2] = out[3] = (SDL_Color){ 224u, 224u, 232u, base.a };
    for (size_t i = 0; i < 4u; ++i) {
        out[i].r = (Uint8)(out[i].r * (base.r / 255.0f));
        out[i].g = (Uint8)(out[i].g * (base.g / 255.0f));
        out[i].b = (Uint8)(out[i].b * (base.b / 255.0f));
    }
}

static arc_gpu_tex_entry gpu_entity_texture(const gpu_drawn_sprite *item)
{
    return (arc_gpu_tex_entry){
        .tex = item->tex, .atlas_page = item->atlas_page,
        .atlas_x = item->atlas_x, .atlas_y = item->atlas_y,
        .tex_w = item->tex_w, .tex_h = item->tex_h
    };
}

static int gpu_draw_entity_item(arc_gpu_ctx *g, const gpu_drawn_sprite *item,
                                const gpu_entity_light *light)
{
    if (!item->tex && item->atlas_page < 0) {
        return gpu_fill_scene_f(g, item->x, item->y, (float)item->w, (float)item->h,
                                item->color.fill);
    }

    const arc_gpu_tex_entry tex = gpu_entity_texture(item);
    SDL_Color c[4] = { item->color.tint, item->color.tint, item->color.tint, item->color.tint };
    if (item->lit && light) { gpu_build_entity_colors(light, item->color.tint, c); }
    if (gpu_batch_push_quad_ex_f(g, &tex, item->x, item->y, item->w, item->h, item->flip,
                                 item->blend, c, item->sway, 0.0f) != 0) { return -1; }
    if (item->flash.a) {
        const SDL_Color fc[4] = { item->flash, item->flash, item->flash, item->flash };
        return gpu_batch_push_quad_ex_f(g, &tex, item->x, item->y, item->w, item->h, item->flip,
                                        SDL_BLENDMODE_ADD, fc, item->sway, 0.0f);
    }
    return 0;
}

static void gpu_cast_shadow_offsets(uint32_t h, float skew_x, float skew_y,
                                    float *top_dx, float *top_dy)
{
    *top_dx = (float)h * 0.55f * skew_x;
    *top_dy = (float)h * (0.65f + 0.35f * skew_y);
}

static int gpu_push_cast_silhouette(arc_gpu_ctx *g, const arc_gpu_tex_entry *e,
                                    float fx, float fy, uint32_t w, uint32_t h,
                                    SDL_RendererFlip flip, float skew_x, float skew_y,
                                    float strength, uint8_t alpha);

static int gpu_draw_entity_shadow(arc_gpu_ctx *g, const gpu_drawn_sprite *item,
                                  const gpu_entity_light *light)
{
    const arc_gpu_tex_entry tex = gpu_entity_texture(item);
    return gpu_push_cast_silhouette(g, &tex, item->x, item->y, item->w, item->h,
                                    item->flip, light->skew_x, light->skew_y,
                                    light->strength, item->color.tint.a);
}

/* A convex quad clipped by four planes has at most eight vertices. */
static int gpu_clip_reflection_plane(const SDL_Vertex *in, int count,
                                     SDL_Vertex out[8], SDL_FPoint center, SDL_FPoint normal)
{
    SDL_Vertex prev = in[count - 1];
    float d_prev = (prev.position.x - center.x) * normal.x +
                   (prev.position.y - center.y) * normal.y - 1.0f;
    int n = 0;
    for (int i = 0; i < count; ++i) {
        SDL_Vertex cur = in[i];
        float d_cur = (cur.position.x - center.x) * normal.x +
                      (cur.position.y - center.y) * normal.y - 1.0f;
        if ((d_prev < 0.0f && d_cur > 0.0f) || (d_prev > 0.0f && d_cur < 0.0f)) {
            float t = d_prev / (d_prev - d_cur);
            out[n++] = (SDL_Vertex){
                { prev.position.x + (cur.position.x - prev.position.x) * t,
                  prev.position.y + (cur.position.y - prev.position.y) * t },
                cur.color,
                { prev.tex_coord.x + (cur.tex_coord.x - prev.tex_coord.x) * t,
                  prev.tex_coord.y + (cur.tex_coord.y - prev.tex_coord.y) * t }
            };
        }
        if (d_cur <= 0.0f) { out[n++] = cur; }
        prev = cur;
        d_prev = d_cur;
    }
    return n;
}

static int gpu_draw_entity_reflection(arc_gpu_ctx *g, const gpu_drawn_sprite *item,
                                      const gpu_entity_light *light)
{
    if (!item->reflect || (!item->tex && item->atlas_page < 0) || !light || !light->sc || !g->fx ||
        g->fx->water_count == 0u || !arc_gpu_fx_is_near_water(g->fx, item->tx, item->ty)) {
        return 0;
    }
    float ripple_x = sinf((float)light->anim_time_ms * 0.005f + item->x * 0.05f) * 2.0f;
    uint32_t rh = (uint32_t)(((uint64_t)item->h * 65u) / 100u);
    if (rh == 0u) { rh = 1u; }
    SDL_Color refl = { 180u, 210u, 235u, (Uint8)((uint32_t)item->color.tint.a * 65u / 255u) };
    SDL_Texture *tex = item->atlas_page >= 0 ? g->atlas[item->atlas_page].tex : item->tex;
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    if (item->atlas_page >= 0) {
        const float inv = 1.0f / (float)ARC_GPU_ATLAS_DIM;
        u0 = (float)item->atlas_x * inv;
        v0 = (float)item->atlas_y * inv;
        u1 = (float)(item->atlas_x + item->tex_w) * inv;
        v1 = (float)(item->atlas_y + item->tex_h) * inv;
    }
    SDL_RendererFlip rflip = item->flip ^ SDL_FLIP_VERTICAL;
    if (rflip & SDL_FLIP_HORIZONTAL) { float u = u0; u0 = u1; u1 = u; }
    if (rflip & SDL_FLIP_VERTICAL) { float v = v0; v0 = v1; v1 = v; }

    float x0 = item->x + ripple_x, y0 = item->y + (float)item->h * 0.85f;
    float x1 = x0 + (float)item->w, y1 = y0 + (float)rh;
    float skew = -item->sway * 0.5f;
    const SDL_Vertex quad[4] = {
        { { x0 + skew, y0 }, refl, { u0, v0 } },
        { { x1 + skew, y0 }, refl, { u1, v0 } },
        { { x1, y1 }, refl, { u1, v1 } },
        { { x0, y1 }, refl, { u0, v1 } }
    };
    float left = fminf(x0, x0 + skew), right = fmaxf(x1, x1 + skew);
    float hx = (float)light->tw * 0.5f, hy = (float)light->th * 0.5f;
    float nx = 1.0f / hx, ny = 1.0f / hy;
    const SDL_FPoint iso_normals[4] = { { nx, ny }, { -nx, ny }, { nx, -ny }, { -nx, -ny } };
    const SDL_FPoint rect_normals[4] = { { nx, 0.0f }, { -nx, 0.0f },
                                         { 0.0f, ny }, { 0.0f, -ny } };
    const SDL_FPoint *normals = light->sc->proj.iso_mode ? iso_normals : rect_normals;
    int started = 0;
    for (size_t i = 0; i < g->fx->water_count; ++i) {
        arc_gpu_water_pt pt = g->fx->water_pts[i];
        int64_t dx = (int64_t)pt.tx - item->tx, dy = (int64_t)pt.ty - item->ty;
        if (dx < -3 || dx > 3 || dy < -3 || dy > 3) { continue; }

        int sx, sy;
        arc_scene_tile_to_screen(&light->sc->proj, light->cam, pt.tx, pt.ty,
                                 light->sc->proj.iso_mode ? 0 : light->tw / 2,
                                 light->th / 2, &sx, &sy);
        SDL_FPoint center = { (float)sx + g->draw->cam_sub_x,
                              (float)sy + g->draw->cam_sub_y };
        if (right <= center.x - hx || left >= center.x + hx ||
            y1 <= center.y - hy || y0 >= center.y + hy) { continue; }

        SDL_Vertex poly[2][8];
        memcpy(poly[0], quad, sizeof quad);
        int nv = 4;
        for (int p = 0; p < 4 && nv >= 3; ++p) {
            nv = gpu_clip_reflection_plane(poly[p % 2], nv, poly[(p + 1) % 2],
                                           center, normals[p]);
        }
        if (nv < 3) { continue; }
        if (!started) {
            if (gpu_batch_flush(g) != 0 ||
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND) < 0) { return -1; }
            started = 1;
            if (item->atlas_page >= 0) {
                g->atlas[item->atlas_page].last_used_frame = g->stats.frames + 1u;
                g->stats.atlas_hits++;
            }
        }
        for (int k = 0; k < nv; ++k) {
            poly[0][k].position.x *= g->draw->scale_x;
            poly[0][k].position.y *= g->draw->scale_y;
        }
        int idx[18];
        for (int k = 1; k < nv - 1; ++k) {
            int base = (k - 1) * 3;
            idx[base] = 0;
            idx[base + 1] = k;
            idx[base + 2] = k + 1;
        }
        if (SDL_RenderGeometry(g->ren, tex, poly[0], nv, idx, (nv - 2) * 3) < 0) {
            return -1;
        }
        g->stats.draws++;
    }
    return 0;
}

static int gpu_submit_entity(arc_gpu_ctx *g, const arc_gpu_tex_entry *e, gpu_drawn_sprite item,
                             const gpu_entity_light *light)
{
    item.atlas_page = -1;
    if (e) {
        item.tex = e->tex;
        item.atlas_page = e->atlas_page;
        item.atlas_x = e->atlas_x;
        item.atlas_y = e->atlas_y;
        item.tex_w = e->tex_w ? e->tex_w : e->w;
        item.tex_h = e->tex_h ? e->tex_h : e->h;
    }
    gpu_entity_queue *queue = g->draw->entities;
    if (!queue) {
        if (item.casts_shadow && light && gpu_draw_entity_shadow(g, &item, light) != 0) { return -1; }
        if (gpu_draw_entity_reflection(g, &item, light) != 0) { return -1; }
        return gpu_draw_entity_item(g, &item, light);
    }
    if (queue->count == queue->capacity) {
        if (queue->capacity > SIZE_MAX / sizeof *queue->items / 2u) { return -1; }
        size_t capacity = queue->capacity ? queue->capacity * 2u : 64u;
        gpu_drawn_sprite *items = realloc(queue->items, capacity * sizeof *items);
        if (!items) { return -1; }
        queue->items = items;
        queue->capacity = capacity;
    }
    queue->items[queue->count++] = item;
    /* Cache entries can be reused during collection. Keep the texture storage alive for replay. */
    if (item.atlas_page >= 0) {
        g->atlas[item.atlas_page].last_used_frame = g->stats.frames + 1u;
    } else if (e) {
        queue->last_use[e - g->entries] = queue->count;
    }
    return 0;
}

static float gpu_wind_sway_x(uint32_t anim_time_ms, int32_t tx, int32_t ty,
                             uint8_t weather_kind, int indoor)
{
    if (indoor) { return 0.0f; }
    uint32_t seed = ((uint32_t)tx * 73u) ^ ((uint32_t)ty * 151u);
    float phase = (float)anim_time_ms * 0.002f + (float)(seed % 1024u) * (6.2831853f / 1024.0f);
    float amp = weather_kind == 0u ? 1.3f : (weather_kind == 1u ? 2.2f : 3.4f);
    return amp * (0.7f * sinf(phase) + 0.3f * sinf(2.0f * phase + 1.0f));
}

static int gpu_push_cast_silhouette(arc_gpu_ctx *g, const arc_gpu_tex_entry *e,
                                    float fx, float fy, uint32_t w, uint32_t h,
                                    SDL_RendererFlip flip, float skew_x, float skew_y,
                                    float strength, uint8_t alpha)
{
    float top_dx, top_dy;
    gpu_cast_shadow_offsets(h, skew_x, skew_y, &top_dx, &top_dy);
    const SDL_Color shadow = { 8u, 12u, 22u, (Uint8)(92.0f * strength * (alpha / 255.0f)) };
    const SDL_Color c[4] = { shadow, shadow, shadow, shadow };
    return gpu_batch_push_quad_ex_f(g, e, fx, fy, w, h, flip, SDL_BLENDMODE_BLEND, c, top_dx, top_dy);
}

static int gpu_finish_entities(arc_gpu_ctx *g, gpu_entity_queue *queue,
                               const gpu_entity_light *light, int rc)
{
    g->draw->entities = NULL;
    for (size_t i = 0; rc == 0 && i < queue->count; ++i) {
        const gpu_drawn_sprite *item = &queue->items[i];
        if (!item->casts_shadow) { continue; }
        const arc_gpu_tex_entry tex = gpu_entity_texture(item);
        rc = gpu_push_cast_silhouette(g, &tex, item->x, item->y, item->w, item->h,
                                      item->flip, light->skew_x, light->skew_y,
                                      light->strength, item->color.tint.a);
    }
    for (size_t i = 0; rc == 0 && i < queue->count; ++i) {
        rc = gpu_draw_entity_reflection(g, &queue->items[i], light);
    }
    for (size_t i = 0; rc == 0 && i < queue->count; ++i) {
        rc = gpu_draw_entity_item(g, &queue->items[i], light);
    }
    if (rc == 0) { rc = gpu_batch_flush(g); }
    else { gpu_batch_discard(g); }
    for (size_t i = 0; i < queue->count; ++i) {
        if (queue->items[i].owns_tex) { SDL_DestroyTexture(queue->items[i].tex); }
    }
    free(queue->items);
    return rc;
}

static SDL_Color gpu_hit_flash_alpha(arc_gpu_ctx *g, const arc_gpu_frame_overlays *ov,
                                    uint32_t player_id, int32_t tx, int32_t ty)
{
    SDL_Color color = { 0, 0, 0, 0 };
    if (g->quality < ARC_GPU_QUALITY_ENHANCED || !ov || !ov->hit_flashes) { return color; }
    for (size_t i = 0; i < ov->hit_flash_count; ++i) {
        const arc_gpu_hit_flash *hit = &ov->hit_flashes[i];
        if (hit->age_ms >= hit->dur_ms || hit->is_player != player_id ||
            (player_id == 0u && (hit->tx != tx || hit->ty != ty))) { continue; }
        Uint8 a = (Uint8)(((hit->argb >> 24) & 255u) *
                          (1.0f - (float)hit->age_ms / (float)hit->dur_ms));
        if (a > color.a) {
            color = (SDL_Color){ (Uint8)((hit->argb >> 16) & 255u),
                                 (Uint8)((hit->argb >> 8) & 255u),
                                 (Uint8)(hit->argb & 255u), a };
        }
        if (g->fx) { g->fx->has_live_fx = 1; }
    }
    return color;
}

typedef struct {
    int tx, ty;
    uint32_t id, color;
    SDL_FRect body;
} gpu_player_slot;

static int gpu_draw_player(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                            arc_coop_cam cam, int tw, int th, int tx, int ty,
                            uint32_t player_id, uint32_t badge_color,
                            const arc_gpu_frame_overlays *ov, const gpu_entity_light *light);

static int gpu_draw_object_list(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                                arc_coop_cam cam, int tw, int th, gpu_bounds view,
                                uint64_t eff_gen, const arc_scene_obj *objs, size_t count,
                                int pre_sorted, const arc_gpu_frame_overlays *ov)
{
    int margin = sc->proj.iso_mode ? ARC_SCENE_OBJECT_CULL_MARGIN_TILES : 0;
    int enhanced = g->quality >= ARC_GPU_QUALITY_ENHANCED;
    int enhanced_iso = enhanced && sc->proj.iso_mode;
    gpu_entity_light light = { .sc = sc, .cam = cam, .tw = tw, .th = th,
                               .indoor = ov ? ov->indoor : 0,
                               .tod_min = ov ? ov->time_of_day_min : UINT16_MAX,
                               .anim_time_ms = sc->anim_time_ms };
    uint8_t weather_kind = ov ? ov->weather_kind : 0u;
    if (enhanced_iso) {
        arc_gpu_fx_sun_shadow_params(light.tod_min, light.indoor,
                                     &light.skew_x, &light.skew_y, &light.strength);
        if (gpu_draw_shadows(g, sc, cam, light.skew_x, light.skew_y, light.strength,
                             objs, count) < 0) {
            return -1;
        }
    }
    gpu_player_slot players[2] = {
        { .tx = sc->coop.p1x, .ty = sc->coop.p1y, .id = 1u, .color = ARC_SCENE_P1_MARKER_COLOR },
        { .tx = sc->coop.p2x, .ty = sc->coop.p2y, .id = 2u, .color = ARC_SCENE_P2_MARKER_COLOR }
    };
    size_t player_count = 0, drawn = 0;
    if (gpu_inline_players(g, sc)) {
        size_t active = sc->coop.p2 != ARC_COOP_SPECTATE ? 2u : 1u;
        for (size_t i = 0; i < active; ++i) {
            gpu_player_slot p = players[i];
            if (!gpu_player_in_view(cam, p.tx, p.ty)) { continue; }
            gpu_player_body_rect(g, sc, cam, p.tx, p.ty, p.id, &p.body);
            p.body.x += 4.0f;
            p.body.y += 4.0f;
            p.body.w -= 8.0f;
            p.body.h -= 8.0f;
            players[player_count++] = p;
        }
        if (player_count == 2u) {
            int64_t d1 = (int64_t)players[0].tx + players[0].ty;
            int64_t d2 = (int64_t)players[1].tx + players[1].ty;
            if (d2 < d1 || (d2 == d1 && players[1].ty < players[0].ty)) {
                gpu_player_slot p1 = players[0];
                players[0] = players[1];
                players[1] = p1;
            }
        }
    }
    gpu_entity_queue queue = {0};
    if (enhanced_iso) { g->draw->entities = &queue; }
    int rc = 0;
    for (size_t i = 0; i < count; ++i) {
        const arc_scene_obj *obj = &objs[i];
        if (pre_sorted && !gpu_object_in_view(sc, obj, view, margin)) { continue; }
        if (!gpu_object_visible_fow(sc, obj)) { continue; }
        int standing = enhanced && gpu_object_standing(obj);
        if (standing && drawn < player_count) {
            int64_t depth = (int64_t)obj->tx + obj->ty;
            while (drawn < player_count) {
                const gpu_player_slot *p = &players[drawn];
                int64_t p_depth = (int64_t)p->tx + p->ty;
                if (!(depth > p_depth ||
                      (depth == p_depth && obj->object_type != 0u && obj->object_type != 1u &&
                       obj->ty > p->ty))) { break; }
                rc = gpu_draw_player(g, sc, resolver, cam, tw, th, p->tx, p->ty,
                                     p->id, p->color, ov, &light);
                if (rc != 0) { break; }
                ++drawn;
            }
            if (rc != 0) { break; }
        }
        int sx, sy;
        arc_scene_tile_to_screen(&sc->proj, cam, obj->tx, obj->ty,
                                 obj->offset_x, obj->offset_y, &sx, &sy);

        char path[ARC_SCENE_PATH_MAX];
        uint32_t frame = 0, rot = 0;
        if (!sc->artres ||
            !arc_scene_resolve_object_cached(sc, resolver, eff_gen, obj->art_id,
                                             path, &frame, &rot)) {
            goto fallback;
        }
        const arc_artres_parsed *pa = arc_artres_touch_parsed(sc->artres, path);
        const arc_art *art = arc_artres_parsed_get_art(pa);
        if (!art) {
            sc->stats.object_fallbacks_parse++;
            goto fallback;
        }

        uint32_t type = obj->art_id >> 28;
        int is_static = (art->hdr.flags & ARC_ART_FLAG_STATIC) != 0;
        uint32_t stored_dir = is_static ? 0u : rot % 8u;
        uint32_t frame_count = art->hdr.frame_count;
        int auto_loop = 0;
        if (sc->anim_time_ms > 0u && frame_count > 1u) {
            auto_loop = (obj->object_type == 3u && (obj->scenery_flags & 1u) == 0u &&
                         is_static && frame == 0u) ||
                        (type == 9u && frame == 0u) ||
                        (type == 14u && (obj->scenery_flags & 1u) == 0u &&
                         is_static && frame == 0u);
            if (auto_loop) {
                uint32_t fps = art->hdr.frame_rate > 0u ? art->hdr.frame_rate : 8u;
                uint32_t phase = (((uint32_t)obj->tx * 73u) ^
                                  ((uint32_t)obj->ty * 151u)) % frame_count;
                frame = (uint32_t)(((uint64_t)sc->anim_time_ms * fps / 1000u + phase) %
                                   frame_count);
            } else if (frame >= frame_count &&
                       (type == 2u || type == 12u || type == 13u || type == 14u)) {
                frame %= frame_count;
            }
        }

        uint32_t flat_frame = 0, w = 0, h = 0;
        int32_t cx = 0, cy = 0;
        if (frame_count == 0u || arc_art_frame_index(art, stored_dir, frame, &flat_frame) != 0 ||
            arc_artres_parsed_frame_metrics(pa, flat_frame, &w, &h, &cx, &cy) != 0 ||
            w == 0u || h == 0u) {
            goto fallback;
        }

        int is_wall_portal = sc->proj.iso_mode && (type == 1u || type == 3u);
        int is_wall_portal_hflip = is_wall_portal && (obj->art_id & 1u) != 0u;
        int64_t dx, dy;
        if (sc->proj.iso_mode) {
            int64_t adjusted_cx = cx, adjusted_cy = cy;
            if (is_wall_portal && (rot < 2u || rot > 5u)) {
                adjusted_cx -= 40;
                adjusted_cy += 20;
            }
            if (is_wall_portal_hflip) { adjusted_cx = (int64_t)w - adjusted_cx - 2; }
            dx = (int64_t)sx - adjusted_cx;
            dy = (int64_t)sy + 20 - adjusted_cy;
        } else {
            dx = (int64_t)sx + (tw - (int64_t)w) / 2;
            dy = (int64_t)sy + (th - (int64_t)h) / 2;
        }
        float fx = (float)dx + g->draw->cam_sub_x, fy = (float)dy + g->draw->cam_sub_y;
        int is_blend_add = sc->proj.iso_mode && gpu_object_additive(obj);
        int lit = enhanced_iso && standing && !is_blend_add;
        int scenery = obj->object_type == 3u;
        int critter = obj->object_type == 15u || obj->object_type == 16u;
        int casts_shadow = lit && (critter || (scenery && h >= 24u));
        float sway = lit && scenery && h >= 36u
            ? gpu_wind_sway_x(sc->anim_time_ms, obj->tx, obj->ty, weather_kind, light.indoor)
            : 0.0f;
        float sh_dx, sh_dy;
        gpu_cast_shadow_offsets(h, light.skew_x, light.skew_y, &sh_dx, &sh_dy);
        if (!gpu_visible_deformed(g, fx, fy, w, h, sway, 0.0f) &&
            !(casts_shadow && gpu_visible_deformed(g, fx, fy, w, h, sh_dx, sh_dy))) {
            sc->stats.objs_culled++;
            sc->stats.objects_culled++;
            continue;
        }

        if (auto_loop) { sc->stats.last_frame_auto_anim_objs++; }
        int obj_pal = (type != 0u && type != 1u && type != 10u && type != 11u)
                      ? (int)((obj->art_id >> 4) & 3u) : 0;
        int gpu_err = 0;
        const arc_gpu_tex_entry *e = gpu_art_tex(g, sc, pa, flat_frame,
                                                (uint8_t)obj_pal, &w, &h, 0, &gpu_err);
        if (gpu_err != 0) { rc = -1; break; }
        if (!e) { goto fallback; }

        SDL_RendererFlip flip = is_wall_portal_hflip ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE;
        SDL_Color color = { 255, 255, 255, 255 };
        if (standing && !is_blend_add &&
            (obj->object_type == 0u || obj->object_type == 1u || obj->object_type == 3u)) {
            for (size_t p = 0; p < drawn; ++p) {
                const SDL_FRect *b = &players[p].body;
                if (fx < b->x + b->w && fx + (float)w > b->x &&
                    fy < b->y + b->h && fy + (float)h > b->y) {
                    color.a = 118;
                    break;
                }
            }
        }
        gpu_drawn_sprite item = {
            .x = fx, .y = fy, .w = w, .h = h, .flip = flip, .sway = sway,
            .blend = is_blend_add ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND,
            .color.tint = color, .lit = lit, .casts_shadow = casts_shadow,
            .tx = obj->tx, .ty = obj->ty,
            .reflect = (uint8_t)(lit && (critter || (scenery && h >= 24u)))
        };
        if (enhanced && critter) { item.flash = gpu_hit_flash_alpha(g, ov, 0u, obj->tx, obj->ty); }
        rc = gpu_submit_entity(g, e, item, &light);
        if (rc != 0) { break; }
        if (enhanced && is_blend_add) {
            arc_gpu_fx_record_emissive(g->fx, fx + (float)w * 0.5f, fy + (float)h * 0.5f,
                                       fmaxf((float)w, (float)h) * 0.7f, 255, 210, 140, 160);
        }
        sc->stats.objects_drawn++;
        sc->stats.obj_sprites_drawn++;
        continue;

fallback:
        {
            float bx = (float)sx + g->draw->cam_sub_x;
            float by = (float)sy + g->draw->cam_sub_y;
            if (!gpu_visible_scene(g, bx, by, (uint32_t)tw, (uint32_t)th)) {
                sc->stats.objs_culled++;
                sc->stats.objects_culled++;
                continue;
            }
            int bw = tw / 2, bh = th / 2;
            if (bw < 4) { bw = tw; }
            if (bh < 4) { bh = th; }
            rc = gpu_submit_entity(g, NULL, (gpu_drawn_sprite){
                .x = bx + (tw - bw) / 2, .y = by + (th - bh) / 2, .w = bw, .h = bh,
                .color.fill = ARC_SCENE_FALLBACK_OBJ_COLOR
            }, NULL);
            if (rc != 0) { break; }
        }
        sc->stats.fallback_draws++;
        sc->stats.object_fallbacks++;
    }
    for (; rc == 0 && drawn < player_count; ++drawn) {
        const gpu_player_slot *p = &players[drawn];
        rc = gpu_draw_player(g, sc, resolver, cam, tw, th, p->tx, p->ty, p->id, p->color,
                             ov, &light);
    }
    if (enhanced_iso) { return gpu_finish_entities(g, &queue, &light, rc); }
    if (rc != 0) {
        gpu_batch_discard(g);
        return rc;
    }
    return gpu_batch_flush(g);
}

static int gpu_draw_objects(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                            arc_coop_cam cam, int tw, int th, gpu_bounds view,
                            uint64_t eff_gen, const arc_gpu_frame_overlays *ov,
                            int *players_drawn_out)
{
    *players_drawn_out = 0;
    sc->stats.last_frame_auto_anim_objs = 0u;
    size_t pre_count = 0;
    const arc_scene_obj *pre_objs = sc->prov.sorted_objects
        ? sc->prov.sorted_objects(sc->prov.ctx, sc->proj.iso_mode, &pre_count) : NULL;
    if (!pre_objs && (!sc->prov.object_count || !sc->prov.object_at)) {
        *players_drawn_out = gpu_inline_players(g, sc);
        return gpu_draw_object_list(g, sc, resolver, cam, tw, th, view, eff_gen, NULL, 0, 0, ov);
    }

    if (pre_objs) {
        *players_drawn_out = gpu_inline_players(g, sc);
        return gpu_draw_object_list(g, sc, resolver, cam, tw, th, view, eff_gen,
                                    pre_objs, pre_count, 1, ov);
    }

    size_t count = sc->prov.object_count(sc->prov.ctx);
    arc_scene_obj stack_objs[512];
    arc_scene_obj *objs = stack_objs;
    if (count > sizeof stack_objs / sizeof *stack_objs) {
        if (count > g->objs_scratch_cap) {
            if (count > SIZE_MAX / sizeof *objs) { return -1; }
            arc_scene_obj *next = realloc(g->objs_scratch, count * sizeof *objs);
            if (!next) { return -1; }
            g->objs_scratch = next;
            g->objs_scratch_cap = count;
        }
        objs = g->objs_scratch;
    }

    int margin = sc->proj.iso_mode ? ARC_SCENE_OBJECT_CULL_MARGIN_TILES : 0;
    size_t valid_count = 0;
    for (size_t i = 0; i < count; ++i) {
        arc_scene_obj obj = {0};
        if (sc->prov.object_at(sc->prov.ctx, i, &obj) == 0 &&
            gpu_object_in_view(sc, &obj, view, margin)) {
            objs[valid_count++] = obj;
        }
    }
    int rc = -1;
    if (arc_scene_sort_objects(objs, valid_count, sc->proj.iso_mode) == 0) {
        *players_drawn_out = gpu_inline_players(g, sc);
        rc = gpu_draw_object_list(g, sc, resolver, cam, tw, th, view, eff_gen,
                                  objs, valid_count, 0, ov);
    }
    return rc;
}

static int gpu_draw_player(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                            arc_coop_cam cam, int tw, int th, int tx, int ty,
                            uint32_t player_id, uint32_t badge_color,
                            const arc_gpu_frame_overlays *ov, const gpu_entity_light *light)
{
    if (!gpu_player_in_view(cam, tx, ty)) { return 0; }

    int p1 = player_id == 1u;
    float sub_x = g->draw->cam_sub_x + (p1 ? g->draw->p1_sub_x : g->draw->p2_sub_x);
    float sub_y = g->draw->cam_sub_y + (p1 ? g->draw->p1_sub_y : g->draw->p2_sub_y);
    int sx, sy;
    arc_scene_tile_to_screen(&sc->proj, cam, tx, ty,
                             p1 ? sc->p1_off_x : sc->p2_off_x,
                             p1 ? sc->p1_off_y : sc->p2_off_y, &sx, &sy);

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 0, rot = 0;
    int resolved = resolver(sc->prov.ctx, ARC_SCENE_ART_PLAYER, player_id,
                            path, sizeof path, &frame, &rot) == 0;
    if (resolved && sc->artres) {
        const arc_artres_parsed *pa = arc_artres_touch_parsed(sc->artres, path);
        uint32_t flat_frame = frame, w = 0, h = 0;
        int32_t cx = 0, cy = 0;
        int has_hotspot = 0;
        if (sc->proj.iso_mode) {
            const arc_art *art = arc_artres_parsed_get_art(pa);
            if (art && art->hdr.frame_count > 0u) {
                uint32_t dir = (art->hdr.flags & ARC_ART_FLAG_STATIC) ? 0u : rot % 8u;
                uint32_t dir_frame;
                if (arc_art_frame_index(art, dir, frame % art->hdr.frame_count, &dir_frame) == 0) {
                    flat_frame = dir_frame;
                }
            }
            has_hotspot = arc_artres_parsed_frame_metrics(pa, flat_frame, NULL, NULL, &cx, &cy) == 0 &&
                          (cx != 0 || cy != 0);
        }

        int pal = p1 ? sc->p1_pal : sc->p2_pal;
        int gpu_err = 0;
        const arc_gpu_tex_entry *e = gpu_art_tex(g, sc, pa, flat_frame,
                                                (uint8_t)(pal >= 0 && pal < 4 ? pal : UINT8_MAX),
                                                &w, &h, 0, &gpu_err);
        if (gpu_err != 0) {
            gpu_batch_discard(g);
            return -1;
        }
        if (e) {
            int64_t dx = sx, dy = sy;
            if (sc->proj.iso_mode) {
                if (!p1 && tx == sc->coop.p1x && ty == sc->coop.p1y) {
                    dx += 32;
                    dy += 16;
                }
                dx -= has_hotspot ? cx : (int)(w / 2u);
                dy += has_hotspot ? 20 - (int64_t)cy : (th - (int64_t)h) / 2;
            } else {
                dx += (tw - (int64_t)w) / 2;
                dy += (th - (int64_t)h) / 2;
            }
            float fx = (float)dx + sub_x, fy = (float)dy + sub_y;
            int lit = g->quality >= ARC_GPU_QUALITY_ENHANCED && sc->proj.iso_mode;
            float sh_dx, sh_dy;
            gpu_cast_shadow_offsets(h, light->skew_x, light->skew_y, &sh_dx, &sh_dy);
            if (!(gpu_visible_deformed(g, fx, fy, w, h, 0.0f, 0.0f) ||
                  (lit && gpu_visible_deformed(g, fx, fy, w, h, sh_dx, sh_dy)))) { return 0; }
            gpu_drawn_sprite item = {
                .x = fx, .y = fy, .w = w, .h = h, .flip = SDL_FLIP_NONE,
                .blend = SDL_BLENDMODE_BLEND, .color.tint = { 255, 255, 255, 255 },
                .lit = lit, .casts_shadow = lit,
                .tx = tx, .ty = ty, .reflect = (uint8_t)lit,
                .flash = gpu_hit_flash_alpha(g, ov, player_id, tx, ty)
            };
            if (gpu_submit_entity(g, e, item, light) != 0) { return -1; }
            sc->stats.player_sprites_drawn++;
            return 0;
        }
    }

    int mw = tw / 3, mh = th / 3;
    if (mw < 4) { mw = tw > 2 ? tw - 2 : 2; }
    if (mh < 4) { mh = th > 2 ? th - 2 : 2; }
    float mx = (float)sx + (sc->proj.iso_mode ? -mw / 2 : (tw - mw) / 2) + sub_x;
    float my = (float)sy + (th - mh) / 2 + sub_y;
    gpu_drawn_sprite item = {
        .x = mx, .y = my, .w = mw, .h = mh, .atlas_page = -1, .color.fill = badge_color
    };
    if (gpu_submit_entity(g, NULL, item, light) != 0) { return -1; }
    if (mw > 2 && mh > 2) {
        item.x = mx + 1.0f; item.y = my + 1.0f;
        item.w = mw - 2; item.h = mh - 2; item.color.fill = 0xFF181820u;
        if (gpu_submit_entity(g, NULL, item, light) != 0) { return -1; }
    }
    if (resolved) { sc->stats.fallback_draws++; }
    return 0;
}

static int gpu_draw_players(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                             arc_coop_cam cam, int tw, int th, const arc_gpu_frame_overlays *ov)
{
    if (!sc->draw_markers) { return gpu_batch_flush(g); }

    gpu_entity_light light = { .sc = sc, .cam = cam, .tw = tw, .th = th,
                               .indoor = ov ? ov->indoor : 0,
                               .tod_min = ov ? ov->time_of_day_min : UINT16_MAX,
                               .anim_time_ms = sc->anim_time_ms };
    arc_gpu_fx_sun_shadow_params(light.tod_min, light.indoor,
                                 &light.skew_x, &light.skew_y, &light.strength);
    int p2_active = sc->coop.p2 != ARC_COOP_SPECTATE;
    int p2_first = p2_active && sc->proj.iso_mode &&
                   (int64_t)sc->coop.p2x + sc->coop.p2y < (int64_t)sc->coop.p1x + sc->coop.p1y;
    if (p2_first) {
        if (gpu_draw_player(g, sc, resolver, cam, tw, th, sc->coop.p2x, sc->coop.p2y,
                            2u, ARC_SCENE_P2_MARKER_COLOR, ov, &light) != 0) { return -1; }
    }
    if (gpu_draw_player(g, sc, resolver, cam, tw, th, sc->coop.p1x, sc->coop.p1y,
                        1u, ARC_SCENE_P1_MARKER_COLOR, ov, &light) != 0) { return -1; }
    if (p2_active && !p2_first) {
        if (gpu_draw_player(g, sc, resolver, cam, tw, th, sc->coop.p2x, sc->coop.p2y,
                            2u, ARC_SCENE_P2_MARKER_COLOR, ov, &light) != 0) { return -1; }
    }
    return gpu_batch_flush(g);
}

static int gpu_draw_roofs(arc_gpu_ctx *g, arc_scene *sc, arc_scene_art_resolver resolver,
                           arc_coop_cam cam, int tw, int th, gpu_bounds view, uint64_t eff_gen)
{
    if (!sc->enable_roofs || !sc->prov.roof) { return gpu_batch_flush(g); }
    arc_scene_update_roof_mask(sc, view.x0, view.y0, view.x1, view.y1, eff_gen);
    int rx0 = view.x0 >= 4 ? (view.x0 - 4) & ~3 : 0;
    int ry0 = view.y0 >= 4 ? (view.y0 - 4) & ~3 : 0;
    int rx1 = view.x1 <= sc->prov.map_w - 4 ? view.x1 + 4 : sc->prov.map_w;
    int ry1 = view.y1 <= sc->prov.map_h - 4 ? view.y1 + 4 : sc->prov.map_h;
    int gw = sc->roof_cache_gw, gh = sc->roof_cache_gh;
    int enhanced = g->quality >= ARC_GPU_QUALITY_ENHANCED;
    for (int ry = ry0; ry < ry1; ry += 4) {
        for (int rx = rx0; rx < rx1; rx += 4) {
            int lx = (rx >> 2) - sc->roof_cache_gx0;
            int ly = (ry >> 2) - sc->roof_cache_gy0;
            int hidden = (lx >= 0 && lx < gw && ly >= 0 && ly < gh &&
                          sc->roof_hidden_cache[ly * gw + lx]);
            if (!enhanced && hidden) { continue; }
            uint32_t aid = sc->prov.roof(sc->prov.ctx, rx, ry);
            if (aid == 0u || aid == UINT32_MAX || !sc->artres) { continue; }
            float a = 1.0f;
            if (enhanced) {
                a = arc_gpu_fx_update_roof_alpha(g->fx, sc->prov.ctx, eff_gen, rx >> 2, ry >> 2, hidden);
                if (a <= 0.01f) { continue; }
            }
            char path[ARC_SCENE_PATH_MAX];
            uint32_t frame = 0, rot = 0;
            if (!arc_scene_resolve_object_cached(sc, resolver, eff_gen, aid,
                                                 path, &frame, &rot)) { continue; }
            const arc_artres_parsed *pa = arc_artres_touch_parsed(sc->artres, path);
            const arc_art *art = arc_artres_parsed_get_art(pa);
            uint32_t flat = frame;
            if (art && art->hdr.frame_count > 0u && art->hdr.rotations > 0u) {
                uint32_t dir = (art->hdr.flags & ARC_ART_FLAG_STATIC) ? 0u : rot % 8u;
                if (dir >= art->hdr.rotations) { dir = 0u; }
                uint32_t index = 0;
                if (arc_art_frame_index(art, dir, frame % art->hdr.frame_count, &index) == 0) {
                    flat = index;
                }
            }
            uint32_t w = 0, h = 0;
            int32_t cx = 0, cy = 0;
            if (arc_artres_parsed_frame_metrics(pa, flat, &w, &h, &cx, &cy) != 0 ||
                w == 0u || h == 0u) { continue; }
            int sx, sy;
            arc_scene_tile_to_screen(&sc->proj, cam, rx, ry, 0, 0, &sx, &sy);
            int64_t dx = sc->proj.iso_mode ? (int64_t)sx - cx : (int64_t)sx + (tw - (int64_t)w) / 2;
            int64_t dy = sc->proj.iso_mode ? (int64_t)sy + 20 - cy : (int64_t)sy + (th - (int64_t)h) / 2;
            float fx = (float)dx + g->draw->cam_sub_x, fy = (float)dy + g->draw->cam_sub_y;
            if (!gpu_visible_scene(g, fx, fy, w, h)) { continue; }
            int gpu_err = 0;
            const arc_gpu_tex_entry *e = gpu_art_tex(g, sc, pa, flat, UINT8_MAX, &w, &h, 0, &gpu_err);
            if (gpu_err != 0) {
                gpu_batch_discard(g);
                return -1;
            }
            SDL_RendererFlip flip = sc->proj.iso_mode && (aid & 1u) ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE;
            if (!e) { continue; }
            if (enhanced) {
                if (gpu_batch_push_rgba_f(g, e, fx, fy, w, h, flip, SDL_BLENDMODE_BLEND,
                                          (SDL_Color){ 255, 255, 255, (Uint8)(a * 255.0f) }) != 0) {
                    return -1;
                }
            } else if (gpu_batch_push_f(g, e, fx, fy, w, h, flip, SDL_BLENDMODE_BLEND) != 0) {
                return -1;
            }
        }
    }
    return gpu_batch_flush(g);
}

static uint64_t gpu_light_hash(uint64_t sig, const uint64_t *values, size_t count)
{
    const uint64_t prime = UINT64_C(1099511628211);
    for (size_t i = 0; i < count; ++i) {
        uint64_t value = values[i];
        for (unsigned byte = 0; byte < 8u; ++byte) {
            sig = (sig ^ (value & UINT64_C(255))) * prime;
            value >>= 8;
        }
    }
    return sig;
}

static int gpu_copy_light_scaled(arc_gpu_ctx *g, const SDL_Rect *dst)
{
    if (g->draw->cam_sub_x == 0.0f && g->draw->cam_sub_y == 0.0f) {
        return gpu_copy_scaled(g, g->light_tex, dst);
    }
    float sx = g->draw->scale_x, sy = g->draw->scale_y;
    float sw = (float)g->scene_w, sh = (float)g->scene_h;
    float ox = g->draw->cam_sub_x * sx, oy = g->draw->cam_sub_y * sy;
    float fw = (float)dst->w * sx, fh = (float)dst->h * sy;
    SDL_FRect fdst = { ox, oy, fw, fh };
    if (SDL_RenderCopyF(g->ren, g->light_tex, NULL, &fdst) < 0) { return -1; }

    float lx0 = ox > 0.0f ? ox : 0.0f, ly0 = oy > 0.0f ? oy : 0.0f;
    float lx1 = ox + fw < sw ? ox + fw : sw, ly1 = oy + fh < sh ? oy + fh : sh;
    if (lx1 <= lx0 || ly1 <= ly0) { return 0; }

    int lw = g->light_w, lh = g->light_h;
    SDL_Rect src;
    /* MOD blending must never draw two strips over the same interior pixel. */
    if (lx0 > 0.0f) {
        src = (SDL_Rect){ 0, 0, 1, lh };
        fdst = (SDL_FRect){ 0.0f, ly0, lx0, ly1 - ly0 };
        if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
    }
    if (lx1 < sw) {
        src = (SDL_Rect){ lw - 1, 0, 1, lh };
        fdst = (SDL_FRect){ lx1, ly0, sw - lx1, ly1 - ly0 };
        if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
    }
    if (ly0 > 0.0f) {
        if (lx0 > 0.0f) {
            src = (SDL_Rect){ 0, 0, 1, 1 };
            fdst = (SDL_FRect){ 0.0f, 0.0f, lx0, ly0 };
            if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
        }
        src = (SDL_Rect){ 0, 0, lw, 1 };
        fdst = (SDL_FRect){ lx0, 0.0f, lx1 - lx0, ly0 };
        if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
        if (lx1 < sw) {
            src = (SDL_Rect){ lw - 1, 0, 1, 1 };
            fdst = (SDL_FRect){ lx1, 0.0f, sw - lx1, ly0 };
            if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
        }
    }
    if (ly1 < sh) {
        if (lx0 > 0.0f) {
            src = (SDL_Rect){ 0, lh - 1, 1, 1 };
            fdst = (SDL_FRect){ 0.0f, ly1, lx0, sh - ly1 };
            if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
        }
        src = (SDL_Rect){ 0, lh - 1, lw, 1 };
        fdst = (SDL_FRect){ lx0, ly1, lx1 - lx0, sh - ly1 };
        if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
        if (lx1 < sw) {
            src = (SDL_Rect){ lw - 1, lh - 1, 1, 1 };
            fdst = (SDL_FRect){ lx1, ly1, sw - lx1, sh - ly1 };
            if (SDL_RenderCopyF(g->ren, g->light_tex, &src, &fdst) < 0) { return -1; }
        }
    }
    return 0;
}

static int gpu_draw_lighting(arc_gpu_ctx *g, arc_scene *sc, arc_coop_cam cam,
                             uint64_t eff_gen, const arc_gpu_frame_overlays *ov)
{
    /* MOD cannot brighten past white; gpu_draw_glows() draws additive light halos. */
    if (!((sc->enable_lighting &&
           (sc->ambient_r != 255u || sc->ambient_g != 255u || sc->ambient_b != 255u)) ||
          (sc->enable_fow && sc->fow != NULL))) {
        g->light_valid = 0;
        return 0;
    }

    size_t total_lights = sc->enable_lighting && sc->prov.light_count && sc->prov.light_at
        ? sc->prov.light_count(sc->prov.ctx) : 0u;
    int blend_light = g->quality >= ARC_GPU_QUALITY_ENHANCED && g->fx;
    const uint64_t inputs[] = {
        (uint64_t)g->render_w, (uint64_t)g->render_h, (uint64_t)sc->proj.iso_mode,
        (uint64_t)cam.x, (uint64_t)cam.y,
        (uint64_t)sc->proj.origin_x_px, (uint64_t)sc->proj.origin_y_px,
        (uint64_t)sc->proj.tile_w_px, (uint64_t)sc->proj.tile_h_px,
        (uint64_t)sc->enable_lighting, sc->ambient_r, sc->ambient_g, sc->ambient_b,
        (uint64_t)total_lights, (uint64_t)g->quality, (uint64_t)(ov ? ov->dyn_light_count : 0u),
        (uint64_t)(sc->enable_fow && sc->fow != NULL),
        (uint64_t)(sc->enable_fow && sc->fow ? sc->fow->generation : 0u),
        (uint64_t)(sc->enable_fow ? (uintptr_t)sc->fow : 0u),
        (uint64_t)sc->prov.map_w, (uint64_t)sc->prov.map_h,
        (uint64_t)sc->proj.map_w, (uint64_t)sc->proj.map_h,
        (uint64_t)cam.w, (uint64_t)cam.h
    };
    uint64_t sig = gpu_light_hash(UINT64_C(14695981039346656037), inputs,
                                  sizeof inputs / sizeof *inputs);
    for (size_t i = 0; i < total_lights; ++i) {
        arc_scene_light light;
        if (sc->prov.light_at(sc->prov.ctx, i, &light) != 0) { continue; }
        const uint64_t values[] = {
            (uint64_t)light.tx, (uint64_t)light.ty,
            (uint64_t)light.offset_x, (uint64_t)light.offset_y,
            light.r, light.g, light.b
        };
        sig = gpu_light_hash(sig, values, sizeof values / sizeof *values);
    }
    for (size_t i = 0; ov && ov->dyn_lights && i < ov->dyn_light_count; ++i) {
        const arc_scene_light *light = &ov->dyn_lights[i];
        const uint64_t values[] = {
            (uint64_t)light->tx, (uint64_t)light->ty,
            (uint64_t)light->offset_x, (uint64_t)light->offset_y,
            light->r, light->g, light->b
        };
        sig = gpu_light_hash(sig, values, sizeof values / sizeof *values);
    }
    if (g->light_tex && g->light_valid && g->light_sig == sig &&
        !(blend_light && g->fx->any_light_fading)) {
        if (gpu_copy_light_scaled(g, &g->light_dst) < 0) {
            g->light_valid = 0;
            return -1;
        }
        g->stats.light_cache_hits++;
        g->stats.light_passes++;
        g->stats.draws++;
        return 0;
    }

    g->light_valid = 0;
    arc_scene_light_opts lopts = {
        .min_bshift = g->quality == ARC_GPU_QUALITY_ULTRA ? 3 : 4,
        .smooth_fow = g->quality >= ARC_GPU_QUALITY_ENHANCED,
        .raycast_shadows = g->quality >= ARC_GPU_QUALITY_ENHANCED,
        .extra_lights = ov ? ov->dyn_lights : NULL,
        .extra_light_count = ov ? ov->dyn_light_count : 0u
    };
    arc_scene_light_grid grid;
    if (arc_scene_compute_light_grid_ex(sc, g->render_w, g->render_h, cam, &lopts, &grid) != 1) {
        return 0;
    }
    if (!g->light_tex || g->light_w != grid.vw || g->light_h != grid.vh) {
        if (g->light_tex) { SDL_DestroyTexture(g->light_tex); }
        g->light_tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STREAMING, grid.vw, grid.vh);
        g->light_w = grid.vw; g->light_h = grid.vh;
        if (!g->light_tex || SDL_SetTextureScaleMode(g->light_tex, SDL_ScaleModeLinear) < 0 ||
            SDL_SetTextureBlendMode(g->light_tex, SDL_BLENDMODE_MOD) < 0) {
            if (g->light_tex) { SDL_DestroyTexture(g->light_tex); g->light_tex = NULL; }
            return -1;
        }
    }
    if (blend_light) {
        arc_gpu_fx_blend_light_grid(g->fx, sc->prov.ctx, eff_gen, cam.x, cam.y, &grid, g->light_px);
    } else {
        for (int i = 0; i < grid.vw * grid.vh; ++i) {
            g->light_px[i] = 0xFF000000u | ((uint32_t)grid.vr[i] << 16) |
                             ((uint32_t)grid.vg[i] << 8) | (uint32_t)grid.vb[i];
        }
    }
    SDL_Rect dst = { 0, 0, grid.gw * grid.bsize, grid.gh * grid.bsize };
    if (SDL_UpdateTexture(g->light_tex, NULL, g->light_px, grid.vw * 4) < 0 ||
        gpu_copy_light_scaled(g, &dst) < 0) { return -1; }
    /* Frame setup clears the fade flag before the next cache lookup. */
    g->light_valid = !(blend_light && g->fx->any_light_fading);
    g->light_sig = sig;
    g->light_dst = dst;
    g->stats.light_passes++;
    g->stats.draws++;
    return 0;
}

static int gpu_draw_glows(arc_gpu_ctx *g, const arc_scene *sc, arc_coop_cam cam,
                          const arc_gpu_frame_overlays *ov)
{
    if (!g->fx || !g->fx->glow_tex) { return 0; }
    arc_gpu_emissive_item items[64];
    size_t n = 0;
    size_t static_count = sc->enable_lighting && sc->prov.light_count && sc->prov.light_at
        ? sc->prov.light_count(sc->prov.ctx) : 0u;
    size_t dynamic_count = sc->enable_lighting && ov && ov->dyn_lights ? ov->dyn_light_count : 0u;
    const size_t counts[] = { static_count, dynamic_count };
    for (size_t source = 0; source < sizeof counts / sizeof *counts; ++source) {
        for (size_t i = 0; i < counts[source] && n < sizeof items / sizeof *items; ++i) {
            arc_scene_light l;
            if (source == 0u) {
                if (sc->prov.light_at(sc->prov.ctx, i, &l) != 0) { continue; }
                if (sc->enable_fow && sc->fow &&
                    arc_fow_tile_state(sc->fow, l.tx, l.ty) == ARC_FOW_UNSEEN) { continue; }
            } else {
                l = ov->dyn_lights[i];
                if (sc->enable_fow && sc->fow &&
                    arc_fow_tile_state(sc->fow, l.tx, l.ty) != ARC_FOW_VISIBLE) { continue; }
            }
            if ((l.flags & ARC_SCENE_LIGHT_FLAG_NO_HALO) != 0u) { continue; }
            if ((l.r | l.g | l.b) == 0) { continue; }

            int sx, sy;
            arc_scene_tile_to_screen(&sc->proj, cam, l.tx, l.ty, l.offset_x, l.offset_y, &sx, &sy);
            float x = (float)sx + g->draw->cam_sub_x;
            float y = (float)sy + (sc->proj.iso_mode ? 20.0f : 0.0f) + g->draw->cam_sub_y;
            float imul, rmul;
            arc_gpu_fx_light_flicker(sc->anim_time_ms, l.tx, l.ty, &imul, &rmul);
            float r = (sc->proj.iso_mode ? 96.0f : 60.0f) * rmul;
            if (x < -r || x > (float)g->render_w + r ||
                y < -r || y > (float)g->render_h + r) { continue; }
            int alpha = (int)(44.0f * imul);
            if (alpha < 0) { alpha = 0; }
            if (alpha > 255) { alpha = 255; }
            items[n++] = (arc_gpu_emissive_item){ x, y, r, l.r, l.g, l.b, (uint8_t)alpha };
        }
    }
    if (n == 0u) { return 0; }
    g->fx->has_live_fx = 1;
    return arc_gpu_fx_draw_glows(g->fx, g->ren, g->draw->scale_x, g->draw->scale_y, items, n);
}

static int gpu_draw_p2_target_overlay(arc_gpu_ctx *g, const arc_scene *sc,
                                       arc_coop_cam cam, int tw_px, int th_px)
{
    if (sc->p2_target_active) {
        int tx = sc->p2_target_tx, ty = sc->p2_target_ty;
        if (tx >= cam.x && tx < cam.x + cam.w &&
            ty >= cam.y && ty < cam.y + cam.h) {
            int sx = 0, sy = 0;
            arc_scene_tile_to_screen(&sc->proj, cam, tx, ty, 0, 0, &sx, &sy);
            int alx = tw_px / 4; if (alx < 4) alx = 4;
            int aly = th_px / 4; if (aly < 4) aly = 4;
            int tkx = tw_px / 8; if (tkx < 1) tkx = 1;
            int tky = th_px / 8; if (tky < 1) tky = 1;
            float x = (float)sx + g->draw->cam_sub_x, y = (float)sy + g->draw->cam_sub_y;
            float xr_h = x + (tw_px - alx), xr_v = x + (tw_px - tkx);
            float yb_h = y + (th_px - tky), yb_v = y + (th_px - aly);
            uint32_t color = ARC_SCENE_P2_TARGET_COLOR;
            if (gpu_fill_scene_f(g, x, y, alx, tky, color) != 0 ||
                gpu_fill_scene_f(g, x, y, tkx, aly, color) != 0 ||
                gpu_fill_scene_f(g, xr_h, y, alx, tky, color) != 0 ||
                gpu_fill_scene_f(g, xr_v, y, tkx, aly, color) != 0 ||
                gpu_fill_scene_f(g, x, yb_h, alx, tky, color) != 0 ||
                gpu_fill_scene_f(g, x, yb_v, tkx, aly, color) != 0 ||
                gpu_fill_scene_f(g, xr_h, yb_h, alx, tky, color) != 0 ||
                gpu_fill_scene_f(g, xr_v, yb_v, tkx, aly, color) != 0) { return -1; }
        }
    }
    if (sc->p2_aim_active) {
        float ax = (float)sc->p2_aim_x, ay = (float)sc->p2_aim_y;
        uint32_t color = ARC_SCENE_P2_CURSOR_COLOR;
        if (gpu_fill_scene_f(g, ax, ay, 1, 1, color) != 0 ||
            gpu_fill_scene_f(g, ax - 9.0f, ay, 5, 1, color) != 0 ||
            gpu_fill_scene_f(g, ax + 5.0f, ay, 5, 1, color) != 0 ||
            gpu_fill_scene_f(g, ax, ay - 9.0f, 1, 5, color) != 0 ||
            gpu_fill_scene_f(g, ax, ay + 5.0f, 1, 5, color) != 0) { return -1; }
    }
    return 0;
}

static int gpu_draw_world_rects(arc_gpu_ctx *g, const arc_gpu_frame_overlays *ov)
{
    if (!ov || !ov->world_rects || ov->world_rect_count == 0) { return 0; }
    if (gpu_batch_flush(g) != 0) { return -1; }
    SDL_Vertex verts[64 * 4];
    int indices[64 * 6];
    size_t n = 0u;
    SDL_BlendMode prev_bm = SDL_BLENDMODE_NONE;
    if (SDL_GetRenderDrawBlendMode(g->ren, &prev_bm) < 0) { return -1; }
    int rc = SDL_SetRenderDrawBlendMode(g->ren, SDL_BLENDMODE_BLEND);
    for (size_t i = 0; rc == 0 && i < ov->world_rect_count; ++i) {
        const arc_gpu_overlay_rect *r = &ov->world_rects[i];
        if (r->w <= 0 || r->h <= 0 || (r->argb >> 24) == 0u) { continue; }
        float x0 = ((float)r->x + g->draw->cam_sub_x) * g->draw->scale_x;
        float y0 = ((float)r->y + g->draw->cam_sub_y) * g->draw->scale_y;
        float x1 = x0 + (float)r->w * g->draw->scale_x;
        float y1 = y0 + (float)r->h * g->draw->scale_y;
        SDL_Color c = { (Uint8)((r->argb >> 16) & 255u),
                        (Uint8)((r->argb >> 8) & 255u),
                        (Uint8)(r->argb & 255u),
                        (Uint8)((r->argb >> 24) & 255u) };
        size_t v = n * 4u, k = n * 6u;
        verts[v] = (SDL_Vertex){ { x0, y0 }, c, { 0.0f, 0.0f } };
        verts[v + 1u] = (SDL_Vertex){ { x1, y0 }, c, { 0.0f, 0.0f } };
        verts[v + 2u] = (SDL_Vertex){ { x1, y1 }, c, { 0.0f, 0.0f } };
        verts[v + 3u] = (SDL_Vertex){ { x0, y1 }, c, { 0.0f, 0.0f } };
        indices[k] = (int)v;
        indices[k + 1u] = (int)v + 1;
        indices[k + 2u] = (int)v + 2;
        indices[k + 3u] = (int)v;
        indices[k + 4u] = (int)v + 2;
        indices[k + 5u] = (int)v + 3;
        ++n;
        if (n == 64u) {
            rc = SDL_RenderGeometry(g->ren, NULL, verts, (int)(n * 4u),
                                    indices, (int)(n * 6u));
            if (rc == 0) { g->stats.draws++; }
            n = 0u;
        }
    }
    if (rc == 0 && n > 0u) {
        rc = SDL_RenderGeometry(g->ren, NULL, verts, (int)(n * 4u),
                                indices, (int)(n * 6u));
        if (rc == 0) { g->stats.draws++; }
    }
    if (SDL_SetRenderDrawBlendMode(g->ren, prev_bm) < 0) { return -1; }
    return rc;
}

static int gpu_draw_float_labels(arc_gpu_ctx *g, const arc_gpu_frame_overlays *ov)
{
    if (!ov || !ov->float_labels || ov->float_label_count == 0 || !ov->raster_label) { return 0; }
    if (gpu_batch_flush(g) != 0) { return -1; }

    const size_t scratch_bytes = ARC_GPU_LABEL_MAX_W * ARC_GPU_LABEL_MAX_H * sizeof(uint32_t);
    if (!g->label_scratch) {
        g->label_scratch = malloc(scratch_bytes);
        if (!g->label_scratch) { return -1; }
    }

    const uint64_t frame = g->stats.frames + 1u;
    for (size_t i = 0; i < ov->float_label_count; ++i) {
        const arc_gpu_float_label *lbl = &ov->float_labels[i];
        if (!lbl->alpha || !lbl->text || !lbl->text[0]) { continue; }

        arc_gpu_label_entry *entry = NULL;
        for (size_t j = 0; j < ARC_GPU_LABEL_CACHE_CAP; ++j) {
            arc_gpu_label_entry *candidate = &g->labels[j];
            if (candidate->used && candidate->key_hash == lbl->key_hash &&
                candidate->argb == lbl->argb) {
                entry = candidate;
                break;
            }
        }
        if (entry) {
            g->stats.label_hits++;
        } else {
            int lw = 0, lh = 0;
            memset(g->label_scratch, 0, scratch_bytes);
            int rrc = ov->raster_label(ov->raster_label_ctx, lbl->text, lbl->argb, g->label_scratch,
                                       ARC_GPU_LABEL_MAX_W, ARC_GPU_LABEL_MAX_H, &lw, &lh);
            const uint32_t *src_px = g->label_scratch;
            int src_pitch = ARC_GPU_LABEL_MAX_W * (int)sizeof(uint32_t);
            if (rrc == 1) {
                if (lw <= 0 || lh <= 0 || lw > 2048 || lh > 512 ||
                    (size_t)lw > SIZE_MAX / (sizeof(uint32_t) * (size_t)lh)) { continue; }
                size_t count = (size_t)lw * (size_t)lh;
                if (!gpu_ensure_u32_buf(&g->label_dyn_scratch, &g->label_dyn_cap, count)) {
                    return -1;
                }
                memset(g->label_dyn_scratch, 0, count * sizeof(uint32_t));
                int lw2 = 0, lh2 = 0;
                rrc = ov->raster_label(ov->raster_label_ctx, lbl->text, lbl->argb,
                                       g->label_dyn_scratch, lw, lh, &lw2, &lh2);
                if (rrc != 0 || lw2 <= 0 || lh2 <= 0 || lw2 > lw || lh2 > lh) {
                    continue;
                }
                src_px = g->label_dyn_scratch;
                src_pitch = lw * (int)sizeof(uint32_t);
                lw = lw2;
                lh = lh2;
            } else if (rrc != 0 || lw <= 0 || lh <= 0 ||
                       lw > ARC_GPU_LABEL_MAX_W || lh > ARC_GPU_LABEL_MAX_H) {
                continue;
            }

            entry = &g->labels[0];
            for (size_t j = 0; j < ARC_GPU_LABEL_CACHE_CAP; ++j) {
                arc_gpu_label_entry *candidate = &g->labels[j];
                if (!candidate->used) {
                    entry = candidate;
                    break;
                }
                if (candidate->last_used_frame < entry->last_used_frame) { entry = candidate; }
            }
            SDL_Texture *tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                                 SDL_TEXTUREACCESS_STATIC, lw, lh);
            if (!tex) { return -1; }
            if (SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND) < 0 ||
                SDL_UpdateTexture(tex, NULL, src_px, src_pitch) < 0 ||
                (entry->used && entry->last_used_frame == frame && SDL_RenderFlush(g->ren) < 0)) {
                SDL_DestroyTexture(tex);
                return -1;
            }
            if (entry->tex) { SDL_DestroyTexture(entry->tex); }
            *entry = (arc_gpu_label_entry){
                .used = 1, .key_hash = lbl->key_hash, .argb = lbl->argb, .w = lw, .h = lh, .tex = tex
            };
            g->stats.label_misses++;
        }

        entry->last_used_frame = frame;
        float w = (float)entry->w, h = (float)entry->h;
        SDL_FRect dst = {
            ((float)lbl->x_fp / 65536.0f + g->draw->cam_sub_x - w * 0.5f) * g->draw->scale_x,
            ((float)lbl->y_fp / 65536.0f + g->draw->cam_sub_y - h * 0.5f) * g->draw->scale_y,
            w * g->draw->scale_x, h * g->draw->scale_y
        };
        if (SDL_SetTextureAlphaMod(entry->tex, lbl->alpha) < 0 ||
            SDL_RenderCopyF(g->ren, entry->tex, NULL, &dst) < 0) { return -1; }
        g->stats.draws++;
    }
    return 0;
}

static int gpu_upload_hud_rect_2x(arc_gpu_ctx *g, const arc_surface *hud_surf, SDL_Rect rect)
{
    int x1 = rect.x + rect.w, y1 = rect.y + rect.h;
    int ux0 = rect.x > 0 ? rect.x - 1 : 0;
    int uy0 = rect.y > 0 ? rect.y - 1 : 0;
    int ux1 = x1 < hud_surf->w ? x1 + 1 : hud_surf->w;
    int uy1 = y1 < hud_surf->h ? y1 + 1 : hud_surf->h;
    int cx0 = ux0 > 0 ? ux0 - 1 : 0;
    int cy0 = uy0 > 0 ? uy0 - 1 : 0;
    int cx1 = ux1 < hud_surf->w ? ux1 + 1 : hud_surf->w;
    int cy1 = uy1 < hud_surf->h ? uy1 + 1 : hud_surf->h;
    int ew = cx1 - cx0, eh = cy1 - cy0;
    if ((size_t)ew > SIZE_MAX / sizeof(uint32_t) / 5u / (size_t)eh) { return -1; }
    size_t crop_count = (size_t)ew * (size_t)eh;
    if (!gpu_ensure_u32_buf(&g->hud_crop_scratch, &g->hud_crop_cap, crop_count * 5u)) {
        return -1;
    }
    uint32_t *crop = g->hud_crop_scratch;
    uint32_t *up2x = crop + crop_count;
    for (int y = 0; y < eh; ++y) {
        const uint32_t *row = hud_surf->px + (size_t)(cy0 + y) * (size_t)hud_surf->w + (size_t)cx0;
        memcpy(crop + (size_t)y * (size_t)ew, row, (size_t)ew * sizeof *crop);
    }
    arc_gpu_upscale_scale2x(crop, (uint32_t)ew, (uint32_t)eh, up2x);

    SDL_Rect dst_rect = { ux0 * 2, uy0 * 2, (ux1 - ux0) * 2, (uy1 - uy0) * 2 };
    size_t stride = (size_t)ew * 2u;
    const uint32_t *src = up2x + (size_t)(uy0 - cy0) * 2u * stride + (size_t)(ux0 - cx0) * 2u;
    size_t row_bytes = (size_t)dst_rect.w * sizeof *src;
    void *pixels = NULL;
    int pitch = 0;
    int rc = 0;
    if (SDL_LockTexture(g->hud_tex, &dst_rect, &pixels, &pitch) < 0) {
        if (stride <= (size_t)INT_MAX / sizeof *src) {
            return SDL_UpdateTexture(g->hud_tex, &dst_rect, src, (int)(stride * sizeof *src));
        }
        SDL_Rect row = { dst_rect.x, dst_rect.y, dst_rect.w, 1 };
        for (int y = 0; y < dst_rect.h; ++y) {
            row.y = dst_rect.y + y;
            rc = SDL_UpdateTexture(g->hud_tex, &row, src + (size_t)y * stride, (int)row_bytes);
            if (rc < 0) { break; }
        }
    } else {
        for (int y = 0; y < dst_rect.h; ++y) {
            memcpy((unsigned char *)pixels + (size_t)y * (size_t)pitch,
                   src + (size_t)y * stride, row_bytes);
        }
        SDL_UnlockTexture(g->hud_tex);
    }
    return rc;
}

static int gpu_upload_hud_rect(arc_gpu_ctx *g, const arc_surface *hud_surf, arc_rect r)
{
    if (r.w <= 0 || r.h <= 0) { return 0; }
    int x0 = r.x < 0 ? 0 : r.x;
    int y0 = r.y < 0 ? 0 : r.y;
    int64_t x1 = (int64_t)r.x + r.w;
    int64_t y1 = (int64_t)r.y + r.h;
    if (x1 > hud_surf->w) { x1 = hud_surf->w; }
    if (y1 > hud_surf->h) { y1 = hud_surf->h; }
    if (x1 <= x0 || y1 <= y0) { return 0; }

    SDL_Rect rect = { x0, y0, (int)(x1 - x0), (int)(y1 - y0) };
    if (g->hud_tex_scale == 2) { return gpu_upload_hud_rect_2x(g, hud_surf, rect); }
    size_t stride = (size_t)hud_surf->w;
    const uint32_t *src = hud_surf->px + (size_t)y0 * stride + (size_t)x0;
    void *pixels = NULL;
    int pitch = 0;
    if (SDL_LockTexture(g->hud_tex, &rect, &pixels, &pitch) < 0) {
        return SDL_UpdateTexture(g->hud_tex, &rect, src, hud_surf->w * 4);
    }
    for (int y = 0; y < rect.h; ++y) {
        memcpy((unsigned char *)pixels + (size_t)y * (size_t)pitch,
               src + (size_t)y * stride, (size_t)rect.w * sizeof *src);
    }
    SDL_UnlockTexture(g->hud_tex);
    return 0;
}

static int gpu_draw_hud(arc_gpu_ctx *g, arc_surface *hud_surf, int hud_dirty,
                        const arc_gpu_frame_overlays *ov)
{
    if (!hud_surf || !hud_surf->px || hud_surf->w != g->render_w ||
        hud_surf->h != g->render_h) { return 0; }
    int want_scale = (!g->hud_scale_2x_failed && g->quality == ARC_GPU_QUALITY_ULTRA &&
                      (int64_t)g->scene_w >= (int64_t)g->render_w + g->render_w / 2 &&
                      hud_surf->w <= INT_MAX / 2 && hud_surf->h <= INT_MAX / 2) ? 2 : 1;
    int created = 0;
    if (!g->hud_tex || g->hud_w != hud_surf->w || g->hud_h != hud_surf->h ||
        g->hud_tex_scale != want_scale) {
        for (;;) {
            int w = hud_surf->w * want_scale, h = hud_surf->h * want_scale;
            SDL_Texture *tex = NULL;
            if (w <= INT_MAX / (int)sizeof(uint32_t)) {
                tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                        SDL_TEXTUREACCESS_STREAMING, w, h);
            }
            if (tex && SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear) == 0 &&
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND) == 0) {
                if (g->hud_tex) { SDL_DestroyTexture(g->hud_tex); }
                g->hud_tex = tex;
                g->hud_w = hud_surf->w; g->hud_h = hud_surf->h;
                g->hud_tex_scale = want_scale;
                created = 1;
                break;
            }
            if (tex) { SDL_DestroyTexture(tex); }
            if (want_scale == 1) { return -1; }
            g->hud_scale_2x_failed = 1;
            want_scale = 1;
            if (g->hud_tex && g->hud_w == hud_surf->w && g->hud_h == hud_surf->h &&
                g->hud_tex_scale == 1) { break; }
        }
    }
    if (hud_dirty || created) {
        int bar_only = ov && ov->hud_upload_rects && ov->hud_upload_rect_count > 0;
        if (!created && !g->hud_was_full && bar_only) {
            for (size_t i = 0; i < ov->hud_upload_rect_count; ++i) {
                if (gpu_upload_hud_rect(g, hud_surf, ov->hud_upload_rects[i]) < 0) {
                    return -1;
                }
            }
            arc_surface_mark_clean(hud_surf);
            g->stats.hud_subrect_uploads++;
        } else {
            /* Closing a modal can clear pixels outside the dirty bars. */
            arc_rect d = { 0, 0, hud_surf->w, hud_surf->h };
            if (created || (g->hud_was_full && bar_only) || arc_surface_dirty_rect(hud_surf, &d)) {
                if (gpu_upload_hud_rect(g, hud_surf, d) < 0) {
                    if (created) {
                        SDL_DestroyTexture(g->hud_tex);
                        g->hud_tex = NULL;
                        g->hud_tex_scale = 0;
                    }
                    return -1;
                }
                arc_surface_mark_clean(hud_surf);
                g->stats.hud_uploads++;
            }
        }
        g->hud_was_full = !bar_only;
    }
    SDL_Rect hud_dst = { 0, 0, g->scene_w, g->scene_h };
    if (SDL_RenderCopy(g->ren, g->hud_tex, NULL, &hud_dst) < 0) { return -1; }
    g->stats.draws++;
    return 0;
}

static int gpu_draw_cursor(arc_gpu_ctx *g, const arc_gpu_frame_overlays *ov)
{
    if (!ov || !ov->cursor_active) { return 0; }
    if (ov->cursor_px && ov->cursor_w > 0 && ov->cursor_h > 0 &&
        (size_t)ov->cursor_w <= (size_t)INT_MAX / 4u &&
        (size_t)ov->cursor_h <= SIZE_MAX / ((size_t)ov->cursor_w * 4u)) {
        size_t bytes = (size_t)ov->cursor_w * (size_t)ov->cursor_h * 4u;
        const unsigned char *pixels = (const unsigned char *)ov->cursor_px;
        uint64_t hash = UINT64_C(14695981039346656037);
        for (size_t i = 0; i < bytes; ++i) {
            hash = (hash ^ pixels[i]) * UINT64_C(1099511628211);
        }
        if (!g->cursor_tex || g->cursor_w != ov->cursor_w || g->cursor_h != ov->cursor_h) {
            if (g->cursor_tex) { SDL_DestroyTexture(g->cursor_tex); }
            g->cursor_hash_valid = 0;
            g->cursor_tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                              SDL_TEXTUREACCESS_STREAMING, ov->cursor_w, ov->cursor_h);
            if (!g->cursor_tex || SDL_SetTextureBlendMode(g->cursor_tex, SDL_BLENDMODE_BLEND) < 0) {
                if (g->cursor_tex) { SDL_DestroyTexture(g->cursor_tex); g->cursor_tex = NULL; }
                return -1;
            }
            g->cursor_w = ov->cursor_w;
            g->cursor_h = ov->cursor_h;
        }
        if (!g->cursor_hash_valid || hash != g->cursor_hash) {
            g->cursor_hash_valid = 0;
            if (SDL_UpdateTexture(g->cursor_tex, NULL, ov->cursor_px, ov->cursor_w * 4) < 0) {
                return -1;
            }
            g->cursor_hash = hash;
            g->cursor_hash_valid = 1;
        }
        SDL_Rect dst = { ov->cursor_x, ov->cursor_y, ov->cursor_w, ov->cursor_h };
        if (gpu_copy_scaled(g, g->cursor_tex, &dst) < 0) { return -1; }
        g->stats.draws++;
        return 0;
    }

    const arc_rect crosshair[] = {
        { 0, 0, 1, 1 }, { -8, 0, 5, 1 }, { 4, 0, 5, 1 },
        { 0, -8, 1, 5 }, { 0, 4, 1, 5 }
    };
    for (size_t i = 0; i < sizeof crosshair / sizeof crosshair[0]; ++i) {
        const arc_rect *r = &crosshair[i];
        int64_t x = (int64_t)ov->cursor_x + r->x;
        int64_t y = (int64_t)ov->cursor_y + r->y;
        if (gpu_visible(x, y, (uint32_t)r->w, (uint32_t)r->h, g->render_w, g->render_h) &&
            gpu_fill_scene_f(g, (float)x, (float)y, r->w, r->h, 0xFFFFD866u) < 0) { return -1; }
    }
    return 0;
}

static int gpu_copy_scene(arc_gpu_ctx *g, const arc_rect *dst_rect)
{
    SDL_Rect dst;
    if (dst_rect) { dst = (SDL_Rect){ dst_rect->x, dst_rect->y, dst_rect->w, dst_rect->h }; }
    return SDL_RenderCopy(g->ren, g->scene_tex, NULL, dst_rect ? &dst : NULL);
}

static void gpu_build_shader_params(const arc_gpu_ctx *g, const arc_scene *sc, arc_coop_cam cam,
                                    const arc_gpu_frame_overlays *ov, arc_gpu_shader_params *out)
{
    memset(out, 0, sizeof *out);
    out->time_s = (float)(sc->anim_time_ms % 600000u) * 0.001f;
    out->ultra = (g->quality == ARC_GPU_QUALITY_ULTRA);

    uint16_t tod = ov ? ov->time_of_day_min : UINT16_MAX;
    int indoor = ov ? ov->indoor : 0;
    uint8_t weather = ov ? ov->weather_kind : 0u;
    if (!indoor) {
        out->wetness = weather >= 2u ? 0.90f : (weather == 1u ? 0.55f : 0.0f);
    }
    if (!indoor && (tod == UINT16_MAX || (tod >= 360u && tod <= 1140u))) {
        float p = tod == UINT16_MAX ? 0.5f : (float)(tod - 360u) / 780.0f;
        float angle = 3.14159265f * p;
        float elev = sinf(angle);
        float sun_scale = weather > 0u ? 0.85f : 1.0f;
        out->sun_x = cosf(angle);
        out->sun_y = -0.35f;
        out->sun_z = 0.25f + 0.70f * elev;
        out->sun_r = (0.42f + 0.14f * (1.0f - elev)) * sun_scale;
        out->sun_g = (0.34f + 0.08f * elev) * sun_scale;
        out->sun_b = (0.20f + 0.18f * elev) * sun_scale;
        out->grade_warm = (1.0f - elev) * 0.45f * (weather == 0u ? 1.0f : 0.2f);
        out->grade_cool = weather > 0u ? 0.35f : 0.0f;
    } else if (!indoor) {
        out->sun_x = -0.3f;
        out->sun_y = -0.4f;
        out->sun_z = 0.75f;
        out->sun_r = 0.14f;
        out->sun_g = 0.18f;
        out->sun_b = 0.28f;
        out->grade_cool = 0.38f;
    } else {
        out->sun_x = 0.15f;
        out->sun_y = -0.30f;
        out->sun_z = 0.90f;
        out->sun_r = 0.14f;
        out->sun_g = 0.12f;
        out->sun_b = 0.10f;
        out->grade_warm = 0.22f;
    }
    out->vignette = out->ultra ? 0.28f : 0.20f;

    if (!sc->enable_lighting) {
        out->sun_r = out->sun_g = out->sun_b = 0.0f;
        return;
    }
    size_t static_count = sc->prov.light_count && sc->prov.light_at
        ? sc->prov.light_count(sc->prov.ctx) : 0u;
    size_t dynamic_count = ov && ov->dyn_lights ? ov->dyn_light_count : 0u;
    const size_t counts[] = { static_count, dynamic_count };
    float scores[sizeof out->lights / sizeof out->lights[0]] = {0};
    float w = (float)g->render_w, h = (float)g->render_h;
    float max_dim = fmaxf(w, h);
    float base_radius = sc->proj.iso_mode ? 150.0f : 90.0f;
    for (size_t source = 0; source < sizeof counts / sizeof counts[0]; ++source) {
        for (size_t i = 0; i < counts[source]; ++i) {
            arc_scene_light l;
            if (source == 0u) {
                if (sc->prov.light_at(sc->prov.ctx, i, &l) != 0) { continue; }
            } else {
                l = ov->dyn_lights[i];
            }
            if ((l.flags & ARC_SCENE_LIGHT_FLAG_NO_HALO) != 0u) { continue; }
            if (sc->enable_fow && sc->fow &&
                (source == 0u ? arc_fow_tile_state(sc->fow, l.tx, l.ty) == ARC_FOW_UNSEEN :
                                arc_fow_tile_state(sc->fow, l.tx, l.ty) != ARC_FOW_VISIBLE)) { continue; }
            if ((l.r | l.g | l.b) == 0) { continue; }

            int sx, sy;
            arc_scene_tile_to_screen(&sc->proj, cam, l.tx, l.ty, l.offset_x, l.offset_y, &sx, &sy);
            float x = (float)sx + g->draw->cam_sub_x;
            float y = (float)sy + (sc->proj.iso_mode ? 20.0f : 0.0f) + g->draw->cam_sub_y;
            if (x < -140.0f || x > w + 140.0f || y < -140.0f || y > h + 140.0f) { continue; }

            float score = (float)(l.r + l.g + l.b);
            int slot = out->light_count;
            if (slot < (int)(sizeof scores / sizeof scores[0])) {
                ++out->light_count;
            } else {
                slot = 0;
                for (int j = 1; j < out->light_count; ++j) {
                    if (scores[j] < scores[slot]) { slot = j; }
                }
                if (score <= scores[slot]) { continue; }
            }
            float imul, rmul;
            arc_gpu_fx_light_flicker(sc->anim_time_ms, l.tx, l.ty, &imul, &rmul);
            scores[slot] = score;
            out->lights[slot] = (arc_gpu_shader_light){
                .u = x / w,
                .v = y / h,
                .radius_uv = base_radius * rmul / max_dim,
                .intensity = 0.42f * imul * (score / 765.0f),
                .r = l.r / 255.0f,
                .g = l.g / 255.0f,
                .b = l.b / 255.0f,
                .is_fire = ((unsigned)l.r > l.b + 40u && l.r >= 160u) ? 1.0f : 0.0f
            };
        }
    }
}

int arc_gpu_render_scene_ex(arc_gpu_ctx *g, arc_scene *sc, const arc_rect *dst_rect,
                            arc_surface *hud_surf, int hud_dirty,
                            const arc_gpu_frame_overlays *ov)
{
    if (!g) { return -1; }
    gpu_batch_discard(g);
    g->scene_valid = 0;
    if (!g->ren || !g->scene_tex || g->render_w <= 0 || g->render_h <= 0 ||
        !sc || !sc->prov.tile) { return -1; }
    if (g->async_upscale && g->async && g->quality >= ARC_GPU_QUALITY_ENHANCED) {
        gpu_drain_async_upscales(g);
    }
    if (g->fx) { arc_gpu_fx_begin_frame(g->fx, sc->anim_time_ms); }
    int want_w = g->render_w, want_h = g->render_h;
    if (dst_rect && dst_rect->w > g->render_w && dst_rect->h > g->render_h &&
        g->render_w <= INT_MAX / 2 && g->render_h <= INT_MAX / 2) {
        want_w = dst_rect->w < g->render_w * 2 ? dst_rect->w : g->render_w * 2;
        want_h = dst_rect->h < g->render_h * 2 ? dst_rect->h : g->render_h * 2;
    }
    if (want_w != g->scene_w || want_h != g->scene_h) {
        SDL_Texture *nt = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                            SDL_TEXTUREACCESS_TARGET, want_w, want_h);
        if (nt && (SDL_SetTextureScaleMode(nt, SDL_ScaleModeLinear) < 0 ||
                   SDL_SetTextureBlendMode(nt, SDL_BLENDMODE_NONE) < 0)) {
            SDL_DestroyTexture(nt);
            nt = NULL;
        }
        if (nt) {
            SDL_DestroyTexture(g->scene_tex);
            if (g->world_tex) {
                SDL_DestroyTexture(g->world_tex);
                g->world_tex = NULL;
            }
            g->scene_tex = nt;
            g->scene_w = want_w;
            g->scene_h = want_h;
            g->scene_valid = 0;
        }
    }
    int use_shader = (g->quality >= ARC_GPU_QUALITY_ENHANCED && g->shader &&
                      arc_gpu_shader_ready(g->shader, g->ren) > 0);
    if (use_shader && !g->world_tex) {
        g->world_tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ABGR8888,
                                         SDL_TEXTUREACCESS_TARGET, g->scene_w, g->scene_h);
        if (!g->world_tex) {
            g->world_tex = SDL_CreateTexture(g->ren, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_TARGET, g->scene_w, g->scene_h);
        }
        if (!g->world_tex ||
            SDL_SetTextureScaleMode(g->world_tex, SDL_ScaleModeLinear) < 0 ||
            SDL_SetTextureBlendMode(g->world_tex, SDL_BLENDMODE_NONE) < 0) {
            if (g->world_tex) { SDL_DestroyTexture(g->world_tex); }
            g->world_tex = NULL;
            use_shader = 0;
        }
    }
    SDL_Texture *world_target = use_shader ? g->world_tex : g->scene_tex;
    g->draw->scale_x = (float)g->scene_w / (float)g->render_w;
    g->draw->scale_y = (float)g->scene_h / (float)g->render_h;
    g->draw->cam_sub_x = gpu_clamp_sub(ov ? ov->cam_sub_x_fp : 0);
    g->draw->cam_sub_y = gpu_clamp_sub(ov ? ov->cam_sub_y_fp : 0);
    g->draw->p1_sub_x = gpu_clamp_sub(ov ? ov->p1_sub_x_fp : 0);
    g->draw->p1_sub_y = gpu_clamp_sub(ov ? ov->p1_sub_y_fp : 0);
    g->draw->p2_sub_x = gpu_clamp_sub(ov ? ov->p2_sub_x_fp : 0);
    g->draw->p2_sub_y = gpu_clamp_sub(ov ? ov->p2_sub_y_fp : 0);
    if (g->quality >= ARC_GPU_QUALITY_ENHANCED) {
        if (ov) {
            g->draw->cam_sub_x += gpu_clamp_shake(ov->shake_x_fp);
            g->draw->cam_sub_y += gpu_clamp_shake(ov->shake_y_fp);
        }
    }
    if (g->quality >= ARC_GPU_QUALITY_ENHANCED || g->crt_enabled) {
        int had_shadow = g->fx && g->fx->shadow_tex;
        (void)arc_gpu_fx_ensure_textures(g->fx, g->ren);
        if (!had_shadow && g->fx && g->fx->shadow_tex) { g->ground_valid = 0; }
    }
    arc_coop_cam cam = arc_scene_camera(sc);
    int tw, th;
    arc_scene_proj_dims(&sc->proj, &tw, &th);
    arc_scene_art_resolver resolver = sc->prov.resolve_art ? sc->prov.resolve_art : arc_scene_default_resolve_art;
    gpu_bounds view;
    if (sc->proj.iso_mode) {
        gpu_compute_iso_bounds(sc, g->render_w, g->render_h, cam,
                               &view.x0, &view.y0, &view.x1, &view.y1);
    } else {
        view.x0 = gpu_clamp_tile(cam.x, sc->prov.map_w);
        view.y0 = gpu_clamp_tile(cam.y, sc->prov.map_h);
        view.x1 = gpu_clamp_tile((int64_t)cam.x + cam.w, sc->prov.map_w);
        view.y1 = gpu_clamp_tile((int64_t)cam.y + cam.h, sc->prov.map_h);
    }
    gpu_bounds ground = { gpu_clamp_tile((int64_t)view.x0 - 8, sc->prov.map_w),
                          gpu_clamp_tile((int64_t)view.y0 - 8, sc->prov.map_h),
                          gpu_clamp_tile((int64_t)view.x1 + 8, sc->prov.map_w),
                          gpu_clamp_tile((int64_t)view.y1 + 8, sc->prov.map_h) };
    if (sc->prov.view && ground.x1 > ground.x0 && ground.y1 > ground.y0) {
        int rc = sc->prov.view(sc->prov.ctx, ground.x0, ground.y0,
                               ground.x1 - ground.x0, ground.y1 - ground.y0);
        if (rc != 0) { return rc < 0 ? rc : -1; }
    }
    uint64_t eff_gen = sc->prov.view_gen ? sc->prov.view_gen(sc->prov.ctx) : sc->ground_cache_gen;
    if (sc->artres) { arc_artres_view_begin(sc->artres); }
    int rc = 0;
    if (sc->artres && !g->budget_override) {
        arc_cache_stats cs;
        arc_artres_cache_stats(sc->artres, &cs);
        if (cs.budget > 0u && cs.budget != g->byte_budget) {
            g->byte_budget = cs.budget;
            rc = gpu_apply_budget(g);
        }
    }
    if (rc == 0) {
        rc = gpu_draw_ground(g, sc, resolver, cam, tw, th, view, ground, eff_gen, world_target);
    }
    if (rc == 0 && gpu_set_target(g, world_target) < 0) { rc = -1; }
    if (rc == 0 && g->quality >= ARC_GPU_QUALITY_ENHANCED && g->fx) {
        gpu_collect_visible_water(g, sc, resolver, eff_gen, cam, view);
        rc = arc_gpu_fx_draw_ground_extras(g->fx, g->ren, g->render_w, g->render_h,
                                           g->draw->scale_x, g->draw->scale_y,
                                           g->draw->cam_sub_x, g->draw->cam_sub_y,
                                           sc, cam, sc->anim_time_ms, ov,
                                           g->quality == ARC_GPU_QUALITY_ULTRA &&
                                           !(use_shader && arc_gpu_shader_is_es(g->shader)));
    }
    int players_drawn = 0;
    if (rc == 0) { rc = gpu_draw_objects(g, sc, resolver, cam, tw, th, view, eff_gen, ov, &players_drawn); }
    if (rc == 0 && !players_drawn) { rc = gpu_draw_players(g, sc, resolver, cam, tw, th, ov); }
    if (rc == 0) { rc = gpu_draw_roofs(g, sc, resolver, cam, tw, th, view, eff_gen); }
    if (rc == 0) { rc = gpu_draw_lighting(g, sc, cam, eff_gen, ov); }
    if (rc == 0 && g->quality >= ARC_GPU_QUALITY_ENHANCED) {
        rc = gpu_draw_glows(g, sc, cam, ov);
        if (rc == 0 && g->fx) {
            rc = arc_gpu_fx_draw_atmosphere(g->fx, g->ren, g->render_w, g->render_h,
                                            g->draw->scale_x, g->draw->scale_y,
                                            g->draw->cam_sub_x, g->draw->cam_sub_y,
                                            sc, cam, sc->anim_time_ms, ov,
                                            g->quality == ARC_GPU_QUALITY_ULTRA);
            if (rc == 0) {
                rc = arc_gpu_fx_draw_clouds_and_beams(g->fx, g->ren, g->render_w, g->render_h,
                                                      g->draw->scale_x, g->draw->scale_y,
                                                      g->draw->cam_sub_x, g->draw->cam_sub_y,
                                                      sc, cam, sc->anim_time_ms, ov,
                                                      g->quality == ARC_GPU_QUALITY_ULTRA);
            }
        }
        if (rc == 0) { rc = gpu_batch_flush(g); }
        if (rc == 0 && !(use_shader && arc_gpu_shader_is_es(g->shader))) {
            (void)arc_gpu_post_render_bloom(g->post, g->fx, g->ren, world_target,
                                            g->render_w, g->render_h, g->scene_w, g->scene_h,
                                            g->draw->scale_x, g->draw->scale_y,
                                            g->draw->cam_sub_x, g->draw->cam_sub_y,
                                            sc, cam, sc->anim_time_ms, ov,
                                            g->quality == ARC_GPU_QUALITY_ULTRA);
            if (SDL_GetRenderTarget(g->ren) != world_target &&
                SDL_SetRenderTarget(g->ren, world_target) < 0) { rc = -1; }
            g->in_scene_target = (SDL_GetRenderTarget(g->ren) == world_target);
        }
        if (rc == 0 && use_shader) {
            if (gpu_set_target(g, g->scene_tex) < 0 ||
                SDL_SetRenderDrawColor(g->ren, 0, 0, 0, 255) < 0 ||
                SDL_RenderClear(g->ren) < 0 || SDL_RenderFlush(g->ren) < 0) {
                rc = -1;
            }
            if (rc == 0) {
                arc_gpu_shader_params sp;
                gpu_build_shader_params(g, sc, cam, ov, &sp);
                for (int i = 0; g->fx && i < sp.light_count; ++i) {
                    if (sp.lights[i].is_fire > 0.0f) {
                        g->fx->has_live_fx = 1;
                        break;
                    }
                }
                if (arc_gpu_shader_present_world(g->shader, g->ren, g->world_tex,
                                                 g->scene_w, g->scene_h, &sp) < 0 &&
                    (SDL_RenderCopy(g->ren, g->world_tex, NULL, NULL) < 0 ||
                     arc_gpu_post_grade_and_vignette(g->post, g->fx, g->ren, g->scene_w,
                                                     g->scene_h, ov,
                                                     g->quality == ARC_GPU_QUALITY_ULTRA) < 0)) {
                    rc = -1;
                }
            }
        } else if (rc == 0) {
            rc = arc_gpu_post_grade_and_vignette(g->post, g->fx, g->ren,
                                                  g->scene_w, g->scene_h, ov,
                                                  g->quality == ARC_GPU_QUALITY_ULTRA);
        }
    }
    if (rc == 0) { rc = gpu_draw_p2_target_overlay(g, sc, cam, tw, th); }
    if (rc == 0) { rc = gpu_draw_world_rects(g, ov); }
    if (rc == 0) { rc = gpu_draw_float_labels(g, ov); }
    if (rc == 0) { rc = gpu_draw_hud(g, hud_surf, hud_dirty, ov); }
    if (rc == 0 && g->crt_enabled) {
        rc = gpu_batch_flush(g);
        if (rc == 0) { rc = arc_gpu_post_crt(g->post, g->fx, g->ren, g->scene_w, g->scene_h); }
    }
    if (rc == 0) { rc = gpu_draw_cursor(g, ov); }
    if (sc->artres) { arc_artres_view_end(sc->artres); }
    if (rc != 0) { gpu_batch_discard(g); }
    if (gpu_set_target(g, NULL) < 0) { rc = -1; }
    if (rc == 0) {
        if (gpu_copy_scene(g, dst_rect) < 0) { return -1; }
        g->scene_valid = 1;
        g->stats.frames++;
    }
    return rc;
}

int arc_gpu_render_scene(arc_gpu_ctx *g, arc_scene *sc, const arc_rect *dst_rect,
                         arc_surface *hud_surf, int hud_dirty)
{
    return arc_gpu_render_scene_ex(g, sc, dst_rect, hud_surf, hud_dirty, NULL);
}

int arc_gpu_present_cached(arc_gpu_ctx *g, const arc_rect *dst_rect)
{
    if (!g || !g->ren || !g->scene_tex || !g->scene_valid) { return -1; }
    if (gpu_set_target(g, NULL) < 0 || gpu_copy_scene(g, dst_rect) < 0) {
        return -1;
    }
    g->stats.idle_skips++;
    g->stats.frames++;
    return 0;
}

void arc_gpu_ctx_get_stats(const arc_gpu_ctx *g, arc_gpu_stats *out)
{
    if (g && out) { *out = g->stats; }
}
