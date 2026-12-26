/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real art resolver for map scene ground tiles and facades (B-099, D-113).
 *
 * Implements arc_scene_art_resolver for ARC_SCENE_ART_TILE over tile ArtIDs
 * (type 0) and facade ArtIDs (type 11), backed by name tables loaded from
 * art\tile\tilename.mes and art\facade\facadename.mes via arc_map_source.
 *
 * Pure, deterministic, libc-only; no globals.
 */
#ifndef ARCPORT_ART_TILERES_H
#define ARCPORT_ART_TILERES_H

#include <stddef.h>
#include <stdint.h>

#include "art/tileaid.h"
#include "map/mapsource.h"
#include "scene/scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arc_tileres {
    arc_map_source   src;
    arc_tile_table   tile_table;
    arc_facade_table facade_table;
    arc_tile_tables  tables;
    int              tile_table_loaded;
    int              facade_table_loaded;
} arc_tileres;

/* Initialize `tr` with file source `src`. Loads art\tile\tilename.mes and
 * art\facade\facadename.mes (if present) into memory tables.
 * Returns 0 on success, -1 on NULL arguments. */
int arc_tileres_init(arc_tileres *tr, arc_map_source src);

/* Reset / clear `tr`. */
void arc_tileres_destroy(arc_tileres *tr);

/* Allocate and initialize an arc_tileres instance on the heap.
 * Returns NULL on allocation or initialization failure. */
arc_tileres *arc_tileres_new(arc_map_source src);

/* Free an arc_tileres instance allocated with arc_tileres_new. */
void arc_tileres_free(arc_tileres *tr);

/* Implements arc_scene_art_resolver for ARC_SCENE_ART_TILE.
 * `ctx` must point to an initialized arc_tileres instance.
 *
 * For ARC_SCENE_ART_TILE:
 *   - Type 0 (tile ArtID): frame is always 0.
 *     Attempts canonical primary key first; verifies existence with exists() probe.
 *     If missing, evaluates fallback chain in order:
 *       1. ARC_TILE_FALLBACK_ALTERNATE_EDGE
 *       2. ARC_TILE_FALLBACK_INVERSE_PAIR
 *       3. ARC_TILE_FALLBACK_BASE_NAME1
 *       4. ARC_TILE_FALLBACK_BASE_NAME2
 *     Returns 0 on hit, non-zero if unmapped or all candidates missing.
 *   - Type 11 (facade ArtID):
 *     Resolves facade path and sets frame from the ArtID word (bits 1..10).
 *     Verifies existence with exists() probe.
 *     Returns 0 on hit, non-zero on failure.
 *
 * For ARC_SCENE_ART_OBJECT and ARC_SCENE_ART_PLAYER:
 *   Returns non-zero (unmapped -> fallback swatch).
 */
int arc_tileres_resolve_art(void *ctx,
                            arc_scene_art_kind kind,
                            uint32_t id,
                            char *path_out,
                            size_t path_cap,
                            uint32_t *frame_out,
                            uint32_t *rotation_out);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_ART_TILERES_H */
