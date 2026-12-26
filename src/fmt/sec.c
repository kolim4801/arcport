/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SEC reader. See sec.h and docs/spec/fmt-mob-sec.md (SA-05 §1-§5). */
#include "fmt/sec.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/rdle.h"

struct arc_sec {
    uint8_t *copy;
    size_t   len;
    arc_sec_outcome outcome;

    uint32_t light_count; size_t lights_off;
    int      has_tiles;   size_t tiles_off;/* 16384 bytes when validated */
    int      has_roofs;   size_t roofs_off;/* 1024 bytes when present */
    int32_t  version;

    int32_t  tile_script_count;
    int      has_sector_script;
    int      has_block0003; size_t block0003_off;
    int      has_blockmask; size_t blockmask_off;
    int      has_tile_scripts; size_t tilescripts_off; /* §3.5 node array (ARC-13) */
    size_t   sectorscript_off;                         /* §3.6 12-B record (ARC-13) */

    size_t   objects_off;                  /* start of the object list */
    int32_t  declared_objects;             /* N from EOF-4 */
    size_t  *obj_off; size_t obj_count, obj_cap;
    size_t   resync_count, gap_bytes, unknown_bit_stops, failed_objects;
    int      accounting_ok;

    arc_pro_wire_resolver resolver;
    void    *user;
};

static int push_off(arc_sec *s, size_t off)
{
    if (s->obj_count == s->obj_cap) {
        size_t cap = s->obj_cap ? s->obj_cap * 2 : 32;
        size_t *p = realloc(s->obj_off, cap * sizeof *p);
        if (!p) { return ARC_FMT_ENOMEM; }
        s->obj_off = p; s->obj_cap = cap;
    }
    s->obj_off[s->obj_count++] = off;
    return ARC_FMT_OK;
}

/* The two accepted SEC/MOB object version words (B-075): the installed set is
 * ~95% 0x77, the rest 0x08 (fmt-mob-sec.md §13). Both are validated as the full
 * 4-byte little-endian word; any other version is a bad header. */
static const uint32_t SEC_OBJ_ACCEPT[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };

/* Where resynchronisation stops. A *clean* header (arc_obj_looks_like_header: an
 * accepted version word 0x08/0x77 + in-range objectType + >=56 bytes) is an
 * obvious stop, but so is an *anomaly candidate*: an offset whose 4-byte version
 * word equals an accepted object version even when the rest of the header is
 * invalid or truncated. Stopping on those lets the main scan loop re-parse and
 * RECORD a bad-objectType or truncated header as a failed decode (SA-05 §11
 * check 8) instead of stepping over it as if it were padding. The exact
 * version-word match is the conservative rule: random inter-record padding is
 * not miscounted unless it happens to carry a full 0x00000008 / 0x00000077
 * little-endian word, the same signal the main loop uses to flag an anomaly. */
static int obj_resync_stop(const uint8_t *base, size_t limit, size_t off)
{
    if (arc_obj_looks_like_header(base, limit, off)) { return 1; }
    if (off > limit || limit - off < 4) { return 0; }
    int32_t v = arc_rd_i32(base + off);
    return v == ARC_OBJ_VERSION_RETAIL || v == ARC_OBJ_VERSION_PRO;
}

/* Scan the object list [start, limit) forward, recording each object's offset
 * and resynchronising over inter-record padding (MS-OBJPAD). */
static int scan_objects(arc_sec *s, size_t start, size_t limit)
{
    size_t cur = start, last_end = start;
    while (cur < limit) {
        arc_obj o;
        arc_obj_parse(s->copy, limit, cur, SEC_OBJ_ACCEPT, 2, s->resolver, s->user, &o);
        if (o.outcome == ARC_PRO_OK && o.end > cur) {
            int rc = push_off(s, cur);
            if (rc != ARC_FMT_OK) { return rc; }
            last_end = o.end;
            cur = o.end;
            continue;
        }
        /* Not a clean object. If `cur` nonetheless begins a real object attempt
         * — an accepted version word (0x08 or 0x77) with an undecodable body:
         * unknown bit / truncation / bad objectType — RECORD it so the census
         * (SA-05 §11 check 8) can flag the anomaly via re-parse, rather than
         * silently dropping it. Any other version word is padding/garbage and is
         * only skipped. The true record length is unknown, so we still resync
         * forward to the next plausible header. */
        if (o.version == ARC_OBJ_VERSION_RETAIL || o.version == ARC_OBJ_VERSION_PRO) {
            int rc = push_off(s, cur);
            if (rc != ARC_FMT_OK) { return rc; }
            s->failed_objects++;
            if (o.outcome == ARC_PRO_UNKNOWN_BIT) { s->unknown_bit_stops++; }
        }
        size_t j = cur + 1;
        while (j < limit && !obj_resync_stop(s->copy, limit, j)) { j++; }
        if (j >= limit) { break; }
        s->resync_count++;
        s->gap_bytes += (j - cur);
        cur = j;
    }
    s->accounting_ok = s->declared_objects >= 0 &&
                        s->obj_count == (size_t)s->declared_objects &&
                        (s->obj_count ? last_end == limit : start == limit);
    return ARC_FMT_OK;
}

int arc_sec_parse(const uint8_t *buf, size_t len,
                  arc_pro_wire_resolver resolver, void *user, arc_sec **out)
{
    if (!buf || !out) { return ARC_FMT_EINVAL; }

    arc_sec *s = calloc(1, sizeof *s);
    if (!s) { return ARC_FMT_ENOMEM; }
    s->copy = malloc(len ? len : 1);
    if (!s->copy) { free(s); return ARC_FMT_ENOMEM; }
    if (len) { memcpy(s->copy, buf, len); }
    s->len = len;
    s->resolver = resolver;
    s->user = user;
    *out = s;

    size_t pos = 0;
    #define NEED(n) do { if ((n) > len - pos) { s->outcome = ARC_SEC_TRUNCATED; goto done; } } while (0)

    /* §3.1 light list */
    NEED(4);
    s->light_count = arc_rd_u32(s->copy + pos); pos += 4;
    s->lights_off = pos;
    {
        unsigned long long lb = (unsigned long long)s->light_count * ARC_SEC_LIGHT_SIZE;
        if (lb > (unsigned long long)(len - pos)) { s->outcome = ARC_SEC_TRUNCATED; goto done; }
        pos += (size_t)lb;
    }

    /* §3.2 tile array (4096 * u32) */
    NEED((size_t)ARC_SEC_TILES * 4);
    s->has_tiles = 1; s->tiles_off = pos; pos += (size_t)ARC_SEC_TILES * 4;

    /* §3.3 roof block: flag==0 => roofs present + 1024-byte array */
    NEED(4);
    {
        uint32_t flag = arc_rd_u32(s->copy + pos); pos += 4;
        if (flag == 0) {
            /* Only expose roofs once the 1024-byte block is bounds-checked
             * (same rule as has_tiles, D-057): a sector truncated right after
             * a zero flag must not leave has_roofs=1 with roofs_off=0, which
             * would make arc_sec_roof() read leading bytes as roof data. */
            NEED((size_t)ARC_SEC_ROOF_ENTRIES * 4);
            s->has_roofs = 1; s->roofs_off = pos; pos += (size_t)ARC_SEC_ROOF_ENTRIES * 4;
        }
    }

    /* §3.4 version / extensiveness word */
    NEED(4);
    s->version = arc_rd_i32(s->copy + pos); pos += 4;
    if (s->version < ARC_SEC_VER_NO_INFO || s->version > ARC_SEC_VER_FULL) {
        s->outcome = ARC_SEC_BAD_VERSION; goto done;
    }

    /* §3.5 tile-script list (version >= TILE_SCRIPTS) */
    if (s->version >= ARC_SEC_VER_TILE_SCRIPTS) {
        NEED(4);
        s->tile_script_count = arc_rd_i32(s->copy + pos); pos += 4;
        if (s->tile_script_count < 0) { s->outcome = ARC_SEC_TRUNCATED; goto done; }
        unsigned long long tb = (unsigned long long)s->tile_script_count * ARC_SEC_TILESCRIPT_SIZE;
        if (tb > (unsigned long long)(len - pos)) { s->outcome = ARC_SEC_TRUNCATED; goto done; }
        s->has_tile_scripts = 1; s->tilescripts_off = pos;
        pos += (size_t)tb;
    }
    /* §3.6 sector script (version >= ALL_SCRIPTS) */
    if (s->version >= ARC_SEC_VER_ALL_SCRIPTS) {
        NEED(ARC_SEC_SECTORSCRIPT_SIZE);
        s->has_sector_script = 1; s->sectorscript_off = pos; pos += ARC_SEC_SECTORSCRIPT_SIZE;
    }
    /* §3.7 townmap/sound block (version >= BASIC) — documented 24-byte size,
     * whole-file accounting verifies it (MS-0003SIZE). */
    if (s->version >= ARC_SEC_VER_BASIC) {
        NEED(ARC_SEC_0003_SIZE);
        s->has_block0003 = 1;
        s->block0003_off = pos;
        pos += ARC_SEC_0003_SIZE;
    }
    /* §3.8 blocked-tile bitmask (version >= FULL) */
    if (s->version >= ARC_SEC_VER_FULL) {
        NEED(ARC_SEC_BLOCKMASK_BYTES);
        s->has_blockmask = 1; s->blockmask_off = pos; pos += ARC_SEC_BLOCKMASK_BYTES;
    }

    /* §5 object list: N is the last 4 bytes; objects occupy [pos, len-4). */
    s->objects_off = pos;
    if (len >= 4 && len - 4 >= pos) {
        s->declared_objects = arc_rd_i32(s->copy + (len - 4));
        int rc = scan_objects(s, pos, len - 4);
        if (rc != ARC_FMT_OK) { s->outcome = ARC_SEC_TRUNCATED; goto done; }
    } else {
        /* No room for the trailing count after the hard blocks. */
        s->declared_objects = 0;      /* accounting_ok stays 0 (calloc) */
    }
    s->outcome = ARC_SEC_OK;

done:
    #undef NEED
    return (s->outcome == ARC_SEC_OK) ? ARC_FMT_OK
         : (s->outcome == ARC_SEC_BAD_VERSION) ? ARC_FMT_EMAGIC : ARC_FMT_ETRUNC;
}

void arc_sec_free(arc_sec *s)
{
    if (!s) { return; }
    free(s->obj_off);
    free(s->copy);
    free(s);
}

arc_sec_outcome arc_sec_result(const arc_sec *s)  { return s ? s->outcome : ARC_SEC_TRUNCATED; }
int32_t         arc_sec_version(const arc_sec *s) { return s ? s->version : 0; }

uint32_t arc_sec_light_count(const arc_sec *s) { return s ? s->light_count : 0; }

int arc_sec_light_at(const arc_sec *s, uint32_t i, arc_sec_light *out)
{
    if (!s || !out || i >= s->light_count) { return ARC_FMT_EINVAL; }
    size_t off = s->lights_off + (size_t)i * ARC_SEC_LIGHT_SIZE;
    if (off + ARC_SEC_LIGHT_SIZE > s->len) { return ARC_FMT_ETRUNC; }
    const uint8_t *p = s->copy + off;
    out->obj_handle = arc_rd_i64(p + 0x00);
    out->tile_loc   = arc_rd_i64(p + 0x08);
    out->offset_x   = arc_rd_i32(p + 0x10);
    out->offset_y   = arc_rd_i32(p + 0x14);
    out->flags      = arc_rd_u32(p + 0x18);
    out->art_id     = arc_rd_u32(p + 0x1C);
    out->r          = p[0x20];
    out->b          = p[0x21];   /* on-disk order is R, B, G (SA-05 §3.1) */
    out->g          = p[0x22];
    out->tint_color = arc_rd_u32(p + 0x24);
    out->palette    = arc_rd_i32(p + 0x28);
    out->reserved   = arc_rd_i32(p + 0x2C);
    return ARC_FMT_OK;
}

int arc_sec_has_tiles(const arc_sec *s) { return s ? s->has_tiles : 0; }

uint32_t arc_sec_tile(const arc_sec *s, unsigned tx, unsigned ty)
{
    if (!s || !s->has_tiles || tx >= ARC_SEC_SIDE || ty >= ARC_SEC_SIDE) { return 0; }
    size_t off = s->tiles_off + ((size_t)ty * ARC_SEC_SIDE + tx) * 4;
    if (off + 4 > s->len) { return 0; }
    return arc_rd_u32(s->copy + off);
}

int      arc_sec_has_roofs(const arc_sec *s) { return s ? s->has_roofs : 0; }
uint32_t arc_sec_roof(const arc_sec *s, unsigned i)
{
    if (!s || !s->has_roofs || i >= ARC_SEC_ROOF_ENTRIES) { return 0; }
    size_t off = s->roofs_off + (size_t)i * 4;
    if (off + 4 > s->len) { return 0; }
    return arc_rd_u32(s->copy + off);
}

uint32_t arc_sec_roof_at(const arc_sec *s, unsigned tx, unsigned ty)
{
    if (!s || !s->has_roofs || tx >= ARC_SEC_SIDE || ty >= ARC_SEC_SIDE) {
        return 0xFFFFFFFFu;
    }
    unsigned rx = tx >> 2;
    unsigned ry = ty >> 2;
    return arc_sec_roof(s, ry * 16u + rx);
}

int arc_sec_has_blockmask(const arc_sec *s) { return s ? s->has_blockmask : 0; }

int arc_sec_blocked(const arc_sec *s, unsigned tx, unsigned ty)
{
    if (!s || !s->has_blockmask || tx >= ARC_SEC_SIDE || ty >= ARC_SEC_SIDE) { return 0; }
    unsigned idx = ty * ARC_SEC_SIDE + tx;        /* 0..4095 */
    size_t off = s->blockmask_off + (idx >> 3);
    if (off >= s->len) { return 0; }
    return (s->copy[off] >> (idx & 7)) & 1u;
}

int32_t arc_sec_tile_script_count(const arc_sec *s) { return s ? s->tile_script_count : 0; }
int     arc_sec_has_sector_script(const arc_sec *s) { return s ? s->has_sector_script : 0; }
int     arc_sec_has_block0003(const arc_sec *s)     { return s ? s->has_block0003 : 0; }

int arc_sec_get_info(const arc_sec *s, arc_sec_info *out)
{
    if (!s || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    out->light_scheme_idx = -1;
    out->music_scheme_idx = -1;
    out->ambient_scheme_idx = -1;
    if (!s->has_block0003 || s->block0003_off + ARC_SEC_0003_SIZE > s->len) {
        return ARC_FMT_ENOENT;
    }
    const uint8_t *p = s->copy + s->block0003_off;
    out->townmap_info       = arc_rd_i32(p + 0);
    out->aptitude_adj       = arc_rd_i32(p + 4);
    out->light_scheme_idx   = arc_rd_i32(p + 8);
    out->sound_flags        = arc_rd_u32(p + 12);
    out->music_scheme_idx   = arc_rd_i32(p + 16);
    out->ambient_scheme_idx = arc_rd_i32(p + 20);
    return ARC_FMT_OK;
}


int arc_sec_tile_script_at(const arc_sec *s, uint32_t i, arc_sec_tile_script *out)
{
    if (!s || !out) { return ARC_FMT_EINVAL; }
    if (!s->has_tile_scripts) { return ARC_FMT_ENOENT; }
    if (i >= (uint32_t)s->tile_script_count) { return ARC_FMT_EINVAL; }
    size_t off = s->tilescripts_off + (size_t)i * ARC_SEC_TILESCRIPT_SIZE;
    if (off + ARC_SEC_TILESCRIPT_SIZE > s->len) { return ARC_FMT_ETRUNC; }
    const uint8_t *p = s->copy + off;
    out->node_flags      = arc_rd_u32(p + 0x00);
    out->tile_id         = arc_rd_u32(p + 0x04);
    out->script_flags    = arc_rd_u32(p + 0x08);
    out->script_counters = arc_rd_u32(p + 0x0C);
    out->script_num      = arc_rd_i32(p + 0x10);
    out->next            = arc_rd_i32(p + 0x14);
    return ARC_FMT_OK;
}

int arc_sec_sector_script(const arc_sec *s, arc_sec_object_script *out)
{
    if (!s || !out) { return ARC_FMT_EINVAL; }
    if (!s->has_sector_script) { return ARC_FMT_ENOENT; }
    if (s->sectorscript_off + ARC_SEC_SECTORSCRIPT_SIZE > s->len) {
        return ARC_FMT_ETRUNC;
    }
    const uint8_t *p = s->copy + s->sectorscript_off;
    out->counters  = arc_rd_u32(p + 0x00);
    out->flags     = arc_rd_u32(p + 0x04);
    out->script_id = arc_rd_i32(p + 0x08);
    return ARC_FMT_OK;
}
int32_t arc_sec_declared_object_count(const arc_sec *s) { return s ? s->declared_objects : 0; }
size_t  arc_sec_object_count(const arc_sec *s) { return s ? s->obj_count : 0; }

int arc_sec_object_at(const arc_sec *s, size_t i, arc_obj *out)
{
    if (!s || !out || i >= s->obj_count) { return ARC_FMT_EINVAL; }
    size_t limit = (s->len >= 4) ? s->len - 4 : s->len;
    return arc_obj_parse(s->copy, limit, s->obj_off[i], SEC_OBJ_ACCEPT, 2,
                         s->resolver, s->user, out);
}

const uint8_t *arc_sec_bytes(const arc_sec *s, size_t *len_out)
{
    if (len_out) { *len_out = s ? s->len : 0; }
    return s ? s->copy : NULL;
}

size_t arc_sec_failed_object_count(const arc_sec *s) { return s ? s->failed_objects : 0; }
size_t arc_sec_resync_count(const arc_sec *s)      { return s ? s->resync_count : 0; }
size_t arc_sec_gap_bytes(const arc_sec *s)         { return s ? s->gap_bytes : 0; }
size_t arc_sec_unknown_bit_stops(const arc_sec *s) { return s ? s->unknown_bit_stops : 0; }
int    arc_sec_accounting_ok(const arc_sec *s)     { return s ? s->accounting_ok : 0; }
