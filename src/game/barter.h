/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-15 barter pricing + InvenSource seeding + co-op ownership gate
 * (docs/spec/inventory-barter.md §8/§11), B-086. Pure, integer-only, libc only;
 * builds on the item/inventory store in inventory.h. Barter is a TransferItem +
 * AdjustGold pair priced by a hook (§8.1); the price FORMULA and the
 * InvenSource/AutoEquip tables are PROVISIONAL behind named constants / hooks,
 * each citing its spike (INV-PRICE/INV-HAGGLE/INV-INVENSOURCE/INV-RESTOCK). We
 * do NOT bake a price formula or a restock timer (§17, §563 impl note). */
#ifndef ARCPORT_GAME_BARTER_H
#define ARCPORT_GAME_BARTER_H

#include <stddef.h>
#include <stdint.h>

#include "game/inventory.h"

/* Transaction direction (§8.2). BUY = PC buys from the vendor (marked up);
 * SELL = PC sells to the vendor (marked down). */
enum { ARC_BARTER_BUY = 0, ARC_BARTER_SELL = 1 };

/* The barter relationship inputs that shift the spread (§8.2). Which skill/stat
 * is "barter" and how reaction/reputation combine is INV-HAGGLE -> B-078; this
 * struct names them by role, not by a pinned curve. */
typedef struct arc_barter_ctx {
    int32_t pc_barter_skill;   /* INV-HAGGLE: the PC's barter-relevant skill    */
    int32_t vendor_reaction;   /* INV-HAGGLE: vendor reaction toward the PC     */
} arc_barter_ctx;

/* Provisional price config. A NULL `price` hook uses the built-in default
 * (arc_barter_default_price). All multipliers are integer ratios; every value
 * is UNVERIFIED (INV-PRICE/INV-HAGGLE). <= 0 denominators/spans fall back to the
 * ARC_BARTER_* defaults so a zero-initialised struct is valid. */
typedef struct arc_barter_rules {
    void   *user;
    int32_t buy_num,  buy_den;    /* INV-PRICE buy markup  (>1): default 3/2     */
    int32_t sell_num, sell_den;   /* INV-PRICE sell markup (<1): default 1/2     */
    int32_t price_floor;          /* INV-PRICE min price: default ARC_BARTER_FLOOR*/
    int32_t haggle_span;          /* INV-HAGGLE scale: default ARC_BARTER_SPAN    */
    int32_t (*price)(void *user, const arc_inv_world *w, int32_t item,
                     const arc_barter_ctx *ctx, int direction);
} arc_barter_rules;

/* PROVISIONAL price constants (all UNVERIFIED -> B-078). */
#define ARC_BARTER_BUY_NUM   3
#define ARC_BARTER_BUY_DEN   2        /* 1.5x markup on a PC buy                 */
#define ARC_BARTER_SELL_NUM  1
#define ARC_BARTER_SELL_DEN  2        /* 0.5x on a PC sell                       */
#define ARC_BARTER_FLOOR     1        /* price never below this                  */
#define ARC_BARTER_SPAN      1000     /* haggle scale; adj is clamped to +-SPAN/4 */

/* The built-in provisional price hook (§8.2): integer-only, deterministic,
 * truncating division. base = (identified magic item ? magic worth : base
 * worth) * quantity; buy >= sell always; a higher skill/reaction lowers the buy
 * and raises the sell monotonically (§16 T-INV-8). Returns a clamped price in
 * [floor, INT32_MAX]; a bad item returns 0. */
int32_t arc_barter_default_price(void *user, const arc_inv_world *w, int32_t item,
                                 const arc_barter_ctx *ctx, int direction);

/* Opt-in Arcanum-style price hook. Clamps pc_barter_skill to [0, 20] and
 * vendor_reaction to [0, 100]. A NULL context uses skill 0 and reaction 50.
 * The buy multiplier exceeds the sell multiplier, but final prices can tie
 * after truncation or clamping. Invalid items return 0. */
int32_t arc_barter_arcanum_price(void *user, const arc_inv_world *w, int32_t item,
                                 const arc_barter_ctx *ctx, int direction);

/* Price via the configured hook (or the default if rules/hook is NULL). */
int32_t arc_barter_price(const arc_barter_rules *rules, const arc_inv_world *w,
                         int32_t item, const arc_barter_ctx *ctx, int direction);

/* An atomic barter (§8.1 / §16 T-INV-7): moves `item` between PC and vendor AND
 * adjusts both golds by the computed price, or changes NOTHING on any failure
 * (insufficient gold, overflow, item not held by the counterparty, OOM). On
 * success `item` lands in the buyer's collection at pack cell `location`.
 * Returns ARC_INV_OK or an ARC_INV_* code; the price is written to *out_price. */
int arc_barter_buy(arc_inv_world *w, const arc_barter_rules *rules,
                   int32_t pc, int32_t vendor, int32_t item,
                   const arc_barter_ctx *ctx, int32_t location,
                   int32_t *out_price);
int arc_barter_sell(arc_inv_world *w, const arc_barter_rules *rules,
                    int32_t pc, int32_t vendor, int32_t item,
                    const arc_barter_ctx *ctx, int32_t location,
                    int32_t *out_price);

/* ---- InvenSource (§8.3): an OPAQUE keyed restock table (INV-INVENSOURCE). The
 * row shape (proto id, quantity, chance, category masks) is UNVERIFIED; this is
 * a minimal stand-in sufficient to seed a vendor deterministically. ---------- */
typedef struct arc_invensource_row {
    uint32_t object_type;   /* type to spawn                                    */
    int32_t  proto;         /* prototype handle to inherit fields from (0=none) */
    int32_t  quantity;      /* stack quantity (clamped to >=1)                  */
    int32_t  chance;        /* spawn chance percent [0,100]; >=100 = always     */
} arc_invensource_row;
typedef struct arc_invensource {
    const arc_invensource_row *rows;
    size_t                     n;
} arc_invensource;

/* A seeded integer PRNG (SA-06 §11 / §13): deterministic across arches, NEVER
 * rand(). xorshift32. */
typedef struct arc_inv_rng { uint32_t s; } arc_inv_rng;
void    arc_inv_rng_seed(arc_inv_rng *r, uint32_t seed);
int32_t arc_inv_rng_range(arc_inv_rng *r, int32_t lo, int32_t hi);  /* inclusive */

/* Seed `vendor`'s collection from an InvenSource list. Each row rolls its
 * `chance` against the seeded PRNG, then (on success) spawns one object placed
 * at the next pack cell. Deterministic for a given seed (§16 T-INV-9/§13).
 * Restock reconciliation (INV-RESTOCK) is NOT modelled — re-seeding with a
 * fresh RNG of the same seed reproduces the same stock. */
int arc_barter_seed(arc_inv_world *w, int32_t vendor, const arc_invensource *src,
                    arc_inv_rng *rng);

/* ---- co-op ownership gate (§11, SA-19/D-058; UNVERIFIED scope) ------------ */
enum { ARC_COOP_P1 = 0, ARC_COOP_P2 = 1 };
/* Is an item/barter action by `player` permitted? A SCRIPTED simulation event
 * (reward / auto-equip / timed transfer) is ALWAYS applied — it is not player
 * input (§11). Otherwise a story surface (any dialogue / story merchant) is
 * P1-only; a dialogue-free non-story surface is open to P2 (D-017). Returns 1 if
 * allowed, 0 if the action must be ignored (and never queued). */
int arc_coop_item_action_allowed(int player, int is_story_surface, int is_scripted);

/* ---- Parsed rules\InvenSource.mes table (B-134) -------------------------- */
typedef struct arc_invensource_item {
    int32_t chance;     /* spawn chance percent 0..100 */
    int32_t desc_enum;  /* raw description.mes enum (e.g. 6029) */
    int32_t proto_id;   /* desc_enum + 20 (proto number on disk) */
} arc_invensource_item;

typedef struct arc_invensource_def {
    int32_t               id;
    char                  name[64];
    int32_t               gold_min;
    int32_t               gold_max;
    arc_invensource_item *items;
    size_t                item_count;
    size_t                item_cap;
} arc_invensource_def;

typedef struct arc_invensource_table {
    arc_invensource_def *defs;
    size_t               count;
    size_t               cap;
} arc_invensource_table;

void arc_invensource_table_init(arc_invensource_table *t);
void arc_invensource_free(arc_invensource_table *t);
int  arc_invensource_parse_entry(int32_t id, const char *text, size_t text_len,
                                 arc_invensource_def *out);
int  arc_invensource_table_add(arc_invensource_table *t, int32_t id,
                               const char *text, size_t text_len);
int  arc_invensource_parse_mes_buf(const uint8_t *buf, size_t len,
                                   arc_invensource_table *out);
const arc_invensource_def *arc_invensource_find(const arc_invensource_table *t,
                                                int32_t id);
int32_t arc_invensource_roll_gold(const arc_invensource_def *def,
                                  arc_inv_rng *rng);

#endif /* ARCPORT_GAME_BARTER_H */
