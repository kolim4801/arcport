/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-08 Real-Time & Turn-Based Combat Core (docs/spec/combat.md, B-123, D-069).
 *
 * Integer-only, float-free (D-025/D-026), libc-only implementation.
 */
#include "game/combat.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Payload struct stored inside TimeEvents for combat */
typedef struct {
    uint32_t effect_id;
    uint32_t actor_id;
    uint32_t is_tick;
    uint32_t ap_amount;
} combat_te_payload;

/* Forward declarations */
static void trace_append(arc_combat *c, const char *fmt, ...);
static int combat_te_handler(const arc_timeevent *ev, void *user);

/* --- Error string mapping ------------------------------------------------ */
const char *arc_combat_strerror(int code)
{
    switch (code) {
        case ARC_COMBAT_OK:            return "ok";
        case ARC_COMBAT_EINVAL:        return "invalid argument";
        case ARC_COMBAT_ERANGE:        return "out of range";
        case ARC_COMBAT_EFULL:         return "table full";
        case ARC_COMBAT_ENOAP:         return "insufficient action points";
        case ARC_COMBAT_EDENIED:       return "action denied";
        case ARC_COMBAT_ESTATE:        return "illegal combat state";
        case ARC_COMBAT_EUNKNOWN_DMG:  return "unknown damage type";
        case ARC_COMBAT_ENOAMMO:       return "out of ammunition";
        default:                       return "unknown combat error";
    }
}

/* --- Arcanum combat curves ----------------------------------------------- */
int32_t arc_combat_arcanum_str_dmg_bonus(int32_t strength)
{
    /* Index 0 is STR 1. The last entry is the STR 20 bonus. */
    static const int8_t bonuses[20] = {
        -4, -4, -3, -3, -2, -2, -1, -1, 0, 0,
         1,  1,  2,  3,  4,  5,  6,  8, 10, 14
    };

    if (strength < 1) return bonuses[0];
    if (strength <= 20) return bonuses[strength - 1];

    int64_t bonus = bonuses[19] + ((int64_t)strength - 20) * 4;
    return bonus > INT32_MAX ? INT32_MAX : (int32_t)bonus;
}

int32_t arc_combat_arcanum_dx_speed(int32_t dexterity)
{
    if (dexterity < 1) return 1;
    if (dexterity < 20) return dexterity;
    if (dexterity >= ARC_COMBAT_ARCANUM_SPEED_CAP - 5)
        return ARC_COMBAT_ARCANUM_SPEED_CAP;
    return dexterity + 5;
}

int32_t arc_combat_arcanum_mitigate(int32_t raw_damage, int32_t dr,
                                  int32_t resist_pct)
{
    if (raw_damage <= 0 || resist_pct >= 100) return 0;
    if (resist_pct < 0) resist_pct = 0;
    if (dr < 0) dr = 0;

    int64_t damage = (int64_t)raw_damage * (100 - resist_pct) / 100 - dr;
    return damage > 0 ? (int32_t)damage : 0;
}

/* --- Deterministic Splitmix32 PRNG (SA-06 §11) --------------------------- */
static uint32_t splitmix32(uint32_t *s)
{
    *s += 0x9E3779B9u;
    uint32_t z = *s;
    z ^= z >> 16; z *= 0x21F0AAADu;
    z ^= z >> 15; z *= 0x735A2D97u;
    z ^= z >> 15;
    return z;
}

/* --- Scripted Roll Tape Double ------------------------------------------- */
arc_combat_roll_tape arc_combat_roll_tape_create(const uint32_t *rolls, uint32_t count)
{
    arc_combat_roll_tape t;
    t.rolls = rolls;
    t.count = count;
    t.cursor = 0;
    return t;
}

uint32_t arc_combat_roll_tape_draw(void *user, uint32_t bound)
{
    arc_combat_roll_tape *t = (arc_combat_roll_tape *)user;
    if (!t || !t->rolls || t->cursor >= t->count) {
        return 0;
    }
    uint32_t val = t->rolls[t->cursor++];
    if (bound > 0 && val >= bound) {
        return bound - 1;
    }
    return val;
}

/* --- Configuration defaults ---------------------------------------------- */
arc_combat_cfg arc_combat_default_cfg(void)
{
    arc_combat_cfg c;
    memset(&c, 0, sizeof(c));
    c.default_mode = ARC_COMBAT_MODE_TB;
    c.ap_base = 0;
    c.ap_per_speed = 1;
    c.ap_from_speed = NULL;
    c.ap_user = NULL;
    c.carry_over_ap = 0;
    c.cost_move = 1;
    c.cost_attack = 3;
    c.cost_reload = 2;
    c.cost_item = 2;
    c.cost_spell = 3;
    c.cost_stand = 2;
    c.tb_ms_per_ap = 100;
    c.tb_end_turn_ms = 100;
    c.tb_round_wrap_ms = 0;
    c.rt_recharge_ms_per_ap = 100;
    c.crit_miss_max = 4;
    c.miss_max = 24;
    c.hit_max = 94;
    c.crit_multiplier = 2;
    c.roll_fn = NULL;
    c.rng_user = NULL;
    c.splitmix_seed = 12345;
    c.on_hook = NULL;
    c.hook_user = NULL;
    c.can_move_visible = NULL;
    c.leash_user = NULL;
    c.coop_gate = NULL;
    return c;
}

/* --- Trace Logger -------------------------------------------------------- */
static void trace_append(arc_combat *c, const char *fmt, ...)
{
    if (!c || c->trace_len >= sizeof(c->trace) - 1) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(c->trace + c->trace_len, sizeof(c->trace) - c->trace_len, fmt, args);
    va_end(args);
    if (n > 0) {
        size_t un = (size_t)n;
        if (c->trace_len + un >= sizeof(c->trace)) {
            c->trace_len = sizeof(c->trace) - 1;
        } else {
            c->trace_len += un;
        }
    }
}

const char *arc_combat_get_trace(const arc_combat *c)
{
    return c ? c->trace : "";
}

void arc_combat_clear_trace(arc_combat *c)
{
    if (c) {
        c->trace[0] = '\0';
        c->trace_len = 0;
    }
}

uint32_t arc_combat_unknown_dmg_stops(const arc_combat *c)
{
    return c ? c->unknown_dmg_stops : 0;
}

/* --- Initialization & Actor lookup --------------------------------------- */
int arc_combat_init(arc_combat *c, const arc_combat_cfg *cfg, arc_timeevent_queue *te_q)
{
    if (!c) {
        return ARC_COMBAT_EINVAL;
    }
    memset(c, 0, sizeof(*c));
    if (cfg) {
        c->cfg = *cfg;
    } else {
        c->cfg = arc_combat_default_cfg();
    }
    c->mode = c->cfg.default_mode;
    c->time_queue = te_q;
    c->sim_time_ms = 0;
    c->current_round = 1;
    c->next_effect_id = 1;
    return ARC_COMBAT_OK;
}

int arc_combat_add_actor(arc_combat *c, const arc_combat_actor *actor)
{
    if (!c || !actor || actor->id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    if (c->actor_count >= ARC_COMBAT_MAX_ACTORS) {
        return ARC_COMBAT_EFULL;
    }
    for (uint32_t i = 0; i < c->actor_count; i++) {
        if (c->actors[i].active && c->actors[i].id == actor->id) {
            return ARC_COMBAT_EINVAL;
        }
    }
    arc_combat_actor *slot = &c->actors[c->actor_count++];
    *slot = *actor;
    slot->active = 1;
    slot->name[ARC_COMBAT_NAME_MAX - 1] = '\0';
    if (slot->name[0] == '\0') {
        snprintf(slot->name, sizeof(slot->name), "%u", actor->id);
    }
    return ARC_COMBAT_OK;
}

arc_combat_actor *arc_combat_get_actor(arc_combat *c, uint32_t actor_id)
{
    if (!c || actor_id == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < c->actor_count; i++) {
        if (c->actors[i].active && c->actors[i].id == actor_id) {
            return &c->actors[i];
        }
    }
    return NULL;
}

const arc_combat_actor *arc_combat_get_actor_const(const arc_combat *c, uint32_t actor_id)
{
    return arc_combat_get_actor((arc_combat *)c, actor_id);
}

uint32_t arc_combat_actor_count(const arc_combat *c)
{
    return c ? c->actor_count : 0;
}

/* --- AP calculation & Turn-based flow ------------------------------------ */
static int32_t calc_ap_pool(arc_combat *c, arc_combat_actor *a)
{
    int32_t ap = 0;
    if (a->ap_refill_override > 0) {
        ap = a->ap_refill_override;
    } else if (c->cfg.ap_from_speed) {
        ap = c->cfg.ap_from_speed(c->cfg.ap_user, a->speed);
    } else {
        ap = c->cfg.ap_base + a->speed * c->cfg.ap_per_speed;
    }
    return ap >= 0 ? ap : 0;
}

static void build_turn_order(arc_combat *c)
{
    c->turn_order_count = 0;
    for (uint32_t i = 0; i < c->actor_count; i++) {
        arc_combat_actor *a = &c->actors[i];
        if (a->active && !a->dead && !a->unconscious) {
            c->turn_order[c->turn_order_count++] = a->id;
        }
    }
    /* Stable insertion sort by speed descending. Equal speed preserves registration order. */
    for (uint32_t i = 1; i < c->turn_order_count; i++) {
        uint32_t key_id = c->turn_order[i];
        arc_combat_actor *key_act = arc_combat_get_actor(c, key_id);
        int32_t key_speed = key_act ? key_act->speed : 0;
        int32_t j = (int32_t)i - 1;
        while (j >= 0) {
            arc_combat_actor *aj = arc_combat_get_actor(c, c->turn_order[j]);
            int32_t aj_speed = aj ? aj->speed : 0;
            if (aj_speed < key_speed) {
                c->turn_order[j + 1] = c->turn_order[j];
                j--;
            } else {
                break;
            }
        }
        c->turn_order[j + 1] = key_id;
    }
}

/* --- ARC-03 (audit #3): data-driven actors & kill XP ---------------------- */
int arc_combat_actor_from_desc(arc_combat_actor *out, uint32_t id,
                               const char *name, const arc_combat_fighter_desc *d)
{
    if (!out || !d || id == 0 || d->max_hp <= 0) {
        return ARC_COMBAT_EINVAL;
    }
    memset(out, 0, sizeof *out);
    out->id = id;
    if (name && name[0]) {
        snprintf(out->name, sizeof out->name, "%s", name);
    }
    out->controller = d->controller;
    out->speed = d->speed > 0 ? d->speed : 1;
    out->ap_refill_override = d->ap_refill;
    out->max_hp = d->max_hp;
    if (d->hp > 0) {
        out->hp = d->hp <= d->max_hp ? d->hp : d->max_hp;
    } else {
        out->hp = d->max_hp;
    }
    out->max_fatigue = d->max_fatigue > 0 ? d->max_fatigue : d->max_hp;
    out->fatigue = d->fatigue > 0 ? d->fatigue : out->max_fatigue;
    out->base_damage = d->base_damage;
    out->dmg_mod = d->dmg_mod;
    out->to_hit_mod = d->to_hit_mod;
    out->dr[ARC_DMG_NORMAL] = d->dr_normal;
    out->dr[ARC_DMG_FIRE]       = d->dr_fire;
    out->dr[ARC_DMG_ELECTRICAL] = d->dr_electrical;
    out->dr[ARC_DMG_POISON]     = d->dr_poison;
    out->dr[ARC_DMG_FATIGUE]    = d->dr_fatigue;
    out->attack_cost_ap = d->attack_cost_ap;
    out->attack_range = d->attack_range;
    out->armor_class = d->armor_class;
    out->range_penalty_per_tile = d->range_penalty_per_tile;
    out->crit_miss_mod = d->crit_miss_mod;
    out->fatigue_damage = d->fatigue_damage;
    out->called_shot = d->called_shot;
    out->weapon_max_hp = d->weapon_max_hp;
    if (d->weapon_max_hp > 0 && d->weapon_hp < 0) {
        out->weapon_hp = d->weapon_max_hp;
    } else if (d->weapon_max_hp > 0 && d->weapon_hp > d->weapon_max_hp) {
        out->weapon_hp = d->weapon_max_hp;
    } else {
        out->weapon_hp = d->weapon_hp;
    }
    out->backstab_bonus_pct = d->backstab_bonus_pct;
    out->dmg_type = ARC_DMG_NORMAL;
    out->xp_bounty = d->xp_bounty;
    out->ap = out->ap_refill_override;
    out->max_ap = out->ap;
    return ARC_COMBAT_OK;
}

int32_t arc_combat_kill_xp(const arc_combat_actor *a)
{
    if (!a) {
        return 0;
    }
    if (a->xp_bounty > 0) {
        return a->xp_bounty;
    }
    int64_t xp = (int64_t)a->max_hp * 15;
    if (xp < 25) { xp = 25; }
    if (xp > 1200) { xp = 1200; }
    return (int32_t)xp;
}

int arc_combat_remove_actor(arc_combat *c, uint32_t actor_id)
{
    if (!c || actor_id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *a = arc_combat_get_actor(c, actor_id);
    if (!a) {
        return ARC_COMBAT_EINVAL;
    }
    a->active = 0;
    if (c->current_actor_id == actor_id) {
        c->current_actor_id = 0;
    }
    if (c->mode == ARC_COMBAT_MODE_TB) {
        build_turn_order(c);
        if (c->turn_order_count > 0 && c->current_actor_id == 0) {
            c->current_actor_id = c->turn_order[0];
        }
    }
    return ARC_COMBAT_OK;
}

int arc_combat_set_mode(arc_combat *c, int mode)
{
    if (!c || (mode != ARC_COMBAT_MODE_NONE &&
               mode != ARC_COMBAT_MODE_RT &&
               mode != ARC_COMBAT_MODE_TB)) {
        return ARC_COMBAT_EINVAL;
    }
    c->mode = mode;
    if (mode == ARC_COMBAT_MODE_TB) {
        build_turn_order(c);
        if (c->turn_order_count > 0 && c->current_actor_id == 0) {
            c->current_actor_id = c->turn_order[0];
            c->turn_order_idx = 0;
        }
    }
    return ARC_COMBAT_OK;
}

int arc_combat_get_mode(const arc_combat *c)
{
    return c ? c->mode : ARC_COMBAT_MODE_NONE;
}

int arc_combat_tb_start(arc_combat *c)
{
    if (!c) {
        return ARC_COMBAT_EINVAL;
    }
    c->mode = ARC_COMBAT_MODE_TB;
    build_turn_order(c);
    c->current_round = 1;
    if (c->turn_order_count > 0) {
        c->turn_order_idx = 0;
        c->current_actor_id = c->turn_order[0];
        arc_combat_actor *cur = arc_combat_get_actor(c, c->current_actor_id);
        if (cur) {
            cur->ap = calc_ap_pool(c, cur);
            cur->max_ap = cur->ap;
            trace_append(c, "owner(%s, AP=%d, t=%llu)\n",
                         cur->name, cur->ap, (unsigned long long)c->sim_time_ms);
        }
    }
    return ARC_COMBAT_OK;
}

int arc_combat_tb_end(arc_combat *c)
{
    if (!c) {
        return ARC_COMBAT_EINVAL;
    }
    c->mode = ARC_COMBAT_MODE_NONE;
    return ARC_COMBAT_OK;
}

int arc_combat_whos_turn_set(arc_combat *c, uint32_t actor_id)
{
    if (!c) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *a = arc_combat_get_actor(c, actor_id);
    if (!a || a->dead || a->unconscious) {
        return ARC_COMBAT_EINVAL;
    }
    c->current_actor_id = actor_id;
    for (uint32_t i = 0; i < c->turn_order_count; i++) {
        if (c->turn_order[i] == actor_id) {
            c->turn_order_idx = i;
            break;
        }
    }
    return ARC_COMBAT_OK;
}

uint32_t arc_combat_current_actor(const arc_combat *c)
{
    return c ? c->current_actor_id : 0;
}

uint32_t arc_combat_current_round(const arc_combat *c)
{
    return c ? c->current_round : 0;
}

uint64_t arc_combat_sim_time(const arc_combat *c)
{
    return c ? c->sim_time_ms : 0;
}

uint32_t arc_combat_drain_events(arc_combat *c, uint32_t max_drain)
{
    if (!c || !c->time_queue) {
        return 0;
    }
    return arc_timeevent_drain(c->time_queue, c->sim_time_ms, max_drain,
                               combat_te_handler, c);
}

int arc_combat_end_turn(arc_combat *c, int player_id, uint32_t actor_id)
{
    if (!c) {
        return ARC_COMBAT_EINVAL;
    }
    if (c->mode != ARC_COMBAT_MODE_TB) {
        return ARC_COMBAT_ESTATE;
    }
    arc_combat_actor *cur = arc_combat_get_actor(c, actor_id);
    if (!cur) {
        return ARC_COMBAT_EINVAL;
    }
    if (c->paused) {
        return ARC_COMBAT_EDENIED;
    }
    if (actor_id != c->current_actor_id) {
        if (player_id == ARC_COMBAT_CTRL_P2) {
            c->p2_denied++;
        }
        return ARC_COMBAT_EDENIED;
    }
    if (player_id == ARC_COMBAT_CTRL_P2 && cur->controller != ARC_COMBAT_CTRL_P2) {
        c->p2_denied++;
        return ARC_COMBAT_EDENIED;
    }

    trace_append(c, "input: %s end\n", cur->name);

    int32_t discarded = cur->ap;
    if (!c->cfg.carry_over_ap) {
        cur->ap = 0;
    } else {
        discarded = 0;
    }

    /* Record cur speed and registration slot before advancing time / events / rebuilding turn order */
    int32_t cur_speed = cur->speed;
    uint32_t cur_slot = (uint32_t)(cur - c->actors);

    c->sim_time_ms += (uint64_t)c->cfg.tb_end_turn_ms;
    arc_combat_drain_events(c, 0);

    trace_append(c, "  end(%s, discard=%d); clock(%llu); ",
                 cur->name, discarded, (unsigned long long)c->sim_time_ms);

    /* Advance turn order to next conscious/alive actor */
    build_turn_order(c);
    if (c->turn_order_count == 0) {
        c->current_actor_id = 0;
        return ARC_COMBAT_OK;
    }

    int found = 0;
    for (uint32_t i = 0; i < c->turn_order_count; i++) {
        arc_combat_actor *u = arc_combat_get_actor(c, c->turn_order[i]);
        if (!u) {
            continue;
        }
        uint32_t u_slot = (uint32_t)(u - c->actors);
        if ((u->speed < cur_speed) || (u->speed == cur_speed && u_slot > cur_slot)) {
            c->turn_order_idx = i;
            found = 1;
            break;
        }
    }

    if (!found) {
        c->current_round++;
        c->turn_order_idx = 0;
        if (c->cfg.tb_round_wrap_ms > 0 && c->mode == ARC_COMBAT_MODE_TB) {
            c->sim_time_ms += (uint64_t)c->cfg.tb_round_wrap_ms;
            arc_combat_drain_events(c, 0);
        }
        trace_append(c, "round(%u); ", c->current_round);
    }

    c->current_actor_id = c->turn_order[c->turn_order_idx];
    arc_combat_actor *next_act = arc_combat_get_actor(c, c->current_actor_id);
    if (next_act) {
        next_act->ap = calc_ap_pool(c, next_act);
        next_act->max_ap = next_act->ap;
        trace_append(c, "owner(%s, AP=%d, t=%llu)\n",
                     next_act->name, next_act->ap, (unsigned long long)c->sim_time_ms);
    }

    return ARC_COMBAT_OK;
}

/* --- Real-Time AP recharge scheduler ------------------------------------- */
static void schedule_rt_recharge(arc_combat *c, uint32_t actor_id, int32_t cost)
{
    if (c->mode == ARC_COMBAT_MODE_RT && c->time_queue && cost > 0) {
        combat_te_payload p;
        p.effect_id = 0;
        p.actor_id = actor_id;
        p.is_tick = 0;
        p.ap_amount = (uint32_t)cost;
        uint64_t fire_k = c->sim_time_ms + (uint64_t)cost * c->cfg.rt_recharge_ms_per_ap;
        uint32_t dummy_handle = 0;
        arc_timeevent_enqueue(c->time_queue, fire_k, ARC_TIMEEVENT_KIND_COMBAT_RECHARGE,
                              actor_id, &p, sizeof(p), &dummy_handle);
    }
}

/* --- Action checking helper ---------------------------------------------- */
static int check_action_allowed(arc_combat *c, int player_id, uint32_t actor_id,
                                int32_t cost, arc_combat_actor **out_act)
{
    if (!c || actor_id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *act = arc_combat_get_actor(c, actor_id);
    if (!act || !act->active || act->dead || act->unconscious) {
        return ARC_COMBAT_EINVAL;
    }
    if (c->paused) {
        return ARC_COMBAT_EDENIED;
    }
    if (c->mode == ARC_COMBAT_MODE_TB) {
        if (actor_id != c->current_actor_id) {
            if (player_id == ARC_COMBAT_CTRL_P2) {
                c->p2_denied++;
            }
            return ARC_COMBAT_EDENIED;
        }
        if (player_id == ARC_COMBAT_CTRL_P2 && act->controller != ARC_COMBAT_CTRL_P2) {
            c->p2_denied++;
            return ARC_COMBAT_EDENIED;
        }
    }
    if (act->ap < cost) {
        return ARC_COMBAT_ENOAP;
    }
    *out_act = act;
    return ARC_COMBAT_OK;
}

/* --- Move Action --------------------------------------------------------- */
int arc_combat_move(arc_combat *c, int player_id, uint32_t actor_id, int dx, int dy)
{
    if (!c) {
        return ARC_COMBAT_EINVAL;
    }
    int32_t cost = c->cfg.cost_move;
    arc_combat_actor *act = NULL;
    int rc = check_action_allowed(c, player_id, actor_id, cost, &act);
    if (rc != ARC_COMBAT_OK) {
        return rc;
    }

    int target_x = act->x + dx;
    int target_y = act->y + dy;
    if (c->cfg.can_move_visible) {
        if (!c->cfg.can_move_visible(c->cfg.leash_user, actor_id, target_x, target_y)) {
            return ARC_COMBAT_EDENIED;
        }
    }

    act->ap -= cost;
    act->x = target_x;
    act->y = target_y;
    schedule_rt_recharge(c, actor_id, cost);

    trace_append(c, "input: %s move\n", act->name);
    if (c->mode == ARC_COMBAT_MODE_TB) {
        c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
        arc_combat_drain_events(c, 0);
    }
    trace_append(c, "  action(%s, move, AP=%d); clock(%llu)\n",
                 act->name, act->ap, (unsigned long long)c->sim_time_ms);

    return ARC_COMBAT_OK;
}

/* --- Internal Damage Applicator ------------------------------------------ */
static int apply_damage_core(arc_combat *c, uint32_t attacker_id, uint32_t target_id,
                             int dmg_type, int32_t base_dmg, int32_t mod,
                             int is_crit, int unresistable, int32_t *out_applied,
                             bool dispatch_taking_damage)
{
    (void)attacker_id;
    if (!c || target_id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *target = arc_combat_get_actor(c, target_id);
    if (!target || !target->active || target->dead) {
        return ARC_COMBAT_EINVAL;
    }
    if (dmg_type < 0 || dmg_type >= ARC_COMBAT_MAX_DAMAGE_TYPES || dmg_type > ARC_DMG_FATIGUE) {
        c->unknown_dmg_stops++;
        return ARC_COMBAT_EUNKNOWN_DMG;
    }

    int32_t applied = 0;
    if (unresistable) {
        int32_t raw = base_dmg + mod;
        if (raw < 0) { raw = 0; }
        if (is_crit) { raw *= c->cfg.crit_multiplier; }
        applied = raw;
    } else {
        int32_t dr = target->dr[dmg_type];
        int32_t res = target->resist[dmg_type];
        int32_t raw = base_dmg + mod - dr;
        if (raw < 0) { raw = 0; }
        if (is_crit) { raw *= c->cfg.crit_multiplier; }
        applied = (int32_t)(((int64_t)raw * (100 - res)) / 100);
        if (applied < 0) { applied = 0; }
    }

    if (dispatch_taking_damage && c->cfg.on_hook) {
        c->cfg.on_hook(c->cfg.hook_user, SAP_TAKING_DAMAGE, target_id);
    }

    if (dmg_type == ARC_DMG_FATIGUE) {
        target->fatigue -= applied;
        if (target->fatigue <= 0) {
            target->fatigue = 0;
            target->unconscious = 1;
        }
    } else {
        target->hp -= applied;
        if (target->hp <= 0) {
            if (target->invulnerable) {
                target->hp = 1;
                target->dead = 0;
            } else {
                target->hp = 0;
                target->dead = 1;
                if (c->cfg.on_hook) {
                    c->cfg.on_hook(c->cfg.hook_user, SAP_DYING, target_id);
                }
            }
        }
    }

    if (out_applied) {
        *out_applied = applied;
    }
    return ARC_COMBAT_OK;
}

int arc_combat_apply_damage(arc_combat *c, uint32_t attacker_id, uint32_t target_id,
                             int dmg_type, int32_t base_dmg, int32_t mod,
                             int is_crit, int unresistable, int32_t *out_applied)
{
    return apply_damage_core(c, attacker_id, target_id, dmg_type, base_dmg, mod,
                             is_crit, unresistable, out_applied, true);
}

/* --- Attack Action ------------------------------------------------------- */
int arc_combat_attack(arc_combat *c, int player_id, uint32_t attacker_id,
                      uint32_t target_id, int unresistable)
{
    if (!c || attacker_id == 0 || target_id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *target = arc_combat_get_actor(c, target_id);
    if (!target || !target->active || target->dead) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *att = arc_combat_get_actor(c, attacker_id);
    if (!att) {
        return ARC_COMBAT_EINVAL;
    }
    int64_t dist = 0;
    {
        int64_t dx = (int64_t)target->x - (int64_t)att->x;
        if (dx < 0) { dx = -dx; }
        int64_t dy = (int64_t)target->y - (int64_t)att->y;
        if (dy < 0) { dy = -dy; }
        dist = (dx > dy) ? dx : dy;
        if (att->attack_range > 0 && dist > (int64_t)att->attack_range) {
            return ARC_COMBAT_ERANGE;
        }
    }
    int32_t cost = att->attack_cost_ap > 0 ? att->attack_cost_ap : c->cfg.cost_attack;
    int rc = check_action_allowed(c, player_id, attacker_id, cost, &att);
    if (rc != ARC_COMBAT_OK) {
        return rc;
    }

    att->ap -= cost;
    schedule_rt_recharge(c, attacker_id, cost);

    /* Seeded roll in 0..99 */
    uint32_t raw_roll = 0;
    if (c->cfg.roll_fn) {
        raw_roll = c->cfg.roll_fn(c->cfg.rng_user, 100);
    } else {
        raw_roll = splitmix32(&c->cfg.splitmix_seed) % 100;
    }

    int32_t eff_roll = (int32_t)raw_roll + att->to_hit_mod - target->armor_class;
    if (dist > 1 && att->range_penalty_per_tile > 0) {
        int64_t rpen = (dist - 1) * (int64_t)att->range_penalty_per_tile;
        if (rpen > 100) { rpen = 100; }
        eff_roll -= (int32_t)rpen;
    }
    if (att->called_shot == ARC_COMBAT_SHOT_HEAD) {
        eff_roll -= 20;
    } else if (att->called_shot == ARC_COMBAT_SHOT_ARM ||
               att->called_shot == ARC_COMBAT_SHOT_LEG) {
        eff_roll -= 15;
    }
    if (eff_roll < 0) { eff_roll = 0; }
    if (eff_roll > 99) { eff_roll = 99; }

    int weapon_broken = (att->weapon_max_hp > 0 && att->weapon_hp <= 0);
    int32_t eff_crit_miss_max =
        c->cfg.crit_miss_max + att->crit_miss_mod + (weapon_broken ? 10 : 0);
    if (eff_crit_miss_max < 0) { eff_crit_miss_max = 0; }
    if (eff_crit_miss_max > c->cfg.miss_max) { eff_crit_miss_max = c->cfg.miss_max; }

    arc_combat_roll_result res;
    if (eff_roll <= eff_crit_miss_max) {
        res = ARC_COMBAT_ROLL_CRIT_MISS;
    } else if (eff_roll <= c->cfg.miss_max) {
        res = ARC_COMBAT_ROLL_MISS;
    } else if (eff_roll <= c->cfg.hit_max) {
        res = ARC_COMBAT_ROLL_HIT;
    } else {
        res = ARC_COMBAT_ROLL_CRIT_HIT;
    }

    trace_append(c, "input: %s attack %s\n", att->name, target->name);

    if (res == ARC_COMBAT_ROLL_CRIT_MISS) {
        trace_append(c, "  action(%s, attack, AP=%d, roll=%u, crit-miss)\n",
                     att->name, att->ap, raw_roll);
        if (c->cfg.on_hook) {
            c->cfg.on_hook(c->cfg.hook_user, SAP_CRITICAL_MISS, attacker_id);
        }
        att->weapon_dropped = 1;
        if (att->weapon_max_hp > 0 && att->weapon_hp > 0) {
            att->weapon_hp = (att->weapon_hp > 5) ? (att->weapon_hp - 5) : 0;
        }
        if (c->mode == ARC_COMBAT_MODE_TB) {
            c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
            arc_combat_drain_events(c, 0);
        }
        trace_append(c, "  hook(CriticalMiss, %s); drop(%s); clock(%llu)\n",
                     att->name, att->name, (unsigned long long)c->sim_time_ms);
    } else if (res == ARC_COMBAT_ROLL_MISS) {
        trace_append(c, "  action(%s, attack, AP=%d, roll=%u, miss)\n",
                     att->name, att->ap, raw_roll);
        if (c->cfg.on_hook) {
            c->cfg.on_hook(c->cfg.hook_user, SAP_MISS, attacker_id);
        }
        if (c->mode == ARC_COMBAT_MODE_TB) {
            c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
            arc_combat_drain_events(c, 0);
        }
        trace_append(c, "  hook(Miss, %s); clock(%llu)\n",
                     att->name, (unsigned long long)c->sim_time_ms);
    } else {
        const char *res_name = (res == ARC_COMBAT_ROLL_CRIT_HIT) ? "crit-hit" : "hit";
        trace_append(c, "  action(%s, attack, AP=%d, roll=%u, %s)\n",
                     att->name, att->ap, raw_roll, res_name);
        if (res == ARC_COMBAT_ROLL_CRIT_HIT && c->cfg.on_hook) {
            c->cfg.on_hook(c->cfg.hook_user, SAP_CRITICAL_HIT, attacker_id);
        }
        if (c->cfg.on_hook) {
            c->cfg.on_hook(c->cfg.hook_user, SAP_HIT, attacker_id);
            c->cfg.on_hook(c->cfg.hook_user, SAP_CRITTER_HITS, attacker_id);
            c->cfg.on_hook(c->cfg.hook_user, SAP_TAKING_DAMAGE, target_id);
        }
        if (res == ARC_COMBAT_ROLL_CRIT_HIT) {
            trace_append(c, "  hook(CriticalHit, %s); hook(Hit, %s); hook(CritterHits, %s); hook(TakingDamage, %s)\n",
                         att->name, att->name, att->name, target->name);
        } else {
            trace_append(c, "  hook(Hit, %s); hook(CritterHits, %s); hook(TakingDamage, %s)\n",
                         att->name, att->name, target->name);
        }

        int is_crit = (res == ARC_COMBAT_ROLL_CRIT_HIT);
        int32_t base = att->base_damage > 0 ? att->base_damage : 4;
        if (weapon_broken && base > 2) { base = 2; }
        if (att->called_shot == ARC_COMBAT_SHOT_HEAD) {
            base += (base + 1) / 2;
        }
        if (att->backstab_bonus_pct > 0) {
            int32_t bs = (att->backstab_bonus_pct > 150) ? 150 : att->backstab_bonus_pct;
            base = (int32_t)(((int64_t)base * (100 + bs)) / 100);
        }
        int32_t mod = att->dmg_mod;
        int dmg_t = att->dmg_type;
        int32_t applied = 0;
        apply_damage_core(c, attacker_id, target_id, dmg_t, base, mod, is_crit,
                          unresistable, &applied, false);
        if (att->fatigue_damage > 0 && !target->dead) {
            apply_damage_core(c, attacker_id, target_id, ARC_DMG_FATIGUE,
                              att->fatigue_damage, 0, is_crit, unresistable,
                              NULL, false);
        }
        if (!target->dead) {
            if (att->called_shot == ARC_COMBAT_SHOT_ARM && is_crit) {
                target->weapon_dropped = 1;
            } else if (att->called_shot == ARC_COMBAT_SHOT_LEG) {
                target->ap = (target->ap > 2) ? (target->ap - 2) : 0;
                apply_damage_core(c, attacker_id, target_id, ARC_DMG_FATIGUE,
                                  2, 0, 0, unresistable, NULL, false);
            }
        }
        if (att->weapon_max_hp > 0 && att->weapon_hp > 0 &&
            dmg_t >= 0 && dmg_t < ARC_COMBAT_MAX_DAMAGE_TYPES &&
            target->dr[dmg_t] >= 5) {
            att->weapon_hp--;
        }

        if (c->mode == ARC_COMBAT_MODE_TB) {
            c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
            arc_combat_drain_events(c, 0);
        }
        trace_append(c, "  damage(%s, HP=%d); clock(%llu)\n",
                     target->name, target->hp, (unsigned long long)c->sim_time_ms);
    }

    return ARC_COMBAT_OK;
}

/* --- Other discrete actions ---------------------------------------------- */
int arc_combat_reload(arc_combat *c, int player_id, uint32_t actor_id)
{
    if (!c) { return ARC_COMBAT_EINVAL; }
    int32_t cost = c->cfg.cost_reload;
    arc_combat_actor *act = NULL;
    int rc = check_action_allowed(c, player_id, actor_id, cost, &act);
    if (rc != ARC_COMBAT_OK) { return rc; }
    act->ap -= cost;
    schedule_rt_recharge(c, actor_id, cost);
    if (c->mode == ARC_COMBAT_MODE_TB) {
        c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
        arc_combat_drain_events(c, 0);
    }
    return ARC_COMBAT_OK;
}

int arc_combat_use_item(arc_combat *c, int player_id, uint32_t actor_id)
{
    if (!c) { return ARC_COMBAT_EINVAL; }
    int32_t cost = c->cfg.cost_item;
    arc_combat_actor *act = NULL;
    int rc = check_action_allowed(c, player_id, actor_id, cost, &act);
    if (rc != ARC_COMBAT_OK) { return rc; }
    act->ap -= cost;
    schedule_rt_recharge(c, actor_id, cost);
    if (c->mode == ARC_COMBAT_MODE_TB) {
        c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
        arc_combat_drain_events(c, 0);
    }
    return ARC_COMBAT_OK;
}

int arc_combat_cast_spell(arc_combat *c, int player_id, uint32_t actor_id)
{
    if (!c) { return ARC_COMBAT_EINVAL; }
    int32_t cost = c->cfg.cost_spell;
    arc_combat_actor *act = NULL;
    int rc = check_action_allowed(c, player_id, actor_id, cost, &act);
    if (rc != ARC_COMBAT_OK) { return rc; }
    act->ap -= cost;
    schedule_rt_recharge(c, actor_id, cost);
    if (c->mode == ARC_COMBAT_MODE_TB) {
        c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
        arc_combat_drain_events(c, 0);
    }
    return ARC_COMBAT_OK;
}

int arc_combat_stand(arc_combat *c, int player_id, uint32_t actor_id)
{
    if (!c) { return ARC_COMBAT_EINVAL; }
    int32_t cost = c->cfg.cost_stand;
    arc_combat_actor *act = NULL;
    int rc = check_action_allowed(c, player_id, actor_id, cost, &act);
    if (rc != ARC_COMBAT_OK) { return rc; }
    act->ap -= cost;
    schedule_rt_recharge(c, actor_id, cost);
    if (c->mode == ARC_COMBAT_MODE_TB) {
        c->sim_time_ms += (uint64_t)cost * c->cfg.tb_ms_per_ap;
        arc_combat_drain_events(c, 0);
    }
    return ARC_COMBAT_OK;
}

/* --- Healing & State accessors ------------------------------------------- */
int arc_combat_heal_hp(arc_combat *c, uint32_t actor_id, int32_t amount)
{
    if (!c || actor_id == 0 || amount < 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *a = arc_combat_get_actor(c, actor_id);
    if (!a || !a->active || a->dead) {
        return ARC_COMBAT_EINVAL;
    }
    a->hp += amount;
    if (a->max_hp > 0 && a->hp > a->max_hp) {
        a->hp = a->max_hp;
    }
    return ARC_COMBAT_OK;
}

int arc_combat_heal_fatigue(arc_combat *c, uint32_t actor_id, int32_t amount)
{
    if (!c || actor_id == 0 || amount < 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *a = arc_combat_get_actor(c, actor_id);
    if (!a || !a->active || a->dead) {
        return ARC_COMBAT_EINVAL;
    }
    a->fatigue += amount;
    if (a->max_fatigue > 0 && a->fatigue > a->max_fatigue) {
        a->fatigue = a->max_fatigue;
    }
    if (a->fatigue > 0) {
        a->unconscious = 0;
    }
    return ARC_COMBAT_OK;
}

int arc_combat_toggle_invulnerability(arc_combat *c, uint32_t actor_id)
{
    if (!c || actor_id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *a = arc_combat_get_actor(c, actor_id);
    if (!a || !a->active) {
        return ARC_COMBAT_EINVAL;
    }
    a->invulnerable = !a->invulnerable;
    return ARC_COMBAT_OK;
}

int arc_combat_is_dead(const arc_combat *c, uint32_t actor_id)
{
    const arc_combat_actor *a = arc_combat_get_actor_const(c, actor_id);
    return a ? a->dead : 0;
}

int arc_combat_is_unconscious(const arc_combat *c, uint32_t actor_id)
{
    const arc_combat_actor *a = arc_combat_get_actor_const(c, actor_id);
    return a ? a->unconscious : 0;
}

int arc_combat_is_invulnerable(const arc_combat *c, uint32_t actor_id)
{
    const arc_combat_actor *a = arc_combat_get_actor_const(c, actor_id);
    return a ? a->invulnerable : 0;
}

/* --- Timed Effects ------------------------------------------------------- */
int arc_combat_add_effect(arc_combat *c, uint32_t actor_id,
                           arc_combat_effect_type type, int32_t val, int dmg_type,
                           uint32_t interval_ms, uint32_t duration_ms,
                           uint32_t *out_effect_id)
{
    if (!c || actor_id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_actor *act = arc_combat_get_actor(c, actor_id);
    if (!act || !act->active || act->dead) {
        return ARC_COMBAT_EINVAL;
    }
    arc_combat_effect *eff = NULL;
    for (uint32_t i = 0; i < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; i++) {
        if (!act->effects[i].active) {
            eff = &act->effects[i];
            break;
        }
    }
    if (!eff) {
        return ARC_COMBAT_EFULL;
    }

    eff->id = c->next_effect_id++;
    eff->active = 1;
    eff->actor_id = actor_id;
    eff->type = type;
    eff->val = val;
    eff->dmg_type = dmg_type;
    eff->interval_ms = interval_ms;
    eff->expire_time_ms = c->sim_time_ms + duration_ms;
    eff->te_handle = 0;

    if (type == ARC_COMBAT_EFFECT_BUFF_TOHIT) {
        act->to_hit_mod += val;
    } else if (type == ARC_COMBAT_EFFECT_BUFF_DMG) {
        act->dmg_mod += val;
    }

    if (c->time_queue) {
        combat_te_payload p;
        p.effect_id = eff->id;
        p.actor_id = actor_id;
        p.ap_amount = 0;
        uint64_t fire_k;
        if (interval_ms > 0) {
            p.is_tick = 1;
            fire_k = c->sim_time_ms + interval_ms;
        } else {
            p.is_tick = 0;
            fire_k = eff->expire_time_ms;
        }
        arc_timeevent_enqueue(c->time_queue, fire_k, ARC_TIMEEVENT_KIND_COMBAT_EFFECT,
                              actor_id, &p, sizeof(p), &eff->te_handle);
    }

    if (out_effect_id) {
        *out_effect_id = eff->id;
    }
    return ARC_COMBAT_OK;
}

int arc_combat_remove_effect(arc_combat *c, uint32_t effect_id)
{
    if (!c || effect_id == 0) {
        return ARC_COMBAT_EINVAL;
    }
    for (uint32_t i = 0; i < c->actor_count; i++) {
        arc_combat_actor *act = &c->actors[i];
        for (uint32_t j = 0; j < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; j++) {
            arc_combat_effect *eff = &act->effects[j];
            if (eff->active && eff->id == effect_id) {
                if (eff->te_handle != 0 && c->time_queue) {
                    arc_timeevent_cancel_by_handle(c->time_queue, eff->te_handle);
                    eff->te_handle = 0;
                }
                if (eff->type == ARC_COMBAT_EFFECT_BUFF_TOHIT) {
                    act->to_hit_mod -= eff->val;
                } else if (eff->type == ARC_COMBAT_EFFECT_BUFF_DMG) {
                    act->dmg_mod -= eff->val;
                }
                eff->active = 0;
                return ARC_COMBAT_OK;
            }
        }
    }
    return ARC_COMBAT_EINVAL;
}

/* Handle one combat TimeEvent (RECHARGE or EFFECT) */
int arc_combat_handle_timeevent(arc_combat *c, const arc_timeevent *ev)
{
    if (!c || !ev) {
        return ARC_COMBAT_EINVAL;
    }
    if (ev->kind == ARC_TIMEEVENT_KIND_COMBAT_RECHARGE) {
        if (ev->payload_len >= sizeof(combat_te_payload)) {
            const combat_te_payload *p = (const combat_te_payload *)ev->payload;
            arc_combat_actor *a = arc_combat_get_actor(c, p->actor_id);
            if (a && a->active) {
                a->ap += (int32_t)p->ap_amount;
                if (a->max_ap > 0 && a->ap > a->max_ap) {
                    a->ap = a->max_ap;
                }
            }
        }
        return ARC_COMBAT_OK;
    }
    if (ev->kind == ARC_TIMEEVENT_KIND_COMBAT_EFFECT) {
        if (ev->payload_len < sizeof(combat_te_payload)) {
            return ARC_COMBAT_EINVAL;
        }
        const combat_te_payload *p = (const combat_te_payload *)ev->payload;
        arc_combat_actor *a = arc_combat_get_actor(c, p->actor_id);
        if (!a || !a->active || a->dead) {
            return ARC_COMBAT_OK;
        }
        arc_combat_effect *eff = NULL;
        for (uint32_t j = 0; j < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; j++) {
            if (a->effects[j].active && a->effects[j].id == p->effect_id) {
                eff = &a->effects[j];
                break;
            }
        }
        if (!eff || !eff->active) {
            return ARC_COMBAT_OK;
        }

        if (p->is_tick) {
            int32_t applied = 0;
            apply_damage_core(c, 0, p->actor_id, eff->dmg_type, eff->val, 0,
                              0, 0, &applied, true);
            if (eff->active && !a->dead && (c->sim_time_ms + eff->interval_ms <= eff->expire_time_ms)) {
                combat_te_payload next_p = *p;
                uint64_t next_k = c->sim_time_ms + eff->interval_ms;
                arc_timeevent_enqueue(c->time_queue, next_k, ARC_TIMEEVENT_KIND_COMBAT_EFFECT,
                                      p->actor_id, &next_p, sizeof(next_p), &eff->te_handle);
            } else {
                eff->active = 0;
                eff->te_handle = 0;
            }
        } else {
            /* Expiry */
            if (eff->type == ARC_COMBAT_EFFECT_BUFF_TOHIT) {
                a->to_hit_mod -= eff->val;
            } else if (eff->type == ARC_COMBAT_EFFECT_BUFF_DMG) {
                a->dmg_mod -= eff->val;
            }
            eff->active = 0;
            eff->te_handle = 0;
        }
        return ARC_COMBAT_OK;
    }
    return ARC_COMBAT_EINVAL;
}

/* TimeEvent drain callback */
static int combat_te_handler(const arc_timeevent *ev, void *user)
{
    arc_combat *c = (arc_combat *)user;
    if (!c || !ev) {
        return 0;
    }
    if (ev->kind == ARC_TIMEEVENT_KIND_COMBAT_RECHARGE ||
        ev->kind == ARC_TIMEEVENT_KIND_COMBAT_EFFECT) {
        arc_combat_handle_timeevent(c, ev);
        return 0;
    }
    if (c->cfg.unhandled_te_fn) {
        return c->cfg.unhandled_te_fn(ev, c->cfg.unhandled_te_user);
    }
    return 0;
}

/* --- Real-Time tick ------------------------------------------------------ */
int arc_combat_rt_tick(arc_combat *c, uint64_t sim_ms)
{
    if (!c) {
        return ARC_COMBAT_EINVAL;
    }
    if (sim_ms < c->sim_time_ms) {
        return ARC_COMBAT_EINVAL;
    }
    if (c->paused) {
        return ARC_COMBAT_OK;
    }
    c->sim_time_ms = sim_ms;
    arc_combat_drain_events(c, 0);
    return ARC_COMBAT_OK;
}

/* --- Co-op & Session controls -------------------------------------------- */
void arc_combat_set_break(arc_combat *c, int paused)
{
    if (c) {
        c->paused = paused;
        if (c->cfg.coop_gate) {
            arc_coop_owned_break(c->cfg.coop_gate);
        }
    }
}

int arc_combat_is_broken(const arc_combat *c)
{
    return c ? c->paused : 0;
}

uint32_t arc_combat_p2_denied_count(const arc_combat *c)
{
    return c ? c->p2_denied : 0;
}
