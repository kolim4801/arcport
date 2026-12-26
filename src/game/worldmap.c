/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-18 world-map travel core (B-087). See worldmap.h for the contract and the
 * spike citations (docs/spec/worldmap.md §1–§7, §10 S18a–S18i → B-077). Pure,
 * integer-only, no heap, no abort. */
#include "game/worldmap.h"

#include <limits.h>
#include <string.h>

/* ---- checked 64-bit arithmetic (§3/§11) --------------------------------- */
/* Reject rather than overflow. All travel/weight sums go through these so a
 * malformed route or table cannot wrap into a plausible-but-wrong total. */
static int mul_ok(int64_t a, int64_t b, int64_t *out)
{
    if (a == 0 || b == 0) { *out = 0; return 1; }
    if (a > 0) {
        if (b > 0) { if (a > INT64_MAX / b) return 0; }
        else       { if (b < INT64_MIN / a) return 0; }
    } else {
        if (b > 0) { if (a < INT64_MIN / b) return 0; }
        else       { if (a < INT64_MAX / b) return 0; }
    }
    *out = a * b;
    return 1;
}
static int add_ok(int64_t a, int64_t b, int64_t *out)
{
    if (b > 0 && a > INT64_MAX - b) return 0;
    if (b < 0 && a < INT64_MIN - b) return 0;
    *out = a + b;
    return 1;
}

const char *arc_wm_strerror(int code)
{
    switch (code) {
    case ARC_WM_OK:           return "ok";
    case ARC_WM_EINVAL:       return "invalid argument";
    case ARC_WM_ERANGE:       return "out of range / overflow";
    case ARC_WM_ENOTFOUND:    return "unknown area/target";
    case ARC_WM_EBLOCKED:     return "blocked by policy";
    case ARC_WM_ESTATE:       return "illegal in current state";
    case ARC_WM_EUNSUPPORTED: return "unresolved schema (unsupported)";
    default:                  return "unknown error";
    }
}

/* ============================ 1. Graph / discovery ====================== */

arc_wm_status arc_wm_graph_init(arc_wm_graph *g, const arc_wm_area *areas,
                                int32_t narea, uint8_t *known_bitset)
{
    int32_t i, k;

    if (!g) return ARC_WM_EINVAL;
    if (narea < 0 || narea > ARC_WM_MAX_AREAS) return ARC_WM_ERANGE;
    if (narea > 0 && (!areas || !known_bitset)) return ARC_WM_EINVAL;

    /* Ids must be defined (never the sentinel) and pairwise distinct; map
     * sub-lists must have a non-negative count and a buffer when non-empty. */
    for (i = 0; i < narea; i++) {
        if (areas[i].id == ARC_WM_NO_AREA) return ARC_WM_ERANGE;
        if (areas[i].nmaps < 0) return ARC_WM_ERANGE;
        if (areas[i].nmaps > 0 && !areas[i].maps) return ARC_WM_EINVAL;
        for (k = 0; k < i; k++)
            if (areas[k].id == areas[i].id) return ARC_WM_ERANGE;
    }

    g->areas    = areas;
    g->narea    = narea;
    g->known    = known_bitset;
    g->cur_area = ARC_WM_NO_AREA;
    g->cur_map  = ARC_WM_NO_MAP;
    for (i = 0; i < (narea + 7) / 8; i++) g->known[i] = 0;
    return ARC_WM_OK;
}

int32_t arc_wm_area_index(const arc_wm_graph *g, int32_t area_id)
{
    int32_t i;
    if (!g || area_id == ARC_WM_NO_AREA) return -1;
    for (i = 0; i < g->narea; i++)
        if (g->areas[i].id == area_id) return i;
    return -1;
}

arc_wm_status arc_wm_mark_known(arc_wm_graph *g, int32_t area_id)
{
    int32_t idx;
    if (!g) return ARC_WM_EINVAL;
    idx = arc_wm_area_index(g, area_id);
    if (idx < 0) return ARC_WM_ENOTFOUND;
    /* Idempotent (T-WM-1): OR-ing a set bit is a no-op. */
    g->known[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    return ARC_WM_OK;
}

int arc_wm_is_known(const arc_wm_graph *g, int32_t area_id)
{
    int32_t idx = arc_wm_area_index(g, area_id);
    if (idx < 0) return 0;
    return (g->known[idx >> 3] >> (idx & 7)) & 1;
}

arc_wm_status arc_wm_can_select(const arc_wm_graph *g, int32_t area_id,
                                arc_wm_select_policy policy)
{
    if (!g) return ARC_WM_EINVAL;
    if (policy != ARC_WM_SELECT_ANY && policy != ARC_WM_SELECT_KNOWN_ONLY)
        return ARC_WM_EINVAL;
    if (arc_wm_area_index(g, area_id) < 0) return ARC_WM_ENOTFOUND;
    /* ANY: do not reject unknown targets (spec §1 — not incompatible until
     * S18a/S18b). KNOWN_ONLY is the provisional fixture restriction (S18b). */
    if (policy == ARC_WM_SELECT_KNOWN_ONLY && !arc_wm_is_known(g, area_id))
        return ARC_WM_EBLOCKED;
    return ARC_WM_OK;
}

/* ============================ 3. Travel / time ========================== */

static void emit(const arc_wm_journey *j, arc_wm_trace_tag tag,
                 int64_t a, int64_t b)
{
    if (j->cfg.trace.emit) j->cfg.trace.emit(j->cfg.trace.ud, tag, a, b);
}

arc_wm_status arc_wm_journey_start(arc_wm_journey *j, const arc_wm_journey_cfg *cfg)
{
    int64_t total = 0, prev;
    int32_t i;

    if (!j || !cfg) return ARC_WM_EINVAL;
    if (!cfg->rng.draw) return ARC_WM_EINVAL;
    if (cfg->rate_den < 1 || cfg->rate_num < 0) return ARC_WM_ERANGE;
    if (cfg->trigger_bound < 1) return ARC_WM_ERANGE;
    if (cfg->nseg   < 0 || cfg->nseg   > ARC_WM_MAX_SEGMENTS) return ARC_WM_ERANGE;
    if (cfg->ncheck < 0 || cfg->ncheck > ARC_WM_MAX_CHECKS)   return ARC_WM_ERANGE;
    if (cfg->nevent < 0 || cfg->nevent > ARC_WM_MAX_EVENTS)   return ARC_WM_ERANGE;
    if (cfg->nseg   > 0 && !cfg->segments) return ARC_WM_EINVAL;
    if (cfg->ncheck > 0 && !cfg->checks)   return ARC_WM_EINVAL;
    if (cfg->nevent > 0 && !cfg->events)   return ARC_WM_EINVAL;

    /* Σ segments with overflow + non-negativity checks (§11). */
    for (i = 0; i < cfg->nseg; i++) {
        if (cfg->segments[i] < 0) return ARC_WM_ERANGE;
        if (!add_ok(total, cfg->segments[i], &total)) return ARC_WM_ERANGE;
    }

    /* Check boundaries: strictly ascending, within (0, total]. */
    prev = 0;
    for (i = 0; i < cfg->ncheck; i++) {
        if (cfg->checks[i] <= prev || cfg->checks[i] > total) return ARC_WM_ERANGE;
        prev = cfg->checks[i];
    }
    /* TimeEvents: non-decreasing, non-negative minutes (same-time order is the
     * fixture's, §4.1/T-WM-6; we keep the injected order stable). */
    prev = -1;
    for (i = 0; i < cfg->nevent; i++) {
        if (cfg->events[i] < 0 || cfg->events[i] < prev) return ARC_WM_ERANGE;
        prev = cfg->events[i];
    }

    j->cfg          = *cfg;
    j->total        = total;
    j->pos          = 0;
    j->minutes      = 0;
    j->rem          = 0;
    j->next_check   = 0;
    j->next_event   = 0;
    j->state        = ARC_WM_TRAVELLING;
    j->enc_selected = ARC_WM_NO_MAP;
    return ARC_WM_OK;
}

/* Charge time for travelling `len` distance units (§3):
 *   acc = rem + len*num;  charge = floor(acc/den);  rem = acc mod den.
 * Because charge is a floor of the running product, splitting a journey cannot
 * change the total cost (T-WM-2b). Returns 0 on checked-overflow. */
static int charge_time(arc_wm_journey *j, int64_t len)
{
    int64_t prod, acc, mins, new_mins;
    if (len <= 0) return 1;
    if (!mul_ok(len, j->cfg.rate_num, &prod)) return 0;
    if (!add_ok(j->rem, prod, &acc)) return 0;
    mins = acc / j->cfg.rate_den;        /* acc >= 0, den >= 1 => floor         */
    if (!add_ok(j->minutes, mins, &new_mins)) return 0;
    j->rem = acc - mins * j->cfg.rate_den; /* 0 <= rem < den                    */
    j->minutes = new_mins;
    return 1;
}

/* Fire every TimeEvent with at_minute <= current charged minutes, in order,
 * before continuing (§3/T-WM-6). Pure trace emission here; the real SA-12
 * TimeEvent dispatch is the caller's, invoked in this same stable order. */
static void drain_events(arc_wm_journey *j)
{
    while (j->next_event < j->cfg.nevent &&
           j->cfg.events[j->next_event] <= j->minutes) {
        emit(j, ARC_WM_TR_EVENT, j->cfg.events[j->next_event], j->next_event);
        j->next_event++;
    }
}

/* Run the encounter pipeline at the boundary the party has just reached (§4).
 * Returns ARC_WM_OK with *triggered set, or ARC_WM_EUNSUPPORTED (no RNG/mutation)
 * if the table source is unresolved, or ARC_WM_ERANGE/EINVAL on invalid table/draws. */
static arc_wm_status encounter_check(arc_wm_journey *j, int64_t boundary,
                                     int *triggered)
{
    const arc_wm_enc_source *src = &j->cfg.enc;
    arc_wm_enc_table tbl;
    uint32_t tdraw, pick;
    int64_t total_w = 0, cum;
    int32_t i;

    *triggered = 0;

    /* Support is resolved BEFORE the pipeline (§4): no resolve hook => the
     * subsystem is unsupported; encounters are simply not rolled (no draw). */
    if (!src->resolve) return ARC_WM_EUNSUPPORTED;

    /* 1 (resolve). Resolve the table for this boundary's context (supplying the
     * trigger threshold and candidates). An unresolved schema aborts the whole
     * roll before any draw (§4). */
    tbl.threshold = 0; tbl.cands = NULL; tbl.ncand = 0;
    {
        arc_wm_status rs = src->resolve(src->ud, &src->ctx, &tbl);
        if (rs == ARC_WM_EUNSUPPORTED) return ARC_WM_EUNSUPPORTED;
        if (rs != ARC_WM_OK) return rs;
    }

    /* Validate the entire resolved table before drawing RNG (§4, T-WM-11). */
    if (tbl.ncand < 0 || tbl.ncand > ARC_WM_MAX_CANDIDATES) return ARC_WM_ERANGE;
    if (tbl.ncand > 0 && !tbl.cands) return ARC_WM_EINVAL;
    if (tbl.threshold < 0 || tbl.threshold > j->cfg.trigger_bound)
        return ARC_WM_ERANGE;

    for (i = 0; i < tbl.ncand; i++) {
        if (tbl.cands[i].id == ARC_WM_NO_MAP) return ARC_WM_ERANGE;
        if (tbl.cands[i].weight < 0) return ARC_WM_ERANGE;
        if (!tbl.cands[i].eligible || tbl.cands[i].weight == 0) continue;
        if (!add_ok(total_w, tbl.cands[i].weight, &total_w)) return ARC_WM_ERANGE;
    }
    if (total_w > (int64_t)UINT32_MAX) return ARC_WM_ERANGE; /* bound fits draw  */

    /* 2 (trigger draw). Uniform in [0, trigger_bound); triggered iff draw < threshold. */
    tdraw = j->cfg.rng.draw(j->cfg.rng.ctx, (uint32_t)j->cfg.trigger_bound);
    if (tdraw >= (uint32_t)j->cfg.trigger_bound) return ARC_WM_ERANGE;

    emit(j, ARC_WM_TR_CHECK, boundary, (int64_t)tdraw);
    if ((int64_t)tdraw >= tbl.threshold) return ARC_WM_OK;  /* miss, resume      */

    /* 3 (selection). */
    *triggered = 1;
    j->enc_selected = ARC_WM_NO_MAP;
    if (total_w <= 0) {
        /* Empty / all-zero eligible set: select nothing, consume NO pick draw. */
        emit(j, ARC_WM_TR_NOPICK, boundary, 0);
        return ARC_WM_OK;
    }

    /* Pick draw: uniform in [0, total_w); select first cumulative weight > pick. */
    pick = j->cfg.rng.draw(j->cfg.rng.ctx, (uint32_t)total_w);
    if (pick >= (uint32_t)total_w) return ARC_WM_ERANGE;

    cum = 0;
    for (i = 0; i < tbl.ncand; i++) {
        if (!tbl.cands[i].eligible || tbl.cands[i].weight == 0) continue;
        cum += tbl.cands[i].weight;
        if (cum > (int64_t)pick) { j->enc_selected = tbl.cands[i].id; break; }
    }
    emit(j, ARC_WM_TR_TRIGGER, (int64_t)pick, j->enc_selected);
    return ARC_WM_OK;
}

arc_wm_status arc_wm_travel_advance(arc_wm_journey *j, int64_t dist,
                                    arc_wm_advance_result *out)
{
    arc_wm_journey orig;
    int64_t target;

    if (!j || !out) return ARC_WM_EINVAL;
    if (j->state != ARC_WM_TRAVELLING) return ARC_WM_ESTATE;
    if (dist < 0) return ARC_WM_EINVAL;
    if (!j->cfg.rng.draw) return ARC_WM_EINVAL;

    /* A journey with checks requires a supported encounter table source. */
    if (j->cfg.ncheck > 0 && !j->cfg.enc.resolve) return ARC_WM_EUNSUPPORTED;

    orig = *j;

    /* Clamp to the remaining route (never past total). */
    if (dist > j->total - j->pos) dist = j->total - j->pos;
    target = j->pos + dist;

    while (j->pos < target) {
        /* Next landmark = the nearest unprocessed check within [pos, target],
         * else `target` (end of this advance). */
        int64_t stop = target;
        int has_check = 0;
        if (j->next_check < j->cfg.ncheck &&
            j->cfg.checks[j->next_check] <= target) {
            stop = j->cfg.checks[j->next_check];
            has_check = 1;
        }

        /* Travel to the landmark, charging time; fire events before any check. */
        if (!charge_time(j, stop - j->pos)) {
            *j = orig;
            return ARC_WM_ERANGE;
        }
        j->pos = stop;
        drain_events(j);

        if (has_check) {
            int triggered = 0;
            arc_wm_status rs = encounter_check(j, j->cfg.checks[j->next_check],
                                               &triggered);
            if (rs != ARC_WM_OK) {
                *j = orig;
                return rs;
            }
            j->next_check++;
            if (triggered) {
                j->state = ARC_WM_ENCOUNTER;   /* suspend; remaining dist unspent */
                *out = ARC_WM_ADV_ENCOUNTER;
                return ARC_WM_OK;
            }
        }
    }

    if (j->pos >= j->total) {
        j->state = ARC_WM_ARRIVED;
        emit(j, ARC_WM_TR_ARRIVE, j->minutes, j->total);
        *out = ARC_WM_ADV_ARRIVED;
    } else {
        *out = ARC_WM_ADV_PROGRESS;
    }
    return ARC_WM_OK;
}

arc_wm_status arc_wm_travel_resume(arc_wm_journey *j)
{
    if (!j) return ARC_WM_EINVAL;
    if (j->state != ARC_WM_ENCOUNTER) return ARC_WM_ESTATE;
    j->state = ARC_WM_TRAVELLING;
    return ARC_WM_OK;
}

arc_wm_status arc_wm_travel_cancel(arc_wm_journey *j)
{
    if (!j) return ARC_WM_EINVAL;
    if (j->state != ARC_WM_TRAVELLING && j->state != ARC_WM_ENCOUNTER &&
        j->state != ARC_WM_SELECTING)
        return ARC_WM_ESTATE;
    j->rem   = 0;           /* carried remainder discarded on cancel (§3)       */
    j->state = ARC_WM_CANCELLED;
    return ARC_WM_OK;
}

/* ============================ 5. Teleport policy ======================== */

arc_wm_status arc_wm_teleport_check(const arc_wm_teleport_policy *pol,
                                    int32_t src_map, int32_t dst_map,
                                    arc_wm_tp_cause cause)
{
    int32_t i;
    (void)src_map; (void)cause;   /* source/cause keying UNVERIFIED → S18h       */

    if (!pol) return ARC_WM_EINVAL;
    if (pol->ndeny < 0 || pol->ndeny > ARC_WM_MAX_DENYSET) return ARC_WM_ERANGE;
    if (pol->ndeny > 0 && !pol->deny_dst) return ARC_WM_EINVAL;

    /* Unresolved real schema => unsupported before any mutation; must NOT be
     * treated as an empty deny-set (§5). */
    if (!pol->resolved) return ARC_WM_EUNSUPPORTED;

    /* Synthetic policy: destination-map deny-set (§5). */
    for (i = 0; i < pol->ndeny; i++)
        if (pol->deny_dst[i] == dst_map) return ARC_WM_EBLOCKED;
    return ARC_WM_OK;
}

/* ============================ 6. Staged area transition ================= */

/* Translate a negative SA-10 / arcfmt status into an arc_wm_status.
 * Matches ARC_FMT_EINVAL (-1) and ARC_FMT_ENOENT (-10) without linking arcfmt;
 * all other negative parse/codec errors map to ARC_WM_ERANGE. */
static arc_wm_status fmt_rc_to_wm(int rc)
{
    if (rc >= 0) return ARC_WM_OK;
    if (rc == -1) return ARC_WM_EINVAL;
    if (rc == -10) return ARC_WM_ENOTFOUND;
    return ARC_WM_ERANGE;
}

static arc_wm_status validate_graph_state(const arc_wm_graph *g)
{
    int32_t i, k;
    if (!g) return ARC_WM_EINVAL;
    if (g->narea < 0 || g->narea > ARC_WM_MAX_AREAS) return ARC_WM_ERANGE;
    if (g->narea > 0 && (!g->areas || !g->known)) return ARC_WM_EINVAL;
    for (i = 0; i < g->narea; i++) {
        if (g->areas[i].id == ARC_WM_NO_AREA) return ARC_WM_ERANGE;
        if (g->areas[i].nmaps < 0) return ARC_WM_ERANGE;
        if (g->areas[i].nmaps > 0 && !g->areas[i].maps) return ARC_WM_EINVAL;
        for (k = 0; k < i; k++)
            if (g->areas[k].id == g->areas[i].id) return ARC_WM_ERANGE;
    }
    return ARC_WM_OK;
}

static int area_has_map(const arc_wm_area *a, int32_t map_id)
{
    int32_t i;
    if (a->nmaps <= 0) return 1; /* unconstrained map list (S18a) */
    for (i = 0; i < a->nmaps; i++)
        if (a->maps[i] == map_id) return 1;
    return 0;
}

arc_wm_status arc_wm_sa10_stage_map(void *ud, int32_t dst_area, int32_t dst_map,
                                    int32_t entry_id, arc_wm_entry_pos *out_pos)
{
    const arc_wm_sa10_adapter *ad = (const arc_wm_sa10_adapter *)ud;
    const char *map_dir = NULL;
    arc_wm_entry_pos pos = { 0, 0, 0, 0 };
    arc_wm_status st;
    int rc;

    if (!ad || !out_pos) return ARC_WM_EINVAL;
    if (!ad->resolve_entry || !ad->open) return ARC_WM_EINVAL;
    if (ad->view_w < 0 || ad->view_h < 0) return ARC_WM_ERANGE;
    if ((ad->view_w > 0) != (ad->view_h > 0)) return ARC_WM_EINVAL;
    if (dst_map == ARC_WM_NO_MAP) return ARC_WM_ERANGE;

    /* 1. Resolve map directory + party entry coordinates (MapList / map.jmp,
     * UNVERIFIED → S18a/S18i, TM-JMP/B-061). */
    st = ad->resolve_entry(ad->ud, dst_area, dst_map, entry_id, &map_dir, &pos);
    if (st != ARC_WM_OK) return st;
    if (!map_dir || map_dir[0] == '\0') return ARC_WM_EINVAL;
    if (pos.p1_x < 0 || pos.p1_y < 0) return ARC_WM_ERANGE;
    if (ad->check_p2_pos && (pos.p2_x < 0 || pos.p2_y < 0)) return ARC_WM_ERANGE;

    /* 2. Open / stage destination map in the SA-10 loader. */
    rc = ad->open(ad->loader, map_dir);
    if (rc < 0) return fmt_rc_to_wm(rc);

    /* 3. Validate entry tile coordinates against map.prp dimensions if known. */
    if (ad->width && ad->height) {
        uint64_t w = ad->width(ad->loader);
        uint64_t h = ad->height(ad->loader);
        if (w > (uint64_t)INT32_MAX || h > (uint64_t)INT32_MAX)
            return ARC_WM_ERANGE;
        if (w > 0 && h > 0) {
            if ((uint64_t)pos.p1_x >= w || (uint64_t)pos.p1_y >= h)
                return ARC_WM_ERANGE;
            if (ad->check_p2_pos &&
                ((uint64_t)pos.p2_x >= w || (uint64_t)pos.p2_y >= h))
                return ARC_WM_ERANGE;
        }
    }

    /* 4. Stage initial sector viewport around P1 entry if configured. */
    if (ad->view && ad->view_w > 0 && ad->view_h > 0) {
        int32_t x0 = pos.p1_x - ad->view_w / 2;
        int32_t y0 = pos.p1_y - ad->view_h / 2;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        rc = ad->view(ad->loader, (int)x0, (int)y0,
                      (int)ad->view_w, (int)ad->view_h);
        if (rc < 0) return fmt_rc_to_wm(rc);
    }

    /* 5. Verify entry tiles are walkable against the resident SEC mask. */
    if (ad->walkable) {
        if (!ad->walkable(ad->loader, (int)pos.p1_x, (int)pos.p1_y))
            return ARC_WM_EBLOCKED;
        if (ad->check_p2_pos &&
            !ad->walkable(ad->loader, (int)pos.p2_x, (int)pos.p2_y))
            return ARC_WM_EBLOCKED;
    }

    *out_pos = pos;
    return ARC_WM_OK;
}

arc_wm_status arc_wm_transition(arc_wm_graph *g, arc_wm_party *party,
                                const arc_wm_trans_req *req,
                                const arc_wm_trans_ops *ops)
{
    arc_wm_entry_pos staged_pos = { 0, 0, 0, 0 };
    arc_wm_status st;
    int32_t i;

    if (!g || !party || !req || !ops || !ops->stage_map) return ARC_WM_EINVAL;
    st = validate_graph_state(g);
    if (st != ARC_WM_OK) return st;

    if (req->dst_map == ARC_WM_NO_MAP) return ARC_WM_ERANGE;
    if (req->nhooks < 0 || req->nhooks > ARC_WM_MAX_HOOKS) return ARC_WM_ERANGE;
    if (req->nhooks > 0 && !req->hooks) return ARC_WM_EINVAL;
    if (party->transitions == UINT32_MAX) return ARC_WM_ERANGE;

    if (req->dst_area != ARC_WM_NO_AREA) {
        int32_t aidx = arc_wm_area_index(g, req->dst_area);
        if (aidx < 0) return ARC_WM_ENOTFOUND;
        if (!area_has_map(&g->areas[aidx], req->dst_map))
            return ARC_WM_ENOTFOUND;
    }

    /* Pre-validate hook entries so Step 4 is guaranteed infallible (§6). */
    for (i = 0; i < req->nhooks; i++) {
        const arc_wm_trans_hook *h = &req->hooks[i];
        if (h->kind < ARC_WM_HOOK_DISCOVERY || h->kind > ARC_WM_HOOK_CUSTOM)
            return ARC_WM_EINVAL;
        if (h->kind == ARC_WM_HOOK_DISCOVERY) {
            int32_t disc_area = (h->id != ARC_WM_NO_AREA) ? h->id : req->dst_area;
            if (arc_wm_area_index(g, disc_area) < 0) return ARC_WM_ENOTFOUND;
        } else if (!h->fn) {
            return ARC_WM_EINVAL;
        }
    }

    /* ---- Step 1 (staging): preserve source mutations & pending timers ---- */
    if (ops->preserve_source) {
        st = ops->preserve_source(ops->ud, g->cur_area, g->cur_map);
        if (st != ARC_WM_OK) {
            if (ops->abort_staging) ops->abort_staging(ops->ud);
            return st;
        }
    }

    /* ---- Step 2a (staging): resolve & load destination map via SA-10 ----- */
    st = ops->stage_map(ops->ud, req->dst_area, req->dst_map, req->entry_id,
                        &staged_pos);
    if (st != ARC_WM_OK) {
        if (ops->abort_staging) ops->abort_staging(ops->ud);
        return st;
    }

    /* ---- Step 2b (staging): validate destination SA-17 / SA-12 state ----- */
    if (ops->stage_state) {
        st = ops->stage_state(ops->ud, req->dst_area, req->dst_map,
                              &staged_pos);
        if (st != ARC_WM_OK) {
            if (ops->abort_staging) ops->abort_staging(ops->ud);
            return st;
        }
    }

    /* ---- Step 2c (staging): resolve configured post-transition hooks ----- */
    if (ops->resolve_hook) {
        for (i = 0; i < req->nhooks; i++) {
            st = ops->resolve_hook(ops->ud, &req->hooks[i],
                                   req->dst_area, req->dst_map);
            if (st != ARC_WM_OK) {
                if (ops->abort_staging) ops->abort_staging(ops->ud);
                return st;
            }
        }
    }

    /* ---- Step 3 (publication, infallible): move whole party atomically --- */
    g->cur_area    = req->dst_area;
    g->cur_map     = req->dst_map;
    party->area_id = req->dst_area;
    party->map_id  = req->dst_map;
    party->p1_x    = staged_pos.p1_x;
    party->p1_y    = staged_pos.p1_y;
    party->p2_x    = staged_pos.p2_x;
    party->p2_y    = staged_pos.p2_y;
    party->transitions++;
    if (ops->publish) ops->publish(ops->ud, party);

    /* ---- Step 4 (hooks, infallible): invoke in exact configured order ---- */
    for (i = 0; i < req->nhooks; i++) {
        const arc_wm_trans_hook *h = &req->hooks[i];
        if (h->kind == ARC_WM_HOOK_DISCOVERY) {
            int32_t disc_area = (h->id != ARC_WM_NO_AREA) ? h->id : req->dst_area;
            (void)arc_wm_mark_known(g, disc_area);
        }
        if (h->fn) h->fn(h->ud, h->kind, h->id, req->dst_area, req->dst_map);
    }

    return ARC_WM_OK;
}

/* ============================ 7. Co-op gate ============================= */

int arc_wm_ui_accepts(int player_is_p1, arc_wm_ui_action action)
{
    if (player_is_p1) return 1;              /* P1 owns world travel (§7)         */
    return action == ARC_WM_UI_BREAK;        /* either player retains break (§7)  */
}

/* ============================ 9. Persistence ============================ */

/* Overflow-safe little-endian stream writer/reader (no heap, no float). */
typedef struct {
    uint8_t *p;
    size_t   cap;
    size_t   n;
    int      ok;
} wm_wr;

static void wr_bytes(wm_wr *s, const uint8_t *b, size_t len)
{
    if (len > SIZE_MAX - s->n) { s->ok = 0; return; }
    if (s->p) {
        if (!s->ok || s->n > s->cap || len > s->cap - s->n) s->ok = 0;
        else if (len > 0) memcpy(s->p + s->n, b, len);
    }
    s->n += len;
}
static void wr_u32(wm_wr *s, uint32_t v)
{
    uint8_t b[4];
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
    b[2] = (uint8_t)((v >> 16) & 0xFFu);
    b[3] = (uint8_t)((v >> 24) & 0xFFu);
    wr_bytes(s, b, 4);
}
static void wr_i32(wm_wr *s, int32_t v) { wr_u32(s, (uint32_t)v); }
static void wr_u64(wm_wr *s, uint64_t v)
{
    wr_u32(s, (uint32_t)(v & 0xFFFFFFFFu));
    wr_u32(s, (uint32_t)(v >> 32));
}
static void wr_i64(wm_wr *s, int64_t v) { wr_u64(s, (uint64_t)v); }

typedef struct {
    const uint8_t *p;
    size_t         len;
    size_t         n;
    int            ok;
} wm_rd;

static int32_t u32_to_i32(uint32_t u)
{
    return (u <= (uint32_t)INT32_MAX)
        ? (int32_t)u
        : -1 - (int32_t)(UINT32_MAX - u);
}
static int64_t u64_to_i64(uint64_t u)
{
    return (u <= (uint64_t)INT64_MAX)
        ? (int64_t)u
        : -1 - (int64_t)(UINT64_MAX - u);
}

static uint32_t rd_u32(wm_rd *s)
{
    uint32_t v;
    if (s->len - s->n < 4) { s->ok = 0; return 0; }
    v = (uint32_t)s->p[s->n] |
        ((uint32_t)s->p[s->n + 1] << 8) |
        ((uint32_t)s->p[s->n + 2] << 16) |
        ((uint32_t)s->p[s->n + 3] << 24);
    s->n += 4;
    return v;
}
static int32_t rd_i32(wm_rd *s) { return u32_to_i32(rd_u32(s)); }
static uint64_t rd_u64(wm_rd *s)
{
    uint64_t lo = rd_u32(s);
    uint64_t hi = rd_u32(s);
    return lo | (hi << 32);
}
static int64_t rd_i64(wm_rd *s) { return u64_to_i64(rd_u64(s)); }

static arc_wm_status validate_journey_state(const arc_wm_journey *j)
{
    int64_t total = 0, prev;
    int32_t i;

    if (!j) return ARC_WM_EINVAL;
    if (j->state < ARC_WM_LOCAL || j->state > ARC_WM_CANCELLED)
        return ARC_WM_ERANGE;
    if (j->cfg.rate_den < 1 || j->cfg.rate_num < 0) return ARC_WM_ERANGE;
    if (j->cfg.trigger_bound < 1) return ARC_WM_ERANGE;
    if (j->cfg.nseg   < 0 || j->cfg.nseg   > ARC_WM_MAX_SEGMENTS) return ARC_WM_ERANGE;
    if (j->cfg.ncheck < 0 || j->cfg.ncheck > ARC_WM_MAX_CHECKS)   return ARC_WM_ERANGE;
    if (j->cfg.nevent < 0 || j->cfg.nevent > ARC_WM_MAX_EVENTS)   return ARC_WM_ERANGE;
    if (j->cfg.nseg   > 0 && !j->cfg.segments) return ARC_WM_EINVAL;
    if (j->cfg.ncheck > 0 && !j->cfg.checks)   return ARC_WM_EINVAL;
    if (j->cfg.nevent > 0 && !j->cfg.events)   return ARC_WM_EINVAL;

    for (i = 0; i < j->cfg.nseg; i++) {
        if (j->cfg.segments[i] < 0) return ARC_WM_ERANGE;
        if (!add_ok(total, j->cfg.segments[i], &total)) return ARC_WM_ERANGE;
    }
    if (j->total != total) return ARC_WM_ERANGE;

    prev = 0;
    for (i = 0; i < j->cfg.ncheck; i++) {
        if (j->cfg.checks[i] <= prev || j->cfg.checks[i] > total)
            return ARC_WM_ERANGE;
        prev = j->cfg.checks[i];
    }

    prev = -1;
    for (i = 0; i < j->cfg.nevent; i++) {
        if (j->cfg.events[i] < 0 || j->cfg.events[i] < prev)
            return ARC_WM_ERANGE;
        prev = j->cfg.events[i];
    }

    if (j->pos < 0 || j->pos > total) return ARC_WM_ERANGE;
    if (j->minutes < 0) return ARC_WM_ERANGE;
    if (j->rem < 0 || j->rem >= j->cfg.rate_den) return ARC_WM_ERANGE;
    {
        int64_t prod = 0;
        if (!mul_ok(j->pos, j->cfg.rate_num, &prod)) return ARC_WM_ERANGE;
        if (j->minutes != prod / j->cfg.rate_den) return ARC_WM_ERANGE;
        if (j->state == ARC_WM_CANCELLED) {
            if (j->rem != 0) return ARC_WM_ERANGE;
        } else {
            if (j->rem != prod - j->minutes * j->cfg.rate_den)
                return ARC_WM_ERANGE;
        }
    }
    if (j->next_check < 0 || j->next_check > j->cfg.ncheck) return ARC_WM_ERANGE;
    if (j->next_event < 0 || j->next_event > j->cfg.nevent) return ARC_WM_ERANGE;

    for (i = 0; i < j->cfg.ncheck; i++) {
        if (i < j->next_check) {
            if (j->cfg.checks[i] > j->pos) return ARC_WM_ERANGE;
        } else {
            if (j->cfg.checks[i] <= j->pos) return ARC_WM_ERANGE;
        }
    }
    for (i = 0; i < j->cfg.nevent; i++) {
        if (i < j->next_event) {
            if (j->cfg.events[i] > j->minutes) return ARC_WM_ERANGE;
        } else if (j->pos > 0) {
            if (j->cfg.events[i] <= j->minutes) return ARC_WM_ERANGE;
        }
    }

    if (j->state == ARC_WM_ARRIVED && j->pos != total) return ARC_WM_ERANGE;
    return ARC_WM_OK;
}

static arc_wm_status validate_enc_state(const arc_wm_enc_state *enc)
{
    int32_t i;
    if (!enc) return ARC_WM_EINVAL;
    if (enc->rng_cursor < 0) return ARC_WM_ERANGE;
    if (enc->nhist < 0 || enc->nhist > ARC_WM_MAX_HIST) return ARC_WM_ERANGE;
    if (enc->nhist > 0 && !enc->hist) return ARC_WM_EINVAL;
    for (i = 0; i < enc->nhist; i++) {
        if (enc->hist[i].candidate_id == ARC_WM_NO_MAP) return ARC_WM_ERANGE;
        if (enc->hist[i].count < 0 || enc->hist[i].cooldown_minutes < 0)
            return ARC_WM_ERANGE;
    }
    return ARC_WM_OK;
}

arc_wm_status arc_wm_save_pack(const arc_wm_save_src *src, uint8_t *buf,
                               size_t cap, size_t *out_len)
{
    const arc_wm_graph *g;
    wm_wr s;
    arc_wm_status st;
    int32_t i, kbytes;

    if (!src || !out_len || !src->graph) return ARC_WM_EINVAL;
    g = src->graph;
    st = validate_graph_state(g);
    if (st != ARC_WM_OK) return st;

    if (g->cur_area != ARC_WM_NO_AREA) {
        int32_t aidx = arc_wm_area_index(g, g->cur_area);
        if (aidx < 0) return ARC_WM_ENOTFOUND;
        if (g->cur_map != ARC_WM_NO_MAP &&
            !area_has_map(&g->areas[aidx], g->cur_map))
            return ARC_WM_ENOTFOUND;
    }

    if (src->journey) {
        st = validate_journey_state(src->journey);
        if (st != ARC_WM_OK) return st;
    }
    if (src->enc) {
        st = validate_enc_state(src->enc);
        if (st != ARC_WM_OK) return st;
    }
    if (src->vanilla_len > ARC_WM_MAX_VANILLA) return ARC_WM_ERANGE;
    if (src->vanilla_len > 0 && !src->vanilla_raw) return ARC_WM_EINVAL;

    s.p   = buf;
    s.cap = buf ? cap : SIZE_MAX;
    s.n   = 0;
    s.ok  = 1;

    /* 1. Header */
    wr_u32(&s, ARC_WM_SAV_MAGIC);
    wr_u32(&s, ARC_WM_SAV_VERSION);

    /* 2. Graph + known-set bitset (canonicalised: unused high bits zeroed) */
    wr_i32(&s, g->narea);
    wr_i32(&s, g->cur_area);
    wr_i32(&s, g->cur_map);
    for (i = 0; i < g->narea; i++)
        wr_i32(&s, g->areas[i].id);

    kbytes = (g->narea + 7) / 8;
    for (i = 0; i < kbytes; i++) {
        uint8_t byte = g->known[i];
        if (i == kbytes - 1 && (g->narea & 7) != 0)
            byte &= (uint8_t)((1u << (g->narea & 7)) - 1u);
        wr_bytes(&s, &byte, 1);
    }

    /* 3. Route / cursor / remainder state */
    if (src->journey) {
        const arc_wm_journey *j = src->journey;
        wr_u32(&s, 1u);
        wr_i32(&s, (int32_t)j->state);
        wr_i64(&s, j->cfg.rate_num);
        wr_i64(&s, j->cfg.rate_den);
        wr_i32(&s, j->cfg.trigger_bound);
        wr_i32(&s, j->cfg.enc.ctx.terrain);
        wr_i32(&s, j->cfg.enc.ctx.region);
        wr_i32(&s, j->cfg.enc.ctx.time_of_day);
        wr_i32(&s, j->cfg.enc.ctx.party);

        wr_i32(&s, j->cfg.nseg);
        for (i = 0; i < j->cfg.nseg; i++)
            wr_i32(&s, j->cfg.segments[i]);

        wr_i32(&s, j->cfg.ncheck);
        for (i = 0; i < j->cfg.ncheck; i++)
            wr_i64(&s, j->cfg.checks[i]);

        wr_i32(&s, j->cfg.nevent);
        for (i = 0; i < j->cfg.nevent; i++)
            wr_i64(&s, j->cfg.events[i]);

        wr_i64(&s, j->total);
        wr_i64(&s, j->pos);
        wr_i64(&s, j->minutes);
        wr_i64(&s, j->rem);
        wr_i32(&s, j->next_check);
        wr_i32(&s, j->next_event);
        wr_i32(&s, j->enc_selected);
    } else {
        wr_u32(&s, 0u);
    }

    /* 4. Encounter & RNG cursor/history state */
    if (src->enc) {
        const arc_wm_enc_state *e = src->enc;
        wr_u32(&s, 1u);
        wr_u32(&s, e->rng_seed);
        wr_i32(&s, e->rng_cursor);
        wr_i32(&s, e->active_id);
        wr_i32(&s, e->nhist);
        for (i = 0; i < e->nhist; i++) {
            wr_i32(&s, e->hist[i].candidate_id);
            wr_i32(&s, e->hist[i].count);
            wr_i32(&s, e->hist[i].cooldown_minutes);
        }
    } else {
        wr_u32(&s, 0u);
    }

    /* 5. Opaque vanilla payload (preserved verbatim, no offsets claimed) */
    wr_u32(&s, (uint32_t)src->vanilla_len);
    wr_bytes(&s, src->vanilla_raw, src->vanilla_len);

    *out_len = s.n;
    if (!s.ok) return ARC_WM_ERANGE;
    return ARC_WM_OK;
}

arc_wm_status arc_wm_save_unpack(const uint8_t *buf, size_t len,
                                 const arc_wm_save_dst *dst)
{
    wm_rd s;
    arc_wm_graph *g;
    arc_wm_status st;
    uint32_t magic, ver, has_journey, has_enc, vanilla_len;
    int32_t saved_narea, cur_area, cur_map, i, kbytes;
    size_t known_off = 0, vanilla_off = 0;

    /* Validated journey temporaries for pass-2 commit */
    int32_t j_state = 0, j_tbound = 0, j_nseg = 0, j_ncheck = 0, j_nevent = 0;
    int32_t j_next_check = 0, j_next_event = 0, j_enc_sel = ARC_WM_NO_MAP;
    int64_t j_rnum = 0, j_rden = 1, j_total = 0, j_pos = 0, j_mins = 0, j_rem = 0;
    arc_wm_enc_ctx j_ctx = { 0, 0, 0, 0 };
    size_t seg_off = 0, ck_off = 0, ev_off = 0;

    /* Validated encounter temporaries for pass-2 commit */
    uint32_t e_seed = 0;
    int32_t  e_cursor = 0, e_active = ARC_WM_NO_MAP, e_nhist = 0;
    size_t   hist_off = 0;

    if (!buf || !dst || !dst->graph) return ARC_WM_EINVAL;
    g = dst->graph;
    st = validate_graph_state(g);
    if (st != ARC_WM_OK) return st;

    s.p   = buf;
    s.len = len;
    s.n   = 0;
    s.ok  = 1;

    /* ---- Pass 1: full validation over `buf` with ZERO mutation of `*dst` - */
    magic = rd_u32(&s);
    ver   = rd_u32(&s);
    if (!s.ok) return ARC_WM_EINVAL;
    if (magic != ARC_WM_SAV_MAGIC) return ARC_WM_EINVAL;
    if (ver != ARC_WM_SAV_VERSION) return ARC_WM_EUNSUPPORTED;

    saved_narea = rd_i32(&s);
    cur_area    = rd_i32(&s);
    cur_map     = rd_i32(&s);
    if (!s.ok) return ARC_WM_EINVAL;
    if (saved_narea < 0 || saved_narea > ARC_WM_MAX_AREAS) return ARC_WM_ERANGE;
    if (saved_narea != g->narea) return ARC_WM_EINVAL;

    if (cur_area != ARC_WM_NO_AREA) {
        int32_t aidx = arc_wm_area_index(g, cur_area);
        if (aidx < 0) return ARC_WM_ENOTFOUND;
        if (cur_map != ARC_WM_NO_MAP &&
            !area_has_map(&g->areas[aidx], cur_map))
            return ARC_WM_ENOTFOUND;
    }

    for (i = 0; i < saved_narea; i++) {
        int32_t aid = rd_i32(&s);
        if (!s.ok) return ARC_WM_EINVAL;
        if (aid != g->areas[i].id) return ARC_WM_ENOTFOUND;
    }

    kbytes = (saved_narea + 7) / 8;
    if (s.len - s.n < (size_t)kbytes) return ARC_WM_EINVAL;
    known_off = s.n;
    if (kbytes > 0 && (saved_narea & 7) != 0) {
        uint8_t last = buf[known_off + (size_t)(kbytes - 1)];
        if ((last >> (saved_narea & 7)) != 0) return ARC_WM_ERANGE;
    }
    s.n += (size_t)kbytes;

    has_journey = rd_u32(&s);
    if (!s.ok) return ARC_WM_EINVAL;
    if (has_journey > 1u) return ARC_WM_ERANGE;

    if (has_journey) {
        int64_t sum_seg = 0, prev;
        if (!dst->journey) return ARC_WM_EINVAL;

        j_state        = rd_i32(&s);
        j_rnum         = rd_i64(&s);
        j_rden         = rd_i64(&s);
        j_tbound       = rd_i32(&s);
        j_ctx.terrain     = rd_i32(&s);
        j_ctx.region      = rd_i32(&s);
        j_ctx.time_of_day = rd_i32(&s);
        j_ctx.party       = rd_i32(&s);
        j_nseg         = rd_i32(&s);
        if (!s.ok) return ARC_WM_EINVAL;

        if (j_state < ARC_WM_LOCAL || j_state > ARC_WM_CANCELLED)
            return ARC_WM_ERANGE;
        if (j_rden < 1 || j_rnum < 0 || j_tbound < 1) return ARC_WM_ERANGE;
        if (j_nseg < 0 || j_nseg > ARC_WM_MAX_SEGMENTS) return ARC_WM_ERANGE;
        if (j_nseg > 0 && (!dst->segments || dst->seg_cap < j_nseg))
            return ARC_WM_ERANGE;

        seg_off = s.n;
        for (i = 0; i < j_nseg; i++) {
            int32_t seg = rd_i32(&s);
            if (!s.ok) return ARC_WM_EINVAL;
            if (seg < 0 || !add_ok(sum_seg, seg, &sum_seg))
                return ARC_WM_ERANGE;
        }

        j_ncheck = rd_i32(&s);
        if (!s.ok) return ARC_WM_EINVAL;
        if (j_ncheck < 0 || j_ncheck > ARC_WM_MAX_CHECKS) return ARC_WM_ERANGE;
        if (j_ncheck > 0 && (!dst->checks || dst->check_cap < j_ncheck))
            return ARC_WM_ERANGE;

        ck_off = s.n;
        prev = 0;
        for (i = 0; i < j_ncheck; i++) {
            int64_t ck = rd_i64(&s);
            if (!s.ok) return ARC_WM_EINVAL;
            if (ck <= prev || ck > sum_seg) return ARC_WM_ERANGE;
            prev = ck;
        }

        j_nevent = rd_i32(&s);
        if (!s.ok) return ARC_WM_EINVAL;
        if (j_nevent < 0 || j_nevent > ARC_WM_MAX_EVENTS) return ARC_WM_ERANGE;
        if (j_nevent > 0 && (!dst->events || dst->event_cap < j_nevent))
            return ARC_WM_ERANGE;

        ev_off = s.n;
        prev = -1;
        for (i = 0; i < j_nevent; i++) {
            int64_t ev = rd_i64(&s);
            if (!s.ok) return ARC_WM_EINVAL;
            if (ev < 0 || ev < prev) return ARC_WM_ERANGE;
            prev = ev;
        }

        j_total      = rd_i64(&s);
        j_pos        = rd_i64(&s);
        j_mins       = rd_i64(&s);
        j_rem        = rd_i64(&s);
        j_next_check = rd_i32(&s);
        j_next_event = rd_i32(&s);
        j_enc_sel    = rd_i32(&s);
        if (!s.ok) return ARC_WM_EINVAL;

        if (j_total != sum_seg) return ARC_WM_ERANGE;
        if (j_pos < 0 || j_pos > j_total) return ARC_WM_ERANGE;
        if (j_mins < 0) return ARC_WM_ERANGE;
        if (j_rem < 0 || j_rem >= j_rden) return ARC_WM_ERANGE;
        {
            int64_t prod = 0;
            if (!mul_ok(j_pos, j_rnum, &prod)) return ARC_WM_ERANGE;
            if (j_mins != prod / j_rden) return ARC_WM_ERANGE;
            if (j_state == ARC_WM_CANCELLED) {
                if (j_rem != 0) return ARC_WM_ERANGE;
            } else {
                if (j_rem != prod - j_mins * j_rden) return ARC_WM_ERANGE;
            }
        }
        if (j_next_check < 0 || j_next_check > j_ncheck) return ARC_WM_ERANGE;
        if (j_next_event < 0 || j_next_event > j_nevent) return ARC_WM_ERANGE;
        if (j_state == ARC_WM_ARRIVED && j_pos != j_total) return ARC_WM_ERANGE;

        /* Verify check and event cursors against pos and minutes. */
        {
            wm_rd cs = { buf, len, ck_off, 1 };
            for (i = 0; i < j_ncheck; i++) {
                int64_t ck = rd_i64(&cs);
                if (i < j_next_check) {
                    if (ck > j_pos) return ARC_WM_ERANGE;
                } else {
                    if (ck <= j_pos) return ARC_WM_ERANGE;
                }
            }
        }
        {
            wm_rd es = { buf, len, ev_off, 1 };
            for (i = 0; i < j_nevent; i++) {
                int64_t ev = rd_i64(&es);
                if (i < j_next_event) {
                    if (ev > j_mins) return ARC_WM_ERANGE;
                } else if (j_pos > 0) {
                    if (ev <= j_mins) return ARC_WM_ERANGE;
                }
            }
        }
    }

    has_enc = rd_u32(&s);
    if (!s.ok) return ARC_WM_EINVAL;
    if (has_enc > 1u) return ARC_WM_ERANGE;

    if (has_enc) {
        if (!dst->enc) return ARC_WM_EINVAL;
        e_seed   = rd_u32(&s);
        e_cursor = rd_i32(&s);
        e_active = rd_i32(&s);
        e_nhist  = rd_i32(&s);
        if (!s.ok) return ARC_WM_EINVAL;
        if (e_cursor < 0) return ARC_WM_ERANGE;
        if (e_nhist < 0 || e_nhist > ARC_WM_MAX_HIST) return ARC_WM_ERANGE;
        if (e_nhist > 0 && (!dst->hist || dst->hist_cap < e_nhist))
            return ARC_WM_ERANGE;

        hist_off = s.n;
        for (i = 0; i < e_nhist; i++) {
            int32_t cid  = rd_i32(&s);
            int32_t cnt  = rd_i32(&s);
            int32_t cool = rd_i32(&s);
            if (!s.ok) return ARC_WM_EINVAL;
            if (cid == ARC_WM_NO_MAP || cnt < 0 || cool < 0)
                return ARC_WM_ERANGE;
        }
    }

    vanilla_len = rd_u32(&s);
    if (!s.ok) return ARC_WM_EINVAL;
    if (vanilla_len > ARC_WM_MAX_VANILLA) return ARC_WM_ERANGE;
    if (s.len - s.n < (size_t)vanilla_len) return ARC_WM_EINVAL;
    vanilla_off = s.n;
    s.n += (size_t)vanilla_len;

    /* Reject trailing unparsed bytes. */
    if (s.n != s.len) return ARC_WM_ERANGE;

    /* ---- Pass 2: infallible commit into caller-owned `*dst` ------------- */
    g->cur_area = cur_area;
    g->cur_map  = cur_map;
    if (kbytes > 0)
        memcpy(g->known, buf + known_off, (size_t)kbytes);

    if (dst->has_journey_out) *dst->has_journey_out = (int)has_journey;
    if (has_journey) {
        arc_wm_journey *j = dst->journey;
        wm_rd rs;

        rs.p = buf; rs.len = len; rs.n = seg_off; rs.ok = 1;
        for (i = 0; i < j_nseg; i++) dst->segments[i] = rd_i32(&rs);

        rs.n = ck_off;
        for (i = 0; i < j_ncheck; i++) dst->checks[i] = rd_i64(&rs);

        rs.n = ev_off;
        for (i = 0; i < j_nevent; i++) dst->events[i] = rd_i64(&rs);

        memset(j, 0, sizeof(*j));
        j->cfg.segments      = (j_nseg   > 0) ? dst->segments : NULL;
        j->cfg.nseg          = j_nseg;
        j->cfg.rate_num      = j_rnum;
        j->cfg.rate_den      = j_rden;
        j->cfg.checks        = (j_ncheck > 0) ? dst->checks   : NULL;
        j->cfg.ncheck        = j_ncheck;
        j->cfg.events        = (j_nevent > 0) ? dst->events   : NULL;
        j->cfg.nevent        = j_nevent;
        j->cfg.trigger_bound = j_tbound;
        j->cfg.enc           = dst->enc_hook;
        j->cfg.enc.ctx       = j_ctx;
        j->cfg.rng           = dst->rng_hook;
        j->cfg.trace         = dst->trace_hook;
        j->total             = j_total;
        j->pos               = j_pos;
        j->minutes           = j_mins;
        j->rem               = j_rem;
        j->next_check        = j_next_check;
        j->next_event        = j_next_event;
        j->state             = (arc_wm_travel_state)j_state;
        j->enc_selected      = j_enc_sel;
    }

    if (dst->has_enc_out) *dst->has_enc_out = (int)has_enc;
    if (has_enc) {
        wm_rd hs = { buf, len, hist_off, 1 };
        for (i = 0; i < e_nhist; i++) {
            dst->hist[i].candidate_id     = rd_i32(&hs);
            dst->hist[i].count            = rd_i32(&hs);
            dst->hist[i].cooldown_minutes = rd_i32(&hs);
        }
        dst->enc->rng_seed   = e_seed;
        dst->enc->rng_cursor = e_cursor;
        dst->enc->active_id  = e_active;
        dst->enc->hist       = (e_nhist > 0) ? dst->hist : NULL;
        dst->enc->nhist      = e_nhist;
    }

    if (dst->vanilla_raw_out)
        *dst->vanilla_raw_out = (vanilla_len > 0) ? (buf + vanilla_off) : NULL;
    if (dst->vanilla_len_out)
        *dst->vanilla_len_out = (size_t)vanilla_len;

    return ARC_WM_OK;
}
