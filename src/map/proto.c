/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Resident prototype registry + MOB/SEC prototype-inheritance resolver.
 * See proto.h and docs/spec/fmt-mob-sec.md (§6), fmt-pro.md (§7). B-064(c). */
#include "map/proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"

/* One cached prototype slot in the open-addressing table. */
enum { SLOT_EMPTY = 0, SLOT_LOADED, SLOT_MISS };
typedef struct {
    int32_t  number;   /* key, valid when state != SLOT_EMPTY */
    int      error;    /* cached negative lookup / malformed-prototype code */
    uint8_t  state;
    arc_pro *pro;      /* owned; non-NULL only when SLOT_LOADED */
} proto_slot;

struct arc_proto_registry {
    arc_map_source        src;
    arc_pro_wire_resolver resolver;
    void                 *resolver_user;

    proto_slot *slots;
    size_t      cap;       /* power of two, 0 until first insert */
    size_t      occupied;  /* loaded + miss entries */
    size_t      loaded;    /* parsed protos */
    size_t      misses;    /* cached negative lookups */
    size_t      cache_hits;
    size_t      cache_misses;
};

arc_proto_registry *arc_proto_registry_new(arc_map_source src,
                                           arc_pro_wire_resolver resolver,
                                           void *user)
{
    if (!src.read) { return NULL; }
    arc_proto_registry *r = (arc_proto_registry *)calloc(1, sizeof *r);
    if (!r) { return NULL; }
    r->src = src;
    r->resolver = resolver;        /* NULL => arc_pro_default_wire in arc_pro_parse */
    r->resolver_user = user;
    return r;
}

void arc_proto_registry_free(arc_proto_registry *r)
{
    if (!r) { return; }
    for (size_t i = 0; i < r->cap; i++) {
        if (r->slots[i].state == SLOT_LOADED) { arc_pro_free(r->slots[i].pro); }
    }
    free(r->slots);
    free(r);
}

/* ---- open-addressing table (key = proto number) ---- */
static size_t mix(int32_t key, size_t cap)
{
    uint64_t h = (uint64_t)(uint32_t)key * 0x9E3779B97F4A7C15ull;
    return (size_t)(h >> 33) & (cap - 1);  /* cap is a power of two */
}

/* Find the slot for `number`: an existing entry or the empty slot it would take.
 * Returns NULL only when the table is absent (cap == 0). */
static proto_slot *find_slot(proto_slot *slots, size_t cap, int32_t number)
{
    if (cap == 0) { return NULL; }
    size_t i = mix(number, cap);
    for (size_t probe = 0; probe < cap; probe++) {
        proto_slot *s = &slots[i];
        if (s->state == SLOT_EMPTY || s->number == number) { return s; }
        i = (i + 1) & (cap - 1);
    }
    return NULL;  /* full (never happens: we grow below 0.75) */
}

static int grow(arc_proto_registry *r)
{
    size_t ncap = r->cap ? r->cap * 2 : 64;
    proto_slot *ns = (proto_slot *)calloc(ncap, sizeof *ns);
    if (!ns) { return ARC_FMT_ENOMEM; }
    for (size_t i = 0; i < r->cap; i++) {
        if (r->slots[i].state == SLOT_EMPTY) { continue; }
        proto_slot *d = find_slot(ns, ncap, r->slots[i].number);
        *d = r->slots[i];
    }
    free(r->slots);
    r->slots = ns;
    r->cap = ncap;
    return ARC_FMT_OK;
}

/* Load+parse proto `number` through the source and record it in `s`. */
static int load_into(arc_proto_registry *r, proto_slot *s, int32_t number)
{
    s->number = number;

    if (!r->src.resolve) {           /* no way to find a .pro by number */
        s->error = ARC_FMT_ENOENT;
        s->state = SLOT_MISS; r->misses++; r->occupied++;
        return ARC_FMT_ENOENT;
    }
    char glob[64];
    if (snprintf(glob, sizeof glob, "proto\\%06d - *.pro", (int)number) >= (int)sizeof glob) {
        s->error = ARC_FMT_ENOENT;
        s->state = SLOT_MISS; r->misses++; r->occupied++;
        return ARC_FMT_ENOENT;
    }
    char path[600];
    int res = r->src.resolve(r->src.ctx, glob, path, sizeof path);
    if (res < 0) {
        memset(s, 0, sizeof *s);
        return ARC_FMT_EIO;
    }
    if (res > 0) {
        s->error = ARC_FMT_ENOENT;
        s->state = SLOT_MISS; r->misses++; r->occupied++;
        return ARC_FMT_ENOENT;
    }

    void  *buf = NULL;
    size_t n = 0;
    if (r->src.read(r->src.ctx, path, &buf, &n) != 0 || !buf) {
        memset(s, 0, sizeof *s);
        return ARC_FMT_EIO;
    }

    arc_pro *p = NULL;
    int rc = arc_pro_parse((const uint8_t *)buf, n, r->resolver, r->resolver_user, &p);
    free(buf);

    /* Only the documented unknown-bit stop is a usable partial prototype.
     * All malformed inputs keep their parser error, including on cache hits. */
    if (!p || (rc != ARC_FMT_OK && rc != ARC_FMT_EUNKNOWN)) {
        arc_pro_free(p);
        if (rc == ARC_FMT_ENOMEM) { memset(s, 0, sizeof *s); return rc; }
        s->error = rc == ARC_FMT_OK ? ARC_FMT_ECODEC : rc;
        s->state = SLOT_MISS; r->misses++; r->occupied++;
        return s->error;
    }
    s->state = SLOT_LOADED;
    s->pro = p;
    r->loaded++;
    r->occupied++;
    return ARC_FMT_OK;
}

int arc_proto_registry_get(arc_proto_registry *r, int32_t number, const arc_pro **out)
{
    if (out) { *out = NULL; }
    if (!r || number < 0) { return ARC_FMT_EINVAL; }

    /* Grow before a possible insert so find_slot always has a home. */
    if ((r->occupied + 1) * 4 >= r->cap * 3) {
        int rc = grow(r);
        if (rc != ARC_FMT_OK) { return rc; }
    }
    proto_slot *s = find_slot(r->slots, r->cap, number);
    if (!s) { return ARC_FMT_ENOMEM; }  /* unreachable after grow */

    if (s->state == SLOT_LOADED) {
        r->cache_hits++;
        if (out) { *out = s->pro; }
        return ARC_FMT_OK;
    }
    if (s->state == SLOT_MISS) {
        r->cache_hits++;
        return s->error;
    }

    r->cache_misses++;
    int rc = load_into(r, s, number);
    if (rc == ARC_FMT_OK && out) { *out = s->pro; }
    return rc;
}

/* ---- field resolution ---- */
static const arc_pro_prop *obj_prop_for_bit(const arc_obj *o, uint32_t bit)
{
    for (size_t i = 0; i < o->prop_count; i++) {
        if (o->props[i].bit == bit) { return &o->props[i]; }
    }
    return NULL;
}

static const arc_pro_prop *pro_prop_for_bit(const arc_pro *p, uint32_t bit)
{
    size_t n = arc_pro_prop_count(p);
    for (size_t i = 0; i < n; i++) {
        const arc_pro_prop *pr = arc_pro_prop_at(p, i);
        if (pr && pr->bit == bit) { return pr; }
    }
    return NULL;
}

static int is_presence_prefixed(arc_pro_wire_type wt)
{
    switch (wt) {
    case ARC_PRO_WT_INT64:
    case ARC_PRO_WT_STRING:
    case ARC_PRO_WT_INT32_ARRAY:
    case ARC_PRO_WT_UINT32_ARRAY:
    case ARC_PRO_WT_INT64_ARRAY:
    case ARC_PRO_WT_HANDLE_ARRAY:
    case ARC_PRO_WT_SCRIPT_ARRAY:
    case ARC_PRO_WT_QUEST_ARRAY:
    case ARC_PRO_WT_HANDLE:
        return 1;
    default:
        return 0;
    }
}

int arc_proto_resolve_field(arc_proto_registry *r, const arc_obj *obj,
                            const uint8_t *obj_base, size_t obj_len,
                            uint32_t bit, arc_resolved_field *out)
{
    if (!r || !obj || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);

    /* (1) Overridden inline on the object itself. */
    const arc_pro_prop *ip = obj_prop_for_bit(obj, bit);
    if (ip) {
        out->source = ARC_FIELD_INLINE;
        out->prop = *ip;
        out->base = obj_base;
        out->base_len = obj_len;
        return ARC_FMT_OK;
    }

    /* Missing decoded properties do not prove an unset bitmap bit when the
     * instance decode stopped early. Keep decoded overrides usable, but never
     * substitute a prototype value for an override we could not decode. */
    if (obj->outcome != ARC_PRO_OK) { return arc_obj_outcome_code(obj->outcome); }

    /* (2) A prototype object has nothing to inherit from. */
    if (obj->is_prototype) { out->source = ARC_FIELD_ABSENT; return ARC_FMT_OK; }

    /* (3) Resolve the proto reference. Only an A-type (oidType==1) reference
     * carries a proto NUMBER we can resolve; oidType 0 (NULL) means no proto, and
     * GUID/packed references have no number->path mapping on this box (unverified)
     * so they are a DEFINED miss, not a guess. */
    if (obj->proto_id.oid_type == 0) { out->source = ARC_FIELD_ABSENT; return ARC_FMT_OK; }

    int32_t number = 0;
    if (!arc_pro_objectid_proto_number(&obj->proto_id, &number)) {
        out->source = ARC_FIELD_PROTO_MISSING;   /* non-number proto ref */
        return ARC_FMT_ENOENT;
    }

    const arc_pro *proto = NULL;
    int rc = arc_proto_registry_get(r, number, &proto);
    if (rc == ARC_FMT_ENOENT) { out->source = ARC_FIELD_PROTO_MISSING; return ARC_FMT_ENOENT; }
    if (rc != ARC_FMT_OK) { return rc; }  /* ENOMEM / EINVAL */

    /* (4) Inherit the field if the prototype defines it; otherwise genuinely
     * absent (the prototype's decode may have stopped before this bit — B-082 —
     * which we do NOT guess past). For dense prototypes, presence-prefixed
     * properties with present == 0 are absent, not inherited. */
    const arc_pro_prop *pp = pro_prop_for_bit(proto, bit);
    if (pp) {
        if (is_presence_prefixed(pp->type) && !pp->present) {
            out->source = ARC_FIELD_ABSENT;
            return ARC_FMT_OK;
        }
        size_t base_len = 0;
        const uint8_t *base = arc_pro_bytes(proto, &base_len);
        out->source = ARC_FIELD_INHERITED;
        out->prop = *pp;
        out->base = base;
        out->base_len = base_len;
        return ARC_FMT_OK;
    }
    out->source = ARC_FIELD_ABSENT;
    return ARC_FMT_OK;
}

size_t arc_proto_registry_loaded(const arc_proto_registry *r)     { return r ? r->loaded : 0; }
size_t arc_proto_registry_miss_count(const arc_proto_registry *r) { return r ? r->misses : 0; }

void arc_proto_registry_stats(const arc_proto_registry *r, arc_proto_stats *out)
{
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    if (!r) { return; }
    out->cache_hits = r->cache_hits;
    out->cache_misses = r->cache_misses;
    out->loaded = r->loaded;
    out->cached_misses = r->misses;
}

size_t arc_proto_registry_cache_hits(const arc_proto_registry *r)
{
    return r ? r->cache_hits : 0;
}

size_t arc_proto_registry_cache_misses(const arc_proto_registry *r)
{
    return r ? r->cache_misses : 0;
}
