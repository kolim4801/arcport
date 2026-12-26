/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/gpu_upscale.h"

#include <stddef.h>
#include <stdlib.h>

static int channel(uint32_t px, unsigned shift)
{
    return (int)((px >> shift) & 255u);
}

static uint32_t clean_px(uint32_t px)
{
    return px >> 24 ? px : 0u;
}

static int px_eq(uint32_t p, uint32_t q)
{
    int a = channel(p, 24), b = channel(q, 24);
    if (a == 0 || b == 0) { return a == b; }
    if (abs(a - b) > 12) { return 0; }
    return 299 * abs(channel(p, 16) - channel(q, 16)) +
           587 * abs(channel(p, 8) - channel(q, 8)) +
           114 * abs(channel(p, 0) - channel(q, 0)) <= 6000;
}

static size_t output_stride(size_t w, size_t h)
{
    if (w == 0u || h == 0u || w > SIZE_MAX / 2u) { return 0u; }
    size_t stride = w * 2u;
    return h <= SIZE_MAX / sizeof(uint32_t) / stride / 2u ? stride : 0u;
}

static inline void write_uniform_2x(uint32_t *out, size_t stride, uint32_t px)
{
    uint32_t c = clean_px(px);
    out[0] = out[1] = out[stride] = out[stride + 1u] = c;
}

static inline void scale2x_pixel(uint32_t *out, size_t stride, uint32_t e,
                                  uint32_t b, uint32_t d, uint32_t f, uint32_t h_px)
{
    if (e == b && e == d && e == f && e == h_px) {
        write_uniform_2x(out, stride, e);
        return;
    }
    int bd = px_eq(b, d), bf = px_eq(b, f);
    int dh = px_eq(d, h_px), fh = px_eq(f, h_px);
    out[0]           = clean_px(bd && !bf && !dh ? d : e);
    out[1]           = clean_px(bf && !bd && !fh ? f : e);
    out[stride]      = clean_px(dh && !bd && !fh ? d : e);
    out[stride + 1u] = clean_px(fh && !dh && !bf ? f : e);
}

void arc_gpu_upscale_scale2x(const uint32_t *src, uint32_t w, uint32_t h, uint32_t *dst)
{
    size_t stride = output_stride(w, h);
    if (!src || !dst || stride == 0u) { return; }
    for (size_t y = 0; y < h; ++y) {
        const uint32_t *row = src + y * w;
        const uint32_t *above = y > 0u ? row - w : row;
        const uint32_t *below = y + 1u < h ? row + w : row;
        uint32_t *out = dst + y * 2u * stride;
        size_t x = 0;
        if (w >= 3u && y > 0u && y + 1u < h) {
            scale2x_pixel(out, stride, row[0], above[0], row[0], row[1], below[0]);
            for (x = 1u; x + 1u < w; ++x) {
                scale2x_pixel(out + 2u * x, stride, row[x], above[x], row[x - 1u],
                              row[x + 1u], below[x]);
            }
        }
        for (; x < w; ++x) {
            scale2x_pixel(out + 2u * x, stride, row[x], above[x],
                          row[x > 0u ? x - 1u : x], row[x + 1u < w ? x + 1u : x], below[x]);
        }
    }
}

static uint32_t col_dist(uint32_t p, uint32_t q)
{
    if (p == q) { return 0u; }
    int a = channel(p, 24), b = channel(q, 24);
    unsigned da = (unsigned)abs(a - b);
    if (a == 0 || b == 0) { return a == b ? 0u : 6000u + da * 32u; }
    int dr = channel(p, 16) - channel(q, 16);
    int dg = channel(p, 8) - channel(q, 8);
    int db = channel(p, 0) - channel(q, 0);
    return (uint32_t)(abs(dr * 299 + dg * 587 + db * 114) / 1000 * 48 +
                      abs(db * 500 - dr * 169 - dg * 331) / 1000 * 7 +
                      abs(dr * 500 - dg * 419 - db * 81) / 1000 * 6) + da * 24u;
}

typedef struct {
    unsigned weight, count;
    unsigned a, r, g, b;
} corner_blend;

/* Keep the strongest edge at a subpixel and average ties in premultiplied space. */
static void add_blend(corner_blend *blend, uint32_t px, unsigned weight)
{
    if (weight < blend->weight) { return; }
    if (weight > blend->weight) { *blend = (corner_blend){ .weight = weight }; }
    unsigned a = px >> 24;
    ++blend->count;
    blend->a += a;
    blend->r += a * (unsigned)channel(px, 16);
    blend->g += a * (unsigned)channel(px, 8);
    blend->b += a * (unsigned)channel(px, 0);
}

static uint32_t finish_blend(uint32_t center, const corner_blend *blend)
{
    if (blend->count == 0u) { return center; }
    /* Weights are in eighths. RGB is normalized by the unrounded alpha. */
    unsigned bg = (8u - blend->weight) * blend->count * (center >> 24);
    unsigned fg = blend->weight;
    unsigned alpha = bg + fg * blend->a;
    unsigned denom = 8u * blend->count;
    uint32_t a = (alpha + denom / 2u) / denom;
    if (a == 0u) { return 0u; }
    uint32_t r = (bg * (unsigned)channel(center, 16) + fg * blend->r + alpha / 2u) / alpha;
    uint32_t g = (bg * (unsigned)channel(center, 8) + fg * blend->g + alpha / 2u) / alpha;
    uint32_t b = (bg * (unsigned)channel(center, 0) + fg * blend->b + alpha / 2u) / alpha;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

/* Rotate the southeast stencil by passing the local right and down strides. */
static void blend_corner(const uint32_t *e_px, int right, int down, corner_blend out[4],
                         unsigned corner)
{
    uint32_t e = *e_px, f = e_px[right], h = e_px[down], i = e_px[right + down];
    if (e == f && e == h) { return; }
    uint32_t ei = col_dist(e, i);
    if (ei <= 6u * 48u && (px_eq(e, f) || px_eq(e, h))) { return; }

    uint32_t c = e_px[right - down], g = e_px[down - right];
    uint32_t w_eg = col_dist(e, c) + col_dist(e, g) +
                    col_dist(i, e_px[2 * down]) +
                    col_dist(i, e_px[2 * right]) + 4u * col_dist(h, f);
    uint32_t w_fi = col_dist(h, e_px[-right]) + col_dist(h, e_px[right + 2 * down]) +
                    col_dist(f, e_px[2 * right + down]) + col_dist(f, e_px[-down]) +
                    4u * ei;
    if (w_eg >= w_fi) { return; }

    uint32_t ef = col_dist(e, f), eh = col_dist(e, h);
    uint32_t fg = ef <= eh ? f : h;
    if (fg == e) { return; }
    uint32_t dist_fg = col_dist(f, g), dist_hc = col_dist(h, c);
    int shallow = 2u * dist_fg <= dist_hc;
    int steep = 2u * dist_hc <= dist_fg;
    unsigned weight = shallow || steep ? 7u : (w_fi >= 2u * w_eg ? 6u : 4u);
    add_blend(&out[corner], fg, weight);
    if (shallow) { add_blend(&out[(corner + 1u) % 4u], fg, 2u); }
    if (steep) { add_blend(&out[(corner + 3u) % 4u], fg, 2u); }
}

static inline int xbrz_uniform_3x3(const uint32_t *above, const uint32_t *row,
                                   const uint32_t *below, size_t x1, size_t x, size_t x3)
{
    uint32_t c = row[x];
    return above[x1] == c && above[x] == c && above[x3] == c &&
           row[x1] == c && row[x3] == c &&
           below[x1] == c && below[x] == c && below[x3] == c;
}

static void xbrz_blend_pixel(uint32_t *out, size_t stride, const uint32_t samples[25])
{
    corner_blend blend[4] = {0};
    const uint32_t *center = &samples[12];
    blend_corner(center, -1, -5, blend, 0u);
    blend_corner(center, -5, 1, blend, 1u);
    blend_corner(center, 1, 5, blend, 2u);
    blend_corner(center, 5, -1, blend, 3u);
    out[0]           = finish_blend(*center, &blend[0]);
    out[1]           = finish_blend(*center, &blend[1]);
    out[stride]      = finish_blend(*center, &blend[3]);
    out[stride + 1u] = finish_blend(*center, &blend[2]);
}

static void xbrz_border_pixel(uint32_t *out, size_t stride, const uint32_t *const rows[5],
                               size_t x, size_t w)
{
    size_t x1 = x > 0u ? x - 1u : x;
    size_t x3 = x + 1u < w ? x + 1u : x;
    if (xbrz_uniform_3x3(rows[1], rows[2], rows[3], x1, x, x3)) {
        write_uniform_2x(out, stride, rows[2][x]);
        return;
    }

    size_t cols[5] = {
        x1 > 0u ? x1 - 1u : x1, x1, x, x3, x3 + 1u < w ? x3 + 1u : x3
    };
    uint32_t samples[25];
    for (size_t row = 0; row < 5u; ++row) {
        for (size_t col = 0; col < 5u; ++col) {
            samples[row * 5u + col] = clean_px(rows[row][cols[col]]);
        }
    }
    xbrz_blend_pixel(out, stride, samples);
}

static inline void xbrz_load_row(uint32_t samples[5], const uint32_t *row)
{
    samples[0] = clean_px(row[0]);
    samples[1] = clean_px(row[1]);
    samples[2] = clean_px(row[2]);
    samples[3] = clean_px(row[3]);
    samples[4] = clean_px(row[4]);
}

void arc_gpu_upscale_xbrz2x(const uint32_t *src, uint32_t w, uint32_t h, uint32_t *dst)
{
    size_t stride = output_stride(w, h);
    if (!src || !dst || stride == 0u) { return; }
    for (size_t y = 0; y < h; ++y) {
        size_t y1 = y > 0u ? y - 1u : y;
        size_t y3 = y + 1u < h ? y + 1u : y;
        const uint32_t *r0 = src + (y1 > 0u ? y1 - 1u : y1) * w;
        const uint32_t *r1 = src + y1 * w;
        const uint32_t *r2 = src + y * w;
        const uint32_t *r3 = src + y3 * w;
        const uint32_t *r4 = src + (y3 + 1u < h ? y3 + 1u : y3) * w;
        const uint32_t *rows[5] = {r0, r1, r2, r3, r4};
        uint32_t *out = dst + y * 2u * stride;
        size_t x = 0;
        if (w >= 5u && y >= 2u && y + 2u < h) {
            for (; x < 2u; ++x) {
                xbrz_border_pixel(out + 2u * x, stride, rows, x, w);
            }
            for (; x + 2u < w; ++x) {
                uint32_t *pixel = out + 2u * x;
                if (xbrz_uniform_3x3(r1, r2, r3, x - 1u, x, x + 1u)) {
                    write_uniform_2x(pixel, stride, r2[x]);
                    continue;
                }
                uint32_t samples[25];
                xbrz_load_row(samples,      r0 + (x - 2u));
                xbrz_load_row(samples + 5,  r1 + (x - 2u));
                xbrz_load_row(samples + 10, r2 + (x - 2u));
                xbrz_load_row(samples + 15, r3 + (x - 2u));
                xbrz_load_row(samples + 20, r4 + (x - 2u));
                xbrz_blend_pixel(pixel, stride, samples);
            }
        }
        for (; x < w; ++x) {
            xbrz_border_pixel(out + 2u * x, stride, rows, x, w);
        }
    }
}
