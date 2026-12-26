/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/prefetch_sdl.h"

#include <SDL_mutex.h>
#include <SDL_thread.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int used;
    char path[ARC_PREFETCH_PATH_MAX];
    void *data;
    size_t size;
    uint64_t seq;
} prefetch_entry;

struct arc_prefetch {
    arc_map_source inner;
    size_t budget_bytes;
    SDL_mutex *mu;
    SDL_cond *cv;
    SDL_Thread *thread;
    int stop;

    char queue[ARC_PREFETCH_QUEUE_CAP][ARC_PREFETCH_PATH_MAX];
    size_t q_head, q_tail, q_count;
    char active_path[ARC_PREFETCH_PATH_MAX];

    prefetch_entry cache[ARC_PREFETCH_CACHE_CAP];
    size_t cache_count;
    uint64_t next_seq;
    arc_prefetch_stats stats;
};

static unsigned char key_char(unsigned char c)
{
    if (c == '/') { return '\\'; }
    if (c >= 'A' && c <= 'Z') { return (unsigned char)(c + ('a' - 'A')); }
    return c;
}

/* Match VFS keys while preserving the original spelling for inner.read. */
static int path_equal(const char *a, const char *b)
{
    while (*a && *b && key_char((unsigned char)*a) == key_char((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

/* Cache helpers require mu. */
static prefetch_entry *cache_find(arc_prefetch *pf, const char *path)
{
    for (size_t i = 0; i < ARC_PREFETCH_CACHE_CAP; ++i) {
        prefetch_entry *entry = &pf->cache[i];
        if (entry->used && path_equal(entry->path, path)) { return entry; }
    }
    return NULL;
}

static void cache_remove(arc_prefetch *pf, prefetch_entry *entry)
{
    pf->stats.cached_bytes -= entry->size;
    --pf->cache_count;
    *entry = (prefetch_entry){0};
}

static void cache_evict_oldest(arc_prefetch *pf)
{
    prefetch_entry *oldest = NULL;
    for (size_t i = 0; i < ARC_PREFETCH_CACHE_CAP; ++i) {
        prefetch_entry *entry = &pf->cache[i];
        if (entry->used && (!oldest || entry->seq < oldest->seq)) { oldest = entry; }
    }
    free(oldest->data);
    cache_remove(pf, oldest);
    ++pf->stats.evicted;
}

static int SDLCALL prefetch_worker(void *arg)
{
    arc_prefetch *pf = arg;
    for (;;) {
        char path[ARC_PREFETCH_PATH_MAX];
        SDL_LockMutex(pf->mu);
        while (!pf->stop && pf->q_count == 0) {
            SDL_CondWait(pf->cv, pf->mu);
        }
        if (pf->stop) {
            SDL_UnlockMutex(pf->mu);
            return 0;
        }
        strcpy(path, pf->queue[pf->q_head]);
        pf->q_head = (pf->q_head + 1) % ARC_PREFETCH_QUEUE_CAP;
        --pf->q_count;
        if (cache_find(pf, path)) {
            SDL_UnlockMutex(pf->mu);
            continue;
        }
        strcpy(pf->active_path, path);
        SDL_UnlockMutex(pf->mu);

        void *data = NULL;
        size_t size = 0;
        int rc = pf->inner.read(pf->inner.ctx, path, &data, &size);

        SDL_LockMutex(pf->mu);
        pf->active_path[0] = '\0';
        if (pf->stop || rc != 0 || !data || size > pf->budget_bytes || cache_find(pf, path)) {
            SDL_UnlockMutex(pf->mu);
            free(data);
            continue;
        }
        while (pf->cache_count == ARC_PREFETCH_CACHE_CAP ||
               pf->stats.cached_bytes > pf->budget_bytes - size) {
            cache_evict_oldest(pf);
        }
        prefetch_entry *entry = pf->cache;
        while (entry->used) { ++entry; }
        entry->used = 1;
        strcpy(entry->path, path);
        entry->data = data;
        entry->size = size;
        entry->seq = pf->next_seq++;
        ++pf->cache_count;
        pf->stats.cached_bytes += size;
        ++pf->stats.loaded;
        SDL_UnlockMutex(pf->mu);
    }
}

int arc_prefetch_enqueue(arc_prefetch *pf, const char *path)
{
    if (!pf || !path || !path[0] || strlen(path) >= ARC_PREFETCH_PATH_MAX) { return 0; }

    SDL_LockMutex(pf->mu);
    if (pf->stop || cache_find(pf, path) || path_equal(pf->active_path, path)) {
        SDL_UnlockMutex(pf->mu);
        return 0;
    }
    for (size_t i = 0; i < pf->q_count; ++i) {
        size_t slot = (pf->q_head + i) % ARC_PREFETCH_QUEUE_CAP;
        if (path_equal(pf->queue[slot], path)) {
            SDL_UnlockMutex(pf->mu);
            return 0;
        }
    }
    if (pf->q_count == ARC_PREFETCH_QUEUE_CAP) {
        ++pf->stats.dropped;
        SDL_UnlockMutex(pf->mu);
        return 0;
    }
    strcpy(pf->queue[pf->q_tail], path);
    pf->q_tail = (pf->q_tail + 1) % ARC_PREFETCH_QUEUE_CAP;
    ++pf->q_count;
    ++pf->stats.enqueued;
    SDL_CondSignal(pf->cv);
    SDL_UnlockMutex(pf->mu);
    return 1;
}

static int prefetch_read(void *ctx, const char *path, void **data, size_t *size)
{
    arc_prefetch *pf = ctx;
    SDL_LockMutex(pf->mu);
    prefetch_entry *entry = path ? cache_find(pf, path) : NULL;
    if (entry) {
        *data = entry->data;
        *size = entry->size;
        cache_remove(pf, entry);
        ++pf->stats.hits;
        SDL_UnlockMutex(pf->mu);
        return 0;
    }
    ++pf->stats.misses;
    SDL_UnlockMutex(pf->mu);
    return pf->inner.read(pf->inner.ctx, path, data, size);
}

static int prefetch_resolve(void *ctx, const char *glob, char *out, size_t outlen)
{
    arc_prefetch *pf = ctx;
    if (!pf->inner.resolve) { return -1; }
    return pf->inner.resolve(pf->inner.ctx, glob, out, outlen);
}

static int prefetch_exists(void *ctx, const char *path)
{
    arc_prefetch *pf = ctx;
    if (!pf->inner.exists) { return -1; }
    return pf->inner.exists(pf->inner.ctx, path);
}

static void prefetch_hint(void *ctx, const char *path)
{
    (void)arc_prefetch_enqueue(ctx, path);
}

arc_prefetch *arc_prefetch_new(arc_map_source inner, size_t budget_bytes)
{
#if !defined(__unix__) && !defined(__APPLE__) && !defined(_WIN32)
    (void)inner;
    (void)budget_bytes;
    return NULL;
#endif
    if (!inner.read) { return NULL; }
    arc_prefetch *pf = calloc(1, sizeof *pf);
    if (!pf) { return NULL; }

    pf->inner = inner;
    pf->budget_bytes = budget_bytes ? budget_bytes : ARC_PREFETCH_DEFAULT_BUDGET;
    pf->mu = SDL_CreateMutex();
    if (pf->mu) { pf->cv = SDL_CreateCond(); }
    if (pf->cv) { pf->thread = SDL_CreateThread(prefetch_worker, "arc-prefetch", pf); }
    if (!pf->thread) {
        arc_prefetch_free(pf);
        return NULL;
    }
    return pf;
}

void arc_prefetch_free(arc_prefetch *pf)
{
    if (!pf) { return; }
    if (pf->thread) {
        SDL_LockMutex(pf->mu);
        pf->stop = 1;
        SDL_CondBroadcast(pf->cv);
        SDL_UnlockMutex(pf->mu);
        SDL_WaitThread(pf->thread, NULL);
    }
    for (size_t i = 0; i < ARC_PREFETCH_CACHE_CAP; ++i) {
        free(pf->cache[i].data);
    }
    if (pf->cv) { SDL_DestroyCond(pf->cv); }
    if (pf->mu) { SDL_DestroyMutex(pf->mu); }
    free(pf);
}

arc_map_source arc_prefetch_source(arc_prefetch *pf)
{
    if (!pf) { return (arc_map_source){0}; }
    return (arc_map_source){
        .ctx = pf,
        .read = prefetch_read,
        .resolve = pf->inner.resolve ? prefetch_resolve : NULL,
        .exists  = pf->inner.exists  ? prefetch_exists  : NULL,
        .prefetch = prefetch_hint,
    };
}

void arc_prefetch_get_stats(arc_prefetch *pf, arc_prefetch_stats *out)
{
    if (!pf || !out) { return; }
    SDL_LockMutex(pf->mu);
    *out = pf->stats;
    SDL_UnlockMutex(pf->mu);
}
