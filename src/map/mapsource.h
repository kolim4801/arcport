/* SPDX-License-Identifier: GPL-3.0-or-later */
/* File source for the map loader (B-064).
 *
 * The map loader reads the per-map files (map.prp, terrain.tdf, <key>.sec) by
 * VFS key, but it must stay testable with synthetic in-memory fixtures and must
 * not hard-link the VFS into the unit tests. So it reads through a small
 * function-pointer source, exactly like the co-op world hook (arc_coop_world)
 * and the art-cache loader callback: tests supply an in-memory source; the live
 * engine supplies the VFS-backed source (src/map/mapsource_vfs.c). */
#ifndef ARCPORT_MAP_MAPSOURCE_H
#define ARCPORT_MAP_MAPSOURCE_H

#include <stddef.h>

typedef struct {
    void *ctx;
    /* Read the file at backslash-keyed `path` into a freshly malloc'd buffer.
     * On success set *data (caller frees) and *size and return 0; return
     * nonzero (and leave *data NULL) when the file is absent or unreadable. */
    int (*read)(void *ctx, const char *path, void **data, size_t *size);
    /* Optional. Resolve a backslash-keyed glob with '*'/'?' wildcards (e.g.
     * "proto\\000100 - *.pro") to ONE concrete key (the first match) written
     * NUL-terminated into out. Return 0 on a match; 1 if no match; -1 on
     * index/alloc failure (leave out unspecified). May be NULL — then the prototype registry
     * (B-064(c)) cannot locate a .pro by proto number and every such lookup is a
     * DEFINED miss, never a crash. The VFS source supports the canonical prototype-number glob via
     * a lazy index built with one arc_vfs_enumerate call; tests supply an in-memory matcher. */
    int (*resolve)(void *ctx, const char *glob, char *out, size_t outlen);
    /* Optional. Check whether a resource exists at backslash-keyed `path`.
     * Return 1 if present, 0 if absent, or -1 if check failed. May be NULL
     * (unknown presence; caller treats read failure as absent/ENOENT). */
    int (*exists)(void *ctx, const char *path);
    /* Optional. Hint to asynchronously pre-read backslash-keyed `path` off the
     * main thread. Must be non-blocking; NULL disables background prefetch. */
    void (*prefetch)(void *ctx, const char *path);
} arc_map_source;

#endif /* ARCPORT_MAP_MAPSOURCE_H */
