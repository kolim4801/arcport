/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Scripted deterministic demo driving the fixed-ms clock and writing a trace
 * (B-041). The time source is scripted (not the wall clock), so the same
 * parameters always produce a byte-identical trace, on any architecture. This
 * backs `--trace` and the determinism ctest (run twice, compare files). */
#ifndef ARCPORT_DEMO_H
#define ARCPORT_DEMO_H

/* Run `frames` presentation steps, advancing the logic clock from a scripted
 * source and rendering the placeholder scene at each step; emit one row per
 * logic tick and one per frame (with the scene checksum) to `trace_path`
 * ("-" = stdout). `render_w`/`render_h` are the internal surface size.
 * Returns 0 on success. */
int arc_demo_run(const char *trace_path, int frames, int render_w, int render_h);

#endif
