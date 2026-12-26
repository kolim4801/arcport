/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-02 (Audit #9): PC progression ladder & derived pools.
 *
 * Derivation (clean-room, facts only — no game data, LEGAL §3):
 * - docs/spec/quests.md §2.1 + §16: quest XP *awards* are Rules data
 *   (`Rules\xp_quest.mes`, 50 entries, SA-15) and `GiveQuestXp (63)` is a
 *   separate action from any state write; docs/spec/combat.md §2: kill XP
 *   awards come from `Rules\xp_critter.mes`. Award tables are DATA — the
 *   LEVEL LADDER itself is engine progression and lives here.
 * - docs/spec/uap-layout.md §6 + the "Level cap 100" row (T-UAP-6): the level
 *   cap (vanilla 50 / UAP 100) is Rules data; the engine bakes NO cap. This
 *   ladder is pure thresholds with no baked maximum.
 * - Ladder shape (original rules, the community-documented facts channel the
 *   specs cite): advancing level L -> L+1 costs xp_step * L additional XP,
 *   so the cumulative threshold to REACH level L is
 *       threshold(L) = xp_step/2 * (L-1)*L   (xp_step = 1000:
 *       L1=0, L2=1000, L3=3000, L4=6000, L5=10000, L10=45000, L51=1275000).
 *   This replaces the former linear placeholder `xp >= level*1000`
 *   (1000/2000/3000...) which undershot every level >= 3: 2000 XP used to
 *   mean level 3, correctly it is level 2 (needs 3000 for 3).
 * - Derived pools: max HP = base + ST + CN, max fatigue = base + CN + WP
 *   (combat.md §11 pins fatigue as a second, separately-healed pool; the
 *   stat order is the character screen's ST..CH). Base 20 and weight 1 are
 *   the synthetic rules defaults here — measured Rules numbers land with
 *   B-075 as config data, exactly like the combat core's curves.
 * - Where the VFS/format layer provides a `.pro` record, object HP already
 *   flows from the prototype body (objfield bit 26 `hp_pts`) — the PC pregen
 *   and background characters have no `.pro`, so their pools derive from the
 *   stats record through this same module (single source of truth).
 */
#include "game/progression.h"

#include <stddef.h>

void arc_prog_rules_init(arc_prog_rules *r)
{
    if (!r) return;
    r->xp_step           = ARC_PROG_XP_STEP_DEFAULT;
    r->hp_base           = ARC_PROG_HP_BASE_DEFAULT;
    r->fatigue_base      = ARC_PROG_FT_BASE_DEFAULT;
    r->xp_table          = NULL;
    r->xp_table_len      = 0;
    r->hp_per_level      = 0;
    r->fatigue_per_level = 0;
    r->bonus_cp_every    = 0;
}

/* Level bound: any level an int32 XP pool can express is far below this;
 * capping at 1e6 keeps the int64 threshold product <= ~5e14 (no overflow)
 * and guards *level+1 in the ladder. Fail-closed above it (T-UAP-6: real
 * caps are Rules data — this is an arithmetic sanity fence, not a game cap).*/
#define ARC_PROG_LEVEL_MAX 1000000

int64_t arc_prog_xp_for_level(const arc_prog_rules *r, int level)
{
    if (!r || r->xp_step <= 0 || level < 1 || level > ARC_PROG_LEVEL_MAX) return -1;
    if (r->xp_table && r->xp_table_len > 2 && r->xp_table[2] > 0) {
        if (level == 1) return 0;
        int limit = (level < r->xp_table_len) ? level : (r->xp_table_len - 1);
        int64_t cur = (int64_t)r->xp_table[2];
        int64_t step = (cur > (int64_t)r->xp_step) ? cur : (int64_t)r->xp_step;
        for (int i = 3; i <= limit; i++) {
            int64_t v = (int64_t)r->xp_table[i];
            if (v > cur) {
                step = v - cur;
                if (step < r->xp_step) step = r->xp_step;
                cur = v;
            } else {
                /* Leave room for every level up to the next reachable threshold. */
                int k;
                for (k = i + 1; k < r->xp_table_len; k++) {
                    int64_t next = (int64_t)r->xp_table[k];
                    if (next > cur && next - cur >= (int64_t)(k - i + 1)) break;
                }
                if (k < r->xp_table_len) {
                    int64_t gstep = ((int64_t)r->xp_table[k] - cur) / (int64_t)(k - i + 1);
                    if (gstep < 1) gstep = 1;
                    cur += gstep;
                    continue;
                }
                if (step > INT64_MAX - cur) return INT64_MAX;
                cur += step;
            }
        }
        if (level > limit) {
            int64_t extra = (int64_t)(level - limit);
            if (extra > (INT64_MAX - cur) / step) return INT64_MAX;
            cur += extra * step;
        }
        return cur;
    }
    int64_t l = level;
    /* threshold(L) = xp_step * (L-1)*L/2. (L-1)*L is always even, so the
     * triangular number tri = (L-1)*L/2 is exact (and tiny: <= ~5e14 under
     * the level fence). Gate fix: a CONFIGURABLE xp_step (up to INT32_MAX)
     * could still push step*tri past INT64_MAX — that would be UB. Saturate
     * to INT64_MAX instead; such a threshold is unreachable for any int32
     * XP pool either way. */
    int64_t tri = (l - 1) * l / 2;
    if (tri != 0 && (int64_t)r->xp_step > INT64_MAX / tri) return INT64_MAX;
    return (int64_t)r->xp_step * tri;
}

int arc_prog_gain_xp(const arc_prog_rules *r, int32_t gain,
                     int32_t *xp, int32_t *level, int32_t *char_points,
                     int32_t cp_per_level)
{
    if (!r || !xp || !level || !char_points || *level < 1) return 0;
    if (*level >= ARC_PROG_LEVEL_MAX) return 0;   /* arithmetic fence only  */
    if (gain > 0) {
        int64_t nxp = (int64_t)*xp + gain;
        if (nxp > INT32_MAX) nxp = INT32_MAX;
        *xp = (int32_t)nxp;
    }
    int gained = 0;
    int64_t next = arc_prog_xp_for_level(r, *level + 1);
    while (next >= 0 && *xp >= next) {
        (*level)++;
        /* clamp the CP award instead of overflowing: cp_per_level is
         * caller-supplied and may push the pool past INT32_MAX */
        if (cp_per_level > 0) {
            if (*char_points <= INT32_MAX - cp_per_level) *char_points += cp_per_level;
            else *char_points = INT32_MAX;
        }
        if (r->bonus_cp_every > 0 && (*level % r->bonus_cp_every) == 0 &&
            *char_points < INT32_MAX) {
            (*char_points)++;
        }
        gained++;
        int64_t nn = arc_prog_xp_for_level(r, *level + 1);
        if (nn <= next) break;   /* defensive: non-increasing threshold      */
        next = nn;
    }
    return gained;
}

void arc_prog_derive_maxima_for_level(const arc_prog_rules *r,
                                      const int32_t stats[8], int level,
                                      int32_t *max_hp, int32_t *max_fatigue)
{
    if (!r || !stats || !max_hp || !max_fatigue) return;
    int32_t st = stats[ARC_PROG_STAT_ST] > 0 ? stats[ARC_PROG_STAT_ST] : 0;
    int32_t cn = stats[ARC_PROG_STAT_CN] > 0 ? stats[ARC_PROG_STAT_CN] : 0;
    int32_t wp = stats[ARC_PROG_STAT_WP] > 0 ? stats[ARC_PROG_STAT_WP] : 0;
    int64_t lv_bonus = (level > 1) ? (int64_t)(level - 1) : 0;
    int64_t hp = (int64_t)r->hp_base
               + (int64_t)st * ARC_PROG_W_HP_ST
               + (int64_t)cn * ARC_PROG_W_HP_CN
               + lv_bonus * (int64_t)r->hp_per_level;
    int64_t ft = (int64_t)r->fatigue_base
               + (int64_t)cn * ARC_PROG_W_FT_CN
               + (int64_t)wp * ARC_PROG_W_FT_WP
               + lv_bonus * (int64_t)r->fatigue_per_level;
    if (hp < 1) hp = 1;
    if (ft < 1) ft = 1;
    if (hp > INT32_MAX) hp = INT32_MAX;
    if (ft > INT32_MAX) ft = INT32_MAX;
    *max_hp      = (int32_t)hp;
    *max_fatigue = (int32_t)ft;
}

void arc_prog_derive_maxima(const arc_prog_rules *r, const int32_t stats[8],
                            int32_t *max_hp, int32_t *max_fatigue)
{
    arc_prog_derive_maxima_for_level(r, stats, 1, max_hp, max_fatigue);
}

void arc_prog_apply_derived_for_level(const arc_prog_rules *r,
                                      const int32_t stats[8], int level,
                                      int32_t *hp, int32_t *max_hp,
                                      int32_t *fatigue, int32_t *max_fatigue)
{
    if (!r || !stats || !hp || !max_hp || !fatigue || !max_fatigue) return;
    /* ARC-02 no-heal invariant (gate-hardened): what survives a stat edit is
     * the WOUND DEFICIT (max - current), not the raw current value. The old
     * delta-tracking model could be pumped — lower a stat, raise it again,
     * repeat: each cycle healed for free up to full, and raising a stat on
     * a downed (0) pool resurrected it. Deficit carry-over closes both:
     * max up -> current follows with the SAME deficit, max down -> deficit
     * may exceed the max and the pool lands at 0 (never negative), and a
     * pool at 0 stays at 0. Never current = max by side effect. */
    int64_t def_hp = (int64_t)*max_hp - *hp;
    int64_t def_ft = (int64_t)*max_fatigue - *fatigue;
    if (def_hp < 0) def_hp = 0;      /* inconsistent input: treat as unwounded */
    if (def_ft < 0) def_ft = 0;
    int32_t new_max_hp = 0, new_max_ft = 0;
    arc_prog_derive_maxima_for_level(r, stats, level, &new_max_hp, &new_max_ft);
    int64_t nhp = (int64_t)new_max_hp - def_hp;
    int64_t nft = (int64_t)new_max_ft - def_ft;
    if (nhp < 0) nhp = 0;
    if (nft < 0) nft = 0;
    if (*hp <= 0)      nhp = 0;      /* downed pool: a stat edit never lifts it */
    if (*fatigue <= 0) nft = 0;
    *hp           = (int32_t)nhp;
    *fatigue      = (int32_t)nft;
    *max_hp       = new_max_hp;
    *max_fatigue  = new_max_ft;
}

void arc_prog_apply_derived(const arc_prog_rules *r, const int32_t stats[8],
                            int32_t *hp, int32_t *max_hp,
                            int32_t *fatigue, int32_t *max_fatigue)
{
    arc_prog_apply_derived_for_level(r, stats, 1, hp, max_hp, fatigue, max_fatigue);
}
