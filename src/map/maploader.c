/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Live map loader. See maploader.h and docs/spec/fmt-mob-sec.md (SA-05),
 * docs/spec/fmt-terrain-map.md (SA-10), DECISIONS D-034/D-037/D-053/D-075. */
#include "map/maploader.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "fmt/fmt.h"
#include "fmt/mapkey.h"
#include "fmt/mes.h"
#include "fmt/rdle.h"
#include "fmt/sec.h"
#include "fmt/terrain.h"

/* Sanity cap on decoded terrain entries (u16 each): 64M entries = 128 MiB, far
 * above any real sector/tile grid, so a corrupt dimension can't force a huge
 * allocation. */
#define ARC_MAP_TERRAIN_MAX_ENTRIES (64u * 1024u * 1024u)

typedef struct {
    int             used;
    int             in_view;
    uint64_t        key;
    uint64_t        slot_gen;
    int             sx, sy;
    arc_cache_entry *handle;   /* pinned while resident */
    arc_sec         *sec;      /* borrowed from the cache entry */
} live_sector;

struct arc_map_loader {
    arc_map_source src;
    arc_cache     *cache;       /* owned if owns_cache != 0, else borrowed */
    int            owns_cache;
    arc_proto_registry *protos; /* owned; install-global, shared across maps (c) */

    char     map_dir[512];

    uint64_t width, height;    /* tiles (0 == unknown) */

    /* decoded terrain grid (part (b)): linear on-disk order, host u16. */
    uint16_t *terr;
    uint64_t  terr_cols, terr_rows, terr_count;
    int       terr_ready;

    uint64_t  terr_w, terr_h; /* logical sector width (X) and height (Y) */
    int       terr_mes_loaded;
    char      terr_names[32][64];
    struct {
        int      valid;
        uint16_t tid;
        int      has_tiles;
        uint32_t tiles[ARC_SEC_TILES];
    } terr_cache[8];
    size_t    terr_cache_hand;

    live_sector live[ARC_MAP_MAX_LIVE_SECTORS];
    size_t      live_count;
    uint16_t    live_ht[512]; /* zero, or live[] index + 1; no tombstones */
    uint64_t    live_gen;
    uint64_t    map_gen;

    uint64_t decode_count;     /* successful .sec parses (cache misses) */
    uint64_t miss_count;       /* absent / failed .sec reads */
};

/* ---------------------------------------------------------- cache glue ---- */
/* The cache stores the parsed arc_sec*; free it with arc_sec_free, not free(). */
static void sec_value_free(void *data) { arc_sec_free((arc_sec *)data); }

/* Decode callback (arc_cache_loader): key.id is the sector key, user the loader.
 * Reads the sector's .sec through the source and parses it. */
static int sec_loader(arc_cache_key key, void *user, void **out_data, size_t *out_size)
{
    arc_map_loader *m = (arc_map_loader *)user;
    uint32_t sx = 0, sy = 0;
    arc_sector_key_unpack(key.id, &sx, &sy);

    char path[600];
    if (arc_map_sector_path(m->map_dir, sx, sy, path, sizeof path) != 0) {
        m->miss_count++;
        return -1;
    }

    void  *raw = NULL;
    size_t rawlen = 0;
    if (m->src.read(m->src.ctx, path, &raw, &rawlen) != 0 || !raw) {
        m->miss_count++;
        return -1;
    }

    arc_sec *s = NULL;
    int rc = arc_sec_parse((const uint8_t *)raw, rawlen, NULL, NULL, &s);
    free(raw);
    if (rc != ARC_FMT_OK || !s) {
        if (s) { arc_sec_free(s); }
        m->miss_count++;
        return -1;
    }

    /* Working-set footprint: the owned decompressed copy the sector holds. */
    size_t footprint = 0;
    (void)arc_sec_bytes(s, &footprint);
    if (footprint == 0) { footprint = 1; } /* the budget requires size > 0 */

    m->decode_count++;
    *out_data = s;
    *out_size = footprint;
    return 0;
}

/* -------------------------------------------------------- live residency -- */
static unsigned live_hash(uint64_t key)
{
    return (unsigned)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 55) & 511u;
}

static void insert_live_ht(arc_map_loader *m, size_t i)
{
    unsigned h = live_hash(m->live[i].key);
    while (m->live_ht[h]) { h = (h + 1u) & 511u; }
    m->live_ht[h] = (uint16_t)(i + 1u);
}

static void rebuild_live_ht(arc_map_loader *m)
{
    memset(m->live_ht, 0, sizeof m->live_ht);
    for (size_t i = 0; i < m->live_count; i++) {
        if (m->live[i].used) { insert_live_ht(m, i); }
    }
}

static int find_live_idx(const arc_map_loader *m, uint64_t key)
{
    unsigned h = live_hash(key);
    while (m->live_ht[h]) {
        const live_sector *ls = &m->live[m->live_ht[h] - 1u];
        if (ls->key == key) { return (int)(m->live_ht[h] - 1u); }
        h = (h + 1u) & 511u;
    }
    return -1;
}

static live_sector *alloc_live_slot(arc_map_loader *m, uint64_t key)
{
    for (size_t i = 0; i < ARC_MAP_MAX_LIVE_SECTORS; i++) {
        if (!m->live[i].used) {
            if (i + 1 > m->live_count) { m->live_count = i + 1; }
            m->live[i].used = 1;
            m->live[i].key = key;
            insert_live_ht(m, i);
            m->live[i].slot_gen = ++m->live_gen;
            return &m->live[i];
        }
    }
    return NULL;
}

static void drop_live(arc_map_loader *m, live_sector *ls)
{
    if (ls->handle) { arc_cache_release(m->cache, ls->handle); }
    memset(ls, 0, sizeof *ls);
    rebuild_live_ht(m);
    m->live_gen++;
}

/* Unpin + drop every resident sector, then trim the cache so the working set's
 * bytes are actually reclaimed (D-034 "per-map working set released"). */
static void release_working_set(arc_map_loader *m)
{
    for (size_t i = 0; i < m->live_count; i++) {
        if (m->live[i].used) { drop_live(m, &m->live[i]); }
    }
    m->live_count = 0;
    /* Also invalidate an empty working set when the map context changes. */
    m->live_gen++;
    m->map_gen++;
    (void)arc_cache_trim(m->cache);
}

/* --------------------------------------------------------- terrain decode - */
static void terrain_clear(arc_map_loader *m)
{
    free(m->terr);
    m->terr = NULL;
    m->terr_cols = m->terr_rows = m->terr_count = 0;
    m->terr_ready = 0;
    m->terr_w = m->terr_h = 0;
    memset(m->terr_cache, 0, sizeof m->terr_cache);
    m->terr_cache_hand = 0;
}

/* cols*rows with an overflow + sanity guard; 0 on overflow / over-cap. */
static uint64_t terrain_entry_count(uint64_t cols, uint64_t rows)
{
    if (cols == 0 || rows == 0) { return 0; }
    if (cols > (uint64_t)ARC_MAP_TERRAIN_MAX_ENTRIES / rows) { return 0; }
    uint64_t n = cols * rows;
    if (n > ARC_MAP_TERRAIN_MAX_ENTRIES) { return 0; }
    return n;
}

/* Inflate one zlib block at buf[*cur..] whose u32 length prefix precedes it into
 * exactly `want` bytes of `dst`. Advances *cur past the prefix + block. Returns
 * ARC_FMT_OK on success. */
static int inflate_block(const uint8_t *buf, size_t len, size_t *cur,
                         uint8_t *dst, size_t want)
{
    if (*cur > len || len - *cur < 4) { return ARC_FMT_ETRUNC; }
    uint32_t blk = arc_rd_u32(buf + *cur);
    *cur += 4;
    if (blk == 0) { return ARC_FMT_ECODEC; }
    if (blk > len - *cur) { return ARC_FMT_ETRUNC; }
    uLongf dlen = (uLongf)want;
    int z = uncompress((Bytef *)dst, &dlen, (const Bytef *)(buf + *cur), (uLong)blk);
    *cur += blk;
    if (z == Z_MEM_ERROR) { return ARC_FMT_ENOMEM; }
    if (z != Z_OK || dlen != (uLongf)want) { return ARC_FMT_ECODEC; }
    return 0;
}

/* Decode the terrain.tdf bytes into m->terr (linear on-disk order). Handles a
 * raw grid directly and inflates the vleon1 per-column / ArcNET per-row zlib
 * variants via the system zlib (D-037). Leaves terr_ready 0 on any failure. */
static int terrain_decode(arc_map_loader *m, const uint8_t *buf, size_t len)
{
    terrain_clear(m);

    arc_tdf tdf;
    int rc = arc_tdf_parse(buf, len, &tdf);
    if (rc != ARC_FMT_OK) { return rc; }
    if (tdf.form == ARC_TDF_VLEON1 && tdf.mode == ARC_TDF_MODE_NOPTR) {
        return ARC_FMT_OK;
    }

    uint64_t n = terrain_entry_count(tdf.cols, tdf.rows);
    if (n == 0) { return ARC_FMT_ERANGE; }

    uint16_t *grid = (uint16_t *)malloc((size_t)n * sizeof(uint16_t));
    if (!grid) { return ARC_FMT_ENOMEM; }

    int ok = 1;
    if (tdf.grid_raw) {
        /* Raw u16[count] already bounds-checked by arc_tdf_parse. */
        for (uint64_t i = 0; i < n; i++) { grid[i] = arc_tdf_raw_at(&tdf, (size_t)i); }
    } else if (tdf.form == ARC_TDF_VLEON1 && tdf.mode == ARC_TDF_MODE_COMPRESSED) {
        /* Per column: u32 length + a zlib block of `rows` u16 (column-major,
         * matching the simple transposed layout). SA-10 §3.1 (pinned). */
        size_t cur = tdf.grid_off;
        size_t rowbytes = (size_t)tdf.rows * 2u;
        uint8_t *tmp = (uint8_t *)malloc(rowbytes ? rowbytes : 1);
        if (!tmp) { free(grid); return ARC_FMT_ENOMEM; }
        for (uint64_t c = 0; ok && c < tdf.cols; c++) {
            rc = inflate_block(buf, len, &cur, tmp, rowbytes);
            if (rc != ARC_FMT_OK) { ok = 0; break; }
            for (uint64_t r = 0; r < tdf.rows; r++) {
                grid[c * tdf.rows + r] = arc_rd_u16(tmp + (size_t)r * 2u);
            }
        }
        free(tmp);
    } else if (tdf.form == ARC_TDF_ARCNET && (tdf.flags & 1u)) {
        /* Per row: u32 length + a zlib block of `cols` u16 (row-major,
         * Tiles[y*width+x]). Framing ASSUMED pending TM-TDFVER byte-truth
         * (D-075); decode-or-fail-clean, never a crash. */
        size_t cur = tdf.grid_off;
        size_t colbytes = (size_t)tdf.cols * 2u;
        uint8_t *tmp = (uint8_t *)malloc(colbytes ? colbytes : 1);
        if (!tmp) { free(grid); return ARC_FMT_ENOMEM; }
        for (uint64_t y = 0; ok && y < tdf.rows; y++) {
            rc = inflate_block(buf, len, &cur, tmp, colbytes);
            if (rc != ARC_FMT_OK) { ok = 0; break; }
            for (uint64_t x = 0; x < tdf.cols; x++) {
                grid[y * tdf.cols + x] = arc_rd_u16(tmp + (size_t)x * 2u);
            }
        }
        free(tmp);
    } else {
        rc = ARC_FMT_ECODEC;
        ok = 0; /* unknown/undecodable compressed form */
    }

    if (!ok) { free(grid); return rc; }

    m->terr = grid;
    m->terr_cols = tdf.cols;
    m->terr_rows = tdf.rows;
    m->terr_count = n;
    m->terr_ready = 1;
    m->terr_w = (tdf.form == ARC_TDF_VLEON1) ? tdf.rows : tdf.cols;
    m->terr_h = (tdf.form == ARC_TDF_VLEON1) ? tdf.cols : tdf.rows;
    return ARC_FMT_OK;
}

/* -------------------------------------------------------------- lifecycle - */
arc_map_loader *arc_map_loader_new_with_cache(arc_map_source src, arc_cache *cache)
{
    if (!src.read || !cache) { return NULL; }
    arc_map_loader *m = (arc_map_loader *)calloc(1, sizeof *m);
    if (!m) { return NULL; }
    m->src = src;
    m->cache = cache;
    m->owns_cache = 0;
    arc_cache_set_tag_free(cache, ARC_CACHE_TAG_SECTOR, sec_value_free);
    /* Prototype set reads through the SAME source (part (c)). Uses the default
     * wire resolver (NULL), matching the sector reader, so unknown bits are
     * reported identically. */
    m->protos = arc_proto_registry_new(src, NULL, NULL);
    if (!m->protos) { free(m); return NULL; }
    return m;
}

arc_map_loader *arc_map_loader_new(arc_map_source src, size_t budget_bytes)
{
    if (!src.read) { return NULL; }
    size_t budget = budget_bytes ? budget_bytes : ARC_CACHE_DEFAULT_BUDGET;
    arc_cache *cache = arc_cache_new(budget, NULL);
    if (!cache) { return NULL; }
    arc_map_loader *m = arc_map_loader_new_with_cache(src, cache);
    if (!m) { arc_cache_free(cache); return NULL; }
    m->owns_cache = 1;
    return m;
}

void arc_map_loader_free(arc_map_loader *m)
{
    if (!m) { return; }
    for (size_t i = 0; i < m->live_count; i++) {
        if (m->live[i].used && m->live[i].handle) {
            arc_cache_release(m->cache, m->live[i].handle);
        }
    }
    if (m->owns_cache) {
        arc_cache_free(m->cache);
    } else {
        arc_cache_trim_tag(m->cache, ARC_CACHE_TAG_SECTOR);
    }
    arc_proto_registry_free(m->protos);
    terrain_clear(m);
    free(m);
}

arc_cache *arc_map_loader_cache(arc_map_loader *m)
{
    return m ? m->cache : NULL;
}

static int load_map_context(arc_map_loader *m, const char *map_dir)
{
    if (!map_dir) { return ARC_FMT_EINVAL; }
    size_t dl = strlen(map_dir);
    if (dl + 1 > sizeof m->map_dir) { return ARC_FMT_EINVAL; }
    memcpy(m->map_dir, map_dir, dl + 1);

    m->width = m->height = 0;
    terrain_clear(m);

    char   path[600];
    void  *data = NULL;
    size_t dn = 0;

    /* map.prp (dimensions) — optional. */
    if (arc_map_file_path(m->map_dir, ARC_MAP_FILE_PRP, path, sizeof path) == 0) {
        int rrc = m->src.read(m->src.ctx, path, &data, &dn);
        if (rrc == 0 && data) {
            arc_map_prp prp;
            int rc = arc_map_prp_parse((const uint8_t *)data, dn, &prp);
            free(data);
            data = NULL;
            if (rc != ARC_FMT_OK) { return rc; }
            /* All public tile coordinates and the co-op world use int. */
            if (prp.limit_x > INT_MAX || prp.limit_y > INT_MAX) { return ARC_FMT_ERANGE; }
            m->width = prp.limit_x;
            m->height = prp.limit_y;
        } else {
            if (data) { free(data); data = NULL; }
            if (m->src.exists && m->src.exists(m->src.ctx, path) > 0) {
                return ARC_FMT_EIO;
            }
        }
    }

    /* terrain.tdf is optional, but a present invalid file is a hard error. */
    if (arc_map_file_path(m->map_dir, ARC_MAP_FILE_TERRAIN, path, sizeof path) == 0) {
        int rrc = m->src.read(m->src.ctx, path, &data, &dn);
        if (rrc == 0 && data) {
            int rc = terrain_decode(m, (const uint8_t *)data, dn);
            free(data);
            data = NULL;
            if (rc != ARC_FMT_OK) {
                m->width = m->height = 0;
                return rc;
            }
            if ((m->width == 0 || m->height == 0) && m->terr_ready &&
                m->terr_w > 0 && m->terr_h > 0) {
                if (m->terr_w > (uint64_t)INT_MAX / ARC_SEC_SIDE ||
                    m->terr_h > (uint64_t)INT_MAX / ARC_SEC_SIDE) {
                    m->width = m->height = 0;
                    terrain_clear(m);
                    return ARC_FMT_ERANGE;
                }
                uint64_t tw = m->terr_w * ARC_SEC_SIDE;
                uint64_t th = m->terr_h * ARC_SEC_SIDE;
                if (m->width == 0) { m->width = tw; }
                if (m->height == 0) { m->height = th; }
            }
        } else {
            if (data) { free(data); data = NULL; }
            if (m->src.exists && m->src.exists(m->src.ctx, path) > 0) {
                m->width = m->height = 0;
                return ARC_FMT_EIO;
            }
        }
    }
    return ARC_FMT_OK;
}

int arc_map_loader_open(arc_map_loader *m, const char *map_dir)
{
    if (!m) { return ARC_FMT_EINVAL; }
    release_working_set(m);
    return load_map_context(m, map_dir);
}

int arc_map_loader_transition(arc_map_loader *m, const char *new_map_dir)
{
    /* Same path as open(): both release the working set first (D-034). The
     * distinct name documents the per-map transition at the call site. */
    return arc_map_loader_open(m, new_map_dir);
}

uint64_t arc_map_loader_width(const arc_map_loader *m)  { return m ? m->width : 0; }
uint64_t arc_map_loader_height(const arc_map_loader *m) { return m ? m->height : 0; }
uint64_t arc_map_loader_generation(const arc_map_loader *m) { return m ? m->live_gen : 0; }
uint64_t arc_map_loader_map_generation(const arc_map_loader *m) { return m ? m->map_gen : 0u; }

/* ------------------------------------------------------------------- view - */
static int live_in_range(const live_sector *ls, uint32_t sx0, uint32_t sy0,
                         uint32_t sx1, uint32_t sy1)
{
    return (uint32_t)ls->sx >= sx0 && (uint32_t)ls->sx <= sx1 &&
           (uint32_t)ls->sy >= sy0 && (uint32_t)ls->sy <= sy1;
}

static int update_view(arc_map_loader *m, int x0, int y0, int w, int h,
                       int keep_pad_tiles)
{
    if (!m) { return ARC_FMT_EINVAL; }

    uint32_t sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    uint32_t kx0 = 0, ky0 = 0, kx1 = 0, ky1 = 0;
    uint64_t load_count = 0;
    int has_view = 0;
    if (m->width > 0 && m->height > 0 && w > 0 && h > 0) {
        int64_t tx0 = x0 < 0 ? 0 : x0;
        int64_t ty0 = y0 < 0 ? 0 : y0;
        int64_t tx1 = (int64_t)x0 + w - 1;
        int64_t ty1 = (int64_t)y0 + h - 1;
        if (tx1 >= (int64_t)m->width) { tx1 = (int64_t)m->width - 1; }
        if (ty1 >= (int64_t)m->height) { ty1 = (int64_t)m->height - 1; }
        if (tx0 <= tx1 && ty0 <= ty1) {
            sx0 = arc_tile_to_sector((uint32_t)tx0);
            sx1 = arc_tile_to_sector((uint32_t)tx1);
            sy0 = arc_tile_to_sector((uint32_t)ty0);
            sy1 = arc_tile_to_sector((uint32_t)ty1);
            load_count = ((uint64_t)sx1 - sx0 + 1) * ((uint64_t)sy1 - sy0 + 1);
            if (load_count > ARC_MAP_MAX_LIVE_SECTORS) { return ARC_FMT_ERANGE; }
            has_view = 1;
            int64_t ktx0 = tx0 - keep_pad_tiles;
            int64_t kty0 = ty0 - keep_pad_tiles;
            int64_t ktx1 = tx1 + keep_pad_tiles;
            int64_t kty1 = ty1 + keep_pad_tiles;
            if (ktx1 >= (int64_t)m->width) { ktx1 = (int64_t)m->width - 1; }
            if (kty1 >= (int64_t)m->height) { kty1 = (int64_t)m->height - 1; }
            kx0 = arc_tile_to_sector(ktx0 < 0 ? 0u : (uint32_t)ktx0);
            ky0 = arc_tile_to_sector(kty0 < 0 ? 0u : (uint32_t)kty0);
            kx1 = arc_tile_to_sector((uint32_t)ktx1);
            ky1 = arc_tile_to_sector((uint32_t)kty1);
        }
    }

    /* Unpin departures before acquiring: a full cache can now evict them. */
    for (size_t i = 0; i < m->live_count; i++) {
        live_sector *ls = &m->live[i];
        if (!ls->used) { continue; }
        ls->in_view = has_view && live_in_range(ls, kx0, ky0, kx1, ky1);
        if (!ls->in_view) { drop_live(m, ls); }
    }
    if (has_view && keep_pad_tiles > 0) {
        uint64_t needed = load_count;
        for (size_t i = 0; i < m->live_count; i++) {
            const live_sector *ls = &m->live[i];
            /* Load-range residents already count toward load_count. */
            if (ls->used && !live_in_range(ls, sx0, sy0, sx1, sy1)) { needed++; }
        }
        for (size_t i = 0; needed > ARC_MAP_MAX_LIVE_SECTORS && i < m->live_count; i++) {
            live_sector *ls = &m->live[i];
            if (ls->used && !live_in_range(ls, sx0, sy0, sx1, sy1)) {
                drop_live(m, ls);
                needed--;
            }
        }
    }
    if (has_view) {
        for (uint32_t sy = sy0; sy <= sy1; sy++) {
            for (uint32_t sx = sx0; sx <= sx1; sx++) {
                uint64_t key = arc_sector_key(sx, sy);
                if (find_live_idx(m, key) >= 0) { continue; }
                arc_cache_key ck = { key, 0u };
                arc_cache_entry *e = arc_cache_acquire_tagged(
                    m->cache, ARC_CACHE_TAG_SECTOR, ck, sec_loader, m);
                if (!e) { continue; }
                live_sector *slot = alloc_live_slot(m, key);
                if (!slot) { arc_cache_release(m->cache, e); return ARC_FMT_ERANGE; }
                slot->used = slot->in_view = 1;
                slot->key = key;
                slot->sx = (int)sx;
                slot->sy = (int)sy;
                slot->handle = e;
                slot->sec = (arc_sec *)arc_cache_data(e, NULL);
            }
        }
    }

    /* Release residents that fell out of view. */
    size_t resident = 0, high = 0;
    for (size_t i = 0; i < m->live_count; i++) {
        if (!m->live[i].used) { continue; }
        if (!m->live[i].in_view) { drop_live(m, &m->live[i]); continue; }
        resident++;
        high = i + 1;
    }
    m->live_count = high;
    return (int)resident;
}

int arc_map_loader_view(arc_map_loader *m, int x0, int y0, int w, int h)
{
    return update_view(m, x0, y0, w, h, 0);
}

int arc_map_loader_view_hysteresis(arc_map_loader *m, int x0, int y0, int w, int h,
                                   int keep_pad_tiles)
{
    if (keep_pad_tiles <= 0) { return arc_map_loader_view(m, x0, y0, w, h); }
    return update_view(m, x0, y0, w, h, keep_pad_tiles);
}

int arc_map_loader_warm_sector(arc_map_loader *m, uint32_t sx, uint32_t sy)
{
    if (!m || (uint64_t)sx * ARC_SEC_SIDE >= m->width ||
        (uint64_t)sy * ARC_SEC_SIDE >= m->height) { return 0; }

    uint64_t key = arc_sector_key(sx, sy);
    arc_cache_key ck = { key, 0u };
    if (find_live_idx(m, key) >= 0 ||
        arc_cache_contains_tagged(m->cache, ARC_CACHE_TAG_SECTOR, ck)) { return 0; }

    arc_cache_entry *e = arc_cache_acquire_tagged(
        m->cache, ARC_CACHE_TAG_SECTOR, ck, sec_loader, m);
    if (!e) { return 0; }
    arc_cache_release(m->cache, e);
    return 1;
}

int arc_map_loader_prefetch_sector(arc_map_loader *m, uint32_t sx, uint32_t sy)
{
    if (!m || !m->src.prefetch || (uint64_t)sx * ARC_SEC_SIDE >= m->width ||
        (uint64_t)sy * ARC_SEC_SIDE >= m->height) { return 0; }

    uint64_t key = arc_sector_key(sx, sy);
    arc_cache_key ck = { key, 0u };
    if (find_live_idx(m, key) >= 0 ||
        arc_cache_contains_tagged(m->cache, ARC_CACHE_TAG_SECTOR, ck)) { return 0; }

    char path[600];
    if (arc_map_sector_path(m->map_dir, sx, sy, path, sizeof path) != 0) { return 0; }
    m->src.prefetch(m->src.ctx, path);
    return 1;
}

int arc_map_loader_has_prefetch(const arc_map_loader *m)
{
    return (m && m->src.prefetch) ? 1 : 0;
}

int arc_map_loader_prefetch_path(arc_map_loader *m, const char *path)
{
    if (!m || !m->src.prefetch || !path || !path[0]) { return 0; }
    m->src.prefetch(m->src.ctx, path);
    return 1;
}

int arc_map_loader_sample_cached_tiles(arc_map_loader *m, uint32_t sx, uint32_t sy,
                                       uint32_t *cursor, uint32_t *tiles_out,
                                       size_t max_tiles)
{
    if (!m || !cursor || !tiles_out || max_tiles == 0u ||
        (uint64_t)sx * ARC_SEC_SIDE >= m->width ||
        (uint64_t)sy * ARC_SEC_SIDE >= m->height) { return 0; }

    uint64_t key = arc_sector_key(sx, sy);
    int live_idx = find_live_idx(m, key);
    arc_cache_entry *e = NULL;
    const arc_sec *sec;
    if (live_idx >= 0) {
        sec = m->live[live_idx].sec;
    } else {
        arc_cache_key ck = { key, 0u };
        if (!arc_cache_contains_tagged(m->cache, ARC_CACHE_TAG_SECTOR, ck)) { return 0; }
        e = arc_cache_acquire_tagged(m->cache, ARC_CACHE_TAG_SECTOR, ck, sec_loader, m);
        if (!e) { return 0; }
        sec = arc_cache_data(e, NULL);
    }

    size_t n = 0;
    for (size_t step = 0; step < max_tiles; step++) {
        uint32_t idx = *cursor & 4095u;
        *cursor = (*cursor + 73u) & 4095u;
        uint32_t t = arc_sec_tile(sec, idx & 63u, idx >> 6);
        if (t != 0u) { tiles_out[n++] = t; }
    }
    if (e) { arc_cache_release(m->cache, e); }
    return (int)n;
}

/* ---------------------------------------------------------------- queries - */
static const arc_sec *sector_for_tile(const arc_map_loader *m, int tx, int ty)
{
    if (tx < 0 || ty < 0) { return NULL; }
    uint64_t key = arc_sector_key(arc_tile_to_sector((uint32_t)tx),
                                  arc_tile_to_sector((uint32_t)ty));
    int idx = find_live_idx(m, key);
    return idx >= 0 ? m->live[idx].sec : NULL;
}

uint32_t arc_map_tile(const arc_map_loader *m, int tx, int ty)
{
    if (!m) { return 0; }
    const arc_sec *s = sector_for_tile(m, tx, ty);
    if (!s) { return 0; }
    return arc_sec_tile(s, (unsigned)(tx & 63), (unsigned)(ty & 63));
}

const arc_sec *arc_map_loader_sector_sec(const arc_map_loader *m,
                                         uint32_t sx, uint32_t sy)
{
    if (!m) { return NULL; }
    int idx = find_live_idx(m, arc_sector_key(sx, sy));
    return idx >= 0 ? m->live[idx].sec : NULL;
}

const arc_sec *arc_map_loader_sector_sec_gen(const arc_map_loader *m,
                                             uint32_t sx, uint32_t sy, uint64_t *gen_out)
{
    int idx = m && sx <= ARC_SECTOR_X_MASK ? find_live_idx(m, arc_sector_key(sx, sy)) : -1;
    const live_sector *ls = idx >= 0 ? &m->live[idx] : NULL;
    if (gen_out) { *gen_out = ls ? ls->slot_gen : 0u; }
    return ls ? ls->sec : NULL;
}

uint32_t arc_map_roof_at(const arc_map_loader *m, int tx, int ty)
{
    if (!m) { return 0xFFFFFFFFu; }
    const arc_sec *s = sector_for_tile(m, tx, ty);
    if (!s) { return 0xFFFFFFFFu; }
    return arc_sec_roof_at(s, (unsigned)(tx & 63), (unsigned)(ty & 63));
}

int32_t arc_map_sector_light_scheme(const arc_map_loader *m, int tx, int ty)
{
    if (!m) { return -1; }
    const arc_sec *s = sector_for_tile(m, tx, ty);
    if (!s) { return -1; }
    arc_sec_info info;
    if (arc_sec_get_info(s, &info) != ARC_FMT_OK) { return -1; }
    return info.light_scheme_idx;
}

/* ARC-15 (audit #13): sound-scheme twins of the light-scheme accessor. */
int32_t arc_map_sector_music_scheme(const arc_map_loader *m, int tx, int ty)
{
    if (!m) { return -1; }
    const arc_sec *s = sector_for_tile(m, tx, ty);
    if (!s) { return -1; }
    arc_sec_info info;
    if (arc_sec_get_info(s, &info) != ARC_FMT_OK) { return -1; }
    return info.music_scheme_idx;
}

int32_t arc_map_sector_ambient_scheme(const arc_map_loader *m, int tx, int ty)
{
    if (!m) { return -1; }
    const arc_sec *s = sector_for_tile(m, tx, ty);
    if (!s) { return -1; }
    arc_sec_info info;
    if (arc_sec_get_info(s, &info) != ARC_FMT_OK) { return -1; }
    return info.ambient_scheme_idx;
}

int arc_map_blocked(const arc_map_loader *m, int tx, int ty)
{
    if (!m) { return 0; }
    const arc_sec *s = sector_for_tile(m, tx, ty);
    if (!s) { return 0; }
    unsigned lx = (unsigned)(tx & 63);
    unsigned ly = (unsigned)(ty & 63);
    if (arc_sec_blocked(s, lx, ly)) { return 1; }
    if (arc_sec_has_tiles(s)) {
        uint32_t tw = arc_sec_tile(s, lx, ly);
        if ((tw >> 28) == 11u && (tw & 1u) == 0u) { return 1; }
    }
    return 0;
}

int arc_map_walkable(const arc_map_loader *m, int tx, int ty)
{
    if (!m) { return 0; }
    if (tx < 0 || ty < 0) { return 0; }
    if (m->width > 0 && (uint64_t)tx >= m->width) { return 0; }
    if (m->height > 0 && (uint64_t)ty >= m->height) { return 0; }
    return !arc_map_blocked(m, tx, ty);
}

static int coop_walkable_cb(void *ctx, int x, int y)
{
    return arc_map_walkable((const arc_map_loader *)ctx, x, y);
}

arc_coop_world arc_map_coop_world(arc_map_loader *m)
{
    arc_coop_world w;
    memset(&w, 0, sizeof w);
    w.ctx = m;
    w.walkable = coop_walkable_cb;
    w.visible = NULL;  /* leash's concern (SA-13 LOS / fallback, B-051) */
    if (m) {
        uint64_t ww = m->width, hh = m->height;
        w.map_w = ww > (uint64_t)INT_MAX ? INT_MAX : (int)ww;
        w.map_h = hh > (uint64_t)INT_MAX ? INT_MAX : (int)hh;
    }
    return w;
}

/* -------------------------------------------------- prototype inheritance - */
arc_proto_registry *arc_map_loader_protos(arc_map_loader *m)
{
    return m ? m->protos : NULL;
}

int arc_map_resolve_object_field(arc_map_loader *m, const arc_obj *obj,
                                 const uint8_t *obj_base, size_t obj_len,
                                 uint32_t bit, arc_resolved_field *out)
{
    if (!m) { return ARC_FMT_EINVAL; }
    return arc_proto_resolve_field(m->protos, obj, obj_base, obj_len, bit, out);
}

/* ---------------------------------------------------------------- terrain - */
int      arc_map_terrain_ready(const arc_map_loader *m) { return m && m->terr_ready; }
uint64_t arc_map_terrain_cols(const arc_map_loader *m)  { return m ? m->terr_cols : 0; }
uint64_t arc_map_terrain_rows(const arc_map_loader *m)  { return m ? m->terr_rows : 0; }

uint16_t arc_map_terrain_at(const arc_map_loader *m, uint64_t index)
{
    if (!m || !m->terr_ready || index >= m->terr_count) { return 0; }
    return m->terr[index];
}

static void normalize_terrain_name(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0) return;
    dst[0] = '\0';
    if (!src || src_len == 0) return;

    size_t start = 0;
    while (start < src_len && (src[start] == ' ' || src[start] == '\t' ||
                               src[start] == '\r' || src[start] == '\n')) {
        start++;
    }
    size_t end = src_len;
    while (end > start && (src[end - 1] == ' ' || src[end - 1] == '\t' ||
                           src[end - 1] == '\r' || src[end - 1] == '\n')) {
        end--;
    }
    if (start >= end) return;

    size_t len = end - start;
    if (len >= dst_cap) len = dst_cap - 1;
    memcpy(dst, src + start, len);
    dst[len] = '\0';

    for (size_t i = 0; i + 1 < len; i++) {
        if ((dst[i] == '/' || dst[i] == '\\') && (dst[i + 1] == 'b' || dst[i + 1] == 'B')) {
            dst[i] = '\0';
            break;
        }
    }
    size_t cur_len = strlen(dst);
    while (cur_len > 0 && (dst[cur_len - 1] == ' ' || dst[cur_len - 1] == '\t' ||
                           dst[cur_len - 1] == '\r' || dst[cur_len - 1] == '\n')) {
        dst[--cur_len] = '\0';
    }
}

static void ensure_terr_mes(arc_map_loader *m)
{
    if (!m || m->terr_mes_loaded) return;
    m->terr_mes_loaded = 1;

    void *raw = NULL;
    size_t rawlen = 0;
    int rc = m->src.read(m->src.ctx, "terrain\\terrain.mes", &raw, &rawlen);
    if (rc != 0 || !raw) {
        rc = m->src.read(m->src.ctx, "terrain/terrain.mes", &raw, &rawlen);
    }
    if (rc != 0 || !raw) return;

    arc_mes *mes = arc_mes_parse((const uint8_t *)raw, rawlen, NULL);
    free(raw);
    if (!mes) return;

    for (int k = 0; k < 32; k++) {
        const arc_mes_entry *e = arc_mes_lookup(mes, k);
        if (e && e->text) {
            normalize_terrain_name(e->text, e->text_len, m->terr_names[k], sizeof(m->terr_names[k]));
        } else {
            m->terr_names[k][0] = '\0';
        }
    }
    arc_mes_free(mes);
}

static int resolve_terrain_sec_path(const arc_map_loader *m, uint16_t tid, char *out, size_t cap)
{
    unsigned variant = (unsigned)(tid & 0x03u);
    unsigned edge    = (unsigned)((tid >> 2) & 0x0Fu);
    unsigned sec_t   = (unsigned)((tid >> 6) & 0x1Fu);
    unsigned base_t  = (unsigned)((tid >> 11) & 0x1Fu);

    if (base_t >= 32 || m->terr_names[base_t][0] == '\0') {
        return -1;
    }

    if (base_t == sec_t || edge == 0u) {
        uint64_t off = (uint64_t)(variant & 1u) | (((uint64_t)(variant >> 1)) << 26);
        snprintf(out, cap, "terrain\\%s\\%llu.sec", m->terr_names[base_t], (unsigned long long)off);
        return 0;
    }

    if (sec_t >= 32 || m->terr_names[sec_t][0] == '\0') {
        return -1;
    }

    static const int64_t trans_offs[16] = {
        -1,
        1,
        (int64_t)((2ULL << 26) | 1ULL),
        (int64_t)((1ULL << 26) | 1ULL),
        (int64_t)((2ULL << 26) | 3ULL),
        0,
        (int64_t)((2ULL << 26) | 2ULL),
        -1,
        3,
        2,
        -1,
        -1,
        (int64_t)((1ULL << 26) | 3ULL),
        -1,
        -1,
        -1
    };

    if (trans_offs[edge] >= 0) {
        snprintf(out, cap, "terrain\\%s to %s\\%llu.sec",
                 m->terr_names[base_t], m->terr_names[sec_t],
                 (unsigned long long)trans_offs[edge]);
        return 0;
    }
    if (trans_offs[15u - edge] >= 0) {
        snprintf(out, cap, "terrain\\%s to %s\\%llu.sec",
                 m->terr_names[sec_t], m->terr_names[base_t],
                 (unsigned long long)trans_offs[15u - edge]);
        return 0;
    }
    return -1;
}

uint32_t arc_map_terrain_tile(arc_map_loader *m, int tx, int ty)
{
    if (!m || !m->terr_ready || !m->terr || tx < 0 || ty < 0) {
        return 0u;
    }
    uint64_t sx = (uint64_t)arc_tile_to_sector((uint32_t)tx);
    uint64_t sy = (uint64_t)arc_tile_to_sector((uint32_t)ty);
    if (sx >= m->terr_w || sy >= m->terr_h) {
        return 0u;
    }
    uint64_t idx = sy * m->terr_w + sx;
    if (idx >= m->terr_count) {
        return 0u;
    }
    uint16_t tid = m->terr[idx];

    for (size_t i = 0; i < 8; i++) {
        if (m->terr_cache[i].valid && m->terr_cache[i].tid == tid) {
            return m->terr_cache[i].has_tiles ?
                m->terr_cache[i].tiles[(unsigned)(ty & 63) * ARC_SEC_SIDE + (unsigned)(tx & 63)] : 0u;
        }
    }

    ensure_terr_mes(m);
    size_t slot_idx = m->terr_cache_hand++ & 7u;
    m->terr_cache[slot_idx].valid = 1;
    m->terr_cache[slot_idx].tid = tid;
    m->terr_cache[slot_idx].has_tiles = 0;

    char path[256];
    if (resolve_terrain_sec_path(m, tid, path, sizeof path) != 0) {
        return 0u;
    }

    void *raw = NULL;
    size_t rawlen = 0;
    int rc = m->src.read(m->src.ctx, path, &raw, &rawlen);
    if (rc != 0 || !raw) {
        char slash_path[256];
        snprintf(slash_path, sizeof slash_path, "%s", path);
        for (char *p = slash_path; *p; p++) {
            if (*p == '\\') *p = '/';
        }
        rc = m->src.read(m->src.ctx, slash_path, &raw, &rawlen);
    }
    if (rc == 0 && raw) {
        arc_sec *s = NULL;
        int prc = arc_sec_parse((const uint8_t *)raw, rawlen, NULL, NULL, &s);
        free(raw);
        if (prc == ARC_FMT_OK && s) {
            for (int ly = 0; ly < (int)ARC_SEC_SIDE; ly++) {
                for (int lx = 0; lx < (int)ARC_SEC_SIDE; lx++) {
                    m->terr_cache[slot_idx].tiles[ly * (int)ARC_SEC_SIDE + lx] = arc_sec_tile(s, lx, ly);
                }
            }
            m->terr_cache[slot_idx].has_tiles = 1;
            arc_sec_free(s);
        }
    }

    return m->terr_cache[slot_idx].has_tiles ?
        m->terr_cache[slot_idx].tiles[(unsigned)(ty & 63) * ARC_SEC_SIDE + (unsigned)(tx & 63)] : 0u;
}

/* ------------------------------------------------------------ observability */
size_t arc_map_loader_resident_sectors(const arc_map_loader *m)
{
    if (!m) { return 0; }
    size_t n = 0;
    for (size_t i = 0; i < m->live_count; i++) { if (m->live[i].used) { n++; } }
    return n;
}

uint64_t arc_map_loader_decode_count(const arc_map_loader *m) { return m ? m->decode_count : 0; }
uint64_t arc_map_loader_miss_count(const arc_map_loader *m)   { return m ? m->miss_count : 0; }

void arc_map_loader_cache_stats(const arc_map_loader *m, arc_cache_stats *out)
{
    if (!out) { return; }
    if (!m) { memset(out, 0, sizeof *out); return; }
    arc_cache_get_stats(m->cache, out);
}
