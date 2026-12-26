/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Integer fixed-point software mixer (B-012).
 *
 * Mixes N voices (one music stream + SFX) of interleaved S16 stereo PCM at a
 * single output rate (22050 or 44100 Hz) into an S16 stereo buffer. Every voice
 * pulls its samples through a callback, so the music stream (mp3_stream) and
 * in-memory SFX share one code path.
 *
 * Design rules (R11 / determinism, D-025/D-026/D-033):
 *   - integer only: no float anywhere on the mix path, so the mixed output is
 *     byte-identical across x86_64 and aarch64 for the same inputs;
 *   - zero heap per callback: all scratch is fixed stack inside arc_mixer_mix;
 *   - fixed voice table: no allocation when adding/removing voices.
 *
 * Volumes are Q8.8 fixed point: ARC_MIX_UNITY_VOLUME (256) == unity gain. The
 * effective per-voice gain (voice*master) is clamped to ARC_MIX_MAX_GAIN so the
 * int32 accumulator cannot overflow with a full voice table. */
#ifndef ARCPORT_AUDIO_MIX_H
#define ARCPORT_AUDIO_MIX_H
#include <stdint.h>

#define ARC_MIX_MAX_VOICES  16
#define ARC_MIX_UNITY_VOLUME 256   /* Q8.8 unity gain */
#define ARC_MIX_MAX_GAIN    1024   /* 4x; bounds the int32 accumulator */

/* Pull up to `frames` interleaved S16 stereo frames (L,R per frame) into `out`.
 * Returns the number of frames actually written (0..frames). A short or zero
 * return ends the voice: the mixer deactivates it. Must not allocate. */
typedef int (*arc_audio_src_fn)(void *user, int16_t *out, int frames);

typedef struct {
    arc_audio_src_fn src;
    void   *user;
    int32_t volume;  /* Q8.8, ARC_MIX_UNITY_VOLUME = unity; clamped >= 0 */
    int     active;
    int32_t fade_start;
    int32_t fade_target;
    int32_t fade_frames;
    int32_t fade_pos;
    int     fade_stop_at_end;
} arc_voice;

typedef struct {
    arc_voice voices[ARC_MIX_MAX_VOICES];
    int32_t   master;  /* Q8.8 master volume */
    int       rate;    /* output sample rate (Hz) */
} arc_mixer;

/* Initialise the mixer at `rate` Hz (master = unity, no voices). */
void arc_mixer_init(arc_mixer *m, int rate);

/* Add a voice. `volume` is Q8.8 (ARC_MIX_UNITY_VOLUME = unity). Returns the
 * voice index [0,ARC_MIX_MAX_VOICES) or -1 when the table is full. */
int  arc_mixer_add(arc_mixer *m, arc_audio_src_fn src, void *user, int32_t volume);

/* Deactivate a voice by index (no-op if out of range or already inactive). */
void arc_mixer_stop(arc_mixer *m, int idx);

/* Non-zero while at least one voice is active. */
int  arc_mixer_active(const arc_mixer *m);

/* ARC-15 (audit #13): retarget a live voice's Q8.8 volume (clamped >= 0, no-op
 * when out of range) — the sfx bus applies category volume changes to the
 * streaming music voice without reopening it. Cancels any pending fade. */
void  arc_mixer_set_volume(arc_mixer *m, int idx, int32_t volume);

/* Ramp an active voice to the target Q8.8 volume over `frames` frames.
 * Nonpositive durations apply immediately. A nonzero `stop_at_end` stops
 * the voice on completion. */
void arc_mixer_fade_voice(arc_mixer *m, int idx, int32_t target_volume,
                          int32_t frames, int stop_at_end);

/* Mix `frames` interleaved S16 stereo frames into `out` (2*frames samples).
 * Integer only, zero heap. Writes silence where no voice contributes. */
void arc_mixer_mix(arc_mixer *m, int16_t *out, int frames);

#endif
