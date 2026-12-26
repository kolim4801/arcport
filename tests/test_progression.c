/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-02 (Audit #9) ctests: cumulative XP ladder + no-heal derived pools.
 * Clean-room: every threshold below is pinned from docs/spec facts only
 * (quests.md `xp_quest`/GiveQuestXp 63, combat.md `xp_critter` + fatigue as
 * a second pool, uap-layout.md T-UAP-6 caps-are-data) — the ladder derivation
 * lives in src/game/progression.c. No game data, no decompiler output. */
#include "game/progression.h"

#include <stdio.h>
#include <string.h>

static int fails = 0;
#define EXPECT(cond) do { if (!(cond)) { fails++; \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* 1. Cumulative ladder: threshold(L) = xp_step/2 * (L-1)*L (step 1000).
 * Replaces the former linear placeholder `xp >= level*1000`. */
static void t_xp_curve_thresholds(void)
{
    arc_prog_rules r;
    arc_prog_rules_init(&r);
    EXPECT(r.xp_step == ARC_PROG_XP_STEP_DEFAULT);
    EXPECT(r.bonus_cp_every == 0);
    EXPECT(arc_prog_xp_for_level(&r, 1)  == 0);
    EXPECT(arc_prog_xp_for_level(&r, 2)  == 1000);
    EXPECT(arc_prog_xp_for_level(&r, 3)  == 3000);
    EXPECT(arc_prog_xp_for_level(&r, 4)  == 6000);
    EXPECT(arc_prog_xp_for_level(&r, 5)  == 10000);
    EXPECT(arc_prog_xp_for_level(&r, 10) == 45000);
    EXPECT(arc_prog_xp_for_level(&r, 51) == 1275000);
    /* strictly increasing for any level an int32 XP pool can reach: no
     * threshold collision, no skippable level (T-UAP-6: no baked cap). */
    for (int l = 1; l < 2000; l++) {
        int64_t a = arc_prog_xp_for_level(&r, l);
        int64_t b = arc_prog_xp_for_level(&r, l + 1);
        EXPECT(b > a);
        if (b > INT32_MAX) break;   /* beyond any int32 xp pool            */
    }
    /* fail-closed inputs incl. the arithmetic fence (int64 overflow guard) */
    EXPECT(arc_prog_xp_for_level(&r, 0)  == -1);
    EXPECT(arc_prog_xp_for_level(&r, -3) == -1);
    EXPECT(arc_prog_xp_for_level(NULL, 2) == -1);
    EXPECT(arc_prog_xp_for_level(&r, INT32_MAX) == -1);
    int32_t xcap = INT32_MAX, lcap = INT32_MAX, ccap = 0;
    EXPECT(arc_prog_gain_xp(&r, 1000, &xcap, &lcap, &ccap, 1) == 0);
    EXPECT(lcap == INT32_MAX);           /* fenced: no ladder, no overflow */

    /* gate saturation: a rules xp_step at INT32_MAX must not overflow the
     * int64 threshold product — it saturates to INT64_MAX (unreachable for
     * any int32 XP pool) instead of UB. */
    r.xp_step = INT32_MAX;
    EXPECT(arc_prog_xp_for_level(&r, 2) == (int64_t)INT32_MAX);
    EXPECT(arc_prog_xp_for_level(&r, 3) == (int64_t)INT32_MAX * 3);
    EXPECT(arc_prog_xp_for_level(&r, 1000000) == INT64_MAX);
}

/* 2. Award + level-up ladder: 2000 XP is level 2 (the placeholder promoted
 * to 3 at 2000 — the exact regression ARC-02 pins); multi-threshold awards
 * grant one char point per level; negative gain is a no-op. */
static void t_gain_xp_ladder(void)
{
    arc_prog_rules r;
    arc_prog_rules_init(&r);
    int32_t xp = 0, level = 1, cp = 0;
    EXPECT(arc_prog_gain_xp(&r, 999, &xp, &level, &cp, 1) == 0);
    EXPECT(xp == 999 && level == 1 && cp == 0);
    EXPECT(arc_prog_gain_xp(&r, 1, &xp, &level, &cp, 1) == 1);    /* L2 @1000  */
    EXPECT(xp == 1000 && level == 2 && cp == 1);
    EXPECT(arc_prog_gain_xp(&r, 2000, &xp, &level, &cp, 1) == 1); /* L3 @3000  */
    EXPECT(xp == 3000 && level == 3 && cp == 2);

    /* placeholder regression pin: from fresh, 2000 XP => level 2, never 3 */
    int32_t x2 = 0, l2 = 1, c2 = 0;
    EXPECT(arc_prog_gain_xp(&r, 2000, &x2, &l2, &c2, 1) == 1);
    EXPECT(x2 == 2000 && l2 == 2 && c2 == 1);

    /* one big award crossing several thresholds: 0 -> 6000 XP = level 4 */
    int32_t x3 = 0, l3 = 1, c3 = 0;
    EXPECT(arc_prog_gain_xp(&r, 6000, &x3, &l3, &c3, 1) == 3);
    EXPECT(x3 == 6000 && l3 == 4 && c3 == 3);

    /* negative gain neither awards XP nor levels; NULL args fail at 0 */
    EXPECT(arc_prog_gain_xp(&r, -50, &x3, &l3, &c3, 1) == 0);
    EXPECT(x3 == 6000 && l3 == 4 && c3 == 3);
    EXPECT(arc_prog_gain_xp(&r, 10, NULL, &l3, &c3, 1) == 0);

    /* gate CP clamp: cp_per_level is rules data; near the int32 ceiling the
     * award clamps instead of a signed overflow */
    int32_t x4 = 0, l4 = 1, c4 = INT32_MAX - 1;
    EXPECT(arc_prog_gain_xp(&r, 2000, &x4, &l4, &c4, 5) == 1);
    EXPECT(c4 == INT32_MAX);
}

static void t_bonus_cp(void)
{
    arc_prog_rules r;
    arc_prog_rules_init(&r);
    r.bonus_cp_every = 5;

    int32_t xp = 0, level = 1, cp = 0;
    EXPECT(arc_prog_gain_xp(&r, 10000, &xp, &level, &cp, 1) == 4);
    EXPECT(level == 5 && cp == 5);

    xp = 0;
    level = 1;
    cp = 0;
    EXPECT(arc_prog_gain_xp(&r, 45000, &xp, &level, &cp, 1) == 9);
    EXPECT(level == 10 && cp == 11);

    xp = 6000;
    level = 4;
    cp = INT32_MAX - 1;
    EXPECT(arc_prog_gain_xp(&r, 4000, &xp, &level, &cp, 1) == 1);
    EXPECT(level == 5 && cp == INT32_MAX);
}

/* 3. Derived maxima: hp = base + ST + CN, fatigue = base + CN + WP. */
static void t_derive_maxima(void)
{
    arc_prog_rules r;
    arc_prog_rules_init(&r);
    int32_t stats[8] = {8, 8, 8, 8, 8, 8, 8, 8};   /* ST,CN,DX,BE,IN,WP,PE,CH */
    int32_t hp = 0, ft = 0;
    arc_prog_derive_maxima(&r, stats, &hp, &ft);
    EXPECT(hp == ARC_PROG_HP_BASE_DEFAULT + 16);
    EXPECT(ft == ARC_PROG_FT_BASE_DEFAULT + 16);
    stats[ARC_PROG_STAT_CN] = 20;
    arc_prog_derive_maxima(&r, stats, &hp, &ft);
    EXPECT(hp == ARC_PROG_HP_BASE_DEFAULT + 28);
    EXPECT(ft == ARC_PROG_FT_BASE_DEFAULT + 28);
    /* NULL safety: no crash, no write */
    arc_prog_derive_maxima(&r, stats, NULL, &ft);
    arc_prog_derive_maxima(NULL, stats, &hp, &ft);
}

/* 4. ARC-02 no-heal invariant: a stat edit re-derives the maxima but NEVER
 * sets current = max. Wounded/exhausted characters stay so; the current
 * pool only tracks the max delta (up: +delta, down: clamp). */
static void t_no_heal_on_stat_edit(void)
{
    arc_prog_rules r;
    arc_prog_rules_init(&r);
    int32_t stats[8] = {8, 8, 8, 8, 8, 8, 8, 8};
    int32_t hp = 0, mhp = 0, ft = 0, mft = 0;
    arc_prog_derive_maxima(&r, stats, &mhp, &mft);
    hp = mhp;
    ft = mft;                          /* creation: legitimately full        */
    hp -= 20;                          /* wounded (36 -> 16)                 */
    ft -= 10;                          /* exhausted (36 -> 26)               */
    EXPECT(hp == 16 && ft == 26);

    /* stat RAISE (+2 CN): max +2, current +2 — still wounded, NOT healed */
    stats[ARC_PROG_STAT_CN] += 2;
    arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    EXPECT(mhp == 38 && hp == 18);     /* +2 max, +2 current                 */
    EXPECT(hp < mhp);                  /* the invariant: never fully healed  */
    EXPECT(mft == 38 && ft == 28);
    EXPECT(ft < mft);

    /* stat LOWER (-2 CN, back to 8): max shrinks and the current follows
     * back down — the DEFICIT (20/10) is what stays, not the raw current
     * (keeping current on a lower + following on a raise was exactly the
     * pump-to-full-heal exploit the gate flagged). */
    stats[ARC_PROG_STAT_CN] -= 2;
    arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    EXPECT(mhp == 36 && hp == 16);
    EXPECT(mft == 36 && ft == 26);

    /* extreme shrink (stats zeroed): max collapses to the bases; the wound
     * DEFICIT carries over — hp lands at 0 (deficit 20 >= max 20), fatigue
     * keeps its deficit (20 - 10 = 10). Never negative, never resurrected. */
    int32_t zero[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    arc_prog_apply_derived(&r, zero, &hp, &mhp, &ft, &mft);
    EXPECT(mhp == ARC_PROG_HP_BASE_DEFAULT && hp == 0);
    EXPECT(mft == ARC_PROG_FT_BASE_DEFAULT && ft == 10);

    /* gate anti-exploit: pumping a stat down/up must heal NOTHING — the
     * deficit is invariant, so N cycles leave both pools untouched. */
    stats[ARC_PROG_STAT_CN] = 8;
    arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    hp = mhp - 9;                     /* fresh wound: deficit 9               */
    ft = mft - 5;
    for (int i = 0; i < 10; i++) {
        stats[ARC_PROG_STAT_CN] += 2;
        arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
        stats[ARC_PROG_STAT_CN] -= 2;
        arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    }
    EXPECT(hp == mhp - 9 && ft == mft - 5);

    /* gate: a downed pool (0) is never lifted above 0 by a stat raise      */
    hp = 0;
    stats[ARC_PROG_STAT_CN] += 4;
    arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    EXPECT(hp == 0);
    stats[ARC_PROG_STAT_CN] -= 4;
    arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    EXPECT(hp == 0);

    /* a fully healed character stays exactly at max across an edit       */
    int32_t full_hp = mhp, full_ft = mft;
    stats[ARC_PROG_STAT_CN] = 8;
    arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    EXPECT(full_hp <= mhp && full_ft <= mft);   /* no max loss on re-derive */
    hp = mhp;
    ft = mft;
    arc_prog_apply_derived(&r, stats, &hp, &mhp, &ft, &mft);
    EXPECT(hp == mhp && ft == mft);              /* idempotent at full       */

    /* NULL safety */
    arc_prog_apply_derived(&r, stats, NULL, &mhp, &ft, &mft);
    arc_prog_apply_derived(NULL, stats, &hp, &mhp, &ft, &mft);
}

static void t_xp_table_and_level_pools(void)
{
    int32_t tbl[6];
    memset(tbl, 0, sizeof tbl);
    tbl[1] = 0;
    tbl[2] = 2100;
    tbl[3] = 4600;
    tbl[4] = 7700;
    tbl[5] = 11400;

    arc_prog_rules r;
    arc_prog_rules_init(&r);
    r.hp_base = 14;
    r.fatigue_base = 14;
    r.xp_table = tbl;
    r.xp_table_len = 6;
    r.hp_per_level = 4;
    r.fatigue_per_level = 4;

    EXPECT(arc_prog_xp_for_level(&r, 1) == 0);
    EXPECT(arc_prog_xp_for_level(&r, 2) == 2100);
    EXPECT(arc_prog_xp_for_level(&r, 3) == 4600);
    EXPECT(arc_prog_xp_for_level(&r, 4) == 7700);
    EXPECT(arc_prog_xp_for_level(&r, 5) == 11400);
    /* Monotonic extrapolation above table top: step = 11400 - 7700 = 3700 */
    EXPECT(arc_prog_xp_for_level(&r, 6) == 15100);

    int32_t stats[8] = { 8, 8, 8, 8, 8, 8, 8, 8 };
    int32_t mhp = 0, mft = 0;
    arc_prog_derive_maxima_for_level(&r, stats, 1, &mhp, &mft);
    EXPECT(mhp == 30 && mft == 30);
    arc_prog_derive_maxima_for_level(&r, stats, 3, &mhp, &mft);
    EXPECT(mhp == 38 && mft == 38);

    /* Leveling from 1 to 3 preserves wound deficit (no-heal invariant) */
    int32_t xp = 0, lv = 1, cp = 5;
    int32_t cur_hp = 30, cur_mhp = 30, cur_ft = 30, cur_mft = 30;
    cur_hp -= 5;
    EXPECT(arc_prog_gain_xp(&r, 4600, &xp, &lv, &cp, 1) == 2);
    EXPECT(lv == 3 && cp == 7);
    arc_prog_apply_derived_for_level(&r, stats, lv, &cur_hp, &cur_mhp, &cur_ft, &cur_mft);
    EXPECT(cur_mhp == 38 && cur_hp == 33);
    EXPECT(cur_mft == 38 && cur_ft == 38);

    const int32_t gap_tbl[] = { 0, 0, 2100, 4600, 0, 12000 };
    r.xp_table = gap_tbl;
    EXPECT(arc_prog_xp_for_level(&r, 4) == 8300);
    EXPECT(arc_prog_xp_for_level(&r, 5) == 12000);
    EXPECT(arc_prog_xp_for_level(&r, 6) == 15700);
    for (int l = 1; l < 6; l++) {
        int64_t a = arc_prog_xp_for_level(&r, l);
        int64_t b = arc_prog_xp_for_level(&r, l + 1);
        EXPECT(b > a);
    }

    const int32_t tight_gap[] = { 0, 0, 2100, 10000, 0, 12000 };
    r.xp_table = tight_gap;
    r.xp_table_len = 6;
    EXPECT(arc_prog_xp_for_level(&r, 4) == 11000);
    EXPECT(arc_prog_xp_for_level(&r, 5) == 12000);
    EXPECT(arc_prog_xp_for_level(&r, 6) == 13000);

    const int32_t multi_gap[] = { 0, 0, 2100, 10000, 0, 0, 13000 };
    r.xp_table = multi_gap;
    r.xp_table_len = 7;
    EXPECT(arc_prog_xp_for_level(&r, 4) == 11000);
    EXPECT(arc_prog_xp_for_level(&r, 5) == 12000);
    EXPECT(arc_prog_xp_for_level(&r, 6) == 13000);
    EXPECT(arc_prog_xp_for_level(&r, 7) == 14000);
    for (int l = 1; l < 7; l++) {
        EXPECT(arc_prog_xp_for_level(&r, l + 1) > arc_prog_xp_for_level(&r, l));
    }
}

int main(void)
{
    t_xp_curve_thresholds();
    t_gain_xp_ladder();
    t_bonus_cp();
    t_derive_maxima();
    t_no_heal_on_stat_edit();
    t_xp_table_and_level_pools();
    if (fails) { printf("test_progression: %d FAILED\n", fails); return 1; }
    printf("test_progression: OK\n");
    return 0;
}
