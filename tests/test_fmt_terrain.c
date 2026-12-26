/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Terrain + map-assembly reader tests (SA-10 §8 T-PRP-1/T-TDF-1/T-TDF-2/
 * T-SBF-1/T-LOC-1 + jmp probe + edge/fuzz).
 * All byte buffers are invented; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/terrain.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu16(buf *x, uint16_t v) { bput(x, (uint8_t[]){ (uint8_t)v, (uint8_t)(v >> 8) }, 2); }
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bu64(buf *x, uint64_t v) { for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)(v >> (8 * i)); bput(x, &c, 1); } }

static void t_prp_1(void)   /* map.prp round-trip (§8) */
{
    buf x = {0};
    bu32(&x, 3);                 /* baseTerrainType = plains */
    bu32(&x, 0xDEADBEEFu);       /* stamp */
    bu64(&x, 960);               /* limitX */
    bu64(&x, 960);               /* limitY */
    arc_map_prp prp;
    EXPECT(arc_map_prp_parse(x.b, x.n, &prp) == ARC_FMT_OK);
    EXPECT(prp.base_terrain_type == 3 && prp.stamp == 0xDEADBEEFu);
    EXPECT(prp.limit_x == 960 && prp.limit_y == 960);
    EXPECT(prp.limit_x == (uint64_t)arc_sector_span(prp.limit_x) * 64);  /* 15*64 */
    EXPECT(arc_map_prp_parse(x.b, 23, &prp) == ARC_FMT_ETRUNC);
    free(x.b);
}

static void t_tdf_1(void)   /* vleon1 simple terrain grid (§3.1) */
{
    buf x = {0};
    bu64(&x, 0x3F99999Au);       /* sentinel: simple */
    bu64(&x, 2);                 /* sectorRows */
    bu64(&x, 2);                 /* sectorCols */
    bu64(&x, 3);                 /* originalType */
    uint16_t v = (uint16_t)((4u << 11) | (8u << 6) | (5u << 2) | 1u);
    bu16(&x, v); bu16(&x, 0); bu16(&x, 0); bu16(&x, 0);   /* u16[2*2], pointer[0] set */

    EXPECT(arc_tdf_detect(x.b, x.n) == ARC_TDF_VLEON1);
    arc_tdf t;
    EXPECT(arc_tdf_parse(x.b, x.n, &t) == ARC_FMT_OK);
    EXPECT(t.form == ARC_TDF_VLEON1 && t.mode == ARC_TDF_MODE_SIMPLE);
    EXPECT(t.rows == 2 && t.cols == 2 && t.grid_raw && t.grid_count == 4);
    arc_tdf_pointer p;
    EXPECT(arc_tdf_pointer_at(&t, 0, 0, &p) == ARC_FMT_OK);
    EXPECT(p.from_terrain == 4 && p.to_terrain == 8 && p.mixed == 5 && p.index == 1);
    free(x.b);
}

static void t_tdf_2(void)   /* header-form detection (§3.3 / TM-TDFVER) */
{
    /* ArcNET per-tile form: 1.2f float version, flags=0 (raw), width=64 (>=64
     * sector edge => per-tile), height=1, baseType, pad; then u16[64]. */
    buf a = {0};
    bu32(&a, 0x3F99999Au);       /* 1.2f */
    bu32(&a, 0);                 /* flags (raw) */
    bu64(&a, 64);                /* width  */
    bu64(&a, 1);                 /* height */
    bu32(&a, 3);                 /* baseType */
    bu32(&a, 0);                 /* padding */
    for (int i = 0; i < 64; i++) { bu16(&a, (uint16_t)i); }
    EXPECT(arc_tdf_detect(a.b, a.n) == ARC_TDF_ARCNET);
    arc_tdf ta;
    EXPECT(arc_tdf_parse(a.b, a.n, &ta) == ARC_FMT_OK);
    EXPECT(ta.form == ARC_TDF_ARCNET && ta.cols == 64 && ta.rows == 1);
    EXPECT(ta.grid_raw && ta.grid_count == 64 && ta.base_terrain_type == 3);
    EXPECT(arc_tdf_raw_at(&ta, 5) == 5);
    free(a.b);

    /* vleon1 per-sector form: same 1.2f low word but a small grid dim => vleon1. */
    buf b = {0};
    bu64(&b, 0x3F99999Au);
    bu64(&b, 2); bu64(&b, 2); bu64(&b, 0);
    bu16(&b, 0); bu16(&b, 0); bu16(&b, 0); bu16(&b, 0);
    EXPECT(arc_tdf_detect(b.b, b.n) == ARC_TDF_VLEON1);
    free(b.b);

    /* no-pointers sentinel (1.1f) => vleon1, no grid. */
    buf c = {0};
    bu64(&c, 0x3F8CCCCDu);
    bu64(&c, 15); bu64(&c, 15); bu64(&c, 0);
    arc_tdf tc;
    EXPECT(arc_tdf_detect(c.b, c.n) == ARC_TDF_VLEON1);
    EXPECT(arc_tdf_parse(c.b, c.n, &tc) == ARC_FMT_OK);
    EXPECT(tc.mode == ARC_TDF_MODE_NOPTR && !tc.grid_raw);
    free(c.b);
}

static void t_tdf_transposed(void)   /* SA-10 §3.1 simple grid is transposed */
{
    /* vleon1 simple, sectorRows=2, sectorCols=3 => u16[cols*rows]=u16[6], stored
     * transposed (column-major): entry for (sx,sy) is at sx*rows+sy. Put the
     * marker at (sx=1,sy=0) -> index 1*2+0 = 2, and a different value at index 1
     * (what the buggy sy*cols+sx would have read). */
    buf x = {0};
    bu64(&x, 0x3F99999Au);       /* sentinel simple */
    bu64(&x, 2);                 /* sectorRows */
    bu64(&x, 3);                 /* sectorCols */
    bu64(&x, 0);                 /* originalType */
    uint16_t want = (uint16_t)((4u << 11) | (8u << 6) | (5u << 2) | 1u);
    uint16_t trap = (uint16_t)((7u << 11) | (2u << 6) | (1u << 2) | 0u);
    uint16_t grid[6] = { 0, trap, want, 0, 0, 0 };  /* index 1 = trap, index 2 = want */
    for (int i = 0; i < 6; i++) { bu16(&x, grid[i]); }

    arc_tdf t;
    EXPECT(arc_tdf_parse(x.b, x.n, &t) == ARC_FMT_OK);
    EXPECT(t.form == ARC_TDF_VLEON1 && t.rows == 2 && t.cols == 3 && t.grid_count == 6);
    arc_tdf_pointer p;
    EXPECT(arc_tdf_pointer_at(&t, 1, 0, &p) == ARC_FMT_OK);
    EXPECT(p.from_terrain == 4 && p.to_terrain == 8 && p.mixed == 5 && p.index == 1);  /* index 2 */
    /* (0,0) is index 0 (empty), not the trap at index 1 — proves transposition. */
    EXPECT(arc_tdf_pointer_at(&t, 0, 0, &p) == ARC_FMT_OK && p.from_terrain == 0);
    free(x.b);
}

static void t_tdf_overflow(void)   /* P1: dimensions must not overflow the size check */
{
    /* ArcNET header, width=64 (=> per-tile form), height=2^57: cols*rows*2 wraps
     * u64. The reader must reject (ETRUNC), leave grid_raw=0, and the accessor
     * must stay in bounds for any index. */
    buf a = {0};
    bu32(&a, 0x3F99999Au); bu32(&a, 0);            /* 1.2f, flags raw */
    bu64(&a, 64); bu64(&a, (uint64_t)1 << 57);     /* width, height */
    bu32(&a, 0); bu32(&a, 0);                       /* baseType, pad (32-byte header, no grid) */
    arc_tdf t;
    EXPECT(arc_tdf_detect(a.b, a.n) == ARC_TDF_ARCNET);
    EXPECT(arc_tdf_parse(a.b, a.n, &t) == ARC_FMT_ETRUNC);
    EXPECT(!t.grid_raw && t.grid_count == 0);
    EXPECT(arc_tdf_raw_at(&t, 0) == 0);
    EXPECT(arc_tdf_raw_at(&t, ((size_t)1 << 62)) == 0);   /* no OOB read (ASan) */
    free(a.b);

    /* vleon1 simple with huge dims and no grid bytes -> ETRUNC, no grid. */
    buf b = {0};
    bu64(&b, 0x3F99999Au); bu64(&b, (uint64_t)1 << 40); bu64(&b, (uint64_t)1 << 40); bu64(&b, 0);
    arc_tdf tv;
    EXPECT(arc_tdf_parse(b.b, b.n, &tv) == ARC_FMT_ETRUNC);
    EXPECT(!tv.grid_raw);
    free(b.b);
}

static void t_sbf_1(void)   /* blocked-sector list (§4.3) */
{
    buf x = {0};
    bu32(&x, 2);
    bu64(&x, ((uint64_t)1 << 26) | 2);   /* key(2,1) */
    bu64(&x, 0);                         /* key(0,0) */
    arc_map_sbf s;
    EXPECT(arc_map_sbf_parse(x.b, x.n, &s) == ARC_FMT_OK);
    EXPECT(s.count == 2);
    uint32_t sx, sy;
    arc_sector_key_unpack(arc_map_sbf_key_at(&s, 0), &sx, &sy);
    EXPECT(sx == 2 && sy == 1);
    arc_sector_key_unpack(arc_map_sbf_key_at(&s, 1), &sx, &sy);
    EXPECT(sx == 0 && sy == 0);
    /* short buffer -> clean error */
    arc_map_sbf s2;
    EXPECT(arc_map_sbf_parse(x.b, 10, &s2) == ARC_FMT_ETRUNC);
    free(x.b);
}

static void t_loc_1(void)   /* tile <-> sector maths (§4.1/§4.2) */
{
    EXPECT(arc_loc_make(5, 3) == (((uint64_t)3 << 32) | 5));
    EXPECT(arc_loc_x(arc_loc_make(5, 3)) == 5 && arc_loc_y(arc_loc_make(5, 3)) == 3);
    EXPECT(arc_sector_key_from_tile(130, 70) == (((uint64_t)1 << 26) | 2));
    EXPECT(arc_sector_span(960) == 15);
    EXPECT(arc_sector_span(960) * arc_sector_span(960) == 225);
}

static void t_jmp_probe(void)
{
    buf x = {0};
    bu32(&x, 3);                 /* count 3 */
    for (int i = 0; i < 3 * 20; i++) { uint8_t z = 0; bput(&x, &z, 1); }  /* 60 bytes body */
    arc_map_jmp_info j;
    EXPECT(arc_map_jmp_probe(x.b, x.n, &j) == ARC_FMT_OK);
    EXPECT(j.count == 3 && j.record_size_known && j.record_size == 20);
    EXPECT(arc_map_jmp_probe(x.b, 3, &j) == ARC_FMT_ETRUNC);
    free(x.b);
}

static void fuzz(void)
{
    uint32_t seed = 0x7df0u;
    uint8_t b[256];
    for (int it = 0; it < 20000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); }
        arc_map_prp prp; arc_tdf t; arc_map_sbf s; arc_map_jmp_info j;
        arc_map_prp_parse(b, n, &prp);
        arc_tdf_parse(b, n, &t);
        arc_map_sbf_parse(b, n, &s);
        arc_map_jmp_probe(b, n, &j);
    }
}

int main(void)
{
    t_prp_1();
    t_tdf_1();
    t_tdf_2();
    t_tdf_transposed();
    t_tdf_overflow();
    t_sbf_1();
    t_loc_1();
    t_jmp_probe();
    fuzz();
    if (fails) { printf("test_fmt_terrain: %d FAILED\n", fails); return 1; }
    printf("test_fmt_terrain: OK\n");
    return 0;
}
