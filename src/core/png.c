/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- CRC-32 (PNG / zlib polynomial 0xEDB88320), table built on first use. --- */
static uint32_t crc_table[256];
static int crc_ready;
static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : (c >> 1);
        crc_table[n] = c;
    }
    crc_ready = 1;
}
static uint32_t crc_update(uint32_t crc, const uint8_t *buf, size_t len)
{
    if (!crc_ready) crc_init();
    crc ^= 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = crc_table[(crc ^ buf[i]) & 0xff] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static void put_u32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

/* Write one PNG chunk: length, type, data, CRC(type+data). */
static int write_chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
    uint8_t hdr[8];
    put_u32be(hdr, len);
    memcpy(hdr + 4, type, 4);
    if (fwrite(hdr, 1, 8, f) != 8) return -1;
    if (len && fwrite(data, 1, len, f) != len) return -1;
    uint32_t crc = crc_update(0, (const uint8_t *)type, 4);
    crc = crc_update(crc, data, len);
    uint8_t crcb[4];
    put_u32be(crcb, crc);
    return fwrite(crcb, 1, 4, f) == 4 ? 0 : -1;
}

int arc_png_write_argb(const char *path, const uint32_t *argb, int w, int h)
{
    if (!path || !argb || w <= 0 || h <= 0) return -1;

    /* Raw image data: one filter byte (0 = None) + RGBA per row. */
    size_t row = (size_t)w * 4 + 1;
    size_t raw_len = row * (size_t)h;
    uint8_t *raw = malloc(raw_len);
    if (!raw) return -1;
    for (int y = 0; y < h; y++) {
        uint8_t *dst = raw + (size_t)y * row;
        *dst++ = 0;
        for (int x = 0; x < w; x++) {
            uint32_t px = argb[(size_t)y * w + x];
            *dst++ = (uint8_t)(px >> 16); /* R */
            *dst++ = (uint8_t)(px >> 8);  /* G */
            *dst++ = (uint8_t)px;         /* B */
            *dst++ = (uint8_t)(px >> 24); /* A */
        }
    }

    /* zlib stream of stored deflate blocks (<=65535 bytes each). */
    size_t nblocks = (raw_len + 65534) / 65535;
    if (nblocks == 0) nblocks = 1;
    size_t idat_len = 2 /*zlib hdr*/ + nblocks * 5 /*block hdrs*/ + raw_len + 4 /*adler*/;
    uint8_t *idat = malloc(idat_len);
    if (!idat) { free(raw); return -1; }
    size_t p = 0;
    idat[p++] = 0x78; /* CMF: deflate, 32K window */
    idat[p++] = 0x01; /* FLG: no dict, check bits make 0x7801 % 31 == 0 */
    size_t off = 0;
    while (off < raw_len || off == 0) {
        size_t chunk = raw_len - off;
        if (chunk > 65535) chunk = 65535;
        int final = (off + chunk >= raw_len);
        idat[p++] = (uint8_t)(final ? 1 : 0);  /* BFINAL + BTYPE=00 */
        idat[p++] = (uint8_t)(chunk & 0xff);   /* LEN  (little-endian) */
        idat[p++] = (uint8_t)(chunk >> 8);
        idat[p++] = (uint8_t)(~chunk & 0xff);  /* NLEN = ~LEN */
        idat[p++] = (uint8_t)((~chunk >> 8) & 0xff);
        if (chunk) { memcpy(idat + p, raw + off, chunk); p += chunk; }
        off += chunk;
        if (chunk == 0) break; /* empty image guard (w,h>0 so unreachable) */
    }
    /* Adler-32 of the raw (uncompressed) data. */
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_len; i++) {
        a = (a + raw[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    put_u32be(idat + p, (b << 16) | a);
    p += 4;

    int rc = -1;
    FILE *f = fopen(path, "wb");
    if (f) {
        static const uint8_t sig[8] = { 0x89,'P','N','G','\r','\n',0x1a,'\n' };
        uint8_t ihdr[13];
        put_u32be(ihdr, (uint32_t)w);
        put_u32be(ihdr + 4, (uint32_t)h);
        ihdr[8] = 8;   /* bit depth */
        ihdr[9] = 6;   /* colour type: RGBA */
        ihdr[10] = 0;  /* compression: deflate */
        ihdr[11] = 0;  /* filter method: adaptive */
        ihdr[12] = 0;  /* interlace: none */
        rc = 0;
        if (fwrite(sig, 1, 8, f) != 8) rc = -1;
        if (!rc) rc = write_chunk(f, "IHDR", ihdr, sizeof ihdr);
        if (!rc) rc = write_chunk(f, "IDAT", idat, (uint32_t)p);
        if (!rc) rc = write_chunk(f, "IEND", NULL, 0);
        if (fclose(f) != 0) rc = -1;
    }
    free(idat);
    free(raw);
    return rc;
}
