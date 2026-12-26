/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ART interleave + frame-decode robustness tests (ARC-14, audit #11).
 * All fixtures are synthetic, built in code; no game data (LEGAL §3).
 *
 * Interleave semantics pinned here (fmt-art.md §1, ARC-14): the engine maps
 * (stored_dir, frame) -> file-order index rotation-major (ArcNET ArtFormat
 * `Frames[rotation][frame]`):
 *     index = stored_dir * frame_count + frame
 * (all frames of stored direction 0 precede stored direction 1, ...). The
 * rejected alternative — frame-major/direction-minor,
 * index = frame * rotations + stored_dir (ArtConverter `(frame/8)_(dir%8)`
 * naming) — is asserted to resolve to *different* slots for the probed pairs,
 * so the two candidate semantics cannot silently converge in these fixtures.
 *
 * Robustness half (the 2 recorded oversized-frame decode failures of the
 * B-102 census): a frame whose data_size > width*height (or whose RLE blob
 * truncates mid-decode) must yield ARC_FMT_ECODEC — never a crash — while all
 * other frames of the same file keep decoding.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/art.h"
#include "fmt/fmt.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- tiny byte-buffer builder (same pattern as test_fmt_art.c) --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        size_t cap = (x->n + n) * 2 + 128;
        uint8_t *b = realloc(x->b, cap);
        if (!b) { fprintf(stderr, "art_interleave: OOM\n"); exit(2); }
        x->b = b; x->cap = cap;
    }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bzeros(buf *x, size_t n) { while (n--) { uint8_t z = 0; bput(x, &z, 1); } }

/* 132-byte ART header. palette_id[] chooses present palette slots. */
static void put_header(buf *x, uint32_t flags, uint32_t frame_rate,
                       const int32_t pal[4], uint32_t frame_count,
                       const uint32_t data_size[8])
{
    bu32(x, flags);
    bu32(x, frame_rate);
    bu32(x, 8);                               /* rotationCount (always 8) */
    for (int i = 0; i < 4; i++) { bu32(x, (uint32_t)pal[i]); }
    bu32(x, 0);                               /* actionFrame */
    bu32(x, frame_count);
    bzeros(x, 32);                            /* paletteData1 */
    for (int i = 0; i < 8; i++) { bu32(x, data_size[i]); }
    bzeros(x, 32);                            /* paletteData2 */
}

/* 28-byte frame header (w, h, data_size, centerX/Y, deltaX/Y). */
static void put_frame_hdr(buf *x, uint32_t w, uint32_t h, uint32_t data_size)
{
    bu32(x, w); bu32(x, h); bu32(x, data_size);
    bu32(x, 0); bu32(x, 0); bu32(x, 0); bu32(x, 0);
}

/* Append `n` raw blob bytes all equal to `fill`. */
static void put_fill_blob(buf *x, size_t n, uint8_t fill)
{
    while (n--) { bput(x, &fill, 1); }
}

/* --- T-ILV-1: non-Static 8-direction x 3-frame interleave pin --- */
static void t_interleave_nonstatic(void)
{
    /* 24 file-order slots; slot i carries a raw 4x4 blob filled with i+1 so
     * the slot a query resolves to is recoverable from the decoded pixels. */
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 48, 48, 48, 48, 48, 48, 48, 48 };  /* 3 frames x 16 B */
    put_header(&x, 0 /* non-Static => rotations=8 */, 15, pal, 3, ds);
    for (int i = 0; i < 24; i++) { put_frame_hdr(&x, 4, 4, 16); }
    for (int i = 0; i < 24; i++) { put_fill_blob(&x, 16, (uint8_t)(i + 1)); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 8);
    EXPECT(a.hdr.frames == 24);
    EXPECT(a.trailing == 0);

    uint32_t idx = 0xFFFFFFFFu;
    EXPECT(arc_art_frame_index(NULL, 0, 0, &idx) == ARC_FMT_EINVAL);
    EXPECT(arc_art_frame_index(&a, 8, 0, &idx) == ARC_FMT_ERANGE);   /* dir OOB */
    EXPECT(arc_art_frame_index(&a, 0, 3, &idx) == ARC_FMT_ERANGE);   /* frame OOB */

    for (uint32_t d = 0; d < 8; d++) {
        for (uint32_t f = 0; f < 3; f++) {
            uint32_t want = d * 3u + f;               /* rotation-major */
            EXPECT(arc_art_frame_index(&a, d, f, &idx) == ARC_FMT_OK);
            EXPECT(idx == want);
            uint8_t out[16];
            memset(out, 0, sizeof out);
            EXPECT(arc_art_decode_frame(&a, idx, out, sizeof out) == ARC_FMT_OK);
            for (int k = 0; k < 16; k++) { EXPECT(out[k] == (uint8_t)(want + 1u)); }
        }
    }

    /* Distinguisher: (dir=1, frame=2) is slot 5 rotation-major, but slot
     * 2*8+1 = 17 under the rejected frame-major reading — different pixels. */
    EXPECT(arc_art_frame_index(&a, 1, 2, &idx) == ARC_FMT_OK && idx == 5);
    uint8_t out[16];
    EXPECT(arc_art_decode_frame(&a, 5, out, sizeof out) == ARC_FMT_OK);
    EXPECT(out[0] == 6);                       /* slot-5 fill, not slot-17 (18) */
    EXPECT(arc_art_decode_frame(&a, 17, out, sizeof out) == ARC_FMT_OK);
    EXPECT(out[0] == 18);                      /* the frame-major slot differs */
    free(x.b);
}

/* --- T-ILV-2: Static k=1 is interleave-invariant (D-117 lenient safety) --- */
static void t_interleave_static_k1(void)
{
    /* 423 lenient Static files are read as rotations=1 (D-117); with one
     * stored direction, d*fc+f == f*1+d for every (d=0, f), so the A6 choice
     * cannot change what they draw. 84.9% of them are frameCount=1 anyway
     * (census §12.3), where both mappings trivially coincide. */
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 3, 0, 0, 0, 0, 0, 0, 0 };
    put_header(&x, ARC_ART_FLAG_STATIC, 0, pal, 3, ds);
    for (int i = 0; i < 3; i++) { put_frame_hdr(&x, 1, 1, 1); }
    for (int i = 0; i < 3; i++) { put_fill_blob(&x, 1, (uint8_t)(i + 1)); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 1);              /* closes at k=1 */
    EXPECT(a.hdr.frames == 3);
    for (uint32_t f = 0; f < 3; f++) {
        uint32_t idx = 0xFFu;
        EXPECT(arc_art_frame_index(&a, 0, f, &idx) == ARC_FMT_OK && idx == f);
        uint8_t out = 0;
        EXPECT(arc_art_decode_frame(&a, idx, &out, 1) == ARC_FMT_OK);
        EXPECT(out == (uint8_t)(f + 1u));
    }
    EXPECT(arc_art_frame_index(&a, 1, 0, &(uint32_t){0}) == ARC_FMT_ERANGE);
    free(x.b);
}

/* --- T-ILV-3: oversized frame (data_size > w*h) fails visibly, rest decodes.
 * Synthetic stand-in for the 2 recorded closing-k oversized frames (B-102
 * census: closing_frames_decode_fail=2, both check-7 oversized). --- */
static void t_oversized_frame_robust(void)
{
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 32, 32, 37, 32, 32, 32, 32, 32 }; /* slot 5 is 16+21 */
    put_header(&x, 0, 15, pal, 2, ds);
    for (int i = 0; i < 16; i++) {
        put_frame_hdr(&x, 4, 4, i == 5 ? 21u : 16u);     /* slot 5 oversized */
    }
    for (int i = 0; i < 16; i++) { put_fill_blob(&x, i == 5 ? 21 : 16, (uint8_t)(i + 1)); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);   /* accounting balances */
    EXPECT(a.hdr.frames == 16);
    uint8_t out[16];
    EXPECT(arc_art_decode_frame(&a, 5, out, sizeof out) == ARC_FMT_ECODEC);
    /* the decoder keeps serving every other frame of the same file */
    for (uint32_t i = 0; i < 16; i++) {
        if (i == 5) { continue; }
        memset(out, 0, sizeof out);
        EXPECT(arc_art_decode_frame(&a, i, out, sizeof out) == ARC_FMT_OK);
        for (int k = 0; k < 16; k++) { EXPECT(out[k] == (uint8_t)(i + 1u)); }
    }
    /* undersized caller buffer is a clean error too */
    EXPECT(arc_art_decode_frame(&a, 0, out, 8) == ARC_FMT_ETRUNC);
    free(x.b);
}

/* --- T-ILV-4: truncated RLE blob fails with ECODEC, no crash, rest decodes --- */
static void t_truncated_rle_robust(void)
{
    /* frame 0: 4x4 raw (16 B). frame 1: RLE promising 16 px but delivering a
     * single 5-run then EOF (data_size=2 < 16 -> RLE path, §5). frame 2: RLE
     * literal header count 2 with only 1 payload byte. */
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 20, 0, 0, 0, 0, 0, 0, 0 };
    put_header(&x, ARC_ART_FLAG_STATIC, 0, pal, 3, ds);
    put_frame_hdr(&x, 4, 4, 16);               /* raw */
    put_frame_hdr(&x, 4, 4, 2);                /* run-then-EOF */
    put_frame_hdr(&x, 4, 4, 2);                /* literal-then-EOF */
    put_fill_blob(&x, 16, 0x7Fu);
    {
        uint8_t rle[2] = { 0x05, 0x7A };       /* run: 5 x 0x7A, then EOF */
        bput(&x, rle, 2);
    }
    {
        uint8_t lit[2] = { 0x82, 0x09 };       /* literal 2 bytes, 1 present */
        bput(&x, lit, 2);
    }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 1 && a.hdr.frames == 3);
    uint8_t out[16];
    EXPECT(arc_art_decode_frame(&a, 1, out, sizeof out) == ARC_FMT_ECODEC);
    EXPECT(arc_art_decode_frame(&a, 2, out, sizeof out) == ARC_FMT_ECODEC);
    memset(out, 0, sizeof out);
    EXPECT(arc_art_decode_frame(&a, 0, out, sizeof out) == ARC_FMT_OK);
    for (int k = 0; k < 16; k++) { EXPECT(out[k] == 0x7F); }
    free(x.b);
}

/* --- T-ILV-5: truncated file is a parse error, never a crash --- */
static void t_truncated_file(void)
{
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 48, 48, 48, 48, 48, 48, 48, 48 };
    put_header(&x, 0, 15, pal, 3, ds);
    for (int i = 0; i < 24; i++) { put_frame_hdr(&x, 4, 4, 16); }
    for (int i = 0; i < 24; i++) { put_fill_blob(&x, 16, (uint8_t)(i + 1)); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n - 10, &a) == ARC_FMT_ETRUNC);  /* blob tail cut */
    EXPECT(arc_art_open(x.b, 131, &a) < 0);                     /* header cut */
    EXPECT(arc_art_open(NULL, 0, &a) < 0);                      /* no buffer */
    free(x.b);
}

int main(void)
{
    t_interleave_nonstatic();
    t_interleave_static_k1();
    t_oversized_frame_robust();
    t_truncated_rle_robust();
    t_truncated_file();
    if (fails) { printf("art_interleave: %d FAILURES\n", fails); return 1; }
    printf("art_interleave: all ok\n");
    return 0;
}
