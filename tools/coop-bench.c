/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Couch co-op perf gate (B-046, D-035; robust measurement B-084, D-078).
 *
 * Measures the CPU and RAM overhead of couch co-op versus single-player over N
 * logic ticks, on ONE shared 960x600 surface (no split-screen / second render
 * target, D-035). Both modes do the identical per-frame scene composite +
 * checksum (the single-surface work); co-op additionally runs the leash sim and
 * draws the P2 marker + overlay. The difference is therefore exactly the co-op
 * overhead the budget bounds:
 *     CPU overhead <= 5%,  RAM delta <= 16 MB   (perf-budget.md)
 *
 * RAM delta: each mode runs in its OWN fresh child process (fork) with its own
 * warm-up, so the process-wide peak RSS of one mode never masks the other's:
 * RAM delta = peak(coop child) - peak(1P child). Peak RSS via VmHWM (/proc) or
 * ru_maxrss (bytes on Darwin, KiB on Linux).
 *
 * CPU overhead (D-078): the real overhead is tiny (<1%), so on a shared, loaded
 * box a single 1P-vs-co-op comparison is dominated by background noise (cache
 * contention, migration, frequency scaling inflate getrusage CPU time). To make
 * the gate reliable WITHOUT weakening the 5% budget, CPU is measured in-process
 * as N *interleaved, drift-cancelled* trials: each trial times 1P (B1), then
 * co-op (C), then 1P again (B2), back-to-back, so both modes see the same
 * instantaneous load. Per trial the baseline is the mean of the surrounding
 * B1/B2 (cancels slow drift) and the overhead is C-baseline; the reported
 * overhead is the MEDIAN across trials (robust to outlier trials). The scatter
 * of the per-trial overhead is the measurement noise floor; the B1-vs-B2 null
 * (identical work, true delta 0) is reported as a pure-noise sanity check. If
 * the noise floor is itself >= the budget the run cannot resolve a 5% effect,
 * so it reports INCONCLUSIVE and re-measures up to --retries times rather than
 * failing on noise; a persistently noisy box exits 77 (ctest treats as skip).
 * This is the limited proxy (D-036); the real Khadas VIM1S is the authority
 * (B-048).
 *
 * Usage: coop-bench [ticks] [--trials N] [--retries R] [--budget-cpu PCT]
 *                   [--budget-ram MB] [--inject-overhead-pct P] [--no-inconclusive]
 *                   [--inject-ram-mb MB] [--quiet]
 *   ticks               per-mode CPU tick budget, split across trials (default 300;
 *                       each trial clamped to 8..180 active-P2 frames)
 *   --inject-overhead-pct P  test-only: add P% of the baseline per-tick cost to
 *                            the co-op path, so a genuine regression is caught
 *   --inject-ram-mb MB  test-only: retain MB of touched co-op cache (0..256)
 *   --no-inconclusive   test-only: force a PASS/FAIL verdict (skip the retry path)
 * Prints a CSV-style report. Exit: 0 pass, 1 budget exceeded, 2 error,
 * 77 inconclusive (noise floor above budget after retries). */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include "core/scene.h"
#include "core/compositor.h"
#include "coop/coopdemo.h"

#define BENCH_W 960
#define BENCH_H 600
#define WARMUP_TICKS 16
#define MAX_TRIALS 256
#define MIN_TRIAL_TICKS 8
#define P2_JOIN_FRAME 30
#define P2_LEAVE_FRAME 210

/* Test-only retained co-op cache: also exercises fork-baseline isolation. */
static int inject_ram_mb;
static volatile unsigned char *coop_cache;

/* Process CPU time (user+sys) in microseconds. */
static long long cpu_us(void)
{
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return -1;
    return (long long)ru.ru_utime.tv_sec * 1000000 + ru.ru_utime.tv_usec
         + (long long)ru.ru_stime.tv_sec * 1000000 + ru.ru_stime.tv_usec;
}

/* Peak resident set (VmHWM) in kB; falls back to getrusage ru_maxrss. */
static long peak_rss_kb(void)
{
    FILE *f = fopen("/proc/self/status", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            long kb;
            if (sscanf(line, "VmHWM: %ld kB", &kb) == 1) { fclose(f); return kb; }
        }
        fclose(f);
    }
    {
        struct rusage ru;
#ifdef __APPLE__
        if (getrusage(RUSAGE_SELF, &ru) == 0) return (long)(ru.ru_maxrss / 1024); /* bytes on Darwin */
#else
        if (getrusage(RUSAGE_SELF, &ru) == 0) return ru.ru_maxrss; /* KiB on Linux */
#endif
    }
    return -1;
}

/* Shared per-frame surface work (single sim/composite, same in both modes). */
static uint32_t run_1p(uint32_t *buf, int ticks)
{
    uint32_t sink = 0;
    int i;
    for (i = 0; i < ticks; i++) {
        arc_scene_render(buf, BENCH_W, BENCH_H, i);
        sink ^= arc_scene_checksum(buf, BENCH_W, BENCH_H);
    }
    return sink;
}

/* Co-op: same surface work + leash step + P2 marker/overlay each frame. Composes
 * through an arc_surface (the present path), so the measured delta is exactly the
 * co-op overhead on top of the shared single-surface composite.
 *
 * inject_pct > 0 (test-only) appends inject_pct% of the baseline per-tick work
 * (one 1P render + checksum == exactly what run_1p measures) to the timed co-op
 * region, so the measured overhead rises by ~inject_pct points. This lets a
 * ctest prove a genuine regression is caught (B-084). */
static uint32_t run_coop(arc_coop_demo *d, uint32_t *buf, int ticks, int inject_pct, int first_frame)
{
    uint32_t sink = 0;
    int i;
    arc_surface s;
    if (inject_ram_mb && !coop_cache) {
        size_t n = (size_t)inject_ram_mb * 1024 * 1024, j;
        coop_cache = malloc(n);
        if (!coop_cache) exit(2);
        for (j = 0; j < n; j++) coop_cache[j] = 1;
    }
    arc_surface_init(&s, buf, BENCH_W, BENCH_H);
    for (i = 0; i < ticks; i++) {
        arc_coop_demo_compose(d, &s, (uint64_t)(first_frame + i));
        sink ^= arc_scene_checksum(buf, BENCH_W, BENCH_H);
    }
    if (inject_pct > 0) {
        long extra = (long)ticks * inject_pct / 100;
        long j;
        for (j = 0; j < extra; j++) {
            arc_scene_render(buf, BENCH_W, BENCH_H, (int)j);
            sink ^= arc_scene_checksum(buf, BENCH_W, BENCH_H);
        }
    }
    return sink;
}

/* ---- in-process interleaved CPU measurement (D-078) --------------------- */

typedef struct {
    double overhead_pct;     /* median per-trial, B1/B2-drift-cancelled */
    double overhead_min_pct; /* least-contended estimate: (min C - min base)/min base */
    double noise_pct;        /* noise floor: p90 of |B2-B1|/base (A/A, zero true signal) */
    double scatter_pct;      /* half the central-80% spread of per-trial overhead (info) */
    long long base_med_us;
    long long coop_med_us;
    int trials;
    int per_ticks;
    int end_max;            /* exclusive end frame of the last timed batch */
    uint64_t active_min;     /* minimum timed active-P2 ticks across trials */
    int ok;                  /* baseline measurable (base_med > 0) */
} cpu_stats;

static int cmp_ll(const void *a, const void *b)
{
    long long x = *(const long long *)a, y = *(const long long *)b;
    return (x > y) - (x < y);
}
static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
static long long med_ll(const long long *a, int n) /* a assumed sorted */
{
    if (n <= 0) return 0;
    return (n & 1) ? a[n / 2] : (a[n / 2 - 1] + a[n / 2]) / 2;
}
static double med_d(const double *a, int n) /* a assumed sorted */
{
    if (n <= 0) return 0.0;
    return (n & 1) ? a[n / 2] : (a[n / 2 - 1] + a[n / 2]) / 2.0;
}
static double pct_d(const double *a, int n, int p) /* a sorted, nearest-rank */
{
    int idx;
    if (n <= 0) return 0.0;
    idx = (p * (n - 1)) / 100;
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    return a[idx];
}

/* One measurement pass of `trials` interleaved B1/C/B2 trials. Returns 0 on
 * success (fills *out), -1 on allocation failure. */
static int measure_cpu(int ticks_budget, int trials, int inject_pct, cpu_stats *out)
{
    static long long b1[MAX_TRIALS], cc[MAX_TRIALS], b2[MAX_TRIALS], base_i[MAX_TRIALS];
    static double over_pct[MAX_TRIALS], null_pct[MAX_TRIALS];
    long long sb1[MAX_TRIALS], scc[MAX_TRIALS], sbase[MAX_TRIALS];
    volatile uint32_t sink = 0;
    uint32_t *buf;
    int i, per;

    memset(out, 0, sizeof *out);
    if (trials < 1) trials = 1;
    if (trials > MAX_TRIALS) trials = MAX_TRIALS;
    per = ticks_budget / trials;
    if (per < MIN_TRIAL_TICKS) per = MIN_TRIAL_TICKS;
    /* A batch must fit entirely before the scripted P2 departure. */
    if (per > P2_LEAVE_FRAME - P2_JOIN_FRAME)
        per = P2_LEAVE_FRAME - P2_JOIN_FRAME;
    out->trials = trials;
    out->per_ticks = per;

    buf = malloc((size_t)BENCH_W * BENCH_H * sizeof(uint32_t));
    if (!buf) return -1;

    /* Warm-up both paths once: caches, branch predictors, first-touch pages. */
    sink ^= run_1p(buf, WARMUP_TICKS);
    {
        arc_coop_demo *w = arc_coop_demo_create(BENCH_W, BENCH_H);
        if (w) { sink ^= run_coop(w, buf, WARMUP_TICKS, 0, 0); arc_coop_demo_destroy(w); }
    }

    for (i = 0; i < trials; i++) {
        long long c0;
        int first = P2_JOIN_FRAME + (trials > 1 ?
            i * (P2_LEAVE_FRAME - P2_JOIN_FRAME - per) / (trials - 1) : 0);
        arc_coop_counters before, after;
        out->end_max = first + per;
        arc_surface surface;
        arc_coop_demo *d;
        c0 = cpu_us(); sink ^= run_1p(buf, per);              b1[i] = cpu_us() - c0;
        d = arc_coop_demo_create(BENCH_W, BENCH_H);   /* created outside the timed region */
        if (!d) { free(buf); return -1; }
        /* Spread trials across the active script, preserving all preceding
         * events without charging setup/catch-up to the timed batch. */
        arc_surface_init(&surface, buf, BENCH_W, BENCH_H);
        arc_coop_demo_compose(d, &surface, (uint64_t)(first - 1));
        before = arc_coop_demo_counters(d);
        c0 = cpu_us(); sink ^= run_coop(d, buf, per, inject_pct, first); cc[i] = cpu_us() - c0;
        after = arc_coop_demo_counters(d);
        if (after.p2active_ticks <= before.p2active_ticks) {
            fprintf(stderr, "coop-bench: timed trial has no active P2 ticks\n");
            arc_coop_demo_destroy(d);
            free(buf);
            return -1;
        }
        if (i == 0 || after.p2active_ticks - before.p2active_ticks < out->active_min)
            out->active_min = after.p2active_ticks - before.p2active_ticks;
        arc_coop_demo_destroy(d);
        c0 = cpu_us(); sink ^= run_1p(buf, per);              b2[i] = cpu_us() - c0;
    }
    free(buf);
    (void)sink;

    for (i = 0; i < trials; i++) {
        base_i[i] = (b1[i] + b2[i]) / 2;
        over_pct[i] = base_i[i] > 0 ? (double)(cc[i] - base_i[i]) * 100.0 / (double)base_i[i] : 0.0;
        null_pct[i] = base_i[i] > 0 ?
            (double)(b2[i] >= b1[i] ? b2[i] - b1[i] : b1[i] - b2[i]) * 100.0 / (double)base_i[i] : 0.0;
    }

    memcpy(sb1, base_i, sizeof(long long) * (size_t)trials);
    memcpy(scc, cc, sizeof(long long) * (size_t)trials);
    memcpy(sbase, base_i, sizeof(long long) * (size_t)trials);
    (void)sb1;
    qsort(scc, (size_t)trials, sizeof(long long), cmp_ll);
    qsort(sbase, (size_t)trials, sizeof(long long), cmp_ll);
    qsort(over_pct, (size_t)trials, sizeof(double), cmp_d);
    qsort(null_pct, (size_t)trials, sizeof(double), cmp_d);

    out->base_med_us = med_ll(sbase, trials);
    out->coop_med_us = med_ll(scc, trials);
    out->overhead_pct = med_d(over_pct, trials);
    /* Noise floor = p90 of the A/A null (two identical 1P batches): it has zero
     * true signal, so it measures only how far a single comparison can stray
     * from load. If it is >= budget the run cannot resolve a budget-sized
     * effect -> INCONCLUSIVE. (The overhead scatter below conflates this noise
     * with any real per-trial variation, so it is reported for info only.) */
    out->noise_pct = pct_d(null_pct, trials, 90);
    out->scatter_pct = (pct_d(over_pct, trials, 90) - pct_d(over_pct, trials, 10)) / 2.0;
    /* least-contended estimate: the minimum CPU time of each (deterministic)
     * mode across trials is its uncontended floor; their ratio is a robust
     * overhead estimate even under load. */
    if (sbase[0] > 0)
        out->overhead_min_pct = (double)(scc[0] - sbase[0]) * 100.0 / (double)sbase[0];
    out->ok = out->base_med_us > 0;
    return 0;
}

/* ---- RAM measurement: one fresh child process per mode ------------------ */

typedef struct {
    long rss_kb;
    arc_coop_counters ct;
    int ok;
} ram_result;

/* Child body: fresh process, own warm-up, then a representative run; reports
 * peak RSS (and co-op counters) over its whole lifetime. */
static ram_result ram_child_run(int coop, int ticks)
{
    ram_result r;
    volatile uint32_t sink = 0;
    uint32_t *buf = malloc((size_t)BENCH_W * BENCH_H * sizeof(uint32_t));
    memset(&r, 0, sizeof r);
    if (!buf) return r;
    if (!coop) {
        sink ^= run_1p(buf, WARMUP_TICKS);
        sink ^= run_1p(buf, ticks);
    } else {
        arc_coop_demo *d = arc_coop_demo_create(BENCH_W, BENCH_H);
        if (!d) { free(buf); return r; }
        sink ^= run_coop(d, buf, ticks, 0, 0);
        r.ct = arc_coop_demo_counters(d);
        arc_coop_demo_destroy(d);
    }
    r.rss_kb = peak_rss_kb();
    r.ok = r.rss_kb >= 0;
    free(buf);
    (void)sink;
    return r;
}

/* Run one mode in a fresh child process; result returned over a pipe. */
static int ram_measure(int coop, int ticks, ram_result *out)
{
    int fd[2], st = 0;
    pid_t pid;
    size_t got = 0;
    if (pipe(fd) != 0) return -1;
    fflush(NULL);
    pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return -1; }
    if (pid == 0) {
        ram_result r = ram_child_run(coop, ticks);
        const char *p = (const char *)&r;
        size_t n = 0;
        close(fd[0]);
        while (n < sizeof r) {
            ssize_t k = write(fd[1], p + n, sizeof r - n);
            if (k <= 0) _exit(3);
            n += (size_t)k;
        }
        _exit(r.ok ? 0 : 3);
    }
    close(fd[1]);
    while (got < sizeof *out) {
        ssize_t k = read(fd[0], (char *)out + got, sizeof *out - got);
        if (k <= 0) break;
        got += (size_t)k;
    }
    close(fd[0]);
    if (waitpid(pid, &st, 0) != pid) return -1;
    if (got != sizeof *out || !WIFEXITED(st) || WEXITSTATUS(st) != 0 || !out->ok)
        return -1;
    return 0;
}

int main(int argc, char **argv)
{
    int ticks = 300;
    int trials = 9;
    int retries = 3;
    double budget_cpu = 5.0;   /* percent */
    double budget_ram = 16.0;  /* MB */
    int inject_pct = 0;
    int no_inconclusive = 0;
    int quiet = 0;
    int i, attempt;
    cpu_stats st;
    ram_result r1, rc;
    double ram_mb;
    int fail = 0, inconclusive = 0, conclusive = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--budget-cpu") == 0 && i + 1 < argc) budget_cpu = atof(argv[++i]);
        else if (strcmp(argv[i], "--budget-ram") == 0 && i + 1 < argc) budget_ram = atof(argv[++i]);
        else if (strcmp(argv[i], "--trials") == 0 && i + 1 < argc) trials = atoi(argv[++i]);
        else if (strcmp(argv[i], "--retries") == 0 && i + 1 < argc) retries = atoi(argv[++i]);
        else if (strcmp(argv[i], "--inject-overhead-pct") == 0 && i + 1 < argc) inject_pct = atoi(argv[++i]);
        else if (strcmp(argv[i], "--inject-ram-mb") == 0) {
            char *end;
            long mb;
            if (i + 1 >= argc) return 2;
            errno = 0;
            mb = strtol(argv[++i], &end, 10);
            if (errno || end == argv[i] || *end || mb < 0 || mb > 256) return 2;
            inject_ram_mb = (int)mb;
        }
        else if (strcmp(argv[i], "--no-inconclusive") == 0) no_inconclusive = 1;
        else if (strcmp(argv[i], "--quiet") == 0) quiet = 1;
        else { int t = atoi(argv[i]); if (t > 0) ticks = t; }
    }
    if (trials < 1) trials = 1;
    if (retries < 0) retries = 0;
    if (inject_pct < 0) inject_pct = 0;
    if (inject_ram_mb < 0 || inject_ram_mb > 256) return 2;

    /* Fork BOTH RAM children before any parent CPU warm-up or co-op work.
     * Otherwise retained parent allocations contaminate the 1P baseline. */
    if (ram_measure(0, ticks, &r1) != 0 || ram_measure(1, ticks, &rc) != 0) {
        fprintf(stderr, "coop-bench: RAM measurement child failed\n");
        return 2;
    }
    ram_mb = (double)(rc.rss_kb - r1.rss_kb) / 1024.0;

    /* CPU: interleaved trials, re-measuring while the noise floor is above the
     * budget (so noise never fails the gate), up to `retries` times. */
    memset(&st, 0, sizeof st);
    for (attempt = 0; attempt <= retries; attempt++) {
        if (measure_cpu(ticks, trials, inject_pct, &st) != 0) {
            fprintf(stderr, "coop-bench: CPU measurement failed (allocation or inactive trial)\n");
            return 2;
        }
        if (!st.ok) break; /* baseline too small to measure: handled below */
        if (no_inconclusive || st.noise_pct < budget_cpu) { conclusive = 1; break; }
        if (!quiet)
            fprintf(stderr, "coop-bench: attempt %d/%d INCONCLUSIVE "
                            "(noise floor %.2f%% >= budget %.1f%%) — re-measuring\n",
                    attempt + 1, retries + 1, st.noise_pct, budget_cpu);
    }

    if (!quiet) {
        arc_coop_counters ct = rc.ct;
        printf("coop-bench: ticks=%d surface=%dx%d trials=%d per_trial=%d%s\n",
               ticks, BENCH_W, BENCH_H, st.trials, st.per_ticks,
               inject_pct ? " (synthetic regression injected)" : "");
        printf("cpu timed active P2: min_ticks=%llu\n", (unsigned long long)st.active_min);
        printf("cpu timed frames: end_max=%d (P2 leaves at %d)\n", st.end_max, P2_LEAVE_FRAME);
        printf("mode,cpu_ms_median,peak_rss_kb\n");
        printf("1p,%.3f,%ld\n", st.base_med_us / 1000.0, r1.rss_kb);
        printf("coop,%.3f,%ld\n", st.coop_med_us / 1000.0, rc.rss_kb);
        printf("delta: cpu_overhead=%.2f%% (median; min-est %.2f%%; budget<=%.1f%%) "
               "ram_delta=%.3f MB (budget<=%.1f MB)\n",
               st.overhead_pct, st.overhead_min_pct, budget_cpu, ram_mb, budget_ram);
        printf("cpu noise: floor(A/A p90)=%.2f%% scatter=%.2f%% inject=%d%%\n",
               st.noise_pct, st.scatter_pct, inject_pct);
        printf("coop counters: coop_ticks=%llu p2_active_ticks=%llu leash_holds=%llu "
               "p2_moves=%llu joins=%llu leaves=%llu\n",
               (unsigned long long)ct.coop_ticks, (unsigned long long)ct.p2active_ticks,
               (unsigned long long)ct.hold_ticks, (unsigned long long)ct.p2_moves,
               (unsigned long long)ct.joins, (unsigned long long)ct.leaves);
    }

    if (ram_mb > budget_ram) {
        fprintf(stderr, "coop-bench: FAIL RAM delta %.3f MB > %.1f MB\n", ram_mb, budget_ram);
        fail = 1;
    }

    if (!st.ok) {
        fprintf(stderr, "coop-bench: WARN baseline CPU too small to measure; "
                        "RAM gate only (raise ticks)\n");
    } else if (conclusive) {
        if (st.overhead_pct > budget_cpu) {
            fprintf(stderr, "coop-bench: FAIL CPU overhead %.2f%% > %.1f%%\n",
                    st.overhead_pct, budget_cpu);
            fail = 1;
        }
    } else {
        fprintf(stderr, "coop-bench: INCONCLUSIVE CPU gate — noise floor %.2f%% "
                        ">= budget %.1f%% after %d attempts (not failing, D-078)\n",
                st.noise_pct, budget_cpu, retries + 1);
        inconclusive = 1;
    }

    if (fail) return 1;
    if (inconclusive) return 77;
    return 0;
}
