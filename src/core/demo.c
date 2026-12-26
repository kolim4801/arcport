/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/demo.h"
#include "core/clock.h"
#include "core/scene.h"
#include "core/compose.h"
#include "core/compositor.h"
#include "core/trace.h"
#include <stdlib.h>

/* Scripted time source: returns `ms`, which the driver bumps per frame. */
typedef struct { uint64_t ms; } scripted_time;
static uint64_t scripted_now(void *user) { return ((scripted_time *)user)->ms; }

/* Fixed per-frame real-time step (ms). 16 ms of wall time per presented frame
 * at the 60 Hz cap; with a 10 ms logic tick this yields a deterministic, uneven
 * 1-or-2 ticks per frame, which is exactly the decoupling we want to exercise. */
#define DEMO_FRAME_MS 16u

int arc_demo_run(const char *trace_path, int frames, int render_w, int render_h)
{
    if (frames < 0 || render_w <= 0 || render_h <= 0) return -1;

    uint32_t *buf = malloc((size_t)render_w * render_h * sizeof(uint32_t));
    if (!buf) return -1;

    arc_trace tr;
    if (arc_trace_open(&tr, trace_path) != 0) { free(buf); return -1; }

    scripted_time st = { 0 };
    arc_clock clk;
    arc_clock_init(&clk, scripted_now, &st, ARC_LOGIC_TICK_MS);

    /* Checksum the same composed frame the present backend displays (D-032)
     * rather than a separate scene, so trace determinism and parity captures
     * exercise exactly what is shown. The surface is advanced one frame at a
     * time, matching the presentation loop. */
    arc_surface surf;
    arc_surface_init(&surf, buf, render_w, render_h);
    arc_compose_init(&surf);

    /* Encode the internal size into the start row so a size change is visible in
     * the trace (and in a parity diff) without a floating-point column. */
    arc_trace_event(&tr, 0, 0, "start", (int64_t)render_w * 10000 + render_h);

    for (int f = 0; f < frames; f++) {
        st.ms = (uint64_t)(f + 1) * DEMO_FRAME_MS;
        uint32_t due = arc_clock_advance(&clk);
        for (uint32_t i = 0; i < due; i++) {
            uint64_t tk = clk.ticks - due + i + 1;
            arc_trace_event(&tr, tk, (tk) * ARC_LOGIC_TICK_MS, "tick", 0);
        }
        arc_compose_frame(&surf, f);
        uint32_t sum = arc_scene_checksum(buf, render_w, render_h);
        arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk),
                        "frame", (int64_t)sum);
    }

    arc_trace_event(&tr, arc_clock_ticks(&clk), arc_clock_sim_ms(&clk),
                    "end", (int64_t)arc_clock_ticks(&clk));

    int rc = arc_trace_close(&tr);
    free(buf);
    return rc;
}
