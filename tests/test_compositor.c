/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-057 software-compositor tests: rect fill + indexed blit clipping on every
 * edge, the transparency key, dirty-rect tracking and a golden checksum. */
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "core/compositor.h"
#include "core/compose.h" /* arc_compose_* (successive-frame path) */
#include "core/scene.h"   /* arc_scene_checksum (golden signature) */

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define W 32
#define H 24
static uint32_t pix[W * H];

static void clear(arc_surface *s)
{
    memset(pix, 0, sizeof pix);
    arc_surface_init(s, pix, W, H);
}

/* Count pixels equal to `v` inside the whole surface. */
static int count(uint32_t v)
{
    int n = 0;
    for (int i = 0; i < W * H; i++) if (pix[i] == v) n++;
    return n;
}

static void test_fill_clipping(void)
{
    arc_surface s;
    arc_rect d;

    clear(&s);
    EXPECT(arc_surface_dirty_rect(&s, &d) == 0); /* starts clean */

    /* fully inside */
    clear(&s);
    arc_surface_fill_rect(&s, (arc_rect){ 4, 4, 8, 6 }, 0xff111111u);
    EXPECT(count(0xff111111u) == 8 * 6);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 4 && d.y == 4 && d.w == 8 && d.h == 6);

    /* off the left+top corner: clipped to [0,5)x[0,3) */
    clear(&s);
    arc_surface_fill_rect(&s, (arc_rect){ -5, -7, 10, 10 }, 0xff222222u);
    EXPECT(count(0xff222222u) == 5 * 3);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 0 && d.y == 0 && d.w == 5 && d.h == 3);
    EXPECT(pix[0] == 0xff222222u);

    /* off the right+bottom: clipped */
    clear(&s);
    arc_surface_fill_rect(&s, (arc_rect){ W - 3, H - 2, 10, 10 }, 0xff333333u);
    EXPECT(count(0xff333333u) == 3 * 2);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == W - 3 && d.y == H - 2 && d.w == 3 && d.h == 2);

    /* entirely off-surface, and degenerate rects: no change, stays clean */
    clear(&s);
    arc_surface_fill_rect(&s, (arc_rect){ 100, 100, 5, 5 }, 0xffffffffu);
    arc_surface_fill_rect(&s, (arc_rect){ 0, 0, 0, 5 }, 0xffffffffu);
    arc_surface_fill_rect(&s, (arc_rect){ 0, 0, 5, -1 }, 0xffffffffu);
    EXPECT(count(0xffffffffu) == 0);
    EXPECT(arc_surface_dirty_rect(&s, &d) == 0);
}

static void test_dirty_union_and_clean(void)
{
    arc_surface s;
    arc_rect d;
    clear(&s);
    arc_surface_fill_rect(&s, (arc_rect){ 2, 2, 3, 3 }, 0xff010101u);
    arc_surface_fill_rect(&s, (arc_rect){ 20, 15, 4, 4 }, 0xff020202u);
    /* union bounding box of [2,5)x[2,5) and [20,24)x[15,19) */
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 2 && d.y == 2 && d.w == 22 && d.h == 17);

    arc_surface_mark_clean(&s);
    EXPECT(arc_surface_dirty_rect(&s, &d) == 0);

    arc_surface_dirty_all(&s);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 0 && d.y == 0 && d.w == W && d.h == H);
}

static void test_blit_key_and_clipping(void)
{
    arc_surface s;
    arc_rect d;

    /* 4x4 sprite: index 0 = key (transparent), 1 = body. */
    static const uint32_t pal[256] = { [0] = 0xdeadbeefu, [1] = 0xff44aa88u };
    static const uint8_t idx[16] = {
        0,1,1,0,
        1,1,1,1,
        1,1,1,1,
        0,1,1,0,
    };
    arc_indexed spr = { idx, 4, 4, pal, 1, 0 };

    /* inside: 12 body pixels drawn, 4 key pixels left as background (0) */
    clear(&s);
    arc_surface_blit_indexed(&s, &spr, 10, 10);
    EXPECT(count(0xff44aa88u) == 12);
    EXPECT(pix[0] == 0);                 /* background untouched elsewhere */
    EXPECT(pix[(size_t)10 * W + 10] == 0); /* corner was the key => untouched */
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 10 && d.y == 10 && d.w == 4 && d.h == 4);
    EXPECT(count(0xdeadbeefu) == 0);     /* key colour never written */

    /* straddling the top-left corner: only the bottom-right 2x2 is visible,
     * of which (relative 2,2),(3,2),(2,3) are body and (3,3)... body too. */
    clear(&s);
    arc_surface_blit_indexed(&s, &spr, -2, -2); /* visible source cols/rows 2..3 */
    /* visible 2x2 source indices: idx[2][2],idx[2][3],idx[3][2],idx[3][3] = 1,1,1,0 */
    EXPECT(count(0xff44aa88u) == 3);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 0 && d.y == 0 && d.w == 2 && d.h == 2);

    /* straddling the bottom-right corner */
    clear(&s);
    arc_surface_blit_indexed(&s, &spr, W - 2, H - 2);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == W - 2 && d.y == H - 2 && d.w == 2 && d.h == 2);

    /* entirely off: nothing drawn, stays clean */
    clear(&s);
    arc_surface_blit_indexed(&s, &spr, 100, 0);
    arc_surface_blit_indexed(&s, &spr, 0, -100);
    EXPECT(count(0xff44aa88u) == 0);
    EXPECT(arc_surface_dirty_rect(&s, &d) == 0);
}

/* Regression for the int64 clipping fix: extreme destination coordinates must
 * clip to "nothing drawn" without tripping signed-overflow UB (negating INT_MIN
 * or INT_MAX + width). Meaningful under -fsanitize=undefined. */
static void test_blit_extreme_coords(void)
{
    arc_surface s;
    arc_rect d;
    static const uint32_t pal[256] = { [1] = 0xff44aa88u };
    static const uint8_t idx[4] = { 1, 1, 1, 1 };
    arc_indexed spr = { idx, 2, 2, pal, 0, 0 };

    const int ext[] = { INT_MIN, INT_MIN + 1, INT_MAX - 1, INT_MAX };
    for (size_t i = 0; i < sizeof ext / sizeof ext[0]; i++) {
        for (size_t j = 0; j < sizeof ext / sizeof ext[0]; j++) {
            clear(&s);
            arc_surface_blit_indexed(&s, &spr, ext[i], ext[j]); /* off-surface */
            EXPECT(count(0xff44aa88u) == 0);
            EXPECT(arc_surface_dirty_rect(&s, &d) == 0);
        }
    }

    /* A visible pixel at an otherwise-extreme origin: dx = -(INT width) that
     * still lands one source column on-screen must copy exactly that column. */
    clear(&s);
    arc_surface_blit_indexed(&s, &spr, -1, 0); /* source col 1 visible at x=0 */
    EXPECT(count(0xff44aa88u) == 2);           /* 1 col x 2 rows */
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 0 && d.y == 0 && d.w == 1 && d.h == 2);

    /* Same checks for arc_surface_blit_argb (alpha == 0 transparent key). */
    static const uint32_t argb[4] = {
        0x00deadbeu, 0xff112233u,
        0xff112233u, 0x00000000u,
    };
    clear(&s);
    arc_surface_blit_argb(&s, argb, 2, 2, 4, 5);
    EXPECT(count(0xff112233u) == 2);
    EXPECT(count(0x00deadbeu) == 0);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 4 && d.y == 5 && d.w == 2 && d.h == 2);

    for (size_t i = 0; i < sizeof ext / sizeof ext[0]; i++) {
        for (size_t j = 0; j < sizeof ext / sizeof ext[0]; j++) {
            clear(&s);
            arc_surface_blit_argb(&s, argb, 2, 2, ext[i], ext[j]);
            EXPECT(count(0xff112233u) == 0);
            EXPECT(arc_surface_dirty_rect(&s, &d) == 0);
        }
    }
    clear(&s);
    arc_surface_blit_argb(&s, argb, 2, 2, -1, 0); /* source col 1: row 0 opaque, row 1 transparent */
    EXPECT(count(0xff112233u) == 1);
    EXPECT(arc_surface_dirty_rect(&s, &d) && d.x == 0 && d.y == 0 && d.w == 1 && d.h == 2);
}

/* CodeRabbit nitpick: exercise the arc_compose_init/arc_compose_frame path over
 * successive frames (sprite motion + old-footprint restoration + dirty bounds),
 * and assert the incremental present-loop path is bit-identical to the
 * from-scratch arc_compose_render used by screenshots/traces (finding #2). */
#define CW 128
#define CH 96
static uint32_t cbuf[CW * CH];
static uint32_t cbuf2[CW * CH];

static void test_compose_successive_frames(void)
{
    arc_surface s;
    arc_surface_init(&s, cbuf, CW, CH);
    arc_compose_init(&s);

    /* Sample the static colours: top-left is the header bar, bottom-right is a
     * field pixel no sprite reaches. They must differ (background was painted). */
    uint32_t bar = cbuf[0];
    uint32_t bg  = cbuf[(size_t)(CH - 1) * CW + (CW - 1)];
    EXPECT(bar != bg);

    /* Frame 1: sprite steps right (x 0 -> 3 at this width, y = 64). The old
     * far-left outline pixel (0,76) is no longer covered, so it restores to the
     * field colour, while the moved sprite paints a non-field pixel at (3,76). */
    arc_surface_mark_clean(&s);
    arc_compose_frame(&s, 1);
    arc_rect d;
    EXPECT(arc_surface_dirty_rect(&s, &d));
    EXPECT(d.x >= 0 && d.y >= 0 && d.x + d.w <= CW && d.y + d.h <= CH);
    EXPECT(cbuf[(size_t)76 * CW + 0] == bg);   /* old footprint restored */
    EXPECT(cbuf[(size_t)76 * CW + 3] != bg);   /* sprite drawn at new position */

    /* The incremental surface must match a from-scratch compose of the same
     * frame — pixels and checksum — so screenshots/traces == presentation. */
    arc_compose_render(cbuf2, CW, CH, 1);
    EXPECT(memcmp(cbuf, cbuf2, sizeof cbuf) == 0);
    EXPECT(arc_scene_checksum(cbuf, CW, CH) == arc_scene_checksum(cbuf2, CW, CH));

    /* Keep frame 1's checksum to prove the next frame actually moves. */
    uint32_t sum1 = arc_scene_checksum(cbuf, CW, CH);

    /* And again one frame later: still bit-identical to from-scratch, and the
     * pixels changed (the sprite moved on). */
    arc_compose_frame(&s, 2);
    arc_compose_render(cbuf2, CW, CH, 2);
    EXPECT(memcmp(cbuf, cbuf2, sizeof cbuf) == 0);
    EXPECT(arc_scene_checksum(cbuf, CW, CH) != sum1);
}

/* codex r2: arc_compose_render is O(1) in frame (no replay) and must equal the
 * incremental path for many frames, on a surface where the sprite overlaps the
 * header bar, and at INT_MAX without signed overflow. */
#define TW 40
#define TH 40
static uint32_t tbuf[TW * TH];
static uint32_t tbuf2[TW * TH];

static void check_incremental(uint32_t *a, uint32_t *b, int w, int h, size_t bytes)
{
    arc_surface s;
    arc_surface_init(&s, a, w, h);
    arc_compose_init(&s);
    for (int f = 1; f <= 300; f++) {
        arc_compose_frame(&s, f);
        arc_compose_render(b, w, h, f);
        EXPECT(memcmp(a, b, bytes) == 0);
    }
}

static void test_compose_direct_matches_incremental(void)
{
    check_incremental(cbuf, cbuf2, CW, CH, sizeof cbuf);
    check_incremental(tbuf, tbuf2, TW, TH, sizeof tbuf); /* sprite over header */

    /* Huge frame index: no overflow, and frame INT_MAX incrementally from the
     * from-scratch INT_MAX-1 equals from-scratch INT_MAX. */
    arc_surface s;
    arc_compose_render(cbuf, CW, CH, INT_MAX - 1);
    arc_surface_init(&s, cbuf, CW, CH);
    arc_compose_frame(&s, INT_MAX);
    arc_compose_render(cbuf2, CW, CH, INT_MAX);
    EXPECT(memcmp(cbuf, cbuf2, sizeof cbuf) == 0);
}

static void test_golden_checksum(void)
{
    arc_surface s;
    clear(&s);
    static const uint32_t pal[256] = { [0] = 0x00000000u, [1] = 0xffcc3300u, [2] = 0xff0033ccu };
    static const uint8_t idx[9] = { 0,1,0, 1,2,1, 0,1,0 };
    arc_indexed spr = { idx, 3, 3, pal, 1, 0 };

    arc_surface_fill(&s, 0xff202020u);
    arc_surface_fill_rect(&s, (arc_rect){ 1, 1, W - 2, 4 }, 0xff606060u);
    arc_surface_blit_indexed(&s, &spr, 5, 9);
    arc_surface_blit_indexed(&s, &spr, W - 2, H - 2); /* clipped at the corner */

    uint32_t sum = arc_scene_checksum(pix, W, H);
    /* Golden signature: any change to the compositor's output pixels trips this. */
    EXPECT(sum == 0x858af795u);
    if (sum != 0x858af795u) printf("  golden checksum now = 0x%08xu\n", sum);
}

static void test_blit_alpha_blending(void)
{
    arc_surface s;
    clear(&s);
    arc_surface_fill(&s, 0xFF000000u); /* black background */

    /* 2x2 ARGB sprite:
     * (0,0): alpha = 0 (transparent) -> background untouched (0xFF000000u)
     * (1,0): alpha = 255 (opaque red) -> 0xFFFF0000u
     * (0,1): alpha = 128 (50% red) -> (255 * 128) / 255 = 128 -> 0xFF800000u
     * (1,1): alpha = 64 (25% blue) -> (255 * 64) / 255 = 64 -> 0xFF000040u
     */
    uint32_t spr[4] = {
        0x00FFFFFFu, 0xFFFF0000u,
        0x80FF0000u, 0x400000FFu
    };

    arc_surface_blit_argb(&s, spr, 2, 2, 0, 0);
    EXPECT(pix[0] == 0xFF000000u);
    EXPECT(pix[1] == 0xFFFF0000u);
    EXPECT(pix[W] == 0xFF800000u);
    EXPECT(pix[W + 1] == 0xFF000040u);

    /* Test blending over white background: 0xFFFFFFFFu */
    clear(&s);
    arc_surface_fill(&s, 0xFFFFFFFFu);
    arc_surface_blit_argb(&s, spr, 2, 2, 0, 0);
    EXPECT(pix[0] == 0xFFFFFFFFu);
    EXPECT(pix[1] == 0xFFFF0000u);
    /* 50% red over white: R = 255, G = (255 * 127) / 255 = 127, B = 127 -> 0xFFFF7F7Fu */
    EXPECT(pix[W] == 0xFFFF7F7Fu);

    /* Test hflip: row 0 becomes (1,0)=opaque red at (0,0), and (0,0)=trans at (1,0) */
    clear(&s);
    arc_surface_fill(&s, 0xFF000000u);
    arc_surface_blit_argb_hflip(&s, spr, 2, 2, 0, 0);
    EXPECT(pix[0] == 0xFFFF0000u);
    EXPECT(pix[1] == 0xFF000000u);
    EXPECT(pix[W] == 0xFF000040u);
    EXPECT(pix[W + 1] == 0xFF800000u);
}

static void test_blit_additive_blending(void)
{
    arc_surface s;
    clear(&s);
    arc_surface_fill(&s, 0xFF102030u);

    /* 2x2 sprite:
     * (0,0): alpha = 0 (skip) -> dst unchanged (0xFF102030u)
     * (1,0): opaque (0xFF203040u) -> dst (0x10+0x20, 0x20+0x30, 0x30+0x40) = 0xFF305070u
     * (0,1): clamping test -> dst has 0x10, src has 0xFFF8F8F8u -> (0x10+0xF8=0x108 -> clamped 0xFF) = 0xFFFFFFFFu
     * (1,1): partial alpha 128 (0x804080C0u):
     *        sr = 0x40 * 128 / 255 = 32 (0x20)
     *        sg = 0x80 * 128 / 255 = 64 (0x40)
     *        sb = 0xC0 * 128 / 255 = 96 (0x60)
     *        dst = (0x10+0x20, 0x20+0x40, 0x30+0x60) = 0xFF306090u
     */
    uint32_t spr[4] = {
        0x00FFFFFFu, 0xFF203040u,
        0xFFF8F8F8u, 0x804080C0u
    };

    arc_surface_blit_argb_add(&s, spr, 2, 2, 0, 0);
    EXPECT(pix[0] == 0xFF102030u);
    EXPECT(pix[1] == 0xFF305070u);
    EXPECT(pix[W] == 0xFFFFFFFFu);
    EXPECT(pix[W + 1] == 0xFF306090u);

    /* Verify clipping with additive blit */
    arc_surface_blit_argb_add(&s, spr, 2, 2, -1, -1);
    /* (1,1) of spr lands on (0,0): dst was 0xFF102030u, + (0x20,0x40,0x60) = 0xFF306090u */
    EXPECT(pix[0] == 0xFF306090u);

    /* Edge cases / NULL safety */
    arc_surface_blit_argb_add(NULL, spr, 2, 2, 0, 0);
    arc_surface_blit_argb_add(&s, NULL, 2, 2, 0, 0);
    arc_surface_blit_argb_add(&s, spr, 0, 2, 0, 0);
    arc_surface_blit_argb_add(&s, spr, 2, -1, 0, 0);
    arc_surface_blit_argb_add(&s, spr, 2, 2, 100, 100);
}

static uint32_t reference_blend_argb(uint32_t src, uint32_t dst)
{
    uint32_t a = src >> 24;
    if (a == 0u) return dst;
    if (a == 255u) return src;
    uint32_t result = 0xFF000000u;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        uint32_t s = (src >> shift) & 255u;
        uint32_t d = (dst >> shift) & 255u;
        result |= ((s * a + d * (255u - a)) / 255u) << shift;
    }
    return result;
}

static inline uint32_t reference_add_argb(uint32_t src, uint32_t dst)
{
    uint32_t a = src >> 24;
    if (a == 0u) return dst;
    uint32_t result = 0xFF000000u;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        uint32_t s = (src >> shift) & 255u;
        uint32_t d = (dst >> shift) & 255u;
        uint32_t sum = d + s * a / 255u;
        result |= (sum > 255u ? 255u : sum) << shift;
    }
    return result;
}

static void test_argb_blitters_match_reference(void)
{
    enum { MAX_WIDTH = 33, ROWS = 3, BUFFER_SIZE = (MAX_WIDTH + 1) * ROWS + 2 };
    enum { KEYED, SOLID, BLEND, BLEND_WITH_SOLID_FLAG, ADD };
    static const int offsets[] = { 0, 1, 3, -1, -3 };
    _Alignas(16) uint32_t src_storage[MAX_WIDTH * ROWS + 1], actual[BUFFER_SIZE];
    uint32_t bg[BUFFER_SIZE], expected[BUFFER_SIZE];
    uint32_t *src = src_storage + 1;

    for (uint32_t a = 0; a <= 255u; a++) {
        for (int i = 0; i < BUFFER_SIZE; i++) {
            uint32_t n = a + (uint32_t)i;
            uint32_t rgb = ((n * 17u & 255u) << 16) | ((n * 29u & 255u) << 8) | (n & 255u);
            if (i % 7 == 1) rgb = 0x00FFFF00u;
            bg[i] = (((n * 13u + 0x5Au) & 255u) << 24) | rgb;
        }
        for (int w = 1; w <= MAX_WIDTH; w++) {
            int dw = w + 1;
            const uint16_t x0[ROWS] = { 0, (uint16_t)(w > 2), 0 };
            const uint16_t x1[ROWS] = { (uint16_t)w, (uint16_t)(w - (w > 2)), 0 };
            for (int mode = KEYED; mode <= ADD; mode++) {
                for (int y = 0; y < ROWS; y++) {
                    for (int x = 0; x < w; x++) {
                        int i = y * w + x;
                        uint32_t n = (a + (uint32_t)i * 31u) & 255u;
                        uint32_t rgb = (n << 16) | ((255u - n) << 8) | (n * 73u & 255u);
                        if (i % 7 == 0) rgb = 0x00FF00FFu;
                        uint32_t alpha = a;
                        if (mode == SOLID) {
                            alpha = x >= x0[y] && x < x1[y] ? 255u : 0u;
                        } else if (mode == KEYED) {
                            alpha = (i + (int)a) % 3 == 1 ? 0u : 255u;
                        } else if (i % 5 == 1) {
                            alpha = 0u;
                        } else if (i % 5 == 3) {
                            alpha = 255u;
                        }
                        src[i] = (alpha << 24) | rgb;
                    }
                }
                for (size_t p = 0; p < sizeof offsets / sizeof offsets[0]; p++) {
                    int dx = offsets[p];
                    memcpy(expected, bg, sizeof bg);
                    memcpy(actual, bg, sizeof bg);
                    for (int y = 0; y < ROWS; y++) {
                        int start = mode == ADD ? 0 : x0[y];
                        int end = mode == ADD ? w : x1[y];
                        for (int x = start; x < end; x++) {
                            int dest_x = dx + x;
                            if (dest_x < 0 || dest_x >= dw) continue;
                            uint32_t s = src[y * w + x];
                            uint32_t *d = &expected[1 + y * dw + dest_x];
                            if (mode == ADD) {
                                *d = reference_add_argb(s, *d);
                            } else if (mode >= BLEND) {
                                *d = reference_blend_argb(s, *d);
                            } else if ((s >> 24) == 255u) {
                                *d = s;
                            }
                        }
                    }
                    arc_surface surface;
                    arc_surface_init(&surface, actual + 1, dw, ROWS);
                    if (mode == ADD) {
                        arc_surface_blit_argb_add(&surface, src, w, ROWS, dx, 0);
                    } else {
                        arc_surface_blit_argb_spans_solid(&surface, src, w, ROWS, dx, 0, x0, x1,
                                                         mode >= BLEND,
                                                         mode == SOLID || mode == BLEND_WITH_SOLID_FLAG,
                                                         0);
                    }
                    if (memcmp(actual, expected, sizeof actual) != 0) {
                        printf("FAIL ARGB blit mode=%d width=%d dx=%d alpha=%u\n",
                               mode, w, dx, (unsigned)a);
                        fails++;
                        return;
                    }
                }
            }
        }
    }
}

static void test_argb_spans_match(void)
{
    static const uint16_t x0[4] = { 1, 0, 0, 2 };
    static const uint16_t x1[4] = { 7, 5, 0, 8 };
    static const int pos[][2] = {
        { 5, 4 }, { -3, -1 }, { W - 3, H - 2 }, { W, 0 },
        { INT_MIN, INT_MAX }
    };
    uint32_t src[8 * 4], plain[W * H], spans[W * H];
    /* Exercise opaque spans, interior alpha-zero holes, and mixed alpha
     * blending. Row 2 is empty. */
    for (int kind = 0; kind < 3; kind++) {
        memset(src, 0, sizeof src);
        for (int y = 0; y < 4; y++) {
            for (int x = x0[y]; x < x1[y]; x++) {
                uint32_t a = 255u;
                if (kind > 0 && x == x0[y] + 2) a = 0u;
                if (kind == 2 && x == x0[y]) a = (uint32_t)(1 + y * 83);
                src[y * 8 + x] = (a << 24) | (uint32_t)(0x123456 + y * 257 + x * 4099);
            }
        }
        for (int flip = 0; flip < 2; flip++) {
            for (size_t p = 0; p < sizeof pos / sizeof pos[0]; p++) {
                /* Either missing span array must fall back to full rows. */
                for (int bounds = 0; bounds < 4; bounds++) {
                    for (int i = 0; i < W * H; i++) {
                        plain[i] = spans[i] = 0x5A987654u ^ (uint32_t)(i * 313);
                    }
                    arc_surface a, b;
                    arc_surface_init(&a, plain, W, H);
                    arc_surface_init(&b, spans, W, H);
                    if (flip) {
                        arc_surface_blit_argb_hflip(&a, src, 8, 4, pos[p][0], pos[p][1]);
                        arc_surface_blit_argb_hflip_spans(&b, src, 8, 4, pos[p][0], pos[p][1],
                                                         (bounds & 1) ? x0 : NULL,
                                                         (bounds & 2) ? x1 : NULL, kind == 2);
                    } else {
                        arc_surface_blit_argb(&a, src, 8, 4, pos[p][0], pos[p][1]);
                        arc_surface_blit_argb_spans(&b, src, 8, 4, pos[p][0], pos[p][1],
                                                   (bounds & 1) ? x0 : NULL,
                                                   (bounds & 2) ? x1 : NULL, kind == 2);
                    }
                    EXPECT(memcmp(plain, spans, sizeof plain) == 0);
                    EXPECT(a.dx0 == b.dx0 && a.dy0 == b.dy0 &&
                           a.dx1 == b.dx1 && a.dy1 == b.dy1);
                }
            }
        }
    }
}

static void test_argb_div255_identity(void)
{
    uint32_t src[256], bg[256], out[4][256];
    const uint16_t x0[1] = { 0 }, x1[1] = { 256 };
    /* Check blend_argb through the public blitters against the original
     * division formula for every alpha and varying source/destination RGB. */
    for (uint32_t a = 0; a <= 255u; a++) {
        for (uint32_t c = 0; c <= 255u; c++) {
            src[c] = (a << 24) | (c << 16) | ((255u - c) << 8) | ((c * 73u) & 255u);
            bg[c] = 0x5A000000u | ((255u - c) << 16) | (c << 8) | ((c * 37u) & 255u);
        }
        for (int mode = 0; mode < 4; mode++) {
            memcpy(out[mode], bg, sizeof bg);
            arc_surface s;
            arc_surface_init(&s, out[mode], 256, 1);
            switch (mode) {
            case 0: arc_surface_blit_argb(&s, src, 256, 1, 0, 0); break;
            case 1: arc_surface_blit_argb_hflip(&s, src, 256, 1, 0, 0); break;
            case 2: arc_surface_blit_argb_spans(&s, src, 256, 1, 0, 0, x0, x1, 1); break;
            case 3: arc_surface_blit_argb_hflip_spans(&s, src, 256, 1, 0, 0, x0, x1, 1); break;
            }
            for (int c = 0; c < 256; c++) {
                EXPECT(out[mode][c] == reference_blend_argb(src[(mode & 1) ? 255 - c : c], bg[c]));
            }
        }
    }

    /* Exercise arc_div255_u32 via alpha=1 blending for EVERY reachable
     * numerator 0..65025 (s + 254*d), including division boundaries. */
    for (uint32_t base = 0; base <= 65025u; base += 256u) {
        int n = (base + 256u <= 65026u) ? 256 : (int)(65026u - base);
        for (int c = 0; c < n; c++) {
            uint32_t v = base + (uint32_t)c;
            uint32_t d = v / 254u;
            if (d > 255u) d = 255u;
            uint32_t s = v - 254u * d;
            src[c] = 0x01000000u | (s * 0x00010101u);
            out[0][c] = 0x5A000000u | (d * 0x00010101u);
        }
        arc_surface surface;
        arc_surface_init(&surface, out[0], n, 1);
        arc_surface_blit_argb(&surface, src, n, 1, 0, 0);
        for (int c = 0; c < n; c++) {
            EXPECT(out[0][c] == (0xFF000000u | (((base + (uint32_t)c) / 255u) * 0x00010101u)));
        }
    }
}

int main(void)
{
    test_fill_clipping();
    test_dirty_union_and_clean();
    test_blit_key_and_clipping();
    test_blit_extreme_coords();
    test_compose_successive_frames();
    test_compose_direct_matches_incremental();
    test_golden_checksum();
    test_blit_alpha_blending();
    test_blit_additive_blending();
    test_argb_blitters_match_reference();
    test_argb_spans_match();
    test_argb_div255_identity();
    if (!fails) puts("compositor: OK");
    return fails != 0;
}
