/* SPDX-License-Identifier: GPL-3.0-or-later */
/* parity-compare (B-031): compare two engine/oracle traces and/or two internal-
 * resolution PNG captures against the parity.md tolerances, print a per-metric
 * table, and exit nonzero if any metric fails.
 *
 * Runs on the user's own captures only; captures are never committed (LEGAL §6).
 * Defaults (overridable) come from docs/plan/parity.md:
 *   - trace: logic columns exact (D-025), wall columns within ±1 frame (~17 ms)
 *   - PNG:   ≥99% pixels within ±2/255, SSIM ≥0.995 */
#include "parity_metrics.h"
#include "parity_png.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Parse a full numeric string; reject empty, trailing junk, overflow and NaN. */
static int parse_double(const char *s, double *out)
{
    char *end;
    errno = 0;
    double v = strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || v != v) return -1;
    *out = v;
    return 0;
}

static int parse_int(const char *s, int *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < INT_MIN || v > INT_MAX) return -1;
    *out = (int)v;
    return 0;
}

static void usage(FILE *o)
{
    fputs(
        "usage: parity-compare [--trace A.csv B.csv] [--png A.png B.png] [thresholds]\n"
        "  --trace A B         compare two trace CSVs\n"
        "  --png A B           compare two internal-res PNGs\n"
        "  --wall-tol MS       wall-column tolerance (default 17)\n"
        "  --delta N           per-channel delta threshold (default 2)\n"
        "  --pct-over P        max %% pixels over delta (default 1.0)\n"
        "  --ssim S            min SSIM (default 0.995)\n"
        "exit: 0 all pass, 1 a metric failed, 2 usage/IO error\n", o);
}

int main(int argc, char **argv)
{
    const char *ta = NULL, *tb = NULL, *pa = NULL, *pb = NULL;
    double wall_tol = 17.0, pct_over_max = 1.0, ssim_min = 0.995;
    int delta_thresh = 2;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--trace") == 0 && i + 2 < argc) {
            ta = argv[++i]; tb = argv[++i];
        } else if (strcmp(argv[i], "--png") == 0 && i + 2 < argc) {
            pa = argv[++i]; pb = argv[++i];
        } else if (strcmp(argv[i], "--wall-tol") == 0 && i + 1 < argc) {
            if (parse_double(argv[++i], &wall_tol)) { fprintf(stderr, "parity-compare: bad value for --wall-tol: '%s'\n", argv[i]); return 2; }
        } else if (strcmp(argv[i], "--delta") == 0 && i + 1 < argc) {
            if (parse_int(argv[++i], &delta_thresh)) { fprintf(stderr, "parity-compare: bad value for --delta: '%s'\n", argv[i]); return 2; }
        } else if (strcmp(argv[i], "--pct-over") == 0 && i + 1 < argc) {
            if (parse_double(argv[++i], &pct_over_max)) { fprintf(stderr, "parity-compare: bad value for --pct-over: '%s'\n", argv[i]); return 2; }
        } else if (strcmp(argv[i], "--ssim") == 0 && i + 1 < argc) {
            if (parse_double(argv[++i], &ssim_min)) { fprintf(stderr, "parity-compare: bad value for --ssim: '%s'\n", argv[i]); return 2; }
        } else if (strcmp(argv[i], "--help") == 0) {
            usage(stdout); return 0;
        } else {
            fprintf(stderr, "parity-compare: bad argument '%s'\n", argv[i]);
            usage(stderr); return 2;
        }
    }
    if (!ta && !pa) { usage(stderr); return 2; }

    int fail = 0;
    printf("%-14s %-10s %-14s %s\n", "metric", "result", "threshold", "status");
    printf("--------------------------------------------------------\n");

    if (ta) {
        char msg[256];
        int rc = arc_csv_compare(ta, tb, wall_tol, msg, sizeof msg);
        if (rc && strstr(msg, "cannot read")) {
            fprintf(stderr, "parity-compare: %s\n", msg);
            return 2;
        }
        printf("%-14s %-10s wall<=%-7.0f %s  (%s)\n", "trace",
               rc ? "DIFF" : "match", wall_tol, rc ? "FAIL" : "ok", msg);
        if (rc) fail = 1;
    }

    if (pa) {
        const char *err = NULL;
        arc_image ia, ib;
        if (arc_png_read(pa, &ia, &err)) { fprintf(stderr, "parity-compare: %s: %s\n", pa, err); return 2; }
        if (arc_png_read(pb, &ib, &err)) { fprintf(stderr, "parity-compare: %s: %s\n", pb, err); arc_image_free(&ia); return 2; }
        if (ia.w != ib.w || ia.h != ib.h) {
            fprintf(stderr, "parity-compare: PNG size mismatch %dx%d vs %dx%d\n",
                    ia.w, ia.h, ib.w, ib.h);
            arc_image_free(&ia); arc_image_free(&ib);
            return 2;
        }
        arc_metrics m;
        arc_image_metrics(ia.rgba, ib.rgba, ia.w, ia.h, delta_thresh, &m);
        int d_fail = m.max_delta > 255;            /* informational row */
        int p_fail = m.pct_over > pct_over_max;
        int s_fail = m.ssim < ssim_min;
        printf("%-14s %-10d (<=255)        %s\n", "max_delta", m.max_delta, d_fail ? "FAIL" : "ok");
        printf("%-14s %-10.4f pct<=%-8.2f %s\n", "pct_over", m.pct_over, pct_over_max, p_fail ? "FAIL" : "ok");
        printf("%-14s %-10.5f ssim>=%-7.4f %s\n", "ssim", m.ssim, ssim_min, s_fail ? "FAIL" : "ok");
        if (p_fail || s_fail || d_fail) fail = 1;
        arc_image_free(&ia);
        arc_image_free(&ib);
    }

    printf("--------------------------------------------------------\n");
    printf("%s\n", fail ? "PARITY: FAIL" : "PARITY: PASS");
    return fail ? 1 : 0;
}
