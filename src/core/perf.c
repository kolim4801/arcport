/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _DEFAULT_SOURCE /* getrusage + sysconf under -std=c11 */
#include "core/perf.h"
#include <stdlib.h>
#include <math.h>
#include <string.h>
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#include <unistd.h>
#define ARC_HAVE_POSIX 1
#endif

/* --- percentiles ---------------------------------------------------------- */

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

void arc_perf_sort_u32(uint32_t *a, size_t n)
{
    if (a && n > 1) qsort(a, n, sizeof *a, cmp_u32);
}

uint32_t arc_perf_percentile_sorted(const uint32_t *a, size_t n, int pct)
{
    if (!a || n == 0) return 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    /* Nearest-rank: rank = ceil(pct/100 * n), index = rank-1 (>= 0). */
    size_t rank = ((size_t)pct * n + 99) / 100;
    size_t idx = rank > 0 ? rank - 1 : 0;
    if (idx >= n) idx = n - 1;
    return a[idx];
}

int arc_perf_frame_percentiles(const arc_stats *s, double *p50_ms, double *p99_ms)
{
    if (p50_ms) *p50_ms = 0.0;
    if (p99_ms) *p99_ms = 0.0;
    if (!s || !s->frame_us || s->us_count == 0) return 0;
    if (s->us_count > SIZE_MAX / sizeof(uint32_t)) return 1;
    uint32_t *copy = malloc(s->us_count * sizeof *copy);
    if (!copy) return 1;
    memcpy(copy, s->frame_us, s->us_count * sizeof *copy);
    arc_perf_sort_u32(copy, s->us_count);
    if (p50_ms) *p50_ms = arc_perf_percentile_sorted(copy, s->us_count, 50) / 1000.0;
    if (p99_ms) *p99_ms = arc_perf_percentile_sorted(copy, s->us_count, 99) / 1000.0;
    free(copy);
    return 0;
}

/* --- process metrics ------------------------------------------------------ */

long arc_perf_cpu_cores(void)
{
#ifdef ARC_HAVE_POSIX
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n >= 1) return n;
#endif
    return 1;
}

/* Peak resident set (VmHWM) in MB, or -1. Prefers /proc/self/status (exact
 * VmHWM, perf-budget.md) and falls back to getrusage ru_maxrss. */
static double peak_rss_mb(void)
{
    FILE *f = fopen("/proc/self/status", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            long kb;
            if (sscanf(line, "VmHWM: %ld kB", &kb) == 1) {
                fclose(f);
                return (double)kb / 1024.0;
            }
        }
        fclose(f);
    }
#ifdef ARC_HAVE_POSIX
    {
        struct rusage ru;
        if (getrusage(RUSAGE_SELF, &ru) == 0) {
#ifdef __APPLE__
            return (double)ru.ru_maxrss / (1024.0 * 1024.0); /* bytes on Darwin */
#else
            return (double)ru.ru_maxrss / 1024.0;            /* KiB on Linux */
#endif
        }
    }
#endif
    return -1.0;
}

void arc_perf_sample_proc(arc_perf_proc *p, double wall_ms)
{
    memset(p, 0, sizeof *p);
    p->wall_ms = wall_ms;
    p->cpu_cores = arc_perf_cpu_cores();
#ifdef ARC_HAVE_POSIX
    {
        struct rusage ru;
        if (getrusage(RUSAGE_SELF, &ru) == 0) {
            p->cpu_ms_total = (double)ru.ru_utime.tv_sec * 1000.0
                            + (double)ru.ru_utime.tv_usec / 1000.0
                            + (double)ru.ru_stime.tv_sec * 1000.0
                            + (double)ru.ru_stime.tv_usec / 1000.0;
            p->have_cpu = 1;
        }
    }
#endif
    {
        double rss = peak_rss_mb();
        if (rss >= 0.0) { p->peak_rss_mb = rss; p->have_rss = 1; }
    }
}

void arc_perf_proc_elapsed(arc_perf_proc *end, const arc_perf_proc *start)
{
    end->have_cpu = end->have_cpu && start->have_cpu;
    end->cpu_ms_total = end->have_cpu
        ? end->cpu_ms_total - start->cpu_ms_total : 0.0;
}

/* --- CSV emission --------------------------------------------------------- */

static void row(FILE *o, const char *field, double value, const char *unit)
{
    fprintf(o, "%s,%.3f,%s\n", field, value, unit);
}

int arc_perf_write_csv(FILE *out, const arc_stats *s, const arc_perf_proc *p)
{
    double p50 = 0.0, p99 = 0.0, avg = 0.0;
    int have_pct = (arc_perf_frame_percentiles(s, &p50, &p99) == 0);
    if (s->frames) avg = s->sum_ms / (double)s->frames;
    double upf = s->frames ? (double)s->tex_uploads / (double)s->frames : 0.0;
    long cores = p->cpu_cores > 0 ? p->cpu_cores : 1;

    /* renderer carries a string value, so it rides a '#' comment the numeric
     * stats loader skips; the compare only gates numeric fields. */
    if (fprintf(out, "#renderer,%s\n", s->renderer[0] ? s->renderer : "?") < 0)
        return 1;
    if (fprintf(out, "field,value,unit\n") < 0) return 1;

    row(out, "frames", (double)s->frames, "count");
    row(out, "wall_ms", p->wall_ms, "ms");
    if (have_pct) {
        row(out, "frame_ms_p50", p50, "ms");
        row(out, "frame_ms_p99", p99, "ms");
    }
    row(out, "frame_ms_avg", avg, "ms");
    row(out, "frame_ms_max", s->max_ms, "ms");
    row(out, "cpu_cores", (double)cores, "count");
    if (p->have_cpu) {
        row(out, "cpu_ms_total", p->cpu_ms_total, "ms");
        row(out, "cpu_ms_per_core", p->cpu_ms_total / (double)cores, "ms");
        row(out, "cpu_util_cores",
            p->wall_ms > 0.0 ? p->cpu_ms_total / p->wall_ms : 0.0, "cores");
    }
    if (p->have_rss) row(out, "peak_rss_mb", p->peak_rss_mb, "MB");
    row(out, "art_cache_mb", (double)s->cache_bytes / (1024.0 * 1024.0), "MB");
    row(out, "art_cache_peak_mb",
        (double)s->cache_peak_bytes / (1024.0 * 1024.0), "MB");
    row(out, "art_cache_budget_mb",
        (double)s->cache_budget / (1024.0 * 1024.0), "MB");
    row(out, "art_cache_evicts", (double)s->cache_evicts, "count");
    row(out, "art_cache_hits", (double)s->cache_hits, "count");
    row(out, "art_cache_misses", (double)s->cache_misses, "count");
    row(out, "cache_art_bytes",
        (double)s->cache_tag_bytes[ARC_CACHE_TAG_ART], "bytes");
    row(out, "cache_art_hits",
        (double)s->cache_tag_hits[ARC_CACHE_TAG_ART], "count");
    row(out, "cache_art_misses",
        (double)s->cache_tag_misses[ARC_CACHE_TAG_ART], "count");
    row(out, "cache_art_evicts",
        (double)s->cache_tag_evicts[ARC_CACHE_TAG_ART], "count");
    row(out, "cache_sector_bytes",
        (double)s->cache_tag_bytes[ARC_CACHE_TAG_SECTOR], "bytes");
    row(out, "cache_sector_hits",
        (double)s->cache_tag_hits[ARC_CACHE_TAG_SECTOR], "count");
    row(out, "cache_sector_misses",
        (double)s->cache_tag_misses[ARC_CACHE_TAG_SECTOR], "count");
    row(out, "cache_sector_evicts",
        (double)s->cache_tag_evicts[ARC_CACHE_TAG_SECTOR], "count");
    row(out, "tex_uploads_per_frame", upf, "ratio");
    row(out, "upload_bytes", (double)s->upload_bytes, "bytes");

    return ferror(out) ? 1 : 0;
}

int arc_perf_write_csv_path(const char *path, const arc_stats *s,
                            const arc_perf_proc *p)
{
    FILE *f = fopen(path, "w");
    if (!f) return 1;
    int rc = arc_perf_write_csv(f, s, p);
    if (fclose(f) != 0) rc = 1;
    return rc;
}

/* --- budget compare ------------------------------------------------------- */

/* Trim leading/trailing ASCII whitespace in place; returns the start. */
static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == ' ' || s[n-1] == '\t' ||
                     s[n-1] == '\r' || s[n-1] == '\n')) s[--n] = '\0';
    return s;
}

static int parse_double(const char *s, double *out)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || !isfinite(v)) return -1; /* empty or nonfinite */
    while (*end == ' ' || *end == '\t') end++;
    if (*end != '\0') return -1;       /* trailing junk */
    *out = v;
    return 0;
}

int arc_perf_load_stats(const char *path, arc_perf_kv *out, int max)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    int n = 0;
    while (n < max && fgets(line, sizeof line, f)) {
        char *p = trim(line);
        if (*p == '#' || *p == '\0') continue;
        char *comma = strchr(p, ',');
        if (!comma) continue;
        *comma = '\0';
        char *field = trim(p);
        char *rest = comma + 1;
        char *comma2 = strchr(rest, ',');
        if (comma2) *comma2 = '\0';   /* drop the unit column */
        double v;
        if (parse_double(trim(rest), &v) != 0) continue; /* e.g. the header */
        size_t fl = strlen(field);
        if (fl == 0 || fl >= sizeof out[n].field) continue;
        memcpy(out[n].field, field, fl + 1);
        out[n].value = v;
        n++;
    }
    fclose(f);
    return n;
}

int arc_perf_load_limits(const char *path, arc_perf_limit *out, int max)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    int n = 0, rc = 0;
    while (n < max && fgets(line, sizeof line, f)) {
        char *p = trim(line);
        if (*p == '#' || *p == '\0') continue;
        char *c1 = strchr(p, ',');
        if (!c1) { rc = -2; break; }
        *c1 = '\0';
        char *c2 = strchr(c1 + 1, ',');
        if (!c2) { rc = -2; break; }
        *c2 = '\0';
        char *field = trim(p);
        char *op = trim(c1 + 1);
        double lim;
        if (parse_double(trim(c2 + 1), &lim) != 0) { rc = -2; break; }
        int opc;
        if (strcmp(op, "le") == 0) opc = ARC_PERF_LE;
        else if (strcmp(op, "ge") == 0) opc = ARC_PERF_GE;
        else if (strcmp(op, "eq") == 0) opc = ARC_PERF_EQ;
        else { rc = -2; break; }
        size_t fl = strlen(field);
        if (fl == 0 || fl >= sizeof out[n].field) { rc = -2; break; }
        memcpy(out[n].field, field, fl + 1);
        out[n].op = opc;
        out[n].limit = lim;
        n++;
    }
    fclose(f);
    return rc ? rc : n;
}

static const char *op_str(int op)
{
    switch (op) {
    case ARC_PERF_LE: return "<=";
    case ARC_PERF_GE: return ">=";
    case ARC_PERF_EQ: return "==";
    default:          return "?";
    }
}

static int passes(double value, int op, double limit)
{
    switch (op) {
    case ARC_PERF_LE: return value <= limit;
    case ARC_PERF_GE: return value >= limit;
    case ARC_PERF_EQ: return value == limit;
    default:          return 0;
    }
}

int arc_perf_check(const arc_perf_kv *kv, int nkv,
                   const arc_perf_limit *lim, int nlim, FILE *out)
{
    int fail = 0;
    fprintf(out, "%-22s %-12s %-12s %s\n", "metric", "result", "threshold", "status");
    fprintf(out, "----------------------------------------------------------------\n");
    for (int i = 0; i < nlim; i++) {
        const arc_perf_kv *hit = NULL;
        for (int j = 0; j < nkv; j++) {
            if (strcmp(kv[j].field, lim[i].field) == 0) { hit = &kv[j]; break; }
        }
        char thr[32];
        snprintf(thr, sizeof thr, "%s%.3f", op_str(lim[i].op), lim[i].limit);
        if (!hit) {
            fprintf(out, "%-22s %-12s %-12s %s\n",
                    lim[i].field, "n/a", thr, "MISSING");
            fail++;
            continue;
        }
        int ok = passes(hit->value, lim[i].op, lim[i].limit);
        char res[32];
        snprintf(res, sizeof res, "%.3f", hit->value);
        fprintf(out, "%-22s %-12s %-12s %s\n",
                lim[i].field, res, thr, ok ? "ok" : "FAIL");
        if (!ok) fail++;
    }
    fprintf(out, "----------------------------------------------------------------\n");
    fprintf(out, "%s\n", fail ? "PERF: FAIL" : "PERF: PASS");
    return fail;
}
