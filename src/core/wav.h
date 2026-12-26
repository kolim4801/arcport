/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal streaming WAV writer, S16LE PCM (B-012, headless --audio-dump).
 *
 * Writes a canonical 44-byte RIFF/WAVE header then interleaved S16 little-endian
 * samples; arc_wav_close seeks back and patches the two size fields. libc only
 * (fopen/fwrite/fseek), no float, byte-deterministic output. Used by the
 * --audio-dump test path so the mixer/decoder can be exercised fully headless.
 * WAV files are never committed (LEGAL §6; .wav is gitignored). */
#ifndef ARCPORT_WAV_H
#define ARCPORT_WAV_H
#include <stdint.h>
#include <stdio.h>

typedef struct {
    FILE    *f;
    int      rate;
    int      channels;
    uint32_t frames;   /* frames written so far */
} arc_wav;

/* Create `path` and write a placeholder header. Returns 0 on success. */
int arc_wav_open(arc_wav *w, const char *path, int rate, int channels);

/* Append `frames` interleaved S16 frames. Returns 0 on success. */
int arc_wav_write(arc_wav *w, const int16_t *interleaved, int frames);

/* Patch the size fields and close. Returns 0 on success. Safe to call once. */
int arc_wav_close(arc_wav *w);

#endif
