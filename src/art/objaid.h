/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Object ArtID decoding and art key resolution (B-100, D-115).
 *
 * Source of truth: ArcNET (MIT, Bia10/ArcNET):
 *   - src/Core/ArcNET.Core/Primitives/ArtId.cs
 *   - src/Editor/ArcNET.Editor/EditorWorkspace.cs
 *
 * Pure, integer-only, bounds-checked, libc-only (no VFS or SDL dependencies).
 * Never aborts; returns ARC_FMT_* error codes.
 */
#ifndef ARCPORT_ART_OBJAID_H
#define ARCPORT_ART_OBJAID_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/fmt.h"
#include "fmt/mes.h"
#include "art/tileaid.h"
#include "map/mapsource.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ArtID TypeCode (upper nibble bits 28..31, ArcNET ArtId.cs) */
#define ARC_OBJAID_TYPE_TILE       0u
#define ARC_OBJAID_TYPE_WALL       1u
#define ARC_OBJAID_TYPE_CRITTER    2u
#define ARC_OBJAID_TYPE_PORTAL     3u
#define ARC_OBJAID_TYPE_SCENERY    4u
#define ARC_OBJAID_TYPE_INTERFACE  5u
#define ARC_OBJAID_TYPE_ITEM       6u
#define ARC_OBJAID_TYPE_CONTAINER  7u
#define ARC_OBJAID_TYPE_MISC       8u
#define ARC_OBJAID_TYPE_LIGHT      9u
#define ARC_OBJAID_TYPE_ROOF       10u
#define ARC_OBJAID_TYPE_FACADE     11u
#define ARC_OBJAID_TYPE_MONSTER    12u
#define ARC_OBJAID_TYPE_UNIQUE_NPC 13u
#define ARC_OBJAID_TYPE_EYE_CANDY  14u

/* Decoded fields for an ArtID (ArcNET ArtId.cs) */
typedef struct {
    uint32_t raw;
    uint8_t  type;               /* nibble 28..31 */
    int32_t  art_num;            /* ArtNum per ArtId.cs */
    uint32_t frame_index;        /* FrameIndex per ArtId.cs */
    uint8_t  palette_index;      /* PaletteIndex per ArtId.cs */

    /* Type 1 (Wall) */
    uint8_t  wall_structure_index; /* bits 20..27 */
    uint8_t  wall_piece;           /* bits 14..19 */
    uint8_t  wall_rotation;        /* bits 11..13 */
    uint8_t  wall_variation;       /* bits 8..9 */
    uint16_t wall_damage;          /* raw & 0x480 */

    /* Type 2 (Critter), 12 (Monster), 13 (UniqueNpc) */
    uint8_t  critter_body_type;    /* bits 24..26 (Critter) */
    uint8_t  critter_gender;       /* bit 27 (Critter) */
    uint8_t  critter_armor_type;   /* bits 20..23 (Critter) / 20..22 (Monster) */
    uint8_t  critter_shield;       /* bit 19 */
    uint8_t  critter_weapon;       /* bits 0..3 */
    uint8_t  critter_animation;    /* bits 6..10 */
    uint8_t  monster_species;      /* bits 23..27 (Monster) */
    uint8_t  unique_npc_number;    /* bits 20..27 (UniqueNpc) */

    /* Type 3 (Portal) */
    uint16_t portal_num;           /* bits 19..27 */
    uint8_t  portal_type;          /* bit 10 */
    uint8_t  portal_damaged;       /* bit 9 (raw & 0x200) */

    /* Type 4 (Scenery), 7 (Container) */
    uint16_t scenery_num;          /* bits 19..27 */
    uint8_t  scenery_type;         /* bits 6..10 */

    /* Type 6 (Item) */
    uint16_t item_num;             /* bits 17..27 */
    uint8_t  item_subtype;         /* bits 6..9 */
    uint8_t  item_type;            /* bits 0..3 */
    uint8_t  item_disposition;     /* bits 12..13 */
    uint8_t  item_armor_coverage;  /* bits 14..16 */

    /* Type 10 (Roof) */
    uint16_t roof_num;             /* bits 19..27 */
    uint8_t  roof_fill;            /* bit 13 */
    uint8_t  roof_fade;            /* bit 12 */
    uint8_t  roof_mirrored;        /* bit 0 */

    /* Type 11 (Facade) */
    uint16_t facade_number;        /* bits 17..24 (low) + bit 27 (high) */
    uint16_t facade_frame;         /* bits 1..10 */

    /* Type 14 (EyeCandy) */
    uint16_t eye_candy_msg_idx;    /* bits 19..27 */
    uint8_t  eye_candy_type;       /* bits 6..7 */
    uint8_t  eye_candy_translucent;/* bit 8 */
} arc_objaid_fields;

/* Decode a 32-bit ArtID into its component fields. Always succeeds. */
void arc_objaid_decode(uint32_t aid, arc_objaid_fields *out);

/* Encode component fields into a 32-bit ArtID per ArtId.cs. Returns ARC_FMT_OK or ARC_FMT_EINVAL. */
int arc_objaid_encode(const arc_objaid_fields *in, uint32_t *out);

/* Which candidate or fallback branch was taken during resolution */
typedef enum {
    ARC_OBJAID_BRANCH_NONE = 0,
    ARC_OBJAID_BRANCH_WALL_PRIMARY,
    ARC_OBJAID_BRANCH_WALL_OPPOSITE,
    ARC_OBJAID_BRANCH_WALL_UNDAMAGED,
    ARC_OBJAID_BRANCH_CRITTER_PRIMARY,
    ARC_OBJAID_BRANCH_CRITTER_FALLBACK_UNARMED,
    ARC_OBJAID_BRANCH_PORTAL_UNDAMAGED,
    ARC_OBJAID_BRANCH_PORTAL_DAMAGED,
    ARC_OBJAID_BRANCH_SCENERY_PRIMARY,
    ARC_OBJAID_BRANCH_SCENERY_BIG_ENDIAN,
    ARC_OBJAID_BRANCH_INTERFACE,
    ARC_OBJAID_BRANCH_ITEM_DISPOSITION,
    ARC_OBJAID_BRANCH_ITEM_BIG_ENDIAN,
    ARC_OBJAID_BRANCH_CONTAINER_PRIMARY,
    ARC_OBJAID_BRANCH_CONTAINER_BIG_ENDIAN,
    ARC_OBJAID_BRANCH_LIGHT_PRIMARY,
    ARC_OBJAID_BRANCH_LIGHT_BIG_ENDIAN,
    ARC_OBJAID_BRANCH_ROOF_NAME,
    ARC_OBJAID_BRANCH_ROOF_EYE_CANDY,
    ARC_OBJAID_BRANCH_FACADE,
    ARC_OBJAID_BRANCH_MONSTER_PRIMARY,
    ARC_OBJAID_BRANCH_MONSTER_FALLBACK_UNARMED,
    ARC_OBJAID_BRANCH_UNIQUE_NPC_PRIMARY,
    ARC_OBJAID_BRANCH_UNIQUE_NPC_FALLBACK_UNARMED,
    ARC_OBJAID_BRANCH_EYE_CANDY_SCAN,
    ARC_OBJAID_BRANCH_ZERO_TILE,
    ARC_OBJAID_BRANCH_ZERO_UNIQUE_NPC,
    ARC_OBJAID_BRANCH_ZERO_CRITTER,
    ARC_OBJAID_BRANCH_ZERO_MONSTER,
} arc_objaid_branch;

/* Wall structure sides from art/wall/structure.mes */
typedef struct {
    char interior[4]; /* 3 chars + NUL */
    char exterior[4]; /* 3 chars + NUL */
    int  valid;
} arc_wall_structure_side;

#define ARC_WALL_MAX_STRUCTURES 256

/* In-memory message tables required for object art resolution */
typedef struct {
    arc_mes *scenery_mes;
    arc_mes *portal_mes;
    arc_mes *container_mes;
    arc_mes *monster_mes;
    arc_mes *unique_npc_mes;
    arc_mes *eye_candy_mes;
    arc_mes *interface_mes;
    arc_mes *item_ground_mes;
    arc_mes *item_inven_mes;
    arc_mes *item_paper_mes;
    arc_mes *item_schematic_mes;
    arc_mes *light_mes;
    arc_mes *roofname_mes;
    arc_mes *wall_structure_mes;
    arc_mes *wall_name_mes;
    arc_mes *facade_name_mes;

    arc_wall_structure_side wall_structures[ARC_WALL_MAX_STRUCTURES];
    arc_tile_table          tile_table;
    int                     tile_table_loaded;
} arc_objaid_tables;

/* Initialize tables from file source (reads through `src`). */
int  arc_objaid_tables_init(arc_objaid_tables *t, arc_map_source src);
void arc_objaid_tables_free(arc_objaid_tables *t);

/* Result of resolving one ArtID */
typedef struct {
    char              path[260];
    uint32_t          frame_index;
    uint32_t          rotation;
    arc_objaid_branch branch;
    int               key_found;    /* 1 if a candidate path was constructed */
    int               file_exists;  /* 1 if the candidate path was confirmed to exist */
    int               table_missing;/* 1 if the table required for resolution was missing */
} arc_objaid_result;

/* Error code returned by arc_objaid_resolve when aid == 0 (ArcNET null sentinel) */
#define ARC_OBJAID_ENULL ARC_FMT_ENULL

/* File existence probe callback: returns 1 if path exists, 0 if absent, -1 on error. */
typedef int (*arc_objaid_exists_fn)(void *user, const char *path);

/* Resolve an ArtID to an ART file path, frame, and rotation.
 * `exists_cb` may be NULL (in which case existence is not checked, file_exists stays 0).
 * Returns ARC_FMT_OK (0) if a key was found, or an ARC_FMT_E* code (e.g. ENOENT, EINVAL). */
int arc_objaid_resolve(const arc_objaid_tables *tables,
                       uint32_t aid,
                       arc_objaid_exists_fn exists_cb,
                       void *user,
                       arc_objaid_result *out);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_ART_OBJAID_H */
