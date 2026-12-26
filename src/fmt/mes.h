/* SPDX-License-Identifier: GPL-3.0-or-later */
/* MES message / text-table reader (SA-03, docs/spec/fmt-mes.md), B-009.
 *
 * Parses a `{index}{text}` / `{index}{sound}{text}` message file (SA-03 §2)
 * into an ordered entry list plus a secondary index for O(log n) lookup by
 * integer key. arc_mes_parse() copies the source bytes once into the arc_mes
 * object, so the caller may free its own buffer immediately; every entry's
 * `text`/`sound` are (ptr,len) spans into that owned copy — the **original
 * bytes are retained verbatim** (no transcoding), which keeps the data lossless
 * while the code page stays open (SA-03 §5 / spike M4).
 *
 * Robust to comment lines, blank lines and non-`{` prose (SA-03 §3): only
 * well-formed `{int}{...}` lines become entries. Spans are NOT NUL-terminated;
 * use the paired length. */
#ifndef ARCPORT_FMT_MES_H
#define ARCPORT_FMT_MES_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t     index;       /* entry key (first token, parsed as a signed int) */
    const char *sound;       /* middle token of a 3-token line, else NULL       */
    size_t      sound_len;
    const char *text;        /* last token (the message); never NULL, may be "" */
    size_t      text_len;
    size_t      order;       /* 0-based position in file order (stable key)     */
} arc_mes_entry;

typedef struct arc_mes arc_mes;

/* Parse `buf`/`len` into a new arc_mes (caller frees with arc_mes_free). On
 * failure returns NULL and, if err != NULL, stores an ARC_FMT_E* code in *err
 * (only EINVAL / ENOMEM are possible — malformed lines are skipped, not fatal). */
arc_mes *arc_mes_parse(const uint8_t *buf, size_t len, int *err);
void     arc_mes_free(arc_mes *m);

size_t               arc_mes_count(const arc_mes *m);        /* entries kept      */
const arc_mes_entry *arc_mes_at(const arc_mes *m, size_t i); /* file order        */

/* O(log n) lookup by key. If the index is duplicated, returns the entry with
 * the lowest file order (first-wins); all duplicates remain visible via
 * arc_mes_at(). First- vs last-wins is SA-03 spike M2 — see fmt-mes.md. */
const arc_mes_entry *arc_mes_lookup(const arc_mes *m, int32_t index);

/* Bytes held by the parsed table (owned file copy + entry/index arrays). */
size_t arc_mes_index_bytes(const arc_mes *m);

/* Aggregate-only B-068 probe results (counts/aggregates only). */
typedef struct {
    uint32_t total_lines;
    uint32_t lines_over_1024;
    uint32_t lines_over_2048;
    uint32_t total_entries;
    uint32_t duplicate_indices_count;    /* total extra duplicate occurrences */
    uint32_t duplicate_keys_count;       /* distinct keys appearing > 1 time */
    int      has_duplicates;
    uint32_t entries_spanning_newlines;  /* entries starting with {int} spanning a newline */
    uint32_t multiline_tokens;           /* tokens {...} containing \n */
    uint32_t unbalanced_braces;          /* total unmatched brace occurrences */
    uint32_t lines_unbalanced_braces;    /* physical lines where count('{') != count('}') */
    int      has_unbalanced_braces;
} arc_mes_probe_info;

typedef void (*arc_mes_line_cb)(size_t line_len, void *user);

/* Aggregate-only B-068 probe analysis for a MES buffer. Populates *out with
 * counts only. Calls line_cb for each line length if line_cb != NULL.
 * Returns ARC_FMT_OK or ARC_FMT_E*. */
int arc_mes_probe(const uint8_t *buf, size_t len, arc_mes_line_cb line_cb,
                  void *user, arc_mes_probe_info *out);

#endif /* ARCPORT_FMT_MES_H */
