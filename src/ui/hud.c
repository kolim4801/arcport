/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-11 Live HUD, Dialogue, Logbook & Co-op Personal Overlay Compositor (B-129, D-134).
 *
 * Pure, deterministic, integer-only, zero-heap C11 UI compositor and action
 * router per docs/spec/ui-layout.md (§1–§13) and docs/spec/player-owned-actions.md.
 */
#include "ui/hud.h"

#include <stdio.h>
#include <string.h>

#include "fmt/fmt.h"
#include "input/event.h"

static int hud_arcanum_capacity(int st_val)
{
    static const int cap[20] = {
        100, 200, 300, 400, 500, 650, 800, 1000, 1200, 1500,
        1800, 2200, 2600, 3100, 3600, 4200, 4800, 5600, 6400, 8000
    };
    if (st_val <= 0) return 0;
    if (st_val <= 20) return cap[st_val - 1];
    int64_t value = 8000 + ((int64_t)st_val - 20) * 800;
    return value > INT32_MAX ? INT32_MAX : (int)value;
}

/* Default provisional anchored-rect element table citing B-073. */
const arc_ui_elem_def arc_ui_hud_default_elems[7] = {
    { ARC_HUD_ELEM_BAR,             ARC_UI_ANCHOR_BOTTOM,        0, 0, 800, 80,   5, ARC_UI_PRESET_FULL,    ARC_UI_ROLE_HUD },
    { ARC_HUD_ELEM_COMPACT_BADGE_L, ARC_UI_ANCHOR_BOTTOM_LEFT,   0, 0, 180, 60,   5, ARC_UI_PRESET_COMPACT, ARC_UI_ROLE_HUD },
    { ARC_HUD_ELEM_COMPACT_BADGE_R, ARC_UI_ANCHOR_BOTTOM_RIGHT,  0, 0, 180, 60,   5, ARC_UI_PRESET_COMPACT, ARC_UI_ROLE_HUD },
    { ARC_HUD_ELEM_COOP_P2,         ARC_UI_ANCHOR_TOP_RIGHT,     0, 0, 160, 48,   5, ARC_UI_PRESET_BOTH,    ARC_UI_ROLE_COMPANION_ACTION },
    { ARC_HUD_ELEM_DIALOG_PANEL,    ARC_UI_ANCHOR_CENTER,        0, 0, 560, 240, 20, ARC_UI_PRESET_BOTH,    ARC_UI_ROLE_STORY_UI },
    { ARC_HUD_ELEM_LOGBOOK_PANEL,   ARC_UI_ANCHOR_CENTER,        0, 0, 560, 340, 20, ARC_UI_PRESET_BOTH,    ARC_UI_ROLE_STORY_UI },
    { ARC_HUD_ELEM_PERSONAL_PANEL,  ARC_UI_ANCHOR_CENTER,        0, 0, 480, 360, 10, ARC_UI_PRESET_BOTH,    ARC_UI_ROLE_PERSONAL_OVERLAY }
};

const size_t arc_ui_hud_default_elem_count = 7;

/* Procedural 5x7 column-major bitmap font for ASCII 0x20..0x7E (clean-room invented).
 * 5 bytes per glyph, 1 byte per column (bit 0 = top row, bit 6 = bottom row). */
static const uint8_t k_font5x7[95][5] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* 0x20 ' ' */
    { 0x00, 0x00, 0x5F, 0x00, 0x00 }, /* 0x21 '!' */
    { 0x00, 0x07, 0x00, 0x07, 0x00 }, /* 0x22 '"' */
    { 0x14, 0x7F, 0x14, 0x7F, 0x14 }, /* 0x23 '#' */
    { 0x24, 0x2A, 0x7F, 0x2A, 0x12 }, /* 0x24 '$' */
    { 0x23, 0x13, 0x08, 0x64, 0x62 }, /* 0x25 '%' */
    { 0x36, 0x49, 0x55, 0x22, 0x50 }, /* 0x26 '&' */
    { 0x00, 0x05, 0x03, 0x00, 0x00 }, /* 0x27 ''' */
    { 0x00, 0x1C, 0x22, 0x41, 0x00 }, /* 0x28 '(' */
    { 0x00, 0x41, 0x22, 0x1C, 0x00 }, /* 0x29 ')' */
    { 0x14, 0x08, 0x3E, 0x08, 0x14 }, /* 0x2A '*' */
    { 0x08, 0x08, 0x3E, 0x08, 0x08 }, /* 0x2B '+' */
    { 0x00, 0x50, 0x30, 0x00, 0x00 }, /* 0x2C ',' */
    { 0x08, 0x08, 0x08, 0x08, 0x08 }, /* 0x2D '-' */
    { 0x00, 0x60, 0x60, 0x00, 0x00 }, /* 0x2E '.' */
    { 0x20, 0x10, 0x08, 0x04, 0x02 }, /* 0x2F '/' */
    { 0x3E, 0x51, 0x49, 0x45, 0x3E }, /* 0x30 '0' */
    { 0x00, 0x42, 0x7F, 0x40, 0x00 }, /* 0x31 '1' */
    { 0x42, 0x61, 0x51, 0x49, 0x46 }, /* 0x32 '2' */
    { 0x21, 0x41, 0x45, 0x4B, 0x31 }, /* 0x33 '3' */
    { 0x18, 0x14, 0x12, 0x7F, 0x10 }, /* 0x34 '4' */
    { 0x27, 0x45, 0x45, 0x45, 0x39 }, /* 0x35 '5' */
    { 0x3C, 0x4A, 0x49, 0x49, 0x30 }, /* 0x36 '6' */
    { 0x01, 0x71, 0x09, 0x05, 0x03 }, /* 0x37 '7' */
    { 0x36, 0x49, 0x49, 0x49, 0x36 }, /* 0x38 '8' */
    { 0x06, 0x49, 0x49, 0x29, 0x1E }, /* 0x39 '9' */
    { 0x00, 0x36, 0x36, 0x00, 0x00 }, /* 0x3A ':' */
    { 0x00, 0x56, 0x36, 0x00, 0x00 }, /* 0x3B ';' */
    { 0x08, 0x14, 0x22, 0x41, 0x00 }, /* 0x3C '<' */
    { 0x14, 0x14, 0x14, 0x14, 0x14 }, /* 0x3D '=' */
    { 0x00, 0x41, 0x22, 0x14, 0x08 }, /* 0x3E '>' */
    { 0x02, 0x01, 0x51, 0x09, 0x06 }, /* 0x3F '?' */
    { 0x32, 0x49, 0x79, 0x41, 0x3E }, /* 0x40 '@' */
    { 0x7E, 0x11, 0x11, 0x11, 0x7E }, /* 0x41 'A' */
    { 0x7F, 0x49, 0x49, 0x49, 0x36 }, /* 0x42 'B' */
    { 0x3E, 0x41, 0x41, 0x41, 0x22 }, /* 0x43 'C' */
    { 0x7F, 0x41, 0x41, 0x22, 0x1C }, /* 0x44 'D' */
    { 0x7F, 0x49, 0x49, 0x49, 0x41 }, /* 0x45 'E' */
    { 0x7F, 0x09, 0x09, 0x09, 0x01 }, /* 0x46 'F' */
    { 0x3E, 0x41, 0x49, 0x49, 0x7A }, /* 0x47 'G' */
    { 0x7F, 0x08, 0x08, 0x08, 0x7F }, /* 0x48 'H' */
    { 0x00, 0x41, 0x7F, 0x41, 0x00 }, /* 0x49 'I' */
    { 0x20, 0x40, 0x41, 0x3F, 0x01 }, /* 0x4A 'J' */
    { 0x7F, 0x08, 0x14, 0x22, 0x41 }, /* 0x4B 'K' */
    { 0x7F, 0x40, 0x40, 0x40, 0x40 }, /* 0x4C 'L' */
    { 0x7F, 0x02, 0x0C, 0x02, 0x7F }, /* 0x4D 'M' */
    { 0x7F, 0x04, 0x08, 0x10, 0x7F }, /* 0x4E 'N' */
    { 0x3E, 0x41, 0x41, 0x41, 0x3E }, /* 0x4F 'O' */
    { 0x7F, 0x09, 0x09, 0x09, 0x06 }, /* 0x50 'P' */
    { 0x3E, 0x41, 0x51, 0x21, 0x5E }, /* 0x51 'Q' */
    { 0x7F, 0x09, 0x19, 0x29, 0x46 }, /* 0x52 'R' */
    { 0x46, 0x49, 0x49, 0x49, 0x31 }, /* 0x53 'S' */
    { 0x01, 0x01, 0x7F, 0x01, 0x01 }, /* 0x54 'T' */
    { 0x3F, 0x40, 0x40, 0x40, 0x3F }, /* 0x55 'U' */
    { 0x1F, 0x20, 0x40, 0x20, 0x1F }, /* 0x56 'V' */
    { 0x3F, 0x40, 0x38, 0x40, 0x3F }, /* 0x57 'W' */
    { 0x63, 0x14, 0x08, 0x14, 0x63 }, /* 0x58 'X' */
    { 0x07, 0x08, 0x70, 0x08, 0x07 }, /* 0x59 'Y' */
    { 0x61, 0x51, 0x49, 0x45, 0x43 }, /* 0x5A 'Z' */
    { 0x00, 0x7F, 0x41, 0x41, 0x00 }, /* 0x5B '[' */
    { 0x02, 0x04, 0x08, 0x10, 0x20 }, /* 0x5C '\' */
    { 0x00, 0x41, 0x41, 0x7F, 0x00 }, /* 0x5D ']' */
    { 0x04, 0x02, 0x01, 0x02, 0x04 }, /* 0x5E '^' */
    { 0x40, 0x40, 0x40, 0x40, 0x40 }, /* 0x5F '_' */
    { 0x00, 0x01, 0x02, 0x04, 0x00 }, /* 0x60 '`' */
    { 0x20, 0x54, 0x54, 0x54, 0x78 }, /* 0x61 'a' */
    { 0x7F, 0x48, 0x44, 0x44, 0x38 }, /* 0x62 'b' */
    { 0x38, 0x44, 0x44, 0x44, 0x20 }, /* 0x63 'c' */
    { 0x38, 0x44, 0x44, 0x48, 0x7F }, /* 0x64 'd' */
    { 0x38, 0x54, 0x54, 0x54, 0x18 }, /* 0x65 'e' */
    { 0x08, 0x7E, 0x09, 0x01, 0x02 }, /* 0x66 'f' */
    { 0x0C, 0x52, 0x52, 0x52, 0x3E }, /* 0x67 'g' */
    { 0x7F, 0x08, 0x04, 0x04, 0x78 }, /* 0x68 'h' */
    { 0x00, 0x44, 0x7D, 0x40, 0x00 }, /* 0x69 'i' */
    { 0x20, 0x40, 0x44, 0x3D, 0x00 }, /* 0x6A 'j' */
    { 0x7F, 0x10, 0x28, 0x44, 0x00 }, /* 0x6B 'k' */
    { 0x00, 0x41, 0x7F, 0x40, 0x00 }, /* 0x6C 'l' */
    { 0x7C, 0x04, 0x18, 0x04, 0x78 }, /* 0x6D 'm' */
    { 0x7C, 0x08, 0x04, 0x04, 0x78 }, /* 0x6E 'n' */
    { 0x38, 0x44, 0x44, 0x44, 0x38 }, /* 0x6F 'o' */
    { 0x7C, 0x14, 0x14, 0x14, 0x08 }, /* 0x70 'p' */
    { 0x08, 0x14, 0x14, 0x18, 0x7C }, /* 0x71 'q' */
    { 0x7C, 0x08, 0x04, 0x04, 0x08 }, /* 0x72 'r' */
    { 0x48, 0x54, 0x54, 0x54, 0x20 }, /* 0x73 's' */
    { 0x04, 0x3F, 0x44, 0x40, 0x20 }, /* 0x74 't' */
    { 0x3C, 0x40, 0x40, 0x20, 0x7C }, /* 0x75 'u' */
    { 0x1C, 0x20, 0x40, 0x20, 0x1C }, /* 0x76 'v' */
    { 0x3C, 0x40, 0x30, 0x40, 0x3C }, /* 0x77 'w' */
    { 0x44, 0x28, 0x10, 0x28, 0x44 }, /* 0x78 'x' */
    { 0x0C, 0x50, 0x50, 0x50, 0x3C }, /* 0x79 'y' */
    { 0x44, 0x64, 0x54, 0x4C, 0x44 }, /* 0x7A 'z' */
    { 0x00, 0x08, 0x36, 0x41, 0x00 }, /* 0x7B '{' */
    { 0x00, 0x00, 0x7F, 0x00, 0x00 }, /* 0x7C '|' */
    { 0x00, 0x41, 0x36, 0x08, 0x00 }, /* 0x7D '}' */
    { 0x10, 0x08, 0x08, 0x10, 0x08 }  /* 0x7E '~' */
};

static uint32_t hud_blend_text_pixel(uint32_t bg, uint32_t argb, uint32_t ta)
{
    uint32_t sr = (argb >> 16) & 0xFFu;
    uint32_t sg = (argb >> 8) & 0xFFu;
    uint32_t sb = argb & 0xFFu;
    uint32_t bg_a = (bg >> 24) & 0xFFu;
    if (bg_a == 0u) return (ta << 24) | (sr << 16) | (sg << 8) | sb;

    uint32_t inv_a = 255u - ta;
    uint32_t out_a_num = ta * 255u + bg_a * inv_a;
    uint32_t out_a = (out_a_num + 127u) / 255u;
    if (out_a_num == 0u) return 0u;
    uint32_t w_bg = bg_a * inv_a;
    uint32_t w_src = ta * 255u;
    uint32_t half = out_a_num / 2u;
    uint32_t rr = (sr * w_src + ((bg >> 16) & 0xFFu) * w_bg + half) / out_a_num;
    uint32_t rg = (sg * w_src + ((bg >> 8) & 0xFFu) * w_bg + half) / out_a_num;
    uint32_t rb = (sb * w_src + (bg & 0xFFu) * w_bg + half) / out_a_num;
    return (out_a << 24) | (rr << 16) | (rg << 8) | rb;
}

static void hud_draw_char_5x7(arc_surface *surf, char c, int x, int y, uint32_t argb)
{
    uint32_t ta = (argb >> 24) & 0xFFu;
    if (ta == 0u) return;
    if ((uint8_t)c < 0x20 || (uint8_t)c > 0x7E) return;
    const uint8_t *glyph = k_font5x7[(uint8_t)c - 0x20];
    for (int col = 0; col < 5; col++) {
        uint8_t b = glyph[col];
        for (int row = 0; row < 7; row++) {
            if (b & (1u << row)) {
                int px = x + col;
                int py = y + row;
                if (px >= 0 && px < surf->w && py >= 0 && py < surf->h) {
                    if (ta == 255u) {
                        surf->px[py * surf->w + px] = argb;
                    } else {
                        uint32_t *dst = &surf->px[py * surf->w + px];
                        *dst = hud_blend_text_pixel(*dst, argb, ta);
                    }
                }
            }
        }
    }
}

static int hud_draw_art_font_tinted(const arc_ui_font *font, arc_surface *dst,
                                    const uint8_t *text, size_t len,
                                    int x, int y, uint32_t argb,
                                    uint8_t *scratch, size_t scratch_len,
                                    const uint32_t pal[256])
{
    uint32_t ta = (argb >> 24) & 0xFFu;
    if (ta == 0u) return ARC_UI_OK;
    uint32_t tr = (argb >> 16) & 0xFFu;
    uint32_t tg = (argb >> 8) & 0xFFu;
    uint32_t tb = argb & 0xFFu;
    uint32_t nframes = font->art->hdr.frames;
    int pen_x = x;

    for (size_t i = 0; i < len; i++) {
        uint8_t c = text[i];
        int32_t fidx = font->code_to_frame[c];
        if (fidx < 0 || (uint32_t)fidx >= nframes) {
            pen_x += (int)font->fallback_advance;
            continue;
        }
        arc_art_frame fhdr;
        if (arc_art_frame_header(font->art, (uint32_t)fidx, &fhdr) != ARC_FMT_OK) {
            continue;
        }
        uint64_t px = (uint64_t)fhdr.width * (uint64_t)fhdr.height;
        if (px > 0u && px <= (uint64_t)scratch_len) {
            if (arc_art_decode_frame(font->art, (uint32_t)fidx,
                                     scratch, scratch_len) == ARC_FMT_OK) {
                int gw = (int)fhdr.width;
                int gh = (int)fhdr.height;
                for (int ry = 0; ry < gh; ry++) {
                    int dy = y + ry;
                    if (dy < 0 || dy >= dst->h) continue;
                    const uint8_t *srow = scratch + (size_t)ry * (size_t)gw;
                    uint32_t *drow = dst->px + (size_t)dy * (size_t)dst->w;
                    for (int rx = 0; rx < gw; rx++) {
                        uint8_t idx = srow[rx];
                        if (idx == 0u) continue;
                        int dx = pen_x + rx;
                        if (dx < 0 || dx >= dst->w) continue;
                        if (ta != 255u) {
                            uint32_t bg = drow[dx];
                            if (idx == 1u) {
                                drow[dx] = hud_blend_text_pixel(bg, 0u, ta);
                            } else {
                                uint32_t cov = pal[idx] & 0xFFu;
                                uint32_t eff_a = (cov * ta + 127u) / 255u;
                                if (eff_a > 0u) {
                                    uint32_t tint = (eff_a << 24) | (argb & 0x00FFFFFFu);
                                    drow[dx] = hud_blend_text_pixel(bg, tint, eff_a);
                                }
                            }
                            continue;
                        }
                        if (idx == 1u) {
                            /* Drop shadow / outline (index 1 in real Arcanum fonts) */
                            uint32_t bg = drow[dx];
                            uint32_t br = ((bg >> 16) & 0xFFu) >> 3;
                            uint32_t bgc = ((bg >> 8) & 0xFFu) >> 3;
                            uint32_t bb = (bg & 0xFFu) >> 3;
                            drow[dx] = 0xFF000000u | (br << 16) | (bgc << 8) | bb;
                        } else {
                            uint32_t cov = pal[idx] & 0xFFu;
                            if (cov >= 248u) {
                                drow[dx] = 0xFF000000u | (tr << 16) | (tg << 8) | tb;
                            } else if (cov > 0u) {
                                uint32_t bg = drow[dx];
                                uint32_t inv = 255u - cov;
                                uint32_t rr = (tr * cov + ((bg >> 16) & 0xFFu) * inv) / 255u;
                                uint32_t rg = (tg * cov + ((bg >> 8) & 0xFFu) * inv) / 255u;
                                uint32_t rb = (tb * cov + (bg & 0xFFu) * inv) / 255u;
                                drow[dx] = 0xFF000000u | (rr << 16) | (rg << 8) | rb;
                            }
                        }
                    }
                }
            }
        }
        int adv = (fhdr.center_x > 0 && fhdr.center_x <= (int)fhdr.width)
                      ? (int)fhdr.center_x : (int)fhdr.width;
        pen_x += adv + (int)font->kerning;
    }
    return ARC_UI_OK;
}

static void hud_measure_text_font(const arc_ui_font *font, const char *text, int *out_w, int *out_h)
{
    int w = 0;
    int h = 12;
    if (!text || !text[0]) {
        if (out_w) *out_w = 0;
        if (out_h) *out_h = h;
        return;
    }
    size_t len = strlen(text);
    if (font && font->art) {
        uint32_t nframes = font->art->hdr.frames;
        int max_h = 0;
        for (size_t i = 0; i < len; i++) {
            uint8_t c = (uint8_t)text[i];
            int32_t fidx = font->code_to_frame[c];
            if (fidx < 0 || (uint32_t)fidx >= nframes) {
                w += (int)font->fallback_advance;
                continue;
            }
            arc_art_frame fhdr;
            if (arc_art_frame_header(font->art, (uint32_t)fidx, &fhdr) != ARC_FMT_OK) {
                w += (int)font->fallback_advance;
                continue;
            }
            int adv = (fhdr.center_x > 0 && fhdr.center_x <= (int)fhdr.width)
                          ? (int)fhdr.center_x : (int)fhdr.width;
            w += adv + (int)font->kerning;
            if ((int)fhdr.height > max_h) {
                max_h = (int)fhdr.height;
            }
        }
        if (w > 0 && font->kerning > 0) {
            w -= (int)font->kerning;
        }
        if (max_h > 0) h = max_h;
    } else {
        w = (int)len * 6;
        h = 7;
    }
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
}

static int hud_draw_text_font(arc_ui_hud *hud, const arc_ui_font *font, arc_surface *surf,
                              const char *text, int x, int y, uint32_t argb)
{
    if (!surf || !surf->px || !text) return ARC_UI_EINVAL;
    size_t len = strlen(text);
    if (hud && font && font->art) {
        uint32_t pal[256];
        if (arc_art_palette(font->art, font->palette_slot, pal) == ARC_FMT_OK &&
            (pal[1] & 0x00FFFFFFu) == 0x00FF0000u &&
            (((pal[16] & 0x00FFFFFFu) >= 0x00808080u) ||
             ((pal[3] & 0x00FFFFFFu) >= 0x00404040u))) {
            return hud_draw_art_font_tinted(font, surf, (const uint8_t *)text, len,
                                            x, y, argb, hud->font_scratch,
                                            sizeof hud->font_scratch, pal);
        }
        arc_ui_text_metrics tm;
        return arc_ui_font_draw_line(font, surf, (const uint8_t *)text, len,
                                     x, y, (uint8_t *)hud->font_scratch,
                                     sizeof hud->font_scratch, &tm);
    }
    int cur_x = x;
    for (size_t i = 0; i < len; i++) {
        hud_draw_char_5x7(surf, text[i], cur_x, y, argb);
        cur_x += 6;
    }
    return ARC_UI_OK;
}

void arc_ui_hud_measure_text(const arc_ui_hud *hud, const char *text, int *out_w, int *out_h)
{
    hud_measure_text_font(hud ? hud->font : NULL, text, out_w, out_h);
}

int arc_ui_hud_draw_text(arc_ui_hud *hud, arc_surface *surf,
                         const char *text, int x, int y, uint32_t argb)
{
    return hud_draw_text_font(hud, hud ? hud->font : NULL, surf, text, x, y, argb);
}

int arc_ui_hud_draw_text_centered(arc_ui_hud *hud, arc_surface *surf,
                                  const char *text, int cx, int cy, uint32_t argb)
{
    if (!surf || !surf->px || !text) return ARC_UI_EINVAL;
    int tw = 0, th = 0;
    arc_ui_hud_measure_text(hud, text, &tw, &th);
    return arc_ui_hud_draw_text(hud, surf, text, cx - tw / 2, cy - th / 2, argb);
}

static int hud_wrapped_line_count_font(const arc_ui_font *font, const char *text,
                                       int max_w, int *out_max_line_w)
{
    if (out_max_line_w) *out_max_line_w = 0;
    if (!text || !text[0]) return 0;
    if (max_w <= 24) max_w = 240;
    const char *p = text;
    int lines = 0;
    int max_lw = 0;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (*p == '\n') {
            p++;
            lines++;
            continue;
        }
        int take = 0;
        int last_space = -1;
        char probe[160];
        while (p[take] && p[take] != '\n' && take < 150) {
            if (p[take] == ' ') last_space = take;
            probe[take] = p[take];
            probe[take + 1] = '\0';
            int pw = 0;
            hud_measure_text_font(font, probe, &pw, NULL);
            if (pw > max_w && take > 1) {
                break;
            }
            take++;
        }
        if (p[take] && p[take] != '\n' && p[take] != ' ' && last_space > 0) {
            take = last_space;
        }
        if (take <= 0) take = 1;
        if (out_max_line_w) {
            int ncopy = (take < 159) ? take : 159;
            memcpy(probe, p, (size_t)ncopy);
            probe[ncopy] = '\0';
            int lw = 0;
            hud_measure_text_font(font, probe, &lw, NULL);
            if (lw > max_lw) max_lw = lw;
        }
        lines++;
        p += take;
        if (*p == '\n') p++;
    }
    if (out_max_line_w) *out_max_line_w = max_lw;
    return lines;
}

static int hud_wrapped_line_count(const arc_ui_hud *hud, const char *text, int max_w)
{
    return hud_wrapped_line_count_font(hud ? hud->font : NULL, text, max_w, NULL);
}

int arc_ui_hud_draw_text_wrapped(arc_ui_hud *hud, arc_surface *surf,
                                 const char *text, int x, int y,
                                 int max_w, int line_h, uint32_t argb)
{
    if (!surf || !surf->px || !text) return ARC_UI_EINVAL;
    if (max_w <= 24) max_w = 240;
    if (line_h <= 0) line_h = 15;

    const char *p = text;
    int cur_y = y;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        if (*p == '\n') {
            p++;
            cur_y += line_h;
            continue;
        }
        int take = 0;
        int last_space = -1;
        char probe[160];
        while (p[take] && p[take] != '\n' && take < 150) {
            if (p[take] == ' ') last_space = take;
            probe[take] = p[take];
            probe[take + 1] = '\0';
            int pw = 0;
            arc_ui_hud_measure_text(hud, probe, &pw, NULL);
            if (pw > max_w && take > 1) {
                break;
            }
            take++;
        }
        if (p[take] && p[take] != '\n' && p[take] != ' ' && last_space > 0) {
            take = last_space;
        }
        if (take <= 0) take = 1;
        char line[160];
        if (take > 159) take = 159;
        memcpy(line, p, (size_t)take);
        line[take] = '\0';
        arc_ui_hud_draw_text(hud, surf, line, x, cur_y, argb);
        cur_y += line_h;
        p += take;
        if (*p == '\n') p++;
    }
    return ARC_UI_OK;
}

void arc_ui_blit_slice(arc_surface *surf, const arc_ui_art_slice *slice, int dst_x, int dst_y)
{
    if (!surf || !surf->px || !slice || !slice->px || slice->w <= 0 || slice->h <= 0) return;
    for (int ry = 0; ry < slice->h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= surf->h) continue;
        const uint32_t *srow = slice->px + (size_t)ry * (size_t)slice->w;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int rx = 0; rx < slice->w; rx++) {
            uint32_t px = srow[rx];
            if ((px >> 24) == 0u) continue;
            int dx = dst_x + rx;
            if (dx < 0 || dx >= surf->w) continue;
            drow[dx] = px | 0xFF000000u;
        }
    }
}

void arc_ui_blit_slice_rect(arc_surface *surf, const arc_ui_art_slice *slice,
                            int dst_x, int dst_y, int dst_w, int dst_h)
{
    if (!surf || !surf->px || !slice || !slice->px ||
        slice->w <= 0 || slice->h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    for (int ry = 0; ry < dst_h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= surf->h) continue;
        int sy = (ry * slice->h) / dst_h;
        if (sy < 0) sy = 0;
        if (sy >= slice->h) sy = slice->h - 1;
        const uint32_t *srow = slice->px + (size_t)sy * (size_t)slice->w;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int rx = 0; rx < dst_w; rx++) {
            int sx = (rx * slice->w) / dst_w;
            if (sx < 0) sx = 0;
            if (sx >= slice->w) sx = slice->w - 1;
            uint32_t px = srow[sx];
            if ((px >> 24) == 0u) continue;
            int dx = dst_x + rx;
            if (dx < 0 || dx >= surf->w) continue;
            drow[dx] = px | 0xFF000000u;
        }
    }
}

const arc_ui_barter_item arc_ui_barter_catalog[ARC_UI_BARTER_ITEMS] = {
    { "Fine Steel Rapier", 120 },
    { "Quality Revolver",  180 },
    { "Leather Armor",     110 },
    { "Travelling Boots",   35 },
    { "Healing Salve",      25 },
    { "Fatigue Restorer",   25 }
};

void arc_ui_blit_portrait_in_lens(arc_surface *surf,
                                  const arc_ui_art_slice *portrait,
                                  const arc_ui_art_slice *lens,
                                  int dst_x, int dst_y)
{
    if (!surf || !surf->px) return;
    int lw = (lens && lens->px && lens->w > 0) ? lens->w : 89;
    int lh = (lens && lens->px && lens->h > 0) ? lens->h : 89;
    int cx = lw / 2;
    int cy = lh / 2;
    int r_sq = (cx - 2) * (cx - 2);
    for (int ly = 0; ly < lh; ly++) {
        int dy = dst_y + ly;
        if (dy < 0 || dy >= surf->h) continue;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int lx = 0; lx < lw; lx++) {
            int dx = dst_x + lx;
            if (dx < 0 || dx >= surf->w) continue;
            uint32_t lc = (lens && lens->px)
                              ? lens->px[(size_t)ly * (size_t)lw + (size_t)lx]
                              : 0u;
            int rx = lx - cx;
            int ry = ly - cy;
            int inside_hole = (lens && lens->px)
                                  ? ((lc >> 24) == 0u)
                                  : (rx * rx + ry * ry <= r_sq);
            if (inside_hole && portrait && portrait->px &&
                portrait->w > 0 && portrait->h > 0) {
                int hx = (lx >= 4) ? (lx - 4) : 0;
                int hy = (ly >= 4) ? (ly - 4) : 0;
                int hw = (lw > 4) ? (lw - 4) : lw;
                int hh = (lh > 4) ? (lh - 4) : lh;
                int sx = (hx * portrait->w) / hw;
                int sy = (hy * portrait->h) / hh;
                if (sx >= portrait->w) sx = portrait->w - 1;
                if (sy >= portrait->h) sy = portrait->h - 1;
                uint32_t pc = portrait->px[(size_t)sy * (size_t)portrait->w + (size_t)sx];
                drow[dx] = pc | 0xFF000000u;
            } else if ((lc >> 24) != 0u) {
                drow[dx] = lc | 0xFF000000u;
            }
        }
    }
}

static void hud_blit_slice_clip_top(arc_surface *surf, const arc_ui_art_slice *slice,
                                    int dst_x, int dst_y, int skip_top_rows)
{
    if (!surf || !surf->px || !slice || !slice->px || slice->w <= 0 || slice->h <= 0) return;
    if (skip_top_rows < 0) skip_top_rows = 0;
    if (skip_top_rows >= slice->h) return;
    for (int ry = skip_top_rows; ry < slice->h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= surf->h) continue;
        const uint32_t *srow = slice->px + (size_t)ry * (size_t)slice->w;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int rx = 0; rx < slice->w; rx++) {
            uint32_t px = srow[rx];
            if ((px >> 24) == 0u) continue;
            int dx = dst_x + rx;
            if (dx < 0 || dx >= surf->w) continue;
            drow[dx] = px | 0xFF000000u;
        }
    }
}

static void hud_blit_slice_clip_right(arc_surface *surf, const arc_ui_art_slice *slice,
                                      int dst_x, int dst_y, int max_w)
{
    if (!surf || !surf->px || !slice || !slice->px || slice->w <= 0 || slice->h <= 0 || max_w <= 0) return;
    int w = (max_w < slice->w) ? max_w : slice->w;
    for (int ry = 0; ry < slice->h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= surf->h) continue;
        const uint32_t *srow = slice->px + (size_t)ry * (size_t)slice->w;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int rx = 0; rx < w; rx++) {
            uint32_t px = srow[rx];
            if ((px >> 24) == 0u) continue;
            int dx = dst_x + rx;
            if (dx < 0 || dx >= surf->w) continue;
            drow[dx] = px | 0xFF000000u;
        }
    }
}

static void hud_blit_slice_sub_x(arc_surface *surf, const arc_ui_art_slice *slice,
                                 int src_x, int sub_w, int dst_x, int dst_y)
{
    if (!surf || !surf->px || !slice || !slice->px || slice->w <= 0 || slice->h <= 0 || sub_w <= 0) return;
    for (int ry = 0; ry < slice->h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= surf->h) continue;
        const uint32_t *srow = slice->px + (size_t)ry * (size_t)slice->w;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int rx = 0; rx < sub_w; rx++) {
            int sx = (src_x + rx) % slice->w;
            if (sx < 0) sx += slice->w;
            uint32_t px = srow[sx];
            if ((px >> 24) == 0u) continue;
            int dx = dst_x + rx;
            if (dx < 0 || dx >= surf->w) continue;
            drow[dx] = px | 0xFF000000u;
        }
    }
}

static void hud_blit_slice_skip_dark(arc_surface *surf, const arc_ui_art_slice *slice,
                                     int dst_x, int dst_y)
{
    if (!surf || !surf->px || !slice || !slice->px || slice->w <= 0 || slice->h <= 0) return;
    for (int ry = 0; ry < slice->h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= surf->h) continue;
        const uint32_t *srow = slice->px + (size_t)ry * (size_t)slice->w;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int rx = 0; rx < slice->w; rx++) {
            uint32_t px = srow[rx];
            if ((px >> 24) == 0u) continue;
            uint32_t pr = (px >> 16) & 0xFFu;
            uint32_t pg = (px >> 8) & 0xFFu;
            uint32_t pb = px & 0xFFu;
            if (pr <= 4u && pg <= 4u && pb <= 4u) continue;
            int dx = dst_x + rx;
            if (dx < 0 || dx >= surf->w) continue;
            drow[dx] = px | 0xFF000000u;
        }
    }
}

static void hud_blit_slice_fit_box(arc_surface *surf, const arc_ui_art_slice *slice,
                                   int box_x, int box_y, int box_w, int box_h)
{
    if (!surf || !surf->px || !slice || !slice->px || slice->w <= 0 || slice->h <= 0) return;
    int dw = slice->w;
    int dh = slice->h;
    if (dw > box_w) {
        dh = (dh * box_w) / dw;
        dw = box_w;
    }
    if (dh > box_h) {
        dw = (dw * box_h) / dh;
        dh = box_h;
    }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int dx = box_x + (box_w - dw) / 2;
    int dy = box_y + (box_h - dh) / 2;
    if (dw == slice->w && dh == slice->h) {
        arc_ui_blit_slice(surf, slice, dx, dy);
    } else {
        arc_ui_blit_slice_rect(surf, slice, dx, dy, dw, dh);
    }
}

static const arc_ui_art_slice *hud_item_slice_for_name(const arc_ui_hud_skin *sk, const char *name)
{
    if (!sk || !name || !name[0]) return NULL;
    if ((strstr(name, "Coin") || strstr(name, "Gold")) && sk->item_coins.px) return &sk->item_coins;
    if (strstr(name, "Ring") || strstr(name, "ring"))       return &sk->item_ring;
    if (strstr(name, "Coat") || strstr(name, "Suit"))       return &sk->item_coat;
    if (strstr(name, "Jacket"))                             return sk->item_jacket.px ? &sk->item_jacket : &sk->item_leather;
    if (strstr(name, "Leather") || strstr(name, "Armor") ||
        strstr(name, "Chain") || strstr(name, "Plate") ||
        strstr(name, "Robe") || strstr(name, "Dress"))      return &sk->item_leather;
    if (strstr(name, "Boot") || strstr(name, "boot") ||
        strstr(name, "Shoe"))                               return &sk->item_boots;
    if (strstr(name, "Shield"))                             return sk->item_shield.px ? &sk->item_shield : &sk->item_leather;
    if (strstr(name, "Helm") || strstr(name, "Hat"))        return sk->item_helmet.px ? &sk->item_helmet : &sk->item_note;
    if (strstr(name, "Gauntlet") || strstr(name, "Glove"))  return sk->item_gauntlet.px ? &sk->item_gauntlet : &sk->item_leather;
    if (strstr(name, "Arrow") && sk->item_arrow.px)         return &sk->item_arrow;
    if (strstr(name, "Bullet") && sk->item_bullet.px)       return &sk->item_bullet;
    if (strstr(name, "Bow") && sk->item_bow.px)             return &sk->item_bow;
    if (strstr(name, "Axe") && sk->item_axe.px)             return &sk->item_axe;
    if (strstr(name, "Revolv") || strstr(name, "Pistol") ||
        strstr(name, "Gun") || strstr(name, "Rifle"))       return &sk->item_pistol;
    if (strstr(name, "Sword") || strstr(name, "Rapier") ||
        strstr(name, "Blade"))                              return &sk->item_sword;
    if (strstr(name, "Dagger") || strstr(name, "Knife"))    return &sk->item_dagger;
    if (strstr(name, "Lockpick") || strstr(name, "Key"))    return sk->item_lockpicks.px ? &sk->item_lockpicks : &sk->item_note;
    if (strstr(name, "Shovel"))                             return sk->item_shovel.px ? &sk->item_shovel : &sk->item_note;
    if (strstr(name, "Can"))                                return sk->item_can.px ? &sk->item_can : &sk->item_note;
    if (strstr(name, "Muffler"))                            return sk->item_muffler.px ? &sk->item_muffler : &sk->item_note;
    if (strstr(name, "Gear"))                               return sk->item_gears.px ? &sk->item_gears : &sk->item_note;
    if (strstr(name, "Spring"))                             return sk->item_spring.px ? &sk->item_spring : &sk->item_note;
    if (strstr(name, "Coal") || strstr(name, "Charcoal"))   return sk->item_coal.px ? &sk->item_coal : &sk->item_note;
    if (strstr(name, "Saltpeter"))                          return sk->item_saltpeter.px ? &sk->item_saltpeter : &sk->item_note;
    if (strstr(name, "Plate") || strstr(name, "Casing") ||
        strstr(name, "Blank"))                              return sk->item_plates.px ? &sk->item_plates : &sk->item_note;
    if (strstr(name, "Jar") || strstr(name, "Vial") ||
        strstr(name, "Fuel"))                               return sk->item_glassjar.px ? &sk->item_glassjar : &sk->item_restorer;
    if (strstr(name, "Part") || strstr(name, "Mach") ||
        strstr(name, "Metal"))                              return sk->item_parts.px ? &sk->item_parts
                                                                       : (sk->item_gears.px ? &sk->item_gears : &sk->item_note);
    if (strstr(name, "Salve") || strstr(name, "Heal") || strstr(name, "Water") || strstr(name, "Wine")) return &sk->item_salve;
    if (strstr(name, "Restor") || strstr(name, "Fatigue") || strstr(name, "Charge") || strstr(name, "Oil")) return &sk->item_restorer;
    if (strstr(name, "Ticket") || strstr(name, "Passport") || strstr(name, "Note") || strstr(name, "Journal")) return &sk->item_note;
    return &sk->item_note;
}

static const arc_ui_art_slice *hud_paper_slice_for_name(const arc_ui_hud_skin *sk,
                                                        const char *name,
                                                        const char *pc_race_bg)
{
    if (!sk || !name || !name[0]) return NULL;
    int is_small = (pc_race_bg &&
                    (strstr(pc_race_bg, "Halfling") || strstr(pc_race_bg, "Gnome") ||
                     strstr(pc_race_bg, "Dwarf")));
    if (strstr(name, "Coat") || strstr(name, "Suit") || strstr(name, "Smoking")) {
        if (is_small && sk->paper_suit_s.px) return &sk->paper_suit_s;
        if (sk->paper_suit.px) return &sk->paper_suit;
    }
    if ((strstr(name, "Jacket") || strstr(name, "Suede")) && sk->paper_jacket.px) return &sk->paper_jacket;
    if (strstr(name, "Chain") && sk->paper_chain.px)        return &sk->paper_chain;
    if (strstr(name, "Plate") && sk->paper_plate.px)        return &sk->paper_plate;
    if ((strstr(name, "Robe") || strstr(name, "Dress")) && sk->paper_robe.px) return &sk->paper_robe;
    if ((strstr(name, "Leather") || strstr(name, "Armor")) && sk->paper_leather.px) return &sk->paper_leather;
    if ((strstr(name, "Dagger") || strstr(name, "Knife")) && sk->paper_dagger.px) return &sk->paper_dagger;
    if ((strstr(name, "Two-Hand") || strstr(name, "Greatsword") ||
         strstr(name, "Claymore") || strstr(name, "Broadsword")) && sk->paper_2hsword.px) {
        return &sk->paper_2hsword;
    }
    if ((strstr(name, "Sword") || strstr(name, "Rapier") || strstr(name, "Blade")) && sk->paper_sword.px) {
        return &sk->paper_sword;
    }
    if ((strstr(name, "Revolv") || strstr(name, "Pistol") ||
         strstr(name, "Gun") || strstr(name, "Rifle")) && sk->paper_pistol.px) {
        return &sk->paper_pistol;
    }
    if (strstr(name, "Bow") && sk->paper_bow.px)            return &sk->paper_bow;
    if (strstr(name, "Axe") && sk->paper_axe.px)            return &sk->paper_axe;
    if (strstr(name, "Staff") && sk->paper_staff.px)        return &sk->paper_staff;
    if ((strstr(name, "Mace") || strstr(name, "Hammer")) && sk->paper_mace.px) return &sk->paper_mace;
    return hud_item_slice_for_name(sk, name);
}

static const arc_ui_art_slice *hud_inv_item_slice(const arc_ui_hud_skin *sk,
                                                  const arc_ui_hud_model *model,
                                                  int idx)
{
    if (!model || idx < 0 || idx >= 12) return NULL;
    if (model->inv_art[idx].px) return &model->inv_art[idx];
    return hud_item_slice_for_name(sk, model->inv_items[idx]);
}

static const arc_ui_art_slice *hud_barter_item_slice(const arc_ui_hud_skin *sk,
                                                     const arc_ui_hud_model *model,
                                                     int idx,
                                                     const char *bname)
{
    if (model && idx >= 0 && idx < ARC_UI_BARTER_ITEMS && model->barter_art[idx].px) {
        return &model->barter_art[idx];
    }
    return hud_item_slice_for_name(sk, bname);
}

static const arc_ui_art_slice *hud_loot_item_slice(const arc_ui_hud_skin *sk,
                                                   const arc_ui_hud_model *model,
                                                   int idx)
{
    if (!model || idx < 0 || idx >= 6) return NULL;
    if (model->loot_art[idx].px) return &model->loot_art[idx];
    return hud_item_slice_for_name(sk, model->loot_items[idx]);
}

static void hud_darken_rect_soft(arc_surface *surf, arc_rect r, int min_keep, int feather_px)
{
    if (!surf || !surf->px || r.w <= 0 || r.h <= 0) return;
    if (min_keep < 0) min_keep = 0;
    if (min_keep > 256) min_keep = 256;
    if (feather_px < 1) feather_px = 1;
    int x0 = r.x < 0 ? 0 : r.x;
    int y0 = r.y < 0 ? 0 : r.y;
    int x1 = (r.x + r.w > surf->w) ? surf->w : (r.x + r.w);
    int y1 = (r.y + r.h > surf->h) ? surf->h : (r.y + r.h);
    int rx1 = r.x + r.w - 1;
    int ry1 = r.y + r.h - 1;
    for (int y = y0; y < y1; y++) {
        int dy = y - r.y;
        int dyb = ry1 - y;
        if (dyb < dy) dy = dyb;
        uint32_t *row = surf->px + (size_t)y * (size_t)surf->w;
        for (int x = x0; x < x1; x++) {
            int dx = x - r.x;
            int dxb = rx1 - x;
            if (dxb < dx) dx = dxb;
            int d = (dx < dy) ? dx : dy;
            int keep = min_keep;
            if (d < feather_px) {
                keep = 256 - ((256 - min_keep) * (d + 1)) / (feather_px + 1);
            }
            uint32_t c = row[x];
            uint32_t cr = (((c >> 16) & 0xFFu) * (uint32_t)keep) >> 8;
            uint32_t cg = (((c >> 8) & 0xFFu) * (uint32_t)keep) >> 8;
            uint32_t cb = ((c & 0xFFu) * (uint32_t)keep) >> 8;
            row[x] = 0xFF000000u | (cr << 16) | (cg << 8) | cb;
        }
    }
}

static const arc_ui_font *hud_pick_dlg_font(const arc_ui_hud *hud)
{
    if (hud && hud->dlg_font && hud->dlg_font->art) return hud->dlg_font;
    return hud ? hud->font : NULL;
}

static void hud_draw_text_shadow_font(arc_ui_hud *hud, const arc_ui_font *font,
                                      arc_surface *surf, const char *text,
                                      int x, int y, uint32_t argb)
{
    if (!hud || !surf || !text || !text[0]) return;
    hud_draw_text_font(hud, font, surf, text, x + 1, y + 1, 0xFF000000u);
    hud_draw_text_font(hud, font, surf, text, x, y, argb);
}

int arc_ui_hud_draw_title_centered(arc_ui_hud *hud, arc_surface *surf,
                                   const char *text, int cx, int cy, uint32_t argb)
{
    if (!surf || !surf->px || !text) return ARC_UI_EINVAL;
    const arc_ui_font *tf = (hud && hud->title_font && hud->title_font->art)
                                ? hud->title_font : (hud ? hud->font : NULL);
    int tw = 0, th = 0;
    hud_measure_text_font(tf, text, &tw, &th);
    hud_draw_text_shadow_font(hud, tf, surf, text, cx - tw / 2, cy - th / 2, argb);
    return ARC_UI_OK;
}

static void hud_draw_text_shadow(arc_ui_hud *hud, arc_surface *surf,
                                 const char *text, int x, int y, uint32_t argb)
{
    hud_draw_text_shadow_font(hud, hud ? hud->font : NULL, surf, text, x, y, argb);
}

static void hud_draw_text_centered_shadow(arc_ui_hud *hud, arc_surface *surf,
                                          const char *text, int cx, int cy, uint32_t argb)
{
    if (!hud || !surf || !text || !text[0]) return;
    arc_ui_hud_draw_text_centered(hud, surf, text, cx + 1, cy + 1, 0xFF000000u);
    arc_ui_hud_draw_text_centered(hud, surf, text, cx, cy, argb);
}

static void hud_draw_text_wrapped_shadow_font(arc_ui_hud *hud, const arc_ui_font *font,
                                              arc_surface *surf, const char *text,
                                              int x, int y, int max_w, int line_h,
                                              int max_y, int skip_lines, uint32_t argb, int centered)
{
    if (!surf || !surf->px || !text) return;
    if (max_w <= 24) max_w = 240;
    if (line_h <= 0) line_h = 16;

    const char *p = text;
    int cur_y = y;
    int line_idx = 0;
    while (*p) {
        if (line_idx >= skip_lines && max_y > 0 && cur_y + line_h > max_y) break;
        while (*p == ' ') p++;
        if (!*p) break;
        if (*p == '\n') {
            p++;
            if (line_idx++ >= skip_lines) cur_y += line_h;
            continue;
        }
        int take = 0;
        int last_space = -1;
        char probe[160];
        while (p[take] && p[take] != '\n' && take < 150) {
            if (p[take] == ' ') last_space = take;
            probe[take] = p[take];
            probe[take + 1] = '\0';
            int pw = 0;
            hud_measure_text_font(font, probe, &pw, NULL);
            if (pw > max_w && take > 1) {
                break;
            }
            take++;
        }
        if (p[take] && p[take] != '\n' && p[take] != ' ' && last_space > 0) {
            take = last_space;
        }
        if (take <= 0) take = 1;
        if (take > 159) take = 159;
        if (line_idx++ >= skip_lines) {
            char line[160];
            memcpy(line, p, (size_t)take);
            line[take] = '\0';
            int line_x = x;
            if (centered) {
                int lw = 0;
                hud_measure_text_font(font, line, &lw, NULL);
                line_x -= lw / 2;
            }
            hud_draw_text_shadow_font(hud, font, surf, line, line_x, cur_y, argb);
            cur_y += line_h;
        }
        p += take;
        if (*p == '\n') p++;
    }
}

static void hud_dlg_reply_layout(const arc_ui_hud *hud,
                                 const arc_ui_hud_model *model,
                                 int surf_w, int surf_h,
                                 int out_y[ARC_HUD_MAX_REPLIES],
                                 int out_h[ARC_HUD_MAX_REPLIES],
                                 int *out_rx, int *out_rw,
                                 int *out_actual_rw, int *out_line_h,
                                 int *out_top_y, int *out_bot_y,
                                 int *out_vis_start, int *out_vis_end)
{
    for (int r = 0; r < ARC_HUD_MAX_REPLIES; r++) {
        out_y[r] = 0;
        out_h[r] = 0;
    }
    const arc_ui_font *df = hud_pick_dlg_font(hud);
    int fh = 12;
    hud_measure_text_font(df, "Ag", NULL, &fh);
    int line_h = (fh >= 16) ? (fh + 1) : 16;
    int gap = 4;

    int x_off = (surf_w - 800) / 2;
    if (x_off < 0) x_off = 0;
    int rx = x_off + 20;
    int rw = 580;
    if (rx + rw > surf_w - 24) rw = surf_w - 24 - rx;
    if (rw < 200) rw = 200;

    int max_reply_y = surf_h - 159;
    if (max_reply_y < line_h + 4) {
        max_reply_y = (surf_h > 4) ? (surf_h - 4) : surf_h;
    }
    int min_top_y = 140;
    if (min_top_y + line_h > max_reply_y) {
        min_top_y = max_reply_y - line_h;
        if (min_top_y < 8) min_top_y = 8;
    }
    int bot_y = max_reply_y - 14;
    if (bot_y < min_top_y + line_h) bot_y = max_reply_y;

    int nreplies = (model && model->reply_count > 0) ? (int)model->reply_count : 0;
    if (nreplies > ARC_HUD_MAX_REPLIES) nreplies = ARC_HUD_MAX_REPLIES;
    int raw_h[ARC_HUD_MAX_REPLIES];
    int tot_h = 0;
    int max_actual_w = 0;
    for (int r = 0; r < nreplies; r++) {
        const char *rt = (model->replies[r]) ? model->replies[r] : "";
        int lw = 0;
        int nl = hud_wrapped_line_count_font(df, rt, rw, &lw);
        if (nl < 1) nl = 1;
        if (lw > max_actual_w) max_actual_w = lw;
        raw_h[r] = nl * line_h;
        tot_h += raw_h[r] + (r > 0 ? gap : 0);
    }
    if (max_actual_w > rw) max_actual_w = rw;

    int top_y = bot_y;
    int vis_start = 0;
    int vis_end = 0;
    if (nreplies > 0 && tot_h <= bot_y - min_top_y) {
        top_y = bot_y - tot_h;
        int cur_y = top_y;
        for (int r = 0; r < nreplies; r++) {
            out_y[r] = cur_y;
            out_h[r] = raw_h[r];
            cur_y += raw_h[r] + gap;
        }
        vis_end = nreplies;
    } else if (nreplies > 0) {
        int cursor = model ? model->reply_cursor : 0;
        if (cursor < 0) cursor = 0;
        if (cursor >= nreplies) cursor = nreplies - 1;
        int avail_h = max_reply_y - min_top_y;
        if (avail_h < line_h) avail_h = line_h;
        while (vis_start < cursor) {
            int span = 0;
            for (int r = vis_start; r <= cursor; r++) {
                span += raw_h[r] + (r > vis_start ? gap : 0);
            }
            if (span <= avail_h) break;
            vis_start++;
        }
        top_y = min_top_y;
        int cur_y = top_y;
        vis_end = vis_start;
        for (int r = vis_start; r < nreplies; r++) {
            int rem = max_reply_y - cur_y;
            if (r > vis_start && rem < line_h) break;
            int clamped_h = raw_h[r];
            if (rem > 0 && clamped_h > rem) {
                int max_lines = rem / line_h;
                clamped_h = (max_lines >= 1) ? (max_lines * line_h) : rem;
            } else if (rem <= 0 && r == vis_start) {
                clamped_h = line_h;
            }
            out_y[r] = cur_y;
            out_h[r] = clamped_h;
            vis_end = r + 1;
            cur_y += clamped_h + gap;
            if (cur_y + line_h > max_reply_y) break;
        }
    }

    int vis_bot = (vis_end > vis_start)
                      ? (out_y[vis_end - 1] + out_h[vis_end - 1])
                      : top_y;
    if (out_rx) *out_rx = rx;
    if (out_rw) *out_rw = rw;
    if (out_actual_rw) *out_actual_rw = max_actual_w;
    if (out_line_h) *out_line_h = line_h;
    if (out_top_y) *out_top_y = top_y;
    if (out_bot_y) *out_bot_y = vis_bot;
    if (out_vis_start) *out_vis_start = vis_start;
    if (out_vis_end) *out_vis_end = vis_end;
}

typedef struct {
    const char *npc;
    int cx, ny, npc_max_w, actual_nw;
    int nlines, npc_lh, draw_npc_h;
    int vis_lines, hint_row, max_scroll;
} hud_dlg_npc_metrics;

static void hud_dlg_npc_layout(const arc_ui_hud *hud, const arc_ui_font *df,
                               const arc_ui_hud_model *model,
                               int surf_w, int surf_h,
                               int top_y, int has_replies, int row_lh,
                               hud_dlg_npc_metrics *out)
{
    (void)hud;
    int x_off = (surf_w - 800) / 2;
    if (x_off < 0) x_off = 0;
    const char *npc = (model && model->npc_text) ? model->npc_text : "(No speech)";
    int npc_max_w = 300;
    int cx = (model && model->dlg_npc_screen_x > 0) ? model->dlg_npc_screen_x : (x_off + 520);
    if (cx - npc_max_w / 2 < x_off + 40) cx = x_off + 40 + npc_max_w / 2;
    if (cx + npc_max_w / 2 > surf_w - 16) cx = surf_w - 16 - npc_max_w / 2;
    int actual_nw = 0;
    int nlines = hud_wrapped_line_count_font(df, npc, npc_max_w, &actual_nw);
    if (nlines < 1) nlines = 1;
    int npc_lh = row_lh;
    int npc_h = nlines * npc_lh;
    int ny = (model && model->dlg_npc_screen_y > 0)
                 ? (model->dlg_npc_screen_y - npc_h - 48)
                 : 110;
    if (ny + npc_h > top_y - 14) ny = top_y - npc_h - 14;
    if (ny < 48) ny = 48;
    int max_npc_y = has_replies ? (top_y - 12) : (surf_h - 165);
    if (max_npc_y < 48 + npc_lh) max_npc_y = 48 + npc_lh;
    int avail_npc_h = max_npc_y - ny;
    if (avail_npc_h < npc_lh) avail_npc_h = npc_lh;
    int draw_npc_h = npc_h;
    if (draw_npc_h > avail_npc_h) {
        int ml = avail_npc_h / npc_lh;
        draw_npc_h = (ml >= 1 ? ml : 1) * npc_lh;
    }
    int vis_lines = draw_npc_h / npc_lh;
    if (vis_lines < 1) vis_lines = 1;
    int hint_row = (nlines > vis_lines && vis_lines > 1) ? 1 : 0;
    if (hint_row) vis_lines--;
    int max_scroll = (nlines > vis_lines) ? (nlines - vis_lines) : 0;
    *out = (hud_dlg_npc_metrics){
        .npc = npc, .cx = cx, .ny = ny, .npc_max_w = npc_max_w, .actual_nw = actual_nw,
        .nlines = nlines, .npc_lh = npc_lh, .draw_npc_h = draw_npc_h,
        .vis_lines = vis_lines, .hint_row = hint_row, .max_scroll = max_scroll
    };
}

int arc_ui_hud_dlg_reply_hit(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                             int surf_w, int surf_h, int mx, int my)
{
    if (!hud || !model || model->story_mode != ARC_HUD_STORY_DIALOGUE ||
        model->barter_open || model->reply_count == 0) {
        return -1;
    }
    int nreplies = (int)model->reply_count;
    if (nreplies > ARC_HUD_MAX_REPLIES) nreplies = ARC_HUD_MAX_REPLIES;
    if (hud->skin == NULL) {
        arc_ui_resolved_elem dlg;
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_DIALOG_PANEL, &dlg) != ARC_UI_OK) {
            return -1;
        }
        if (mx < dlg.rect.x + 12 || mx >= dlg.rect.x + dlg.rect.w - 12) return -1;
        for (int r = 0; r < nreplies; r++) {
            int ry = dlg.rect.y + 92 + r * 22;
            if (my >= ry - 2 && my < ry + 16) {
                return r;
            }
        }
        return -1;
    }
    int max_reply_y = surf_h - 159;
    if (my >= max_reply_y) return -1;
    int row_y[ARC_HUD_MAX_REPLIES], row_h[ARC_HUD_MAX_REPLIES];
    int rx = 0, rw = 0, actual_rw = 0, row_lh = 16, top_y = 0, bot_y = 0;
    int vis_start = 0, vis_end = 0;
    hud_dlg_reply_layout(hud, model, surf_w, surf_h, row_y, row_h,
                         &rx, &rw, &actual_rw, &row_lh, &top_y, &bot_y,
                         &vis_start, &vis_end);
    if (mx < rx - 8 || mx > rx + rw + 8) return -1;
    for (int r = vis_start; r < vis_end; r++) {
        int y0 = row_y[r] - 2;
        int y1 = row_y[r] + row_h[r] + 2;
        if (y1 > max_reply_y) y1 = max_reply_y;
        if (my >= y0 && my < y1) {
            return r;
        }
    }
    return -1;
}

int arc_ui_hud_dlg_npc_max_scroll(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                                  int surf_w, int surf_h)
{
    if (!hud || !model || surf_w <= 0 || surf_h <= 0 ||
        model->story_mode != ARC_HUD_STORY_DIALOGUE || model->barter_open) {
        return 0;
    }
    int row_y[ARC_HUD_MAX_REPLIES], row_h[ARC_HUD_MAX_REPLIES];
    int row_lh, top_y, vis_start, vis_end;
    hud_dlg_reply_layout(hud, model, surf_w, surf_h, row_y, row_h,
                         NULL, NULL, NULL, &row_lh, &top_y, NULL,
                         &vis_start, &vis_end);
    hud_dlg_npc_metrics nm;
    hud_dlg_npc_layout(hud, hud_pick_dlg_font(hud), model, surf_w, surf_h,
                       top_y, (vis_end > vis_start), row_lh, &nm);
    return nm.max_scroll;
}

static arc_rect hud_inv_slot_rect(int x_off, int py, int idx, int has_coins)
{
    int slot = idx + (has_coins ? 1 : 0);
    int col = slot % 5;
    int row = slot / 5;
    return (arc_rect){ x_off + 368 + col * 64, py + 8 + row * 64, 64, 64 };
}

int arc_ui_hud_pack_grid_rects(const arc_ui_art_slice *const *slices, int count,
                                 int cols, int rows, int origin_x, int origin_y,
                                 int reserve_coins, arc_rect *out_rects)
{
    if (!out_rects || count <= 0 || cols <= 0 || rows <= 0) return 0;
    if (cols > 12) cols = 12;
    if (rows > 12) rows = 12;
    int reserved = (reserve_coins && cols >= 2 && rows >= 1) ? 2 : 0;
    int free_cells = cols * rows - reserved;
    int rem_items = 0;
    for (int i = 0; i < count; i++) {
        if (slices && slices[i]) rem_items++;
    }
    uint8_t occ[12][12];
    memset(occ, 0, sizeof occ);
    if (reserved) {
        occ[0][0] = 1;
        occ[0][1] = 1;
    }
    int max_cw = (cols < 4) ? cols : 4;
    int max_ch = (rows < 4) ? rows : 4;
    int placed = 0;
    for (int i = 0; i < count; i++) {
        out_rects[i] = (arc_rect){ 0, 0, 0, 0 };
        if (!slices || !slices[i]) continue;
        int cw = (slices[i]->w > 0) ? ((slices[i]->w + 31) / 32) : 1;
        int ch = (slices[i]->h > 0) ? ((slices[i]->h + 31) / 32) : 1;
        if (cw < 1) cw = 1;
        if (cw > max_cw) cw = max_cw;
        if (ch < 1) ch = 1;
        if (ch > max_ch) ch = max_ch;
        int ok = 0;
        for (int pass = 0; pass < 2 && !ok; pass++) {
            int try_w = (pass == 0) ? cw : 1;
            int try_h = (pass == 0) ? ch : 1;
            if (pass == 0 && (try_w * try_h > 1) &&
                (free_cells - try_w * try_h < rem_items - 1)) continue;
            for (int r = 0; r <= rows - try_h && !ok; r++) {
                for (int c = 0; c <= cols - try_w && !ok; c++) {
                    int free_blk = 1;
                    for (int dr = 0; dr < try_h && free_blk; dr++) {
                        for (int dc = 0; dc < try_w; dc++) {
                            if (occ[r + dr][c + dc]) { free_blk = 0; break; }
                        }
                    }
                    if (free_blk) {
                        for (int dr = 0; dr < try_h; dr++) {
                            for (int dc = 0; dc < try_w; dc++) {
                                occ[r + dr][c + dc] = 1;
                            }
                        }
                        out_rects[i] = (arc_rect){
                            origin_x + c * 32,
                            origin_y + r * 32,
                            try_w * 32,
                            try_h * 32
                        };
                        placed++;
                        ok = 1;
                        free_cells -= try_w * try_h;
                    }
                }
            }
        }
        rem_items--;
    }
    return placed;
}

static void hud_mark_equipped_inv_slots(const arc_ui_hud_model *model, uint8_t hidden[12])
{
    memset(hidden, 0, 12);
    if (!model) return;
    size_t icnt = model->inv_count > 12 ? 12 : model->inv_count;
    const char *eqs[9] = {
        model->eq_weapon, model->eq_armor, model->eq_boots,
        model->eq_ring,   model->eq_ring2, model->eq_helmet,
        model->eq_gauntlet, model->eq_shield, model->eq_neck
    };
    for (int e = 0; e < 9; e++) {
        if (!eqs[e] || !eqs[e][0]) continue;
        int matched = 0;
        for (size_t i = 0; i < icnt; i++) {
            if (!hidden[i] && model->inv_items[i] == eqs[e]) {
                hidden[i] = 1;
                matched = 1;
                break;
            }
        }
        if (!matched) {
            for (size_t i = 0; i < icnt; i++) {
                if (!hidden[i] && model->inv_items[i] &&
                    strcmp(model->inv_items[i], eqs[e]) == 0) {
                    hidden[i] = 1;
                    break;
                }
            }
        }
    }
}

static void hud_collect_backpack_rects(const arc_ui_hud_skin *sk,
                                       const arc_ui_hud_model *model,
                                       int x_off, int py,
                                       int hide_equipped,
                                       arc_rect out_rects[12],
                                       const arc_ui_art_slice *out_slices[12])
{
    static const arc_ui_art_slice k_unit_slice = { NULL, 32, 32 };
    uint8_t hidden[12];
    if (hide_equipped) {
        hud_mark_equipped_inv_slots(model, hidden);
    } else {
        memset(hidden, 0, sizeof hidden);
    }
    size_t icnt = model ? model->inv_count : 0;
    if (icnt > 12) icnt = 12;
    const arc_ui_art_slice *pack_in[12];
    for (size_t i = 0; i < icnt; i++) {
        out_slices[i] = NULL;
        pack_in[i] = NULL;
        if (!model->inv_items[i] || (hide_equipped && hidden[i])) continue;
        const arc_ui_art_slice *sl = hud_inv_item_slice(sk, model, (int)i);
        out_slices[i] = sl;
        pack_in[i] = (sl && sl->w > 0 && sl->h > 0) ? sl : &k_unit_slice;
    }
    int has_coins = (model && model->pc_gold > 0) ? 1 : 0;
    arc_ui_hud_pack_grid_rects(pack_in, (int)icnt, 10, 11,
                                x_off + 368, py + 8, has_coins, out_rects);
}

int arc_ui_hud_inv_slot_visible(const arc_ui_hud *hud, const arc_ui_hud_model *model, int idx)
{
    if (!model || idx < 0 || idx >= 12 || (size_t)idx >= model->inv_count ||
        !model->inv_items[idx]) {
        return 0;
    }
    arc_rect rects[12];
    const arc_ui_art_slice *slices[12];
    const arc_ui_hud_skin *sk = hud ? hud->skin : NULL;
    hud_collect_backpack_rects(sk, model, 0, 0, 1, rects, slices);
    return (rects[idx].w > 0 && rects[idx].h > 0) ? 1 : 0;
}

static void hud_collect_barter_rects(const arc_ui_hud_skin *sk,
                                     const arc_ui_hud_model *model,
                                     int x_off, int py,
                                     int bcnt,
                                     arc_rect out_rects[ARC_UI_BARTER_ITEMS],
                                     const arc_ui_art_slice *out_slices[ARC_UI_BARTER_ITEMS])
{
    static const arc_ui_art_slice k_unit_slice = { NULL, 32, 32 };
    const arc_ui_art_slice *pack_in[ARC_UI_BARTER_ITEMS];
    if (bcnt < 0) bcnt = 0;
    if (bcnt > ARC_UI_BARTER_ITEMS) bcnt = ARC_UI_BARTER_ITEMS;
    for (int i = 0; i < bcnt; i++) {
        const char *bname = (model && model->barter_count > 0 && model->barter_items[i])
                                ? model->barter_items[i]
                                : arc_ui_barter_catalog[i].name;
        const arc_ui_art_slice *sl = hud_barter_item_slice(sk, model, i, bname);
        out_slices[i] = sl;
        pack_in[i] = (sl && sl->w > 0 && sl->h > 0) ? sl : &k_unit_slice;
    }
    arc_ui_hud_pack_grid_rects(pack_in, bcnt, 9, 6,
                                x_off + 18, py + 174, 0, out_rects);
}

int arc_ui_hud_inv_grid_hit(int surf_w, int mx, int my, size_t inv_count, int has_coins)
{
    int x_off = (surf_w - 800) / 2;
    if (x_off < 0) x_off = 0;
    int py = 41;
    size_t cnt = inv_count > 12 ? 12 : inv_count;
    for (size_t i = 0; i < cnt; i++) {
        arc_rect r = hud_inv_slot_rect(x_off, py, (int)i, has_coins);
        if (mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) {
            return (int)i;
        }
    }
    return -1;
}

int arc_ui_hud_inv_grid_hit_model(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                                  int surf_w, int mx, int my, int hide_equipped)
{
    if (!model) return -1;
    const arc_ui_hud_skin *sk = hud ? hud->skin : NULL;
    int x_off = (surf_w - 800) / 2;
    if (x_off < 0) x_off = 0;
    int py = 41;
    arc_rect rects[12];
    const arc_ui_art_slice *slices[12];
    hud_collect_backpack_rects(sk, model, x_off, py, hide_equipped, rects, slices);
    size_t cnt = model->inv_count > 12 ? 12 : model->inv_count;
    for (size_t i = 0; i < cnt; i++) {
        if (rects[i].w > 0 && rects[i].h > 0 &&
            mx >= rects[i].x && mx < rects[i].x + rects[i].w &&
            my >= rects[i].y && my < rects[i].y + rects[i].h) {
            return (int)i;
        }
    }
    return -1;
}

static arc_rect hud_barter_slot_rect(int x_off, int py, int idx)
{
    int col = idx % 5;
    int row = idx / 5;
    return (arc_rect){ x_off + 18 + col * 64, py + 174 + row * 64, 64, 64 };
}

int arc_ui_hud_barter_grid_hit(int surf_w, int mx, int my, size_t barter_count)
{
    int x_off = (surf_w - 800) / 2;
    if (x_off < 0) x_off = 0;
    int py = 41;
    size_t cnt = barter_count > ARC_UI_BARTER_ITEMS ? ARC_UI_BARTER_ITEMS : barter_count;
    for (size_t i = 0; i < cnt; i++) {
        arc_rect r = hud_barter_slot_rect(x_off, py, (int)i);
        if (mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) {
            return (int)i;
        }
    }
    return -1;
}

int arc_ui_hud_barter_grid_hit_model(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                                     int surf_w, int mx, int my)
{
    const arc_ui_hud_skin *sk = hud ? hud->skin : NULL;
    int x_off = (surf_w - 800) / 2;
    if (x_off < 0) x_off = 0;
    int py = 41;
    int bcnt = (model && model->barter_count > 0 && model->barter_count <= ARC_UI_BARTER_ITEMS)
                   ? (int)model->barter_count : ARC_UI_BARTER_ITEMS;
    arc_rect rects[ARC_UI_BARTER_ITEMS];
    const arc_ui_art_slice *slices[ARC_UI_BARTER_ITEMS];
    hud_collect_barter_rects(sk, model, x_off, py, bcnt, rects, slices);
    for (int i = 0; i < bcnt; i++) {
        if (rects[i].w > 0 && rects[i].h > 0 &&
            mx >= rects[i].x && mx < rects[i].x + rects[i].w &&
            my >= rects[i].y && my < rects[i].y + rects[i].h) {
            return i;
        }
    }
    return -1;
}

static arc_rect hud_pdoll_slot_rect(int x_off, int py, int slot)
{
    int gx = x_off + 20;
    int gy = py + 110;
    static const int k_slot_geom[9][4] = {
        {   0,  64,  96, 128 }, /* 0: weapon */
        {  96,  64, 128, 160 }, /* 1: armor */
        { 128, 224,  64,  64 }, /* 2: boots */
        { 224,   0,  32,  32 }, /* 3: ring 1 */
        { 256,   0,  32,  32 }, /* 4: ring 2 */
        { 128,   0,  64,  64 }, /* 5: helmet */
        {  32,   0,  64,  64 }, /* 6: gauntlet */
        { 224,  64,  96, 128 }, /* 7: shield */
        { 224,  32,  64,  32 }  /* 8: neck / medallion */
    };
    if (slot < 0 || slot >= 9) return (arc_rect){ 0, 0, 0, 0 };
    return (arc_rect){
        gx + k_slot_geom[slot][0],
        gy + k_slot_geom[slot][1],
        k_slot_geom[slot][2],
        k_slot_geom[slot][3]
    };
}

int arc_ui_hud_pdoll_slot_hit(int surf_w, int mx, int my)
{
    int x_off = (surf_w - 800) / 2;
    if (x_off < 0) x_off = 0;
    int py = 41;
    for (int s = 0; s < 9; s++) {
        arc_rect r = hud_pdoll_slot_rect(x_off, py, s);
        if (mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h) {
            return s;
        }
    }
    return -1;
}

static void hud_render_backpack_grid(arc_ui_hud *hud, arc_surface *surf,
                                     const arc_ui_hud_skin *sk,
                                     const arc_ui_hud_model *model,
                                     int x_off, int py, int show_cursor)
{
    int has_coins = (model && model->pc_gold > 0) ? 1 : 0;
    if (has_coins && sk->item_coins.px) {
        hud_blit_slice_fit_box(surf, &sk->item_coins, x_off + 368, py + 8, 64, 32);
    }
    size_t icnt = model ? model->inv_count : 0;
    if (icnt > 12) icnt = 12;
    int icur = model ? model->inv_cursor : -1;
    arc_rect rects[12];
    const arc_ui_art_slice *slices[12];
    hud_collect_backpack_rects(sk, model, x_off, py, 1, rects, slices);
    for (size_t i = 0; i < icnt; i++) {
        if (rects[i].w <= 0 || rects[i].h <= 0) continue;
        if (slices[i] && slices[i]->px) {
            hud_blit_slice_fit_box(surf, slices[i], rects[i].x, rects[i].y, rects[i].w, rects[i].h);
        }
        if (show_cursor && icur >= 0 && (size_t)icur < icnt && (int)i == icur) {
            arc_surface_fill_rect(surf, (arc_rect){ rects[i].x + 1, rects[i].y + 1, rects[i].w - 2, 1 }, 0xFFFFD866u);
            arc_surface_fill_rect(surf, (arc_rect){ rects[i].x + 1, rects[i].y + rects[i].h - 2, rects[i].w - 2, 1 }, 0xFFFFD866u);
            arc_surface_fill_rect(surf, (arc_rect){ rects[i].x + 1, rects[i].y + 1, 1, rects[i].h - 2 }, 0xFFFFD866u);
            arc_surface_fill_rect(surf, (arc_rect){ rects[i].x + rects[i].w - 2, rects[i].y + 1, 1, rects[i].h - 2 }, 0xFFFFD866u);
        }
    }
    (void)hud;
}

int arc_ui_hud_init(arc_ui_hud *hud, int surface_w, int surface_h, int compact_ui)
{
    if (!hud) return ARC_UI_EINVAL;
    memset(hud, 0, sizeof *hud);
    arc_ui_cfg cfg = arc_ui_cfg_default();
    cfg.surface_w = surface_w > 0 ? surface_w : ARC_UI_WIDESCREEN_W;
    cfg.surface_h = surface_h > 0 ? surface_h : ARC_UI_WIDESCREEN_H;
    cfg.compact_ui = compact_ui ? 1 : 0;
    hud->font = NULL;
    hud->skin = NULL;
    hud->story_mode = ARC_HUD_STORY_NONE;
    hud->coop_active = 0;
    return arc_ui_init(&hud->layout, &cfg, arc_ui_hud_default_elems, arc_ui_hud_default_elem_count);
}

void arc_ui_hud_set_font(arc_ui_hud *hud, const arc_ui_font *font)
{
    if (hud) {
        hud->font = font;
    }
}

void arc_ui_hud_set_dlg_font(arc_ui_hud *hud, const arc_ui_font *font)
{
    if (hud) {
        hud->dlg_font = font;
    }
}

void arc_ui_hud_set_title_font(arc_ui_hud *hud, const arc_ui_font *font)
{
    if (hud) {
        hud->title_font = font;
    }
}

void arc_ui_hud_set_skin(arc_ui_hud *hud, const arc_ui_hud_skin *skin)
{
    if (hud) {
        hud->skin = skin;
    }
}

int arc_ui_hud_key(arc_ui_hud *hud, int player, uint16_t key_code)
{
    if (!hud) return ARC_UI_EINVAL;
    if (player != ARC_COOP_OWNER_P1 && player != ARC_COOP_OWNER_P2) {
        player = ARC_COOP_OWNER_P1;
    }

    if (key_code == ARC_KEY_F10) {
        if (player == ARC_COOP_OWNER_P1) {
            return arc_ui_toggle_compact(&hud->layout);
        }
        return ARC_UI_OK;
    }

    if (key_code == ARC_KEY_I) {
        if (hud->layout.story_open) {
            if (player == ARC_COOP_OWNER_P2) {
                hud->layout.p2_story_denied++;
            }
            return ARC_UI_EDENIED;
        }
        if (hud->layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY &&
            hud->layout.overlay_owner == player) {
            return arc_ui_close_personal_overlay(&hud->layout, player);
        }
        return arc_ui_open_personal_overlay(&hud->layout, player, ARC_UI_OVERLAY_INVENTORY);
    }

    if (key_code == ARC_KEY_C) {
        if (hud->layout.story_open) {
            if (player == ARC_COOP_OWNER_P2) {
                hud->layout.p2_story_denied++;
            }
            return ARC_UI_EDENIED;
        }
        if (hud->layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER &&
            hud->layout.overlay_owner == player) {
            return arc_ui_close_personal_overlay(&hud->layout, player);
        }
        return arc_ui_open_personal_overlay(&hud->layout, player, ARC_UI_OVERLAY_CHARACTER);
    }

    if (key_code == ARC_KEY_L) {
        if (player == ARC_COOP_OWNER_P2) {
            hud->layout.p2_story_denied++;
            return ARC_UI_EDENIED;
        }
        if (hud->layout.story_open && hud->story_mode == ARC_HUD_STORY_LOGBOOK) {
            hud->story_mode = ARC_HUD_STORY_NONE;
            return arc_ui_close_story_ui(&hud->layout, player);
        }
        int rc = arc_ui_open_story_ui(&hud->layout, player, ARC_COOP_CAT_QUEST);
        if (rc == ARC_UI_OK) {
            hud->story_mode = ARC_HUD_STORY_LOGBOOK;
        }
        return rc;
    }

    if (key_code == ARC_KEY_ESC) {
        if (hud->layout.story_open) {
            int rc = arc_ui_close_story_ui(&hud->layout, player);
            if (rc == ARC_UI_OK) {
                hud->story_mode = ARC_HUD_STORY_NONE;
            }
            return rc;
        }
        if (hud->layout.overlay_kind != ARC_UI_OVERLAY_NONE) {
            return arc_ui_close_personal_overlay(&hud->layout, player);
        }
        return ARC_UI_OK;
    }

    return ARC_UI_OK;
}

int arc_ui_hud_cmd(arc_ui_hud *hud, int player, uint16_t cmd)
{
    if (!hud) return ARC_UI_EINVAL;
    switch (cmd) {
    case ARC_CMD_INVENTORY:
        return arc_ui_hud_key(hud, player, ARC_KEY_I);
    case ARC_CMD_CHARACTER:
        return arc_ui_hud_key(hud, player, ARC_KEY_C);
    case ARC_CMD_JOURNAL:
    case ARC_CMD_LOGBOOK:
    case ARC_CMD_MAP:
        return arc_ui_hud_key(hud, player, ARC_KEY_L);
    case ARC_CMD_OPTIONS:
        return arc_ui_hud_key(hud, player, ARC_KEY_F10);
    case ARC_CMD_ESC:
        return arc_ui_hud_key(hud, player, ARC_KEY_ESC);
    default:
        return 0;
    }
}

static int is_elem_visible(const arc_ui_hud *hud, int32_t id)
{
    arc_hud_story_mode sm = hud->story_mode;
    if (hud->layout.story_open && sm == ARC_HUD_STORY_NONE) {
        sm = ARC_HUD_STORY_DIALOGUE;
    }
    switch (id) {
    case ARC_HUD_ELEM_BAR:
        return (hud->layout.cfg.compact_ui == 0);
    case ARC_HUD_ELEM_COMPACT_BADGE_L:
    case ARC_HUD_ELEM_COMPACT_BADGE_R:
        return (hud->layout.cfg.compact_ui != 0);
    case ARC_HUD_ELEM_COOP_P2:
        return (hud->coop_active != 0);
    case ARC_HUD_ELEM_DIALOG_PANEL:
        return (hud->layout.story_open && sm == ARC_HUD_STORY_DIALOGUE);
    case ARC_HUD_ELEM_LOGBOOK_PANEL:
        return (hud->layout.story_open && sm == ARC_HUD_STORY_LOGBOOK);
    case ARC_HUD_ELEM_PERSONAL_PANEL:
        return (hud->layout.overlay_kind != ARC_UI_OVERLAY_NONE);
    default:
        return 0;
    }
}

int arc_ui_hud_click(arc_ui_hud *hud, int out_w, int out_h,
                     int cursor_x, int cursor_y, int player,
                     int *consumed_out)
{
    if (!hud || !consumed_out) return ARC_UI_EINVAL;
    *consumed_out = 0;

    int rc = arc_ui_layout_frame(&hud->layout);
    if (rc != ARC_UI_OK) return rc;

    int ix = 0, iy = 0;
    if (!arc_ui_device_to_internal(hud->layout.cfg.surface_w, hud->layout.cfg.surface_h,
                                   out_w, out_h, cursor_x, cursor_y, &ix, &iy)) {
        *consumed_out = 0;
        return ARC_UI_ENOENT;
    }

    /* Modal story UI blocks ALL P2 clicks (both on panel and in covered world) */
    if (hud->layout.story_open && player == ARC_COOP_OWNER_P2) {
        hud->layout.p2_story_denied++;
        *consumed_out = 1;
        return ARC_UI_EDENIED;
    }

    /* Find highest z_order resolved element containing (ix, iy) AMONG VISIBLE ELEMENTS ONLY */
    arc_ui_resolved_elem best;
    int found = 0;
    memset(&best, 0, sizeof best);

    for (size_t i = 0; i < hud->layout.resolved_count; i++) {
        const arc_ui_resolved_elem *e = &hud->layout.resolved[i];
        if (e->rect.w <= 0 || e->rect.h <= 0) continue;
        if (!is_elem_visible(hud, e->id)) continue;

        int64_t x0 = (int64_t)e->rect.x;
        int64_t y0 = (int64_t)e->rect.y;
        int64_t x1 = x0 + (int64_t)e->rect.w;
        int64_t y1 = y0 + (int64_t)e->rect.h;

        if ((int64_t)ix >= x0 && (int64_t)ix < x1 &&
            (int64_t)iy >= y0 && (int64_t)iy < y1) {
            if (!found || e->z_order >= best.z_order) {
                best = *e;
                found = 1;
            }
        }
    }

    if (!found) {
        *consumed_out = 0;
        return ARC_UI_ENOENT;
    }

    /* Co-op permissions on the visible hit element */
    if (best.role == ARC_UI_ROLE_STORY_UI) {
        if (player == ARC_COOP_OWNER_P2) {
            hud->layout.p2_story_denied++;
            *consumed_out = 1;
            return ARC_UI_EDENIED;
        }
    } else if (best.role == ARC_UI_ROLE_PERSONAL_OVERLAY) {
        if (hud->layout.overlay_owner != 0 && player != hud->layout.overlay_owner) {
            *consumed_out = 1;
            return ARC_UI_EDENIED;
        }
    }

    *consumed_out = 1;
    return ARC_UI_OK;
}

void arc_ui_hud_render_char_editor(arc_ui_hud *hud, arc_surface *surf,
                                   const arc_ui_hud_model *model,
                                   int x_off, int py)
{
    if (!hud || !surf || !surf->px || !hud->skin) return;
    const arc_ui_hud_skin *sk = hud->skin;

    arc_rect bg = { x_off, py, 800, 400 };
    arc_surface_fill_rect(surf, bg, 0xFF141210);
    if (sk->char_maint.px) {
        arc_ui_blit_slice(surf, &sk->char_maint, x_off, py);
    }

    int hp = model ? model->hp : 36;
    int max_hp = (model && model->max_hp > 0) ? model->max_hp : 36;
    int ft = model ? model->fatigue : 36;
    int max_ft = (model && model->max_fatigue > 0) ? model->max_fatigue : 36;

    /* 1. Top Avatar Portrait (x=x_off+130..198) + 2-Column Name/Stats Plaque (x=x_off+204..470, y=py+16..84) */
    const char *pname = (model && model->pc_name && model->pc_name[0]) ? model->pc_name : "Living One";
    const char *prace = (model && model->pc_race_bg && model->pc_race_bg[0]) ? model->pc_race_bg : "Human";
    int lvl = (model && model->pc_level > 0) ? model->pc_level : 1;
    int cp = model ? model->pc_char_points : 5;
    int cur_xp = model ? model->pc_xp : 0;
    int next_xp = (model && model->pc_next_xp > 0) ? model->pc_next_xp : 2100;
    int rem_xp = (next_xp > cur_xp) ? (next_xp - cur_xp) : 0;

    if (sk->pc_portrait.px) {
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 130, py + 16, 68, 68 }, 0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 131, py + 17, 66, 66 }, 0xFF0E0C0Au);
        arc_ui_blit_slice_rect(surf, &sk->pc_portrait, x_off + 132, py + 18, 64, 64);
    }

    char short_name[28];
    snprintf(short_name, sizeof short_name, "%.25s", pname);
    arc_ui_hud_draw_text(hud, surf, short_name, x_off + 206, py + 17, 0xFFFFD866u);

    const char *gender_str = "Male";
    const char *race_src = prace;
    if (strncmp(prace, "Female ", 7) == 0) {
        gender_str = "Female";
        race_src = prace + 7;
    } else if (strncmp(prace, "Male ", 5) == 0) {
        gender_str = "Male";
        race_src = prace + 5;
    }
    char race_str[20];
    size_t rlen = 0;
    while (race_src[rlen] && !(race_src[rlen] == ' ' && race_src[rlen + 1] == '-') &&
           rlen + 1 < sizeof race_str) {
        race_str[rlen] = race_src[rlen];
        rlen++;
    }
    race_str[rlen] = '\0';
    if (!race_str[0]) snprintf(race_str, sizeof race_str, "Human");

    char lbl_lv[32], lbl_cp[32], lbl_nx[32], lbl_rc[32], lbl_gn[32], lbl_gd[32];
    snprintf(lbl_lv, sizeof lbl_lv, "Level: %d", lvl);
    snprintf(lbl_cp, sizeof lbl_cp, "Points: %d", cp);
    snprintf(lbl_nx, sizeof lbl_nx, "XP Next: %d", rem_xp);
    snprintf(lbl_rc, sizeof lbl_rc, "Race: %s", race_str);
    snprintf(lbl_gn, sizeof lbl_gn, "Gender: %s", gender_str);
    snprintf(lbl_gd, sizeof lbl_gd, "Coins: %d", model ? model->pc_gold : 200);

    arc_ui_hud_draw_text(hud, surf, lbl_lv, x_off + 206, py + 35, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, lbl_cp, x_off + 206, py + 51,
                         (cp > 0) ? 0xFF80FF80u : 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, lbl_nx, x_off + 206, py + 67, 0xFFE8DCC0u);

    arc_ui_hud_draw_text(hud, surf, lbl_rc, x_off + 340, py + 35, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, lbl_gn, x_off + 340, py + 51, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, lbl_gd, x_off + 340, py + 67, 0xFFFFD866u);

    /* 2. Top-Right 3 Tab Buttons (39x39 at x = 525, 594, 663, y = py + 11) + Level/CP badge at x = 746 */
    int ctab = model ? model->char_tab : 0;
    if (ctab < 0 || ctab > 2) ctab = 0;
    if (sk->skills_btn.px) arc_ui_blit_slice(surf, &sk->skills_btn, x_off + 525, py + 11);
    if (sk->schem_btn.px)  arc_ui_blit_slice(surf, &sk->schem_btn,  x_off + 594, py + 11);
    if (sk->spells_btn.px) arc_ui_blit_slice(surf, &sk->spells_btn, x_off + 663, py + 11);
    int tab_x = x_off + 525 + ctab * 69;
    arc_surface_fill_rect(surf, (arc_rect){ tab_x + 4, py + 52, 31, 2 }, 0xFFFFD866u);
    if (sk->done_big.px) {
        arc_ui_blit_slice(surf, &sk->done_big, x_off + 744, py + 13);
    } else {
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 744, py + 13, 38, 38 }, 0xFF282016u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 744, py + 13, 38, 1 }, 0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 744, py + 50, 38, 1 }, 0xFF8A7040u);
        char lv_badge[16];
        snprintf(lv_badge, sizeof lv_badge, "LV%d", lvl);
        arc_ui_hud_draw_text_centered(hud, surf, lv_badge, x_off + 763, py + 32, 0xFFFFD866u);
    }

    /* 3. E&G Alignment Needle + Magick/Tech Thermometer Needle */
    {
        int aln_n = model ? model->pc_alignment : 0;
        if (aln_n < -100) aln_n = -100;
        if (aln_n > 100)  aln_n = 100;
        int a_idx = ((aln_n + 100) * 20 + 100) / 200;
        if (a_idx < 0) a_idx = 0;
        if (a_idx > 20) a_idx = 20;
        if (sk->align_frames[a_idx].px) {
            arc_ui_blit_slice(surf, &sk->align_frames[a_idx],
                              x_off + 57 - sk->align_frames[a_idx].w / 2,
                              py + 150 - sk->align_frames[a_idx].h / 2);
        } else if (sk->align_needle.px) {
            int dy_n = -(aln_n * 12) / 100;
            arc_ui_blit_slice(surf, &sk->align_needle,
                              x_off + 57 - sk->align_needle.w / 2,
                              py + 150 + dy_n - sk->align_needle.h / 2);
        }
    }
    if (sk->mt_apt_needle.px) {
        int apt = model ? model->pc_aptitude : 0;
        if (apt < -100) apt = -100;
        if (apt > 100)  apt = 100;
        int ny = py + 212 + (apt * 90) / 100;
        arc_ui_blit_slice(surf, &sk->mt_apt_needle,
                          x_off + 754, ny - sk->mt_apt_needle.h / 2);
    }
    int aln = model ? model->pc_alignment : 0;
    char al_str[16];
    snprintf(al_str, sizeof al_str, "%d", aln);
    arc_ui_hud_draw_text_centered(hud, surf, al_str, x_off + 57, py + 207,
                                  (aln >= 20) ? 0xFF80FF80u
                                  : ((aln <= -20) ? 0xFFFF8080u : 0xFFE0D4B8u));

    /* 4. 8 Primary Attributes (ST, CN, DX, BE at cx=207; IN, WP, PE, CH at cx=350; 40px stride) */
    const int def_stats[8] = { 8, 8, 8, 8, 8, 8, 8, 8 };
    const int *st = (model && model->pc_stats[0] > 0) ? model->pc_stats : def_stats;
    int ccur = model ? model->char_cursor : 0;
    for (int r = 0; r < 4; r++) {
        int cy = py + 125 + r * 40;
        char s_l[16], s_r[16];
        snprintf(s_l, sizeof s_l, "%d", st[r]);
        snprintf(s_r, sizeof s_r, "%d", st[r + 4]);

        if (ccur == r) {
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 196, cy + 5, 22, 2 }, 0xFFFFD866u);
        }
        if (ccur == r + 4) {
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 339, cy + 5, 22, 2 }, 0xFFFFD866u);
        }

        arc_ui_hud_draw_text_centered(hud, surf, s_l, x_off + 207, cy - 1,
                                      (ccur == r) ? 0xFFFFEA80u : 0xFFFFFFFFu);
        arc_ui_hud_draw_text_centered(hud, surf, s_r, x_off + 350, cy - 1,
                                      (ccur == r + 4) ? 0xFFFFEA80u : 0xFFFFFFFFu);

        if (sk->char_minus.px) {
            arc_ui_blit_slice(surf, &sk->char_minus, x_off + 165, cy - 9);
            arc_ui_blit_slice(surf, &sk->char_minus, x_off + 308, cy - 9);
        }
        if (sk->char_plus.px) {
            arc_ui_blit_slice(surf, &sk->char_plus, x_off + 231, cy - 9);
            arc_ui_blit_slice(surf, &sk->char_plus, x_off + 374, cy - 9);
        }
    }

    /* 5. HP & Fatigue Readout inside Red Heart (cx = 448, cy = 153) & Blue Cross (cx = 448, cy = 221) */
    char hp_b[24], ft_b[24];
    snprintf(hp_b, sizeof hp_b, "%d", max_hp);
    snprintf(ft_b, sizeof ft_b, "%d", max_ft);
    if (ccur == 12) {
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 437, py + 159, 22, 2 }, 0xFFFFD866u);
    }
    if (ccur == 13) {
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 437, py + 227, 22, 2 }, 0xFFFFD866u);
    }
    arc_ui_hud_draw_text_centered(hud, surf, hp_b, x_off + 448, py + 153,
                                  (ccur == 12) ? 0xFFFFEA80u : 0xFFFFFFFFu);
    arc_ui_hud_draw_text_centered(hud, surf, ft_b, x_off + 448, py + 221,
                                  (ccur == 13) ? 0xFFFFEA80u : 0xFFFFFFFFu);
    if (sk->char_htft_minus.px) {
        arc_ui_blit_slice(surf, &sk->char_htft_minus, x_off + 408, py + 143);
        arc_ui_blit_slice(surf, &sk->char_htft_minus, x_off + 408, py + 211);
    } else if (sk->char_minus.px) {
        arc_ui_blit_slice(surf, &sk->char_minus, x_off + 409, py + 145);
        arc_ui_blit_slice(surf, &sk->char_minus, x_off + 409, py + 213);
    }
    if (sk->char_htft_plus.px) {
        arc_ui_blit_slice(surf, &sk->char_htft_plus, x_off + 470, py + 143);
        arc_ui_blit_slice(surf, &sk->char_htft_plus, x_off + 470, py + 211);
    } else if (sk->char_plus.px) {
        arc_ui_blit_slice(surf, &sk->char_plus, x_off + 468, py + 145);
        arc_ui_blit_slice(surf, &sk->char_plus, x_off + 468, py + 213);
    }

    /* 6. Bottom-Left Split Plaque (Left: x=36..304 Derived Stats, Right: x=314..468 Resistance) */

    int st_val = st[0];
    int cn_val = st[1];
    int dx_val = st[2];
    int be_val = st[3];
    int ch_val = st[7];
    int mwt_v  = (model && model->pc_max_wt > 0) ? model->pc_max_wt : hud_arcanum_capacity(st_val);
    int dmg_b  = (st_val >= 10) ? ((st_val - 10) / 2) : -((11 - st_val) / 2);
    int ac_adj = (dx_val - 10) + ((model && model->pc_ac > 0) ? model->pc_ac : 0);
    int spd_v  = (model && model->pc_speed > 0) ? model->pc_speed : dx_val;
    int heal_r = (cn_val + 1) / 3;
    if (heal_r < 1) heal_r = 1;
    int pois_r = cn_val;
    int rmod_v = ((be_val - 10) * 2) + ((ch_val - 10) * 2) + ((ch_val < 10) ? 1 : 0);
    int flw_v  = ch_val / 4;
    if (flw_v < 1) flw_v = 1;
    int dr_v   = model ? model->pc_dr[0] : 0;
    int fr_v   = model ? model->pc_dr[1] : 0;
    int er_v   = model ? model->pc_dr[2] : 0;
    int mr_v   = model ? model->pc_dr[4] : 0;
    int pois_pct = (cn_val > 4) ? ((cn_val - 4) * 5) : 0;
    int pr_v   = pois_pct + (model ? model->pc_dr[3] : 0);
    if (pr_v > 95) pr_v = 95;

    char dl1[48], dl2[48], dl3[48], dl4[48];
    snprintf(dl1, sizeof dl1, "Carry Wt: %d  Heal: %d", mwt_v, heal_r);
    snprintf(dl2, sizeof dl2, "Dmg Bonus: %d   Pois: %d", dmg_b, pois_r);
    snprintf(dl3, sizeof dl3, "AC Adj: %d      React: %d", ac_adj, rmod_v);
    snprintf(dl4, sizeof dl4, "Speed: %d      Flwrs: %d", spd_v, flw_v);
    arc_ui_hud_draw_text_centered(hud, surf, "Derived Stats", x_off + 170, py + 303, 0xFFFFD866u);
    arc_ui_hud_draw_text(hud, surf, dl1, x_off + 44, py + 317, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, dl2, x_off + 44, py + 332, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, dl3, x_off + 44, py + 347, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, dl4, x_off + 44, py + 362, 0xFFC8B898u);

    char rl1[48], rl2[48], rl3[48];
    snprintf(rl1, sizeof rl1, "Dmg:%d  Mag:%d", dr_v, mr_v);
    snprintf(rl2, sizeof rl2, "Fire:%d Elec:%d", fr_v, er_v);
    snprintf(rl3, sizeof rl3, "Poison: %d", pr_v);
    arc_ui_hud_draw_text_centered(hud, surf, "Resistance", x_off + 391, py + 303, 0xFFFFD866u);
    arc_ui_hud_draw_text(hud, surf, rl1, x_off + 322, py + 322, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, rl2, x_off + 322, py + 340, 0xFFE8DCC0u);
    arc_ui_hud_draw_text(hud, surf, rl3, x_off + 322, py + 358, 0xFFC8B898u);
    (void)hp; (void)ft;

    /* 7. Right Subwindow (235x325 at x = x_off + 502, y = py + 64) */
    int sw_x = x_off + 502;
    int sw_y = py + 64;
    if (ctab == 0 && sk->skills_win.px) {
        arc_ui_blit_slice(surf, &sk->skills_win, sw_x, sw_y);
        int sub = model ? model->skill_subtab : 0;
        if (sub < 0 || sub > 3) sub = 0;
        static const char * const k_sub_short[4] = { "CBT", "THF", "SOC", "TCH" };
        const int sub_x[4]  = { 21, 76, 131, 185 };
        const int sub_cx[4] = { 37, 92, 147, 201 };
        for (int b = 0; b < 4; b++) {
            if (sk->sk_sub_btn[b].px) {
                arc_ui_blit_slice(surf, &sk->sk_sub_btn[b], sw_x + sub_x[b], sw_y + 17);
            } else {
                arc_ui_hud_draw_text_centered(hud, surf, k_sub_short[b],
                                              sw_x + sub_cx[b], sw_y + 33,
                                              (b == sub) ? 0xFFFFEA80u : 0xFFA89878u);
            }
            if (b == sub) {
                arc_surface_fill_rect(surf, (arc_rect){ sw_x + sub_x[b] + 2, sw_y + 51, 28, 2 }, 0xFFFFD866u);
            }
        }
        static const char * const k_skill_names[16] = {
            "Bow", "Dodge", "Melee", "Throwing",
            "Backstab", "Pick Pocket", "Prowling", "Spot Trap",
            "Gamble", "Haggle", "Heal", "Persuasion",
            "Repair", "Firearms", "Pick Locks", "Disarm Traps"
        };
        for (int s = 0; s < 4; s++) {
            int s_idx = sub * 4 + s;
            int rnk = model ? model->pc_skill_ranks[s_idx] : 0;
            int slot_y = sw_y + 64 + s * 66;
            int focused = (ccur == 8 + s);
            if (sk->skil_minus.px) {
                arc_ui_blit_slice(surf, &sk->skil_minus, sw_x + 18, sw_y + 87 + s * 66);
            }
            if (sk->skil_add.px) {
                arc_ui_blit_slice(surf, &sk->skil_add, sw_x + 190, sw_y + 87 + s * 66);
            }
            if (rnk > 0) {
                if (sk->skil_gauge.px) {
                    hud_blit_slice_clip_right(surf, &sk->skil_gauge, sw_x + 58, slot_y + 23, rnk * 24);
                } else {
                    int fill_w = rnk * 26;
                    if (fill_w > 130) fill_w = 130;
                    arc_surface_fill_rect(surf, (arc_rect){ sw_x + 56, slot_y + 30, fill_w, 15 }, 0xFF8A2820u);
                }
            }
            char sk_lbl[48], rk_lbl[16];
            snprintf(sk_lbl, sizeof sk_lbl, "%s", k_skill_names[s_idx]);
            snprintf(rk_lbl, sizeof rk_lbl, "%d/5", rnk);
            hud_draw_text_shadow(hud, surf, sk_lbl, sw_x + 18, slot_y + 4,
                                 focused ? 0xFFFFEA80u : 0xFFF4ECD8u);
            hud_draw_text_shadow(hud, surf, rk_lbl, sw_x + 194, slot_y + 4,
                                 focused ? 0xFFFFEA80u : 0xFFD8C8A8u);
        }
    } else if (ctab == 1 && sk->tech_win.px) {
        arc_ui_blit_slice(surf, &sk->tech_win, sw_x, sw_y);
        /* Top 8 Technological Discipline Sub-Tab Icons (2 rows x 4 cols) */
        arc_surface_fill_rect(surf, (arc_rect){ sw_x + 12, sw_y + 8, 211, 70 }, 0xFF1E1A16u);
        arc_surface_fill_rect(surf, (arc_rect){ sw_x + 12, sw_y + 77, 211, 1 }, 0xFF8A7040u);
        int t_sub = model ? (model->skill_subtab & 7) : 0;
        for (int b = 0; b < 8; b++) {
            int bx_i = sw_x + 18 + (b % 4) * 52;
            int by_i = sw_y + 10 + (b / 4) * 33;
            if (sk->tech_sub_btn[b].px) {
                arc_ui_blit_slice(surf, &sk->tech_sub_btn[b], bx_i, by_i);
            }
            if (b == t_sub) {
                arc_surface_fill_rect(surf, (arc_rect){ bx_i + 2, by_i + 30, 28, 2 }, 0xFFFFD866u);
            }
        }
        static const char * const k_tech_names[8] = {
            "Herbology: Healing Salve",
            "Chemistry: Charges",
            "Gun Smithy: Fine Revolver",
            "Smithy: Balanced Sword",
            "Electrical: Charged Ring",
            "Mechanical: Clockwork",
            "Explosives: Molotov",
            "Therapeutics: Stimulant"
        };
        int t_page = (t_sub >= 4) ? 4 : 0;
        for (int s = 0; s < 4; s++) {
            int t_idx = t_page + s;
            int rnk = model ? model->pc_tech_ranks[t_idx] : 0;
            int focused = (ccur == 8 + s);
            int slot_y = sw_y + 82 + s * 59;
            arc_surface_fill_rect(surf, (arc_rect){ sw_x + 12, slot_y, 211, 56 }, 0xFF221E1Au);
            arc_surface_fill_rect(surf, (arc_rect){ sw_x + 12, slot_y + 55, 211, 1 }, 0xFF5A482Au);
            if (sk->skil_minus.px) {
                arc_ui_blit_slice(surf, &sk->skil_minus, sw_x + 16, slot_y + 20);
            }
            if (sk->skil_add.px) {
                arc_ui_blit_slice(surf, &sk->skil_add, sw_x + 190, slot_y + 20);
            }
            arc_surface_fill_rect(surf, (arc_rect){ sw_x + 50, slot_y + 24, 134, 20 }, 0xFF141210u);
            if (rnk > 0) {
                int fill_w = rnk * 26;
                if (fill_w > 130) fill_w = 130;
                arc_surface_fill_rect(surf, (arc_rect){ sw_x + 52, slot_y + 26, fill_w, 16 }, 0xFF386828u);
            }
            char t_lbl[64];
            snprintf(t_lbl, sizeof t_lbl, "%s [%d]", k_tech_names[t_idx], rnk);
            arc_ui_hud_draw_text_centered(hud, surf, t_lbl, sw_x + 118, slot_y + 12,
                                          focused ? 0xFFFFEA80u : 0xFFF4ECD8u);
            char deg_lbl[32];
            snprintf(deg_lbl, sizeof deg_lbl, "Degree %d / 5", rnk);
            arc_ui_hud_draw_text_centered(hud, surf, deg_lbl, sw_x + 118, slot_y + 34,
                                          (rnk > 0) ? 0xFFFFEA80u : 0xFFA89878u);
        }
    } else if (sk->spells_win.px) {
        arc_ui_blit_slice(surf, &sk->spells_win, sw_x, sw_y);
        int m_sub = model ? (model->skill_subtab & 15) : 0;
        int col_x = sw_x + 18 + (m_sub % 8) * 24 + ((m_sub >= 8) ? 10 : 0);
        int col_y = sw_y + ((m_sub >= 8) ? 62 : 36);
        arc_surface_fill_rect(surf, (arc_rect){ col_x, col_y, 16, 2 }, 0xFFFFD866u);

        static const char * const k_spell_names[16] = {
            "Conveyance: Unlock",
            "White Necro: Minor Heal",
            "Fire: Agility of Fire",
            "Force: Jolt / Bolt",
            "Summoning: Familiar",
            "Air: Vitality of Air",
            "Earth: Stone Throw",
            "Water: Charm Beast",
            "Divination: Sense Align",
            "Mental: Charm",
            "Meta: Dispel Magick",
            "Morph: Hardened Hands",
            "Nature: Entangle",
            "Black Necro: Harm",
            "Phantasm: Blur Sight",
            "Temporal: Magickal Slow"
        };
        int m_page = (m_sub / 4) * 4;
        for (int s = 0; s < 4; s++) {
            int m_idx = m_page + s;
            int rnk = model ? model->pc_spell_ranks[m_idx] : 0;
            int focused = (ccur == 8 + s);
            int slot_y = sw_y + 82 + s * 48;
            if (sk->spell_icon[s].px) {
                arc_ui_blit_slice(surf, &sk->spell_icon[s], sw_x + 11, slot_y);
            } else if (sk->spelltech_add.px) {
                arc_ui_blit_slice(surf, &sk->spelltech_add, sw_x + 11, slot_y);
            }
            arc_surface_fill_rect(surf, (arc_rect){ sw_x + 48, slot_y + 2, 174, 30 },
                                  focused ? 0xFF2E261Cu : 0xFF1A1816u);
            arc_surface_fill_rect(surf, (arc_rect){ sw_x + 48, slot_y + 31, 174, 1 },
                                  focused ? 0xFFFFD866u : 0xFF5A482Au);
            if (rnk > 0) {
                arc_surface_fill_rect(surf, (arc_rect){ sw_x + 50, slot_y + 4, 170, 26 }, 0xFF203858u);
            }
            char sp_lbl[64];
            snprintf(sp_lbl, sizeof sp_lbl, "%s [%d]", k_spell_names[m_idx], rnk);
            arc_ui_hud_draw_text_centered(hud, surf, sp_lbl, sw_x + 135, slot_y + 17,
                                          focused ? 0xFFFFEA80u : 0xFFF4ECD8u);
        }
    } else {
        arc_ui_hud_draw_text_centered(hud, surf, "Skills & Disciplines", sw_x + 118, sw_y + 24, 0xFFFFD866u);
        arc_ui_hud_draw_text(hud, surf, "Melee          Rank 1", sw_x + 24, sw_y + 64, 0xFFE0D4B8u);
        arc_ui_hud_draw_text(hud, surf, "Dodge          Rank 1", sw_x + 24, sw_y + 92, 0xFFE0D4B8u);
        arc_ui_hud_draw_text(hud, surf, "Persuasion     Rank 1", sw_x + 24, sw_y + 120, 0xFFE0D4B8u);
        arc_ui_hud_draw_text(hud, surf, "Heal           Rank 1", sw_x + 24, sw_y + 148, 0xFFE0D4B8u);
    }
}

void arc_ui_fill_highres_borders(arc_surface *surf, int x_off)
{
    if (!surf || !surf->px || x_off <= 0 || x_off * 2 >= surf->w) return;
    int w = surf->w;
    int h = surf->h;
    int rx = x_off + 800;
    for (int y = 0; y < h; y++) {
        uint32_t *row = surf->px + (size_t)y * (size_t)w;
        for (int x = 0; x < x_off; x++) {
            uint32_t grain = (uint32_t)((((x * 13 + y * 5) ^ (x * 7)) & 7) * 2);
            uint32_t col = 0xFF14100Cu + (grain << 16) + (grain << 8) + (grain >> 1);
            if (x == x_off - 1) col = 0xFF0A0806u;
            else if (x == x_off - 2) col = 0xFF5A482Au;
            else if (x == x_off - 3) col = 0xFF282014u;
            row[x] = col;
        }
        for (int x = rx; x < w; x++) {
            int dx = x - rx;
            uint32_t grain = (uint32_t)((((dx * 13 + y * 5) ^ (dx * 7)) & 7) * 2);
            uint32_t col = 0xFF14100Cu + (grain << 16) + (grain << 8) + (grain >> 1);
            if (dx == 0) col = 0xFF0A0806u;
            else if (dx == 1) col = 0xFF5A482Au;
            else if (dx == 2) col = 0xFF282014u;
            row[x] = col;
        }
    }
}

static void hud_render_map_chrome(arc_surface *surf, const arc_ui_hud_skin *sk,
                                  int x_off, int py, int is_town_map, int zoom_out)
{
    arc_surface_fill_rect(surf, (arc_rect){ x_off + 14, py + 115, 132, 230 }, 0xFF423222u);
    arc_ui_blit_slice(surf, &sk->map_main, x_off, py);
    arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->pc_win_cvr, x_off + 25, py + 24);
    if (sk->wp_cover.px) {
        arc_ui_blit_slice(surf, &sk->wp_cover, x_off + 10, py + 248);
    }
    if (sk->map_zoom_btn.px) {
        arc_ui_blit_slice(surf, &sk->map_zoom_btn, x_off + 24, py + 122);
        if (is_town_map && !zoom_out) {
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 30, py + 178, 44, 2 }, 0xFFFFD866u);
        }
    }
    if (sk->map_whole_btn.px) {
        arc_ui_blit_slice(surf, &sk->map_whole_btn, x_off + 26, py + 196);
    }
    const arc_ui_art_slice *nav = sk->nav_button.px ? &sk->nav_button
                                                    : (sk->mm_cross.px ? &sk->mm_cross : NULL);
    if (nav && nav->px) {
        arc_ui_blit_slice(surf, nav, x_off + 400 - nav->w / 2, py + 368 - nav->h / 2);
    }
}

static void hud_blit_slice_skip_green(arc_surface *surf, const arc_ui_art_slice *slice,
                                      int dst_x, int dst_y)
{
    if (!surf || !surf->px || !slice || !slice->px || slice->w <= 0 || slice->h <= 0) return;
    for (int ry = 0; ry < slice->h; ry++) {
        int dy = dst_y + ry;
        if (dy < 0 || dy >= surf->h) continue;
        const uint32_t *srow = slice->px + (size_t)ry * (size_t)slice->w;
        uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
        for (int rx = 0; rx < slice->w; rx++) {
            uint32_t px = srow[rx];
            if ((px >> 24) == 0u) continue;
            uint32_t pr = (px >> 16) & 0xFFu;
            uint32_t pg = (px >> 8) & 0xFFu;
            uint32_t pb = px & 0xFFu;
            if (pg > pr + 24u && pg > pb + 24u) continue;
            int dx = dst_x + rx;
            if (dx < 0 || dx >= surf->w) continue;
            drow[dx] = px | 0xFF000000u;
        }
    }
}

void arc_ui_hud_render_inventor_buttons(arc_surface *surf, const arc_ui_hud_skin *sk,
                                        int x_off, int py, int include_gamble)
{
    if (!surf || !sk) return;
    if (include_gamble && sk->gamble_box.px) {
        hud_blit_slice_skip_green(surf, &sk->gamble_box, x_off + 706, py + 236);
    }
    if (sk->use_box.px) {
        hud_blit_slice_skip_green(surf, &sk->use_box, x_off + 706, py + 288);
    }
    if (sk->drop_box.px) {
        hud_blit_slice_skip_green(surf, &sk->drop_box, x_off + 706, py + 340);
    }
}

static void hud_render_sidebar_counters(arc_ui_hud *hud, arc_surface *surf,
                                        const arc_ui_hud_model *model,
                                        int x_off, int py)
{
    char gold_str[32];
    snprintf(gold_str, sizeof gold_str, "%d", model ? model->pc_gold : 200);
    arc_ui_hud_draw_text_centered(hud, surf, gold_str, x_off + 754, py + 75, 0xFFFFD866u);
    for (int ai = 0; ai < 4; ai++) {
        int cnt = model ? model->pc_ammo_counts[ai] : 0;
        char abuf[16];
        snprintf(abuf, sizeof abuf, "%d", cnt);
        arc_ui_hud_draw_text_centered(hud, surf, abuf, x_off + 754, py + 98 + ai * 23,
                                      (cnt > 0) ? 0xFFF4ECD8u : 0xFFC8B898u);
    }
}

static void hud_render_skinned(arc_ui_hud *hud, arc_surface *surf,
                               const arc_ui_hud_model *model,
                               arc_hud_story_mode sm, int coop_active)
{
    const arc_ui_hud_skin *sk = hud->skin;
    int x_off = (surf->w - 800) / 2;
    if (x_off < 0) x_off = 0;

    int modal_open = (model && (model->options_open || model->world_map_open ||
                                model->sleep_open || model->schematics_open ||
                                model->town_map_open || model->written_open ||
                                model->barter_open || model->loot_open)) ||
                     (sm == ARC_HUD_STORY_LOGBOOK) ||
                     (hud->layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY) ||
                     (hud->layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER);
    if (x_off > 0) {
        if (modal_open) {
            arc_ui_fill_highres_borders(surf, x_off);
        } else if (hud->layout.cfg.compact_ui == 0) {
            int rx = x_off + 800;
            int by_top = surf->h - 159;
            for (int y = 0; y < surf->h; y++) {
                if (y >= 41 && y < by_top) continue;
                uint32_t *row = surf->px + (size_t)y * (size_t)surf->w;
                for (int x = 0; x < x_off; x++) {
                    uint32_t col = (x == x_off - 2) ? 0xFF5A482Au
                                 : ((x == x_off - 1) ? 0xFF0A0806u : 0xFF14100Cu);
                    row[x] = col;
                }
                for (int x = rx; x < surf->w; x++) {
                    int dx = x - rx;
                    uint32_t col = (dx == 1) ? 0xFF5A482Au
                                 : ((dx == 0) ? 0xFF0A0806u : 0xFF14100Cu);
                    row[x] = col;
                }
            }
        }
    }

    int hp = model ? model->hp : 100;
    int max_hp = (model && model->max_hp > 0) ? model->max_hp : 100;
    if (hp < 0) hp = 0;
    if (hp > max_hp) hp = max_hp;

    int ft = model ? model->fatigue : 100;
    int max_ft = (model && model->max_fatigue > 0) ? model->max_fatigue : 100;
    if (ft < 0) ft = 0;
    if (ft > max_ft) ft = max_ft;

    int ap = model ? model->ap : 12;
    int max_ap = (model && model->max_ap > 0) ? model->max_ap : 12;
    if (max_ap > 18) max_ap = 18;

    /* 1. Top interface bar (inttop.art 800x41) */
    if (hud->layout.cfg.compact_ui == 0 && sk->inttop.px) {
        arc_rect top_bg = { x_off, 0, 800, 38 };
        arc_surface_fill_rect(surf, top_bg, 0xFF141210);
        /* Fill all 5 empty maintained-spell slot cutouts (x=220..540, y=2..38) with matching wood strip */
        for (int dy = 2; dy < 38 && dy < surf->h; dy++) {
            uint32_t *drow = surf->px + (size_t)dy * (size_t)surf->w;
            for (int dx = x_off + 220; dx < x_off + 540 && dx < surf->w; dx++) {
                if (dx < 0) continue;
                uint32_t wood = 0xFF3A2D20u;
                if (sk->inttop.w >= 560 && dy < sk->inttop.h) {
                    int sx = 542 + ((dx - (x_off + 220)) % 14);
                    uint32_t s = sk->inttop.px[(size_t)dy * (size_t)sk->inttop.w + (size_t)sx];
                    if ((s >> 24) != 0u) wood = s | 0xFF000000u;
                }
                drow[dx] = wood;
            }
        }
        arc_ui_blit_slice(surf, &sk->inttop, x_off, 0);

        if (model && model->maintained_spell_count > 0) {
            int mcnt = model->maintained_spell_count;
            if (mcnt > 5) mcnt = 5;
            for (int mi = 0; mi < mcnt; mi++) {
                int sid = model->maintained_spell_ids[mi];
                int sx = x_off + 226 + mi * 63;
                arc_surface_fill_rect(surf, (arc_rect){ sx, 4, 54, 30 }, 0xFF1A1524u);
                arc_surface_fill_rect(surf, (arc_rect){ sx, 4, 54, 1 }, 0xFFD4AF37u);
                arc_surface_fill_rect(surf, (arc_rect){ sx, 33, 54, 1 }, 0xFF8A7030u);
                arc_surface_fill_rect(surf, (arc_rect){ sx, 4, 1, 30 }, 0xFF8A7030u);
                arc_surface_fill_rect(surf, (arc_rect){ sx + 53, 4, 1, 30 }, 0xFF8A7030u);
                const arc_ui_art_slice *s_ic = NULL;
                if (sid >= 1 && sid <= 5 && sk->spell_icon[sid - 1].px) {
                    s_ic = &sk->spell_icon[sid - 1];
                }
                if (s_ic) {
                    hud_blit_slice_fit_box(surf, s_ic, sx + 2, 6, 22, 26);
                }
                char mlbl[12];
                if (sid == 3)       snprintf(mlbl, sizeof mlbl, "AGIL");
                else if (sid == 5)  snprintf(mlbl, sizeof mlbl, "FAM");
                else if (sid == 12) snprintf(mlbl, sizeof mlbl, "HAND");
                else if (sid == 15) snprintf(mlbl, sizeof mlbl, "BLUR");
                else                snprintf(mlbl, sizeof mlbl, "S%d", sid);
                arc_ui_hud_draw_text_centered(hud, surf, mlbl,
                                              s_ic ? (sx + 38) : (sx + 24), 19, 0xFFFFE898u);
                arc_surface_fill_rect(surf, (arc_rect){ sx + 45, 5, 7, 7 }, 0xFF902424u);
            }
        }

        /* Left 4 34x34 square buttons (Char, Inventory, Map, Logbook) at x = 4, 41, 78, 115, y = 2 */
        const arc_ui_art_slice *b_char = (hud->layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER && sk->char_on.px)
                                             ? &sk->char_on : &sk->char_btn;
        const arc_ui_art_slice *b_inv  = (hud->layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY && sk->invn_on.px)
                                             ? &sk->invn_on : &sk->invn_btn;
        const arc_ui_art_slice *b_map  = (model && model->world_map_open)
                                             ? (sk->wmap_on.px ? &sk->wmap_on : &sk->wmap_btn)
                                             : ((model && model->town_map_open && sk->tmap_on.px)
                                                    ? &sk->tmap_on : &sk->tmap_btn);
        const arc_ui_art_slice *b_log  = (sm == ARC_HUD_STORY_LOGBOOK && sk->log_on.px)
                                             ? &sk->log_on : &sk->log_btn;
        if (b_char && b_char->px) arc_ui_blit_slice(surf, b_char, x_off + 4, 2);
        else                      arc_ui_hud_draw_text_centered(hud, surf, "CHR", x_off + 21, 19, 0xFFFFD866u);
        if (b_inv && b_inv->px)   arc_ui_blit_slice(surf, b_inv, x_off + 41, 2);
        else                      arc_ui_hud_draw_text_centered(hud, surf, "INV", x_off + 58, 19, 0xFFFFD866u);
        if (b_map && b_map->px)   arc_ui_blit_slice(surf, b_map, x_off + 78, 2);
        else                      arc_ui_hud_draw_text_centered(hud, surf, "MAP", x_off + 95, 19, 0xFFFFD866u);
        if (b_log && b_log->px)   arc_ui_blit_slice(surf, b_log, x_off + 115, 2);
        else                      arc_ui_hud_draw_text_centered(hud, surf, "LOG", x_off + 132, 19, 0xFFFFD866u);

        /* Left 21x21 circular Fate Point jewel (158..178) & counter box under infinity symbol (191..211, y=18..33) */
        int fp_cnt = (model && model->fate_points >= 0) ? model->fate_points : 0;
        char fp_s[16];
        snprintf(fp_s, sizeof fp_s, "%02d", fp_cnt);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 192, 18, 19, 14 }, 0xFF0E0C0Au);
        arc_ui_hud_draw_text_centered(hud, surf, fp_s, x_off + 201, 25,
                                      (fp_cnt > 0) ? 0xFFFFD866u : 0xFFF4ECD8u);
        if (fp_cnt > 0 && sk->fate_btn.px) {
            arc_ui_blit_slice(surf, &sk->fate_btn, x_off + 159, 13);
        }

        if (sk->timepnts.px) {
            arc_ui_blit_slice(surf, &sk->timepnts, x_off + 563, 6);
        }
        /* Right 21x21 circular combat mode indicator (605..625, y=9..29) */
        if (model && model->combat_tb) {
            arc_ui_hud_draw_text_centered(hud, surf, "TB", x_off + 615, 19, 0xFFFF8866u);
        }

        /* Top-Right Sun/Moon Sky Strip inside window (x=647..776, y=4..34) matching Original */
        int hr_top = model ? model->hour : 8;
        int mn_top = model ? model->minute : 30;
        if (sk->clk_timestrip.px && sk->clk_timestrip.w > 0) {
            int raw_off = hr_top * 16 + mn_top / 4 + 22;
            int strip_off = ((raw_off % sk->clk_timestrip.w) + sk->clk_timestrip.w) % sk->clk_timestrip.w;
            hud_blit_slice_sub_x(surf, &sk->clk_timestrip, strip_off, 129, x_off + 647, 5);
        }
        int over_clock = 0;
        if (model && model->p1_cursor_active) {
            int mx = model->p1_cursor_x - x_off;
            int my = model->p1_cursor_y;
            if ((mx >= 560 && mx <= 592 && my >= 2 && my <= 36) ||
                (mx >= 647 && mx <= 776 && my >= 4 && my <= 34)) {
                over_clock = 1;
            }
        }
        if (over_clock || (model && model->hover_text && model->hover_text[0])) {
            char clk_hover[96];
            if (over_clock) {
                snprintf(clk_hover, sizeof clk_hover, "Day %d, %02d:%02d",
                         (model && model->day > 0) ? model->day : 1, hr_top, mn_top);
            } else {
                snprintf(clk_hover, sizeof clk_hover, "%.40s", model->hover_text);
            }
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 647, 5, 129, 28 }, 0xFF120E0Au);
            arc_ui_hud_draw_text_centered(hud, surf, clk_hover, x_off + 712, 19, 0xFFE8DCC0u);
        }
    }

    /* 2. Companion follower frame (followerframe.art 40x49) + authentic HP/FT bars */
    if (sk->follower_frame.px && ((model && model->show_follower_hud) || coop_active)) {
        int fx = 8;
        int fy = 48;
        arc_rect f_bg = { fx, fy, sk->follower_frame.w, sk->follower_frame.h };
        arc_surface_fill_rect(surf, f_bg, 0xFF181410);
        if (sk->virgil_portrait.px) {
            arc_ui_blit_slice_rect(surf, &sk->virgil_portrait, fx + 4, fy + 4, 32, 33);
        }
        int p2_max = (model && model->p2_max_hp > 0) ? model->p2_max_hp : 80;
        int p2_hp = (model && model->p2_max_hp > 0) ? model->p2_hp : p2_max;
        if (p2_hp < 0) p2_hp = 0;
        if (p2_hp > p2_max) p2_hp = p2_max;
        int hp_bar_w = (int)(((int64_t)34 * p2_hp) / p2_max);
        if (sk->follower_hp_bar.px) {
            hud_blit_slice_clip_right(surf, &sk->follower_hp_bar, fx + 3, fy + 38, hp_bar_w);
        } else {
            arc_surface_fill_rect(surf, (arc_rect){ fx + 3, fy + 38, hp_bar_w, 3 }, 0xFFC82828u);
        }
        if (sk->follower_ft_bar.px) {
            hud_blit_slice_clip_right(surf, &sk->follower_ft_bar, fx + 3, fy + 43, 34);
        } else {
            arc_surface_fill_rect(surf, (arc_rect){ fx + 3, fy + 43, 34, 3 }, 0xFF2878D8u);
        }
        arc_ui_blit_slice(surf, &sk->follower_frame, fx, fy);
        const char *label = "Virgil";
        uint32_t color = 0xFFE8DCC0u;
        if (p2_hp <= 0) {
            label = "Virgil[KO]";
            color = 0xFFFF7070u;
        } else if (model && model->p2_leash_state == 3) {
            label = "Virgil[UNR]";
            color = 0xFFFF5050u;
        } else if (model && model->p2_leash_state == 2) {
            label = "Virgil[RGP]";
            color = 0xFFFFD040u;
        } else if (model && model->p2_leash_state == 1) {
            label = "Virgil[P2]";
            color = 0xFF70FF88u;
        }
        arc_ui_hud_draw_text_centered(hud, surf, label,
                                      fx + 20, fy + sk->follower_frame.h + 9, color);
    }

    /* 3. Center full-screen windows (y = 41, 800x400) */
    int py = 41;
    if (model && model->options_open && sk->options_base.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF12100E);
        arc_ui_blit_slice(surf, &sk->options_base, x_off, py);
        arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->opt_lens, x_off + 84, py + 26);

        arc_ui_hud_draw_text_centered(hud, surf, "ARCANUM OPTIONS & GAME MENU",
                                      x_off + 490, py + 38, 0xFFFFD866u);
        char music_lbl[32], sfx_lbl[32];
        int mv = model ? model->opt_music_vol : 5;
        int sv = model ? model->opt_sfx_vol : 5;
        if (mv < 0) mv = 0;
        if (mv > 10) mv = 10;
        if (sv < 0) sv = 0;
        if (sv > 10) sv = 10;
        snprintf(music_lbl, sizeof music_lbl, "Music Vol: %d/10", mv);
        snprintf(sfx_lbl, sizeof sfx_lbl, "SFX Vol: %d/10", sv);
        const char *gfx_lbl = (model && model->opt_gfx_quality == 2) ? "Graphics: Ultra" :
                              (model && model->opt_gfx_quality == 1) ? "Graphics: Enhanced" :
                              "Graphics: Classic";
        const char *opts[10] = {
            "Resume Game",
            (model && model->combat_tb) ? "Combat: Turn-Based" : "Combat: Real-Time",
            (hud->layout.cfg.compact_ui) ? "HUD: Compact (F10)" : "HUD: Full Bar (F10)",
            "Quick Save (Slot 1)",
            "Save / Load Slots...",
            "Quit to Main Menu",
            music_lbl,
            sfx_lbl,
            gfx_lbl,
            (model && model->opt_crt) ? "CRT Filter: On" : "CRT Filter: Off"
        };
        const char *opt_descs[10] = {
            "Close the Options Menu and return to Arcanum.",
            "Toggle between Real-Time and Turn-Based combat.",
            "Switch between the full Arcanum interface bar and compact HUD.",
            "Save your current campaign progress immediately to Slot 1.",
            "Open Save/Load Campaign menu (Slots 1-5; Tab toggles Save/Load).",
            "Leave the current campaign and return to the Main Menu.",
            "Cycle music playback volume level (0 to 10).",
            "Cycle sound effects volume level (0 to 10).",
            "Cycle graphics preset (Classic, Enhanced, Ultra; hotkey F11).",
            "Toggle subtle horizontal CRT scanlines over the screen."
        };
        int cur = (model) ? model->options_cursor : 0;
        if (cur < 0 || cur >= 10) cur = 0;
        for (int i = 0; i < 10; i++) {
            int col_idx = i & 1;
            int row_idx = i / 2;
            int sx = x_off + (col_idx == 0 ? 260 : 530);
            int sy = py + 72 + row_idx * 62;
            if (sk->opt_mini.px) {
                arc_ui_blit_slice(surf, &sk->opt_mini, sx, sy);
            }
            {
                int sel = (i == cur);
                if (sel) {
                    arc_surface_fill_rect(surf, (arc_rect){ sx + 28, sy + 40, 156, 2 }, 0xFFFFD866u);
                }
                arc_ui_hud_draw_text_centered(hud, surf, opts[i], sx + 106, sy + 28,
                                              sel ? 0xFFFFEA80u : 0xFFE0D4B8u);
            }
        }
        arc_ui_hud_draw_text_wrapped(hud, surf, opt_descs[cur],
                                     x_off + 58, py + 190, 148, 18, 0xFFE0D4B8u);
    } else if (model && model->world_map_open && sk->map_main.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF1A1612);
        /* Solid black backing behind map viewport cutout */
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 150, py + 16, 501, 326 }, 0xFF0A0806u);
        hud_render_map_chrome(surf, sk, x_off, py, 0, 0);
        /* Centered Topographic Continent Map of Arcanum inside (x=238..562, y=py+17..341) */
        int mx0 = x_off + 238;
        int my0 = py + 17;
        int mw  = 324;
        int mh  = 324;
        if (sk->wmap_continent.px) {
            arc_ui_blit_slice_rect(surf, &sk->wmap_continent, mx0, my0, mw, mh);
        } else {
            arc_surface_fill_rect(surf, (arc_rect){ mx0, my0, mw, mh }, 0xFF1A2630u);
            arc_surface_fill_rect(surf, (arc_rect){ mx0 + 46, my0 + 14, 260, 226 }, 0xFF3A3020u);
            arc_surface_fill_rect(surf, (arc_rect){ mx0 + 28, my0 + 58, 280, 168 }, 0xFF3E3422u);
            arc_surface_fill_rect(surf, (arc_rect){ mx0 + 68, my0 + 240, 220, 44 }, 0xFF362C1Cu);
        }
        arc_surface_fill_rect(surf, (arc_rect){ mx0, my0, mw, 1 }, 0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ mx0, my0 + mh - 1, mw, 1 }, 0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ mx0, my0, 1, mh }, 0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ mx0 + mw - 1, my0, 1, mh }, 0xFF8A7040u);

        static const struct {
            const char *short_row;
            const char *pin_lbl;
            int         raw_tx;
            int         raw_ty;
            int         px;
            int         py;
        } k_wm_locs[6] = {
            { "IFS Zephyr Crash Site", "Zephyr Crash Site", 92958,  82592,  74, 142 },
            { "Shrouded Hills",        "Shrouded Hills",    90226,  84176,  86, 158 },
            { "Tarant",                "Tarant",            62182,  65662, 148, 122 },
            { "Black Root",            "Black Root",        70218,  92096, 132, 168 },
            { "Dernholm",              "Dernholm",          79163, 105618, 108, 184 },
            { "Caladon",               "Caladon",          102768, 116894,  60, 198 }
        };
        uint32_t dmask = model ? model->world_map_discovered_mask : 0u;
        int wm_cur = model ? model->world_map_cursor : 0;
        int n_dest = (model && model->world_map_dest_count > 0 &&
                      model->world_map_dest_count <= 6)
                         ? model->world_map_dest_count : 6;
        if (wm_cur < 0 || wm_cur >= n_dest) wm_cur = 0;
        if (dmask != 0u && ((dmask >> wm_cur) & 1u) == 0u) {
            for (int w = 0; w < n_dest; w++) {
                if ((dmask >> w) & 1u) { wm_cur = w; break; }
            }
        }

        int cur_loc = 0;
        if (model && model->location_name) {
            for (int k = 0; k < n_dest; k++) {
                if (strstr(k_wm_locs[k].short_row, model->location_name) != NULL) {
                    cur_loc = k;
                    break;
                }
            }
        }
        int x0 = mx0 + (k_wm_locs[cur_loc].px * mw) / 254;
        int y0 = my0 + (k_wm_locs[cur_loc].py * mh) / 242;
        int x1 = mx0 + (k_wm_locs[wm_cur].px * mw) / 254;
        int y1 = my0 + (k_wm_locs[wm_cur].py * mh) / 242;
        for (int step = 0; step <= 16; step += 2) {
            int dot_x = x0 + ((x1 - x0) * step) / 16;
            int dot_y = y0 + ((y1 - y0) * step) / 16;
            arc_surface_fill_rect(surf, (arc_rect){ dot_x - 1, dot_y - 1, 3, 3 }, 0xFFFFD866u);
        }

        for (int w = 0; w < n_dest; w++) {
            if (dmask != 0u && ((dmask >> w) & 1u) == 0u) continue;
            int sel = (w == wm_cur);
            int pin_x = mx0 + (k_wm_locs[w].px * mw) / 254;
            int pin_y = my0 + (k_wm_locs[w].py * mh) / 242;
            if (sel) {
                arc_surface_fill_rect(surf, (arc_rect){ pin_x - 6, pin_y - 6, 13, 13 }, 0xFFFFD866u);
                arc_surface_fill_rect(surf, (arc_rect){ pin_x - 4, pin_y - 4, 9, 9 }, 0xFFB82020u);
                int tw = 0, th = 0;
                arc_ui_hud_measure_text(hud, k_wm_locs[w].pin_lbl, &tw, &th);
                int lbl_x = pin_x + 9;
                int lbl_y = pin_y - 7;
                if (lbl_x + tw + 4 > mx0 + mw - 2) lbl_x = mx0 + mw - 2 - (tw + 4);
                if (lbl_x < mx0 + 3) lbl_x = mx0 + 3;
                arc_surface_fill_rect(surf, (arc_rect){ lbl_x - 2, lbl_y - 1, tw + 4, th + 2 }, 0xFF14100Cu);
                hud_draw_text_shadow(hud, surf, k_wm_locs[w].pin_lbl, lbl_x, lbl_y, 0xFFFFEA80u);
            } else {
                arc_surface_fill_rect(surf, (arc_rect){ pin_x - 4, pin_y - 4, 9, 9 },
                                      (w == cur_loc) ? 0xFF40E050u : 0xFFD4AF37u);
            }
        }
        if (model && model->world_enc_pending) {
            /* ARC-22: suspended-encounter banner above the continent map. */
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 230, py + 18, 340, 26 }, 0xFF381210u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 230, py + 18, 340, 1 }, 0xFFFF8866u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 230, py + 43, 340, 1 }, 0xFFFF8866u);
            arc_ui_hud_draw_text_centered(hud, surf, "AMBUSH! [1] FIGHT  [2] FLEE",
                                          x_off + 400, py + 31, 0xFFFFEA80u);
        }
        {
            int raw_x = (model && model->world_pos_tx > 0) ? model->world_pos_tx : k_wm_locs[wm_cur].raw_tx;
            int raw_y = (model && model->world_pos_ty > 0) ? model->world_pos_ty : k_wm_locs[wm_cur].raw_ty;
            int wx = raw_x / 64;
            int wy = raw_y / 64;
            char cw[24], cs[24];
            snprintf(cw, sizeof cw, "%d W", wx);
            snprintf(cs, sizeof cs, "%d S", wy);
            arc_ui_hud_draw_text_centered(hud, surf, cw, x_off + 722, py + 168, 0xFFFFD866u);
            arc_ui_hud_draw_text_centered(hud, surf, cs, x_off + 722, py + 201, 0xFFFFD866u);
        }
        if (sk->map_travel_btn.px) {
            arc_ui_blit_slice(surf, &sk->map_travel_btn, x_off + 698, py + 312);
        }
    } else if (sm == ARC_HUD_STORY_LOGBOOK && sk->book_side.px && sk->book_main.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF1A1612);
        arc_ui_blit_slice(surf, &sk->book_side, x_off, py);
        arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->pc_win_cvr, x_off + 25, py + 24);
        arc_ui_blit_slice(surf, &sk->book_main, x_off + 165, py);

        int ltab = model ? (model->logbook_tab % 3) : 0;
        if (ltab < 0) ltab = 0;
        /* Right Page Edge Parchment Index Tabs (Tab_AQuests, Tab_Rumors, Tab_Note, Tab_Kills, Tab_Reps, Tab_BlessCurse) */
        for (int t = 0; t < 6; t++) {
            if (sk->log_tab[t].px) {
                arc_ui_blit_slice(surf, &sk->log_tab[t], x_off + 694, py + 42 + t * 50);
            }
        }
        if (sk->pageturn_l.px) {
            arc_ui_blit_slice(surf, &sk->pageturn_l, x_off + 236, py + 310);
        }
        if (sk->pageturn_r.px) {
            arc_ui_blit_slice(surf, &sk->pageturn_r, x_off + 668, py + 310);
        }

        if (ltab == 0) {
            int qcount = model ? model->quest_count : 1;
            if (qcount <= 0) qcount = 1;
            char hdr_str[64];
            snprintf(hdr_str, sizeof hdr_str, "-Active Quests (%d)-", qcount);
            arc_ui_hud_draw_text_centered(hud, surf, hdr_str, x_off + 338, py + 54, 0xFF3A2410u);

            int any_q = 0;
            int cur_qy = py + 80;
            if (model) {
                for (int q = 0; q < 6; q++) {
                    if (model->quest_titles[q] && model->quest_titles[q][0]) {
                        int nlines = hud_wrapped_line_count(hud, model->quest_titles[q], 194);
                        if (nlines < 1) nlines = 1;
                        if (any_q > 0 && cur_qy + nlines * 15 > py + 296) break;
                        arc_ui_hud_draw_text_wrapped(hud, surf, model->quest_titles[q],
                                                     x_off + 240, cur_qy, 194, 15, 0xFF281808u);
                        cur_qy += nlines * 15 + 8;
                        any_q++;
                    }
                }
            }
            if (!any_q) {
                arc_ui_hud_draw_text_wrapped(hud, surf,
                    "[Active] Speak with Virgil at the IFS Zephyr Crash Site.",
                    x_off + 240, py + 80, 194, 15, 0xFF281808u);
            }
            arc_ui_hud_draw_text_centered(hud, surf, "-Rumors & Notes-", x_off + 588, py + 54, 0xFF3A2410u);
            int any_r = 0;
            int cur_ry = py + 80;
            if (model) {
                int rmax = model->rumor_count;
                if (rmax > 6) rmax = 6;
                for (int ri = 0; ri < rmax; ri++) {
                    if (model->rumor_titles[ri] && model->rumor_titles[ri][0]) {
                        int nlines = hud_wrapped_line_count(hud, model->rumor_titles[ri], 192);
                        if (nlines < 1) nlines = 1;
                        int rlh = (nlines > 13) ? 14 : 15;
                        if (ri > 0 && cur_ry + nlines * rlh > py + 296) break;
                        arc_ui_hud_draw_text_wrapped(hud, surf, model->rumor_titles[ri],
                                                     x_off + 492, cur_ry, 192, rlh, 0xFF281808u);
                        cur_ry += nlines * rlh + 8;
                        any_r++;
                    }
                }
            }
            if (!any_r) {
                arc_ui_hud_draw_text_wrapped(hud, surf,
                    "(No rumors learned yet. Speak with travelers in Arcanum.)",
                    x_off + 492, py + 80, 192, 16, 0xFF4A3218u);
            }
        } else if (ltab == 1) {
            arc_ui_hud_draw_text_centered(hud, surf, "-Crash Site Journal-", x_off + 338, py + 54, 0xFF3A2410u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "Preston Radcliffe pressed a strange engraved silver ring into my hand before the IFS Zephyr went down: \"Find the boy...\"",
                x_off + 240, py + 82, 194, 18, 0xFF281808u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "Insc.: \"Gilbert Bates & Sons Steamworks - 1878\"",
                x_off + 240, py + 190, 194, 18, 0xFF4A3218u);

            arc_ui_hud_draw_text_centered(hud, surf, "-Key Notes-", x_off + 588, py + 54, 0xFF3A2410u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "Joachim awaits at the Shrouded Hills Inn. Elder Joachim left word with Constable Owens regarding the Molochean Hand assassins.",
                x_off + 492, py + 82, 192, 18, 0xFF281808u);
        } else {
            arc_ui_hud_draw_text_centered(hud, surf, "-Kills & Bestiary-", x_off + 338, py + 54, 0xFF3A2410u);
            {
                char kbuf[256];
                kbuf[0] = '\0';
                int kc = model ? model->kill_count : 0;
                if (kc > 6) kc = 6;
                if (kc <= 0) {
                    snprintf(kbuf, sizeof kbuf, "No notable enemies defeated yet.");
                } else {
                    size_t off = 0;
                    for (int ki = 0; ki < kc && off + 4 < sizeof kbuf; ki++) {
                        if (!model->kill_titles[ki]) continue;
                        int n = snprintf(kbuf + off, sizeof kbuf - off, "%s%s",
                                         (off > 0) ? "\n" : "", model->kill_titles[ki]);
                        if (n > 0) off += (size_t)n;
                    }
                }
                arc_ui_hud_draw_text_wrapped(hud, surf, kbuf,
                                             x_off + 240, py + 82, 194, 22, 0xFF281808u);
            }

            arc_ui_hud_draw_text_centered(hud, surf, "-Reputation & Karma-", x_off + 588, py + 54, 0xFF3A2410u);
            {
                int aln = model ? model->pc_alignment : 0;
                const char *albl = (aln >= 15) ? "Good" : ((aln <= -15) ? "Evil" : "Neutral");
                uint64_t rmask = model ? model->pc_reputations_mask : 0u;
                uint64_t bmask = model ? model->pc_blessings_mask : 0u;
                int rep_n = 0, bls_n = 0;
                for (int b = 0; b < 64; b++) {
                    if ((rmask >> b) & 1ULL) rep_n++;
                    if ((bmask >> b) & 1ULL) bls_n++;
                }
                int fp = model ? model->fate_points : 0;
                char rbuf[256];
                if (model && model->show_follower_hud) {
                    snprintf(rbuf, sizeof rbuf,
                             "Title: Survivor of the Zephyr\nAlignment: %+d (%s)\nFate: %d | Reps: %d | Bls: %d\nCompanion: Virgil (%+d)",
                             aln, albl, fp, rep_n, bls_n,
                             model->virgil_reaction ? model->virgil_reaction : 50);
                } else {
                    snprintf(rbuf, sizeof rbuf,
                             "Title: Survivor of the Zephyr\nAlignment: %+d (%s)\nFate Points: %d\nReputations: %d  Bls: %d",
                             aln, albl, fp, rep_n, bls_n);
                }
                arc_ui_hud_draw_text_wrapped(hud, surf, rbuf,
                                             x_off + 492, py + 82, 192, 22, 0xFF281808u);
            }
        }
        {
            char pl1[16], pl2[16];
            snprintf(pl1, sizeof pl1, "-%d-", ltab * 2 + 1);
            snprintf(pl2, sizeof pl2, "-%d-", ltab * 2 + 2);
            arc_ui_hud_draw_text_centered(hud, surf, pl1,
                                          x_off + 338, py + 318, 0xFF3A2410u);
            arc_ui_hud_draw_text_centered(hud, surf, pl2,
                                          x_off + 588, py + 318, 0xFF3A2410u);
        }
    } else if (model && model->sleep_open && sk->sleep_main.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF141210);
        arc_ui_blit_slice(surf, &sk->sleep_main, x_off, py);
        arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->pc_win_cvr, x_off + 25, py + 23);
        /* slp_main.art sockets: Sleep (done_big) centred (37,259), Cancel (cncl_big) centred (106,260) */
        if (sk->done_big.px) arc_ui_blit_slice(surf, &sk->done_big, x_off + 18, py + 241);
        if (sk->cncl_big.px) arc_ui_blit_slice(surf, &sk->cncl_big, x_off + 87, py + 242);
        int sbx = x_off + 286;
        int sby = py + 34;
        if (sk->sleep_base.px) {
            arc_ui_blit_slice(surf, &sk->sleep_base, sbx, sby);
        }
        arc_ui_hud_draw_text_centered(hud, surf, "REST & RECUPERATION",
                                      sbx + 113, sby + 18, 0xFFFFD866u);
        static const char * const k_sleep_short[4] = {
            "[1] Sleep For Two Hours",
            "[2] Sleep Until Healed",
            "[3] Sleep Until Morning",
            "[4] Stay Awake / Cancel"
        };
        int slp_cur = model->sleep_cursor;
        if (slp_cur < 0 || slp_cur > 3) slp_cur = 0;
        for (int s = 0; s < 4; s++) {
            int row_y = sby + 37 + s * 28;
            int sel = (s == slp_cur);
            if (sel) {
                arc_surface_fill_rect(surf, (arc_rect){ sbx + 14, row_y, 198, 20 }, 0xFF342A1Cu);
                arc_surface_fill_rect(surf, (arc_rect){ sbx + 14, row_y + 19, 198, 1 }, 0xFFFFD866u);
            }
            arc_ui_hud_draw_text_centered(hud, surf, k_sleep_short[s], sbx + 113, row_y + 10,
                                          sel ? 0xFFFFEA80u : 0xFFE8DCC0u);
        }

        int day = model->day > 0 ? model->day : 1;
        int hr  = model->hour;
        int mn  = model->minute;
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 190, py + 206, 420, 146 }, 0xFF1C1610u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 190, py + 206, 420, 1 },   0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 190, py + 351, 420, 1 },   0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 190, py + 206, 1, 146 },   0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 609, py + 206, 1, 146 },   0xFF8A7040u);
        char status_hdr[96];
        snprintf(status_hdr, sizeof status_hdr,
                 "Day %d  -  %02d:%02d     HP: %d/%d     Fatigue: %d/%d",
                 day, hr, mn, hp, max_hp, ft, max_ft);
        arc_ui_hud_draw_text_centered(hud, surf, "CAMP & PARTY RECUPERATION STATUS",
                                      x_off + 400, py + 224, 0xFFFFD866u);
        arc_ui_hud_draw_text_centered(hud, surf, status_hdr, x_off + 400, py + 248, 0xFFE8DCC0u);

        static const char * const k_sleep_descs[4] = {
            "Selected: Rest for 2 Hours (+15 HP / +20 Fatigue restored).",
            "Selected: Rest until Fully Healed (Restores 100% HP & Fatigue).",
            "Selected: Rest until Morning (Advances clock to 08:00 AM).",
            "Selected: Stay Awake (Close camp menu without advancing time)."
        };
        arc_ui_hud_draw_text_centered(hud, surf, k_sleep_descs[slp_cur],
                                      x_off + 400, py + 282, 0xFFFFEA80u);
        const char *watch_txt = ((model && model->show_follower_hud) || coop_active)
            ? "Companion Virgil: Standing Watch (Area Safe for Camping)"
            : "Solo Camp Watch (Area Safe for Resting)";
        arc_ui_hud_draw_text_centered(hud, surf, watch_txt,
                                      x_off + 400, py + 308, 0xFFA89878u);
        arc_ui_hud_draw_text_centered(hud, surf,
            "1-4: Select    ENTER/A: Rest    Z/ESC: Close",
            x_off + 400, py + 336, 0xFFFFD866u);
    } else if (model && model->schematics_open && sk->schematic_base.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF141210);
        /* Fill blueprint parchment backing behind central sheet cutout only (x=216..710, y=18..372) */
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 216, py + 18, 494, 354 }, 0xFFD8C498u);
        arc_ui_blit_slice(surf, &sk->schematic_base, x_off, py);
        arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->schem_lens, x_off + 50, py + 26);

        int scur = (model->schematics_cursor >= 0 && model->schematics_cursor < 8) ? model->schematics_cursor : 0;
        if (sk->schem_page[scur & 3].px) {
            arc_ui_blit_slice(surf, &sk->schem_page[scur & 3], x_off + 240, py + 147);
        }
        if (sk->combine_btn.px) {
            arc_ui_blit_slice(surf, &sk->combine_btn, x_off + 76, py + 335);
        }
        /* Clean solid backing panel over left sidebar scroll slots (x=10..176, y=120..326) */
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 10, py + 120, 166, 206 }, 0xFF16120Eu);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 10, py + 120, 166, 1 },   0xFF6A5430u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 10, py + 325, 166, 1 },   0xFF6A5430u);
        int spage = (scur >= 4) ? 4 : 0;
        static const char * const k_schem_tabs[8] = {
            "I. Herbology",
            "II. Chemistry",
            "III. Gun Smithy",
            "IV. Smithy",
            "V. Electrical",
            "VI. Mechanical",
            "VII. Explosives",
            "VIII. Therapeutics"
        };
        for (int b = 0; b < 4; b++) {
            int idx_tab = spage + b;
            int by_i = py + 125 + b * 49;
            int sel = (idx_tab == scur);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 14, by_i, 158, 42 },
                                  sel ? 0xFF342A1Cu : 0xFF1C1610u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 14, by_i, 158, 1 },
                                  sel ? 0xFFFFD866u : 0xFF6A5430u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 14, by_i + 41, 158, 1 },
                                  sel ? 0xFFFFD866u : 0xFF6A5430u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 14, by_i, 1, 42 },
                                  sel ? 0xFFFFD866u : 0xFF6A5430u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 171, by_i, 1, 42 },
                                  sel ? 0xFFFFD866u : 0xFF6A5430u);
            arc_ui_hud_draw_text_centered(hud, surf, k_schem_tabs[idx_tab], x_off + 93, by_i + 21,
                                          sel ? 0xFFFFEA80u : 0xFFE8DCC0u);
        }
        static const struct {
            const char *title;
            const char *desc;
            const char *comp_a;
            const char *comp_b;
            const char *result;
        } k_recipes[8] = {
            { "Healing Salve",
              "Extracts the restorative essence of Kadura Stem and Ginka Root into a potent poultice.",
              "Kadura Stem",    "Ginka Root",     "Healing Salve" },
            { "Electrolyte Charges",
              "Combines acidic solution with copper electrodes to store technological energy.",
              "Electrolyte",    "Copper Wire",    "Fatigue Restorer" },
            { "Fine Revolver",
              "Pairs a machined cylinder chamber with a rifled barrel for superior accuracy.",
              "Revolver Parts", "Fine Chamber",   "Fine Revolver" },
            { "Balanced Sword",
              "Tempers folded steel with a counter-weighted guard for rapid melee strikes.",
              "Fine Steel",     "Balanced Guard", "Fine Steel Rapier" },
            { "Charged Ring",
              "Channels voltaic charge through copper windings into a protective ring.",
              "Copper Coil",    "Capacitor",      "Charged Ring" },
            { "Clockwork Decoy",
              "Winds precision gears into a noisy mechanical lure for guards.",
              "Small Gears",    "Iron Casing",    "Clockwork Decoy" },
            { "Molotov Cocktail",
              "Seals volatile fuel with an oil-soaked wick for an incendiary blast.",
              "Fuel Vial",      "Cloth Rag",      "Molotov Cocktail" },
            { "Stimulant Elixir",
              "Concentrates botanical extracts to restore vigor and stamina.",
              "Herb Bundle",    "Cloth Rag",      "Stimulant Elixir" }
        };
        arc_ui_hud_draw_text_centered(hud, surf, k_recipes[scur].title,
                                      x_off + 387, py + 42, 0xFF281808u);
        arc_ui_hud_draw_text_wrapped(hud, surf, k_recipes[scur].desc,
                                     x_off + 248, py + 66, 278, 18, 0xFF3A2410u);

        /* Right-hand Component & Result plaques on blueprint sheet (x = 546..698) */
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 48,  150, 70 }, 0xFF201A12u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 48,  150, 1 },  0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 117, 150, 1 },  0xFF8A7040u);
        arc_ui_hud_draw_text_centered(hud, surf, "Component I", x_off + 621, py + 64, 0xFFC8A868u);
        arc_ui_hud_draw_text_centered(hud, surf, k_recipes[scur].comp_a, x_off + 621, py + 92, 0xFFF4ECD8u);

        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 132, 150, 70 }, 0xFF201A12u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 132, 150, 1 },  0xFF8A7040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 201, 150, 1 },  0xFF8A7040u);
        arc_ui_hud_draw_text_centered(hud, surf, "Component II", x_off + 621, py + 148, 0xFFC8A868u);
        arc_ui_hud_draw_text_centered(hud, surf, k_recipes[scur].comp_b, x_off + 621, py + 176, 0xFFF4ECD8u);

        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 216, 150, 114 }, 0xFF241C14u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 216, 150, 1 },   0xFFFFD866u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 546, py + 329, 150, 1 },   0xFFFFD866u);
        arc_ui_hud_draw_text_centered(hud, surf, "Crafted Result", x_off + 621, py + 232, 0xFFFFD866u);
        const arc_ui_art_slice *res_sl = hud_item_slice_for_name(sk, k_recipes[scur].result);
        if (res_sl && res_sl->px) {
            hud_blit_slice_fit_box(surf, res_sl, x_off + 597, py + 248, 48, 48);
        }
        arc_ui_hud_draw_text_centered(hud, surf, k_recipes[scur].result, x_off + 621, py + 312, 0xFFFFEA80u);
        arc_ui_hud_draw_text_centered(hud, surf,
            "1-8/Arrows: Schematic   ENTER/A or Click Gears: Craft   ESC: Close",
            x_off + 462, py + 356, 0xFF3A2410u);
        for (int t = 0; t < 8; t++) {
            if (sk->schem_tab[t].px) {
                arc_ui_blit_slice(surf, &sk->schem_tab[t], x_off + 707, py + 17 + t * 45);
            }
            if (t == scur) {
                arc_surface_fill_rect(surf, (arc_rect){ x_off + 704, py + 21 + t * 45, 3, 36 }, 0xFFFFD866u);
            }
        }
    } else if (model && model->town_map_open && sk->map_main.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF1A1612);
        hud_render_map_chrome(surf, sk, x_off, py, 1, model->town_map_zoom_out);

        /* Blit the 4 filter buttons into mapmain bottom-right sockets (x=525,557,589,621, y=py+353) */
        if (sk->mmb_chest.px) arc_ui_blit_slice(surf, &sk->mmb_chest, x_off + 525, py + 353);
        if (sk->mmb_note.px)  arc_ui_blit_slice(surf, &sk->mmb_note,  x_off + 557, py + 353);
        if (sk->mmb_ques.px)  arc_ui_blit_slice(surf, &sk->mmb_ques,  x_off + 589, py + 353);
        if (sk->mmb_skull.px) arc_ui_blit_slice(surf, &sk->mmb_skull, x_off + 621, py + 353);
        if (model->town_map_filter >= 1 && model->town_map_filter <= 4) {
            int fx_u = x_off + 525 + (model->town_map_filter - 1) * 32;
            arc_surface_fill_rect(surf, (arc_rect){ fx_u, py + 377, 23, 2 }, 0xFFFFD866u);
        }

        /* Viewport cutout (x_off+150..650, py+16..341 -> 501x326) */
        int vp_x = x_off + 150;
        int vp_y = py + 16;
        int vp_w = 501;
        int vp_h = 326;
        const char *tm_loc = (model->location_name && model->location_name[0])
                                 ? model->location_name : "Zephyr Crash Site";

        if (model->town_map_has_real && sk->town_map_view.px) {
            arc_ui_blit_slice_rect(surf, &sk->town_map_view, vp_x, vp_y, vp_w, vp_h);
            arc_surface_fill_rect(surf, (arc_rect){ vp_x, vp_y, vp_w, 1 }, 0xFF8A7040u);
            arc_surface_fill_rect(surf, (arc_rect){ vp_x, vp_y + vp_h - 1, vp_w, 1 }, 0xFF8A7040u);
            arc_surface_fill_rect(surf, (arc_rect){ vp_x, vp_y, 1, vp_h }, 0xFF8A7040u);
            arc_surface_fill_rect(surf, (arc_rect){ vp_x + vp_w - 1, vp_y, 1, vp_h }, 0xFF8A7040u);

            int flt = model->town_map_filter;
            int npoi = model->town_poi_count;
            if (npoi > 8) npoi = 8;
            for (int p = 0; p < npoi; p++) {
                int kind = model->town_poi_kind[p];
                if (flt == 1 && kind != 2) continue;
                if (flt == 2 && kind != 4) continue;
                if (flt == 3 && kind != 1) continue;
                if (flt == 4 && kind != 3) continue;
                int rx_p = model->town_poi_px[p];
                int ry_p = model->town_poi_py[p];
                if (rx_p < 8 || rx_p > vp_w - 8 || ry_p < 8 || ry_p > vp_h - 8) continue;
                int px_m = vp_x + rx_p;
                int py_m = vp_y + ry_p;
                const arc_ui_art_slice *msl = &sk->mm_loc;
                if (kind == 1 && sk->mm_ques.px)       msl = &sk->mm_ques;
                else if (kind == 2 && sk->mm_chest.px) msl = &sk->mm_chest;
                else if (kind == 3 && sk->mm_skull.px) msl = &sk->mm_skull;
                else if (kind == 4 && sk->mm_note.px)  msl = &sk->mm_note;
                else if (kind == 5 && sk->mm_wayp.px)  msl = &sk->mm_wayp;
                if (msl && msl->px) {
                    arc_ui_blit_slice(surf, msl, px_m - 6, py_m - 6);
                } else {
                    arc_surface_fill_rect(surf, (arc_rect){ px_m - 4, py_m - 4, 8, 8 }, 0xFFFFD866u);
                }
                const char *lbl = model->town_poi_labels[p];
                if (lbl && lbl[0]) {
                    int tw = 0, th = 0;
                    arc_ui_hud_measure_text(hud, lbl, &tw, &th);
                    int lx = px_m + 8;
                    int ly = py_m - 6;
                    if (lx + tw + 4 > vp_x + vp_w - 4) lx = px_m - 8 - tw;
                    if (lx < vp_x + 4) lx = vp_x + 4;
                    if (ly + th + 2 > vp_y + vp_h - 4) ly = vp_y + vp_h - 4 - th;
                    if (ly < vp_y + 4) ly = vp_y + 4;
                    hud_darken_rect_soft(surf, (arc_rect){ lx - 2, ly - 1, tw + 4, th + 2 }, 96, 2);
                    hud_draw_text_shadow(hud, surf, lbl, lx, ly, 0xFFF4ECD8u);
                }
            }

            /* Follower marker (subtle green/gold diamond if active) */
            if (model->town_p2_px >= 6 && model->town_p2_px <= vp_w - 6 &&
                model->town_p2_py >= 6 && model->town_p2_py <= vp_h - 6) {
                int p2x = vp_x + model->town_p2_px;
                int p2y = vp_y + model->town_p2_py;
                arc_surface_fill_rect(surf, (arc_rect){ p2x - 4, p2y - 1, 9, 3 }, 0xFF102010u);
                arc_surface_fill_rect(surf, (arc_rect){ p2x - 1, p2y - 4, 3, 9 }, 0xFF102010u);
                arc_surface_fill_rect(surf, (arc_rect){ p2x - 3, p2y, 7, 1 }, 0xFF60E870u);
                arc_surface_fill_rect(surf, (arc_rect){ p2x, p2y - 3, 1, 7 }, 0xFF60E870u);
            }

            /* Active player cross (mm_cross.art or crimson cross) */
            if (model->town_p1_px >= 6 && model->town_p1_px <= vp_w - 6 &&
                model->town_p1_py >= 6 && model->town_p1_py <= vp_h - 6) {
                int p1x = vp_x + model->town_p1_px;
                int p1y = vp_y + model->town_p1_py;
                if (sk->mm_cross.px) {
                    arc_ui_blit_slice(surf, &sk->mm_cross,
                                      p1x - sk->mm_cross.w / 2,
                                      p1y - sk->mm_cross.h / 2);
                } else {
                    arc_surface_fill_rect(surf, (arc_rect){ p1x - 5, p1y - 1, 11, 3 }, 0xFF200808u);
                    arc_surface_fill_rect(surf, (arc_rect){ p1x - 1, p1y - 5, 3, 11 }, 0xFF200808u);
                    arc_surface_fill_rect(surf, (arc_rect){ p1x - 4, p1y, 9, 1 }, 0xFFFF3838u);
                    arc_surface_fill_rect(surf, (arc_rect){ p1x, p1y - 4, 1, 9 }, 0xFFFF3838u);
                }
            }
        } else {
            /* Headless unit-test fallback when VFS townmap BMP tiles are absent */
            arc_surface_fill_rect(surf, (arc_rect){ vp_x + 12, vp_y + 12, vp_w - 24, vp_h - 24 }, 0xFF221C14u);
            for (int gx = 40; gx < vp_w - 24; gx += 46) {
                arc_surface_fill_rect(surf, (arc_rect){ vp_x + 12 + gx, vp_y + 12, 1, vp_h - 24 }, 0xFF2E261Au);
            }
            for (int gy = 36; gy < vp_h - 24; gy += 36) {
                arc_surface_fill_rect(surf, (arc_rect){ vp_x + 12, vp_y + 12 + gy, vp_w - 24, 1 }, 0xFF2E261Au);
            }
            arc_ui_hud_draw_text_centered(hud, surf, tm_loc, vp_x + vp_w / 2, vp_y + 44, 0xFFFFB860u);
        }

        int tm_raw_x = (model->world_pos_tx > 0) ? model->world_pos_tx : 92958;
        int tm_raw_y = (model->world_pos_ty > 0) ? model->world_pos_ty : 82592;
        int tm_w = tm_raw_x / 64;
        int tm_s = tm_raw_y / 64;
        char tm_wb[32], tm_sb[32];
        snprintf(tm_wb, sizeof tm_wb, "%d W", tm_w);
        snprintf(tm_sb, sizeof tm_sb, "%d S", tm_s);
        arc_ui_hud_draw_text_centered(hud, surf, tm_wb, x_off + 722, py + 168, 0xFFFFD866u);
        arc_ui_hud_draw_text_centered(hud, surf, tm_sb, x_off + 722, py + 201, 0xFFFFD866u);
        if (sk->map_travel_btn.px) {
            arc_ui_blit_slice(surf, &sk->map_travel_btn, x_off + 698, py + 312);
        }
    } else if (model && model->written_open && sk->writen_sidebar.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF141210);
        arc_ui_blit_slice(surf, &sk->writen_sidebar, x_off, py);
        arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->pc_win_cvr, x_off + 25, py + 24);

        int wpage = model->written_page & 3;
        const arc_ui_art_slice *wbg = &sk->note_bg;
        if (wpage == 1 && sk->book_bg.px)      wbg = &sk->book_bg;
        else if (wpage == 2 && sk->news_bg.px) wbg = &sk->news_bg;
        else if (wpage == 3 && sk->tele_bg.px) wbg = &sk->tele_bg;
        if (wbg && wbg->px) {
            arc_ui_blit_slice(surf, wbg, x_off + 132, py);
        }
        static const char * const k_wrtn_tabs[4] = {
            "I. Note",
            "II. Book",
            "III. News",
            "IV. Wire"
        };
        for (int b = 0; b < 4; b++) {
            int by_i = py + 136 + b * 48;
            int sel = (b == wpage);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 12, by_i, 108, 38 },
                                  sel ? 0xFF342A1Cu : 0xFF1C1610u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 12, by_i, 108, 1 },
                                  sel ? 0xFFFFD866u : 0xFF6A5430u);
            arc_surface_fill_rect(surf, (arc_rect){ x_off + 12, by_i + 37, 108, 1 },
                                  sel ? 0xFFFFD866u : 0xFF6A5430u);
            arc_ui_hud_draw_text_centered(hud, surf, k_wrtn_tabs[b], x_off + 66, by_i + 19,
                                          sel ? 0xFFFFEA80u : 0xFFE8DCC0u);
        }
        if (sk->wrtn_larrow.px) arc_ui_blit_slice(surf, &sk->wrtn_larrow, x_off + 168, py + 356);
        if (sk->wrtn_rarrow.px) arc_ui_blit_slice(surf, &sk->wrtn_rarrow, x_off + 748, py + 356);

        if (wpage == 0) {
            arc_ui_hud_draw_text_centered(hud, surf, "MOLOCHEAN HAND NOTE",
                                          x_off + 470, py + 58, 0xFF3A2010u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "Eliminate those creatures you sent into the world at once! Our bargain has been broke, and their mission is no longer necessary. All tracks leading to us must be covered!",
                x_off + 350, py + 90, 228, 18, 0xFF241408u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "If the Wheel Clan is ever found, the consequences would be most dire for us both.",
                x_off + 350, py + 214, 228, 18, 0xFF241408u);
            arc_ui_hud_draw_text_centered(hud, surf, "-- K'an Hua",
                                          x_off + 530, py + 286, 0xFF3A2010u);
        } else if (wpage == 1) {
            arc_ui_hud_draw_text_centered(hud, surf, "THE STEAM ENGINE: A MEMOIR",
                                          x_off + 327, py + 56, 0xFF3A2010u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "By Gilbert Bates (Tarant, 1882)\n\nIn the year 1860 I journeyed into the Stonewall Range to study the ancient Dwarven steam pumps. What I discovered forever changed the face of Arcanum.",
                x_off + 218, py + 88, 214, 20, 0xFF241408u);
            arc_ui_hud_draw_text_centered(hud, surf, "PRESTON RADCLIFFE'S RING",
                                          x_off + 577, py + 56, 0xFF3A2010u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "Inscription inside band:\n\"G.B. & P.S. - Gilbert Bates & P. Schuyler & Sons, Tarant.\"\n\nShould this ring ever return to Tarant, grant the bearer immediate audience at the Bates Estate.",
                x_off + 472, py + 88, 210, 20, 0xFF241408u);
        } else if (wpage == 2) {
            /* newsbackground.art (668x400 at x_off+132):
             * Masthead box: x=42..604 (x_off+174..736, cx=x_off+455), y=39..72 (cy=py+55)
             * Dateline bar: y=76..84 (cy=py+80)
             * 4 Columns separated by vertical rules at x=189, 320, 451 (x_off+321, 452, 583):
             *   Col 1: x_off+178 (w=136), Col 2: x_off+327 (w=118),
             *   Col 3: x_off+458 (w=118), Col 4: x_off+590 (w=140) */
            arc_ui_hud_draw_text_centered(hud, surf, "THE TARANTIAN  --  IFS ZEPHYR MIRACLE!",
                                          x_off + 455, py + 55, 0xFF1A1410u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "SURVIVOR FOUND!\n\nMere days after the tragic loss of the luxury airship IFS Zephyr on her maiden voyage from Caladon to Tarant, word has reached our offices of a lone survivor.",
                x_off + 178, py + 98, 136, 17, 0xFF241A12u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "PANARII SIGN\n\nAcolyte Virgil of the Panarii Temple claims the survivor walked unscathed from the burning wreckage high in the Stonewall Range.",
                x_off + 327, py + 98, 118, 17, 0xFF241A12u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "BATES REWARD\n\nIndustrialist Gilbert Bates has offered a substantial reward for information on the strange winged craft seen attacking the Zephyr.",
                x_off + 458, py + 98, 118, 17, 0xFF241A12u);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "SHROUDED HILLS\n\nConstable Owens reports highwaymen blocking the bridge pass south of the crash site. Travellers are urged to exercise caution.",
                x_off + 590, py + 98, 140, 17, 0xFF241A12u);
        } else {
            arc_ui_hud_draw_text_centered(hud, surf, "TARANT UNION TELEGRAPH",
                                          x_off + 466, py + 178, 0xFF24180Cu);
            arc_ui_hud_draw_text_wrapped(hud, surf,
                "TO: CONSTABLE OWENS, SHROUDED HILLS.= STOP.= ELDER JOACHIM DEPARTS FOR TARANT IMMEDIATELY.= WARN SURVIVOR OF MOLOCHEAN HAND AGENTS AT BRIDGE.= STOP.= JOACHIM.",
                x_off + 346, py + 204, 240, 18, 0xFF24180Cu);
        }
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 216, py + 360, 516, 18 }, 0xFF1C1610u);
        arc_ui_hud_draw_text_centered(hud, surf,
            "LEFT/RIGHT or 1-4: Switch Document (Note/Book/News/Wire)   ESC: Close",
            x_off + 474, py + 369, 0xFFFFD866u);
    } else if (model && model->barter_open && sk->barter_base.px && sk->inventor.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF141210);
        arc_ui_blit_slice(surf, &sk->barter_base, x_off, py);
        /* Top-left 89x89 circular hole at (16, 17): PC portrait in lns_bart.art */
        arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->lns_bart, x_off + 16, py + 17);
        /* Top-right 64x64 merchant emblem/portrait frame at (183, 33) */
        const arc_ui_art_slice *mp = (model && model->dlg_npc_icon.px)
                                         ? &model->dlg_npc_icon
                                         : (sk->npc_tech_icon.px ? &sk->npc_tech_icon
                                                                 : (sk->merchant_portrait.px ? &sk->merchant_portrait
                                                                                             : &sk->virgil_portrait));
        if (mp && mp->px) {
            hud_blit_slice_fit_box(surf, mp, x_off + 183, py + 33, 64, 64);
        }
        arc_ui_blit_slice(surf, &sk->inventor, x_off + 358, py);
        if (sk->lil_accept.px) arc_ui_blit_slice(surf, &sk->lil_accept, x_off + 282, py + 117);
        if (sk->lil_cancel.px) arc_ui_blit_slice(surf, &sk->lil_cancel, x_off + 312, py + 117);

        const char *mname = (model->barter_merchant_name && model->barter_merchant_name[0])
                                ? model->barter_merchant_name : "Merchant";
        arc_ui_hud_draw_title_centered(hud, surf, mname, x_off + 215, py + 106, 0xFFFFD866u);
        char m_gp[32];
        snprintf(m_gp, sizeof m_gp, "%d GP", model->barter_merchant_gold);
        hud_draw_text_centered_shadow(hud, surf, m_gp, x_off + 298, py + 64, 0xFFE8D8B0u);

        int bcnt = (model->barter_count > 0 && model->barter_count <= ARC_UI_BARTER_ITEMS)
                       ? (int)model->barter_count : ARC_UI_BARTER_ITEMS;
        int bcur = model->barter_cursor;
        if (bcur < 0 || bcur >= bcnt) bcur = 0;

        /* Selected merchant item name & cost inside barter.art black plaque (x_off+112..276, py+116..146) */
        const char *sel_name = (model->barter_count > 0 && model->barter_items[bcur])
                                   ? model->barter_items[bcur] : arc_ui_barter_catalog[bcur].name;
        int sel_cost = (model->barter_count > 0 && model->barter_items[bcur])
                           ? model->barter_costs[bcur] : arc_ui_barter_catalog[bcur].cost;
        char sel_short[24];
        snprintf(sel_short, sizeof sel_short, "%.18s", sel_name ? sel_name : "");
        char sel_gp[24];
        snprintf(sel_gp, sizeof sel_gp, "%d gp", sel_cost);
        hud_draw_text_shadow(hud, surf, sel_short, x_off + 114, py + 118, 0xFFFFEA80u);
        hud_draw_text_shadow(hud, surf, sel_gp,    x_off + 114, py + 132,
                             (model->pc_gold >= sel_cost) ? 0xFFFFD866u : 0xFFE06060u);

        /* Merchant 32x32 packed item sprite grid (9x6 cells starting at x_off+18, py+174) */
        {
            arc_rect brects[ARC_UI_BARTER_ITEMS];
            const arc_ui_art_slice *bslices[ARC_UI_BARTER_ITEMS];
            hud_collect_barter_rects(sk, model, x_off, py, bcnt, brects, bslices);
            for (int i = 0; i < bcnt; i++) {
                arc_rect r = brects[i];
                if (r.w <= 0 || r.h <= 0) continue;
                int sel = (i == bcur);
                if (bslices[i] && bslices[i]->px) {
                    hud_blit_slice_fit_box(surf, bslices[i], r.x, r.y, r.w, r.h);
                }
                if (sel) {
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + 1, r.y + 1, r.w - 2, 1 }, 0xFFFFD866u);
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + 1, r.y + r.h - 2, r.w - 2, 1 }, 0xFFFFD866u);
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + 1, r.y + 1, 1, r.h - 2 }, 0xFFFFD866u);
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + r.w - 2, r.y + 1, 1, r.h - 2 }, 0xFFFFD866u);
                }
            }
        }
        hud_draw_text_centered_shadow(hud, surf, "ENTER: Buy  S/Click Bag: Sell  G: Gamble  ESC: Close",
                                      x_off + 178, py + 381, 0xFFFFD866u);

        hud_render_sidebar_counters(hud, surf, model, x_off, py);

        hud_render_backpack_grid(hud, surf, sk, model, x_off, py, 0);
        arc_ui_hud_render_inventor_buttons(surf, sk, x_off, py, 1);
    } else if (model && model->loot_open && sk->loot_base.px && sk->inventor.px) {
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF141210);
        arc_ui_blit_slice(surf, &sk->loot_base, x_off, py);
        /* Exact 89x89 hole at (16, 17) and 64x64 container frame at (183, 40) in loot.art */
        arc_ui_blit_portrait_in_lens(surf, &sk->pc_portrait, &sk->lns_loot, x_off + 16, py + 17);
        if (sk->cont_body.px) {
            arc_ui_blit_slice(surf, &sk->cont_body, x_off + 183, py + 33);
        }
        if (sk->takeall_btn.px) {
            arc_ui_blit_slice(surf, &sk->takeall_btn, x_off + 286, py + 23);
        }
        arc_ui_blit_slice(surf, &sk->inventor, x_off + 358, py);

        const char *ltitle = (model->loot_title && model->loot_title[0])
                                 ? model->loot_title : "Zephyr Wreckage Chest";
        arc_ui_hud_draw_text_centered(hud, surf, ltitle, x_off + 199, py + 18, 0xFFFFD866u);

        size_t lcnt = model->loot_count;
        if (lcnt > 6) lcnt = 6;
        int lcur = model->loot_cursor;
        if (lcur < 0 || (size_t)lcur >= lcnt) lcur = 0;
        if (lcnt == 0) {
            arc_ui_hud_draw_text_centered(hud, surf, "(Container is empty)",
                                          x_off + 178, py + 210, 0xFFA89878u);
        } else {
            for (size_t i = 0; i < lcnt; i++) {
                if (model->loot_items[i]) {
                    int ly = py + 122 + (int)i * 36;
                    int sel = ((int)i == lcur);
                    arc_surface_fill_rect(surf, (arc_rect){ x_off + 26, ly, 304, 30 },
                                          sel ? 0xFF342A1Cu : 0xFF1C1610u);
                    arc_surface_fill_rect(surf, (arc_rect){ x_off + 26, ly + 29, 304, 1 },
                                          sel ? 0xFFFFD866u : 0xFF5A482Au);
                    const arc_ui_art_slice *isl = hud_loot_item_slice(sk, model, (int)i);
                    if (isl && isl->px) {
                        hud_blit_slice_fit_box(surf, isl, x_off + 32, ly + 2, 26, 26);
                    }
                    arc_ui_hud_draw_text(hud, surf, model->loot_items[i],
                                         x_off + 66, ly + 8,
                                         sel ? 0xFFFFEA80u : 0xFFE8DCC0u);
                }
            }
        }
        arc_ui_hud_draw_text_centered(hud, surf, "ENTER/A: Take Item   Click Hand: Take All",
                                      x_off + 178, py + 368, 0xFFFFD866u);

        /* Right-side backpack & gold readout */
        hud_render_sidebar_counters(hud, surf, model, x_off, py);

        size_t icnt = model->inv_count;
        if (icnt > 10) icnt = 10;
        for (size_t i = 0; i < icnt; i++) {
            if (model->inv_items[i]) {
                int iy = py + 28 + (int)i * 28;
                arc_surface_fill_rect(surf, (arc_rect){ x_off + 374, iy - 3, 308, 22 }, 0xFF1C1610u);
                arc_surface_fill_rect(surf, (arc_rect){ x_off + 374, iy + 18, 308, 1 }, 0xFF5A482Au);
                const arc_ui_art_slice *isl = hud_inv_item_slice(sk, model, (int)i);
                if (isl && isl->px) {
                    hud_blit_slice_fit_box(surf, isl, x_off + 378, iy - 2, 22, 20);
                }
                arc_ui_hud_draw_text(hud, surf, model->inv_items[i],
                                     x_off + 406, iy + 2, 0xFFE8DCC0u);
            }
        }
        arc_ui_hud_draw_text_centered(hud, surf, "BACKPACK INVENTORY (ESC to Close)",
                                      x_off + 528, py + 375, 0xFFFFD866u);
    } else if (hud->layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY &&
               sk->pdoll.px && sk->inventor.px) {
        int is_p2 = (hud->layout.overlay_owner == ARC_COOP_OWNER_P2);
        arc_rect bg = { x_off, py, 800, 400 };
        arc_surface_fill_rect(surf, bg, 0xFF141210);
        arc_ui_blit_slice(surf, &sk->pdoll, x_off, py);
        arc_ui_blit_portrait_in_lens(surf,
                                     (is_p2 && sk->virgil_portrait.px) ? &sk->virgil_portrait
                                                                       : &sk->pc_portrait,
                                     &sk->lns_papr, x_off + 11, py + 8);
        arc_ui_blit_slice(surf, &sk->inventor, x_off + 358, py);

        /* Top ornate plaque (x_off+132..344, py+16..80): 3 crisp weight/encumbrance/speed lines */
        int cur_wt = model ? model->pc_cur_wt : 0;
        int max_wt = (model && model->pc_max_wt > 0) ? model->pc_max_wt : 600;
        int spd_v  = (model && model->pc_speed > 0) ? model->pc_speed : 8;
        int64_t cw64 = (int64_t)cur_wt;
        int64_t mw64 = (int64_t)max_wt;
        const char *enc_lbl = (cw64 * 2 <= mw64) ? "none"
                            : ((cw64 * 4 <= mw64 * 3) ? "light"
                            : ((cw64 <= mw64) ? "medium" : "heavy"));
        char l1[48], l2[48], l3[72];
        if (is_p2) {
            snprintf(l1, sizeof l1, "Virgil [P2 Companion]");
            snprintf(l2, sizeof l2, "HP: %d/%d  React: %d",
                     model ? model->p2_hp : 80,
                     (model && model->p2_max_hp > 0) ? model->p2_max_hp : 80,
                     model ? model->virgil_reaction : 50);
        } else {
            snprintf(l1, sizeof l1, "Total weight: %d stone", cur_wt);
            snprintf(l2, sizeof l2, "Encumbrance: %s (%d)", enc_lbl, max_wt);
        }
        if (!is_p2 && model && model->pc_weapon_max_hp > 0) {
            snprintf(l3, sizeof l3, "Spd:%d Wep:%d/%d%s%s%s", spd_v, model->pc_weapon_hp,
                     model->pc_weapon_max_hp, model->pc_prowling ? " [STL]" : "",
                     model->pc_poisoned ? " [POIS]" : "",
                     model->pc_unconscious ? " [KO]" : "");
        } else if (!is_p2 && model && (model->pc_prowling || model->pc_poisoned || model->pc_unconscious)) {
            snprintf(l3, sizeof l3, "Speed: %d%s%s%s", spd_v,
                     model->pc_prowling ? " [STEALTH]" : "",
                     model->pc_poisoned ? " [POISON]" : "",
                     model->pc_unconscious ? " [UNCONSCIOUS]" : "");
        } else {
            snprintf(l3, sizeof l3, "Speed: %d", is_p2 ? 9 : spd_v);
        }
        uint32_t l3_col = 0xFFE6DCBEu;
        if (!is_p2 && model && model->pc_poisoned) l3_col = 0xFF7CE87Cu;
        else if (!is_p2 && model && model->pc_unconscious) l3_col = 0xFFFFB050u;
        arc_ui_hud_draw_text(hud, surf, l1, x_off + 140, py + 22, is_p2 ? 0xFF5CE6FFu : 0xFFE6DCBEu);
        arc_ui_hud_draw_text(hud, surf, l2, x_off + 140, py + 38, 0xFFE6DCBEu);
        arc_ui_hud_draw_text(hud, surf, l3, x_off + 140, py + 54, l3_col);
        (void)coop_active;

        /* Paperdoll Equipment Slots inside pdoll.art 10x7 grid (shared hud_pdoll_slot_rect table) */
        {
            const char *eq_names[9] = {
                is_p2 ? "Virgil's Staff" : ((model && model->eq_weapon && model->eq_weapon[0])     ? model->eq_weapon   : NULL),
                is_p2 ? "Robes"          : ((model && model->eq_armor && model->eq_armor[0])       ? model->eq_armor    : NULL),
                (!is_p2 && model && model->eq_boots && model->eq_boots[0])       ? model->eq_boots    : NULL,
                (!is_p2 && model && model->eq_ring && model->eq_ring[0])         ? model->eq_ring     : NULL,
                (!is_p2 && model && model->eq_ring2 && model->eq_ring2[0])       ? model->eq_ring2    : NULL,
                (!is_p2 && model && model->eq_helmet && model->eq_helmet[0])     ? model->eq_helmet   : NULL,
                (!is_p2 && model && model->eq_gauntlet && model->eq_gauntlet[0]) ? model->eq_gauntlet : NULL,
                (!is_p2 && model && model->eq_shield && model->eq_shield[0])     ? model->eq_shield   : NULL,
                (!is_p2 && model && model->eq_neck && model->eq_neck[0])         ? model->eq_neck     : NULL
            };
            const arc_ui_art_slice *eq_arts[9] = {
                (!is_p2 && model) ? &model->eq_weapon_art   : NULL,
                (!is_p2 && model) ? &model->eq_armor_art    : NULL,
                (!is_p2 && model) ? &model->eq_boots_art    : NULL,
                (!is_p2 && model) ? &model->eq_ring_art     : NULL,
                (!is_p2 && model) ? &model->eq_ring2_art    : NULL,
                (!is_p2 && model) ? &model->eq_helmet_art   : NULL,
                (!is_p2 && model) ? &model->eq_gauntlet_art : NULL,
                (!is_p2 && model) ? &model->eq_shield_art   : NULL,
                (!is_p2 && model) ? &model->eq_neck_art     : NULL
            };
            const arc_ui_art_slice *cvrs[9] = {
                &sk->cvr_weapon, &sk->cvr_armor,   &sk->cvr_boot,
                &sk->cvr_ring1,  &sk->cvr_ring2,   &sk->cvr_helmet,
                &sk->cvr_gauntlet, &sk->cvr_shield, &sk->cvr_medalion
            };
            const char *race_bg = model ? model->pc_race_bg : NULL;
            for (int s = 0; s < 9; s++) {
                arc_rect sr = hud_pdoll_slot_rect(x_off, py, s);
                if (!eq_names[s]) {
                    if (cvrs[s]->px) hud_blit_slice_skip_dark(surf, cvrs[s], sr.x, sr.y);
                } else {
                    const arc_ui_art_slice *sl = (eq_arts[s] && eq_arts[s]->px)
                                                     ? eq_arts[s]
                                                     : hud_paper_slice_for_name(sk, eq_names[s], race_bg);
                    if (sl && sl->px) {
                        hud_blit_slice_fit_box(surf, sl, sr.x, sr.y, sr.w, sr.h);
                    }
                }
            }
        }

        /* Combat stats plaque inside pdoll.art bottom arches: totalattack + DMG left, totaldefens + AC right */
        if (sk->totalattack.px) arc_ui_blit_slice(surf, &sk->totalattack, x_off + 22, py + 314);
        if (sk->totaldefens.px) arc_ui_blit_slice(surf, &sk->totaldefens, x_off + 252, py + 314);
        int st_v = (model && model->pc_stats[0] > 0) ? model->pc_stats[0] : 8;
        int dx_iv = (model && model->pc_stats[2] > 0) ? model->pc_stats[2] : 10;
        int64_t ac_v = (int64_t)((model && model->pc_ac > 0) ? model->pc_ac : 0) +
                       (int64_t)(dx_iv > 10 ? (dx_iv - 10) : 0);
        int64_t dmg_max = 4 + (int64_t)(st_v > 8 ? (st_v - 8) : 0);
        char dmg_line[32], ac_line[32];
        if (is_p2) {
            snprintf(dmg_line, sizeof dmg_line, "4-10");
            snprintf(ac_line, sizeof ac_line, "6");
        } else if (model && model->pc_dmg_max > 0) {
            int dmn = (model->pc_dmg_min > 0) ? model->pc_dmg_min : 1;
            snprintf(dmg_line, sizeof dmg_line, "%d-%d", dmn, model->pc_dmg_max);
            snprintf(ac_line, sizeof ac_line, "%lld", (long long)ac_v);
        } else {
            snprintf(dmg_line, sizeof dmg_line, "1-%lld", (long long)dmg_max);
            snprintf(ac_line, sizeof ac_line, "%lld", (long long)ac_v);
        }
        arc_ui_hud_draw_title_centered(hud, surf, dmg_line, x_off + 98,  py + 358, 0xFFF4ECD8u);
        arc_ui_hud_draw_title_centered(hud, surf, ac_line,  x_off + 234, py + 358, 0xFFF4ECD8u);

        /* Right-side readout boxes (x = x_off + 722..786, cx = 754): Gold, Arrows, Bullets, Power, Fuel */
        hud_render_sidebar_counters(hud, surf, model, x_off, py);

        hud_render_backpack_grid(hud, surf, sk, model, x_off, py, 1);
        arc_ui_hud_render_inventor_buttons(surf, sk, x_off, py, 0);
    } else if (hud->layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER &&
               sk->char_maint.px) {
        arc_ui_hud_render_char_editor(hud, surf, model, x_off, py);
    }

    /* 4. Original floating world dialogue (NPC speech over/near NPC + unnumbered yellow/white replies) */
    if (sm == ARC_HUD_STORY_DIALOGUE && !(model && model->barter_open)) {
        const arc_ui_font *df = hud_pick_dlg_font(hud);
        int row_y[ARC_HUD_MAX_REPLIES], row_h[ARC_HUD_MAX_REPLIES];
        int rx = 0, rw = 0, actual_rw = 0, row_lh = 16, top_y = 0, bot_y = 0;
        int vis_start = 0, vis_end = 0;
        hud_dlg_reply_layout(hud, model, surf->w, surf->h, row_y, row_h,
                             &rx, &rw, &actual_rw, &row_lh, &top_y, &bot_y,
                             &vis_start, &vis_end);
        if (vis_end > vis_start) {
            if (actual_rw < 80) actual_rw = 80;
            hud_darken_rect_soft(surf, (arc_rect){ rx - 14, top_y - 10,
                                                   actual_rw + 28, (bot_y - top_y) + 18 },
                                 204, 14);
            int cursor = model ? model->reply_cursor : 0;
            for (int r = vis_start; r < vis_end; r++) {
                const char *rt = (model && model->replies[r]) ? model->replies[r] : "";
                uint32_t col = (r == cursor) ? 0xFFFFE840u : 0xFFF4F0E8u;
                hud_draw_text_wrapped_shadow_font(hud, df, surf, rt, rx, row_y[r], rw, row_lh,
                                                  row_y[r] + row_h[r], 0, col, 0);
            }
        }

        hud_dlg_npc_metrics m;
        hud_dlg_npc_layout(hud, df, model, surf->w, surf->h, top_y,
                           (vis_end > vis_start), row_lh, &m);
        int npc_scroll = (model && model->dlg_npc_scroll > 0) ? model->dlg_npc_scroll : 0;
        if (npc_scroll > m.max_scroll) npc_scroll = m.max_scroll;
        int text_clip_y = m.ny + m.vis_lines * m.npc_lh;
        int dim_w = (m.actual_nw > 40 && m.actual_nw < m.npc_max_w) ? m.actual_nw : m.npc_max_w;
        hud_darken_rect_soft(surf, (arc_rect){ m.cx - dim_w / 2 - 14, m.ny - 10,
                                               dim_w + 28, m.draw_npc_h + 20 },
                             214, 14);
        hud_draw_text_wrapped_shadow_font(hud, df, surf, m.npc, m.cx, m.ny, m.npc_max_w, m.npc_lh,
                                          text_clip_y, npc_scroll, 0xFFFFFFFFu, 1);
        if (m.hint_row) {
            hud_draw_text_centered_shadow(hud, surf, "[Left/Right: scroll]", m.cx,
                                          text_clip_y, 0xFFD8C080u);
        }
    }

    /* 4b. Follower Command Context Menu (follwercomandmenu.art 136x148 + mes\follower_ui.mes) */
    if (model && model->follower_menu_open && sk->follower_cmd_menu.px) {
        int fmx = 54;
        int fmy = 48;
        arc_surface_fill_rect(surf, (arc_rect){ fmx + 6, fmy + 6, 124, 136 }, 0xFF14100Cu);
        arc_ui_blit_slice(surf, &sk->follower_cmd_menu, fmx, fmy);
        static const char * const k_fol_cmds[8] = {
            "Walk",
            "Attack",
            "Stay Close",
            "Spread Out",
            "Back Off",
            "Wait",
            "Inventory",
            "Character Sheet"
        };
        int fcur = model->follower_menu_cursor;
        if (fcur < 0 || fcur >= 8) fcur = 0;
        for (int r = 0; r < 8; r++) {
            int ry = fmy + 11 + r * 16;
            int sel = (r == fcur);
            if (sel) {
                arc_surface_fill_rect(surf, (arc_rect){ fmx + 12, ry - 1, 112, 15 }, 0xFF382C1Cu);
            }
            char line[32];
            snprintf(line, sizeof line, "%s%s",
                     (r == model->follower_cmd_state) ? "* " : "  ",
                     k_fol_cmds[r]);
            arc_ui_hud_draw_text(hud, surf, line, fmx + 16, ry,
                                 sel ? 0xFFFFEA80u : 0xFFE8DCC0u);
        }
    }

    /* 4c. Fate Point Popup (fate_base.art 250x224 + fatebut.art 18x13 + mes\fate_ui.mes) */
    if (model && model->fate_open && sk->fate_base.px) {
        int fpx = x_off + 140;
        int fpy = 44;
        arc_surface_fill_rect(surf, (arc_rect){ fpx + 6, fpy + 4, 214, 216 }, 0xFF14100Cu);
        arc_ui_blit_slice(surf, &sk->fate_base, fpx, fpy);
        static const char * const k_fate_powers[12] = {
            "Full heal now",
            "Force good reaction",
            "Critical hit next attack",
            "Crit fail next enemy hit",
            "Save against magick",
            "Spell at maximum",
            "Crit success at Gambling",
            "Crit success at Heal",
            "Crit success Pick Pocket",
            "Crit success at Repair",
            "Crit success Pick Locks",
            "Crit success Disarm Traps"
        };
        int fcur = model->fate_cursor;
        if (fcur < 0 || fcur >= 12) fcur = 0;
        for (int r = 0; r < 12; r++) {
            int ry = fpy + 4 + r * 18;
            if (r == fcur) {
                arc_surface_fill_rect(surf, (arc_rect){ fpx + 8, ry, 212, 14 }, 0xFF382C1Cu);
            }
            arc_ui_hud_draw_text(hud, surf, k_fate_powers[r], fpx + 12, ry,
                                 (r == fcur) ? 0xFFFFEA80u : 0xFFE8DCC0u);
            if (sk->fate_btn.px) {
                arc_ui_blit_slice(surf, &sk->fate_btn, fpx + 223, ry);
            }
        }
    }

    /* 4d. Bottom HUD Quick-Cast Spell Rollout (spell_ro.art 410x107) & Active Skill Rollout (skill_rot.art 410x107) */
    if (model && model->spell_rollout_open && sk->spell_ro.px) {
        int rx = x_off + 275;
        int ry = surf->h - 159 - 107;
        arc_surface_fill_rect(surf, (arc_rect){ rx + 8, ry + 18, 394, 84 }, 0xFF120E0Au);
        arc_ui_blit_slice(surf, &sk->spell_ro, rx, ry);
        static const char * const k_ro_spell_full[16] = {
            "[1] Conveyance: Unlocking Cantrip",
            "[2] White Necromancy: Minor Healing",
            "[3] Fire: Agility of Fire",
            "[4] Force: Jolt",
            "[5] Summoning: Mystical Familiar",
            "[1] Air: Vitality of Air",
            "[2] Earth: Stone Throw",
            "[3] Water: Charm Beast",
            "[4] Divination: Sense Alignment",
            "[5] Mental: Charm",
            "[1] Meta: Dispel Magick",
            "[2] Morph: Hardened Hands",
            "[3] Nature: Entangle",
            "[4] Black Necromancy: Harm",
            "[5] Phantasm: Blur Sight",
            "[1] Temporal: Magickal Slow"
        };
        int spg = model->spell_rollout_page & 3;
        int base = spg * 5;
        int pcnt = (spg == 3) ? 1 : 5;
        int scur = model->spell_rollout_cursor;
        if (scur < 0 || scur >= pcnt) scur = 0;
        for (int s = 0; s < pcnt; s++) {
            /* 5 native slot frames in spell_ro.art: x = 89 + 50*s, y = 35..67 */
            int sx = rx + 89 + s * 50;
            int sy = ry + 35;
            if (sk->splslt.px) {
                arc_ui_blit_slice(surf, &sk->splslt, sx, sy);
            }
            if (sk->spell_icon[s].px) {
                arc_ui_blit_slice(surf, &sk->spell_icon[s], sx, sy);
            }
            if (s == scur) {
                arc_surface_fill_rect(surf, (arc_rect){ sx, sy + 33, 32, 2 }, 0xFFFFD866u);
            }
        }
        /* Built-in bottom dark text bar in spell_ro.art is x=13..398, y=83..99 (center ry+91) */
        arc_ui_hud_draw_text_centered(hud, surf, k_ro_spell_full[base + scur], rx + 205, ry + 91, 0xFFFFEA80u);
        char pg_lbl[24];
        snprintf(pg_lbl, sizeof pg_lbl, "Pg %d/4 [Up/Dn]", spg + 1);
        arc_ui_hud_draw_text_centered(hud, surf, pg_lbl, rx + 205, ry + 24, 0xFFC8B898u);
    } else if (model && model->skill_rollout_open && sk->skill_rot.px) {
        int rx = x_off + 275;
        int ry = surf->h - 159 - 107;
        arc_surface_fill_rect(surf, (arc_rect){ rx + 8, ry + 14, 394, 86 }, 0xFF120E0Au);
        arc_ui_blit_slice(surf, &sk->skill_rot, rx, ry);
        int kcur = model->skill_rollout_cursor;
        if (kcur < 0 || kcur >= 8) kcur = 0;
        /* skill_rot.art: 4 category brackets centred at x = 107, 170, 233, 296;
         * each bracket feeds a pair of 28x28 skill slots below it. */
        static const int k_skl_cx[4] = { 107, 170, 233, 296 };
        /* 4 recessed category label plates (x = cx-21..cx+21, y = 16..34) */
        static const char * const k_skl_cat[4] = { "Thief", "Sneak", "Field", "Tech" };
        for (int c = 0; c < 4; c++) {
            arc_ui_hud_draw_text_centered(hud, surf, k_skl_cat[c], rx + k_skl_cx[c], ry + 25,
                                          (c == kcur / 2) ? 0xFFFFEA80u : 0xFFB8A888u);
        }
        for (int s = 0; s < 8; s++) {
            int sx = rx + k_skl_cx[s / 2] + ((s & 1) ? 1 : -29);
            int sy = ry + 38;
            if (sk->skl_all[s].px) {
                hud_blit_slice_fit_box(surf, &sk->skl_all[s], sx, sy, 28, 28);
            }
            if (s == kcur) {
                arc_surface_fill_rect(surf, (arc_rect){ sx, sy + 30, 28, 2 }, 0xFFFFD866u);
            }
        }
        static const char * const k_skl_full[8] = {
            "[1] Pick Pocket", "[2] Pick Locks", "[3] Disarm Traps", "[4] Prowling",
            "[5] Spot Trap", "[6] Heal", "[7] Repair", "[8] Craft Schematic"
        };
        /* Built-in bottom dark text bar in skill_rot.art is x=13..398, y=76..94 (center ry+85) */
        arc_ui_hud_draw_text_centered(hud, surf, k_skl_full[kcur], rx + 205, ry + 85, 0xFFFFEA80u);
    }

    /* 5. Bottom interface bar (intbotom.art 800x159) */
    if (hud->layout.cfg.compact_ui == 0 && sk->intbotom.px) {
        int bx = x_off;
        int by = surf->h - 159;
        arc_rect bot_bg = { bx, by + 8, 800, 151 };
        arc_surface_fill_rect(surf, bot_bg, 0xFF100E0C);
        arc_ui_blit_slice(surf, &sk->intbotom, bx, by);

        /* Red HP vial (28x96 at bx+14, by+33) */
        if (sk->redvial.px) {
            int skip_hp = (int)(((int64_t)(max_hp - hp) * sk->redvial.h) / max_hp);
            hud_blit_slice_clip_top(surf, &sk->redvial, bx + 14, by + 33, skip_hp);
        }
        char hp_num[16];
        snprintf(hp_num, sizeof hp_num, "%03d", hp);
        arc_ui_hud_draw_text_centered(hud, surf, hp_num, bx + 28, by + 143, 0xFFF4ECD8u);

        /* Blue Fatigue vial (28x96 at bx+758, by+33) */
        if (sk->bluvial.px) {
            int skip_ft = (int)(((int64_t)(max_ft - ft) * sk->bluvial.h) / max_ft);
            hud_blit_slice_clip_top(surf, &sk->bluvial, bx + 758, by + 33, skip_ft);
        }
        char ft_num[16];
        snprintf(ft_num, sizeof ft_num, "%03d", ft);
        arc_ui_hud_draw_text_centered(hud, surf, ft_num, bx + 772, by + 143, 0xFFF4ECD8u);

        /* Combat AP pips vs Out-of-Combat XP progress tube */
        if (model && model->combat_tb) {
            for (int p = 0; p < max_ap; p++) {
                int px_x = bx + 206 + p * 20;
                if (p < ap && sk->ap_green.px) {
                    arc_ui_blit_slice(surf, &sk->ap_green, px_x, by + 39);
                } else if (p >= ap && sk->ap_red.px) {
                    arc_ui_blit_slice(surf, &sk->ap_red, px_x, by + 39);
                } else {
                    arc_rect pip = { px_x, by + 43, 12, 4 };
                    arc_surface_fill_rect(surf, pip, (p < ap) ? 0xFF40E050 : 0xFF183818);
                }
            }
        } else {
            if (sk->xp_gauge.px) {
                arc_ui_blit_slice(surf, &sk->xp_gauge, bx + 206, by + 44);
            } else {
                arc_surface_fill_rect(surf, (arc_rect){ bx + 206, by + 44, 372, 3 }, 0xFF1A1410u);
            }
            int cur_xp = (model && model->pc_xp > 0) ? model->pc_xp : 0;
            int nxt_xp = (model && model->pc_next_xp > 0) ? model->pc_next_xp : 2100;
            int xp_fill_w = (cur_xp >= nxt_xp) ? 372 : (int)(((int64_t)cur_xp * 372) / nxt_xp);
            if (xp_fill_w > 0) {
                arc_surface_fill_rect(surf, (arc_rect){ bx + 206, by + 44, xp_fill_w, 3 }, 0xFFD84820u);
            }
        }

        /* Top 10 32x32 Hotkey Slots inside intbotom.art:
         * Preserve intbotom.art's native numbered slot plates and overlapping left/right gears;
         * blit the item icons cleanly inside slots 1..10 (inset by 6px so slot 1 clears the left gear). */
        static const int k_hk_x[10] = { 198, 237, 276, 315, 354, 418, 456, 495, 534, 573 };
        for (int h = 0; h < 10; h++) {
            if (model && (size_t)h < model->inv_count && model->inv_items[h]) {
                const arc_ui_art_slice *isl = hud_inv_item_slice(sk, model, h);
                if (isl && isl->px) {
                    int ix_pad = (h == 0) ? 7 : 4;
                    hud_blit_slice_fit_box(surf, isl, bx + k_hk_x[h] + ix_pad, by + 6, 22, 22);
                }
            }
        }

        /* Left 40x40 Action Circle (x = bx + 86..125, y = by + 16..55): Combat Button (39x39) */
        if (sk->combat_btn.px) {
            arc_ui_blit_slice(surf, &sk->combat_btn, bx + 86, by + 16);
        } else {
            arc_ui_hud_draw_text_centered(hud, surf, "CBT", bx + 106, by + 36, 0xFFFFD866u);
        }

        /* Left purse readout box (x = bx + 57..155, y = by + 65..95): coins icon + %06d gold */
        if (sk->ammo_icon_gold.px) {
            arc_ui_blit_slice(surf, &sk->ammo_icon_gold, bx + 58, by + 68);
        }
        char purse6[16];
        snprintf(purse6, sizeof purse6, "%06d", model ? model->pc_gold : 0);
        hud_draw_text_shadow(hud, surf, purse6, bx + 98, by + 74, 0xFFF4ECD8u);

        /* Two 36x36 lower-left action slots (bx+67 Heal skill, bx+113 End Turn or Rest) */
        if (sk->skl_heal_btn.px) {
            arc_ui_blit_slice(surf, &sk->skl_heal_btn, bx + 67, by + 107);
        } else if (sk->skl_all[5].px) {
            arc_ui_blit_slice(surf, &sk->skl_all[5], bx + 67, by + 107);
        } else {
            arc_ui_hud_draw_text_centered(hud, surf, "HEAL", bx + 83, by + 123, 0xFFD8C8A8u);
        }
        if (model && model->combat_tb) {
            if (sk->endturn_btn.px) {
                arc_ui_blit_slice(surf, &sk->endturn_btn, bx + 114, by + 116);
            } else {
                arc_ui_hud_draw_text_centered(hud, surf, "END", bx + 129, by + 123, 0xFFFF8866u);
            }
        } else {
            arc_surface_fill_rect(surf, (arc_rect){ bx + 113, by + 107, 34, 34 }, 0xFF1C1712u);
            arc_surface_fill_rect(surf, (arc_rect){ bx + 113, by + 107, 34, 1 }, 0xFF6A5638u);
            arc_surface_fill_rect(surf, (arc_rect){ bx + 113, by + 140, 34, 1 }, 0xFF6A5638u);
            arc_ui_hud_draw_text_centered(hud, surf, "REST", bx + 130, by + 124, 0xFFD8C8A8u);
        }

        /* Right-hand 3 Staggered 40x40 Action Circles in intbotom.art:
         *   Top-Right    (x = bx + 693..732, y = by + 15..54) -> spells_button.art (39x39)
         *   Middle-Left  (x = bx + 649..688, y = by + 53..92) -> skills_button.art (39x39)
         *   Bottom-Right (x = bx + 693..732, y = by + 98..137)-> schematics_button.art (39x39) */
        if (sk->spells_btn.px) {
            arc_ui_blit_slice(surf, &sk->spells_btn, bx + 693, by + 15);
        } else {
            arc_ui_hud_draw_text_centered(hud, surf, "MAG", bx + 713, by + 35, 0xFFFFD866u);
        }
        if (sk->skills_btn.px) {
            arc_ui_blit_slice(surf, &sk->skills_btn, bx + 649, by + 53);
        } else {
            arc_ui_hud_draw_text_centered(hud, surf, "SKL", bx + 669, by + 73, 0xFFFFD866u);
        }
        if (sk->schem_btn.px) {
            arc_ui_blit_slice(surf, &sk->schem_btn, bx + 693, by + 98);
        } else {
            arc_ui_hud_draw_text_centered(hud, surf, "TCH", bx + 713, by + 118, 0xFFFFD866u);
        }

        /* Center console (x = bx + 195..605, w = 410): NPC Inspection Card during dialogue */
        if (sm == ARC_HUD_STORY_DIALOGUE) {
            arc_surface_fill_rect(surf, (arc_rect){ bx + 206, by + 54, 388, 94 }, 0xFF0A0806u);
            if (sk->dialogue_window.px) {
                arc_ui_blit_slice(surf, &sk->dialogue_window, bx + 195, by + 49);
            }
            const arc_ui_art_slice *np = NULL;
            if (model && model->dlg_npc_icon.px) {
                np = &model->dlg_npc_icon;
            } else if (model && model->dlg_can_barter && sk->npc_tech_icon.px) {
                np = &sk->npc_tech_icon;
            } else if (sk->npc_human_icon.px) {
                np = &sk->npc_human_icon;
            } else if (model && model->dlg_can_barter && sk->merchant_portrait.px) {
                np = &sk->merchant_portrait;
            } else if (sk->virgil_portrait.px) {
                np = &sk->virgil_portrait;
            } else if (sk->pc_portrait.px) {
                np = &sk->pc_portrait;
            }
            if (model && model->dlg_npc_is_portrait) {
                arc_surface_fill_rect(surf, (arc_rect){ bx + 209, by + 62, 66, 66 }, 0xFF5A482Au);
            }
            if (np && np->px) {
                hud_blit_slice_fit_box(surf, np, bx + 210, by + 63, 64, 64);
            }
            const char *nname = (model && model->barter_open &&
                                 model->barter_merchant_name && model->barter_merchant_name[0])
                                    ? model->barter_merchant_name
                                    : ((model && model->dlg_npc_name && model->dlg_npc_name[0])
                                           ? model->dlg_npc_name : "Human Villager");
            int nreact = model ? model->dlg_npc_reaction : 50;
            const char *rlbl = (model && model->dlg_npc_reaction_label && model->dlg_npc_reaction_label[0])
                                   ? model->dlg_npc_reaction_label : "Neutral";
            int nlv = (model && model->dlg_npc_level > 0) ? model->dlg_npc_level : 1;
            int nhp = model ? model->dlg_npc_hp_pct : 100;
            int nft = model ? model->dlg_npc_ft_pct : 100;
            if (nhp < 0) nhp = 0;
            if (nhp > 100) nhp = 100;
            if (nft < 0) nft = 0;
            if (nft > 100) nft = 100;

            const arc_ui_font *tf = (hud && hud->title_font && hud->title_font->art)
                                        ? hud->title_font : (hud ? hud->font : NULL);
            hud_draw_text_shadow_font(hud, tf, surf, nname, bx + 282, by + 57, 0xFFF4ECD8u);
            char rbuf[64], lbuf[32];
            snprintf(rbuf, sizeof rbuf, "Reaction: %d (%s)", nreact, rlbl);
            snprintf(lbuf, sizeof lbuf, "Level: %d", nlv);
            hud_draw_text_shadow(hud, surf, rbuf, bx + 282, by + 79, 0xFFE8D8B0u);
            hud_draw_text_shadow(hud, surf, lbuf, bx + 516, by + 79, 0xFFE8D8B0u);

            int hp_w = (235 * nhp) / 100;
            if (sk->mes_hp_empty.px) {
                arc_ui_blit_slice(surf, &sk->mes_hp_empty, bx + 282, by + 100);
            } else {
                arc_surface_fill_rect(surf, (arc_rect){ bx + 282, by + 100, 235, 11 }, 0xFF281010u);
            }
            if (hp_w > 0) {
                if (sk->mes_hp_full.px) {
                    hud_blit_slice_clip_right(surf, &sk->mes_hp_full, bx + 282, by + 100, hp_w);
                } else {
                    arc_surface_fill_rect(surf, (arc_rect){ bx + 282, by + 102, hp_w, 7 }, 0xFFD03030u);
                }
            }
            char hpct[16], fpct[16];
            snprintf(hpct, sizeof hpct, "%d%%", nhp);
            snprintf(fpct, sizeof fpct, "%d%%", nft);
            hud_draw_text_shadow(hud, surf, hpct, bx + 524, by + 100, 0xFFFF6868u);

            int ft_w = (235 * nft) / 100;
            if (sk->mes_ft_empty.px) {
                arc_ui_blit_slice(surf, &sk->mes_ft_empty, bx + 282, by + 118);
            } else {
                arc_surface_fill_rect(surf, (arc_rect){ bx + 282, by + 118, 235, 11 }, 0xFF101830u);
            }
            if (ft_w > 0) {
                if (sk->mes_ft_full.px) {
                    hud_blit_slice_clip_right(surf, &sk->mes_ft_full, bx + 282, by + 118, ft_w);
                } else {
                    arc_surface_fill_rect(surf, (arc_rect){ bx + 282, by + 120, ft_w, 7 }, 0xFF3060E0u);
                }
            }
            hud_draw_text_shadow(hud, surf, fpct, bx + 524, by + 118, 0xFF6898FFu);
        } else {
            const char *msg = (model && model->status_line && model->status_line[0])
                                  ? model->status_line
                                  : "You awake amidst the flaming wreckage of the IFS Zephyr.";
            arc_ui_hud_draw_text_wrapped(hud, surf, msg, bx + 208, by + 54, 378, 15, 0xFFD8C8A8u);
        }
    } else if (hud->layout.cfg.compact_ui != 0) {
        /* Compact F10 mode with real vials in bottom corners */
        int by = surf->h - 104;
        if (sk->redvial.px) {
            int skip_hp = (int)(((int64_t)(max_hp - hp) * sk->redvial.h) / max_hp);
            hud_blit_slice_clip_top(surf, &sk->redvial, 12, by, skip_hp);
        }
        if (sk->bluvial.px) {
            int skip_ft = (int)(((int64_t)(max_ft - ft) * sk->bluvial.h) / max_ft);
            hud_blit_slice_clip_top(surf, &sk->bluvial, surf->w - 40, by, skip_ft);
        }
    }

    if (model && model->hp <= 0 && model->max_hp > 0 && !modal_open) {
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 200, 210, 400, 110 }, 0xFF14100Cu);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 200, 210, 400, 2 }, 0xFFD4AF37u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 200, 318, 400, 2 }, 0xFFD4AF37u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 200, 210, 2, 110 }, 0xFFD4AF37u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 598, 210, 2, 110 }, 0xFFD4AF37u);
        arc_ui_hud_draw_title_centered(hud, surf, "YOU HAVE DIED", x_off + 400, 234, 0xFFFF6868u);
        hud_draw_text_centered_shadow(hud, surf, "ENTER / A: Load Saved Game",
                                      x_off + 400, 268, 0xFFF4ECD8u);
        hud_draw_text_centered_shadow(hud, surf, "ESC / B: Return to Main Menu",
                                      x_off + 400, 290, 0xFFC8B898u);
    } else if (model && model->pc_unconscious && model->hp > 0 && !modal_open) {
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 210, 218, 380, 74 }, 0xFF14100Cu);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 210, 218, 380, 2 }, 0xFFE8A040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 210, 290, 380, 2 }, 0xFFE8A040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 210, 218, 2, 74 }, 0xFFE8A040u);
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 588, 218, 2, 74 }, 0xFFE8A040u);
        arc_ui_hud_draw_title_centered(hud, surf, "UNCONSCIOUS", x_off + 400, 240, 0xFFFFD060u);
        hud_draw_text_centered_shadow(hud, surf, "Recovering Fatigue...",
                                      x_off + 400, 270, 0xFFF4ECD8u);
    }

    /* 6. Cursor (real cursor.art or gold crosshair) */
    if (model && model->p1_cursor_active && !hud->skip_p1_cursor_draw) {
        int cx = model->p1_cursor_x;
        int cy = model->p1_cursor_y;
        if (sk->cursor_art.px) {
            arc_ui_blit_slice(surf, &sk->cursor_art, cx, cy);
        } else {
            uint32_t gold = 0xFFFFD866u;
            arc_surface_fill_rect(surf, (arc_rect){ cx, cy, 1, 1 }, gold);
            arc_surface_fill_rect(surf, (arc_rect){ cx - 8, cy, 5, 1 }, gold);
            arc_surface_fill_rect(surf, (arc_rect){ cx + 4, cy, 5, 1 }, gold);
            arc_surface_fill_rect(surf, (arc_rect){ cx, cy - 8, 1, 5 }, gold);
            arc_surface_fill_rect(surf, (arc_rect){ cx, cy + 4, 1, 5 }, gold);
        }
    }
}

int arc_ui_hud_render(arc_ui_hud *hud, arc_surface *surf, const arc_ui_hud_model *model)
{
    if (!hud || !surf || !surf->px) return ARC_UI_EINVAL;

    int rc = arc_ui_layout_frame(&hud->layout);
    if (rc != ARC_UI_OK) return rc;

    arc_hud_story_mode sm = ARC_HUD_STORY_NONE;
    if (model && model->story_mode != ARC_HUD_STORY_NONE) {
        sm = model->story_mode;
    } else if (hud->layout.story_open) {
        sm = (hud->story_mode != ARC_HUD_STORY_NONE) ? hud->story_mode : ARC_HUD_STORY_DIALOGUE;
    }

    int coop_active = hud->coop_active;
    if (model && model->coop_active) coop_active = 1;

    if (hud->skin != NULL) {
        hud_render_skinned(hud, surf, model, sm, coop_active);
        return ARC_UI_OK;
    }

    /* 1. Bottom Interface Bar (Full UI mode) */
    if (hud->layout.cfg.compact_ui == 0) {
        arc_ui_resolved_elem bar;
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_BAR, &bar) == ARC_UI_OK) {
            arc_surface_fill_rect(surf, bar.rect, 0xFF201D1A);
            arc_rect top_border = { bar.rect.x, bar.rect.y, bar.rect.w, 2 };
            arc_surface_fill_rect(surf, top_border, 0xFF5A4A35);
            arc_rect bot_border = { bar.rect.x, bar.rect.y + bar.rect.h - 2, bar.rect.w, 2 };
            arc_surface_fill_rect(surf, bot_border, 0xFF3A3022);

            int hp = model ? model->hp : 100;
            int max_hp = (model && model->max_hp > 0) ? model->max_hp : 100;
            if (hp < 0) hp = 0;
            if (hp > max_hp) hp = max_hp;
            arc_rect hp_bg = { bar.rect.x + 16, bar.rect.y + 12, 120, 16 };
            arc_surface_fill_rect(surf, hp_bg, 0xFF401010);
            int hp_fill_w = (int)(((int64_t)120 * hp) / max_hp);
            arc_rect hp_fill = { bar.rect.x + 16, bar.rect.y + 12, hp_fill_w, 16 };
            arc_surface_fill_rect(surf, hp_fill, 0xFFB82020);
            char hp_str[32];
            snprintf(hp_str, sizeof hp_str, "HP %d/%d", hp, max_hp);
            arc_ui_hud_draw_text(hud, surf, hp_str, bar.rect.x + 20, bar.rect.y + 16, 0xFFFFFFFF);

            int ft = model ? model->fatigue : 100;
            int max_ft = (model && model->max_fatigue > 0) ? model->max_fatigue : 100;
            if (ft < 0) ft = 0;
            if (ft > max_ft) ft = max_ft;
            arc_rect ft_bg = { bar.rect.x + 148, bar.rect.y + 12, 120, 16 };
            arc_surface_fill_rect(surf, ft_bg, 0xFF102040);
            int ft_fill_w = (int)(((int64_t)120 * ft) / max_ft);
            arc_rect ft_fill = { bar.rect.x + 148, bar.rect.y + 12, ft_fill_w, 16 };
            arc_surface_fill_rect(surf, ft_fill, 0xFF2060B0);
            char ft_str[32];
            snprintf(ft_str, sizeof ft_str, "FT %d/%d", ft, max_ft);
            arc_ui_hud_draw_text(hud, surf, ft_str, bar.rect.x + 152, bar.rect.y + 16, 0xFFFFFFFF);

            int ap = model ? model->ap : 12;
            int max_ap = (model && model->max_ap > 0) ? model->max_ap : 12;
            if (max_ap > 16) max_ap = 16;
            for (int p = 0; p < max_ap; p++) {
                arc_rect pip = { bar.rect.x + 280 + p * 8, bar.rect.y + 14, 6, 12 };
                uint32_t c = (p < ap) ? 0xFF30D040 : 0xFF184018;
                arc_surface_fill_rect(surf, pip, c);
            }
            char ap_str[32];
            snprintf(ap_str, sizeof ap_str, "AP %d/%d", ap, max_ap);
            arc_ui_hud_draw_text(hud, surf, ap_str, bar.rect.x + 280, bar.rect.y + 32, 0xFFD0E0D0);

            arc_rect apt_bg = { bar.rect.x + 420, bar.rect.y + 14, 140, 14 };
            arc_surface_fill_rect(surf, apt_bg, 0xFF181512);
            arc_rect apt_mid = { bar.rect.x + 420 + 69, bar.rect.y + 12, 2, 18 };
            arc_surface_fill_rect(surf, apt_mid, 0xFF706050);
            int apt = model ? model->aptitude : 0;
            if (apt < -100) apt = -100;
            if (apt > 100) apt = 100;
            int pip_x = bar.rect.x + 420 + 70 + (int)(((int64_t)apt * 65) / 100);
            arc_rect apt_pip = { pip_x - 2, bar.rect.y + 13, 5, 16 };
            uint32_t apt_c = (apt < 0) ? 0xFFC040C0 : (apt > 0) ? 0xFF40C0C0 : 0xFFFFFFFF;
            arc_surface_fill_rect(surf, apt_pip, apt_c);
            arc_ui_hud_draw_text(hud, surf, "M <---> T", bar.rect.x + 450, bar.rect.y + 32, 0xFFC0B0A0);

            int day = model ? model->day : 1;
            int hr = model ? model->hour : 12;
            int mn = model ? model->minute : 0;
            char clk_str[32];
            snprintf(clk_str, sizeof clk_str, "Day %d %02d:%02d", day, hr, mn);
            arc_ui_hud_draw_text(hud, surf, clk_str, bar.rect.x + 580, bar.rect.y + 16, 0xFFD4AF37);
            const char *cb_str = (model && model->combat_tb) ? "TB COMBAT" : "REAL-TIME";
            arc_ui_hud_draw_text(hud, surf, cb_str, bar.rect.x + 580, bar.rect.y + 32, 0xFFB0A090);
        }
    } else {
        /* 2. Compact UI Badges */
        arc_ui_resolved_elem badge_l, badge_r;
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_COMPACT_BADGE_L, &badge_l) == ARC_UI_OK) {
            arc_surface_fill_rect(surf, badge_l.rect, 0xFF201D1A);
            arc_rect b_top = { badge_l.rect.x, badge_l.rect.y, badge_l.rect.w, 2 };
            arc_surface_fill_rect(surf, b_top, 0xFF5A4A35);
            int hp = model ? model->hp : 100;
            int max_hp = (model && model->max_hp > 0) ? model->max_hp : 100;
            char hp_str[32];
            snprintf(hp_str, sizeof hp_str, "HP %d/%d", hp, max_hp);
            arc_ui_hud_draw_text(hud, surf, hp_str, badge_l.rect.x + 8, badge_l.rect.y + 8, 0xFFE04040);
            int ft = model ? model->fatigue : 100;
            int max_ft = (model && model->max_fatigue > 0) ? model->max_fatigue : 100;
            char ft_str[32];
            snprintf(ft_str, sizeof ft_str, "FT %d/%d", ft, max_ft);
            arc_ui_hud_draw_text(hud, surf, ft_str, badge_l.rect.x + 8, badge_l.rect.y + 24, 0xFF4080E0);
        }
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_COMPACT_BADGE_R, &badge_r) == ARC_UI_OK) {
            arc_surface_fill_rect(surf, badge_r.rect, 0xFF201D1A);
            arc_rect b_top = { badge_r.rect.x, badge_r.rect.y, badge_r.rect.w, 2 };
            arc_surface_fill_rect(surf, b_top, 0xFF5A4A35);
            int ap = model ? model->ap : 12;
            int max_ap = (model && model->max_ap > 0) ? model->max_ap : 12;
            char ap_str[32];
            snprintf(ap_str, sizeof ap_str, "AP %d/%d", ap, max_ap);
            arc_ui_hud_draw_text(hud, surf, ap_str, badge_r.rect.x + 8, badge_r.rect.y + 8, 0xFF30D040);
            int day = model ? model->day : 1;
            int hr = model ? model->hour : 12;
            int mn = model ? model->minute : 0;
            char clk_str[32];
            snprintf(clk_str, sizeof clk_str, "D%d %02d:%02d", day, hr, mn);
            arc_ui_hud_draw_text(hud, surf, clk_str, badge_r.rect.x + 8, badge_r.rect.y + 24, 0xFFD4AF37);
        }
    }

    /* 3. Companion P2 Action / Status Badge */
    if (coop_active) {
        arc_ui_resolved_elem p2_badge;
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_COOP_P2, &p2_badge) == ARC_UI_OK) {
            arc_surface_fill_rect(surf, p2_badge.rect, 0xFF201D1A);
            arc_rect p2_border = { p2_badge.rect.x, p2_badge.rect.y + p2_badge.rect.h - 2, p2_badge.rect.w, 2 };
            arc_surface_fill_rect(surf, p2_border, 0xFF4A6A35);
            arc_ui_hud_draw_text(hud, surf, "P2 Companion", p2_badge.rect.x + 8, p2_badge.rect.y + 6, 0xFF80E080);
            int p2_hp = model ? model->p2_hp : 80;
            int p2_max = (model && model->p2_max_hp > 0) ? model->p2_max_hp : 80;
            int p2_hp_w = (int)(((int64_t)140 * p2_hp) / p2_max);
            arc_rect p2_bar = { p2_badge.rect.x + 8, p2_badge.rect.y + 20, p2_hp_w, 12 };
            arc_surface_fill_rect(surf, p2_bar, 0xFFB82020);
            char p2_str[32];
            snprintf(p2_str, sizeof p2_str, "HP %d/%d", p2_hp, p2_max);
            arc_ui_hud_draw_text(hud, surf, p2_str, p2_badge.rect.x + 8, p2_badge.rect.y + 22, 0xFFFFFFFF);
        }
    }

    /* 4. Personal Overlay */
    if (hud->layout.overlay_kind != ARC_UI_OVERLAY_NONE) {
        arc_ui_resolved_elem pnl;
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_PERSONAL_PANEL, &pnl) == ARC_UI_OK) {
            arc_surface_fill_rect(surf, pnl.rect, 0xFF181614);
            arc_rect pnl_top = { pnl.rect.x, pnl.rect.y, pnl.rect.w, 24 };
            arc_surface_fill_rect(surf, pnl_top, 0xFF2C241C);
            char title[64];
            if (hud->layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY) {
                snprintf(title, sizeof title, "Inventory (P%d)", hud->layout.overlay_owner);
            } else {
                snprintf(title, sizeof title, "Character Sheet (P%d)", hud->layout.overlay_owner);
            }
            arc_ui_hud_draw_text(hud, surf, title, pnl.rect.x + 12, pnl.rect.y + 8, 0xFFD4AF37);
            arc_rect b_top = { pnl.rect.x, pnl.rect.y, pnl.rect.w, 2 };
            arc_rect b_bot = { pnl.rect.x, pnl.rect.y + pnl.rect.h - 2, pnl.rect.w, 2 };
            arc_rect b_left = { pnl.rect.x, pnl.rect.y, 2, pnl.rect.h };
            arc_rect b_right = { pnl.rect.x + pnl.rect.w - 2, pnl.rect.y, 2, pnl.rect.h };
            arc_surface_fill_rect(surf, b_top, 0xFF8A7A5A);
            arc_surface_fill_rect(surf, b_bot, 0xFF8A7A5A);
            arc_surface_fill_rect(surf, b_left, 0xFF8A7A5A);
            arc_surface_fill_rect(surf, b_right, 0xFF8A7A5A);
        }
    }

    /* 5. Dialogue Panel */
    if (sm == ARC_HUD_STORY_DIALOGUE) {
        arc_ui_resolved_elem dlg;
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_DIALOG_PANEL, &dlg) == ARC_UI_OK) {
            arc_surface_fill_rect(surf, dlg.rect, 0xFF1C1A18);
            arc_rect hdr = { dlg.rect.x, dlg.rect.y, dlg.rect.w, 24 };
            arc_surface_fill_rect(surf, hdr, 0xFF2A241E);
            arc_ui_hud_draw_text(hud, surf, "Dialogue (P1)", dlg.rect.x + 12, dlg.rect.y + 8, 0xFFFFD700);

            arc_rect b_top = { dlg.rect.x, dlg.rect.y, dlg.rect.w, 2 };
            arc_rect b_bot = { dlg.rect.x, dlg.rect.y + dlg.rect.h - 2, dlg.rect.w, 2 };
            arc_rect b_left = { dlg.rect.x, dlg.rect.y, 2, dlg.rect.h };
            arc_rect b_right = { dlg.rect.x + dlg.rect.w - 2, dlg.rect.y, 2, dlg.rect.h };
            arc_surface_fill_rect(surf, b_top, 0xFF9A8A6A);
            arc_surface_fill_rect(surf, b_bot, 0xFF9A8A6A);
            arc_surface_fill_rect(surf, b_left, 0xFF9A8A6A);
            arc_surface_fill_rect(surf, b_right, 0xFF9A8A6A);

            const char *npc = (model && model->npc_text) ? model->npc_text : "(No speech)";
            arc_ui_hud_draw_text(hud, surf, npc, dlg.rect.x + 16, dlg.rect.y + 36, 0xFFF0E8D8);

            arc_rect div = { dlg.rect.x + 12, dlg.rect.y + 80, dlg.rect.w - 24, 1 };
            arc_surface_fill_rect(surf, div, 0xFF5A4A35);

            size_t nreplies = (model) ? model->reply_count : 0;
            if (nreplies > ARC_HUD_MAX_REPLIES) nreplies = ARC_HUD_MAX_REPLIES;
            int cursor = (model) ? model->reply_cursor : 0;
            for (size_t r = 0; r < nreplies; r++) {
                int ry = dlg.rect.y + 92 + (int)r * 22;
                const char *reply_text = (model && model->replies[r]) ? model->replies[r] : "";
                char line[128];
                if ((int)r == cursor) {
                    arc_rect hl = { dlg.rect.x + 12, ry - 2, dlg.rect.w - 24, 18 };
                    arc_surface_fill_rect(surf, hl, 0xFF3C3220);
                    snprintf(line, sizeof line, "> %s", reply_text);
                    arc_ui_hud_draw_text(hud, surf, line, dlg.rect.x + 16, ry + 2, 0xFFFFD700);
                } else {
                    snprintf(line, sizeof line, "  %s", reply_text);
                    arc_ui_hud_draw_text(hud, surf, line, dlg.rect.x + 16, ry + 2, 0xFFC8B898);
                }
            }
        }
    } else if (sm == ARC_HUD_STORY_LOGBOOK) {
        /* 6. Logbook Panel */
        arc_ui_resolved_elem logb;
        if (arc_ui_find_resolved(&hud->layout, ARC_HUD_ELEM_LOGBOOK_PANEL, &logb) == ARC_UI_OK) {
            arc_surface_fill_rect(surf, logb.rect, 0xFF1A1816);
            arc_rect hdr = { logb.rect.x, logb.rect.y, logb.rect.w, 24 };
            arc_surface_fill_rect(surf, hdr, 0xFF2A241E);
            int qcount = model ? model->quest_count : 0;
            char log_title[64];
            snprintf(log_title, sizeof log_title, "Logbook - Quests (%d)", qcount);
            arc_ui_hud_draw_text(hud, surf, log_title, logb.rect.x + 12, logb.rect.y + 8, 0xFFD4AF37);

            arc_ui_hud_draw_text(hud, surf, "[ Quests ]   [ Rumors ]   [ Notes ]",
                                 logb.rect.x + 16, logb.rect.y + 36, 0xFFE0D8C8);
            arc_rect div = { logb.rect.x + 12, logb.rect.y + 54, logb.rect.w - 24, 1 };
            arc_surface_fill_rect(surf, div, 0xFF5A4A35);

            arc_rect b_top = { logb.rect.x, logb.rect.y, logb.rect.w, 2 };
            arc_rect b_bot = { logb.rect.x, logb.rect.y + logb.rect.h - 2, logb.rect.w, 2 };
            arc_rect b_left = { logb.rect.x, logb.rect.y, 2, logb.rect.h };
            arc_rect b_right = { logb.rect.x + logb.rect.w - 2, logb.rect.y, 2, logb.rect.h };
            arc_surface_fill_rect(surf, b_top, 0xFF8A7A5A);
            arc_surface_fill_rect(surf, b_bot, 0xFF8A7A5A);
            arc_surface_fill_rect(surf, b_left, 0xFF8A7A5A);
            arc_surface_fill_rect(surf, b_right, 0xFF8A7A5A);
        }
    }

    /* 7. Visible P1 gamepad cursor crosshair (B-130). Drawn on top of both
     * world and HUD panels/modals so handheld gamepad cursor is never obscured. */
    if (model && model->p1_cursor_active && !hud->skip_p1_cursor_draw) {
        int cx = model->p1_cursor_x;
        int cy = model->p1_cursor_y;
        uint32_t gold = 0xFFFFD866u;
        arc_surface_fill_rect(surf, (arc_rect){ cx, cy, 1, 1 }, gold);
        arc_surface_fill_rect(surf, (arc_rect){ cx - 8, cy, 5, 1 }, gold);
        arc_surface_fill_rect(surf, (arc_rect){ cx + 4, cy, 5, 1 }, gold);
        arc_surface_fill_rect(surf, (arc_rect){ cx, cy - 8, 1, 5 }, gold);
        arc_surface_fill_rect(surf, (arc_rect){ cx, cy + 4, 1, 5 }, gold);
    }

    return ARC_UI_OK;
}
