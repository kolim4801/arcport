/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/compositor.h"
#include <stddef.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#endif

void arc_surface_init(arc_surface *s, uint32_t *px, int w, int h)
{
    s->px = px;
    s->w = w;
    s->h = h;
    arc_surface_mark_clean(s);
}

void arc_surface_mark_clean(arc_surface *s)
{
    /* Empty half-open box (x0 >= x1) => clean. */
    s->dx0 = s->dy0 = 0;
    s->dx1 = s->dy1 = 0;
}

void arc_surface_dirty_all(arc_surface *s)
{
    s->dx0 = 0;
    s->dy0 = 0;
    s->dx1 = s->w;
    s->dy1 = s->h;
}

int arc_surface_dirty_rect(const arc_surface *s, arc_rect *out)
{
    if (s->dx0 >= s->dx1 || s->dy0 >= s->dy1) return 0;
    out->x = s->dx0;
    out->y = s->dy0;
    out->w = s->dx1 - s->dx0;
    out->h = s->dy1 - s->dy0;
    return 1;
}

/* Merge an already surface-clipped half-open box into the dirty bounds. */
static void mark_dirty(arc_surface *s, int x0, int y0, int x1, int y1)
{
    if (x0 >= x1 || y0 >= y1) return; /* nothing drawn */
    if (s->dx0 >= s->dx1 || s->dy0 >= s->dy1) {
        s->dx0 = x0; s->dy0 = y0; s->dx1 = x1; s->dy1 = y1; /* was clean */
        return;
    }
    if (x0 < s->dx0) s->dx0 = x0;
    if (y0 < s->dy0) s->dy0 = y0;
    if (x1 > s->dx1) s->dx1 = x1;
    if (y1 > s->dy1) s->dy1 = y1;
}

/* Clip a rect to the surface, returning the half-open box in *x0..*y1.
 * Returns 0 when the result is empty. Integer-only; no overflow for sane sizes
 * (int coordinates, surface dims fit in int). */
static int clip_rect(const arc_surface *s, arc_rect r,
                     int *x0, int *y0, int *x1, int *y1)
{
    if (r.w <= 0 || r.h <= 0) return 0;
    long lx0 = r.x, ly0 = r.y;
    long lx1 = (long)r.x + r.w, ly1 = (long)r.y + r.h;
    if (lx0 < 0) lx0 = 0;
    if (ly0 < 0) ly0 = 0;
    if (lx1 > s->w) lx1 = s->w;
    if (ly1 > s->h) ly1 = s->h;
    if (lx0 >= lx1 || ly0 >= ly1) return 0;
    *x0 = (int)lx0; *y0 = (int)ly0; *x1 = (int)lx1; *y1 = (int)ly1;
    return 1;
}

void arc_surface_fill(arc_surface *s, uint32_t argb)
{
    arc_rect r = { 0, 0, s->w, s->h };
    arc_surface_fill_rect(s, r, argb);
}

void arc_surface_fill_rect(arc_surface *s, arc_rect r, uint32_t argb)
{
    int x0, y0, x1, y1;
    if (!clip_rect(s, r, &x0, &y0, &x1, &y1)) return;
#if defined(__SSE2__)
    __m128i v = _mm_set1_epi32((int)argb);
#elif defined(__ARM_NEON) || defined(__aarch64__)
    uint32x4_t v = vdupq_n_u32(argb);
#endif
    for (int y = y0; y < y1; y++) {
        uint32_t *row = s->px + (size_t)y * s->w;
        int x = x0;
#if defined(__SSE2__)
        for (; x <= x1 - 4; x += 4) {
            _mm_storeu_si128((__m128i_u *)(row + x), v);
        }
#elif defined(__ARM_NEON) || defined(__aarch64__)
        for (; x <= x1 - 4; x += 4) {
            vst1q_u32(row + x, v);
        }
#endif
        for (; x < x1; x++) row[x] = argb;
    }
    mark_dirty(s, x0, y0, x1, y1);
}

void arc_surface_blit_indexed(arc_surface *s, const arc_indexed *src, int dx, int dy)
{
    if (!src || !src->idx || !src->pal || src->w <= 0 || src->h <= 0) return;

    /* Clip the destination against the surface in 64-bit math, then narrow —
     * so extreme dx/dy (e.g. INT_MIN/INT_MAX) can't overflow a signed int
     * before off-screen rejection. Track the matching source offset so
     * partially-off-screen blits copy the visible sub-bitmap. Mirrors
     * clip_rect's widen-before-narrow approach. */
    int64_t lsx0 = 0, lsy0 = 0; /* first visible source column/row */
    int64_t ldx0 = dx, ldy0 = dy;          /* destination of first visible px */
    if (ldx0 < 0) { lsx0 = -ldx0; ldx0 = 0; }
    if (ldy0 < 0) { lsy0 = -ldy0; ldy0 = 0; }
    int64_t ldx1 = (int64_t)dx + src->w;   /* half-open destination end */
    int64_t ldy1 = (int64_t)dy + src->h;
    if (ldx1 > s->w) ldx1 = s->w;
    if (ldy1 > s->h) ldy1 = s->h;
    if (ldx0 >= ldx1 || ldy0 >= ldy1 || lsx0 >= src->w || lsy0 >= src->h) return;

    int dx0 = (int)ldx0, dy0 = (int)ldy0; /* all now within surface bounds */
    int dx1 = (int)ldx1, dy1 = (int)ldy1;
    int sx0 = (int)lsx0, sy0 = (int)lsy0;

    int cols = dx1 - dx0;       /* visible width */
    int rows = dy1 - dy0;       /* visible height */
    for (int ry = 0; ry < rows; ry++) {
        const uint8_t *srow = src->idx + (size_t)(sy0 + ry) * src->w + sx0;
        uint32_t *drow = s->px + (size_t)(dy0 + ry) * s->w + dx0;
        if (src->key_on) {
            for (int rx = 0; rx < cols; rx++) {
                uint8_t ix = srow[rx];
                if (ix != src->key) drow[rx] = src->pal[ix];
            }
        } else {
            for (int rx = 0; rx < cols; rx++) drow[rx] = src->pal[srow[rx]];
        }
    }
    mark_dirty(s, dx0, dy0, dx1, dy1);
}

/* Exact floor(x / 255) for x in 0..65534. */
static inline uint32_t arc_div255_u32(uint32_t x) { return (x + 1u + (x >> 8)) >> 8; }

static inline uint32_t blend_argb(uint32_t src, uint32_t dst)
{
    uint32_t a = src >> 24;
    if (a == 0u) {
        return dst;
    }
    if (a == 255u) {
        return src;
    }
    uint32_t sr = (src >> 16) & 0xFFu;
    uint32_t sg = (src >> 8) & 0xFFu;
    uint32_t sb = src & 0xFFu;

    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;

    uint32_t inv_a = 255u - a;
    uint32_t r = arc_div255_u32(sr * a + dr * inv_a);
    uint32_t g = arc_div255_u32(sg * a + dg * inv_a);
    uint32_t b = arc_div255_u32(sb * a + db * inv_a);

    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

#if defined(__SSE2__)
static inline __m128i sse2_select(__m128i mask, __m128i yes, __m128i no)
{
    return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no));
}

static inline __m128i sse2_argb_alpha(__m128i channels)
{
    /* Each group of four widened channels has alpha in its highest lane. */
    channels = _mm_shufflelo_epi16(channels, _MM_SHUFFLE(3, 3, 3, 3));
    return _mm_shufflehi_epi16(channels, _MM_SHUFFLE(3, 3, 3, 3));
}

/* Products and weighted sums are at most 65025. The correction stays
 * within 16 bits, and the quotient fits in a byte. */
static inline __m128i sse2_div255(__m128i value)
{
    __m128i correction = _mm_add_epi16(_mm_set1_epi16(1), _mm_srli_epi16(value, 8));
    return _mm_srli_epi16(_mm_add_epi16(value, correction), 8);
}

static inline __m128i sse2_blend_channels(__m128i src, __m128i dst)
{
    __m128i alpha = sse2_argb_alpha(src);
    __m128i inv_alpha = _mm_sub_epi16(_mm_set1_epi16(255), alpha);
    return sse2_div255(_mm_add_epi16(_mm_mullo_epi16(src, alpha),
                                    _mm_mullo_epi16(dst, inv_alpha)));
}

static inline void argb_key4(uint32_t *dst, const uint32_t *src)
{
    __m128i s = _mm_loadu_si128((const __m128i_u *)src);
    __m128i d = _mm_loadu_si128((const __m128i_u *)dst);
    __m128i opaque = _mm_cmpeq_epi32(_mm_srli_epi32(s, 24), _mm_set1_epi32(255));
    _mm_storeu_si128((__m128i_u *)dst, sse2_select(opaque, s, d));
}

static inline void argb_blend4(uint32_t *dst, const uint32_t *src)
{
    __m128i s = _mm_loadu_si128((const __m128i_u *)src);
    __m128i d = _mm_loadu_si128((const __m128i_u *)dst);
    __m128i zero = _mm_setzero_si128();
    __m128i max_alpha = _mm_set1_epi32(255);
    __m128i alpha = _mm_srli_epi32(s, 24);
    __m128i lo = sse2_blend_channels(_mm_unpacklo_epi8(s, zero), _mm_unpacklo_epi8(d, zero));
    __m128i hi = sse2_blend_channels(_mm_unpackhi_epi8(s, zero), _mm_unpackhi_epi8(d, zero));
    __m128i blended = _mm_or_si128(_mm_packus_epi16(lo, hi), _mm_slli_epi32(max_alpha, 24));
    blended = sse2_select(_mm_cmpeq_epi32(alpha, max_alpha), s, blended);
    _mm_storeu_si128((__m128i_u *)dst, sse2_select(_mm_cmpeq_epi32(alpha, zero), d, blended));
}

static inline void argb_add4(uint32_t *dst, const uint32_t *src)
{
    __m128i s = _mm_loadu_si128((const __m128i_u *)src);
    __m128i d = _mm_loadu_si128((const __m128i_u *)dst);
    __m128i zero = _mm_setzero_si128();
    __m128i lo = _mm_unpacklo_epi8(s, zero);
    __m128i hi = _mm_unpackhi_epi8(s, zero);
    lo = sse2_div255(_mm_mullo_epi16(lo, sse2_argb_alpha(lo)));
    hi = sse2_div255(_mm_mullo_epi16(hi, sse2_argb_alpha(hi)));
    __m128i added = _mm_adds_epu8(d, _mm_packus_epi16(lo, hi));
    added = _mm_or_si128(added, _mm_slli_epi32(_mm_set1_epi32(255), 24));
    __m128i transparent = _mm_cmpeq_epi32(_mm_srli_epi32(s, 24), zero);
    _mm_storeu_si128((__m128i_u *)dst, sse2_select(transparent, d, added));
}
#elif defined(__ARM_NEON) || defined(__aarch64__)
static inline uint16x8_t neon_div255(uint16x8_t value)
{
    uint16x8_t correction = vaddq_u16(vdupq_n_u16(1), vshrq_n_u16(value, 8));
    return vshrq_n_u16(vaddq_u16(value, correction), 8);
}

static inline uint16x8_t neon_blend_channels(uint8x8_t src, uint8x8_t dst, uint8x8_t alpha)
{
    uint16x8_t a = vmovl_u8(alpha);
    uint16x8_t inv_alpha = vsubq_u16(vdupq_n_u16(255), a);
    return neon_div255(vaddq_u16(vmulq_u16(vmovl_u8(src), a),
                                    vmulq_u16(vmovl_u8(dst), inv_alpha)));
}

static inline void argb_key4(uint32_t *dst, const uint32_t *src)
{
    uint32x4_t s = vld1q_u32(src);
    uint32x4_t d = vld1q_u32(dst);
    uint32x4_t opaque = vceqq_u32(vshrq_n_u32(s, 24), vdupq_n_u32(255u));
    vst1q_u32(dst, vbslq_u32(opaque, s, d));
}

static inline void argb_blend4(uint32_t *dst, const uint32_t *src)
{
    uint32x4_t s = vld1q_u32(src);
    uint32x4_t d = vld1q_u32(dst);
    uint32x4_t alpha = vshrq_n_u32(s, 24);
    /* Repeat each pixel's alpha in all four bytes of its lane. */
    uint8x16_t a = vreinterpretq_u8_u32(vmulq_u32(alpha, vdupq_n_u32(0x01010101u)));
    uint8x16_t sb = vreinterpretq_u8_u32(s);
    uint8x16_t db = vreinterpretq_u8_u32(d);
    uint16x8_t lo = neon_blend_channels(vget_low_u8(sb), vget_low_u8(db), vget_low_u8(a));
    uint16x8_t hi = neon_blend_channels(vget_high_u8(sb), vget_high_u8(db), vget_high_u8(a));
    uint32x4_t blended = vreinterpretq_u32_u8(vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
    blended = vorrq_u32(blended, vdupq_n_u32(0xFF000000u));
    blended = vbslq_u32(vceqq_u32(alpha, vdupq_n_u32(255u)), s, blended);
    vst1q_u32(dst, vbslq_u32(vceqq_u32(alpha, vdupq_n_u32(0u)), d, blended));
}

static inline void argb_add4(uint32_t *dst, const uint32_t *src)
{
    uint32x4_t s = vld1q_u32(src);
    uint32x4_t d = vld1q_u32(dst);
    uint32x4_t alpha = vshrq_n_u32(s, 24);
    uint8x16_t a = vreinterpretq_u8_u32(vmulq_u32(alpha, vdupq_n_u32(0x01010101u)));
    uint8x16_t sb = vreinterpretq_u8_u32(s);
    uint16x8_t lo = neon_div255(vmulq_u16(vmovl_u8(vget_low_u8(sb)), vmovl_u8(vget_low_u8(a))));
    uint16x8_t hi = neon_div255(vmulq_u16(vmovl_u8(vget_high_u8(sb)), vmovl_u8(vget_high_u8(a))));
    uint8x16_t scaled = vcombine_u8(vmovn_u16(lo), vmovn_u16(hi));
    uint32x4_t added = vreinterpretq_u32_u8(vqaddq_u8(vreinterpretq_u8_u32(d), scaled));
    added = vorrq_u32(added, vdupq_n_u32(0xFF000000u));
    vst1q_u32(dst, vbslq_u32(vceqq_u32(alpha, vdupq_n_u32(0u)), d, added));
}
#endif

void arc_surface_blit_argb_spans_solid(arc_surface *s, const uint32_t *px,
                                      int pw, int ph, int dx, int dy,
                                      const uint16_t *row_x0, const uint16_t *row_x1,
                                      int has_partial_alpha, int spans_solid, int hflip)
{
    if (!s || !s->px || !px || pw <= 0 || ph <= 0) return;

    int64_t lsx0 = 0, lsy0 = 0;
    int64_t ldx0 = dx, ldy0 = dy;
    if (ldx0 < 0) { lsx0 = -ldx0; ldx0 = 0; }
    if (ldy0 < 0) { lsy0 = -ldy0; ldy0 = 0; }
    int64_t ldx1 = (int64_t)dx + pw;
    int64_t ldy1 = (int64_t)dy + ph;
    if (ldx1 > s->w) ldx1 = s->w;
    if (ldy1 > s->h) ldy1 = s->h;
    if (ldx0 >= ldx1 || ldy0 >= ldy1 || lsx0 >= pw || lsy0 >= ph) return;

    int dx0 = (int)ldx0, dy0 = (int)ldy0;
    int dx1 = (int)ldx1, dy1 = (int)ldy1;
    int sx0 = (int)lsx0, sy0 = (int)lsy0;

    int cols = dx1 - dx0;
    int rows = dy1 - dy0;
    for (int ry = 0; ry < rows; ry++) {
        int sy = sy0 + ry;
        int x0 = 0, x1 = pw;
        if (row_x0 && row_x1) {
            x0 = row_x0[sy];
            x1 = row_x1[sy];
            if (x0 >= x1) { continue; }
            if (x0 > pw) { x0 = pw; }
            if (x1 > pw) { x1 = pw; }
            if (hflip) {
                int flipped_x0 = pw - x1;
                x1 = pw - x0;
                x0 = flipped_x0;
            }
        }
        if (x0 < sx0) { x0 = sx0; }
        if (x1 > sx0 + cols) { x1 = sx0 + cols; }
        if (x0 >= x1) { continue; }

        const uint32_t *srow = px + (size_t)sy * (size_t)pw;
        uint32_t *drow = s->px + (size_t)(dy0 + ry) * (size_t)s->w + dx0;
        if (spans_solid && !has_partial_alpha && !hflip) {
            memcpy(drow + (x0 - sx0), srow + x0, (size_t)(x1 - x0) * sizeof *srow);
            continue;
        }
        int x = x0;
#if defined(__SSE2__) || defined(__ARM_NEON) || defined(__aarch64__)
        if (!hflip) {
            if (has_partial_alpha) {
                for (; x <= x1 - 4; x += 4) {
                    argb_blend4(drow + (x - sx0), srow + x);
                }
            } else {
                for (; x <= x1 - 4; x += 4) {
                    argb_key4(drow + (x - sx0), srow + x);
                }
            }
        }
#endif
        if (!has_partial_alpha) {
            for (; x < x1; x++) {
                uint32_t c = srow[hflip ? pw - 1 - x : x];
                if ((c >> 24) == 255u) { drow[x - sx0] = c; }
            }
        } else {
            for (; x < x1; x++) {
                uint32_t c = srow[hflip ? pw - 1 - x : x];
                drow[x - sx0] = blend_argb(c, drow[x - sx0]);
            }
        }
    }
    mark_dirty(s, dx0, dy0, dx1, dy1);
}

void arc_surface_blit_argb_spans(arc_surface *dst, const uint32_t *argb,
                                 int w, int h, int dst_x, int dst_y,
                                 const uint16_t *row_x0, const uint16_t *row_x1,
                                 int has_partial_alpha)
{
    arc_surface_blit_argb_spans_solid(dst, argb, w, h, dst_x, dst_y,
                                      row_x0, row_x1, has_partial_alpha, 0, 0);
}

void arc_surface_blit_argb_hflip_spans(arc_surface *dst, const uint32_t *argb,
                                       int w, int h, int dst_x, int dst_y,
                                       const uint16_t *row_x0, const uint16_t *row_x1,
                                       int has_partial_alpha)
{
    arc_surface_blit_argb_spans_solid(dst, argb, w, h, dst_x, dst_y,
                                      row_x0, row_x1, has_partial_alpha, 0, 1);
}

void arc_surface_blit_argb(arc_surface *s, const uint32_t *px, int pw, int ph,
                           int dx, int dy)
{
    arc_surface_blit_argb_spans(s, px, pw, ph, dx, dy, NULL, NULL, 1);
}

void arc_surface_blit_argb_hflip(arc_surface *s, const uint32_t *px, int pw, int ph,
                                 int dx, int dy)
{
    arc_surface_blit_argb_hflip_spans(s, px, pw, ph, dx, dy, NULL, NULL, 1);
}

void arc_surface_blit_argb_add(arc_surface *s, const uint32_t *src,
                               int sw, int sh, int dx, int dy)
{
    if (!s || !s->px || !src || sw <= 0 || sh <= 0) return;

    int64_t lsx0 = 0, lsy0 = 0;
    int64_t ldx0 = dx, ldy0 = dy;
    if (ldx0 < 0) { lsx0 = -ldx0; ldx0 = 0; }
    if (ldy0 < 0) { lsy0 = -ldy0; ldy0 = 0; }
    int64_t ldx1 = (int64_t)dx + sw;
    int64_t ldy1 = (int64_t)dy + sh;
    if (ldx1 > s->w) ldx1 = s->w;
    if (ldy1 > s->h) ldy1 = s->h;
    if (ldx0 >= ldx1 || ldy0 >= ldy1 || lsx0 >= sw || lsy0 >= sh) return;

    int dx0 = (int)ldx0, dy0 = (int)ldy0;
    int dx1 = (int)ldx1, dy1 = (int)ldy1;
    int sx0 = (int)lsx0, sy0 = (int)lsy0;

    int cols = dx1 - dx0;
    int rows = dy1 - dy0;
    for (int ry = 0; ry < rows; ry++) {
        const uint32_t *srow = src + (size_t)(sy0 + ry) * (size_t)sw + sx0;
        uint32_t       *drow = s->px + (size_t)(dy0 + ry) * (size_t)s->w + dx0;
        int rx = 0;
#if defined(__SSE2__) || defined(__ARM_NEON) || defined(__aarch64__)
        for (; rx <= cols - 4; rx += 4) {
            argb_add4(drow + rx, srow + rx);
        }
#endif
        for (; rx < cols; rx++) {
            uint32_t p = srow[rx];
            uint32_t sa = p >> 24;
            if (sa == 0u) continue;
            uint32_t sr = arc_div255_u32(((p >> 16) & 0xFFu) * sa);
            uint32_t sg = arc_div255_u32(((p >> 8) & 0xFFu) * sa);
            uint32_t sb = arc_div255_u32((p & 0xFFu) * sa);
            uint32_t d = drow[rx];
            uint32_t dr = (d >> 16) & 0xFFu;
            uint32_t dg = (d >> 8) & 0xFFu;
            uint32_t db = d & 0xFFu;
            uint32_t r = dr + sr; if (r > 255u) r = 255u;
            uint32_t g = dg + sg; if (g > 255u) g = 255u;
            uint32_t b = db + sb; if (b > 255u) b = 255u;
            drow[rx] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    mark_dirty(s, dx0, dy0, dx1, dy1);
}

