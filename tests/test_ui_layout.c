/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Acceptance tests T-UI-1..T-UI-9 + determinism for SA-11 UI layout engine
 * (B-126, D-063 / D-131, docs/spec/ui-layout.md §13).
 *
 * Pure synthetic tables, rects, and an in-memory Font-flagged .art byte
 * fixture — zero game data, zero SDL, zero VFS, zero heap allocation. */
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fmt/fmt.h"
#include "ui/layout.h"

static int fails;

#define EXPECT(cond)                                                          \
    do {                                                                      \
        if (!(cond)) {                                                        \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            fails++;                                                          \
        }                                                                     \
    } while (0)

static void wr_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Build a synthetic Static (+ optional Font) .art byte buffer in `buf` with
 * `nframes` variable-width glyph frames and 1 BGRA palette slot. */
static size_t build_synth_font_art(uint8_t *buf, size_t cap,
                                   uint32_t flags,
                                   const uint32_t *widths,
                                   const uint32_t *heights,
                                   size_t nframes)
{
    const size_t hdr_sz = 132u;
    const size_t pal_sz = 1024u;
    const size_t fhdr_sz = 28u;

    size_t px_total = 0;
    for (size_t i = 0; i < nframes; i++) {
        px_total += (size_t)widths[i] * (size_t)heights[i];
    }
    size_t total = hdr_sz + pal_sz + nframes * fhdr_sz + px_total;
    if (total > cap) {
        return 0;
    }

    memset(buf, 0, total);
    wr_u32_le(buf + 0x00, flags);
    wr_u32_le(buf + 0x04, 1u);               /* frame_rate */
    wr_u32_le(buf + 0x08, 8u);               /* rotation_count */
    wr_u32_le(buf + 0x0C, 1u);               /* palette_id[0] present */
    wr_u32_le(buf + 0x20, (uint32_t)nframes);/* frame_count */
    wr_u32_le(buf + 0x44, (uint32_t)px_total);

    /* 256-entry BGRA palette: index 0 transparent, index k>0 opaque. */
    uint8_t *pal = buf + hdr_sz;
    for (unsigned i = 1; i < 256u; i++) {
        pal[i * 4u + 0u] = (uint8_t)(i * 3u); /* B */
        pal[i * 4u + 1u] = (uint8_t)(i * 5u); /* G */
        pal[i * 4u + 2u] = (uint8_t)(i * 7u); /* R */
        pal[i * 4u + 3u] = 255u;              /* A */
    }

    uint8_t *fhdr = pal + pal_sz;
    uint8_t *pix = fhdr + nframes * fhdr_sz;
    size_t pix_off = 0;
    for (size_t f = 0; f < nframes; f++) {
        uint32_t w = widths[f];
        uint32_t h = heights[f];
        uint32_t dsz = w * h;
        uint8_t *fh = fhdr + f * fhdr_sz;
        wr_u32_le(fh + 0x00, w);
        wr_u32_le(fh + 0x04, h);
        wr_u32_le(fh + 0x08, dsz);

        /* ART stores rows bottom-to-top: row 0 is bottom, row h-1 is top.
         * Mark (x=0, top row) as transparent index 0, rest of top row with
         * (10 + f), and bottom row with (20 + f). */
        uint8_t *blob = pix + pix_off;
        for (uint32_t ry = 0; ry < h; ry++) {
            uint8_t val = (ry == h - 1u) ? (uint8_t)(10u + f)
                        : (ry == 0u)     ? (uint8_t)(20u + f)
                                         : (uint8_t)(30u + f);
            for (uint32_t rx = 0; rx < w; rx++) {
                blob[(size_t)ry * w + rx] = val;
            }
        }
        if (w > 0 && h > 0) {
            blob[(size_t)(h - 1u) * w + 0u] = 0u; /* top-left transparent */
        }
        pix_off += dsz;
    }
    return total;
}

static const arc_ui_elem_def NINE_ANCHOR_TABLE[9] = {
    { 100, ARC_UI_ANCHOR_TOP_LEFT,      0,  0, 120, 40, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 101, ARC_UI_ANCHOR_TOP,           0,  0, 140, 36, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 102, ARC_UI_ANCHOR_TOP_RIGHT,     0,  0, 110, 44, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 103, ARC_UI_ANCHOR_LEFT,          0,  0,  64, 90, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 104, ARC_UI_ANCHOR_CENTER,        0,  0, 240,160, 2, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 105, ARC_UI_ANCHOR_RIGHT,         0,  0,  72, 88, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 106, ARC_UI_ANCHOR_BOTTOM_LEFT,   0,  0, 128, 52, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 107, ARC_UI_ANCHOR_BOTTOM,        0,  0, 320, 64, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
    { 108, ARC_UI_ANCHOR_BOTTOM_RIGHT,  0,  0, 116, 48, 1, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD }
};

/* T-UI-1 — anchor resolution at both base sizes (960x600 and 800x600). */
static void test_tui1_anchor_resolution(void)
{
    const int sizes[2][2] = {
        { ARC_UI_WIDESCREEN_W, ARC_UI_WIDESCREEN_H },
        { ARC_UI_NARROW_W,     ARC_UI_NARROW_H     }
    };

    EXPECT(arc_ui_strerror(ARC_UI_OK) != NULL);
    EXPECT(arc_ui_strerror(ARC_UI_EINVAL) != NULL);
    EXPECT(arc_ui_strerror(ARC_UI_ERANGE) != NULL);
    EXPECT(arc_ui_strerror(ARC_UI_ENOENT) != NULL);
    EXPECT(arc_ui_strerror(ARC_UI_EDENIED) != NULL);
    EXPECT(arc_ui_strerror(ARC_UI_EFULL) != NULL);
    EXPECT(arc_ui_strerror(-999) != NULL);

    for (int s = 0; s < 2; s++) {
        int W = sizes[s][0];
        int H = sizes[s][1];
        arc_ui_cfg cfg = arc_ui_cfg_default();
        cfg.surface_w = W;
        cfg.surface_h = H;

        arc_ui_layout ui;
        EXPECT(arc_ui_init(&ui, &cfg, NINE_ANCHOR_TABLE, 9) == ARC_UI_OK);

        const arc_ui_resolved_elem *elems = NULL;
        size_t count = 0;
        EXPECT(arc_ui_layout_get(&ui, &elems, &count) == ARC_UI_OK);
        EXPECT(count == 9);
        if (count != 9 || !elems) {
            return;
        }

        for (size_t i = 0; i < 9; i++) {
            const arc_ui_elem_def *d = &NINE_ANCHOR_TABLE[i];
            arc_rect r = elems[i].rect;
            EXPECT(elems[i].on_surface == 1);
            EXPECT(arc_ui_rect_on_surface(r, W, H) == 1);
            EXPECT(r.w == d->w && r.h == d->h);

            int col = (int)d->anchor % 3;
            int row = (int)d->anchor / 3;
            if (col == 0) EXPECT(r.x == 0);
            if (col == 1) EXPECT(r.x == (W - d->w) / 2);
            if (col == 2) EXPECT(r.x + r.w == W);
            if (row == 0) EXPECT(r.y == 0);
            if (row == 1) EXPECT(r.y == (H - d->h) / 2);
            if (row == 2) EXPECT(r.y + r.h == H);
        }
    }

    /* Signed offsets and checked 64-bit overflow rejection (no UB). */
    arc_rect r = { 0 };
    EXPECT(arc_ui_resolve_rect(ARC_UI_ANCHOR_BOTTOM_RIGHT, -12, -8, 100, 40,
                               960, 600, &r) == ARC_UI_OK);
    EXPECT(r.x == 960 - 100 - 12 && r.y == 600 - 40 - 8);
    EXPECT(arc_ui_rect_on_surface(r, 960, 600) == 1);

    EXPECT(arc_ui_resolve_rect(ARC_UI_ANCHOR_BOTTOM_RIGHT, INT_MAX, 0, 10, 10,
                               960, 600, &r) == ARC_UI_ERANGE);
    EXPECT(arc_ui_resolve_rect(ARC_UI_ANCHOR_TOP_LEFT, 0, 0, -1, 10,
                               960, 600, &r) == ARC_UI_EINVAL);
    EXPECT(arc_ui_resolve_rect(ARC_UI_ANCHOR_TOP_LEFT, 0, 0, 10, 10,
                               0, 600, &r) == ARC_UI_EINVAL);

    arc_rect ovf = { INT_MAX - 2, 0, 10, 10 };
    EXPECT(arc_ui_rect_on_surface(ovf, 960, 600) == 0);
}

/* T-UI-2 — no hard-coded offsets; layout delta matches pure anchor math. */
static void test_tui2_no_hardcoded_offsets(void)
{
    arc_ui_cfg cfg_wide = arc_ui_cfg_default();
    arc_ui_cfg cfg_narrow = arc_ui_cfg_default();
    cfg_narrow.surface_w = ARC_UI_NARROW_W;
    cfg_narrow.surface_h = ARC_UI_NARROW_H;
    arc_ui_cfg cfg_custom = arc_ui_cfg_default();
    cfg_custom.surface_w = 1024;
    cfg_custom.surface_h = 768;

    arc_ui_layout wide, narrow, custom;
    EXPECT(arc_ui_init(&wide, &cfg_wide, NINE_ANCHOR_TABLE, 9) == ARC_UI_OK);
    EXPECT(arc_ui_init(&narrow, &cfg_narrow, NINE_ANCHOR_TABLE, 9) == ARC_UI_OK);
    EXPECT(arc_ui_init(&custom, &cfg_custom, NINE_ANCHOR_TABLE, 9) == ARC_UI_OK);
    EXPECT(arc_ui_layout_frame(&wide) == ARC_UI_OK);
    EXPECT(arc_ui_layout_frame(&narrow) == ARC_UI_OK);
    EXPECT(arc_ui_layout_frame(&custom) == ARC_UI_OK);

    int dw_wn = ARC_UI_WIDESCREEN_W - ARC_UI_NARROW_W; /* 160 */
    int dw_cw = 1024 - ARC_UI_WIDESCREEN_W;            /* 64  */
    int dh_cw = 768 - ARC_UI_WIDESCREEN_H;             /* 168 */

    for (size_t i = 0; i < 9; i++) {
        arc_rect rw = wide.resolved[i].rect;
        arc_rect rn = narrow.resolved[i].rect;
        arc_rect rc = custom.resolved[i].rect;
        int col = (int)NINE_ANCHOR_TABLE[i].anchor % 3;
        int row = (int)NINE_ANCHOR_TABLE[i].anchor / 3;

        int exp_dx_wn = (col == 0) ? 0 : (col == 1) ? (dw_wn / 2) : dw_wn;
        EXPECT(rw.x - rn.x == exp_dx_wn);
        EXPECT(rw.y - rn.y == 0);

        int exp_dx_cw = (col == 0) ? 0 : (col == 1) ? (dw_cw / 2) : dw_cw;
        int exp_dy_cw = (row == 0) ? 0 : (row == 1) ? (dh_cw / 2) : dh_cw;
        EXPECT(rc.x - rw.x == exp_dx_cw);
        EXPECT(rc.y - rw.y == exp_dy_cw);

        /* Right/bottom anchored elements never sit at literal 640x480/800x600. */
        if (col == 2) {
            EXPECT(rw.x + rw.w != 640 && rw.x + rw.w != 800);
            EXPECT(rc.x + rc.w == 1024);
        }
        if (row == 2) {
            EXPECT(rw.y + rw.h != 480);
            EXPECT(rc.y + rc.h == 768);
        }
    }
}

/* T-UI-3 — pillarbox fit math & degenerate zero/negative input safety. */
static void test_tui3_pillarbox_fit(void)
{
    arc_rect f_wide = arc_present_fit(960, 600, 1920, 1200);
    EXPECT(f_wide.x == 0 && f_wide.y == 0 && f_wide.w == 1920 && f_wide.h == 1200);

    arc_rect f_narrow = arc_present_fit(800, 600, 1920, 1200);
    EXPECT(f_narrow.x == 160 && f_narrow.y == 0 &&
           f_narrow.w == 1600 && f_narrow.h == 1200);

    /* Degenerate dims => empty rect and 0 from inverse-fit (never div-by-0). */
    arc_rect deg0 = arc_present_fit(0, 600, 1920, 1200);
    arc_rect deg1 = arc_present_fit(960, -1, 1920, 1200);
    arc_rect deg2 = arc_present_fit(960, 600, 0, 1200);
    arc_rect deg3 = arc_present_fit(960, 600, 1920, -5);
    EXPECT(deg0.w == 0 && deg0.h == 0);
    EXPECT(deg1.w == 0 && deg1.h == 0);
    EXPECT(deg2.w == 0 && deg2.h == 0);
    EXPECT(deg3.w == 0 && deg3.h == 0);

    int ix = -1, iy = -1;
    EXPECT(arc_ui_device_to_internal(0, 600, 1920, 1200, 100, 100, &ix, &iy) == 0);
    EXPECT(arc_ui_device_to_internal(960, 0, 1920, 1200, 100, 100, &ix, &iy) == 0);
    EXPECT(arc_ui_device_to_internal(960, 600, 0, 1200, 100, 100, &ix, &iy) == 0);
    EXPECT(arc_ui_device_to_internal(960, 600, 1920, 0, 100, 100, &ix, &iy) == 0);
}

/* T-UI-4 — inverse-fit hit-test, pillarbox rejection, corners, and z-order. */
static void test_tui4_inverse_fit_and_zorder(void)
{
    int ix = 0, iy = 0;

    /* 960x600 -> 1920x1200 centre and corners. */
    EXPECT(arc_ui_device_to_internal(960, 600, 1920, 1200, 960, 600, &ix, &iy) == 1);
    EXPECT(ix == 480 && iy == 300);

    EXPECT(arc_ui_device_to_internal(960, 600, 1920, 1200, 0, 0, &ix, &iy) == 1);
    EXPECT(ix == 0 && iy == 0);
    EXPECT(arc_ui_device_to_internal(960, 600, 1920, 1200, 1919, 1199, &ix, &iy) == 1);
    EXPECT(ix == 959 && iy == 599);

    /* 800x600 -> 1920x1200 pillarboxed at x in [160, 1760). */
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 960, 600, &ix, &iy) == 1);
    EXPECT(ix == 400 && iy == 300);

    /* Clicks in left/right pillarbox bars yield no hit. */
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 0, 600, &ix, &iy) == 0);
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 159, 600, &ix, &iy) == 0);
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 1760, 600, &ix, &iy) == 0);
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 1919, 600, &ix, &iy) == 0);

    /* Four corners of fit rect map to four surface corners. */
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 160, 0, &ix, &iy) == 1);
    EXPECT(ix == 0 && iy == 0);
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 1759, 0, &ix, &iy) == 1);
    EXPECT(ix == 799 && iy == 0);
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 160, 1199, &ix, &iy) == 1);
    EXPECT(ix == 0 && iy == 599);
    EXPECT(arc_ui_device_to_internal(800, 600, 1920, 1200, 1759, 1199, &ix, &iy) == 1);
    EXPECT(ix == 799 && iy == 599);

    /* Overlap z-order + tie-break on later table index. */
    const arc_ui_elem_def overlap_defs[3] = {
        { 1, ARC_UI_ANCHOR_TOP_LEFT,  0,  0, 400, 300,  0, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_WORLD },
        { 2, ARC_UI_ANCHOR_CENTER,    0,  0, 200, 200, 10, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD   },
        { 3, ARC_UI_ANCHOR_CENTER,   20, 20, 100, 100, 10, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD   }
    };
    arc_ui_cfg cfg = arc_ui_cfg_default();
    cfg.surface_w = ARC_UI_NARROW_W;
    cfg.surface_h = ARC_UI_NARROW_H;

    arc_ui_layout ui;
    EXPECT(arc_ui_init(&ui, &cfg, overlap_defs, 3) == ARC_UI_OK);

    arc_ui_hit hit;
    /* Pillarbox click => ARC_UI_ENOENT. */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 100, 600, ARC_COOP_OWNER_P1, &hit) ==
           ARC_UI_ENOENT);

    /* Non-overlapped world corner (ix=10, iy=10 -> device 180, 20) => elem 1. */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 180, 20, ARC_COOP_OWNER_P1, &hit) ==
           ARC_UI_OK);
    EXPECT(hit.elem.id == 1);

    /* Overlap between elem 1 (z=0) and elem 2 (z=10), outside elem 3:
     * elem 2 spans [300,500)x[200,400); elem 3 spans [370,470)x[270,370).
     * Pick ix=320, iy=220 -> device (160 + 640, 440) = (800, 440). */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 800, 440, ARC_COOP_OWNER_P1, &hit) ==
           ARC_UI_OK);
    EXPECT(hit.elem.id == 2);

    /* Tie-break at same z=10 (ix=400, iy=300 -> device 960, 600) => later idx 3. */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 960, 600, ARC_COOP_OWNER_P1, &hit) ==
           ARC_UI_OK);
    EXPECT(hit.elem.id == 3);
}

/* T-UI-5 — Compact UI toggle (F10) at both 960x600 and 800x600. */
static void test_tui5_compact_toggle(void)
{
    const arc_ui_elem_def hud_presets[3] = {
        { 10, ARC_UI_ANCHOR_TOP_LEFT, 0, 0, 800, 600, 0, ARC_UI_PRESET_BOTH,    ARC_UI_ROLE_WORLD },
        { 20, ARC_UI_ANCHOR_BOTTOM,   0, 0, 800,  96, 5, ARC_UI_PRESET_FULL,    ARC_UI_ROLE_HUD   },
        { 20, ARC_UI_ANCHOR_BOTTOM,   0, 0, 520,  48, 5, ARC_UI_PRESET_COMPACT, ARC_UI_ROLE_HUD   }
    };
    const int widths[2] = { ARC_UI_WIDESCREEN_W, ARC_UI_NARROW_W };

    for (int s = 0; s < 2; s++) {
        arc_ui_cfg cfg = arc_ui_cfg_default();
        cfg.surface_w = widths[s];
        cfg.surface_h = 600;

        arc_ui_layout ui;
        EXPECT(arc_ui_init(&ui, &cfg, hud_presets, 3) == ARC_UI_OK);
        EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);

        arc_ui_resolved_elem full_bar, compact_bar, back_bar;
        EXPECT(arc_ui_find_resolved(&ui, 20, &full_bar) == ARC_UI_OK);
        EXPECT(full_bar.on_surface == 1);
        EXPECT(arc_ui_rect_on_surface(full_bar.rect, widths[s], 600) == 1);

        /* F10 switches to compact preset. */
        EXPECT(arc_ui_toggle_compact(&ui) == ARC_UI_OK);
        EXPECT(ui.cfg.compact_ui == 1);
        EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
        EXPECT(arc_ui_find_resolved(&ui, 20, &compact_bar) == ARC_UI_OK);
        EXPECT(compact_bar.on_surface == 1);
        EXPECT(arc_ui_rect_on_surface(compact_bar.rect, widths[s], 600) == 1);

        EXPECT(compact_bar.rect.w < full_bar.rect.w);
        EXPECT(compact_bar.rect.h < full_bar.rect.h);
        EXPECT(compact_bar.rect.y != full_bar.rect.y);

        /* Second F10 restores full preset. */
        EXPECT(arc_ui_toggle_compact(&ui) == ARC_UI_OK);
        EXPECT(ui.cfg.compact_ui == 0);
        EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
        EXPECT(arc_ui_find_resolved(&ui, 20, &back_bar) == ARC_UI_OK);
        EXPECT(back_bar.rect.x == full_bar.rect.x &&
               back_bar.rect.y == full_bar.rect.y &&
               back_bar.rect.w == full_bar.rect.w &&
               back_bar.rect.h == full_bar.rect.h);
    }
}

/* T-UI-6 — MenuPosition 0/1/2 anchoring at both sizes (B-073 configurable). */
static void test_tui6_menu_position(void)
{
    const arc_ui_elem_def menu_defs[1] = {
        { 50, ARC_UI_ANCHOR_CENTER, 0, 0, 260, 180, 10, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_MENU_BLOCK }
    };
    const int widths[2] = { ARC_UI_WIDESCREEN_W, ARC_UI_NARROW_W };

    for (int s = 0; s < 2; s++) {
        arc_ui_cfg cfg = arc_ui_cfg_default();
        cfg.surface_w = widths[s];
        cfg.surface_h = 600;

        arc_ui_layout ui;
        EXPECT(arc_ui_init(&ui, &cfg, menu_defs, 1) == ARC_UI_OK);

        arc_rect rects[3];
        for (int mp = 0; mp < 3; mp++) {
            EXPECT(arc_ui_set_menu_position(&ui, mp) == ARC_UI_OK);
            EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
            arc_ui_resolved_elem res;
            EXPECT(arc_ui_find_resolved(&ui, 50, &res) == ARC_UI_OK);
            EXPECT(res.on_surface == 1);
            EXPECT(arc_ui_rect_on_surface(res.rect, widths[s], 600) == 1);
            rects[mp] = res.rect;
        }

        /* Horizontal centring identical; vertical placements all distinct. */
        EXPECT(rects[0].x == (widths[s] - 260) / 2);
        EXPECT(rects[1].x == rects[0].x && rects[2].x == rects[0].x);
        EXPECT(rects[0].y != rects[1].y);
        EXPECT(rects[1].y != rects[2].y);
        EXPECT(rects[0].y != rects[2].y);

    /* Out-of-range MenuPosition rejected without mutating state. */
        EXPECT(arc_ui_set_menu_position(&ui, -1) == ARC_UI_ERANGE);
        EXPECT(arc_ui_set_menu_position(&ui, 3) == ARC_UI_ERANGE);
        EXPECT(ui.cfg.menu_position == 2);
    }

    /* Custom menu_pos_map permutation (UNVERIFIED -> B-073 configurability). */
    arc_ui_cfg perm_cfg = arc_ui_cfg_default();
    perm_cfg.menu_pos_map[0] = ARC_UI_ANCHOR_BOTTOM;
    perm_cfg.menu_pos_map[1] = ARC_UI_ANCHOR_TOP;
    perm_cfg.menu_pos_map[2] = ARC_UI_ANCHOR_CENTER;
    perm_cfg.menu_position = 0;

    arc_ui_layout perm_ui;
    EXPECT(arc_ui_init(&perm_ui, &perm_cfg, menu_defs, 1) == ARC_UI_OK);
    EXPECT(arc_ui_layout_frame(&perm_ui) == ARC_UI_OK);
    arc_ui_resolved_elem bottom_res;
    EXPECT(arc_ui_find_resolved(&perm_ui, 50, &bottom_res) == ARC_UI_OK);
    EXPECT(bottom_res.effective_anchor == ARC_UI_ANCHOR_BOTTOM);
    EXPECT(bottom_res.rect.y == 600 - 180);
}

/* T-UI-7 — Font-flagged ART glyph lookup, pen advance, unmapped safety, blit. */
static void test_tui7_font_glyph_stub(void)
{
    uint8_t art_bytes[4096];
    uint8_t nonfont_bytes[4096];
    const uint32_t widths[4]  = { 6u, 8u, 5u, 9u };
    const uint32_t heights[4] = { 12u, 12u, 10u, 12u };

    size_t art_len = build_synth_font_art(
        art_bytes, sizeof art_bytes,
        ARC_ART_FLAG_STATIC | ARC_ART_FLAG_FONT,
        widths, heights, 4);
    EXPECT(art_len > 0);

    arc_art font_art;
    EXPECT(arc_art_open(art_bytes, art_len, &font_art) == ARC_FMT_OK);
    EXPECT(font_art.hdr.frames == 4u);

    /* Non-Font ART must be rejected by arc_ui_font_init. */
    size_t nf_len = build_synth_font_art(
        nonfont_bytes, sizeof nonfont_bytes,
        ARC_ART_FLAG_STATIC, widths, heights, 4);
    arc_art nonfont_art;
    EXPECT(arc_art_open(nonfont_bytes, nf_len, &nonfont_art) == ARC_FMT_OK);

    int32_t map[ARC_UI_FONT_CODE_COUNT];
    arc_ui_font_map_clear(map);
    EXPECT(map[0] == -1 && map['A'] == -1 && map[255] == -1);
    map['A'] = 0;
    map['B'] = 1;
    map['C'] = 2;
    map[' '] = 3;
    map['!'] = 99; /* >= hdr.frames: must be treated as unmapped, no OOB read */

    arc_ui_font font;
    EXPECT(arc_ui_font_init(&font, &nonfont_art, map, 0, 0) == ARC_UI_EINVAL);
    EXPECT(arc_ui_font_init(&font, &font_art, map, 0, 0) == ARC_UI_OK);

    const uint8_t sample[] = { 'A', 'B', '?', 'C', '!' };
    arc_ui_glyph_pos glyphs[8];
    size_t written = 0;
    arc_ui_text_metrics m;
    EXPECT(arc_ui_font_layout_line(&font, sample, sizeof sample, 10, 20,
                                   glyphs, 8, &written, &m) == ARC_UI_OK);
    EXPECT(written == 3);
    EXPECT(m.mapped_glyphs == 3);
    EXPECT(m.unmapped_codes == 2); /* '?' (-1) and '!' (99 >= 4) */
    EXPECT(m.advance_x == 6 + 8 + 5);
    EXPECT(m.max_height == 12);

    EXPECT(glyphs[0].code == 'A' && glyphs[0].frame_idx == 0u &&
           glyphs[0].pen_x == 10 && glyphs[0].pen_y == 20 && glyphs[0].width == 6);
    EXPECT(glyphs[1].code == 'B' && glyphs[1].frame_idx == 1u &&
           glyphs[1].pen_x == 16 && glyphs[1].width == 8);
    EXPECT(glyphs[2].code == 'C' && glyphs[2].frame_idx == 2u &&
           glyphs[2].pen_x == 24 && glyphs[2].width == 5);

    /* Measure span matches layout metrics. */
    arc_ui_text_metrics m2;
    EXPECT(arc_ui_font_measure_span(&font, sample, sizeof sample, &m2) == ARC_UI_OK);
    EXPECT(m2.advance_x == m.advance_x &&
           m2.mapped_glyphs == m.mapped_glyphs &&
           m2.unmapped_codes == m.unmapped_codes);

    /* Optional kerning + fallback_advance + caller-owned surface glyph blit. */
    arc_ui_font font_kern;
    EXPECT(arc_ui_font_init(&font_kern, &font_art, map, 1, 4) == ARC_UI_OK);

    uint32_t px_buf[64 * 32];
    arc_surface surf;
    arc_surface_init(&surf, px_buf, 64, 32);
    arc_surface_fill(&surf, 0xFF112233u);

    uint8_t scratch[256];
    arc_ui_text_metrics dm;
    EXPECT(arc_ui_font_draw_line(&font_kern, &surf, sample, sizeof sample,
                                 4, 6, scratch, sizeof scratch, &dm) == ARC_UI_OK);
    /* 3 mapped glyphs (widths 6+1, 8+1, 5+1 = 22) + 2 unmapped * 4 = 30. */
    EXPECT(dm.advance_x == 30);
    EXPECT(dm.mapped_glyphs == 3 && dm.unmapped_codes == 2);

    /* Top-left pixel of glyph 'A' at (4, 6) had index 0 => background preserved;
     * adjacent pixel (5, 6) had top-row index 10 => blitted non-background,
     * and bottom-row pixel (5, 6 + 11) differs from top-row pixel (vertical flip). */
    EXPECT(px_buf[6 * 64 + 4] == 0xFF112233u);
    EXPECT(px_buf[6 * 64 + 5] != 0xFF112233u);
    EXPECT(px_buf[17 * 64 + 5] != 0xFF112233u);
    EXPECT(px_buf[6 * 64 + 5] != px_buf[17 * 64 + 5]);
}

/* T-UI-8 — co-op story-UI lockout & personal overlay priority (D-058). */
static void test_tui8_coop_story_lockout_and_modality(void)
{
    const arc_ui_elem_def coop_defs[3] = {
        { 1, ARC_UI_ANCHOR_TOP_LEFT,     10, 10, 200, 120,  5, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_COMPANION_ACTION },
        { 2, ARC_UI_ANCHOR_BOTTOM_RIGHT,-10,-10, 220, 160, 10, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_PERSONAL_OVERLAY },
        { 3, ARC_UI_ANCHOR_CENTER,        0,  0, 360, 220, 20, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_STORY_UI         }
    };
    arc_ui_cfg cfg = arc_ui_cfg_default();
    arc_ui_layout ui;
    EXPECT(arc_ui_init(&ui, &cfg, coop_defs, 3) == ARC_UI_OK);

    arc_ui_hit hit;
    /* Centre (960, 600 -> internal 480, 300) hits STORY_UI (id 3):
     * P2 rejected & counted, never queued; P1 accepted. */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 960, 600, ARC_COOP_OWNER_P2, &hit) ==
           ARC_UI_EDENIED);
    EXPECT(ui.p2_story_denied == 1u);
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 960, 600, ARC_COOP_OWNER_P1, &hit) ==
           ARC_UI_OK);
    EXPECT(hit.elem.id == 3);

    /* Companion-action rect (internal 50, 50 -> device 100, 100): P2 accepted. */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 100, 100, ARC_COOP_OWNER_P2, &hit) ==
           ARC_UI_OK);
    EXPECT(hit.elem.id == 1);

    /* Personal overlay modality: one of inventory/character at a time, P1 wins. */
    EXPECT(arc_ui_open_personal_overlay(&ui, ARC_COOP_OWNER_P2,
                                        ARC_UI_OVERLAY_INVENTORY) == ARC_UI_OK);
    EXPECT(ui.overlay_kind == ARC_UI_OVERLAY_INVENTORY &&
           ui.overlay_owner == ARC_COOP_OWNER_P2);

    /* P2 operates own overlay (internal 840, 500 -> device 1680, 1000); P1
     * cannot operate P2's open overlay as P1's own without opening P1's. */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 1680, 1000, ARC_COOP_OWNER_P2, &hit) ==
           ARC_UI_OK);
    EXPECT(hit.elem.id == 2);
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 1680, 1000, ARC_COOP_OWNER_P1, &hit) ==
           ARC_UI_EDENIED);

    /* P2 switching to CHARACTER replaces INVENTORY (still one overlay). */
    EXPECT(arc_ui_open_personal_overlay(&ui, ARC_COOP_OWNER_P2,
                                        ARC_UI_OVERLAY_CHARACTER) == ARC_UI_OK);
    EXPECT(ui.overlay_kind == ARC_UI_OVERLAY_CHARACTER &&
           ui.overlay_owner == ARC_COOP_OWNER_P2);

    /* P1 opening INVENTORY preempts P2's CHARACTER overlay. */
    EXPECT(arc_ui_open_personal_overlay(&ui, ARC_COOP_OWNER_P1,
                                        ARC_UI_OVERLAY_INVENTORY) == ARC_UI_OK);
    EXPECT(ui.overlay_kind == ARC_UI_OVERLAY_INVENTORY &&
           ui.overlay_owner == ARC_COOP_OWNER_P1);

    /* P2 cannot preempt P1's open overlay or close it. */
    EXPECT(arc_ui_open_personal_overlay(&ui, ARC_COOP_OWNER_P2,
                                        ARC_UI_OVERLAY_CHARACTER) == ARC_UI_EDENIED);
    EXPECT(arc_ui_close_personal_overlay(&ui, ARC_COOP_OWNER_P2) == ARC_UI_EDENIED);
    EXPECT(ui.overlay_kind == ARC_UI_OVERLAY_INVENTORY &&
           ui.overlay_owner == ARC_COOP_OWNER_P1);

    /* P2 cannot open story UI; P1 opening story UI preempts personal overlay
     * and blocks P2 companion actions & overlay opens until closed by P1. */
    EXPECT(arc_ui_open_story_ui(&ui, ARC_COOP_OWNER_P2,
                                ARC_COOP_CAT_DIALOGUE) == ARC_UI_EDENIED);
    EXPECT(arc_ui_open_story_ui(&ui, ARC_COOP_OWNER_P1,
                                ARC_COOP_CAT_DIALOGUE) == ARC_UI_OK);
    EXPECT(ui.story_open == 1);
    EXPECT(ui.overlay_kind == ARC_UI_OVERLAY_NONE && ui.overlay_owner == 0);

    EXPECT(arc_ui_open_personal_overlay(&ui, ARC_COOP_OWNER_P2,
                                        ARC_UI_OVERLAY_INVENTORY) == ARC_UI_EDENIED);
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 100, 100, ARC_COOP_OWNER_P2, &hit) ==
           ARC_UI_EDENIED);
    EXPECT(arc_ui_close_story_ui(&ui, ARC_COOP_OWNER_P2) == ARC_UI_EDENIED);

    uint32_t denied_before_close = ui.p2_story_denied;
    EXPECT(denied_before_close >= 4u);
    EXPECT(arc_ui_close_story_ui(&ui, ARC_COOP_OWNER_P1) == ARC_UI_OK);
    EXPECT(ui.story_open == 0);
    EXPECT(ui.p2_story_denied == denied_before_close); /* nothing queued/flushed */

    /* After story UI closes, fresh P2 companion actions work normally again. */
    EXPECT(arc_ui_hit_test(&ui, 1920, 1200, 100, 100, ARC_COOP_OWNER_P2, &hit) ==
           ARC_UI_OK);
}

/* T-UI-9 — layout recompute is compute-once across frames (SA-11 §10). */
static void test_tui9_compute_once(void)
{
    arc_ui_cfg cfg = arc_ui_cfg_default();
    arc_ui_layout ui;
    EXPECT(arc_ui_init(&ui, &cfg, NINE_ANCHOR_TABLE, 9) == ARC_UI_OK);
    EXPECT(ui.recompute_count == 0u && ui.dirty == 1);

    /* First frame resolves once; 60 idle frames + same-size calls stay at 1. */
    for (int f = 0; f < 60; f++) {
        EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
        EXPECT(arc_ui_set_surface_size(&ui, 960, 600) == ARC_UI_OK);
        EXPECT(arc_ui_set_compact(&ui, 0) == ARC_UI_OK);
        EXPECT(arc_ui_set_menu_position(&ui, 1) == ARC_UI_OK);
    }
    EXPECT(ui.recompute_count == 1u);

    /* Surface size change -> bumps recompute_count to 2, then stays 2. */
    EXPECT(arc_ui_set_surface_size(&ui, 800, 600) == ARC_UI_OK);
    for (int f = 0; f < 10; f++) {
        EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
    }
    EXPECT(ui.recompute_count == 2u);

    /* F10 Compact UI toggle -> bumps recompute_count to 3, then stays 3. */
    EXPECT(arc_ui_toggle_compact(&ui) == ARC_UI_OK);
    for (int f = 0; f < 10; f++) {
        EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
    }
    EXPECT(ui.recompute_count == 3u);

    /* MenuPosition change -> bumps recompute_count to 4, then stays 4. */
    EXPECT(arc_ui_set_menu_position(&ui, 2) == ARC_UI_OK);
    for (int f = 0; f < 10; f++) {
        EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
    }
    EXPECT(ui.recompute_count == 4u);
}

/* Determinism (D-025 / D-026): identical scripted session yields byte-equal state. */
static void test_determinism(void)
{
    arc_ui_layout a, b;
    memset(&a, 0xA5, sizeof a);
    memset(&b, 0x5A, sizeof b);

    for (int rep = 0; rep < 2; rep++) {
        arc_ui_layout *u = rep ? &b : &a;
        arc_ui_cfg cfg = arc_ui_cfg_default();
        arc_ui_hit hit;
        EXPECT(arc_ui_init(u, &cfg, NINE_ANCHOR_TABLE, 9) == ARC_UI_OK);
        EXPECT(arc_ui_layout_frame(u) == ARC_UI_OK);
        (void)arc_ui_hit_test(u, 1920, 1200, 960, 600, ARC_COOP_OWNER_P1, &hit);
        EXPECT(arc_ui_toggle_compact(u) == ARC_UI_OK);
        EXPECT(arc_ui_set_surface_size(u, 800, 600) == ARC_UI_OK);
        EXPECT(arc_ui_layout_frame(u) == ARC_UI_OK);
        EXPECT(arc_ui_open_personal_overlay(u, ARC_COOP_OWNER_P2,
                                            ARC_UI_OVERLAY_INVENTORY) == ARC_UI_OK);
        EXPECT(arc_ui_open_story_ui(u, ARC_COOP_OWNER_P1,
                                    ARC_COOP_CAT_DIALOGUE) == ARC_UI_OK);
        (void)arc_ui_open_personal_overlay(u, ARC_COOP_OWNER_P2,
                                           ARC_UI_OVERLAY_CHARACTER);
        EXPECT(arc_ui_close_story_ui(u, ARC_COOP_OWNER_P1) == ARC_UI_OK);
    }

    EXPECT(memcmp(&a, &b, sizeof a) == 0);
}

static void test_error_and_overflow_edges(void)
{
    arc_ui_cfg cfg = arc_ui_cfg_default();
    arc_ui_layout ui;
    EXPECT(arc_ui_init(NULL, &cfg, NULL, 0) == ARC_UI_EINVAL);
    EXPECT(arc_ui_init(&ui, NULL, NULL, 0) == ARC_UI_EINVAL);
    EXPECT(arc_ui_init(&ui, &cfg, NULL, 1) == ARC_UI_EINVAL);

    /* Capacity limit ARC_UI_MAX_ELEMS + 1 => ARC_UI_EFULL. */
    arc_ui_elem_def many[ARC_UI_MAX_ELEMS + 1];
    for (int i = 0; i < ARC_UI_MAX_ELEMS + 1; i++) {
        many[i] = NINE_ANCHOR_TABLE[0];
        many[i].id = i + 1;
    }
    EXPECT(arc_ui_init(&ui, &cfg, many, ARC_UI_MAX_ELEMS + 1) == ARC_UI_EFULL);
    EXPECT(arc_ui_init(&ui, &cfg, many, ARC_UI_MAX_ELEMS) == ARC_UI_OK);

    /* Duplicate ID within overlapping preset rejected without mutating ui. */
    const arc_ui_elem_def dup_defs[2] = {
        { 7, ARC_UI_ANCHOR_TOP_LEFT, 0, 0, 20, 20, 0, ARC_UI_PRESET_BOTH, ARC_UI_ROLE_HUD },
        { 7, ARC_UI_ANCHOR_CENTER,   0, 0, 20, 20, 0, ARC_UI_PRESET_FULL, ARC_UI_ROLE_HUD }
    };
    EXPECT(arc_ui_set_elements(&ui, dup_defs, 2) == ARC_UI_EINVAL);
    EXPECT(ui.def_count == (size_t)ARC_UI_MAX_ELEMS);

    /* Table replacement bumps dirty and recompute_count. */
    EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
    EXPECT(ui.recompute_count == 1u);
    EXPECT(arc_ui_set_elements(&ui, NINE_ANCHOR_TABLE, 9) == ARC_UI_OK);
    EXPECT(ui.dirty == 1);
    EXPECT(arc_ui_layout_frame(&ui) == ARC_UI_OK);
    EXPECT(ui.recompute_count == 2u);

    /* Extreme INT_MIN / INT_MAX cursor coords under UBSan. */
    int ix = 0, iy = 0;
    EXPECT(arc_ui_device_to_internal(960, 600, 1920, 1200,
                                     INT_MIN, INT_MAX, &ix, &iy) == 0);
    EXPECT(arc_ui_device_to_internal(960, 600, INT_MAX, INT_MAX,
                                     INT_MAX - 1, INT_MAX / 2, &ix, &iy) == 1);

    /* Font buffer capacity & overflow checks. */
    uint8_t art_bytes[4096];
    const uint32_t widths[1]  = { 8u };
    const uint32_t heights[1] = { 8u };
    size_t art_len = build_synth_font_art(
        art_bytes, sizeof art_bytes,
        ARC_ART_FLAG_STATIC | ARC_ART_FLAG_FONT, widths, heights, 1);
    arc_art font_art;
    EXPECT(arc_art_open(art_bytes, art_len, &font_art) == ARC_FMT_OK);

    int32_t map[ARC_UI_FONT_CODE_COUNT];
    arc_ui_font_map_clear(map);
    map['X'] = 0;
    arc_ui_font font;
    EXPECT(arc_ui_font_init(&font, &font_art, map, 0, 0) == ARC_UI_OK);

    const uint8_t two_x[] = { 'X', 'X' };
    arc_ui_glyph_pos one_slot[1];
    EXPECT(arc_ui_font_layout_line(&font, two_x, 2, 0, 0,
                                   one_slot, 1, NULL, NULL) == ARC_UI_EFULL);
    EXPECT(arc_ui_font_layout_line(&font, two_x, 2, INT_MAX - 4, 0,
                                   NULL, 0, NULL, NULL) == ARC_UI_ERANGE);

    uint32_t px_buf[16 * 16];
    arc_surface surf;
    arc_surface_init(&surf, px_buf, 16, 16);
    uint8_t tiny_scratch[16]; /* < 8 * 8 = 64 */
    EXPECT(arc_ui_font_draw_line(&font, &surf, two_x, 1, 0, 0,
                                 tiny_scratch, sizeof tiny_scratch, NULL) ==
           ARC_UI_EFULL);
}

int main(void)
{
    test_tui1_anchor_resolution();
    test_tui2_no_hardcoded_offsets();
    test_tui3_pillarbox_fit();
    test_tui4_inverse_fit_and_zorder();
    test_tui5_compact_toggle();
    test_tui6_menu_position();
    test_tui7_font_glyph_stub();
    test_tui8_coop_story_lockout_and_modality();
    test_tui9_compute_once();
    test_determinism();
    test_error_and_overflow_edges();

    if (!fails) {
        puts("ui_layout: OK");
    }
    return fails != 0;
}
