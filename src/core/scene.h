/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Deterministic placeholder scene for the harness.
 *
 * This is NOT the real renderer (that arrives with M2 / the map viewer). It
 * draws a fixed, animation-frame-indexed test pattern into an ARGB8888 buffer
 * using only integer math, so a given (w,h,frame) always yields identical
 * pixels on any architecture. That lets B-002 exercise the full present path
 * and feeds a stable checksum into the B-041 trace. */
#ifndef ARCPORT_SCENE_H
#define ARCPORT_SCENE_H
#include <stdint.h>

/* Internal render sizes (DECISIONS D-006 / D-016). */
#define ARC_RENDER_W 960
#define ARC_RENDER_H 600
#define ARC_RENDER_W_NARROW 800 /* --widescreen=0 (4:3, pillarboxed) */

/* Fill `argb` (w*h pixels, ARGB8888 in native-endian uint32) with the pattern
 * for the given frame index. */
void arc_scene_render(uint32_t *argb, int w, int h, int frame);

/* FNV-1a over the pixel values (treated as 4 bytes each, channel order fixed
 * independent of host endianness). Stable render signature for the trace. */
uint32_t arc_scene_checksum(const uint32_t *argb, int w, int h);

#endif
