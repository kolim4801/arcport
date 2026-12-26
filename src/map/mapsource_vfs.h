/* SPDX-License-Identifier: GPL-3.0-or-later */
/* VFS-backed arc_map_source: the live engine's bridge from the map loader to
 * the overlaid DAT/PATCHn namespace (SA-01). Kept in its own translation unit
 * (and its own CMake library, arcmap_vfs) so the pure arcmap loader + its unit
 * tests never link the VFS. */
#ifndef ARCPORT_MAP_MAPSOURCE_VFS_H
#define ARCPORT_MAP_MAPSOURCE_VFS_H

#include "map/mapsource.h"
#include "vfs/vfs.h"

/* An arc_map_source that reads through `v` (which must outlive any loader using
 * it). The source's read() returns the inflated file bytes via arc_vfs_read. */
/* Owns a lazy sorted prototype-key index. VFS mounts are immutable after open;
 * create a new source when replacing the VFS. On allocation failure read=NULL.
 * Copies borrow the same context: free once, after all loaders/registries. */
arc_map_source arc_map_source_vfs(arc_vfs *v);
void arc_map_source_vfs_free(arc_map_source *source);

#endif /* ARCPORT_MAP_MAPSOURCE_VFS_H */
