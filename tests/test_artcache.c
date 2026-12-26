/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-043 decoded-art LRU cache tests: LRU order, budget eviction, oversized
 * rejection, pin/unpin protection, hash collisions / sub-key distinctness,
 * trim, and the stat counters. ASan-clean (no leaks: every acquire is
 * released; teardown frees the rest). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/artcache.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* A loader whose produced blob size and failure mode come from a context, so
 * tests can control sizes per acquire. The blob's first 8 bytes carry the key
 * id for identity checks. */
typedef struct { size_t size; int fail; uint64_t calls; } loader_ctx;

static int ld(arc_cache_key k, void *u, void **out, size_t *sz)
{
    loader_ctx *c = u;
    c->calls++;
    if (c->fail) return -1;
    size_t n = c->size;
    unsigned char *p = malloc(n ? n : 1);
    if (!p) return -1;
    if (n >= sizeof k.id) memcpy(p, &k.id, sizeof k.id);
    *out = p;
    *sz  = n;
    return 0;
}

static arc_cache_key K(uint64_t id, uint32_t sub) { arc_cache_key k = { id, sub }; return k; }

/* Acquire, assert it decoded the right id, then release — a transient touch. */
static void warm(arc_cache *c, loader_ctx *lc, uint64_t id)
{
    arc_cache_entry *e = arc_cache_acquire(c, K(id, 0), ld, lc);
    EXPECT(e != NULL);
    if (e) {
        uint64_t got = 0;
        memcpy(&got, arc_cache_data(e, NULL), sizeof got);
        EXPECT(got == id);
        arc_cache_release(c, e);
    }
}

#define S 1024u /* uniform entry size for the ordering tests */

static void test_budget_evict(void)
{
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new(2 * S, NULL); /* holds two entries */
    warm(c, &lc, 1);
    warm(c, &lc, 2);
    warm(c, &lc, 3); /* evicts the LRU (id 1) */

    arc_cache_stats st;
    arc_cache_get_stats(c, &st);
    EXPECT(st.count == 2);
    EXPECT(st.bytes == 2 * S);
    EXPECT(st.evicts == 1);
    EXPECT(st.misses == 3 && st.inserts == 3 && st.hits == 0);
    EXPECT(!arc_cache_contains(c, K(1, 0)));
    EXPECT(arc_cache_contains(c, K(2, 0)));
    EXPECT(arc_cache_contains(c, K(3, 0)));
    arc_cache_free(c);
}

static void test_lru_order(void)
{
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new(3 * S, NULL);
    warm(c, &lc, 1);
    warm(c, &lc, 2);
    warm(c, &lc, 3);     /* MRU->LRU: 3,2,1 */
    warm(c, &lc, 1);     /* touch 1 -> MRU->LRU: 1,3,2 */
    warm(c, &lc, 4);     /* evicts LRU == 2 */

    EXPECT(arc_cache_contains(c, K(1, 0)));
    EXPECT(!arc_cache_contains(c, K(2, 0)));
    EXPECT(arc_cache_contains(c, K(3, 0)));
    EXPECT(arc_cache_contains(c, K(4, 0)));

    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.evicts == 1);
    EXPECT(st.hits == 1); /* the touch of id 1 */
    arc_cache_free(c);
}

static void test_hit(void)
{
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new(4 * S, NULL);
    arc_cache_entry *a1 = arc_cache_acquire(c, K(7, 0), ld, &lc);
    arc_cache_entry *a2 = arc_cache_acquire(c, K(7, 0), ld, &lc); /* hit, same entry */
    EXPECT(a1 == a2);
    EXPECT(lc.calls == 1); /* loader ran once */
    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.hits == 1 && st.misses == 1 && st.pinned == 1);
    arc_cache_release(c, a1);
    arc_cache_release(c, a2);
    arc_cache_get_stats(c, &st);
    EXPECT(st.pinned == 0);
    arc_cache_free(c);
}

static void test_oversize_reject(void)
{
    loader_ctx lc = { 2 * S, 0, 0 };          /* blob bigger than the budget */
    arc_cache *c = arc_cache_new(S, NULL);
    arc_cache_entry *e = arc_cache_acquire(c, K(1, 0), ld, &lc);
    EXPECT(e == NULL);
    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.rejects == 1 && st.count == 0 && st.bytes == 0);

    /* A zero-size load is also rejected (contract requires size > 0). */
    lc.size = 0;
    EXPECT(arc_cache_acquire(c, K(2, 0), ld, &lc) == NULL);
    arc_cache_get_stats(c, &st);
    EXPECT(st.rejects == 2 && st.count == 0);

    /* A loader failure is distinct from a reject. */
    lc.fail = 1;
    EXPECT(arc_cache_acquire(c, K(3, 0), ld, &lc) == NULL);
    arc_cache_get_stats(c, &st);
    EXPECT(st.load_fails == 1 && st.rejects == 2);
    arc_cache_free(c);
}

static void test_pin_protects(void)
{
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new(2 * S, NULL);
    arc_cache_entry *pinned = arc_cache_acquire(c, K(1, 0), ld, &lc); /* stays pinned */
    warm(c, &lc, 2);                                                  /* unpinned */
    /* Budget full (1 pinned + 1 unpinned). Acquiring a third must evict the
     * UNpinned id 2, never the pinned id 1 — even though id 1 is older. */
    warm(c, &lc, 3);
    EXPECT(arc_cache_contains(c, K(1, 0)));
    EXPECT(!arc_cache_contains(c, K(2, 0)));
    EXPECT(arc_cache_contains(c, K(3, 0)));

    /* Release id 1; now it is evictable and the next insert reclaims it. */
    arc_cache_release(c, pinned);
    warm(c, &lc, 4);
    EXPECT(!arc_cache_contains(c, K(1, 0)));
    EXPECT(arc_cache_contains(c, K(3, 0)) || arc_cache_contains(c, K(4, 0)));
    arc_cache_free(c);
}

static void test_all_pinned_cannot_fit(void)
{
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new(2 * S, NULL);
    arc_cache_entry *a = arc_cache_acquire(c, K(1, 0), ld, &lc);
    arc_cache_entry *b = arc_cache_acquire(c, K(2, 0), ld, &lc);
    /* Both pinned, budget full: a third cannot make room and is rejected. */
    EXPECT(arc_cache_acquire(c, K(3, 0), ld, &lc) == NULL);
    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.rejects == 1 && st.evicts == 0 && st.count == 2);
    arc_cache_release(c, a);
    arc_cache_release(c, b);
    arc_cache_free(c);
}

static void test_failed_admission_evicts_nothing(void)
{
    /* 3S budget, 2S pinned, 1S unpinned: a 2S miss can never fit, so it must
     * be rejected WITHOUT evicting the resident unpinned entry (CR #17). */
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new(3 * S, NULL);
    arc_cache_entry *a = arc_cache_acquire(c, K(1, 0), ld, &lc);
    arc_cache_entry *b = arc_cache_acquire(c, K(2, 0), ld, &lc);
    warm(c, &lc, 3);
    lc.size = 2 * S;
    EXPECT(arc_cache_acquire(c, K(4, 0), ld, &lc) == NULL);
    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.rejects == 1 && st.evicts == 0 && st.count == 3);
    EXPECT(arc_cache_contains(c, K(3, 0)));
    /* Once one pin is released the same 2S value fits (evicting 1 + 3). */
    arc_cache_release(c, a);
    arc_cache_entry *d = arc_cache_acquire(c, K(4, 0), ld, &lc);
    EXPECT(d != NULL);
    EXPECT(arc_cache_contains(c, K(2, 0)) && arc_cache_contains(c, K(4, 0)));
    arc_cache_release(c, d);
    arc_cache_release(c, b);
    arc_cache_free(c);
}

static void test_evict_skips_pinned_run(void)
{
    /* Many pinned entries at the LRU end, then unpinned ones: one large miss
     * evicts all unpinned entries in a single pass and keeps every pin. */
    enum { P = 50, U = 50 };
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new((P + U) * S, NULL);
    arc_cache_entry *pins[P];
    for (int i = 0; i < P; i++) pins[i] = arc_cache_acquire(c, K((uint64_t)i + 1, 0), ld, &lc);
    for (int i = 0; i < U; i++) warm(c, &lc, (uint64_t)(P + i + 1));
    lc.size = U * S;
    arc_cache_entry *big = arc_cache_acquire(c, K(999, 0), ld, &lc);
    EXPECT(big != NULL);
    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.evicts == U && st.count == P + 1 && st.bytes == (P + U) * S);
    for (int i = 0; i < P; i++) EXPECT(arc_cache_contains(c, K((uint64_t)i + 1, 0)));
    arc_cache_release(c, big);
    for (int i = 0; i < P; i++) arc_cache_release(c, pins[i]);
    arc_cache_free(c);
}

static void test_collisions_and_subkeys(void)
{
    loader_ctx lc = { 64, 0, 0 };
    arc_cache *c = arc_cache_new(1u << 20, NULL); /* 1 MB: holds all below */
    enum { N = 600 };
    /* Many distinct ids force bucket chaining + table growth. */
    for (uint64_t i = 0; i < N; i++) warm(c, &lc, i + 1);
    for (uint64_t i = 0; i < N; i++) EXPECT(arc_cache_contains(c, K(i + 1, 0)));
    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.count == N && st.evicts == 0);

    /* Same id, different sub-key => distinct entries. */
    arc_cache_entry *f0 = arc_cache_acquire(c, K(999, 0), ld, &lc);
    arc_cache_entry *f1 = arc_cache_acquire(c, K(999, 1), ld, &lc);
    EXPECT(f0 && f1 && f0 != f1);
    EXPECT(arc_cache_contains(c, K(999, 0)) && arc_cache_contains(c, K(999, 1)));
    arc_cache_release(c, f0);
    arc_cache_release(c, f1);
    arc_cache_free(c);
}

static void test_trim(void)
{
    loader_ctx lc = { S, 0, 0 };
    arc_cache *c = arc_cache_new(8 * S, NULL);
    arc_cache_entry *keep = arc_cache_acquire(c, K(1, 0), ld, &lc); /* pinned */
    warm(c, &lc, 2);
    warm(c, &lc, 3);
    size_t dropped = arc_cache_trim(c); /* drops the two unpinned, keeps id 1 */
    EXPECT(dropped == 2);
    EXPECT(arc_cache_contains(c, K(1, 0)));
    EXPECT(!arc_cache_contains(c, K(2, 0)) && !arc_cache_contains(c, K(3, 0)));
    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.count == 1 && st.bytes == S && st.evicts == 0); /* trim != evict */
    arc_cache_release(c, keep);
    arc_cache_free(c);
}

static uint64_t g_art_frees;
static uint64_t g_sec_frees;

static void count_art_free(void *p) { g_art_frees++; free(p); }
static void count_sec_free(void *p) { g_sec_frees++; free(p); }

static void test_mixed_tags(void)
{
    g_art_frees = 0;
    g_sec_frees = 0;
    loader_ctx lc_art = { S, 0, 0 };
    loader_ctx lc_sec = { S, 0, 0 };

    /* 3*S shared budget across ARC_CACHE_TAG_ART and ARC_CACHE_TAG_SECTOR. */
    arc_cache *c = arc_cache_new(3 * S, count_art_free);
    arc_cache_set_tag_free(c, ARC_CACHE_TAG_SECTOR, count_sec_free);

    /* Same (id, sub) under different tags are distinct entries. */
    arc_cache_entry *a1 = arc_cache_acquire_tagged(c, ARC_CACHE_TAG_ART, K(1, 0), ld, &lc_art);
    arc_cache_entry *s1 = arc_cache_acquire_tagged(c, ARC_CACHE_TAG_SECTOR, K(1, 0), ld, &lc_sec);
    EXPECT(a1 && s1 && a1 != s1);
    EXPECT(arc_cache_entry_tag(a1) == ARC_CACHE_TAG_ART);
    EXPECT(arc_cache_entry_tag(s1) == ARC_CACHE_TAG_SECTOR);
    EXPECT(arc_cache_contains_tagged(c, ARC_CACHE_TAG_ART, K(1, 0)));
    EXPECT(arc_cache_contains_tagged(c, ARC_CACHE_TAG_SECTOR, K(1, 0)));

    /* Release a1, keep s1 pinned; insert two more ART entries -> a1 is evicted,
     * pinned s1 is never evicted. */
    arc_cache_release(c, a1);
    arc_cache_entry *a2 = arc_cache_acquire_tagged(c, ARC_CACHE_TAG_ART, K(2, 0), ld, &lc_art);
    arc_cache_release(c, a2);
    arc_cache_entry *a3 = arc_cache_acquire_tagged(c, ARC_CACHE_TAG_ART, K(3, 0), ld, &lc_art);
    arc_cache_release(c, a3);

    EXPECT(!arc_cache_contains_tagged(c, ARC_CACHE_TAG_ART, K(1, 0)));
    EXPECT(arc_cache_contains_tagged(c, ARC_CACHE_TAG_SECTOR, K(1, 0)));
    EXPECT(g_art_frees == 1 && g_sec_frees == 0);

    /* Now pin a3 (ART), unpin s1 (SECTOR), and insert s2 + s3 -> s1 and a2 are
     * evicted across tags while pinned a3 stays resident. */
    a3 = arc_cache_acquire_tagged(c, ARC_CACHE_TAG_ART, K(3, 0), ld, &lc_art);
    arc_cache_release(c, s1);
    arc_cache_entry *s2 = arc_cache_acquire_tagged(c, ARC_CACHE_TAG_SECTOR, K(2, 0), ld, &lc_sec);
    arc_cache_release(c, s2);
    arc_cache_entry *s3 = arc_cache_acquire_tagged(c, ARC_CACHE_TAG_SECTOR, K(3, 0), ld, &lc_sec);
    arc_cache_release(c, s3);

    EXPECT(arc_cache_contains_tagged(c, ARC_CACHE_TAG_ART, K(3, 0)));
    EXPECT(!arc_cache_contains_tagged(c, ARC_CACHE_TAG_SECTOR, K(1, 0)));
    EXPECT(!arc_cache_contains_tagged(c, ARC_CACHE_TAG_ART, K(2, 0)));
    EXPECT(g_art_frees == 2 && g_sec_frees == 1);

    arc_cache_stats st;
    arc_cache_get_stats(c, &st);
    EXPECT(st.bytes <= st.budget && st.peak_bytes <= st.budget);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].evicts == 2);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].evicts == 1);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].bytes == S);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].bytes == 2 * S);

    /* Error entries of either tag are not cached as OK. */
    lc_art.fail = 1;
    lc_sec.fail = 1;
    EXPECT(arc_cache_acquire_tagged(c, ARC_CACHE_TAG_ART, K(99, 0), ld, &lc_art) == NULL);
    EXPECT(arc_cache_acquire_tagged(c, ARC_CACHE_TAG_SECTOR, K(99, 0), ld, &lc_sec) == NULL);
    EXPECT(!arc_cache_contains_tagged(c, ARC_CACHE_TAG_ART, K(99, 0)));
    EXPECT(!arc_cache_contains_tagged(c, ARC_CACHE_TAG_SECTOR, K(99, 0)));
    arc_cache_get_stats(c, &st);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].load_fails == 1);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].load_fails == 1);

    /* Transition trim drops unpinned entries of both tags while keeping pinned a3. */
    size_t dropped = arc_cache_trim(c);
    EXPECT(dropped == 2);
    arc_cache_get_stats(c, &st);
    EXPECT(st.by_tag[ARC_CACHE_TAG_SECTOR].bytes == 0);
    EXPECT(st.by_tag[ARC_CACHE_TAG_ART].bytes == S);
    arc_cache_release(c, a3);
    EXPECT(arc_cache_trim(c) == 1);
    arc_cache_get_stats(c, &st);
    EXPECT(st.bytes == 0 && st.count == 0);

    arc_cache_free(c);
}

static void test_edge(void)
{
    EXPECT(arc_cache_new(0, NULL) == NULL); /* zero budget rejected */
    arc_cache_free(NULL);                   /* NULL-safe */
}

int main(void)
{
    test_budget_evict();
    test_lru_order();
    test_hit();
    test_oversize_reject();
    test_pin_protects();
    test_all_pinned_cannot_fit();
    test_failed_admission_evicts_nothing();
    test_evict_skips_pinned_run();
    test_collisions_and_subkeys();
    test_trim();
    test_mixed_tags();
    test_edge();
    if (fails) { printf("test_artcache: %d failure(s)\n", fails); return 1; }
    printf("test_artcache: OK\n");
    return 0;
}
