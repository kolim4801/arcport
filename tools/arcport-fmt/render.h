/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Headless real map rendering and census tooling (B-099, D-113). */
#ifndef ARCPORT_FMT_RENDER_H
#define ARCPORT_FMT_RENDER_H

#include <stddef.h>
#include "vfs/vfs.h"

typedef struct {
    size_t      map_index;
    int         has_center;
    int         center_tx;
    int         center_ty;
    int         surf_w;
    int         surf_h;
    const char *out_png;
    int         include_objects; /* B-100: 1 to draw object sprites over ground */
} arc_render_opts;

/* Render one map by index:
 *   arcport-fmt render <install_dir> --map-index N [--center tx,ty] [--size WxH] [--objects] [--out file.png]
 * Prints one aggregate line:
 *   render: map_index=%zu dims=%dx%d tiles_queried=%llu tiles_culled=%llu tile_sprites_drawn=%llu fallback_draws=%llu distinct_arts=%llu distinct_overflow=%llu nonblack_fraction=%.6f checksum=0x%016llx [objects_drawn=%llu objects_culled=%llu objects_skipped=%llu object_fallbacks=%llu]
 * Returns 0 on success, nonzero on error. */
int arc_fmt_cmd_render(arc_vfs *v, const arc_render_opts *opts);

/* Render every map once at its center with fixed size (960x600):
 *   arcport-fmt census render <install_dir> [--objects]
 * Returns 0 on success, nonzero on error. */
int arc_fmt_census_render(arc_vfs *v);
int arc_fmt_census_render_ex(arc_vfs *v, int include_objects);

#endif /* ARCPORT_FMT_RENDER_H */
