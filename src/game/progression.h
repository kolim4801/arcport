/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-02 (Audit #9): PC progression ladder & derived pools — clean-room,
 * pure C11, integer-only, zero-heap, deterministic. No game data. */
#ifndef ARCGAME_PROGRESSION_H
#define ARCGAME_PROGRESSION_H

#include <stdint.h>

/* Primary-stat order on the character screen: ST, CN, DX, BE, IN, WP, PE, CH. */
#define ARC_PROG_STAT_ST 0
#define ARC_PROG_STAT_CN 1
#define ARC_PROG_STAT_WP 5
#define ARC_PROG_STAT_COUNT 8

/* Documented rule defaults (see the derivation notes in progression.c):
 * a level step costs xp_step * L XP (L = current level), pools carry a flat
 * base plus the stat weights below. Kept as data, not baked call sites. */
#define ARC_PROG_XP_STEP_DEFAULT 1000
#define ARC_PROG_HP_BASE_DEFAULT 20
#define ARC_PROG_FT_BASE_DEFAULT 20

typedef struct {
    int32_t        xp_step;           /* per-level XP step increment (1000)         */
    int32_t        hp_base;           /* max HP before stat contributions (20)      */
    int32_t        fatigue_base;      /* max fatigue before stat contributions (20) */
    const int32_t *xp_table;          /* optional rules\xp_level.mes table          */
    int            xp_table_len;      /* entry count (indexed by level 1..len-1)    */
    int32_t        hp_per_level;      /* optional max HP gain per level past 1      */
    int32_t        fatigue_per_level; /* optional max fatigue gain per level past 1 */
    int32_t        bonus_cp_every;   /* bonus CP interval in levels (0 disables)    */
} arc_prog_rules;

/* stat weights: max_hp = hp_base + ST*w_hp_st + CN*w_hp_cn etc. */
#define ARC_PROG_W_HP_ST 1
#define ARC_PROG_W_HP_CN 1
#define ARC_PROG_W_FT_CN 1
#define ARC_PROG_W_FT_WP 1

void arc_prog_rules_init(arc_prog_rules *r);

/* Cumulative XP required to REACH `level` (level 1 -> 0). int64 so no
 * int32 overflow for any level an int32 XP pool can express. Returns -1
 * on NULL rules or level < 1. */
int64_t arc_prog_xp_for_level(const arc_prog_rules *r, int level);

/* Award `gain` XP (clamped >= 0) and run the level-up ladder: while
 * *xp >= threshold(*level + 1) the level advances and *char_points grows
 * by `cp_per_level`, plus one at multiples of a positive `bonus_cp_every`.
 * Returns levels gained; 0 on NULL args. The ladder has
 * no baked cap (docs/spec/uap-layout.md T-UAP-6 — caps are Rules data). */
int arc_prog_gain_xp(const arc_prog_rules *r, int32_t gain,
                     int32_t *xp, int32_t *level, int32_t *char_points,
                     int32_t cp_per_level);

/* Derived maxima from the 8 primary stats (level 1 baseline):
 *   max_hp      = hp_base + ST + CN
 *   max_fatigue = fatigue_base + CN + WP   */
void arc_prog_derive_maxima(const arc_prog_rules *r, const int32_t stats[8],
                            int32_t *max_hp, int32_t *max_fatigue);

/* Level-aware derived maxima adding (level - 1) * per_level gains. */
void arc_prog_derive_maxima_for_level(const arc_prog_rules *r,
                                      const int32_t stats[8], int level,
                                      int32_t *max_hp, int32_t *max_fatigue);

/* No-heal re-derivation (Audit #9 invariant): recompute the maxima from
 * `stats` but NEVER set current = max. The WOUND DEFICIT (max - current)
 * survives the edit: max up -> current follows with the same deficit, max
 * down -> the pool clamps at 0 when the deficit exceeds it, and a downed
 * (0) pool is never lifted. Pumping a stat down/up heals nothing. */
void arc_prog_apply_derived(const arc_prog_rules *r, const int32_t stats[8],
                            int32_t *hp, int32_t *max_hp,
                            int32_t *fatigue, int32_t *max_fatigue);

/* Level-aware no-heal re-derivation (used across level-ups & stat edits). */
void arc_prog_apply_derived_for_level(const arc_prog_rules *r,
                                      const int32_t stats[8], int level,
                                      int32_t *hp, int32_t *max_hp,
                                      int32_t *fatigue, int32_t *max_fatigue);

#endif /* ARCGAME_PROGRESSION_H */
