/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ART sprite / animation reader (SA-02, docs/spec/fmt-art.md), B-009.
 *
 * Operates directly on a decompressed .art byte buffer (const uint8_t*, size_t)
 * as produced by the VFS/zlib layer (SA-01). The reader is a lightweight *view*:
 * arc_art_open() parses and bounds-checks the 132-byte header, the palette
 * blocks and the frame-header table, storing only offsets — it performs **no**
 * heap allocation and keeps a pointer into the caller's buffer, which must stay
 * alive for the life of the arc_art. Palette conversion and per-frame RLE/raw
 * decode write into caller-provided buffers, so a decode never allocates
 * (VIM1S lean, SA-02 §8 / D-034).
 *
 * All integers are little-endian, read byte-wise. Every field and payload is
 * bounds-checked; malformed input yields an ARC_FMT_E* code, never an abort.
 *
 * Frame indexing: frames are addressed by their **file order** in [0, frames),
 * where frames = rotations * frame_count. The header/blob walks use the single
 * shared file order, which is byte-identical under either interleave. The
 * engine-side (stored direction, frame) -> file-order mapping is resolved as
 * **rotation-major** (ArcNET `ArtFormat` `Frames[rotation][frame]`, ARC-14 /
 * fmt-art.md §1): all frames of stored direction 0 precede stored direction 1,
 * and so on — see arc_art_frame_index(). Real-data render confirmation of the
 * interleave stays an `[!]` residual (owner-blocked, A6). */
#ifndef ARCPORT_FMT_ART_H
#define ARCPORT_FMT_ART_H

#include <stddef.h>
#include <stdint.h>

/* ART header flag bits (SA-02 §2.1). Only Static changes the rotation count. */
#define ARC_ART_FLAG_STATIC  0x1u
#define ARC_ART_FLAG_CRITTER 0x2u
#define ARC_ART_FLAG_FONT    0x4u

typedef struct {
    uint32_t flags;             /* §2.1 bitfield                                   */
    uint32_t frame_rate;        /* animation FPS                                   */
    uint32_t rotation_count;    /* raw 0x08 field (8 on disk; informational only)  */
    int32_t  palette_id[4];     /* per-slot palette id; 0 = slot absent            */
    uint32_t action_frame;      /* key frame                                       */
    uint32_t frame_count;       /* frames per direction                            */
    uint32_t data_size[8];      /* per-direction blob byte totals (0x44)           */
    uint8_t  palette_data1[32]; /* opaque, preserved for round-trip (spike A4)     */
    uint8_t  palette_data2[32]; /* opaque, preserved for round-trip (spike A4)     */

    /* Derived: */
    uint32_t rotations;         /* stored blob directions: 8 for non-Static; for
                                 * Static the k in 1..8 that closes byte accounting
                                 * (B-076, §12.1). frames = rotations*frame_count. */
    uint32_t frames;            /* rotations * frame_count (headers = blobs count) */
    unsigned palette_count;     /* number of non-zero palette_id slots present     */
} arc_art_header;

typedef struct {
    uint32_t width, height;     /* pixels                                          */
    uint32_t data_size;         /* bytes of this frame's pixel blob                */
    int32_t  center_x, center_y;/* hotspot, relative to top-left (signed)          */
    int32_t  delta_x, delta_y;  /* per-frame movement offset (spike A2)            */
} arc_art_frame;

typedef struct {
    const uint8_t *buf;
    size_t         len;
    arc_art_header hdr;
    size_t         palette_off[4];  /* file offset of each present block, else 0   */
    int            palette_present[4];
    size_t         frame_hdr_off;   /* offset of the first 28-byte frame header    */
    size_t         pixel_off;       /* offset of the first pixel blob              */
    size_t         trailing;        /* bytes after the last pixel blob (SA-02 §10.1
                                       byte accounting expects 0; the reader stays
                                       lenient until B-053/B-054 confirm on real
                                       data, validators must report it)            */
    int            static_lenient;  /* 1 if Static art opened via D-117 rule 2
                                       (no closing k, but k=1 fits with trailing
                                       bytes); 0 otherwise (closing k, non-Static) */
} arc_art;

/* Parse + validate the header, palettes and frame-header table of a .art buffer.
 * Does not allocate; `a` references `buf` (which must outlive `a`). Returns
 * ARC_FMT_OK or a negative ARC_FMT_E* code. */
int arc_art_open(const uint8_t *buf, size_t len, arc_art *a);

/* Fill `out` with frame `index` (file order, 0 <= index < hdr.frames). */
int arc_art_frame_header(const arc_art *a, uint32_t index, arc_art_frame *out);

/* Map a (stored_dir, frame) pair to its file-order frame index using the
 * rotation-major interleave adopted for the engine (ARC-14, fmt-art.md §1,
 * ArcNET ArtFormat `Frames[rotation][frame]`):
 *     index = stored_dir * hdr.frame_count + frame
 * `stored_dir` is the *stored* direction after the Static
 * EffectiveRotationCount collapse (Static -> 0, else raw rotation % 8), not the
 * raw rotation. Returns ARC_FMT_OK and sets *out, or ARC_FMT_ERANGE when
 * stored_dir >= hdr.rotations or frame >= hdr.frame_count (the caller decides
 * whether to wrap, clamp, or fall back), or ARC_FMT_EINVAL. Never aborts. */
int arc_art_frame_index(const arc_art *a, uint32_t stored_dir, uint32_t frame,
                        uint32_t *out);

/* Convert palette slot `slot` (0..3, must be present) into `argb256`, a
 * caller-provided array of 256 uint32 in 0xAARRGGBB order (on-disk BGRA ->
 * ARGB, SA-02 §3/§8). argb256[0] is the transparency colour (not drawn). */
int arc_art_palette(const arc_art *a, int slot, uint32_t *argb256);

/* Decode frame `index` into `out` as width*height 8-bit palette indices.
 * `outlen` must be >= width*height. Pixels are stored bottom-to-top: out row 0
 * is the sprite's bottom row (flip vertically when blitting top-down, SA-02 §5).
 * Index 0 is transparent. Decodes raw or RLE per §5; never allocates. */
int arc_art_decode_frame(const arc_art *a, uint32_t index,
                         uint8_t *out, size_t outlen);

/* Decode a pre-parsed frame header `f` directly from its pixel blob slice
 * `[blob, blob + blob_len)` (`blob_len >= f->data_size`) into `out` without
 * re-walking the frame-header table. Never allocates. */
int arc_art_decode_blob(const arc_art_frame *f,
                        const uint8_t *blob, size_t blob_len,
                        uint8_t *out, size_t outlen);

/* Aggregate-only B-068 probe results (counts/classifications only). */
typedef struct {
    uint32_t flags;
    int      is_static;
    uint32_t frame_count;
    uint32_t palette_count;      /* number of present palette blocks (0..4) */
    unsigned closing_k;          /* 0=none, 1..8=unique closing k, 9=ambiguous */
    int      is_mismatch;        /* 1 if static with no k, or non-static != 8 */
    unsigned best_k;             /* best candidate k in 1..8 */
    size_t   remaining_bytes;    /* remaining trailing bytes at best_k (0 if truncated) */
    size_t   rem_bucket_256;     /* (remaining_bytes / 256) * 256 */
    uint32_t oversized_frames;   /* frame headers with data_size > width * height */
    int      static_k_gt_1;      /* is_static && closing_k > 1 && closing_k <= 8 */
    int      headers_identical;  /* for static_k_gt_1: all stored directions have identical headers */
    int      blobs_identical;    /* for static_k_gt_1: all stored directions have identical blobs */
    int      all_identical;      /* headers_identical && blobs_identical */

    /* B-101 / D-117 probe diagnostics for Static files with no closing k: */
    int      static_zero_frames; /* is_static && no closing k && frame_count == 0 */
    int      static_lenient;     /* is_static && no closing k && k=1 fits (trailing > 0) */
    size_t   static_trailing;    /* trailing bytes if static_lenient */
    size_t   static_trailing_256;/* (static_trailing / 256) * 256 */
    int      static_overrun_k1;  /* is_static && no closing k && k=1 overruns file */
    size_t   static_overrun_bytes;    /* overrun bytes if static_overrun_k1 */
    size_t   static_overrun_256;      /* (static_overrun_bytes / 256) * 256 */
    int      static_overrun_hdr_ds_matches; /* sum(h->data_size[0..7]) == len - pixel_off(k=1) */
    int      static_overrun_has_oversized;  /* any frame data_size > width * height */
} arc_art_probe_info;

/* Aggregate-only B-068 probe analysis for an ART buffer. Populates *out with
 * counts and structural classifications. Returns ARC_FMT_OK or ARC_FMT_E*. */
int arc_art_probe(const uint8_t *buf, size_t len, arc_art_probe_info *out);

#endif /* ARCPORT_FMT_ART_H */
