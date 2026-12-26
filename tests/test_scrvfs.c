/* SPDX-License-Identifier: GPL-3.0-or-later */
/* B-065d partial-slice tests: `.scr`/`.dlg` load-by-number through the VFS +
 * the shared decoded-asset LRU (arc_cache, SA-06 §11) + the Dialog(4) -> .dlg
 * bridge (D-054 host callback, stays headless-mockable).
 *
 * The install tree is fully invented loose files under a mkdtemp scratch dir
 * (same pattern as tests/test_vfs.c); every SCR byte buffer and every dialogue
 * line is invented — no game data (CLAUDE.md / LEGAL §3). */
#define _DEFAULT_SOURCE  /* mkdtemp, mkdir under -std=c11 (glibc) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "core/artcache.h"
#include "script/scrvfs.h"
#include "script/scr.h"
#include "script/dlg.h"
#include "script/vm.h"
#include "vfs/vfs.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* --- byte-buffer builder (same shape as tests/test_scr.c) --- */
typedef struct { uint8_t *b; size_t n, cap; } buf;
static void bput(buf *x, const void *p, size_t n)
{
    if (x->n + n > x->cap) { x->cap = (x->n + n) * 2 + 128; x->b = realloc(x->b, x->cap); }
    memcpy(x->b + x->n, p, n); x->n += n;
}
static void bu32(buf *x, uint32_t v) { uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) }; bput(x, t, 4); }
static void bi32(buf *x, int32_t v) { bu32(x, (uint32_t)v); }
static void bu8(buf *x, uint8_t v) { bput(x, &v, 1); }

static void put_prefix(buf *x, const char *desc, uint32_t flags, int32_t num)
{
    bu32(x, 0);                                   /* hdr_flags   */
    bu32(x, 0);                                   /* hdr_counters*/
    uint8_t d[40] = {0};
    size_t dl = strlen(desc); if (dl > 40) { dl = 40; }
    memcpy(d, desc, dl);
    bput(x, d, 40);                               /* description */
    bu32(x, flags);                               /* flags       */
    bi32(x, num);                                 /* num_entries */
    bi32(x, num);                                 /* max_entries */
    bi32(x, 0);                                   /* ptr         */
}
static void put_op44(buf *x, int32_t type, const uint8_t ot[8], const int32_t ov[8])
{
    bi32(x, type);
    for (int j = 0; j < 8; j++) { bu8(x, ot ? ot[j] : 0); }
    for (int j = 0; j < 8; j++) { bi32(x, ov ? ov[j] : 0); }
}
static void put_entry(buf *x, int32_t ct, int32_t tt, const uint8_t *tot,
                      const int32_t *tov)
{
    put_op44(x, ct, NULL, NULL);                  /* condition   */
    put_op44(x, tt, tot, tov);                    /* then-action */
    put_op44(x, 0, NULL, NULL);                   /* else: DoNothing */
}

/* Script 1000: entry[0] harmless, entry[1] = True -> Dialog(4) with SVT_NUMBER
 * operands {dlg=7, line=10} (the §12 door-trap operand shape). */
static void build_scr_1000(buf *x)
{
    uint8_t num_tag[8] = { SVT_NUMBER, 0 };
    int32_t dlg_ops[8] = { 7, 10, 0 };
    put_prefix(x, "alpha", 0, 2);
    put_entry(x, SCT_TRUE, SAT_DO_NOTHING, NULL, NULL);
    put_entry(x, SCT_TRUE, SAT_DIALOG, num_tag, dlg_ops);
}

/* Invented 5-line dialogue for .dlg number 7 (nums 10..50, SA-07 line shape). */
static const char *const DLG7 =
    "{10}{Halt! The bridge is closed.}{}{0}{}{0}{}\n"
    "{20}{I mean no harm - let me pass.}{}{1}{}{40}{}\n"
    "{30}{Surely a toll covers me?}{1}{8}{}{50}{}\n"
    "{40}{Hmph. Be quick about it.}{}{0}{}{0}{}\n"
    "{50}{...very well. Cross, then.}{}{0}{}{0}{}\n";
static const char *const DLG42 = "{1}{Hello.}{}{0}{}{5}{}\n";

/* --- invented loose-file install ------------------------------------------- */
static char iroot[128];
static const char *const SCR_FILES[] = {
    "01000 - alpha.scr",   /* 1000: valid, 2 entries, Dialog action        */
    "1001.scr",            /* 1001: valid, header only                    */
    "0999 - dup a.scr",    /* 999:  duplicate number                      */
    "999 - dup b.scr",     /* 999:  duplicate number                      */
    "0500 - corrupt.scr",  /* 500:  truncated -> parse fails, never cached*/
    "notes.scr",           /*      no number in the basename              */
};
static const char *const DLG_FILES[] = {
    "0007 - guard.dlg",    /* 7:  five invented entries                   */
    "42.dlg",              /* 42: one invented entry                      */
};

static void write_file(const char *dir, const char *name, const void *p, size_t n)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    EXPECT(f != NULL);
    if (!f) { return; }
    EXPECT(fwrite(p, 1, n, f) == n);
    fclose(f);
}

static void make_install(void)
{
    char data[160];
    snprintf(data, sizeof data, "%s/data", iroot);
    EXPECT(mkdir(data, 0777) == 0);   /* iroot itself exists via mkdtemp */

    buf s1000 = {0}; build_scr_1000(&s1000);
    write_file(data, SCR_FILES[0], s1000.b, s1000.n);
    free(s1000.b);

    buf s1001 = {0}; put_prefix(&s1001, "empty", 0, 0);
    write_file(data, SCR_FILES[1], s1001.b, s1001.n);
    free(s1001.b);

    buf sdup = {0}; put_prefix(&sdup, "dup", 0, 0);
    write_file(data, SCR_FILES[2], sdup.b, sdup.n);
    write_file(data, SCR_FILES[3], sdup.b, sdup.n);
    free(sdup.b);

    write_file(data, SCR_FILES[4], "\0\0\0\0truncated", 13);  /* parse fails */

    write_file(data, SCR_FILES[5], "not a script", 12);

    write_file(data, DLG_FILES[0], DLG7, strlen(DLG7));
    write_file(data, DLG_FILES[1], DLG42, strlen(DLG42));
}

/* --- t1: asset number from a VFS path (pure string work) -------------------- */
static void t_id_from_path(void)
{
    int32_t id = -1;
    EXPECT(arc_scr_asset_id_from_path("1000.scr", &id) == 1 && id == 1000);
    id = -1;
    EXPECT(arc_scr_asset_id_from_path("scr\\01000 - name.scr", &id) == 1 && id == 1000);
    id = -1;
    EXPECT(arc_scr_asset_id_from_path("dlg/00042 - x.dlg", &id) == 1 && id == 42);
    id = -1;
    EXPECT(arc_scr_asset_id_from_path(" SCR_77 - guard.scr", &id) == 1 && id == 77);
    id = -1;
    EXPECT(arc_scr_asset_id_from_path("notes.scr", &id) == 0);
    EXPECT(arc_scr_asset_id_from_path("-5.scr", &id) == 0);          /* no digits */
    EXPECT(arc_scr_asset_id_from_path("99999999999.scr", &id) == 0); /* overflows */
    EXPECT(arc_scr_asset_id_from_path(NULL, &id) == 0);
    EXPECT(arc_scr_asset_id_from_path("7.scr", NULL) == 0);
    EXPECT(arc_scrvfs_strerror(ARC_SCRVFS_ENOENT) != NULL);
}

/* --- t2: number -> path index shape ---------------------------------------- */
static void t_index(arc_vfs *v)
{
    arc_asset_index *sx = arc_asset_index_new(v, "*.scr");
    EXPECT(sx != NULL);
    EXPECT(arc_asset_index_count(sx) == 4);          /* 500 999 1000 1001     */
    EXPECT(arc_asset_index_no_number(sx) == 1);      /* notes.scr             */
    EXPECT(arc_asset_index_duplicates(sx) == 1);     /* 999 claimed twice     */
    EXPECT(arc_asset_index_has(sx, 999) && arc_asset_index_has(sx, 1000));
    EXPECT(!arc_asset_index_has(sx, 555));
    EXPECT(arc_asset_index_number_at(sx, 0) == 500);
    EXPECT(arc_asset_index_number_at(sx, 1) == 999);
    EXPECT(arc_asset_index_number_at(sx, 2) == 1000);
    EXPECT(arc_asset_index_number_at(sx, 3) == 1001);
    EXPECT(arc_asset_index_number_at(sx, 4) == 0);   /* out of range          */
    arc_asset_index_free(sx);

    arc_asset_index *dx = arc_asset_index_new(v, "*.dlg");
    EXPECT(dx != NULL);
    EXPECT(arc_asset_index_count(dx) == 2);          /* 7, 42                 */
    EXPECT(arc_asset_index_no_number(dx) == 0);
    EXPECT(arc_asset_index_number_at(dx, 0) == 7 && arc_asset_index_number_at(dx, 1) == 42);
    arc_asset_index_free(dx);

    EXPECT(arc_asset_index_new(NULL, "*.scr") == NULL);
    EXPECT(arc_asset_index_count(NULL) == 0);
}

/* --- t3: scr store — fetch/LRU/ENOENT/LOAD_FAIL + aggregate stats ----------- */
static void t_scr_store(arc_vfs *v, arc_cache *cache)
{
    arc_scr_store *st = arc_scr_store_new(v, cache);
    EXPECT(st != NULL);
    EXPECT(arc_scr_store_indexed(st) == 4);
    EXPECT(arc_scr_store_number_at(st, 2) == 1000);

    arc_cache_entry *e = NULL;
    /* ENOENT before any load attempt: nothing decoded, nothing cached. */
    EXPECT(arc_scr_store_fetch(st, 555, &e) == ARC_SCRVFS_ENOENT && e == NULL);

    /* Miss -> decode -> parsed table pinned under the SCRIPT tag. */
    EXPECT(arc_scr_store_fetch(st, 1000, &e) == ARC_SCRVFS_OK && e != NULL);
    EXPECT(arc_cache_entry_tag(e) == ARC_CACHE_TAG_SCRIPT);
    const arc_scr *s = arc_scr_store_script(e);
    EXPECT(s != NULL);
    EXPECT(arc_scr_num_entries(s) == 2);
    EXPECT(strcmp(arc_scr_description(s), "alpha") == 0);
    arc_scr_entry ent;
    EXPECT(arc_scr_entry_at(s, 1, &ent) == ARC_SCR_OK);
    EXPECT(ent.then_act.type == SAT_DIALOG);
    arc_scr_store_release(st, e);

    /* Second fetch is served by the shared LRU (hit, no reload). */
    EXPECT(arc_scr_store_fetch(st, 1000, &e) == ARC_SCRVFS_OK && e != NULL);
    arc_scr_store_release(st, e);
    arc_cache_stats cs;
    arc_cache_get_stats(cache, &cs);
    EXPECT(cs.by_tag[ARC_CACHE_TAG_SCRIPT].misses == 1);
    EXPECT(cs.by_tag[ARC_CACHE_TAG_SCRIPT].hits == 1);
    EXPECT(cs.by_tag[ARC_CACHE_TAG_SCRIPT].count == 1);

    /* Corrupt script: parse fails, LOAD_FAIL, and nothing is cached for it. */
    arc_cache_key k500 = { 500, 0 };
    EXPECT(!arc_cache_contains_tagged(cache, ARC_CACHE_TAG_SCRIPT, k500));
    EXPECT(arc_scr_store_fetch(st, 500, &e) == ARC_SCRVFS_LOAD_FAIL && e == NULL);
    EXPECT(!arc_cache_contains_tagged(cache, ARC_CACHE_TAG_SCRIPT, k500));

    arc_scr_store_stats ss;
    arc_scr_store_get_stats(st, &ss);
    EXPECT(ss.fetches == 4 && ss.ok == 2 && ss.enoent == 1 && ss.load_fails == 1);
    EXPECT(ss.indexed == 4 && ss.no_number == 1 && ss.duplicates == 1);

    /* NULL-safety: no store, no crash. */
    EXPECT(arc_scr_store_fetch(NULL, 1000, &e) == ARC_SCRVFS_EINVAL);
    arc_scr_store_free(NULL);
    arc_scr_store_release(NULL, NULL);

    /* The cache owns the parsed tables; freeing the store frees only the
     * index, so the resident entry survives for t5's refetch. */
    arc_scr_store_free(st);
}

/* --- t4: dlg store + the Dialog(4) bridge counters -------------------------- */
static void t_dlg_store(arc_vfs *v, arc_cache *cache)
{
    arc_dlg_store *st = arc_dlg_store_new(v, cache);
    EXPECT(st != NULL);
    EXPECT(arc_dlg_store_indexed(st) == 2);

    arc_cache_entry *e = NULL;
    EXPECT(arc_dlg_store_fetch(st, 7, &e) == ARC_SCRVFS_OK && e != NULL);
    EXPECT(arc_cache_entry_tag(e) == ARC_CACHE_TAG_DIALOG);   /* own tag space */
    const arc_dlg *d = arc_dlg_store_dialog(e);
    EXPECT(d != NULL && arc_dlg_count(d) == 5 && arc_dlg_find(d, 10) != NULL);
    arc_dlg_store_release(st, e);

    EXPECT(arc_dlg_store_fetch(st, 8, &e) == ARC_SCRVFS_ENOENT && e == NULL);

    /* The bridge IS the host callback (D-054): same struct for census, demo
     * and test; nothing is pinned between calls. */
    arc_dlg_bridge b;
    arc_dlg_bridge_init(&b, st);
    arc_dlg_bridge_dialog_start(&b, 7, 10, 42, 7);   /* entry 10 exists */
    EXPECT(b.requests == 1 && b.resolved == 1 && b.start_line_hits == 1);
    EXPECT(b.start_line_misses == 0 && b.last_entries == 5);
    arc_dlg_bridge_dialog_start(&b, 7, 99, 42, 7);   /* line absent */
    EXPECT(b.requests == 2 && b.start_line_misses == 1);
    arc_dlg_bridge_dialog_start(&b, 8, 0, 42, 7);    /* no .dlg 8 */
    EXPECT(b.unresolved == 1);
    arc_dlg_bridge_dialog_start(NULL, 7, 10, 0, 0);  /* NULL bridge: no crash */

    /* A pure mock host needs no assets at all: NULL store => unresolved. */
    arc_dlg_bridge mock;
    arc_dlg_bridge_init(&mock, NULL);
    arc_dlg_bridge_dialog_start(&mock, 7, 10, 0, 0);
    EXPECT(mock.requests == 1 && mock.unresolved == 1 && mock.resolved == 0);

    arc_dlg_store_free(st);
}

/* --- t5: end-to-end — VM fires Dialog(4), the bridge resolves via VFS+LRU --- */
static void t_vm_bridge(arc_vfs *v, arc_cache *cache)
{
    arc_scr_store *sstore = arc_scr_store_new(v, cache);
    arc_dlg_store *dstore = arc_dlg_store_new(v, cache);
    EXPECT(sstore && dstore);

    arc_cache_entry *e = NULL;
    EXPECT(arc_scr_store_fetch(sstore, 1000, &e) == ARC_SCRVFS_OK);
    const arc_scr *s = arc_scr_store_script(e);
    EXPECT(s != NULL);

    arc_dlg_bridge b;
    arc_dlg_bridge_init(&b, dstore);
    arc_vm_host host;
    memset(&host, 0, sizeof host);
    host.user = &b;
    host.dialog_start = arc_dlg_bridge_dialog_start;   /* the D-054 hook */

    arc_vm vm;
    arc_vm_init(&vm, s, &host);
    arc_vm_result r = arc_vm_fire(&vm, SAP_USE, 42 /*triggerer*/, 7 /*attachee*/);
    (void)r;
    EXPECT(b.requests == 1 && b.resolved == 1 && b.start_line_hits == 1);
    EXPECT(b.last_entries == 5 && b.load_fails == 0);

    /* Shared-budget accounting saw both decoded-asset kinds (§11). */
    arc_cache_stats cs;
    arc_cache_get_stats(cache, &cs);
    EXPECT(cs.by_tag[ARC_CACHE_TAG_SCRIPT].count >= 1);
    EXPECT(cs.by_tag[ARC_CACHE_TAG_DIALOG].count >= 1);
    EXPECT(cs.by_tag[ARC_CACHE_TAG_ART].count == 0);   /* untouched tag */

    arc_scr_store_release(sstore, e);
    arc_scr_store_free(sstore);
    arc_dlg_store_free(dstore);
}

static void cleanup(void)
{
    char p[256];
    for (size_t i = 0; i < sizeof SCR_FILES / sizeof *SCR_FILES; i++) {
        snprintf(p, sizeof p, "%s/data/%s", iroot, SCR_FILES[i]);
        unlink(p);
    }
    for (size_t i = 0; i < sizeof DLG_FILES / sizeof *DLG_FILES; i++) {
        snprintf(p, sizeof p, "%s/data/%s", iroot, DLG_FILES[i]);
        unlink(p);
    }
    snprintf(p, sizeof p, "%s/data", iroot);
    rmdir(p);
    rmdir(iroot);
}

int main(void)
{
    snprintf(iroot, sizeof iroot, "/tmp/arcscrvfs_test_XXXXXX");
    if (!mkdtemp(iroot)) { perror("mkdtemp"); return 1; }
    make_install();

    char err[256];
    arc_vfs *v = arc_vfs_open(iroot, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { cleanup(); return 1; }

    t_id_from_path();
    t_index(v);

    arc_cache *cache = arc_cache_new(ARC_CACHE_DEFAULT_BUDGET, NULL);
    EXPECT(cache != NULL);
    if (cache) {
        t_scr_store(v, cache);   /* leaks nothing; store freed in t5's shape */
        t_dlg_store(v, cache);
        t_vm_bridge(v, cache);
        arc_cache_free(cache);
    }
    arc_vfs_close(v);
    cleanup();

    if (fails) { printf("scrvfs: %d FAILURES\n", fails); return 1; }
    printf("scrvfs: all ok\n");
    return 0;
}
