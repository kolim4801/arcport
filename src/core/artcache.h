/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Engine-wide value-tagged decoded-asset LRU cache (B-043/B-058, D-034/D-047/D-075/D-080).
 *
 * A generic, format-agnostic cache of *decoded* assets (ART frames, map .sec
 * sectors, etc.) keyed by (tag, resolved VFS path id / hash, sub-key). It
 * realises the D-034/D-075 memory policy: one hard byte budget (~96 MB by
 * default) shared across value kinds, per-tag value destructors, lazy loads
 * (decode only on a miss, via a caller-supplied callback — the cache never
 * touches the VFS or any file format itself), least-recently-used eviction
 * across all tags when the budget is exceeded, and pinning so an in-use entry
 * of any tag is never evicted.
 *
 * It is deliberately independent of the ART/MES/PRO/SEC readers: each subsystem
 * registers its tag's value-free callback and passes a decode callback and
 * opaque context on acquire, so `arccore` compiles and links without format or
 * compression dependencies (preserving the D-033 binary size/NEEDED gate).
 *
 * Performance contract (R11, perf-budget.md):
 *   - lookup / insert / release are O(1) average (open hash table + intrusive
 *     doubly linked LRU list);
 *   - a cache HIT does zero heap work;
 *   - a MISS allocates only the decoded blob (via the loader) and, when no
 *     recycled slot is free, one small entry struct — "allocation only on miss";
 *   - eviction frees from the LRU end across all tags, skipping pinned entries.
 *
 * Not thread-safe; the engine drives it from the single sim/render thread. */
#ifndef ARCPORT_ARTCACHE_H
#define ARCPORT_ARTCACHE_H
#include <stddef.h>
#include <stdint.h>

typedef struct arc_cache arc_cache;
typedef struct arc_cache_entry arc_cache_entry;

/* Value kind tag (D-075/B-058). Entries of different tags live in the same
 * hash table and shared LRU list under one byte budget, with per-tag value
 * destructors and per-tag hit/miss/evict/byte counters. */
typedef enum {
    ARC_CACHE_TAG_ART    = 0, /* decoded ART frame blobs (arc_artres)       */
    ARC_CACHE_TAG_SECTOR = 1, /* decoded map .sec sectors (arc_map_loader)  */
    ARC_CACHE_TAG_SCRIPT = 2, /* parsed .scr tables (arc_scr_store, B-065d) */
    ARC_CACHE_TAG_DIALOG = 3, /* parsed .dlg tables (arc_dlg_store, B-065d) */
    ARC_CACHE_TAG_COUNT  = 4
} arc_cache_tag;

/* Cache key: an asset is (resolved VFS path id/hash, sub-key). The sub-key
 * distinguishes e.g. individual frames/rotations decoded from one ART file;
 * use 0 when an asset has no sub-parts. */
typedef struct {
    uint64_t id;
    uint32_t sub;
} arc_cache_key;

/* Decode callback (the "loader"). Called only on a miss. On success, set
 * *out_data to a heap-owned blob, *out_size to its byte size (> 0), and return
 * 0; the cache takes ownership and frees it (via the tag's value-free fn) on
 * eviction or teardown. Return nonzero to signal a decode failure (nothing is
 * cached). `user` is the per-call context passed to arc_cache_acquire*. */
typedef int (*arc_cache_loader)(arc_cache_key key, void *user,
                                void **out_data, size_t *out_size);

/* Frees a cached value produced by a loader. NULL => the cache uses libc
 * free(). Supply a custom fn when a value owns nested allocations. */
typedef void (*arc_cache_value_free)(void *data);

/* Per-tag counter breakdown (feeds --stats, B-042/B-058). */
typedef struct {
    uint64_t hits;        /* acquires served from residency for this tag    */
    uint64_t misses;      /* acquires that invoked the loader for this tag  */
    uint64_t evicts;      /* entries of this tag dropped by budget pressure */
    uint64_t inserts;     /* successful insertions for this tag             */
    uint64_t rejects;     /* loaded ok but could not fit for this tag       */
    uint64_t load_fails;  /* loader returned nonzero for this tag           */
    size_t   bytes;       /* resident payload bytes right now for this tag  */
    size_t   peak_bytes;  /* high-water mark of resident bytes for this tag */
    size_t   count;       /* resident entries right now for this tag        */
    size_t   pinned;      /* currently pinned entries for this tag          */
} arc_cache_tag_stats;

/* Counter snapshot (feeds --stats, B-042/B-058). */
typedef struct {
    uint64_t hits;        /* acquires served from residency                 */
    uint64_t misses;      /* acquires that invoked the loader               */
    uint64_t evicts;      /* entries dropped by budget pressure             */
    uint64_t inserts;     /* successful insertions (== misses - fails)      */
    uint64_t rejects;     /* loaded ok but could not fit (oversized/pinned) */
    uint64_t load_fails;  /* loader returned nonzero                        */
    size_t   bytes;       /* resident payload bytes right now               */
    size_t   peak_bytes;  /* high-water mark of resident payload bytes      */
    size_t   budget;      /* configured hard byte budget                    */
    size_t   count;       /* resident entries right now                     */
    size_t   pinned;      /* currently pinned entries                       */
    arc_cache_tag_stats by_tag[ARC_CACHE_TAG_COUNT];
} arc_cache_stats;

/* Default decoded-asset budget (D-034, perf-budget.md): ~96 MB. */
#define ARC_CACHE_DEFAULT_BUDGET ((size_t)96u * 1024u * 1024u)

/* Create a cache with a hard byte budget (must be > 0). free_fn sets the
 * destructor for ARC_CACHE_TAG_ART (NULL => free()). Other tags default to
 * free() until configured with arc_cache_set_tag_free(). Returns NULL on
 * allocation failure or budget == 0. */
arc_cache *arc_cache_new(size_t budget_bytes, arc_cache_value_free free_fn);

/* Register the value destructor for `tag` (0 <= tag < ARC_CACHE_TAG_COUNT).
 * NULL => libc free(). */
void arc_cache_set_tag_free(arc_cache *c, uint32_t tag,
                            arc_cache_value_free free_fn);

/* Free the cache and every resident value across all tags. All handles must
 * have been released first (otherwise a still-pinned value is freed and the
 * caller's pointer dangles). */
void arc_cache_free(arc_cache *c);

/* Acquire the value for (`tag`, `key`), decoding on a miss via `loader`
 * (`user` is its context). Returns a borrowed, PINNED handle, or NULL if `tag`
 * is out of range, the loader failed, or the decoded blob cannot fit the
 * shared budget (e.g. larger than the whole budget, or only pinned entries
 * remain). Each successful call adds one pin; pair it with exactly one
 * arc_cache_release(). The handle (and arc_cache_data pointer) stays valid
 * only while pinned. O(1) average. */
arc_cache_entry *arc_cache_acquire_tagged(arc_cache *c, uint32_t tag,
                                          arc_cache_key key,
                                          arc_cache_loader loader, void *user);

/* Convenience wrapper for ARC_CACHE_TAG_ART. */
arc_cache_entry *arc_cache_acquire(arc_cache *c, arc_cache_key key,
                                   arc_cache_loader loader, void *user);

/* Drop one pin from a handle. At pin 0 the entry becomes an eviction candidate
 * (it is NOT freed immediately; it stays cached until budget pressure evicts
 * it). O(1). */
void arc_cache_release(arc_cache *c, arc_cache_entry *e);

/* Borrowed payload pointer (and size, if size_out != NULL) of a held handle. */
void *arc_cache_data(const arc_cache_entry *e, size_t *size_out);

/* Tag of a held handle (or 0 if e == NULL). */
uint32_t arc_cache_entry_tag(const arc_cache_entry *e);

/* Non-mutating presence test: 1 if (`tag`, `key`) is resident. Does not touch
 * LRU order or counters. O(1) average. */
int arc_cache_contains_tagged(const arc_cache *c, uint32_t tag,
                              arc_cache_key key);

/* Convenience wrapper for ARC_CACHE_TAG_ART. */
int arc_cache_contains(const arc_cache *c, arc_cache_key key);

/* Drop every UNpinned entry across all tags (e.g. on a map transition —
 * "per-map working set released", perf-budget.md). Pinned entries of any tag
 * are kept. Returns the number dropped; these do NOT count as evicts (not
 * budget-driven). */
size_t arc_cache_trim(arc_cache *c);

/* Drop every UNpinned entry of a single `tag`, leaving other tags and pinned
 * entries untouched. Returns the number dropped; does NOT count as evicts. */
size_t arc_cache_trim_tag(arc_cache *c, uint32_t tag);

/* Snapshot the total and per-tag counters into *out. */
void arc_cache_get_stats(const arc_cache *c, arc_cache_stats *out);

#endif /* ARCPORT_ARTCACHE_H */
