/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Decoded-asset LRU cache — see artcache.h for the contract. */
#include "core/artcache.h"
#include <stdlib.h>
#include <string.h>

struct arc_cache_entry {
    arc_cache_key key;
    uint32_t tag;
    uint32_t pin;
    void   *data;
    size_t  size;
    struct arc_cache_entry *prev, *next; /* LRU list: prev -> MRU, next -> LRU */
    struct arc_cache_entry *hnext;       /* hash-bucket chain                  */
};

struct arc_cache {
    struct arc_cache_entry **buckets;    /* nbuckets, power of two             */
    size_t  nbuckets;
    size_t  count;
    struct arc_cache_entry *mru, *lru;   /* list head (MRU) / tail (LRU)       */
    struct arc_cache_entry *freelist;    /* recycled entry structs             */
    size_t  budget, bytes, peak_bytes;
    size_t  pinned;
    size_t  pinned_bytes;                /* sum of sizes of pinned entries     */
    uint64_t hits, misses, evicts, inserts, rejects, load_fails;
    arc_cache_tag_stats by_tag[ARC_CACHE_TAG_COUNT];
    arc_cache_value_free tag_free[ARC_CACHE_TAG_COUNT];
};

#define ARC_CACHE_INIT_BUCKETS 16u

/* SplitMix64-style mix of (tag, id, sub) — deterministic, well spread. */
static uint64_t key_hash(uint32_t tag, arc_cache_key k)
{
    uint64_t x = k.id ^ (0x9E3779B97F4A7C15ULL * (uint64_t)k.sub
                         + 0x632BE59BD9B4E019ULL)
                      ^ (0xD6E8FEB86659FD93ULL * (uint64_t)(tag + 1u));
    x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27; x *= 0x94D049BB133111EBULL;
    x ^= x >> 31;
    return x;
}

static int key_eq(uint32_t tag_a, arc_cache_key a,
                  uint32_t tag_b, arc_cache_key b)
{
    return tag_a == tag_b && a.id == b.id && a.sub == b.sub;
}

static void free_value(arc_cache *c, uint32_t tag, void *data)
{
    if (tag < ARC_CACHE_TAG_COUNT && c->tag_free[tag]) {
        c->tag_free[tag](data);
    } else {
        free(data);
    }
}

/* ---- LRU list (doubly linked, MRU at head) -------------------------------- */

static void lru_unlink(arc_cache *c, struct arc_cache_entry *e)
{
    if (e->prev) e->prev->next = e->next; else c->mru = e->next;
    if (e->next) e->next->prev = e->prev; else c->lru = e->prev;
    e->prev = e->next = NULL;
}

static void lru_push_front(arc_cache *c, struct arc_cache_entry *e)
{
    e->prev = NULL;
    e->next = c->mru;
    if (c->mru) c->mru->prev = e;
    c->mru = e;
    if (!c->lru) c->lru = e;
}

/* ---- hash bucket chain ---------------------------------------------------- */

static void bucket_insert(arc_cache *c, struct arc_cache_entry *e)
{
    size_t b = (size_t)key_hash(e->tag, e->key) & (c->nbuckets - 1);
    e->hnext = c->buckets[b];
    c->buckets[b] = e;
}

static void bucket_remove(arc_cache *c, struct arc_cache_entry *e)
{
    size_t b = (size_t)key_hash(e->tag, e->key) & (c->nbuckets - 1);
    struct arc_cache_entry **pp = &c->buckets[b];
    while (*pp && *pp != e) pp = &(*pp)->hnext;
    if (*pp) *pp = e->hnext;
    e->hnext = NULL;
}

static struct arc_cache_entry *bucket_find(const arc_cache *c, uint32_t tag,
                                           arc_cache_key key)
{
    size_t b = (size_t)key_hash(tag, key) & (c->nbuckets - 1);
    for (struct arc_cache_entry *e = c->buckets[b]; e; e = e->hnext)
        if (key_eq(e->tag, e->key, tag, key)) return e;
    return NULL;
}

/* Double the bucket array and rechain every entry. Amortized O(1) per insert;
 * never runs on a hit, so it stays off the per-frame path. */
static void maybe_grow(arc_cache *c)
{
    if (c->count < c->nbuckets) return;
    size_t nb = c->nbuckets * 2;
    struct arc_cache_entry **nbuf = calloc(nb, sizeof *nbuf);
    if (!nbuf) return; /* keep running at the old load factor */
    free(c->buckets);
    c->buckets = nbuf;
    c->nbuckets = nb;
    for (struct arc_cache_entry *e = c->mru; e; e = e->next) {
        size_t b = (size_t)key_hash(e->tag, e->key) & (nb - 1);
        e->hnext = c->buckets[b];
        c->buckets[b] = e;
    }
}

/* ---- entry struct recycling ----------------------------------------------- */

static struct arc_cache_entry *entry_alloc(arc_cache *c)
{
    struct arc_cache_entry *e = c->freelist;
    if (e) { c->freelist = e->hnext; e->hnext = NULL; return e; }
    return calloc(1, sizeof *e);
}

static void entry_recycle(arc_cache *c, struct arc_cache_entry *e)
{
    e->hnext = c->freelist;
    c->freelist = e;
}

/* Remove a resident entry from table + list and free its value. */
static void drop_entry(arc_cache *c, struct arc_cache_entry *e)
{
    uint32_t tag = e->tag;
    bucket_remove(c, e);
    lru_unlink(c, e);
    c->bytes -= e->size;
    c->count--;
    if (tag < ARC_CACHE_TAG_COUNT) {
        c->by_tag[tag].bytes -= e->size;
        c->by_tag[tag].count--;
    }
    free_value(c, tag, e->data);
    e->data = NULL;
    e->size = 0;
    entry_recycle(c, e);
}

/* ---- public API ----------------------------------------------------------- */

arc_cache *arc_cache_new(size_t budget_bytes, arc_cache_value_free free_fn)
{
    if (budget_bytes == 0) return NULL;
    arc_cache *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->buckets = calloc(ARC_CACHE_INIT_BUCKETS, sizeof *c->buckets);
    if (!c->buckets) { free(c); return NULL; }
    c->nbuckets = ARC_CACHE_INIT_BUCKETS;
    c->budget = budget_bytes;
    c->tag_free[ARC_CACHE_TAG_ART] = free_fn;
    return c;
}

void arc_cache_set_tag_free(arc_cache *c, uint32_t tag,
                            arc_cache_value_free free_fn)
{
    if (!c || tag >= ARC_CACHE_TAG_COUNT) return;
    c->tag_free[tag] = free_fn;
}

void arc_cache_free(arc_cache *c)
{
    if (!c) return;
    struct arc_cache_entry *e = c->mru;
    while (e) {
        struct arc_cache_entry *n = e->next;
        free_value(c, e->tag, e->data);
        free(e);
        e = n;
    }
    struct arc_cache_entry *f = c->freelist;
    while (f) { struct arc_cache_entry *n = f->hnext; free(f); f = n; }
    free(c->buckets);
    free(c);
}

/* Evict LRU-first until `need` more bytes fit, skipping pinned entries.
 * Returns 1 if room was made (or already present), 0 if it cannot fit. */
static int make_room(arc_cache *c, size_t need)
{
    /* Admission check first (O(1)): pinned bytes can never be evicted, so if
     * they plus `need` exceed the budget, fail WITHOUT evicting anything. */
    if (c->pinned_bytes > c->budget || need > c->budget - c->pinned_bytes)
        return 0;
    /* One LRU->MRU pass with a persistent cursor: pinned entries are skipped
     * once, not rescanned per eviction (O(n) total, not O(P*E)). */
    struct arc_cache_entry *e = c->lru;
    while (c->bytes + need > c->budget && e) {
        struct arc_cache_entry *next = e->prev; /* toward MRU */
        if (e->pin == 0) {
            uint32_t etag = e->tag;
            drop_entry(c, e);
            c->evicts++;
            if (etag < ARC_CACHE_TAG_COUNT) {
                c->by_tag[etag].evicts++;
            }
        }
        e = next;
    }
    return c->bytes + need <= c->budget;
}

arc_cache_entry *arc_cache_acquire_tagged(arc_cache *c, uint32_t tag,
                                          arc_cache_key key,
                                          arc_cache_loader loader, void *user)
{
    if (!c || tag >= ARC_CACHE_TAG_COUNT) return NULL;
    arc_cache_tag_stats *ts = &c->by_tag[tag];

    struct arc_cache_entry *e = bucket_find(c, tag, key);
    if (e) {
        c->hits++;
        ts->hits++;
        lru_unlink(c, e);
        lru_push_front(c, e);
        if (e->pin++ == 0) {
            c->pinned++;
            c->pinned_bytes += e->size;
            ts->pinned++;
        }
        return e;
    }

    c->misses++;
    ts->misses++;
    void *data = NULL;
    size_t size = 0;
    if (!loader || loader(key, user, &data, &size) != 0) {
        c->load_fails++;
        ts->load_fails++;
        return NULL;
    }
    if (size == 0 || size > c->budget || !make_room(c, size)) {
        /* Oversized (can never fit) or only pinned entries remain. */
        c->rejects++;
        ts->rejects++;
        free_value(c, tag, data);
        return NULL;
    }

    e = entry_alloc(c);
    if (!e) {
        c->rejects++;
        ts->rejects++;
        free_value(c, tag, data);
        return NULL;
    }
    e->key  = key;
    e->tag  = tag;
    e->data = data;
    e->size = size;
    e->pin  = 1;
    lru_push_front(c, e);
    bucket_insert(c, e);
    c->count++;
    c->bytes += size;
    if (c->bytes > c->peak_bytes) c->peak_bytes = c->bytes;
    c->pinned++;
    c->pinned_bytes += size;
    c->inserts++;
    ts->count++;
    ts->bytes += size;
    if (ts->bytes > ts->peak_bytes) ts->peak_bytes = ts->bytes;
    ts->pinned++;
    ts->inserts++;
    maybe_grow(c);
    return e;
}

arc_cache_entry *arc_cache_acquire(arc_cache *c, arc_cache_key key,
                                   arc_cache_loader loader, void *user)
{
    return arc_cache_acquire_tagged(c, ARC_CACHE_TAG_ART, key, loader, user);
}

void arc_cache_release(arc_cache *c, arc_cache_entry *e)
{
    if (!c || !e || e->pin == 0) return;
    if (--e->pin == 0) {
        c->pinned--;
        c->pinned_bytes -= e->size;
        if (e->tag < ARC_CACHE_TAG_COUNT) {
            c->by_tag[e->tag].pinned--;
        }
    }
}

void *arc_cache_data(const arc_cache_entry *e, size_t *size_out)
{
    if (!e) { if (size_out) *size_out = 0; return NULL; }
    if (size_out) *size_out = e->size;
    return e->data;
}

uint32_t arc_cache_entry_tag(const arc_cache_entry *e)
{
    return e ? e->tag : 0;
}

int arc_cache_contains_tagged(const arc_cache *c, uint32_t tag,
                              arc_cache_key key)
{
    if (!c || tag >= ARC_CACHE_TAG_COUNT) return 0;
    return bucket_find(c, tag, key) != NULL;
}

int arc_cache_contains(const arc_cache *c, arc_cache_key key)
{
    return arc_cache_contains_tagged(c, ARC_CACHE_TAG_ART, key);
}

size_t arc_cache_trim(arc_cache *c)
{
    if (!c) return 0;
    size_t dropped = 0;
    struct arc_cache_entry *e = c->lru;
    while (e) {
        struct arc_cache_entry *prev = e->prev;
        if (e->pin == 0) { drop_entry(c, e); dropped++; }
        e = prev;
    }
    return dropped;
}

size_t arc_cache_trim_tag(arc_cache *c, uint32_t tag)
{
    if (!c || tag >= ARC_CACHE_TAG_COUNT) return 0;
    size_t dropped = 0;
    struct arc_cache_entry *e = c->lru;
    while (e) {
        struct arc_cache_entry *prev = e->prev;
        if (e->pin == 0 && e->tag == tag) { drop_entry(c, e); dropped++; }
        e = prev;
    }
    return dropped;
}

void arc_cache_get_stats(const arc_cache *c, arc_cache_stats *out)
{
    if (!out) return;
    if (!c) {
        memset(out, 0, sizeof *out);
        return;
    }
    out->hits       = c->hits;
    out->misses     = c->misses;
    out->evicts     = c->evicts;
    out->inserts    = c->inserts;
    out->rejects    = c->rejects;
    out->load_fails = c->load_fails;
    out->bytes      = c->bytes;
    out->peak_bytes = c->peak_bytes;
    out->budget     = c->budget;
    out->count      = c->count;
    out->pinned     = c->pinned;
    memcpy(out->by_tag, c->by_tag, sizeof out->by_tag);
}
