/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "platform/bik_player_sdl.h"
#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>

static int has_ffmpeg_in_path(void)
{
    const char *dir = getenv("PATH");
    if (!dir) { return 0; }
    char *candidate = malloc(strlen(dir) + sizeof "./ffmpeg");
    if (!candidate) { return 0; }
    int found = 0;
    for (;;) {
        size_t len = strcspn(dir, ":");
        memcpy(candidate, dir, len);
        memcpy(candidate + len, len ? "/ffmpeg" : "ffmpeg", len ? 8u : 7u);
        found = access(candidate, X_OK) == 0;
        if (found || !dir[len]) { break; }
        dir += len + 1u;
    }
    free(candidate);
    return found;
}
#else
static int has_ffmpeg_in_path(void) { return 0; }
#endif

static void put_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

int main(void)
{
    const uint8_t garbage[] = { 0xde, 0xad, 0xbe, 0xef };
    uint8_t bik[68] = {0};
    uint32_t pixels[32 * 32] = {0};
    int16_t audio[16 * 2] = {0};
    arc_bik_player *player;

    if (arc_bik_player_open_mem(NULL, 0, 44100) != NULL ||
        arc_bik_player_open_mem(garbage, sizeof garbage, 44100) != NULL ||
        arc_bik_player_done(NULL) != 1 ||
        arc_bik_player_failed(NULL) != 1 ||
        arc_bik_player_presented(NULL) != 1 ||
        arc_bik_player_render_argb(NULL, pixels, 32, 32, 32) != -1) {
        return 1;
    }
    arc_bik_player_close(NULL);

    memcpy(bik, "BIKi", 4);
    put_u32(bik + 4, sizeof bik - 8);
    put_u32(bik + 8, 1);
    put_u32(bik + 12, 16);
    put_u32(bik + 16, 1);
    put_u32(bik + 20, 16);
    put_u32(bik + 24, 16);
    put_u32(bik + 28, 15);
    put_u32(bik + 32, 1);
    put_u32(bik + 44, 52); /* Keyframe flag is clear. */
    put_u32(bik + 48, sizeof bik);

    player = arc_bik_player_open_mem(bik, sizeof bik, 44100);
    if (has_ffmpeg_in_path()) {
        if (!player) { return 1; }
        (void)arc_bik_player_audio_src(player, audio, 16);
        (void)arc_bik_player_elapsed_ms(player);
        (void)arc_bik_player_has_audio(player);
        int failed = arc_bik_player_failed(player);
        int completed = arc_bik_player_done(player);
        for (int waited = 0; waited < 10000 && !completed; waited += 10) {
            SDL_Delay(10);
            completed = arc_bik_player_done(player);
        }
        int presented_before = arc_bik_player_presented(player);
        int render = arc_bik_player_render_argb(player, pixels, 32, 32, 32);
        int presented_after = arc_bik_player_presented(player);
        failed = arc_bik_player_failed(player);
        arc_bik_player_close(player);
        /* The valid 1-frame BIKi fixture must decode and render without decoder failure. */
        if (completed != 1 || failed != 0 || render != 0 ||
            presented_before != 0 || presented_after != 1) { return 1; }
    } else if (player != NULL) {
        arc_bik_player_close(player);
        return 1;
    }

    printf("test_bik_player: OK\n");
    return 0;
}
