/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_MUSIC_LOADER_SDL_H
#define ARCPORT_MUSIC_LOADER_SDL_H

#include <stddef.h>
#include <stdint.h>

#define ARC_MUSIC_PATH_MAX 512u

/* Runs on the worker thread and returns a buffer that can be freed with free(). */
typedef uint8_t *(*arc_music_read_fn)(void *ctx, const char *path, size_t *len_out);
typedef struct arc_music_loader arc_music_loader;

arc_music_loader *arc_music_loader_new(arc_music_read_fn read_fn, void *read_ctx);
void arc_music_loader_free(arc_music_loader *ml);
int arc_music_loader_request(arc_music_loader *ml, int track_id, const char *path);
/* A result transfers buffer ownership to the caller when data_out is supplied. */
int arc_music_loader_take(arc_music_loader *ml, int *track_id_out,
                          uint8_t **data_out, size_t *len_out, int *ok_out);

#endif
