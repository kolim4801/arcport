/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-10 (audit #4 part 2): tech crafting with real ingredient instances —
 * synthetic engine tests (clean-room: every proto id below is invented for
 * this suite; no game data, no .mes rows).
 *
 * Covers:
 * - missing ingredients: craft is refused, nothing is consumed
 * - exact ingredients:   both components consumed, result created
 * - excess ingredients:  stacks count correctly, only the needed quantity
 *                        is consumed, the remainder survives
 * - same-component recipes: one stack of 2 suffices, 1 does not, two
 *                        single stacks both go
 * - skill gate:          a rank below the requirement refuses without
 *                        consuming anything
 * - learned gate:        unlearned schematics refuse (ARC_MT_ENOTLEARNED)
 * - persistence:         known-schematic pack/unpack round-trip + the
 *                        fail-closed short-buffer path
 * - barter interplay:    buying/selling between a vendor holder and the
 *                        crafter pack never double-counts components or
 *                        loses them to a restock
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "game/inventory.h"
#include "game/magictech.h"

static int fails = 0;
#define EXPECT(cond) do { \
    if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } \
} while (0)

#define EXPECT_EQ(a, b) do { \
    if ((int64_t)(a) != (int64_t)(b)) { \
        printf("FAIL %s:%d: got %lld, expected %lld (%s == %s)\n", \
               __FILE__, __LINE__, (long long)(a), (long long)(b), #a, #b); fails++; } \
} while (0)

/* Build one ingredient instance with raw proto `proto`, quantity `qty` and
 * insert it into `holder` at `cell`. Returns the item handle. */
static int32_t mk_item(arc_inv_world *w, int32_t holder, uint32_t proto,
                       int32_t qty, int cell)
{
    int32_t h = 0;
    /* Stacks only exist for stackable types (set_quantity refuses qty > 1
     * on non-stackables): use the engine's default stackable (AMMO) when
     * the fixture wants a multi-quantity stack. */
    int type = (qty > 1) ? ARC_ITEM_AMMO : ARC_ITEM_GENERIC;
    EXPECT_EQ(arc_inv_new(w, type, 0, &h), ARC_INV_OK);
    EXPECT_EQ(arc_inv_set_raw(w, h, (const uint8_t *)&proto, sizeof proto), ARC_INV_OK);
    EXPECT_EQ(arc_inv_insert(w, holder, h, cell), ARC_INV_OK);
    if (qty > 1) {
        /* Quantity is a property of a collection member (same as the
         * engine's own consumption path): set it after the insert. */
        EXPECT_EQ(arc_inv_set_quantity(w, h, qty), ARC_INV_OK);
    }
    return h;
}

/* Synthetic recipe row (decoded, 3-int shape like schematic.mes). */
static arc_mt_schematic mk_schem(int32_t idx, int32_t a, int32_t b, int32_t res)
{
    arc_mt_schematic sc;
    memset(&sc, 0, sizeof sc);
    sc.schematic_index = idx;
    sc.ingredient_a = a;
    sc.ingredient_b = b;
    sc.result_proto = res;
    sc.status = ARC_MT_OK;
    sc.decoded = 1;
    return sc;
}

static int32_t mk_crafter(arc_inv_world *w)
{
    int32_t crafter = 0;
    EXPECT_EQ(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &crafter), ARC_INV_OK);
    return crafter;
}

static uint32_t raw_proto_of(arc_inv_world *w, int32_t h)
{
    size_t len = 0;
    const uint8_t *raw = arc_inv_raw(w, h, &len);
    EXPECT(raw != NULL && len >= 4);
    if (!raw || len < 4) return 0;
    return (uint32_t)raw[0] | ((uint32_t)raw[1] << 8) |
           ((uint32_t)raw[2] << 16) | ((uint32_t)raw[3] << 24);
}

/* --- missing ingredients: refused, nothing consumed ----------------------- */
static void test_missing_ingredients(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 1), ARC_MT_OK);

    arc_inv_world *w = arc_inv_world_create();
    int32_t crafter = mk_crafter(w);
    int32_t a = mk_item(w, crafter, 100, 1, 0); /* only component A present */
    arc_mt_schematic sc = mk_schem(1, 100, 101, 500);

    int32_t res = 0;
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 5,
                                             NULL, NULL, &res),
              ARC_MT_ENOENT);
    /* Atomicity: the held component was NOT consumed or destroyed. */
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 1);
    EXPECT_EQ(arc_inv_collection_at(w, crafter, 0), a);
    EXPECT_EQ(arc_inv_quantity(w, a), 1);

    arc_inv_world_destroy(w);
}

/* --- exact ingredients: consumed, result created --------------------------- */
static void test_exact_ingredients(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 2), ARC_MT_OK);

    arc_inv_world *w = arc_inv_world_create();
    int32_t crafter = mk_crafter(w);
    (void)mk_item(w, crafter, 100, 1, 0);
    (void)mk_item(w, crafter, 101, 1, 1);
    arc_mt_schematic sc = mk_schem(2, 100, 101, 500);

    int32_t res = 0;
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 1,
                                             NULL, NULL, &res),
              ARC_MT_OK);
    EXPECT(res != 0);
    /* Both ingredients gone, exactly one result in the pack. */
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 1);
    EXPECT_EQ(arc_inv_collection_at(w, crafter, 0), res);
    EXPECT_EQ(raw_proto_of(w, res), 500u);

    arc_inv_world_destroy(w);
}

/* --- excess ingredients: only the needed quantity is consumed -------------- */
static void test_excess_ingredients(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 3), ARC_MT_OK);

    arc_inv_world *w = arc_inv_world_create();
    int32_t crafter = mk_crafter(w);
    int32_t a = mk_item(w, crafter, 100, 5, 0); /* stack of 5 */
    int32_t b = mk_item(w, crafter, 101, 3, 1); /* stack of 3 */
    arc_mt_schematic sc = mk_schem(3, 100, 101, 500);

    int32_t res = 0;
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 2, 2,
                                             NULL, NULL, &res),
              ARC_MT_OK);
    /* Only 1 of each component was consumed; remainders survive. */
    EXPECT_EQ(arc_inv_quantity(w, a), 4);
    EXPECT_EQ(arc_inv_quantity(w, b), 2);
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 3);

    arc_inv_world_destroy(w);
}

/* --- same-component recipes ------------------------------------------------ */
static void test_same_component_recipe(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 4), ARC_MT_OK);
    arc_mt_schematic sc = mk_schem(4, 200, 200, 501);

    /* One single stack of 2 suffices. */
    {
        arc_inv_world *w = arc_inv_world_create();
        int32_t crafter = mk_crafter(w);
        (void)mk_item(w, crafter, 200, 2, 0);
        int32_t res = 0;
        EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 1,
                                                 NULL, NULL, &res),
                  ARC_MT_OK);
        EXPECT_EQ(arc_inv_collection_count(w, crafter), 1);
        EXPECT_EQ(raw_proto_of(w, arc_inv_collection_at(w, crafter, 0)), 501u);
        arc_inv_world_destroy(w);
    }

    /* A single stack of 1 does not. */
    {
        arc_inv_world *w = arc_inv_world_create();
        int32_t crafter = mk_crafter(w);
        int32_t a = mk_item(w, crafter, 200, 1, 0);
        int32_t res = 0;
        EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 1,
                                                 NULL, NULL, &res),
                  ARC_MT_ENOENT);
        EXPECT_EQ(arc_inv_collection_count(w, crafter), 1);
        EXPECT_EQ(arc_inv_collection_at(w, crafter, 0), a);
        arc_inv_world_destroy(w);
    }

    /* Two separate single stacks both go. */
    {
        arc_inv_world *w = arc_inv_world_create();
        int32_t crafter = mk_crafter(w);
        (void)mk_item(w, crafter, 200, 1, 0);
        (void)mk_item(w, crafter, 200, 1, 1);
        int32_t res = 0;
        EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 1,
                                                 NULL, NULL, &res),
                  ARC_MT_OK);
        EXPECT_EQ(arc_inv_collection_count(w, crafter), 1);
        arc_inv_world_destroy(w);
    }
}

/* --- skill gate: insufficient rank refuses without consuming --------------- */
static void test_skill_gate(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 5), ARC_MT_OK);

    arc_inv_world *w = arc_inv_world_create();
    int32_t crafter = mk_crafter(w);
    int32_t a = mk_item(w, crafter, 100, 1, 0);
    int32_t b = mk_item(w, crafter, 101, 1, 1);
    arc_mt_schematic sc = mk_schem(5, 100, 101, 500);

    int32_t res = 0;
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 3, 2,
                                             NULL, NULL, &res),
              ARC_MT_ESKILL);
    /* Refused before the transaction: ingredients intact. */
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 2);
    EXPECT_EQ(arc_inv_quantity(w, a), 1);
    EXPECT_EQ(arc_inv_quantity(w, b), 1);

    /* Adequate rank commits. */
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 3, 3,
                                             NULL, NULL, &res),
              ARC_MT_OK);
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 1);

    arc_inv_world_destroy(w);
}

/* --- learned gate ----------------------------------------------------------- */
static void test_learned_gate(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7); /* nothing learned yet */

    arc_inv_world *w = arc_inv_world_create();
    int32_t crafter = mk_crafter(w);
    int32_t a = mk_item(w, crafter, 100, 1, 0);
    (void)mk_item(w, crafter, 101, 1, 1);
    arc_mt_schematic sc = mk_schem(6, 100, 101, 500);

    int32_t res = 0;
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 0, 0,
                                             NULL, NULL, &res),
              ARC_MT_ENOTLEARNED);
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 2);
    EXPECT_EQ(arc_inv_quantity(w, a), 1);

    /* Nonpositive / out-of-range keys can never be learned: they are
     * refused instead of silently bypassing the learned gate. */
    {
        arc_mt_state fresh;
        arc_mt_state_init(&fresh, ARC_MT_FLOOR_BLOCK, 3);
        arc_mt_schematic bad = mk_schem(0, 100, 101, 500);
        EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &bad, &fresh,
                                                 0, 9, NULL, NULL, &res),
                  ARC_MT_ENOTLEARNED);
        bad.schematic_index = -7;
        EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &bad, &fresh,
                                                 0, 9, NULL, NULL, &res),
                  ARC_MT_ENOTLEARNED);
        bad.schematic_index = ARC_MT_KNOWN_SCHEMATICS_MAX + 1;
        EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &bad, &fresh,
                                                 0, 9, NULL, NULL, &res),
                  ARC_MT_ENOTLEARNED);
    }

    /* Learning the exact key unlocks the same recipe. */
    EXPECT_EQ(arc_mt_learn_schematic(&st, 6), ARC_MT_OK);
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 0, 0,
                                             NULL, NULL, &res),
              ARC_MT_OK);

    arc_inv_world_destroy(w);
}

/* --- learned-schematic persistence round-trip ------------------------------- */
static void test_known_schematics_persistence(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7);
    EXPECT_EQ(arc_mt_known_schematic_count(&st), 0);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 0), ARC_MT_EINVAL);
    EXPECT_EQ(arc_mt_learn_schematic(&st, ARC_MT_KNOWN_SCHEMATICS_MAX + 1),
              ARC_MT_EINVAL);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 1), ARC_MT_OK);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 4), ARC_MT_OK);
    EXPECT_EQ(arc_mt_learn_schematic(&st, ARC_MT_KNOWN_SCHEMATICS_MAX), ARC_MT_OK);
    EXPECT_EQ(arc_mt_known_schematic_count(&st), 3);
    EXPECT_EQ(arc_mt_knows_schematic(&st, 0), 0);
    EXPECT_EQ(arc_mt_knows_schematic(&st, ARC_MT_KNOWN_SCHEMATICS_MAX + 1), 0);

    /* Pack -> unpack into a fresh state reproduces the exact set. */
    uint8_t buf[ARC_MT_KNOWN_SCHEMATICS_BYTES];
    size_t len = 0;
    EXPECT_EQ(arc_mt_pack_known_schematics(&st, buf, sizeof buf, &len), ARC_MT_OK);
    EXPECT_EQ(len, (size_t)ARC_MT_KNOWN_SCHEMATICS_BYTES);

    arc_mt_state loaded;
    arc_mt_state_init(&loaded, ARC_MT_FLOOR_BLOCK, 99);
    EXPECT_EQ(arc_mt_unpack_known_schematics(&loaded, buf, len), ARC_MT_OK);
    EXPECT_EQ(arc_mt_knows_schematic(&loaded, 1), 1);
    EXPECT_EQ(arc_mt_knows_schematic(&loaded, 4), 1);
    EXPECT_EQ(arc_mt_knows_schematic(&loaded, ARC_MT_KNOWN_SCHEMATICS_MAX), 1);
    EXPECT_EQ(arc_mt_knows_schematic(&loaded, 2), 0);
    EXPECT_EQ(arc_mt_known_schematic_count(&loaded), 3);

    /* Unpack REPLACES: a state that knew 2 loses it to the restore. */
    EXPECT_EQ(arc_mt_learn_schematic(&loaded, 2), ARC_MT_OK);
    EXPECT_EQ(arc_mt_unpack_known_schematics(&loaded, buf, len), ARC_MT_OK);
    EXPECT_EQ(arc_mt_knows_schematic(&loaded, 2), 0);

    /* Fail-closed short buffer leaves the state untouched. */
    EXPECT_EQ(arc_mt_unpack_known_schematics(&loaded, buf, len - 1), ARC_MT_EINVAL);
    EXPECT_EQ(arc_mt_known_schematic_count(&loaded), 3);

    EXPECT_EQ(arc_mt_pack_known_schematics(&st, buf, 2, NULL), ARC_MT_EINVAL);

    {
        arc_mt_state st8;
        arc_mt_state_init(&st8, ARC_MT_FLOOR_BLOCK, 11);
        for (int idx = 5; idx <= 8; idx++) {
            EXPECT_EQ(arc_mt_learn_schematic(&st8, idx), ARC_MT_OK);
        }
        EXPECT_EQ(arc_mt_known_schematic_count(&st8), 4);

        uint8_t buf8[ARC_MT_KNOWN_SCHEMATICS_BYTES];
        size_t len8 = 0;
        EXPECT_EQ(arc_mt_pack_known_schematics(&st8, buf8, sizeof buf8, &len8), ARC_MT_OK);

        arc_mt_state loaded8;
        arc_mt_state_init(&loaded8, ARC_MT_FLOOR_BLOCK, 22);
        EXPECT_EQ(arc_mt_unpack_known_schematics(&loaded8, buf8, len8), ARC_MT_OK);
        for (int idx = 5; idx <= 8; idx++) {
            EXPECT_EQ(arc_mt_knows_schematic(&loaded8, idx), 1);
        }
        EXPECT_EQ(arc_mt_knows_schematic(&loaded8, 4), 0);

        arc_inv_world *w8 = arc_inv_world_create();
        int32_t c8 = mk_crafter(w8);
        (void)mk_item(w8, c8, 200, 1, 0);
        (void)mk_item(w8, c8, 201, 1, 1);
        arc_mt_schematic sc8 = mk_schem(8, 200, 201, 600);
        int32_t res8 = 0;
        EXPECT_EQ(arc_mt_craft_schematic_checked(w8, c8, &sc8, &loaded8, 1, 1,
                                                 NULL, NULL, &res8),
                  ARC_MT_OK);
        EXPECT_EQ(arc_inv_collection_count(w8, c8), 1);
        EXPECT_EQ(raw_proto_of(w8, arc_inv_collection_at(w8, c8, 0)), 600u);
        arc_inv_world_destroy(w8);
    }
}

/* --- barter interplay: vendor holder vs crafter pack ------------------------ */
static void test_barter_interplay(void)
{
    arc_mt_state st;
    arc_mt_state_init(&st, ARC_MT_FLOOR_BLOCK, 7);
    EXPECT_EQ(arc_mt_learn_schematic(&st, 7), ARC_MT_OK);

    arc_inv_world *w = arc_inv_world_create();
    int32_t crafter = mk_crafter(w);
    int32_t vendor = 0;
    EXPECT_EQ(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &vendor), ARC_INV_OK);
    arc_mt_schematic sc = mk_schem(7, 100, 101, 500);

    /* Vendor stock only: crafting must not count another holder's items. */
    int32_t va = mk_item(w, vendor, 100, 1, 0);
    int32_t vb = mk_item(w, vendor, 101, 1, 1);
    int32_t res = 0;
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 1,
                                             NULL, NULL, &res),
              ARC_MT_ENOENT);

    /* Buy both components (atomic capped transfers, like the host shop). */
    EXPECT_EQ(arc_inv_transfer_from(w, va, vendor, crafter, 0, 16), ARC_INV_OK);
    EXPECT_EQ(arc_inv_transfer_from(w, vb, vendor, crafter, 1, 16), ARC_INV_OK);
    EXPECT_EQ(arc_inv_collection_count(w, vendor), 0);
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 2);

    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 1,
                                             NULL, NULL, &res),
              ARC_MT_OK);
    /* No double counting: the components existed once, are gone once, and
     * exactly one result exists in the crafter pack. */
    EXPECT_EQ(arc_inv_collection_count(w, crafter), 1);
    EXPECT_EQ(raw_proto_of(w, arc_inv_collection_at(w, crafter, 0)), 500u);
    EXPECT_EQ(arc_inv_collection_count(w, vendor), 0);

    /* Selling the result back and restocking the vendor with fresh stock
     * must not resurrect consumable components in the crafter pack. */
    int32_t sold = arc_inv_collection_at(w, crafter, 0);
    EXPECT_EQ(arc_inv_transfer_from(w, sold, crafter, vendor, 0, 16), ARC_INV_OK);
    (void)mk_item(w, vendor, 100, 4, 1); /* restock: new uid, vendor side */
    EXPECT_EQ(arc_mt_craft_schematic_checked(w, crafter, &sc, &st, 1, 1,
                                             NULL, NULL, &res),
              ARC_MT_ENOENT);
    EXPECT_EQ(arc_inv_quantity(w, arc_inv_collection_at(w, vendor, 1)), 4);

    arc_inv_world_destroy(w);
}

int main(void)
{
    test_missing_ingredients();
    test_exact_ingredients();
    test_excess_ingredients();
    test_same_component_recipe();
    test_skill_gate();
    test_learned_gate();
    test_known_schematics_persistence();
    test_barter_interplay();

    if (fails) {
        printf("mt_craft_ingredients: %d FAILURE(S)\n", fails);
        return 1;
    }
    printf("mt_craft_ingredients: all tests passed\n");
    return 0;
}
