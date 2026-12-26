/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-15 barter / InvenSource / co-op tests (B-086, inventory-barter.md §16).
 * Synthetic fixtures only — no game data, no SDL, no VFS (LEGAL §3). Covers the
 * barter-side acceptance scenarios T-INV-7 (atomic transfer), T-INV-8 (price
 * hook ordering invariants), T-INV-9 (InvenSource seeding + deterministic
 * restock), T-INV-12 (co-op ownership gate) and T-INV-13 (determinism). */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "game/barter.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* T-INV-7 — a barter is atomic: both the item and the gold move, or neither;
 * total gold is conserved across the two holders. */
static void t_atomic_transfer(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, vendor, sword;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &vendor) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sword) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, sword, 200) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, vendor, sword, 0) == ARC_INV_OK);
    EXPECT(arc_inv_adjust_gold(w, pc, 300, NULL) == ARC_INV_OK);
    int32_t total_before = arc_inv_gold(w, pc) + arc_inv_gold(w, vendor);

    int32_t price = 0;
    EXPECT(arc_barter_buy(w, NULL, pc, vendor, sword, NULL, 0, &price) == ARC_INV_OK);
    EXPECT(price == 300);                            /* 200 * 3/2 (default)      */
    EXPECT(arc_inv_parent(w, sword) == pc);
    EXPECT(arc_inv_gold(w, pc) == 0 && arc_inv_gold(w, vendor) == 300);
    EXPECT(arc_inv_gold(w, pc) + arc_inv_gold(w, vendor) == total_before); /* conserved */

    /* broke buyer: nothing moves. Sell the sword back first so vendor holds it. */
    EXPECT(arc_barter_sell(w, NULL, pc, vendor, sword, NULL, 0, &price) == ARC_INV_OK);
    EXPECT(price == 100 && arc_inv_parent(w, sword) == vendor);
    EXPECT(arc_inv_gold(w, pc) == 100 && arc_inv_gold(w, vendor) == 200);
    /* pc has 100, a buy costs 300 -> ESTATE, graph + gold unchanged. */
    int32_t pcg = arc_inv_gold(w, pc), vg = arc_inv_gold(w, vendor);
    EXPECT(arc_barter_buy(w, NULL, pc, vendor, sword, NULL, 0, &price) == ARC_INV_ESTATE);
    EXPECT(arc_inv_parent(w, sword) == vendor);
    EXPECT(arc_inv_gold(w, pc) == pcg && arc_inv_gold(w, vendor) == vg);
    /* buying an item the vendor does not hold -> ENOTFOUND. */
    int32_t loose;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &loose) == ARC_INV_OK);
    EXPECT(arc_barter_buy(w, NULL, pc, vendor, loose, NULL, 0, &price) == ARC_INV_ENOTFOUND);

    /* the raw transfer primitive flips parent + collections. */
    EXPECT(arc_inv_transfer(w, sword, pc, 0) == ARC_INV_OK);
    EXPECT(arc_inv_parent(w, sword) == pc);
    EXPECT(arc_inv_collection_count(w, vendor) == 0);
    EXPECT(arc_inv_collection_count(w, pc) == 1);
    arc_inv_world_destroy(w);
}

/* T-INV-8 — price ordering invariants: buy >= sell; higher skill/reaction
 * lowers buy and raises sell monotonically. Never asserts a specific number. */
static void t_price_invariants(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t item;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &item) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, item, 500) == ARC_INV_OK);
    EXPECT(arc_inv_set_magic_worth(w, item, 2000) == ARC_INV_OK);

    arc_barter_ctx lo = { 0, 0 }, hi = { 120, 80 };
    int32_t buy_lo  = arc_barter_price(NULL, w, item, &lo, ARC_BARTER_BUY);
    int32_t sell_lo = arc_barter_price(NULL, w, item, &lo, ARC_BARTER_SELL);
    int32_t buy_hi  = arc_barter_price(NULL, w, item, &hi, ARC_BARTER_BUY);
    int32_t sell_hi = arc_barter_price(NULL, w, item, &hi, ARC_BARTER_SELL);
    EXPECT(buy_lo  >= sell_lo);                       /* buy >= sell             */
    EXPECT(buy_hi  >= sell_hi);
    EXPECT(buy_hi  <  buy_lo);                        /* better haggle -> cheaper buy */
    EXPECT(sell_hi >  sell_lo);                       /* ... and better sell      */

    /* identification gates worth: an identified magic item is worth more. */
    int32_t unid = arc_barter_price(NULL, w, item, &lo, ARC_BARTER_BUY);
    EXPECT(arc_inv_set_flags(w, item, ARC_IF_MAGICAL | ARC_IF_IDENTIFIED) == ARC_INV_OK);
    int32_t ident = arc_barter_price(NULL, w, item, &lo, ARC_BARTER_BUY);
    EXPECT(ident > unid);                             /* magic worth applies      */
    EXPECT(arc_barter_price(NULL, w, 999, &lo, ARC_BARTER_BUY) == 0);  /* bad item */
    arc_inv_world_destroy(w);
}

static void t_arcanum_price(void) {
    arc_inv_world *w = arc_inv_world_create();
    arc_barter_rules rules = { .price = arc_barter_arcanum_price };
    int32_t item;
    EXPECT(arc_barter_arcanum_price(NULL, w, 0, NULL, ARC_BARTER_BUY) == 0);
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &item) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, item, 500) == ARC_INV_OK);
    EXPECT(arc_inv_set_magic_worth(w, item, 1000) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, item, 2) == ARC_INV_OK);
    EXPECT(arc_inv_set_flags(w, item, ARC_IF_MAGICAL) == ARC_INV_OK);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_BUY) == 1600);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_SELL) == 450);
    EXPECT(arc_inv_set_flags(w, item, ARC_IF_IDENTIFIED) == ARC_INV_OK);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_BUY) == 1600);

    arc_barter_ctx neutral = { 0, 50 };
    arc_barter_ctx low_reaction = { 0, 0 };
    arc_barter_ctx best = { 20, 100 };
    int32_t low_buy = arc_barter_price(&rules, w, item, &low_reaction, ARC_BARTER_BUY);
    int32_t low_sell = arc_barter_price(&rules, w, item, &low_reaction, ARC_BARTER_SELL);
    int32_t best_buy = arc_barter_price(&rules, w, item, &best, ARC_BARTER_BUY);
    int32_t best_sell = arc_barter_price(&rules, w, item, &best, ARC_BARTER_SELL);
    EXPECT(low_buy > arc_barter_price(&rules, w, item, &neutral, ARC_BARTER_BUY));
    EXPECT(low_sell < arc_barter_price(&rules, w, item, &neutral, ARC_BARTER_SELL));
    EXPECT(low_buy >= low_sell && low_sell >= 1);
    EXPECT(best_buy >= best_sell && best_sell >= 1);

    /* Check adjacent skill and reaction values independently across the curve. */
    for (int32_t skill = 0; skill <= 20; skill++) {
        for (int32_t reaction = 0; reaction <= 100; reaction++) {
            arc_barter_ctx ctx = { skill, reaction };
            arc_barter_ctx more_skill = { skill + 1, reaction };
            arc_barter_ctx more_reaction = { skill, reaction + 1 };
            int32_t buy = arc_barter_price(&rules, w, item, &ctx, ARC_BARTER_BUY);
            int32_t sell = arc_barter_price(&rules, w, item, &ctx, ARC_BARTER_SELL);
            EXPECT(buy > sell);
            EXPECT(arc_barter_price(&rules, w, item, &more_skill, ARC_BARTER_BUY) <= buy);
            EXPECT(arc_barter_price(&rules, w, item, &more_skill, ARC_BARTER_SELL) >= sell);
            EXPECT(arc_barter_price(&rules, w, item, &more_reaction, ARC_BARTER_BUY) <= buy);
            EXPECT(arc_barter_price(&rules, w, item, &more_reaction, ARC_BARTER_SELL) >= sell);
        }
    }

    arc_barter_ctx low = { INT32_MIN, INT32_MIN };
    arc_barter_ctx high = { INT32_MAX, INT32_MAX };
    EXPECT(arc_barter_price(&rules, w, item, &low, ARC_BARTER_BUY) == 1750);
    EXPECT(arc_barter_price(&rules, w, item, &low, ARC_BARTER_SELL) == 300);
    EXPECT(arc_barter_price(&rules, w, item, &high, ARC_BARTER_BUY) == 1100);
    EXPECT(arc_barter_price(&rules, w, item, &high, ARC_BARTER_SELL) == 950);

    EXPECT(arc_inv_set_flags(w, item, ARC_IF_MAGICAL | ARC_IF_IDENTIFIED) == ARC_INV_OK);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_BUY) == 3200);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_SELL) == 900);
    EXPECT(arc_inv_set_magic_worth(w, item, -1) == ARC_INV_OK);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_BUY) == ARC_BARTER_FLOOR);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_SELL) == ARC_BARTER_FLOOR);

    /* Force the worth-times-permille multiplication past INT64_MAX. */
    arc_inv_rules inventory_rules = { .stack_cap = INT32_MAX };
    arc_inv_world_set_rules(w, &inventory_rules);
    EXPECT(arc_inv_set_quantity(w, item, INT32_MAX) == ARC_INV_OK);
    EXPECT(arc_inv_set_magic_worth(w, item, INT32_MAX) == ARC_INV_OK);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_BUY) == INT32_MAX);
    EXPECT(arc_barter_price(&rules, w, item, NULL, ARC_BARTER_SELL) == INT32_MAX);
    arc_inv_world_destroy(w);
}

/* T-INV-9 — InvenSource seeds a vendor deterministically; restocking with a
 * fresh RNG of the same seed reproduces the stock. */
static size_t seed_vendor(arc_inv_world *w, int32_t vendor, uint32_t seed) {
    static const arc_invensource_row rows[] = {
        { ARC_ITEM_WEAPON, 0, 1,  100 },  /* always                             */
        { ARC_ITEM_AMMO,   0, 50, 100 },  /* always, a stack of 50              */
        { ARC_ITEM_ARMOR,  0, 1,  50  },  /* 50% chance                         */
        { ARC_ITEM_SCROLL, 0, 1,  25  },  /* 25% chance                         */
    };
    arc_invensource src = { rows, sizeof rows / sizeof rows[0] };
    arc_inv_rng rng; arc_inv_rng_seed(&rng, seed);
    EXPECT(arc_barter_seed(w, vendor, &src, &rng) == ARC_INV_OK);
    return arc_inv_collection_count(w, vendor);
}
static void t_invensource(void) {
    arc_inv_world *w1 = arc_inv_world_create(), *w2 = arc_inv_world_create();
    int32_t v1, v2;
    EXPECT(arc_inv_new(w1, ARC_ITEM_CONTAINER, 0, &v1) == ARC_INV_OK);
    EXPECT(arc_inv_new(w2, ARC_ITEM_CONTAINER, 0, &v2) == ARC_INV_OK);
    size_t n1 = seed_vendor(w1, v1, 0xC0FFEEu);
    size_t n2 = seed_vendor(w2, v2, 0xC0FFEEu);
    EXPECT(n1 == n2 && n1 >= 2);                      /* the two always-rows      */
    /* the always-rows: a weapon and a stack of 50 ammo are present. */
    EXPECT(arc_inv_object_type(w1, arc_inv_collection_at(w1, v1, 0)) == ARC_ITEM_WEAPON);
    int32_t ammo = arc_inv_collection_at(w1, v1, 1);
    EXPECT(arc_inv_object_type(w1, ammo) == ARC_ITEM_AMMO);
    EXPECT(arc_inv_quantity(w1, ammo) == 50);
    arc_inv_world_destroy(w1); arc_inv_world_destroy(w2);
}

/* T-INV-12 — co-op ownership gate (§11). */
static void t_coop_gate(void) {
    /* a story surface (dialogue / story merchant) is P1-only. */
    EXPECT(arc_coop_item_action_allowed(ARC_COOP_P1, 1, 0) == 1);
    EXPECT(arc_coop_item_action_allowed(ARC_COOP_P2, 1, 0) == 0);  /* ignored    */
    /* a scripted sim event (reward / auto-equip) always applies. */
    EXPECT(arc_coop_item_action_allowed(ARC_COOP_P2, 1, 1) == 1);
    /* a dialogue-free non-story container is open to P2 (D-017). */
    EXPECT(arc_coop_item_action_allowed(ARC_COOP_P2, 0, 0) == 1);
    EXPECT(arc_coop_item_action_allowed(ARC_COOP_P1, 0, 0) == 1);
}

/* T-INV-13 — determinism: the same scripted sequence (seeded restock + a
 * seeded "steal" roll + a barter) yields byte-identical graphs/gold twice. */
static int run_script(uint32_t seed, uint8_t *out, size_t cap, size_t *out_len,
                      int32_t *pc_gold, int32_t *vendor_gold) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, vendor;
    if (arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) != ARC_INV_OK) return -1;
    if (arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &vendor) != ARC_INV_OK) return -1;
    arc_inv_adjust_gold(w, pc, 1000, NULL);
    arc_inv_adjust_gold(w, vendor, 1000, NULL);
    seed_vendor(w, vendor, seed);
    /* a seeded 'ActionTryToSteal100Coins'-style roll off the integer PRNG. */
    arc_inv_rng rng; arc_inv_rng_seed(&rng, seed ^ 0x5151u);
    if (arc_inv_rng_range(&rng, 1, 100) <= 50) {
        arc_inv_adjust_gold(w, vendor, -100, NULL);
        arc_inv_adjust_gold(w, pc, 100, NULL);
    }
    /* buy the vendor's first stocked item (a weapon worth default 0 -> floor). */
    int32_t item = arc_inv_collection_at(w, vendor, 0);
    arc_inv_set_base_worth(w, item, 120);
    int32_t price = 0;
    arc_barter_buy(w, NULL, pc, vendor, item, NULL, 0, &price);
    *pc_gold = arc_inv_gold(w, pc);
    *vendor_gold = arc_inv_gold(w, vendor);
    int rc = arc_inv_pack(w, vendor, out, cap, out_len);
    arc_inv_world_destroy(w);
    return rc;
}
static void t_determinism(void) {
    uint8_t a[1024], b[1024]; size_t na = 0, nb = 0;
    int32_t pa, va, pb, vb;
    EXPECT(run_script(0xABCD1234u, a, sizeof a, &na, &pa, &va) == ARC_INV_OK);
    EXPECT(run_script(0xABCD1234u, b, sizeof b, &nb, &pb, &vb) == ARC_INV_OK);
    EXPECT(na == nb && na > 0 && memcmp(a, b, na) == 0);  /* identical graph     */
    EXPECT(pa == pb && va == vb);                         /* identical gold      */
    arc_inv_world *dummy = arc_inv_world_create();        /* rng sanity          */
    (void)dummy; arc_inv_world_destroy(dummy);
}

/* Finding 1 regression: mul_sat overflow with large worth/quantity/markup */
static void t_price_overflow_regression(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t item;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &item) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, item, INT32_MAX) == ARC_INV_OK);
    arc_barter_rules r; memset(&r, 0, sizeof r);
    r.buy_num = INT32_MAX;
    r.buy_den = 1;
    r.haggle_span = INT32_MAX / 2;
    arc_barter_ctx ctx = { INT32_MAX / 8, INT32_MAX / 8 };
    int32_t price = arc_barter_price(&r, w, item, &ctx, ARC_BARTER_BUY);
    EXPECT(price == INT32_MAX);

    int32_t ammo;
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &ammo) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, ammo, INT32_MAX) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, ammo, 32767) == ARC_INV_OK);
    price = arc_barter_price(NULL, w, ammo, NULL, ARC_BARTER_BUY);
    EXPECT(price == INT32_MAX);
    arc_inv_world_destroy(w);
}

/* Finding 2 regression: arc_inv_rng_range boundary ranges */
static void t_rng_range_boundaries_regression(void) {
    arc_inv_rng rng;
    arc_inv_rng_seed(&rng, 0x12345678u);
    for (int i = 0; i < 50; i++) {
        int32_t v = arc_inv_rng_range(&rng, INT32_MIN, INT32_MAX);
        (void)v;
    }
    for (int i = 0; i < 50; i++) {
        int32_t v = arc_inv_rng_range(&rng, -2000000000, 2000000000);
        EXPECT(v >= -2000000000 && v <= 2000000000);
    }
    for (int i = 0; i < 20; i++) {
        int32_t v = arc_inv_rng_range(&rng, 1000, -1000);
        EXPECT(v >= -1000 && v <= 1000);
    }
}

/* Findings 6 & 7 regressions: trade parameter guards and no object leaks on seed error */
static int32_t custom_negative_price(void *user, const arc_inv_world *w, int32_t item,
                                     const arc_barter_ctx *ctx, int direction) {
    (void)user; (void)w; (void)item; (void)ctx; (void)direction;
    return -500;
}

static void t_barter_trade_guards_regression(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, vendor, sword;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &vendor) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sword) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, sword, 100) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, vendor, sword, 0) == ARC_INV_OK);
    EXPECT(arc_inv_adjust_gold(w, pc, 500, NULL) == ARC_INV_OK);

    /* Finding 6: barter into equip slot location < 0 is rejected */
    int32_t price = 0;
    EXPECT(arc_barter_buy(w, NULL, pc, vendor, sword, NULL, ARC_INV_EQUIP(0), &price) == ARC_INV_ERANGE);
    EXPECT(arc_inv_parent(w, sword) == vendor);
    EXPECT(arc_inv_gold(w, pc) == 500 && arc_inv_gold(w, vendor) == 0);

    /* Finding 7: payer == payee is rejected */
    EXPECT(arc_barter_buy(w, NULL, vendor, vendor, sword, NULL, 0, &price) == ARC_INV_EINVAL);
    EXPECT(arc_inv_parent(w, sword) == vendor);

    /* Finding 7: custom negative price hook is rejected, no gold modification */
    arc_barter_rules neg_rules; memset(&neg_rules, 0, sizeof neg_rules);
    neg_rules.price = custom_negative_price;
    EXPECT(arc_barter_buy(w, &neg_rules, pc, vendor, sword, NULL, 0, &price) == ARC_INV_ERANGE);
    EXPECT(arc_inv_parent(w, sword) == vendor);
    EXPECT(arc_inv_gold(w, pc) == 500 && arc_inv_gold(w, vendor) == 0);

    /* Finding 7: arc_barter_seed leaks no objects on failure */
    static const arc_invensource_row bad_rows[] = {
        { ARC_ITEM_WEAPON, 9999, 1, 100 }, /* invalid proto */
    };
    arc_invensource bad_src = { bad_rows, 1 };
    arc_inv_rng rng; arc_inv_rng_seed(&rng, 12345);
    size_t before_cnt = arc_inv_collection_count(w, vendor);
    EXPECT(arc_barter_seed(w, vendor, &bad_src, &rng) == ARC_INV_ERANGE);
    EXPECT(arc_inv_collection_count(w, vendor) == before_cnt);
    /* Verify handle 4 (sword was 3) is not alive in w */
    EXPECT(arc_inv_is_valid(w, 4) == 0);

    arc_inv_world_destroy(w);
}

static void t_invensource_mes_parser(void) {
    const char *sample =
        "Syntax:\n"
        "// Comment line ignored\n"
        "{0}{Reserved: 0,0}\n"
        "{1}{General Store Rural: 500,1500 100,7038 80, 6029 100,15179, 33,15213}\n"
        "{42}{Battered Crate: -100, 50 50,10059 100,7039}\n"
        "{99}{Debt Chest: -100,-20 100,7041}\n";
    arc_invensource_table tbl;
    EXPECT(arc_invensource_parse_mes_buf((const uint8_t *)sample, strlen(sample), &tbl) == ARC_INV_OK);
    EXPECT(tbl.count == 3);
    EXPECT(arc_invensource_find(&tbl, 0) == NULL);

    const arc_invensource_def *d1 = arc_invensource_find(&tbl, 1);
    EXPECT(d1 != NULL);
    EXPECT(strcmp(d1->name, "General Store Rural") == 0);
    EXPECT(d1->gold_min == 500 && d1->gold_max == 1500);
    EXPECT(d1->item_count == 4);
    EXPECT(d1->items[0].chance == 100 && d1->items[0].desc_enum == 7038 && d1->items[0].proto_id == 7058);
    EXPECT(d1->items[1].chance == 80  && d1->items[1].desc_enum == 6029 && d1->items[1].proto_id == 6049);
    EXPECT(d1->items[2].chance == 100 && d1->items[2].desc_enum == 15179 && d1->items[2].proto_id == 15199);
    EXPECT(d1->items[3].chance == 33  && d1->items[3].desc_enum == 15213 && d1->items[3].proto_id == 15233);

    const arc_invensource_def *d42 = arc_invensource_find(&tbl, 42);
    EXPECT(d42 != NULL);
    EXPECT(d42->gold_min == -100 && d42->gold_max == 50);
    EXPECT(d42->item_count == 2);

    const arc_invensource_def *d99 = arc_invensource_find(&tbl, 99);
    EXPECT(d99 != NULL);
    arc_inv_rng rng;
    arc_inv_rng_seed(&rng, 77u);
    EXPECT(arc_invensource_roll_gold(d99, &rng) == 0); /* negative range clamps to >= 0 */

    int32_t g1 = arc_invensource_roll_gold(d1, &rng);
    EXPECT(g1 >= 500 && g1 <= 1500);

    arc_invensource_free(&tbl);
}

int main(void) {
    t_atomic_transfer();
    t_price_invariants();
    t_arcanum_price();
    t_invensource();
    t_coop_gate();
    t_determinism();
    t_price_overflow_regression();
    t_rng_range_boundaries_regression();
    t_barter_trade_guards_regression();
    t_invensource_mes_parser();
    if (fails) { printf("test_barter: %d FAILED\n", fails); return 1; }
    printf("test_barter: OK\n");
    return 0;
}
