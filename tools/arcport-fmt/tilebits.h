/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SEC per-tile ArtID and tilebits census (B-097, D-109). */
#ifndef ARCPORT_FMT_TILEBITS_H
#define ARCPORT_FMT_TILEBITS_H

#include "vfs/vfs.h"

/* Run the tilebits census over all resolved .sec files in the VFS.
 * Emits strictly aggregate-only metrics without paths, names, or raw values.
 * Returns 0 on success, nonzero on fatal error. */
int census_tilebits(arc_vfs *v);

#endif /* ARCPORT_FMT_TILEBITS_H */
