/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic live map-scene demo driver for `arcport --map-demo` (B-088, D-090).
 *
 * Exercises the full B-088 pipeline without game data:
 *   - 32x32 in-memory map (ground tiles + SEC-style blocked obstacle mask +
 *     positioned object sprites with art_id values),
 *   - synthetic .art resources generated at init by arc_art_synth() and served
 *     through arc_artres (one visible-set pass per frame),
 *   - two active co-op players (P1 + P2) on the shared camera with leash and
 *     blocked-tile collision fed from the map's walkable() provider,
 *   - software composition into the internal ARGB8888 surface via
 *     src/core/compositor. */
#ifndef ARCPORT_SCENE_MAPDEMO_H
#define ARCPORT_SCENE_MAPDEMO_H

#include <stddef.h>
#include <stdint.h>

#include "core/artcache.h"   /* arc_cache_stats */
#include "core/compositor.h" /* arc_surface */
#include "scene/scene.h"

typedef struct arc_map_demo arc_map_demo;

/* Create the map demo for a `render_w`x`render_h` surface with the given
 * decoded-art byte budget (0 => ARC_CACHE_DEFAULT_BUDGET). Returns NULL on
 * allocation failure. */
arc_map_demo *arc_map_demo_create(int render_w, int render_h, size_t budget_bytes);
void          arc_map_demo_destroy(arc_map_demo *d);

/* arc_frame_compose_fn: step the deterministic co-op choreography up to `frame`
 * (0-based) and paint the map scene into `s`. */
void arc_map_demo_compose(void *ctx, arc_surface *s, uint64_t frame);

/* art-stats hook (matches arc_plat_opts.art_stats): snapshot the decoded-ART
 * cache statistics into `*out`. */
int  arc_map_demo_art_stats(void *ctx, arc_cache_stats *out);

/* Print scene + co-op summary line (`[stats] map_demo=on ...`) to `out_stream`
 * (`FILE *`, e.g. stdout). */
void arc_map_demo_print_stats(const arc_map_demo *d, void *out_stream);

/* Inspect the underlying arc_scene (for tests). */
const arc_scene *arc_map_demo_scene(const arc_map_demo *d);

#endif /* ARCPORT_SCENE_MAPDEMO_H */
