/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Thin adapter from arc_map_loader to arc_scene_provider (B-088, D-090). */
#include "map/mapscene.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/mapkey.h"

#define SEC_CACHE_CAP ARC_MAP_MAX_LIVE_SECTORS

typedef struct {
    int32_t tx, ty;
    int null_aid;
    int counted;
} sec_skip;

typedef struct {
    uint64_t key;
    uint64_t slot_gen;
    const arc_sec *sec; /* identity only; never dereferenced after parsing */
    arc_scene_obj *objs;
    arc_scene_light *lights;
    sec_skip *skips;
    size_t obj_count, light_count, skip_count;
    size_t field_errors, no_location;
    size_t skipped_null_aid, objects_skipped;
    int errors_reported;
} sec_cache_entry;

typedef struct arc_map_sec_cache {
    sec_cache_entry entries[SEC_CACHE_CAP];
    size_t hand;
    uint64_t map_gen;
    uint32_t warm_cursor;
    uint32_t art_warm_cursor;
    uint32_t art_tile_cursor;
    uint64_t art_warm_hashes[64];
    uint8_t art_warm_hash_pos;
    uint8_t art_warm_hash_count;
    const arc_map_loader *loader;
    int include_objects;
    arc_map_obj_art_fn obj_art;
    void *user;
    arc_scene_obj *static_raw;
    size_t static_raw_cap, static_raw_count;
    arc_scene_obj *static_sorted;
    size_t static_sorted_cap, static_sorted_count;
    arc_scene_light *static_lights;
    size_t static_lights_cap, static_light_count;
    arc_scene_obj *merged_sorted;
    size_t merged_sorted_cap, merged_sorted_count;
    uint64_t static_sig;
    int static_valid;
    int merged_valid;
    int merged_iso;
    size_t static_arrival_base;
} arc_map_sec_cache;

static void sec_cache_entry_free(sec_cache_entry *e)
{
    free(e->objs);
    free(e->lights);
    free(e->skips);
    memset(e, 0, sizeof *e);
}

void arc_map_scene_adapter_destroy(arc_map_scene_adapter *ad)
{
    if (!ad) { return; }
    arc_map_sec_cache *cache = ad->sec_cache;
    if (cache) {
        for (size_t i = 0; i < SEC_CACHE_CAP; i++) {
            sec_cache_entry_free(&cache->entries[i]);
        }
        free(cache->static_raw);
        free(cache->static_sorted);
        free(cache->static_lights);
        free(cache->merged_sorted);
        free(cache);
    }
    ad->sec_cache = NULL;
    ad->view_valid = 0;
    ad->obj_count = ad->light_count = ad->extra_start = 0;
}

static int in_view(const arc_map_scene_adapter *ad, int32_t tx, int32_t ty, int margin)
{
    return (int64_t)tx >= (int64_t)ad->view_tx - margin &&
           (int64_t)tx < (int64_t)ad->view_tx + ad->view_tw + margin &&
           (int64_t)ty >= (int64_t)ad->view_ty - margin &&
           (int64_t)ty < (int64_t)ad->view_ty + ad->view_th + margin;
}

static void normalize_sector_tile(uint32_t sx, uint32_t sy,
                                  int32_t raw_x, int32_t raw_y,
                                  int32_t *tx_out, int32_t *ty_out)
{
    int32_t base_x = (int32_t)(sx * ARC_SEC_SIDE);
    int32_t base_y = (int32_t)(sy * ARC_SEC_SIDE);
    int32_t tx = raw_x;
    int32_t ty = raw_y;

    if ((sx > 0 || sy > 0) &&
        raw_x >= 0 && raw_x < (int32_t)ARC_SEC_SIDE &&
        raw_y >= 0 && raw_y < (int32_t)ARC_SEC_SIDE) {
        tx = base_x + raw_x;
        ty = base_y + raw_y;
    }
    *tx_out = tx;
    *ty_out = ty;
}

static int find_obj_location(const arc_obj *obj, int32_t *rx_out, int32_t *ry_out)
{
    if (!obj) { return -1; }
    /* T-MOB-1 (docs/spec/fmt-mob-sec.md §10): bit 1 is obj_f_location
     * (Location = 8-byte INT64, X in low 32, Y in high 32). */
    for (size_t i = 0; i < obj->prop_count; i++) {
        const arc_pro_prop *p = &obj->props[i];
        if (p->bit == 1u && p->type == ARC_PRO_WT_INT64 && p->present) {
            uint64_t u = (uint64_t)p->v.i64;
            *rx_out = (int32_t)(uint32_t)(u & 0xFFFFFFFFu);
            *ry_out = (int32_t)(uint32_t)(u >> 32);
            return 0;
        }
    }
    return -1;
}

static void collect_sector_sprites(arc_map_scene_adapter *ad,
                                   uint32_t sx, uint32_t sy,
                                   const arc_sec *sec)
{
    if (!ad || !sec || ad->ground_only) { return; }

    /* Collect resident sector point lights for integer scene lighting pass. */
    {
        uint32_t nl = arc_sec_light_count(sec);
        for (uint32_t i = 0; i < nl && ad->light_count < ARC_MAP_SCENE_MAX_LIGHTS; i++) {
            arc_sec_light lt;
            if (arc_sec_light_at(sec, i, &lt) != ARC_FMT_OK) { continue; }
            if ((lt.r | lt.g | lt.b) == 0u) { continue; }
            uint64_t u = (uint64_t)lt.tile_loc;
            int32_t raw_x = (int32_t)(uint32_t)(u & 0xFFFFFFFFu);
            int32_t raw_y = (int32_t)(uint32_t)(u >> 32);
            int32_t tx = 0, ty = 0;
            normalize_sector_tile(sx, sy, raw_x, raw_y, &tx, &ty);
            if (tx < ad->view_tx - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                tx >= ad->view_tx + ad->view_tw + ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                ty < ad->view_ty - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                ty >= ad->view_ty + ad->view_th + ARC_SCENE_OBJECT_CULL_MARGIN_TILES) {
                continue;
            }
            arc_scene_light *sl = &ad->lights[ad->light_count++];
            sl->tx       = tx;
            sl->ty       = ty;
            sl->offset_x = lt.offset_x;
            sl->offset_y = lt.offset_y;
            sl->flags    = lt.flags;
            sl->r        = lt.r;
            sl->g        = lt.g;
            sl->b        = lt.b;
        }
    }

    /* 1. Sector lights: arc_sec_light directly exposes `art_id`, `tile_loc`,
     *    `offset_x`, and `offset_y` (SA-05 §3.1, src/fmt/sec.h). */
    uint32_t nlights = arc_sec_light_count(sec);
    for (uint32_t i = 0; i < nlights; i++) {
        arc_sec_light lt;
        if (arc_sec_light_at(sec, i, &lt) != ARC_FMT_OK) { continue; }
        uint64_t u = (uint64_t)lt.tile_loc;
        int32_t raw_x = (int32_t)(uint32_t)(u & 0xFFFFFFFFu);
        int32_t raw_y = (int32_t)(uint32_t)(u >> 32);
        int32_t tx = 0, ty = 0;
        normalize_sector_tile(sx, sy, raw_x, raw_y, &tx, &ty);

        if (tx < ad->view_tx - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
            tx >= ad->view_tx + ad->view_tw + ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
            ty < ad->view_ty - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
            ty >= ad->view_ty + ad->view_th + ARC_SCENE_OBJECT_CULL_MARGIN_TILES) {
            continue;
        }

        if (ad->obj_count >= ARC_MAP_SCENE_MAX_OBJS) {
            ad->objects_overflow++;
            continue;
        }

        arc_scene_obj *so = &ad->objs[ad->obj_count++];
        so->tx            = tx;
        so->ty            = ty;
        so->offset_x      = lt.offset_x;
        so->offset_y      = lt.offset_y;
        so->art_id        = lt.art_id;
        so->object_type   = 3u;
        so->object_flags  = 0u;
        so->scenery_flags = 0u;
        so->arrival_order = (uint32_t)ad->total_objs_seen++;
    }

}

/* Parse the entire sector, without viewport or output-buffer limits. The
 * cached arrays contain values only, so loader eviction cannot dangle props. */
static int parse_sector(arc_map_scene_adapter *ad, uint32_t sx, uint32_t sy,
                        const arc_sec *sec, sec_cache_entry *e)
{
    size_t nl = arc_sec_light_count(sec);
    size_t no = arc_sec_object_count(sec);
    size_t obj_cap = no;
    if (!ad->include_objects) {
        if (no > SIZE_MAX - nl) { return -1; }
        obj_cap += nl; /* legacy light sprites precede obj_art sprites */
    }
    if (obj_cap > SIZE_MAX / sizeof *e->objs ||
        nl > SIZE_MAX / sizeof *e->lights || no > SIZE_MAX / sizeof *e->skips) {
        return -1;
    }
    if (obj_cap) { e->objs = malloc(obj_cap * sizeof *e->objs); }
    if (nl) { e->lights = malloc(nl * sizeof *e->lights); }
    if (ad->include_objects && no) { e->skips = malloc(no * sizeof *e->skips); }
    if ((obj_cap && !e->objs) || (nl && !e->lights) ||
        (ad->include_objects && no && !e->skips)) {
        sec_cache_entry_free(e);
        return -1;
    }

    for (uint32_t i = 0; i < nl; i++) {
        arc_sec_light lt;
        if (arc_sec_light_at(sec, i, &lt) != ARC_FMT_OK) { continue; }
        uint64_t loc = (uint64_t)lt.tile_loc;
        int32_t tx, ty;
        normalize_sector_tile(sx, sy, (int32_t)(uint32_t)loc,
                              (int32_t)(uint32_t)(loc >> 32), &tx, &ty);
        if ((lt.r | lt.g | lt.b) != 0u) {
            e->lights[e->light_count++] = (arc_scene_light){
                .tx = tx, .ty = ty, .offset_x = lt.offset_x, .offset_y = lt.offset_y,
                .flags = lt.flags, .r = lt.r, .g = lt.g, .b = lt.b
            };
        }
        if (!ad->include_objects) {
            e->objs[e->obj_count++] = (arc_scene_obj){
                .tx = tx, .ty = ty, .offset_x = lt.offset_x, .offset_y = lt.offset_y,
                .art_id = lt.art_id, .object_type = 3u
            };
        }
    }

    size_t sec_len = 0;
    const uint8_t *sec_bytes = arc_sec_bytes(sec, &sec_len);
    arc_proto_registry *protos = arc_map_loader_protos(ad->loader);
    for (size_t i = 0; i < no; i++) {
        arc_obj obj;
        if (arc_sec_object_at(sec, i, &obj) != ARC_FMT_OK) { continue; }
        arc_scene_obj so = {0};
        int32_t raw_x, raw_y;
        if (ad->include_objects) {
            arc_map_obj_fields fields;
            if (arc_map_resolve_obj_fields(protos, &obj, sec_bytes, sec_len, &fields) != 0) {
                e->field_errors++;
                continue;
            }
            if (!fields.location_present) {
                e->no_location++;
                continue;
            }
            normalize_sector_tile(sx, sy, fields.tile_x, fields.tile_y, &so.tx, &so.ty);
            int null_aid = !fields.aid_resolved || fields.aid == 0;
            if (null_aid || fields.is_not_drawn) {
                e->skips[e->skip_count++] = (sec_skip){so.tx, so.ty, null_aid, 0};
                continue;
            }
            so.art_id = fields.aid;
            so.offset_x = fields.offset_x;
            so.offset_y = fields.offset_y;
            so.object_type = fields.object_type;
            so.object_flags = fields.object_flags |
                ((fields.blit_flags & 0x10u) ? ARC_SCENE_OBJ_FLAG_BLEND_ADD : 0u);
            so.scenery_flags = fields.scenery_flags;
        } else {
            if (find_obj_location(&obj, &raw_x, &raw_y) != 0 ||
                ad->obj_art(ad->user, &obj, &so.art_id) != 0) { continue; }
            normalize_sector_tile(sx, sy, raw_x, raw_y, &so.tx, &so.ty);
            so.object_type = 3u;
        }
        e->objs[e->obj_count++] = so;
    }
    e->key = arc_sector_key(sx, sy);
    e->sec = sec;
    return 0;
}

static int collect_cached_sector(arc_map_scene_adapter *ad, uint32_t sx, uint32_t sy,
                                  const arc_sec *sec, uint64_t slot_gen)
{
    arc_map_sec_cache *cache = ad->sec_cache;
    uint64_t key = arc_sector_key(sx, sy);
    sec_cache_entry *e = NULL;
    for (size_t i = 0; i < SEC_CACHE_CAP; i++) {
        if (cache->entries[i].slot_gen == slot_gen &&
            cache->entries[i].sec == sec && cache->entries[i].key == key) {
            e = &cache->entries[i];
            break;
        }
    }
    if (!e) {
        /* Recycle only entries whose residency has ended. The cache has room
         * for every live slot, including the sector being collected. */
        for (size_t i = 0; i < SEC_CACHE_CAP; i++) {
            sec_cache_entry *candidate = &cache->entries[cache->hand];
            cache->hand = (cache->hand + 1u) % SEC_CACHE_CAP;
            if (candidate->slot_gen != 0u) {
                uint32_t cx, cy;
                uint64_t live_slot_gen = 0u;
                arc_sector_key_unpack(candidate->key, &cx, &cy);
                arc_map_loader_sector_sec_gen(ad->loader, cx, cy, &live_slot_gen);
                if (candidate->slot_gen == live_slot_gen) { continue; }
            }
            e = candidate;
            break;
        }
        if (!e) { return -1; }
        sec_cache_entry_free(e);
        if (parse_sector(ad, sx, sy, sec, e) != 0) { return -1; }
        e->slot_gen = slot_gen;
    }
    if (!e->errors_reported) {
        ad->objects_field_error += e->field_errors;
        ad->skipped_no_location += e->no_location;
        e->errors_reported = 1;
    }
    /* Reject flags/AIDs once, but count only when first inside the strict view.
     * Keep positions so camera movement preserves the existing stats contract. */
    for (size_t i = 0; i < e->skip_count; i++) {
        sec_skip *skip = &e->skips[i];
        if (!skip->counted && in_view(ad, skip->tx, skip->ty, 0)) {
            if (skip->null_aid) { ad->skipped_null_aid++; e->skipped_null_aid++; }
            else { ad->objects_skipped++; e->objects_skipped++; }
            skip->counted = 1;
        }
    }
    for (size_t i = 0; i < e->light_count && ad->light_count < ARC_MAP_SCENE_MAX_LIGHTS; i++) {
        const arc_scene_light *lt = &e->lights[i];
        if (in_view(ad, lt->tx, lt->ty, ARC_SCENE_OBJECT_CULL_MARGIN_TILES)) {
            ad->lights[ad->light_count++] = *lt;
        }
    }
    for (size_t i = 0; i < e->obj_count; i++) {
        const arc_scene_obj *so = &e->objs[i];
        if (!in_view(ad, so->tx, so->ty, ARC_SCENE_OBJECT_CULL_MARGIN_TILES)) { continue; }
        if (so->object_type == ARC_OBJ_TYPE_PORTAL && ad->walk_win &&
            arc_walk_win_is_door_open(ad->walk_win, so->tx, so->ty)) { continue; }
        if (ad->obj_count >= ARC_MAP_SCENE_MAX_OBJS) { ad->objects_overflow++; continue; }
        ad->objs[ad->obj_count] = *so;
        ad->objs[ad->obj_count++].arrival_order = (uint32_t)ad->total_objs_seen++;
    }
    return 0;
}

static uint64_t view_hash(uint64_t h, uint64_t value)
{
    return (h ^ value) * UINT64_C(1099511628211);
}

/* Hash fields explicitly: padding bytes and uninitialized arrival_order in
 * host-managed arrays must not affect the view fingerprint. */
static uint64_t hash_objects(uint64_t h, const arc_scene_obj *objs, size_t count)
{
    h = view_hash(h, (uintptr_t)objs);
    h = view_hash(h, count);
    for (size_t i = 0; objs && i < count; i++) {
        const arc_scene_obj *o = &objs[i];
        h = view_hash(h, (uint32_t)o->tx);
        h = view_hash(h, (uint32_t)o->ty);
        h = view_hash(h, (uint32_t)o->offset_x);
        h = view_hash(h, (uint32_t)o->offset_y);
        h = view_hash(h, o->art_id);
        h = view_hash(h, o->object_type);
        h = view_hash(h, o->object_flags);
        h = view_hash(h, o->scenery_flags);
    }
    return h;
}

static uint64_t static_view_fingerprint(const arc_map_scene_adapter *ad,
                                       int tx, int ty, int tw, int th, uint64_t gen)
{
    uint64_t h = view_hash(UINT64_C(14695981039346656037), gen);
    h = view_hash(h, (uintptr_t)ad->loader);
    h = view_hash(h, (uint32_t)tx);
    h = view_hash(h, (uint32_t)ty);
    h = view_hash(h, (uint32_t)tw);
    h = view_hash(h, (uint32_t)th);
    h = view_hash(h, (uint32_t)ad->ground_only);
    h = view_hash(h, (uint32_t)ad->include_objects);
    h = view_hash(h, (uintptr_t)ad->walk_win);
    if (ad->walk_win) {
        h = view_hash(h, (uint32_t)ad->walk_win->open_door_count);
        for (int i = 0; i < ad->walk_win->open_door_count; i++) {
            h = view_hash(h, (uint32_t)ad->walk_win->open_doors_tx[i]);
            h = view_hash(h, (uint32_t)ad->walk_win->open_doors_ty[i]);
        }
    }
    return h;
}

static uint64_t view_fingerprint(const arc_map_scene_adapter *ad, uint64_t static_sig)
{
    uint64_t h = view_hash(static_sig, (uint32_t)ad->skip_mob_active);
    h = view_hash(h, (uint32_t)ad->skip_mob_tx);
    h = view_hash(h, (uint32_t)ad->skip_mob_ty);
    h = hash_objects(h, ad->mob_objs, ad->mob_count);
    return hash_objects(h, ad->extra_objs, ad->extra_count);
}

static int ensure_buf(void **ptr, size_t *cap, size_t need, size_t elem_sz)
{
    if (need <= *cap) { return 0; }
    if (need > SIZE_MAX / elem_sz) { return -1; }
    void *buf = realloc(*ptr, need * elem_sz);
    if (!buf) { return -1; }
    *ptr = buf;
    *cap = need;
    return 0;
}

static void cache_static_view(arc_map_sec_cache *cache, const arc_map_scene_adapter *ad,
                             uint64_t sig)
{
    size_t count = ad->obj_count;
    size_t light_count = ad->light_count;
    void *buf = cache->static_raw;
    if (ensure_buf(&buf, &cache->static_raw_cap, count, sizeof *cache->static_raw) != 0) {
        return;
    }
    cache->static_raw = buf;
    buf = cache->static_sorted;
    if (ensure_buf(&buf, &cache->static_sorted_cap, count, sizeof *cache->static_sorted) != 0) {
        return;
    }
    cache->static_sorted = buf;
    buf = cache->static_lights;
    if (ensure_buf(&buf, &cache->static_lights_cap, light_count, sizeof *cache->static_lights) != 0) {
        return;
    }
    cache->static_lights = buf;

    if (count) {
        memcpy(cache->static_raw, ad->objs, count * sizeof *ad->objs);
        memcpy(cache->static_sorted, ad->objs, count * sizeof *ad->objs);
    }
    if (light_count) {
        memcpy(cache->static_lights, ad->lights, light_count * sizeof *ad->lights);
    }
    if (arc_scene_sort_objects(cache->static_sorted, count, 1) != 0) { return; }
    cache->static_raw_count = cache->static_sorted_count = count;
    cache->static_light_count = light_count;
    cache->static_arrival_base = ad->total_objs_seen;
    cache->static_sig = sig;
    cache->static_valid = 1;
}

static int adapter_preload(void *ctx, int tx, int ty, int tw, int th)
{
    arc_map_scene_adapter *ad = (arc_map_scene_adapter *)ctx;
    if (!ad || !ad->loader || tw <= 0 || th <= 0) { return -1; }
    if (tx < 0) { tx = 0; }
    if (ty < 0) { ty = 0; }

    int rc = arc_map_loader_view_hysteresis(ad->loader, tx, ty, tw, th, 24);
    if (rc < 0) {
        ad->last_view_err = rc;
        return rc;
    }
    ad->last_view_err = 0;
    return 0;
}

static uint64_t adapter_view_gen(void *ctx)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    return (ad && ad->loader) ? arc_map_loader_generation(ad->loader) : 0u;
}

static int perimeter_sector(uint32_t cursor, uint32_t cols, uint32_t rows,
                            uint32_t sx0, uint32_t sy0, uint32_t sx1, uint32_t sy1,
                            uint32_t *wx, uint32_t *wy)
{
    uint32_t offset = cursor / 4u;
    switch (cursor % 4u) {
    case 0u:
        if (sx0 == 0u) { return 0; }
        *wx = sx0 - 1u;
        *wy = sy0 + offset % (sy1 - sy0 + 1u);
        break;
    case 1u:
        if (sx1 + 1u >= cols) { return 0; }
        *wx = sx1 + 1u;
        *wy = sy0 + offset % (sy1 - sy0 + 1u);
        break;
    case 2u:
        if (sy0 == 0u) { return 0; }
        *wx = sx0 + offset % (sx1 - sx0 + 1u);
        *wy = sy0 - 1u;
        break;
    default:
        if (sy1 + 1u >= rows) { return 0; }
        *wx = sx0 + offset % (sx1 - sx0 + 1u);
        *wy = sy1 + 1u;
        break;
    }
    return 1;
}

static void warm_view_perimeter(arc_map_scene_adapter *ad, arc_map_sec_cache *cache,
                               uint64_t dec0, uint32_t sx0, uint32_t sy0,
                               uint32_t sx1, uint32_t sy1)
{
    arc_map_loader *loader = ad->loader;
    if (!cache || arc_map_loader_decode_count(loader) != dec0) { return; }
    uint32_t cols = arc_sector_span(arc_map_loader_width(loader));
    uint32_t rows = arc_sector_span(arc_map_loader_height(loader));
    if (sx0 >= cols || sy0 >= rows) { return; }
    if (sx1 >= cols) { sx1 = cols - 1u; }
    if (sy1 >= rows) { sy1 = rows - 1u; }

    uint32_t pcur = cache->warm_cursor;
    for (uint32_t i = 0; i < 4u; i++) {
        uint32_t wx, wy;
        if (perimeter_sector(pcur++, cols, rows, sx0, sy0, sx1, sy1, &wx, &wy)) {
            arc_map_loader_prefetch_sector(loader, wx, wy);
        }
    }
    for (uint32_t i = 0; i < 4u; i++) {
        uint32_t wx, wy;
        if (!perimeter_sector(cache->warm_cursor++, cols, rows, sx0, sy0, sx1, sy1,
                              &wx, &wy)) { continue; }
        if (arc_map_loader_warm_sector(loader, wx, wy) == 1 ||
            arc_map_loader_decode_count(loader) != dec0) { break; }
    }

    if (!ad->resolve_art || !arc_map_loader_has_prefetch(loader)) { return; }
    unsigned enq = 0;
    for (unsigned i = 0; i < 4u && enq < 2u; i++) {
        uint32_t wx, wy;
        if (!perimeter_sector(cache->art_warm_cursor++, cols, rows, sx0, sy0, sx1, sy1,
                              &wx, &wy)) { continue; }
        uint32_t tiles[4];
        int n = arc_map_loader_sample_cached_tiles(loader, wx, wy, &cache->art_tile_cursor,
                                                   tiles, 4u);
        for (int k = 0; k < n && enq < 2u; k++) {
            char path[ARC_SCENE_PATH_MAX];
            uint32_t frame, rotation;
            if (ad->resolve_art(ad->user, ARC_SCENE_ART_TILE, tiles[k], path, sizeof path,
                                &frame, &rotation) != 0 || !path[0]) { continue; }

            uint64_t hash = UINT64_C(14695981039346656037);
            for (const char *p = path; *p; p++) { hash = view_hash(hash, (unsigned char)*p); }
            size_t j = 0;
            while (j < cache->art_warm_hash_count && cache->art_warm_hashes[j] != hash) { j++; }
            if (j < cache->art_warm_hash_count) { continue; }
            cache->art_warm_hashes[cache->art_warm_hash_pos++ & 63u] = hash;
            if (cache->art_warm_hash_count < 64u) { cache->art_warm_hash_count++; }
            arc_map_loader_prefetch_path(loader, path);
            enq++;
        }
    }
}

static int adapter_view(void *ctx, int tx, int ty, int tw, int th)
{
    arc_map_scene_adapter *ad = (arc_map_scene_adapter *)ctx;
    if (!ad || !ad->loader || tw <= 0 || th <= 0) { return -1; }
    if (tx < 0) { tx = 0; }
    if (ty < 0) { ty = 0; }

    uint64_t dec0 = arc_map_loader_decode_count(ad->loader);
    int rc = arc_map_loader_view_hysteresis(ad->loader, tx, ty, tw, th, 24);
    if (rc < 0) {
        ad->last_view_err = rc;
        ad->view_valid = 0;
        return rc;
    }
    ad->last_view_err = 0;

    uint64_t gen = arc_map_loader_generation(ad->loader);
    uint64_t map_gen = arc_map_loader_map_generation(ad->loader);
    arc_map_sec_cache *cache = ad->sec_cache;
    if (cache && (cache->map_gen != map_gen || cache->loader != ad->loader ||
                  cache->include_objects != ad->include_objects ||
                  cache->obj_art != ad->obj_art || cache->user != ad->user)) {
        arc_map_scene_adapter_destroy(ad);
        cache = NULL;
    }
    if (!ad->ground_only && (ad->include_objects || ad->obj_art) && !cache) {
        cache = calloc(1, sizeof *cache);
        if (!cache) { ad->last_view_err = -1; ad->view_valid = 0; return -1; }
        cache->map_gen = map_gen;
        cache->loader = ad->loader;
        cache->include_objects = ad->include_objects;
        cache->obj_art = ad->obj_art;
        cache->user = ad->user;
        ad->sec_cache = cache;
    }
    uint32_t sx0 = (uint32_t)tx / ARC_SEC_SIDE;
    uint32_t sy0 = (uint32_t)ty / ARC_SEC_SIDE;
    uint32_t sx1 = ((uint32_t)tx + (uint32_t)tw - 1u) / ARC_SEC_SIDE;
    uint32_t sy1 = ((uint32_t)ty + (uint32_t)th - 1u) / ARC_SEC_SIDE;
    uint64_t s_sig = static_view_fingerprint(ad, tx, ty, tw, th, gen);
    uint64_t sig = view_fingerprint(ad, s_sig);
    if (ad->view_valid && ad->view_sig == sig) {
        warm_view_perimeter(ad, cache, dec0, sx0, sy0, sx1, sy1);
        return 0;
    }
    ad->view_valid = 0;

    ad->view_tx = tx;
    ad->view_ty = ty;
    ad->view_tw = tw;
    ad->view_th = th;

    /* Reset only current-view object/light buffers; counters remain cumulative (B-100 fix2) */
    ad->obj_count = 0;
    ad->extra_start = 0;
    ad->light_count = 0;
    int is_static_hit = !ad->ground_only && cache && cache->static_valid &&
                        cache->static_sig == s_sig;
    if (cache) { cache->merged_valid = 0; }
    if (is_static_hit) {
        /* Cached objects retain their arrival order. New orders use the cumulative counter. */
        ad->obj_count = cache->static_raw_count;
        ad->light_count = cache->static_light_count;
        if (ad->obj_count) {
            memcpy(ad->objs, cache->static_raw, ad->obj_count * sizeof *ad->objs);
        }
        if (ad->light_count) {
            memcpy(ad->lights, cache->static_lights, ad->light_count * sizeof *ad->lights);
        }
    } else if (!ad->ground_only) {
        if (cache) { cache->static_valid = 0; }
        for (uint32_t sy = sy0; sy <= sy1; sy++) {
            for (uint32_t sx = sx0; sx <= sx1; sx++) {
                uint64_t slot_gen = 0u;
                const arc_sec *sec = arc_map_loader_sector_sec_gen(ad->loader, sx, sy, &slot_gen);
                if (!sec) { continue; }
                if (cache) {
                    if (collect_cached_sector(ad, sx, sy, sec, slot_gen) != 0) {
                        ad->obj_count = ad->light_count = 0;
                        ad->last_view_err = -1;
                        return -1;
                    }
                } else {
                    collect_sector_sprites(ad, sx, sy, sec);
                }
            }
        }
        if (cache) { cache_static_view(cache, ad, s_sig); }
    }
    size_t dyn_start = ad->obj_count;

    if (!ad->ground_only && ad->include_objects && ad->mob_objs && ad->mob_count > 0) {
        for (size_t i = 0; i < ad->mob_count; i++) {
            const arc_scene_obj *mo = &ad->mob_objs[i];
            if (ad->skip_mob_active && mo->tx == ad->skip_mob_tx && mo->ty == ad->skip_mob_ty) {
                continue;
            }
            if (mo->object_type == ARC_OBJ_TYPE_PORTAL &&
                ad->walk_win &&
                arc_walk_win_is_door_open(ad->walk_win, mo->tx, mo->ty)) {
                continue;
            }
            if (mo->tx < ad->view_tx - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                mo->tx >= ad->view_tx + ad->view_tw + ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                mo->ty < ad->view_ty - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                mo->ty >= ad->view_ty + ad->view_th + ARC_SCENE_OBJECT_CULL_MARGIN_TILES) {
                continue;
            }
            if (ad->obj_count >= ARC_MAP_SCENE_MAX_OBJS) {
                ad->objects_overflow++;
                continue;
            }
            arc_scene_obj *so = &ad->objs[ad->obj_count++];
            *so = *mo;
            so->arrival_order = (uint32_t)ad->total_objs_seen++;
        }
    }
    ad->extra_start = ad->obj_count;
    if (!ad->ground_only && ad->include_objects && ad->extra_objs && ad->extra_count > 0) {
        for (size_t i = 0; i < ad->extra_count; i++) {
            const arc_scene_obj *eo = &ad->extra_objs[i];
            if (eo->tx < ad->view_tx - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                eo->tx >= ad->view_tx + ad->view_tw + ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                eo->ty < ad->view_ty - ARC_SCENE_OBJECT_CULL_MARGIN_TILES ||
                eo->ty >= ad->view_ty + ad->view_th + ARC_SCENE_OBJECT_CULL_MARGIN_TILES) {
                continue;
            }
            if (ad->obj_count >= ARC_MAP_SCENE_MAX_OBJS) {
                ad->objects_overflow++;
                continue;
            }
            ad->objs[ad->obj_count++] = *eo;
            ad->objs[ad->obj_count - 1].arrival_order = (uint32_t)ad->total_objs_seen++;
        }
    }
    if (!ad->ground_only && cache && cache->static_valid) {
        size_t dyn_n = ad->obj_count - dyn_start;
        size_t merged_count = cache->static_sorted_count + dyn_n;
        void *buf = cache->merged_sorted;
        /* A non-NULL buffer also represents a valid empty sorted view. */
        if (ensure_buf(&buf, &cache->merged_sorted_cap, merged_count ? merged_count : 1u,
                       sizeof *cache->merged_sorted) == 0) {
            cache->merged_sorted = buf;
            if (arc_scene_merge_sorted_objects(cache->static_sorted, cache->static_sorted_count,
                                               ad->objs + dyn_start, dyn_n, 1,
                                               cache->merged_sorted, cache->merged_sorted_cap) == 0) {
                cache->merged_sorted_count = merged_count;
                cache->merged_iso = 1;
                cache->merged_valid = 1;
            }
        }
    }
    ad->view_sig = sig;
    ad->view_valid = 1;
    warm_view_perimeter(ad, cache, dec0, sx0, sy0, sx1, sy1);
    return 0;
}

static uint32_t adapter_tile(void *ctx, int tx, int ty)
{
    arc_map_scene_adapter *ad = (arc_map_scene_adapter *)ctx;
    if (!ad || !ad->loader || tx < 0 || ty < 0) { return 0; }
    uint32_t t = arc_map_tile(ad->loader, tx, ty);
    if (t == 0u) {
        t = arc_map_terrain_tile(ad->loader, tx, ty);
    }
    return t;
}

static int adapter_walkable(void *ctx, int tx, int ty)
{
    arc_map_scene_adapter *ad = (arc_map_scene_adapter *)ctx;
    if (!ad || !ad->loader || tx < 0 || ty < 0) { return 0; }
    if (!arc_map_walkable(ad->loader, tx, ty)) { return 0; }
    if (ad->walk_win && ad->walk_win->grid.words) {
        int gx = tx - ad->walk_win->ox;
        int gy = ty - ad->walk_win->oy;
        if (gx >= 0 && gy >= 0 &&
            (uint32_t)gx < ad->walk_win->grid.w &&
            (uint32_t)gy < ad->walk_win->grid.h) {
            if (arc_walk_grid_blocked(&ad->walk_win->grid, gx, gy)) {
                return 0;
            }
        }
    }
    return 1;
}

static size_t adapter_obj_count(void *ctx)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    if (!ad || ad->ground_only) { return 0; }
    return ad->obj_count;
}

static int adapter_obj_at(void *ctx, size_t idx, arc_scene_obj *out)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    if (!ad || ad->ground_only || !out || idx >= ad->obj_count) { return -1; }
    *out = ad->objs[idx];
    return 0;
}

static const arc_scene_obj *adapter_sorted_objects(void *ctx, int iso_mode, size_t *count_out)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    const arc_map_sec_cache *cache = ad ? ad->sec_cache : NULL;
    if (!ad || !ad->view_valid || ad->ground_only || !cache ||
        !cache->static_valid || !cache->merged_valid || cache->merged_iso != iso_mode) {
        return NULL;
    }
    if (count_out) { *count_out = cache->merged_sorted_count; }
    return cache->merged_sorted;
}

static uint32_t adapter_roof(void *ctx, int tx, int ty)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    if (!ad || !ad->loader || ad->ground_only) { return 0xFFFFFFFFu; }
    return arc_map_roof_at(ad->loader, tx, ty);
}

static size_t adapter_light_count(void *ctx)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    if (!ad || ad->ground_only) { return 0; }
    return ad->light_count;
}

static int adapter_light_at(void *ctx, size_t idx, arc_scene_light *out)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    if (!ad || ad->ground_only || !out || idx >= ad->light_count) { return -1; }
    *out = ad->lights[idx];
    return 0;
}

static int adapter_resolve_art(void *ctx,
                               arc_scene_art_kind kind,
                               uint32_t id,
                               char *path_out,
                               size_t path_cap,
                               uint32_t *frame_out,
                               uint32_t *rotation_out)
{
    const arc_map_scene_adapter *ad = (const arc_map_scene_adapter *)ctx;
    if (ad && ad->resolve_art) {
        return ad->resolve_art(ad->user, kind, id, path_out, path_cap, frame_out, rotation_out);
    }
    return arc_scene_default_resolve_art(ad ? ad->user : NULL,
                                         kind, id, path_out, path_cap, frame_out, rotation_out);
}

int arc_map_scene_adapter_init(arc_map_scene_adapter *ad,
                               arc_map_loader *loader,
                               arc_scene_art_resolver resolve_art,
                               arc_map_obj_art_fn obj_art,
                               void *user,
                               arc_scene_provider *prov_out)
{
    if (!ad || !loader || !prov_out) { return -1; }
    uint64_t mw = arc_map_loader_width(loader);
    uint64_t mh = arc_map_loader_height(loader);
    if (mw == 0 || mh == 0 || mw > 0x3FFFFFFFull || mh > 0x3FFFFFFFull) {
        return -1;
    }

    memset(ad, 0, sizeof *ad);
    ad->loader      = loader;
    ad->resolve_art = resolve_art;
    ad->obj_art     = obj_art;
    ad->user        = user;

    memset(prov_out, 0, sizeof *prov_out);
    prov_out->ctx          = ad;
    prov_out->map_w        = (int)mw;
    prov_out->map_h        = (int)mh;
    prov_out->tile         = adapter_tile;
    prov_out->walkable     = adapter_walkable;
    prov_out->view         = adapter_view;
    prov_out->view_gen     = adapter_view_gen;
    prov_out->preload      = adapter_preload;
    prov_out->object_count = adapter_obj_count;
    prov_out->object_at    = adapter_obj_at;
    prov_out->sorted_objects = adapter_sorted_objects;
    prov_out->resolve_art  = adapter_resolve_art;
    prov_out->roof         = adapter_roof;
    prov_out->light_count  = adapter_light_count;
    prov_out->light_at     = adapter_light_at;
    return 0;
}

static int real_map_exists_cb(void *user, const char *path)
{
    const arc_map_source *src = (const arc_map_source *)user;
    if (!src || !path) { return 0; }
    if (src->exists) {
        int e = src->exists(src->ctx, path);
        if (e >= 0) { return e; }
    }
    if (src->read) {
        void *data = NULL;
        size_t size = 0;
        if (src->read(src->ctx, path, &data, &size) == 0) {
            free(data);
            return 1;
        }
    }
    return 0;
}

#define REAL_ART_CACHE_CAP 4096u
#define REAL_ART_ARENA_CAP (16u * 1024u)

typedef struct {
    uint32_t aid;
    uint32_t frame;
    uint32_t rotation;
    uint16_t path_off;
    uint16_t path_len;
    uint8_t kind;
    uint8_t state; /* 0 = empty, 1 = negative, 2 = resolved */
} real_art_entry;

/* 80 KiB of slots plus a 16 KiB arena; paths shared across animated ArtIDs. */
typedef struct {
    real_art_entry entries[REAL_ART_CACHE_CAP];
    char paths[REAL_ART_ARENA_CAP];
    size_t path_used;
    size_t count;
} real_art_cache;

static real_art_entry *real_art_slot(real_art_cache *cache, uint8_t kind,
                                      uint32_t aid)
{
    uint32_t hash = aid ^ ((uint32_t)kind * 0x9E3779B9u);
    hash ^= hash >> 16;
    hash *= 0x7FEB352Du;
    hash ^= hash >> 15;
    size_t slot = hash & (REAL_ART_CACHE_CAP - 1u);
    for (size_t i = 0; i < REAL_ART_CACHE_CAP; i++) {
        real_art_entry *entry = &cache->entries[slot];
        if (!entry->state || (entry->kind == kind && entry->aid == aid)) {
            return entry;
        }
        slot = (slot + 1u) & (REAL_ART_CACHE_CAP - 1u);
    }
    return NULL;
}

static void real_art_store(real_art_cache *cache, uint8_t kind, uint32_t aid,
                            const char *path, uint32_t frame, uint32_t rotation)
{
    if (!cache) { return; }
    size_t len = path ? strlen(path) : 0;
    if (len >= REAL_ART_ARENA_CAP) { return; }
    /* Recycle as a unit so slots never refer to overwritten arena strings.
     * Keep the table below 75% load for short linear probe chains. */
    if (cache->count >= REAL_ART_CACHE_CAP * 3u / 4u) {
        memset(cache, 0, sizeof *cache);
    }
    size_t off = 0;
    if (path) {
        while (off < cache->path_used) {
            if (strcmp(cache->paths + off, path) == 0) { break; }
            off += strlen(cache->paths + off) + 1;
        }
        if (off == cache->path_used) {
            if (len + 1 > REAL_ART_ARENA_CAP - cache->path_used) {
                memset(cache, 0, sizeof *cache);
                off = 0;
            }
            memcpy(cache->paths + off, path, len + 1);
            cache->path_used += len + 1;
        }
    }
    real_art_entry *entry = real_art_slot(cache, kind, aid);
    if (!entry) { return; }
    if (!entry->state) { cache->count++; }
    *entry = (real_art_entry){
        .aid = aid, .frame = frame, .rotation = rotation,
        .path_off = (uint16_t)off, .path_len = (uint16_t)len,
        .kind = kind, .state = path ? 2u : 1u
    };
}

static int objaid_res_ok(int rc, const arc_objaid_result *r)
{
    return rc == 0 && r && r->key_found && r->file_exists && r->path[0] != '\0';
}

#define ARC_AID_WEP_MASK    0x0000000Fu
#define ARC_AID_ANIM_MASK   0x000007C0u
#define ARC_AID_ROT_MASK    0x00003800u
#define ARC_AID_FRAME_MASK  0x0007C000u
#define ARC_AID_SHIELD_MASK 0x00080000u
#define ARC_AID_ARMOR_MASK  0x00F00000u

static int try_probe_cand(const arc_objaid_tables *tables,
                          const arc_map_source *src,
                          uint32_t cand,
                          arc_objaid_result *out)
{
    arc_objaid_result tmp;
    memset(&tmp, 0, sizeof tmp);
    int rc = arc_objaid_resolve(tables, cand, real_map_exists_cb, (void *)src, &tmp);
    if (objaid_res_ok(rc, &tmp)) {
        *out = tmp;
        return 1;
    }
    return 0;
}

static void add_cand(uint32_t *cands,
                     size_t *n,
                     size_t cap,
                     uint32_t orig_aid,
                     uint32_t cand)
{
    if (cand == orig_aid || *n >= cap) { return; }
    for (size_t j = 0; j < *n; j++) {
        if (cands[j] == cand) { return; }
    }
    cands[(*n)++] = cand;
}

static int resolve_actor_aid_fallback(const arc_objaid_tables *tables,
                                      const arc_map_source *src,
                                      uint32_t id,
                                      uint32_t aid,
                                      int is_player,
                                      arc_objaid_result *out)
{
    uint32_t rot_only         = aid & ARC_AID_ROT_MASK;
    uint32_t cur_anim         = (aid >> 6) & 0x1Fu;
    uint32_t atype            = aid >> 28;
    uint32_t base_no_wep_sh   = aid & ~(ARC_AID_WEP_MASK | ARC_AID_SHIELD_MASK);
    uint32_t pose_idle_prefix = aid & ~(ARC_AID_WEP_MASK | ARC_AID_SHIELD_MASK |
                                        ARC_AID_ANIM_MASK | ARC_AID_FRAME_MASK);
    uint32_t cands[28];
    size_t n = 0;

    /* 1. Same anim/frame, weapon 'A', then without shield. */
    add_cand(cands, &n, 28u, aid, aid & ~ARC_AID_WEP_MASK);
    add_cand(cands, &n, 28u, aid, base_no_wep_sh);

    /* 2. Same anim/frame, weapon 'B', then without shield. */
    add_cand(cands, &n, 28u, aid, (aid & ~ARC_AID_WEP_MASK) | 1u);
    add_cand(cands, &n, 28u, aid, base_no_wep_sh | 1u);

    /* 3. Kick ('v', 21) -> attack ('u', 20). */
    if (cur_anim == 21u) {
        add_cand(cands, &n, 28u, aid, (aid & ~ARC_AID_ANIM_MASK) | (20u << 6));
        add_cand(cands, &n, 28u, aid, (base_no_wep_sh & ~ARC_AID_ANIM_MASK) | (20u << 6));
        add_cand(cands, &n, 28u, aid,
                 (aid & ~(ARC_AID_ANIM_MASK | ARC_AID_WEP_MASK)) | (20u << 6) | 1u);
        add_cand(cands, &n, 28u, aid,
                 (base_no_wep_sh & ~ARC_AID_ANIM_MASK) | (20u << 6) | 1u);
    }

    /* 4. Attack ('u', 20) shieldless weapon 'B'. */
    if (cur_anim == 20u) {
        add_cand(cands, &n, 28u, aid,
                 (base_no_wep_sh & ~ARC_AID_ANIM_MASK) | (20u << 6) | 1u);
    }

    /* 5. Run ('g', 6) or SneakWalk ('d', 3) -> Walk ('b', 1). */
    if (cur_anim == 6u || cur_anim == 3u) {
        add_cand(cands, &n, 28u, aid,
                 (base_no_wep_sh & ~ARC_AID_ANIM_MASK) | (1u << 6));
    }

    /* 6. Walk ('b', 1) -> Run ('g', 6). */
    if (cur_anim == 1u) {
        add_cand(cands, &n, 28u, aid,
                 (base_no_wep_sh & ~ARC_AID_ANIM_MASK) | (6u << 6));
    }

    /* 7. Crit deaths (17..19) -> Death (7). */
    if (cur_anim >= 17u && cur_anim <= 19u) {
        add_cand(cands, &n, 28u, aid,
                 (base_no_wep_sh & ~ARC_AID_ANIM_MASK) | (7u << 6));
    }

    /* 8. Non-idle -> Idle 'A' / 'B' frame 0. */
    if (cur_anim != 0u) {
        add_cand(cands, &n, 28u, aid, pose_idle_prefix | rot_only);
        add_cand(cands, &n, 28u, aid, pose_idle_prefix | rot_only | 1u);
    }

    /* 9. Player critter armor 'V1' fallback. */
    if (is_player && atype == 2u) {
        uint32_t v1_aid  = (aid & ~ARC_AID_ARMOR_MASK) | (1u << 20);
        uint32_t v1_base = v1_aid & ~(ARC_AID_WEP_MASK | ARC_AID_SHIELD_MASK);
        uint32_t v1_idle = v1_aid & ~(ARC_AID_WEP_MASK | ARC_AID_SHIELD_MASK |
                                      ARC_AID_ANIM_MASK | ARC_AID_FRAME_MASK);
        add_cand(cands, &n, 28u, aid, v1_aid);
        add_cand(cands, &n, 28u, aid, (v1_base & ~ARC_AID_ANIM_MASK) | (1u << 6));
        add_cand(cands, &n, 28u, aid, v1_idle | rot_only);
        add_cand(cands, &n, 28u, aid, v1_idle | rot_only | 1u);
    }

    /* 10. Player-only default human fallback base. */
    if (is_player) {
        uint32_t fb_base = (id == 1u) ? 0x28100000u : 0x28500000u;
        add_cand(cands, &n, 28u, aid, fb_base | (aid & 0x0007FFC0u));
        add_cand(cands, &n, 28u, aid, fb_base | (aid & 0x0007FFC0u) | 1u);
        add_cand(cands, &n, 28u, aid, fb_base | rot_only | (1u << 6));
        add_cand(cands, &n, 28u, aid, fb_base | rot_only | (6u << 6));
        add_cand(cands, &n, 28u, aid, fb_base | rot_only);
        add_cand(cands, &n, 28u, aid, fb_base | rot_only | 1u);
    }

    for (size_t i = 0; i < n; i++) {
        if (try_probe_cand(tables, src, cands[i], out)) {
            return 0;
        }
    }
    return -1;
}

static int real_map_resolve_art(void *ctx,
                                arc_scene_art_kind kind,
                                uint32_t id,
                                char *path_out,
                                size_t path_cap,
                                uint32_t *frame_out,
                                uint32_t *rotation_out)
{
    arc_real_map_scene *rms = (arc_real_map_scene *)ctx;
    if (!rms || !path_out || path_cap == 0) { return -1; }
    if (kind != ARC_SCENE_ART_TILE &&
        ((kind != ARC_SCENE_ART_OBJECT && kind != ARC_SCENE_ART_PLAYER) ||
         !rms->include_objects)) {
        return -1;
    }
    uint32_t aid = id;
    if (kind == ARC_SCENE_ART_PLAYER) {
        uint32_t base = (id == 1u)
            ? (rms->p1_base_aid ? rms->p1_base_aid : 0x28102000u)
            : (rms->p2_base_aid ? rms->p2_base_aid : 0x20382000u);
        uint8_t rot     = (id == 1u) ? rms->p1_rot        : rms->p2_rot;
        uint8_t frame   = (id == 1u) ? rms->p1_frame      : rms->p2_frame;
        uint8_t anim    = (id == 1u) ? rms->p1_anim       : rms->p2_anim;
        uint8_t use_wep = (id == 1u) ? rms->p1_use_weapon : rms->p2_use_weapon;
        uint8_t wep     = (id == 1u) ? rms->p1_weapon     : rms->p2_weapon;
        aid = (base & ~0x0007FFC0u) |
              (((uint32_t)frame & 0x1Fu) << 14) |
              (((uint32_t)rot & 0x7u) << 11) |
              (((uint32_t)anim & 0x1Fu) << 6);
        if (use_wep) {
            aid = (aid & ~0xFu) | ((uint32_t)wep & 0xFu);
        }
    }
    if (!rms->art_cache) { rms->art_cache = calloc(1, sizeof(real_art_cache)); }
    real_art_cache *cache = rms->art_cache;
    if (kind == ARC_SCENE_ART_TILE && rotation_out) { *rotation_out = 0; }
    if (cache) {
        const real_art_entry *entry = real_art_slot(cache, (uint8_t)kind, aid);
        if (entry && entry->state) {
            if (entry->state == 1u || entry->path_len >= path_cap) { return -1; }
            memcpy(path_out, cache->paths + entry->path_off, (size_t)entry->path_len + 1);
            if (frame_out) { *frame_out = entry->frame; }
            if (rotation_out) { *rotation_out = entry->rotation; }
            return 0;
        }
    }

    arc_objaid_result res;
    memset(&res, 0, sizeof res);
    int rc;
    if (kind == ARC_SCENE_ART_TILE) {
        rc = arc_tileres_resolve_art(&rms->tileres, kind, aid, res.path,
                                     sizeof res.path, &res.frame_index, &res.rotation);
    } else {
        rc = arc_objaid_resolve(&rms->objaid_tables, aid, real_map_exists_cb, &rms->src, &res);
        if (!objaid_res_ok(rc, &res)) {
            uint32_t atype = aid >> 28;
            if (kind == ARC_SCENE_ART_PLAYER || atype == 2u || atype == 12u || atype == 13u) {
                rc = resolve_actor_aid_fallback(&rms->objaid_tables, &rms->src, id, aid,
                                                kind == ARC_SCENE_ART_PLAYER, &res);
            }
        }
        if (!objaid_res_ok(rc, &res)) { rc = -1; }
    }
    real_art_store(cache, (uint8_t)kind, aid, rc == 0 ? res.path : NULL,
                    res.frame_index, res.rotation);
    if (rc != 0) { return -1; }
    size_t len = strlen(res.path);
    if (len >= path_cap) { return -1; }
    memcpy(path_out, res.path, len + 1);
    if (frame_out) { *frame_out = res.frame_index; }
    if (rotation_out) { *rotation_out = res.rotation; }
    return 0;
}

int arc_real_map_scene_init_ex(arc_real_map_scene *rms,
                               arc_map_loader *loader,
                               arc_map_source src,
                               arc_artres *artres,
                               int surf_w,
                               int surf_h,
                               int center_tx,
                               int center_ty,
                               int include_objects)
{
    if (!rms) { return -1; }
    memset(rms, 0, sizeof *rms);
    if (!loader || surf_w <= 0 || surf_h <= 0) {
        return -1;
    }
    uint64_t mw = arc_map_loader_width(loader);
    uint64_t mh = arc_map_loader_height(loader);
    if (mw == 0 || mh == 0 || mw > 0x3FFFFFFFull || mh > 0x3FFFFFFFull) {
        return -1;
    }

    rms->src = src;
    rms->surf_w = surf_w;
    rms->surf_h = surf_h;
    rms->include_objects = include_objects;

    if (arc_tileres_init(&rms->tileres, src) != 0) {
        arc_real_map_scene_destroy(rms);
        return -1;
    }

    if (include_objects) {
        if (arc_objaid_tables_init(&rms->objaid_tables, src) != 0) {
            arc_real_map_scene_destroy(rms);
            return -1;
        }
    }

    if (arc_map_scene_adapter_init(&rms->adapter,
                                   loader,
                                   real_map_resolve_art,
                                   NULL,
                                   rms,
                                   &rms->prov) != 0) {
        arc_real_map_scene_destroy(rms);
        return -1;
    }

    if (include_objects) {
        rms->adapter.ground_only = 0;
        rms->adapter.include_objects = 1;
    } else {
        rms->adapter.ground_only = 1;
        rms->adapter.include_objects = 0;
        rms->prov.object_count   = NULL;
        rms->prov.object_at      = NULL;
        rms->prov.roof           = NULL;
        rms->prov.light_count    = NULL;
        rms->prov.light_at       = NULL;
    }

    int map_w = (int)mw;
    int map_h = (int)mh;

    int auto_center = (center_tx < 0 || center_ty < 0);
    int ctx = center_tx;
    int cty = center_ty;
    if (ctx < 0) { ctx = map_w / 2; }
    if (cty < 0) { cty = map_h / 2; }
    if (ctx >= map_w) { ctx = map_w - 1; }
    if (cty >= map_h) { cty = map_h - 1; }

    /* Tile viewport size to comfortably cover the surface in 80x40 isometric diamond */
    int64_t span_x = ((int64_t)surf_w + 79) / 80;
    int64_t span_y = ((int64_t)surf_h + 39) / 40;
    int64_t radius = span_x + span_y + 4;
    int64_t view_tiles_64 = radius * 2;
    if (view_tiles_64 < 32) { view_tiles_64 = 32; }
    if (view_tiles_64 > 0x3FFFFFFFL) {
        arc_real_map_scene_destroy(rms);
        return -1;
    }
    uint64_t max_sec = ((uint64_t)view_tiles_64 + 62) / 64 + 1;
    if (max_sec * max_sec > ARC_MAP_MAX_LIVE_SECTORS) {
        arc_real_map_scene_destroy(rms);
        return -1;
    }
    int view_tiles = (int)view_tiles_64;

    if (auto_center) {
        int v0x = ctx - view_tiles / 2;
        int v0y = cty - view_tiles / 2;
        if (v0x < 0) { v0x = 0; }
        if (v0y < 0) { v0y = 0; }
        (void)arc_map_loader_view(loader, v0x, v0y, view_tiles, view_tiles);
        uint32_t ctile = arc_map_tile(loader, ctx, cty);
        if (ctile == 0u || (ctile & 0x0FFFC000u) == 0x071C0000u || !arc_map_walkable(loader, ctx, cty)) {
            int64_t sum_tx = 0, sum_ty = 0, cnt = 0;
            for (int ty = v0y; ty < v0y + view_tiles && ty < map_h; ty++) {
                for (int tx = v0x; tx < v0x + view_tiles && tx < map_w; tx++) {
                    uint32_t t = arc_map_tile(loader, tx, ty);
                    if (t != 0u && (t & 0x0FFFC000u) != 0x071C0000u && arc_map_walkable(loader, tx, ty)) {
                        sum_tx += tx;
                        sum_ty += ty;
                        cnt++;
                    }
                }
            }
            if (cnt > 0) {
                int target_tx = (int)(sum_tx / cnt);
                int target_ty = (int)(sum_ty / cnt);
                int best_tx = ctx, best_ty = cty;
                int64_t best_d2 = 0x7FFFFFFFFFFFFFFFLL;
                for (int ty = v0y; ty < v0y + view_tiles && ty < map_h; ty++) {
                    for (int tx = v0x; tx < v0x + view_tiles && tx < map_w; tx++) {
                        uint32_t t = arc_map_tile(loader, tx, ty);
                        if (t != 0u && (t & 0x0FFFC000u) != 0x071C0000u && arc_map_walkable(loader, tx, ty)) {
                            int64_t dx = (int64_t)tx - target_tx;
                            int64_t dy = (int64_t)ty - target_ty;
                            int64_t d2 = dx * dx + dy * dy;
                            if (d2 < best_d2) {
                                best_d2 = d2;
                                best_tx = tx;
                                best_ty = ty;
                            }
                        }
                    }
                }
                ctx = best_tx;
                cty = best_ty;
            }
        }
    }

    rms->center_tx    = ctx;
    rms->center_ty    = cty;
    rms->view_w_tiles = view_tiles;
    rms->view_h_tiles = view_tiles;

    /* Camera calculation: viewport centered on (ctx, cty) */
    int cw = view_tiles < map_w ? view_tiles : map_w;
    int ch = view_tiles < map_h ? view_tiles : map_h;
    int cam_x = ctx - cw / 2;
    if (cam_x < 0) { cam_x = 0; }
    if (cam_x > map_w - cw) { cam_x = map_w - cw; }
    int cam_y = cty - ch / 2;
    if (cam_y < 0) { cam_y = 0; }
    if (cam_y > map_h - ch) { cam_y = map_h - ch; }

    int rx_center = ctx - cam_x;
    int ry_center = cty - cam_y;

    /* Screen coordinates for center tile diamond:
     * We want (sx, sy + 20) = (surf_w / 2, surf_h / 2).
     * Since sx = ox + (ry_center - rx_center) * 40
     *       sy = oy + (rx_center + ry_center) * 20
     * We solve for ox and oy: */
    int ox = (surf_w / 2) - (ry_center - rx_center) * 40;
    int oy = (surf_h / 2 - 20) - (rx_center + ry_center) * 20;

    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov             = rms->prov;
    cfg.artres           = artres;
    cfg.proj.iso_mode    = 1;
    cfg.proj.tile_w_px   = 80;
    cfg.proj.tile_h_px   = 40;
    cfg.proj.origin_x_px = ox;
    cfg.proj.origin_y_px = oy;
    cfg.proj.map_w       = map_w;
    cfg.proj.map_h       = map_h;
    cfg.view_w           = view_tiles;
    cfg.view_h           = view_tiles;
    cfg.p1x              = ctx;
    cfg.p1y              = cty;
    cfg.draw_markers     = 0;

    if (arc_scene_init(&rms->scene, &cfg) != 0) {
        arc_real_map_scene_destroy(rms);
        return -1;
    }

    /* Reset adapter stats so they reflect rendered frames, not scene init */
    rms->adapter.objects_skipped     = 0;
    rms->adapter.objects_field_error = 0;
    rms->adapter.objects_overflow    = 0;
    rms->adapter.skipped_null_aid    = 0;
    rms->adapter.skipped_no_location = 0;
    rms->adapter.view_valid = 0;
    arc_map_sec_cache *cache = rms->adapter.sec_cache;
    if (cache) {
        cache->static_valid = 0;
        cache->merged_valid = 0;
        for (size_t i = 0; i < SEC_CACHE_CAP; i++) {
            sec_cache_entry *e = &cache->entries[i];
            e->errors_reported = 0;
            e->skipped_null_aid = e->objects_skipped = 0;
            for (size_t j = 0; j < e->skip_count; j++) { e->skips[j].counted = 0; }
        }
    }

    return 0;
}

int arc_real_map_scene_init(arc_real_map_scene *rms,
                            arc_map_loader *loader,
                            arc_map_source src,
                            arc_artres *artres,
                            int surf_w,
                            int surf_h,
                            int center_tx,
                            int center_ty)
{
    return arc_real_map_scene_init_ex(rms, loader, src, artres, surf_w, surf_h, center_tx, center_ty, 0);
}

int arc_real_map_scene_render(arc_real_map_scene *rms, arc_surface *surf)
{
    if (!rms || !surf) { return -1; }
    if (rms->p1_base_aid) {
        rms->scene.p1_pal = (int)((rms->p1_base_aid >> 4) & 3u);
    }
    if (rms->p2_base_aid) {
        rms->scene.p2_pal = (int)((rms->p2_base_aid >> 4) & 3u);
    }
    int rc = arc_scene_render_frame(&rms->scene, surf);
    if (rc != 0) {
        if (rms->adapter.last_view_err != 0) {
            return rms->adapter.last_view_err;
        }
        return rc;
    }
    return 0;
}

int arc_real_map_scene_set_center(arc_real_map_scene *rms, int tx, int ty)
{
    if (!rms || !rms->adapter.loader) { return -1; }
    int map_w = rms->prov.map_w;
    int map_h = rms->prov.map_h;
    if (map_w <= 0 || map_h <= 0) { return -1; }

    /* Clamp to map bounds */
    if (tx < 0) { tx = 0; }
    if (ty < 0) { ty = 0; }
    if (tx >= map_w) { tx = map_w - 1; }
    if (ty >= map_h) { ty = map_h - 1; }

    rms->center_tx = tx;
    rms->center_ty = ty;

    int view_tiles = rms->view_w_tiles;
    int cw = view_tiles < map_w ? view_tiles : map_w;
    int ch = view_tiles < map_h ? view_tiles : map_h;
    int cam_x = tx - cw / 2;
    if (cam_x < 0) { cam_x = 0; }
    if (cam_x > map_w - cw) { cam_x = map_w - cw; }
    int cam_y = ty - ch / 2;
    if (cam_y < 0) { cam_y = 0; }
    if (cam_y > map_h - ch) { cam_y = map_h - ch; }

    int rx_center = tx - cam_x;
    int ry_center = ty - cam_y;

    int ox = (rms->surf_w / 2) - (ry_center - rx_center) * 40;
    int oy = (rms->surf_h / 2 - 20) - (rx_center + ry_center) * 20;

    rms->scene.proj.origin_x_px = ox;
    rms->scene.proj.origin_y_px = oy;
    rms->scene.proj.map_w       = map_w;
    rms->scene.proj.map_h       = map_h;
    rms->scene.coop.p1x         = tx;
    rms->scene.coop.p1y         = ty;

    return 0;
}

void arc_real_map_scene_get_stats(const arc_real_map_scene *rms, arc_scene_stats *out)
{
    if (!out) { return; }
    if (!rms) { memset(out, 0, sizeof *out); return; }
    arc_scene_get_stats(&rms->scene, out);
    out->objects_skipped += rms->adapter.objects_skipped;
    out->objects_overflow += rms->adapter.objects_overflow;
    out->objects_field_error += rms->adapter.objects_field_error;
}

static uint64_t isqrt64(uint64_t n)
{
    uint64_t res = 0u;
    uint64_t bit = (uint64_t)1u << 62;
    while (bit > n) {
        bit >>= 2;
    }
    while (bit != 0u) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

uint32_t arc_art_locomotion_step_ms(const arc_art *art,
                                    const arc_art_frame *frames,
                                    uint32_t frame_total,
                                    uint32_t rot,
                                    int dx,
                                    int dy,
                                    uint8_t anim)
{
    int64_t sx = (int64_t)(dy - dx) * 40;
    int64_t sy = (int64_t)(dx + dy) * 20;
    uint64_t tile_dist = isqrt64((uint64_t)(sx * sx) +
                                 (uint64_t)((2 * sy) * (2 * sy)));
    uint32_t base = (anim == 6u) ? 170u : ((anim == 3u) ? 1000u : 550u);
    if (tile_dist == 0u) {
        return base;
    }

    uint64_t fb_ms = ((uint64_t)base * tile_dist + 28u) / 56u;
    if (fb_ms < 80u) { fb_ms = 80u; }
    if (fb_ms > 1500u) { fb_ms = 1500u; }

    if (!art || !frames || art->hdr.frame_count == 0u || frame_total == 0u) {
        return (uint32_t)fb_ms;
    }

    uint32_t fps = (art->hdr.frame_rate > 0u)
        ? art->hdr.frame_rate
        : ((anim == 6u) ? 20u : ((anim == 3u) ? 10u : 17u));
    uint32_t fc = art->hdr.frame_count;
    uint32_t sdir = (art->hdr.flags & ARC_ART_FLAG_STATIC)
        ? 0u
        : (rot % (art->hdr.rotations ? art->hdr.rotations : 8u));

    int64_t sum_dx = 0;
    int64_t sum_dy = 0;
    for (uint32_t f = 0u; f < fc; f++) {
        uint32_t flat = 0u;
        if (arc_art_frame_index(art, sdir, f, &flat) == 0 && flat < frame_total) {
            sum_dx += (int64_t)frames[flat].delta_x;
            sum_dy += (int64_t)frames[flat].delta_y;
        }
    }

    uint64_t cycle_dist = isqrt64((uint64_t)(sum_dx * sum_dx) +
                                  (uint64_t)((2 * sum_dy) * (2 * sum_dy)));
    if (cycle_dist == 0u) {
        return (uint32_t)fb_ms;
    }

    uint64_t cycle_ms = ((uint64_t)fc * 1000u + (uint64_t)(fps / 2u)) / (uint64_t)fps;
    uint64_t step_ms = (cycle_ms * tile_dist + (cycle_dist / 2u)) / cycle_dist;
    if (step_ms < 80u) { step_ms = 80u; }
    if (step_ms > 1500u) { step_ms = 1500u; }
    return (uint32_t)step_ms;
}

void arc_real_map_scene_destroy(arc_real_map_scene *rms)
{
    if (!rms) { return; }
    free(rms->art_cache);
    arc_map_scene_adapter_destroy(&rms->adapter);
    arc_tileres_destroy(&rms->tileres);
    if (rms->include_objects) {
        arc_objaid_tables_free(&rms->objaid_tables);
    }
    memset(rms, 0, sizeof *rms);
}

