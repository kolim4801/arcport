/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Map-loader tests (B-064 (a)+(b)). All byte buffers are invented in-memory;
 * no game data (CLAUDE.md / LEGAL §3). Covers:
 *   - lazy decode: a view only decodes/reads the sectors it covers;
 *   - the walkable mask matches the decoded SEC blocked bits (D-040);
 *   - a map transition releases the working set (cache bytes -> baseline, D-034);
 *   - a compressed and a raw terrain.tdf decode to identical tiles (D-037);
 *   - decoding is deterministic. */
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "art/artres.h"
#include "art/artsynth.h"
#include "core/artcache.h"
#include "core/stats.h"
#include "coop/coop.h"
#include "fmt/fmt.h"
#include "fmt/mapkey.h"
#include "fmt/sec.h"
#include "map/maploader.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- a tiny growable byte buffer (same shape as test_fmt_sec.c) ---- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu16(buf *x, uint16_t v) { uint8_t t[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; bput(x, t, 2); }
static void bu64(buf *x, uint64_t v) { for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)(v >> (8 * i)); bput(x, &c, 1); } }
static void bzeros(buf *x, size_t n) { while (n--) { uint8_t z = 0; bput(x, &z, 1); } }

/* A FULL sector: 0 lights, constant tiles, roofs, the gated blocks, and a
 * blocked mask with the given single tile set. (Mirrors test_fmt_sec.c t_sec_2
 * minus the light.) */
static buf make_sec(uint32_t tileword, unsigned blk_tx, unsigned blk_ty)
{
    buf x = {0};
    bu32(&x, 0);                                   /* light count 0 */
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&x, tileword); }
    bu32(&x, 0);                                   /* roof flag 0 => roofs present */
    for (unsigned i = 0; i < 256; i++) { bu32(&x, 0xABCD0000u + i); }
    bi32(&x, ARC_SEC_VER_FULL);
    bi32(&x, 0);                                   /* tile-script count 0 */
    bzeros(&x, ARC_SEC_SECTORSCRIPT_SIZE);         /* sector script */
    bzeros(&x, ARC_SEC_0003_SIZE);                 /* townmap/sound block */
    uint8_t mask[ARC_SEC_BLOCKMASK_BYTES] = {0};
    unsigned idx = blk_ty * 64u + blk_tx;
    mask[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    bput(&x, mask, sizeof mask);
    bi32(&x, 0);                                   /* object count 0 */
    return x;
}

/* A 24-byte map.prp with the given tile dimensions. */
static buf make_prp(uint64_t limit_x, uint64_t limit_y)
{
    buf x = {0};
    bu32(&x, 0);                /* baseTerrainType */
    bu32(&x, 0);                /* stamp */
    bu64(&x, limit_x);
    bu64(&x, limit_y);
    return x;
}

/* vleon1 header + a RAW (simple) u16 grid (column-major, index = c*rows+r).
 * rows/cols kept < 64 so arc_tdf_detect routes to the vleon1 per-sector form. */
static buf make_tdf_raw(const uint16_t *src, uint64_t cols, uint64_t rows)
{
    buf x = {0};
    bu64(&x, 0x3F99999Au);      /* SIMPLE sentinel */
    bu64(&x, rows);
    bu64(&x, cols);
    bu64(&x, 0);                /* baseType */
    for (uint64_t i = 0; i < cols * rows; i++) { bu16(&x, src[i]); }
    return x;
}

/* vleon1 header + a COMPRESSED grid: per column a u32 length + a zlib block of
 * `rows` u16 (column-major), from the same src as make_tdf_raw. */
static buf make_tdf_compressed(const uint16_t *src, uint64_t cols, uint64_t rows)
{
    buf x = {0};
    bu64(&x, ((uint64_t)1 << 32) | 0x3F99999Au); /* COMPRESSED sentinel */
    bu64(&x, rows);
    bu64(&x, cols);
    bu64(&x, 0);
    for (uint64_t c = 0; c < cols; c++) {
        uint8_t raw[256];
        size_t  rawlen = (size_t)rows * 2u;
        for (uint64_t r = 0; r < rows; r++) {
            raw[r * 2 + 0] = (uint8_t)src[c * rows + r];
            raw[r * 2 + 1] = (uint8_t)(src[c * rows + r] >> 8);
        }
        uint8_t  packed[512];
        uLongf   plen = sizeof packed;
        int z = compress2(packed, &plen, raw, (uLong)rawlen, 6);
        EXPECT(z == Z_OK);
        bu32(&x, (uint32_t)plen);
        bput(&x, packed, plen);
    }
    return x;
}

/* ---- in-memory source: a fixed table of (path -> bytes), with read counts -- */
#define SRC_MAX 64
typedef struct { char path[600]; buf data; unsigned reads; int fail_read; } src_entry;
typedef struct { src_entry e[SRC_MAX]; size_t n; } mem_src;

static void mem_add(mem_src *s, const char *path, buf data)
{
    EXPECT(s->n < SRC_MAX);
    snprintf(s->e[s->n].path, sizeof s->e[s->n].path, "%s", path);
    s->e[s->n].data = data;
    s->e[s->n].reads = 0;
    s->e[s->n].fail_read = 0;
    s->n++;
}
static int mem_read(void *ctx, const char *path, void **out, size_t *size)
{
    mem_src *s = (mem_src *)ctx;
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->e[i].path, path) == 0) {
            s->e[i].reads++;
            if (s->e[i].fail_read) { return -1; }
            void *p = malloc(s->e[i].data.n ? s->e[i].data.n : 1);
            if (!p) { return -1; }
            memcpy(p, s->e[i].data.b, s->e[i].data.n);
            *out = p;
            *size = s->e[i].data.n;
            return 0;
        }
    }
    return -1;
}
static int mem_exists(void *ctx, const char *path)
{
    mem_src *s = (mem_src *)ctx;
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->e[i].path, path) == 0) { return 1; }
    }
    return 0;
}
static unsigned reads_of(mem_src *s, const char *path)
{
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->e[i].path, path) == 0) { return s->e[i].reads; }
    }
    return 0;
}
static void mem_free(mem_src *s)
{
    for (size_t i = 0; i < s->n; i++) { free(s->e[i].data.b); }
}

static void sec_path(char *out, size_t n, const char *dir, uint32_t sx, uint32_t sy)
{
    EXPECT(arc_map_sector_path(dir, sx, sy, out, n) == 0);
}

/* ------------------------------------------------------------ the tests --- */

/* Lazy decode: a view decodes exactly the sectors it covers, and re-viewing an
 * already-resident sector does not re-read or re-decode it. */
static void t_lazy_decode(void)
{
    mem_src src = {0};
    const char *dir = "maps\\lazy";
    char p[600];
    char pp[600]; snprintf(pp, sizeof pp, "%s\\map.prp", dir);
    mem_add(&src, pp, make_prp(256, 256));                     /* 4x4 sectors */
    for (uint32_t sy = 0; sy < 4; sy++) {
        for (uint32_t sx = 0; sx < 4; sx++) {
            sec_path(p, sizeof p, dir, sx, sy);
            mem_add(&src, p, make_sec(0x2A, 5, 3));
        }
    }

    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL);
    EXPECT(arc_map_loader_open(m, dir) == ARC_FMT_OK);
    EXPECT(arc_map_loader_width(m) == 256 && arc_map_loader_height(m) == 256);

    /* View one sector: exactly one decode, exactly one .sec read. */
    EXPECT(arc_map_loader_view(m, 0, 0, 64, 64) == 1);
    EXPECT(arc_map_loader_resident_sectors(m) == 1);
    EXPECT(arc_map_loader_decode_count(m) == 1);
    sec_path(p, sizeof p, dir, 0, 0); EXPECT(reads_of(&src, p) == 1);
    sec_path(p, sizeof p, dir, 1, 0); EXPECT(reads_of(&src, p) == 0); /* never touched */
    sec_path(p, sizeof p, dir, 3, 3); EXPECT(reads_of(&src, p) == 0);

    /* Widen to a 2x2 sector block: three NEW decodes; (0,0) stays a hit. */
    EXPECT(arc_map_loader_view(m, 0, 0, 128, 128) == 4);
    EXPECT(arc_map_loader_decode_count(m) == 4);
    sec_path(p, sizeof p, dir, 0, 0); EXPECT(reads_of(&src, p) == 1); /* not re-read */
    sec_path(p, sizeof p, dir, 1, 1); EXPECT(reads_of(&src, p) == 1);
    sec_path(p, sizeof p, dir, 3, 3); EXPECT(reads_of(&src, p) == 0); /* still off-screen */

    arc_map_loader_free(m);
    mem_free(&src);
}

/* The walkable mask matches the decoded SEC blocked bits. */
/* A colliding probe chain must survive deletion/reinsertion, including keys
 * above 32 bits and slots reused after departures. */
static void t_live_hash_generation(void)
{
    uint64_t buckets[512];
    for (size_t i = 0; i < 512; i++) { buckets[i] = UINT64_MAX; }
    uint64_t a = UINT64_MAX, b = UINT64_MAX;
    for (uint32_t sy = 128; sy < 136 && b == UINT64_MAX; sy++) {
        for (uint32_t sx = 0; sx < 32; sx++) {
            uint64_t key = arc_sector_key(sx, sy);
            unsigned h = (unsigned)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 55);
            if (buckets[h] != UINT64_MAX) { a = buckets[h]; b = key; break; }
            buckets[h] = key;
        }
    }
    EXPECT(a != UINT64_MAX && b != UINT64_MAX);
    if (b == UINT64_MAX) { return; }
    uint32_t ax, ay, bx, by;
    arc_sector_key_unpack(a, &ax, &ay);
    arc_sector_key_unpack(b, &bx, &by);
    mem_src src = {0};
    mem_add(&src, "map\\map.prp", make_prp(32 * 64, 136 * 64));
    char path[600];
    sec_path(path, sizeof path, "map", ax, ay); mem_add(&src, path, make_sec(11, 5, 3));
    sec_path(path, sizeof path, "map", bx, by); mem_add(&src, path, make_sec(22, 6, 4));
    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL);
    EXPECT(arc_map_loader_generation(NULL) == 0);
    EXPECT(arc_map_loader_open(m, "map") == ARC_FMT_OK);
    uint64_t gen = arc_map_loader_generation(m);
    for (int i = 0; i < 16; i++) {
        EXPECT(arc_map_loader_view(m, 0, 128 * 64, 32 * 64, 8 * 64) == 2);
        EXPECT(arc_map_loader_generation(m) > gen);
        gen = arc_map_loader_generation(m);
        EXPECT(arc_map_tile(m, (int)ax * 64, (int)ay * 64) == 11);
        EXPECT(arc_map_tile(m, (int)bx * 64, (int)by * 64) == 22);
        EXPECT(arc_map_blocked(m, (int)bx * 64 + 6, (int)by * 64 + 4) == 1);
        EXPECT(arc_map_loader_sector_sec(m, ax, ay) != NULL);
        EXPECT(arc_map_loader_view(m, 0, 128 * 64, 32 * 64, 8 * 64) == 2);
        EXPECT(arc_map_loader_generation(m) == gen);
        EXPECT(arc_map_loader_view(m, 0, 0, 32 * 64, 9 * 64) == ARC_FMT_ERANGE);
        EXPECT(arc_map_loader_generation(m) == gen);
        /* Delete the first member of the probe chain; the second stays live. */
        EXPECT(arc_map_loader_view(m, (int)bx * 64, (int)by * 64, 64, 64) == 1);
        EXPECT(arc_map_loader_generation(m) > gen);
        gen = arc_map_loader_generation(m);
        EXPECT(arc_map_loader_sector_sec(m, ax, ay) == NULL);
        EXPECT(arc_map_tile(m, (int)ax * 64, (int)ay * 64) == 0);
        EXPECT(arc_map_tile(m, (int)bx * 64, (int)by * 64) == 22);
    }
    EXPECT(arc_map_loader_transition(m, "map") == ARC_FMT_OK);
    EXPECT(arc_map_loader_generation(m) > gen);
    EXPECT(arc_map_loader_sector_sec(m, bx, by) == NULL);
    gen = arc_map_loader_generation(m);
    EXPECT(arc_map_loader_transition(m, "map") == ARC_FMT_OK);
    EXPECT(arc_map_loader_generation(m) > gen);
    arc_map_loader_free(m);
    mem_free(&src);
}

static void t_walkable_mask(void)
{
    mem_src src = {0};
    const char *dir = "maps\\walk";
    char p[600], pp[600];
    snprintf(pp, sizeof pp, "%s\\map.prp", dir);
    mem_add(&src, pp, make_prp(128, 128));
    sec_path(p, sizeof p, dir, 0, 0);
    mem_add(&src, p, make_sec(0x2A, 5, 3));   /* blocked tile (5,3) */

    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(arc_map_loader_open(m, dir) == ARC_FMT_OK);
    EXPECT(arc_map_loader_view(m, 0, 0, 64, 64) == 1);

    EXPECT(arc_map_tile(m, 5, 3) == 0x2A);
    EXPECT(arc_map_blocked(m, 5, 3) == 1);
    EXPECT(arc_map_blocked(m, 6, 3) == 0);
    EXPECT(arc_map_walkable(m, 5, 3) == 0);   /* blocked tile */
    EXPECT(arc_map_walkable(m, 6, 3) == 1);   /* free tile in a resident sector */

    /* Out-of-bounds is not walkable; an in-bounds but non-resident sector is
     * treated as walkable (residency is streaming, not terrain). */
    EXPECT(arc_map_walkable(m, -1, 0) == 0);
    EXPECT(arc_map_walkable(m, 500, 500) == 0);      /* out of map */
    EXPECT(arc_map_walkable(m, 100, 100) == 1);      /* in map, sector not resident */
    EXPECT(arc_map_tile(m, 100, 100) == 0);          /* non-resident reads 0 */

    /* The co-op world hook routes to the same walkable provider (D-040). */
    arc_coop_world w = arc_map_coop_world(m);
    EXPECT(w.map_w == 128 && w.map_h == 128);
    EXPECT(w.walkable(w.ctx, 5, 3) == 0);
    EXPECT(w.walkable(w.ctx, 6, 3) == 1);
    EXPECT(w.visible == NULL);   /* LOS/fallback is the leash's concern (B-051) */

    arc_map_loader_free(m);
    mem_free(&src);
}

/* A map transition releases the working set: resident bytes return to baseline. */
static void t_transition_releases(void)
{
    mem_src src = {0};
    char p[600], pp[600];
    const char *a = "maps\\a", *b = "maps\\b";
    snprintf(pp, sizeof pp, "%s\\map.prp", a); mem_add(&src, pp, make_prp(128, 128));
    snprintf(pp, sizeof pp, "%s\\map.prp", b); mem_add(&src, pp, make_prp(128, 128));
    for (uint32_t sy = 0; sy < 2; sy++) {
        for (uint32_t sx = 0; sx < 2; sx++) {
            sec_path(p, sizeof p, a, sx, sy); mem_add(&src, p, make_sec(0x2A, 5, 3));
            sec_path(p, sizeof p, b, sx, sy); mem_add(&src, p, make_sec(0x2A, 5, 3));
        }
    }

    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);

    arc_cache_stats st;
    arc_map_loader_cache_stats(m, &st);
    EXPECT(st.bytes == 0);                       /* baseline */

    EXPECT(arc_map_loader_open(m, a) == ARC_FMT_OK);
    EXPECT(arc_map_loader_view(m, 0, 0, 128, 128) == 4);
    arc_map_loader_cache_stats(m, &st);
    EXPECT(st.bytes > 0 && st.count == 4);       /* working set resident */

    EXPECT(arc_map_loader_transition(m, b) == ARC_FMT_OK);
    arc_map_loader_cache_stats(m, &st);
    EXPECT(st.bytes == 0 && st.count == 0);      /* back to baseline (trimmed) */
    EXPECT(arc_map_loader_resident_sectors(m) == 0);
    EXPECT(arc_map_loader_width(m) == 128);      /* new map context loaded */

    arc_map_loader_free(m);
    mem_free(&src);
}

/* A compressed and a raw terrain.tdf decode to identical tiles, deterministically. */
static void t_terrain_compressed_equals_raw(void)
{
    const uint64_t cols = 3, rows = 4;
    uint16_t srcg[12];
    for (uint64_t i = 0; i < cols * rows; i++) { srcg[i] = (uint16_t)(0x1000u + i * 7u); }

    mem_src src = {0};
    char pr[600], pc[600];
    const char *draw = "maps\\raw", *dcmp = "maps\\cmp";
    snprintf(pr, sizeof pr, "%s\\map.prp", draw); mem_add(&src, pr, make_prp(64, 64));
    snprintf(pc, sizeof pc, "%s\\map.prp", dcmp); mem_add(&src, pc, make_prp(64, 64));
    snprintf(pr, sizeof pr, "%s\\terrain.tdf", draw);
    mem_add(&src, pr, make_tdf_raw(srcg, cols, rows));
    snprintf(pc, sizeof pc, "%s\\terrain.tdf", dcmp);
    mem_add(&src, pc, make_tdf_compressed(srcg, cols, rows));

    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);

    EXPECT(arc_map_loader_open(m, draw) == ARC_FMT_OK);
    EXPECT(arc_map_terrain_ready(m));
    EXPECT(arc_map_terrain_cols(m) == cols && arc_map_terrain_rows(m) == rows);
    for (uint64_t i = 0; i < cols * rows; i++) { EXPECT(arc_map_terrain_at(m, i) == srcg[i]); }

    EXPECT(arc_map_loader_open(m, dcmp) == ARC_FMT_OK);
    EXPECT(arc_map_terrain_ready(m));
    EXPECT(arc_map_terrain_cols(m) == cols && arc_map_terrain_rows(m) == rows);
    for (uint64_t i = 0; i < cols * rows; i++) { EXPECT(arc_map_terrain_at(m, i) == srcg[i]); }

    /* Determinism: re-open the compressed map, identical values again. */
    EXPECT(arc_map_loader_open(m, dcmp) == ARC_FMT_OK);
    for (uint64_t i = 0; i < cols * rows; i++) { EXPECT(arc_map_terrain_at(m, i) == srcg[i]); }

    arc_map_loader_free(m);
    mem_free(&src);
}


static void t_terrain_dimension_fallback(void)
{
    const uint16_t grid[12] = {0};
    const struct {
        int has_prp;
        uint64_t prp_width, prp_height;
        uint64_t width, height;
    } cases[] = {
        {0, 0, 0, 256, 192},
        {1, 0, 64, 256, 64},
        {1, 64, 0, 64, 192},
        {1, 64, 128, 64, 128},
    };
    /* The vleon1 grid stores X in rows and Y in columns. */
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        mem_src src = {0};
        if (cases[i].has_prp) {
            mem_add(&src, "map\\map.prp", make_prp(cases[i].prp_width, cases[i].prp_height));
        }
        mem_add(&src, "map\\terrain.tdf", make_tdf_raw(grid, 3, 4));
        arc_map_source ms = { &src, mem_read, NULL, mem_exists, NULL };
        arc_map_loader *m = arc_map_loader_new(ms, 0);
        EXPECT(arc_map_loader_open(m, "map") == ARC_FMT_OK);
        EXPECT(arc_map_terrain_ready(m));
        EXPECT(arc_map_loader_width(m) == cases[i].width);
        EXPECT(arc_map_loader_height(m) == cases[i].height);
        arc_map_loader_free(m);
        mem_free(&src);
    }
}

/* Dimension conversion boundaries, including the former UBSan overflow. */
static void t_dimension_bounds(void)
{
    const uint64_t dims[] = {0, 1, INT_MAX, (uint64_t)INT_MAX + 1,
                            INT64_MAX, UINT64_C(0x8000000000000000), UINT64_MAX};
    for (size_t i = 0; i < sizeof dims / sizeof dims[0]; i++) {
        for (int axis = 0; axis < 2; axis++) {
            mem_src src = {0};
            mem_add(&src, "map\\map.prp", make_prp(axis ? 64 : dims[i], axis ? dims[i] : 64));
            arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
            arc_map_loader *m = arc_map_loader_new(ms, 0);
            EXPECT(arc_map_loader_open(m, "map") == (dims[i] > INT_MAX ? ARC_FMT_ERANGE : ARC_FMT_OK));
            EXPECT(arc_map_loader_view(m, INT_MAX, INT_MIN, INT_MAX, INT_MAX) == 0);
            arc_map_loader_free(m);
            mem_free(&src);
        }
    }
}

static void t_full_cache_scroll(void)
{
    mem_src src = {0};
    mem_add(&src, "map\\map.prp", make_prp(128, 64));
    char p[600];
    buf a = make_sec(11, 0, 0);
    size_t budget = a.n;
    sec_path(p, sizeof p, "map", 0, 0); mem_add(&src, p, a);
    sec_path(p, sizeof p, "map", 1, 0); mem_add(&src, p, make_sec(22, 1, 0));
    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, budget);
    EXPECT(arc_map_loader_open(m, "map") == ARC_FMT_OK);
    for (int i = 0; i < 4; i++) {
        int x = (i & 1) * 64;
        EXPECT(arc_map_loader_view(m, x, 0, 64, 64) == 1);
        EXPECT(arc_map_tile(m, x, 0) == (uint32_t)(x ? 22 : 11));
        arc_cache_stats st;
        arc_map_loader_cache_stats(m, &st);
        EXPECT(st.bytes == budget && st.pinned == 1 && st.rejects == 0);
    }
    arc_map_loader_free(m);
    mem_free(&src);
}

static void t_missing_view_bound(void)
{
    mem_src src = {0};
    mem_add(&src, "map\\map.prp", make_prp(INT_MAX, INT_MAX));
    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(arc_map_loader_open(m, "map") == ARC_FMT_OK);
    EXPECT(arc_map_loader_view(m, 0, 0, INT_MAX, INT_MAX) == ARC_FMT_ERANGE);
    EXPECT(arc_map_loader_miss_count(m) == 0);
    EXPECT(arc_map_loader_view(m, 0, 0, 64 * 256, 64) == 0);
    EXPECT(arc_map_loader_miss_count(m) == 256);
    EXPECT(arc_map_loader_view(m, 0, 0, 64 * 256 + 1, 64) == ARC_FMT_ERANGE);
    EXPECT(arc_map_loader_miss_count(m) == 256);
    arc_map_loader_free(m);
    mem_free(&src);
}

/* ArcNET uses row blocks; width >= 64 selects the existing reader branch. */
static buf make_arcnet(const uint16_t *values, int compressed)
{
    buf x = {0};
    bu32(&x, 0x3F99999A); bu32(&x, compressed ? 1 : 0);
    bu64(&x, 64); bu64(&x, 3); bu64(&x, 0);
    for (size_t y = 0; y < 3; y++) {
        if (!compressed) {
            for (size_t i = 0; i < 64; i++) { bu16(&x, values[y * 64 + i]); }
        } else {
            uint8_t raw[128], packed[256];
            for (size_t i = 0; i < 64; i++) {
                raw[2*i] = (uint8_t)values[y*64+i];
                raw[2*i+1] = (uint8_t)(values[y*64+i] >> 8);
            }
            uLongf n = sizeof packed;
            EXPECT(compress2(packed, &n, raw, sizeof raw, 6) == Z_OK);
            bu32(&x, (uint32_t)n); bput(&x, packed, n);
        }
    }
    return x;
}

static void t_context_errors(void)
{
    uint16_t values[192];
    for (size_t i = 0; i < 192; i++) { values[i] = (uint16_t)(i * 29); }
    for (int form = 0; form < 2; form++) {
        buf raw = form ? make_arcnet(values, 0) : make_tdf_raw(values, 3, 4);
        buf cmp = form ? make_arcnet(values, 1) : make_tdf_compressed(values, 3, 4);
        mem_src src = {0};
        mem_add(&src, "raw\\terrain.tdf", raw);
        mem_add(&src, "cmp\\terrain.tdf", cmp);
        arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
        arc_map_loader *m = arc_map_loader_new(ms, 0);
        for (size_t k = 0; k < 2; k++) {
            EXPECT(arc_map_loader_open(m, k ? "cmp" : "raw") == ARC_FMT_OK);
            EXPECT(arc_map_terrain_ready(m));
            for (size_t i = 0; i < (form ? 192u : 12u); i++) {
                EXPECT(arc_map_terrain_at(m, i) == values[i]);
            }
        }
        /* Every prefix truncation must fail cleanly, including block prefixes. */
        for (size_t n = 0; n < cmp.n; n++) {
            src.e[1].data.n = n;
            EXPECT(arc_map_loader_open(m, "cmp") < 0);
            EXPECT(!arc_map_terrain_ready(m));
        }
        src.e[1].data.n = cmp.n;
        src.e[1].data.b[36] ^= 0xFF; /* corrupt first zlib stream */
        EXPECT(arc_map_loader_open(m, "cmp") == ARC_FMT_ECODEC);
        EXPECT(!arc_map_terrain_ready(m));
        EXPECT(arc_map_loader_open(m, "absent") == ARC_FMT_OK);
        arc_map_loader_free(m);
        mem_free(&src);
    }
    mem_src src = {0};
    buf prp = make_prp(64, 64); prp.n = 23;
    mem_add(&src, "map\\map.prp", prp);
    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(arc_map_loader_open(m, "map") == ARC_FMT_ETRUNC);
    EXPECT(arc_map_loader_width(m) == 0);
    arc_map_loader_free(m);
    mem_free(&src);
}

static void t_unified_art_sector_cache(void)
{
    /* Shared value-tagged LRU cache across arc_map_loader (ARC_CACHE_TAG_SECTOR)
     * and arc_artres (ARC_CACHE_TAG_ART), B-058 / D-075. */
    mem_src src = {0};
    mem_add(&src, "maps\\u\\map.prp", make_prp(192, 64)); /* 3x1 sectors */
    buf s0 = make_sec(0x11110001u, 1, 1);
    buf s1 = make_sec(0x22220002u, 2, 2);
    buf s2 = make_sec(0x33330003u, 3, 3);
    size_t sec_sz = s0.n;
    mem_add(&src, "maps\\u\\0.sec", s0);
    mem_add(&src, "maps\\u\\1.sec", s1);
    mem_add(&src, "maps\\u\\2.sec", s2);

    /* Corrupt sector (truncated) for error-entry test. */
    buf bad_sec = make_sec(0x99999999u, 0, 0);
    bad_sec.n = 12;
    mem_add(&src, "maps\\bad\\map.prp", make_prp(64, 64));
    mem_add(&src, "maps\\bad\\0.sec", bad_sec);

    /* Synthetic 4-frame 32x32 ART (each decoded frame blob <= 32*32*4 + 160 = 4256 B)
     * plus a corrupt ART buffer. */
    size_t art_len = 0;
    uint8_t *art_bytes = arc_art_synth(4, 32, 32, &art_len);
    EXPECT(art_bytes && art_len > 0);
    buf art_buf = {0};
    bput(&art_buf, art_bytes, art_len);
    free(art_bytes);
    mem_add(&src, "art\\u.art", art_buf);

    buf bad_art = {0};
    bu32(&bad_art, 0xDEADBEEFu);
    mem_add(&src, "art\\bad.art", bad_art);

    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };

    /* Budget fits 1 sector + 2 ART frame blobs (sec_sz + 8512 B), so 2 sectors
     * or 1 sector + 3 ART frames force cross-tag eviction. */
    size_t art_blob_sz = 32u * 32u * 4u + 160u;
    size_t budget = sec_sz + 2u * art_blob_sz + 64u;
    arc_cache *shared = arc_cache_new(budget, NULL);
    EXPECT(shared != NULL);

    arc_map_loader *m = arc_map_loader_new_with_cache(ms, shared);
    arc_artres *ar = arc_artres_new_with_cache(ms, shared, 0);
    EXPECT(m && ar);
    EXPECT(arc_map_loader_cache(m) == shared);
    EXPECT(arc_artres_cache(ar) == shared);

    /* 1. Error entries of either tag are never cached as OK. */
    EXPECT(arc_map_loader_open(m, "maps\\bad") == ARC_FMT_OK);
    EXPECT(arc_map_loader_view(m, 0, 0, 16, 16) == 0);
    arc_artres_view_begin(ar);
    EXPECT(arc_artres_use(ar, "art\\missing.art", 0, NULL, NULL) == NULL);
    EXPECT(arc_artres_use(ar, "art\\bad.art", 0, NULL, NULL) == NULL);
    arc_artres_view_end(ar);

    arc_cache_stats st;
    arc_cache_get_stats(shared, &st);
    EXPECT(st.bytes == 0 && st.count == 0);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].load_fails == 1);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].inserts == 0);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].load_fails == 2);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].inserts == 0);

    /* 2. Pinned sector is never evicted when ART frames flood the budget;
     *    unpinned ART frames evict each other within the shared budget. */
    EXPECT(arc_map_loader_open(m, "maps\\u") == ARC_FMT_OK);
    EXPECT(arc_map_loader_view(m, 0, 0, 16, 16) == 1); /* pins sector (0,0) */
    for (int i = 0; i < 12; i++) {
        arc_artres_view_begin(ar);
        EXPECT(arc_artres_use(ar, "art\\u.art", (uint32_t)(i % 4), NULL, NULL) != NULL);
        arc_artres_view_end(ar);
    }
    EXPECT(arc_artres_parse_count(ar) == 1); /* parsed once across all draws/evicts */
    EXPECT(arc_map_tile(m, 0, 0) == 0x11110001u); /* pinned sector intact */
    arc_cache_get_stats(shared, &st);
    EXPECT(st.bytes <= st.budget && st.peak_bytes <= st.budget);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].pinned == 1);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].evicts == 0);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].evicts > 0);

    /* 3. Scroll to sector (1,0): unpins (0,0), evicts unpinned entries to fit
     *    (1,0). Both sector and ART evictions are tracked per tag. */
    EXPECT(arc_map_loader_view(m, 64, 0, 16, 16) == 1);
    EXPECT(arc_map_tile(m, 64, 0) == 0x22220002u);
    arc_cache_get_stats(shared, &st);
    EXPECT(st.bytes <= st.budget && st.peak_bytes <= st.budget);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].evicts >= 1);

    /* 4. Pinned ART frame is never evicted when sectors scroll. */
    EXPECT(arc_map_loader_view(m, 0, 0, 0, 0) == 0); /* unpin sector (1,0) */
    arc_artres_view_begin(ar);
    const uint32_t *p0 = arc_artres_use(ar, "art\\u.art", 0, NULL, NULL);
    const uint32_t *p1 = arc_artres_use(ar, "art\\u.art", 1, NULL, NULL);
    EXPECT(p0 && p1);
    /* Scroll to sector (2,0): fits alongside the 2 pinned ART frames, evicting
     * the unpinned sector (1,0) while keeping p0 and p1 pinned. */
    EXPECT(arc_map_loader_view(m, 128, 0, 16, 16) == 1);
    EXPECT(arc_map_tile(m, 128, 0) == 0x33330003u);
    arc_cache_get_stats(shared, &st);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].pinned == 2);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].pinned == 1);
    EXPECT(st.bytes <= st.budget && st.peak_bytes <= st.budget);
    arc_artres_view_end(ar);

    /* 5. Per-tag stats report (--stats formatting). */
    arc_stats sreport;
    arc_stats_init(&sreport);
    arc_stats_artcache_stats(&sreport, &st);
    FILE *tmp = tmpfile();
    if (tmp) {
        arc_stats_report(&sreport, tmp);
        rewind(tmp);
        char rbuf[1024];
        size_t rn = fread(rbuf, 1, sizeof rbuf - 1, tmp);
        rbuf[rn] = '\0';
        EXPECT(strstr(rbuf, "cache_tags art=(") != NULL);
        EXPECT(strstr(rbuf, "sector=(") != NULL);
        fclose(tmp);
    }

    /* 6. Transition trim of both tags: unpinned sector + unpinned ART entries
     *    are both dropped when the map transitions. */
    EXPECT(arc_map_loader_transition(m, "maps\\u") == ARC_FMT_OK);
    arc_cache_get_stats(shared, &st);
    EXPECT(st.bytes == 0 && st.count == 0 && st.pinned == 0);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].bytes == 0);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].bytes == 0);

    arc_artres_free(ar);
    arc_map_loader_free(m);
    arc_cache_free(shared);
    mem_free(&src);
}

static void t_context_eio_exists(void)
{
    /* When read of map.prp fails and exists() reports the key present -> ARC_FMT_EIO */
    {
        mem_src src = {0};
        mem_add(&src, "maps\\prpfail\\map.prp", make_prp(64, 64));
        src.e[0].fail_read = 1;

        /* With exists callback -> returns ARC_FMT_EIO */
        arc_map_source ms_with = { &src, mem_read, NULL, mem_exists, NULL };
        arc_map_loader *m1 = arc_map_loader_new(ms_with, 0);
        EXPECT(arc_map_loader_open(m1, "maps\\prpfail") == ARC_FMT_EIO);
        EXPECT(arc_map_loader_width(m1) == 0 && arc_map_loader_height(m1) == 0);
        arc_map_loader_free(m1);

        /* With exists == NULL -> keeps old absent semantics (ARC_FMT_OK, width/height 0) */
        arc_map_source ms_null = { &src, mem_read, NULL, NULL, NULL };
        arc_map_loader *m2 = arc_map_loader_new(ms_null, 0);
        EXPECT(arc_map_loader_open(m2, "maps\\prpfail") == ARC_FMT_OK);
        EXPECT(arc_map_loader_width(m2) == 0 && arc_map_loader_height(m2) == 0);
        arc_map_loader_free(m2);

        mem_free(&src);
    }

    /* When read of terrain.tdf fails and exists() reports key present -> ARC_FMT_EIO */
    {
        uint16_t values[12] = {0};
        mem_src src = {0};
        mem_add(&src, "maps\\tdffail\\map.prp", make_prp(64, 64));
        mem_add(&src, "maps\\tdffail\\terrain.tdf", make_tdf_raw(values, 3, 4));
        src.e[1].fail_read = 1;

        /* With exists callback -> returns ARC_FMT_EIO */
        arc_map_source ms_with = { &src, mem_read, NULL, mem_exists, NULL };
        arc_map_loader *m1 = arc_map_loader_new(ms_with, 0);
        EXPECT(arc_map_loader_open(m1, "maps\\tdffail") == ARC_FMT_EIO);
        EXPECT(!arc_map_terrain_ready(m1));
        EXPECT(arc_map_loader_width(m1) == 0);
        arc_map_loader_free(m1);

        /* With exists == NULL -> keeps old absent semantics (ARC_FMT_OK, terrain not ready, prp kept) */
        arc_map_source ms_null = { &src, mem_read, NULL, NULL, NULL };
        arc_map_loader *m2 = arc_map_loader_new(ms_null, 0);
        EXPECT(arc_map_loader_open(m2, "maps\\tdffail") == ARC_FMT_OK);
        EXPECT(!arc_map_terrain_ready(m2));
        EXPECT(arc_map_loader_width(m2) == 64);
        arc_map_loader_free(m2);

        mem_free(&src);
    }
}

int main(void)
{
    t_dimension_bounds();
    t_full_cache_scroll();
    t_missing_view_bound();
    t_context_errors();
    t_context_eio_exists();
    t_lazy_decode();
    t_live_hash_generation();
    t_walkable_mask();
    t_transition_releases();
    t_terrain_compressed_equals_raw();
    t_terrain_dimension_fallback();
    t_unified_art_sector_cache();
    if (fails) { printf("maploader: %d FAIL\n", fails); return 1; }
    printf("maploader: OK\n");
    return 0;
}
