/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Streaming MP3 decode with bounded RAM (B-012).
 *
 * Decodes an MP3 one frame at a time from a pull-style byte reader (a plain
 * FILE* or the VFS), resamples to the mixer rate with the integer resampler
 * (resample.h), and exposes the result as an arc_audio_src_fn for the mixer.
 *
 * RAM is bounded: a fixed input buffer (ARC_MP3_IN_CAP) + one decoded frame of
 * PCM + the minimp3 decoder state (heap-allocated once at open, not per call).
 * No allocation happens on the read/callback path. arc_mp3_stream_peak_bytes
 * reports the stream's peak footprint (target < 256 KiB, D-033/perf-budget).
 *
 * Decoding uses the vendored minimp3 (third_party/minimp3, CC0); its internal
 * IMDCT is float, so bit-exact cross-arch output is NOT claimed for the decoder
 * itself. The resampler and mixer around it ARE integer/deterministic. */
#ifndef ARCPORT_MP3_STREAM_H
#define ARCPORT_MP3_STREAM_H
#include <stdint.h>
#include <stddef.h>
#include "core/resample.h"

/* Read up to `bytes` bytes of raw MP3 into buf. Return bytes read (0 = EOF). */
typedef int (*arc_mp3_read_fn)(void *user, void *buf, size_t bytes);

#define ARC_MP3_IN_CAP      16384  /* raw input buffer (bounded RAM) */
#define ARC_MP3_MAX_SAMPLES 2304   /* == MINIMP3_MAX_SAMPLES_PER_FRAME (1152*2) */

typedef struct {
    arc_mp3_read_fn read;
    void   *user;
    void   *dec;                 /* mp3dec_t, allocated once at open */

    uint8_t in[ARC_MP3_IN_CAP];
    int     in_size;             /* valid bytes in `in` */
    int     in_pos;              /* consumed offset into `in` */
    int     eof_in;              /* reader reached EOF */

    int16_t pcm[ARC_MP3_MAX_SAMPLES];
    int     pcm_frames;          /* decoded frames (per channel) available */
    int     pcm_pos;             /* consumed frames */
    int     channels;            /* source channel count (from first frame) */
    int     pcm_ch;              /* channel count of the frame in pcm[] */
    int     src_rate;            /* source sample rate (Hz) */
    int     out_rate;            /* requested output rate (Hz) */

    arc_resampler rs;
    int     opened;              /* a first frame was decoded at open */

    size_t  bytes_fed;           /* raw bytes consumed from the reader */
    size_t  peak_bytes;          /* peak RAM footprint of this stream */
} arc_mp3_stream;

/* Open a stream reading from `read`/`user`, producing stereo at `out_rate`.
 * Decodes the first frame to learn the source rate/channels. Returns 0 on
 * success, -1 on allocation failure or if no decodable frame is found. */
int  arc_mp3_stream_open(arc_mp3_stream *s, arc_mp3_read_fn read, void *user, int out_rate);

/* Pull up to `frames` interleaved S16 stereo frames at out_rate into `out`.
 * Returns frames produced (0 at end). Matches arc_audio_src_fn (see the
 * arc_mp3_stream_src wrapper for use as a mixer voice). */
int  arc_mp3_stream_read(arc_mp3_stream *s, int16_t *out, int frames);

/* arc_audio_src_fn adapter: `user` must be an arc_mp3_stream*. */
int  arc_mp3_stream_src(void *user, int16_t *out, int frames);

void arc_mp3_stream_close(arc_mp3_stream *s);

static inline int    arc_mp3_stream_src_rate(const arc_mp3_stream *s) { return s->src_rate; }
static inline int    arc_mp3_stream_channels(const arc_mp3_stream *s) { return s->channels; }
static inline size_t arc_mp3_stream_peak_bytes(const arc_mp3_stream *s) { return s->peak_bytes; }

#endif
