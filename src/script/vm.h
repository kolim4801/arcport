/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR script VM / interpreter (SA-06, docs/spec/script-vm.md), B-033/B-062,
 * design D-054.
 *
 * arc_vm_fire(vm, sap, triggerer, attachee) runs the script's entry for an
 * attachment point (entry index == attachment point, SA-06 §7.1): it evaluates
 * the entry's condition and runs either the `then` or `else` action, resolving
 * operands against the engine state. The engine is reached ONLY through a
 * struct of function pointers (arc_vm_host) so the VM runs headless against a
 * mock host — the interpreter itself holds no game state.
 *
 * What the VM implements directly ("firm" opcodes) are those whose effect is
 * fully determined by the spec's own variable model (SA-06 §6): flow control,
 * local/global flags, numeric assignment/arithmetic, comparison, plus the
 * structurally-clear text / dialog / PRNG bridges (FloatLine, PrintLine,
 * Dialog, Random) and the story-state scope. Every OTHER opcode in range is
 * UNVERIFIED (SA-06 §5: names are facts, effects inferred) — it is routed to a
 * host callback and counted per-opcode. An opcode OUTSIDE the table ranges
 * (SCT > 52 / SAT > 141) is counted; an unknown *condition* HALTS the entry
 * (SA-06 §11 / T-SCR-6: neither branch runs, never guess which), while an
 * unknown *action* is counted, skipped, and reported to the host (ARC-06:
 * visible debug log + census — never a silent skip).
 *
 * KNOWN-but-unimplemented ACTIONS (ARC-19): every in-range SAT the firm
 * interpreter does not implement is routed to host->run_action, including
 * LoopFor(18)/LoopEnd(19)/LoopBreak(20) when both iterators are absent.
 * The host must confirm handling (return 1). When no host is bound or it returns 0,
 * the VM does NOT silently continue with the next entry: the fire is
 * explicitly fail-closed (ACT_HALT, r.halted = 1, act_failclosed++), the
 * occurrence stays in the act_unverified census, and the engine default
 * still runs. Never a silent pseudo-effect.
 *
 * OPERAND SIGNATURES (SA-06 §4 / §15 / B-062 spike S1a). Which of the 8 slots
 * is an SVT scalar value vs an SFO focus object — and what each means — is NOT
 * encoded in the file and is the unresolved unknown of this spike. The VM does
 * NOT guess: it drives the firm opcodes from a per-opcode slot->kind SIGNATURE
 * TABLE (arc_vm_default_signature, a documented PROVISIONAL default matching the
 * SA-06 §12 worked example) that a host MAY OVERRIDE via host->operand_signature
 * once B-062 pins the real signatures — no VM change needed. If a slot a firm
 * opcode needs is absent from the signature, or an operand carries a TYPE TAG
 * the signature cannot resolve (not a known SVT for a value, not a writable SVT
 * for a destination), the VM STOPS the entry (operand_unresolved++) rather than
 * treating the raw value as a literal. The raw (op_type, op_value) pairs stay
 * accessible to host callbacks via arc_vm_value()/arc_vm_focus() — the SFO
 * focus selector is the operand's TYPE TAG (SA-06 §4), not its value.
 *
 * ARITHMETIC (D-054). Add/Subtract/Multiply use two's-complement WRAPPING on
 * int32 (computed through uint32, so no signed-overflow UB — UBSan-clean and
 * bit-identical across arches, D-026). Divide is fully defined: `x / 0` leaves
 * the destination unchanged; `INT32_MIN / -1` yields INT32_MIN (the wrapped
 * result) instead of trapping.
 *
 * Deterministic and bounded: at most ARC_VM_MAX_STEPS entries run per fire (a
 * Goto cycle can never stall the logic tick), integer-only, and ZERO heap per
 * fire (the entry is decoded onto the stack). Random/time must come from the
 * host's seeded PRNG / fixed-ms clock (SA-06 §11, D-025/D-026). */
#ifndef ARCPORT_SCRIPT_VM_H
#define ARCPORT_SCRIPT_VM_H

#include <stdint.h>

#include "script/scr.h"

/* Max entries executed per fire (bounds Goto chains; SA-06 §11). */
#define ARC_VM_MAX_STEPS 256

struct arc_vm;

/* Operand slot kind (the per-opcode SIGNATURE, SA-06 §4). PROVISIONAL defaults
 * in arc_vm_default_signature; host-overridable via host->operand_signature. */
typedef enum {
    ARC_OPK_NONE = 0,     /* slot unused by this opcode                         */
    ARC_OPK_VALUE,        /* read as an SVT scalar (COUNTER/VAR/FLAG/NUMBER...) */
    ARC_OPK_DEST,         /* writable SVT scope (var/counter/flag); read+write  */
    ARC_OPK_FOCUS,        /* SFO focus-object selector (from the TYPE TAG, §4)  */
    ARC_OPK_INDEX,        /* raw literal index (flag/message/dialog/goto target)*/
    ARC_OPK_UNRESOLVED,   /* signature deliberately unknown -> VM stops (no guess)*/
} arc_vm_opkind;

/* A single opcode invocation passed to host callbacks and the operand
 * resolution helpers. `ops` are the raw 8 (type,value) slots. */
typedef struct arc_vm_call {
    int                     is_action;   /* 0 = condition (SCT), 1 = action (SAT)*/
    int32_t                 opcode;      /* SCT_* or SAT_*                       */
    int                     sap;         /* attachment point being fired        */
    int32_t                 triggerer;   /* SFO Triggerer (host object handle)  */
    int32_t                 attachee;    /* SFO Attachee (the script's object)  */
    const arc_scr_operands *ops;         /* the 8 raw operand slots             */
    struct arc_vm          *vm;          /* owning VM (for host access)         */
} arc_vm_call;

/* The engine interface. Every pointer is OPTIONAL — a NULL callback means the
 * VM uses a safe default (getters return 0, setters/effects are no-ops), so a
 * minimal mock host only fills in what a test exercises. `user` is passed back
 * to every callback. All values are integers (D-026). */
typedef struct arc_vm_host {
    void *user;

    /* --- variable scopes (SA-06 §6) --- idx is the operand's op_value ------- */
    int32_t (*get_global_var)(void *user, int32_t idx);
    void    (*set_global_var)(void *user, int32_t idx, int32_t val);
    int     (*get_global_flag)(void *user, int32_t idx);
    void    (*set_global_flag)(void *user, int32_t idx, int set);
    int32_t (*get_local_var)(void *user, int32_t idx);
    void    (*set_local_var)(void *user, int32_t idx, int32_t val);
    int32_t (*get_counter)(void *user, int32_t idx);   /* per-attachment local  */
    void    (*set_counter)(void *user, int32_t idx, int32_t val);
    int     (*get_local_flag)(void *user, int32_t idx);
    void    (*set_local_flag)(void *user, int32_t idx, int set);
    int32_t (*get_pc_var)(void *user, int32_t idx);
    void    (*set_pc_var)(void *user, int32_t idx, int32_t val);
    int     (*get_pc_flag)(void *user, int32_t idx);
    void    (*set_pc_flag)(void *user, int32_t idx, int set);
    int32_t (*get_story_state)(void *user);
    void    (*set_story_state)(void *user, int32_t val);

    /* Resolve an SFO focus selector to a host object handle (0 = none). The VM
     * defaults Triggerer/Attachee from the fire() arguments when NULL. */
    int32_t (*resolve_focus)(void *user, int sfo, int32_t triggerer, int32_t attachee);

    /* Override the provisional operand signature for an opcode (B-062 S1a).
     * Fill `sig[0..7]` and return 1 to override arc_vm_default_signature; return
     * 0 to keep the default. */
    int (*operand_signature)(void *user, int is_action, int32_t opcode,
                             arc_vm_opkind sig[ARC_SCR_NOPERANDS]);

    /* Structural effect bridges (effects UNVERIFIED but shape clear, SA-06 §5/§9). */
    void (*float_line)(void *user, int32_t msg, int32_t obj);   /* FloatLine(23) */
    void (*print_line)(void *user, int32_t msg);                /* PrintLine(24) */
    void (*dialog_start)(void *user, int32_t dlg, int32_t line, /* Dialog(4)     */
                         int32_t triggerer, int32_t attachee);
    /* Deterministic, seeded PRNG (SA-06 §11) — inclusive [lo, hi]. Never rand(). */
    int32_t (*random)(void *user, int32_t lo, int32_t hi);      /* Random(37)    */

    /* UNVERIFIED condition: return 1 if handled (and set *out), 0 to leave it
     * unresolved (the VM then HALTS the entry — it never guesses a branch).
     * Effects are inferred (SA-06 §5.1) -> B-062. */
    int  (*eval_condition)(void *user, const arc_vm_call *call, int *out);
    /* UNVERIFIED action (SA-06 §5.2) -> B-062. Return 1 when the host
     * performed the effect; return 0 (or stay NULL) when nobody implements
     * it — the VM then EXPLICITLY FAILS CLOSED (ARC-19): the entry halts
     * (r.halted = 1, act_failclosed++) instead of running on with the next
     * entry as if a pseudo-effect had happened. The census
     * (vm->act_unverified[op]) counts the occurrence either way. */
    int  (*run_action)(void *user, const arc_vm_call *call);
    /* UNKNOWN action (opcode outside 0..SAT_COUNT-1, SA-06 §11): the entry is
     * still skipped (default runs — §11 semantics), but never SILENTLY
     * (ARC-06): the host gets every occurrence (opcode + running total from
     * vm->act_unknown) so it can log it visibly and keep a checkable census.
     * Optional; NULL = counter only. */
    void (*on_unknown_action)(void *user, int32_t opcode, unsigned long total);
    /* Optional iterator for LoopFor(18)/LoopEnd(19)/LoopBreak(20).
     * Given set selector `set_kind` (from slot 0 type tag or value) and
     * `iter_idx` (0, 1, 2, ...), return 1 and write `*elem_out` for each
     * element, or 0 when exhausted. When both iterators are NULL, these actions
     * take the existing ARC-19 run_action fail-closed path unchanged. */
    int (*iter_next)(void *user, int32_t set_kind, int32_t triggerer,
                     int32_t attachee, uint32_t iter_idx, int32_t *elem_out);
    /* Optional lazy, mutation-safe iterator using a per-loop cursor stored
     * in arc_vm_fire's stack frame (*cursor starts at 0). Preferred over
     * iter_next when non-NULL. Returns 1 with *elem_out on element, 0 on
     * normal exhaustion, or -1 if set_kind is unsupported (halts fail-closed). */
    int (*iter_step)(void *user, int32_t set_kind, int32_t triggerer,
                     int32_t attachee, uint32_t *cursor, int32_t *elem_out);
} arc_vm_host;

/* The VM is caller-allocated (stack/static) so a fire touches no heap.
 * Counters are read-only telemetry that persists across fires (including
 * the per-opcode UNVERIFIED and unknown-opcode census, SA-06 §14 check 4/5). */
typedef struct arc_vm {
    const arc_scr     *scr;
    const arc_vm_host *host;

    unsigned long cond_unverified[SCT_COUNT];  /* per-SCT UNVERIFIED hits        */
    unsigned long act_unverified[SAT_COUNT];   /* per-SAT UNVERIFIED hits        */
    unsigned long cond_unknown;                /* SCT opcode outside 0..52       */
    unsigned long act_unknown;                 /* SAT opcode outside 0..141      */
    unsigned long act_failclosed;    /* ARC-19: known SAT no host handled (halt) */
    unsigned long operand_unresolved;          /* firm opcode: unresolvable slot */
    unsigned long halts;                        /* entries stopped (no guess)     */
    unsigned long fires;                       /* arc_vm_fire calls that had an entry */
    unsigned long steps_total;                 /* entries executed across fires  */
    unsigned long step_cap_hits;               /* fires that hit ARC_VM_MAX_STEPS */
    int32_t looped_obj;                         /* innermost active element, or 0 */
} arc_vm;

/* Result of one fire. */
typedef struct {
    int fired;        /* 1 = an entry existed for this SAP and ran              */
    int run_default;  /* 1 = engine default handler should run (not suppressed) */
    int halted;       /* 1 = an entry stopped on an unknown/unresolved opcode   */
    int steps;        /* entries executed this fire                             */
} arc_vm_result;

/* Bind a parsed script + host to a caller-owned VM (zeroes telemetry). host may
 * be NULL (all defaults). */
void arc_vm_init(arc_vm *vm, const arc_scr *scr, const arc_vm_host *host);
/* Zero just the telemetry counters (keep scr/host). */
void arc_vm_reset_stats(arc_vm *vm);

/* Fire attachment point `sap` with the given Triggerer/Attachee object handles.
 * If no entry exists for the point, nothing runs and run_default stays 1. */
arc_vm_result arc_vm_fire(arc_vm *vm, int sap, int32_t triggerer, int32_t attachee);

/* The PROVISIONAL built-in operand signature for an opcode (SA-06 §12). Fills
 * sig[0..7]; UNVERIFIED / unknown opcodes get all-NONE. */
void arc_vm_default_signature(int is_action, int32_t opcode,
                              arc_vm_opkind sig[ARC_SCR_NOPERANDS]);

/* B-065a: the census-derived CANDIDATE operand signature (SA-06 §14.2, the
 * D-085 census fold-back — UNVERIFIED until confirmed under Proton, B-062
 * S1d). Returns 1 when §14.2 lists a clean-slot row for `opcode`, filling
 * sig[0..7] with ARC_OPK_VALUE (V slot: SVT-compatible) / ARC_OPK_FOCUS
 * (F slot: SFO-only) / ARC_OPK_NONE; returns 0 with all-NONE when the opcode
 * has no row or is out of range. Lookup-only for HOSTS (interpret candidate
 * slots via arc_vm_value()/arc_vm_focus()): the firm interpreter never
 * consults it, rows are never auto-promoted to firm, and the host override
 * (host->operand_signature) stays the authority for the firm path. */
int arc_vm_candidate_signature(int is_action, int32_t opcode,
                               arc_vm_opkind sig[ARC_SCR_NOPERANDS]);

/* Operand resolution helpers (for host callbacks). Resolve slot `slot` (0..7)
 * either as an SVT scalar value or an SFO focus object (the SFO selector is the
 * slot's TYPE TAG, SA-06 §4). Return 0 on a bad slot / unresolvable tag /
 * absent host getter. */
int32_t arc_vm_value(const arc_vm_call *call, int slot);
int32_t arc_vm_focus(const arc_vm_call *call, int slot);

#endif /* ARCPORT_SCRIPT_VM_H */
