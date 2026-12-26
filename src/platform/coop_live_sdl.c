/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/coop_live_sdl.h"

/* Re-bind the adapter to the current session roster, draining any release
 * events a changed slot owes (held buttons / non-neutral axes of a removed or
 * replaced controller) so the adapter's slot bookkeeping advances — otherwise a
 * later pad reusing that slot would have its events dropped. The releases are
 * fed through (they only neutralise stale input; the live slot is already reset
 * by arc_coop_demo_pad_removed). Loops so a small buffer still fully drains. */
static void sync_roster(arc_coop_live_sdl *g, uint32_t t)
{
    arc_input_event rel[16];
    int n;
    const arc_pad_roster *r = arc_coop_demo_roster(g->demo);
    while ((n = arc_input_sdl_set_roster(&g->adapter, r, t, rel,
                                         (int)(sizeof rel / sizeof rel[0]))) > 0) {
        for (int i = 0; i < n; i++)
            arc_coop_demo_feed(g->demo, &rel[i]);
    }
}

void arc_coop_live_sdl_init(arc_coop_live_sdl *g, arc_coop_demo *demo,
                            int render_w, int render_h)
{
    g->demo = demo;
    arc_input_sdl_init(&g->adapter, render_w, render_h);
    for (int i = 0; i < ARC_COOP_LIVE_MAX_PADS; i++) {
        g->pad[i] = NULL;
        g->pad_id[i] = -1;
    }
    /* Bind the (currently empty) session roster so the adapter resolves pad
     * instance ids to player slots; re-synced on every add/remove below. */
    sync_roster(g, 0);
}

void arc_coop_live_sdl_shutdown(void *ctx)
{
    arc_coop_live_sdl *g = ctx;
    for (int i = 0; i < ARC_COOP_LIVE_MAX_PADS; i++) {
        if (g->pad[i]) { SDL_GameControllerClose(g->pad[i]); g->pad[i] = NULL; }
        g->pad_id[i] = -1;
    }
}

void arc_coop_live_sdl_remember_pad(SDL_GameController *pads[ARC_COOP_LIVE_MAX_PADS],
                                    int32_t pad_ids[ARC_COOP_LIVE_MAX_PADS],
                                    SDL_GameController *c, int32_t id)
{
    if (!c) return;
    for (int i = 0; i < ARC_COOP_LIVE_MAX_PADS; i++) {
        if (!pads[i]) {
            pads[i] = c;
            pad_ids[i] = id;
            return;
        }
    }
    /* Table full (never with 2 players + spares): close so we do not leak. */
    SDL_GameControllerClose(c);
}

void arc_coop_live_sdl_forget_pad(SDL_GameController *pads[ARC_COOP_LIVE_MAX_PADS],
                                  int32_t pad_ids[ARC_COOP_LIVE_MAX_PADS],
                                  int32_t id)
{
    for (int i = 0; i < ARC_COOP_LIVE_MAX_PADS; i++) {
        if (pads[i] && pad_ids[i] == id) {
            SDL_GameControllerClose(pads[i]);
            pads[i] = NULL;
            pad_ids[i] = -1;
            return;
        }
    }
}

/* Remember an opened handle so it can be closed on removal. */
static void remember(arc_coop_live_sdl *g, SDL_GameController *c, int32_t id)
{
    arc_coop_live_sdl_remember_pad(g->pad, g->pad_id, c, id);
}

static void forget(arc_coop_live_sdl *g, int32_t id)
{
    arc_coop_live_sdl_forget_pad(g->pad, g->pad_id, id);
}

void arc_coop_live_sdl_event(void *ctx, const union SDL_Event *uev)
{
    arc_coop_live_sdl *g = (arc_coop_live_sdl *)ctx;
    const SDL_Event *ev = (const SDL_Event *)uev;
    uint32_t t = SDL_GetTicks(); /* wall-clock stamp for event edges, not the sim clock */

    switch (ev->type) {
    case SDL_CONTROLLERDEVICEADDED: {
        /* ADDED carries a device index; open it and key by the stable instance
         * id so hot-plug reconnect resumes the same player (D-039). */
        SDL_GameController *c = SDL_GameControllerOpen(ev->cdevice.which);
        if (!c) break;
        SDL_Joystick *j = SDL_GameControllerGetJoystick(c);
        int32_t id = (int32_t)SDL_JoystickInstanceID(j);
        remember(g, c, id);
        arc_coop_demo_pad_added(g->demo, id);
        /* Re-sync the adapter roster so this pad's axis/button events resolve to
         * its player slot (and a changed slot releases stuck input). */
        sync_roster(g, t);
        break;
    }
    case SDL_CONTROLLERDEVICEREMOVED: {
        /* REMOVED carries the instance id directly. */
        int32_t id = (int32_t)ev->cdevice.which;
        arc_coop_demo_pad_removed(g->demo, id);
        sync_roster(g, t);
        forget(g, id);
        break;
    }
    default: {
        arc_input_event out[8];
        int n = arc_input_sdl_translate(&g->adapter, ev, t, out,
                                        (int)(sizeof out / sizeof out[0]));
        for (int i = 0; i < n; i++)
            arc_coop_demo_feed(g->demo, &out[i]);
        break;
    }
    }
}
