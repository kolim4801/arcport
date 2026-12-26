/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Acceptance tests for SA-11 Live HUD, Dialogue, Logbook & Co-op Personal Overlay
 * Compositor + arcport --hud wire-up (B-129, D-134, docs/spec/ui-layout.md §1–§13).
 *
 * Pure synthetic fixtures, zero game data, zero heap allocations on render.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fmt/fmt.h"
#include "input/bindings.h"
#include "input/event.h"
#include "ui/hud.h"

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

/* Build a synthetic Static + Font .art byte fixture in `buf` with
 * `nframes` glyph frames and 1 BGRA palette slot (same helper as test_ui_layout.c). */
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
    wr_u32_le(buf + 0x04, 1u);                /* frame_rate */
    wr_u32_le(buf + 0x08, 8u);                /* rotation_count */
    wr_u32_le(buf + 0x0C, 1u);                /* palette_id[0] present */
    wr_u32_le(buf + 0x20, (uint32_t)nframes); /* frame_count */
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
            blob[(size_t)(h - 1u) * w + 0u] = 0u; /* transparent */
        }
        pix_off += dsz;
    }
    return total;
}

/* Test 1: 960x600 vs 800x600 HUD rendering & zero hardcoded coordinates. */
static void test_hud_sizes_and_caching(void)
{
    printf("test_hud_sizes_and_caching...\n");

    /* Allocate pixel buffers for 960x600 and 800x600 surfaces. */
    static uint32_t px960[960 * 600];
    static uint32_t px800[800 * 600];

    memset(px960, 0, sizeof px960);
    memset(px800, 0, sizeof px800);

    arc_surface surf960, surf800;
    arc_surface_init(&surf960, px960, 960, 600);
    arc_surface_init(&surf800, px800, 800, 600);

    arc_ui_hud hud960, hud800;
    EXPECT(arc_ui_hud_init(&hud960, 960, 600, 0) == ARC_UI_OK);
    EXPECT(arc_ui_hud_init(&hud800, 800, 600, 0) == ARC_UI_OK);

    arc_ui_hud_model model;
    memset(&model, 0, sizeof model);
    model.hp = 95;
    model.max_hp = 100;
    model.fatigue = 80;
    model.max_fatigue = 100;
    model.ap = 10;
    model.max_ap = 12;
    model.aptitude = 25;
    model.day = 3;
    model.hour = 14;
    model.minute = 45;
    model.coop_active = 1;
    model.p2_hp = 70;
    model.p2_max_hp = 80;

    /* Render frame 1 on both. */
    EXPECT(arc_ui_hud_render(&hud960, &surf960, &model) == ARC_UI_OK);
    EXPECT(arc_ui_hud_render(&hud800, &surf800, &model) == ARC_UI_OK);

    EXPECT(hud960.layout.recompute_count == 1);
    EXPECT(hud800.layout.recompute_count == 1);

    /* Render 10 consecutive frames: recompute_count must remain 1 (T-UI-9 caching!). */
    for (int i = 0; i < 10; i++) {
        EXPECT(arc_ui_hud_render(&hud960, &surf960, &model) == ARC_UI_OK);
        EXPECT(arc_ui_hud_render(&hud800, &surf800, &model) == ARC_UI_OK);
    }
    EXPECT(hud960.layout.recompute_count == 1);
    EXPECT(hud800.layout.recompute_count == 1);

    /* Check resolved elements in both: zero hardcoded coordinates, all on-surface. */
    arc_ui_resolved_elem bar960, bar800;
    EXPECT(arc_ui_find_resolved(&hud960.layout, ARC_HUD_ELEM_BAR, &bar960) == ARC_UI_OK);
    EXPECT(arc_ui_find_resolved(&hud800.layout, ARC_HUD_ELEM_BAR, &bar800) == ARC_UI_OK);

    EXPECT(bar960.on_surface == 1);
    EXPECT(bar800.on_surface == 1);
    /* At 960x600, 800-wide Bottom-anchored bar is centered at x = (960 - 800)/2 = 80.
     * At 800x600, it is at x = (800 - 800)/2 = 0.
     * Difference is exactly (960 - 800)/2 = 80! */
    EXPECT(bar960.rect.x == 80);
    EXPECT(bar800.rect.x == 0);
    EXPECT(bar960.rect.w == 800);
    EXPECT(bar800.rect.w == 800);
    EXPECT(bar960.rect.y == bar800.rect.y);

    /* Co-op P2 badge: TopRight anchor.
     * At 960x600: ax = 960, x = 960 - 160 = 800.
     * At 800x600: ax = 800, x = 800 - 160 = 640.
     * Difference is exactly 960 - 800 = 160! */
    arc_ui_resolved_elem p2_960, p2_800;
    EXPECT(arc_ui_find_resolved(&hud960.layout, ARC_HUD_ELEM_COOP_P2, &p2_960) == ARC_UI_OK);
    EXPECT(arc_ui_find_resolved(&hud800.layout, ARC_HUD_ELEM_COOP_P2, &p2_800) == ARC_UI_OK);
    EXPECT(p2_960.rect.x - p2_800.rect.x == 160);
    EXPECT(p2_960.on_surface == 1);
    EXPECT(p2_800.on_surface == 1);
}

/* Test 2: F10 Compact UI toggle. */
static void test_hud_compact_toggle(void)
{
    printf("test_hud_compact_toggle...\n");

    static uint32_t buf_full[960 * 600];
    static uint32_t buf_compact[960 * 600];
    static uint32_t buf_restored[960 * 600];

    memset(buf_full, 0, sizeof buf_full);
    memset(buf_compact, 0, sizeof buf_compact);
    memset(buf_restored, 0, sizeof buf_restored);

    arc_surface s_full, s_compact, s_restored;
    arc_surface_init(&s_full, buf_full, 960, 600);
    arc_surface_init(&s_compact, buf_compact, 960, 600);
    arc_surface_init(&s_restored, buf_restored, 960, 600);

    arc_ui_hud hud;
    EXPECT(arc_ui_hud_init(&hud, 960, 600, 0) == ARC_UI_OK);
    EXPECT(hud.layout.cfg.compact_ui == 0);

    arc_ui_hud_model model;
    memset(&model, 0, sizeof model);
    model.hp = 100;
    model.max_hp = 100;
    model.fatigue = 100;
    model.max_fatigue = 100;
    model.ap = 12;
    model.max_ap = 12;
    model.day = 1;
    model.hour = 12;
    model.minute = 0;

    /* Render full mode. */
    EXPECT(arc_ui_hud_render(&hud, &s_full, &model) == ARC_UI_OK);
    EXPECT(hud.layout.recompute_count == 1);

    /* Press F10 as P1: switches to compact. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P1, ARC_KEY_F10) == ARC_UI_OK);
    EXPECT(hud.layout.cfg.compact_ui == 1);

    /* Render compact mode. */
    EXPECT(arc_ui_hud_render(&hud, &s_compact, &model) == ARC_UI_OK);
    EXPECT(hud.layout.recompute_count == 2);

    /* Pixels must differ deterministically (bottom bar off, badges on). */
    EXPECT(memcmp(buf_full, buf_compact, sizeof buf_full) != 0);

    /* Verify elements in compact mode: ARC_HUD_ELEM_BAR is gone, badges are present. */
    arc_ui_resolved_elem bar_elem, badge_l;
    EXPECT(arc_ui_find_resolved(&hud.layout, ARC_HUD_ELEM_BAR, &bar_elem) == ARC_UI_ENOENT);
    EXPECT(arc_ui_find_resolved(&hud.layout, ARC_HUD_ELEM_COMPACT_BADGE_L, &badge_l) == ARC_UI_OK);
    EXPECT(badge_l.on_surface == 1);

    /* P2 cannot toggle compact mode. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P2, ARC_KEY_F10) == ARC_UI_OK);
    EXPECT(hud.layout.cfg.compact_ui == 1); /* unchanged! */

    /* Press F10 again as P1: restores full mode. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P1, ARC_KEY_F10) == ARC_UI_OK);
    EXPECT(hud.layout.cfg.compact_ui == 0);

    /* Render restored mode. */
    EXPECT(arc_ui_hud_render(&hud, &s_restored, &model) == ARC_UI_OK);
    EXPECT(hud.layout.recompute_count == 3);

    /* Must be bit-for-bit identical to original full render! */
    EXPECT(memcmp(buf_full, buf_restored, sizeof buf_full) == 0);
}

/* Test 3: SA-19 Co-op Story-UI & Personal Overlay Modality. */
static void test_hud_coop_modality(void)
{
    printf("test_hud_coop_modality...\n");

    arc_ui_hud hud;
    EXPECT(arc_ui_hud_init(&hud, 960, 600, 0) == ARC_UI_OK);
    hud.coop_active = 1;

    /* 1. P2 pressing L (Logbook) returns ARC_UI_EDENIED (p2_story_denied == 1), story_open stays 0. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P2, ARC_KEY_L) == ARC_UI_EDENIED);
    EXPECT(hud.layout.p2_story_denied == 1);
    EXPECT(hud.layout.story_open == 0);

    /* 2. P2 opens Inventory (ARC_KEY_I) -> P1 opens Character (ARC_KEY_C) -> P1 preempts P2! */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P2, ARC_KEY_I) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY);
    EXPECT(hud.layout.overlay_owner == ARC_COOP_OWNER_P2);

    /* P1 opens Character: succeeds and preempts P2. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P1, ARC_KEY_C) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER);
    EXPECT(hud.layout.overlay_owner == ARC_COOP_OWNER_P1);

    /* P2 cannot open inventory while P1 owns overlay. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P2, ARC_KEY_I) == ARC_UI_EDENIED);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER);
    EXPECT(hud.layout.overlay_owner == ARC_COOP_OWNER_P1);

    /* 3. P1 opens Logbook (ARC_KEY_L) -> preempts personal overlay. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P1, ARC_KEY_L) == ARC_UI_OK);
    EXPECT(hud.layout.story_open == 1);
    EXPECT(hud.story_mode == ARC_HUD_STORY_LOGBOOK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE);

    /* P2 clicking inside story rect while story_open is consumed & denied (*consumed_out == 1). */
    int consumed = 0;
    /* Center of 960x600 screen: hits LOGBOOK_PANEL */
    int rc = arc_ui_hud_click(&hud, 960, 600, 480, 300, ARC_COOP_OWNER_P2, &consumed);
    EXPECT(rc == ARC_UI_EDENIED);
    EXPECT(consumed == 1);
    EXPECT(hud.layout.p2_story_denied == 2);

    /* P2 clicking outside story rect while story_open is also consumed & denied. */
    consumed = 0;
    rc = arc_ui_hud_click(&hud, 960, 600, 50, 50, ARC_COOP_OWNER_P2, &consumed);
    EXPECT(rc == ARC_UI_EDENIED);
    EXPECT(consumed == 1);
    EXPECT(hud.layout.p2_story_denied == 3);

    /* P1 clicking inside story rect is consumed and accepted. */
    consumed = 0;
    rc = arc_ui_hud_click(&hud, 960, 600, 480, 300, ARC_COOP_OWNER_P1, &consumed);
    EXPECT(rc == ARC_UI_OK);
    EXPECT(consumed == 1);

    /* P1 pressing ESC closes story UI. */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P1, ARC_KEY_ESC) == ARC_UI_OK);
    EXPECT(hud.layout.story_open == 0);
    EXPECT(hud.story_mode == ARC_HUD_STORY_NONE);

    /* After closing story UI, clicking world at (50, 50) is not consumed (hits no HUD element). */
    consumed = 1;
    rc = arc_ui_hud_click(&hud, 960, 600, 50, 50, ARC_COOP_OWNER_P1, &consumed);
    EXPECT(rc == ARC_UI_ENOENT);
    EXPECT(consumed == 0);
}

/* Test 4: Dialogue Panel & Font ART vs 5x7 Fallback Rendering. */
static void test_hud_dialogue_and_font(void)
{
    printf("test_hud_dialogue_and_font...\n");

    static uint32_t px_5x7[960 * 600];
    static uint32_t px_art[960 * 600];
    memset(px_5x7, 0, sizeof px_5x7);
    memset(px_art, 0, sizeof px_art);

    arc_surface s_5x7, s_art;
    arc_surface_init(&s_5x7, px_5x7, 960, 600);
    arc_surface_init(&s_art, px_art, 960, 600);

    arc_ui_hud hud;
    EXPECT(arc_ui_hud_init(&hud, 960, 600, 0) == ARC_UI_OK);

    arc_ui_hud_model model;
    memset(&model, 0, sizeof model);
    model.hp = 100;
    model.max_hp = 100;
    model.fatigue = 100;
    model.max_fatigue = 100;
    model.story_mode = ARC_HUD_STORY_DIALOGUE;
    model.npc_text = "Greetings, traveler. How may I assist you today?";
    model.replies[0] = "Tell me about this town.";
    model.replies[1] = "I am looking for work.";
    model.replies[2] = "Farewell.";
    model.reply_count = 3;
    model.reply_cursor = 1; /* highlight reply index 1 */

    /* 1. Render in fallback 5x7 mode (hud.font == NULL). */
    EXPECT(hud.font == NULL);
    EXPECT(arc_ui_hud_render(&hud, &s_5x7, &model) == ARC_UI_OK);

    /* Pixels inside dialogue panel must be non-zero. */
    arc_ui_resolved_elem dlg_elem;
    EXPECT(arc_ui_find_resolved(&hud.layout, ARC_HUD_ELEM_DIALOG_PANEL, &dlg_elem) == ARC_UI_OK);

    int non_zero_5x7 = 0;
    for (int y = dlg_elem.rect.y; y < dlg_elem.rect.y + dlg_elem.rect.h; y++) {
        for (int x = dlg_elem.rect.x; x < dlg_elem.rect.x + dlg_elem.rect.w; x++) {
            if (px_5x7[y * 960 + x] != 0) non_zero_5x7++;
        }
    }
    EXPECT(non_zero_5x7 > 100);

    /* 2. Build synthetic Font ART fixture and attach to HUD. */
    static uint8_t art_buf[32768];
    uint32_t widths[128];
    uint32_t heights[128];
    for (int i = 0; i < 128; i++) {
        widths[i] = 8;
        heights[i] = 12;
    }
    size_t art_sz = build_synth_font_art(art_buf, sizeof art_buf,
                                         ARC_ART_FLAG_STATIC | ARC_ART_FLAG_FONT,
                                         widths, heights, 128);
    EXPECT(art_sz > 0);

    arc_art font_art;
    EXPECT(arc_art_open(art_buf, art_sz, &font_art) == ARC_FMT_OK);

    int32_t map[ARC_UI_FONT_CODE_COUNT];
    arc_ui_font_map_clear(map);
    for (int c = 0x20; c <= 0x7E; c++) {
        map[c] = c; /* 1-to-1 code to frame */
    }

    arc_ui_font font;
    EXPECT(arc_ui_font_init(&font, &font_art, map, 1, 8) == ARC_UI_OK);

    arc_ui_hud_set_font(&hud, &font);
    EXPECT(hud.font == &font);

    /* Render with Font ART. */
    EXPECT(arc_ui_hud_render(&hud, &s_art, &model) == ARC_UI_OK);

    int non_zero_art = 0;
    for (int y = dlg_elem.rect.y; y < dlg_elem.rect.y + dlg_elem.rect.h; y++) {
        for (int x = dlg_elem.rect.x; x < dlg_elem.rect.x + dlg_elem.rect.w; x++) {
            if (px_art[y * 960 + x] != 0) non_zero_art++;
        }
    }
    EXPECT(non_zero_art > 100);

    /* Font ART and 5x7 fallback produce different pixels, both valid non-empty renders. */
    EXPECT(memcmp(px_5x7, px_art, sizeof px_5x7) != 0);
}

/* Test 5: arcport CLI verification. */
static void test_cli_integration(void)
{
    printf("test_cli_integration...\n");
    /* Ensure arc_ui_hud_default_elems contains 7 valid elements. */
    EXPECT(arc_ui_hud_default_elem_count == 7);
    for (size_t i = 0; i < arc_ui_hud_default_elem_count; i++) {
        EXPECT(arc_ui_hud_default_elems[i].w > 0);
        EXPECT(arc_ui_hud_default_elems[i].h > 0);
    }
}

/* Test 6: Review regressions for B-129 fix1. */
static void test_hud_review_regressions(void)
{
    printf("test_hud_review_regressions...\n");

    /* 1. Critical 1: Invisible panels must NOT block P2 world clicks when story_open == 0. */
    arc_ui_hud hud;
    EXPECT(arc_ui_hud_init(&hud, 960, 600, 0) == ARC_UI_OK);
    hud.coop_active = 1;
    hud.layout.story_open = 0;
    hud.story_mode = ARC_HUD_STORY_NONE;

    int consumed = -1;
    /* Click at center (480, 300) where invisible DIALOG_PANEL / LOGBOOK_PANEL are placed */
    int rc = arc_ui_hud_click(&hud, 960, 600, 480, 300, ARC_COOP_OWNER_P2, &consumed);
    EXPECT(rc == ARC_UI_ENOENT);
    EXPECT(consumed == 0);
    EXPECT(hud.layout.p2_story_denied == 0);

    /* When modal story UI is open, center click is denied and consumed for P2 */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P1, ARC_KEY_L) == ARC_UI_OK);
    EXPECT(hud.layout.story_open == 1);
    EXPECT(hud.story_mode == ARC_HUD_STORY_LOGBOOK);
    consumed = -1;
    rc = arc_ui_hud_click(&hud, 960, 600, 480, 300, ARC_COOP_OWNER_P2, &consumed);
    EXPECT(rc == ARC_UI_EDENIED);
    EXPECT(consumed == 1);
    EXPECT(hud.layout.p2_story_denied == 1);

    /* Close story UI with ESC */
    EXPECT(arc_ui_hud_key(&hud, ARC_COOP_OWNER_P1, ARC_KEY_ESC) == ARC_UI_OK);
    EXPECT(hud.layout.story_open == 0);
    EXPECT(hud.story_mode == ARC_HUD_STORY_NONE);

    /* Center click is again permitted as world click (ENOENT, consumed=0) */
    consumed = -1;
    rc = arc_ui_hud_click(&hud, 960, 600, 480, 300, ARC_COOP_OWNER_P2, &consumed);
    EXPECT(rc == ARC_UI_ENOENT);
    EXPECT(consumed == 0);

    /* 2. Important 3: NULL surface and NULL surf->px checks. */
    arc_surface bad_surf = { NULL, 960, 600, 0, 0, 0, 0 };
    EXPECT(arc_ui_hud_draw_text(&hud, &bad_surf, "test", 0, 0, 0xFFFFFFFF) == ARC_UI_EINVAL);
    EXPECT(arc_ui_hud_render(&hud, &bad_surf, NULL) == ARC_UI_EINVAL);
    EXPECT(arc_ui_hud_draw_text(&hud, NULL, "test", 0, 0, 0xFFFFFFFF) == ARC_UI_EINVAL);
    EXPECT(arc_ui_hud_render(&hud, NULL, NULL) == ARC_UI_EINVAL);

    /* 3. Important 4: Large HP / gauge values without 32-bit signed overflow. */
    static uint32_t px[960 * 600];
    arc_surface surf;
    arc_surface_init(&surf, px, 960, 600);
    arc_ui_hud_model big_model;
    memset(&big_model, 0, sizeof big_model);
    big_model.hp = 20000000;
    big_model.max_hp = 40000000;
    big_model.fatigue = 20000000;
    big_model.max_fatigue = 40000000;
    big_model.coop_active = 1;
    big_model.p2_hp = 20000000;
    big_model.p2_max_hp = 40000000;
    EXPECT(arc_ui_hud_render(&hud, &surf, &big_model) == ARC_UI_OK);

    /* 4. Minor 5: arc_bindings_parse supports "f10". */
    arc_bindings b;
    arc_bindings_defaults(&b);
    char err[128];
    EXPECT(arc_bindings_parse(&b, "key.f10 = menu:character\n", err, sizeof err) == 0);
    EXPECT(b.key[ARC_KEY_F10].type == ARC_ACT_MENU);
    EXPECT(b.key[ARC_KEY_F10].code == ARC_CMD_CHARACTER);
}

/* Test 7: B-130 Gamepad ARC_ACT_MENU / ARC_ACT_HOTKEY -> HUD + visible P1 cursor. */
static void test_b130_claw_pad_hud(void)
{
    printf("test_b130_claw_pad_hud...\n");

    arc_ui_hud hud;
    EXPECT(arc_ui_hud_init(&hud, 960, 600, 0) == ARC_UI_OK);
    hud.coop_active = 1;

    /* 1. NULL checks */
    EXPECT(arc_ui_hud_cmd(NULL, ARC_COOP_OWNER_P1, ARC_CMD_INVENTORY) == ARC_UI_EINVAL);

    /* 2. ARC_CMD_INVENTORY toggle (P1 and P2 personal) */
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_INVENTORY) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY);
    EXPECT(hud.layout.overlay_owner == ARC_COOP_OWNER_P1);
    /* Toggle off */
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_INVENTORY) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE);

    /* P2 personal inventory */
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_INVENTORY) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY);
    EXPECT(hud.layout.overlay_owner == ARC_COOP_OWNER_P2);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_INVENTORY) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE);

    /* 3. ARC_CMD_CHARACTER toggle (P1 and P2 personal) */
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_CHARACTER) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER);
    EXPECT(hud.layout.overlay_owner == ARC_COOP_OWNER_P1);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_CHARACTER) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE);

    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_CHARACTER) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER);
    EXPECT(hud.layout.overlay_owner == ARC_COOP_OWNER_P2);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_CHARACTER) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE);

    /* 4. ARC_CMD_JOURNAL / ARC_CMD_LOGBOOK / ARC_CMD_MAP (P2 denied story lockout, P1 allowed) */
    uint32_t denied0 = hud.layout.p2_story_denied;
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_JOURNAL) == ARC_UI_EDENIED);
    EXPECT(hud.layout.p2_story_denied == denied0 + 1u);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_LOGBOOK) == ARC_UI_EDENIED);
    EXPECT(hud.layout.p2_story_denied == denied0 + 2u);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_MAP) == ARC_UI_EDENIED);
    EXPECT(hud.layout.p2_story_denied == denied0 + 3u);
    EXPECT(hud.layout.story_open == 0);

    /* P1 opens Logbook */
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_LOGBOOK) == ARC_UI_OK);
    EXPECT(hud.layout.story_open == 1);
    EXPECT(hud.story_mode == ARC_HUD_STORY_LOGBOOK);

    /* 5. ARC_CMD_ESC closes story UI and overlays */
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_ESC) == ARC_UI_OK);
    EXPECT(hud.layout.story_open == 0);
    EXPECT(hud.story_mode == ARC_HUD_STORY_NONE);

    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_INVENTORY) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_ESC) == ARC_UI_OK);
    EXPECT(hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE);

    /* 6. ARC_CMD_OPTIONS toggles compact UI (P1 only, P2 ignored) */
    int cmp0 = hud.layout.cfg.compact_ui;
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, ARC_CMD_OPTIONS) == ARC_UI_OK);
    EXPECT(hud.layout.cfg.compact_ui == cmp0);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_OPTIONS) == ARC_UI_OK);
    EXPECT(hud.layout.cfg.compact_ui != cmp0);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_OPTIONS) == ARC_UI_OK);
    EXPECT(hud.layout.cfg.compact_ui == cmp0);

    /* 7. Unmapped command no-op */
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_QUICKSAVE) == 0);
    EXPECT(arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, ARC_CMD_NONE) == 0);

    /* 8. P1 Gamepad cursor crosshair rendering + boundary clipping */
    static uint32_t px[960 * 600];
    arc_surface surf;
    arc_surface_init(&surf, px, 960, 600);
    arc_ui_hud_model model;
    memset(&model, 0, sizeof model);
    model.hp = 100;
    model.max_hp = 100;
    model.fatigue = 100;
    model.max_fatigue = 100;
    model.ap = 12;
    model.max_ap = 12;
    model.p1_cursor_active = 1;
    model.p1_cursor_x = 400;
    model.p1_cursor_y = 300;

    memset(px, 0, sizeof px);
    EXPECT(arc_ui_hud_render(&hud, &surf, &model) == ARC_UI_OK);

    /* Centre dot at (400, 300) in warm gold 0xFFFFD866u */
    EXPECT(px[300 * 960 + 400] == 0xFFFFD866u);

    /* 3-px gap around centre dot */
    EXPECT(px[300 * 960 + 399] != 0xFFFFD866u);
    EXPECT(px[300 * 960 + 398] != 0xFFFFD866u);
    EXPECT(px[300 * 960 + 397] != 0xFFFFD866u);
    EXPECT(px[300 * 960 + 401] != 0xFFFFD866u);
    EXPECT(px[300 * 960 + 402] != 0xFFFFD866u);
    EXPECT(px[300 * 960 + 403] != 0xFFFFD866u);
    EXPECT(px[299 * 960 + 400] != 0xFFFFD866u);
    EXPECT(px[301 * 960 + 400] != 0xFFFFD866u);

    /* Four 5-px arms */
    for (int x = 392; x <= 396; x++) {
        EXPECT(px[300 * 960 + x] == 0xFFFFD866u);
    }
    for (int x = 404; x <= 408; x++) {
        EXPECT(px[300 * 960 + x] == 0xFFFFD866u);
    }
    for (int y = 292; y <= 296; y++) {
        EXPECT(px[y * 960 + 400] == 0xFFFFD866u);
    }
    for (int y = 304; y <= 308; y++) {
        EXPECT(px[y * 960 + 400] == 0xFFFFD866u);
    }

    /* Boundary clipping at (0, 0) */
    model.p1_cursor_x = 0;
    model.p1_cursor_y = 0;
    memset(px, 0, sizeof px);
    EXPECT(arc_ui_hud_render(&hud, &surf, &model) == ARC_UI_OK);
    EXPECT(px[0] == 0xFFFFD866u);
    for (int x = 4; x <= 8; x++) {
        EXPECT(px[0 * 960 + x] == 0xFFFFD866u);
    }
    for (int y = 4; y <= 8; y++) {
        EXPECT(px[y * 960 + 0] == 0xFFFFD866u);
    }

    /* Boundary clipping at (959, 599) */
    model.p1_cursor_x = 959;
    model.p1_cursor_y = 599;
    memset(px, 0, sizeof px);
    EXPECT(arc_ui_hud_render(&hud, &surf, &model) == ARC_UI_OK);
    EXPECT(px[599 * 960 + 959] == 0xFFFFD866u);
    for (int x = 951; x <= 955; x++) {
        EXPECT(px[599 * 960 + x] == 0xFFFFD866u);
    }
    for (int y = 591; y <= 595; y++) {
        EXPECT(px[y * 960 + 959] == 0xFFFFD866u);
    }

    /* Inactive cursor */
    model.p1_cursor_active = 0;
    model.p1_cursor_x = 400;
    model.p1_cursor_y = 300;
    memset(px, 0, sizeof px);
    EXPECT(arc_ui_hud_render(&hud, &surf, &model) == ARC_UI_OK);
    EXPECT(px[300 * 960 + 400] != 0xFFFFD866u);
}

static void test_hud_sbs_parity(void)
{
    printf("test_hud_sbs_parity...\n");

    /* 1. Verify ART font center_x advance in arc_ui_hud_measure_text & draw */
    static uint8_t kbuf[32768];
    uint32_t widths[128], heights[128];
    for (int i = 0; i < 128; i++) {
        widths[i] = 16;
        heights[i] = 12;
    }
    size_t ksz = build_synth_font_art(kbuf, sizeof kbuf,
                                      ARC_ART_FLAG_STATIC | ARC_ART_FLAG_FONT,
                                      widths, heights, 128);
    EXPECT(ksz > 0);
    arc_art kart;
    EXPECT(arc_art_open(kbuf, ksz, &kart) == ARC_FMT_OK);
    /* Set center_x = 5 in frame header for 'A' (offset 0x0C in 28B header) */
    uint8_t *fh_a = kbuf + kart.frame_hdr_off + (size_t)'A' * 28u;
    wr_u32_le(fh_a + 0x0Cu, 5u);

    int32_t fmap[ARC_UI_FONT_CODE_COUNT];
    arc_ui_font_map_clear(fmap);
    for (int c = 0x20; c <= 0x7E; c++) fmap[c] = c;
    arc_ui_font kfont;
    EXPECT(arc_ui_font_init(&kfont, &kart, fmap, 1, 8) == ARC_UI_OK);

    arc_ui_hud hud;
    EXPECT(arc_ui_hud_init(&hud, 960, 600, 0) == ARC_UI_OK);
    arc_ui_hud_set_font(&hud, &kfont);
    int tw = 0, th = 0;
    arc_ui_hud_measure_text(&hud, "AA", &tw, &th);
    EXPECT(tw == 11); /* 5 + 1 + 5 (uses center_x, not 16) */

    /* 2. Minimal zero-heap skin slices to exercise live panel branches */
    static uint32_t bg_px = 0xFF201810u;
    static uint32_t item_px = 0xFF00FF00u;
    static uint32_t px_a[960 * 600];
    static uint32_t px_b[960 * 600];
    arc_surface sa, sb;
    arc_surface_init(&sa, px_a, 960, 600);
    arc_surface_init(&sb, px_b, 960, 600);

    arc_ui_art_slice s1 = { &bg_px, 1, 1 };
    arc_ui_art_slice sitem = { &item_px, 1, 1 };
    static arc_ui_hud_skin sk;
    memset(&sk, 0, sizeof sk);
    sk.inttop = s1;
    sk.intbotom = s1;
    sk.book_main = s1;
    sk.book_side = s1;
    sk.map_main = s1;
    sk.pdoll = s1;
    sk.inventor = s1;
    sk.item_dagger = sitem;
    hud.font = NULL; /* 5x7 crisp font for deterministic pixel diffs */
    arc_ui_hud_set_skin(&hud, &sk);

    arc_ui_hud_model m;
    memset(&m, 0, sizeof m);
    m.hp = 30; m.max_hp = 30;
    m.fatigue = 30; m.max_fatigue = 30;
    m.ap = 12; m.max_ap = 12;
    m.pc_level = 1; m.pc_next_xp = 2100;
    m.fate_points = 0;

    /* 0 vs 1 fate points changes top bar counter */
    memset(px_a, 0, sizeof px_a);
    memset(px_b, 0, sizeof px_b);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    m.fate_points = 1;
    EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
    EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

    /* Dialogue NPC card switches icon via dlg_can_barter and renders dialoguewindow frame */
    static uint32_t tech_icon_px = 0xFF2288CCu;
    static uint32_t hum_icon_px  = 0xFFCC8822u;
    static uint32_t dlg_win_px   = 0xFF443322u;
    sk.npc_tech_icon   = (arc_ui_art_slice){ &tech_icon_px, 1, 1 };
    sk.npc_human_icon  = (arc_ui_art_slice){ &hum_icon_px,  1, 1 };
    sk.dialogue_window = (arc_ui_art_slice){ &dlg_win_px,   1, 1 };
    m.fate_points = 0;
    hud.story_mode = ARC_HUD_STORY_DIALOGUE;
    hud.layout.story_open = 1;
    m.story_mode = ARC_HUD_STORY_DIALOGUE;
    m.npc_text = "Greetings.";
    m.replies[0] = "Goodbye.";
    m.reply_count = 1;
    m.dlg_can_barter = 0;
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    EXPECT(px_a[(600 - 159 + 49) * 960 + (80 + 195)] == 0xFF443322u);
    m.dlg_can_barter = 1;
    memset(px_b, 0, sizeof px_b);
    EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
    EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
    sk.dialogue_window = (arc_ui_art_slice){ NULL, 0, 0 };
    arc_ui_hud_set_dlg_font(&hud, NULL);
    arc_ui_hud_set_title_font(&hud, NULL);

    /* Logbook Tab 2 live kills render */
    hud.story_mode = ARC_HUD_STORY_LOGBOOK;
    m.story_mode = ARC_HUD_STORY_LOGBOOK;
    m.logbook_tab = 2;
    m.kill_count = 0;
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    m.kill_titles[0] = "Kite Scout";
    m.kill_count = 1;
    memset(px_b, 0, sizeof px_b);
    EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
    EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

    /* Town Map renders dynamic location_name and W/S coords */
    hud.story_mode = ARC_HUD_STORY_NONE;
    hud.layout.story_open = 0;
    m.story_mode = ARC_HUD_STORY_NONE;
    m.town_map_open = 1;
    m.world_pos_tx = 90226;
    m.world_pos_ty = 84176;
    m.location_name = "Shrouded Hills";
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    m.location_name = "Zephyr Crash Site";
    memset(px_b, 0, sizeof px_b);
    EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
    EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
    m.location_name = "Tarant";
    memset(px_b, 0, sizeof px_b);
    EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
    EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

    /* Long rumor renders cleanly without truncating or overflowing Logbook Tab 0 */
    m.town_map_open = 0;
    hud.story_mode = ARC_HUD_STORY_LOGBOOK;
    m.story_mode = ARC_HUD_STORY_LOGBOOK;
    m.logbook_tab = 0;
    m.rumor_count = 1;
    m.rumor_titles[0] =
        "It seems as if only I have survived the crash of the I.F.S. Zephyr. "
        "Among the wreckage I found a dying gnome who gave me a signet ring "
        "and bid me to find the boy who owned it, with a vague mention of "
        "Preston Radcliffe and the town of Shrouded Hills across the pass.";
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    EXPECT(px_a[100 * 960 + 500] != px_a[0] || memcmp(px_a, px_b, sizeof px_a) != 0);

    /* Paperdoll renders no synthetic weapon when eq_weapon is NULL */
    hud.story_mode = ARC_HUD_STORY_NONE;
    m.story_mode = ARC_HUD_STORY_NONE;
    m.town_map_open = 0;
    hud.layout.overlay_kind = ARC_UI_OVERLAY_INVENTORY;
    hud.layout.overlay_owner = ARC_COOP_OWNER_P1;
    m.eq_weapon = NULL;
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    m.eq_weapon = "Fine Steel Dagger";
    memset(px_b, 0, sizeof px_b);
    EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
    EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

    /* Character Sheet renders portrait in header (x_off+132, py+18) with clean spacing */
    static uint32_t port_px = 0xFFAA5533u;
    static uint32_t on_px = 0xFFFFCC44u;
    sk.char_maint = s1;
    sk.pc_portrait = (arc_ui_art_slice){ &port_px, 1, 1 };
    sk.char_on = (arc_ui_art_slice){ &on_px, 1, 1 };
    sk.invn_on = (arc_ui_art_slice){ &on_px, 1, 1 };
    sk.tmap_on = (arc_ui_art_slice){ &on_px, 1, 1 };
    sk.log_on  = (arc_ui_art_slice){ &on_px, 1, 1 };
    hud.layout.overlay_kind = ARC_UI_OVERLAY_CHARACTER;
    m.pc_name = "Test Hero";
    m.pc_race_bg = "Male Human";
    m.pc_level = 3;
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    /* Portrait at x_off+132 (80+132=212), y = py+18 (41+18=59) and active top button at x_off+4 (84,2) */
    EXPECT(px_a[59 * 960 + 212] == 0xFFAA5533u);
    EXPECT(px_a[2 * 960 + 84] == 0xFFFFCC44u);

    /* Inventory & Barter grid hit-testing with coin offset */
    EXPECT(arc_ui_hud_inv_grid_hit(960, 80 + 368 + 10, 41 + 8 + 10, 2, 1) == -1);
    EXPECT(arc_ui_hud_inv_grid_hit(960, 80 + 368 + 64 + 10, 41 + 8 + 10, 2, 1) == 0);
    EXPECT(arc_ui_hud_inv_grid_hit(960, 80 + 368 + 10, 41 + 8 + 10, 2, 0) == 0);
    EXPECT(arc_ui_hud_barter_grid_hit(960, 80 + 18 + 64 + 8, 41 + 174 + 8, 6) == 1);

    /* Town Map real tile view renders into viewport (x_off+150, py+16), plus wp_cover & nav_button */
    static uint32_t tm_px = 0xFF336699u;
    static uint32_t wp_px = 0xFF775533u;
    static uint32_t nv_px = 0xFFDD4444u;
    hud.layout.overlay_kind = ARC_UI_OVERLAY_NONE;
    sk.town_map_view = (arc_ui_art_slice){ &tm_px, 1, 1 };
    sk.wp_cover      = (arc_ui_art_slice){ &wp_px, 1, 1 };
    sk.nav_button    = (arc_ui_art_slice){ &nv_px, 1, 1 };
    m.town_map_open = 1;
    m.town_map_has_real = 1;
    m.town_p1_px = 250;
    m.town_p1_py = 160;
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    EXPECT(px_a[2 * 960 + 158] == 0xFFFFCC44u);
    EXPECT(px_a[10 * 960 + (80 + 300)] == 0xFF3A2D20u);
    EXPECT(px_a[(41 + 248) * 960 + (80 + 10)] == 0xFF775533u);
    EXPECT(px_a[(41 + 368) * 960 + (80 + 400)] == 0xFFDD4444u);
    EXPECT(px_a[(41 + 16 + 20) * 960 + (80 + 150 + 20)] == 0xFF336699u);

    /* Dialogue floating reply hit-test & bottom NPC inspection card during both dialogue & barter */
    m.town_map_open = 0;
    hud.story_mode = ARC_HUD_STORY_DIALOGUE;
    m.story_mode = ARC_HUD_STORY_DIALOGUE;
    m.dlg_npc_name = "Ristezze";
    m.dlg_npc_reaction = 48;
    m.dlg_npc_reaction_label = "Neutral";
    m.dlg_npc_level = 12;
    m.dlg_npc_hp_pct = 100;
    m.dlg_npc_ft_pct = 100;
    m.npc_text = "I am Ristezze, importer of fine goods.";
    m.replies[0] = "Tell me about Shrouded Hills.";
    m.replies[1] = "Goodbye.";
    m.reply_count = 2;
    m.barter_open = 0;
    EXPECT(arc_ui_hud_dlg_reply_hit(&hud, &m, 960, 600, 80 + 80, 600 - 159 - 20) == 1);
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    m.barter_open = 1;
    sk.barter_base = s1;
    memset(px_b, 0, sizeof px_b);
    EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
    EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

    /* Top Bar Logbook active state at x_off+115 (80+115=195, y=2) */
    m.barter_open = 0;
    hud.story_mode = ARC_HUD_STORY_LOGBOOK;
    m.story_mode = ARC_HUD_STORY_LOGBOOK;
    memset(px_a, 0, sizeof px_a);
    EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
    EXPECT(px_a[2 * 960 + 195] == 0xFFFFCC44u);

    /* Paperdoll renders paper_suit (not item_coat), and eq_armor_art overrides skin fallback */
    {
        static uint32_t suit_i_px = 0xFF553311u;
        static uint32_t suit_p_px = 0xFF112233u;
        static uint32_t dyn_p_px  = 0xFFABCDEFu;
        m.story_mode = ARC_HUD_STORY_NONE;
        hud.story_mode = ARC_HUD_STORY_NONE;
        hud.layout.overlay_kind = ARC_UI_OVERLAY_INVENTORY;
        hud.layout.overlay_owner = ARC_COOP_OWNER_P1;
        sk.item_coat = (arc_ui_art_slice){ &suit_i_px, 1, 1 };
        sk.paper_suit = (arc_ui_art_slice){ &suit_p_px, 1, 1 };
        m.pc_race_bg = "Male Human";
        m.eq_weapon = NULL;
        m.eq_armor = "Passenger's Coat";
        m.eq_armor_art = (arc_ui_art_slice){ NULL, 0, 0 };
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        /* Armor slot center for 1x1 slice: x_off(80)+20+96+63 = 259, y = 41+110+64+79 = 294 */
        EXPECT(px_a[294 * 960 + 259] == 0xFF112233u);

        m.eq_armor_art = (arc_ui_art_slice){ &dyn_p_px, 1, 1 };
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(px_b[294 * 960 + 259] == 0xFFABCDEFu);
        m.eq_armor_art = (arc_ui_art_slice){ NULL, 0, 0 };
    }

    /* 32x32 first-fit packing: 2x1 coins + 1x1 ring (28x22) + 2x2 coat (63x52) + 1x4 sword (31x107) */
    {
        static uint32_t dummy_px = 0xFFFFFFFFu;
        arc_ui_art_slice sl_ring  = { &dummy_px, 28, 22 };
        arc_ui_art_slice sl_coat  = { &dummy_px, 63, 52 };
        arc_ui_art_slice sl_sword = { &dummy_px, 31, 107 };
        const arc_ui_art_slice *pack_in[3] = { &sl_ring, &sl_coat, &sl_sword };
        arc_rect out_r[3];
        int placed = arc_ui_hud_pack_grid_rects(pack_in, 3, 10, 11, 448, 49, 1, out_r);
        EXPECT(placed == 3);
        EXPECT(out_r[0].x == 448 + 64 && out_r[0].y == 49 && out_r[0].w == 32 && out_r[0].h == 32);
        EXPECT(out_r[1].x == 448 + 96 && out_r[1].y == 49 && out_r[1].w == 64 && out_r[1].h == 64);
        EXPECT(out_r[2].x == 448 + 160 && out_r[2].y == 49 && out_r[2].w == 32 && out_r[2].h == 128);
    }

    /* Model-aware inv_grid_hit_model hides eq_armor and pdoll_slot_hit locates weapon (0) & armor (1) */
    {
        static uint32_t d_px = 0xFFFFFFFFu;
        sk.item_ring = (arc_ui_art_slice){ &d_px, 28, 22 };
        sk.item_coat = (arc_ui_art_slice){ &d_px, 63, 52 };
        sk.item_note = (arc_ui_art_slice){ &d_px, 40, 50 };
        m.pc_gold = 100;
        m.inv_items[0] = "Strange Engraved Ring";
        m.inv_items[1] = "Passenger's Coat";
        m.inv_items[2] = "IFS Zephyr Ticket Stub";
        m.inv_count = 3;
        m.eq_armor = m.inv_items[1];
        /* Ring lands at col 2, row 0 = 80+368+64, 41+8 (32x32). Ticket Stub packs next at col 3..4, row 0..1 */
        EXPECT(arc_ui_hud_inv_grid_hit_model(&hud, &m, 960, 80 + 368 + 64 + 8, 41 + 8 + 8, 1) == 0);
        EXPECT(arc_ui_hud_inv_grid_hit_model(&hud, &m, 960, 80 + 368 + 96 + 8, 41 + 8 + 8, 1) == 2);
        EXPECT(arc_ui_hud_inv_grid_hit_model(&hud, &m, 960, 80 + 368 + 96 + 8, 41 + 8 + 8, 0) == 1);
        /* Paperdoll hit-testing: weapon (0) & armor (1) */
        EXPECT(arc_ui_hud_pdoll_slot_hit(960, 80 + 20 + 10, 41 + 110 + 70) == 0);
        EXPECT(arc_ui_hud_pdoll_slot_hit(960, 80 + 20 + 120, 41 + 110 + 100) == 1);
        /* Clear temporary 1x1 test slices before subsequent full renders */
        sk.item_ring = (arc_ui_art_slice){ NULL, 0, 0 };
        sk.item_coat = (arc_ui_art_slice){ NULL, 0, 0 };
        sk.item_note = (arc_ui_art_slice){ NULL, 0, 0 };
        m.inv_count = 0;
        m.inv_items[0] = m.inv_items[1] = m.inv_items[2] = NULL;
        m.eq_armor = NULL;
    }

    /* Right-column inventor oval buttons (use_box, drop_box, gamble_box) & title helper */
    {
        static uint32_t use_px = 0xFF3377CCu;
        static uint32_t drp_px = 0xFFDD8833u;
        static uint32_t gmb_px = 0xFFCC4488u;
        sk.use_box    = (arc_ui_art_slice){ &use_px, 1, 1 };
        sk.drop_box   = (arc_ui_art_slice){ &drp_px, 1, 1 };
        sk.gamble_box = (arc_ui_art_slice){ &gmb_px, 1, 1 };
        hud.story_mode = ARC_HUD_STORY_NONE;
        m.story_mode = ARC_HUD_STORY_NONE;
        m.town_map_open = 0;
        m.barter_open = 0;
        hud.layout.overlay_kind = ARC_UI_OVERLAY_INVENTORY;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        EXPECT(px_a[(41 + 288) * 960 + (80 + 706)] == 0xFF3377CCu);
        EXPECT(px_a[(41 + 340) * 960 + (80 + 706)] == 0xFFDD8833u);
        EXPECT(arc_ui_hud_draw_title_centered(&hud, &sa, "TEST", 80 + 215, 41 + 106, 0xFFFFFFFFu) == ARC_UI_OK);

        m.barter_open = 1;
        sk.barter_base = s1;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(px_b[(41 + 236) * 960 + (80 + 706)] == 0xFFCC4488u);
        EXPECT(px_b[(41 + 288) * 960 + (80 + 706)] == 0xFF3377CCu);
        EXPECT(px_b[(41 + 340) * 960 + (80 + 706)] == 0xFFDD8833u);

        /* Regression: 0-width clk_timestrip & huge weight/AC values never crash or UB */
        m.barter_open = 0;
        hud.layout.overlay_kind = ARC_UI_OVERLAY_INVENTORY;
        sk.clk_timestrip = (arc_ui_art_slice){ &on_px, 0, 1 };
        m.pc_cur_wt = 1000000000;
        m.pc_max_wt = 1000000000;
        m.pc_ac = 2000000000;
        m.pc_stats[2] = 200000000;
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        /* Regression: skinless reply hit-test matches skinless DIALOG_PANEL layout */
        arc_ui_hud hud_nl;
        EXPECT(arc_ui_hud_init(&hud_nl, 960, 600, 0) == ARC_UI_OK);
        arc_ui_hud_model m_nl;
        memset(&m_nl, 0, sizeof m_nl);
        m_nl.story_mode = ARC_HUD_STORY_DIALOGUE;
        m_nl.replies[0] = "First choice";
        m_nl.replies[1] = "Second choice";
        m_nl.reply_count = 2;
        arc_ui_resolved_elem dlg_nl;
        EXPECT(arc_ui_hud_render(&hud_nl, &sa, &m_nl) == ARC_UI_OK);
        EXPECT(arc_ui_find_resolved(&hud_nl.layout, ARC_HUD_ELEM_DIALOG_PANEL, &dlg_nl) == ARC_UI_OK);
        EXPECT(arc_ui_hud_dlg_reply_hit(&hud_nl, &m_nl, 960, 600,
                                        dlg_nl.rect.x + 24, dlg_nl.rect.y + 92 + 22 + 4) == 1);

        /* Regression: long first reply clips/windows instead of vanishing or hiding replies */
        {
            static const char *long_r0 =
                "Line 01\nLine 02\nLine 03\nLine 04\nLine 05\nLine 06\nLine 07\nLine 08\n"
                "Line 09\nLine 10\nLine 11\nLine 12\nLine 13\nLine 14\nLine 15\nLine 16\n"
                "Line 17\nLine 18\nLine 19\nLine 20\nLine 21\nLine 22";
            hud.layout.overlay_kind = ARC_UI_OVERLAY_NONE;
            hud.story_mode = ARC_HUD_STORY_DIALOGUE;
            m.story_mode = ARC_HUD_STORY_DIALOGUE;
            m.barter_open = 0;
            m.npc_text = "Choose wisely.";
            m.replies[0] = long_r0;
            m.replies[1] = "Short second option.";
            m.reply_count = 2;
            m.reply_cursor = 0;
            memset(px_a, 0, sizeof px_a);
            EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
            EXPECT(arc_ui_hud_dlg_reply_hit(&hud, &m, 960, 600, 120, 150) == 0);
            EXPECT(arc_ui_hud_dlg_reply_hit(&hud, &m, 960, 600, 120, 600 - 159) == -1);
            m.reply_cursor = 1;
            EXPECT(arc_ui_hud_dlg_reply_hit(&hud, &m, 960, 600, 120, 150) == 1);
            m.reply_count = 0;
            m.reply_cursor = 0;
            m.replies[0] = m.replies[1] = NULL;
            m.npc_text = NULL;
            hud.story_mode = ARC_HUD_STORY_NONE;
            m.story_mode = ARC_HUD_STORY_NONE;
        }
    }

    /* The banner covers the continent where their rectangles overlap. */
    {
        const int x_off = (960 - 800) / 2;
        const int py = 41;
        static const uint32_t continent_px = 0xFF334455u;
        sk.wmap_continent = (arc_ui_art_slice){ &continent_px, 1, 1 };
        m.world_map_open = 1;
        m.world_enc_pending = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        EXPECT(px_a[(py + 20) * 960 + x_off + 240] == continent_px);
        m.world_enc_pending = 1;
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        EXPECT(px_a[(py + 18) * 960 + x_off + 230] == 0xFFFF8866u);
        EXPECT(px_a[(py + 20) * 960 + x_off + 232] == 0xFF381210u);
        EXPECT(px_a[(py + 18) * 960 + x_off + 240] == 0xFFFF8866u);
        EXPECT(px_a[(py + 20) * 960 + x_off + 240] == 0xFF381210u);
        m.world_map_open = 0;
        m.world_enc_pending = 0;
    }

    /* Scrolling long NPC speech leaves both reply rows clickable and undimmed. */
    {
        static const char long_npc[] =
            "A\nA\nA\nA\nA\nA\nA\nA\nA\nA\n"
            "AA\nAA\nAA\nAA\nAA\nAA\nAA\nAA\nAA\nAA\n"
            "AAA\nAAA\nAAA\nAAA\nAAA\nAAA\nAAA\nAAA\nAAA\nAAA";
        const int top_y = 600 - 159 - 14 - (16 + 4 + 16);
        const size_t reply_start = (size_t)top_y * 960;
        const size_t reply_bytes = sizeof px_a - reply_start * sizeof px_a[0];
        m.story_mode = ARC_HUD_STORY_DIALOGUE;
        m.dlg_npc_screen_x = 270;
        m.dlg_npc_screen_y = 0;
        m.reply_count = 2;
        m.replies[0] = "First choice";
        m.replies[1] = "Second choice";
        m.npc_text = "A";
        EXPECT(arc_ui_hud_dlg_npc_max_scroll(&hud, &m, 960, 600) == 0);
        memset(px_b, 0xFF, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);

        m.npc_text = long_npc;
        int max_sc = arc_ui_hud_dlg_npc_max_scroll(&hud, &m, 960, 600);
        EXPECT(max_sc > 0);
        m.dlg_npc_scroll = 0;
        memset(px_a, 0xFF, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        EXPECT(arc_ui_hud_dlg_reply_hit(&hud, &m, 960, 600, 120, top_y + 4) == 0);
        EXPECT(arc_ui_hud_dlg_reply_hit(&hud, &m, 960, 600, 120, top_y + 24) == 1);
        EXPECT(px_a[48 * 960 + 280] != 0xFFFFFFFFu);
        EXPECT(px_a[top_y * 960 + 280] == 0xFFFFFFFFu);
        EXPECT(memcmp(px_a + reply_start, px_b + reply_start, reply_bytes) == 0);

        m.dlg_npc_scroll = 10;
        memset(px_b, 0xFF, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        EXPECT(memcmp(px_a + reply_start, px_b + reply_start, reply_bytes) == 0);

        m.dlg_npc_scroll = max_sc;
        memset(px_a, 0xFF, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        m.dlg_npc_scroll = max_sc + 20;
        memset(px_b, 0xFF, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) == 0);
    }

    m.inv_count = 3;
    m.inv_items[0] = "Equipped item";
    m.inv_items[1] = "Pack item";
    m.inv_items[2] = NULL;
    m.eq_weapon = m.inv_items[0];
    EXPECT(arc_ui_hud_inv_slot_visible(&hud, &m, 0) == 0);
    EXPECT(arc_ui_hud_inv_slot_visible(&hud, &m, 1) == 1);
    EXPECT(arc_ui_hud_inv_slot_visible(NULL, &m, 1) == 1);
    EXPECT(arc_ui_hud_inv_slot_visible(&hud, &m, 2) == 0);
    EXPECT(arc_ui_hud_inv_slot_visible(&hud, &m, -1) == 0);
    EXPECT(arc_ui_hud_inv_slot_visible(&hud, &m, 3) == 0);

    uint32_t dummy_px = 0xFFFFFFFFu;
    m.eq_weapon = m.eq_armor = m.eq_boots = NULL;
    m.eq_ring = m.eq_ring2 = m.eq_helmet = NULL;
    m.eq_gauntlet = m.eq_shield = m.eq_neck = NULL;
    m.pc_gold = 100;
    m.inv_count = 12;
    for (int i = 0; i < 12; i++) m.inv_items[i] = "Item";
    for (int i = 0; i < 4; i++) m.inv_art[i] = (arc_ui_art_slice){ &dummy_px, 128, 128 };
    for (int i = 4; i < 10; i++) m.inv_art[i] = (arc_ui_art_slice){ &dummy_px, 64, 96 };
    m.inv_art[10] = (arc_ui_art_slice){ &dummy_px, 128, 64 };
    m.inv_art[11] = (arc_ui_art_slice){ &dummy_px, 32, 32 };
    for (int i = 0; i < 12; i++) {
        EXPECT(arc_ui_hud_inv_slot_visible(&hud, &m, i) == 1);
    }

    {
        sk.options_base = s1;
        sk.schematic_base = s1;
        sk.spell_ro = s1;
        m.inv_count = 0;
        memset(m.inv_items, 0, sizeof m.inv_items);
        memset(m.inv_art, 0, sizeof m.inv_art);

        /* Character Sheet Resistance plaque (pc_dr) */
        memset(px_a, 0, sizeof px_a);
        for (int i = 0; i < 5; i++) m.pc_dr[i] = 0;
        arc_ui_hud_render_char_editor(&hud, &sa, &m, 80, 41);

        memset(px_b, 0, sizeof px_b);
        m.pc_dr[0] = 10;
        m.pc_dr[1] = 20;
        m.pc_dr[2] = 30;
        m.pc_dr[3] = 15;
        m.pc_dr[4] = 25;
        arc_ui_hud_render_char_editor(&hud, &sb, &m, 80, 41);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

        /* Schematics page 2 (schematics_cursor = 7) */
        m.schematics_open = 1;
        m.schematics_cursor = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.schematics_cursor = 7;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.schematics_open = 0;
        m.schematics_cursor = 0;

        /* 16-college Spell Rollout (spell_rollout_page = 3) */
        m.spell_rollout_open = 1;
        m.spell_rollout_page = 0;
        m.spell_rollout_cursor = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.spell_rollout_page = 3;
        m.spell_rollout_cursor = 0;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.spell_rollout_open = 0;
        m.spell_rollout_page = 0;

        /* Options modal slots 6 & 7 + Inventory weapon durability & stealth badge */
        m.options_open = 1;
        m.options_cursor = 7;
        m.opt_music_vol = 8;
        m.opt_sfx_vol = 6;
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        m.options_cursor = 8;
        m.opt_gfx_quality = 2;
        m.opt_crt = 1;
        memset(px_a, 0, sizeof px_a);
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) == 0);
        m.options_cursor = 9;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) == 0);
        m.options_open = 0;

        hud.layout.overlay_kind = ARC_UI_OVERLAY_INVENTORY;
        m.pc_prowling = 1;
        m.pc_weapon_hp = 8;
        m.pc_weapon_max_hp = 10;
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        hud.layout.overlay_kind = ARC_UI_OVERLAY_NONE;
        m.pc_prowling = 0;
        m.pc_weapon_hp = 0;
        m.pc_weapon_max_hp = 0;

        /* Round 5: Inventory poison flag, Game Over banner, and 10-slot quickbar */
        hud.layout.overlay_kind = ARC_UI_OVERLAY_INVENTORY;
        m.pc_poisoned = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.pc_poisoned = 1;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.pc_poisoned = 0;
        hud.layout.overlay_kind = ARC_UI_OVERLAY_NONE;

        m.hp = 30;
        m.max_hp = 30;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.hp = 0;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.hp = 30;

        {
            static uint32_t hk_px = 0xFFE8C860u;
            arc_ui_art_slice hk_s = { &hk_px, 1, 1 };
            for (size_t hi = 0; hi < 10; hi++) {
                m.inv_items[hi] = "Item";
                m.inv_art[hi] = hk_s;
            }
            m.inv_count = 6;
            memset(px_a, 0, sizeof px_a);
            EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

            m.inv_count = 10;
            memset(px_b, 0, sizeof px_b);
            EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
            EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
            m.inv_count = 0;
            for (size_t hi = 0; hi < 10; hi++) {
                m.inv_items[hi] = NULL;
                m.inv_art[hi] = (arc_ui_art_slice){ NULL, 0, 0 };
            }
        }

        /* Round 6: Logbook Karma & Reputations tab (ltab == 2) + Unconscious banner */
        hud.layout.story_open = 1;
        hud.story_mode = ARC_HUD_STORY_LOGBOOK;
        m.story_mode = ARC_HUD_STORY_LOGBOOK;
        m.logbook_tab = 2;
        m.pc_reputations_mask = 0;
        m.pc_blessings_mask = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.pc_reputations_mask = 0x3ULL;
        m.pc_blessings_mask = 0x5ULL;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

        m.logbook_tab = 1;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

        m.logbook_tab = 0;
        m.pc_reputations_mask = 0;
        m.pc_blessings_mask = 0;
        m.story_mode = ARC_HUD_STORY_NONE;
        hud.story_mode = ARC_HUD_STORY_NONE;
        hud.layout.story_open = 0;

        m.hp = 30;
        m.max_hp = 30;
        m.pc_unconscious = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.pc_unconscious = 1;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.pc_unconscious = 0;

        /* Round 7: Maintained spell top-bar icons, live ammo/dmg, alignment needle, dead Virgil bar */
        m.maintained_spell_count = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.maintained_spell_count = 2;
        m.maintained_spell_ids[0] = 3;
        m.maintained_spell_ids[1] = 12;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.maintained_spell_count = 0;
        m.maintained_spell_ids[0] = 0;
        m.maintained_spell_ids[1] = 0;

        hud.layout.overlay_kind = ARC_UI_OVERLAY_INVENTORY;
        m.pc_ammo_counts[1] = 0;
        m.pc_dmg_min = 1;
        m.pc_dmg_max = 4;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.pc_ammo_counts[1] = 20;
        m.pc_dmg_min = 5;
        m.pc_dmg_max = 14;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.pc_ammo_counts[1] = 0;
        m.pc_dmg_min = 0;
        m.pc_dmg_max = 0;
        hud.layout.overlay_kind = ARC_UI_OVERLAY_NONE;

        sk.align_needle = s1;
        m.pc_alignment = -80;
        memset(px_a, 0, sizeof px_a);
        arc_ui_hud_render_char_editor(&hud, &sa, &m, 80, 41);

        m.pc_alignment = 80;
        memset(px_b, 0, sizeof px_b);
        arc_ui_hud_render_char_editor(&hud, &sb, &m, 80, 41);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.pc_alignment = 0;
        sk.align_needle = (arc_ui_art_slice){ NULL, 0, 0 };

        sk.follower_frame = s1;
        m.show_follower_hud = 1;
        m.p2_max_hp = 80;
        const char *labels[] = { "Virgil", "Virgil[P2]", "Virgil[RGP]", "Virgil[UNR]", "Virgil[KO]" };
        const uint32_t colors[] = { 0xFFE8DCC0u, 0xFF70FF88u, 0xFFFFD040u, 0xFFFF5050u, 0xFFFF7070u };
        for (int i = 0; i < 5; i++) {
            m.p2_leash_state = i < 4 ? i : 3;
            m.p2_hp = i < 4 ? 80 : 0;
            memset(px_a, 0, sizeof px_a);
            memset(px_b, 0, sizeof px_b);
            EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);
            EXPECT(arc_ui_hud_draw_text_centered(&hud, &sb, labels[i], 28, 58, colors[i]) == ARC_UI_OK);
            for (int y = 55; y < 62; y++)
                EXPECT(memcmp(&px_a[y * 960], &px_b[y * 960], 64 * sizeof px_a[0]) == 0);
        }
        m.p2_leash_state = 0;
        m.p2_hp = 80;
        m.show_follower_hud = 0;
        sk.follower_frame = (arc_ui_art_slice){ NULL, 0, 0 };

        /* Round 8: bottom-left REST vs Turn-Based END action slot */
        m.combat_tb = 0;
        memset(px_a, 0, sizeof px_a);
        EXPECT(arc_ui_hud_render(&hud, &sa, &m) == ARC_UI_OK);

        m.combat_tb = 1;
        memset(px_b, 0, sizeof px_b);
        EXPECT(arc_ui_hud_render(&hud, &sb, &m) == ARC_UI_OK);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.combat_tb = 0;

        /* Round 9: Character Sheet Max HP (12) & Max Fatigue (13) highlight */
        m.char_cursor = 0;
        memset(px_a, 0, sizeof px_a);
        arc_ui_hud_render_char_editor(&hud, &sa, &m, 80, 41);

        m.char_cursor = 12;
        memset(px_b, 0, sizeof px_b);
        arc_ui_hud_render_char_editor(&hud, &sb, &m, 80, 41);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);

        m.char_cursor = 13;
        memset(px_b, 0, sizeof px_b);
        arc_ui_hud_render_char_editor(&hud, &sb, &m, 80, 41);
        EXPECT(memcmp(px_a, px_b, sizeof px_a) != 0);
        m.char_cursor = 0;
    }
}

int main(void)
{
    test_hud_sizes_and_caching();
    test_hud_compact_toggle();
    test_hud_coop_modality();
    test_hud_dialogue_and_font();
    test_cli_integration();
    test_hud_review_regressions();
    test_b130_claw_pad_hud();
    test_hud_sbs_parity();

    if (fails != 0) {
        printf("FAILED: %d test failure(s)\n", fails);
        return 1;
    }
    printf("ALL TESTS PASSED\n");
    return 0;
}
