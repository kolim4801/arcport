/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "music_loader_sdl.h"

#include <SDL.h>
#include <stdlib.h>
#include <string.h>

struct arc_music_loader {
    arc_music_read_fn read_fn;
    void *read_ctx;
    SDL_mutex *mu;
    SDL_cond *cv;
    SDL_Thread *thread;
    int stop;
    int req_pending;
    uint64_t req_gen;
    int req_track_id;
    char req_path[ARC_MUSIC_PATH_MAX];
    int ready_valid;
    int ready_track_id;
    int ready_ok;
    uint8_t *ready_data;
    size_t ready_len;
};

static int SDLCALL music_worker(void *arg)
{
    arc_music_loader *ml = arg;
    SDL_LockMutex(ml->mu);
    for (;;) {
        while (!ml->stop && !ml->req_pending) {
            SDL_CondWait(ml->cv, ml->mu);
        }
        if (ml->stop) {
            break;
        }

        uint64_t local_gen = ml->req_gen;
        int local_track = ml->req_track_id;
        char local_path[ARC_MUSIC_PATH_MAX];
        memcpy(local_path, ml->req_path, sizeof local_path);
        ml->req_pending = 0;
        SDL_UnlockMutex(ml->mu);

        size_t len = 0u;
        uint8_t *data = local_path[0] ? ml->read_fn(ml->read_ctx, local_path, &len) : NULL;
        if (data && len == 0u) {
            free(data);
            data = NULL;
        }

        SDL_LockMutex(ml->mu);
        if (!ml->stop && local_gen == ml->req_gen && !ml->req_pending) {
            free(ml->ready_data);
            ml->ready_data = data;
            ml->ready_len = data ? len : 0u;
            ml->ready_track_id = local_track;
            ml->ready_ok = (data != NULL);
            ml->ready_valid = 1;
        } else {
            free(data);
        }
    }
    SDL_UnlockMutex(ml->mu);
    return 0;
}

arc_music_loader *arc_music_loader_new(arc_music_read_fn read_fn, void *read_ctx)
{
    if (!read_fn) {
        return NULL;
    }

    arc_music_loader *ml = calloc(1, sizeof *ml);
    if (!ml) {
        return NULL;
    }

    ml->read_fn = read_fn;
    ml->read_ctx = read_ctx;
    ml->mu = SDL_CreateMutex();
    if (!ml->mu) {
        goto fail;
    }
    ml->cv = SDL_CreateCond();
    if (!ml->cv) {
        goto fail;
    }
    ml->thread = SDL_CreateThread(music_worker, "arc_music_loader", ml);
    if (!ml->thread) {
        goto fail;
    }
    return ml;

fail:
    if (ml->cv) {
        SDL_DestroyCond(ml->cv);
    }
    if (ml->mu) {
        SDL_DestroyMutex(ml->mu);
    }
    free(ml);
    return NULL;
}

void arc_music_loader_free(arc_music_loader *ml)
{
    if (!ml) {
        return;
    }

    SDL_LockMutex(ml->mu);
    ml->stop = 1;
    SDL_CondSignal(ml->cv);
    SDL_UnlockMutex(ml->mu);

    SDL_WaitThread(ml->thread, NULL);
    SDL_DestroyCond(ml->cv);
    SDL_DestroyMutex(ml->mu);
    free(ml->ready_data);
    free(ml);
}

int arc_music_loader_request(arc_music_loader *ml, int track_id, const char *path)
{
    if (!ml) {
        return -1;
    }
    size_t path_len = path ? strlen(path) : 0u;
    if (path_len >= ARC_MUSIC_PATH_MAX) {
        return -1;
    }

    SDL_LockMutex(ml->mu);
    ml->req_gen++;
    ml->req_track_id = track_id;
    if (path) {
        memcpy(ml->req_path, path, path_len + 1u);
    } else {
        ml->req_path[0] = '\0';
    }
    ml->req_pending = 1;
    free(ml->ready_data);
    ml->ready_data = NULL;
    ml->ready_valid = 0;
    ml->ready_len = 0u;
    ml->ready_ok = 0;
    SDL_CondSignal(ml->cv);
    SDL_UnlockMutex(ml->mu);
    return 0;
}

int arc_music_loader_take(arc_music_loader *ml, int *track_id_out,
                          uint8_t **data_out, size_t *len_out, int *ok_out)
{
    if (!ml) {
        return 0;
    }

    SDL_LockMutex(ml->mu);
    if (!ml->ready_valid) {
        SDL_UnlockMutex(ml->mu);
        return 0;
    }

    if (track_id_out) {
        *track_id_out = ml->ready_track_id;
    }
    if (ok_out) {
        *ok_out = ml->ready_ok;
    }
    if (len_out) {
        *len_out = ml->ready_len;
    }
    if (data_out) {
        *data_out = ml->ready_data;
    } else {
        free(ml->ready_data);
    }
    ml->ready_data = NULL;
    ml->ready_len = 0u;
    ml->ready_valid = 0;
    ml->ready_ok = 0;
    SDL_UnlockMutex(ml->mu);
    return 1;
}
