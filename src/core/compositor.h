/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Software compositor (B-057, D-032/D-043).
 *
 * The engine composes the whole scene in software into one ARGB8888 surface —
 * the same pixels the handheld's software renderer produces (D-032) — which the
 * present backend then uploads as a single streaming texture and the GPU scales
 * with a linear filter. This module owns the CPU-side drawing primitives:
 *
 *   - rect fill (clipped to the surface),
 *   - palette-indexed 8bpp blit with a transparency key and clipping,
 *   - dirty-rect tracking (a merged bounding box) so the present backend can
 *     upload only the rows/rects that changed (D-032: one upload/frame, but no
 *     more pixels than necessary — cheap on the VIM1S Mali-G31).
 *
 * Everything is integer-only and allocation-free: the caller owns the pixel
 * buffer and the surface struct, so a frame does zero heap work (R11, D-034).
 * Deterministic across arches (no float) for the parity path (D-025/D-026). */
#ifndef ARCPORT_COMPOSITOR_H
#define ARCPORT_COMPOSITOR_H
#include <stdint.h>
#include "core/present.h" /* arc_rect */

typedef struct {
    uint32_t *px;   /* caller-owned ARGB8888, w*h, native-endian */
    int w, h;
    /* Dirty region = half-open bounding box [x0,x1) x [y0,y1); empty when
     * x0>=x1. Merged (never shrinks) until arc_surface_mark_clean(). */
    int dx0, dy0, dx1, dy1;
} arc_surface;

/* Palette-indexed source bitmap: w*h 8bpp indices into a 256-entry ARGB palette.
 * When key_on is set, pixels whose index == key are left untouched (transparency). */
typedef struct {
    const uint8_t  *idx; /* w*h indices */
    int w, h;
    const uint32_t *pal; /* 256 ARGB8888 entries */
    int key_on;          /* 1 => skip index == key */
    uint8_t key;
} arc_indexed;

/* Wrap a caller-owned pixel buffer. Starts fully clean (no dirty region). */
void arc_surface_init(arc_surface *s, uint32_t *px, int w, int h);

/* Mark the whole surface dirty / fully clean. */
void arc_surface_dirty_all(arc_surface *s);
void arc_surface_mark_clean(arc_surface *s);

/* If anything is dirty, fill *out with the (already surface-clipped) half-open
 * bounding box as an arc_rect (w,h may be 0 only when clean) and return 1;
 * otherwise return 0 and leave *out untouched. */
int arc_surface_dirty_rect(const arc_surface *s, arc_rect *out);

/* Fill the whole surface / a clipped rect with one ARGB colour. */
void arc_surface_fill(arc_surface *s, uint32_t argb);
void arc_surface_fill_rect(arc_surface *s, arc_rect r, uint32_t argb);

/* Blit an indexed bitmap with its top-left at (dx,dy). Clipped to the surface
 * on every edge; honours the transparency key. Only the clipped destination
 * rect is marked dirty. */
void arc_surface_blit_indexed(arc_surface *s, const arc_indexed *src, int dx, int dy);

/* Blit a pw x ph ARGB8888 buffer `px` with its top-left at (dx,dy). Clipped to
 * the surface on every edge; pixels with alpha == 0 ((px[i] >> 24) == 0) are
 * treated as the transparency key and skipped (matching arc_artres decoded
 * frames where palette index 0 is 0x00000000). Only the clipped destination
 * rect is marked dirty. */
void arc_surface_blit_argb(arc_surface *s, const uint32_t *px, int pw, int ph,
                           int dx, int dy);

/* Same as arc_surface_blit_argb(), but pixels in each row are flipped horizontally
 * (source column x maps to destination column dx + (pw - 1 - x)). Zero heap
 * allocations, handles clipping on all edges. Used for mirrored ground tiles (B-099, D-113). */
void arc_surface_blit_argb_hflip(arc_surface *s, const uint32_t *px, int pw, int ph,
                                 int dx, int dy);

/* Span-bounded variants: each source row uses [row_x0[y], row_x1[y]).
 * If either array is NULL, use the full row. Empty/reversed spans draw nothing;
 * hflip mirrors the spans along with the pixels. has_partial_alpha == 0 promises
 * only alpha 0/255, but transparent holes inside a span are still skipped.
 * Otherwise use the same blending as arc_surface_blit_argb(). */
void arc_surface_blit_argb_spans(arc_surface *dst, const uint32_t *argb,
                                 int w, int h, int dst_x, int dst_y,
                                 const uint16_t *row_x0, const uint16_t *row_x1,
                                 int has_partial_alpha);
void arc_surface_blit_argb_hflip_spans(arc_surface *dst, const uint32_t *argb,
                                       int w, int h, int dst_x, int dst_y,
                                       const uint16_t *row_x0, const uint16_t *row_x1,
                                       int has_partial_alpha);

/* spans_solid promises every pixel inside each span is opaque when
 * has_partial_alpha is zero. hflip mirrors the pixels and spans. */
void arc_surface_blit_argb_spans_solid(arc_surface *dst, const uint32_t *argb,
                                      int w, int h, int dst_x, int dst_y,
                                      const uint16_t *row_x0, const uint16_t *row_x1,
                                      int has_partial_alpha, int spans_solid,
                                      int hflip);

/* Blit an sw x sh ARGB8888 sprite onto s at (dx,dy) with additive RGB blending
 * (dst_rgb = min(255, dst_rgb + (src_rgb * src_a) / 255)). Pixels with alpha
 * == 0 are skipped. Clips at surface bounds. */
void arc_surface_blit_argb_add(arc_surface *s, const uint32_t *src,
                               int sw, int sh, int dx, int dy);

#endif
