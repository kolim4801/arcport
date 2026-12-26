/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARC-11 data-driven world travel (audit #5).
 *
 * Pure, deterministic, integer-only rules module for the host's world-travel
 * flow (src/main.c game_travel_world_map): destinations come from a DATA
 * TABLE (built-in port-authored defaults, replaceable/extendable at runtime
 * via arc_travel_table_parse — never a hardcoded array in the flow), travel
 * time is distance-based game-clock advancement with fatigue/rest rules
 * (worldmap.md §3 discipline: the rate is a named injected constant, original
 * travel rates are UNVERIFIED), random encounters are wired through the real
 * arc_wm journey pipeline (worldmap.h §4: resolve -> trigger draw -> pick,
 * chance/region/danger driven), and map state is preserved byte-for-byte
 * across a travel (capture/restore snapshots — no HP/loot reset).
 *
 * Contract: no float (D-026), no heap (all storage caller-owned), no abort —
 * every entry point validates inputs and returns 0 / -1 without mutating
 * caller state on error. Integer-only => byte-identical determinism on
 * x86_64/aarch64; see tests/test_travel.c.
 */
#ifndef ARCPORT_GAME_TRAVEL_H
#define ARCPORT_GAME_TRAVEL_H

#include <stdint.h>
#include <stddef.h>

#include "worldmap.h" /* ARC-22: pausable journey embeds arc_wm_journey */

/* ---- bounds (§8-style: bound every count) -------------------------------- */
#define ARC_TRAVEL_MAX_DESTS  32
#define ARC_TRAVEL_MAX_ENC    64
#define ARC_TRAVEL_MAX_RESTS  64
#define ARC_TRAVEL_MAX_CHECKS 256
/* Parsed table coordinates and journey distances are bounded so that every
 * derived quantity (minutes, hours, rests <= ARC_TRAVEL_MAX_RESTS, checks <=
 * ARC_TRAVEL_MAX_CHECKS) fits its field without silent truncation: with
 * |coord| <= 500000 the Chebyshev distance is <= 1000000 units, i.e. at most
 * 30000 game minutes = 500 travel hours => <= 34 camp rests and <= 200
 * encounter checks — both inside their caps, so plan == exec exactly. */
#define ARC_TRAVEL_COORD_MAX     500000
#define ARC_TRAVEL_MAX_DISTANCE  1000000
#define ARC_TRAVEL_REGION_MAX    10000
#define ARC_TRAVEL_MOB_MAX       4096

/* Speed as a percentage of normal. Road/plains (0) and unknown kinds use
 * 100, forest/hills (1) use 75, mountains/swamp (2) use 50, and water/coast
 * (3) uses 35. */
int32_t arc_travel_terrain_speed_pct(int32_t terrain_kind);

/* Clamp rank to 0..20 and danger to 0..10. Avoidance succeeds when the
 * supplied roll modulo 100 is below rank * 8 - danger * 10, bounded to
 * 0..90 percent. Rank zero always fails. Returns 1 on success, 0 otherwise. */
int arc_travel_try_avoid_encounter(int32_t outdoorsman_rank, int32_t danger,
                                  uint32_t roll_0_99);

/* ============================ 1. Destination table ======================= */

/* One travel destination. Clean-room port-authored data (names/coordinates
 * are the port's own six start-world waypoints, previously hardcoded in the
 * host flow); `region` and `danger` feed the encounter table resolver
 * (region selects the candidate id band, danger 0..3 scales both the trigger
 * threshold and the candidate weights). */
typedef struct {
    int32_t id;            /* stable destination id (1..N in the default table)*/
    char    name[32];      /* display name (also used for location matching)   */
    int32_t tx, ty;        /* world arrival tile                               */
    int32_t pin_dx, pin_dy;/* world-map modal pin offset (click hit-testing)   */
    int32_t region;        /* encounter region key (candidate id band)         */
    int32_t danger;        /* 0..3 danger rating                               */
} arc_travel_dest;

typedef struct {
    arc_travel_dest dests[ARC_TRAVEL_MAX_DESTS];
    int32_t         count; /* 0 .. ARC_TRAVEL_MAX_DESTS                        */
} arc_travel_table;

/* Fill `t` with the built-in port-authored default table (6 destinations). */
void arc_travel_table_default(arc_travel_table *t);

/* Parse a port-side text data table into `t` (replaces its contents).
 * One destination per line: `name|tx|ty|pin_dx|pin_dy|region|danger`; blank
 * lines and lines starting with '#' are skipped; ids are assigned 1..N in
 * file order. Numeric fields are range-checked (|tx|,|ty|,|pin_dx|,|pin_dy|
 * <= ARC_TRAVEL_COORD_MAX, region <= ARC_TRAVEL_REGION_MAX, danger 0..3) via
 * defined strtoll semantics — out-of-range or malformed input is rejected.
 * Returns the parsed count, or -1 on a malformed line / out-of-range field /
 * too many entries (t->count is then 0; no partial table is kept). Never
 * reads game data files — the caller owns the text source. */
int arc_travel_table_parse(arc_travel_table *t, const char *text);

/* Bound on a raw VFS table buffer accepted by arc_travel_table_load_buf
 * (32 destinations * ~60 text chars + slack; anything larger is rejected —
 * the fail-closed default table needs no text storage at all). */
#define ARC_TRAVEL_TABLE_TEXT_MAX 8192

/* ARC-22 (audit #5): PRODUCTION fail-closed table loader — the host reads a
 * port-authored rule table (`rules\travel.mes`, one parse-format line per
 * destination) from the VFS and feeds the raw buffer here. `t` is FIRST
 * filled with the built-in defaults; a NULL/empty buffer, embedded NUL, an
 * oversized input or ANY parse error keeps those defaults (ARC-21 rule-
 * loader style: real data only where the whole table is valid, synthetic
 * fallback everywhere else — the host never plays on a half-parsed table).
 * Returns the destination count now in force (>= 1), or -1 only on a NULL
 * `t` (in which case nothing is written). */
int arc_travel_table_load_buf(arc_travel_table *t, const char *buf,
                              size_t len);

/* ARC-31: load_buf with an EXPLICIT adoption verdict — `*adopted` is set to
 * 1 only when the whole buffer parsed and replaced the defaults (a valid
 * overlay whose values happen to equal the compiled defaults still counts
 * as ADOPTED; callers must not derive adoption from a value diff). NULL
 * `adopted` behaves exactly like arc_travel_table_load_buf. */
int arc_travel_table_load_buf_adopted(arc_travel_table *t, const char *buf,
                                      size_t len, int *adopted);

/* Destination by index [0, count), or NULL. */
const arc_travel_dest *arc_travel_table_at(const arc_travel_table *t,
                                           int32_t index);

/* ============================ 2. Clock / time ============================ */

typedef struct {
    int32_t day;    /* >= 0                                              */
    int32_t hour;   /* 0..23                                             */
    int32_t minute; /* 0..59                                             */
} arc_travel_clock;

/* Advance `c` by `minutes` game minutes (day/hour/minute rollover). */
void arc_travel_clock_advance(arc_travel_clock *c, int64_t minutes);

/* Deterministic journey seed for (clock, destination) — stable formula so a
 * given departure time always produces the same encounter sequence. */
uint32_t arc_travel_seed_for(const arc_travel_clock *c, int32_t dest_index);

/* ============================ 3. Plan (no RNG) =========================== */

/* Cost preview for the world-map UI (no RNG draws, no encounter rolls). */
typedef struct {
    int32_t dest_index;
    int64_t distance;   /* Chebyshev distance in world units              */
    int64_t minutes;    /* pure travel time in game minutes (no rests)    */
    int32_t days, hours, mins; /* breakdown of `minutes`                  */
    int32_t checks;     /* encounter check boundaries on the route        */
    int32_t region, danger;
} arc_travel_plan;

/* Plan a journey from (src_tx, src_ty) to table index `dest_index`.
 * Returns 0 on success, -1 on bad args or an unsupported route (Chebyshev
 * distance > ARC_TRAVEL_MAX_DISTANCE — identical gate to arc_travel_exec, so
 * the preview never promises a journey the executor would reject). */
int arc_travel_plan_for(const arc_travel_table *t, int32_t src_tx,
                        int32_t src_ty, int32_t dest_index,
                        arc_travel_plan *out);

/* ============================ 4. Travel execution ======================== */

/* Full journey result. Encounter ids come from the arc_wm pipeline pick. */
typedef struct {
    int64_t  distance;
    int64_t  travel_minutes;  /* pure travel time charged (excl. rests)    */
    int64_t  rest_minutes;    /* forced camp-rest time                     */
    int64_t  encounter_minutes; /* stop cost of ALL triggered encounters */
    int32_t  encounter_ids[ARC_TRAVEL_MAX_ENC];
    int32_t  encounter_count;   /* ids recorded (capped at MAX_ENC)       */
    int32_t  encounter_total;   /* ALL triggers (uncapped — costs scale
                                 * with every encounter, never the cap)  */
    int32_t  rest_count;
    int32_t  encounter_fought; /* ARC-22: encounters resolved by fighting */
    int32_t  encounter_fled;   /* ARC-22: encounters resolved by fleeing   */
    int32_t  fatigue_after;
    int32_t  fatigue_cost;    /* fatigue - fatigue_after (may be < 0 when a
                               * camp rest healed more than the road cost) */
    arc_travel_clock arrival; /* clock after travel + encounters + rests   */
    int32_t  arrival_index;
} arc_travel_result;

/* Execute the journey from (src_tx, src_ty) to `dest_index`:
 *  - distance = Chebyshev(|dx|, |dy|) in world units;
 *  - one encounter check boundary every ARC_TRAVEL_CHECK_SPAN units, rolled
 *    through the real arc_wm journey pipeline (region/danger table, injected
 *    deterministic RNG backed by `seed`); every TRIGGERED encounter has a
 *    mechanical consequence: the party stops to resolve it (delay minutes
 *    and the fatigue of those extra road hours) before travel resumes
 *    (worldmap.md §4 semantics — an encounter is never a no-op log line);
 *  - fatigue is charged per full travel hour; whenever a charge would drop
 *    it below 0 — including on the journey's final hour — a camp rest is
 *    inserted (rest minutes + fatigue recovery), computed in closed form
 *    over rest cycles so every supported journey completes exactly (no
 *    silent rest cap; the ARC_TRAVEL_MAX_DISTANCE bound keeps rest_count
 *    <= 35 < ARC_TRAVEL_MAX_RESTS);
 *  - the clock is advanced by travel + rest minutes.
 * Returns 0 on success, -1 on bad args or distance >
 * ARC_TRAVEL_MAX_DISTANCE (the same gate as arc_travel_plan_for). Determin-
 * istic: identical inputs (table, src, seed, clock, fatigue) => identical
 * outputs. */
int arc_travel_exec(const arc_travel_table *t, int32_t src_tx, int32_t src_ty,
                    int32_t dest_index, const arc_travel_clock *clk,
                    int32_t fatigue, int32_t max_fatigue, uint32_t seed,
                    arc_travel_result *out);

/* ---- ARC-22 (audit #5): PAUSABLE journey (playable encounter transition) --
 *
 * arc_travel_exec runs a journey to the end and auto-resolves every
 * triggered encounter (headless policy: stop ARC_TRAVEL_ENC_MINUTES each).
 * The playable host flow instead drives the SAME pipeline stepwise: a
 * triggered encounter SUSPENDS the journey (state below), the host plays
 * the transition (combat / perceivable encounter), and only the chosen
 * resolution resumes travel — the journey never advances while paused. */

typedef enum {
    ARC_TRAVEL_ENC_FOUGHT = 0, /* stand and fight: short stop, then resume */
    ARC_TRAVEL_ENC_FLED   = 1  /* break off: longer off-road detour         */
} arc_travel_enc_outcome;

typedef enum {
    ARC_TRAVEL_J_FAILED    = -1, /* wm pipeline error (terminal)           */
    ARC_TRAVEL_J_RUNNING   =  0, /* underway                              */
    ARC_TRAVEL_J_ENCOUNTER =  1, /* suspended at a trigger (resolve next)  */
    ARC_TRAVEL_J_ARRIVED   =  2  /* destination reached (finish next)      */
} arc_travel_j_state;

/* Encounter table resolver context (region/danger of the destination band,
 * ARC-11 semantics; lives inside the journey so the embedded arc_wm
 * journey's hooks stay valid for the whole paused journey). */
typedef struct {
    int32_t          region, danger;
    arc_wm_candidate cands[4];
} arc_travel_enc_ud;

/* Caller-owned paused journey (no heap). The table is COPIED, so the host
 * may swap its live table while a journey is suspended. Validation mirrors
 * arc_travel_exec exactly (same distance/argument gates, same deterministic
 * seed handling), so a journey that begins can always finish. */
typedef struct {
    arc_travel_table   table;      /* validated copy of the host table     */
    int32_t            dest_index;
    arc_travel_clock   clk_start;
    int32_t            fatigue_start;
    int32_t            max_fatigue;
    uint32_t           rng_state;
    int32_t            seg;        /* single-segment route (as ARC-11)     */
    int64_t            checks[ARC_TRAVEL_MAX_CHECKS];
    int32_t            ncheck;
    arc_travel_enc_ud  enc_ud;
    arc_wm_journey     j;          /* live pipeline (cfg points into *this) */
    int                state;      /* arc_travel_j_state                   */
    int64_t            distance;
    int32_t            cur_enc_id; /* pending encounter id (ENCOUNTER)     */
    int32_t            enc_total;
    int32_t            enc_count;
    int32_t            enc_ids[ARC_TRAVEL_MAX_ENC];
    int64_t            enc_stop_minutes;
    int32_t            enc_fought, enc_fled;
    int64_t            rest_minutes;
    int32_t            rest_count;
} arc_travel_journey;

/* Validate and start (or instantly complete, for distance 0) a journey.
 * Same gates as arc_travel_exec; returns 0 (jn->state is RUNNING, or
 * ARRIVED for a zero-distance route), or -1 on bad args / an unsupported
 * route (jn is then zeroed — no partial state). */
int arc_travel_journey_begin(arc_travel_journey *jn, const arc_travel_table *t,
                             int32_t src_tx, int32_t src_ty,
                             int32_t dest_index, const arc_travel_clock *clk,
                             int32_t fatigue, int32_t max_fatigue,
                             uint32_t seed);

/* Advance a RUNNING journey (chunked like arc_travel_exec) up to the next
 * stop: returns ARC_TRAVEL_J_ENCOUNTER (journey suspended at a triggered
 * encounter — jn->cur_enc_id and the id log were recorded) or
 * ARC_TRAVEL_J_ARRIVED. Returns ARC_TRAVEL_J_FAILED (terminal) on a
 * pipeline error. Any other prior state is rejected with FAILED. */
int arc_travel_journey_advance(arc_travel_journey *jn);

/* Resolve a suspended encounter and RESUME travel: FOUGHT charges
 * ARC_TRAVEL_ENC_MINUTES stop time, FLED charges the longer
 * ARC_TRAVEL_ENC_FLEE_MINUTES detour. Only legal in the ENCOUNTER state;
 * returns 0 (state RUNNING again) or -1 (bad args / pipeline error, then
 * terminal FAILED). */
int arc_travel_journey_resolve(arc_travel_journey *jn,
                               arc_travel_enc_outcome outcome);

/* Finish an ARRIVED journey into `out` (fatigue/rest closed form, clock,
 * encounter log — arc_travel_exec's exact arithmetic; encounter_minutes is
 * the sum of the CHOSEN resolutions, so fought/fled journeys cost what was
 * played, not a flat per-encounter charge). Returns 0, or -1 on bad args /
 * a non-ARRIVED state (out untouched). */
int arc_travel_journey_finish(arc_travel_journey *jn, arc_travel_result *out);

/* ---- ARC-31 (audit #5): encounter CONFRONTATION roster --------------------
 *
 * The host must not resolve a triggered "fight" choice abstractly: it builds
 * a live confrontation from the destination's region/danger band and the
 * hostile protos the loaded map window can actually field, and the COMBAT
 * outcome (all foes down vs. break-off/overrun) resolves the journey. This
 * builder is the deterministic, unit-tested core of that transition. */

typedef struct {
    int32_t proto_num;  /* .pro gameplay stats to field (host resolves art)  */
    int32_t dx, dy;     /* spawn offset from the party leader tile           */
} arc_travel_enc_spawn;

/* Build the foe roster for the journey's CURRENT pending encounter (state
 * ENCOUNTER): foe count scales with the destination danger band (1 + danger,
 * capped at max_n and at the fixed 8-offset spawn ring), protos are drawn
 * deterministically from `proto_pool` using a LOCAL seed derived from the
 * journey RNG state and the pending encounter id (the live journey RNG
 * stream is NOT consumed — subsequent encounter rolls are unchanged), and
 * spawn offsets come from the fixed adjacent ring. Returns 0 with *out_n
 * entries in `out`, or -1 on bad args / a NULL-or-empty pool / a non-
 * positive pool entry (fail-closed: the host must then show its documented
 * VISIBLE fallback — never a silent fake fight). */
int arc_travel_encounter_roster(const arc_travel_journey *jn,
                                const int32_t *proto_pool, size_t pool_n,
                                arc_travel_enc_spawn *out, size_t max_n,
                                size_t *out_n);

/* ARC-31: TRUE when `t` is byte-identical to the compiled default table —
 * the host uses this to surface a VISIBLE fail-closed fallback ("compiled
 * defaults in force") instead of silently playing the 6 defaults. Returns 0
 * on a NULL `t` or any adopted/modified table. */
int arc_travel_table_is_default(const arc_travel_table *t);

/* ============================ 5. Map-state persistence =================== */

/* ARC-11 persistence invariant: travelling never resets mob HP or loot.
 * State is keyed by STABLE MOB IDENTITY — the mob's original art id plus its
 * origin tile from the map data — never by the load-window index: the reload
 * re-filters the mob list around the new destination, so index-keyed state
 * would land on entirely unrelated mobs (and returning would lose it). */
typedef struct {
    int32_t aid, tx, ty; /* identity: original art id + origin tile          */
    int8_t  hp;          /* preserved HP (0 = dead stays dead)               */
    uint8_t looted;      /* preserved loot flag (looted stays looted)        */
} arc_travel_mob_rec;

typedef struct {
    arc_travel_mob_rec recs[ARC_TRAVEL_MOB_MAX];
    int32_t            count; /* 0 .. ARC_TRAVEL_MOB_MAX                     */
} arc_travel_mob_store;

/* Forget all records. */
void arc_travel_mob_store_reset(arc_travel_mob_store *s);

/* Forget the OLDEST record (defined eviction when the store is full — the
 * host retries its upsert afterwards, so capacity exhaustion never loses
 * state silently). No-op on an empty store. */
void arc_travel_mob_store_forget_oldest(arc_travel_mob_store *s);

/* Insert or update the record for identity (aid, tx, ty). An update moves
 * the record to the most-recent position (save windows and eviction follow
 * UPDATE recency). Returns 0 on success, -1 on bad args / store full
 * (existing state is kept). */
int arc_travel_mob_store_upsert(arc_travel_mob_store *s, int32_t aid,
                                int32_t tx, int32_t ty, int8_t hp,
                                uint8_t looted);

/* Record for identity (aid, tx, ty), or NULL when this mob was never
 * registered (first visit — the host applies first-load defaults). */
const arc_travel_mob_rec *arc_travel_mob_store_find(
    const arc_travel_mob_store *s, int32_t aid, int32_t tx, int32_t ty);

#endif /* ARCPORT_GAME_TRAVEL_H */
