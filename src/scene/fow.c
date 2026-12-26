/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scene/fow.h"

#include <stdlib.h>
#include <string.h>

static int32_t floor_div64(int32_t v)
{
    return v / 64 - (v % 64 < 0);
}

static unsigned tile_index(int32_t tx, int32_t ty)
{
    return ((uint32_t)ty & 63u) * 64u + ((uint32_t)tx & 63u);
}

static unsigned sector_hash(int32_t sx, int32_t sy)
{
    return (((uint32_t)sx * 0x9E3779B1u) ^ ((uint32_t)sy * 0x85EBCA77u)) & 511u;
}

static void insert_hash(arc_fow *f, size_t idx)
{
    const arc_fow_sector *sector = &f->sectors[idx];
    unsigned bucket = sector_hash(sector->sx, sector->sy);
    while (f->hash[bucket]) {
        bucket = (bucket + 1u) & 511u;
    }
    f->hash[bucket] = (uint16_t)(idx + 1u);
}

static void rebuild_hash(arc_fow *f)
{
    memset(f->hash, 0, sizeof f->hash);
    f->last_slot = 0;
    for (size_t i = 0; i < ARC_FOW_MAX_SECTORS; ++i) {
        if (f->sectors[i].used) {
            insert_hash(f, i);
        }
    }
}

static const arc_fow_sector *find_sector(const arc_fow *f, int32_t sx, int32_t sy)
{
    if (f->last_slot && sx == f->last_sx && sy == f->last_sy) {
        const arc_fow_sector *sector = &f->sectors[f->last_slot - 1u];
        if (sector->used) {
            return sector;
        }
    }
    unsigned bucket = sector_hash(sx, sy);
    while (f->hash[bucket]) {
        const arc_fow_sector *sector = &f->sectors[f->hash[bucket] - 1u];
        if (sector->sx == sx && sector->sy == sy) {
            return sector;
        }
        bucket = (bucket + 1u) & 511u;
    }
    return NULL;
}

static arc_fow_sector *ensure_sector(arc_fow *f, int32_t sx, int32_t sy,
                                     int *structural_change)
{
    if (!f->sectors) {
        f->sectors = calloc(ARC_FOW_MAX_SECTORS, sizeof *f->sectors);
        if (!f->sectors) {
            return NULL;
        }
    }

    const arc_fow_sector *found = find_sector(f, sx, sy);
    size_t idx;
    if (found) {
        idx = (size_t)(found - f->sectors);
        if (f->last_slot == idx + 1u) {
            return &f->sectors[idx];
        }
    } else {
        /* Slots fill in order and stay contiguous until reset. */
        idx = f->sector_count;
        if (idx == ARC_FOW_MAX_SECTORS) {
            idx = 0;
            for (size_t i = 1; i < ARC_FOW_MAX_SECTORS; ++i) {
                if (f->sectors[i].last_touch < f->sectors[idx].last_touch) {
                    idx = i;
                }
            }
        }

        arc_fow_sector *sector = &f->sectors[idx];
        int evicting = sector->used;
        memset(sector->bits, 0, sizeof sector->bits);
        sector->prev_used = 0;
        sector->has_visible = 0;
        sector->used = 1;
        sector->sx = sx;
        sector->sy = sy;
        if (evicting) {
            *structural_change = 1;
            rebuild_hash(f);
        } else {
            insert_hash(f, idx);
            ++f->sector_count;
        }
    }
    f->last_sx = sx;
    f->last_sy = sy;
    f->last_slot = (uint16_t)(idx + 1u);
    return &f->sectors[idx];
}

void arc_fow_init(arc_fow *f)
{
    *f = (arc_fow){0};
}

void arc_fow_reset(arc_fow *f)
{
    if (f->sectors) {
        memset(f->sectors, 0, ARC_FOW_MAX_SECTORS * sizeof *f->sectors);
    }
    memset(f->hash, 0, sizeof f->hash);
    f->last_slot = 0;
    f->sector_count = 0;
    f->has_last = 0;
    ++f->generation;
}

void arc_fow_destroy(arc_fow *f)
{
    free(f->sectors);
    *f = (arc_fow){0};
}

void arc_fow_set_reveal_all(arc_fow *f, int reveal)
{
    reveal = (reveal != 0);
    if (f->reveal_all != reveal) {
        f->reveal_all = reveal;
        ++f->generation;
    }
}

static void snapshot_sector(arc_fow_sector *sector)
{
    memcpy(sector->prev_bits, sector->bits, sizeof sector->bits);
    sector->prev_used = 1;
}

static void demote_visible(arc_fow *f)
{
    for (size_t i = 0; i < f->sector_count; ++i) {
        arc_fow_sector *sector = &f->sectors[i];
        if (!sector->has_visible) {
            continue;
        }
        snapshot_sector(sector);
        for (size_t j = 0; j < sizeof sector->bits; ++j) {
            unsigned bits = sector->bits[j];
            unsigned visible = bits & 0xaau;
            if (visible) {
                /* Only VISIBLE tiles have their high bit set. */
                sector->bits[j] = (uint8_t)((bits ^ visible) | (visible >> 1));
            }
        }
        sector->has_visible = 0;
    }
}

static int has_los(int x, int y, int tx, int ty,
                   int (*walkable)(void *ctx, int tx, int ty), void *wctx)
{
    int dx = abs(tx - x);
    int dy = -abs(ty - y);
    int step_x = x < tx ? 1 : -1;
    int step_y = y < ty ? 1 : -1;
    int error = dx + dy;

    while (x != tx || y != ty) {
        int twice_error = 2 * error;
        if (twice_error >= dy) {
            error += dy;
            x += step_x;
        }
        if (twice_error <= dx) {
            error += dx;
            y += step_y;
        }
        if ((x != tx || y != ty) && !walkable(wctx, x, y)) {
            return 0;
        }
    }
    return 1;
}

static void reveal_from(arc_fow *f, int ox, int oy, int radius,
                        int (*walkable)(void *ctx, int tx, int ty), void *wctx,
                        int *structural_change)
{
    for (int64_t y = (int64_t)oy - radius; y <= (int64_t)oy + radius; ++y) {
        if (y < INT32_MIN || y > INT32_MAX) {
            continue;
        }
        for (int64_t x = (int64_t)ox - radius; x <= (int64_t)ox + radius; ++x) {
            if (x < INT32_MIN || x > INT32_MAX) {
                continue;
            }
            int tx = (int)x;
            int ty = (int)y;
            if (walkable && !has_los(ox, oy, tx, ty, walkable, wctx)) {
                continue;
            }
            arc_fow_sector *sector = ensure_sector(f, floor_div64(tx), floor_div64(ty),
                                                   structural_change);
            if (!sector) {
                return;
            }
            sector->last_touch = ++f->touch_seq;
            unsigned index = tile_index(tx, ty);
            unsigned shift = (index & 3u) * 2u;
            uint8_t *bits = &sector->bits[index >> 2];
            unsigned next = (*bits & ~(3u << shift)) | (ARC_FOW_VISIBLE << shift);
            if (*bits != next) {
                if (!sector->prev_used) {
                    snapshot_sector(sector);
                }
                *bits = (uint8_t)next;
                sector->has_visible = 1;
            }
        }
    }
}

void arc_fow_update(arc_fow *f, int p1x, int p1y, int p2x, int p2y,
                    int p2_active, int radius,
                    int (*walkable)(void *ctx, int tx, int ty), void *wctx)
{
    if (radius <= 0) {
        radius = ARC_FOW_DEFAULT_RADIUS;
    } else if (radius > 32) {
        radius = 32;
    }
    if (f->reveal_all) {
        return;
    }

    int changed = 0;
    demote_visible(f);
    reveal_from(f, p1x, p1y, radius, walkable, wctx, &changed);
    if (p2_active) {
        reveal_from(f, p2x, p2y, radius, walkable, wctx, &changed);
    }
    for (size_t i = 0; i < f->sector_count; ++i) {
        arc_fow_sector *sector = &f->sectors[i];
        if (sector->prev_used) {
            if (!changed && memcmp(sector->bits, sector->prev_bits, sizeof sector->bits) != 0) {
                changed = 1;
            }
            sector->prev_used = 0;
        }
    }
    if (changed || !f->has_last) {
        ++f->generation;
    }
    f->has_last = 1;
    f->last_p1x = p1x;
    f->last_p1y = p1y;
    f->last_p2x = p2x;
    f->last_p2y = p2y;
    f->last_p2_active = p2_active;
    f->last_radius = radius;
}

uint8_t arc_fow_tile_state(const arc_fow *f, int tx, int ty)
{
    if (!f || f->reveal_all) {
        return ARC_FOW_VISIBLE;
    }
    if (!f->sectors) {
        return ARC_FOW_UNSEEN;
    }
    const arc_fow_sector *sector = find_sector(f, floor_div64(tx), floor_div64(ty));
    if (!sector) {
        return ARC_FOW_UNSEEN;
    }
    unsigned index = tile_index(tx, ty);
    return (sector->bits[index >> 2] >> ((index & 3u) * 2u)) & 3u;
}
