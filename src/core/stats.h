/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Runtime perf stats for --stats (VIM1S budget check).
 *
 * Collects present-loop frame timings and, at exit, reports average/max frame
 * time, process CPU time and peak RSS so performance can be eyeballed on a
 * limited ARM64 device (Khadas VIM1S, ~2 GB RAM). This is diagnostics, not sim
 * state, so floating point is fine here (unlike clock/trace). */
#ifndef ARCPORT_STATS_H
#define ARCPORT_STATS_H
#include <stdint.h>
#include <stdio.h>
#include "core/artcache.h"

typedef struct {
    uint64_t frames;
    double   sum_ms;
    double   max_ms;
    /* Renderer accounting (B-057): one texture upload per frame is the D-032
     * target; upload_bytes counts only the dirty region actually sent. */
    char     renderer[32];   /* backend name, e.g. "opengles2" / "software" */
    uint64_t tex_uploads;    /* total texture uploads */
    uint64_t upload_bytes;   /* total bytes uploaded */
    /* Decoded-asset LRU cache (B-043/B-042/B-058, D-034/D-075): total and
     * per-tag resident size + hit/miss/evict accounting. Populated at report
     * time from arc_cache_get_stats(); zero when no cache is attached. */
    uint64_t cache_hits, cache_misses, cache_evicts;
    uint64_t cache_bytes;      /* resident payload bytes */
    uint64_t cache_peak_bytes; /* high-water mark */
    uint64_t cache_budget;     /* configured byte budget */
    uint64_t cache_tag_hits[ARC_CACHE_TAG_COUNT];
    uint64_t cache_tag_misses[ARC_CACHE_TAG_COUNT];
    uint64_t cache_tag_evicts[ARC_CACHE_TAG_COUNT];
    uint64_t cache_tag_bytes[ARC_CACHE_TAG_COUNT];
    uint64_t cache_tag_peak_bytes[ARC_CACHE_TAG_COUNT];
    /* Per-frame time samples (microseconds) for the p50/p99 percentiles
     * (B-042). Caller-owned ring attached via arc_stats_set_samples(); NULL =
     * percentiles unavailable (only avg/max). Writing a sample is O(1) with no
     * heap, so it stays off the per-frame hot-path allocation rule (D-036). */
    uint32_t *frame_us;        /* ring buffer, or NULL */
    size_t    us_cap;          /* ring capacity */
    size_t    us_count;        /* valid samples (== min(total, cap)) */
    size_t    us_head;         /* next write index */
} arc_stats;

void arc_stats_init(arc_stats *s);
void arc_stats_frame(arc_stats *s, double frame_ms);

/* Attach a caller-owned ring buffer of `cap` uint32 slots to collect per-frame
 * time samples (microseconds) for the p50/p99 percentiles. The buffer must
 * outlive the stats object. Pass buf=NULL (or cap=0) to detach. No allocation
 * happens here or per frame — the caller allocates once (present_sdl). */
void arc_stats_set_samples(arc_stats *s, uint32_t *buf, size_t cap);

/* Record the chosen renderer backend name (truncated to fit). */
void arc_stats_renderer(arc_stats *s, const char *name);
/* Record one texture upload of `bytes` bytes. */
void arc_stats_upload(arc_stats *s, uint64_t bytes);

/* Record the decoded-art cache counters (B-043). bytes/peak/budget are byte
 * counts; the report prints them in MB. Also sets the ARC_CACHE_TAG_ART slot. */
void arc_stats_artcache(arc_stats *s, uint64_t hits, uint64_t misses,
                        uint64_t evicts, uint64_t bytes, uint64_t peak_bytes,
                        uint64_t budget);

/* Record a full tagged cache snapshot (totals + per-tag counters, B-058). */
void arc_stats_artcache_stats(arc_stats *s, const arc_cache_stats *cs);

/* Print a one-block summary (avg/max frame ms, frames, CPU time, peak RSS,
 * renderer name, texture uploads/frame, upload bytes, and total + per-tag
 * cache stats). */
void arc_stats_report(const arc_stats *s, FILE *out);

#endif
