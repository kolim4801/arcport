/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Resident prototype registry + MOB/SEC-object prototype inheritance resolver
 * (B-064 part (c), SA-05 §6 / SA-04 §7).
 *
 * A MOB/SEC instance object stores only the fields that DIFFER from its
 * prototype; every unset field bit inherits the prototype's value
 * (fmt-mob-sec.md §6). Realising a full object therefore needs the referenced
 * `.pro` loaded. This registry:
 *
 *   - loads a `.pro` LAZILY on first reference, by the prototype NUMBER an object
 *     carries (protoId, oidType==1 "A"), through the map loader's arc_map_source
 *     (same VFS/in-memory bridge the sector loader uses): resolve the glob
 *     `proto\%06d - *.pro` -> read -> arc_pro_parse, then cache the parsed proto
 *     (and cache misses too, so a missing/garbled proto is not retried per
 *     object);
 *   - exposes a resolved-field accessor that returns a field's value from the
 *     object when its bit is set inline, else from the prototype.
 *
 * Discipline (matches the readers): a MISSING prototype is a DEFINED error
 * (ARC_FMT_ENOENT + ARC_FIELD_PROTO_MISSING), never a crash. UNKNOWN field bits
 * stay reported exactly as the PRO/object codec reports them today — a proto
 * whose decode stopped on an unknown bit (B-082 / P1) is kept and used for the
 * fields it DID decode; bits neither side decoded resolve to ABSENT. Nothing is
 * guessed (B-082 is the spec-side resolver gap, left open).
 *
 * This is NOT a per-frame hot path: resolution happens at object-decode time
 * (off the arc_map_tile/blocked/walkable scan), so the small per-proto heap the
 * cache uses is fine. The registry lives in arcmap (not the arcport game binary,
 * D-033). */
#ifndef ARCPORT_MAP_PROTO_H
#define ARCPORT_MAP_PROTO_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/object.h"   /* arc_obj, arc_pro_prop */
#include "fmt/pro.h"      /* arc_pro, arc_pro_wire_resolver */
#include "map/mapsource.h"

typedef struct arc_proto_registry arc_proto_registry;

/* Create a registry reading prototypes through `src` (the same source the map
 * loader uses). `resolver`/`user` are the wire-type resolver passed to
 * arc_pro_parse (NULL => arc_pro_default_wire, matching the sector reader).
 * Returns NULL on allocation failure. */
arc_proto_registry *arc_proto_registry_new(arc_map_source src,
                                           arc_pro_wire_resolver resolver,
                                           void *user);
void                arc_proto_registry_free(arc_proto_registry *r);

/* Load (and cache) the prototype numbered `number`. On success returns
 * ARC_FMT_OK and sets *out to a BORROWED arc_pro owned by the registry (valid
 * until arc_proto_registry_free). The proto may be PARTIAL — its decode stopped
 * on an unknown bit (B-082 / P1), reported exactly as the PRO reader reports it;
 * its decoded fields are still usable for inheritance. Returns:
 *   ARC_FMT_ENOENT  — the `.pro` cannot be located or read (missing prototype,
 *                     a DEFINED error; the miss is cached, not retried);
 *   Other parser errors — malformed prototype (cached, never exposed as loaded);
 *   ARC_FMT_ENOMEM  — allocation failed (not cached);
 *   ARC_FMT_EINVAL  — bad argument / negative proto number. */
int arc_proto_registry_get(arc_proto_registry *r, int32_t number,
                           const arc_pro **out);

/* How a resolved field was sourced. */
typedef enum {
    ARC_FIELD_ABSENT = 0,     /* neither the object nor an existing proto sets it */
    ARC_FIELD_INLINE,         /* the object overrides it (bit set inline)         */
    ARC_FIELD_INHERITED,      /* inherited from the referenced prototype          */
    ARC_FIELD_PROTO_MISSING,  /* the object's proto ref could not be resolved     */
} arc_field_source;

typedef struct {
    arc_field_source source;
    arc_pro_prop     prop;       /* the resolved property (INLINE / INHERITED)    */
    const uint8_t   *base;       /* buffer prop.off/len index into (INLINE/INHER) */
    size_t           base_len;
} arc_resolved_field;

/* Resolve one field `bit` of the decoded object `obj` against the prototype set.
 * `obj_base`/`obj_len` are the buffer obj->props offsets index into (i.e.
 * arc_sec_bytes() for a SEC object, arc_mob_bytes() for a .mob). Rules
 * (fmt-mob-sec.md §6): a bit set inline resolves INLINE from the object; an
 * unset bit is taken from the referenced prototype (INHERITED); a prototype
 * object (is_prototype) and a NULL proto reference never inherit (ABSENT).
 *
 * Writes *out and returns:
 *   ARC_FMT_OK      — resolved INLINE / INHERITED, or genuinely ABSENT (neither
 *                     the object nor the loaded proto defines the bit);
 *   ARC_FMT_ENOENT  — the object references a prototype that could not be loaded,
 *                     OR references one by a non-number id (GUID/packed) we have
 *                     no mapping for: out->source = ARC_FIELD_PROTO_MISSING. This
 *                     is a DEFINED result, NOT a crash;
 *   Other ARC_FMT_* — object decode error if the field was not decoded inline,
 *                     or a registry error. Partial instances never inherit. */
int arc_proto_resolve_field(arc_proto_registry *r, const arc_obj *obj,
                            const uint8_t *obj_base, size_t obj_len,
                            uint32_t bit, arc_resolved_field *out);

/* Observability (tests / census). */
size_t arc_proto_registry_loaded(const arc_proto_registry *r);  /* protos parsed */
size_t arc_proto_registry_miss_count(const arc_proto_registry *r); /* cached misses */

/* Cache hit/miss and resident counts (B-096, D-107). */
typedef struct {
    size_t cache_hits;
    size_t cache_misses;
    size_t loaded;
    size_t cached_misses;
} arc_proto_stats;

void   arc_proto_registry_stats(const arc_proto_registry *r, arc_proto_stats *out);
size_t arc_proto_registry_cache_hits(const arc_proto_registry *r);
size_t arc_proto_registry_cache_misses(const arc_proto_registry *r);

#endif /* ARCPORT_MAP_PROTO_H */
