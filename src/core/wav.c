/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/wav.h"
#include <string.h>

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

/* Build the 44-byte header. data_bytes = PCM payload size. */
static void build_header(uint8_t h[44], int rate, int channels, uint32_t data_bytes)
{
    uint16_t ch = (uint16_t)channels;
    uint16_t bits = 16;
    uint16_t block = (uint16_t)(ch * (bits / 8));
    uint32_t byte_rate = (uint32_t)rate * block;

    memcpy(h + 0, "RIFF", 4);
    put_u32(h + 4, 36u + data_bytes);   /* RIFF chunk size */
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    put_u32(h + 16, 16);                 /* fmt chunk size */
    put_u16(h + 20, 1);                  /* PCM */
    put_u16(h + 22, ch);
    put_u32(h + 24, (uint32_t)rate);
    put_u32(h + 28, byte_rate);
    put_u16(h + 32, block);
    put_u16(h + 34, bits);
    memcpy(h + 36, "data", 4);
    put_u32(h + 40, data_bytes);
}

int arc_wav_open(arc_wav *w, const char *path, int rate, int channels)
{
    w->f = fopen(path, "wb");
    if (!w->f) return -1;
    w->rate = rate;
    w->channels = channels;
    w->frames = 0;
    uint8_t h[44];
    build_header(h, rate, channels, 0);
    if (fwrite(h, 1, sizeof h, w->f) != sizeof h) {
        fclose(w->f);
        w->f = NULL;
        return -1;
    }
    return 0;
}

int arc_wav_write(arc_wav *w, const int16_t *interleaved, int frames)
{
    if (!w->f || frames <= 0) return 0;
    /* Serialise little-endian so the file is identical regardless of host
     * endianness. Chunked to keep the stack buffer small (zero heap). */
    uint8_t buf[2048];
    int per = w->channels;              /* samples per frame */
    int cap = (int)(sizeof buf / 2) / (per > 0 ? per : 1); /* frames per chunk */
    if (cap < 1) cap = 1;
    int left = frames;
    const int16_t *p = interleaved;
    while (left > 0) {
        int n = left < cap ? left : cap;
        int samples = n * per;
        for (int i = 0; i < samples; i++) put_u16(buf + i * 2, (uint16_t)p[i]);
        if (fwrite(buf, 1, (size_t)samples * 2, w->f) != (size_t)samples * 2) return -1;
        p += samples;
        left -= n;
    }
    w->frames += (uint32_t)frames;
    return 0;
}

int arc_wav_close(arc_wav *w)
{
    if (!w->f) return 0;
    uint32_t data_bytes = w->frames * (uint32_t)w->channels * 2u;
    uint8_t h[44];
    build_header(h, w->rate, w->channels, data_bytes);
    int rc = 0;
    if (fseek(w->f, 0, SEEK_SET) != 0 || fwrite(h, 1, sizeof h, w->f) != sizeof h)
        rc = -1;
    if (fclose(w->f) != 0) rc = -1;
    w->f = NULL;
    return rc;
}
