/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Real art resolver for map scene ground tiles and facades (B-099, D-113).
 * See src/art/tileres.h. */
#include "art/tileres.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/mes.h"

static int probe_exists(const arc_map_source *src, const char *path)
{
    if (!src || !path) { return 0; }
    if (src->exists) {
        int e = src->exists(src->ctx, path);
        if (e >= 0) { return e; }
    }
    if (src->read) {
        void *data = NULL;
        size_t size = 0;
        if (src->read(src->ctx, path, &data, &size) == 0) {
            free(data);
            return 1;
        }
    }
    return 0;
}

static int read_mes_table(const arc_map_source *src,
                          const char *p1,
                          const char *p2,
                          arc_mes **out_mes)
{
    if (!src || !src->read || !out_mes) { return -1; }
    *out_mes = NULL;

    void *data = NULL;
    size_t size = 0;
    if (src->read(src->ctx, p1, &data, &size) != 0) {
        if (!p2 || src->read(src->ctx, p2, &data, &size) != 0) {
            return -1;
        }
    }

    int err = 0;
    arc_mes *mes = arc_mes_parse((const uint8_t *)data, size, &err);
    free(data);
    if (!mes) { return -1; }
    *out_mes = mes;
    return 0;
}

int arc_tileres_init(arc_tileres *tr, arc_map_source src)
{
    if (!tr) { return -1; }
    memset(tr, 0, sizeof *tr);
    tr->src = src;

    arc_mes *tmes = NULL;
    if (read_mes_table(&src, "art\\tile\\tilename.mes", "art/tile/tilename.mes", &tmes) == 0) {
        if (arc_tile_table_init_from_mes(&tr->tile_table, tmes) == ARC_FMT_OK) {
            tr->tile_table_loaded = 1;
        }
        arc_mes_free(tmes);
    }
    if (!tr->tile_table_loaded) {
        arc_tileres_destroy(tr);
        return -1;
    }

    arc_mes *fmes = NULL;
    if (read_mes_table(&src, "art\\facade\\facadename.mes", "art/facade/facadename.mes", &fmes) == 0) {
        if (arc_facade_table_init_from_mes(&tr->facade_table, fmes) == ARC_FMT_OK) {
            tr->facade_table_loaded = 1;
        }
        arc_mes_free(fmes);
    }
    if (!tr->facade_table_loaded) {
        arc_tileres_destroy(tr);
        return -1;
    }

    tr->tables.tile_table   = &tr->tile_table;
    tr->tables.facade_table = &tr->facade_table;
    tr->tables.frame_out    = NULL;
    return 0;
}

void arc_tileres_destroy(arc_tileres *tr)
{
    if (!tr) { return; }
    memset(tr, 0, sizeof *tr);
}

arc_tileres *arc_tileres_new(arc_map_source src)
{
    arc_tileres *tr = (arc_tileres *)calloc(1, sizeof *tr);
    if (!tr) { return NULL; }
    if (arc_tileres_init(tr, src) != 0) {
        free(tr);
        return NULL;
    }
    return tr;
}

void arc_tileres_free(arc_tileres *tr)
{
    if (!tr) { return; }
    arc_tileres_destroy(tr);
    free(tr);
}

int arc_tileres_resolve_art(void *ctx,
                            arc_scene_art_kind kind,
                            uint32_t id,
                            char *path_out,
                            size_t path_cap,
                            uint32_t *frame_out,
                            uint32_t *rotation_out)
{
    arc_tileres *tr = (arc_tileres *)ctx;
    if (rotation_out) { *rotation_out = 0; }
    if (!tr || !path_out || path_cap == 0) { return -1; }

    /* Objects and players keep the current fallback swatch behaviour */
    if (kind != ARC_SCENE_ART_TILE) {
        return -1;
    }

    uint8_t type = (uint8_t)((id >> ARC_TILE_AID_TYPE_SHIFT) & ARC_TILE_AID_TYPE_MASK);

    if (type == ARC_AID_TYPE_TILE) {
        if (!tr->tile_table_loaded) { return -1; }

        arc_tile_aid aid;
        if (arc_tile_aid_decode(id, &aid) != ARC_FMT_OK) {
            return -1;
        }

        /* 1. Try canonical primary key */
        int rc = arc_tile_aid_build_key(&aid,
                                        arc_tile_table_lookup,
                                        &tr->tile_table,
                                        path_out,
                                        path_cap);
        if (rc == ARC_FMT_OK && probe_exists(&tr->src, path_out)) {
            if (frame_out) { *frame_out = 0; }
            return 0;
        }

        /* 2. Fallback chain in order: alternate edge first, then inverse pair, then base names */
        static const arc_tile_fallback_mode fallbacks[] = {
            ARC_TILE_FALLBACK_ALTERNATE_EDGE,
            ARC_TILE_FALLBACK_INVERSE_PAIR,
            ARC_TILE_FALLBACK_BASE_NAME1,
            ARC_TILE_FALLBACK_BASE_NAME2
        };
        const size_t num_fallbacks = sizeof(fallbacks) / sizeof(fallbacks[0]);

        for (size_t i = 0; i < num_fallbacks; i++) {
            rc = arc_tile_aid_build_fallback_key(&aid,
                                                 arc_tile_table_lookup,
                                                 &tr->tile_table,
                                                 fallbacks[i],
                                                 path_out,
                                                 path_cap);
            if (rc == ARC_FMT_OK && probe_exists(&tr->src, path_out)) {
                if (frame_out) { *frame_out = 0; }
                return 0;
            }
        }

        return -1;
    } else if (type == ARC_AID_TYPE_FACADE) {
        if (!tr->facade_table_loaded) { return -1; }

        arc_facade_aid faid;
        if (arc_facade_aid_decode(id, &faid) != ARC_FMT_OK) {
            return -1;
        }

        int rc = arc_facade_aid_build_key(&faid,
                                          arc_facade_table_lookup,
                                          &tr->facade_table,
                                          path_out,
                                          path_cap);
        if (rc != ARC_FMT_OK) {
            return -1;
        }

        if (!probe_exists(&tr->src, path_out)) {
            return -1;
        }

        if (frame_out) {
            *frame_out = (uint32_t)faid.frame;
        }
        return 0;
    }

    return -1;
}
