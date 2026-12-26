/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for the VFS (B-004): SA-01 §5 test vector byte-for-byte, corrupt /
 * truncated archives, overlay later-wins, case/slash normalisation, loose
 * overrides, and a random-truncation fuzz loop (run under ASan in ci-local). */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE  /* mkdtemp, mkdir under -std=c11 (glibc) */
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE /* mkdtemp on macOS, where _POSIX_C_SOURCE alone hides it */
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "vfs/dat.h"
#include "vfs/vfs.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- SA-01 §5 synthetic test vector, verbatim (113 bytes) --- */
static const uint8_t VECTOR[] = {
    /* 00 */ 0x48, 0x69,
    /* 02 */ 0x78, 0x9c, 0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00,
    /* 0b */ 0x05, 0x8c, 0x01, 0xf5,
    /* 0f */ 0x13, 0x00, 0x00, 0x00,                                /* S = 19 */
    /* 13 */ 0x02, 0x00, 0x00, 0x00,                                /* count = 2 */
    /* 17 */ 0x06, 0x00, 0x00, 0x00,                                /* name_len = 6 */
    /* 1b */ 0x61, 0x2e, 0x74, 0x78, 0x74, 0x00,                    /* "a.txt\0" */
    /* 21 */ 0x00, 0x00, 0x00, 0x00,                                /* reserved */
    /* 25 */ 0x01, 0x00, 0x00, 0x00,                                /* flags = 0x1 */
    /* 29 */ 0x02, 0x00, 0x00, 0x00,                                /* size_unpacked = 2 */
    /* 2d */ 0x02, 0x00, 0x00, 0x00,                                /* size_packed = 2 */
    /* 31 */ 0x00, 0x00, 0x00, 0x00,                                /* offset = 0 */
    /* 35 */ 0x08, 0x00, 0x00, 0x00,                                /* name_len = 8 */
    /* 39 */ 0x62, 0x5c, 0x63, 0x2e, 0x74, 0x78, 0x74, 0x00,        /* "b\c.txt\0" */
    /* 41 */ 0x00, 0x00, 0x00, 0x00,                                /* reserved */
    /* 45 */ 0x02, 0x00, 0x00, 0x00,                                /* flags = 0x2 */
    /* 49 */ 0x05, 0x00, 0x00, 0x00,                                /* size_unpacked = 5 */
    /* 4d */ 0x0d, 0x00, 0x00, 0x00,                                /* size_packed = 13 */
    /* 51 */ 0x02, 0x00, 0x00, 0x00,                                /* offset = 2 */
    /* 55 */ 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
             0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,        /* GUID */
    /* 65 */ 0x31, 0x54, 0x41, 0x44,                                /* magic "1TAD" */
    /* 69 */ 0x0e, 0x00, 0x00, 0x00,                                /* name_table_size = 14 */
    /* 6d */ 0x5e, 0x00, 0x00, 0x00,                                /* entry_table_offset = 94 */
};

/* --- tiny byte buffer + archive builder (for the non-vector tests) --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 64; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { v, v >> 8, v >> 16, v >> 24 }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }

typedef struct {
    const char *name;
    const void *packed; int32_t packed_len;
    int32_t unpacked_len;
    uint32_t flags;
} binentry;

/* Build a well-formed archive (baseOffset 0) from stored/compressed entries. */
static uint8_t *build(const binentry *es, int n, size_t *out_len)
{
    buf data = {0}, tbl = {0};
    int32_t *off = calloc(n, sizeof *off);
    uint32_t name_table_size = 0;
    for (int i = 0; i < n; i++) {
        off[i] = (int32_t)data.n;
        if (es[i].packed_len) { bput(&data, es[i].packed, (size_t)es[i].packed_len); }
    }
    bi32(&tbl, n);
    for (int i = 0; i < n; i++) {
        int32_t name_len = (int32_t)strlen(es[i].name) + 1;
        name_table_size += (uint32_t)name_len;
        bi32(&tbl, name_len);
        bput(&tbl, es[i].name, (size_t)name_len);
        bu32(&tbl, 0);                       /* reserved */
        bu32(&tbl, es[i].flags);
        bi32(&tbl, es[i].unpacked_len);
        bi32(&tbl, es[i].packed_len);
        bi32(&tbl, off[i]);
    }
    uint32_t V = (uint32_t)tbl.n + 28;
    uint32_t S = (uint32_t)data.n + 4;       /* = table_start, baseOffset 0 */

    buf out = {0};
    bput(&out, data.b, data.n);
    bu32(&out, S);
    bput(&out, tbl.b, tbl.n);
    for (int i = 0; i < 16; i++) { uint8_t g = (uint8_t)i; bput(&out, &g, 1); }  /* GUID 00..0f */
    bu32(&out, 0x44415431u);                 /* "1TAD" */
    bu32(&out, name_table_size);
    bu32(&out, V);

    free(off); free(data.b); free(tbl.b);
    *out_len = out.n;
    return out.b;
}

/* Like build(), but the name field is written verbatim (caller supplies the
 * exact bytes and name_len), so tests can forge names with no NUL terminator
 * and arbitrary flag values. */
typedef struct {
    const void *name_bytes; int32_t name_len;   /* written as-is, not auto-NUL'd */
    const void *packed; int32_t packed_len;
    int32_t unpacked_len;
    uint32_t flags;
} rawentry;

static uint8_t *build_raw(const rawentry *es, int n, size_t *out_len)
{
    buf data = {0}, tbl = {0};
    int32_t *off = calloc(n, sizeof *off);
    uint32_t name_table_size = 0;
    for (int i = 0; i < n; i++) {
        off[i] = (int32_t)data.n;
        if (es[i].packed_len) { bput(&data, es[i].packed, (size_t)es[i].packed_len); }
    }
    bi32(&tbl, n);
    for (int i = 0; i < n; i++) {
        name_table_size += (uint32_t)es[i].name_len;
        bi32(&tbl, es[i].name_len);
        bput(&tbl, es[i].name_bytes, (size_t)es[i].name_len);
        bu32(&tbl, 0);                       /* reserved */
        bu32(&tbl, es[i].flags);
        bi32(&tbl, es[i].unpacked_len);
        bi32(&tbl, es[i].packed_len);
        bi32(&tbl, off[i]);
    }
    uint32_t V = (uint32_t)tbl.n + 28;
    uint32_t S = (uint32_t)data.n + 4;

    buf out = {0};
    bput(&out, data.b, data.n);
    bu32(&out, S);
    bput(&out, tbl.b, tbl.n);
    for (int i = 0; i < 16; i++) { uint8_t g = (uint8_t)i; bput(&out, &g, 1); }
    bu32(&out, 0x44415431u);                 /* "1TAD" */
    bu32(&out, name_table_size);
    bu32(&out, V);

    free(off); free(data.b); free(tbl.b);
    *out_len = out.n;
    return out.b;
}

static int write_file(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) { return -1; }
    int ok = fwrite(data, 1, n, f) == n;
    fclose(f);
    return ok ? 0 : -1;
}

static char *read_entry(dat_archive *a, const char *name, size_t *len)
{
    for (size_t i = 0; i < dat_count(a); i++) {
        const dat_entry *e = dat_at(a, i);
        if (strcmp(e->name, name) == 0) {
            char *buf = malloc((size_t)e->size_unpacked + 1);
            char err[128];
            if (dat_read(a, e, buf, (size_t)e->size_unpacked, err, sizeof err) != 0) { free(buf); return NULL; }
            buf[e->size_unpacked] = '\0';
            if (len) { *len = (size_t)e->size_unpacked; }
            return buf;
        }
    }
    return NULL;
}

/* ---- tests ---- */

static void test_vector(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/vector.dat", dir);
    EXPECT(write_file(path, VECTOR, sizeof VECTOR) == 0);

    char err[128];
    dat_archive *a = dat_open(path, err, sizeof err);
    EXPECT(a != NULL);
    if (!a) { return; }
    EXPECT(dat_count(a) == 2);

    size_t len = 0;
    char *s = read_entry(a, "a.txt", &len);
    EXPECT(s && len == 2 && memcmp(s, "Hi", 2) == 0);
    free(s);
    s = read_entry(a, "b\\c.txt", &len);
    EXPECT(s && len == 5 && memcmp(s, "Hello", 5) == 0);
    free(s);
    dat_close(a);

    /* The documented layout reproduces the vector byte-for-byte. */
    binentry es[] = {
        { "a.txt",   "Hi", 2, 2, DAT_FLAG_PLAIN },
        { "b\\c.txt", VECTOR + 2, 13, 5, DAT_FLAG_COMPRESSED },
    };
    size_t blen = 0;
    uint8_t *built = build(es, 2, &blen);
    EXPECT(blen == sizeof VECTOR);
    EXPECT(blen == sizeof VECTOR && memcmp(built, VECTOR, sizeof VECTOR) == 0);
    free(built);
}

static void test_directory_skip(const char *dir)
{
    binentry es[] = {
        { "real.txt", "x", 1, 1, DAT_FLAG_PLAIN },
        { "adir",     NULL, 0, 0, DAT_FLAG_DIRECTORY },
    };
    size_t len = 0;
    uint8_t *bytes = build(es, 2, &len);
    char path[512];
    snprintf(path, sizeof path, "%s/dir.dat", dir);
    write_file(path, bytes, len);
    free(bytes);

    char err[128];
    dat_archive *a = dat_open(path, err, sizeof err);
    EXPECT(a && dat_count(a) == 1);      /* directory pseudo-entry skipped */
    if (a) { EXPECT(strcmp(dat_at(a, 0)->name, "real.txt") == 0); dat_close(a); }
}

/* SA-01 describes names as NUL-terminated and flags as exactly 0x1/0x2, but
 * does not define a missing NUL or an unexpected flag as corrupt (open spikes
 * V6/V7). The reader must keep such entries (so the Mac real-data verify never
 * silently drops valid data) and count them, not reject them. */
static void test_tolerated_anomalies(const char *dir)
{
    rawentry es[] = {
        /* [0] name field with no NUL in name_len: "aaaaa" (5 B), stored "X" */
        { "aaaaa", 5, "X", 1, 1, DAT_FLAG_PLAIN },
        /* [1] proper name, flags == 0 (neither plain nor compressed) */
        { "f0.txt\0", 7, "Y", 1, 1, 0u },
        /* [2] proper name, known bit plus an unobserved high bit */
        { "hi.txt\0", 7, "Z", 1, 1, DAT_FLAG_PLAIN | 0x8000u },
        /* [3] a real directory (0x400) + a data bit: still skipped, NOT counted */
        { "adir\0", 5, NULL, 0, 0, DAT_FLAG_DIRECTORY | DAT_FLAG_PLAIN },
        /* [4] a clean entry, so the counters are not trivially "everything" */
        { "clean.txt\0", 10, "Q", 1, 1, DAT_FLAG_PLAIN },
    };
    size_t len = 0;
    uint8_t *bytes = build_raw(es, 5, &len);
    char path[512];
    snprintf(path, sizeof path, "%s/anom.dat", dir);
    write_file(path, bytes, len);
    free(bytes);

    char err[128];
    dat_archive *a = dat_open(path, err, sizeof err);
    EXPECT(a != NULL);
    if (!a) { return; }

    /* The directory pseudo-entry is skipped; the other four are all kept. */
    EXPECT(dat_count(a) == 4);

    dat_stats st = dat_stats_of(a);
    EXPECT(st.names_unterminated == 1);  /* only the "aaaaa" entry */
    EXPECT(st.flags_unexpected == 2);    /* flags 0 and 0x8001; dir not counted */

    /* The un-terminated name is readable as the full name_len field. */
    size_t sz = 0;
    char *s = read_entry(a, "aaaaa", &sz);
    EXPECT(s && sz == 1 && memcmp(s, "X", 1) == 0);
    free(s);
    /* flags == 0 is read as stored data, not dropped. */
    s = read_entry(a, "f0.txt", &sz);
    EXPECT(s && sz == 1 && memcmp(s, "Y", 1) == 0);
    free(s);
    dat_close(a);

    /* The same archive seen through the VFS aggregates the counters. */
    char iroot[256];
    snprintf(iroot, sizeof iroot, "%s/anom_install", dir);
    mkdir(iroot, 0777);
    snprintf(path, sizeof path, "%s/Arcanum1.dat", iroot);
    bytes = build_raw(es, 5, &len);
    write_file(path, bytes, len);
    free(bytes);
    arc_vfs *v = arc_vfs_open(iroot, err, sizeof err);
    EXPECT(v != NULL);
    if (v) {
        dat_stats vs = arc_vfs_dat_stats(v);
        EXPECT(vs.names_unterminated == 1);
        EXPECT(vs.flags_unexpected == 2);
        arc_vfs_close(v);
    }
}

/* An entry whose payload would overrun into the entry-table region must be
 * rejected by dat_read, not returned as table/footer bytes (SA-01 §1: data
 * blobs live in [0, L-V)). Covers the base_offset/offset bounds check. */
static void test_payload_bounds(const char *dir)
{
    binentry es[] = { { "x.txt", "x", 1, 1, DAT_FLAG_PLAIN } };
    size_t len = 0;
    uint8_t *b = build(es, 1, &len);

    /* offset is the last entry field, immediately before the 28-byte footer;
     * V is the final 4 bytes. Point the lone entry at the table start. */
    uint32_t V = (uint32_t)b[len - 4] | (uint32_t)b[len - 3] << 8 |
                 (uint32_t)b[len - 2] << 16 | (uint32_t)b[len - 1] << 24;
    uint32_t table_start = (uint32_t)(len - V);
    size_t off_pos = len - 28 - 4;
    b[off_pos + 0] = (uint8_t)table_start;
    b[off_pos + 1] = (uint8_t)(table_start >> 8);
    b[off_pos + 2] = (uint8_t)(table_start >> 16);
    b[off_pos + 3] = (uint8_t)(table_start >> 24);

    char path[512], err[128];
    snprintf(path, sizeof path, "%s/overrun.dat", dir);
    write_file(path, b, len);
    free(b);

    dat_archive *a = dat_open(path, err, sizeof err);
    EXPECT(a && dat_count(a) == 1);
    if (a) {
        const dat_entry *e = dat_at(a, 0);
        char out[8];
        EXPECT(dat_read(a, e, out, sizeof out, err, sizeof err) != 0); /* out of bounds */
        dat_close(a);
    }
}

static void test_reject(const char *dir)
{
    char path[512], err[128];
    /* bad magic (simulates unins000.dat) */
    uint8_t junk[64];
    memset(junk, 0, sizeof junk);
    snprintf(path, sizeof path, "%s/bad.dat", dir);
    write_file(path, junk, sizeof junk);
    EXPECT(dat_open(path, err, sizeof err) == NULL);

    /* every truncation of the vector must be rejected, none crash */
    for (size_t t = 0; t < sizeof VECTOR; t++) {
        snprintf(path, sizeof path, "%s/trunc.dat", dir);
        write_file(path, VECTOR, t);
        dat_archive *a = dat_open(path, err, sizeof err);
        EXPECT(a == NULL);
        dat_close(a);
    }
}

static void test_overlay(const char *root)
{
    char path[512];
    /* Arcanum1 (base) + Arcanum5 (UAP, sorts later → wins) + loose data/ (wins all) */
    binentry a1[] = {
        { "arconly.txt", "v1",   2, 2, DAT_FLAG_PLAIN },
        { "shared.txt",  "base", 4, 4, DAT_FLAG_PLAIN },
        { "only1.txt",   "one",  3, 3, DAT_FLAG_PLAIN },
    };
    binentry a5[] = { { "arconly.txt", "v5", 2, 2, DAT_FLAG_PLAIN } };
    size_t n;
    uint8_t *b;

    b = build(a1, 3, &n); snprintf(path, sizeof path, "%s/Arcanum1.dat", root); write_file(path, b, n); free(b);
    b = build(a5, 1, &n); snprintf(path, sizeof path, "%s/Arcanum5.dat", root); write_file(path, b, n); free(b);

    snprintf(path, sizeof path, "%s/data", root); mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/data/shared.txt", root); write_file(path, "loose", 5);
    snprintf(path, sizeof path, "%s/data/sub", root); mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/data/sub/deep.txt", root); write_file(path, "deep", 4);

    char err[128];
    arc_vfs *v = arc_vfs_open(root, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return; }

    size_t sz = 0;
    char *s;
    s = arc_vfs_read(v, "arconly.txt", &sz, err, sizeof err);  /* archive later-wins */
    EXPECT(s && sz == 2 && memcmp(s, "v5", 2) == 0); free(s);
    s = arc_vfs_read(v, "shared.txt", &sz, err, sizeof err);   /* loose shadows archive */
    EXPECT(s && sz == 5 && memcmp(s, "loose", 5) == 0); free(s);
    s = arc_vfs_read(v, "only1.txt", &sz, err, sizeof err);
    EXPECT(s && sz == 3 && memcmp(s, "one", 3) == 0); free(s);

    /* case-insensitive + '/' == '\\' normalisation */
    s = arc_vfs_read(v, "ARCONLY.TXT", &sz, err, sizeof err);
    EXPECT(s && memcmp(s, "v5", 2) == 0); free(s);
    s = arc_vfs_read(v, "SUB/DEEP.TXT", &sz, err, sizeof err);
    EXPECT(s && sz == 4 && memcmp(s, "deep", 4) == 0); free(s);
    s = arc_vfs_read(v, "\\sub\\deep.txt", &sz, err, sizeof err);
    EXPECT(s && memcmp(s, "deep", 4) == 0); free(s);

    EXPECT(arc_vfs_exists(v, "only1.txt"));
    EXPECT(!arc_vfs_exists(v, "nope.txt"));
    EXPECT(arc_vfs_read(v, "nope.txt", &sz, err, sizeof err) == NULL);

    EXPECT(arc_vfs_file_count(v) == 4);  /* arconly, shared, only1, sub\deep */
    arc_vfs_close(v);
}

static int count_cb(const char *path, void *user) { (void)path; (*(int *)user)++; return 0; }

static void test_glob(const char *root)
{
    char err[128];
    arc_vfs *v = arc_vfs_open(root, err, sizeof err); /* reuse overlay layout */
    EXPECT(v != NULL);
    if (!v) { return; }
    int all = 0, txt = 0, sub = 0;
    arc_vfs_enumerate(v, NULL, count_cb, &all);
    arc_vfs_enumerate(v, "*.txt", count_cb, &txt);
    arc_vfs_enumerate(v, "sub\\*", count_cb, &sub);
    EXPECT(all == 4);
    EXPECT(txt == 4);          /* arconly, shared, only1, sub\deep all end .txt */
    EXPECT(sub == 1);          /* only sub\deep.txt */
    arc_vfs_close(v);
}

/* Random mutations must never crash or leak under ASan. */
static void test_fuzz(const char *dir)
{
    char path[512], err[128];
    snprintf(path, sizeof path, "%s/fuzz.dat", dir);
    srand(12345);
    uint8_t m[sizeof VECTOR];
    for (int iter = 0; iter < 4000; iter++) {
        memcpy(m, VECTOR, sizeof VECTOR);
        size_t len = sizeof VECTOR;
        if (rand() & 1) { len = (size_t)rand() % (sizeof VECTOR + 1); } /* random truncation */
        int flips = rand() % 6;
        for (int f = 0; f < flips && len; f++) { m[rand() % len] ^= (uint8_t)(1 << (rand() % 8)); }
        write_file(path, m, len);
        dat_archive *a = dat_open(path, err, sizeof err);
        if (a) {
            for (size_t i = 0; i < dat_count(a); i++) {
                const dat_entry *e = dat_at(a, i);
                if (e->size_unpacked < 0 || e->size_unpacked > (1 << 20)) { continue; }
                void *b = malloc((size_t)e->size_unpacked + 1);
                dat_read(a, e, b, (size_t)e->size_unpacked, err, sizeof err); /* ignore result */
                free(b);
            }
            dat_close(a);
        }
    }
}

/* Optional: run against a real install. Skipped unless ARCPORT_DATA_DIR is set
 * (never committed; the same check the arcport-vfs verify tool performs).
 *
 * B-050: the per-archive entry tables are now released once copied into the
 * compact overlay (dat_detach_index), so this walks the overlay's own entry
 * list (arc_vfs_entry_read, shadowed entries included) instead of dat_at() —
 * the same "read + inflate every entry" validation, via the compacted index.
 * The memory assertion is the new budget check (bytes-per-unique-file well
 * under the old ~206 B/file that motivated the compaction). */
static void test_data_dir(void)
{
    const char *dir = getenv("ARCPORT_DATA_DIR");
    if (!dir || !*dir) { puts("vfs: ARCPORT_DATA_DIR unset, skipping data-driven test"); return; }
    char err[256];
    arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return; }
    size_t files = arc_vfs_file_count(v), ib = arc_vfs_index_bytes(v);
    printf("vfs: %s -> %zu layers, %zu files, %zu entries, %zu index bytes (%.2f MiB)\n",
           dir, arc_vfs_layer_count(v), files, arc_vfs_entry_count(v), ib, ib / (1024.0 * 1024.0));
    EXPECT(arc_vfs_layer_count(v) > 0);  /* a mistyped install path has no layers */
    size_t n = arc_vfs_entry_count(v);
    for (size_t i = 0; i < n; i++) {
        size_t sz = 0;
        void *b = arc_vfs_entry_read(v, i, &sz, err, sizeof err);
        EXPECT(b != NULL);
        free(b);
    }
    /* Compacted index: comfortably below the pre-B-050 ~206 B/unique-file. */
    EXPECT(files == 0 || ib / files <= 128);
    arc_vfs_close(v);
}

/* dat_index_bytes must report the footprint actually retained, not just the
 * used bytes: the entry array is sized for every raw record (directory
 * pseudo-entries included) and the name arena for the whole table (name
 * padding included). Two archives with the same file set but one carrying
 * directory entries and padded names must therefore report MORE index bytes.
 * Before the fix both reported the same (count + used-name bytes). CR finding. */
static void test_index_bytes_capacity(const char *dir)
{
    /* Same two files in both; equal-length paths so the path term cancels. */
    rawentry tight[] = {
        { "a.txt\0", 6, "x", 1, 1, DAT_FLAG_PLAIN },
        { "b.txt\0", 6, "y", 1, 1, DAT_FLAG_PLAIN },
    };
    /* Same files, but names padded past their NUL and three directory entries. */
    rawentry padded[] = {
        { "a.txt\0\0\0\0\0\0\0\0\0\0", 16, "x", 1, 1, DAT_FLAG_PLAIN },
        { "b.txt\0\0\0\0\0\0\0\0\0\0", 16, "y", 1, 1, DAT_FLAG_PLAIN },
        { "d1\0", 3, NULL, 0, 0, DAT_FLAG_DIRECTORY },
        { "d2\0", 3, NULL, 0, 0, DAT_FLAG_DIRECTORY },
        { "d3\0", 3, NULL, 0, 0, DAT_FLAG_DIRECTORY },
    };

    char pa[512], pb[512], err[128];
    size_t n;
    uint8_t *b;
    snprintf(pa, sizeof pa, "%s/capA.dat", dir);   /* equal-length names */
    snprintf(pb, sizeof pb, "%s/capB.dat", dir);
    b = build_raw(tight, 2, &n);  write_file(pa, b, n); free(b);
    b = build_raw(padded, 5, &n); write_file(pb, b, n); free(b);

    dat_archive *a = dat_open(pa, err, sizeof err);
    dat_archive *c = dat_open(pb, err, sizeof err);
    EXPECT(a && c);
    if (a && c) {
        EXPECT(dat_count(a) == 2);                 /* dirs skipped in both */
        EXPECT(dat_count(c) == 2);
        /* Retained capacity (3 extra entry slots + padded name arena) is now
         * reflected; a used-only report would make these equal. */
        EXPECT(dat_index_bytes(c) > dat_index_bytes(a));
    }
    dat_close(a);
    dat_close(c);
}

/* Loose traversal must not follow directory symlinks: a link to an ancestor is
 * a cycle that would recurse until a resource limit, and any symlink can escape
 * the install. walk_loose uses lstat and skips symlinks, indexing only real
 * dirs and regular files. Before the fix this spun on the cycle. CR finding. */
static void test_symlink_cycle(const char *base)
{
    char root[512], p[700];
    snprintf(root, sizeof root, "%s/install_sym", base);
    mkdir(root, 0777);
    snprintf(p, sizeof p, "%s/data", root);              mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/real.txt", root);     write_file(p, "r", 1);
    snprintf(p, sizeof p, "%s/data/sub", root);          mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/sub/deep.txt", root); write_file(p, "d", 1);

    /* Cyclic directory symlink (data/loop -> .. == install_sym) and a file
     * symlink (data/link.txt -> real.txt). Both must be skipped. */
    char loop[700], lf[700];
    snprintf(loop, sizeof loop, "%s/data/loop", root);
    snprintf(lf, sizeof lf, "%s/data/link.txt", root);
    if (symlink("..", loop) != 0 || symlink("real.txt", lf) != 0) {
        puts("vfs: symlink() unsupported, skipping cycle traversal checks");
    }

    char err[128];
    arc_vfs *v = arc_vfs_open(root, err, sizeof err);  /* must terminate */
    EXPECT(v != NULL);
    if (!v) { return; }
    EXPECT(arc_vfs_file_count(v) == 2);                /* real.txt + sub\deep.txt */
    EXPECT(arc_vfs_exists(v, "real.txt"));
    EXPECT(arc_vfs_exists(v, "sub\\deep.txt"));
    EXPECT(!arc_vfs_exists(v, "link.txt"));            /* file symlink skipped */
    EXPECT(!arc_vfs_exists(v, "loop\\real.txt"));      /* cycle not traversed */
    arc_vfs_close(v);
}

/* A symlinked layer ROOT must not be traversed: install/data -> /external (or a
 * symlinked modules/) would otherwise index a whole out-of-install tree despite
 * the descendant-level lstat checks, since the root itself is reached via
 * is_dir()/opendir(). add_loose_layer and the modules/ gate now use is_real_dir
 * (lstat) to refuse symlinked roots. CR finding. */
static void test_symlink_root_escape(const char *base)
{
    char ext[600], root[600], p[800];
    /* An out-of-install tree the VFS must never index. */
    snprintf(ext, sizeof ext, "%s/external", base);   mkdir(ext, 0777);
    snprintf(p, sizeof p, "%s/secret.txt", ext);      write_file(p, "x", 1);
    snprintf(p, sizeof p, "%s/Arcanum", ext);         mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/Arcanum/mod.txt", ext); write_file(p, "y", 1);

    snprintf(root, sizeof root, "%s/install_esc", base);  mkdir(root, 0777);

    /* data -> ../external (symlinked loose root) and modules -> ../external
     * (symlinked modules dir). Both must be refused, not followed. */
    char ldata[800], lmod[800];
    snprintf(ldata, sizeof ldata, "%s/data", root);
    snprintf(lmod,  sizeof lmod,  "%s/modules", root);
    if (symlink(ext, ldata) != 0 || symlink(ext, lmod) != 0) {
        puts("vfs: symlink() unsupported, skipping external-root escape checks");
        return;
    }

    char err[128];
    arc_vfs *v = arc_vfs_open(root, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return; }
    EXPECT(arc_vfs_file_count(v) == 0);               /* nothing outside the install */
    EXPECT(!arc_vfs_exists(v, "secret.txt"));         /* symlinked data/ not walked */
    EXPECT(!arc_vfs_exists(v, "mod.txt"));            /* symlinked modules/ not walked */
    arc_vfs_close(v);
}

int main(void)
{
    char tmpl[] = "/tmp/arcvfs_test_XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { perror("mkdtemp"); return 1; }

    test_vector(dir);
    test_directory_skip(dir);
    test_tolerated_anomalies(dir);
    test_payload_bounds(dir);
    test_index_bytes_capacity(dir);
    test_reject(dir);
    test_fuzz(dir);
    test_symlink_cycle(dir);
    test_symlink_root_escape(dir);

    /* overlay/glob need their own clean root */
    char oroot[512];
    snprintf(oroot, sizeof oroot, "%s/install", dir);
    mkdir(oroot, 0777);
    test_overlay(oroot);
    test_glob(oroot);
    test_data_dir();

    if (!fails) { puts("vfs: OK"); }
    return fails != 0;
}
