/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PRO reader tests (SA-04 §8 acceptance fixtures + header/edge + fuzz).
 * All byte buffers are invented; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/object.h"
#include "fmt/pro.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- byte-buffer builder --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bi16(buf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
static void bi64(buf *x, int64_t v) { for (int i = 0; i < 8; i++) { bu8(x, (uint8_t)((uint64_t)v >> (8 * i))); } }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }

/* A 24-byte ObjectID: oidType i16, padding (6), then union int32 `a`, rest 0. */
static void put_objectid(buf *x, int16_t oid_type, int32_t a)
{
    bu8(x, (uint8_t)oid_type); bu8(x, (uint8_t)((uint16_t)oid_type >> 8));
    bzeros(x, 6);                              /* padding2 + padding4 */
    bi32(x, a);                               /* union first int32 */
    bzeros(x, 12);                             /* rest of the 16-byte union */
}

/* GameObjectHeader for a prototype (protoId.oidType = -1, no propCollection). */
static void put_proto_header(buf *x, uint32_t object_type)
{
    bi32(x, 0x00000077);                      /* version (B-054/D-056: 0x77) */
    put_objectid(x, -1, 0);                   /* protoId: BLOCKED => prototype */
    put_objectid(x, 1, 100);                  /* objectId: A, proto 100 */
    bu32(x, object_type);
}

static const unsigned s_expected_dense_counts[18] = {
    [ 0] = 41, [ 1] = 44, [ 2] = 47, [ 3] = 42, [ 4] = 44,
    [ 5] = 86, [ 6] = 66, [ 7] = 71, [ 8] = 65, [ 9] = 64,
    [10] = 64, [11] = 64, [12] = 65, [13] = 67, [14] = 64,
    [15] = 94, [16] = 94, [17] = 41,
};

static void put_dense_field_absent(buf *x, arc_pro_wire_type wt)
{
    switch (wt) {
    case ARC_PRO_WT_INT32:
    case ARC_PRO_WT_FLOAT:
        bu32(x, 0);
        break;
    case ARC_PRO_WT_RGB24:
        bu8(x, 0); bu8(x, 0); bu8(x, 0);
        break;
    case ARC_PRO_WT_HANDLE:
    case ARC_PRO_WT_INT64:
    case ARC_PRO_WT_STRING:
    case ARC_PRO_WT_INT32_ARRAY:
    case ARC_PRO_WT_INT64_ARRAY:
    case ARC_PRO_WT_UINT32_ARRAY:
    case ARC_PRO_WT_HANDLE_ARRAY:
    case ARC_PRO_WT_SCRIPT_ARRAY:
    case ARC_PRO_WT_QUEST_ARRAY:
        bu8(x, 0);
        break;
    case ARC_PRO_WT_OBJECTID:
        bzeros(x, 24);
        break;
    default:
        break;
    }
}

static void put_dense_body_all_absent(buf *x, uint32_t object_type)
{
    for (uint32_t b = 0; b <= 35; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(object_type, b);
        put_dense_field_absent(x, wt);
    }
    for (uint32_t b = 64; b < 160; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(object_type, b);
        if (wt != ARC_PRO_WT_UNKNOWN) {
            put_dense_field_absent(x, wt);
        }
    }
}

static buf make_dense_proto(uint32_t object_type)
{
    buf x = {0};
    put_proto_header(&x, object_type);
    bzeros(&x, arc_obj_bitmap_len(object_type));
    put_dense_body_all_absent(&x, object_type);
    return x;
}

/* Custom resolvers for the fixtures that pin specific wire types at bit order. */
static arc_pro_wire_type res_str_then_i64(uint32_t t, uint32_t bit, void *u)
{ (void)u; return bit == 0 ? ARC_PRO_WT_STRING : bit == 1 ? ARC_PRO_WT_INT64 : arc_pro_dense_wire(t, bit); }
static arc_pro_wire_type res_i32array(uint32_t t, uint32_t bit, void *u)
{ (void)u; return bit == 0 ? ARC_PRO_WT_INT32_ARRAY : arc_pro_dense_wire(t, bit); }
static arc_pro_wire_type res_stop_bit8(uint32_t t, uint32_t bit, void *u)
{ (void)u; return bit == 8 ? ARC_PRO_WT_UNKNOWN : arc_pro_dense_wire(t, bit); }

static void t_pro_version(void)   /* B-067 regression: version 0x77 accepted, body read */
{
    /* The old reader hard-coded version 0x08 and rejected the installed-set's
     * 0x00000077 as BAD_HEADER before reading a single field (B-054/D-056). The
     * corrected reader accepts it and proceeds to record field presence/sizing. */
    buf x = make_dense_proto(0);              /* Wall: 41 dense fields */

    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
    EXPECT(p && arc_pro_version(p) == 0x00000077);
    EXPECT(arc_pro_result(p) == ARC_PRO_OK);   /* body decoded, not stopped at header */
    EXPECT(arc_pro_prop_count(p) == 41);       /* 41 dense fields for Wall */
    EXPECT(arc_pro_consumed(p) == arc_pro_total(p));
    arc_pro_free(p);
    free(x.b);
}

static void t_pro_1(void)   /* Wall with fields 0 and 4 set */
{
    buf x = {0};
    put_proto_header(&x, 0);                  /* Wall -> 12-byte bitmap */
    uint8_t bitmap[12] = { 0x11, 0 };         /* bits 0 and 4 */
    bput(&x, bitmap, 12);
    bi32(&x, 10);                             /* field 0 */
    bu8(&x, 0);                               /* field 1 absent int64 */
    bi32(&x, 0);                              /* field 2 */
    bi32(&x, 0);                              /* field 3 */
    bi32(&x, 20);                             /* field 4 */
    for (uint32_t b = 5; b <= 35; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }
    for (uint32_t b = 64; b <= 68; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }

    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
    EXPECT(arc_pro_is_prototype(p));
    EXPECT(arc_pro_object_type(p) == 0);
    EXPECT(arc_pro_bitmap_len(p) == 12);
    EXPECT(arc_pro_prop_count(p) == 41);
    const arc_pro_prop *a0 = arc_pro_prop_at(p, 0), *a1 = arc_pro_prop_at(p, 4);
    EXPECT(a0 && a0->bit == 0 && a0->type == ARC_PRO_WT_INT32 && a0->v.i32 == 10 && a0->len == 4);
    EXPECT(a1 && a1->bit == 4 && a1->type == ARC_PRO_WT_INT32 && a1->v.i32 == 20);
    EXPECT(arc_pro_consumed(p) == arc_pro_total(p));   /* stream fully consumed */
    arc_pro_free(p);
    free(x.b);
}

static void t_pro_2(void)   /* presence String + absent Int64 */
{
    buf x = {0};
    put_proto_header(&x, 0);                  /* Wall, 12-byte bitmap */
    uint8_t bitmap[12] = { 0x03, 0 };         /* bits 0 (String) + 1 (Int64) */
    bput(&x, bitmap, 12);
    bu8(&x, 1);                               /* String present */
    bi32(&x, 5);                              /* len = 5 */
    bput(&x, "Hello", 5); bu8(&x, 0);         /* "Hello\0" */
    bu8(&x, 0);                               /* Int64 absent */
    for (uint32_t b = 2; b <= 35; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }
    for (uint32_t b = 64; b <= 68; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }

    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, res_str_then_i64, NULL, &p) == ARC_FMT_OK);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
    EXPECT(arc_pro_prop_count(p) == 41);
    const arc_pro_prop *s = arc_pro_prop_at(p, 0), *i = arc_pro_prop_at(p, 1);
    EXPECT(s && s->type == ARC_PRO_WT_STRING && s->present &&
           s->v.str.len == 5 && memcmp(s->v.str.ptr, "Hello", 5) == 0);
    EXPECT(i && i->type == ARC_PRO_WT_INT64 && !i->present && i->len == 1);
    arc_pro_free(p);
    free(x.b);
}

static void t_pro_3(void)   /* SAR Int32Array round-trip + corrupt count */
{
    buf x = {0};
    put_proto_header(&x, 0);
    uint8_t bitmap[12] = { 0x01, 0 };         /* bit 0 -> Int32Array */
    bput(&x, bitmap, 12);
    size_t body = x.n;
    bu8(&x, 1);                               /* present */
    bi32(&x, 4);                              /* size */
    bi32(&x, 3);                              /* count */
    bi32(&x, 0);                              /* bitsetId */
    for (int i = 1; i <= 12; i++) { bu8(&x, (uint8_t)i); }  /* 12 data bytes */
    bi32(&x, 1);                              /* bitsetCnt */
    bu32(&x, 0xFFFFFFFFu);                    /* 4 bitset bytes */
    for (uint32_t b = 1; b <= 35; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }
    for (uint32_t b = 64; b <= 68; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }

    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, res_i32array, NULL, &p) == ARC_FMT_OK);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
    const arc_pro_prop *a = arc_pro_prop_at(p, 0);
    EXPECT(a && a->present && a->len == 33);   /* 1+12+12+4+4 */
    EXPECT(a && a->v.arr.size == 4 && a->v.arr.count == 3 && a->v.arr.bitset_words == 1);
    EXPECT(a && a->len == 33);
    EXPECT(x.n > body);
    arc_pro_free(p);
    free(x.b);

    /* Corrupt count: must error cleanly (no over-read), not parse OK. */
    buf y = {0};
    put_proto_header(&y, 0);
    bput(&y, bitmap, 12);
    bu8(&y, 1); bi32(&y, 4); bi32(&y, 0x7FFFFFFF); bi32(&y, 0);
    arc_pro *q = NULL;
    int rc = arc_pro_parse(y.b, y.n, res_i32array, NULL, &q);
    EXPECT(rc != ARC_FMT_OK);
    EXPECT(q && arc_pro_result(q) != ARC_PRO_OK);
    arc_pro_free(q);
    free(y.b);
}

static void t_pro_4(void)   /* bitmap length and prop counts by type */
{
    const uint32_t type[3] = { 0, 5, 16 };    /* Wall, Weapon, NPC */
    const unsigned want[3] = { 12, 16, 20 };
    for (int t = 0; t < 3; t++) {
        buf x = make_dense_proto(type[t]);
        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_bitmap_len(p) == want[t]);
        EXPECT(p && arc_pro_prop_count(p) == s_expected_dense_counts[type[t]]);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        arc_pro_free(p);
        free(x.b);
    }
}

static void t_header_errors(void)
{
    /* Bad version: the full word must equal 0x00000077 (D-056). 0x08 is no
     * longer retail, and a first-byte-only match (0x08000077... etc.) is not
     * accepted; anything but 0x00000077 -> BAD_HEADER. */
    buf a = {0};
    bi32(&a, 0x00000008);
    put_objectid(&a, -1, 0); put_objectid(&a, 1, 0); bu32(&a, 0); bzeros(&a, 12);
    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(a.b, a.n, NULL, NULL, &p) == ARC_FMT_EMAGIC);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_BAD_HEADER);
    arc_pro_free(p); free(a.b);

    /* A value sharing the 0x77 low byte but not the full word is still bad. */
    buf a2 = {0};
    bi32(&a2, 0x01000077);
    put_objectid(&a2, -1, 0); put_objectid(&a2, 1, 0); bu32(&a2, 0); bzeros(&a2, 12);
    p = NULL;
    EXPECT(arc_pro_parse(a2.b, a2.n, NULL, NULL, &p) == ARC_FMT_EMAGIC);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_BAD_HEADER);
    arc_pro_free(p); free(a2.b);

    /* objectType out of range (18) -> BAD_HEADER. */
    buf b = {0};
    put_proto_header(&b, 18);
    p = NULL;
    EXPECT(arc_pro_parse(b.b, b.n, NULL, NULL, &p) != ARC_FMT_OK);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_BAD_HEADER);
    arc_pro_free(p); free(b.b);

    /* Every truncated prefix of a valid proto is rejected, never crashes. */
    buf c = make_dense_proto(0);
    for (size_t cut = 0; cut < c.n; cut++) {
        p = NULL;
        int rc = arc_pro_parse(c.b, cut, NULL, NULL, &p);
        EXPECT(rc != ARC_FMT_OK);
        arc_pro_free(p);
    }
    free(c.b);

    /* Unknown bit with custom resolver -> UNKNOWN_BIT, records the bit. */
    buf d = make_dense_proto(0);
    p = NULL;
    EXPECT(arc_pro_parse(d.b, d.n, res_stop_bit8, NULL, &p) == ARC_FMT_EUNKNOWN);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_UNKNOWN_BIT && arc_pro_stopped_bit(p) == 8);
    arc_pro_free(p); free(d.b);
}

static void t_not_prototype(void)   /* protoId != -1 => propCollectionItems present */
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, 1, 55);                  /* protoId A (not BLOCKED) */
    put_objectid(&x, 1, 100);
    bu32(&x, 0);                              /* Wall */
    bi16(&x, 7);                              /* propCollectionItems (present) */
    bzeros(&x, 12);                            /* empty bitmap */
    put_dense_body_all_absent(&x, 0);
    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
    EXPECT(p && !arc_pro_is_prototype(p));
    EXPECT(arc_pro_result(p) == ARC_PRO_OK && arc_pro_prop_count(p) == 41);
    arc_pro_free(p);
    free(x.b);
}

static void fuzz(void)
{
    uint32_t seed = 0x5a04u;
    uint8_t b[256];
    for (int it = 0; it < 20000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); }
        seed = seed * 1103515245u + 12345u;
        /* Force the accepted version on ~half so header+body paths run. */
        if (n >= 4 && (seed & 1)) { b[0] = 0x77; b[1] = b[2] = b[3] = 0; }
        arc_pro *p = NULL;
        arc_pro_parse(b, n, NULL, NULL, &p);
        arc_pro_free(p);
    }
}

static void t_string_nul(void)   /* String without its NUL terminator is invalid */
{
    buf x = {0};
    put_proto_header(&x, 0);
    uint8_t bitmap[12] = { 0x01, 0 };         /* bit 0 -> String */
    bput(&x, bitmap, 12);
    bu8(&x, 1); bi32(&x, 5);
    bput(&x, "Hello", 5); bu8(&x, 'X');       /* terminator byte is not NUL */
    arc_pro *p = NULL;
    int rc = arc_pro_parse(x.b, x.n, res_str_then_i64, NULL, &p);
    EXPECT(rc != ARC_FMT_OK);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_INVALID);
    arc_pro_free(p);
    free(x.b);
}

static void t_prop_bytes(void)   /* raw span accessor survives freeing the input */
{
    buf x = {0};
    put_proto_header(&x, 0);
    uint8_t bitmap[12] = { 0x01, 0 };
    bput(&x, bitmap, 12);
    size_t body = x.n;
    bu8(&x, 1); bi32(&x, 4); bi32(&x, 3); bi32(&x, 0);
    for (int i = 1; i <= 12; i++) { bu8(&x, (uint8_t)(0xA0 + i)); }
    bi32(&x, 1); bu32(&x, 0x5A5A5A5Au);
    uint8_t want[33];
    memcpy(want, x.b + body, sizeof want);
    for (uint32_t b = 1; b <= 35; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }
    for (uint32_t b = 64; b <= 68; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
    }

    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, res_i32array, NULL, &p) == ARC_FMT_OK);
    size_t total = x.n;
    memset(x.b, 0xEE, x.n);                   /* scribble + free the caller's input */
    free(x.b);
    size_t n = 0;
    const uint8_t *raw = arc_pro_prop_bytes(p, 0, &n);
    EXPECT(raw && n == sizeof want && memcmp(raw, want, sizeof want) == 0);
    size_t all = 0;
    const uint8_t *whole = arc_pro_bytes(p, &all);
    EXPECT(whole && all == total && memcmp(whole + body, want, sizeof want) == 0);
    EXPECT(arc_pro_prop_bytes(p, 41, &n) == NULL && n == 0);   /* out of range */
    arc_pro_free(p);
}

static void t_pro_probe(void)
{
    /* 1. All-zero padding */
    buf x = {0};
    put_proto_header(&x, 0);
    uint8_t bitmap[12] = { 0x11, 0 };
    bput(&x, bitmap, 12);
    bi32(&x, 10);
    bi32(&x, 20);

    arc_pro_probe_info info;
    EXPECT(arc_pro_probe(x.b, x.n, &info) == ARC_FMT_OK);
    EXPECT(info.version == 0x00000077);
    EXPECT(info.pad_class == ARC_PRO_PAD_ALL_ZERO);
    EXPECT(info.total_oids == 2);
    EXPECT(info.oids_all_zero_pad == 2);
    EXPECT(info.oids_nonzero_pad == 0);
    free(x.b);

    /* 2. Nonzero in protoId (bytes 4..9 are protoId padding2/4) */
    buf x2 = {0};
    put_proto_header(&x2, 0);
    bput(&x2, bitmap, 12);
    bi32(&x2, 10);
    bi32(&x2, 20);
    x2.b[6] = 0x55; /* protoId pad */

    EXPECT(arc_pro_probe(x2.b, x2.n, &info) == ARC_FMT_OK);
    EXPECT(info.pad_class == ARC_PRO_PAD_PROTO_NONZERO);
    EXPECT(info.total_oids == 2);
    EXPECT(info.oids_all_zero_pad == 1);
    EXPECT(info.oids_nonzero_pad == 1);
    EXPECT(info.oids_pad2_nonzero_pad4_zero == 1);
    free(x2.b);

    /* 3. Nonzero in objectId (bytes 28..33 are objectId padding2/4) */
    buf x3 = {0};
    put_proto_header(&x3, 0);
    bput(&x3, bitmap, 12);
    bi32(&x3, 10);
    bi32(&x3, 20);
    x3.b[34] = 0xAA; /* objectId pad4 nonzero (bytes 32..35) */

    EXPECT(arc_pro_probe(x3.b, x3.n, &info) == ARC_FMT_OK);
    EXPECT(info.pad_class == ARC_PRO_PAD_HEADER_NONZERO);
    EXPECT(info.total_oids == 2);
    EXPECT(info.oids_all_zero_pad == 1);
    EXPECT(info.oids_nonzero_pad == 1);
    EXPECT(info.oids_pad2_zero_pad4_nonzero == 1);
    free(x3.b);

    /* 4. Prototype with present HANDLE property (Scenery bit 65): probe must inspect handle ObjectID */
    buf x4 = {0};
    put_proto_header(&x4, 3); /* Scenery */
    x4.b[34] = 0xAA;          /* objectId pad4 nonzero */
    bzeros(&x4, 12);
    for (uint32_t b = 0; b <= 35; b++) {
        put_dense_field_absent(&x4, arc_pro_dense_wire(3, b));
    }
    bi32(&x4, 123); /* bit 64 Int32 */
    /* bit 65: Handle present with pad4 != 0 */
    bu8(&x4, 1);
    buf oid_buf = {0};
    put_objectid(&oid_buf, 1, 555);
    oid_buf.b[4] = 0x11; oid_buf.b[5] = 0x22; /* pad4 nonzero */
    bput(&x4, oid_buf.b, 24);
    free(oid_buf.b);
    for (uint32_t b = 66; b <= 69; b++) {
        put_dense_field_absent(&x4, arc_pro_dense_wire(3, b));
    }

    EXPECT(arc_pro_probe(x4.b, x4.n, &info) == ARC_FMT_OK);
    EXPECT(info.total_oids == 3); /* protoId + objectId + handle */
    EXPECT(info.oids_all_zero_pad == 1); /* protoId */
    EXPECT(info.oids_nonzero_pad == 2);  /* objectId + handle */
    EXPECT(info.oids_pad2_zero_pad4_nonzero == 2);
    free(x4.b);
}

/* B-095 / D-105: Verify arc_pro_default_wire and arc_pro_dense_wire against §11.5 / D-103 */
static void t_arcnet_entries_resolve(void)
{
    /* Common bits §11.5: 0..4 s, 5..7 SAR, 8..14 s, 15..17 SAR, 18..29 s, 30 SAR, 31 script SAR, 32..33 s, 34 SAR, 35 int64 */
    EXPECT(arc_pro_default_wire(0, 0, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 1, NULL) == ARC_PRO_WT_INT64);
    EXPECT(arc_pro_default_wire(0, 2, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 3, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 4, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 5, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(0, 15, NULL) == ARC_PRO_WT_UINT32_ARRAY);
    EXPECT(arc_pro_default_wire(0, 30, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(0, 31, NULL) == ARC_PRO_WT_SCRIPT_ARRAY);
    EXPECT(arc_pro_default_wire(0, 32, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 33, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 34, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(0, 35, NULL) == ARC_PRO_WT_INT64);

    /* Common bits 36..63 retained from D-094 */
    EXPECT(arc_pro_default_wire(0, 36, NULL) == ARC_PRO_WT_FLOAT);
    EXPECT(arc_pro_default_wire(0, 41, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(0, 44, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 48, NULL) == ARC_PRO_WT_STRING);
    EXPECT(arc_pro_default_wire(0, 63, NULL) == ARC_PRO_WT_FLOAT);

    /* Wall 64..68 */
    EXPECT(arc_pro_default_wire(0, 64, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(0, 67, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(0, 68, NULL) == ARC_PRO_WT_INT32_ARRAY);

    /* Portal 64..71 */
    EXPECT(arc_pro_default_wire(1, 64, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(1, 70, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(1, 71, NULL) == ARC_PRO_WT_INT32_ARRAY);

    /* Container 64..74 (bit 68 SAR, formerly HANDLE_ARRAY) */
    EXPECT(arc_pro_default_wire(2, 64, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(2, 68, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(2, 73, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(2, 74, NULL) == ARC_PRO_WT_INT32_ARRAY);

    /* Scenery 64..69 (bit 65 Handle) */
    EXPECT(arc_pro_default_wire(3, 64, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(3, 65, NULL) == ARC_PRO_WT_HANDLE);
    EXPECT(arc_pro_default_wire(3, 68, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(3, 69, NULL) == ARC_PRO_WT_INT32_ARRAY);

    /* Projectile 64..71 (bit 67 Handle) */
    EXPECT(arc_pro_default_wire(4, 64, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(4, 67, NULL) == ARC_PRO_WT_HANDLE);
    EXPECT(arc_pro_default_wire(4, 70, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(4, 71, NULL) == ARC_PRO_WT_INT32_ARRAY);

    /* Item types 5..14 (shared bits 64..86: bit 65 Handle, 85-86 SAR) */
    for (uint32_t t = 5; t <= 14; t++) {
        EXPECT(arc_pro_default_wire(t, 64, NULL) == ARC_PRO_WT_INT32);
        EXPECT(arc_pro_default_wire(t, 65, NULL) == ARC_PRO_WT_HANDLE);
        EXPECT(arc_pro_default_wire(t, 85, NULL) == ARC_PRO_WT_INT32_ARRAY);
        EXPECT(arc_pro_default_wire(t, 86, NULL) == ARC_PRO_WT_INT32_ARRAY);
    }

    /* Weapon 100-102 SAR, 120 Int32, 121 Int32Array, 122 Int32Array SAR */
    EXPECT(arc_pro_default_wire(5, 100, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(5, 101, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(5, 102, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(5, 120, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(5, 121, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(5, 122, NULL) == ARC_PRO_WT_INT32_ARRAY);

    /* Critter types 15..16 shared: 76 Handle, 78-82 Handle, 84 SAR, 87 SAR, 90 Int32, 96 SAR */
    for (uint32_t t = 15; t <= 16; t++) {
        EXPECT(arc_pro_default_wire(t, 64, NULL) == ARC_PRO_WT_INT32);
        EXPECT(arc_pro_default_wire(t, 76, NULL) == ARC_PRO_WT_HANDLE);
        EXPECT(arc_pro_default_wire(t, 78, NULL) == ARC_PRO_WT_HANDLE);
        EXPECT(arc_pro_default_wire(t, 82, NULL) == ARC_PRO_WT_HANDLE);
        EXPECT(arc_pro_default_wire(t, 84, NULL) == ARC_PRO_WT_INT32_ARRAY);
        EXPECT(arc_pro_default_wire(t, 87, NULL) == ARC_PRO_WT_INT32_ARRAY);
        EXPECT(arc_pro_default_wire(t, 88, NULL) == ARC_PRO_WT_INT64);
        EXPECT(arc_pro_default_wire(t, 90, NULL) == ARC_PRO_WT_INT32);
        EXPECT(arc_pro_default_wire(t, 95, NULL) == ARC_PRO_WT_INT32_ARRAY);
        EXPECT(arc_pro_default_wire(t, 96, NULL) == ARC_PRO_WT_INT32_ARRAY);
    }

    /* PC 15 specific: 130 SAR, 145 String */
    EXPECT(arc_pro_default_wire(15, 130, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(15, 145, NULL) == ARC_PRO_WT_STRING);

    /* NPC 16 specific: 129 Handle, 131-132 Handle, 135 SAR, 142 Handle */
    EXPECT(arc_pro_default_wire(16, 129, NULL) == ARC_PRO_WT_HANDLE);
    EXPECT(arc_pro_default_wire(16, 130, NULL) == ARC_PRO_WT_INT32);
    EXPECT(arc_pro_default_wire(16, 131, NULL) == ARC_PRO_WT_HANDLE);
    EXPECT(arc_pro_default_wire(16, 132, NULL) == ARC_PRO_WT_HANDLE);
    EXPECT(arc_pro_default_wire(16, 135, NULL) == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(arc_pro_default_wire(16, 142, NULL) == ARC_PRO_WT_HANDLE);
}

static void t_unmapped_bits_stay_unknown(void)
{
    /* Wall bit 96 is unmapped; Wall uses 64..68 per §11.5 */
    EXPECT(arc_pro_default_wire(0, 96, NULL) == ARC_PRO_WT_UNKNOWN);
    for (uint32_t b = 69; b <= 95; b++) {
        EXPECT(arc_pro_default_wire(0, b, NULL) == ARC_PRO_WT_UNKNOWN);
    }

    /* Portal uses 64..71 per §11.5 */
    for (uint32_t b = 72; b <= 95; b++) {
        EXPECT(arc_pro_default_wire(1, b, NULL) == ARC_PRO_WT_UNKNOWN);
    }

    /* Scenery bit 70 is unmapped (Scenery uses 64..69) */
    EXPECT(arc_pro_default_wire(3, 70, NULL) == ARC_PRO_WT_UNKNOWN);

    /* Item types 5..14: bits 87..95 are unmapped */
    for (uint32_t t = 5; t <= 14; t++) {
        for (uint32_t b = 87; b <= 95; b++) {
            EXPECT(arc_pro_default_wire(t, b, NULL) == ARC_PRO_WT_UNKNOWN);
        }
    }

    /* Container (2): bits 75..95 are unmapped */
    for (uint32_t b = 75; b <= 95; b++) {
        EXPECT(arc_pro_default_wire(2, b, NULL) == ARC_PRO_WT_UNKNOWN);
    }

    /* Trap (17): bits 69..95 are unmapped */
    for (uint32_t b = 69; b <= 95; b++) {
        EXPECT(arc_pro_default_wire(17, b, NULL) == ARC_PRO_WT_UNKNOWN);
    }

    /* Pc (15) and Npc (16): bits 97..127 and 153..159 are unmapped */
    for (uint32_t b = 97; b <= 127; b++) {
        EXPECT(arc_pro_default_wire(15, b, NULL) == ARC_PRO_WT_UNKNOWN);
        EXPECT(arc_pro_default_wire(16, b, NULL) == ARC_PRO_WT_UNKNOWN);
    }
    for (uint32_t b = 153; b <= 159; b++) {
        EXPECT(arc_pro_default_wire(15, b, NULL) == ARC_PRO_WT_UNKNOWN);
        EXPECT(arc_pro_default_wire(16, b, NULL) == ARC_PRO_WT_UNKNOWN);
    }

    /* Out of range objectType */
    EXPECT(arc_pro_default_wire(18, 64, NULL) == ARC_PRO_WT_UNKNOWN);
    EXPECT(arc_pro_default_wire(99, 64, NULL) == ARC_PRO_WT_UNKNOWN);

    /* Out of range bits >= 160 */
    for (uint32_t t = 0; t < 18; t++) {
        EXPECT(arc_pro_default_wire(t, 160, NULL) == ARC_PRO_WT_UNKNOWN);
        EXPECT(arc_pro_default_wire(t, 255, NULL) == ARC_PRO_WT_UNKNOWN);
    }
}

static void t_default_and_dense_classes_agree(void)
{
    for (uint32_t t = 0; t < 18; t++) {
        for (uint32_t b = 0; b <= 35; b++) {
            EXPECT(arc_pro_default_wire(t, b, NULL) == arc_pro_dense_wire(t, b));
            EXPECT(arc_pro_default_wire(t, b, NULL) != ARC_PRO_WT_UNKNOWN);
        }
        for (uint32_t b = 64; b < 160; b++) {
            EXPECT(arc_pro_default_wire(t, b, NULL) == arc_pro_dense_wire(t, b));
        }
    }
    /* Common bits 36..63 keep their D-094 classes in default_wire, while dense_wire returns UNKNOWN */
    for (uint32_t b = 36; b < 64; b++) {
        EXPECT(arc_pro_dense_wire(0, b) == ARC_PRO_WT_UNKNOWN);
        EXPECT(arc_pro_default_wire(0, b, NULL) != ARC_PRO_WT_UNKNOWN);
    }
}

static void t_synthetic_proto_per_type_exact(void)
{
    buf x = {0};
    put_proto_header(&x, 5); /* 5 = Weapon */
    /* Weapon bitmap is 16 bytes.
     * Set bits:
     * bit 0 (Common Int32): bitmap byte 0 = 0x01
     * bit 64 (Item Int32): bitmap byte 8 = 0x01
     * bit 120 (Weapon Int32): bitmap byte 15 bit 0 = 0x01
     * bit 121 (Weapon Int32Array): bitmap byte 15 bit 1 = 0x02
     * bit 122 (Weapon Int64Array): bitmap byte 15 bit 2 = 0x04
     */
    uint8_t bm[16] = {0};
    bm[0] = 0x01;
    bm[8] = 0x01;
    bm[15] = 0x07;
    bput(&x, bm, 16);

    /* Common block (0..35): bit 0 Int32, bits 1..35 absent */
    bi32(&x, 1234);
    for (uint32_t b = 1; b <= 35; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(5, b));
    }

    /* Item shared block (64..86): bit 64 Int32, bits 65..86 absent */
    bi32(&x, 5678);
    for (uint32_t b = 65; b <= 86; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(5, b));
    }

    /* Weapon block (96..122): bits 96..119 absent, 120 Int32, 121 Int32Array present, 122 Int64Array absent */
    for (uint32_t b = 96; b <= 119; b++) {
        put_dense_field_absent(&x, arc_pro_dense_wire(5, b));
    }
    bi32(&x, 9012);
    bu8(&x, 1);
    bi32(&x, 4);
    bi32(&x, 2);
    bi32(&x, 0);
    bi32(&x, 111);
    bi32(&x, 222);
    bi32(&x, 0);
    bu8(&x, 0);

    arc_pro *p = NULL;
    int rc = arc_pro_parse(x.b, x.n, NULL, NULL, &p);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(p != NULL);
    EXPECT(arc_pro_result(p) == ARC_PRO_OK);
    EXPECT(arc_pro_is_prototype(p) == 1);
    EXPECT(arc_pro_object_type(p) == 5);
    EXPECT(arc_pro_prop_count(p) == 86);

    const arc_pro_prop *p0 = arc_pro_prop_at(p, 0);
    EXPECT(p0 && p0->bit == 0 && p0->type == ARC_PRO_WT_INT32 && p0->v.i32 == 1234 && p0->len == 4);

    const arc_pro_prop *p1 = arc_pro_prop_at(p, 36);
    EXPECT(p1 && p1->bit == 64 && p1->type == ARC_PRO_WT_INT32 && p1->v.i32 == 5678 && p1->len == 4);

    const arc_pro_prop *p2 = arc_pro_prop_at(p, 83);
    EXPECT(p2 && p2->bit == 120 && p2->type == ARC_PRO_WT_INT32 && p2->v.i32 == 9012 && p2->len == 4);

    const arc_pro_prop *p3 = arc_pro_prop_at(p, 84);
    EXPECT(p3 && p3->bit == 121 && p3->type == ARC_PRO_WT_INT32_ARRAY && p3->present);
    if (p3) {
        EXPECT(p3->v.arr.size == 4 && p3->v.arr.count == 2 && p3->v.arr.bitset_words == 0);
    }

    const arc_pro_prop *p4 = arc_pro_prop_at(p, 85);
    EXPECT(p4 && p4->bit == 122 && p4->type == ARC_PRO_WT_INT32_ARRAY && !p4->present);

    EXPECT(arc_pro_consumed(p) == x.n);
    EXPECT(arc_pro_total(p) == x.n);

    arc_pro_free(p);
    free(x.b);
}

static void t_pro_bitmap_regression_f2(void)
{
    /* Truncated header before bitmap: bitmap_valid is 0, arc_pro_bitmap returns NULL and *len_out = 0 */
    buf b = {0};
    put_proto_header(&b, 0); /* 56-byte header: version + protoId + objectId + type=0 (Wall) */
    /* bitmap not appended, so cut before bitmap */

    arc_pro *p = NULL;
    int rc = arc_pro_parse(b.b, b.n, NULL, NULL, &p);
    EXPECT(rc == ARC_FMT_ETRUNC);
    EXPECT(p != NULL);
    if (p) {
        EXPECT(arc_pro_result(p) == ARC_PRO_TRUNCATED);
        unsigned len = 999;
        const uint8_t *bm = arc_pro_bitmap(p, &len);
        EXPECT(bm == NULL);
        EXPECT(len == 0);
        /* Also test len_out == NULL */
        EXPECT(arc_pro_bitmap(p, NULL) == NULL);
        arc_pro_free(p);
    }
    free(b.b);

    /* Also test NULL p */
    {
        unsigned len = 999;
        const uint8_t *bm = arc_pro_bitmap(NULL, &len);
        EXPECT(bm == NULL);
        EXPECT(len == 0);
        EXPECT(arc_pro_bitmap(NULL, NULL) == NULL);
    }

    /* Valid prototype: bitmap_valid is 1, arc_pro_bitmap returns pointer and correct length */
    {
        buf v = {0};
        put_proto_header(&v, 0);
        uint8_t bm_valid[12] = { 0x11, 0 };
        bput(&v, bm_valid, 12);
        put_dense_body_all_absent(&v, 0);

        p = NULL;
        rc = arc_pro_parse(v.b, v.n, NULL, NULL, &p);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(p != NULL);
        if (p) {
            unsigned len = 0;
            const uint8_t *bm = arc_pro_bitmap(p, &len);
            EXPECT(bm != NULL);
            EXPECT(len == 12);
            EXPECT(memcmp(bm, bm_valid, 12) == 0);
            arc_pro_free(p);
        }
        free(v.b);
    }
}

static void t_all_types_dense_absent(void)
{
    for (uint32_t t = 0; t < 18; t++) {
        buf x = make_dense_proto(t);
        arc_pro *p = NULL;
        int rc = arc_pro_parse(x.b, x.n, NULL, NULL, &p);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(p != NULL);
        if (p) {
            EXPECT(arc_pro_result(p) == ARC_PRO_OK);
            EXPECT(arc_pro_is_prototype(p));
            EXPECT(arc_pro_object_type(p) == t);
            EXPECT(arc_pro_prop_count(p) == s_expected_dense_counts[t]);
            EXPECT(arc_pro_consumed(p) == x.n);
            EXPECT(arc_pro_total(p) == x.n);
            arc_pro_free(p);
        }
        free(x.b);
    }
}

static void t_dense_present_fixtures(void)
{
    /* 1. Present SAR (elemSize 4, count 2, 2 footer words) on Wall bit 5 */
    {
        buf x = {0};
        put_proto_header(&x, 0);
        bzeros(&x, 12);
        bi32(&x, 11);                            /* bit 0 */
        bu8(&x, 0);                              /* bit 1 absent int64 */
        bi32(&x, 22); bi32(&x, 33); bi32(&x, 44);/* bits 2..4 */
        /* bit 5: SAR present */
        bu8(&x, 1);
        bi32(&x, 4);                              /* elemSize */
        bi32(&x, 2);                              /* count */
        bi32(&x, 0);                              /* bitsetId */
        bi32(&x, 100); bi32(&x, 200);             /* data */
        bi32(&x, 2);                              /* bitsetWords */
        bu32(&x, 0xAAAAAAAAu); bu32(&x, 0x55555555u); /* words */
        for (uint32_t b = 6; b <= 35; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }
        for (uint32_t b = 64; b <= 68; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        const arc_pro_prop *pr = arc_pro_prop_at(p, 5);
        EXPECT(pr && pr->bit == 5 && pr->type == ARC_PRO_WT_INT32_ARRAY && pr->present);
        EXPECT(pr && pr->v.arr.size == 4 && pr->v.arr.count == 2 && pr->v.arr.bitset_words == 2);
        EXPECT(pr && pr->len == 1 + 4 + 4 + 4 + 8 + 4 + 8);
        arc_pro_free(p);
        free(x.b);
    }

    /* 2. Present handle (25 B) on Scenery bit 65 */
    {
        buf x = {0};
        put_proto_header(&x, 3); /* Scenery */
        bzeros(&x, 12);
        for (uint32_t b = 0; b <= 35; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(3, b));
        }
        bi32(&x, 123); /* bit 64 Int32 */
        /* bit 65: Handle present (1 B presence + 24 B ObjectID) */
        bu8(&x, 1);
        put_objectid(&x, 1, 999);
        for (uint32_t b = 66; b <= 69; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(3, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        const arc_pro_prop *pr = arc_pro_prop_at(p, 37); /* bit 65 is at index 37 */
        EXPECT(pr && pr->bit == 65 && pr->type == ARC_PRO_WT_HANDLE && pr->present);
        EXPECT(pr && pr->len == 25);
        arc_pro_free(p);
        free(x.b);
    }

    /* 3. Present int64 on Wall bit 1 */
    {
        buf x = {0};
        put_proto_header(&x, 0);
        bzeros(&x, 12);
        bi32(&x, 42);
        bu8(&x, 1); bi64(&x, 0x1122334455667788LL);
        for (uint32_t b = 2; b <= 35; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }
        for (uint32_t b = 64; b <= 68; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        const arc_pro_prop *pr = arc_pro_prop_at(p, 1);
        EXPECT(pr && pr->bit == 1 && pr->type == ARC_PRO_WT_INT64 && pr->present);
        EXPECT(pr && pr->v.i64 == 0x1122334455667788LL && pr->len == 9);
        arc_pro_free(p);
        free(x.b);
    }

    /* 4. Present string on PC bit 145 */
    {
        buf x = {0};
        put_proto_header(&x, 15); /* PC */
        bzeros(&x, 20);           /* 20-byte bitmap */
        for (uint32_t b = 0; b <= 35; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(15, b));
        }
        for (uint32_t b = 64; b <= 96; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(15, b));
        }
        for (uint32_t b = 128; b < 145; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(15, b));
        }
        /* bit 145: String present */
        bu8(&x, 1);
        bi32(&x, 4);
        bput(&x, "Hero", 4); bu8(&x, 0);
        for (uint32_t b = 146; b <= 152; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(15, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        /* In PC: 36 (common) + 33 (shared) + 17 (128..144) = index 86 */
        const arc_pro_prop *pr = arc_pro_prop_at(p, 86);
        EXPECT(pr && pr->bit == 145 && pr->type == ARC_PRO_WT_STRING && pr->present);
        EXPECT(pr && pr->v.str.len == 4 && memcmp(pr->v.str.ptr, "Hero", 4) == 0);
        EXPECT(pr && pr->len == 1 + 4 + 5);
        arc_pro_free(p);
        free(x.b);
    }

    /* 5. Critter bit 90 scalar (4 B INT32, D-103) */
    {
        EXPECT(arc_pro_dense_wire(15, 90) == ARC_PRO_WT_INT32);
        EXPECT(arc_pro_dense_wire(16, 90) == ARC_PRO_WT_INT32);

        buf x = {0};
        put_proto_header(&x, 16); /* NPC */
        bzeros(&x, 20);           /* 20-byte bitmap */
        for (uint32_t b = 0; b <= 35; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(16, b));
        }
        for (uint32_t b = 64; b < 90; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(16, b));
        }
        bi32(&x, 9999);           /* bit 90 scalar Int32 */
        for (uint32_t b = 91; b <= 96; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(16, b));
        }
        for (uint32_t b = 128; b <= 152; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(16, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        /* bit 90 index in NPC: 36 (common) + 26 (64..89) = index 62 */
        const arc_pro_prop *pr = arc_pro_prop_at(p, 62);
        EXPECT(pr && pr->bit == 90 && pr->type == ARC_PRO_WT_INT32 && !pr->present);
        EXPECT(pr && pr->v.i32 == 9999 && pr->len == 4);
        arc_pro_free(p);
        free(x.b);
    }

    /* 6. PC bit 130 SAR (ARC_PRO_WT_INT32_ARRAY, D-103) */
    {
        EXPECT(arc_pro_dense_wire(15, 128) == ARC_PRO_WT_INT32);
        EXPECT(arc_pro_dense_wire(15, 129) == ARC_PRO_WT_INT32);
        EXPECT(arc_pro_dense_wire(15, 130) == ARC_PRO_WT_INT32_ARRAY);

        buf x = {0};
        put_proto_header(&x, 15); /* PC */
        bzeros(&x, 20);           /* 20-byte bitmap */
        for (uint32_t b = 0; b <= 35; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(15, b));
        }
        for (uint32_t b = 64; b <= 96; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(15, b));
        }
        bi32(&x, 10);             /* bit 128 scalar */
        bi32(&x, 20);             /* bit 129 scalar */
        /* bit 130: SAR present */
        bu8(&x, 1);               /* presence */
        bi32(&x, 4);              /* elemSize */
        bi32(&x, 2);              /* count */
        bi32(&x, 0);              /* bitsetId */
        bi32(&x, 111); bi32(&x, 222); /* data */
        bi32(&x, 1);              /* bitsetWords */
        bu32(&x, 0xFFFFFFFFu);    /* bitset */
        for (uint32_t b = 131; b <= 152; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(15, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        /* bit 130 index in PC: 36 (common) + 33 (shared) + 2 (128..129) = index 71 */
        const arc_pro_prop *pr = arc_pro_prop_at(p, 71);
        EXPECT(pr && pr->bit == 130 && pr->type == ARC_PRO_WT_INT32_ARRAY && pr->present);
        EXPECT(pr && pr->v.arr.size == 4 && pr->v.arr.count == 2 && pr->v.arr.bitset_words == 1);
        EXPECT(pr && pr->len == 1 + 12 + 8 + 4 + 4);
        arc_pro_free(p);
        free(x.b);
    }

    /* 7. NPC bit 129 HANDLE (ARC_PRO_WT_HANDLE, D-103) */
    {
        EXPECT(arc_pro_dense_wire(16, 128) == ARC_PRO_WT_INT32);
        EXPECT(arc_pro_dense_wire(16, 129) == ARC_PRO_WT_HANDLE);
        EXPECT(arc_pro_dense_wire(16, 130) == ARC_PRO_WT_INT32);

        buf x = {0};
        put_proto_header(&x, 16); /* NPC */
        bzeros(&x, 20);           /* 20-byte bitmap */
        for (uint32_t b = 0; b <= 35; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(16, b));
        }
        for (uint32_t b = 64; b <= 96; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(16, b));
        }
        bi32(&x, 55);             /* bit 128 scalar */
        /* bit 129: Handle present */
        bu8(&x, 1);
        put_objectid(&x, 1, 888); /* 24 B ObjectID */
        bi32(&x, 66);             /* bit 130 scalar */
        for (uint32_t b = 131; b <= 152; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(16, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        /* bit 129 index in NPC: 36 (common) + 33 (shared) + 1 (128) = index 70 */
        const arc_pro_prop *pr = arc_pro_prop_at(p, 70);
        EXPECT(pr && pr->bit == 129 && pr->type == ARC_PRO_WT_HANDLE && pr->present);
        EXPECT(pr && pr->len == 25);
        arc_pro_free(p);
        free(x.b);
    }
}

static void t_bit34_absent_vs_present(void)
{
    /* Absent: 1 B */
    {
        buf x = {0};
        put_proto_header(&x, 0);
        bzeros(&x, 12);
        for (uint32_t b = 0; b < 34; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }
        bu8(&x, 0); /* bit 34 absent */
        bu8(&x, 0); /* bit 35 absent int64 */
        for (uint32_t b = 64; b <= 68; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        const arc_pro_prop *pr = arc_pro_prop_at(p, 34);
        EXPECT(pr && pr->bit == 34 && pr->type == ARC_PRO_WT_INT32_ARRAY && !pr->present && pr->len == 1);
        arc_pro_free(p);
        free(x.b);
    }

    /* Present: SAR */
    {
        buf x = {0};
        put_proto_header(&x, 0);
        bzeros(&x, 12);
        for (uint32_t b = 0; b < 34; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }
        /* bit 34: SAR present */
        bu8(&x, 1);
        bi32(&x, 4);
        bi32(&x, 1);
        bi32(&x, 0);
        bi32(&x, 777);
        bi32(&x, 1);
        bu32(&x, 0x12345678u);
        bu8(&x, 0); /* bit 35 absent int64 */
        for (uint32_t b = 64; b <= 68; b++) {
            put_dense_field_absent(&x, arc_pro_dense_wire(0, b));
        }

        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_OK);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_OK);
        const arc_pro_prop *pr = arc_pro_prop_at(p, 34);
        EXPECT(pr && pr->bit == 34 && pr->type == ARC_PRO_WT_INT32_ARRAY && pr->present);
        EXPECT(pr && pr->v.arr.size == 4 && pr->v.arr.count == 1 && pr->v.arr.bitset_words == 1);
        EXPECT(pr && pr->len == 1 + 4 + 4 + 4 + 4 + 4 + 4);
        arc_pro_free(p);
        free(x.b);
    }
}

static void t_bitmap_bits_ignored(void)
{
    buf x1 = {0}, x2 = {0};
    put_proto_header(&x1, 0);
    bzeros(&x1, 12); /* all bitmap bits 0 */
    put_dense_body_all_absent(&x1, 0);

    put_proto_header(&x2, 0);
    for (int i = 0; i < 12; i++) { bu8(&x2, 0xFF); } /* all bitmap bits 1 */
    put_dense_body_all_absent(&x2, 0);

    arc_pro *p1 = NULL, *p2 = NULL;
    EXPECT(arc_pro_parse(x1.b, x1.n, NULL, NULL, &p1) == ARC_FMT_OK);
    EXPECT(arc_pro_parse(x2.b, x2.n, NULL, NULL, &p2) == ARC_FMT_OK);
    EXPECT(p1 && arc_pro_result(p1) == ARC_PRO_OK);
    EXPECT(p2 && arc_pro_result(p2) == ARC_PRO_OK);
    EXPECT(arc_pro_prop_count(p1) == 41 && arc_pro_prop_count(p2) == 41);

    for (unsigned i = 0; i < 41; i++) {
        const arc_pro_prop *a = arc_pro_prop_at(p1, i);
        const arc_pro_prop *b = arc_pro_prop_at(p2, i);
        EXPECT(a && b);
        if (a && b) {
            EXPECT(a->bit == b->bit);
            EXPECT(a->type == b->type);
            EXPECT(a->len == b->len);
            EXPECT(a->present == b->present);
        }
    }
    arc_pro_free(p1); free(x1.b);
    arc_pro_free(p2); free(x2.b);
}

static void t_presence_byte_invalid(void)
{
    /* SAR presence byte = 2 -> INVALID / ERANGE */
    {
        buf x = make_dense_proto(0);
        /* bit 5 is SAR. Offset in x: 56 (hdr) + 12 (bm) + 4 (bit 0) + 1 (bit 1) + 4*3 (bits 2..4) = 85 */
        /* Let's verify offset: 56 + 12 = 68 (body start). bit 0: 68..71. bit 1: 72. bits 2..4: 73..84. bit 5: 85. */
        x.b[85] = 2;
        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_ERANGE);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_INVALID);
        EXPECT(p && arc_pro_stopped_bit(p) == 5);
        EXPECT(p && arc_pro_stopped_wire_type(p) == ARC_PRO_WT_INT32_ARRAY);
        arc_pro_free(p); free(x.b);
    }

    /* Int64 presence byte = 2 -> INVALID / ERANGE */
    {
        buf x = make_dense_proto(0);
        /* bit 1 is Int64. Offset: 56 + 12 + 4 = 72 */
        x.b[72] = 2;
        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_ERANGE);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_INVALID);
        EXPECT(p && arc_pro_stopped_bit(p) == 1);
        EXPECT(p && arc_pro_stopped_wire_type(p) == ARC_PRO_WT_INT64);
        arc_pro_free(p); free(x.b);
    }

    /* Handle presence byte = 2 -> INVALID / ERANGE */
    {
        buf x = {0};
        put_proto_header(&x, 3); /* Scenery */
        bzeros(&x, 12);
        for (uint32_t b = 0; b <= 35; b++) { put_dense_field_absent(&x, arc_pro_dense_wire(3, b)); }
        bi32(&x, 0); /* bit 64 */
        bu8(&x, 2);  /* bit 65 Handle presence = 2 */
        for (uint32_t b = 66; b <= 69; b++) { put_dense_field_absent(&x, arc_pro_dense_wire(3, b)); }
        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_ERANGE);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_INVALID);
        EXPECT(p && arc_pro_stopped_bit(p) == 65);
        EXPECT(p && arc_pro_stopped_wire_type(p) == ARC_PRO_WT_HANDLE);
        arc_pro_free(p); free(x.b);
    }

    /* String presence byte = 2 -> INVALID / ERANGE */
    {
        buf y = {0};
        put_proto_header(&y, 15);
        bzeros(&y, 20);
        for (uint32_t b = 0; b <= 35; b++) { put_dense_field_absent(&y, arc_pro_dense_wire(15, b)); }
        for (uint32_t b = 64; b <= 96; b++) { put_dense_field_absent(&y, arc_pro_dense_wire(15, b)); }
        for (uint32_t b = 128; b < 145; b++) { put_dense_field_absent(&y, arc_pro_dense_wire(15, b)); }
        bu8(&y, 2); /* bit 145 invalid presence byte */
        for (uint32_t b = 146; b <= 152; b++) { put_dense_field_absent(&y, arc_pro_dense_wire(15, b)); }
        arc_pro *p = NULL;
        EXPECT(arc_pro_parse(y.b, y.n, NULL, NULL, &p) == ARC_FMT_ERANGE);
        EXPECT(p && arc_pro_result(p) == ARC_PRO_INVALID);
        EXPECT(p && arc_pro_stopped_bit(p) == 145);
        EXPECT(p && arc_pro_stopped_wire_type(p) == ARC_PRO_WT_STRING);
        arc_pro_free(p); free(y.b);
    }
}

static void t_cut_buffer_truncated(void)
{
    buf x = make_dense_proto(0);
    /* Cut 1 byte off the end */
    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n - 1, NULL, NULL, &p) == ARC_FMT_ETRUNC);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_TRUNCATED);
    EXPECT(p && arc_pro_stopped_bit(p) == 68);
    EXPECT(p && arc_pro_stopped_wire_type(p) == ARC_PRO_WT_INT32_ARRAY);
    arc_pro_free(p);

    /* Cut in the middle (offset 70) */
    p = NULL;
    EXPECT(arc_pro_parse(x.b, 70, NULL, NULL, &p) == ARC_FMT_ETRUNC);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_TRUNCATED);
    EXPECT(p && arc_pro_stopped_bit(p) == 0);
    arc_pro_free(p);

    free(x.b);
}

static void t_extra_byte_trailing(void)
{
    buf x = make_dense_proto(0);
    bu8(&x, 0xEE);
    arc_pro *p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_ECODEC);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_TRAILING);
    EXPECT(p && arc_pro_consumed(p) == x.n - 1);
    EXPECT(p && arc_pro_total(p) == x.n);
    arc_pro_free(p);

    bu8(&x, 0xAA); bu8(&x, 0xBB);
    p = NULL;
    EXPECT(arc_pro_parse(x.b, x.n, NULL, NULL, &p) == ARC_FMT_ECODEC);
    EXPECT(p && arc_pro_result(p) == ARC_PRO_TRAILING);
    EXPECT(p && arc_pro_consumed(p) == x.n - 3);
    EXPECT(p && arc_pro_total(p) == x.n);
    arc_pro_free(p);

    free(x.b);
}

int main(void)
{
    t_arcnet_entries_resolve();
    t_default_and_dense_classes_agree();
    t_unmapped_bits_stay_unknown();
    t_synthetic_proto_per_type_exact();
    t_all_types_dense_absent();
    t_dense_present_fixtures();
    t_bit34_absent_vs_present();
    t_bitmap_bits_ignored();
    t_presence_byte_invalid();
    t_cut_buffer_truncated();
    t_extra_byte_trailing();
    t_pro_version();
    t_pro_1();
    t_pro_2();
    t_pro_3();
    t_pro_4();
    t_pro_probe();
    t_header_errors();
    t_not_prototype();
    t_string_nul();
    t_prop_bytes();
    t_pro_bitmap_regression_f2();
    fuzz();
    if (fails) { printf("test_fmt_pro: %d FAILED\n", fails); return 1; }
    printf("test_fmt_pro: OK\n");
    return 0;
}
