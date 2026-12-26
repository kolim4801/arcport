/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Map coordinate + sector-key helpers (SA-05 §4, SA-10 §4) and the thin "map
 * assembler" that says which files the VFS opens for a map and names the .sec
 * file for a tile/sector (SA-10 §1). Integer-only, bit-identical across arches
 * (D-026). MS-KEY is now SETTLED by B-061 (fmt-mob-sec.md §13): a 64-bit
 * sector-grid key, shift 26, 26-bit X; the helpers below encode exactly that
 * (the earlier 32-vs-64 width / grid-vs-tile question is closed, B-064(d)). */
#ifndef ARCPORT_FMT_MAPKEY_H
#define ARCPORT_FMT_MAPKEY_H

#include <stddef.h>
#include <stdint.h>

#define ARC_SECTOR_SIDE   64u          /* tiles per sector edge (SA-05 §2)       */
#define ARC_SECTOR_X_BITS 26u          /* sector-key X field width (SA-05 §4.2)  */
#define ARC_SECTOR_X_MASK ((uint64_t)0x3FFFFFFu)

/* --- tile LOCATION: 64-bit (Y<<32)|X (SA-05 §4.1 / SA-10 §4.1) --- */
static inline uint64_t arc_loc_make(uint32_t x, uint32_t y)
{
    return ((uint64_t)y << 32) | (uint64_t)x;
}
static inline uint32_t arc_loc_x(uint64_t loc) { return (uint32_t)(loc & 0xFFFFFFFFu); }
static inline uint32_t arc_loc_y(uint64_t loc) { return (uint32_t)(loc >> 32); }

/* --- sector grid: tile>>6, origin tile = sector<<6 (SA-05 §2) --- */
static inline uint32_t arc_tile_to_sector(uint32_t tile) { return tile >> 6; }
static inline uint32_t arc_sector_origin_tile(uint32_t sector) { return sector << 6; }

/* --- sector key: (sectorY<<26)|(sectorX & 0x3FFFFFF) (SA-05 §4.2, MS-KEY) --- *
 * MS-KEY is SETTLED by B-061 (fmt-mob-sec.md §13): a 64-bit key over sector-grid
 * coords, shift 26, 26-bit X. The real install has 622/2095 keys exceeding u32
 * (so the field is 64-bit, not 32) and every .sec filename is the numeric packed
 * sector-grid key (max sx=1754, sy=1889). This is exactly the packing below;
 * callers stay behind the helpers. */
static inline uint64_t arc_sector_key(uint32_t sector_x, uint32_t sector_y)
{
    return ((uint64_t)sector_y << ARC_SECTOR_X_BITS) | ((uint64_t)sector_x & ARC_SECTOR_X_MASK);
}
static inline uint64_t arc_sector_key_from_tile(uint32_t tile_x, uint32_t tile_y)
{
    return arc_sector_key(arc_tile_to_sector(tile_x), arc_tile_to_sector(tile_y));
}
static inline void arc_sector_key_unpack(uint64_t key, uint32_t *sector_x, uint32_t *sector_y)
{
    if (sector_x) { *sector_x = (uint32_t)(key & ARC_SECTOR_X_MASK); }
    if (sector_y) { *sector_y = (uint32_t)(key >> ARC_SECTOR_X_BITS); }
}

/* Number of sectors spanning `limit` tiles (ceil(limit/64)) (SA-10 §4.2). */
static inline uint32_t arc_sector_span(uint64_t limit_tiles)
{
    return (uint32_t)((limit_tiles + (ARC_SECTOR_SIDE - 1)) / ARC_SECTOR_SIDE);
}

/* The fixed per-map files the VFS opens (SA-10 §1). */
typedef enum {
    ARC_MAP_FILE_TERRAIN,   /* terrain.tdf  */
    ARC_MAP_FILE_PRP,       /* map.prp      */
    ARC_MAP_FILE_JMP,       /* map.jmp      */
    ARC_MAP_FILE_SBF,       /* map.sbf      */
    ARC_MAP_FILE_STARTLOC,  /* startloc.txt */
    ARC_MAP_FILE_MAPINFO,   /* mapinfo.txt  */
} arc_map_file;

/* Write "<map_dir>\\<name>" for a fixed map file into out (backslash-joined, the
 * VFS key convention). Returns 0 on success, -1 on a bad arg / overflow. */
int arc_map_file_path(const char *map_dir, arc_map_file which, char *out, size_t outlen);

/* Write "<map_dir>\\<decimalKey>.sec" for the sector containing tile (tx,ty).
 * Returns 0 on success, -1 on a bad arg / overflow. */
int arc_map_sector_path_tile(const char *map_dir, uint32_t tx, uint32_t ty,
                             char *out, size_t outlen);
/* Same, from a sector-grid coordinate. */
int arc_map_sector_path(const char *map_dir, uint32_t sx, uint32_t sy,
                        char *out, size_t outlen);

#endif /* ARCPORT_FMT_MAPKEY_H */
