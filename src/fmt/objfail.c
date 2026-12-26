/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-091 diagnostic probe tooling for object decoding failures (D-096). */
#include "fmt/objfail.h"

#include <stdlib.h>
#include <string.h>

static const char * const s_container_names[ARC_OBJFAIL_CONTAINER_COUNT] = {
    "pro", "mob", "sec"
};

static const char * const s_outcome_names[ARC_OBJFAIL_OUT_COUNT] = {
    "ok", "trailing", "unknown_bit", "truncated", "invalid", "bad_header"
};

static const char * const s_bucket_labels[ARC_OBJFAIL_TRAILING_BUCKETS] = {
    "1", "2-3", "4-7", "8-15", "16-31", "32-63", "64-127", "128-255", "256-511", "512+"
};

int arc_objfail_trailing_bucket_index(size_t size)
{
    if (size <= 1)   { return 0; }  /* 1 */
    if (size <= 3)   { return 1; }  /* 2-3 */
    if (size <= 7)   { return 2; }  /* 4-7 */
    if (size <= 15)  { return 3; }  /* 8-15 */
    if (size <= 31)  { return 4; }  /* 16-31 */
    if (size <= 63)  { return 5; }  /* 32-63 */
    if (size <= 127) { return 6; }  /* 64-127 */
    if (size <= 255) { return 7; }  /* 128-255 */
    if (size <= 511) { return 8; }  /* 256-511 */
    return 9;                       /* 512+ */
}

const char *arc_objfail_trailing_bucket_name(int bucket)
{
    if (bucket >= 0 && bucket < ARC_OBJFAIL_TRAILING_BUCKETS) {
        return s_bucket_labels[bucket];
    }
    return "?";
}

uint32_t arc_objfail_trailing_exact_size(size_t size)
{
    if (size == 0) { return 0; }
    if (size < 512) { return (uint32_t)size; }
    return 512;
}

int arc_objfail_trailing_exact_bucket_index(size_t size)
{
    if (size == 0) { return -1; }
    if (size < 512) { return (int)(size - 1); }
    return 511;
}

void arc_objfail_init(arc_objfail_state *st)
{
    if (!st) { return; }
    memset(st, 0, sizeof *st);
}

void arc_objfail_free(arc_objfail_state *st)
{
    if (!st) { return; }
    for (int c = 0; c < ARC_OBJFAIL_CONTAINER_COUNT; c++) {
        arc_objfail_container_state *cs = &st->containers[c];
        free(cs->fail_hist.entries);
        free(cs->trailing_last_bit_hist.entries);
        free(cs->trailing_by_last_bit_hist.entries);
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (int oi = 0; oi < ARC_OBJFAIL_BITSET_OUTCOMES; oi++) {
                if (cs->bitset_hists[t][oi]) {
                    free(cs->bitset_hists[t][oi]->entries);
                    free(cs->bitset_hists[t][oi]->index);
                    free(cs->bitset_hists[t][oi]);
                    cs->bitset_hists[t][oi] = NULL;
                }
            }
        }
    }
    memset(st, 0, sizeof *st);
}

void arc_objfail_set_bitset_cap_for_test(arc_objfail_state *st, size_t cap)
{
    if (!st) { return; }
    st->bitset_cap_limit = cap;
    for (int c = 0; c < ARC_OBJFAIL_CONTAINER_COUNT; c++) {
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (int oi = 0; oi < ARC_OBJFAIL_BITSET_OUTCOMES; oi++) {
                arc_objfail_type_bitset_hist *h = st->containers[c].bitset_hists[t][oi];
                if (h) {
                    h->max_cap = cap;
                    if (cap > 0 && h->count >= cap) {
                        h->saturated = 1;
                    }
                }
            }
        }
    }
}

static void fail_hist_add(arc_objfail_fail_hist *h, uint32_t type, uint32_t bit, uint32_t wire)
{
    for (size_t i = 0; i < h->count; i++) {
        if (h->entries[i].object_type == type &&
            h->entries[i].failing_bit == bit &&
            h->entries[i].wire_type == wire) {
            h->entries[i].count++;
            return;
        }
    }
    if (h->count >= h->cap) {
        size_t ncap = h->cap ? h->cap * 2 : 16;
        arc_objfail_fail_entry *ne = realloc(h->entries, ncap * sizeof *ne);
        if (!ne) { return; }
        h->entries = ne;
        h->cap = ncap;
    }
    h->entries[h->count].object_type = type;
    h->entries[h->count].failing_bit = bit;
    h->entries[h->count].wire_type   = wire;
    h->entries[h->count].count       = 1;
    h->count++;
}

static void last_bit_hist_add(arc_objfail_last_bit_hist *h, uint32_t type, int32_t last_bit)
{
    for (size_t i = 0; i < h->count; i++) {
        if (h->entries[i].object_type == type &&
            h->entries[i].last_bit == last_bit) {
            h->entries[i].count++;
            return;
        }
    }
    if (h->count >= h->cap) {
        size_t ncap = h->cap ? h->cap * 2 : 16;
        arc_objfail_last_bit_entry *ne = realloc(h->entries, ncap * sizeof *ne);
        if (!ne) { return; }
        h->entries = ne;
        h->cap = ncap;
    }
    h->entries[h->count].object_type = type;
    h->entries[h->count].last_bit    = last_bit;
    h->entries[h->count].count       = 1;
    h->count++;
}

static int cmp_fail_entry(const void *a, const void *b)
{
    const arc_objfail_fail_entry *ea = a;
    const arc_objfail_fail_entry *eb = b;
    if (ea->object_type != eb->object_type) {
        return (ea->object_type < eb->object_type) ? -1 : 1;
    }
    if (ea->failing_bit != eb->failing_bit) {
        return (ea->failing_bit < eb->failing_bit) ? -1 : 1;
    }
    if (ea->wire_type != eb->wire_type) {
        return (ea->wire_type < eb->wire_type) ? -1 : 1;
    }
    return 0;
}

static int cmp_last_bit_entry(const void *a, const void *b)
{
    const arc_objfail_last_bit_entry *ea = a;
    const arc_objfail_last_bit_entry *eb = b;
    if (ea->object_type != eb->object_type) {
        return (ea->object_type < eb->object_type) ? -1 : 1;
    }
    if (ea->last_bit != eb->last_bit) {
        return (ea->last_bit < eb->last_bit) ? -1 : 1;
    }
    return 0;
}

static void trailing_by_last_bit_hist_add(arc_objfail_trailing_by_last_bit_hist *h,
                                         uint32_t type, int32_t last_bit, uint32_t trailing_size)
{
    for (size_t i = 0; i < h->count; i++) {
        if (h->entries[i].object_type == type &&
            h->entries[i].last_bit == last_bit &&
            h->entries[i].trailing_size == trailing_size) {
            h->entries[i].count++;
            return;
        }
    }
    if (h->count >= ARC_OBJFAIL_TRAILING_BY_LAST_BIT_CAP) {
        h->overflow++;
        return;
    }
    if (h->count >= h->cap) {
        size_t ncap = h->cap ? h->cap * 2 : 16;
        if (ncap > ARC_OBJFAIL_TRAILING_BY_LAST_BIT_CAP) {
            ncap = ARC_OBJFAIL_TRAILING_BY_LAST_BIT_CAP;
        }
        arc_objfail_trailing_by_last_bit_entry *ne = realloc(h->entries, ncap * sizeof *ne);
        if (!ne) {
            h->overflow++;
            return;
        }
        h->entries = ne;
        h->cap = ncap;
    }
    h->entries[h->count].object_type   = type;
    h->entries[h->count].last_bit      = last_bit;
    h->entries[h->count].trailing_size = trailing_size;
    h->entries[h->count].count         = 1;
    h->count++;
}

static int cmp_trailing_by_last_bit_entry(const void *a, const void *b)
{
    const arc_objfail_trailing_by_last_bit_entry *ea = a;
    const arc_objfail_trailing_by_last_bit_entry *eb = b;
    if (ea->object_type != eb->object_type) {
        return (ea->object_type < eb->object_type) ? -1 : 1;
    }
    if (ea->last_bit != eb->last_bit) {
        return (ea->last_bit < eb->last_bit) ? -1 : 1;
    }
    if (ea->trailing_size != eb->trailing_size) {
        return (ea->trailing_size < eb->trailing_size) ? -1 : 1;
    }
    return 0;
}

static inline uint64_t hash_bitmap(const uint8_t *bm, unsigned len)
{
    uint64_t h = 14695981039346656037ULL;
    for (unsigned i = 0; i < len; i++) {
        h ^= (uint64_t)bm[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int bitset_hist_rehash(arc_objfail_type_bitset_hist *h, size_t new_index_cap)
{
    uint32_t *new_index = calloc(new_index_cap, sizeof(uint32_t));
    if (!new_index) {
        return 0;
    }
    size_t mask = new_index_cap - 1;
    for (size_t i = 0; i < h->count; i++) {
        uint64_t hash = hash_bitmap(h->entries[i].bitmap, h->entries[i].bitmap_len);
        size_t slot = (size_t)(hash & mask);
        while (new_index[slot] != 0) {
            slot = (slot + 1) & mask;
        }
        new_index[slot] = (uint32_t)(i + 1);
    }
    free(h->index);
    h->index = new_index;
    h->index_cap = new_index_cap;
    return 1;
}

static void bitset_hist_add(arc_objfail_type_bitset_hist **h_ptr,
                            const uint8_t *bitmap, unsigned bitmap_len,
                            size_t cap_limit)
{
    if (!h_ptr || !bitmap || bitmap_len == 0) { return; }
    if (bitmap_len > ARC_OBJFAIL_MAX_BITS / 8) {
        bitmap_len = ARC_OBJFAIL_MAX_BITS / 8;
    }

    size_t effective_cap = cap_limit ? cap_limit : ARC_OBJFAIL_BITSET_CAP;

    arc_objfail_type_bitset_hist *h = *h_ptr;
    if (!h) {
        h = calloc(1, sizeof *h);
        if (!h) { return; }

        size_t init_cap = ARC_OBJFAIL_BITSET_INITIAL_CAP;
        if (effective_cap > 0 && effective_cap < init_cap) {
            init_cap = effective_cap;
        }
        h->entries = calloc(init_cap, sizeof(*h->entries));

        size_t init_index_cap = 16;
        while (init_index_cap < init_cap * 2) {
            init_index_cap *= 2;
        }
        h->index = calloc(init_index_cap, sizeof(*h->index));

        if (!h->entries || !h->index) {
            free(h->entries);
            free(h->index);
            h->entries = NULL;
            h->index = NULL;
            h->saturated = 1;
            h->overflow_count = 1;
            *h_ptr = h;
            return;
        }

        h->cap = init_cap;
        h->index_cap = init_index_cap;
        h->max_cap = effective_cap;
        *h_ptr = h;
    }

    if (h->max_cap > 0) {
        effective_cap = h->max_cap;
    }

    /* Fast hash lookup if index is present */
    if (h->index && h->index_cap > 0) {
        uint64_t hash = hash_bitmap(bitmap, bitmap_len);
        size_t mask = h->index_cap - 1;
        size_t slot = (size_t)(hash & mask);
        while (h->index[slot] != 0) {
            size_t e_idx = (size_t)(h->index[slot] - 1);
            if (h->entries[e_idx].bitmap_len == (uint8_t)bitmap_len &&
                memcmp(h->entries[e_idx].bitmap, bitmap, bitmap_len) == 0) {
                h->entries[e_idx].count++;
                return;
            }
            slot = (slot + 1) & mask;
        }
    }

    /* Unseen pattern */
    if (h->saturated || h->count >= effective_cap || !h->entries || !h->index) {
        h->saturated = 1;
        h->overflow_count++;
        return;
    }

    /* Grow entries array if needed */
    if (h->count >= h->cap) {
        size_t new_cap = h->cap ? h->cap * 2 : ARC_OBJFAIL_BITSET_INITIAL_CAP;
        if (new_cap > effective_cap) {
            new_cap = effective_cap;
        }
        if (new_cap <= h->count) {
            h->saturated = 1;
            h->overflow_count++;
            return;
        }
        arc_objfail_bitset_pattern *ne = realloc(h->entries, new_cap * sizeof(*ne));
        if (!ne) {
            h->saturated = 1;
            h->overflow_count++;
            return;
        }
        memset(ne + h->count, 0, (new_cap - h->count) * sizeof(*ne));
        h->entries = ne;
        h->cap = new_cap;
    }

    /* Grow index if load factor > 0.5 */
    if ((h->count + 1) * 2 > h->index_cap) {
        size_t new_index_cap = h->index_cap ? h->index_cap * 2 : 256;
        if (!bitset_hist_rehash(h, new_index_cap)) {
            h->saturated = 1;
            h->overflow_count++;
            return;
        }
    }

    /* Insert new entry */
    size_t new_idx = h->count;
    memcpy(h->entries[new_idx].bitmap, bitmap, bitmap_len);
    h->entries[new_idx].bitmap_len = (uint8_t)bitmap_len;
    h->entries[new_idx].count = 1;
    h->count++;
    h->total_distinct = h->count;

    /* Re-hash and insert into index */
    uint64_t hash = hash_bitmap(bitmap, bitmap_len);
    size_t mask = h->index_cap - 1;
    size_t slot = (size_t)(hash & mask);
    while (h->index[slot] != 0) {
        slot = (slot + 1) & mask;
    }
    h->index[slot] = (uint32_t)(new_idx + 1);

    if (h->count >= effective_cap) {
        h->saturated = 1;
    }
}

typedef struct {
    uint8_t bitmap[ARC_OBJFAIL_MAX_BITS / 8];
    uint8_t bitmap_len;
    uint64_t count;
} arc_objfail_sort_pattern;

static int cmp_sort_pattern(const void *p1, const void *p2)
{
    const arc_objfail_sort_pattern *a = p1;
    const arc_objfail_sort_pattern *b = p2;
    if (a->count != b->count) {
        return (a->count > b->count) ? -1 : 1; /* descending by count */
    }
    /* tie-break: lexicographic order of set-bit index lists */
    uint32_t bits_a[ARC_OBJFAIL_MAX_BITS];
    uint32_t n_a = 0;
    for (unsigned byte = 0; byte < a->bitmap_len; byte++) {
        uint8_t v = a->bitmap[byte];
        for (unsigned k = 0; k < 8; k++) {
            if (v & (1u << k)) {
                bits_a[n_a++] = byte * 8u + k;
            }
        }
    }
    uint32_t bits_b[ARC_OBJFAIL_MAX_BITS];
    uint32_t n_b = 0;
    for (unsigned byte = 0; byte < b->bitmap_len; byte++) {
        uint8_t v = b->bitmap[byte];
        for (unsigned k = 0; k < 8; k++) {
            if (v & (1u << k)) {
                bits_b[n_b++] = byte * 8u + k;
            }
        }
    }
    uint32_t min_n = (n_a < n_b) ? n_a : n_b;
    for (uint32_t i = 0; i < min_n; i++) {
        if (bits_a[i] != bits_b[i]) {
            return (bits_a[i] < bits_b[i]) ? -1 : 1;
        }
    }
    if (n_a != n_b) {
        return (n_a < n_b) ? -1 : 1;
    }
    return 0;
}

void arc_objfail_add_object(arc_objfail_state *st,
                            arc_objfail_container container,
                            const arc_obj *obj,
                            size_t container_len)
{
    if (!st || !obj || container >= ARC_OBJFAIL_CONTAINER_COUNT) { return; }

    arc_objfail_container_state *cs = &st->containers[container];
    cs->scanned++;

    /* Determine outcome and trailing bytes */
    arc_objfail_outcome out;
    size_t trailing_bytes = 0;

    if (obj->outcome == ARC_PRO_TRAILING) {
        out = ARC_OBJFAIL_OUT_TRAILING;
        trailing_bytes = (container_len > obj->end) ? (container_len - obj->end) : 0;
    } else if (obj->outcome == ARC_PRO_OK) {
        if (container != ARC_OBJFAIL_CONTAINER_SEC && container_len > obj->end) {
            out = ARC_OBJFAIL_OUT_TRAILING;
            trailing_bytes = container_len - obj->end;
        } else {
            out = ARC_OBJFAIL_OUT_OK;
            trailing_bytes = 0;
        }
    } else if (obj->outcome == ARC_PRO_UNKNOWN_BIT) {
        out = ARC_OBJFAIL_OUT_UNKNOWN_BIT;
    } else if (obj->outcome == ARC_PRO_TRUNCATED) {
        out = ARC_OBJFAIL_OUT_TRUNCATED;
    } else if (obj->outcome == ARC_PRO_INVALID) {
        out = ARC_OBJFAIL_OUT_INVALID;
    } else {
        out = ARC_OBJFAIL_OUT_BAD_HEADER;
    }

    uint32_t type_idx = (obj->type_valid && obj->object_type < ARC_OBJFAIL_MAX_TYPES)
                      ? obj->object_type
                      : ARC_OBJFAIL_MAX_TYPES;
    cs->crosstab[type_idx][out]++;

    if (out == ARC_OBJFAIL_OUT_TRUNCATED && !obj->bitmap_valid) {
        cs->header_truncated++;
    }

    /* Truncated / Invalid failing bit & wire type (only when property loop reached) */
    if ((out == ARC_OBJFAIL_OUT_TRUNCATED || out == ARC_OBJFAIL_OUT_INVALID) && obj->bitmap_valid) {
        fail_hist_add(&cs->fail_hist, obj->object_type, obj->stopped_bit, (uint32_t)obj->stopped_wire_type);
    }

    /* Trailing: last decoded bit and trailing-size buckets */
    if (out == ARC_OBJFAIL_OUT_TRAILING) {
        last_bit_hist_add(&cs->trailing_last_bit_hist, obj->object_type, obj->last_decoded_bit);
        if (trailing_bytes > 0) {
            int b = arc_objfail_trailing_bucket_index(trailing_bytes);
            cs->trailing_buckets[type_idx][b]++;

            int eb = arc_objfail_trailing_exact_bucket_index(trailing_bytes);
            if (eb >= 0 && eb < ARC_OBJFAIL_TRAILING_EXACT_BUCKETS) {
                cs->trailing_exact[type_idx][eb]++;
            }
            uint32_t exact_sz = arc_objfail_trailing_exact_size(trailing_bytes);
            trailing_by_last_bit_hist_add(&cs->trailing_by_last_bit_hist,
                                         type_idx,
                                         obj->last_decoded_bit,
                                         exact_sz);
        }
    }

    /* Set-bit count and per-(type, bit) set counts */
    if (obj->bitmap_valid && obj->bitmap_len > 0 && obj->object_type < ARC_OBJFAIL_MAX_TYPES) {
        uint32_t sbc = 0;
        for (unsigned byte = 0; byte < obj->bitmap_len; byte++) {
            uint8_t v = obj->bitmap[byte];
            while (v) {
                sbc += (v & 1u);
                v >>= 1;
            }
        }
        if (sbc <= ARC_OBJFAIL_MAX_BITS) {
            cs->set_bit_hist[obj->object_type][sbc]++;
        }

        int is_ok = (out == ARC_OBJFAIL_OUT_OK);
        unsigned max_bit = obj->bitmap_len * 8u;
        if (max_bit > ARC_OBJFAIL_MAX_BITS) { max_bit = ARC_OBJFAIL_MAX_BITS; }
        for (unsigned bit = 0; bit < max_bit; bit++) {
            unsigned byte = bit / 8u;
            unsigned k = bit % 8u;
            if (obj->bitmap[byte] & (1u << k)) {
                if (is_ok) {
                    cs->bit_set_ok[obj->object_type][bit]++;
                } else {
                    cs->bit_set_non_ok[obj->object_type][bit]++;
                }
            }
        }

        if (out == ARC_OBJFAIL_OUT_OK || out == ARC_OBJFAIL_OUT_TRAILING) {
            int oi = (out == ARC_OBJFAIL_OUT_OK) ? 0 : 1;
            bitset_hist_add(&cs->bitset_hists[obj->object_type][oi],
                            obj->bitmap, obj->bitmap_len, st->bitset_cap_limit);
        }
    }
}

void arc_objfail_print(const arc_objfail_state *st, FILE *out)
{
    if (!st || !out) { return; }

    uint64_t total_scanned = 0;
    for (int c = 0; c < ARC_OBJFAIL_CONTAINER_COUNT; c++) {
        total_scanned += st->containers[c].scanned;
    }
    fprintf(out, "probe objfail: scanned objects pro=%llu mob=%llu sec=%llu total=%llu\n",
            (unsigned long long)st->containers[ARC_OBJFAIL_CONTAINER_PRO].scanned,
            (unsigned long long)st->containers[ARC_OBJFAIL_CONTAINER_MOB].scanned,
            (unsigned long long)st->containers[ARC_OBJFAIL_CONTAINER_SEC].scanned,
            (unsigned long long)total_scanned);

    for (int c = 0; c < ARC_OBJFAIL_CONTAINER_COUNT; c++) {
        const char *name = s_container_names[c];
        arc_objfail_container_state *cs = (arc_objfail_container_state *)&st->containers[c];

        /* Summary of outcomes */
        uint64_t total_outcomes[ARC_OBJFAIL_OUT_COUNT] = {0};
        uint64_t total_c = 0;
        for (unsigned t = 0; t <= ARC_OBJFAIL_MAX_TYPES; t++) {
            for (unsigned o = 0; o < ARC_OBJFAIL_OUT_COUNT; o++) {
                total_outcomes[o] += cs->crosstab[t][o];
                total_c += cs->crosstab[t][o];
            }
        }
        fprintf(out, "probe objfail %s: outcomes ok=%llu trailing=%llu unknown_bit=%llu truncated=%llu invalid=%llu bad_header=%llu header_truncated=%llu total=%llu\n",
                name,
                (unsigned long long)total_outcomes[ARC_OBJFAIL_OUT_OK],
                (unsigned long long)total_outcomes[ARC_OBJFAIL_OUT_TRAILING],
                (unsigned long long)total_outcomes[ARC_OBJFAIL_OUT_UNKNOWN_BIT],
                (unsigned long long)total_outcomes[ARC_OBJFAIL_OUT_TRUNCATED],
                (unsigned long long)total_outcomes[ARC_OBJFAIL_OUT_INVALID],
                (unsigned long long)total_outcomes[ARC_OBJFAIL_OUT_BAD_HEADER],
                (unsigned long long)cs->header_truncated,
                (unsigned long long)total_c);

        /* 1. Cross-tab: objectType x outcome */
        fprintf(out, "probe objfail %s: cross_tab object_type vs outcome (type,outcome=count):", name);
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (unsigned o = 0; o < ARC_OBJFAIL_OUT_COUNT; o++) {
                if (cs->crosstab[t][o] > 0) {
                    fprintf(out, " (%u,%s)=%llu", t, s_outcome_names[o], (unsigned long long)cs->crosstab[t][o]);
                }
            }
        }
        for (unsigned o = 0; o < ARC_OBJFAIL_OUT_COUNT; o++) {
            if (cs->crosstab[ARC_OBJFAIL_MAX_TYPES][o] > 0) {
                fprintf(out, " (bad,%s)=%llu", s_outcome_names[o], (unsigned long long)cs->crosstab[ARC_OBJFAIL_MAX_TYPES][o]);
            }
        }
        fprintf(out, "\n");

        /* 2. For truncated/invalid: histogram of (objectType, failing bit, wire type) */
        if (cs->fail_hist.count > 1) {
            qsort(cs->fail_hist.entries, cs->fail_hist.count, sizeof(arc_objfail_fail_entry), cmp_fail_entry);
        }
        fprintf(out, "probe objfail %s: fail_bit_wire histogram (type,bit,wire=count):", name);
        for (size_t i = 0; i < cs->fail_hist.count; i++) {
            const arc_objfail_fail_entry *e = &cs->fail_hist.entries[i];
            fprintf(out, " (%u,%u,%s)=%llu",
                    e->object_type, e->failing_bit,
                    arc_pro_wire_type_name((arc_pro_wire_type)e->wire_type),
                    (unsigned long long)e->count);
        }
        fprintf(out, "\n");

        /* 3. For trailing: histogram of (objectType, last decoded bit) and trailing-size buckets */
        if (cs->trailing_last_bit_hist.count > 1) {
            qsort(cs->trailing_last_bit_hist.entries, cs->trailing_last_bit_hist.count,
                  sizeof(arc_objfail_last_bit_entry), cmp_last_bit_entry);
        }
        fprintf(out, "probe objfail %s: trailing_last_bit histogram (type,last_bit=count):", name);
        for (size_t i = 0; i < cs->trailing_last_bit_hist.count; i++) {
            const arc_objfail_last_bit_entry *e = &cs->trailing_last_bit_hist.entries[i];
            if (e->last_bit >= 0) {
                fprintf(out, " (%u,%u)=%llu", e->object_type, (unsigned)e->last_bit, (unsigned long long)e->count);
            } else {
                fprintf(out, " (%u,none)=%llu", e->object_type, (unsigned long long)e->count);
            }
        }
        fprintf(out, "\n");

        fprintf(out, "probe objfail %s: trailing_size buckets (type,bucket=count):", name);
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (int b = 0; b < ARC_OBJFAIL_TRAILING_BUCKETS; b++) {
                if (cs->trailing_buckets[t][b] > 0) {
                    fprintf(out, " (%u,%s)=%llu", t, s_bucket_labels[b], (unsigned long long)cs->trailing_buckets[t][b]);
                }
            }
        }
        for (int b = 0; b < ARC_OBJFAIL_TRAILING_BUCKETS; b++) {
            if (cs->trailing_buckets[ARC_OBJFAIL_MAX_TYPES][b] > 0) {
                fprintf(out, " (bad,%s)=%llu", s_bucket_labels[b], (unsigned long long)cs->trailing_buckets[ARC_OBJFAIL_MAX_TYPES][b]);
            }
        }
        fprintf(out, "\n");

        /* 4. Per objectType: histogram of set-bit count */
        fprintf(out, "probe objfail %s: set_bit_count histogram (type,count=objects):", name);
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (unsigned sbc = 0; sbc <= ARC_OBJFAIL_MAX_BITS; sbc++) {
                if (cs->set_bit_hist[t][sbc] > 0) {
                    fprintf(out, " (%u,%u)=%llu", t, sbc, (unsigned long long)cs->set_bit_hist[t][sbc]);
                }
            }
        }
        fprintf(out, "\n");

        /* 5. Per (objectType, bit): how often bit is set, split by ok vs non-ok (only nonzero cells) */
        fprintf(out, "probe objfail %s: bit_set_by_outcome (type,bit:ok=count,non_ok=count):", name);
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (unsigned bit = 0; bit < ARC_OBJFAIL_MAX_BITS; bit++) {
                uint64_t ok_cnt = cs->bit_set_ok[t][bit];
                uint64_t non_ok_cnt = cs->bit_set_non_ok[t][bit];
                if (ok_cnt > 0 || non_ok_cnt > 0) {
                    fprintf(out, " (%u,%u:ok=%llu,non_ok=%llu)",
                            t, bit, (unsigned long long)ok_cnt, (unsigned long long)non_ok_cnt);
                }
            }
        }
        fprintf(out, "\n");

        /* (1) trailing_exact histogram (type,trailing_bytes=count) */
        fprintf(out, "probe objfail %s: trailing_exact histogram (type,trailing_bytes=count):", name);
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (uint32_t b = 0; b < ARC_OBJFAIL_TRAILING_EXACT_BUCKETS; b++) {
                if (cs->trailing_exact[t][b] > 0) {
                    if (b < 511) {
                        fprintf(out, " (%u,%u)=%llu", t, b + 1, (unsigned long long)cs->trailing_exact[t][b]);
                    } else {
                        fprintf(out, " (%u,512+)=%llu", t, (unsigned long long)cs->trailing_exact[t][b]);
                    }
                }
            }
        }
        for (uint32_t b = 0; b < ARC_OBJFAIL_TRAILING_EXACT_BUCKETS; b++) {
            if (cs->trailing_exact[ARC_OBJFAIL_MAX_TYPES][b] > 0) {
                if (b < 511) {
                    fprintf(out, " (bad,%u)=%llu", b + 1, (unsigned long long)cs->trailing_exact[ARC_OBJFAIL_MAX_TYPES][b]);
                } else {
                    fprintf(out, " (bad,512+)=%llu", (unsigned long long)cs->trailing_exact[ARC_OBJFAIL_MAX_TYPES][b]);
                }
            }
        }
        fprintf(out, "\n");

        /* (2) trailing_by_last_bit histogram (type,last_bit,trailing_bytes=count) */
        if (cs->trailing_by_last_bit_hist.count > 1) {
            qsort(cs->trailing_by_last_bit_hist.entries,
                  cs->trailing_by_last_bit_hist.count,
                  sizeof(arc_objfail_trailing_by_last_bit_entry),
                  cmp_trailing_by_last_bit_entry);
        }
        fprintf(out, "probe objfail %s: trailing_by_last_bit histogram (type,last_bit,trailing_bytes=count):", name);
        for (size_t i = 0; i < cs->trailing_by_last_bit_hist.count; i++) {
            const arc_objfail_trailing_by_last_bit_entry *e = &cs->trailing_by_last_bit_hist.entries[i];
            char type_buf[16];
            if (e->object_type < ARC_OBJFAIL_MAX_TYPES) {
                snprintf(type_buf, sizeof(type_buf), "%u", e->object_type);
            } else {
                snprintf(type_buf, sizeof(type_buf), "bad");
            }

            char bit_buf[16];
            if (e->last_bit >= 0) {
                snprintf(bit_buf, sizeof(bit_buf), "%u", (unsigned)e->last_bit);
            } else {
                snprintf(bit_buf, sizeof(bit_buf), "none");
            }

            if (e->trailing_size < 512) {
                fprintf(out, " (%s,%s,%u)=%llu", type_buf, bit_buf, e->trailing_size, (unsigned long long)e->count);
            } else {
                fprintf(out, " (%s,%s,512+)=%llu", type_buf, bit_buf, (unsigned long long)e->count);
            }
        }
        if (cs->trailing_by_last_bit_hist.overflow > 0) {
            fprintf(out, " (other)=%llu", (unsigned long long)cs->trailing_by_last_bit_hist.overflow);
        }
        fprintf(out, "\n");

        /* (3) ok_vs_trailing_bitset: for each objectType, distinct patterns count per ok/trailing + top 8 patterns */
        fprintf(out, "probe objfail %s: ok_vs_trailing_bitset:", name);
        for (unsigned t = 0; t < ARC_OBJFAIL_MAX_TYPES; t++) {
            for (int oi = 0; oi < ARC_OBJFAIL_BITSET_OUTCOMES; oi++) {
                arc_objfail_type_bitset_hist *h = cs->bitset_hists[t][oi];
                if (!h || (h->count == 0 && h->overflow_count == 0)) { continue; }

                const char *out_name = (oi == 0) ? "ok" : "trailing";

                arc_objfail_sort_pattern *sorted = NULL;
                if (h->count > 0 && h->entries) {
                    sorted = malloc(h->count * sizeof *sorted);
                }

                if (sorted) {
                    for (size_t i = 0; i < h->count; i++) {
                        memcpy(sorted[i].bitmap, h->entries[i].bitmap, h->entries[i].bitmap_len);
                        sorted[i].bitmap_len = h->entries[i].bitmap_len;
                        sorted[i].count = h->entries[i].count;
                    }
                    if (h->count > 1) {
                        qsort(sorted, h->count, sizeof(arc_objfail_sort_pattern), cmp_sort_pattern);
                    }
                }

                size_t n_top = (h->count < 8) ? h->count : 8;
                if (!sorted) {
                    n_top = 0;
                }

                uint64_t other_count = h->overflow_count;
                if (sorted) {
                    for (size_t i = 8; i < h->count; i++) {
                        other_count += sorted[i].count;
                    }
                }

                if (h->saturated) {
                    fprintf(out, " (%u,%s:distinct>=%llu:", t, out_name, (unsigned long long)h->total_distinct);
                } else {
                    fprintf(out, " (%u,%s:distinct=%llu:", t, out_name, (unsigned long long)h->total_distinct);
                }

                for (size_t i = 0; i < n_top; i++) {
                    if (i > 0) { fprintf(out, ","); }
                    fprintf(out, "[");
                    uint32_t b_count = 0;
                    for (unsigned byte = 0; byte < sorted[i].bitmap_len; byte++) {
                        uint8_t v = sorted[i].bitmap[byte];
                        for (unsigned k = 0; k < 8; k++) {
                            if (v & (1u << k)) {
                                if (b_count > 0) { fprintf(out, ","); }
                                fprintf(out, "%u", byte * 8u + k);
                                b_count++;
                            }
                        }
                    }
                    fprintf(out, "]=%llu", (unsigned long long)sorted[i].count);
                }
                if (other_count > 0) {
                    if (n_top > 0) {
                        fprintf(out, ",other=%llu", (unsigned long long)other_count);
                    } else {
                        fprintf(out, "other=%llu", (unsigned long long)other_count);
                    }
                }
                fprintf(out, ")");
                free(sorted);
            }
        }
        fprintf(out, "\n");
    }
}
