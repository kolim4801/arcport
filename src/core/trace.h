/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Deterministic CSV trace (B-041).
 *
 * Columns: tick,sim_ms,event,value. Integer only — no pointers, no float, LF
 * line endings, C locale — so the same scripted input produces a byte-identical
 * file on any architecture (D-025 exact logic ticks, D-026 arch-transitive).
 * `event` is a short fixed token supplied by the caller; it must not contain a
 * comma or newline (callers use literals only). */
#ifndef ARCPORT_TRACE_H
#define ARCPORT_TRACE_H
#include <stdint.h>
#include <stdio.h>

typedef struct {
    FILE *f;
    int   owned; /* 1 if we fopen'd f and must fclose it */
} arc_trace;

/* Open `path` ("-" = stdout) and write the header row. Returns 0 on success. */
int arc_trace_open(arc_trace *t, const char *path);

/* Append one row. */
void arc_trace_event(arc_trace *t, uint64_t tick, uint64_t sim_ms,
                     const char *event, int64_t value);

/* Flush and close. Returns 0 on success (write + close both OK). */
int arc_trace_close(arc_trace *t);

#endif
