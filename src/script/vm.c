/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SCR VM / interpreter. See vm.h and docs/spec/script-vm.md (SA-06). */
#include "script/vm.h"

#include <string.h>

/* The step limit bounds reachable iterations, so their elements fit without
 * heap allocation or live re-indexing. */

void arc_vm_init(arc_vm *vm, const arc_scr *scr, const arc_vm_host *host)
{
    if (!vm) { return; }
    memset(vm, 0, sizeof *vm);
    vm->scr  = scr;
    vm->host = host;
}

void arc_vm_reset_stats(arc_vm *vm)
{
    if (!vm) { return; }
    const arc_scr *scr = vm->scr;
    const arc_vm_host *host = vm->host;
    int32_t looped_obj = vm->looped_obj;
    memset(vm, 0, sizeof *vm);
    vm->scr = scr;
    vm->host = host;
    vm->looped_obj = looped_obj;
}

/* --- two's-complement wrapping int32 arithmetic (D-054; no signed-overflow UB,
 * UBSan-clean, bit-identical across arches, D-026) ------------------------- */
/* uint32 -> int32 without the implementation-defined out-of-range cast (C11
 * 6.3.1.3p3): map the upper half explicitly onto [INT32_MIN, -1]. */
static int32_t wrap32(uint32_t v)
{
    if (v <= (uint32_t)INT32_MAX) { return (int32_t)v; }
    return INT32_MIN + (int32_t)(v - (uint32_t)INT32_MAX - UINT32_C(1));
}
static int32_t add32(int32_t a, int32_t b) { return wrap32((uint32_t)a + (uint32_t)b); }
static int32_t sub32(int32_t a, int32_t b) { return wrap32((uint32_t)a - (uint32_t)b); }
static int32_t mul32(int32_t a, int32_t b) { return wrap32((uint32_t)a * (uint32_t)b); }
static int32_t div32(int32_t a, int32_t b)
{
    if (b == 0) { return a; }                     /* x/0: leave dest unchanged   */
    if (a == INT32_MIN && b == -1) { return INT32_MIN; } /* overflow -> wrap     */
    return a / b;
}

/* --- operand signature table (SA-06 §4/§12, PROVISIONAL) ------------------ */

void arc_vm_default_signature(int is_action, int32_t op, arc_vm_opkind sig[ARC_SCR_NOPERANDS])
{
    for (int j = 0; j < ARC_SCR_NOPERANDS; j++) { sig[j] = ARC_OPK_NONE; }
    if (!is_action) {
        switch (op) {
        case SCT_TRUE: break;
        case SCT_LOCAL_FLAG:
        case SCT_GLOBAL_FLAG: sig[0] = ARC_OPK_INDEX; break;
        case SCT_EQ:
        case SCT_LE: sig[0] = ARC_OPK_VALUE; sig[1] = ARC_OPK_VALUE; break;
        default: break;   /* UNVERIFIED / unknown: no interpreted slots         */
        }
        return;
    }
    switch (op) {
    case SAT_DO_NOTHING:
    case SAT_RETURN_AND_RUN_DEFAULT:
    case SAT_RETURN_AND_SKIP_DEFAULT: break;
    case SAT_GOTO:
    case SAT_SET_LOCAL_FLAG:
    case SAT_CLEAR_LOCAL_FLAG:
    case SAT_SET_GLOBAL_FLAG:
    case SAT_CLEAR_GLOBAL_FLAG:
    case SAT_FLOAT_LINE:
    case SAT_PRINT_LINE: sig[0] = ARC_OPK_INDEX; break;
    case SAT_DIALOG:     sig[0] = ARC_OPK_INDEX; sig[1] = ARC_OPK_INDEX; break;
    case SAT_ASSIGN_NUM: sig[0] = ARC_OPK_DEST;  sig[1] = ARC_OPK_VALUE; break;
    case SAT_ADD:
    case SAT_SUBTRACT:
    case SAT_MULTIPLY:
    case SAT_DIVIDE:     sig[0] = ARC_OPK_DEST;  sig[1] = ARC_OPK_VALUE; break;
    case SAT_RANDOM:     sig[0] = ARC_OPK_DEST;  sig[1] = ARC_OPK_VALUE; sig[2] = ARC_OPK_VALUE; break;
    case SAT_GET_STORY_STATE: sig[0] = ARC_OPK_DEST; break;
    case SAT_SET_STORY_STATE: sig[0] = ARC_OPK_VALUE; break;
    default: break;      /* UNVERIFIED / unknown                                */
    }
}

/* --- census-derived candidate operand signatures (B-065a) ------------------ */

/* SA-06 §14.2 (D-085 census fold-back; UNVERIFIED -> B-062 S1d): per opcode the
 * census-derived clean-slot classification as bitmasks, bit i = operand slot i.
 * `slots` marks a clean candidate slot; `v` (a subset of `slots`) marks it
 * SVT-value-compatible (V); a clear `v` bit is an SFO focus selector (F).
 * Generated mechanically from the published §14.2 markdown rows (awk), so the
 * table is exactly the folded-back D-085 census result; opcodes without a
 * census row stay all-zero. A row is a CANDIDATE only (an all-zero unused slot
 * is indistinguishable from a COUNTER/Triggerer operand by tag alone and
 * low-n opcodes over-report clean slots): hosts may interpret candidate slots
 * through arc_vm_value()/arc_vm_focus(), the FIRM interpreter never consults
 * this table, and nothing is promoted to firm until confirmed under Proton
 * (S1d). The host override in host->operand_signature stays the authority. */
typedef struct { uint8_t slots; uint8_t v; } arc_vm_cand_row;

static const arc_vm_cand_row sct_candidates[SCT_COUNT] = {
    [2] = {0x03u, 0x03u},
    [3] = {0x01u, 0x01u},
    [4] = {0x03u, 0x03u},
    [5] = {0x03u, 0x03u},
    [6] = {0x07u, 0x06u},
    [7] = {0x03u, 0x03u},
    [8] = {0x0Fu, 0x0Fu},
    [9] = {0xAFu, 0x8Fu},
    [10] = {0x03u, 0x01u},
    [11] = {0x01u, 0x01u},
    [12] = {0x81u, 0x81u},
    [13] = {0x81u, 0x81u},
    [14] = {0x01u, 0x01u},
    [15] = {0x01u, 0x00u},
    [16] = {0x01u, 0x01u},
    [17] = {0x03u, 0x02u},
    [18] = {0x03u, 0x00u},
    [19] = {0xF3u, 0xF3u},
    [20] = {0x03u, 0x02u},
    [21] = {0x03u, 0x02u},
    [22] = {0x01u, 0x00u},
    [23] = {0xF9u, 0xF9u},
    [25] = {0xC1u, 0x81u},
    [26] = {0x01u, 0x00u},
    [27] = {0x01u, 0x01u},
    [28] = {0x0Fu, 0x08u},
    [29] = {0x0Bu, 0x08u},
    [30] = {0x01u, 0x01u},
    [31] = {0x01u, 0x00u},
    [33] = {0x03u, 0x02u},
    [34] = {0x0Fu, 0x0Eu},
    [35] = {0x03u, 0x02u},
    [36] = {0x01u, 0x00u},
    [37] = {0x0Du, 0x08u},
    [38] = {0xFFu, 0xFEu},
    [39] = {0x01u, 0x01u},
    [40] = {0x0Bu, 0x0Au},
    [41] = {0xFFu, 0xFFu},
    [43] = {0x01u, 0x01u},
    [44] = {0xF7u, 0xF7u},
    [45] = {0x0Fu, 0x0Bu},
    [46] = {0x01u, 0x01u},
    [47] = {0x01u, 0x01u},
    [48] = {0x0Fu, 0x0Fu},
    [49] = {0xEFu, 0xEFu},
    [51] = {0xC1u, 0x81u},
    [52] = {0x01u, 0x00u},
};

static const arc_vm_cand_row sat_candidates[SAT_COUNT] = {
    [3] = {0x01u, 0x01u},
    [4] = {0x01u, 0x01u},
    [5] = {0x0Cu, 0x08u},
    [6] = {0x01u, 0x01u},
    [7] = {0x0Fu, 0x03u},
    [8] = {0x01u, 0x01u},
    [9] = {0x01u, 0x01u},
    [10] = {0x03u, 0x03u},
    [11] = {0x07u, 0x07u},
    [12] = {0xD7u, 0x87u},
    [13] = {0x07u, 0x07u},
    [14] = {0x0Fu, 0x0Fu},
    [15] = {0x03u, 0x00u},
    [16] = {0x07u, 0x06u},
    [17] = {0x03u, 0x03u},
    [18] = {0x01u, 0x00u},
    [21] = {0x03u, 0x01u},
    [22] = {0x01u, 0x00u},
    [23] = {0x03u, 0x03u},
    [24] = {0x03u, 0x03u},
    [25] = {0x03u, 0x03u},
    [26] = {0x03u, 0x03u},
    [27] = {0x0Fu, 0x09u},
    [28] = {0xCFu, 0x8Fu},
    [29] = {0x07u, 0x07u},
    [30] = {0x07u, 0x05u},
    [31] = {0x07u, 0x04u},
    [32] = {0x03u, 0x03u},
    [33] = {0x07u, 0x05u},
    [34] = {0x03u, 0x02u},
    [35] = {0x03u, 0x03u},
    [36] = {0x03u, 0x00u},
    [37] = {0x07u, 0x07u},
    [38] = {0x03u, 0x03u},
    [39] = {0x03u, 0x03u},
    [40] = {0x01u, 0x01u},
    [41] = {0xCFu, 0x89u},
    [42] = {0x01u, 0x01u},
    [43] = {0x09u, 0x09u},
    [44] = {0x0Fu, 0x0Fu},
    [45] = {0x0Fu, 0x0Eu},
    [46] = {0x07u, 0x06u},
    [47] = {0x07u, 0x05u},
    [49] = {0x0Fu, 0x09u},
    [50] = {0x03u, 0x01u},
    [51] = {0xCFu, 0x8Du},
    [52] = {0x03u, 0x01u},
    [53] = {0x03u, 0x02u},
    [54] = {0x1Fu, 0x13u},
    [55] = {0x1Fu, 0x1Fu},
    [56] = {0x01u, 0x01u},
    [57] = {0x81u, 0x81u},
    [58] = {0x01u, 0x00u},
    [59] = {0x03u, 0x02u},
    [60] = {0x07u, 0x06u},
    [61] = {0x03u, 0x01u},
    [62] = {0xC3u, 0x83u},
    [63] = {0x8Fu, 0x8Bu},
    [64] = {0x03u, 0x03u},
    [65] = {0x0Fu, 0x0Bu},
    [66] = {0x03u, 0x03u},
    [68] = {0x09u, 0x08u},
    [69] = {0x07u, 0x07u},
    [70] = {0xC3u, 0x83u},
    [71] = {0x07u, 0x04u},
    [72] = {0x0Bu, 0x0Au},
    [73] = {0x0Fu, 0x0Au},
    [74] = {0x07u, 0x07u},
    [75] = {0x0Fu, 0x0Au},
    [76] = {0x8Bu, 0x8Au},
    [77] = {0x07u, 0x07u},
    [78] = {0x03u, 0x03u},
    [79] = {0x9Fu, 0x9Bu},
    [80] = {0x1Fu, 0x17u},
    [81] = {0x0Fu, 0x06u},
    [82] = {0x01u, 0x01u},
    [83] = {0x0Fu, 0x0Fu},
    [84] = {0x0Fu, 0x0Bu},
    [85] = {0x0Fu, 0x0Fu},
    [86] = {0xFFu, 0xFFu},
    [87] = {0x1Fu, 0x0Fu},
    [88] = {0x01u, 0x00u},
    [89] = {0x1Fu, 0x1Fu},
    [90] = {0x0Fu, 0x0Fu},
    [91] = {0xDFu, 0x8Fu},
    [92] = {0x1Fu, 0x1Fu},
    [93] = {0xC1u, 0x81u},
    [94] = {0x03u, 0x02u},
    [95] = {0xCFu, 0x8Fu},
    [96] = {0xFFu, 0xFFu},
    [97] = {0x01u, 0x01u},
    [98] = {0xEFu, 0xEFu},
    [99] = {0x07u, 0x06u},
    [100] = {0xC1u, 0x81u},
    [101] = {0xFDu, 0xF9u},
    [102] = {0xFFu, 0xFFu},
    [103] = {0x0Fu, 0x0Fu},
    [104] = {0x0Fu, 0x09u},
    [105] = {0x01u, 0x01u},
    [106] = {0x03u, 0x03u},
    [107] = {0xCFu, 0x8Eu},
    [108] = {0x07u, 0x06u},
    [109] = {0x0Fu, 0x0Eu},
    [110] = {0x01u, 0x01u},
    [111] = {0xC3u, 0x82u},
    [112] = {0xC3u, 0x83u},
    [113] = {0x0Bu, 0x0Bu},
    [114] = {0x0Fu, 0x0Bu},
    [115] = {0xCFu, 0x8Eu},
    [117] = {0x0Fu, 0x0Au},
    [118] = {0xFFu, 0xFEu},
    [119] = {0xCFu, 0x8Eu},
    [120] = {0x03u, 0x01u},
    [123] = {0x0Du, 0x09u},
    [125] = {0x83u, 0x83u},
    [126] = {0x0Fu, 0x09u},
    [127] = {0x0Du, 0x08u},
    [128] = {0xCFu, 0x8Eu},
    [130] = {0xCBu, 0x89u},
    [131] = {0x0Fu, 0x0Fu},
    [132] = {0xCCu, 0x88u},
    [133] = {0xCFu, 0x8Fu},
    [134] = {0x0Fu, 0x0Eu},
    [135] = {0xCFu, 0x8Fu},
    [136] = {0xCFu, 0x89u},
    [137] = {0xCFu, 0xCDu},
    [138] = {0xAFu, 0xAEu},
    [139] = {0xFBu, 0xFAu},
    [140] = {0xCFu, 0x8Fu},
    [141] = {0xFFu, 0xFFu},
};

int arc_vm_candidate_signature(int is_action, int32_t opcode,
                               arc_vm_opkind sig[ARC_SCR_NOPERANDS])
{
    const arc_vm_cand_row *row = NULL;
    if (opcode >= 0 && !is_action && opcode < SCT_COUNT) {
        row = &sct_candidates[opcode];
    } else if (opcode >= 0 && is_action && opcode < SAT_COUNT) {
        row = &sat_candidates[opcode];
    }
    for (int j = 0; j < ARC_SCR_NOPERANDS; j++) { sig[j] = ARC_OPK_NONE; }
    if (!row || row->slots == 0) { return 0; }
    for (int j = 0; j < ARC_SCR_NOPERANDS; j++) {
        if (row->slots & (1u << j)) {
            sig[j] = (row->v & (1u << j)) ? ARC_OPK_VALUE : ARC_OPK_FOCUS;
        }
    }
    return 1;
}


static void signature_for(const arc_vm *vm, int is_action, int32_t op,
                          arc_vm_opkind sig[ARC_SCR_NOPERANDS])
{
    const arc_vm_host *h = vm->host;
    if (h && h->operand_signature && h->operand_signature(h->user, is_action, op, sig)) {
        return;   /* host override (B-062 S1a)                                  */
    }
    arc_vm_default_signature(is_action, op, sig);
}

/* nth slot (0-based) with the given kind, or -1. */
static int sig_nth(const arc_vm_opkind sig[ARC_SCR_NOPERANDS], arc_vm_opkind k, int n)
{
    for (int i = 0; i < ARC_SCR_NOPERANDS; i++) {
        if (sig[i] == k) { if (n == 0) { return i; } n--; }
    }
    return -1;
}

/* --- operand resolution (SA-06 §4) ---------------------------------------- */

/* Resolve slot `slot` as an SVT scalar. Returns 1 and sets *out when the TYPE
 * TAG names a known SVT value scope; returns 0 (UNRESOLVED) for an unknown tag
 * — the VM must stop rather than treat the raw value as a literal. */
static int resolve_value(const arc_vm_call *call, int slot, int32_t *out)
{
    if (slot < 0 || slot >= ARC_SCR_NOPERANDS) { return 0; }
    uint8_t  tag = call->ops->type[slot];
    int32_t  idx = call->ops->value[slot];
    const arc_vm_host *h = call->vm ? call->vm->host : NULL;
    void *u = h ? h->user : NULL;
    switch (tag) {
    case SVT_NUMBER:      *out = idx; return 1;
    case SVT_COUNTER:     *out = (h && h->get_counter)     ? h->get_counter(u, idx) : 0; return 1;
    case SVT_GLOBAL_VAR:  *out = (h && h->get_global_var)  ? h->get_global_var(u, idx) : 0; return 1;
    case SVT_LOCAL_VAR:   *out = (h && h->get_local_var)   ? h->get_local_var(u, idx) : 0; return 1;
    case SVT_GLOBAL_FLAG: *out = (h && h->get_global_flag) ? (h->get_global_flag(u, idx) != 0) : 0; return 1;
    case SVT_PC_VAR:      *out = (h && h->get_pc_var)      ? h->get_pc_var(u, idx) : 0; return 1;
    case SVT_PC_FLAG:     *out = (h && h->get_pc_flag)     ? (h->get_pc_flag(u, idx) != 0) : 0; return 1;
    default:              return 0;   /* unknown tag -> unresolved (no literal)  */
    }
}

/* Write `v` through the writable SVT scope named by slot `slot`'s TYPE TAG.
 * Returns 1 on success; 0 (UNRESOLVED) for a NUMBER / unknown tag (not a
 * destination) — the VM stops rather than guess. */
static int write_dest(const arc_vm_call *call, int slot, int32_t v)
{
    if (slot < 0 || slot >= ARC_SCR_NOPERANDS) { return 0; }
    const arc_vm_host *h = call->vm ? call->vm->host : NULL;
    void *u = h ? h->user : NULL;
    uint8_t tag = call->ops->type[slot];
    int32_t idx = call->ops->value[slot];
    switch (tag) {
    case SVT_COUNTER:     if (h && h->set_counter)     { h->set_counter(u, idx, v); } return 1;
    case SVT_GLOBAL_VAR:  if (h && h->set_global_var)  { h->set_global_var(u, idx, v); } return 1;
    case SVT_LOCAL_VAR:   if (h && h->set_local_var)   { h->set_local_var(u, idx, v); } return 1;
    case SVT_GLOBAL_FLAG: if (h && h->set_global_flag) { h->set_global_flag(u, idx, v != 0); } return 1;
    case SVT_PC_VAR:      if (h && h->set_pc_var)      { h->set_pc_var(u, idx, v); } return 1;
    case SVT_PC_FLAG:     if (h && h->set_pc_flag)     { h->set_pc_flag(u, idx, v != 0); } return 1;
    default:              return 0;   /* NUMBER / unknown tag -> not writable    */
    }
}

int32_t arc_vm_value(const arc_vm_call *call, int slot)
{
    int32_t v = 0;
    if (!call) { return 0; }
    return resolve_value(call, slot, &v) ? v : 0;
}

int32_t arc_vm_focus(const arc_vm_call *call, int slot)
{
    if (!call || slot < 0 || slot >= ARC_SCR_NOPERANDS) { return 0; }
    int sfo = (int)call->ops->type[slot];   /* SFO selector is the TYPE TAG (§4) */
    const arc_vm_host *h = call->vm ? call->vm->host : NULL;
    if (sfo == SFO_CURRENT_LOOPED_OBJECT) {
        if (call->vm && call->vm->looped_obj != 0) { return call->vm->looped_obj; }
        if (h && h->resolve_focus) {
            return h->resolve_focus(h->user, sfo, call->triggerer, call->attachee);
        }
        return 0;
    }
    if (h && h->resolve_focus) {
        return h->resolve_focus(h->user, sfo, call->triggerer, call->attachee);
    }
    if (sfo == SFO_TRIGGERER) { return call->triggerer; }
    if (sfo == SFO_ATTACHEE)  { return call->attachee; }
    return 0;
}

/* --- condition evaluation (SA-06 §5.1) ------------------------------------ */

enum { COND_HALT = -1, COND_FALSE = 0, COND_TRUE = 1 };

static int eval_condition(arc_vm *vm, const arc_scr_entry *e,
                          int sap, int32_t tr, int32_t at)
{
    arc_vm_call call = { 0, e->cond_type, sap, tr, at, &e->cond, vm };
    const arc_vm_host *h = vm->host;
    void *u = h ? h->user : NULL;
    int32_t op = e->cond_type;

    arc_vm_opkind sig[ARC_SCR_NOPERANDS];

    switch (op) {
    case SCT_TRUE:
        return COND_TRUE;
    case SCT_LOCAL_FLAG:
    case SCT_GLOBAL_FLAG: {
        signature_for(vm, 0, op, sig);
        int s = sig_nth(sig, ARC_OPK_INDEX, 0);
        if (s < 0) { vm->operand_unresolved++; return COND_HALT; }
        int32_t idx = e->cond.value[s];
        int set = (op == SCT_LOCAL_FLAG)
                    ? (h && h->get_local_flag  ? h->get_local_flag(u, idx)  != 0 : 0)
                    : (h && h->get_global_flag ? h->get_global_flag(u, idx) != 0 : 0);
        return set ? COND_TRUE : COND_FALSE;
    }
    case SCT_EQ:
    case SCT_LE: {
        signature_for(vm, 0, op, sig);
        int sa = sig_nth(sig, ARC_OPK_VALUE, 0), sb = sig_nth(sig, ARC_OPK_VALUE, 1);
        int32_t a, b;
        if (sa < 0 || sb < 0 ||
            !resolve_value(&call, sa, &a) || !resolve_value(&call, sb, &b)) {
            vm->operand_unresolved++; return COND_HALT;
        }
        return (op == SCT_EQ ? (a == b) : (a <= b)) ? COND_TRUE : COND_FALSE;
    }
    default:
        break;
    }

    if (op < 0 || op >= SCT_COUNT) {   /* unknown opcode: stop, never guess (§11) */
        vm->cond_unknown++;
        return COND_HALT;
    }

    /* Known opcode, UNVERIFIED effect -> host callback + per-opcode census.
     * If the host does not resolve it, HALT the entry (do not guess a branch). */
    vm->cond_unverified[op]++;
    int out = 0;
    if (h && h->eval_condition && h->eval_condition(u, &call, &out)) {
        return out ? COND_TRUE : COND_FALSE;
    }
    return COND_HALT;
}

/* --- action execution (SA-06 §5.2) ---------------------------------------- */

enum { ACT_NEXT = 0,   /* advance in a loop body, otherwise end the fire       */
       ACT_RUN,        /* ReturnAndRunDefault: ends, default runs               */
       ACT_SKIP,       /* ReturnAndSkipDefault: ends, default suppressed        */
       ACT_GOTO,       /* jump to *target                                       */
       ACT_HALT };     /* unresolved operand: stop, default runs                */

/* Read a value slot located by kind VALUE at rank n; 0 on halt. */
static int read_value_kind(const arc_vm_call *call, const arc_vm_opkind sig[ARC_SCR_NOPERANDS],
                           int n, int32_t *out)
{
    int s = sig_nth(sig, ARC_OPK_VALUE, n);
    return (s >= 0) && resolve_value(call, s, out);
}

static int run_action(arc_vm *vm, const arc_scr_action *a,
                      int sap, int32_t tr, int32_t at, int32_t *target)
{
    arc_vm_call call = { 1, a->type, sap, tr, at, &a->ops, vm };
    const arc_vm_host *h = vm->host;
    void *u = h ? h->user : NULL;
    int32_t op = a->type;
    arc_vm_opkind sig[ARC_SCR_NOPERANDS];

    switch (op) {
    case SAT_DO_NOTHING:              return ACT_NEXT;
    case SAT_RETURN_AND_RUN_DEFAULT:  return ACT_RUN;
    case SAT_RETURN_AND_SKIP_DEFAULT: return ACT_SKIP;

    case SAT_GOTO: {
        signature_for(vm, 1, op, sig);
        int s = sig_nth(sig, ARC_OPK_INDEX, 0);
        if (s < 0) { vm->operand_unresolved++; return ACT_HALT; }
        *target = a->ops.value[s];
        return ACT_GOTO;
    }

    case SAT_SET_LOCAL_FLAG:
    case SAT_CLEAR_LOCAL_FLAG:
    case SAT_SET_GLOBAL_FLAG:
    case SAT_CLEAR_GLOBAL_FLAG: {
        signature_for(vm, 1, op, sig);
        int s = sig_nth(sig, ARC_OPK_INDEX, 0);
        if (s < 0) { vm->operand_unresolved++; return ACT_HALT; }
        int32_t idx = a->ops.value[s];
        int set = (op == SAT_SET_LOCAL_FLAG || op == SAT_SET_GLOBAL_FLAG);
        if (op == SAT_SET_LOCAL_FLAG || op == SAT_CLEAR_LOCAL_FLAG) {
            if (h && h->set_local_flag) { h->set_local_flag(u, idx, set); }
        } else {
            if (h && h->set_global_flag) { h->set_global_flag(u, idx, set); }
        }
        return ACT_NEXT;
    }

    case SAT_ASSIGN_NUM:
    case SAT_ADD:
    case SAT_SUBTRACT:
    case SAT_MULTIPLY:
    case SAT_DIVIDE: {
        signature_for(vm, 1, op, sig);
        int d = sig_nth(sig, ARC_OPK_DEST, 0);
        int32_t rhs;
        if (d < 0 || !read_value_kind(&call, sig, 0, &rhs)) {
            vm->operand_unresolved++; return ACT_HALT;
        }
        int32_t res;
        if (op == SAT_ASSIGN_NUM) {
            res = rhs;
        } else {
            int32_t cur;
            if (!resolve_value(&call, d, &cur)) { vm->operand_unresolved++; return ACT_HALT; }
            res = (op == SAT_ADD) ? add32(cur, rhs)
                : (op == SAT_SUBTRACT) ? sub32(cur, rhs)
                : (op == SAT_MULTIPLY) ? mul32(cur, rhs)
                : div32(cur, rhs);
        }
        if (!write_dest(&call, d, res)) { vm->operand_unresolved++; return ACT_HALT; }
        return ACT_NEXT;
    }

    case SAT_FLOAT_LINE:
    case SAT_PRINT_LINE: {
        signature_for(vm, 1, op, sig);
        int s = sig_nth(sig, ARC_OPK_INDEX, 0);
        if (s < 0) { vm->operand_unresolved++; return ACT_HALT; }
        int32_t msg = a->ops.value[s];
        if (op == SAT_FLOAT_LINE) { if (h && h->float_line) { h->float_line(u, msg, at); } }
        else                      { if (h && h->print_line) { h->print_line(u, msg); } }
        return ACT_NEXT;
    }
    case SAT_DIALOG: {
        signature_for(vm, 1, op, sig);
        int sd = sig_nth(sig, ARC_OPK_INDEX, 0), sl = sig_nth(sig, ARC_OPK_INDEX, 1);
        if (sd < 0) { vm->operand_unresolved++; return ACT_HALT; }
        int32_t dlg = a->ops.value[sd];
        int32_t line = (sl >= 0) ? a->ops.value[sl] : 0;
        if (h && h->dialog_start) { h->dialog_start(u, dlg, line, tr, at); }
        return ACT_NEXT;
    }
    case SAT_RANDOM: {
        signature_for(vm, 1, op, sig);
        int d = sig_nth(sig, ARC_OPK_DEST, 0);
        int32_t lo, hi;
        if (d < 0 || !read_value_kind(&call, sig, 0, &lo) || !read_value_kind(&call, sig, 1, &hi)) {
            vm->operand_unresolved++; return ACT_HALT;
        }
        int32_t r = (h && h->random) ? h->random(u, lo, hi) : lo;
        if (!write_dest(&call, d, r)) { vm->operand_unresolved++; return ACT_HALT; }
        return ACT_NEXT;
    }
    case SAT_GET_STORY_STATE: {
        signature_for(vm, 1, op, sig);
        int d = sig_nth(sig, ARC_OPK_DEST, 0);
        if (d < 0) { vm->operand_unresolved++; return ACT_HALT; }
        int32_t v = (h && h->get_story_state) ? h->get_story_state(u) : 0;
        if (!write_dest(&call, d, v)) { vm->operand_unresolved++; return ACT_HALT; }
        return ACT_NEXT;
    }
    case SAT_SET_STORY_STATE: {
        signature_for(vm, 1, op, sig);
        int32_t v;
        if (!read_value_kind(&call, sig, 0, &v)) { vm->operand_unresolved++; return ACT_HALT; }
        if (h && h->set_story_state) { h->set_story_state(u, v); }
        return ACT_NEXT;
    }

    default:
        break;
    }

    if (op < 0 || op >= SAT_COUNT) {
        /* Unknown action (SA-06 §11): counted and skipped — but never
         * silently (ARC-06): the host hook makes every occurrence visible
         * (debug log / census); tests assert vm->act_unknown. */
        vm->act_unknown++;
        if (h && h->on_unknown_action) {
            h->on_unknown_action(u, op, vm->act_unknown);
        }
        return ACT_NEXT;
    }

    /* Known opcode, UNVERIFIED effect -> host callback + per-opcode census.
     * ARC-19: loop actions without an iterator and other unimplemented
     * actions land here. The host must CONFIRM handling
     * (return 1); an unbound callback or a 0 return FAILS CLOSED: the entry
     * halts (r.halted) instead of silently continuing with ACT_NEXT as if a
     * pseudo-effect had run. The engine default still runs (§11); the
     * occurrence stays visible in act_unverified + act_failclosed. */
    vm->act_unverified[op]++;
    if (h && h->run_action && h->run_action(u, &call)) {
        return ACT_NEXT;
    }
    vm->act_failclosed++;
    return ACT_HALT;
}

/* --- fire ----------------------------------------------------------------- */

static int32_t find_loop_end(const arc_scr *scr, int32_t start, int32_t n,
                             int *scan_budget)
{
    int32_t depth = 1;
    for (int32_t i = start; i < n; i++) {
        if (*scan_budget <= 0) { return -2; }
        (*scan_budget)--;
        arc_scr_entry e;
        if (arc_scr_entry_at(scr, i, &e) != ARC_SCR_OK) { break; }
        int has_for = (e.then_act.type == SAT_LOOP_FOR || e.else_act.type == SAT_LOOP_FOR);
        int has_end = (e.then_act.type == SAT_LOOP_END || e.else_act.type == SAT_LOOP_END);
        if (has_for && has_end) { return -1; }
        if (has_for) {
            depth++;
        } else if (has_end) {
            if (--depth == 0) { return i; }
        }
    }
    return -1;
}

arc_vm_result arc_vm_fire(arc_vm *vm, int sap, int32_t triggerer, int32_t attachee)
{
    arc_vm_result r = { 0, 1, 0, 0 };
    if (!vm || !vm->scr) { return r; }

    int32_t n = arc_scr_num_entries(vm->scr);
    if (sap < 0 || sap >= n) { return r; }   /* no entry: default runs (§7.2)    */

    struct loop_frame {
        int32_t start_idx;
        int32_t end_idx;
        int32_t set_kind;
        uint32_t iter_idx; /* cursor for iter_step, or 0-based idx for iter_next */
        int32_t cur_elem;
    } loops[4];
    int loop_sp = 0;
    struct { int32_t pc; int32_t end_idx; } loop_cache[8];
    int loop_cache_n = 0;
    int scan_budget = ARC_VM_MAX_STEPS;
    /* A callback can fire the VM again while an outer loop is active. */
    int32_t saved_looped_obj = vm->looped_obj;
    vm->looped_obj = 0;

    int32_t pc = sap;
    int steps = 0;
    while (steps < ARC_VM_MAX_STEPS) {
        arc_scr_entry e;
        if (arc_scr_entry_at(vm->scr, pc, &e) != ARC_SCR_OK) { break; }
        steps++;
        r.fired = 1;

        int cond = eval_condition(vm, &e, sap, triggerer, attachee);
        if (cond == COND_HALT) { r.halted = 1; break; }   /* unknown/unresolved  */

        const arc_scr_action *act = (cond == COND_TRUE) ? &e.then_act : &e.else_act;
        const arc_vm_host *host = vm->host;
        if (host && (host->iter_step || host->iter_next)) {
            if (act->type == SAT_LOOP_FOR) {
                if (loop_sp == 4) { vm->act_failclosed++; r.halted = 1; break; }
                int32_t end_idx = -1;
                for (int i = 0; i < loop_cache_n; i++) {
                    if (loop_cache[i].pc == pc) {
                        end_idx = loop_cache[i].end_idx;
                        break;
                    }
                }
                if (end_idx < 0) {
                    end_idx = find_loop_end(vm->scr, pc + 1, n, &scan_budget);
                    if (end_idx >= 0 && loop_cache_n < 8) {
                        loop_cache[loop_cache_n].pc = pc;
                        loop_cache[loop_cache_n++].end_idx = end_idx;
                    }
                }
                if (end_idx < 0) { vm->act_failclosed++; r.halted = 1; break; }
                int32_t set_kind = act->ops.type[0] != 0
                    ? (int32_t)act->ops.type[0] : act->ops.value[0];
                uint32_t cur = 0;
                int32_t elem = 0;
                int found = host->iter_step
                    ? host->iter_step(host->user, set_kind, triggerer, attachee, &cur, &elem)
                    : host->iter_next(host->user, set_kind, triggerer, attachee, 0u, &elem);
                if (host->iter_step && found < 0) { vm->act_failclosed++; r.halted = 1; break; }
                if (found) {
                    loops[loop_sp++] = (struct loop_frame){ pc + 1, end_idx, set_kind,
                                                           host->iter_step ? cur : 1u, elem };
                    vm->looped_obj = elem;
                    pc++;
                } else {
                    pc = end_idx + 1;
                }
                continue;
            }
            if (act->type == SAT_LOOP_END || act->type == SAT_LOOP_BREAK) {
                if (act->type == SAT_LOOP_END &&
                    (loop_sp == 0 || pc != loops[loop_sp - 1].end_idx)) {
                    vm->act_failclosed++; r.halted = 1; break;
                }
                if (loop_sp == 0) { vm->act_failclosed++; r.halted = 1; break; }
                struct loop_frame *top = &loops[loop_sp - 1];
                if (act->type == SAT_LOOP_END) {
                    int32_t elem = 0;
                    int found = host->iter_step
                        ? host->iter_step(host->user, top->set_kind, triggerer, attachee,
                                          &top->iter_idx, &elem)
                        : host->iter_next(host->user, top->set_kind, triggerer, attachee,
                                          top->iter_idx, &elem);
                    if (host->iter_step && found < 0) { vm->act_failclosed++; r.halted = 1; break; }
                    if (found) {
                        if (!host->iter_step) top->iter_idx++;
                        top->cur_elem = elem;
                        vm->looped_obj = elem;
                        pc = top->start_idx;
                        continue;
                    }
                }
                pc = (act->type == SAT_LOOP_BREAK ? top->end_idx : pc) + 1;
                loop_sp--;
                vm->looped_obj = loop_sp > 0 ? loops[loop_sp - 1].cur_elem : 0;
                continue;
            }
        }

        int32_t target = 0;
        int flow = run_action(vm, act, sap, triggerer, attachee, &target);

        if (flow == ACT_GOTO) {
            if (target < 0 || target >= n) { vm->act_failclosed++; r.halted = 1; break; }
            while (loop_sp > 0 && (target < loops[loop_sp - 1].start_idx ||
                                   target > loops[loop_sp - 1].end_idx)) {
                loop_sp--;
            }
            vm->looped_obj = loop_sp > 0 ? loops[loop_sp - 1].cur_elem : 0;
            pc = target;
            continue;
        }
        if (flow == ACT_HALT) { r.halted = 1; break; }
        if (flow == ACT_NEXT && loop_sp > 0) {
            if (pc >= loops[loop_sp - 1].end_idx) { vm->act_failclosed++; r.halted = 1; break; }
            pc++; continue;
        }
        r.run_default = (flow == ACT_SKIP) ? 0 : 1;
        break;
    }

    vm->looped_obj = saved_looped_obj;
    if (steps >= ARC_VM_MAX_STEPS) { vm->step_cap_hits++; }
    if (r.halted) { vm->halts++; }
    if (r.fired) { vm->fires++; }
    vm->steps_total += (unsigned long)steps;
    r.steps = steps;
    return r;
}
