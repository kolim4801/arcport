/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unified Campaign Host & End-to-End Playable Slice coordinator (B-127 / D-132).
 *
 * Implements the buildable unified coordinator across script, dialogue, quest,
 * combat, AI, magick/tech, inventory/barter, worldmap, timeevent and co-op.
 * ZERO heap allocations (libc malloc/free forbidden), pure C11, integer-only,
 * float-free (D-025/D-026).
 */

#include "game/campaign.h"
#include "game/barter.h"
#include "map/objfield.h"
#include <stdio.h>
#include <string.h>

/* Forward declarations */
static void    campaign_on_unknown_action(void *user, int32_t opcode,
                                          unsigned long total);
static int32_t campaign_get_story_state(void *user);
static void    campaign_set_story_state(void *user, int32_t val);
static int     campaign_operand_signature(void *user, int is_action, int32_t opcode,
                                          arc_vm_opkind sig[ARC_SCR_NOPERANDS]);
static int     campaign_eval_condition(void *user, const arc_vm_call *call, int *out);
static int     campaign_run_action(void *user, const arc_vm_call *call);
static int     campaign_iter_step(void *user, int32_t set_kind, int32_t triggerer,
                                  int32_t attachee, uint32_t *cursor, int32_t *elem_out);
static void    campaign_float_line(void *user, int32_t msg, int32_t obj);
static void    campaign_print_line(void *user, int32_t msg);
static void    campaign_dialog_start(void *user, int32_t dlg, int32_t line,
                                     int32_t triggerer, int32_t attachee);

/* vmstate delegation wrappers forwarding &camp->vmstate (Step 3 item 1) */
static int32_t campaign_get_global_var(void *u, int32_t i) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.get_global_var(&c->vmstate, i);
}
static void campaign_set_global_var(void *u, int32_t i, int32_t v) {
    arc_campaign *c = (arc_campaign *)u;
    c->vmstate.host.set_global_var(&c->vmstate, i, v);
}
static int campaign_get_global_flag(void *u, int32_t i) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.get_global_flag(&c->vmstate, i);
}
static void campaign_set_global_flag(void *u, int32_t i, int s) {
    arc_campaign *c = (arc_campaign *)u;
    c->vmstate.host.set_global_flag(&c->vmstate, i, s);
}
static int32_t campaign_get_local_var(void *u, int32_t i) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.get_local_var(&c->vmstate, i);
}
static void campaign_set_local_var(void *u, int32_t i, int32_t v) {
    arc_campaign *c = (arc_campaign *)u;
    c->vmstate.host.set_local_var(&c->vmstate, i, v);
}
static int32_t campaign_get_counter(void *u, int32_t i) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.get_counter(&c->vmstate, i);
}
static void campaign_set_counter(void *u, int32_t i, int32_t v) {
    arc_campaign *c = (arc_campaign *)u;
    c->vmstate.host.set_counter(&c->vmstate, i, v);
}
static int campaign_get_local_flag(void *u, int32_t i) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.get_local_flag(&c->vmstate, i);
}
static void campaign_set_local_flag(void *u, int32_t i, int s) {
    arc_campaign *c = (arc_campaign *)u;
    c->vmstate.host.set_local_flag(&c->vmstate, i, s);
}
static int32_t campaign_get_pc_var(void *u, int32_t i) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.get_pc_var(&c->vmstate, i);
}
static void campaign_set_pc_var(void *u, int32_t i, int32_t v) {
    arc_campaign *c = (arc_campaign *)u;
    c->vmstate.host.set_pc_var(&c->vmstate, i, v);
}
static int campaign_get_pc_flag(void *u, int32_t i) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.get_pc_flag(&c->vmstate, i);
}
static void campaign_set_pc_flag(void *u, int32_t i, int s) {
    arc_campaign *c = (arc_campaign *)u;
    c->vmstate.host.set_pc_flag(&c->vmstate, i, s);
}
static int32_t campaign_resolve_focus(void *u, int sfo, int32_t tr, int32_t at) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.resolve_focus(&c->vmstate, sfo, tr, at);
}
static int32_t campaign_random(void *u, int32_t lo, int32_t hi) {
    arc_campaign *c = (arc_campaign *)u;
    return c->vmstate.host.random(&c->vmstate, lo, hi);
}

static int  campaign_dlg_gate_ask(void *user, int player, arc_dlg_subui subui, arc_dlg_verb verb);
static void campaign_dlg_gate_open(void *user, arc_dlg_subui subui);
static void campaign_dlg_gate_close(void *user);
static void campaign_dlg_gate_break(void *user);
static int  campaign_dlg_eval_cond(void *user, const char *cond, size_t cond_len, int *out_ok);
static int  campaign_dlg_exec_actions(void *user, const char *actions, size_t actions_len,
                                      arc_dlg_subui *out_subui);
static int  campaign_dlg_exec_actions_jump(void *user, const char *actions, size_t actions_len,
                                           arc_dlg_subui *out_subui, int32_t *out_jump_line);

static void campaign_combat_on_hook(void *user, int sap, uint32_t recipient_id);
static int  campaign_te_handler(const arc_timeevent *ev, void *user);

/* Clock synchronization between TB/RT combat clock and campaign time (C-2) */
static void sync_sim_time(arc_campaign *camp) {
    if (!camp) return;
    if (camp->combat.sim_time_ms > camp->sim_time_ms) {
        camp->sim_time_ms = camp->combat.sim_time_ms;
    } else {
        camp->combat.sim_time_ms = camp->sim_time_ms;
    }
}

/* --- Error string mapping ------------------------------------------------ */
const char *arc_campaign_strerror(int code) {
    switch (code) {
        case ARC_CAMPAIGN_OK:          return "OK";
        case ARC_CAMPAIGN_EINVAL:      return "invalid argument";
        case ARC_CAMPAIGN_EDENIED:     return "action denied by co-op ownership gate";
        case ARC_CAMPAIGN_ENOENT:      return "entity not found";
        case ARC_CAMPAIGN_EFULL:       return "capacity full";
        case ARC_CAMPAIGN_ESTATE:      return "invalid state";
        case ARC_CAMPAIGN_EUNVERIFIED: return "unverified opcode or token";
        default:                       return "unknown campaign error";
    }
}

/* --- Configuration defaults ---------------------------------------------- */
arc_campaign_cfg arc_campaign_cfg_default(void) {
    arc_campaign_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.rng_seed = 12345u;
    return cfg;
}

/* --- Lifecycle & Initialization ------------------------------------------ */
int arc_campaign_init(arc_campaign *camp, const arc_campaign_cfg *cfg) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;

    memset(camp, 0, sizeof(*camp));
    if (cfg) {
        camp->cfg = *cfg;
    } else {
        camp->cfg = arc_campaign_cfg_default();
    }
    if (camp->cfg.rng_seed == 0u) {
        camp->cfg.rng_seed = 12345u;
    }

    /* 1. Co-op SA-19 Ownership Gate */
    arc_coop_owned_init(&camp->coop_owned, camp->cfg.p2_present);

    /* 2. Script VM State & Host Composition */
    arc_vmstate_init(&camp->vmstate, camp->cfg.rng_seed);
    camp->vm_host.user = camp;
    camp->vm_host.get_global_var    = campaign_get_global_var;
    camp->vm_host.set_global_var    = campaign_set_global_var;
    camp->vm_host.get_global_flag   = campaign_get_global_flag;
    camp->vm_host.set_global_flag   = campaign_set_global_flag;
    camp->vm_host.get_local_var     = campaign_get_local_var;
    camp->vm_host.set_local_var     = campaign_set_local_var;
    camp->vm_host.get_counter       = campaign_get_counter;
    camp->vm_host.set_counter       = campaign_set_counter;
    camp->vm_host.get_local_flag    = campaign_get_local_flag;
    camp->vm_host.set_local_flag    = campaign_set_local_flag;
    camp->vm_host.get_pc_var        = campaign_get_pc_var;
    camp->vm_host.set_pc_var        = campaign_set_pc_var;
    camp->vm_host.get_pc_flag       = campaign_get_pc_flag;
    camp->vm_host.set_pc_flag       = campaign_set_pc_flag;
    camp->vm_host.resolve_focus     = campaign_resolve_focus;
    camp->vm_host.random            = campaign_random;

    camp->vm_host.get_story_state   = campaign_get_story_state;
    camp->vm_host.set_story_state   = campaign_set_story_state;
    camp->vm_host.operand_signature = campaign_operand_signature;
    camp->vm_host.eval_condition    = campaign_eval_condition;
    camp->vm_host.run_action        = campaign_run_action;
    camp->vm_host.iter_step         = campaign_iter_step;
    camp->vm_host.on_unknown_action = campaign_on_unknown_action;
    camp->vm_host.float_line        = campaign_float_line;
    camp->vm_host.print_line        = campaign_print_line;
    camp->vm_host.dialog_start      = campaign_dialog_start;

    if (camp->cfg.p1_pc_handle > 0) {
        arc_vmstate_set_pc(&camp->vmstate, 0, camp->cfg.p1_pc_handle);
    }
    if (camp->cfg.p2_companion_handle > 0) {
        arc_vmstate_set_pc(&camp->vmstate, 1, camp->cfg.p2_companion_handle);
    }
    arc_vmstate_set_active_pc(&camp->vmstate, 0);

    /* 3. Quest & Journal Store */
    arc_quest_cfg qcfg;
    arc_quest_cfg_default(&qcfg);
    if (arc_quest_init(&camp->quests, &qcfg) != ARC_QUEST_OK) {
        return ARC_CAMPAIGN_EINVAL;
    }

    /* 4. Shared TimeEvent Priority Queue (zero-heap, static buffer) */
    if (arc_timeevent_queue_init_buf(&camp->time_queue, camp->time_events,
                                     ARC_CAMPAIGN_MAX_TIMEEVENTS) != ARC_TIMEEVENT_OK) {
        return ARC_CAMPAIGN_EINVAL;
    }

    /* 5. Combat Subsystem (wired to campaign multiplexer via unhandled_te_fn, C-1) */
    arc_combat_cfg ccfg = arc_combat_default_cfg();
    ccfg.on_hook = campaign_combat_on_hook;
    ccfg.hook_user = camp;
    ccfg.splitmix_seed = camp->cfg.rng_seed;
    ccfg.coop_gate = &camp->coop_owned;
    ccfg.unhandled_te_fn = campaign_te_handler;
    ccfg.unhandled_te_user = camp;
    if (arc_combat_init(&camp->combat, &ccfg, &camp->time_queue) != ARC_COMBAT_OK) {
        return ARC_CAMPAIGN_EINVAL;
    }

    /* 6. AI Subsystem + ARC-08 critter pool (start empty; the host registers
     * map critters after the map data is loaded). */
    arc_ai_cfg acfg = arc_ai_cfg_default();
    arc_ai_state_init(&camp->ai_state, &acfg, NULL);
    memset(camp->ai_pool, 0, sizeof(camp->ai_pool));
    memset(camp->ai_last_decision, 0, sizeof(camp->ai_last_decision));
    memset(camp->ai_leader_counted, 0, sizeof(camp->ai_leader_counted));
    camp->ai_tick_count = 0;

    /* 7. Magick and Tech Subsystem */
    arc_mt_state_init(&camp->mt_state, ARC_MT_FLOOR_BLOCK, (uint64_t)camp->cfg.rng_seed);
    arc_mt_coop_init(&camp->mt_coop,
                     (uint32_t)camp->cfg.p1_pc_handle,
                     (uint32_t)camp->cfg.p2_companion_handle,
                     0,
                     &camp->coop_owned);

    /* 8. Inventory & Barter */
    camp->inv = camp->cfg.inv_world;
    memset(&camp->barter_rules, 0, sizeof(camp->barter_rules));
    camp->barter_rules.price = arc_barter_arcanum_price;
    camp->barter_rules.buy_num    = ARC_BARTER_BUY_NUM;
    camp->barter_rules.buy_den    = ARC_BARTER_BUY_DEN;
    camp->barter_rules.sell_num   = ARC_BARTER_SELL_NUM;
    camp->barter_rules.sell_den   = ARC_BARTER_SELL_DEN;
    camp->barter_rules.price_floor = ARC_BARTER_FLOOR;
    camp->barter_rules.haggle_span = ARC_BARTER_SPAN;

    /* 9. Dialogue Runner & Dialog(4) Bridge */
    arc_dlg_runner_hooks dhooks;
    memset(&dhooks, 0, sizeof(dhooks));
    dhooks.user         = camp;
    dhooks.gate_ask     = campaign_dlg_gate_ask;
    dhooks.gate_open    = campaign_dlg_gate_open;
    dhooks.gate_close   = campaign_dlg_gate_close;
    dhooks.gate_break   = campaign_dlg_gate_break;
    dhooks.eval_cond         = campaign_dlg_eval_cond;
    dhooks.exec_actions      = campaign_dlg_exec_actions;
    dhooks.exec_actions_jump = campaign_dlg_exec_actions_jump;
    arc_dlg_runner_init(&camp->dlg_runner, &dhooks);

    arc_dlg_pc default_pc = { 10, ARC_DLGRUN_GENDER_MALE, 0 };
    arc_dlg_vm_bridge_init(&camp->dlg_bridge, &camp->dlg_runner, camp->cfg.dlg_src, &default_pc);

    return ARC_CAMPAIGN_OK;
}

/* --- Actor Script Registration ------------------------------------------- */
int arc_campaign_bind_actor_script(arc_campaign *camp, uint32_t actor_id, const arc_scr *scr) {
    if (!camp || actor_id == 0 || !scr) return ARC_CAMPAIGN_EINVAL;

    for (uint32_t i = 0; i < camp->bound_script_count; i++) {
        if (camp->bound_scripts[i].actor_id == actor_id) {
            camp->bound_scripts[i].scr = scr;
            camp->bound_scripts[i].first_fired = 0;  /* new script lifecycle */
            return ARC_CAMPAIGN_OK;
        }
    }

    if (camp->bound_script_count >= ARC_CAMPAIGN_MAX_BOUND_SCRIPTS) {
        return ARC_CAMPAIGN_EFULL;
    }

    camp->bound_scripts[camp->bound_script_count].actor_id = actor_id;
    camp->bound_scripts[camp->bound_script_count].scr = scr;
    camp->bound_scripts[camp->bound_script_count].first_fired = 0;
    camp->bound_script_count++;
    return ARC_CAMPAIGN_OK;
}

/* ARC-06 gate: remove ONE actor's binding (e.g. its object was destroyed).
 * Shifts the tail left — lifecycle dispatchers tolerate mid-iteration
 * removals by re-locating the actor they just fired. */
int arc_campaign_unbind_actor_script(arc_campaign *camp, uint32_t actor_id) {
    if (!camp || actor_id == 0) return ARC_CAMPAIGN_EINVAL;
    for (uint32_t i = 0; i < camp->bound_script_count; i++) {
        if (camp->bound_scripts[i].actor_id == actor_id) {
            for (uint32_t j = i + 1; j < camp->bound_script_count; j++) {
                camp->bound_scripts[j - 1] = camp->bound_scripts[j];
            }
            camp->bound_script_count--;
            camp->bound_scripts[camp->bound_script_count].scr = NULL;
            camp->bound_scripts[camp->bound_script_count].actor_id = 0;
            camp->bound_scripts[camp->bound_script_count].first_fired = 0;
            return ARC_CAMPAIGN_OK;
        }
    }
    return ARC_CAMPAIGN_ENOENT;
}

/* --- ARC-07: Actor Attachment-Point Population (audit #1 part 3) ----------- */

int arc_campaign_fire_actor(arc_campaign *camp, uint32_t actor_id, int sap,
                            int32_t triggerer, arc_vm_result *out) {
    if (!camp || sap < 0 || sap >= SAP_COUNT) return ARC_CAMPAIGN_EINVAL;
    for (uint32_t i = 0; i < camp->bound_script_count; i++) {
        if (camp->bound_scripts[i].actor_id == actor_id) {
            if (!camp->bound_scripts[i].scr) return ARC_CAMPAIGN_ENOENT;
            camp->actor_sap_fires++;
            return arc_campaign_fire_script(camp, camp->bound_scripts[i].scr,
                                            triggerer, (int32_t)actor_id, sap, out);
        }
    }
    return ARC_CAMPAIGN_ENOENT;
}
/* Snapshot-based lifecycle dispatch: scripts fired during the sweep may
 * UNBIND entries (SAT 5 RemoveThisScript) — including actors NOT yet
 * visited, shifting the array arbitrarily. Iterating a snapshot of actor
 * ids and re-resolving each id per step can neither skip an actor nor fire
 * one twice (gate rounds 10-13). */
static arc_campaign_actor_script *find_bound(arc_campaign *camp, uint32_t actor_id) {
    for (uint32_t i = 0; i < camp->bound_script_count; i++) {
        if (camp->bound_scripts[i].actor_id == actor_id) {
            return &camp->bound_scripts[i];
        }
    }
    return NULL;
}

void arc_campaign_on_combat_begin(arc_campaign *camp, int turn_based) {
    (void)turn_based;   /* both modes fire the same lifecycle points (§7.1) */
    if (!camp) return;
    uint32_t ids[ARC_CAMPAIGN_MAX_BOUND_SCRIPTS];
    uint32_t n = camp->bound_script_count;
    for (uint32_t k = 0; k < n; k++) { ids[k] = camp->bound_scripts[k].actor_id; }
    for (uint32_t k = 0; k < n; k++) {
        if (!find_bound(camp, ids[k])) continue;   /* unbound earlier in sweep */
        arc_vm_result res;
        (void)arc_campaign_fire_actor(camp, ids[k], SAP_START_COMBAT,
                                      camp->cfg.p1_pc_handle, &res);
        (void)arc_campaign_fire_actor(camp, ids[k], SAP_ENTER_COMBAT,
                                      camp->cfg.p1_pc_handle, &res);
    }
}

void arc_campaign_on_combat_end(arc_campaign *camp) {
    if (!camp) return;
    uint32_t ids[ARC_CAMPAIGN_MAX_BOUND_SCRIPTS];
    uint32_t n = camp->bound_script_count;
    for (uint32_t k = 0; k < n; k++) { ids[k] = camp->bound_scripts[k].actor_id; }
    for (uint32_t k = 0; k < n; k++) {
        if (!find_bound(camp, ids[k])) continue;
        arc_vm_result res;
        (void)arc_campaign_fire_actor(camp, ids[k], SAP_END_COMBAT,
                                      camp->cfg.p1_pc_handle, &res);
        (void)arc_campaign_fire_actor(camp, ids[k], SAP_EXIT_COMBAT,
                                      camp->cfg.p1_pc_handle, &res);
    }
}

void arc_campaign_on_heartbeat(arc_campaign *camp, int first) {
    if (!camp) return;
    uint32_t ids[ARC_CAMPAIGN_MAX_BOUND_SCRIPTS];
    uint32_t n = camp->bound_script_count;
    for (uint32_t k = 0; k < n; k++) { ids[k] = camp->bound_scripts[k].actor_id; }
    for (uint32_t k = 0; k < n; k++) {
        arc_campaign_actor_script *b = find_bound(camp, ids[k]);
        if (!b) continue;                       /* unbound earlier in sweep  */
        arc_vm_result res;
        if (first) {
            if (b->first_fired) continue;       /* exactly once per binding  */
            b->first_fired = 1;
            camp->sap_first_sends++;
            (void)arc_campaign_fire_actor(camp, ids[k], SAP_FIRST_HEARTBEAT,
                                          camp->cfg.p1_pc_handle, &res);
        } else {
            if (!b->first_fired) continue;      /* regular beats follow the
                                                * first one (§7.1 lifecycle) */
            (void)arc_campaign_fire_actor(camp, ids[k], SAP_HEARTBEAT,
                                          camp->cfg.p1_pc_handle, &res);
        }
    }
}

void arc_campaign_clear_actor_scripts(arc_campaign *camp) {
    if (!camp) return;
    camp->bound_script_count = 0;
}

static int64_t camp_tile_distance(int x0, int y0, int x1, int y1)
{
    int64_t dx = (int64_t)x0 - x1;
    int64_t dy = (int64_t)y0 - y1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    return dx > dy ? dx : dy;
}

static int camp_critter_matches(arc_campaign *camp, int32_t set_kind,
                                int32_t attachee, const arc_ai_critter *c)
{
    uint32_t attached_id = (uint32_t)attachee;
    uint32_t pc_id = (uint32_t)camp->cfg.p1_pc_handle;
    const arc_ai_critter *attached = arc_ai_find_critter(&camp->ai_state, attached_id);
    if (!c || !c->id || c->is_dead) return 0;
    int match;
    switch (set_kind) {
    case SFO_EVERY_FOLLOWER:
    case SFO_ANY_FOLLOWER: {
        uint32_t leader_id = attached_id ? attached_id : pc_id;
        match = leader_id && c->leader_id == leader_id;
        break;
    }
    case SFO_EVERYONE_IN_PARTY:
    case SFO_ANYONE_IN_PARTY:
        match = c->is_pc || (pc_id && c->leader_id == pc_id);
        break;
    case SFO_EVERYONE_IN_VICINITY:
    case SFO_ANYONE_IN_VICINITY:
        match = attached && camp_tile_distance(c->x, c->y, attached->x, attached->y) <= 20;
        break;
    default:
        return 0;
    }
    return match;
}

static int campaign_iter_step(void *user, int32_t set_kind, int32_t triggerer,
                              int32_t attachee, uint32_t *cursor, int32_t *elem_out)
{
    arc_campaign *camp = user;
    if (camp->cfg.iter_next) {
        return camp->cfg.iter_next(camp->cfg.user_ctx, set_kind, triggerer, attachee,
                                   (*cursor)++, elem_out);
    }
    switch (set_kind) {
    case SFO_EVERY_FOLLOWER:
    case SFO_ANY_FOLLOWER:
    case SFO_EVERYONE_IN_PARTY:
    case SFO_ANYONE_IN_PARTY:
    case SFO_EVERYONE_IN_VICINITY:
    case SFO_ANYONE_IN_VICINITY:
        break;
    default:
        return -1;
    }
    uint32_t last_id = *cursor;
    uint32_t best_id = 0;
    for (uint32_t i = 0; i < (uint32_t)camp->ai_state.critter_count; i++) {
        const arc_ai_critter *c = camp->ai_state.critters[i];
        if (c && c->id > last_id && c->id <= (uint32_t)INT32_MAX &&
            (!best_id || c->id < best_id) &&
            camp_critter_matches(camp, set_kind, attachee, c)) {
            best_id = c->id;
        }
    }
    if (best_id) {
        *cursor = best_id;
        *elem_out = (int32_t)best_id;
        return 1;
    }
    return 0;
}

/* --- Script Execution via Host ------------------------------------------- */
int arc_campaign_fire_script(arc_campaign *camp, const arc_scr *scr,
                             int32_t triggerer, int32_t attachee, int sap,
                             arc_vm_result *out) {
    if (!camp || !scr) return ARC_CAMPAIGN_EINVAL;

    /* Preserve outer fire context for re-entrant script fires (M-2) */
    arc_vmstate_inst *prev_cur = camp->vmstate.cur;
    arc_vmstate_begin(&camp->vmstate, attachee, sap);
    arc_vm vm;
    arc_vm_init(&vm, scr, &camp->vm_host);
    arc_vm_result res = arc_vm_fire(&vm, sap, triggerer, attachee);
    if (prev_cur) {
        camp->vmstate.cur = prev_cur;
    }

    camp->vm_fires += vm.fires;
    camp->vm_steps += vm.steps_total;
    camp->vm_halts += vm.halts;
    camp->cond_unverified += vm.cond_unknown;
    for (int i = 0; i < SCT_COUNT; i++) {
        camp->cond_unverified += vm.cond_unverified[i];
    }
    camp->act_unknown += vm.act_unknown;   /* ARC-06: dedicated census      */
    for (int i = 0; i < SAT_COUNT; i++) {
        camp->act_unverified += vm.act_unverified[i];
    }
    camp->act_failclosed += vm.act_failclosed;   /* ARC-19 census           */

    if (out) *out = res;
    return ARC_CAMPAIGN_OK;
}

/* ARC-06: unknown actions (SAT outside 0..141) are skipped per SA-06 §11 but
 * NEVER silently — every occurrence is logged visibly (stderr) and counted in
 * a dedicated census counter that tests assert (act_unknown, kept separate
 * from act_unverified so a garbage opcode can never hide among the merely
 * UNVERIFIED ones). */
static void campaign_on_unknown_action(void *user, int32_t opcode,
                                       unsigned long total) {
    arc_campaign *camp = (arc_campaign *)user;
    (void)camp;   /* the fire-script aggregation owns camp->act_unknown      */
    fprintf(stderr,
            "arcport-campaign: unknown script action opcode %d "
            "(outside 0..%d) skipped [census %lu]\n",
            (int)opcode, (int)SAT_COUNT - 1, total);
}

/* --- Story State Synchronization & VM Host Bridges ----------------------- */
static int32_t campaign_get_story_state(void *user) {    arc_campaign *camp = (arc_campaign *)user;
    return arc_quest_story_state(&camp->quests);
}

static void campaign_set_story_state(void *user, int32_t val) {
    arc_campaign *camp = (arc_campaign *)user;
    (void)arc_quest_exec_action(&camp->quests, ARC_QUEST_SAT_SET_STORY_STATE,
                                val, 0, ARC_QUEST_ORIGIN_SIM);
    camp->vmstate.story_state = arc_quest_story_state(&camp->quests);
}

/* Operand signature precedence (Gap 1):
 * 1. Caller override (host->operand_signature / cfg.operand_sig_override)
 * 2. Firm VM default signature (arc_vm_default_signature: INDEX, DEST, etc.)
 * 3. Candidate census-derived signatures (arc_vm_candidate_signature: VALUE, FOCUS)
 */
static int campaign_operand_signature(void *user, int is_action, int32_t opcode,
                                      arc_vm_opkind sig[ARC_SCR_NOPERANDS]) {
    arc_campaign *camp = (arc_campaign *)user;
    if (camp->cfg.operand_sig_override &&
        camp->cfg.operand_sig_override(camp->cfg.user_ctx, is_action, opcode, sig)) {
        return 1;
    }

    /* Check if firm default signature defines slots for this opcode */
    arc_vm_default_signature(is_action, opcode, sig);
    for (int i = 0; i < ARC_SCR_NOPERANDS; i++) {
        if (sig[i] != ARC_OPK_NONE) {
            return 1;
        }
    }

    /* Fall back to census candidate signatures for unverified opcodes */
    return arc_vm_candidate_signature(is_action, opcode, sig);
}

static int32_t vm_call_val_at(void *ud, int slot) {
    const arc_vm_call *call = (const arc_vm_call *)ud;
    return arc_vm_value(call, slot);
}

static int campaign_eval_condition(void *user, const arc_vm_call *call, int *out) {
    arc_campaign *camp = (arc_campaign *)user;
    int rc = arc_quest_vm_eval_cond(&camp->quests, call->opcode,
                                    vm_call_val_at, (void *)call, out);
    if (rc == ARC_QUEST_OK) {
        return 1;
    }
    const arc_campaign_party_hooks *ph = &camp->cfg.party;
    void *ctx = camp->cfg.user_ctx;
    switch (call->opcode) {
        case SCT_DAYTIME:
            if (ph->eval_daytime) {
                return ph->eval_daytime(ctx, out);
            }
            break;
        case SCT_HAS_GOLD:
            if (ph->eval_has_gold) {
                return ph->eval_has_gold(ctx, arc_vm_focus(call, 0), arc_vm_value(call, 1), out);
            }
            break;
        case SCT_OBJ_HAS_ITEM_NAMED:
            if (ph->eval_has_item) {
                return ph->eval_has_item(ctx, arc_vm_focus(call, 0), arc_vm_value(call, 1), out);
            }
            break;
        case SCT_IS_FOLLOWING_PC:
            if (ph->eval_is_following) {
                return ph->eval_is_following(ctx, arc_vm_focus(call, 0), out);
            }
            break;
        case SCT_OBJ_IS_DEAD:
            if (ph->eval_is_dead) {
                return ph->eval_is_dead(ctx, arc_vm_focus(call, 0), out);
            }
            break;
        default:
            break;
    }
    /* ARC-05: total §5.1 coverage — every remaining SCT_* is answered from
     * the caller's engine-state view (script/cond.h). Fail-closed: no view or
     * not filled -> fall through unresolved -> VM halts, never guesses. */
    if (camp->cfg.build_cond_world) {
        arc_cond_world cw;
        arc_cond_world_init(&cw);
        if (camp->cfg.build_cond_world(camp->cfg.user_ctx, &cw)) {
            int cval = 0;
            if (arc_cond_eval(call, &cw, &cval)) {
                *out = cval;
                return 1;
            }
        }
    }
    if (camp->cfg.ext_eval_cond) {
        return camp->cfg.ext_eval_cond(camp->cfg.user_ctx, call, out);
    }
    return 0; /* Unresolved -> halts entry without guessing */
}

/* --- ARC-07: campaign-direct action helpers (audit #1 part 3) -------------- */

static int camp_actor_position(arc_campaign *camp, uint32_t id, int *x, int *y)
{
    const arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state, id);
    if (c) {
        *x = c->x;
        *y = c->y;
        return 1;
    }
    const arc_combat_actor *a = arc_combat_get_actor_const(&camp->combat, id);
    if (!a) return 0;
    *x = a->x;
    *y = a->y;
    return 1;
}

/* Write a getter result through the SAME scope the VM's write_dest would
 * pick (the slot's own SVT type tag — NUMBER/flag/unknown tags are not
 * destinations). Returns 1 on success; 0 leaves the action visible in the
 * act_unverified census (fail-closed, no guessed destination). */
static int camp_write_first_writable(arc_campaign *camp, const arc_vm_call *call,
                                     int first_slot, int32_t v)
{
    if (!call->ops) { return 0; }
    for (int s = first_slot; s < ARC_SCR_NOPERANDS; s++) {
        int32_t idx = call->ops->value[s];
        switch (call->ops->type[s]) {
        case SVT_COUNTER:    campaign_set_counter(camp, idx, v);    return 1;
        case SVT_GLOBAL_VAR: campaign_set_global_var(camp, idx, v); return 1;
        case SVT_LOCAL_VAR:  campaign_set_local_var(camp, idx, v);  return 1;
        case SVT_PC_VAR:     campaign_set_pc_var(camp, idx, v);     return 1;
        default: break;
        }
    }
    return 0;
}

/* Campaign world clock (C-2): the shared TB/RT combat clock is the single
 * time source; getters derive pure integer fields from sim_time_ms. The
 * int32 results saturate (no overflow, D-025/D-026 integer-only). */
static int32_t camp_hours_since_startup(const arc_campaign *camp)
{
    uint64_t h = camp->sim_time_ms / UINT64_C(3600000);
    return (h > (uint64_t)INT32_MAX) ? INT32_MAX : (int32_t)h;
}

/* Unsaturated hour count for the div/mod getters (gate P2): saturating to
 * INT32_MAX BEFORE %24 froze the hour at 7 forever once the campaign clock
 * passed ~245k years; the day count saturated early the same way. These
 * getters reduce the u64 FIRST, so both stay correct at any clock. */
static uint64_t camp_hours_u64(const arc_campaign *camp)
{
    return camp->sim_time_ms / UINT64_C(3600000);
}

static int32_t camp_minute_of_hour(const arc_campaign *camp)
{
    return (int32_t)((camp->sim_time_ms / UINT64_C(60000)) % UINT64_C(60));
}

/* Drop the binding for `actor_id` (SAT 5 RemoveThisScript). 0 = removed. */
static int camp_unbind_actor(arc_campaign *camp, uint32_t actor_id)
{
    for (uint32_t i = 0; i < camp->bound_script_count; i++) {
        if (camp->bound_scripts[i].actor_id == actor_id) {
            memmove(&camp->bound_scripts[i], &camp->bound_scripts[i + 1],
                    (camp->bound_script_count - i - 1) *
                        sizeof(camp->bound_scripts[i]));
            camp->bound_script_count--;
            return 0;
        }
    }
    return -1;
}

/* ARC-19: returns 1 when SOME layer (quest store / party hook / campaign
 * subsystem / extension) performed the action's effect; 0 when nobody did —
 * the VM then explicitly fails closed (halts the entry) instead of running
 * on with ACT_NEXT as if a pseudo-effect had happened. The act_unverified
 * census counts the occurrence either way. */
static int campaign_run_action(void *user, const arc_vm_call *call) {
    arc_campaign *camp = (arc_campaign *)user;
    int rc = arc_quest_vm_run_action(&camp->quests, call->opcode,
                                     vm_call_val_at, (void *)call, ARC_QUEST_ORIGIN_SIM);
    if (rc == ARC_QUEST_OK) {
        if (call->opcode == ARC_QUEST_SAT_SET_STORY_STATE) {
            camp->vmstate.story_state = arc_quest_story_state(&camp->quests);
        } else if (call->opcode == ARC_QUEST_SAT_GIVE_QUEST_XP) {
            /* ARC-19 review P2: the XP award only counts as HANDLED when the
             * party hook exists AND succeeds — a missing/failing hook must
             * fall through to the fail-closed path (no silent zero-XP). */
            int32_t xp = arc_vm_value(call, camp->quests.cfg.vm_slots.sat_xp_arg0_slot);
            if (xp == 0) {
                xp = arc_vm_value(call, camp->quests.cfg.vm_slots.sat_xp_arg1_slot);
            }
            if (!camp->cfg.party.act_give_quest_xp ||
                !camp->cfg.party.act_give_quest_xp(camp->cfg.user_ctx, xp)) {
                return 0;
            }
        }
        return 1;
    }
    const arc_campaign_party_hooks *ph = &camp->cfg.party;
    void *ctx = camp->cfg.user_ctx;
    int handled = 0;
    switch (call->opcode) {
        case ARC_CAMP_SAT_ADD_BLESSING:
        case ARC_CAMP_SAT_REMOVE_BLESSING:
        case ARC_CAMP_SAT_ADD_CURSE:
        case ARC_CAMP_SAT_REMOVE_CURSE: {
            int (*act)(void *, int32_t, int32_t) =
                call->opcode == ARC_CAMP_SAT_ADD_BLESSING ? ph->act_add_blessing :
                call->opcode == ARC_CAMP_SAT_REMOVE_BLESSING ? ph->act_remove_blessing :
                call->opcode == ARC_CAMP_SAT_ADD_CURSE ? ph->act_add_curse : ph->act_remove_curse;
            if (act) handled = act(ctx, arc_vm_focus(call, 0), arc_vm_value(call, 1));
            break;
        }
        case ARC_CAMP_SAT_ADD_EFFECT: {
            arc_mt_effect eff = {0};
            eff.effect_id = arc_vm_value(call, 1);
            eff.caster_id = (uint32_t)call->attachee;
            eff.active = 1;
            handled = arc_mt_add_effect(&camp->mt_state, (uint32_t)arc_vm_focus(call, 0),
                                        &eff) == ARC_MT_OK;
            break;
        }
        case ARC_CAMP_SAT_REMOVE_EFFECT:
            handled = arc_mt_remove_effect(&camp->mt_state, (uint32_t)arc_vm_focus(call, 0),
                                           arc_vm_value(call, 1)) == ARC_MT_OK;
            break;
        case ARC_CAMP_SAT_ACTION_STOP_ATTACKING: {
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state,
                                                    (uint32_t)arc_vm_focus(call, 0));
            if (c) {
                c->target_id = 0;
                c->combat = 0;
                c->is_fleeing = 0;
                if (c->cmd == ARC_AI_CMD_ATTACK)
                    c->cmd = c->leader_id ? ARC_AI_CMD_FOLLOW : ARC_AI_CMD_WAIT_HERE;
                handled = 1;
            }
            break;
        }
        case ARC_CAMP_SAT_GET_AREA: {
            int32_t area;
            if (ph->get_area && ph->get_area(ctx, &area))
                handled = camp_write_first_writable(camp, call, 0, area);
            break;
        }
        case ARC_CAMP_SAT_ASSIGN_OBJ:
            if (camp->vmstate.cur) {
                camp->vmstate.cur->local_obj = arc_vm_focus(call, 1);
                handled = 1;
            }
            break;
        case ARC_CAMP_SAT_GET_STAT:
        case ARC_CAMP_SAT_GET_SKILL: {
            int (*get)(void *, int32_t, int32_t, int32_t *) =
                call->opcode == ARC_CAMP_SAT_GET_STAT ? ph->get_stat : ph->get_skill;
            int32_t v;
            if (get && get(ctx, arc_vm_focus(call, 0), arc_vm_value(call, 1), &v)) {
                handled = camp_write_first_writable(camp, call, 2, v);
            }
            break;
        }
        case ARC_CAMP_SAT_GET_OBJECT_TYPE: {
            int32_t v;
            if (ph->get_object_type && ph->get_object_type(ctx, arc_vm_focus(call, 0), &v)) {
                handled = camp_write_first_writable(camp, call, 1, v);
            }
            break;
        }
        case ARC_CAMP_SAT_GET_MT_ADJ:
        case ARC_CAMP_SAT_GET_MT_ADJ_EX: {
            const arc_mt_critter *mc = arc_mt_critter_get_const(
                &camp->mt_state, (uint32_t)arc_vm_focus(call, 0));
            if (mc) {
                handled = camp_write_first_writable(camp, call, 1, mc->aptitude);
            }
            break;
        }
        case ARC_CAMP_SAT_DISTANCE_BETWEEN: {
            int x0, y0, x1, y1;
            if (camp_actor_position(camp, (uint32_t)arc_vm_focus(call, 0), &x0, &y0) &&
                camp_actor_position(camp, (uint32_t)arc_vm_focus(call, 1), &x1, &y1)) {
                int64_t d = camp_tile_distance(x0, y0, x1, y1);
                if (d <= INT32_MAX) {
                    handled = camp_write_first_writable(camp, call, 2, (int32_t)d);
                }
            }
            break;
        }
        case ARC_CAMP_SAT_SET_DAY_STANDPOINT:
        case ARC_CAMP_SAT_SET_NIGHT_STANDPOINT: {
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state,
                                                    (uint32_t)arc_vm_focus(call, 0));
            if (c) {
                int32_t x = arc_vm_value(call, 1);
                int32_t y = arc_vm_value(call, 2);
                if (call->opcode == ARC_CAMP_SAT_SET_DAY_STANDPOINT) {
                    c->standpoint.day_x = x;
                    c->standpoint.day_y = y;
                } else {
                    c->standpoint.night_x = x;
                    c->standpoint.night_y = y;
                }
                handled = 1;
            }
            break;
        }
        case ARC_CAMP_SAT_TOGGLE_OPEN_CLOSED:
            if (ph->act_toggle_open) {
                handled = ph->act_toggle_open(ctx, arc_vm_focus(call, 0));
            }
            break;
        case ARC_CAMP_SAT_TOGGLE_SECTOR_BLOCKED:
            if (ph->act_toggle_sector_blocked) {
                handled = ph->act_toggle_sector_blocked(ctx, arc_vm_value(call, 0),
                                                        arc_vm_value(call, 1));
            }
            break;
        case ARC_CAMP_SAT_CHANGE_THIS_SCRIPT:
            if (ph->act_change_script) {
                handled = ph->act_change_script(ctx, call->attachee, call->sap,
                                                arc_vm_value(call, 0));
            }
            break;
        case ARC_CAMP_SAT_CHANGE_SCRIPT:
            if (ph->act_change_script) {
                handled = ph->act_change_script(ctx, arc_vm_focus(call, 0),
                                                arc_vm_value(call, 1), arc_vm_value(call, 2));
            }
            break;
        case ARC_CAMP_SAT_DESTROY_ITEM_NAMED:
            if (ph->act_destroy_item_named) {
                handled = ph->act_destroy_item_named(ctx, arc_vm_focus(call, 0),
                                                     arc_vm_value(call, 1));
            }
            break;
        case SAT_CAST_SPELL:
            if (ph->act_cast_spell) {
                handled = ph->act_cast_spell(ctx, arc_vm_focus(call, 0),
                                             arc_vm_focus(call, 0), arc_vm_value(call, 1));
            }
            break;
        case SAT_CAST_SPELL_ON:
            if (ph->act_cast_spell) {
                handled = ph->act_cast_spell(ctx, arc_vm_focus(call, 0),
                                             arc_vm_focus(call, 1), arc_vm_value(call, 2));
            }
            break;
        case SAT_ADD_REPUTATION:
            if (ph->act_add_reputation) {
                handled = ph->act_add_reputation(ctx, arc_vm_focus(call, 0),
                                                 arc_vm_value(call, 1));
            }
            break;
        case SAT_REMOVE_REPUTATION:
            if (ph->act_remove_reputation) {
                handled = ph->act_remove_reputation(ctx, arc_vm_focus(call, 0),
                                                    arc_vm_value(call, 1));
            }
            break;
        case SAT_HEAL_POISON:
            if (ph->act_heal_poison) {
                handled = ph->act_heal_poison(ctx, arc_vm_focus(call, 0),
                                              arc_vm_value(call, 1));
            }
            break;
        case ARC_CAMP_SAT_ADJUST_GOLD:
            if (ph->act_adjust_gold) {
                handled = ph->act_adjust_gold(ctx, arc_vm_focus(call, 0), arc_vm_value(call, 1));
            }
            break;
        case ARC_CAMP_SAT_TRANSFER_ITEM:
            if (ph->act_transfer_item) {
                handled = ph->act_transfer_item(ctx, arc_vm_focus(call, 2),
                                                arc_vm_focus(call, 1), arc_vm_value(call, 0));
            }
            break;
        case ARC_CAMP_SAT_MARK_MAP_LOCATION:
            if (ph->act_mark_map_loc) {
                int32_t loc_id = arc_vm_value(call, 0);
                int32_t state = (call->ops && call->ops->type[1] == SVT_NUMBER)
                    ? arc_vm_value(call, 1) : arc_vm_value(call, 3);
                handled = ph->act_mark_map_loc(ctx, loc_id, state);
            }
            break;
        case ARC_CAMP_SAT_CREATE_OBJECT:
            if (ph->act_create_object) {
                int32_t created = 0;
                handled = ph->act_create_object(ctx, arc_vm_value(call, 0),
                                                arc_vm_focus(call, 1), &created);
                if (handled && created) {
                    /* hand the new object to the RUNNING script: the current
                     * attachment's SFO 12 (extra object) slot resolves to it,
                     * so follow-up actions in the same fire reference the
                     * spawn without the host guessing a slot (gate P1)      */
                    camp->last_created_handle = created;
                    if (camp->vmstate.cur) {
                        camp->vmstate.cur->extra_obj = created;
                    }
                }
            }
            break;
        case ARC_CAMP_SAT_KILL:
            if (ph->act_kill) {
                handled = ph->act_kill(ctx, arc_vm_focus(call, 0));
            }
            break;
        case ARC_CAMP_SAT_DAMAGE:
            if (ph->act_damage) {
                handled = ph->act_damage(ctx, arc_vm_focus(call, 0),
                                         arc_vm_value(call, 1), arc_vm_value(call, 2));
            }
            break;
        case ARC_CAMP_SAT_GIVE_QUEST_XP:
            if (ph->act_give_quest_xp) {
                int32_t xp = arc_vm_value(call, 0);
                if (xp == 0 && call->ops && call->ops->type[1] == SVT_NUMBER) {
                    xp = arc_vm_value(call, 1);
                }
                handled = ph->act_give_quest_xp(ctx, xp);
            }
            break;
        case ARC_CAMP_SAT_CREATE_ITEM:
            if (ph->act_create_item) {
                handled = ph->act_create_item(ctx, arc_vm_value(call, 0), arc_vm_focus(call, 1));
            }
            break;
        case ARC_CAMP_SAT_HEAL_HP:
            if (ph->act_heal_hp) {
                handled = ph->act_heal_hp(ctx, arc_vm_focus(call, 0), arc_vm_value(call, 1));
            }
            break;
        case ARC_CAMP_SAT_HEAL_FATIGUE:
            if (ph->act_heal_fatigue) {
                handled = ph->act_heal_fatigue(ctx, arc_vm_focus(call, 0), arc_vm_value(call, 1));
            }
            break;
        /* ARC-06 core object/actor actions (audit #1 part 2). Masks use the
         * REAL ArcNET ObjectFlags bits (map/objfield.h); the boolean SATs
         * map onto documented bits: ToggleState -> OFF ("switched off /
         * absent"), ToggleInvulnerability -> INVULNERABLE. SetLockState is
         * a dedicated host lock model (no ArcNET flag bit exists — never
         * guess one). Unbound hooks leave the action visible in the
         * act_unverified census (no silent pseudo-effect). */
        case ARC_CAMP_SAT_TELEPORT:
        case ARC_CAMP_SAT_FADE_AND_TELEPORT:
            if (ph->act_teleport) {
                handled = ph->act_teleport(ctx, arc_vm_focus(call, 0),
                                           arc_vm_value(call, 1), arc_vm_value(call, 2));
            }
            break;
        case ARC_CAMP_SAT_DESTROY:
            if (ph->act_destroy) {
                handled = ph->act_destroy(ctx, arc_vm_focus(call, 0));
            }
            break;
        case ARC_CAMP_SAT_TOGGLE_STATE:
            if (ph->act_toggle_flags) {
                handled = ph->act_toggle_flags(ctx, arc_vm_focus(call, 0),
                                               ARC_OBJ_FLAG_OFF);
            }
            break;
        case ARC_CAMP_SAT_TOGGLE_INVULN:
            if (ph->act_toggle_flags) {
                handled = ph->act_toggle_flags(ctx, arc_vm_focus(call, 0),
                                               ARC_OBJ_FLAG_INVULNERABLE);
            }
            break;
        case ARC_CAMP_SAT_SET_LOCK_STATE:
            if (ph->act_set_lock) {
                handled = ph->act_set_lock(ctx, arc_vm_focus(call, 0),
                                           arc_vm_value(call, 1));
            }
            break;
        case ARC_CAMP_SAT_PLAY_SOUND:
        case ARC_CAMP_SAT_PLAY_SOUND_ON:
            if (ph->act_play_sound) {
                handled = ph->act_play_sound(ctx, arc_vm_focus(call, 0),
                                             arc_vm_value(call, 1));
            }
            break;
        case ARC_CAMP_SAT_CHANGE_ART_NUM:
            if (ph->act_change_art) {
                handled = ph->act_change_art(ctx, arc_vm_focus(call, 0),
                                             arc_vm_value(call, 1));
            }
            break;
        /* ARC-07: quest/story/world + actor actions implemented DIRECTLY
         * against the campaign's own subsystems (AI critters, magick/tech
         * effects, worldmap discovery, combat actor pools, the campaign
         * world clock, the binding table, the schematic story surface).
         * Every case fails closed: a missing critter/actor/binding leaves
         * handled = 0 so the occurrence stays visible in the act_unverified
         * census — never a silent pseudo-effect. */
        case SAT_REMOVE_THIS_SCRIPT:
            handled = (camp_unbind_actor(camp, (uint32_t)call->attachee) == 0);
            break;
        case SAT_CRITTER_FOLLOW: {
            arc_ai_critter *fol = arc_ai_find_critter(&camp->ai_state,
                                                      (uint32_t)arc_vm_focus(call, 0));
            arc_ai_critter *led = arc_ai_find_critter(&camp->ai_state,
                                                      (uint32_t)arc_vm_focus(call, 1));
            if (fol && led && fol != led) {
                handled = (arc_ai_critter_follow(led, fol, &camp->ai_state.cfg) == 0);
            }
            break;
        }
        case SAT_CRITTER_DISBAND: {
            arc_ai_critter *fol = arc_ai_find_critter(&camp->ai_state,
                                                      (uint32_t)arc_vm_focus(call, 0));
            arc_ai_critter *led = arc_ai_find_critter(&camp->ai_state,
                                                      (uint32_t)arc_vm_focus(call, 1));
            if (fol && led) {
                handled = (arc_ai_critter_disband(led, fol) == 0);
            }
            break;
        }
        case SAT_GET_REACTION: {
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state,
                                                    (uint32_t)arc_vm_focus(call, 0));
            if (c && c->reaction_known) {
                handled = camp_write_first_writable(camp, call, 0, c->reaction);
            }
            break;
        }
        case SAT_SET_REACTION: {
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state,
                                                    (uint32_t)arc_vm_focus(call, 0));
            if (c) {
                c->reaction = arc_vm_value(call, 1);
                c->reaction_known = 1;
                handled = 1;
            }
            break;
        }
        case SAT_ADJUST_REACTION: {
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state,
                                                    (uint32_t)arc_vm_focus(call, 0));
            if (c) {
                /* int64 math + saturate: a script operand near INT32_MAX must
                 * never overflow the int32 reaction field (gate P2)         */
                int64_t r = (int64_t)c->reaction + arc_vm_value(call, 1);
                if (r > INT32_MAX)  { r = INT32_MAX; }
                if (r < INT32_MIN)  { r = INT32_MIN; }
                c->reaction = (int32_t)r;
                c->reaction_known = 1;
                handled = 1;
            }
            break;
        }
        case SAT_ATTACK: {
            /* AI-layer attack order: the decision layer engages the target
             * on its next step (real AI state, not a fake damage roll —
             * damage resolution stays with arc_combat). */
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state,
                                                    (uint32_t)arc_vm_focus(call, 0));
            int32_t target = arc_vm_focus(call, 1);
            if (c && target != 0) {
                c->target_id = (uint32_t)target;
                handled = (arc_ai_set_command(c, ARC_AI_CMD_ATTACK) == 0);
            }
            break;
        }
        case SAT_GET_DAY_SINCE_STARTUP: {
            uint64_t d = camp_hours_u64(camp) / 24u;
            handled = camp_write_first_writable(camp, call, 0,
                                                d > (uint64_t)INT32_MAX
                                                    ? INT32_MAX : (int32_t)d);
            break;
        }
        case SAT_GET_CURRENT_HOUR:
            handled = camp_write_first_writable(camp, call, 0,
                                                (int32_t)(camp_hours_u64(camp) % 24u));
            break;
        case SAT_GET_CURRENT_MINUTE:
            handled = camp_write_first_writable(camp, call, 0, camp_minute_of_hour(camp));
            break;
        case SAT_GET_HOURS_SINCE_STARTUP:
            handled = camp_write_first_writable(camp, call, 0,
                                                camp_hours_since_startup(camp));
            break;
        case SAT_GET_HIT_POINTS:
        case SAT_GET_FATIGUE_POINTS: {
            const arc_combat_actor *a = arc_combat_get_actor_const(
                &camp->combat, (uint32_t)arc_vm_focus(call, 0));
            if (a) {
                int32_t v = (call->opcode == SAT_GET_HIT_POINTS) ? a->hp : a->fatigue;
                handled = camp_write_first_writable(camp, call, 0, v);
            }
            break;
        }
        case SAT_UNFOG_TOWNMAP:
            handled = (arc_wm_mark_known(&camp->wm_graph, arc_vm_value(call, 0)) ==
                       ARC_WM_OK);
            break;
        case SAT_GRANT_ONE_FATE_POINT:
            if (ph->act_grant_fate) {
                handled = ph->act_grant_fate(ctx, arc_vm_focus(call, 0));
            }
            break;
        case SAT_START_SCHEMATIC_UI:
            /* Real story-surface flag (preempts the schematic UI overlay);
             * the co-op modal gate is NOT taken — the schematic UI is a
             * non-modal surface in this host. */
            camp->schematic_ui_open = 1;
            handled = 1;
            break;
        case SAT_STOP_SPELL: {
            int32_t caster = arc_vm_focus(call, 0);
            if (caster == 0) { caster = call->attachee; }
            handled = (arc_mt_stop_spell(&camp->mt_state, (uint32_t)caster,
                                         arc_vm_value(call, 1)) == 0);
            break;
        }
        case SAT_SET_FACTION: {
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state,
                                                    (uint32_t)arc_vm_focus(call, 0));
            if (c) {
                c->faction = arc_vm_value(call, 1);
                handled = 1;
            }
            break;
        }
        default:
            break;
    }
    if (handled) {
        return 1;
    }
    if (camp->cfg.ext_run_action) {
        return camp->cfg.ext_run_action(camp->cfg.user_ctx, call);
    }
    return 0;   /* nobody handled it -> ARC-19 explicit fail-closed (VM halt) */
}

static void campaign_float_line(void *user, int32_t msg, int32_t obj) {
    arc_campaign *camp = (arc_campaign *)user;
    camp->float_lines++;
    camp->last_float_msg = msg;
    camp->last_float_obj = obj;
    if (camp->cfg.party.on_float_line) {
        camp->cfg.party.on_float_line(camp->cfg.user_ctx, msg, obj);
    }
}

static void campaign_print_line(void *user, int32_t msg) {
    arc_campaign *camp = (arc_campaign *)user;
    camp->print_lines++;
    camp->last_print_msg = msg;
}

static void campaign_dialog_start(void *user, int32_t dlg, int32_t line,
                                  int32_t triggerer, int32_t attachee) {
    arc_campaign *camp = (arc_campaign *)user;
    arc_campaign_on_story_open(camp);
    arc_dlg_runner_vm_dialog_start(&camp->dlg_bridge, dlg, line, triggerer, attachee);
    if (camp->dlg_runner.active) {
        arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_DIALOGUE);
    } else if (camp->dlg_runner.subui != ARC_DLGRUN_SUBUI_NONE) {
        /* Handed off to subui */
    } else {
        /* Dialog failed to open -> do not leak locked dialogue gate (I-3) */
        arc_coop_owned_close(&camp->coop_owned);
    }
}

/* --- Story-Surface Preemption -------------------------------------------- */
void arc_campaign_on_story_open(arc_campaign *camp) {
    if (!camp) return;
    camp->schematic_ui_open = 0;
    camp->spell_ui_open = 0;
    arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_DIALOGUE);
}

void arc_campaign_on_story_close(arc_campaign *camp) {
    if (!camp) return;
    arc_coop_owned_close(&camp->coop_owned);
}

/* --- Combat Hook -> Script Attachment ------------------------------------ */
/* Reactive combat attachment points (Hit/Miss/Crit/CritterHits/TakingDamage/
 * Dying, fired by arc_combat) route through the SAME fire_actor path as the
 * lifecycle points above — one census, one fail-closed lookup. */
static void campaign_combat_on_hook(void *user, int sap, uint32_t recipient_id) {
    arc_campaign *camp = (arc_campaign *)user;
    if (!camp || recipient_id == 0) return;
    arc_vm_result res;
    (void)arc_campaign_fire_actor(camp, recipient_id, sap,
                                  camp->cfg.p1_pc_handle, &res);
}

/* --- Shared TimeEvent Drain Multiplexer (C-1, M-1) ------------------------ */
static int campaign_te_handler(const arc_timeevent *ev, void *user) {
    arc_campaign *camp = (arc_campaign *)user;
    if (!camp || !ev) return 0;

    camp->timeevents_drained++;
    sync_sim_time(camp);

    if (ev->kind == ARC_TIMEEVENT_KIND_AI_SCHEDULE) {
        if (ev->payload_len >= sizeof(arc_ai_schedule_payload)) {
            const arc_ai_schedule_payload *p = (const arc_ai_schedule_payload *)(const void *)ev->payload;
            arc_ai_critter *c = arc_ai_find_critter(&camp->ai_state, p->critter_id);
            if (c) {
                arc_ai_apply_schedule_event(c, ev);
            }
        }
        camp->timeevents_dispatched_ai++;
        return 0;
    }

    if (ev->kind == ARC_TIMEEVENT_KIND_SPELL_EXPIRE) {
        arc_mt_timeevent_handler(ev, &camp->mt_state);
        camp->timeevents_dispatched_mt++;
        return 0;
    }

    if (ev->kind == ARC_TIMEEVENT_KIND_COMBAT_RECHARGE ||
        ev->kind == ARC_TIMEEVENT_KIND_COMBAT_EFFECT) {
        arc_combat_handle_timeevent(&camp->combat, ev);
        camp->timeevents_dispatched_combat++;
        sync_sim_time(camp);
        return 0;
    }

    camp->timeevents_dispatched_other++;
    return 0;
}

int arc_campaign_advance_time_ms(arc_campaign *camp, uint64_t delta_ms) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;

    sync_sim_time(camp);

    /* Saturating uint64_t addition (I-2) */
    if (camp->sim_time_ms > UINT64_MAX - delta_ms) {
        camp->sim_time_ms = UINT64_MAX;
    } else {
        camp->sim_time_ms += delta_ms;
    }
    camp->combat.sim_time_ms = camp->sim_time_ms;

    arc_timeevent_drain(&camp->time_queue, camp->sim_time_ms, 0, campaign_te_handler, camp);
    sync_sim_time(camp);
    return ARC_CAMPAIGN_OK;
}

/* --- Dialogue Runner Hooks (C-3: generic, zero hardcoded test tokens) ------ */
static int campaign_dlg_gate_ask(void *user, int player, arc_dlg_subui subui, arc_dlg_verb verb) {
    arc_campaign *camp = (arc_campaign *)user;
    arc_coop_owned_cat cat = (subui == ARC_DLGRUN_SUBUI_BARTER)
        ? ARC_COOP_CAT_STORY_BARTER : ARC_COOP_CAT_DIALOGUE;
    arc_coop_owned_verb cv = (arc_coop_owned_verb)verb;
    arc_coop_owned_verdict v = arc_coop_owned_ask(&camp->coop_owned, player, cat, cv, ARC_COOP_OWNER_P1);
    if (v != ARC_COOP_OWN_ALLOW) {
        camp->p2_denied++;
        return ARC_DLGRUN_GATE_DENY;
    }
    return ARC_DLGRUN_GATE_ALLOW;
}

static void campaign_dlg_gate_open(void *user, arc_dlg_subui subui) {
    arc_campaign *camp = (arc_campaign *)user;
    if (subui == ARC_DLGRUN_SUBUI_BARTER) {
        arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_STORY_BARTER);
        camp->barter_active = 1;
        camp->barter_sessions_opened++;
    } else {
        arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_DIALOGUE);
    }
}

static void campaign_dlg_gate_close(void *user) {
    arc_campaign *camp = (arc_campaign *)user;
    arc_coop_owned_close(&camp->coop_owned);
    camp->barter_active = 0;
}

static void campaign_dlg_gate_break(void *user) {
    arc_campaign *camp = (arc_campaign *)user;
    arc_coop_owned_break(&camp->coop_owned);
    camp->barter_active = 0;
}

static int campaign_dlg_eval_cond(void *user, const char *cond, size_t cond_len, int *out_ok) {
    arc_campaign *camp = (arc_campaign *)user;
    if (camp->cfg.dlg_eval_cond) {
        void *ctx = camp->cfg.dlg_dsl_user ? camp->cfg.dlg_dsl_user : camp->cfg.user_ctx;
        return camp->cfg.dlg_eval_cond(ctx, cond, cond_len, out_ok);
    }
    if (cond_len == 0) {
        *out_ok = 1;
        return ARC_DLGRUN_OK;
    }
    *out_ok = 0;
    return ARC_DLGRUN_EUNVERIFIED;
}

static int campaign_dlg_exec_actions_jump(void *user, const char *actions, size_t actions_len,
                                           arc_dlg_subui *out_subui, int32_t *out_jump_line) {
    arc_campaign *camp = (arc_campaign *)user;
    if (out_jump_line) *out_jump_line = 0;
    if (camp->cfg.dlg_exec_actions_jump) {
        void *ctx = camp->cfg.dlg_dsl_user ? camp->cfg.dlg_dsl_user : camp->cfg.user_ctx;
        return camp->cfg.dlg_exec_actions_jump(ctx, actions, actions_len, out_subui, out_jump_line);
    }
    return campaign_dlg_exec_actions(user, actions, actions_len, out_subui);
}

static int campaign_dlg_exec_actions(void *user, const char *actions, size_t actions_len,
                                     arc_dlg_subui *out_subui) {
    arc_campaign *camp = (arc_campaign *)user;
    if (camp->cfg.dlg_exec_actions) {
        void *ctx = camp->cfg.dlg_dsl_user ? camp->cfg.dlg_dsl_user : camp->cfg.user_ctx;
        return camp->cfg.dlg_exec_actions(ctx, actions, actions_len, out_subui);
    }
    if (actions_len == 0) {
        *out_subui = ARC_DLGRUN_SUBUI_NONE;
        return ARC_DLGRUN_OK;
    }
    *out_subui = ARC_DLGRUN_SUBUI_NONE;
    return ARC_DLGRUN_EUNVERIFIED;
}

/* --- Dialogue Operations ------------------------------------------------- */
int arc_campaign_dlg_open(arc_campaign *camp, int player, const arc_dlg *dlg,
                          int start_num, int32_t triggerer, int32_t attachee,
                          const arc_dlg_pc *pc) {
    if (!camp || !dlg) return ARC_CAMPAIGN_EINVAL;
    if (player != ARC_COOP_OWNER_P1) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }

    arc_campaign_on_story_open(camp);
    int rc = arc_dlg_runner_open(&camp->dlg_runner, player, dlg, start_num,
                                 triggerer, attachee, pc);
    if (rc != ARC_DLGRUN_OK) {
        arc_coop_owned_close(&camp->coop_owned);
        return ARC_CAMPAIGN_EINVAL;
    }

    if (camp->dlg_runner.subui == ARC_DLGRUN_SUBUI_BARTER) {
        camp->barter_active = 1;
        camp->barter_sessions_opened++;
        arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_STORY_BARTER);
    } else if (camp->dlg_runner.active) {
        arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_DIALOGUE);
    } else {
        arc_coop_owned_close(&camp->coop_owned);
    }

    return ARC_CAMPAIGN_OK;
}

static void update_dlg_state_after_verb(arc_campaign *camp) {
    if (camp->dlg_runner.subui == ARC_DLGRUN_SUBUI_BARTER) {
        if (!camp->barter_active) {
            camp->barter_active = 1;
            camp->barter_sessions_opened++;
            arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_STORY_BARTER);
        }
    } else if (camp->dlg_runner.active) {
        arc_coop_owned_open(&camp->coop_owned, ARC_COOP_CAT_DIALOGUE);
    } else {
        camp->barter_active = 0;
        arc_coop_owned_close(&camp->coop_owned);
    }
}

int arc_campaign_dlg_nav(arc_campaign *camp, int player, int delta) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    if (player != ARC_COOP_OWNER_P1) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }
    int rc = arc_dlg_runner_nav(&camp->dlg_runner, player, delta);
    update_dlg_state_after_verb(camp);
    return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
}

int arc_campaign_dlg_choose(arc_campaign *camp, int player, int option_idx) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    if (player != ARC_COOP_OWNER_P1) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }
    int rc = arc_dlg_runner_choose(&camp->dlg_runner, player, option_idx);
    update_dlg_state_after_verb(camp);
    return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
}

int arc_campaign_dlg_confirm(arc_campaign *camp, int player) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    if (player != ARC_COOP_OWNER_P1) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }
    int rc = arc_dlg_runner_confirm(&camp->dlg_runner, player);
    update_dlg_state_after_verb(camp);
    return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
}

int arc_campaign_dlg_cancel(arc_campaign *camp, int player) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    if (player != ARC_COOP_OWNER_P1) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }
    int rc = arc_dlg_runner_cancel(&camp->dlg_runner, player);
    update_dlg_state_after_verb(camp);
    return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
}

int arc_campaign_dlg_break(arc_campaign *camp, int player) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    int rc = arc_dlg_runner_break(&camp->dlg_runner, player);
    update_dlg_state_after_verb(camp);
    return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
}

int arc_campaign_dlg_open_barter(arc_campaign *camp, int player) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    if (player != ARC_COOP_OWNER_P1) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }
    int rc = arc_dlg_runner_open_barter(&camp->dlg_runner, player);
    update_dlg_state_after_verb(camp);
    return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_ESTATE;
}

int arc_campaign_dlg_close_subui(arc_campaign *camp, int player) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    if (player != ARC_COOP_OWNER_P1) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }
    int rc = arc_dlg_runner_close_subui(&camp->dlg_runner, player);
    camp->barter_active = 0;
    update_dlg_state_after_verb(camp);
    return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
}

int arc_campaign_dlg_input(arc_campaign *camp, int player, arc_dlg_verb verb, int arg) {
    if (!camp) return ARC_CAMPAIGN_EINVAL;
    switch (verb) {
        case ARC_DLGRUN_VERB_NAV:
            return arc_campaign_dlg_nav(camp, player, arg);
        case ARC_DLGRUN_VERB_CONFIRM:
            if (arg >= 0) {
                return arc_campaign_dlg_choose(camp, player, arg);
            }
            return arc_campaign_dlg_confirm(camp, player);
        case ARC_DLGRUN_VERB_CANCEL:
            return arc_campaign_dlg_cancel(camp, player);
        case ARC_DLGRUN_VERB_SHORTCUT: {
            if (player != ARC_COOP_OWNER_P1) {
                camp->p2_denied++;
                return ARC_CAMPAIGN_EDENIED;
            }
            int rc = arc_dlg_runner_shortcut(&camp->dlg_runner, player, arg);
            update_dlg_state_after_verb(camp);
            return (rc == ARC_DLGRUN_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
        }
        default:
            return ARC_CAMPAIGN_EINVAL;
    }
}

/* --- Co-op P2 Disconnect -------------------------------------------------- */
int arc_campaign_p2_disconnect(arc_campaign *camp, uint32_t companion_id) {
    if (!camp || companion_id == 0) return ARC_CAMPAIGN_EINVAL;
    int rc = arc_ai_release_p2_slot(&camp->ai_state, companion_id, 0);
    arc_coop_owned_set_p2(&camp->coop_owned, 0);
    return (rc == ARC_AI_OK) ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_EINVAL;
}

/* --- Worldmap Travel with Time Drainage ----------------------------------- */
int arc_campaign_wm_travel_step(arc_campaign *camp, int player, int64_t dist,
                                arc_wm_advance_result *out) {
    if (!camp || !out) return ARC_CAMPAIGN_EINVAL;

    arc_coop_owned_verdict v = arc_coop_owned_ask(&camp->coop_owned, player,
                                                  ARC_COOP_CAT_TRAVEL,
                                                  ARC_COOP_VERB_CONFIRM,
                                                  ARC_COOP_OWNER_P1);
    if (v != ARC_COOP_OWN_ALLOW) {
        camp->p2_denied++;
        return ARC_CAMPAIGN_EDENIED;
    }

    int64_t prev_mins = camp->wm_journey.minutes;
    arc_wm_status st = arc_wm_travel_advance(&camp->wm_journey, dist, out);
    if (st != ARC_WM_OK) {
        return ARC_CAMPAIGN_EINVAL;
    }

    int64_t delta_mins = camp->wm_journey.minutes - prev_mins;
    if (delta_mins > 0) {
        uint64_t ms = 0;
        if ((uint64_t)delta_mins > UINT64_MAX / 60000ULL) {
            ms = UINT64_MAX;
        } else {
            ms = (uint64_t)delta_mins * 60000ULL;
        }
        arc_campaign_advance_time_ms(camp, ms);
    }

    return ARC_CAMPAIGN_OK;
}

/* --- Deterministic 64-bit FNV-1a State Hash ------------------------------- */
static inline void fnv1a(uint64_t *h, uint64_t val) {
    for (int i = 0; i < 8; i++) {
        *h ^= (val & 0xFFu);
        *h *= 1099511628211ULL;
        val >>= 8;
    }
}

/* --- ARC-13 (audit #12): sector / tile script dispatch ---------------------
 * SEC §3.5/§3.6 script bodies retained by fmt/sec are dispatched here: the
 * host binds the resident sector's script (enter/leave, SAP 27) and its
 * tile-script nodes (tile entry, SAP 27 candidate mapping — campaign.h).
 * All bindings borrow host-pinned arc_scr objects; nothing is guessed: an
 * unbound key fails closed with ENOENT. */

uint32_t arc_campaign_sector_actor_id(int32_t sx, int32_t sy)
{
    if (sx < -1024 || sx > 1023 || sy < -1024 || sy > 1023) { return 0; }
    uint32_t bx = (uint32_t)(sx + 1024);
    uint32_t by = (uint32_t)(sy + 1024);
    return ARC_CAMPAIGN_SECTOR_ACTOR_BASE | (bx << 11) | by;
}

static const arc_scr *sec_script_find(const arc_campaign *camp,
                                      uint32_t sector_actor, uint32_t tile_id,
                                      uint32_t *slot_out)
{
    if (!camp) { return NULL; }
    for (uint32_t i = 0; i < camp->sec_script_count; i++) {
        if (camp->sec_scripts[i].sector_actor == sector_actor &&
            camp->sec_scripts[i].tile_id == tile_id) {
            if (slot_out) { *slot_out = i; }
            return camp->sec_scripts[i].scr;
        }
    }
    return NULL;
}

static int sec_script_bind(arc_campaign *camp, uint32_t sector_actor,
                           uint32_t tile_id, const arc_scr *scr)
{
    if (!camp || sector_actor == 0 || !scr) { return ARC_CAMPAIGN_EINVAL; }
    for (uint32_t i = 0; i < camp->sec_script_count; i++) {
        if (camp->sec_scripts[i].sector_actor == sector_actor &&
            camp->sec_scripts[i].tile_id == tile_id) {
            camp->sec_scripts[i].scr = scr;   /* replace: new lifecycle */
            return ARC_CAMPAIGN_OK;
        }
    }
    if (camp->sec_script_count >= ARC_CAMPAIGN_MAX_SEC_SCRIPTS) {
        return ARC_CAMPAIGN_EFULL;
    }
    camp->sec_scripts[camp->sec_script_count].sector_actor = sector_actor;
    camp->sec_scripts[camp->sec_script_count].tile_id = tile_id;
    camp->sec_scripts[camp->sec_script_count].scr = scr;
    camp->sec_script_count++;
    return ARC_CAMPAIGN_OK;
}

int arc_campaign_bind_sector_script(arc_campaign *camp, uint32_t sector_actor,
                                    const arc_scr *scr)
{
    return sec_script_bind(camp, sector_actor, ARC_CAMPAIGN_SEC_TILE_SECTOR, scr);
}

int arc_campaign_bind_tile_script(arc_campaign *camp, uint32_t sector_actor,
                                  uint32_t tile_id, const arc_scr *scr)
{
    if (tile_id >= ARC_CAMPAIGN_SEC_TILES) { return ARC_CAMPAIGN_EINVAL; }
    return sec_script_bind(camp, sector_actor, tile_id, scr);
}

int arc_campaign_fire_sector(arc_campaign *camp, uint32_t sector_actor,
                             int enter, arc_vm_result *out)
{
    (void)enter;   /* both sides dispatch SAP 27 (open question O-ARC13-L) */
    const arc_scr *scr = sec_script_find(camp, sector_actor,
                                         ARC_CAMPAIGN_SEC_TILE_SECTOR, NULL);
    if (!scr) { return ARC_CAMPAIGN_ENOENT; }
    arc_vm_result r;
    if (!out) { out = &r; }
    camp->sector_sap_fires++;
    return arc_campaign_fire_script(camp, scr, camp->cfg.p1_pc_handle,
                                    (int32_t)sector_actor, SAP_NEW_SECTOR, out);
}

int arc_campaign_fire_tile(arc_campaign *camp, uint32_t sector_actor,
                           uint32_t tile_id, const arc_scr *scr,
                           arc_vm_result *out)
{
    /* Direct fire: the host resolves the entered tile's SEC §3.5 node LIVE
     * (loader lookup + .scr fetch) and passes the script — no dispatch-
     * table binding, so EVERY scripted tile of a sector (up to 4096) is
     * dispatchable, never capped or silently dropped. The attachee is a
     * LIVE-SCOPE slot id (base | slot<<12 | tile_id): unique per live
     * (sector, tile) pair — no hash collisions can merge two tiles' VM
     * scopes; a full table evicts round-robin (deterministic). */
    if (tile_id >= ARC_CAMPAIGN_SEC_TILES) { return ARC_CAMPAIGN_EINVAL; }
    if (!camp || !scr) { return ARC_CAMPAIGN_EINVAL; }
    uint32_t slot = ARC_CAMPAIGN_MAX_SEC_SCRIPTS;
    uint32_t free_slot = ARC_CAMPAIGN_MAX_SEC_SCRIPTS;
    for (uint32_t i = 0; i < ARC_CAMPAIGN_MAX_SEC_SCRIPTS; i++) {
        if (camp->tile_scope_sector[i] == sector_actor &&
            camp->tile_scope_tile[i] == tile_id) {
            slot = i;   /* existing live scope: same attachee as before */
            break;
        }
        if (camp->tile_scope_sector[i] == 0 &&
            free_slot == ARC_CAMPAIGN_MAX_SEC_SCRIPTS) {
            free_slot = i;
        }
    }
    if (slot == ARC_CAMPAIGN_MAX_SEC_SCRIPTS) {
        if (free_slot < ARC_CAMPAIGN_MAX_SEC_SCRIPTS) {
            slot = free_slot;
        } else {
            /* table full: deterministic round-robin eviction — the evicted
             * tile's scope is recycled (it is no longer live-unique, the
             * newly entered tile owns the scope from here on)            */
            slot = camp->tile_scope_next % ARC_CAMPAIGN_MAX_SEC_SCRIPTS;
            camp->tile_scope_next++;
        }
        camp->tile_scope_sector[slot] = sector_actor;
        camp->tile_scope_tile[slot] = tile_id;
    }
    arc_vm_result r;
    if (!out) { out = &r; }
    camp->tile_sap_fires++;
    return arc_campaign_fire_script(camp, scr, camp->cfg.p1_pc_handle,
                                    (int32_t)(ARC_CAMPAIGN_TILE_ATTACH_BASE |
                                              (slot << 12) | tile_id),
                                    SAP_NEW_SECTOR, out);
}

int arc_campaign_clear_sector_scripts(arc_campaign *camp, uint32_t sector_actor)
{
    if (!camp || sector_actor == 0) { return ARC_CAMPAIGN_EINVAL; }
    uint32_t kept = 0;
    int removed = 0;
    for (uint32_t i = 0; i < camp->sec_script_count; i++) {
        if (camp->sec_scripts[i].sector_actor == sector_actor) {
            removed = 1;
            continue;
        }
        camp->sec_scripts[kept++] = camp->sec_scripts[i];
    }
    for (uint32_t i = kept; i < camp->sec_script_count; i++) {
        camp->sec_scripts[i].sector_actor = 0;
        camp->sec_scripts[i].tile_id = 0;
        camp->sec_scripts[i].scr = NULL;
    }
    for (uint32_t i = 0; i < ARC_CAMPAIGN_MAX_SEC_SCRIPTS; i++) {
        if (camp->tile_scope_sector[i] == sector_actor) {
            camp->tile_scope_sector[i] = 0;   /* free the live scope slot */
            camp->tile_scope_tile[i] = 0;
        }
    }
    camp->sec_script_count = kept;
    return removed ? ARC_CAMPAIGN_OK : ARC_CAMPAIGN_ENOENT;
}

void arc_campaign_clear_all_sector_scripts(arc_campaign *camp)
{
    if (!camp) { return; }
    for (uint32_t i = 0; i < camp->sec_script_count; i++) {
        camp->sec_scripts[i].sector_actor = 0;
        camp->sec_scripts[i].tile_id = 0;
        camp->sec_scripts[i].scr = NULL;
    }
    memset(camp->tile_scope_sector, 0, sizeof camp->tile_scope_sector);
    memset(camp->tile_scope_tile, 0, sizeof camp->tile_scope_tile);
    camp->tile_scope_next = 0;
    camp->sec_script_count = 0;
}
uint64_t arc_campaign_state_hash(const arc_campaign *camp) {
    if (!camp) return 0;

    uint64_t h = 1469598103934665603ULL;

    /* Simulation time & story state */
    fnv1a(&h, camp->sim_time_ms);
    fnv1a(&h, (uint64_t)(uint32_t)arc_quest_story_state(&camp->quests));
    fnv1a(&h, (uint64_t)(uint32_t)camp->vmstate.story_state);

    /* Quests */
    for (uint32_t i = 0; i < camp->quests.global_count; i++) {
        fnv1a(&h, (uint64_t)(uint32_t)camp->quests.global_quests[i].id);
        fnv1a(&h, (uint64_t)(uint32_t)camp->quests.global_quests[i].state);
        fnv1a(&h, (uint64_t)camp->quests.global_quests[i].botched);
    }
    for (unsigned p = 0; p < ARC_QUEST_MAX_PCS; p++) {
        for (uint32_t i = 0; i < camp->quests.pc_count[p]; i++) {
            fnv1a(&h, (uint64_t)(uint32_t)camp->quests.pc_quests[p][i].id);
            fnv1a(&h, (uint64_t)(uint32_t)camp->quests.pc_quests[p][i].state);
            fnv1a(&h, (uint64_t)camp->quests.pc_quests[p][i].botched);
        }
    }
    for (uint32_t i = 0; i < camp->quests.rumor_count; i++) {
        fnv1a(&h, (uint64_t)(uint32_t)camp->quests.rumors[i].id);
        fnv1a(&h, (uint64_t)camp->quests.rumors[i].state);
    }

    /* VM State variables & flags */
    for (int i = 0; i < ARC_VMSTATE_GLOBAL_VARS; i++) {
        if (camp->vmstate.global_vars[i] != 0) {
            fnv1a(&h, (uint64_t)i);
            fnv1a(&h, (uint64_t)(uint32_t)camp->vmstate.global_vars[i]);
        }
    }
    for (int i = 0; i < ARC_VMSTATE_GLOBAL_FLAG_WORDS; i++) {
        if (camp->vmstate.global_flags[i] != 0) {
            fnv1a(&h, (uint64_t)i);
            fnv1a(&h, (uint64_t)camp->vmstate.global_flags[i]);
        }
    }

    /* Combat actors */
    fnv1a(&h, (uint64_t)camp->combat.mode);
    fnv1a(&h, (uint64_t)camp->combat.current_round);
    fnv1a(&h, (uint64_t)camp->combat.current_actor_id);
    for (uint32_t i = 0; i < camp->combat.actor_count; i++) {
        const arc_combat_actor *a = &camp->combat.actors[i];
        fnv1a(&h, (uint64_t)a->id);
        fnv1a(&h, (uint64_t)(uint32_t)a->hp);
        fnv1a(&h, (uint64_t)(uint32_t)a->ap);
        fnv1a(&h, (uint64_t)(uint32_t)a->fatigue);
        fnv1a(&h, (uint64_t)a->dead);
        fnv1a(&h, (uint64_t)a->unconscious);
    }

    /* AI critters */
    for (int i = 0; i < camp->ai_state.critter_count; i++) {
        const arc_ai_critter *c = camp->ai_state.critters[i];
        if (c) {
            fnv1a(&h, arc_ai_critter_hash(c));
        }
    }

    /* Magick and Tech */
    for (uint32_t i = 0; i < ARC_MT_MAX_CRITTERS; i++) {
        const arc_mt_critter *c = &camp->mt_state.critters[i];
        if (c->alive || c->critter_id != 0) {
            fnv1a(&h, (uint64_t)c->critter_id);
            fnv1a(&h, (uint64_t)(uint32_t)c->fatigue);
            fnv1a(&h, (uint64_t)(uint32_t)c->aptitude);
            fnv1a(&h, (uint64_t)c->collapsed);
        }
    }

    /* World map */
    fnv1a(&h, (uint64_t)(uint32_t)camp->wm_graph.cur_area);
    fnv1a(&h, (uint64_t)(uint32_t)camp->wm_graph.cur_map);
    fnv1a(&h, (uint64_t)(uint32_t)camp->wm_party.area_id);
    fnv1a(&h, (uint64_t)(uint32_t)camp->wm_party.map_id);
    fnv1a(&h, (uint64_t)(uint32_t)camp->wm_party.p1_x);
    fnv1a(&h, (uint64_t)(uint32_t)camp->wm_party.p1_y);
    fnv1a(&h, (uint64_t)camp->wm_journey.pos);
    fnv1a(&h, (uint64_t)camp->wm_journey.minutes);
    fnv1a(&h, (uint64_t)camp->wm_journey.state);

    /* Telemetry */
    fnv1a(&h, camp->float_lines);
    fnv1a(&h, camp->print_lines);
    fnv1a(&h, camp->vm_fires);
    fnv1a(&h, camp->vm_steps);
    fnv1a(&h, camp->timeevents_drained);
    fnv1a(&h, camp->p2_denied);

    return h;
}

/* --- ARC-08 (audit #8): map-critter AI population ------------------------- */

/* Pool slot holding critter `id` (-1 when absent; id 0 finds a free slot). */
static int arc_campaign_ai_slot(const arc_campaign *camp, uint32_t id)
{
    if (!camp) return -1;
    for (int i = 0; i < ARC_AI_MAX_CRITTERS; i++) {
        if (camp->ai_pool[i].id == id) return i;
    }
    return -1;
}

int arc_campaign_ai_reset(arc_campaign *camp)
{
    if (!camp) return ARC_AI_EINVAL;
    arc_ai_cfg keep = camp->ai_state.cfg;
    arc_coop_state *coop = camp->ai_state.coop;
    arc_ai_state_init(&camp->ai_state, &keep, coop);
    memset(camp->ai_pool, 0, sizeof(camp->ai_pool));
    memset(camp->ai_last_decision, 0, sizeof(camp->ai_last_decision));
    memset(camp->ai_leader_counted, 0, sizeof(camp->ai_leader_counted));
    camp->ai_tick_count = 0;
    return ARC_AI_OK;
}

uint32_t arc_campaign_mob_ai_id(uint32_t slot)
{
    /* ARC-32: slot + 1 keeps ids nonzero and injective (slot N maps to N+1,
     * one live mob instance per slot); the 0x40000000 cap keeps the high bit
     * clear — the host's reserved PC/follower ids stay collision-free — and
     * bounds the id space far above any host slot count (4096). */
    return slot < 0x40000000u ? slot + 1u : 0u;
}

int arc_campaign_ai_register(arc_campaign *camp, const arc_campaign_ai_desc *d)
{
    if (!camp || !d || d->id == 0) return ARC_AI_EINVAL;
    if (arc_campaign_ai_slot(camp, d->id) >= 0) return ARC_AI_EINVAL; /* dup */
    int slot = arc_campaign_ai_slot(camp, 0);
    if (slot < 0) return ARC_AI_EFULL;
    arc_ai_critter *c = &camp->ai_pool[slot];
    arc_ai_critter_init(c, d->id, d->x, d->y);
    c->hp = d->hp;
    c->max_hp = d->max_hp > 0 ? d->max_hp : (d->hp > 0 ? d->hp : 1);
    c->charisma = d->charisma;
    c->faction = d->faction;
    c->attack_range = d->attack_range > 0 ? d->attack_range : 1;
    c->is_pc = d->is_pc ? 1 : 0;
    c->is_dead = (d->hp <= 0) ? 1 : 0;
    c->is_exempt_flee = d->is_exempt_flee ? 1 : 0;
    c->leader_id = d->leader_id;
    c->cmd = d->cmd;
    camp->ai_last_decision[slot] = ARC_AI_DECISION_NONE;
    int rc = arc_ai_register_critter(&camp->ai_state, c);
    if (rc != ARC_AI_OK) {
        memset(c, 0, sizeof *c);
        return rc;
    }
    /* Leader bookkeeping (callers register the leader first): keep the
     * follower cap honest without moving cap enforcement out of ai.c. The
     * counted flag makes unregister exactly symmetric — an over-cap
     * follower registers but never inflates the leader's count. */
    if (d->leader_id != 0) {
        arc_ai_critter *ld = arc_ai_find_critter(&camp->ai_state, d->leader_id);
        if (ld && ld != c &&
            !arc_ai_has_max_followers(ld, &camp->ai_state.cfg)) {
            ld->follower_count++;
            camp->ai_leader_counted[slot] = 1;
        }
    }
    return ARC_AI_OK;
}

int arc_campaign_ai_unregister(arc_campaign *camp, uint32_t id)
{
    int slot = arc_campaign_ai_slot(camp, id);
    if (slot < 0) return ARC_AI_EINVAL;
    arc_ai_critter *c = &camp->ai_pool[slot];
    arc_ai_state *st = &camp->ai_state;
    /* Follower bookkeeping is symmetric to register: only a follower whose
     * registration actually incremented the leader count decrements it
     * (over-cap registrations were never counted — ai_leader_counted). */
    if (c->leader_id != 0 && camp->ai_leader_counted[slot]) {
        arc_ai_critter *ld = arc_ai_find_critter(st, c->leader_id);
        if (ld && ld != c && ld->follower_count > 0) {
            ld->follower_count--;
        }
    }
    camp->ai_leader_counted[slot] = 0;
    /* Removing a LEADER orphans its followers' counted flags: a future
     * critter with the same id is a NEW leader whose count was never
     * incremented by the old followers — their flags must drop now. */
    for (int i = 0; i < ARC_AI_MAX_CRITTERS; i++) {
        if (camp->ai_pool[i].id != 0 && camp->ai_pool[i].leader_id == id) {
            camp->ai_leader_counted[i] = 0;
        }
    }
    for (int i = 0; i < st->critter_count; i++) {
        if (st->critters[i] == c) {
            memmove(&st->critters[i], &st->critters[i + 1],
                    (size_t)(st->critter_count - i - 1) * sizeof(st->critters[0]));
            st->critter_count--;
            break;
        }
    }
    memset(c, 0, sizeof *c);
    camp->ai_last_decision[slot] = ARC_AI_DECISION_NONE;
    return ARC_AI_OK;
}

arc_ai_critter *arc_campaign_ai_find(arc_campaign *camp, uint32_t id)
{
    if (!camp || id == 0) return NULL;
    return arc_ai_find_critter(&camp->ai_state, id);
}

int arc_campaign_ai_sync(arc_campaign *camp, uint32_t id, int x, int y, int hp)
{
    arc_ai_critter *c = arc_campaign_ai_find(camp, id);
    if (!c) return ARC_AI_EINVAL;
    c->x = x;
    c->y = y;
    c->hp = hp;
    c->is_dead = (hp <= 0) ? 1 : 0;
    return ARC_AI_OK;
}

int arc_campaign_ai_set_engaged(arc_campaign *camp, uint32_t id,
                                uint32_t target_id, int combat)
{
    arc_ai_critter *c = arc_campaign_ai_find(camp, id);
    if (!c) return ARC_AI_EINVAL;
    if (combat) {
        c->combat = 1;
        if (target_id != 0) c->target_id = target_id;
        /* Attacked critters defend themselves: with no decoded reaction,
         * pin a self-defense reaction below the hostility threshold so
         * arc_ai_is_hostile/arc_ai_decide accept the attacker as target
         * (clean-room: real .pro reaction fields are owner-blocked;
         * self-defense on attack is the rules-level behavior).          */
        if (!c->reaction_known) {
            c->reaction_known = 1;
            c->reaction = camp->ai_state.cfg.hostile_reaction_thresh - 1;
        }
    } else {
        c->combat = 0;
        c->target_id = 0;
    }
    return ARC_AI_OK;
}

int arc_campaign_ai_command(arc_campaign *camp, uint32_t id, arc_ai_cmd cmd)
{
    arc_ai_critter *c = arc_campaign_ai_find(camp, id);
    if (!c) return ARC_AI_EINVAL;
    return arc_ai_set_command(c, cmd);
}

uint64_t arc_campaign_ai_tick(arc_campaign *camp, const arc_coop_world *world)
{
    if (!camp) return 0;
    arc_ai_state *st = &camp->ai_state;
    const arc_ai_critter *cands[ARC_AI_MAX_CRITTERS];
    int n = 0;
    for (int i = 0; i < st->critter_count; i++) {
        if (st->critters[i]) cands[n++] = st->critters[i];
    }
    for (int i = 0; i < st->critter_count; i++) {
        arc_ai_critter *c = st->critters[i];
        /* PCs are player-driven; dead critters neither decide nor move. */
        if (!c || c->is_pc || c->is_dead) continue;
        arc_ai_decision_result r = arc_ai_decide(c, cands, n, world,
                                                 &st->cfg, NULL, NULL, NULL);
        int slot = arc_campaign_ai_slot(camp, c->id);
        if (slot >= 0) camp->ai_last_decision[slot] = r.decision;
    }
    camp->ai_tick_count++;
    uint64_t h = 1469598103934665603ULL;
    fnv1a(&h, (uint64_t)camp->ai_tick_count);
    for (int slot = 0; slot < ARC_AI_MAX_CRITTERS; slot++) {
        if (camp->ai_pool[slot].id != 0) {
            fnv1a(&h, (uint64_t)(uint32_t)(slot + 1));
            fnv1a(&h, arc_ai_critter_hash(&camp->ai_pool[slot]));
        }
    }
    return h;
}

arc_ai_decision arc_campaign_ai_last_decision(const arc_campaign *camp,
                                              uint32_t id)
{
    int slot = arc_campaign_ai_slot(camp, id);
    return (slot >= 0) ? camp->ai_last_decision[slot] : ARC_AI_DECISION_NONE;
}

int arc_campaign_ai_count(const arc_campaign *camp)
{
    return camp ? camp->ai_state.critter_count : 0;
}
