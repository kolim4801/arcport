/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tile ArtID and Facade ArtID decoding and art key resolution (B-097, B-098, D-109, D-111).
 *
 * Source of truth: ArcNET (MIT, Bia10/ArcNET):
 *   - src/Core/ArcNET.Core/Primitives/ArtId.cs
 *   - src/Editor/ArcNET.Editor/EditorWorkspace.cs
 *   - src/GameData/ArcNET.GameData.Workspace/WorkspaceTileArtCatalogBuilder.cs
 *   - src/Editor/ArcNET.Editor/EditorMapFacadePaintableSceneBuilder.cs
 *   - src/Formats/ArcNET.Formats/FacWalkFormat.cs
 *
 * A tile ArtID is a 32-bit unsigned integer (u32) addressing a ground tile
 * art asset in art\tile\... or a facade art asset in art\facade\...
 *
 * Tile ArtID bit sub-field layout (type 0, MS-TILEBITS, docs/spec/fmt-mob-sec.md §3.2, §12;
 * docs/spec/fmt-art.md §6/§6.1):
 *   bits 28..31: art_type      (0 for Tile/None)
 *   bits 22..27: num1          (primary tile name index, 0..63) [UNVERIFIED]
 *   bits 16..21: num2          (secondary tile name index, 0..63) [UNVERIFIED]
 *   bits 12..15: raw_edge      (edge/transition index, 0..15) [UNVERIFIED]
 *   bits 9..11:  raw_frame     (variant/frame index, 0..7) [UNVERIFIED]
 *   bit  8:      tile_type     (0 = indoor, 1 = outdoor) [UNVERIFIED]
 *   bit  7:      flippable1    (primary flippable flag, 0 or 1) [UNVERIFIED]
 *   bit  6:      flippable2    (secondary flippable flag, 0 or 1) [UNVERIFIED]
 *   bits 1..5:   reserved_bits (unmapped in ArcNET, 0..31) [UNVERIFIED]
 *   bit  0:      mirrored      (horizontal flip/mirror flag, 0 or 1) [UNVERIFIED]
 *
 * Facade ArtID bit sub-field layout (type 11, MS-TILEFACADE, B-098 / D-111):
 *   bits 28..31: art_type      (11 = 0xB for Facade)
 *   bit  27:     number high   (bit 8 of facade_number, 0 or 1) [UNVERIFIED]
 *   bit  26:     bit26         (flag, 0 or 1) [UNVERIFIED]
 *   bit  25:     tile_type     (0 = indoor, 1 = outdoor) [UNVERIFIED]
 *   bits 17..24: number low    (bits 0..7 of facade_number, 0..255) [UNVERIFIED]
 *   bits 11..16: tag           (subfield, 0..63) [UNVERIFIED]
 *   bits 1..10:  frame         (frame index, 0..1023) [UNVERIFIED]
 *   bit  0:      walkable      (walkability flag, 0 or 1) [UNVERIFIED]
 *
 * Canonical tile art key template:
 *   art\tile\%s%s%c%c.art
 * Canonical facade art key template:
 *   art\facade\%s.art
 * Facade walk key template:
 *   art\facade\facwalk.%02X
 *
 * Pure, integer-only, bounds-checked, libc-only (no VFS or SDL dependencies).
 * Never aborts; returns ARC_FMT_* error codes.
 */
#ifndef ARCPORT_ART_TILEAID_H
#define ARCPORT_ART_TILEAID_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/fmt.h"
#include "fmt/mes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ArtID Type codes */
#define ARC_AID_TYPE_TILE             0u
#define ARC_AID_TYPE_FACADE           11u

/* Tile ArtID subfield bit shifts and masks (type 0) */
#define ARC_TILE_AID_TYPE_SHIFT       28
#define ARC_TILE_AID_TYPE_MASK        0xFu
#define ARC_TILE_AID_NUM1_SHIFT       22
#define ARC_TILE_AID_NUM1_MASK        0x3Fu
#define ARC_TILE_AID_NUM2_SHIFT       16
#define ARC_TILE_AID_NUM2_MASK        0x3Fu
#define ARC_TILE_AID_RAW_EDGE_SHIFT   12
#define ARC_TILE_AID_RAW_EDGE_MASK    0xFu
#define ARC_TILE_AID_RAW_FRAME_SHIFT  9
#define ARC_TILE_AID_RAW_FRAME_MASK   0x7u
#define ARC_TILE_AID_TILE_TYPE_SHIFT  8
#define ARC_TILE_AID_TILE_TYPE_MASK   0x1u
#define ARC_TILE_AID_FLIP1_SHIFT      7
#define ARC_TILE_AID_FLIP1_MASK       0x1u
#define ARC_TILE_AID_FLIP2_SHIFT      6
#define ARC_TILE_AID_FLIP2_MASK       0x1u
#define ARC_TILE_AID_RESERVED_SHIFT   1
#define ARC_TILE_AID_RESERVED_MASK    0x1Fu
#define ARC_TILE_AID_MIRRORED_SHIFT   0
#define ARC_TILE_AID_MIRRORED_MASK    0x1u

#define ARC_TILE_MAX_NUM              63u
#define ARC_TILE_MAX_EDGE             15u
#define ARC_TILE_MAX_FRAME            7u

/* Facade ArtID subfield bit shifts and masks (type 11) */
#define ARC_FACADE_AID_TYPE_SHIFT       28
#define ARC_FACADE_AID_TYPE_MASK        0xFu
#define ARC_FACADE_AID_NUM_HIGH_SHIFT   27
#define ARC_FACADE_AID_NUM_HIGH_MASK    0x1u
#define ARC_FACADE_AID_BIT26_SHIFT      26
#define ARC_FACADE_AID_BIT26_MASK       0x1u
#define ARC_FACADE_AID_TILE_TYPE_SHIFT  25
#define ARC_FACADE_AID_TILE_TYPE_MASK   0x1u
#define ARC_FACADE_AID_NUM_LOW_SHIFT    17
#define ARC_FACADE_AID_NUM_LOW_MASK     0xFFu
#define ARC_FACADE_AID_TAG_SHIFT        11
#define ARC_FACADE_AID_TAG_MASK         0x3Fu
#define ARC_FACADE_AID_FRAME_SHIFT      1
#define ARC_FACADE_AID_FRAME_MASK       0x3FFu
#define ARC_FACADE_AID_WALKABLE_SHIFT   0
#define ARC_FACADE_AID_WALKABLE_MASK    0x1u

#define ARC_FACADE_MAX_NUMBER           511u
#define ARC_FACADE_MAX_FRAME            1023u

/* Decoded tile ArtID fields */
typedef struct arc_tile_aid {
    uint32_t raw;            /* raw 32-bit ArtID value */
    uint8_t  art_type;       /* bits 28..31 (must be 0 for tile) */
    uint8_t  num1;           /* bits 22..27: primary tile name index (0..63) [UNVERIFIED] */
    uint8_t  num2;           /* bits 16..21: secondary tile name index (0..63) [UNVERIFIED] */
    uint8_t  raw_edge;       /* bits 12..15: raw edge/transition index (0..15) [UNVERIFIED] */
    uint8_t  raw_frame;      /* bits 9..11: raw variant/frame index (0..7) [UNVERIFIED] */
    uint8_t  tile_type;      /* bit 8: 0 = indoor, 1 = outdoor [UNVERIFIED] */
    uint8_t  flippable1;     /* bit 7: primary flippable flag (0 or 1) [UNVERIFIED] */
    uint8_t  flippable2;     /* bit 6: secondary flippable flag (0 or 1) [UNVERIFIED] */
    uint8_t  reserved_bits;  /* bits 1..5: unmapped in ArcNET (0..31) [UNVERIFIED] */
    uint8_t  mirrored;       /* bit 0: horizontal flip/mirror flag (0 or 1) [UNVERIFIED] */
} arc_tile_aid;

/* Decoded facade ArtID fields (type 11, B-098 / D-111) */
typedef struct arc_facade_aid {
    uint32_t raw;            /* raw 32-bit ArtID value */
    uint8_t  art_type;       /* bits 28..31 (must be 11 for facade) */
    uint16_t facade_number;  /* bits 17..24 + bit 27 as bit 8 (0..511) [UNVERIFIED] */
    uint16_t frame;          /* bits 1..10: frame index (0..1023) [UNVERIFIED] */
    uint8_t  tile_type;      /* bit 25: 0 = indoor, 1 = outdoor [UNVERIFIED] */
    uint8_t  walkable;       /* bit 0: walkability flag (0 or 1) [UNVERIFIED] */
    uint8_t  tag;            /* bits 11..16: subfield (0..63) [UNVERIFIED] */
    uint8_t  bit26;          /* bit 26: flag (0 or 1) [UNVERIFIED] */
} arc_facade_aid;

/* ---- Tile ArtID operations ------------------------------------------------ */

/* Decode a 32-bit ArtID into named sub-fields.
 * Populates `out` with decoded fields.
 * Returns ARC_FMT_OK if art_type == 0, or ARC_FMT_ERANGE if art_type != 0.
 * Returns ARC_FMT_EINVAL if out == NULL. */
int arc_tile_aid_decode(uint32_t raw, arc_tile_aid *out);

/* Encode named sub-fields into a 32-bit ArtID.
 * Validates that all fields are within their valid ranges and art_type == 0.
 * Returns ARC_FMT_OK and writes to *raw_out on success.
 * Returns ARC_FMT_ERANGE if any field is out of range or art_type != 0.
 * Returns ARC_FMT_EINVAL if aid == NULL or raw_out == NULL. */
int arc_tile_aid_encode(const arc_tile_aid *aid, uint32_t *raw_out);

/* Check whether a decoded tile AID struct is valid:
 *   art_type == 0, num1 <= 63, num2 <= 63, raw_edge <= 15,
 *   raw_frame <= 7, tile_type <= 1, flippable1 <= 1, flippable2 <= 1,
 *   reserved_bits <= 31, mirrored <= 1.
 * Returns 1 if valid, 0 if invalid or aid == NULL. */
int arc_tile_aid_is_valid(const arc_tile_aid *aid);

/* Decode the effective edge (0..15) considering the mirrored flag [UNVERIFIED].
 * Equivalent to arc_tile_aid_decoded_edge_ex(aid, 0). */
uint8_t arc_tile_aid_decoded_edge(const arc_tile_aid *aid);

/* Decode effective edge with optional alternate edge table (ArcNET useAlternateEdgeTable) [UNVERIFIED].
 * If use_alternate is 0:
 *   mirrored ? s_tile_edge_mirrored[raw] : raw
 * If use_alternate is non-zero:
 *   mirrored ? s_tile_edge_clear[raw] : s_tile_edge_mirrored[raw] */
uint8_t arc_tile_aid_decoded_edge_ex(const arc_tile_aid *aid, int use_alternate);

/* Decode the effective frame/variant (0..7) [UNVERIFIED]. */
uint8_t arc_tile_aid_decoded_frame(const arc_tile_aid *aid);

/* Information returned by caller-provided tile-name lookup function */
typedef struct arc_tile_name_info {
    const char *name;  /* null-terminated tile name string (e.g. "grass") */
    int         order; /* transition order (>= 0), or -1 if unordered (e.g. indoor) */
} arc_tile_name_info;

/* Caller-provided tile-name lookup callback:
 * Given:
 *   tile_type: 0 (indoor) or 1 (outdoor)
 *   flippable: 0 (non-flippable) or 1 (flippable)
 *   num:       tile name index (0..63)
 * Populates `out` with tile name and transition order.
 * Returns ARC_FMT_OK on success, ARC_FMT_ENOENT if not found or out of range,
 * or ARC_FMT_EINVAL on bad arguments. */
typedef int (*arc_tile_name_lookup_fn)(void *user,
                                       uint8_t tile_type,
                                       uint8_t flippable,
                                       uint8_t num,
                                       arc_tile_name_info *out);

/* Build the canonical tile art key from decoded tile AID sub-fields.
 * Resulting path format: "art\\tile\\%s%s%c%c.art" (e.g. "art\\tile\\drt0bse0a.art")
 * Returns:
 *   ARC_FMT_OK on success
 *   ARC_FMT_EINVAL on NULL arguments or buffer too small
 *   ARC_FMT_ERANGE if aid is invalid (art_type != 0 or field out of range)
 *   ARC_FMT_ENOENT if lookup fails for either tile name */
int arc_tile_aid_build_key(const arc_tile_aid *aid,
                           arc_tile_name_lookup_fn lookup,
                           void *user,
                           char *buf,
                           size_t cap);

/* Branch taken by arc_tile_aid_build_key_ex during tile art key resolution (B-098 / D-111) [UNVERIFIED] */
typedef enum arc_tile_key_branch {
    ARC_TILE_KEY_BRANCH_UNKNOWN = 0,
    ARC_TILE_KEY_BRANCH_SOLID_EDGE15,
    ARC_TILE_KEY_BRANCH_SOLID_SAME_STEM,
    ARC_TILE_KEY_BRANCH_SOLID_EDGE0,
    ARC_TILE_KEY_BRANCH_INDOOR_BASE,
    ARC_TILE_KEY_BRANCH_TRANSITION,
    ARC_TILE_KEY_BRANCH_INVERSE_TRANSITION
} arc_tile_key_branch;

/* Build tile art key with option for ArcNET alternate edge decoding and branch reporting.
 * If branch_out is non-NULL, it receives the branch taken during resolution. */
int arc_tile_aid_build_key_ex(const arc_tile_aid *aid,
                              arc_tile_name_lookup_fn lookup,
                              void *user,
                              int use_alternate_edge,
                              arc_tile_key_branch *branch_out,
                              char *buf,
                              size_t cap);

/* Convenience wrapper: decodes raw u32 and builds the canonical tile art key. */
int arc_tile_build_key_from_raw(uint32_t raw,
                                arc_tile_name_lookup_fn lookup,
                                void *user,
                                char *buf,
                                size_t cap);

/* Fallback modes for absent transition art (B-098 / D-111) */
typedef enum arc_tile_fallback_mode {
    ARC_TILE_FALLBACK_NONE           = 0,
    ARC_TILE_FALLBACK_ALTERNATE_EDGE = 1, /* ArcNET alternate edge decode (useAlternateEdgeTable) */
    ARC_TILE_FALLBACK_INVERSE_PAIR   = 2, /* inverse transition (swap name1, name2 with 15-edge) */
    ARC_TILE_FALLBACK_BASE_NAME1     = 3, /* solid base tile of primary terrain */
    ARC_TILE_FALLBACK_BASE_NAME2     = 4  /* solid base tile of secondary terrain */
} arc_tile_fallback_mode;

/* Build a fallback tile art key for absent transition art.
 * Returns ARC_FMT_OK if a fallback key is built and differs from standard key.
 * Returns ARC_FMT_ENOENT if the fallback cannot be formed (e.g. solid tile has no inverse pair).
 * Returns ARC_FMT_EINVAL or ARC_FMT_ERANGE on argument error. */
int arc_tile_aid_build_fallback_key(const arc_tile_aid *aid,
                                    arc_tile_name_lookup_fn lookup,
                                    void *user,
                                    arc_tile_fallback_mode mode,
                                    char *buf,
                                    size_t cap);

int arc_tile_build_fallback_key_from_raw(uint32_t raw,
                                         arc_tile_name_lookup_fn lookup,
                                         void *user,
                                         arc_tile_fallback_mode mode,
                                         char *buf,
                                         size_t cap);

/* ---- Facade ArtID operations (B-098 / D-111) ------------------------------ */

/* Decode a 32-bit ArtID into facade sub-fields.
 * Populates `out` with decoded fields.
 * Returns ARC_FMT_OK if art_type == 11, or ARC_FMT_ERANGE if art_type != 11.
 * Returns ARC_FMT_EINVAL if out == NULL. */
int arc_facade_aid_decode(uint32_t raw, arc_facade_aid *out);

/* Check whether a decoded facade AID struct is valid:
 *   art_type == 11, facade_number <= 511, frame <= 1023,
 *   tile_type <= 1, walkable <= 1, tag <= 63, bit26 <= 1.
 * Returns 1 if valid, 0 if invalid or aid == NULL. */
int arc_facade_aid_is_valid(const arc_facade_aid *aid);

/* Encode facade sub-fields into a 32-bit ArtID.
 * Validates that all fields are within their valid ranges and art_type == 11.
 * Returns ARC_FMT_OK and writes to *raw_out on success.
 * Returns ARC_FMT_ERANGE if any field is out of range or art_type != 11.
 * Returns ARC_FMT_EINVAL if aid == NULL or raw_out == NULL. */
int arc_facade_aid_encode(const arc_facade_aid *aid, uint32_t *raw_out);

/* Information returned by caller-provided facade-name lookup function */
typedef struct arc_facade_name_info {
    const char *name;  /* null-terminated facade name string (e.g. "BlackRootInteriorFloor") */
} arc_facade_name_info;

/* Caller-provided facade-name lookup callback:
 * Given facade_number (0..511), populates `out` with facade name.
 * Returns ARC_FMT_OK on success, ARC_FMT_ENOENT if not found or out of range,
 * or ARC_FMT_EINVAL on bad arguments. */
typedef int (*arc_facade_name_lookup_fn)(void *user,
                                         uint16_t facade_number,
                                         arc_facade_name_info *out);

/* Build the canonical facade art key from decoded facade AID.
 * Resulting path format: "art\\facade\\%s.art" (e.g. "art\\facade\\BlackRootInteriorFloor.art")
 * Returns ARC_FMT_OK on success, ARC_FMT_EINVAL on bad arguments,
 * ARC_FMT_ERANGE on invalid AID, ARC_FMT_ENOENT on lookup failure. */
int arc_facade_aid_build_key(const arc_facade_aid *aid,
                             arc_facade_name_lookup_fn lookup,
                             void *user,
                             char *buf,
                             size_t cap);

int arc_facade_build_key_from_raw(uint32_t raw,
                                  arc_facade_name_lookup_fn lookup,
                                  void *user,
                                  char *buf,
                                  size_t cap);

/* Build the facade walk key: "art\\facade\\facwalk.%02X" (e.g. "art\\facade\\facwalk.53").
 * Returns ARC_FMT_OK on success, ARC_FMT_EINVAL or ARC_FMT_ERANGE on error. */
int arc_facade_aid_build_facwalk_key(const arc_facade_aid *aid,
                                     char *buf,
                                     size_t cap);

int arc_facade_build_facwalk_key_from_raw(uint32_t raw,
                                          char *buf,
                                          size_t cap);

/* ---- In-memory tile name table helper (no VFS dependency) ------------------ */

#define ARC_TILE_TABLE_MAX_ENTRIES 100
#define ARC_TILE_NAME_MAX_LEN      64

/* Maximum buffer size required for canonical tile art path ("art\\tile\\%s%s%c%c.art").
 * Computed from template prefix (9) + 2 * max tile name (2 * 64) + 2 code chars (2)
 * + extension (4) + NUL terminator (1) = 144 bytes. */
#define ARC_TILE_PATH_MAX_LEN (sizeof("art\\tile\\.art") + 2 * ARC_TILE_NAME_MAX_LEN + 2)

typedef struct arc_tile_table_entry {
    char name[ARC_TILE_NAME_MAX_LEN];
    int  order;
} arc_tile_table_entry;

typedef struct arc_tile_table {
    arc_tile_table_entry outdoor_flippable[ARC_TILE_TABLE_MAX_ENTRIES];
    uint8_t              outdoor_flippable_count;

    arc_tile_table_entry outdoor_nonflippable[ARC_TILE_TABLE_MAX_ENTRIES];
    uint8_t              outdoor_nonflippable_count;

    arc_tile_table_entry indoor_flippable[ARC_TILE_TABLE_MAX_ENTRIES];
    uint8_t              indoor_flippable_count;

    arc_tile_table_entry indoor_nonflippable[ARC_TILE_TABLE_MAX_ENTRIES];
    uint8_t              indoor_nonflippable_count;
} arc_tile_table;

/* Initialize an arc_tile_table from a parsed .mes structure (e.g. art\tile\tilename.mes).
 * Returns ARC_FMT_OK on success, ARC_FMT_EINVAL on NULL arguments. */
int arc_tile_table_init_from_mes(arc_tile_table *table, const arc_mes *mes);

/* Implementation of arc_tile_name_lookup_fn using an arc_tile_table as user context. */
int arc_tile_table_lookup(void *user,
                          uint8_t tile_type,
                          uint8_t flippable,
                          uint8_t num,
                          arc_tile_name_info *out);

/* ---- In-memory facade name table helper (no VFS dependency) ---------------- */

#define ARC_FACADE_TABLE_MAX_ENTRIES 512
#define ARC_FACADE_NAME_MAX_LEN      64
#define ARC_FACADE_PATH_MAX_LEN      (sizeof("art\\facade\\.art") + ARC_FACADE_NAME_MAX_LEN)

typedef struct arc_facade_table {
    char    names[ARC_FACADE_TABLE_MAX_ENTRIES][ARC_FACADE_NAME_MAX_LEN];
    uint8_t present[ARC_FACADE_TABLE_MAX_ENTRIES];
    size_t  count;
} arc_facade_table;

/* Initialize an arc_facade_table from a parsed .mes structure (e.g. art\facade\facadename.mes).
 * Returns ARC_FMT_OK on success, ARC_FMT_EINVAL on NULL arguments. */
int arc_facade_table_init_from_mes(arc_facade_table *table, const arc_mes *mes);

/* Implementation of arc_facade_name_lookup_fn using an arc_facade_table as user context. */
int arc_facade_table_lookup(void *user,
                            uint16_t facade_number,
                            arc_facade_name_info *out);

/* ---- Unified tile and facade key dispatch (B-098 / D-111) ------------------ */

typedef struct arc_tile_tables {
    const arc_tile_table   *tile_table;
    const arc_facade_table *facade_table;
    uint32_t               *frame_out; /* optional, may be NULL */
} arc_tile_tables;

/* Dispatch raw tile word to art key:
 *   type 0  -> tile key (art\tile\...)
 *   type 11 -> facade key (art\facade\...) (+ frame index)
 *   anything else -> ARC_FMT_EINVAL
 *
 * Populates `out` with canonical art key.
 * On success, returns:
 *   For type 0: ARC_FMT_OK (0).
 *   For type 11: frame index (0..1023) (>= 0).
 * If tables != NULL && tables->frame_out != NULL, *tables->frame_out is also populated
 * with the frame index (aid.raw_frame & 7 for type 0, aid.frame for type 11).
 * On error, returns negative error code (ARC_FMT_EINVAL, ARC_FMT_ERANGE, ARC_FMT_ENOENT). */
int arc_tile_resolve_key(uint32_t raw,
                         const arc_tile_tables *tables,
                         char *out,
                         size_t cap);

/* Extended resolver with explicit frame_out pointer */
int arc_tile_resolve_key_ex(uint32_t raw,
                            const arc_tile_tables *tables,
                            char *out,
                            size_t cap,
                            uint32_t *frame_out);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_ART_TILEAID_H */
