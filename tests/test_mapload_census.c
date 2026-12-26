/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test for arcport-fmt census mapload (B-096, D-107).
 *
 * Synthetic loose install (invented bytes only, LEGAL §3 clean-room) with:
 *   - 2 maps (map1, map2) + 1 failed-open map (map0)
 *   - sectors with valid objects, missing protos, NULL refs, corrupt protos,
 *     truncated headers (<56 B), bad object_type (>= 18), truncated bitmaps
 *   - .mob objects
 *   - files outside maps root, stray files under maps root, out-of-grid sectors,
 *     extra .prp files, non-numeric sec stem
 *   - sector failure with load_fail bucket (injected loader read fail, re-parse OK)
 *
 * Asserts exact counts, coverage invariants, and verifies output contains NO path separator ('/' or '\\')
 * and NO file extension (.sec, .mob, .pro, .prp, .tdf).
 *
 * Usage: test_mapload_census <path-to-arcport-fmt> <scratch-dir>
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <sys/stat.h>

#include "fmt/fmt.h"
#include "fmt/mapkey.h"
#include "fmt/pro.h"
#include "fmt/sec.h"
#include "../tools/arcport-fmt/mapload.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;

static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bi16(buf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
static void bi64(buf *x, int64_t v) { for (int i = 0; i < 8; i++) { bu8(x, (uint8_t)((uint64_t)v >> (8 * i))); } }
static void bu64(buf *x, uint64_t v) { bi64(x, (int64_t)v); }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }

static void put_objectid(buf *x, int16_t oid_type, int32_t a)
{
    bu8(x, (uint8_t)oid_type); bu8(x, (uint8_t)((uint16_t)oid_type >> 8));
    bzeros(x, 6);
    bi32(x, a);          /* union's first int32 = proto number for A-type */
    bzeros(x, 12);
}

/* Prototype .pro: Wall (type 0), bit 0 (i32) and bit 1 (i64), then dense zeroes */
static buf make_proto(int32_t i32_val, int64_t i64_val)
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, -1, 0);        /* BLOCKED => prototype */
    put_objectid(&x, 2, 0);         /* objectId */
    bu32(&x, 0);                    /* objectType 0 Wall -> 12-byte bitmap */
    uint8_t bitmap[12] = { 0x03, 0 };   /* bits 0 and 1 */
    bput(&x, bitmap, 12);
    bi32(&x, i32_val);              /* bit 0 Int32 */
    bu8(&x, 1); bi64(&x, i64_val);  /* bit 1 Int64 present */
    for (uint32_t b = 2; b <= 35; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(0, b);
        if (wt == ARC_PRO_WT_INT32 || wt == ARC_PRO_WT_FLOAT) {
            bu32(&x, 0);
        } else {
            bu8(&x, 0);
        }
    }
    for (uint32_t b = 64; b <= 68; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(0, b);
        if (wt == ARC_PRO_WT_INT32 || wt == ARC_PRO_WT_FLOAT) {
            bu32(&x, 0);
        } else {
            bu8(&x, 0);
        }
    }
    return x;
}

/* Instance object: Wall (type 0), override bit 0 only (i32_val) */
static buf make_instance(int16_t proto_oid_type, int32_t proto_num, int32_t i32_val)
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, proto_oid_type, proto_num);
    put_objectid(&x, 2, 0);         /* objectId */
    bu32(&x, 0);                    /* objectType 0 Wall */
    bi16(&x, 7);                    /* propCollectionItems (instance) */
    uint8_t bitmap[12] = { 0x01, 0 };   /* bit 0 only */
    bput(&x, bitmap, 12);
    bi32(&x, i32_val);              /* bit 0 Int32 override */
    return x;
}

/* Object with invalid object_type >= 18 (e.g. 18): header is 56 bytes, valid version, but type >= 18 */
static buf make_bad_type_obj(uint32_t bad_type)
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, 1, 1);
    put_objectid(&x, 2, 0);
    bu32(&x, bad_type);
    return x;
}

/* Object truncated inside bitmap: 56-byte header + 2-byte prop_collection_items, then only 4 bytes of bitmap (< 12 bytes) */
static buf make_trunc_bitmap_obj(void)
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, 1, 1);
    put_objectid(&x, 2, 0);
    bu32(&x, 0); /* Wall: expects 12 bytes of bitmap */
    bi16(&x, 0); /* propCollectionItems */
    bu32(&x, 0); /* 4 bytes of bitmap < 12 bytes */
    return x;
}

static buf make_prp(uint64_t lx, uint64_t ly)
{
    buf x = {0};
    bu32(&x, 0); bu32(&x, 0); bu64(&x, lx); bu64(&x, ly);
    return x;
}

static buf make_sec_with_objs(const buf *objs, size_t obj_count)
{
    buf x = {0};
    bu32(&x, 0); /* 0 lights */
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&x, 0x2A); } /* tiles */
    bu32(&x, 1); /* roof flag != 0 => roofs absent */
    bi32(&x, ARC_SEC_VER_NO_INFO);
    for (size_t i = 0; i < obj_count; i++) {
        bput(&x, objs[i].b, objs[i].n);
    }
    bi32(&x, (int32_t)obj_count); /* declared object count */
    return x;
}

static void write_file(const char *path, const buf *b)
{
    FILE *f = fopen(path, "wb");
    EXPECT(f != NULL);
    if (f) {
        if (b && b->n) {
            EXPECT(fwrite(b->b, 1, b->n, f) == b->n);
        }
        fclose(f);
    }
}

static char *run_capture(const char *tool, const char *sub, const char *kind, const char *dir)
{
    char out[1024], cmd[3072];
    snprintf(out, sizeof out, "%s/census_mapload_out.txt", dir);
    snprintf(cmd, sizeof cmd, "\"%s\" %s %s \"%s\" > \"%s\" 2>&1", tool, sub, kind, dir, out);
    int rc = system(cmd);
    EXPECT(rc == 0);
    FILE *f = fopen(out, "rb");
    if (!f) { fails++; return NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *result = malloc((size_t)n + 1);
    if (result) {
        size_t r = fread(result, 1, (size_t)n, f);
        result[r] = '\0';
    }
    fclose(f);
    return result;
}

static char *run_capture_rc(const char *tool, const char *sub, const char *kind, const char *dir,
                            int expect_ok, const char *env_prefix)
{
    char out[1024], cmd[3072];
    snprintf(out, sizeof out, "%s/census_mapload_out_%u.txt", dir, (unsigned)rand());
    snprintf(cmd, sizeof cmd, "%s\"%s\" %s %s \"%s\" > \"%s\" 2>&1",
             env_prefix ? env_prefix : "", tool, sub, kind, dir, out);
    int rc = system(cmd);
    if (expect_ok) {
        EXPECT(rc == 0);
    } else {
        EXPECT(rc != 0);
    }
    FILE *f = fopen(out, "rb");
    if (!f) { fails++; return NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *result = malloc((size_t)n + 1);
    if (result) {
        size_t r = fread(result, 1, (size_t)n, f);
        result[r] = '\0';
    }
    fclose(f);
    return result;
}

/* B-117: chmod 0000 does not block reads when the test runs as root (CI host
 * ctest). Detect an ineffective chmod and fall back to the census read-failure
 * injection hook, which fails the same reads the unreadable file would have. */
static const char *unreadable_env(const char *path, const char *name)
{
    static char env[256];
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
        snprintf(env, sizeof env, "ARCPORT_TEST_READ_FAIL_NAME='%s' ", name);
        return env;
    }
    return NULL;
}

static void test_viewport_clamp_unit(void)
{
    /* Maps may have dimensions up to INT_MAX tiles per axis (B-096, item 5) */
    uint64_t w = (uint64_t)INT_MAX;
    uint64_t h = (uint64_t)INT_MAX;

    /* Viewport near upper edge */
    uint64_t x = (uint64_t)INT_MAX - 500;
    uint64_t y = (uint64_t)INT_MAX - 300;

    uint64_t vw = (x + 1024 <= w) ? 1024 : (w - x);
    uint64_t vh = (y + 1024 <= h) ? 1024 : (h - y);

    EXPECT(vw == 500);
    EXPECT(vh == 300);

    uint64_t tx0 = x;
    uint64_t ty0 = y;
    uint64_t tx1 = x + vw - 1;
    uint64_t ty1 = y + vh - 1;

    EXPECT(tx1 == w - 1);
    EXPECT(ty1 == h - 1);

    uint32_t sx0 = arc_tile_to_sector((uint32_t)tx0);
    uint32_t sx1 = arc_tile_to_sector((uint32_t)tx1);
    uint32_t sy0 = arc_tile_to_sector((uint32_t)ty0);
    uint32_t sy1 = arc_tile_to_sector((uint32_t)ty1);

    uint64_t sectors_x = (uint64_t)sx1 - sx0 + 1;
    uint64_t sectors_y = (uint64_t)sy1 - sy0 + 1;

    EXPECT(sectors_x <= 16);
    EXPECT(sectors_y <= 16);
    EXPECT(sectors_x * sectors_y <= 256);
}

static void test_sector_failure_tally_unit(void)
{
    mapload_err_tally et;
    memset(&et, 0, sizeof et);
    EXPECT(mapload_total_errors(&et) == 0);

    /* When re-parse returns ARC_FMT_OK (0), tally_sector_failure records load_fail */
    mapload_tally_sector_failure(&et, ARC_FMT_OK);
    EXPECT(et.load_fail == 1);
    EXPECT(et.ok == 0);
    EXPECT(mapload_total_errors(&et) == 1);

    /* Negative error codes tally into err[-code] */
    mapload_tally_sector_failure(&et, ARC_FMT_ETRUNC); /* -2 */
    EXPECT(et.err[2] == 1);
    EXPECT(mapload_total_errors(&et) == 2);

    mapload_tally_sector_failure(&et, ARC_FMT_EIO); /* -11 */
    EXPECT(et.err[11] == 1);
    EXPECT(mapload_total_errors(&et) == 3);

    /* Other negative codes tally into err_other */
    mapload_tally_sector_failure(&et, -99);
    EXPECT(et.err_other == 1);
    EXPECT(mapload_total_errors(&et) == 4);
}

static void expect_has(const char *hay, const char *needle)
{
    if (!hay || !strstr(hay, needle)) {
        printf("FAIL census output missing: %s\n", needle);
        fails++;
    }
}

static void expect_no_substr(const char *hay, const char *needle)
{
    if (hay && strstr(hay, needle)) {
        printf("FAIL census output contains forbidden string: %s\n", needle);
        fails++;
    }
}

static void expect_no_char(const char *hay, char c)
{
    if (!hay) { return; }
    for (const char *p = hay; *p; p++) {
        if (*p == c) {
            printf("FAIL census output contains forbidden char '%c'\n", c);
            fails++;
            break;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <path-to-arcport-fmt> <scratch-dir>\n", argv[0]);
        return 2;
    }
    const char *tool = argv[1];
    const char *root = argv[2];
    char d[2048], p[2048];

    /* Unit regression test for viewport clamping (B-096 item 5) */
    test_viewport_clamp_unit();

    /* Unit regression test for sector failure tally helper (B-096 fix2) */
    test_sector_failure_tally_unit();

    mkdir(root, 0777);
    snprintf(d, sizeof d, "%s/modules", root);                    mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum", root);            mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/proto", root);      mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps", root);       mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/map0", root);  mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/map1", root);  mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/map2", root);  mkdir(d, 0777);

    /* 1. Prototypes:
     *    - Proto 1: valid Wall with bit 0 (42) and bit 1 (100)
     *    - Proto 2: corrupt .pro (bad header version 0x0) -> ARC_FMT_EMAGIC */
    buf proto1 = make_proto(42, 100);
    snprintf(p, sizeof p, "%s/modules/Arcanum/proto/000001 - test.pro", root);
    write_file(p, &proto1);
    free(proto1.b);

    buf proto2 = {0};
    bu32(&proto2, 0); /* 4 bytes of 0 -> bad version word */
    snprintf(p, sizeof p, "%s/modules/Arcanum/proto/000002 - corrupt.pro", root);
    write_file(p, &proto2);
    free(proto2.b);

    /* 2. Files outside maps root (B-096 item 7 coverage: outside_*) */
    buf prp_dummy = make_prp(64, 64);
    snprintf(p, sizeof p, "%s/modules/Arcanum/outside.prp", root);
    write_file(p, &prp_dummy);

    buf sec_dummy = make_sec_with_objs(NULL, 0);
    snprintf(p, sizeof p, "%s/modules/Arcanum/outside.sec", root);
    write_file(p, &sec_dummy);

    buf mob_dummy = make_instance(1, 1, 20);
    snprintf(p, sizeof p, "%s/modules/Arcanum/outside.mob", root);
    write_file(p, &mob_dummy);

    /* 3. Stray files directly under maps root (B-096 fix2: unvisited_in_maps_*) */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/stray.prp", root);
    write_file(p, &prp_dummy);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/stray.sec", root);
    write_file(p, &sec_dummy);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/stray.mob", root);
    write_file(p, &mob_dummy);

    /* 4. Map 0: failed-open map with sec/mob files (B-096 fix2: unvisited_in_maps_*) */
    buf prp0 = {0};
    bu32(&prp0, 0); bu32(&prp0, 0); /* 8 bytes < 24 bytes -> open fails */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map0/map.prp", root);
    write_file(p, &prp0);
    free(prp0.b);

    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map0/0.sec", root);
    write_file(p, &sec_dummy);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map0/0001.mob", root);
    write_file(p, &mob_dummy);

    /* 5. Map 1: map.prp (64x64) -> first map that opens OK (establishes baseline) */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/map.prp", root);
    write_file(p, &prp_dummy);

    /* Extra .prp in map1 not named map.prp (B-096 fix2: unvisited_in_maps_prp) */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/extra.prp", root);
    write_file(p, &prp_dummy);

    /* Out-of-grid .sec in map1: 1.sec unpacks to sx=1, sy=0 (max_sx=0 for 64x64) */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/1.sec", root);
    write_file(p, &sec_dummy);

    /* Non-numeric .sec stem in map1 */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/nonnum.sec", root);
    write_file(p, &sec_dummy);

    /* Non-canonical decimal stems: "00", "0001" */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/00.sec", root);
    write_file(p, &sec_dummy);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/0001.sec", root);
    write_file(p, &sec_dummy);

    /* Key >= 1<<58: unpacks and fails round-trip key == arc_sector_key(sx, sy) */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/288230376151711744.sec", root);
    write_file(p, &sec_dummy);

    /* 6. Map 1: 0.sec with 6 objects:
     *    - obj 0: proto 1 (resolved_ok)
     *    - obj 1: proto 999 (missing_enoent)
     *    - obj 2: proto 0 (null_ref)
     *    - obj 3: proto 2 (corrupt.pro -> proto_ref_error, B-096 item 2)
     *    - obj 4: bad object_type >= 18 (header_invalid, B-096 fix2)
     *    - obj 5: truncated inside bitmap (header_invalid, B-096 fix2) */
    buf objs[6];
    objs[0] = make_instance(1, 1, 5);
    objs[1] = make_instance(1, 999, 10);
    objs[2] = make_instance(0, 0, 15);
    objs[3] = make_instance(1, 2, 25);
    objs[4] = make_bad_type_obj(18);
    objs[5] = make_trunc_bitmap_obj();

    buf sec1 = make_sec_with_objs(objs, 6);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/0.sec", root);
    write_file(p, &sec1);
    for (int i = 0; i < 6; i++) { free(objs[i].b); }
    free(sec1.b);

    /* 7. Map 1: .mob files:
     *    - 0001.mob: valid object with proto 1
     *    - 0002.mob: valid object with 4 extra trailing bytes -> mob_parse_fail (B-096 item 6) */
    buf mob1 = make_instance(1, 1, 20);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/0001.mob", root);
    write_file(p, &mob1);
    free(mob1.b);

    buf mob2 = make_instance(1, 1, 30);
    bu32(&mob2, 0x12345678); /* trailing garbage */
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map1/0002.mob", root);
    write_file(p, &mob2);
    free(mob2.b);

    /* 8. Map 2: map.prp (1088x1088, multi-viewport large-dims fixture, B-096 item 5) */
    buf prp2 = make_prp(1088, 1088);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map2/map.prp", root);
    write_file(p, &prp2);
    free(prp2.b);
    free(prp_dummy.b);

    /* 9. Map 2: 0.sec with 1 object:
     *    - obj 0: truncated header (20 B < 56 B -> header_invalid, B-096 item 1) */
    buf bad_hdr = {0};
    bi32(&bad_hdr, 0x00000077); /* accepted version word 0x77 */
    bzeros(&bad_hdr, 16);       /* 20 bytes total: < 56 bytes -> obj->type_valid == 0 */
    buf sec2 = make_sec_with_objs(&bad_hdr, 1);
    snprintf(p, sizeof p, "%s/modules/Arcanum/maps/map2/0.sec", root);
    write_file(p, &sec2);
    free(bad_hdr.b);
    free(sec2.b);
    free(sec_dummy.b);
    free(mob_dummy.b);

    /* Run arcport-fmt census mapload */
    char *out = run_capture(tool, "census", "mapload", root);
    EXPECT(out != NULL);
    if (!out) { return 1; }

    /* Verify safety constraints: NO path separator and NO file extensions */
    expect_no_char(out, '/');
    expect_no_char(out, '\\');
    expect_no_substr(out, ".sec");
    expect_no_substr(out, ".mob");
    expect_no_substr(out, ".pro");
    expect_no_substr(out, ".prp");
    expect_no_substr(out, ".tdf");

    /* Verify exact aggregate census lines */
    expect_has(out, "census mapload: maps total=3 open_ok=2 open_fail=1\n");
    expect_has(out, "census mapload: open_outcome ok=2 total_errors=1 err_-2=1\n");
    expect_has(out, "census mapload: dims set=2 zero=0 equal=2 differ=0 min_w=64 max_w=1088 min_h=64 max_h=1088\n");
    expect_has(out, "census mapload: terrain ready=0 not_ready=2\n");
    expect_has(out, "census mapload: objects sec=7 mob=2 total=9\n");
    expect_has(out, "census mapload: header_invalid total=3 err_-2=2 err_-4=1\n");
    expect_has(out, "census mapload: mob_read_fail total=0\n");
    expect_has(out, "census mapload: mob_parse_fail total=1 err_-5=1\n");
    expect_has(out, "census mapload: proto_ref resolved_ok=3 unknown_bit_partial=0 missing_enoent=1 guid_or_packed=0 null_ref=1 is_prototype=0\n");
    expect_has(out, "census mapload: proto_ref_error total=1 err_-4=1\n");
    expect_has(out, "census mapload: proto_requests total=5 distinct=3 lookups_ok=3 lookups_failed=2");
    expect_has(out, "census mapload: transitions total=1 baseline_violations=0");
    expect_has(out, "census mapload: coverage visited_prp=2 visited_sec=2 visited_mob=2 unvisited_in_maps_prp=3 unvisited_in_maps_sec=7 unvisited_in_maps_mob=2 outside_prp=1 outside_sec=1 outside_mob=1 total_prp=6 total_sec=10 total_mob=5\n");

    /* Verify coverage invariant: visited + unvisited_in_maps + outside == total per extension */
    const char *cov_line = strstr(out, "census mapload: coverage ");
    EXPECT(cov_line != NULL);
    if (cov_line) {
        size_t vp = 0, vs = 0, vm = 0, up = 0, us = 0, um = 0, op = 0, os = 0, om = 0, tp = 0, ts = 0, tm = 0;
        int m = sscanf(cov_line,
            "census mapload: coverage visited_prp=%zu visited_sec=%zu visited_mob=%zu unvisited_in_maps_prp=%zu unvisited_in_maps_sec=%zu unvisited_in_maps_mob=%zu outside_prp=%zu outside_sec=%zu outside_mob=%zu total_prp=%zu total_sec=%zu total_mob=%zu",
            &vp, &vs, &vm, &up, &us, &um, &op, &os, &om, &tp, &ts, &tm);
        EXPECT(m == 12);
        EXPECT(vp + up + op == tp);
        EXPECT(vs + us + os == ts);
        EXPECT(vm + um + om == tm);
    }

    free(out);

    /* Regression test for (3): injected enumeration failure -> nonzero exit, stderr message, no stdout partial census */
    char *out_enum = run_capture_rc(tool, "census", "mapload", root, 0, "ARCPORT_TEST_ENUM_FAIL=1 ");
    EXPECT(out_enum != NULL);
    if (out_enum) {
        expect_has(out_enum, "census mapload: enumeration failed\n");
        expect_no_substr(out_enum, "census mapload: maps");
        free(out_enum);
    }

    /* Regression test for sector load_fail bucket (injected loader read failure, re-parse OK) */
    char *out_sec_fail = run_capture_rc(tool, "census", "mapload", root, 1, "ARCPORT_TEST_SECTOR_LOAD_FAIL=1 ");
    EXPECT(out_sec_fail != NULL);
    if (out_sec_fail) {
        expect_has(out_sec_fail, "census mapload: sectors total=290 decoded=1 absent=288 failed=1");
        expect_has(out_sec_fail, "census mapload: sector_failures total=1 load_fail=1\n");
        free(out_sec_fail);
    }

    /* Regression test for (6): unreadable .mob file -> nonzero exit, counted in mob_read_fail */
    char dir_rf[1024], p_rf[1200];
    snprintf(dir_rf, sizeof dir_rf, "%s/rf_root", root);
    mkdir(dir_rf, 0777);
    snprintf(d, sizeof d, "%s/modules", dir_rf);                    mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum", dir_rf);            mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps", dir_rf);       mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/m1", dir_rf);    mkdir(d, 0777);
    buf prp_rf = make_prp(64, 64);
    snprintf(p_rf, sizeof p_rf, "%s/modules/Arcanum/maps/m1/map.prp", dir_rf);
    write_file(p_rf, &prp_rf);
    free(prp_rf.b);
    buf mob_rf = make_instance(1, 1, 10);
    snprintf(p_rf, sizeof p_rf, "%s/modules/Arcanum/maps/m1/unreadable.mob", dir_rf);
    write_file(p_rf, &mob_rf);
    free(mob_rf.b);
    chmod(p_rf, 0000);

    char *out_rf = run_capture_rc(tool, "census", "mapload", dir_rf, 0, unreadable_env(p_rf, "unreadable.mob"));
    EXPECT(out_rf != NULL);
    if (out_rf) {
        expect_has(out_rf, "census mapload: mob_read_fail total=1");
        free(out_rf);
    }
    chmod(p_rf, 0644);

    /* Regression test: unreadable map.prp (exists() true) -> ARC_FMT_EIO, hard_fail, nonzero exit */
    char dir_prp_rf[1024], p_prp_rf[1200];
    snprintf(dir_prp_rf, sizeof dir_prp_rf, "%s/prp_rf_root", root);
    mkdir(dir_prp_rf, 0777);
    snprintf(d, sizeof d, "%s/modules", dir_prp_rf);                 mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum", dir_prp_rf);         mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps", dir_prp_rf);    mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/m1", dir_prp_rf); mkdir(d, 0777);
    buf prp_f = make_prp(64, 64);
    snprintf(p_prp_rf, sizeof p_prp_rf, "%s/modules/Arcanum/maps/m1/map.prp", dir_prp_rf);
    write_file(p_prp_rf, &prp_f);
    free(prp_f.b);
    chmod(p_prp_rf, 0000);

    char *out_prp_rf = run_capture_rc(tool, "census", "mapload", dir_prp_rf, 0, unreadable_env(p_prp_rf, "map.prp"));
    EXPECT(out_prp_rf != NULL);
    if (out_prp_rf) {
        expect_has(out_prp_rf, "census mapload: open_outcome ok=0 total_errors=1 err_-11=1\n");
        expect_has(out_prp_rf, "census mapload: hard failure encountered\n");
        free(out_prp_rf);
    }
    chmod(p_prp_rf, 0644);

    /* Regression test: unreadable terrain.tdf (exists() true) -> ARC_FMT_EIO, hard_fail, nonzero exit */
    char dir_tdf_rf[1024], p_tdf_rf[1200];
    snprintf(dir_tdf_rf, sizeof dir_tdf_rf, "%s/tdf_rf_root", root);
    mkdir(dir_tdf_rf, 0777);
    snprintf(d, sizeof d, "%s/modules", dir_tdf_rf);                 mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum", dir_tdf_rf);         mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps", dir_tdf_rf);    mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/m1", dir_tdf_rf); mkdir(d, 0777);
    buf prp_ok = make_prp(64, 64);
    snprintf(p_tdf_rf, sizeof p_tdf_rf, "%s/modules/Arcanum/maps/m1/map.prp", dir_tdf_rf);
    write_file(p_tdf_rf, &prp_ok);
    free(prp_ok.b);
    buf tdf_f = {0};
    bu32(&tdf_f, 0x3f99999a); /* 1.2f */
    bu32(&tdf_f, 0); bu32(&tdf_f, 1); bu32(&tdf_f, 1);
    bi16(&tdf_f, 42);
    snprintf(p_tdf_rf, sizeof p_tdf_rf, "%s/modules/Arcanum/maps/m1/terrain.tdf", dir_tdf_rf);
    write_file(p_tdf_rf, &tdf_f);
    free(tdf_f.b);
    chmod(p_tdf_rf, 0000);

    char *out_tdf_rf = run_capture_rc(tool, "census", "mapload", dir_tdf_rf, 0, unreadable_env(p_tdf_rf, "terrain.tdf"));
    EXPECT(out_tdf_rf != NULL);
    if (out_tdf_rf) {
        expect_has(out_tdf_rf, "census mapload: open_outcome ok=0 total_errors=1 err_-11=1\n");
        expect_has(out_tdf_rf, "census mapload: hard failure encountered\n");
        free(out_tdf_rf);
    }
    chmod(p_tdf_rf, 0644);

    /* Regression test: unreadable .pro (exists() true) -> ARC_FMT_EIO, hard_fail, nonzero exit */
    char dir_pro_rf[1024], p_pro_rf[1200];
    snprintf(dir_pro_rf, sizeof dir_pro_rf, "%s/pro_rf_root", root);
    mkdir(dir_pro_rf, 0777);
    snprintf(d, sizeof d, "%s/modules", dir_pro_rf);                 mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum", dir_pro_rf);         mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/proto", dir_pro_rf);        mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps", dir_pro_rf);         mkdir(d, 0777);
    snprintf(d, sizeof d, "%s/modules/Arcanum/maps/m1", dir_pro_rf);      mkdir(d, 0777);
    buf prp_pro = make_prp(64, 64);
    snprintf(p_pro_rf, sizeof p_pro_rf, "%s/modules/Arcanum/maps/m1/map.prp", dir_pro_rf);
    write_file(p_pro_rf, &prp_pro);
    free(prp_pro.b);
    buf proto_f = make_proto(42, 100);
    snprintf(p_pro_rf, sizeof p_pro_rf, "%s/modules/Arcanum/proto/000001 - test.pro", dir_pro_rf);
    write_file(p_pro_rf, &proto_f);
    free(proto_f.b);
    buf obj_rf = make_instance(1, 1, 5);
    buf sec_rf = make_sec_with_objs(&obj_rf, 1);
    free(obj_rf.b);
    snprintf(p_pro_rf, sizeof p_pro_rf, "%s/modules/Arcanum/maps/m1/0.sec", dir_pro_rf);
    write_file(p_pro_rf, &sec_rf);
    free(sec_rf.b);
    snprintf(p_pro_rf, sizeof p_pro_rf, "%s/modules/Arcanum/proto/000001 - test.pro", dir_pro_rf);
    chmod(p_pro_rf, 0000);

    char *out_pro_rf = run_capture_rc(tool, "census", "mapload", dir_pro_rf, 0, unreadable_env(p_pro_rf, "000001 - test.pro"));
    EXPECT(out_pro_rf != NULL);
    if (out_pro_rf) {
        expect_has(out_pro_rf, "census mapload: proto_ref_error total=1 err_-11=1\n");
        expect_has(out_pro_rf, "census mapload: proto_ref resolved_ok=0 unknown_bit_partial=0 missing_enoent=0");
        expect_has(out_pro_rf, "census mapload: hard failure encountered\n");
        free(out_pro_rf);
    }
    chmod(p_pro_rf, 0644);

    if (fails) {
        printf("test_mapload_census: %d FAIL\n", fails);
        return 1;
    }
    printf("test_mapload_census: OK\n");
    return 0;
}
