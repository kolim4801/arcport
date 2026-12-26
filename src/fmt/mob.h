/* SPDX-License-Identifier: GPL-3.0-or-later */
/* MOB instance-object reader (SA-05 §6, docs/spec/fmt-mob-sec.md), B-011.
 *
 * A `.mob` is ONE serialised game object, instance variant: the exact SA-04
 * object body (object.c, the shared codec), differing from a `.pro` only in that
 * protoId.oidType != -1 and propCollectionItems is present (SA-05 §0/§6). This
 * reader owns a copy of the source bytes (so property spans survive the caller
 * freeing its buffer), runs the shared codec, and requires the whole stream to
 * be consumed. Prototype inheritance (unset field bits take the proto value) is
 * the object layer's job (SA-15/16); a bare MOB yields the overridden fields +
 * the proto reference, which is what the SA-05 §11 census needs.
 *
 * Integer-only, bounds-checked, error codes not aborts (shared ARC_FMT_E*). */
#ifndef ARCPORT_FMT_MOB_H
#define ARCPORT_FMT_MOB_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/object.h"

typedef struct arc_mob arc_mob;

/* Parse `buf`/`len` into a new arc_mob (caller frees with arc_mob_free).
 * `resolver` may be NULL (arc_pro_default_wire). Returns ARC_FMT_OK iff the
 * object decoded cleanly AND consumed the whole file; otherwise a negative
 * ARC_FMT_E* code. In all non-EINVAL/ENOMEM cases a valid arc_mob is still
 * produced via *out so the caller can census the partial result. */
int  arc_mob_parse(const uint8_t *buf, size_t len,
                   arc_pro_wire_resolver resolver, void *user, arc_mob **out);
void arc_mob_free(arc_mob *m);

/* The decoded object (header + property list); never NULL for a non-NULL m.
 * Offsets in obj->props are into the owned copy (arc_mob_bytes). */
const arc_obj *arc_mob_object(const arc_mob *m);

/* True when the file was a valid instance object fully consumed. */
int arc_mob_ok(const arc_mob *m);
/* Trailing bytes after the object (SA-05 §6 expects 0 for a plain .mob). */
size_t arc_mob_trailing(const arc_mob *m);

/* The owned copy of the input (length = total). */
const uint8_t *arc_mob_bytes(const arc_mob *m, size_t *len_out);

#endif /* ARCPORT_FMT_MOB_H */
