/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Integer linear resampler, S16 stereo (B-012).
 *
 * Pulls one source stereo frame at a time through a callback and produces
 * output frames at a different rate using a Q16 phase accumulator and linear
 * interpolation. All integer, so the output is byte-identical across arches
 * (D-025/D-026). When in_rate == out_rate the step is exactly 1.0 and samples
 * pass through unchanged. Zero heap: all state lives in arc_resampler. */
#ifndef ARCPORT_RESAMPLE_H
#define ARCPORT_RESAMPLE_H
#include <stdint.h>

/* Fill one source stereo frame: lr[0]=L, lr[1]=R. Return 1 on a frame, 0 at
 * end of source. Must not allocate. */
typedef int (*arc_pcm_src_fn)(void *user, int16_t *lr);

typedef struct {
    arc_pcm_src_fn src;
    void   *user;
    int     in_rate, out_rate;
    uint32_t step;    /* Q16 source frames advanced per output frame */
    uint32_t phase;   /* Q16 position between cur and nxt */
    int16_t cur[2], nxt[2];
    int     have_cur, have_nxt, started, ended;
} arc_resampler;

/* Initialise. in_rate/out_rate must be > 0. The first source frame is pulled
 * lazily on the first arc_resample_read. */
void arc_resample_init(arc_resampler *r, arc_pcm_src_fn src, void *user,
                       int in_rate, int out_rate);

/* Produce up to `frames` interleaved S16 stereo frames into `out`. Returns the
 * number produced (0 once the source is exhausted and flushed). */
int  arc_resample_read(arc_resampler *r, int16_t *out, int frames);

/* Non-zero once the source is exhausted and all output has been produced. */
int  arc_resample_ended(const arc_resampler *r);

#endif
