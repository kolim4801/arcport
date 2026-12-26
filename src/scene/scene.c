/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Co-op + renderer live map scene (B-088, D-090). See src/scene/scene.h. */
#include "scene/scene.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__BIG_ENDIAN__) && (!defined(__BYTE_ORDER__) || __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
#  if defined(__SSE2__)
#    include <emmintrin.h>
#    define ARC_SCENE_SIMD_SSE2 1
#  elif defined(__ARM_NEON) || defined(__aarch64__)
#    include <arm_neon.h>
#    define ARC_SCENE_SIMD_NEON 1
#  endif
#endif

void arc_scene_proj_dims(const arc_scene_proj *proj, int *tw_out, int *th_out)
{
    int def_w = (proj && proj->iso_mode) ? ARC_SCENE_REAL_TILE_W_PX : ARC_SCENE_TILE_W_PX;
    int def_h = (proj && proj->iso_mode) ? ARC_SCENE_REAL_TILE_H_PX : ARC_SCENE_TILE_H_PX;
    int tw = (proj && proj->tile_w_px > 0) ? proj->tile_w_px : def_w;
    int th = (proj && proj->tile_h_px > 0) ? proj->tile_h_px : def_h;
    if (tw_out) { *tw_out = tw; }
    if (th_out) { *th_out = th; }
}

void arc_scene_tile_to_screen(const arc_scene_proj *proj,
                              arc_coop_cam cam,
                              int tx, int ty,
                              int off_x, int off_y,
                              int *sx_out, int *sy_out)
{
    int tw = 0, th = 0;
    arc_scene_proj_dims(proj, &tw, &th);
    int ox = proj ? proj->origin_x_px : 0;
    int oy = proj ? proj->origin_y_px : 0;
    int iso = proj ? proj->iso_mode : 0;

    int64_t rx = (int64_t)tx - (int64_t)cam.x;
    int64_t ry = (int64_t)ty - (int64_t)cam.y;
    int64_t sx = 0, sy = 0;

    if (iso) {
        /* 2:1 isometric diamond projection per ArcNET
         * (EditorMapFloorRenderBuilder.cs:3477-3478, EditorMapSceneRenderSpaceMath.cs:252-259;
         * B-099, D-113).
         * tileCenterX = (ry - rx) * (tw / 2)
         * tileCenterY = (rx + ry) * (th / 2) */
        sx = (int64_t)ox + (ry - rx) * (tw / 2) + (int64_t)off_x;
        sy = (int64_t)oy + (rx + ry) * (th / 2) + (int64_t)off_y;
    } else {
        sx = (int64_t)ox + rx * (int64_t)tw + (int64_t)off_x;
        sy = (int64_t)oy + ry * (int64_t)th + (int64_t)off_y;
    }

    if (sx < -0x3FFFFFFFll) { sx = -0x3FFFFFFFll; }
    if (sx >  0x3FFFFFFFll) { sx =  0x3FFFFFFFll; }
    if (sy < -0x3FFFFFFFll) { sy = -0x3FFFFFFFll; }
    if (sy >  0x3FFFFFFFll) { sy =  0x3FFFFFFFll; }

    if (sx_out) { *sx_out = (int)sx; }
    if (sy_out) { *sy_out = (int)sy; }
}

static inline int64_t arc_floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    int64_t r = a % b;
    if (r != 0 && a < 0) {
        q--;
    }
    return q;
}

int arc_scene_screen_to_tile(const arc_scene_proj *proj,
                             arc_coop_cam cam,
                             int sx, int sy,
                             int *tx_out, int *ty_out)
{
    int tw = 0, th = 0;
    arc_scene_proj_dims(proj, &tw, &th);
    if (tw <= 0 || th <= 0) { return -1; }
    int ox = proj ? proj->origin_x_px : 0;
    int oy = proj ? proj->origin_y_px : 0;
    int iso = proj ? proj->iso_mode : 0;

    int64_t rx = 0, ry = 0;
    if (iso) {
        int64_t tw2 = tw / 2;
        int64_t th2 = th / 2;
        if (tw2 <= 0 || th2 <= 0) { return -1; }
        int64_t den = 2 * tw2 * th2;
        int64_t dx = (int64_t)sx - (int64_t)ox;
        int64_t dy = (int64_t)sy - (int64_t)oy;
        int64_t num_rx = tw2 * dy - th2 * dx;
        int64_t num_ry = tw2 * dy + th2 * dx;
        rx = arc_floor_div(num_rx, den);
        ry = arc_floor_div(num_ry, den);
    } else {
        int64_t dx = (int64_t)sx - (int64_t)ox;
        int64_t dy = (int64_t)sy - (int64_t)oy;
        rx = arc_floor_div(dx, tw);
        ry = arc_floor_div(dy, th);
    }

    int64_t tx = (int64_t)cam.x + rx;
    int64_t ty = (int64_t)cam.y + ry;

    int map_w = (proj && proj->map_w > 0) ? proj->map_w : cam.w;
    int map_h = (proj && proj->map_h > 0) ? proj->map_h : cam.h;

    if (tx < 0 || ty < 0) {
        if (tx_out) { *tx_out = (int)tx; }
        if (ty_out) { *ty_out = (int)ty; }
        return -1;
    }
    if (map_w > 0 && tx >= map_w) {
        if (tx_out) { *tx_out = (int)tx; }
        if (ty_out) { *ty_out = (int)ty; }
        return -1;
    }
    if (map_h > 0 && ty >= map_h) {
        if (tx_out) { *tx_out = (int)tx; }
        if (ty_out) { *ty_out = (int)ty; }
        return -1;
    }

    if (tx_out) { *tx_out = (int)tx; }
    if (ty_out) { *ty_out = (int)ty; }
    return 0;
}

static int copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || !src || cap == 0) { return -1; }
    size_t len = strlen(src);
    if (len + 1 > cap) { return -1; }
    memcpy(dst, src, len + 1);
    return 0;
}

int arc_scene_default_resolve_art(void *ctx,
                                  arc_scene_art_kind kind,
                                  uint32_t id,
                                  char *path_out,
                                  size_t path_cap,
                                  uint32_t *frame_out,
                                  uint32_t *rotation_out)
{
    (void)ctx;
    if (rotation_out) { *rotation_out = 0; }
    if (!path_out || !frame_out || path_cap == 0) { return -1; }
    if (id == ARC_SCENE_UNMAPPED_ID) { return -1; }

    switch (kind) {
    case ARC_SCENE_ART_TILE:
        /* Synthetic default only: retail MS-TILEBITS (fmt-mob-sec.md §3.2) is
         * UNVERIFIED and never guessed here. */
        if (copy_str(path_out, path_cap, "art\\tile\\synth_tile.art") != 0) {
            return -1;
        }
        *frame_out = id & 3u;
        return 0;
    case ARC_SCENE_ART_OBJECT:
        /* Synthetic default only: retail AID bit layout (fmt-art.md §6) is
         * UNVERIFIED and never guessed here. */
        if (copy_str(path_out, path_cap, "art\\scenery\\synth_obj.art") != 0) {
            return -1;
        }
        *frame_out = id & 3u;
        return 0;
    case ARC_SCENE_ART_PLAYER:
        if (copy_str(path_out, path_cap, "art\\critter\\synth_player.art") != 0) {
            return -1;
        }
        *frame_out = (id > 0u) ? ((id - 1u) & 1u) : 0u;
        return 0;
    default:
        return -1;
    }
}

static int scene_walkable_bridge(void *ctx, int tx, int ty)
{
    const arc_scene *sc = (const arc_scene *)ctx;
    if (!sc) { return 0; }
    if (tx < 0 || ty < 0 || tx >= sc->prov.map_w || ty >= sc->prov.map_h) {
        return 0;
    }
    if (!sc->prov.walkable) { return 1; }
    return sc->prov.walkable(sc->prov.ctx, tx, ty) != 0;
}

arc_coop_world arc_scene_coop_world(const arc_scene *sc)
{
    arc_coop_world w;
    memset(&w, 0, sizeof w);
    if (!sc) { return w; }
    return arc_coop_los_world(&sc->los);
}

int arc_scene_init(arc_scene *sc, const arc_scene_cfg *cfg)
{
    if (!sc || !cfg || !cfg->prov.tile) { return -1; }
    if (cfg->prov.map_w <= 0 || cfg->prov.map_h <= 0) { return -1; }

    memset(sc, 0, sizeof *sc);
    sc->prov         = cfg->prov;
    sc->artres       = cfg->artres;
    sc->proj         = cfg->proj;
    if (sc->proj.map_w <= 0) { sc->proj.map_w = cfg->prov.map_w; }
    if (sc->proj.map_h <= 0) { sc->proj.map_h = cfg->prov.map_h; }
    sc->view_w       = cfg->view_w > 0 ? cfg->view_w : ARC_COOP_VIEW_W_TILES;
    sc->view_h       = cfg->view_h > 0 ? cfg->view_h : ARC_COOP_VIEW_H_TILES;
    sc->leash_radius = cfg->leash_radius > 0
        ? cfg->leash_radius
        : ARC_COOP_LEASH_RADIUS_TILES;
    sc->draw_markers = cfg->draw_markers;

    arc_coop_world base_w;
    memset(&base_w, 0, sizeof base_w);
    base_w.ctx      = sc;
    base_w.walkable = scene_walkable_bridge;
    base_w.visible  = NULL;
    base_w.map_w    = sc->prov.map_w;
    base_w.map_h    = sc->prov.map_h;
    arc_coop_los_init(&sc->los, &base_w, sc->leash_radius);

    arc_coop_cfg ccfg;
    ccfg.leash_radius_tiles = sc->leash_radius;
    ccfg.view_w_tiles       = sc->view_w;
    ccfg.view_h_tiles       = sc->view_h;

    int p1x = cfg->p1x;
    int p1y = cfg->p1y;
    if (p1x < 0) { p1x = 0; }
    if (p1y < 0) { p1y = 0; }
    if (p1x >= sc->prov.map_w) { p1x = sc->prov.map_w - 1; }
    if (p1y >= sc->prov.map_h) { p1y = sc->prov.map_h - 1; }
    arc_coop_init(&sc->coop, &ccfg, p1x, p1y);

    sc->enable_roofs    = cfg->enable_roofs ? 1 : 0;
    sc->enable_lighting = cfg->enable_lighting ? 1 : 0;
    if (cfg->ambient_r != 0 || cfg->ambient_g != 0 || cfg->ambient_b != 0 ||
        cfg->enable_lighting) {
        sc->ambient_r = (cfg->ambient_r == 0 && cfg->ambient_g == 0 &&
                         cfg->ambient_b == 0 && !cfg->enable_lighting) ? 255u : cfg->ambient_r;
        sc->ambient_g = cfg->ambient_g;
        sc->ambient_b = cfg->ambient_b;
    } else {
        sc->ambient_r = 255u;
        sc->ambient_g = 255u;
        sc->ambient_b = 255u;
    }

    arc_coop_world w = arc_scene_coop_world(sc);
    if (sc->prov.view) {
        arc_coop_cam cam = arc_coop_camera(&sc->coop, &w);
        if (sc->prov.view(sc->prov.ctx, cam.x, cam.y, cam.w, cam.h) != 0) {
            return -1;
        }
    } else {
        (void)arc_coop_camera(&sc->coop, &w);
    }

    if (cfg->p2_active) {
        int p2x = cfg->p2x;
        int p2y = cfg->p2y;
        if (p2x < 0) { p2x = 0; }
        if (p2y < 0) { p2y = 0; }
        if (p2x >= sc->prov.map_w) { p2x = sc->prov.map_w - 1; }
        if (p2y >= sc->prov.map_h) { p2y = sc->prov.map_h - 1; }
        arc_coop_join(&sc->coop, 0, p2x, p2y, &w);
    }
    return 0;
}

arc_coop_cam arc_scene_camera(const arc_scene *sc)
{
    if (!sc) {
        arc_coop_cam empty = { 0, 0, 0, 0 };
        return empty;
    }
    arc_coop_world w = arc_scene_coop_world(sc);
    return arc_coop_camera(&sc->coop, &w);
}

void arc_scene_preload_camera(arc_scene *sc)
{
    if (!sc) { return; }
    arc_coop_world w = arc_scene_coop_world(sc);
    if (sc->prov.preload || sc->prov.view) {
        /* Ensure sectors around the camera (+ 8 tile lookahead margin for
         * smooth sector boundary traversal) are resident before walkable(). */
        arc_coop_cam cam = arc_coop_camera(&sc->coop, &w);
        int vx = cam.x > 8 ? cam.x - 8 : 0;
        int vy = cam.y > 8 ? cam.y - 8 : 0;
        int vx1 = cam.x + cam.w + 8;
        int vy1 = cam.y + cam.h + 8;
        if (vx1 > sc->prov.map_w) { vx1 = sc->prov.map_w; }
        if (vy1 > sc->prov.map_h) { vy1 = sc->prov.map_h; }
        if (vx1 > vx && vy1 > vy) {
            if (sc->prov.preload) {
                sc->prov.preload(sc->prov.ctx, vx, vy, vx1 - vx, vy1 - vy);
            } else {
                sc->prov.view(sc->prov.ctx, vx, vy, vx1 - vx, vy1 - vy);
            }
        }
    }
}

arc_scene_step_res arc_scene_step(arc_scene *sc,
                                  arc_coop_move p1,
                                  arc_coop_move p2)
{
    arc_scene_step_res res;
    memset(&res, 0, sizeof res);
    if (!sc) { return res; }

    arc_scene_preload_camera(sc);
    arc_coop_world w = arc_scene_coop_world(sc);

    int old_p1x = sc->coop.p1x, old_p1y = sc->coop.p1y;
    int old_p2x = sc->coop.p2x, old_p2y = sc->coop.p2y;

    arc_coop_tick(&sc->coop, p1, p2, &w);

    res.p1_moved   = (sc->coop.p1x != old_p1x || sc->coop.p1y != old_p1y);
    res.p2_moved   = (sc->coop.p2x != old_p2x || sc->coop.p2y != old_p2y);
    res.p1_blocked = ((p1.dx != 0 || p1.dy != 0) && !res.p1_moved);
    res.p2_blocked = ((p2.dx != 0 || p2.dy != 0) && !res.p2_moved);
    res.leash_ok   = arc_coop_invariant_ok(&sc->coop, &w);
    return res;
}

int arc_scene_los(const arc_scene *sc)
{
    if (!sc) { return 0; }
    if (sc->coop.p2 == ARC_COOP_SPECTATE) { return 1; }
    return arc_coop_los_visible((void *)(uintptr_t)&sc->los,
                                sc->coop.p1x, sc->coop.p1y,
                                sc->coop.p2x, sc->coop.p2y);
}

static void draw_tile_fallback(arc_surface *surf,
                               int sx, int sy, int tw, int th,
                               uint32_t tile_word)
{
    arc_surface_fill_rect(surf, (arc_rect){ sx, sy, tw, th },
                          ARC_SCENE_FALLBACK_TILE_EDGE);
    if (tw > 2 && th > 2) {
        uint32_t tint = ((tile_word & 0x0Fu) * 0x00050307u) & 0x003F3F3Fu;
        uint32_t fill = ARC_SCENE_FALLBACK_TILE_FILL ^ tint;
        arc_surface_fill_rect(surf,
                              (arc_rect){ sx + 1, sy + 1, tw - 2, th - 2 },
                              fill);
    }
}

static void draw_obj_fallback(arc_surface *surf,
                              int sx, int sy, int tw, int th,
                              uint32_t art_id)
{
    int bw = tw / 2;
    int bh = th / 2;
    if (bw < 4) { bw = (tw > 0) ? tw : 4; }
    if (bh < 4) { bh = (th > 0) ? th : 4; }
    int bx = sx + (tw - bw) / 2;
    int by = sy + (th - bh) / 2;
    uint32_t col = ARC_SCENE_FALLBACK_OBJ_COLOR ^ ((art_id & 7u) * 0x0004080Cu);
    arc_surface_fill_rect(surf, (arc_rect){ bx, by, bw, bh }, col);
}

static int get_obj_band(const arc_scene_obj *o)
{
    if (o->object_type == 3 /* Scenery */ && (o->scenery_flags & ARC_SCENE_SCENERY_FLAG_UNDER_ALL)) {
        return 0; /* UnderAllScenery: ArcNET 100_000_000 */
    }
    if ((o->object_flags & ARC_SCENE_OBJ_FLAG_FLAT) != 0) {
        return 1; /* Flat: ArcNET 200_000_000 */
    }
    return 2; /* NonFlat: ArcNET 600_000_000 */
}

typedef struct {
    arc_scene_obj obj;
    int           iso_mode;
    int64_t       base_draw_order;
    int           same_tile_order;
    int           primary;
    int           secondary;
} scene_sort_entry;

static void init_sort_entry(scene_sort_entry *entry, const arc_scene_obj *obj, int iso_mode)
{
    entry->obj = *obj;
    entry->iso_mode = iso_mode;
    entry->same_tile_order = 0;
    if (iso_mode) {
        /* EditorMapFloorRenderBuilder.cs:3478: ((ty + tx) * 10_000_000) + ty */
        entry->base_draw_order = (((int64_t)obj->ty + obj->tx) * 10000000LL) + obj->ty;
    } else {
        /* Top-down: (ty * 10_000_000) + tx */
        entry->base_draw_order = ((int64_t)obj->ty * 10000000LL) + obj->tx;
    }

    /* EditorMapFloorRenderBuilder.cs:3510-3530: GetObjectTileOrderOffsets & Components */
    int off_x = obj->offset_x;
    int off_y = obj->offset_y;
    if (obj->object_type == 0 /* Wall */ || obj->object_type == 1 /* Portal */) {
        off_x = 0;
        int rot = (int)((obj->art_id >> 11) & 7u);
        off_y = (rot > 1 && rot < 6) ? 19 : -20;
    }
    int horizontal = (off_x - 40) / 2;
    int vertical = 2 * (off_y / 2);
    entry->primary = horizontal + vertical;
    entry->secondary = vertical - horizontal;
}

/* Same-tile insertion per ArcNET (EditorMapFloorRenderBuilder.cs:2562-2610):
 * InsertCeSameTileObject:
 * - Flat objects go before the first non-flat (or at the front if UnderAllScenery).
 * - Wall goes before an existing Portal.
 * - Portal goes after an existing Wall.
 * - Otherwise insert before the first non-flat existing object with smaller (primary, secondary).
 * - Else append. */
static void insert_ce_same_tile_object(size_t *ordered, size_t *count,
                                       const scene_sort_entry *entries, size_t new_idx)
{
    const scene_sort_entry *new_entry = &entries[new_idx];
    const arc_scene_obj *new_obj = &new_entry->obj;
    int new_flat = (new_obj->object_flags & ARC_SCENE_OBJ_FLAG_FLAT) != 0;
    int new_under_all = (new_obj->object_type == 3 /* Scenery */ &&
                         (new_obj->scenery_flags & ARC_SCENE_SCENERY_FLAG_UNDER_ALL) != 0);

    for (size_t i = 0; i < *count; i++) {
        const scene_sort_entry *existing_entry = &entries[ordered[i]];
        const arc_scene_obj *existing_obj = &existing_entry->obj;
        int existing_flat = (existing_obj->object_flags & ARC_SCENE_OBJ_FLAG_FLAT) != 0;

        if (new_flat) {
            if (!existing_flat || new_under_all) {
                for (size_t m = *count; m > i; m--) {
                    ordered[m] = ordered[m - 1];
                }
                ordered[i] = new_idx;
                (*count)++;
                return;
            }
        } else {
            if (new_obj->object_type == 0 /* Wall */ && existing_obj->object_type == 1 /* Portal */) {
                for (size_t m = *count; m > i; m--) {
                    ordered[m] = ordered[m - 1];
                }
                ordered[i] = new_idx;
                (*count)++;
                return;
            }
            if (new_obj->object_type == 1 /* Portal */ && existing_obj->object_type == 0 /* Wall */) {
                size_t ins = i + 1;
                for (size_t m = *count; m > ins; m--) {
                    ordered[m] = ordered[m - 1];
                }
                ordered[ins] = new_idx;
                (*count)++;
                return;
            }
        }

        if (existing_flat) {
            continue;
        }

        if (new_entry->primary < existing_entry->primary ||
            (new_entry->primary == existing_entry->primary && new_entry->secondary < existing_entry->secondary)) {
            for (size_t m = *count; m > i; m--) {
                ordered[m] = ordered[m - 1];
            }
            ordered[i] = new_idx;
            (*count)++;
            return;
        }
    }

    ordered[*count] = new_idx;
    (*count)++;
}

typedef struct {
    int32_t  tx;
    int32_t  ty;
    uint32_t arrival_order;
    size_t   orig_idx;
} tile_group_item;

static int compare_tile_group_items(const void *pa, const void *pb)
{
    const tile_group_item *a = (const tile_group_item *)pa;
    const tile_group_item *b = (const tile_group_item *)pb;
    if (a->tx != b->tx) return a->tx < b->tx ? -1 : 1;
    if (a->ty != b->ty) return a->ty < b->ty ? -1 : 1;
    if (a->arrival_order != b->arrival_order) return a->arrival_order < b->arrival_order ? -1 : 1;
    return a->orig_idx < b->orig_idx ? -1 : 1;
}

/* Build same_tile_order per tile in arrival order per ArcNET (EditorMapFloorRenderBuilder.cs:2532-2560) */
static int build_ce_same_tile_orders(scene_sort_entry *entries, size_t count)
{
    if (count == 0) { return 0; }
    if (count == 1) {
        entries[0].same_tile_order = 0;
        return 0;
    }

    int status = 0;
    tile_group_item stack_items[512];
    tile_group_item *items = stack_items;
    if (count > 512) {
        items = (tile_group_item *)malloc(count * sizeof(tile_group_item));
        if (!items) { items = stack_items; count = 512; status = -1; }
    }

    for (size_t i = 0; i < count; i++) {
        items[i].tx            = entries[i].obj.tx;
        items[i].ty            = entries[i].obj.ty;
        items[i].arrival_order = entries[i].obj.arrival_order;
        items[i].orig_idx      = i;
    }

    qsort(items, count, sizeof(tile_group_item), compare_tile_group_items);

    size_t stack_ordered[512];
    size_t start = 0;
    while (start < count) {
        size_t end = start + 1;
        while (end < count &&
               items[end].tx == items[start].tx &&
               items[end].ty == items[start].ty) {
            end++;
        }

        size_t group_size = end - start;
        if (group_size == 1) {
            entries[items[start].orig_idx].same_tile_order = 0;
        } else {
            size_t *ordered = stack_ordered;
            if (group_size > 512) {
                ordered = (size_t *)malloc(group_size * sizeof(size_t));
            }
            if (ordered) {
                size_t ordered_count = 0;
                for (size_t k = start; k < end; k++) {
                    insert_ce_same_tile_object(ordered, &ordered_count, entries, items[k].orig_idx);
                }
                for (size_t order = 0; order < ordered_count; order++) {
                    entries[ordered[order]].same_tile_order = (int)order;
                }
                if (ordered != stack_ordered) {
                    free(ordered);
                }
            } else {
                status = -1;
            }
        }
        start = end;
    }

    if (items != stack_items) {
        free(items);
    }
    return status;
}

/* Total-order comparator per ArcNET (EditorMapFloorRenderBuilder.cs:2750, 3873-3975):
 * 1. Band (0 = UnderAllScenery, 1 = Flat, 2 = NonFlat)
 * 2. Base Tile Draw Order
 * 3. Same Tile Order
 * 4. Tile X, Tile Y
 * 5. Stable arrival_order */
static int compare_scene_sort_entries(const void *pa, const void *pb)
{
    const scene_sort_entry *sa = (const scene_sort_entry *)pa;
    const scene_sort_entry *sb = (const scene_sort_entry *)pb;

    int band_a = get_obj_band(&sa->obj);
    int band_b = get_obj_band(&sb->obj);
    if (band_a != band_b) {
        return band_a < band_b ? -1 : 1;
    }

    if (sa->base_draw_order != sb->base_draw_order) {
        return sa->base_draw_order < sb->base_draw_order ? -1 : 1;
    }

    if (sa->same_tile_order != sb->same_tile_order) {
        return sa->same_tile_order < sb->same_tile_order ? -1 : 1;
    }

    if (sa->obj.tx != sb->obj.tx) {
        return sa->obj.tx < sb->obj.tx ? -1 : 1;
    }
    if (sa->obj.ty != sb->obj.ty) {
        return sa->obj.ty < sb->obj.ty ? -1 : 1;
    }

    if (sa->obj.arrival_order != sb->obj.arrival_order) {
        return sa->obj.arrival_order < sb->obj.arrival_order ? -1 : 1;
    }

    return 0;
}

int arc_scene_sort_objects(arc_scene_obj *objs, size_t count, int iso_mode)
{
    scene_sort_entry stack_entries[512];
    scene_sort_entry *entries = stack_entries;

    if (!objs || count <= 1u) { return 0; }
    if (count > 512u) {
        if (count > SIZE_MAX / sizeof(scene_sort_entry)) { return -1; }
        entries = malloc(count * sizeof(scene_sort_entry));
        if (!entries) { return -1; }
    }
    for (size_t i = 0; i < count; ++i) {
        init_sort_entry(&entries[i], &objs[i], iso_mode);
    }
    if (build_ce_same_tile_orders(entries, count) != 0) {
        if (entries != stack_entries) { free(entries); }
        return -1;
    }
    size_t first_unsorted = 1u;
    while (first_unsorted < count &&
           compare_scene_sort_entries(&entries[first_unsorted - 1u], &entries[first_unsorted]) <= 0) {
        ++first_unsorted;
    }
    if (first_unsorted < count) {
        if (count <= 32u) {
            for (size_t i = first_unsorted; i < count; ++i) {
                scene_sort_entry entry = entries[i];
                size_t j = i;
                while (j > 0u && compare_scene_sort_entries(&entries[j - 1u], &entry) > 0) {
                    entries[j] = entries[j - 1u];
                    --j;
                }
                entries[j] = entry;
            }
        } else {
            qsort(entries, count, sizeof(scene_sort_entry), compare_scene_sort_entries);
        }
        for (size_t i = 0; i < count; ++i) {
            objs[i] = entries[i].obj;
        }
    }
    if (entries != stack_entries) { free(entries); }
    return 0;
}

static uint32_t scene_tile_hash(const arc_scene_obj *obj)
{
    uint32_t hash = (uint32_t)obj->tx * 0x9E3779B1u ^ (uint32_t)obj->ty * 0x85EBCA77u;
    return hash ^ (hash >> 16);
}

static int scene_same_tile(const arc_scene_obj *a, const arc_scene_obj *b)
{
    return a->tx == b->tx && a->ty == b->ty;
}

/* Equal arrival orders use input position as a tie-breaker, which can change
 * a static tile's order when the full sorter runs again. */
static int scene_static_arrivals_unique(const arc_scene_obj *objs, size_t count,
                                        const uint8_t *collide, size_t untouched_n)
{
    if (untouched_n <= 1) { return 1; }

    size_t stack_slots[1024];
    size_t *slots = stack_slots;
    size_t cap = 4;
    while (cap / 2 < untouched_n) {
        if (cap > SIZE_MAX / 2) { return -1; }
        cap *= 2;
    }
    if (cap > sizeof stack_slots / sizeof *stack_slots) {
        if (cap > SIZE_MAX / sizeof *slots) { return -1; }
        slots = calloc(cap, sizeof *slots);
        if (!slots) { return -1; }
    } else {
        memset(slots, 0, cap * sizeof *slots);
    }

    int unique = 1;
    for (size_t i = 0; i < count; ++i) {
        if (collide[i]) { continue; }
        uint32_t hash = scene_tile_hash(&objs[i]) ^ objs[i].arrival_order * 0x27D4EB2Du;
        size_t slot = (hash ^ (hash >> 16)) & (cap - 1);
        while (slots[slot] != 0) {
            const arc_scene_obj *other = &objs[slots[slot] - 1];
            if (other->arrival_order == objs[i].arrival_order && scene_same_tile(other, &objs[i])) {
                unique = 0;
                break;
            }
            slot = (slot + 1) & (cap - 1);
        }
        if (!unique) { break; }
        slots[slot] = i + 1;
    }

    if (slots != stack_slots) { free(slots); }
    return unique;
}

int arc_scene_merge_sorted_objects(const arc_scene_obj *static_sorted, size_t static_n,
                                   const arc_scene_obj *dyn_objs, size_t dyn_n,
                                   int iso_mode, arc_scene_obj *out, size_t out_cap)
{
    if (!out || static_n > out_cap || dyn_n > out_cap - static_n) { return -1; }
    if (static_n > 0 && !static_sorted) { return -1; }
    if (dyn_n > 0 && !dyn_objs) { return -1; }

    size_t total = static_n + dyn_n;
    if (total == 0) { return 0; }
    if (total > SIZE_MAX / sizeof *out) { return -1; }
    if (dyn_n == 0) {
        memcpy(out, static_sorted, static_n * sizeof *out);
        return 0;
    }
    if (static_n == 0) {
        memcpy(out, dyn_objs, dyn_n * sizeof *out);
        return arc_scene_sort_objects(out, dyn_n, iso_mode);
    }
    if (dyn_n > 128u) { goto sort_all; }

    uint16_t tile_slots[256] = {0};
    int32_t min_coord = iso_mode ? dyn_objs[0].ty : dyn_objs[0].tx;
    int32_t max_coord = min_coord;
    for (size_t i = 0; i < dyn_n; ++i) {
        const arc_scene_obj *obj = &dyn_objs[i];
        int32_t coord = iso_mode ? obj->ty : obj->tx;
        if (coord < min_coord) { min_coord = coord; }
        if (coord > max_coord) { max_coord = coord; }
        size_t slot = scene_tile_hash(obj) & 255u;
        while (tile_slots[slot] && !scene_same_tile(obj, &dyn_objs[tile_slots[slot] - 1])) {
            slot = (slot + 1) & 255u;
        }
        tile_slots[slot] = (uint16_t)(i + 1);
    }

    uint8_t stack_collide[4096];
    uint8_t *collide = stack_collide;
    if (static_n > sizeof stack_collide) {
        collide = calloc(static_n, sizeof *collide);
        if (!collide) { return -1; }
    }
    size_t coll_n = 0;
    for (size_t i = 0; i < static_n; ++i) {
        const arc_scene_obj *obj = &static_sorted[i];
        int32_t coord = iso_mode ? obj->ty : obj->tx;
        if (coord < min_coord) { min_coord = coord; }
        if (coord > max_coord) { max_coord = coord; }
        size_t slot = scene_tile_hash(obj) & 255u;
        while (tile_slots[slot] && !scene_same_tile(obj, &dyn_objs[tile_slots[slot] - 1])) {
            slot = (slot + 1) & 255u;
        }
        collide[i] = tile_slots[slot] != 0;
        coll_n += collide[i];
    }

    /* A span below the depth stride guarantees different tiles have different
     * depth keys, so cross-stream comparisons can ignore same-tile order. */
    int can_merge = (int64_t)max_coord - min_coord < 10000000LL;
    if (can_merge) {
        can_merge = scene_static_arrivals_unique(static_sorted, static_n, collide, static_n - coll_n);
    }
    if (can_merge <= 0) {
        if (collide != stack_collide) { free(collide); }
        if (can_merge < 0) { return -1; }
        goto sort_all;
    }

    size_t mix_n = coll_n + dyn_n;
    arc_scene_obj stack_mix[512];
    arc_scene_obj *mix = stack_mix;
    if (mix_n > sizeof stack_mix / sizeof *stack_mix) {
        mix = malloc(mix_n * sizeof *mix);
        if (!mix) {
            if (collide != stack_collide) { free(collide); }
            return -1;
        }
    }
    size_t mi = 0;
    for (size_t i = 0; i < static_n; ++i) {
        if (collide[i]) { mix[mi++] = static_sorted[i]; }
    }
    memcpy(mix + coll_n, dyn_objs, dyn_n * sizeof *mix);

    int status = arc_scene_sort_objects(mix, mix_n, iso_mode);
    if (status == 0) {
        size_t oi = 0;
        mi = 0;
        scene_sort_entry mix_entry;
        init_sort_entry(&mix_entry, &mix[0], iso_mode);
        for (size_t i = 0; i < static_n; ++i) {
            if (collide[i]) { continue; }
            scene_sort_entry static_entry;
            init_sort_entry(&static_entry, &static_sorted[i], iso_mode);
            while (mi < mix_n && compare_scene_sort_entries(&static_entry, &mix_entry) > 0) {
                out[oi++] = mix[mi++];
                if (mi < mix_n) { init_sort_entry(&mix_entry, &mix[mi], iso_mode); }
            }
            out[oi++] = static_sorted[i];
        }
        memcpy(out + oi, mix + mi, (mix_n - mi) * sizeof *out);
    }

    if (mix != stack_mix) { free(mix); }
    if (collide != stack_collide) { free(collide); }
    return status;

sort_all:
    memcpy(out, static_sorted, static_n * sizeof *out);
    memcpy(out + static_n, dyn_objs, dyn_n * sizeof *out);
    return arc_scene_sort_objects(out, total, iso_mode);
}

static void draw_player_marker(arc_scene *sc,
                               arc_surface *surf,
                               arc_scene_art_resolver resolver,
                               arc_coop_cam cam,
                               int tw_px, int th_px,
                               int tx, int ty,
                               uint32_t player_id,
                               uint32_t badge_color,
                               uint32_t *frame_fallbacks)
{
    if (tx < cam.x || tx >= cam.x + cam.w ||
        ty < cam.y || ty >= cam.y + cam.h) {
        return;
    }

    int sx = 0, sy = 0;
    int off_x = (player_id == 1u) ? sc->p1_off_x : sc->p2_off_x;
    int off_y = (player_id == 1u) ? sc->p1_off_y : sc->p2_off_y;
    arc_scene_tile_to_screen(&sc->proj, cam, tx, ty, off_x, off_y, &sx, &sy);

    char path[ARC_SCENE_PATH_MAX];
    uint32_t frame = 0;
    uint32_t rot = 0;
    const uint32_t *px = NULL;
    uint32_t w = 0, h = 0;
    const uint16_t *row_x0 = NULL, *row_x1 = NULL;
    int partial_alpha = 0;
    int spans_solid = 0;
    int res_ok = 0;
    int32_t cx = 0, cy = 0;
    int has_metrics = 0;

    if (resolver &&
        resolver(sc->prov.ctx, ARC_SCENE_ART_PLAYER, player_id,
                 path, sizeof path, &frame, &rot) == 0) {
        res_ok = 1;
        if (sc->artres != NULL) {
            const arc_artres_parsed *pa = arc_artres_touch_parsed(sc->artres, path);
            uint32_t flat_frame = frame;
            if (sc->proj.iso_mode) {
                const arc_art *art = arc_artres_parsed_get_art(pa);
                if (art && art->hdr.frame_count > 0) {
                    int is_static = (art->hdr.flags & ARC_ART_FLAG_STATIC) != 0;
                    uint32_t eff_rot = is_static ? 1u : 8u;
                    uint32_t sdir = rot % eff_rot;
                    uint32_t f_mod = frame % art->hdr.frame_count;
                    uint32_t dir_frame = 0;
                    if (arc_art_frame_index(art, sdir, f_mod,
                                            &dir_frame) == 0) {
                        flat_frame = dir_frame;
                    }
                }
                if (arc_artres_parsed_frame_metrics(pa, flat_frame, &w, &h, &cx, &cy) == 0) {
                    has_metrics = 1;
                }
            }
            int pal = (player_id == 1u) ? sc->p1_pal : sc->p2_pal;
            px = arc_artres_use_parsed_spans(sc->artres, pa, flat_frame,
                                           (uint8_t)(pal >= 0 && pal < 4 ? pal : UINT8_MAX),
                                           &w, &h, &row_x0, &row_x1,
                                           &partial_alpha, &spans_solid);
        }
    }

    if (sc->proj.iso_mode && player_id == 2u && px != NULL &&
        tx == sc->coop.p1x && ty == sc->coop.p1y) {
        sx += 32;
        sy += 16;
    }

    if (sc->proj.iso_mode) {
        if (px && w > 0 && h > 0) {
            int dx = (has_metrics && (cx != 0 || cy != 0)) ? (sx - cx) : (sx - (int)w / 2);
            int dy = (has_metrics && (cx != 0 || cy != 0)) ? ((sy + 20) - cy) : (sy + (th_px - (int)h) / 2);
            arc_surface_blit_argb_spans_solid(surf, px, (int)w, (int)h, dx, dy,
                                             row_x0, row_x1, partial_alpha, spans_solid, 0);
            sc->stats.player_sprites_drawn++;
        } else {
            /* Synthetic fallback marker collar when no critter sprite is present */
            int mw = tw_px / 3;
            int mh = th_px / 3;
            if (mw < 4) { mw = (tw_px > 2) ? tw_px - 2 : 2; }
            if (mh < 4) { mh = (th_px > 2) ? th_px - 2 : 2; }
            int mx = sx - mw / 2;
            int my = sy + (th_px - mh) / 2;
            arc_surface_fill_rect(surf, (arc_rect){ mx, my, mw, mh }, badge_color);
            if (mw > 2 && mh > 2) {
                arc_surface_fill_rect(surf,
                                      (arc_rect){ mx + 1, my + 1, mw - 2, mh - 2 },
                                      0xFF181820u);
            }
            if (res_ok) {
                sc->stats.fallback_draws++;
                (*frame_fallbacks)++;
            }
        }
    } else {
        if (px && w > 0 && h > 0) {
            int dx = sx + (tw_px - (int)w) / 2;
            int dy = sy + (th_px - (int)h) / 2;
            arc_surface_blit_argb_spans_solid(surf, px, (int)w, (int)h, dx, dy,
                                             row_x0, row_x1, partial_alpha, spans_solid, 0);
            sc->stats.player_sprites_drawn++;
        } else if (res_ok) {
            sc->stats.fallback_draws++;
            (*frame_fallbacks)++;
        }

        /* Distinct P1/P2 marker collar so both players are always identifiable. */
        int mw = tw_px / 3;
        int mh = th_px / 3;
        if (mw < 4) { mw = (tw_px > 2) ? tw_px - 2 : 2; }
        if (mh < 4) { mh = (th_px > 2) ? th_px - 2 : 2; }
        int mx = sx + (tw_px - mw) / 2;
        int my = sy + (th_px - mh) / 2;
        arc_surface_fill_rect(surf, (arc_rect){ mx, my, mw, mh }, badge_color);
        if (mw > 2 && mh > 2) {
            arc_surface_fill_rect(surf,
                                  (arc_rect){ mx + 1, my + 1, mw - 2, mh - 2 },
                                  0xFF181820u);
        }
    }
}

/* B-116 visible P2 target-cursor overlay: deterministic compositor-only
 * markers for the P2 pad's aim cursor (B-114 right-stick pixel) and the
 * confirmed companion move-target tile (B-112). Fixed integer geometry —
 * a crosshair (4-px arms with a 4-px gap around the exact aim pixel) and
 * tile corner brackets (arm length 1/4 tile, thickness 1/8 tile, min 4/1 px)
 * — so every render of the same overlay state is byte-identical across
 * architectures; arc_surface_fill_rect clips at surface bounds. Drawn on
 * top of tiles, objects, and player markers; never mutates simulation
 * state, so an inactive overlay (both flags 0) leaves frames byte-identical
 * to the pre-overlay renderer (scene-hash stable). */
static void draw_p2_target_overlay(arc_scene *sc, arc_surface *surf,
                                   arc_coop_cam cam, int tw_px, int th_px)
{
    if (sc->p2_target_active) {
        int tx = sc->p2_target_tx, ty = sc->p2_target_ty;
        if (tx >= cam.x && tx < cam.x + cam.w &&
            ty >= cam.y && ty < cam.y + cam.h) {
            int sx = 0, sy = 0;
            arc_scene_tile_to_screen(&sc->proj, cam, tx, ty, 0, 0, &sx, &sy);
            int alx = tw_px / 4; if (alx < 4) alx = 4;
            int aly = th_px / 4; if (aly < 4) aly = 4;
            int tkx = tw_px / 8; if (tkx < 1) tkx = 1;
            int tky = th_px / 8; if (tky < 1) tky = 1;
            /* Corner brackets: top-left, top-right, bottom-left, bottom-right. */
            arc_surface_fill_rect(surf, (arc_rect){ sx, sy, alx, tky },
                                  ARC_SCENE_P2_TARGET_COLOR);
            arc_surface_fill_rect(surf, (arc_rect){ sx, sy, tkx, aly },
                                  ARC_SCENE_P2_TARGET_COLOR);
            arc_surface_fill_rect(surf,
                                  (arc_rect){ sx + tw_px - alx, sy, alx, tky },
                                  ARC_SCENE_P2_TARGET_COLOR);
            arc_surface_fill_rect(surf,
                                  (arc_rect){ sx + tw_px - tkx, sy, tkx, aly },
                                  ARC_SCENE_P2_TARGET_COLOR);
            arc_surface_fill_rect(surf,
                                  (arc_rect){ sx, sy + th_px - tky, alx, tky },
                                  ARC_SCENE_P2_TARGET_COLOR);
            arc_surface_fill_rect(surf,
                                  (arc_rect){ sx, sy + th_px - aly, tkx, aly },
                                  ARC_SCENE_P2_TARGET_COLOR);
            arc_surface_fill_rect(surf,
                                  (arc_rect){ sx + tw_px - alx, sy + th_px - tky,
                                              alx, tky },
                                  ARC_SCENE_P2_TARGET_COLOR);
            arc_surface_fill_rect(surf,
                                  (arc_rect){ sx + tw_px - tkx, sy + th_px - aly,
                                              tkx, aly },
                                  ARC_SCENE_P2_TARGET_COLOR);
        }
    }

    if (sc->p2_aim_active) {
        int ax = sc->p2_aim_x, ay = sc->p2_aim_y;
        arc_surface_fill_rect(surf, (arc_rect){ ax, ay, 1, 1 },
                              ARC_SCENE_P2_CURSOR_COLOR);
        arc_surface_fill_rect(surf, (arc_rect){ ax - 9, ay, 5, 1 },
                              ARC_SCENE_P2_CURSOR_COLOR);
        arc_surface_fill_rect(surf, (arc_rect){ ax + 5, ay, 5, 1 },
                              ARC_SCENE_P2_CURSOR_COLOR);
        arc_surface_fill_rect(surf, (arc_rect){ ax, ay - 9, 1, 5 },
                              ARC_SCENE_P2_CURSOR_COLOR);
        arc_surface_fill_rect(surf, (arc_rect){ ax, ay + 5, 1, 5 },
                              ARC_SCENE_P2_CURSOR_COLOR);
    }
}

void arc_scene_set_p2_overlay(arc_scene *sc, int aim_active, int aim_x, int aim_y,
                              int target_active, int target_tx, int target_ty)
{
    if (!sc) return;
    sc->p2_aim_active    = aim_active ? 1 : 0;
    sc->p2_aim_x         = aim_x;
    sc->p2_aim_y         = aim_y;
    sc->p2_target_active = target_active ? 1 : 0;
    sc->p2_target_tx     = target_tx;
    sc->p2_target_ty     = target_ty;
}

void arc_scene_set_roofs(arc_scene *sc, int enable)
{
    if (!sc) return;
    enable = !!enable;
    if (sc->enable_roofs != enable) {
        sc->roof_cache_valid = 0;
        sc->enable_roofs = enable;
    }
}

void arc_scene_set_roof_focus(arc_scene *sc, int active, int tx, int ty)
{
    if (!sc) return;
    active = !!active;
    if (sc->roof_focus_active != active || sc->roof_focus_tx != tx ||
        sc->roof_focus_ty != ty) {
        sc->roof_cache_valid = 0;
    }
    sc->roof_focus_active = active;
    sc->roof_focus_tx     = tx;
    sc->roof_focus_ty     = ty;
}

void arc_scene_set_lighting(arc_scene *sc, int enable,
                            uint8_t ambient_r, uint8_t ambient_g, uint8_t ambient_b)
{
    if (!sc) return;
    sc->enable_lighting = enable ? 1 : 0;
    sc->ambient_r       = ambient_r;
    sc->ambient_g       = ambient_g;
    sc->ambient_b       = ambient_b;
}

void arc_scene_set_fow(arc_scene *sc, const arc_fow *fow, int enabled)
{
    if (!sc) return;
    sc->fow = fow;
    sc->enable_fow = (enabled && fow) ? 1 : 0;
}

void arc_scene_set_anim_time_ms(arc_scene *sc, uint32_t anim_time_ms)
{
    if (!sc) { return; }
    sc->anim_time_ms = anim_time_ms;
}

static int roof_cell_has_roof(const arc_scene *sc, int cx, int cy)
{
    if (!sc || !sc->prov.roof || cx < 0 || cy < 0) return 0;
    int tx = cx << 2;
    int ty = cy << 2;
    if (tx >= sc->prov.map_w || ty >= sc->prov.map_h) return 0;
    uint32_t roof_aid = sc->prov.roof(sc->prov.ctx, tx, ty);
    return (roof_aid != 0u && roof_aid != 0xFFFFFFFFu) ? 1 : 0;
}

int arc_scene_resolve_object_cached(arc_scene *sc, arc_scene_art_resolver resolver,
                                    uint64_t eff_gen, uint32_t art_id,
                                    char path_out[ARC_SCENE_PATH_MAX],
                                    uint32_t *frame_out, uint32_t *rot_out)
{
    if (!sc || !resolver || !path_out || !frame_out || !rot_out) { return 0; }
    uint32_t slot = (art_id ^ (art_id >> 12) ^ (art_id >> 21)) & 255u;
    arc_scene_resolve_entry *entry = &sc->resolve_cache[slot];
    if (!entry->valid || entry->art_id != art_id || entry->gen != eff_gen ||
        entry->prov_ctx != sc->prov.ctx || entry->resolver != resolver) {
        entry->art_id = art_id;
        entry->gen = eff_gen;
        entry->prov_ctx = sc->prov.ctx;
        entry->resolver = resolver;
        entry->frame = 0;
        entry->rot = 0;
        entry->res_ok = resolver(sc->prov.ctx, ARC_SCENE_ART_OBJECT, art_id,
                                 entry->path, sizeof entry->path,
                                 &entry->frame, &entry->rot) == 0;
        entry->valid = 1u;
    }
    if (entry->res_ok) {
        memcpy(path_out, entry->path, sizeof entry->path);
        *frame_out = entry->frame;
        *rot_out = entry->rot;
    }
    return entry->res_ok;
}

static void roof_seed_cell(const arc_scene *sc, int gx0, int gy0, int gw, int gh,
                           uint8_t hidden[32 * 32], uint16_t q[32 * 32],
                           int *q_tail, int cx, int cy)
{
    int lx = cx - gx0;
    int ly = cy - gy0;
    if (lx < 0 || lx >= gw || ly < 0 || ly >= gh) return;
    int idx = ly * gw + lx;
    if (hidden[idx] || !roof_cell_has_roof(sc, cx, cy)) return;
    hidden[idx] = 1u;
    q[(*q_tail)++] = (uint16_t)idx;
}

void arc_scene_update_roof_mask(arc_scene *sc, int x0, int y0, int x1, int y1,
                                uint64_t eff_gen)
{
    if (!sc || !sc->enable_roofs || !sc->prov.roof) { return; }

    int rx0 = (x0 >= 4) ? ((x0 - 4) & ~3) : 0;
    int ry0 = (y0 >= 4) ? ((y0 - 4) & ~3) : 0;
    int rx1 = (x1 <= sc->prov.map_w - 4) ? (x1 + 4) : sc->prov.map_w;
    int ry1 = (y1 <= sc->prov.map_h - 4) ? (y1 + 4) : sc->prov.map_h;

    /* Zero-heap fixed 32x32 cell BFS flood-fill over 4x4 roof cells. */
    int map_cw = (sc->prov.map_w > 0) ? ((sc->prov.map_w - 1) / 4 + 1) : 0;
    int map_ch = (sc->prov.map_h > 0) ? ((sc->prov.map_h - 1) / 4 + 1) : 0;
    int vis_cx0 = rx0 >> 2;
    int vis_cy0 = ry0 >> 2;
    int vis_cx1 = (rx1 > 0) ? ((rx1 - 1) / 4 + 1) : 0;
    int vis_cy1 = (ry1 > 0) ? ((ry1 - 1) / 4 + 1) : 0;
    int gx0 = vis_cx0 + (vis_cx1 - vis_cx0) / 2 - 16;
    int gy0 = vis_cy0 + (vis_cy1 - vis_cy0) / 2 - 16;
    if (gx0 + 32 > map_cw) gx0 = map_cw - 32;
    if (gy0 + 32 > map_ch) gy0 = map_ch - 32;
    if (gx0 < 0) gx0 = 0;
    if (gy0 < 0) gy0 = 0;
    int gw = map_cw - gx0;
    int gh = map_ch - gy0;
    if (gw > 32) gw = 32;
    if (gh > 32) gh = 32;

    int p1cx = sc->coop.p1x >> 2, p1cy = sc->coop.p1y >> 2;
    int p2act = sc->coop.p2 != ARC_COOP_SPECTATE;
    int p2cx = p2act ? sc->coop.p2x >> 2 : 0;
    int p2cy = p2act ? sc->coop.p2y >> 2 : 0;
    int foc_act = sc->roof_focus_active;
    int foc_cx = foc_act ? sc->roof_focus_tx >> 2 : 0;
    int foc_cy = foc_act ? sc->roof_focus_ty >> 2 : 0;
    if (sc->roof_cache_valid && sc->roof_cache_gx0 == gx0 &&
        sc->roof_cache_gy0 == gy0 && sc->roof_cache_gw == gw &&
        sc->roof_cache_gh == gh && sc->roof_cache_p1cx == p1cx &&
        sc->roof_cache_p1cy == p1cy && sc->roof_cache_p2act == p2act &&
        sc->roof_cache_p2cx == p2cx && sc->roof_cache_p2cy == p2cy &&
        sc->roof_cache_foc_act == foc_act && sc->roof_cache_foc_cx == foc_cx &&
        sc->roof_cache_foc_cy == foc_cy && sc->roof_cache_gen == eff_gen &&
        sc->roof_cache_prov_ctx == sc->prov.ctx) {
        return;
    }

    uint8_t *hidden = sc->roof_hidden_cache;
    uint16_t q[32 * 32];
    memset(hidden, 0, sizeof sc->roof_hidden_cache);
    int q_head = 0, q_tail = 0;

    if (gw > 0 && gh > 0) {
        roof_seed_cell(sc, gx0, gy0, gw, gh, hidden, q, &q_tail,
                       p1cx, p1cy);
        if (p2act) {
            roof_seed_cell(sc, gx0, gy0, gw, gh, hidden, q, &q_tail, p2cx, p2cy);
        }
        if (foc_act) {
            roof_seed_cell(sc, gx0, gy0, gw, gh, hidden, q, &q_tail, foc_cx, foc_cy);
        }

        static const int k_dx[4] = { 1, -1, 0, 0 };
        static const int k_dy[4] = { 0, 0, 1, -1 };
        while (q_head < q_tail) {
            int cur = (int)q[q_head++];
            int lx = cur % gw;
            int ly = cur / gw;
            for (int d = 0; d < 4; d++) {
                int nx = lx + k_dx[d];
                int ny = ly + k_dy[d];
                if (nx < 0 || nx >= gw || ny < 0 || ny >= gh) continue;
                int nidx = ny * gw + nx;
                if (hidden[nidx]) continue;
                if (!roof_cell_has_roof(sc, gx0 + nx, gy0 + ny)) continue;
                hidden[nidx] = 1u;
                q[q_tail++] = (uint16_t)nidx;
            }
        }
    }

    sc->roof_cache_gx0 = gx0;
    sc->roof_cache_gy0 = gy0;
    sc->roof_cache_gw = gw;
    sc->roof_cache_gh = gh;
    sc->roof_cache_p1cx = p1cx;
    sc->roof_cache_p1cy = p1cy;
    sc->roof_cache_p2act = p2act;
    sc->roof_cache_p2cx = p2cx;
    sc->roof_cache_p2cy = p2cy;
    sc->roof_cache_foc_act = foc_act;
    sc->roof_cache_foc_cx = foc_cx;
    sc->roof_cache_foc_cy = foc_cy;
    sc->roof_cache_gen = eff_gen;
    sc->roof_cache_prov_ctx = sc->prov.ctx;
    sc->roof_cache_valid = 1;
}

static void draw_roof_layer(arc_scene *sc, arc_surface *surf,
                            arc_scene_art_resolver resolver, arc_coop_cam cam,
                            int tw_px, int th_px,
                            int x0, int y0, int x1, int y1, uint64_t eff_gen)
{
    if (!sc->enable_roofs || !sc->prov.roof) { return; }

    arc_scene_update_roof_mask(sc, x0, y0, x1, y1, eff_gen);
    int rx0 = (x0 >= 4) ? ((x0 - 4) & ~3) : 0;
    int ry0 = (y0 >= 4) ? ((y0 - 4) & ~3) : 0;
    int rx1 = (x1 <= sc->prov.map_w - 4) ? (x1 + 4) : sc->prov.map_w;
    int ry1 = (y1 <= sc->prov.map_h - 4) ? (y1 + 4) : sc->prov.map_h;
    int gw = sc->roof_cache_gw, gh = sc->roof_cache_gh;

    for (int ry = ry0; ry < ry1; ry += 4) {
        for (int rx = rx0; rx < rx1; rx += 4) {
            int lx = (rx >> 2) - sc->roof_cache_gx0;
            int ly = (ry >> 2) - sc->roof_cache_gy0;
            if (lx >= 0 && lx < gw && ly >= 0 && ly < gh &&
                sc->roof_hidden_cache[ly * gw + lx]) {
                continue;
            }
            uint32_t roof_aid = sc->prov.roof(sc->prov.ctx, rx, ry);
            if (roof_aid == 0u || roof_aid == 0xFFFFFFFFu) { continue; }

            char path[ARC_SCENE_PATH_MAX];
            uint32_t frame = 0, rot = 0;
            if (!arc_scene_resolve_object_cached(sc, resolver, eff_gen, roof_aid,
                                                 path, &frame, &rot)) {
                continue;
            }
            if (!sc->artres) { continue; }

            uint32_t flat_frame = frame;
            const arc_artres_parsed *pa = arc_artres_touch_parsed(sc->artres, path);
            const arc_art *art = arc_artres_parsed_get_art(pa);
            if (art && art->hdr.frame_count > 0 && art->hdr.rotations > 0) {
                int is_static = (art->hdr.flags & ARC_ART_FLAG_STATIC) != 0;
                uint32_t sdir = is_static ? 0u : (rot % 8u);
                if (sdir >= art->hdr.rotations) { sdir = 0u; }
                uint32_t dir_frame = 0;
                if (arc_art_frame_index(art, sdir,
                                        frame % art->hdr.frame_count,
                                        &dir_frame) == 0) {
                    flat_frame = dir_frame;
                }
            }

            uint32_t w = 0, h = 0;
            int32_t cx = 0, cy = 0;
            if (arc_artres_parsed_frame_metrics(pa, flat_frame, &w, &h, &cx, &cy) != 0 ||
                w == 0 || h == 0) {
                continue;
            }

            int sx = 0, sy = 0;
            arc_scene_tile_to_screen(&sc->proj, cam, rx, ry, 0, 0, &sx, &sy);
            int dx = 0, dy = 0;
            if (sc->proj.iso_mode) {
                dx = sx - cx;
                dy = (sy + 20) - cy;
            } else {
                dx = sx + (tw_px - (int)w) / 2;
                dy = sy + (th_px - (int)h) / 2;
            }
            int64_t x1_b = (int64_t)dx + (int64_t)w;
            int64_t y1_b = (int64_t)dy + (int64_t)h;
            if (x1_b <= 0 || dx >= surf->w || y1_b <= 0 || dy >= surf->h) {
                continue;
            }
            const uint16_t *row_x0 = NULL, *row_x1 = NULL;
            int partial_alpha = 0;
            int spans_solid = 0;
            const uint32_t *px = arc_artres_use_parsed_spans(
                sc->artres, pa, flat_frame, UINT8_MAX, &w, &h,
                &row_x0, &row_x1, &partial_alpha, &spans_solid);
            if (!px || w == 0 || h == 0) { continue; }
            arc_scene_distinct_record(&sc->distinct, path);
            if (sc->proj.iso_mode && (roof_aid & 1u) != 0u) {
                arc_surface_blit_argb_spans_solid(surf, px, (int)w, (int)h, dx, dy,
                                                 row_x0, row_x1, partial_alpha, spans_solid, 1);
            } else {
                arc_surface_blit_argb_spans_solid(surf, px, (int)w, (int)h, dx, dy,
                                                 row_x0, row_x1, partial_alpha, spans_solid, 0);
            }
            sc->stats.objects_drawn++;
        }
    }
}

typedef struct {
    int     sx, sy;
    int     tx, ty;
    uint8_t r, g, b;
} arc_screen_light;

static int project_view_light(const arc_scene_proj *proj, arc_coop_cam cam,
                              const arc_scene_light *light, int surf_w, int surf_h,
                              int radius, arc_screen_light *out)
{
    if ((light->r | light->g | light->b) == 0) { return 0; }
    int sx = 0, sy = 0;
    arc_scene_tile_to_screen(proj, cam, light->tx, light->ty,
                             light->offset_x, light->offset_y, &sx, &sy);
    if (proj->iso_mode) { sy += 20; }
    if (sx < -radius || sx > surf_w + radius ||
        sy < -radius || sy > surf_h + radius) {
        return 0;
    }
    *out = (arc_screen_light){ sx, sy, light->tx, light->ty, light->r, light->g, light->b };
    return 1;
}

enum { SCENE_SHADOW_CACHE_SIZE = 64 };

static int scene_clamp_tile(int64_t tile, int last)
{
    return tile < 0 ? 0 : tile > last ? last : (int)tile;
}

static int scene_light_ray_atten(const uint8_t *blocked, int bx0, int by0, int bw, int bh,
                                 const arc_scene *sc, int ltx, int lty, int vtx, int vty)
{
    int x = ltx, y = lty;
    int64_t dx = llabs((int64_t)vtx - ltx);
    int64_t dy = -llabs((int64_t)vty - lty);
    int sx = ltx < vtx ? 1 : -1;
    int sy = lty < vty ? 1 : -1;
    int64_t err = dx + dy;
    int hits = 0;
    while (x != vtx || y != vty) {
        int64_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x += sx; }
        if (e2 <= dx) { err += dx; y += sy; }
        if (x == vtx && y == vty) { break; }
        /* Sconces can sit on or next to blocked tiles. */
        if (llabs((int64_t)x - ltx) <= 1 && llabs((int64_t)y - lty) <= 1) { continue; }
        if (x < 0 || x >= sc->prov.map_w || y < 0 || y >= sc->prov.map_h) { continue; }

        int cx = x - bx0, cy = y - by0;
        int solid = cx >= 0 && cx < bw && cy >= 0 && cy < bh
                  ? blocked[cy * bw + cx] : !sc->prov.walkable(sc->prov.ctx, x, y);
        if (solid && ++hits == 2) { return 0; }
    }
    return hits ? 56 : 256;
}

static int scene_fow_scale(const arc_scene *sc, arc_coop_cam cam, int px, int py)
{
    int tx, ty;
    int scale = 20;
    if (arc_scene_screen_to_tile(&sc->proj, cam, px, py, &tx, &ty) == 0 &&
        tx >= 0 && tx < sc->prov.map_w && ty >= 0 && ty < sc->prov.map_h) {
        uint8_t st = arc_fow_tile_state(sc->fow, tx, ty);
        scale = (st == ARC_FOW_VISIBLE) ? 255 : (st == ARC_FOW_EXPLORED) ? 118 : 20;
    }
    return scale;
}

static void filter_scene_fow(const arc_scene *sc, arc_coop_cam cam,
                             int vw, int vh, int bshift, uint8_t *fow_filt)
{
    uint8_t fow_lum[ARC_SCENE_LIGHT_VH * ARC_SCENE_LIGHT_VW];
    for (int vy = 0; vy < vh; vy++) {
        int py = vy << bshift;
        for (int vx = 0; vx < vw; vx++) {
            fow_lum[vy * vw + vx] = (uint8_t)scene_fow_scale(sc, cam, vx << bshift, py);
        }
    }

    for (int vy = 0; vy < vh; vy++) {
        int row = vy * vw;
        int up = vy > 0 ? row - vw : row;
        int down = vy + 1 < vh ? row + vw : row;
        for (int vx = 0; vx < vw; vx++) {
            int vi = row + vx;
            uint8_t c = fow_lum[vi];
            uint8_t l = fow_lum[vx > 0 ? vi - 1 : vi];
            uint8_t r = fow_lum[vx + 1 < vw ? vi + 1 : vi];
            uint8_t u = fow_lum[up + vx];
            uint8_t d = fow_lum[down + vx];
            fow_filt[vi] = (uint8_t)(((uint32_t)c * 4u + l + r + u + d + 4u) >> 3);
        }
    }
}

int arc_scene_compute_light_grid_ex(const arc_scene *sc, int surf_w, int surf_h,
                                    arc_coop_cam cam,
                                    const arc_scene_light_opts *opts,
                                    arc_scene_light_grid *out)
{
    if (!out) { return 0; }
    out->uniform_white = 1;
    out->bshift = out->bsize = out->gw = out->gh = out->vw = out->vh = 0;
    if (!sc || surf_w <= 0 || surf_h <= 0) { return 0; }
    if (!((sc->enable_lighting &&
           (sc->ambient_r != 255u || sc->ambient_g != 255u || sc->ambient_b != 255u)) ||
          (sc->enable_fow && sc->fow != NULL))) {
        return 0;
    }

    int bshift = (opts && opts->min_bshift >= 3 && opts->min_bshift <= 6)
               ? opts->min_bshift : 4;
    int gw = ((surf_w - 1) >> bshift) + 1;
    int gh = ((surf_h - 1) >> bshift) + 1;
    while ((gw >= ARC_SCENE_LIGHT_VW || gh >= ARC_SCENE_LIGHT_VH) && bshift < 10) {
        bshift++;
        gw = ((surf_w - 1) >> bshift) + 1;
        gh = ((surf_h - 1) >> bshift) + 1;
    }
    if (gw >= ARC_SCENE_LIGHT_VW || gh >= ARC_SCENE_LIGHT_VH) { return 0; }
    out->bshift = bshift;
    out->bsize = 1 << bshift;
    out->gw = gw;
    out->gh = gh;
    int vw = out->vw = gw + 1;
    int vh = out->vh = gh + 1;

    arc_screen_light vlights[ARC_SCENE_MAX_VIEW_LIGHTS];
    size_t n_vlights = 0;
    int radius = sc->proj.iso_mode ? 240 : 128;
    int64_t r2 = (int64_t)radius * (int64_t)radius;

    if (sc->enable_lighting && sc->prov.light_count && sc->prov.light_at) {
        size_t total = sc->prov.light_count(sc->prov.ctx);
        for (size_t i = 0; i < total && n_vlights < ARC_SCENE_MAX_VIEW_LIGHTS; i++) {
            arc_scene_light sl;
            if (sc->prov.light_at(sc->prov.ctx, i, &sl) != 0) { continue; }
            n_vlights += project_view_light(&sc->proj, cam, &sl, surf_w, surf_h,
                                            radius, &vlights[n_vlights]);
        }
    }
    if (sc->enable_lighting && opts && opts->extra_lights) {
        for (size_t i = 0; i < opts->extra_light_count && n_vlights < ARC_SCENE_MAX_VIEW_LIGHTS; i++) {
            n_vlights += project_view_light(&sc->proj, cam, &opts->extra_lights[i],
                                            surf_w, surf_h, radius, &vlights[n_vlights]);
        }
    }

    if (n_vlights == 0 && !(sc->enable_fow && sc->fow)) {
        size_t vcount = (size_t)vw * (size_t)vh;
        uint8_t ar = (uint8_t)(sc->enable_lighting ? sc->ambient_r : 255u);
        uint8_t ag = (uint8_t)(sc->enable_lighting ? sc->ambient_g : 255u);
        uint8_t ab = (uint8_t)(sc->enable_lighting ? sc->ambient_b : 255u);
        memset(out->vr, ar, vcount);
        memset(out->vg, ag, vcount);
        memset(out->vb, ab, vcount);
        out->uniform_white = (ar & ag & ab) == 255u;
        return !out->uniform_white;
    }

    uint8_t blocked[SCENE_SHADOW_CACHE_SIZE * SCENE_SHADOW_CACHE_SIZE];
    int bx0 = 0, by0 = 0, bw = 0, bh = 0;
    int raycast = opts && opts->raycast_shadows && sc->prov.walkable && n_vlights != 0 &&
                  sc->prov.map_w > 0 && sc->prov.map_h > 0;
    if (raycast) {
        const int px[] = { surf_w / 2, 0, surf_w - 1, 0, surf_w - 1 };
        const int py[] = { surf_h / 2, 0, 0, surf_h - 1, surf_h - 1 };
        int bx1 = 0, by1 = 0;
        int last_x = sc->prov.map_w - 1, last_y = sc->prov.map_h - 1;
        bx0 = last_x;
        by0 = last_y;
        for (size_t i = 0; i < 5u + n_vlights; i++) {
            int tx = cam.x, ty = cam.y;
            if (i < 5u) {
                (void)arc_scene_screen_to_tile(&sc->proj, cam, px[i], py[i], &tx, &ty);
            } else {
                tx = vlights[i - 5u].tx;
                ty = vlights[i - 5u].ty;
            }
            tx = scene_clamp_tile(tx, last_x);
            ty = scene_clamp_tile(ty, last_y);
            if (tx < bx0) { bx0 = tx; }
            if (tx > bx1) { bx1 = tx; }
            if (ty < by0) { by0 = ty; }
            if (ty > by1) { by1 = ty; }
        }
        if (bx1 - bx0 >= SCENE_SHADOW_CACHE_SIZE) {
            bx0 = scene_clamp_tile((int64_t)cam.x + cam.w / 2 - SCENE_SHADOW_CACHE_SIZE / 2,
                                   sc->prov.map_w - SCENE_SHADOW_CACHE_SIZE);
            bx1 = bx0 + SCENE_SHADOW_CACHE_SIZE - 1;
        }
        if (by1 - by0 >= SCENE_SHADOW_CACHE_SIZE) {
            by0 = scene_clamp_tile((int64_t)cam.y + cam.h / 2 - SCENE_SHADOW_CACHE_SIZE / 2,
                                   sc->prov.map_h - SCENE_SHADOW_CACHE_SIZE);
            by1 = by0 + SCENE_SHADOW_CACHE_SIZE - 1;
        }
        bw = bx1 - bx0 + 1;
        bh = by1 - by0 + 1;
        for (int y = 0; y < bh; y++) {
            for (int x = 0; x < bw; x++) {
                blocked[y * bw + x] = !sc->prov.walkable(sc->prov.ctx, bx0 + x, by0 + y);
            }
        }
    }

    uint8_t fow_filt[ARC_SCENE_LIGHT_VH * ARC_SCENE_LIGHT_VW];
    int smooth_fow = sc->enable_fow && sc->fow && opts && opts->smooth_fow;
    if (smooth_fow) {
        filter_scene_fow(sc, cam, vw, vh, bshift, fow_filt);
    }

    for (int vy = 0; vy < vh; vy++) {
        int py = vy << bshift;
        size_t row_lights[ARC_SCENE_MAX_VIEW_LIGHTS];
        int64_t row_dy_s2[ARC_SCENE_MAX_VIEW_LIGHTS];
        size_t row_n = 0;
        for (size_t li = 0; li < n_vlights; li++) {
            int dy = py - vlights[li].sy;
            if (dy <= -radius || dy >= radius) { continue; }
            int dy_s = sc->proj.iso_mode ? dy * 2 : dy;
            if (dy_s <= -radius || dy_s >= radius) { continue; }
            row_lights[row_n] = li;
            row_dy_s2[row_n] = (int64_t)dy_s * dy_s;
            ++row_n;
        }
        for (int vx = 0; vx < vw; vx++) {
            int px = vx << bshift;
            int vtx = cam.x, vty = cam.y;
            if (raycast) {
                (void)arc_scene_screen_to_tile(&sc->proj, cam, px, py, &vtx, &vty);
            }
            int32_t ar = sc->enable_lighting ? sc->ambient_r : 255;
            int32_t ag = sc->enable_lighting ? sc->ambient_g : 255;
            int32_t ab = sc->enable_lighting ? sc->ambient_b : 255;
            for (size_t li_idx = 0; li_idx < row_n; li_idx++) {
                size_t li = row_lights[li_idx];
                int dx = px - vlights[li].sx;
                if (dx <= -radius || dx >= radius) { continue; }
                int64_t d2 = (int64_t)dx * dx + row_dy_s2[li_idx];
                if (d2 < r2) {
                    int32_t lin = (int32_t)(((r2 - d2) * 255) / r2);
                    int32_t att = (lin * lin) >> 8;
                    if (raycast) {
                        int ray_atten = scene_light_ray_atten(blocked, bx0, by0, bw, bh, sc,
                                                             vlights[li].tx, vlights[li].ty,
                                                             vtx, vty);
                        att = (att * ray_atten) >> 8;
                    }
                    ar += ((int32_t)vlights[li].r * att) >> 8;
                    ag += ((int32_t)vlights[li].g * att) >> 8;
                    ab += ((int32_t)vlights[li].b * att) >> 8;
                }
            }
            if (ar > 255) ar = 255;
            if (ag > 255) ag = 255;
            if (ab > 255) ab = 255;
            size_t vi = (size_t)vy * (size_t)vw + (size_t)vx;
            if (sc->enable_fow && sc->fow) {
                int scale = smooth_fow ? fow_filt[vi] : scene_fow_scale(sc, cam, px, py);
                ar = ar * scale / 255;
                ag = ag * scale / 255;
                ab = ab * scale / 255;
            }
            out->vr[vi] = (uint8_t)ar;
            out->vg[vi] = (uint8_t)ag;
            out->vb[vi] = (uint8_t)ab;
            out->uniform_white &= (ar & ag & ab) == 255;
        }
    }
    return !out->uniform_white;
}

int arc_scene_compute_light_grid(const arc_scene *sc, int surf_w, int surf_h,
                                 arc_coop_cam cam, arc_scene_light_grid *out)
{
    return arc_scene_compute_light_grid_ex(sc, surf_w, surf_h, cam, NULL, out);
}

static void apply_scene_lighting(const arc_scene *sc, arc_surface *surf, arc_coop_cam cam)
{
    arc_scene_light_grid grid;
    if (!arc_scene_compute_light_grid(sc, surf->w, surf->h, cam, &grid)) { return; }

    int bshift = grid.bshift, bsize = grid.bsize;
    int gw = grid.gw, gh = grid.gh, vw = grid.vw;
    const uint8_t *vr = grid.vr, *vg = grid.vg, *vb = grid.vb;

    for (int gy = 0; gy < gh; gy++) {
        int by0 = gy << bshift;
        int by1 = by0 + bsize;
        if (by1 > surf->h) { by1 = surf->h; }
        for (int gx = 0; gx < gw; gx++) {
            int bx0 = gx << bshift;
            int bx1 = bx0 + bsize;
            if (bx1 > surf->w) { bx1 = surf->w; }

            size_t i00 = (size_t)gy * (size_t)vw + (size_t)gx;
            size_t i10 = i00 + 1u;
            size_t i01 = i00 + (size_t)vw;
            size_t i11 = i01 + 1u;

            uint32_t r00 = vr[i00], r10 = vr[i10], r01 = vr[i01], r11 = vr[i11];
            uint32_t g00 = vg[i00], g10 = vg[i10], g01 = vg[i01], g11 = vg[i11];
            uint32_t b00 = vb[i00], b10 = vb[i10], b01 = vb[i01], b11 = vb[i11];

            /* All twelve channel values must be white: interpolation remains
             * exactly 255 throughout, and channel * 255 / 255 is unchanged. */
            if ((r00 & r10 & r01 & r11 & g00 & g10 & g01 & g11 &
                 b00 & b10 & b01 & b11) == 255u) {
                continue;
            }

            if (r00 == r10 && r00 == r01 && r00 == r11 &&
                g00 == g10 && g00 == g01 && g00 == g11 &&
                b00 == b10 && b00 == b01 && b00 == b11) {
                uint16_t sr = (uint16_t)(r00 + (r00 >> 7));
                uint16_t sg = (uint16_t)(g00 + (g00 >> 7));
                uint16_t sb = (uint16_t)(b00 + (b00 >> 7));
#if defined(ARC_SCENE_SIMD_SSE2)
                __m128i zero = _mm_setzero_si128();
                __m128i mult = _mm_setr_epi16((short)sb, (short)sg, (short)sr, 256,
                                              (short)sb, (short)sg, (short)sr, 256);
#elif defined(ARC_SCENE_SIMD_NEON)
                const uint16_t mult_arr[8] = { sb, sg, sr, 256, sb, sg, sr, 256 };
                uint16x8_t mult = vld1q_u16(mult_arr);
#endif
                for (int y = by0; y < by1; y++) {
                    uint32_t *row = surf->px + (size_t)y * (size_t)surf->w;
                    int x = bx0;
#if defined(ARC_SCENE_SIMD_SSE2)
                    for (; x <= bx1 - 4; x += 4) {
                        __m128i px = _mm_loadu_si128((const __m128i_u *)(row + x));
                        __m128i lo = _mm_srli_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(px, zero), mult), 8);
                        __m128i hi = _mm_srli_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(px, zero), mult), 8);
                        _mm_storeu_si128((__m128i_u *)(row + x), _mm_packus_epi16(lo, hi));
                    }
#elif defined(ARC_SCENE_SIMD_NEON)
                    for (; x <= bx1 - 4; x += 4) {
                        uint8x16_t px = vld1q_u8((const uint8_t *)(row + x));
                        uint16x8_t lo = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_low_u8(px)), mult), 8);
                        uint16x8_t hi = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_high_u8(px)), mult), 8);
                        vst1q_u8((uint8_t *)(row + x), vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
                    }
#endif
                    for (; x < bx1; x++) {
                        uint32_t c = row[x];
                        uint32_t a = c & 0xFF000000u;
                        uint32_t cr = (((c >> 16) & 0xFFu) * sr) >> 8;
                        uint32_t cg = (((c >>  8) & 0xFFu) * sg) >> 8;
                        uint32_t cb = (( c        & 0xFFu) * sb) >> 8;
                        row[x] = a | (cr << 16) | (cg << 8) | cb;
                    }
                }
                continue;
            }

            for (int y = by0; y < by1; y++) {
                uint32_t fy = (uint32_t)(y - by0);
                uint32_t iy = (uint32_t)bsize - fy;
                uint32_t rl = (r00 * iy + r01 * fy) >> bshift;
                uint32_t rr = (r10 * iy + r11 * fy) >> bshift;
                uint32_t gl = (g00 * iy + g01 * fy) >> bshift;
                uint32_t gr = (g10 * iy + g11 * fy) >> bshift;
                uint32_t bl = (b00 * iy + b01 * fy) >> bshift;
                uint32_t br = (b10 * iy + b11 * fy) >> bshift;
                uint32_t *row = surf->px + (size_t)y * (size_t)surf->w;

                /* At offset fx the numerator is left*bsize + (right-left)*fx.
                 * Keep the full nonnegative numerator until the final shift;
                 * descending gradients and clipped edge blocks round exactly
                 * as the original weighted sum. bshift <= 10 bounds it to 261120. */
                int32_t num_r = (int32_t)(rl << bshift);
                int32_t num_g = (int32_t)(gl << bshift);
                int32_t num_b = (int32_t)(bl << bshift);
                int32_t dr = (int32_t)rr - (int32_t)rl;
                int32_t dg = (int32_t)gr - (int32_t)gl;
                int32_t db = (int32_t)br - (int32_t)bl;
                int x = bx0;
#if defined(ARC_SCENE_SIMD_SSE2) || defined(ARC_SCENE_SIMD_NEON)
                for (; x <= bx1 - 4; x += 4) {
                    uint16_t sr[4], sg[4], sb[4];
                    for (int i = 0; i < 4; i++) {
                        uint32_t mr = (uint32_t)num_r >> bshift;
                        uint32_t mg = (uint32_t)num_g >> bshift;
                        uint32_t mb = (uint32_t)num_b >> bshift;
                        sr[i] = (uint16_t)(mr + (mr >> 7));
                        sg[i] = (uint16_t)(mg + (mg >> 7));
                        sb[i] = (uint16_t)(mb + (mb >> 7));
                        num_r += dr;
                        num_g += dg;
                        num_b += db;
                    }

                    /* Little-endian BGRA lanes. A multiplier of 256 preserves alpha,
                     * and the largest product (255 * 256) fits in 16 bits. */
#if defined(ARC_SCENE_SIMD_SSE2)
                    __m128i px = _mm_loadu_si128((const __m128i_u *)(row + x));
                    __m128i zero = _mm_setzero_si128();
                    __m128i mlo = _mm_setr_epi16((short)sb[0], (short)sg[0], (short)sr[0], 256,
                                                 (short)sb[1], (short)sg[1], (short)sr[1], 256);
                    __m128i mhi = _mm_setr_epi16((short)sb[2], (short)sg[2], (short)sr[2], 256,
                                                 (short)sb[3], (short)sg[3], (short)sr[3], 256);
                    __m128i lo = _mm_mullo_epi16(_mm_unpacklo_epi8(px, zero), mlo);
                    __m128i hi = _mm_mullo_epi16(_mm_unpackhi_epi8(px, zero), mhi);
                    lo = _mm_srli_epi16(lo, 8);
                    hi = _mm_srli_epi16(hi, 8);
                    _mm_storeu_si128((__m128i_u *)(row + x), _mm_packus_epi16(lo, hi));
#else
                    uint8x16_t px = vld1q_u8((const uint8_t *)(row + x));
                    const uint16_t mlo[8] = { sb[0], sg[0], sr[0], 256, sb[1], sg[1], sr[1], 256 };
                    const uint16_t mhi[8] = { sb[2], sg[2], sr[2], 256, sb[3], sg[3], sr[3], 256 };
                    uint16x8_t lo = vmulq_u16(vmovl_u8(vget_low_u8(px)), vld1q_u16(mlo));
                    uint16x8_t hi = vmulq_u16(vmovl_u8(vget_high_u8(px)), vld1q_u16(mhi));
                    lo = vshrq_n_u16(lo, 8);
                    hi = vshrq_n_u16(hi, 8);
                    vst1q_u8((uint8_t *)(row + x), vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
#endif
                }
#endif
                for (; x < bx1; x++) {
                    uint32_t mr = (uint32_t)num_r >> bshift;
                    uint32_t mg = (uint32_t)num_g >> bshift;
                    uint32_t mb = (uint32_t)num_b >> bshift;
                    uint32_t c  = row[x];
                    uint32_t a  = c & 0xFF000000u;
                    uint32_t sr = mr + (mr >> 7);
                    uint32_t sg = mg + (mg >> 7);
                    uint32_t sb = mb + (mb >> 7);
                    uint32_t cr = (((c >> 16) & 0xFFu) * sr) >> 8;
                    uint32_t cg = (((c >>  8) & 0xFFu) * sg) >> 8;
                    uint32_t cb = (( c        & 0xFFu) * sb) >> 8;
                    row[x] = a | (cr << 16) | (cg << 8) | cb;
                    num_r += dr;
                    num_g += dg;
                    num_b += db;
                }
            }
        }
    }
    arc_surface_dirty_all(surf);
}

static int path_norm_eq(const char *a, const char *b)
{
    if (!a || !b) { return a == b; }
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') { ca = (char)(ca + ('a' - 'A')); }
        if (cb >= 'A' && cb <= 'Z') { cb = (char)(cb + ('a' - 'A')); }
        if (ca == '/') { ca = '\\'; }
        if (cb == '/') { cb = '\\'; }
        if (ca != cb) { return 0; }
    }
    return (*a == '\0' && *b == '\0');
}

void arc_scene_distinct_record(arc_scene_distinct_arts *t, const char *path)
{
    if (!t || !path || !*path) { return; }
    if (t->count == 0u) {
        memset(t->buckets, 0, sizeof t->buckets);
    }
    uint32_t h = 2166136261u;
    for (const char *p = path; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c >= 'A' && c <= 'Z') { c = (unsigned char)(c + ('a' - 'A')); }
        if (c == '/') { c = '\\'; }
        h = (h ^ c) * 16777619u;
    }
    uint32_t mask = (uint32_t)(sizeof t->buckets / sizeof t->buckets[0]) - 1u;
    uint32_t slot = h & mask;
    while (t->buckets[slot] != 0u) {
        uint32_t idx = (uint32_t)t->buckets[slot] - 1u;
        if (idx < t->count && t->hashes[idx] == h && path_norm_eq(t->paths[idx], path)) {
            return;
        }
        slot = (slot + 1u) & mask;
    }
    if (t->count >= ARC_SCENE_DISTINCT_CAP) {
        t->overflow++;
        return;
    }
    t->hashes[t->count] = h;
    size_t len = strlen(path);
    if (len >= ARC_SCENE_PATH_MAX) { len = ARC_SCENE_PATH_MAX - 1; }
    memcpy(t->paths[t->count], path, len);
    t->paths[t->count][len] = '\0';
    t->buckets[slot] = (uint16_t)(t->count + 1u);
    t->count++;
}

void arc_scene_ground_cache_destroy(arc_scene_ground_cache *gc)
{
    if (!gc) { return; }
    free(gc->px);
    memset(gc, 0, sizeof *gc);
}

void arc_scene_ground_cache_invalidate(arc_scene_ground_cache *gc)
{
    if (gc) { gc->valid = 0; }
}

typedef struct { int x0, y0, x1, y1; } gc_rect;

static int gc_rect_hits(gc_rect r, int64_t x0, int64_t y0, int64_t x1, int64_t y1)
{
    return x1 > r.x0 && x0 < r.x1 && y1 > r.y0 && y0 < r.y1;
}

static void blit_ground_clipped(arc_surface *dst, const uint32_t *px,
                                int pw, int ph, int dx, int dy,
                                const uint16_t *row_x0, const uint16_t *row_x1,
                                int has_partial_alpha, int hflip, gc_rect clip)
{
    int64_t dx0 = dx, dy0 = dy;
    int64_t dx1 = (int64_t)dx + pw, dy1 = (int64_t)dy + ph;
    if (dx0 < clip.x0) { dx0 = clip.x0; }
    if (dy0 < clip.y0) { dy0 = clip.y0; }
    if (dx1 > clip.x1) { dx1 = clip.x1; }
    if (dy1 > clip.y1) { dy1 = clip.y1; }
    if (dx0 < 0) { dx0 = 0; }
    if (dy0 < 0) { dy0 = 0; }
    if (dx1 > dst->w) { dx1 = dst->w; }
    if (dy1 > dst->h) { dy1 = dst->h; }
    if (dx0 >= dx1 || dy0 >= dy1) { return; }

    int sx0 = (int)(dx0 - dx), sx1 = (int)(dx1 - dx);
    for (int y = (int)dy0; y < (int)dy1; y++) {
        int sy = (int)((int64_t)y - dy);
        int x0 = 0, x1 = pw;
        if (row_x0 && row_x1) {
            x0 = row_x0[sy];
            x1 = row_x1[sy];
            if (x0 > pw) { x0 = pw; }
            if (x1 > pw) { x1 = pw; }
            if (hflip) {
                int flipped_x0 = pw - x1;
                x1 = pw - x0;
                x0 = flipped_x0;
            }
        }
        if (x0 < sx0) { x0 = sx0; }
        if (x1 > sx1) { x1 = sx1; }
        if (x0 >= x1) { continue; }

        const uint32_t *srow = px + (size_t)sy * (size_t)pw;
        uint32_t *drow = dst->px + (size_t)y * (size_t)dst->w + (size_t)dx0;
        if (!has_partial_alpha && !hflip) {
            int x = x0;
            while (x < x1 && (srow[x] >> 24) == 255u) { x++; }
            if (x == x1) {
                memcpy(drow + (x0 - sx0), srow + x0,
                       (size_t)(x1 - x0) * sizeof *srow);
                continue;
            }
        }
        if (!has_partial_alpha) {
            for (int x = x0; x < x1; x++) {
                uint32_t c = srow[hflip ? pw - 1 - x : x];
                if ((c >> 24) == 255u) { drow[x - sx0] = c; }
            }
        } else {
            for (int x = x0; x < x1; x++) {
                uint32_t c = srow[hflip ? pw - 1 - x : x];
                uint32_t a = c >> 24;
                if (a == 0u) { continue; }
                if (a == 255u) {
                    drow[x - sx0] = c;
                    continue;
                }
                uint32_t bg = drow[x - sx0];
                uint32_t blend = 0xFF000000u;
                for (unsigned shift = 0; shift < 24; shift += 8) {
                    uint32_t channel = ((c >> shift) & 0xFFu) * a +
                                       ((bg >> shift) & 0xFFu) * (255u - a);
                    blend |= ((channel + 1u + (channel >> 8)) >> 8) << shift;
                }
                drow[x - sx0] = blend;
            }
        }
    }
}

static void draw_tile_fallback_clipped(arc_surface *dst, int dx, int dy,
                                       int tw, int th, uint32_t tile_word,
                                       gc_rect clip)
{
    uint32_t tint = ((tile_word & 0x0Fu) * 0x00050307u) & 0x003F3F3Fu;
    int has_inner = tw > 2 && th > 2;
    for (int inset = 0; inset <= has_inner; inset++) {
        int64_t x0 = (int64_t)dx + inset, y0 = (int64_t)dy + inset;
        int64_t x1 = (int64_t)dx + tw - inset, y1 = (int64_t)dy + th - inset;
        if (x0 < clip.x0) { x0 = clip.x0; }
        if (y0 < clip.y0) { y0 = clip.y0; }
        if (x1 > clip.x1) { x1 = clip.x1; }
        if (y1 > clip.y1) { y1 = clip.y1; }
        if (x0 < x1 && y0 < y1) {
            uint32_t color = inset ? ARC_SCENE_FALLBACK_TILE_FILL ^ tint
                                   : ARC_SCENE_FALLBACK_TILE_EDGE;
            arc_surface_fill_rect(dst, (arc_rect){ (int)x0, (int)y0,
                                                   (int)(x1 - x0), (int)(y1 - y0) },
                                  color);
        }
    }
}

int arc_scene_render_frame(arc_scene *sc, arc_surface *surf)
{
    if (!sc || !surf || !surf->px || surf->w <= 0 || surf->h <= 0 ||
        !sc->prov.tile) {
        return -1;
    }

    sc->distinct.count = 0;
    sc->distinct.overflow = 0;
    sc->stats.last_frame_auto_anim_objs = 0;

    arc_scene_art_resolver resolver = sc->prov.resolve_art
        ? sc->prov.resolve_art
        : arc_scene_default_resolve_art;

    int tw_px = 0, th_px = 0;
    arc_scene_proj_dims(&sc->proj, &tw_px, &th_px);

    arc_coop_cam cam = arc_scene_camera(sc);
    int x0 = cam.x < 0 ? 0 : cam.x;
    int y0 = cam.y < 0 ? 0 : cam.y;
    int x1 = cam.x + cam.w;
    int y1 = cam.y + cam.h;
    if (x1 > sc->prov.map_w) { x1 = sc->prov.map_w; }
    if (y1 > sc->prov.map_h) { y1 = sc->prov.map_h; }

    const int gc_margin_x = 240;
    const int gc_margin_y = 120;
    int64_t cache_w = (int64_t)surf->w + 2 * gc_margin_x;
    int64_t cache_h = (int64_t)surf->h + 2 * gc_margin_y;
    arc_scene_ground_cache *gc = sc->ground_cache;
    int use_gc = gc != NULL && sc->proj.iso_mode &&
                 cache_w <= INT_MAX && cache_h <= INT_MAX &&
                 sc->proj.origin_x_px <= INT_MAX - gc_margin_x &&
                 sc->proj.origin_y_px <= INT_MAX - gc_margin_y;
    int gc_hit = 0;
    int gc_shift = 0;
    int64_t wdx64 = 0, wdy64 = 0;

    int gx0 = x0, gy0 = y0, gx1 = x1, gy1 = y1;
    if (use_gc) {
        gx0 = x0 > 8 ? x0 - 8 : 0;
        gy0 = y0 > 8 ? y0 - 8 : 0;
        gx1 = (int64_t)x1 + 8 < sc->prov.map_w ? x1 + 8 : sc->prov.map_w;
        gy1 = (int64_t)y1 + 8 < sc->prov.map_h ? y1 + 8 : sc->prov.map_h;
    }

    if (sc->prov.view && gx1 > gx0 && gy1 > gy0) {
        int v_rc = sc->prov.view(sc->prov.ctx, gx0, gy0, gx1 - gx0, gy1 - gy0);
        if (v_rc != 0) {
            return v_rc < 0 ? v_rc : -1;
        }
    }
    uint64_t eff_gen = sc->prov.view_gen
        ? sc->prov.view_gen(sc->prov.ctx) : sc->ground_cache_gen;

    if (use_gc) {
        int64_t dcam_x = (int64_t)cam.x - (int64_t)gc->cam_x;
        int64_t dcam_y = (int64_t)cam.y - (int64_t)gc->cam_y;
        wdx64 = ((int64_t)sc->proj.origin_x_px - (int64_t)gc->anchor_ox) -
                (dcam_y - dcam_x) * (int64_t)(tw_px / 2);
        wdy64 = ((int64_t)sc->proj.origin_y_px - (int64_t)gc->anchor_oy) -
                (dcam_x + dcam_y) * (int64_t)(th_px / 2);
        if (gc->valid && gc->px &&
            gc->screen_w == surf->w && gc->screen_h == surf->h &&
            gc->tw == tw_px && gc->th == th_px &&
            gc->cam_w == cam.w && gc->cam_h == cam.h &&
            gc->map_gen == eff_gen && gc->prov_ctx == sc->prov.ctx &&
            x0 >= gc->rx0 && y0 >= gc->ry0 && x1 <= gc->rx1 && y1 <= gc->ry1) {
            gc_hit = wdx64 >= -(int64_t)gc->margin_x && wdx64 <= gc->margin_x &&
                     wdy64 >= -(int64_t)gc->margin_y && wdy64 <= gc->margin_y;
            gc_shift = !gc_hit && gc->w == cache_w && gc->h == cache_h &&
                       gc->margin_x == gc_margin_x && gc->margin_y == gc_margin_y &&
                       (wdx64 != 0 || wdy64 != 0) &&
                       wdx64 > -(int64_t)gc->w && wdx64 < gc->w &&
                       wdy64 > -(int64_t)gc->h && wdy64 < gc->h;
        }
    }

    if (sc->artres) {
        arc_artres_view_begin(sc->artres);
    }

    uint32_t frame_tiles = 0;
    uint32_t frame_objs = 0;
    uint32_t frame_fallbacks = 0;

    /* 1. Ground-tile pass: copy, roll over or rebuild the padded cache,
     *    or render directly into surf when caching is unavailable. */
    if (gc_hit) {
        size_t row_bytes = (size_t)surf->w * sizeof(uint32_t);
        int src_x0 = gc->margin_x - (int)wdx64;
        int src_y0 = gc->margin_y - (int)wdy64;
        for (int y = 0; y < surf->h; y++) {
            const uint32_t *src = gc->px + (size_t)(y + src_y0) * (size_t)gc->w + (size_t)src_x0;
            uint32_t *dst = surf->px + (size_t)y * (size_t)surf->w;
            memcpy(dst, src, row_bytes);
        }
        arc_surface_dirty_all(surf);
    } else if (sc->proj.iso_mode) {
        arc_surface gsurf;
        arc_surface *ground_target = surf;
        int saved_ox = sc->proj.origin_x_px;
        int saved_oy = sc->proj.origin_y_px;
        uint64_t pin_ov0 = sc->stats.pin_overflow;
        uint64_t fb0 = sc->stats.fallback_draws;
        int caching = 0;
        int rx0 = x0, ry0 = y0, rx1 = x1, ry1 = y1;
        gc_rect strips[2] = { { 0, 0, 0, 0 }, { 0, 0, 0, 0 } };
        int n_strips = 0;

        if (use_gc) {
            int cw = (int)cache_w;
            int ch = (int)cache_h;
            if ((size_t)cw <= SIZE_MAX / (size_t)ch / sizeof(uint32_t)) {
                size_t need = (size_t)cw * (size_t)ch * sizeof(uint32_t);
                if (!gc->px || gc->w != cw || gc->h != ch) {
                    uint32_t *np = (uint32_t *)realloc(gc->px, need);
                    if (np) {
                        gc->px = np;
                        gc->w = cw;
                        gc->h = ch;
                        gc->valid = 0;
                    } else {
                        free(gc->px);
                        gc->px = NULL;
                        gc->w = 0;
                        gc->h = 0;
                        gc->valid = 0;
                    }
                }
                if (gc->px && gc->w == cw && gc->h == ch) {
                    arc_surface_init(&gsurf, gc->px, cw, ch);
                    if (gc_shift) {
                        int sdx = (int)wdx64, sdy = (int)wdy64;
                        int copy_w = cw - abs(sdx);
                        int src_x = sdx < 0 ? -sdx : 0;
                        int dst_x = sdx > 0 ? sdx : 0;
                        int rem_y0 = sdy > 0 ? sdy : 0;
                        int rem_y1 = sdy < 0 ? ch + sdy : ch;
                        /* Move bottom-up when destination rows follow source rows. */
                        int start_y = sdy > 0 ? rem_y1 - 1 : rem_y0;
                        int step_y = sdy > 0 ? -1 : 1;
                        for (int y = start_y; y >= rem_y0 && y < rem_y1; y += step_y) {
                            uint32_t *dst = gc->px + (size_t)y * (size_t)cw + (size_t)dst_x;
                            const uint32_t *src = gc->px + (size_t)(y - sdy) * (size_t)cw
                                                  + (size_t)src_x;
                            memmove(dst, src, (size_t)copy_w * sizeof *src);
                        }
                        if (sdy > 0) {
                            strips[n_strips++] = (gc_rect){ 0, 0, cw, rem_y0 };
                        } else if (sdy < 0) {
                            strips[n_strips++] = (gc_rect){ 0, rem_y1, cw, ch };
                        }
                        /* The column strip excludes the rows already exposed. */
                        if (sdx > 0) {
                            strips[n_strips++] = (gc_rect){ 0, rem_y0, sdx, rem_y1 };
                        } else if (sdx < 0) {
                            strips[n_strips++] = (gc_rect){ cw + sdx, rem_y0, cw, rem_y1 };
                        }
                        for (int i = 0; i < n_strips; i++) {
                            gc_rect r = strips[i];
                            arc_surface_fill_rect(&gsurf, (arc_rect){ r.x0, r.y0,
                                                                     r.x1 - r.x0, r.y1 - r.y0 },
                                                  0xFF000000u);
                        }
                    } else {
                        arc_surface_fill(&gsurf, 0xFF000000u);
                    }
                    sc->proj.origin_x_px = saved_ox + gc_margin_x;
                    sc->proj.origin_y_px = saved_oy + gc_margin_y;
                    ground_target = &gsurf;
                    if (gc_shift) {
                        rx0 = gc->rx0; ry0 = gc->ry0; rx1 = gc->rx1; ry1 = gc->ry1;
                    } else {
                        rx0 = gx0; ry0 = gy0; rx1 = gx1; ry1 = gy1;
                    }
                    caching = 1;
                }
            }
        }
        if (!caching) {
            arc_surface_fill(surf, 0xFF000000u);
        }
        int shifting = n_strips > 0;
        gc_rect ground_bounds = { 0, 0, ground_target->w, ground_target->h };

        /* Diagonal draw order per ArcNET (EditorMapFloorRenderBuilder.cs:3458):
         * sortKey = (tx + ty) * 10_000_000 + ty */
        int d_min = rx0 + ry0;
        int d_max = (rx1 - 1) + (ry1 - 1);
        for (int d = d_min; d <= d_max; d++) {
            for (int ty = ry0; ty < ry1; ty++) {
                int tx = d - ty;
                if (tx < rx0 || tx >= rx1) {
                    continue;
                }

                int sx = 0, sy = 0;
                arc_scene_tile_to_screen(&sc->proj, cam, tx, ty, 0, 0, &sx, &sy);

                int dx = sx - 39;
                int dy = sy;

                uint32_t tile_word = sc->prov.tile(sc->prov.ctx, tx, ty);
                sc->stats.tiles_queried++;
                frame_tiles++;
                uint32_t type = tile_word >> 28;
                uint32_t fw = (uint32_t)tw_px;
                uint32_t fh = (uint32_t)th_px;

                /* Screen-bounds culling for standard 80x40 ground tiles BEFORE
                 * calling resolver/VFS probes (preserves tiles_queried/culled). */
                if (type == 0u) {
                    int64_t x1_b = (int64_t)dx + fw;
                    int64_t y1_b = (int64_t)dy + fh;
                    if (shifting) {
                        int si = 0;
                        while (si < n_strips && !gc_rect_hits(strips[si], dx, dy, x1_b, y1_b)) {
                            si++;
                        }
                        if (si == n_strips) { continue; }
                    } else if (!gc_rect_hits(ground_bounds, dx, dy, x1_b, y1_b)) {
                        sc->stats.tiles_culled++;
                        continue;
                    }
                }

                char path[ARC_SCENE_PATH_MAX];
                uint32_t frame = 0;
                int res_ok = (resolver(sc->prov.ctx, ARC_SCENE_ART_TILE, tile_word,
                                       path, sizeof path, &frame, NULL) == 0);
                const arc_artres_parsed *pa = res_ok && sc->artres
                    ? arc_artres_touch_parsed(sc->artres, path) : NULL;

                if (type != 0u) {
                    arc_artres_parsed_frame_metrics(pa, frame, &fw, &fh, NULL, NULL);
                    int64_t x1_b = (int64_t)dx + fw;
                    int64_t y1_b = (int64_t)dy + fh;
                    if (shifting) {
                        int si = 0;
                        while (si < n_strips && !gc_rect_hits(strips[si], dx, dy, x1_b, y1_b)) {
                            si++;
                        }
                        if (si == n_strips) { continue; }
                    } else if (!gc_rect_hits(ground_bounds, dx, dy, x1_b, y1_b)) {
                        sc->stats.tiles_culled++;
                        continue;
                    }
                }
                const uint32_t *px = NULL;
                uint32_t w = 0, h = 0;
                const uint16_t *row_x0 = NULL, *row_x1 = NULL;
                int partial_alpha = 0;
                int spans_solid = 0;
                uint64_t rej0 = sc->artres ? arc_artres_pass_rejects(sc->artres) : 0;

                if (pa) {
                    px = arc_artres_use_parsed_spans(sc->artres, pa, frame,
                                                     UINT8_MAX, &w, &h,
                                                     &row_x0, &row_x1, &partial_alpha, &spans_solid);
                }

                if (px && w > 0 && h > 0) {
                    arc_scene_distinct_record(&sc->distinct, path);
                    /* ArcNET EditorMapRenderSprite.cs:780-818:
                     * Mirrored only if true tile (art_type == 0) and low bit set. Facades never flip. */
                    int mirror = type == 0u && (tile_word & 1u);
                    if (shifting) {
                        for (int si = 0; si < n_strips; si++) {
                            if (gc_rect_hits(strips[si], dx, dy, (int64_t)dx + w, (int64_t)dy + h)) {
                                blit_ground_clipped(ground_target, px, (int)w, (int)h, dx, dy,
                                                    row_x0, row_x1, partial_alpha, mirror, strips[si]);
                            }
                        }
                    } else if (mirror) {
                        arc_surface_blit_argb_spans_solid(ground_target, px, (int)w, (int)h, dx, dy,
                                                         row_x0, row_x1, partial_alpha, spans_solid, 1);
                    } else {
                        arc_surface_blit_argb_spans_solid(ground_target, px, (int)w, (int)h, dx, dy,
                                                         row_x0, row_x1, partial_alpha, spans_solid, 0);
                    }
                    sc->stats.tile_sprites_drawn++;
                } else {
                    if (sc->artres && arc_artres_pass_rejects(sc->artres) > rej0) {
                        sc->stats.pin_overflow++;
                    }
                    if (shifting) {
                        for (int si = 0; si < n_strips; si++) {
                            if (gc_rect_hits(strips[si], dx, dy,
                                             (int64_t)dx + tw_px, (int64_t)dy + th_px)) {
                                draw_tile_fallback_clipped(ground_target, dx, dy, tw_px, th_px,
                                                           tile_word, strips[si]);
                            }
                        }
                    } else {
                        draw_tile_fallback(ground_target, dx, dy, tw_px, th_px, tile_word);
                    }
                    sc->stats.fallback_draws++;
                    frame_fallbacks++;
                }
            }
        }

        if (caching) {
            sc->proj.origin_x_px = saved_ox;
            sc->proj.origin_y_px = saved_oy;
            size_t row_bytes = (size_t)surf->w * sizeof(uint32_t);
            for (int y = 0; y < surf->h; y++) {
                const uint32_t *src = gc->px + (size_t)(y + gc_margin_y) * (size_t)gc->w + (size_t)gc_margin_x;
                uint32_t *dst = surf->px + (size_t)y * (size_t)surf->w;
                memcpy(dst, src, row_bytes);
            }
            arc_surface_dirty_all(surf);
            gc->margin_x = gc_margin_x;
            gc->margin_y = gc_margin_y;
            gc->screen_w = surf->w;
            gc->screen_h = surf->h;
            gc->tw = tw_px;
            gc->th = th_px;
            gc->cam_x = cam.x;
            gc->cam_y = cam.y;
            gc->cam_w = cam.w;
            gc->cam_h = cam.h;
            gc->anchor_ox = saved_ox;
            gc->anchor_oy = saved_oy;
            gc->rx0 = rx0;
            gc->ry0 = ry0;
            gc->rx1 = rx1;
            gc->ry1 = ry1;
            gc->map_gen = eff_gen;
            gc->prov_ctx = sc->prov.ctx;
            gc->valid = (sc->stats.pin_overflow == pin_ov0 && sc->stats.fallback_draws == fb0) ? 1 : 0;
        }
    } else {
        arc_surface_fill(surf, ARC_SCENE_BG_COLOR);
        /* Synthetic mode: keep existing row order, synthetic base rect, and blit untouched */
        for (int ty = y0; ty < y1; ty++) {
            for (int tx = x0; tx < x1; tx++) {
                uint32_t tile_word = sc->prov.tile(sc->prov.ctx, tx, ty);
                sc->stats.tiles_queried++;
                frame_tiles++;

                int sx = 0, sy = 0;
                arc_scene_tile_to_screen(&sc->proj, cam, tx, ty, 0, 0, &sx, &sy);

                char path[ARC_SCENE_PATH_MAX];
                uint32_t frame = 0;
                const uint32_t *px = NULL;
                uint32_t w = 0, h = 0;
                const uint16_t *row_x0 = NULL, *row_x1 = NULL;
                int partial_alpha = 0;
                int spans_solid = 0;

                if (resolver(sc->prov.ctx, ARC_SCENE_ART_TILE, tile_word,
                             path, sizeof path, &frame, NULL) == 0 &&
                    sc->artres != NULL) {
                    px = arc_artres_use_pal_spans(sc->artres, path, frame,
                                                   UINT8_MAX, &w, &h,
                                                   &row_x0, &row_x1, &partial_alpha, &spans_solid);
                }

                if (px && w > 0 && h > 0) {
                    arc_scene_distinct_record(&sc->distinct, path);
                    uint32_t base = 0xFF1C241Cu ^ ((tile_word & 3u) * 0x00040604u);
                    arc_surface_fill_rect(surf,
                                          (arc_rect){ sx, sy, tw_px, th_px },
                                          base);
                    arc_surface_blit_argb_spans_solid(surf, px, (int)w, (int)h, sx, sy,
                                                     row_x0, row_x1, partial_alpha, spans_solid, 0);
                    sc->stats.tile_sprites_drawn++;
                } else {
                    draw_tile_fallback(surf, sx, sy, tw_px, th_px, tile_word);
                    sc->stats.fallback_draws++;
                    frame_fallbacks++;
                }
            }
        }
    }

    /* 2. Object sprite pass: sorted per ArcNET, anchored at frame hotspot,
     *    with screen-bounds culling before arc_artres_use (B-100, D-115). */
    size_t pre_count = 0;
    const arc_scene_obj *pre_objs = sc->prov.sorted_objects
        ? sc->prov.sorted_objects(sc->prov.ctx, sc->proj.iso_mode, &pre_count) : NULL;
    if (pre_objs || (sc->prov.object_count && sc->prov.object_at)) {
        size_t nobj = pre_objs ? pre_count : sc->prov.object_count(sc->prov.ctx);
        scene_sort_entry stack_entries[512];
        scene_sort_entry *entries = stack_entries;
        if (nobj > 512) {
            entries = nobj <= SIZE_MAX / sizeof *entries ? malloc(nobj * sizeof *entries) : NULL;
            if (!entries) {
                entries = stack_entries;
                nobj = 512;
            }
        }

        size_t valid_count = 0;
        for (size_t i = 0; i < nobj; i++) {
            arc_scene_obj obj;
            if (pre_objs) {
                obj = pre_objs[i];
            } else {
                memset(&obj, 0, sizeof obj);
                if (sc->prov.object_at(sc->prov.ctx, i, &obj) != 0) {
                    continue;
                }
            }
            sc->stats.objs_considered++;

            /* Camera window tile cull with margin for tall sprites in iso mode (B-100 fix2, D-115) */
            int margin = sc->proj.iso_mode ? ARC_SCENE_OBJECT_CULL_MARGIN_TILES : 0;
            if (obj.tx < x0 - margin ||
                obj.tx >= x1 + margin ||
                obj.ty < y0 - margin ||
                obj.ty >= y1 + margin) {
                sc->stats.objs_culled++;
                sc->stats.objects_culled++;
                continue;
            }

            /* ObjectFlags check: invisible / off / destroyed / dont-draw */
            if (obj.object_flags & ARC_SCENE_OBJ_FLAGS_NOT_DRAWN) {
                sc->stats.objects_skipped++;
                continue;
            }

            if (pre_objs) {
                entries[valid_count].obj = obj;
            } else {
                init_sort_entry(&entries[valid_count], &obj, sc->proj.iso_mode);
            }
            valid_count++;
        }

        if (!pre_objs && valid_count > 0) {
            build_ce_same_tile_orders(entries, valid_count);
        }
        if (!pre_objs && valid_count > 1) {
            qsort(entries, valid_count, sizeof(scene_sort_entry), compare_scene_sort_entries);
        }

        for (size_t i = 0; i < valid_count; i++) {
            const arc_scene_obj *obj = &entries[i].obj;
            if (sc->enable_fow && sc->fow) {
                uint8_t fs = arc_fow_tile_state(sc->fow, obj->tx, obj->ty);
                if (obj->object_type == 15u || obj->object_type == 16u || obj->object_type == 4u) {
                    if (fs != ARC_FOW_VISIBLE) { continue; }
                } else if (fs == ARC_FOW_UNSEEN) { continue; }
            }

            int sx = 0, sy = 0;
            arc_scene_tile_to_screen(&sc->proj, cam,
                                     (int)obj->tx, (int)obj->ty,
                                     (int)obj->offset_x, (int)obj->offset_y,
                                     &sx, &sy);

            char path[ARC_SCENE_PATH_MAX];
            uint32_t frame = 0;
            uint32_t rot = 0;
            int res_ok = arc_scene_resolve_object_cached(sc, resolver, eff_gen, obj->art_id,
                                                         path, &frame, &rot);

            if (!res_ok || sc->artres == NULL) {
                /* Screen-bounds cull fallback swatch before drawing */
                int64_t x0_b = (int64_t)sx;
                int64_t y0_b = (int64_t)sy;
                int64_t x1_b = x0_b + (int64_t)tw_px;
                int64_t y1_b = y0_b + (int64_t)th_px;
                if (x1_b <= 0 || x0_b >= (int64_t)surf->w ||
                    y1_b <= 0 || y0_b >= (int64_t)surf->h) {
                    sc->stats.objects_culled++;
                    sc->stats.objs_culled++;
                    continue;
                }
                draw_obj_fallback(surf, sx, sy, tw_px, th_px, obj->art_id);
                sc->stats.fallback_draws++;
                sc->stats.object_fallbacks++;
                frame_fallbacks++;
                frame_objs++;
                continue;
            }

            /* Touch parsed ART header to verify parse and retrieve header geometry */
            const arc_artres_parsed *pa = arc_artres_touch_parsed(sc->artres, path);
            const arc_art *art = arc_artres_parsed_get_art(pa);
            if (!art) {
                /* File exists in VFS/source, but ART parsing failed (e.g. ARC_FMT_EDIRS) */
                int64_t x0_b = (int64_t)sx;
                int64_t y0_b = (int64_t)sy;
                int64_t x1_b = x0_b + (int64_t)tw_px;
                int64_t y1_b = y0_b + (int64_t)th_px;
                if (x1_b <= 0 || x0_b >= (int64_t)surf->w ||
                    y1_b <= 0 || y0_b >= (int64_t)surf->h) {
                    sc->stats.objects_culled++;
                    sc->stats.objs_culled++;
                    continue;
                }
                draw_obj_fallback(surf, sx, sy, tw_px, th_px, obj->art_id);
                sc->stats.fallback_draws++;
                sc->stats.object_fallbacks++;
                sc->stats.object_fallbacks_parse++;
                frame_fallbacks++;
                frame_objs++;
                continue;
            }

            /* ArcNET rotation rule (EditorMapRenderSprite.cs:597-600, 705-708; ArtFormat.cs:111):
             * The resolver is the single source of embedded rotation (res.rotation).
             * For Static art (flags & ARC_ART_FLAG_STATIC), EffectiveRotationCount = 1,
             * collapsing rotation to stored direction rot % 1 = 0.
             * Non-Static art has EffectiveRotationCount = 8.
             * The (stored_dir, frame) -> file-order mapping is centralized in
             * arc_art_frame_index (rotation-major, ARC-14 / fmt-art.md §1). */
            uint32_t raw_rot = rot;
            int is_static = (art->hdr.flags & ARC_ART_FLAG_STATIC) != 0;
            uint32_t eff_rot_count = is_static ? 1u : 8u;
            uint32_t stored_dir = raw_rot % eff_rot_count;

            uint32_t frame_count = art->hdr.frame_count;
            int auto_loop = 0;
            if (sc->anim_time_ms > 0u && frame_count > 1u) {
                uint32_t aid_type = obj->art_id >> 28;
                auto_loop = (obj->object_type == 3u &&
                                 (obj->scenery_flags & 0x00000001u) == 0u &&
                                 is_static && frame == 0u) ||
                                (aid_type == 9u && frame == 0u) ||
                                (aid_type == 14u && (obj->scenery_flags & 0x00000001u) == 0u && is_static && frame == 0u);
                if (auto_loop) {
                    uint32_t fps = (art->hdr.frame_rate > 0u) ? art->hdr.frame_rate : 8u;
                    uint32_t phase = (((uint32_t)obj->tx * 73u) ^ ((uint32_t)obj->ty * 151u)) % frame_count;
                    frame = (uint32_t)((((uint64_t)sc->anim_time_ms * (uint64_t)fps) / 1000u + (uint64_t)phase) % (uint64_t)frame_count);
                } else if (frame >= frame_count &&
                           (aid_type == 2u || aid_type == 12u || aid_type == 13u || aid_type == 14u)) {
                    frame %= frame_count;
                }
            }
            uint32_t flat_frame = 0;
            if (arc_art_frame_index(art, stored_dir, frame, &flat_frame) != 0 ||
                frame_count == 0) {
                int64_t x0_b = (int64_t)sx;
                int64_t y0_b = (int64_t)sy;
                int64_t x1_b = x0_b + (int64_t)tw_px;
                int64_t y1_b = y0_b + (int64_t)th_px;
                if (x1_b <= 0 || x0_b >= (int64_t)surf->w ||
                    y1_b <= 0 || y0_b >= (int64_t)surf->h) {
                    sc->stats.objects_culled++;
                    sc->stats.objs_culled++;
                    continue;
                }
                draw_obj_fallback(surf, sx, sy, tw_px, th_px, obj->art_id);
                sc->stats.fallback_draws++;
                sc->stats.object_fallbacks++;
                frame_fallbacks++;
                frame_objs++;
                continue;
            }

            uint32_t w = 0, h = 0;
            int32_t cx = 0, cy = 0;
            if (arc_artres_parsed_frame_metrics(pa, flat_frame, &w, &h, &cx, &cy) != 0 ||
                w == 0 || h == 0) {
                int64_t x0_b = (int64_t)sx;
                int64_t y0_b = (int64_t)sy;
                int64_t x1_b = x0_b + (int64_t)tw_px;
                int64_t y1_b = y0_b + (int64_t)th_px;
                if (x1_b <= 0 || x0_b >= (int64_t)surf->w ||
                    y1_b <= 0 || y0_b >= (int64_t)surf->h) {
                    sc->stats.objects_culled++;
                    sc->stats.objs_culled++;
                    continue;
                }
                draw_obj_fallback(surf, sx, sy, tw_px, th_px, obj->art_id);
                sc->stats.fallback_draws++;
                sc->stats.object_fallbacks++;
                frame_fallbacks++;
                frame_objs++;
                continue;
            }

            uint32_t type = obj->art_id >> 28;
            int dx = 0, dy = 0;
            if (sc->proj.iso_mode) {
                /* ArcNET EditorMapPaintableScene.cs:2085-2090, EditorMapFloorRenderBuilder.cs:3425-3450:
                 * anchorX = sx, anchorY = sy + 20 (half-tile height). */
                int anchor_x = sx;
                int anchor_y = sy + 20;

                int adjusted_cx = cx;
                int adjusted_cy = cy;
                if (type == 1u || type == 3u) {
                    if (rot < 2u || rot > 5u) {
                        adjusted_cx -= 40;
                        adjusted_cy += 20;
                    }
                    if (obj->art_id & 1u) {
                        adjusted_cx = (int)w - adjusted_cx - 2;
                    }
                }
                dx = anchor_x - adjusted_cx;
                dy = anchor_y - adjusted_cy;
            } else {
                dx = sx + (tw_px - (int)w) / 2;
                dy = sy + (th_px - (int)h) / 2;
            }

            /* Screen-bounds culling with int64 math before arc_artres_use */
            int64_t x0_b = (int64_t)dx;
            int64_t y0_b = (int64_t)dy;
            int64_t x1_b = x0_b + (int64_t)w;
            int64_t y1_b = y0_b + (int64_t)h;
            if (x1_b <= 0 || x0_b >= (int64_t)surf->w ||
                y1_b <= 0 || y0_b >= (int64_t)surf->h) {
                sc->stats.objects_culled++;
                sc->stats.objs_culled++;
                continue;
            }

            if (auto_loop) { sc->stats.last_frame_auto_anim_objs++; }
            uint64_t rej0 = sc->artres ? arc_artres_pass_rejects(sc->artres) : 0;
            int obj_pal = (type != 0u && type != 1u && type != 10u && type != 11u)
                              ? (int)((obj->art_id >> 4) & 3u) : 0;
            const uint16_t *row_x0 = NULL, *row_x1 = NULL;
            int partial_alpha = 0;
            int spans_solid = 0;
            const uint32_t *px = arc_artres_use_parsed_spans(
                sc->artres, pa, flat_frame, (uint8_t)obj_pal, &w, &h,
                &row_x0, &row_x1, &partial_alpha, &spans_solid);
            if (px && w > 0 && h > 0) {
                arc_scene_distinct_record(&sc->distinct, path);
                int is_wall_portal_hflip = sc->proj.iso_mode && (type == 1u || type == 3u) && ((obj->art_id & 1u) != 0u);
                int is_blend_add = sc->proj.iso_mode && (((obj->object_flags & ARC_SCENE_OBJ_FLAG_BLEND_ADD) != 0u) || (type == 9u) || (type == 14u && (((obj->art_id >> 8) & 1u) != 0u)));
                if (is_wall_portal_hflip) {
                    arc_surface_blit_argb_spans_solid(surf, px, (int)w, (int)h, dx, dy,
                                                     row_x0, row_x1, partial_alpha, spans_solid, 1);
                } else if (is_blend_add) {
                    arc_surface_blit_argb_add(surf, px, (int)w, (int)h, dx, dy);
                } else {
                    arc_surface_blit_argb_spans_solid(surf, px, (int)w, (int)h, dx, dy,
                                                     row_x0, row_x1, partial_alpha, spans_solid, 0);
                }
                sc->stats.objects_drawn++;
                sc->stats.obj_sprites_drawn++;
                frame_objs++;
            } else {
                draw_obj_fallback(surf, sx, sy, tw_px, th_px, obj->art_id);
                sc->stats.fallback_draws++;
                sc->stats.object_fallbacks++;
                if (sc->artres && arc_artres_pass_rejects(sc->artres) > rej0) {
                    sc->stats.pin_overflow++;
                } else {
                    sc->stats.object_fallbacks_parse++;
                }
                frame_fallbacks++;
                frame_objs++;
            }
        }

        if (entries != stack_entries) {
            free(entries);
        }
    }

    /* 3. Co-op player markers (P1 and, when active, P2) sorted by isometric depth. */
    if (sc->draw_markers) {
        int p2_active = (sc->coop.p2 != ARC_COOP_SPECTATE);
        int p2_first  = p2_active && sc->proj.iso_mode &&
                        ((sc->coop.p2x + sc->coop.p2y) < (sc->coop.p1x + sc->coop.p1y));
        if (p2_first) {
            draw_player_marker(sc, surf, resolver, cam, tw_px, th_px,
                               sc->coop.p2x, sc->coop.p2y,
                               2u, ARC_SCENE_P2_MARKER_COLOR, &frame_fallbacks);
        }
        draw_player_marker(sc, surf, resolver, cam, tw_px, th_px,
                           sc->coop.p1x, sc->coop.p1y,
                           1u, ARC_SCENE_P1_MARKER_COLOR, &frame_fallbacks);
        if (p2_active && !p2_first) {
            draw_player_marker(sc, surf, resolver, cam, tw_px, th_px,
                               sc->coop.p2x, sc->coop.p2y,
                               2u, ARC_SCENE_P2_MARKER_COLOR, &frame_fallbacks);
        }
    }

    /* 3.5 Roof cutaway layer (opt-in via sc->enable_roofs). */
    draw_roof_layer(sc, surf, resolver, cam, tw_px, th_px, x0, y0, x1, y1, eff_gen);

    /* 3.75 Integer coarse-grid ambient + sector point-light modulation (opt-in). */
    apply_scene_lighting(sc, surf, cam);

    /* 4. Visible P2 target-cursor overlay (B-116). */
    draw_p2_target_overlay(sc, surf, cam, tw_px, th_px);

    if (sc->artres) {
        arc_artres_view_end(sc->artres);
    }

    sc->stats.frames_rendered++;
    sc->stats.last_frame_tiles             = frame_tiles;
    sc->stats.last_frame_objs              = frame_objs;
    sc->stats.last_frame_fallbacks         = frame_fallbacks;
    sc->stats.last_frame_distinct_arts     = sc->distinct.count;
    sc->stats.last_frame_distinct_overflow = sc->distinct.overflow;
    sc->stats.distinct_arts_drawn         += sc->distinct.count;
    sc->stats.distinct_overflow           += sc->distinct.overflow;
    return 0;
}

void arc_scene_get_stats(const arc_scene *sc, arc_scene_stats *out)
{
    if (!out) { return; }
    if (!sc) { memset(out, 0, sizeof *out); return; }
    *out = sc->stats;
}
