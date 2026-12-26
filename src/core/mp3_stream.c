/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/mp3_stream.h"
#include <stdlib.h>
#include <string.h>

/* minimp3 is vendored header-only (CC0). Its implementation lives in this TU
 * only. Silence the warnings it trips under -Wall -Wextra -Wpedantic -Werror;
 * the header is third-party and kept byte-for-byte upstream (do not edit it). */
#if defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wsign-conversion"
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_STDIO
#include "minimp3.h"
#if defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

/* Keep the header's fixed PCM buffer in sync with minimp3's frame maximum. */
_Static_assert(ARC_MP3_MAX_SAMPLES == MINIMP3_MAX_SAMPLES_PER_FRAME,
               "ARC_MP3_MAX_SAMPLES must equal MINIMP3_MAX_SAMPLES_PER_FRAME");

#define DEC(s) ((mp3dec_t *)(s)->dec)

/* Slide unconsumed bytes to the front and top the input buffer up. */
static void fill_input(arc_mp3_stream *s)
{
    if (s->in_pos > 0) {
        int rem = s->in_size - s->in_pos;
        if (rem > 0) memmove(s->in, s->in + s->in_pos, (size_t)rem);
        s->in_size = rem;
        s->in_pos = 0;
    }
    while (!s->eof_in && s->in_size < (int)ARC_MP3_IN_CAP) {
        int n = s->read(s->user, s->in + s->in_size, (size_t)((int)ARC_MP3_IN_CAP - s->in_size));
        if (n <= 0) { s->eof_in = 1; break; }
        s->in_size += n;
        s->bytes_fed += (size_t)n;
    }
}

/* Decode the next MP3 frame into s->pcm. Returns 1 on a PCM frame, 0 at end. */
static int decode_frame(arc_mp3_stream *s)
{
    for (;;) {
        int avail = s->in_size - s->in_pos;
        if (avail <= 0 || (!s->eof_in && avail < 2881 /* max L3 frame */)) {
            fill_input(s);
            avail = s->in_size - s->in_pos;
        }
        if (avail <= 0) return 0; /* nothing left */

        mp3dec_frame_info_t info;
        int samples = mp3dec_decode_frame(DEC(s), s->in + s->in_pos, avail, s->pcm, &info);
        s->in_pos += info.frame_bytes;

        if (info.frame_bytes == 0) {
            /* No frame in the available bytes. If more input may exist, top up
             * and retry; otherwise we are done. */
            if (s->eof_in) return 0;
            fill_input(s);
            if (s->in_size - s->in_pos <= 0) return 0;
            continue;
        }
        if (samples > 0) {
            if (s->channels == 0) {
                s->channels = info.channels;
                s->src_rate = info.hz;
            }
            s->pcm_ch = info.channels; /* may differ from the first frame */
            s->pcm_frames = samples;
            s->pcm_pos = 0;
            return 1;
        }
        /* frame_bytes > 0 but no samples (ID3/skipped): keep scanning. */
    }
}

/* arc_pcm_src_fn: hand one source stereo frame to the resampler, decoding more
 * MP3 frames as needed. Mono is duplicated to both channels. */
static int pcm_src(void *user, int16_t *lr)
{
    arc_mp3_stream *s = (arc_mp3_stream *)user;
    if (s->pcm_pos >= s->pcm_frames) {
        if (!decode_frame(s)) return 0;
    }
    int ch = s->pcm_ch > 0 ? s->pcm_ch : 1;
    int idx = s->pcm_pos * ch;
    if (ch >= 2) { lr[0] = s->pcm[idx]; lr[1] = s->pcm[idx + 1]; }
    else         { lr[0] = lr[1] = s->pcm[idx]; }
    s->pcm_pos++;
    return 1;
}

int arc_mp3_stream_open(arc_mp3_stream *s, arc_mp3_read_fn read, void *user, int out_rate)
{
    memset(s, 0, sizeof *s);
    s->read = read;
    s->user = user;
    s->out_rate = out_rate > 0 ? out_rate : 44100;

    s->dec = malloc(sizeof(mp3dec_t));
    if (!s->dec) return -1;
    mp3dec_init(DEC(s));

    /* Prime: decode the first frame so src_rate/channels are known before the
     * resampler is set up. pcm_pos stays 0 so the primed frame is not lost. */
    if (!decode_frame(s)) { free(s->dec); s->dec = NULL; return -1; }
    s->opened = 1;

    arc_resample_init(&s->rs, pcm_src, s, s->src_rate, s->out_rate);

    s->peak_bytes = sizeof(*s) + sizeof(mp3dec_t);
    return 0;
}

int arc_mp3_stream_read(arc_mp3_stream *s, int16_t *out, int frames)
{
    if (!s->opened) return 0;
    return arc_resample_read(&s->rs, out, frames);
}

int arc_mp3_stream_src(void *user, int16_t *out, int frames)
{
    return arc_mp3_stream_read((arc_mp3_stream *)user, out, frames);
}

void arc_mp3_stream_close(arc_mp3_stream *s)
{
    free(s->dec);
    s->dec = NULL;
    s->opened = 0;
}
