/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PNG reader for parity-compare (B-031).
 *
 * Clean-room chunk/filter decoder over system zlib for the DEFLATE layer
 * (DECISIONS D-030). Tools-only; the game binary never links this. Supports
 * 8-bit non-interlaced RGB (colour type 2) and RGBA (colour type 6) — enough
 * for our own screenshots and typical oracle captures — and always returns a
 * 4-channel RGBA buffer. */
#ifndef ARCPORT_PARITY_PNG_H
#define ARCPORT_PARITY_PNG_H

typedef struct {
    int            w, h;
    unsigned char *rgba; /* w*h*4, malloc'd; free with arc_image_free */
} arc_image;

/* Read `path`. Returns 0 on success, nonzero on error (sets *err if non-NULL to
 * a static description). */
int  arc_png_read(const char *path, arc_image *out, const char **err);
void arc_image_free(arc_image *im);

#endif
