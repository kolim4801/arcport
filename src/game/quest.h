/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-14 quest, rumor, newspaper, and logbook projection core
 * (docs/spec/quests.md), B-121 / D-126 (Role: impl).
 *
 * Pure, deterministic, integer-only (no FPU, D-025/D-026), zero-heap,
 * libc-only state machine and read-only journal projection over the SA-06
 * script scopes, SA-17 save tables, and SA-19 co-op story ownership rules:
 *
 *   - Global & per-PC quest stores (§2.1): independent fixed-capacity keyed
 *     tables mapping (id -> state, botched).
 *   - State bounds & botch semantics (§2.2, §2.3): configurable range policy
 *     (reject vs clamp over provisional [-1..32], QST-STATE -> B-074) and
 *     explicit separation between "never started" (absent), "started at 0",
 *     and "botched" (state == botch_state sets sticky/non-sticky botched flag,
 *     cleared by SAT SetPcQuestUnbotched(119), QST-BOTCH -> B-074).
 *   - Rumor tri-state (§6.1, QST-RUMOR -> B-074): unknown -> known -> quelled,
 *     with configurable `quelled_counts_as_known` for SCT RumorKnown(40).
 *   - Newspaper queue & headline (§6.2, §6.3, QST-NEWS/QST-BROADCAST -> B-074):
 *     bounded ring/FIFO queue for SAT QueueNewspaper(85) and presentation hook
 *     for SAT FloatNewspaperHeadline(86).
 *   - Story state (§5, QST-STORY -> B-074): single i32 backing GetStoryState(42)
 *     / SetStoryState(43) and SA-17 `.gsi` header field 10 (§14).
 *   - Quest XP decoupling (§2.1): SAT GiveQuestXp(63) invokes an optional hook
 *     and increments a counter without mutating quest state.
 *   - Opcode-only mutation surface (§3, T-QST-7): quest/rumor/newspaper/story
 *     state changes ONLY via `arc_quest_exec_action` (or VM bridge) and SA-17
 *     deserialization (`arc_quest_unpack_data2`, `arc_quest_import_gsi_story`).
 *     No direct player-edit setter exists.
 *   - Logbook pure projection (§7, §8, §10, T-QST-8): `arc_quest_logbook_build`
 *     computes a caller-owned view joining active quests and known non-quelled
 *     rumors to MES text via `mes_lookup` and optional `text_filter`
 *     presentation gate without mutating or caching durable state.
 *   - SA-17 `data2.sav` persistence (§13, §14, T-QST-9): little-endian
 *     `[state, on_disk_id]` pairs preserving unknown/UAP/non-quest pairs
 *     byte-for-byte verbatim across unpack -> pack.
 *   - SA-19 co-op ownership (§11, D-058, T-QST-11): simulation transitions
 *     (`ARC_QUEST_ORIGIN_SIM`) and P1 story choices (`ARC_QUEST_ORIGIN_P1`)
 *     apply; P2 story inputs (`ARC_QUEST_ORIGIN_P2`) are denied and never
 *     queued.
 */
#ifndef ARCPORT_GAME_QUEST_H
#define ARCPORT_GAME_QUEST_H

#include <stddef.h>
#include <stdint.h>

/* ---- return codes (never abort, D-044) ---------------------------------- */
enum {
    ARC_QUEST_OK          =  0,
    ARC_QUEST_EINVAL      = -1, /* NULL / bad argument / invalid PC slot      */
    ARC_QUEST_ERANGE      = -2, /* state outside [min..max] or short buffer   */
    ARC_QUEST_EFULL       = -3, /* fixed-capacity store or queue is full      */
    ARC_QUEST_EDENIED     = -4, /* SA-19 P2 story-surface action denied       */
    ARC_QUEST_EUNVERIFIED = -5, /* non-quest / unknown opcode (never guess)   */
    ARC_QUEST_ENOENT      = -6, /* requested entry / headline / item absent   */
};

/* Short static description string for any return code; never NULL. */
const char *arc_quest_strerror(int code);

/* ---- candidate capacity & domain constants (all UNVERIFIED -> B-074) ---- */
enum {
    ARC_QUEST_MAX_ENTRIES    = 256, /* max quests per scope (QST-STORE->B-074)*/
    ARC_QUEST_MAX_PCS        = 4,   /* >= co-op P1/P2; matches arc_vmstate    */
    ARC_QUEST_MAX_RUMORS     = 256, /* max keyed rumors (QST-RUMOR -> B-074)  */
    ARC_QUEST_MAX_NEWSPAPER  = 64,  /* BroadcastLimit candidate (QST-NEWS)    */
    ARC_QUEST_MAX_RAW_DATA2  = 256, /* max data2.sav pairs (SV-DATA2 -> B-070)*/
    ARC_QUEST_LOGBOOK_QUESTS = 512, /* global + active-PC projection cap      */
    ARC_QUEST_LOGBOOK_TEXT   = 128, /* inline filtered prose buffer bytes     */
};

/* Provisional state & data2.sav ranges (SA-14 §2.2, SA-17 §7.2 -> B-074). */
#define ARC_QUEST_DEFAULT_STATE_MIN      (-1)
#define ARC_QUEST_DEFAULT_STATE_MAX       32
#define ARC_QUEST_DEFAULT_UNSET_STATE      0
#define ARC_QUEST_DEFAULT_BOTCH_STATE    (-1)
#define ARC_QUEST_DATA2_ID_BASE        50000
#define ARC_QUEST_DATA2_DEFAULT_MAX_ID 60000

/* ---- SA-06 condition (SCT) & action (SAT) opcode numbers (facts, §2/§6) -- *
 * Prefixed with ARC_QUEST_ so this header stays 100% libc-only while remaining
 * collision-free when included alongside `script/scr.h`. */
enum {
    ARC_QUEST_SCT_PC_QUEST_STATE     = 6,
    ARC_QUEST_SCT_GLOBAL_QUEST_STATE = 7,
    ARC_QUEST_SCT_RUMOR_KNOWN        = 40,
    ARC_QUEST_SCT_RUMOR_QUELLED      = 41,
};

enum {
    ARC_QUEST_SAT_SET_PC_QUEST_STATE       = 16,
    ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE   = 17,
    ARC_QUEST_SAT_GET_STORY_STATE          = 42,
    ARC_QUEST_SAT_SET_STORY_STATE          = 43,
    ARC_QUEST_SAT_SET_RUMOR                = 50,
    ARC_QUEST_SAT_QUELL_RUMOR              = 51,
    ARC_QUEST_SAT_GIVE_QUEST_XP            = 63,
    ARC_QUEST_SAT_QUEUE_NEWSPAPER          = 85,
    ARC_QUEST_SAT_FLOAT_NEWSPAPER_HEADLINE = 86,
    ARC_QUEST_SAT_SET_PC_QUEST_UNBOTCHED   = 119,
};

/* ---- domain enums & policies -------------------------------------------- */

/* Quest store scope selector (§2.1, QST-STORE -> B-074). */
typedef enum {
    ARC_QUEST_SCOPE_GLOBAL = 0,
    ARC_QUEST_SCOPE_PC     = 1,
} arc_quest_scope;

/* Rumor tri-state (§6.1, QST-RUMOR -> B-074). */
typedef enum {
    ARC_RUMOR_UNKNOWN = 0,
    ARC_RUMOR_KNOWN   = 1,
    ARC_RUMOR_QUELLED = 2,
} arc_rumor_state;

/* Co-op SA-19 transition origin (§11, D-058, T-QST-11). */
typedef enum {
    ARC_QUEST_ORIGIN_SIM = 0, /* automatic script / TimeEvent simulation step */
    ARC_QUEST_ORIGIN_P1  = 1, /* P1 story-surface choice (dialogue / quest UI)*/
    ARC_QUEST_ORIGIN_P2  = 2, /* P2 story-surface input -> DENIED, not queued */
} arc_quest_origin;

/* Out-of-range quest state write policy (§2.2, QST-STATE -> B-074). */
typedef enum {
    ARC_QUEST_RANGE_REJECT = 0, /* reject with ARC_QUEST_ERANGE, no mutation  */
    ARC_QUEST_RANGE_CLAMP  = 1, /* clamp written state to [state_min..max]    */
} arc_quest_range_policy;

/* Scope affected by SAT SetPcQuestUnbotched(119) (§2.3, §16, QST-BOTCH->B-074).*/
typedef enum {
    ARC_QUEST_UNBOTCH_SHARED  = 0, /* clear botched on active PC + global id  */
    ARC_QUEST_UNBOTCH_PC_ONLY = 1, /* clear botched on active PC table only   */
} arc_quest_unbotch_policy;

/* Newspaper queue overflow policy (§6.2, §6.3, QST-NEWS/BROADCAST -> B-074). */
typedef enum {
    ARC_QUEST_NEWS_RING   = 0, /* evict oldest when at newspaper_limit        */
    ARC_QUEST_NEWS_REJECT = 1, /* return ARC_QUEST_EFULL when full            */
} arc_quest_news_policy;

/* Prose category for MES lookup and presentation filtering (§8, §10). */
typedef enum {
    ARC_QUEST_TEXT_GLOBAL_QUEST = 0,
    ARC_QUEST_TEXT_PC_QUEST     = 1,
    ARC_QUEST_TEXT_RUMOR        = 2,
    ARC_QUEST_TEXT_NEWSPAPER    = 3,
    ARC_QUEST_TEXT_HEADLINE     = 4,
} arc_quest_text_kind;

/* ---- hooks (optional; NULL selects safe pass-through / no-op) ----------- */

/* Quest-XP award hook invoked on SAT GiveQuestXp(63) (§2.1, SA-15 xp_quest).
 * Strictly decoupled from quest state transitions. */
typedef void (*arc_quest_xp_fn)(void *user, int32_t arg0, int32_t arg1);

/* Newspaper headline presentation hook for SAT FloatNewspaperHeadline(86). */
typedef void (*arc_quest_headline_fn)(void *user, int32_t headline_id);

/* MES prose lookup hook (§8, QST-MESMAP -> B-074). Returns NUL-terminated
 * string for `(kind, id, state)` or NULL when unmapped. */
typedef const char *(*arc_quest_mes_fn)(void *user,
                                        arc_quest_text_kind kind,
                                        int32_t id,
                                        int32_t state);

/* Presentation-only `text_filter` gate (§10, QST-TEXTFILTER -> B-074).
 * Writes filtered NUL-terminated text into `dst[0..dst_cap)`. Returns 1 to
 * emit `dst` or 0 to suppress presentation of this text line. NEVER gates or
 * alters durable quest/rumor state. */
typedef int (*arc_quest_text_filter_fn)(void *user,
                                        arc_quest_text_kind kind,
                                        int32_t id,
                                        const char *src,
                                        char *dst,
                                        size_t dst_cap);

/* Candidate operand-slot mapping for bridging SA-06 `.scr` VM calls (SA-06
 * §14.2 candidate rows; UNVERIFIED -> B-062 S1d / B-074). */
typedef struct {
    int sct_pc_id_slot,     sct_pc_state_slot;     /* SCT 6:  default 1, 2 */
    int sct_global_id_slot, sct_global_state_slot; /* SCT 7:  default 0, 1 */
    int sct_rumor_known_slot;                      /* SCT 40: default 1    */
    int sct_rumor_quelled_slot;                    /* SCT 41: default 0    */
    int sat_pc_id_slot,     sat_pc_state_slot;     /* SAT 16: default 1, 2 */
    int sat_global_id_slot, sat_global_state_slot; /* SAT 17: default 0, 1 */
    int sat_story_state_slot;                      /* SAT 43: default 0    */
    int sat_rumor_set_slot;                        /* SAT 50: default 0    */
    int sat_rumor_quell_slot;                      /* SAT 51: default 0    */
    int sat_xp_arg0_slot,   sat_xp_arg1_slot;      /* SAT 63: default 0, 1 */
    int sat_news_queue_slot;                       /* SAT 85: default 0    */
    int sat_news_headline_slot;                    /* SAT 86: default 0    */
    int sat_unbotch_id_slot;                       /* SAT 119: default 1   */
} arc_quest_vm_slots;

/* Store configuration; every provisional rule cites its B-074 / B-070 spike. */
typedef struct {
    int32_t                  state_min;              /* default -1 (QST-STATE)*/
    int32_t                  state_max;              /* default 32 (QST-STATE)*/
    int32_t                  unset_default;          /* default 0  (QST-STATE)*/
    int32_t                  botch_state;            /* default -1 (QST-BOTCH)*/
    arc_quest_range_policy   range_policy;           /* default REJECT        */
    arc_quest_unbotch_policy unbotch_policy;         /* default SHARED        */
    int                      sticky_botch;           /* default 1 (QST-BOTCH) */
    int                      quelled_counts_as_known;/* default 0 (QST-RUMOR) */
    int32_t                  logbook_min_state;      /* default 0  (QST-LOG)  */
    int                      logbook_include_botched;/* default 0  (QST-LOG)  */
    uint32_t                 newspaper_limit;        /* 1..MAX_NEWSPAPER (64) */
    arc_quest_news_policy    newspaper_policy;       /* default NEWS_RING     */
    int32_t                  data2_quest_min_id;     /* default 50000 (B-074) */
    int32_t                  data2_quest_max_id;     /* default 60000 (B-074) */
    int32_t                  data2_id_offset;        /* default 0 (B-074)     */
    arc_quest_vm_slots       vm_slots;               /* SA-06 §14.2 slots     */
    arc_quest_xp_fn          give_quest_xp;          /* optional SAT 63 hook  */
    arc_quest_headline_fn    headline_cb;            /* optional SAT 86 hook  */
    void                    *cb_user;                /* context for hooks     */
} arc_quest_cfg;

/* ---- caller-owned zero-heap quest/journal store ------------------------- */

typedef struct {
    int32_t id;
    int32_t state;
    uint8_t botched;
    uint8_t dirty;
} arc_quest_entry;

typedef struct {
    int32_t id;
    uint8_t state; /* arc_rumor_state */
} arc_rumor_entry;

typedef struct {
    int32_t state;
    int32_t on_disk_id;
    uint8_t is_quest;
} arc_quest_raw_pair;

typedef struct {
    arc_quest_cfg cfg;

    /* Global quest table (SA-06 SCT 7 / SAT 17; SA-17 data2.sav). */
    arc_quest_entry global_quests[ARC_QUEST_MAX_ENTRIES];
    uint32_t        global_count;

    /* Per-PC quest tables (SA-06 SCT 6 / SAT 16 / SAT 119; QST-STORE->B-074). */
    unsigned        active_pc;
    arc_quest_entry pc_quests[ARC_QUEST_MAX_PCS][ARC_QUEST_MAX_ENTRIES];
    uint32_t        pc_count[ARC_QUEST_MAX_PCS];

    /* Rumor tri-state table (SA-06 SCT 40/41, SAT 50/51; QST-RUMOR->B-074). */
    arc_rumor_entry rumors[ARC_QUEST_MAX_RUMORS];
    uint32_t        rumor_count;

    /* Newspaper FIFO/ring & last floated headline (SAT 85/86; QST-NEWS). */
    int32_t  newspaper_ring[ARC_QUEST_MAX_NEWSPAPER];
    uint32_t newspaper_head;
    uint32_t newspaper_count;
    int32_t  last_headline_id;
    uint8_t  has_headline;

    /* Global story-state counter (SAT 42/43; SA-17 .gsi field 10). */
    int32_t story_state;

    /* Verbatim `data2.sav` frame for byte-identical round-trip (T-QST-9). */
    arc_quest_raw_pair data2_raw[ARC_QUEST_MAX_RAW_DATA2];
    uint32_t           data2_raw_count;

    /* Aggregate telemetry counters only (LEGAL §3: counts, never values). */
    uint64_t actions_applied;
    uint64_t p2_denied;
    uint64_t range_errors;
    uint64_t unverified_ops;
    uint64_t quest_xp_awards;
    uint64_t newspaper_queued;
    uint64_t newspaper_evicted;
    uint64_t headlines_floated;
} arc_quest_store;

/* ---- pure read-only logbook projection types (§7, §8, §10, T-QST-8) ----- */

typedef struct {
    arc_quest_scope scope;
    unsigned        pc_slot;
    int32_t         id;
    int32_t         state;
    uint8_t         botched;
    uint8_t         has_text;
    uint8_t         text_suppressed;
    char            text[ARC_QUEST_LOGBOOK_TEXT];
} arc_quest_logbook_quest;

typedef struct {
    int32_t id;
    uint8_t has_text;
    uint8_t text_suppressed;
    char    text[ARC_QUEST_LOGBOOK_TEXT];
} arc_quest_logbook_rumor;

/* Caller-owned transient projection view; holds zero durable state. */
typedef struct {
    arc_quest_logbook_quest quests[ARC_QUEST_LOGBOOK_QUESTS];
    size_t                  quest_count;
    arc_quest_logbook_rumor rumors[ARC_QUEST_MAX_RUMORS];
    size_t                  rumor_count;
    int32_t                 story_state;
} arc_quest_logbook_view;

/* ---- lifecycle & configuration ------------------------------------------ */

/* Populate `*cfg` with documented provisional defaults (citing B-074). */
void arc_quest_cfg_default(arc_quest_cfg *cfg);

/* Initialise caller-owned `*st` (zero heap). Pass `cfg == NULL` for defaults.
 * Validates config bounds; returns ARC_QUEST_OK or ARC_QUEST_EINVAL. */
int arc_quest_init(arc_quest_store *st, const arc_quest_cfg *cfg);

/* Select which PC slot (`0 .. ARC_QUEST_MAX_PCS - 1`) PC-scoped quest opcodes
 * address. Does not mutate quest state. */
int      arc_quest_set_active_pc(arc_quest_store *st, unsigned pc_slot);
unsigned arc_quest_active_pc(const arc_quest_store *st);

/* Zero aggregate telemetry counters without touching quest/rumor/story state.*/
void arc_quest_reset_stats(arc_quest_store *st);

/* ---- opcode-only mutation & condition evaluation (§3, T-QST-1..7, 11) --- */

/* Execute one SA-06 quest/rumor/newspaper/story action (`SAT_*`).
 * This is the ONLY runtime mutator for quest/rumor/newspaper/story state
 * (T-QST-7).
 *   - `origin == ARC_QUEST_ORIGIN_P2` is rejected with `ARC_QUEST_EDENIED`
 *     (increments `p2_denied`, mutates nothing, queues nothing; T-QST-11).
 *   - `origin == ARC_QUEST_ORIGIN_SIM` and `ARC_QUEST_ORIGIN_P1` are applied.
 *   - Non-quest or unknown opcodes return `ARC_QUEST_EUNVERIFIED` with no
 *     mutation. */
int arc_quest_exec_action(arc_quest_store *st,
                          int32_t opcode,
                          int32_t arg0,
                          int32_t arg1,
                          arc_quest_origin origin);

/* Evaluate one SA-06 quest/rumor condition (`SCT 6/7/40/41`) into `*out_truth`
 * (0 or 1). Pure read-only (`const arc_quest_store *`). Returns ARC_QUEST_OK
 * or ARC_QUEST_EUNVERIFIED / ARC_QUEST_EINVAL. */
int arc_quest_eval_cond(const arc_quest_store *st,
                        int32_t opcode,
                        int32_t arg0,
                        int32_t arg1,
                        int *out_truth);

/* Optional SA-06 VM operand-slot bridge (decoupled from `arcscript` link).
 * `val_at(ud, slot)` resolves operand `slot` (`0..7`), matching `arc_vm_value`.
 * Routes SCT 6/7/40/41 and SAT 16/17/42/43/50/51/63/85/86/119 using
 * `st->cfg.vm_slots`. */
typedef int32_t (*arc_quest_vm_val_fn)(void *ud, int slot);

int arc_quest_vm_eval_cond(const arc_quest_store *st,
                           int32_t opcode,
                           arc_quest_vm_val_fn val_at,
                           void *ud,
                           int *out_truth);

int arc_quest_vm_run_action(arc_quest_store *st,
                            int32_t opcode,
                            arc_quest_vm_val_fn val_at,
                            void *ud,
                            arc_quest_origin origin);

/* ---- read-only state queries (all `const`; no direct setters, T-QST-7) -- */

int             arc_quest_has_global(const arc_quest_store *st, int32_t id);
int32_t         arc_quest_global_state(const arc_quest_store *st, int32_t id);
int             arc_quest_has_pc(const arc_quest_store *st,
                                 unsigned pc_slot,
                                 int32_t id);
int32_t         arc_quest_pc_state(const arc_quest_store *st,
                                   unsigned pc_slot,
                                   int32_t id);
int             arc_quest_is_botched(const arc_quest_store *st,
                                     arc_quest_scope scope,
                                     unsigned pc_slot,
                                     int32_t id);
arc_rumor_state arc_quest_rumor_state(const arc_quest_store *st,
                                      int32_t rumor_id);
int32_t         arc_quest_story_state(const arc_quest_store *st);

size_t          arc_quest_newspaper_count(const arc_quest_store *st);
int             arc_quest_newspaper_at(const arc_quest_store *st,
                                       size_t idx,
                                       int32_t *out_story_id);
int             arc_quest_last_headline(const arc_quest_store *st,
                                        int32_t *out_headline_id);

/* SA-19 story-UI gate predicate (§7, §11): 1 iff `origin` may operate the
 * logbook / quest UI (`ARC_QUEST_ORIGIN_P1` only; P2 is denied). */
int arc_quest_ui_allowed(arc_quest_origin origin);

/* ---- pure read-only logbook projection (§7, §8, §10, T-QST-8) ----------- */

int arc_quest_default_text_filter(void *user,
                                  arc_quest_text_kind kind,
                                  int32_t id,
                                  const char *src,
                                  char *dst,
                                  size_t dst_cap);

int arc_quest_logbook_build(const arc_quest_store *st,
                            arc_quest_mes_fn mes_lookup,
                            arc_quest_text_filter_fn text_filter,
                            void *user,
                            arc_quest_logbook_view *out);

/* ---- SA-17 persistence bridges (`data2.sav` & `.gsi` field 10, §14) ----- */

/* Pack global `[state, on_disk_id]` pairs as little-endian i32 pairs,
 * preserving all loaded non-quest / unknown / UAP pairs verbatim in original
 * order and appending newly created global quests (T-QST-9).
 * Pass `buf == NULL && cap == 0` to query required byte count in `*out_len`. */
int arc_quest_pack_data2(const arc_quest_store *st,
                         uint8_t *buf,
                         size_t cap,
                         size_t *out_len);

/* Unpack little-endian `[state, on_disk_id]` pairs from `data2.sav` bytes.
 * Pairs inside the configured quest partition populate `global_quests`; every
 * pair (including unknown/UAP ids and out-of-range states) is recorded in
 * `data2_raw` so an untouched unpack -> pack is byte-identical (T-QST-9). */
int arc_quest_unpack_data2(arc_quest_store *st,
                           const uint8_t *buf,
                           size_t len);

/* Export / import `story_state` to/from SA-17 `.gsi` header field 10 (§5/§14,
 * T-QST-10). */
int arc_quest_export_gsi_story(const arc_quest_store *st,
                               int32_t *out_story_state);
int arc_quest_import_gsi_story(arc_quest_store *st,
                               int32_t gsi_story_state);

#endif /* ARCPORT_GAME_QUEST_H */
