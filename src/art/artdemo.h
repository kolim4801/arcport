/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Decoded-ART cache present-path demo (B-058).
 *
 * A deterministic scene (like src/core/compose.c) that drives the live
 * decoded-ART cache (arc_artres) from the present loop so `--art-demo --stats`
 * shows real hit/miss/evict/bytes numbers for the map/scene renderer path,
 * using NO game data: the art is procedurally generated (arc_art_synth).
 *
 * Each present frame declares a small scrolling window of ART frames as the
 * visible set (pinned during compositing, released at the pass end); the LRU
 * keeps the recently-visible working set resident and a tight --art-budget
 * forces eviction. This is the box-side wire-up; the real scene renderer over
 * real sector art + on-device budget tuning stays open in B-058. */
#ifndef ARCPORT_ART_ARTDEMO_H
#define ARCPORT_ART_ARTDEMO_H

#include <stddef.h>
#include <stdint.h>

#include "core/artcache.h"   /* arc_cache_stats */
#include "core/compositor.h" /* arc_surface */

typedef struct arc_art_demo arc_art_demo;

/* Create the demo for a `render_w`x`render_h` surface with the given decoded-art
 * byte budget (0 => ARC_CACHE_DEFAULT_BUDGET). Returns NULL on failure. */
arc_art_demo *arc_art_demo_create(int render_w, int render_h, size_t budget_bytes);
void          arc_art_demo_destroy(arc_art_demo *d);

/* arc_frame_compose_fn: paint `frame` into `s` (cache-backed sprites). */
void arc_art_demo_compose(void *ctx, arc_surface *s, uint64_t frame);

/* art-stats hook (matches arc_plat_opts.art_stats): snapshot the cache. */
int  arc_art_demo_art_stats(void *ctx, arc_cache_stats *out);

#endif /* ARCPORT_ART_ARTDEMO_H */
