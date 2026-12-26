/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-15 barter pricing + InvenSource seeding + co-op gate — see barter.h.
 * Pure, integer-only, libc only; builds only on inventory.h's public API. */
#include "game/barter.h"

/* Saturating signed 64-bit multiply (no UB; keeps the price math bounded even
 * if a caller supplies a huge markup numerator). */
static int64_t mul_sat(int64_t a, int64_t b) {
    if (a == 0 || b == 0) return 0;
    int neg = (a < 0) ^ (b < 0);
    uint64_t ua = (a < 0) ? 0ULL - (uint64_t)a : (uint64_t)a;
    uint64_t ub = (b < 0) ? 0ULL - (uint64_t)b : (uint64_t)b;
    uint64_t limit = neg ? (0ULL - (uint64_t)INT64_MIN) : (uint64_t)INT64_MAX;
    if (ua > limit / ub) return neg ? INT64_MIN : INT64_MAX;
    uint64_t ur = ua * ub;
    if (neg) return (ur == (uint64_t)INT64_MAX + 1ULL) ? INT64_MIN : -(int64_t)ur;
    return (int64_t)ur;
}

static int32_t clamp_i32(int64_t v, int64_t lo, int64_t hi) {
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return (int32_t)v;
}

int32_t arc_barter_default_price(void *user, const arc_inv_world *w, int32_t item,
                                 const arc_barter_ctx *ctx, int direction) {
    (void)user;
    if (!arc_inv_is_valid(w, item)) return 0;

    /* INV-PRICE base: an identified magic item uses its magic worth; otherwise
     * the plain worth (an unidentified magic item sells at the reduced worth,
     * §9). Whether there are one or two worths is UNVERIFIED. */
    uint32_t flags = arc_inv_flags(w, item);
    int32_t  unit  = ((flags & ARC_IF_MAGICAL) && (flags & ARC_IF_IDENTIFIED))
                         ? arc_inv_magic_worth(w, item)
                         : arc_inv_base_worth(w, item);
    if (unit < 0) unit = 0;
    int32_t qty = arc_inv_quantity(w, item);
    if (qty < 1) qty = 1;
    int64_t base = mul_sat(unit, qty);           /* total worth of the object    */

    /* defaults for a zero-initialised rules struct. */
    int32_t num  = (direction == ARC_BARTER_BUY) ? ARC_BARTER_BUY_NUM
                                                 : ARC_BARTER_SELL_NUM;
    int32_t den  = (direction == ARC_BARTER_BUY) ? ARC_BARTER_BUY_DEN
                                                 : ARC_BARTER_SELL_DEN;
    int32_t span = ARC_BARTER_SPAN;

    /* INV-HAGGLE: skill + reaction shift the spread, clamped to +-span/4 so the
     * buy price can never dip below the sell price (invariant, §16 T-INV-8). A
     * higher adj lowers a buy and raises a sell. */
    int32_t adj = 0;
    if (ctx) {
        int64_t a = (int64_t)ctx->pc_barter_skill + (int64_t)ctx->vendor_reaction;
        adj = clamp_i32(a, -(span / 4), span / 4);
    }
    int32_t factor = (direction == ARC_BARTER_BUY) ? (span - adj) : (span + adj);

    /* price = base * num/den * factor/span, truncating, >= floor. All int64. */
    int64_t p = mul_sat(base, num);
    p = mul_sat(p, factor);
    if (den > 0) p /= den; else p /= ARC_BARTER_BUY_DEN;
    if (span > 0) p /= span; else p /= ARC_BARTER_SPAN;
    if (p < ARC_BARTER_FLOOR) p = ARC_BARTER_FLOOR;
    return clamp_i32(p, ARC_BARTER_FLOOR, INT32_MAX);
}

int32_t arc_barter_arcanum_price(void *user, const arc_inv_world *w, int32_t item,
                                 const arc_barter_ctx *ctx, int direction) {
    (void)user;
    if (!arc_inv_is_valid(w, item)) return 0;

    uint32_t flags = arc_inv_flags(w, item);
    uint32_t magic_identified = ARC_IF_MAGICAL | ARC_IF_IDENTIFIED;
    int32_t unit = (flags & magic_identified) == magic_identified
                       ? arc_inv_magic_worth(w, item)
                       : arc_inv_base_worth(w, item);
    int32_t qty = clamp_i32(arc_inv_quantity(w, item), 1, INT32_MAX);
    int64_t base = mul_sat(clamp_i32(unit, 0, INT32_MAX), qty);

    int32_t haggle = ctx ? clamp_i32(ctx->pc_barter_skill, 0, 20) : 0;
    int32_t reaction = ctx ? clamp_i32(ctx->vendor_reaction, 0, 100) : 50;
    int32_t adjustment = clamp_i32(haggle * 20, 0, 350) + (reaction - 50) * 3;
    int32_t permille = direction == ARC_BARTER_BUY
                           ? clamp_i32(1600 - adjustment, 1050, 1800)
                           : clamp_i32(450 + adjustment, 150, 950);

    return clamp_i32(mul_sat(base, permille) / 1000, ARC_BARTER_FLOOR, INT32_MAX);
}

/* Price through the configured hook; applies the rules' markup/floor/span when
 * the default hook is in use. */
int32_t arc_barter_price(const arc_barter_rules *rules, const arc_inv_world *w,
                         int32_t item, const arc_barter_ctx *ctx, int direction) {
    if (rules && rules->price)
        return rules->price(rules->user, w, item, ctx, direction);
    if (!rules)
        return arc_barter_default_price(NULL, w, item, ctx, direction);

    /* default formula but honouring the caller's ratios/floor/span. */
    if (!arc_inv_is_valid(w, item)) return 0;
    uint32_t flags = arc_inv_flags(w, item);
    int32_t  unit  = ((flags & ARC_IF_MAGICAL) && (flags & ARC_IF_IDENTIFIED))
                         ? arc_inv_magic_worth(w, item)
                         : arc_inv_base_worth(w, item);
    if (unit < 0) unit = 0;
    int32_t qty = arc_inv_quantity(w, item);
    if (qty < 1) qty = 1;
    int64_t base = mul_sat(unit, qty);

    int32_t num = (direction == ARC_BARTER_BUY)
                      ? (rules->buy_num  > 0 ? rules->buy_num  : ARC_BARTER_BUY_NUM)
                      : (rules->sell_num > 0 ? rules->sell_num : ARC_BARTER_SELL_NUM);
    int32_t den = (direction == ARC_BARTER_BUY)
                      ? (rules->buy_den  > 0 ? rules->buy_den  : ARC_BARTER_BUY_DEN)
                      : (rules->sell_den > 0 ? rules->sell_den : ARC_BARTER_SELL_DEN);
    int32_t span  = rules->haggle_span > 0 ? rules->haggle_span : ARC_BARTER_SPAN;
    int32_t floor = rules->price_floor > 0 ? rules->price_floor : ARC_BARTER_FLOOR;

    int32_t adj = 0;
    if (ctx) {
        int64_t a = (int64_t)ctx->pc_barter_skill + (int64_t)ctx->vendor_reaction;
        adj = clamp_i32(a, -(span / 4), span / 4);
    }
    int32_t factor = (direction == ARC_BARTER_BUY) ? (span - adj) : (span + adj);
    int64_t p = mul_sat(base, num);
    p = mul_sat(p, factor);
    p /= den;
    p /= span;
    if (p < floor) p = floor;
    return clamp_i32(p, floor, INT32_MAX);
}

/* One direction of an atomic barter. `payer` pays `price` to `payee`; `item`
 * moves from `payee` to `payer` (BUY) — i.e. the counterparty always holds the
 * item and receives the gold. */
static int do_trade(arc_inv_world *w, int32_t payer, int32_t payee, int32_t item,
                    int32_t price, int32_t location) {
    if (payer == payee) return ARC_INV_EINVAL;
    if (price < 0 || location < 0) return ARC_INV_ERANGE;
    if (!arc_inv_is_valid(w, payer) || !arc_inv_is_valid(w, payee) ||
        !arc_inv_is_valid(w, item))
        return ARC_INV_ERANGE;
    if (arc_inv_parent(w, item) != payee) return ARC_INV_ENOTFOUND;
    if (!arc_inv_has_gold(w, payer, price)) return ARC_INV_ESTATE;      /* broke */
    /* overflow pre-check on the payee's gold so the gold step cannot fail. */
    if ((int64_t)arc_inv_gold(w, payee) + (int64_t)price > INT32_MAX)
        return ARC_INV_ERANGE;

    int rc;
    if ((rc = arc_inv_adjust_gold(w, payer, -price, NULL)) != ARC_INV_OK) return rc;
    if ((rc = arc_inv_adjust_gold(w, payee,  price, NULL)) != ARC_INV_OK) {
        arc_inv_adjust_gold(w, payer, price, NULL);       /* roll back          */
        return rc;
    }
    rc = arc_inv_transfer(w, item, payer, location);
    if (rc != ARC_INV_OK) {                               /* undo both golds    */
        arc_inv_adjust_gold(w, payer,  price, NULL);
        arc_inv_adjust_gold(w, payee, -price, NULL);
        return rc;
    }
    return ARC_INV_OK;
}

int arc_barter_buy(arc_inv_world *w, const arc_barter_rules *rules,
                   int32_t pc, int32_t vendor, int32_t item,
                   const arc_barter_ctx *ctx, int32_t location,
                   int32_t *out_price) {
    if (!w) return ARC_INV_EINVAL;
    int32_t price = arc_barter_price(rules, w, item, ctx, ARC_BARTER_BUY);
    int rc = do_trade(w, pc, vendor, item, price, location);   /* PC pays vendor */
    if (rc == ARC_INV_OK && out_price) *out_price = price;
    return rc;
}

int arc_barter_sell(arc_inv_world *w, const arc_barter_rules *rules,
                    int32_t pc, int32_t vendor, int32_t item,
                    const arc_barter_ctx *ctx, int32_t location,
                    int32_t *out_price) {
    if (!w) return ARC_INV_EINVAL;
    int32_t price = arc_barter_price(rules, w, item, ctx, ARC_BARTER_SELL);
    int rc = do_trade(w, vendor, pc, item, price, location);   /* vendor pays PC */
    if (rc == ARC_INV_OK && out_price) *out_price = price;
    return rc;
}

/* ---- seeded PRNG (xorshift32; SA-06 §11 determinism) ---------------------- */
void arc_inv_rng_seed(arc_inv_rng *r, uint32_t seed) {
    if (!r) return;
    r->s = seed ? seed : 0x9E3779B9u;      /* avoid the zero fixed point        */
}
int32_t arc_inv_rng_range(arc_inv_rng *r, int32_t lo, int32_t hi) {
    if (!r) return lo;
    if (hi < lo) { int32_t t = lo; lo = hi; hi = t; }
    uint32_t x = r->s ? r->s : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    r->s = x;
    uint64_t span = (uint64_t)((int64_t)hi - (int64_t)lo) + 1u;
    return (int32_t)((int64_t)lo + (int64_t)(x % span));
}

/* ---- InvenSource seeding (§8.3) ------------------------------------------- */
int arc_barter_seed(arc_inv_world *w, int32_t vendor, const arc_invensource *src,
                    arc_inv_rng *rng) {
    if (!w || !src || (src->n && !src->rows)) return ARC_INV_EINVAL;
    if (!arc_inv_is_valid(w, vendor)) return ARC_INV_ERANGE;

    size_t cell = arc_inv_collection_count(w, vendor);   /* append after stock  */
    for (size_t i = 0; i < src->n; i++) {
        const arc_invensource_row *row = &src->rows[i];
        int spawn = 1;
        if (row->chance < 100) {
            if (!rng) return ARC_INV_EINVAL;      /* a roll needs the PRNG       */
            spawn = arc_inv_rng_range(rng, 1, 100) <= row->chance;
        }
        if (!spawn) continue;

        int32_t h, rc;
        if ((rc = arc_inv_new(w, row->object_type, 0, &h)) != ARC_INV_OK) return rc;
        if (row->proto && (rc = arc_inv_set_proto(w, h, row->proto)) != ARC_INV_OK) {
            arc_inv_destroy(w, h);
            return rc;
        }
        if (arc_inv_is_stackable(w, h)) {
            int32_t q = row->quantity > 0 ? row->quantity : 1;
            if ((rc = arc_inv_set_quantity(w, h, q)) != ARC_INV_OK) {
                arc_inv_destroy(w, h);
                return rc;
            }
        }
        if ((rc = arc_inv_insert(w, vendor, h, (int32_t)cell)) != ARC_INV_OK) {
            arc_inv_destroy(w, h);
            return rc;
        }
        cell++;
    }
    return ARC_INV_OK;
}

/* ---- co-op ownership gate (§11) ------------------------------------------- */
int arc_coop_item_action_allowed(int player, int is_story_surface, int is_scripted) {
    if (is_scripted) return 1;                 /* a sim event, not player input  */
    if (is_story_surface) return player == ARC_COOP_P1;   /* story = P1-only     */
    return 1;                                  /* dialogue-free: open to P2 (D-017)*/
}

/* ---- rules\InvenSource.mes parser (B-134) --------------------------------- */
#include <stdlib.h>
#include <string.h>

static int is_space_ch(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int parse_signed_i32(const char **pp, const char *end, int32_t *out) {
    const char *p = *pp;
    while (p < end && (is_space_ch(*p) || *p == ',')) p++;
    if (p >= end) return 0;
    int sign = 1;
    if (*p == '-') { sign = -1; p++; }
    else if (*p == '+') { p++; }
    if (p >= end || *p < '0' || *p > '9') return 0;
    int64_t val = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        if (val < 1000000000LL) {
            val = val * 10 + (*p - '0');
        }
        p++;
    }
    *out = (int32_t)(val * sign);
    *pp = p;
    return 1;
}

static int inv_def_push_item(arc_invensource_def *def, int32_t chance, int32_t desc_enum) {
    if (def->item_count == def->item_cap) {
        size_t ncap = def->item_cap ? def->item_cap * 2u : 16u;
        arc_invensource_item *ni = (arc_invensource_item *)realloc(
            def->items, ncap * sizeof *ni);
        if (!ni) return ARC_INV_ENOMEM;
        def->items = ni;
        def->item_cap = ncap;
    }
    arc_invensource_item *it = &def->items[def->item_count++];
    it->chance = chance;
    it->desc_enum = desc_enum;
    it->proto_id = desc_enum + 20;
    return ARC_INV_OK;
}

void arc_invensource_table_init(arc_invensource_table *t) {
    if (!t) return;
    memset(t, 0, sizeof *t);
}

void arc_invensource_free(arc_invensource_table *t) {
    if (!t) return;
    for (size_t i = 0; i < t->count; i++) {
        free(t->defs[i].items);
    }
    free(t->defs);
    memset(t, 0, sizeof *t);
}

int arc_invensource_parse_entry(int32_t id, const char *text, size_t text_len,
                                arc_invensource_def *out) {
    if (!out || (!text && text_len > 0)) return ARC_INV_EINVAL;
    memset(out, 0, sizeof *out);
    out->id = id;
    if (!text || text_len == 0) return ARC_INV_EINVAL;

    const char *p = text;
    const char *end = text + text_len;
    const char *colon = NULL;
    for (const char *s = p; s < end; s++) {
        if (*s == ':') { colon = s; break; }
    }
    if (!colon) return ARC_INV_ERANGE;

    /* Copy trimmed title before ':' */
    const char *ns = p;
    const char *ne = colon;
    while (ns < ne && is_space_ch(*ns)) ns++;
    while (ne > ns && is_space_ch(ne[-1])) ne--;
    size_t nlen = (size_t)(ne - ns);
    if (nlen >= sizeof out->name) nlen = sizeof out->name - 1u;
    if (nlen > 0) memcpy(out->name, ns, nlen);
    out->name[nlen] = '\0';

    p = colon + 1;
    int32_t gmin = 0, gmax = 0;
    if (!parse_signed_i32(&p, end, &gmin)) {
        return ARC_INV_OK; /* title-only entry */
    }
    while (p < end && is_space_ch(*p)) p++;
    if (p < end && *p == ',') {
        p++;
        if (!parse_signed_i32(&p, end, &gmax)) gmax = gmin;
    } else {
        gmax = gmin;
    }
    if (gmax < gmin) { int32_t tmp = gmin; gmin = gmax; gmax = tmp; }
    out->gold_min = gmin;
    out->gold_max = gmax;

    while (p < end) {
        while (p < end && (is_space_ch(*p) || *p == ',')) p++;
        if (p >= end) break;
        int32_t chance = 0;
        if (!parse_signed_i32(&p, end, &chance)) {
            p++;
            continue;
        }
        while (p < end && is_space_ch(*p)) p++;
        if (p < end && *p == ',') p++;
        while (p < end && is_space_ch(*p)) p++;
        int32_t desc_enum = 0;
        if (!parse_signed_i32(&p, end, &desc_enum)) {
            break;
        }
        int rc = inv_def_push_item(out, chance, desc_enum);
        if (rc != ARC_INV_OK) {
            free(out->items);
            out->items = NULL;
            out->item_count = 0;
            out->item_cap = 0;
            return rc;
        }
    }
    return ARC_INV_OK;
}

int arc_invensource_table_add(arc_invensource_table *t, int32_t id,
                              const char *text, size_t text_len) {
    if (!t) return ARC_INV_EINVAL;
    arc_invensource_def def;
    int rc = arc_invensource_parse_entry(id, text, text_len, &def);
    if (rc != ARC_INV_OK) return rc;

    /* Replace if duplicate id, else append */
    for (size_t i = 0; i < t->count; i++) {
        if (t->defs[i].id == id) {
            free(t->defs[i].items);
            t->defs[i] = def;
            return ARC_INV_OK;
        }
    }
    if (t->count == t->cap) {
        size_t ncap = t->cap ? t->cap * 2u : 32u;
        arc_invensource_def *nd = (arc_invensource_def *)realloc(
            t->defs, ncap * sizeof *nd);
        if (!nd) {
            free(def.items);
            return ARC_INV_ENOMEM;
        }
        t->defs = nd;
        t->cap = ncap;
    }
    t->defs[t->count++] = def;
    return ARC_INV_OK;
}

int arc_invensource_parse_mes_buf(const uint8_t *buf, size_t len,
                                  arc_invensource_table *out) {
    if (!out || (!buf && len > 0)) return ARC_INV_EINVAL;
    arc_invensource_table_init(out);
    if (!buf || len == 0) return ARC_INV_OK;

    const char *p = (const char *)buf;
    const char *end = p + len;
    while (p < end) {
        while (p < end && is_space_ch(*p)) p++;
        if (p >= end) break;
        if (p + 1 < end && p[0] == '/' && p[1] == '/') {
            while (p < end && *p != '\n') p++;
            continue;
        }
        if (*p != '{') {
            while (p < end && *p != '\n' && *p != '{') p++;
            continue;
        }
        p++; /* skip '{' */
        const char *id_start = p;
        while (p < end && *p != '}') p++;
        if (p >= end) break;
        const char *id_end = p;
        p++; /* skip '}' */

        const char *idp = id_start;
        int32_t id = 0;
        if (!parse_signed_i32(&idp, id_end, &id)) continue;

        while (p < end && *p != '{' && *p != '\n') p++;
        if (p >= end || *p != '{') continue;
        p++; /* skip '{' */
        const char *body_start = p;
        while (p < end && *p != '}') p++;
        if (p >= end) break;
        const char *body_end = p;
        p++; /* skip '}' */

        if (id == 0) continue; /* id 0 is reserved in rules\InvenSource.mes */
        int rc = arc_invensource_table_add(out, id, body_start,
                                           (size_t)(body_end - body_start));
        if (rc == ARC_INV_ENOMEM) {
            arc_invensource_free(out);
            return rc;
        }
    }
    return ARC_INV_OK;
}

const arc_invensource_def *arc_invensource_find(const arc_invensource_table *t,
                                               int32_t id) {
    if (!t) return NULL;
    for (size_t i = 0; i < t->count; i++) {
        if (t->defs[i].id == id) return &t->defs[i];
    }
    return NULL;
}

int32_t arc_invensource_roll_gold(const arc_invensource_def *def,
                                 arc_inv_rng *rng) {
    if (!def) return 0;
    int32_t g = def->gold_min;
    if (def->gold_max > def->gold_min && rng) {
        g = arc_inv_rng_range(rng, def->gold_min, def->gold_max);
    }
    return g > 0 ? g : 0;
}
