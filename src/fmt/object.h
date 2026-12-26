/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-04 game-object body codec — the ONE object codec shared by the three
 * containers (SA-05 §0 "one object codec, three containers"):
 *   - PRO (fmt-pro.md): a prototype  (protoId.oidType == -1, no propCollection)
 *   - MOB (fmt-mob-sec.md §6): one instance object
 *   - SEC object list (fmt-mob-sec.md §5): many instance objects
 *
 * arc_obj_parse() decodes one GameObjectHeader + bit-ordered property body from
 * `base[off .. len)` WITHOUT owning or copying memory: property spans are
 * recorded as absolute offsets into `base`, so the caller (which owns the
 * buffer) can read them back. It never allocates, never reads outside the
 * [off,len) window, and reports an outcome instead of aborting on malformed
 * input (same discipline as pro.c). Unlike the PRO wrapper it does NOT flag
 * trailing bytes — an object inside a .sec is expected to be followed by more
 * bytes; "stream fully consumed?" is the caller's decision (pro.c / mob.c).
 *
 * The wire-type resolver and the property/ObjectID/wire-type types live in
 * pro.h (unchanged public surface); this header only adds the zero-copy,
 * offset-indexed object view the MOB/SEC readers need. */
#ifndef ARCPORT_FMT_OBJECT_H
#define ARCPORT_FMT_OBJECT_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/pro.h"   /* arc_pro_wire_type/_prop/_objectid/_outcome/_resolver + maxima */

/* GameObjectHeader version words. The accepted SET differs PER CONTAINER, so it
 * is a parameter of arc_obj_parse() (a list of allowed words), not one global
 * rule. The full 4-byte little-endian value is always validated against the set
 * and anything else is rejected — never classify from the first byte (SA-04
 * §2/P4):
 *   - MOB / SEC instance objects accept BOTH 0x00000008 and 0x00000077
 *     (fmt-mob-sec.md §6/§13, impl B-075). The B-061 real-install census found
 *     ~95% of SEC objects and every `.mob` are 0x77, so a 0x08-only policy
 *     rejected almost all of them as bad_header; the reader now accepts the 0x77
 *     word exactly as PRO does, mirroring the PRO fix (D-057).
 *   - PRO prototypes accept 0x00000077 only (fmt-pro.md §2, D-056/D-057/B-067):
 *     the real-install histogram is 0x77 for every proto; no other value validates.
 * D-056 revised the PRO version; B-075 extends the MOB/SEC set to include 0x77. */
#define ARC_OBJ_VERSION_RETAIL 0x00000008   /* MOB/SEC instance object (SA-05 §6)   */
#define ARC_OBJ_VERSION_PRO    0x00000077   /* PRO prototype; also a MOB/SEC word   */

/* One decoded game object (header + property list), referencing `base`. */
typedef struct {
    int32_t           version;
    arc_pro_objectid  proto_id, object_id;
    uint32_t          object_type;
    int               type_valid;               /* non-zero if object_type was read */
    int               is_prototype;             /* protoId.oidType == -1            */
    int16_t           prop_collection_items;    /* present only when !is_prototype  */
    unsigned          bitmap_len;               /* 12/16/20 by type (SA-04 §2.3)    */
    uint8_t           bitmap[20];               /* raw bitmap copy                  */
    int               bitmap_valid;             /* non-zero if bitmap fully read    */
    arc_pro_outcome   outcome;
    uint32_t          stopped_bit;              /* valid on UNKNOWN_BIT / mid-field */
    arc_pro_wire_type stopped_wire_type;        /* wire type at stopped_bit         */
    int32_t           last_decoded_bit;         /* -1 if none decoded; last ok bit  */
    size_t            start;                    /* offset of the version word       */
    size_t            end;                      /* one past the last byte consumed  */
    arc_pro_prop      props[ARC_PRO_MAX_PROPS];
    size_t            prop_count;
} arc_obj;

/* Canonical wire-type name (e.g. "i32", "script[]", "string"). */
const char *arc_pro_wire_type_name(arc_pro_wire_type w);

/* Parse one object from base[off..len). Fills *obj (offsets absolute into base).
 * `accept`/`n_accept` are the container's allowed header version word(s): SEC/MOB
 * pass {ARC_OBJ_VERSION_RETAIL, ARC_OBJ_VERSION_PRO} (B-075), PRO passes
 * {ARC_OBJ_VERSION_PRO}. The full 4-byte little-endian version is validated
 * against that set; a header carrying any other value yields ARC_PRO_BAD_HEADER
 * with obj->version set to the bytes read, so a caller can still tell an
 * out-of-set version from garbage (SEC scan, §11 check 8). Returns the ARC_FMT_*
 * code mapped from obj->outcome; obj->outcome is ARC_PRO_OK when the header and
 * every set bit were read (trailing bytes are NOT an error here). `resolver` may
 * be NULL to use arc_pro_default_wire. */
int arc_obj_parse(const uint8_t *base, size_t len, size_t off,
                  const uint32_t *accept, size_t n_accept,
                  arc_pro_wire_resolver resolver, void *user, arc_obj *obj);

/* Does base[off..] begin a plausible object header? (an accepted version word —
 * 0x08 or 0x77, B-075 — and an in-range objectType at off+52). Used by the SEC
 * object-list resync over inter-record padding (SA-05 §5 / spike MS-OBJPAD). */
int arc_obj_looks_like_header(const uint8_t *base, size_t len, size_t off);

/* Map an arc_pro_outcome to its public ARC_FMT_* return code (shared by pro.c). */
int arc_obj_outcome_code(arc_pro_outcome o);

/* Return the underlying arc_obj from a parsed arc_pro (dense proto reader). */
const arc_obj *arc_pro_obj(const arc_pro *p);

/* Bitmap byte length for an objectType (12/16/20), 0 if out of range 0..17. */
unsigned arc_obj_bitmap_len(uint32_t object_type);

/* The referenced prototype NUMBER for an A-type ObjectID (oidType == 1): the
 * union's first int32 at raw+0x08 (SA-04 §2.1, little-endian). Returns 1 and
 * writes *out for an A-type reference; returns 0 (leaving *out) for any other
 * oidType (NULL/GUID/packed/BLOCKED-prototype) — those cannot be resolved by
 * proto number. Used by the proto registry (B-064(c)). */
int arc_pro_objectid_proto_number(const arc_pro_objectid *id, int32_t *out);

#endif /* ARCPORT_FMT_OBJECT_H */
