/* SPDX-License-Identifier: GPL-3.0-or-later */
/* MES reader. See mes.h and docs/spec/fmt-mes.md (SA-03). */
#include "fmt/mes.h"

#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"

struct arc_mes {
    char          *copy;      /* owned verbatim copy of the source bytes          */
    size_t         copy_len;
    arc_mes_entry *entries;   /* file order                                       */
    size_t         count;
    size_t         cap;
    uint32_t      *order;     /* entry indices sorted by (index, file order)      */
};

static int is_ws(unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v'; }

/* Parse the whole span [s,e) as a signed 32-bit integer (ASCII, optional sign,
 * surrounding whitespace allowed). Returns 0 and sets *out on success. */
static int parse_index(const char *s, const char *e, int32_t *out)
{
    while (s < e && is_ws((unsigned char)*s)) { s++; }
    while (e > s && is_ws((unsigned char)e[-1])) { e--; }
    if (s == e) { return -1; }
    int neg = 0;
    if (*s == '+' || *s == '-') { neg = (*s == '-'); s++; }
    if (s == e) { return -1; }
    long long v = 0;
    for (; s < e; s++) {
        if (*s < '0' || *s > '9') { return -1; }
        v = v * 10 + (*s - '0');
        if (v > 2147483648LL) { return -1; }  /* out of int32 range */
    }
    if (neg) { v = -v; }
    if (v < -2147483648LL || v > 2147483647LL) { return -1; }
    *out = (int32_t)v;
    return 0;
}

static int push_entry(arc_mes *m, const arc_mes_entry *e)
{
    if (m->count == m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 64;
        arc_mes_entry *p = realloc(m->entries, cap * sizeof *p);
        if (!p) { return ARC_FMT_ENOMEM; }
        m->entries = p;
        m->cap = cap;
    }
    m->entries[m->count++] = *e;
    return ARC_FMT_OK;
}

/* Parse one physical line [line, end) and append an entry if it is well-formed.
 * Pointers are into m->copy. SA-03 §3 classification rules. */
static int parse_line(arc_mes *m, const char *line, const char *end)
{
    const char *p = line;
    while (p < end && is_ws((unsigned char)*p)) { p++; }
    if (p >= end || *p != '{') { return ARC_FMT_OK; }  /* blank / prose / comment */

    /* Collect up to 3 brace-delimited tokens (non-nesting; one physical line =
     * one entry, SA-03 §4). A 4th+ token, if present, is ignored (§3.4). */
    const char *tok[3];
    size_t      tlen[3];
    int         ntok = 0;
    while (p < end && ntok < 3) {
        if (*p != '{') { p++; continue; }
        const char *start = ++p;
        while (p < end && *p != '}') { p++; }
        if (p >= end) { break; }               /* unterminated token -> stop */
        tok[ntok]  = start;
        tlen[ntok] = (size_t)(p - start);
        ntok++;
        p++;                                    /* skip '}' */
    }
    if (ntok < 2) { return ARC_FMT_OK; }        /* need at least {index}{text} */

    int32_t idx;
    if (parse_index(tok[0], tok[0] + tlen[0], &idx) != 0) {
        return ARC_FMT_OK;                      /* first token not an int -> skip */
    }

    arc_mes_entry e;
    e.index = idx;
    e.order = m->count;
    if (ntok >= 3) {                            /* {index}{sound}{text} */
        e.sound = tok[1]; e.sound_len = tlen[1];
        e.text  = tok[2]; e.text_len  = tlen[2];
    } else {                                    /* {index}{text} */
        e.sound = NULL; e.sound_len = 0;
        e.text  = tok[1]; e.text_len  = tlen[1];
    }
    return push_entry(m, &e);
}

/* qsort comparator: by index, then file order (both unique-per-order => stable
 * total order, so lookup is deterministic). */
static const arc_mes_entry *g_entries;  /* set under a single-threaded sort */
static int cmp_order(const void *pa, const void *pb)
{
    const arc_mes_entry *a = &g_entries[*(const uint32_t *)pa];
    const arc_mes_entry *b = &g_entries[*(const uint32_t *)pb];
    if (a->index != b->index) { return a->index < b->index ? -1 : 1; }
    if (a->order != b->order) { return a->order < b->order ? -1 : 1; }
    return 0;
}

arc_mes *arc_mes_parse(const uint8_t *buf, size_t len, int *err)
{
    if (!buf) { if (err) { *err = ARC_FMT_EINVAL; } return NULL; }

    arc_mes *m = calloc(1, sizeof *m);
    if (!m) { if (err) { *err = ARC_FMT_ENOMEM; } return NULL; }

    m->copy = malloc(len ? len : 1);
    if (!m->copy) { free(m); if (err) { *err = ARC_FMT_ENOMEM; } return NULL; }
    if (len) { memcpy(m->copy, buf, len); }
    m->copy_len = len;

    /* Split into physical lines on '\n'; parse each (\r handled as whitespace). */
    const char *s = m->copy, *e = m->copy + len;
    while (s < e) {
        const char *nl = memchr(s, '\n', (size_t)(e - s));
        const char *line_end = nl ? nl : e;
        int rc = parse_line(m, s, line_end);
        if (rc != ARC_FMT_OK) { arc_mes_free(m); if (err) { *err = rc; } return NULL; }
        s = nl ? nl + 1 : e;
    }

    if (m->count) {
        m->order = malloc(m->count * sizeof *m->order);
        if (!m->order) { arc_mes_free(m); if (err) { *err = ARC_FMT_ENOMEM; } return NULL; }
        for (size_t i = 0; i < m->count; i++) { m->order[i] = (uint32_t)i; }
        g_entries = m->entries;
        qsort(m->order, m->count, sizeof *m->order, cmp_order);
        g_entries = NULL;
    }
    if (err) { *err = ARC_FMT_OK; }
    return m;
}

void arc_mes_free(arc_mes *m)
{
    if (!m) { return; }
    free(m->copy);
    free(m->entries);
    free(m->order);
    free(m);
}

size_t arc_mes_count(const arc_mes *m) { return m ? m->count : 0; }

const arc_mes_entry *arc_mes_at(const arc_mes *m, size_t i)
{
    return (m && i < m->count) ? &m->entries[i] : NULL;
}

const arc_mes_entry *arc_mes_lookup(const arc_mes *m, int32_t index)
{
    if (!m || !m->count) { return NULL; }
    /* Binary search the sorted `order` array; on a tie the lowest file order
     * sorts first, so walking left to the first match gives first-wins (M2). */
    size_t lo = 0, hi = m->count;              /* [lo, hi) */
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int32_t v = m->entries[m->order[mid]].index;
        if (v < index)      { lo = mid + 1; }
        else                { hi = mid; }       /* v >= index: keep searching left */
    }
    if (lo >= m->count) { return NULL; }
    const arc_mes_entry *cand = &m->entries[m->order[lo]];
    return cand->index == index ? cand : NULL;
}

size_t arc_mes_index_bytes(const arc_mes *m)
{
    if (!m) { return 0; }
    return sizeof *m + m->copy_len +
           m->cap * sizeof(arc_mes_entry) +
           m->count * sizeof(uint32_t);
}

static int mes_int_cmp(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

int arc_mes_probe(const uint8_t *buf, size_t len, arc_mes_line_cb line_cb,
                  void *user, arc_mes_probe_info *out)
{
    if (!buf && len) { return ARC_FMT_EINVAL; }
    if (!out) { return ARC_FMT_EINVAL; }
    memset(out, 0, sizeof *out);
    if (!len) { return ARC_FMT_OK; }

    /* Line-by-line metrics and line-level brace balance */
    size_t file_open = 0, file_close = 0;
    for (size_t p = 0; p < len;) {
        size_t e = p;
        while (e < len && buf[e] != '\n') { e++; }
        size_t line_len = e - p;
        if (line_len && buf[e - 1] == '\r') { line_len--; }
        out->total_lines++;
        if (line_cb) { line_cb(line_len, user); }
        if (line_len > 1024) { out->lines_over_1024++; }
        if (line_len > 2048) { out->lines_over_2048++; }

        size_t ob = 0, cb = 0;
        for (size_t i = p; i < e; i++) {
            if (buf[i] == '{') { ob++; file_open++; }
            else if (buf[i] == '}') { cb++; file_close++; }
        }
        if (ob != cb) {
            out->lines_unbalanced_braces++;
            out->unbalanced_braces += (ob > cb ? (uint32_t)(ob - cb) : (uint32_t)(cb - ob));
        }

        p = (e < len) ? e + 1 : e;
    }

    if (file_open != file_close || out->lines_unbalanced_braces > 0) {
        out->has_unbalanced_braces = 1;
    }

    /* Duplicate indices via arc_mes_parse */
    int rc = 0;
    arc_mes *m = arc_mes_parse(buf, len, &rc);
    if (m) {
        size_t entries = arc_mes_count(m);
        out->total_entries = (uint32_t)entries;
        if (entries > 1) {
            int32_t *ids = malloc(entries * sizeof *ids);
            if (ids) {
                for (size_t i = 0; i < entries; i++) {
                    ids[i] = arc_mes_at(m, i)->index;
                }
                qsort(ids, entries, sizeof *ids, mes_int_cmp);
                for (size_t i = 1; i < entries; i++) {
                    if (ids[i] == ids[i - 1]) {
                        out->duplicate_indices_count++;
                        if (i == 1 || ids[i] != ids[i - 2]) {
                            out->duplicate_keys_count++;
                        }
                    }
                }
                free(ids);
            }
        }
        if (out->duplicate_indices_count > 0) {
            out->has_duplicates = 1;
        }
        arc_mes_free(m);
    }

    /* Multiline tokens and candidate entries spanning newlines */
    size_t i = 0;
    while (i < len) {
        while (i < len && buf[i] != '{') { i++; }
        if (i >= len) { break; }
        size_t tok1_start = ++i;
        int tok1_has_nl = 0;
        while (i < len && buf[i] != '}' && buf[i] != '{') {
            if (buf[i] == '\n') { tok1_has_nl = 1; }
            i++;
        }
        if (i >= len || buf[i] != '}') {
            continue;
        }
        if (tok1_has_nl) { out->multiline_tokens++; }
        size_t tok1_end = i++;

        int32_t idx = 0;
        if (parse_index((const char *)buf + tok1_start, (const char *)buf + tok1_end, &idx) == 0) {
            int entry_spanned_nl = tok1_has_nl;
            int ntok = 1;
            while (i < len && ntok < 3) {
                int saw_nl = 0;
                while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' ||
                                   buf[i] == '\f' || buf[i] == '\v')) {
                    i++;
                }
                if (i < len && buf[i] == '\n') {
                    saw_nl = 1;
                    if (ntok >= 2) {
                        break;
                    }
                    while (i < len && (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' ||
                                       buf[i] == '\f' || buf[i] == '\v' || buf[i] == '\n')) {
                        i++;
                    }
                }
                if (i >= len || buf[i] != '{') { break; }
                if (saw_nl) { entry_spanned_nl = 1; }
                i++; /* past '{' */
                int tok_has_nl = 0;
                while (i < len && buf[i] != '}' && buf[i] != '{') {
                    if (buf[i] == '\n') { tok_has_nl = 1; }
                    i++;
                }
                if (i >= len || buf[i] != '}') {
                    break;
                }
                if (tok_has_nl) {
                    out->multiline_tokens++;
                    entry_spanned_nl = 1;
                }
                i++; /* past '}' */
                ntok++;
            }
            if (entry_spanned_nl && ntok >= 2) {
                out->entries_spanning_newlines++;
            }
        }
    }

    return ARC_FMT_OK;
}
