/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_SCENE_FOW_H
#define ARCPORT_SCENE_FOW_H

#include <stddef.h>
#include <stdint.h>

#define ARC_FOW_UNSEEN   0u
#define ARC_FOW_EXPLORED 1u
#define ARC_FOW_VISIBLE  2u
#define ARC_FOW_MAX_SECTORS 256u
#define ARC_FOW_DEFAULT_RADIUS 14

typedef struct arc_fow_sector {
    uint8_t  used;
    int32_t  sx, sy;
    uint8_t  bits[1024]; /* 2 bits per tile: (ty&63)*64 + (tx&63) */
    uint8_t  prev_bits[1024];
    uint8_t  prev_used;
    uint8_t  has_visible; /* bits may contain visible tiles */
    uint64_t last_touch;
} arc_fow_sector;

typedef struct arc_fow {
    arc_fow_sector *sectors; /* lazy-allocated array of ARC_FOW_MAX_SECTORS */
    uint64_t        generation;
    uint64_t        touch_seq;
    int             reveal_all;
    int             has_last;
    int             last_p1x, last_p1y, last_p2x, last_p2y, last_p2_active, last_radius;
    uint16_t        hash[512]; /* sector index + 1, or 0 for an empty bucket */
    int32_t         last_sx, last_sy;
    uint16_t        last_slot; /* sector index + 1, or 0 for an empty cache */
    uint16_t        sector_count;
} arc_fow;

void arc_fow_init(arc_fow *f);
void arc_fow_reset(arc_fow *f);
void arc_fow_destroy(arc_fow *f);
void arc_fow_set_reveal_all(arc_fow *f, int reveal);
void arc_fow_update(arc_fow *f, int p1x, int p1y, int p2x, int p2y,
                    int p2_active, int radius,
                    int (*walkable)(void *ctx, int tx, int ty), void *wctx);
uint8_t arc_fow_tile_state(const arc_fow *f, int tx, int ty);

#endif
