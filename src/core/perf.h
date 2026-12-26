/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Perf-budget reporting: percentiles, CSV emission and a budget pass/fail
 * check (B-042, R11 / D-036, perf-budget.md).
 *
 * This is the diagnostics layer on top of arc_stats (src/core/stats.h): it
 * turns the collected frame-time samples + process metrics into the perf-budget
 * fields, writes them as a machine-readable CSV (--stats-csv), and compares a
 * stats CSV against a thresholds file, printing a parity-compare-style table.
 *
 * All of this runs at report time or in the perf-check tool — NEVER on the
 * per-frame hot path (D-025/D-026/D-036), so heap and floating point are fine
 * here (same stance as stats.c). Pure C11 + libc only (stays in arccore). */
#ifndef ARCPORT_PERF_H
#define ARCPORT_PERF_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "core/stats.h"

/* --- percentiles over unsigned samples (unit-tested in isolation) --------- */

/* Sort `a[0..n)` ascending in place (qsort wrapper; report-time, not hot). */
void arc_perf_sort_u32(uint32_t *a, size_t n);

/* Nearest-rank p-th percentile (pct in 0..100) of an ascending-sorted array.
 * Returns 0 when n == 0. pct is clamped to [0,100]. */
uint32_t arc_perf_percentile_sorted(const uint32_t *a, size_t n, int pct);

/* Convenience: p50/p99 of a stats object's frame-time ring, in milliseconds.
 * Copies+sorts the samples (one heap alloc at report time, no mutation of `s`).
 * Returns 0 on success (including when there are no samples; outputs are 0.0),
 * or nonzero on allocation failure. Either out pointer may be NULL. */
int arc_perf_frame_percentiles(const arc_stats *s, double *p50_ms, double *p99_ms);

/* --- process metrics ------------------------------------------------------ */

/* Online CPU count (>= 1); 1 if it cannot be determined. */
long arc_perf_cpu_cores(void);

typedef struct {
    double wall_ms;      /* total wall time of the measured run (caller-supplied) */
    double cpu_ms_total; /* process user+sys CPU time, ms */
    long   cpu_cores;    /* online CPUs (>= 1) */
    double peak_rss_mb;  /* VmHWM (or ru_maxrss), MB */
    int    have_cpu;     /* 1 if cpu_ms_total is valid */
    int    have_rss;     /* 1 if peak_rss_mb is valid */
} arc_perf_proc;

/* Fill *p from the OS (getrusage CPU + /proc/self/status VmHWM, ru_maxrss
 * fallback). wall_ms is passed through verbatim. */
void arc_perf_sample_proc(arc_perf_proc *p, double wall_ms);

/* Subtract a loop-entry CPU sample; retain lifetime peak RSS. */
void arc_perf_proc_elapsed(arc_perf_proc *end, const arc_perf_proc *start);

/* --- CSV emission (the --stats-csv output) -------------------------------- */

/* Write the perf-budget fields as `field,value,unit` CSV rows (header first) to
 * `out` / `path`. Returns 0 on success, nonzero on IO error. The frame-time
 * percentiles come from `s`; the process metrics from `p`. */
int arc_perf_write_csv(FILE *out, const arc_stats *s, const arc_perf_proc *p);
int arc_perf_write_csv_path(const char *path, const arc_stats *s,
                            const arc_perf_proc *p);

/* --- budget compare (the perf-check tool, unit-tested in isolation) ------- */

enum arc_perf_op { ARC_PERF_LE = 0, ARC_PERF_GE = 1, ARC_PERF_EQ = 2 };

typedef struct {
    char field[48];
    int  op;      /* enum arc_perf_op */
    double limit;
} arc_perf_limit;

typedef struct {
    char field[48];
    double value;
} arc_perf_kv;

/* Load a stats CSV (`field,value,unit`, '#'/header/non-numeric rows skipped)
 * into `out` (capacity `max`). Returns the count, or -1 on IO error. */
int arc_perf_load_stats(const char *path, arc_perf_kv *out, int max);

/* Load a thresholds file (`field,op,limit`; op one of le/ge/eq; '#' comments
 * and blank lines skipped) into `out` (capacity `max`). Returns the count, -1
 * on IO error, -2 on a malformed row. */
int arc_perf_load_limits(const char *path, arc_perf_limit *out, int max);

/* Compare each limit against the matching stats value and print a parity-style
 * table (`metric result threshold status`) to `out`. A missing field is a
 * failure. Returns the number of failing checks (0 = all pass). */
int arc_perf_check(const arc_perf_kv *kv, int nkv,
                   const arc_perf_limit *lim, int nlim, FILE *out);

#endif /* ARCPORT_PERF_H */
