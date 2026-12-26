/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-043 synthetic stress: hammer the cache with many random keys and variably
 * sized blobs, proving (a) resident bytes and the peak never exceed the budget,
 * (b) the counters stay self-consistent, and (c) process RSS stays under
 * budget + a generous slack for fixed overhead (no leak / unbounded growth).
 * Runs under ASan/UBSan in the ci-asan preset. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "core/artcache.h"

#if defined(__linux__) || defined(__unix__)
#include <sys/resource.h>
#define HAVE_RUSAGE 1
#endif

/* AddressSanitizer inflates RSS with shadow memory + a freed-chunk quarantine,
 * so the numeric RSS bound is meaningless under it — but ASan catches leaks
 * exactly, so the loop below is still the real test there. Detect it to skip
 * only the numeric assertion. */
#if defined(__SANITIZE_ADDRESS__)
#define UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define UNDER_ASAN 1
#endif
#endif

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Deterministic PRNG (xorshift64*), so the run is reproducible across arches. */
static uint64_t rng_state = 0x243F6A8885A308D3ULL;
static uint64_t rng(void)
{
    uint64_t x = rng_state;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

/* Blob size is a deterministic function of the key (1..64 KiB), so the same key
 * always decodes to the same size — and all sizes are well under the budget. */
static size_t size_for(uint64_t id) { return 1024u * (1u + (size_t)(id % 64u)); }

static int ld(arc_cache_key k, void *u, void **out, size_t *sz)
{
    (void)u;
    size_t n = size_for(k.id);
    unsigned char *p = malloc(n);
    if (!p) return -1;
    memcpy(p, &k.id, sizeof k.id);
    *out = p;
    *sz  = n;
    return 0;
}

int main(void)
{
    const size_t budget = 8u * 1024u * 1024u; /* 8 MB */
    const uint64_t KEYSPACE = 100000;
    const uint64_t ITERS    = 300000;

    arc_cache *c = arc_cache_new(budget, NULL);
    EXPECT(c != NULL);
    if (!c) return 1;

    for (uint64_t i = 0; i < ITERS; i++) {
        arc_cache_key k = { rng() % KEYSPACE, (uint32_t)(rng() & 3u) };
        arc_cache_entry *e = arc_cache_acquire(c, k, ld, NULL);
        if (e) {
            /* Verify identity + hold a pin briefly (as a real frame would). */
            uint64_t got = 0;
            memcpy(&got, arc_cache_data(e, NULL), sizeof got);
            EXPECT(got == k.id);
            arc_cache_release(c, e);
        }
        if ((i & 0x3FFFu) == 0) {
            arc_cache_stats st; arc_cache_get_stats(c, &st);
            EXPECT(st.bytes <= budget);
            EXPECT(st.peak_bytes <= budget);
        }
    }

    arc_cache_stats st; arc_cache_get_stats(c, &st);
    EXPECT(st.bytes <= budget);
    EXPECT(st.peak_bytes <= budget);
    EXPECT(st.hits + st.misses == ITERS);
    EXPECT(st.inserts + st.load_fails + st.rejects == st.misses);
    EXPECT(st.evicts > 0);       /* the budget must have forced eviction */
    EXPECT(st.rejects == 0);     /* no blob is oversized here */
    EXPECT(st.pinned == 0);      /* every acquire was released */
    printf("stress: iters=%llu hits=%llu misses=%llu evicts=%llu resident=%.1f/%.0f MB\n",
           (unsigned long long)ITERS,
           (unsigned long long)st.hits, (unsigned long long)st.misses,
           (unsigned long long)st.evicts,
           (double)st.bytes / (1024.0 * 1024.0),
           (double)budget / (1024.0 * 1024.0));

    arc_cache_free(c);

#ifdef HAVE_RUSAGE
    /* RSS must reflect the budget, not the full keyspace: peak resident payload
     * is <= 8 MB, so with slack for the binary/libc/heap overhead the high-water
     * RSS stays well under budget + 64 MB (it would blow far past that — the
     * whole 100k keyspace at avg 33 KB ≈ 3 GB — if entries leaked instead of
     * being evicted). */
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        size_t rss = (size_t)ru.ru_maxrss * 1024u; /* KiB -> bytes on Linux */
        size_t cap = budget + 64u * 1024u * 1024u;
#ifndef UNDER_ASAN
        EXPECT(rss <= cap);
#endif
        printf("stress: peak_rss=%.1f MB (cap %.0f MB%s)\n",
               (double)rss / (1024.0 * 1024.0), (double)cap / (1024.0 * 1024.0),
#ifdef UNDER_ASAN
               ", not enforced under ASan"
#else
               ""
#endif
               );
    }
#endif

    if (fails) { printf("test_artcache_stress: %d failure(s)\n", fails); return 1; }
    printf("test_artcache_stress: OK\n");
    return 0;
}
