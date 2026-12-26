/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-fmt census regression (B-061): lay a synthetic install of loose
 * .sec/.mob/map files and assert `census sec|mob|map` walks them, exits 0, and
 * reports the anomalies the Codex review flagged (failed/0x77/unknown-bit object
 * decodes; terrain parse failures; 32-/64-bit sector-key shape + out-of-range
 * coords). All bytes invented; no game data (CLAUDE.md / LEGAL §3).
 * Usage: test_map_census <path-to-arcport-fmt> <scratch-dir> */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bu64(buf *x, uint64_t v) { for (int i = 0; i < 8; i++) { uint8_t c = (uint8_t)(v >> (8 * i)); bput(x, &c, 1); } }
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }
static void tiles(buf *x) { for (unsigned i = 0; i < 4096; i++) { bu32(x, 1); } }

static const char *g_dir;
static void write_file(const char *rel, const uint8_t *b, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_dir, rel);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); fails++; return; }
    if (n) { fwrite(b, 1, n, f); }
    fclose(f);
}

static void mkdirs(const char *rel)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_dir, rel);
    mkdir(path, 0755);
}

/* Run the tool, capture stdout+stderr to a file, return it NUL-terminated.
 * A pathological input (e.g. the 0xFFFFFFFF light-count sector, Codex r3
 * finding 1) that would loop ~4.29e9 times is caught by the ctest TIMEOUT on
 * this test (CMakeLists.txt), so it fails instead of hanging CI. The timeout(1)
 * utility is not used because macOS does not ship it. */
static char *run_capture(const char *tool, const char *sub, const char *kind)
{
    char out[1024], cmd[3072];
    snprintf(out, sizeof out, "%s/%s_%s.txt", g_dir, sub, kind);
    snprintf(cmd, sizeof cmd, "\"%s\" %s %s \"%s\" > \"%s\" 2>&1", tool, sub, kind, g_dir, out);
    int rc = system(cmd);
    EXPECT(rc == 0);
    FILE *f = fopen(out, "rb");
    if (!f) { fails++; return NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (buf) { size_t r = fread(buf, 1, (size_t)n, f); buf[r] = 0; }
    fclose(f);
    return buf;
}

static void expect_has(const char *hay, const char *needle)
{
    if (!hay || !strstr(hay, needle)) { printf("FAIL census output missing: %s\n", needle); fails++; }
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: test_map_census <arcport-fmt> <scratch>\n"); return 2; }
    const char *tool = argv[1];
    g_dir = argv[2];
    mkdir(g_dir, 0755);
    mkdirs("data"); mkdirs("data/maps");
    mkdirs("data/maps/town"); mkdirs("data/maps/ce"); mkdirs("data/maps/unk");
    mkdirs("data/maps/big"); mkdirs("data/maps/bad");
    mkdirs("data/proto");

    /* one good prototype .pro (Wall, version 0x77, bit 0 set) */
    { buf x = {0};
      bu32(&x, 0x00000077);
      bu8(&x, 0xFF); bu8(&x, 0xFF); bzeros(&x, 22); /* protoId BLOCKED (-1) */
      bu8(&x, 2); bu8(&x, 0); bzeros(&x, 6); bu32(&x, 0); bzeros(&x, 12); /* objectId */
      bu32(&x, 0); /* Wall */
      { uint8_t bm[12] = { 0x01, 0 }; bput(&x, bm, 12); } /* bit 0 set (Int32) */
      bu32(&x, 42); /* bit 0 value */
      write_file("data/proto/00001 - test.pro", x.b, x.n); free(x.b); }

    /* good minimal NO_INFO sector (named by a decimal sector key) */
    { buf x = {0}; bu32(&x, 0); tiles(&x); bu32(&x, 1); bu32(&x, 0x00AA0000); bu32(&x, 0);
      write_file("data/maps/town/67108866.sec", x.b, x.n); free(x.b); }

    /* sector with one arcanum-ce 0x77 object (must surface as ver77) */
    { buf x = {0}; bu32(&x, 0); tiles(&x); bu32(&x, 1); bu32(&x, 0x00AA0000);
      bu32(&x, 0x00000077); bzeros(&x, 52); bu32(&x, 1);
      write_file("data/maps/ce/99.sec", x.b, x.n); free(x.b); }

    /* sector with one unknown-property-bit object (bit 70 on Scenery). The filename key 100
     * decodes to sector (100,0): with unk's 960x960 map.prp below that is a
     * 15x15 grid, so (100,0) is OUT OF GRID while the raw key stays < 65,536 —
     * the exact case the old fixed-65,536 bound misreported (Codex finding 2). */
    { buf x = {0}; bu32(&x, 0); tiles(&x); bu32(&x, 1); bu32(&x, 0x00AA0000);
      bu32(&x, 8);
      bu8(&x, 1); bu8(&x, 0); bzeros(&x, 6); bu32(&x, 7); bzeros(&x, 12);   /* protoId A */
      bu8(&x, 2); bu8(&x, 0); bzeros(&x, 6); bu32(&x, 0); bzeros(&x, 12);   /* objectId */
      bu32(&x, 3); bu8(&x, 1); bu8(&x, 0);
      { uint8_t bm[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0x40, 0, 0, 0 }; bput(&x, bm, 12); } /* bit 70 */
      bu32(&x, 1);
      write_file("data/maps/unk/100.sec", x.b, x.n); free(x.b); }
    { buf x = {0}; bu32(&x, 3); bu32(&x, 0); bu64(&x, 960); bu64(&x, 960);
      write_file("data/maps/unk/map.prp", x.b, x.n); free(x.b); }

    /* valid sector under a 64-bit key filename (MS-KEY); big/ has no map.prp, so
     * its grid bounds are unknown -> counted as bounds-unavailable, not scored. */
    { buf x = {0}; bu32(&x, 0); tiles(&x); bu32(&x, 1); bu32(&x, 0x00AA0000); bu32(&x, 0);
      write_file("data/maps/big/18446744073709551615.sec", x.b, x.n); free(x.b); }

    /* Finding 1: a four-byte sector whose light-count word is 0xFFFFFFFF. The
     * light block cannot fit (parse -> truncated) and the census must NOT fire
     * ~4.29e9 dead light accessors. Non-numeric name so MS-KEY shape is
     * unaffected; the `census sec` run below is time-bounded to prove it. */
    { buf x = {0}; bu32(&x, 0xFFFFFFFFu);
      write_file("data/maps/town/trunc.sec", x.b, x.n); free(x.b); }

    /* Finding 2: one VALID LIT sector (1 light, clean object accounting). With
     * the malformed unlit sectors above (ce/99, unk/100 fail accounting, 0
     * lights), MS-LIGHT-EXT must report 0 extended-light candidates — a lit
     * sector's presence must not pin an unlit sector's accounting failure on it.
     * Non-numeric name so MS-KEY shape is unaffected. */
    { buf x = {0}; bu32(&x, 1); bzeros(&x, 48); tiles(&x); bu32(&x, 1); bu32(&x, 0x00AA0000); bu32(&x, 0);
      write_file("data/maps/town/lit.sec", x.b, x.n); free(x.b); }

    /* one good instance .mob */
    { buf x = {0}; bu32(&x, 8);
      bu8(&x, 1); bu8(&x, 0); bzeros(&x, 6); bu32(&x, 100); bzeros(&x, 12);
      bu8(&x, 2); bu8(&x, 0); bzeros(&x, 6); bu32(&x, 0); bzeros(&x, 12);
      bu32(&x, 0); bu8(&x, 0); bu8(&x, 0);
      { uint8_t bm[12] = { 0x02, 0 }; bput(&x, bm, 12); }
      bu8(&x, 1); bu32(&x, 5); bu32(&x, 3);
      write_file("data/maps/town/thing.mob", x.b, x.n); free(x.b); }

    /* good map files */
    { buf x = {0}; bu32(&x, 3); bu32(&x, 0); bu64(&x, 960); bu64(&x, 960);
      write_file("data/maps/town/map.prp", x.b, x.n); free(x.b); }
    { buf x = {0}; bu64(&x, 0x3F99999Au); bu64(&x, 2); bu64(&x, 2); bu64(&x, 0); bzeros(&x, 2 * 2 * 2);
      write_file("data/maps/town/terrain.tdf", x.b, x.n); free(x.b); }
    { buf x = {0}; bu32(&x, 2); bu64(&x, ((uint64_t)1 << 26) | 2); bu64(&x, 0);
      write_file("data/maps/town/map.sbf", x.b, x.n); free(x.b); }
    { buf x = {0}; bu32(&x, 2); bzeros(&x, 32);
      write_file("data/maps/town/map.jmp", x.b, x.n); free(x.b); }
    write_file("data/maps/town/startloc.txt", (const uint8_t *)"x\n", 2);
    write_file("data/maps/town/mapinfo.txt",  (const uint8_t *)"y\n", 2);

    /* truncated terrain.tdf (simple header claims 2x2 but no grid -> ETRUNC) */
    { buf x = {0}; bu64(&x, 0x3F99999Au); bu64(&x, 2); bu64(&x, 2); bu64(&x, 0);
      write_file("data/maps/bad/terrain.tdf", x.b, x.n); free(x.b); }

    /* Time-bounded: the 0xFFFFFFFF trunc.sec must not loop billions of times. */
    char *sec = run_capture(tool, "census", "sec");
    expect_has(sec, "ver77=1");                 /* finding 3: 0x77 surfaced (B-075 per-version count) */
    expect_has(sec, "unknown_bit=1");           /* finding 3: unknown-bit surfaced */
    /* B-075: the (objectType,bit) first-stop gap SET (not just a count) — the
     * unk/100 object stops on the unknown bit 70 of objectType 3. */
    expect_has(sec, "distinct_gaps=1 set={(3,70):1}");
    expect_has(sec, "failed_or_partial=2");        /* both anomalies recorded */
    expect_has(sec, "shape 32bit=3 64bit=1");   /* finding 5: key shape */
    expect_has(sec, "in-grid=1");               /* town (2,1) within its 15x15 grid */
    expect_has(sec, "out-of-grid=1");           /* finding 2: unk (100,0) key<65536 */
    expect_has(sec, "bounds-unavailable=2");    /* ce/big: no map.prp to bound them */
    /* r3 finding 1: the 0xFFFFFFFF light count yielded 0 validated records, so
     * only the one real lit sector's single light is aggregated (no DoS). */
    expect_has(sec, "lights total=1 sectors_with_lights=1");
    /* r3 finding 2: lit sector accounts cleanly; unlit failures not pinned to it. */
    expect_has(sec, "MS-LIGHT-EXT: sectors failing accounting with lights present=0");
    /* r4: the 0xFFFFFFFF trunc.sec stops before the §3.2 tile block, so it is
     * excluded from the tile popcount (5 of 6 .sec reach tiles). Were it counted,
     * its leading 0xFFFFFFFF word would add one hit to every MS-TILEBITS bit. */
    expect_has(sec, "tile_sectors=5");
    free(sec);

    char *map = run_capture(tool, "census", "map");
    expect_has(map, "parse_fail=1");            /* finding 4: tdf failure counted */
    free(map);

    char *mob = run_capture(tool, "census", "mob");
    expect_has(mob, "files=1");
    free(mob);

    char *scrlink = run_capture(tool, "census", "probe-scrlink");
    expect_has(scrlink, "probe scrlink: scanned objects pro=");
    expect_has(scrlink, "probe scrlink: ScriptArray present=");
    free(scrlink);

    char *objfail = run_capture(tool, "census", "probe-objfail");
    expect_has(objfail, "probe objfail: scanned objects pro=");
    expect_has(objfail, "probe objfail pro: outcomes");
    expect_has(objfail, "probe objfail pro: cross_tab object_type vs outcome");
    expect_has(objfail, "probe objfail pro: trailing_exact histogram");
    expect_has(objfail, "probe objfail pro: trailing_by_last_bit histogram");
    expect_has(objfail, "probe objfail pro: ok_vs_trailing_bitset");
    expect_has(objfail, "probe objfail mob: outcomes");
    expect_has(objfail, "probe objfail mob: cross_tab object_type vs outcome");
    expect_has(objfail, "probe objfail mob: trailing_exact histogram");
    expect_has(objfail, "probe objfail mob: trailing_by_last_bit histogram");
    expect_has(objfail, "probe objfail mob: ok_vs_trailing_bitset");
    expect_has(objfail, "probe objfail sec: outcomes");
    expect_has(objfail, "probe objfail sec: cross_tab object_type vs outcome");
    expect_has(objfail, "probe objfail sec: trailing_exact histogram");
    expect_has(objfail, "probe objfail sec: trailing_by_last_bit histogram");
    expect_has(objfail, "probe objfail sec: ok_vs_trailing_bitset");
    expect_has(objfail, "header_truncated=1");
    EXPECT(strstr(objfail, "(0,0,unknown)") == NULL);
    free(objfail);

    if (fails) { printf("test_map_census: %d FAILED\n", fails); return 1; }
    printf("test_map_census: OK\n");
    return 0;
}
