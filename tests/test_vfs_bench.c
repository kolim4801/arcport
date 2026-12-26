/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic index benchmark (B-050 / D-048).
 *
 * Builds a 23-layer VFS index from generated names at the real-install shape
 * measured on the Mac (101657 unique files / 160202 entries) and asserts:
 *   - the compact index footprint stays within the VIM1S budget (<= 7.5 MiB);
 *   - every resolved lookup matches a naive reference (the later-wins winner is
 *     the highest layer that declares the path), and absent paths miss;
 *   - the unique and total entry counts are exact.
 * Uses the public API over generated DAT archives, so it exercises the real
 * build path (dat parse -> copy into the compact index -> dat_detach_index).
 * No game data: all names and bytes are generated here. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE  /* mkdtemp under -std=c11 (glibc) */
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h> /* mkdtemp on macOS lives here */

#include "vfs/vfs.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define L       23       /* layers                    */
#define UNIQ    101657   /* unique resolved paths      */
#define TOTAL   160202   /* entries, shadowed included */
#define BUDGET  (15u * 1024u * 1024u / 2u)

/* Deterministic generated path for a unique id — realistic Arcanum-ish shape
 * (sub-dirs, backslashes, lower case, >=45 bytes), already normalised. */
static const char *DIRS[] = {
    "art\\tile", "art\\monsters", "art\\scenery", "art\\walls", "art\\facade",
    "art\\item", "art\\interface", "sound", "speech", "data\\proto",
    "art\\critter", "art\\portrait", "art\\light", "art\\roof", "maps\\world"
};
static const char *EXTS[] = { ".art", ".mp3", ".wav", ".pro", ".txt", ".bmp" };

static void mkname(char *dst, size_t cap, int id)
{
    snprintf(dst, cap, "%s\\regional_assets\\%03d\\%06d_obj%08x%s",
             DIRS[(unsigned)id % 15], id % 257, id, (unsigned)(id * 2654435761u),
             EXTS[(unsigned)id % 6]);
}

typedef struct { size_t count; char previous[128]; } listing;
static int check_listing(const char *path, void *user)
{
    listing *ls = user;
    const char *base = strrchr(path, '\\');
    int id = -1;
    EXPECT(base && sscanf(base + 1, "%d", &id) == 1);
    if (id >= 0 && id < UNIQ) {
        char expected[128]; mkname(expected, sizeof expected, id);
        EXPECT(strcmp(path, expected) == 0);
    } else { EXPECT(0); }
    EXPECT(!ls->count || strcmp(ls->previous, path) < 0);
    snprintf(ls->previous, sizeof ls->previous, "%s", path);
    ls->count++;
    return 0;
}

/* --- tiny stored-entry DAT writer (baseOffset 0; mirrors the spec §1 layout).
 * Each entry stores a single byte = its layer index, so the resolved winner's
 * content is predictable (= the highest layer that declares the path). --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static int bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) {
        size_t nc = (x->n + n) * 2 + 64;
        uint8_t *q = realloc(x->b, nc);
        if (!q) { return 0; }
        x->b = q; x->cap = nc;
    }
    memcpy(x->b + x->n, p, n); x->n += n; return 1;
}
static int bu32(buf *x, uint32_t v)
{
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    return bput(x, t, 4);
}

/* Write one archive: ids[] at the given layer, each entry's data = (uint8_t)layer. */
static int write_archive(const char *path, const int *ids, size_t n, int layer)
{
    buf data = {0}, tbl = {0};
    int ok = bu32(&tbl, (uint32_t)n);
    uint8_t lb = (uint8_t)layer;
    for (size_t i = 0; i < n; i++) {
        char name[128];
        mkname(name, sizeof name, ids[i]);
        uint32_t nl = (uint32_t)strlen(name) + 1;
        int32_t off = (int32_t)data.n;
        ok &= bput(&data, &lb, 1);
        ok &= bu32(&tbl, nl);
        ok &= bput(&tbl, name, nl);
        ok &= bu32(&tbl, 0);    /* reserved */
        ok &= bu32(&tbl, 1u);   /* flags = stored */
        ok &= bu32(&tbl, 1u);   /* size_unpacked */
        ok &= bu32(&tbl, 1u);   /* size_packed   */
        ok &= bu32(&tbl, (uint32_t)off);
    }
    uint32_t V = (uint32_t)tbl.n + 28;
    uint32_t S = (uint32_t)data.n + 4;
    buf out = {0};
    ok &= bput(&out, data.b, data.n);
    ok &= bu32(&out, S);
    ok &= bput(&out, tbl.b, tbl.n);
    for (int i = 0; i < 16; i++) { uint8_t g = (uint8_t)i; ok &= bput(&out, &g, 1); }
    ok &= bu32(&out, 0x44415431u); /* "1TAD" */
    ok &= bu32(&out, 0);           /* name_table_size hint */
    ok &= bu32(&out, V);
    if (ok) {
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(out.b, 1, out.n, f) != out.n) { ok = 0; }
        if (f) { fclose(f); }
    }
    free(data.b); free(tbl.b); free(out.b);
    return ok;
}

int main(void)
{
    char tmpl[] = "/tmp/arcvfs_bench_XXXXXX";
    char *root = mkdtemp(tmpl);
    if (!root) { perror("mkdtemp"); return 1; }

    /* Assign each unique id a home layer, then add shadowing dups in other
     * layers until TOTAL entries. winlayer[id] = highest layer declaring it =
     * the later-wins winner (archives open in name order == layer order). */
    int *win = malloc((size_t)UNIQ * sizeof *win);
    int **ids = calloc(L, sizeof *ids);
    size_t *cnt = calloc(L, sizeof *cnt), *cap = calloc(L, sizeof *cap);
    if (!win || !ids || !cnt || !cap) { fprintf(stderr, "oom\n"); return 1; }
    for (int i = 0; i < UNIQ; i++) { win[i] = -1; }

    /* deterministic placement: home layer = id % L */
    for (int id = 0; id < UNIQ; id++) {
        int l = id % L;
        if (cnt[l] == cap[l]) {
            cap[l] = cap[l] ? cap[l] * 2 : 8192;
            ids[l] = realloc(ids[l], cap[l] * sizeof **ids);
            if (!ids[l]) { fprintf(stderr, "oom\n"); return 1; }
        }
        ids[l][cnt[l]++] = id;
        if (l > win[id]) { win[id] = l; }
    }
    /* dups via a fixed xorshift so the shape is reproducible across arches */
    uint32_t rng = 0x1234567u;
    for (int i = 0; i < TOTAL - UNIQ; i++) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        int id = (int)(rng % (uint32_t)UNIQ);
        int l  = (L - 1) - (i % (L - 1));     /* 1..L-1, bias to higher layers */
        if (cnt[l] == cap[l]) {
            cap[l] = cap[l] ? cap[l] * 2 : 8192;
            ids[l] = realloc(ids[l], cap[l] * sizeof **ids);
            if (!ids[l]) { fprintf(stderr, "oom\n"); return 1; }
        }
        ids[l][cnt[l]++] = id;
        if (l > win[id]) { win[id] = l; }
    }

    size_t key_bytes = 0;
    for (int id = 0; id < UNIQ; id++) {
        char name[128]; mkname(name, sizeof name, id);
        key_bytes += strlen(name) + 1;
    }
    EXPECT(key_bytes >= (size_t)UNIQ * 45);
    printf("bench: full key bytes %zu, mean %zu B (including NUL)\n", key_bytes, key_bytes / UNIQ);

    /* Zero-padded names so lexicographic sort (SPIKE V1 root order) == layer. */
    for (int l = 0; l < L; l++) {
        char p[512];
        snprintf(p, sizeof p, "%s/Arcanum%02d.dat", root, l);
        if (!write_archive(p, ids[l], cnt[l], l)) { fprintf(stderr, "write %s failed\n", p); return 1; }
    }

    char err[256];
    arc_vfs *v = arc_vfs_open(root, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return 1; }

    size_t ib = arc_vfs_index_bytes(v);
    printf("bench: %zu layers, %zu unique, %zu entries, index %zu bytes (%.2f MiB)\n",
           arc_vfs_layer_count(v), arc_vfs_file_count(v), arc_vfs_entry_count(v),
           ib, ib / (1024.0 * 1024.0));
    printf("bench: arena %zu, table %zu, records %zu bytes\n",
           arc_vfs_arena_bytes(v), arc_vfs_table_bytes(v), arc_vfs_records_bytes(v));

    EXPECT(arc_vfs_layer_count(v) == L);
    EXPECT(arc_vfs_file_count(v) == UNIQ);
    EXPECT(arc_vfs_entry_count(v) == TOTAL);
    EXPECT(ib <= BUDGET);                 /* the VIM1S budget assertion */

    /* Lookups vs the naive reference: every generated ID (shadowed +
     * unshadowed) plus case/slash variants and a guaranteed miss. */
    size_t checked = 0, mismatch = 0;
    for (int id = 0; id < UNIQ; id++) {
        char name[128];
        mkname(name, sizeof name, id);
        size_t sz = 0;
        unsigned char *b = arc_vfs_read(v, name, &sz, err, sizeof err);
        checked++;
        if (!b || sz != 1 || b[0] != (unsigned char)win[id]) { mismatch++; }
        free(b);
    }
    EXPECT(mismatch == 0);
    printf("bench: %zu sampled lookups, %zu mismatches\n", checked, mismatch);

    /* '/' and upper-case must resolve identically to the normalised key. */
    {
        char name[128], alt[128];
        mkname(name, sizeof name, 12345);
        size_t j = 0;
        for (size_t i = 0; name[i]; i++) { alt[j++] = (name[i] == '\\') ? '/' : (char)toupper((unsigned char)name[i]); }
        alt[j] = '\0';
        size_t s1 = 0, s2 = 0;
        unsigned char *a = arc_vfs_read(v, name, &s1, err, sizeof err);
        unsigned char *b = arc_vfs_read(v, alt,  &s2, err, sizeof err);
        EXPECT(a && b && s1 == 1 && s2 == 1 && a[0] == b[0] && a[0] == (unsigned char)win[12345]);
        free(a); free(b);
    }
    EXPECT(!arc_vfs_exists(v, "no\\such\\file.xyz"));
    EXPECT(arc_vfs_read(v, "no\\such\\file.xyz", NULL, err, sizeof err) == NULL);

    /* Enumerate yields exactly the unique set. */
    {
        listing ls = {0};
        arc_vfs_enumerate(v, NULL, check_listing, &ls);
        EXPECT(ls.count == UNIQ);
        EXPECT(arc_vfs_index_bytes(v) == ib); /* listing retains no full keys */
    }

    /* Describe preserves stable names even across calls; optional diagnostic
     * allocations must appear in the resident footprint. */
    const char *first = NULL, *other = NULL;
    EXPECT(arc_vfs_entry_describe(v, 0, &first, NULL, NULL) == 0);
    char saved[128]; snprintf(saved, sizeof saved, "%s", first ? first : "");
    EXPECT(arc_vfs_entry_describe(v, TOTAL - 1, &other, NULL, NULL) == 0);
    EXPECT(first && strcmp(first, saved) == 0);
    EXPECT(other != NULL);
    EXPECT(arc_vfs_index_bytes(v) > ib);
    EXPECT(arc_vfs_entry_describe(v, TOTAL, NULL, NULL, NULL) == -1);

    arc_vfs_close(v);
    for (int l = 0; l < L; l++) { free(ids[l]); }
    free(ids); free(cnt); free(cap); free(win);

    /* best-effort cleanup of the temp archives */
    {
        char cmd[320];
        snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
        if (system(cmd) != 0) { /* ignore: temp dir */ }
    }

    if (!fails) { puts("vfs-bench: OK"); }
    return fails != 0;
}
