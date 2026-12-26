/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-091 diagnostic probe tooling for object decoding failures (D-096).
 *
 * Walks resolved PRO, MOB, and SEC-embedded objects via existing VFS and
 * readers, feeding them into the shared object codec (src/fmt/object.c)
 * and aggregating:
 *   - Per container kind (pro, mob, sec):
 *     1. summary of outcomes (ok, trailing, unknown_bit, truncated, invalid, bad_header, header_truncated)
 *     2. cross-tab: objectType x outcome (ok, trailing, unknown_bit, truncated, invalid, bad_header)
 *     3. for truncated/invalid (when property loop reached): histogram of (objectType, failing bit, wire type)
 *     4. for trailing: histogram of (objectType, last decoded bit) and
 *        per-objectType trailing-size buckets
 *        (1, 2-3, 4-7, 8-15, 16-31, 32-63, 64-127, 128-255, 256-511, 512+)
 *     5. per objectType: histogram of set-bit count
 *     6. per (objectType, bit): how often bit is set, split by outcome ok vs non-ok
 *        (only nonzero cells)
 *
 * Emits aggregates only: never filenames, paths, raw values or text. */
#ifndef ARCPORT_FMT_OBJFAIL_H
#define ARCPORT_FMT_OBJFAIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "fmt/object.h"

#define ARC_OBJFAIL_MAX_TYPES 18
#define ARC_OBJFAIL_MAX_BITS  160
#define ARC_OBJFAIL_TRAILING_BUCKETS 10
#define ARC_OBJFAIL_TRAILING_EXACT_BUCKETS 512
#define ARC_OBJFAIL_TRAILING_BY_LAST_BIT_CAP 2048
#define ARC_OBJFAIL_BITSET_INITIAL_CAP 128
#define ARC_OBJFAIL_BITSET_CAP 65536
#define ARC_OBJFAIL_BITSET_OUTCOMES 2

typedef enum {
    ARC_OBJFAIL_CONTAINER_PRO = 0,
    ARC_OBJFAIL_CONTAINER_MOB = 1,
    ARC_OBJFAIL_CONTAINER_SEC = 2,
    ARC_OBJFAIL_CONTAINER_COUNT = 3
} arc_objfail_container;

typedef enum {
    ARC_OBJFAIL_OUT_OK = 0,
    ARC_OBJFAIL_OUT_TRAILING = 1,
    ARC_OBJFAIL_OUT_UNKNOWN_BIT = 2,
    ARC_OBJFAIL_OUT_TRUNCATED = 3,
    ARC_OBJFAIL_OUT_INVALID = 4,
    ARC_OBJFAIL_OUT_BAD_HEADER = 5,
    ARC_OBJFAIL_OUT_COUNT = 6
} arc_objfail_outcome;

/* Dynamic histogram entry for failing (type, bit, wire_type) */
typedef struct {
    uint32_t object_type;
    uint32_t failing_bit;
    uint32_t wire_type;
    uint64_t count;
} arc_objfail_fail_entry;

typedef struct {
    arc_objfail_fail_entry *entries;
    size_t count;
    size_t cap;
} arc_objfail_fail_hist;

/* Dynamic histogram entry for trailing (type, last_decoded_bit) */
typedef struct {
    uint32_t object_type;
    int32_t  last_bit;      /* -1 if no bits were decoded */
    uint64_t count;
} arc_objfail_last_bit_entry;

typedef struct {
    arc_objfail_last_bit_entry *entries;
    size_t count;
    size_t cap;
} arc_objfail_last_bit_hist;

/* Dynamic histogram entry for trailing (type, last_decoded_bit, trailing_bytes) */
typedef struct {
    uint32_t object_type;
    int32_t  last_bit;      /* -1 if no bits were decoded */
    uint32_t trailing_size; /* 1..511, or 512 for 512+ */
    uint64_t count;
} arc_objfail_trailing_by_last_bit_entry;

typedef struct {
    arc_objfail_trailing_by_last_bit_entry *entries;
    size_t count;
    size_t cap;
    uint64_t overflow;
} arc_objfail_trailing_by_last_bit_hist;

/* Pattern entry for ok_vs_trailing_bitset */
typedef struct {
    uint8_t bitmap[ARC_OBJFAIL_MAX_BITS / 8];
    uint8_t bitmap_len;
    uint64_t count;
} arc_objfail_bitset_pattern;

typedef struct {
    arc_objfail_bitset_pattern *entries;
    size_t count;
    size_t cap;
    uint32_t *index;
    size_t index_cap;
    uint64_t total_distinct;
    uint64_t overflow_count;
    int saturated;
    size_t max_cap; /* 0 means ARC_OBJFAIL_BITSET_CAP */
} arc_objfail_type_bitset_hist;

/* State for one container kind (pro, mob, sec) */
typedef struct {
    uint64_t scanned;
    uint64_t header_truncated;

    /* 1. Cross-tab: objectType x outcome */
    /* Valid types: 0..17, plus bad_type index 18 */
    uint64_t crosstab[ARC_OBJFAIL_MAX_TYPES + 1][ARC_OBJFAIL_OUT_COUNT];

    /* 2. For truncated/invalid: histogram of (objectType, failing bit, wire type) */
    arc_objfail_fail_hist fail_hist;

    /* 3. For trailing: histogram of (objectType, last decoded bit) and trailing-size buckets */
    arc_objfail_last_bit_hist trailing_last_bit_hist;
    uint64_t trailing_buckets[ARC_OBJFAIL_MAX_TYPES + 1][ARC_OBJFAIL_TRAILING_BUCKETS];

    /* 4. Per objectType: histogram of set-bit count (0..160) */
    uint64_t set_bit_hist[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_MAX_BITS + 1];

    /* 5. Per (objectType, bit): how often bit is set, split by ok vs non-ok */
    uint64_t bit_set_ok[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_MAX_BITS];
    uint64_t bit_set_non_ok[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_MAX_BITS];

    /* 6. Trailing exact size histogram: 1..511 and 512+ */
    uint64_t trailing_exact[ARC_OBJFAIL_MAX_TYPES + 1][ARC_OBJFAIL_TRAILING_EXACT_BUCKETS];

    /* 7. Trailing by last bit histogram: (type, last_bit, trailing_bytes) */
    arc_objfail_trailing_by_last_bit_hist trailing_by_last_bit_hist;

    /* 8. ok_vs_trailing_bitset: distinct patterns and top-8 patterns per outcome (ok/trailing) */
    arc_objfail_type_bitset_hist *bitset_hists[ARC_OBJFAIL_MAX_TYPES][ARC_OBJFAIL_BITSET_OUTCOMES];
} arc_objfail_container_state;

/* Top-level probe state across all three containers */
typedef struct {
    arc_objfail_container_state containers[ARC_OBJFAIL_CONTAINER_COUNT];
    size_t bitset_cap_limit;
} arc_objfail_state;

/* Lifecycle */
void arc_objfail_init(arc_objfail_state *st);
void arc_objfail_free(arc_objfail_state *st);

/* Test-only cap injection helper for saturation testing */
void arc_objfail_set_bitset_cap_for_test(arc_objfail_state *st, size_t cap);

/* Bucket index helper for trailing byte sizes */
int arc_objfail_trailing_bucket_index(size_t size);
const char *arc_objfail_trailing_bucket_name(int bucket);

/* Helpers for trailing exact sizes (1..511 and 512+) */
uint32_t arc_objfail_trailing_exact_size(size_t size);
int arc_objfail_trailing_exact_bucket_index(size_t size);

/* Feed one object into the aggregation */
void arc_objfail_add_object(arc_objfail_state *st,
                            arc_objfail_container container,
                            const arc_obj *obj,
                            size_t container_len);

/* Print the aggregate report to stream (aggregate-only, never filenames/paths/raw values/text) */
void arc_objfail_print(const arc_objfail_state *st, FILE *out);

#endif /* ARCPORT_FMT_OBJFAIL_H */
