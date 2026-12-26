/* SPDX-License-Identifier: GPL-3.0-or-later */
#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif
#include "platform/present_sdl.h"
#include "core/present.h"
#include "core/compositor.h"
#include "core/compose.h"
#include "core/scene.h"
#include "core/clock.h"
#include "core/stats.h"
#include "core/perf.h"
#include <SDL.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint32_t plat_query_refresh_hz(SDL_Window *win)
{
    if (!win) return ARC_PRESENT_HZ;
    int disp = SDL_GetWindowDisplayIndex(win);
    SDL_DisplayMode dm;
    if (disp >= 0 && SDL_GetCurrentDisplayMode(disp, &dm) == 0 &&
        dm.refresh_rate >= 30 && dm.refresh_rate <= 480)
        return (uint32_t)dm.refresh_rate;
    return ARC_PRESENT_HZ;
}

/* SDL may ignore the hint and return a different accelerated backend. */
static SDL_Renderer *try_driver(SDL_Window *win, int vsync, const char *driver)
{
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, driver);
    Uint32 flags = SDL_RENDERER_ACCELERATED | (vsync ? SDL_RENDERER_PRESENTVSYNC : 0);
    SDL_Renderer *r = SDL_CreateRenderer(win, -1, flags);
    if (!r) return NULL;
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(r, &info) == 0 && SDL_strcmp(info.name, driver) == 0)
        return r;
    SDL_DestroyRenderer(r);
    return NULL;
}

static SDL_Renderer *create_renderer(SDL_Window *win, int vsync, int mode)
{
    Uint32 vflag = vsync ? SDL_RENDERER_PRESENTVSYNC : 0;
    SDL_SetHint(SDL_HINT_RENDER_BATCHING, "1");

    if (mode == ARC_RENDERER_SOFTWARE) {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
        return SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE | vflag);
    }
    if (mode == ARC_RENDERER_GLES2) {
        SDL_Renderer *r = try_driver(win, vsync, "opengles2");
        if (r) return r;
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                    "GLES2 renderer unavailable (%s); falling back", SDL_GetError());
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
        return SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE | vflag);
    }

#if defined(__APPLE__)
    SDL_Renderer *r = try_driver(win, vsync, "metal");
    if (!r) r = try_driver(win, vsync, "opengl");
    if (!r) r = try_driver(win, vsync, "opengles2");
#elif defined(__arm__) || defined(__aarch64__)
    SDL_Renderer *r = try_driver(win, vsync, "opengles2");
    if (!r) r = try_driver(win, vsync, "opengl");
#else
    SDL_Renderer *r = try_driver(win, vsync, "opengl");
    if (!r) r = try_driver(win, vsync, "opengles2");
#endif
    if (!r) {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, "");
        r = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | vflag);
        if (!r) r = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE | vflag);
    }
    return r;
}

/* Tear down the VIDEO subsystem. If the audio backend still holds the AUDIO
 * subsystem (music playing over the window), quit only VIDEO and let
 * arc_audio_close do the final SDL_Quit(); otherwise we are the last user, so
 * SDL_Quit() fully (frees SDL's global/D-Bus state — leak-clean under ASan). */
static void plat_teardown(const arc_plat_opts *o, SDL_Window *win,
                          SDL_Renderer *ren, SDL_Texture *tex)
{
    if (o->gpu_shutdown) o->gpu_shutdown(o->gpu_ctx);
    if (tex) SDL_DestroyTexture(tex);
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    if (o->on_shutdown) o->on_shutdown(o->event_ctx);
    if (SDL_WasInit(SDL_INIT_GAMECONTROLLER))
        SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER); /* live input (B-056) */
    if (SDL_WasInit(SDL_INIT_AUDIO))
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    else
        SDL_Quit();
}

int arc_plat_run(const arc_plat_opts *o)
{
    int headless = o->frames > 0;
    if (headless && !SDL_getenv("SDL_VIDEODRIVER"))
        SDL_setenv("SDL_VIDEODRIVER", "dummy", 1); /* tests: no display needed */

    /* Make our backend/fallback diagnostics visible (VIDEO warnings are
     * suppressed by default) so the GLES2 path can be confirmed on the VIM1S. */
    SDL_LogSetAllPriority(SDL_LOG_PRIORITY_INFO);

    /* Init VIDEO (SDL_Init, not just SDL_InitSubSystem, so SDL registers the
     * global cleanup SDL_Quit relies on — otherwise its cached D-Bus connection
     * leaks under ASan). Audio, when present, is a separate subsystem the audio
     * backend owns, so teardown below only drops VIDEO when music is playing. */
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "SDL_Init(VIDEO): %s", SDL_GetError());
        plat_teardown(o, NULL, NULL, NULL);
        return 1;
    }

    /* Live input (B-056): bring up the GameController subsystem so pad add/remove
     * + axis/button events flow to o->on_event. Non-fatal if unavailable (a
     * headless/no-pad run just gets no controller events). plat_teardown drops it. */
    if (o->on_event && SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT,
                    "GameController init failed (%s); no live pad input",
                    SDL_GetError());

    int win_w = o->win_w > 0 ? o->win_w : o->render_w;
    int win_h = o->win_h > 0 ? o->win_h : o->render_h;
    Uint32 wflags = SDL_WINDOW_RESIZABLE;
    if (!headless) wflags |= SDL_WINDOW_ALLOW_HIGHDPI;
    if (o->fullscreen) wflags |= SDL_WINDOW_FULLSCREEN_DESKTOP;

    SDL_Window *win = SDL_CreateWindow("arcport (harness)",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       win_w, win_h, wflags);
    if (!win) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "SDL_CreateWindow: %s", SDL_GetError());
        plat_teardown(o, NULL, NULL, NULL);
        return 1;
    }

    if (o->on_event) {
        SDL_Event sev;
        memset(&sev, 0, sizeof sev);
        sev.type = SDL_WINDOWEVENT;
        sev.window.event = SDL_WINDOWEVENT_SIZE_CHANGED;
        SDL_GetWindowSize(win, &sev.window.data1, &sev.window.data2);
        o->on_event(o->event_ctx, &sev);
    }

    SDL_Renderer *ren = create_renderer(win, o->vsync, o->renderer);
    if (!ren) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "SDL_CreateRenderer: %s", SDL_GetError());
        plat_teardown(o, win, NULL, NULL);
        return 1;
    }

    arc_stats st;
    arc_stats_init(&st);
    SDL_RendererInfo info = {0};
    if (SDL_GetRendererInfo(ren, &info) == 0) {
        arc_stats_renderer(&st, info.name);
        SDL_Log("renderer backend: %s (%s)", info.name,
                (info.flags & SDL_RENDERER_ACCELERATED) ? "accelerated" : "software");
        if (o->renderer == ARC_RENDERER_GLES2 && SDL_strcmp(info.name, "opengles2") != 0)
            SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "not using GLES2 (got '%s')", info.name);
    } else {
        info.flags = 0;
    }
    int hw_vsync = !headless && o->vsync && (info.flags & SDL_RENDERER_PRESENTVSYNC) != 0;
    if (hw_vsync && (SDL_strcmp(info.name, "opengl") == 0 ||
                     SDL_strcmp(info.name, "opengles2") == 0)) {
        if (SDL_GL_SetSwapInterval(-1) < 0) (void)SDL_GL_SetSwapInterval(1);
    }
    int use_gpu = o->gpu_render != NULL &&
                  (o->renderer == ARC_RENDERER_GPU ||
                   (!headless && o->renderer != ARC_RENDERER_SOFTWARE &&
                    (info.flags & SDL_RENDERER_ACCELERATED) != 0 &&
                    (info.flags & SDL_RENDERER_TARGETTEXTURE) != 0));

    uint32_t pace_hz = headless ? ARC_PRESENT_HZ : plat_query_refresh_hz(win);

    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STREAMING,
                                         o->render_w, o->render_h);
    if (!tex) {
        SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "SDL_CreateTexture: %s", SDL_GetError());
        plat_teardown(o, win, ren, NULL);
        return 1;
    }
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear); /* D-006 linear filter */

    uint32_t *buf = malloc((size_t)o->render_w * o->render_h * sizeof(uint32_t));
    if (!buf) {
        plat_teardown(o, win, ren, tex);
        return 1;
    }

    /* Per-frame time samples for p50/p99 (B-042). Allocate once (never per
     * frame, D-036): exactly `frames` for a bounded headless run, else a ring
     * that keeps the most recent window for an open window. */
    uint32_t *frame_samples = NULL;
    if (o->stats || o->stats_csv) {
        size_t cap = o->frames > 0 ? (size_t)o->frames : 8192u;
        frame_samples = malloc(cap * sizeof *frame_samples);
        if (frame_samples) arc_stats_set_samples(&st, frame_samples, cap);
    }
    uint64_t base_ms = arc_time_monotonic_ms(NULL);
    Uint64 perf_freq = SDL_GetPerformanceFrequency();
    double ms_per_count = perf_freq > 0 ? (1000.0 / (double)perf_freq) : 0.0;
    Uint64 frame_ticks = perf_freq > 0 ? (perf_freq / pace_hz) : 1u;
    if (frame_ticks == 0u) frame_ticks = 1u;

    /* Software-composite into one ARGB surface (D-032); the compositor tracks a
     * dirty rect so we upload only the changed rows/rects, not the whole frame. */
    arc_surface surf;
    arc_surface_init(&surf, buf, o->render_w, o->render_h);
    arc_compose_init(&surf);
    const int pitch = o->render_w * (int)sizeof(uint32_t);

    /* --present-trace: one row per real SDL_RenderPresent, timestamped from
     * the monotonic performance counter (wall clock, NOT the logic clock), in
     * the oracle capture schema so oracle-metrics can compare it directly. */
    FILE *ptr = NULL;
    Uint64 pt_base = SDL_GetPerformanceCounter();
    long long pt_prev = -1, pt_idx = 0;
    if (o->present_trace) {
        ptr = fopen(o->present_trace, "w");
        if (!ptr) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "cannot write %s", o->present_trace);
            free(frame_samples);
            free(buf);
            plat_teardown(o, win, ren, tex);
            return 1;
        }
        fputs("idx,event,value,wall_ms\n", ptr);
    }

    arc_perf_proc cpu_start;
    arc_perf_sample_proc(&cpu_start, 0.0);
    base_ms = arc_time_monotonic_ms(NULL);
    int running = 1;
    Uint64 pace_base = SDL_GetPerformanceCounter();
    Uint64 pace_frame = 0;
    for (uint64_t frame = 0; running; frame++) {
        Uint64 t0 = SDL_GetPerformanceCounter();

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (!headless && ev.type == SDL_WINDOWEVENT) {
                if (ev.window.event == SDL_WINDOWEVENT_MOVED ||
                 ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
#if SDL_VERSION_ATLEAST(2, 0, 18)
                 ev.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED ||
#endif
                 ev.window.event == SDL_WINDOWEVENT_RESIZED) {
                    uint32_t new_hz = plat_query_refresh_hz(win);
                    if (new_hz != pace_hz) {
                        pace_hz = new_hz;
                        frame_ticks = perf_freq > 0 ? (perf_freq / pace_hz) : 1u;
                        if (frame_ticks == 0u) frame_ticks = 1u;
                    }
                }
                if (ev.window.event == SDL_WINDOWEVENT_MOVED ||
                    ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
#if SDL_VERSION_ATLEAST(2, 0, 18)
                    ev.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED ||
#endif
                    ev.window.event == SDL_WINDOWEVENT_RESIZED ||
                    ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                    ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                    ev.window.event == SDL_WINDOWEVENT_RESTORED) {
                    pace_base = SDL_GetPerformanceCounter();
                    pace_frame = 0;
                }
            }
            if (ev.type == SDL_QUIT) running = 0;
            if (!o->esc_no_quit && ev.type == SDL_KEYDOWN &&
                ev.key.keysym.sym == SDLK_ESCAPE) {
                running = 0;
            }
            /* Hand every event to the live-input frontend (controller add/remove
             * + stick/dpad), which translates it SDL-free into the sim. */
            if (o->on_event) o->on_event(o->event_ctx, &ev);
        }

        int out_w = 0, out_h = 0;
        SDL_GetRendererOutputSize(ren, &out_w, &out_h);
        arc_rect fit = arc_present_fit(o->render_w, o->render_h, out_w, out_h);
        SDL_Rect dst = { fit.x, fit.y, fit.w, fit.h };

        int used_gpu_this_frame = 0;
        if (use_gpu) {
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            if (o->gpu_render(o->gpu_ctx, ren, &fit, frame) == 0) {
                SDL_RenderPresent(ren);
                used_gpu_this_frame = 1;
            }
        }
        if (!used_gpu_this_frame) {
            if (o->compose) {
                o->compose(o->compose_ctx, &surf, frame);
            } else if (o->stats) {
                /* Match the co-op scene for the --stats 1P baseline (CR #18). */
                arc_scene_render(surf.px, surf.w, surf.h, (int)frame);
                arc_surface_dirty_all(&surf);
            } else {
                arc_compose_frame(&surf, (int)frame);
            }

            arc_rect d;
            if (arc_surface_dirty_rect(&surf, &d)) {
                SDL_Rect ur = { d.x, d.y, d.w, d.h };
                const uint32_t *src = buf + (size_t)d.y * o->render_w + d.x;
                void *pixels;
                int tex_pitch;
                int uploaded = 1;
                if (SDL_LockTexture(tex, &ur, &pixels, &tex_pitch) == 0) {
                    if (d.w == o->render_w && tex_pitch == pitch) {
                        memcpy(pixels, src, (size_t)d.h * (size_t)pitch);
                    } else {
                        size_t row_bytes = (size_t)d.w * sizeof(uint32_t);
                        for (int y = 0; y < d.h; y++) {
                            memcpy((unsigned char *)pixels + (size_t)y * (size_t)tex_pitch,
                                   (const unsigned char *)src + (size_t)y * (size_t)pitch,
                                   row_bytes);
                        }
                    }
                    SDL_UnlockTexture(tex);
                } else {
                    uploaded = SDL_UpdateTexture(tex, &ur, src, pitch) == 0;
                }
                if (uploaded) {
                    arc_stats_upload(&st, (uint64_t)d.w * (uint64_t)d.h * sizeof(uint32_t));
                    arc_surface_mark_clean(&surf);
                } else {
                    SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                                "SDL_UpdateTexture failed (%s); retrying region next frame",
                                SDL_GetError());
                }
            }

            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); /* letterbox/pillarbox bars */
            SDL_RenderClear(ren);
            SDL_RenderCopy(ren, tex, NULL, &dst);
            SDL_RenderPresent(ren);
        }
        if (o->present_delay_ms > 0) SDL_Delay((Uint32)o->present_delay_ms);

        Uint64 t1 = SDL_GetPerformanceCounter();
        if (ptr) {
            long long ms = (long long)((double)(t1 - pt_base) * ms_per_count);
            /* The schema needs strictly increasing integer ms; a second present
             * inside the same ms (unpaced) is dropped, never re-timed. */
            if (ms > pt_prev) {
                fprintf(ptr, "%lld,present,0,%lld\n", pt_idx++, ms);
                pt_prev = ms;
            }
        }
        arc_stats_frame(&st, (double)(t1 - t0) * ms_per_count);

        if (headless && (int)(frame + 1) >= o->frames) running = 0;
        if (running && o->should_stop && o->should_stop(o->compose_ctx)) running = 0;

        /* Hardware VSync owns pacing unless an explicit delay is requested. */
        if (running && (!hw_vsync || o->present_delay_ms > 0)) {
            pace_frame++;
            Uint64 target = pace_base + pace_frame * frame_ticks;
            Uint64 now_cnt = SDL_GetPerformanceCounter();
            if (now_cnt > target + frame_ticks) {
                pace_base = now_cnt;
                pace_frame = 0;
            } else if (now_cnt < target) {
                double rem_ms = (double)(target - now_cnt) * ms_per_count;
                if (headless) {
#if !defined(_WIN32)
                    uint64_t rem_ns = (uint64_t)((target - now_cnt) * ms_per_count * 1000000.0);
                    struct timespec ts = { (time_t)(rem_ns / 1000000000ULL),
                                           (long)(rem_ns % 1000000000ULL) };
                    nanosleep(&ts, NULL);
#else
                    Uint32 delay_ms = (Uint32)rem_ms;
                    if (delay_ms > 0u) SDL_Delay(delay_ms);
#endif
                } else {
                if (rem_ms > 2.5) SDL_Delay((Uint32)(rem_ms - 2.0));
#if !defined(_WIN32)
                for (;;) {
                    Uint64 n2 = SDL_GetPerformanceCounter();
                    if (n2 >= target) break;
                    double left_us = (double)(target - n2) * ms_per_count * 1000.0;
                    if (left_us <= 250.0) break;
                    struct timespec ts = { 0, 200000L };
                    nanosleep(&ts, NULL);
                }
#endif
                while (SDL_GetPerformanceCounter() < target) SDL_Delay(0);
                }
            }
        }
    }

    arc_perf_proc pp;
    double wall_ms = (double)(arc_time_monotonic_ms(NULL) - base_ms);
    arc_perf_sample_proc(&pp, wall_ms);
    arc_perf_proc_elapsed(&pp, &cpu_start);
    int result = 0;
    /* Fold the live decoded-asset cache counters into the report (B-058). */
    if (o->art_stats) {
        arc_cache_stats cs;
        if (o->art_stats(o->art_stats_ctx, &cs) == 0)
            arc_stats_artcache_stats(&st, &cs);
    }
    if (o->stats) arc_stats_report(&st, stdout);
    if (o->stats_csv) {
        /* wall time of the whole present loop (monotonic ms, NOT the logic
         * clock) so the CSV's cpu_util_cores ratio is meaningful. */
        if (arc_perf_write_csv_path(o->stats_csv, &st, &pp) != 0) {
            result = 1;
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "could not write --stats-csv %s", o->stats_csv);
        }
    }
    if (ptr && fclose(ptr) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "write failed: %s", o->present_trace);
        result = 1;
    }

    free(frame_samples);
    free(buf);
    plat_teardown(o, win, ren, tex);
    return result;
}
