/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-042 perf-harness unit tests: percentile math, CSV emission, and the
 * budget-compare logic, all on synthetic samples (no device, no game data).
 * Mirrors the field/threshold plumbing that `arcport --stats-csv` +
 * tools/perf-check use at runtime. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/perf.h"
#include "core/stats.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Find a field's value in a stats CSV load; returns 1 + sets *out if present. */
static int kv_get(const arc_perf_kv *kv, int n, const char *f, double *out)
{
    for (int i = 0; i < n; i++)
        if (strcmp(kv[i].field, f) == 0) { *out = kv[i].value; return 1; }
    return 0;
}

static void test_percentile(void)
{
    /* Sorted 1..100: nearest-rank p50 -> index 49 (=50), p99 -> index 98 (=99),
     * p100 -> 100, p0 -> 1. */
    uint32_t a[100];
    for (int i = 0; i < 100; i++) a[i] = (uint32_t)(100 - i); /* unsorted desc */
    arc_perf_sort_u32(a, 100);
    EXPECT(a[0] == 1 && a[99] == 100);
    EXPECT(arc_perf_percentile_sorted(a, 100, 50) == 50);
    EXPECT(arc_perf_percentile_sorted(a, 100, 99) == 99);
    EXPECT(arc_perf_percentile_sorted(a, 100, 100) == 100);
    EXPECT(arc_perf_percentile_sorted(a, 100, 0) == 1);

    /* Small even set {1,2,3,4}: p50 -> ceil(0.5*4)=2 -> index1 -> 2. */
    uint32_t b[4] = { 4, 1, 3, 2 };
    arc_perf_sort_u32(b, 4);
    EXPECT(arc_perf_percentile_sorted(b, 4, 50) == 2);
    EXPECT(arc_perf_percentile_sorted(b, 4, 99) == 4);

    /* Single + empty edge cases. */
    uint32_t one = 7;
    EXPECT(arc_perf_percentile_sorted(&one, 1, 50) == 7);
    EXPECT(arc_perf_percentile_sorted(NULL, 0, 50) == 0);
    EXPECT(arc_perf_percentile_sorted(a, 0, 50) == 0);
}

static void test_stats_percentiles(void)
{
    /* Feed frame times 10,20,...,1000 ms through the ring and read p50/p99. */
    arc_stats s;
    uint32_t ring[100];
    arc_stats_init(&s);
    arc_stats_set_samples(&s, ring, 100);
    for (int i = 1; i <= 100; i++) arc_stats_frame(&s, (double)i * 10.0);
    EXPECT(s.us_count == 100);
    double p50 = -1, p99 = -1;
    EXPECT(arc_perf_frame_percentiles(&s, &p50, &p99) == 0);
    EXPECT(p50 == 500.0);   /* 50th of 10..1000 ms */
    EXPECT(p99 == 990.0);

    /* No samples attached => 0 return (ok), both zero, no crash. */
    arc_stats s2;
    arc_stats_init(&s2);
    double z0 = -1, z1 = -1;
    EXPECT(arc_perf_frame_percentiles(&s2, &z0, &z1) == 0);
    EXPECT(z0 == 0.0 && z1 == 0.0);

    /* Ring wraps (cap 4, 10 frames): keeps the most recent 4 (70,80,90,100). */
    arc_stats s3;
    uint32_t r4[4];
    arc_stats_init(&s3);
    arc_stats_set_samples(&s3, r4, 4);
    for (int i = 1; i <= 10; i++) arc_stats_frame(&s3, (double)i * 10.0);
    EXPECT(s3.us_count == 4);
    double w50 = -1, w99 = -1;
    EXPECT(arc_perf_frame_percentiles(&s3, &w50, &w99) == 0);
    EXPECT(w99 == 100.0);   /* max retained is the last frame */
}

/* Note: Testing real libc malloc() failure on small valid sample buffers
 * is not feasible without an allocator hook or linker wrap (__wrap_malloc):
 * standard libc provides no portable mechanism to inject allocation failures,
 * and attempting to induce NULL via an enormous allocation size causes
 * AddressSanitizer (-fsanitize=address) to abort with 'allocation-size-too-big'.
 * We verify the allocation-failure handling via the size-overflow guard,
 * ensuring arc_perf_frame_percentiles returns nonzero, arc_perf_write_csv
 * omits the frame_ms_p50/p99 rows, and arc_perf_check flags them MISSING. */
static void test_percentile_alloc_failure(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/pct_alloc_fail.csv", dir);

    arc_stats s;
    arc_stats_init(&s);
    uint32_t dummy = 100;
    s.frame_us = &dummy;
    s.us_count = SIZE_MAX; /* overflow guard triggers allocation failure */
    s.frames = 1;
    s.sum_ms = 1.0;
    s.max_ms = 1.0;

    double p50 = -1, p99 = -1;
    EXPECT(arc_perf_frame_percentiles(&s, &p50, &p99) != 0);
    EXPECT(p50 == 0.0 && p99 == 0.0);

    /* arc_stats_report handles allocation failure cleanly */
    arc_stats_report(&s, stdout);

    arc_perf_proc p = {0};
    EXPECT(arc_perf_write_csv_path(path, &s, &p) == 0);

    arc_perf_kv kv[64];
    int n = arc_perf_load_stats(path, kv, 64);
    EXPECT(n > 0);

    double v;
    EXPECT(!kv_get(kv, n, "frame_ms_p50", &v));
    EXPECT(!kv_get(kv, n, "frame_ms_p99", &v));

    arc_perf_limit limits[] = {
        { "frame_ms_p99", ARC_PERF_LE, 16.6 },
    };
    EXPECT(arc_perf_check(kv, n, limits, 1, stdout) == 1);
}

static void test_csv_roundtrip(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/perf.csv", dir);

    arc_stats s;
    uint32_t ring[10];
    arc_stats_init(&s);
    arc_stats_set_samples(&s, ring, 10);
    for (int i = 1; i <= 10; i++) arc_stats_frame(&s, (double)i); /* 1..10 ms */
    arc_stats_renderer(&s, "software");
    arc_stats_upload(&s, 2304000);
    arc_stats_upload(&s, 2304000); /* 2 uploads over ... frames is informational */
    arc_stats_artcache(&s, 5, 3, 1, 64u * 1024 * 1024, 80u * 1024 * 1024,
                       96u * 1024 * 1024);

    arc_perf_proc p;
    memset(&p, 0, sizeof p);
    p.wall_ms = 1000.0; p.cpu_ms_total = 250.0; p.cpu_cores = 4;
    p.peak_rss_mb = 42.0; p.have_cpu = 1; p.have_rss = 1;

    EXPECT(arc_perf_write_csv_path(path, &s, &p) == 0);

    arc_perf_kv kv[64];
    int n = arc_perf_load_stats(path, kv, 64);
    EXPECT(n > 0);
    double v;
    /* The renderer row is a '#' comment, so it is NOT loaded as a field. */
    EXPECT(!kv_get(kv, n, "renderer", &v));
    EXPECT(kv_get(kv, n, "frames", &v) && v == 10.0);
    EXPECT(kv_get(kv, n, "frame_ms_p50", &v) && v == 5.0);
    EXPECT(kv_get(kv, n, "frame_ms_p99", &v) && v == 10.0);
    EXPECT(kv_get(kv, n, "cpu_ms_total", &v) && v == 250.0);
    EXPECT(kv_get(kv, n, "cpu_ms_per_core", &v) && v == 62.5); /* 250/4 */
    EXPECT(kv_get(kv, n, "cpu_util_cores", &v) && v == 0.25);  /* 250/1000 */
    EXPECT(kv_get(kv, n, "peak_rss_mb", &v) && v == 42.0);
    EXPECT(kv_get(kv, n, "art_cache_mb", &v) && v == 64.0);
    EXPECT(kv_get(kv, n, "art_cache_evicts", &v) && v == 1.0);
    EXPECT(kv_get(kv, n, "cache_art_hits", &v) && v == 5.0);
    EXPECT(kv_get(kv, n, "cache_art_misses", &v) && v == 3.0);
    EXPECT(kv_get(kv, n, "cache_art_evicts", &v) && v == 1.0);
    EXPECT(kv_get(kv, n, "cache_sector_hits", &v) && v == 0.0);
    EXPECT(kv_get(kv, n, "tex_uploads_per_frame", &v) && v == 0.2); /* 2/10 */
}

/* Missing samples must reach the budget gate as MISSING, even when stale
 * numeric members happen to contain plausible passing values. */
static void test_unavailable_metrics(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/unavailable.csv", dir);
    arc_stats s;
    arc_stats_init(&s);
    arc_perf_limit limits[] = {
        { "cpu_ms_total", ARC_PERF_LE, 1000.0 },
        { "cpu_ms_per_core", ARC_PERF_LE, 1000.0 },
        { "cpu_util_cores", ARC_PERF_LE, 1.0 },
        { "peak_rss_mb", ARC_PERF_LE, 384.0 },
    };
    for (int cpu = 0; cpu <= 1; cpu++) {
        for (int rss = 0; rss <= 1; rss++) {
            arc_perf_proc p = {0};
            p.have_cpu = cpu; p.have_rss = rss;
            p.cpu_ms_total = 10.0; p.wall_ms = 100.0;
            p.cpu_cores = 4; p.peak_rss_mb = 42.0;
            EXPECT(arc_perf_write_csv_path(path, &s, &p) == 0);
            arc_perf_kv kv[64];
            int n = arc_perf_load_stats(path, kv, 64);
            double v;
            EXPECT(n > 0);
            for (int i = 0; i < 4; i++)
                EXPECT(kv_get(kv, n, limits[i].field, &v) == (i == 3 ? rss : cpu));
            EXPECT(arc_perf_check(kv, n, limits, 4, stdout) ==
                   (cpu ? 0 : 3) + (rss ? 0 : 1));
        }
    }
}

static void test_budget_check(void)
{
    arc_perf_kv kv[4] = {
        { "peak_rss_mb", 42.0 },
        { "frame_ms_p99", 5.0 },
        { "tex_uploads_per_frame", 1.0 },
        { "cpu_util_cores", 0.25 },
    };
    /* All within caps => 0 failures. */
    arc_perf_limit ok[4] = {
        { "peak_rss_mb", ARC_PERF_LE, 384.0 },
        { "frame_ms_p99", ARC_PERF_LE, 16.6 },
        { "tex_uploads_per_frame", ARC_PERF_LE, 1.0 },
        { "cpu_util_cores", ARC_PERF_LE, 1.0 },
    };
    EXPECT(arc_perf_check(kv, 4, ok, 4, stdout) == 0);

    /* One breach (RSS over cap) => 1 failure. */
    arc_perf_limit breach[1] = { { "peak_rss_mb", ARC_PERF_LE, 10.0 } };
    EXPECT(arc_perf_check(kv, 4, breach, 1, stdout) == 1);

    /* A missing field counts as a failure (cannot verify). */
    arc_perf_limit missing[1] = { { "startup_ms", ARC_PERF_LE, 5000.0 } };
    EXPECT(arc_perf_check(kv, 4, missing, 1, stdout) == 1);

    /* ge / eq operators. */
    arc_perf_limit ge1[1] = { { "frame_ms_p99", ARC_PERF_GE, 100.0 } };
    EXPECT(arc_perf_check(kv, 4, ge1, 1, stdout) == 1); /* 5 >= 100 is false */
    arc_perf_limit eq1[1] = { { "tex_uploads_per_frame", ARC_PERF_EQ, 1.0 } };
    EXPECT(arc_perf_check(kv, 4, eq1, 1, stdout) == 0);
}

static void test_limits_loader(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/budget.limits", dir);
    FILE *f = fopen(path, "w");
    EXPECT(f != NULL);
    if (!f) return;
    fputs("# a comment\n"
          "\n"
          "peak_rss_mb,le,384\n"
          "frame_ms_p99 , le , 16.6\n"   /* whitespace tolerated */
          "tex_uploads_per_frame,eq,1\n", f);
    fclose(f);

    arc_perf_limit lim[16];
    int n = arc_perf_load_limits(path, lim, 16);
    EXPECT(n == 3);
    if (n == 3) {
        EXPECT(strcmp(lim[0].field, "peak_rss_mb") == 0 && lim[0].op == ARC_PERF_LE);
        EXPECT(lim[1].limit == 16.6 && lim[1].op == ARC_PERF_LE);
        EXPECT(lim[2].op == ARC_PERF_EQ);
    }

    /* Malformed op => -2. */
    char bad[512];
    snprintf(bad, sizeof bad, "%s/bad.limits", dir);
    f = fopen(bad, "w");
    EXPECT(f != NULL);
    if (f) { fputs("peak_rss_mb,lt,10\n", f); fclose(f); }
    EXPECT(arc_perf_load_limits(bad, lim, 16) == -2);

    /* Missing file => -1. */
    EXPECT(arc_perf_load_limits("/nonexistent/nope.limits", lim, 16) == -1);
}

static void test_failures(const char *dir)
{
    arc_perf_proc start = {0}, end = {0};
    start.cpu_ms_total = 800.0; start.have_cpu = 1;
    end.cpu_ms_total = 825.0; end.have_cpu = 1;
    end.wall_ms = 100.0; end.peak_rss_mb = 42.0;
    arc_perf_proc_elapsed(&end, &start);
    EXPECT(end.cpu_ms_total == 25.0);
    EXPECT(end.cpu_ms_total / end.wall_ms == 0.25);
    EXPECT(end.peak_rss_mb == 42.0);
    start.have_cpu = 0;
    arc_perf_proc_elapsed(&end, &start);
    EXPECT(!end.have_cpu && end.cpu_ms_total == 0.0);

    const char *bad[] = { "inf", "-inf", "nan", "1e999", "-1e999" };
    char path[512];
    snprintf(path, sizeof path, "%s/nonfinite.csv", dir);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        FILE *f = fopen(path, "w");
        EXPECT(f != NULL);
        if (!f) return;
        fprintf(f, "peak_rss_mb,%s,MB\n", bad[i]);
        fclose(f);
        arc_perf_kv kv[4];
        EXPECT(arc_perf_load_stats(path, kv, 4) == 0);
        f = fopen(path, "w");
        EXPECT(f != NULL);
        if (!f) return;
        fprintf(f, "peak_rss_mb,le,%s\n", bad[i]);
        fclose(f);
        arc_perf_limit lim[4];
        EXPECT(arc_perf_load_limits(path, lim, 4) == -2);
    }
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    test_failures(dir);
    test_unavailable_metrics(dir);
    test_percentile();
    test_stats_percentiles();
    test_percentile_alloc_failure(dir);
    test_csv_roundtrip(dir);
    test_budget_check();
    test_limits_loader(dir);
    if (fails) { printf("test_perf: %d FAIL\n", fails); return 1; }
    printf("test_perf: OK\n");
    return 0;
}
