/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Procedural ART fixture generator (B-058).
 *
 * Builds a valid in-memory .art byte stream from code — exactly like
 * src/core/scene.c paints a deterministic test pattern. It is NOT game data
 * (LEGAL §3/§6): every byte is generated here. It exists so the decoded-ART
 * cache (arc_artres) can be exercised end to end — in the --art-demo present
 * path and in tests/test_artres.c — without any real art.
 *
 * The output is a Static ART (one stored direction, SA-02 §12.1 k=1) with one
 * palette and `frames` raw-encoded frames of `w`x`h`, so arc_art_open() derives
 * rotations=1 and frames=frame_count and the byte accounting closes at EOF. */
#ifndef ARCPORT_ART_ARTSYNTH_H
#define ARCPORT_ART_ARTSYNTH_H

#include <stddef.h>
#include <stdint.h>

/* Allocate and fill a synthetic .art buffer with `frames` frames of `w`x`h`
 * pixels. On success returns a malloc'd buffer (caller frees) and sets *out_len;
 * returns NULL on a bad argument or allocation failure. */
uint8_t *arc_art_synth(uint32_t frames, uint32_t w, uint32_t h, size_t *out_len);

#endif /* ARCPORT_ART_ARTSYNTH_H */
