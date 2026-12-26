/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for B-091 diagnostic probe aggregation with synthetic in-memory objects.
 * All bytes invented; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/object.h"
#include "fmt/objfail.h"
#include "fmt/pro.h"
#include "fmt/rdle.h"

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

typedef struct {
    uint8_t *b;
    size_t   n;
    size_t   cap;
} buf;

static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        x->cap = (x->n + n) * 2 + 256;
        x->b = realloc(x->b, x->cap);
    }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}

static void bu32(buf *x, uint32_t v)
{
    uint8_t t[4] = {
        (uint8_t)v,
        (uint8_t)(v >> 8),
        (uint8_t)(v >> 16),
        (uint8_t)(v >> 24)
    };
    bput(x, t, 4);
}

static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu8(buf *x, uint8_t v)  { bput(x, &v, 1); }

static void bi16(buf *x, int16_t v)
{
    bu8(x, (uint8_t)v);
    bu8(x, (uint8_t)((uint16_t)v >> 8));
}

static void bzeros(buf *x, size_t n)
{
    while (n--) { bu8(x, 0); }
}

static void put_objectid(buf *x, int16_t oid_type, int32_t a)
{
    bi16(x, oid_type);
    bzeros(x, 6);
    bi32(x, a);
    bzeros(x, 12);
}

static void build_obj_header(buf *x, int32_t ver, int16_t proto_oid_type,
                             int32_t proto_num, uint32_t obj_type,
                             int is_prototype, int16_t prop_collection,
                             const uint8_t *bitmap, unsigned bitmap_len)
{
    bi32(x, ver);
    put_objectid(x, proto_oid_type, proto_num);
    put_objectid(x, 2, 0); /* objectId GUID */
    bu32(x, obj_type);
    if (!is_prototype) {
        bi16(x, prop_collection);
    }
    bput(x, bitmap, bitmap_len);
}

static void t_trailing_bucket_indices(void)
{
    EXPECT(arc_objfail_trailing_bucket_index(1) == 0);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(0), "1") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(2) == 1);
    EXPECT(arc_objfail_trailing_bucket_index(3) == 1);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(1), "2-3") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(4) == 2);
    EXPECT(arc_objfail_trailing_bucket_index(7) == 2);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(2), "4-7") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(8) == 3);
    EXPECT(arc_objfail_trailing_bucket_index(15) == 3);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(3), "8-15") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(16) == 4);
    EXPECT(arc_objfail_trailing_bucket_index(31) == 4);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(4), "16-31") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(32) == 5);
    EXPECT(arc_objfail_trailing_bucket_index(63) == 5);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(5), "32-63") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(64) == 6);
    EXPECT(arc_objfail_trailing_bucket_index(127) == 6);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(6), "64-127") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(128) == 7);
    EXPECT(arc_objfail_trailing_bucket_index(255) == 7);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(7), "128-255") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(256) == 8);
    EXPECT(arc_objfail_trailing_bucket_index(511) == 8);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(8), "256-511") == 0);

    EXPECT(arc_objfail_trailing_bucket_index(512) == 9);
    EXPECT(arc_objfail_trailing_bucket_index(4096) == 9);
    EXPECT(strcmp(arc_objfail_trailing_bucket_name(9), "512+") == 0);
}

static void t_synthetic_aggregation(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);

    static const uint32_t accept_pro[] = { ARC_OBJ_VERSION_PRO };
    static const uint32_t accept_mob[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };

    /* 1. Object 1: one OK object (Wall, type 0, bit 0 set, exactly consumed) */
    {
        buf b1 = {0};
        uint8_t bm[12] = {0};
        bm[0] = 0x01; /* bit 0 set (Int32) */
        build_obj_header(&b1, ARC_OBJ_VERSION_PRO, -1, 0, 0 /* Wall */, 1, 0, bm, 12);
        bi32(&b1, 42); /* bit 0 value */

        arc_obj o;
        int rc = arc_obj_parse(b1.b, b1.n, 0, accept_pro, 1, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(o.outcome == ARC_PRO_OK);
        EXPECT(o.end == b1.n);
        EXPECT(o.last_decoded_bit == 0);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, b1.n);

        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].scanned == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].crosstab[0][ARC_OBJFAIL_OUT_OK] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].set_bit_hist[0][1] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].bit_set_ok[0][0] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].bit_set_non_ok[0][0] == 0);

        free(b1.b);
    }

    /* 2. Object 2: one TRAILING object (Container, type 2, bits 0 and 4 set, 20 trailing bytes) */
    {
        buf b2 = {0};
        uint8_t bm[12] = {0};
        bm[0] = 0x11; /* bits 0 and 4 set (both Int32) */
        build_obj_header(&b2, ARC_OBJ_VERSION_PRO, 1, 5, 2 /* Container */, 0, 0, bm, 12);
        bi32(&b2, 10); /* bit 0 value */
        bi32(&b2, 20); /* bit 4 value */

        size_t obj_end = b2.n;
        bzeros(&b2, 20); /* 20 trailing bytes (bucket 16-31) */

        arc_obj o;
        int rc = arc_obj_parse(b2.b, b2.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(o.outcome == ARC_PRO_OK);
        EXPECT(o.end == obj_end);
        EXPECT(o.last_decoded_bit == 4);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b2.n);

        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].scanned == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].crosstab[2][ARC_OBJFAIL_OUT_TRAILING] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].trailing_last_bit_hist.count == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].trailing_last_bit_hist.entries[0].object_type == 2);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].trailing_last_bit_hist.entries[0].last_bit == 4);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].trailing_buckets[2][4] == 1); /* bucket 16-31 */
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].set_bit_hist[2][2] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].bit_set_ok[2][0] == 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].bit_set_non_ok[2][0] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].bit_set_ok[2][4] == 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].bit_set_non_ok[2][4] == 1);

        free(b2.b);
    }

    /* 3. Object 3: one TRUNCATED object (NPC, type 16, bits 0 and 31 set, truncated ScriptArray) */
    {
        buf b3 = {0};
        uint8_t bm[20] = {0};
        bm[0] = 0x01; /* bit 0 set (Int32) */
        bm[3] = 0x80; /* bit 31 set (ScriptArray) */
        build_obj_header(&b3, ARC_OBJ_VERSION_PRO, -1, 0, 16 /* NPC */, 1, 0, bm, 20);
        bi32(&b3, 100); /* bit 0 value */
        bu8(&b3, 1);    /* bit 31 ScriptArray present=1, but truncated without SAR header */

        arc_obj o;
        int rc = arc_obj_parse(b3.b, b3.n, 0, accept_pro, 1, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_ETRUNC);
        EXPECT(o.outcome == ARC_PRO_TRUNCATED);
        EXPECT(o.stopped_bit == 31);
        EXPECT(o.stopped_wire_type == ARC_PRO_WT_SCRIPT_ARRAY);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, b3.n);

        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].scanned == 2);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].crosstab[16][ARC_OBJFAIL_OUT_TRUNCATED] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].fail_hist.count == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].fail_hist.entries[0].object_type == 16);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].fail_hist.entries[0].failing_bit == 31);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].fail_hist.entries[0].wire_type == ARC_PRO_WT_SCRIPT_ARRAY);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].set_bit_hist[16][2] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].bit_set_non_ok[16][0] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].bit_set_non_ok[16][31] == 1);

        free(b3.b);
    }

    /* 4. Object 4: one INVALID object (Armor, type 7, bit 5 Int32Array with negative size) */
    {
        buf b4 = {0};
        uint8_t bm[16] = {0};
        bm[0] = 0x20; /* bit 5 set (Int32Array) */
        build_obj_header(&b4, ARC_OBJ_VERSION_RETAIL, 1, 10, 7 /* Armor */, 0, 0, bm, 16);
        bu8(&b4, 1);     /* present = 1 */
        bi32(&b4, -1);   /* size = -1 (INVALID) */
        bi32(&b4, 1);    /* count = 1 */
        bi32(&b4, 0);    /* bitsetId = 0 */

        arc_obj o;
        int rc = arc_obj_parse(b4.b, b4.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_ERANGE);
        EXPECT(o.outcome == ARC_PRO_INVALID);
        EXPECT(o.stopped_bit == 5);
        EXPECT(o.stopped_wire_type == ARC_PRO_WT_INT32_ARRAY);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b4.n);

        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].scanned == 2);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].crosstab[7][ARC_OBJFAIL_OUT_INVALID] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].fail_hist.count == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].fail_hist.entries[0].object_type == 7);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].fail_hist.entries[0].failing_bit == 5);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].fail_hist.entries[0].wire_type == ARC_PRO_WT_INT32_ARRAY);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].set_bit_hist[7][1] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_MOB].bit_set_non_ok[7][5] == 1);

        free(b4.b);
    }

    /* 5. Object 5: SEC object with bad header */
    {
        buf b5 = {0};
        bi32(&b5, 0x12345678); /* invalid version */
        bzeros(&b5, 52);

        static const uint32_t accept_sec[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
        arc_obj o;
        int rc = arc_obj_parse(b5.b, b5.n, 0, accept_sec, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_EMAGIC);
        EXPECT(o.outcome == ARC_PRO_BAD_HEADER);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_SEC, &o, 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].scanned == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].crosstab[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_OUT_BAD_HEADER] == 1);

        free(b5.b);
    }

    /* 6. Object 6: SEC object with OK Wall */
    {
        buf b6 = {0};
        uint8_t bm[12] = {0};
        bm[0] = 0x01; /* bit 0 set (Int32) */
        build_obj_header(&b6, ARC_OBJ_VERSION_PRO, 1, 1, 0 /* Wall */, 0, 0, bm, 12);
        bi32(&b6, 99); /* bit 0 value */

        static const uint32_t accept_sec[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
        arc_obj o;
        int rc = arc_obj_parse(b6.b, b6.n, 0, accept_sec, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(o.outcome == ARC_PRO_OK);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_SEC, &o, 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].scanned == 2);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].crosstab[0][ARC_OBJFAIL_OUT_OK] == 1);

        free(b6.b);
    }

    /* Verify report output format */
    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[4096];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        EXPECT(strstr(out, "probe objfail: scanned objects pro=2 mob=2 sec=2 total=6") != NULL);

        /* PRO assertions */
        EXPECT(strstr(out, "probe objfail pro: outcomes ok=1 trailing=0 unknown_bit=0 truncated=1 invalid=0 bad_header=0 header_truncated=0 total=2") != NULL);
        EXPECT(strstr(out, "probe objfail pro: cross_tab object_type vs outcome (type,outcome=count): (0,ok)=1 (16,truncated)=1") != NULL);
        EXPECT(strstr(out, "probe objfail pro: fail_bit_wire histogram (type,bit,wire=count): (16,31,script[])=1") != NULL);
        EXPECT(strstr(out, "probe objfail pro: set_bit_count histogram (type,count=objects): (0,1)=1 (16,2)=1") != NULL);
        EXPECT(strstr(out, "probe objfail pro: bit_set_by_outcome (type,bit:ok=count,non_ok=count): (0,0:ok=1,non_ok=0) (16,0:ok=0,non_ok=1) (16,31:ok=0,non_ok=1)") != NULL);
        EXPECT(strstr(out, "probe objfail pro: trailing_exact histogram (type,trailing_bytes=count):\n") != NULL);
        EXPECT(strstr(out, "probe objfail pro: trailing_by_last_bit histogram (type,last_bit,trailing_bytes=count):\n") != NULL);
        EXPECT(strstr(out, "probe objfail pro: ok_vs_trailing_bitset: (0,ok:distinct=1:[0]=1)\n") != NULL);

        /* MOB assertions */
        EXPECT(strstr(out, "probe objfail mob: outcomes ok=0 trailing=1 unknown_bit=0 truncated=0 invalid=1 bad_header=0 header_truncated=0 total=2") != NULL);
        EXPECT(strstr(out, "probe objfail mob: cross_tab object_type vs outcome (type,outcome=count): (2,trailing)=1 (7,invalid)=1") != NULL);
        EXPECT(strstr(out, "probe objfail mob: fail_bit_wire histogram (type,bit,wire=count): (7,5,i32[])=1") != NULL);
        EXPECT(strstr(out, "probe objfail mob: trailing_last_bit histogram (type,last_bit=count): (2,4)=1") != NULL);
        EXPECT(strstr(out, "probe objfail mob: trailing_size buckets (type,bucket=count): (2,16-31)=1") != NULL);
        EXPECT(strstr(out, "probe objfail mob: set_bit_count histogram (type,count=objects): (2,2)=1 (7,1)=1") != NULL);
        EXPECT(strstr(out, "probe objfail mob: bit_set_by_outcome (type,bit:ok=count,non_ok=count): (2,0:ok=0,non_ok=1) (2,4:ok=0,non_ok=1) (7,5:ok=0,non_ok=1)") != NULL);
        EXPECT(strstr(out, "probe objfail mob: trailing_exact histogram (type,trailing_bytes=count): (2,20)=1\n") != NULL);
        EXPECT(strstr(out, "probe objfail mob: trailing_by_last_bit histogram (type,last_bit,trailing_bytes=count): (2,4,20)=1\n") != NULL);
        EXPECT(strstr(out, "probe objfail mob: ok_vs_trailing_bitset: (2,trailing:distinct=1:[0,4]=1)\n") != NULL);

        /* SEC assertions */
        EXPECT(strstr(out, "probe objfail sec: outcomes ok=1 trailing=0 unknown_bit=0 truncated=0 invalid=0 bad_header=1 header_truncated=0 total=2") != NULL);
        EXPECT(strstr(out, "probe objfail sec: cross_tab object_type vs outcome (type,outcome=count): (0,ok)=1 (bad,bad_header)=1") != NULL);
        EXPECT(strstr(out, "probe objfail sec: trailing_exact histogram (type,trailing_bytes=count):\n") != NULL);
        EXPECT(strstr(out, "probe objfail sec: trailing_by_last_bit histogram (type,last_bit,trailing_bytes=count):\n") != NULL);
        EXPECT(strstr(out, "probe objfail sec: ok_vs_trailing_bitset: (0,ok:distinct=1:[0]=1)\n") != NULL);
    }

    arc_objfail_free(&st);
}

static void t_objfail_regression_f1(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    static const uint32_t accept_sec[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };

    /* 1. Truncation under 56 bytes (e.g. 20 bytes): parse stops before object_type is read.
     * Must attribute to (bad, truncated), increment header_truncated, and NOT add to fail_hist. */
    {
        buf b = {0};
        bi32(&b, ARC_OBJ_VERSION_PRO);
        bzeros(&b, 16); /* total 20 bytes < 56 bytes */

        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_sec, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_ETRUNC);
        EXPECT(o.outcome == ARC_PRO_TRUNCATED);
        EXPECT(!o.type_valid);
        EXPECT(!o.bitmap_valid);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_SEC, &o, 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].scanned == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].crosstab[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_OUT_TRUNCATED] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].crosstab[0][ARC_OBJFAIL_OUT_TRUNCATED] == 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].header_truncated == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].fail_hist.count == 0);
        free(b.b);
    }

    /* 2. Truncation at 56 bytes (after object_type is read, before bitmap, e.g. ce/99.sec):
     * object_type is Wall (0), type_valid is 1, bitmap_valid is 0.
     * Must attribute to (0, truncated), increment header_truncated, and NOT add to fail_hist. */
    {
        buf b = {0};
        bi32(&b, ARC_OBJ_VERSION_PRO);
        put_objectid(&b, 1, 10); /* protoId */
        put_objectid(&b, 2, 0);  /* objectId */
        bu32(&b, 0);             /* object_type = 0 (Wall) */
        /* ends at 56 bytes; non-prototype so needs prop_collection_items + 12-byte bitmap */

        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_sec, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_ETRUNC);
        EXPECT(o.outcome == ARC_PRO_TRUNCATED);
        EXPECT(o.type_valid);
        EXPECT(!o.bitmap_valid);
        EXPECT(o.object_type == 0);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_SEC, &o, 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].scanned == 2);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].crosstab[0][ARC_OBJFAIL_OUT_TRUNCATED] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].header_truncated == 2);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].fail_hist.count == 0);
        free(b.b);
    }

    /* 3. Bad header on version word:
     * Must attribute to (bad, bad_header), type_valid is 0. */
    {
        buf b = {0};
        bi32(&b, 0x99999999); /* invalid version */

        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_sec, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_EMAGIC);
        EXPECT(o.outcome == ARC_PRO_BAD_HEADER);
        EXPECT(!o.type_valid);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_SEC, &o, 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].scanned == 3);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].crosstab[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_OUT_BAD_HEADER] == 1);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].crosstab[0][ARC_OBJFAIL_OUT_BAD_HEADER] == 0);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].header_truncated == 2);
        EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_SEC].fail_hist.count == 0);
        free(b.b);
    }

    /* Verify printed summary includes header_truncated and cross_tab bad bucket */
    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[4096];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        EXPECT(strstr(out, "probe objfail sec: outcomes ok=0 trailing=0 unknown_bit=0 truncated=2 invalid=0 bad_header=1 header_truncated=2 total=3") != NULL);
        EXPECT(strstr(out, "probe objfail sec: cross_tab object_type vs outcome (type,outcome=count): (0,truncated)=1 (bad,truncated)=1 (bad,bad_header)=1") != NULL);
        /* fail_bit_wire histogram must be empty without bogus (0,0,unknown) */
        EXPECT(strstr(out, "probe objfail sec: fail_bit_wire histogram (type,bit,wire=count):\n") != NULL);
        EXPECT(strstr(out, "(0,0,unknown)") == NULL);
    }

    arc_objfail_free(&st);
}

static void t_trailing_exact_helpers(void)
{
    EXPECT(arc_objfail_trailing_exact_size(0) == 0);
    EXPECT(arc_objfail_trailing_exact_size(1) == 1);
    EXPECT(arc_objfail_trailing_exact_size(20) == 20);
    EXPECT(arc_objfail_trailing_exact_size(511) == 511);
    EXPECT(arc_objfail_trailing_exact_size(512) == 512);
    EXPECT(arc_objfail_trailing_exact_size(1024) == 512);

    EXPECT(arc_objfail_trailing_exact_bucket_index(0) == -1);
    EXPECT(arc_objfail_trailing_exact_bucket_index(1) == 0);
    EXPECT(arc_objfail_trailing_exact_bucket_index(20) == 19);
    EXPECT(arc_objfail_trailing_exact_bucket_index(511) == 510);
    EXPECT(arc_objfail_trailing_exact_bucket_index(512) == 511);
    EXPECT(arc_objfail_trailing_exact_bucket_index(1024) == 511);
}

static void t_trailing_exact_and_last_bit(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    static const uint32_t accept_mob[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };

    /* Object 1: Container (type 2), bit 0 set (Int32), 1 trailing byte (size 1, bucket index 0) */
    {
        buf b = {0};
        uint8_t bm[12] = {0};
        bm[0] = 0x01; /* bit 0 */
        build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 1, 2 /* Container */, 0, 0, bm, 12);
        bi32(&b, 100);
        size_t obj_end = b.n;
        bu8(&b, 0xFF); /* 1 trailing byte */

        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(o.outcome == ARC_PRO_OK);
        EXPECT(o.end == obj_end);
        EXPECT(o.last_decoded_bit == 0);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
        free(b.b);
    }

    /* Object 2: Container (type 2), bits 0 and 4 set, 511 trailing bytes */
    {
        buf b = {0};
        uint8_t bm[12] = {0};
        bm[0] = 0x11; /* bits 0, 4 */
        build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 2, 2 /* Container */, 0, 0, bm, 12);
        bi32(&b, 100);
        bi32(&b, 200);
        size_t obj_end = b.n;
        bzeros(&b, 511); /* 511 trailing bytes */

        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(o.end == obj_end);
        EXPECT(o.last_decoded_bit == 4);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
        free(b.b);
    }

    /* Object 3: Container (type 2), bit 4 set, 512 trailing bytes */
    {
        buf b = {0};
        uint8_t bm[12] = {0};
        bm[0] = 0x10; /* bit 4 */
        build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 3, 2 /* Container */, 0, 0, bm, 12);
        bi32(&b, 300);
        size_t obj_end = b.n;
        bzeros(&b, 512); /* 512 trailing bytes -> 512+ */

        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(o.end == obj_end);
        EXPECT(o.last_decoded_bit == 4);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
        free(b.b);
    }

    /* Object 4: Scenery (type 3), no bits set, 600 trailing bytes -> last_decoded_bit == -1 ("none"), 512+ */
    {
        buf b = {0};
        uint8_t bm[12] = {0}; /* no bits set */
        build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 4, 3 /* Scenery */, 0, 0, bm, 12);
        size_t obj_end = b.n;
        bzeros(&b, 600); /* 600 trailing bytes -> 512+ */

        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(o.end == obj_end);
        EXPECT(o.last_decoded_bit == -1);

        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
        free(b.b);
    }

    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[4096];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        /* Verify trailing_exact: type 2 (1, 511, 512+) and type 3 (512+) */
        EXPECT(strstr(out, "probe objfail mob: trailing_exact histogram (type,trailing_bytes=count): (2,1)=1 (2,511)=1 (2,512+)=1 (3,512+)=1\n") != NULL);

        /* Verify trailing_by_last_bit: type 2 (last_bit 0: 1; last_bit 4: 511, 512+) and type 3 (last_bit none: 512+) */
        EXPECT(strstr(out, "probe objfail mob: trailing_by_last_bit histogram (type,last_bit,trailing_bytes=count): (2,0,1)=1 (2,4,511)=1 (2,4,512+)=1 (3,none,512+)=1\n") != NULL);
    }

    arc_objfail_free(&st);
}

static void t_ok_vs_trailing_bitset_synthetic(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    static const uint32_t accept_mob[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };

    /* Type 5 (Weapon, 16-byte bitmap):
     * OK outcome:
     * - 3 objects with bit 0 set: pattern [0], count 3
     * - 3 objects with bits 0 and 4 set: pattern [0,4], count 3
     * - 1 object with bits 0 and 5 set: pattern [0,5], count 1
     * Tie-breaker: [0] < [0,4] lexicographically, so [0]=3 comes before [0,4]=3.
     */
    for (int i = 0; i < 3; i++) {
        buf b = {0};
        uint8_t bm[16] = {0};
        bm[0] = 0x01; /* bit 0 */
        build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 10 + i, 5 /* Weapon */, 0, 0, bm, 16);
        bi32(&b, 10);
        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
        free(b.b);
    }
    for (int i = 0; i < 3; i++) {
        buf b = {0};
        uint8_t bm[16] = {0};
        bm[0] = 0x11; /* bits 0, 4 */
        build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 20 + i, 5 /* Weapon */, 0, 0, bm, 16);
        bi32(&b, 10);
        bi32(&b, 20);
        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
        free(b.b);
    }
    {
        buf b = {0};
        uint8_t bm[16] = {0};
        bm[0] = 0x01; /* bit 0 */
        bm[1] = 0x01; /* bit 8 */
        build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 30, 5 /* Weapon */, 0, 0, bm, 16);
        bi32(&b, 10);
        bi32(&b, 50);
        arc_obj o;
        int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
        EXPECT(rc == ARC_FMT_OK);
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
        free(b.b);
    }

    /* TRAILING outcome:
     * 10 distinct patterns for Weapon (type 5) with decreasing counts:
     * - Pattern p: bit (70 + p), with count (100 - p * 8)
     * e.g. p=1..10:
     * p=1: bit 71, count 92
     * p=2: bit 72, count 84
     * ...
     * p=8: bit 78, count 36
     * p=9: bit 79, count 28
     * p=10: bit 80, count 20
     * Top 8 patterns: p=1..8
     * Overflow to other: count(p=9) + count(p=10) = 48
     */
    for (int p = 1; p <= 10; p++) {
        int bit = 70 + p;
        int count = 100 - p * 8;
        for (int c = 0; c < count; c++) {
            buf b = {0};
            uint8_t bm[16] = {0};
            bm[bit / 8] |= (uint8_t)(1u << (bit % 8));
            build_obj_header(&b, ARC_OBJ_VERSION_PRO, 1, 100 * p + c, 5 /* Weapon */, 0, 0, bm, 16);
            bi32(&b, 999);
            bu8(&b, 0xAA); /* 1 trailing byte */
            arc_obj o;
            int rc = arc_obj_parse(b.b, b.n, 0, accept_mob, 2, NULL, NULL, &o);
            EXPECT(rc == ARC_FMT_OK);
            arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, b.n);
            free(b.b);
        }
    }

    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[8192];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        /* Verify ok: distinct=3:[0]=3,[0,4]=3,[0,8]=1 */
        EXPECT(strstr(out, "(5,ok:distinct=3:[0]=3,[0,4]=3,[0,8]=1)") != NULL);

        /* Verify trailing: distinct=10, top 8 patterns, other=48 */
        EXPECT(strstr(out, "(5,trailing:distinct=10:[71]=92,[72]=84,[73]=76,[74]=68,[75]=60,[76]=52,[77]=44,[78]=36,other=48)") != NULL);
    }

    arc_objfail_free(&st);
}

static void t_trailing_by_last_bit_overflow_synthetic(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    arc_objfail_container_state *cs = &st.containers[ARC_OBJFAIL_CONTAINER_MOB];

    /* Fill trailing_by_last_bit up to ARC_OBJFAIL_TRAILING_BY_LAST_BIT_CAP (2048)
     * by varying (object_type, last_decoded_bit) */
    arc_obj o;
    memset(&o, 0, sizeof o);
    o.outcome = ARC_PRO_TRAILING;
    o.type_valid = 1;
    o.end = 10;

    for (size_t i = 0; i < ARC_OBJFAIL_TRAILING_BY_LAST_BIT_CAP + 5; i++) {
        o.object_type = (uint32_t)(i % ARC_OBJFAIL_MAX_TYPES);
        o.last_decoded_bit = (int32_t)(i / ARC_OBJFAIL_MAX_TYPES);
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_MOB, &o, 11);
    }

    EXPECT(cs->trailing_by_last_bit_hist.count == ARC_OBJFAIL_TRAILING_BY_LAST_BIT_CAP);
    EXPECT(cs->trailing_by_last_bit_hist.overflow == 5);

    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[65536];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        EXPECT(strstr(out, "(other)=5") != NULL);
    }

    arc_objfail_free(&st);
}

/* Test (a): 129+ distinct synthetic bitmaps then the 129th repeated many times: distinct equals the true distinct count */
static void t_bitset_hist_exact_distinct_over_128(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    arc_objfail_container_state *cs = &st.containers[ARC_OBJFAIL_CONTAINER_PRO];

    arc_obj o;
    memset(&o, 0, sizeof o);
    o.outcome = ARC_PRO_OK;
    o.object_type = 0;
    o.type_valid = 1;
    o.bitmap_valid = 1;
    o.bitmap_len = 12;

    /* Add 150 distinct synthetic patterns (more than the initial 128 cap) */
    for (unsigned i = 0; i < 150; i++) {
        memset(o.bitmap, 0, sizeof(o.bitmap));
        o.bitmap[0] = (uint8_t)(i & 0xFF);
        o.bitmap[1] = (uint8_t)((i >> 8) & 0xFF);
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }

    arc_objfail_type_bitset_hist *h = cs->bitset_hists[0][0];
    EXPECT(h != NULL);
    EXPECT(h->count == 150);
    EXPECT(h->total_distinct == 150);
    EXPECT(h->overflow_count == 0);
    EXPECT(h->saturated == 0);

    /* Now repeat the 129th pattern (index 128: bitmap[0]=128, bitmap[1]=0) 50 times */
    memset(o.bitmap, 0, sizeof(o.bitmap));
    o.bitmap[0] = 128;
    o.bitmap[1] = 0;
    for (int rep = 0; rep < 50; rep++) {
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }

    /* Distinct must remain the true distinct count (150), never incremented on repeat */
    EXPECT(h->count == 150);
    EXPECT(h->total_distinct == 150);
    EXPECT(h->overflow_count == 0);
    EXPECT(h->saturated == 0);

    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[8192];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        EXPECT(strstr(out, "(0,ok:distinct=150:") != NULL);
        EXPECT(strstr(out, "distinct>=") == NULL);
    }

    arc_objfail_free(&st);
}

/* Test (b): a pattern first seen after 200 distinct patterns but most frequent appears first in the top-8 with its exact count */
static void t_bitset_hist_late_frequent_top8(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    arc_objfail_container_state *cs = &st.containers[ARC_OBJFAIL_CONTAINER_PRO];

    arc_obj o;
    memset(&o, 0, sizeof o);
    o.outcome = ARC_PRO_OK;
    o.object_type = 0;
    o.type_valid = 1;
    o.bitmap_valid = 1;
    o.bitmap_len = 12;

    /* Add 200 distinct patterns with count 1 each */
    for (unsigned i = 0; i < 200; i++) {
        memset(o.bitmap, 0, sizeof(o.bitmap));
        o.bitmap[0] = (uint8_t)(i & 0xFF);
        o.bitmap[1] = (uint8_t)((i >> 8) & 0xFF);
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }

    arc_objfail_type_bitset_hist *h = cs->bitset_hists[0][0];
    EXPECT(h != NULL);
    EXPECT(h->count == 200);

    /* Pattern 201: first seen AFTER 200 distinct patterns (bit 0 and bit 7 set: byte 0 = 0x81, bit 8: byte 1 = 0x01) */
    memset(o.bitmap, 0, sizeof(o.bitmap));
    o.bitmap[0] = 0x81; /* bits 0, 7 */
    o.bitmap[1] = 0x01; /* bit 8 */
    /* Add pattern 201 500 times, making it the most frequent pattern */
    for (int c = 0; c < 500; c++) {
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }

    EXPECT(h->count == 201);
    EXPECT(h->total_distinct == 201);
    EXPECT(h->overflow_count == 0);

    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[8192];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        EXPECT(strstr(out, "(0,ok:distinct=201:") != NULL);
        /* Pattern [0,7,8] with count 500 must appear FIRST in the top-8 */
        EXPECT(strstr(out, "(0,ok:distinct=201:[0,7,8]=500,") != NULL);
    }

    arc_objfail_free(&st);
}

/* Test (c): saturation path with a small test-only cap or injected limit prints distinct>= and counts unseen patterns in other= */
static void t_bitset_hist_saturation_path(void)
{
    arc_objfail_state st;
    arc_objfail_init(&st);
    arc_objfail_container_state *cs = &st.containers[ARC_OBJFAIL_CONTAINER_PRO];

    /* Inject a small cap limit of 10 */
    arc_objfail_set_bitset_cap_for_test(&st, 10);

    arc_obj o;
    memset(&o, 0, sizeof o);
    o.outcome = ARC_PRO_OK;
    o.object_type = 0;
    o.type_valid = 1;
    o.bitmap_valid = 1;
    o.bitmap_len = 12;

    /* Add 10 distinct patterns up to the cap (bits 0..9) */
    for (unsigned i = 0; i < 10; i++) {
        memset(o.bitmap, 0, sizeof(o.bitmap));
        o.bitmap[i / 8] = (uint8_t)(1u << (i % 8));
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }

    arc_objfail_type_bitset_hist *h = cs->bitset_hists[0][0];
    EXPECT(h != NULL);
    EXPECT(h->count == 10);
    EXPECT(h->total_distinct == 10);
    EXPECT(h->saturated == 1);
    EXPECT(h->overflow_count == 0);

    /* Repeat pattern 0 (already stored): count increases, total_distinct stays 10, overflow stays 0 */
    memset(o.bitmap, 0, sizeof(o.bitmap));
    o.bitmap[0] = 1;
    for (int r = 0; r < 20; r++) {
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }
    EXPECT(h->count == 10);
    EXPECT(h->total_distinct == 10);
    EXPECT(h->overflow_count == 0);

    /* Now add unseen patterns beyond the cap:
     * Pattern 10 (unseen) added 5 times
     * Pattern 11 (unseen) added 3 times
     */
    for (int r = 0; r < 5; r++) {
        memset(o.bitmap, 0, sizeof(o.bitmap));
        o.bitmap[1] = (uint8_t)(1u << 2); /* bit 10 */
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }
    for (int r = 0; r < 3; r++) {
        memset(o.bitmap, 0, sizeof(o.bitmap));
        o.bitmap[1] = (uint8_t)(1u << 3); /* bit 11 */
        arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &o, 0);
    }

    /* Stored count stays 10, distinct stays 10, overflow_count is 5 + 3 = 8 */
    EXPECT(h->count == 10);
    EXPECT(h->total_distinct == 10);
    EXPECT(h->saturated == 1);
    EXPECT(h->overflow_count == 8);

    FILE *mem = tmpfile();
    EXPECT(mem != NULL);
    if (mem) {
        arc_objfail_print(&st, mem);
        rewind(mem);
        char out[4096];
        size_t n = fread(out, 1, sizeof(out) - 1, mem);
        out[n] = '\0';
        fclose(mem);

        /* Verify distinct>=10 is printed */
        EXPECT(strstr(out, "(0,ok:distinct>=10:") != NULL);

        /* 10 stored patterns: top 8 are printed.
         * The remaining 2 stored patterns have count 1 each (2).
         * Overflow unseen patterns = 8.
         * Total in other = 2 + 8 = 10.
         */
        EXPECT(strstr(out, "other=10)") != NULL);
    }

    arc_objfail_free(&st);
}

/* B-094 fix1: probe pro path decoding a dense fixture ok */
static void t_probe_pro_dense_fixture_ok(void)
{
    buf b = {0};
    uint8_t bm[12] = {0};
    bm[0] = 0x11; /* bits 0 and 4 set */
    build_obj_header(&b, 0x00000077, -1, 0, 0 /* Wall */, 1, 0, bm, 12);

    /* Dense body: common 0..35 then Wall 64..68 */
    bi32(&b, 42); /* bit 0 Int32 */
    bu8(&b, 0);   /* bit 1 Int64 absent */
    bi32(&b, 0);  /* bit 2 */
    bi32(&b, 0);  /* bit 3 */
    bi32(&b, 20); /* bit 4 Int32 */
    for (uint32_t bit = 5; bit <= 35; bit++) {
        if (bit == 35 || (bit >= 5 && bit <= 7) || (bit >= 15 && bit <= 17) ||
            bit == 30 || bit == 31 || bit == 34) {
            bu8(&b, 0); /* absent presence-prefixed */
        } else {
            bu32(&b, 0); /* scalar */
        }
    }
    /* Wall 64..68 */
    bu32(&b, 0); bu32(&b, 0); bu32(&b, 0); /* 64..66 scalars */
    bu8(&b, 0); bu8(&b, 0);                 /* 67..68 absent SARs */

    arc_pro *p = NULL;
    int rc = arc_pro_parse(b.b, b.n, NULL, NULL, &p);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(p != NULL);
    const arc_obj *o = arc_pro_obj(p);
    EXPECT(o != NULL);
    EXPECT(o->outcome == ARC_PRO_OK);
    EXPECT(o->end == b.n);

    arc_objfail_state st;
    arc_objfail_init(&st);

    arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, o, b.n);

    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].scanned == 1);
    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].crosstab[0][ARC_OBJFAIL_OUT_OK] == 1);
    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].set_bit_hist[0][2] == 1);
    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].bit_set_ok[0][0] == 1);
    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].bit_set_ok[0][4] == 1);
    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].bit_set_non_ok[0][0] == 0);

    /* Also test fallback when arc_pro_parse fails on bad data */
    arc_obj fallback;
    memset(&fallback, 0, sizeof fallback);
    fallback.outcome = ARC_PRO_BAD_HEADER;
    arc_objfail_add_object(&st, ARC_OBJFAIL_CONTAINER_PRO, &fallback, 10);
    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].scanned == 2);
    EXPECT(st.containers[ARC_OBJFAIL_CONTAINER_PRO].crosstab[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_OUT_BAD_HEADER] == 1);

    arc_objfail_free(&st);
    arc_pro_free(p);
    free(b.b);
}

int main(void)
{
    t_trailing_bucket_indices();
    t_trailing_exact_helpers();
    t_synthetic_aggregation();
    t_objfail_regression_f1();
    t_trailing_exact_and_last_bit();
    t_ok_vs_trailing_bitset_synthetic();
    t_trailing_by_last_bit_overflow_synthetic();
    t_bitset_hist_exact_distinct_over_128();
    t_bitset_hist_late_frequent_top8();
    t_bitset_hist_saturation_path();
    t_probe_pro_dense_fixture_ok();

    if (fails) {
        printf("test_fmt_objfail: %d test(s) FAILED\n", fails);
        return 1;
    }
    printf("test_fmt_objfail: all tests passed\n");
    return 0;
}
