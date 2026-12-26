/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_BIK_PLAYER_SDL_H
#define ARCPORT_BIK_PLAYER_SDL_H

#include <stddef.h>
#include <stdint.h>

typedef struct arc_bik_player arc_bik_player;

arc_bik_player *arc_bik_player_open_mem(const uint8_t *bik_data, size_t bik_len,
                                       int out_rate);
/* Returns 0 on render, 1 while waiting, or -1 on invalid input/initial failure. */
int arc_bik_player_render_argb(arc_bik_player *p, uint32_t *dst, int dst_w,
                               int dst_h, int dst_stride);
/* Returns the number of frames written, including silence during underruns. */
size_t arc_bik_player_audio_src(void *ctx, int16_t *out, size_t frames);
uint32_t arc_bik_player_elapsed_ms(const arc_bik_player *p);
int arc_bik_player_has_audio(const arc_bik_player *p);
int arc_bik_player_done(const arc_bik_player *p);
int arc_bik_player_failed(const arc_bik_player *p);
int arc_bik_player_presented(const arc_bik_player *p);
/* Stop external callers (including mixer callbacks) before closing. */
void arc_bik_player_close(arc_bik_player *p);

#endif
