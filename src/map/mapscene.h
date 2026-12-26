/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Thin adapter from arc_map_loader (src/map) to arc_scene_provider (src/scene)
 * (B-088, D-090).
 *
 * Lives in lib arcmap (NOT linked into arcport, preserving the D-033 binary
 * size and dependency gate) and bridges a streaming arc_map_loader to the
 * libc-only arc_scene function-pointer provider interface:
 *   - view(tx, ty, tw, th) -> arc_map_loader_view() + visible sector light/
 *     object collection,
 *   - tile(tx, ty)         -> arc_map_tile(),
 *   - walkable(tx, ty)     -> arc_map_walkable() (SEC blocked bitmask),
 *   - object_count/at()    -> sector light sprites (where arc_sec_light
 *     already exposes `art_id` and `tile_loc`, SA-05 §3.1) plus optional
 *     object sprites via a caller-supplied `obj_art_id` hook. */
#ifndef ARCPORT_MAP_MAPSCENE_H
#define ARCPORT_MAP_MAPSCENE_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/object.h"
#include "fmt/sec.h"
#include "art/tileres.h"
#include "art/objaid.h"
#include "map/maploader.h"
#include "map/objfield.h"
#include "map/walkwin.h"
#include "scene/scene.h"

/* Maximum visible sector lights/objects cached per view pass in the adapter. */
#define ARC_MAP_SCENE_MAX_OBJS   4096u
#define ARC_MAP_SCENE_MAX_LIGHTS 512u

/* Optional hook to extract an art_id from a parsed sector object (arc_obj).
 * Because the retail object-property bit for art_id is outside the verified
 * SA-04 §4 subset, arc_obj sprites are only emitted when this hook is provided
 * and returns 0. Sector lights (arc_sec_light) already expose `art_id`
 * directly in src/fmt/sec.h and are always collected. */
typedef int (*arc_map_obj_art_fn)(void *user,
                                  const arc_obj *obj,
                                  uint32_t *art_id_out);

typedef struct {
    arc_map_loader        *loader;
    arc_scene_art_resolver resolve_art;
    arc_map_obj_art_fn     obj_art;
    void                  *user;
    arc_scene_obj          objs[ARC_MAP_SCENE_MAX_OBJS];
    size_t                 obj_count;
    arc_scene_light        lights[ARC_MAP_SCENE_MAX_LIGHTS];
    size_t                 light_count;
    int                    ground_only; /* 1 = suppress lights/objects (ground layer only) */
    int                    last_view_err;
    int                    include_objects; /* 1 = collect and resolve object sprites (B-100) */
    int                    view_tx;
    int                    view_ty;
    int                    view_tw;
    int                    view_th;
    size_t                 objects_skipped; /* skipped by flags during collection */
    size_t                 skipped_null_aid;
    size_t                 skipped_no_location;
    size_t                 objects_field_error;
    size_t                 total_objs_seen; /* arrival order sequence counter */
    size_t                 objects_overflow;
    const arc_scene_obj   *mob_objs;        /* optional map .mob dynamic object list */
    size_t                 mob_count;
    int                    skip_mob_active; /* 1 = skip companion .mob at (skip_mob_tx, skip_mob_ty) */
    int32_t                skip_mob_tx;
    int32_t                skip_mob_ty;
    const arc_walk_win    *walk_win;        /* optional stamped walkability window for object collision */
    const arc_scene_obj   *extra_objs;      /* optional host-managed dynamic objects (e.g. ground drops) */
    size_t                 extra_count;
    size_t                 extra_start;     /* index in objs[] where extra_objs begin */
    void                  *sec_cache;       /* owned, lazily allocated parsed sector cache */
    uint64_t               view_sig;        /* fingerprint of the last successful view */
    int                    view_valid;
} arc_map_scene_adapter;

/* Initialize `ad` over `loader` (must be non-NULL with an open map) and
 * populate `*prov_out` with the function-pointer callbacks ready for
 * `arc_scene_cfg.prov`. `resolve_art` may be NULL to use
 * `arc_scene_default_resolve_art`. Returns 0 on success, -1 on invalid args. */
int arc_map_scene_adapter_init(arc_map_scene_adapter *ad,
                               arc_map_loader *loader,
                               arc_scene_art_resolver resolve_art,
                               arc_map_obj_art_fn obj_art,
                               void *user,
                               arc_scene_provider *prov_out);

/* Release owned cache storage. Required for standalone adapters; NULL-safe. */
void arc_map_scene_adapter_destroy(arc_map_scene_adapter *ad);

/* Real-map scene (B-099, D-113): connects an open arc_map_loader, arc_tileres,
 * and arc_artres to an arc_scene in 80x40 isometric diamond mode.
 * Lives in lib arcmap (NOT linked into arcport). */
typedef struct {
    arc_map_scene_adapter adapter;
    arc_scene_provider    prov;
    arc_tileres           tileres;
    arc_objaid_tables     objaid_tables;
    arc_map_source        src;
    arc_scene             scene;
    void                 *art_cache; /* owned resolved-ArtID cache */
    int                   surf_w;
    int                   surf_h;
    int                   center_tx;
    int                   center_ty;
    int                   view_w_tiles;
    int                   view_h_tiles;
    int                   include_objects;
    uint32_t              p1_base_aid; /* optional override for P1 critter base ArtID */
    uint32_t              p2_base_aid; /* optional override for P2 critter/NPC base ArtID */
    uint8_t               p1_rot;      /* P1 facing direction 0..7 */
    uint8_t               p1_frame;    /* P1 animation frame index */
    uint8_t               p1_anim;     /* P1 animation code 0=stand, 1=walk */
    uint8_t               p2_rot;      /* P2 facing direction 0..7 */
    uint8_t               p2_frame;    /* P2 animation frame index */
    uint8_t               p2_anim;     /* P2 animation code 0=stand, 1=walk */
    uint8_t               p1_use_weapon; /* 1 = apply p1_weapon nibble onto p1_base_aid */
    uint8_t               p1_weapon;     /* critter weapon code 0..14 ('A'=0, 'B'=1, 'C'..'N') */
    uint8_t               p2_use_weapon;
    uint8_t               p2_weapon;
} arc_real_map_scene;

/* Compute 1:1 original tile-step duration in ms from an ART's frame_rate
 * and per-frame root-motion (delta_x, delta_y) for direction `rot` (0..7)
 * and tile delta (dx, dy). Pure integer math (zero floats). */
uint32_t arc_art_locomotion_step_ms(const arc_art *art,
                                    const arc_art_frame *frames,
                                    uint32_t frame_total,
                                    uint32_t rot,
                                    int dx,
                                    int dy,
                                    uint8_t anim);

/* Initialize a real-map scene over an open `loader`.
 * If center_tx < 0 or center_ty < 0, centers on map_w / 2, map_h / 2.
 * Calculates isometric diamond projection origin so (center_tx, center_ty)
 * lands at (surf_w / 2, surf_h / 2).
 * Returns 0 on success, -1 on invalid args or uninitialized map. */
int arc_real_map_scene_init(arc_real_map_scene *rms,
                            arc_map_loader *loader,
                            arc_map_source src,
                            arc_artres *artres,
                            int surf_w,
                            int surf_h,
                            int center_tx,
                            int center_ty);

/* Extended initializer with object sprite support (B-100, D-115).
 * When include_objects != 0: loads art table messages via objaid,
 * resolves object fields and draws object sprites over the ground layer.
 * When include_objects == 0: ground layer only (identical to arc_real_map_scene_init). */
int arc_real_map_scene_init_ex(arc_real_map_scene *rms,
                               arc_map_loader *loader,
                               arc_map_source src,
                               arc_artres *artres,
                               int surf_w,
                               int surf_h,
                               int center_tx,
                               int center_ty,
                               int include_objects);

/* Render one frame of the real-map scene into `surf`.
 * Returns 0 on success, -1 on error. */
int arc_real_map_scene_render(arc_real_map_scene *rms, arc_surface *surf);

/* Recompute camera viewport, projection origin and visible sector window
 * centered on (tx, ty), clamped to map bounds [0, map_w - 1] x [0, map_h - 1],
 * without reloading the map (B-103). Returns 0 on success, negative on error. */
int arc_real_map_scene_set_center(arc_real_map_scene *rms, int tx, int ty);

/* Snapshot rendering stats from the underlying arc_scene. */
void arc_real_map_scene_get_stats(const arc_real_map_scene *rms, arc_scene_stats *out);

/* Free/destroy real-map scene resources. */
void arc_real_map_scene_destroy(arc_real_map_scene *rms);

#endif /* ARCPORT_MAP_MAPSCENE_H */
