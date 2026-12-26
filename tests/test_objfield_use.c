/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-20 (audit #3/#7): combat/item semantics derived from REAL resolved
 * .pro gameplay fields — pure derivations only, synthetic field structs,
 * zero game data (LEGAL §3).
 *
 *   t1  use-kind dispatch is driven by object_type identity (weapon/armor/
 *       food/scroll/written/generic + NULL fail-closed to READY)
 *   t2  bit-26 HP clamping: absent/negative -> default, in-range passthrough,
 *       lo/hi saturation (int8 persistent pool bound 1..127)
 *   t3  weapon mid damage from the REAL bits 100/101 range: no stats -> 0,
 *       (2,6)->4, max<min collapse, negative min treated as 0
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "fmt/fmt.h"
#include "map/objfield.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; \
} } while (0)

static arc_map_gameplay_fields mk(uint32_t type)
{
    arc_map_gameplay_fields gf;
    memset(&gf, 0, sizeof gf);
    gf.object_type = type;
    return gf;
}

int main(void)
{
    /* ---- t1: identity-driven use-kind dispatch ---- */
    EXPECT(arc_map_use_kind_from_fields(NULL) == ARC_MAP_USE_READY);
    {
        arc_map_gameplay_fields gf = mk(ARC_OBJ_TYPE_WEAPON);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_WEAPON);
        gf = mk(ARC_OBJ_TYPE_ARMOR);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_ARMOR);
        gf = mk(ARC_OBJ_TYPE_FOOD);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_CONSUMABLE);
        gf = mk(ARC_OBJ_TYPE_SCROLL);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_READABLE);
        gf = mk(ARC_OBJ_TYPE_WRITTEN);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_READABLE);
        /* everything a weapon is NOT: neutral, name flavours irrelevant */
        gf = mk(ARC_OBJ_TYPE_AMMO);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_READY);
        gf = mk(ARC_OBJ_TYPE_KEY);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_READY);
        gf = mk(ARC_OBJ_TYPE_GENERIC);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_READY);
        gf = mk(ARC_OBJ_TYPE_NPC);
        EXPECT(arc_map_use_kind_from_fields(&gf) == ARC_MAP_USE_READY);
    }

    /* ---- t2: bit-26 HP clamping (persistent int8 mob pool: 1..127) ---- */
    {
        arc_map_gameplay_fields gf = mk(ARC_OBJ_TYPE_NPC);
        EXPECT(arc_map_clamp_hp_field(&gf, 1, 127, 18) == 18);  /* absent   */
        gf.hp_pts = -5;
        EXPECT(arc_map_clamp_hp_field(&gf, 1, 127, 18) == 18);  /* invalid  */
        gf.hp_pts = 1;
        EXPECT(arc_map_clamp_hp_field(&gf, 1, 127, 18) == 1);   /* lo edge  */
        gf.hp_pts = 40;
        EXPECT(arc_map_clamp_hp_field(&gf, 1, 127, 18) == 40);  /* real val */
        gf.hp_pts = 127;
        EXPECT(arc_map_clamp_hp_field(&gf, 1, 127, 18) == 127); /* hi edge  */
        gf.hp_pts = 300;
        EXPECT(arc_map_clamp_hp_field(&gf, 1, 127, 18) == 127); /* saturate */
        EXPECT(arc_map_clamp_hp_field(NULL, 1, 127, 24) == 24); /* NULL gf  */
    }

    /* ---- t3: real weapon range -> mid damage ---- */
    {
        arc_map_gameplay_fields gf = mk(ARC_OBJ_TYPE_WEAPON);
        EXPECT(arc_map_weapon_mid_damage(&gf) == 0);            /* no stats */
        gf.has_weapon_stats = 1u;
        gf.weapon_dmg_min = 2; gf.weapon_dmg_max = 6;
        EXPECT(arc_map_weapon_mid_damage(&gf) == 4);
        gf.weapon_dmg_min = 4; gf.weapon_dmg_max = 12;
        EXPECT(arc_map_weapon_mid_damage(&gf) == 8);
        gf.weapon_dmg_min = 5; gf.weapon_dmg_max = 14;
        EXPECT(arc_map_weapon_mid_damage(&gf) == 9);
        gf.weapon_dmg_min = 7; gf.weapon_dmg_max = 3;           /* collapse */
        EXPECT(arc_map_weapon_mid_damage(&gf) == 7);
        gf.weapon_dmg_min = -4; gf.weapon_dmg_max = 6;          /* neg min  */
        EXPECT(arc_map_weapon_mid_damage(&gf) == 3);
        gf.has_weapon_stats = 0u;                               /* flag off */
        EXPECT(arc_map_weapon_mid_damage(&gf) == 0);
        EXPECT(arc_map_weapon_mid_damage(NULL) == 0);
        gf.has_weapon_stats = 1u;                     /* hostile data: sat */
        gf.weapon_dmg_min = INT32_MAX; gf.weapon_dmg_max = INT32_MAX;
        EXPECT(arc_map_weapon_mid_damage(&gf) == 9999);
        gf.weapon_dmg_min = INT32_MIN; gf.weapon_dmg_max = 5;
        EXPECT(arc_map_weapon_mid_damage(&gf) == 2);   /* neg min -> 0 base */
    }

    /* ---- t4: weapon flags/ammo consumption and ammo qty/type resolution ---- */
    {
        arc_obj wobj;
        memset(&wobj, 0, sizeof wobj);
        wobj.object_type = ARC_OBJ_TYPE_WEAPON;
        wobj.prop_count = 3;
        wobj.props[0] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_WEAPON_FLAGS, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 0x20 };
        wobj.props[1] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_WEAPON_RANGE, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 15 };
        wobj.props[2] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_WEAPON_AMMO_CONSUMPTION, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 2 };
        arc_map_gameplay_fields wgf;
        EXPECT(arc_map_resolve_gameplay_fields(NULL, &wobj, NULL, 0, &wgf) == ARC_FMT_OK);
        EXPECT(wgf.weapon_flags == 0x20u);
        EXPECT(wgf.weapon_range == 15);
        EXPECT(wgf.weapon_ammo_consumption == 2);

        arc_obj aobj;
        memset(&aobj, 0, sizeof aobj);
        aobj.object_type = ARC_OBJ_TYPE_AMMO;
        aobj.prop_count = 2;
        aobj.props[0] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_AMMO_QUANTITY, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 20 };
        aobj.props[1] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_AMMO_TYPE, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 2 };
        arc_map_gameplay_fields agf;
        EXPECT(arc_map_resolve_gameplay_fields(NULL, &aobj, NULL, 0, &agf) == ARC_FMT_OK);
        EXPECT(agf.ammo_quantity == 20);
        EXPECT(agf.ammo_type == 2);
    }

    /* ---- t5: armor resist bonus SAR, portal, container, and key fields ---- */
    {
        uint8_t sar_buf[33] = {
            1u,                     /* [0] version = 1 */
            4u, 0u, 0u, 0u,         /* [1..4] elem_size = 4 (LE i32) */
            5u, 0u, 0u, 0u,         /* [5..8] count = 5 (LE i32) */
            0u, 0u, 0u, 0u,         /* [9..12] pad */
            15u, 0u, 0u, 0u,        /* [13..16] dr = 15 */
            25u, 0u, 0u, 0u,        /* [17..20] fr = 25 */
            30u, 0u, 0u, 0u,        /* [21..24] er = 30 */
            40u, 0u, 0u, 0u,        /* [25..28] pr = 40 */
            20u, 0u, 0u, 0u         /* [29..32] mr = 20 */
        };
        arc_obj arm_obj;
        memset(&arm_obj, 0, sizeof arm_obj);
        arm_obj.object_type = ARC_OBJ_TYPE_ARMOR;
        arm_obj.prop_count = 1;
        arm_obj.props[0] = (arc_pro_prop){
            .bit = ARC_OBJ_FIELD_ARMOR_RESIST_BONUS,
            .type = ARC_PRO_WT_INT32_ARRAY,
            .present = 1,
            .off = 0,
            .len = sizeof(sar_buf)
        };
        arc_map_gameplay_fields arm_gf;
        EXPECT(arc_map_resolve_gameplay_fields(NULL, &arm_obj, sar_buf, sizeof(sar_buf), &arm_gf) == ARC_FMT_OK);
        EXPECT(arm_gf.has_armor_stats == 1u);
        EXPECT(arm_gf.armor_dr_adj == 15);
        EXPECT(arm_gf.armor_fr_adj == 25);
        EXPECT(arm_gf.armor_er_adj == 30);
        EXPECT(arm_gf.armor_pr_adj == 40);
        EXPECT(arm_gf.armor_mr_adj == 20);

        arc_obj pobj;
        memset(&pobj, 0, sizeof pobj);
        pobj.object_type = ARC_OBJ_TYPE_PORTAL;
        pobj.prop_count = 3;
        pobj.props[0] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_PORTAL_FLAGS, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 0x01 };
        pobj.props[1] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_PORTAL_LOCK_DIFF, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 45 };
        pobj.props[2] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_PORTAL_KEY_ID, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 707 };
        arc_map_gameplay_fields pgf;
        EXPECT(arc_map_resolve_gameplay_fields(NULL, &pobj, NULL, 0, &pgf) == ARC_FMT_OK);
        EXPECT(pgf.portal_flags == 0x01u);
        EXPECT(pgf.lock_difficulty == 45);
        EXPECT(pgf.key_id == 707);

        arc_obj cobj;
        memset(&cobj, 0, sizeof cobj);
        cobj.object_type = ARC_OBJ_TYPE_CONTAINER;
        cobj.prop_count = 1;
        cobj.props[0] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_CONTAINER_KEY_ID, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 808 };
        arc_map_gameplay_fields cgf;
        EXPECT(arc_map_resolve_gameplay_fields(NULL, &cobj, NULL, 0, &cgf) == ARC_FMT_OK);
        EXPECT(cgf.key_id == 808);

        arc_obj kobj;
        memset(&kobj, 0, sizeof kobj);
        kobj.object_type = ARC_OBJ_TYPE_KEY;
        kobj.prop_count = 1;
        kobj.props[0] = (arc_pro_prop){ .bit = ARC_OBJ_FIELD_KEY_ID, .type = ARC_PRO_WT_INT32, .present = 1, .v.i32 = 707 };
        arc_map_gameplay_fields kgf;
        EXPECT(arc_map_resolve_gameplay_fields(NULL, &kobj, NULL, 0, &kgf) == ARC_FMT_OK);
        EXPECT(kgf.key_id == 707);
    }

    if (fails) {
        fprintf(stderr, "objfield_use: %d failure(s)\n", fails);
        return 1;
    }
    return 0;
}
