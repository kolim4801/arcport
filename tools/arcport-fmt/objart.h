/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SEC+MOB object ArtID and art key census (B-100, D-115). */
#ifndef ARCPORT_FMT_OBJART_H
#define ARCPORT_FMT_OBJART_H

#include "vfs/vfs.h"

/* Run object ArtID census across all maps in the VFS.
 * Aggregate-only output: strictly counts with no paths, names, or values.
 * Returns 0 on success, nonzero on load/parse errors. */
int census_objart(arc_vfs *v);

#endif /* ARCPORT_FMT_OBJART_H */
