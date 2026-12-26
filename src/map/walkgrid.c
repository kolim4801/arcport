/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tile-walkability grid derived at sector-load time (B-106, D-125).
 * See walkgrid.h for the clean-room blocking rule and clean-room sources. */
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "map/walkgrid.h"

/* Grid cap: 1<<24 per edge and 1<<28 tiles keeps the bitset <= 32 MiB on the
 * lean VIM1S target (perf-budget.md) while bounding the words allocation. */
#define ARC_WALK_MAX_DIM  (1u << 24)
#define ARC_WALK_MAX_TILES (1u << 28)

int arc_walk_grid_init(arc_walk_grid *g, uint32_t w, uint32_t h)
{
    if (!g || w == 0 || h == 0 || w > ARC_WALK_MAX_DIM || h > ARC_WALK_MAX_DIM) {
        return -1;
    }
    uint64_t tiles = (uint64_t)w * (uint64_t)h;
    if (tiles > ARC_WALK_MAX_TILES) { return -1; }

    size_t words = (size_t)((tiles + 31u) >> 5);
    g->words = (uint32_t *)calloc(words, sizeof *g->words);
    if (!g->words) { return -1; }

    g->w = w;
    g->h = h;
    arc_walk_grid_clear(g);
    return 0;
}

void arc_walk_grid_free(arc_walk_grid *g)
{
    if (!g) { return; }
    free(g->words);
    g->words = NULL;
    g->w = g->h = 0;
}

void arc_walk_grid_clear(arc_walk_grid *g)
{
    if (!g || !g->words) { return; }
    size_t words = (size_t)((((uint64_t)g->w * g->h) + 31u) >> 5);
    memset(g->words, 0, words * sizeof *g->words);
    g->blocked_tiles = 0;
    g->mask_blocked = 0;
    g->objs_seen = 0;
    g->objs_blocking = 0;
    g->objs_skip_type = 0;
    g->objs_skip_flags = 0;
    g->objs_skip_noloc = 0;
    g->objs_out_of_grid = 0;
    g->objs_field_error = 0;
    g->objs_decode_fail = 0;
}

int arc_walk_obj_blocks(const arc_map_obj_fields *f)
{
    if (!f) { return 0; }
    switch (f->object_type) {
    case ARC_OBJ_TYPE_WALL:
    case ARC_OBJ_TYPE_PORTAL:
    case ARC_OBJ_TYPE_SCENERY:
        break;                          /* static world geometry */
    default:
        return 0;                       /* dynamic/inventory types never bake */
    }
    if (f->object_flags & ARC_WALK_OBJ_FLAGS_NO_BLOCKING) { return 0; }
    return 1;
}

static void grid_set(arc_walk_grid *g, int tx, int ty, uint32_t *counter)
{
    if (tx < 0 || ty < 0 || (uint32_t)tx >= g->w || (uint32_t)ty >= g->h) {
        return;
    }
    uint32_t i = (uint32_t)ty * g->w + (uint32_t)tx;
    uint32_t word = i >> 5, bit = 1u << (i & 31u);
    if (!(g->words[word] & bit)) {
        g->words[word] |= bit;
        g->blocked_tiles++;
        if (counter) { (*counter)++; }
    }
}

void arc_walk_grid_stamp_object(arc_walk_grid *g, const arc_map_obj_fields *f,
                                int tx, int ty)
{
    if (!g || !g->words) { return; }
    g->objs_seen++;
    if (!arc_walk_obj_blocks(f)) {
        /* Attribute the skip to flags or type (rule (b) counters). */
        if (f && (f->object_flags & ARC_WALK_OBJ_FLAGS_NO_BLOCKING) &&
            (f->object_type == ARC_OBJ_TYPE_WALL ||
             f->object_type == ARC_OBJ_TYPE_PORTAL ||
             f->object_type == ARC_OBJ_TYPE_SCENERY)) {
            g->objs_skip_flags++;
        } else {
            g->objs_skip_type++;
        }
        return;
    }
    if (tx < 0 || ty < 0 || (uint32_t)tx >= g->w || (uint32_t)ty >= g->h) {
        g->objs_out_of_grid++;
        return;
    }
    g->objs_blocking++;                 /* every in-grid blocking object ...  */
    grid_set(g, tx, ty, NULL);          /* ... even when the tile was already
                                           blocked (blocked_tiles dedups)     */
}

int arc_walk_grid_stamp_sector_at(arc_walk_grid *g, const arc_sec *s,
                                  arc_proto_registry *protos,
                                  int ox, int oy, int win_ox, int win_oy)
{
    if (!g || !g->words || !s) { return -1; }

    /* (a) SEC §3.8 blocked-tile bitmask + type-11 cliff/architecture facades
     * (`bit 0 == 0` = blocked, D-111). */
    int has_bm = arc_sec_has_blockmask(s);
    int has_tl = arc_sec_has_tiles(s);
    if (has_bm || has_tl) {
        for (unsigned ty = 0; ty < ARC_SEC_SIDE; ty++) {
            for (unsigned tx = 0; tx < ARC_SEC_SIDE; tx++) {
                int blocked = (has_bm && arc_sec_blocked(s, tx, ty));
                if (!blocked && has_tl) {
                    uint32_t tw = arc_sec_tile(s, tx, ty);
                    if ((tw >> 28) == 11u && (tw & 1u) == 0u) {
                        blocked = 1;
                    }
                }
                if (blocked) {
                    grid_set(g, ox + (int)tx, oy + (int)ty, &g->mask_blocked);
                }
            }
        }
    }

    /* (b) blocking objects (Location raw in [0,64) => sector-relative,
     * else map-absolute shifted by walk window origin (win_ox, win_oy)). */
    size_t n = arc_sec_object_count(s);
    size_t sec_len = 0;
    const uint8_t *sec_bytes = arc_sec_bytes(s, &sec_len);

    for (size_t i = 0; i < n; i++) {
        arc_obj obj;
        if (arc_sec_object_at(s, i, &obj) != ARC_FMT_OK) {
            g->objs_decode_fail++;
            continue;
        }
        arc_map_obj_fields fields;
        if (arc_map_resolve_obj_fields(protos, &obj, sec_bytes, sec_len,
                                       &fields) != ARC_FMT_OK) {
            g->objs_field_error++;
            continue;
        }
        if (!fields.location_present) {
            g->objs_seen++;
            g->objs_skip_noloc++;
            continue;
        }
        int tx = fields.tile_x, ty = fields.tile_y;
        if (tx >= 0 && tx < (int)ARC_SEC_SIDE && ty >= 0 && ty < (int)ARC_SEC_SIDE) {
            tx += ox;                   /* sector-relative Location */
            ty += oy;
        } else {
            tx -= win_ox;               /* map-absolute -> window-local */
            ty -= win_oy;
        }
        arc_walk_grid_stamp_object(g, &fields, tx, ty);
    }
    return 0;
}

int arc_walk_grid_stamp_sector(arc_walk_grid *g, const arc_sec *s,
                               arc_proto_registry *protos, int ox, int oy)
{
    return arc_walk_grid_stamp_sector_at(g, s, protos, ox, oy, 0, 0);
}

static void grid_clear_bit(arc_walk_grid *g, int tx, int ty)
{
    if (!g || !g->words || tx < 0 || ty < 0 ||
        (uint32_t)tx >= g->w || (uint32_t)ty >= g->h) {
        return;
    }
    uint32_t i = (uint32_t)ty * g->w + (uint32_t)tx;
    uint32_t word = i >> 5, bit = 1u << (i & 31u);
    if (g->words[word] & bit) {
        g->words[word] &= ~bit;
        if (g->blocked_tiles > 0) {
            g->blocked_tiles--;
        }
    }
}

void arc_walk_grid_clear_tile(arc_walk_grid *g, int tx, int ty)
{
    grid_clear_bit(g, tx, ty);
}

int arc_walk_grid_blocked(const arc_walk_grid *g, int tx, int ty)
{
    if (!g || !g->words || tx < 0 || ty < 0 ||
        (uint32_t)tx >= g->w || (uint32_t)ty >= g->h) {
        return 0;
    }
    uint32_t i = (uint32_t)ty * g->w + (uint32_t)tx;
    return (g->words[i >> 5] >> (i & 31u)) & 1u;
}

int arc_walk_grid_walkable(const arc_walk_grid *g, int tx, int ty)
{
    if (!g || !g->words || tx < 0 || ty < 0 ||
        (uint32_t)tx >= g->w || (uint32_t)ty >= g->h) {
        return 0;                       /* out of bounds: never walkable */
    }
    return !arc_walk_grid_blocked(g, tx, ty);
}
