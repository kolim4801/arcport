/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-16 follower & enemy/NPC AI decision layer (B-124, D-129, docs/spec/ai.md).
 *
 * Integer-only, float-free, zero per-tick heap, libc-only (D-025/D-026).
 * Deterministic decision pass, target selection, morale/flee, TimeEvent
 * standpoint schedules, and co-op P2 ownership arbitration.
 */
#include "game/ai.h"
#include <string.h>

const char *arc_ai_strerror(int code)
{
    switch (code) {
    case ARC_AI_OK:      return "OK";
    case ARC_AI_EINVAL:  return "invalid argument";
    case ARC_AI_ERANGE:  return "out of range";
    case ARC_AI_EFULL:   return "capacity full";
    case ARC_AI_ECAP:    return "follower cap reached";
    case ARC_AI_EDENIED: return "permission denied / P2 owned";
    case ARC_AI_ENOPATH: return "no valid path";
    case ARC_AI_EHALT:   return "script halted on unknown opcode";
    default:             return "unknown error";
    }
}

arc_ai_cfg arc_ai_cfg_default(void)
{
    arc_ai_cfg c;
    memset(&c, 0, sizeof(c));
    c.follow_dist_tiles = ARC_AI_FOLLOW_DIST_TILES;
    c.flee_hp_pct = ARC_AI_FLEE_HP_PCT_DEFAULT;
    c.hostile_reaction_thresh = ARC_AI_HOSTILE_REACTION_THRESH;
    c.auto_attack = 1;
    c.auto_switch = 1;
    c.follower_skills_enabled = 1;
    c.dist_weight = 100;
    c.hp_weight = 0;
    c.max_target_range = 20;
    c.max_followers = NULL;
    return c;
}

void arc_ai_critter_init(arc_ai_critter *c, uint32_t id, int x, int y)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->id = id;
    c->x = x;
    c->y = y;
    c->attack_range = 1;
    c->cmd = ARC_AI_CMD_FOLLOW;
}

void arc_ai_state_init(arc_ai_state *s, const arc_ai_cfg *cfg, arc_coop_state *coop)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->cfg = cfg ? *cfg : arc_ai_cfg_default();
    s->coop = coop;
}

int arc_ai_register_critter(arc_ai_state *s, arc_ai_critter *c)
{
    if (!s || !c || s->critter_count >= ARC_AI_MAX_CRITTERS) return ARC_AI_EFULL;
    s->critters[s->critter_count++] = c;
    return ARC_AI_OK;
}

arc_ai_critter *arc_ai_find_critter(arc_ai_state *s, uint32_t id)
{
    if (!s || id == 0) return NULL;
    for (int i = 0; i < s->critter_count; i++) {
        if (s->critters[i] && s->critters[i]->id == id) return s->critters[i];
    }
    return NULL;
}

/* Follower cap resolver (§3.2, AI-FOLLOWCAP, default: charisma / 4). */
int arc_ai_max_followers(const arc_ai_critter *leader, const arc_ai_cfg *cfg)
{
    if (!leader) return 0;
    if (cfg && cfg->max_followers) return cfg->max_followers(leader);
    return (leader->charisma > 0) ? (leader->charisma / 4) : 0;
}

int arc_ai_has_max_followers(const arc_ai_critter *leader, const arc_ai_cfg *cfg)
{
    if (!leader) return 1;
    int cap = arc_ai_max_followers(leader, cfg);
    return ((int)leader->follower_count >= cap) ? 1 : 0;
}

int arc_ai_critter_follow(arc_ai_critter *leader, arc_ai_critter *follower, const arc_ai_cfg *cfg)
{
    if (!leader || !follower) return ARC_AI_EINVAL;
    if (follower->leader_id == leader->id) return ARC_AI_OK;
    if (arc_ai_has_max_followers(leader, cfg)) return ARC_AI_ECAP;
    follower->leader_id = leader->id;
    follower->cmd = ARC_AI_CMD_FOLLOW;
    follower->waiting_for_leader = 0;
    leader->follower_count++;
    return ARC_AI_OK;
}

int arc_ai_critter_disband(arc_ai_critter *leader, arc_ai_critter *follower)
{
    if (!leader || !follower) return ARC_AI_EINVAL;
    if (follower->leader_id == leader->id) {
        follower->leader_id = 0;
        if (leader->follower_count > 0) leader->follower_count--;
    }
    return ARC_AI_OK;
}

int arc_ai_set_command(arc_ai_critter *follower, arc_ai_cmd cmd)
{
    if (!follower) return ARC_AI_EINVAL;
    follower->cmd = cmd;
    if (cmd == ARC_AI_CMD_WAIT_HERE) {
        follower->waiting_for_leader = 1;
    } else {
        follower->waiting_for_leader = 0;
    }
    return ARC_AI_OK;
}

/* Helper functions for geometry and visibility */
static inline int chebyshev(int x1, int y1, int x2, int y2)
{
    int dx = (x1 > x2) ? (x1 - x2) : (x2 - x1);
    int dy = (y1 > y2) ? (y1 - y2) : (y2 - y1);
    return (dx > dy) ? dx : dy;
}

static int ai_walkable(const arc_coop_world *w, int x, int y)
{
    if (!w) return 1;
    if (x < 0 || y < 0 || x >= w->map_w || y >= w->map_h) return 0;
    return w->walkable ? w->walkable(w->ctx, x, y) : 1;
}

static int ai_step_walkable(const arc_coop_world *w, int x, int y, int dx, int dy)
{
    if (!ai_walkable(w, x + dx, y + dy)) return 0;
    return !(dx && dy) || (ai_walkable(w, x + dx, y) && ai_walkable(w, x, y + dy));
}

static int check_visible(const arc_coop_world *w,
                         int (*can_see)(void *ctx, int ox, int oy, int tx, int ty),
                         void *can_see_ctx,
                         int ox, int oy, int tx, int ty)
{
    if (can_see) return can_see(can_see_ctx, ox, oy, tx, ty);
    if (w && w->visible) return w->visible(w->ctx, ox, oy, tx, ty);
    return 1;
}

/* Hostility check (§8, T-AI-5). Safe default: absent reaction/faction => NOT hostile.
 * Same non-zero faction => NEVER hostile. will_kos override takes precedence. */
int arc_ai_is_hostile(const arc_ai_critter *observer,
                      const arc_ai_critter *target,
                      const arc_ai_cfg *cfg,
                      const arc_ai_hostility_hook *hook)
{
    if (!observer || !target) return 0;
    if (observer->id == target->id) return 0;

    /* Same non-zero faction => never hostile! */
    if (observer->faction != 0 && observer->faction == target->faction) return 0;

    /* will_kos mock/script host override */
    if (hook && hook->will_kos) {
        if (hook->will_kos(hook->ctx, observer, target) == 1) return 1;
    }

    /* Known reaction check vs threshold */
    if (target->reaction_known) {
        int thresh = cfg ? cfg->hostile_reaction_thresh : ARC_AI_HOSTILE_REACTION_THRESH;
        if (target->reaction < thresh) return 1;
    }

    /* Safe default: not hostile (never guess an enemy!) */
    return 0;
}

/* Target selection (§4, T-AI-4). Deterministic integer scored scan with ascending
 * object_id tie-break. Excludes dead, self, out-of-LOS, non-hostile, out-of-range. */
uint32_t arc_ai_pick_target(const arc_ai_critter *chooser,
                            const arc_ai_critter * const candidates[],
                            int num_candidates,
                            const arc_ai_cfg *cfg,
                            const arc_coop_world *world,
                            const arc_ai_hostility_hook *hook,
                            int (*can_see)(void *ctx, int ox, int oy, int tx, int ty),
                            void *can_see_ctx)
{
    if (!chooser || !candidates || num_candidates <= 0) return 0;

    int max_range = (cfg && cfg->max_target_range > 0) ? cfg->max_target_range : 20;
    int dist_w = cfg ? cfg->dist_weight : 100;
    int hp_w = cfg ? cfg->hp_weight : 0;

    uint32_t best_id = 0;
    int64_t best_score = 0;

    for (int i = 0; i < num_candidates; i++) {
        const arc_ai_critter *cand = candidates[i];
        if (!cand) continue;
        if (cand->id == chooser->id) continue;
        if (cand->is_dead) continue;
        if (cand->is_surrendered) continue;
        if (cand->is_invisible) continue;
        if (!check_visible(world, can_see, can_see_ctx, chooser->x, chooser->y, cand->x, cand->y)) continue;
        if (!arc_ai_is_hostile(chooser, cand, cfg, hook)) continue;

        int dist = chebyshev(chooser->x, chooser->y, cand->x, cand->y);
        if (dist > max_range) continue;

        int64_t score = (int64_t)dist * dist_w + (int64_t)cand->hp * hp_w;
        if (best_id == 0 || score < best_score || (score == best_score && cand->id < best_id)) {
            best_id = cand->id;
            best_score = score;
        }
    }

    return best_id;
}

/* Decision evaluation (§5, §6, §16 T-AI-6).
 * Evaluates in exact order:
 *   1. surrendered -> ARC_AI_DECISION_SURRENDERED
 *   2. morale / flee -> ARC_AI_DECISION_FLEE (paths away from threat)
 *   3. target / attack -> ARC_AI_DECISION_ATTACK (or moves toward target unless STAND_ATTACK)
 *   4. move / follow / schedule -> ARC_AI_DECISION_MOVE or IDLE (zero path work once parked).
 */
arc_ai_decision_result arc_ai_decide(arc_ai_critter *c,
                                     const arc_ai_critter * const candidates[],
                                     int num_candidates,
                                     const arc_coop_world *world,
                                     const arc_ai_cfg *cfg,
                                     const arc_ai_hostility_hook *hook,
                                     int (*can_see)(void *ctx, int ox, int oy, int tx, int ty),
                                     void *can_see_ctx)
{
    arc_ai_decision_result res;
    memset(&res, 0, sizeof(res));
    if (!c) {
        res.status = ARC_AI_EINVAL;
        return res;
    }
    res.next_x = c->x;
    res.next_y = c->y;
    res.status = ARC_AI_OK;

    /* Co-op slot ownership check: while P2 owns slot, AI is suspended */
    if (c->p2_controlled) {
        res.decision = ARC_AI_DECISION_P2_OWNED;
        res.status = ARC_AI_EDENIED;
        return res;
    }

    /* 1. Surrendered check */
    if (c->is_surrendered) {
        res.decision = ARC_AI_DECISION_SURRENDERED;
        return res;
    }

    /* 2. Morale / flee check (hp * 100 < max_hp * flee_hp_pct) */
    int flee_thresh = cfg ? cfg->flee_hp_pct : ARC_AI_FLEE_HP_PCT_DEFAULT;
    if (!c->is_exempt_flee && c->max_hp > 0 &&
        ((int64_t)c->hp * 100 < (int64_t)c->max_hp * flee_thresh)) {
        c->is_fleeing = 1;
        res.decision = ARC_AI_DECISION_FLEE;

        /* Find threat to flee from */
        const arc_ai_critter *threat = NULL;
        if (c->target_id != 0 && candidates) {
            for (int i = 0; i < num_candidates; i++) {
                if (candidates[i] && candidates[i]->id == c->target_id && !candidates[i]->is_dead) {
                    threat = candidates[i];
                    break;
                }
            }
        }
        if (!threat && candidates) {
            int min_d = 999999;
            for (int i = 0; i < num_candidates; i++) {
                if (candidates[i] && !candidates[i]->is_dead &&
                    arc_ai_is_hostile(c, candidates[i], cfg, hook)) {
                    int d = chebyshev(c->x, c->y, candidates[i]->x, candidates[i]->y);
                    if (d < min_d) { min_d = d; threat = candidates[i]; }
                }
            }
        }

        if (threat) {
            static const signed char DIR[8][2] = {
                { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 },
                { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 }
            };
            int best_d = chebyshev(c->x, c->y, threat->x, threat->y);
            int best_nx = c->x, best_ny = c->y;
            int found_step = 0;

            for (int i = 0; i < 8; i++) {
                int dx = DIR[i][0], dy = DIR[i][1];
                if (!ai_step_walkable(world, c->x, c->y, dx, dy)) continue;
                int nx = c->x + dx, ny = c->y + dy;
                int d = chebyshev(nx, ny, threat->x, threat->y);
                if (d > best_d) {
                    best_d = d;
                    best_nx = nx;
                    best_ny = ny;
                    found_step = 1;
                }
            }
            if (found_step) {
                c->path_queries++;
                c->x = best_nx;
                c->y = best_ny;
                res.next_x = best_nx;
                res.next_y = best_ny;
            }
        }
        return res;
    }
    c->is_fleeing = 0;

    /* 3. Target / Attack check */
    if (c->combat || c->cmd == ARC_AI_CMD_ATTACK) {
        const arc_ai_critter *tgt = NULL;
        if (c->target_id != 0 && candidates) {
            for (int i = 0; i < num_candidates; i++) {
                if (candidates[i] && candidates[i]->id == c->target_id) {
                    tgt = candidates[i];
                    break;
                }
            }
            if (tgt && (tgt->is_dead || tgt->is_surrendered || tgt->is_invisible ||
                        !arc_ai_is_hostile(c, tgt, cfg, hook) ||
                        !check_visible(world, can_see, can_see_ctx, c->x, c->y, tgt->x, tgt->y))) {
                tgt = NULL;
                c->target_id = 0;
            }
        }

        if (!tgt && (cfg ? cfg->auto_switch : 1)) {
            uint32_t nid = arc_ai_pick_target(c, candidates, num_candidates, cfg, world, hook, can_see, can_see_ctx);
            if (nid != 0 && candidates) {
                for (int i = 0; i < num_candidates; i++) {
                    if (candidates[i] && candidates[i]->id == nid) {
                        tgt = candidates[i];
                        c->target_id = nid;
                        break;
                    }
                }
            }
        }

        if (tgt) {
            int d = chebyshev(c->x, c->y, tgt->x, tgt->y);
            int range = (c->attack_range > 0) ? c->attack_range : 1;
            if (d <= range) {
                res.decision = ARC_AI_DECISION_ATTACK;
                res.target_id = tgt->id;
                return res;
            } else if (c->cmd == ARC_AI_CMD_STAND_ATTACK) {
                /* Target out of reach and STAND_ATTACK holds tile -> fall through to IDLE */
            } else {
                int ox = c->x, oy = c->y;
                int step_ok = 0;
                if (world) {
                    step_ok = arc_coop_plan_step(world, c->x, c->y, tgt->x, tgt->y, &ox, &oy);
                    c->path_queries++;
                }
                if (step_ok) {
                    c->x = ox; c->y = oy;
                    res.decision = ARC_AI_DECISION_ATTACK;
                    res.target_id = tgt->id;
                    res.next_x = ox; res.next_y = oy;
                    return res;
                } else {
                    res.decision = ARC_AI_DECISION_ATTACK;
                    res.target_id = tgt->id;
                    res.status = ARC_AI_ENOPATH;
                    return res;
                }
            }
        }
    }

    /* 4. Move / Follow / Schedule */
    if (c->waiting_for_leader || c->cmd == ARC_AI_CMD_WAIT_HERE) {
        res.decision = ARC_AI_DECISION_IDLE;
        return res;
    }

    if (c->cmd == ARC_AI_CMD_STAND_ATTACK) {
        res.decision = ARC_AI_DECISION_IDLE;
        return res;
    }

    if (c->leader_id != 0 && candidates) {
        const arc_ai_critter *leader = NULL;
        for (int i = 0; i < num_candidates; i++) {
            if (candidates[i] && candidates[i]->id == c->leader_id) {
                leader = candidates[i];
                break;
            }
        }
        if (leader) {
            int d = chebyshev(c->x, c->y, leader->x, leader->y);
            int follow_dist = cfg ? cfg->follow_dist_tiles : ARC_AI_FOLLOW_DIST_TILES;
            if (d <= follow_dist) {
                res.decision = ARC_AI_DECISION_IDLE;
                return res;
            } else {
                int ox = c->x, oy = c->y;
                int step_ok = 0;
                if (world) {
                    step_ok = arc_coop_plan_step(world, c->x, c->y, leader->x, leader->y, &ox, &oy);
                    c->path_queries++;
                }
                if (step_ok) {
                    c->x = ox; c->y = oy;
                    res.decision = ARC_AI_DECISION_MOVE;
                    res.next_x = ox; res.next_y = oy;
                    return res;
                } else {
                    res.decision = ARC_AI_DECISION_MOVE;
                    res.status = ARC_AI_ENOPATH;
                    return res;
                }
            }
        }
    }

    if (c->standpoint.active != ARC_AI_STANDPOINT_NONE) {
        int tx = (c->standpoint.active == ARC_AI_STANDPOINT_NIGHT) ? c->standpoint.night_x : c->standpoint.day_x;
        int ty = (c->standpoint.active == ARC_AI_STANDPOINT_NIGHT) ? c->standpoint.night_y : c->standpoint.day_y;
        if (c->x == tx && c->y == ty) {
            c->is_parked = 1;
            res.decision = ARC_AI_DECISION_IDLE;
            return res;
        } else {
            c->is_parked = 0;
            int ox = c->x, oy = c->y;
            int step_ok = 0;
            if (world) {
                step_ok = arc_coop_plan_step(world, c->x, c->y, tx, ty, &ox, &oy);
                c->path_queries++;
            }
            if (step_ok) {
                c->x = ox; c->y = oy;
                if (c->x == tx && c->y == ty) c->is_parked = 1;
                res.decision = ARC_AI_DECISION_MOVE;
                res.next_x = ox; res.next_y = oy;
                return res;
            } else {
                res.decision = ARC_AI_DECISION_MOVE;
                res.status = ARC_AI_ENOPATH;
                return res;
            }
        }
    }

    res.decision = ARC_AI_DECISION_IDLE;
    return res;
}

int arc_ai_step_script(arc_ai_critter *c, int sap, int32_t triggerer, int32_t attachee)
{
    if (!c) return ARC_AI_EINVAL;
    if (!c->vm) return ARC_AI_OK;
    arc_vm_result res = arc_vm_fire(c->vm, sap, triggerer, attachee);
    if (res.halted) {
        c->script_halts++;
        return ARC_AI_EHALT;
    }
    return ARC_AI_OK;
}

int arc_ai_release_p2_slot(arc_ai_state *ai, uint32_t companion_id, int explicit_wait)
{
    if (!ai) return ARC_AI_EINVAL;
    arc_ai_critter *c = arc_ai_find_critter(ai, companion_id);
    if (!c) return ARC_AI_EINVAL;

    c->p2_controlled = 0;
    if (explicit_wait) {
        c->cmd = ARC_AI_CMD_WAIT_HERE;
        c->waiting_for_leader = 1;
        if (ai->coop) arc_coop_wait_here(ai->coop);
    } else {
        c->cmd = ARC_AI_CMD_FOLLOW;
        c->waiting_for_leader = 0;
        if (ai->coop) arc_coop_leave(ai->coop);
    }
    return ARC_AI_OK;
}

int arc_ai_schedule_standpoint(arc_timeevent_queue *q,
                               const arc_gametime *gt,
                               uint32_t day,
                               uint32_t hour,
                               uint32_t critter_id,
                               uint32_t standpoint,
                               uint32_t *out_handle)
{
    if (!q || !gt || critter_id == 0) return ARC_AI_EINVAL;
    uint64_t fire_key = arc_gametime_calendar_to_ms(gt, day, hour, 0, 0);
    arc_ai_schedule_payload payload;
    memset(&payload, 0, sizeof(payload));
    payload.critter_id = critter_id;
    payload.standpoint = standpoint;
    payload.hour = hour;

    int rc = arc_timeevent_enqueue(q, fire_key, ARC_TIMEEVENT_KIND_AI_SCHEDULE,
                                   critter_id, &payload, (uint32_t)sizeof(payload),
                                   out_handle);
    return (rc == ARC_TIMEEVENT_OK) ? ARC_AI_OK : ARC_AI_EFULL;
}

int arc_ai_apply_schedule_event(arc_ai_critter *c, const arc_timeevent *ev)
{
    if (!c || !ev) return ARC_AI_EINVAL;
    if (ev->kind != ARC_TIMEEVENT_KIND_AI_SCHEDULE) return ARC_AI_EINVAL;
    if (ev->payload_len < sizeof(arc_ai_schedule_payload)) return ARC_AI_EINVAL;
    const arc_ai_schedule_payload *p = (const arc_ai_schedule_payload *)(const void *)ev->payload;
    if (p->critter_id != c->id) return ARC_AI_EINVAL;

    c->standpoint.active = (int)p->standpoint;
    c->is_parked = 0;
    return ARC_AI_OK;
}

static void fnv(uint64_t *h, int64_t v)
{
    for (int i = 0; i < 8; i++) {
        *h ^= (uint64_t)(v & 0xff);
        *h *= 1099511628211ULL;
        v = (int64_t)((uint64_t)v >> 8);
    }
}

uint64_t arc_ai_critter_hash(const arc_ai_critter *c)
{
    if (!c) return 0;
    uint64_t h = 1469598103934665603ULL;
    fnv(&h, (int64_t)c->id);
    fnv(&h, (int64_t)c->x);
    fnv(&h, (int64_t)c->y);
    fnv(&h, (int64_t)c->hp);
    fnv(&h, (int64_t)c->max_hp);
    fnv(&h, (int64_t)c->fatigue);
    fnv(&h, (int64_t)c->max_fatigue);
    fnv(&h, (int64_t)c->charisma);
    fnv(&h, (int64_t)c->faction);
    fnv(&h, (int64_t)c->reaction_known);
    fnv(&h, (int64_t)c->reaction);
    fnv(&h, (int64_t)c->is_pc);
    fnv(&h, (int64_t)c->is_dead);
    fnv(&h, (int64_t)c->is_surrendered);
    fnv(&h, (int64_t)c->is_invisible);
    fnv(&h, (int64_t)c->is_exempt_flee);
    fnv(&h, (int64_t)c->is_fleeing);
    fnv(&h, (int64_t)c->leader_id);
    fnv(&h, (int64_t)c->follower_count);
    fnv(&h, (int64_t)c->cmd);
    fnv(&h, (int64_t)c->waiting_for_leader);
    fnv(&h, (int64_t)c->combat);
    fnv(&h, (int64_t)c->target_id);
    fnv(&h, (int64_t)c->p2_controlled);
    fnv(&h, (int64_t)c->standpoint.active);
    fnv(&h, (int64_t)c->is_parked);
    fnv(&h, (int64_t)c->path_queries);
    fnv(&h, (int64_t)c->script_halts);
    return h;
}
