/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Terrain + map-assembly readers. See terrain.h and docs/spec/fmt-terrain-map.md
 * (SA-10 §2-§5). */
#include "fmt/terrain.h"

#include <string.h>

#include "fmt/fmt.h"
#include "fmt/rdle.h"

/* vleon1 sentinel float bit-patterns reused as mode words (SA-10 §3.1). */
#define TDF_SENTINEL_NOPTR      0x3F8CCCCDu   /* 1.1f : no pointers              */
#define TDF_SENTINEL_SIMPLE     0x3F99999Au   /* 1.2f : simple (== ArcNET 1.2f)  */

/* A raw u16 grid of cols*rows entries sits at `grid_off`; verify it fits in the
 * `avail` bytes WITHOUT multiplying untrusted dimensions (either product can
 * overflow u64). Divide first: entries that fit = avail/2, and cols*rows must
 * not exceed it. On success *count gets the (now safe, non-overflowing) entry
 * count. Returns 1 if the grid fits, 0 otherwise. */
static int grid_fits(uint64_t cols, uint64_t rows, size_t avail, size_t *count)
{
    uint64_t max_entries = (uint64_t)avail / 2u;
    if (cols != 0 && rows > max_entries / cols) { return 0; }  /* cols*rows > max */
    uint64_t n = cols * rows;                                  /* safe: n <= max_entries */
    *count = (size_t)n;
    return 1;
}

/* ---------------------------------------------------------------- map.prp --- */
int arc_map_prp_parse(const uint8_t *buf, size_t len, arc_map_prp *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    if (len < 24) { return ARC_FMT_ETRUNC; }
    out->base_terrain_type = arc_rd_u32(buf + 0x00);
    out->stamp             = arc_rd_u32(buf + 0x04);
    out->limit_x           = arc_rd_u64(buf + 0x08);
    out->limit_y           = arc_rd_u64(buf + 0x10);
    return ARC_FMT_OK;
}

/* ------------------------------------------------------------ terrain.tdf --- *
 * Both documented forms share the first 4 bytes (vleon1's "simple" sentinel is
 * literally the IEEE-754 bits of 1.2f, which is also ArcNET's version — SA-10
 * §3.3 / TM-TDFVER). The only robust byte-level discriminator is the grid
 * dimension at offset 8: a sector grid is tiny (<= ~15), a per-tile grid is
 * large (>= 64, one sector edge). So: the 1.1f sentinel is vleon1 no-pointers;
 * for 1.2f, a dimension >= 64 at offset 8 routes to the ArcNET per-tile form,
 * else the vleon1 per-sector form. TM-TDFVER is SETTLED by B-061 (§11): BOTH
 * forms ship (121 vleon1 + 7 ArcNET of 128, 0 parse-fail), so both parse paths
 * are kept; the offset-8 dimension stays the byte-level discriminator (B-064(d)). */
arc_tdf_form arc_tdf_detect(const uint8_t *buf, size_t len)
{
    if (!buf || len < 8) { return ARC_TDF_UNKNOWN; }
    uint32_t lo = arc_rd_u32(buf);
    if (lo == TDF_SENTINEL_NOPTR) { return ARC_TDF_VLEON1; }
    if (lo == TDF_SENTINEL_SIMPLE) {
        if (len >= 24 && arc_rd_u64(buf + 8) >= ARC_SECTOR_SIDE) { return ARC_TDF_ARCNET; }
        return ARC_TDF_VLEON1;
    }
    return ARC_TDF_UNKNOWN;
}

int arc_tdf_parse(const uint8_t *buf, size_t len, arc_tdf *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    out->buf = buf; out->len = len;
    out->form = arc_tdf_detect(buf, len);
    if (out->form == ARC_TDF_UNKNOWN) { return ARC_FMT_EMAGIC; }
    if (len < 32) { return ARC_FMT_ETRUNC; }   /* both headers are 32 bytes */

    if (out->form == ARC_TDF_VLEON1) {
        uint64_t sentinel = arc_rd_u64(buf + 0);
        out->rows = arc_rd_u64(buf + 8);
        out->cols = arc_rd_u64(buf + 16);
        out->base_terrain_type = (uint32_t)arc_rd_u64(buf + 24);
        if (sentinel == TDF_SENTINEL_NOPTR)            { out->mode = ARC_TDF_MODE_NOPTR; }
        else if (sentinel == TDF_SENTINEL_SIMPLE)      { out->mode = ARC_TDF_MODE_SIMPLE; }
        else if (sentinel == ((uint64_t)1 << 32 | TDF_SENTINEL_SIMPLE)) {
            out->mode = ARC_TDF_MODE_COMPRESSED;       /* 0x1_3F99999A */
        } else {
            out->mode = ARC_TDF_MODE_SIMPLE;           /* low 32 matched detect() */
        }
        out->grid_off = 32;
        if (out->mode == ARC_TDF_MODE_SIMPLE) {
            if (!grid_fits(out->cols, out->rows, len - 32, &out->grid_count)) { return ARC_FMT_ETRUNC; }
            out->grid_raw = 1;
        }
        /* NOPTR: no grid. COMPRESSED: present but zlib, not decoded here. */
        return ARC_FMT_OK;
    }

    /* ArcNET per-tile form (§3.3): float version, u32 flags, i64 width, i64
     * height, i32 baseType, i32 padding; then u16[width*height]. */
    out->flags = arc_rd_u32(buf + 4);
    out->cols  = arc_rd_u64(buf + 8);    /* width  */
    out->rows  = arc_rd_u64(buf + 16);   /* height */
    out->base_terrain_type = arc_rd_u32(buf + 24);
    out->grid_off = 32;
    if ((out->flags & 1u) == 0) {        /* raw grid (flag bit0 = per-row zlib) */
        if (!grid_fits(out->cols, out->rows, len - 32, &out->grid_count)) { return ARC_FMT_ETRUNC; }
        out->grid_raw = 1;
    }
    return ARC_FMT_OK;
}

void arc_tdf_decode_pointer(uint16_t v, arc_tdf_pointer *out)
{
    if (!out) { return; }
    out->index        = v & 0x3u;
    out->mixed        = (v >> 2) & 0xFu;
    out->to_terrain   = (v >> 6) & 0x1Fu;
    out->from_terrain = (v >> 11) & 0x1Fu;
}

uint16_t arc_tdf_raw_at(const arc_tdf *t, size_t index)
{
    if (!t || !t->grid_raw || index >= t->grid_count) { return 0; }
    size_t off = t->grid_off + index * 2;
    if (off + 2 > t->len) { return 0; }
    return arc_rd_u16(t->buf + off);
}

int arc_tdf_pointer_at(const arc_tdf *t, uint32_t sx, uint32_t sy, arc_tdf_pointer *out)
{
    if (!t || !out || t->form != ARC_TDF_VLEON1 || !t->grid_raw) { return ARC_FMT_EINVAL; }
    if (t->rows == 0 || sx >= t->cols || sy >= t->rows) { return ARC_FMT_ERANGE; }
    /* SA-10 §3.1: the simple pointer array is TRANSPOSED (column-major), so the
     * entry for sector (sx,sy) is at sx*rows+sy, not sy*cols+sx. */
    size_t index = (size_t)sx * (size_t)t->rows + sy;
    arc_tdf_decode_pointer(arc_tdf_raw_at(t, index), out);
    return ARC_FMT_OK;
}

/* ---------------------------------------------------------------- map.sbf --- */
int arc_map_sbf_parse(const uint8_t *buf, size_t len, arc_map_sbf *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    out->buf = buf; out->len = len;
    if (len < 4) { return ARC_FMT_ETRUNC; }
    out->count = arc_rd_u32(buf);
    out->keys_off = 4;
    unsigned long long bytes = (unsigned long long)out->count * 8ull;
    if (bytes > (unsigned long long)(len - 4)) { return ARC_FMT_ETRUNC; }
    return ARC_FMT_OK;
}

uint64_t arc_map_sbf_key_at(const arc_map_sbf *s, uint32_t i)
{
    if (!s || i >= s->count) { return 0; }
    size_t off = s->keys_off + (size_t)i * 8;
    if (off + 8 > s->len) { return 0; }
    return arc_rd_u64(s->buf + off);
}

/* ---------------------------------------------------------------- map.jmp --- */
int arc_map_jmp_probe(const uint8_t *buf, size_t len, arc_map_jmp_info *out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    out->len = len;
    if (len < 4) { return ARC_FMT_ETRUNC; }
    out->count = arc_rd_u32(buf);
    size_t body = len - 4;
    if (out->count > 0 && body % out->count == 0) {
        out->record_size = body / out->count;
        out->record_size_known = 1;
        out->record_size_is_settled = (out->record_size == ARC_MAP_JMP_RECORD_SIZE);
    }
    return ARC_FMT_OK;
}
