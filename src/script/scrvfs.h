/* SPDX-License-Identifier: GPL-3.0-or-later */
/* VFS-backed script/dialog assets: load-by-number through the VFS + the generic
 * decoded-asset LRU (B-065d partial slice; SA-06 §11, D-047/D-054/D-075).
 *
 * The pure `arcscript` library (`scr.{c,h}`/`dlg.{c,h}`/`vm.{c,h}`) links only
 * libc and knows nothing about files — the reader gets a buffer in, the VM gets
 * a parsed table. This layer is the engine-side glue the D-054 contract left
 * open: it addresses `.scr`/`.dlg` assets by NUMBER (never by filename; the
 * on-disk name is an SA-20/editor concern) by
 *
 *   1. building a number -> resolved VFS path index once from a case-insensitive
 *      `*.scr` / `*.dlg` enumeration (the basename's leading run of digits is
 *      the number; SA-06 §15 S1e is "narrowed, not closed" — census check 7 saw
 *      0 of 108 attached script_ids miss a `.scr` under this convention, so it
 *      stays a *candidate* naming rule, never a hard-coded path);
 *   2. decoding ON DEMAND (VFS -> inflate -> parse) and caching the PARSED
 *      table in the shared `arc_cache` under the script/dialog number as key
 *      (§11: "never preload the whole script set", "account for them in the
 *      same budget").
 *
 * `arc_dlg_bridge` is the concrete `arc_vm_host.dialog_start` callback: the
 * `Dialog(4)` action's `.dlg` number/start line arrive through the ordinary
 * host interface (the VM is unchanged, so every host callback stays
 * headless-mockable per D-054) and the bridge resolves the conversation table
 * through the VFS + the same LRU. It keeps nothing pinned, returns nothing and
 * emits aggregate counters only — no text, bytes or operand values (LEGAL §3).
 *
 * Determinism (D-025/D-026): integer-only, no float, no wall clock; the index
 * is built in the VFS's sorted enumeration order, so duplicate numbers resolve
 * to the same path on every run and every architecture. */
#ifndef ARCPORT_SCRIPT_SCRVFS_H
#define ARCPORT_SCRIPT_SCRVFS_H

#include <stddef.h>
#include <stdint.h>

#include "core/artcache.h"
#include "script/dlg.h"
#include "script/scr.h"
#include "script/vm.h"
#include "vfs/vfs.h"

/* Return codes (shared shape with scr.h/dlg.h: negative is an error). */
enum {
    ARC_SCRVFS_OK        =  0,
    ARC_SCRVFS_ENOENT    = -1,  /* number not present in the built index      */
    ARC_SCRVFS_LOAD_FAIL = -2,  /* VFS read or parse failed (not cached)      */
    ARC_SCRVFS_EINVAL    = -3,  /* NULL / bad argument                        */
    ARC_SCRVFS_ENOMEM    = -4,  /* allocation failed                          */
};
const char *arc_scrvfs_strerror(int code);

/* Parse the asset NUMBER from a VFS path's basename: the first run of decimal
 * digits after an optional `scr`/`scr_`/`scr-` prefix and leading spaces
 * (`scr\01000 - name.scr` -> 1000, `dlg/00042 - x.dlg` -> 42). Returns 1 and
 * sets *out_id on success, 0 when the basename carries no number (negative or
 * overflowing values included). Pure string work, no VFS access. */
int arc_scr_asset_id_from_path(const char *path, int32_t *out_id);

/* --- number -> resolved VFS path index ------------------------------------ */
typedef struct arc_asset_index arc_asset_index;

/* Build the index over every resolved path matching `glob` (case-insensitive,
 * `*`/`?`, e.g. "*.scr"). The VFS is borrowed and must outlive the index.
 * Returns NULL on allocation failure. */
arc_asset_index *arc_asset_index_new(arc_vfs *vfs, const char *glob);
void             arc_asset_index_free(arc_asset_index *ix);

size_t  arc_asset_index_count(const arc_asset_index *ix);       /* distinct numbers */
size_t  arc_asset_index_no_number(const arc_asset_index *ix);   /* paths w/o a number */
size_t  arc_asset_index_duplicates(const arc_asset_index *ix);  /* numbers claimed twice+ */
int     arc_asset_index_has(const arc_asset_index *ix, int32_t number);
/* Number of the i-th indexed entry (0 <= i < count), ascending. */
int32_t arc_asset_index_number_at(const arc_asset_index *ix, size_t i);

/* --- parsed-asset stores (VFS + shared LRU) -------------------------------- */
typedef struct arc_scr_store arc_scr_store;
typedef struct arc_dlg_store arc_dlg_store;

/* Create a store over `vfs` using the SHARED `cache` (both borrowed; the engine
 * owns one cache for every decoded-asset kind, D-034/D-075). Registers this
 * store's tag destructor (ARC_CACHE_TAG_SCRIPT / ARC_CACHE_TAG_DIALOG) on the
 * cache. Returns NULL on allocation/index failure. */
arc_scr_store *arc_scr_store_new(arc_vfs *vfs, arc_cache *cache);
arc_dlg_store *arc_dlg_store_new(arc_vfs *vfs, arc_cache *cache);
void           arc_scr_store_free(arc_scr_store *st);
void           arc_dlg_store_free(arc_dlg_store *st);

/* Load the asset with `number` by number: index lookup, then a cache acquire
 * (decode only on a miss, keyed by the number). On ARC_SCRVFS_OK *out holds a
 * PINNED handle; release it with exactly one *_store_release(). A miss in the
 * index is ENOENT; a failed read/parse is LOAD_FAIL (nothing is cached). */
int arc_scr_store_fetch(arc_scr_store *st, int32_t number, arc_cache_entry **out);
int arc_dlg_store_fetch(arc_dlg_store *st, int32_t number, arc_cache_entry **out);
void arc_scr_store_release(arc_scr_store *st, arc_cache_entry *e);
void arc_dlg_store_release(arc_dlg_store *st, arc_cache_entry *e);

/* Borrowed parsed table of a held handle (NULL-safe). */
const arc_scr *arc_scr_store_script(const arc_cache_entry *e);
const arc_dlg *arc_dlg_store_dialog(const arc_cache_entry *e);

/* Index shape + fetch outcome counters (aggregate only). */
typedef struct {
    uint64_t fetches;      /* fetch() calls                              */
    uint64_t ok;           /* returned a pinned handle                   */
    uint64_t enoent;       /* number absent from the index               */
    uint64_t load_fails;   /* VFS read / parse failed                    */
    size_t   indexed;      /* distinct numbers found                     */
    size_t   no_number;    /* matching paths whose basename has no number */
    size_t   duplicates;   /* numbers claimed by more than one path      */
} arc_scr_store_stats;

void arc_scr_store_get_stats(const arc_scr_store *st, arc_scr_store_stats *out);
void arc_dlg_store_get_stats(const arc_dlg_store *st, arc_scr_store_stats *out);

size_t  arc_scr_store_indexed(const arc_scr_store *st);
size_t  arc_dlg_store_indexed(const arc_dlg_store *st);
int32_t arc_scr_store_number_at(const arc_scr_store *st, size_t i);
int32_t arc_dlg_store_number_at(const arc_dlg_store *st, size_t i);

/* --- Dialog(4) -> .dlg bridge (the D-054 host callback) -------------------- */
/* Install `arc_dlg_bridge_dialog_start` as host->dialog_start with
 * host->user == the bridge. The bridge keeps nothing pinned and records
 * aggregate counters only, so the same struct serves the census, a demo and a
 * unit test; with store == NULL every request counts as unresolved (a pure
 * mock host needs no assets at all). */
typedef struct {
    arc_dlg_store *store;            /* borrowed; may be NULL                */
    uint64_t       requests;         /* Dialog(4) callbacks invoked          */
    uint64_t       resolved;         /* .dlg found + parsed                  */
    uint64_t       unresolved;       /* no .dlg for that number              */
    uint64_t       load_fails;       /* VFS read / parse failure             */
    uint64_t       start_line_hits;  /* entry with num == line exists        */
    uint64_t       start_line_misses;/* resolved, but that line is absent    */
    size_t         last_entries;     /* entry count of the last resolved .dlg*/
} arc_dlg_bridge;

void arc_dlg_bridge_init(arc_dlg_bridge *b, arc_dlg_store *store);
/* The host callback: arc_vm_host.dialog_start with user == `b`. */
void arc_dlg_bridge_dialog_start(void *user, int32_t dlg, int32_t line,
                                 int32_t triggerer, int32_t attachee);

#endif /* ARCPORT_SCRIPT_SCRVFS_H */
