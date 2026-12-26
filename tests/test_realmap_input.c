/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Acceptance and regression tests for real map input and replay (B-105, D-124).
 *
 * Exercises:
 *   1. arc_scene_screen_to_tile unit test:
 *      - Exact round-trip for every tile of small map in iso_mode 0 and 1.
 *      - Diamond edges and corners hit tests for both modes.
 *      - Out-of-bounds coordinates return -1.
 *   2. Replay determinism:
 *      - Same script executed twice produces byte-identical PNG and identical --stats.
 *   3. Click-to-move:
 *      - Walkable path: click N tiles away -> p1_tile_steps == N, p1_blocked_steps == 0.
 *      - Blocked wall: click blocked tile -> P1 never enters blocked tile, p1_blocked_steps > 0.
 *   4. Touch gestures:
 *      - Tap = click (identical result to mouse click script).
 *      - Hold-then-move = drag pans camera (drags == 1).
 *      - Two-finger tap clears target.
 *   5. Keyboard scroll via mkb:
 *      - Scroll right matches --center 33,32 frame byte-for-byte.
 *   6. Error paths:
 *      - Malformed script -> rc 2 with line number, no path echo.
 *      - --input-script without --data -> rc 2.
 *
 * Usage: test_realmap_input <arcport-bin> <scratch-dir>
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "synthetic_install.h"
#include "scene/scene.h"
#include "scene/realmap_ctl.h"
#include "coop/coop.h"
#include "input/script.h"
#include "input/action.h"
#include "input/bindings.h"
#include "input/gamepad.h"
#include "map/objfield.h"
#include "map/walkgrid.h"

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

/* -------------------------------------------------------------------------- */
/* 1. Unit Tests for arc_scene_screen_to_tile                                 */
/* -------------------------------------------------------------------------- */

static void test_screen_to_tile_unit(void)
{
    /* Test orthogonal projection (iso_mode = 0) */
    {
        arc_scene_proj proj_ortho = { 0, 0, 64, 48, 0, 16, 16 };
        proj_ortho.origin_x_px = 320;
        proj_ortho.origin_y_px = 240;
        arc_coop_cam cam = { 4, 4, 16, 16 };

        for (int ty = 0; ty < 16; ty++) {
            for (int tx = 0; tx < 16; tx++) {
                int sx = 0, sy = 0;
                arc_scene_tile_to_screen(&proj_ortho, cam, tx, ty, 0, 0, &sx, &sy);

                int rtx = -1, rty = -1;
                /* Top-left */
                EXPECT(arc_scene_screen_to_tile(&proj_ortho, cam, sx, sy, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);

                /* Center */
                EXPECT(arc_scene_screen_to_tile(&proj_ortho, cam, sx + 32, sy + 24, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);

                /* Bottom-right inside tile */
                EXPECT(arc_scene_screen_to_tile(&proj_ortho, cam, sx + 63, sy + 47, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);
            }
        }

        /* Out of map coordinates */
        int out_x = -1, out_y = -1;
        /* Beyond right edge (tx = 16) */
        int sx = 0, sy = 0;
        arc_scene_tile_to_screen(&proj_ortho, cam, 16, 8, 0, 0, &sx, &sy);
        EXPECT(arc_scene_screen_to_tile(&proj_ortho, cam, sx, sy, &out_x, &out_y) == -1);

        /* Beyond left edge (tx = -1) */
        arc_scene_tile_to_screen(&proj_ortho, cam, -1, 8, 0, 0, &sx, &sy);
        EXPECT(arc_scene_screen_to_tile(&proj_ortho, cam, sx, sy, &out_x, &out_y) == -1);

        /* Extreme coordinates */
        EXPECT(arc_scene_screen_to_tile(&proj_ortho, cam, -100000, -100000, &out_x, &out_y) == -1);
        EXPECT(arc_scene_screen_to_tile(&proj_ortho, cam, 100000, 100000, &out_x, &out_y) == -1);
    }

    /* Test isometric diamond projection (iso_mode = 1) */
    {
        arc_scene_proj proj_iso = { 0, 0, 80, 40, 1, 16, 16 };
        proj_iso.origin_x_px = 320;
        proj_iso.origin_y_px = 240;
        arc_coop_cam cam = { 4, 4, 16, 16 };

        for (int ty = 0; ty < 16; ty++) {
            for (int tx = 0; tx < 16; tx++) {
                int sx = 0, sy = 0;
                arc_scene_tile_to_screen(&proj_iso, cam, tx, ty, 0, 0, &sx, &sy);

                int rtx = -1, rty = -1;
                /* Apex (top vertex) */
                EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);

                /* Diamond center */
                EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy + 20, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);

                /* Left interior */
                EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx - 39, sy + 20, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);

                /* Right interior */
                EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx + 39, sy + 20, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);

                /* Top interior */
                EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy + 1, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);

                /* Bottom interior */
                EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy + 39, &rtx, &rty) == 0);
                EXPECT(rtx == tx && rty == ty);
            }
        }

        /* Edge and corner boundary tests */
        {
            int sx = 0, sy = 0;
            arc_scene_tile_to_screen(&proj_iso, cam, 8, 8, 0, 0, &sx, &sy);

            int rtx = -1, rty = -1;
            /* Top corner belongs to (8, 8) */
            EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy, &rtx, &rty) == 0);
            EXPECT(rtx == 8 && rty == 8);

            /* Left corner (sx - 40, sy + 20) belongs to (9, 8) */
            EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx - 40, sy + 20, &rtx, &rty) == 0);
            EXPECT(rtx == 9 && rty == 8);

            /* Right corner (sx + 40, sy + 20) belongs to (8, 9) */
            EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx + 40, sy + 20, &rtx, &rty) == 0);
            EXPECT(rtx == 8 && rty == 9);

            /* Bottom corner (sx, sy + 40) belongs to (9, 9) */
            EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy + 40, &rtx, &rty) == 0);
            EXPECT(rtx == 9 && rty == 9);
        }

        /* Out of map coordinates */
        int out_x = -1, out_y = -1;
        int sx = 0, sy = 0;
        /* Beyond (tx = 16, ty = 8) */
        arc_scene_tile_to_screen(&proj_iso, cam, 16, 8, 0, 0, &sx, &sy);
        EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy + 20, &out_x, &out_y) == -1);

        /* Beyond (tx = -1, ty = 8) */
        arc_scene_tile_to_screen(&proj_iso, cam, -1, 8, 0, 0, &sx, &sy);
        EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, sx, sy + 20, &out_x, &out_y) == -1);

        /* Extreme coordinates */
        EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, -100000, -100000, &out_x, &out_y) == -1);
        EXPECT(arc_scene_screen_to_tile(&proj_iso, cam, 100000, 100000, &out_x, &out_y) == -1);
    }
}

/* -------------------------------------------------------------------------- */
/* Unit Tests for Drag Pan Origin and Projection Tile Dimensions              */
/* -------------------------------------------------------------------------- */

static void test_drag_origin_unit(void)
{
    /* Isometric mode */
    {
        arc_scene sc;
        memset(&sc, 0, sizeof sc);
        sc.proj.iso_mode = 1;
        sc.proj.tile_w_px = 80;
        sc.proj.tile_h_px = 40;
        sc.proj.map_w = 64;
        sc.proj.map_h = 64;

        arc_realmap_ctl ctl;
        arc_realmap_ctl_init(&ctl, &sc, 0 /* non-coop */, 32, 32, NULL, NULL);

        /* Down at press point (480, 300) */
        arc_action a_down = { ARC_ACT_PRIMARY_DOWN, 0, 0, 480, 300 };
        arc_realmap_ctl_action(&ctl, &a_down);
        EXPECT(ctl.center_tx == 32 && ctl.center_ty == 32);

        /* Drag begin at moved point (560, 300): dx = +80, dy = 0.
         * In iso diamond mode, this displaces by 1 tile in x and 1 tile in y:
         * dtx = -1, dty = +1 -> new center = (33, 31). */
        arc_action a_begin = { ARC_ACT_DRAG_BEGIN, 0, 0, 560, 300 };
        arc_realmap_ctl_action(&ctl, &a_begin);
        EXPECT(ctl.center_tx == 33 && ctl.center_ty == 31);
        EXPECT(ctl.stats.drags == 1);

        /* Further move to (640, 300): dx = +160, dy = 0 -> center = (34, 30) */
        arc_action a_move = { ARC_ACT_DRAG_MOVE, 0, 0, 640, 300 };
        arc_realmap_ctl_action(&ctl, &a_move);
        EXPECT(ctl.center_tx == 34 && ctl.center_ty == 30);

        /* Drag end at (640, 300) */
        arc_action a_end = { ARC_ACT_DRAG_END, 0, 0, 640, 300 };
        arc_realmap_ctl_action(&ctl, &a_end);
        EXPECT(ctl.center_tx == 34 && ctl.center_ty == 30);
    }

    /* Orthogonal mode */
    {
        arc_scene sc;
        memset(&sc, 0, sizeof sc);
        sc.proj.iso_mode = 0;
        sc.proj.tile_w_px = 64;
        sc.proj.tile_h_px = 48;
        sc.proj.map_w = 64;
        sc.proj.map_h = 64;

        arc_realmap_ctl ctl;
        arc_realmap_ctl_init(&ctl, &sc, 0 /* non-coop */, 10, 10, NULL, NULL);

        arc_action a_down = { ARC_ACT_PRIMARY_DOWN, 0, 0, 100, 100 };
        arc_realmap_ctl_action(&ctl, &a_down);

        /* Drag by +128 px (+2 tiles) x, +48 px (+1 tile) y */
        arc_action a_begin = { ARC_ACT_DRAG_BEGIN, 0, 0, 228, 148 };
        arc_realmap_ctl_action(&ctl, &a_begin);
        EXPECT(ctl.center_tx == 8 && ctl.center_ty == 9);
    }
}

static void test_free_pan_remainder_unit(void)
{
    arc_scene sc;
    memset(&sc, 0, sizeof sc);
    sc.proj.iso_mode = 1;
    sc.proj.tile_w_px = 80;
    sc.proj.tile_h_px = 40;
    sc.proj.map_w = sc.proj.map_h = 256;
    arc_realmap_ctl ctl;
    arc_realmap_ctl_init(&ctl, &sc, 0, 128, 128, NULL, NULL);
    EXPECT(ctl.pan_px == 0 && ctl.pan_py == 0);
    arc_action down = { ARC_ACT_PRIMARY_DOWN, ARC_P1, 0, 1000, 1000 };
    arc_action drag = { ARC_ACT_DRAG_BEGIN, ARC_P1, 0, 1079, 1000 };
    arc_realmap_ctl_action(&ctl, &down);
    arc_realmap_ctl_action(&ctl, &drag);
    EXPECT(ctl.center_tx == 128 && ctl.center_ty == 128);
    EXPECT(ctl.pan_px == 79 && ctl.pan_py == 0);
    drag.type = ARC_ACT_DRAG_MOVE;
    drag.x = 1080;
    arc_realmap_ctl_action(&ctl, &drag);
    EXPECT(ctl.center_tx == 129 && ctl.center_ty == 127);
    EXPECT(ctl.pan_px == 0 && ctl.pan_py == 0);

    /* Sweep both signs and simultaneous axis folds. Project a fixed world
     * tile with the folded centre and shifted origin: every pixel must
     * equal the pointer's total displacement, including across reversals. */
    for (int i = -255; i <= 255; i++) {
        drag.x = (int16_t)(1000 + i);
        drag.y = (int16_t)(1000 + i / 2);
        arc_realmap_ctl_action(&ctl, &drag);
        EXPECT(ctl.pan_px > -80 && ctl.pan_px < 80);
        EXPECT(ctl.pan_py > -40 && ctl.pan_py < 40);
        arc_scene_proj proj = sc.proj;
        proj.origin_x_px += ctl.pan_px;
        proj.origin_y_px += ctl.pan_py;
        arc_coop_cam cam = { ctl.center_tx, ctl.center_ty, 256, 256 };
        int sx = 0, sy = 0;
        arc_scene_tile_to_screen(&proj, cam, 128, 128, 0, 0, &sx, &sy);
        EXPECT(sx == i && sy == i / 2);
    }
    drag.type = ARC_ACT_DRAG_END;
    arc_realmap_ctl_action(&ctl, &drag);
    int tx = ctl.center_tx, ty = ctl.center_ty;
    int px = ctl.pan_px, py = ctl.pan_py;
    /* A second gesture retains the previous gesture's remainder. */
    arc_realmap_ctl_action(&ctl, &down);
    drag = (arc_action){ ARC_ACT_DRAG_BEGIN, ARC_P1, 0, 1001, 1002 };
    arc_realmap_ctl_action(&ctl, &drag);
    EXPECT(ctl.center_tx == tx && ctl.center_ty == ty);
    EXPECT(ctl.pan_px == px + 1 && ctl.pan_py == py + 2);
    drag.type = ARC_ACT_DRAG_END;
    arc_realmap_ctl_action(&ctl, &drag);

    /* Discrete actions retain exact tile steps and clear a prior glide. */
    arc_action scroll = { ARC_ACT_SCROLL, ARC_P1, 0, 1, 0 };
    arc_realmap_ctl_action(&ctl, &scroll);
    EXPECT(ctl.center_tx == tx + 1 && ctl.center_ty == ty);
    EXPECT(ctl.pan_px == 0 && ctl.pan_py == 0);
    tx = ctl.center_tx;
    arc_coop_move zero = { 0, 0 }, right = { 1, 0 };
    arc_realmap_ctl_tick(&ctl, right, zero);
    EXPECT(ctl.center_tx == tx + 1 && ctl.center_ty == ty);

    /* Opt-in live scrolling follows the same right/up screen direction:
     * 20 * (4,-2) pixels folds into exactly two (+1,0) tile steps. */
    tx = ctl.center_tx;
    ctl.scroll_speed_px = 4;
    ctl.scroll_ease = 0;
    arc_realmap_ctl_action(&ctl, &scroll);
    EXPECT(ctl.center_tx == tx && ctl.center_ty == ty);
    EXPECT(ctl.pan_px == 4 && ctl.pan_py == -2);
    arc_realmap_ctl_tick(&ctl, right, zero);
    EXPECT(ctl.pan_px == 8 && ctl.pan_py == -4);
    for (int i = 2; i < 20; i++) arc_realmap_ctl_action(&ctl, &scroll);
    EXPECT(ctl.center_tx == tx + 2 && ctl.center_ty == ty);
    EXPECT(ctl.pan_px == 0 && ctl.pan_py == 0);

    ctl.scroll_speed_px = 8;
    ctl.scroll_ease = 1;
    arc_realmap_ctl_action(&ctl, &scroll);
    int first_px = ctl.pan_px;
    int32_t first_vx = ctl.pan_vx_fp;
    EXPECT(first_px > 0 && first_px < 8);
    arc_realmap_ctl_tick(&ctl, zero, zero);
    EXPECT(ctl.pan_px == first_px && ctl.pan_vx_fp == first_vx);
    arc_realmap_ctl_tick(&ctl, zero, zero);
    EXPECT(ctl.pan_vx_fp > 0 && ctl.pan_vx_fp < first_vx);
    for (int i = 0; i < 8; i++) arc_realmap_ctl_tick(&ctl, zero, zero);
    EXPECT(ctl.pan_px > first_px);
    EXPECT(ctl.pan_vx_fp == 0 && ctl.pan_vy_fp == 0);

    /* Click projection includes the glide, then a click recentre clears it. */
    arc_realmap_ctl_action(&ctl, &scroll);
    arc_scene_proj proj = sc.proj;
    proj.origin_x_px += ctl.pan_px;
    proj.origin_y_px += ctl.pan_py;
    int sx = 0, sy = 0;
    arc_scene_tile_to_screen(&proj, arc_scene_camera(&sc), 130, 130, 0, 20, &sx, &sy);
    arc_action click = { ARC_ACT_PRIMARY_UP, ARC_P1, 0, (int16_t)sx, (int16_t)sy };
    arc_realmap_ctl_action(&ctl, &click);
    EXPECT(ctl.center_tx == 130 && ctl.center_ty == 130);
    EXPECT(ctl.pan_px == 0 && ctl.pan_py == 0);
    EXPECT(ctl.pan_vx_fp == 0 && ctl.pan_vy_fp == 0 && !ctl.pan_scrolled_this_tick);
    arc_realmap_ctl_action(&ctl, &scroll);
    arc_realmap_ctl_set_p1_walk(&ctl, 1);
    EXPECT(ctl.pan_px == 0 && ctl.pan_py == 0);
    EXPECT(ctl.pan_vx_fp == 0 && ctl.pan_vy_fp == 0 && !ctl.pan_scrolled_this_tick);

    /* A map-boundary fold clamps the centre and discards the remainder. */
    arc_realmap_ctl_init(&ctl, &sc, 0, 0, 0, NULL, NULL);
    arc_realmap_ctl_action(&ctl, &down);
    drag = (arc_action){ ARC_ACT_DRAG_BEGIN, ARC_P1, 0, 1083, 1000 };
    arc_realmap_ctl_action(&ctl, &drag);
    EXPECT(ctl.center_tx == 1 && ctl.center_ty == 0);
    EXPECT(ctl.pan_px == 0 && ctl.pan_py == 0);
}

/* -------------------------------------------------------------------------- */
/* Unit Tests for Script Parser Hardening                                     */
/* -------------------------------------------------------------------------- */

static void test_script_parser_hardening_unit(const char *scratch)
{
    char p[1024];
    arc_input_script s;
    int err = 0;

    /* 1. Line with only 1 token (uninitialized read guard) */
    snprintf(p, sizeof p, "%s/parse_single_tok.script", scratch);
    FILE *f = fopen(p, "w");
    EXPECT(f != NULL);
    if (f) { fputs("100\n", f); fclose(f); }
    EXPECT(arc_input_script_load(&s, p, &err) == -2);
    EXPECT(err == 1);

    /* 2. Leading '-' on u32 */
    snprintf(p, sizeof p, "%s/parse_neg_u32.script", scratch);
    f = fopen(p, "w");
    EXPECT(f != NULL);
    if (f) { fputs("-10 key_down w\n", f); fclose(f); }
    EXPECT(arc_input_script_load(&s, p, &err) == -2);
    EXPECT(err == 1);

    /* 3. u32 range overflow */
    snprintf(p, sizeof p, "%s/parse_overflow_u32.script", scratch);
    f = fopen(p, "w");
    EXPECT(f != NULL);
    if (f) { fputs("9999999999999999999 key_down w\n", f); fclose(f); }
    EXPECT(arc_input_script_load(&s, p, &err) == -2);
    EXPECT(err == 1);

    /* 4. Negative finger id */
    snprintf(p, sizeof p, "%s/parse_neg_finger.script", scratch);
    f = fopen(p, "w");
    EXPECT(f != NULL);
    if (f) { fputs("0 finger_down -1 100 100\n", f); fclose(f); }
    EXPECT(arc_input_script_load(&s, p, &err) == -2);
    EXPECT(err == 1);

    /* 5. Too few tokens for key event */
    snprintf(p, sizeof p, "%s/parse_few_key.script", scratch);
    f = fopen(p, "w");
    EXPECT(f != NULL);
    if (f) { fputs("0 key_down\n", f); fclose(f); }
    EXPECT(arc_input_script_load(&s, p, &err) == -2);
    EXPECT(err == 1);

    /* 6. Too few tokens for mouse event */
    snprintf(p, sizeof p, "%s/parse_few_mouse.script", scratch);
    f = fopen(p, "w");
    EXPECT(f != NULL);
    if (f) { fputs("0 mouse_move 100\n", f); fclose(f); }
    EXPECT(arc_input_script_load(&s, p, &err) == -2);
    EXPECT(err == 1);

    /* 7. Too few tokens for pad button event */
    snprintf(p, sizeof p, "%s/parse_few_pad.script", scratch);
    f = fopen(p, "w");
    EXPECT(f != NULL);
    if (f) { fputs("0 pad_button 0 a\n", f); fclose(f); }
    EXPECT(arc_input_script_load(&s, p, &err) == -2);
    EXPECT(err == 1);
}

/* -------------------------------------------------------------------------- */
/* Unit Tests for Leash Hold and Co-op Move Step Result Bookkeeping           */
/* -------------------------------------------------------------------------- */

static uint32_t dummy_tile(void *ctx, int tx, int ty) { (void)ctx; (void)tx; (void)ty; return 0; }
static int always_walkable(void *ctx, int tx, int ty) { (void)ctx; (void)tx; (void)ty; return 1; }

static void test_click_to_move_leash_unit(void)
{
    arc_scene sc;
    arc_scene_cfg sc_cfg;
    memset(&sc_cfg, 0, sizeof sc_cfg);
    sc_cfg.prov.tile = dummy_tile;
    sc_cfg.prov.walkable = always_walkable;
    sc_cfg.prov.map_w = 64;
    sc_cfg.prov.map_h = 64;
    sc_cfg.proj.map_w = 64;
    sc_cfg.proj.map_h = 64;
    sc_cfg.proj.tile_w_px = 64;
    sc_cfg.proj.tile_h_px = 48;
    sc_cfg.view_w = 31;
    sc_cfg.view_h = 31;
    sc_cfg.p1x = 10;
    sc_cfg.p1y = 10;
    sc_cfg.p2_active = 1;
    sc_cfg.p2x = 10;
    sc_cfg.p2y = 10;
    sc_cfg.leash_radius = 7;
    int rc = arc_scene_init(&sc, &sc_cfg);
    EXPECT(rc == 0);

    sc.coop.mode = ARC_MODE_TURNBASED;

    arc_realmap_ctl ctl;
    arc_realmap_ctl_init(&ctl, &sc, 1 /* coop */, 10, 10, NULL, NULL);

    /* Target is (10, 20), 10 tiles away. Leash limit is 7 tiles in Chebyshev norm. */
    ctl.has_target = 1;
    ctl.target_tx = 10;
    ctl.target_ty = 20;

    arc_coop_move zero = { 0, 0 };
    /* Advance 7 ticks -> P1 reaches leash boundary at (10, 17) */
    for (int i = 0; i < 7; i++) {
        arc_realmap_ctl_tick(&ctl, zero, zero);
    }
    EXPECT(ctl.stats.p1_tile_steps == 7);
    EXPECT(ctl.stats.p1_blocked_steps == 0);
    EXPECT(ctl.has_target == 1);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 17);

    /* 8th tick: P1 attempts to step to (10, 18), but leash holds P1 */
    arc_realmap_ctl_tick(&ctl, zero, zero);
    /* Leash-held P1 must NOT increment p1_tile_steps, must increment p1_blocked_steps,
     * and must keep has_target */
    EXPECT(ctl.stats.p1_tile_steps == 7);
    EXPECT(ctl.stats.p1_blocked_steps == 1);
    EXPECT(ctl.has_target == 1);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 17);

    /* Co-op keyboard move: press D for P1 */
    ctl.has_target = 0;
    arc_action kb = { ARC_ACT_SCROLL, ARC_P1, 0, 1, 0 };
    arc_realmap_ctl_action(&ctl, &kb);
    /* In co-op, keyboard move must NOT increment scrolls */
    EXPECT(ctl.stats.scrolls == 0);

    /* Tick executes keyboard step */
    arc_realmap_ctl_tick(&ctl, zero, zero);
    EXPECT(ctl.stats.p1_tile_steps == 8); /* Keyboard move is counted! */
    EXPECT(sc.coop.p1x == 11 && sc.coop.p1y == 17);
}

/* ---- wall-slide for direct move intents (B-110) ---- */
static int s_wall_x = -1;         /* fully blocked column (all y)       */
static int s_block_10_9 = 0;      /* extra blocked tile (10,9)          */

static int wall_walkable(void *ctx, int tx, int ty)
{
    (void)ctx;
    if (tx == s_wall_x) return 0;
    if (s_block_10_9 && tx == 10 && ty == 9) return 0;
    return 1;
}

static void slide_scene_init(arc_scene *sc, arc_realmap_ctl *ctl,
                             arc_walk_grid *g)
{
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.tile = dummy_tile;
    cfg.prov.walkable = wall_walkable;
    cfg.prov.map_w = 64;
    cfg.prov.map_h = 64;
    cfg.proj.map_w = 64;
    cfg.proj.map_h = 64;
    cfg.proj.tile_w_px = 64;
    cfg.proj.tile_h_px = 48;
    cfg.view_w = 31;
    cfg.view_h = 31;
    cfg.p1x = 10;
    cfg.p1y = 10;
    cfg.p2_active = 1;
    cfg.p2x = 10;
    cfg.p2y = 10;
    cfg.leash_radius = 7;
    EXPECT(arc_scene_init(sc, &cfg) == 0);
    arc_realmap_ctl_init(ctl, sc, 1 /* coop */, 10, 10, NULL, NULL);

    /* Grid mirroring the wall column x=11 over the 16x16 stamped window. */
    EXPECT(arc_walk_grid_init(g, 16, 16) == 0);
    arc_map_obj_fields f;
    memset(&f, 0, sizeof f);
    f.location_present = 1;
    f.object_type = ARC_OBJ_TYPE_WALL;
    for (int y = 0; y < 16; y++) {
        arc_walk_grid_stamp_object(g, &f, 11, y);
    }
    arc_realmap_ctl_set_astar(ctl, g, 0, 0, NULL);
}

static void test_wall_slide_unit(void)
{
    arc_scene sc;
    arc_realmap_ctl ctl;
    arc_walk_grid g;
    arc_coop_move zero = { 0, 0 };

    s_wall_x = 11;
    s_block_10_9 = 0;
    slide_scene_init(&sc, &ctl, &g);

    /* 1. Diagonal into the wall, both axes probed in order (|dx| >= |dy| ->
     *    x first): full (1,-1) -> (11,9) blocked, (1,0) -> (11,10) blocked,
     *    (0,-1) -> (10,9) open -> slide up instead of stalling. */
    arc_realmap_ctl_tick(&ctl, (arc_coop_move){ 1, -1 }, zero);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 9);
    EXPECT(ctl.stats.p1_slides == 1);
    EXPECT(ctl.stats.p1_tile_steps == 1);
    EXPECT(ctl.stats.p1_blocked_steps == 0);

    /* 2. Straight push (1,0) into the wall: never rotated, raw intent stalls. */
    arc_realmap_ctl_tick(&ctl, (arc_coop_move){ 1, 0 }, zero);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 9);
    EXPECT(ctl.stats.p1_slides == 1);
    EXPECT(ctl.stats.p1_blocked_steps == 1);

    /* 3. Step back down, then box the diagonal in: with (10,9) also blocked,
     *    (1,-1) has no walkable axis -> raw intent -> blocked step (B-105). */
    arc_realmap_ctl_tick(&ctl, (arc_coop_move){ 0, 1 }, zero);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 10);
    s_block_10_9 = 1;
    arc_map_obj_fields f;
    memset(&f, 0, sizeof f);
    f.location_present = 1;
    f.object_type = ARC_OBJ_TYPE_WALL;
    arc_walk_grid_stamp_object(&g, &f, 10, 9);
    arc_realmap_ctl_tick(&ctl, (arc_coop_move){ 1, -1 }, zero);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 10);
    EXPECT(ctl.stats.p1_slides == 1);
    EXPECT(ctl.stats.p1_blocked_steps == 2);

    /* 4. Grid detached: the raw B-105 intent passes through untouched. */
    arc_realmap_ctl_set_astar(&ctl, NULL, 0, 0, NULL);
    arc_realmap_ctl_tick(&ctl, (arc_coop_move){ 1, -1 }, zero);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 10);
    EXPECT(ctl.stats.p1_slides == 1);
    EXPECT(ctl.stats.p1_blocked_steps == 3);
    arc_realmap_ctl_set_astar(&ctl, &g, 0, 0, NULL);

    /* 5. Target following is never slid: a pending target moves P1 through
     *    the legacy planner without touching the slide counters. */
    ctl.has_target = 1;
    ctl.target_tx = 10;
    ctl.target_ty = 12;
    arc_realmap_ctl_tick(&ctl, zero, zero);
    EXPECT(ctl.stats.p1_slides == 1);
    EXPECT(ctl.stats.p1_blocked_steps == 3);
    EXPECT(ctl.stats.p1_tile_steps == 3);

    arc_walk_grid_free(&g);

    /* 6. Fresh scene: P2's direct diagonal intent slides the same way. */
    slide_scene_init(&sc, &ctl, &g);
    s_block_10_9 = 0;
    arc_realmap_ctl_tick(&ctl, zero, (arc_coop_move){ 1, -1 });
    EXPECT(sc.coop.p2x == 10 && sc.coop.p2y == 9);
    EXPECT(ctl.stats.p2_slides == 1);
    EXPECT(ctl.stats.p1_slides == 0);
    arc_walk_grid_free(&g);

    s_wall_x = -1;
    s_block_10_9 = 0;
}

/* ---- P2 companion click-to-move: shift-click, clamp, A*, fallback (B-112) ---- */
static arc_astar_ctx s_p2_astar;

static void p2_scene_init(arc_scene *sc, arc_realmap_ctl *ctl, arc_walk_grid *g)
{
    arc_scene_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.prov.tile = dummy_tile;
    cfg.prov.walkable = always_walkable;   /* the stamped grid is the only blocker */
    cfg.prov.map_w = 64;
    cfg.prov.map_h = 64;
    cfg.proj.map_w = 64;
    cfg.proj.map_h = 64;
    cfg.proj.tile_w_px = 64;
    cfg.proj.tile_h_px = 48;
    cfg.view_w = 31;
    cfg.view_h = 31;
    cfg.p1x = 10;
    cfg.p1y = 10;
    cfg.p2_active = 1;
    cfg.p2x = 10;
    cfg.p2y = 10;
    cfg.leash_radius = 7;
    EXPECT(arc_scene_init(sc, &cfg) == 0);
    arc_realmap_ctl_init(ctl, sc, 1 /* coop */, 10, 10, NULL, NULL);
    EXPECT(arc_walk_grid_init(g, 16, 16) == 0);
    arc_realmap_ctl_set_astar(ctl, g, 0, 0, &s_p2_astar);
}

static void p2_stamp_wall(arc_walk_grid *g, int x, int y)
{
    arc_map_obj_fields f;
    memset(&f, 0, sizeof f);
    f.location_present = 1;
    f.object_type = ARC_OBJ_TYPE_WALL;
    arc_walk_grid_stamp_object(g, &f, x, y);
}

/* Feed a PRIMARY_UP at the centre pixel of tile (tx, ty) with `mod` code bits. */
static void p2_click_tile(arc_realmap_ctl *ctl, arc_scene *sc,
                          int tx, int ty, uint16_t mod)
{
    arc_coop_cam cam = arc_scene_camera(sc);
    int px = 0, py = 0;
    arc_scene_tile_to_screen(&sc->proj, cam, tx, ty, 8, 8, &px, &py);
    arc_action click = { ARC_ACT_PRIMARY_UP, ARC_P1, mod,
                         (int16_t)px, (int16_t)py };
    arc_realmap_ctl_action(ctl, &click);
}

static void test_p2_click_to_move_unit(void)
{
    arc_scene sc;
    arc_realmap_ctl ctl;
    arc_walk_grid g;
    arc_coop_move zero = { 0, 0 };

    p2_scene_init(&sc, &ctl, &g);
    p2_stamp_wall(&g, 11, 10);

    /* 1. Shift-click (12,10): P2 companion target + A* detour around the
     *    blocked (11,10); P1 keeps standing, no P1 target is set. */
    p2_click_tile(&ctl, &sc, 12, 10, ARC_PRIM_MOD_SHIFT);
    EXPECT(ctl.p2_has_target == 1);
    EXPECT(ctl.p2_target_tx == 12 && ctl.p2_target_ty == 10);
    EXPECT(ctl.p2_has_path == 1);
    EXPECT(ctl.has_target == 0);
    EXPECT(ctl.stats.clicks == 1);
    EXPECT(ctl.p2_path_len == 4);           /* detour: 4 steps, not 2 straight */
    for (int i = 0; i < 4; i++) {
        arc_realmap_ctl_tick(&ctl, zero, zero);
        EXPECT(!(sc.coop.p2x == 11 && sc.coop.p2y == 10));  /* never through the wall */
    }
    EXPECT(sc.coop.p2x == 12 && sc.coop.p2y == 10);
    EXPECT(ctl.p2_has_target == 0);
    EXPECT(ctl.stats.p2_tile_steps == 4);
    EXPECT(ctl.stats.p1_tile_steps == 0);
    EXPECT(sc.coop.p1x == 10 && sc.coop.p1y == 10);
    EXPECT(ctl.stats.p2_slides == 0);

    /* 2. Plain click still orders P1 (regression, B-107). */
    p2_click_tile(&ctl, &sc, 12, 12, 0);
    EXPECT(ctl.has_target == 1);
    EXPECT(ctl.p2_has_target == 0);

    /* 3. Shift-click onto a blocked tile snaps to the nearest walkable tile
     *    in deterministic rings (dy-then-dx): (13,10) blocked -> (12,9). */
    p2_stamp_wall(&g, 13, 10);
    p2_click_tile(&ctl, &sc, 13, 10, ARC_PRIM_MOD_SHIFT);
    EXPECT(ctl.p2_has_target == 1);
    EXPECT(ctl.p2_target_tx == 12 && ctl.p2_target_ty == 9);
    EXPECT(ctl.p2_has_path == 1);

    /* A click inside the camera but outside the leash snaps to visibility. */
    sc.los.sight_tiles = 2;
    sc.coop.cfg.leash_radius_tiles = 2;
    arc_coop_world w = arc_scene_coop_world(&sc);
    EXPECT(!arc_coop_in_visibility(&sc.coop, 15, 10, &w));
    p2_click_tile(&ctl, &sc, 15, 10, ARC_PRIM_MOD_SHIFT);
    EXPECT(arc_coop_in_visibility(&sc.coop, ctl.p2_target_tx,
                                  ctl.p2_target_ty, &w));
    sc.los.sight_tiles = 7;
    sc.coop.cfg.leash_radius_tiles = 7;

    /* 4. A direct P2 pad intent overrides and clears the companion target. */
    arc_realmap_ctl_tick(&ctl, zero, (arc_coop_move){ 1, 0 });
    EXPECT(ctl.p2_has_target == 0);
    EXPECT(ctl.p2_has_path == 0);
    EXPECT(sc.coop.p2x == 13 && sc.coop.p2y == 10);   /* straight pad push (scene authority) */
    EXPECT(ctl.stats.p2_tile_steps == 5);

    /* 5. SECONDARY clears a pending companion target. */
    ctl.p2_has_target = 1;
    ctl.p2_target_tx = 10;
    ctl.p2_target_ty = 9;
    arc_action sec = { ARC_ACT_SECONDARY_UP, ARC_P1, 0, 0, 0 };
    arc_realmap_ctl_action(&ctl, &sec);
    EXPECT(ctl.p2_has_target == 0);

    /* 6. Without a grid the companion falls back to the legacy greedy
     *    planner (B-105 semantics for P2). */
    ctl.p2_has_target = 1;
    ctl.p2_target_tx = 15;
    ctl.p2_target_ty = 9;
    arc_realmap_ctl_set_astar(&ctl, NULL, 0, 0, NULL);
    arc_realmap_ctl_tick(&ctl, zero, zero);
    EXPECT(sc.coop.p2x == 14 && sc.coop.p2y == 9);
    EXPECT(ctl.p2_has_target == 1);

    arc_walk_grid_free(&g);
}

/* -------------------------------------------------------------------------- */
/* P2 pad target cursor: right stick aims, A confirms (B-114)                  */
/* -------------------------------------------------------------------------- */

static void test_p2_pad_cursor_unit(void)
{
    arc_bindings b;
    arc_bindings_defaults(&b);
    arc_action qbuf[64];
    arc_action_queue q;
    arc_action_queue_init(&q, qbuf, 64);

    /* 1. Translator: the P2 pad's primary carries ARC_PRIM_MOD_SHIFT on both
     *    edges, and stick motion while primary is held keeps emitting CURSOR
     *    (no drag state), so the release confirms at the final cursor pixel.
     *    Fixed-clock arithmetic (dt = 16 ms, ramp 256+8k, full tilt = 1 px/ms
     *    pre-ramp) makes every position below exact, not sampled. */
    arc_pad pad;
    arc_pad_init(&pad, ARC_P2, 960, 600);
    pad.have_last = 1; pad.last_ms = 0;

    arc_input_event ax = { ARC_EV_PAD_AXIS, ARC_P2, ARC_PAD_AXIS_RX, 32767, 0, 0, 0 };
    arc_pad_feed(&pad, &ax, &b, &q);
    arc_pad_update(&pad, 16, &b, &q);
    EXPECT(pad.cx == 496 && pad.cy == 300); /* 480 + 264*16/256 = 496.5 -> 496 */
    EXPECT(q.len == 1 && q.buf[0].type == ARC_ACT_CURSOR && q.buf[0].player == ARC_P2 &&
           q.buf[0].x == 496 && q.buf[0].y == 300);

    arc_input_event adown = { ARC_EV_PAD_BUTTON, ARC_P2, ARC_PAD_A, 1, 0, 0, 0 };
    q.len = 0;
    arc_pad_feed(&pad, &adown, &b, &q);
    EXPECT(q.len == 1 && q.buf[0].type == ARC_ACT_PRIMARY_DOWN &&
           q.buf[0].player == ARC_P2 && (q.buf[0].code & ARC_PRIM_MOD_SHIFT) &&
           q.buf[0].x == 496 && q.buf[0].y == 300);

    q.len = 0;
    arc_pad_update(&pad, 32, &b, &q); /* stick still tilted: cursor, no drag */
    EXPECT(pad.cx == 513);            /* 496 + 272*16/256 = 513 */
    EXPECT(q.len == 1 && q.buf[0].type == ARC_ACT_CURSOR && q.buf[0].x == 513);

    arc_input_event aup = { ARC_EV_PAD_BUTTON, ARC_P2, ARC_PAD_A, 0, 0, 0, 0 };
    q.len = 0;
    arc_pad_feed(&pad, &aup, &b, &q);
    EXPECT(q.len == 1 && q.buf[0].type == ARC_ACT_PRIMARY_UP &&
           q.buf[0].player == ARC_P2 && (q.buf[0].code & ARC_PRIM_MOD_SHIFT) &&
           q.buf[0].x == 513 && q.buf[0].y == 300);

    /* 2. Contrast: the P1 pad keeps the plain click/drag model (B-007/B-105). */
    arc_pad pad1;
    arc_pad_init(&pad1, ARC_P1, 960, 600);
    pad1.have_last = 1; pad1.last_ms = 0;
    q.len = 0;
    arc_pad_feed(&pad1, &ax, &b, &q);
    arc_pad_update(&pad1, 16, &b, &q);
    arc_pad_feed(&pad1, &adown, &b, &q);
    EXPECT(q.buf[q.len - 1].type == ARC_ACT_PRIMARY_DOWN &&
           q.buf[q.len - 1].player == ARC_P1 && q.buf[q.len - 1].code == 0);
    q.len = 0;
    arc_pad_update(&pad1, 32, &b, &q);
    EXPECT(q.len == 1 && q.buf[0].type == ARC_ACT_DRAG_BEGIN);
    q.len = 0;
    arc_pad_feed(&pad1, &aup, &b, &q);
    EXPECT(q.len == 1 && q.buf[0].type == ARC_ACT_DRAG_END);

    /* 3. Full chain: the P2 pad action stream routes through realmap_ctl to
     *    the companion target (same bit as a shift-click, B-112) while P1
     *    keeps no target. Expected tile comes from the engine's own
     *    screen_to_tile over the release pixel (oracle), including the
     *    spawn-tile clear rule. */
    arc_scene sc;
    arc_realmap_ctl ctl;
    arc_walk_grid g;
    p2_scene_init(&sc, &ctl, &g);

    arc_pad pad2;
    arc_pad_init(&pad2, ARC_P2, 960, 600);
    pad2.have_last = 1; pad2.last_ms = 0;
    q.len = 0;
    arc_pad_feed(&pad2, &ax, &b, &q);
    arc_pad_update(&pad2, 16, &b, &q);
    arc_pad_feed(&pad2, &adown, &b, &q);
    arc_pad_update(&pad2, 32, &b, &q);
    arc_pad_feed(&pad2, &aup, &b, &q);
    for (int i = 0; i < q.len; i++) {
        arc_realmap_ctl_action(&ctl, &q.buf[i]);
    }

    arc_coop_cam cam = arc_scene_camera(&sc);
    int tx = -1, ty = -1;
    EXPECT(arc_scene_screen_to_tile(&sc.proj, cam, 513, 300, &tx, &ty) == 0);
    int want = !(tx == sc.coop.p2x && ty == sc.coop.p2y);
    EXPECT(ctl.p2_has_target == want);
    if (want) {
        EXPECT(ctl.p2_target_tx == tx && ctl.p2_target_ty == ty);
    }
    EXPECT(ctl.has_target == 0); /* the A-confirm never addresses P1 */
    EXPECT(ctl.stats.clicks == 1);
    EXPECT(ctl.stats.drags == 0);

    arc_coop_move zero = { 0, 0 };
    arc_realmap_ctl_tick(&ctl, zero, zero);
    EXPECT(ctl.stats.p1_tile_steps == 0);
    if (want) {
        EXPECT(ctl.stats.p2_tile_steps == 1); /* companion steps onto its path */
    }
    arc_walk_grid_free(&g);
}

/* -------------------------------------------------------------------------- */
/* Main test driver                                                           */
/* -------------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <arcport-bin> <scratch-dir>\n", argv[0]);
        return 1;
    }

    const char *arcport = argv[1];
    const char *scratch = argv[2];

    mkdir(scratch, 0755);

    /* 1. Unit tests */
    test_screen_to_tile_unit();
    test_drag_origin_unit();
    test_free_pan_remainder_unit();
    test_script_parser_hardening_unit(scratch);
    test_click_to_move_leash_unit();
    test_wall_slide_unit();
    test_p2_click_to_move_unit();
    test_p2_pad_cursor_unit();

    /* Build synthetic install */
    char synth_dir[512];
    snprintf(synth_dir, sizeof synth_dir, "%s/synth", scratch);
    EXPECT(build_synthetic_install(synth_dir) == 0);

    const char *data_dir = synth_dir;

    char cmd[4096];
    int code = 0;
    char *out1 = NULL;
    char *out2 = NULL;

    /* 2. Deterministic replay: same script twice -> byte-identical PNG and identical stats */
    {
        char script_path[1024];
        snprintf(script_path, sizeof script_path, "%s/det.script", scratch);
        FILE *sf = fopen(script_path, "w");
        EXPECT(sf != NULL);
        if (sf) {
            fputs("# Deterministic input script\n"
                  "0 mouse_move 480 300\n"
                  "16 key_down d\n"
                  "48 key_up d\n"
                  "64 mouse_down left 400 340\n"
                  "80 mouse_up left 400 340\n", sf);
            fclose(sf);
        }

        char shot1[1024], shot2[1024];
        snprintf(shot1, sizeof shot1, "%s/det1.png", scratch);
        snprintf(shot2, sizeof shot2, "%s/det2.png", scratch);

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\" --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, script_path, shot1);
        out1 = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(out1 != NULL);

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\" --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, script_path, shot2);
        out2 = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(out2 != NULL);

        if (out1 && out2) {
            const char *st1 = strstr(out1, "[stats]");
            const char *st2 = strstr(out2, "[stats]");
            EXPECT(st1 != NULL && st2 != NULL);
            if (st1 && st2) {
                EXPECT(strcmp(st1, st2) == 0);
            }
        }

        size_t sz1 = 0, sz2 = 0;
        char *png1 = read_file_bytes(shot1, &sz1);
        char *png2 = read_file_bytes(shot2, &sz2);
        EXPECT(png1 != NULL && png2 != NULL);
        EXPECT(sz1 > 0 && sz1 == sz2);
        if (png1 && png2 && sz1 == sz2) {
            EXPECT(memcmp(png1, png2, sz1) == 0);
        }
        free(png1); free(png2);
        free(out1); free(out2);
    }

    /* 3. Click-to-move: walkable straight path
     * On map0 with --coop, P1 starts at (32, 32).
     * Clicking (34, 32) (2 tiles away) at screen (400, 340).
     * With 4 frames, P1 reaches (34, 32).
     * Stats: p1_tile_steps == 2, p1_blocked_steps == 0, clicks == 1. */
    {
        char script_path[1024];
        snprintf(script_path, sizeof script_path, "%s/click_walk.script", scratch);
        FILE *sf = fopen(script_path, "w");
        EXPECT(sf != NULL);
        if (sf) {
            fputs("0 mouse_down left 400 340\n"
                  "10 mouse_up left 400 340\n", sf);
            fclose(sf);
        }

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --coop --input-script \"%s\" --frames 4 --stats",
                 arcport, data_dir, script_path);
        char *stats_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(stats_out != NULL);
        if (stats_out) {
            EXPECT(strstr(stats_out, "p1_tile_steps=2") != NULL);
            EXPECT(strstr(stats_out, "p1_blocked_steps=0") != NULL);
            EXPECT(strstr(stats_out, "clicks=1") != NULL);
            free(stats_out);
        }
    }

    /* 3b. P2 pad target cursor (B-114): the right stick drives the P2 pad's
     * virtual cursor (full tilt for 3 ticks -> cx 480->531), A confirms the
     * companion order. The click must route to the companion, never P1:
     * clicks=1, p1 untouched, companion takes exactly 1 step onto its path.
     * Deterministic: a second replay of the same script matches [stats]. */
    {
        char script_path[1024];
        snprintf(script_path, sizeof script_path, "%s/pad_target.script", scratch);
        FILE *sf = fopen(script_path, "w");
        EXPECT(sf != NULL);
        if (sf) {
            fputs("0 pad_axis 1 rx 32767\n"
                  "48 pad_axis 1 rx 0\n"
                  "64 pad_button 1 a 1\n"
                  "80 pad_button 1 a 0\n", sf);
            fclose(sf);
        }

        char shot1[1024], shot2[1024];
        snprintf(shot1, sizeof shot1, "%s/pad_target1.png", scratch);
        snprintf(shot2, sizeof shot2, "%s/pad_target2.png", scratch);

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --coop --input-script \"%s\" "
                 "--frames 12 --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, script_path, shot1);
        char *st1 = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(st1 != NULL);
        if (st1) {
            EXPECT(strstr(st1, "clicks=1") != NULL);
            EXPECT(strstr(st1, "p1_tile_steps=0") != NULL);
            EXPECT(strstr(st1, "p1_blocked_steps=0") != NULL);
            EXPECT(strstr(st1, "p2_tile_steps=1") != NULL);
            EXPECT(strstr(st1, "p2_blocked_steps=0") != NULL);
        }
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --coop --input-script \"%s\" "
                 "--frames 12 --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, script_path, shot2);
        char *st2 = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        if (st1 && st2) {
            const char *s1 = strstr(st1, "[stats]");
            const char *s2 = strstr(st2, "[stats]");
            EXPECT(s1 != NULL && s2 != NULL);
            if (s1 && s2) {
                EXPECT(strcmp(s1, s2) == 0);
            }
        }
        /* B-116: the overlay (aim reticle + confirmed companion target) makes
         * the frame itself part of the replay contract — two replays of the
         * same script must produce byte-identical screenshots. */
        {
            size_t sz1 = 0, sz2 = 0;
            char *png1 = read_file_bytes(shot1, &sz1);
            char *png2 = read_file_bytes(shot2, &sz2);
            EXPECT(png1 != NULL && png2 != NULL);
            EXPECT(sz1 > 0 && sz1 == sz2);
            if (png1 && png2 && sz1 == sz2) {
                EXPECT(memcmp(png1, png2, sz1) == 0);
            }
            free(png1); free(png2);
        }
        free(st1); free(st2);
    }

    /* 4. Click-to-move: blocked-mask wall
     * On map2, wall at X=34, Y=28..36.
     * P1 starts at (32, 32).
     * Click on (34, 32) at screen (400, 340).
     * Step 1: P1 moves to (33, 32).
     * Step 2: (34, 32) is blocked, so P1 cannot enter; target clears and p1_blocked_steps increments.
     * P1 stays at (33, 32) and NEVER enters (34, 32). */
    {
        char script_path[1024];
        snprintf(script_path, sizeof script_path, "%s/click_blocked.script", scratch);
        FILE *sf = fopen(script_path, "w");
        EXPECT(sf != NULL);
        if (sf) {
            fputs("0 mouse_down left 400 340\n"
                  "10 mouse_up left 400 340\n", sf);
            fclose(sf);
        }

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 2 --coop --input-script \"%s\" --frames 5 --stats",
                 arcport, data_dir, script_path);
        char *stats_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(stats_out != NULL);
        if (stats_out) {
            EXPECT(strstr(stats_out, "p1_tile_steps=1") != NULL);
            EXPECT(strstr(stats_out, "p1_blocked_steps=1") != NULL);
            EXPECT(strstr(stats_out, "clicks=1") != NULL);
            free(stats_out);
        }
    }

    /* 5. Touch input gestures:
     * - Tap: same result as mouse click script.
     * - Hold-then-move: drag pans the camera (drags == 1).
     * - Two-finger tap: clears target. */
    {
        /* Touch tap on (34, 32) */
        char tap_script[1024];
        snprintf(tap_script, sizeof tap_script, "%s/touch_tap.script", scratch);
        FILE *sf = fopen(tap_script, "w");
        EXPECT(sf != NULL);
        if (sf) {
            fputs("0 finger_down 0 400 340\n"
                  "10 finger_up 0 400 340\n", sf);
            fclose(sf);
        }

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --coop --input-script \"%s\" --frames 4 --stats",
                 arcport, data_dir, tap_script);
        char *tap_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(tap_out != NULL);
        if (tap_out) {
            EXPECT(strstr(tap_out, "p1_tile_steps=2") != NULL);
            EXPECT(strstr(tap_out, "clicks=1") != NULL);
            free(tap_out);
        }

        /* Touch hold-then-move: drag */
        char drag_script[1024];
        snprintf(drag_script, sizeof drag_script, "%s/touch_drag.script", scratch);
        sf = fopen(drag_script, "w");
        EXPECT(sf != NULL);
        if (sf) {
            fputs("0 finger_down 0 480 300\n"
                  "250 finger_move 0 560 300\n"
                  "300 finger_up 0 560 300\n", sf);
            fclose(sf);
        }

        char shot_drag[1024];
        snprintf(shot_drag, sizeof shot_drag, "%s/shot_drag.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\" --frames 20 --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, drag_script, shot_drag);
        char *drag_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(drag_out != NULL);
        if (drag_out) {
            EXPECT(strstr(drag_out, "drags=1") != NULL);
            free(drag_out);
        }

        /* Nonzero pan assertion: drag panned from (32, 32) to (33, 31).
         * Must match --center 33,31 and differ from default unpanned (32, 32). */
        char shot_drag_exp[1024];
        snprintf(shot_drag_exp, sizeof shot_drag_exp, "%s/shot_drag_exp.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --center 33,31 --screenshot-internal \"%s\"",
                 arcport, data_dir, shot_drag_exp);
        char *exp_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        free(exp_out);

        char shot_drag_orig[1024];
        snprintf(shot_drag_orig, sizeof shot_drag_orig, "%s/shot_drag_orig.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --center 32,32 --screenshot-internal \"%s\"",
                 arcport, data_dir, shot_drag_orig);
        char *orig_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        free(orig_out);

        size_t dsz = 0, esz = 0, osz = 0;
        char *dpng = read_file_bytes(shot_drag, &dsz);
        char *epng = read_file_bytes(shot_drag_exp, &esz);
        char *opng = read_file_bytes(shot_drag_orig, &osz);
        EXPECT(dpng != NULL && epng != NULL && opng != NULL);
        EXPECT(dsz > 0 && dsz == esz && dsz == osz);
        if (dpng && epng && opng && dsz == esz && dsz == osz) {
            EXPECT(memcmp(dpng, epng, dsz) == 0);
            EXPECT(memcmp(dpng, opng, dsz) != 0);
        }
        free(dpng); free(epng); free(opng);

        /* Two-finger tap clears target */
        char cancel_script[1024];
        snprintf(cancel_script, sizeof cancel_script, "%s/touch_cancel.script", scratch);
        sf = fopen(cancel_script, "w");
        EXPECT(sf != NULL);
        if (sf) {
            /* Tap (36, 32) at t=0 */
            fputs("0 finger_down 0 320 380\n"
                  "10 finger_up 0 320 380\n"
                  /* Two-finger tap at t=16 */
                  "16 finger_down 0 480 300\n"
                  "20 finger_down 1 500 300\n"
                  "30 finger_up 0 480 300\n"
                  "35 finger_up 1 500 300\n", sf);
            fclose(sf);
        }

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --coop --input-script \"%s\" --frames 6 --stats",
                 arcport, data_dir, cancel_script);
        char *cancel_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(cancel_out != NULL);
        if (cancel_out) {
            /* Target was cleared before reaching full distance (step count 1 instead of 4) */
            EXPECT(strstr(cancel_out, "p1_tile_steps=1") != NULL);
            free(cancel_out);
        }
    }

    /* 6. Keyboard scroll via mkb gives the same frame as --center at the equivalent tile */
    {
        /* Baseline: --center 33,32 */
        char shot_center[1024];
        snprintf(shot_center, sizeof shot_center, "%s/shot_center.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --center 33,32 --screenshot-internal \"%s\"",
                 arcport, data_dir, shot_center);
        char *cout = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        free(cout);

        /* Replay script: scroll right by 1 tile */
        char scroll_script[1024];
        snprintf(scroll_script, sizeof scroll_script, "%s/kb_scroll.script", scratch);
        FILE *sf = fopen(scroll_script, "w");
        EXPECT(sf != NULL);
        if (sf) {
            fputs("0 key_down d\n"
                  "16 key_up d\n", sf);
            fclose(sf);
        }

        char shot_scroll[1024];
        snprintf(shot_scroll, sizeof shot_scroll, "%s/shot_scroll.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\" --frames 2 --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, scroll_script, shot_scroll);
        char *sout = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(sout != NULL);
        if (sout) {
            EXPECT(strstr(sout, "scrolls=1") != NULL);
            free(sout);
        }

        size_t csz = 0, ssz = 0;
        char *cpng = read_file_bytes(shot_center, &csz);
        char *spng = read_file_bytes(shot_scroll, &ssz);
        EXPECT(cpng != NULL && spng != NULL);
        EXPECT(csz > 0 && csz == ssz);
        if (cpng && spng && csz == ssz) {
            EXPECT(memcmp(cpng, spng, csz) == 0);
        }
        free(cpng); free(spng);

        /* Co-op keyboard move: WASD moves P1, counts p1_tile_steps, scrolls stays 0 */
        char shot_coop_kb[1024];
        snprintf(shot_coop_kb, sizeof shot_coop_kb, "%s/shot_coop_kb.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --coop --input-script \"%s\" --frames 2 --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, scroll_script, shot_coop_kb);
        char *kb_coop_out = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(kb_coop_out != NULL);
        if (kb_coop_out) {
            EXPECT(strstr(kb_coop_out, "p1_tile_steps=1") != NULL);
            EXPECT(strstr(kb_coop_out, "scrolls=0") != NULL);
            free(kb_coop_out);
        }
    }

    /* 7. Pad stick single source in non-coop: holding stick for N ticks pans N tiles, not 2N */
    {
        char pad_script[1024];
        snprintf(pad_script, sizeof pad_script, "%s/pad_pan.script", scratch);
        FILE *pf = fopen(pad_script, "w");
        EXPECT(pf != NULL);
        if (pf) {
            fputs("0 pad_axis 0 lx 32767\n", pf);
            fclose(pf);
        }

        /* 5 frames replay: holding stick right for 5 ticks pans 5 tiles (from center 32,32 to 37,32) */
        char shot_pad[1024];
        snprintf(shot_pad, sizeof shot_pad, "%s/shot_pad.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\" --frames 5 --screenshot-internal \"%s\" --stats",
                 arcport, data_dir, pad_script, shot_pad);
        char *pout = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        EXPECT(pout != NULL);
        if (pout) {
            /* Exactly 5 scrolls, NOT 10 (no double-feed from translator ARC_ACT_SCROLL) */
            EXPECT(strstr(pout, "scrolls=5") != NULL);
            EXPECT(strstr(pout, "scrolls=10") == NULL);
            free(pout);
        }

        /* Verify camera panned to center (37, 32) */
        char shot_pad_exp[1024];
        snprintf(shot_pad_exp, sizeof shot_pad_exp, "%s/shot_pad_exp.png", scratch);
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --center 37,32 --screenshot-internal \"%s\"",
                 arcport, data_dir, shot_pad_exp);
        char *pexp = run_capture(cmd, scratch, &code);
        EXPECT(code == 0);
        free(pexp);

        size_t psz = 0, esz = 0;
        char *ppng = read_file_bytes(shot_pad, &psz);
        char *epng = read_file_bytes(shot_pad_exp, &esz);
        EXPECT(ppng != NULL && epng != NULL);
        EXPECT(psz > 0 && psz == esz);
        if (ppng && epng && psz == esz) {
            EXPECT(memcmp(ppng, epng, psz) == 0);
        }
        free(ppng); free(epng);
    }

    /* 8. Error paths and CLI guards:
     * - --input-script without --data -> rc 2
     * - Malformed script -> rc 2 with line number only, no path echo
     * - Derived frame count cap exceeded -> rc 2
     * - CLI invalid combinations with --input-script -> rc 2
     * - Bad --frames <= 0 -> rc 2 */
    {
        char fake_script[1024];
        snprintf(fake_script, sizeof fake_script, "%s/fake.script", scratch);
        snprintf(cmd, sizeof cmd, "\"%s\" --input-script \"%s\"", arcport, fake_script);
        char *err_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(err_log != NULL);
        if (err_log) {
            EXPECT(strstr(err_log, "requires --data") != NULL);
            EXPECT(strstr(err_log, fake_script) == NULL);
            EXPECT(strstr(err_log, "fake.script") == NULL);
            free(err_log);
        }

        char malformed[1024];
        snprintf(malformed, sizeof malformed, "%s/bad_syntax.script", scratch);
        FILE *bf = fopen(malformed, "w");
        EXPECT(bf != NULL);
        if (bf) {
            fputs("# comment\n0 key_down w\n16 invalid_syntax_kind\n", bf);
            fclose(bf);
        }
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\"",
                 arcport, data_dir, malformed);
        err_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(err_log != NULL);
        if (err_log) {
            EXPECT(strstr(err_log, "line 3") != NULL);
            EXPECT(strstr(err_log, malformed) == NULL);
            EXPECT(strstr(err_log, "bad_syntax.script") == NULL);
            EXPECT(strstr(err_log, scratch) == NULL);
            free(err_log);
        }

        /* Script exceeding frame cap (e.g. 700000 ms = 43751 frames > 37500) */
        char cap_script[1024];
        snprintf(cap_script, sizeof cap_script, "%s/cap_exceeded.script", scratch);
        FILE *cf = fopen(cap_script, "w");
        EXPECT(cf != NULL);
        if (cf) {
            fputs("700000 key_down w\n", cf);
            fclose(cf);
        }
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --map-index 0 --input-script \"%s\"",
                 arcport, data_dir, cap_script);
        char *cap_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(cap_log != NULL);
        if (cap_log) {
            EXPECT(strstr(cap_log, "frame count exceeds cap") != NULL);
            free(cap_log);
        }

        /* CLI guards with --input-script */
        char dummy_script[1024];
        snprintf(dummy_script, sizeof dummy_script, "%s/dummy.script", scratch);
        FILE *df = fopen(dummy_script, "w");
        EXPECT(df != NULL);
        if (df) {
            fputs("0 key_down w\n", df);
            fclose(df);
        }

        /* --present-trace */
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --input-script \"%s\" --present-trace \"%s/x.trace\"",
                 arcport, data_dir, dummy_script, scratch);
        char *g_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(g_log && strstr(g_log, "cannot be combined with --present-trace") != NULL);
        free(g_log);

        /* --stats-csv */
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --input-script \"%s\" --stats-csv \"%s/x.csv\"",
                 arcport, data_dir, dummy_script, scratch);
        g_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(g_log && strstr(g_log, "cannot be combined with --stats-csv") != NULL);
        free(g_log);

        /* --play-mp3 */
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --input-script \"%s\" --play-mp3 dummy.mp3",
                 arcport, data_dir, dummy_script);
        g_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(g_log && strstr(g_log, "cannot be combined with --play-mp3") != NULL);
        free(g_log);

        /* --frames <= 0 */
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --input-script \"%s\" --frames 0",
                 arcport, data_dir, dummy_script);
        g_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(g_log && strstr(g_log, "bad value for --frames") != NULL);
        free(g_log);

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --input-script \"%s\" --frames -1",
                 arcport, data_dir, dummy_script);
        g_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(g_log && strstr(g_log, "bad value for --frames") != NULL);
        free(g_log);

        /* ARC-27 (audit #15 rest): diagnostics never echo user-supplied
         * names — neither file names nor option-value tokens. */
        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --input-script \"%s\" --frames zzz_arc27_value",
                 arcport, data_dir, dummy_script);
        g_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 2);
        EXPECT(g_log && strstr(g_log, "bad value for --frames") != NULL);
        EXPECT(g_log && strstr(g_log, "zzz_arc27_value") == NULL);
        free(g_log);

        snprintf(cmd, sizeof cmd,
                 "\"%s\" --data \"%s\" --play-bik \"%s/zzz_arc27_missing.bik\"",
                 arcport, data_dir, scratch);
        g_log = run_capture(cmd, scratch, &code);
        EXPECT(code == 1);
        EXPECT(g_log && strstr(g_log, "cannot open BIK") != NULL);
        EXPECT(g_log && strstr(g_log, "zzz_arc27_missing") == NULL);
        EXPECT(g_log && strstr(g_log, ".bik") == NULL);
        free(g_log);
    }

    if (fails != 0) {
        printf("FAILED (%d errors)\n", fails);
        return 1;
    }
    printf("OK\n");
    return 0;
}
