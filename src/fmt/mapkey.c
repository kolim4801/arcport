/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Map assembler path helpers. See mapkey.h. */
#include "fmt/mapkey.h"

#include <stdio.h>

static int join(char *out, size_t outlen, const char *dir, const char *leaf)
{
    if (!out || !dir || outlen == 0) { return -1; }
    int n = snprintf(out, outlen, "%s\\%s", dir, leaf);
    return (n < 0 || (size_t)n >= outlen) ? -1 : 0;
}

int arc_map_file_path(const char *map_dir, arc_map_file which, char *out, size_t outlen)
{
    const char *leaf;
    switch (which) {
    case ARC_MAP_FILE_TERRAIN:  leaf = "terrain.tdf";  break;
    case ARC_MAP_FILE_PRP:      leaf = "map.prp";      break;
    case ARC_MAP_FILE_JMP:      leaf = "map.jmp";      break;
    case ARC_MAP_FILE_SBF:      leaf = "map.sbf";      break;
    case ARC_MAP_FILE_STARTLOC: leaf = "startloc.txt"; break;
    case ARC_MAP_FILE_MAPINFO:  leaf = "mapinfo.txt";  break;
    default: return -1;
    }
    return join(out, outlen, map_dir, leaf);
}

int arc_map_sector_path(const char *map_dir, uint32_t sx, uint32_t sy,
                        char *out, size_t outlen)
{
    char leaf[32];
    unsigned long long key = (unsigned long long)arc_sector_key(sx, sy);
    if (snprintf(leaf, sizeof leaf, "%llu.sec", key) >= (int)sizeof leaf) { return -1; }
    return join(out, outlen, map_dir, leaf);
}

int arc_map_sector_path_tile(const char *map_dir, uint32_t tx, uint32_t ty,
                             char *out, size_t outlen)
{
    return arc_map_sector_path(map_dir, arc_tile_to_sector(tx), arc_tile_to_sector(ty),
                               out, outlen);
}
