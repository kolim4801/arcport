/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PRO object-prototype reader (SA-04, docs/spec/fmt-pro.md), B-009.
 *
 * Decodes one `.pro` prototype: a GameObjectHeader (version 0x00000077) + a
 * bit-ordered property list. For each bit set in the header bitmap, the field's
 * wire type is resolved from (objectType, bitIndex) and exactly that many bytes
 * are read, with strict bounds/overflow checks (SA-04 §3). arc_pro_parse() owns
 * a copy of the source bytes, so string/array spans stay valid after the caller
 * frees its buffer.
 *
 * Wire-type table (SA-04 §4, D-094): the full (objectType,bit) -> wireType
 * table from ArcNET (MIT, Bia10/ArcNET baa7cb5) is folded into the built-in
 * default resolver (arc_pro_default_wire): common-field bits 0..63 first,
 * then per-objectType (0..17) bits 64..159. A set bit with no known wire
 * type is the documented fail-safe: the reader STOPS there (outcome
 * ARC_PRO_UNKNOWN_BIT, recording the bit) rather than guessing a size
 * (SA-04 §4 / spike P1). Only what the table defines is decoded; everything
 * else is surfaced, not fabricated. */
#ifndef ARCPORT_FMT_PRO_H
#define ARCPORT_FMT_PRO_H

#include <stddef.h>
#include <stdint.h>

/* Wire types (SA-04 §3). UNKNOWN means "not in the table" -> stop (P1). */
typedef enum {
    ARC_PRO_WT_UNKNOWN = 0,
    ARC_PRO_WT_INT32,          /* 4 raw bytes                                 */
    ARC_PRO_WT_FLOAT,          /* 4 raw bytes                                 */
    ARC_PRO_WT_RGB24,          /* 3 raw bytes (B,G,R)                         */
    ARC_PRO_WT_OBJECTID,       /* 24-byte ObjectID, no presence prefix        */
    ARC_PRO_WT_INT64,          /* presence u8; if !=0 then 8 bytes            */
    ARC_PRO_WT_STRING,         /* presence u8; if !=0 then len i32 + len+1    */
    ARC_PRO_WT_INT32_ARRAY,    /* SAR block (§3.1)                            */
    ARC_PRO_WT_UINT32_ARRAY,   /* SAR block                                   */
    ARC_PRO_WT_INT64_ARRAY,    /* SAR block                                   */
    ARC_PRO_WT_HANDLE_ARRAY,   /* SAR block, element size must be 24          */
    ARC_PRO_WT_SCRIPT_ARRAY,   /* SAR block, element size must be 12          */
    ARC_PRO_WT_QUEST_ARRAY,    /* SAR block                                   */
    ARC_PRO_WT_HANDLE,         /* presence u8; if !=0 then 24-byte ObjectID   */
} arc_pro_wire_type;

/* Resolve a field's wire type. Return ARC_PRO_WT_UNKNOWN to stop the parse. */
typedef arc_pro_wire_type (*arc_pro_wire_resolver)(uint32_t object_type,
                                                   uint32_t bit, void *user);

/* Built-in default resolver (Common bits 0..63 + per-type 0..17, B-082/D-094). */
arc_pro_wire_type arc_pro_default_wire(uint32_t object_type, uint32_t bit,
                                       void *user);

/* Dense wire-type table for prototypes (§11.5, B-094/D-102).
 * Note: when a custom resolver is supplied to arc_pro_parse(), the resolver
 * overrides the class only for bits in the dense bit list (by design); bits
 * outside the dense list are not visited. */
arc_pro_wire_type arc_pro_dense_wire(uint32_t object_type, uint32_t bit);

/* ObjectID (24 bytes, SA-04 §2.1). Raw bytes preserved for byte-exact writes. */
typedef struct {
    int16_t oid_type;   /* -2 HANDLE, -1 BLOCKED(=prototype), 0 NULL, 1 A, 2 GUID, 3 P */
    int16_t padding2;
    int32_t padding4;
    uint8_t raw[24];
} arc_pro_objectid;

/* One decoded property. `off`/`len` span the field's raw bytes in the owned
 * copy (always valid for round-trip). Scalar convenience values are filled for
 * the fixed/presence scalar types; arrays expose their SAR header fields. */
typedef struct {
    uint32_t          bit;
    arc_pro_wire_type type;
    size_t            off;        /* offset of this field's first byte         */
    size_t            len;        /* bytes this field consumed                 */
    int               present;    /* presence-prefixed types: flag value != 0  */
    union {
        int32_t  i32;             /* INT32                                     */
        uint32_t f32_bits;        /* FLOAT (raw bits, no FPU)                  */
        uint8_t  rgb[3];          /* RGB24                                     */
        int64_t  i64;             /* INT64 (valid when present)                */
        struct { const char *ptr; size_t len; } str;  /* STRING (sans NUL)    */
        struct { int32_t size, count, bitset_words; } arr; /* SAR (when present) */
    } v;
} arc_pro_prop;

typedef enum {
    ARC_PRO_OK = 0,        /* all set bits read; stream fully consumed          */
    ARC_PRO_TRAILING,      /* all set bits read, but bytes remain after them    */
    ARC_PRO_UNKNOWN_BIT,   /* stopped: a set bit's wire type is unknown (P1)    */
    ARC_PRO_TRUNCATED,     /* ran out of input mid-field                        */
    ARC_PRO_INVALID,       /* negative / oversized length (SAR/String)          */
    ARC_PRO_BAD_HEADER,    /* bad version / objectType / bitmap                 */
} arc_pro_outcome;

#define ARC_PRO_MAX_BITMAP  20          /* PC/NPC bitmap (SA-04 §2.3)           */
#define ARC_PRO_MAX_PROPS   (ARC_PRO_MAX_BITMAP * 8)

typedef struct arc_pro arc_pro;

/* Parse `buf`/`len`. `resolver` may be NULL to use arc_pro_default_wire.
 * Returns ARC_FMT_OK iff the whole stream was consumed (outcome ARC_PRO_OK);
 * otherwise a negative ARC_FMT_E* code. In all non-EINVAL/ENOMEM cases a valid
 * arc_pro is still produced (via *out) with the outcome and everything parsed
 * so far, so a caller can census partial results (SA-04 §9 check 6). Free with
 * arc_pro_free. */
int arc_pro_parse(const uint8_t *buf, size_t len,
                  arc_pro_wire_resolver resolver, void *user,
                  arc_pro **out);
void arc_pro_free(arc_pro *p);

/* Accessors. */
int32_t          arc_pro_version(const arc_pro *p);
uint32_t         arc_pro_object_type(const arc_pro *p);
int              arc_pro_is_prototype(const arc_pro *p);
unsigned         arc_pro_bitmap_len(const arc_pro *p);
arc_pro_objectid arc_pro_proto_id(const arc_pro *p);
arc_pro_objectid arc_pro_object_id(const arc_pro *p);
arc_pro_outcome  arc_pro_result(const arc_pro *p);
uint32_t         arc_pro_stopped_bit(const arc_pro *p);  /* valid on UNKNOWN_BIT / TRUNCATED / INVALID */
arc_pro_wire_type arc_pro_stopped_wire_type(const arc_pro *p); /* wire type at stopped_bit */
int32_t          arc_pro_last_decoded_bit(const arc_pro *p);  /* last bit read, or -1 if none */
/* Raw property bitmap bytes. Returns NULL and writes *len_out = 0 when the
 * bitmap was not read (!bitmap_valid, e.g. truncated header). */
const uint8_t   *arc_pro_bitmap(const arc_pro *p, unsigned *len_out);
size_t           arc_pro_consumed(const arc_pro *p);     /* bytes read          */
size_t           arc_pro_total(const arc_pro *p);        /* file length         */

size_t              arc_pro_prop_count(const arc_pro *p);
const arc_pro_prop *arc_pro_prop_at(const arc_pro *p, size_t i);
/* Raw bytes of property i (the `off`/`len` span) inside the parser's OWNED
 * copy — valid until arc_pro_free, independent of the caller's input buffer.
 * Gives access to ObjectID / SAR payloads for byte-preserving round-trips.
 * Returns NULL (and *len_out = 0) for an out-of-range index. */
const uint8_t      *arc_pro_prop_bytes(const arc_pro *p, size_t i, size_t *len_out);
/* The whole owned copy of the input (length = arc_pro_total). */
const uint8_t      *arc_pro_bytes(const arc_pro *p, size_t *len_out);

/* ObjectID padding pattern class for a record. */
typedef enum {
    ARC_PRO_PAD_ALL_ZERO = 0,         /* all ObjectIDs in record have all-zero padding */
    ARC_PRO_PAD_HEADER_NONZERO,       /* protoId all-zero, objectId nonzero (standard) */
    ARC_PRO_PAD_PROTO_NONZERO,        /* protoId nonzero */
    ARC_PRO_PAD_OTHER_NONZERO,        /* other nonzero combination */
} arc_pro_pad_class;

typedef struct {
    uint32_t          version;
    int               is_valid_header;
    arc_pro_pad_class pad_class;
    uint32_t          total_oids;
    uint32_t          oids_all_zero_pad;
    uint32_t          oids_nonzero_pad;
    uint32_t          oids_pad2_zero_pad4_nonzero;
    uint32_t          oids_pad2_nonzero_pad4_zero;
    uint32_t          oids_pad2_nonzero_pad4_nonzero;
} arc_pro_probe_info;

/* Aggregate-only B-068 probe analysis for a PRO buffer. Populates *out with
 * counts and padding pattern class. Returns ARC_FMT_OK or ARC_FMT_E*. */
int arc_pro_probe(const uint8_t *buf, size_t len, arc_pro_probe_info *out);

#endif /* ARCPORT_FMT_PRO_H */
