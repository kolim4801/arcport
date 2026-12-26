/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-fmt SCR-VFS census regression (B-065d followup): `census scrvfs`
 * must drive the store path exactly the way the engine will — build the
 * number index over the whole install, fetch EVERY indexed .scr/.dlg BY
 * NUMBER through arc_scr_store/arc_dlg_store and the shared decoded-asset
 * LRU (twice: pass 0 = decode/miss, pass 1 = residency/hit) — and report
 * aggregate counters ONLY: no paths, names, bytes or operand values may
 * appear in the output (LEGAL §3/§6, enforced by the '/'/'\' scan below).
 *
 * The install mixes the interesting index shapes (duplicate numbers, a
 * numberless basename, a truncated .scr that must LOAD_FAIL and never cache)
 * with hand-computable counters. All bytes are invented; no game data
 * (CLAUDE.md / LEGAL §3).
 * Usage: test_scrvfs_census <path-to-arcport-fmt> <scratch-dir> */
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

/* ---- invented .scr bytes (SA-06 §2/§3 shape: 64-byte prefix + 132-byte
 * entries; opcode values per scr.h §12: SCT_TRUE=0, SAT_DO_NOTHING=0,
 * SAT_DIALOG=4, SVT_NUMBER=3 — same fixture family as tests/test_scrvfs.c) */
static void put_u32(uint8_t *b, size_t *o, uint32_t v)
{
    b[(*o)++] = (uint8_t)v;         b[(*o)++] = (uint8_t)(v >> 8);
    b[(*o)++] = (uint8_t)(v >> 16); b[(*o)++] = (uint8_t)(v >> 24);
}

/* Header-only script (num_entries = 0): exactly the 64-byte prefix. */
static void scr_header_only(uint8_t *b)
{
    size_t o = 0;
    put_u32(b, &o, 0);              /* hdr_flags    */
    put_u32(b, &o, 0);              /* hdr_counters */
    o += 40;                        /* description  */
    put_u32(b, &o, 0);              /* flags        */
    put_u32(b, &o, 0);              /* num_entries  */
    put_u32(b, &o, 0);              /* max_entries  */
    put_u32(b, &o, 0);              /* ptr          */
}

/* One op44: i32 type + 8 u8 operand types + 8 i32 operand values. */
static void op44(uint8_t *b, size_t *o, int32_t type,
                 const uint8_t *ot, const int32_t *ov)
{
    put_u32(b, o, (uint32_t)type);
    for (int j = 0; j < 8; j++) { b[(*o)++] = ot ? ot[j] : 0; }
    for (int j = 0; j < 8; j++) { put_u32(b, o, ov ? (uint32_t)ov[j] : 0); }
}

/* Two entries: [0] True -> DoNothing, [1] True -> Dialog(4){7,10}. */
static void scr_two_entries(uint8_t *b)
{
    size_t o = 0;
    put_u32(b, &o, 0);              /* hdr_flags    */
    put_u32(b, &o, 0);              /* hdr_counters */
    o += 40;                        /* description  */
    put_u32(b, &o, 0);              /* flags        */
    put_u32(b, &o, 2);              /* num_entries  */
    put_u32(b, &o, 2);              /* max_entries  */
    put_u32(b, &o, 0);              /* ptr          */
    /* entry 0: True -> DoNothing */
    op44(b, &o, 0 /*SCT_TRUE*/, NULL, NULL);
    op44(b, &o, 0 /*SAT_DO_NOTHING*/, NULL, NULL);
    op44(b, &o, 0, NULL, NULL);
    /* entry 1: True -> Dialog(4) with SVT_NUMBER operands {7, 10} */
    uint8_t num_tag[8] = { 3 /*SVT_NUMBER*/, 0 };
    int32_t dlg_ops[8] = { 7, 10, 0 };
    op44(b, &o, 0 /*SCT_TRUE*/, NULL, NULL);
    op44(b, &o, 4 /*SAT_DIALOG*/, num_tag, dlg_ops);
    op44(b, &o, 0, NULL, NULL);
}

/* Invented dialogue lines (SA-07 shape; same family as tests/test_scrvfs.c). */
static const char DLG5[] =
    "{10}{Halt! The bridge is closed.}{}{0}{}{0}{}\n"
    "{20}{I mean no harm - let me pass.}{}{1}{}{40}{}\n"
    "{30}{Surely a toll covers me?}{1}{8}{}{50}{}\n"
    "{40}{Hmph. Be quick about it.}{}{0}{}{0}{}\n"
    "{50}{...very well. Cross, then.}{}{0}{}{0}{}\n";
static const char DLG1[] = "{1}{Hello.}{}{0}{}{5}{}\n";

static int write_file(const char *dir, const char *name, const void *p, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/data/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", name); fails++; return -1; }
    fwrite(p, 1, n, f);
    fclose(f);
    return 0;
}

/* Run `<tool> census scrvfs <dir>` without a shell (metacharacter-safe);
 * stdout to outpath, stderr discarded. Returns the child's exit status. */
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
            (char *)tool, "census", "scrvfs", (char *)dir, NULL
        };
        execv(tool, cargv);
        _exit(127);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) { return -1; }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Copy the first output line starting with `prefix` into out. 0 on hit. */
static int get_line(const char *text, const char *prefix, char *out, size_t cap)
{
    const char *p = strstr(text, prefix);
    if (!p) { return -1; }
    size_t i = 0;
    for (; p[i] && p[i] != '\n' && i + 1 < cap; i++) { out[i] = p[i]; }
    out[i] = '\0';
    return 0;
}

static char *read_all(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    b[n] = '\0';
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: test_scrvfs_census <arcport-fmt> <scratch>\n");
        return 2;
    }
    const char *tool = argv[1], *dir = argv[2];
    char out1[256], out2[256];
    mkdir(dir, 0755);
    char data[1024];
    snprintf(data, sizeof data, "%s/data", dir);
    mkdir(data, 0755);

    /* --- invented install --------------------------------------------------
     * scr: 1000 valid 2 entries; 1001 valid header-only; 999 claimed by TWO
     *      files (both header-only, so the dup winner is entry-count agnostic);
     *      500 truncated (< 64-byte prefix) -> LOAD_FAIL, never cached;
     *      one numberless basename.
     * dlg: 7 five entries; 42 one entry; 77 claimed by TWO one-entry files;
     *      one numberless basename.                                        */
    uint8_t scr[64 + 2 * 132];
    scr_two_entries(scr);            write_file(dir, "01000 - alpha.scr", scr, 64 + 2 * 132);
    scr_header_only(scr);            write_file(dir, "1001.scr", scr, 64);
                                      write_file(dir, "0999 - dup a.scr", scr, 64);
                                      write_file(dir, "999 - dup b.scr", scr, 64);
    write_file(dir, "0500 - corrupt.scr", scr, 30);   /* truncated prefix    */
    write_file(dir, "notes.scr", scr, 64);            /* numberless basename */
    write_file(dir, "0007 - guard.dlg", DLG5, sizeof DLG5 - 1);
    write_file(dir, "42.dlg", DLG1, sizeof DLG1 - 1);
    write_file(dir, "77 - a.dlg", DLG1, sizeof DLG1 - 1);
    write_file(dir, "0077 - b.dlg", DLG1, sizeof DLG1 - 1);
    write_file(dir, "readme.dlg", DLG1, sizeof DLG1 - 1);

    snprintf(out1, sizeof out1, "%s/out1.txt", dir);
    snprintf(out2, sizeof out2, "%s/out2.txt", dir);
    int rc = run_census(tool, dir, out1);
    EXPECT(rc == 0);
    rc = run_census(tool, dir, out2);
    EXPECT(rc == 0);
    if (rc != 0 && rc != 1) { printf("test_scrvfs_census: %d fails\n", fails); return 1; }

    char *t1 = read_all(out1), *t2 = read_all(out2);
    EXPECT(t1 != NULL); EXPECT(t2 != NULL);
    if (!t1 || !t2) { return 1; }

    /* Determinism: identical runs print byte-identical counters. */
    EXPECT(strcmp(t1, t2) == 0);

    /* LEGAL §3/§6: aggregate counters only — no path separators anywhere. */
    EXPECT(strchr(t1, '/') == NULL);
    EXPECT(strchr(t1, '\\') == NULL);

    char line[512];
    unsigned long long v[8];
    size_t z[8];
    long d[2];

    /* index shape: 4 distinct scr numbers (500,999,1000,1001), 999 dup, 1
     * numberless; 3 distinct dlg numbers (7,42,77), 77 dup, 1 numberless. */
    EXPECT(get_line(t1, "census scrvfs: index", line, sizeof line) == 0);
    EXPECT(sscanf(line,
        "census scrvfs: index scr numbers=%llu scr_duplicates=%llu scr_no_number=%llu "
        "dlg numbers=%llu dlg_duplicates=%llu dlg_no_number=%llu",
        &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6);
    EXPECT(v[0] == 4); EXPECT(v[1] == 1); EXPECT(v[2] == 1);
    EXPECT(v[3] == 3); EXPECT(v[4] == 1); EXPECT(v[5] == 1);

    /* fetch: two passes over the index; the truncated 500 fails both times. */
    EXPECT(get_line(t1, "census scrvfs: fetch", line, sizeof line) == 0);
    EXPECT(sscanf(line,
        "census scrvfs: fetch scr total=%llu ok=%llu enoent=%llu load_fails=%llu "
        "dlg total=%llu ok=%llu enoent=%llu load_fails=%llu",
        &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) == 8);
    EXPECT(v[0] == 2 * 4); EXPECT(v[1] == 2 * 3); EXPECT(v[2] == 0); EXPECT(v[3] == 2);
    EXPECT(v[4] == 2 * 3); EXPECT(v[5] == 2 * 3); EXPECT(v[6] == 0); EXPECT(v[7] == 0);

    /* shared LRU, per tag: pass 0 misses once per number (incl. the failed 500
     * decode), pass 1 hits from residency — except the corrupt 500, which
     * misses AGAIN because a load failure is never cached (misses = 4 + 1). */
    EXPECT(get_line(t1, "census scrvfs: lru scr", line, sizeof line) == 0);
    EXPECT(sscanf(line,
        "census scrvfs: lru scr hits=%llu misses=%llu inserts=%llu evicts=%llu "
        "rejects=%llu load_fails=%llu bytes=%zu peak_bytes=%zu resident=%zu",
        &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &z[0], &z[1], &z[2]) == 9);
    EXPECT(v[0] == 3); EXPECT(v[1] == 5); EXPECT(v[2] == 3);
    EXPECT(v[3] == 0); EXPECT(v[4] == 0); EXPECT(v[5] == 2);
    EXPECT(z[0] > 0); EXPECT(z[1] >= z[0]); EXPECT(z[2] == 3);

    EXPECT(get_line(t1, "census scrvfs: lru dlg", line, sizeof line) == 0);
    EXPECT(sscanf(line,
        "census scrvfs: lru dlg hits=%llu misses=%llu inserts=%llu evicts=%llu "
        "rejects=%llu load_fails=%llu bytes=%zu peak_bytes=%zu resident=%zu",
        &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &z[0], &z[1], &z[2]) == 9);
    EXPECT(v[0] == 3); EXPECT(v[1] == 3); EXPECT(v[2] == 3);
    EXPECT(v[3] == 0); EXPECT(v[4] == 0); EXPECT(v[5] == 0);
    EXPECT(z[0] > 0); EXPECT(z[1] >= z[0]); EXPECT(z[2] == 3);

    /* parsed tables (pass 0 only): scr entries {2,0,0}; dlg {5,1,1}. */
    EXPECT(get_line(t1, "census scrvfs: tables", line, sizeof line) == 0);
    EXPECT(sscanf(line,
        "census scrvfs: tables scr parsed=%llu entries_sum=%llu entries_min=%ld "
        "entries_max=%ld dlg parsed=%llu entries_sum=%llu entries_min=%zu entries_max=%zu",
        &v[0], &v[1], &d[0], &d[1], &v[2], &v[3], &z[0], &z[1]) == 8);
    EXPECT(v[0] == 3); EXPECT(v[1] == 2); EXPECT(d[0] == 0); EXPECT(d[1] == 2);
    EXPECT(v[2] == 3); EXPECT(v[3] == 5 + 1 + 1);
    EXPECT(z[0] == 1); EXPECT(z[1] == 5);

    /* Invalid install dir fails loudly (exit 1), never silently green. */
    rc = run_census(tool, "/nonexistent-arcanum-install", out2);
    EXPECT(rc == 1);

    free(t1); free(t2);
    if (fails) { printf("test_scrvfs_census: %d fails\n", fails); return 1; }
    printf("scrvfs census ok\n");
    return 0;
}
