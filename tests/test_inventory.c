/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-15 item/inventory core tests (B-086, docs/spec/inventory-barter.md §16).
 * Synthetic fixtures built in code — no game data, no SDL, no VFS (LEGAL §3).
 * Covers the firm acceptance scenarios T-INV-1..6, 10, 11 (barter/co-op/
 * determinism = test_barter.c). All ids/fields invented (spec §16). */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "game/inventory.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* T-INV-1 — an item is an object; its (bit->value) fields + unknown bytes
 * survive a write round-trip byte-identically. */
static void t_item_is_object(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t sword;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sword) == ARC_INV_OK);
    EXPECT(arc_inv_object_type(w, sword) == ARC_ITEM_WEAPON);
    EXPECT(arc_inv_set_weight(w, sword, 10) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, sword, 200) == ARC_INV_OK);
    const uint8_t unknown[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01 };   /* UAP field   */
    EXPECT(arc_inv_set_raw(w, sword, unknown, sizeof unknown) == ARC_INV_OK);
    EXPECT(arc_inv_weight(w, sword) == 10);
    EXPECT(arc_inv_base_worth(w, sword) == 200);

    uint8_t buf[256]; size_t n = 0;
    EXPECT(arc_inv_pack(w, sword, buf, sizeof buf, &n) == ARC_INV_OK && n > 0);
    arc_inv_world *w2 = arc_inv_world_create();
    int32_t sword2;
    EXPECT(arc_inv_unpack(w2, buf, n, &sword2) == ARC_INV_OK);
    EXPECT(arc_inv_weight(w2, sword2) == 10);
    EXPECT(arc_inv_base_worth(w2, sword2) == 200);
    size_t rl = 0; const uint8_t *r = arc_inv_raw(w2, sword2, &rl);
    EXPECT(rl == sizeof unknown && r && memcmp(r, unknown, rl) == 0);
    /* re-pack: byte-identical (verbatim preserve). */
    uint8_t buf2[256]; size_t n2 = 0;
    EXPECT(arc_inv_pack(w2, sword2, buf2, sizeof buf2, &n2) == ARC_INV_OK);
    EXPECT(n2 == n && memcmp(buf, buf2, n) == 0);
    arc_inv_world_destroy(w); arc_inv_world_destroy(w2);
}

/* §4.3 — an instance inherits unset fields from its prototype. */
static void t_proto_inherit(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t proto, inst;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 1, &proto) == ARC_INV_OK);
    EXPECT(arc_inv_set_weight(w, proto, 10) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, proto, 200) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &inst) == ARC_INV_OK);
    EXPECT(arc_inv_set_proto(w, inst, proto) == ARC_INV_OK);
    EXPECT(arc_inv_weight(w, inst) == 10);          /* inherited               */
    EXPECT(arc_inv_base_worth(w, inst) == 200);     /* inherited               */
    EXPECT(arc_inv_set_weight(w, inst, 7) == ARC_INV_OK);
    EXPECT(arc_inv_weight(w, inst) == 7);           /* instance overrides      */
    EXPECT(arc_inv_base_worth(w, inst) == 200);     /* still inherited         */
    EXPECT(arc_inv_set_proto(w, inst, inst) == ARC_INV_EINVAL);   /* no self    */
    arc_inv_world_destroy(w);
}

/* T-INV-2 — inventory membership on the object graph, no second store. */
static void t_membership(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, a, b;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &a) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &b) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, a, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, b, 1) == ARC_INV_OK);
    EXPECT(arc_inv_collection_count(w, pc) == 2);
    EXPECT(arc_inv_parent(w, a) == pc && arc_inv_parent(w, b) == pc);
    EXPECT(arc_inv_insert(w, pc, a, 0) == ARC_INV_ESTATE);  /* already held     */
    EXPECT(arc_inv_remove(w, a) == ARC_INV_OK);
    EXPECT(arc_inv_collection_count(w, pc) == 1);
    EXPECT(arc_inv_parent(w, a) == 0);
    EXPECT(arc_inv_parent(w, b) == pc);             /* the other is untouched   */
    EXPECT(arc_inv_collection_at(w, pc, 0) == b);
    arc_inv_world_destroy(w);
}

/* T-INV-3 — gold adjust/has, never negative. */
static void t_gold(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc; int32_t bal = -1;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_adjust_gold(w, pc, 100, &bal) == ARC_INV_OK && bal == 100);
    EXPECT(arc_inv_has_gold(w, pc, 100) == 1);
    EXPECT(arc_inv_has_gold(w, pc, 101) == 0);
    EXPECT(arc_inv_adjust_gold(w, pc, -40, &bal) == ARC_INV_OK && bal == 60);
    EXPECT(arc_inv_has_gold(w, pc, 60) == 1);
    EXPECT(arc_inv_adjust_gold(w, pc, -1000, &bal) == ARC_INV_OK && bal == 0); /* clamp */
    EXPECT(arc_inv_adjust_gold(w, pc, INT32_MAX, &bal) == ARC_INV_OK);
    EXPECT(arc_inv_adjust_gold(w, pc, INT32_MAX, &bal) == ARC_INV_ERANGE);   /* overflow */
    arc_inv_world_destroy(w);
}

/* T-INV-4 — stacking: split/merge; non-stackable rejects qty>1. */
static void t_stacking(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t arrows, extra, sword;
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &arrows) == ARC_INV_OK);
    EXPECT(arc_inv_is_stackable(w, arrows) == 1);
    EXPECT(arc_inv_set_quantity(w, arrows, 20) == ARC_INV_OK);
    EXPECT(arc_inv_stack_split(w, arrows, 5, &extra) == ARC_INV_OK);
    EXPECT(arc_inv_quantity(w, arrows) == 15 && arc_inv_quantity(w, extra) == 5);
    EXPECT(arc_inv_stack_split(w, arrows, 15, &extra) == ARC_INV_ERANGE); /* all  */
    /* merge two identical stacks: sum + destroy the empty. */
    EXPECT(arc_inv_stack_merge(w, arrows, extra) == ARC_INV_OK);
    EXPECT(arc_inv_quantity(w, arrows) == 20);
    EXPECT(arc_inv_is_valid(w, extra) == 0);        /* source destroyed         */
    /* non-stackable rejects quantity > 1. */
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sword) == ARC_INV_OK);
    EXPECT(arc_inv_is_stackable(w, sword) == 0);
    EXPECT(arc_inv_set_quantity(w, sword, 2) == ARC_INV_ETYPE);
    EXPECT(arc_inv_stack_split(w, sword, 1, &extra) == ARC_INV_ETYPE);
    arc_inv_world_destroy(w);
}

/* T-INV-5 — carried weight = Σ(weight*qty); crossing capacity flips encumbered;
 * the capacity comes from the hook, not a literal. */
static int32_t tiny_capacity(void *user, int32_t strength) {
    (void)user; return strength;    /* custom curve: capacity == strength       */
}
static void t_weight(void) {
    arc_inv_world *w = arc_inv_world_create();
    arc_inv_rules r; memset(&r, 0, sizeof r);
    r.carry_capacity = tiny_capacity;
    arc_inv_world_set_rules(w, &r);
    int32_t pc, sw, arrows;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_set_strength(w, pc, 100) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sw) == ARC_INV_OK);
    EXPECT(arc_inv_set_weight(w, sw, 10) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &arrows) == ARC_INV_OK);
    EXPECT(arc_inv_set_weight(w, arrows, 2) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, arrows, 20) == ARC_INV_OK);   /* 2*20 = 40    */
    EXPECT(arc_inv_insert(w, pc, sw, 0) == ARC_INV_OK);
    EXPECT(arc_inv_carried_weight(w, pc) == 10);
    EXPECT(arc_inv_insert(w, pc, arrows, 1) == ARC_INV_OK);
    EXPECT(arc_inv_carried_weight(w, pc) == 50);    /* 10 + 40 (weight*qty)     */
    EXPECT(arc_inv_encumbered(w, pc) == 0);         /* 50 <= 100                */
    EXPECT(arc_inv_set_strength(w, pc, 40) == ARC_INV_OK);
    EXPECT(arc_inv_encumbered(w, pc) == 1);         /* 50 > 40                  */
    EXPECT(arc_inv_remove(w, arrows) == ARC_INV_OK);
    EXPECT(arc_inv_carried_weight(w, pc) == 10);    /* updates on change        */
    arc_inv_world_destroy(w);
}

static void t_arcanum_capacity(void) {
    static const int32_t expected[] = {
        0, 100, 200, 300, 400, 500, 650, 800, 1000, 1200, 1500,
        1800, 2200, 2600, 3100, 3600, 4200, 4800, 5600, 6400, 8000, 8800
    };
    for (int32_t strength = 0; strength <= 21; strength++)
        EXPECT(arc_inv_arcanum_capacity(NULL, strength) == expected[strength]);
    EXPECT(arc_inv_arcanum_capacity(NULL, INT32_MIN) == 0);
    EXPECT(arc_inv_arcanum_capacity(NULL, 30) == 16000);
    int32_t last_unsaturated = 20 + (INT32_MAX - 8000) / 800;
    EXPECT(arc_inv_arcanum_capacity(NULL, last_unsaturated) == 2147483200);
    EXPECT(arc_inv_arcanum_capacity(NULL, last_unsaturated + 1) == INT32_MAX);
    EXPECT(arc_inv_arcanum_capacity(NULL, INT32_MAX) == INT32_MAX);

    arc_inv_world *w = arc_inv_world_create();
    int32_t holder, item;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &holder) == ARC_INV_OK);
    EXPECT(arc_inv_set_strength(w, holder, 10) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &item) == ARC_INV_OK);
    EXPECT(arc_inv_set_weight(w, item, 1500) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, holder, item, 0) == ARC_INV_OK);
    EXPECT(arc_inv_encumbered(w, holder) == 1);

    arc_inv_rules rules = { .carry_capacity = arc_inv_arcanum_capacity };
    arc_inv_world_set_rules(w, &rules);
    EXPECT(arc_inv_encumbered(w, holder) == 0);
    EXPECT(arc_inv_set_weight(w, item, 1501) == ARC_INV_OK);
    EXPECT(arc_inv_encumbered(w, holder) == 1);
    arc_inv_world_destroy(w);
}

/* T-INV-6 — equip slots: wield sets location, single occupancy, WieldOff
 * returns to a pack cell; slot ids come from the rules enum. */
static void t_equip(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, sw, sw2, armor;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sw) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sw2) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_ARMOR, 0, &armor) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, sw, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, sw2, 1) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, armor, 2) == ARC_INV_OK);
    /* slot 0 = weapon (default map); wield the sword there. */
    EXPECT(arc_inv_wield(w, pc, sw, 0) == ARC_INV_OK);
    EXPECT(arc_inv_is_wielding(w, pc, sw) == 1);
    EXPECT(arc_inv_loc_is_equip(arc_inv_location(w, sw)) == 1);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == sw);
    EXPECT(arc_inv_wield(w, pc, sw2, 0) == ARC_INV_ESTATE); /* slot occupied    */
    EXPECT(arc_inv_wield(w, pc, armor, 0) == ARC_INV_ETYPE); /* wrong type       */
    EXPECT(arc_inv_wield(w, pc, armor, 1) == ARC_INV_OK);    /* armour slot      */
    /* WieldOff back to a pack cell. */
    EXPECT(arc_inv_unwield(w, sw, 5) == ARC_INV_OK);
    EXPECT(arc_inv_is_wielding(w, pc, sw) == 0);
    EXPECT(arc_inv_location(w, sw) == 5);
    EXPECT(arc_inv_wield(w, pc, sw2, 0) == ARC_INV_OK);     /* now free          */
    arc_inv_world_destroy(w);
}

static int armor_slot(void *user, const arc_inv_world *w, int32_t slot, int32_t item) {
    (void)user;
    return arc_inv_object_type(w, item) == ARC_ITEM_ARMOR &&
           ((slot == 1 && arc_inv_pro_id(w, item) == 101) ||
            (slot == 2 && arc_inv_pro_id(w, item) == 102));
}

static int32_t armor_score(void *user, const arc_inv_world *w, int32_t holder,
                           int32_t slot, int32_t item) {
    (void)user; (void)holder; (void)slot;
    return arc_inv_base_worth(w, item) == 10 ? 50 : 1;
}

static int32_t priority_score(void *user, const arc_inv_world *w, int32_t holder,
                              int32_t slot, int32_t item) {
    (void)user; (void)holder; (void)slot;
    return arc_inv_base_worth(w, item) == 100 ? INT32_MAX : 1;
}

static int versatile_slots(void *user, const arc_inv_world *w, int32_t slot, int32_t item) {
    (void)user; (void)w; (void)item;
    return slot == 0 || slot == 1;
}

static int32_t versatile_score(void *user, const arc_inv_world *w, int32_t holder,
                               int32_t slot, int32_t item) {
    (void)user; (void)holder;
    int32_t id = arc_inv_base_worth(w, item);
    if (id == 1) return slot == 0 ? 10 : 100;
    if (id == 2) return slot == 0 ? 0 : 50;
    if (id == 3) return slot == 0 ? 80 : 0;
    return 0;
}

static int ring_slots(void *user, const arc_inv_world *w, int32_t slot, int32_t item) {
    (void)user; (void)w; (void)item;
    return slot == 1 || slot == 2;
}

static int augment_slots(void *user, const arc_inv_world *w, int32_t slot, int32_t item) {
    (void)user; (void)w;
    return slot == 0 || (slot == 1 && arc_inv_base_worth(w, item) == 100);
}

/* T-INV-10 — selection, overrides, and manual equipment. */
static void t_autoequip(void) {
    arc_inv_world *w = arc_inv_world_create();
    arc_inv_rules rules;
    int32_t pc, proto, sw, better, broken, armor, armor2, armor3;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 1, &proto) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip(w, -1) == ARC_INV_ERANGE);
    EXPECT(arc_inv_auto_equip(w, proto) == ARC_INV_ETYPE);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sw) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &better) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &broken) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_ARMOR, 0, &armor) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_ARMOR, 0, &armor2) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, sw, 10) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, better, 100) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, broken, 1000) == ARC_INV_OK);
    EXPECT(arc_inv_set_flags(w, broken, ARC_IF_BROKEN) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, armor, 10) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, armor2, 20) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, sw, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, better, 1) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, broken, 2) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, armor, 3) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, armor2, 4) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == better);
    EXPECT(arc_inv_wielded_in(w, pc, 1) == armor2);
    EXPECT(!arc_inv_is_wielding(w, pc, broken));
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == better && arc_inv_wielded_in(w, pc, 1) == armor2);
    EXPECT(arc_inv_unwield(w, better, 5) == ARC_INV_OK);
    EXPECT(arc_inv_wield(w, pc, sw, 0) == ARC_INV_OK);
    EXPECT(arc_inv_unwield(w, armor2, 6) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip_empty(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == sw && arc_inv_wielded_in(w, pc, 1) == armor2);
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == better);
    EXPECT(arc_inv_parent(w, sw) == pc && arc_inv_location(w, sw) == 5);

    arc_inv_world *rw = arc_inv_world_create();
    int32_t ring_pc, weak_ring, strong_ring;
    EXPECT(arc_inv_new(rw, ARC_ITEM_GENERIC, 0, &ring_pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(rw, ARC_ITEM_GENERIC, 0, &weak_ring) == ARC_INV_OK);
    EXPECT(arc_inv_new(rw, ARC_ITEM_GENERIC, 0, &strong_ring) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(rw, weak_ring, 10) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(rw, strong_ring, 20) == ARC_INV_OK);
    EXPECT(arc_inv_insert(rw, ring_pc, weak_ring, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(rw, ring_pc, strong_ring, 1) == ARC_INV_OK);
    rules = (arc_inv_rules){ .slot_accepts_item = ring_slots };
    arc_inv_world_set_rules(rw, &rules);
    EXPECT(arc_inv_wield(rw, ring_pc, weak_ring, 1) == ARC_INV_OK);
    EXPECT(arc_inv_wield(rw, ring_pc, strong_ring, 2) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip(rw, ring_pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(rw, ring_pc, 1) == strong_ring);
    EXPECT(arc_inv_wielded_in(rw, ring_pc, 2) == weak_ring);
    arc_inv_world_destroy(rw);

    arc_inv_world *aw = arc_inv_world_create();
    int32_t apc, item_x, item_y;
    EXPECT(arc_inv_new(aw, ARC_ITEM_GENERIC, 0, &apc) == ARC_INV_OK);
    EXPECT(arc_inv_new(aw, ARC_ITEM_GENERIC, 0, &item_x) == ARC_INV_OK);
    EXPECT(arc_inv_new(aw, ARC_ITEM_GENERIC, 0, &item_y) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(aw, item_x, 100) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(aw, item_y, 50) == ARC_INV_OK);
    EXPECT(arc_inv_insert(aw, apc, item_x, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(aw, apc, item_y, 1) == ARC_INV_OK);
    rules = (arc_inv_rules){ .slot_accepts_item = augment_slots };
    arc_inv_world_set_rules(aw, &rules);
    EXPECT(arc_inv_auto_equip(aw, apc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(aw, apc, 0) == item_y);
    EXPECT(arc_inv_wielded_in(aw, apc, 1) == item_x);
    EXPECT(arc_inv_auto_equip(aw, apc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(aw, apc, 0) == item_y);
    EXPECT(arc_inv_wielded_in(aw, apc, 1) == item_x);
    arc_inv_world_destroy(aw);

    static const char mes[] = "// comment {9}{999}\n{1}{101} // one token\n"
        "{2}{102 7}\n{3}{102 3}\n{bad}{103}\n{4}{oops}\n{5}{104 x}\n";
    arc_inv_autoequip_table table;
    EXPECT(arc_inv_autoequip_parse_mes(mes, sizeof mes - 1, &table) == ARC_INV_OK);
    EXPECT(table.count == 3);
    EXPECT(arc_inv_autoequip_rank(&table, 101) == 1);
    EXPECT(arc_inv_autoequip_rank(&table, 102) == 7);
    EXPECT(arc_inv_autoequip_rank(&table, 104) == 0);
    EXPECT(arc_inv_set_pro_id(w, sw, 102) == ARC_INV_OK);
    EXPECT(arc_inv_set_pro_id(w, better, 101) == ARC_INV_OK);
    rules = (arc_inv_rules){ .autoequip_rules = &table,
                             .auto_equip_score = priority_score };
    arc_inv_world_set_rules(w, &rules);
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == sw);
    arc_inv_world_set_rules(w, NULL);
    arc_inv_autoequip_free(&table);
    EXPECT(table.entries == NULL && table.count == 0 && table.cap == 0);
    EXPECT(arc_inv_autoequip_rank(&table, 102) == 0);

    EXPECT(arc_inv_set_pro_id(w, armor, 101) == ARC_INV_OK);
    EXPECT(arc_inv_set_pro_id(w, armor2, 102) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_ARMOR, 0, &armor3) == ARC_INV_OK);
    EXPECT(arc_inv_set_pro_id(w, armor3, 101) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, armor3, 200) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, armor3, 8) == ARC_INV_OK);
    rules = (arc_inv_rules){ .slot_accepts_item = armor_slot, .auto_equip_score = armor_score };
    arc_inv_world_set_rules(w, &rules);
    EXPECT(arc_inv_unwield(w, armor2, 6) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 1) == armor);
    EXPECT(arc_inv_wielded_in(w, pc, 2) == armor2);
    EXPECT(arc_inv_unwield(w, armor, 7) == ARC_INV_OK);
    EXPECT(arc_inv_wield(w, pc, armor, 1) == ARC_INV_OK);
    EXPECT(arc_inv_set_flags(w, armor, ARC_IF_BROKEN) == ARC_INV_OK);
    EXPECT(arc_inv_set_flags(w, armor3, ARC_IF_BROKEN) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 1) == 0);
    arc_inv_world_destroy(w);
}

static void t_autoequip_versatile_reallocation(void) {
    arc_inv_world *w = arc_inv_world_create();
    arc_inv_rules rules = { .slot_accepts_item = versatile_slots,
                            .auto_equip_score = versatile_score };
    int32_t pc, a, b, c;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &a) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &b) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &c) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, a, 1) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, b, 2) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, c, 3) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, a, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, b, 1) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, c, 2) == ARC_INV_OK);
    arc_inv_world_set_rules(w, &rules);
    EXPECT(arc_inv_wield(w, pc, a, 0) == ARC_INV_OK);
    EXPECT(arc_inv_wield(w, pc, b, 1) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == c);
    EXPECT(arc_inv_wielded_in(w, pc, 1) == a);
    EXPECT(!arc_inv_is_wielding(w, pc, b));
    EXPECT(arc_inv_location(w, b) >= 0);
    arc_inv_world_destroy(w);
}

static void t_autoequip_int32_max_displacement(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, loose0, loose_max, broken;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &loose0) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &loose_max) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &broken) == ARC_INV_OK);
    EXPECT(arc_inv_set_flags(w, broken, ARC_IF_BROKEN) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, loose0, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, loose_max, INT32_MAX) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, broken, 1) == ARC_INV_OK);
    EXPECT(arc_inv_wield(w, pc, broken, 0) == ARC_INV_OK);
    EXPECT(arc_inv_auto_equip(w, pc) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == 0);
    EXPECT(arc_inv_location(w, broken) >= 0);
    EXPECT(arc_inv_location(w, broken) != 0 && arc_inv_location(w, broken) != INT32_MAX);
    arc_inv_world_destroy(w);
}

static void t_encumbrance_tiers(void) {
    arc_inv_world *w = arc_inv_world_create();
    arc_inv_rules rules = { .carry_capacity = tiny_capacity };
    arc_inv_world_set_rules(w, &rules);
    int32_t pc, stack;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &stack) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, stack, 0) == ARC_INV_OK);
    EXPECT(arc_inv_set_strength(w, pc, 100) == ARC_INV_OK);
    EXPECT(arc_inv_carry_capacity(w, pc) == 100);
    static const struct { int32_t weight, quantity; int tier; } cases[] = {
        { 0, 1, ARC_INV_ENC_NONE }, { 25, 2, ARC_INV_ENC_NONE },
        { 51, 1, ARC_INV_ENC_LIGHT }, { 25, 3, ARC_INV_ENC_LIGHT },
        { 76, 1, ARC_INV_ENC_MEDIUM }, { 25, 4, ARC_INV_ENC_MEDIUM },
        { 101, 1, ARC_INV_ENC_HEAVY }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        EXPECT(arc_inv_set_weight(w, stack, cases[i].weight) == ARC_INV_OK);
        EXPECT(arc_inv_set_quantity(w, stack, cases[i].quantity) == ARC_INV_OK);
        EXPECT(arc_inv_carried_weight(w, pc) == cases[i].weight * cases[i].quantity);
        int tier = arc_inv_encumbrance_tier(w, pc);
        EXPECT(tier == cases[i].tier);
        EXPECT((tier == ARC_INV_ENC_HEAVY) == (arc_inv_encumbered(w, pc) == 1));
    }
    for (int32_t strength = 0; strength >= -1; strength--) {
        EXPECT(arc_inv_set_strength(w, pc, strength) == ARC_INV_OK);
        EXPECT(arc_inv_carry_capacity(w, pc) == strength);
        EXPECT(arc_inv_encumbrance_tier(w, pc) == ARC_INV_ENC_HEAVY);
        EXPECT(arc_inv_encumbered(w, pc) == 1);
        EXPECT(arc_inv_set_weight(w, stack, 0) == ARC_INV_OK);
        EXPECT(arc_inv_encumbrance_tier(w, pc) ==
               (strength < 0 ? ARC_INV_ENC_HEAVY : ARC_INV_ENC_NONE));
        EXPECT(arc_inv_encumbered(w, pc) == (strength < 0));
        EXPECT(arc_inv_set_weight(w, stack, 101) == ARC_INV_OK);
    }
    EXPECT(arc_inv_set_strength(w, pc, INT32_MAX) == ARC_INV_OK);
    EXPECT(arc_inv_carry_capacity(w, pc) == INT32_MAX);
    EXPECT(arc_inv_set_weight(w, stack, INT32_MAX) == ARC_INV_OK);
    EXPECT(arc_inv_encumbrance_tier(w, pc) == ARC_INV_ENC_MEDIUM);
    EXPECT(arc_inv_encumbered(w, pc) == 0);
    EXPECT(arc_inv_set_quantity(w, stack, 2) == ARC_INV_OK);
    EXPECT(arc_inv_carried_weight(w, pc) == INT32_MAX);
    EXPECT(arc_inv_encumbrance_tier(w, pc) == ARC_INV_ENC_HEAVY);
    EXPECT(arc_inv_encumbered(w, pc) == 1);
    arc_inv_world_destroy(w);
}

/* T-INV-11 — a holder + its items (incl. an unknown field) round-trips. */
static void t_roundtrip(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, sw, arrows;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_adjust_gold(w, pc, 1234, NULL) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sw) == ARC_INV_OK);
    EXPECT(arc_inv_set_weight(w, sw, 10) == ARC_INV_OK);
    EXPECT(arc_inv_set_durability(w, sw, 0, 50) == ARC_INV_OK);
    const uint8_t uap[] = { 0x11, 0x22, 0x33 };
    EXPECT(arc_inv_set_raw(w, sw, uap, sizeof uap) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &arrows) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, arrows, 40) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, sw, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, arrows, 1) == ARC_INV_OK);

    uint8_t buf[512]; size_t n = 0;
    EXPECT(arc_inv_pack(w, pc, buf, sizeof buf, &n) == ARC_INV_OK);
    arc_inv_world *w2 = arc_inv_world_create();
    int32_t pc2;
    EXPECT(arc_inv_unpack(w2, buf, n, &pc2) == ARC_INV_OK);
    EXPECT(arc_inv_gold(w2, pc2) == 1234);
    EXPECT(arc_inv_collection_count(w2, pc2) == 2);
    int32_t c0 = arc_inv_collection_at(w2, pc2, 0);
    int32_t c1 = arc_inv_collection_at(w2, pc2, 1);
    EXPECT(arc_inv_object_type(w2, c0) == ARC_ITEM_WEAPON);
    EXPECT(arc_inv_weight(w2, c0) == 10);
    int32_t dur_cur = -1, dur_max = -1;
    EXPECT(arc_inv_durability(w2, c0, &dur_cur, &dur_max) == 1);
    EXPECT(dur_cur == 0 && dur_max == 50);
    EXPECT(arc_inv_auto_equip(w2, pc2) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w2, pc2, 0) == 0);
    size_t rl = 0; const uint8_t *r = arc_inv_raw(w2, c0, &rl);
    EXPECT(rl == sizeof uap && r && memcmp(r, uap, rl) == 0);  /* unknown kept  */
    EXPECT(arc_inv_object_type(w2, c1) == ARC_ITEM_AMMO);
    EXPECT(arc_inv_quantity(w2, c1) == 40);
    /* size-only + too-small buffer paths. */
    size_t need = 0;
    EXPECT(arc_inv_pack(w, pc, NULL, 0, &need) == ARC_INV_OK && need == n);
    size_t short_n = 0;
    EXPECT(arc_inv_pack(w, pc, buf, 4, &short_n) == ARC_INV_ERANGE);
    arc_inv_world_destroy(w); arc_inv_world_destroy(w2);
}

/* Error paths: bad handles never fault; malformed unpack is rejected. */
static void t_error_paths(void) {
    arc_inv_world *w = arc_inv_world_create();
    EXPECT(arc_inv_new(NULL, ARC_ITEM_GENERIC, 0, NULL) == ARC_INV_EINVAL);
    EXPECT(arc_inv_set_weight(w, 999, 1) == ARC_INV_ERANGE);
    EXPECT(arc_inv_weight(w, 999) == 0);            /* getter: no fault         */
    EXPECT(arc_inv_insert(w, 1, 2, 0) == ARC_INV_ERANGE);
    int32_t h;
    const uint8_t junk[] = { 0, 1, 2, 3 };
    EXPECT(arc_inv_unpack(w, junk, sizeof junk, &h) == ARC_INV_EINVAL); /* magic */
    EXPECT(arc_inv_strerror(ARC_INV_OK) != NULL);
    arc_inv_world_destroy(w);
    arc_inv_world_destroy(NULL);                    /* NULL-safe                */
}

/* Finding 3 regression: stack split/merge prototype, child count, and raw byte handling */
static void t_stack_split_merge_regression(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t proto, s1, s2, extra;
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 1, &proto) == ARC_INV_OK);
    EXPECT(arc_inv_stack_split(w, proto, 1, &extra) == ARC_INV_ETYPE);

    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &s1) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &s2) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, s1, 10) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, s2, 10) == ARC_INV_OK);
    EXPECT(arc_inv_stack_merge(w, proto, s2) == ARC_INV_ETYPE);
    EXPECT(arc_inv_stack_merge(w, s1, proto) == ARC_INV_ETYPE);

    /* Split with raw bytes: verify raw bytes are cloned */
    const uint8_t raw_bytes[] = { 0xAA, 0xBB, 0xCC };
    EXPECT(arc_inv_set_raw(w, s1, raw_bytes, sizeof raw_bytes) == ARC_INV_OK);
    EXPECT(arc_inv_stack_split(w, s1, 3, &extra) == ARC_INV_OK);
    size_t elen = 0;
    const uint8_t *eraw = arc_inv_raw(w, extra, &elen);
    EXPECT(elen == sizeof raw_bytes && eraw && memcmp(eraw, raw_bytes, elen) == 0);

    /* Merge with different raw bytes is rejected (does not destroy extra) */
    const uint8_t diff_bytes[] = { 0xAA, 0xBB, 0xDD };
    EXPECT(arc_inv_set_raw(w, extra, diff_bytes, sizeof diff_bytes) == ARC_INV_OK);
    EXPECT(arc_inv_stack_merge(w, s1, extra) == ARC_INV_ETYPE);
    EXPECT(arc_inv_is_valid(w, extra) == 1);

    /* Merge with matching raw bytes succeeds */
    EXPECT(arc_inv_set_raw(w, extra, raw_bytes, sizeof raw_bytes) == ARC_INV_OK);
    EXPECT(arc_inv_stack_merge(w, s1, extra) == ARC_INV_OK);
    EXPECT(arc_inv_is_valid(w, extra) == 0);
    EXPECT(arc_inv_quantity(w, s1) == 10);

    /* Container with children cannot be split or merged */
    int32_t c1, c2, child;
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &c1) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_AMMO, 0, &c2) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &child) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, c1, 5) == ARC_INV_OK);
    EXPECT(arc_inv_set_quantity(w, c2, 5) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, c1, child, 0) == ARC_INV_OK);
    EXPECT(arc_inv_stack_split(w, c1, 2, &extra) == ARC_INV_ESTATE);
    EXPECT(arc_inv_stack_merge(w, c2, c1) == ARC_INV_ESTATE);
    EXPECT(arc_inv_stack_merge(w, c1, c2) == ARC_INV_ESTATE);

    arc_inv_world_destroy(w);
}

/* Finding 4 regression: pack/unpack prototype preservation & validation rollback */
static void t_unpack_rollback_and_proto_regression(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t proto, holder, item;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 1, &proto) == ARC_INV_OK);
    EXPECT(arc_inv_set_weight(w, proto, 15) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w, proto, 350) == ARC_INV_OK);

    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &holder) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &item) == ARC_INV_OK);
    EXPECT(arc_inv_set_proto(w, item, proto) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, holder, item, 0) == ARC_INV_OK);

    uint8_t buf[512]; size_t n = 0;
    EXPECT(arc_inv_pack(w, holder, buf, sizeof buf, &n) == ARC_INV_OK);

    /* Unpack in w2 with proto registered at handle 1 */
    arc_inv_world *w2 = arc_inv_world_create();
    int32_t proto2;
    EXPECT(arc_inv_new(w2, ARC_ITEM_WEAPON, 1, &proto2) == ARC_INV_OK);
    EXPECT(proto2 == proto);
    EXPECT(arc_inv_set_weight(w2, proto2, 15) == ARC_INV_OK);
    EXPECT(arc_inv_set_base_worth(w2, proto2, 350) == ARC_INV_OK);

    int32_t holder2;
    EXPECT(arc_inv_unpack(w2, buf, n, &holder2) == ARC_INV_OK);
    int32_t item2 = arc_inv_collection_at(w2, holder2, 0);
    EXPECT(arc_inv_weight(w2, item2) == 15);
    EXPECT(arc_inv_base_worth(w2, item2) == 350);

    /* Rollback on corrupted unpack: no objects leaked */
    arc_inv_world *w3 = arc_inv_world_create();
    uint8_t bad_buf[512];
    memcpy(bad_buf, buf, n);
    /* In pack_obj (v2): type(4)+uid(4)+is_proto(4)+proto(4)+pro_id(4)+flags(4)+
     * present(4)+weight(4)+base_worth(4)+magic_worth(4)+charges(4)=44 bytes to
     * quantity (holder record = 15 fields + raw_len). */
    size_t child_qty_offset = 8 + (4 * 15 + 4) + 4 + (4 * 11);
    bad_buf[child_qty_offset] = 0;
    bad_buf[child_qty_offset + 1] = 0;
    bad_buf[child_qty_offset + 2] = 0;
    bad_buf[child_qty_offset + 3] = 0;
    int32_t h3;
    EXPECT(arc_inv_unpack(w3, bad_buf, n, &h3) == ARC_INV_ERANGE);
    /* Verify w3 has 0 valid objects (holder was destroyed) */
    EXPECT(arc_inv_is_valid(w3, 1) == 0);
    EXPECT(arc_inv_is_valid(w3, 2) == 0);

    arc_inv_world_destroy(w);
    arc_inv_world_destroy(w2);
    arc_inv_world_destroy(w3);
}

/* Finding 5 regression: P_FLAGS and P_STRENGTH prototype inheritance */
static void t_flags_strength_proto_regression(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t proto, item;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 1, &proto) == ARC_INV_OK);
    EXPECT(arc_inv_set_flags(w, proto, ARC_IF_MAGICAL | ARC_IF_IDENTIFIED) == ARC_INV_OK);
    EXPECT(arc_inv_set_strength(w, proto, 80) == ARC_INV_OK);

    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &item) == ARC_INV_OK);
    EXPECT(arc_inv_set_proto(w, item, proto) == ARC_INV_OK);
    EXPECT(arc_inv_flags(w, item) == (ARC_IF_MAGICAL | ARC_IF_IDENTIFIED));

    /* Override flags on instance */
    EXPECT(arc_inv_set_flags(w, item, ARC_IF_BROKEN) == ARC_INV_OK);
    EXPECT(arc_inv_flags(w, item) == ARC_IF_BROKEN);

    /* Encumbrance with inherited strength on a holder */
    int32_t critter_proto, critter, heavy_item;
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 1, &critter_proto) == ARC_INV_OK);
    EXPECT(arc_inv_set_strength(w, critter_proto, 10) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &critter) == ARC_INV_OK);
    EXPECT(arc_inv_set_proto(w, critter, critter_proto) == ARC_INV_OK);

    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &heavy_item) == ARC_INV_OK);
    EXPECT(arc_inv_set_weight(w, heavy_item, 105) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, critter, heavy_item, 0) == ARC_INV_OK);
    /* 10 STR * default 10 = 100 capacity. 105 > 100 => encumbered */
    EXPECT(arc_inv_encumbered(w, critter) == 1);

    /* Instance override strength to 20 => 200 capacity => not encumbered */
    EXPECT(arc_inv_set_strength(w, critter, 20) == ARC_INV_OK);
    EXPECT(arc_inv_encumbered(w, critter) == 0);

    arc_inv_world_destroy(w);
}

/* Findings 6 & 7 regressions: equip slot bounds and transfer atomicity */
static void t_equip_bounds_and_transfer_atomicity_regression(void) {
    /* Finding 6: arc_inv_loc_slot and ARC_INV_EQUIP overflow guards */
    EXPECT(arc_inv_loc_slot(INT32_MIN) == INT32_MAX);
    EXPECT(ARC_INV_EQUIP(INT32_MAX) == INT32_MIN);

    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, pc2, weapon, weapon2, armor;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc2) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &weapon) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &weapon2) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_ARMOR, 0, &armor) == ARC_INV_OK);

    /* Equip slot checks in arc_inv_insert */
    EXPECT(arc_inv_insert(w, pc, weapon, ARC_INV_EQUIP(0)) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, weapon2, ARC_INV_EQUIP(0)) == ARC_INV_ESTATE); /* occupied */
    EXPECT(arc_inv_insert(w, pc, armor, ARC_INV_EQUIP(0)) == ARC_INV_ETYPE);     /* wrong slot */
    EXPECT(arc_inv_insert(w, pc, armor, ARC_INV_EQUIP(999)) == ARC_INV_ERANGE);  /* out of bounds */
    EXPECT(arc_inv_insert(w, pc, weapon2, 0) == ARC_INV_OK);

    /* Equip slot checks & atomicity in arc_inv_transfer */
    EXPECT(arc_inv_transfer(w, weapon2, pc, ARC_INV_EQUIP(0)) == ARC_INV_ESTATE);
    EXPECT(arc_inv_parent(w, weapon2) == pc && arc_inv_location(w, weapon2) == 0);

    EXPECT(arc_inv_transfer(w, weapon2, pc2, ARC_INV_EQUIP(999)) == ARC_INV_ERANGE);
    EXPECT(arc_inv_parent(w, weapon2) == pc && arc_inv_location(w, weapon2) == 0);

    EXPECT(arc_inv_transfer(w, weapon2, weapon2, 0) == ARC_INV_EINVAL);
    EXPECT(arc_inv_parent(w, weapon2) == pc && arc_inv_location(w, weapon2) == 0);

    arc_inv_world_destroy(w);
}

/* ---- ARC-01 (audit #7): persistent u32 instance identity + .pro foundation.
 * Item equality is uid-based — two instances of the SAME data prototype are
 * DIFFERENT items; ids survive pack/unpack and are never reused. ------------- */
static void t_arc01_instance_identity(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t proto, a, b;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 1, &proto) == ARC_INV_OK);
    EXPECT(arc_inv_set_pro_id(w, proto, 1250) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &a) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &b) == ARC_INV_OK);
    /* same .pro foundation, distinct instance ids (never name comparison) */
    EXPECT(arc_inv_set_proto(w, a, proto) == ARC_INV_OK);
    EXPECT(arc_inv_pro_id(w, a) == 1250);            /* chain resolution       */
    EXPECT(arc_inv_set_pro_id(w, b, 1250) == ARC_INV_OK);
    EXPECT(arc_inv_pro_id(w, b) == 1250);
    EXPECT(arc_inv_uid(w, a) != 0 && arc_inv_uid(w, b) != 0);
    EXPECT(arc_inv_uid(w, a) != arc_inv_uid(w, b));
    EXPECT(arc_inv_find_uid(w, arc_inv_uid(w, a)) == a);
    /* a destroyed instance's uid is never reused */
    uint32_t uid_a = arc_inv_uid(w, a);
    EXPECT(arc_inv_destroy(w, a) == ARC_INV_OK);
    EXPECT(arc_inv_find_uid(w, uid_a) == 0);
    int32_t c;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &c) == ARC_INV_OK);
    EXPECT(arc_inv_uid(w, c) != uid_a);
    /* uid + .pro foundation survive the pack/unpack round-trip (persistence) */
    int32_t pack_pc;
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &pack_pc) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pack_pc, b, 0) == ARC_INV_OK);
    uint8_t buf[512]; size_t n = 0;
    EXPECT(arc_inv_pack(w, pack_pc, buf, sizeof buf, &n) == ARC_INV_OK);
    arc_inv_world *w2 = arc_inv_world_create();
    int32_t pc2;
    EXPECT(arc_inv_unpack(w2, buf, n, &pc2) == ARC_INV_OK);
    int32_t b2 = arc_inv_collection_at(w2, pc2, 0);
    EXPECT(b2 != 0);
    EXPECT(arc_inv_uid(w2, b2) == arc_inv_uid(w, b));   /* identity preserved  */
    EXPECT(arc_inv_pro_id(w2, b2) == 1250);             /* foundation survives */
    EXPECT(arc_inv_parent(w2, b2) == pc2);
    /* the restored uid is never handed out again in the target world */
    int32_t d;
    EXPECT(arc_inv_new(w2, ARC_ITEM_AMMO, 0, &d) == ARC_INV_OK);
    EXPECT(arc_inv_uid(w2, d) != arc_inv_uid(w2, b2));
    arc_inv_world_destroy(w2);
    arc_inv_world_destroy(w);
}

/* ---- ARC-01 (audit #7): transfers are atomic WITH THE SOURCE and respect a
 * destination cap — a full pack consumes nothing (the primitive behind loot
 * take, vendor barter and scripted transfers). ------------------------------- */
static void t_arc01_transfer_source_and_cap(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, ground, x, y, z;
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &ground) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &x) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, ground, x, 0) == ARC_INV_OK);
    /* wrong source: rejected, nothing moved (a transfer never steals) */
    EXPECT(arc_inv_transfer_from(w, x, pc, ground, 0, 0) == ARC_INV_ENOTFOUND);
    EXPECT(arc_inv_parent(w, x) == ground);
    /* correct source: moves atomically (pack cap 1) */
    EXPECT(arc_inv_transfer_from(w, x, ground, pc, 0, 1) == ARC_INV_OK);
    EXPECT(arc_inv_parent(w, x) == pc);
    /* pack is now full: a second ground item must NOT be consumed */
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &y) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, ground, y, 0) == ARC_INV_OK);
    EXPECT(arc_inv_transfer_from(w, y, ground, pc, 1, 1) == ARC_INV_EFULL);
    EXPECT(arc_inv_parent(w, y) == ground);          /* stayed on the "ground" */
    EXPECT(arc_inv_collection_count(w, ground) == 1);
    EXPECT(arc_inv_collection_count(w, pc) == 1);
    /* free object with from_holder 0 works */
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &z) == ARC_INV_OK);
    EXPECT(arc_inv_transfer_from(w, z, 0, ground, 0, 0) == ARC_INV_OK);
    EXPECT(arc_inv_parent(w, z) == ground);
    /* ownership queries are id-based (.pro data id), not name-based */
    EXPECT(arc_inv_set_pro_id(w, z, 4242) == ARC_INV_OK);
    EXPECT(arc_inv_holder_has_pro(w, ground, 4242) == 1);
    EXPECT(arc_inv_holder_has_pro(w, pc, 4242) == 0);
    EXPECT(arc_inv_holder_has_pro(w, ground, ARC_INV_PRO_NONE) == 0);
    arc_inv_world_destroy(w);
}

/* ---- ARC-01 (gate finding 4): a holder must never be moved into its own
 * subtree — arc_inv_transfer_from rejects container-into-descendant cycles. - */
static void t_arc01_transfer_cycle_guard(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t a, b, x, c;
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &a) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &b) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &x) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, a, b, 0) == ARC_INV_OK);      /* a contains b    */
    EXPECT(arc_inv_insert(w, b, x, 0) == ARC_INV_OK);      /* b contains x    */
    /* a -> b (own child) and a -> x (own grandchild): both rejected, atomic */
    EXPECT(arc_inv_transfer_from(w, a, 0, b, 0, 0) == ARC_INV_EINVAL);
    EXPECT(arc_inv_transfer_from(w, a, 0, x, 0, 0) == ARC_INV_EINVAL);
    EXPECT(arc_inv_parent(w, a) == 0);                     /* nothing moved    */
    EXPECT(arc_inv_parent(w, b) == a);
    EXPECT(arc_inv_parent(w, x) == b);
    EXPECT(arc_inv_collection_count(w, b) == 1);
    /* an unrelated transfer through transfer_from still works */
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &c) == ARC_INV_OK);
    EXPECT(arc_inv_transfer_from(w, x, b, c, 0, 0) == ARC_INV_OK);
    EXPECT(arc_inv_parent(w, x) == c);
    EXPECT(arc_inv_collection_count(w, b) == 0);
    arc_inv_world_destroy(w);
}

/* ---- ARC-01 gate-2 finding 4: transferring an already-wielded item onto its
 * OWN slot (same-holder re-wield / slot reorder) must succeed; another item's
 * occupied slot must stay untouchable. --------------------------------------- */
static void t_arc02_transfer_wield_reslot_regression(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, sw, sw2;
    EXPECT(arc_inv_new(w, ARC_ITEM_GENERIC, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sw) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &sw2) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, sw, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, sw2, 1) == ARC_INV_OK);
    EXPECT(arc_inv_wield(w, pc, sw, 0) == ARC_INV_OK);
    /* same item, same equip slot: legitimate re-slot (was wrongly ESTATE)    */
    EXPECT(arc_inv_transfer_from(w, sw, pc, pc, ARC_INV_EQUIP(0), 0) == ARC_INV_OK);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == sw);
    EXPECT(arc_inv_parent(w, sw) == pc);
    /* a DIFFERENT item may not steal the occupied slot                        */
    EXPECT(arc_inv_transfer_from(w, sw2, pc, pc, ARC_INV_EQUIP(0), 0) == ARC_INV_ESTATE);
    EXPECT(arc_inv_wielded_in(w, pc, 0) == sw);
    /* moving the wielded item to a pack cell via transfer_from also works    */
    EXPECT(arc_inv_transfer_from(w, sw, pc, pc, 5, 0) == ARC_INV_OK);
    EXPECT(arc_inv_location(w, sw) == 5);
    arc_inv_world_destroy(w);
}

/* ---- ARC-01 gate-3 finding 3: UINT32_MAX is reserved for the codec. Hand-
 * built v2 blobs prove: the sentinel uid is rejected on load, and the last
 * usable uid (UINT32_MAX-1) loads but EXHAUSTS the allocator before it could
 * ever hand out the reserved value. ------------------------------------------ */
static void put32le(uint8_t *b, size_t *o, uint32_t v) {
    b[(*o)++] = (uint8_t)v;
    b[(*o)++] = (uint8_t)(v >> 8);
    b[(*o)++] = (uint8_t)(v >> 16);
    b[(*o)++] = (uint8_t)(v >> 24);
}
static size_t mk_v2_holder_blob(uint8_t *b, uint32_t uid) {
    size_t o = 0;
    put32le(b, &o, 0x56494E41u);                /* PACK_MAGIC                  */
    put32le(b, &o, 2u);                         /* PACK_VERSION                */
    put32le(b, &o, ARC_ITEM_GENERIC);           /* object_type                 */
    put32le(b, &o, uid);                        /* uid                         */
    put32le(b, &o, 0);                          /* is_prototype                */
    put32le(b, &o, 0);                          /* proto                       */
    put32le(b, &o, (uint32_t)ARC_INV_PRO_NONE); /* pro_id                      */
    put32le(b, &o, 0);                          /* flags                       */
    put32le(b, &o, 0);                          /* present                     */
    put32le(b, &o, 0);                          /* weight                      */
    put32le(b, &o, 0);                          /* base_worth                  */
    put32le(b, &o, 0);                          /* magic_worth                 */
    put32le(b, &o, 0);                          /* charges                     */
    put32le(b, &o, 1);                          /* quantity                    */
    put32le(b, &o, 0);                          /* location                    */
    put32le(b, &o, 0);                          /* gold                        */
    put32le(b, &o, 0);                          /* strength                    */
    put32le(b, &o, 0);                          /* raw_len                     */
    put32le(b, &o, 0);                          /* item_count                  */
    return o;
}
static void t_arc03_uid_space_reservation(void) {
    uint8_t blob[80];
    /* the reserved sentinel never loads (a save with it would be corrupt)   */
    size_t n = mk_v2_holder_blob(blob, UINT32_MAX);
    arc_inv_world *w = arc_inv_world_create();
    int32_t h;
    EXPECT(arc_inv_unpack(w, blob, n, &h) == ARC_INV_ERANGE);
    arc_inv_world_destroy(w);
    /* the last usable uid loads ...                                          */
    n = mk_v2_holder_blob(blob, UINT32_MAX - 1u);
    w = arc_inv_world_create();
    EXPECT(arc_inv_unpack(w, blob, n, &h) == ARC_INV_OK);
    EXPECT(arc_inv_uid(w, h) == UINT32_MAX - 1u);
    /* ... and the allocator stops BEFORE the sentinel (id space exhausted)  */
    int32_t x;
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &x) == ARC_INV_EFULL);
    arc_inv_world_destroy(w);
}

/* ---- ARC-01 review P2: the uid sequence must survive pack/unpack. An id
 * held by an instance OUTSIDE the packed holder (or destroyed before packing)
 * must never be re-issued after loading - the v3 trailer carries the world
 * counter; deriving max(loaded uid)+1 would hand out uid c again. ----------- */
static void t_arc01_uid_sequence_no_reuse_after_load(void) {
    arc_inv_world *w = arc_inv_world_create();
    int32_t pc, a, b, c;
    EXPECT(arc_inv_new(w, ARC_ITEM_CONTAINER, 0, &pc) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &a) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &b) == ARC_INV_OK);
    EXPECT(arc_inv_new(w, ARC_ITEM_WEAPON, 0, &c) == ARC_INV_OK);   /* outside */
    EXPECT(arc_inv_insert(w, pc, a, 0) == ARC_INV_OK);
    EXPECT(arc_inv_insert(w, pc, b, 1) == ARC_INV_OK);
    uint32_t uid_c = arc_inv_uid(w, c);
    uint8_t buf[1024];
    size_t len = 0;
    EXPECT(arc_inv_pack(w, pc, buf, sizeof buf, &len) == ARC_INV_OK);
    arc_inv_world *w2 = arc_inv_world_create();
    int32_t h2 = 0;
    EXPECT(arc_inv_unpack(w2, buf, len, &h2) == ARC_INV_OK);
    int32_t fresh = 0;
    EXPECT(arc_inv_new(w2, ARC_ITEM_WEAPON, 0, &fresh) == ARC_INV_OK);
    EXPECT(arc_inv_uid(w2, fresh) > uid_c);   /* retired or foreign id never reused */
    EXPECT(arc_inv_find_uid(w2, uid_c) == 0); /* uid c is not in the blob      */
    arc_inv_world_destroy(w2);
    arc_inv_world_destroy(w);
}

/* ---- ARC-01 gate-4: v1 save COMPAT (fresh uids on restore), exhausted-seq
 * round-trip, and truncated-v3-trailer rollback. ---------------------------- */
static size_t mk_v1_holder_blob(uint8_t *b) {
    /* v1.0.0 record layout: NO uid / pro_id fields. */
    size_t o = 0;
    put32le(b, &o, 0x56494E41u);                /* PACK_MAGIC                  */
    put32le(b, &o, 1u);                         /* PACK_VERSION 1              */
    put32le(b, &o, ARC_ITEM_GENERIC);           /* object_type                 */
    put32le(b, &o, 0);                          /* is_prototype                */
    put32le(b, &o, 0);                          /* proto                       */
    put32le(b, &o, 0);                          /* flags                       */
    put32le(b, &o, 0);                          /* present                     */
    put32le(b, &o, 0);                          /* weight                      */
    put32le(b, &o, 0);                          /* base_worth                  */
    put32le(b, &o, 0);                          /* magic_worth                 */
    put32le(b, &o, 0);                          /* charges                     */
    put32le(b, &o, 1);                          /* quantity                    */
    put32le(b, &o, 0);                          /* location                    */
    put32le(b, &o, 0);                          /* gold                        */
    put32le(b, &o, 0);                          /* strength                    */
    put32le(b, &o, 0);                          /* raw_len                     */
    put32le(b, &o, 0);                          /* item_count                  */
    return o;
}
static void t_arc04_v1_compat_trailer_and_exhaustion(void) {
    /* (1) a hand-built v1 blob loads and gets a FRESH allocator uid        */
    uint8_t b1[80];
    size_t n1 = mk_v1_holder_blob(b1);
    arc_inv_world *w = arc_inv_world_create();
    int32_t h1 = 0;
    EXPECT(arc_inv_unpack(w, b1, n1, &h1) == ARC_INV_OK);
    EXPECT(h1 != 0);
    EXPECT(arc_inv_uid(w, h1) != 0 && arc_inv_uid(w, h1) != UINT32_MAX);
    arc_inv_world_destroy(w);

    /* (2) build an EXHAUSTED world (v2 restore of uid UINT32_MAX-1), save it
     * through the v3 writer and reload: the exhausted sequence survives —
     * the next spawn fails instead of reusing ids                        */
    uint8_t b2[80];
    size_t n2 = mk_v2_holder_blob(b2, UINT32_MAX - 1u);
    arc_inv_world *we = arc_inv_world_create();
    int32_t he = 0;
    EXPECT(arc_inv_unpack(we, b2, n2, &he) == ARC_INV_OK);
    uint8_t b3[128]; size_t n3 = 0;
    EXPECT(arc_inv_pack(we, he, b3, sizeof b3, &n3) == ARC_INV_OK && n3 > 0);
    arc_inv_world *wr = arc_inv_world_create();
    int32_t hr = 0;
    EXPECT(arc_inv_unpack(wr, b3, n3, &hr) == ARC_INV_OK);
    EXPECT(arc_inv_uid(wr, hr) == UINT32_MAX - 1u);
    int32_t x;
    EXPECT(arc_inv_new(wr, ARC_ITEM_WEAPON, 0, &x) == ARC_INV_EFULL);

    /* (3) the same v3 blob with the trailer TRUNCATED: error + rolled back */
    arc_inv_world *wt = arc_inv_world_create();
    int32_t ht = 0;
    EXPECT(arc_inv_unpack(wt, b3, n3 - 1, &ht) == ARC_INV_ERANGE);
    EXPECT(arc_inv_is_valid(wt, 1) == 0);        /* no leftover objects       */
    int32_t y;
    EXPECT(arc_inv_new(wt, ARC_ITEM_WEAPON, 0, &y) == ARC_INV_OK); /* usable  */
    arc_inv_world_destroy(we);
    arc_inv_world_destroy(wr);
    arc_inv_world_destroy(wt);
}

int main(void) {
    t_item_is_object();
    t_proto_inherit();
    t_membership();
    t_gold();
    t_stacking();
    t_weight();
    t_encumbrance_tiers();
    t_arcanum_capacity();
    t_equip();
    t_autoequip();
    t_autoequip_versatile_reallocation();
    t_autoequip_int32_max_displacement();
    t_roundtrip();
    t_error_paths();
    t_stack_split_merge_regression();
    t_unpack_rollback_and_proto_regression();
    t_flags_strength_proto_regression();
    t_equip_bounds_and_transfer_atomicity_regression();
    t_arc01_instance_identity();
    t_arc01_transfer_source_and_cap();
    t_arc01_transfer_cycle_guard();
    t_arc02_transfer_wield_reslot_regression();
    t_arc01_uid_sequence_no_reuse_after_load();
    t_arc03_uid_space_reservation();
    t_arc04_v1_compat_trailer_and_exhaustion();
    if (fails) { printf("test_inventory: %d FAILED\n", fails); return 1; }
    printf("test_inventory: OK\n");
    return 0;
}
