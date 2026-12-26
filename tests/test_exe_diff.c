/* SPDX-License-Identifier: GPL-3.0-or-later */
/* exe-diff regression (B-021): all fixtures are invented synthetic PE32
 * images -- no game data (CLAUDE.md / LEGAL §3). Two pairs:
 *  1. "semantic" pair with hand-computed raw/merged run counts (gap-8
 *     merging, gap bytes included in merged totals, identical sections,
 *     unmatched + va-mismatch sections, --top ordering).
 *  2. "findings-shaped" pair engineered so the diff matches the published
 *     FINDINGS 5/5.1 numbers exactly (.text 292 raw/1791 B -> 234 merged/
 *     1940 B, .data 395/1001 B), proving --verify reproduces them.
 * Malformed inputs must exit 2; --verify mismatch must exit 1.
 * Usage: test_exe_diff <path-to-exe-diff> <scratch-dir> */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}

typedef struct { char name[8]; uint32_t rva; buf data; } TSec;

/* Minimal PE32: DOS header, PE sig, COFF, 224-B optional header, section
 * table, raw section data from file offset 0x400. Only the fields the tool
 * parses are populated; everything else is zero. */
static void write_pe(const char *path, TSec *secs, unsigned n)
{
    size_t raw = 0x400;
    for (unsigned i = 0; i < n; i++) raw += secs[i].data.n;
    buf x = {0};
    for (size_t i = 0; i < raw; i++) { uint8_t z = 0; bput(&x, &z, 1); }
    uint8_t *b = x.b;
    b[0] = 'M'; b[1] = 'Z';
    uint32_t lfanew = 0x80;
    memcpy(b + 0x3C, &lfanew, 4);
    size_t pe = lfanew;
    b[pe] = 'P'; b[pe + 1] = 'E'; b[pe + 2] = 0; b[pe + 3] = 0;
    uint16_t machine = 0x14C, nsec = (uint16_t)n, optsize = 224;
    memcpy(b + pe + 4, &machine, 2);
    memcpy(b + pe + 6, &nsec, 2);
    memcpy(b + pe + 20, &optsize, 2);
    size_t opt = pe + 24;
    uint16_t magic = 0x10B;
    memcpy(b + opt, &magic, 2);
    uint32_t imagebase = 0x400000;
    memcpy(b + opt + 28, &imagebase, 4);
    size_t tbl = opt + optsize;
    uint32_t ptr = 0x400;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *e = b + tbl + 40u * i;
        memset(e, 0, 40);
        memcpy(e, secs[i].name, 8);
        uint32_t vsize = (uint32_t)secs[i].data.n, va = secs[i].rva;
        uint32_t rs = (uint32_t)secs[i].data.n, rp = ptr;
        memcpy(e + 8, &vsize, 4); memcpy(e + 12, &va, 4);
        memcpy(e + 16, &rs, 4); memcpy(e + 20, &rp, 4);
        memcpy(b + ptr, secs[i].data.b, secs[i].data.n);
        ptr += rs;
    }
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); fails++; free(x.b); return; }
    fwrite(x.b, 1, x.n, f);
    fclose(f);
    free(x.b);
}

static buf sec_fill(const char *name, uint32_t rva, size_t size, uint8_t byte)
{
    buf d = {0};
    d.b = malloc(size ? size : 1);
    memset(d.b, byte, size);
    d.n = d.cap = size;
    (void)name; (void)rva;
    return d;
}

static void poke(buf *d, uint32_t off, uint32_t len, uint8_t val)
{
    memset(d->b + off, val, len);
}

static char *read_out(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)n + 1);
    if (fread(s, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(s); return NULL; }
    s[n] = 0;
    fclose(f);
    return s;
}

static int run_tool(const char *tool, const char *dir, const char *args,
                    const char *tag, char **out)
{
    char cmd[4096], path[1024];
    snprintf(path, sizeof path, "%s/%s.out", dir, tag);
    snprintf(cmd, sizeof cmd, "\"%s\" %s > \"%s\" 2>&1", tool, args, path);
    int st = system(cmd);
    *out = read_out(path);
    if (!*out) { printf("no output for %s\n", tag); fails++; return -1; }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void make_semantic(const char *dir)
{
    /* A: all 0xAA; B: same with poked diffs. */
    TSec a[3], b[3];
    memset(a, 0, sizeof a); memset(b, 0, sizeof b);
    memcpy(a[0].name, ".text", 6); a[0].rva = 0x1000; a[0].data = sec_fill(".text", 0x1000, 0x1000, 0xAA);
    memcpy(a[1].name, ".data", 6); a[1].rva = 0x2000; a[1].data = sec_fill(".data", 0x2000, 0x1000, 0xAA);
    memcpy(a[2].name, ".rdata", 7); a[2].rva = 0x3000; a[2].data = sec_fill(".rdata", 0x3000, 0x800, 0xAA);
    for (int i = 0; i < 3; i++) {
        b[i] = a[i];
        b[i].data = sec_fill("", 0, a[i].data.n, 0xAA);
    }
    /* .text raw runs: 0(3),10(4) gap7 -> merged 0..14 (14); 100(5),108(2)
     * gap3 -> merged 100..110 (10); 200(1) alone -> raw 5/15, merged 3/25. */
    poke(&b[0].data, 0, 3, 0x55); poke(&b[0].data, 10, 4, 0x55);
    poke(&b[0].data, 100, 5, 0x55); poke(&b[0].data, 108, 2, 0x55);
    poke(&b[0].data, 200, 1, 0x55);
    /* .data: 0(2), 20(3): gap 18 > 8 -> raw 2/5, merged 2/5. */
    poke(&b[1].data, 0, 2, 0x55); poke(&b[1].data, 20, 3, 0x55);
    /* .rdata identical -> 0/0. */
    char pa[1024], pb[1024];
    snprintf(pa, sizeof pa, "%s/sem_a.bin", dir);
    snprintf(pb, sizeof pb, "%s/sem_b.bin", dir);
    write_pe(pa, a, 3);
    write_pe(pb, b, 3);
    for (int i = 0; i < 3; i++) { free(a[i].data.b); free(b[i].data.b); }
}

static void make_findings(const char *dir)
{
    /* .text engineered to FINDINGS 5/5.1: 58 pair-groups (2 raw runs of 6,
     * gap 3 x33 then gap 2 x25 = 149 gap bytes) + 175 single runs of 6 +
     * 1 final single run of 45 -> 292 raw runs / 1791 B, 234 merged runs /
     * 1940 B (gap bytes included). .data: 394 runs of 2 + 1 run of 213,
     * spacing 16 (gap 14 > 8) -> raw == merged = 395/1001 both ways. */
    TSec a[3], b[3];
    memset(a, 0, sizeof a); memset(b, 0, sizeof b);
    memcpy(a[0].name, ".text", 6); a[0].rva = 0x1000; a[0].data = sec_fill(".text", 0x1000, 0x8000, 0xAA);
    memcpy(a[1].name, ".data", 6); a[1].rva = 0x2000; a[1].data = sec_fill(".data", 0x2000, 0x8000, 0xAA);
    memcpy(a[2].name, ".rdata", 7); a[2].rva = 0x3000; a[2].data = sec_fill(".rdata", 0x3000, 0x400, 0xAA);
    for (int i = 0; i < 3; i++) {
        b[i] = a[i];
        b[i].data = sec_fill("", 0, a[i].data.n, 0xAA);
    }
    uint32_t pos = 0, runs = 0, singles = 0;
    for (uint32_t g = 0; g < 58; g++) {
        uint32_t gap = g < 33 ? 3 : 2;
        poke(&b[0].data, pos, 6, 0x55); runs++;
        poke(&b[0].data, pos + 6 + gap, 6, 0x55); runs++;
        pos += 12 + gap + 16;
    }
    for (uint32_t s = 0; s < 176; s++) {
        uint32_t len = (++singles == 176) ? 45 : 6;
        poke(&b[0].data, pos, len, 0x55); runs++;
        pos += len + 16;
    }
    EXPECT(runs == 292);
    pos = 0;
    for (uint32_t r = 0; r < 395; r++) {
        uint32_t len = (r == 394) ? 213 : 2;
        poke(&b[1].data, pos, len, 0x55);
        pos += len + 16;
    }
    EXPECT(pos < 0x8000);
    char pa[1024], pb[1024];
    snprintf(pa, sizeof pa, "%s/find_a.bin", dir);
    snprintf(pb, sizeof pb, "%s/find_b.bin", dir);
    write_pe(pa, a, 3);
    write_pe(pb, b, 3);
    for (int i = 0; i < 3; i++) { free(a[i].data.b); free(b[i].data.b); }
}

static void make_extra(const char *dir)
{
    /* B has one extra section (.EXTRA) and a same-name/different-VA
     * section (.MOVE) -> unmatched B-only + va-mismatch, rc 0. */
    TSec a[1], b[2];
    memset(a, 0, sizeof a); memset(b, 0, sizeof b);
    memcpy(a[0].name, ".MOVE", 6); a[0].rva = 0x5000; a[0].data = sec_fill("", 0, 0x200, 0xAA);
    memcpy(b[0].name, ".MOVE", 6); b[0].rva = 0x6000; b[0].data = sec_fill("", 0, 0x200, 0xAA);
    memcpy(b[1].name, ".EXTRA", 7); b[1].rva = 0x7000; b[1].data = sec_fill("", 0, 0x200, 0xAA);
    char pa[1024], pb[1024];
    snprintf(pa, sizeof pa, "%s/extra_a.bin", dir);
    snprintf(pb, sizeof pb, "%s/extra_b.bin", dir);
    write_pe(pa, a, 1);
    write_pe(pb, b, 2);
    free(a[0].data.b); free(b[0].data.b); free(b[1].data.b);
}

int main(int argc, char **argv)
{
    if (argc != 3) { printf("usage: test_exe_diff <exe-diff> <scratch-dir>\n"); return 1; }
    const char *tool = argv[1], *dir = argv[2];
    mkdir(dir, 0755);
    char args[2048], *out;
    int rc;

    make_semantic(dir);
    make_findings(dir);
    make_extra(dir);

    /* 1. semantic pair: hand-computed raw/merged totals + rc 0. */
    snprintf(args, sizeof args, "\"%s/sem_a.bin\" \"%s/sem_b.bin\"", dir, dir);
    rc = run_tool(tool, dir, args, "sem", &out);
    EXPECT(rc == 0);
    EXPECT(strstr(out, "section .text va=0x00401000 raw_size=4096"));
    EXPECT(strstr(out, "raw    runs=5 bytes=15"));
    EXPECT(strstr(out, "merged runs=3 bytes=25"));
    EXPECT(strstr(out, "section .data va=0x00402000 raw_size=4096"));
    EXPECT(strstr(out, "raw    runs=2 bytes=5"));
    EXPECT(strstr(out, "merged runs=2 bytes=5"));
    EXPECT(strstr(out, "section .rdata"));
    /* .rdata: raw and merged lines both zero. */
    {
        const char *p = strstr(out, "section .rdata");
        EXPECT(p && strstr(p, "raw    runs=0 bytes=0") && strstr(p, "merged runs=0 bytes=0"));
    }
    free(out);

    /* 2. --top 2 ordering: largest merged run first, third omitted. */
    snprintf(args, sizeof args, "--top 2 \"%s/sem_a.bin\" \"%s/sem_b.bin\"", dir, dir);
    rc = run_tool(tool, dir, args, "top", &out);
    EXPECT(rc == 0);
    {
        const char *p14 = strstr(out, "va=0x00401000 size=14");
        const char *p10 = strstr(out, "va=0x00401064 size=10");
        const char *p1 = strstr(out, "size=1\n");
        EXPECT(p14 && p10 && p14 < p10);
        EXPECT(!p1);
    }
    free(out);

    /* 3. findings-shaped pair: --verify reproduces the 5/5.1 numbers. */
    snprintf(args, sizeof args, "--verify \"%s/find_a.bin\" \"%s/find_b.bin\"", dir, dir);
    rc = run_tool(tool, dir, args, "verify_ok", &out);
    EXPECT(rc == 0);
    EXPECT(strstr(out, "raw    runs=292 bytes=1791"));
    EXPECT(strstr(out, "merged runs=234 bytes=1940"));
    EXPECT(strstr(out, "raw    runs=395 bytes=1001"));
    EXPECT(strstr(out, "merged runs=395 bytes=1001"));
    EXPECT(strstr(out, "verify: PASS"));
    free(out);

    /* 4. --verify mismatch on the semantic pair: rc 1. */
    snprintf(args, sizeof args, "--verify \"%s/sem_a.bin\" \"%s/sem_b.bin\"", dir, dir);
    rc = run_tool(tool, dir, args, "verify_fail", &out);
    EXPECT(rc == 1);
    EXPECT(strstr(out, "verify: FAIL"));
    free(out);

    /* 5. extra/va-mismatch sections are reported, rc stays 0. */
    snprintf(args, sizeof args, "\"%s/extra_a.bin\" \"%s/extra_b.bin\"", dir, dir);
    rc = run_tool(tool, dir, args, "extra", &out);
    EXPECT(rc == 0);
    EXPECT(strstr(out, "unmatched: B-only: .EXTRA"));
    EXPECT(strstr(out, "va-mismatch"));
    free(out);

    /* 6. malformed inputs: truncated + non-PE -> rc 2. */
    {
        char path[1024];
        snprintf(path, sizeof path, "%s/trunc.bin", dir);
        FILE *f = fopen(path, "wb");
        if (!f) { printf("cannot write %s\n", path); fails++; }
        else {
            for (int i = 0; i < 100; i++) fputc(0, f);
            fclose(f);
        }
        snprintf(args, sizeof args, "\"%s/trunc.bin\" \"%s/sem_b.bin\"", dir, dir);
        rc = run_tool(tool, dir, args, "trunc", &out);
        EXPECT(rc == 2);
        free(out);

        snprintf(path, sizeof path, "%s/notpe.bin", dir);
        f = fopen(path, "wb");
        if (!f) { printf("cannot write %s\n", path); fails++; }
        else { fputs("this is not a PE file at all, just text\n", f); fclose(f); }
        snprintf(args, sizeof args, "\"%s/notpe.bin\" \"%s/sem_b.bin\"", dir, dir);
        rc = run_tool(tool, dir, args, "notpe", &out);
        EXPECT(rc == 2);
        EXPECT(strstr(out, "not an MZ image"));
        /* No user-directory leakage in the error output (LEGAL 3). */
        EXPECT(!strstr(out, dir));
        free(out);
    }

    /* 7. usage error: rc 2. */
    rc = run_tool(tool, dir, "", "usage", &out);
    EXPECT(rc == 2);
    free(out);

    if (fails) { printf("test_exe_diff: %d failure(s)\n", fails); return 1; }
    printf("test_exe_diff: all checks passed\n");
    return 0;
}
