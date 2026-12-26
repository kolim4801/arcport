/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/audio_sdl.h"
#include <SDL.h>
#include <stdlib.h>
#include <string.h>

#define ARC_AUDIO_RING_FRAMES   8192u
#define ARC_AUDIO_RING_MASK     (ARC_AUDIO_RING_FRAMES - 1u)
#if (defined(__arm__) || defined(__aarch64__)) && !defined(__APPLE__)
#define ARC_AUDIO_FILL_TARGET   2048u
#define ARC_AUDIO_DEV_SAMPLES   1024u
#else
#define ARC_AUDIO_FILL_TARGET   1280u
#define ARC_AUDIO_DEV_SAMPLES    512u
#endif
#define ARC_AUDIO_CHUNK_FRAMES  256u

struct arc_audio {
    SDL_AudioDeviceID dev;
    arc_mixer        *mix;
    int16_t          *ring;
    SDL_atomic_t      rd;
    SDL_atomic_t      wr;
    SDL_atomic_t      tail_wr;
    SDL_atomic_t      stop;
    SDL_mutex        *mix_mtx;
    SDL_sem          *wake;
    SDL_Thread       *thread;
};

static int audio_decode_thread(void *arg)
{
    struct arc_audio *a = (struct arc_audio *)arg;
    int16_t tmp[ARC_AUDIO_CHUNK_FRAMES * 2u];
    SDL_LockMutex(a->mix_mtx);
    SDL_UnlockMutex(a->mix_mtx);
    while (SDL_AtomicGet(&a->stop) == 0) {
        uint32_t wr = (uint32_t)SDL_AtomicGet(&a->wr);
        uint32_t rd = (uint32_t)SDL_AtomicGet(&a->rd);
        SDL_MemoryBarrierAcquire();
        uint32_t used = wr - rd;
        if (used >= ARC_AUDIO_FILL_TARGET) {
            SDL_SemWaitTimeout(a->wake, 2);
            continue;
        }
        uint32_t space = ARC_AUDIO_FILL_TARGET - used;
        uint32_t chunk = space < ARC_AUDIO_CHUNK_FRAMES ? space : ARC_AUDIO_CHUNK_FRAMES;
        SDL_LockMutex(a->mix_mtx);
        int had_active = arc_mixer_active(a->mix);
        arc_mixer_mix(a->mix, tmp, (int)chunk);

        uint32_t idx = wr & ARC_AUDIO_RING_MASK;
        uint32_t first = ARC_AUDIO_RING_FRAMES - idx;
        if (first > chunk) first = chunk;
        memcpy(a->ring + (size_t)idx * 2u, tmp, (size_t)first * 2u * sizeof(int16_t));
        if (chunk > first) {
            memcpy(a->ring, tmp + (size_t)first * 2u,
                   (size_t)(chunk - first) * 2u * sizeof(int16_t));
        }
        SDL_MemoryBarrierRelease();
        SDL_AtomicSet(&a->wr, (int)(wr + chunk));
        if (had_active) {
            SDL_AtomicSet(&a->tail_wr, (int)(wr + chunk));
        } else {
            uint32_t tw = (uint32_t)SDL_AtomicGet(&a->tail_wr);
            if ((int32_t)(tw - rd) <= 0) SDL_AtomicSet(&a->tail_wr, (int)rd);
        }
        SDL_UnlockMutex(a->mix_mtx);
    }
    return 0;
}

/* SDL audio callback: lock-free SPSC read of S16 stereo frames (`len/4` frames). */
static void audio_cb(void *user, Uint8 *stream, int len)
{
    struct arc_audio *a = (struct arc_audio *)user;
    uint32_t want_frames = len > 0 ? (uint32_t)(len / (int)(2 * sizeof(int16_t))) : 0u;
    if (want_frames == 0u) return;

    uint32_t wr = (uint32_t)SDL_AtomicGet(&a->wr);
    SDL_MemoryBarrierAcquire();
    uint32_t rd = (uint32_t)SDL_AtomicGet(&a->rd);
    uint32_t avail = wr - rd;
    if (avail > ARC_AUDIO_RING_FRAMES) avail = ARC_AUDIO_RING_FRAMES;
    uint32_t take = avail < want_frames ? avail : want_frames;

    int16_t *out = (int16_t *)stream;
    if (take > 0u) {
        uint32_t idx = rd & ARC_AUDIO_RING_MASK;
        uint32_t first = ARC_AUDIO_RING_FRAMES - idx;
        if (first > take) first = take;
        memcpy(out, a->ring + (size_t)idx * 2u, (size_t)first * 2u * sizeof(int16_t));
        if (take > first) {
            memcpy(out + (size_t)first * 2u, a->ring,
                   (size_t)(take - first) * 2u * sizeof(int16_t));
        }
    }
    if (take < want_frames) {
        memset(out + (size_t)take * 2u, 0,
               (size_t)(want_frames - take) * 2u * sizeof(int16_t));
    }

    uint32_t nrd = rd + take;
    SDL_MemoryBarrierRelease();
    SDL_AtomicSet(&a->rd, (int)nrd);
    if ((wr - nrd) < ARC_AUDIO_FILL_TARGET) {
        SDL_SemPost(a->wake);
    }
}

int arc_audio_open(arc_audio **out, arc_mixer *m)
{
    *out = NULL;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_AUDIO, "SDL_InitSubSystem(AUDIO): %s", SDL_GetError());
        return -1;
    }

    struct arc_audio *a = calloc(1, sizeof *a);
    if (!a) { SDL_QuitSubSystem(SDL_INIT_AUDIO); return -1; }
    a->mix = m;
    a->ring = (int16_t *)calloc((size_t)ARC_AUDIO_RING_FRAMES * 2u, sizeof(int16_t));
    a->mix_mtx = SDL_CreateMutex();
    a->wake = SDL_CreateSemaphore(0);
    if (!a->ring || !a->mix_mtx || !a->wake) {
        if (a->wake) SDL_DestroySemaphore(a->wake);
        if (a->mix_mtx) SDL_DestroyMutex(a->mix_mtx);
        free(a->ring);
        free(a);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }

    SDL_AtomicSet(&a->rd, 0);
    SDL_AtomicSet(&a->wr, 0);
    SDL_AtomicSet(&a->tail_wr, 0);
    SDL_AtomicSet(&a->stop, 0);

    SDL_AudioSpec want, got;
    SDL_zero(want);
    want.freq = m->rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = ARC_AUDIO_DEV_SAMPLES;
    want.callback = audio_cb;
    want.userdata = a;

    /* allowed_changes = 0: the device delivers exactly our rate/format (SDL
     * converts internally if the hardware differs), so the mixer rate holds. */
    a->dev = SDL_OpenAudioDevice(NULL, 0, &want, &got, 0);
    if (a->dev == 0) {
        SDL_LogError(SDL_LOG_CATEGORY_AUDIO, "SDL_OpenAudioDevice: %s", SDL_GetError());
        SDL_DestroySemaphore(a->wake);
        SDL_DestroyMutex(a->mix_mtx);
        free(a->ring);
        free(a);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }

    SDL_LockMutex(a->mix_mtx);
    a->thread = SDL_CreateThread(audio_decode_thread, "arc_audio", a);
    if (!a->thread) {
        SDL_UnlockMutex(a->mix_mtx);
        SDL_LogError(SDL_LOG_CATEGORY_AUDIO, "SDL_CreateThread: %s", SDL_GetError());
        SDL_CloseAudioDevice(a->dev);
        SDL_DestroySemaphore(a->wake);
        SDL_DestroyMutex(a->mix_mtx);
        free(a->ring);
        free(a);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }

    int pre_active = arc_mixer_active(a->mix);
    arc_mixer_mix(a->mix, a->ring, (int)ARC_AUDIO_FILL_TARGET);
    SDL_MemoryBarrierRelease();
    SDL_AtomicSet(&a->wr, (int)ARC_AUDIO_FILL_TARGET);
    SDL_AtomicSet(&a->tail_wr, pre_active ? (int)ARC_AUDIO_FILL_TARGET : 0);
    SDL_UnlockMutex(a->mix_mtx);

    SDL_Log("audio: %d Hz S16 stereo, %u-sample buffer (ring %u)", got.freq,
            got.samples, (unsigned)ARC_AUDIO_RING_FRAMES);
    SDL_PauseAudioDevice(a->dev, 0); /* start */
    *out = a;
    return 0;
}

int arc_audio_playing(arc_audio *a)
{
    if (!a) return 0;
    SDL_LockMutex(a->mix_mtx);
    int active = arc_mixer_active(a->mix);
    uint32_t tw = (uint32_t)SDL_AtomicGet(&a->tail_wr);
    SDL_UnlockMutex(a->mix_mtx);
    if (active) return 1;
    uint32_t rd = (uint32_t)SDL_AtomicGet(&a->rd);
    return ((int32_t)(tw - rd) > 0 && (uint32_t)(tw - rd) <= ARC_AUDIO_RING_FRAMES) ? 1 : 0;
}

void arc_audio_lock(arc_audio *a)
{
    if (a && a->mix_mtx) SDL_LockMutex(a->mix_mtx);
}

void arc_audio_unlock(arc_audio *a)
{
    if (a && a->mix_mtx) SDL_UnlockMutex(a->mix_mtx);
}

void arc_audio_flush(arc_audio *a)
{
    if (!a) return;
    SDL_LockMutex(a->mix_mtx);
    SDL_LockAudioDevice(a->dev);
    uint32_t wr = (uint32_t)SDL_AtomicGet(&a->wr);
    SDL_AtomicSet(&a->rd, (int)wr);
    SDL_AtomicSet(&a->tail_wr, (int)wr);
    SDL_UnlockAudioDevice(a->dev);
    SDL_UnlockMutex(a->mix_mtx);
    if (a->wake) SDL_SemPost(a->wake);
}

void arc_audio_close(arc_audio *a)
{
    if (!a) return;
    SDL_AtomicSet(&a->stop, 1);
    if (a->wake) SDL_SemPost(a->wake);
    if (a->dev != 0) SDL_CloseAudioDevice(a->dev);
    if (a->thread) SDL_WaitThread(a->thread, NULL);
    if (a->wake) SDL_DestroySemaphore(a->wake);
    if (a->mix_mtx) SDL_DestroyMutex(a->mix_mtx);
    free(a->ring);
    free(a);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    /* Final teardown: if the present path already quit VIDEO (or never opened
     * it), drop SDL's remaining global state so nothing leaks under ASan.
     * Never call SDL_Quit() while VIDEO is still active! */
    if (SDL_WasInit(SDL_INIT_VIDEO) == 0) {
        SDL_Quit();
    }
}
