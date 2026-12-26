/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/music_loader_sdl.h"

#include <SDL_atomic.h>
#include <SDL_timer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); ++fails; \
} } while (0)

struct reader_state {
    SDL_atomic_t entered;
    SDL_atomic_t release;
    SDL_atomic_t finished;
};

struct result {
    int track_id;
    uint8_t *data;
    size_t len;
    int ok;
};

static uint8_t *fake_read(void *ctx, const char *path, size_t *len_out)
{
    struct reader_state *state = ctx;
    if (strcmp(path, "missing") == 0) {
        return NULL;
    }

    SDL_AtomicSet(&state->entered, 1);
    if (strcmp(path, "first") == 0) {
        while (!SDL_AtomicGet(&state->release)) {
            SDL_Delay(1);
        }
    }
    SDL_Delay(strcmp(path, "slow") == 0 ? 25u : 5u);

    size_t len = strlen(path) + 1u;
    uint8_t *data = malloc(len);
    if (data) {
        memcpy(data, path, len);
        *len_out = len;
    }
    SDL_AtomicSet(&state->finished, 1);
    return data;
}

static int wait_for_entry(struct reader_state *state)
{
    Uint32 start = SDL_GetTicks();
    do {
        if (SDL_AtomicGet(&state->entered)) {
            return 1;
        }
        SDL_Delay(1);
    } while (SDL_GetTicks() - start < 2000u);
    return 0;
}

static int wait_for_result(arc_music_loader *ml, struct result *result)
{
    Uint32 start = SDL_GetTicks();
    do {
        if (arc_music_loader_take(ml, &result->track_id, &result->data,
                                  &result->len, &result->ok)) {
            return 1;
        }
        SDL_Delay(1);
    } while (SDL_GetTicks() - start < 2000u);
    return 0;
}

static void expect_payload(arc_music_loader *ml, int track_id, const char *payload)
{
    struct result result = {0};
    EXPECT(wait_for_result(ml, &result) == 1);
    EXPECT(result.track_id == track_id);
    EXPECT(result.ok == 1);
    EXPECT(result.data && result.len == strlen(payload) + 1u &&
           memcmp(result.data, payload, result.len) == 0);
    free(result.data);
}

static void test_async_delivery(void)
{
    struct reader_state state = {0};
    arc_music_loader *ml = arc_music_loader_new(fake_read, &state);
    EXPECT(ml != NULL);
    if (!ml) {
        return;
    }

    EXPECT(arc_music_loader_request(ml, 1, "first") == 0);
    EXPECT(arc_music_loader_take(ml, NULL, NULL, NULL, NULL) == 0);
    SDL_AtomicSet(&state.release, 1);
    expect_payload(ml, 1, "first");
    arc_music_loader_free(ml);
}

static void test_superseding(void)
{
    struct reader_state state = {0};
    arc_music_loader *ml = arc_music_loader_new(fake_read, &state);
    EXPECT(ml != NULL);
    if (!ml) {
        return;
    }

    EXPECT(arc_music_loader_request(ml, 1, "first") == 0);
    EXPECT(wait_for_entry(&state) == 1);
    EXPECT(arc_music_loader_request(ml, 2, "second") == 0);
    EXPECT(arc_music_loader_request(ml, 3, "third") == 0);
    EXPECT(arc_music_loader_request(ml, 4, "fourth") == 0);
    EXPECT(arc_music_loader_request(ml, 5, "fifth") == 0);
    SDL_AtomicSet(&state.release, 1);
    expect_payload(ml, 5, "fifth");
    EXPECT(arc_music_loader_take(ml, NULL, NULL, NULL, NULL) == 0);
    arc_music_loader_free(ml);
}

static void test_read_failure(void)
{
    struct reader_state state = {0};
    arc_music_loader *ml = arc_music_loader_new(fake_read, &state);
    EXPECT(ml != NULL);
    if (!ml) {
        return;
    }

    struct result result = { .len = 1u, .ok = 1 };
    EXPECT(arc_music_loader_request(ml, 3, "missing") == 0);
    EXPECT(wait_for_result(ml, &result) == 1);
    EXPECT(result.track_id == 3 && result.ok == 0 && result.data == NULL && result.len == 0u);
    free(result.data);
    arc_music_loader_free(ml);
}

static void test_in_flight_teardown(void)
{
    struct reader_state state = {0};
    arc_music_loader *ml = arc_music_loader_new(fake_read, &state);
    EXPECT(ml != NULL);
    if (!ml) {
        return;
    }

    EXPECT(arc_music_loader_request(ml, 4, "slow") == 0);
    EXPECT(wait_for_entry(&state) == 1);
    arc_music_loader_free(ml);
    EXPECT(SDL_AtomicGet(&state.finished) == 1);
}

int main(void)
{
    test_async_delivery();
    test_superseding();
    test_read_failure();
    test_in_flight_teardown();
    return fails ? EXIT_FAILURE : EXIT_SUCCESS;
}
