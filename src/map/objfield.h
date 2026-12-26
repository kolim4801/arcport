/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Game object field resolution and flag constants (B-100, D-115).
 *
 * Resolves common object properties (CurrentAid, Location, OffsetX, OffsetY,
 * BlitFlags, ObjectFlags, Aid fallback) via arc_proto_resolve_field,
 * per ArcNET (MIT, Bia10/ArcNET):
 *   - src/GameObjects/ArcNET.GameObjects/ObjectField.cs
 *   - src/GameObjects/ArcNET.GameObjects/Flags/ObjectFlags.cs
 *   - src/GameObjects/ArcNET.GameObjects/Flags/SceneryFlags.cs
 *   - src/GameObjects/ArcNET.GameObjects/Types/ObjectCommonFieldsCodec.cs
 *   - src/GameObjects/ArcNET.GameObjects/Types/ObjectSerializationHelpers.cs
 *
 * Libc-only, pure integer math, no VFS or SDL dependencies.
 */
#ifndef ARCPORT_MAP_OBJFIELD_H
#define ARCPORT_MAP_OBJFIELD_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/object.h"
#include "map/proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Common ObjectField indices per ArcNET ObjectField.cs */
#define ARC_OBJ_FIELD_CURRENT_AID  0u
#define ARC_OBJ_FIELD_LOCATION     1u
#define ARC_OBJ_FIELD_OFFSET_X     2u
#define ARC_OBJ_FIELD_OFFSET_Y     3u
#define ARC_OBJ_FIELD_BLIT_FLAGS             8u
#define ARC_OBJ_FIELD_OBJECT_FLAGS           18u
#define ARC_OBJ_FIELD_DESCRIPTION            22u
#define ARC_OBJ_FIELD_AID                    23u
#define ARC_OBJ_FIELD_HP_PTS                 26u
#define ARC_OBJ_FIELD_SCENERY_FLAGS          64u

/* Portal ObjectField indices (type == ARC_OBJ_TYPE_PORTAL) */
#define ARC_OBJ_FIELD_PORTAL_FLAGS            64u
#define ARC_OBJ_FIELD_PORTAL_LOCK_DIFF        65u
#define ARC_OBJ_FIELD_PORTAL_KEY_ID           66u

/* Container ObjectField indices (type == ARC_OBJ_TYPE_CONTAINER) */
#define ARC_OBJ_FIELD_CONTAINER_FLAGS         64u
#define ARC_OBJ_FIELD_CONTAINER_LOCK_DIFF     65u
#define ARC_OBJ_FIELD_CONTAINER_KEY_ID        66u
#define ARC_OBJ_FIELD_CONTAINER_INVENTORY_NUM 67u
#define ARC_OBJ_FIELD_CONTAINER_INV_SOURCE    69u

/* Shared Item ObjectField indices (types 5..14) */
#define ARC_OBJ_FIELD_ITEM_FLAGS              64u
#define ARC_OBJ_FIELD_ITEM_WEIGHT             66u
#define ARC_OBJ_FIELD_ITEM_WORTH              68u
#define ARC_OBJ_FIELD_ITEM_INV_AID            70u
#define ARC_OBJ_FIELD_ITEM_MAGIC_TECH_APT     73u
#define ARC_OBJ_FIELD_ITEM_UNKNOWN_DESC       75u
#define ARC_OBJ_FIELD_ITEM_IDENT_DESC         76u

/* Weapon ObjectField indices (type == ARC_OBJ_TYPE_WEAPON) */
#define ARC_OBJ_FIELD_WEAPON_FLAGS            96u
#define ARC_OBJ_FIELD_WEAPON_DMG_LOWER        100u
#define ARC_OBJ_FIELD_WEAPON_DMG_UPPER        101u
#define ARC_OBJ_FIELD_WEAPON_SPEED_FACTOR     103u
#define ARC_OBJ_FIELD_WEAPON_RANGE            105u
#define ARC_OBJ_FIELD_WEAPON_MIN_STR          107u
#define ARC_OBJ_FIELD_WEAPON_AMMO_TYPE        109u
#define ARC_OBJ_FIELD_WEAPON_AMMO_CONSUMPTION 110u

/* Ammo ObjectField indices (type == ARC_OBJ_TYPE_AMMO) */
#define ARC_OBJ_FIELD_AMMO_FLAGS              96u
#define ARC_OBJ_FIELD_AMMO_QUANTITY           97u
#define ARC_OBJ_FIELD_AMMO_TYPE               98u

/* Armor ObjectField indices (type == ARC_OBJ_TYPE_ARMOR) */
#define ARC_OBJ_FIELD_ARMOR_AC_ADJ            98u
#define ARC_OBJ_FIELD_ARMOR_RESIST_BONUS      100u

/* Key ObjectField indices (type == ARC_OBJ_TYPE_KEY) */
#define ARC_OBJ_FIELD_KEY_ID                  96u

/* NPC ObjectField indices (type == ARC_OBJ_TYPE_NPC) */
#define ARC_OBJ_FIELD_NPC_INV_SOURCE          140u
#define ARC_OBJ_FIELD_NPC_RETAIL_PRICE_MULT   141u
#define ARC_OBJ_FIELD_NPC_REACTION_BASE       143u

/* Major object categories (ArcNET ObjectType.cs) */
#define ARC_OBJ_TYPE_WALL       0u
#define ARC_OBJ_TYPE_PORTAL     1u
#define ARC_OBJ_TYPE_CONTAINER  2u
#define ARC_OBJ_TYPE_SCENERY    3u
#define ARC_OBJ_TYPE_PROJECTILE 4u
#define ARC_OBJ_TYPE_WEAPON     5u
#define ARC_OBJ_TYPE_AMMO       6u
#define ARC_OBJ_TYPE_ARMOR      7u
#define ARC_OBJ_TYPE_GOLD       8u
#define ARC_OBJ_TYPE_FOOD       9u
#define ARC_OBJ_TYPE_SCROLL     10u
#define ARC_OBJ_TYPE_KEY        11u
#define ARC_OBJ_TYPE_KEY_RING   12u
#define ARC_OBJ_TYPE_WRITTEN    13u
#define ARC_OBJ_TYPE_GENERIC    14u
#define ARC_OBJ_TYPE_PC         15u
#define ARC_OBJ_TYPE_NPC        16u
#define ARC_OBJ_TYPE_TRAP       17u
#define ARC_OBJ_TYPE_COUNT      18u

/* Object flags (ArcNET ObjectFlags.cs) */
#define ARC_OBJ_FLAG_NONE             0x00000000u
#define ARC_OBJ_FLAG_DESTROYED        0x00000001u
#define ARC_OBJ_FLAG_OFF              0x00000002u
#define ARC_OBJ_FLAG_FLAT             0x00000004u
#define ARC_OBJ_FLAG_TEXT             0x00000008u
#define ARC_OBJ_FLAG_SEE_THROUGH      0x00000010u
#define ARC_OBJ_FLAG_SHOOT_THROUGH    0x00000020u
#define ARC_OBJ_FLAG_TRANSLUCENT      0x00000040u
#define ARC_OBJ_FLAG_SHRUNK           0x00000080u
#define ARC_OBJ_FLAG_DONT_DRAW        0x00000100u
#define ARC_OBJ_FLAG_INVISIBLE        0x00000200u
#define ARC_OBJ_FLAG_NO_BLOCK         0x00000400u
#define ARC_OBJ_FLAG_CLICK_THROUGH    0x00000800u
#define ARC_OBJ_FLAG_INVENTORY        0x00001000u
#define ARC_OBJ_FLAG_DYNAMIC          0x00002000u
#define ARC_OBJ_FLAG_PROVIDES_COVER   0x00004000u
#define ARC_OBJ_FLAG_HAS_OVERLAYS     0x00008000u
#define ARC_OBJ_FLAG_HAS_UNDERLAYS    0x00010000u
#define ARC_OBJ_FLAG_WADING           0x00020000u
#define ARC_OBJ_FLAG_WATER_WALKING    0x00040000u
#define ARC_OBJ_FLAG_STONED           0x00080000u
#define ARC_OBJ_FLAG_DONT_LIGHT       0x00100000u
#define ARC_OBJ_FLAG_TEXT_FLOATER     0x00200000u
#define ARC_OBJ_FLAG_INVULNERABLE     0x00400000u
#define ARC_OBJ_FLAG_EXTINCT          0x00800000u
#define ARC_OBJ_FLAG_TRAP_PC          0x01000000u
#define ARC_OBJ_FLAG_TRAP_SPOTTED     0x02000000u
#define ARC_OBJ_FLAG_DISALLOW_WADING  0x04000000u
#define ARC_OBJ_FLAG_MULTIPLAYER_LOCK 0x08000000u
#define ARC_OBJ_FLAG_FROZEN           0x10000000u
#define ARC_OBJ_FLAG_ANIMATED_DEAD    0x20000000u
#define ARC_OBJ_FLAG_TELEPORTED       0x40000000u

/* Bitmask of ObjectFlags that suppress drawing (ArcNET EditorMapScenePreviewBuilder.cs:430,
 * EditorMapFloorRenderBuilder.cs:2034-2036). */
#define ARC_OBJ_FLAGS_NOT_DRAWN ( \
    ARC_OBJ_FLAG_DESTROYED | \
    ARC_OBJ_FLAG_OFF       | \
    ARC_OBJ_FLAG_DONT_DRAW | \
    ARC_OBJ_FLAG_INVISIBLE | \
    ARC_OBJ_FLAG_INVENTORY \
)

/* Scenery flags (ArcNET SceneryFlags.cs) */
#define ARC_SCENERY_FLAG_NONE            0x00000000u
#define ARC_SCENERY_FLAG_NO_AUTO_ANIMATE 0x00000001u
#define ARC_SCENERY_FLAG_BUSTED          0x00000002u
#define ARC_SCENERY_FLAG_NOCTURNAL       0x00000004u
#define ARC_SCENERY_FLAG_MARKS_TOWNMAP   0x00000008u
#define ARC_SCENERY_FLAG_IS_FIRE         0x00000010u
#define ARC_SCENERY_FLAG_RESPAWNABLE     0x00000020u
#define ARC_SCENERY_FLAG_SOUND_SMALL     0x00000040u
#define ARC_SCENERY_FLAG_SOUND_MEDIUM    0x00000080u
#define ARC_SCENERY_FLAG_SOUND_XLARGE    0x00000100u
#define ARC_SCENERY_FLAG_UNDER_ALL       0x00000200u
#define ARC_SCENERY_FLAG_RESPAWNING      0x00000400u

/* Resolved common object fields */
typedef struct {
    uint32_t object_type;       /* obj->object_type (0..17, ARC_OBJ_TYPE_*) */
    uint32_t aid;               /* resolved ArtID (CurrentAid or fallback Aid) */
    int      aid_resolved;      /* 1 if aid was present/resolved */
    int32_t  tile_x;            /* Location (1) unpacked tile X coordinate */
    int32_t  tile_y;            /* Location (1) unpacked tile Y coordinate */
    int      location_present;  /* 1 if Location (1) was resolved and present */
    int32_t  offset_x;          /* OffsetX (2) */
    int32_t  offset_y;          /* OffsetY (3) */
    uint32_t blit_flags;        /* BlitFlags (8) */
    uint32_t object_flags;      /* ObjectFlags (18) */
    uint32_t scenery_flags;     /* SceneryFlags (64, valid if object_type == ARC_OBJ_TYPE_SCENERY) */
    int      is_not_drawn;      /* non-zero if any ARC_OBJ_FLAGS_NOT_DRAWN bit is set */
} arc_map_obj_fields;

/* Resolve the common fields of `obj` through prototype inheritance registry `r`.
 * If `r` is NULL, resolves only inline properties directly set on `obj`.
 * Returns ARC_FMT_OK (0) on success, or an ARC_FMT_E* code on critical failure. */
int arc_map_resolve_obj_fields(arc_proto_registry *r,
                               const arc_obj *obj,
                               const uint8_t *obj_base,
                               size_t obj_len,
                               arc_map_obj_fields *out);

/* Resolved gameplay fields for containers, items, weapons, armor, and NPCs (B-134). */
typedef struct {
    uint32_t object_type;        /* obj->object_type (ARC_OBJ_TYPE_*)          */
    int32_t  description_id;      /* bit 22: description.mes / gamedesc.mes ID */
    int32_t  hp_pts;              /* bit 26: durability / base HP */
    int32_t  inven_source;        /* container bit 69 / npc bit 140 (0 = none) */
    int32_t  retail_price_mult;   /* npc bit 141 (default 100 when unset) */
    int32_t  reaction_base;       /* npc bit 143 */
    uint32_t container_flags;     /* container bit 64 */
    uint32_t portal_flags;        /* portal bit 64 */
    int32_t  lock_difficulty;     /* container/portal bit 65 */
    int32_t  key_id;              /* portal/container bit 66 or key bit 96 */
    uint32_t item_flags;          /* item bit 64 */
    int32_t  item_weight;         /* item bit 66 */
    int32_t  item_worth;          /* item bit 68 */
    uint32_t item_inv_aid;        /* item bit 70 */
    int32_t  item_aptitude;       /* item bit 73 (<0 tech, >0 magick) */
    int32_t  weapon_dmg_min;      /* weapon bit 100[0] physical min */
    int32_t  weapon_dmg_max;      /* weapon bit 101[0] physical max */
    int32_t  weapon_fatigue_min;  /* weapon bit 100[1] fatigue min */
    int32_t  weapon_fatigue_max;  /* weapon bit 101[1] fatigue max */
    int32_t  weapon_speed;        /* weapon bit 103 */
    int32_t  weapon_range;        /* weapon bit 105 */
    int32_t  weapon_min_str;      /* weapon bit 107 */
    uint32_t weapon_flags;            /* weapon bit 96 */
    int32_t  weapon_ammo_type;    /* weapon bit 109 */
    int32_t  weapon_ammo_consumption; /* weapon bit 110 */
    int32_t  ammo_type;               /* ammo bit 98 */
    int32_t  ammo_quantity;           /* ammo bit 97 */
    int32_t  armor_ac_adj;        /* armor bit 98 */
    int32_t  armor_dr_adj;        /* armor bit 100[0] */
    int32_t  armor_fr_adj;        /* armor bit 100[1] Fire Resistance */
    int32_t  armor_er_adj;        /* armor bit 100[2] Electrical Resistance */
    int32_t  armor_pr_adj;        /* armor bit 100[3] Poison Resistance */
    int32_t  armor_mr_adj;        /* armor bit 100[4] Magic Resistance */
    uint32_t has_inven_source : 1;
    uint32_t has_worth        : 1;
    uint32_t has_weight       : 1;
    uint32_t has_weapon_stats : 1;
    uint32_t has_armor_stats  : 1;
} arc_map_gameplay_fields;

/* Resolve gameplay fields for an object instance/prototype through `r` (or inline if r == NULL). */
int arc_map_resolve_gameplay_fields(arc_proto_registry *r,
                                    const arc_obj *obj,
                                    const uint8_t *obj_base,
                                    size_t obj_len,
                                    arc_map_gameplay_fields *out);

/* Convenience helper: load prototype `proto_num` via `r` and resolve its gameplay fields. */
int arc_map_resolve_pro_gameplay(arc_proto_registry *r,
                                 int32_t proto_num,
                                 arc_map_gameplay_fields *out);

/* ---- ARC-20 (audit #3/#7): combat/item SEMANTICS from resolved fields ---- */

/* Item-use dispatch kind derived from the resolved object_type (identity-
 * driven: NEVER from display names). */
typedef enum {
    ARC_MAP_USE_READY = 0,    /* no gameplay effect (neutral)              */
    ARC_MAP_USE_WEAPON,       /* wield: weapon bits 100/101/103/105        */
    ARC_MAP_USE_ARMOR,        /* wear: armor bits 98/100                   */
    ARC_MAP_USE_CONSUMABLE,   /* food type 9: restorative, instance spent  */
    ARC_MAP_USE_READABLE      /* written (13) / scroll (10): open reader   */
} arc_map_use_kind;

arc_map_use_kind arc_map_use_kind_from_fields(const arc_map_gameplay_fields *gf);

/* Common bit-26 HP field clamped into [lo,hi]; `dflt` when absent/invalid. */
int32_t arc_map_clamp_hp_field(const arc_map_gameplay_fields *gf,
                               int32_t lo, int32_t hi, int32_t dflt);

/* Mid damage of the real weapon range (bits 100/101); 0 without stats. */
int32_t arc_map_weapon_mid_damage(const arc_map_gameplay_fields *gf);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_MAP_OBJFIELD_H */
