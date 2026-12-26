/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Prototype registry + MOB/SEC inheritance resolver tests (B-064 part (c)).
 * All byte buffers are invented in-memory; no game data (CLAUDE.md / LEGAL §3).
 * Covers:
 *   - a field set inline on the object resolves INLINE (the override wins);
 *   - an unset field inherits the prototype's value (INHERITED);
 *   - a field neither side sets resolves ABSENT (no guess, B-082 untouched);
 *   - a missing / non-number-referenced prototype is a DEFINED ARC_FMT_ENOENT
 *     (ARC_FIELD_PROTO_MISSING), never a crash;
 *   - a prototype object and a NULL proto reference never inherit;
 *   - the registry caches hits and misses (one load per proto number). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/object.h"
#include "fmt/pro.h"
#include "map/maploader.h"
#include "map/objfield.h"
#include "map/proto.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- byte builder (same shape as the other fmt tests) ---- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bi16(buf *x, int16_t v) { bu8(x, (uint8_t)v); bu8(x, (uint8_t)((uint16_t)v >> 8)); }
static void bi64(buf *x, int64_t v) { for (int i = 0; i < 8; i++) { bu8(x, (uint8_t)((uint64_t)v >> (8 * i))); } }
static void bzeros(buf *x, size_t n) { while (n--) { bu8(x, 0); } }

static void put_objectid(buf *x, int16_t oid_type, int32_t a)
{
    bu8(x, (uint8_t)oid_type); bu8(x, (uint8_t)((uint16_t)oid_type >> 8));
    bzeros(x, 6);
    bi32(x, a);          /* union's first int32 = proto number for A-type */
    bzeros(x, 12);
}

/* A prototype .pro: version 0x77, protoId BLOCKED (oidType -1), Wall (type 0),
 * no propCollectionItems; defines bit 0 (Int32) and bit 1 (Int64), followed
 * by all remaining dense fields for Wall (bits 2..35 and 64..68). */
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

/* An instance object: version 0x77, protoId A-type (oid_type, num), Wall,
 * propCollectionItems present, overriding ONLY bit 0 (Int32 = i32_val). */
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

static int parse_obj(const buf *b, arc_obj *out)
{
    static const uint32_t accept[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    return arc_obj_parse(b->b, b->n, 0, accept, 2, NULL, NULL, out);
}

static int parse_obj_res(const buf *b, arc_pro_wire_resolver resolver, arc_obj *out)
{
    static const uint32_t accept[] = { ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO };
    return arc_obj_parse(b->b, b->n, 0, accept, 2, resolver, NULL, out);
}

static arc_pro_wire_type stop_bit8_resolver(uint32_t object_type, uint32_t bit, void *user)
{
    (void)object_type; (void)user;
    if (bit == 8) { return ARC_PRO_WT_UNKNOWN; }
    return arc_pro_default_wire(object_type, bit, user);
}

/* ---- in-memory source: exact-path reads + a one-star glob resolver ---- */
#define SRC_MAX 16
typedef struct { char path[600]; buf data; int fail_read; } src_entry;
typedef struct { src_entry e[SRC_MAX]; size_t n; int fail_resolve_index; } mem_src;

static void mem_add(mem_src *s, const char *path, buf data)
{
    snprintf(s->e[s->n].path, sizeof s->e[s->n].path, "%s", path);
    s->e[s->n].data = data;
    s->e[s->n].fail_read = 0;
    s->n++;
}
static int mem_read(void *ctx, const char *path, void **out, size_t *size)
{
    mem_src *s = (mem_src *)ctx;
    for (size_t i = 0; i < s->n; i++) {
        if (strcmp(s->e[i].path, path) == 0) {
            if (s->e[i].fail_read) { return -1; }
            void *p = malloc(s->e[i].data.n ? s->e[i].data.n : 1);
            if (!p) { return -1; }
            memcpy(p, s->e[i].data.b, s->e[i].data.n);
            *out = p; *size = s->e[i].data.n; return 0;
        }
    }
    return -1;
}
/* Minimal single-'*' glob match (enough for "proto\\NNNNNN - *.pro"). */
static int glob1(const char *pat, const char *str)
{
    const char *star = strchr(pat, '*');
    if (!star) { return strcmp(pat, str) == 0; }
    size_t pre = (size_t)(star - pat);
    size_t slen = strlen(str), suf = strlen(star + 1);
    if (slen < pre + suf) { return 0; }
    if (strncmp(pat, str, pre) != 0) { return 0; }
    return strcmp(star + 1, str + slen - suf) == 0;
}
static int mem_resolve(void *ctx, const char *glob, char *out, size_t outlen)
{
    mem_src *s = (mem_src *)ctx;
    if (s->fail_resolve_index) { return -1; }
    for (size_t i = 0; i < s->n; i++) {
        if (glob1(glob, s->e[i].path)) { snprintf(out, outlen, "%s", s->e[i].path); return 0; }
    }
    return 1;
}
static void mem_free(mem_src *s) { for (size_t i = 0; i < s->n; i++) { free(s->e[i].data.b); } }

/* ------------------------------------------------------------ the tests --- */

/* Inline override wins; unset field inherits the proto; a bit neither sets is
 * ABSENT; the proto is loaded exactly once (hit on re-resolve). */
static void t_inherit(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(0xAAAA, 0x1122334455667788LL));
    buf ib = make_instance(1, 100, 0x1234);

    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    EXPECT(r != NULL);

    arc_obj obj;
    EXPECT(parse_obj(&ib, &obj) == ARC_FMT_OK);
    EXPECT(!obj.is_prototype && obj.proto_id.oid_type == 1);

    arc_resolved_field f;
    /* bit 0: overridden inline -> the object's value, not the proto's. */
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 0, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_INLINE && f.prop.v.i32 == 0x1234 && f.base == ib.b);

    /* bit 1: not inline -> inherited from proto #100. */
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 1, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_INHERITED && f.prop.present &&
           f.prop.v.i64 == 0x1122334455667788LL && f.base != NULL);
    EXPECT(arc_proto_registry_loaded(r) == 1);

    /* bit 48: neither object nor proto defines it (unwritten bit) -> absent, no guess. */
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 48, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_ABSENT);

    /* Re-resolving bit 1 is a cache hit (still one load). */
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 1, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_INHERITED && arc_proto_registry_loaded(r) == 1);

    arc_proto_registry_free(r);
    mem_free(&src);
    free(ib.b);
}

/* A referenced prototype that is absent -> DEFINED ARC_FMT_ENOENT; the miss is
 * cached (one miss, not retried per field). */
static void t_missing_proto(void)
{
    mem_src src = {0};   /* no proto files at all */
    buf ib = make_instance(1, 777, 0x1234);

    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    arc_obj obj;
    EXPECT(parse_obj(&ib, &obj) == ARC_FMT_OK);

    arc_resolved_field f;
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 1, &f) == ARC_FMT_ENOENT);
    EXPECT(f.source == ARC_FIELD_PROTO_MISSING);
    /* bit 0 is still available inline despite the missing proto. */
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 0, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_INLINE);

    /* Direct get is ENOENT and cached. */
    const arc_pro *p = (const arc_pro *)1;
    EXPECT(arc_proto_registry_get(r, 777, &p) == ARC_FMT_ENOENT && p == NULL);
    EXPECT(arc_proto_registry_get(r, 777, &p) == ARC_FMT_ENOENT);
    EXPECT(arc_proto_registry_miss_count(r) == 1 && arc_proto_registry_loaded(r) == 0);

    arc_proto_registry_free(r);
    mem_free(&src);
    free(ib.b);
}

/* A GUID (non-number) proto reference has no number->path mapping -> defined
 * miss. A NULL reference and a prototype object never inherit (ABSENT). */
static void t_nonnumber_and_null(void)
{
    mem_src src = {0};
    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    arc_resolved_field f;

    buf guid = make_instance(2, 0, 0x1234);   /* oidType 2 = GUID */
    arc_obj og; EXPECT(parse_obj(&guid, &og) == ARC_FMT_OK);
    EXPECT(arc_proto_resolve_field(r, &og, guid.b, guid.n, 1, &f) == ARC_FMT_ENOENT);
    EXPECT(f.source == ARC_FIELD_PROTO_MISSING);

    buf nul = make_instance(0, 0, 0x1234);     /* oidType 0 = NULL (no proto) */
    arc_obj on; EXPECT(parse_obj(&nul, &on) == ARC_FMT_OK);
    EXPECT(arc_proto_resolve_field(r, &on, nul.b, nul.n, 1, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_ABSENT);

    buf proto = make_proto(0xAAAA, 7);          /* a prototype object (oidType -1) */
    arc_obj op; EXPECT(parse_obj(&proto, &op) == ARC_FMT_OK && op.is_prototype);
    EXPECT(arc_proto_resolve_field(r, &op, proto.b, proto.n, 4, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_ABSENT);       /* prototypes don't inherit */

    arc_proto_registry_free(r);
    free(guid.b); free(nul.b); free(proto.b);
}

/* A source without a resolve() callback cannot find protos by number -> every
 * such lookup is a defined miss (never a crash). */
static void t_no_resolver(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(1, 2));
    arc_map_source ms = { &src, mem_read, NULL, NULL, NULL };   /* no resolve */
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    const arc_pro *p = NULL;
    EXPECT(arc_proto_registry_get(r, 100, &p) == ARC_FMT_ENOENT && p == NULL);
    arc_proto_registry_free(r);
    mem_free(&src);
}

/* Many distinct protos exercise the table's growth + rehash. */
static void t_registry_growth(void)
{
    mem_src src = {0};
    char path[600];
    for (int i = 0; i < 12; i++) {
        snprintf(path, sizeof path, "proto\\%06d - p.pro", i);
        mem_add(&src, path, make_proto(1000 + i, i));
    }
    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 12; i++) {
            const arc_pro *p = NULL;
            EXPECT(arc_proto_registry_get(r, i, &p) == ARC_FMT_OK && p != NULL);
        }
    }
    EXPECT(arc_proto_registry_loaded(r) == 12);   /* each loaded once across passes */
    arc_proto_registry_free(r);
    mem_free(&src);
}

/* The map loader exposes the same resolver over its own registry, fed by the
 * loader's source (part (c) wire-up): the wrapper resolves against that set. */
static void t_loader_wrapper(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(0xAAAA, 0x55LL));
    buf ib = make_instance(1, 100, 0x1234);

    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL);
    EXPECT(arc_map_loader_protos(m) != NULL);

    arc_obj obj;
    EXPECT(parse_obj(&ib, &obj) == ARC_FMT_OK);
    arc_resolved_field f;
    EXPECT(arc_map_resolve_object_field(m, &obj, ib.b, ib.n, 1, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_INHERITED && f.prop.v.i64 == 0x55LL);
    EXPECT(arc_map_resolve_object_field(m, &obj, ib.b, ib.n, 0, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_INLINE && f.prop.v.i32 == 0x1234);

    arc_map_loader_free(m);
    mem_free(&src);
    free(ib.b);
}

/* An early decode stop must never turn a later override into inheritance. */
static void t_partial_instance(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(99, 88));
    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    buf ib = make_instance(1, 100, 7);
    /* bit 1 is inline, but its Int64 payload is truncated. */
    ib.b[58] |= 2;
    bu8(&ib, 1);
    arc_obj obj;
    EXPECT(parse_obj(&ib, &obj) == ARC_FMT_ETRUNC);
    arc_resolved_field f;
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 1, &f) == ARC_FMT_ETRUNC);
    EXPECT(f.base == NULL && f.source != ARC_FIELD_INHERITED);
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 0, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_INLINE && f.prop.v.i32 == 7);
    /* Unknown bit 8 stops before an inline bit 48 string override. */
    ib.b[58] = 1;
    ib.b[59] = 1;
    ib.b[64] = 1;
    EXPECT(parse_obj_res(&ib, stop_bit8_resolver, &obj) == ARC_FMT_EUNKNOWN);
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 48, &f) == ARC_FMT_EUNKNOWN);
    EXPECT(f.base == NULL && f.source != ARC_FIELD_INHERITED);
    EXPECT(arc_proto_registry_loaded(r) == 0);
    arc_proto_registry_free(r);
    mem_free(&src);
    free(ib.b);
}

/* Malformed files are cached errors; only unknown-bit partials are usable. */
static void t_malformed_protos(void)
{
    for (int kind = 0; kind < 5; kind++) {
        mem_src src = {0};
        buf pb = make_proto(99, 88);
        int want;
        switch (kind) {
        case 0: pb.b[0] = 9; want = ARC_FMT_EMAGIC; break;
        case 1: pb.n--; want = ARC_FMT_ETRUNC; break;
        case 2: /* presence byte 2 gives invalid */
            pb.b[72] = 2;
            want = ARC_FMT_ERANGE; break;
        case 3: bu8(&pb, 0); want = ARC_FMT_ECODEC; break;
        default: pb.b[57] = 1; want = ARC_FMT_OK; break; /* unknown bit 8 */
        }
        mem_add(&src, "proto\\000100 - wall.pro", pb);
        arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
        arc_proto_registry *r = arc_proto_registry_new(ms, kind == 4 ? stop_bit8_resolver : NULL, NULL);
        const arc_pro *p = NULL;
        EXPECT(arc_proto_registry_get(r, 100, &p) == want);
        EXPECT((p != NULL) == (want == ARC_FMT_OK));
        /* Remove the source match: a second lookup must use the cached result. */
        src.e[0].path[0] = 0;
        EXPECT(arc_proto_registry_get(r, 100, &p) == want);
        buf ib = make_instance(1, 100, 7);
        arc_obj obj;
        EXPECT(parse_obj(&ib, &obj) == ARC_FMT_OK);
        arc_resolved_field f;
        EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 1, &f) == want);
        if (want == ARC_FMT_OK) {
            EXPECT(p && arc_pro_result(p) == ARC_PRO_UNKNOWN_BIT);
            EXPECT(f.source == ARC_FIELD_INHERITED && f.prop.v.i64 == 88);
            EXPECT(arc_proto_registry_loaded(r) == 1);
        } else {
            EXPECT(f.base == NULL && arc_proto_registry_loaded(r) == 0);
            EXPECT(arc_proto_registry_miss_count(r) == 1);
        }
        arc_proto_registry_free(r);
        mem_free(&src);
        free(ib.b);
    }
}

static void t_resolve_absent_presence_prop(void)
{
    /* A prototype property that is presence-prefixed with present==0 must resolve
     * to ARC_FIELD_ABSENT, not INHERITED (B-094 fix1, D-102). */
    mem_src src = {0};
    buf pb = {0};
    bi32(&pb, 0x00000077);
    put_objectid(&pb, -1, 0);       /* BLOCKED => prototype */
    put_objectid(&pb, 2, 0);        /* objectId */
    bu32(&pb, 0);                   /* Wall */
    uint8_t bitmap[12] = {0};
    bput(&pb, bitmap, 12);
    bi32(&pb, 42);                  /* bit 0 Int32 */
    bu8(&pb, 0);                    /* bit 1 Int64 absent (present==0) */
    for (uint32_t b = 2; b <= 35; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(0, b);
        if (wt == ARC_PRO_WT_INT32 || wt == ARC_PRO_WT_FLOAT) { bu32(&pb, 0); }
        else { bu8(&pb, 0); }
    }
    for (uint32_t b = 64; b <= 68; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(0, b);
        if (wt == ARC_PRO_WT_INT32 || wt == ARC_PRO_WT_FLOAT) { bu32(&pb, 0); }
        else { bu8(&pb, 0); }
    }
    mem_add(&src, "proto\\000100 - wall.pro", pb);

    buf ib = make_instance(1, 100, 0x1234); /* overrides only bit 0 */
    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    EXPECT(r != NULL);

    arc_obj obj;
    EXPECT(parse_obj(&ib, &obj) == ARC_FMT_OK);

    arc_resolved_field f;
    /* bit 1 is absent in prototype (present==0) -> ARC_FIELD_ABSENT */
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 1, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_ABSENT);

    /* bit 34 is also absent in prototype (SAR present==0) -> ARC_FIELD_ABSENT */
    EXPECT(arc_proto_resolve_field(r, &obj, ib.b, ib.n, 34, &f) == ARC_FMT_OK);
    EXPECT(f.source == ARC_FIELD_ABSENT);

    arc_proto_registry_free(r);
    mem_free(&src);
    free(ib.b);
}

static void t_cache_stats(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(0xAAAA, 0x1122334455667788LL));
    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    EXPECT(r != NULL);

    arc_proto_stats ps;
    arc_proto_registry_stats(r, &ps);
    EXPECT(ps.cache_hits == 0 && ps.cache_misses == 0);
    EXPECT(ps.loaded == 0 && ps.cached_misses == 0);

    const arc_pro *p = NULL;
    /* First request: cache miss -> load */
    EXPECT(arc_proto_registry_get(r, 100, &p) == ARC_FMT_OK);
    arc_proto_registry_stats(r, &ps);
    EXPECT(ps.cache_hits == 0 && ps.cache_misses == 1);
    EXPECT(ps.loaded == 1 && ps.cached_misses == 0);

    /* Second request: cache hit */
    EXPECT(arc_proto_registry_get(r, 100, &p) == ARC_FMT_OK);
    arc_proto_registry_stats(r, &ps);
    EXPECT(ps.cache_hits == 1 && ps.cache_misses == 1);
    EXPECT(arc_proto_registry_cache_hits(r) == 1);
    EXPECT(arc_proto_registry_cache_misses(r) == 1);

    /* Negative request: cache miss -> cached miss */
    EXPECT(arc_proto_registry_get(r, 999, &p) == ARC_FMT_ENOENT);
    arc_proto_registry_stats(r, &ps);
    EXPECT(ps.cache_hits == 1 && ps.cache_misses == 2);
    EXPECT(ps.loaded == 1 && ps.cached_misses == 1);

    /* Repeat negative request: cache hit on negative entry */
    EXPECT(arc_proto_registry_get(r, 999, &p) == ARC_FMT_ENOENT);
    arc_proto_registry_stats(r, &ps);
    EXPECT(ps.cache_hits == 2 && ps.cache_misses == 2);

    arc_proto_registry_free(r);
    mem_free(&src);
}

static void t_read_fail_and_recovery(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(0xAAAA, 0x55LL));
    src.e[0].fail_read = 1;

    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    EXPECT(r != NULL);

    const arc_pro *p = NULL;
    /* First lookup fails on read -> ARC_FMT_EIO, NOT cached as SLOT_MISS */
    EXPECT(arc_proto_registry_get(r, 100, &p) == ARC_FMT_EIO);
    EXPECT(p == NULL);
    EXPECT(arc_proto_registry_loaded(r) == 0);
    EXPECT(arc_proto_registry_miss_count(r) == 0);

    /* Read recovers: second lookup succeeds */
    src.e[0].fail_read = 0;
    EXPECT(arc_proto_registry_get(r, 100, &p) == ARC_FMT_OK);
    EXPECT(p != NULL);
    EXPECT(arc_proto_registry_loaded(r) == 1);
    EXPECT(arc_proto_registry_miss_count(r) == 0);

    /* Third lookup is a cache hit */
    const arc_pro *p2 = NULL;
    EXPECT(arc_proto_registry_get(r, 100, &p2) == ARC_FMT_OK);
    EXPECT(p2 == p);

    arc_proto_registry_free(r);
    mem_free(&src);
}

static void t_resolve_index_failure(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(0xAAAA, 0x55LL));
    src.fail_resolve_index = 1;

    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    EXPECT(r != NULL);

    const arc_pro *p = NULL;
    /* Index failure (-1) -> ARC_FMT_EIO, NOT cached as SLOT_MISS */
    EXPECT(arc_proto_registry_get(r, 100, &p) == ARC_FMT_EIO);
    EXPECT(p == NULL);
    EXPECT(arc_proto_registry_loaded(r) == 0);
    EXPECT(arc_proto_registry_miss_count(r) == 0);

    /* Index recovers: second lookup succeeds */
    src.fail_resolve_index = 0;
    EXPECT(arc_proto_registry_get(r, 100, &p) == ARC_FMT_OK);
    EXPECT(p != NULL);
    EXPECT(arc_proto_registry_loaded(r) == 1);
    EXPECT(arc_proto_registry_miss_count(r) == 0);

    arc_proto_registry_free(r);
    mem_free(&src);
}

static void t_propagate_eio(void)
{
    mem_src src = {0};
    mem_add(&src, "proto\\000100 - wall.pro", make_proto(0xAAAA, 0x55LL));
    src.e[0].fail_read = 1;

    buf ib = make_instance(1, 100, 0x1234);
    arc_obj obj;
    EXPECT(parse_obj(&ib, &obj) == ARC_FMT_OK);

    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    EXPECT(r != NULL);

    arc_resolved_field f;
    memset(&f, 0, sizeof f);
    /* Field resolution for unset bit 1 must propagate ARC_FMT_EIO (NOT PROTO_MISSING) */
    int rc = arc_proto_resolve_field(r, &obj, ib.b, ib.n, 1, &f);
    EXPECT(rc == ARC_FMT_EIO);
    EXPECT(f.source != ARC_FIELD_PROTO_MISSING);

    /* Loader wrapper also propagates ARC_FMT_EIO */
    arc_map_loader *m = arc_map_loader_new(ms, 0);
    EXPECT(m != NULL);
    memset(&f, 0, sizeof f);
    int rc_loader = arc_map_resolve_object_field(m, &obj, ib.b, ib.n, 1, &f);
    EXPECT(rc_loader == ARC_FMT_EIO);
    EXPECT(f.source != ARC_FIELD_PROTO_MISSING);

    arc_map_loader_free(m);
    arc_proto_registry_free(r);
    mem_free(&src);
    free(ib.b);
}

static void put_sar_i32_2(buf *x, int32_t v0, int32_t v1)
{
    bu8(x, 1);       /* presence = 1 */
    bi32(x, 4);      /* elem size = 4 */
    bi32(x, 2);      /* count = 2 */
    bi32(x, 0);      /* bitsetId */
    bi32(x, v0);
    bi32(x, v1);
    bi32(x, 1);      /* bitsetCnt = 1 */
    bu32(x, 3u);     /* both slots set */
}

/* Build a dense prototype for weapon (5), container (2), or NPC (16). */
static buf make_dense_proto_type(uint32_t obj_type, int32_t desc_id,
                                 int32_t weight, int32_t worth,
                                 int32_t inv_src, int32_t price_mult)
{
    buf x = {0};
    unsigned bmlen = arc_obj_bitmap_len(obj_type);
    bi32(&x, 0x00000077);
    put_objectid(&x, -1, 0);
    put_objectid(&x, 2, 0);
    bu32(&x, obj_type);
    bzeros(&x, bmlen);

    for (uint32_t b = 0; b <= 35; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(obj_type, b);
        if (wt == ARC_PRO_WT_INT32 || wt == ARC_PRO_WT_FLOAT) {
            bi32(&x, (b == 22u) ? desc_id : 0);
        } else {
            bu8(&x, 0);
        }
    }
    uint32_t end_bit = (obj_type == 5) ? 122u : (obj_type == 16) ? 152u : 74u;
    for (uint32_t b = 64; b <= end_bit; b++) {
        arc_pro_wire_type wt = arc_pro_dense_wire(obj_type, b);
        if (wt == ARC_PRO_WT_UNKNOWN) { continue; }
        if (obj_type == 5 && b == 100u) {
            put_sar_i32_2(&x, 2, 1);
        } else if (obj_type == 5 && b == 101u) {
            put_sar_i32_2(&x, 9, 5);
        } else if (wt == ARC_PRO_WT_INT32 || wt == ARC_PRO_WT_FLOAT) {
            int32_t v = 0;
            if (obj_type == 2 && b == 69u) { v = inv_src; }
            if (obj_type == 5 && b == 66u) { v = weight; }
            if (obj_type == 5 && b == 68u) { v = worth; }
            if (obj_type == 5 && b == 103u) { v = 8; }
            if (obj_type == 16 && b == 140u) { v = inv_src; }
            if (obj_type == 16 && b == 141u) { v = price_mult; }
            bi32(&x, v);
        } else {
            bu8(&x, 0);
        }
    }
    return x;
}

static buf make_sparse_inst(uint32_t obj_type, int32_t proto_num,
                            uint32_t bit_override, int32_t val_override)
{
    buf x = {0};
    unsigned bmlen = arc_obj_bitmap_len(obj_type);
    bi32(&x, 0x00000077);
    put_objectid(&x, 1, proto_num);
    put_objectid(&x, 2, 0);
    bu32(&x, obj_type);
    bi16(&x, 0);
    uint8_t bm[20] = {0};
    bm[bit_override / 8u] |= (uint8_t)(1u << (bit_override % 8u));
    bput(&x, bm, bmlen);
    bi32(&x, val_override);
    return x;
}

static void t_gameplay_fields(void)
{
    /* 1. Inline INT32 lookup without registry MUST work even if present == 0 */
    mem_src src = {0};
    buf wp = make_dense_proto_type(5, 6033, 80, 140, 0, 0);
    buf cp = make_dense_proto_type(2, 3024, 0, 0, 7, 0);
    buf np = make_dense_proto_type(16, 17067, 0, 0, 14, 125);
    mem_add(&src, "proto\\006053 - weapon.pro", wp);
    mem_add(&src, "proto\\003044 - container.pro", cp);
    mem_add(&src, "proto\\017087 - npc.pro", np);

    arc_pro *parsed_wp = NULL;
    EXPECT(arc_pro_parse(wp.b, wp.n, NULL, NULL, &parsed_wp) == ARC_FMT_OK && parsed_wp);
    /* Verify resolve_gameplay_fields with NULL registry when pro leaves present=0 on INT32 */
    arc_map_gameplay_fields gp;
    size_t wlen = 0; const uint8_t *wbase = arc_pro_bytes(parsed_wp, &wlen);
    EXPECT(arc_map_resolve_gameplay_fields(NULL, arc_pro_obj(parsed_wp), wbase, wlen, &gp) == ARC_FMT_OK);
    EXPECT(gp.description_id == 6033);
    EXPECT(gp.item_weight == 80 && gp.has_weight);
    EXPECT(gp.item_worth == 140 && gp.has_worth);
    EXPECT(gp.has_weapon_stats && gp.weapon_dmg_min == 2 && gp.weapon_dmg_max == 9);
    EXPECT(gp.weapon_fatigue_min == 1 && gp.weapon_fatigue_max == 5 && gp.weapon_speed == 8);
    arc_pro_free(parsed_wp);

    arc_map_source ms = { &src, mem_read, mem_resolve, NULL, NULL };
    arc_proto_registry *r = arc_proto_registry_new(ms, NULL, NULL);
    EXPECT(r != NULL);

    /* 2. Direct proto lookup via registry */
    EXPECT(arc_map_resolve_pro_gameplay(r, 6053, &gp) == ARC_FMT_OK);
    EXPECT(gp.item_worth == 140 && gp.weapon_dmg_max == 9);

    /* 3. Instance inheriting worth & weapon SARs while overriding weight inline */
    buf w_inst = make_sparse_inst(5, 6053, 66u, 55);
    arc_obj wo;
    EXPECT(parse_obj(&w_inst, &wo) == ARC_FMT_OK);
    EXPECT(arc_map_resolve_gameplay_fields(r, &wo, w_inst.b, w_inst.n, &gp) == ARC_FMT_OK);
    EXPECT(gp.item_weight == 55 && gp.item_worth == 140 && gp.description_id == 6033);
    EXPECT(gp.weapon_dmg_min == 2 && gp.weapon_dmg_max == 9);

    /* 4. Container instance inheriting inven_source = 7 */
    buf c_inst = make_sparse_inst(2, 3044, 65u, 45);
    arc_obj co;
    EXPECT(parse_obj(&c_inst, &co) == ARC_FMT_OK);
    EXPECT(arc_map_resolve_gameplay_fields(r, &co, c_inst.b, c_inst.n, &gp) == ARC_FMT_OK);
    EXPECT(gp.has_inven_source && gp.inven_source == 7 && gp.lock_difficulty == 45);

    /* 5. NPC instance inheriting inven_source = 14 and price mult = 125 */
    buf n_inst = make_sparse_inst(16, 17087, 22u, 30600);
    arc_obj no;
    EXPECT(parse_obj(&n_inst, &no) == ARC_FMT_OK);
    EXPECT(arc_map_resolve_gameplay_fields(r, &no, n_inst.b, n_inst.n, &gp) == ARC_FMT_OK);
    EXPECT(gp.has_inven_source && gp.inven_source == 14 && gp.retail_price_mult == 125);
    EXPECT(gp.description_id == 30600);

    free(w_inst.b); free(c_inst.b); free(n_inst.b);
    arc_proto_registry_free(r);
    mem_free(&src);
}

int main(void)
{
    t_cache_stats();
    t_malformed_protos();
    t_partial_instance();
    t_inherit();
    t_resolve_absent_presence_prop();
    t_missing_proto();
    t_nonnumber_and_null();
    t_no_resolver();
    t_registry_growth();
    t_loader_wrapper();
    t_read_fail_and_recovery();
    t_resolve_index_failure();
    t_propagate_eio();
    t_gameplay_fields();
    if (fails) { printf("test_proto: %d FAILED\n", fails); return 1; }
    printf("test_proto: OK\n");
    return 0;
}
