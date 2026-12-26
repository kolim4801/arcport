/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Virtual file system: overlays DAT/PATCHn archives and loose directories of an
 * Arcanum install into one case-insensitive, backslash-keyed namespace, with
 * the later layer winning (SA-01 §4, docs/spec/vfs-order.md).
 *
 * Nothing but directory tables is read at open time; payloads are inflated
 * lazily by arc_vfs_read(). The active module defaults to "Arcanum" and can be
 * overridden with the ARCPORT_MODULE environment variable. */
#ifndef ARCPORT_VFS_VFS_H
#define ARCPORT_VFS_VFS_H

#include <stddef.h>

#include "vfs/dat.h"

typedef struct arc_vfs arc_vfs;

/* Open every layer under install_dir in spec order. Returns NULL on fatal error
 * (err filled); a layer that is simply absent is skipped, not an error. */
arc_vfs *arc_vfs_open(const char *install_dir, char *err, size_t errlen);
void     arc_vfs_close(arc_vfs *v);

/* Resolve path (case-insensitive, '/' or '\\') to the winning layer. */
int   arc_vfs_exists(arc_vfs *v, const char *path);

/* Read the resolved file into a freshly malloc'd buffer (caller frees).
 * *size_out gets the unpacked size. Returns NULL on error / not found. */
void *arc_vfs_read(arc_vfs *v, const char *path, size_t *size_out,
                   char *err, size_t errlen);

/* Enumerate unique resolved paths in sorted order. If glob != NULL only paths
 * matching it (case-insensitive, '*'/'?') are reported. cb returns nonzero to
 * stop early. Returns 0 on success, nonzero if a temporary allocation failed
 * (no callbacks are delivered in that case). */
typedef int (*arc_vfs_cb)(const char *path, void *user);
int arc_vfs_enumerate(arc_vfs *v, const char *glob, arc_vfs_cb cb, void *user);

/* Stats for the verify tool. */
size_t arc_vfs_file_count(arc_vfs *v);     /* unique resolved paths           */
size_t arc_vfs_index_bytes(arc_vfs *v);    /* total in-memory index footprint */
size_t arc_vfs_layer_count(arc_vfs *v);
size_t arc_vfs_open_failures(arc_vfs *v);  /* recognized archives that failed to open */

/* Compact-index breakdown (B-050/D-048), for `arcport-vfs stats`:
 *   entry_count  = all overlay records, shadowed included (= sum over layers)
 *   arena_bytes  = shared directory prefixes + basenames + loose paths
 *   keys_bytes   = two 32-bit arena offsets per unique key
 *   table_bytes  = open-addressing hash table (slot -> winning record)
 *   records_bytes= the compact per-entry record array
 * file_count (above) is the unique resolved count; index_bytes the retained total. */
size_t arc_vfs_entry_count(arc_vfs *v);
size_t arc_vfs_arena_bytes(arc_vfs *v);
size_t arc_vfs_keys_bytes(arc_vfs *v);
size_t arc_vfs_table_bytes(arc_vfs *v);
size_t arc_vfs_records_bytes(arc_vfs *v);
size_t arc_vfs_layer_entry_count(arc_vfs *v, size_t i); /* records owned by layer i */

/* Iterate every overlay record (shadowed included) so the verify tool can
 * read + inflate every archive entry once, as it did when walking the per-archive
 * tables directly. i in [0, arc_vfs_entry_count). describe fills non-NULL outs:
 * *name = the normalised key (stable until close), *layer_label, *is_loose.
 * Names are materialised lazily and retained (included in index_bytes); describe
 * returns -1 on allocation failure, with *name = NULL.
 * entry_read returns a freshly malloc'd buffer (caller frees), *size_out the
 * unpacked size, or NULL on error (err filled). */
int   arc_vfs_entry_describe(arc_vfs *v, size_t i, const char **name,
                             const char **layer_label, int *is_loose);
void *arc_vfs_entry_read(arc_vfs *v, size_t i, size_t *size_out,
                         char *err, size_t errlen);

/* Summed spec-tolerated anomaly counters across all archive layers (dat_stats):
 * values verify warns about (not rejects); see vfs-order.md §6 V6/V7. */
dat_stats arc_vfs_dat_stats(arc_vfs *v);

/* Access the retained archive handle of an archive layer. Its parsed index is
 * detached during arc_vfs_open (B-050), so dat_count() is 0 and dat_at() NULL;
 * use arc_vfs_entry_*() to enumerate and read entries.
 * Returns NULL for loose-directory layers or out-of-range i. label gets a short
 * description ("root:Arcanum5.dat", "patch:Arcanum.PATCH9", ...) if non-NULL. */
dat_archive *arc_vfs_layer_archive(arc_vfs *v, size_t i, const char **label);
const char  *arc_vfs_layer_label(arc_vfs *v, size_t i);

#endif /* ARCPORT_VFS_VFS_H */
