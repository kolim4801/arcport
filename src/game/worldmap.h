/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-18 world-map travel core (B-087).
 *
 * A pure, deterministic, integer-only rules module for the world-map subsystem:
 * the area/map graph + known-location (discovery) state (docs/spec/worldmap.md
 * §1), the travel distance→time charge with a rational rate and a carried
 * remainder (§3), the random-encounter trigger/table/pick pipeline in the exact
 * order the spec pins (§4), the AntiTeleport policy interface (§5), the staged
 * area transition through SA-10/SA-17/SA-12 hooks (§6, T-WM-8), the co-op
 * P1-ownership gate on the travel UI (§7), and the self-describing
 * route/discovery/encounter persistence serializer for the SA-17 save layer
 * (§9, T-WM-9).
 *
 * This is a *rules* module, not a data loader. Every original table schema,
 * travel rate, encounter model, transition order, save offset and teleport
 * policy is UNVERIFIED (spec §10, spikes S18a–S18i → B-077; save offsets also
 * B-070; jump points B-061). Each such fact is isolated behind a named
 * constant, a hook (function pointer) or an injected value with a comment
 * citing its spike; the module never parses a game file, never links `arcmap`
 * or `arcfmt` (stays libc-only), and never invents a schema or vanilla save
 * offset. Deterministic RNG is injected (arc_wm_rng); the production generator
 * and real table source stay behind the hooks (S18e/S18f).
 *
 * Contract: no float (D-026), no heap (all storage caller-owned), no abort —
 * every entry point validates its inputs and returns an arc_wm_status code with
 * no state mutation on error (§11). All arithmetic that can overflow is checked
 * in 64-bit and rejected. Determinism is byte-identical across x86_64/aarch64
 * by construction (integer-only); see §9/§12 and tests/test_worldmap.c.
 */
#ifndef ARCPORT_GAME_WORLDMAP_H
#define ARCPORT_GAME_WORLDMAP_H

#include <stdint.h>
#include <stddef.h>

/* ---- status codes (never abort; no mutation on error, §11) -------------- */
typedef enum {
    ARC_WM_OK          =  0,
    ARC_WM_EINVAL      = -1,  /* NULL / bad argument                            */
    ARC_WM_ERANGE      = -2,  /* out-of-range field or checked-overflow reject  */
    ARC_WM_ENOTFOUND   = -3,  /* unknown area/target id                         */
    ARC_WM_EBLOCKED    = -4,  /* selection/teleport denied by the active policy */
    ARC_WM_ESTATE      = -5,  /* operation illegal in the current travel state  */
    ARC_WM_EUNSUPPORTED= -6,  /* schema/table source unresolved (§2/§4/§5): the *
                               * caller must not invent compatibility. No RNG   *
                               * draw, no move, no save write happens.          */
} arc_wm_status;

const char *arc_wm_strerror(int code);

/* Sentinels for "no current area / map". INT32_MIN is never a valid id. */
#define ARC_WM_NO_AREA  ((int32_t)(-2147483647-1))
#define ARC_WM_NO_MAP   ((int32_t)(-2147483647-1))

/* Hard bounds on caller-supplied table sizes (§8: bound counts at load time).
 * Generous but finite so a malformed adapter output is rejected, not trusted. */
#define ARC_WM_MAX_AREAS      4096
#define ARC_WM_MAX_SEGMENTS   4096
#define ARC_WM_MAX_CHECKS     4096
#define ARC_WM_MAX_EVENTS     4096
#define ARC_WM_MAX_CANDIDATES 1024
#define ARC_WM_MAX_DENYSET    4096

/* ============================ 1. Graph / discovery ====================== */

/* One world-map area (§1). Fields and their units are UNVERIFIED → S18a; the
 * port keeps logical area ids DISTINCT from local map ids and does not assume
 * one area == one map nor that world positions use local tile LOCATION units. */
typedef struct {
    int32_t        id;     /* logical world-map area id (NOT a local map id)    */
    int32_t        wx, wy; /* world position; units UNVERIFIED → S18a           */
    const int32_t *maps;   /* referenced local map ids (may be NULL if nmaps==0)*/
    int32_t        nmaps;  /* count of `maps` (>= 0)                            */
} arc_wm_area;

/* Known-target selection policy (§1). The default permits selecting any defined
 * area: the spec forbids rejecting unknown coordinates/waypoints as incompatible
 * until S18a/S18b resolve. KNOWN_ONLY is the *fixture* restriction (S18b) — a
 * provisional policy, not an asserted original rule. */
typedef enum {
    ARC_WM_SELECT_ANY        = 0, /* any defined area selectable (default)       */
    ARC_WM_SELECT_KNOWN_ONLY = 1  /* only discovered areas selectable (S18b)     */
} arc_wm_select_policy;

/* The area/map graph + per-area discovery state + current party place (§1).
 * `areas` and `known` are caller-owned; `known` is a bitset of at least
 * ceil(narea/8) bytes, one bit per area index (NOT per id). No heap. */
typedef struct {
    const arc_wm_area *areas;
    int32_t            narea;    /* 0 .. ARC_WM_MAX_AREAS                        */
    uint8_t           *known;    /* caller-owned discovery bitset (>= narea bits)*/
    int32_t            cur_area;  /* current area id, or ARC_WM_NO_AREA          */
    int32_t            cur_map;   /* current local map id, or ARC_WM_NO_MAP      */
} arc_wm_graph;

/* Validate `areas`/`narea` (ids distinct, counts in range) and zero the known
 * set. cur_area/cur_map are set to the sentinels. Returns ARC_WM_EINVAL/ERANGE
 * on a malformed table, leaving nothing partially initialised. */
arc_wm_status arc_wm_graph_init(arc_wm_graph *g, const arc_wm_area *areas,
                                int32_t narea, uint8_t *known_bitset);

/* Area index (0..narea-1) for an id, or -1 if not defined. O(n) linear scan;
 * tables are small and bounded (§8) so no index structure is built here. */
int32_t arc_wm_area_index(const arc_wm_graph *g, int32_t area_id);

/* Mark an area discovered. Idempotent (T-WM-1): marking twice is a no-op with
 * the same result. ARC_WM_ENOTFOUND if the id is not defined. */
arc_wm_status arc_wm_mark_known(arc_wm_graph *g, int32_t area_id);

/* 1 iff the area id is defined and discovered, else 0 (never aborts). */
int arc_wm_is_known(const arc_wm_graph *g, int32_t area_id);

/* May the party select `area_id` as a travel target under `policy`? OK if yes,
 * ENOTFOUND if undefined, EBLOCKED if KNOWN_ONLY and not discovered (T-WM-1). */
arc_wm_status arc_wm_can_select(const arc_wm_graph *g, int32_t area_id,
                                arc_wm_select_policy policy);

/* ============================ 2/4. Encounters =========================== */

/* Injected context keys for resolving the encounter table at a boundary (§4.3).
 * Which keys exist and how they index a table is UNVERIFIED → S18e; they are
 * passed opaquely to the resolve hook, never interpreted here. */
typedef struct {
    int32_t terrain, region, time_of_day, party;
} arc_wm_enc_ctx;

/* One encounter candidate (§4.4). `weight` must be >= 0; only strictly positive
 * eligible weights contribute to the pick total. Candidate ids/weights are data
 * from the resolve hook — never pinned here. */
typedef struct {
    int32_t id;
    int32_t weight;   /* >= 0; 0 or ineligible => not pickable                  */
    int     eligible; /* 0 => filtered out before the weight sum (§4.4)         */
} arc_wm_candidate;

/* The resolved encounter table for one boundary (output of the resolve hook).
 * `threshold` gates the trigger draw: triggered iff draw < threshold (§4.2),
 * 0..trigger_bound. The fixture uses threshold 25 and trigger_bound 100. */
typedef struct {
    int32_t                 threshold;
    const arc_wm_candidate *cands;
    int32_t                 ncand;   /* 0 .. ARC_WM_MAX_CANDIDATES              */
} arc_wm_enc_table;

/* Encounter table source hook (§2/§4). The ENTIRE roll pipeline is a provisional
 * synthetic policy (UNVERIFIED → S18e/S18f/S18g); this hook is the only data
 * seam. `resolve` fills *out for the given context and returns ARC_WM_OK, or
 * ARC_WM_EUNSUPPORTED if the table schema/source is unresolved — in which case
 * the roll aborts BEFORE any draw, move or save write (§4). When checks are
 * configured (ncheck > 0), a NULL `resolve` or ARC_WM_EUNSUPPORTED return aborts
 * with ARC_WM_EUNSUPPORTED before any state mutation; when ncheck == 0, no checks
 * are performed. The port never fabricates a table. */
typedef struct {
    arc_wm_status (*resolve)(void *ud, const arc_wm_enc_ctx *ctx,
                             arc_wm_enc_table *out);
    void          *ud;
    arc_wm_enc_ctx ctx;   /* injected context passed verbatim to resolve        */
} arc_wm_enc_source;

/* ============================ RNG (injected) ============================ */

/* Deterministic integer RNG (§4). `draw` returns a uniform value in [0,bound)
 * for bound >= 1. The fixture backs it with a finite result tape and asserts
 * each draw's requested bound (§9). A production generator must avoid modulo
 * bias and pin its algorithm/version + stream ownership + draw order before
 * any parity claim — UNVERIFIED → S18f; it lives behind this hook, never here. */
typedef struct {
    uint32_t (*draw)(void *ctx, uint32_t bound);
    void     *ctx;
} arc_wm_rng;

/* ============================ 3. Travel / time ========================== */

/* Travel/journey state (§3). local → selecting → travelling → arrived, with
 * travelling ↔ encounter as an interruption/resume path. */
typedef enum {
    ARC_WM_LOCAL      = 0,
    ARC_WM_SELECTING  = 1,
    ARC_WM_TRAVELLING = 2,
    ARC_WM_ENCOUNTER  = 3,  /* suspended at a boundary; resume/cancel           */
    ARC_WM_ARRIVED    = 4,
    ARC_WM_CANCELLED  = 5
} arc_wm_travel_state;

/* Deterministic ordered DECISION trace (§9/§12). The module emits one record per
 * decision step (event fire, encounter check/trigger/pick, arrival) through the
 * trace hook so a fixture can assemble an arch-independent golden trace
 * (integer-only ⇒ identical on x86_64/aarch64). It deliberately carries NO
 * per-advance time-charge record: cumulative minutes at any point are
 * chunk-invariant (floor(pos·num/den), T-WM-2b) and are observable via the CHECK
 * draws, the ARRIVE total and the journey struct — so splitting an advance into
 * smaller frame updates leaves the trace byte-identical (T-WM-12). */
typedef enum {
    ARC_WM_TR_EVENT   = 0, /* a = event at_minute,          b = event index      */
    ARC_WM_TR_CHECK   = 1, /* a = boundary distance,        b = trigger draw     */
    ARC_WM_TR_TRIGGER = 2, /* a = pick draw,                b = selected id       */
    ARC_WM_TR_NOPICK  = 3, /* a = boundary distance,        b = reason (0 empty)  */
    ARC_WM_TR_ARRIVE  = 4  /* a = total minutes,            b = total distance    */
} arc_wm_trace_tag;

typedef struct {
    void (*emit)(void *ud, arc_wm_trace_tag tag, int64_t a, int64_t b);
    void *ud;
} arc_wm_trace;

/* Immutable configuration for a journey. Segment lengths and check-boundary
 * distances are INJECTED (§3/§4.1): no metric, path-finder or party-speed
 * modifier is asserted (UNVERIFIED → S18a/S18d). `checks` are cumulative
 * distances in strictly ascending order within (0, total]. `events` are
 * TimeEvent fire times in game-minutes (ascending), the SA-12 interface
 * stand-in processed in stable order as travel charges time (§3, T-WM-6). */
typedef struct {
    const int32_t *segments; int32_t nseg;   /* each >= 0; Σ = total distance    */
    int64_t        rate_num, rate_den;        /* game-minutes per unit; num>=0,den>=1 */
    const int64_t *checks;   int32_t ncheck;  /* ascending cumulative distances   */
    const int64_t *events;   int32_t nevent;  /* ascending event minutes          */
    int32_t        trigger_bound;             /* trigger draw bound (fixture 100) */
    arc_wm_enc_source enc;                    /* encounter table hook (§4)        */
    arc_wm_rng        rng;                    /* injected deterministic draws     */
    arc_wm_trace      trace;                  /* optional (emit may be NULL)      */
} arc_wm_journey_cfg;

/* Live journey state (caller-owned; no heap). */
typedef struct {
    arc_wm_journey_cfg cfg;
    int64_t total;        /* Σ segments                                         */
    int64_t pos;          /* distance travelled, 0..total                       */
    int64_t minutes;      /* cumulative game-minutes charged                    */
    int64_t rem;          /* carried remainder, 0 <= rem < rate_den (§3)        */
    int32_t next_check;   /* index of the next unprocessed boundary             */
    int32_t next_event;   /* index of the next unfired TimeEvent                */
    arc_wm_travel_state state;
    int32_t enc_selected; /* last encounter's selected candidate id (or NO_MAP) */
} arc_wm_journey;

/* Validate `cfg` and start a journey (state = TRAVELLING, pos/minutes/rem = 0).
 * Rejects (ARC_WM_EINVAL/ERANGE, no mutation) a NULL rng.draw, den < 1, num < 0,
 * a negative segment, a check/event out of ascending order or outside (0,total],
 * trigger_bound < 1, or any count over its ARC_WM_MAX_*; the Σ of segments and
 * every L·num is checked for 64-bit overflow (§11). */
arc_wm_status arc_wm_journey_start(arc_wm_journey *j, const arc_wm_journey_cfg *cfg);

/* Result of advancing a journey. */
typedef enum {
    ARC_WM_ADV_PROGRESS  = 0, /* advanced the requested distance, still en route */
    ARC_WM_ADV_ARRIVED   = 1, /* reached total distance                         */
    ARC_WM_ADV_ENCOUNTER = 2  /* suspended at a boundary (state = ENCOUNTER)    */
} arc_wm_advance_result;

/* Travel up to `dist` more distance units (§3). Charges time on the cumulative
 * product with the carried remainder, fires due TimeEvents in order and runs the
 * encounter check at each crossed boundary in the pinned order (§4): resolve
 * table & validate (trigger threshold + candidates) → trigger draw → (if triggered)
 * pick draw (first cumulative weight > pick).
 * On a triggered encounter it stops AT the boundary (remaining `dist` is NOT
 * travelled and NOT charged, §3) and sets *out = ARC_WM_ADV_ENCOUNTER. `dist`
 * is clamped to the remaining route. dist < 0 or a bad state → ESTATE/EINVAL
 * with no mutation. An unresolved encounter schema returns ARC_WM_EUNSUPPORTED
 * with no draw/charge/mutation (the caller decides; it never silently rolls). */
arc_wm_status arc_wm_travel_advance(arc_wm_journey *j, int64_t dist,
                                    arc_wm_advance_result *out);

/* Resume travel after an encounter (ENCOUNTER → TRAVELLING). ESTATE otherwise. */
arc_wm_status arc_wm_travel_resume(arc_wm_journey *j);

/* Cancel the journey (→ CANCELLED). The carried remainder is discarded (§3).
 * Legal from TRAVELLING/ENCOUNTER/SELECTING; ESTATE from ARRIVED/CANCELLED. */
arc_wm_status arc_wm_travel_cancel(arc_wm_journey *j);

/* ============================ 5. Teleport policy ======================== */

/* Cause of a teleport request (§5). Ordinary walking/world travel bypasses the
 * policy entirely and is never passed here. */
typedef enum {
    ARC_WM_TP_SCRIPT = 0, /* script Teleport/FadeAndTeleport (SA-06 §5)          */
    ARC_WM_TP_SPELL  = 1,
    ARC_WM_TP_ITEM   = 2
} arc_wm_tp_cause;

/* AntiTeleport policy (§5). The synthetic policy is a destination-map DENY-SET
 * (returns blocked without side effects); deny-list-vs-allow-list, source-vs-
 * destination, key domain and exemptions are UNVERIFIED → S18h. `resolved` == 0
 * means the real policy schema is unresolved: every check returns EUNSUPPORTED
 * (it must NOT be treated as an empty deny-set, §5). */
typedef struct {
    int            resolved;    /* 0 => unresolved schema => EUNSUPPORTED        */
    const int32_t *deny_dst;    /* destination map ids to block                 */
    int32_t        ndeny;       /* 0 .. ARC_WM_MAX_DENYSET                       */
} arc_wm_teleport_policy;

/* Resolve a teleport request to allowed/blocked without side effects (§5).
 * Returns ARC_WM_OK if allowed, ARC_WM_EBLOCKED if the destination is denied,
 * ARC_WM_EUNSUPPORTED if the policy is unresolved (no mutation in any case),
 * ARC_WM_EINVAL/ERANGE on bad args. */
arc_wm_status arc_wm_teleport_check(const arc_wm_teleport_policy *pol,
                                    int32_t src_map, int32_t dst_map,
                                    arc_wm_tp_cause cause);

/* ============================ 6. Staged area transition ================= */

/* Upper bound on post-transition hooks per transition (§6/§8). */
#define ARC_WM_MAX_HOOKS 64

/* Resolved entry placement for the whole party (§6/§7: P1 and P2's assigned
 * companion transition together). Coordinates are local map tiles (SA-05/SA-10);
 * formation/offset rules are UNVERIFIED → S18i. */
typedef struct {
    int32_t p1_x, p1_y;
    int32_t p2_x, p2_y;
} arc_wm_entry_pos;

/* Live party location across world-map areas and local maps (§1/§6/§7).
 * Updated atomically during transition publication (step 3): the whole party
 * (including P2's companion when p2_present != 0) moves together once. */
typedef struct {
    int32_t  area_id;      /* current world-map area id, or ARC_WM_NO_AREA    */
    int32_t  map_id;       /* current local map id, or ARC_WM_NO_MAP          */
    int32_t  p1_x, p1_y;   /* P1 local tile coordinates                       */
    int32_t  p2_x, p2_y;   /* P2 companion local tile coordinates             */
    int      p2_present;   /* 1 iff P2 has an assigned companion in the party */
    uint32_t transitions;  /* number of published transitions completed       */
} arc_wm_party;

/* Post-transition hook categories (§6 step 4). Original commit ordering,
 * discovery-on-entry and NewSector frequency/order are UNVERIFIED → S18i;
 * hooks run ONLY in the caller/fixture's explicitly configured order, never
 * firing NewSector automatically. */
typedef enum {
    ARC_WM_HOOK_DISCOVERY = 0, /* mark destination/id area known + optional fn */
    ARC_WM_HOOK_FOG       = 1, /* town-map fog (.tmf) reveal/restore hook      */
    ARC_WM_HOOK_SCRIPT    = 2, /* script attachment hook (e.g. NewSector)      */
    ARC_WM_HOOK_CUSTOM    = 3  /* caller-defined post-transition hook          */
} arc_wm_hook_kind;

/* One configured post-transition hook (§6 step 4). Validated/resolved during
 * staging (step 2); invoked once in step 4 after publication (step 3) in the
 * exact configured array order. For ARC_WM_HOOK_DISCOVERY, `id` is the area id
 * to mark known (or ARC_WM_NO_AREA to mark `dst_area`), and `fn` is optional;
 * for all other kinds `fn` is required. */
typedef struct {
    arc_wm_hook_kind kind;
    int32_t          id;
    void (*fn)(void *ud, arc_wm_hook_kind kind, int32_t id,
               int32_t dst_area, int32_t dst_map);
    void *ud;
} arc_wm_trans_hook;

/* Hook interface for staging and publishing an area/map transition (§6).
 * Keeps `arcgame` libc-only while allowing the SA-10 map loader (`arcmap`,
 * src/map/maploader.h), the SA-17 save layer (`arcfmt`, src/fmt/save.h) and
 * the SA-12 timing model to plug in.
 *
 * Everything fallible happens in steps 1–2 (staging):
 *   1.  `preserve_source` (optional): flush source mutations / pending timers.
 *   2a. `stage_map` (required): resolve & stage the destination map and entry
 *       coordinates through the SA-10 adapter.
 *   2b. `stage_state` (optional): decode/validate destination SA-17 per-map
 *       state and SA-12 timing state.
 *   2c. `resolve_hook` (optional): validate/resolve each configured step-4 hook.
 * If any staging step fails, `abort_staging` (optional) is notified and the
 * transition returns the error code with NO publication and NO step-4 hooks.
 *
 * Steps 3–4 are infallible by contract (§6):
 *   3. Update `g` + `party` atomically and invoke `publish` (optional) once.
 *   4. Invoke `hooks[0..nhooks-1]` once each in exact configured order. */
typedef struct {
    void *ud;
    arc_wm_status (*preserve_source)(void *ud, int32_t src_area, int32_t src_map);
    arc_wm_status (*stage_map)(void *ud, int32_t dst_area, int32_t dst_map,
                               int32_t entry_id, arc_wm_entry_pos *out_pos);
    arc_wm_status (*stage_state)(void *ud, int32_t dst_area, int32_t dst_map,
                                 const arc_wm_entry_pos *pos);
    arc_wm_status (*resolve_hook)(void *ud, const arc_wm_trans_hook *hook,
                                  int32_t dst_area, int32_t dst_map);
    void          (*abort_staging)(void *ud);
    void          (*publish)(void *ud, const arc_wm_party *party);
} arc_wm_trans_ops;

/* SA-10 map-loader adapter (`src/map/maploader.h`) for `arc_wm_trans_ops.stage_map`.
 * Function-pointer signatures match `arc_map_loader_open`/`view`/`width`/`height`/
 * `walkable` so a caller can bind `arc_map_loader` directly without linking
 * `arcmap` into `arcgame`. `map.jmp` layout and MapList schema stay behind
 * `resolve_entry` (UNVERIFIED → S18a/S18i, TM-JMP/B-061). */
typedef struct {
    void *loader;   /* staged SA-10 loader handle (e.g. arc_map_loader *)     */
    void *ud;       /* context for resolve_entry                              */

    /* Resolve (dst_area, dst_map, entry_id) -> map directory path + party
     * entry tile positions. Returns ARC_WM_OK on success. */
    arc_wm_status (*resolve_entry)(void *ud, int32_t dst_area, int32_t dst_map,
                                   int32_t entry_id, const char **out_map_dir,
                                   arc_wm_entry_pos *out_pos);

    /* SA-10 loader operations (return 0 on OK, < 0 on ARC_FMT_E* failure). */
    int      (*open)(void *loader, const char *map_dir);
    int      (*view)(void *loader, int x0, int y0, int w, int h);
    uint64_t (*width)(const void *loader);
    uint64_t (*height)(const void *loader);
    int      (*walkable)(const void *loader, int tx, int ty);

    int32_t view_w, view_h; /* optional initial viewport size in tiles (>0)   */
    int     check_p2_pos;   /* 1 => also bounds/walkable-check p2 entry tile  */
} arc_wm_sa10_adapter;

/* Ready-made `stage_map` callback driving an `arc_wm_sa10_adapter` (`ud` points
 * to the adapter): resolves the map dir + entry coords, opens the map in the
 * staged SA-10 loader, checks map dimensions and walkability if provided, and
 * stages the initial sector viewport. Translates any loader failure (< 0) into
 * an `arc_wm_status` during staging. */
arc_wm_status arc_wm_sa10_stage_map(void *ud, int32_t dst_area, int32_t dst_map,
                                    int32_t entry_id, arc_wm_entry_pos *out_pos);

/* Parameters for one staged transition request (§6). */
typedef struct {
    int32_t                  dst_area; /* target area id, or ARC_WM_NO_AREA   */
    int32_t                  dst_map;  /* target local map id (!= NO_MAP)     */
    int32_t                  entry_id; /* entry/jump index (UNVERIFIED → S18i)*/
    const arc_wm_trans_hook *hooks;    /* configured step-4 hooks (may be NULL)*/
    int32_t                  nhooks;   /* 0 .. ARC_WM_MAX_HOOKS               */
} arc_wm_trans_req;

/* Execute a staged area/map transition (§6, T-WM-8).
 * Validates inputs + hook list, runs staging (steps 1–2: preserve_source,
 * stage_map, stage_state, resolve_hook), and ONLY on complete success publishes
 * the transition atomically to `g` and `party` (step 3) and invokes `hooks` in
 * exact configured order (step 4). On any staging error, `g` and `party` retain
 * their source state, `publish` is not called, and no step-4 hook runs. */
arc_wm_status arc_wm_transition(arc_wm_graph *g, arc_wm_party *party,
                                const arc_wm_trans_req *req,
                                const arc_wm_trans_ops *ops);

/* ============================ 7. Co-op gate ============================= */

/* Travel-UI actions (§7). P1 owns world travel; P2 cannot open/navigate/confirm/
 * cancel/close it and its inputs are never queued nor consume rolls. */
typedef enum {
    ARC_WM_UI_OPEN    = 0,
    ARC_WM_UI_NAVIGATE= 1,
    ARC_WM_UI_CONFIRM = 2,
    ARC_WM_UI_CANCEL  = 3,
    ARC_WM_UI_CLOSE   = 4,
    ARC_WM_UI_BREAK   = 5  /* either player retains global break (§7)            */
} arc_wm_ui_action;

/* 1 iff a `player_is_p1` input of `action` is accepted (§7). Every non-P1 action
 * except BREAK returns 0 (ignored, not queued); BREAK is accepted from either
 * player. This is a pure predicate — the caller drops ignored inputs before any
 * RNG-consuming travel step so P2 noise can never consume a roll (T-WM-10/12). */
int arc_wm_ui_accepts(int player_is_p1, arc_wm_ui_action action);

/* ============================ 9. Persistence ============================ */

/* Self-describing port-side world-map save blob header (§6/§9, T-WM-9).
 * Vanilla save payloads/offsets for discovery, mid-travel route progress,
 * encounter history and RNG state are UNVERIFIED → S18b/S18f/S18g/S18i,
 * jointly B-070. Following the SA-17 port-private Raw sidecar discipline
 * (fmt-save.md §5/§11, like coop.sav):
 *   - 'W''M''A''P' in file order == little-endian u32 0x50414D57;
 *   - classifies as ARC_SAVE_RAW under ARC_WM_SAV_PATH in a .tfai/.tfaf slot;
 *   - never claims or mutates any offset inside vanilla data.sav, data2.sav,
 *     .tmf or TimeEvent.dat payloads; any attached opaque vanilla payload is
 *     preserved byte-for-byte verbatim. */
#define ARC_WM_SAV_MAGIC    0x50414D57u
#define ARC_WM_SAV_VERSION  1u
#define ARC_WM_SAV_PATH     "worldmap.sav"
#define ARC_WM_MAX_HIST     1024
#define ARC_WM_MAX_VANILLA  (16u * 1024u * 1024u)

/* One per-candidate encounter history/cooldown record (§4/§6; original
 * cooldown, one-shot and avoidance rules are UNVERIFIED → S18g/B-070). */
typedef struct {
    int32_t candidate_id;     /* candidate id (!= ARC_WM_NO_MAP)              */
    int32_t count;            /* trigger/completion count (>= 0)              */
    int32_t cooldown_minutes; /* remaining cooldown in game-minutes (>= 0)    */
} arc_wm_enc_hist;

/* Logical encounter & RNG persistence state (§4/§6, T-WM-9; original RNG/seed
 * persistence and stream sharing are UNVERIFIED → S18f/S18g/B-070). */
typedef struct {
    uint32_t               rng_seed;   /* deterministic stream seed id        */
    int32_t                rng_cursor; /* stream draw cursor (>= 0)           */
    int32_t                active_id;  /* active encounter id or NO_MAP       */
    const arc_wm_enc_hist *hist;       /* optional history/cooldown records   */
    int32_t                nhist;      /* 0 .. ARC_WM_MAX_HIST                */
} arc_wm_enc_state;

/* Input view for serializing world-map state into an SA-17 Raw blob (§9). */
typedef struct {
    const arc_wm_graph     *graph;       /* required: area graph + known bits */
    const arc_wm_journey   *journey;     /* optional: active/suspended route  */
    const arc_wm_enc_state *enc;         /* optional: encounter/RNG state     */
    const uint8_t          *vanilla_raw; /* optional: opaque vanilla payload  */
    size_t                  vanilla_len; /* byte length of vanilla_raw        */
} arc_wm_save_src;

/* Caller-owned destination buffers for deserializing a world-map blob (§9).
 * Zero heap: all arrays are caller-supplied and validated for capacity before
 * any state mutation happens. */
typedef struct {
    arc_wm_graph      *graph;           /* required: pre-init graph to fill   */
    arc_wm_journey    *journey;         /* required if blob has a journey     */
    int               *has_journey_out; /* optional: set to 1 or 0            */
    int32_t           *segments;        /* caller buffer for route segments   */
    int32_t            seg_cap;
    int64_t           *checks;          /* caller buffer for check boundaries */
    int32_t            check_cap;
    int64_t           *events;          /* caller buffer for TimeEvent mins   */
    int32_t            event_cap;
    arc_wm_enc_source  enc_hook;        /* runtime encounter hook to re-bind  */
    arc_wm_rng         rng_hook;        /* runtime RNG hook to re-bind        */
    arc_wm_trace       trace_hook;      /* optional runtime trace hook        */

    arc_wm_enc_state  *enc;             /* required if blob has enc state     */
    int               *has_enc_out;     /* optional: set to 1 or 0            */
    arc_wm_enc_hist   *hist;            /* caller buffer for history records  */
    int32_t            hist_cap;

    const uint8_t    **vanilla_raw_out; /* optional: zero-copy slice into buf */
    size_t            *vanilla_len_out; /* optional: byte length of slice     */
} arc_wm_save_dst;

/* Serialize `src` into little-endian self-describing blob `buf[0..cap)` (§9,
 * T-WM-9). Pass `buf == NULL` to query the required byte size in `*out_len`
 * without writing. Validates every field of `src` before writing; returns
 * ARC_WM_OK on success, ARC_WM_ERANGE if `buf != NULL && cap < *out_len` (still
 * setting `*out_len`), or ARC_WM_EINVAL/ERANGE/ENOTFOUND on invalid state. */
arc_wm_status arc_wm_save_pack(const arc_wm_save_src *src, uint8_t *buf,
                               size_t cap, size_t *out_len);

/* Deserialize `buf[0..len)` into caller-owned `*dst` (§9, T-WM-9).
 * Validates the ENTIRE blob (magic, version, graph area ids, bitset padding,
 * route segments/checks/events/rate/remainder/cursors, encounter history,
 * opaque vanilla slice, and zero trailing bytes) and caller capacities BEFORE
 * mutating any field of `*dst`. Returns ARC_WM_OK on success,
 * ARC_WM_EUNSUPPORTED on an unknown blob version, or
 * ARC_WM_EINVAL/ERANGE/ENOTFOUND on a corrupt/truncated/mismatched blob. */
arc_wm_status arc_wm_save_unpack(const uint8_t *buf, size_t len,
                                 const arc_wm_save_dst *dst);

#endif /* ARCPORT_GAME_WORLDMAP_H */
