/* SPDX-License-Identifier: GPL-3.0-or-later */
/* VFS-backed script/dialog asset loading (B-065d partial slice, SA-06 §11).
 * See script/scrvfs.h for the contract; this file is libc + VFS + the shared
 * decoded-asset LRU, integer-only (D-026). */
#include "script/scrvfs.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- small helpers --------------------------------------------------------- */
const char *arc_scrvfs_strerror(int code)
{
    switch (code) {
    case ARC_SCRVFS_OK:        return "ok";
    case ARC_SCRVFS_ENOENT:    return "not in the asset index";
    case ARC_SCRVFS_LOAD_FAIL: return "load failed";
    case ARC_SCRVFS_EINVAL:    return "invalid argument";
    case ARC_SCRVFS_ENOMEM:    return "out of memory";
    default:                   return "unknown error";
    }
}

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) { memcpy(p, s, n); }
    return p;
}

int arc_scr_asset_id_from_path(const char *path, int32_t *out_id)
{
    if (!path || !out_id) { return 0; }
    const char *b = strrchr(path, '\\');
    const char *b2 = strrchr(path, '/');
    if (b2 && (!b || b2 > b)) { b = b2; }
    b = b ? b + 1 : path;

    while (*b == ' ') { b++; }
    if (!isdigit((unsigned char)*b)) {
        /* Tolerate the `scr`/`scr_`/`scr-` basename prefix some tools use. */
        if (*b == 's' || *b == 'S') {
            const char *p = b + 1;
            if (*p == 'c' || *p == 'C') { p++; }
            if (*p == 'r' || *p == 'R') { p++; }
            if (*p == '_' || *p == '-') { p++; }
            if (isdigit((unsigned char)*p)) { b = p; }
        }
    }
    if (!isdigit((unsigned char)*b)) { return 0; }
    char *end = NULL;
    errno = 0;
    long val = strtol(b, &end, 10);
    if (errno != 0 || end == b || val < 0 || val > INT32_MAX) { return 0; }
    *out_id = (int32_t)val;
    return 1;
}

/* --- number -> resolved VFS path index ------------------------------------ */
typedef struct {
    int32_t number;
    char   *path;   /* owned copy of the resolved VFS path */
} arc_asset_id_rec;

struct arc_asset_index {
    arc_asset_id_rec *items;    /* deduped, ascending by number */
    size_t            count, cap;
    size_t            no_number;
    size_t            duplicates;
    int               failed;
};

static int idx_add_cb(const char *path, void *user)
{
    arc_asset_index *ix = user;
    int32_t num = 0;
    if (!arc_scr_asset_id_from_path(path, &num)) {
        ix->no_number++;
        return 0;
    }
    if (ix->count == ix->cap) {
        size_t cap = ix->cap ? ix->cap * 2 : 32;
        arc_asset_id_rec *p = realloc(ix->items, cap * sizeof *p);
        if (!p) { ix->failed = 1; return 1; }
        ix->items = p;
        ix->cap = cap;
    }
    char *copy = dup_str(path);
    if (!copy) { ix->failed = 1; return 1; }
    ix->items[ix->count].number = num;
    ix->items[ix->count].path = copy;
    ix->count++;
    return 0;
}

/* Order by number, then by path so a duplicate number always resolves to the
 * SAME path (the VFS enumerates sorted; this keeps it true if that changes). */
static int idx_cmp(const void *a, const void *b)
{
    const arc_asset_id_rec *ra = a, *rb = b;
    if (ra->number != rb->number) { return ra->number < rb->number ? -1 : 1; }
    return strcmp(ra->path, rb->path);
}

arc_asset_index *arc_asset_index_new(arc_vfs *vfs, const char *glob)
{
    if (!vfs || !glob) { return NULL; }
    arc_asset_index *ix = calloc(1, sizeof *ix);
    if (!ix) { return NULL; }
    if (arc_vfs_enumerate(vfs, glob, idx_add_cb, ix) != 0 || ix->failed) {
        arc_asset_index_free(ix);
        return NULL;
    }
    if (ix->count > 1) { qsort(ix->items, ix->count, sizeof *ix->items, idx_cmp); }
    /* Compact duplicates: keep the first (path-ordered) claim per number. */
    size_t w = 0;
    for (size_t i = 0; i < ix->count; i++) {
        if (w > 0 && ix->items[w - 1].number == ix->items[i].number) {
            free(ix->items[i].path);
            ix->duplicates++;
            continue;
        }
        ix->items[w++] = ix->items[i];
    }
    ix->count = w;
    return ix;
}

void arc_asset_index_free(arc_asset_index *ix)
{
    if (!ix) { return; }
    for (size_t i = 0; i < ix->count; i++) { free(ix->items[i].path); }
    free(ix->items);
    free(ix);
}

size_t arc_asset_index_count(const arc_asset_index *ix)
{
    return ix ? ix->count : 0;
}

size_t arc_asset_index_no_number(const arc_asset_index *ix)
{
    return ix ? ix->no_number : 0;
}

size_t arc_asset_index_duplicates(const arc_asset_index *ix)
{
    return ix ? ix->duplicates : 0;
}

/* First record with `number`, or NULL (binary search). */
static const arc_asset_id_rec *idx_find(const arc_asset_index *ix, int32_t number)
{
    if (!ix) { return NULL; }
    size_t lo = 0, hi = ix->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ix->items[mid].number < number)      { lo = mid + 1; }
        else if (ix->items[mid].number > number) { hi = mid; }
        else                                     { return &ix->items[mid]; }
    }
    return NULL;
}

int arc_asset_index_has(const arc_asset_index *ix, int32_t number)
{
    return idx_find(ix, number) != NULL;
}

int32_t arc_asset_index_number_at(const arc_asset_index *ix, size_t i)
{
    if (!ix || i >= ix->count) { return 0; }
    return ix->items[i].number;
}

/* --- parsed-asset stores (VFS + shared LRU) -------------------------------- */
typedef struct {
    arc_vfs         *vfs;    /* borrowed */
    arc_cache       *cache;  /* borrowed */
    arc_asset_index *index;  /* owned    */
    uint32_t         tag;    /* ARC_CACHE_TAG_SCRIPT / ARC_CACHE_TAG_DIALOG */
    arc_scr_store_stats stats;
} asset_store;

struct arc_scr_store { asset_store base; };
struct arc_dlg_store { asset_store base; };

static void scr_value_free(void *p) { arc_scr_free((arc_scr *)p); }
static void dlg_value_free(void *p) { arc_dlg_free((arc_dlg *)p); }

/* Decode callback (arc_cache_loader): key.id is the asset number. Runs only on
 * a cache miss, resolves the number through the index, reads + parses, and
 * hands the parsed table (and its accounting size) to the cache. */
static int asset_loader(arc_cache_key key, void *user, void **out_data,
                        size_t *out_size)
{
    asset_store *st = user;
    const arc_asset_id_rec *rec = idx_find(st->index, (int32_t)(uint32_t)key.id);
    if (!rec) { return 1; }

    size_t len = 0;
    char err[256];
    void *buf = arc_vfs_read(st->vfs, rec->path, &len, err, sizeof err);
    if (!buf) { return 1; }

    if (st->tag == ARC_CACHE_TAG_SCRIPT) {
        arc_scr *s = NULL;
        int rc = arc_scr_parse(buf, len, &s);
        free(buf);
        if (rc != ARC_SCR_OK) { return 1; }
        *out_data = s;
        *out_size = arc_scr_total(s);        /* >= ARC_SCR_PREFIX_BYTES */
    } else {
        arc_dlg *d = NULL;
        int rc = arc_dlg_parse((const char *)buf, len, &d);
        free(buf);
        if (rc != ARC_DLG_OK) { return 1; }
        *out_data = d;
        *out_size = len ? len : 1;           /* cache requires a non-zero blob */
    }
    return 0;
}

static int store_init(asset_store *st, arc_vfs *vfs, arc_cache *cache,
                      uint32_t tag, const char *glob)
{
    if (!st || !vfs || !cache) { return ARC_SCRVFS_EINVAL; }
    memset(st, 0, sizeof *st);
    st->vfs = vfs;
    st->cache = cache;
    st->tag = tag;
    st->index = arc_asset_index_new(vfs, glob);
    if (!st->index) { return ARC_SCRVFS_ENOMEM; }
    arc_cache_set_tag_free(cache, tag,
                           tag == ARC_CACHE_TAG_SCRIPT ? scr_value_free
                                                       : dlg_value_free);
    return ARC_SCRVFS_OK;
}

static void store_free(asset_store *st)
{
    if (!st) { return; }
    arc_asset_index_free(st->index);
    st->index = NULL;
}

static int store_fetch(asset_store *st, int32_t number, arc_cache_entry **out)
{
    if (!st || !out) { return ARC_SCRVFS_EINVAL; }
    *out = NULL;
    st->stats.fetches++;
    if (!arc_asset_index_has(st->index, number)) {
        st->stats.enoent++;
        return ARC_SCRVFS_ENOENT;
    }
    arc_cache_key key = { (uint64_t)(uint32_t)number, 0 };
    arc_cache_entry *e = arc_cache_acquire_tagged(st->cache, st->tag, key,
                                                  asset_loader, st);
    if (!e) {
        st->stats.load_fails++;
        return ARC_SCRVFS_LOAD_FAIL;
    }
    st->stats.ok++;
    *out = e;
    return ARC_SCRVFS_OK;
}

static void store_release(asset_store *st, arc_cache_entry *e)
{
    if (st && e) { arc_cache_release(st->cache, e); }
}

static void store_stats(const asset_store *st, arc_scr_store_stats *out)
{
    if (!out) { return; }
    memset(out, 0, sizeof *out);
    if (!st) { return; }
    *out = st->stats;
    out->indexed    = arc_asset_index_count(st->index);
    out->no_number  = arc_asset_index_no_number(st->index);
    out->duplicates = arc_asset_index_duplicates(st->index);
}

static size_t store_indexed(const asset_store *st)
{
    return st ? arc_asset_index_count(st->index) : 0;
}

static int32_t store_number_at(const asset_store *st, size_t i)
{
    return st ? arc_asset_index_number_at(st->index, i) : 0;
}

arc_scr_store *arc_scr_store_new(arc_vfs *vfs, arc_cache *cache)
{
    struct arc_scr_store *st = calloc(1, sizeof *st);
    if (!st) { return NULL; }
    if (store_init(&st->base, vfs, cache, ARC_CACHE_TAG_SCRIPT, "*.scr")
        != ARC_SCRVFS_OK) {
        free(st);
        return NULL;
    }
    return st;
}

arc_dlg_store *arc_dlg_store_new(arc_vfs *vfs, arc_cache *cache)
{
    struct arc_dlg_store *st = calloc(1, sizeof *st);
    if (!st) { return NULL; }
    if (store_init(&st->base, vfs, cache, ARC_CACHE_TAG_DIALOG, "*.dlg")
        != ARC_SCRVFS_OK) {
        free(st);
        return NULL;
    }
    return st;
}

void arc_scr_store_free(arc_scr_store *st)
{
    if (!st) { return; }
    store_free(&st->base);
    free(st);
}

void arc_dlg_store_free(arc_dlg_store *st)
{
    if (!st) { return; }
    store_free(&st->base);
    free(st);
}

int arc_scr_store_fetch(arc_scr_store *st, int32_t number, arc_cache_entry **out)
{
    return store_fetch(st ? &st->base : NULL, number, out);
}

int arc_dlg_store_fetch(arc_dlg_store *st, int32_t number, arc_cache_entry **out)
{
    return store_fetch(st ? &st->base : NULL, number, out);
}

void arc_scr_store_release(arc_scr_store *st, arc_cache_entry *e)
{
    store_release(st ? &st->base : NULL, e);
}

void arc_dlg_store_release(arc_dlg_store *st, arc_cache_entry *e)
{
    store_release(st ? &st->base : NULL, e);
}

const arc_scr *arc_scr_store_script(const arc_cache_entry *e)
{
    return e ? (const arc_scr *)arc_cache_data(e, NULL) : NULL;
}

const arc_dlg *arc_dlg_store_dialog(const arc_cache_entry *e)
{
    return e ? (const arc_dlg *)arc_cache_data(e, NULL) : NULL;
}

void arc_scr_store_get_stats(const arc_scr_store *st, arc_scr_store_stats *out)
{
    store_stats(st ? &st->base : NULL, out);
}

void arc_dlg_store_get_stats(const arc_dlg_store *st, arc_scr_store_stats *out)
{
    store_stats(st ? &st->base : NULL, out);
}

size_t arc_scr_store_indexed(const arc_scr_store *st)
{
    return store_indexed(st ? &st->base : NULL);
}

size_t arc_dlg_store_indexed(const arc_dlg_store *st)
{
    return store_indexed(st ? &st->base : NULL);
}

int32_t arc_scr_store_number_at(const arc_scr_store *st, size_t i)
{
    return store_number_at(st ? &st->base : NULL, i);
}

int32_t arc_dlg_store_number_at(const arc_dlg_store *st, size_t i)
{
    return store_number_at(st ? &st->base : NULL, i);
}

/* --- Dialog(4) -> .dlg bridge (the D-054 host callback) -------------------- */
void arc_dlg_bridge_init(arc_dlg_bridge *b, arc_dlg_store *store)
{
    if (!b) { return; }
    memset(b, 0, sizeof *b);
    b->store = store;
}

void arc_dlg_bridge_dialog_start(void *user, int32_t dlg, int32_t line,
                                 int32_t triggerer, int32_t attachee)
{
    arc_dlg_bridge *b = user;
    (void)triggerer;
    (void)attachee;
    if (!b) { return; }
    b->requests++;
    if (!b->store) { b->unresolved++; return; }

    arc_cache_entry *e = NULL;
    int rc = arc_dlg_store_fetch(b->store, dlg, &e);
    if (rc == ARC_SCRVFS_ENOENT) { b->unresolved++; return; }
    if (rc != ARC_SCRVFS_OK)     { b->load_fails++; return; }

    const arc_dlg *d = arc_dlg_store_dialog(e);
    b->resolved++;
    b->last_entries = d ? arc_dlg_count(d) : 0;
    if (d && arc_dlg_find(d, line)) { b->start_line_hits++; }
    else                            { b->start_line_misses++; }
    arc_dlg_store_release(b->store, e);
}
