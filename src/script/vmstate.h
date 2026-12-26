/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-065(d)-host: the concrete SA-06 §6 / SA-14 variable-scope host layer.
 *
 * The D-054 VM is headless: every scope access arrives as an `arc_vm_host`
 * callback (get/set for global/local/PC vars+flags, per-attachment counters,
 * story state, focus resolution, the seeded PRNG). Until now only mock hosts
 * existed in tests. This is the engine-side state store: one caller-allocated
 * `arc_vmstate`, zero heap, integer-only, deterministic (D-025/D-026) — the
 * libc-only home is `arcscript` because no VFS/asset access is needed.
 *
 * Every index-space bound below is a NAMED CANDIDATE, not a measured fact:
 * "how many global flags/vars, PC flags/vars, the counter packing and whether
 * local vars are per-run or per-instance are UNVERIFIED → B-062" (SA-06 §6).
 * Out-of-bounds accesses never crash and never guess — they read 0 / drop the
 * write and bump an aggregate counter (a data fact for the next fold-back,
 * LEGAL §3: counts only, never values).
 *
 * Local scope (counters/local vars/local flags/local+extra object slots) is
 * per (attachee, attachment point) — the 12-B `GameObjectScript` element of
 * §7.2. `arc_vmstate_begin` selects the fire context before `arc_vm_fire`;
 * the durable packing of that state is B-065(e) (S1c), so it lives as plain
 * in-memory words here. The bounded instance table recycles FIFO when full
 * (deterministic on every run/arch).
 *
 * `resolve_focus` answers only the FIRM focus subset (SA-06 §4): Triggerer(0),
 * Attachee(1), Player(21, via the registered PC handles) and the per-instance
 * LocalObject(11)/ExtraObject(12) slots (the §5 `AssignObj` destinations).
 * The Every-/Any- set selectors stay unresolved (counted, 0) — their
 * iteration semantics are S1a/S1b and land with B-065c. */
#ifndef ARCPORT_SCRIPT_VMSTATE_H
#define ARCPORT_SCRIPT_VMSTATE_H

#include <stdint.h>

#include "script/vm.h"

/* Candidate index-space bounds (UNVERIFIED -> B-062; see file comment). */
enum {
    ARC_VMSTATE_GLOBAL_VARS  = 512,  /* SVT 1 slots                              */
    ARC_VMSTATE_GLOBAL_FLAGS = 1024, /* SVT 4 bits                               */
    ARC_VMSTATE_LOCAL_VARS   = 64,   /* SVT 2 slots per attachment               */
    ARC_VMSTATE_LOCAL_FLAGS  = 64,   /* LocalFlag bits per attachment            */
    ARC_VMSTATE_COUNTERS     = 8,    /* >= the S1c "four 1-byte counters" shape  */
    ARC_VMSTATE_MAX_PCS      = 4,    /* >= couch-co-op P1/P2; party size unknown */
    ARC_VMSTATE_PC_VARS      = 64,   /* SVT 5 slots per PC                       */
    ARC_VMSTATE_PC_FLAGS     = 128,  /* SVT 6 bits per PC                        */
    ARC_VMSTATE_INSTANCES    = 64    /* live (attachee, sap) attachments         */
};

#define ARC_VMSTATE_GLOBAL_FLAG_WORDS \
    (ARC_VMSTATE_GLOBAL_FLAGS / 32)
#define ARC_VMSTATE_LOCAL_FLAG_WORDS \
    (ARC_VMSTATE_LOCAL_FLAGS / 32)
#define ARC_VMSTATE_PC_FLAG_WORDS \
    (ARC_VMSTATE_PC_FLAGS / 32)

/* One attachment's local scope (SA-06 §7.2 — the in-memory expansion of the
 * 12-B GameObjectScript element; the packed disk form is B-065(e)/S1c). */
typedef struct {
    int32_t attachee;                              /* key: owning handle (0 ok) */
    int     sap;                                   /* key: attachment point     */
    int     live;                                  /* slot ever used            */
    int32_t counters[ARC_VMSTATE_COUNTERS];
    int32_t local_vars[ARC_VMSTATE_LOCAL_VARS];
    uint32_t local_flags[ARC_VMSTATE_LOCAL_FLAG_WORDS];
    int32_t local_obj;                             /* SFO 11 slot (AssignObj)   */
    int32_t extra_obj;                             /* SFO 12 slot (AssignObj)   */
} arc_vmstate_inst;

/* Aggregate telemetry only (LEGAL §3: counts, never values). */
typedef struct {
    int32_t  global_vars[ARC_VMSTATE_GLOBAL_VARS];
    uint32_t global_flags[ARC_VMSTATE_GLOBAL_FLAG_WORDS];
    int32_t  story_state;

    int32_t  pc_handle[ARC_VMSTATE_MAX_PCS];       /* 0 = slot unregistered     */
    unsigned active_pc;                            /* which slot SVT 5/6 address*/
    int32_t  pc_vars[ARC_VMSTATE_MAX_PCS][ARC_VMSTATE_PC_VARS];
    uint32_t pc_flags[ARC_VMSTATE_MAX_PCS][ARC_VMSTATE_PC_FLAG_WORDS];

    arc_vmstate_inst inst[ARC_VMSTATE_INSTANCES];
    unsigned inst_head;                            /* FIFO recycle hand         */
    arc_vmstate_inst *cur;                         /* fire context (begin())    */

    uint32_t rng;                                  /* splitmix32 state (SA-06   */
                                                   /* §11: never rand())        */
    arc_vm_host host;                              /* filled by _init           */

    uint64_t begins;          /* arc_vmstate_begin calls (context activations)  */
    uint64_t inst_recycled;   /* live instances dropped by the FIFO recycle      */
    uint64_t gets;            /* scope reads (in and out of bounds)              */
    uint64_t sets;            /* scope writes (in and out of bounds)             */
    uint64_t oob;             /* out-of-bounds index accesses (data facts)       */
    uint64_t ctx_misses;      /* local-scope callback without a begin() context  */
    uint64_t focus_hits;      /* firm focus selectors resolved                   */
    uint64_t focus_misses;    /* set/unknown selectors unresolved (B-065c)       */
    uint64_t rng_draws;       /* Random(37) draws served                         */
} arc_vmstate;

/* Zero the store, seed the PRNG and fill st->host with every state-layer
 * callback (user = st). Effect bridges (float_line/print_line/dialog_start/
 * eval_condition/run_action/operand_signature) stay NULL here so the engine
 * host composes them — e.g. the B-065d Dialog bridge — itself. */
void arc_vmstate_init(arc_vmstate *st, uint32_t seed);

/* The filled host (convenience: &st->host after init). */
const arc_vm_host *arc_vmstate_host(const arc_vmstate *st);

/* Fill `out` with the state-layer callbacks (user = st) without touching the
 * embedded host — for hosts that compose several layers into one struct. */
void arc_vmstate_fill_host(arc_vm_host *out, arc_vmstate *st);

/* Select the (attachee, sap) whose counters/local vars/local flags the local
 * scopes address during the next arc_vm_fire. Re-begins keep state; a fresh
 * (attachee, sap) takes the FIFO slot (recycling the oldest live instance,
 * counted, when the table is full). Call before every fire. */
void arc_vmstate_begin(arc_vmstate *st, int32_t attachee, int sap);

/* Register/unregister which object handle is PC `slot` (SFO Player(21)
 * resolves the active slot's handle). handle 0 unregisters. */
void arc_vmstate_set_pc(arc_vmstate *st, unsigned slot, int32_t handle);

/* Switch which registered PC slot the SVT 5/6 (PC var/flag) scopes address.
 * Which character that is per opcode is UNVERIFIED (B-062); the binding is
 * engine policy, selected here. */
void arc_vmstate_set_active_pc(arc_vmstate *st, unsigned slot);

/* Lookup (no side effects): the live instance for (attachee, sap), or NULL. */
arc_vmstate_inst *arc_vmstate_instance(arc_vmstate *st, int32_t attachee, int sap);

/* Zero the telemetry counters (state stays). */
void arc_vmstate_reset_stats(arc_vmstate *st);

#endif /* ARCPORT_SCRIPT_VMSTATE_H */
