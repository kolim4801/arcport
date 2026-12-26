/*
 * test_float_gate — synthetic tests for the B-120 float-gate tool.
 *
 * Builds scratch trees (no game data, no repo paths in assertions beyond the
 * tool under test) and asserts the B-120 contract:
 *   - float/double type tokens are flagged; comments, string and char
 *     literals never trigger;
 *   - float headers (<math.h> etc.) are flagged in #include lines;
 *   - floating literals (1.5, 1e5, 0x1p3, 1.5f) are flagged while integer,
 *     long, unsigned and pure-hex literals stay clean;
 *   - the allowlist suppresses named files only;
 *   --exclude suppresses whole files from scanning;
 *   - exit codes: 0 clean, 1 violations, 2 usage/IO;
 *   - output is deterministic (two runs byte-identical) and reports the
 *     scanned-files summary line.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures = 0;

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

static void mkdir_p(const char *p)
{
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", p);
    if (system(cmd) != 0) {
        printf("FAIL: mkdir %s\n", p);
        exit(1);
    }
}

static void put_file(const char *dir, const char *name, const char *text)
{
    char path[2048];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "w");
    if (!f) {
        printf("FAIL: cannot write %s\n", path);
        exit(1);
    }
    fputs(text, f);
    fclose(f);
}

static int run_tool(const char *bin, const char *root, const char *allow,
                    const char *exclude, char *out, size_t outcap, int quiet)
{
    char cmd[8192];
    char allowbuf[512];
    char exclbuf[512];
    (void)out; (void)outcap;
    allowbuf[0] = exclbuf[0] = '\0';
    if (allow)
        snprintf(allowbuf, sizeof(allowbuf), " --allowlist '%s'", allow);
    if (exclude)
        snprintf(exclbuf, sizeof(exclbuf), " --exclude '%s'", exclude);
    snprintf(cmd, sizeof(cmd), "'%s' '%s'%s%s > '%s' 2>&1",
             bin, root, allowbuf, exclbuf, out);
    if (!quiet)
        check(1, "run");
    return system(cmd);
}

static char *slurp(const char *path)
{
    static char buf[65536];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f)
        return NULL;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static void write_tree(const char *dir)
{
    mkdir_p(dir);
    /* clean module: mentions of float only inside comments and strings */
    put_file(dir, "clean.c",
        "/* float double <math.h> 1.5f in a comment */\n"
        "// double x = 0.5;\n"
        "static const char *doc = \"float 1.5\";\n"
        "static char q = '\"';\n"
        "static char f = 'f';\n"
        "int arc_sim_step(int ms) { return ms * 16; }\n"
        "int hex_ok(int v) { return v + 0xFEED + 0x7fL + 100u + 42l; }\n"
        "/* unterminated string resync:\n"
        "float must not trigger here\n"
        "*/\n"
        "long l = 100L;\n");
    /* dirty module: every class of finding */
    put_file(dir, "dirty.c",
        "float f_sim;\n"
        "double d_sim = 1.5;\n"
        "#include <math.h>\n"
        "long double ld_sim;\n"
        "int lit(void) { return (int)(1e5f + 0x1p3 + 2.5); }\n");
    /* nested dir */
    mkdir_p(dir);
    {
        char sub[2048];
        snprintf(sub, sizeof(sub), "%s/sub", dir);
        mkdir_p(sub);
        put_file(sub, "deep.c", "double deep_sim;\n");
    }
    /* non-C file must be ignored */
    put_file(dir, "notes.txt", "float everywhere\n");
}

int main(int argc, char **argv)
{
    char scratch[1024];
    char tree[1200];
    char tree2[1200];
    char out1[1200], out2[1200], allowpath[1200];
    const char *bin;
    int rc;
    char *txt;

    if (argc < 2) {
        printf("usage: test_float_gate <float-gate-binary> <scratch-dir>\n");
        return 2;
    }
    bin = argv[1];
    snprintf(scratch, sizeof(scratch), "%s",
             argc > 2 ? argv[2] : "float_gate_scratch");

    /* T1: usage errors -> rc 2 */
    {
        char cmd[2048];
        snprintf(cmd, sizeof(cmd), "'%s' > /dev/null 2>&1", bin);
        check(system(cmd) != 0, "T1a no-args fails (rc 2)");
        snprintf(cmd, sizeof(cmd), "'%s' /definitely/missing/root_%d "
                 "> /dev/null 2>&1", bin, (int)getpid());
        check(system(cmd) != 0, "T1b missing root fails");
    }

    /* T2: clean tree with only dirty file -> rc 1 and all findings present */
    snprintf(tree, sizeof(tree), "%s/tree", scratch);
    write_tree(tree);
    snprintf(out1, sizeof(out1), "%s/out1.txt", scratch);
    rc = run_tool(bin, tree, NULL, NULL, out1, sizeof(out1), 0);
    {
        int st = WEXITSTATUS(rc);
        check(st == 1, "T2 rc 1 on violations");
    }
    txt = slurp(out1);
    check(txt && strstr(txt, "dirty.c:1:1: float-type"), "T2 float-type line 1");
    check(txt && strstr(txt, "dirty.c:2:1: double-type"), "T2 double-type line 2");
    check(txt && strstr(txt, "dirty.c:2:16: float-literal"), "T2 decimal 1.5");
    check(txt && strstr(txt, "dirty.c:3:10: float-header"), "T2 float-header flagged");
    check(txt && strstr(txt, "dirty.c:4:6: double-type"), "T2 long double");
    check(txt && strstr(txt, "dirty.c:5:30: float-literal"), "T2 literal 1e5f");
    check(txt && strstr(txt, "dirty.c:5:37: float-literal"), "T2 hex float 0x1p3");
    check(txt && strstr(txt, "dirty.c:5:45: float-literal"), "T2 literal 2.5");
    check(txt && strstr(txt, "sub/deep.c:1:1: double-type"), "T2 nested dir");
    check(txt && !strstr(txt, "clean.c:"), "T2 clean.c has no findings");
    check(txt && !strstr(txt, "notes.txt"), "T2 non-C file ignored");
    check(txt && strstr(txt, "scanned 3 files"), "T2 summary counts 3 C files");
    check(txt && strstr(txt, "9 violations"), "T2 violation count");

    /* T3: determinism — identical tree scanned twice -> byte-identical */
    snprintf(tree2, sizeof(tree2), "%s/tree2", scratch);
    write_tree(tree2);
    snprintf(out2, sizeof(out2), "%s/out2.txt", scratch);
    rc = run_tool(bin, tree2, NULL, NULL, out2, sizeof(out2), 1);
    txt = slurp(out2);
    check(txt != NULL, "T3 second run produced output");
    {
        char *a = slurp(out1), *b = slurp(out2);
        check(a && b && strcmp(a, b) == 0, "T3 byte-identical reruns");
    }

    /* T4: allowlist suppresses exactly the named files -> rc 0 */
    snprintf(allowpath, sizeof(allowpath), "%s/allow.txt", scratch);
    {
        FILE *f = fopen(allowpath, "w");
        fprintf(f, "# comment line\n\n");
        fprintf(f, "dirty.c    measurement only (D-042)\n");
        fprintf(f, "sub/deep.c legacy\n");
        fclose(f);
    }
    snprintf(out1, sizeof(out1), "%s/out3.txt", scratch);
    rc = run_tool(bin, tree, allowpath, NULL, out1, sizeof(out1), 1);
    check(WEXITSTATUS(rc) == 0, "T4 rc 0 when all findings allowlisted");
    txt = slurp(out1);
    check(txt && strstr(txt, "9 allowlisted"), "T4 allowlisted count");
    check(txt && strstr(txt, "0 violations"), "T4 zero violations line");

    /* T5: --exclude skips a file entirely (not scanned, not counted) */
    snprintf(out1, sizeof(out1), "%s/out4.txt", scratch);
    rc = run_tool(bin, tree, NULL, "dirty.c", out1, sizeof(out1), 1);
    check(WEXITSTATUS(rc) == 1, "T5 excluded dirty.c, sub/deep.c remains");
    txt = slurp(out1);
    check(txt && !strstr(txt, "dirty.c:"), "T5 dirty.c not scanned");
    check(txt && strstr(txt, "scanned 2 files"), "T5 scanned count drops");
    check(txt && strstr(txt, "1 violations"), "T5 remaining violation");

    /* T6: clean-only tree -> rc 0 */
    {
        char clean_tree[1200];
        char pathsrc[1400], pathdst[1400];
        char cmd[8192];
        snprintf(clean_tree, sizeof(clean_tree), "%s/cleanonly", scratch);
        mkdir_p(clean_tree);
        snprintf(pathsrc, sizeof(pathsrc), "%s/clean.c", tree);
        snprintf(pathdst, sizeof(pathdst), "%s/clean.c", clean_tree);
        snprintf(cmd, sizeof(cmd), "cp '%s' '%s'", pathsrc, pathdst);
        if (system(cmd) != 0) { check(0, "T6 copy"); }
        snprintf(out1, sizeof(out1), "%s/out5.txt", scratch);
        rc = run_tool(bin, clean_tree, NULL, NULL, out1, sizeof(out1), 1);
        check(WEXITSTATUS(rc) == 0, "T6 clean tree rc 0");
        txt = slurp(out1);
        check(txt && strstr(txt, "0 findings, 0 allowlisted, 0 violations"),
              "T6 summary all zero");
    }

    if (failures == 0) {
        printf("float-gate tests: all passed\n");
        return 0;
    }
    printf("float-gate tests: %d failure(s)\n", failures);
    return 1;
}
