/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Parity metric math for parity-compare (B-031).
 *
 * Operates on raw RGBA buffers and CSV files only — no PNG/zlib dependency — so
 * it can be unit-tested directly. Floating point is allowed here: this is an
 * offline comparison tool, not sim state. Thresholds/definitions follow
 * docs/plan/parity.md. */
#ifndef ARCPORT_PARITY_METRICS_H
#define ARCPORT_PARITY_METRICS_H
#include <stddef.h>

typedef struct {
    int    max_delta;  /* max abs channel delta over all pixels (0..255) */
    double pct_over;   /* % of pixels where any channel delta > delta_thresh */
    double ssim;       /* mean SSIM over 8x8 luma windows (1.0 = identical) */
} arc_metrics;

/* Compare two RGBA buffers of identical size. Returns 0 on success, -1 if sizes
 * are invalid. */
int arc_image_metrics(const unsigned char *a, const unsigned char *b,
                      int w, int h, int delta_thresh, arc_metrics *out);

/* Compare two trace CSVs. Logic columns must match exactly (D-025); any column
 * whose header name contains "wall" is treated as milliseconds and compared
 * within `wall_tol_ms` (D-025: ±1 presented frame). Returns 0 if within
 * tolerance, nonzero otherwise; a human-readable reason is written to `msg`. */
int arc_csv_compare(const char *path_a, const char *path_b, double wall_tol_ms,
                    char *msg, size_t msglen);

#endif
