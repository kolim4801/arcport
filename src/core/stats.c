/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _DEFAULT_SOURCE /* getrusage/struct rusage under -std=c11 */
#include "core/stats.h"
#include "core/perf.h"
#include <string.h>
#if defined(__linux__) || defined(__unix__)
#include <sys/resource.h>
#define ARC_HAVE_RUSAGE 1
#endif

void arc_stats_init(arc_stats *s)
{
    memset(s, 0, sizeof *s);
}

void arc_stats_set_samples(arc_stats *s, uint32_t *buf, size_t cap)
{
    s->frame_us = (buf && cap) ? buf : NULL;
    s->us_cap = s->frame_us ? cap : 0;
    s->us_count = 0;
    s->us_head = 0;
}

void arc_stats_artcache(arc_stats *s, uint64_t hits, uint64_t misses,
                        uint64_t evicts, uint64_t bytes, uint64_t peak_bytes,
                        uint64_t budget)
{
    s->cache_hits = hits;
    s->cache_misses = misses;
    s->cache_evicts = evicts;
    s->cache_bytes = bytes;
    s->cache_peak_bytes = peak_bytes;
    s->cache_budget = budget;
    memset(s->cache_tag_hits, 0, sizeof s->cache_tag_hits);
    memset(s->cache_tag_misses, 0, sizeof s->cache_tag_misses);
    memset(s->cache_tag_evicts, 0, sizeof s->cache_tag_evicts);
    memset(s->cache_tag_bytes, 0, sizeof s->cache_tag_bytes);
    memset(s->cache_tag_peak_bytes, 0, sizeof s->cache_tag_peak_bytes);
    s->cache_tag_hits[ARC_CACHE_TAG_ART] = hits;
    s->cache_tag_misses[ARC_CACHE_TAG_ART] = misses;
    s->cache_tag_evicts[ARC_CACHE_TAG_ART] = evicts;
    s->cache_tag_bytes[ARC_CACHE_TAG_ART] = bytes;
    s->cache_tag_peak_bytes[ARC_CACHE_TAG_ART] = peak_bytes;
}

void arc_stats_artcache_stats(arc_stats *s, const arc_cache_stats *cs)
{
    if (!s || !cs) return;
    s->cache_hits = cs->hits;
    s->cache_misses = cs->misses;
    s->cache_evicts = cs->evicts;
    s->cache_bytes = cs->bytes;
    s->cache_peak_bytes = cs->peak_bytes;
    s->cache_budget = cs->budget;
    for (size_t t = 0; t < ARC_CACHE_TAG_COUNT; t++) {
        s->cache_tag_hits[t] = cs->by_tag[t].hits;
        s->cache_tag_misses[t] = cs->by_tag[t].misses;
        s->cache_tag_evicts[t] = cs->by_tag[t].evicts;
        s->cache_tag_bytes[t] = cs->by_tag[t].bytes;
        s->cache_tag_peak_bytes[t] = cs->by_tag[t].peak_bytes;
    }
}

void arc_stats_renderer(arc_stats *s, const char *name)
{
    if (!name) { s->renderer[0] = '\0'; return; }
    size_t n = sizeof(s->renderer) - 1;
    strncpy(s->renderer, name, n);
    s->renderer[n] = '\0';
}

void arc_stats_upload(arc_stats *s, uint64_t bytes)
{
    s->tex_uploads += 1;
    s->upload_bytes += bytes;
}

void arc_stats_frame(arc_stats *s, double frame_ms)
{
    s->frames += 1;
    s->sum_ms += frame_ms;
    if (frame_ms > s->max_ms) s->max_ms = frame_ms;
    if (s->frame_us) {
        double us = frame_ms * 1000.0 + 0.5;
        if (us < 0.0) us = 0.0;
        if (us > (double)UINT32_MAX) us = (double)UINT32_MAX;
        s->frame_us[s->us_head] = (uint32_t)us;
        s->us_head = (s->us_head + 1) % s->us_cap;
        if (s->us_count < s->us_cap) s->us_count += 1; /* ring keeps most recent */
    }
}

void arc_stats_report(const arc_stats *s, FILE *out)
{
    double avg = s->frames ? s->sum_ms / (double)s->frames : 0.0;
    double p50 = 0.0, p99 = 0.0;
    if (arc_perf_frame_percentiles(s, &p50, &p99) == 0) {
        fprintf(out, "[stats] frames=%llu avg_frame=%.3f ms max_frame=%.3f ms "
                     "p50=%.3f ms p99=%.3f ms\n",
                (unsigned long long)s->frames, avg, s->max_ms, p50, p99);
    } else {
        fprintf(out, "[stats] frames=%llu avg_frame=%.3f ms max_frame=%.3f ms "
                     "p50=n/a p99=n/a\n",
                (unsigned long long)s->frames, avg, s->max_ms);
    }
    double upf = s->frames ? (double)s->tex_uploads / (double)s->frames : 0.0;
    fprintf(out, "[stats] renderer=%s tex_uploads=%llu (%.3f/frame) upload_bytes=%llu\n",
            s->renderer[0] ? s->renderer : "?",
            (unsigned long long)s->tex_uploads, upf,
            (unsigned long long)s->upload_bytes);
    fprintf(out, "[stats] art_cache=%.1f MB (peak %.1f, budget %.0f) "
                 "hits=%llu misses=%llu evicts=%llu\n",
            (double)s->cache_bytes / (1024.0 * 1024.0),
            (double)s->cache_peak_bytes / (1024.0 * 1024.0),
            (double)s->cache_budget / (1024.0 * 1024.0),
            (unsigned long long)s->cache_hits,
            (unsigned long long)s->cache_misses,
            (unsigned long long)s->cache_evicts);
    fprintf(out, "[stats] cache_tags art=(%.1f MB, hits=%llu misses=%llu evicts=%llu) "
                 "sector=(%.1f MB, hits=%llu misses=%llu evicts=%llu)\n",
            (double)s->cache_tag_bytes[ARC_CACHE_TAG_ART] / (1024.0 * 1024.0),
            (unsigned long long)s->cache_tag_hits[ARC_CACHE_TAG_ART],
            (unsigned long long)s->cache_tag_misses[ARC_CACHE_TAG_ART],
            (unsigned long long)s->cache_tag_evicts[ARC_CACHE_TAG_ART],
            (double)s->cache_tag_bytes[ARC_CACHE_TAG_SECTOR] / (1024.0 * 1024.0),
            (unsigned long long)s->cache_tag_hits[ARC_CACHE_TAG_SECTOR],
            (unsigned long long)s->cache_tag_misses[ARC_CACHE_TAG_SECTOR],
            (unsigned long long)s->cache_tag_evicts[ARC_CACHE_TAG_SECTOR]);
#ifdef ARC_HAVE_RUSAGE
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        double cpu = (double)ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6
                   + (double)ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
        /* ru_maxrss is kibibytes on Linux. */
        double rss_mb = (double)ru.ru_maxrss / 1024.0;
        long cores = arc_perf_cpu_cores();
        fprintf(out, "[stats] cpu=%.3f s (per-core %.3f s over %ld cores) "
                     "peak_rss=%.1f MB\n",
                cpu, cores > 0 ? cpu / (double)cores : cpu, cores, rss_mb);
    }
#else
    fprintf(out, "[stats] cpu/rss unavailable on this platform\n");
#endif
}
