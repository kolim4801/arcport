/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Synthetic SDL virtual pad: keep a frontend-owned handle open until each
 * presentation exit. The shutdown hook must close it while SDL still owns it. */
#include <stdio.h>
#include "platform/coop_live_sdl.h"
#include "platform/present_sdl.h"

static int fails, shutdowns;
static arc_coop_live_sdl glue;
#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void shutdown_input(void *ctx)
{
    EXPECT(SDL_WasInit(SDL_INIT_GAMECONTROLLER) != 0);
    EXPECT(glue.pad[0] != NULL);
    EXPECT(SDL_GameControllerGetAttached(glue.pad[0]));
    arc_coop_live_sdl_shutdown(ctx);
    for (int i = 0; i < ARC_COOP_LIVE_MAX_PADS; i++) {
        EXPECT(glue.pad[i] == NULL);
        EXPECT(glue.pad_id[i] == -1);
    }
    shutdowns++;
}

int main(void)
{
#if SDL_VERSION_ATLEAST(2, 0, 14)
    /* normal exit, VIDEO init failure, texture failure,
     * present-trace open failure, and (where available) close/write failure. */
    for (int mode = 0; mode < 5; mode++) {
        if (mode == 4) {
            FILE *f = fopen("/dev/full", "r");
            if (!f) continue;
            fclose(f);
        }
        SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
        EXPECT(SDL_Init(SDL_INIT_GAMECONTROLLER) == 0);
        int device = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER,
                        SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
        EXPECT(device >= 0);
        if (device < 0) return 1;
        arc_coop_demo *demo = arc_coop_demo_create(64, 64);
        EXPECT(demo != NULL);
        if (!demo) return 1;
        arc_coop_live_sdl_init(&glue, demo, 64, 64);
        SDL_Event add = {0};
        add.type = SDL_CONTROLLERDEVICEADDED;
        add.cdevice.which = device;
        arc_coop_live_sdl_event(&glue, &add);
        EXPECT(glue.pad[0] != NULL);
        /* Do not forward queued duplicate ADDED events: this test isolates
         * lifecycle ordering with the handle already opened by the frontend. */
        arc_plat_opts o = {
            .render_w = 64, .render_h = 64, .frames = 1,
            .renderer = ARC_RENDERER_SOFTWARE,
            .event_ctx = &glue, .on_shutdown = shutdown_input,
        };
        if (mode == 1) SDL_setenv("SDL_VIDEODRIVER", "arcport-invalid", 1);
        if (mode == 2) o.render_w = -1;
        if (mode == 3) o.present_trace = "/arcport-missing-dir/trace.csv";
        if (mode == 4) o.present_trace = "/dev/full";
        int before = shutdowns;
        EXPECT(arc_plat_run(&o) == (mode == 0 ? 0 : 1));
        EXPECT(shutdowns == before + 1);
        EXPECT(SDL_WasInit(0) == 0);
        /* Repeated cleanup is harmless after the owning run has returned. */
        arc_coop_live_sdl_shutdown(&glue);
        arc_coop_demo_destroy(demo);
    }

    /* Test pad slot helpers (arc_coop_live_sdl_remember_pad & forget_pad):
     * When table is full, opening another pad handle must close it without leaking. */
    {
        EXPECT(SDL_Init(SDL_INIT_GAMECONTROLLER) == 0);
        int dev = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER,
                        SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
        EXPECT(dev >= 0);
        if (dev >= 0) {
            SDL_GameController *pads[ARC_COOP_LIVE_MAX_PADS];
            int32_t pad_ids[ARC_COOP_LIVE_MAX_PADS];
            for (int i = 0; i < ARC_COOP_LIVE_MAX_PADS; i++) {
                pads[i] = NULL;
                pad_ids[i] = -1;
            }

            SDL_GameController *c1 = SDL_GameControllerOpen(dev);
            EXPECT(c1 != NULL);
            arc_coop_live_sdl_remember_pad(pads, pad_ids, c1, 100);
            EXPECT(pads[0] == c1);
            EXPECT(pad_ids[0] == 100);

            /* Fill remaining slots with dummy non-null pointers */
            for (int i = 1; i < ARC_COOP_LIVE_MAX_PADS; i++) {
                pads[i] = (SDL_GameController *)(uintptr_t)(0x1000 + i);
                pad_ids[i] = 100 + i;
            }

            /* Table full: remember_pad on an extra opened controller closes it */
            SDL_GameController *c_extra = SDL_GameControllerOpen(dev);
            EXPECT(c_extra != NULL);
            arc_coop_live_sdl_remember_pad(pads, pad_ids, c_extra, 999);

            /* forget_pad removes the controller handle and frees the slot */
            arc_coop_live_sdl_forget_pad(pads, pad_ids, 100);
            EXPECT(pads[0] == NULL);
            EXPECT(pad_ids[0] == -1);

            /* Slot 0 is now free: remember_pad can claim it */
            SDL_GameController *c_reclaim = SDL_GameControllerOpen(dev);
            EXPECT(c_reclaim != NULL);
            arc_coop_live_sdl_remember_pad(pads, pad_ids, c_reclaim, 200);
            EXPECT(pads[0] == c_reclaim);
            EXPECT(pad_ids[0] == 200);
            arc_coop_live_sdl_forget_pad(pads, pad_ids, 200);
            EXPECT(pads[0] == NULL);
            EXPECT(pad_ids[0] == -1);
        }
        SDL_Quit();
    }
#else
    puts("skip: virtual controllers require SDL 2.0.14");
#endif
    return fails ? 1 : 0;
}
