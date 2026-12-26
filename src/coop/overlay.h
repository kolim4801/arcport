/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Co-op debug overlay (B-011 / D-046).
 *
 * Compositor-free software drawing of the couch co-op markers onto the single
 * shared 960x600 (or 800x600) ARGB surface (D-024/D-035 — one sim, one camera,
 * one surface, NO split-screen / second render target). It writes directly into
 * the ARGB8888 buffer the present path already uploads once per frame, so it
 * does NOT depend on the unmerged m2/render-gles renderer.
 *
 * It draws: P1 and P2 tile markers mapped through the shared camera
 * (arc_coop_camera), the leash visibility boundary, and a small leash-state
 * swatch (spectate / regroup / controlled, tinted for unreachable / paused).
 * Integer math only; no heap. Purely diagnostic, never on the determinism path
 * (D-025/D-026): the sim state it reads is unchanged by drawing it. */
#ifndef ARCPORT_COOP_OVERLAY_H
#define ARCPORT_COOP_OVERLAY_H
#include <stdint.h>
#include "coop/coop.h"

/* Draw the co-op markers + leash-state overlay for `s` into `buf` (w*h ARGB8888
 * pixels, native-endian uint32). `w2` is the co-op world (for the camera and
 * walkability/visibility of each on-screen tile). No-op on a NULL/empty buffer
 * or an invalid map. */
void arc_coop_overlay_draw(uint32_t *buf, int w, int h,
                           const arc_coop_state *s, const arc_coop_world *w2);

#endif /* ARCPORT_COOP_OVERLAY_H */
