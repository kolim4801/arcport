/* SPDX-License-Identifier: GPL-3.0-or-later */
/* MES reader tests (SA-03 §9 acceptance fixtures + lookup/dup + fuzz).
 * All content is invented; no game text (CLAUDE.md / LEGAL §3). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "fmt/mes.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Compare an entry span against a C string. */
static int span_eq(const char *p, size_t n, const char *s)
{
    return n == strlen(s) && (n == 0 || memcmp(p, s, n) == 0);
}

static void t_mes_1(void)   /* two/three-token entries + noise */
{
    const char *src =
        "// a comment line - must be ignored\n"
        "{1}{Hello}\n"
        "   {2}{Greetings}\n"
        "{3}{fanfare_01}{The king approaches.}\n"
        "\n"
        "this line has no braces and must be ignored\n"
        "{4}{}\n";
    int err = -99;
    arc_mes *m = arc_mes_parse((const uint8_t *)src, strlen(src), &err);
    EXPECT(m != NULL);
    EXPECT(err == ARC_FMT_OK);
    EXPECT(arc_mes_count(m) == 4);

    const arc_mes_entry *e = arc_mes_lookup(m, 1);
    EXPECT(e && e->sound == NULL && span_eq(e->text, e->text_len, "Hello"));
    e = arc_mes_lookup(m, 2);
    EXPECT(e && e->sound == NULL && span_eq(e->text, e->text_len, "Greetings"));
    e = arc_mes_lookup(m, 3);
    EXPECT(e && e->sound && span_eq(e->sound, e->sound_len, "fanfare_01") &&
           span_eq(e->text, e->text_len, "The king approaches."));
    e = arc_mes_lookup(m, 4);
    EXPECT(e && e->sound == NULL && e->text_len == 0);  /* empty text still an entry */
    EXPECT(arc_mes_lookup(m, 999) == NULL);
    arc_mes_free(m);
}

static void t_mes_2(void)   /* non-integer first token is skipped */
{
    const char *src = "{note}{not an entry}\n{10}{kept}\n";
    arc_mes *m = arc_mes_parse((const uint8_t *)src, strlen(src), NULL);
    EXPECT(m && arc_mes_count(m) == 1);
    const arc_mes_entry *e = arc_mes_lookup(m, 10);
    EXPECT(e && span_eq(e->text, e->text_len, "kept"));
    arc_mes_free(m);
}

static void t_mes_3(void)   /* tuple value passes through unchanged */
{
    const char *src = "{700}{3 1 2}\n";
    arc_mes *m = arc_mes_parse((const uint8_t *)src, strlen(src), NULL);
    EXPECT(m && arc_mes_count(m) == 1);
    const arc_mes_entry *e = arc_mes_lookup(m, 700);
    EXPECT(e && span_eq(e->text, e->text_len, "3 1 2"));
    arc_mes_free(m);
}

static void t_mes_4(void)   /* lossless round-trip incl. non-ASCII bytes */
{
    /* Invented bytes: 0xE9 and 0x81 (unmappable in many code pages). */
    static const uint8_t src[] = {
        '{','5','}','{', 0xE9, 'a', 0x81, '}', '\n',
        '{','6','}','{','s','}','{','t','}', '\n'
    };
    arc_mes *m = arc_mes_parse(src, sizeof src, NULL);
    EXPECT(m && arc_mes_count(m) == 2);
    const arc_mes_entry *e = arc_mes_lookup(m, 5);
    EXPECT(e && e->text_len == 3 &&
           (uint8_t)e->text[0] == 0xE9 && (uint8_t)e->text[2] == 0x81);

    /* Re-serialize every entry, parse again, require byte-identical tokens. */
    char *out = NULL; size_t on = 0, ocap = 0;
    for (size_t i = 0; i < arc_mes_count(m); i++) {
        const arc_mes_entry *x = arc_mes_at(m, i);
        char line[256]; size_t k = 0;
        line[k++] = '{';
        k += (size_t)snprintf(line + k, sizeof line - k, "%d", x->index);
        line[k++] = '}';
        if (x->sound) { line[k++] = '{'; memcpy(line + k, x->sound, x->sound_len); k += x->sound_len; line[k++] = '}'; }
        line[k++] = '{'; memcpy(line + k, x->text, x->text_len); k += x->text_len; line[k++] = '}';
        line[k++] = '\n';
        if (on + k > ocap) { ocap = (on + k) * 2 + 64; out = realloc(out, ocap); }
        memcpy(out + on, line, k); on += k;
    }
    arc_mes *m2 = arc_mes_parse((const uint8_t *)out, on, NULL);
    EXPECT(m2 && arc_mes_count(m2) == arc_mes_count(m));
    for (size_t i = 0; i < arc_mes_count(m); i++) {
        const arc_mes_entry *a = arc_mes_at(m, i), *b = arc_mes_at(m2, i);
        EXPECT(a->index == b->index);
        EXPECT(a->text_len == b->text_len && memcmp(a->text, b->text, a->text_len) == 0);
        EXPECT((a->sound == NULL) == (b->sound == NULL));
        if (a->sound && b->sound) {
            EXPECT(a->sound_len == b->sound_len && memcmp(a->sound, b->sound, a->sound_len) == 0);
        }
    }
    free(out);
    arc_mes_free(m2);
    arc_mes_free(m);
}

static void t_dup_first_wins(void)   /* duplicate index -> first file order (M2) */
{
    const char *src = "{42}{first}\n{42}{second}\n{7}{x}\n";
    arc_mes *m = arc_mes_parse((const uint8_t *)src, strlen(src), NULL);
    EXPECT(m && arc_mes_count(m) == 3);       /* all kept */
    const arc_mes_entry *e = arc_mes_lookup(m, 42);
    EXPECT(e && span_eq(e->text, e->text_len, "first"));
    arc_mes_free(m);
}

static void fuzz(void)
{
    uint32_t seed = 0x5a03u;
    uint8_t b[256];
    for (int it = 0; it < 20000; it++) {
        size_t n = seed % sizeof b;
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            uint8_t c = (uint8_t)(seed >> 16);
            /* Bias toward structural bytes so the parser exercises real paths. */
            if (c < 60) { c = "{}0123456789\n "[c % 14]; }
            b[i] = c;
        }
        seed = seed * 1103515245u + 12345u;
        arc_mes *m = arc_mes_parse(b, n, NULL);
        if (m) {
            for (size_t i = 0; i < arc_mes_count(m); i++) {
                const arc_mes_entry *e = arc_mes_at(m, i);
                (void)arc_mes_lookup(m, e->index);
            }
            arc_mes_free(m);
        }
    }
}

static void t_mes_probe_cb(size_t len, void *user)
{
    size_t *max = user;
    if (len > *max) *max = len;
}

static void t_mes_probe(void)
{
    /* Test duplicates, multiline entry, unbalanced braces, and long lines */
    char longline[2500];
    memset(longline, 'a', sizeof longline - 1);
    longline[sizeof longline - 1] = '\0';

    char src[4096];
    snprintf(src, sizeof src,
             "{1}{first}\n"
             "{1}{dup}\n"
             "{2}{multiline\nentry}\n"
             "{3}{unclosed brace\n"
             "{4}{%s}\n",
             longline);

    arc_mes_probe_info info;
    size_t max_len = 0;
    int rc = arc_mes_probe((const uint8_t *)src, strlen(src), t_mes_probe_cb, &max_len, &info);
    EXPECT(rc == ARC_FMT_OK);
    EXPECT(info.total_lines >= 5);
    EXPECT(info.lines_over_1024 >= 1);
    EXPECT(info.lines_over_2048 >= 1);
    EXPECT(max_len >= 2500);
    EXPECT(info.has_duplicates == 1);
    EXPECT(info.duplicate_indices_count == 1);
    EXPECT(info.duplicate_keys_count == 1);
    EXPECT(info.entries_spanning_newlines == 1);
    EXPECT(info.multiline_tokens == 1);
    EXPECT(info.has_unbalanced_braces == 1);
    EXPECT(info.unbalanced_braces >= 1);
    EXPECT(info.lines_unbalanced_braces >= 1);
}

int main(void)
{
    t_mes_1();
    t_mes_2();
    t_mes_3();
    t_mes_4();
    t_dup_first_wins();
    t_mes_probe();
    fuzz();
    if (fails) { printf("test_fmt_mes: %d FAILED\n", fails); return 1; }
    printf("test_fmt_mes: OK\n");
    return 0;
}
