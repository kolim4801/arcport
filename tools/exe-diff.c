/* SPDX-License-Identifier: GPL-3.0-or-later */
/* exe-diff -- offsets-only PE32 section byte-diff (B-021, LEGAL §3/§4).
 *
 * Compares the raw bytes of same-named, same-VA sections of two PE32 images
 * supplied by the user (e.g. the user's own original vs patched game exe) and
 * prints, per section, the count and total size of contiguous differing-byte
 * runs -- raw, and merged where neighbouring runs are separated by a gap of
 * at most N bytes (default 8, the FINDINGS §5 convention; the merged totals
 * include the gap bytes). --full / --top list individual runs as VA + size.
 *
 * Legal design constraints (LEGAL §3/§4, D-055): the tool NEVER prints byte
 * values, disassembly, or decompiler-derived content -- only virtual
 * addresses, sizes and counts. Input paths are reduced to basenames so no
 * user directory leaks into output or logs. It reads exactly the two files
 * passed as arguments and persists nothing.
 *
 * --verify compares the computed .text/.data summary against the reference
 * numbers published in docs/re/FINDINGS.md §5/§5.1 (2026-10-30) for the
 * UAP 2.0.2 vs GOG 1.0.7.4 pair (.text 234 merged runs / 1940 B, 292 raw /
 * 1791 B; .data 395 runs / 1001 B) and exits 1 on mismatch, so any user can
 * reproduce the published numbers from their own files. §5.1 does not state
 * whether the .data totals are raw or gap-merged; --verify accepts either
 * and reports which one matched.
 *
 * Exit codes: 0 diff computed (and --verify passed); 1 --verify mismatch;
 * 2 usage, IO or PE parse error.
 */
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SECTIONS 96
#define DEFAULT_MERGE_GAP 8u
#define FINDINGS_TEXT_RAW_RUNS 292u   /* FINDINGS §5.1 */
#define FINDINGS_TEXT_RAW_BYTES 1791u /* FINDINGS §5.1 */
#define FINDINGS_TEXT_MRG_RUNS 234u   /* FINDINGS §5 */
#define FINDINGS_TEXT_MRG_BYTES 1940u /* FINDINGS §5 */
#define FINDINGS_DATA_RUNS 395u       /* FINDINGS §5 */
#define FINDINGS_DATA_BYTES 1001u     /* FINDINGS §5 */

typedef struct {
    char name[9]; /* 8 PE name bytes + NUL */
    uint32_t vsize, va, rawsize, rawptr;
} PeSection;

typedef struct {
    uint8_t *data;
    size_t size;
    PeSection sec[MAX_SECTIONS];
    unsigned nsec;
    uint32_t image_base;
} PeImage;

typedef struct {
    uint32_t off; /* section-relative byte offset */
    uint32_t len;
} Run;

typedef struct {
    Run *v;
    size_t n, cap;
} RunVec;

static void die_usage(void)
{
    fprintf(stderr,
        "usage: exe-diff [--merge-gap N] [--top N] [--full] [--sections a,b]\n"
        "                [--verify] <fileA> <fileB>\n"
        "  offsets-only PE32 section diff (LEGAL 3/4: no byte values printed)\n"
        "  --merge-gap N  merge runs separated by <= N bytes (default 8)\n"
        "  --top N        print the N largest merged runs per section\n"
        "  --full         print every merged run per section (offsets only)\n"
        "  --sections l   restrict to comma-separated section names\n"
        "  --verify       assert FINDINGS 5/5.1 numbers; exit 1 on mismatch\n");
    exit(2);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) { fprintf(stderr, "exe-diff: out of memory\n"); exit(2); }
    return p;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    const char *t = strrchr(path, '\\');
    if (t && (!s || t > s)) s = t;
    return s ? s + 1 : path;
}

static int load_pe(const char *path, PeImage *img)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "exe-diff: cannot open %s\n", base_name(path)); return -1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return -1; }
    img->size = (size_t)n;
    img->data = xmalloc(img->size);
    if (fread(img->data, 1, img->size, f) != img->size) {
        fprintf(stderr, "exe-diff: short read on %s\n", base_name(path));
        fclose(f); free(img->data); return -1;
    }
    fclose(f);

    const uint8_t *b = img->data;
    if (img->size < 0x40 || rd16(b) != 0x5A4D) { /* MZ */
        fprintf(stderr, "exe-diff: %s: not an MZ image\n", base_name(path));
        goto bad;
    }
    uint32_t lfanew = rd32(b + 0x3C);
    if (lfanew < 0x40 || (size_t)lfanew + 4 + 20 > img->size || rd32(b + lfanew) != 0x4550) {
        fprintf(stderr, "exe-diff: %s: no PE signature\n", base_name(path));
        goto bad;
    }
    const uint8_t *coff = b + lfanew + 4;
    uint16_t machine = rd16(coff);
    if (machine != 0x14C && machine != 0x8664) { /* i386 or x86-64 */
        fprintf(stderr, "exe-diff: %s: unsupported machine 0x%04x\n",
                base_name(path), machine);
        goto bad;
    }
    img->nsec = rd16(coff + 2);
    uint16_t opt_size = rd16(coff + 16);
    if (img->nsec == 0 || img->nsec > MAX_SECTIONS || opt_size < 60) {
        fprintf(stderr, "exe-diff: %s: bad section/optional header count\n", base_name(path));
        goto bad;
    }
    const uint8_t *opt = coff + 20;
    uint16_t magic = rd16(opt);
    unsigned base_off;
    if (magic == 0x10B) base_off = 28;      /* PE32 */
    else if (magic == 0x20B) base_off = 24; /* PE32+ */
    else {
        fprintf(stderr, "exe-diff: %s: not a PE32/PE32+ optional header\n", base_name(path));
        goto bad;
    }
    img->image_base = rd32(opt + base_off);

    const uint8_t *tbl = opt + opt_size;
    if ((size_t)(tbl - b) + 40u * img->nsec > img->size) {
        fprintf(stderr, "exe-diff: %s: section table past EOF\n", base_name(path));
        goto bad;
    }
    for (unsigned i = 0; i < img->nsec; i++) {
        const uint8_t *e = tbl + 40u * i;
        PeSection *s = &img->sec[i];
        memcpy(s->name, e, 8);
        s->name[8] = 0;
        s->vsize = rd32(e + 8);
        s->va = rd32(e + 12);
        s->rawsize = rd32(e + 16);
        s->rawptr = rd32(e + 20);
        if (s->rawsize > 0 &&
            ((uint64_t)s->rawptr + s->rawsize > (uint64_t)img->size)) {
            fprintf(stderr, "exe-diff: %s: section %s extends past EOF\n",
                    base_name(path), s->name);
            goto bad;
        }
    }
    return 0;
bad:
    free(img->data);
    img->data = NULL;
    return -1;
}

static void runs_push(RunVec *v, uint32_t off, uint32_t len)
{
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 64;
        v->v = realloc(v->v, v->cap * sizeof *v->v);
        if (!v->v) { fprintf(stderr, "exe-diff: out of memory\n"); exit(2); }
    }
    v->v[v->n].off = off;
    v->v[v->n].len = len;
    v->n++;
}

/* Raw contiguous runs where the two buffers differ (same length buffers). */
static RunVec collect_runs(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    RunVec v = {0};
    uint32_t i = 0;
    while (i < n) {
        if (a[i] != b[i]) {
            uint32_t start = i;
            while (i < n && a[i] != b[i]) i++;
            runs_push(&v, start, i - start);
        } else {
            i++;
        }
    }
    return v;
}

/* Merge neighbouring raw runs whose gap is <= gap bytes; merged run lengths
 * include the gap bytes (FINDINGS §5: "1940 B includes the gap bytes"). */
static RunVec merge_runs(const RunVec *raw, uint32_t gap)
{
    RunVec v = {0};
    for (size_t i = 0; i < raw->n; i++) {
        uint32_t start = raw->v[i].off;
        uint32_t end = raw->v[i].off + raw->v[i].len;
        while (i + 1 < raw->n && raw->v[i + 1].off >= end &&
               raw->v[i + 1].off - end <= gap) {
            i++;
            end = raw->v[i].off + raw->v[i].len;
        }
        runs_push(&v, start, end - start);
    }
    return v;
}

static uint64_t runs_total(const RunVec *v)
{
    uint64_t t = 0;
    for (size_t i = 0; i < v->n; i++) t += v->v[i].len;
    return t;
}

static int run_cmp_size(const void *pa, const void *pb)
{
    const Run *a = pa, *b = pb;
    if (a->len != b->len) return a->len > b->len ? -1 : 1;
    return a->off < b->off ? -1 : a->off > b->off ? 1 : 0;
}

static int section_wanted(const PeSection *s, char **filter, unsigned nfilter)
{
    if (!nfilter) return 1;
    for (unsigned i = 0; i < nfilter; i++)
        if (strcmp(s->name, filter[i]) == 0) return 1;
    return 0;
}

typedef struct {
    int present;
    uint32_t raw_runs, raw_bytes, mrg_runs, mrg_bytes;
} SecSummary;

static int find_section(const PeImage *img, const char *name)
{
    for (unsigned i = 0; i < img->nsec; i++)
        if (strcmp(img->sec[i].name, name) == 0) return (int)i;
    return -1;
}

/* Diffs one matched section pair; fills s; returns 0 on success. */
static int diff_section(const PeImage *a, const PeImage *b, unsigned ia, unsigned ib,
                        uint32_t merge_gap, SecSummary *s, RunVec *merged)
{
    const PeSection *sa = &a->sec[ia], *sb = &b->sec[ib];
    memset(s, 0, sizeof *s);
    s->present = 1;
    uint32_t n = sa->rawsize < sb->rawsize ? sa->rawsize : sb->rawsize;
    RunVec raw = collect_runs(a->data + sa->rawptr, b->data + sb->rawptr, n);
    RunVec mrg = merge_runs(&raw, merge_gap);
    s->raw_runs = (uint32_t)raw.n;
    s->raw_bytes = (uint32_t)runs_total(&raw);
    s->mrg_runs = (uint32_t)mrg.n;
    s->mrg_bytes = (uint32_t)runs_total(&mrg);
    if (merged) *merged = mrg; else free(mrg.v);
    free(raw.v);
    return 0;
}

static void print_runs(const RunVec *mrg, const PeSection *s, uint32_t image_base,
                       size_t limit)
{
    Run *sorted = xmalloc(mrg->n * sizeof *sorted);
    memcpy(sorted, mrg->v, mrg->n * sizeof *sorted);
    qsort(sorted, mrg->n, sizeof *sorted, run_cmp_size);
    for (size_t i = 0; i < mrg->n && i < limit; i++)
        printf("    va=0x%08" PRIx32 " size=%" PRIu32 "\n",
               image_base + s->va + sorted[i].off, sorted[i].len);
    free(sorted);
}

static int verify_findings(const SecSummary *text, const SecSummary *data)
{
    int ok = 1;
    printf("verify vs docs/re/FINDINGS.md 5/5.1 (2026-10-30):\n");
    struct { const char *what; uint32_t got, want; } checks[] = {
        { ".text raw runs", text->present ? text->raw_runs : 0, FINDINGS_TEXT_RAW_RUNS },
        { ".text raw bytes", text->present ? text->raw_bytes : 0, FINDINGS_TEXT_RAW_BYTES },
        { ".text merged runs", text->present ? text->mrg_runs : 0, FINDINGS_TEXT_MRG_RUNS },
        { ".text merged bytes", text->present ? text->mrg_bytes : 0, FINDINGS_TEXT_MRG_BYTES },
    };
    for (size_t i = 0; i < sizeof checks / sizeof *checks; i++) {
        printf("  %-20s got=%" PRIu32 " want=%" PRIu32 " %s\n", checks[i].what,
               checks[i].got, checks[i].want,
               checks[i].got == checks[i].want ? "OK" : "FAIL");
        if (checks[i].got != checks[i].want) ok = 0;
    }
    if (!text->present) { printf("  .text section missing\n"); ok = 0; }
    if (!data->present) { printf("  .data section missing\n"); ok = 0; }
    else {
        /* 5 does not say whether the .data totals are raw or gap-merged. */
        int raw_ok = data->raw_runs == FINDINGS_DATA_RUNS &&
                     data->raw_bytes == FINDINGS_DATA_BYTES;
        int mrg_ok = data->mrg_runs == FINDINGS_DATA_RUNS &&
                     data->mrg_bytes == FINDINGS_DATA_BYTES;
        printf("  %-20s got raw=%" PRIu32 "/%" PRIu32 " merged=%" PRIu32
               "/%" PRIu32 " want=%" PRIu32 "/%" PRIu32 " %s%s\n",
               ".data runs/bytes", data->raw_runs, data->raw_bytes,
               data->mrg_runs, data->mrg_bytes, FINDINGS_DATA_RUNS,
               FINDINGS_DATA_BYTES, raw_ok ? "OK(raw)" : "",
               mrg_ok ? "OK(merged)" : "");
        if (!raw_ok && !mrg_ok) ok = 0;
    }
    printf("verify: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    uint32_t merge_gap = DEFAULT_MERGE_GAP;
    unsigned top = 0, full = 0, verify = 0, nfilter = 0;
    char *filter[MAX_SECTIONS];
    const char *paths[2] = {0, 0};
    int npaths = 0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--merge-gap") == 0 && i + 1 < argc) {
            merge_gap = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(arg, "--top") == 0 && i + 1 < argc) {
            top = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(arg, "--full") == 0) {
            full = 1;
        } else if (strcmp(arg, "--verify") == 0) {
            verify = 1;
        } else if (strcmp(arg, "--sections") == 0 && i + 1 < argc) {
            char *list = argv[++i];
            for (char *tok = strtok(list, ","); tok; tok = strtok(NULL, ",")) {
                if (nfilter < MAX_SECTIONS) filter[nfilter++] = tok;
            }
        } else if (arg[0] == '-' && arg[1] != '\0') {
            die_usage();
        } else if (npaths < 2) {
            paths[npaths++] = arg;
        } else {
            die_usage();
        }
    }
    if (npaths != 2) die_usage();

    PeImage a, b;
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    if (load_pe(paths[0], &a) != 0) return 2;
    if (load_pe(paths[1], &b) != 0) { free(a.data); return 2; }

    printf("exe-diff A=%s B=%s merge-gap=%" PRIu32 "\n",
           base_name(paths[0]), base_name(paths[1]), merge_gap);

    SecSummary text_s = {0}, data_s = {0};
    int rc = 0;
    for (unsigned ia = 0; ia < a.nsec; ia++) {
        const PeSection *sa = &a.sec[ia];
        int ib = find_section(&b, sa->name);
        if (ib < 0) {
            if (section_wanted(sa, filter, nfilter))
                printf("unmatched: A-only: %s (va=0x%08" PRIx32 ")\n",
                       sa->name, a.image_base + sa->va);
            continue;
        }
        if (!section_wanted(sa, filter, nfilter)) continue;
        const PeSection *sb = &b.sec[(unsigned)ib];
        if (sa->va != sb->va) {
            printf("unmatched: %s va-mismatch 0x%08" PRIx32 " vs 0x%08" PRIx32
                   " (skipped)\n", sa->name, a.image_base + sa->va,
                   b.image_base + sb->va);
            continue;
        }
        SecSummary s;
        RunVec mrg;
        diff_section(&a, &b, ia, (unsigned)ib, merge_gap, &s, &mrg);
        printf("section %s va=0x%08" PRIx32 " raw_size=%" PRIu32 "%s\n",
               sa->name, a.image_base + sa->va,
               sa->rawsize < sb->rawsize ? sa->rawsize : sb->rawsize,
               sa->rawsize != sb->rawsize ? " (sizes differ, min compared)" : "");
        printf("  raw    runs=%" PRIu32 " bytes=%" PRIu32 "\n", s.raw_runs, s.raw_bytes);
        printf("  merged runs=%" PRIu32 " bytes=%" PRIu32 "\n", s.mrg_runs, s.mrg_bytes);
        if (full) print_runs(&mrg, sa, a.image_base, mrg.n);
        else if (top) print_runs(&mrg, sa, a.image_base, top);
        if (strcmp(sa->name, ".text") == 0) text_s = s;
        if (strcmp(sa->name, ".data") == 0) data_s = s;
        free(mrg.v);
    }
    for (unsigned ib = 0; ib < b.nsec; ib++) {
        if (find_section(&a, b.sec[ib].name) < 0 &&
            section_wanted(&b.sec[ib], filter, nfilter))
            printf("unmatched: B-only: %s (va=0x%08" PRIx32 ")\n",
                   b.sec[ib].name, b.image_base + b.sec[ib].va);
    }

    if (verify) rc = verify_findings(&text_s, &data_s);
    free(a.data);
    free(b.data);
    return rc;
}
