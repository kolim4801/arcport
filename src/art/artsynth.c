/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Procedural ART fixture generator — see artsynth.h. Mirrors the on-disk layout
 * the ART reader (src/fmt/art.c, docs/spec/fmt-art.md SA-02) expects. */
#include "art/artsynth.h"

#include <stdlib.h>
#include <string.h>

#define ART_HEADER   132u
#define ART_PALETTE  1024u
#define ART_FRAMEHDR 28u
#define ART_FLAG_STATIC 0x1u

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;  p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

uint8_t *arc_art_synth(uint32_t frames, uint32_t w, uint32_t h, size_t *out_len)
{
    if (out_len) { *out_len = 0; }
    if (frames == 0 || w == 0 || h == 0) { return NULL; }

    uint64_t px = (uint64_t)w * h;                 /* bytes per raw frame */
    /* data_size is u32 on disk; check before narrowing or multiplying. */
    if (px > UINT32_MAX || px > SIZE_MAX - ART_FRAMEHDR) { return NULL; }
    size_t per_frame = ART_FRAMEHDR + (size_t)px;
    size_t base = ART_HEADER + ART_PALETTE;
    if (frames > (SIZE_MAX - base) / per_frame) { return NULL; }
    size_t total = base + (size_t)frames * per_frame;

    uint8_t *buf = (uint8_t *)calloc(1, (size_t)total);
    if (!buf) { return NULL; }

    /* Header (SA-02 §2.1). Static with one palette slot and `frames` frames. */
    wr_u32(buf + 0x00, ART_FLAG_STATIC);
    wr_u32(buf + 0x04, 10u);        /* frame_rate (informational) */
    wr_u32(buf + 0x08, 8u);         /* rotation_count on disk (informational) */
    wr_u32(buf + 0x0C, 1u);         /* palette_id[0] present */
    /* palette_id[1..3] = 0 (absent), action_frame = 0 (already zeroed) */
    wr_u32(buf + 0x20, frames);     /* frame_count */

    /* Palette block: 256 BGRA entries. Index 0 is the transparency colour. */
    uint8_t *pal = buf + ART_HEADER;
    for (int i = 0; i < 256; i++) {
        pal[i * 4 + 0] = (uint8_t)(i);       /* B */
        pal[i * 4 + 1] = (uint8_t)(i * 2);   /* G */
        pal[i * 4 + 2] = (uint8_t)(i * 3);   /* R */
        pal[i * 4 + 3] = (uint8_t)(i ? 255 : 0); /* A (index 0 transparent) */
    }

    /* Frame-header table, then the raw pixel blobs, in file order. */
    uint8_t *fhdr = pal + ART_PALETTE;
    uint8_t *pix  = fhdr + (size_t)frames * ART_FRAMEHDR;
    for (uint32_t f = 0; f < frames; f++) {
        uint8_t *fh = fhdr + (size_t)f * ART_FRAMEHDR;
        wr_u32(fh + 0x00, w);
        wr_u32(fh + 0x04, h);
        wr_u32(fh + 0x08, (uint32_t)px); /* data_size == w*h => raw (SA-02 §5) */
        /* center/delta left 0 */
        uint8_t *blob = pix + (size_t)f * (size_t)px;
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                blob[(size_t)y * w + x] = (uint8_t)((x + y + f) & 0xFF);
            }
        }
    }

    if (out_len) { *out_len = (size_t)total; }
    return buf;
}
