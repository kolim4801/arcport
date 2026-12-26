/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Allocation-failure coverage for the VFS index build (B-004, codex CR).
 *
 * The overlay must fail-closed: if any index allocation fails mid-build,
 * arc_vfs_open() has to return NULL, never a VFS that silently omits files
 * (which would expose an archive version in place of its loose override).
 *
 * There is no public hook to inject allocator failures into the VFS's internal
 * malloc/calloc/realloc, so this TU #includes dat.c and vfs.c directly with
 * those three redefined to an instrumented allocator that fails the N-th call
 * (so test_vfs_oom must NOT also compile/link src/vfs/dat.c, or every dat/vfs
 * symbol would duplicate). The fixture carries both loose layers and overlapping
 * base/PATCH archives, so a dat_open() allocation failure is exercised too: it
 * must fail the open closed (typed OOM), never be miscounted as a corrupt-archive
 * open failure that leaves an overlay resolving to older content (CR finding).
 * The macros are defined AFTER the system headers so their own prototypes are
 * untouched; only call sites rewrite. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE  /* mkdtemp, mkdir under -std=c11 (glibc) */
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "vfs/dat.h"
#include "vfs/vfs.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Instrumented allocator: g_fail_at is the 0-based index of the allocation to
 * fail (-1 = never). Defined with the REAL allocators, before the macros below. */
static long g_fail_at = -1;
static long g_count   = 0;
static void *oom_malloc(size_t n)            { return g_count++ == g_fail_at ? NULL : malloc(n); }
static void *oom_calloc(size_t a, size_t b)  { return g_count++ == g_fail_at ? NULL : calloc(a, b); }
static void *oom_realloc(void *p, size_t n)  { return g_count++ == g_fail_at ? NULL : realloc(p, n); }

#define malloc(n)    oom_malloc(n)
#define calloc(a, b) oom_calloc((a), (b))
#define realloc(p, n) oom_realloc((p), (n))

#include "vfs/dat.c"  /* dat.c's internal allocations under the macros too */
#include "vfs/vfs.c"  /* brings vfs.c's internal allocations under the macros */

#undef malloc
#undef calloc
#undef realloc

static void wr(const char *path, const char *s)
{
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(s, 1, strlen(s), f); fclose(f); }
}

static int enum_cb(const char *path, void *user) { (void)path; (*(int *)user)++; return 0; }

/* --- minimal stored-entry DAT builder (baseOffset 0; mirrors the format in
 * tests/test_vfs.c build()). Written once at fixture time with g_fail_at == -1,
 * so its own (wrapped) allocations never fail. --- */
typedef struct { uint8_t *b; size_t n, cap; } obuf;
static void ob(obuf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 64; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void ob32(obuf *x, uint32_t v)
{
    uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    ob(x, t, 4);
}

typedef struct { const char *name, *data; } datent;

static void write_dat(const char *path, const datent *es, int n)
{
    obuf data = {0}, tbl = {0};
    uint32_t name_table_size = 0;
    int32_t *off = calloc((size_t)n, sizeof *off);
    for (int i = 0; i < n; i++) {
        off[i] = (int32_t)data.n;
        ob(&data, es[i].data, strlen(es[i].data));
    }
    ob32(&tbl, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        uint32_t name_len = (uint32_t)strlen(es[i].name) + 1;   /* incl NUL */
        uint32_t len      = (uint32_t)strlen(es[i].data);
        name_table_size += name_len;
        ob32(&tbl, name_len);
        ob(&tbl, es[i].name, name_len);
        ob32(&tbl, 0);                 /* reserved */
        ob32(&tbl, 0x1u);              /* flags = stored */
        ob32(&tbl, len);               /* size_unpacked */
        ob32(&tbl, len);               /* size_packed (== unpacked for stored) */
        ob32(&tbl, (uint32_t)off[i]);  /* offset */
    }
    uint32_t V = (uint32_t)tbl.n + 28;
    uint32_t S = (uint32_t)data.n + 4;
    obuf out = {0};
    ob(&out, data.b, data.n);
    ob32(&out, S);
    ob(&out, tbl.b, tbl.n);
    for (int i = 0; i < 16; i++) { uint8_t g = (uint8_t)i; ob(&out, &g, 1); }  /* GUID 00..0f */
    ob32(&out, 0x44415431u);           /* "1TAD" */
    ob32(&out, name_table_size);
    ob32(&out, V);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(out.b, 1, out.n, f); fclose(f); }
    free(off); free(data.b); free(tbl.b); free(out.b);
}

/* Build an install mixing two loose layers (modules/Arcanum and data/, six
 * unique files) with two overlapping archive layers under modules/: the base
 * Arcanum.dat and an Arcanum.patch0 that re-declares shared.txt (later-wins) and
 * adds its own file. Unique resolved paths: 6 loose + {shared.txt, abase.txt,
 * bpatch.txt} = 9. The archives put a dat_open() allocation on the build path. */
static void build_fixture(const char *root)
{
    char p[700];
    mkdir(root, 0777);
    snprintf(p, sizeof p, "%s/modules", root);                 mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum", root);         mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/m1.txt", root);  wr(p, "a");
    snprintf(p, sizeof p, "%s/modules/Arcanum/sub", root);     mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/modules/Arcanum/sub/m2.txt", root); wr(p, "b");
    snprintf(p, sizeof p, "%s/data", root);                    mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/f1.txt", root);             wr(p, "c");
    snprintf(p, sizeof p, "%s/data/f2.txt", root);             wr(p, "d");
    snprintf(p, sizeof p, "%s/data/d", root);                  mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/d/g1.txt", root);           wr(p, "e");
    snprintf(p, sizeof p, "%s/data/d/d2", root);               mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/data/d/d2/h1.txt", root);        wr(p, "f");

    static const datent base[]  = { { "shared.txt", "base"  }, { "abase.txt",  "A" } };
    static const datent patch[] = { { "shared.txt", "patch" }, { "bpatch.txt", "B" } };
    snprintf(p, sizeof p, "%s/modules/Arcanum.dat", root);     write_dat(p, base, 2);
    snprintf(p, sizeof p, "%s/modules/Arcanum.patch0", root);  write_dat(p, patch, 2);
}

int main(void)
{
    char tmpl[] = "/tmp/arcvfs_oom_XXXXXX";
    char *base = mkdtemp(tmpl);
    if (!base) { perror("mkdtemp"); return 1; }

    char root[600];
    snprintf(root, sizeof root, "%s/install", base);
    build_fixture(root);

    char err[128];

    /* Baseline: no injected failure -> all nine files present, no open failure. */
    g_fail_at = -1; g_count = 0;
    arc_vfs *v = arc_vfs_open(root, err, sizeof err);
    EXPECT(v != NULL);
    size_t full = v ? arc_vfs_file_count(v) : 0;
    EXPECT(full == 9);
    EXPECT(v && arc_vfs_open_failures(v) == 0);
    arc_vfs_close(v);

    /* Sweep every build-time allocation. Two invariants on a non-NULL open:
     *  - it must be COMPLETE (file_count == full): finding 1, a failed walk_loose
     *    allocation must not silently drop a file instead of setting v->oom.
     *  - it must report NO open failures: finding 3, an allocation failure inside
     *    dat_open() must fail the open closed (v->oom -> NULL), never be counted
     *    as a corrupt-archive open failure that hands back an overlay resolving
     *    this archive's files to older, lower-priority content. The fixtures are
     *    well-formed, so the only possible dat_open() failure here is OOM. */
    long covered = 0;
    for (long k = 0; k < 400; k++) {
        g_count = 0; g_fail_at = k;
        arc_vfs *w = arc_vfs_open(root, err, sizeof err);
        if (w) {
            EXPECT(arc_vfs_file_count(w) == full);     /* never a partial overlay */
            EXPECT(arc_vfs_open_failures(w) == 0);     /* OOM != corrupt archive  */
            arc_vfs_close(w);
        } else {
            covered++;  /* fail-closed: an allocation this index was reached */
        }
    }
    /* Many allocations occur during the build, so the failure path must have
     * fired for a healthy fraction of the sweep (guards against the injector
     * silently never triggering). */
    EXPECT(covered > 10);

    /* census CR regression (B-064): the diagnostic enumeration paths must make
     * a temporary-allocation failure observable, not silently skip work.
     *  - arc_vfs_enumerate() now returns nonzero when its keys[] buffer cannot
     *    be allocated, and delivers no callbacks (finding 3).
     *  - arc_vfs_entry_describe() returns -1 with *name = NULL when the lazy
     *    name table cannot be materialised, which census now checks before it
     *    dereferences the path (finding 2). */
    {
        g_fail_at = -1; g_count = 0;
        arc_vfs *x = arc_vfs_open(root, err, sizeof err);
        EXPECT(x != NULL);
        if (x) {
            int seen = 0;
            g_count = 0; g_fail_at = 0;   /* fail enumerate's first (keys) malloc */
            int rc = arc_vfs_enumerate(x, NULL, enum_cb, &seen);
            EXPECT(rc != 0);
            EXPECT(seen == 0);            /* no callbacks delivered on failure */

            g_fail_at = -1;
            rc = arc_vfs_enumerate(x, NULL, enum_cb, &seen);
            EXPECT(rc == 0);
            EXPECT((size_t)seen == full); /* success still visits every path    */

            /* The glob buffer is allocated after keys[] and every key_copy(), so
             * with `full` entries it is the (full + 1)-th allocation. Its failure
             * must also fail-closed: return nonzero with no callbacks, not fall
             * through to an unfiltered enumeration (finding 1, codex r2). */
            seen = 0;
            g_count = 0; g_fail_at = (long)full + 1;
            rc = arc_vfs_enumerate(x, "*.txt", enum_cb, &seen);
            EXPECT(rc != 0);
            EXPECT(seen == 0);            /* no callbacks delivered on failure */

            seen = 0;
            g_fail_at = -1;
            rc = arc_vfs_enumerate(x, "*.txt", enum_cb, &seen);
            EXPECT(rc == 0);
            EXPECT((size_t)seen == full); /* all nine fixture paths end in .txt  */

            const char *name = "sentinel";
            g_count = 0; g_fail_at = 0;   /* fail describe's lazy name table     */
            int drc = arc_vfs_entry_describe(x, 0, &name, NULL, NULL);
            EXPECT(drc == -1);
            EXPECT(name == NULL);
            arc_vfs_close(x);
        }
    }

    if (!fails) { puts("vfs-oom: OK"); }
    return fails != 0;
}
