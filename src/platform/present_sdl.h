/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SDL2 presentation path (B-002).
 *
 * Presents an ARGB8888 streaming texture with linear filtering or a GPU scene
 * in the arc_present_fit rect. Interactive software pacing follows the display
 * refresh rate, with a 60 Hz default.
 *
 * The options struct is plain data so main.c can populate it even in a headless
 * build (no SDL); arc_plat_run itself is only linked when SDL2 is present. */
#ifndef ARCPORT_PRESENT_SDL_H
#define ARCPORT_PRESENT_SDL_H
#include <stdint.h>
#include "core/compositor.h" /* arc_surface */
#include "core/artcache.h"   /* arc_cache_stats (B-058 --stats art-cache hook) */

/* Per-frame compositor producer. `ctx` is opaque; composes frame index `frame`
 * into the caller-owned `arc_surface` (painting pixels and marking the dirty
 * region) exactly as the default demo compositor does. NULL => the default
 * compositor scene (arc_compose_frame). Lets the co-op integration demo
 * (src/coop/coopdemo) drive the present path through the same surface + dirty-
 * rect upload pipeline, without arcplat taking a link dependency on the co-op
 * libs (main.c wires it). */
typedef void (*arc_frame_compose_fn)(void *ctx, arc_surface *s, uint64_t frame);

/* Optional per-SDL-event hook for live input (B-056). When set, the present
 * loop also initialises the GAMECONTROLLER subsystem and hands every polled
 * SDL_Event to on_event(event_ctx, &ev) after its own QUIT/ESC handling, so a
 * frontend can route controller add/remove + stick/dpad into the sim without
 * arcplat taking a link dependency on the input/coop libs (main.c wires it).
 * SDL_Event is a union; it is forward-declared here so this header stays
 * SDL-free for the headless build (which still includes it from main.c). */
union SDL_Event;
typedef void (*arc_frame_event_fn)(void *ctx, const union SDL_Event *ev);

/* AUTO prefers GL on desktop and GLES2 on ARM. GLES2 forces GLES2 with a
 * software fallback. SOFTWARE forces software. GPU forces the hardware GPU
 * scene hook when available. */
enum arc_renderer_mode {
    ARC_RENDERER_AUTO = 0,
    ARC_RENDERER_GLES2 = 1,
    ARC_RENDERER_SOFTWARE = 2,
    ARC_RENDERER_GPU = 3
};

typedef struct {
    int render_w, render_h; /* internal surface size */
    int win_w, win_h;       /* initial window size (0 => render size) */
    int frames;             /* >0: render N frames headless then exit (tests) */
    int fullscreen;         /* fullscreen-desktop */
    int vsync;              /* request hardware vsync */
    int stats;              /* print perf stats at exit (--stats) */
    const char *stats_csv;  /* NULL or path: write the perf-budget CSV (B-042) */
    int renderer;           /* enum arc_renderer_mode */
    arc_frame_compose_fn compose; /* NULL => default compositor scene */
    void *compose_ctx;            /* passed to compose */
    int (*should_stop)(void *ctx); /* optional early-exit predicate, receives compose_ctx */
    const char *present_trace; /* NULL or CSV path: MEASURED present timestamps
                                * (oracle schema idx,event,value,wall_ms) */
    int present_delay_ms;   /* test-only: extra stall after each present (0) */
    arc_frame_event_fn on_event; /* NULL => no live input; else gets every event */
    void *event_ctx;            /* passed to on_event and on_shutdown */
    /* Called exactly once on every return, before SDL subsystem teardown.
     * Releases frontend-owned SDL resources; event_ctx must already be ready. */
    void (*on_shutdown)(void *ctx);
    /* Optional decoded-ART cache stats source (B-058): when set and --stats is
     * on, the present loop snapshots it at exit and folds hit/miss/evict/bytes
     * into the --stats report. Returns 0 on success. Keeps arcplat free of any
     * arcart/arcfmt link dependency (main.c wires it). */
    int (*art_stats)(void *ctx, arc_cache_stats *out);
    void *art_stats_ctx;
    int esc_no_quit; /* 1 = let on_event handle ESC (in-game menus/modals) */
    /* Draw into the window and restore renderer state before returning.
     * Return 0 to present the GPU frame or nonzero for CPU fallback. */
    int (*gpu_render)(void *ctx, void *sdl_renderer, const arc_rect *dst_rect, uint64_t frame);
    void *gpu_ctx;
    /* Called once on every return, before any renderer resources are destroyed. */
    void (*gpu_shutdown)(void *ctx);
} arc_plat_opts;

/* Run the present loop. Returns a process exit code (0 = ok). */
int arc_plat_run(const arc_plat_opts *o);

#endif
