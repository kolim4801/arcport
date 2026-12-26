/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-07 dialogue conversation flow runner + SA-19 co-op story-UI gate
 * (docs/spec/fmt-dlg.md §4–§15, docs/spec/player-owned-actions.md, B-122 /
 * D-127, D-058).
 *
 * Walks a parsed `arc_dlg` branching-conversation table (`src/script/dlg.h`)
 * from an opening NPC line (`iq == 0`), gathers and filters candidate PC
 * replies (`iq != 0`) through pluggable policy hooks, executes entry/option
 * action hooks, transitions across `response_val` jumps (or hands off to a
 * story sub-UI: barter, training, schematic, written), and enforces SA-19
 * co-op story-UI ownership on every player-driven input verb.
 *
 * Spikes isolated behind documented hooks & defaults (all -> B-069):
 *   - S7a: inline `conditions` / `actions` DSL grammar & vocabulary (§6).
 *     Empty spans are unconditionally true / no-op. Non-empty spans are routed
 *     to `hooks.eval_cond` / `hooks.exec_actions`; when unhooked or when the
 *     callback reports an unrecognised token, the runner increments
 *     `unverified_conds` / `unverified_actions` and NEVER guesses true or
 *     fabricates an effect (§6 / §13 stop-and-surface rule).
 *   - S7b: reply-grouping rule (§7). Default (`group_replies == NULL`) scans
 *     entries strictly after `current_npc` in `arc_dlg`'s ascending-`num`
 *     order up to the next NPC line (`iq == 0`), matching fmt-dlg.md §14.
 *   - S7d: Intelligence gate (§5.1 / §16.1). Default (`iq_gate == NULL`)
 *     accepts `iq > 0` iff `pc_int >= iq`, and negative `iq` ("dumb-only"
 *     candidate, 10,097 lines in §16.1) iff `pc_int <= -iq`.
 *   - S7e: PC gender gate & NPC female-variant text (§4 / §5.2). Default
 *     accepts PC options with empty/`0` gender or `entry->gender == pc_gender`,
 *     and selects `npc->gender_str` when the PC is female and a non-empty
 *     variant is present.
 *   - S7f: arbitrary start `num` (`S`) and `0`-ends / no-replies exit (§7).
 *   - S7i: raw token bytes retained verbatim (§9, provisional cp1252).
 *
 * Contract: pure C11, 100% libc-only (keeps `arcscript` free of VFS, SDL, zlib
 * and `arccoop` link dependencies), integer-only / float-free (D-026), zero
 * heap (caller-allocated `arc_dlg_runner`), error codes not aborts (D-044),
 * zero path/text leakage in telemetry (LEGAL.md §3).
 */
#ifndef ARCPORT_SCRIPT_DLGRUN_H
#define ARCPORT_SCRIPT_DLGRUN_H

#include <stddef.h>
#include <stdint.h>

#include "script/dlg.h"

/* Return codes (0 on success, negative on error; never abort, D-044). */
enum {
    ARC_DLGRUN_OK          =  0,
    ARC_DLGRUN_EINVAL      = -1, /* NULL / bad argument                      */
    ARC_DLGRUN_ENOENT      = -2, /* start line or jump target `num` missing  */
    ARC_DLGRUN_ENOT_NPC    = -3, /* start/jump target has `iq != 0`          */
    ARC_DLGRUN_ESTATE      = -4, /* runner not active / invalid option index */
    ARC_DLGRUN_EDENIED     = -5, /* SA-19 P2 story-UI lockout                */
    ARC_DLGRUN_EUNVERIFIED = -6  /* unhooked/unrecognised non-empty DSL      */
};
const char *arc_dlg_runner_strerror(int code);

/* Bounded offered-reply and raw-candidate stack capacities (zero heap). */
#define ARC_DLGRUN_MAX_OFFERED    32
#define ARC_DLGRUN_MAX_CANDIDATES 256

/* Local player identity for SA-19 story-UI ownership (§11, D-058).
 * Values match ARC_COOP_OWNER_P1 / ARC_COOP_OWNER_P2 in src/coop/owned.h so
 * callers compose `arc_coop_owned` directly without linking `arccoop` into
 * `arcscript`. */
enum {
    ARC_DLGRUN_P1 = 1,
    ARC_DLGRUN_P2 = 2
};

/* Provisional PC gender codes (UNVERIFIED -> S7e / B-069).
 * fmt-dlg.md §14 uses 1 for the male PC gate; 2 represents a female PC. */
enum {
    ARC_DLGRUN_GENDER_ANY    = 0,
    ARC_DLGRUN_GENDER_MALE   = 1,
    ARC_DLGRUN_GENDER_FEMALE = 2
};

/* Reason the conversation left the active dialogue loop (§7, §8, §11). */
typedef enum {
    ARC_DLGRUN_END_NONE          = 0, /* active or not yet started           */
    ARC_DLGRUN_END_RESPONSE_ZERO = 1, /* chosen PC option had response == 0  */
    ARC_DLGRUN_END_NO_REPLIES    = 2, /* NPC line had 0 offered PC options   */
    ARC_DLGRUN_END_BREAK         = 3, /* global break by P1 or P2 (SA-19 T-9)*/
    ARC_DLGRUN_END_CLOSED        = 4, /* explicit cancel/close or jump halt  */
    ARC_DLGRUN_END_SUBUI         = 5  /* handed off to story sub-UI (§8)     */
} arc_dlg_end_reason;

/* Sub-UI transitions triggered from dialogue `actions` (§8, SA-19 T-3 / T-7). */
typedef enum {
    ARC_DLGRUN_SUBUI_NONE      = 0,
    ARC_DLGRUN_SUBUI_BARTER    = 1, /* §8 barter UI (P1-only story barter)   */
    ARC_DLGRUN_SUBUI_TRAINING  = 2, /* §8 skill training (P1-only, T-7)      */
    ARC_DLGRUN_SUBUI_SCHEMATIC = 3, /* §8 schematic UI (StartSchematicUi)    */
    ARC_DLGRUN_SUBUI_WRITTEN   = 4  /* §8 book/written UI (WrittenUiStartBook)*/
} arc_dlg_subui;

/* Input verbs routed through the SA-19 ownership gate (matches
 * `arc_coop_owned_verb` in src/coop/owned.h: NAV=0, CONFIRM=1, CANCEL=2,
 * SHORTCUT=3). */
typedef enum {
    ARC_DLGRUN_VERB_NAV      = 0,
    ARC_DLGRUN_VERB_CONFIRM  = 1,
    ARC_DLGRUN_VERB_CANCEL   = 2,
    ARC_DLGRUN_VERB_SHORTCUT = 3
} arc_dlg_verb;

/* Verdict values returned by optional `hooks.gate_ask` (matches
 * ARC_COOP_OWN_ALLOW == 0). */
enum {
    ARC_DLGRUN_GATE_ALLOW = 0,
    ARC_DLGRUN_GATE_DENY  = 1
};

/* PC gate attributes evaluated during reply filtering & NPC text selection. */
typedef struct {
    int pc_int;       /* PC Intelligence stat (§5.1, S7d -> B-069)            */
    int pc_gender;    /* PC gender code (§5.2, S7e -> B-069; e.g. 1=M, 2=F)   */
    int pc_is_female; /* !=0 (or pc_gender == FEMALE) selects NPC gender_str  */
} arc_dlg_pc;

/* Pluggable policy & DSL callbacks. Every function pointer is OPTIONAL (NULL
 * selects the documented provisional/fail-safe default). */
typedef struct {
    void *user;

    /* S7b (-> B-069): collect candidate PC-option entries (`iq != 0`) grouped
     * under `current_npc` into `out[0..cap-1]` and return the count written.
     * NULL => arc_dlg_runner_default_group_replies(). */
    size_t (*group_replies)(void *user, const arc_dlg *dlg,
                            const arc_dlg_entry *current_npc,
                            const arc_dlg_entry **out, size_t cap);

    /* S7d (-> B-069): Intelligence gate on a PC option (`entry_iq != 0`).
     * Return nonzero if offered, 0 if gated out.
     * NULL => arc_dlg_runner_default_iq_gate(). */
    int (*iq_gate)(void *user, int pc_int, int entry_iq);

    /* S7e (-> B-069): gender gate on a PC option (`entry->iq != 0`).
     * Return nonzero if offered, 0 if gated out.
     * NULL => arc_dlg_runner_default_gender_gate(). */
    int (*gender_gate)(void *user, int pc_gender, const arc_dlg_entry *entry);

    /* S7e / S7i (-> B-069): select spoken NPC text (`npc->iq == 0`).
     * Sets `*len_out` and returns raw token bytes (cp1252 verbatim, §9).
     * NULL => `npc->gender_str` when PC is female and `gender_str_len > 0`,
     * else `npc->str`. */
    const char *(*select_npc_text)(void *user, const arc_dlg_entry *npc,
                                   const arc_dlg_pc *pc, size_t *len_out);

    /* S7a (-> B-069): evaluate non-empty inline `conditions` DSL span.
     * Return 0 (ARC_DLGRUN_OK) and set `*out_ok` (nonzero=true, 0=false) when
     * evaluated; return nonzero on an unrecognised DSL token (runner bumps
     * `unverified_conds` and never guesses true). NULL => bumps
     * `unverified_conds` and withholds the option / stops the entry. */
    int (*eval_cond)(void *user, const char *cond, size_t cond_len,
                     int *out_ok);

    /* S7a / §8 (-> B-069): execute non-empty inline `actions` DSL span.
     * `*out_subui` is pre-initialised to ARC_DLGRUN_SUBUI_NONE; set it to a
     * sub-UI kind to hand off to barter/training/schematic/written (§8, T-7).
     * Return 0 on success, nonzero on unrecognised DSL token (runner bumps
     * `unverified_actions` and ignores `*out_subui`). NULL => bumps
     * `unverified_actions` cleanly without guessing effects. */
    int (*exec_actions)(void *user, const char *actions, size_t actions_len,
                        arc_dlg_subui *out_subui);

    /* Optional jump-aware variant of exec_actions (B-132): if non-NULL, the
     * runner prefers this over `exec_actions`. `*out_jump_line` is pre-set to
     * 0; an action such as `jo <slot> <goto_line>` may store a target NPC
     * line number (> 0) to follow when option `response_val == 0`. */
    int (*exec_actions_jump)(void *user, const char *actions, size_t actions_len,
                             arc_dlg_subui *out_subui, int32_t *out_jump_line);

    /* SA-19 (§11, D-058, T-DLG-8): optional session ownership gate hooks so
     * `arc_coop_owned` (`src/coop/owned.h`) composes directly. Even when NULL,
     * the runner enforces P1 ownership, P2 denial (ARC_DLGRUN_EDENIED, zero
     * queueing), and P1/P2 global break. */
    int  (*gate_ask)(void *user, int player, arc_dlg_subui subui,
                     arc_dlg_verb verb);
    void (*gate_open)(void *user, arc_dlg_subui subui);
    void (*gate_close)(void *user);
    void (*gate_break)(void *user);
} arc_dlg_runner_hooks;

/* Aggregate-only telemetry counters (no text, paths or operand values,
 * LEGAL.md §3). Persists across conversations until reset. */
typedef struct {
    uint64_t starts;             /* conversations opened                     */
    uint64_t steps;              /* NPC nodes entered                        */
    uint64_t picks;              /* PC options chosen                        */
    uint64_t ended;              /* conversations ended or closed            */
    uint64_t dangling_jumps;     /* response_val missing in .dlg             */
    uint64_t unverified_conds;   /* non-empty conditions stopped/skipped     */
    uint64_t unverified_actions; /* non-empty actions skipped (no guess)     */
    uint64_t p2_denied;          /* SA-19 P2 inputs rejected (never queued)  */
    uint64_t breaks;             /* global breaks closing active UI          */
    uint64_t barter_transfers;   /* SA-19 T-7 story barter/merchant transfers*/
} arc_dlg_runner_stats;

/* Caller-allocated conversation state machine (zero heap). */
typedef struct {
    const arc_dlg        *dlg;                              /* borrowed      */
    int32_t               dlg_num;                          /* asset id or 0 */
    int32_t               triggerer;                        /* SFO Triggerer */
    int32_t               attachee;                         /* SFO Attachee  */
    arc_dlg_pc            pc;                               /* PC gate state */
    const arc_dlg_entry  *npc;                              /* current NPC   */
    const arc_dlg_entry  *offered[ARC_DLGRUN_MAX_OFFERED];  /* offered opts  */
    size_t                offered_idx[ARC_DLGRUN_MAX_OFFERED]; /* table idxs */
    size_t                offered_count;                    /* 0..MAX_OFFERED*/
    int                   selected;                         /* cursor index  */
    int                   active;                           /* 1 iff open    */
    arc_dlg_end_reason    end_reason;                       /* exit cause    */
    arc_dlg_subui         subui;                            /* active sub-UI */
    int                   resume_num;                       /* post-subui num*/
    int                   resume_same_npc;                  /* 1=barter skip */
    arc_dlg_runner_hooks  hooks;                            /* policy hooks  */
    arc_dlg_runner_stats  stats;                            /* aggregates    */
} arc_dlg_runner;

/* Initialise a caller-owned runner and zero all state + telemetry. `hooks` may
 * be NULL (all defaults). */
void arc_dlg_runner_init(arc_dlg_runner *r, const arc_dlg_runner_hooks *hooks);

/* Zero only the telemetry counters (preserving hooks and active state). */
void arc_dlg_runner_reset_stats(arc_dlg_runner *r);

/* --- Provisional default policy helpers (S7b / S7d / S7e -> B-069) -------- */

/* S7b default: scan entries strictly after `current_npc` in `dlg`'s ascending
 * `num` order up to the next NPC line (`iq == 0`), collecting PC options
 * (`iq != 0`). */
size_t arc_dlg_runner_default_group_replies(const arc_dlg *dlg,
                                            const arc_dlg_entry *current_npc,
                                            const arc_dlg_entry **out,
                                            size_t cap);

/* S7d default: for `entry_iq > 0`, offered iff `pc_int >= entry_iq`; for
 * `entry_iq < 0` ("dumb-only" candidate, §16.1), offered iff
 * `pc_int <= -entry_iq`; `entry_iq == 0` is an NPC line (returns 0). */
int arc_dlg_runner_default_iq_gate(int pc_int, int entry_iq);

/* S7e default: accepts when `entry->gender_str_len == 0 || entry->gender == 0
 * || entry->gender == pc_gender`. */
int arc_dlg_runner_default_gender_gate(int pc_gender,
                                       const arc_dlg_entry *entry);

/* --- Single-entry DSL evaluation seams (S7a -> B-069) --------------------- */

/* Evaluate `entry->conditions`. Empty => `*out_ok = 1`, returns ARC_DLGRUN_OK.
 * Non-empty => invokes `hooks.eval_cond`; if NULL or nonzero return, bumps
 * `stats.unverified_conds`, sets `*out_ok = 0`, and returns
 * ARC_DLGRUN_EUNVERIFIED. */
int arc_dlg_runner_check_cond(arc_dlg_runner *r, const arc_dlg_entry *entry,
                              int *out_ok);

/* Execute `entry->actions`. Empty => `*out_subui = NONE`, returns
 * ARC_DLGRUN_OK. Non-empty => invokes `hooks.exec_actions`; if NULL or nonzero
 * return, bumps `stats.unverified_actions`, sets `*out_subui = NONE`, and
 * returns ARC_DLGRUN_EUNVERIFIED. */
int arc_dlg_runner_run_actions(arc_dlg_runner *r, const arc_dlg_entry *entry,
                               arc_dlg_subui *out_subui);

/* --- Player-driven conversation verbs (SA-19 §11, T-DLG-8) ---------------- */

/* Open dialogue `dlg` at NPC entry `start_num` on behalf of `player`
 * (`ARC_DLGRUN_P1` allowed — including when `triggerer` or `attachee` is P2's
 * assigned companion; `ARC_DLGRUN_P2` always denied with ARC_DLGRUN_EDENIED,
 * zero state mutation, nothing queued). `pc` may be NULL (zeroed PC stats).
 * If the opening NPC line has 0 offered replies, auto-exits immediately with
 * `end_reason = ARC_DLGRUN_END_NO_REPLIES` and returns ARC_DLGRUN_OK. */
int arc_dlg_runner_open(arc_dlg_runner *r, int player, const arc_dlg *dlg,
                        int start_num, int32_t triggerer, int32_t attachee,
                        const arc_dlg_pc *pc);

/* Move the selection cursor by `delta` (clamped to `[0, offered_count - 1]`).
 * Routed as ARC_DLGRUN_VERB_NAV. */
int arc_dlg_runner_nav(arc_dlg_runner *r, int player, int delta);

/* Choose offered option `option_idx` (`0 <= option_idx < offered_count`),
 * running its `actions` and jumping to `response_val` (or ending on 0).
 * Routed as ARC_DLGRUN_VERB_CONFIRM. */
int arc_dlg_runner_choose(arc_dlg_runner *r, int player, int option_idx);

/* Confirm the currently highlighted option (`r->selected`).
 * Routed as ARC_DLGRUN_VERB_CONFIRM. */
int arc_dlg_runner_confirm(arc_dlg_runner *r, int player);

/* Choose offered option `option_idx` via numeric hotkey / fast-select route.
 * Routed as ARC_DLGRUN_VERB_SHORTCUT (SA-19 T-12). */
int arc_dlg_runner_shortcut(arc_dlg_runner *r, int player, int option_idx);

/* Cancel/close the active dialogue (or active sub-UI) as `player`.
 * Routed as ARC_DLGRUN_VERB_CANCEL. */
int arc_dlg_runner_cancel(arc_dlg_runner *r, int player);

/* --- Sub-UI ownership & merchant boundary (§8, SA-19 T-3 / T-7) ----------- */

/* Open barter from active dialogue as P1, with the current NPC line as the
 * resume point. Routed as ARC_DLGRUN_VERB_SHORTCUT. */
int arc_dlg_runner_open_barter(arc_dlg_runner *r, int player);

/* Check whether `player` may perform `verb` on the currently active sub-UI
 * (`ARC_DLGRUN_SUBUI_BARTER`, `TRAINING`, `SCHEMATIC`, `WRITTEN`). P1 is
 * allowed; P2 is denied with ARC_DLGRUN_EDENIED (`p2_denied++`). */
int arc_dlg_runner_subui_act(arc_dlg_runner *r, int player, arc_dlg_verb verb);

/* Close the active story sub-UI as `player` (P1-only). Resumes dialogue at
 * the stored NPC line, or finishes with `ARC_DLGRUN_END_CLOSED` if none. */
int arc_dlg_runner_close_subui(arc_dlg_runner *r, int player);

/* SA-19 T-7 boundary helper: record that entering dialogue transferred an
 * active non-story merchant session to P1 authority (`barter_transfers++`). */
int arc_dlg_runner_transfer_merchant(arc_dlg_runner *r);

/* Global break (SA-19 §11 / T-9): available to EITHER `ARC_DLGRUN_P1` or
 * `ARC_DLGRUN_P2`; closes any open dialogue/sub-UI cleanly with
 * `ARC_DLGRUN_END_BREAK` and `breaks++`, never running confirm/cancel side
 * effects. When nothing is open, notifies `gate_break` (if set) as a no-op. */
int arc_dlg_runner_break(arc_dlg_runner *r, int player);

/* --- Raw byte-preserving text accessors (§9: provisional cp1252) ---------- */

/* Spoken text of `r->npc` (female `gender_str` variant when applicable, else
 * `str`), returning verbatim bytes and setting `*len_out` (if non-NULL).
 * Returns NULL when `r` or `r->npc` is NULL. */
const char *arc_dlg_runner_npc_text(const arc_dlg_runner *r, size_t *len_out);

/* Offered PC option entry at `idx` (`0 <= idx < offered_count`), or NULL. */
const arc_dlg_entry *arc_dlg_runner_option_at(const arc_dlg_runner *r,
                                              size_t idx);

/* Verbatim `str` bytes of offered PC option `idx`, setting `*len_out`. */
const char *arc_dlg_runner_option_text(const arc_dlg_runner *r, size_t idx,
                                       size_t *len_out);

/* --- SA-06 Dialog(4) -> SA-07 runner host bridge (§7/§10, D-054) ---------- */

/* Engine-side `.dlg` resolver callbacks so `arc_vm_host.dialog_start` opens a
 * conversation directly into `arc_dlg_runner` while keeping `arcscript`
 * libc-only (binds directly to `arc_dlg_store` in `src/script/scrvfs.h`):
 *   - `acquire` resolves & pins dialogue `dlg_num`, setting `*out_dlg` and an
 *     opaque `*out_pin` handle (e.g. `arc_cache_entry *`), returning 0 on OK;
 *   - `release` (optional) unpins `pin` when closed or replaced. */
typedef struct {
    void *store;
    int  (*acquire)(void *store, int32_t dlg_num,
                    const arc_dlg **out_dlg, void **out_pin);
    void (*release)(void *store, void *pin);
} arc_dlg_runner_source;

/* Context for `arc_dlg_runner_vm_dialog_start` (`arc_vm_host.dialog_start`). */
typedef struct {
    arc_dlg_runner       *runner;      /* target runner                       */
    arc_dlg_runner_source src;         /* .dlg resolver + cache pin hooks     */
    arc_dlg_pc            pc;          /* PC gate state for opened dialogues  */
    int                   player;      /* initiating player (0 => P1)         */
    void                 *pinned;      /* active pinned asset handle or NULL  */
    int                   last_rc;     /* status code of last dialog_start    */
    uint64_t              requests;    /* dialog_start calls                  */
    uint64_t              opened;      /* dialogues opened (ARC_DLGRUN_OK)    */
    uint64_t              unresolved;  /* acquire misses / load failures      */
    uint64_t              open_errors; /* ENOENT / ENOT_NPC / EDENIED / etc.  */
} arc_dlg_vm_bridge;

void arc_dlg_vm_bridge_init(arc_dlg_vm_bridge *b, arc_dlg_runner *r,
                            arc_dlg_runner_source src, const arc_dlg_pc *pc);

/* Release any pinned asset handle held by `b` and cancel `b->runner` if open. */
void arc_dlg_vm_bridge_close(arc_dlg_vm_bridge *b);

/* Matches `arc_vm_host.dialog_start` (`src/script/vm.h`) verbatim. */
void arc_dlg_runner_vm_dialog_start(void *user, int32_t dlg, int32_t line,
                                    int32_t triggerer, int32_t attachee);

#endif /* ARCPORT_SCRIPT_DLGRUN_H */
