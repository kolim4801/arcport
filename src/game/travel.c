/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-11 data-driven world travel (audit #5) — see travel.h.
 *
 * All rate/threshold/weight constants below are PORT-AUTHORED synthetic
 * values following the worldmap.md §3/§4 discipline (original travel rates,
 * encounter models and rest rules are UNVERIFIED; each is a named constant
 * that can be re-pointed at verified data without touching the flow). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>

#include "worldmap.h"
#include "travel.h"

/* ---- port-authored travel constants (named, tunable) -------------------- */
#define ARC_TRAVEL_RATE_NUM        3     /* game-minutes per world unit ...  */
#define ARC_TRAVEL_RATE_DEN        100   /* ... = 3/100 min per unit         */
#define ARC_TRAVEL_CHECK_SPAN      5000  /* units between encounter checks   */
#define ARC_TRAVEL_ADVANCE_CHUNK   1024  /* per-frame advance chunk          */
#define ARC_TRAVEL_TRIGGER_BOUND   100   /* trigger draw bound               */
#define ARC_TRAVEL_FATIGUE_PER_HOUR 4    /* fatigue charged per travel hour  */
#define ARC_TRAVEL_REST_FATIGUE    60    /* fatigue recovered by a camp rest */
#define ARC_TRAVEL_REST_MINUTES    480   /* camp rest duration (8h)          */
#define ARC_TRAVEL_ENC_MINUTES     60    /* stop to resolve one encounter    */
#define ARC_TRAVEL_ENC_FLEE_MINUTES 90   /* fled: longer off-road detour     */

int32_t arc_travel_terrain_speed_pct(int32_t terrain_kind)
{
    switch (terrain_kind) {
        case 1: return 75;
        case 2: return 50;
        case 3: return 35;
        default: return 100;
    }
}

int arc_travel_try_avoid_encounter(int32_t outdoorsman_rank, int32_t danger,
                                  uint32_t roll_0_99)
{
    if (outdoorsman_rank <= 0) return 0;
    if (outdoorsman_rank > 20) outdoorsman_rank = 20;
    if (danger < 0) danger = 0;
    if (danger > 10) danger = 10;

    int32_t chance = outdoorsman_rank * 8 - danger * 10;
    if (chance <= 0) return 0;
    if (chance > 90) chance = 90;
    return roll_0_99 % 100u < (uint32_t)chance;
}

/* ============================ 1. Destination table ======================= */

void arc_travel_table_default(arc_travel_table *t)
{
    if (!t) return;
    memset(t, 0, sizeof *t);
    static const struct {
        const char *name;
        int32_t     tx, ty;
        int32_t     pin_dx, pin_dy;
        int32_t     region, danger;
    } k_default[6] = {
        { "IFS Zephyr Crash Site",  92958,  82592, 172,  86, 1, 0 },
        { "Shrouded Hills",         90226,  84176, 160, 102, 2, 1 },
        { "Tarant",                 62182,  65662,  78,  52, 3, 1 },
        { "Black Root",             70218,  92096,  98, 134, 4, 2 },
        { "Dernholm",               79163, 105618, 128, 174, 5, 2 },
        { "Caladon",               102768, 116894, 204, 212, 6, 3 }
    };
    for (int i = 0; i < 6; i++) {
        arc_travel_dest *d = &t->dests[i];
        d->id = i + 1;
        snprintf(d->name, sizeof d->name, "%s", k_default[i].name);
        d->tx = k_default[i].tx;
        d->ty = k_default[i].ty;
        d->pin_dx = k_default[i].pin_dx;
        d->pin_dy = k_default[i].pin_dy;
        d->region = k_default[i].region;
        d->danger = k_default[i].danger;
    }
    t->count = 6;
}

/* Range-checked i32 field parser (defined strtoll semantics — no scanf
 * out-of-range UB): parses one `|`-separated numeric field, stores the value
 * when lo <= v <= hi (full signed range enforcement — negative danger or
 * region values are rejected just like oversized coordinates), and advances
 * *pp past the consumed digits. Returns 0 on success, -1 on malformed input
 * / out-of-range (the whole line/table is then rejected). */
static int arc_travel_parse_i32(const char **pp, int32_t *out, int64_t lo,
                                int64_t hi)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    int neg = 0;
    if (*p == '+' || *p == '-') {
        neg = (*p == '-');
        p++;
    }
    if (*p < '0' || *p > '9') return -1;
    char *end;
    errno = 0;
    long long v = strtoll(p, &end, 10);
    if (errno == ERANGE) return -1;              /* absurd digit string      */
    if (neg) v = -v;
    if (v < lo || v > hi) return -1;             /* reject, never truncate   */
    *out = (int32_t)v;
    *pp = end;
    return 0;
}

int arc_travel_table_parse(arc_travel_table *t, const char *text)
{
    if (!t || !text) return -1;
    arc_travel_table tmp;
    memset(&tmp, 0, sizeof tmp);
    const char *p = text;
    while (*p) {
        /* skip whitespace */
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        if (*p == '#') { /* comment line */
            while (*p && *p != '\n') p++;
            continue;
        }
        if (tmp.count >= ARC_TRAVEL_MAX_DESTS) return -1;
        /* line-form: name|tx|ty|pin_dx|pin_dy|region|danger — name first */
        const char *nl = p;
        while (*nl && *nl != '\n' && *nl != '|') nl++;
        if (*nl != '|' || nl == p || nl - p >= 32) return -1;
        char name[32];
        memcpy(name, p, (size_t)(nl - p));
        name[nl - p] = '\0';
        p = nl + 1;
        int32_t tx, ty, pdx, pdy, region, danger;
        if (arc_travel_parse_i32(&p, &tx, -ARC_TRAVEL_COORD_MAX,
                                 ARC_TRAVEL_COORD_MAX) != 0 ||
            *p++ != '|' ||
            arc_travel_parse_i32(&p, &ty, -ARC_TRAVEL_COORD_MAX,
                                 ARC_TRAVEL_COORD_MAX) != 0 ||
            *p++ != '|' ||
            arc_travel_parse_i32(&p, &pdx, -ARC_TRAVEL_COORD_MAX,
                                 ARC_TRAVEL_COORD_MAX) != 0 ||
            *p++ != '|' ||
            arc_travel_parse_i32(&p, &pdy, -ARC_TRAVEL_COORD_MAX,
                                 ARC_TRAVEL_COORD_MAX) != 0 ||
            *p++ != '|' ||
            arc_travel_parse_i32(&p, &region, 0, ARC_TRAVEL_REGION_MAX) != 0 ||
            *p++ != '|' ||
            arc_travel_parse_i32(&p, &danger, 0, 3) != 0) {
            return -1;
        }
        arc_travel_dest *d = &tmp.dests[tmp.count];
        d->id = tmp.count + 1;
        snprintf(d->name, sizeof d->name, "%s", name);
        d->tx = tx; d->ty = ty;
        d->pin_dx = pdx; d->pin_dy = pdy;
        d->region = region; d->danger = danger;
        tmp.count++;
        /* the line must end at newline/EOT (no trailing garbage) */
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (*p && *p != '\n') return -1;
    }
    *t = tmp;
    return (int)tmp.count;
}

/* ARC-22 (audit #5): production fail-closed loader — see travel.h. The
 * whole buffer must parse (bounded, NUL-free); anything else keeps the
 * defaults that were installed first. */
int arc_travel_table_load_buf(arc_travel_table *t, const char *buf,
                              size_t len)
{
    return arc_travel_table_load_buf_adopted(t, buf, len, NULL);
}

/* ARC-31: explicit-adoption variant — *adopted is 1 ONLY on a whole-buffer
 * parse that replaced the defaults (an overlay whose values EQUAL the
 * compiled defaults is still ADOPTED; the verdict comes from the load
 * result, never from a value diff against the defaults). */
int arc_travel_table_load_buf_adopted(arc_travel_table *t, const char *buf,
                                      size_t len, int *adopted)
{
    if (adopted) *adopted = 0;
    if (!t) return -1;
    arc_travel_table_default(t);
    if (!buf || len == 0 || len >= ARC_TRAVEL_TABLE_TEXT_MAX) return t->count;
    char text[ARC_TRAVEL_TABLE_TEXT_MAX];
    memcpy(text, buf, len);
    text[len] = '\0';
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\0') return t->count; /* embedded NUL: not text */
    }
    if (arc_travel_table_parse(t, text) < 0) {
        arc_travel_table_default(t); /* reject: no partial table is kept */
        return t->count;
    }
    if (adopted) *adopted = 1;
    return t->count;
}

/* A table is trustworthy only within its documented bound: a caller-built
 * table with count > ARC_TRAVEL_MAX_DESTS would read past dests[] — every
 * consumer validates against BOTH (count >= 0, count <= MAX, index bounds). */
static int arc_travel_table_ok(const arc_travel_table *t)
{
    return t && t->count >= 0 && t->count <= ARC_TRAVEL_MAX_DESTS;
}

/* Destination fields are validated at every use, not only in the parser —
 * a caller-built table with region > ARC_TRAVEL_REGION_MAX would overflow
 * the encounter resolver's region*100 candidate ids (int32). */
static int arc_travel_dest_ok(const arc_travel_dest *d)
{
    return d && d->region >= 0 && d->region <= ARC_TRAVEL_REGION_MAX &&
           d->danger >= 0 && d->danger <= 3;
}

const arc_travel_dest *arc_travel_table_at(const arc_travel_table *t,
                                           int32_t index)
{
    if (!arc_travel_table_ok(t) || index < 0 || index >= t->count) return NULL;
    return &t->dests[index];
}

/* ============================ 2. Clock / time ============================ */

void arc_travel_clock_advance(arc_travel_clock *c, int64_t minutes)
{
    if (!c || minutes <= 0) return;
    int64_t base = (int64_t)c->day * 1440 + (int64_t)c->hour * 60 +
                   c->minute;
    /* saturate instead of overflowing: int64 sum (pre-commit gate P2) and
     * the int32 day field both cap deterministically — UBSan-clean. */
    int64_t total = (minutes > INT64_MAX - base) ? INT64_MAX : base + minutes;
    int64_t day64 = total / 1440;
    if (day64 > INT32_MAX) {
        c->day = INT32_MAX;
        c->hour = 23;
        c->minute = 59;
        return;
    }
    c->day    = (int32_t)day64;
    c->hour   = (int32_t)((total % 1440) / 60);
    c->minute = (int32_t)(total % 60);
}

uint32_t arc_travel_seed_for(const arc_travel_clock *c, int32_t dest_index)
{
    uint32_t s = 0x9E3779B9u;
    if (c) {
        s ^= (uint32_t)c->day * 86400u;
        s ^= ((uint32_t)c->hour * 60u + (uint32_t)c->minute) << 8;
    }
    s ^= (uint32_t)dest_index * 0x85EBCA6Bu;
    return s ? s : 1u;
}

/* ============================ 3. Plan (no RNG) =========================== */

static int64_t arc_travel_chebyshev(int32_t ax, int32_t ay,
                                    int32_t bx, int32_t by)
{
    int64_t dx = (int64_t)ax - bx;
    int64_t dy = (int64_t)ay - by;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    return dx > dy ? dx : dy;
}

int arc_travel_plan_for(const arc_travel_table *t, int32_t src_tx,
                        int32_t src_ty, int32_t dest_index,
                        arc_travel_plan *out)
{
    if (!arc_travel_table_ok(t) || !out || dest_index < 0 ||
        dest_index >= t->count) {
        return -1;
    }
    const arc_travel_dest *d = &t->dests[dest_index];
    if (!arc_travel_dest_ok(d)) return -1;
    /* Same gate as arc_travel_exec: unsupported routes have no preview —
     * rejected BEFORE touching *out (error contract: no caller mutation). */
    int64_t dist = arc_travel_chebyshev(src_tx, src_ty, d->tx, d->ty);
    if (dist > ARC_TRAVEL_MAX_DISTANCE) return -1;
    memset(out, 0, sizeof *out);
    out->dest_index = dest_index;
    out->distance = dist;
    out->minutes  = out->distance * ARC_TRAVEL_RATE_NUM / ARC_TRAVEL_RATE_DEN;
    out->days  = (int32_t)(out->minutes / 1440);
    out->hours = (int32_t)((out->minutes % 1440) / 60);
    out->mins  = (int32_t)(out->minutes % 60);
    out->checks = (int32_t)(out->distance / ARC_TRAVEL_CHECK_SPAN);
    out->region = d->region;
    out->danger = d->danger;
    return 0;
}

/* ============================ 4. Travel execution ======================== */

/* Encounter table resolver (worldmap.md §4): region selects the candidate id
 * band (region*100 + 1..4), danger 0..3 scales both the trigger threshold
 * (15 + 10*danger of 100) and the candidate weights. Port-authored table. */
/* (arc_travel_enc_ud lives in travel.h since ARC-22 — the pausable journey
 * embeds one; the resolver below is unchanged.) */

static arc_wm_status arc_travel_enc_resolve(void *ud,
                                            const arc_wm_enc_ctx *ctx,
                                            arc_wm_enc_table *out)
{
    (void)ctx;
    arc_travel_enc_ud *e = ud;
    static const int32_t k_base_w[4] = { 30, 25, 25, 20 };
    for (int i = 0; i < 4; i++) {
        e->cands[i].id = e->region * 100 + (i + 1);
        e->cands[i].weight = k_base_w[i] * (4 + e->danger) / 4;
        e->cands[i].eligible = 1;
    }
    out->threshold = 15 + e->danger * 10;
    out->cands = e->cands;
    out->ncand = 4;
    return ARC_WM_OK;
}

/* Injected deterministic RNG (xorshift32; modulo bias accepted for the
 * synthetic policy per the worldmap.h §4 RNG hook discipline). */
static uint32_t arc_travel_rng_draw(void *ctx, uint32_t bound)
{
    uint32_t *s = ctx;
    if (!s || bound == 0) return 0;
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    if (*s == 0) *s = 0x6D2B79F5u;
    return *s % bound;
}

/* ---- ARC-22 (audit #5): pausable journey — see travel.h ------------------ */

int arc_travel_journey_begin(arc_travel_journey *jn, const arc_travel_table *t,
                             int32_t src_tx, int32_t src_ty,
                             int32_t dest_index, const arc_travel_clock *clk,
                             int32_t fatigue, int32_t max_fatigue,
                             uint32_t seed)
{
    if (!jn) return -1;
    memset(jn, 0, sizeof *jn); /* every -1 path returns a zeroed journey */
    /* Same argument gates as arc_travel_exec (identical order), and the
     * same unsupported-route gate — a journey that begins can finish. */
    if (!arc_travel_table_ok(t) || !clk) return -1;
    if (dest_index < 0 || dest_index >= t->count) return -1;
    if (clk->day < 0 || clk->hour < 0 || clk->hour > 23 ||
        clk->minute < 0 || clk->minute > 59) return -1;
    if (fatigue < 0 || max_fatigue < 1) return -1;
    const arc_travel_dest *d = &t->dests[dest_index];
    if (!arc_travel_dest_ok(d)) return -1;
    int64_t dist = arc_travel_chebyshev(src_tx, src_ty, d->tx, d->ty);
    if (dist > ARC_TRAVEL_MAX_DISTANCE) return -1;

    jn->table = *t;
    jn->dest_index = dest_index;
    jn->clk_start = *clk;
    jn->fatigue_start = fatigue;
    jn->max_fatigue = max_fatigue;
    jn->distance = dist;
    jn->rng_state = seed ? seed : 1u;
    jn->enc_ud.region = d->region;
    jn->enc_ud.danger = d->danger;
    jn->state = ARC_TRAVEL_J_ARRIVED; /* zero-distance: nothing to run */
    if (dist == 0) return 0;

    jn->seg = (int32_t)dist;
    for (int64_t c = ARC_TRAVEL_CHECK_SPAN;
         c <= dist && jn->ncheck < ARC_TRAVEL_MAX_CHECKS;
         c += ARC_TRAVEL_CHECK_SPAN) {
        jn->checks[jn->ncheck++] = c;
    }
    /* The cfg (copied into jn->j by start) points at jn's OWN members —
     * stable for the lifetime of the caller-owned journey, paused or not. */
    arc_wm_journey_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.segments = &jn->seg;
    cfg.nseg = 1;
    cfg.rate_num = ARC_TRAVEL_RATE_NUM;
    cfg.rate_den = ARC_TRAVEL_RATE_DEN;
    cfg.checks = jn->checks;
    cfg.ncheck = jn->ncheck;
    cfg.events = NULL;
    cfg.nevent = 0;
    cfg.trigger_bound = ARC_TRAVEL_TRIGGER_BOUND;
    cfg.enc.resolve = arc_travel_enc_resolve;
    cfg.enc.ud = &jn->enc_ud;
    cfg.rng.draw = arc_travel_rng_draw;
    cfg.rng.ctx = &jn->rng_state;
    if (arc_wm_journey_start(&jn->j, &cfg) != ARC_WM_OK) {
        memset(jn, 0, sizeof *jn);
        return -1;
    }
    jn->state = ARC_TRAVEL_J_RUNNING;
    return 0;
}

int arc_travel_journey_advance(arc_travel_journey *jn)
{
    if (!jn || jn->state != ARC_TRAVEL_J_RUNNING) {
        return ARC_TRAVEL_J_FAILED;
    }
    for (;;) {
        arc_wm_advance_result ar;
        arc_wm_status rc = arc_wm_travel_advance(
            &jn->j, ARC_TRAVEL_ADVANCE_CHUNK, &ar);
        if (rc != ARC_WM_OK) {
            jn->state = ARC_TRAVEL_J_FAILED;
            return ARC_TRAVEL_J_FAILED;
        }
        if (ar == ARC_WM_ADV_ENCOUNTER) {
            /* The journey SUSPENDS here (ARC-22): no auto-resume, no flat
             * time charge — the host plays the transition and calls
             * arc_travel_journey_resolve. Ids are logged at trigger time,
             * in trigger order (same log as the headless exec policy). */
            jn->enc_total++; /* uncapped: costs scale with EVERY trigger,
                              * never the id cap */
            if (jn->enc_count < ARC_TRAVEL_MAX_ENC) {
                jn->enc_ids[jn->enc_count++] = jn->j.enc_selected;
            }
            jn->cur_enc_id = jn->j.enc_selected;
            jn->state = ARC_TRAVEL_J_ENCOUNTER;
            return ARC_TRAVEL_J_ENCOUNTER;
        }
        if (ar == ARC_WM_ADV_ARRIVED) {
            jn->state = ARC_TRAVEL_J_ARRIVED;
            return ARC_TRAVEL_J_ARRIVED;
        }
    }
}

int arc_travel_journey_resolve(arc_travel_journey *jn,
                               arc_travel_enc_outcome outcome)
{
    if (!jn || jn->state != ARC_TRAVEL_J_ENCOUNTER) return -1;
    if (outcome == ARC_TRAVEL_ENC_FOUGHT) {
        jn->enc_stop_minutes += ARC_TRAVEL_ENC_MINUTES;
        jn->enc_fought++;
    } else if (outcome == ARC_TRAVEL_ENC_FLED) {
        jn->enc_stop_minutes += ARC_TRAVEL_ENC_FLEE_MINUTES;
        jn->enc_fled++;
    } else {
        return -1;
    }
    if (arc_wm_travel_resume(&jn->j) != ARC_WM_OK) {
        jn->state = ARC_TRAVEL_J_FAILED;
        return -1;
    }
    jn->cur_enc_id = 0;
    jn->state = ARC_TRAVEL_J_RUNNING;
    return 0;
}

/* ---- ARC-31 (audit #5): encounter confrontation roster -------------------- */

/* Fixed adjacent spawn ring around the party leader (port-authored, named):
 * melee-reach offsets so the ambush opens in weapon range on both sides. */
static const int32_t k_arc_travel_enc_ring[8][2] = {
    { 2, 0}, {-2, 1}, { 1, -2}, {-1, 2},
    { 3, 1}, {-3, -1}, { 2, -2}, {-2, 2}
};

int arc_travel_encounter_roster(const arc_travel_journey *jn,
                                const int32_t *proto_pool, size_t pool_n,
                                arc_travel_enc_spawn *out, size_t max_n,
                                size_t *out_n)
{
    if (!jn || !out || !out_n || jn->state != ARC_TRAVEL_J_ENCOUNTER) return -1;
    if (!proto_pool || pool_n == 0 || max_n == 0) return -1;
    if (pool_n > 0x7FFFFFFFu) return -1; /* keep (uint32_t)pool_n (the modulo
                                          * divisor) nonzero — no truncation
                                          * of a 64-bit size_t pool count   */
    for (size_t i = 0; i < pool_n; i++) {
        if (proto_pool[i] <= 0) return -1; /* fail-closed: no junk pool */
    }
    /* Foe count from the danger band: 1..4 (danger 0..3), additionally
     * capped by the caller's bound and the fixed spawn ring. The capacity
     * is clamped in the size_t domain FIRST (an unchecked (int32_t) cast of
     * a huge max_n could narrow negative and report a bogus roster size). */
    size_t cap = (max_n < 8u) ? max_n : 8u;
    int32_t want = 1 + jn->enc_ud.danger;
    if ((size_t)want > cap) want = (int32_t)cap;
    /* Deterministic picks from a LOCAL seed: the live journey RNG stream is
     * not consumed (subsequent encounter rolls are unchanged); xorshift32
     * with accepted modulo bias — the same worldmap.h §4 synthetic-policy
     * discipline as arc_travel_rng_draw. */
    uint32_t s = jn->rng_state ^ ((uint32_t)jn->cur_enc_id * 0x9E3779B9u);
    if (s == 0u) s = 0x6D2B79F5u;
    memset(out, 0, max_n * sizeof *out);
    for (int32_t i = 0; i < want; i++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        if (s == 0u) s = 0x6D2B79F5u;
        out[i].proto_num = proto_pool[s % (uint32_t)pool_n];
        out[i].dx = k_arc_travel_enc_ring[i][0];
        out[i].dy = k_arc_travel_enc_ring[i][1];
    }
    *out_n = (size_t)want;
    return 0;
}

int arc_travel_table_is_default(const arc_travel_table *t)
{
    if (!t) return 0;
    arc_travel_table d;
    arc_travel_table_default(&d);
    if (t->count != d.count) return 0;
    return memcmp(t, &d, sizeof d) == 0 ? 1 : 0;
}

int arc_travel_journey_finish(arc_travel_journey *jn, arc_travel_result *out)
{
    if (!jn || !out || jn->state != ARC_TRAVEL_J_ARRIVED) return -1;
    memset(out, 0, sizeof *out);
    out->arrival_index = jn->dest_index;
    out->distance = jn->distance;
    out->travel_minutes = jn->j.minutes;
    out->encounter_minutes = jn->enc_stop_minutes;
    out->encounter_count = jn->enc_count;
    out->encounter_total = jn->enc_total;
    out->encounter_fought = jn->enc_fought;
    out->encounter_fled = jn->enc_fled;
    memcpy(out->encounter_ids, jn->enc_ids, sizeof out->encounter_ids);

    /* Every triggered encounter has a mechanical consequence (pre-commit
     * gate): the party stops to resolve it — the delay advances the clock
     * and its extra road hours fatigue the party through the same
     * rest-cycle math below. An encounter is never a mere log line; since
     * ARC-22 the stop cost is the CHOSEN resolution's (fought/fled), not a
     * flat auto-charge. */
    /* Fatigue per full travel hour (movement + encounter stops); whenever a
     * charge would drop it below 0 — including on the journey's final hour
     * (exhaustion camps en route, the pre-ARC-11 semantics) — a camp rest
     * is inserted (rest minutes, +ARC_TRAVEL_REST_FATIGUE, capped at max).
     * Computed over whole rest CYCLES (hours until the next forced rest),
     * not hour-by-hour: every supported journey finishes exactly — the
     * ARC_TRAVEL_MAX_DISTANCE bound (plus the bounded encounter stops)
     * keeps the cycle count (~= rest count + 1, < 40) below any cap. */
    int32_t fat = jn->fatigue_start;
    int64_t rest_minutes = 0; /* locals: finish stays idempotent — a repeat
                               * call must never accumulate rests (hook r1) */
    int32_t rest_count = 0;
    int64_t hours = (jn->j.minutes + jn->enc_stop_minutes) / 60;
    while (hours > 0) {
        int64_t h_cycle = (int64_t)(fat / ARC_TRAVEL_FATIGUE_PER_HOUR) + 1;
        if (h_cycle > hours) h_cycle = hours;
        fat -= (int32_t)(h_cycle * ARC_TRAVEL_FATIGUE_PER_HOUR);
        hours -= h_cycle;
        if (fat < 0) {
            fat += ARC_TRAVEL_REST_FATIGUE;
            if (fat > jn->max_fatigue) fat = jn->max_fatigue;
            rest_minutes += ARC_TRAVEL_REST_MINUTES;
            rest_count++;
        }
        if (hours <= 0) break;
    }
    if (fat < 0) fat = 0; /* unreachable (rest heals to >= 0), belt-and-braces */
    jn->rest_minutes = rest_minutes; /* mirror (assigned, never accumulated) */
    jn->rest_count = rest_count;
    out->rest_minutes = rest_minutes;
    out->rest_count = rest_count;
    out->fatigue_after = fat;
    out->fatigue_cost = jn->fatigue_start - fat;

    out->arrival = jn->clk_start;
    arc_travel_clock_advance(&out->arrival, out->travel_minutes +
                                                 out->encounter_minutes +
                                                 out->rest_minutes);
    return 0;
}

/* Headless compat: run to the end, auto-resolving every encounter by
 * fighting (ARC-11 semantics — identical results to the pre-ARC-22 exec). */
int arc_travel_exec(const arc_travel_table *t, int32_t src_tx, int32_t src_ty,
                    int32_t dest_index, const arc_travel_clock *clk,
                    int32_t fatigue, int32_t max_fatigue, uint32_t seed,
                    arc_travel_result *out)
{
    arc_travel_journey jn;
    if (arc_travel_journey_begin(&jn, t, src_tx, src_ty, dest_index, clk,
                                 fatigue, max_fatigue, seed) != 0) {
        return -1;
    }
    /* A zero-distance route begins ARRIVED — the loop body never runs. */
    while (jn.state == ARC_TRAVEL_J_RUNNING) {
        int rs = arc_travel_journey_advance(&jn);
        if (rs == ARC_TRAVEL_J_FAILED) return -1;
        if (rs == ARC_TRAVEL_J_ENCOUNTER) {
            if (arc_travel_journey_resolve(&jn, ARC_TRAVEL_ENC_FOUGHT) != 0) {
                return -1;
            }
        }
    }
    return arc_travel_journey_finish(&jn, out);
}

/* ============================ 5. Map-state persistence =================== */

void arc_travel_mob_store_reset(arc_travel_mob_store *s)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
}

void arc_travel_mob_store_forget_oldest(arc_travel_mob_store *s)
{
    if (!s || s->count <= 0) return;
    s->count--;
    memmove(s->recs, s->recs + 1, (size_t)s->count * sizeof s->recs[0]);
}

int arc_travel_mob_store_upsert(arc_travel_mob_store *s, int32_t aid,
                                int32_t tx, int32_t ty, int8_t hp,
                                uint8_t looted)
{
    if (!s) return -1;
    for (int32_t i = 0; i < s->count; i++) {
        if (s->recs[i].aid == aid && s->recs[i].tx == tx &&
            s->recs[i].ty == ty) {
            /* update in place AND move to the most-recent position: the
             * save window (newest N) and forget_oldest follow UPDATE
             * recency, so a freshly killed/looted mob is never truncated
             * out of a bounded save just because its record is old
             * (pre-commit gate P2). */
            arc_travel_mob_rec rec = s->recs[i];
            rec.hp = hp;
            rec.looted = looted;
            memmove(&s->recs[i], &s->recs[i + 1],
                    (size_t)(s->count - 1 - i) * sizeof s->recs[0]);
            s->recs[s->count - 1] = rec;
            return 0;
        }
    }
    if (s->count >= ARC_TRAVEL_MOB_MAX) return -1;
    s->recs[s->count].aid = aid;
    s->recs[s->count].tx = tx;
    s->recs[s->count].ty = ty;
    s->recs[s->count].hp = hp;
    s->recs[s->count].looted = looted;
    s->count++;
    return 0;
}

const arc_travel_mob_rec *arc_travel_mob_store_find(
    const arc_travel_mob_store *s, int32_t aid, int32_t tx, int32_t ty)
{
    if (!s) return NULL;
    for (int32_t i = 0; i < s->count; i++) {
        if (s->recs[i].aid == aid && s->recs[i].tx == tx &&
            s->recs[i].ty == ty) {
            return &s->recs[i];
        }
    }
    return NULL;
}
