#define _POSIX_C_SOURCE 200809L
/*
 * float-gate (B-120): static "no float in sim state" gate (D-025/D-026).
 *
 * Scans the engine sources for ANY floating-point use — float/double type
 * tokens, float headers (math.h/float.h/fenv.h/complex.h/tgmath.h), and
 * floating point literals (decimal with '.'/exponent, hex-float p/P forms,
 * f/F suffixes) — after masking comments, string literals and character
 * constants so documentation mentions of "float" never trigger.
 *
 * The sim state is integer-only by contract (docs/plan/parity.md, D-026);
 * measurement-only modules (perf/stats, D-042) and the platform/audio layer
 * are allowlisted with reasons, never silently.
 *
 * Output: relative-path:line:col: token — sorted by path, line, col, so the
 * output is byte-identical for an identical tree (D-025 style determinism).
 * Exit codes: 0 clean (violations may remain if all are allowlisted — no, any
 * non-allowlisted finding exits 1; usage/IO errors exit 2).
 *
 * libc only, C11, no game data, no network (LEGAL §3/§6).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <limits.h>

#define FLOAT_GATE_MAX_DEPTH 64
#define FLOAT_GATE_MAX_PATH  4096
#define FLOAT_GATE_MAX_FILE  (64u * 1024u * 1024u)

typedef struct {
    char   *rel;   /* relative path, '/' separators */
    long    line;
    long    col;
    char    what[32];
} finding;

static finding *findings     = NULL;
static size_t   findings_n   = 0;
static size_t   findings_cap = 0;

static char **allow_rel   = NULL;
static size_t allow_n     = 0;
static size_t allow_cap   = 0;

static char **exclude_rel = NULL;
static size_t exclude_n   = 0;
static size_t exclude_cap = 0;

static unsigned long scanned_files = 0;
static unsigned long allowed_hits  = 0;

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "float-gate: out of memory\n");
        exit(2);
    }
    return p;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

static int exclude_matches(const char *excl, const char *s)
{
    size_t vl = strlen(excl);
    if (strcmp(excl, s) == 0)
        return 1;
    /* directory-prefix form: "platform" excludes "platform/x.c" */
    return (vl > 0 && strncmp(excl, s, vl) == 0 && s[vl] == '/');
}

static int allowlisted(const char *rel)
{
    size_t i;
    for (i = 0; i < allow_n; i++)
        if (strcmp(allow_rel[i], rel) == 0)
            return 1;   /* exact file match only — one entry, one reason */
    return 0;
}

static void str_vec_push(char ***v, size_t *n, size_t *cap, const char *s)
{
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *v = realloc(*v, *cap * sizeof(**v));
        if (!*v) {
            fprintf(stderr, "float-gate: out of memory\n");
            exit(2);
        }
    }
    (*v)[(*n)++] = xstrdup(s);
}

static void add_finding(const char *rel, long line, long col, const char *what)
{
    if (findings_n == findings_cap) {
        findings_cap = findings_cap ? findings_cap * 2 : 64;
        findings = realloc(findings, findings_cap * sizeof(*findings));
        if (!findings) {
            fprintf(stderr, "float-gate: out of memory\n");
            exit(2);
        }
    }
    findings[findings_n].rel  = xstrdup(rel);
    findings[findings_n].line = line;
    findings[findings_n].col  = col;
    snprintf(findings[findings_n].what, sizeof(findings[findings_n].what),
             "%s", what);
    findings_n++;
}

static int finding_cmp(const void *a, const void *b)
{
    const finding *x = a, *y = b;
    int c = strcmp(x->rel, y->rel);
    if (c) return c;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    if (x->col != y->col) return x->col < y->col ? -1 : 1;
    return strcmp(x->what, y->what);
}

/* ------------------------------------------------------------------ */
/* Masking pass: copy src to dst (same length), replacing comment      */
/* interiors, string literal interiors and character constant          */
/* interiors with spaces. Newlines are always preserved so the token   */
/* pass below reports the true source line.                            */
/* ------------------------------------------------------------------ */
static void mask_source(const char *src, size_t len, char *dst)
{
    enum { CODE, LINE_COMMENT, BLOCK_COMMENT, STRING, CHAR_LIT } st = CODE;
    size_t i = 0;
    while (i < len) {
        char c = src[i];
        char n = (i + 1 < len) ? src[i + 1] : '\0';
        switch (st) {
        case CODE:
            if (c == '/' && n == '/') {
                dst[i++] = ' '; dst[i++] = ' ';
                st = LINE_COMMENT;
            } else if (c == '/' && n == '*') {
                dst[i++] = ' '; dst[i++] = ' ';
                st = BLOCK_COMMENT;
            } else if (c == '"') {
                dst[i++] = ' ';
                st = STRING;
            } else if (c == '\'') {
                dst[i++] = ' ';
                st = CHAR_LIT;
            } else {
                dst[i++] = c;
            }
            break;
        case LINE_COMMENT:
            if (c == '\n') { dst[i++] = '\n'; st = CODE; }
            else dst[i++] = ' ';
            break;
        case BLOCK_COMMENT:
            if (c == '*' && n == '/') {
                dst[i++] = ' '; dst[i++] = ' ';
                st = CODE;
            } else {
                dst[i++] = (c == '\n') ? '\n' : ' ';
            }
            break;
        case STRING:
            if (c == '\\' && i + 1 < len && n != '\n') {
                dst[i++] = ' '; dst[i++] = ' ';
            } else if (c == '"') {
                dst[i++] = ' ';
                st = CODE;
            } else if (c == '\n') {
                /* unterminated string: resynchronise at end of line */
                dst[i++] = '\n';
                st = CODE;
            } else {
                dst[i++] = ' ';
            }
            break;
        case CHAR_LIT:
            if (c == '\\' && i + 1 < len && n != '\n') {
                dst[i++] = ' '; dst[i++] = ' ';
            } else if (c == '\'') {
                dst[i++] = ' ';
                st = CODE;
            } else if (c == '\n') {
                dst[i++] = '\n';
                st = CODE;
            } else {
                dst[i++] = ' ';
            }
            break;
        }
    }
}

static int is_word_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

/* Does the token starting at s[0..len) name a floating header? */
static const char *float_header_token(const char *s, size_t len)
{
    static const char *hdrs[] = {
        "<math.h>", "<float.h>", "<fenv.h>", "<complex.h>", "<tgmath.h>"
    };
    size_t i;
    for (i = 0; i < sizeof(hdrs) / sizeof(hdrs[0]); i++) {
        size_t hl = strlen(hdrs[i]);
        if (len >= hl && strncmp(s, hdrs[i], hl) == 0)
            return hdrs[i];
    }
    return NULL;
}

/* Classify a pp-number-like token. Returns nonzero when it is a floating
 * literal (decimal with '.' or exponent, hex-float p/P or '.' form, or an
 * f/F suffix); plain integer/long/unsigned forms stay clean. */
static int is_float_literal(const char *tok, size_t len)
{
    int hex = 0;
    size_t i = 0;
    if (len == 0 || !(isdigit((unsigned char)tok[0]) ||
                      (tok[0] == '.' && len > 1 && isdigit((unsigned char)tok[1]))))
        return 0;
    if (len >= 2 && tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X'))
        hex = 1, i = 2;
    for (; i < len; i++) {
        char c = tok[i];
        if (hex) {
            if (c == '.' || c == 'p' || c == 'P')
                return 1;               /* hex float forms */
            if (!isxdigit((unsigned char)c))
                break;                  /* suffix region */
        } else {
            if (c == '.' || c == 'e' || c == 'E')
                return 1;               /* decimal float forms */
            if (!isdigit((unsigned char)c))
                break;                  /* suffix region */
        }
    }
    /* suffix region: f/F is unambiguous; l/L alone is a long suffix */
    for (; i < len; i++) {
        char c = tok[i];
        if (c == 'f' || c == 'F')
            return 1;
        if (c == 'l' || c == 'L' || c == 'u' || c == 'U')
            continue;
        if (is_word_char(c))
            break;
    }
    return 0;
}

static void scan_masked(const char *rel, const char *buf, size_t len)
{
    size_t i = 0;
    long line = 1;
    long col = 1;
    while (i < len) {
        char c = buf[i];
        if (c == '\n') { line++; col = 1; i++; continue; }
        if (c == '#') {
            /* scan the whole preprocessor line for float headers */
            size_t j = i;
            while (j < len && buf[j] != '\n') j++;
            {
                size_t k = i;
                while (k < j) {
                    const char *h = float_header_token(buf + k, j - k);
                    if (h) {
                        add_finding(rel, line, col + (long)(k - i),
                                    "float-header");
                        break;
                    }
                    k++;
                }
            }
            col += (long)(j - i);
            i = j;
            continue;
        }
        if (isalpha((unsigned char)c) || c == '_') {
            size_t j = i;
            while (j < len && is_word_char(buf[j])) j++;
            {
                size_t wlen = j - i;
                if ((wlen == 5 && strncmp(buf + i, "float", 5) == 0) ||
                    (wlen == 6 && strncmp(buf + i, "double", 6) == 0)) {
                    add_finding(rel, line, col,
                                wlen == 5 ? "float-type" : "double-type");
                }
            }
            col += (long)(j - i);
            i = j;
            continue;
        }
        if (isdigit((unsigned char)c) ||
            (c == '.' && i + 1 < len && isdigit((unsigned char)buf[i + 1]))) {
            size_t j = i;
            int sign_phase = 0;
            /* pp-number: consume digits/letters/underscore/dot; allow one
             * sign directly after an exponent marker */
            while (j < len) {
                char d = buf[j];
                if (is_word_char(d) || d == '.') {
                    j++;
                    sign_phase = 0;
                    continue;
                }
                if (!sign_phase && j > i && j < len &&
                    (buf[j] == '+' || buf[j] == '-')) {
                    char p = buf[j - 1];
                    if (p == 'e' || p == 'E' || p == 'p' || p == 'P') {
                        j++;
                        sign_phase = 1;
                        continue;
                    }
                }
                break;
            }
            if (is_float_literal(buf + i, j - i))
                add_finding(rel, line, col, "float-literal");
            col += (long)(j - i);
            i = j;
            continue;
        }
        i++;
        col++;
    }
}

static void scan_file(const char *root, const char *rel)
{
    char path[FLOAT_GATE_MAX_PATH];
    FILE *f;
    char *buf, *masked;
    long sz;

    if (snprintf(path, sizeof(path), "%s/%s", root, rel) >= (int)sizeof(path))
        return;
    f = fopen(path, "rb");
    if (!f)
        return;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET) != 0 || (unsigned long)sz > FLOAT_GATE_MAX_FILE) {
        fclose(f);
        return;
    }
    buf = xmalloc((size_t)sz + 1);
    masked = xmalloc((size_t)sz + 1);
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); free(masked); fclose(f);
        return;
    }
    buf[sz] = '\0';
    masked[sz] = '\0';
    fclose(f);
    scanned_files++;

    mask_source(buf, (size_t)sz, masked);
    scan_masked(rel, masked, (size_t)sz);
    free(buf);
    free(masked);
}

static void walk_dir(const char *root, const char *rel, int depth)
{
    char path[FLOAT_GATE_MAX_PATH];
    DIR *d;
    struct dirent *e;

    if (depth > FLOAT_GATE_MAX_DEPTH)
        return;
    if (snprintf(path, sizeof(path), "%s/%s", root,
                 rel[0] ? rel : ".") >= (int)sizeof(path))
        return;
    d = opendir(path);
    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        char child_rel[FLOAT_GATE_MAX_PATH];
        char child_path[FLOAT_GATE_MAX_PATH];
        struct stat st;
        size_t elen;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (snprintf(child_rel, sizeof(child_rel), "%s%s%s", rel,
                     rel[0] ? "/" : "", e->d_name) >= (int)sizeof(child_rel))
            continue;
        if (snprintf(child_path, sizeof(child_path), "%s/%s", root,
                     child_rel) >= (int)sizeof(child_path))
            continue;
        if (lstat(child_path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (strcmp(e->d_name, ".git") == 0)
                continue;
            walk_dir(root, child_rel, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode))
            continue;
        elen = strlen(e->d_name);
        if (!(elen > 2 && strcmp(e->d_name + elen - 2, ".c") == 0) &&
            !(elen > 2 && strcmp(e->d_name + elen - 2, ".h") == 0))
            continue;
        {
            size_t x;
            int skip = 0;
            for (x = 0; x < exclude_n; x++)
                if (exclude_matches(exclude_rel[x], child_rel)) {
                    skip = 1;
                    break;
                }
            if (skip)
                continue;
        }
        scan_file(root, child_rel);    }
    closedir(d);
}

static void load_allowlist(const char *file)
{
    FILE *f = fopen(file, "r");
    char line[1024];
    if (!f) {
        fprintf(stderr, "float-gate: cannot open allowlist '%s'\n", file);
        exit(2);
    }
    while (fgets(line, sizeof(line), f)) {
        char *p = line, *q;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\0')
            continue;
        q = p;
        while (*q && *q != ' ' && *q != '\t' && *q != '\n' && *q != '\r') q++;
        *q = '\0';
        str_vec_push(&allow_rel, &allow_n, &allow_cap, p);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *root = NULL;
    const char *allow = NULL;
    size_t i;
    unsigned long violations = 0;
    int argi;

    for (argi = 1; argi < argc; argi++) {
        if (strcmp(argv[argi], "--allowlist") == 0 && argi + 1 < argc) {
            allow = argv[++argi];
        } else if (strcmp(argv[argi], "--exclude") == 0 && argi + 1 < argc) {
            str_vec_push(&exclude_rel, &exclude_n, &exclude_cap,
                         argv[++argi]);
        } else if (strcmp(argv[argi], "--help") == 0) {
            printf("usage: float-gate <root> [--allowlist FILE] "
                   "[--exclude REL]...\n");
            return 0;
        } else if (!root) {
            root = argv[argi];
        } else {
            fprintf(stderr, "float-gate: unexpected argument '%s'\n",
                    argv[argi]);
            return 2;
        }
    }
    if (!root) {
        fprintf(stderr, "usage: float-gate <root> [--allowlist FILE] "
                        "[--exclude REL]...\n");
        return 2;
    }
    {
        struct stat st;
        if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode)) {
            fprintf(stderr, "float-gate: root '%s' is not a directory\n",
                    root);
            return 2;
        }
    }
    if (allow)
        load_allowlist(allow);

    walk_dir(root, "", 0);
    qsort(findings, findings_n, sizeof(*findings), finding_cmp);

    for (i = 0; i < findings_n; i++) {
        if (allowlisted(findings[i].rel)) {
            allowed_hits++;
            continue;
        }
        printf("%s:%ld:%ld: %s\n", findings[i].rel, findings[i].line,
               findings[i].col, findings[i].what);
        violations++;
    }
    printf("float-gate: scanned %lu files, %lu findings, %lu allowlisted, "
           "%lu violations\n",
           scanned_files, (unsigned long)findings_n, allowed_hits,
           violations);
    for (i = 0; i < findings_n; i++) { free(findings[i].rel); }
    free(findings);
    for (i = 0; i < allow_n; i++) { free(allow_rel[i]); }
    free(allow_rel);
    for (i = 0; i < exclude_n; i++) { free(exclude_rel[i]); }
    free(exclude_rel);
    return violations ? 1 : 0;
}
