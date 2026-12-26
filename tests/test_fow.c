/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scene/fow.h"
#include "scene/scene.h"

#include <stdio.h>
#include <stdlib.h>

static int fails;
#define EXPECT(c) do { \
    if (!(c)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); \
        ++fails; \
    } \
} while (0)

static int wall_walkable(void *ctx, int tx, int ty)
{
    (void)ty;
    return tx != *(const int *)ctx;
}

static void test_visibility_and_wall(void)
{
    arc_fow f;
    arc_fow_init(&f);
    int wall_x = 12;

    EXPECT(f.sectors == NULL);
    EXPECT(arc_fow_tile_state(&f, 10, 10) == ARC_FOW_UNSEEN);
    arc_fow_update(&f, 10, 10, 0, 0, 0, 4, wall_walkable, &wall_x);
    uint64_t generation = f.generation;
    arc_fow_update(&f, 10, 10, 0, 0, 0, 4, wall_walkable, &wall_x);
    EXPECT(f.generation == generation);
    EXPECT(arc_fow_tile_state(&f, 10, 10) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, 12, 10) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, 14, 10) == ARC_FOW_UNSEEN);

    arc_fow_update(&f, 30, 30, 0, 0, 0, 4, wall_walkable, &wall_x);
    EXPECT(arc_fow_tile_state(&f, 10, 10) == ARC_FOW_EXPLORED);
    EXPECT(arc_fow_tile_state(&f, 12, 10) == ARC_FOW_EXPLORED);
    EXPECT(arc_fow_tile_state(&f, 14, 10) == ARC_FOW_UNSEEN);
    EXPECT(arc_fow_tile_state(&f, 30, 30) == ARC_FOW_VISIBLE);
    arc_fow_destroy(&f);
}

static void test_coop_and_bounds(void)
{
    arc_fow f;
    arc_fow_init(&f);
    arc_fow_update(&f, -64, -64, 64, 64, 1, 0, NULL, NULL);
    EXPECT(f.last_radius == ARC_FOW_DEFAULT_RADIUS);
    EXPECT(arc_fow_tile_state(&f, -65, -65) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, -50, -50) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, -49, -50) == ARC_FOW_UNSEEN);
    EXPECT(arc_fow_tile_state(&f, 63, 63) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, 0, 0) == ARC_FOW_UNSEEN);

    arc_fow_update(&f, -64, -64, 64, 64, 0, 33, NULL, NULL);
    EXPECT(f.last_radius == 32);
    EXPECT(arc_fow_tile_state(&f, -96, -96) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, -97, -96) == ARC_FOW_UNSEEN);
    EXPECT(arc_fow_tile_state(&f, 63, 63) == ARC_FOW_EXPLORED);

    int wall_x = 12;
    arc_fow_update(&f, INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX,
                   1, 2, wall_walkable, &wall_x);
    EXPECT(arc_fow_tile_state(&f, INT32_MIN + 2, INT32_MIN) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, INT32_MAX - 2, INT32_MAX) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, INT32_MIN, INT32_MAX) == ARC_FOW_UNSEEN);
    arc_fow_destroy(&f);
}

static void test_reveal_reset_and_destroy(void)
{
    arc_fow f;
    arc_fow_init(&f);
    EXPECT(arc_fow_tile_state(NULL, 64, 64) == ARC_FOW_VISIBLE);
    EXPECT(f.generation == 0);
    arc_fow_update(&f, 10, 10, 0, 0, 0, 1, NULL, NULL);
    EXPECT(f.has_last && f.generation == 1);

    arc_fow_set_reveal_all(&f, 1);
    EXPECT(f.generation == 2);
    EXPECT(arc_fow_tile_state(&f, 64, 64) == ARC_FOW_VISIBLE);
    arc_fow_set_reveal_all(&f, 2);
    arc_fow_update(&f, 64, 64, 0, 0, 0, 1, NULL, NULL);
    EXPECT(f.generation == 2 && f.last_p1x == 10 && f.last_p1y == 10);
    arc_fow_set_reveal_all(&f, 0);
    EXPECT(f.generation == 3);
    EXPECT(arc_fow_tile_state(&f, 64, 64) == ARC_FOW_UNSEEN);
    EXPECT(arc_fow_tile_state(&f, 10, 10) == ARC_FOW_VISIBLE);

    arc_fow_sector *sectors = f.sectors;
    arc_fow_reset(&f);
    EXPECT(f.sectors == sectors && !f.has_last && f.generation == 4);
    EXPECT(arc_fow_tile_state(&f, 10, 10) == ARC_FOW_UNSEEN);
    arc_fow_update(&f, 64, 64, 0, 0, 0, 1, NULL, NULL);
    EXPECT(f.has_last && f.generation == 5);
    EXPECT(arc_fow_tile_state(&f, 64, 64) == ARC_FOW_VISIBLE);

    arc_fow_destroy(&f);
    EXPECT(f.sectors == NULL && f.generation == 0 && f.touch_seq == 0);
    EXPECT(!f.has_last && !f.reveal_all);
    arc_fow_destroy(&f);
}

static void test_sector_eviction(void)
{
    arc_fow f;
    arc_fow_init(&f);
    for (unsigned i = 0; i < ARC_FOW_MAX_SECTORS; ++i) {
        arc_fow_update(&f, (int)i * 64 + 8, 8, 0, 0, 0, 2, NULL, NULL);
    }
    EXPECT(arc_fow_tile_state(&f, 72, 8) == ARC_FOW_EXPLORED);
    arc_fow_update(&f, 8, 8, 0, 0, 0, 1, NULL, NULL);
    int new_x = (int)ARC_FOW_MAX_SECTORS * 64 + 8;
    arc_fow_update(&f, new_x, 8, 0, 0, 0, 1, NULL, NULL);
    EXPECT(arc_fow_tile_state(&f, 8, 8) == ARC_FOW_EXPLORED);
    EXPECT(arc_fow_tile_state(&f, 72, 8) == ARC_FOW_UNSEEN);
    EXPECT(arc_fow_tile_state(&f, new_x, 8) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, new_x + 2, 8) == ARC_FOW_UNSEEN);
    arc_fow_destroy(&f);
}

static void test_many_explored_sectors(void)
{
    arc_fow f = {0};
    /* A four-sector stride gives sectors 128 steps apart the same hash. */
    const int stride = 4 * 64;
    const int first_x = -128 * stride + 8;
    const int y = -8;
    const int count = ARC_FOW_MAX_SECTORS;
    const int last_x = first_x + (count - 1) * stride;
    for (int i = 0; i < count; ++i) {
        arc_fow_update(&f, first_x + i * stride, y, 0, 0, 0, 1, NULL, NULL);
        EXPECT(f.generation == (uint64_t)i + 1u);
    }
    for (int i = 0; i < count; ++i) {
        int x = first_x + i * stride;
        uint8_t expected = i == count - 1 ? ARC_FOW_VISIBLE : ARC_FOW_EXPLORED;
        EXPECT(arc_fow_tile_state(&f, x, y) == expected);
        EXPECT(arc_fow_tile_state(&f, x + 1, y + 1) == expected);
        EXPECT(arc_fow_tile_state(&f, x + 2, y) == ARC_FOW_UNSEEN);
    }
    uint64_t generation = f.generation;
    arc_fow_update(&f, last_x, y, 0, 0, 0, 1, NULL, NULL);
    EXPECT(f.generation == generation);

    arc_fow_update(&f, first_x, y, 0, 0, 0, 1, NULL, NULL);
    ++generation;
    EXPECT(f.generation == generation);
    EXPECT(arc_fow_tile_state(&f, first_x, y) == ARC_FOW_VISIBLE);
    EXPECT(arc_fow_tile_state(&f, last_x, y) == ARC_FOW_EXPLORED);
    arc_fow_update(&f, first_x, y, 0, 0, 0, 1, NULL, NULL);
    EXPECT(f.generation == generation);

    int new_x = last_x + stride;
    arc_fow_update(&f, new_x, y, 0, 0, 0, 1, NULL, NULL);
    ++generation;
    EXPECT(f.generation == generation);
    EXPECT(arc_fow_tile_state(&f, new_x, y) == ARC_FOW_VISIBLE);
    for (int i = 0; i < count; ++i) {
        uint8_t expected = i == 1 ? ARC_FOW_UNSEEN : ARC_FOW_EXPLORED;
        EXPECT(arc_fow_tile_state(&f, first_x + i * stride, y) == expected);
    }
    arc_fow_update(&f, new_x, y, 0, 0, 0, 1, NULL, NULL);
    EXPECT(f.generation == generation);
    arc_fow_destroy(&f);
}

static void test_light_grid_darkening(void)
{
    arc_fow f;
    arc_fow_init(&f);
    arc_fow_update(&f, 10, 10, 0, 0, 0, 3, NULL, NULL);

    arc_scene sc = {
        .prov = { .map_w = 32, .map_h = 32 },
        .proj = { .tile_w_px = 16, .tile_h_px = 16 },
        .enable_lighting = 0
    };
    arc_scene_set_fow(&sc, &f, 1);
    arc_coop_cam cam = { .w = 32, .h = 32 };
    arc_scene_light_grid grid;
    int rc = arc_scene_compute_light_grid(&sc, 320, 320, cam, &grid);
    EXPECT(rc == 1);
    if (rc == 1) {
        int center = (grid.vh / 2) * grid.vw + grid.vw / 2;
        EXPECT(grid.vr[center] > grid.vr[0]);
        EXPECT(grid.vg[center] > grid.vg[0]);
        EXPECT(grid.vb[center] > grid.vb[0]);
    }
    arc_fow_destroy(&f);
}

int main(void)
{
    test_visibility_and_wall();
    test_coop_and_bounds();
    test_reveal_reset_and_destroy();
    test_sector_eviction();
    test_many_explored_sectors();
    test_light_grid_darkening();
    return fails ? EXIT_FAILURE : EXIT_SUCCESS;
}
