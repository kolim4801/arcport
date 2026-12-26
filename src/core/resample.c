/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/resample.h"

#define ARC_Q16_ONE 0x10000u

void arc_resample_init(arc_resampler *r, arc_pcm_src_fn src, void *user,
                       int in_rate, int out_rate)
{
    r->src = src;
    r->user = user;
    r->in_rate = in_rate > 0 ? in_rate : 1;
    r->out_rate = out_rate > 0 ? out_rate : 1;
    /* step = in_rate/out_rate in Q16; passthrough is exactly ARC_Q16_ONE. Force
     * a minimum of 1 so the source always advances (never stalls) for extreme
     * ratios; real MP3/mixer rates keep step well above 1. */
    r->step = (uint32_t)(((uint64_t)(uint32_t)r->in_rate << 16) / (uint32_t)r->out_rate);
    if (r->step == 0) r->step = 1;
    r->phase = 0;
    r->cur[0] = r->cur[1] = 0;
    r->nxt[0] = r->nxt[1] = 0;
    r->have_cur = r->have_nxt = 0;
    r->started = 0;
    r->ended = 0;
}

int arc_resample_ended(const arc_resampler *r)
{
    return r->ended;
}

/* Lazily prime cur+nxt from the source. Returns 0 if the source is empty. */
static int prime(arc_resampler *r)
{
    if (!r->src(r->user, r->cur)) { r->ended = 1; return 0; }
    r->have_cur = 1;
    r->have_nxt = r->src(r->user, r->nxt) ? 1 : 0;
    r->phase = 0;
    r->started = 1;
    return 1;
}

int arc_resample_read(arc_resampler *r, int16_t *out, int frames)
{
    if (r->ended) return 0;
    if (!r->started && !prime(r)) return 0;

    int produced = 0;
    while (produced < frames) {
        /* Advance whole source frames the phase has passed. */
        while (r->phase >= ARC_Q16_ONE) {
            if (!r->have_nxt) { r->ended = 1; goto done; }
            r->cur[0] = r->nxt[0];
            r->cur[1] = r->nxt[1];
            r->have_nxt = r->src(r->user, r->nxt) ? 1 : 0;
            r->phase -= ARC_Q16_ONE;
        }

        if (r->step == ARC_Q16_ONE && r->phase == 0u) {
            do {
                out[produced * 2]     = r->cur[0];
                out[produced * 2 + 1] = r->cur[1];
                produced++;
                r->phase = ARC_Q16_ONE;
                /* Leave the pending advance for the next read if full.
                 * EOF is observed only when another frame is requested. */
                if (produced == frames) break;
                if (!r->have_nxt) { r->ended = 1; break; }
                r->cur[0] = r->nxt[0];
                r->cur[1] = r->nxt[1];
                r->have_nxt = r->src(r->user, r->nxt) ? 1 : 0;
                r->phase = 0u;
            } while (produced < frames);
            return produced;
        }

        uint32_t frac = r->phase & 0xffffu;
        /* diff (|d| <= 65535) * frac (< 2^16) can exceed int32: widen to int64. */
        int32_t l = r->cur[0] + (int32_t)(((int64_t)(r->nxt[0] - r->cur[0]) * frac) >> 16);
        int32_t rr = r->cur[1] + (int32_t)(((int64_t)(r->nxt[1] - r->cur[1]) * frac) >> 16);
        /* When there is no next frame, hold cur (frac contribution is 0 above
         * only if nxt==cur; force it to avoid interpolating toward stale nxt). */
        if (!r->have_nxt) { l = r->cur[0]; rr = r->cur[1]; }
        out[produced * 2]     = (int16_t)l;
        out[produced * 2 + 1] = (int16_t)rr;
        produced++;
        r->phase += r->step;
    }
done:
    return produced;
}
