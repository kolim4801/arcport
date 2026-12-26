/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Terrain + map-assembly readers (SA-10, docs/spec/fmt-terrain-map.md), B-011.
 *
 * Covers the small map-level files the VFS opens for a map:
 *   - map.prp     (§2) 24-byte properties struct
 *   - terrain.tdf (§3) the sector/tile terrain grid, TWO header forms behind a
 *                  first-bytes probe (TM-TDFVER): vleon1 per-sector 16-bit
 *                  pointers under a sentinel-double header, or ArcNET per-tile
 *                  u16 grid under a 1.2f float-version header
 *   - map.sbf     (§4.3) blocked-sector list (u32 count + u64 keys)
 *   - map.jmp     (§5) jump points — 32-B record settled by B-061 (§11); the
 *                  field order within it is unpinned (TM-JMP), so only a size
 *                  probe is offered (cross-checked against ARC_MAP_JMP_RECORD_SIZE)
 *
 * All readers are views over the caller's decompressed buffer (no allocation,
 * no VFS). zlib-compressed terrain variants are DETECTED and flagged but NOT
 * decoded here (arcfmt stays libc-only, D-044/D-033); the map loader inflates
 * those through the VFS's zlib (D-037). Integer-only, bounds-checked, error
 * codes. The sector-key maths live in mapkey.h. */
#ifndef ARCPORT_FMT_TERRAIN_H
#define ARCPORT_FMT_TERRAIN_H

#include <stddef.h>
#include <stdint.h>

#include "fmt/mapkey.h"

/* ---- map.prp (SA-10 §2) ---- */
typedef struct {
    uint32_t base_terrain_type;
    uint32_t stamp;           /* ArcNET "Unused"; preserve verbatim             */
    uint64_t limit_x;         /* map width in tiles  (== sectorCols*64)          */
    uint64_t limit_y;         /* map height in tiles (== sectorRows*64)          */
} arc_map_prp;

/* Parse the 24-byte struct. Returns ARC_FMT_OK, or ARC_FMT_ETRUNC if len < 24. */
int arc_map_prp_parse(const uint8_t *buf, size_t len, arc_map_prp *out);

/* ---- terrain.tdf (SA-10 §3) ---- */
typedef enum {
    ARC_TDF_UNKNOWN = 0,
    ARC_TDF_VLEON1,           /* per-sector 16-bit pointers (§3.1)               */
    ARC_TDF_ARCNET,           /* per-tile u16 grid (§3.3)                        */
} arc_tdf_form;

typedef enum {
    ARC_TDF_MODE_NONE = 0,
    ARC_TDF_MODE_NOPTR,       /* vleon1 1.1f sentinel: no pointer array          */
    ARC_TDF_MODE_SIMPLE,      /* vleon1 1.2f sentinel: raw u16[cols*rows]        */
    ARC_TDF_MODE_COMPRESSED,  /* vleon1 0x1_3F99999A: per-column zlib (not decoded) */
} arc_tdf_mode;

typedef struct {
    arc_tdf_form form;
    arc_tdf_mode mode;        /* vleon1 only                                     */
    uint32_t     flags;       /* ArcNET only (bit0 = per-row zlib)               */
    uint64_t     cols, rows;  /* vleon1: sector grid; ArcNET: tile width/height  */
    uint32_t     base_terrain_type;
    size_t       grid_off;    /* offset of the u16 array (0 if none)             */
    int          grid_raw;    /* 1 when a raw u16[cols*rows] sits at grid_off    */
    size_t       grid_count;  /* u16 entries when grid_raw (cols*rows)           */
    const uint8_t *buf;
    size_t         len;
} arc_tdf;

/* Probe the first bytes to choose a form (TM-TDFVER). Returns ARC_TDF_UNKNOWN
 * when the version/sentinel word is not recognised. */
arc_tdf_form arc_tdf_detect(const uint8_t *buf, size_t len);

/* Parse the header of either form into a view over `buf`. Returns ARC_FMT_OK
 * when the header parses (even if a raw grid is absent/compressed: form+mode are
 * still filled); ARC_FMT_EMAGIC for an unrecognised header; ARC_FMT_ETRUNC when
 * the header or a declared raw grid runs past the buffer. */
int arc_tdf_parse(const uint8_t *buf, size_t len, arc_tdf *out);

/* Decoded SectorPointer (vleon1 §3.1): FFFFFTTTTTMMMMII (LSB->MSB). */
typedef struct {
    unsigned index;            /* bits 0-1  : tile-set sub-index                 */
    unsigned mixed;            /* bits 2-5  : blend/transition selector (0..14)  */
    unsigned to_terrain;       /* bits 6-10 : destination terrain (0..18)        */
    unsigned from_terrain;     /* bits 11-15: source terrain (0..18)             */
} arc_tdf_pointer;
void arc_tdf_decode_pointer(uint16_t v, arc_tdf_pointer *out);

/* Raw u16 at linear index (for a grid_raw tdf). Returns 0 if out of range. */
uint16_t arc_tdf_raw_at(const arc_tdf *t, size_t index);
/* Decoded vleon1 SectorPointer at sector (sx,sy) (grid_raw vleon1 only). */
int arc_tdf_pointer_at(const arc_tdf *t, uint32_t sx, uint32_t sy, arc_tdf_pointer *out);

/* ---- map.sbf (SA-10 §4.3) ---- */
typedef struct {
    const uint8_t *buf;
    size_t         len;
    uint32_t       count;
    size_t         keys_off;
} arc_map_sbf;

/* u32 count + count * u64 sector keys. Returns ARC_FMT_ETRUNC when short. */
int      arc_map_sbf_parse(const uint8_t *buf, size_t len, arc_map_sbf *out);
uint64_t arc_map_sbf_key_at(const arc_map_sbf *s, uint32_t i);  /* 0 if out of range */

/* ---- map.jmp (SA-10 §5) ---- *
 * B-061 (§11) SETTLES the record SIZE at 32 bytes (125 files, 1 distinct size);
 * the internal field order within those 32 B is still unpinned (TM-JMP, B-068). */
#define ARC_MAP_JMP_RECORD_SIZE 32u    /* settled by B-061 (§11); fields → TM-JMP */

typedef struct {
    size_t   len;
    uint32_t count;            /* leading u32 (assumed record count)             */
    size_t   record_size;      /* inferred (len-4)/count when it divides evenly  */
    int      record_size_known;
    int      record_size_is_settled; /* inferred size == ARC_MAP_JMP_RECORD_SIZE */
} arc_map_jmp_info;

/* Best-effort probe: reads the leading u32 as a count and, if (len-4) divides
 * evenly, reports the inferred per-record size for the B-061 census and flags
 * whether it matches the settled 32-B record (record_size_is_settled). Never
 * interprets record fields (layout is TM-JMP). ARC_FMT_ETRUNC if len < 4. */
int arc_map_jmp_probe(const uint8_t *buf, size_t len, arc_map_jmp_info *out);

#endif /* ARCPORT_FMT_TERRAIN_H */
