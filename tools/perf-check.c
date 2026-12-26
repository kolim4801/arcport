/* SPDX-License-Identifier: GPL-3.0-or-later */
/* perf-check (B-042): compare a --stats-csv perf report against the perf-budget
 * thresholds and print a per-field pass/fail table, in the same shape as
 * tools/parity-compare (D-036, docs/plan/perf-budget.md).
 *
 * The stats CSV is produced by `arcport --frames N --stats-csv FILE`; the
 * thresholds default to docs/plan/perf-budget.limits (`field,op,limit`) and are
 * overridable with --budget. Nothing is committed (LEGAL §6): both inputs are
 * run artefacts. The arm64 VM / cgroup proxy over-reports headroom — a proxy
 * pass is necessary, not sufficient; the real VIM1S is the authority (B-048).
 *
 * exit: 0 all pass, 1 a field failed/was missing, 2 usage/IO error. */
#include "core/perf.h"
#include <stdio.h>
#include <string.h>

#define MAX_KV     64
#define MAX_LIMITS 64

static void usage(FILE *o)
{
    fputs(
        "usage: perf-check --stats FILE.csv [--budget FILE.limits]\n"
        "  --stats FILE    perf CSV from `arcport --stats-csv` (field,value,unit)\n"
        "  --budget FILE   thresholds (field,op,limit); op one of le/ge/eq\n"
        "                  (default docs/plan/perf-budget.limits)\n"
        "exit: 0 all pass, 1 a field failed/missing, 2 usage/IO error\n", o);
}

int main(int argc, char **argv)
{
    const char *stats = NULL;
    const char *budget = "docs/plan/perf-budget.limits";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--stats") == 0 && i + 1 < argc) {
            stats = argv[++i];
        } else if (strcmp(argv[i], "--budget") == 0 && i + 1 < argc) {
            budget = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0) {
            usage(stdout); return 0;
        } else {
            fprintf(stderr, "perf-check: bad argument '%s'\n", argv[i]);
            usage(stderr); return 2;
        }
    }
    if (!stats) { usage(stderr); return 2; }

    arc_perf_kv kv[MAX_KV];
    int nkv = arc_perf_load_stats(stats, kv, MAX_KV);
    if (nkv < 0) {
        fprintf(stderr, "perf-check: cannot read stats CSV: %s\n", stats);
        return 2;
    }

    arc_perf_limit lim[MAX_LIMITS];
    int nlim = arc_perf_load_limits(budget, lim, MAX_LIMITS);
    if (nlim == -1) {
        fprintf(stderr, "perf-check: cannot read budget file: %s\n", budget);
        return 2;
    }
    if (nlim == -2) {
        fprintf(stderr, "perf-check: malformed budget file: %s\n", budget);
        return 2;
    }
    if (nlim == 0) {
        fprintf(stderr, "perf-check: no thresholds in %s\n", budget);
        return 2;
    }

    int fail = arc_perf_check(kv, nkv, lim, nlim, stdout);
    return fail ? 1 : 0;
}
