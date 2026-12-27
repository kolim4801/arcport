/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "map/mapscene_vfs.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/mob.h"
#include "fmt/rdle.h"
#include "map/objfield.h"
#include "map/proto.h"

static int oid_is_nonnull(const arc_pro_objectid *oid)
{
    if (!oid) return 0;
    if (oid->oid_type != 0) return 1;
    for (size_t i = 8u; i < 24u; ++i) if (oid->raw[i] != 0u) return 1;
    return 0;
}

static int cmp_vfs_entries(const void *a, const void *b)
{
    const arc_map_vfs_entry *ea = (const arc_map_vfs_entry *)a;
    const arc_map_vfs_entry *eb = (const arc_map_vfs_entry *)b;
    return strcmp(ea->map_dir, eb->map_dir);
}

typedef struct {
    arc_map_vfs_list *list;
    int               failed;
} map_enum_ctx;

static int cb_vfs_collect_maps(const char *path, void *user)
{
    map_enum_ctx *ctx = (map_enum_ctx *)user;
    if (!path) { return 0; }

    /* Must start with maps\ */
    if (strncmp(path, "maps\\", 5) != 0) {
        return 0;
    }

    const char *slash = strchr(path + 5, '\\');
    if (!slash) {
        /* File directly under maps\, not in a map subdirectory */
        return 0;
    }

    size_t dlen = (size_t)(slash - path);
    char dir_buf[512];
    if (dlen >= sizeof dir_buf) {
        ctx->failed = 1;
        return 1;
    }
    memcpy(dir_buf, path, dlen);
    dir_buf[dlen] = '\0';

    arc_map_vfs_list *l = ctx->list;
    /* Check if already present */
    if (l->count > 0 && strcmp(l->entries[l->count - 1].map_dir, dir_buf) == 0) {
        return 0;
    }
    for (size_t i = 0; i < l->count; i++) {
        if (strcmp(l->entries[i].map_dir, dir_buf) == 0) {
            return 0;
        }
    }

    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 16;
        arc_map_vfs_entry *ne = (arc_map_vfs_entry *)realloc(l->entries, ncap * sizeof *ne);
        if (!ne) {
            ctx->failed = 1;
            return 1;
        }
        l->entries = ne;
        l->cap = ncap;
    }

    size_t slen = strlen(dir_buf) + 1;
    char *dup = (char *)malloc(slen);
    if (!dup) {
        ctx->failed = 1;
        return 1;
    }
    memcpy(dup, dir_buf, slen);
    l->entries[l->count++].map_dir = dup;
    return 0;
}

int arc_map_vfs_list_maps(arc_vfs *v, arc_map_vfs_list *out)
{
    if (!v || !out) { return -1; }
    memset(out, 0, sizeof *out);

    map_enum_ctx ctx;
    ctx.list = out;
    ctx.failed = 0;

    if (arc_vfs_enumerate(v, NULL, cb_vfs_collect_maps, &ctx) != 0 || ctx.failed) {
        arc_map_vfs_list_free(out);
        return -1;
    }

    if (out->count > 1) {
        qsort(out->entries, out->count, sizeof(arc_map_vfs_entry), cmp_vfs_entries);
    }
    return 0;
}

void arc_map_vfs_list_free(arc_map_vfs_list *list)
{
    if (!list) { return; }
    for (size_t i = 0; i < list->count; i++) {
        free(list->entries[i].map_dir);
    }
    free(list->entries);
    memset(list, 0, sizeof *list);
}

int arc_real_map_vfs_scene_open(arc_real_map_vfs_scene *s,
                                arc_vfs *v,
                                const char *map_dir,
                                int surf_w,
                                int surf_h,
                                int has_center,
                                int center_tx,
                                int center_ty,
                                int include_objects)
{
    return arc_real_map_vfs_scene_open_ex(s, v, map_dir, surf_w, surf_h,
                                          has_center, center_tx, center_ty,
                                          include_objects, NULL);
}

int arc_real_map_vfs_scene_open_ex(arc_real_map_vfs_scene *s,
                                   arc_vfs *v,
                                   const char *map_dir,
                                   int surf_w,
                                   int surf_h,
                                   int has_center,
                                   int center_tx,
                                   int center_ty,
                                   int include_objects,
                                   const arc_map_source *override_src)
{
    if (!s || !v || !map_dir || surf_w <= 0 || surf_h <= 0) {
        return -1;
    }
    memset(s, 0, sizeof *s);

    if (override_src) {
        if (!override_src->read) { return -1; }
        s->src = *override_src;
        s->src_borrowed = 1;
    } else {
        s->src = arc_map_source_vfs(v);
        s->src_borrowed = 0;
    }
    if (!s->src.read) {
        return -1;
    }

    s->loader = arc_map_loader_new(s->src, 32 * 1024 * 1024);
    if (!s->loader) {
        if (!s->src_borrowed) { arc_map_source_vfs_free(&s->src); }
        return -1;
    }

    if (arc_map_loader_open(s->loader, map_dir) != 0) {
        arc_map_loader_free(s->loader);
        if (!s->src_borrowed) { arc_map_source_vfs_free(&s->src); }
        memset(s, 0, sizeof *s);
        return -1;
    }

    s->map_w = arc_map_loader_width(s->loader);
    s->map_h = arc_map_loader_height(s->loader);
    if (s->map_w == 0 || s->map_h == 0) {
        arc_map_loader_free(s->loader);
        if (!s->src_borrowed) { arc_map_source_vfs_free(&s->src); }
        memset(s, 0, sizeof *s);
        return -1;
    }

    int ctx = has_center ? center_tx : -1;
    int cty = has_center ? center_ty : -1;

    s->artres = arc_artres_new(s->src, 64 * 1024 * 1024, 0);
    if (!s->artres) {
        arc_map_loader_free(s->loader);
        if (!s->src_borrowed) { arc_map_source_vfs_free(&s->src); }
        memset(s, 0, sizeof *s);
        return -1;
    }

    if (arc_real_map_scene_init_ex(&s->rms, s->loader, s->src, s->artres,
                                   surf_w, surf_h, ctx, cty, include_objects) != 0) {
        arc_artres_free(s->artres);
        arc_map_loader_free(s->loader);
        if (!s->src_borrowed) { arc_map_source_vfs_free(&s->src); }
        memset(s, 0, sizeof *s);
        return -1;
    }

    return 0;
}

typedef struct {
    const char *prefix;
    size_t      prefix_len;
    char      **paths;
    size_t      count;
    size_t      cap;
    int         failed;
} mob_enum_ctx;

static int cmp_mob_paths(const void *a, const void *b)
{
    const char * const *sa = (const char * const *)a;
    const char * const *sb = (const char * const *)b;
    return strcmp(*sa, *sb);
}

static int ends_with_mob_ci(const char *s)
{
    if (!s) { return 0; }
    size_t len = strlen(s);
    if (len < 4) { return 0; }
    const char *p = s + len - 4;
    return p[0] == '.' &&
           tolower((unsigned char)p[1]) == 'm' &&
           tolower((unsigned char)p[2]) == 'o' &&
           tolower((unsigned char)p[3]) == 'b';
}

static int cb_collect_map_mobs(const char *path, void *user)
{
    mob_enum_ctx *ctx = (mob_enum_ctx *)user;
    if (!path || !ctx) { return 0; }
    for (size_t i = 0; i < ctx->prefix_len; i++) {
        if (tolower((unsigned char)path[i]) != tolower((unsigned char)ctx->prefix[i])) {
            return 0;
        }
    }
    if (path[ctx->prefix_len] != '\\' && path[ctx->prefix_len] != '/') {
        return 0;
    }
    if (!ends_with_mob_ci(path)) {
        return 0;
    }
    if (ctx->count == ctx->cap) {
        size_t ncap = ctx->cap ? ctx->cap * 2 : 64;
        char **np = (char **)realloc(ctx->paths, ncap * sizeof *np);
        if (!np) {
            ctx->failed = 1;
            return 1;
        }
        ctx->paths = np;
        ctx->cap = ncap;
    }
    size_t slen = strlen(path) + 1;
    char *dup = (char *)malloc(slen);
    if (!dup) {
        ctx->failed = 1;
        return 1;
    }
    memcpy(dup, path, slen);
    ctx->paths[ctx->count++] = dup;
    return 0;
}

static int extract_inline_location(const arc_obj *obj, int32_t *tx_out, int32_t *ty_out)
{
    if (!obj) { return 0; }
    for (size_t i = 0; i < obj->prop_count; i++) {
        const arc_pro_prop *p = &obj->props[i];
        if (p->bit == 1u && p->type == ARC_PRO_WT_INT64 && p->present) {
            uint64_t u = (uint64_t)p->v.i64;
            *tx_out = (int32_t)(uint32_t)(u & 0xFFFFFFFFu);
            *ty_out = (int32_t)(uint32_t)(u >> 32);
            return 1;
        }
    }
    return 0;
}

int32_t arc_map_extract_dialog_script_id(arc_proto_registry *protos,
                                         const arc_obj *obj,
                                         const uint8_t *base,
                                         size_t base_len)
{
    arc_resolved_field rf;
    memset(&rf, 0, sizeof rf);
    if (arc_proto_resolve_field(protos, obj, base, base_len, 31u, &rf) != ARC_FMT_OK) {
        return 0;
    }
    if ((rf.source != ARC_FIELD_INLINE && rf.source != ARC_FIELD_INHERITED) ||
        !rf.prop.present ||
        rf.prop.type != ARC_PRO_WT_SCRIPT_ARRAY ||
        rf.prop.v.arr.size != 12 ||
        rf.prop.v.arr.count <= 0 ||
        !rf.base ||
        rf.prop.off > rf.base_len ||
        rf.prop.len > rf.base_len - rf.prop.off ||
        rf.prop.len < 13 ||
        (size_t)rf.prop.v.arr.count > (rf.prop.len - 13) / 12) {
        return 0;
    }
    int32_t count = rf.prop.v.arr.count;
    int32_t words = rf.prop.v.arr.bitset_words;
    size_t data_bytes = (size_t)count * 12u;
    if (words > 0 && 13u + data_bytes + 4u + (size_t)words * 4u <= rf.prop.len) {
        const uint8_t *bset = rf.base + rf.prop.off + 13u + data_bytes + 4u;
        int32_t elem_idx = 0;
        for (int32_t w = 0; w < words && elem_idx < count; w++) {
            uint32_t bits = arc_rd_u32(bset + (size_t)w * 4u);
            for (int b = 0; b < 32 && elem_idx < count; b++) {
                if ((bits & (1u << b)) != 0u) {
                    int slot = w * 32 + b;
                    const uint8_t *elem = rf.base + rf.prop.off + 13u + (size_t)elem_idx * 12u;
                    int32_t script_id = arc_rd_i32(elem + 8);
                    if (slot == 9 && script_id > 0) {
                        return script_id;
                    }
                    elem_idx++;
                }
            }
        }
    }
    int32_t first_nz = 0;
    for (int32_t j = 0; j < count; j++) {
        const uint8_t *elem = rf.base + rf.prop.off + 13 + (size_t)j * 12;
        int32_t script_id = arc_rd_i32(elem + 8);
        if (script_id > 0) {
            if (j == 9) { /* SAP 9 = Dialog */
                return script_id;
            }
            if (first_nz == 0) {
                first_nz = script_id;
            }
        }
    }
    return first_nz;
}

static int32_t extract_name_id(arc_proto_registry *protos,
                               const arc_obj *obj,
                               const uint8_t *base,
                               size_t base_len,
                               int32_t proto_num)
{
    (void)protos;
    (void)base;
    (void)base_len;
    if (obj) {
        /* Check inline INT32 overrides in the gamedesc.mes custom description range (30000..39999) */
        for (size_t i = 0; i < obj->prop_count; i++) {
            const arc_pro_prop *p = &obj->props[i];
            if (p->type == ARC_PRO_WT_INT32 && p->v.i32 >= 30000 && p->v.i32 < 40000 &&
                p->v.i32 != 32000) {
                return p->v.i32;
            }
        }
    }
    if (proto_num > 20) {
        return proto_num - 20;
    }
    return 0;
}

int arc_real_map_vfs_scene_load_mobs(arc_real_map_vfs_scene *s,
                                     arc_vfs *v,
                                     const char *map_dir)
{
    if (!s || !v || !map_dir || !s->loader) { return -1; }

    free(s->mob_objs);
    free(s->mob_meta);
    s->mob_objs = NULL;
    s->mob_meta = NULL;
    s->mob_count = 0;
    s->rms.adapter.mob_objs = NULL;
    s->rms.adapter.mob_count = 0;

    mob_enum_ctx mctx;
    memset(&mctx, 0, sizeof mctx);
    mctx.prefix = map_dir;
    mctx.prefix_len = strlen(map_dir);

    if (arc_vfs_enumerate(v, "*.mob", cb_collect_map_mobs, &mctx) != 0 || mctx.failed) {
        for (size_t i = 0; i < mctx.count; i++) { free(mctx.paths[i]); }
        free(mctx.paths);
        return -1;
    }

    if (mctx.count == 0) {
        free(mctx.paths);
        return 0;
    }

    if (mctx.count > 1) {
        qsort(mctx.paths, mctx.count, sizeof(char *), cmp_mob_paths);
    }

    s->mob_objs = (arc_scene_obj *)calloc(mctx.count, sizeof(arc_scene_obj));
    s->mob_meta = (arc_map_mob_meta *)calloc(mctx.count, sizeof(arc_map_mob_meta));
    if (!s->mob_objs || !s->mob_meta) {
        free(s->mob_objs);
        free(s->mob_meta);
        s->mob_objs = NULL;
        s->mob_meta = NULL;
        for (size_t i = 0; i < mctx.count; i++) { free(mctx.paths[i]); }
        free(mctx.paths);
        return -1;
    }

    arc_proto_registry *protos = arc_map_loader_protos(s->loader);
    int is_world_map = (s->map_w > 4096 || s->map_h > 4096);
    int32_t cx = (int32_t)s->rms.center_tx;
    int32_t cy = (int32_t)s->rms.center_ty;

    for (size_t i = 0; i < mctx.count; i++) {
        size_t len = 0;
        void *raw = arc_vfs_read(v, mctx.paths[i], &len, NULL, 0);
        free(mctx.paths[i]);
        mctx.paths[i] = NULL;
        if (!raw) { continue; }

        arc_mob *mob = NULL;
        if (arc_mob_parse((const uint8_t *)raw, len, NULL, NULL, &mob) != ARC_FMT_OK || !mob) {
            if (mob) { arc_mob_free(mob); }
            free(raw);
            continue;
        }

        const arc_obj *mobj = arc_mob_object(mob);
        int32_t in_tx = 0, in_ty = 0;
        if (is_world_map && extract_inline_location(mobj, &in_tx, &in_ty)) {
            int32_t dx = in_tx - cx;
            int32_t dy = in_ty - cy;
            if (dx < -1024 || dx > 1024 || dy < -1024 || dy > 1024) {
                arc_mob_free(mob);
                free(raw);
                continue;
            }
        }

        size_t mob_base_len = 0;
        const uint8_t *mob_base = arc_mob_bytes(mob, &mob_base_len);
        arc_map_obj_fields fields;
        if (arc_map_resolve_obj_fields(protos, mobj, mob_base, mob_base_len, &fields) != 0 ||
            !fields.location_present ||
            !fields.aid_resolved ||
            fields.aid == 0 ||
            fields.is_not_drawn) {
            arc_mob_free(mob);
            free(raw);
            continue;
        }

        size_t idx = s->mob_count++;
        arc_scene_obj *so = &s->mob_objs[idx];
        so->tx            = fields.tile_x;
        so->ty            = fields.tile_y;
        so->offset_x      = fields.offset_x;
        so->offset_y      = fields.offset_y;
        so->art_id        = fields.aid;
        so->object_type   = fields.object_type;
        so->object_flags  = fields.object_flags |
                            (((fields.blit_flags & 0x10u) != 0u) ? ARC_SCENE_OBJ_FLAG_BLEND_ADD : 0u);
        so->scenery_flags = fields.scenery_flags;
        so->arrival_order = (uint32_t)idx;

        arc_map_mob_meta *mm = &s->mob_meta[idx];
        mm->object_id = mobj->object_id;
        mm->has_object_id = (uint8_t)oid_is_nonnull(&mobj->object_id);
        mm->tx               = fields.tile_x;
        mm->ty               = fields.tile_y;
        mm->art_id           = fields.aid;
        mm->object_type      = fields.object_type;
        mm->object_flags     = fields.object_flags;
        mm->proto_num        = 0;
        (void)arc_pro_objectid_proto_number(&mobj->proto_id, &mm->proto_num);
        mm->dialog_script_id = arc_map_extract_dialog_script_id(protos, mobj, mob_base, mob_base_len);
        mm->name_id          = extract_name_id(protos, mobj, mob_base, mob_base_len, mm->proto_num);
        arc_map_gameplay_fields gp;
        if (arc_map_resolve_gameplay_fields(protos, mobj, mob_base, mob_base_len, &gp) == ARC_FMT_OK) {
            mm->inven_source      = gp.inven_source;
            mm->retail_price_mult = gp.retail_price_mult;
            mm->lock_flags        = (gp.object_type == ARC_OBJ_TYPE_PORTAL) ? gp.portal_flags : gp.container_flags;
            mm->lock_difficulty   = gp.lock_difficulty;
            mm->key_id            = gp.key_id;
            mm->reaction_base     = gp.reaction_base;
        } else {
            mm->inven_source      = 0;
            mm->retail_price_mult = 100;
            mm->lock_flags        = 0;
            mm->lock_difficulty   = 0;
            mm->key_id            = 0;
            mm->reaction_base     = 0;
        }
        if (mm->dialog_script_id == 1382) {
            mm->name_id = 30105; /* Preston Radcliffe in gamedesc.mes */
        } else if (mm->dialog_script_id == 1324) {
            mm->name_id = 31073; /* Virgil in gamedesc.mes */
        }

        arc_mob_free(mob);
        free(raw);
    }

    free(mctx.paths);
    s->rms.adapter.mob_objs  = s->mob_objs;
    s->rms.adapter.mob_count = s->mob_count;
    return 0;
}

int arc_real_map_vfs_scene_spawn_mob(arc_real_map_vfs_scene *s,
                                     uint32_t art_id,
                                     int32_t tx, int32_t ty,
                                     uint32_t object_type,
                                     uint32_t object_flags,
                                     int32_t proto_num)
{
    if (!s || art_id == 0u) { return -1; }   /* non-drawable: fail closed */

    /* Commit each grown array immediately: if the second realloc fails after
     * the first moved the block, the adapter must never dangle at the freed
     * old address (gate P1). count stays untouched -> state stays consistent. */
    arc_scene_obj *so = (arc_scene_obj *)realloc(
        s->mob_objs, (s->mob_count + 1) * sizeof(arc_scene_obj));
    if (!so) { return -1; }
    s->mob_objs = so;
    s->rms.adapter.mob_objs = s->mob_objs;

    arc_map_mob_meta *mm = (arc_map_mob_meta *)realloc(
        s->mob_meta, (s->mob_count + 1) * sizeof(arc_map_mob_meta));
    if (!mm) { return -1; }                 /* objs capacity is spare, count unchanged */
    s->mob_meta = mm;

    size_t idx = s->mob_count;
    memset(&s->mob_objs[idx], 0, sizeof s->mob_objs[idx]);
    memset(&s->mob_meta[idx], 0, sizeof s->mob_meta[idx]);

    arc_scene_obj *o = &s->mob_objs[idx];
    o->tx            = tx;
    o->ty            = ty;
    o->art_id        = art_id;
    o->object_type   = object_type;
    o->object_flags  = object_flags;
    o->arrival_order = (uint32_t)idx;

    arc_map_mob_meta *m = &s->mob_meta[idx];
    m->tx               = tx;
    m->ty               = ty;
    m->art_id           = art_id;
    m->object_type      = object_type;
    m->object_flags     = object_flags;
    m->proto_num        = proto_num;
    m->retail_price_mult = 100;

    s->mob_count++;
    s->rms.adapter.mob_objs  = s->mob_objs;
    s->rms.adapter.mob_count = s->mob_count;
    return (int)idx;
}

void arc_real_map_vfs_scene_close(arc_real_map_vfs_scene *s)
{
    if (!s) { return; }
    arc_real_map_scene_destroy(&s->rms);
    free(s->mob_objs);
    free(s->mob_meta);
    s->mob_objs = NULL;
    s->mob_meta = NULL;
    s->mob_count = 0;
    if (s->artres) {
        arc_artres_free(s->artres);
        s->artres = NULL;
    }
    if (s->loader) {
        arc_map_loader_free(s->loader);
        s->loader = NULL;
    }
    if (!s->src_borrowed) { arc_map_source_vfs_free(&s->src); }
    memset(s, 0, sizeof *s);
}
