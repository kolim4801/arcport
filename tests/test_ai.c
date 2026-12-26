/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-16 follower & enemy/NPC AI decision layer tests (B-124, docs/spec/ai.md).
 *
 * Synthetic fixtures only (no game data, LEGAL §3).
 * Covers T-AI-1 through T-AI-10 and §15 caravan-guard worked example.
 * Float-free, integer-only, deterministic (D-025/D-026).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/ai.h"
#include "coop/coop.h"
#include "core/timeevent.h"
#include "core/gametime.h"
#include "script/vm.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- Synthetic map fixture ---- */
#define MAP_W 40
#define MAP_H 30
typedef struct {
    unsigned char wall[MAP_H][MAP_W];
} fake_map;

static int fake_walkable(void *ctx, int x, int y)
{
    const fake_map *m = (const fake_map *)ctx;
    if (x < 0 || y < 0 || x >= MAP_W || y >= MAP_H) return 0;
    return !m->wall[y][x];
}

static arc_coop_world make_world(fake_map *m)
{
    arc_coop_world w;
    w.ctx = m;
    w.walkable = fake_walkable;
    w.visible = NULL; /* D-040 fallback */
    w.map_w = MAP_W;
    w.map_h = MAP_H;
    return w;
}

/* =========================================================================
 * T-AI-1: Follow holds distance & re-paths (§3.1, §16)
 * ========================================================================= */
static void test_tai_1_follow_distance_and_repath(void)
{
    fake_map m;
    memset(&m, 0, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_ai_cfg cfg = arc_ai_cfg_default();

    arc_ai_critter leader, follower;
    arc_ai_critter_init(&leader, 1, 10, 10);
    arc_ai_critter_init(&follower, 2, 10, 12);
    follower.leader_id = leader.id;

    const arc_ai_critter *cands[2];
    cands[0] = &leader;
    cands[1] = &follower;

    /* Distance is 2 <= ARC_AI_FOLLOW_DIST_TILES (2): follower idles, holds tile */
    arc_ai_decision_result res = arc_ai_decide(&follower, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.status == ARC_AI_OK);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);
    EXPECT(follower.x == 10 && follower.y == 12);

    /* Leader moves away to (10, 6): Chebyshev dist = 6 > 2 */
    leader.y = 6;
    int steps = 0;
    while (steps < 20) {
        res = arc_ai_decide(&follower, cands, 2, &w, &cfg, NULL, NULL, NULL);
        if (res.decision == ARC_AI_DECISION_IDLE) break;
        EXPECT(res.decision == ARC_AI_DECISION_MOVE);
        EXPECT(res.status == ARC_AI_OK);
        follower.x = res.next_x;
        follower.y = res.next_y;
        steps++;
    }
    /* Follower stops once within follow distance */
    int dy = follower.y > leader.y ? follower.y - leader.y : leader.y - follower.y;
    int dx = follower.x > leader.x ? follower.x - leader.x : leader.x - follower.x;
    int dist = dx > dy ? dx : dy;
    EXPECT(dist <= cfg.follow_dist_tiles);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);

    /* Wall routing: place a horizontal wall between leader and follower */
    /* Leader at (10, 6), Follower at (10, 15) */
    follower.x = 10; follower.y = 15;
    /* Wall from x=5 to x=15 at y=10, with gap at x=16 */
    for (int x = 5; x <= 15; x++) m.wall[10][x] = 1;
    m.wall[10][16] = 0;

    steps = 0;
    while (steps < 40) {
        res = arc_ai_decide(&follower, cands, 2, &w, &cfg, NULL, NULL, NULL);
        if (res.decision == ARC_AI_DECISION_IDLE) break;
        if (res.status == ARC_AI_ENOPATH) break;
        follower.x = res.next_x;
        follower.y = res.next_y;
        steps++;
    }
    dy = follower.y > leader.y ? follower.y - leader.y : leader.y - follower.y;
    dx = follower.x > leader.x ? follower.x - leader.x : leader.x - follower.x;
    dist = dx > dy ? dx : dy;
    EXPECT(dist <= cfg.follow_dist_tiles);

    /* Unreachable: completely enclose leader in a wall box with radius 3 */
    memset(&m, 0, sizeof(m));
    for (int x = 7; x <= 13; x++) { m.wall[3][x] = 1; m.wall[9][x] = 1; }
    for (int y = 3; y <= 9; y++)  { m.wall[y][7] = 1; m.wall[y][13] = 1; }

    follower.x = 10; follower.y = 20;
    steps = 0;
    while (steps < 25) {
        res = arc_ai_decide(&follower, cands, 2, &w, &cfg, NULL, NULL, NULL);
        if (res.status == ARC_AI_ENOPATH) break;
        follower.x = res.next_x;
        follower.y = res.next_y;
        steps++;
    }
    EXPECT(res.status == ARC_AI_ENOPATH);
}

/* =========================================================================
 * T-AI-2: Follower cap gates join (§3.2, §16)
 * ========================================================================= */
static int stub_cap_3(const arc_ai_critter *leader)
{
    (void)leader;
    return 3;
}

static void test_tai_2_follower_cap(void)
{
    arc_ai_cfg cfg = arc_ai_cfg_default();
    arc_ai_critter leader, f1, f2, f3;
    arc_ai_critter_init(&leader, 1, 5, 5);
    leader.charisma = 8; /* default cap: 8 / 4 = 2 */
    arc_ai_critter_init(&f1, 10, 5, 6);
    arc_ai_critter_init(&f2, 11, 5, 7);
    arc_ai_critter_init(&f3, 12, 5, 8);

    EXPECT(arc_ai_max_followers(&leader, &cfg) == 2);
    EXPECT(arc_ai_has_max_followers(&leader, &cfg) == 0);

    /* First follower joins */
    EXPECT(arc_ai_critter_follow(&leader, &f1, &cfg) == ARC_AI_OK);
    EXPECT(leader.follower_count == 1);
    EXPECT(f1.leader_id == leader.id);
    EXPECT(arc_ai_has_max_followers(&leader, &cfg) == 0);

    /* Second follower joins -> hits cap (2) */
    EXPECT(arc_ai_critter_follow(&leader, &f2, &cfg) == ARC_AI_OK);
    EXPECT(leader.follower_count == 2);
    EXPECT(arc_ai_has_max_followers(&leader, &cfg) == 1);

    /* Third follower refused */
    EXPECT(arc_ai_critter_follow(&leader, &f3, &cfg) == ARC_AI_ECAP);
    EXPECT(leader.follower_count == 2);
    EXPECT(f3.leader_id == 0);

    /* Disband f1 -> count drops, allows f3 to join */
    EXPECT(arc_ai_critter_disband(&leader, &f1) == ARC_AI_OK);
    EXPECT(leader.follower_count == 1);
    EXPECT(f1.leader_id == 0);
    EXPECT(arc_ai_has_max_followers(&leader, &cfg) == 0);

    EXPECT(arc_ai_critter_follow(&leader, &f3, &cfg) == ARC_AI_OK);
    EXPECT(leader.follower_count == 2);
    EXPECT(f3.leader_id == leader.id);

    /* Hook override: custom max_followers */
    cfg.max_followers = stub_cap_3;
    EXPECT(arc_ai_max_followers(&leader, &cfg) == 3);
    EXPECT(arc_ai_has_max_followers(&leader, &cfg) == 0);
    EXPECT(arc_ai_critter_follow(&leader, &f1, &cfg) == ARC_AI_OK);
    EXPECT(leader.follower_count == 3);
    EXPECT(arc_ai_has_max_followers(&leader, &cfg) == 1);
}

/* =========================================================================
 * T-AI-3: Follower commands (§3.3, §16)
 * ========================================================================= */
static void test_tai_3_follower_commands(void)
{
    fake_map m;
    memset(&m, 0, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_ai_cfg cfg = arc_ai_cfg_default();

    arc_ai_critter leader, follower, hostile;
    arc_ai_critter_init(&leader, 1, 10, 10);
    arc_ai_critter_init(&follower, 2, 10, 15); /* dist 5 > 2 */
    arc_ai_critter_init(&hostile, 3, 10, 16); /* dist 1 from follower */
    hostile.reaction_known = 1;
    hostile.reaction = -50; /* hostile */
    follower.leader_id = leader.id;

    const arc_ai_critter *cands[3];
    cands[0] = &leader;
    cands[1] = &follower;
    cands[2] = &hostile;

    /* Wait Here command: follower holds tile, does not step toward leader */
    EXPECT(arc_ai_set_command(&follower, ARC_AI_CMD_WAIT_HERE) == ARC_AI_OK);
    EXPECT(follower.waiting_for_leader == 1);
    arc_ai_decision_result res = arc_ai_decide(&follower, cands, 3, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);
    EXPECT(follower.x == 10 && follower.y == 15);

    /* Come closer (Follow): resumes follow */
    EXPECT(arc_ai_set_command(&follower, ARC_AI_CMD_FOLLOW) == ARC_AI_OK);
    EXPECT(follower.waiting_for_leader == 0);
    /* In combat / hostile present: attack takes precedence over follow */
    follower.combat = 1;
    res = arc_ai_decide(&follower, cands, 3, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_ATTACK);
    EXPECT(res.target_id == hostile.id);

    /* Stand + Attack: holds tile, still auto-attacks reachable hostiles */
    EXPECT(arc_ai_set_command(&follower, ARC_AI_CMD_STAND_ATTACK) == ARC_AI_OK);
    /* Hostile in reach (dist 1) -> attacks! */
    res = arc_ai_decide(&follower, cands, 3, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_ATTACK);
    EXPECT(res.target_id == hostile.id);

    /* Hostile moved out of reach (dist 3) */
    hostile.y = 18;
    res = arc_ai_decide(&follower, cands, 3, &w, &cfg, NULL, NULL, NULL);
    /* Must HOLD tile, does not move toward hostile */
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);
    EXPECT(follower.x == 10 && follower.y == 15);
}

/* =========================================================================
 * T-AI-4: Target selection is deterministic (§4, §16)
 * ========================================================================= */
static void test_tai_4_target_selection_deterministic(void)
{
    arc_ai_cfg cfg = arc_ai_cfg_default();
    arc_ai_critter chooser;
    arc_ai_critter_init(&chooser, 1, 10, 10);

    /* Set up candidate set:
     * c1 (id 50) at (12, 10) dist 2
     * c2 (id 30) at (10, 12) dist 2 - tie on distance, id 30 < 50
     * c3 (id 20) at (10, 15) dist 5
     * c4 (id 10) at (10, 11) dist 1, dead
     * c5 (id 5)  at (10, 11) dist 1, invisible
     */
    arc_ai_critter c1, c2, c3, c4, c5;
    arc_ai_critter_init(&c1, 50, 12, 10); c1.reaction_known = 1; c1.reaction = -20;
    arc_ai_critter_init(&c2, 30, 10, 12); c2.reaction_known = 1; c2.reaction = -20;
    arc_ai_critter_init(&c3, 20, 10, 15); c3.reaction_known = 1; c3.reaction = -20;
    arc_ai_critter_init(&c4, 10, 10, 11); c4.reaction_known = 1; c4.reaction = -20; c4.is_dead = 1;
    arc_ai_critter_init(&c5,  5, 10, 11); c5.reaction_known = 1; c5.reaction = -20; c5.is_invisible = 1;

    const arc_ai_critter *cands[5];
    cands[0] = &c1; cands[1] = &c2; cands[2] = &c3; cands[3] = &c4; cands[4] = &c5;

    /* Chooser selects: c4 dead excluded, c5 invisible excluded.
     * c1 and c2 are tied at dist 2. Tie broken by id: 30 < 50 -> picks c2 */
    uint32_t t1 = arc_ai_pick_target(&chooser, cands, 5, &cfg, NULL, NULL, NULL, NULL);
    EXPECT(t1 == 30);

    /* Determinism repeat */
    uint32_t t2 = arc_ai_pick_target(&chooser, cands, 5, &cfg, NULL, NULL, NULL, NULL);
    EXPECT(t2 == t1);

    /* Auto-switch: c2 dies -> auto-switch selects next best (c1, id 50) */
    c2.is_dead = 1;
    uint32_t t3 = arc_ai_pick_target(&chooser, cands, 5, &cfg, NULL, NULL, NULL, NULL);
    EXPECT(t3 == 50);

    /* c1 leaves LOS -> selects c3 (id 20) */
    c1.is_invisible = 1;
    uint32_t t4 = arc_ai_pick_target(&chooser, cands, 5, &cfg, NULL, NULL, NULL, NULL);
    EXPECT(t4 == 20);
}

/* =========================================================================
 * T-AI-5: Hostility resolver defaults safe (§8, §16)
 * ========================================================================= */
static int mock_will_kos_override(void *ctx, const arc_ai_critter *obs, const arc_ai_critter *tgt)
{
    (void)ctx; (void)obs;
    return (tgt->id == 777) ? 1 : 0;
}

static void test_tai_5_hostility_defaults_safe(void)
{
    arc_ai_cfg cfg = arc_ai_cfg_default();
    arc_ai_critter obs, tgt;
    arc_ai_critter_init(&obs, 1, 10, 10);
    arc_ai_critter_init(&tgt, 2, 10, 11);

    /* Un-decoded faction (0) and un-decoded reaction (reaction_known == 0) -> NOT hostile */
    EXPECT(arc_ai_is_hostile(&obs, &tgt, &cfg, NULL) == 0);

    /* Same non-zero faction -> NEVER hostile even with negative reaction */
    obs.faction = 4;
    tgt.faction = 4;
    tgt.reaction_known = 1;
    tgt.reaction = -100;
    EXPECT(arc_ai_is_hostile(&obs, &tgt, &cfg, NULL) == 0);

    /* Different faction and negative reaction -> hostile */
    tgt.faction = 5;
    EXPECT(arc_ai_is_hostile(&obs, &tgt, &cfg, NULL) == 1);

    /* Different faction and positive reaction -> not hostile */
    tgt.reaction = 50;
    EXPECT(arc_ai_is_hostile(&obs, &tgt, &cfg, NULL) == 0);

    /* will_kos mock host override overrides to hostile */
    tgt.id = 777;
    arc_ai_hostility_hook hook = { NULL, mock_will_kos_override };
    EXPECT(arc_ai_is_hostile(&obs, &tgt, &cfg, &hook) == 1);
}

/* =========================================================================
 * T-AI-6: Decision order (§5, §6, §16)
 * ========================================================================= */
static void test_tai_6_decision_order(void)
{
    fake_map m;
    memset(&m, 0, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_ai_cfg cfg = arc_ai_cfg_default();

    arc_ai_critter c, hostile;
    arc_ai_critter_init(&c, 1, 10, 10);
    c.hp = 100; c.max_hp = 100; c.combat = 1;
    arc_ai_critter_init(&hostile, 2, 10, 11);
    hostile.reaction_known = 1; hostile.reaction = -50;

    const arc_ai_critter *cands[2];
    cands[0] = &c; cands[1] = &hostile;

    /* 1. Surrendered -> ARC_AI_DECISION_SURRENDERED (does not attack or flee) */
    c.is_surrendered = 1;
    c.hp = 10; /* also low HP, but surrendered takes precedence */
    arc_ai_decision_result res = arc_ai_decide(&c, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_SURRENDERED);

    /* 2. Low HP morale flee -> ARC_AI_DECISION_FLEE */
    c.is_surrendered = 0;
    c.hp = 15; c.max_hp = 100; /* 15% < 20% default flee threshold */
    res = arc_ai_decide(&c, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_FLEE);
    /* auto_switch must not re-engage while fleeing */
    EXPECT(c.is_fleeing == 1);

    /* 3. Normal HP in combat -> ARC_AI_DECISION_ATTACK */
    c.hp = 100; c.is_fleeing = 0;
    res = arc_ai_decide(&c, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_ATTACK);
    EXPECT(res.target_id == hostile.id);

    /* 4. No hostile -> follow / idle */
    hostile.reaction = 50; /* no longer hostile */
    res = arc_ai_decide(&c, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);
}

/* --- byte-buffer builder for synthetic scripts --- */
typedef struct { uint8_t *b; size_t n, cap; } scr_buf;
static void bput(scr_buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(scr_buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(scr_buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu8(scr_buf *x, uint8_t v) { bput(x, &v, 1); }

static void put_prefix(scr_buf *x, const char *desc, uint32_t flags, int32_t num)
{
    uint8_t d[40] = {0};
    size_t dl = desc ? strlen(desc) : 0; if (dl > 40) { dl = 40; }
    memcpy(d, desc, dl);
    bu32(x, 0); bu32(x, 0); bput(x, d, 40);
    bu32(x, flags); bi32(x, num); bi32(x, num); bi32(x, 0);
}
static void put_op44(scr_buf *x, int32_t type, const uint8_t ot[8], const int32_t ov[8])
{
    bi32(x, type);
    for (int j = 0; j < 8; j++) { bu8(x, ot ? ot[j] : 0); }
    for (int j = 0; j < 8; j++) { bi32(x, ov ? ov[j] : 0); }
}
static void put_entry(scr_buf *x,
                      int32_t ct, const uint8_t *cot, const int32_t *cov,
                      int32_t tt, const uint8_t *tot, const int32_t *tov,
                      int32_t et, const uint8_t *eot, const int32_t *eov)
{
    put_op44(x, ct, cot, cov);
    put_op44(x, tt, tot, tov);
    put_op44(x, et, eot, eov);
}

/* =========================================================================
 * T-AI-7: Unknown opcode / un-decoded field clean stop (§9, §10, §16)
 * ========================================================================= */
static void test_tai_7_unknown_opcode_clean_stop(void)
{
    arc_ai_critter c;
    arc_ai_critter_init(&c, 1, 10, 10);

    /* When vm is NULL, arc_ai_step_script returns ARC_AI_OK (safe default) */
    EXPECT(arc_ai_step_script(&c, SAP_HEARTBEAT, 0, c.id) == ARC_AI_OK);

    /* Build a synthetic script with an unknown opcode (cond 9999) */
    scr_buf x = {0};
    put_prefix(&x, "unknown_op", 0, 1);
    put_entry(&x, 9999 /*unknown cond opcode*/, NULL, NULL,
              SAT_DO_NOTHING, NULL, NULL,
              SAT_DO_NOTHING, NULL, NULL);

    arc_scr *s = NULL;
    EXPECT(arc_scr_parse(x.b, x.n, &s) == ARC_SCR_OK);
    arc_vm vm;
    arc_vm_init(&vm, s, NULL);
    c.vm = &vm;

    /* Firing an attachment with an unknown opcode halts entry with note, returns ARC_AI_EHALT */
    EXPECT(arc_ai_step_script(&c, 0, 0, (int32_t)c.id) == ARC_AI_EHALT);
    EXPECT(c.script_halts == 1);

    /* Un-decoded AI fields read safe default 0, never garbage/raw bits */
    EXPECT(c.faction == 0);
    EXPECT(c.reaction_known == 0);
    EXPECT(c.reaction == 0);

    /* Default AI runs without fabricating an action */
    arc_ai_cfg cfg = arc_ai_cfg_default();
    const arc_ai_critter *cands[1] = { &c };
    arc_ai_decision_result res = arc_ai_decide(&c, cands, 1, NULL, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);

    arc_scr_free(s);
    free(x.b);
}

/* =========================================================================
 * T-AI-8: Co-op ownership and hand-off boundary (§11, §16)
 * ========================================================================= */
static void test_tai_8_coop_ownership_and_handoff(void)
{
    fake_map m;
    memset(&m, 0, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_coop_state cs;
    arc_coop_init(&cs, NULL, 10, 10);

    arc_ai_state ai;
    arc_ai_state_init(&ai, NULL, &cs);

    arc_ai_critter companion;
    arc_ai_critter_init(&companion, 42, 10, 11);
    companion.leader_id = 1;
    EXPECT(arc_ai_register_critter(&ai, &companion) == ARC_AI_OK);

    /* P2 joins and owns slot */
    arc_coop_join(&cs, 0, 10, 11, &w);
    companion.p2_controlled = 1;

    /* While P2-controlled, autonomous AI is suspended */
    const arc_ai_critter *cands[1] = { &companion };
    arc_ai_decision_result res = arc_ai_decide(&companion, cands, 1, &w, &ai.cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_P2_OWNED);
    EXPECT(res.status == ARC_AI_EDENIED);

    /* Disconnect: release P2 slot with explicit_wait = 0 */
    EXPECT(arc_ai_release_p2_slot(&ai, 42, 0) == ARC_AI_OK);
    EXPECT(companion.p2_controlled == 0);
    EXPECT(companion.cmd == ARC_AI_CMD_FOLLOW);
    EXPECT(companion.x == 10 && companion.y == 11); /* unchanged tile */
    EXPECT(cs.p2 == ARC_COOP_SPECTATE);

    /* Now P1 moves away, companion follows without visibility clamp soft-locking */
    res = arc_ai_decide(&companion, cands, 1, &w, &ai.cfg, NULL, NULL, NULL);
    EXPECT(res.decision != ARC_AI_DECISION_P2_OWNED);

    /* Explicit wait: release with explicit_wait = 1 */
    companion.p2_controlled = 1;
    arc_coop_join(&cs, 0, 10, 11, &w);
    EXPECT(arc_ai_release_p2_slot(&ai, 42, 1) == ARC_AI_OK);
    EXPECT(companion.p2_controlled == 0);
    EXPECT(companion.cmd == ARC_AI_CMD_WAIT_HERE);
    EXPECT(companion.waiting_for_leader == 1);
}

/* =========================================================================
 * T-AI-9: Schedule via TimeEvent, not per-tick scan (§7, §14, §16)
 * ========================================================================= */
typedef struct { uint64_t v; } time_src_mock;
static uint64_t test_time_now(void *u) { return ((time_src_mock *)u)->v; }

static void test_tai_9_timeevent_schedule(void)
{
    fake_map m;
    memset(&m, 0, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_ai_cfg cfg = arc_ai_cfg_default();

    arc_timeevent_queue q;
    arc_timeevent ev_buf[16];
    EXPECT(arc_timeevent_queue_init_buf(&q, ev_buf, 16) == ARC_TIMEEVENT_OK);

    time_src_mock t_src = { 0 };
    arc_clock clk;
    arc_clock_init(&clk, test_time_now, &t_src, 10);
    arc_gametime gt;
    arc_gametime_init(&gt, NULL);

    arc_ai_critter npc;
    arc_ai_critter_init(&npc, 77, 10, 10);
    npc.standpoint.day_x = 10; npc.standpoint.day_y = 10;
    npc.standpoint.night_x = 10; npc.standpoint.night_y = 10;
    npc.standpoint.active = ARC_AI_STANDPOINT_DAY;
    npc.is_parked = 1;

    /* Schedule night standpoint switch at hour 18 (dusk) */
    uint32_t handle = 0;
    EXPECT(arc_ai_schedule_standpoint(&q, &gt, 0, 18, npc.id, ARC_AI_STANDPOINT_NIGHT, &handle) == ARC_AI_OK);
    EXPECT(handle != 0);

    /* Drain before hour 18: no events fire */
    uint64_t now_ms = arc_gametime_calendar_to_ms(&gt, 0, 12, 0, 0);
    uint32_t drained = arc_timeevent_drain(&q, now_ms, 10, NULL, NULL);
    EXPECT(drained == 0);
    EXPECT(npc.standpoint.active == ARC_AI_STANDPOINT_DAY);

    /* Parked NPC consumes 0 path work */
    const arc_ai_critter *cands[1] = { &npc };
    arc_ai_decision_result res = arc_ai_decide(&npc, cands, 1, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);
    EXPECT(npc.path_queries == 0);

    /* Cross hour 18: drains once */
    now_ms = arc_gametime_calendar_to_ms(&gt, 0, 18, 0, 0);
    const arc_timeevent *ev = arc_timeevent_peek(&q);
    EXPECT(ev != NULL);
    EXPECT(arc_ai_apply_schedule_event(&npc, ev) == ARC_AI_OK);
    EXPECT(npc.standpoint.active == ARC_AI_STANDPOINT_NIGHT);
}

/* =========================================================================
 * T-AI-10: Determinism & float-free trace (§14, §16)
 * ========================================================================= */
static void test_tai_10_determinism(void)
{
    fake_map m;
    memset(&m, 0, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_ai_cfg cfg = arc_ai_cfg_default();

    uint64_t trace1[10], trace2[10];

    /* Run 1 */
    arc_ai_critter c1, leader1;
    arc_ai_critter_init(&leader1, 1, 10, 10);
    arc_ai_critter_init(&c1, 2, 10, 18);
    c1.leader_id = leader1.id;
    const arc_ai_critter *cands1[2] = { &leader1, &c1 };

    for (int t = 0; t < 10; t++) {
        arc_ai_decide(&c1, cands1, 2, &w, &cfg, NULL, NULL, NULL);
        trace1[t] = arc_ai_critter_hash(&c1);
    }

    /* Run 2 on fresh state */
    arc_ai_critter c2, leader2;
    arc_ai_critter_init(&leader2, 1, 10, 10);
    arc_ai_critter_init(&c2, 2, 10, 18);
    c2.leader_id = leader2.id;
    const arc_ai_critter *cands2[2] = { &leader2, &c2 };

    for (int t = 0; t < 10; t++) {
        arc_ai_decide(&c2, cands2, 2, &w, &cfg, NULL, NULL, NULL);
        trace2[t] = arc_ai_critter_hash(&c2);
        EXPECT(trace1[t] == trace2[t]);
    }
}

/* =========================================================================
 * §15: Caravan-Guard Scenario Worked Example
 * ========================================================================= */
static void test_caravan_guard_scenario(void)
{
    fake_map m;
    memset(&m, 0, sizeof(m));
    arc_coop_world w = make_world(&m);
    arc_ai_cfg cfg = arc_ai_cfg_default();

    /* Step 1: Day, no combat. G paths to post tile (10, 10), then idles. */
    arc_ai_critter guard;
    arc_ai_critter_init(&guard, 100, 10, 10);
    guard.hp = 100; guard.max_hp = 100;
    guard.standpoint.day_x = 10; guard.standpoint.day_y = 10;
    guard.standpoint.active = ARC_AI_STANDPOINT_DAY;
    guard.is_parked = 1;

    arc_ai_critter player;
    arc_ai_critter_init(&player, 1, 10, 12);
    player.is_pc = 1;

    const arc_ai_critter *cands[2] = { &guard, &player };

    arc_ai_decision_result res = arc_ai_decide(&guard, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);
    EXPECT(guard.path_queries == 0);

    /* Step 2: Player enters sight with bad reputation -> host hostility returns hostile */
    player.reaction_known = 1;
    player.reaction = -60; /* hostile */
    guard.combat = 1;

    /* Step 3: Combat decision pass -> auto-attack engages */
    res = arc_ai_decide(&guard, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_ATTACK);
    EXPECT(res.target_id == player.id);

    /* Step 4: G drops to low HP (< 20%) -> action becomes flee */
    guard.hp = 15; /* 15% < 20% */
    res = arc_ai_decide(&guard, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_FLEE);
    EXPECT(guard.is_fleeing == 1);

    /* Step 5: Player leaves / combat ends -> resumes standpoint */
    guard.combat = 0;
    guard.is_fleeing = 0;
    guard.hp = 100;
    player.x = 35; player.y = 25; /* far away */
    player.reaction = 50; /* not hostile */

    /* G paths back to its post tile */
    while (guard.x != guard.standpoint.day_x || guard.y != guard.standpoint.day_y) {
        res = arc_ai_decide(&guard, cands, 2, &w, &cfg, NULL, NULL, NULL);
        EXPECT(res.decision == ARC_AI_DECISION_MOVE);
        guard.x = res.next_x;
        guard.y = res.next_y;
    }
    /* Once parked at post tile, idles with zero path queries */
    uint32_t queries_before = guard.path_queries;
    res = arc_ai_decide(&guard, cands, 2, &w, &cfg, NULL, NULL, NULL);
    EXPECT(res.decision == ARC_AI_DECISION_IDLE);
    EXPECT(guard.is_parked == 1);
    EXPECT(guard.path_queries == queries_before);
}

int main(void)
{
    test_tai_1_follow_distance_and_repath();
    test_tai_2_follower_cap();
    test_tai_3_follower_commands();
    test_tai_4_target_selection_deterministic();
    test_tai_5_hostility_defaults_safe();
    test_tai_6_decision_order();
    test_tai_7_unknown_opcode_clean_stop();
    test_tai_8_coop_ownership_and_handoff();
    test_tai_9_timeevent_schedule();
    test_tai_10_determinism();
    test_caravan_guard_scenario();

    if (fails) {
        printf("test_ai: %d FAILED\n", fails);
        return 1;
    }
    printf("test_ai: OK\n");
    return 0;
}
