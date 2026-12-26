/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Acceptance and regression tests for real map support in arcport (B-103, D-120).
 *
 * Exercises:
 *   1. Headless internal screenshot with --data and --map-index:
 *      - Returns rc 0, writes non-empty PNG.
 *      - Deterministic (multiple runs produce byte-identical PNG).
 *      - Matches arcport-fmt render composed frame output byte-for-byte.
 *   2. --stats line present with 0 fallbacks on clean synthetic map.
 *   3. --no-objects renders ground-only layer, matching arcport-fmt render without objects.
 *   4. arc_real_map_scene_set_center unit test:
 *      - Moving and returning gives identical frame.
 *      - Bounds clamping works at map edges (negative and overflow).
 *   5. Error paths:
 *      - Missing data directory (rc 1)
 *      - Out-of-range map index (rc 1)
 *      - Conflicting flags / bad syntax (rc 2)
 *
 * Usage: test_arcport_realmap <arcport-bin> <arcport-fmt-bin> <scratch-dir>
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "synthetic_install.h"
#include "map/mapscene.h"
#include "map/mapscene_vfs.h"
#include "vfs/vfs.h"

static int fails = 0;
#define EXPECT(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

static char *read_file_bytes(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) { return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0';
    fclose(f);
    if (len_out) { *len_out = rd; }
    return buf;
}

static char *run_capture(const char *cmd, const char *scratch, int *exit_code)
{
    char out_path[1024];
    snprintf(out_path, sizeof out_path, "%s/cmd_output.txt", scratch);
    char full_cmd[8192];
    snprintf(full_cmd, sizeof full_cmd, "%s > \"%s\" 2>&1", cmd, out_path);
    int rc = system(full_cmd);
    if (exit_code) {
        if (WIFEXITED(rc)) {
            *exit_code = WEXITSTATUS(rc);
        } else {
            *exit_code = -1;
        }
    }
    return read_file_bytes(out_path, NULL);
}

static void test_set_center_unit(const char *data_dir)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return; }

    arc_real_map_vfs_scene rms_vfs;
    EXPECT(arc_real_map_vfs_scene_open(&rms_vfs, v, "maps\\map0",
                                       320, 240, 1, 32, 32, 1) == 0);
    EXPECT(rms_vfs.rms.center_tx == 32);
    EXPECT(rms_vfs.rms.center_ty == 32);

    uint32_t *px_orig = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
    uint32_t *px_moved = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
    uint32_t *px_back = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
    EXPECT(px_orig != NULL && px_moved != NULL && px_back != NULL);

    arc_surface s_orig, s_moved, s_back;
    arc_surface_init(&s_orig, px_orig, 320, 240);
    arc_surface_init(&s_moved, px_moved, 320, 240);
    arc_surface_init(&s_back, px_back, 320, 240);

    /* Render initial frame at (32, 32) */
    EXPECT(arc_real_map_scene_render(&rms_vfs.rms, &s_orig) == 0);

    /* Move center to (40, 40) */
    EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, 40, 40) == 0);
    EXPECT(rms_vfs.rms.center_tx == 40);
    EXPECT(rms_vfs.rms.center_ty == 40);
    EXPECT(arc_real_map_scene_render(&rms_vfs.rms, &s_moved) == 0);

    /* Frame rendered at (40, 40) must differ from (32, 32) */
    EXPECT(memcmp(px_orig, px_moved, 320 * 240 * sizeof(uint32_t)) != 0);

    /* Move center back to (32, 32) */
    EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, 32, 32) == 0);
    EXPECT(rms_vfs.rms.center_tx == 32);
    EXPECT(rms_vfs.rms.center_ty == 32);
    EXPECT(arc_real_map_scene_render(&rms_vfs.rms, &s_back) == 0);

    /* Frame rendered after returning must be 100% byte-identical to initial */
    EXPECT(memcmp(px_orig, px_back, 320 * 240 * sizeof(uint32_t)) == 0);

    /* Test clamping at minimum bounds */
    EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, -10, -50) == 0);
    EXPECT(rms_vfs.rms.center_tx == 0);
    EXPECT(rms_vfs.rms.center_ty == 0);

    /* Test clamping at maximum bounds */
    EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, 9999, 9999) == 0);
    EXPECT(rms_vfs.rms.center_tx == (int)rms_vfs.map_w - 1);
    EXPECT(rms_vfs.rms.center_ty == (int)rms_vfs.map_h - 1);

    free(px_orig);
    free(px_moved);
    free(px_back);
    arc_real_map_vfs_scene_close(&rms_vfs);
    arc_vfs_close(v);
}

static void test_scroll_clamp_reversing(const char *data_dir)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return; }

    arc_real_map_vfs_scene rms_vfs;
    EXPECT(arc_real_map_vfs_scene_open(&rms_vfs, v, "maps\\map0",
                                       320, 240, 1, 0, 0, 1) == 0);

    /* Non-coop window scroll logic from real_map_compose:
     *   st->center_tx += p1.dx;
     *   st->center_ty += p1.dy;
     *   arc_real_map_scene_set_center(&st->rms_vfs.rms, st->center_tx, st->center_ty);
     *   st->center_tx = st->rms_vfs.rms.center_tx;
     *   st->center_ty = st->rms_vfs.rms.center_ty;
     */
    int center_tx = rms_vfs.rms.center_tx;
    int center_ty = rms_vfs.rms.center_ty;
    EXPECT(center_tx == 0 && center_ty == 0);

    /* Push past minimum edge (0,0) 10 times */
    for (int i = 0; i < 10; i++) {
        center_tx += -1;
        center_ty += -1;
        EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, center_tx, center_ty) == 0);
        center_tx = rms_vfs.rms.center_tx;
        center_ty = rms_vfs.rms.center_ty;
    }
    EXPECT(center_tx == 0);
    EXPECT(center_ty == 0);

    /* Step back once: must move by exactly one tile without stalling */
    center_tx += 1;
    center_ty += 1;
    EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, center_tx, center_ty) == 0);
    center_tx = rms_vfs.rms.center_tx;
    center_ty = rms_vfs.rms.center_ty;
    EXPECT(center_tx == 1);
    EXPECT(center_ty == 1);

    /* Push to maximum edge */
    int max_tx = (int)rms_vfs.map_w - 1;
    int max_ty = (int)rms_vfs.map_h - 1;
    EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, max_tx, max_ty) == 0);
    center_tx = rms_vfs.rms.center_tx;
    center_ty = rms_vfs.rms.center_ty;
    EXPECT(center_tx == max_tx && center_ty == max_ty);

    /* Push past maximum edge 10 times */
    for (int i = 0; i < 10; i++) {
        center_tx += 1;
        center_ty += 1;
        EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, center_tx, center_ty) == 0);
        center_tx = rms_vfs.rms.center_tx;
        center_ty = rms_vfs.rms.center_ty;
    }
    EXPECT(center_tx == max_tx);
    EXPECT(center_ty == max_ty);

    /* Step back once: must move by exactly one tile */
    center_tx += -1;
    center_ty += -1;
    EXPECT(arc_real_map_scene_set_center(&rms_vfs.rms, center_tx, center_ty) == 0);
    center_tx = rms_vfs.rms.center_tx;
    center_ty = rms_vfs.rms.center_ty;
    EXPECT(center_tx == max_tx - 1);
    EXPECT(center_ty == max_ty - 1);

    arc_real_map_vfs_scene_close(&rms_vfs);
    arc_vfs_close(v);
}

static void test_stats_inflation(const char *data_dir)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return; }

    /* RMS 1: initialized at (32, 32), then set_center called 10 times to (40, 40) before 1 render */
    arc_real_map_vfs_scene rms1;
    EXPECT(arc_real_map_vfs_scene_open(&rms1, v, "maps\\map0",
                                       320, 240, 1, 32, 32, 1) == 0);
    for (int i = 0; i < 10; i++) {
        EXPECT(arc_real_map_scene_set_center(&rms1.rms, 40, 40) == 0);
    }
    uint32_t *px1 = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
    arc_surface s1;
    arc_surface_init(&s1, px1, 320, 240);
    EXPECT(arc_real_map_scene_render(&rms1.rms, &s1) == 0);
    arc_scene_stats st1;
    arc_real_map_scene_get_stats(&rms1.rms, &st1);

    /* RMS 2: fresh init at (40, 40) with 1 render */
    arc_real_map_vfs_scene rms2;
    EXPECT(arc_real_map_vfs_scene_open(&rms2, v, "maps\\map0",
                                       320, 240, 1, 40, 40, 1) == 0);
    uint32_t *px2 = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
    arc_surface s2;
    arc_surface_init(&s2, px2, 320, 240);
    EXPECT(arc_real_map_scene_render(&rms2.rms, &s2) == 0);
    arc_scene_stats st2;
    arc_real_map_scene_get_stats(&rms2.rms, &st2);

    /* Object stats must match a fresh init at that center */
    EXPECT(st1.objects_drawn == st2.objects_drawn);
    EXPECT(st1.objects_culled == st2.objects_culled);
    EXPECT(st1.objects_skipped == st2.objects_skipped);
    EXPECT(st1.objects_overflow == st2.objects_overflow);
    EXPECT(st1.objects_field_error == st2.objects_field_error);
    EXPECT(st1.object_fallbacks == st2.object_fallbacks);
    EXPECT(st1.fallback_draws == st2.fallback_draws);

    /* RMS 3: test arc_scene_step logic ticks do not inflate object stats */
    arc_real_map_vfs_scene rms3;
    EXPECT(arc_real_map_vfs_scene_open(&rms3, v, "maps\\map0",
                                       320, 240, 1, 40, 40, 1) == 0);
    arc_coop_move idle = { 0, 0 };
    for (int i = 0; i < 10; i++) {
        arc_scene_step(&rms3.rms.scene, idle, idle);
    }
    uint32_t *px3 = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
    arc_surface s3;
    arc_surface_init(&s3, px3, 320, 240);
    EXPECT(arc_real_map_scene_render(&rms3.rms, &s3) == 0);
    arc_scene_stats st3;
    arc_real_map_scene_get_stats(&rms3.rms, &st3);

    EXPECT(st3.objects_drawn == st2.objects_drawn);
    EXPECT(st3.objects_skipped == st2.objects_skipped);
    EXPECT(st3.objects_overflow == st2.objects_overflow);
    EXPECT(st3.objects_field_error == st2.objects_field_error);
    EXPECT(st3.object_fallbacks == st2.object_fallbacks);
    EXPECT(st3.fallback_draws == st2.fallback_draws);

    free(px1);
    free(px2);
    free(px3);
    arc_real_map_vfs_scene_close(&rms1);
    arc_real_map_vfs_scene_close(&rms2);
    arc_real_map_vfs_scene_close(&rms3);
    arc_vfs_close(v);
}

static void test_coop_marker_centering(const char *data_dir)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
    EXPECT(v != NULL);
    if (!v) { return; }

    arc_real_map_vfs_scene rms_vfs;
    EXPECT(arc_real_map_vfs_scene_open(&rms_vfs, v, "maps\\map0",
                                       320, 240, 1, 32, 32, 1) == 0);
    rms_vfs.rms.scene.draw_markers = 1;

    uint32_t *px = (uint32_t *)calloc(320 * 240, sizeof(uint32_t));
    arc_surface s;
    arc_surface_init(&s, px, 320, 240);
    EXPECT(arc_real_map_scene_render(&rms_vfs.rms, &s) == 0);

    /* In iso_mode 1 on 320x240 surface centered at (32, 32):
     * Tile diamond center is (160, 120).
     * Marker has mw = 26, mh = 13.
     * mx = sx - mw / 2 = 160 - 13 = 147.
     * my = sy + (th - mh) / 2 = 100 + 13 = 113.
     * Outer border is ARC_SCENE_P1_MARKER_COLOR (0xFFE04040u).
     * Verify left edge (147, 120) and right edge (172, 120) are marker color,
     * and inner center (160, 120) is inner badge color 0xFF181820u. */
    EXPECT(px[120 * 320 + 147] == ARC_SCENE_P1_MARKER_COLOR);
    EXPECT(px[120 * 320 + 172] == ARC_SCENE_P1_MARKER_COLOR);
    EXPECT(px[120 * 320 + 160] == 0xFF181820u);

    /* Verify stats: 0 fallback draws for markers on real map */
    arc_scene_stats st;
    arc_real_map_scene_get_stats(&rms_vfs.rms, &st);
    EXPECT(st.fallback_draws == 0);

    free(px);
    arc_real_map_vfs_scene_close(&rms_vfs);
    arc_vfs_close(v);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: test_arcport_realmap <arcport-bin> <arcport-fmt-bin> <scratch-dir>\n");
        return 2;
    }

    const char *arcport = argv[1];
    const char *arcport_fmt = argv[2];
    const char *scratch = argv[3];

    mkdir(scratch, 0755);

    EXPECT(build_synthetic_install(scratch) == 0);

    const char *data_dir = scratch;

    char cmd[4096];
    int code = 0;

    /* ---- 1. Headless internal screenshot and determinism ---- */
    char out1[512], out2[512], fmt_out[512];
    snprintf(out1, sizeof out1, "%s/shot1.png", scratch);
    snprintf(out2, sizeof out2, "%s/shot2.png", scratch);
    snprintf(fmt_out, sizeof fmt_out, "%s/fmt_shot.png", scratch);

    /* First run: arcport --data <dir> --map-index 0 --screenshot-internal out1.png */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --screenshot-internal \"%s\"",
             arcport, data_dir, out1);
    char *log1 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    EXPECT(log1 != NULL);
    EXPECT(strstr(log1, "wrote ") != NULL);
    free(log1);

    size_t sz1 = 0;
    char *b1 = read_file_bytes(out1, &sz1);
    EXPECT(b1 != NULL);
    EXPECT(sz1 > 100);

    /* Second run: verify determinism */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --screenshot-internal \"%s\"",
             arcport, data_dir, out2);
    char *log2 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(log2);

    size_t sz2 = 0;
    char *b2 = read_file_bytes(out2, &sz2);
    EXPECT(b2 != NULL);
    EXPECT(sz1 == sz2);
    if (b1 && b2 && sz1 == sz2) {
        EXPECT(memcmp(b1, b2, sz1) == 0);
    }
    free(b2);

    /* Compare against arcport-fmt render output of same map/objects/size */
    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --objects --out \"%s\"",
             arcport_fmt, data_dir, fmt_out);
    char *fmt_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(fmt_log);

    size_t sz_fmt = 0;
    char *b_fmt = read_file_bytes(fmt_out, &sz_fmt);
    EXPECT(b_fmt != NULL);
    EXPECT(sz1 == sz_fmt);
    if (b1 && b_fmt && sz1 == sz_fmt) {
        EXPECT(memcmp(b1, b_fmt, sz1) == 0);
    }
    free(b1);
    free(b_fmt);

    /* ---- 2. --stats output on clean synthetic map (0 fallbacks) ---- */
    char out_stats[512];
    snprintf(out_stats, sizeof out_stats, "%s/shot_stats.png", scratch);
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --screenshot-internal \"%s\" --stats",
             arcport, data_dir, out_stats);
    char *stats_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    EXPECT(stats_log != NULL);
    if (stats_log) {
        EXPECT(strstr(stats_log, "[stats] map=on") != NULL);
        EXPECT(strstr(stats_log, "fallback_draws=0") != NULL);
        EXPECT(strstr(stats_log, "object_fallbacks=0") != NULL);
        EXPECT(strstr(stats_log, "tiles_drawn=") != NULL);
        EXPECT(strstr(stats_log, "tiles_culled=") != NULL);
        EXPECT(strstr(stats_log, "objects_drawn=1") != NULL);
        EXPECT(strstr(stats_log, "objects_culled=0") != NULL);
        EXPECT(strstr(stats_log, "objects_skipped=0") != NULL);
        free(stats_log);
    }

    /* ---- 3. --no-objects equals ground-only render ---- */
    char out_noobj[512], fmt_noobj[512];
    snprintf(out_noobj, sizeof out_noobj, "%s/shot_noobj.png", scratch);
    snprintf(fmt_noobj, sizeof fmt_noobj, "%s/fmt_noobj.png", scratch);

    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --no-objects --screenshot-internal \"%s\"",
             arcport, data_dir, out_noobj);
    char *noobj_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(noobj_log);

    snprintf(cmd, sizeof cmd, "\"%s\" render \"%s\" --map-index 0 --out \"%s\"",
             arcport_fmt, data_dir, fmt_noobj);
    char *fmt_noobj_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(fmt_noobj_log);

    size_t sz_noobj = 0, sz_fmt_noobj = 0;
    char *b_noobj = read_file_bytes(out_noobj, &sz_noobj);
    char *b_fmt_noobj = read_file_bytes(fmt_noobj, &sz_fmt_noobj);
    EXPECT(b_noobj != NULL && b_fmt_noobj != NULL);
    EXPECT(sz_noobj == sz_fmt_noobj);
    if (b_noobj && b_fmt_noobj && sz_noobj == sz_fmt_noobj) {
        EXPECT(memcmp(b_noobj, b_fmt_noobj, sz_noobj) == 0);
    }

    /* Verify no-objects render differs from objects-included render */
    size_t sz_with_objs = 0;
    char *b_with_objs = read_file_bytes(out1, &sz_with_objs);
    if (b_noobj && b_with_objs) {
        EXPECT(sz_noobj != sz_with_objs || memcmp(b_noobj, b_with_objs, sz_noobj) != 0);
    }
    free(b_noobj);
    free(b_fmt_noobj);
    free(b_with_objs);

    /* ---- 4. arc_real_map_scene_set_center unit test ---- */
    test_set_center_unit(data_dir);
    test_scroll_clamp_reversing(data_dir);
    test_stats_inflation(data_dir);
    test_coop_marker_centering(data_dir);

    /* ---- 5. Co-op markers on real map (headless screenshot and determinism) ---- */
    char coop1_png[512], coop2_png[512];
    snprintf(coop1_png, sizeof coop1_png, "%s/coop1.png", scratch);
    snprintf(coop2_png, sizeof coop2_png, "%s/coop2.png", scratch);

    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --coop --screenshot-internal \"%s\" --stats",
             arcport, data_dir, coop1_png);
    char *coop_log1 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    EXPECT(coop_log1 != NULL);
    if (coop_log1) {
        EXPECT(strstr(coop_log1, "[stats] map=on") != NULL);
        EXPECT(strstr(coop_log1, "fallback_draws=0") != NULL);
        free(coop_log1);
    }

    size_t sz_coop1 = 0;
    char *b_coop1 = read_file_bytes(coop1_png, &sz_coop1);
    EXPECT(b_coop1 != NULL);
    EXPECT(sz_coop1 > 100);

    /* Co-op screenshot must differ from non-coop screenshot (out1) */
    size_t sz_orig_shot = 0;
    char *b_orig_shot = read_file_bytes(out1, &sz_orig_shot);
    EXPECT(b_orig_shot != NULL);
    if (b_orig_shot && b_coop1) {
        EXPECT(sz_coop1 != sz_orig_shot || memcmp(b_orig_shot, b_coop1, sz_coop1) != 0);
    }
    free(b_orig_shot);

    /* Second run: verify co-op screenshot determinism */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --coop --screenshot-internal \"%s\"",
             arcport, data_dir, coop2_png);
    char *coop_log2 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(coop_log2);

    size_t sz_coop2 = 0;
    char *b_coop2 = read_file_bytes(coop2_png, &sz_coop2);
    EXPECT(b_coop2 != NULL);
    EXPECT(sz_coop1 == sz_coop2);
    if (b_coop1 && b_coop2 && sz_coop1 == sz_coop2) {
        EXPECT(memcmp(b_coop1, b_coop2, sz_coop1) == 0);
    }
    free(b_coop1);
    free(b_coop2);

    /* ---- 5b. B-129 --hud & --compact-ui screenshot overlay tests ---- */
    char hud1_png[512], hud2_png[512], compact_png[512];
    snprintf(hud1_png, sizeof hud1_png, "%s/hud1.png", scratch);
    snprintf(hud2_png, sizeof hud2_png, "%s/hud2.png", scratch);
    snprintf(compact_png, sizeof compact_png, "%s/compact.png", scratch);

    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --screenshot-internal \"%s\" --hud",
             arcport, data_dir, hud1_png);
    char *hud_log1 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(hud_log1);

    size_t sz_hud1 = 0;
    char *b_hud1 = read_file_bytes(hud1_png, &sz_hud1);
    EXPECT(b_hud1 != NULL);
    EXPECT(sz_hud1 > 100);

    /* HUD screenshot must differ from base scene screenshot without HUD (out1) */
    size_t sz_base = 0;
    char *b_base = read_file_bytes(out1, &sz_base);
    EXPECT(b_base != NULL);
    if (b_base && b_hud1) {
        EXPECT(sz_hud1 != sz_base || memcmp(b_base, b_hud1, sz_hud1) != 0);
    }
    free(b_base);

    /* Second run: HUD screenshot determinism */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --screenshot-internal \"%s\" --hud",
             arcport, data_dir, hud2_png);
    char *hud_log2 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(hud_log2);

    size_t sz_hud2 = 0;
    char *b_hud2 = read_file_bytes(hud2_png, &sz_hud2);
    EXPECT(b_hud2 != NULL);
    EXPECT(sz_hud1 == sz_hud2);
    if (b_hud1 && b_hud2 && sz_hud1 == sz_hud2) {
        EXPECT(memcmp(b_hud1, b_hud2, sz_hud1) == 0);
    }
    free(b_hud1);
    free(b_hud2);

    /* --compact-ui test: starts in compact mode, produces valid screenshot */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --screenshot-internal \"%s\" --compact-ui",
             arcport, data_dir, compact_png);
    char *cmp_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    free(cmp_log);

    size_t sz_cmp = 0;
    char *b_cmp = read_file_bytes(compact_png, &sz_cmp);
    EXPECT(b_cmp != NULL);
    EXPECT(sz_cmp > 100);
    free(b_cmp);

    /* ---- 5c. B-129 fix1 --input-script --hud click on HUD bar no-walk test ---- */
    char hud_click_script[512];
    snprintf(hud_click_script, sizeof hud_click_script, "%s/hud_click.script", scratch);
    FILE *hcf = fopen(hud_click_script, "w");
    if (hcf) {
        /* Click at (480, 580) directly on the bottom HUD bar (y in 520..600) */
        fputs("# click on bottom HUD bar\n"
              "0 mouse_move 480 580\n"
              "16 mouse_down left 480 580\n"
              "32 mouse_up left 480 580\n", hcf);
        fclose(hcf);
    }
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\" --hud --stats",
             arcport, data_dir, hud_click_script);
    char *hclick_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    EXPECT(hclick_log != NULL);
    if (hclick_log) {
        /* Clicks on HUD bar must be consumed: clicks=0 and p1_tile_steps=0 */
        EXPECT(strstr(hclick_log, "clicks=0") != NULL);
        EXPECT(strstr(hclick_log, "p1_tile_steps=0") != NULL);
        free(hclick_log);
    }

    /* ---- 5d. B-130 gamepad HUD and visible P1 cursor crosshair replay tests ---- */
    char pad_hud_script[512];
    snprintf(pad_hud_script, sizeof pad_hud_script, "%s/pad_hud.script", scratch);
    FILE *phf = fopen(pad_hud_script, "w");
    if (phf) {
        /* P1 steers right stick, opens inventory, toggles compact UI; P2 denied story logbook */
        fputs("# B-130 claw pad hud script\n"
              "0 pad_axis 0 rx 32767\n"
              "16 pad_button 0 x 1\n"
              "32 pad_button 0 x 0\n"
              "48 pad_button 0 back 1\n"
              "64 pad_button 0 back 0\n"
              "80 pad_button 1 y 1\n"
              "96 pad_button 1 y 0\n", phf);
        fclose(phf);
    }

    char pad_hud1_png[512], pad_hud2_png[512];
    snprintf(pad_hud1_png, sizeof pad_hud1_png, "%s/pad_hud1.png", scratch);
    snprintf(pad_hud2_png, sizeof pad_hud2_png, "%s/pad_hud2.png", scratch);

    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --coop --hud --input-script \"%s\" --screenshot-internal \"%s\" --stats",
             arcport, data_dir, pad_hud_script, pad_hud1_png);
    char *ph_log1 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    EXPECT(ph_log1 != NULL);

    size_t sz_ph1 = 0;
    char *b_ph1 = read_file_bytes(pad_hud1_png, &sz_ph1);
    EXPECT(b_ph1 != NULL);
    EXPECT(sz_ph1 > 100);

    /* Second run: byte-identical determinism across two runs */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --coop --hud --input-script \"%s\" --screenshot-internal \"%s\" --stats",
             arcport, data_dir, pad_hud_script, pad_hud2_png);
    char *ph_log2 = run_capture(cmd, scratch, &code);
    EXPECT(code == 0);
    EXPECT(ph_log2 != NULL);

    size_t sz_ph2 = 0;
    char *b_ph2 = read_file_bytes(pad_hud2_png, &sz_ph2);
    EXPECT(b_ph2 != NULL);
    EXPECT(sz_ph1 == sz_ph2);
    if (b_ph1 && b_ph2 && sz_ph1 == sz_ph2) {
        EXPECT(memcmp(b_ph1, b_ph2, sz_ph1) == 0);
    }
    free(b_ph1);
    free(b_ph2);
    free(ph_log1);
    free(ph_log2);

    /* ---- 6. Error paths ---- */
    /* A. Missing data directory -> rc 1 */
    char bad_data[512];
    snprintf(bad_data, sizeof bad_data, "%s/nonexistent_data_dir", scratch);
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --screenshot-internal \"%s/err.png\"",
             arcport, bad_data, scratch);
    char *err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 1);
    EXPECT(err_log != NULL);
    if (err_log) {
        /* Must never print directory path name */
        EXPECT(strstr(err_log, bad_data) == NULL);
        free(err_log);
    }

    /* B. Out-of-range map index -> rc 1 */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 99 --screenshot-internal \"%s/err.png\"",
             arcport, data_dir, scratch);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 1);
    EXPECT(err_log != NULL);
    if (err_log) {
        EXPECT(strstr(err_log, "out of range") != NULL);
        /* Must never print map or directory names */
        EXPECT(strstr(err_log, "map0") == NULL);
        EXPECT(strstr(err_log, "map1") == NULL);
        EXPECT(strstr(err_log, data_dir) == NULL);
        free(err_log);
    }

    /* C. Conflicting flags -> rc 2 */
    /* --data with --art-demo */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --art-demo", arcport, data_dir);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* --data with --map-demo */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-demo", arcport, data_dir);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* --data with --trace */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --trace -", arcport, data_dir);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* --map-index without --data */
    snprintf(cmd, sizeof cmd, "\"%s\" --map-index 0", arcport);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* --center without --data */
    snprintf(cmd, sizeof cmd, "\"%s\" --center 10,10", arcport);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* --no-objects without --data */
    snprintf(cmd, sizeof cmd, "\"%s\" --no-objects", arcport);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* Bad syntax for --map-index */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index abc", arcport, data_dir);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* Bad syntax for --center */
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --center 12", arcport, data_dir);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --center -1,5", arcport, data_dir);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    free(err_log);

    /* --input-script without --data -> rc 2 (no path echo) */
    char bad_script[512];
    snprintf(bad_script, sizeof bad_script, "%s/fake.script", scratch);
    snprintf(cmd, sizeof cmd, "\"%s\" --input-script \"%s\"", arcport, bad_script);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    EXPECT(err_log != NULL);
    if (err_log) {
        EXPECT(strstr(err_log, "requires --data") != NULL);
        EXPECT(strstr(err_log, bad_script) == NULL);
        EXPECT(strstr(err_log, "fake.script") == NULL);
        free(err_log);
    }

    /* Malformed --input-script -> rc 2 with line number only (no path echo) */
    char malformed_script[512];
    snprintf(malformed_script, sizeof malformed_script, "%s/bad_syntax.script", scratch);
    FILE *bf = fopen(malformed_script, "w");
    if (bf) {
        fputs("# test comment\n0 key_down w\n16 bad_token_kind\n", bf);
        fclose(bf);
    }
    snprintf(cmd, sizeof cmd, "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\"",
             arcport, data_dir, malformed_script);
    err_log = run_capture(cmd, scratch, &code);
    EXPECT(code == 2);
    EXPECT(err_log != NULL);
    if (err_log) {
        EXPECT(strstr(err_log, "line 3") != NULL);
        EXPECT(strstr(err_log, malformed_script) == NULL);
        EXPECT(strstr(err_log, "bad_syntax.script") == NULL);
        EXPECT(strstr(err_log, scratch) == NULL);
        free(err_log);
    }

    if (fails != 0) {
        printf("FAILED (%d errors)\n", fails);
        return 1;
    }
    printf("OK\n");
    return 0;
}
