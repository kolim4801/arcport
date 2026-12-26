/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DLG structural reader. See dlg.h and docs/spec/fmt-dlg.md (SA-07, D-059). */
#include "script/dlg.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct arc_dlg {
    char          *copy;   /* owned NUL-terminated copy of the text             */
    size_t         len;
    arc_dlg_entry *ents;
    size_t         count;
    size_t         max_field_len;
};

const char *arc_dlg_strerror(int code)
{
    switch (code) {
    case ARC_DLG_OK:      return "ok";
    case ARC_DLG_EINVAL:  return "bad argument";
    case ARC_DLG_ESYNTAX: return "truncated record: unterminated brace field";
    case ARC_DLG_ENOMEM:  return "out of memory";
    default:              return "unknown error";
    }
}

/* Parse a signed base-10 integer from [p, p+len); tolerant of leading spaces and
 * a sign, stops at the first non-digit. Empty/absent => 0 (SA-07 §2: "" fields
 * such as a blank response are legal). RANGE-CHECKED: the magnitude is
 * accumulated through uint32 and SATURATED to the int32 range, so an oversized
 * field can neither overflow `long` (UB) nor silently truncate on the cast.
 * Integer only, no strtol locale. */
static int parse_int(const char *p, size_t len)
{
    const char *end = p + len;
    while (p < end && (*p == ' ' || *p == '\t')) { p++; }
    int neg = 0;
    if (p < end && (*p == '-' || *p == '+')) { neg = (*p == '-'); p++; }
    uint32_t mag = 0;
    const uint32_t lim = neg ? 2147483648u : 2147483647u;   /* |INT32_MIN| / MAX */
    while (p < end && *p >= '0' && *p <= '9') {
        uint32_t d = (uint32_t)(*p - '0');
        if (mag > (lim - d) / 10u) { mag = lim; }   /* saturate (no wrap/UB)     */
        else { mag = mag * 10u + d; }
        p++;
    }
    /* Unsigned negate yields INT32_MIN exactly when mag == 2147483648. */
    return neg ? (int)(int32_t)(0u - mag) : (int)(int32_t)mag;
}

/* A field 0 (`num`) token is a well-formed integer iff, after optional leading
 * whitespace and one optional sign, it has at least one digit and nothing but
 * trailing whitespace follows (SA-07 §2: "a first token that is not an integer
 * num" is malformed -> the line is skipped, not an entry). */
static int is_int_token(const char *p, size_t len)
{
    const char *end = p + len;
    while (p < end && (*p == ' ' || *p == '\t')) { p++; }
    if (p < end && (*p == '-' || *p == '+')) { p++; }
    int digits = 0;
    while (p < end && *p >= '0' && *p <= '9') { p++; digits++; }
    while (p < end && (*p == ' ' || *p == '\t')) { p++; }
    return digits && p == end;
}

/* Split-line outcomes. */
enum { SL_SKIP = 0, SL_OK = 1, SL_TRUNC = -1 };

/* Split one line [p, end) into its brace fields. The first ARC_DLG_FIELDS go to
 * the modelled positions; any further `{...}` tokens are retained verbatim as
 * one `extra` span (raw bytes incl. braces) plus a count (SA-07 §2/§17, S7c).
 * The span recorded for each modelled field excludes the braces. Returns:
 *   SL_OK    well-formed entry (>= 7 fields, integer num);
 *   SL_SKIP  not an entry (fewer than 7 brace tokens, or a non-integer num) ->
 *            skipped like the MES scanner, never partially parsed;
 *   SL_TRUNC a `{` with no matching `}` before end-of-line -> clean bounds error
 *            (never over-read). No field is fabricated to fill a missing brace. */
static int split_line(const char *p, const char *end, arc_dlg_entry *e,
                      size_t *max_field_len)
{
    const char *span[ARC_DLG_FIELDS];
    size_t      slen[ARC_DLG_FIELDS];
    for (int f = 0; f < ARC_DLG_FIELDS; f++) {
        while (p < end && *p != '{') { p++; }   /* skip inter-field whitespace  */
        if (p >= end) { return SL_SKIP; }         /* fewer than 7 brace tokens   */
        p++;                                      /* past '{'                    */
        const char *start = p;
        while (p < end && *p != '}') { p++; }
        if (p >= end) { return SL_TRUNC; }        /* unterminated field (§2)     */
        span[f] = start;
        slen[f] = (size_t)(p - start);
        if (slen[f] > *max_field_len) { *max_field_len = slen[f]; }
        p++;                                      /* past '}'                    */
    }
    if (!is_int_token(span[0], slen[0])) { return SL_SKIP; }  /* non-integer num */

    /* Extra fields 8+ (S7c): retained verbatim incl. their braces, in order.
     * The span runs from the first extra '{' to the last extra '}'. */
    e->extra = NULL; e->extra_len = 0; e->extra_count = 0;
    for (;;) {
        const char *q = p;
        while (q < end && *q != '{') { q++; }   /* trailing CR/garbage tolerated */
        if (q >= end) { break; }                /* no more fields on this line   */
        const char *estart = q;
        q++;
        while (q < end && *q != '}') { q++; }
        if (q >= end) { return SL_TRUNC; }        /* unterminated extra field    */
        size_t raw = (size_t)(q - estart - 1);    /* inner length (excl. braces) */
        if (raw > *max_field_len) { *max_field_len = raw; }
        if (!e->extra) { e->extra = estart; }
        e->extra_len = (size_t)(q + 1 - e->extra);
        e->extra_count++;
        p = q + 1;
    }

    e->num            = parse_int(span[0], slen[0]);
    e->num_str        = span[0]; e->num_str_len      = slen[0];
    e->str            = span[1]; e->str_len          = slen[1];
    e->gender         = parse_int(span[2], slen[2]);
    e->gender_str     = span[2]; e->gender_str_len   = slen[2];   /* raw (§9)     */
    e->iq             = parse_int(span[3], slen[3]);
    e->iq_str         = span[3]; e->iq_str_len       = slen[3];
    e->conditions     = span[4]; e->conditions_len   = slen[4];
    e->response_val   = parse_int(span[5], slen[5]);
    e->response_str   = span[5]; e->response_str_len = slen[5];
    e->actions        = span[6]; e->actions_len      = slen[6];
    return SL_OK;
}

/* A line is a comment/blank if, after leading whitespace, it is empty or begins
 * with '/' (cp1252 `.mes`/`.dlg` use // comments) or does not begin with '{'
 * (SA-07 §2: first non-ws char != '{' is skipped). */
static int is_skippable(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) { p++; }
    if (p >= end) { return 1; }
    if (*p == '/') { return 1; }
    if (*p != '{') { return 1; }  /* only brace-records are entries             */
    return 0;
}

/* Sort key: entry num, with the original index as a stable tiebreak so equal
 * nums keep file order (qsort is not stable on its own). */
typedef struct { int num; size_t idx; } dlg_sortkey;
static int sortkey_cmp(const void *a, const void *b)
{
    const dlg_sortkey *x = a, *y = b;
    if (x->num != y->num) { return (x->num > y->num) - (x->num < y->num); }
    return (x->idx > y->idx) - (x->idx < y->idx);
}
static int sort_entries(arc_dlg *d)
{
    dlg_sortkey *k = malloc(d->count * sizeof *k);
    arc_dlg_entry *tmp = malloc(d->count * sizeof *tmp);
    if (!k || !tmp) { free(k); free(tmp); return ARC_DLG_ENOMEM; }
    for (size_t i = 0; i < d->count; i++) { k[i].num = d->ents[i].num; k[i].idx = i; }
    qsort(k, d->count, sizeof *k, sortkey_cmp);
    for (size_t i = 0; i < d->count; i++) { tmp[i] = d->ents[k[i].idx]; }
    memcpy(d->ents, tmp, d->count * sizeof *tmp);
    free(k); free(tmp);
    return ARC_DLG_OK;
}

int arc_dlg_parse(const char *text, size_t len, arc_dlg **out)
{
    if (!text || !out) { return ARC_DLG_EINVAL; }
    *out = NULL;

    arc_dlg *d = calloc(1, sizeof *d);
    if (!d) { return ARC_DLG_ENOMEM; }
    d->copy = malloc(len + 1);
    if (!d->copy) { free(d); return ARC_DLG_ENOMEM; }
    memcpy(d->copy, text, len);
    d->copy[len] = '\0';
    d->len = len;

    /* First pass: count candidate lines to size the entry array once. */
    size_t cap = 1;
    for (size_t i = 0; i < len; i++) { if (d->copy[i] == '\n') { cap++; } }
    d->ents = calloc(cap, sizeof *d->ents);
    if (!d->ents) { arc_dlg_free(d); return ARC_DLG_ENOMEM; }

    const char *p = d->copy, *fileend = d->copy + len;
    while (p < fileend) {
        const char *nl = memchr(p, '\n', (size_t)(fileend - p));
        const char *lineend = nl ? nl : fileend;
        if (!is_skippable(p, lineend)) {
            arc_dlg_entry e;
            memset(&e, 0, sizeof e);
            int r = split_line(p, lineend, &e, &d->max_field_len);
            if (r == SL_TRUNC) {
                arc_dlg_free(d);
                return ARC_DLG_ESYNTAX;    /* truncated record, never over-read */
            }
            if (r == SL_OK) {
                d->ents[d->count++] = e;   /* bounded by cap (>= line count)     */
            }
            /* SL_SKIP: a malformed (short / non-integer-num) line is not an
             * entry and is dropped, mirroring the MES scanner (§2, T-DLG-7). */
        }
        if (!nl) { break; }
        p = nl + 1;
    }

    /* Sort ascending by `num`, stable for equal nums (SA-07 §2). Done via an
     * index permutation so the spans (into d->copy) are untouched; the two
     * scratch allocations are freed immediately (one open dialogue is resident
     * at a time, §13). */
    if (d->count > 1) {
        if (sort_entries(d) != ARC_DLG_OK) { arc_dlg_free(d); return ARC_DLG_ENOMEM; }
    }

    *out = d;
    return ARC_DLG_OK;
}

void arc_dlg_free(arc_dlg *d)
{
    if (!d) { return; }
    free(d->ents);
    free(d->copy);
    free(d);
}

size_t arc_dlg_count(const arc_dlg *d) { return d ? d->count : 0; }

const arc_dlg_entry *arc_dlg_at(const arc_dlg *d, size_t i)
{
    return (d && i < d->count) ? &d->ents[i] : NULL;
}

size_t arc_dlg_max_field_len(const arc_dlg *d) { return d ? d->max_field_len : 0; }

const arc_dlg_entry *arc_dlg_find(const arc_dlg *d, int num)
{
    if (!d) { return NULL; }
    size_t lo = 0, hi = d->count;
    while (lo < hi) {   /* lower-bound binary search over the num-sorted array */
        size_t m = lo + (hi - lo) / 2;
        if (d->ents[m].num < num) { lo = m + 1; } else { hi = m; }
    }
    return (lo < d->count && d->ents[lo].num == num) ? &d->ents[lo] : NULL;
}

/* Append raw bytes to buf[cap], tracking the running total even past cap. */
static void emit(char *buf, size_t cap, size_t *w, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (*w < cap) { buf[*w] = s[i]; }
        (*w)++;
    }
}
static void emit_c(char *buf, size_t cap, size_t *w, char c)
{
    if (*w < cap) { buf[*w] = c; }
    (*w)++;
}

long arc_dlg_write(const arc_dlg *d, char *buf, size_t cap)
{
    if (!d || (!buf && cap)) { return -1; }
    size_t w = 0;
    for (size_t i = 0; i < d->count; i++) {
        const arc_dlg_entry *e = &d->ents[i];
        const char *sp[ARC_DLG_FIELDS] = {
            e->num_str, e->str, e->gender_str, e->iq_str,
            e->conditions, e->response_str, e->actions };
        const size_t ln[ARC_DLG_FIELDS] = {
            e->num_str_len, e->str_len, e->gender_str_len, e->iq_str_len,
            e->conditions_len, e->response_str_len, e->actions_len };
        for (int f = 0; f < ARC_DLG_FIELDS; f++) {
            emit_c(buf, cap, &w, '{');
            emit(buf, cap, &w, sp[f], ln[f]);
            emit_c(buf, cap, &w, '}');
        }
        if (e->extra_count) { emit(buf, cap, &w, e->extra, e->extra_len); }
        emit_c(buf, cap, &w, '\n');
    }
    return (long)w;
}
