/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SDL2 input adapter (B-007): SDL_Event -> abstract arc_input_event.
 *
 * This is the ONLY place SDL meets the input layer; src/input/ stays pure
 * (CLAUDE.md). It compiles in isolation (needs just SDL2 + src/input headers) and
 * is built as an optional library — it is not wired into src/main.c on this
 * branch (m2/harness owns the SDL frontend / main loop, PR #5).
 *
 * Window pixels are mapped into render space (960x600 / 800x600) using the
 * presentation fit rect so translators receive render-space coordinates. Analog
 * triggers are surfaced as LT/RT button edges to match the claw binding. */
#ifndef ARCPORT_PLATFORM_INPUT_SDL_H
#define ARCPORT_PLATFORM_INPUT_SDL_H
#include <SDL.h>
#include <stdint.h>
#include "input/event.h"
#include "input/detect.h"

/* Max simultaneous fingers we remap (the touch translator only uses two; a few
 * spare slots tolerate extra contacts without aliasing). */
#define ARC_SDL_MAX_FINGERS 8

typedef struct {
    int rx, ry, rw, rh;       /* presentation fit rect in window pixels */
    int render_w, render_h;   /* internal render size */
    int window_w, window_h;   /* window size in pixels (for normalized touch coords) */
    int trig_threshold;       /* trigger axis value treated as "pressed" */
    const arc_pad_roster *roster; /* optional: resolves pad instance id -> player */
    int32_t slot_pad[ARC_PLAYER_COUNT]; /* instance id last seen in each slot (hotplug edge tracking) */
    uint8_t trig_l[ARC_PLAYER_COUNT];
    uint8_t trig_r[ARC_PLAYER_COUNT];
    uint32_t held_btn[ARC_PLAYER_COUNT];          /* non-trigger pad buttons currently down (bit = arc_pad_btn) */
    int16_t  axis[ARC_PLAYER_COUNT][ARC_PAD_AXIS_COUNT]; /* last raw stick value per axis */
    /* SDL finger ids are 64-bit; the abstract event carries a 32-bit id. Remap
     * each active contact to a small positive token so distinct fingers can
     * never alias after narrowing and no token collides with the touch layer's
     * negative "no finger" sentinel. A SDL_FingerID is only unique within its
     * SDL_TouchID, so a contact is keyed by both (two devices can reuse an id). */
    int64_t finger_touch[ARC_SDL_MAX_FINGERS];
    int64_t finger_id[ARC_SDL_MAX_FINGERS];
    uint8_t finger_used[ARC_SDL_MAX_FINGERS];
} arc_input_sdl;

void arc_input_sdl_init(arc_input_sdl *a, int render_w, int render_h);

/* Set the fit rect (window px) + render size + window size for coordinate mapping.
 * window_w/h are needed to turn SDL's normalized touch coords into window pixels
 * before applying the fit rect (defaults to the fit rect size if non-positive). */
void arc_input_sdl_set_viewport(arc_input_sdl *a, int rx, int ry, int rw, int rh,
                                int render_w, int render_h,
                                int window_w, int window_h);

/* Optional roster so pad events carry the player index in `device`. When a slot's
 * controller changes (hotplug/reassignment) every input the adapter still shows
 * active for that slot -- held buttons, LT/RT trigger edges, and non-neutral stick
 * axes -- is released into `out` (button/trigger up events and neutral-axis events),
 * so the downstream translator does not keep anything stuck when the device vanishes.
 * Releases that do not fit in `cap` are retained (the slot is not retired) so a
 * later call drains them -- no release is ever dropped. Returns the number of
 * events written (0 if none / cap is 0). */
int arc_input_sdl_set_roster(arc_input_sdl *a, const arc_pad_roster *r,
                             uint32_t t_ms, arc_input_event *out, int cap);

/* Translate one SDL_Event into 0..cap abstract events (stamped with t_ms).
 * Returns the number written. A trigger crossing can yield one button event. */
int arc_input_sdl_translate(arc_input_sdl *a, const SDL_Event *e, uint32_t t_ms,
                            arc_input_event *out, int cap);

#endif /* ARCPORT_PLATFORM_INPUT_SDL_H */
