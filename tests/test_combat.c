/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Acceptance tests T-CB-1..T-CB-11 for SA-08 combat core (B-123).
 *
 * Covers docs/spec/combat.md §18, §19:
 * - T-CB-1: AP gates actions (cost check, deduction, refusal on insufficient AP).
 * - T-CB-2: TB turn order, initiative, Whos_Turn_Set, subturns, stable tie-break, round wrap.
 * - T-CB-3: RT cadence from AP<->time schedule on TimeEvent queue.
 * - T-CB-4: To-hit outcome set {crit-miss, miss, hit, crit-hit}, SAP hooks, PRNG determinism.
 * - T-CB-5: Damage pipeline, DR, percentage resistance, unresistable bypass, unknown damage stop.
 * - T-CB-6: Fatigue -> unconsciousness, recovery, HP -> death, Dying(12), invulnerability clamp.
 * - T-CB-7: Synthetic timed effects: poison ticks, to-hit buff, TB clock increments & draining.
 * - T-CB-8: Exact §18 worked TB exchange: byte-for-byte trace & final state.
 * - T-CB-9: RT <-> TB mode switch preserves partial AP, active effects, and queued TimeEvents.
 * - T-CB-10: Co-op turn ownership (P1 PC, P2 companion), P2 denied counts, shared break, leash.
 * - T-CB-11: Cross-run determinism: byte-identical trace comparison.
 *
 * libc-only, float-free, integer-only, deterministic (D-025/D-026).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "game/combat.h"
#include "core/timeevent.h"
#include "coop/owned.h"

static int fails = 0;
#define EXPECT(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fails++; \
    } \
} while (0)

#define EXPECT_EQ(a, b) do { \
    if ((int64_t)(a) != (int64_t)(b)) { \
        printf("FAIL %s:%d: got %lld, expected %lld (%s == %s)\n", \
               __FILE__, __LINE__, (long long)(a), (long long)(b), #a, #b); \
        fails++; \
    } \
} while (0)

/* Helper: Hook recorder */
typedef struct {
    int sap;
    uint32_t recipient;
} hook_record;

typedef struct {
    hook_record records[64];
    uint32_t count;
} hook_log;

static void test_hook_fn(void *user, int sap, uint32_t recipient_id)
{
    hook_log *hl = (hook_log *)user;
    if (hl && hl->count < 64) {
        hl->records[hl->count].sap = sap;
        hl->records[hl->count].recipient = recipient_id;
        hl->count++;
    }
}

/* Helper for scripted rolls */
static uint32_t scripted_roll_draw(void *user, uint32_t bound)
{
    arc_combat_roll_tape *tape = (arc_combat_roll_tape *)user;
    return arc_combat_roll_tape_draw(tape, bound);
}

/* ========================================================================= */
/* T-CB-1: AP gates actions                                                  */
/* ========================================================================= */
static void test_t_cb_1(void)
{
    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.cost_move = 2;
    cfg.cost_attack = 4;
    arc_combat_init(&c, &cfg, NULL);

    arc_combat_actor a = { 0 };
    a.id = 1;
    a.active = 1;
    a.speed = 5;
    a.ap = 5;
    a.max_ap = 5;
    a.hp = 20;
    a.max_hp = 20;
    a.fatigue = 10;
    a.max_fatigue = 10;
    arc_combat_add_actor(&c, &a);

    arc_combat_actor def = { 0 };
    def.id = 2;
    def.active = 1;
    def.hp = 20;
    def.max_hp = 20;
    arc_combat_add_actor(&c, &def);

    arc_combat_tb_start(&c);
    arc_combat_whos_turn_set(&c, 1);

    /* Allowed action: move costing 2 AP (AP 5 >= 2). AP becomes 3 */
    int rc = arc_combat_move(&c, ARC_COMBAT_CTRL_P1, 1, 1, 0);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    arc_combat_actor *cur = arc_combat_get_actor(&c, 1);
    EXPECT(cur != NULL);
    EXPECT_EQ(cur->ap, 3);

    /* Refused action: attack costing 4 AP (AP 3 < 4) */
    rc = arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    EXPECT_EQ(rc, ARC_COMBAT_ENOAP);
    EXPECT_EQ(cur->ap, 3); /* Unchanged, no negative AP */

    /* Move again costing 2 AP (AP 3 >= 2). AP becomes 1 */
    rc = arc_combat_move(&c, ARC_COMBAT_CTRL_P1, 1, 0, 1);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(cur->ap, 1);

    /* Move costing 2 AP fails (AP 1 < 2) */
    rc = arc_combat_move(&c, ARC_COMBAT_CTRL_P1, 1, 1, 0);
    EXPECT_EQ(rc, ARC_COMBAT_ENOAP);
    EXPECT_EQ(cur->ap, 1);
}

/* ========================================================================= */
/* T-CB-2: TB turn order & sub-turns                                         */
/* ========================================================================= */
static void test_t_cb_2(void)
{
    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    arc_combat_init(&c, &cfg, NULL);

    /* Three combatants: hi (speed 20), mid1 (speed 10), mid2 (speed 10, tie-break by registration) */
    arc_combat_actor a1 = { 0 };
    a1.id = 101; a1.active = 1; a1.speed = 10; a1.hp = 20; a1.fatigue = 10;
    arc_combat_add_actor(&c, &a1);

    arc_combat_actor a2 = { 0 };
    a2.id = 102; a2.active = 1; a2.speed = 20; a2.hp = 20; a2.fatigue = 10;
    arc_combat_add_actor(&c, &a2);

    arc_combat_actor a3 = { 0 };
    a3.id = 103; a3.active = 1; a3.speed = 10; a3.hp = 20; a3.fatigue = 10;
    arc_combat_add_actor(&c, &a3);

    arc_combat_tb_start(&c);

    /* Round 1 begins. Highest initiative a2 (id 102) should go first */
    EXPECT_EQ(arc_combat_current_round(&c), 1);
    EXPECT_EQ(arc_combat_current_actor(&c), 102);

    /* End a2's turn -> next is a1 (id 101, stable tie-break before a3) */
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 102);
    EXPECT_EQ(arc_combat_current_actor(&c), 101);

    /* End a1's turn -> next is a3 (id 103) */
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 101);
    EXPECT_EQ(arc_combat_current_actor(&c), 103);

    /* End a3's turn -> round wraps to Round 2, first actor is a2 (102) again */
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 103);
    EXPECT_EQ(arc_combat_current_round(&c), 2);
    EXPECT_EQ(arc_combat_current_actor(&c), 102);
}

/* ========================================================================= */
/* T-CB-3: RT cadence from AP<->time                                         */
/* ========================================================================= */
static void test_t_cb_3(void)
{
    arc_timeevent te_buf[32];
    arc_timeevent_queue q;
    arc_timeevent_queue_init_buf(&q, te_buf, 32);

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.default_mode = ARC_COMBAT_MODE_RT;
    cfg.rt_recharge_ms_per_ap = 50; /* 50 ms per AP */
    arc_combat_init(&c, &cfg, &q);

    /* Fast attacker: attack cost 2 AP -> 100 ms recharge */
    arc_combat_actor a1 = { 0 };
    a1.id = 1; a1.active = 1; a1.speed = 10; a1.ap = 6; a1.max_ap = 6;
    a1.hp = 50; a1.fatigue = 20; a1.attack_cost_ap = 2;
    arc_combat_add_actor(&c, &a1);

    /* Slower attacker: attack cost 4 AP -> 200 ms recharge */
    arc_combat_actor a2 = { 0 };
    a2.id = 2; a2.active = 1; a2.speed = 10; a2.ap = 6; a2.max_ap = 6;
    a2.hp = 50; a2.fatigue = 20; a2.attack_cost_ap = 4;
    arc_combat_add_actor(&c, &a2);

    /* Target */
    arc_combat_actor victim = { 0 };
    victim.id = 3; victim.active = 1; victim.hp = 100; victim.fatigue = 50;
    arc_combat_add_actor(&c, &victim);

    arc_combat_set_mode(&c, ARC_COMBAT_MODE_RT);

    /* A1 attacks: spends 2 AP (remaining 4), schedules recharge event on queue */
    int rc = arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 3, 0);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 4);

    /* A2 attacks: spends 4 AP (remaining 2), schedules recharge event on queue */
    rc = arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 2, 3, 0);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->ap, 2);

    /* Queue should contain scheduled events */
    EXPECT(arc_timeevent_count(&q) >= 2);

    /* Advance time to 100 ms: A1's 2 AP recharge should fire (AP 4 -> 6) */
    arc_combat_rt_tick(&c, 100);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 6);
    /* A2 needs 200 ms, so at 100 ms A2 has only partially recharged or not ready for 4-AP swing */
    EXPECT(arc_combat_get_actor(&c, 2)->ap < 6);

    /* Advance time to 200 ms: A2's full recharge fires (AP back to 6) */
    arc_combat_rt_tick(&c, 200);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->ap, 6);
}

/* ========================================================================= */
/* T-CB-4: To-hit outcome set & determinism                                  */
/* ========================================================================= */
static void test_t_cb_4(void)
{
    hook_log hl;
    memset(&hl, 0, sizeof(hl));

    /* Rolls: 2 (crit-miss), 15 (miss), 50 (hit), 98 (crit-hit) */
    static const uint32_t scripted_rolls[4] = { 2, 15, 50, 98 };
    arc_combat_roll_tape tape = arc_combat_roll_tape_create(scripted_rolls, 4);

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.roll_fn = scripted_roll_draw;
    cfg.rng_user = &tape;
    cfg.on_hook = test_hook_fn;
    cfg.hook_user = &hl;
    cfg.crit_miss_max = 4;
    cfg.miss_max = 24;
    cfg.hit_max = 94;
    arc_combat_init(&c, &cfg, NULL);

    arc_combat_actor att = { 0 };
    att.id = 1; att.active = 1; att.speed = 20; att.ap = 20; att.max_ap = 20;
    att.hp = 50; att.base_damage = 5; att.attack_cost_ap = 1;
    arc_combat_add_actor(&c, &att);

    arc_combat_actor def = { 0 };
    def.id = 2; def.active = 1; def.speed = 10; def.hp = 100; def.fatigue = 50;
    arc_combat_add_actor(&c, &def);

    arc_combat_tb_start(&c);

    /* 1. Roll 2: crit-miss (0..4) -> CriticalMiss hook (35), drops weapon */
    hl.count = 0;
    arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    EXPECT_EQ(hl.count, 1);
    EXPECT_EQ(hl.records[0].sap, SAP_CRITICAL_MISS);
    EXPECT_EQ(hl.records[0].recipient, 1);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->weapon_dropped, 1);

    /* Reset dropped weapon for next attacks */
    arc_combat_get_actor(&c, 1)->weapon_dropped = 0;

    /* 2. Roll 15: miss (5..24) -> Miss hook (8) */
    hl.count = 0;
    arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    EXPECT_EQ(hl.count, 1);
    EXPECT_EQ(hl.records[0].sap, SAP_MISS);
    EXPECT_EQ(hl.records[0].recipient, 1);

    /* 3. Roll 50: hit (25..94) -> Hit (7), CritterHits (26), TakingDamage (23) */
    hl.count = 0;
    arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    EXPECT_EQ(hl.count, 3);
    EXPECT_EQ(hl.records[0].sap, SAP_HIT);
    EXPECT_EQ(hl.records[0].recipient, 1);
    EXPECT_EQ(hl.records[1].sap, SAP_CRITTER_HITS);
    EXPECT_EQ(hl.records[1].recipient, 1);
    EXPECT_EQ(hl.records[2].sap, SAP_TAKING_DAMAGE);
    EXPECT_EQ(hl.records[2].recipient, 2);

    /* 4. Roll 98: crit-hit (95..99) -> CriticalHit (34), Hit (7), CritterHits (26), TakingDamage (23) */
    hl.count = 0;
    arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    EXPECT_EQ(hl.count, 4);
    EXPECT_EQ(hl.records[0].sap, SAP_CRITICAL_HIT);
    EXPECT_EQ(hl.records[0].recipient, 1);
    EXPECT_EQ(hl.records[1].sap, SAP_HIT);
    EXPECT_EQ(hl.records[1].recipient, 1);
    EXPECT_EQ(hl.records[2].sap, SAP_CRITTER_HITS);
    EXPECT_EQ(hl.records[2].recipient, 1);
    EXPECT_EQ(hl.records[3].sap, SAP_TAKING_DAMAGE);
    EXPECT_EQ(hl.records[3].recipient, 2);
}

/* ========================================================================= */
/* T-CB-5: Damage pipeline & resistance                                      */
/* ========================================================================= */
static void test_t_cb_5(void)
{
    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.crit_multiplier = 2;
    arc_combat_init(&c, &cfg, NULL);

    arc_combat_actor target = { 0 };
    target.id = 2;
    target.active = 1;
    target.hp = 50;
    target.max_hp = 50;
    target.dr[ARC_DMG_NORMAL] = 4;         /* DR = 4 */
    target.resist[ARC_DMG_NORMAL] = 25;    /* 25% resistance */
    arc_combat_add_actor(&c, &target);

    /* Base damage B = 10, mod M = 2, DR D = 4, Normal resistance R = 25%.
     * Raw = 10 + 2 - 4 = 8.
     * With 25% resistance: 8 * (100 - 25) / 100 = 6. */
    int32_t applied = 0;
    int rc = arc_combat_apply_damage(&c, 1, 2, ARC_DMG_NORMAL, 10, 2, 0, 0, &applied);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(applied, 6);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->hp, 44);

    /* Provisional ApplyUnresistableDamage policy: ignores DR and resistance */
    rc = arc_combat_apply_damage(&c, 1, 2, ARC_DMG_NORMAL, 10, 2, 0, 1, &applied);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(applied, 12); /* 10 + 2 = 12 */
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->hp, 32);

    /* Unknown damage type: bounded logged stop, never guess! */
    uint32_t before_stops = arc_combat_unknown_dmg_stops(&c);
    rc = arc_combat_apply_damage(&c, 1, 2, 99, 10, 0, 0, 0, &applied);
    EXPECT_EQ(rc, ARC_COMBAT_EUNKNOWN_DMG);
    EXPECT_EQ(arc_combat_unknown_dmg_stops(&c), before_stops + 1);
}

/* ========================================================================= */
/* T-CB-6: Fatigue -> unconsciousness, HP -> death                           */
/* ========================================================================= */
static void test_t_cb_6(void)
{
    hook_log hl;
    memset(&hl, 0, sizeof(hl));

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.on_hook = test_hook_fn;
    cfg.hook_user = &hl;
    arc_combat_init(&c, &cfg, NULL);

    arc_combat_actor a1 = { 0 };
    a1.id = 1; a1.active = 1; a1.speed = 10; a1.hp = 20; a1.max_hp = 20;
    a1.fatigue = 10; a1.max_fatigue = 10;
    arc_combat_add_actor(&c, &a1);

    arc_combat_actor a2 = { 0 };
    a2.id = 2; a2.active = 1; a2.speed = 8; a2.hp = 20; a2.max_hp = 20;
    a2.fatigue = 10; a2.max_fatigue = 10;
    arc_combat_add_actor(&c, &a2);

    arc_combat_tb_start(&c);

    /* 1. Drive fatigue to 0 via fatigue damage */
    int32_t applied = 0;
    arc_combat_apply_damage(&c, 2, 1, ARC_DMG_FATIGUE, 15, 0, 0, 0, &applied);
    arc_combat_actor *act1 = arc_combat_get_actor(&c, 1);
    EXPECT_EQ(act1->fatigue, 0);
    EXPECT_EQ(act1->unconscious, 1);
    EXPECT_EQ(act1->dead, 0);

    /* Unconscious actor leaves TB turn order -> current turn is a2 */
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1);
    EXPECT_EQ(arc_combat_current_actor(&c), 2);
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_AI, 2);
    /* Wraps back to a2 because a1 is unconscious! */
    EXPECT_EQ(arc_combat_current_actor(&c), 2);

    /* Recover fatigue above 0 -> wakes up */
    arc_combat_heal_fatigue(&c, 1, 5);
    EXPECT_EQ(act1->fatigue, 5);
    EXPECT_EQ(act1->unconscious, 0);

    /* 2. Drive HP <= 0 on a normal actor -> dies, SAP_DYING (12) fires */
    hl.count = 0;
    arc_combat_apply_damage(&c, 1, 2, ARC_DMG_NORMAL, 25, 0, 0, 0, &applied);
    arc_combat_actor *act2 = arc_combat_get_actor(&c, 2);
    EXPECT_EQ(act2->hp, 0);
    EXPECT_EQ(act2->dead, 1);
    EXPECT(arc_combat_is_dead(&c, 2));
    EXPECT_EQ(hl.count, 2); /* TakingDamage (23) then Dying (12) */
    EXPECT_EQ(hl.records[1].sap, SAP_DYING);
    EXPECT_EQ(hl.records[1].recipient, 2);

    /* 3. Invulnerable actor: HP <= 0 clamps at 1, does not die */
    arc_combat_toggle_invulnerability(&c, 1);
    EXPECT(arc_combat_is_invulnerable(&c, 1));
    hl.count = 0;
    arc_combat_apply_damage(&c, 2, 1, ARC_DMG_NORMAL, 50, 0, 0, 0, &applied);
    EXPECT_EQ(act1->hp, 1);
    EXPECT_EQ(act1->dead, 0);
    EXPECT(!arc_combat_is_dead(&c, 1));
}

/* ========================================================================= */
/* T-CB-7: Synthetic timed-effect policy                                      */
/* ========================================================================= */
static void test_t_cb_7(void)
{
    arc_timeevent te_buf[32];
    arc_timeevent_queue q;
    arc_timeevent_queue_init_buf(&q, te_buf, 32);

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.tb_ms_per_ap = 100;
    cfg.tb_end_turn_ms = 100;
    cfg.cost_attack = 3; /* 3 AP * 100 ms = 300 ms increment */
    arc_combat_init(&c, &cfg, &q);

    arc_combat_actor a1 = { 0 };
    a1.id = 1; a1.active = 1; a1.speed = 10; a1.ap = 10; a1.max_ap = 10;
    a1.hp = 50; a1.max_hp = 50; a1.fatigue = 20; a1.max_fatigue = 20;
    arc_combat_add_actor(&c, &a1);

    arc_combat_actor a2 = { 0 };
    a2.id = 2; a2.active = 1; a2.hp = 50; a2.max_hp = 50;
    arc_combat_add_actor(&c, &a2);

    arc_combat_tb_start(&c);
    arc_combat_whos_turn_set(&c, 1);

    /* Add buff (+10 to-hit) expiring at 250 ms */
    uint32_t buff_id = 0;
    arc_combat_add_effect(&c, 1, ARC_COMBAT_EFFECT_BUFF_TOHIT, 10, 0, 0, 250, &buff_id);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->to_hit_mod, 10);

    /* 3-AP action reaches 300 ms -> expiry at 250 ms fires during action's drain */
    arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    EXPECT_EQ(arc_combat_sim_time(&c), 300);
    /* Buff expired: modifier reverted cleanly */
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->to_hit_mod, 0);

    /* Add an effect due at 350 ms */
    uint32_t poison_id = 0;
    arc_combat_add_effect(&c, 1, ARC_COMBAT_EFFECT_POISON, 5, ARC_DMG_POISON, 50, 50, &poison_id);

    /* End turn: advances clock by 100 ms to 400 ms -> effect due at 350 ms fires */
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1);
    EXPECT_EQ(arc_combat_sim_time(&c), 400);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->hp, 45); /* 50 - 5 = 45 */

    /* Refused actions advance 0 time and fire no events */
    uint64_t t_before = arc_combat_sim_time(&c);
    int rc = arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0); /* Wrong turn / not enough AP */
    EXPECT(rc != ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_sim_time(&c), t_before);
}

/* ========================================================================= */
/* T-CB-8: Exact §18 worked TB exchange                                      */
/* ========================================================================= */
static void test_t_cb_8(void)
{
    /* §18 worked exchange setup:
     * PC (id 1, P1, AP 5, HP 20, fat 10, DR 0)
     * Thug (id 2, AI, AP 4, HP 20, fat 10, DR 2)
     * Roll tape: [50, 0]
     */
    static const uint32_t rolls[2] = { 50, 0 };
    arc_combat_roll_tape tape = arc_combat_roll_tape_create(rolls, 2);

    hook_log hl;
    memset(&hl, 0, sizeof(hl));

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.roll_fn = scripted_roll_draw;
    cfg.rng_user = &tape;
    cfg.on_hook = test_hook_fn;
    cfg.hook_user = &hl;
    cfg.cost_move = 1;
    cfg.cost_attack = 3;
    cfg.tb_ms_per_ap = 100;
    cfg.tb_end_turn_ms = 100;
    cfg.tb_round_wrap_ms = 0;
    arc_combat_init(&c, &cfg, NULL);

    arc_combat_actor pc = { 0 };
    pc.id = 1;
    snprintf(pc.name, sizeof(pc.name), "PC");
    pc.controller = ARC_COMBAT_CTRL_P1;
    pc.active = 1;
    pc.speed = 5;
    pc.ap_refill_override = 5;
    pc.ap = 5;
    pc.max_ap = 5;
    pc.hp = 20;
    pc.max_hp = 20;
    pc.fatigue = 10;
    pc.max_fatigue = 10;
    pc.base_damage = 4;
    pc.dmg_mod = 2;
    pc.dr[ARC_DMG_NORMAL] = 0;
    arc_combat_add_actor(&c, &pc);

    arc_combat_actor thug = { 0 };
    thug.id = 2;
    snprintf(thug.name, sizeof(thug.name), "Thug");
    thug.controller = ARC_COMBAT_CTRL_AI;
    thug.active = 1;
    thug.speed = 4;
    thug.ap_refill_override = 4;
    thug.ap = 4;
    thug.max_ap = 4;
    thug.hp = 20;
    thug.max_hp = 20;
    thug.fatigue = 10;
    thug.max_fatigue = 10;
    thug.base_damage = 4;
    thug.dmg_mod = 2;
    thug.dr[ARC_DMG_NORMAL] = 2;
    arc_combat_add_actor(&c, &thug);

    arc_combat_tb_start(&c);

    /* 1. PC move */
    int rc = arc_combat_move(&c, ARC_COMBAT_CTRL_P1, 1, 1, 0);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 4);
    EXPECT_EQ(arc_combat_sim_time(&c), 100);

    /* 2. PC attack Thug (roll 50 -> hit for 4 damage -> Thug HP 16) */
    rc = arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 1);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->hp, 16);
    EXPECT_EQ(arc_combat_sim_time(&c), 400);

    /* 3. PC end turn -> clock 500, owner Thug AP=4 */
    rc = arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_current_actor(&c), 2);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->ap, 4);
    EXPECT_EQ(arc_combat_sim_time(&c), 500);

    /* 4. Thug attack PC (roll 0 -> crit-miss, weapon drop) */
    rc = arc_combat_attack(&c, ARC_COMBAT_CTRL_AI, 2, 1, 0);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->ap, 1);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->weapon_dropped, 1);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->hp, 20);
    EXPECT_EQ(arc_combat_sim_time(&c), 800);

    /* 5. Thug end turn -> clock 900, round 2, owner PC AP=5 */
    rc = arc_combat_end_turn(&c, ARC_COMBAT_CTRL_AI, 2);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_current_round(&c), 2);
    EXPECT_EQ(arc_combat_current_actor(&c), 1);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 5);
    EXPECT_EQ(arc_combat_sim_time(&c), 900);

    /* Final state verification */
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->hp, 20);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->hp, 16);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->fatigue, 10);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->fatigue, 10);
    EXPECT_EQ(arc_combat_get_actor(&c, 2)->weapon_dropped, 1);
    EXPECT_EQ(tape.cursor, 2); /* Roll tape exhausted */

    /* Assert byte-for-byte §18 trace string */
    static const char expected_trace[] =
        "owner(PC, AP=5, t=0)\n"
        "input: PC move\n"
        "  action(PC, move, AP=4); clock(100)\n"
        "input: PC attack Thug\n"
        "  action(PC, attack, AP=1, roll=50, hit)\n"
        "  hook(Hit, PC); hook(CritterHits, PC); hook(TakingDamage, Thug)\n"
        "  damage(Thug, HP=16); clock(400)\n"
        "input: PC end\n"
        "  end(PC, discard=1); clock(500); owner(Thug, AP=4, t=500)\n"
        "input: Thug attack PC\n"
        "  action(Thug, attack, AP=1, roll=0, crit-miss)\n"
        "  hook(CriticalMiss, Thug); drop(Thug); clock(800)\n"
        "input: Thug end\n"
        "  end(Thug, discard=1); clock(900); round(2); owner(PC, AP=5, t=900)\n";

    const char *actual_trace = arc_combat_get_trace(&c);
    if (strcmp(actual_trace, expected_trace) != 0) {
        printf("TRACE MISMATCH!\nACTUAL:\n%s\nEXPECTED:\n%s\n", actual_trace, expected_trace);
        EXPECT(false);
    }
}

/* ========================================================================= */
/* T-CB-9: RT <-> TB switch preserves state                                  */
/* ========================================================================= */
static void test_t_cb_9(void)
{
    arc_timeevent te_buf[32];
    arc_timeevent_queue q;
    arc_timeevent_queue_init_buf(&q, te_buf, 32);

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.default_mode = ARC_COMBAT_MODE_RT;
    arc_combat_init(&c, &cfg, &q);

    arc_combat_actor a1 = { 0 };
    a1.id = 1; a1.active = 1; a1.speed = 10; a1.ap = 7; a1.max_ap = 10;
    a1.hp = 45; a1.fatigue = 18;
    arc_combat_add_actor(&c, &a1);

    uint32_t eff_id = 0;
    arc_combat_add_effect(&c, 1, ARC_COMBAT_EFFECT_BUFF_TOHIT, 5, 0, 0, 1000, &eff_id);

    /* Queue has pending event */
    EXPECT_EQ(arc_timeevent_count(&q), 1);

    /* Switch to TB: AP, effect, queue preserved */
    arc_combat_set_mode(&c, ARC_COMBAT_MODE_TB);
    EXPECT_EQ(arc_combat_get_mode(&c), ARC_COMBAT_MODE_TB);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 7);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->to_hit_mod, 5);
    EXPECT_EQ(arc_timeevent_count(&q), 1);

    /* Switch back to RT */
    arc_combat_set_mode(&c, ARC_COMBAT_MODE_RT);
    EXPECT_EQ(arc_combat_get_mode(&c), ARC_COMBAT_MODE_RT);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 7);
    EXPECT_EQ(arc_combat_get_actor(&c, 1)->to_hit_mod, 5);
    EXPECT_EQ(arc_timeevent_count(&q), 1);
}

/* ========================================================================= */
/* T-CB-10: Co-op turn ownership & break                                     */
/* ========================================================================= */
static int test_leash_vis(void *user, uint32_t actor_id, int x, int y)
{
    (void)user; (void)actor_id;
    /* Only allow x <= 10 */
    return (x <= 10 && y <= 10);
}

static void test_t_cb_10(void)
{
    arc_coop_owned gate;
    arc_coop_owned_init(&gate, 1);

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.coop_gate = &gate;
    cfg.can_move_visible = test_leash_vis;
    arc_combat_init(&c, &cfg, NULL);

    /* P1 PC (id 1) */
    arc_combat_actor pc = { 0 };
    pc.id = 1; pc.controller = ARC_COMBAT_CTRL_P1; pc.active = 1;
    pc.speed = 10; pc.ap = 10; pc.max_ap = 10; pc.hp = 20; pc.fatigue = 10;
    arc_combat_add_actor(&c, &pc);

    /* P2 companion (id 2) */
    arc_combat_actor comp = { 0 };
    comp.id = 2; comp.controller = ARC_COMBAT_CTRL_P2; comp.active = 1;
    comp.speed = 8; comp.ap = 8; comp.max_ap = 8; comp.hp = 20; comp.fatigue = 10;
    comp.x = 5; comp.y = 5;
    arc_combat_add_actor(&c, &comp);

    arc_combat_tb_start(&c);

    /* Turn 1 is PC (P1). P2 tries to act -> ARC_COMBAT_EDENIED, counted, never queued */
    EXPECT_EQ(arc_combat_current_actor(&c), 1);
    uint32_t denied_before = arc_combat_p2_denied_count(&c);
    int rc = arc_combat_move(&c, ARC_COOP_OWNER_P2, 2, 1, 0);
    EXPECT_EQ(rc, ARC_COMBAT_EDENIED);
    EXPECT_EQ(arc_combat_p2_denied_count(&c), denied_before + 1);

    /* P2 tries to end PC's turn -> DENIED */
    rc = arc_combat_end_turn(&c, ARC_COOP_OWNER_P2, 1);
    EXPECT_EQ(rc, ARC_COMBAT_EDENIED);

    /* P1 ends PC's turn -> hands to companion (id 2) */
    rc = arc_combat_end_turn(&c, ARC_COOP_OWNER_P1, 1);
    EXPECT_EQ(rc, ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_current_actor(&c), 2);

    /* On companion's turn, P2 CAN act */
    rc = arc_combat_move(&c, ARC_COOP_OWNER_P2, 2, 1, 0);
    EXPECT_EQ(rc, ARC_COMBAT_OK);

    /* Leash test: companion moving past visibility bound (x > 10) is denied */
    comp.x = 10;
    arc_combat_actor *live_comp = arc_combat_get_actor(&c, 2);
    live_comp->x = 10;
    rc = arc_combat_move(&c, ARC_COOP_OWNER_P2, 2, 1, 0); /* 10 + 1 = 11 > 10 */
    EXPECT_EQ(rc, ARC_COMBAT_EDENIED);

    /* Shared break: either player can trigger */
    EXPECT(!arc_combat_is_broken(&c));
    arc_combat_set_break(&c, 1);
    EXPECT(arc_combat_is_broken(&c));
    arc_combat_set_break(&c, 0);
    EXPECT(!arc_combat_is_broken(&c));

    /* Mid-combat story surface blocks P2 story input */
    arc_coop_owned_open(&gate, ARC_COOP_CAT_DIALOGUE);
    arc_coop_owned_verdict v = arc_coop_owned_ask(&gate, ARC_COOP_OWNER_P2,
                                                  ARC_COOP_CAT_DIALOGUE,
                                                  ARC_COOP_VERB_CONFIRM,
                                                  ARC_COOP_OWNER_P1);
    EXPECT_EQ(v, ARC_COOP_OWN_DENY);
}

/* ========================================================================= */
/* T-CB-11: Determinism across runs/arches                                   */
/* ========================================================================= */
static void run_trace_scenario(char *out_buf, size_t out_sz)
{
    static const uint32_t rolls[2] = { 50, 0 };
    arc_combat_roll_tape tape = arc_combat_roll_tape_create(rolls, 2);

    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.roll_fn = scripted_roll_draw;
    cfg.rng_user = &tape;
    cfg.cost_move = 1;
    cfg.cost_attack = 3;
    cfg.tb_ms_per_ap = 100;
    cfg.tb_end_turn_ms = 100;
    cfg.tb_round_wrap_ms = 0;
    arc_combat_init(&c, &cfg, NULL);

    arc_combat_actor pc = { 0 };
    pc.id = 1; snprintf(pc.name, sizeof(pc.name), "PC");
    pc.controller = ARC_COMBAT_CTRL_P1; pc.active = 1; pc.speed = 5;
    pc.ap_refill_override = 5; pc.ap = 5; pc.max_ap = 5;
    pc.hp = 20; pc.max_hp = 20; pc.fatigue = 10; pc.max_fatigue = 10;
    pc.base_damage = 4; pc.dmg_mod = 2; pc.dr[ARC_DMG_NORMAL] = 0;
    arc_combat_add_actor(&c, &pc);

    arc_combat_actor thug = { 0 };
    thug.id = 2; snprintf(thug.name, sizeof(thug.name), "Thug");
    thug.controller = ARC_COMBAT_CTRL_AI; thug.active = 1; thug.speed = 4;
    thug.ap_refill_override = 4; thug.ap = 4; thug.max_ap = 4;
    thug.hp = 20; thug.max_hp = 20; thug.fatigue = 10; thug.max_fatigue = 10;
    thug.base_damage = 4; thug.dmg_mod = 2; thug.dr[ARC_DMG_NORMAL] = 2;
    arc_combat_add_actor(&c, &thug);

    arc_combat_tb_start(&c);
    arc_combat_move(&c, ARC_COMBAT_CTRL_P1, 1, 1, 0);
    arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0);
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1);
    arc_combat_attack(&c, ARC_COMBAT_CTRL_AI, 2, 1, 0);
    arc_combat_end_turn(&c, ARC_COMBAT_CTRL_AI, 2);

    snprintf(out_buf, out_sz, "%s", arc_combat_get_trace(&c));
}

static void test_t_cb_11(void)
{
    char trace1[4096];
    char trace2[4096];

    run_trace_scenario(trace1, sizeof(trace1));
    run_trace_scenario(trace2, sizeof(trace2));

    EXPECT_EQ(strcmp(trace1, trace2), 0);
}

/* ========================================================================= */
/* Regression tests from code-quality review findings (items 1..9)          */
/* ========================================================================= */
static void test_t_cb_review_regressions(void)
{
    /* Item 1: True stable sort in build_turn_order
     * Input registration order: A:20, B:10, C:20, D:30.
     * Expected order: [D, A, C, B]. */
    {
        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        arc_combat_init(&c, &cfg, NULL);

        arc_combat_actor a = { 0 }; a.id = 1; a.active = 1; a.speed = 20; a.hp = 10;
        arc_combat_actor b = { 0 }; b.id = 2; b.active = 1; b.speed = 10; b.hp = 10;
        arc_combat_actor c_act = { 0 }; c_act.id = 3; c_act.active = 1; c_act.speed = 20; c_act.hp = 10;
        arc_combat_actor d = { 0 }; d.id = 4; d.active = 1; d.speed = 30; d.hp = 10;

        arc_combat_add_actor(&c, &a);
        arc_combat_add_actor(&c, &b);
        arc_combat_add_actor(&c, &c_act);
        arc_combat_add_actor(&c, &d);

        arc_combat_tb_start(&c);
        EXPECT_EQ(c.turn_order_count, 4);
        EXPECT_EQ(c.turn_order[0], 4); /* D (30) */
        EXPECT_EQ(c.turn_order[1], 1); /* A (20, registered first) */
        EXPECT_EQ(c.turn_order[2], 3); /* C (20, registered after A) */
        EXPECT_EQ(c.turn_order[3], 2); /* B (10) */
    }

    /* Item 2(a): Mid-round death of higher-speed actor without skipping next actor
     * Actors: A:30, B:20, C:10.
     * Turn 1: A acts, ends turn. Current actor becomes B.
     * During B's turn: B attacks and kills A.
     * B ends turn: Next actor MUST be C! */
    {
        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        arc_combat_init(&c, &cfg, NULL);

        arc_combat_actor a = { 0 }; a.id = 1; a.active = 1; a.speed = 30; a.hp = 10; a.ap = 5;
        arc_combat_actor b = { 0 }; b.id = 2; b.active = 1; b.speed = 20; b.hp = 10; b.ap = 5;
        arc_combat_actor c_act = { 0 }; c_act.id = 3; c_act.active = 1; c_act.speed = 10; c_act.hp = 10; c_act.ap = 5;

        arc_combat_add_actor(&c, &a);
        arc_combat_add_actor(&c, &b);
        arc_combat_add_actor(&c, &c_act);

        arc_combat_tb_start(&c);
        EXPECT_EQ(arc_combat_current_actor(&c), 1);

        /* A ends turn -> B is next */
        arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1);
        EXPECT_EQ(arc_combat_current_actor(&c), 2);

        /* B kills A mid-round */
        int32_t applied = 0;
        arc_combat_apply_damage(&c, 2, 1, ARC_DMG_NORMAL, 100, 0, 0, 1, &applied);
        EXPECT(arc_combat_is_dead(&c, 1));

        /* B ends turn -> MUST NOT skip C! Next is C! */
        arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 2);
        EXPECT_EQ(arc_combat_current_actor(&c), 3);

        /* C ends turn -> Round wraps to 2, next is B (since A is dead) */
        arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 3);
        EXPECT_EQ(arc_combat_current_round(&c), 2);
        EXPECT_EQ(arc_combat_current_actor(&c), 2);
    }

    /* Item 2(b): Actor dying on end-of-turn poison tick without skipping next actor */
    {
        arc_timeevent te_buf[32];
        arc_timeevent_queue q;
        arc_timeevent_queue_init_buf(&q, te_buf, 32);

        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        cfg.tb_end_turn_ms = 100;
        arc_combat_init(&c, &cfg, &q);

        arc_combat_actor a = { 0 }; a.id = 1; a.active = 1; a.speed = 30; a.hp = 5; a.ap = 5;
        arc_combat_actor b = { 0 }; b.id = 2; b.active = 1; b.speed = 20; b.hp = 20; b.ap = 5;
        arc_combat_add_actor(&c, &a);
        arc_combat_add_actor(&c, &b);

        arc_combat_tb_start(&c);
        EXPECT_EQ(arc_combat_current_actor(&c), 1);

        /* Poison on A dealing 10 damage at t=100 (lethal to A) */
        uint32_t eff_id = 0;
        arc_combat_add_effect(&c, 1, ARC_COMBAT_EFFECT_POISON, 10, ARC_DMG_NORMAL, 100, 100, &eff_id);

        /* A ends turn at t=0 -> clock advances to 100 ms -> poison tick fires -> A dies! */
        arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1);
        EXPECT(arc_combat_is_dead(&c, 1));
        /* Next actor MUST be B! */
        EXPECT_EQ(arc_combat_current_actor(&c), 2);
    }

    /* Item 3: Uniform RT AP recharge for move, reload, stand, spell, item */
    {
        arc_timeevent te_buf[32];
        arc_timeevent_queue q;
        arc_timeevent_queue_init_buf(&q, te_buf, 32);

        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        cfg.default_mode = ARC_COMBAT_MODE_RT;
        cfg.rt_recharge_ms_per_ap = 50;
        arc_combat_init(&c, &cfg, &q);

        arc_combat_actor a = { 0 };
        a.id = 1; a.active = 1; a.ap = 10; a.max_ap = 10; a.hp = 50; a.fatigue = 50;
        arc_combat_add_actor(&c, &a);

        arc_combat_set_mode(&c, ARC_COMBAT_MODE_RT);

        /* Move costs 1 AP -> 9 AP */
        arc_combat_move(&c, ARC_COMBAT_CTRL_P1, 1, 1, 0);
        EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 9);
        EXPECT_EQ(arc_timeevent_count(&q), 1);

        /* Reload costs 2 AP -> 7 AP */
        arc_combat_reload(&c, ARC_COMBAT_CTRL_P1, 1);
        EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 7);
        EXPECT_EQ(arc_timeevent_count(&q), 2);

        /* Advance time by 150 ms (3 AP * 50 ms) -> both recharges fire -> AP back to 10 */
        arc_combat_rt_tick(&c, 150);
        EXPECT_EQ(arc_combat_get_actor(&c, 1)->ap, 10);
    }

    /* Item 4: Effect cancellation & dead check before re-enqueuing */
    {
        arc_timeevent te_buf[32];
        arc_timeevent_queue q;
        arc_timeevent_queue_init_buf(&q, te_buf, 32);

        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        arc_combat_init(&c, &cfg, &q);

        arc_combat_actor a = { 0 };
        a.id = 1; a.active = 1; a.hp = 10; a.fatigue = 10;
        arc_combat_add_actor(&c, &a);

        /* Poison dealing 10 HP damage every 50 ms (lethal on first tick) */
        uint32_t eff_id = 0;
        arc_combat_add_effect(&c, 1, ARC_COMBAT_EFFECT_POISON, 10, ARC_DMG_NORMAL, 50, 500, &eff_id);
        EXPECT_EQ(arc_timeevent_count(&q), 1);

        /* Fire at 50 ms -> a dies, effect must NOT re-enqueue */
        c.sim_time_ms = 50;
        arc_combat_drain_events(&c, 0);
        EXPECT(arc_combat_is_dead(&c, 1));
        EXPECT_EQ(arc_timeevent_count(&q), 0);

        /* Test removing effect clears it and cancels */
        arc_combat_actor b = { 0 };
        b.id = 2; b.active = 1; b.hp = 50;
        arc_combat_add_actor(&c, &b);
        uint32_t eff2 = 0;
        arc_combat_add_effect(&c, 2, ARC_COMBAT_EFFECT_BUFF_TOHIT, 5, 0, 0, 100, &eff2);
        EXPECT_EQ(arc_timeevent_count(&q), 1);
        arc_combat_remove_effect(&c, eff2);
        EXPECT_EQ(arc_timeevent_count(&q), 0);
    }

    /* Item 6: Name NUL termination */
    {
        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        arc_combat_init(&c, &cfg, NULL);

        arc_combat_actor a = { 0 };
        a.id = 1; a.active = 1;
        memset(a.name, 'A', sizeof(a.name)); /* no NUL */
        arc_combat_add_actor(&c, &a);

        arc_combat_actor *stored = arc_combat_get_actor(&c, 1);
        EXPECT(stored != NULL);
        EXPECT_EQ(stored->name[ARC_COMBAT_NAME_MAX - 1], '\0');
    }

    /* Item 7: arc_combat_end_turn in RT mode returns ARC_COMBAT_ESTATE */
    {
        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        cfg.default_mode = ARC_COMBAT_MODE_RT;
        arc_combat_init(&c, &cfg, NULL);

        arc_combat_actor a = { 0 }; a.id = 1; a.active = 1;
        arc_combat_add_actor(&c, &a);

        int rc = arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1);
        EXPECT_EQ(rc, ARC_COMBAT_ESTATE);
    }

    /* Item 8: calc_ap_pool clamped to >= 0 */
    {
        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        cfg.ap_base = -100;
        arc_combat_init(&c, &cfg, NULL);

        arc_combat_actor a = { 0 }; a.id = 1; a.active = 1; a.speed = -10;
        arc_combat_add_actor(&c, &a);

        arc_combat_tb_start(&c);
        arc_combat_actor *stored = arc_combat_get_actor(&c, 1);
        EXPECT(stored != NULL);
        EXPECT(stored->ap >= 0);
        EXPECT_EQ(stored->ap, 0);
    }

    /* Item 9: arc_combat_rt_tick monotonic clock guard */
    {
        arc_combat c;
        arc_combat_cfg cfg = arc_combat_default_cfg();
        cfg.default_mode = ARC_COMBAT_MODE_RT;
        arc_combat_init(&c, &cfg, NULL);

        arc_combat_rt_tick(&c, 100);
        int rc = arc_combat_rt_tick(&c, 50); /* Backwards */
        EXPECT_EQ(rc, ARC_COMBAT_EINVAL);
    }
}

/* ========================================================================= */
/* ARC-03 (audit #3): data-driven actors, kill XP, AP gate, real counters    */
/* ========================================================================= */
static void test_t_arc03_actor_from_desc_and_kill_xp(void)
{
    arc_combat_fighter_desc d;
    memset(&d, 0, sizeof d);
    d.controller = ARC_COMBAT_CTRL_AI;
    d.speed = 7;
    d.ap_refill = 4;
    d.max_hp = 24;              /* hp unset -> starts at max                 */
    d.base_damage = 6;
    d.dr_normal = 2;
    arc_combat_actor a;
    EXPECT_EQ(arc_combat_actor_from_desc(&a, 0x40000000u, "Thug", &d), ARC_COMBAT_OK);
    EXPECT_EQ(a.hp, 24);
    EXPECT_EQ(a.max_hp, 24);
    EXPECT_EQ(a.fatigue, 24);   /* fatigue defaults to the HP pool           */
    EXPECT_EQ(a.ap, 4);
    EXPECT_EQ(a.max_ap, 4);
    EXPECT_EQ(a.dr[ARC_DMG_NORMAL], 2);
    EXPECT_EQ(a.controller, ARC_COMBAT_CTRL_AI);
    EXPECT(a.dead == 0);
    /* hp above max is clamped into the pool */
    d.hp = 99;
    EXPECT_EQ(arc_combat_actor_from_desc(&a, 1u, "PC", &d), ARC_COMBAT_OK);
    EXPECT_EQ(a.hp, 24);
    /* invalid descriptors fail closed */
    d.max_hp = 0;
    EXPECT_EQ(arc_combat_actor_from_desc(&a, 1u, "x", &d), ARC_COMBAT_EINVAL);
    EXPECT_EQ(arc_combat_actor_from_desc(NULL, 1u, "x", &d), ARC_COMBAT_EINVAL);
    /* kill XP: rules-data bounty wins, else it scales with the real pool
     * (a 24 HP critter awards 360 — the old flat +350 is gone) */
    d.max_hp = 24;
    (void)arc_combat_actor_from_desc(&a, 1u, "PC", &d);
    a.xp_bounty = 512;
    EXPECT_EQ(arc_combat_kill_xp(&a), 512);
    a.xp_bounty = 0;
    EXPECT_EQ(arc_combat_kill_xp(&a), 360);
    a.max_hp = 1;
    EXPECT_EQ(arc_combat_kill_xp(&a), 25);    /* min clamp  */
    a.max_hp = 500;
    EXPECT_EQ(arc_combat_kill_xp(&a), 1200);  /* max clamp  */
    EXPECT_EQ(arc_combat_kill_xp(NULL), 0);
}

static void test_t_arc03_ap_gate_and_counter_reality(void)
{
    static const uint32_t rolls[4] = { 50, 50, 50, 50 }; /* plain hits */
    static arc_timeevent evs[16];
    arc_timeevent_queue tq;
    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.cost_attack = 4;
    arc_combat_roll_tape tape = arc_combat_roll_tape_create(rolls, 4);
    cfg.roll_fn = arc_combat_roll_tape_draw;
    cfg.rng_user = &tape;
    EXPECT_EQ(arc_timeevent_queue_init_buf(&tq, evs, 16), ARC_TIMEEVENT_OK);
    arc_combat_init(&c, &cfg, &tq);

    arc_combat_fighter_desc d;
    memset(&d, 0, sizeof d);
    d.controller = ARC_COMBAT_CTRL_P1;
    d.speed = 9;                /* PC holds the initiative                  */
    d.ap_refill = 3;            /* 3 AP < 4 AP attack cost                  */
    d.max_hp = 40;
    d.base_damage = 8;
    arc_combat_actor pc;
    EXPECT_EQ(arc_combat_actor_from_desc(&pc, 1u, "PC", &d), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&c, &pc), ARC_COMBAT_OK);
    memset(&d, 0, sizeof d);
    d.controller = ARC_COMBAT_CTRL_AI;
    d.speed = 5;
    d.ap_refill = 4;
    d.max_hp = 24;
    d.base_damage = 5;
    d.dr_normal = 1;
    arc_combat_actor thug;
    EXPECT_EQ(arc_combat_actor_from_desc(&thug, 0x40000000u, "Thug", &d), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&c, &thug), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_set_mode(&c, ARC_COMBAT_MODE_TB), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_tb_start(&c), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_current_actor(&c), 1u);

    /* AP lack prevents the attack: no roll, no damage, no AP spent */
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1u, 0x40000000u, 0),
              ARC_COMBAT_ENOAP);
    const arc_combat_actor *t1 = arc_combat_get_actor_const(&c, 0x40000000u);
    const arc_combat_actor *p1 = arc_combat_get_actor_const(&c, 1u);
    EXPECT_EQ(t1->hp, 24);
    EXPECT_EQ(p1->ap, 3);

    /* End turn -> thug's turn: the counter lands on the REAL PC pool
     * (5 base - 0 DR, plain hit => exactly 5) */
    EXPECT_EQ(arc_combat_end_turn(&c, ARC_COMBAT_CTRL_P1, 1u), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_current_actor(&c), 0x40000000u);
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_AI, 0x40000000u, 1u, 0),
              ARC_COMBAT_OK);
    EXPECT_EQ(p1->hp, 35);

    /* RT mode: AP is really spent, damage goes through DR, and the recharge
     * cadence restores the pool as sim time advances */
    arc_combat_actor *pcw = arc_combat_get_actor(&c, 1u);
    pcw->ap = 4;
    pcw->max_ap = 4;
    EXPECT_EQ(arc_combat_set_mode(&c, ARC_COMBAT_MODE_RT), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1u, 0x40000000u, 0),
              ARC_COMBAT_OK);
    EXPECT_EQ(pcw->ap, 0);
    EXPECT_EQ(arc_combat_get_actor(&c, 0x40000000u)->hp, 17); /* 8 - 1 DR */
    EXPECT_EQ(arc_combat_rt_tick(&c, 2000), ARC_COMBAT_OK);
    EXPECT_EQ(pcw->ap, 4);
}

static void test_t_arc03_remove_actor_recycles_arena(void)
{
    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    arc_combat_init(&c, &cfg, NULL);
    arc_combat_fighter_desc d;
    memset(&d, 0, sizeof d);
    d.controller = ARC_COMBAT_CTRL_AI;
    d.speed = 6;
    d.ap_refill = 4;
    d.max_hp = 20;
    arc_combat_actor mob;
    EXPECT_EQ(arc_combat_actor_from_desc(&mob, 0x40000005u, "Scout", &d), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&c, &mob), ARC_COMBAT_OK);
    d.controller = ARC_COMBAT_CTRL_P1;
    arc_combat_actor pc;
    EXPECT_EQ(arc_combat_actor_from_desc(&pc, 1u, "PC", &d), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&c, &pc), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_set_mode(&c, ARC_COMBAT_MODE_TB), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_tb_start(&c), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_current_actor(&c), 0x40000005u); /* same speed, first */
    /* Removal deactivates the actor and hands the turn to the survivor */
    EXPECT_EQ(arc_combat_remove_actor(&c, 0x40000005u), ARC_COMBAT_OK);
    EXPECT(arc_combat_get_actor(&c, 0x40000005u) == NULL);
    EXPECT_EQ(arc_combat_current_actor(&c), 1u);
    EXPECT_EQ(arc_combat_remove_actor(&c, 0x40000005u), ARC_COMBAT_EINVAL);
    /* The id can be re-registered after recycling (map change / travel) */
    d.controller = ARC_COMBAT_CTRL_AI;
    arc_combat_actor again;
    EXPECT_EQ(arc_combat_actor_from_desc(&again, 0x40000005u, "Scout", &d), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&c, &again), ARC_COMBAT_OK);
    EXPECT(arc_combat_get_actor(&c, 0x40000005u) != NULL);
}

static void test_t_arc08_attack_range(void)
{
    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.default_mode = ARC_COMBAT_MODE_RT;
    arc_combat_init(&c, &cfg, NULL);

    arc_combat_actor a;
    memset(&a, 0, sizeof(a));
    a.id = 1;
    a.controller = ARC_COMBAT_CTRL_P1;
    a.hp = a.max_hp = 50;
    a.fatigue = a.max_fatigue = 20;
    a.ap = a.max_ap = 12;
    a.base_damage = 8;
    a.x = 0;
    a.y = 0;
    a.attack_range = 1;
    EXPECT_EQ(arc_combat_add_actor(&c, &a), ARC_COMBAT_OK);

    arc_combat_actor t;
    memset(&t, 0, sizeof(t));
    t.id = 2;
    t.controller = ARC_COMBAT_CTRL_AI;
    t.hp = t.max_hp = 50;
    t.fatigue = t.max_fatigue = 20;
    t.x = 2;
    t.y = 0;
    EXPECT_EQ(arc_combat_add_actor(&c, &t), ARC_COMBAT_OK);

    arc_combat_actor *att = arc_combat_get_actor(&c, 1);
    arc_combat_actor *tgt = arc_combat_get_actor(&c, 2);
    EXPECT(att != NULL && tgt != NULL);

    /* Test 1: attack_range = 1 */
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_ERANGE);
    EXPECT_EQ(att->ap, 12);
    EXPECT_EQ(tgt->hp, 50);

    tgt->x = 1;
    tgt->y = 0;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);

    att->ap = 12;
    tgt->hp = 50;
    tgt->x = 1;
    tgt->y = 1;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);

    /* Test 2: attack_range = 15 */
    att->ap = 12;
    tgt->hp = 50;
    att->attack_range = 15;
    tgt->x = 16;
    tgt->y = 0;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_ERANGE);
    EXPECT_EQ(att->ap, 12);
    EXPECT_EQ(tgt->hp, 50);

    tgt->x = 15;
    tgt->y = 0;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
}

static void test_t_arc08_combat_parity(void)
{
    EXPECT(strcmp(arc_combat_strerror(ARC_COMBAT_ENOAMMO), "out of ammunition") == 0);

    static const uint32_t rolls[] = {
        35, /* 0: AC miss */
        35, /* 1: AC=0 hit */
        45, /* 2: ranged dist=1 hit */
        45, /* 3: ranged dist=10 penalty miss (45 - 27 = 18 <= 24) */
        15, /* 4: crit_miss_mod=12 -> crit_miss (15 <= 16) */
        60, /* 5: fatigue knockout hit */
        35, /* 6: HEAD penalty (-20 => 15 <= 24) miss */
        60, /* 7: HEAD (+50% dmg => 15) hit */
        96, /* 8: ARM crit (with to_hit_mod=15 => 96 crit) -> disarm */
        60, /* 9: LEG hit -> -2 AP & 2 fatigue */
        10, /* 10: crit miss durability 6 -> 1 */
        60, /* 11: hit DR>=5 durability 1 -> 0 (broken) */
        60  /* 12: broken weapon caps base dmg to 2 */
    };
    arc_combat_roll_tape tape = arc_combat_roll_tape_create(rolls, sizeof(rolls) / sizeof(rolls[0]));
    arc_combat c;
    arc_combat_cfg cfg = arc_combat_default_cfg();
    cfg.default_mode = ARC_COMBAT_MODE_RT;
    cfg.roll_fn = scripted_roll_draw;
    cfg.rng_user = &tape;
    EXPECT_EQ(arc_combat_init(&c, &cfg, NULL), ARC_COMBAT_OK);

    arc_combat_fighter_desc ad;
    memset(&ad, 0, sizeof(ad));
    ad.controller = ARC_COMBAT_CTRL_P1;
    ad.speed = 10;
    ad.ap_refill = 12;
    ad.hp = ad.max_hp = 100;
    ad.fatigue = ad.max_fatigue = 50;
    ad.base_damage = 10;
    ad.attack_range = 15;
    arc_combat_actor a;
    EXPECT_EQ(arc_combat_actor_from_desc(&a, 1, "PC", &ad), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&c, &a), ARC_COMBAT_OK);

    arc_combat_fighter_desc td;
    memset(&td, 0, sizeof(td));
    td.controller = ARC_COMBAT_CTRL_AI;
    td.speed = 8;
    td.ap_refill = 6;
    td.hp = td.max_hp = 200;
    td.fatigue = td.max_fatigue = 20;
    td.armor_class = 15;
    arc_combat_actor t;
    EXPECT_EQ(arc_combat_actor_from_desc(&t, 2, "Dummy", &td), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&c, &t), ARC_COMBAT_OK);

    arc_combat_actor *att = arc_combat_get_actor(&c, 1);
    arc_combat_actor *tgt = arc_combat_get_actor(&c, 2);
    EXPECT(att != NULL && tgt != NULL);
    tgt->x = 1; tgt->y = 0;

    /* 0 & 1: AC reduction */
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->hp, 200);
    tgt->armor_class = 0;
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->hp, 190);

    /* 2 & 3: ranged penalty per tile */
    att->range_penalty_per_tile = 3;
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->hp, 180);
    tgt->x = 10;
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->hp, 180);

    /* 4: crit_miss_mod */
    tgt->x = 1;
    att->range_penalty_per_tile = 0;
    att->crit_miss_mod = 12;
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(att->weapon_dropped, 1);
    att->weapon_dropped = 0;
    att->crit_miss_mod = 0;

    /* 5: fatigue knockout */
    tgt->fatigue = 10;
    att->fatigue_damage = 12;
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->fatigue, 0);
    EXPECT_EQ(tgt->unconscious, 1);
    att->fatigue_damage = 0;
    tgt->unconscious = 0;
    tgt->fatigue = 20;

    /* 6 & 7: called shot HEAD */
    att->called_shot = ARC_COMBAT_SHOT_HEAD;
    att->ap = 12;
    int32_t pre_hp = tgt->hp;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->hp, pre_hp);
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->hp, pre_hp - 15);

    /* 8: called shot ARM crit disarm */
    att->called_shot = ARC_COMBAT_SHOT_ARM;
    att->to_hit_mod = 15;
    att->ap = 12;
    tgt->weapon_dropped = 0;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->weapon_dropped, 1);
    att->to_hit_mod = 0;

    /* 9: called shot LEG (-2 AP & 2 fatigue) */
    att->called_shot = ARC_COMBAT_SHOT_LEG;
    att->ap = 12;
    tgt->ap = 6;
    tgt->fatigue = 20;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->ap, 4);
    EXPECT_EQ(tgt->fatigue, 18);
    att->called_shot = ARC_COMBAT_SHOT_TORSO;

    /* 10, 11, 12: weapon durability & broken cap */
    att->weapon_max_hp = 6;
    att->weapon_hp = 6;
    att->crit_miss_mod = 10;
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(att->weapon_hp, 1);
    att->crit_miss_mod = 0;
    tgt->dr[ARC_DMG_NORMAL] = 5;
    att->ap = 12;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(att->weapon_hp, 0);
    tgt->dr[ARC_DMG_NORMAL] = 0;
    att->ap = 12;
    pre_hp = tgt->hp;
    EXPECT_EQ(arc_combat_attack(&c, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(tgt->hp, pre_hp - 2);
    {
        arc_combat_fighter_desc bdesc;
        memset(&bdesc, 0, sizeof(bdesc));
        bdesc.controller = ARC_COMBAT_CTRL_P1;
        bdesc.speed = 8;
        bdesc.ap_refill = 5;
        bdesc.hp = bdesc.max_hp = 20;
        bdesc.weapon_max_hp = 10;
        bdesc.weapon_hp = 0;
        arc_combat_actor broken_a;
        EXPECT_EQ(arc_combat_actor_from_desc(&broken_a, 99, "Broken", &bdesc), ARC_COMBAT_OK);
        EXPECT_EQ(broken_a.weapon_hp, 0);
        bdesc.weapon_hp = -1;
        EXPECT_EQ(arc_combat_actor_from_desc(&broken_a, 99, "Unset", &bdesc), ARC_COMBAT_OK);
        EXPECT_EQ(broken_a.weapon_hp, 10);
    }
    {
        arc_combat_fighter_desc edesc;
        memset(&edesc, 0, sizeof(edesc));
        edesc.controller = ARC_COMBAT_CTRL_P1;
        edesc.speed = 10;
        edesc.ap_refill = 12;
        edesc.hp = edesc.max_hp = 100;
        edesc.fatigue = edesc.max_fatigue = 50;
        edesc.base_damage = 10;
        edesc.attack_range = 15;
        edesc.dr_fire = 12;
        edesc.dr_electrical = 15;
        edesc.dr_poison = 20;
        edesc.dr_fatigue = 8;
        edesc.backstab_bonus_pct = 50;

        arc_combat_actor eactor;
        EXPECT_EQ(arc_combat_actor_from_desc(&eactor, 1, "Backstab", &edesc), ARC_COMBAT_OK);
        EXPECT_EQ(eactor.dr[ARC_DMG_FIRE], 12);
        EXPECT_EQ(eactor.dr[ARC_DMG_ELECTRICAL], 15);
        EXPECT_EQ(eactor.dr[ARC_DMG_POISON], 20);
        EXPECT_EQ(eactor.dr[ARC_DMG_FATIGUE], 8);
        EXPECT_EQ(eactor.backstab_bonus_pct, 50);

        static const uint32_t bs_rolls[] = { 60 };
        arc_combat_roll_tape bs_tape = arc_combat_roll_tape_create(bs_rolls, 1);
        arc_combat cb;
        arc_combat_cfg bs_cfg = arc_combat_default_cfg();
        bs_cfg.default_mode = ARC_COMBAT_MODE_RT;
        bs_cfg.roll_fn = scripted_roll_draw;
        bs_cfg.rng_user = &bs_tape;
        EXPECT_EQ(arc_combat_init(&cb, &bs_cfg, NULL), ARC_COMBAT_OK);
        EXPECT_EQ(arc_combat_add_actor(&cb, &eactor), ARC_COMBAT_OK);

        arc_combat_fighter_desc tdesc;
        memset(&tdesc, 0, sizeof(tdesc));
        tdesc.controller = ARC_COMBAT_CTRL_AI;
        tdesc.speed = 8;
        tdesc.ap_refill = 6;
        tdesc.hp = tdesc.max_hp = 100;
        tdesc.fatigue = tdesc.max_fatigue = 20;
        tdesc.armor_class = 0;
        arc_combat_actor tactor;
        EXPECT_EQ(arc_combat_actor_from_desc(&tactor, 2, "Target", &tdesc), ARC_COMBAT_OK);
        tactor.x = 1;
        tactor.y = 0;
        EXPECT_EQ(arc_combat_add_actor(&cb, &tactor), ARC_COMBAT_OK);

        EXPECT_EQ(arc_combat_attack(&cb, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
        const arc_combat_actor *cb_tgt = arc_combat_get_actor_const(&cb, 2);
        EXPECT(cb_tgt != NULL);
        EXPECT_EQ(cb_tgt->hp, 85);
    }
}

static void test_arcanum_strength(void)
{
    static const int32_t expected[] = {
        -4, -4, -3, -3, -2, -2, -1, -1, 0, 0,
         1,  1,  2,  3,  4,  5,  6,  8, 10, 14, 18, 22
    };
    EXPECT_EQ(arc_combat_arcanum_str_dmg_bonus(INT32_MIN), -4);
    int32_t previous = arc_combat_arcanum_str_dmg_bonus(0);
    EXPECT_EQ(previous, -4);
    for (size_t i = 0; i < sizeof expected / sizeof expected[0]; i++) {
        int32_t bonus = arc_combat_arcanum_str_dmg_bonus((int32_t)i + 1);
        EXPECT_EQ(bonus, expected[i]);
        EXPECT(bonus >= previous);
        previous = bonus;
    }

    const int32_t last_unsaturated = 20 + (INT32_MAX - 14) / 4;
    EXPECT_EQ(arc_combat_arcanum_str_dmg_bonus(last_unsaturated), INT32_MAX - 1);
    EXPECT_EQ(arc_combat_arcanum_str_dmg_bonus(last_unsaturated + 1), INT32_MAX);
    EXPECT_EQ(arc_combat_arcanum_str_dmg_bonus(INT32_MAX), INT32_MAX);
}

static void test_arcanum_speed(void)
{
    EXPECT_EQ(arc_combat_arcanum_dx_speed(INT32_MIN), 1);
    int32_t previous = arc_combat_arcanum_dx_speed(0);
    EXPECT_EQ(previous, 1);
    for (int32_t dx = 1; dx < 20; dx++) {
        int32_t speed = arc_combat_arcanum_dx_speed(dx);
        EXPECT_EQ(speed, dx);
        EXPECT(speed >= previous);
        previous = speed;
    }

    static const int32_t expected[] = {25, 26, 27, 28, 29, 30, 30};
    EXPECT_EQ(ARC_COMBAT_ARCANUM_SPEED_CAP, 30);
    for (size_t i = 0; i < sizeof expected / sizeof expected[0]; i++) {
        int32_t speed = arc_combat_arcanum_dx_speed((int32_t)i + 20);
        EXPECT_EQ(speed, expected[i]);
        EXPECT(speed >= previous);
        previous = speed;
    }
    EXPECT_EQ(arc_combat_arcanum_dx_speed(INT32_MAX), 30);
}

static void test_arcanum_mitigation(void)
{
    EXPECT_EQ(arc_combat_arcanum_mitigate(INT32_MIN, INT32_MIN, INT32_MIN), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(0, -1, 0), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(1, 0, 0), 1);
    EXPECT_EQ(arc_combat_arcanum_mitigate(1, 0, 1), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(19, 3, 50), 6);
    EXPECT_EQ(arc_combat_arcanum_mitigate(19, 8, 50), 1);
    EXPECT_EQ(arc_combat_arcanum_mitigate(19, 9, 50), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(19, 10, 50), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(100, 0, -1), 100);
    EXPECT_EQ(arc_combat_arcanum_mitigate(100, 0, 99), 1);
    EXPECT_EQ(arc_combat_arcanum_mitigate(100, 0, 100), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(100, 0, 101), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(INT32_MAX, INT32_MIN, INT32_MIN), INT32_MAX);
    EXPECT_EQ(arc_combat_arcanum_mitigate(INT32_MAX, 0, 50), INT32_MAX / 2);
    EXPECT_EQ(arc_combat_arcanum_mitigate(INT32_MAX, INT32_MAX, 0), 0);
    EXPECT_EQ(arc_combat_arcanum_mitigate(INT32_MAX, 0, INT32_MAX), 0);
    for (int32_t value = 0; value < 100; value++) {
        EXPECT(arc_combat_arcanum_mitigate(100, 0, value + 1) <=
               arc_combat_arcanum_mitigate(100, 0, value));
        EXPECT(arc_combat_arcanum_mitigate(100, value + 1, 0) <=
               arc_combat_arcanum_mitigate(100, value, 0));
        EXPECT(arc_combat_arcanum_mitigate(value + 1, 1, 20) >=
               arc_combat_arcanum_mitigate(value, 1, 20));
    }
}

int main(void)
{
    printf("Starting combat test suite (T-CB-1..T-CB-11 + ARC-03)...\n");

    test_t_cb_1();
    test_t_cb_2();
    test_t_cb_3();
    test_t_cb_4();
    test_t_cb_5();
    test_t_cb_6();
    test_t_cb_7();
    test_t_cb_8();
    test_t_cb_9();
    test_t_cb_10();
    test_t_cb_11();
    test_t_arc03_actor_from_desc_and_kill_xp();
    test_t_arc03_ap_gate_and_counter_reality();
    test_t_arc03_remove_actor_recycles_arena();
    test_t_cb_review_regressions();
    test_t_arc08_attack_range();
    test_t_arc08_combat_parity();
    test_arcanum_strength();
    test_arcanum_speed();
    test_arcanum_mitigation();

    if (fails == 0) {
        printf("All combat tests passed (11/11 + review regressions).\n");
        return 0;
    } else {
        printf("Combat tests failed: %d failures.\n", fails);
        return 1;
    }
}
