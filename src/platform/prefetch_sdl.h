/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_PREFETCH_SDL_H
#define ARCPORT_PREFETCH_SDL_H

#include <stddef.h>
#include <stdint.h>

#include "map/mapsource.h"

#define ARC_PREFETCH_DEFAULT_BUDGET (16u * 1024u * 1024u)
#define ARC_PREFETCH_QUEUE_CAP 128u
#define ARC_PREFETCH_CACHE_CAP 64u
#define ARC_PREFETCH_PATH_MAX 600u

typedef struct arc_prefetch arc_prefetch;
typedef struct arc_prefetch_stats {
    uint64_t enqueued;
    uint64_t dropped;
    uint64_t hits;
    uint64_t misses;
    uint64_t loaded;
    uint64_t evicted;
    size_t   cached_bytes;
} arc_prefetch_stats;

/* inner.read may run concurrently on the worker and the caller's thread.
 * Keep inner alive through arc_prefetch_free and finish using the wrapper
 * and its returned source before freeing it. */
arc_prefetch *arc_prefetch_new(arc_map_source inner, size_t budget_bytes);
void arc_prefetch_free(arc_prefetch *pf);
arc_map_source arc_prefetch_source(arc_prefetch *pf);
int arc_prefetch_enqueue(arc_prefetch *pf, const char *path);
void arc_prefetch_get_stats(arc_prefetch *pf, arc_prefetch_stats *out);

#endif /* ARCPORT_PREFETCH_SDL_H */
