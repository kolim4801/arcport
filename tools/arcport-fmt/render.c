/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Headless real map rendering and census tooling (B-099, D-113). See render.h. */
#include "render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art/artres.h"
#include "art/tileres.h"
#include "core/compositor.h"
#include "core/png.h"
#include "map/maploader.h"
#include "map/mapscene.h"
#include "map/mapscene_vfs.h"
#include "map/mapsource_vfs.h"

typedef struct {
    uint64_t tiles_queried;
    uint64_t tiles_culled;
    uint64_t tile_sprites_drawn;
    uint64_t fallback_draws;
    uint64_t distinct_arts;
    uint64_t distinct_overflow;
    double   nonblack_fraction;
    uint64_t checksum;
    uint64_t objects_drawn;
    uint64_t objects_culled;
    uint64_t objects_skipped;
    uint64_t object_fallbacks;
    uint64_t object_fallbacks_parse;
    uint64_t objects_overflow;
    uint64_t objects_field_error;
} render_result;

static uint64_t fnv1a64_surface(const arc_surface *surf)
{
    if (!surf || !surf->px || surf->w <= 0 || surf->h <= 0) { return 0; }
    uint64_t h = 14695981039346656037ULL;
    const uint8_t *bytes = (const uint8_t *)surf->px;
    size_t total_bytes = (size_t)surf->w * (size_t)surf->h * sizeof(uint32_t);
    for (size_t i = 0; i < total_bytes; i++) {
        h ^= (uint64_t)bytes[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static double compute_nonblack_fraction(const arc_surface *surf)
{
    if (!surf || !surf->px || surf->w <= 0 || surf->h <= 0) { return 0.0; }
    size_t total_px = (size_t)surf->w * (size_t)surf->h;
    size_t nonblack = 0;
    for (size_t i = 0; i < total_px; i++) {
        if ((surf->px[i] & 0x00FFFFFFu) != 0) {
            nonblack++;
        }
    }
    return (double)nonblack / (double)total_px;
}

static int render_map_dir(arc_vfs *v,
                          const char *map_dir,
                          int surf_w,
                          int surf_h,
                          int has_center,
                          int center_tx,
                          int center_ty,
                          int include_objects,
                          const char *out_png,
                          render_result *res_out)
{
    if (!v || !map_dir || surf_w <= 0 || surf_h <= 0 || !res_out) {
        return -1;
    }
    memset(res_out, 0, sizeof *res_out);

    arc_real_map_vfs_scene rms_vfs;
    if (arc_real_map_vfs_scene_open(&rms_vfs, v, map_dir,
                                    surf_w, surf_h,
                                    has_center, center_tx, center_ty,
                                    include_objects) != 0) {
        fprintf(stderr, "arcport-fmt render: failed to initialize map scene (check tile and facade tables or view bounds)\n");
        return -1;
    }

    uint32_t *px = (uint32_t *)calloc((size_t)surf_w * (size_t)surf_h, sizeof(uint32_t));
    if (!px) {
        arc_real_map_vfs_scene_close(&rms_vfs);
        return -1;
    }

    arc_surface surf;
    arc_surface_init(&surf, px, surf_w, surf_h);

    int rc = arc_real_map_scene_render(&rms_vfs.rms, &surf);
    if (rc != 0) {
        fprintf(stderr, "arcport-fmt render: render failed (%s, code %d)\n",
                rc == ARC_FMT_ERANGE ? "view exceeds live-sector capacity" : "render error",
                rc);
        free(px);
        arc_real_map_vfs_scene_close(&rms_vfs);
        return -1;
    }

    arc_scene_stats stats;
    arc_real_map_scene_get_stats(&rms_vfs.rms, &stats);

    res_out->tiles_queried          = stats.tiles_queried;
    res_out->tiles_culled           = stats.tiles_culled;
    res_out->tile_sprites_drawn     = stats.tile_sprites_drawn;
    res_out->fallback_draws         = stats.fallback_draws;
    res_out->distinct_arts          = stats.last_frame_distinct_arts;
    res_out->distinct_overflow      = stats.last_frame_distinct_overflow;
    res_out->nonblack_fraction      = compute_nonblack_fraction(&surf);
    res_out->checksum               = fnv1a64_surface(&surf);
    res_out->objects_drawn          = stats.objects_drawn;
    res_out->objects_culled         = stats.objects_culled;
    res_out->objects_skipped        = stats.objects_skipped;
    res_out->object_fallbacks       = stats.object_fallbacks;
    res_out->object_fallbacks_parse = stats.object_fallbacks_parse;
    res_out->objects_overflow       = stats.objects_overflow;
    res_out->objects_field_error    = stats.objects_field_error;

    if (out_png) {
        if (arc_png_write_argb(out_png, surf.px, surf_w, surf_h) != 0) {
            fprintf(stderr, "arcport-fmt render: failed to write PNG output\n");
            free(px);
            arc_real_map_vfs_scene_close(&rms_vfs);
            return -1;
        }
    }

    free(px);
    arc_real_map_vfs_scene_close(&rms_vfs);
    return 0;
}

int arc_fmt_cmd_render(arc_vfs *v, const arc_render_opts *opts)
{
    if (!v || !opts) { return 1; }

    arc_map_vfs_list ml;
    if (arc_map_vfs_list_maps(v, &ml) != 0) {
        fprintf(stderr, "arcport-fmt render: failed to collect maps\n");
        return 1;
    }

    if (opts->map_index >= ml.count) {
        fprintf(stderr, "arcport-fmt render: map-index %zu out of range (total maps: %zu)\n",
                opts->map_index, ml.count);
        arc_map_vfs_list_free(&ml);
        return 1;
    }

    int surf_w = opts->surf_w > 0 ? opts->surf_w : 960;
    int surf_h = opts->surf_h > 0 ? opts->surf_h : 600;

    render_result res;
    int rc = render_map_dir(v, ml.entries[opts->map_index].map_dir,
                            surf_w, surf_h,
                            opts->has_center, opts->center_tx, opts->center_ty,
                            opts->include_objects,
                            opts->out_png, &res);
    arc_map_vfs_list_free(&ml);

    if (rc != 0) {
        fprintf(stderr, "arcport-fmt render: failed to render map index %zu\n", opts->map_index);
        return 1;
    }

    if (opts->include_objects) {
        printf("render: map_index=%zu dims=%dx%d tiles_queried=%llu tiles_culled=%llu tile_sprites_drawn=%llu fallback_draws=%llu distinct_arts=%llu distinct_overflow=%llu nonblack_fraction=%.6f checksum=0x%016llx objects_drawn=%llu objects_culled=%llu objects_skipped=%llu object_fallbacks=%llu object_fallbacks_parse=%llu objects_overflow=%llu objects_field_error=%llu\n",
               opts->map_index,
               surf_w, surf_h,
               (unsigned long long)res.tiles_queried,
               (unsigned long long)res.tiles_culled,
               (unsigned long long)res.tile_sprites_drawn,
               (unsigned long long)res.fallback_draws,
               (unsigned long long)res.distinct_arts,
               (unsigned long long)res.distinct_overflow,
               res.nonblack_fraction,
               (unsigned long long)res.checksum,
               (unsigned long long)res.objects_drawn,
               (unsigned long long)res.objects_culled,
               (unsigned long long)res.objects_skipped,
               (unsigned long long)res.object_fallbacks,
               (unsigned long long)res.object_fallbacks_parse,
               (unsigned long long)res.objects_overflow,
               (unsigned long long)res.objects_field_error);
    } else {
        printf("render: map_index=%zu dims=%dx%d tiles_queried=%llu tiles_culled=%llu tile_sprites_drawn=%llu fallback_draws=%llu distinct_arts=%llu distinct_overflow=%llu nonblack_fraction=%.6f checksum=0x%016llx\n",
               opts->map_index,
               surf_w, surf_h,
               (unsigned long long)res.tiles_queried,
               (unsigned long long)res.tiles_culled,
               (unsigned long long)res.tile_sprites_drawn,
               (unsigned long long)res.fallback_draws,
               (unsigned long long)res.distinct_arts,
               (unsigned long long)res.distinct_overflow,
               res.nonblack_fraction,
               (unsigned long long)res.checksum);
    }
    return 0;
}

int arc_fmt_census_render_ex(arc_vfs *v, int include_objects)
{
    if (!v) { return 1; }

    arc_map_vfs_list ml;
    if (arc_map_vfs_list_maps(v, &ml) != 0) {
        fprintf(stderr, "census render: failed to collect maps\n");
        return 1;
    }

    const int surf_w = 960;
    const int surf_h = 600;

    size_t   maps_rendered         = 0;
    uint64_t sum_tiles_culled      = 0;
    uint64_t sum_fallback_draws    = 0;
    uint64_t sum_distinct_overflow = 0;
    uint64_t sum_objects_drawn          = 0;
    uint64_t sum_objects_culled         = 0;
    uint64_t sum_objects_skipped        = 0;
    uint64_t sum_object_fallbacks       = 0;
    uint64_t sum_object_fallbacks_parse = 0;
    uint64_t sum_objects_overflow       = 0;
    uint64_t sum_objects_field_error    = 0;
    size_t   maps_with_fallbacks        = 0;
    size_t   maps_blank                 = 0;
    double   min_nonblack               = 1.0;
    double   max_nonblack               = 0.0;

    for (size_t mi = 0; mi < ml.count; mi++) {
        render_result res;
        int rc = render_map_dir(v, ml.entries[mi].map_dir,
                                surf_w, surf_h,
                                0, 0, 0,
                                include_objects,
                                NULL, &res);
        if (rc != 0) {
            fprintf(stderr, "census render: failed to load or render map index %zu\n", mi);
            arc_map_vfs_list_free(&ml);
            return 1;
        }

        if (include_objects) {
            printf("census render: map_index=%zu dims=%dx%d tiles_queried=%llu tiles_culled=%llu tile_sprites_drawn=%llu fallback_draws=%llu distinct_arts=%llu distinct_overflow=%llu nonblack_fraction=%.6f checksum=0x%016llx objects_drawn=%llu objects_culled=%llu objects_skipped=%llu object_fallbacks=%llu object_fallbacks_parse=%llu objects_overflow=%llu objects_field_error=%llu\n",
                   mi,
                   surf_w, surf_h,
                   (unsigned long long)res.tiles_queried,
                   (unsigned long long)res.tiles_culled,
                   (unsigned long long)res.tile_sprites_drawn,
                   (unsigned long long)res.fallback_draws,
                   (unsigned long long)res.distinct_arts,
                   (unsigned long long)res.distinct_overflow,
                   res.nonblack_fraction,
                   (unsigned long long)res.checksum,
                   (unsigned long long)res.objects_drawn,
                   (unsigned long long)res.objects_culled,
                   (unsigned long long)res.objects_skipped,
                   (unsigned long long)res.object_fallbacks,
                   (unsigned long long)res.object_fallbacks_parse,
                   (unsigned long long)res.objects_overflow,
                   (unsigned long long)res.objects_field_error);
        } else {
            printf("census render: map_index=%zu dims=%dx%d tiles_queried=%llu tiles_culled=%llu tile_sprites_drawn=%llu fallback_draws=%llu distinct_arts=%llu distinct_overflow=%llu nonblack_fraction=%.6f checksum=0x%016llx\n",
                   mi,
                   surf_w, surf_h,
                   (unsigned long long)res.tiles_queried,
                   (unsigned long long)res.tiles_culled,
                   (unsigned long long)res.tile_sprites_drawn,
                   (unsigned long long)res.fallback_draws,
                   (unsigned long long)res.distinct_arts,
                   (unsigned long long)res.distinct_overflow,
                   res.nonblack_fraction,
                   (unsigned long long)res.checksum);
        }

        maps_rendered++;
        sum_tiles_culled += res.tiles_culled;
        sum_fallback_draws += res.fallback_draws;
        sum_distinct_overflow += res.distinct_overflow;
        sum_objects_drawn += res.objects_drawn;
        sum_objects_culled += res.objects_culled;
        sum_objects_skipped += res.objects_skipped;
        sum_object_fallbacks += res.object_fallbacks;
        sum_object_fallbacks_parse += res.object_fallbacks_parse;
        sum_objects_overflow += res.objects_overflow;
        sum_objects_field_error += res.objects_field_error;
        if (res.fallback_draws > 0) {
            maps_with_fallbacks++;
        }
        if (res.nonblack_fraction < 0.01) {
            maps_blank++;
        }
        if (res.nonblack_fraction < min_nonblack) {
            min_nonblack = res.nonblack_fraction;
        }
        if (res.nonblack_fraction > max_nonblack) {
            max_nonblack = res.nonblack_fraction;
        }
    }

    arc_map_vfs_list_free(&ml);

    if (maps_rendered == 0) {
        min_nonblack = 0.0;
    }

    if (include_objects) {
        printf("census render totals: maps_rendered=%zu sum_tiles_culled=%llu sum_fallback_draws=%llu sum_distinct_overflow=%llu maps_with_fallbacks=%zu maps_blank=%zu min_nonblack=%.6f max_nonblack=%.6f sum_objects_drawn=%llu sum_objects_culled=%llu sum_objects_skipped=%llu sum_object_fallbacks=%llu sum_object_fallbacks_parse=%llu sum_objects_overflow=%llu sum_objects_field_error=%llu\n",
               maps_rendered,
               (unsigned long long)sum_tiles_culled,
               (unsigned long long)sum_fallback_draws,
               (unsigned long long)sum_distinct_overflow,
               maps_with_fallbacks,
               maps_blank,
               min_nonblack,
               max_nonblack,
               (unsigned long long)sum_objects_drawn,
               (unsigned long long)sum_objects_culled,
               (unsigned long long)sum_objects_skipped,
               (unsigned long long)sum_object_fallbacks,
               (unsigned long long)sum_object_fallbacks_parse,
               (unsigned long long)sum_objects_overflow,
               (unsigned long long)sum_objects_field_error);
    } else {
        printf("census render totals: maps_rendered=%zu sum_tiles_culled=%llu sum_fallback_draws=%llu sum_distinct_overflow=%llu maps_with_fallbacks=%zu maps_blank=%zu min_nonblack=%.6f max_nonblack=%.6f\n",
               maps_rendered,
               (unsigned long long)sum_tiles_culled,
               (unsigned long long)sum_fallback_draws,
               (unsigned long long)sum_distinct_overflow,
               maps_with_fallbacks,
               maps_blank,
               min_nonblack,
               max_nonblack);
    }
    return 0;
}

int arc_fmt_census_render(arc_vfs *v)
{
    return arc_fmt_census_render_ex(v, 0);
}
