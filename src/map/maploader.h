/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Live map loader (B-064 parts (a)+(b), D-053/D-075).
 *
 * Wires the SA-05/SA-10 pure readers (src/fmt/, arcfmt) into a running map:
 *
 *   (a) decodes `.sec` sectors LAZILY, one per visible sector, through the
 *       decoded-asset LRU cache (arc_cache, D-034/D-047): a sector is parsed
 *       on first demand from a view or explicit cache warm. A sector is pinned
 *       while resident and released (unpinned) when it leaves the working set.
 *       The loader exposes the SEC 512-byte blocked-tile mask (SA-05 §3.8)
 *       as the co-op leash / pathing walkable provider (arc_coop_world.walkable,
 *       D-040) and the per-tile u32 array to the scene renderer. A map
 *       transition releases the whole working set (arc_cache_trim, D-034).
 *
 *   (b) inflates the zlib-compressed `terrain.tdf` variants (vleon1 per-column,
 *       ArcNET per-row) through the system zlib the VFS already links (D-037),
 *       so arcfmt itself stays libc-only (the terrain reader only DETECTS and
 *       flags compression — SA-10 §3). A raw grid and the matching compressed
 *       grid decode to byte-identical tiles.
 *
 *   (c) resolves MOB/SEC-object prototype inheritance (unset field bits take the
 *       prototype's value, SA-05 §6) against a resident prototype set: the loader
 *       owns an arc_proto_registry (proto.h) fed by the SAME arc_map_source, so
 *       the VFS/in-memory bridge that reads sectors also reads `.pro` prototypes.
 *       arc_map_resolve_object_field() returns a field INLINE (overridden on the
 *       object), INHERITED (from the prototype) or ABSENT; a missing prototype is
 *       a DEFINED ARC_FMT_ENOENT, not a crash. Unknown field bits stay reported
 *       exactly as the object/PRO codec reports them (B-082 unchanged).
 *
 *   (d) folds B-061's now-SETTLED forms into the one-line helpers: MS-KEY (64-bit
 *       sector-grid key, mapkey.h), TM-TDFVER (both terrain forms ship, terrain.c)
 *       and TM-JMP (32-B record, terrain.h). Still-UNVERIFIED forms (MS-0003SIZE,
 *       MS-OBJPAD, MS-TILEBITS, MS-LIGHT-EXT, TM-PRPAXIS) are left as-is.
 *
 * Integer-only; the per-tick hot path (arc_map_tile/blocked/walkable) does no
 * heap work — it probes the resident-sector hash table. Decode and residency
 * churn happen off the hot path. */
#ifndef ARCPORT_MAP_MAPLOADER_H
#define ARCPORT_MAP_MAPLOADER_H

#include <stddef.h>
#include <stdint.h>

#include "core/artcache.h"
#include "coop/coop.h"
#include "fmt/sec.h"
#include "map/mapsource.h"
#include "map/proto.h"

/* Bound both resident slots and sector attempts per viewport (SA-10). */
#define ARC_MAP_MAX_LIVE_SECTORS 256u

typedef struct arc_map_loader arc_map_loader;

/* Create a loader reading through `src`. Creates and owns a value-tagged
 * decoded-asset LRU cache (arc_cache, D-034/D-047/D-075) of `budget_bytes`
 * configured with `arc_sec_free` for ARC_CACHE_TAG_SECTOR. budget_bytes == 0
 * uses ARC_CACHE_DEFAULT_BUDGET. `src.read` must stay valid for the loader's
 * lifetime. Returns NULL on allocation failure. */
arc_map_loader *arc_map_loader_new(arc_map_source src, size_t budget_bytes);

/* Create a loader sharing an external engine-wide `cache` (D-075/B-058: shared
 * with `arc_artres` under ARC_CACHE_TAG_SECTOR). Registers `arc_sec_free` for
 * ARC_CACHE_TAG_SECTOR and does NOT take ownership of `cache` (`arc_map_loader_free`
 * releases pins and trims unpinned ARC_CACHE_TAG_SECTOR entries without freeing
 * `cache`). */
arc_map_loader *arc_map_loader_new_with_cache(arc_map_source src, arc_cache *cache);

void            arc_map_loader_free(arc_map_loader *m);

/* Underlying LRU cache (owned or borrowed). */
arc_cache      *arc_map_loader_cache(arc_map_loader *m);

/* Open a map directory (the VFS key prefix, e.g. "maps\\foo"): reads map.prp
 * (dimensions) and terrain.tdf (header form + the decoded terrain grid, part
 * (b)), releasing any previous working set first. map.prp or terrain.tdf being
 * absent is tolerated (dimensions / terrain stay unset); returns ARC_FMT_OK
 * once the map context is established, or a negative ARC_FMT_E* on a hard
 * parse/alloc failure. Dimensions above INT_MAX are rejected with ERANGE. */
int arc_map_loader_open(arc_map_loader *m, const char *map_dir);

/* Map transition (D-034): release the resident sector working set (unpin every
 * live sector + arc_cache_trim) and open `new_map_dir`. After this the loader's
 * cache holds no sectors from the old map, so resident bytes return to the
 * pre-view baseline. */
int arc_map_loader_transition(arc_map_loader *m, const char *new_map_dir);

/* Map dimensions in tiles (0 until map.prp is read). */
uint64_t arc_map_loader_width(const arc_map_loader *m);
uint64_t arc_map_loader_height(const arc_map_loader *m);

/* Changes on live-sector insertion/removal and map-context release; NULL -> 0. */
uint64_t arc_map_loader_generation(const arc_map_loader *m);

/* Advances once per open or transition when the working set is released. */
uint64_t arc_map_loader_map_generation(const arc_map_loader *m);

/* Make exactly the sectors overlapping the tile viewport [x0,x0+w) x [y0,y0+h)
 * resident: decode (via the source + cache) any sector newly brought on screen,
 * and release (unpin) any resident sector no longer in view. Decoding is lazy —
 * an off-screen sector is never read. Returns the number of sectors resident
 * now, or a negative ARC_FMT_E* on a hard failure. A sector whose `.sec` is
 * missing or fails to parse is skipped (counted via arc_map_loader_miss_count),
 * not fatal. Views covering more than 256 sectors return ARC_FMT_ERANGE
 * before changing residency or reading sectors. */
int arc_map_loader_view(arc_map_loader *m, int x0, int y0, int w, int h);

/* Load the viewport and retain resident sectors within keep_pad_tiles of its
 * clamped bounds, up to the live slot limit. A nonpositive pad uses view().
 * Returns the resident count or a negative ARC_FMT_E*. */
int arc_map_loader_view_hysteresis(arc_map_loader *m, int x0, int y0, int w, int h,
                                   int keep_pad_tiles);

/* Attempt to cache an unpinned sector without changing residency. Returns 1
 * when newly cached, or 0 if already cached, out of bounds, or unavailable. */
int arc_map_loader_warm_sector(arc_map_loader *m, uint32_t sx, uint32_t sy);

/* Non-blocking hint to prefetch an uncached sector via src.prefetch.
 * Returns 1 if passed to src.prefetch, 0 otherwise. */
int arc_map_loader_prefetch_sector(arc_map_loader *m, uint32_t sx, uint32_t sy);

int arc_map_loader_has_prefetch(const arc_map_loader *m);
int arc_map_loader_prefetch_path(arc_map_loader *m, const char *path);

/* Sample nonzero tile words from a resident or cached sector without loading it. */
int arc_map_loader_sample_cached_tiles(arc_map_loader *m, uint32_t sx, uint32_t sy,
                                       uint32_t *cursor, uint32_t *tiles_out,
                                       size_t max_tiles);

/* ---- per-tick hot path (no heap): queries over the resident sector set ---- */

/* Raw per-tile u32 (SA-05 §3.2) for the renderer. 0 when the tile is out of the
 * map or its sector is not resident. */
uint32_t arc_map_tile(const arc_map_loader *m, int tx, int ty);

/* Borrowed pointer to the resident parsed `arc_sec` for sector (sx, sy), or
 * NULL if that sector is not resident. Valid until the sector is dropped or
 * the loader is freed. */
const arc_sec *arc_map_loader_sector_sec(const arc_map_loader *m,
                                         uint32_t sx, uint32_t sy);

/* Same borrowed pointer, with the current residency generation written to
 * gen_out when provided (0 for a nonresident sector). */
const arc_sec *arc_map_loader_sector_sec_gen(const arc_map_loader *m,
                                             uint32_t sx, uint32_t sy, uint64_t *gen_out);

/* Roof ArtID covering map tile (tx,ty), or 0xFFFFFFFFu if not resident,
 * no roofs exist in that sector, or the 4x4 cell is empty (SA-05 §3.3). */
uint32_t arc_map_roof_at(const arc_map_loader *m, int tx, int ty);

/* Sector ambient lightSchemeIdx from block 0xAA0003 covering (tx,ty), or -1 if
 * the sector is non-resident or lacks block 0xAA0003 (SA-05 §3.7). */
int32_t arc_map_sector_light_scheme(const arc_map_loader *m, int tx, int ty);

/* ARC-15 (audit #13): sector musicSchemeIdx / ambientSchemeIdx from block
 * 0xAA0003 covering (tx,ty), or -1 if the sector is non-resident or lacks the
 * block — the map's sound schemes, routed onto the mixer by the sfx bus. */
int32_t arc_map_sector_music_scheme(const arc_map_loader *m, int tx, int ty);
int32_t arc_map_sector_ambient_scheme(const arc_map_loader *m, int tx, int ty);

/* 1 iff the tile's sector is resident AND its blocked-mask bit is set (SA-05
 * §3.8). A tile whose sector is not resident, or that carries no mask, reads 0
 * (not known-blocked). */
int arc_map_blocked(const arc_map_loader *m, int tx, int ty);

/* Co-op/pathing walkable (D-040): 1 iff the tile is in map bounds and not
 * known-blocked. Tiles whose sector is not resident are treated as walkable
 * (residency is a streaming artefact, not terrain) so the leash planner is
 * never walled in by mere non-residency; known blocked tiles in resident
 * sectors are the authoritative obstacles. */
int arc_map_walkable(const arc_map_loader *m, int tx, int ty);

/* An arc_coop_world backed by this loader: ctx + walkable provider + map size.
 * `visible` is left NULL (SA-13 LOS / the Chebyshev fallback is the leash's, not
 * the map's, concern — B-051). Valid while the loader lives and a map is open. */
arc_coop_world arc_map_coop_world(arc_map_loader *m);

/* ---- decoded terrain grid (part (b)) ---- */

/* 1 once a terrain grid is decoded (raw or inflated) and available. */
int      arc_map_terrain_ready(const arc_map_loader *m);
uint64_t arc_map_terrain_cols(const arc_map_loader *m);
uint64_t arc_map_terrain_rows(const arc_map_loader *m);
/* The decoded u16 terrain entry at linear (on-disk-order) index; identical
 * whether the tdf was raw or zlib-compressed. 0 when out of range. */
uint16_t arc_map_terrain_at(const arc_map_loader *m, uint64_t index);

/* Base terrain tile fallback (SA-10 §1/§3, ArcNET EditorWorkspace.cs:2185-2325):
 * Resolves the 16-bit terrain.tdf entry for sector (tx/64, ty/64) via
 * terrain\terrain.mes into its prebuilt terrain\...\<offset>.sec and returns
 * the 32-bit tile ArtID at (tx&63, ty&63), or 0 if terrain is unavailable. */
uint32_t arc_map_terrain_tile(arc_map_loader *m, int tx, int ty);

/* ---- prototype inheritance (part (c)) ---- */

/* The loader's resident prototype registry (proto.h), reading `.pro` files
 * through the same arc_map_source. Valid for the loader's lifetime; shared
 * across map transitions (prototypes are install-global, not per-map). */
arc_proto_registry *arc_map_loader_protos(arc_map_loader *m);

/* Resolve field `bit` of a decoded MOB/SEC object against the loader's prototype
 * set (inheritance: unset bits take the prototype value). `obj_base`/`obj_len`
 * are the buffer obj->props offsets index into (arc_sec_bytes / arc_mob_bytes).
 * Thin forward to arc_proto_resolve_field() — see proto.h for the return codes
 * (ARC_FMT_OK / ARC_FMT_ENOENT on a missing prototype / hard error). */
int arc_map_resolve_object_field(arc_map_loader *m, const arc_obj *obj,
                                 const uint8_t *obj_base, size_t obj_len,
                                 uint32_t bit, arc_resolved_field *out);

/* ---- observability (tests / --stats) ---- */

size_t   arc_map_loader_resident_sectors(const arc_map_loader *m);
uint64_t arc_map_loader_decode_count(const arc_map_loader *m); /* sector parses (misses) */
uint64_t arc_map_loader_miss_count(const arc_map_loader *m);   /* absent/failed .sec */
void     arc_map_loader_cache_stats(const arc_map_loader *m, arc_cache_stats *out);

#endif /* ARCPORT_MAP_MAPLOADER_H */
