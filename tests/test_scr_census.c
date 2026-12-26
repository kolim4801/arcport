/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-fmt SCR census regression (Codex CR r2): a census over a mixture of
 * one unparseable .scr and one valid .scr must base its statistics on the
 * parsed file ALONE — the failed parse must not pull the num_entries mean down
 * nor hold the minimum size at its zero-initialised value. It must also emit
 * the num_entries value:count distribution (§14 check 3) over parsed files
 * only (CodeRabbit PR #28).
 * All bytes are invented; no game data (CLAUDE.md / LEGAL §3).
 * Usage: test_scr_census <path-to-arcport-fmt> <scratch-dir> */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* The one valid file carries NE entries; a SCR is a 64-byte prefix followed by
 * NE fixed 132-byte entries (SA-06 §2/§3). NE is deliberately != 2*NE so the
 * old (files-denominator) mean would be a distinct, wrong value. */
#define NE          36
#define VALID_SIZE  (64u + (unsigned)NE * 132u)

/* Little-endian u32 into b at off. */
static void put_u32(uint8_t *b, size_t off, uint32_t v)
{
    b[off] = (uint8_t)v; b[off + 1] = (uint8_t)(v >> 8);
    b[off + 2] = (uint8_t)(v >> 16); b[off + 3] = (uint8_t)(v >> 24);
}

static int write_file(const char *dir, const char *name, const uint8_t *data, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/data/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); fails++; return -1; }
    fwrite(data, 1, n, f);
    fclose(f);
    return 0;
}

/* Find "key" in text, then read the three numbers after it. Returns 0 on hit. */
static int scan3(const char *text, const char *key,
                 double *mn, double *mx, double *mean)
{
    const char *p = strstr(text, key);
    if (!p) { return -1; }
    return sscanf(p + strlen(key), " min=%lf max=%lf mean=%lf", mn, mx, mean) == 3 ? 0 : -1;
}

/* Run `<tool> census scr <dir>` with stdout to outpath and stderr discarded,
 * WITHOUT a shell, so a '$' (or any metacharacter) in a path is passed through
 * verbatim. fork/exec is portable to glibc and macOS. Returns the child's exit
 * status, or -1 if it could not be run. */
static int run_census(const char *tool, const char *dir, const char *outpath)
{
    pid_t pid = fork();
    if (pid < 0) { return -1; }
    if (pid == 0) {
        int ofd = open(outpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int nfd = open("/dev/null", O_WRONLY);
        if (ofd < 0 || nfd < 0) { _exit(127); }
        if (dup2(ofd, 1) < 0 || dup2(nfd, 2) < 0) { _exit(127); }
        close(ofd); close(nfd);
        char *const cargv[] = {
            (char *)tool, "census", "scr", (char *)dir, NULL
        };
        execv(tool, cargv);
        _exit(127);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) { return -1; }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: test_scr_census <arcport-fmt> <scratch>\n"); return 2; }
    const char *tool = argv[1], *dir = argv[2];
    char p[1024];
    mkdir(dir, 0755);
    snprintf(p, sizeof p, "%s/data", dir); mkdir(p, 0755);

    /* (1) An unparseable .scr (shorter than the 64-byte prefix -> ETRUNC). It
     * is named to sort FIRST, so if failures contaminated the stats the min
     * size would be pinned at 0 by this file. */
    uint8_t bad[20];
    memset(bad, 0xFF, sizeof bad);
    if (write_file(dir, "a_bad.scr", bad, sizeof bad)) { return 1; }

    /* (2) A valid NE-entry script: 64-byte prefix (num_entries == max_entries ==
     * NE, all scratch fields 0) + NE zeroed 132-byte entries, no trailing. */
    uint8_t *good = calloc(1, VALID_SIZE);
    if (!good) { printf("oom\n"); return 1; }
    put_u32(good, 0x34, (uint32_t)NE);   /* num_entries */
    put_u32(good, 0x38, (uint32_t)NE);   /* max_entries */
    if (write_file(dir, "b_good.scr", good, VALID_SIZE)) { free(good); return 1; }
    free(good);

    /* Run the census, capturing stdout. Invoked without a shell so paths are
     * passed literally (CodeRabbit PR #28: a '$' in the build dir must not be
     * expanded). */
    char out[1024];
    snprintf(out, sizeof out, "%s/census.out", dir);
    EXPECT(run_census(tool, dir, out) == 0);

    FILE *f = fopen(out, "rb");
    if (!f) { printf("cannot read census output\n"); return 1; }
    char text[8192]; size_t got = fread(text, 1, sizeof text - 1, f); text[got] = '\0';
    fclose(f);

    /* Exactly one file parsed, one failed, counted on their own terms. */
    EXPECT(strstr(text, "parsed=1") != NULL);
    EXPECT(strstr(text, "parse_fail=1") != NULL);

    /* num_entries: the valid file alone -> min/max/mean all NE. The failed file
     * must NOT divide the total (which would give NE/2 = 18.0). */
    double mn = -1, mx = -1, mean = -1;
    EXPECT(scan3(text, "num_entries", &mn, &mx, &mean) == 0);
    EXPECT(mn == (double)NE && mx == (double)NE && mean == (double)NE);

    /* num_entries distribution (§14 check 3): the one parsed file contributes a
     * single value NE with count 1; the failed parse contributes nothing. */
    char expect_dist[128];
    snprintf(expect_dist, sizeof expect_dist,
             "num_entries distribution (value=count): %d=1", NE);
    EXPECT(strstr(text, expect_dist) != NULL);

    /* size: min/max/mean all VALID_SIZE. A failed first file must NOT leave the
     * minimum at 0 nor halve the mean. */
    mn = mx = mean = -1;
    EXPECT(scan3(text, "size bytes", &mn, &mx, &mean) == 0);
    EXPECT(mn == (double)VALID_SIZE && mx == (double)VALID_SIZE && mean == (double)VALID_SIZE);

    /* ---- Phase 2: check 10 candidate agreement (B-065a follow-up, §14 item 11) ----
     * A crafted 37-entry script re-derives the §14.2 clean-slot classes from
     * its own (opcode,slot,tag) tuples and must AGREE with the folded table
     * arc_vm_candidate_signature() everywhere except two engineered cells.
     * Unused slots carry tag 204 (> 23) like the real install's uninitialised
     * fill, so they classify NONE / NONE. All bytes invented (LEGAL §3). */
    snprintf(p, sizeof p, "%s/cand", dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/cand/data", dir); mkdir(p, 0755);

    enum { NE2 = 37 };
    uint8_t *scr2 = calloc(1, 64u + (unsigned)NE2 * 132u);
    if (!scr2) { printf("oom\n"); return 1; }
    put_u32(scr2, 0x34, (uint32_t)NE2);   /* num_entries  */
    put_u32(scr2, 0x38, (uint32_t)NE2);   /* max_entries  */

    const uint8_t g204[8] = {204, 204, 204, 204, 204, 204, 204, 204};
    uint8_t e[132], tg[8];
    int at = 0;
    /* One entry: 132 B = cond(i32) + cond tags(8) + cond values(32) +
     * then(i32+tags+values) + else(i32+tags+values) (SA-06 §3, scr.c). */
#define PUT_ENTRY(cond, ct, tt_, et_)                                        \
    do {                                                                     \
        memset(e, 0, sizeof e);                                              \
        put_u32(e, 0x00, (uint32_t)(cond));                                  \
        memcpy(e + 0x04, (ct), 8);                                           \
        put_u32(e, 0x2C, 0);                                                 \
        memcpy(e + 0x30, (tt_), 8);                                          \
        put_u32(e, 0x58, 0);                                                 \
        memcpy(e + 0x5C, (et_), 8);                                          \
        memcpy(scr2 + 64u + 132u * (unsigned)at++, e, sizeof e);             \
    } while (0)

    /* SCT 3 (table: slot0 V) x1: slot0 tag 3 -> agree. */
    memcpy(tg, g204, 8); tg[0] = 3;
    PUT_ENTRY(3, tg, g204, g204);
    /* SCT 4 (table: slots 0,1 V) x5: tags 3,3 -> agree. */
    memcpy(tg, g204, 8); tg[0] = 3; tg[1] = 3;
    for (int i = 0; i < 5; i++) { PUT_ENTRY(4, tg, g204, g204); }
    /* SCT 5 (table: slots 0,1 V) x20: slot1 tag 3 (agree); slot0 18x tag 3 +
     * 2x tag 21 -> 100 % <= 23 (clean) but only 90 % <= 6 -> disk F vs table
     * V: the engineered COND mismatch cell sct.5.0=F>V. */
    memcpy(tg, g204, 8); tg[1] = 3;
    for (int i = 0; i < 20; i++) { tg[0] = (i < 18) ? 3 : 21; PUT_ENTRY(5, tg, g204, g204); }
    /* SAT 3 (table: slot0 V) x1 via then-action: slot0 tag 3 -> agree.
     * cond True + all-204 slots: SCT 0 has no row, disk NONE -> agree. */
    memcpy(tg, g204, 8); tg[0] = 3;
    {
        memset(e, 0, sizeof e);
        put_u32(e, 0x00, 0);
        memcpy(e + 0x04, g204, 8);
        put_u32(e, 0x2C, 3);
        memcpy(e + 0x30, tg, 8);
        put_u32(e, 0x58, 0);
        memcpy(e + 0x5C, g204, 8);
        memcpy(scr2 + 64u + 132u * (unsigned)at++, e, sizeof e);
    }
    /* SAT 5 (table: slot2 F, slot3 V) x10 via then-action: slot2 8x tag 0 +
     * 2x tag 18 -> clean, 80 % <= 6 -> F agrees; slot3 9x tag 0 + 1x tag 204
     * -> only 90 % <= 23 -> not clean, disk NONE vs table V: the engineered
     * ACT mismatch cell sat.5.3=->V. */
    for (int i = 0; i < 10; i++) {
        memcpy(tg, g204, 8);
        tg[2] = (i < 8) ? 0 : 18;
        tg[3] = (i < 9) ? 0 : 204;
        memset(e, 0, sizeof e);
        put_u32(e, 0x00, 0);
        memcpy(e + 0x04, g204, 8);
        put_u32(e, 0x2C, 5);
        memcpy(e + 0x30, tg, 8);
        put_u32(e, 0x58, 0);
        memcpy(e + 0x5C, g204, 8);
        memcpy(scr2 + 64u + 132u * (unsigned)at++, e, sizeof e);
    }
    if (at != NE2) { printf("fixture entry count %d != %d\n", at, NE2); fails++; }
    snprintf(p, sizeof p, "%s/cand/data", dir);
    { char name[2048]; snprintf(name, sizeof name, "%s/a_cand.scr", p);
      FILE *f = fopen(name, "wb");
      if (!f) { printf("cannot write cand fixture\n"); return 1; }
      fwrite(scr2, 1, 64u + (unsigned)NE2 * 132u, f); fclose(f); }
    free(scr2);

    snprintf(p, sizeof p, "%s/cand", dir);
    snprintf(out, sizeof out, "%s/census2.out", dir);
    EXPECT(run_census(tool, p, out) == 0);
    f = fopen(out, "rb");
    if (!f) { printf("cannot read census2 output\n"); return 1; }
    got = fread(text, 1, sizeof text - 1, f); text[got] = '\0';
    fclose(f);

    /* §14.2 table row counts (47 SCT + 130 SAT, ctest vm) minus the rows the
     * fixture exercises (SCT 3/4/5 + SAT 3/5) = the unexercised remainder. */
    EXPECT(strstr(text, "census scr: check 10 candidate agreement: "
                        "cond_ops=4 cond_agree=3 cond_differ=1 "
                        "act_ops=3 act_agree=2 act_differ=1") != NULL);
    EXPECT(strstr(text, "census scr: check 10 slot cells: "
                        "cond_agree=31 cond_differ=1 act_agree=23 act_differ=1 "
                        "(VF=0 FV=1 Vnone=0 Fnone=0 noneV=1 noneF=0)") != NULL);
    EXPECT(strstr(text, "census scr: check 10 unexercised table rows: "
                        "cond=44 act=128") != NULL);
    EXPECT(strstr(text, "sct.5.0=F>V") != NULL);
    EXPECT(strstr(text, "sat.5.3=->V") != NULL);

    if (fails) { printf("test_scr_census: %d FAILED\n", fails); return 1; }
    printf("test_scr_census: OK\n");
    return 0;
}
