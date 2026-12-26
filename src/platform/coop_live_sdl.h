/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Live couch co-op SDL binding (B-056 part a).
 *
 * The thin, SDL-aware glue between the present loop's event stream and the
 * SDL-free live-input layer (src/coop/live_input.c). It owns the SDL
 * GameController handles, converts SDL controller add/remove into stable pad
 * instance ids (added carries a device index, removed carries the instance id),
 * and routes axis/button events through the existing SDL->abstract adapter
 * (src/platform/input_sdl.c) into arc_coop_demo. No sim logic lives here — it is
 * the only place SDL meets the co-op session, mirroring input_sdl's role for the
 * pure input core (CLAUDE.md / D-039). It is wired by main.c for --coop --window
 * and plugged into arc_plat_opts.on_event; arcplat itself stays coop-free.
 */
#ifndef ARCPORT_PLATFORM_COOP_LIVE_SDL_H
#define ARCPORT_PLATFORM_COOP_LIVE_SDL_H
#include <SDL.h>
#include "platform/input_sdl.h"
#include "coop/coopdemo.h"

/* Up to this many physical controllers tracked at once (open handles). Two are
 * used (P1/P2); spares tolerate a third pad being plugged without aliasing. */
#define ARC_COOP_LIVE_MAX_PADS 8

typedef struct {
    arc_coop_demo *demo;          /* the live demo this routes into */
    arc_input_sdl  adapter;       /* SDL axis/button -> abstract events */
    SDL_GameController *pad[ARC_COOP_LIVE_MAX_PADS];
    int32_t pad_id[ARC_COOP_LIVE_MAX_PADS]; /* instance id per open handle, -1 free */
} arc_coop_live_sdl;

/* Bind the glue to a live demo. render_w/h size the adapter's coordinate map
 * (pad axes ignore it, but mouse/touch fall through the same adapter). */
void arc_coop_live_sdl_init(arc_coop_live_sdl *g, arc_coop_demo *demo,
                            int render_w, int render_h);

/* Close any still-open controller handles before SDL teardown. Also usable as
 * arc_plat_opts.on_shutdown (ctx is arc_coop_live_sdl*). */
void arc_coop_live_sdl_shutdown(void *ctx);

/* arc_frame_event_fn: handle one SDL event (controller add/remove + stick/dpad).
 * `ctx` is the arc_coop_live_sdl*. */
void arc_coop_live_sdl_event(void *ctx, const union SDL_Event *ev);

/* Pad slot management helpers (shared by coop_live_sdl and main.c real_map): */
/* Store an opened controller in the first free slot, or close it if full. */
void arc_coop_live_sdl_remember_pad(SDL_GameController *pads[ARC_COOP_LIVE_MAX_PADS],
                                    int32_t pad_ids[ARC_COOP_LIVE_MAX_PADS],
                                    SDL_GameController *c, int32_t id);

/* Close and remove a controller by instance id. */
void arc_coop_live_sdl_forget_pad(SDL_GameController *pads[ARC_COOP_LIVE_MAX_PADS],
                                  int32_t pad_ids[ARC_COOP_LIVE_MAX_PADS],
                                  int32_t id);

#endif /* ARCPORT_PLATFORM_COOP_LIVE_SDL_H */
