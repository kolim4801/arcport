/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ART reader. See art.h and docs/spec/fmt-art.md (SA-02). */
#include "fmt/art.h"

#include <string.h>

#include "fmt/fmt.h"

#define ART_HEADER   132u
#define ART_PALETTE  1024u   /* 256 entries x 4 bytes BGRA */
#define ART_FRAMEHDR 28u

/* Little-endian byte-wise reads (no unaligned casts, SA-02 "integers LE"). */
static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int32_t rd_i32(const uint8_t *p) { return (int32_t)rd_u32(p); }

/* Read the 28-byte frame header at file offset `off` (already bounds-checked). */
static void read_frame_hdr(const uint8_t *p, arc_art_frame *f)
{
    f->width     = rd_u32(p + 0x00);
    f->height    = rd_u32(p + 0x04);
    f->data_size = rd_u32(p + 0x08);
    f->center_x  = rd_i32(p + 0x0C);
    f->center_y  = rd_i32(p + 0x10);
    f->delta_x   = rd_i32(p + 0x14);
    f->delta_y   = rd_i32(p + 0x18);
}

int arc_art_open(const uint8_t *buf, size_t len, arc_art *a)
{
    if (!buf || !a) { return ARC_FMT_EINVAL; }
    if (len < ART_HEADER) { return ARC_FMT_ETRUNC; }

    memset(a, 0, sizeof *a);
    a->buf = buf;
    a->len = len;

    arc_art_header *h = &a->hdr;
    h->flags          = rd_u32(buf + 0x00);
    h->frame_rate     = rd_u32(buf + 0x04);
    h->rotation_count = rd_u32(buf + 0x08);
    for (int i = 0; i < 4; i++) { h->palette_id[i] = rd_i32(buf + 0x0C + i * 4); }
    h->action_frame   = rd_u32(buf + 0x1C);
    h->frame_count    = rd_u32(buf + 0x20);
    memcpy(h->palette_data1, buf + 0x24, 32);
    for (int i = 0; i < 8; i++) { h->data_size[i] = rd_u32(buf + 0x44 + i * 4); }
    memcpy(h->palette_data2, buf + 0x64, 32);

    /* Palette blocks: one 1024-byte block per non-zero slot, in slot order. */
    size_t off = ART_HEADER;
    h->palette_count = 0;
    for (int s = 0; s < 4; s++) {
        if (h->palette_id[s] != 0) {
            if (off > len || ART_PALETTE > len - off) { return ARC_FMT_ETRUNC; }
            a->palette_present[s] = 1;
            a->palette_off[s]     = off;
            off += ART_PALETTE;
            h->palette_count++;
        }
    }
    a->frame_hdr_off = off;   /* frame-header table begins just after palettes */

    /* --- stored blob-direction count (SA-02 §2.1/§2.4, §12.1; impl B-076) ---
     * For Static art the DERIVED stored-direction count may differ from the 8
     * populated per-direction dataSize totals: the real install carries 8
     * populated totals yet the 8-direction walk reports truncation (B-067/§12.1
     * H-ART-1). So for Static we no longer hard-code 8 — we derive the stored
     * direction count k in 1..8 as the UNIQUE value whose frame-header-table +
     * blob walk ends EXACTLY at EOF (byte accounting closes). The frame headers
     * and blobs are the first k*frameCount in file order; k is file-order only,
     * with no (rotation,frame) accessor (A6 unsettled). The layout end is
     * strictly increasing in k (each extra frame adds >= ART_FRAMEHDR bytes),
     * so at most one k closes — except when frameCount == 0, where every k ties
     * at frame_hdr_off; no closing k or a tie is a parse failure (ARC_FMT_EDIRS). */
    if (h->flags & ARC_ART_FLAG_STATIC) {
        if (h->frame_count == 0) {
            return ARC_FMT_EDIRS;
        }
        unsigned matches = 0, kfound = 0;
        for (unsigned k = 1; k <= 8; k++) {
            unsigned long long frames = (unsigned long long)k * h->frame_count;
            if (frames > 0xFFFFFFFFull) { continue; }              /* 32-bit frame space */
            unsigned long long hdr_bytes = frames * ART_FRAMEHDR;
            if (hdr_bytes > (unsigned long long)(len - off)) { break; }  /* bigger k only grows */
            unsigned long long end = off + hdr_bytes;
            int fits = 1;
            for (unsigned long long i = 0; i < frames; i++) {
                end += rd_u32(buf + off + (size_t)i * ART_FRAMEHDR + 0x08);
                if (end > len) { fits = 0; break; }
            }
            if (fits && end == len) { matches++; kfound = k; }
        }
        if (matches == 1) {
            h->rotations = kfound;
            a->static_lenient = 0;
        } else {
            /* D-117 (B-101): no closing k. Evaluate k=1 layout (frameCount headers + blobs). */
            unsigned long long frames = (unsigned long long)h->frame_count;
            if (frames > 0xFFFFFFFFull) { return ARC_FMT_ERANGE; }
            unsigned long long hdr_bytes = frames * ART_FRAMEHDR;
            if (hdr_bytes > (unsigned long long)(len - off)) { return ARC_FMT_ETRUNC; }
            unsigned long long end = off + hdr_bytes;
            for (unsigned long long i = 0; i < frames; i++) {
                end += rd_u32(buf + off + (size_t)i * ART_FRAMEHDR + 0x08);
                if (end > len) { return ARC_FMT_ETRUNC; }
            }
            /* k=1 layout fits within the file (end <= len). */
            h->rotations = 1u;
            a->static_lenient = 1;
        }
    } else {
        /* Non-Static stores all 8 directions (rotationCount histograms 8, SA-02
         * §2.1). Behaviour unchanged from the pre-B-076 reader: validate the
         * 8-direction layout fits and record any trailing remainder (lenient
         * until B-053/B-054). */
        h->rotations = 8u;
    }

    /* frames = rotations * frame_count, computed in 64-bit to avoid overflow. */
    unsigned long long frames = (unsigned long long)h->rotations * h->frame_count;
    if (frames > 0xFFFFFFFFull) { return ARC_FMT_ERANGE; }
    h->frames = (uint32_t)frames;

    /* Frame-header table: frames * 28 bytes, all before any pixel data. */
    unsigned long long hdr_bytes = frames * ART_FRAMEHDR;
    if (hdr_bytes > (unsigned long long)(len - off)) { return ARC_FMT_ETRUNC; }
    off += (size_t)hdr_bytes;
    a->pixel_off = off;

    /* Walk the frame headers once to validate that every pixel blob fits inside
     * the buffer in file order (correct under either A6 interleave). */
    unsigned long long pixels_end = a->pixel_off;
    for (uint32_t i = 0; i < h->frames; i++) {
        arc_art_frame f;
        read_frame_hdr(buf + a->frame_hdr_off + (size_t)i * ART_FRAMEHDR, &f);
        pixels_end += f.data_size;
        if (pixels_end > len) { return ARC_FMT_ETRUNC; }
    }
    a->trailing = len - (size_t)pixels_end;
    return ARC_FMT_OK;
}

int arc_art_frame_header(const arc_art *a, uint32_t index, arc_art_frame *out)
{
    if (!a || !out) { return ARC_FMT_EINVAL; }
    if (index >= a->hdr.frames) { return ARC_FMT_ERANGE; }
    read_frame_hdr(a->buf + a->frame_hdr_off + (size_t)index * ART_FRAMEHDR, out);
    return ARC_FMT_OK;
}

int arc_art_palette(const arc_art *a, int slot, uint32_t *argb256)
{
    if (!a || !argb256) { return ARC_FMT_EINVAL; }
    if (slot < 0 || slot > 3 || !a->palette_present[slot]) { return ARC_FMT_ERANGE; }
    const uint8_t *p = a->buf + a->palette_off[slot];
    for (int i = 0; i < 256; i++) {
        uint8_t b = p[i * 4 + 0], g = p[i * 4 + 1], r = p[i * 4 + 2], al = p[i * 4 + 3];
        argb256[i] = (uint32_t)al << 24 | (uint32_t)r << 16 |
                     (uint32_t)g << 8  | (uint32_t)b;
    }
    return ARC_FMT_OK;
}

/* File offset of frame `index`'s pixel blob = pixel_off + Σ earlier data_sizes.
 * Walks headers in file order; bounds already validated by arc_art_open. */
static size_t blob_offset(const arc_art *a, uint32_t index)
{
    size_t off = a->pixel_off;
    for (uint32_t i = 0; i < index; i++) {
        off += rd_u32(a->buf + a->frame_hdr_off + (size_t)i * ART_FRAMEHDR + 0x08);
    }
    return off;
}

int arc_art_frame_index(const arc_art *a, uint32_t stored_dir, uint32_t frame,
                        uint32_t *out)
{
    if (!a || !out) { return ARC_FMT_EINVAL; }
    if (stored_dir >= a->hdr.rotations || a->hdr.frame_count == 0 ||
        frame >= a->hdr.frame_count) {
        return ARC_FMT_ERANGE;
    }
    /* Rotation-major (ARC-14, §1): each stored direction's frames are
     * contiguous in file order. No overflow: open() already validated
     * frames = rotations * frame_count, and both factors are in range. */
    *out = stored_dir * a->hdr.frame_count + frame;
    return ARC_FMT_OK;
}

int arc_art_decode_blob(const arc_art_frame *f,
                        const uint8_t *blob, size_t blob_len,
                        uint8_t *out, size_t outlen)
{
    if (!f || !out || (f->data_size > 0 && !blob)) { return ARC_FMT_EINVAL; }
    if (blob_len < f->data_size) { return ARC_FMT_ETRUNC; }

    unsigned long long pixels = (unsigned long long)f->width * f->height;
    if (pixels > outlen) { return ARC_FMT_ETRUNC; }

    size_t len = f->data_size;
    if (f->data_size == pixels) {               /* raw: one byte per pixel */
        if (pixels) { memcpy(out, blob, (size_t)pixels); }
        return ARC_FMT_OK;
    }
    if ((unsigned long long)f->data_size > pixels) {
        return ARC_FMT_ECODEC;                  /* over-sized blob: invalid (§5) */
    }

    /* RLE: produce exactly `pixels` indices with checked reads (SA-02 §5). */
    size_t ip = 0, op = 0;
    while ((unsigned long long)op < pixels) {
        if (ip >= len) { return ARC_FMT_ECODEC; }        /* need a control byte */
        uint8_t c = blob[ip++];
        uint32_t count = c & 0x7Fu;
        if (count > pixels - op) { return ARC_FMT_ECODEC; }
        if (!(c & 0x80u)) {                              /* run */
            if (ip >= len) { return ARC_FMT_ECODEC; }    /* fill byte */
            uint8_t fill = blob[ip++];
            if (count) { memset(out + op, fill, count); }
            op += count;
        } else {                                         /* literal */
            if (count > len - ip) { return ARC_FMT_ECODEC; }
            if (count) { memcpy(out + op, blob + ip, count); }
            ip += count;
            op += count;
        }
    }
    return ARC_FMT_OK;
}

int arc_art_decode_frame(const arc_art *a, uint32_t index,
                         uint8_t *out, size_t outlen)
{
    if (!a || !out) { return ARC_FMT_EINVAL; }
    if (index >= a->hdr.frames) { return ARC_FMT_ERANGE; }

    arc_art_frame f;
    read_frame_hdr(a->buf + a->frame_hdr_off + (size_t)index * ART_FRAMEHDR, &f);

    size_t blob_off = blob_offset(a, index);
    return arc_art_decode_blob(&f, a->buf + blob_off, f.data_size, out, outlen);
}

int arc_art_probe(const uint8_t *buf, size_t len, arc_art_probe_info *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    if (len < ART_HEADER) { return ARC_FMT_ETRUNC; }

    out->flags = rd_u32(buf + 0x00);
    out->is_static = (out->flags & ARC_ART_FLAG_STATIC) != 0;
    out->frame_count = rd_u32(buf + 0x20);

    for (int s = 0; s < 4; s++) {
        if (rd_i32(buf + 0x0C + s * 4) != 0) {
            out->palette_count++;
        }
    }
    size_t tab = ART_HEADER + (size_t)out->palette_count * ART_PALETTE;

    /* Determine closing_k */
    unsigned matches = 0, kfound = 0;
    for (unsigned k = out->is_static ? 1 : 8; k <= 8; k++) {
        unsigned long long frames = (unsigned long long)k * out->frame_count;
        if (frames > 0xFFFFFFFFull) { continue; }
        unsigned long long hdr_bytes = frames * ART_FRAMEHDR;
        if (tab > len || hdr_bytes > (unsigned long long)(len - tab)) { break; }
        unsigned long long end = tab + hdr_bytes;
        int fits = 1;
        for (unsigned long long i = 0; i < frames; i++) {
            end += rd_u32(buf + tab + (size_t)i * ART_FRAMEHDR + 0x08);
            if (end > len) { fits = 0; break; }
        }
        if (fits && end == len) { matches++; kfound = k; }
    }
    out->closing_k = (matches == 1) ? kfound : (matches ? 9 : 0);

    if (out->is_static) {
        out->is_mismatch = (out->closing_k < 1 || out->closing_k > 8);
    } else {
        out->is_mismatch = (out->closing_k != 8);
    }

    /* Determine best_k and remaining_bytes */
    unsigned best_k = 1;
    size_t max_end = 0;
    int found_fitting = 0;
    if (tab <= len) {
        for (unsigned k = 1; k <= 8; k++) {
            unsigned long long frames = (unsigned long long)k * out->frame_count;
            if (frames > 0xFFFFFFFFull) { continue; }
            unsigned long long hdr_bytes = frames * ART_FRAMEHDR;
            if (hdr_bytes > (unsigned long long)(len - tab)) { break; }
            unsigned long long end = tab + hdr_bytes;
            int fits = 1;
            for (unsigned long long i = 0; i < frames; i++) {
                end += rd_u32(buf + tab + (size_t)i * ART_FRAMEHDR + 0x08);
                if (end > len) { fits = 0; break; }
            }
            if (fits && end <= len) {
                if (!found_fitting || end > max_end) {
                    found_fitting = 1;
                    max_end = (size_t)end;
                    best_k = k;
                }
            }
        }
    }
    out->best_k = best_k;
    if (found_fitting && max_end <= len) {
        out->remaining_bytes = len - max_end;
    } else {
        out->remaining_bytes = 0;
    }
    out->rem_bucket_256 = (out->remaining_bytes / 256) * 256;

    /* D-117 (B-101): Aggregate diagnostics for Static files with no closing k */
    if (out->is_static && (out->closing_k < 1 || out->closing_k > 8)) {
        if (tab > len) {
            uint64_t req = (uint64_t)tab + (uint64_t)out->frame_count * ART_FRAMEHDR;
            out->static_overrun_k1 = 1;
            out->static_overrun_bytes = (size_t)(req - len);
            out->static_overrun_256 = (out->static_overrun_bytes / 256) * 256;
        } else if (out->frame_count == 0) {
            out->static_zero_frames = 1;
        } else {
            uint64_t frames = (uint64_t)out->frame_count;
            uint64_t hdr_bytes = frames * ART_FRAMEHDR;
            if (hdr_bytes > (uint64_t)(len - tab)) {
                out->static_overrun_k1 = 1;
                uint64_t diff = ((uint64_t)tab + hdr_bytes) - (uint64_t)len;
                out->static_overrun_bytes = (size_t)diff;
                out->static_overrun_256 = (out->static_overrun_bytes / 256) * 256;
            } else {
                size_t pixel_off = tab + (size_t)hdr_bytes;
                uint64_t end = (uint64_t)pixel_off;
                for (uint64_t i = 0; i < frames; i++) {
                    end += rd_u32(buf + tab + (size_t)i * ART_FRAMEHDR + 0x08);
                }
                if (end <= (uint64_t)len) {
                    out->static_lenient = 1;
                    out->static_trailing = len - (size_t)end;
                    out->static_trailing_256 = (out->static_trailing / 256) * 256;
                } else {
                    out->static_overrun_k1 = 1;
                    out->static_overrun_bytes = (size_t)(end - len);
                    out->static_overrun_256 = (out->static_overrun_bytes / 256) * 256;
                }
            }
            if (out->static_overrun_k1) {
                uint64_t sum_ds = 0;
                for (int i = 0; i < 8; i++) {
                    sum_ds += rd_u32(buf + 0x44 + (size_t)i * 4);
                }
                if (hdr_bytes <= (uint64_t)(len - tab)) {
                    size_t pixel_off = tab + (size_t)hdr_bytes;
                    if ((uint64_t)(len - pixel_off) == sum_ds) {
                        out->static_overrun_hdr_ds_matches = 1;
                    }
                }
                size_t avail_frames = (len - tab) / ART_FRAMEHDR;
                size_t check_n = out->frame_count < avail_frames ? out->frame_count : avail_frames;
                for (size_t i = 0; i < check_n; i++) {
                    uint32_t w = rd_u32(buf + tab + i * ART_FRAMEHDR + 0x00);
                    uint32_t h = rd_u32(buf + tab + i * ART_FRAMEHDR + 0x04);
                    uint32_t ds = rd_u32(buf + tab + i * ART_FRAMEHDR + 0x08);
                    if ((unsigned long long)ds > (unsigned long long)w * h) {
                        out->static_overrun_has_oversized = 1;
                        break;
                    }
                }
            }
        }
    }

    /* Count oversized frames */
    if (tab <= len) {
        size_t avail_frames = (len - tab) / ART_FRAMEHDR;
        unsigned long long check_frames = 0;
        if (out->is_static) {
            unsigned k = (out->closing_k >= 1 && out->closing_k <= 8) ? out->closing_k : out->best_k;
            check_frames = (unsigned long long)k * out->frame_count;
        } else {
            check_frames = (unsigned long long)8 * out->frame_count;
        }
        if (check_frames > avail_frames) { check_frames = avail_frames; }
        for (unsigned long long i = 0; i < check_frames; i++) {
            uint32_t w = rd_u32(buf + tab + (size_t)i * ART_FRAMEHDR + 0x00);
            uint32_t h = rd_u32(buf + tab + (size_t)i * ART_FRAMEHDR + 0x04);
            uint32_t ds = rd_u32(buf + tab + (size_t)i * ART_FRAMEHDR + 0x08);
            if ((unsigned long long)ds > (unsigned long long)w * h) {
                out->oversized_frames++;
            }
        }
    }

    /* Equality for Static files with k > 1 */
    if (out->is_static && out->closing_k > 1 && out->closing_k <= 8) {
        out->static_k_gt_1 = 1;
        unsigned k = out->closing_k;
        uint32_t fc = out->frame_count;
        unsigned long long total_frames = (unsigned long long)k * fc;
        size_t pixel_off = tab + (size_t)total_frames * ART_FRAMEHDR;

        /* Direction-major comparison */
        int dir_headers_same = 1;
        size_t dir_hdr_bytes = (size_t)fc * ART_FRAMEHDR;
        for (unsigned d = 1; d < k; d++) {
            if (tab + (d + 1) * dir_hdr_bytes > len ||
                memcmp(buf + tab, buf + tab + d * dir_hdr_bytes, dir_hdr_bytes) != 0) {
                dir_headers_same = 0;
                break;
            }
        }

        int dir_blobs_same = 1;
        size_t dir0_blob_bytes = 0;
        for (uint32_t i = 0; i < fc; i++) {
            dir0_blob_bytes += rd_u32(buf + tab + (size_t)i * ART_FRAMEHDR + 0x08);
        }
        size_t cur_blob_off = pixel_off + dir0_blob_bytes;
        for (unsigned d = 1; d < k; d++) {
            size_t d_blob_bytes = 0;
            for (uint32_t i = 0; i < fc; i++) {
                d_blob_bytes += rd_u32(buf + tab + ((size_t)d * fc + i) * ART_FRAMEHDR + 0x08);
            }
            if (d_blob_bytes != dir0_blob_bytes || cur_blob_off + d_blob_bytes > len ||
                memcmp(buf + pixel_off, buf + cur_blob_off, dir0_blob_bytes) != 0) {
                dir_blobs_same = 0;
                break;
            }
            cur_blob_off += d_blob_bytes;
        }

        /* If fc > 1 and direction-major didn't match, check frame-interleaved */
        if (fc > 1 && (!dir_headers_same || !dir_blobs_same)) {
            int il_headers_same = 1;
            for (uint32_t f = 0; f < fc; f++) {
                const uint8_t *h0 = buf + tab + ((size_t)f * k + 0) * ART_FRAMEHDR;
                for (unsigned d = 1; d < k; d++) {
                    const uint8_t *hd = buf + tab + ((size_t)f * k + d) * ART_FRAMEHDR;
                    if (memcmp(h0, hd, ART_FRAMEHDR) != 0) {
                        il_headers_same = 0;
                        break;
                    }
                }
                if (!il_headers_same) { break; }
            }
            if (il_headers_same) {
                dir_headers_same = 1;
                /* Check interleaved blobs */
                int il_blobs_same = 1;
                size_t b_off = pixel_off;
                for (uint32_t f = 0; f < fc; f++) {
                    size_t frame_ds = rd_u32(buf + tab + ((size_t)f * k + 0) * ART_FRAMEHDR + 0x08);
                    const uint8_t *b0 = buf + b_off;
                    if (b_off + frame_ds > len) { il_blobs_same = 0; break; }
                    b_off += frame_ds;
                    for (unsigned d = 1; d < k; d++) {
                        size_t d_ds = rd_u32(buf + tab + ((size_t)f * k + d) * ART_FRAMEHDR + 0x08);
                        if (d_ds != frame_ds || b_off + d_ds > len || memcmp(b0, buf + b_off, frame_ds) != 0) {
                            il_blobs_same = 0;
                            break;
                        }
                        b_off += d_ds;
                    }
                    if (!il_blobs_same) { break; }
                }
                if (il_blobs_same) { dir_blobs_same = 1; }
            }
        }

        out->headers_identical = dir_headers_same;
        out->blobs_identical = dir_blobs_same;
        out->all_identical = dir_headers_same && dir_blobs_same;
    }

    return ARC_FMT_OK;
}
