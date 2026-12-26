/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/audio_mix.h"
#include <stddef.h> /* NULL */

/* Frames mixed per inner chunk. Bounds the stack scratch (acc + tmp):
 *   acc: ARC_MIX_CHUNK*2 * int32  = 256*2*4 = 2048 B
 *   tmp: ARC_MIX_CHUNK*2 * int16  = 256*2*2 = 1024 B
 * Fixed and small (R11), zero heap. */
#define ARC_MIX_CHUNK 256

void arc_mixer_init(arc_mixer *m, int rate)
{
    for (int i = 0; i < ARC_MIX_MAX_VOICES; i++) {
        m->voices[i].src = NULL;
        m->voices[i].user = NULL;
        m->voices[i].volume = 0;
        m->voices[i].active = 0;
        m->voices[i].fade_start = 0;
        m->voices[i].fade_target = 0;
        m->voices[i].fade_frames = 0;
        m->voices[i].fade_pos = 0;
        m->voices[i].fade_stop_at_end = 0;
    }
    m->master = ARC_MIX_UNITY_VOLUME;
    m->rate = rate;
}

int arc_mixer_add(arc_mixer *m, arc_audio_src_fn src, void *user, int32_t volume)
{
    if (!src) return -1;
    if (volume < 0) volume = 0;
    for (int i = 0; i < ARC_MIX_MAX_VOICES; i++) {
        if (!m->voices[i].active) {
            m->voices[i].src = src;
            m->voices[i].user = user;
            m->voices[i].volume = volume;
            m->voices[i].active = 1;
            m->voices[i].fade_start = 0;
            m->voices[i].fade_target = 0;
            m->voices[i].fade_frames = 0;
            m->voices[i].fade_pos = 0;
            m->voices[i].fade_stop_at_end = 0;
            return i;
        }
    }
    return -1;
}

void arc_mixer_stop(arc_mixer *m, int idx)
{
    if (idx < 0 || idx >= ARC_MIX_MAX_VOICES) return;
    m->voices[idx].active = 0;
}

/* ARC-15 (audit #13): live Q8.8 volume retarget for an attached voice (the
 * sfx bus applies category volume changes to the music stream this way). */
void arc_mixer_set_volume(arc_mixer *m, int idx, int32_t volume)
{
    if (!m || idx < 0 || idx >= ARC_MIX_MAX_VOICES) return;
    if (volume < 0) volume = 0;
    arc_voice *vo = &m->voices[idx];
    vo->volume = volume;
    vo->fade_frames = 0;
    vo->fade_pos = 0;
    vo->fade_stop_at_end = 0;
}

void arc_mixer_fade_voice(arc_mixer *m, int idx, int32_t target_volume,
                          int32_t frames, int stop_at_end)
{
    if (!m || idx < 0 || idx >= ARC_MIX_MAX_VOICES || !m->voices[idx].active)
        return;
    if (target_volume < 0) target_volume = 0;

    arc_voice *vo = &m->voices[idx];
    if (frames <= 0) {
        arc_mixer_set_volume(m, idx, target_volume);
        if (stop_at_end) vo->active = 0;
        return;
    }

    vo->fade_start = vo->volume;
    vo->fade_target = target_volume;
    vo->fade_frames = frames;
    vo->fade_pos = 0;
    vo->fade_stop_at_end = stop_at_end ? 1 : 0;
}

int arc_mixer_active(const arc_mixer *m)
{
    for (int i = 0; i < ARC_MIX_MAX_VOICES; i++)
        if (m->voices[i].active) return 1;
    return 0;
}

/* Clamp an int32 accumulator sample to the S16 range. */
static int16_t clip_s16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

void arc_mixer_mix(arc_mixer *m, int16_t *out, int frames)
{
    int done = 0;
    while (done < frames) {
        int n = frames - done;
        if (n > ARC_MIX_CHUNK) n = ARC_MIX_CHUNK;
        int ns = n * 2; /* stereo samples in this chunk */

        int32_t acc[ARC_MIX_CHUNK * 2];
        for (int i = 0; i < ns; i++) acc[i] = 0;

        for (int v = 0; v < ARC_MIX_MAX_VOICES; v++) {
            arc_voice *vo = &m->voices[v];
            if (!vo->active) continue;

            /* Effective gain = voice*master (Q8.8*Q8.8 >> 8 => Q8.8), clamped
             * so 16 voices * 32768 * gain stays within int32. */
            int32_t gain = (int32_t)(((int64_t)vo->volume * m->master) >> 8);
            if (gain < 0) gain = 0;
            if (gain > ARC_MIX_MAX_GAIN) gain = ARC_MIX_MAX_GAIN;

            int16_t tmp[ARC_MIX_CHUNK * 2];
            int32_t rem = vo->fade_frames - vo->fade_pos;
            if (vo->fade_frames > 0 && rem <= 0 && vo->fade_stop_at_end) {
                vo->volume = vo->fade_target;
                vo->fade_frames = 0;
                vo->fade_pos = 0;
                vo->fade_stop_at_end = 0;
                vo->active = 0;
                continue;
            }
            int req = n;
            if (vo->fade_frames > 0 && vo->fade_stop_at_end && rem < req) req = rem;
            int got = vo->src(vo->user, tmp, req);
            if (got < 0) got = 0;
            if (got > req) got = req;

            if (vo->fade_frames == 0) {
                int gs = got * 2;
                int i = 0;
                if (gain == ARC_MIX_UNITY_VOLUME) {
                    for (; i + 3 < gs; i += 4) {
                        acc[i]     += (int32_t)tmp[i];
                        acc[i + 1] += (int32_t)tmp[i + 1];
                        acc[i + 2] += (int32_t)tmp[i + 2];
                        acc[i + 3] += (int32_t)tmp[i + 3];
                    }
                    for (; i < gs; i++) acc[i] += (int32_t)tmp[i];
                } else if (gain != 0) {
                    for (; i + 3 < gs; i += 4) {
                        acc[i]     += ((int32_t)tmp[i]     * gain) >> 8;
                        acc[i + 1] += ((int32_t)tmp[i + 1] * gain) >> 8;
                        acc[i + 2] += ((int32_t)tmp[i + 2] * gain) >> 8;
                        acc[i + 3] += ((int32_t)tmp[i + 3] * gain) >> 8;
                    }
                    for (; i < gs; i++) acc[i] += ((int32_t)tmp[i] * gain) >> 8;
                }
            } else {
                int32_t delta = vo->fade_target - vo->fade_start;
                for (int f = 0; f < got; f++) {
                    int64_t pos = (int64_t)vo->fade_pos + f;
                    int32_t cur_vol = vo->fade_target;
                    if (pos < vo->fade_frames) {
                        cur_vol = vo->fade_start +
                            (int32_t)(((int64_t)delta * pos) / vo->fade_frames);
                    }
                    gain = (int32_t)(((int64_t)cur_vol * m->master) >> 8);
                    if (gain < 0) gain = 0;
                    if (gain > ARC_MIX_MAX_GAIN) gain = ARC_MIX_MAX_GAIN;
                    acc[2 * f]     += ((int32_t)tmp[2 * f]     * gain) >> 8;
                    acc[2 * f + 1] += ((int32_t)tmp[2 * f + 1] * gain) >> 8;
                }

                if (got >= rem) {
                    vo->volume = vo->fade_target;
                    vo->fade_pos = 0;
                    vo->fade_frames = 0;
                    if (vo->fade_stop_at_end) vo->active = 0;
                    vo->fade_stop_at_end = 0;
                } else {
                    vo->fade_pos += got;
                    vo->volume = vo->fade_start +
                        (int32_t)(((int64_t)delta * vo->fade_pos) / vo->fade_frames);
                }
            }

            if (got < req) vo->active = 0; /* source ended */
        }

        for (int i = 0; i < ns; i++)
            out[done * 2 + i] = clip_s16(acc[i]);

        done += n;
    }
}
