/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal PNG writer for --screenshot-internal.
 *
 * 8-bit RGBA, written with *stored* (uncompressed) zlib blocks so the game
 * binary needs no compression library — only libc. This keeps the runtime
 * dependency budget at SDL2 + libc/libm for the resource-lean ARM64 target
 * (Khadas VIM1S). The output is a valid PNG any decoder can read; it is only
 * larger than a compressed one, which is fine for occasional diagnostic dumps.
 *
 * Input is ARGB8888 (native-endian uint32, as produced by the renderer); the
 * channel split is by shift, so byte order on disk is host-independent. */
#ifndef ARCPORT_PNG_H
#define ARCPORT_PNG_H
#include <stdint.h>

/* Write `argb` (w*h pixels) to `path`. Returns 0 on success. */
int arc_png_write_argb(const char *path, const uint32_t *argb, int w, int h);

#endif
