/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Game object field resolution and flag constants (B-100, D-115).
 * See objfield.h. */
#include "map/objfield.h"

#include <string.h>

#include "fmt/fmt.h"
#include "fmt/pro.h"
#include "fmt/rdle.h"

static int resolve_i32(arc_proto_registry *r,
                       const arc_obj *obj,
                       const uint8_t *obj_base,
                       size_t obj_len,
                       uint32_t bit,
                       uint32_t *val_out)
{
    if (r) {
        arc_resolved_field rf;
        int rc = arc_proto_resolve_field(r, obj, obj_base, obj_len, bit, &rf);
        if (rc == ARC_FMT_OK) {
            if (rf.source == ARC_FIELD_ABSENT || rf.source == ARC_FIELD_PROTO_MISSING) {
                return 0;
            }
            if (rf.prop.type == ARC_PRO_WT_INT32 &&
                (rf.source == ARC_FIELD_INHERITED || rf.prop.present)) {
                *val_out = (uint32_t)rf.prop.v.i32;
                return 1;
            }
            return 0;
        }
        if (rc == ARC_FMT_ENOENT && rf.source == ARC_FIELD_PROTO_MISSING) {
            return 0;
        }
        return rc;
    }

    /* Fallback if no registry: inspect inline properties directly */
    for (size_t i = 0; i < obj->prop_count; i++) {
        const arc_pro_prop *p = &obj->props[i];
        if (p->bit == bit && p->type == ARC_PRO_WT_INT32 &&
            (obj->is_prototype || p->present)) {
            *val_out = (uint32_t)p->v.i32;
            return 1;
        }
    }
    return 0;
}

static int resolve_i64(arc_proto_registry *r,
                       const arc_obj *obj,
                       const uint8_t *obj_base,
                       size_t obj_len,
                       uint32_t bit,
                       int64_t *val_out)
{
    if (r) {
        arc_resolved_field rf;
        int rc = arc_proto_resolve_field(r, obj, obj_base, obj_len, bit, &rf);
        if (rc == ARC_FMT_OK) {
            if (rf.source == ARC_FIELD_ABSENT || rf.source == ARC_FIELD_PROTO_MISSING) {
                return 0;
            }
            if (rf.prop.type == ARC_PRO_WT_INT64 && rf.prop.present) {
                *val_out = rf.prop.v.i64;
                return 1;
            }
            return 0;
        }
        if (rc == ARC_FMT_ENOENT && rf.source == ARC_FIELD_PROTO_MISSING) {
            return 0;
        }
        return rc;
    }

    /* Fallback if no registry: inspect inline properties directly */
    for (size_t i = 0; i < obj->prop_count; i++) {
        const arc_pro_prop *p = &obj->props[i];
        if (p->bit == bit && p->type == ARC_PRO_WT_INT64 && p->present) {
            *val_out = p->v.i64;
            return 1;
        }
    }
    return 0;
}

int arc_map_resolve_obj_fields(arc_proto_registry *r,
                               const arc_obj *obj,
                               const uint8_t *obj_base,
                               size_t obj_len,
                               arc_map_obj_fields *out)
{
    if (!obj || !out) {
        return ARC_FMT_EINVAL;
    }

    memset(out, 0, sizeof *out);
    out->object_type = obj->object_type;

    /* 1. CurrentAid (bit 0), fallback to Aid (bit 23) if CurrentAid is absent or 0 */
    uint32_t current_aid = 0;
    int has_caid = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_CURRENT_AID, &current_aid);
    if (has_caid < 0) { return has_caid; }
    if (has_caid > 0 && current_aid != 0) {
        out->aid = current_aid;
        out->aid_resolved = 1;
    } else {
        uint32_t fallback_aid = 0;
        int has_faid = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_AID, &fallback_aid);
        if (has_faid < 0) { return has_faid; }
        if (has_faid > 0 && fallback_aid != 0) {
            out->aid = fallback_aid;
            out->aid_resolved = 1;
        } else if (has_caid > 0) {
            out->aid = 0;
            out->aid_resolved = 1;
        }
    }

    /* 2. Location (bit 1, 8-byte presence-prefixed INT64) */
    int64_t loc = 0;
    int has_loc = resolve_i64(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_LOCATION, &loc);
    if (has_loc < 0) { return has_loc; }
    if (has_loc > 0) {
        uint64_t u = (uint64_t)loc;
        out->tile_x = (int32_t)(uint32_t)(u & 0xFFFFFFFFu);
        out->tile_y = (int32_t)(uint32_t)(u >> 32);
        out->location_present = 1;
    }

    /* 3. OffsetX (bit 2) */
    uint32_t ox = 0;
    int has_ox = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_OFFSET_X, &ox);
    if (has_ox < 0) { return has_ox; }
    if (has_ox > 0) {
        out->offset_x = (int32_t)ox;
    }

    /* 4. OffsetY (bit 3) */
    uint32_t oy = 0;
    int has_oy = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_OFFSET_Y, &oy);
    if (has_oy < 0) { return has_oy; }
    if (has_oy > 0) {
        out->offset_y = (int32_t)oy;
    }

    /* 5. BlitFlags (bit 8) */
    uint32_t bf = 0;
    int has_bf = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_BLIT_FLAGS, &bf);
    if (has_bf < 0) { return has_bf; }
    if (has_bf > 0) {
        out->blit_flags = bf;
    }

    /* 6. ObjectFlags (bit 18) */
    uint32_t of = 0;
    int has_of = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_OBJECT_FLAGS, &of);
    if (has_of < 0) { return has_of; }
    if (has_of > 0) {
        out->object_flags = of;
    }

    /* 7. SceneryFlags (bit 64) for Scenery objects */
    if (obj->object_type == ARC_OBJ_TYPE_SCENERY) {
        uint32_t sf = 0;
        int has_sf = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_SCENERY_FLAGS, &sf);
        if (has_sf < 0) { return has_sf; }
        if (has_sf > 0) {
            out->scenery_flags = sf;
        }
    }

    /* 8. Visibility check */
    out->is_not_drawn = ((out->object_flags & ARC_OBJ_FLAGS_NOT_DRAWN) != 0);

    return ARC_FMT_OK;
}

static int resolve_sar_i32_n(arc_proto_registry *r,
                             const arc_obj *obj,
                             const uint8_t *obj_base,
                             size_t obj_len,
                             uint32_t bit,
                             int32_t *out_vals,
                             size_t max_n)
{
    if (!out_vals || max_n == 0) { return 0; }
    const arc_pro_prop *prop = NULL;
    const uint8_t *base = obj_base;
    size_t base_len = obj_len;
    arc_resolved_field rf;
    memset(&rf, 0, sizeof rf);

    if (r) {
        int rc = arc_proto_resolve_field(r, obj, obj_base, obj_len, bit, &rf);
        if (rc == ARC_FMT_OK) {
            if (rf.source == ARC_FIELD_ABSENT || rf.source == ARC_FIELD_PROTO_MISSING) {
                return 0;
            }
            prop = &rf.prop;
            base = rf.base;
            base_len = rf.base_len;
        } else if (rc == ARC_FMT_ENOENT && rf.source == ARC_FIELD_PROTO_MISSING) {
            return 0;
        } else {
            return rc;
        }
    } else {
        for (size_t i = 0; i < obj->prop_count; i++) {
            if (obj->props[i].bit == bit) {
                prop = &obj->props[i];
                break;
            }
        }
    }

    if (!prop || !prop->present) { return 0; }
    if (prop->type != ARC_PRO_WT_INT32_ARRAY && prop->type != ARC_PRO_WT_UINT32_ARRAY) {
        return 0;
    }
    if (!base || prop->off > base_len || prop->len > base_len - prop->off || prop->len < 13) {
        return 0;
    }
    const uint8_t *pb = base + prop->off;
    if (pb[0] != 1u) { return 0; }
    int32_t elem_size = arc_rd_i32(pb + 1);
    int32_t count = arc_rd_i32(pb + 5);
    if (elem_size != 4 || count < 1 || prop->len < 17) { return 0; }
    size_t n = (size_t)count > max_n ? max_n : (size_t)count;
    size_t decoded = 0;
    for (size_t i = 0; i < n && (13u + (i + 1u) * 4u) <= prop->len; i++) {
        out_vals[i] = arc_rd_i32(pb + 13u + i * 4u);
        decoded++;
    }
    return (int)decoded;
}

static int resolve_sar_i32_pair(arc_proto_registry *r,
                                const arc_obj *obj,
                                const uint8_t *obj_base,
                                size_t obj_len,
                                uint32_t bit,
                                int32_t *v0_out,
                                int32_t *v1_out)
{
    int32_t vals[2] = { 0, 0 };
    int n = resolve_sar_i32_n(r, obj, obj_base, obj_len, bit, vals, 2);
    if (n <= 0) { return n; }
    if (v0_out) { *v0_out = vals[0]; }
    if (v1_out && n >= 2) { *v1_out = vals[1]; }
    return 1;
}

static int resolve_i32_signed(arc_proto_registry *r,
                              const arc_obj *obj,
                              const uint8_t *obj_base,
                              size_t obj_len,
                              uint32_t bit,
                              int32_t *out_val,
                              int *has_out)
{
    uint32_t raw = 0;
    int rc = resolve_i32(r, obj, obj_base, obj_len, bit, &raw);
    if (rc < 0) { return rc; }
    if (rc > 0) {
        if (out_val) { *out_val = (int32_t)raw; }
        if (has_out) { *has_out = 1; }
    }
    return ARC_FMT_OK;
}

int arc_map_resolve_gameplay_fields(arc_proto_registry *r,
                                    const arc_obj *obj,
                                    const uint8_t *obj_base,
                                    size_t obj_len,
                                    arc_map_gameplay_fields *out)
{
    if (!obj || !out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    out->retail_price_mult = 100;
    out->object_type = obj->object_type;   /* ARC-20: identity dispatch */

    int rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_DESCRIPTION, &out->description_id, NULL);
    if (rc != ARC_FMT_OK) { return rc; }
    rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                            ARC_OBJ_FIELD_HP_PTS, &out->hp_pts, NULL);
    if (rc != ARC_FMT_OK) { return rc; }

    if (obj->object_type == ARC_OBJ_TYPE_PORTAL) {
        uint32_t pf = 0;
        int has_pf = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_PORTAL_FLAGS, &pf);
        if (has_pf < 0) { return has_pf; }
        if (has_pf > 0) { out->portal_flags = pf; }
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_PORTAL_LOCK_DIFF, &out->lock_difficulty, NULL);
        if (rc != ARC_FMT_OK) { return rc; }
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_PORTAL_KEY_ID, &out->key_id, NULL);
        if (rc != ARC_FMT_OK) { return rc; }
    } else if (obj->object_type == ARC_OBJ_TYPE_CONTAINER) {
        uint32_t cf = 0;
        int has_cf = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_CONTAINER_FLAGS, &cf);
        if (has_cf < 0) { return has_cf; }
        if (has_cf > 0) { out->container_flags = cf; }
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_CONTAINER_LOCK_DIFF, &out->lock_difficulty, NULL);
        if (rc != ARC_FMT_OK) { return rc; }
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_CONTAINER_KEY_ID, &out->key_id, NULL);
        if (rc != ARC_FMT_OK) { return rc; }
        int has_inv = 0;
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_CONTAINER_INV_SOURCE, &out->inven_source, &has_inv);
        if (rc != ARC_FMT_OK) { return rc; }
        out->has_inven_source = has_inv ? 1u : 0u;
    } else if (obj->object_type >= ARC_OBJ_TYPE_WEAPON &&
               obj->object_type <= ARC_OBJ_TYPE_GENERIC) {
        uint32_t iflags = 0, iaid = 0;
        int has_if = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_ITEM_FLAGS, &iflags);
        if (has_if < 0) { return has_if; }
        if (has_if > 0) { out->item_flags = iflags; }
        int has_wt = 0, has_val = 0;
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_ITEM_WEIGHT, &out->item_weight, &has_wt);
        if (rc != ARC_FMT_OK) { return rc; }
        out->has_weight = has_wt ? 1u : 0u;
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_ITEM_WORTH, &out->item_worth, &has_val);
        if (rc != ARC_FMT_OK) { return rc; }
        out->has_worth = has_val ? 1u : 0u;
        int has_ia = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_ITEM_INV_AID, &iaid);
        if (has_ia < 0) { return has_ia; }
        if (has_ia > 0) { out->item_inv_aid = iaid; }
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_ITEM_MAGIC_TECH_APT, &out->item_aptitude, NULL);
        if (rc != ARC_FMT_OK) { return rc; }

        if (obj->object_type == ARC_OBJ_TYPE_WEAPON) {
            uint32_t wf = 0;
            int has_wf = resolve_i32(r, obj, obj_base, obj_len, ARC_OBJ_FIELD_WEAPON_FLAGS, &wf);
            if (has_wf < 0) { return has_wf; }
            if (has_wf > 0) { out->weapon_flags = wf; }
            int h0 = resolve_sar_i32_pair(r, obj, obj_base, obj_len,
                                          ARC_OBJ_FIELD_WEAPON_DMG_LOWER,
                                          &out->weapon_dmg_min, &out->weapon_fatigue_min);
            if (h0 < 0) { return h0; }
            int h1 = resolve_sar_i32_pair(r, obj, obj_base, obj_len,
                                          ARC_OBJ_FIELD_WEAPON_DMG_UPPER,
                                          &out->weapon_dmg_max, &out->weapon_fatigue_max);
            if (h1 < 0) { return h1; }
            int has_spd = 0;
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_WEAPON_SPEED_FACTOR, &out->weapon_speed, &has_spd);
            if (rc != ARC_FMT_OK) { return rc; }
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_WEAPON_RANGE, &out->weapon_range, NULL);
            if (rc != ARC_FMT_OK) { return rc; }
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_WEAPON_MIN_STR, &out->weapon_min_str, NULL);
            if (rc != ARC_FMT_OK) { return rc; }
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_WEAPON_AMMO_TYPE, &out->weapon_ammo_type, NULL);
            if (rc != ARC_FMT_OK) { return rc; }
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_WEAPON_AMMO_CONSUMPTION, &out->weapon_ammo_consumption, NULL);
            if (rc != ARC_FMT_OK) { return rc; }
            if (h0 > 0 || h1 > 0 || has_spd) { out->has_weapon_stats = 1u; }
        } else if (obj->object_type == ARC_OBJ_TYPE_AMMO) {
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_AMMO_QUANTITY, &out->ammo_quantity, NULL);
            if (rc != ARC_FMT_OK) { return rc; }
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_AMMO_TYPE, &out->ammo_type, NULL);
            if (rc != ARC_FMT_OK) { return rc; }
        } else if (obj->object_type == ARC_OBJ_TYPE_ARMOR) {
            int has_ac = 0;
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_ARMOR_AC_ADJ, &out->armor_ac_adj, &has_ac);
            if (rc != ARC_FMT_OK) { return rc; }
            int32_t res[5] = { 0 };
            int has_dr = resolve_sar_i32_n(r, obj, obj_base, obj_len,
                                           ARC_OBJ_FIELD_ARMOR_RESIST_BONUS, res, 5);
            if (has_dr < 0) { return has_dr; }
            out->armor_dr_adj = res[0];
            out->armor_fr_adj = res[1];
            out->armor_er_adj = res[2];
            out->armor_pr_adj = res[3];
            out->armor_mr_adj = res[4];
            if (has_ac || has_dr > 0) { out->has_armor_stats = 1u; }
        } else if (obj->object_type == ARC_OBJ_TYPE_KEY) {
            rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                    ARC_OBJ_FIELD_KEY_ID, &out->key_id, NULL);
            if (rc != ARC_FMT_OK) { return rc; }
        }
    } else if (obj->object_type == ARC_OBJ_TYPE_NPC) {
        int has_inv = 0;
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_NPC_INV_SOURCE, &out->inven_source, &has_inv);
        if (rc != ARC_FMT_OK) { return rc; }
        out->has_inven_source = has_inv ? 1u : 0u;
        int32_t mult = 100;
        int has_mult = 0;
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_NPC_RETAIL_PRICE_MULT, &mult, &has_mult);
        if (rc != ARC_FMT_OK) { return rc; }
        if (has_mult && mult > 0) { out->retail_price_mult = mult; }
        rc = resolve_i32_signed(r, obj, obj_base, obj_len,
                                ARC_OBJ_FIELD_NPC_REACTION_BASE, &out->reaction_base, NULL);
        if (rc != ARC_FMT_OK) { return rc; }
    }

    return ARC_FMT_OK;
}

int arc_map_resolve_pro_gameplay(arc_proto_registry *r,
                                 int32_t proto_num,
                                 arc_map_gameplay_fields *out)
{
    if (!r || !out) { return ARC_FMT_EINVAL; }
    const arc_pro *pro = NULL;
    int rc = arc_proto_registry_get(r, proto_num, &pro);
    if (rc != ARC_FMT_OK || !pro) { return rc; }
    size_t blen = 0;
    const uint8_t *base = arc_pro_bytes(pro, &blen);
    return arc_map_resolve_gameplay_fields(NULL, arc_pro_obj(pro), base, blen, out);
}

/* ---- ARC-20 (audit #3/#7): combat/item semantics from resolved fields ---- */

arc_map_use_kind arc_map_use_kind_from_fields(const arc_map_gameplay_fields *gf)
{
    if (!gf) { return ARC_MAP_USE_READY; }
    switch (gf->object_type) {
        case ARC_OBJ_TYPE_WEAPON:  return ARC_MAP_USE_WEAPON;
        case ARC_OBJ_TYPE_ARMOR:   return ARC_MAP_USE_ARMOR;
        case ARC_OBJ_TYPE_FOOD:    return ARC_MAP_USE_CONSUMABLE;
        case ARC_OBJ_TYPE_SCROLL:
        case ARC_OBJ_TYPE_WRITTEN: return ARC_MAP_USE_READABLE;
        default:                   return ARC_MAP_USE_READY;
    }
}

int32_t arc_map_clamp_hp_field(const arc_map_gameplay_fields *gf,
                               int32_t lo, int32_t hi, int32_t dflt)
{
    if (gf && gf->hp_pts > 0) {
        if (gf->hp_pts < lo) { return lo; }
        if (gf->hp_pts > hi) { return hi; }
        return gf->hp_pts;
    }
    return dflt;
}

/* Saturation bound: a .pro range beyond this is hostile/garbage data, not
 * a weapon (keeps every int32 addition downstream overflow-free). */
#define ARC_MAP_WEAPON_DMG_SAT 9999

int32_t arc_map_weapon_mid_damage(const arc_map_gameplay_fields *gf)
{
    if (!gf || !gf->has_weapon_stats) { return 0; }
    int64_t lo = gf->weapon_dmg_min > 0 ? gf->weapon_dmg_min : 0;
    int64_t hi = gf->weapon_dmg_max > lo ? gf->weapon_dmg_max : lo;
    int64_t mid = (lo + hi) / 2;   /* int64: int32 inputs cannot overflow */
    if (mid > ARC_MAP_WEAPON_DMG_SAT) { mid = ARC_MAP_WEAPON_DMG_SAT; }
    return (int32_t)mid;
}
