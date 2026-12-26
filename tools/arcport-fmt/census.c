/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Aggregate-only B-054 census. Histogram keys spool to anonymous temporary
 * files; external merge sort uses 32 KiB RAM regardless of corpus cardinality.
 * Only the VFS index and one source/parsed file reside in memory. No asset
 * content is printed. M1's unknown line cap and A6 need oracle observation. */
#include "census.h"
#include "fmt/art.h"
#include "fmt/fmt.h"
#include "fmt/mes.h"
#include "fmt/pro.h"
#include "vfs/vfs.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef unsigned long long U;
typedef struct {
    FILE *f;
    U n, min, max;
    long double sum;
} hist;
typedef struct {
    U failures, errors[10]; /* [1..7]=-1..-7, [8]=-8 read/other, [9]=-9 EDIRS */
    hist h[20];
    U c[12];
} check;

typedef struct {
    /* ART probe counters & histograms */
    U art_files;
    U art_static_files;
    U art_nonstatic_files;
    U art_static_no_k;
    U art_nonstatic_mismatch;
    U art_oversized_frames;
    U art_files_with_oversized;
    U art_static_k_gt_1;
    U art_static_k_gt_1_headers_identical;
    U art_static_k_gt_1_blobs_identical;
    U art_static_k_gt_1_all_identical;

    hist art_static_no_k_fc;
    hist art_static_no_k_pal;
    hist art_static_no_k_rem_256;

    hist art_nonstatic_mismatch_fc;
    hist art_nonstatic_mismatch_pal;
    hist art_nonstatic_mismatch_rem_256;

    hist art_crosstab_k_fc; /* key = ((U)closing_k << 32) | (frame_count & 0xFFFFFFFFULL) */

    /* D-117 (B-101) Static probe counters & histograms */
    U art_static_zero_frames;
    U art_static_lenient;
    hist art_static_lenient_trailing_256;
    U art_static_overrun_k1;
    hist art_static_overrun_256;
    U art_static_overrun_hdr_ds_matches;
    U art_static_overrun_has_oversized;
    hist art_static_overrun_pal;
    U lenient_frames_total;
    U lenient_frames_decode_ok;
    U lenient_frames_decode_fail;
    U lenient_fail_by_code[16];
    U closing_frames_total;
    U closing_frames_decode_ok;
    U closing_frames_decode_fail;
    U closing_fail_oversized;

    /* MES probe counters & histograms */
    U mes_files;
    U mes_lines;
    U mes_lines_over_1024;
    U mes_lines_over_2048;
    U mes_entries;
    U mes_files_with_duplicates;
    U mes_duplicate_entries;
    U mes_duplicate_keys;
    hist mes_line_lengths_256;
    hist mes_duplicates_per_file;
    U mes_entries_spanning_newlines;
    U mes_files_with_multiline_entries;
    U mes_multiline_tokens;
    U mes_unbalanced_braces;
    U mes_lines_unbalanced_braces;
    U mes_files_with_unbalanced_braces;

    /* PRO probe counters & histograms */
    U pro_records;
    hist pro_version;
    hist pro_version_x_pad_class; /* key = ((U)pad_class << 32) | (version & 0xFFFFFFFFULL) */
    U pro_pad_all_zero;
    U pro_pad_header_nonzero;
    U pro_pad_proto_nonzero;
    U pro_pad_other_nonzero;
    U pro_total_oids;
    U pro_oids_all_zero;
    U pro_oids_nonzero;
    U pro_oids_pad2_zero_pad4_nonzero;
    U pro_oids_pad2_nonzero_pad4_zero;
    U pro_oids_pad2_nonzero_pad4_nonzero;
} probe_state;

typedef struct {
    arc_vfs *v;
    check a[9], m[6], p[9];
    int kinds[3];
    int is_probe;
    probe_state pb;
    uint8_t *scratch;
    size_t scratch_cap;
} census;
static uint32_t rd(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static _Noreturn void die(void) {
    fprintf(stderr, "census: temporary storage unavailable\n");
    exit(1);
}
static FILE *temp(void) {
    FILE *f = tmpfile();
    if (!f)
        die();
    return f;
}
/* Buffered writes to a spool only surface a disk-full/IO error at flush time,
 * so an unchecked close can silently drop records and skew the aggregates. */
static void xclose(FILE *f) {
    if (fclose(f))
        die();
}
static void put(FILE *f, U x) {
    if (fwrite(&x, sizeof x, 1, f) != 1)
        die();
}
static U get(FILE *f, U i) {
    U x = 0;
    if (i > (U)LONG_MAX / sizeof x || fseek(f, (long)(i * sizeof x), SEEK_SET) ||
        fread(&x, sizeof x, 1, f) != 1)
        die();
    return x;
}
static void add(hist *h, U x) {
    if (!h->f)
        h->f = temp();
    put(h->f, x);
    if (!h->n || x < h->min)
        h->min = x;
    if (!h->n || x > h->max)
        h->max = x;
    h->n++;
    h->sum += x;
}
static int cmp(const void *a, const void *b) {
    U x = *(const U *)a, y = *(const U *)b;
    return (x > y) - (x < y);
}
static void sorted(hist *h) {
    if (!h->n)
        return;
    FILE *f = temp();
    U buf[4096];
    rewind(h->f);
    for (U i = 0; i < h->n;) {
        size_t n = (size_t)((h->n - i) > 4096 ? 4096 : h->n - i);
        if (fread(buf, sizeof *buf, n, h->f) != n)
            die();
        qsort(buf, n, sizeof *buf, cmp);
        if (fwrite(buf, sizeof *buf, n, f) != n)
            die();
        i += n;
    }
    xclose(h->f);
    h->f = f;
    for (U w = 4096; w < h->n; w *= 2) {
        FILE *o = temp();
        for (U s = 0; s < h->n; s += 2 * w) {
            U mid = s + w < h->n ? s + w : h->n, end = s + 2 * w < h->n ? s + 2 * w : h->n, i = s,
              j = mid;
            U x = i < mid ? get(f, i) : 0, y = j < end ? get(f, j) : 0;
            while (i < mid || j < end) {
                if (j == end || (i < mid && x <= y)) {
                    put(o, x);
                    if (++i < mid)
                        x = get(f, i);
                } else {
                    put(o, y);
                    if (++j < end)
                        y = get(f, j);
                }
            }
        }
        xclose(f);
        f = o;
        h->f = f;
    }
}
/* mode 0 prints key:count, mode 1 only distinct/zero counts (private values),
 * mode 2 prints (objectType,bit):count. */
static void show(hist *h, const char *name, int mode) {
    printf(" %s={n=%llu,min=", name, h->n);
    if (mode == 1)
        printf("private,max=private");
    else
        printf("%llu,max=%llu", h->n ? h->min : 0, h->max);
    if (mode != 1)
        printf(",mean=%.3Lf", h->n ? h->sum / h->n : 0.L);
    sorted(h);
    U distinct = 0, zeros = 0;
    if (h->n) {
        rewind(h->f);
        U x = 0, last = 0, count = 0;
        for (U i = 0; i <= h->n; i++) {
            if (i < h->n && fread(&x, sizeof x, 1, h->f) != 1)
                die();
            if (i && (i == h->n || x != last)) {
                distinct++;
                if (!last)
                    zeros = count;
                if (mode == 0)
                    printf(",%llu:%llu", last, count);
                if (mode == 2)
                    printf(",(%llu,%llu):%llu", last / 160, last % 160, count);
                if (mode == 4)
                    printf(",(%llu,%llu):%llu", last / 9, last % 9, count);
                count = 0;
            }
            if (i < h->n) {
                last = x;
                count++;
            }
        }
        xclose(h->f);
        h->f = NULL;
    }
    printf(",distinct=%llu", distinct);
    if (mode == 1)
        printf(",zero=%llu", zeros);
    printf("}");
}
static void fail(check *c, int rc, const char *path) {
    (void)path;
    c->failures++;
    unsigned e = (rc < 0 && rc >= -7) ? (unsigned)-rc : rc == ARC_FMT_EDIRS ? 9 : 8;
    c->errors[e]++;
}
/* B-076: the stored blob-direction count by byte accounting. For a Static file
 * returns the UNIQUE k in 1..8 whose frame-header-table + blob walk closes
 * exactly at EOF, or 0 (no closing k), or 9 (ambiguous — frameCount 0 makes
 * every k tie at the table). For a non-Static file only k=8 is tested: 8 if the
 * fixed 8-direction layout closes exactly, else 0. Reads sizes only, never
 * pixels (LEGAL §3). The layout end is strictly increasing in k, so a unique
 * match is the norm; the tie only arises when frameCount == 0. */
static unsigned art_closing_k(const uint8_t *b, size_t n, U slots, U fc, int is_static) {
    size_t tab = 132 + slots * 1024;
    if (tab > n)
        return 0;
    unsigned matches = 0, found = 0;
    for (unsigned k = is_static ? 1 : 8; k <= 8; k++) {
        unsigned long long frames = (unsigned long long)k * fc;
        unsigned long long hdr = frames * 28;
        if (hdr > (unsigned long long)(n - tab))
            break; /* larger k only grows the table */
        unsigned long long end = tab + hdr;
        int fits = 1;
        for (unsigned long long i = 0; i < frames; i++) {
            end += rd(b + tab + (size_t)i * 28 + 8);
            if (end > n) {
                fits = 0;
                break;
            }
        }
        if (fits && end == n) {
            matches++;
            found = k;
        }
    }
    return matches == 1 ? found : matches ? 9 : 0;
}
static void art(census *s, const uint8_t *b, size_t n, const char *path) {
    check *c = s->a;
    c[0].c[0]++;
    arc_art a;
    int rc = arc_art_open(b, n, &a);
    if (rc) {
        c[0].c[2]++;
        fail(c, rc, path);
    }
    if (n < 132)
        return;
    U flags = rd(b), fc = rd(b + 32), slots = 0, pop = 0;
    for (unsigned i = 0; i < 4; i++)
        slots += rd(b + 12 + 4 * i) != 0;
    for (unsigned i = 0; i < 8; i++)
        pop += rd(b + 68 + 4 * i) != 0;
    /* B-076: closing blob-direction count. For Static files the per-file closing
     * k (0=none, 1..8=unique, 9=ambiguous) is histogrammed (B-068 input);
     * accounting mismatches — a file whose layout does not close exactly at EOF
     * — are split Static (c[0].c[3]) vs non-Static (c[0].c[4]). This replaces the
     * old fixed-8 / summed-direction-total accounting check. */
    int is_static = flags & 1;
    unsigned ck = art_closing_k(b, n, slots, fc, is_static);
    if (is_static)
        add(&c[0].h[0], ck);
    int closes = is_static ? (ck >= 1 && ck <= 8) : (ck == 8);
    if (!closes) {
        c[0].c[1]++;
        if (is_static)
            c[0].c[3]++;
        else
            c[0].c[4]++;
        fail(c, ARC_FMT_ECODEC, path);
    }
    add(&c[1].h[0], rd(b + 8));
    if (rd(b + 8) != 8)
        fail(c + 1, ARC_FMT_ERANGE, path);
    add(&c[2].h[0], (flags & 1) * 9 + pop);
    if (pop != 8) /* check 3: all 8 per-direction dataSize totals populated */
        fail(c + 2, ARC_FMT_ERANGE, path);
    add(&c[3].h[0], flags & 7);
    add(&c[4].h[0], rd(b + 4));
    add(&c[4].h[1], fc);
    add(&c[5].h[0], slots);
    if (!slots)
        fail(c + 5, ARC_FMT_ERANGE, path);
    for (unsigned i = 0; i < 16; i++)
        add(&c[8].h[i], rd(b + (i < 8 ? 36 + 4 * i : 100 + 4 * (i - 8))));
    for (unsigned arr = 0; arr < 2; arr++) {
        int same = 1;
        for (unsigned i = 1; i < 8; i++)
            if (rd(b + (arr ? 100 : 36) + 4 * i) != rd(b + (arr ? 100 : 36)))
                same = 0;
        c[8].c[arr] += same;
    }
    if (rc)
        return;
    /* Validate the codec without allocating width*height bytes or depending on
     * A6: a sequential control-byte walk counts decoded pixels only. */
    size_t off = a.pixel_off;
    for (uint32_t i = 0; i < a.hdr.frames; i++) {
        arc_art_frame f;
        arc_art_frame_header(&a, i, &f);
        U pixels = (U)f.width * f.height;
        add(&c[7].h[0], f.width);
        add(&c[7].h[1], f.height);
        if (f.data_size == pixels)
            c[6].c[0]++;
        else if (f.data_size < pixels)
            c[6].c[1]++;
        else
            c[6].c[2]++;
        int bad = f.data_size > pixels;
        size_t ip = 0;
        U op = 0;
        if (f.data_size < pixels)
            while (op < pixels && !bad) {
                if (ip >= f.data_size) {
                    bad = 1;
                    break;
                }
                unsigned ctl = b[off + ip++], k = ctl & 127;
                size_t take = ctl & 128 ? k : 1;
                if (k > pixels - op || take > f.data_size - ip) {
                    bad = 1;
                    break;
                }
                ip += take;
                op += k;
            }
        if (bad)
            fail(c + 6, ARC_FMT_ECODEC, path);
        off += f.data_size;
    }
}
static int icmp(const void *a, const void *b) {
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}
static void mes(census *s, const uint8_t *b, size_t n, const char *path) {
    check *c = s->m;
    c[0].c[0]++;
    int rc = 0;
    arc_mes *m = arc_mes_parse(b, n, &rc);
    if (!m) {
        fail(c, rc, path);
        return;
    }
    size_t entries = arc_mes_count(m);
    add(&c[0].h[0], entries);
    c[0].c[1] += entries;
    U lines = 0, maxline = 0, high = 0, accepted = 0;
    unsigned seen[128] = {0};
    for (size_t i = 0; i < n; i++)
        if (b[i] >= 128) {
            high++;
            seen[b[i] - 128] = 1;
            add(&c[4].h[1], b[i]);
        }
    for (size_t p = 0; p < n;) {
        size_t e = p;
        while (e < n && b[e] != '\n')
            e++;
        size_t len = e - p;
        if (len && b[e - 1] == '\r')
            len--;
        if (len > maxline)
            maxline = len;
        lines++;
        size_t q = p;
        while (q < e &&
               (b[q] == ' ' || b[q] == '\t' || b[q] == '\r' || b[q] == '\f' || b[q] == '\v'))
            q++;
        /* Count ALL tokens on accepted lines, including extras the parser skips. */
        if (accepted < entries) { /* Match parser acceptance without exposing token contents. */
            int er = 0;
            arc_mes *one = arc_mes_parse(b + p, e - p, &er);
            if (!one) {
                fail(c, er, path);
            } else if (arc_mes_count(one)) {
                U tok = 0;
                while (q < e) {
                    if (b[q++] != '{')
                        continue;
                    while (q < e && b[q] != '}')
                        q++;
                    if (q < e) {
                        tok++;
                        q++;
                    }
                }
                add(&c[2].h[0], tok);
                if (tok < 2 || tok > 3)
                    fail(c + 2, ARC_FMT_ECODEC, path);
                accepted++;
            }
            arc_mes_free(one);
        }
        p = e < n ? e + 1 : e;
    }
    add(&c[1].h[0], accepted);
    add(&c[1].h[1], lines - accepted);
    c[1].c[0] += accepted;
    c[1].c[1] += lines - accepted;
    add(&c[3].h[0], maxline);
    add(&c[4].h[0], high);
    U distinct = 0;
    for (unsigned i = 0; i < 128; i++)
        distinct += seen[i];
    add(&c[4].h[2], distinct);
    int32_t *ids = malloc((entries ? entries : 1) * sizeof *ids);
    if (!ids) {
        fail(c + 5, ARC_FMT_ENOMEM, path);
    } else {
        for (size_t i = 0; i < entries; i++)
            ids[i] = arc_mes_at(m, i)->index;
        qsort(ids, entries, sizeof *ids, icmp);
        U dup = 0;
        for (size_t i = 1; i < entries; i++)
            if (ids[i] == ids[i - 1] && (i == 1 || ids[i] != ids[i - 2]))
                dup++;
        add(&c[5].h[0], dup);
        free(ids);
    }
    arc_mes_free(m);
}
static unsigned bitmap(uint32_t t) {
    return t > 17 ? 0 : t == 15 || t == 16 ? 20 : t >= 5 && t <= 14 ? 16 : 12;
}
static void oid(check *c, const uint8_t *b) {
    add(&c->h[0], (uint16_t)(b[2] | (unsigned)b[3] << 8));
    add(&c->h[1], rd(b + 4));
    add(&c->h[2], (U)(uint16_t)(b[0] | (unsigned)b[1] << 8));
}
static void pro(census *s, const uint8_t *b, size_t n, const char *path, int loose) {
    check *c = s->p;
    c[0].c[0]++;
    (void)loose;
    add(&c[8].h[0], n);
    if (n >= 4) {
        add(&c[1].h[0], rd(b));
        if (rd(b) != 0x00000077u) /* accept the full LE word 0x77 only (D-057) */
            fail(c + 1, ARC_FMT_EMAGIC, path);
    } else
        fail(c + 1, ARC_FMT_ETRUNC, path);
    if (n >= 28) {
        oid(c + 7, b + 4);
    }
    if (n >= 52) {
        oid(c + 7, b + 28);
    }
    if (n >= 56) {
        uint32_t t = rd(b + 52);
        add(&c[2].h[0], t);
        unsigned bl = bitmap(t);
        if (!bl)
            fail(c + 2, ARC_FMT_ERANGE, path);
        int proto = b[4] == 255 && b[5] == 255;
        add(&c[4].h[0], proto);
        if (!proto)
            fail(c + 4, ARC_FMT_ERANGE, path);
        size_t off = proto ? 56 : 58;
        /* The bitmap span is selected by object type; an invalid type (bl==0,
         * already recorded as ERANGE above) has no span, so PRO check 4 does
         * not apply — flag truncation only when a real span runs past the end. */
        if (bl && n < off + bl)
            fail(c + 3, ARC_FMT_ETRUNC, path);
        else if (bl) {
            add(&c[3].h[0], bl);
            for (unsigned bit = 0; bit < bl * 8; bit++)
                if (b[off + bit / 8] & (1u << (bit % 8)))
                    add(&c[6].h[0], (U)t * 160 + bit);
        }
    } else {
        fail(c + 2, ARC_FMT_ETRUNC, path);
        fail(c + 3, ARC_FMT_ETRUNC, path);
        fail(c + 4, ARC_FMT_ETRUNC, path);
    }
    arc_pro *p = NULL;
    int rc = arc_pro_parse(b, n, NULL, NULL, &p);
    if (p) {
        unsigned o = arc_pro_result(p);
        c[5].c[o]++;
        if (o == ARC_PRO_UNKNOWN_BIT)
            add(&c[5].h[0], (U)arc_pro_object_type(p) * 160 + arc_pro_stopped_bit(p));
        for (size_t i = 0; i < arc_pro_prop_count(p); i++) {
            const arc_pro_prop *pr = arc_pro_prop_at(p, i);
            size_t len;
            const uint8_t *v = arc_pro_prop_bytes(p, i, &len);
            if (pr->type == ARC_PRO_WT_OBJECTID && len == 24)
                oid(c + 7, v);
            if (pr->type == ARC_PRO_WT_HANDLE && pr->present && len == 25)
                oid(c + 7, v + 1);
            if (pr->type == ARC_PRO_WT_HANDLE_ARRAY && pr->present)
                for (int32_t j = 0; j < pr->v.arr.count; j++)
                    oid(c + 7, v + 13 + (size_t)j * 24);
        }
    } else
        c[5].c[6]++;
    if (rc)
        fail(c + 5, rc, path);
    arc_pro_free(p);
}
static int kind(const char *path) {
    size_t n = strlen(path);
    if (n < 4)
        return -1;
    const char *e = path + n - 4;
    return !strcmp(e, ".art") ? 0 : !strcmp(e, ".mes") ? 1 : !strcmp(e, ".pro") ? 2 : -1;
}
static void mes_probe_line_cb(size_t len, void *user) {
    census *s = user;
    add(&s->pb.mes_line_lengths_256, (U)(len / 256) * 256);
}

static void probe_scan_file(census *s, int k, const uint8_t *b, size_t n) {
    if (k == 0) {
        arc_art_probe_info info;
        if (arc_art_probe(b, n, &info) == ARC_FMT_OK) {
            s->pb.art_files++;
            if (info.is_static)
                s->pb.art_static_files++;
            else
                s->pb.art_nonstatic_files++;
            s->pb.art_oversized_frames += info.oversized_frames;
            if (info.oversized_frames > 0)
                s->pb.art_files_with_oversized++;
            add(&s->pb.art_crosstab_k_fc,
                ((U)info.closing_k << 32) | ((U)info.frame_count & 0xFFFFFFFFULL));
            if (info.static_k_gt_1) {
                s->pb.art_static_k_gt_1++;
                if (info.headers_identical)
                    s->pb.art_static_k_gt_1_headers_identical++;
                if (info.blobs_identical)
                    s->pb.art_static_k_gt_1_blobs_identical++;
                if (info.all_identical)
                    s->pb.art_static_k_gt_1_all_identical++;
            }
            if (info.is_static) {
                if (info.static_zero_frames)
                    s->pb.art_static_zero_frames++;
                if (info.static_lenient) {
                    s->pb.art_static_lenient++;
                    add(&s->pb.art_static_lenient_trailing_256, info.static_trailing_256);
                    arc_art a;
                    if (arc_art_open(b, n, &a) == ARC_FMT_OK) {
                        for (uint32_t i = 0; i < a.hdr.frames; i++) {
                            s->pb.lenient_frames_total++;
                            arc_art_frame f;
                            if (arc_art_frame_header(&a, i, &f) != ARC_FMT_OK) {
                                s->pb.lenient_frames_decode_fail++;
                                s->pb.lenient_fail_by_code[3]++;
                                continue;
                            }
                            unsigned long long px = (unsigned long long)f.width * f.height;
                            if (px > 64u * 1024 * 1024) {
                                s->pb.lenient_frames_decode_fail++;
                                s->pb.lenient_fail_by_code[3]++;
                                continue;
                            }
                            if (!s->scratch || px > s->scratch_cap) {
                                size_t new_cap = (size_t)px * 2 + 4096;
                                uint8_t *tmp = (uint8_t *)realloc(s->scratch, new_cap);
                                if (!tmp)
                                    die();
                                s->scratch = tmp;
                                s->scratch_cap = new_cap;
                            }
                            int drc = arc_art_decode_frame(&a, i, s->scratch, (size_t)px);
                            if (drc == ARC_FMT_OK) {
                                s->pb.lenient_frames_decode_ok++;
                            } else {
                                s->pb.lenient_frames_decode_fail++;
                                int code = (drc < 0 && -drc < 16) ? -drc : 8;
                                s->pb.lenient_fail_by_code[code]++;
                            }
                        }
                    }
                }
                if (info.static_overrun_k1) {
                    s->pb.art_static_overrun_k1++;
                    add(&s->pb.art_static_overrun_256, info.static_overrun_256);
                    if (info.static_overrun_hdr_ds_matches)
                        s->pb.art_static_overrun_hdr_ds_matches++;
                    if (info.static_overrun_has_oversized)
                        s->pb.art_static_overrun_has_oversized++;
                    add(&s->pb.art_static_overrun_pal, info.palette_count);
                }
                if (info.closing_k >= 1 && info.closing_k <= 8) {
                    arc_art a;
                    if (arc_art_open(b, n, &a) == ARC_FMT_OK) {
                        for (uint32_t i = 0; i < a.hdr.frames; i++) {
                            s->pb.closing_frames_total++;
                            arc_art_frame f;
                            if (arc_art_frame_header(&a, i, &f) != ARC_FMT_OK) {
                                s->pb.closing_frames_decode_fail++;
                                continue;
                            }
                            unsigned long long px = (unsigned long long)f.width * f.height;
                            if (px > 64u * 1024 * 1024) {
                                s->pb.closing_frames_decode_fail++;
                                continue;
                            }
                            if (!s->scratch || px > s->scratch_cap) {
                                size_t new_cap = (size_t)px * 2 + 4096;
                                uint8_t *tmp = (uint8_t *)realloc(s->scratch, new_cap);
                                if (!tmp)
                                    die();
                                s->scratch = tmp;
                                s->scratch_cap = new_cap;
                            }
                            int drc = arc_art_decode_frame(&a, i, s->scratch, (size_t)px);
                            if (drc == ARC_FMT_OK) {
                                s->pb.closing_frames_decode_ok++;
                            } else {
                                s->pb.closing_frames_decode_fail++;
                                if ((unsigned long long)f.data_size > px) {
                                    s->pb.closing_fail_oversized++;
                                }
                            }
                        }
                    }
                }
            }
            if (info.is_static && info.is_mismatch) {
                s->pb.art_static_no_k++;
                add(&s->pb.art_static_no_k_fc, info.frame_count);
                add(&s->pb.art_static_no_k_pal, info.palette_count);
                add(&s->pb.art_static_no_k_rem_256, info.rem_bucket_256);
            }
            if (!info.is_static && info.is_mismatch) {
                s->pb.art_nonstatic_mismatch++;
                add(&s->pb.art_nonstatic_mismatch_fc, info.frame_count);
                add(&s->pb.art_nonstatic_mismatch_pal, info.palette_count);
                add(&s->pb.art_nonstatic_mismatch_rem_256, info.rem_bucket_256);
            }
        }
    } else if (k == 1) {
        arc_mes_probe_info minfo;
        if (arc_mes_probe(b, n, mes_probe_line_cb, s, &minfo) == ARC_FMT_OK) {
            s->pb.mes_files++;
            s->pb.mes_lines += minfo.total_lines;
            s->pb.mes_lines_over_1024 += minfo.lines_over_1024;
            s->pb.mes_lines_over_2048 += minfo.lines_over_2048;
            s->pb.mes_entries += minfo.total_entries;
            if (minfo.has_duplicates)
                s->pb.mes_files_with_duplicates++;
            s->pb.mes_duplicate_entries += minfo.duplicate_indices_count;
            s->pb.mes_duplicate_keys += minfo.duplicate_keys_count;
            add(&s->pb.mes_duplicates_per_file, minfo.duplicate_indices_count);
            s->pb.mes_entries_spanning_newlines += minfo.entries_spanning_newlines;
            if (minfo.entries_spanning_newlines > 0)
                s->pb.mes_files_with_multiline_entries++;
            s->pb.mes_multiline_tokens += minfo.multiline_tokens;
            s->pb.mes_unbalanced_braces += minfo.unbalanced_braces;
            s->pb.mes_lines_unbalanced_braces += minfo.lines_unbalanced_braces;
            if (minfo.has_unbalanced_braces)
                s->pb.mes_files_with_unbalanced_braces++;
        }
    } else if (k == 2) {
        arc_pro_probe_info pinfo;
        if (arc_pro_probe(b, n, &pinfo) == ARC_FMT_OK) {
            s->pb.pro_records++;
            add(&s->pb.pro_version, pinfo.version);
            add(&s->pb.pro_version_x_pad_class,
                ((U)pinfo.pad_class << 32) | ((U)pinfo.version & 0xFFFFFFFFULL));
            if (pinfo.pad_class == ARC_PRO_PAD_ALL_ZERO)
                s->pb.pro_pad_all_zero++;
            else if (pinfo.pad_class == ARC_PRO_PAD_HEADER_NONZERO)
                s->pb.pro_pad_header_nonzero++;
            else if (pinfo.pad_class == ARC_PRO_PAD_PROTO_NONZERO)
                s->pb.pro_pad_proto_nonzero++;
            else
                s->pb.pro_pad_other_nonzero++;
            s->pb.pro_total_oids += pinfo.total_oids;
            s->pb.pro_oids_all_zero += pinfo.oids_all_zero_pad;
            s->pb.pro_oids_nonzero += pinfo.oids_nonzero_pad;
            s->pb.pro_oids_pad2_zero_pad4_nonzero += pinfo.oids_pad2_zero_pad4_nonzero;
            s->pb.pro_oids_pad2_nonzero_pad4_zero += pinfo.oids_pad2_nonzero_pad4_zero;
            s->pb.pro_oids_pad2_nonzero_pad4_nonzero += pinfo.oids_pad2_nonzero_pad4_nonzero;
        }
    }
}

static void scan(census *s, const char *path, size_t entry, int layers, int loose) {
    int k = kind(path);
    if (k < 0 || !s->kinds[k])
        return;
    size_t n = 0;
    char err[256];
    uint8_t *b = layers ? arc_vfs_entry_read(s->v, entry, &n, err, sizeof err)
                        : arc_vfs_read(s->v, path, &n, err, sizeof err);
    if (!b) {
        if (!s->is_probe) {
            check *c = k == 0 ? s->a : k == 1 ? s->m : s->p;
            unsigned count = k == 1 ? 6 : 9;
            for (unsigned i = 0; i < count; i++)
                fail(c + i, -8, path);
            c[0].c[0]++;
        }
        return;
    }
    if (s->is_probe) {
        probe_scan_file(s, k, b, n);
    } else {
        if (k == 0)
            art(s, b, n, path);
        if (k == 1)
            mes(s, b, n, path);
        if (k == 2)
            pro(s, b, n, path, loose);
    }
    free(b);
}
static int winner(const char *path, void *user) {
    census *s = user;
    scan(s, path, 0, 0, 0);
    return 0;
}
static const char *const labels[3][9][20] = {
    {{"files", "byte_accounting_mismatches", "parse_failures"},
     {"rotationCount"},
     {"static_populated_directions"},
     {"flags_low3"},
     {"frameRate", "frameCount"},
     {"palette_slots"},
     {"raw", "rle", "oversized"},
     {"width", "height"},
     {"paletteData1_slot0", "paletteData1_slot1", "paletteData1_slot2", "paletteData1_slot3",
      "paletteData1_slot4", "paletteData1_slot5", "paletteData1_slot6", "paletteData1_slot7",
      "paletteData2_slot0", "paletteData2_slot1", "paletteData2_slot2", "paletteData2_slot3",
      "paletteData2_slot4", "paletteData2_slot5", "paletteData2_slot6", "paletteData2_slot7"}},
    {{"files", "entries"},
     {"accepted", "dropped"},
     {"tokens"},
     {"max_line_bytes"},
     {"high_bytes_per_file", "high_byte_counts", "distinct_high_bytes_per_file"},
     {"duplicate_indices_per_file"}},
    {{"files", "loose_copies", "shadowed_copies", "loose_data_proto_copies"},
     {"version"},
     {"objectType"},
     {"bitmap_bytes"},
     {"is_prototype"},
     {"exact", "trailing", "unknown_bit", "truncation", "invalid_length", "bad_header", "other",
      "unknown_stops"},
     {"field_presence"},
     {"padding2", "padding4", "oidType"},
     {"file_bytes"}}};
static void report(check *c, const char *fmt, unsigned count) {
    unsigned k = !strcmp(fmt, "art") ? 0 : !strcmp(fmt, "mes") ? 1 : 2;
    for (unsigned i = 0; i < count; i++) {
        printf("check %u: %s failures=%llu errors={", i + 1, fmt, c[i].failures);
        for (unsigned j = 1; j < 10; j++)
            printf("%s%d:%llu", j == 1 ? "" : ",", -(int)j, c[i].errors[j]);
        printf("}");
        if ((k == 0 && i == 0) || (k == 1 && (i == 0 || i == 1)) || (k == 2 && i == 0)) {
            unsigned nc = k == 2 ? 4 : k == 0 ? 3 : 2;
            for (unsigned j = 0; j < nc; j++)
                printf(" %s=%llu", labels[k][i][j], c[i].c[j]);
        }
        /* B-076: Static vs non-Static accounting-mismatch split + the per-Static
         * closing-k histogram (0=none, 1..8=unique, 9=ambiguous). */
        if (k == 0 && i == 0) {
            printf(" static_mismatch=%llu nonstatic_mismatch=%llu", c[i].c[3], c[i].c[4]);
            show(&c[i].h[0], "static_closing_k", 0);
        }
        if (k == 0 && i == 6)
            printf(" raw=%llu rle=%llu oversized=%llu raw_ratio=%.6Lf", c[i].c[0], c[i].c[1],
                   c[i].c[2],
                   c[i].c[0] + c[i].c[1] ? (long double)c[i].c[0] / (c[i].c[0] + c[i].c[1]) : 0.L);
        if (k == 0 && i == 8)
            printf(" array1_per_file_constant=%llu array2_per_file_constant=%llu", c[i].c[0],
                   c[i].c[1]);
        if (k == 1 && i == 0)
            printf(" non_M1_errors=%llu line_cap_unknown=1", c[i].failures);
        if (k == 2 && i == 5)
            for (unsigned j = 0; j < 7; j++)
                printf(" %s=%llu", labels[k][i][j], c[i].c[j]);
        for (unsigned j = 0; j < 20; j++) {
            const char *name = labels[k][i][j];
            if (!name)
                break;
            if ((k == 0 && (i == 0 || i == 6)) || (k == 1 && i == 0 && j > 0) || (k == 2 && i == 0))
                break;
            if (k == 1 && i == 0)
                name = "entries_per_file";
            if (k == 2 && i == 5) {
                if (j)
                    break;
                name = "unknown_stops";
            }
            int mode = k == 0 && i == 2                                       ? 4
                       : (k == 0 && i == 8) || (k == 2 && i == 7 && j < 2)    ? 1
                       : k == 2 && ((i == 5 && j == 0) || (i == 6 && j == 0)) ? 2
                                                                              : 0;
            show(&c[i].h[j], name, mode);
        }
        printf("\n");
    }
}

static void clean_hist(hist *h) {
    if (h->f) {
        fclose(h->f);
        h->f = NULL;
    }
}

static void show_crosstab_k_fc(hist *h) {
    printf("probe art: cross_tab closing_k vs frameCount (closing_k,frameCount=count):");
    sorted(h);
    if (h->n) {
        rewind(h->f);
        U x = 0, last = 0, count = 0;
        for (U i = 0; i <= h->n; i++) {
            if (i < h->n && fread(&x, sizeof x, 1, h->f) != 1) die();
            if (i && (i == h->n || x != last)) {
                U k = last >> 32;
                U fc = last & 0xFFFFFFFFULL;
                printf(" (%llu,%llu)=%llu", k, fc, count);
                count = 0;
            }
            if (i < h->n) { last = x; count++; }
        }
        xclose(h->f);
        h->f = NULL;
    }
    printf("\n");
}

static void show_pro_version_x_pad(hist *h) {
    static const char *const pnames[] = {
        "all_zero", "proto_zero_obj_nonzero", "proto_nonzero", "other_nonzero"
    };
    printf("probe pro: version_x_pad_class (version,pad_class=count):");
    sorted(h);
    if (h->n) {
        rewind(h->f);
        U x = 0, last = 0, count = 0;
        for (U i = 0; i <= h->n; i++) {
            if (i < h->n && fread(&x, sizeof x, 1, h->f) != 1) die();
            if (i && (i == h->n || x != last)) {
                U cls = last >> 32;
                U ver = last & 0xFFFFFFFFULL;
                const char *cn = (cls < 4) ? pnames[cls] : "unknown";
                printf(" (%llu,%s)=%llu", ver, cn, count);
                count = 0;
            }
            if (i < h->n) { last = x; count++; }
        }
        xclose(h->f);
        h->f = NULL;
    }
    printf("\n");
}

static void probe_cleanup(probe_state *pb) {
    clean_hist(&pb->art_static_no_k_fc);
    clean_hist(&pb->art_static_no_k_pal);
    clean_hist(&pb->art_static_no_k_rem_256);
    clean_hist(&pb->art_static_lenient_trailing_256);
    clean_hist(&pb->art_static_overrun_256);
    clean_hist(&pb->art_static_overrun_pal);
    clean_hist(&pb->art_nonstatic_mismatch_fc);
    clean_hist(&pb->art_nonstatic_mismatch_pal);
    clean_hist(&pb->art_nonstatic_mismatch_rem_256);
    clean_hist(&pb->art_crosstab_k_fc);
    clean_hist(&pb->mes_line_lengths_256);
    clean_hist(&pb->mes_duplicates_per_file);
    clean_hist(&pb->pro_version);
    clean_hist(&pb->pro_version_x_pad_class);
}

static void probe_report(probe_state *pb, const int kinds[3]) {
    if (kinds[0]) {
        printf("probe art: files=%llu static=%llu nonstatic=%llu static_no_closing_k=%llu nonstatic_mismatch=%llu\n",
               pb->art_files, pb->art_static_files, pb->art_nonstatic_files,
               pb->art_static_no_k, pb->art_nonstatic_mismatch);
        printf("probe art: oversized_frames=%llu files_with_oversized=%llu\n",
               pb->art_oversized_frames, pb->art_files_with_oversized);
        printf("probe art: static_k_gt_1 files=%llu headers_identical=%llu blobs_identical=%llu all_identical=%llu\n",
               pb->art_static_k_gt_1, pb->art_static_k_gt_1_headers_identical,
               pb->art_static_k_gt_1_blobs_identical, pb->art_static_k_gt_1_all_identical);
        printf("probe art: static_no_k");
        show(&pb->art_static_no_k_fc, "frameCount", 0);
        show(&pb->art_static_no_k_pal, "palette_blocks", 0);
        show(&pb->art_static_no_k_rem_256, "remaining_bytes_256", 0);
        printf("\n");
        printf("probe art: static_zero_frames=%llu\n", pb->art_static_zero_frames);
        printf("probe art: static_lenient=%llu", pb->art_static_lenient);
        show(&pb->art_static_lenient_trailing_256, "trailing_256", 0);
        printf("\n");
        printf("probe art: static_overrun_k1=%llu sum_hdr_ds_matches=%llu has_oversized=%llu",
               pb->art_static_overrun_k1, pb->art_static_overrun_hdr_ds_matches,
               pb->art_static_overrun_has_oversized);
        show(&pb->art_static_overrun_256, "overrun_bytes_256", 0);
        show(&pb->art_static_overrun_pal, "palette_blocks", 0);
        printf("\n");
        printf("probe art: decode_check lenient_frames_total=%llu lenient_frames_decode_ok=%llu lenient_frames_decode_fail=%llu fail_errors={",
               pb->lenient_frames_total, pb->lenient_frames_decode_ok, pb->lenient_frames_decode_fail);
        int dfirst = 1;
        for (int e = 1; e < 16; e++) {
            if (pb->lenient_fail_by_code[e] > 0) {
                printf("%s-%d:%llu", dfirst ? "" : ",", e, pb->lenient_fail_by_code[e]);
                dfirst = 0;
            }
        }
        printf("} closing_frames_total=%llu closing_frames_decode_ok=%llu closing_frames_decode_fail=%llu closing_fail_oversized=%llu\n",
               pb->closing_frames_total, pb->closing_frames_decode_ok, pb->closing_frames_decode_fail,
               pb->closing_fail_oversized);
        printf("probe art: nonstatic_mismatch");
        show(&pb->art_nonstatic_mismatch_fc, "frameCount", 0);
        show(&pb->art_nonstatic_mismatch_pal, "palette_blocks", 0);
        show(&pb->art_nonstatic_mismatch_rem_256, "remaining_bytes_256", 0);
        printf("\n");
        show_crosstab_k_fc(&pb->art_crosstab_k_fc);
    }
    if (kinds[1]) {
        printf("probe mes: files=%llu lines=%llu entries=%llu\n",
               pb->mes_files, pb->mes_lines, pb->mes_entries);
        printf("probe mes: lines_over_1024=%llu lines_over_2048=%llu\n",
               pb->mes_lines_over_1024, pb->mes_lines_over_2048);
        printf("probe mes:");
        show(&pb->mes_line_lengths_256, "line_lengths_256", 0);
        printf("\n");
        printf("probe mes: duplicates files_with_duplicates=%llu total_duplicate_entries=%llu duplicate_keys=%llu",
               pb->mes_files_with_duplicates, pb->mes_duplicate_entries, pb->mes_duplicate_keys);
        show(&pb->mes_duplicates_per_file, "duplicates_per_file", 0);
        printf("\n");
        printf("probe mes: entries_spanning_newlines=%llu files_with_multiline_entries=%llu multiline_tokens=%llu\n",
               pb->mes_entries_spanning_newlines, pb->mes_files_with_multiline_entries, pb->mes_multiline_tokens);
        printf("probe mes: unbalanced_braces total=%llu lines=%llu files_with_unbalanced=%llu\n",
               pb->mes_unbalanced_braces, pb->mes_lines_unbalanced_braces, pb->mes_files_with_unbalanced_braces);
    }
    if (kinds[2]) {
        printf("probe pro: records=%llu\n", pb->pro_records);
        printf("probe pro:");
        show(&pb->pro_version, "version", 0);
        printf("\n");
        printf("probe pro: record_pad_class (all_zero=%llu, proto_zero_obj_nonzero=%llu, proto_nonzero=%llu, other=%llu)\n",
               pb->pro_pad_all_zero, pb->pro_pad_header_nonzero, pb->pro_pad_proto_nonzero, pb->pro_pad_other_nonzero);
        show_pro_version_x_pad(&pb->pro_version_x_pad_class);
        printf("probe pro: objectid_paddings total_oids=%llu all_zero=%llu nonzero=%llu (pad2_zero_pad4_nonzero=%llu, pad2_nonzero_pad4_zero=%llu, both_nonzero=%llu)\n",
               pb->pro_total_oids, pb->pro_oids_all_zero, pb->pro_oids_nonzero,
               pb->pro_oids_pad2_zero_pad4_nonzero, pb->pro_oids_pad2_nonzero_pad4_zero,
               pb->pro_oids_pad2_nonzero_pad4_nonzero);
    }
}

int arc_fmt_census(int argc, char **argv) {
    int layers = 0;
    int is_probe = 0;
    const char *args[2];
    unsigned na = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--all-layers")) {
            if (layers)
                return 2;
            layers = 1;
        } else if (!strcmp(argv[i], "--probe") || !strcmp(argv[i], "--probe-b068") ||
                   !strcmp(argv[i], "--b068")) {
            if (is_probe)
                return 2;
            is_probe = 1;
        } else if (na < 2)
            args[na++] = argv[i];
        else
            return 2;
    }
    if (na != 2)
        return 2;
    census s = {0};
    s.is_probe = is_probe;
    if (!strcmp(args[0], "all") || !strcmp(args[0], "probe") || !strcmp(args[0], "b068")) {
        s.kinds[0] = s.kinds[1] = s.kinds[2] = 1;
        if (strcmp(args[0], "all"))
            s.is_probe = 1;
    } else if (!strcmp(args[0], "art") || !strcmp(args[0], "probe-art")) {
        s.kinds[0] = 1;
        if (!strcmp(args[0], "probe-art"))
            s.is_probe = 1;
    } else if (!strcmp(args[0], "mes") || !strcmp(args[0], "probe-mes")) {
        s.kinds[1] = 1;
        if (!strcmp(args[0], "probe-mes"))
            s.is_probe = 1;
    } else if (!strcmp(args[0], "pro") || !strcmp(args[0], "probe-pro")) {
        s.kinds[2] = 1;
        if (!strcmp(args[0], "probe-pro"))
            s.is_probe = 1;
    } else {
        return 2;
    }
    struct stat st;
    if (stat(args[1], &st) || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "census: invalid install directory\n");
        return 1;
    }
    char err[256];
    s.v = arc_vfs_open(args[1], err, sizeof err);
    if (!s.v || arc_vfs_open_failures(s.v)) {
        fprintf(stderr, "census: install could not be indexed\n");
        free(s.scratch);
    arc_vfs_close(s.v);
        return 1;
    }
    U physical_pro = 0;
    if (!s.is_probe) {
        /* Record physical-copy counts independently of selection, so a resolved
         * run still reports loose proto counts and overlay additions/overrides. */
        for (size_t i = 0; i < arc_vfs_entry_count(s.v); i++) {
            const char *path, *label;
            int loose;
            if (arc_vfs_entry_describe(s.v, i, &path, &label, &loose) != 0)
                die();
            if (kind(path) == 2) {
                s.p[0].c[1] += loose;
                if (loose && !strcmp(label, "loose:data") && !strncmp(path, "proto\\", 6))
                    s.p[0].c[3]++;
            }
        }
        for (size_t i = 0; i < arc_vfs_entry_count(s.v); i++) {
            const char *path;
            if (arc_vfs_entry_describe(s.v, i, &path, NULL, NULL) != 0)
                die();
            physical_pro += kind(path) == 2;
        }
    }
    if (layers) {
        for (size_t i = 0; i < arc_vfs_entry_count(s.v); i++) {
            const char *path;
            int loose;
            if (arc_vfs_entry_describe(s.v, i, &path, NULL, &loose) != 0)
                die();
            scan(&s, path, i, 1, loose);
        }
    } else if (arc_vfs_enumerate(s.v, NULL, winner, &s) != 0) {
        fprintf(stderr, "census: temporary storage unavailable\n");
        free(s.scratch);
    arc_vfs_close(s.v);
        return 1;
    }
    if (s.is_probe) {
        probe_report(&s.pb, s.kinds);
        probe_cleanup(&s.pb);
    } else {
        if (!layers && s.kinds[2])
            s.p[0].c[2] = physical_pro - s.p[0].c[0];
        if (s.kinds[0]) {
            report(s.a, "art", 9);
        }
        if (s.kinds[1]) {
            report(s.m, "mes", 6);
        }
        if (s.kinds[2]) {
            report(s.p, "pro", 9);
        }
    }
    free(s.scratch);
    arc_vfs_close(s.v);
    return 0;
}
