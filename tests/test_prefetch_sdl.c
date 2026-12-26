/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/prefetch_sdl.h"
#include "map/maploader.h"

#include <SDL_timer.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); ++fails; \
} } while (0)

static const struct {
    const char *path;
    char bytes[10];
} files[] = {
    { "fixture\\first",  "0123456789" },
    { "fixture\\second", "abcdefghij" },
    { "fixture\\third",  "ABCDEFGHIJ" },
};

static int fixture_read(void *ctx, const char *path, void **data, size_t *size)
{
    atomic_uint *reads = ctx;
    atomic_fetch_add_explicit(reads, 1, memory_order_relaxed);
    *data = NULL;
    for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i) {
        if (strcmp(path, files[i].path) == 0) {
            *data = malloc(sizeof files[i].bytes);
            if (!*data) { return -1; }
            memcpy(*data, files[i].bytes, sizeof files[i].bytes);
            *size = sizeof files[i].bytes;
            return 0;
        }
    }
    return -1;
}

static int wait_loaded(arc_prefetch *pf, uint64_t count)
{
    Uint32 start = SDL_GetTicks();
    do {
        arc_prefetch_stats stats;
        arc_prefetch_get_stats(pf, &stats);
        if (stats.loaded >= count) { return 1; }
        SDL_Delay(2);
    } while (SDL_GetTicks() - start < 2000u);
    return 0;
}

static void expect_read(arc_map_source src, const char *path, size_t fixture_index)
{
    void *data = NULL;
    size_t size = 0;
    EXPECT(src.read(src.ctx, path, &data, &size) == 0);
    EXPECT(data && size == sizeof files[fixture_index].bytes &&
           memcmp(data, files[fixture_index].bytes, size) == 0);
    free(data);
}

static void test_hits_and_fallback(void)
{
    atomic_uint reads;
    atomic_init(&reads, 0);
    arc_map_source inner = { .ctx = &reads, .read = fixture_read };
    arc_prefetch *pf = arc_prefetch_new(inner, 0);
    EXPECT(pf != NULL);
    if (!pf) { return; }

    char oversized[ARC_PREFETCH_PATH_MAX + 1];
    memset(oversized, 'x', sizeof oversized - 1);
    oversized[sizeof oversized - 1] = '\0';
    EXPECT(arc_prefetch_enqueue(pf, oversized) == 0);
    EXPECT(arc_prefetch_enqueue(pf, files[0].path) == 1);
    EXPECT(arc_prefetch_enqueue(pf, "FIXTURE/First") == 0);
    EXPECT(arc_prefetch_enqueue(pf, files[1].path) == 1);
    int loaded = wait_loaded(pf, 2);
    EXPECT(loaded);
    if (loaded) {
        arc_map_source src = arc_prefetch_source(pf);
        arc_prefetch_stats stats;
        EXPECT(arc_prefetch_enqueue(pf, files[1].path) == 0);
        expect_read(src, "Fixture/FIRST", 0);
        expect_read(src, files[1].path, 1);
        arc_prefetch_get_stats(pf, &stats);
        EXPECT(stats.enqueued == 2 && stats.dropped == 0);
        EXPECT(stats.hits == 2 && stats.misses == 0 && stats.cached_bytes == 0);
        EXPECT(atomic_load_explicit(&reads, memory_order_relaxed) == 2);

        expect_read(src, files[2].path, 2);
        arc_prefetch_get_stats(pf, &stats);
        EXPECT(stats.hits == 2 && stats.misses == 1);
        EXPECT(atomic_load_explicit(&reads, memory_order_relaxed) == 3);
    }
    arc_prefetch_free(pf);
}

static void test_loader_prefetch_path(void)
{
    atomic_uint reads;
    atomic_init(&reads, 0);
    arc_map_source inner = { .ctx = &reads, .read = fixture_read };
    arc_prefetch *pf = arc_prefetch_new(inner, 0);
    EXPECT(pf != NULL);
    if (!pf) { return; }

    arc_map_source src = arc_prefetch_source(pf);
    arc_map_loader *loader = arc_map_loader_new(src, 0);
    EXPECT(loader != NULL);
    if (loader) {
        EXPECT(arc_map_loader_has_prefetch(loader) == 1);
        EXPECT(arc_map_loader_prefetch_path(loader, files[0].path) == 1);
        int loaded = wait_loaded(pf, 1);
        EXPECT(loaded);
        if (loaded) {
            arc_prefetch_stats stats;
            expect_read(src, files[0].path, 0);
            arc_prefetch_get_stats(pf, &stats);
            EXPECT(stats.hits >= 1 && stats.misses == 0);
        }
        arc_map_loader_free(loader);
    }
    arc_prefetch_free(pf);
}

static void test_budget_and_shutdown(void)
{
    const size_t budget = 16;
    atomic_uint reads;
    atomic_init(&reads, 0);
    arc_map_source inner = { .ctx = &reads, .read = fixture_read };
    arc_prefetch *pf = arc_prefetch_new(inner, budget);
    EXPECT(pf != NULL);
    if (!pf) { return; }

    arc_map_source src = arc_prefetch_source(pf);
    EXPECT(arc_prefetch_enqueue(pf, files[0].path) == 1);
    EXPECT(arc_prefetch_enqueue(pf, files[1].path) == 1);
    src.prefetch(src.ctx, files[2].path);
    int loaded = wait_loaded(pf, 3);
    EXPECT(loaded);
    if (loaded) {
        arc_prefetch_stats stats;
        expect_read(src, files[0].path, 0);
        arc_prefetch_get_stats(pf, &stats);
        EXPECT(stats.cached_bytes <= budget && stats.cached_bytes == sizeof files[2].bytes);
        EXPECT(stats.evicted == 2 && stats.hits == 0 && stats.misses == 1);
    }
    /* Leave the last prefetched buffer owned by the cache at shutdown. */
    arc_prefetch_free(pf);
}

int main(void)
{
    EXPECT(arc_prefetch_new((arc_map_source){0}, 0) == NULL);
    test_hits_and_fallback();
    test_loader_prefetch_path();
    test_budget_and_shutdown();
    return fails ? EXIT_FAILURE : EXIT_SUCCESS;
}
