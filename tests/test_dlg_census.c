/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-fmt DLG census regression (SA-07 §16 aggregate checks). Over one
 * valid .dlg plus one truncated .dlg it must emit AGGREGATE COUNTERS ONLY and
 * base its per-entry tallies on the parsed file alone (the truncated file still
 * contributes its high-byte count — §16/9 scans the raw bytes before parsing).
 * All bytes are invented; no game data (CLAUDE.md / LEGAL §3).
 * Usage: test_dlg_census <path-to-arcport-fmt> <scratch-dir> */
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

static int write_file(const char *dir, const char *name, const void *data, size_t n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/data/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); fails++; return -1; }
    fwrite(data, 1, n, f);
    fclose(f);
    return 0;
}

/* Run `<tool> census dlg <dir>`, stdout to outpath, stderr discarded, no shell. */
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
        char *const cargv[] = { (char *)tool, "census", "dlg", (char *)dir, NULL };
        execv(tool, cargv);
        _exit(127);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) { return -1; }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: test_dlg_census <arcport-fmt> <scratch>\n"); return 2; }
    const char *tool = argv[1], *dir = argv[2];
    char p[1024];
    mkdir(dir, 0755);
    snprintf(p, sizeof p, "%s/data", dir); mkdir(p, 0755);

    /* Valid dialogue (named to sort first). Entries deliberately out of order:
     *  10 NPC (iq 0, gender empty)
     *  20 PC (iq 5, response 10 -> resolves in-file), one high byte 0xE9 in str
     *  30 PC (iq 8, gender gate 1, conditions + actions, response 99 -> dangling)
     *  40 PC (iq 3, response 0 -> ends), 8- and 9-field line (2 extras) */
    char g[512]; size_t gn = 0;
    gn += (size_t)snprintf(g + gn, sizeof g - gn, "{40}{wide}{}{3}{}{0}{}{v=1}{v2}\n");
    gn += (size_t)snprintf(g + gn, sizeof g - gn, "{10}{npc line}{}{0}{}{0}{}\n");
    gn += (size_t)snprintf(g + gn, sizeof g - gn, "{20}{h\xe9i}{}{5}{}{10}{}\n");  /* one high byte */
    gn += (size_t)snprintf(g + gn, sizeof g - gn, "{30}{q}{1}{8}{<c>}{99}{<a>}\n");
    EXPECT(write_file(dir, "a_good.dlg", g, gn) == 0);

    /* Truncated dialogue: an unterminated brace -> ARC_DLG_ESYNTAX -> parse_fail.
     * ASCII only, so it adds nothing to the high-byte count. */
    const char *bad = "{1}{x\n";
    EXPECT(write_file(dir, "b_bad.dlg", bad, strlen(bad)) == 0);

    char out[1024];
    snprintf(out, sizeof out, "%s/census.out", dir);
    EXPECT(run_census(tool, dir, out) == 0);

    FILE *f = fopen(out, "rb");
    if (!f) { printf("cannot read census output\n"); return 1; }
    char text[8192]; size_t got = fread(text, 1, sizeof text - 1, f); text[got] = '\0';
    fclose(f);

    EXPECT(strstr(text, "files=2 parse_fail=1 entries=4") != NULL);
    /* §16/3 NPC-vs-PC split. */
    EXPECT(strstr(text, "npc_lines=1 pc_options=3") != NULL);
    EXPECT(strstr(text, "pc_option_iq (value=count): 3=1 5=1 8=1") != NULL);
    /* §16/2 field-count: three 7-field lines, one line with 2 extras. */
    EXPECT(strstr(text, "field_count lines_7=3 lines_with_extra=1 max_extra_fields=2") != NULL);
    /* §16/4 structural response evidence (grouping RULE stays B-069). */
    EXPECT(strstr(text, "response end=1 jump=2 resolved_in_file=1 dangling=1") != NULL);
    /* §16/5 gate presence (counts only). */
    EXPECT(strstr(text, "with_conditions=1 with_actions=1") != NULL);
    /* §16/6 gender column: one NPC line with an empty gender; PC gate values. */
    EXPECT(strstr(text, "npc_gender_empty=1 npc_gender_text=0") != NULL);
    EXPECT(strstr(text, "pc_option_gender (value=count): 0=2 1=1") != NULL);
    /* §16/9 encoding: exactly one high byte, one distinct high-byte value. */
    EXPECT(strstr(text, "high_bytes=1 distinct_high_bytes=1") != NULL);

    /* --- Case 2 (separate install dir so the aggregates above stay isolated):
     *     §16/2 raw field-count surfacing of short records + §16/3 negative-iq
     *     classification. Mixed 5-, 7-, 8-, 9-field lines plus a negative iq. --- */
    char dir2[512]; snprintf(dir2, sizeof dir2, "%s/case2", dir); mkdir(dir2, 0755);
    snprintf(p, sizeof p, "%s/data", dir2); mkdir(p, 0755);
    char h[512]; size_t hn = 0;
    hn += (size_t)snprintf(h + hn, sizeof h - hn, "{10}{npc}{}{0}{}{0}{}\n");      /* 7, NPC   */
    hn += (size_t)snprintf(h + hn, sizeof h - hn, "{20}{pc}{}{5}{}{0}{}\n");       /* 7, PC 5  */
    hn += (size_t)snprintf(h + hn, sizeof h - hn, "{30}{odd}{}{-1}{}{0}{}\n");     /* 7, iq<0  */
    hn += (size_t)snprintf(h + hn, sizeof h - hn, "{40}{wide}{}{2}{}{0}{}{x}\n");  /* 8, PC 2  */
    hn += (size_t)snprintf(h + hn, sizeof h - hn, "{50}{wi}{}{2}{}{0}{}{x}{y}\n"); /* 9, PC 2  */
    hn += (size_t)snprintf(h + hn, sizeof h - hn, "{60}{sh}{}{0}{}\n");            /* 5, short */
    EXPECT(write_file(dir2, "c.dlg", h, hn) == 0);

    char out2[640]; snprintf(out2, sizeof out2, "%s/census.out", dir2);
    EXPECT(run_census(tool, dir2, out2) == 0);
    FILE *f2 = fopen(out2, "rb");
    if (!f2) { printf("cannot read case2 census output\n"); return 1; }
    char t2[8192]; size_t g2 = fread(t2, 1, sizeof t2 - 1, f2); t2[g2] = '\0';
    fclose(f2);

    /* The 5-field line is SKIPPED by the reader, so only five entries parse. */
    EXPECT(strstr(t2, "files=1 parse_fail=0 entries=5") != NULL);
    /* §16/2: the raw histogram surfaces the short (5-field) record the reader
     * dropped, alongside the accepted 7/8/9-field lines. */
    EXPECT(strstr(t2, "candidate_lines=6") != NULL);
    EXPECT(strstr(t2, "brace_tokens_per_candidate_line (value=count): 5=1 7=3 8=1 9=1") != NULL);
    EXPECT(strstr(t2, "field_count lines_7=3 lines_with_extra=2 max_extra_fields=2") != NULL);
    /* §16/3: iq<0 is counted separately, NOT as a PC option and NOT in the
     * positive-iq histogram (which lists only 2 and 5). */
    EXPECT(strstr(t2, "npc_lines=1 pc_options=3 neg_iq_lines=1") != NULL);
    EXPECT(strstr(t2, "pc_option_iq (value=count): 2=2 5=1") != NULL);

    if (fails) { printf("test_dlg_census: %d FAILED\n", fails); return 1; }
    printf("test_dlg_census: OK\n");
    return 0;
}
