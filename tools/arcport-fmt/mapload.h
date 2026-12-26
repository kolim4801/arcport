/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_FMT_MAPLOAD_H
#define ARCPORT_FMT_MAPLOAD_H

#include <stddef.h>
#include "vfs/vfs.h"

/* Error code histogram: codes 0 (ok), load_fail, -1..-11 (standard), and other negative */
typedef struct {
    size_t ok;
    size_t load_fail;
    size_t err[12]; /* index 1..11 maps to error codes -1..-11 */
    size_t err_other;
} mapload_err_tally;

static inline void mapload_tally_err(mapload_err_tally *et, int code)
{
    if (code == 0) {
        et->ok++;
    } else if (code < 0 && code >= -11) {
        et->err[-code]++;
    } else {
        et->err_other++;
    }
}

static inline void mapload_tally_sector_failure(mapload_err_tally *et, int code)
{
    if (code == 0) {
        et->load_fail++;
    } else if (code < 0 && code >= -11) {
        et->err[-code]++;
    } else {
        et->err_other++;
    }
}

static inline size_t mapload_total_errors(const mapload_err_tally *et)
{
    size_t sum = et->load_fail;
    for (int i = 1; i <= 11; i++) { sum += et->err[i]; }
    sum += et->err_other;
    return sum;
}

typedef struct {
    char  *map_dir;    /* e.g. "maps\\testmap" */
    char **prp_paths;
    size_t prp_count, prp_cap;
    char **sec_paths;
    size_t sec_count, sec_cap;
    char **mob_paths;
    size_t mob_count, mob_cap;
} map_entry;

typedef struct {
    map_entry *maps;
    size_t     count, cap;
    int        failed;
    size_t     outside_prp;
    size_t     outside_sec;
    size_t     outside_mob;
    size_t     stray_maps_prp;
    size_t     stray_maps_sec;
    size_t     stray_maps_mob;
} map_collector;

/* Collect all maps under maps\\ and sort them deterministically by map_dir.
 * Returns 0 on success, nonzero on error. */
int mapload_collect_maps(arc_vfs *v, map_collector *out);

/* Free resources allocated by mapload_collect_maps. */
void mapload_collector_free(map_collector *mc);

int census_mapload(arc_vfs *v);

#endif /* ARCPORT_FMT_MAPLOAD_H */
