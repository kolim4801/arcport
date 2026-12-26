/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Live decoded-ART resource cache (B-058, D-034/D-047/D-080).
 *
 * This is the box-side wire-up of the generic decoded-asset LRU cache
 * (arc_cache, src/core/artcache.c) to the ART reader (arc_art, src/fmt/art.c)
 * for the map/scene renderer path:
 *
 *   - loader  = a file source read (map source / VFS, the same arc_map_source
 *               the map loader uses, src/map/mapsource.h) + an ART decode:
 *               arc_art_open() then arc_art_decode_frame() of ONE frame into a
 *               ready-to-blit ARGB8888 blob (palette already applied);
 *   - key     = (hash(art path), frame): one cache entry per decoded frame.
 *               The sub-key is the frame's FILE-ORDER index per art.h — the
 *               rotation/frame interleave (SA-02 spike A6) is unsettled, so a
 *               single file-order index stands in for "frame/rotation";
 *   - residency: a visible-set PASS pins every frame it touches for the
 *               duration of compositing (pin-on-acquire, so an in-use frame is
 *               never evicted mid-pass) and releases them at view_end; the LRU
 *               keeps the recently-visible working set resident across frames,
 *               budget pressure evicts the coldest;
 *   - transition: release the whole working set + arc_cache_trim() (D-034,
 *               the SAME hook the map loader uses on a map change) so resident
 *               bytes return to the pre-view baseline.
 *
 * The decode (a cache MISS) is the only allocation path; a HIT does no heap
 * work and the per-frame query path (arc_artres_use on a resident, already
 * pinned frame) touches only the small fixed pass array — no heap in the hot
 * path (R11, perf-budget.md).
 *
 * Budget: a hard byte budget sizes the decoded-art residency; it defaults to
 * ARC_CACHE_DEFAULT_BUDGET (96 MB, D-034) and is configurable (CLI --art-budget,
 * see src/main.c). Tuning the budget against real VIM1S sector art so --stats
 * shows a healthy hit rate with bounded evicts and peak RSS within the D-034
 * target stays OPEN in B-058 (needs real data + on-device measurement, B-048).
 *
 * Not thread-safe; driven from the single sim/render thread (like arc_cache). */
#ifndef ARCPORT_ART_ARTRES_H
#define ARCPORT_ART_ARTRES_H

#include <stddef.h>
#include <stdint.h>

#include "core/artcache.h" /* arc_cache, arc_cache_stats */
#include "fmt/art.h"       /* arc_art, arc_art_frame */
#include "map/mapsource.h" /* arc_map_source: read-by-path file source */

typedef struct arc_artres arc_artres;
typedef struct parsed_art arc_artres_parsed;

/* Create a resource cache reading .art files through `src` (its .read must stay
 * valid for the cache's lifetime). budget_bytes == 0 uses ARC_CACHE_DEFAULT_
 * BUDGET. `palette_slot` (0..3) selects which ART palette a frame is decoded
 * with; if that slot is absent the first present slot is used. Returns NULL on
 * a bad source or allocation failure. */
arc_artres *arc_artres_new(arc_map_source src, size_t budget_bytes, int palette_slot);

/* Create an ART resource manager backed by an external engine-wide `cache`
 * (D-075/B-058: shared with `arc_map_loader` under ARC_CACHE_TAG_ART). Does
 * NOT take ownership of `cache` (`arc_artres_free` releases pins and trims
 * unpinned ARC_CACHE_TAG_ART entries without freeing `cache`). */
arc_artres *arc_artres_new_with_cache(arc_map_source src, arc_cache *cache,
                                      int palette_slot);

void        arc_artres_free(arc_artres *ar);

/* Underlying LRU cache (owned or borrowed). */
arc_cache  *arc_artres_cache(arc_artres *ar);

/* ---- visible-set pass (pin what is visible) ---------------------------------
 * Bracket the frames drawn this present frame between view_begin and view_end.
 * Every arc_artres_use() in between pins the frame it returns so it cannot be
 * evicted while the renderer is compositing; view_end releases them all. */
void arc_artres_view_begin(arc_artres *ar);

/* Fetch frame `frame` (file order) of the .art at `art_path`, decoding+caching
 * on a miss. The parsed `arc_art` (header + frame table + palette) is cached
 * per ART resource on first load so subsequent frame draws or re-decodes never
 * reparse the file. Returns a borrowed pointer to width*height ARGB8888 pixels
 * (and the dimensions via the out params), valid until arc_artres_view_end() /
 * arc_artres_transition() / arc_artres_free(). Returns NULL when the file is
 * absent, the ART is malformed, the frame is out of range, the decoded frame
 * cannot fit the budget, or the per-pass pin array is full (counted in the
 * cache stats as load_fails / rejects). */
const uint32_t *arc_artres_use(arc_artres *ar, const char *art_path,
                               uint32_t frame, uint32_t *w_out, uint32_t *h_out);

/* Variant of arc_artres_use() with an explicit per-object ART palette slot
 * (0..3, e.g. from AID bits 4..5). Falls back to ar->palette_slot / first
 * present palette slot if the requested slot is absent or out of range. */
const uint32_t *arc_artres_use_pal(arc_artres *ar, const char *art_path,
                                   uint32_t frame, int palette_slot,
                                   uint32_t *w_out, uint32_t *h_out);

/* Palette variant with precomputed nontransparent half-open row bounds (h
 * entries), sharing the pixels' borrowed lifetime. pal_id >= 4 selects the
 * configured default. Any output may be NULL; failure clears all outputs.
 * has_partial_alpha reports any alpha in 1..254; spans_solid means every pixel
 * inside every nonempty span is opaque (no transparent holes or partial alpha).
 * For widths above UINT16_MAX the bounds are NULL: blit the full rows instead. */
const uint32_t *arc_artres_use_pal_spans(arc_artres *ar, const char *path,
                                         uint32_t frame, uint8_t pal_id,
                                         uint32_t *out_w, uint32_t *out_h,
                                         const uint16_t **out_x0,
                                         const uint16_t **out_x1,
                                         int *out_partial_alpha,
                                         int *out_spans_solid);

/* Span variant for a live parsed handle borrowed from `ar`. Uses its cached
 * path ID and shares the output and pixel lifetime of use_pal_spans. */
const uint32_t *arc_artres_use_parsed_spans(arc_artres *ar,
                                           const arc_artres_parsed *pa,
                                           uint32_t frame, uint8_t pal_id,
                                           uint32_t *out_w, uint32_t *out_h,
                                           const uint16_t **out_x0,
                                           const uint16_t **out_x1,
                                           int *out_partial_alpha,
                                           int *out_spans_solid);

/* Release every frame pinned since view_begin. Idempotent. */
void arc_artres_view_end(arc_artres *ar);

/* Map transition (D-034): release any open pass, clear cached parsed_art
 * headers, and call arc_cache_trim so the whole unpinned working set (across
 * tags when sharing an engine-wide cache) is dropped and resident bytes return
 * to baseline. Returns the number of cache entries dropped by the trim. */
size_t arc_artres_transition(arc_artres *ar);

/* ---- observability (tests / --stats) ---- */
void   arc_artres_cache_stats(const arc_artres *ar, arc_cache_stats *out);
size_t arc_artres_pinned(const arc_artres *ar); /* frames pinned by the open pass */

/* Total number of times an ART resource was parsed via arc_art_open() since
 * creation. Reusing frames (or decoding other frames / re-decoding evicted
 * frames) of an already-parsed ART resource does not increment this counter. */
uint64_t arc_artres_parse_count(const arc_artres *ar);

/* Number of distinct ART resources whose parsed `arc_art` header + frame table
 * are currently cached. */
size_t arc_artres_parsed_count(const arc_artres *ar);

/* Borrowed pointer to the cached parsed `arc_art` for `art_path`, or NULL if
 * not cached. */
const arc_art *arc_artres_parsed_art(const arc_artres *ar, const char *art_path);

/* Ensure the ART resource at `art_path` is parsed and cached in memory.
 * Returns borrowed pointer to parsed `arc_art`, or NULL if the file cannot be read/parsed. */
const arc_art *arc_artres_touch(arc_artres *ar, const char *art_path);

/* Ensure the ART is parsed and return a borrowed handle, or NULL on failure.
 * The handle and its arc_art are valid until the next arc_artres_touch*(),
 * arc_artres_use*(), or frame metrics/dims query on `ar` for a different
 * path, or until arc_artres_transition() or arc_artres_free(). Loading a
 * different path can grow the parsed table and invalidate its pointers. */
const arc_artres_parsed *arc_artres_touch_parsed(arc_artres *ar, const char *art_path);

/* Accessors for a live parsed handle. A NULL handle yields NULL or 0. */
const arc_art *arc_artres_parsed_get_art(const arc_artres_parsed *pa);
uint64_t arc_artres_parsed_id(const arc_artres_parsed *pa);

/* Read metrics from a live parsed handle. Any output may be NULL. Returns 0
 * on success, or -1 for an invalid frame or handle, leaving outputs intact. */
int arc_artres_parsed_frame_metrics(const arc_artres_parsed *pa, uint32_t frame,
                                    uint32_t *w_out, uint32_t *h_out,
                                    int32_t *cx_out, int32_t *cy_out);

/* Borrowed pointer to the cached frame-header table (`*count_out` entries) for
 * `art_path`, or NULL if not cached. */
const arc_art_frame *arc_artres_parsed_frames(const arc_artres *ar,
                                              const char *art_path,
                                              uint32_t *count_out);

/* Query width and height of an ART frame without pinning or decoding pixel data.
 * If the ART resource header is already parsed, reads dimensions directly.
 * If not yet parsed, parses the header and frame table without pinning.
 * Returns 0 on success, or -1 if the file cannot be read/parsed or frame is out of range. */
int arc_artres_frame_dims(arc_artres *ar, const char *art_path,
                          uint32_t frame, uint32_t *w_out, uint32_t *h_out);

/* Query width, height, center_x, and center_y of an ART frame without pinning
 * or decoding pixel data. Any output pointer may be NULL.
 * Returns 0 on success, or -1 if the file cannot be read/parsed or frame is out of range. */
int arc_artres_frame_metrics(arc_artres *ar, const char *art_path,
                             uint32_t frame, uint32_t *w_out, uint32_t *h_out,
                             int32_t *cx_out, int32_t *cy_out);

/* Cumulative count of pass pin rejections (pin table capacity exhausted). */
uint64_t arc_artres_pass_rejects(const arc_artres *ar);

#endif /* ARCPORT_ART_ARTRES_H */
