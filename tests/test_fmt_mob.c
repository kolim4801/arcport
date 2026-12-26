/* SPDX-License-Identifier: GPL-3.0-or-later */
/* MOB reader tests (SA-05 §10 T-MOB-1 + header/edge + fuzz).
 * All byte buffers are invented; no game data (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/mob.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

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
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }

static void put_objectid(buf *x, int16_t oid_type, int32_t a)
{
    bu8(x, (uint8_t)oid_type); bu8(x, (uint8_t)((uint16_t)oid_type >> 8));
    bzeros(x, 6);
    bi32(x, a);
    bzeros(x, 12);
}

/* T-MOB-1 — instance .mob referencing a prototype (SA-05 §10). bit 1 = the
 * packed tile LOCATION, which the shared codec reads as an Int64 (Y<<32)|X. */
static void t_mob_1(void)
{
    buf x = {0};
    bi32(&x, 0x00000008);           /* version */
    put_objectid(&x, 1, 100);       /* protoId: A, proto #100 (NOT prototype) */
    put_objectid(&x, 2, 0);         /* objectId: GUID */
    bu32(&x, 0);                    /* objectType = 0 Wall -> 12-byte bitmap */
    bi16(&x, 3);                    /* propCollectionItems (present) */
    uint8_t bitmap[12] = { 0x02, 0 };   /* bit 1 */
    bput(&x, bitmap, 12);
    bu8(&x, 1);                     /* Int64 present */
    bi32(&x, 5);                    /* low 32 = X */
    bi32(&x, 3);                    /* high 32 = Y */

    arc_mob *m = NULL;
    EXPECT(arc_mob_parse(x.b, x.n, NULL, NULL, &m) == ARC_FMT_OK);
    EXPECT(m && arc_mob_ok(m));
    const arc_obj *o = arc_mob_object(m);
    EXPECT(o && !o->is_prototype);
    EXPECT(o->proto_id.oid_type == 1);
    EXPECT(o->object_type == 0);
    EXPECT(o->prop_collection_items == 3);
    EXPECT(o->prop_count == 1);
    EXPECT(o->props[0].bit == 1 && o->props[0].present && o->props[0].len == 9);
    int64_t loc = o->props[0].v.i64;
    EXPECT((uint32_t)(loc & 0xFFFFFFFF) == 5 && (uint32_t)(loc >> 32) == 3);
    EXPECT(arc_mob_trailing(m) == 0);
    arc_mob_free(m);
    free(x.b);
}

/* B-075: a .mob carrying the 0x77 version word parses cleanly — SEC/MOB accept
 * both 0x08 and 0x77 (the real install is 100% 0x77 .mob, fmt-mob-sec.md §13).
 * The old 0x08-only reader rejected every .mob as bad_header (not_clean=100%);
 * this case fails on it. */
static void t_mob_0x77(void)
{
    buf x = {0};
    bi32(&x, 0x00000077);           /* 0x77 version word */
    put_objectid(&x, 1, 100);       /* protoId: A, proto #100 (NOT prototype) */
    put_objectid(&x, 2, 0);         /* objectId: GUID */
    bu32(&x, 0);                    /* objectType = 0 Wall -> 12-byte bitmap */
    bi16(&x, 3);                    /* propCollectionItems */
    uint8_t bitmap[12] = { 0x02, 0 };   /* bit 1 */
    bput(&x, bitmap, 12);
    bu8(&x, 1); bi32(&x, 5); bi32(&x, 3);   /* Int64 present: (Y<<32)|X */

    arc_mob *m = NULL;
    EXPECT(arc_mob_parse(x.b, x.n, NULL, NULL, &m) == ARC_FMT_OK);
    EXPECT(m && arc_mob_ok(m));
    const arc_obj *o = arc_mob_object(m);
    EXPECT(o && o->version == 0x00000077 && !o->is_prototype);
    EXPECT(o->object_type == 0 && o->prop_count == 1);
    EXPECT(arc_mob_trailing(m) == 0);
    arc_mob_free(m);
    free(x.b);
}

/* A .mob whose protoId.oidType == -1 is a prototype, not an instance — still
 * parses (shared codec) but is flagged as a prototype. */
static void t_mob_prototype_flag(void)
{
    buf x = {0};
    bi32(&x, 0x00000008);
    put_objectid(&x, -1, 0);        /* BLOCKED => prototype */
    put_objectid(&x, 1, 1);
    bu32(&x, 0);
    bzeros(&x, 12);                 /* empty bitmap, no propCollection (proto) */
    arc_mob *m = NULL;
    EXPECT(arc_mob_parse(x.b, x.n, NULL, NULL, &m) == ARC_FMT_OK);
    EXPECT(m && arc_mob_object(m)->is_prototype);
    arc_mob_free(m);
    free(x.b);
}

/* Trailing bytes after the object are an error for a plain .mob. */
static void t_mob_trailing(void)
{
    buf x = {0};
    bi32(&x, 0x00000008);
    put_objectid(&x, 1, 7);
    put_objectid(&x, 2, 0);
    bu32(&x, 0);
    bi16(&x, 0);
    bzeros(&x, 12);
    bzeros(&x, 5);                  /* 5 stray trailing bytes */
    arc_mob *m = NULL;
    int rc = arc_mob_parse(x.b, x.n, NULL, NULL, &m);
    EXPECT(rc != ARC_FMT_OK);
    EXPECT(m && !arc_mob_ok(m) && arc_mob_trailing(m) == 5);
    arc_mob_free(m);
    free(x.b);
}

/* B-094 fix1: ARC_PRO_WT_HANDLE presence byte other than 0/1 gives ARC_FMT_ERANGE. */
static arc_pro_wire_type res_handle_bit1(uint32_t t, uint32_t bit, void *u)
{
    (void)t; (void)u;
    return bit == 1 ? ARC_PRO_WT_HANDLE : ARC_PRO_WT_INT32;
}

static void t_mob_handle_presence(void)
{
    /* 1. Invalid presence byte = 2 -> ERANGE */
    {
        buf x = {0};
        bi32(&x, 0x00000077);
        put_objectid(&x, 1, 100);
        put_objectid(&x, 2, 0);
        bu32(&x, 0);                    /* Wall */
        bi16(&x, 0);                    /* propCollectionItems */
        uint8_t bitmap[12] = { 0x02, 0 }; /* bit 1 */
        bput(&x, bitmap, 12);
        bu8(&x, 2);                     /* Handle invalid presence byte = 2 */

        arc_mob *m = NULL;
        int rc = arc_mob_parse(x.b, x.n, res_handle_bit1, NULL, &m);
        EXPECT(rc == ARC_FMT_ERANGE);
        EXPECT(m && !arc_mob_ok(m));
        const arc_obj *o = arc_mob_object(m);
        EXPECT(o && o->outcome == ARC_PRO_INVALID);
        EXPECT(o && o->stopped_bit == 1);
        EXPECT(o && o->stopped_wire_type == ARC_PRO_WT_HANDLE);
        arc_mob_free(m);
        free(x.b);
    }

    /* 2. Valid present handle (presence = 1, 24-byte ObjectID) */
    {
        buf x = {0};
        bi32(&x, 0x00000077);
        put_objectid(&x, 1, 100);
        put_objectid(&x, 2, 0);
        bu32(&x, 0);                    /* Wall */
        bi16(&x, 0);                    /* propCollectionItems */
        uint8_t bitmap[12] = { 0x02, 0 }; /* bit 1 */
        bput(&x, bitmap, 12);
        bu8(&x, 1);                     /* presence = 1 */
        put_objectid(&x, 1, 333);       /* 24-byte ObjectID */

        arc_mob *m = NULL;
        int rc = arc_mob_parse(x.b, x.n, res_handle_bit1, NULL, &m);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(m && arc_mob_ok(m));
        const arc_obj *o = arc_mob_object(m);
        EXPECT(o && o->prop_count == 1);
        EXPECT(o->props[0].bit == 1 && o->props[0].type == ARC_PRO_WT_HANDLE && o->props[0].present);
        EXPECT(o->props[0].len == 25);
        arc_mob_free(m);
        free(x.b);
    }

    /* 3. Valid absent handle (presence = 0, 1 byte) */
    {
        buf x = {0};
        bi32(&x, 0x00000077);
        put_objectid(&x, 1, 100);
        put_objectid(&x, 2, 0);
        bu32(&x, 0);                    /* Wall */
        bi16(&x, 0);                    /* propCollectionItems */
        uint8_t bitmap[12] = { 0x02, 0 }; /* bit 1 */
        bput(&x, bitmap, 12);
        bu8(&x, 0);                     /* presence = 0 */

        arc_mob *m = NULL;
        int rc = arc_mob_parse(x.b, x.n, res_handle_bit1, NULL, &m);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(m && arc_mob_ok(m));
        const arc_obj *o = arc_mob_object(m);
        EXPECT(o && o->prop_count == 1);
        EXPECT(o->props[0].bit == 1 && o->props[0].type == ARC_PRO_WT_HANDLE && !o->props[0].present);
        EXPECT(o->props[0].len == 1);
        arc_mob_free(m);
        free(x.b);
    }
}

static void t_truncation(void)
{
    buf x = {0};
    bi32(&x, 0x00000008);
    put_objectid(&x, 1, 7); put_objectid(&x, 2, 0);
    bu32(&x, 0); bi16(&x, 0); bzeros(&x, 12);
    for (size_t cut = 0; cut < x.n; cut++) {
        arc_mob *m = NULL;
        EXPECT(arc_mob_parse(x.b, cut, NULL, NULL, &m) != ARC_FMT_OK);
        arc_mob_free(m);
    }
    free(x.b);
}

static void fuzz(void)
{
    uint32_t seed = 0x5a05u;
    uint8_t b[256];
    for (int it = 0; it < 20000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; b[i] = (uint8_t)(seed >> 16); }
        seed = seed * 1103515245u + 12345u;
        if (n >= 4 && (seed & 1)) { b[0] = 0x08; b[1] = b[2] = b[3] = 0; }
        arc_mob *m = NULL;
        arc_mob_parse(b, n, NULL, NULL, &m);
        arc_mob_free(m);
    }
}

/* B-095 synthetic fixtures for corrected wire-class table (D-105). */

/* 1. Item with bit 65 absent (1 B) and present (25 B) */
static void t_mob_item_bit65_handle(void)
{
    /* 1. Item bit 65 absent (len 1, presence byte = 0) */
    {
        buf x = {0};
        bi32(&x, 0x00000077);
        put_objectid(&x, 1, 100);
        put_objectid(&x, 2, 0);
        bu32(&x, 5);                      /* Item: Weapon (type 5) -> 16-byte bitmap */
        bi16(&x, 1);                      /* propCollectionItems */
        uint8_t bitmap[16] = {0};
        bitmap[8] = 0x02;                 /* bit 65: byte 8, bit 1 */
        bput(&x, bitmap, 16);
        bu8(&x, 0);                       /* bit 65 absent: presence = 0 */

        arc_mob *m = NULL;
        int rc = arc_mob_parse(x.b, x.n, NULL, NULL, &m);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(m && arc_mob_ok(m));
        const arc_obj *o = arc_mob_object(m);
        EXPECT(o && o->prop_count == 1);
        EXPECT(o->props[0].bit == 65);
        EXPECT(o->props[0].type == ARC_PRO_WT_HANDLE);
        EXPECT(o->props[0].present == 0);
        EXPECT(o->props[0].len == 1);
        EXPECT(arc_mob_trailing(m) == 0);
        arc_mob_free(m);
        free(x.b);
    }

    /* 2. Item bit 65 present (len 25, presence byte = 1 + 24 B ObjectID) */
    {
        buf x = {0};
        bi32(&x, 0x00000077);
        put_objectid(&x, 1, 100);
        put_objectid(&x, 2, 0);
        bu32(&x, 5);                      /* Weapon (type 5) */
        bi16(&x, 1);
        uint8_t bitmap[16] = {0};
        bitmap[8] = 0x02;                 /* bit 65 */
        bput(&x, bitmap, 16);
        bu8(&x, 1);                       /* bit 65 present: presence = 1 */
        put_objectid(&x, 2, 777);         /* 24-byte ObjectID */

        arc_mob *m = NULL;
        int rc = arc_mob_parse(x.b, x.n, NULL, NULL, &m);
        EXPECT(rc == ARC_FMT_OK);
        EXPECT(m && arc_mob_ok(m));
        const arc_obj *o = arc_mob_object(m);
        EXPECT(o && o->prop_count == 1);
        EXPECT(o->props[0].bit == 65);
        EXPECT(o->props[0].type == ARC_PRO_WT_HANDLE);
        EXPECT(o->props[0].present == 1);
        EXPECT(o->props[0].len == 25);
        EXPECT(arc_mob_trailing(m) == 0);
        arc_mob_free(m);
        free(x.b);
    }
}

/* 2. Weapon with a present array slot of elemSize != 24 */
static void t_mob_weapon_array_elemsize_non24(void)
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, 1, 100);
    put_objectid(&x, 2, 0);
    bu32(&x, 5);                          /* Weapon (type 5) -> 16-byte bitmap */
    bi16(&x, 1);
    uint8_t bitmap[16] = {0};
    bitmap[12] = 0x10;                    /* bit 100: byte 12, bit 4 */
    bput(&x, bitmap, 16);

    /* SAR header for bit 100 with elemSize = 4 (!= 24) */
    bu8(&x, 1);                           /* present */
    bi32(&x, 4);                          /* elemSize = 4 (!= 24) */
    bi32(&x, 2);                          /* count = 2 */
    bi32(&x, 0);                          /* bitsetId */
    bi32(&x, 111);                        /* data elem 0 */
    bi32(&x, 222);                        /* data elem 1 */
    bi32(&x, 0);                          /* bitset_words = 0 */

    arc_mob *m = NULL;
    int rc = arc_mob_parse(x.b, x.n, NULL, NULL, &m);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(m && arc_mob_ok(m));
    const arc_obj *o = arc_mob_object(m);
    EXPECT(o && o->prop_count == 1);
    EXPECT(o->props[0].bit == 100);
    EXPECT(o->props[0].type == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(o->props[0].present == 1);
    EXPECT(o->props[0].v.arr.size == 4);
    EXPECT(o->props[0].v.arr.count == 2);
    EXPECT(arc_mob_trailing(m) == 0);
    arc_mob_free(m);
    free(x.b);
}

/* 3. NPC with bit 90 set (4 B scalar) and bit 129 absent (1 B handle) */
static void t_mob_npc_bit90_scalar_bit129_handle_absent(void)
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, 1, 100);
    put_objectid(&x, 2, 0);
    bu32(&x, 16);                         /* NPC (type 16) -> 20-byte bitmap */
    bi16(&x, 2);
    uint8_t bitmap[20] = {0};
    bitmap[11] |= 0x04;                   /* bit 90: byte 11, bit 2 */
    bitmap[16] |= 0x02;                   /* bit 129: byte 16, bit 1 */
    bput(&x, bitmap, 20);

    /* Ascending bit order: bit 90 first (4 B scalar), then bit 129 (handle absent, 1 B) */
    bi32(&x, 0x12345678);
    bu8(&x, 0);

    arc_mob *m = NULL;
    int rc = arc_mob_parse(x.b, x.n, NULL, NULL, &m);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(m && arc_mob_ok(m));
    const arc_obj *o = arc_mob_object(m);
    EXPECT(o && o->prop_count == 2);
    EXPECT(o->props[0].bit == 90);
    EXPECT(o->props[0].type == ARC_PRO_WT_INT32);
    EXPECT(o->props[0].v.i32 == 0x12345678);
    EXPECT(o->props[0].len == 4);
    EXPECT(o->props[1].bit == 129);
    EXPECT(o->props[1].type == ARC_PRO_WT_HANDLE);
    EXPECT(o->props[1].present == 0);
    EXPECT(o->props[1].len == 1);
    EXPECT(arc_mob_trailing(m) == 0);
    arc_mob_free(m);
    free(x.b);
}

/* 4. PC with bit 130 SAR */
static void t_mob_pc_bit130_sar(void)
{
    buf x = {0};
    bi32(&x, 0x00000077);
    put_objectid(&x, 1, 100);
    put_objectid(&x, 2, 0);
    bu32(&x, 15);                         /* PC (type 15) -> 20-byte bitmap */
    bi16(&x, 1);
    uint8_t bitmap[20] = {0};
    bitmap[16] |= 0x04;                   /* bit 130: byte 16, bit 2 */
    bput(&x, bitmap, 20);

    /* Bit 130: SAR (ARC_PRO_WT_INT32_ARRAY), present */
    bu8(&x, 1);                           /* present */
    bi32(&x, 4);                          /* elemSize = 4 */
    bi32(&x, 1);                          /* count = 1 */
    bi32(&x, 0);                          /* bitsetId = 0 */
    bi32(&x, 9999);                       /* data */
    bi32(&x, 0);                          /* bitset_words = 0 */

    arc_mob *m = NULL;
    int rc = arc_mob_parse(x.b, x.n, NULL, NULL, &m);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(m && arc_mob_ok(m));
    const arc_obj *o = arc_mob_object(m);
    EXPECT(o && o->prop_count == 1);
    EXPECT(o->props[0].bit == 130);
    EXPECT(o->props[0].type == ARC_PRO_WT_INT32_ARRAY);
    EXPECT(o->props[0].present == 1);
    EXPECT(o->props[0].v.arr.size == 4);
    EXPECT(o->props[0].v.arr.count == 1);
    EXPECT(arc_mob_trailing(m) == 0);
    arc_mob_free(m);
    free(x.b);
}

int main(void)
{
    t_mob_1();
    t_mob_0x77();
    t_mob_prototype_flag();
    t_mob_trailing();
    t_mob_handle_presence();
    t_mob_item_bit65_handle();
    t_mob_weapon_array_elemsize_non24();
    t_mob_npc_bit90_scalar_bit129_handle_absent();
    t_mob_pc_bit130_sar();
    t_truncation();
    fuzz();
    if (fails) { printf("test_fmt_mob: %d FAILED\n", fails); return 1; }
    printf("test_fmt_mob: OK\n");
    return 0;
}
