/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "parity_metrics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double luma(const unsigned char *px)
{
    /* Rec.601 luma; coefficients as doubles (offline tool). */
    return 0.299 * px[0] + 0.587 * px[1] + 0.114 * px[2];
}

int arc_image_metrics(const unsigned char *a, const unsigned char *b,
                      int w, int h, int delta_thresh, arc_metrics *out)
{
    if (!a || !b || w <= 0 || h <= 0 || !out) return -1;
    size_t npix = (size_t)w * h;

    int max_delta = 0;
    size_t over = 0;
    for (size_t i = 0; i < npix; i++) {
        int pix_over = 0;
        for (int c = 0; c < 4; c++) {
            int d = a[i * 4 + c] - b[i * 4 + c];
            if (d < 0) d = -d;
            if (d > max_delta) max_delta = d;
            if (d > delta_thresh) pix_over = 1;
        }
        if (pix_over) over++;
    }
    out->max_delta = max_delta;
    out->pct_over = 100.0 * (double)over / (double)npix;

    /* Mean SSIM over non-overlapping 8x8 luma windows. */
    const double C1 = (0.01 * 255.0) * (0.01 * 255.0);
    const double C2 = (0.03 * 255.0) * (0.03 * 255.0);
    double ssim_sum = 0.0;
    long nwin = 0;
    for (int y = 0; y + 8 <= h; y += 8) {
        for (int x = 0; x + 8 <= w; x += 8) {
            double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
            for (int j = 0; j < 8; j++) {
                for (int k = 0; k < 8; k++) {
                    size_t idx = ((size_t)(y + j) * w + (x + k)) * 4;
                    double la = luma(a + idx), lb = luma(b + idx);
                    sa += la; sb += lb; saa += la * la; sbb += lb * lb; sab += la * lb;
                }
            }
            double n = 64.0;
            double ma = sa / n, mb = sb / n;
            double va = saa / n - ma * ma;
            double vb = sbb / n - mb * mb;
            double cov = sab / n - ma * mb;
            double s = ((2 * ma * mb + C1) * (2 * cov + C2)) /
                       ((ma * ma + mb * mb + C1) * (va + vb + C2));
            ssim_sum += s;
            nwin++;
        }
    }
    out->ssim = nwin ? ssim_sum / (double)nwin : 1.0;
    return 0;
}

/* --- CSV comparison --------------------------------------------------------- */

#define MAX_COLS 64

static char *read_text(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return NULL; }        /* short read = I/O error, not a complete file */
    if (memchr(buf, '\0', got)) { free(buf); return NULL; }   /* embedded NUL: not a text CSV, would truncate the compare */
    buf[got] = '\0';
    return buf;
}

/* Split `line` (NUL-terminated, no newline) into comma fields (in place). */
static int split(char *line, char *cols[], int max)
{
    int n = 0;
    char *p = line;
    cols[n++] = p;
    while (*p && n < max) {
        if (*p == ',') { *p = '\0'; cols[n++] = p + 1; }
        p++;
    }
    return n;
}

static char *next_line(char **cur)
{
    char *p = *cur;
    if (!*p) return NULL;
    char *start = p;
    while (*p && *p != '\n') p++;
    char *end = p;
    if (*p == '\n') p++;
    if (end > start && *(end - 1) == '\r') end--; /* strip CR of a CRLF file */
    *end = '\0';
    *cur = p;
    return start;
}

int arc_csv_compare(const char *path_a, const char *path_b, double wall_tol_ms,
                    char *msg, size_t msglen)
{
    char *ta = read_text(path_a), *tb = read_text(path_b);
    if (!ta || !tb) { snprintf(msg, msglen, "cannot read CSV file"); free(ta); free(tb); return 1; }

    int rc = 0;
    char *ca = ta, *cb = tb;
    char *ha = next_line(&ca), *hb = next_line(&cb);
    if (!ha || !hb) { snprintf(msg, msglen, "empty CSV"); rc = 1; goto done; }
    if (strcmp(ha, hb) != 0) { snprintf(msg, msglen, "header mismatch"); rc = 1; goto done; }

    char hbuf[1024];
    snprintf(hbuf, sizeof hbuf, "%s", ha);
    char *hcols[MAX_COLS];
    int ncol = split(hbuf, hcols, MAX_COLS);
    int is_wall[MAX_COLS];
    for (int i = 0; i < ncol; i++) is_wall[i] = strstr(hcols[i], "wall") != NULL;

    long row = 0;
    for (;;) {
        char *la = next_line(&ca), *lb = next_line(&cb);
        if (!la && !lb) break;
        if (!la || !lb) { snprintf(msg, msglen, "row count differs at row %ld", row); rc = 1; goto done; }
        row++;
        char *acols[MAX_COLS], *bcols[MAX_COLS];
        int na = split(la, acols, MAX_COLS), nb = split(lb, bcols, MAX_COLS);
        if (na != nb || na != ncol) { snprintf(msg, msglen, "column count differs at row %ld", row); rc = 1; goto done; }
        for (int i = 0; i < na; i++) {
            if (is_wall[i]) {
                char *ea, *eb;
                double va = strtod(acols[i], &ea), vb = strtod(bcols[i], &eb);
                if (ea == acols[i] || *ea || eb == bcols[i] || *eb || va != va || vb != vb) {
                    snprintf(msg, msglen, "wall column '%s' row %ld is not numeric", hcols[i], row);
                    rc = 1; goto done;
                }
                double d = va - vb; if (d < 0) d = -d;
                if (d > wall_tol_ms) {
                    snprintf(msg, msglen, "wall column '%s' row %ld differs by %.1f ms (> %.1f)",
                             hcols[i], row, d, wall_tol_ms);
                    rc = 1; goto done;
                }
            } else if (strcmp(acols[i], bcols[i]) != 0) {
                snprintf(msg, msglen, "logic column '%s' row %ld differs: '%s' vs '%s'",
                         hcols[i], row, acols[i], bcols[i]);
                rc = 1; goto done;
            }
        }
    }
    snprintf(msg, msglen, "%ld rows match", row);

done:
    free(ta);
    free(tb);
    return rc;
}
