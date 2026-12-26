/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-15 item / inventory core rules (docs/spec/inventory-barter.md), B-086.
 *
 * A PURE, deterministic, integer-only (no FPU, D-025/D-026) rules module for
 * the item/inventory/barter model the spec defines over the SA-04 object graph.
 * It owns a tiny in-memory object store (handles, a parent->contained-objects
 * collection, gold/weight/stack/equip state) and NEVER aborts: every entry
 * point returns an ARC_INV_* code and bounds/overflow-checks its inputs. It has
 * NO dependency on the map loader, the VFS, SDL or the SA-04 byte reader — item
 * field *meaning* is reached through this header's accessors (the "object /
 * prototype-field hook interface"), and every PROVISIONAL rule is isolated
 * behind one named constant / hook with the spike ID it answers (§17).
 *
 * WHAT IS FIRM (spec §2-§7, §11-§13) vs PROVISIONAL (spec §17 spikes):
 *   - firm: an item is an object with a type (§2.1); inventory is a holder's
 *     contained-object collection, each item tagged by parent + location (§3);
 *     gold/weight/stack/price are integer hooks; unknown item bytes are kept
 *     verbatim (§12). The SHAPE below is correct under either spike resolution.
 *   - provisional (behind the ARC_INV_* constants / arc_inv_rules hooks, each
 *     citing its spike): which types stack (INV-STACK), the carry-capacity curve
 *     (INV-WEIGHT), the equip-slot set + legality (INV-EQUIP/INV-SLOT), gold's
 *     home (INV-GOLD), and the (objectType,bit) -> field map (INV-FIELDS). We do
 *     NOT hard-code a field's bit, a slot id, a stack rule or a weight curve;
 *     B-078's census + Proton observation pin them later with no shape change.
 */
#ifndef ARCPORT_GAME_INVENTORY_H
#define ARCPORT_GAME_INVENTORY_H

#include <stddef.h>
#include <stdint.h>

/* --- return codes (never abort, mirrors src/fmt fmt.h / scr.h) ------------- */
enum {
    ARC_INV_OK        =  0,
    ARC_INV_EINVAL    = -1,  /* NULL / bad argument                            */
    ARC_INV_ERANGE    = -2,  /* bad handle / integer overflow / out-of-range   */
    ARC_INV_ENOMEM    = -3,  /* allocation failed                              */
    ARC_INV_EFULL     = -4,  /* object pool or a collection is full            */
    ARC_INV_ETYPE     = -5,  /* type illegal for the operation (slot / stack)  */
    ARC_INV_ESTATE    = -6,  /* illegal state (slot occupied, gold too low...) */
    ARC_INV_ENOTFOUND = -7,  /* holder does not contain the item               */
    ARC_INV_ECORRUPT  = -8,  /* malformed persisted data                         */
};
const char *arc_inv_strerror(int code);   /* short static string, never NULL   */

/* --- item object types (SA-04 §2.1 / spec §2.1; facts) -------------------- */
enum {
    ARC_ITEM_CONTAINER = 2,   /* holds items; may be locked (SA-05)            */
    ARC_ITEM_WEAPON    = 5,
    ARC_ITEM_AMMO      = 6,   /* stackable                                     */
    ARC_ITEM_ARMOR     = 7,
    ARC_ITEM_GOLD      = 8,   /* currency; a count, not a paperdoll object     */
    ARC_ITEM_FOOD      = 9,
    ARC_ITEM_SCROLL    = 10,
    ARC_ITEM_KEY       = 11,
    ARC_ITEM_KEYRING   = 12,  /* container-like                                */
    ARC_ITEM_WRITTEN   = 13,
    ARC_ITEM_GENERIC   = 14,
};

/* --- item flags (spec §2.2; the exact bit is INV-FIELDS -> B-078) ----------
 * Modelled as logical flags, NOT as a guessed on-disk bit layout: unknown
 * on-disk item bytes ride the verbatim raw blob (§12), so no bit is invented. */
enum {
    ARC_IF_IDENTIFIED = 1u << 0,  /* worth/price uses the identified worth (§8) */
    ARC_IF_NODROP     = 1u << 1,  /* quest / no-drop                           */
    ARC_IF_MAGICAL    = 1u << 2,  /* has a separate magic worth                */
    ARC_IF_BROKEN     = 1u << 3,
};

/* --- location encoding (PROVISIONAL, INV-SLOT / INV-EQUIP -> B-078) ---------
 * Whether `location` is a backpack grid cell vs a logical slot id, and whether
 * "wielded" is a location value vs a separate flag, are UNVERIFIED. This module
 * keeps "wielded" AS a location value (spec §16 T-INV-6) behind these helpers,
 * so that choice is isolated: a NON-NEGATIVE location is a pack cell; an equip
 * slot k (k >= 0) is encoded as the negative value ARC_INV_EQUIP(k). A free /
 * dropped item (parent == 0) carries no meaningful location. */
#define ARC_INV_EQUIP(slot)   (-(int32_t)(slot) - 1)     /* slot>=0 -> loc<=-1  */
static inline int     arc_inv_loc_is_equip(int32_t loc) { return loc < 0; }
static inline int32_t arc_inv_loc_slot(int32_t loc)     { return -(loc + 1); }

typedef struct arc_inv_world arc_inv_world;

typedef struct arc_inv_autoequip_entry {
    int32_t key;
    int32_t proto_id;
    int32_t priority;
} arc_inv_autoequip_entry;

typedef struct arc_inv_autoequip_table {
    arc_inv_autoequip_entry *entries;
    size_t count;
    size_t cap;
} arc_inv_autoequip_table;

/* Parse numeric MES rows into a fresh output table. Lines with one or more
 * valid {key}{proto [priority]} pairs are parsed; malformed lines are skipped
 * atomically. Free it before reuse. */
int arc_inv_autoequip_parse_mes(const char *text, size_t len,
                               arc_inv_autoequip_table *out);
void arc_inv_autoequip_free(arc_inv_autoequip_table *tbl);
int32_t arc_inv_autoequip_rank(const arc_inv_autoequip_table *tbl,
                              int32_t pro_id);

/* ---------------------------------------------------------------------------
 * Provisional rules (the config/hook surface). Every pointer is OPTIONAL: a
 * NULL hook selects the documented default below. Pass NULL for the whole
 * struct to use all defaults. `user` is handed back to every hook. All values
 * are integers. Each field cites the spike it answers; B-078 overrides them
 * with no code change (SA-15 §17 "keep the algorithm behind the hook").
 * ------------------------------------------------------------------------- */
typedef struct arc_inv_rules {
    void *user;

    /* INV-STACK (§5): does this objectType stack? Default (arc_inv_default_
     * stackable): Ammo(6) and Gold(8) only. */
    int (*stackable)(void *user, uint32_t object_type);

    /* INV-STACK (§5): max quantity in one stack (<= 0 means use the default
     * ARC_INV_STACK_CAP). The cap value itself is UNVERIFIED. */
    int32_t stack_cap;

    /* INV-WEIGHT (§6): a holder's integer carry capacity. Default
     * (arc_inv_default_capacity): strength(holder) * ARC_INV_WEIGHT_PER_STR —
     * a PLACEHOLDER linear curve; the real Strength->capacity curve is a
     * Rules/SA-16 number. Over-capacity flips the `encumbered` flag; the
     * penalty curve itself is deferred (not modelled here). */
    int32_t (*carry_capacity)(void *user, int32_t holder_strength);

    /* INV-EQUIP (§7): the default equip slot id for a wieldable type, or -1 if
     * the type is not wieldable. Default (arc_inv_default_equip_slot) maps
     * Weapon/Armor only, provisionally. */
    int32_t (*equip_slot)(void *user, uint32_t object_type);

    /* INV-EQUIP (§7): is `object_type` legal in equip `slot`? Default
     * (arc_inv_default_slot_accepts): equip_slot(type) == slot. */
    int (*slot_accepts)(void *user, int32_t slot, uint32_t object_type);

    /* INV-EQUIP (§7): number of single-occupancy equip slots (<= 0 -> the
     * default ARC_INV_EQUIP_SLOTS). The real slot enumeration is UNVERIFIED. */
    int32_t equip_slots;

    /* Item-specific legality predicate depending only on (slot, item)
     * properties (independent of holder or other equipped slots). Overrides
     * the type-only slot_accepts hook. */
    int (*slot_accepts_item)(void *user, const arc_inv_world *w,
                             int32_t slot, int32_t item);
    /* Positive scores are eligible. Multi-slot auto-equip maximizes equipped
     * slot count, then total Rules/AutoEquip priority, then total score (or
     * worth); breaking ties by higher `(m - r)`-weighted earlier-slot
     * rank/score, then keeping currently equipped items. */
    int32_t (*auto_equip_score)(void *user, const arc_inv_world *w,
                                int32_t holder, int32_t slot, int32_t item);
    /* Optional borrowed Rules/AutoEquip table. Its priority sum is the second
     * multi-slot objective, after equipped slot count and before score/worth. */
    const arc_inv_autoequip_table *autoequip_rules;
} arc_inv_rules;

/* PROVISIONAL constants — every one is UNVERIFIED pending B-078 (§17). They are
 * named so the single place to change them is obvious; no number is a spec
 * fact. */
#define ARC_INV_STACK_CAP        32767  /* INV-STACK: placeholder stack cap     */
#define ARC_INV_WEIGHT_PER_STR   10     /* INV-WEIGHT: placeholder capacity/STR  */
#define ARC_INV_EQUIP_SLOTS      12     /* INV-EQUIP: placeholder slot count     */
#define ARC_INV_MAX_EQUIP_SLOTS  256    /* bound configurable equip slots        */
#define ARC_INV_MAX_PROTO_DEPTH  16     /* bound the prototype inheritance chain */

/* Default rule implementations (used when a hook is NULL). Exposed so tests and
 * callers can compose them. */
int     arc_inv_default_stackable(void *user, uint32_t object_type);
int32_t arc_inv_default_capacity(void *user, int32_t holder_strength);
int32_t arc_inv_default_equip_slot(void *user, uint32_t object_type);
int     arc_inv_default_slot_accepts(void *user, int32_t slot, uint32_t object_type);

/* Opt-in carry_capacity hook. Returns capacity in stones, with 800 stones
 * per point above Strength 20 and saturation at INT32_MAX. */
int32_t arc_inv_arcanum_capacity(void *user, int32_t holder_strength);

/* ---------------------------------------------------------------------------
 * The world: an opaque in-memory object store. Handles are stable int32 ids
 * (0 = none/null, matching the SA-06 host handle convention). Collections hold
 * child handles, so they survive internal reallocation.
 * ------------------------------------------------------------------------- */
arc_inv_world *arc_inv_world_create(void);
void           arc_inv_world_destroy(arc_inv_world *w);
/* Point the world at a rules config (copied by value; hooks may be NULL).
 * Passing NULL resets to all-defaults. */
void           arc_inv_world_set_rules(arc_inv_world *w, const arc_inv_rules *r);

/* Create an object of `object_type`. `is_prototype` marks a .pro template
 * (SA-04 oidType == -1): a prototype carries no collection and no instance
 * state. Returns ARC_INV_OK and writes the new handle to *out. */
int arc_inv_new(arc_inv_world *w, uint32_t object_type, int is_prototype,
                int32_t *out_handle);

/* --- field setters (instance OR prototype). Each marks the field "present" so
 * an instance overrides its prototype only for the fields it sets (§4.3
 * inheritance). Setting weight/worth on a prototype supplies the template. --- */
int arc_inv_set_proto(arc_inv_world *w, int32_t h, int32_t proto); /* template  */
int arc_inv_set_weight(arc_inv_world *w, int32_t h, int32_t weight);
int arc_inv_set_base_worth(arc_inv_world *w, int32_t h, int32_t worth);
int arc_inv_set_magic_worth(arc_inv_world *w, int32_t h, int32_t worth);
int arc_inv_set_charges(arc_inv_world *w, int32_t h, int32_t charges);
int arc_inv_set_flags(arc_inv_world *w, int32_t h, uint32_t flags);
int arc_inv_set_strength(arc_inv_world *w, int32_t h, int32_t strength);
/* Verbatim-preserved unknown item bytes (§12): copied in; round-trips byte-for
 * byte through arc_inv_pack/unpack even though this code never interprets them
 * (SA-04 keep-raw / SA-17 verbatim-Raw). Pass len 0 to clear. */
int arc_inv_set_raw(arc_inv_world *w, int32_t h, const uint8_t *raw, size_t len);

/* --- field getters (resolve prototype inheritance; §4.3). A bad handle
 * returns 0 / the documented default — getters never fault. --------------- */
int      arc_inv_is_valid(const arc_inv_world *w, int32_t h);
int      arc_inv_is_prototype(const arc_inv_world *w, int32_t h);
uint32_t arc_inv_object_type(const arc_inv_world *w, int32_t h);
int32_t  arc_inv_weight(const arc_inv_world *w, int32_t h);
int32_t  arc_inv_base_worth(const arc_inv_world *w, int32_t h);
int32_t  arc_inv_magic_worth(const arc_inv_world *w, int32_t h);
int32_t  arc_inv_charges(const arc_inv_world *w, int32_t h);
uint32_t arc_inv_flags(const arc_inv_world *w, int32_t h);
int32_t  arc_inv_quantity(const arc_inv_world *w, int32_t h);
int32_t  arc_inv_parent(const arc_inv_world *w, int32_t h);
int32_t  arc_inv_location(const arc_inv_world *w, int32_t h);
const uint8_t *arc_inv_raw(const arc_inv_world *w, int32_t h, size_t *len_out);

/* --- ARC-01 (audit #7): persistent u32 instance identity ---------------------
 * Every object carries a world-unique u32 instance id (0 = none). Ids are never
 * reused (arc_inv_destroy retires the slot AND its id) and survive
 * arc_inv_pack/unpack, so an item's identity is its uid — ownership and
 * item-equality tests compare ids, never display-name strings. */
uint32_t arc_inv_uid(const arc_inv_world *w, int32_t h);
/* Handle of the live object with this uid, or 0. */
int32_t  arc_inv_find_uid(const arc_inv_world *w, uint32_t uid);

/* --- ARC-01: the .pro data foundation ----------------------------------------
 * The numeric data prototype id the instance (or its template chain) was
 * spawned from — the game's .pro/object id, NOT a name. ARC_INV_PRO_NONE means
 * unset. The getter resolves through the prototype chain (§4.3 inheritance). */
#define ARC_INV_PRO_NONE (-1)
int     arc_inv_set_pro_id(arc_inv_world *w, int32_t h, int32_t pro_id);
int32_t arc_inv_pro_id(const arc_inv_world *w, int32_t h);
/* Does `holder` own an instance whose resolved data prototype is `pro_id`? */
int     arc_inv_holder_has_pro(const arc_inv_world *w, int32_t holder,
                               int32_t pro_id);

/* --- ARC-01: TransferItem with SOURCE + destination cap (atomic) --------------
 * Like arc_inv_transfer, but (a) fails ARC_INV_ENOTFOUND unless `from_holder`
 * owns the item (0 = it must be a free object) — a transfer can never silently
 * steal from a third party — and (b) fails ARC_INV_EFULL when `to_cap` > 0 and
 * the destination collection is already full. All checks run before any
 * mutation: on failure NOTHING changes (a full pack never consumes the source
 * item). */
int arc_inv_transfer_from(arc_inv_world *w, int32_t item, int32_t from_holder,
                          int32_t to_holder, int32_t location, size_t to_cap);

/* --- inventory membership (§3): a holder owns a contained-item collection -- */
/* Insert `item` into `holder`'s collection at `location` (a pack cell or an
 * ARC_INV_EQUIP slot). Sets item->parent = holder. Fails if `item` already has
 * a parent (remove/transfer it first), is a prototype, or holder == item. */
int    arc_inv_insert(arc_inv_world *w, int32_t holder, int32_t item,
                       int32_t location);
/* Remove `item` from its parent; item->parent becomes 0 (a free object). */
int    arc_inv_remove(arc_inv_world *w, int32_t item);
/* propCollectionItems (SA-04 field 5): number of items the holder carries. */
size_t arc_inv_collection_count(const arc_inv_world *w, int32_t holder);
int32_t arc_inv_collection_at(const arc_inv_world *w, int32_t holder, size_t i);
/* Destroy an object (SAT Destroy, §9). Rejects a holder that still contains
 * items (empty it first) so no child is orphaned mid-graph. */
int    arc_inv_destroy(arc_inv_world *w, int32_t h);

/* --- gold (§4.1). PROVISIONAL home = a critter scalar (INV-GOLD -> B-078);
 * the HasGold/AdjustGold model is correct whichever home the census pins. ---- */
/* AdjustGold (SAT 35): add `delta` (may be negative). Clamps at 0 (gold never
 * goes negative, §16 T-INV-3) and detects i32 overflow (ARC_INV_ERANGE, no
 * change). Writes the resulting balance to *out_balance if non-NULL. */
int     arc_inv_adjust_gold(arc_inv_world *w, int32_t holder, int32_t delta,
                            int32_t *out_balance);
int32_t arc_inv_gold(const arc_inv_world *w, int32_t holder);
/* HasGold (SCT 2): holder has >= `amount`. */
int     arc_inv_has_gold(const arc_inv_world *w, int32_t holder, int32_t amount);

/* --- stacking (§5). One object with quantity >= 1 (§16 T-INV-4). ----------- */
int arc_inv_is_stackable(const arc_inv_world *w, int32_t h);
/* Set the stack quantity. Non-stackable types reject quantity != 1 (ETYPE);
 * stackables clamp to [1, stack_cap] and reject <= 0 / overflow. */
int arc_inv_set_quantity(arc_inv_world *w, int32_t h, int32_t quantity);
int arc_inv_set_durability(arc_inv_world *w, int32_t h, int32_t cur, int32_t max);
int arc_inv_durability(const arc_inv_world *w, int32_t h, int32_t *out_cur, int32_t *out_max);
/* Split `amount` off a stack into a NEW free object (same type/proto/fields),
 * leaving the original with quantity-amount. `amount` in [1, quantity-1].
 * Writes the new object's handle to *out_new. */
int arc_inv_stack_split(arc_inv_world *w, int32_t item, int32_t amount,
                        int32_t *out_new);
/* Merge `src` into `dst` (both stackable and "identical": same type, proto,
 * worth/weight/charges and flags). dst gains src's quantity (cap/overflow
 * checked) and `src` is destroyed. */
int arc_inv_stack_merge(arc_inv_world *w, int32_t dst, int32_t src);

/* --- weight & encumbrance (§6). carried = Sum(weight * quantity) over the
 * collection (equipped items included — INV-WEIGHT). Cached on the holder and
 * recomputed only when the inventory changes (§13). ------------------------ */
enum {
    ARC_INV_ENC_NONE = 0,
    ARC_INV_ENC_LIGHT = 1,
    ARC_INV_ENC_MEDIUM = 2,
    ARC_INV_ENC_HEAVY = 3,
};
int32_t arc_inv_carried_weight(arc_inv_world *w, int32_t holder);
int32_t arc_inv_carry_capacity(const arc_inv_world *w, int32_t holder);
int     arc_inv_encumbrance_tier(arc_inv_world *w, int32_t holder);
int     arc_inv_encumbered(arc_inv_world *w, int32_t holder);

/* --- equip / wield slots (§7). "Wielded" is a `location` value (INV-EQUIP). - */
/* Move an item the holder already carries into equip `slot` (single occupancy;
 * a type must be legal for the slot per the rules hook). WieldOn (SAP 24) is
 * the caller's to fire. */
int     arc_inv_wield(arc_inv_world *w, int32_t holder, int32_t item,
                      int32_t slot);
/* Return a wielded item to pack cell `cell` (WieldOff, SAP 25). */
int     arc_inv_unwield(arc_inv_world *w, int32_t item, int32_t cell);
/* ObjIsWieldingItem (SCT 21): holder has `item` in an equip slot. */
int     arc_inv_is_wielding(const arc_inv_world *w, int32_t holder, int32_t item);
int32_t arc_inv_wielded_in(const arc_inv_world *w, int32_t holder, int32_t slot);

/* AutoEquip (§7.2): maximize equipped slot count, then total AutoEquip
 * priority, then total auto_equip_score (or worth), breaking ties by higher
 * `(m - r)`-weighted earlier-slot rank/score, then keeping currently equipped
 * items. The empty variant fills only vacant slots. `equip_slots >
 * ARC_INV_MAX_EQUIP_SLOTS` returns ARC_INV_ERANGE. */
int arc_inv_auto_equip(arc_inv_world *w, int32_t holder);
int arc_inv_auto_equip_empty(arc_inv_world *w, int32_t holder);

/* --- TransferItem (SAT 41, §8.1): move an object between collections, flip its
 * parent, set its new location. A single-item primitive; barter pairs it with
 * gold atomically (barter.h). ---------------------------------------------- */
int arc_inv_transfer(arc_inv_world *w, int32_t item, int32_t to_holder,
                     int32_t location);

/* --- persistence round-trip (§12). A MINIMAL deterministic, integer-only,
 * little-endian mock object codec that preserves EVERY field — including the
 * verbatim raw blob and the collection membership — so a holder + its items
 * round-trip byte-identically (§16 T-INV-11, feeds SA-17 SV-ROUNDTRIP). This is
 * a stand-in for SA-17's real codec: it proves the MEANING survives, not the
 * byte layout. ------------------------------------------------------------- */
/* Serialise `holder` and its (one level of) contained items into `buf` (NULL to
 * just size). Writes the needed length to *out_len; returns ARC_INV_OK, or
 * ARC_INV_ETRUNC-style ARC_INV_ERANGE if `cap` is too small. */
int arc_inv_pack(const arc_inv_world *w, int32_t holder, uint8_t *buf,
                 size_t cap, size_t *out_len);
/* Rebuild the holder subtree from `buf` into `w`, writing the new holder handle
 * to *out_holder. Bounds-checks every field; never reads past `len`. */
int arc_inv_unpack(arc_inv_world *w, const uint8_t *buf, size_t len,
                   int32_t *out_holder);

#endif /* ARCPORT_GAME_INVENTORY_H */
