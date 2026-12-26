/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Deterministic compositor demo scene (B-057).
 *
 * Drives the arc_surface primitives the way the real renderer eventually will:
 * a static palette-gradient background painted once, plus a small palette-indexed
 * sprite (with a transparency key) that moves each frame. Only the sprite's old
 * and new footprints are redrawn per frame, so the surface reports a small dirty
 * rect — letting the present backend upload only the changed region (D-032).
 *
 * This is NOT the game renderer; it exists so the M2 present path exercises the
 * software-composite → dirty-upload → scaled-quad pipeline end to end on the
 * VIM1S-class target. Integer-only and allocation-free (R11). */
#ifndef ARCPORT_COMPOSE_H
#define ARCPORT_COMPOSE_H
#include "core/compositor.h"

/* Paint the full background once (whole surface marked dirty). Call after
 * arc_surface_init, before the first arc_compose_frame. */
void arc_compose_init(arc_surface *s);

/* Advance to `frame`: erase the sprite's previous footprint (restoring the
 * background) and draw it at its new position. Marks only the affected rects
 * dirty. frame 0 is a no-op beyond the initial draw done here. */
void arc_compose_frame(arc_surface *s, int frame);

/* Render the fully-composed pixels for `frame` into `buf` (w*h ARGB8888) from
 * scratch — the exact pixels the present backend displays at that frame index.
 * Screenshots and trace checksums share this path with presentation so parity
 * captures match what is shown (negative frames render frame 0). */
void arc_compose_render(uint32_t *buf, int w, int h, int frame);

#endif
