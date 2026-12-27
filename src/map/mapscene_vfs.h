/* SPDX-License-Identifier: GPL-3.0-or-later */
/* VFS-backed real map scene and enumeration helpers (B-103, D-120).
 *
 * Bridges the VFS to arc_map_loader, arc_artres, and arc_real_map_scene:
 *   - arc_map_vfs_list_maps enumerates and sorts all map directories under maps\\
 *     in deterministic order, matching the order used by arcport-fmt render.
 *   - arc_real_map_vfs_scene bundles the VFS map source, loader, artres cache,
 *     and real-map scene lifecycle into a shared helper used by arcport and
 *     arcport-fmt. */
#ifndef ARCPORT_MAP_MAPSCENE_VFS_H
#define ARCPORT_MAP_MAPSCENE_VFS_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/pro.h"
#include "vfs/vfs.h"
#include "map/mapsource_vfs.h"
#include "map/maploader.h"
#include "map/mapscene.h"
#include "art/artres.h"

#ifdef __cplusplus
extern "C" {
#endif

int32_t arc_map_extract_dialog_script_id(arc_proto_registry *protos,
                                         const arc_obj *obj,
                                         const uint8_t *base,
                                         size_t base_len);

/* An enumerated map entry in the VFS. */
typedef struct {
    char *map_dir; /* Normalized path e.g. "maps\\map0" (heap allocated) */
} arc_map_vfs_entry;

/* A sorted list of all maps found in the VFS. */
typedef struct {
    arc_map_vfs_entry *entries;
    size_t             count;
    size_t             cap;
} arc_map_vfs_list;

/* Collect all maps under maps\\ in the VFS and sort them deterministically
 * in ascending order by map_dir (matching arcport-fmt render).
 * Returns 0 on success, -1 on error. */
int arc_map_vfs_list_maps(arc_vfs *v, arc_map_vfs_list *out);

/* Free resources allocated by arc_map_vfs_list_maps. */
void arc_map_vfs_list_free(arc_map_vfs_list *list);

/* Metadata for a loaded dynamic .mob object on the map. */
typedef struct {
    arc_pro_objectid object_id;
    uint8_t has_object_id;
    int32_t  tx;
    int32_t  ty;
    uint32_t art_id;
    uint32_t object_type;
    uint32_t object_flags;
    int32_t  proto_num;
    int32_t  name_id;          /* Description bit 24 (mes\description.mes / mes\gamedesc.mes) */
    int32_t  dialog_script_id; /* ScriptArray bit 31 dialog/first script ID */
    int32_t  inven_source;     /* InvenSource ID (container bit 69 / npc bit 140) */
    int32_t  retail_price_mult;/* NPC bit 141 retail markup % (100 default) */
    uint32_t lock_flags;       /* container/portal bit 64 */
    int32_t  lock_difficulty;  /* container/portal bit 65 */
    int32_t  key_id;           /* container/portal bit 66 */
    int32_t  reaction_base;    /* NPC bit 143 */
} arc_map_mob_meta;

/* Real-map scene bundled with VFS source, loader, and art resource cache. */
typedef struct {
    arc_map_source     src;
    int                src_borrowed;
    arc_map_loader    *loader;
    arc_artres        *artres;
    arc_real_map_scene rms;
    uint64_t           map_w;
    uint64_t           map_h;
    arc_scene_obj     *mob_objs;
    arc_map_mob_meta  *mob_meta;
    size_t             mob_count;
} arc_real_map_vfs_scene;

/* Open and initialize a real-map scene from a VFS map directory path.
 * If has_center == 0, centers on (map_w / 2, map_h / 2).
 * Returns 0 on success, -1 on failure. */
int arc_real_map_vfs_scene_open(arc_real_map_vfs_scene *s,
                                arc_vfs *v,
                                const char *map_dir,
                                int surf_w,
                                int surf_h,
                                int has_center,
                                int center_tx,
                                int center_ty,
                                int include_objects);

int arc_real_map_vfs_scene_open_ex(arc_real_map_vfs_scene *s,
                                   arc_vfs *v,
                                   const char *map_dir,
                                   int surf_w,
                                   int surf_h,
                                   int has_center,
                                   int center_tx,
                                   int center_ty,
                                   int include_objects,
                                   const arc_map_source *override_src);

/* Load dynamic .mob objects from `<map_dir>\*.mob` in VFS and attach them to
 * `s->rms.adapter` so NPCs, containers, portals, and items render and can be
 * queried via `s->mob_meta[0..s->mob_count-1]`. Returns 0 on success. */
int arc_real_map_vfs_scene_load_mobs(arc_real_map_vfs_scene *s,
                                     arc_vfs *v,
                                     const char *map_dir);

/* ARC-06 (SAT 52 CreateObject): append ONE script-spawned object to the
 * scene's dynamic mob list (both arc_scene_obj for rendering/collision and
 * arc_map_mob_meta for gameplay queries). Returns the new mob index, or -1
 * (invalid args / OOM / art_id 0 — a non-drawable spawn fails closed). The
 * caller keeps ownership of gameplay state (HP, loot) indexed by this slot. */
int arc_real_map_vfs_scene_spawn_mob(arc_real_map_vfs_scene *s,
                                     uint32_t art_id,
                                     int32_t tx, int32_t ty,
                                     uint32_t object_type,
                                     uint32_t object_flags,
                                     int32_t proto_num);

/* Free and close resources associated with the real-map scene. */
void arc_real_map_vfs_scene_close(arc_real_map_vfs_scene *s);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_MAP_MAPSCENE_VFS_H */
