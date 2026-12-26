/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SDL2 audio device backend feeding the mixer (B-012, arcplat).
 *
 * Opens an S16 stereo device at the mixer rate and drives arc_mixer_mix from
 * the SDL audio callback. It manages only the AUDIO subsystem (via
 * SDL_InitSubSystem/SDL_QuitSubSystem) so it composes with the present path,
 * which owns VIDEO. Headless builds (no SDL) do not compile this file; the
 * engine still works and --audio-dump still renders offline (arccore only).
 *
 * The callback does no allocation and no file I/O beyond what the mixer's voice
 * sources do (the mp3 stream decodes on the callback thread for this harness; a
 * decode/prebuffer thread is a future improvement, noted in perf-budget.md). */
#ifndef ARCPORT_AUDIO_SDL_H
#define ARCPORT_AUDIO_SDL_H
#include "core/audio_mix.h"

typedef struct arc_audio arc_audio;

/* Open the audio device and start playback from `m` at `m->rate` Hz. Returns 0
 * on success, non-zero on failure (device busy/unavailable). */
int  arc_audio_open(arc_audio **out, arc_mixer *m);

/* Non-zero while at least one voice is still active (locks the device). */
int  arc_audio_playing(arc_audio *a);

/* Stop playback and release the device + AUDIO subsystem. */
void arc_audio_close(arc_audio *a);

/* Synchronize main-thread mixer mutations against the decode prebuffer thread. */
void arc_audio_lock(arc_audio *a);
void arc_audio_unlock(arc_audio *a);

/* Discard buffered audio and wake the decode thread to refill it. */
void arc_audio_flush(arc_audio *a);

#endif
