/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "parity_png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static unsigned be32(const unsigned char *p)
{
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) |
           ((unsigned)p[2] << 8) | (unsigned)p[3];
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static unsigned char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    unsigned char *buf = malloc((size_t)sz ? (size_t)sz : 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return NULL; }
    *len = (size_t)sz;
    return buf;
}

int arc_png_read(const char *path, arc_image *out, const char **err)
{
    const char *dummy;
    if (!err) err = &dummy;
    *err = NULL;
    out->rgba = NULL;
    out->w = out->h = 0;

    size_t flen = 0;
    unsigned char *file = read_file(path, &flen);
    if (!file) { *err = "cannot read file"; return 1; }

    static const unsigned char sig[8] = { 0x89,'P','N','G','\r','\n',0x1a,'\n' };
    if (flen < 8 || memcmp(file, sig, 8) != 0) { *err = "not a PNG"; free(file); return 1; }

    int w = 0, h = 0, bit_depth = 0, color = 0, interlace = 0;
    unsigned char *idat = NULL;
    size_t idat_len = 0, idat_cap = 0;
    int rc = 1;

    size_t pos = 8;
    while (pos + 8 <= flen) {
        unsigned clen = be32(file + pos);
        const unsigned char *type = file + pos + 4;
        const unsigned char *data = file + pos + 8;
        if (pos + 12 + (size_t)clen > flen) { *err = "truncated chunk"; break; }
        if (memcmp(type, "IHDR", 4) == 0 && clen >= 13) {
            w = (int)be32(data);
            h = (int)be32(data + 4);
            bit_depth = data[8];
            color = data[9];
            interlace = data[12];
        } else if (memcmp(type, "IDAT", 4) == 0) {
            if (idat_len + clen > idat_cap) {
                size_t ncap = (idat_len + clen) * 2 + 1;
                unsigned char *n = realloc(idat, ncap);
                if (!n) { *err = "out of memory"; break; }
                idat = n; idat_cap = ncap;
            }
            memcpy(idat + idat_len, data, clen);
            idat_len += clen;
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        }
        pos += 12 + clen; /* len + type + data + crc */
    }

    if (w <= 0 || h <= 0) { if (!*err) *err = "missing/invalid IHDR"; goto done; }
    if (bit_depth != 8) { *err = "only 8-bit depth supported"; goto done; }
    if (interlace != 0) { *err = "interlaced PNG not supported"; goto done; }
    int ch;
    if (color == 2) ch = 3;       /* RGB */
    else if (color == 6) ch = 4;  /* RGBA */
    else { *err = "only RGB/RGBA colour types supported"; goto done; }
    if (!idat) { *err = "no IDAT"; goto done; }

    size_t stride = (size_t)w * ch;
    size_t raw_len = (stride + 1) * (size_t)h; /* filter byte per row */
    unsigned char *raw = malloc(raw_len);
    if (!raw) { *err = "out of memory"; goto done; }
    uLongf dlen = (uLongf)raw_len;
    if (uncompress(raw, &dlen, idat, (uLong)idat_len) != Z_OK || dlen != raw_len) {
        *err = "zlib inflate failed";
        free(raw);
        goto done;
    }

    /* Unfilter in place into a contiguous stride-per-row image. */
    unsigned char *img = malloc(stride * (size_t)h);
    if (!img) { *err = "out of memory"; free(raw); goto done; }
    for (int y = 0; y < h; y++) {
        unsigned char ft = raw[(size_t)y * (stride + 1)];
        const unsigned char *src = raw + (size_t)y * (stride + 1) + 1;
        unsigned char *cur = img + (size_t)y * stride;
        const unsigned char *prev = y ? img + (size_t)(y - 1) * stride : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)ch ? cur[x - ch] : 0;
            int b = prev ? prev[x] : 0;
            int c = (prev && x >= (size_t)ch) ? prev[x - ch] : 0;
            int val = src[x];
            switch (ft) {
                case 0: break;
                case 1: val += a; break;
                case 2: val += b; break;
                case 3: val += (a + b) / 2; break;
                case 4: val += paeth(a, b, c); break;
                default: *err = "unknown PNG filter"; free(img); free(raw); goto done;
            }
            cur[x] = (unsigned char)val;
        }
    }
    free(raw);

    /* Expand to RGBA. */
    out->rgba = malloc((size_t)w * h * 4);
    if (!out->rgba) { *err = "out of memory"; free(img); goto done; }
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const unsigned char *s = img + i * ch;
        out->rgba[i * 4 + 0] = s[0];
        out->rgba[i * 4 + 1] = s[1];
        out->rgba[i * 4 + 2] = s[2];
        out->rgba[i * 4 + 3] = (ch == 4) ? s[3] : 255;
    }
    free(img);
    out->w = w;
    out->h = h;
    rc = 0;

done:
    free(idat);
    free(file);
    return rc;
}

void arc_image_free(arc_image *im)
{
    if (im) { free(im->rgba); im->rgba = NULL; im->w = im->h = 0; }
}
