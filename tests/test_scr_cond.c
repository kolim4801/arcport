/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-05 tests: the §5.1 condition evaluator (script/cond) against a
 * synthetic game state — every one of the 53 SCT_* opcodes gets a TRUE and a
 * FALSE case from real (synthetic) state, plus an end-to-end arc_vm_fire
 * sweep proving no condition in 0..52 halts unresolved once a world view is
 * bound (the four quest-store-owned opcodes halt here by ownership design:
 * the campaign answers them from the SA-14 quest store first). No game data
 * (LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script/scr.h"
#include "script/vm.h"
#include "script/cond.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- synthetic worlds ------------------------------------------------------- */

static arc_cond_world W;   /* rich: hero 7 carries every state, empty 8, mate 9 */
static arc_cond_world E;   /* empty: hour 0, no objects, nothing blocked       */

static void worlds_init(void)
{
    arc_cond_world_init(&W);
    arc_cond_world_init(&E);

    W.coverage = ARC_CWC_ALL;      /* fully-covering synthetic view         */
    E.coverage = ARC_CWC_ALL;
    W.hour = 12;                 /* daytime                               */
    W.monstergen_disabled = 1;
    W.rewield_pass = 1;
    W.sector_blocked = 1u << 3;  /* sector 3 blocked                      */

    arc_cond_obj *h = arc_cond_add_object(&W, 7);   /* hero: fully loaded    */
    EXPECT(h != NULL);
    h->flags = (uint32_t)~0u;    /* every ARC_COF bit (synthetic)          */
    h->gold = 250;
    h->name_id = 77;
    h->monster_type = 5;
    h->reputation = 200;
    h->location_id = 55;
    h->tile_x = 3; h->tile_y = 4;
    h->followers = 3; h->follower_cap = 3;
    h->wield_proto = 41;
    h->bless[0] = 11;
    h->curse[0] = 12;
    h->spells[0] = 61;
    h->known[0] = 71;
    h->items[0] = 31;
    h->colleges[0] = 3;
    h->sees[0] = 8;              /* hero sees the empty object             */
    h->hears[0] = 8;

    EXPECT(arc_cond_add_object(&W, 8) != NULL);     /* empty: nothing set    */
    arc_cond_obj *m = arc_cond_add_object(&W, 9);   /* mate: range partner   */
    EXPECT(m != NULL);
    m->tile_x = 6; m->tile_y = 8;  /* dx=3 dy=4 -> distance 5               */
}

/* --- direct evaluator cases --------------------------------------------------- */

/* scope-flag host for SCT 3/43 (firm in the VM; direct hosts land here) */
static int32_t s_lflag[8], s_gflag[8];
static int h_get_lflag(void *u, int32_t i) { (void)u; return (i >= 0 && i < 8) ? s_lflag[i] : 0; }
static int h_get_gflag(void *u, int32_t i) { (void)u; return (i >= 0 && i < 8) ? s_gflag[i] : 0; }
static arc_vm s_vm;

static arc_vm_call mkcall(int32_t sct, arc_scr_operands *ops, int32_t attachee)
{
    arc_vm_call c;
    memset(&c, 0, sizeof c);
    c.is_action = 0;
    c.opcode = sct;
    c.attachee = attachee;
    c.ops = ops;
    return c;
}

/* focus-object helper: slot 0 tagged Attachee; slot 1 SVT_NUMBER = v1 */
static void ops_focus(arc_scr_operands *o, int32_t v1)
{
    memset(o, 0, sizeof *o);
    o->type[0] = SFO_ATTACHEE;
    o->type[1] = SVT_NUMBER;
    o->value[1] = v1;
}

static void ops_two_nums(arc_scr_operands *o, int32_t a, int32_t b)
{
    memset(o, 0, sizeof *o);
    o->type[0] = SVT_NUMBER; o->value[0] = a;
    o->type[1] = SVT_NUMBER; o->value[1] = b;
}

static void check(int32_t sct, const arc_cond_world *w, arc_scr_operands *ops,
                  int32_t attachee, int want)
{
    arc_vm_call c = mkcall(sct, ops, attachee);
    int out = -1;
    int handled = arc_cond_eval(&c, w, &out);
    EXPECT(handled == 1);
    EXPECT(out == want);
}

static void direct_cases(void)
{
    arc_scr_operands o;
    memset(&o, 0, sizeof o);   /* arc_cond_eval pre-reads slot 1 (v1) */

    /* 0 True: no operands, always true */
    check(SCT_TRUE, &W, &o, 7, 1);
    check(SCT_TRUE, &E, &o, 0, 1);

    /* 1 Daytime: W hour 12 yes, E hour 0 no */
    check(SCT_DAYTIME, &W, &o, 7, 1);
    check(SCT_DAYTIME, &E, &o, 7, 0);

    /* 3 LocalFlag: idx 2 set in the scope host */
    memset(&s_vm, 0, sizeof s_vm);
    arc_vm_host sh; memset(&sh, 0, sizeof sh);
    sh.get_local_flag = h_get_lflag; sh.get_global_flag = h_get_gflag;
    s_vm.host = &sh;
    s_lflag[2] = 1; s_gflag[3] = 1;
    {
        arc_scr_operands f;
        memset(&f, 0, sizeof f);
        f.value[0] = 2;
        arc_vm_call c = mkcall(SCT_LOCAL_FLAG, &f, 7);
        c.vm = &s_vm;
        int out = -1;
        EXPECT(arc_cond_eval(&c, &W, &out) == 1 && out == 1);
        f.value[0] = 5;                       /* clear flag idx            */
        out = -1;
        EXPECT(arc_cond_eval(&c, &W, &out) == 1 && out == 0);
        f.value[0] = 3;                       /* global flag idx 3 set     */
        c = mkcall(SCT_GLOBAL_FLAG, &f, 7);
        c.vm = &s_vm;
        out = -1;
        EXPECT(arc_cond_eval(&c, &W, &out) == 1 && out == 1);
        f.value[0] = 6;
        out = -1;
        EXPECT(arc_cond_eval(&c, &W, &out) == 1 && out == 0);
    }

    /* 4 Eq / 5 Le */
    ops_two_nums(&o, 5, 5); check(SCT_EQ, &W, &o, 7, 1);
    ops_two_nums(&o, 5, 9); check(SCT_EQ, &W, &o, 7, 0);
    ops_two_nums(&o, 3, 5); check(SCT_LE, &W, &o, 7, 1);
    ops_two_nums(&o, 6, 5); check(SCT_LE, &W, &o, 7, 0);

    /* 2 HasGold: hero 250 */
    ops_focus(&o, 100); check(SCT_HAS_GOLD, &W, &o, 7, 1);
    ops_focus(&o, 300); check(SCT_HAS_GOLD, &W, &o, 7, 0);
    ops_focus(&o, 100); check(SCT_HAS_GOLD, &W, &o, 8, 0);   /* empty obj   */

    /* quest-store ownership: 6/7/40/41 are NOT answered here */
    {
        int out = -1;
        arc_vm_call c = mkcall(SCT_PC_QUEST_STATE, &o, 7);
        EXPECT(arc_cond_eval(&c, &W, &out) == 0);
        c = mkcall(SCT_GLOBAL_QUEST_STATE, &o, 7);
        EXPECT(arc_cond_eval(&c, &W, &out) == 0);
        c = mkcall(SCT_RUMOR_KNOWN, &o, 7);
        EXPECT(arc_cond_eval(&c, &W, &out) == 0);
        c = mkcall(SCT_RUMOR_QUELLED, &o, 7);
        EXPECT(arc_cond_eval(&c, &W, &out) == 0);
    }

    /* 8/9 bless + curse: hero has 11 / 12 */
    ops_focus(&o, 11); check(SCT_OBJ_HAS_BLESS, &W, &o, 7, 1);
    ops_focus(&o, 99); check(SCT_OBJ_HAS_BLESS, &W, &o, 7, 0);
    ops_focus(&o, 12); check(SCT_OBJ_HAS_CURSE, &W, &o, 7, 1);
    ops_focus(&o, 99); check(SCT_OBJ_HAS_CURSE, &W, &o, 7, 0);

    /* 10-16: status bits (hero all set / empty none) */
    ops_focus(&o, 0);
    check(SCT_OBJ_MET_PC_BEFORE,      &W, &o, 7, 1); check(SCT_OBJ_MET_PC_BEFORE,      &W, &o, 8, 0);
    check(SCT_OBJ_HAS_BAD_ASSOCIATES, &W, &o, 7, 1); check(SCT_OBJ_HAS_BAD_ASSOCIATES, &W, &o, 8, 0);
    check(SCT_OBJ_IS_POLYMORPHED,     &W, &o, 7, 1); check(SCT_OBJ_IS_POLYMORPHED,     &W, &o, 8, 0);
    check(SCT_OBJ_IS_SHRUNK,          &W, &o, 7, 1); check(SCT_OBJ_IS_SHRUNK,          &W, &o, 8, 0);
    check(SCT_OBJ_HAS_BODY_SPELL,     &W, &o, 7, 1); check(SCT_OBJ_HAS_BODY_SPELL,     &W, &o, 8, 0);
    check(SCT_OBJ_IS_INVISIBLE,       &W, &o, 7, 1); check(SCT_OBJ_IS_INVISIBLE,       &W, &o, 8, 0);
    check(SCT_OBJ_HAS_MIRROR_IMAGE,   &W, &o, 7, 1); check(SCT_OBJ_HAS_MIRROR_IMAGE,   &W, &o, 8, 0);

    /* 17 items: hero carries 31 */
    ops_focus(&o, 31); check(SCT_OBJ_HAS_ITEM_NAMED, &W, &o, 7, 1);
    ops_focus(&o, 99); check(SCT_OBJ_HAS_ITEM_NAMED, &W, &o, 7, 0);
    ops_focus(&o, 31); check(SCT_OBJ_HAS_ITEM_NAMED, &W, &o, 8, 0);

    /* 18 following */
    check(SCT_IS_FOLLOWING_PC, &W, &o, 7, 1);
    check(SCT_IS_FOLLOWING_PC, &W, &o, 8, 0);

    /* 19/20/21/32/33: scalar matches on hero */
    ops_focus(&o, 5);  check(SCT_OBJ_IS_MONSTER_OF_TYPE, &W, &o, 7, 1);
    ops_focus(&o, 6);  check(SCT_OBJ_IS_MONSTER_OF_TYPE, &W, &o, 7, 0);
    ops_focus(&o, 77); check(SCT_OBJ_IS_NAMED,           &W, &o, 7, 1);
    ops_focus(&o, 78); check(SCT_OBJ_IS_NAMED,           &W, &o, 7, 0);
    ops_focus(&o, 41); check(SCT_OBJ_IS_WIELDING_ITEM,   &W, &o, 7, 1);
    ops_focus(&o, 42); check(SCT_OBJ_IS_WIELDING_ITEM,   &W, &o, 7, 0);
    ops_focus(&o, 55); check(SCT_OBJ_IS_AT_LOCATION,     &W, &o, 7, 1);
    ops_focus(&o, 56); check(SCT_OBJ_IS_AT_LOCATION,     &W, &o, 7, 0);
    ops_focus(&o, 200); check(SCT_OBJ_HAS_REPUTATION,    &W, &o, 7, 1);
    ops_focus(&o, 201); check(SCT_OBJ_HAS_REPUTATION,    &W, &o, 7, 0);

    /* 22 dead + 23 max followers (hero 3/3; empty cap 0 = uncapped) */
    check(SCT_OBJ_IS_DEAD, &W, &o, 7, 1);
    check(SCT_OBJ_IS_DEAD, &W, &o, 8, 0);
    check(SCT_OBJ_HAS_MAX_FOLLOWERS, &W, &o, 7, 1);
    check(SCT_OBJ_HAS_MAX_FOLLOWERS, &W, &o, 8, 0);

    /* 24-27 capability/dialog bits */
    check(SCT_OBJ_CAN_OPEN_CONTAINER, &W, &o, 7, 1); check(SCT_OBJ_CAN_OPEN_CONTAINER, &W, &o, 8, 0);
    check(SCT_OBJ_HAS_SURRENDERED,    &W, &o, 7, 1); check(SCT_OBJ_HAS_SURRENDERED,    &W, &o, 8, 0);
    check(SCT_OBJ_IS_IN_DIALOG,       &W, &o, 7, 1); check(SCT_OBJ_IS_IN_DIALOG,       &W, &o, 8, 0);
    check(SCT_OBJ_IS_SWITCHED_OFF,    &W, &o, 7, 1); check(SCT_OBJ_IS_SWITCHED_OFF,    &W, &o, 8, 0);

    /* 28/29 see/hear: hero sees+hears object 8, not the absent 9... wait,
     * 9 exists (mate). Use handle 10 (absent) for the false case. */
    ops_focus(&o, 8);  check(SCT_OBJ_CAN_SEE_OBJ,   &W, &o, 7, 1);
    ops_focus(&o, 10); check(SCT_OBJ_CAN_SEE_OBJ,   &W, &o, 7, 0);
    ops_focus(&o, 8);  check(SCT_OBJ_CAN_HEAR_OBJ,  &W, &o, 7, 1);
    ops_focus(&o, 10); check(SCT_OBJ_CAN_HEAR_OBJ,  &W, &o, 7, 0);

    /* 30/31 invulnerable + in combat */
    check(SCT_OBJ_IS_INVULNERABLE, &W, &o, 7, 1); check(SCT_OBJ_IS_INVULNERABLE, &W, &o, 8, 0);
    check(SCT_OBJ_IS_IN_COMBAT,    &W, &o, 7, 1); check(SCT_OBJ_IS_IN_COMBAT,    &W, &o, 8, 0);

    /* 34 within range: hero (3,4) vs mate 9 (6,8) -> distance 5 */
    memset(&o, 0, sizeof o);
    o.type[0] = SFO_ATTACHEE; o.type[1] = SVT_NUMBER; o.type[2] = SVT_NUMBER;
    o.value[1] = 9; o.value[2] = 5; check(SCT_OBJ_WITHIN_RANGE, &W, &o, 7, 1);
    o.value[2] = 4;                 check(SCT_OBJ_WITHIN_RANGE, &W, &o, 7, 0);
    o.value[2] = -1;                check(SCT_OBJ_WITHIN_RANGE, &W, &o, 7, 0);
    /* overflow safety: extreme int32 tiles must decide without UB (the
     * pre-commit gate's P2: |dx| beyond r short-circuits before squaring) */
    {
        arc_cond_obj *h7 = arc_cond_add_object(&W, 7);
        arc_cond_obj *m9 = arc_cond_add_object(&W, 9);
        EXPECT(h7 && m9);
        int32_t sx = h7->tile_x, sy = h7->tile_y;
        h7->tile_x = INT32_MIN; h7->tile_y = INT32_MIN;
        m9->tile_x = INT32_MAX; m9->tile_y = INT32_MAX;
        o.value[2] = INT32_MAX; check(SCT_OBJ_WITHIN_RANGE, &W, &o, 7, 0);
        h7->tile_x = sx; h7->tile_y = sy;
        m9->tile_x = 6;     m9->tile_y = 8;
        o.value[2] = 5;     check(SCT_OBJ_WITHIN_RANGE, &W, &o, 7, 1);
    }

    /* 35 spell influence: hero under 61 */
    ops_focus(&o, 61); check(SCT_OBJ_IS_INFLUENCED_BY_SPELL, &W, &o, 7, 1);
    ops_focus(&o, 62); check(SCT_OBJ_IS_INFLUENCED_BY_SPELL, &W, &o, 7, 0);

    /* 36-39 open/animal/undead/jilted */
    check(SCT_OBJ_IS_OPEN,   &W, &o, 7, 1); check(SCT_OBJ_IS_OPEN,   &W, &o, 8, 0);
    check(SCT_OBJ_IS_ANIMAL, &W, &o, 7, 1); check(SCT_OBJ_IS_ANIMAL, &W, &o, 8, 0);
    check(SCT_OBJ_IS_UNDEAD, &W, &o, 7, 1); check(SCT_OBJ_IS_UNDEAD, &W, &o, 8, 0);
    check(SCT_OBJ_JILTED,    &W, &o, 7, 1); check(SCT_OBJ_JILTED,    &W, &o, 8, 0);

    /* 42 busted */
    check(SCT_OBJ_IS_BUSTED, &W, &o, 7, 1); check(SCT_OBJ_IS_BUSTED, &W, &o, 8, 0);

    /* 45 sector blocked: W blocks 3 */
    memset(&o, 0, sizeof o);
    o.value[0] = 3; check(SCT_SECTOR_IS_BLOCKED, &W, &o, 7, 1);
    o.value[0] = 4; check(SCT_SECTOR_IS_BLOCKED, &W, &o, 7, 0);
    o.value[0] = 3; check(SCT_SECTOR_IS_BLOCKED, &E, &o, 7, 0);

    /* 44 can open portal */
    ops_focus(&o, 0);
    check(SCT_CAN_OPEN_PORTAL, &W, &o, 7, 1); check(SCT_CAN_OPEN_PORTAL, &W, &o, 8, 0);

    /* 46 monstergen */
    check(SCT_MONSTERGEN_DISABLED, &W, &o, 7, 1);
    check(SCT_MONSTERGEN_DISABLED, &E, &o, 7, 0);

    /* 47 identified */
    check(SCT_IDENTIFIED, &W, &o, 7, 1); check(SCT_IDENTIFIED, &W, &o, 8, 0);

    /* 48 knows spell 71 / 49 mastered college 3 */
    ops_focus(&o, 71); check(SCT_KNOWS_SPELL, &W, &o, 7, 1);
    ops_focus(&o, 72); check(SCT_KNOWS_SPELL, &W, &o, 7, 0);
    ops_focus(&o, 3);  check(SCT_MASTERED_SPELL_COLLEGE, &W, &o, 7, 1);
    ops_focus(&o, 4);  check(SCT_MASTERED_SPELL_COLLEGE, &W, &o, 7, 0);

    /* 50 rewield pass */
    check(SCT_ITEMS_ARE_BEING_REWIELDED, &W, &o, 7, 1);
    check(SCT_ITEMS_ARE_BEING_REWIELDED, &E, &o, 7, 0);

    /* 51/52 prowling + waiting */
    check(SCT_PROWLING,          &W, &o, 7, 1); check(SCT_PROWLING,          &W, &o, 8, 0);
    check(SCT_WAITING_FOR_LEADER, &W, &o, 7, 1); check(SCT_WAITING_FOR_LEADER, &W, &o, 8, 0);

    /* missing object: fail-closed FALSE for an object condition */
    ops_focus(&o, 100);
    check(SCT_HAS_GOLD, &W, &o, 99, 0);
    /* unknown opcode: not handled */
    {
        int out = -1;
        arc_vm_call c = mkcall(SCT_COUNT, &o, 7);
        EXPECT(arc_cond_eval(&c, &W, &out) == 0);
    }
    /* coverage gate: unmarked state groups stay UNANSWERED (fail-closed),
     * never answered FALSE from missing data (ARC-05 gate finding) */
    {
        arc_cond_world u;
        arc_cond_world_init(&u);
        u.hour = 12;
        u.coverage = ARC_CWC_TIME;
        int out = -1;
        arc_vm_call c = mkcall(SCT_DAYTIME, &o, 7);
        EXPECT(arc_cond_eval(&c, &u, &out) == 1 && out == 1);
        c = mkcall(SCT_OBJ_IS_DEAD, &o, 7); out = -1;
        EXPECT(arc_cond_eval(&c, &u, &out) == 0);        /* OBJECTS unmarked */
        c = mkcall(SCT_OBJ_WITHIN_RANGE, &o, 7); out = -1;
        EXPECT(arc_cond_eval(&c, &u, &out) == 0);        /* POSITIONS missing */
        u.coverage = ARC_CWC_OBJECTS;                    /* positions absent  */
        c = mkcall(SCT_OBJ_WITHIN_RANGE, &o, 7); out = -1;
        EXPECT(arc_cond_eval(&c, &u, &out) == 0);
        c = mkcall(SCT_MONSTERGEN_DISABLED, &o, 7); out = -1;
        EXPECT(arc_cond_eval(&c, &u, &out) == 0);        /* WORLD unmarked    */
    }
}

/* --- end-to-end: no §5.1 condition halts once a world view is bound --------- */

static int e2e_last_msg;

static void e2e_print(void *u, int32_t msg) { (void)u; e2e_last_msg = (int)msg; }

static int e2e_eval_cond(void *u, const arc_vm_call *call, int *out)
{
    (void)u;
    return arc_cond_eval(call, &W, out);   /* the campaign's ARC-05 wiring  */
}

static int e2e_get_lflag(void *u, int32_t i) { (void)u; return h_get_lflag(u, i); }
static int e2e_get_gflag(void *u, int32_t i) { (void)u; return h_get_gflag(u, i); }

static void e2e_sweep(void)
{
    for (int32_t sct = 0; sct < SCT_COUNT; sct++) {
        if (sct == SCT_PC_QUEST_STATE || sct == SCT_GLOBAL_QUEST_STATE ||
            sct == SCT_RUMOR_KNOWN    || sct == SCT_RUMOR_QUELLED) {
            continue;   /* quest-store owned: covered by the quest tests    */
        }
        /* entry at attachment point 0: condition sct, then PrintLine(1),
         * else PrintLine(2). Focus slot 0 = Attachee (fire arg 7). */
        uint8_t buf[4096];
        size_t n = 0;
        uint32_t zero = 0;
        memcpy(buf + n, &zero, 4); n += 4;
        memcpy(buf + n, &zero, 4); n += 4;
        memset(buf + n, 0, 40); n += 40;
        uint32_t flags = 0;
        memcpy(buf + n, &flags, 4); n += 4;
        int32_t one = 1;
        memcpy(buf + n, &one, 4); n += 4;
        memcpy(buf + n, &one, 4); n += 4;
        int32_t zeroi = 0;
        memcpy(buf + n, &zeroi, 4); n += 4;

        int32_t ct = sct;
        memcpy(buf + n, &ct, 4); n += 4;
        uint8_t cot[8] = {0}; int32_t cov[8] = {0};
        cot[0] = SFO_ATTACHEE; cot[1] = SVT_NUMBER;
        cov[1] = 100;                       /* generic arg: hero satisfies  */
        if (sct == SCT_EQ || sct == SCT_LE) {
            cot[0] = SVT_NUMBER; cov[0] = 5; cov[1] = 5;
        } else if (sct == SCT_LOCAL_FLAG || sct == SCT_GLOBAL_FLAG ||
                   sct == SCT_SECTOR_IS_BLOCKED) {
            cot[0] = SVT_NUMBER; cov[0] = (sct == SCT_GLOBAL_FLAG) ? 3 : 2;
            if (sct == SCT_SECTOR_IS_BLOCKED) { cov[0] = 3; }
        } else if (sct == SCT_TRUE) {
            cot[0] = 0; cot[1] = 0; cov[1] = 0;
        } else if (sct == SCT_OBJ_WITHIN_RANGE) {
            cot[2] = SVT_NUMBER; cov[1] = 9; cov[2] = 5;
        }
        memcpy(buf + n, cot, 8); n += 8;
        memcpy(buf + n, cov, 32); n += 32;

        for (int branch = 0; branch < 2; branch++) {
            int32_t at = (branch == 0) ? SAT_PRINT_LINE : SAT_PRINT_LINE;
            memcpy(buf + n, &at, 4); n += 4;
            uint8_t aot[8] = {0}; int32_t aov[8] = {0};
            aot[0] = SVT_NUMBER; aov[0] = (branch == 0) ? 1 : 2;
            memcpy(buf + n, aot, 8); n += 8;
            memcpy(buf + n, aov, 32); n += 32;
        }

        arc_scr *scr = NULL;
        if (arc_scr_parse(buf, n, &scr) != ARC_SCR_OK) {
            printf("FAIL e2e build sct=%d\n", (int)sct);
            fails++;
            continue;
        }

        arc_vm_host h;
        memset(&h, 0, sizeof h);
        h.get_local_flag = e2e_get_lflag;
        h.get_global_flag = e2e_get_gflag;
        h.print_line = e2e_print;
        h.eval_condition = e2e_eval_cond;

        arc_vm vm;
        arc_vm_init(&vm, scr, &h);
        e2e_last_msg = 0;
        arc_vm_result r = arc_vm_fire(&vm, 0 /* sap 0 */, 0, 7 /* attachee=hero */);
        EXPECT(r.fired == 1);
        EXPECT(r.halted == 0);              /* ARC-05: no unresolved halt    */
        EXPECT(e2e_last_msg == 1 || e2e_last_msg == 2);  /* a branch ran    */
        arc_scr_free(scr);
    }
}

int main(void)
{
    worlds_init();
    direct_cases();
    e2e_sweep();
    if (fails == 0) { printf("scr_cond: all 53 SCT conditions OK\n"); return 0; }
    printf("scr_cond: %d FAILURES\n", fails);
    return 1;
}
