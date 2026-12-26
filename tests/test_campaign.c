/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-127 / D-132: Unified Campaign Host & End-to-End Playable Slice test.
 *
 * Exercises the unified campaign coordinator (src/game/campaign.{c,h}):
 * 1. test_campaign_vertical_slice_playthrough:
 *    - Act 1: Town entry, NPC script Dialog(4) via arc_campaign_fire_script,
 *             P2 hijack denial, quest accept -> barter sub-UI
 *    - Act 2: Barter, dialogue exit, schematic craft & weapon equip
 *    - Act 3: Ambush, AI decision, P2 companion suspension, spell cast,
 *             TB combat -> native SAP_TAKING_DAMAGE (SetGlobalFlag) +
 *             SAP_DYING (SetQuestGlobalState) -> quest advance
 *    - Act 4: Logbook verification, worldmap P2 denial, P1 travel, time charge & spell expiry
 * 2. test_campaign_coop_p2_disconnect_and_story_preemption
 * 3. test_campaign_shared_timeevent_multiplexer
 * 4. test_campaign_determinism
 * 5. Regression tests for review findings:
 *    - C-1 / M-1: Non-combat TimeEvents not dropped during combat drain
 *    - C-2: Combat clock vs campaign clock desync / monotonicity
 *    - C-3: Bounded slice scanning without NUL termination under ASan
 *    - I-3: Dialog(4) failure closes story ownership gate
 *    - M-2: Re-entrant script fire vmstate.cur restoration
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "game/campaign.h"
#include "script/dlg.h"
#include "script/scr.h"
#include "game/inventory.h"
#include "game/barter.h"
#include "game/magictech.h"
#include "game/combat.h"
#include "game/ai.h"
#include "game/quest.h"
#include "game/worldmap.h"
#include "coop/owned.h"

static int g_fails = 0;

#define EXPECT(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fails++; \
    } \
} while (0)

#define EXPECT_EQ(a, b) EXPECT((a) == (b))

/* Strictly length-bounded slice substring check (C-3: zero strstr overread) */
static int slice_contains(const char *hay, size_t hay_len, const char *needle) {
    if (!hay || !needle) return 0;
    size_t needle_len = strlen(needle);
    if (needle_len == 0) return 1;
    if (needle_len > hay_len) return 0;
    for (size_t i = 0; i <= hay_len - needle_len; i++) {
        if (memcmp(hay + i, needle, needle_len) == 0) {
            return 1;
        }
    }
    return 0;
}

/* --- Helper to build synthetic scripts in memory -------------------------- */
typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
} test_scr_buf;

static void sb_append(test_scr_buf *b, const void *data, size_t n) {
    if (b->len + n > b->cap) {
        b->cap = (b->len + n) * 2 + 64;
        b->buf = (uint8_t *)realloc(b->buf, b->cap);
    }
    memcpy(b->buf + b->len, data, n);
    b->len += n;
}

static void sb_u32(test_scr_buf *b, uint32_t val) {
    uint8_t d[4] = {
        (uint8_t)(val & 0xFF),
        (uint8_t)((val >> 8) & 0xFF),
        (uint8_t)((val >> 16) & 0xFF),
        (uint8_t)((val >> 24) & 0xFF)
    };
    sb_append(b, d, 4);
}

static void sb_i32(test_scr_buf *b, int32_t val) {
    sb_u32(b, (uint32_t)val);
}

static void sb_u8(test_scr_buf *b, uint8_t val) {
    sb_append(b, &val, 1);
}

static void sb_init_header(test_scr_buf *b, const char *desc, int32_t num_entries) {
    uint8_t d[ARC_SCR_DESC_BYTES];
    memset(d, 0, sizeof(d));
    size_t l = strlen(desc);
    if (l > sizeof(d)) l = sizeof(d);
    memcpy(d, desc, l);

    sb_u32(b, 0); /* flags: offset 0x00 */
    sb_u32(b, 0); /* flags2: offset 0x04 */
    sb_append(b, d, sizeof(d)); /* 40 bytes: offset 0x08..0x30 */
    sb_u32(b, 0); /* behavior: offset 0x30 */
    sb_i32(b, num_entries); /* offset 0x34 */
    sb_i32(b, num_entries); /* offset 0x38 */
    sb_i32(b, 0); /* ptr: offset 0x3C */
}

static void sb_add_op44(test_scr_buf *b, int32_t opcode,
                        const uint8_t types[8], const int32_t values[8]) {
    sb_i32(b, opcode);
    for (int i = 0; i < 8; i++) {
        sb_u8(b, types ? types[i] : 0);
    }
    for (int i = 0; i < 8; i++) {
        sb_i32(b, values ? values[i] : 0);
    }
}

static void sb_add_entry(test_scr_buf *b,
                         int32_t cond_op, const uint8_t cond_t[8], const int32_t cond_v[8],
                         int32_t then_op, const uint8_t then_t[8], const int32_t then_v[8],
                         int32_t else_op, const uint8_t else_t[8], const int32_t else_v[8]) {
    sb_add_op44(b, cond_op, cond_t, cond_v);
    sb_add_op44(b, then_op, then_t, then_v);
    sb_add_op44(b, else_op, else_t, else_v);
}

/* Synthetic dialogue table text (Gate Constable NPC 200, dialogue #100) */
static const char *const SYNTH_GATE_DLG =
    "{10}{Halt! The village is beset by bandits to the east. Will you help?}{}{0}{}{0}{}\n"
    "{20}{I will hunt them down.}{}{1}{}{30}{<accept quest 1><start barter>}\n"
    "{30}{Thank you. Trade what supplies you need, then rid us of them.}{}{0}{}{0}{}\n";

/* Simple MES lookup callback for logbook test */
static const char *test_mes_lookup(void *user, arc_quest_text_kind kind, int32_t id, int32_t state) {
    (void)user;
    if (kind == ARC_QUEST_TEXT_GLOBAL_QUEST && id == 1) {
        if (state == 1) return "Bandit Menace: Accepted";
        if (state == 2) return "Bandit Menace: Completed";
    }
    return NULL;
}

/* Worldmap area fixtures */
static const arc_wm_area SYNTH_AREAS[2] = {
    { 1, 100, 100, NULL, 0 }, /* Town */
    { 2, 200, 200, NULL, 0 }  /* Outpost */
};

static uint32_t dummy_rng_fn(void *u, uint32_t b) {
    (void)u;
    return b > 0 ? b - 1 : 0;
}

/* PRNG draw helper for roll tape */
static const uint32_t HIT_ROLLS[] = { 50, 50, 50, 50, 50, 50, 50, 50 };

/* Synthetic dialogue asset source */
typedef struct {
    int32_t dlg_num;
    const arc_dlg *dlg;
} test_dlg_store;

static int test_dlg_acquire(void *store, int32_t dlg_num,
                            const arc_dlg **out_dlg, void **out_pin) {
    test_dlg_store *s = (test_dlg_store *)store;
    if (s && s->dlg_num == dlg_num && s->dlg) {
        *out_dlg = s->dlg;
        *out_pin = (void *)s->dlg;
        return 0;
    }
    *out_dlg = NULL;
    *out_pin = NULL;
    return -1;
}

static void test_dlg_release(void *store, void *pin) {
    (void)store;
    (void)pin;
}

/* DSL action hook for dialogue tests (C-3: length-bounded) */
static int test_dlg_exec_actions(void *user, const char *actions, size_t actions_len,
                                 arc_dlg_subui *out_subui) {
    arc_campaign *camp = (arc_campaign *)user;
    if (actions_len == 0) {
        *out_subui = ARC_DLGRUN_SUBUI_NONE;
        return ARC_DLGRUN_OK;
    }
    if (slice_contains(actions, actions_len, "<start barter>")) {
        *out_subui = ARC_DLGRUN_SUBUI_BARTER;
    }
    if (slice_contains(actions, actions_len, "<accept quest 1>")) {
        arc_quest_exec_action(&camp->quests, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, 1, 1, ARC_QUEST_ORIGIN_SIM);
        arc_quest_exec_action(&camp->quests, ARC_QUEST_SAT_SET_STORY_STATE, 1, 0, ARC_QUEST_ORIGIN_SIM);
        camp->vmstate.story_state = arc_quest_story_state(&camp->quests);
    }
    return ARC_DLGRUN_OK;
}

/* --- Test 1: Full Vertical Slice Playthrough ------------------------------ */
static void run_playthrough_slice(arc_campaign *camp, arc_inv_world *inv) {
    int rc;

    /* Parse dialogue 100 first so it can be wired into cfg.dlg_src */
    arc_dlg *dlg100 = NULL;
    EXPECT_EQ(arc_dlg_parse(SYNTH_GATE_DLG, strlen(SYNTH_GATE_DLG), &dlg100), ARC_DLG_OK);
    test_dlg_store dlg_store = { 100, dlg100 };

    /* Initialize campaign */
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    cfg.p1_pc_handle = 100;
    cfg.p2_companion_handle = 101;
    cfg.p2_present = 1;
    cfg.inv_world = inv;
    cfg.rng_seed = 42u;
    cfg.dlg_src.store = &dlg_store;
    cfg.dlg_src.acquire = test_dlg_acquire;
    cfg.dlg_src.release = test_dlg_release;
    cfg.dlg_exec_actions = test_dlg_exec_actions;
    cfg.dlg_dsl_user = camp;

    rc = arc_campaign_init(camp, &cfg);
    EXPECT_EQ(rc, ARC_CAMPAIGN_OK);

    /* Setup worldmap graph with 2 synthetic areas */
    camp->wm_areas[0] = SYNTH_AREAS[0];
    camp->wm_areas[1] = SYNTH_AREAS[1];
    camp->wm_area_count = 2;
    rc = arc_wm_graph_init(&camp->wm_graph, camp->wm_areas, 2, camp->wm_known);
    EXPECT_EQ(rc, ARC_WM_OK);
    rc = arc_wm_mark_known(&camp->wm_graph, 1);
    EXPECT_EQ(rc, ARC_WM_OK);
    camp->wm_party.area_id = 1;
    camp->wm_party.map_id = 1;
    camp->wm_party.p1_x = 10;
    camp->wm_party.p1_y = 10;
    camp->wm_party.p2_present = 1;

    /* =====================================================================
     * ACT 1: Town Entry & NPC Dialogue + Quest Accept
     * ===================================================================== */

    /* Build synthetic NPC interact script for Gate Constable (attachee 200):
     * SAP_USE (entry 1) -> Dialog(4) with dlg #100, line 10 */
    arc_scr *npc_scr = NULL;
    {
        test_scr_buf sb = { NULL, 0, 0 };
        sb_init_header(&sb, "gate_npc_interact", 2);
        /* Entry 0: examine (do nothing) */
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
        /* Entry 1: SAP_USE -> SAT_DIALOG(4) */
        uint8_t d_types[8] = { SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
        int32_t d_vals[8]  = { 100, 10, 0, 0, 0, 0, 0, 0 }; /* dlg 100, line 10 */
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_DIALOG, d_types, d_vals, SAT_DO_NOTHING, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &npc_scr), ARC_SCR_OK);
        free(sb.buf);
    }

    /* Fire NPC script via arc_campaign_fire_script (Gap 2: true end-to-end VM fire!) */
    arc_vm_result vm_res;
    rc = arc_campaign_fire_script(camp, npc_scr, 100, 200, SAP_USE, &vm_res);
    EXPECT_EQ(rc, ARC_CAMPAIGN_OK);
    EXPECT_EQ(vm_res.fired, 1);
    EXPECT_EQ(vm_res.halted, 0);
    EXPECT_EQ(camp->dlg_runner.active, 1);
    EXPECT_EQ(camp->coop_owned.active_surface, ARC_COOP_CAT_DIALOGUE);

    /* P2 tries to hijack dialogue (navigate / confirm) -> DENIED */
    int sel_before = camp->dlg_runner.selected;
    rc = arc_campaign_dlg_nav(camp, ARC_COOP_OWNER_P2, 1);
    EXPECT_EQ(rc, ARC_CAMPAIGN_EDENIED);
    EXPECT_EQ(camp->dlg_runner.selected, sel_before);

    rc = arc_campaign_dlg_confirm(camp, ARC_COOP_OWNER_P2);
    EXPECT_EQ(rc, ARC_CAMPAIGN_EDENIED);
    EXPECT(camp->p2_denied > 0);

    /* P1 selects option 0 ("I will hunt them down") -> accepts quest 1, starts barter */
    rc = arc_campaign_dlg_choose(camp, ARC_COOP_OWNER_P1, 0);
    EXPECT_EQ(rc, ARC_CAMPAIGN_OK);

    /* Quest 1 should now be Accepted (state 1), StoryState = 1 */
    EXPECT_EQ(arc_quest_global_state(&camp->quests, 1), 1);
    EXPECT_EQ(arc_quest_story_state(&camp->quests), 1);
    EXPECT_EQ(camp->vmstate.story_state, 1);

    /* Sub-UI transitioned to BARTER! */
    EXPECT_EQ(camp->dlg_runner.subui, ARC_DLGRUN_SUBUI_BARTER);
    EXPECT_EQ(camp->barter_active, 1);
    EXPECT_EQ(camp->coop_owned.active_surface, ARC_COOP_CAT_STORY_BARTER);

    /* =====================================================================
     * ACT 2: Barter, Equip & Schematic Craft
     * ===================================================================== */

    /* Setup party (P1=100) and vendor (200) inventories */
    int32_t p1_holder, vendor_holder;
    EXPECT_EQ(arc_inv_new(inv, ARC_ITEM_GENERIC, 0, &p1_holder), ARC_INV_OK);
    EXPECT_EQ(arc_inv_new(inv, ARC_ITEM_GENERIC, 0, &vendor_holder), ARC_INV_OK);
    EXPECT_EQ(arc_inv_adjust_gold(inv, p1_holder, 500, NULL), ARC_INV_OK);
    EXPECT_EQ(arc_inv_adjust_gold(inv, vendor_holder, 100, NULL), ARC_INV_OK);

    /* Vendor has parts 210 and 211, plus sword 301 */
    int32_t part_a, part_b, sword;
    EXPECT_EQ(arc_inv_new(inv, ARC_ITEM_GENERIC, 0, &part_a), ARC_INV_OK);
    EXPECT_EQ(arc_inv_new(inv, ARC_ITEM_GENERIC, 0, &part_b), ARC_INV_OK);
    EXPECT_EQ(arc_inv_new(inv, ARC_ITEM_WEAPON, 0, &sword), ARC_INV_OK);

    uint32_t p210 = 210, p211 = 211, p301 = 301;
    arc_inv_set_raw(inv, part_a, (const uint8_t *)&p210, sizeof(p210));
    arc_inv_set_raw(inv, part_b, (const uint8_t *)&p211, sizeof(p211));
    arc_inv_set_raw(inv, sword, (const uint8_t *)&p301, sizeof(p301));
    arc_inv_set_base_worth(inv, part_a, 10);
    arc_inv_set_base_worth(inv, part_b, 10);
    arc_inv_set_base_worth(inv, sword, 50);

    arc_inv_insert(inv, vendor_holder, part_a, 0);
    arc_inv_insert(inv, vendor_holder, part_b, 1);
    arc_inv_insert(inv, vendor_holder, sword, 2);

    /* P1 buys items from vendor */
    arc_barter_ctx bctx = { 10, 50 };
    int32_t price = 0;
    EXPECT_EQ(arc_barter_buy(inv, &camp->barter_rules, p1_holder, vendor_holder, part_a, &bctx, 0, &price), ARC_INV_OK);
    EXPECT_EQ(arc_barter_buy(inv, &camp->barter_rules, p1_holder, vendor_holder, part_b, &bctx, 1, &price), ARC_INV_OK);
    EXPECT_EQ(arc_barter_buy(inv, &camp->barter_rules, p1_holder, vendor_holder, sword, &bctx, 2, &price), ARC_INV_OK);

    /* P1 closes barter back to dialogue */
    rc = arc_campaign_dlg_close_subui(camp, ARC_COOP_OWNER_P1);
    EXPECT_EQ(rc, ARC_CAMPAIGN_OK);
    EXPECT_EQ(camp->barter_active, 0);

    /* Dialogue resumed at NPC line 30 which auto-ended with NO_REPLIES -> dialogue inactive! */
    EXPECT_EQ(camp->dlg_runner.active, 0);
    EXPECT_EQ(camp->coop_owned.active_surface, ARC_COOP_CAT_COUNT);

    /* P1 crafts schematic (210 + 211 -> 999) */
    arc_mt_schematic schem;
    memset(&schem, 0, sizeof(schem));
    schem.decoded = 1;
    schem.ingredient_a = 210;
    schem.ingredient_b = 211;
    schem.result_proto = 999;

    int32_t crafted_h = 0;
    rc = arc_mt_craft_schematic(inv, p1_holder, &schem, NULL, NULL, &crafted_h);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(crafted_h > 0);

    /* P1 equips weapon in main hand (default weapon slot is 0) */
    rc = arc_inv_wield(inv, p1_holder, sword, 0);
    EXPECT_EQ(rc, ARC_INV_OK);
    EXPECT(arc_inv_is_wielding(inv, p1_holder, sword));

    /* =====================================================================
     * ACT 3: Ambush (AI + Magick/Tech + TB Combat -> Scripted SAP_DYING)
     * ===================================================================== */

    /* Register AI critters */
    arc_ai_critter pc_crit, comp_crit, bandit_crit;
    arc_ai_critter_init(&pc_crit, 100, 10, 10);
    pc_crit.is_pc = 1;
    pc_crit.faction = 1;
    pc_crit.reaction_known = 1;
    pc_crit.reaction = -50; /* bandit considers PC hostile */
    pc_crit.hp = 50; pc_crit.max_hp = 50;

    arc_ai_critter_init(&comp_crit, 101, 10, 11);
    comp_crit.faction = 1;
    comp_crit.p2_controlled = 1; /* P2 controls companion */
    comp_crit.hp = 50; comp_crit.max_hp = 50;

    arc_ai_critter_init(&bandit_crit, 300, 11, 10);
    bandit_crit.faction = 2; /* hostile faction */
    bandit_crit.reaction_known = 1;
    bandit_crit.reaction = -50; /* hostile */
    bandit_crit.combat = 1;
    bandit_crit.attack_range = 1;
    bandit_crit.hp = 15; bandit_crit.max_hp = 15;

    arc_ai_register_critter(&camp->ai_state, &pc_crit);
    arc_ai_register_critter(&camp->ai_state, &comp_crit);
    arc_ai_register_critter(&camp->ai_state, &bandit_crit);

    /* Companion AI decide returns P2_OWNED */
    const arc_ai_critter *cands[3] = { &pc_crit, &comp_crit, &bandit_crit };
    arc_ai_decision_result dec = arc_ai_decide(&comp_crit, cands, 3, NULL, &camp->ai_state.cfg, NULL, NULL, NULL);
    EXPECT_EQ(dec.decision, ARC_AI_DECISION_P2_OWNED);

    /* Bandit AI decide picks target and returns ATTACK */
    dec = arc_ai_decide(&bandit_crit, cands, 3, NULL, &camp->ai_state.cfg, NULL, NULL, NULL);
    EXPECT_EQ(dec.decision, ARC_AI_DECISION_ATTACK);

    /* Add Magick/Tech critters */
    EXPECT_EQ(arc_mt_critter_add(&camp->mt_state, 100, 50, 20), ARC_MT_OK);
    EXPECT_EQ(arc_mt_critter_add(&camp->mt_state, 300, 50, 0), ARC_MT_OK);

    /* P1 casts timed buff spell (spell 42: duration 60,000 ms) */
    arc_mt_spell buff_spell;
    memset(&buff_spell, 0, sizeof(buff_spell));
    buff_spell.spell_index = 42;
    buff_spell.effect_id = 42;
    buff_spell.duration_kind = ARC_MT_DUR_TIMED;
    buff_spell.duration = 60000;
    buff_spell.fatigue_cost = 5;
    buff_spell.decoded = 1;

    rc = arc_mt_cast_spell(&camp->mt_state, 100, 100, &buff_spell, 0, 1, &camp->time_queue, camp->sim_time_ms);
    EXPECT_EQ(rc, ARC_MT_OK);
    EXPECT(arc_mt_has_effect(&camp->mt_state, 100, 42));

    /* Build bandit script (Gap 3):
     * Entry 12 (SAP_DYING): executes candidate SAT_SET_QUEST_GLOBAL_STATE(17) -> quest 1 = state 2
     * Entry 23 (SAP_TAKING_DAMAGE): executes firm SAT_SET_GLOBAL_FLAG(100) -> flag 42 = 1 */
    arc_scr *bandit_scr = NULL;
    {
        test_scr_buf sb = { NULL, 0, 0 };
        sb_init_header(&sb, "bandit_death_scr", 24);
        /* Entries 0..23 default to DO_NOTHING */
        for (int i = 0; i < 24; i++) {
            if (i == 12) {
                /* SAP_DYING (12): SAT_SET_QUEST_GLOBAL_STATE(17): slot 0=quest 1, slot 1=state 2 */
                uint8_t q_types[8] = { SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
                int32_t q_vals[8]  = { 1, 2, 0, 0, 0, 0, 0, 0 };
                sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE, q_types, q_vals, SAT_DO_NOTHING, NULL, NULL);
            } else if (i == 23) {
                /* SAP_TAKING_DAMAGE (23): SAT_SET_GLOBAL_FLAG(100): flag 42 (ARC_OPK_INDEX) */
                int32_t f_vals[8] = { 42, 0, 0, 0, 0, 0, 0, 0 };
                sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_SET_GLOBAL_FLAG, NULL, f_vals, SAT_DO_NOTHING, NULL, NULL);
            } else {
                sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
            }
        }
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &bandit_scr), ARC_SCR_OK);
        free(sb.buf);
    }

    /* Bind script to bandit actor 300 */
    rc = arc_campaign_bind_actor_script(camp, 300, bandit_scr);
    EXPECT_EQ(rc, ARC_CAMPAIGN_OK);

    /* Setup Combat actors */
    arc_combat_actor pc_actor, bandit_actor;
    memset(&pc_actor, 0, sizeof(pc_actor));
    pc_actor.id = 100;
    pc_actor.active = 1;
    pc_actor.controller = ARC_COMBAT_CTRL_P1;
    pc_actor.hp = 50; pc_actor.max_hp = 50;
    pc_actor.speed = 10;
    pc_actor.ap = 20; pc_actor.max_ap = 20;
    pc_actor.ap_refill_override = 20;
    pc_actor.base_damage = 10;
    pc_actor.attack_cost_ap = 4;
    EXPECT_EQ(arc_combat_add_actor(&camp->combat, &pc_actor), ARC_COMBAT_OK);

    memset(&bandit_actor, 0, sizeof(bandit_actor));
    bandit_actor.id = 300;
    bandit_actor.active = 1;
    bandit_actor.controller = ARC_COMBAT_CTRL_AI;
    bandit_actor.hp = 15; bandit_actor.max_hp = 15;
    bandit_actor.speed = 5;
    bandit_actor.ap = 10; bandit_actor.max_ap = 10;
    bandit_actor.attack_cost_ap = 4;
    EXPECT_EQ(arc_combat_add_actor(&camp->combat, &bandit_actor), ARC_COMBAT_OK);

    /* Setup deterministic roll tape for combat */
    arc_combat_roll_tape tape = arc_combat_roll_tape_create(HIT_ROLLS, sizeof(HIT_ROLLS)/sizeof(HIT_ROLLS[0]));
    camp->combat.cfg.roll_fn = arc_combat_roll_tape_draw;
    camp->combat.cfg.rng_user = &tape;

    /* Start Turn-Based combat */
    EXPECT_EQ(arc_combat_tb_start(&camp->combat), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_whos_turn_set(&camp->combat, 100), ARC_COMBAT_OK);

    /* P1 attacks bandit: first attack deals 10 dmg (HP 15 -> 5) -> triggers SAP_TAKING_DAMAGE */
    EXPECT_EQ(arc_combat_attack(&camp->combat, ARC_COMBAT_CTRL_P1, 100, 300, 0), ARC_COMBAT_OK);
    /* SAT_SET_GLOBAL_FLAG(42) ran natively via VM! */
    EXPECT_EQ(camp->vmstate.host.get_global_flag(&camp->vmstate, 42), 1);

    /* Second attack deals 10 dmg (HP 5 -> 0) -> Bandit dies, triggers SAP_DYING */
    EXPECT_EQ(arc_combat_attack(&camp->combat, ARC_COMBAT_CTRL_P1, 100, 300, 0), ARC_COMBAT_OK);

    /* Bandit is now DEAD! */
    EXPECT(arc_combat_is_dead(&camp->combat, 300));

    /* SAP_DYING(12) fired via on_hook -> bandit_scr executed -> Quest 1 is Completed (state 2)! */
    EXPECT_EQ(arc_quest_global_state(&camp->quests, 1), 2);

    /* =====================================================================
     * ACT 4: Turn-In, Logbook Verification & Worldmap Travel
     * ===================================================================== */

    /* Verify logbook projection (read-only view) */
    arc_quest_logbook_view lb;
    rc = arc_quest_logbook_build(&camp->quests, test_mes_lookup, NULL, NULL, &lb);
    EXPECT_EQ(rc, ARC_QUEST_OK);
    EXPECT(lb.quest_count >= 1);
    EXPECT_EQ(lb.quests[0].id, 1);
    EXPECT_EQ(lb.quests[0].state, 2);
    EXPECT(strstr(lb.quests[0].text, "Completed") != NULL);

    /* Unlock destination area 2 */
    EXPECT_EQ(arc_wm_mark_known(&camp->wm_graph, 2), ARC_WM_OK);
    EXPECT(arc_wm_is_known(&camp->wm_graph, 2));

    /* P2 attempts worldmap travel -> REJECTED with EDENIED */
    arc_wm_advance_result adv_res;
    rc = arc_campaign_wm_travel_step(camp, ARC_COOP_OWNER_P2, 50, &adv_res);
    EXPECT_EQ(rc, ARC_CAMPAIGN_EDENIED);

    /* P1 travels to Area 2: 10 distance units at 1 game-minute per unit */
    static const int32_t segments[1] = { 10 };
    arc_wm_journey_cfg j_cfg;
    memset(&j_cfg, 0, sizeof(j_cfg));
    j_cfg.segments = segments;
    j_cfg.nseg = 1;
    j_cfg.rate_num = 1;
    j_cfg.rate_den = 1;
    j_cfg.checks = NULL;
    j_cfg.ncheck = 0;
    j_cfg.trigger_bound = 100;
    j_cfg.rng.draw = dummy_rng_fn;

    EXPECT_EQ(arc_wm_journey_start(&camp->wm_journey, &j_cfg), ARC_WM_OK);

    /* P1 advances travel to ARRIVED (travels 10 units = 10 minutes = 600,000 ms) */
    rc = arc_campaign_wm_travel_step(camp, ARC_COOP_OWNER_P1, 10, &adv_res);
    EXPECT_EQ(rc, ARC_CAMPAIGN_OK);
    EXPECT_EQ(adv_res, ARC_WM_ADV_ARRIVED);
    EXPECT_EQ(camp->wm_journey.minutes, 10);

    /* Simulation time advanced by 600,000 ms */
    EXPECT(camp->sim_time_ms >= 600000ULL);

    /* Timed buff spell (duration 60,000 ms) has EXPIRED and was cleanly removed! */
    EXPECT_EQ(arc_mt_has_effect(&camp->mt_state, 100, 42), 0);

    /* Clean up allocated test assets */
    arc_scr_free(npc_scr);
    arc_scr_free(bandit_scr);
    arc_dlg_free(dlg100);
}

static void test_campaign_vertical_slice_playthrough(void) {
    arc_campaign camp;
    arc_inv_world *inv = arc_inv_world_create();
    run_playthrough_slice(&camp, inv);
    arc_inv_world_destroy(inv);
}

/* --- Test 2: Co-op P2 Disconnect and Story Preemption --------------------- */
static void test_campaign_coop_p2_disconnect_and_story_preemption(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    cfg.p1_pc_handle = 100;
    cfg.p2_companion_handle = 101;
    cfg.p2_present = 1;
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    /* Register companion critter 101 driven by P2 */
    arc_ai_critter comp;
    arc_ai_critter_init(&comp, 101, 5, 5);
    comp.p2_controlled = 1;
    comp.cmd = ARC_AI_CMD_WAIT_HERE;
    EXPECT_EQ(arc_ai_register_critter(&camp.ai_state, &comp), ARC_AI_OK);

    /* P2 disconnects -> atomically releases P2 slot, returning companion to AI FOLLOW */
    EXPECT_EQ(arc_campaign_p2_disconnect(&camp, 101), ARC_CAMPAIGN_OK);
    EXPECT_EQ(comp.p2_controlled, 0);
    EXPECT_EQ(comp.cmd, ARC_AI_CMD_FOLLOW);
    EXPECT_EQ(comp.waiting_for_leader, 0);
    EXPECT_EQ(camp.coop_owned.p2_present, 0);

    /* Story preemption: open schematic and spell overlays */
    camp.schematic_ui_open = 1;
    camp.spell_ui_open = 1;

    /* Dialogue opens -> preempts open magick/tech overlays */
    arc_campaign_on_story_open(&camp);
    EXPECT_EQ(camp.schematic_ui_open, 0);
    EXPECT_EQ(camp.spell_ui_open, 0);
    EXPECT_EQ(camp.coop_owned.active_surface, ARC_COOP_CAT_DIALOGUE);
}

/* --- Test 3: Shared TimeEvent Multiplexer --------------------------------- */
static void test_campaign_shared_timeevent_multiplexer(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    /* Register AI critter 50 with standpoint */
    arc_ai_critter c;
    arc_ai_critter_init(&c, 50, 0, 0);
    c.standpoint.day_x = 10; c.standpoint.day_y = 10;
    c.standpoint.night_x = 20; c.standpoint.night_y = 20;
    c.standpoint.active = ARC_AI_STANDPOINT_NONE;
    EXPECT_EQ(arc_ai_register_critter(&camp.ai_state, &c), ARC_AI_OK);

    /* Register combat actor 60 with AP = 0, max_ap = 10 */
    arc_combat_actor a;
    memset(&a, 0, sizeof(a));
    a.id = 60;
    a.active = 1;
    a.ap = 0;
    a.max_ap = 10;
    EXPECT_EQ(arc_combat_add_actor(&camp.combat, &a), ARC_COMBAT_OK);

    /* Register MT critter 70 with effect 888 */
    EXPECT_EQ(arc_mt_critter_add(&camp.mt_state, 70, 50, 0), ARC_MT_OK);
    arc_mt_effect eff;
    memset(&eff, 0, sizeof(eff));
    eff.effect_id = 888;
    eff.caster_id = 70;
    eff.active = 1;
    EXPECT_EQ(arc_mt_add_effect(&camp.mt_state, 70, &eff), ARC_MT_OK);
    EXPECT(arc_mt_has_effect(&camp.mt_state, 70, 888));

    /* Enqueue 3 different subsystem events on shared camp.time_queue:
     * 1. AI schedule at t = 1000 ms: switch to DAY standpoint */
    arc_ai_schedule_payload ai_p = { 50, ARC_AI_STANDPOINT_DAY, 6 };
    EXPECT_EQ(arc_timeevent_enqueue(&camp.time_queue, 1000, ARC_TIMEEVENT_KIND_AI_SCHEDULE, 50, &ai_p, sizeof(ai_p), NULL), ARC_TIMEEVENT_OK);

    /* 2. Combat RT recharge at t = 2000 ms: add 5 AP */
    uint8_t cb_payload[16];
    memset(cb_payload, 0, sizeof(cb_payload));
    cb_payload[4] = 60;
    cb_payload[12] = 5;
    EXPECT_EQ(arc_timeevent_enqueue(&camp.time_queue, 2000, ARC_TIMEEVENT_KIND_COMBAT_RECHARGE, 60, cb_payload, sizeof(cb_payload), NULL), ARC_TIMEEVENT_OK);

    /* 3. Spell expiry at t = 3000 ms: expire effect 888 on critter 70 */
    uint8_t mt_payload[8];
    mt_payload[0] = 70; mt_payload[1] = 0; mt_payload[2] = 0; mt_payload[3] = 0;
    uint32_t eid = 888;
    memcpy(mt_payload + 4, &eid, 4);
    EXPECT_EQ(arc_timeevent_enqueue(&camp.time_queue, 3000, ARC_TIMEEVENT_KIND_SPELL_EXPIRE, 70, mt_payload, sizeof(mt_payload), NULL), ARC_TIMEEVENT_OK);

    EXPECT_EQ(arc_timeevent_count(&camp.time_queue), 3u);

    /* Advance time to 1000 ms -> only AI event fires */
    EXPECT_EQ(arc_campaign_advance_time_ms(&camp, 1000), ARC_CAMPAIGN_OK);
    EXPECT_EQ(c.standpoint.active, ARC_AI_STANDPOINT_DAY);
    EXPECT_EQ(arc_combat_get_actor(&camp.combat, 60)->ap, 0);
    EXPECT(arc_mt_has_effect(&camp.mt_state, 70, 888));
    EXPECT_EQ(camp.timeevents_dispatched_ai, 1u);
    EXPECT_EQ(camp.timeevents_dispatched_combat, 0u);
    EXPECT_EQ(camp.timeevents_dispatched_mt, 0u);

    /* Advance time to 2000 ms (+1000 ms) -> Combat recharge fires */
    EXPECT_EQ(arc_campaign_advance_time_ms(&camp, 1000), ARC_CAMPAIGN_OK);
    EXPECT_EQ(arc_combat_get_actor(&camp.combat, 60)->ap, 5);
    EXPECT(arc_mt_has_effect(&camp.mt_state, 70, 888));
    EXPECT_EQ(camp.timeevents_dispatched_combat, 1u);

    /* Advance time to 3000 ms (+1000 ms) -> Spell expiry fires */
    EXPECT_EQ(arc_campaign_advance_time_ms(&camp, 1000), ARC_CAMPAIGN_OK);
    EXPECT_EQ(arc_mt_has_effect(&camp.mt_state, 70, 888), 0);
    EXPECT_EQ(camp.timeevents_dispatched_mt, 1u);

    EXPECT_EQ(arc_timeevent_count(&camp.time_queue), 0u);
    EXPECT_EQ(camp.timeevents_drained, 3u);
}

/* --- Test 4: Determinism -------------------------------------------------- */
static void test_campaign_determinism(void) {
    arc_campaign c1, c2;
    arc_inv_world *inv1 = arc_inv_world_create();
    arc_inv_world *inv2 = arc_inv_world_create();

    run_playthrough_slice(&c1, inv1);
    run_playthrough_slice(&c2, inv2);

    uint64_t h1 = arc_campaign_state_hash(&c1);
    uint64_t h2 = arc_campaign_state_hash(&c2);

    EXPECT(h1 != 0);
    EXPECT_EQ(h1, h2);

    arc_inv_world_destroy(inv1);
    arc_inv_world_destroy(inv2);
}

/* --- Regression Test: C-1 & M-1 Shared TimeEvent Queue Drain in Combat ----- */
static void test_campaign_combat_timeevent_drain_regression(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    /* Register AI critter 50 with STANDPOINT_NONE */
    arc_ai_critter c;
    arc_ai_critter_init(&c, 50, 0, 0);
    c.standpoint.day_x = 10; c.standpoint.day_y = 10;
    c.standpoint.night_x = 20; c.standpoint.night_y = 20;
    c.standpoint.active = ARC_AI_STANDPOINT_NONE;
    EXPECT_EQ(arc_ai_register_critter(&camp.ai_state, &c), ARC_AI_OK);

    /* Register MT critter 70 with effect 999 */
    EXPECT_EQ(arc_mt_critter_add(&camp.mt_state, 70, 50, 0), ARC_MT_OK);
    arc_mt_effect eff;
    memset(&eff, 0, sizeof(eff));
    eff.effect_id = 999;
    eff.caster_id = 70;
    eff.active = 1;
    EXPECT_EQ(arc_mt_add_effect(&camp.mt_state, 70, &eff), ARC_MT_OK);
    EXPECT(arc_mt_has_effect(&camp.mt_state, 70, 999));

    /* Enqueue AI schedule and spell expiry at t = 300 ms on shared time_queue */
    arc_ai_schedule_payload ai_p = { 50, ARC_AI_STANDPOINT_DAY, 6 };
    EXPECT_EQ(arc_timeevent_enqueue(&camp.time_queue, 300, ARC_TIMEEVENT_KIND_AI_SCHEDULE, 50, &ai_p, sizeof(ai_p), NULL), ARC_TIMEEVENT_OK);

    uint8_t mt_payload[8];
    mt_payload[0] = 70; mt_payload[1] = 0; mt_payload[2] = 0; mt_payload[3] = 0;
    uint32_t eid = 999;
    memcpy(mt_payload + 4, &eid, 4);
    EXPECT_EQ(arc_timeevent_enqueue(&camp.time_queue, 300, ARC_TIMEEVENT_KIND_SPELL_EXPIRE, 70, mt_payload, sizeof(mt_payload), NULL), ARC_TIMEEVENT_OK);

    /* Setup TB combat actors: PC (100) and Dummy target (200) */
    arc_combat_actor pc_actor, dummy_actor;
    memset(&pc_actor, 0, sizeof(pc_actor));
    pc_actor.id = 100;
    pc_actor.active = 1;
    pc_actor.controller = ARC_COMBAT_CTRL_P1;
    pc_actor.hp = 50; pc_actor.max_hp = 50;
    pc_actor.speed = 10;
    pc_actor.ap = 20; pc_actor.max_ap = 20;
    pc_actor.ap_refill_override = 20;
    pc_actor.attack_cost_ap = 4; /* 4 AP * 100 ms/AP = 400 ms per attack */
    EXPECT_EQ(arc_combat_add_actor(&camp.combat, &pc_actor), ARC_COMBAT_OK);

    memset(&dummy_actor, 0, sizeof(dummy_actor));
    dummy_actor.id = 200;
    dummy_actor.active = 1;
    dummy_actor.controller = ARC_COMBAT_CTRL_AI;
    dummy_actor.hp = 100; dummy_actor.max_hp = 100;
    EXPECT_EQ(arc_combat_add_actor(&camp.combat, &dummy_actor), ARC_COMBAT_OK);

    /* Start TB combat at t = 0 */
    EXPECT_EQ(arc_combat_tb_start(&camp.combat), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_whos_turn_set(&camp.combat, 100), ARC_COMBAT_OK);

    /* Before attack: time is 0, events pending */
    EXPECT_EQ(c.standpoint.active, ARC_AI_STANDPOINT_NONE);
    EXPECT(arc_mt_has_effect(&camp.mt_state, 70, 999));

    /* Perform 1 attack: costs 4 AP, synthetic TB clock advances 400 ms (crossing 300 ms).
     * arc_combat drains time_queue up to 400 ms! */
    EXPECT_EQ(arc_combat_attack(&camp.combat, ARC_COMBAT_CTRL_P1, 100, 200, 0), ARC_COMBAT_OK);

    /* Verify BOTH unhandled events were dispatched to their respective subsystems and NOT dropped! */
    EXPECT_EQ(c.standpoint.active, ARC_AI_STANDPOINT_DAY);
    EXPECT_EQ(arc_mt_has_effect(&camp.mt_state, 70, 999), 0);
    EXPECT_EQ(camp.timeevents_dispatched_ai, 1u);
    EXPECT_EQ(camp.timeevents_dispatched_mt, 1u);
}

/* --- Regression Test: C-2 Clock Monotonicity & Desync --------------------- */
static void test_campaign_combat_clock_monotonicity_regression(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    /* Setup combat actors with 4 AP attack cost (400 ms each) */
    arc_combat_actor a1, a2;
    memset(&a1, 0, sizeof(a1));
    a1.id = 1; a1.active = 1; a1.controller = ARC_COMBAT_CTRL_P1;
    a1.hp = 50; a1.max_hp = 50; a1.speed = 10;
    a1.ap = 20; a1.max_ap = 20; a1.ap_refill_override = 20;
    a1.attack_cost_ap = 4;
    EXPECT_EQ(arc_combat_add_actor(&camp.combat, &a1), ARC_COMBAT_OK);

    memset(&a2, 0, sizeof(a2));
    a2.id = 2; a2.active = 1; a2.controller = ARC_COMBAT_CTRL_AI;
    a2.hp = 50; a2.max_hp = 50;
    EXPECT_EQ(arc_combat_add_actor(&camp.combat, &a2), ARC_COMBAT_OK);

    EXPECT_EQ(arc_combat_tb_start(&camp.combat), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_whos_turn_set(&camp.combat, 1), ARC_COMBAT_OK);

    /* Two attacks: 4 AP each (400 ms * 2 = 800 ms) */
    EXPECT_EQ(arc_combat_attack(&camp.combat, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(arc_combat_attack(&camp.combat, ARC_COMBAT_CTRL_P1, 1, 2, 0), ARC_COMBAT_OK);
    EXPECT_EQ(camp.combat.sim_time_ms, 800ULL);

    /* Advance campaign time by 200 ms: must advance from 800 ms to 1000 ms, NOT rewind to 200 ms! */
    EXPECT_EQ(arc_campaign_advance_time_ms(&camp, 200), ARC_CAMPAIGN_OK);
    EXPECT_EQ(camp.sim_time_ms, 1000ULL);
    EXPECT_EQ(camp.combat.sim_time_ms, 1000ULL);
}

/* --- Regression Test: I-3 Dialog(4) Failure Gate Leak --------------------- */
static void test_campaign_dialog_failure_gate_leak_regression(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    /* No dlg_src provided -> acquire will fail */
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    /* Script calling non-existent Dialog(9999) */
    arc_scr *scr = NULL;
    {
        test_scr_buf sb = { NULL, 0, 0 };
        sb_init_header(&sb, "fail_dialog", 2);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_DO_NOTHING, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
        uint8_t d_types[8] = { SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
        int32_t d_vals[8]  = { 9999, 10, 0, 0, 0, 0, 0, 0 };
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_DIALOG, d_types, d_vals, SAT_DO_NOTHING, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
        free(sb.buf);
    }

    arc_vm_result res;
    EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, 1, &res), ARC_CAMPAIGN_OK);
    EXPECT_EQ(camp.dlg_runner.active, 0);

    /* Story ownership gate must NOT remain locked open! */
    EXPECT_EQ(camp.coop_owned.active_surface, ARC_COOP_CAT_COUNT);

    arc_scr_free(scr);
}

/* --- Regression Test: C-3 Non-NUL Slice Overread Guard --------------------- */
static void test_campaign_bounded_dsl_slice_regression(void) {
    /* Allocate exact 14-byte heap buffer without trailing NUL */
    char *raw = (char *)malloc(14);
    memcpy(raw, "<start barter>", 14);

    EXPECT_EQ(slice_contains(raw, 14, "<start barter>"), 1);
    EXPECT_EQ(slice_contains(raw, 14, "barter"), 1);
    EXPECT_EQ(slice_contains(raw, 14, "<start barter>extra"), 0);
    EXPECT_EQ(slice_contains(raw, 14, "nomatch"), 0);

    free(raw);
}

/* --- Regression Test: M-2 Re-entrant Script Fire vmstate.cur Restoration -- */
typedef struct {
    arc_campaign *camp;
    const arc_scr *inner_scr;
    int ran_reentrant;
} reentrant_ctx;

/* ARC-19: ext hooks CONFIRM handled actions (1) or the VM fails closed. */
static int reentrant_action_hook(void *user, const arc_vm_call *call) {
    reentrant_ctx *rc = (reentrant_ctx *)user;
    if (call->opcode == 130) { /* custom opcode trigger */
        arc_vm_result inner_res;
        /* Re-entrant fire on object 200 */
        arc_campaign_fire_script(rc->camp, rc->inner_scr, 100, 200, 0, &inner_res);
        rc->ran_reentrant = 1;
        return 1;
    }
    return 0;
}

static void test_campaign_reentrant_script_vmstate_cur_regression(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();

    /* Build inner script modifying object 200's local var 0 to 99 */
    arc_scr *inner = NULL;
    {
        test_scr_buf sb = { NULL, 0, 0 };
        sb_init_header(&sb, "inner_scr", 1);
        uint8_t a_types[8] = { SVT_LOCAL_VAR, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
        int32_t a_vals[8]  = { 0, 99, 0, 0, 0, 0, 0, 0 };
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, a_types, a_vals, SAT_DO_NOTHING, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &inner), ARC_SCR_OK);
        free(sb.buf);
    }

    reentrant_ctx rctx = { &camp, inner, 0 };
    cfg.ext_run_action = reentrant_action_hook;
    cfg.user_ctx = &rctx;
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    /* Build outer script:
     * Entry 0: assign local var 0 of object 100 to 10
     * Entry 1: trigger custom opcode 130 (fires inner script on object 200) */
    arc_scr *outer = NULL;
    {
        test_scr_buf sb = { NULL, 0, 0 };
        sb_init_header(&sb, "outer_scr", 2);
        uint8_t a1_types[8] = { SVT_LOCAL_VAR, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
        int32_t a1_vals[8]  = { 0, 10, 0, 0, 0, 0, 0, 0 };
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_ASSIGN_NUM, a1_types, a1_vals, SAT_DO_NOTHING, NULL, NULL);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, 130, NULL, NULL, SAT_DO_NOTHING, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &outer), ARC_SCR_OK);
        free(sb.buf);
    }

    /* Fire outer script entry 0 on object 100 */
    arc_vm_result res1;
    EXPECT_EQ(arc_campaign_fire_script(&camp, outer, 1, 100, 0, &res1), ARC_CAMPAIGN_OK);
    EXPECT_EQ(camp.vmstate.host.get_local_var(&camp.vmstate, 0), 10);

    /* Fire outer script entry 1 on object 100 (triggers re-entrant fire on 200) */
    arc_vm_result res2;
    EXPECT_EQ(arc_campaign_fire_script(&camp, outer, 1, 100, 1, &res2), ARC_CAMPAIGN_OK);
    EXPECT_EQ(rctx.ran_reentrant, 1);

    /* Verify outer script's context was restored to object 100, keeping local var 0 == 10 */
    EXPECT_EQ(camp.vmstate.host.get_local_var(&camp.vmstate, 0), 10);

    /* And object 200's local var in its own instance is 99 */
    arc_vmstate_begin(&camp.vmstate, 200, 0);
    EXPECT_EQ(camp.vmstate.host.get_local_var(&camp.vmstate, 0), 99);

    arc_scr_free(inner);
    arc_scr_free(outer);
}

/* --- Slice 2C Test: Zero-heap .scr Party/World VM Hooks ----------------- */
typedef struct {
    int     is_day;
    int32_t pc_gold;
    int32_t has_item_proto;
    int     follower_active;
    int     target_dead;
    int32_t hp;
    int32_t fatigue;
    int32_t xp;
    int32_t marked_loc;
    int32_t marked_state;
    int32_t created_obj;
    int32_t created_item;
    int32_t transferred_item;
    int32_t dmg_taken;
    int32_t dmg_type;
    int32_t float_msgs;
    int32_t last_float;
} party_hook_ctx;

static int ph_daytime(void *u, int *out) {
    *out = ((party_hook_ctx *)u)->is_day;
    return 1;
}
static int ph_has_gold(void *u, int32_t obj, int32_t amt, int *out) {
    (void)obj;
    *out = (((party_hook_ctx *)u)->pc_gold >= amt) ? 1 : 0;
    return 1;
}
static int ph_has_item(void *u, int32_t obj, int32_t proto, int *out) {
    (void)obj;
    *out = (((party_hook_ctx *)u)->has_item_proto == proto) ? 1 : 0;
    return 1;
}
static int ph_is_following(void *u, int32_t obj, int *out) {
    (void)obj;
    *out = ((party_hook_ctx *)u)->follower_active;
    return 1;
}
static int ph_is_dead(void *u, int32_t obj, int *out) {
    (void)obj;
    *out = ((party_hook_ctx *)u)->target_dead;
    return 1;
}
static int ph_adjust_gold(void *u, int32_t obj, int32_t delta) {
    (void)obj;
    ((party_hook_ctx *)u)->pc_gold += delta;
    return 1;
}
static int ph_transfer_item(void *u, int32_t dst, int32_t src, int32_t item_id) {
    (void)dst; (void)src;
    ((party_hook_ctx *)u)->transferred_item = item_id;
    return 1;
}
static int ph_mark_loc(void *u, int32_t loc_id, int32_t state) {
    party_hook_ctx *ctx = (party_hook_ctx *)u;
    ctx->marked_loc = loc_id;
    ctx->marked_state = state;
    return 1;
}
static int ph_create_obj(void *u, int32_t proto_id, int32_t target,
                         int32_t *out_handle) {
    (void)target;
    if (out_handle) { *out_handle = 0; }
    ((party_hook_ctx *)u)->created_obj = proto_id;
    return 1;
}
static int ph_kill(void *u, int32_t target) {
    (void)target;
    party_hook_ctx *ctx = (party_hook_ctx *)u;
    ctx->target_dead = 1;
    ctx->hp = 0;
    return 1;
}
static int ph_damage(void *u, int32_t target, int32_t amount, int32_t dmg_type) {
    (void)target;
    party_hook_ctx *ctx = (party_hook_ctx *)u;
    ctx->dmg_taken += amount;
    ctx->dmg_type = dmg_type;
    ctx->hp -= amount;
    return 1;
}
static int ph_give_xp(void *u, int32_t xp) {
    ((party_hook_ctx *)u)->xp += xp;
    return 1;
}
static int ph_create_item(void *u, int32_t proto_id, int32_t target) {
    (void)target;
    ((party_hook_ctx *)u)->created_item = proto_id;
    return 1;
}
static int ph_heal_hp(void *u, int32_t target, int32_t amount) {
    (void)target;
    ((party_hook_ctx *)u)->hp += amount;
    return 1;
}
static int ph_heal_fatigue(void *u, int32_t target, int32_t amount) {
    (void)target;
    ((party_hook_ctx *)u)->fatigue += amount;
    return 1;
}
static void ph_on_float(void *u, int32_t msg, int32_t obj) {
    (void)obj;
    party_hook_ctx *ctx = (party_hook_ctx *)u;
    ctx->float_msgs++;
    ctx->last_float = msg;
}

static void test_party_vm_hooks(void) {
    /* 1. Unbound party hooks must remain fail-closed (halt without guessing) */
    {
        arc_campaign bare;
        arc_campaign_cfg cfg = arc_campaign_cfg_default();
        EXPECT_EQ(arc_campaign_init(&bare, &cfg), ARC_CAMPAIGN_OK);

        test_scr_buf sb = { NULL, 0, 0 };
        sb_init_header(&sb, "halt_day", 1);
        sb_add_entry(&sb, SCT_DAYTIME, NULL, NULL,
                     ARC_CAMP_SAT_GIVE_QUEST_XP, NULL, NULL,
                     SAT_DO_NOTHING, NULL, NULL);
        arc_scr *scr = NULL;
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
        free(sb.buf);

        arc_vm_result res;
        EXPECT_EQ(arc_campaign_fire_script(&bare, scr, 1, 100, 0, &res), ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 1);
        arc_scr_free(scr);
    }

    /* 2. Bound hooks exercise all 5 SCT_* and 10 SAT_* + FloatLine */
    party_hook_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.is_day = 1;
    ctx.pc_gold = 120;
    ctx.has_item_proto = 6049;
    ctx.follower_active = 1;
    ctx.target_dead = 0;
    ctx.hp = 40;
    ctx.fatigue = 20;

    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    cfg.user_ctx = &ctx;
    cfg.p1_pc_handle = 1;
    cfg.party.eval_daytime      = ph_daytime;
    cfg.party.eval_has_gold     = ph_has_gold;
    cfg.party.eval_has_item     = ph_has_item;
    cfg.party.eval_is_following = ph_is_following;
    cfg.party.eval_is_dead      = ph_is_dead;
    cfg.party.act_adjust_gold   = ph_adjust_gold;
    cfg.party.act_transfer_item = ph_transfer_item;
    cfg.party.act_mark_map_loc  = ph_mark_loc;
    cfg.party.act_create_object = ph_create_obj;
    cfg.party.act_kill          = ph_kill;
    cfg.party.act_damage        = ph_damage;
    cfg.party.act_give_quest_xp = ph_give_xp;
    cfg.party.act_create_item   = ph_create_item;
    cfg.party.act_heal_hp       = ph_heal_hp;
    cfg.party.act_heal_fatigue  = ph_heal_fatigue;
    cfg.party.on_float_line     = ph_on_float;
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    uint8_t t_nv[8]  = { SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };
    uint8_t t_fvv[8] = { SFO_TRIGGERER, SVT_NUMBER, SVT_NUMBER, 0, 0, 0, 0, 0 };
    uint8_t t_vf[8]  = { SVT_NUMBER, SFO_ATTACHEE, 0, 0, 0, 0, 0, 0 };
    uint8_t t_att[8] = { SFO_ATTACHEE, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t t_xfer[8]= { SVT_NUMBER, SFO_ATTACHEE, SFO_PLAYER, 0, 0, 0, 0, 0 };
    uint8_t t_fv[8]  = { SFO_PLAYER, SVT_NUMBER, 0, 0, 0, 0, 0, 0 };

    test_scr_buf sb = { NULL, 0, 0 };
    sb_init_header(&sb, "party_hooks", 11);

    /* 0: Daytime -> AdjustGold(+80) */
    int32_t v0[8] = { 0, 80, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_DAYTIME, NULL, NULL,
                 ARC_CAMP_SAT_ADJUST_GOLD, t_fv, v0, SAT_DO_NOTHING, NULL, NULL);
    /* 1: HasGold(Player, 150) -> GiveQuestXp(350) */
    int32_t v_hg[8] = { 0, 150, 0, 0, 0, 0, 0, 0 };
    int32_t v_xp[8] = { 350, 0, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_HAS_GOLD, t_fv, v_hg,
                 ARC_CAMP_SAT_GIVE_QUEST_XP, t_nv, v_xp, SAT_DO_NOTHING, NULL, NULL);
    /* 2: ObjHasItemNamed(Player, 6049) -> TransferItem(6049, Attachee -> Player) */
    int32_t v_hi[8] = { 0, 6049, 0, 0, 0, 0, 0, 0 };
    int32_t v_tr[8] = { 6049, 0, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_OBJ_HAS_ITEM_NAMED, t_fv, v_hi,
                 ARC_CAMP_SAT_TRANSFER_ITEM, t_xfer, v_tr, SAT_DO_NOTHING, NULL, NULL);
    /* 3: IsFollowingPc(Attachee) -> CreateItem(10079, Player) */
    int32_t v_ci[8] = { 10079, 0, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_IS_FOLLOWING_PC, t_att, NULL,
                 ARC_CAMP_SAT_CREATE_ITEM, t_vf, v_ci, SAT_DO_NOTHING, NULL, NULL);
    /* 4: True -> MarkMapLocation(12, 1) */
    int32_t v_ml[8] = { 12, 1, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL,
                 ARC_CAMP_SAT_MARK_MAP_LOCATION, t_nv, v_ml, SAT_DO_NOTHING, NULL, NULL);
    /* 5: True -> CreateObject(3043, Attachee) */
    int32_t v_co[8] = { 3043, 0, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL,
                 ARC_CAMP_SAT_CREATE_OBJECT, t_vf, v_co, SAT_DO_NOTHING, NULL, NULL);
    /* 6: True -> Damage(Triggerer, 15, 2) */
    int32_t v_dm[8] = { 0, 15, 2, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL,
                 ARC_CAMP_SAT_DAMAGE, t_fvv, v_dm, SAT_DO_NOTHING, NULL, NULL);
    /* 7: True -> HealHp(Player, 10) */
    int32_t v_hh[8] = { 0, 10, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL,
                 ARC_CAMP_SAT_HEAL_HP, t_fv, v_hh, SAT_DO_NOTHING, NULL, NULL);
    /* 8: True -> HealFatigue(Player, 5) */
    int32_t v_hf[8] = { 0, 5, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL,
                 ARC_CAMP_SAT_HEAL_FATIGUE, t_fv, v_hf, SAT_DO_NOTHING, NULL, NULL);
    /* 9: True -> Kill(Attachee) */
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL,
                 ARC_CAMP_SAT_KILL, t_att, NULL, SAT_DO_NOTHING, NULL, NULL);
    /* 10: ObjIsDead(Attachee) -> FloatLine(42, Attachee) */
    int32_t v_fl[8] = { 42, 0, 0, 0, 0, 0, 0, 0 };
    sb_add_entry(&sb, SCT_OBJ_IS_DEAD, t_att, NULL,
                 SAT_FLOAT_LINE, t_nv, v_fl, SAT_DO_NOTHING, NULL, NULL);

    arc_scr *scr = NULL;
    EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
    free(sb.buf);

    for (int sap = 0; sap < 11; sap++) {
        arc_vm_result res;
        EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 1, 200, sap, &res), ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 0);
    }
    EXPECT_EQ(ctx.pc_gold, 200);
    EXPECT_EQ(ctx.xp, 350);
    EXPECT_EQ(ctx.transferred_item, 6049);
    EXPECT_EQ(ctx.created_item, 10079);
    EXPECT_EQ(ctx.marked_loc, 12);
    EXPECT_EQ(ctx.marked_state, 1);
    EXPECT_EQ(ctx.created_obj, 3043);
    EXPECT_EQ(ctx.dmg_taken, 15);
    EXPECT_EQ(ctx.dmg_type, 2);
    EXPECT_EQ(ctx.target_dead, 1);
    EXPECT_EQ(ctx.hp, 0);
    EXPECT_EQ(ctx.fatigue, 25);
    EXPECT_EQ(ctx.float_msgs, 1);
    EXPECT_EQ(ctx.last_float, 42);

    arc_scr_free(scr);
}

typedef struct {
    int calls;
    int kind;
    int32_t caster, target, value;
} extra_action_ctx;

static int extra_cast(void *user, int32_t caster, int32_t target, int32_t spell) {
    extra_action_ctx *ctx = (extra_action_ctx *)user;
    ctx->calls++; ctx->kind = 1; ctx->caster = caster;
    ctx->target = target; ctx->value = spell;
    return 1;
}

static int extra_record(void *user, int kind, int32_t target, int32_t value) {
    extra_action_ctx *ctx = (extra_action_ctx *)user;
    ctx->calls++; ctx->kind = kind; ctx->target = target; ctx->value = value;
    return 1;
}

static int extra_add_rep(void *user, int32_t target, int32_t value) {
    return extra_record(user, 2, target, value);
}
static int extra_remove_rep(void *user, int32_t target, int32_t value) {
    return extra_record(user, 3, target, value);
}
static int extra_heal_poison(void *user, int32_t target, int32_t value) {
    return extra_record(user, 4, target, value);
}

static int kill_loop_follower(void *user, int32_t target) {
    arc_ai_critter *followers = user;
    for (int i = 0; i < 4; i++) {
        if (followers[i].id == (uint32_t)target) {
            followers[i].is_dead = 1;
            followers[i].leader_id = 0;
            return 1;
        }
    }
    return 0;
}

static void test_follower_loops(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    cfg.p1_pc_handle = 100;
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);
    arc_ai_critter followers[4];
    for (int i = 0; i < 4; i++) {
        arc_ai_critter_init(&followers[i], 201u + (uint32_t)i, 0, 0);
        EXPECT_EQ(arc_ai_register_critter(&camp.ai_state, &followers[i]), ARC_AI_OK);
    }
    followers[0].leader_id = 200;
    followers[1].leader_id = 200;
    followers[2].leader_id = 200;
    followers[2].is_dead = 1;
    followers[3].leader_id = 100;

    const uint8_t target[8] = { SFO_CURRENT_LOOPED_OBJECT, SVT_NUMBER, SVT_NUMBER };
    const uint8_t assign[8] = { SFO_LOCAL_OBJECT, SFO_CURRENT_LOOPED_OBJECT };
    const int32_t xy[8] = { 0, 9, 12 };
    for (int stop_early = 0; stop_early <= 1; stop_early++) {
        test_scr_buf sb = { 0 };
        arc_scr *scr = NULL;
        arc_vm_result res;
        const uint8_t set[8] = { stop_early ? SFO_ANY_FOLLOWER : SFO_EVERY_FOLLOWER };
        sb_init_header(&sb, "follower_loop", 5);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_LOOP_FOR, set, NULL, 0, NULL, NULL);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ARC_CAMP_SAT_ASSIGN_OBJ, assign, NULL,
                     0, NULL, NULL);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ARC_CAMP_SAT_SET_DAY_STANDPOINT,
                     target, xy, 0, NULL, NULL);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, stop_early ? SAT_LOOP_BREAK : SAT_DO_NOTHING,
                     NULL, NULL, 0, NULL, NULL);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_LOOP_END, NULL, NULL, 0, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
        free(sb.buf);
        followers[1].standpoint.day_x = 0;
        EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res),
                  ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 0);
        EXPECT_EQ(camp.vmstate.cur->local_obj, stop_early ? 201 : 202);
        EXPECT_EQ(followers[0].standpoint.day_x, 9);
        EXPECT_EQ(followers[0].standpoint.day_y, 12);
        EXPECT_EQ(followers[1].standpoint.day_x, stop_early ? 0 : 9);
        EXPECT_EQ(followers[2].standpoint.day_x, 0);
        EXPECT_EQ(followers[3].standpoint.day_x, 0);
        arc_scr_free(scr);
    }

    for (int i = 0; i < 3; i++) {
        followers[i].is_dead = 0;
        followers[i].leader_id = 200;
    }
    camp.cfg.user_ctx = followers;
    camp.cfg.party.act_kill = kill_loop_follower;
    test_scr_buf sb = { 0 };
    arc_scr *scr = NULL;
    arc_vm_result res;
    const uint8_t set[8] = { SFO_EVERY_FOLLOWER };
    sb_init_header(&sb, "mutating_follower_loop", 3);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_LOOP_FOR, set, NULL, 0, NULL, NULL);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ARC_CAMP_SAT_KILL, target, NULL,
                 0, NULL, NULL);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_LOOP_END, NULL, NULL, 0, NULL, NULL);
    EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
    free(sb.buf);
    EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res),
              ARC_CAMPAIGN_OK);
    EXPECT_EQ(res.halted, 0);
    for (int i = 0; i < 3; i++) {
        EXPECT_EQ(followers[i].is_dead, 1);
        EXPECT_EQ(followers[i].leader_id, 0);
    }
    EXPECT_EQ(followers[3].is_dead, 0);
    EXPECT_EQ(followers[3].leader_id, 100);
    arc_scr_free(scr);
}

static void test_campaign_critter_actions(void) {
    arc_campaign camp;
    EXPECT_EQ(arc_campaign_init(&camp, NULL), ARC_CAMPAIGN_OK);
    arc_ai_critter c;
    arc_ai_critter_init(&c, 100, -3, 10);
    EXPECT_EQ(arc_ai_register_critter(&camp.ai_state, &c), ARC_AI_OK);
    EXPECT_EQ(arc_mt_critter_add(&camp.mt_state, 100, 50, -20), ARC_MT_OK);
    arc_combat_actor other = { .id = 200, .x = 5, .y = 7 };
    EXPECT_EQ(arc_combat_add_actor(&camp.combat, &other), ARC_COMBAT_OK);

    const uint8_t standpoint[8] = { SFO_TRIGGERER, SVT_NUMBER, SVT_NUMBER };
    const uint8_t aptitude[8] = { SFO_TRIGGERER, SVT_GLOBAL_VAR };
    const uint8_t distance[8] = { SFO_TRIGGERER, SFO_ATTACHEE, SVT_GLOBAL_VAR };
    const int32_t xy[8] = { 0, -4, 17 };
    const int32_t dest[8] = { 0, 1, 2 };
    test_scr_buf sb = { 0 };
    arc_scr *scr = NULL;
    arc_vm_result res;
    sb_init_header(&sb, "critter_actions", 3);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ARC_CAMP_SAT_SET_NIGHT_STANDPOINT,
                 standpoint, xy, 0, NULL, NULL);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ARC_CAMP_SAT_GET_MT_ADJ,
                 aptitude, dest, 0, NULL, NULL);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ARC_CAMP_SAT_DISTANCE_BETWEEN,
                 distance, dest, 0, NULL, NULL);
    EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
    free(sb.buf);
    EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res),
              ARC_CAMPAIGN_OK);
    EXPECT_EQ(res.halted, 0);
    EXPECT_EQ(c.standpoint.night_x, -4);
    EXPECT_EQ(c.standpoint.night_y, 17);
    EXPECT_EQ(c.standpoint.day_x, 0);
    EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_USE, &res),
              ARC_CAMPAIGN_OK);
    EXPECT_EQ(res.halted, 0);
    EXPECT_EQ(camp.vmstate.global_vars[1], -20);
    EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_DESTROY, &res),
              ARC_CAMPAIGN_OK);
    EXPECT_EQ(res.halted, 0);
    EXPECT_EQ(camp.vmstate.global_vars[2], 8);
    EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 300, SAP_DESTROY, &res),
              ARC_CAMPAIGN_OK);
    EXPECT_EQ(res.halted, 1);
    arc_scr_free(scr);
}

static int mock_get_stat(void *user, int32_t obj, int32_t stat_id, int32_t *out) {
    EXPECT_EQ(obj, 100);
    EXPECT_EQ(stat_id, 4);
    (*(int *)user)++;
    *out = 27;
    return 1;
}

static int mock_toggle_open(void *user, int32_t obj) {
    EXPECT_EQ(obj, 100);
    (*(int *)user)++;
    return 1;
}

static int mock_change_script(void *user, int32_t obj, int32_t sap, int32_t script_id) {
    EXPECT_EQ(obj, 100);
    EXPECT_EQ(sap, 4);
    EXPECT_EQ(script_id, 6);
    (*(int *)user)++;
    return 1;
}

static int mock_set_lock(void *user, int32_t obj, int32_t locked) {
    EXPECT_EQ(obj, 100); EXPECT_EQ(locked, 4);
    (*(int *)user)++;
    return 1;
}

static int mock_reject_toggle(void *user, int32_t obj) {
    (void)user; (void)obj; return 0;
}
static int mock_reject_lock(void *user, int32_t obj, int32_t locked) {
    (void)user; (void)obj; (void)locked; return 0;
}
static int mock_reject_script(void *user, int32_t obj, int32_t sap, int32_t script) {
    (void)user; (void)obj; (void)sap; (void)script; return 0;
}

static int p01_pair(void *user, int32_t a, int32_t b) {
    int *calls = user;
    EXPECT_EQ(a, 100);
    EXPECT_EQ(b, 37);
    ++*calls;
    return 1;
}

static int p01_area(void *user, int32_t *out) {
    ++*(int *)user;
    *out = 42;
    return 1;
}

static void test_p01_actions(void) {
    const int ops[] = { ARC_CAMP_SAT_ADD_BLESSING, ARC_CAMP_SAT_REMOVE_BLESSING,
        ARC_CAMP_SAT_ADD_CURSE, ARC_CAMP_SAT_REMOVE_CURSE, ARC_CAMP_SAT_GET_AREA,
        ARC_CAMP_SAT_ADD_EFFECT,
        ARC_CAMP_SAT_REMOVE_EFFECT, ARC_CAMP_SAT_ACTION_STOP_ATTACKING };
    const uint8_t focus[8] = { SFO_TRIGGERER, SVT_NUMBER };
    const uint8_t area[8] = { SVT_GLOBAL_VAR };
    const int32_t values[8] = { 7, 37 };
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    arc_ai_critter critter;
    int calls = 0;
    cfg.user_ctx = &calls;
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);
    arc_ai_critter_init(&critter, 100, 0, 0);
    EXPECT_EQ(arc_ai_register_critter(&camp.ai_state, &critter), ARC_AI_OK);
    EXPECT_EQ(arc_mt_critter_add(&camp.mt_state, 100, 0, 0), ARC_MT_OK);
    arc_campaign_party_hooks hooks = { .act_add_blessing = p01_pair,
        .act_remove_blessing = p01_pair, .act_add_curse = p01_pair,
        .act_remove_curse = p01_pair, .get_area = p01_area };
    for (size_t i = 0; i < sizeof ops / sizeof ops[0]; ++i) {
        test_scr_buf sb = {0};
        arc_scr *scr = NULL;
        arc_vm_result res;
        const uint8_t *types = i == 4 ? area : focus;
        sb_init_header(&sb, "p01", 1);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, ops[i], types, values, 0, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
        free(sb.buf);
        if (i < 5) {
            memset(&camp.cfg.party, 0, sizeof camp.cfg.party);
            EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res), ARC_CAMPAIGN_OK);
            EXPECT_EQ(res.halted, 1);
            camp.cfg.party = hooks;
        } else {
            EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 999, 200, SAP_EXAMINE, &res), ARC_CAMPAIGN_OK);
            EXPECT_EQ(res.halted, 1);
        }
        if (i == 7) {
            critter.target_id = 200; critter.combat = 1; critter.is_fleeing = 1;
            critter.cmd = ARC_AI_CMD_ATTACK; critter.leader_id = 200;
        }
        EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res), ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 0);
        if (i == 4) EXPECT_EQ(camp.vmstate.global_vars[7], 42);
        if (i == 5) {
            const arc_mt_effect *eff = arc_mt_get_effect(&camp.mt_state, 100, 37);
            EXPECT_EQ(eff != NULL, 1);
            if (eff) { EXPECT_EQ(eff->caster_id, 200); EXPECT_EQ(eff->active, 1); }
        }
        if (i == 6) EXPECT_EQ(arc_mt_get_effect(&camp.mt_state, 100, 37) == NULL, 1);
        if (i == 7) {
            EXPECT_EQ(critter.target_id, 0); EXPECT_EQ(critter.combat, 0);
            EXPECT_EQ(critter.is_fleeing, 0); EXPECT_EQ(critter.cmd, ARC_AI_CMD_FOLLOW);
            critter.leader_id = 0; critter.cmd = ARC_AI_CMD_ATTACK;
            EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res), ARC_CAMPAIGN_OK);
            EXPECT_EQ(critter.cmd, ARC_AI_CMD_WAIT_HERE);
        }
        arc_scr_free(scr);
    }
    EXPECT_EQ(calls, 5);
}

static void test_campaign_stat_and_object_hooks(void) {
    const int32_t opcodes[] = { ARC_CAMP_SAT_GET_STAT, ARC_CAMP_SAT_TOGGLE_OPEN_CLOSED,
                                ARC_CAMP_SAT_CHANGE_SCRIPT, ARC_CAMP_SAT_SET_LOCK_STATE };
    const uint8_t types[][8] = {
        { SFO_TRIGGERER, SVT_NUMBER, SVT_GLOBAL_VAR },
        { SFO_TRIGGERER },
        { SFO_TRIGGERER, SVT_NUMBER, SVT_NUMBER },
        { SFO_TRIGGERER, SVT_NUMBER }
    };
    const int32_t values[8] = { 0, 4, 6 };
    arc_campaign camp;
    int calls = 0;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    cfg.user_ctx = &calls;
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);
    const arc_campaign_party_hooks hooks = {
        .get_stat = mock_get_stat,
        .act_toggle_open = mock_toggle_open,
        .act_change_script = mock_change_script,
        .act_set_lock = mock_set_lock
    };
    for (size_t i = 0; i < sizeof opcodes / sizeof opcodes[0]; i++) {
        test_scr_buf sb = { 0 };
        arc_scr *scr = NULL;
        arc_vm_result res;
        sb_init_header(&sb, "action_hook", 1);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, opcodes[i], types[i], values, 0, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
        free(sb.buf);
        camp.cfg.party = cfg.party;
        EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res),
                  ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 1);
        EXPECT_EQ(camp.act_failclosed, i * 2 + (i == 0 ? 1 : 0));
        EXPECT_EQ(calls, (int)i);
        if (i > 0) {
            camp.cfg.party.act_toggle_open = mock_reject_toggle;
            camp.cfg.party.act_set_lock = mock_reject_lock;
            camp.cfg.party.act_change_script = mock_reject_script;
            EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res), ARC_CAMPAIGN_OK);
            EXPECT_EQ(res.halted, 1);
        }
        camp.cfg.party = hooks;
        EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res),
                  ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 0);
        EXPECT_EQ(calls, (int)i + 1);
        arc_scr_free(scr);
    }
    EXPECT_EQ(camp.vmstate.global_vars[6], 27);
    EXPECT_EQ(camp.act_failclosed, 7);
    EXPECT_EQ(camp.vm_halts, 7);
}

static void test_unsupported_loop(void) {
    test_scr_buf sb = {0};
    arc_scr *scr = NULL;
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    arc_vm_result res;
    const uint8_t tag[8] = { 255 };
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);
    sb_init_header(&sb, "unsupported_loop", 2);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_LOOP_FOR, tag, NULL, 0, NULL, NULL);
    sb_add_entry(&sb, SCT_TRUE, NULL, NULL, SAT_LOOP_END, NULL, NULL, 0, NULL, NULL);
    EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
    free(sb.buf);
    EXPECT_EQ(arc_campaign_fire_script(&camp, scr, 100, 200, SAP_EXAMINE, &res), ARC_CAMPAIGN_OK);
    EXPECT_EQ(res.halted, 1); EXPECT_EQ(res.run_default, 1);
    EXPECT_EQ(camp.act_failclosed, 1); EXPECT_EQ(camp.vm_halts, 1);
    arc_scr_free(scr);
}

static void test_extra_party_actions(void) {
    const int opcodes[] = { SAT_CAST_SPELL, SAT_CAST_SPELL_ON, SAT_ADD_REPUTATION,
                            SAT_REMOVE_REPUTATION, SAT_HEAL_POISON };
    const int kinds[] = { 1, 1, 2, 3, 4 };
    uint8_t one_focus[8] = { SFO_TRIGGERER, SVT_NUMBER };
    uint8_t two_focus[8] = { SFO_TRIGGERER, SFO_ATTACHEE, SVT_NUMBER };
    int32_t values[8] = { 0, 37, 59 };
    extra_action_ctx ctx;
    arc_campaign bare, bound;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    memset(&ctx, 0, sizeof ctx);
    EXPECT_EQ(arc_campaign_init(&bare, &cfg), ARC_CAMPAIGN_OK);
    cfg.user_ctx = &ctx;
    cfg.party.act_cast_spell = extra_cast;
    cfg.party.act_add_reputation = extra_add_rep;
    cfg.party.act_remove_reputation = extra_remove_rep;
    cfg.party.act_heal_poison = extra_heal_poison;
    EXPECT_EQ(arc_campaign_init(&bound, &cfg), ARC_CAMPAIGN_OK);

    for (size_t i = 0; i < sizeof opcodes / sizeof opcodes[0]; i++) {
        test_scr_buf sb = { NULL, 0, 0 };
        arc_scr *scr = NULL;
        arc_vm_result res;
        uint64_t before = bare.act_unverified;
        sb_init_header(&sb, "extra_actions", 1);
        sb_add_entry(&sb, SCT_TRUE, NULL, NULL, opcodes[i],
                     i == 1 ? two_focus : one_focus, values, SAT_DO_NOTHING, NULL, NULL);
        EXPECT_EQ(arc_scr_parse(sb.buf, sb.len, &scr), ARC_SCR_OK);
        free(sb.buf);
        EXPECT_EQ(arc_campaign_fire_script(&bare, scr, 101, 202, 0, &res), ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 1);
        EXPECT_EQ(bare.act_unverified, before + 1);
        memset(&ctx, 0, sizeof ctx);
        EXPECT_EQ(arc_campaign_fire_script(&bound, scr, 101, 202, 0, &res), ARC_CAMPAIGN_OK);
        EXPECT_EQ(res.halted, 0);
        EXPECT_EQ(ctx.calls, 1);
        EXPECT_EQ(ctx.kind, kinds[i]);
        EXPECT_EQ(ctx.target, i == 1 ? 202 : 101);
        EXPECT_EQ(ctx.value, i == 1 ? 59 : 37);
        if (i < 2) EXPECT_EQ(ctx.caster, 101);
        arc_scr_free(scr);
    }
}

/* --- ARC-24 (audit #8 pt.1): --game host AI integration contract ---------- */
static void test_campaign_ai_host_integration_arc24(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);
    EXPECT_EQ(arc_campaign_ai_reset(&camp), ARC_AI_OK);
    EXPECT_EQ(arc_campaign_ai_count(&camp), 0);

    /* Host id scheme: reserved high-bit PC/follower ids + ARC-32
     * slot-derived mob instance ids (art ids are no longer AI keys). */
    arc_campaign_ai_desc pc;
    memset(&pc, 0, sizeof pc);
    pc.id = 0x80000001u; pc.x = 10; pc.y = 10; pc.hp = 40; pc.max_hp = 40;
    pc.is_pc = 1;
    EXPECT_EQ(arc_campaign_ai_register(&camp, &pc), ARC_AI_OK);
    /* Party stance pin (exactly what the --game host applies after the
     * register): engaged foes can select the PC via the §8 known-reaction
     * rule — the mirror of set_engaged's self-defense pin. */
    {
        arc_ai_critter *p = arc_campaign_ai_find(&camp, 0x80000001u);
        EXPECT(p != NULL);
        p->reaction_known = 1;
        p->reaction = camp.ai_state.cfg.hostile_reaction_thresh - 1;
    }

    arc_campaign_ai_desc foll;
    memset(&foll, 0, sizeof foll);
    foll.id = 0x80000002u; foll.x = 10; foll.y = 14; foll.hp = 25;
    foll.max_hp = 30; foll.leader_id = 0x80000001u;
    EXPECT_EQ(arc_campaign_ai_register(&camp, &foll), ARC_AI_OK);

    arc_ai_critter *f = arc_campaign_ai_find(&camp, 0x80000002u);
    EXPECT(f != NULL);
    EXPECT_EQ(f->leader_id, 0x80000001u);
    EXPECT_EQ(f->cmd, ARC_AI_CMD_FOLLOW);

    /* Follower commands route through the AI API (not a HUD field): the
     * WAIT_HERE order changes the decision to IDLE on the next tick. */
    EXPECT_EQ(arc_campaign_ai_command(&camp, 0x80000002u,
                                      ARC_AI_CMD_WAIT_HERE), ARC_AI_OK);
    EXPECT_EQ(f->cmd, ARC_AI_CMD_WAIT_HERE);
    (void)arc_campaign_ai_tick(&camp, NULL);
    EXPECT_EQ(arc_campaign_ai_last_decision(&camp, 0x80000002u),
              ARC_AI_DECISION_IDLE);
    EXPECT_EQ(arc_campaign_ai_command(&camp, 0x80000002u,
                                      ARC_AI_CMD_FOLLOW), ARC_AI_OK);

    /* Duplicate id refused fail-closed. */
    arc_campaign_ai_desc dup = pc;
    EXPECT_EQ(arc_campaign_ai_register(&camp, &dup), ARC_AI_EINVAL);

    /* Sync is the host's authoritative scene -> pool push. */
    EXPECT_EQ(arc_campaign_ai_sync(&camp, 0x80000002u, 12, 15, 22), ARC_AI_OK);
    EXPECT_EQ(f->x, 12);
    EXPECT_EQ(f->y, 15);
    EXPECT_EQ(f->hp, 22);

    /* Tick: the PC is never decided (player-driven); a worldless tick makes
     * no step (decide steps only through arc_coop_plan_step). */
    EXPECT(arc_campaign_ai_tick(&camp, NULL) != 0);
    EXPECT_EQ(arc_campaign_ai_last_decision(&camp, 0x80000001u),
              ARC_AI_DECISION_NONE);
    EXPECT_EQ(f->x, 12);
    EXPECT_EQ(f->y, 15);

    /* Hostile .mob NPC: un-decoded reaction is NOT hostile (fail-closed
     * default); set_engaged pins self-defense + target and the tick decides
     * ATTACK with the target in reach. */
    arc_campaign_ai_desc foe;
    memset(&foe, 0, sizeof foe);
    foe.id = 77u; foe.x = 11; foe.y = 10; foe.hp = 30; foe.max_hp = 30;
    foe.attack_range = 1;
    EXPECT_EQ(arc_campaign_ai_register(&camp, &foe), ARC_AI_OK);
    (void)arc_campaign_ai_tick(&camp, NULL);
    EXPECT(arc_campaign_ai_last_decision(&camp, 77u) !=
           ARC_AI_DECISION_ATTACK);
    EXPECT_EQ(arc_campaign_ai_set_engaged(&camp, 77u, 0x80000001u, 1),
              ARC_AI_OK);
    arc_ai_critter *fc2 = arc_campaign_ai_find(&camp, 77u);
    EXPECT_EQ(fc2->combat, 1);
    EXPECT_EQ(fc2->target_id, 0x80000001u);
    EXPECT_EQ(fc2->reaction_known, 1);
    (void)arc_campaign_ai_tick(&camp, NULL);
    EXPECT_EQ(arc_campaign_ai_last_decision(&camp, 77u),
              ARC_AI_DECISION_ATTACK);

    /* Disengage clears combat + target (the fight-ended host path). */
    EXPECT_EQ(arc_campaign_ai_set_engaged(&camp, 77u, 0, 0), ARC_AI_OK);
    EXPECT_EQ(fc2->combat, 0);
    EXPECT_EQ(fc2->target_id, 0u);

    /* Death via sync freezes the critter: no decision, no movement. */
    EXPECT_EQ(arc_campaign_ai_sync(&camp, 77u, 11, 10, 0), ARC_AI_OK);
    EXPECT_EQ(fc2->is_dead, 1);
    (void)arc_campaign_ai_tick(&camp, NULL);
    EXPECT_EQ(fc2->x, 11);
    EXPECT_EQ(fc2->y, 10);

    /* Unregister is symmetric; reset empties the pool. */
    EXPECT_EQ(arc_campaign_ai_unregister(&camp, 0x80000002u), ARC_AI_OK);
    EXPECT(arc_campaign_ai_find(&camp, 0x80000002u) == NULL);
    EXPECT_EQ(arc_campaign_ai_unregister(&camp, 0x80000002u), ARC_AI_EINVAL);
    EXPECT_EQ(arc_campaign_ai_reset(&camp), ARC_AI_OK);
    EXPECT_EQ(arc_campaign_ai_count(&camp), 0);
}

/* --- ARC-32 (audit #8 rest): graphic identity is not instance identity ----
 * The --game host used the .mob art id as the AI registration key, so two
 * NPCs sharing one graphic shared one pool entry (syncs overwrote each
 * other's position/hp, apply/unregister hit the shared entry). The contract
 * now: slot-derived instance ids (arc_campaign_mob_ai_id) — unique, nonzero,
 * high-bit clear — give every live mob its OWN entry with independent
 * sync/engagement/unregister; duplicate-id registration stays refused
 * fail-closed (that guard is the caller's bug net, not the id scheme). */
static void test_campaign_ai_instance_identity_arc32(void) {
    arc_campaign camp;
    arc_campaign_cfg cfg = arc_campaign_cfg_default();
    EXPECT_EQ(arc_campaign_init(&camp, &cfg), ARC_CAMPAIGN_OK);

    /* Id scheme invariants: unique, nonzero, high-bit clear (the reserved
     * PC/follower ids cannot collide), fail-closed past the range. */
    uint32_t a = arc_campaign_mob_ai_id(0);
    uint32_t b = arc_campaign_mob_ai_id(1);
    EXPECT(a != 0u && b != 0u && a != b);
    EXPECT((a & 0x80000000u) == 0u && (b & 0x80000000u) == 0u);
    EXPECT(a != 0x80000001u && a != 0x80000002u);
    EXPECT(b != 0x80000001u && b != 0x80000002u);
    for (uint32_t s = 2; s < 4096u; s++) {
        EXPECT(arc_campaign_mob_ai_id(s) != a);
        EXPECT(arc_campaign_mob_ai_id(s) != b);
    }
    EXPECT_EQ(arc_campaign_mob_ai_id(0xFFFFFFFFu), 0u);

    /* Two mobs with the SAME art id (identical descs except the instance
     * id): both register — no fail-closed skip for graphic duplicates. */
    arc_campaign_ai_desc m;
    memset(&m, 0, sizeof m);
    m.x = 30; m.y = 40; m.hp = 12; m.max_hp = 12; m.attack_range = 1;
    arc_campaign_ai_desc m1 = m; m1.id = a;
    arc_campaign_ai_desc m2 = m; m2.id = b;
    EXPECT_EQ(arc_campaign_ai_register(&camp, &m1), ARC_AI_OK);
    EXPECT_EQ(arc_campaign_ai_register(&camp, &m2), ARC_AI_OK);
    EXPECT_EQ(arc_campaign_ai_count(&camp), 2);

    /* Independent syncs: one entry moves / drops hp, the other is proof
     * against the old shared-entry overwrite. */
    EXPECT_EQ(arc_campaign_ai_sync(&camp, a, 31, 42, 3), ARC_AI_OK);
    arc_ai_critter *c1 = arc_campaign_ai_find(&camp, a);
    arc_ai_critter *c2 = arc_campaign_ai_find(&camp, b);
    EXPECT(c1 != NULL && c2 != NULL && c1 != c2);
    EXPECT_EQ(c1->x, 31); EXPECT_EQ(c1->y, 42); EXPECT_EQ(c1->hp, 3);
    EXPECT_EQ(c2->x, 30); EXPECT_EQ(c2->y, 40); EXPECT_EQ(c2->hp, 12);

    /* Independent engagement: one fights, the other stays peaceful. */
    EXPECT_EQ(arc_campaign_ai_set_engaged(&camp, a, 0x80000001u, 1),
              ARC_AI_OK);
    EXPECT_EQ(c1->combat, 1);
    EXPECT_EQ(c2->combat, 0);

    /* Independent unregister: the survivor keeps its own entry. */
    EXPECT_EQ(arc_campaign_ai_unregister(&camp, a), ARC_AI_OK);
    EXPECT(arc_campaign_ai_find(&camp, a) == NULL);
    c2 = arc_campaign_ai_find(&camp, b);
    EXPECT(c2 != NULL);
    EXPECT_EQ(c2->x, 30); EXPECT_EQ(c2->y, 40); EXPECT_EQ(c2->hp, 12);
    EXPECT_EQ(arc_campaign_ai_unregister(&camp, b), ARC_AI_OK);
    EXPECT_EQ(arc_campaign_ai_count(&camp), 0);

    /* ARC-39: map transition/reload resets AI pool and drops prior hostility */
    EXPECT_EQ(arc_campaign_ai_register(&camp, &m1), ARC_AI_OK);
    EXPECT_EQ(arc_campaign_ai_set_engaged(&camp, a, 0x80000001u, 1), ARC_AI_OK);
    EXPECT(arc_campaign_ai_find(&camp, a)->combat == 1);
    EXPECT_EQ(arc_campaign_ai_reset(&camp), ARC_AI_OK);
    EXPECT_EQ(arc_campaign_ai_count(&camp), 0);
    EXPECT(arc_campaign_ai_find(&camp, a) == NULL);
}

/* --- Main runner ---------------------------------------------------------- */
int main(void) {
    printf("=== test_campaign (B-127 / D-132) ===\n");

    test_campaign_vertical_slice_playthrough();
    test_campaign_coop_p2_disconnect_and_story_preemption();
    test_campaign_shared_timeevent_multiplexer();
    test_campaign_determinism();
    test_campaign_combat_timeevent_drain_regression();
    test_campaign_combat_clock_monotonicity_regression();
    test_campaign_dialog_failure_gate_leak_regression();
    test_campaign_bounded_dsl_slice_regression();
    test_campaign_reentrant_script_vmstate_cur_regression();
    test_party_vm_hooks();
    test_follower_loops();
    test_campaign_critter_actions();
    test_campaign_stat_and_object_hooks();
    test_unsupported_loop();
    test_p01_actions();
    test_extra_party_actions();
    test_campaign_ai_host_integration_arc24();
    test_campaign_ai_instance_identity_arc32();

    if (g_fails > 0) {
        printf("FAILED: %d test failure(s)\n", g_fails);
        return 1;
    }
    printf("ALL TESTS PASSED\n");
    return 0;
}
