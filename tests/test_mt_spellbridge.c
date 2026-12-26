/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-09 (audit #4 part 1): data-driven spell effects on ARC-03 combat
 * actors — synthetic acceptance tests, one per spell category.
 *
 * Clean-room: all spell rows / effect tables below are synthetic values
 * invented for this suite (no game data, no .mes rows).
 *
 * Categories:
 * - damage:  typed damage lands on a hostile, fatigue is really debited,
 *            rank scaling applies, friendly fire is refused (no cost).
 * - heal:    HP heal lands on a wounded friendly, caps at max, heals on a
 *            hostile are refused.
 * - buff:    timed BUFF_TOHIT effect is attached with scaled magnitude and
 *            expires through the shared TimeEvent queue.
 * - summon:  a new party-side actor registers (hp/dmg from data, xp 0);
 *            a full arena refuses BEFORE any fatigue is spent.
 * - maintain: held spells toggle off on re-cast, drain fatigue per tick,
 *            auto-drop on an unpayable drain, and break on damage.
 * - targets: SELF mis-target is rejected; AREA expands over the caller
 *            list enforcing side polarity; ENOFATIGUE blocks for free;
 *            FLOOR_COLLAPSE knocks the caster out mid-cast.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "game/combat.h"
#include "game/magictech.h"
#include "core/timeevent.h"

static int fails = 0;
#define EXPECT(cond) do { \
    if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } \
} while (0)

#define EXPECT_EQ(a, b) do { \
    if ((int64_t)(a) != (int64_t)(b)) { \
        printf("FAIL %s:%d: got %lld, expected %lld (%s == %s)\n", \
               __FILE__, __LINE__, (long long)(a), (long long)(b), #a, #b); fails++; } \
} while (0)

/* --- fixture -------------------------------------------------------------- */

typedef struct {
    arc_combat         c;
    arc_mt_state       mt;
    arc_timeevent      te_buf[64];
    arc_timeevent_queue q;
} bridge_fx;

static void bridge_init(bridge_fx *f, int floor_policy)
{
    memset(f, 0, sizeof *f);
    arc_combat_cfg cfg = arc_combat_default_cfg();
    arc_timeevent_queue_init_buf(&f->q, f->te_buf, 64);
    EXPECT_EQ(arc_combat_init(&f->c, &cfg, &f->q), ARC_COMBAT_OK);
    arc_mt_state_init(&f->mt, floor_policy, 42u);
}

static void add_fighter(bridge_fx *f, uint32_t id, const char *name, int ctrl,
                        int hp, int ft)
{
    arc_combat_fighter_desc d;
    memset(&d, 0, sizeof d);
    d.controller = ctrl;
    d.speed = 8;
    d.ap_refill = 5;
    d.max_hp = hp;
    d.hp = hp;
    d.fatigue = ft;
    d.max_fatigue = ft;
    d.base_damage = 3;
    arc_combat_actor a;
    EXPECT_EQ(arc_combat_actor_from_desc(&a, id, name, &d), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_add_actor(&f->c, &a), ARC_COMBAT_OK);
    /* explicit pools (desc treats 0 as unset for fatigue) */
    arc_combat_actor *reg = arc_combat_get_actor(&f->c, id);
    if (reg) { reg->fatigue = ft; reg->max_fatigue = ft; }
}

/* synthetic spell rows (clean-room values) */
static arc_mt_spell sp_damage   = { .spell_index = 21, .fatigue_cost = 8,
    .target_kind = ARC_MT_TARGET_SINGLE, .range = 15,
    .duration_kind = ARC_MT_DUR_INSTANTANEOUS, .resist_kind = ARC_MT_RESIST_NONE,
    .effect_id = 204 };
static arc_mt_spell sp_heal     = { .spell_index = 22, .fatigue_cost = 5,
    .target_kind = ARC_MT_TARGET_SINGLE, .range = 10,
    .duration_kind = ARC_MT_DUR_INSTANTANEOUS, .resist_kind = ARC_MT_RESIST_NONE,
    .effect_id = 202 };
static arc_mt_spell sp_buff     = { .spell_index = 23, .fatigue_cost = 5,
    .target_kind = ARC_MT_TARGET_SELF, .range = 10,
    .duration_kind = ARC_MT_DUR_TIMED, .duration = 60000,
    .resist_kind = ARC_MT_RESIST_NONE, .effect_id = 203 };
static arc_mt_spell sp_summon   = { .spell_index = 24, .fatigue_cost = 15,
    .target_kind = ARC_MT_TARGET_SELF, .range = 10,
    .duration_kind = ARC_MT_DUR_PERMANENT, .resist_kind = ARC_MT_RESIST_NONE,
    .effect_id = 205 };
static arc_mt_spell sp_maintain = { .spell_index = 25, .fatigue_cost = 4,
    .maintain_cost = 2, .target_kind = ARC_MT_TARGET_SINGLE, .range = 10,
    .duration_kind = ARC_MT_DUR_MAINTAINED, .resist_kind = ARC_MT_RESIST_NONE,
    .effect_id = 206 };
static arc_mt_spell sp_area     = { .spell_index = 26, .fatigue_cost = 10,
    .target_kind = ARC_MT_TARGET_AREA, .range = 6,
    .duration_kind = ARC_MT_DUR_INSTANTANEOUS, .resist_kind = ARC_MT_RESIST_NONE,
    .effect_id = 204 };
static arc_mt_spell sp_maint_buff = { .spell_index = 29, .fatigue_cost = 4,
    .maintain_cost = 1, .target_kind = ARC_MT_TARGET_SELF, .range = 10,
    .duration_kind = ARC_MT_DUR_MAINTAINED, .resist_kind = ARC_MT_RESIST_NONE,
    .effect_id = 207 };

static const arc_mt_spell_fx k_fx[] = {
    { 202, ARC_MT_FX_HEAL_HP, 15, 3, 0,                    0, 0,      0, 0 },
    { 203, ARC_MT_FX_BUFF,     4, 1, 0,                    1, 60000u, 0, 0 },
    { 204, ARC_MT_FX_DAMAGE,  18, 4, ARC_DMG_ELECTRICAL,   0, 0,      0, 0 },
    { 205, ARC_MT_FX_SUMMON,  20, 4, 0,                    0, 0,     24, 4 },
    { 206, ARC_MT_FX_DAMAGE,   3, 1, ARC_DMG_FIRE,         0, 0,      0, 0 },
    { 207, ARC_MT_FX_BUFF,     3, 1, 0,                    1, 0,      0, 0 },
};

/* --- 1. damage category ---------------------------------------------------- */
static void test_damage(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 2, "Virgil", ARC_COMBAT_CTRL_P2, 30, 20);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);

    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_damage,
                                         k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    const arc_combat_actor *thug = arc_combat_get_actor_const(&f.c, 3);
    const arc_combat_actor *pc = arc_combat_get_actor_const(&f.c, 1);
    EXPECT_EQ(thug->hp, 26 - 18);            /* real damage, DR 0         */
    EXPECT_EQ(pc->fatigue, 30 - 8);          /* real fatigue debit        */

    /* rank scaling: rank 3 adds per_rank * 2 = 8 -> lethal on the wounded */
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 3, &sp_damage,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(thug->hp <= 0);
    EXPECT_EQ(pc->fatigue, 30 - 16);

    /* friendly fire is refused and never costs fatigue */
    add_fighter(&f, 4, "Thug2", ARC_COMBAT_CTRL_AI, 26, 10);
    int32_t ft_before = pc->fatigue;
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 2, 1, &sp_damage,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_EDENIED);
    EXPECT_EQ(pc->fatigue, ft_before);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 2)->hp, 30);
}

/* --- 2. heal category ------------------------------------------------------- */
static void test_heal(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 2, "Virgil", ARC_COMBAT_CTRL_P2, 30, 20);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);

    arc_combat_actor *virgil = arc_combat_get_actor(&f.c, 2);
    virgil->hp = 5; /* wounded */

    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 2, 1, &sp_heal,
                                         k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(virgil->hp, 5 + 15);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 5);

    /* caps at max_hp */
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 2, 1, &sp_heal,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(virgil->hp, 30);

    /* healing a hostile is refused without cost */
    int32_t ft_before = arc_combat_get_actor_const(&f.c, 1)->fatigue;
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_heal,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_EDENIED);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, ft_before);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 3)->hp, 26);
}

/* --- 3. buff category ------------------------------------------------------- */
static void test_buff(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);

    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 0, 3, &sp_buff,
                                         k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    const arc_combat_actor *pc = arc_combat_get_actor_const(&f.c, 1);
    EXPECT_EQ(pc->fatigue, 30 - 5);

    int found = 0;
    for (int i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (pc->effects[i].active) {
            EXPECT_EQ(pc->effects[i].type, ARC_COMBAT_EFFECT_BUFF_TOHIT);
            EXPECT_EQ(pc->effects[i].val, 4 + 1 * 2); /* rank 3 scaling */
            found = 1;
        }
    }
    EXPECT(found);

    /* expiry via the shared TimeEvent queue (60 s effect) */
    EXPECT_EQ(arc_combat_rt_tick(&f.c, 61000u), ARC_COMBAT_OK);
    int still = 0;
    for (int i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (pc->effects[i].active) still = 1;
    }
    EXPECT(!still);
}

/* --- 4. summon category ----------------------------------------------------- */
static void test_summon(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    /* gate r9: the summon appears at the caster's position (SELF anchor) */
    arc_combat_get_actor(&f.c, 1)->x = 7;
    arc_combat_get_actor(&f.c, 1)->y = 9;

    uint32_t count0 = arc_combat_actor_count(&f.c);
    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 0, 1, &sp_summon,
                                         k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_actor_count(&f.c), count0 + 1);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 15);

    const arc_combat_actor *sum = NULL;
    for (uint32_t i = 0; i < arc_combat_actor_count(&f.c); i++) {
        const arc_combat_actor *a = &f.c.actors[i];
        if (a->active && strcmp(a->name, "Summon") == 0) sum = a;
    }
    EXPECT(sum != NULL);
    if (sum) {
        EXPECT(sum->active);
        EXPECT_EQ(sum->controller, ARC_COMBAT_CTRL_P1); /* party side    */
        EXPECT_EQ(sum->hp, 24);                         /* data-driven   */
        EXPECT_EQ(sum->xp_bounty, 0);                   /* no XP farming */
        EXPECT(sum->id >= 0x80000001u);                 /* dedicated ids */
        EXPECT_EQ(sum->x, 7);                       /* caster position */
        EXPECT_EQ(sum->y, 9);
    }

    /* a full arena refuses BEFORE the fatigue is spent */
    for (uint32_t id = 100; id < 100 + ARC_COMBAT_MAX_ACTORS; id++) {
        arc_combat_fighter_desc d;
        memset(&d, 0, sizeof d);
        d.controller = ARC_COMBAT_CTRL_AI;
        d.max_hp = 10;
        d.hp = 10;
        d.base_damage = 2;
        arc_combat_actor a;
        if (arc_combat_actor_from_desc(&a, id, "Filler", &d) != ARC_COMBAT_OK) break;
        if (arc_combat_add_actor(&f.c, &a) != ARC_COMBAT_OK) break;
    }
    int32_t ft_before = arc_combat_get_actor_const(&f.c, 1)->fatigue;
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 0, 1, &sp_summon,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_EFULL);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, ft_before);
}

/* --- 5. maintain category ---------------------------------------------------- */
static void test_maintain(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);

    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_maintain,
                                         k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    const arc_combat_actor *pc = arc_combat_get_actor_const(&f.c, 1);
    EXPECT_EQ(pc->fatigue, 30 - 4);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 3)->hp, 26 - 3);

    /* held: one active maintained entry with the data maintain_cost */
    const arc_mt_critter *mc = arc_mt_critter_get_const(&f.mt, 1);
    EXPECT(mc != NULL);
    int held = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (mc && mc->maintained[i].active) {
            EXPECT_EQ(mc->maintained[i].maintain_cost, 2);
            held = 1;
        }
    }
    EXPECT(held);

    /* per-second drain debits the combat actor's pool */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&f.c, &f.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 4 - 2);

    /* re-cast toggles the held spell OFF at zero cost */
    int32_t hp_t = arc_combat_get_actor_const(&f.c, 3)->hp;
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_maintain,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_STOPPED);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 4 - 2);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 3)->hp, hp_t);
    held = 0;
    mc = arc_mt_critter_get_const(&f.mt, 1);
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (mc && mc->maintained[i].active) held = 1;
    }
    EXPECT(!held);

    /* unpayable drain auto-drops and knocks the caster out */
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_maintain,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    arc_combat_actor *pcw = arc_combat_get_actor(&f.c, 1);
    pcw->fatigue = 1;
    EXPECT_EQ(arc_mt_combat_tick_maintained(&f.c, &f.mt, 1000u), 0);
    EXPECT_EQ(pcw->fatigue, 0);
    EXPECT(pcw->unconscious);
    held = 0;
    mc = arc_mt_critter_get_const(&f.mt, 1);
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (mc && mc->maintained[i].active) held = 1;
    }
    EXPECT(!held);

    /* damage breaks concentration: two held spells drop at once */
    pcw->unconscious = 0;
    pcw->fatigue = 30;
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_maintain,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    arc_mt_spell sp_maintain2 = sp_maintain;
    sp_maintain2.spell_index = 27;
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_maintain2,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(arc_mt_break_concentration(&f.c, &f.mt, 1), 2);
}

/* local helper returning a second maintained row (distinct spell index) */
static arc_mt_spell *sp_maintain2_cast(void)
{
    static arc_mt_spell s2;
    s2 = sp_maintain;
    s2.spell_index = 28;
    return &s2;
}

/* --- 6. target policy & fatigue floor --------------------------------------- */
static void test_targets_and_floor(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 2, "Virgil", ARC_COMBAT_CTRL_P2, 30, 20);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    add_fighter(&f, 4, "Thug2", ARC_COMBAT_CTRL_AI, 26, 10);

    uint32_t flags = 0;

    /* SELF spell aimed at someone else is rejected before any cost */
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_buff,
                                         k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_EINVAL);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30);

    /* AREA expands over the caller list, keeping only hostiles */
    uint32_t area[3] = { 2, 3, 4 };
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_area,
                                     k_fx, 5, area, 3, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 3)->hp, 26 - 18);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 4)->hp, 26 - 18);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 2)->hp, 30); /* ally spared */

    /* AREA without candidates fails closed */
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_area,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_EINVAL);

    /* unknown target actor */
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 99, 1, &sp_damage,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_ENOENT);

    /* BLOCK floor: no fatigue, no effect, no cost */
    arc_combat_actor *pc = arc_combat_get_actor(&f.c, 1);
    pc->fatigue = 3;
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_damage,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_ENOFATIGUE);
    EXPECT_EQ(pc->fatigue, 3);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 4)->hp, 26 - 18);

    /* COLLAPSE floor: the cast goes through and knocks the caster out */
    bridge_fx g;
    bridge_init(&g, ARC_MT_FLOOR_COLLAPSE);
    add_fighter(&g, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&g, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&g.c, &g.mt, 1, 3, 1, &sp_maintain,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    rc = arc_mt_cast_spell_on_combat(&g.c, &g.mt, 1, 3, 1, sp_maintain2_cast(),
                                     k_fx, 5, NULL, 0, 0, &flags);
    arc_combat_actor *pcg = arc_combat_get_actor(&g.c, 1);
    pcg->fatigue = 2;
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&g.c, &g.mt, 1, 3, 1, &sp_damage,
                                     k_fx, 5, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_COLLAPSED);
    EXPECT_EQ(pcg->fatigue, 0);
    EXPECT(pcg->unconscious);
    /* the knockout broke the concentration (maintained dropped) */
    const arc_mt_critter *mg = arc_mt_critter_get_const(&g.mt, 1);
    int heldg = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (mg && mg->maintained[i].active) heldg = 1;
    }
    EXPECT(!heldg);
}

/* --- 7. review-gate fixes: range, dedupe, overflow, sustained cleanup ------ */
static void test_gate_fixes(void)
{
    /* range gate: out-of-range single target is refused without cost */
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    arc_combat_actor *pc = arc_combat_get_actor(&f.c, 1);
    arc_combat_actor *thug = arc_combat_get_actor(&f.c, 3);
    pc->x = 0;  pc->y = 0;
    thug->x = 100; thug->y = 0;   /* range 15 << 100 */
    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_damage,
                                         k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_ERANGE);
    EXPECT_EQ(pc->fatigue, 30);
    EXPECT_EQ(thug->hp, 26);
    thug->x = 5;                   /* back in range */
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_damage,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(thug->hp, 26 - 18);

    /* duplicate AREA candidates apply exactly once */
    bridge_fx g;
    bridge_init(&g, ARC_MT_FLOOR_BLOCK);
    add_fighter(&g, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&g, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    uint32_t area[2] = { 3, 3 };
    rc = arc_mt_cast_spell_on_combat(&g.c, &g.mt, 1, 3, 1, &sp_area,
                                     k_fx, 6, area, 2, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(arc_combat_get_actor_const(&g.c, 3)->hp, 26 - 18);

    /* absurd ranks are rejected instead of overflowing the scaling maths */
    rc = arc_mt_cast_spell_on_combat(&g.c, &g.mt, 1, 3, INT32_MAX, &sp_damage,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_EINVAL);

    /* sustained buff: stopping the hold removes the combat effect */
    bridge_fx h;
    bridge_init(&h, ARC_MT_FLOOR_BLOCK);
    add_fighter(&h, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    rc = arc_mt_cast_spell_on_combat(&h.c, &h.mt, 1, 0, 1, &sp_maint_buff,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    const arc_combat_actor *hpc = arc_combat_get_actor_const(&h.c, 1);
    int active = 0;
    for (int i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (hpc->effects[i].active) active = 1;
    }
    EXPECT(active);              /* held buff live (duration 0 = while held) */
    rc = arc_mt_cast_spell_on_combat(&h.c, &h.mt, 1, 0, 1, &sp_maint_buff,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_STOPPED);
    active = 0;
    for (int i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (hpc->effects[i].active) active = 1;
    }
    EXPECT(!active);             /* toggle-off removed the sustained buff   */

    /* exhausted hold slots refuse BEFORE the cost is paid (no orphans) */
    bridge_fx s;
    bridge_init(&s, ARC_MT_FLOOR_BLOCK);
    add_fighter(&s, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        arc_mt_spell fill = sp_maint_buff;
        fill.spell_index = 30 + i;
        fill.fatigue_cost = 1;
        rc = arc_mt_cast_spell_on_combat(&s.c, &s.mt, 1, 0, 1, &fill,
                                         k_fx, 6, NULL, 0, 0, &flags);
        EXPECT_EQ(rc, ARC_MT_OK);
    }
    EXPECT_EQ(arc_combat_get_actor_const(&s.c, 1)->fatigue, 30 - ARC_MT_MAX_MAINTAINED);
    arc_mt_spell one_too_many = sp_maint_buff;
    one_too_many.spell_index = 90;
    rc = arc_mt_cast_spell_on_combat(&s.c, &s.mt, 1, 0, 1, &one_too_many,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_EFULL);
    EXPECT_EQ(arc_combat_get_actor_const(&s.c, 1)->fatigue, 30 - ARC_MT_MAX_MAINTAINED);

    /* collapse mid-cast: a maintained spell fizzles (no hold, no effect) */
    bridge_fx t;
    bridge_init(&t, ARC_MT_FLOOR_COLLAPSE);
    add_fighter(&t, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    arc_combat_get_actor(&t.c, 1)->fatigue = 3;
    rc = arc_mt_cast_spell_on_combat(&t.c, &t.mt, 1, 0, 1, &sp_maint_buff,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_COLLAPSED);
    EXPECT(!(flags & ARC_MT_CAST_APPLIED));
    EXPECT_EQ(arc_combat_get_actor_const(&t.c, 1)->fatigue, 0);
    EXPECT(arc_combat_get_actor_const(&t.c, 1)->unconscious);
    active = 0;
    for (int i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (arc_combat_get_actor_const(&t.c, 1)->effects[i].active) active = 1;
    }
    EXPECT(!active);
    const arc_mt_critter *tc = arc_mt_critter_get_const(&t.mt, 1);
    int heldt = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (tc && tc->maintained[i].active) heldt = 1;
    }
    EXPECT(!heldt);

    /* paid-to-the-last-point (pool lands exactly at 0): the caster drops
     * unconscious — an instant cast still resolves in full, but NO new
     * sustained effect or hold may be established (no orphaned buffs,
     * no holds re-activated right after the knockout broke them) */
    bridge_fx z;
    bridge_init(&z, ARC_MT_FLOOR_BLOCK);
    add_fighter(&z, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&z, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    arc_combat_actor *pcz = arc_combat_get_actor(&z.c, 1);
    pcz->fatigue = 4; /* == sp_maint_buff fatigue_cost */
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&z.c, &z.mt, 1, 0, 1, &sp_maint_buff,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(!(flags & ARC_MT_CAST_APPLIED)); /* sustained buff never landed */
    EXPECT_EQ(arc_combat_get_actor_const(&z.c, 1)->fatigue, 0);
    EXPECT(arc_combat_get_actor_const(&z.c, 1)->unconscious);
    active = 0;
    const arc_combat_actor *zpc = arc_combat_get_actor_const(&z.c, 1);
    for (int i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (zpc->effects[i].active) active = 1;
    }
    EXPECT(!active);
    const arc_mt_critter *zc = arc_mt_critter_get_const(&z.mt, 1);
    int heldz = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (zc && zc->maintained[i].active) heldz = 1;
    }
    EXPECT(!heldz);

    /* the same last-point payment on an INSTANT spell resolves in full */
    pcz->unconscious = 0;
    pcz->fatigue = 8; /* == sp_damage fatigue_cost */
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&z.c, &z.mt, 1, 3, 1, &sp_damage,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_get_actor_const(&z.c, 3)->hp, 26 - 18);
    EXPECT_EQ(arc_combat_get_actor_const(&z.c, 1)->fatigue, 0);
    EXPECT(arc_combat_get_actor_const(&z.c, 1)->unconscious);

    /* gate r2, finding 1: a spell whose effect row is missing from the
     * table is refused BEFORE any cost (no silent paid no-op) */
    bridge_fx u;
    bridge_init(&u, ARC_MT_FLOOR_BLOCK);
    add_fighter(&u, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    arc_mt_spell sp_nofx = sp_buff;
    sp_nofx.effect_id = 999; /* not in k_fx */
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&u.c, &u.mt, 1, 0, 1, &sp_nofx,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_ENOENT);
    EXPECT_EQ(arc_combat_get_actor_const(&u.c, 1)->fatigue, 30);

    /* gate r2, finding 2: a MAINTAINED buff is hold-managed — the fx
     * duration never expires it under an active hold, and once every
     * sustained link is gone the hold dies instead of draining on */
    bridge_fx v;
    bridge_init(&v, ARC_MT_FLOOR_BLOCK);
    add_fighter(&v, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    arc_mt_spell sp_maint_timedbuff = sp_maint_buff;
    sp_maint_timedbuff.effect_id = 203; /* fx row with duration 60000 ms */
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&v.c, &v.mt, 1, 0, 1, &sp_maint_timedbuff,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_get_actor_const(&v.c, 1)->fatigue, 30 - 4);
    EXPECT_EQ(arc_combat_rt_tick(&v.c, 61000u), ARC_COMBAT_OK);
    /* nominal fx lifetime passed — the hold keeps the buff alive */
    const arc_combat_actor *vpc = arc_combat_get_actor_const(&v.c, 1);
    int vactive = 0;
    uint32_t veid = 0;
    for (int i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (vpc->effects[i].active) { vactive = 1; veid = vpc->effects[i].id; }
    }
    EXPECT(vactive);
    EXPECT(veid != 0);
    /* the live link still charges the per-second drain */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&v.c, &v.mt, 1000u), 1);
    EXPECT_EQ(vpc->fatigue, 30 - 4 - 1);
    /* removing the last sustained link kills the hold: no further drain */
    EXPECT_EQ(arc_combat_remove_effect(&v.c, veid), ARC_COMBAT_OK);
    EXPECT_EQ(arc_mt_combat_tick_maintained(&v.c, &v.mt, 1000u), 0);
    EXPECT_EQ(vpc->fatigue, 30 - 4 - 1);
    const arc_mt_critter *vc = arc_mt_critter_get_const(&v.mt, 1);
    int vheld = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (vc && vc->maintained[i].active) vheld = 1;
    }
    EXPECT(!vheld);

    /* gate r3: a maintained DAMAGE hold re-applies its magnitude on every
     * PAID drain tick and dies with its target (no eternal drain without
     * effect or target validation) */
    bridge_fx w;
    bridge_init(&w, ARC_MT_FLOOR_BLOCK);
    add_fighter(&w, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&w, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&w.c, &w.mt, 1, 3, 1, &sp_maintain,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_get_actor_const(&w.c, 3)->hp, 26 - 3); /* initial hit */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&w.c, &w.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&w.c, 3)->hp, 26 - 3 - 3); /* tick */
    EXPECT_EQ(arc_combat_get_actor_const(&w.c, 1)->fatigue, 30 - 4 - 2);
    /* target removed from the arena: the hold dies instead of draining */
    EXPECT_EQ(arc_combat_remove_actor(&w.c, 3), ARC_COMBAT_OK);
    EXPECT_EQ(arc_mt_combat_tick_maintained(&w.c, &w.mt, 1000u), 0);
    EXPECT_EQ(arc_combat_get_actor_const(&w.c, 1)->fatigue, 30 - 4 - 2);
    const arc_mt_critter *wcm = arc_mt_critter_get_const(&w.mt, 1);
    int wheld = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (wcm && wcm->maintained[i].active) wheld = 1;
    }
    EXPECT(!wheld);

    /* gate r4, finding 1: a MAINTAINED AREA damage hold ticks on EVERY
     * target it landed on — not just tgt[0]; the hold survives while at
     * least one area victim lives */
    bridge_fx x;
    bridge_init(&x, ARC_MT_FLOOR_BLOCK);
    add_fighter(&x, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&x, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    add_fighter(&x, 4, "Thug2", ARC_COMBAT_CTRL_AI, 26, 10);
    static const arc_mt_spell_fx k_fx_area[1] = {
        { 208, ARC_MT_FX_DAMAGE, 3, 1, ARC_DMG_FIRE, 0, 0, 0, 0 },
    };
    arc_mt_spell sp_maint_area;
    memset(&sp_maint_area, 0, sizeof sp_maint_area);
    sp_maint_area.spell_index = 31;
    sp_maint_area.fatigue_cost = 6;
    sp_maint_area.maintain_cost = 2;
    sp_maint_area.target_kind = ARC_MT_TARGET_AREA;
    sp_maint_area.range = 10;
    sp_maint_area.duration_kind = ARC_MT_DUR_MAINTAINED;
    sp_maint_area.resist_kind = ARC_MT_RESIST_NONE;
    sp_maint_area.effect_id = 208;
    uint32_t a2[2] = { 3, 4 };
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&x.c, &x.mt, 1, 3, 1, &sp_maint_area,
                                     k_fx_area, 1, a2, 2, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 3)->hp, 26 - 3);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 4)->hp, 26 - 3);
    EXPECT_EQ(arc_mt_combat_tick_maintained(&x.c, &x.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 3)->hp, 26 - 3 - 3);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 4)->hp, 26 - 3 - 3);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 1)->fatigue, 30 - 6 - 2);
    /* first victim gone: the hold keeps ticking on the survivor */
    EXPECT_EQ(arc_combat_remove_actor(&x.c, 3), ARC_COMBAT_OK);
    EXPECT_EQ(arc_mt_combat_tick_maintained(&x.c, &x.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 4)->hp, 26 - 3 - 3 - 3);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 1)->fatigue, 30 - 6 - 2 - 2);
    /* last victim gone: the hold dies, nothing drains anymore */
    EXPECT_EQ(arc_combat_remove_actor(&x.c, 4), ARC_COMBAT_OK);
    EXPECT_EQ(arc_mt_combat_tick_maintained(&x.c, &x.mt, 1000u), 0);
    EXPECT_EQ(arc_combat_get_actor_const(&x.c, 1)->fatigue, 30 - 6 - 2 - 2);

    /* gate r4, finding 2: a zero-maintain-cost DAMAGE hold ticks its
     * damage every second without draining fatigue */
    bridge_fx y;
    bridge_init(&y, ARC_MT_FLOOR_BLOCK);
    add_fighter(&y, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&y, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    arc_mt_spell sp_maint_free = sp_maintain;
    sp_maint_free.spell_index = 32;
    sp_maint_free.maintain_cost = 0;
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&y.c, &y.mt, 1, 3, 1, &sp_maint_free,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(arc_combat_get_actor_const(&y.c, 3)->hp, 26 - 3);
    EXPECT_EQ(arc_mt_combat_tick_maintained(&y.c, &y.mt, 1000u), 0); /* free */
    EXPECT_EQ(arc_combat_get_actor_const(&y.c, 3)->hp, 26 - 3 - 3); /* ticked */
    EXPECT_EQ(arc_combat_get_actor_const(&y.c, 1)->fatigue, 30 - 4);
    EXPECT(!arc_combat_get_actor_const(&y.c, 1)->unconscious);

    /* gate r5, finding 1: a drain paid to the LAST fatigue point delivers
     * its damage tick before the knockout drops the holds */
    bridge_fx p;
    bridge_init(&p, ARC_MT_FLOOR_BLOCK);
    add_fighter(&p, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&p, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&p.c, &p.mt, 1, 3, 1, &sp_maintain,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(arc_combat_get_actor_const(&p.c, 3)->hp, 26 - 3);
    arc_combat_get_actor(&p.c, 1)->fatigue = 2; /* == maintain_cost */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&p.c, &p.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&p.c, 3)->hp, 26 - 3 - 3); /* ticked */
    EXPECT_EQ(arc_combat_get_actor_const(&p.c, 1)->fatigue, 0);
    EXPECT(arc_combat_get_actor_const(&p.c, 1)->unconscious);
    /* the KO dropped the hold: nothing drains or ticks afterwards */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&p.c, &p.mt, 1000u), 0);
    EXPECT_EQ(arc_combat_get_actor_const(&p.c, 3)->hp, 26 - 3 - 3);

    /* gate r5, finding 2: a slain (still-registered) summon is a dead
     * link — its hold dies instead of draining fatigue on */
    bridge_fx q;
    bridge_init(&q, ARC_MT_FLOOR_BLOCK);
    add_fighter(&q, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    arc_mt_spell sp_maint_summon = sp_summon;
    sp_maint_summon.spell_index = 33;
    sp_maint_summon.fatigue_cost = 5;
    sp_maint_summon.maintain_cost = 1;
    sp_maint_summon.duration_kind = ARC_MT_DUR_MAINTAINED;
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&q.c, &q.mt, 1, 0, 1, &sp_maint_summon,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_get_actor_const(&q.c, 1)->fatigue, 30 - 5);
    arc_combat_actor *qsum = NULL;
    for (uint32_t i = 0; i < arc_combat_actor_count(&q.c); i++) {
        if (q.c.actors[i].active && q.c.actors[i].id >= ARC_MT_SUMMON_ID_BASE) {
            qsum = &q.c.actors[i];
        }
    }
    EXPECT(qsum != NULL);
    if (qsum) {
        qsum->dead = 1; /* slain in the arena, still registered */
        EXPECT_EQ(arc_mt_combat_tick_maintained(&q.c, &q.mt, 1000u), 0);
        EXPECT_EQ(arc_combat_get_actor_const(&q.c, 1)->fatigue, 30 - 5);
        const arc_mt_critter *qmc = arc_mt_critter_get_const(&q.mt, 1);
        int qheld = 0;
        for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
            if (qmc && qmc->maintained[i].active) qheld = 1;
        }
        EXPECT(!qheld);
    }

    /* gate r6: maintained HEAL holds re-mend their target on every paid
     * tick (no fatigue drain without effect) and end when the target is
     * gone or fully topped up */
    bridge_fx r;
    bridge_init(&r, ARC_MT_FLOOR_BLOCK);
    add_fighter(&r, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&r, 2, "Virgil", ARC_COMBAT_CTRL_P2, 30, 20);
    arc_combat_get_actor(&r.c, 2)->hp = 5; /* wounded */
    arc_mt_spell sp_maint_heal;
    memset(&sp_maint_heal, 0, sizeof sp_maint_heal);
    sp_maint_heal.spell_index = 34;
    sp_maint_heal.fatigue_cost = 4;
    sp_maint_heal.maintain_cost = 2;
    sp_maint_heal.target_kind = ARC_MT_TARGET_SINGLE;
    sp_maint_heal.range = 10;
    sp_maint_heal.duration_kind = ARC_MT_DUR_MAINTAINED;
    sp_maint_heal.resist_kind = ARC_MT_RESIST_NONE;
    sp_maint_heal.effect_id = 202; /* HEAL_HP 15 + 3/rank */
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&r.c, &r.mt, 1, 2, 1, &sp_maint_heal,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_get_actor_const(&r.c, 2)->hp, 5 + 15); /* initial */
    EXPECT_EQ(arc_combat_get_actor_const(&r.c, 1)->fatigue, 30 - 4);
    /* wound Virgil again: the paid tick re-heals him */
    arc_combat_get_actor(&r.c, 2)->hp = 5;
    EXPECT_EQ(arc_mt_combat_tick_maintained(&r.c, &r.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&r.c, 2)->hp, 5 + 15);
    EXPECT_EQ(arc_combat_get_actor_const(&r.c, 1)->fatigue, 30 - 4 - 2);
    /* still wounded (20 < 30): a second paid tick tops him up (capped) */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&r.c, &r.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&r.c, 2)->hp, 30);
    EXPECT_EQ(arc_combat_get_actor_const(&r.c, 1)->fatigue, 30 - 4 - 2 - 2);
    /* fully topped-up patient: nothing left to sustain, the hold ends
     * without charging */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&r.c, &r.mt, 1000u), 0);
    EXPECT_EQ(arc_combat_get_actor_const(&r.c, 1)->fatigue, 30 - 4 - 2 - 2);
    const arc_mt_critter *rmc = arc_mt_critter_get_const(&r.mt, 1);
    int rheld = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (rmc && rmc->maintained[i].active) rheld = 1;
    }
    EXPECT(!rheld);

    /* gate r7: a self-targeted maintained HEAL_FT paid to the last point
     * refills the caster's own pool with its tick — the knockout must not
     * fire on a pool that is no longer empty (the hold sustains itself) */
    bridge_fx s2;
    bridge_init(&s2, ARC_MT_FLOOR_BLOCK);
    add_fighter(&s2, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    static const arc_mt_spell_fx k_fx_ft[1] = {
        { 209, ARC_MT_FX_HEAL_FT, 5, 0, 0, 0, 0, 0, 0 },
    };
    arc_mt_spell sp_maint_ft;
    memset(&sp_maint_ft, 0, sizeof sp_maint_ft);
    sp_maint_ft.spell_index = 35;
    sp_maint_ft.fatigue_cost = 4;
    sp_maint_ft.maintain_cost = 2;
    sp_maint_ft.target_kind = ARC_MT_TARGET_SELF;
    sp_maint_ft.range = 10;
    sp_maint_ft.duration_kind = ARC_MT_DUR_MAINTAINED;
    sp_maint_ft.resist_kind = ARC_MT_RESIST_NONE;
    sp_maint_ft.effect_id = 209;
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&s2.c, &s2.mt, 1, 0, 1, &sp_maint_ft,
                                     k_fx_ft, 1, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    arc_combat_get_actor(&s2.c, 1)->fatigue = 2; /* == maintain_cost */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&s2.c, &s2.mt, 1000u), 1);
    /* paid 2 -> 0, the own heal tick refills +5 -> 5: NO knockout, the
     * hold stays active */
    EXPECT_EQ(arc_combat_get_actor_const(&s2.c, 1)->fatigue, 5);
    EXPECT(!arc_combat_get_actor_const(&s2.c, 1)->unconscious);
    const arc_mt_critter *smc = arc_mt_critter_get_const(&s2.mt, 1);
    int sheld = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (smc && smc->maintained[i].active) sheld = 1;
    }
    EXPECT(sheld);
    /* and it keeps sustaining: pay 2, heal +5 */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&s2.c, &s2.mt, 1000u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&s2.c, 1)->fatigue, 5 - 2 + 5);

    /* gate r8: healing your OWN summon with the LAST fatigue point — the
     * paid heal lands BEFORE the knockout breaks the summon hold (the
     * target must not vanish between payment and effect resolution) */
    bridge_fx t2;
    bridge_init(&t2, ARC_MT_FLOOR_BLOCK);
    add_fighter(&t2, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&t2.c, &t2.mt, 1, 0, 1, &sp_maint_summon,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    arc_combat_actor *tsum = NULL;
    for (uint32_t i = 0; i < arc_combat_actor_count(&t2.c); i++) {
        if (t2.c.actors[i].active &&
            t2.c.actors[i].id >= ARC_MT_SUMMON_ID_BASE) {
            tsum = &t2.c.actors[i];
        }
    }
    EXPECT(tsum != NULL);
    if (tsum) {
        uint32_t sid = tsum->id;
        tsum->hp = 4; /* wounded summon (max 24) */
        arc_combat_get_actor(&t2.c, 1)->fatigue = 5; /* == sp_heal cost */
        flags = 0;
        rc = arc_mt_cast_spell_on_combat(&t2.c, &t2.mt, 1, sid, 1, &sp_heal,
                                         k_fx, 6, NULL, 0, 0, &flags);
        EXPECT_EQ(rc, ARC_MT_OK);
        EXPECT(flags & ARC_MT_CAST_APPLIED); /* the heal really landed */
        EXPECT_EQ(arc_combat_get_actor_const(&t2.c, 1)->fatigue, 0);
        EXPECT(arc_combat_get_actor_const(&t2.c, 1)->unconscious);
        /* the deferred concentration break removed the summon afterwards */
        EXPECT(arc_combat_get_actor_const(&t2.c, sid) == NULL ||
               !arc_combat_get_actor_const(&t2.c, sid)->active);
    }

    /* gate r10: the same exact-payment rule on the INITIAL cast — a
     * self-targeted maintained HEAL_FT paid to the last point refills
     * its own pool: no knockout, the hold establishes normally */
    bridge_fx u2;
    bridge_init(&u2, ARC_MT_FLOOR_BLOCK);
    add_fighter(&u2, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    arc_combat_get_actor(&u2.c, 1)->fatigue = 4; /* == fatigue_cost */
    flags = 0;
    rc = arc_mt_cast_spell_on_combat(&u2.c, &u2.mt, 1, 0, 1, &sp_maint_ft,
                                     k_fx_ft, 1, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(flags & ARC_MT_CAST_APPLIED);
    EXPECT_EQ(arc_combat_get_actor_const(&u2.c, 1)->fatigue, 0 + 5);
    EXPECT(!arc_combat_get_actor_const(&u2.c, 1)->unconscious);
    const arc_mt_critter *u2c = arc_mt_critter_get_const(&u2.mt, 1);
    int u2held = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (u2c && u2c->maintained[i].active) u2held = 1;
    }
    EXPECT(u2held);
}

/* --- 8. drain cadence & arena-reset hold cleanup ---------------------------- */
static void test_drain_cadence_and_reset(void)
{
    /* the drain fires once per FULL campaign second, not per logic tick */
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 26, 10);
    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_maintain,
                                         k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 4);
    /* 990 ms in 10 ms logic ticks: nothing drained yet */
    for (int i = 0; i < 99; i++) {
        EXPECT_EQ(arc_mt_combat_tick_maintained(&f.c, &f.mt, 10u), 0);
    }
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 4);
    /* the 100th tick completes the second: exactly one drain */
    EXPECT_EQ(arc_mt_combat_tick_maintained(&f.c, &f.mt, 10u), 1);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 4 - 2);

    /* arena reset: every hold drops, nothing keeps draining afterwards */
    EXPECT_EQ(arc_mt_break_all_concentration(&f.mt), 1);
    int held = 0;
    const arc_mt_critter *mc = arc_mt_critter_get_const(&f.mt, 1);
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (mc && mc->maintained[i].active) held = 1;
    }
    EXPECT(!held);
    EXPECT_EQ(arc_mt_combat_tick_maintained(&f.c, &f.mt, 1000u), 0);
    EXPECT_EQ(arc_combat_get_actor_const(&f.c, 1)->fatigue, 30 - 4 - 2);

    /* summon ids are dedicated-space ids; after the arena removed the
     * actor the id stays dead (never aliased by a later registration) */
    bridge_fx g;
    bridge_init(&g, ARC_MT_FLOOR_BLOCK);
    add_fighter(&g, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    rc = arc_mt_cast_spell_on_combat(&g.c, &g.mt, 1, 0, 1, &sp_summon,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    uint32_t sum_id = 0;
    for (uint32_t i = 0; i < arc_combat_actor_count(&g.c); i++) {
        if (g.c.actors[i].active && g.c.actors[i].id >= ARC_MT_SUMMON_ID_BASE) {
            sum_id = g.c.actors[i].id;
        }
    }
    EXPECT(sum_id != 0);
    if (sum_id) {
        EXPECT_EQ(arc_combat_remove_actor(&g.c, sum_id), ARC_COMBAT_OK);
        const arc_combat_actor *gone = arc_combat_get_actor_const(&g.c, sum_id);
        EXPECT(gone == NULL || !gone->active);
        /* a new summon gets a DIFFERENT id — the old one never aliases */
        rc = arc_mt_cast_spell_on_combat(&g.c, &g.mt, 1, 0, 1, &sp_summon,
                                         k_fx, 6, NULL, 0, 0, &flags);
        EXPECT_EQ(rc, ARC_MT_OK);
        EXPECT(arc_combat_get_actor_const(&g.c, sum_id) == NULL ||
               !arc_combat_get_actor_const(&g.c, sum_id)->active);
    }
}

static void test_chebyshev_range(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 40, 10);
    arc_combat_actor *pc = arc_combat_get_actor(&f.c, 1);
    arc_combat_actor *thug = arc_combat_get_actor(&f.c, 3);
    arc_mt_spell sp10 = sp_damage;
    sp10.range = 10;

    pc->x = 0; pc->y = 0;
    thug->x = 10; thug->y = 10; /* Chebyshev = 10 (Manhattan = 20) */
    uint32_t flags = 0;
    int rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp10,
                                         k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT_EQ(thug->hp, 40 - 18);

    thug->x = 11; thug->y = 0; /* Chebyshev = 11 > 10 */
    rc = arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp10,
                                     k_fx, 6, NULL, 0, 0, &flags);
    EXPECT_EQ(rc, ARC_MT_ERANGE);
    EXPECT_EQ(thug->hp, 40 - 18);
}

static void test_combat_stop_single_spell(void)
{
    bridge_fx f;
    bridge_init(&f, ARC_MT_FLOOR_BLOCK);
    add_fighter(&f, 1, "PC", ARC_COMBAT_CTRL_P1, 40, 30);
    add_fighter(&f, 3, "Thug", ARC_COMBAT_CTRL_AI, 40, 10);

    uint32_t flags = 0;
    EXPECT_EQ(arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 1, 1, &sp_maint_buff,
                                          k_fx, 6, NULL, 0, 0, &flags), ARC_MT_OK);
    EXPECT_EQ(arc_mt_cast_spell_on_combat(&f.c, &f.mt, 1, 3, 1, &sp_maintain,
                                          k_fx, 6, NULL, 0, 0, &flags), ARC_MT_OK);

    EXPECT_EQ(arc_mt_combat_stop_spell(&f.c, &f.mt, 1, sp_maint_buff.spell_index), ARC_MT_OK);
    EXPECT_EQ(arc_mt_combat_stop_spell(&f.c, &f.mt, 1, sp_maint_buff.spell_index), ARC_MT_ENOENT);

    const arc_mt_critter *mc = arc_mt_critter_get_const(&f.mt, 1);
    int held_buff = 0, held_dmg = 0;
    for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
        if (mc && mc->maintained[i].active) {
            if (mc->maintained[i].spell_index == sp_maint_buff.spell_index) held_buff++;
            if (mc->maintained[i].spell_index == sp_maintain.spell_index) held_dmg++;
        }
    }
    EXPECT_EQ(held_buff, 0);
    EXPECT_EQ(held_dmg, 1);

    EXPECT_EQ(arc_mt_combat_stop_spell(&f.c, &f.mt, 1, sp_maintain.spell_index), ARC_MT_OK);
    EXPECT_EQ(arc_mt_break_concentration(&f.c, &f.mt, 1), 0);
}

int main(void)
{
    test_damage();
    test_heal();
    test_buff();
    test_summon();
    test_maintain();
    test_targets_and_floor();
    test_gate_fixes();
    test_drain_cadence_and_reset();
    test_chebyshev_range();
    test_combat_stop_single_spell();
    if (fails == 0) printf("mt_spellbridge: all tests passed\n");
    return fails == 0 ? 0 : 1;
}
