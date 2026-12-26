/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DLG structural reader. SA-07 (docs/spec/fmt-dlg.md, D-059), B-069 impl half.
 *
 * A `.dlg` is a PLAIN-TEXT, line-based, brace-delimited table (code page
 * provisionally cp1252, §9). Each entry is one physical line of seven
 * brace-delimited positional fields (ArcNET `DialogFormat`):
 *
 *     {num}{str}{gender}{iq}{conditions}{response}{actions}
 *
 * This reader does ONLY the structural split (fmt-dlg.md §2/§3): it extracts
 * num / gender / iq / response as integers and keeps EVERY field as an OPAQUE
 * verbatim span into an owned copy (lengths exclude the braces), so a round-trip
 * is byte-exact regardless of the (unconfirmed) code page. Entries are returned
 * SORTED ASCENDING BY `num` (stable for equal nums), matching ArcNET's load
 * (fmt-dlg.md §2: the on-disk line order is not authoritative, `num` is the
 * key); look one up with arc_dlg_find. The inline dialogue
 * DSL in `conditions`/`actions`, the Intelligence/gender gate semantics and the
 * reply-grouping rule are UNVERIFIED and left to the B-069 evaluator — the
 * reader never interprets them (same "keep raw, do not guess" discipline as the
 * SCR operands, the PRO wire-type resolver and the ART file-order index).
 *
 * Field-count discipline (fmt-dlg.md §2/§17, spike S7c): exactly seven fields is
 * provisional. A well-formed entry line that carries MORE than seven brace
 * tokens keeps the first seven in the modelled positions and retains the extras
 * VERBATIM (raw bytes incl. their braces, in order, plus their count), so the
 * reader is correct and byte-exact whether S7c confirms seven fields or wider.
 *
 * Robustness (fmt-dlg.md §2/§15 T-DLG-7, mirrors the MES scanner): a blank line,
 * a comment line, a line whose first non-space char is not `{`, a line with
 * fewer than seven brace tokens, or a line whose `num` field is not an integer
 * is NOT an entry — it is SKIPPED, never partially parsed and never back-filled.
 * Only a truncated record (a `{` with no matching `}` before end-of-line) is a
 * hard bounds error (ARC_DLG_ESYNTAX); the reader never over-reads.
 *
 * No text, bytes or field values are ever emitted by the census tool; this
 * reader exists so the structural claims can be validated in aggregate. */
#ifndef ARCPORT_SCRIPT_DLG_H
#define ARCPORT_SCRIPT_DLG_H

#include <stddef.h>

/* Return codes (shared shape with scr.h). */
enum {
    ARC_DLG_OK     =  0,
    ARC_DLG_EINVAL = -1,  /* NULL / bad argument                                */
    ARC_DLG_ESYNTAX= -2,  /* truncated record: a `{` with no matching `}` (§2)  */
    ARC_DLG_ENOMEM = -3,
};
const char *arc_dlg_strerror(int code);

/* Number of modelled (positional) fields per entry. Fields 8+ are retained as
 * opaque extras (see `extra` below) — provisional pending S7c (fmt-dlg.md §2). */
#define ARC_DLG_FIELDS 7

/* One parsed entry. Every string span points into the parser's owned copy
 * (valid until arc_dlg_free); lengths exclude the surrounding braces. The
 * integer members are convenience views of the corresponding raw spans. */
typedef struct {
    int         num;            /* field 0: entry id (range-checked, saturates) */
    int         gender;         /* field 2 as an int (PC option: gender gate)   */
    int         iq;             /* field 3: 0 => NPC line, >0 => PC option       */
    int         response_val;   /* field 5: next num (0 ends the conversation)  */
    /* Verbatim spans of all seven modelled fields, kept so the writer can
     * round-trip byte-exact (fmt-dlg.md §9 raw-byte retention, §15 T-DLG-6). */
    const char *num_str;        size_t num_str_len;       /* field 0 raw         */
    const char *str;            size_t str_len;           /* field 1 (opaque)    */
    const char *gender_str;     size_t gender_str_len;    /* field 2 raw (§9)    */
    const char *iq_str;         size_t iq_str_len;        /* field 3 raw         */
    const char *conditions;     size_t conditions_len;    /* field 4 (DSL, S7a)  */
    const char *response_str;   size_t response_str_len;  /* field 5 raw         */
    const char *actions;        size_t actions_len;       /* field 6 (DSL, S7a)  */
    /* Fields 8+ (S7c): raw bytes INCLUDING their braces, in order, as one span,
     * plus the count of extra fields. Empty span / count 0 for a 7-field line. */
    const char *extra;          size_t extra_len;
    unsigned    extra_count;
} arc_dlg_entry;

typedef struct arc_dlg arc_dlg;

/* Parse text/len. Entries are returned sorted ascending by `num` (stable for
 * equal nums, per SA-07 §2). Returns ARC_DLG_OK or a negative code; on error
 * *out is NULL. Free with arc_dlg_free. */
int  arc_dlg_parse(const char *text, size_t len, arc_dlg **out);
void arc_dlg_free(arc_dlg *d);

size_t               arc_dlg_count(const arc_dlg *d);
const arc_dlg_entry *arc_dlg_at(const arc_dlg *d, size_t i);
size_t               arc_dlg_max_field_len(const arc_dlg *d);  /* longest field */
/* First entry whose `num` equals `num` (binary search), or NULL (SA-07 §3:
 * `num` is the jump key used by `response`). */
const arc_dlg_entry *arc_dlg_find(const arc_dlg *d, int num);

/* Re-serialise every entry as one brace-delimited line ('\n'-terminated),
 * byte-exact from the retained token spans including any extra fields
 * (fmt-dlg.md §15 T-DLG-6). Writes at most `cap` bytes into `buf`; returns the
 * total number of bytes the output needs (as snprintf does, even when > cap),
 * or -1 on a NULL argument. */
long arc_dlg_write(const arc_dlg *d, char *buf, size_t cap);

#endif /* ARCPORT_SCRIPT_DLG_H */
