/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-11 data-driven world travel tests (audit #5). Every fixture is
 * port-authored synthetic data (the port's own destination table and a parsed
 * replacement table; no game bytes). Covers:
 *   (a) encounter determinism — a fixed seed reproduces the identical
 *       journey result (sequence of encounter picks, minutes, rests);
 *   (b) the persistence invariant — mob state survives any number of travels
 *       through the identity-keyed travel store the host flow uses (stable
 *       (art id, tile) keys, NOT load-window indices: a reload that filters
 *       and reorders the mob list must never apply one mob's HP/loot to
 *       another, and a return trip must find the recorded state again);
 *   plus the data-table parser bounds, the journey planner/distance gate,
 *   the closed-form fatigue/rest math and the clock rules.
 * Pure, integer-only, no SDL, no game data. */
#include <stdio.h>
#include <string.h>
#include <limits.h>

#include "game/travel.h"
#include "game/worldmap.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { fails++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void test_table_default(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    EXPECT(t.count == 6);
    EXPECT(strcmp(t.dests[0].name, "IFS Zephyr Crash Site") == 0);
    EXPECT(t.dests[0].tx == 92958 && t.dests[0].ty == 82592);
    EXPECT(t.dests[5].tx == 102768 && t.dests[5].ty == 116894);
    EXPECT(t.dests[1].region == 2 && t.dests[1].danger == 1);
    EXPECT(t.dests[5].danger == 3);
    for (int i = 0; i < t.count; i++) {
        EXPECT(t.dests[i].id == i + 1);
        EXPECT(arc_travel_table_at(&t, i) == &t.dests[i]);
    }
    EXPECT(arc_travel_table_at(&t, t.count) == NULL);
    EXPECT(arc_travel_table_at(&t, -1) == NULL);
}

static void test_table_parse(void)
{
    arc_travel_table t;
    int n = arc_travel_table_parse(&t,
        "# port-authored destinations\n"
        "Testville|100|200|10|20|2|3\n"
        "\n"
        "Second Port|300|400|30|40|5|0\n");
    EXPECT(n == 2);
    EXPECT(t.count == 2);
    EXPECT(strcmp(t.dests[0].name, "Testville") == 0);
    EXPECT(t.dests[0].tx == 100 && t.dests[0].ty == 200);
    EXPECT(t.dests[0].pin_dx == 10 && t.dests[0].pin_dy == 20);
    EXPECT(t.dests[0].region == 2 && t.dests[0].danger == 3);
    EXPECT(strcmp(t.dests[1].name, "Second Port") == 0);
    EXPECT(t.dests[1].id == 2);

    /* malformed line -> rejected, no partial table */
    EXPECT(arc_travel_table_parse(&t, "Bad line without pipes") == -1);
    EXPECT(arc_travel_table_parse(&t, "X|1|2|3|4|5|9") == -1); /* danger > 3 */
    EXPECT(arc_travel_table_parse(NULL, "x") == -1);
    EXPECT(arc_travel_table_parse(&t, NULL) == -1);

    /* ARC-11 gate: numeric fields are range-checked (defined strtoll
     * semantics — crafted giant values are rejected, never truncated or
     * wrapped into region*100 int32 overflow downstream). */
    EXPECT(arc_travel_table_parse(&t, "X|500001|0|0|0|1|0") == -1);
    EXPECT(arc_travel_table_parse(&t, "X|-500001|0|0|0|1|0") == -1);
    EXPECT(arc_travel_table_parse(&t, "X|0|0|500001|0|1|0") == -1);
    EXPECT(arc_travel_table_parse(&t, "X|0|0|0|0|10001|0") == -1); /* region */
    EXPECT(arc_travel_table_parse(&t, "X|1|2|3|4|5|-2") == -1); /* danger < 0 */
    EXPECT(arc_travel_table_parse(&t, "X|0|0|0|0|-1|0") == -1); /* region < 0 */
    EXPECT(arc_travel_table_parse(&t,
        "X|99999999999999999999|0|0|0|1|0") == -1); /* absurd digits */
    EXPECT(arc_travel_table_parse(&t, "X|1|2|x|4|1|0") == -1); /* non-numeric */
    /* boundary values are accepted */
    EXPECT(arc_travel_table_parse(&t, "Edge|-500000|-500000|-500000|-500000|10000|3") == 1);
    EXPECT(t.dests[0].tx == -500000 && t.dests[0].region == 10000);
    EXPECT(arc_travel_table_parse(&t, "Edge|500000|500000|500000|500000|0|0") == 1);
    EXPECT(t.dests[0].pin_dy == 500000);
}

static void test_clock(void)
{
    arc_travel_clock c = { 0, 0, 59 };
    arc_travel_clock_advance(&c, 1);
    EXPECT(c.day == 0 && c.hour == 1 && c.minute == 0);

    c = (arc_travel_clock){ 0, 23, 59 };
    arc_travel_clock_advance(&c, 1);
    EXPECT(c.day == 1 && c.hour == 0 && c.minute == 0);

    c = (arc_travel_clock){ 2, 8, 0 };
    arc_travel_clock_advance(&c, 0);   /* no-op */
    arc_travel_clock_advance(&c, -5);  /* no-op */
    EXPECT(c.day == 2 && c.hour == 8 && c.minute == 0);

    /* saturate instead of overflowing (int64 sum AND int32 day cap —
     * deterministic, UBSan-clean) */
    c = (arc_travel_clock){ 1, 0, 0 };
    arc_travel_clock_advance(&c, INT64_MAX);
    EXPECT(c.day == INT32_MAX && c.hour == 23 && c.minute == 59);
    c = (arc_travel_clock){ INT32_MAX, 23, 59 };
    arc_travel_clock_advance(&c, 60);
    EXPECT(c.day == INT32_MAX && c.hour == 23 && c.minute == 59);

    /* seed: stable for identical inputs, distinct per destination */
    arc_travel_clock k = { 3, 14, 30 };
    uint32_t s0 = arc_travel_seed_for(&k, 0);
    EXPECT(s0 != 0);
    EXPECT(arc_travel_seed_for(&k, 0) == s0);
    EXPECT(arc_travel_seed_for(&k, 1) != s0);
}

static void test_plan(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_plan p;

    /* Crash Site -> Shrouded Hills: Chebyshev(2732, 1584) = 2732 units,
     * 2732 * 3/100 = 81 game minutes (1h 21m), no encounter checks. */
    EXPECT(arc_travel_plan_for(&t, 92958, 82592, 1, &p) == 0);
    EXPECT(p.distance == 2732);
    EXPECT(p.minutes == 81);
    EXPECT(p.days == 0 && p.hours == 1 && p.mins == 21);
    EXPECT(p.checks == 0);
    EXPECT(p.region == 2 && p.danger == 1);

    EXPECT(arc_travel_plan_for(&t, 0, 0, t.count, &p) == -1);
    EXPECT(arc_travel_plan_for(&t, 0, 0, -1, &p) == -1);

    /* ARC-11 gate: unsupported routes (distance > ARC_TRAVEL_MAX_DISTANCE)
     * have NO preview and NO execution — plan and exec share one gate, so
     * the UI never promises a journey the executor would silently clamp. */
    arc_travel_table far;
    EXPECT(arc_travel_table_parse(&far,
        "Far Corner|-500000|-500000|0|0|1|0") == 1);
    /* boundary: exactly MAX_DISTANCE is supported ... */
    EXPECT(arc_travel_plan_for(&far, 500000, 500000, 0, &p) == 0);
    EXPECT(p.distance == 1000000);
    arc_travel_clock c0 = { 0, 0, 0 };
    arc_travel_result r0;
    EXPECT(arc_travel_exec(&far, 500000, 500000, 0, &c0, 100, 100, 7u,
                           &r0) == 0);
    /* ... one unit more is rejected by both */
    EXPECT(arc_travel_plan_for(&far, 500001, 500000, 0, &p) == -1);
    EXPECT(arc_travel_exec(&far, 500001, 500000, 0, &c0, 100, 100, 7u,
                           &r0) == -1);

    /* caller-built tables with an out-of-bound count are rejected by every
     * consumer — never read past dests[] */
    arc_travel_table bad;
    memset(&bad, 0, sizeof bad);
    bad.count = ARC_TRAVEL_MAX_DESTS + 1;
    EXPECT(arc_travel_table_at(&bad, 0) == NULL);
    EXPECT(arc_travel_plan_for(&bad, 0, 0, 0, &p) == -1);
    EXPECT(arc_travel_exec(&bad, 0, 0, 0, &c0, 100, 100, 1u, &r0) == -1);
    bad.count = -1;
    EXPECT(arc_travel_table_at(&bad, 0) == NULL);
}

static void test_exec_zero_distance(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_clock clk = { 5, 6, 7 };
    arc_travel_result r;
    EXPECT(arc_travel_exec(&t, 92958, 82592, 0, &clk, 40, 100, 99u, &r) == 0);
    EXPECT(r.distance == 0);
    EXPECT(r.travel_minutes == 0);
    EXPECT(r.encounter_count == 0);
    EXPECT(r.rest_count == 0);
    EXPECT(r.fatigue_after == 40);
    EXPECT(r.arrival.day == 5 && r.arrival.hour == 6 && r.arrival.minute == 7);
}

static void test_exec_long_route(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_clock clk = { 3, 14, 30 };
    arc_travel_result r;

    /* Crash Site -> Caladon: Chebyshev(9810, 34302) = 34302 units,
     * 34302 * 3/100 = 1029 travel minutes; seed 0xDEADBEEF triggers 5
     * encounter stops (+300 min) => (1029 + 300)/60 = 22 charged hours;
     * fatigue 10: hour 3 dips -> rest -> 58, hour 18 dips -> rest -> 58,
     * then 4 more hours -> fatigue 42.
     * Clock: 3d 14:30 + (1029 + 300 + 2*480) min = 5d 04:39. */
    EXPECT(arc_travel_exec(&t, 92958, 82592, 5, &clk, 10, 100, 0xDEADBEEFu,
                           &r) == 0);
    EXPECT(r.distance == 34302);
    EXPECT(r.travel_minutes == 1029);
    EXPECT(r.encounter_count == 5);
    EXPECT(r.encounter_minutes == 300);
    EXPECT(r.rest_count == 2);
    EXPECT(r.rest_minutes == 960);
    EXPECT(r.fatigue_after == 42);
    EXPECT(r.fatigue_cost == -32);
    EXPECT(r.arrival.day == 5 && r.arrival.hour == 4 && r.arrival.minute == 39);
    /* encounter ids come from the Caladon region band (6*100 + 1..4) */
    for (int i = 0; i < r.encounter_count; i++) {
        EXPECT(r.encounter_ids[i] >= 601 && r.encounter_ids[i] <= 604);
    }
}

static void test_exec_long_route_closed_form(void)
{
    /* ARC-11 gate: the fatigue/rest math is closed-form over rest CYCLES, so
     * a maximal supported journey completes exactly instead of stopping at a
     * silent rest cap — encounter stops included. Farpoint is 480000 units
     * from the origin: 480000*3/100 = 14400 travel minutes; seed 0x5EED
     * triggers 17 encounter stops (+1020 min) => 257 charged hours; fatigue
     * 0/100: hour 1 dips -> rest -> 56; then 15-hour cycles (56-60<0),
     * 17 more rests, final hour lands on 52. Clock: 3d 14:30 +
     * (14400 + 1020 + 18*480) min = 3d 14:30 + 24060 min = 20d 07:30. */
    arc_travel_table t;
    EXPECT(arc_travel_table_parse(&t, "Farpoint|-480000|-480000|0|0|1|0") == 1);
    arc_travel_clock clk = { 3, 14, 30 };
    arc_travel_result r;
    EXPECT(arc_travel_exec(&t, 0, 0, 0, &clk, 0, 100, 0x5EEDu, &r) == 0);
    EXPECT(r.distance == 480000);
    EXPECT(r.travel_minutes == 14400);
    EXPECT(r.encounter_count == 17);
    EXPECT(r.encounter_minutes == 1020);
    EXPECT(r.rest_count == 18);
    EXPECT(r.rest_minutes == 8640);
    EXPECT(r.fatigue_after == 52);
    EXPECT(r.fatigue_cost == -52);
    EXPECT(r.arrival.day == 20 && r.arrival.hour == 7 && r.arrival.minute == 30);
    /* region 1 band candidates only */
    for (int i = 0; i < r.encounter_count; i++) {
        EXPECT(r.encounter_ids[i] >= 101 && r.encounter_ids[i] <= 104);
    }
}

static void test_exec_exhaustion_on_final_hour(void)
{
    /* ARC-11 gate r2: exhaustion camps EN ROUTE even when the dipping hour
     * is the journey's last — the pre-ARC-11 semantics. Crash Site ->
     * Shrouded Hills from fatigue 0: 2732 units = 81 min = 1 full hour;
     * the hour's charge (0 -> -4) forces one camp rest (+60, cap 100) and
     * 480 rest minutes. Clock: 1d 09:00 + (81 + 480) min = 1d 18:21. */
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_clock clk = { 1, 9, 0 };
    arc_travel_result r;
    EXPECT(arc_travel_exec(&t, 92958, 82592, 1, &clk, 0, 100, 42u, &r) == 0);
    EXPECT(r.travel_minutes == 81);
    EXPECT(r.rest_count == 1);
    EXPECT(r.rest_minutes == 480);
    EXPECT(r.fatigue_after == 56);
    EXPECT(r.fatigue_cost == -56); /* a rest may heal more than the road cost */
    EXPECT(r.arrival.day == 1 && r.arrival.hour == 18 && r.arrival.minute == 21);
}

static void test_encounter_determinism(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_clock clk = { 3, 14, 30 };
    arc_travel_result a, b;

    /* (a) fixed seed => identical journey: same encounter sequence, same
     * minutes/rests/fatigue (byte-identical result struct). */
    EXPECT(arc_travel_exec(&t, 92958, 82592, 5, &clk, 10, 100, 0xDEADBEEFu,
                           &a) == 0);
    EXPECT(arc_travel_exec(&t, 92958, 82592, 5, &clk, 10, 100, 0xDEADBEEFu,
                           &b) == 0);
    EXPECT(memcmp(&a, &b, sizeof a) == 0);
    EXPECT(a.encounter_count == b.encounter_count);
    for (int i = 0; i < a.encounter_count; i++) {
        EXPECT(a.encounter_ids[i] == b.encounter_ids[i]);
    }

    /* the departure-seed formula is stable and never degenerates to 0 */
    for (int d = 0; d < t.count; d++) {
        EXPECT(arc_travel_seed_for(&clk, d) != 0);
    }

    /* structural validity across several seeds (region band respected) */
    for (uint32_t seed = 1; seed <= 8; seed++) {
        arc_travel_result r;
        EXPECT(arc_travel_exec(&t, 92958, 82592, 5, &clk, 80, 100, seed,
                               &r) == 0);
        for (int i = 0; i < r.encounter_count; i++) {
            EXPECT(r.encounter_ids[i] >= 601 && r.encounter_ids[i] <= 604);
        }
    }

    /* invalid args are rejected without touching the result contract */
    arc_travel_result r;
    EXPECT(arc_travel_exec(NULL, 0, 0, 0, &clk, 10, 100, 1u, &r) == -1);
    EXPECT(arc_travel_exec(&t, 0, 0, 99, &clk, 10, 100, 1u, &r) == -1);
    EXPECT(arc_travel_exec(&t, 0, 0, 0, NULL, 10, 100, 1u, &r) == -1);
    arc_travel_clock bad = { 0, 24, 0 };
    EXPECT(arc_travel_exec(&t, 0, 0, 0, &bad, 10, 100, 1u, &r) == -1);
    EXPECT(arc_travel_exec(&t, 0, 0, 0, &clk, -1, 100, 1u, &r) == -1);
}

static void test_mob_store_persistence(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_clock clk = { 1, 9, 0 };
    /* ~57 KiB store: static, mirroring the host's single-threaded flow. */
    static arc_travel_mob_store store;

    /* (b) persistence invariant: the host registers every loaded mob under
     * its STABLE identity (original art id + origin tile) before the
     * destination reload and looks records up by identity afterwards. */
    arc_travel_mob_store_reset(&store);
    int8_t  exp_hp[40];
    uint8_t exp_loot[40];
    for (int i = 0; i < 40; i++) {
        exp_hp[i]   = (int8_t)(50 - i);
        exp_loot[i] = (uint8_t)(i % 2);
        EXPECT(arc_travel_mob_store_upsert(&store, 0x1000 + i, i * 3, i * 7,
                                           exp_hp[i], exp_loot[i]) == 0);
    }

    for (int travel = 0; travel < 3; travel++) {
        /* a full journey (encounters + camp rests) runs between registration
         * and lookup — it must never touch the recorded state. */
        arc_travel_result r;
        EXPECT(arc_travel_exec(&t, 92958, 82592, 5, &clk, 10, 100,
                               0x1234u + (uint32_t)travel, &r) == 0);

        /* the reload filters + REORDERS the mob list around the new center:
         * identities arrive in a different list order, some are missing, and
         * unrelated destination mobs (never registered) appear. Index-keyed
         * state would be applied to the wrong mobs; identity keys must not. */
        for (int i = 39; i >= 0; i--) { /* reverse order = reordered list */
            const arc_travel_mob_rec *rec = arc_travel_mob_store_find(
                &store, 0x1000 + i, i * 3, i * 7);
            EXPECT(rec != NULL);
            if (rec) {
                EXPECT(rec->hp == exp_hp[i]);
                EXPECT(rec->looted == exp_loot[i]);
            }
        }
        /* never-registered mobs of the destination window -> first-visit */
        EXPECT(arc_travel_mob_store_find(&store, 0x9000, 1, 1) == NULL);
        EXPECT(arc_travel_mob_store_find(&store, 0x1000, 999, 7) == NULL);

        /* state changes before the next departure overwrite in place:
         * kill mob 7 and loot mob 8 — dead stay dead, looted stays looted. */
        EXPECT(arc_travel_mob_store_upsert(&store, 0x1007, 21, 49, 0, 1) == 0);
        EXPECT(arc_travel_mob_store_upsert(&store, 0x1008, 24, 56, 42, 1) == 0);
        exp_hp[7] = 0;   exp_loot[7] = 1;
        exp_hp[8] = 42;  exp_loot[8] = 1;
        const arc_travel_mob_rec *dead = arc_travel_mob_store_find(
            &store, 0x1007, 21, 49);
        const arc_travel_mob_rec *loot = arc_travel_mob_store_find(
            &store, 0x1008, 24, 56);
        EXPECT(dead && dead->hp == 0 && dead->looted == 1);
        EXPECT(loot && loot->hp == 42 && loot->looted == 1);
    }

    /* bounded store: full -> upsert of a NEW identity is rejected, all
     * existing records stay findable; forgetting the OLDEST record frees a
     * slot with defined eviction (the host's capacity policy); reset
     * forgets everything. */
    arc_travel_mob_store_reset(&store);
    for (int i = 0; i < ARC_TRAVEL_MOB_MAX; i++) {
        EXPECT(arc_travel_mob_store_upsert(&store, 0x2000 + i, i, i, 1, 0) == 0);
    }
    EXPECT(arc_travel_mob_store_upsert(&store, 0x9999, 1, 2, 1, 0) == -1);
    EXPECT(arc_travel_mob_store_find(&store, 0x2000, 0, 0) != NULL);
    EXPECT(arc_travel_mob_store_upsert(&store, 0x2000, 0, 0, 7, 1) == 0); /* update ok */
    EXPECT(arc_travel_mob_store_find(&store, 0x2000, 0, 0)->hp == 7);
    /* an update moves its record to the MOST-RECENT position — eviction
     * follows update recency, so a freshly updated record survives */
    arc_travel_mob_store_forget_oldest(&store); /* evicts 0x2001/(1,1) */
    EXPECT(arc_travel_mob_store_find(&store, 0x2001, 1, 1) == NULL);
    EXPECT(arc_travel_mob_store_find(&store, 0x2000, 0, 0) != NULL);
    EXPECT(arc_travel_mob_store_upsert(&store, 0x9999, 1, 2, 1, 0) == 0);
    arc_travel_mob_store_reset(&store);
    EXPECT(arc_travel_mob_store_find(&store, 0x2000, 0, 0) == NULL);
    arc_travel_mob_store_forget_oldest(&store); /* empty: no-op */
    EXPECT(arc_travel_mob_store_upsert(&store, 0x2000, 0, 0, 7, 1) == 0);

    /* error contract */
    EXPECT(arc_travel_mob_store_upsert(NULL, 1, 1, 1, 1, 1) == -1);
    EXPECT(arc_travel_mob_store_find(NULL, 1, 1, 1) == NULL);
}

/* ---- ARC-22 (audit #5): fail-closed VFS rule-table loader ---------------- */

static void test_table_load_buf(void)
{
    arc_travel_table t;

    /* NULL/empty buffer (VFS miss): compiled defaults stay in force. */
    EXPECT(arc_travel_table_load_buf(&t, NULL, 0) == 6);
    EXPECT(t.count == 6);
    EXPECT(strcmp(t.dests[0].name, "IFS Zephyr Crash Site") == 0);
    EXPECT(arc_travel_table_load_buf(&t, "", 0) == 6);
    EXPECT(t.count == 6);

    /* A fully valid table replaces the defaults (ids 1..N in file order,
     * sign-tolerant numeric fields, comment lines skipped). */
    static const char k_ok[] =
        "# port-authored travel rule table\n"
        "Wolpert|100|200|10|20|7|3\n"
        "Krakot|-300|400|30|40|8|0\n";
    EXPECT(arc_travel_table_load_buf(&t, k_ok, sizeof k_ok - 1) == 2);
    EXPECT(t.count == 2);
    EXPECT(strcmp(t.dests[0].name, "Wolpert") == 0);
    EXPECT(t.dests[0].tx == 100 && t.dests[0].ty == 200);
    EXPECT(t.dests[0].pin_dx == 10 && t.dests[0].pin_dy == 20);
    EXPECT(t.dests[0].region == 7 && t.dests[0].danger == 3);
    EXPECT(strcmp(t.dests[1].name, "Krakot") == 0);
    EXPECT(t.dests[1].tx == -300 && t.dests[1].danger == 0);
    EXPECT(t.dests[0].id == 1 && t.dests[1].id == 2);

    /* ANY invalid table fails CLOSED onto the defaults — the host never
     * plays on a partial table. */
    static const char k_bad_danger[] = "Wolpert|100|200|10|20|7|9\n";
    EXPECT(arc_travel_table_load_buf(&t, k_bad_danger,
                                     sizeof k_bad_danger - 1) == 6);
    EXPECT(t.count == 6);
    static const char k_partial_then_bad[] =
        "Wolpert|100|200|10|20|7|3\nKrakot|1|2|3|4|5\n";
    EXPECT(arc_travel_table_load_buf(&t, k_partial_then_bad,
                                     sizeof k_partial_then_bad - 1) == 6);
    EXPECT(t.count == 6);
    EXPECT(strcmp(t.dests[0].name, "IFS Zephyr Crash Site") == 0);

    /* embedded NUL / oversized buffer: not a text table -> defaults. */
    static const char k_nul[] = "Wolpert|100|200|10|20|7|3\n\0trailing";
    EXPECT(arc_travel_table_load_buf(&t, k_nul, sizeof k_nul - 1) == 6);
    EXPECT(t.count == 6);
    static char k_big[ARC_TRAVEL_TABLE_TEXT_MAX + 1];
    memset(k_big, '#', sizeof k_big);
    EXPECT(arc_travel_table_load_buf(&t, k_big, sizeof k_big) == 6);
    EXPECT(t.count == 6);

    /* error contract */
    EXPECT(arc_travel_table_load_buf(NULL, k_ok, sizeof k_ok - 1) == -1);
}

/* ---- ARC-22 (audit #5): pausable journey (playable encounters) ----------- */

static void test_journey_machine(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_clock clk = { 1, 8, 0 };
    arc_travel_journey jn;
    arc_travel_result res;

    /* argument gates mirror arc_travel_exec; a rejected begin zeroes jn. */
    EXPECT(arc_travel_journey_begin(NULL, &t, 0, 0, 5, &clk, 20, 100, 1) == -1);
    EXPECT(arc_travel_journey_begin(&jn, &t, 0, 0, 5, NULL, 20, 100, 1) == -1);
    EXPECT(arc_travel_journey_begin(&jn, &t, 0, 0, -1, &clk, 20, 100, 1) == -1);
    EXPECT(arc_travel_journey_begin(&jn, &t, 0, 0, 5, &clk, -1, 100, 1) == -1);
    arc_travel_table far_t;
    arc_travel_table_default(&far_t);
    far_t.dests[5].tx = 1000001; /* caller-built row beyond the distance gate */
    far_t.dests[5].ty = 0;
    EXPECT(arc_travel_journey_begin(&jn, &far_t, 0, 0, 5, &clk, 20, 100, 1) == -1);
    EXPECT(jn.state == 0 && jn.dest_index == 0); /* zeroed, no partial state */

    /* zero-distance route: begin lands in ARRIVED; result == exec. */
    EXPECT(arc_travel_journey_begin(&jn, &t, 102768, 116894, 5, &clk, 20, 100,
                                    7u) == 0);
    EXPECT(jn.state == ARC_TRAVEL_J_ARRIVED);
    EXPECT(arc_travel_journey_advance(&jn) == ARC_TRAVEL_J_FAILED);
    arc_travel_result rex0;
    EXPECT(arc_travel_journey_finish(&jn, &res) == 0);
    EXPECT(arc_travel_exec(&t, 102768, 116894, 5, &clk, 20, 100, 7u,
                           &rex0) == 0);
    EXPECT(res.travel_minutes == rex0.travel_minutes &&
           res.encounter_total == rex0.encounter_total &&
           res.arrival.day == rex0.arrival.day);

    /* state gates: resolve only in ENCOUNTER, finish only in ARRIVED. */
    EXPECT(arc_travel_journey_begin(&jn, &t, 92958, 82592, 5, &clk, 20, 100,
                                    3u) == 0);
    EXPECT(jn.state == ARC_TRAVEL_J_RUNNING);
    EXPECT(arc_travel_journey_resolve(&jn, ARC_TRAVEL_ENC_FOUGHT) == -1);
    EXPECT(arc_travel_journey_finish(&jn, &res) == -1);

    /* parity + played-outcome costs: for seeds 1..64, exec (auto-FOUGHT)
     * must equal the stepwise all-FOUGHT machine, and an all-FLED run of
     * the same seed must charge 90 min per triggered encounter. */
    int found_enc = 0;
    for (uint32_t s = 1; s <= 64 && !found_enc; s++) {
        arc_travel_result rex, rfo, rfl;
        EXPECT(arc_travel_exec(&t, 92958, 82592, 5, &clk, 20, 100, s,
                               &rex) == 0);
        arc_travel_journey jf;
        EXPECT(arc_travel_journey_begin(&jf, &t, 92958, 82592, 5, &clk, 20,
                                        100, s) == 0);
        for (;;) {
            int rs = arc_travel_journey_advance(&jf);
            EXPECT(rs != ARC_TRAVEL_J_FAILED);
            if (rs == ARC_TRAVEL_J_ENCOUNTER) {
                /* region 6 band (Caladon): ids 601..604 */
                EXPECT(jf.cur_enc_id >= 601 && jf.cur_enc_id <= 604);
                EXPECT(arc_travel_journey_resolve(
                           &jf, ARC_TRAVEL_ENC_FOUGHT) == 0);
                continue;
            }
            break;
        }
        EXPECT(arc_travel_journey_finish(&jf, &rfo) == 0);
        EXPECT(rfo.distance == rex.distance &&
               rfo.travel_minutes == rex.travel_minutes &&
               rfo.encounter_minutes == rex.encounter_minutes &&
               rfo.encounter_total == rex.encounter_total &&
               rfo.encounter_count == rex.encounter_count &&
               rfo.rest_count == rex.rest_count &&
               rfo.rest_minutes == rex.rest_minutes &&
               rfo.fatigue_after == rex.fatigue_after &&
               rfo.arrival.day == rex.arrival.day &&
               rfo.arrival.hour == rex.arrival.hour &&
               rfo.arrival.minute == rex.arrival.minute);
        EXPECT(rfo.encounter_fought == rex.encounter_total &&
               rfo.encounter_fled == 0);
        for (int i = 0; i < rfo.encounter_count; i++) {
            EXPECT(rfo.encounter_ids[i] == rex.encounter_ids[i]);
        }

        /* all-FLED: same route/seed, every encounter resolved by fleeing. */
        arc_travel_journey jl;
        EXPECT(arc_travel_journey_begin(&jl, &t, 92958, 82592, 5, &clk, 20,
                                        100, s) == 0);
        for (;;) {
            int rs = arc_travel_journey_advance(&jl);
            EXPECT(rs != ARC_TRAVEL_J_FAILED);
            if (rs == ARC_TRAVEL_J_ENCOUNTER) {
                EXPECT(arc_travel_journey_resolve(
                           &jl, ARC_TRAVEL_ENC_FLED) == 0);
                continue;
            }
            break;
        }
        EXPECT(arc_travel_journey_finish(&jl, &rfl) == 0);
        EXPECT(rfl.encounter_total == rex.encounter_total);
        EXPECT(rfl.travel_minutes == rex.travel_minutes);
        if (rex.encounter_total > 0) {
            found_enc = 1;
            EXPECT(rex.encounter_minutes ==
                   (int64_t)rex.encounter_total * 60);
            EXPECT(rfl.encounter_minutes ==
                   (int64_t)rfl.encounter_total * 90);
            EXPECT(rfl.encounter_fled == rfl.encounter_total &&
                   rfl.encounter_fought == 0);
            EXPECT(rfl.arrival.day >= rex.arrival.day); /* detour costs time */
        } else {
            EXPECT(rfl.encounter_minutes == 0);
        }
    }
    /* the fixture route (crash site -> Caladon, 6 checks) must trigger at
     * least one encounter within 64 deterministic seeds. */
    EXPECT(found_enc);
}

/* ---- ARC-31 (audit #5): encounter confrontation roster -------------------- */

/* One seed-scan step: advance a fresh journey of (src -> dest) until its
 * first suspension; returns 1 with *jn parked in ENCOUNTER, 0 on a clean
 * arrival (no trigger for this seed). */
static int enc_roster_park(arc_travel_journey *jn, const arc_travel_table *t,
                           int32_t sx, int32_t sy, int32_t dest, uint32_t seed)
{
    arc_travel_clock clk = { 1, 8, 0 };
    if (arc_travel_journey_begin(jn, t, sx, sy, dest, &clk, 20, 100, seed)) {
        return 0;
    }
    for (;;) {
        int rs = arc_travel_journey_advance(jn);
        if (rs == ARC_TRAVEL_J_ENCOUNTER) return 1;
        break; /* ARRIVED (FAILED aborts the EXPECT-less helper cleanly) */
    }
    return 0;
}

static void test_encounter_roster_arc31(void)
{
    arc_travel_table t;
    arc_travel_table_default(&t);
    arc_travel_journey jn;
    arc_travel_enc_spawn r[8], r2[8], r3[2];
    size_t n = 99, n2 = 0, n3 = 0;

    /* is_default: the compiled table matches; NULL / modified do not. */
    EXPECT(arc_travel_table_is_default(&t) == 1);
    EXPECT(arc_travel_table_is_default(NULL) == 0);
    t.dests[0].danger = 3;
    EXPECT(arc_travel_table_is_default(&t) == 0);
    arc_travel_table_default(&t);

    /* explicit adoption verdict (ARC-31): an overlay whose values EQUAL the
     * compiled defaults is still ADOPTED (verdict from the load result, not
     * a value diff); a rejected buffer is not. */
    {
        char same[1024];
        int off = 0;
        for (int i = 0; i < t.count; i++) {
            off += snprintf(same + off, sizeof same - (size_t)off,
                            "%s|%d|%d|%d|%d|%d|%d\n", t.dests[i].name,
                            (int)t.dests[i].tx, (int)t.dests[i].ty,
                            (int)t.dests[i].pin_dx, (int)t.dests[i].pin_dy,
                            (int)t.dests[i].region, (int)t.dests[i].danger);
        }
        arc_travel_table lt;
        int adopted = -1;
        EXPECT(arc_travel_table_load_buf_adopted(&lt, same, (size_t)off,
                                                 &adopted) == t.count);
        EXPECT(adopted == 1);
        EXPECT(arc_travel_table_is_default(&lt) == 1); /* same values, still
                                                        * an adopted overlay */
        adopted = -1;
        EXPECT(arc_travel_table_load_buf_adopted(&lt, "bad line\n", 9,
                                                 &adopted) == 6);
        EXPECT(adopted == 0);
        EXPECT(arc_travel_table_is_default(&lt) == 1); /* fail-closed keep */
    }

    const int32_t pool[3] = { 1100, 1200, 1300 };

    /* argument/state gates (RUNNING journey, empty/junk pool, zero bound). */
    EXPECT(arc_travel_journey_begin(&jn, &t, 92958, 82592, 5,
                                    &(arc_travel_clock){ 1, 8, 0 }, 20, 100,
                                    3u) == 0);
    EXPECT(jn.state == ARC_TRAVEL_J_RUNNING);
    EXPECT(arc_travel_encounter_roster(&jn, pool, 3, r, 8, &n) == -1);
    EXPECT(arc_travel_encounter_roster(NULL, pool, 3, r, 8, &n) == -1);
    EXPECT(arc_travel_encounter_roster(&jn, NULL, 0, r, 8, &n) == -1);
    EXPECT(arc_travel_encounter_roster(&jn, pool, 3, r, 0, &n) == -1);
    const int32_t junk[2] = { 1100, -7 };
    EXPECT(arc_travel_encounter_roster(&jn, junk, 2, r, 8, &n) == -1);
    EXPECT(arc_travel_encounter_roster(&jn, pool, 3, NULL, 8, &n) == -1);
    EXPECT(arc_travel_encounter_roster(&jn, pool, 3, r, 8, NULL) == -1);

    /* danger band scales the foe count: 1 + danger (Caladon, danger 3). */
    int parked = 0;
    for (uint32_t s = 1; s <= 64 && !parked; s++) {
        parked = enc_roster_park(&jn, &t, 92958, 82592, 5, s);
    }
    EXPECT(parked);
    if (parked) {
        int32_t danger = jn.enc_ud.danger;
        EXPECT(danger == 3);
        uint32_t rng_before = jn.rng_state;
        EXPECT(arc_travel_encounter_roster(&jn, pool, 3, r, 8, &n) == 0);
        EXPECT(n == (size_t)(1 + danger));
        /* determinism + live-RNG non-interference: identical roster twice,
         * journey RNG stream unchanged (later rolls are unaffected). */
        EXPECT(arc_travel_encounter_roster(&jn, pool, 3, r2, 8, &n2) == 0);
        EXPECT(n2 == n);
        EXPECT(memcmp(r, r2, n * sizeof r[0]) == 0);
        EXPECT(jn.rng_state == rng_before);
        for (size_t i = 0; i < n; i++) {
            EXPECT(r[i].proto_num == pool[0] || r[i].proto_num == pool[1] ||
                   r[i].proto_num == pool[2]);
            EXPECT(r[i].dx >= -3 && r[i].dx <= 3);
            EXPECT(r[i].dy >= -3 && r[i].dy <= 3);
            EXPECT(r[i].dx != 0 || r[i].dy != 0); /* adjacent ring, never 0/0 */
        }
        /* caller bound caps the count; single-proto pool fields a pack. */
        EXPECT(arc_travel_encounter_roster(&jn, pool, 3, r3, 2, &n3) == 0);
        EXPECT(n3 == 2);
        const int32_t one[1] = { 4242 };
        EXPECT(arc_travel_encounter_roster(&jn, one, 1, r, 8, &n) == 0);
        EXPECT(n == (size_t)(1 + danger));
        for (size_t i = 0; i < n; i++) EXPECT(r[i].proto_num == 4242);
    }

    /* low-danger band (crash site, danger 0): exactly one foe. */
    parked = 0;
    for (uint32_t s = 1; s <= 64 && !parked; s++) {
        parked = enc_roster_park(&jn, &t, 102768, 116894, 0, s);
    }
    if (parked) {
        EXPECT(jn.enc_ud.danger == 0);
        EXPECT(arc_travel_encounter_roster(&jn, pool, 3, r, 8, &n) == 0);
        EXPECT(n == 1);
    }
}

static void test_terrain_speed(void)
{
    EXPECT(arc_travel_terrain_speed_pct(INT32_MIN) == 100);
    EXPECT(arc_travel_terrain_speed_pct(-1) == 100);
    EXPECT(arc_travel_terrain_speed_pct(0) == 100);
    EXPECT(arc_travel_terrain_speed_pct(1) == 75);
    EXPECT(arc_travel_terrain_speed_pct(2) == 50);
    EXPECT(arc_travel_terrain_speed_pct(3) == 35);
    EXPECT(arc_travel_terrain_speed_pct(4) == 100);
    EXPECT(arc_travel_terrain_speed_pct(INT32_MAX) == 100);
}

static void test_encounter_avoidance(void)
{
    EXPECT(arc_travel_try_avoid_encounter(INT32_MIN, INT32_MIN, 0) == 0);
    EXPECT(arc_travel_try_avoid_encounter(0, -1, 0) == 0);
    EXPECT(arc_travel_try_avoid_encounter(1, INT32_MIN, 7) == 1);
    EXPECT(arc_travel_try_avoid_encounter(1, -1, 8) == 0);
    EXPECT(arc_travel_try_avoid_encounter(1, 1, 0) == 0);
    EXPECT(arc_travel_try_avoid_encounter(5, 4, 0) == 0);
    EXPECT(arc_travel_try_avoid_encounter(5, 3, 9) == 1);
    EXPECT(arc_travel_try_avoid_encounter(5, 3, 10) == 0);
    EXPECT(arc_travel_try_avoid_encounter(11, 0, 88) == 0);
    EXPECT(arc_travel_try_avoid_encounter(12, 0, 89) == 1);
    EXPECT(arc_travel_try_avoid_encounter(12, 0, 90) == 0);
    EXPECT(arc_travel_try_avoid_encounter(20, 0, 99) == 0);
    EXPECT(arc_travel_try_avoid_encounter(19, 10, 52) == 0);
    EXPECT(arc_travel_try_avoid_encounter(20, 10, 52) == 1);
    EXPECT(arc_travel_try_avoid_encounter(20, 10, 60) == 0);
    EXPECT(arc_travel_try_avoid_encounter(21, 10, 60) == 0);
    EXPECT(arc_travel_try_avoid_encounter(INT32_MAX, 10, 60) == 0);
    EXPECT(arc_travel_try_avoid_encounter(20, 11, 59) == 1);
    EXPECT(arc_travel_try_avoid_encounter(20, INT32_MAX, 59) == 1);
    EXPECT(arc_travel_try_avoid_encounter(1, 0, 100) == 1);
    EXPECT(arc_travel_try_avoid_encounter(1, 0, 108) == 0);
    EXPECT(arc_travel_try_avoid_encounter(20, 0, UINT32_MAX) == 0);
    EXPECT(arc_travel_try_avoid_encounter(20, 0, UINT32_MAX - 6) == 1);

    for (uint32_t roll = 0; roll < 100; roll++) {
        for (int32_t rank = 0; rank <= 20; rank++) {
            for (int32_t danger = 0; danger <= 10; danger++) {
                int avoids = arc_travel_try_avoid_encounter(rank, danger, roll);
                EXPECT(avoids <= arc_travel_try_avoid_encounter(rank + 1, danger, roll));
                EXPECT(avoids >= arc_travel_try_avoid_encounter(rank, danger + 1, roll));
                EXPECT(avoids >= arc_travel_try_avoid_encounter(rank, danger, roll + 1) ||
                       roll == 99);
            }
        }
    }
}

int main(void)
{
    test_table_default();
    test_table_parse();
    test_table_load_buf();
    test_clock();
    test_plan();
    test_exec_zero_distance();
    test_exec_long_route();
    test_exec_long_route_closed_form();
    test_exec_exhaustion_on_final_hour();
    test_encounter_determinism();
    test_journey_machine();
    test_encounter_roster_arc31();
    test_mob_store_persistence();
    test_terrain_speed();
    test_encounter_avoidance();
    if (fails) fprintf(stderr, "%d failure(s)\n", fails);
    return fails ? 1 : 0;
}
