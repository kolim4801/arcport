/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Walkability-grid unit tests (B-106, D-125). All byte buffers are invented
 * in-memory; no game data (LEGAL §3). Covers:
 *   - grid init/clear/free, bounds + walkable/blocked queries;
 *   - the object blocking predicate (type filter + ObjectFlags suppression);
 *   - stamp_object stats (skip reasons, out-of-grid, dedup of blocked bits);
 *   - load-time stamp_sector: SEC §3.8 blockmask at an arbitrary origin,
 *     serialized objects (sector-relative vs absolute Location), a sector
 *     without a blockmask, and object-less sectors. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/sec.h"
#include "map/objfield.h"
#include "map/walkgrid.h"

#include "synthetic_install.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- tiny growable byte buffer (same shape as test_maploader.c) ---- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 256; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n);
    x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bzeros(buf *x, size_t n) { while (n--) { uint8_t z = 0; bput(x, &z, 1); } }

/* A FULL sector: 0 lights, constant tiles, roofs, the gated blocks, a blocked
 * mask with the given single tile set, then `objs` serialized instances and
 * the trailing object count (mirrors test_maploader.c make_sec). */
static buf make_sec_full(unsigned blk_tx, unsigned blk_ty,
                         const uint8_t *objs, size_t objs_len, uint32_t nobjs)
{
    buf x = {0};
    bu32(&x, 0);                                   /* light count 0 */
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&x, 0x2A); }
    bu32(&x, 0);                                   /* roof flag 0 => roofs present */
    for (unsigned i = 0; i < 256; i++) { bu32(&x, 0xABCD0000u + i); }
    bi32(&x, ARC_SEC_VER_FULL);
    bi32(&x, 0);                                   /* tile-script count 0 */
    bzeros(&x, ARC_SEC_SECTORSCRIPT_SIZE);         /* sector script */
    bzeros(&x, ARC_SEC_0003_SIZE);                 /* townmap/sound block */
    uint8_t mask[ARC_SEC_BLOCKMASK_BYTES] = {0};
    unsigned idx = blk_ty * 64u + blk_tx;
    mask[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    bput(&x, mask, sizeof mask);
    if (objs && objs_len) { bput(&x, objs, objs_len); }
    bi32(&x, (int32_t)nobjs);                      /* object count at EOF */
    return x;
}

static arc_sec *parse_sec(buf *x)
{
    arc_sec *s = NULL;
    EXPECT(arc_sec_parse(x->b, x->n, NULL, NULL, &s) == ARC_FMT_OK);
    EXPECT(s != NULL);
    return s;
}

/* ---- 1. grid basics ---- */
static void t_grid_basic(void)
{
    arc_walk_grid g;
    EXPECT(arc_walk_grid_init(&g, 8, 8) == 0);
    for (uint32_t y = 0; y < 8; y++) {
        for (uint32_t x = 0; x < 8; x++) {
            EXPECT(arc_walk_grid_blocked(&g, (int)x, (int)y) == 0);
            EXPECT(arc_walk_grid_walkable(&g, (int)x, (int)y) == 1);
        }
    }
    /* Out of bounds: never walkable, not known-blocked (header contract). */
    EXPECT(arc_walk_grid_walkable(&g, -1, 0) == 0);
    EXPECT(arc_walk_grid_walkable(&g, 0, -1) == 0);
    EXPECT(arc_walk_grid_walkable(&g, 8, 0) == 0);
    EXPECT(arc_walk_grid_walkable(&g, 0, 8) == 0);
    EXPECT(arc_walk_grid_blocked(&g, -1, 0) == 0);
    EXPECT(arc_walk_grid_blocked(&g, 100, 100) == 0);
    EXPECT(g.blocked_tiles == 0 && g.objs_seen == 0);

    arc_walk_grid_free(&g);
    arc_walk_grid_free(NULL);                      /* NULL-safe */

    EXPECT(arc_walk_grid_init(&g, 0, 8) == -1);
    EXPECT(arc_walk_grid_init(&g, 8, 0) == -1);
    EXPECT(arc_walk_grid_init(&g, (1u << 24) + 1u, 1) == -1);   /* dim cap */
    EXPECT(arc_walk_grid_init(NULL, 8, 8) == -1);
    EXPECT(arc_walk_grid_init(&g, 3, 3) == 0);     /* 3*3 < 32: 1 word */
    arc_walk_grid_free(&g);
}

/* ---- 2. blocking predicate ---- */
static void t_obj_rule(void)
{
    arc_map_obj_fields f;
    memset(&f, 0, sizeof f);
    f.location_present = 1;

    f.object_type = ARC_OBJ_TYPE_WALL;     EXPECT(arc_walk_obj_blocks(&f) == 1);
    f.object_type = ARC_OBJ_TYPE_PORTAL;   EXPECT(arc_walk_obj_blocks(&f) == 1);
    f.object_type = ARC_OBJ_TYPE_SCENERY;  EXPECT(arc_walk_obj_blocks(&f) == 1);

    /* Non-geometry types never bake into the static grid. */
    uint32_t dyn[] = { ARC_OBJ_TYPE_PROJECTILE, ARC_OBJ_TYPE_WEAPON,
                       ARC_OBJ_TYPE_FOOD, ARC_OBJ_TYPE_PC, ARC_OBJ_TYPE_NPC,
                       ARC_OBJ_TYPE_CONTAINER, ARC_OBJ_TYPE_TRAP };
    for (size_t i = 0; i < sizeof dyn / sizeof dyn[0]; i++) {
        f.object_type = dyn[i];
        EXPECT(arc_walk_obj_blocks(&f) == 0);
    }

    /* Flag suppression on blocking types. */
    f.object_type = ARC_OBJ_TYPE_SCENERY;
    uint32_t supp[] = { ARC_OBJ_FLAG_NO_BLOCK, ARC_OBJ_FLAG_OFF,
                        ARC_OBJ_FLAG_DESTROYED, ARC_OBJ_FLAG_INVENTORY };
    for (size_t i = 0; i < sizeof supp / sizeof supp[0]; i++) {
        f.object_flags = supp[i];
        EXPECT(arc_walk_obj_blocks(&f) == 0);
    }
    /* Visual-only flags do NOT unblock. */
    uint32_t keep[] = { ARC_OBJ_FLAG_DONT_DRAW, ARC_OBJ_FLAG_INVISIBLE,
                        ARC_OBJ_FLAG_FLAT, ARC_OBJ_FLAG_TRANSLUCENT };
    for (size_t i = 0; i < sizeof keep / sizeof keep[0]; i++) {
        f.object_flags = keep[i];
        EXPECT(arc_walk_obj_blocks(&f) == 1);
    }
    EXPECT(arc_walk_obj_blocks(NULL) == 0);
}

/* ---- 3. stamp_object ---- */
static void t_stamp_object(void)
{
    arc_walk_grid g;
    EXPECT(arc_walk_grid_init(&g, 8, 8) == 0);

    arc_map_obj_fields f;
    memset(&f, 0, sizeof f);
    f.location_present = 1;

    f.object_type = ARC_OBJ_TYPE_SCENERY;          /* blocks (3,4) */
    arc_walk_grid_stamp_object(&g, &f, 3, 4);
    EXPECT(arc_walk_grid_blocked(&g, 3, 4) == 1);
    EXPECT(arc_walk_grid_walkable(&g, 3, 4) == 0);
    EXPECT(g.objs_seen == 1 && g.objs_blocking == 1 && g.blocked_tiles == 1);

    arc_walk_grid_stamp_object(&g, &f, 3, 4);      /* same tile: bit dedup */
    EXPECT(g.blocked_tiles == 1);
    EXPECT(g.objs_blocking == 2);

    f.object_type = ARC_OBJ_TYPE_WEAPON;           /* skip: type */
    arc_walk_grid_stamp_object(&g, &f, 5, 5);
    EXPECT(arc_walk_grid_blocked(&g, 5, 5) == 0);
    EXPECT(g.objs_skip_type == 1);

    f.object_type = ARC_OBJ_TYPE_WALL;             /* skip: NO_BLOCK */
    f.object_flags = ARC_OBJ_FLAG_NO_BLOCK;
    arc_walk_grid_stamp_object(&g, &f, 6, 6);
    EXPECT(arc_walk_grid_blocked(&g, 6, 6) == 0);
    EXPECT(g.objs_skip_flags == 1);

    f.object_flags = 0;                            /* blocking, out of grid */
    arc_walk_grid_stamp_object(&g, &f, 8, 0);
    arc_walk_grid_stamp_object(&g, &f, -1, 0);
    EXPECT(g.objs_out_of_grid == 2);
    EXPECT(g.blocked_tiles == 1);

    /* clear() resets bits and counters. */
    arc_walk_grid_clear(&g);
    EXPECT(arc_walk_grid_blocked(&g, 3, 4) == 0);
    EXPECT(arc_walk_grid_walkable(&g, 3, 4) == 1);
    EXPECT(g.blocked_tiles == 0 && g.objs_seen == 0 && g.objs_skip_type == 0 &&
           g.objs_skip_flags == 0 && g.objs_out_of_grid == 0);
    arc_walk_grid_free(&g);
}

/* ---- 4. stamp_sector: blockmask only ---- */
static void t_stamp_sector_mask(void)
{
    buf x = make_sec_full(5, 3, NULL, 0, 0);
    arc_sec *s = parse_sec(&x);
    EXPECT(arc_sec_has_blockmask(s) == 1);
    EXPECT(arc_sec_object_count(s) == 0);

    arc_walk_grid g;
    EXPECT(arc_walk_grid_init(&g, 128, 128) == 0);
    EXPECT(arc_walk_grid_stamp_sector(&g, s, NULL, 0, 0) == 0);
    EXPECT(arc_walk_grid_blocked(&g, 5, 3) == 1);
    EXPECT(arc_walk_grid_walkable(&g, 5, 3) == 0);
    EXPECT(arc_walk_grid_walkable(&g, 4, 3) == 1);
    EXPECT(g.mask_blocked == 1 && g.blocked_tiles == 1 && g.objs_seen == 0);

    /* Same sector stamped at origin (64,64): bit moves with the origin. */
    arc_walk_grid_clear(&g);
    EXPECT(arc_walk_grid_stamp_sector(&g, s, NULL, 64, 64) == 0);
    EXPECT(arc_walk_grid_blocked(&g, 69, 67) == 1);
    EXPECT(arc_walk_grid_blocked(&g, 5, 3) == 0);
    EXPECT(g.mask_blocked == 1);

    EXPECT(arc_walk_grid_stamp_sector(NULL, s, NULL, 0, 0) == -1);
    EXPECT(arc_walk_grid_stamp_sector(&g, NULL, NULL, 0, 0) == -1);
    arc_walk_grid_free(&g);
    arc_sec_free(s);
    free(x.b);
}

/* ---- 5. stamp_sector: serialized objects end-to-end ---- */
static void t_stamp_sector_objects(void)
{
    /* portal (10,10) blocks; scenery NO_BLOCK (12,10); wall OFF (14,10);
     * food (16,10) type-skip; portal without Location. */
    synth_buf objs = {0};
    synth_put_instance_ex(&objs, ARC_OBJ_TYPE_PORTAL, 0, 0, 1, 10, 10, 1, 0, 100);
    synth_put_instance_ex(&objs, ARC_OBJ_TYPE_SCENERY, 0, 0, 1, 12, 10, 1,
                          ARC_OBJ_FLAG_NO_BLOCK, 101);
    synth_put_instance_ex(&objs, ARC_OBJ_TYPE_WALL, 0, 0, 1, 14, 10, 1,
                          ARC_OBJ_FLAG_OFF, 102);
    synth_put_instance_ex(&objs, ARC_OBJ_TYPE_FOOD, 0, 0, 1, 16, 10, 1, 0, 103);
    synth_put_instance_ex(&objs, ARC_OBJ_TYPE_PORTAL, 0, 0, 0, 0, 0, 0, 0, 104);

    buf x = make_sec_full(0, 0, objs.b, objs.n, 5);
    arc_sec *s = parse_sec(&x);
    EXPECT(arc_sec_object_count(s) == 5);

    arc_walk_grid g;
    EXPECT(arc_walk_grid_init(&g, 128, 64) == 0);
    EXPECT(arc_walk_grid_stamp_sector(&g, s, NULL, 0, 0) == 0);

    EXPECT(arc_walk_grid_blocked(&g, 10, 10) == 1);   /* portal blocks */
    EXPECT(arc_walk_grid_blocked(&g, 12, 10) == 0);   /* NO_BLOCK */
    EXPECT(arc_walk_grid_blocked(&g, 14, 10) == 0);   /* OFF */
    EXPECT(arc_walk_grid_blocked(&g, 16, 10) == 0);   /* item type */
    EXPECT(g.objs_seen == 5);
    EXPECT(g.objs_blocking == 1);
    EXPECT(g.objs_skip_flags == 2);                   /* NO_BLOCK + OFF */
    EXPECT(g.objs_skip_type == 1);                    /* food */
    EXPECT(g.objs_skip_noloc == 1);                   /* no Location */
    EXPECT(g.blocked_tiles == 2 && g.mask_blocked == 1);  /* portal + mask bit (0,0) */
    EXPECT(arc_walk_grid_blocked(&g, 0, 0) == 1);     /* mask bit of make_sec_full */

    /* Sector-relative Location: stamping at (64,0) moves the portal bit. */
    arc_walk_grid_clear(&g);
    EXPECT(arc_walk_grid_stamp_sector(&g, s, NULL, 64, 0) == 0);
    EXPECT(arc_walk_grid_blocked(&g, 74, 10) == 1);
    EXPECT(arc_walk_grid_blocked(&g, 10, 10) == 0);
    EXPECT(g.objs_blocking == 1);

    /* Map-absolute Location: raw >= 64 stamps without the origin offset. */
    synth_buf abs = {0};
    synth_put_instance_ex(&abs, ARC_OBJ_TYPE_WALL, 0, 0, 1, 70, 5, 1, 0, 105);
    buf x2 = make_sec_full(0, 0, abs.b, abs.n, 1);
    arc_sec *s2 = parse_sec(&x2);
    arc_walk_grid_clear(&g);
    EXPECT(arc_walk_grid_stamp_sector(&g, s2, NULL, 64, 0) == 0);
    EXPECT(arc_walk_grid_blocked(&g, 70, 5) == 1);    /* absolute, not 134 */
    EXPECT(arc_walk_grid_blocked(&g, 134, 5) == 0);

    /* Combined mask + object on one grid. */
    arc_walk_grid_clear(&g);
    buf x3 = make_sec_full(2, 2, abs.b, abs.n, 1);
    arc_sec *s3 = parse_sec(&x3);
    EXPECT(arc_walk_grid_stamp_sector(&g, s3, NULL, 0, 0) == 0);
    EXPECT(arc_walk_grid_blocked(&g, 2, 2) == 1);     /* mask */
    EXPECT(arc_walk_grid_blocked(&g, 70, 5) == 1);    /* object */
    EXPECT(g.mask_blocked == 1 && g.objs_blocking == 1 && g.blocked_tiles == 2);

    arc_walk_grid_free(&g);
    arc_sec_free(s);  free(x.b);  free(objs.b);
    arc_sec_free(s2); free(x2.b); free(abs.b);
    arc_sec_free(s3); free(x3.b);
}

/* ---- 6. sector without a blockmask (version < FULL) ---- */
static void t_stamp_sector_nomask(void)
{
    buf x = {0};
    bu32(&x, 0);                                   /* lights 0 */
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) { bu32(&x, 1); }
    bu32(&x, 1);                                   /* roof flag != 0 => no roofs */
    bi32(&x, ARC_SEC_VER_NO_INFO);
    bi32(&x, 0);                                   /* object count 0 */

    arc_sec *s = parse_sec(&x);
    EXPECT(arc_sec_has_blockmask(s) == 0);

    arc_walk_grid g;
    EXPECT(arc_walk_grid_init(&g, 64, 64) == 0);
    EXPECT(arc_walk_grid_stamp_sector(&g, s, NULL, 0, 0) == 0);
    EXPECT(g.mask_blocked == 0 && g.blocked_tiles == 0);
    EXPECT(arc_walk_grid_walkable(&g, 63, 63) == 1);
    arc_walk_grid_free(&g);
    arc_sec_free(s);
    free(x.b);
}

/* ---- 7. windowed map-absolute object stamping & type-11 facade blocking ---- */
static void t_window_and_facade_blocking(void)
{
    /* Shifted window at (win_ox = 640, win_oy = 640) covering 64x64 tiles */
    synth_buf objs = {0};
    synth_put_instance_ex(&objs, ARC_OBJ_TYPE_SCENERY, 0, 0, 1, 650, 655, 1, 0, 200);

    buf x = {0};
    bu32(&x, 0); /* 0 lights */
    for (unsigned i = 0; i < ARC_SEC_TILES; i++) {
        uint32_t tw = 0x0000002Au; /* normal ground */
        if (i == (2u * 64u + 3u)) { tw = 0xB0000100u; } /* type-11 facade bit0=0 -> blocked */
        if (i == (2u * 64u + 4u)) { tw = 0xB0000101u; } /* type-11 facade bit0=1 -> walkable */
        bu32(&x, tw);
    }
    bu32(&x, 1); /* roof flag != 0 => no roofs */
    bi32(&x, ARC_SEC_VER_NO_INFO); /* no blockmask */
    bput(&x, objs.b, objs.n);
    bi32(&x, 1);

    arc_sec *s = parse_sec(&x);
    arc_walk_grid g;
    EXPECT(arc_walk_grid_init(&g, 64, 64) == 0);
    EXPECT(arc_walk_grid_stamp_sector_at(&g, s, NULL, 0, 0, 640, 640) == 0);

    EXPECT(arc_walk_grid_blocked(&g, 3, 2) == 1);   /* type-11 bit0=0 blocked */
    EXPECT(arc_walk_grid_blocked(&g, 4, 2) == 0);   /* type-11 bit0=1 walkable */
    EXPECT(arc_walk_grid_blocked(&g, 10, 15) == 1); /* 650-640, 655-640 stamped! */
    EXPECT(g.objs_blocking == 1 && g.objs_out_of_grid == 0);

    arc_walk_grid_free(&g);
    arc_sec_free(s);
    free(x.b);
    free(objs.b);
}

int main(void)
{
    t_grid_basic();
    t_obj_rule();
    t_stamp_object();
    t_stamp_sector_mask();
    t_stamp_sector_objects();
    t_stamp_sector_nomask();
    t_window_and_facade_blocking();
    if (fails) { printf("walkgrid: %d FAILURES\n", fails); return 1; }
    printf("walkgrid: all ok\n");
    return 0;
}
