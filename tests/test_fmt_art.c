/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ART reader tests (SA-02 §9 acceptance fixtures + truncation/corrupt + fuzz).
 * All fixtures are built in code; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/art.h"
#include "fmt/fmt.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- tiny byte-buffer builder --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bzeros(buf *x, size_t n) { while (n--) { uint8_t z = 0; bput(x, &z, 1); } }

/* Append a 132-byte ART header. palette_id[] chooses present palette slots. */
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
    bzeros(x, 32);                             /* paletteData1 */
    for (int i = 0; i < 8; i++) { bu32(x, data_size[i]); }
    bzeros(x, 32);                             /* paletteData2 */
}

/* A 1024-byte palette block: entry0 transparent, entry1 blue (BGRA FF 00 00 FF). */
static void put_blue_palette(buf *x)
{
    uint8_t e0[4] = { 0, 0, 0, 0 };
    uint8_t e1[4] = { 0xFF, 0x00, 0x00, 0xFF };
    bput(x, e0, 4);
    bput(x, e1, 4);
    bzeros(x, 1024 - 8);
}

static void put_frame_hdr(buf *x, uint32_t w, uint32_t h, uint32_t data_size)
{
    bu32(x, w); bu32(x, h); bu32(x, data_size);
    bu32(x, 0); bu32(x, 0); bu32(x, 0); bu32(x, 0);  /* center/delta */
}

static void t_art_1(void)   /* T-ART-1: static, 8 stored directions, 1 frame each */
{
    /* B-067 (SA-02 §2.1/§2.4, §9 T-ART-1): Static stores 8 directions, not 1.
     * 132-B header + 1024-B palette + 8*28-B frame headers + 8*4-B blobs = 1412 B.
     * A decoder that counts only one Static direction fails this case. */
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 4, 4, 4, 4, 4, 4, 4, 4 };   /* all 8 directions populated */
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x, 2, 2, 4); }   /* 8 headers first */
    for (int d = 0; d < 8; d++) {                                 /* then 8 blobs  */
        uint8_t px[4] = { 1, 1, 1, 1 };
        bput(&x, px, 4);
    }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(x.n == 132u + 1024u + 8u * 28u + 8u * 4u);   /* 1412 B exactly */
    EXPECT(a.hdr.rotations == 8);              /* old Static=>1 code gave 1 */
    EXPECT(a.hdr.frames == 8);                 /* old code gave 1 */
    EXPECT(a.hdr.palette_count == 1);
    EXPECT(a.trailing == 0);                   /* old code left 7 headers + 7 blobs */

    arc_art_frame f;
    EXPECT(arc_art_frame_header(&a, 0, &f) == ARC_FMT_OK);
    EXPECT(f.width == 2 && f.height == 2 && f.data_size == 4);
    EXPECT(arc_art_frame_header(&a, 7, &f) == ARC_FMT_OK);   /* last direction */
    EXPECT(f.width == 2 && f.height == 2 && f.data_size == 4);
    EXPECT(arc_art_frame_header(&a, 8, &f) == ARC_FMT_ERANGE);

    for (uint32_t i = 0; i < 8; i++) {         /* every stored direction decodes */
        uint8_t out[4] = {0};
        EXPECT(arc_art_decode_frame(&a, i, out, sizeof out) == ARC_FMT_OK);
        for (int k = 0; k < 4; k++) { EXPECT(out[k] == 1); }
    }

    uint32_t argb[256];
    EXPECT(arc_art_palette(&a, 0, argb) == ARC_FMT_OK);
    EXPECT(argb[0] == 0x00000000u);           /* transparent */
    EXPECT(argb[1] == 0xFF0000FFu);           /* blue (A R G B) */
    EXPECT(arc_art_palette(&a, 1, argb) == ARC_FMT_ERANGE);  /* slot absent */
    free(x.b);
}

static void t_art_static_multiframe(void)   /* B-067 regression: Static walk = 8 dirs */
{
    /* Static with 3 frames/direction => 8*3 = 24 frames. The old Static=>1 walk
     * computed frames=3, mis-located blobs and left a large trailing remainder;
     * the corrected walk consumes the file exactly. No palette (keeps it small). */
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 3, 3, 3, 3, 3, 3, 3, 3 };   /* 3 frames x 1 byte per dir */
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 3, ds);
    for (int i = 0; i < 24; i++) { put_frame_hdr(&x, 1, 1, 1); }   /* 24 headers */
    for (int i = 0; i < 24; i++) { uint8_t v = (uint8_t)i; bput(&x, &v, 1); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 8);              /* old code: 1 */
    EXPECT(a.hdr.frames == 24);                /* old code: 3 */
    EXPECT(a.hdr.palette_count == 0);
    EXPECT(a.frame_hdr_off == 132u);           /* no palette block */
    EXPECT(a.pixel_off == 132u + 24u * 28u);
    EXPECT(a.trailing == 0);                   /* old code left 21 headers + 21 blobs */
    for (uint32_t i = 0; i < 24; i++) {        /* file-order decode */
        uint8_t out = 0xAA;
        EXPECT(arc_art_decode_frame(&a, i, &out, 1) == ARC_FMT_OK);
        EXPECT(out == (uint8_t)i);
    }
    free(x.b);
}

static void t_art_static_k1(void)   /* B-076: Static storing only k=1 direction */
{
    /* The header advertises rotationCount=8 and 8 populated per-direction totals,
     * but only ONE direction's frame header + blob is stored, closing at EOF at
     * k=1. B-076 derives k from byte accounting instead of hard-coding 8. The old
     * reader forced frames=8, needed 8 frame headers (224 B) that don't exist,
     * and failed to open. */
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 4, 4, 4, 4, 4, 4, 4, 4 };   /* 8 populated totals (header) */
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_frame_hdr(&x, 2, 2, 4);                    /* ONE stored frame header */
    uint8_t px[4] = { 1, 2, 3, 4 };                /* ONE stored blob */
    bput(&x, px, 4);
    EXPECT(x.n == 132u + 28u + 4u);                /* 164 B: only k=1 closes */

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 1);                  /* derived, not 8 */
    EXPECT(a.hdr.frames == 1);
    EXPECT(a.trailing == 0);
    arc_art_frame f;
    EXPECT(arc_art_frame_header(&a, 0, &f) == ARC_FMT_OK && f.width == 2 && f.data_size == 4);
    EXPECT(arc_art_frame_header(&a, 1, &f) == ARC_FMT_ERANGE);
    uint8_t out[4] = {0};
    EXPECT(arc_art_decode_frame(&a, 0, out, sizeof out) == ARC_FMT_OK);
    EXPECT(out[0] == 1 && out[3] == 4);
    free(x.b);
}

static void t_art_static_no_closing_k(void)   /* B-101 / D-117: Static, no k closes -> lenient OK */
{
    /* A well-formed 8-direction Static file plus ONE stray trailing byte: no k in
     * 1..8 makes the frame-header+blob walk end exactly at EOF. Under D-117,
     * k=1 layout fits inside the file, so it opens with rotations=1, trailing=225,
     * static_lenient=1, and its frame decodes successfully. */
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 4, 4, 4, 4, 4, 4, 4, 4 };
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x, 2, 2, 4); }
    for (int d = 0; d < 8; d++) { uint8_t px[4] = { 1, 1, 1, 1 }; bput(&x, px, 4); }
    uint8_t stray = 0x55; bput(&x, &stray, 1);     /* breaks exact byte accounting */

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 1);
    EXPECT(a.hdr.frames == 1);
    EXPECT(a.trailing == 225);
    EXPECT(a.static_lenient == 1);
    uint8_t out[4] = {0};
    EXPECT(arc_art_decode_frame(&a, 0, out, sizeof out) == ARC_FMT_OK);
    EXPECT(out[0] == 2 && out[1] == 0);
    free(x.b);

    /* Also verify a dedicated k=1 fixture with trailing bytes decodes its pixel blob */
    buf y = {0};
    put_header(&y, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&y);
    put_frame_hdr(&y, 2, 2, 4);
    uint8_t px[4] = { 1, 2, 3, 4 };
    bput(&y, px, 4);
    for (int i = 0; i < 50; i++) { uint8_t tr = 0xEE; bput(&y, &tr, 1); }
    arc_art ay;
    EXPECT(arc_art_open(y.b, y.n, &ay) == ARC_FMT_OK);
    EXPECT(ay.hdr.rotations == 1);
    EXPECT(ay.hdr.frames == 1);
    EXPECT(ay.trailing == 50);
    EXPECT(ay.static_lenient == 1);
    EXPECT(arc_art_decode_frame(&ay, 0, out, sizeof out) == ARC_FMT_OK);
    EXPECT(out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 4);
    free(y.b);
}

static void t_art_static_lenient_decode(void)
{
    buf x = {0}, zero = {0};
    int32_t pal[4] = {0};
    uint32_t ds[8] = {16, 16, 16, 16, 16, 16, 16, 16};
    uint8_t px[16], out[16];
    for (unsigned i = 0; i < sizeof px; i++) { px[i] = (uint8_t)(i + 1); }
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_frame_hdr(&x, 4, 4, sizeof px);
    bput(&x, px, sizeof px);
    bzeros(&x, 200);

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 1 && a.static_lenient == 1 && a.trailing == 200);
    EXPECT(arc_art_decode_frame(&a, 0, out, sizeof out) == ARC_FMT_OK);
    EXPECT(memcmp(out, px, sizeof px) == 0);
    EXPECT(arc_art_open(x.b, 132 + 28 + sizeof px - 1, &a) == ARC_FMT_ETRUNC);
    put_header(&zero, ARC_ART_FLAG_STATIC, 8, pal, 0, ds);
    EXPECT(arc_art_open(zero.b, zero.n, &a) == ARC_FMT_EDIRS);
    free(zero.b);
    free(x.b);
}

static void t_art_nonstatic_trailing_decode(void)
{
    buf x = {0};
    int32_t pal[4] = {0};
    uint32_t ds[8] = {4, 4, 4, 4, 4, 4, 4, 4};
    put_header(&x, 0, 8, pal, 1, ds);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x, 2, 2, 4); }
    for (int d = 0; d < 8; d++) {
        uint8_t px[4] = {(uint8_t)(d + 1), 2, 3, 4};
        bput(&x, px, sizeof px);
    }
    bzeros(&x, 7);
    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 8 && a.trailing == 7 && a.static_lenient == 0);
    for (uint32_t d = 0; d < 8; d++) {
        uint8_t out[4] = {0};
        uint8_t expected[4] = {(uint8_t)(d + 1), 2, 3, 4};
        EXPECT(arc_art_decode_frame(&a, d, out, sizeof out) == ARC_FMT_OK);
        EXPECT(memcmp(out, expected, sizeof out) == 0);
    }
    free(x.b);
}

static void t_art_static_k3(void)   /* B-101: Static closing uniquely at k=3 */
{
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 4, 4, 4, 0, 0, 0, 0, 0 };
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x);
    for (int d = 0; d < 3; d++) { put_frame_hdr(&x, 2, 2, 4); }
    for (int d = 0; d < 3; d++) { uint8_t px[4] = { (uint8_t)(d + 1), 2, 3, 4 }; bput(&x, px, 4); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 3);
    EXPECT(a.hdr.frames == 3);
    EXPECT(a.trailing == 0);
    EXPECT(a.static_lenient == 0);
    for (uint32_t i = 0; i < 3; i++) {
        uint8_t out[4] = {0};
        EXPECT(arc_art_decode_frame(&a, i, out, sizeof out) == ARC_FMT_OK);
        EXPECT(out[0] == (uint8_t)(i + 1));
    }
    free(x.b);
}

static void t_art_static_k1_overrun(void)   /* B-101 / D-117: k=1 layout overruns -> ETRUNC */
{
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 20, 0, 0, 0, 0, 0, 0, 0 };
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x);
    put_frame_hdr(&x, 2, 2, 20);   /* needs 20 bytes for blob */
    uint8_t px[5] = { 1, 2, 3, 4, 5 };
    bput(&x, px, 5);               /* truncated: only 5 bytes provided */

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_ETRUNC);
    free(x.b);
}

static void t_art_overflow_guards(void)
{
    /* Static with huge frame_count causing header size overflow */
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };
    uint32_t ds[8] = { 0 };
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 0xFFFFFFFFu, ds);
    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_ETRUNC);
    free(x.b);

    /* Non-Static with frame_count overflow: 8 * 0x20000000 > 32-bit */
    buf x2 = {0};
    put_header(&x2, 0, 8, pal, 0x20000000u, ds);
    EXPECT(arc_art_open(x2.b, x2.n, &a) == ARC_FMT_ERANGE);
    free(x2.b);
}

static void t_art_static_ambiguous_k(void)   /* B-076: frameCount 0 ties every k */
{
    /* With frameCount == 0 every candidate k stores zero frames and ties at the
     * frame-header table offset, so k cannot be resolved: ARC_FMT_EDIRS, not a
     * silent zero-frame "success". */
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 0, ds);   /* frameCount 0 */
    put_blue_palette(&x);                                 /* file ends at the table */

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_EDIRS);
    free(x.b);
}

static void t_art_2(void)   /* RLE run + literal, 8x1 (8 stored directions) */
{
    buf x = {0};
    int32_t pal[4] = { 0, 0, 0, 0 };          /* no palette block */
    uint32_t ds[8] = { 7, 7, 7, 7, 7, 7, 7, 7 };
    put_header(&x, 0, 8, pal, 1, ds);         /* 8 directions x 1 frame */
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x, 8, 1, 7); }
    for (int d = 0; d < 8; d++) {
        uint8_t blob[7] = { 0x04, 0x07, 0x82, 0x09, 0x0A, 0x02, 0x0B };
        bput(&x, blob, 7);
    }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.frames == 8);
    EXPECT(a.hdr.palette_count == 0);
    uint8_t want[8] = { 7, 7, 7, 7, 9, 10, 11, 11 };
    for (uint32_t i = 0; i < 8; i++) {         /* every direction decodes the row */
        uint8_t out[8] = {0};
        EXPECT(arc_art_decode_frame(&a, i, out, sizeof out) == ARC_FMT_OK);
        EXPECT(memcmp(out, want, 8) == 0);
    }
    free(x.b);
}

static void t_art_3(void)   /* 8-direction critter, frameCount=2 -> 16 frames */
{
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 2, 2, 2, 2, 2, 2, 2, 2 };  /* 2 frames x 1 byte each dir */
    put_header(&x, ARC_ART_FLAG_CRITTER, 8, pal, 2, ds);
    put_blue_palette(&x);
    for (int i = 0; i < 16; i++) { put_frame_hdr(&x, 1, 1, 1); }  /* headers first */
    for (int i = 0; i < 16; i++) { uint8_t v = (uint8_t)i; bput(&x, &v, 1); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.rotations == 8);
    EXPECT(a.hdr.frames == 16);
    for (uint32_t i = 0; i < 16; i++) {       /* file-order decode (no A6 assumption) */
        uint8_t out = 0xAA;
        EXPECT(arc_art_decode_frame(&a, i, &out, 1) == ARC_FMT_OK);
        EXPECT(out == (uint8_t)i);
    }
    free(x.b);
}

static void t_art_4(void)   /* absent palette slots: [7,0,4,0] -> 2 blocks */
{
    buf x = {0};
    int32_t pal[4] = { 7, 0, 4, 0 };
    uint32_t ds[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x);                     /* slot 0 */
    put_blue_palette(&x);                     /* slot 2 */
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x, 1, 1, 1); }
    for (int d = 0; d < 8; d++) { uint8_t px = 1; bput(&x, &px, 1); }

    arc_art a;
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    EXPECT(a.hdr.palette_count == 2);
    EXPECT(a.palette_present[0] && a.palette_present[2]);
    EXPECT(!a.palette_present[1] && !a.palette_present[3]);
    EXPECT(a.frame_hdr_off == 132u + 2u * 1024u);
    uint32_t argb[256];
    EXPECT(arc_art_palette(&a, 0, argb) == ARC_FMT_OK);
    EXPECT(arc_art_palette(&a, 2, argb) == ARC_FMT_OK);
    EXPECT(arc_art_palette(&a, 1, argb) == ARC_FMT_ERANGE);
    free(x.b);
}

static void t_truncation_and_corrupt(void)
{
    /* Build a valid NON-static 8-direction buffer, then truncate at many lengths.
     * Non-static art always stores 8 directions, so every proper prefix fails
     * (unlike Static, where B-076's k-derivation can accept a prefix that
     * happens to close at a smaller k — see t_art_static_no_closing_k). */
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 4, 4, 4, 4, 4, 4, 4, 4 };
    put_header(&x, ARC_ART_FLAG_CRITTER, 8, pal, 1, ds);
    put_blue_palette(&x);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x, 2, 2, 4); }
    for (int d = 0; d < 8; d++) { uint8_t px[4] = { 1, 1, 1, 1 }; bput(&x, px, 4); }

    arc_art a;
    for (size_t cut = 0; cut < x.n; cut++) {   /* every prefix must be rejected */
        EXPECT(arc_art_open(x.b, cut, &a) != ARC_FMT_OK);
    }
    EXPECT(arc_art_open(x.b, x.n, &a) == ARC_FMT_OK);
    free(x.b);

    /* Over-sized blob: dataSize > w*h must be rejected as a codec error (§5). */
    buf y = {0};
    int32_t pal0[4] = { 0, 0, 0, 0 };
    uint32_t ds2[8] = { 5, 5, 5, 5, 5, 5, 5, 5 };
    put_header(&y, ARC_ART_FLAG_STATIC, 8, pal0, 1, ds2);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&y, 2, 2, 5); }   /* 5 > 4 */
    for (int d = 0; d < 8; d++) { uint8_t blob[5] = { 1, 2, 3, 4, 5 }; bput(&y, blob, 5); }
    arc_art ay;
    EXPECT(arc_art_open(y.b, y.n, &ay) == ARC_FMT_OK);
    uint8_t out[4];
    EXPECT(arc_art_decode_frame(&ay, 0, out, sizeof out) == ARC_FMT_ECODEC);
    free(y.b);

    /* RLE blob that ends before producing w*h indices: codec error, not crash. */
    buf z = {0};
    uint32_t ds4[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    put_header(&z, ARC_ART_FLAG_STATIC, 8, pal0, 1, ds4);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&z, 8, 1, 1); }   /* need 8 px, blob 1 B */
    for (int d = 0; d < 8; d++) { uint8_t one = 0x85; bput(&z, &one, 1); }  /* literal 5, no data */
    arc_art az;
    EXPECT(arc_art_open(z.b, z.n, &az) == ARC_FMT_OK);
    uint8_t o8[8];
    EXPECT(arc_art_decode_frame(&az, 0, o8, sizeof o8) == ARC_FMT_ECODEC);
    free(z.b);
}

static void fuzz(void)
{
    /* Feed structured-ish random bytes; the reader must never over-read or
     * crash (run under ASan in ci-local), only return error codes. */
    uint32_t seed = 0x5a02u;
    uint8_t b[512];
    for (int it = 0; it < 20000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); }
        seed = seed * 1103515245u + 12345u;
        arc_art a;
        if (arc_art_open(b, n, &a) == ARC_FMT_OK) {
            for (uint32_t f = 0; f < a.hdr.frames && f < 64; f++) {
                arc_art_frame fh;
                if (arc_art_frame_header(&a, f, &fh) != ARC_FMT_OK) { continue; }
                uint64_t px = (uint64_t)fh.width * fh.height;
                if (px > sizeof b) { continue; }      /* skip huge; bounded decode */
                uint8_t out[512];
                arc_art_decode_frame(&a, f, out, px);
            }
            for (int s = 0; s < 4; s++) { uint32_t argb[256]; arc_art_palette(&a, s, argb); }
        }
    }
}

static void t_art_probe(void)
{
    /* 1. Static 8-direction with identical headers and identical blobs */
    buf x = {0};
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 4, 4, 4, 4, 4, 4, 4, 4 };
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x, 2, 2, 4); }
    for (int d = 0; d < 8; d++) {
        uint8_t px[4] = { 1, 2, 3, 4 };
        bput(&x, px, 4);
    }
    arc_art_probe_info info;
    EXPECT(arc_art_probe(x.b, x.n, &info) == ARC_FMT_OK);
    EXPECT(info.is_static == 1);
    EXPECT(info.closing_k == 8);
    EXPECT(info.is_mismatch == 0);
    EXPECT(info.static_k_gt_1 == 1);
    EXPECT(info.headers_identical == 1);
    EXPECT(info.blobs_identical == 1);
    EXPECT(info.all_identical == 1);
    EXPECT(info.oversized_frames == 0);
    free(x.b);

    /* 2. Static 8-direction with non-identical blobs */
    buf x2 = {0};
    put_header(&x2, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x2);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x2, 2, 2, 4); }
    for (int d = 0; d < 8; d++) {
        uint8_t px[4] = { (uint8_t)d, 2, 3, 4 };
        bput(&x2, px, 4);
    }
    EXPECT(arc_art_probe(x2.b, x2.n, &info) == ARC_FMT_OK);
    EXPECT(info.static_k_gt_1 == 1);
    EXPECT(info.headers_identical == 1);
    EXPECT(info.blobs_identical == 0);
    EXPECT(info.all_identical == 0);
    free(x2.b);

    /* 3. Static with no closing k (extra trailing byte) */
    buf x3 = {0};
    put_header(&x3, ARC_ART_FLAG_STATIC, 8, pal, 1, ds);
    put_blue_palette(&x3);
    for (int d = 0; d < 8; d++) { put_frame_hdr(&x3, 2, 2, 4); }
    for (int d = 0; d < 8; d++) {
        uint8_t px[4] = { 1, 1, 1, 1 };
        bput(&x3, px, 4);
    }
    uint8_t extra = 0xAA;
    bput(&x3, &extra, 1);
    EXPECT(arc_art_probe(x3.b, x3.n, &info) == ARC_FMT_OK);
    EXPECT(info.is_static == 1);
    EXPECT(info.closing_k == 0);
    EXPECT(info.is_mismatch == 1);
    EXPECT(info.frame_count == 1);
    EXPECT(info.palette_count == 1);
    EXPECT(info.best_k == 8);
    EXPECT(info.remaining_bytes == 1);
    EXPECT(info.rem_bucket_256 == 0);
    EXPECT(info.static_lenient == 1);
    EXPECT(info.static_trailing == 225);
    EXPECT(info.static_trailing_256 == 0);
    EXPECT(info.static_overrun_k1 == 0);
    EXPECT(info.static_zero_frames == 0);
    free(x3.b);

    /* 4. Non-static with mismatch */
    buf x4 = {0};
    uint32_t ds_non[8] = { 4, 0, 0, 0, 0, 0, 0, 0 };
    put_header(&x4, 0, 8, pal, 1, ds_non);
    put_blue_palette(&x4);
    put_frame_hdr(&x4, 2, 2, 4);
    uint8_t px4[4] = { 1, 1, 1, 1 };
    bput(&x4, px4, 4);
    bput(&x4, &extra, 1);
    EXPECT(arc_art_probe(x4.b, x4.n, &info) == ARC_FMT_OK);
    EXPECT(info.is_static == 0);
    EXPECT(info.is_mismatch == 1);
    EXPECT(info.remaining_bytes == 1);
    free(x4.b);

    /* 5. Oversized frames */
    buf x5 = {0};
    uint32_t ds_over[8] = { 5, 0, 0, 0, 0, 0, 0, 0 };
    put_header(&x5, 0, 8, pal, 1, ds_over);
    put_blue_palette(&x5);
    put_frame_hdr(&x5, 2, 2, 5);
    uint8_t px5[5] = { 1, 2, 3, 4, 5 };
    bput(&x5, px5, 5);
    EXPECT(arc_art_probe(x5.b, x5.n, &info) == ARC_FMT_OK);
    EXPECT(info.oversized_frames == 1);
    free(x5.b);

    /* 6. Static overrun */
    buf x6 = {0};
    uint32_t ds6[8] = { 20, 0, 0, 0, 0, 0, 0, 0 };
    put_header(&x6, ARC_ART_FLAG_STATIC, 8, pal, 1, ds6);
    put_blue_palette(&x6);
    put_frame_hdr(&x6, 2, 2, 20);
    for (int i = 0; i < 5; i++) { uint8_t b = 1; bput(&x6, &b, 1); }
    EXPECT(arc_art_probe(x6.b, x6.n, &info) == ARC_FMT_OK);
    EXPECT(info.is_static == 1);
    EXPECT(info.closing_k == 0);
    EXPECT(info.static_lenient == 0);
    EXPECT(info.static_overrun_k1 == 1);
    EXPECT(info.static_overrun_bytes == 15);
    EXPECT(info.static_overrun_has_oversized == 1);
    free(x6.b);

    /* 7. Static frameCount 0 */
    buf x7 = {0};
    uint32_t ds7[8] = { 0 };
    put_header(&x7, ARC_ART_FLAG_STATIC, 8, pal, 0, ds7);
    put_blue_palette(&x7);
    uint8_t stray = 1; bput(&x7, &stray, 1);
    EXPECT(arc_art_probe(x7.b, x7.n, &info) == ARC_FMT_OK);
    EXPECT(info.is_static == 1);
    EXPECT(info.closing_k == 0);
    EXPECT(info.static_zero_frames == 1);
    EXPECT(info.static_lenient == 0);
    EXPECT(info.static_overrun_k1 == 0);
    free(x7.b);

    /* 8. Static overrun with header data_size sum match */
    buf x8 = {0};
    uint32_t ds8[8] = { 5, 5, 0, 0, 0, 0, 0, 0 };
    put_header(&x8, ARC_ART_FLAG_STATIC, 8, pal, 1, ds8);
    put_blue_palette(&x8);
    put_frame_hdr(&x8, 2, 2, 20);
    for (int i = 0; i < 10; i++) { uint8_t b = 1; bput(&x8, &b, 1); }
    EXPECT(arc_art_probe(x8.b, x8.n, &info) == ARC_FMT_OK);
    EXPECT(info.static_overrun_k1 == 1);
    EXPECT(info.static_overrun_hdr_ds_matches == 1);
    free(x8.b);
}

static void t_art_probe_b102(void)
{
    /* B-102 (a): k=1 overrun walk sums all frames rather than stopping at the first overflowing frame */
    int32_t pal[4] = { 1, 0, 0, 0 };
    uint32_t ds[8] = { 50, 0, 0, 0, 0, 0, 0, 0 };
    buf x = {0};
    put_header(&x, ARC_ART_FLAG_STATIC, 8, pal, 2, ds);
    put_blue_palette(&x);
    put_frame_hdr(&x, 2, 2, 20);
    put_frame_hdr(&x, 2, 2, 30);
    /* 10 bytes of payload (out of 50 total required: 20 + 30) */
    for (int i = 0; i < 10; i++) { uint8_t b = 1; bput(&x, &b, 1); }
    arc_art_probe_info info;
    EXPECT(arc_art_probe(x.b, x.n, &info) == ARC_FMT_OK);
    EXPECT(info.is_static == 1);
    EXPECT(info.closing_k == 0);
    EXPECT(info.static_overrun_k1 == 1);
    /* Prior to B-102 fix, walk stopped on frame 0 at overrun 10 bytes.
     * Fixed probe sums both frames: (20 + 30) - 10 = 40 bytes overrun. */
    EXPECT(info.static_overrun_bytes == 40);
    free(x.b);

    /* B-102 (a): tab > len checked before frame_count == 0 bucket (matching arc_art_open) */
    buf x2 = {0};
    uint32_t ds2[8] = { 0 };
    put_header(&x2, ARC_ART_FLAG_STATIC, 8, pal, 0, ds2);
    /* x2 has only header (132 bytes) + 10 bytes of palette (142 bytes total, < 1156 tab) */
    for (int i = 0; i < 10; i++) { uint8_t b = 0; bput(&x2, &b, 1); }
    EXPECT(x2.n == 142);
    EXPECT(arc_art_probe(x2.b, x2.n, &info) == ARC_FMT_OK);
    EXPECT(info.is_static == 1);
    EXPECT(info.closing_k == 0);
    EXPECT(info.static_zero_frames == 0);
    EXPECT(info.static_overrun_k1 == 1);
    EXPECT(info.static_overrun_bytes == 1156 - 142);
    free(x2.b);
}

int main(void)
{
    t_art_1();
    t_art_static_multiframe();
    t_art_static_k1();
    t_art_static_k3();
    t_art_static_no_closing_k();
    t_art_static_lenient_decode();
    t_art_nonstatic_trailing_decode();
    t_art_static_k1_overrun();
    t_art_static_ambiguous_k();
    t_art_overflow_guards();
    t_art_2();
    t_art_3();
    t_art_4();
    t_art_probe();
    t_art_probe_b102();
    t_truncation_and_corrupt();
    fuzz();
    if (fails) { printf("test_fmt_art: %d FAILED\n", fails); return 1; }
    printf("test_fmt_art: OK\n");
    return 0;
}
