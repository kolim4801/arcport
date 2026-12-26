/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Co-op + renderer live map scene (B-088, D-090).
 *
 * Draws a map's visible ground tiles (and positioned object/light sprites
 * where format readers already expose an art_id) through the software
 * compositor (src/core/compositor) using the decoded-ART resource cache
 * (src/art/artres, one visible-set pass per frame), driven by the co-op
 * shared camera and leash (src/coop) with walkability fed from the map's SEC
 * blocked mask.
 *
 * Clean-room & dependency boundary (D-033 / D-090):
 *   - lib arcscene links ONLY arccore + arcart + arcfmt + arccoop (libc-only,
 *     NOT arcmap or zlib) so it can link directly into arcport without
 *     introducing libz or inflating the binary size gate.
 *   - Map data is supplied via function-pointer providers (tile u32 at (x,y),
 *     walkable at (x,y), optional object enumeration, and tile/object -> art
 *     resource+frame resolver).
 *   - The retail tile-u32 -> .art mapping (MS-TILEBITS in
 *     docs/spec/fmt-mob-sec.md §3.2) and 32-bit ArtID bit layout (AID in
 *     docs/spec/fmt-art.md §6) are UNVERIFIED. All ID -> (path, frame)
 *     translation sits behind `arc_scene_art_resolver` with a synthetic
 *     default (`arc_scene_default_resolve_art`); bit layouts are never guessed.
 *   - Tile-to-screen projection lives in one place (`arc_scene_proj` and
 *     `arc_scene_tile_to_screen`), with pixel tile dimensions marked
 *     UNVERIFIED (pending SA-10 / SA-11 open items B-072 / B-073). */
#ifndef ARCPORT_SCENE_SCENE_H
#define ARCPORT_SCENE_SCENE_H

#include <stddef.h>
#include <stdint.h>

#include "art/artres.h"
#include "coop/coop.h"
#include "coop/los.h"
#include "core/compositor.h"
#include "scene/fow.h"

/* Default tile-to-screen step in internal-render pixels.
 * UNVERIFIED: neither SA-10 (docs/spec/fmt-terrain-map.md) nor SA-11
 * (docs/spec/ui-layout.md) fixes the retail isometric tile pixel stride
 * (open items B-072 / B-073). Centralized here so a verified projection can
 * replace these constants in one place. 64x54 maps the 15x11 default co-op
 * viewport (ARC_COOP_VIEW_W_TILES x ARC_COOP_VIEW_H_TILES) onto 960x594 inside
 * the 960x600 internal surface (D-006). */
#define ARC_SCENE_TILE_W_PX 64 /* UNVERIFIED (SA-10 / SA-11, B-072/B-073) */
#define ARC_SCENE_TILE_H_PX 54 /* UNVERIFIED (SA-10 / SA-11, B-072/B-073) */

/* Real ground tile pixel dimensions from ArcNET (EditorMapFloorRenderRequest.cs:239-240,
 * B-099, D-113) [UNVERIFIED pending Mac real-install run]. */
#define ARC_SCENE_REAL_TILE_W_PX 80
#define ARC_SCENE_REAL_TILE_H_PX 40

/* Culling margin in tiles around the camera view window for positioned
 * object sprites to accommodate tall and wide multi-tile graphics
 * (B-100 fix2, D-115). */
#define ARC_SCENE_OBJECT_CULL_MARGIN_TILES 16

/* Maximum NUL-terminated VFS path length produced by an art resolver. */
#define ARC_SCENE_PATH_MAX 128


/* Sentinel ID reserved as "unmapped" in the synthetic default resolver. */
#define ARC_SCENE_UNMAPPED_ID 0xFFFFFFFFu

/* Deterministic ARGB8888 colours for background, fallback swatches, and
 * co-op player markers. */
#define ARC_SCENE_BG_COLOR            0xFF10141Cu
#define ARC_SCENE_FALLBACK_TILE_EDGE  0xFF5A3060u
#define ARC_SCENE_FALLBACK_TILE_FILL  0xFF382040u
#define ARC_SCENE_FALLBACK_OBJ_COLOR  0xFFD07020u
#define ARC_SCENE_P1_MARKER_COLOR     0xFFFFD040u
#define ARC_SCENE_P2_MARKER_COLOR     0xFF40E0FFu
/* Visible P2 target-cursor overlay (B-116): deterministic colours for the P2
 * pad's aim reticle (right-stick cursor pixel, B-114) and the confirmed
 * companion move-target tile frame (B-112/B-114). */
#define ARC_SCENE_P2_CURSOR_COLOR     0xFF40E0FFu
#define ARC_SCENE_P2_TARGET_COLOR     0xFFB0F4FFu

/* Tile-to-screen projection parameters. All tile, object, and player screen
 * coordinates flow through arc_scene_tile_to_screen() — the single place in
 * the codebase that maps camera-relative tile coordinates and sub-tile pixel
 * offsets to surface pixel coordinates.
 *
 * iso_mode == 0 (default): axis-aligned camera-relative grid with step
 *   (tile_w_px, tile_h_px) and origin (origin_x_px, origin_y_px), matching the
 *   rectangular [cam.x, cam.x+cam.w) x [cam.y, cam.y+cam.h) tile window from
 *   arc_coop_camera().
 * iso_mode != 0: 2:1 isometric diamond projection per ArcNET
 *   (EditorMapFloorRenderBuilder.cs:3477-3478, EditorMapSceneRenderSpaceMath.cs:252-259; B-099, D-113):
 *   sx = origin_x_px + (ry - rx) * (tile_w_px / 2) + off_x
 *   sy = origin_y_px + (rx + ry) * (tile_h_px / 2) + off_y */
typedef struct {
    int tile_w_px;   /* <= 0 uses ARC_SCENE_TILE_W_PX */
    int tile_h_px;   /* <= 0 uses ARC_SCENE_TILE_H_PX */
    int origin_x_px; /* top-left (or iso apex) screen X offset in pixels */
    int origin_y_px; /* top-left (or iso apex) screen Y offset in pixels */
    int iso_mode;    /* 0 = camera-aligned grid; 1 = iso diamond (UNVERIFIED) */
    int map_w;       /* optional map bounds in tiles (>0 bounds screen_to_tile) */
    int map_h;
} arc_scene_proj;

/* Single tile -> screen projection entry point. Maps world tile (tx, ty) and
 * sub-tile pixel offset (off_x, off_y) relative to `cam` into surface pixel
 * coordinates (*sx_out, *sy_out). `proj` may be NULL for defaults. */
void arc_scene_tile_to_screen(const arc_scene_proj *proj,
                              arc_coop_cam cam,
                              int tx, int ty,
                              int off_x, int off_y,
                              int *sx_out, int *sy_out);

/* Inverse tile projection: maps surface pixel coordinates (sx, sy) back into
 * world tile coordinates (*tx_out, *ty_out).
 * For iso_mode 0: axis-aligned rectangular grid.
 * For iso_mode != 0: 2:1 isometric diamond hit test.
 * Pure integer arithmetic, deterministic.
 * Returns 0 on success, -1 if the resulting tile is out of map bounds
 * (tx < 0 || ty < 0, or beyond proj->map_w/map_h or cam.w/cam.h). */
int arc_scene_screen_to_tile(const arc_scene_proj *proj,
                             arc_coop_cam cam,
                             int sx, int sy,
                             int *tx_out, int *ty_out);

/* Effective tile pixel dimensions after applying defaults for <= 0 fields. */
void arc_scene_proj_dims(const arc_scene_proj *proj, int *tw_out, int *th_out);

/* One positioned object/light sprite in world tile coordinates.
 * Format readers that already expose a tile location and a 32-bit art_id
 * (e.g. arc_sec_light in src/fmt/sec.h, or caller/synthetic map objects)
 * surface instances of this struct through the scene provider's object hook. */
typedef struct {
    int32_t  tx;            /* world tile X */
    int32_t  ty;            /* world tile Y */
    int32_t  offset_x;      /* sub-tile pixel X offset */
    int32_t  offset_y;      /* sub-tile pixel Y offset */
    uint32_t art_id;        /* raw 32-bit art identifier passed to resolve_art */
    uint32_t object_type;   /* ObjectType (Wall=0, Portal=1, Scenery=3, etc.) */
    uint32_t object_flags;  /* ObjectFlags (Flat=4, etc.) */
    uint32_t scenery_flags; /* SceneryFlags (UnderAll=0x200, etc.) */
    uint32_t arrival_order; /* arrival/sequence order for tie-breaking */
} arc_scene_obj;

/* ObjectFlags bits affecting visibility (ArcNET Flags/ObjectFlags.cs) */
#define ARC_SCENE_OBJ_FLAG_DESTROYED   0x00000001u
#define ARC_SCENE_OBJ_FLAG_OFF         0x00000002u
#define ARC_SCENE_OBJ_FLAG_FLAT        0x00000004u
#define ARC_SCENE_OBJ_FLAG_DONT_DRAW   0x00000100u
#define ARC_SCENE_OBJ_FLAG_INVISIBLE   0x00000200u
#define ARC_SCENE_OBJ_FLAG_INVENTORY   0x00001000u
#define ARC_SCENE_OBJ_FLAG_BLEND_ADD   0x80000000u
#define ARC_SCENE_OBJ_FLAGS_NOT_DRAWN \
    (ARC_SCENE_OBJ_FLAG_DESTROYED | ARC_SCENE_OBJ_FLAG_OFF | \
     ARC_SCENE_OBJ_FLAG_DONT_DRAW | ARC_SCENE_OBJ_FLAG_INVISIBLE | \
     ARC_SCENE_OBJ_FLAG_INVENTORY)

/* SceneryFlags bits (ArcNET Flags/SceneryFlags.cs) */
#define ARC_SCENE_SCENERY_FLAG_UNDER_ALL 0x00000200u

/* Category of art identifier passed to arc_scene_art_resolver. */
typedef enum {
    ARC_SCENE_ART_TILE   = 0, /* ground tile u32 (MS-TILEBITS, UNVERIFIED) */
    ARC_SCENE_ART_OBJECT = 1, /* object / light art_id (AID, UNVERIFIED)   */
    ARC_SCENE_ART_PLAYER = 2, /* co-op player marker (id: 1 = P1, 2 = P2)  */
} arc_scene_art_kind;

/* Resolve a raw 32-bit `id` into a NUL-terminated VFS/source `.art` path
 * (`path_out`, capacity `path_cap`) and 0-based `frame_out`.
 *
 * Return 0 on success, or non-zero if `id` is unmapped (triggers the scene
 * renderer's deterministic fallback swatch without crashing). */
typedef int (*arc_scene_art_resolver)(void *ctx,
                                      arc_scene_art_kind kind,
                                      uint32_t id,
                                      char *path_out,
                                      size_t path_cap,
                                      uint32_t *frame_out,
                                      uint32_t *rotation_out);

/* Built-in synthetic default resolver for tests and --map-demo.
 * Never guesses retail MS-TILEBITS or AID bit layouts:
 *   - id == ARC_SCENE_UNMAPPED_ID returns -1 (unmapped -> fallback swatch).
 *   - ARC_SCENE_ART_TILE:   "art\\tile\\synth_tile.art",      frame = id % 4
 *   - ARC_SCENE_ART_OBJECT: "art\\scenery\\synth_obj.art",    frame = id % 4
 *   - ARC_SCENE_ART_PLAYER: "art\\critter\\synth_player.art", frame = (id-1)&1 */
int arc_scene_default_resolve_art(void *ctx,
                                  arc_scene_art_kind kind,
                                  uint32_t id,
                                  char *path_out,
                                  size_t path_cap,
                                  uint32_t *frame_out,
                                  uint32_t *rotation_out);

/* Point-light descriptor exposed by a scene provider (SA-05 §3.1). */
#define ARC_SCENE_LIGHT_FLAG_NO_HALO (1u << 31)
typedef struct {
    int32_t  tx;
    int32_t  ty;
    int16_t  offset_x;
    int16_t  offset_y;
    uint32_t flags;
    uint8_t  r;
    uint8_t  g;
    uint8_t  b;
} arc_scene_light;

/* Function-pointer map/art providers consumed by arc_scene. */
typedef struct {
    void *ctx;
    int   map_w; /* map width in tiles (> 0) */
    int   map_h; /* map height in tiles (> 0) */

    /* Required: raw 32-bit ground tile word at world tile (tx, ty). */
    uint32_t (*tile)(void *ctx, int tx, int ty);

    /* Walkability at world tile (tx, ty): 1 = walkable, 0 = blocked (e.g.
     * fed from the map's SEC blocked bitmask). If NULL, all in-bounds tiles
     * are treated as walkable. */
    int (*walkable)(void *ctx, int tx, int ty);

    /* Optional pre-pass notification of the active tile window
     * [tx, tx+tw) x [ty, ty+th) so a streaming map provider can pin visible
     * sectors before tile/walkable/object queries. Returns 0 on success,
     * negative error code on failure. */
    int (*view)(void *ctx, int tx, int ty, int tw, int th);
    uint64_t (*view_gen)(void *ctx);

    /* Optional pre-load for logic ticks (e.g. walkability queries) without
     * parsing sector objects. If NULL, logic ticks fall back to view. */
    int (*preload)(void *ctx, int tx, int ty, int tw, int th);

    /* Optional positioned object/light sprite enumeration. Off-screen objects
     * outside the camera tile window are culled before art resolution. */
    size_t (*object_count)(void *ctx);
    int    (*object_at)(void *ctx, size_t idx, arc_scene_obj *out);

    /* Optional tile/object/player -> (.art path, frame) resolver.
     * NULL uses arc_scene_default_resolve_art. */
    arc_scene_art_resolver resolve_art;

    /* Optional roof ArtID covering tile (tx,ty), or 0xFFFFFFFFu if none. */
    uint32_t (*roof)(void *ctx, int tx, int ty);

    /* Optional sector/dynamic light list for the current view. */
    size_t (*light_count)(void *ctx);
    int    (*light_at)(void *ctx, size_t idx, arc_scene_light *out);

    /* Optional pre-sorted visible object array matching arc_scene_sort_objects
     * for `iso_mode`. When non-NULL and returning non-NULL, renderers skip
     * per-frame sorting and consume *count_out items directly (still culling). */
    const arc_scene_obj *(*sorted_objects)(void *ctx, int iso_mode, size_t *count_out);
} arc_scene_provider;

/* Initialization parameters for an arc_scene instance. */
typedef struct {
    arc_scene_provider prov;
    arc_artres        *artres;      /* borrowed decoded-ART cache (may be NULL) */
    arc_scene_proj     proj;        /* tile->screen projection (0s = defaults) */
    int                view_w;      /* <= 0 uses ARC_COOP_VIEW_W_TILES */
    int                view_h;      /* <= 0 uses ARC_COOP_VIEW_H_TILES */
    int                leash_radius;/* <= 0 uses ARC_COOP_LEASH_RADIUS_TILES */
    int                p1x, p1y;    /* initial P1 world tile */
    int                p2x, p2y;    /* initial P2 world tile (when p2_active) */
    int                p2_active;   /* 1 = P2 active at (p2x,p2y); 0 = spectate */
    int                draw_markers;/* 1 = draw P1/P2 markers; 0 = tiles/objs only */
    int                enable_roofs;/* 1 = render cutaway roofs (default 0) */
    int                enable_lighting; /* 1 = ambient/point-light pass (default 0) */
    uint8_t            ambient_r;   /* 0..255 (0,0,0 -> 255,255,255 default) */
    uint8_t            ambient_g;
    uint8_t            ambient_b;
} arc_scene_cfg;

/* Outcome of one co-op step on the map scene. */
typedef struct {
    int p1_moved;   /* 1 if P1 changed tile */
    int p2_moved;   /* 1 if P2 changed tile */
    int p1_blocked; /* 1 if P1 had non-zero move intent but did not move */
    int p2_blocked; /* 1 if P2 had non-zero move intent but did not move */
    int leash_ok;   /* 1 if arc_coop_invariant_ok holds after the tick */
} arc_scene_step_res;

/* Optional caller-owned padded iso ground-layer cache in world space. */
typedef struct arc_scene_ground_cache {
    uint32_t   *px;
    int         w, h;
    int         margin_x, margin_y;
    int         valid;
    int         screen_w, screen_h;
    int         tw, th;
    int         cam_x, cam_y, cam_w, cam_h;
    int         anchor_ox, anchor_oy;
    int         rx0, ry0, rx1, ry1;
    uint64_t    map_gen;
    const void *prov_ctx;
} arc_scene_ground_cache;

void arc_scene_ground_cache_destroy(arc_scene_ground_cache *gc);
void arc_scene_ground_cache_invalidate(arc_scene_ground_cache *gc);

#define ARC_SCENE_RESOLVE_CACHE_SIZE 256u
typedef struct {
    uint32_t    valid;
    uint32_t    art_id;
    uint64_t    gen;
    const void *prov_ctx;
    arc_scene_art_resolver resolver;
    int         res_ok;
    char        path[ARC_SCENE_PATH_MAX];
    uint32_t    frame;
    uint32_t    rot;
} arc_scene_resolve_entry;

#define ARC_SCENE_MAX_VIEW_LIGHTS 64
#define ARC_SCENE_LIGHT_VW        128
#define ARC_SCENE_LIGHT_VH        80
typedef struct {
    int     bshift, bsize, gw, gh, vw, vh;
    int     uniform_white;
    uint8_t vr[ARC_SCENE_LIGHT_VH * ARC_SCENE_LIGHT_VW];
    uint8_t vg[ARC_SCENE_LIGHT_VH * ARC_SCENE_LIGHT_VW];
    uint8_t vb[ARC_SCENE_LIGHT_VH * ARC_SCENE_LIGHT_VW];
} arc_scene_light_grid;

typedef struct {
    int                    min_bshift;        /* 4 = 16x16 (legacy), 3 = 8x8 (ultra; fits 128x80 at 960x600) */
    int                    smooth_fow;        /* 1 = 5-tap cross filter on FOW luminance grid */
    const arc_scene_light *extra_lights;       /* optional dynamic lights (lantern, spells, projectiles) */
    size_t                 extra_light_count;
    int                    raycast_shadows;   /* 1 = wall-occluded 2D Bresenham raycast shadows via prov.walkable */
} arc_scene_light_opts;

/* Maximum distinct .art paths tracked per rendered scene frame (B-099). */
#define ARC_SCENE_DISTINCT_CAP 512

typedef struct {
    char     paths[ARC_SCENE_DISTINCT_CAP][ARC_SCENE_PATH_MAX];
    uint32_t hashes[ARC_SCENE_DISTINCT_CAP];
    uint16_t buckets[1024]; /* 0 = empty, else entry index + 1 */
    uint32_t count;
    uint32_t overflow;
} arc_scene_distinct_arts;

/* Record a distinct .art path into `t`. If `path` is already recorded
 * (case-insensitive, slash-normalized), no-op. If `count >= ARC_SCENE_DISTINCT_CAP`,
 * increments `overflow` without modifying `paths`. */
void arc_scene_distinct_record(arc_scene_distinct_arts *t, const char *path);

/* Cumulative and last-frame scene rendering statistics. */
typedef struct {
    uint64_t frames_rendered;
    uint64_t tiles_queried;
    uint64_t tiles_culled;
    uint64_t tile_sprites_drawn;
    uint64_t objs_considered;
    uint64_t objs_culled;
    uint64_t obj_sprites_drawn;
    uint64_t player_sprites_drawn;
    uint64_t fallback_draws;
    uint64_t pin_overflow;
    uint64_t distinct_overflow;
    uint64_t distinct_arts_drawn;
    uint32_t last_frame_tiles;
    uint32_t last_frame_objs;
    uint32_t last_frame_auto_anim_objs;
    uint32_t last_frame_fallbacks;
    uint32_t last_frame_distinct_arts;
    uint32_t last_frame_distinct_overflow;

    /* B-100 object sprite pass counters (separate from tile counters): */
    uint64_t objects_drawn;
    uint64_t objects_culled;
    uint64_t objects_skipped;
    uint64_t object_fallbacks;
    uint64_t object_fallbacks_parse;
    uint64_t objects_overflow;
    uint64_t objects_field_error;
} arc_scene_stats;

/* Live map scene state (caller-allocated, zero heap allocations inside). */
typedef struct {
    arc_scene_provider prov;
    arc_artres        *artres;
    arc_scene_proj     proj;
    arc_coop_state     coop;
    arc_coop_los       los;
    int                view_w;
    int                view_h;
    int                leash_radius;
    int                draw_markers;
    /* Visible P2 target-cursor overlay (B-116, render-only): aim = the P2
     * pad's right-stick cursor pixel (B-114), target = the confirmed
     * companion move-target tile (B-112). Both flags default 0; the overlay
     * never mutates simulation state, so an inactive overlay renders frames
     * byte-identical to the pre-overlay renderer (scene-hash stable). */
    int                p2_aim_active;
    int                p2_aim_x;
    int                p2_aim_y;
    int                p2_target_active;
    int                p2_target_tx;
    int                p2_target_ty;
    int                p1_off_x;
    int                p1_off_y;
    int                p2_off_x;
    int                p2_off_y;
    int                p1_pal;
    int                p2_pal;
    int                enable_roofs;
    int                roof_focus_active;
    int                roof_focus_tx;
    int                roof_focus_ty;
    uint8_t            roof_hidden_cache[32 * 32];
    int                roof_cache_valid;
    int                roof_cache_gx0, roof_cache_gy0, roof_cache_gw, roof_cache_gh;
    int                roof_cache_p1cx, roof_cache_p1cy;
    int                roof_cache_p2act, roof_cache_p2cx, roof_cache_p2cy;
    int                roof_cache_foc_act, roof_cache_foc_cx, roof_cache_foc_cy;
    uint64_t           roof_cache_gen;
    const void        *roof_cache_prov_ctx;
    int                enable_lighting;
    const arc_fow     *fow;
    int                enable_fow;
    uint8_t            ambient_r;
    uint8_t            ambient_g;
    uint8_t            ambient_b;
    uint32_t           anim_time_ms;
    arc_scene_ground_cache *ground_cache;
    uint64_t                ground_cache_gen;
    arc_scene_resolve_entry resolve_cache[ARC_SCENE_RESOLVE_CACHE_SIZE];
    arc_scene_stats    stats;
    arc_scene_distinct_arts distinct;
} arc_scene;

/* Initialize `sc` from `cfg`. Returns 0 on success, -1 on invalid args
 * (NULL `sc`/`cfg`/`cfg->prov.tile` or non-positive map dimensions). */
int arc_scene_init(arc_scene *sc, const arc_scene_cfg *cfg);

/* Build an arc_coop_world bound to `sc`'s map dimensions, walkable() provider,
 * and SA-13 LOS visibility provider (`sc->los`). */
arc_coop_world arc_scene_coop_world(const arc_scene *sc);

/* Current shared camera tile rectangle [x, x+w) x [y, y+h) centered on P1 and
 * clamped to the map bounds via arc_coop_camera(). */
arc_coop_cam arc_scene_camera(const arc_scene *sc);

/* Preload resident sectors around the current camera view (+ margin)
 * before querying walkable or planning steps. */
void arc_scene_preload_camera(arc_scene *sc);

/* Advance one deterministic co-op simulation tick (P1/P2 movement, shared
 * camera leash, LOS visibility clamp) using the map's walkable() provider. */
arc_scene_step_res arc_scene_step(arc_scene *sc,
                                  arc_coop_move p1,
                                  arc_coop_move p2);

/* Symmetrized supercover line-of-sight between P1 and P2 over the map's
 * walkable() provider (delegates to arc_coop_los_visible). */
int arc_scene_los(const arc_scene *sc);

/* Render one frame of the map scene into `surf`:
 *   1. Computes the clamped shared camera via arc_coop_camera().
 *   2. Notifies prov.view(ctx, cam.x, cam.y, cam.w, cam.h) if set.
 *   3. Opens one decoded-ART pass (arc_artres_view_begin).
 *   4. Queries ONLY visible ground tiles in [cam.x, cam.x+cam.w) x
 *      [cam.y, cam.y+cam.h), resolves each tile u32 to (.art, frame), and
 *      blits via arc_surface_blit_argb (or draws a defined fallback swatch if
 *      unresolved / unavailable).
 *   5. Draws visible object sprites (culling off-screen objects) and optional
 *      P1/P2 co-op markers through the compositor.
 *   6. Ends the decoded-ART pass (arc_artres_view_end), releasing all per-frame
 *      pins before returning.
 * Returns 0 on success, -1 on invalid `sc`/`surf`. */
int arc_scene_render_frame(arc_scene *sc, arc_surface *surf);

/* Snapshot cumulative and last-frame scene stats into `*out`. */
void arc_scene_get_stats(const arc_scene *sc, arc_scene_stats *out);

/* Set the visible P2 target-cursor overlay state (B-116). aim_active = 1
 * draws the aim reticle at surface pixel (aim_x, aim_y); target_active = 1
 * draws the confirmed companion target frame at world tile (target_tx,
 * target_ty) while it is inside the camera view. Render-only: no effect on
 * simulation state, co-op hashes, or stats. */
void arc_scene_set_p2_overlay(arc_scene *sc, int aim_active, int aim_x, int aim_y,
                              int target_active, int target_tx, int target_ty);

/* Toggle roof cutaway rendering (render-only; default off preserves render hashes). */
void arc_scene_set_roofs(arc_scene *sc, int enable);

/* Set an optional world tile focus (e.g. active dialogue NPC) whose connected roof fades. */
void arc_scene_set_roof_focus(arc_scene *sc, int active, int tx, int ty);

/* Update the cached cutaway mask for a half-open world-tile viewport. */
void arc_scene_update_roof_mask(arc_scene *sc, int x0, int y0, int x1, int y1,
                                uint64_t eff_gen);

/* Sort `count` visible objects in exact ArcNET draw order (band, tile depth,
 * same-tile W/P/S order, tile coords, arrival order). */
int arc_scene_sort_objects(arc_scene_obj *objs, size_t count, int iso_mode);

/* Merge pre-sorted static objects and unsorted dynamic objects into a separate
 * output buffer. Static-only input is copied in its existing order.
 * Returns 0 on success or -1 on invalid input or allocation failure. */
int arc_scene_merge_sorted_objects(const arc_scene_obj *static_sorted, size_t static_n,
                                   const arc_scene_obj *dyn_objs, size_t dyn_n,
                                   int iso_mode, arc_scene_obj *out, size_t out_cap);

/* Toggle integer ambient + point-light modulation (render-only; default off). */
void arc_scene_set_lighting(arc_scene *sc, int enable,
                            uint8_t ambient_r, uint8_t ambient_g, uint8_t ambient_b);
void arc_scene_set_fow(arc_scene *sc, const arc_fow *fow, int enabled);

/* Returns 1 with a populated modulation grid, or 0 if no modulation is needed. */
int arc_scene_compute_light_grid(const arc_scene *sc, int surf_w, int surf_h,
                                 arc_coop_cam cam, arc_scene_light_grid *out);
int arc_scene_compute_light_grid_ex(const arc_scene *sc, int surf_w, int surf_h,
                                    arc_coop_cam cam,
                                    const arc_scene_light_opts *opts,
                                    arc_scene_light_grid *out);

int arc_scene_resolve_object_cached(arc_scene *sc, arc_scene_art_resolver resolver,
                                    uint64_t eff_gen, uint32_t art_id,
                                    char path_out[ARC_SCENE_PATH_MAX],
                                    uint32_t *frame_out, uint32_t *rot_out);

/* Set deterministic integer simulation time in ms for live looping world
 * scenery/light/eyecandy animations (0 keeps static frame 0 for goldens). */
void arc_scene_set_anim_time_ms(arc_scene *sc, uint32_t anim_time_ms);

#endif /* ARCPORT_SCENE_SCENE_H */
