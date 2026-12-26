/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-11 960x600 / 800x600 anchored-rect UI layout engine (B-126, D-063 / D-131).
 * See src/ui/layout.h and docs/spec/ui-layout.md (§1–§13). */
#include "ui/layout.h"

#include <limits.h>
#include <string.h>

#include "fmt/fmt.h"

const char *arc_ui_strerror(int code)
{
    switch (code) {
    case ARC_UI_OK:      return "ok";
    case ARC_UI_EINVAL:  return "invalid argument";
    case ARC_UI_ERANGE:  return "out of range";
    case ARC_UI_ENOENT:  return "not found / no hit";
    case ARC_UI_EDENIED: return "denied by co-op / modality rule";
    case ARC_UI_EFULL:   return "capacity exceeded";
    default:             return "unknown ui error";
    }
}

arc_ui_cfg arc_ui_cfg_default(void)
{
    /* Handheld HighRes parity defaults (docs/spec/ui-layout.md §5).
     * Concrete MenuPosition integer->anchor ordering and asset IDs remain
     * UNVERIFIED -> B-073; menu_pos_map is caller-configurable. */
    arc_ui_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.surface_w       = ARC_UI_WIDESCREEN_W;
    cfg.surface_h       = ARC_UI_WIDESCREEN_H;
    cfg.compact_ui      = 0;
    cfg.menu_position   = 1;
    cfg.menu_pos_map[0] = ARC_UI_ANCHOR_TOP;
    cfg.menu_pos_map[1] = ARC_UI_ANCHOR_CENTER;
    cfg.menu_pos_map[2] = ARC_UI_ANCHOR_BOTTOM;
    cfg.main_menu_art   = 2;
    cfg.borders         = 1;
    cfg.dialog_font     = 2;
    cfg.logbook_font    = 1;
    cfg.logos           = 1;
    cfg.intro           = 1;
    return cfg;
}

static int valid_anchor(arc_ui_anchor a)
{
    return (int)a >= (int)ARC_UI_ANCHOR_TOP_LEFT &&
           (int)a <= (int)ARC_UI_ANCHOR_BOTTOM_RIGHT;
}

static int valid_role(arc_ui_role r)
{
    return (int)r >= (int)ARC_UI_ROLE_WORLD &&
           (int)r <= (int)ARC_UI_ROLE_MENU_BLOCK;
}

static int valid_player(int player)
{
    return player == ARC_COOP_OWNER_P1 || player == ARC_COOP_OWNER_P2;
}

static int valid_story_cat(arc_coop_owned_cat cat)
{
    return (int)cat >= (int)ARC_COOP_CAT_DIALOGUE &&
           (int)cat <= (int)ARC_COOP_CAT_SAVELOAD;
}

int arc_ui_resolve_rect(arc_ui_anchor anchor, int dx, int dy, int w, int h,
                        int surface_w, int surface_h, arc_rect *out)
{
    if (!out || !valid_anchor(anchor) || w < 0 || h < 0 ||
        surface_w <= 0 || surface_h <= 0) {
        return ARC_UI_EINVAL;
    }

    int col = (int)anchor % 3; /* 0 = Left, 1 = Center, 2 = Right  */
    int row = (int)anchor / 3; /* 0 = Top,  1 = Center, 2 = Bottom */

    int64_t ax = (col == 0) ? 0
               : (col == 1) ? ((int64_t)surface_w / 2)
                            : (int64_t)surface_w;
    int64_t ay = (row == 0) ? 0
               : (row == 1) ? ((int64_t)surface_h / 2)
                            : (int64_t)surface_h;

    int64_t align_x = (col == 0) ? 0
                    : (col == 1) ? ((int64_t)w / 2)
                                 : (int64_t)w;
    int64_t align_y = (row == 0) ? 0
                    : (row == 1) ? ((int64_t)h / 2)
                                 : (int64_t)h;

    int64_t rx = ax - align_x + (int64_t)dx;
    int64_t ry = ay - align_y + (int64_t)dy;

    if (rx < (int64_t)INT_MIN || rx > (int64_t)INT_MAX ||
        ry < (int64_t)INT_MIN || ry > (int64_t)INT_MAX ||
        rx + (int64_t)w > (int64_t)INT_MAX ||
        ry + (int64_t)h > (int64_t)INT_MAX) {
        return ARC_UI_ERANGE;
    }

    out->x = (int)rx;
    out->y = (int)ry;
    out->w = w;
    out->h = h;
    return ARC_UI_OK;
}

int arc_ui_rect_on_surface(arc_rect r, int surface_w, int surface_h)
{
    if (surface_w <= 0 || surface_h <= 0) {
        return 0;
    }
    if (r.w < 0 || r.h < 0 || r.x < 0 || r.y < 0) {
        return 0;
    }
    if ((int64_t)r.x + (int64_t)r.w > (int64_t)surface_w) {
        return 0;
    }
    if ((int64_t)r.y + (int64_t)r.h > (int64_t)surface_h) {
        return 0;
    }
    return 1;
}

static int validate_cfg(const arc_ui_cfg *cfg)
{
    if (!cfg) {
        return ARC_UI_EINVAL;
    }
    if (cfg->surface_w <= 0 || cfg->surface_h <= 0) {
        return ARC_UI_EINVAL;
    }
    if (cfg->compact_ui != 0 && cfg->compact_ui != 1) {
        return ARC_UI_EINVAL;
    }
    if (cfg->menu_position < 0 || cfg->menu_position > 2) {
        return ARC_UI_ERANGE;
    }
    for (int i = 0; i < 3; i++) {
        if (!valid_anchor(cfg->menu_pos_map[i])) {
            return ARC_UI_EINVAL;
        }
    }
    return ARC_UI_OK;
}

static int validate_elems_for_surface(const arc_ui_elem_def *elems,
                                      size_t count,
                                      const arc_ui_cfg *cfg,
                                      int surface_w, int surface_h)
{
    if (count > (size_t)ARC_UI_MAX_ELEMS) {
        return ARC_UI_EFULL;
    }
    if (count > 0 && !elems) {
        return ARC_UI_EINVAL;
    }

    for (size_t i = 0; i < count; i++) {
        const arc_ui_elem_def *d = &elems[i];
        if (!valid_anchor(d->anchor) || !valid_role(d->role)) {
            return ARC_UI_EINVAL;
        }
        if (d->w < 0 || d->h < 0) {
            return ARC_UI_EINVAL;
        }
        if (d->preset_mask == 0u ||
            (d->preset_mask & ~ARC_UI_PRESET_BOTH) != 0u) {
            return ARC_UI_EINVAL;
        }

        /* Disallow duplicate IDs within the same preset; allow full/compact
         * preset variants of the same logical ID (SA-11 §3, T-UI-5). */
        for (size_t j = 0; j < i; j++) {
            if (elems[j].id == d->id &&
                (elems[j].preset_mask & d->preset_mask) != 0u) {
                return ARC_UI_EINVAL;
            }
        }

        arc_rect tmp;
        if (d->role == ARC_UI_ROLE_MENU_BLOCK) {
            for (int mp = 0; mp < 3; mp++) {
                int rc = arc_ui_resolve_rect(cfg->menu_pos_map[mp],
                                             d->dx, d->dy, d->w, d->h,
                                             surface_w, surface_h, &tmp);
                if (rc != ARC_UI_OK) {
                    return rc;
                }
            }
        } else {
            int rc = arc_ui_resolve_rect(d->anchor, d->dx, d->dy, d->w, d->h,
                                         surface_w, surface_h, &tmp);
            if (rc != ARC_UI_OK) {
                return rc;
            }
        }
    }
    return ARC_UI_OK;
}

int arc_ui_init(arc_ui_layout *ui, const arc_ui_cfg *cfg,
                const arc_ui_elem_def *elems, size_t elem_count)
{
    if (!ui) {
        return ARC_UI_EINVAL;
    }
    int rc = validate_cfg(cfg);
    if (rc != ARC_UI_OK) {
        return rc;
    }
    rc = validate_elems_for_surface(elems, elem_count, cfg,
                                    cfg->surface_w, cfg->surface_h);
    if (rc != ARC_UI_OK) {
        return rc;
    }

    memset(ui, 0, sizeof *ui);
    ui->cfg = *cfg;
    if (elem_count > 0) {
        memcpy(ui->defs, elems, elem_count * sizeof(arc_ui_elem_def));
    }
    ui->def_count       = elem_count;
    ui->dirty           = 1;
    ui->recompute_count = 0u;
    ui->overlay_kind    = ARC_UI_OVERLAY_NONE;
    ui->overlay_owner   = 0;
    ui->story_open      = 0;
    ui->p2_story_denied = 0u;
    arc_coop_owned_init(&ui->coop, 1);
    return ARC_UI_OK;
}

int arc_ui_set_elements(arc_ui_layout *ui,
                        const arc_ui_elem_def *elems, size_t elem_count)
{
    if (!ui) {
        return ARC_UI_EINVAL;
    }
    int rc = validate_elems_for_surface(elems, elem_count, &ui->cfg,
                                        ui->cfg.surface_w, ui->cfg.surface_h);
    if (rc != ARC_UI_OK) {
        return rc;
    }

    memset(ui->defs, 0, sizeof ui->defs);
    if (elem_count > 0) {
        memcpy(ui->defs, elems, elem_count * sizeof(arc_ui_elem_def));
    }
    ui->def_count = elem_count;
    ui->dirty     = 1;
    return ARC_UI_OK;
}

int arc_ui_set_surface_size(arc_ui_layout *ui, int surface_w, int surface_h)
{
    if (!ui || surface_w <= 0 || surface_h <= 0) {
        return ARC_UI_EINVAL;
    }
    if (ui->cfg.surface_w == surface_w && ui->cfg.surface_h == surface_h) {
        return ARC_UI_OK;
    }

    int rc = validate_elems_for_surface(ui->defs, ui->def_count, &ui->cfg,
                                        surface_w, surface_h);
    if (rc != ARC_UI_OK) {
        return rc;
    }

    ui->cfg.surface_w = surface_w;
    ui->cfg.surface_h = surface_h;
    ui->dirty         = 1;
    return ARC_UI_OK;
}

int arc_ui_toggle_compact(arc_ui_layout *ui)
{
    if (!ui) {
        return ARC_UI_EINVAL;
    }
    ui->cfg.compact_ui = ui->cfg.compact_ui ? 0 : 1;
    ui->dirty          = 1;
    return ARC_UI_OK;
}

int arc_ui_set_compact(arc_ui_layout *ui, int compact_ui)
{
    if (!ui || (compact_ui != 0 && compact_ui != 1)) {
        return ARC_UI_EINVAL;
    }
    if (ui->cfg.compact_ui != compact_ui) {
        ui->cfg.compact_ui = compact_ui;
        ui->dirty          = 1;
    }
    return ARC_UI_OK;
}

int arc_ui_set_menu_position(arc_ui_layout *ui, int menu_position)
{
    if (!ui) {
        return ARC_UI_EINVAL;
    }
    if (menu_position < 0 || menu_position > 2) {
        return ARC_UI_ERANGE;
    }
    if (ui->cfg.menu_position != menu_position) {
        ui->cfg.menu_position = menu_position;
        ui->dirty             = 1;
    }
    return ARC_UI_OK;
}

int arc_ui_layout_frame(arc_ui_layout *ui)
{
    if (!ui) {
        return ARC_UI_EINVAL;
    }
    if (!ui->dirty) {
        return ARC_UI_OK;
    }

    uint32_t active_bit = ui->cfg.compact_ui ? ARC_UI_PRESET_COMPACT
                                             : ARC_UI_PRESET_FULL;

    memset(ui->resolved, 0, sizeof ui->resolved);
    size_t out_n = 0;

    for (size_t i = 0; i < ui->def_count; i++) {
        const arc_ui_elem_def *d = &ui->defs[i];
        if ((d->preset_mask & active_bit) == 0u) {
            continue;
        }

        arc_ui_anchor eff = (d->role == ARC_UI_ROLE_MENU_BLOCK)
                          ? ui->cfg.menu_pos_map[ui->cfg.menu_position]
                          : d->anchor;

        arc_rect r;
        int rc = arc_ui_resolve_rect(eff, d->dx, d->dy, d->w, d->h,
                                     ui->cfg.surface_w, ui->cfg.surface_h, &r);
        if (rc != ARC_UI_OK) {
            return rc;
        }

        arc_ui_resolved_elem *re = &ui->resolved[out_n++];
        re->id               = d->id;
        re->rect             = r;
        re->z_order          = d->z_order;
        re->role             = d->role;
        re->effective_anchor = eff;
        re->table_index      = (uint32_t)i;
        re->on_surface       = arc_ui_rect_on_surface(r,
                                                      ui->cfg.surface_w,
                                                      ui->cfg.surface_h);
    }

    ui->resolved_count = out_n;
    ui->dirty          = 0;
    ui->recompute_count++;
    return ARC_UI_OK;
}

int arc_ui_layout_get(arc_ui_layout *ui,
                      const arc_ui_resolved_elem **elems_out,
                      size_t *count_out)
{
    if (!ui || !elems_out || !count_out) {
        return ARC_UI_EINVAL;
    }
    int rc = arc_ui_layout_frame(ui);
    if (rc != ARC_UI_OK) {
        return rc;
    }
    *elems_out = ui->resolved;
    *count_out = ui->resolved_count;
    return ARC_UI_OK;
}

int arc_ui_find_resolved(const arc_ui_layout *ui, int32_t id,
                         arc_ui_resolved_elem *out)
{
    if (!ui || !out) {
        return ARC_UI_EINVAL;
    }
    if (ui->dirty) {
        return ARC_UI_EINVAL;
    }
    for (size_t i = 0; i < ui->resolved_count; i++) {
        if (ui->resolved[i].id == id) {
            *out = ui->resolved[i];
            return ARC_UI_OK;
        }
    }
    return ARC_UI_ENOENT;
}

int arc_ui_device_to_internal(int surface_w, int surface_h,
                              int out_w, int out_h,
                              int cursor_x, int cursor_y,
                              int *ix_out, int *iy_out)
{
    if (!ix_out || !iy_out ||
        surface_w <= 0 || surface_h <= 0 || out_w <= 0 || out_h <= 0) {
        return 0;
    }

    arc_rect fit = arc_present_fit(surface_w, surface_h, out_w, out_h);
    if (fit.w <= 0 || fit.h <= 0) {
        return 0;
    }

    int64_t cx  = (int64_t)cursor_x;
    int64_t cy  = (int64_t)cursor_y;
    int64_t fx0 = (int64_t)fit.x;
    int64_t fy0 = (int64_t)fit.y;
    int64_t fx1 = fx0 + (int64_t)fit.w;
    int64_t fy1 = fy0 + (int64_t)fit.h;

    if (cx < fx0 || cx >= fx1 || cy < fy0 || cy >= fy1) {
        return 0; /* pillarbox / letterbox bar or outside output window */
    }

    int64_t ix = ((cx - fx0) * (int64_t)surface_w) / (int64_t)fit.w;
    int64_t iy = ((cy - fy0) * (int64_t)surface_h) / (int64_t)fit.h;

    if (ix < 0) {
        ix = 0;
    } else if (ix >= (int64_t)surface_w) {
        ix = (int64_t)surface_w - 1;
    }

    if (iy < 0) {
        iy = 0;
    } else if (iy >= (int64_t)surface_h) {
        iy = (int64_t)surface_h - 1;
    }

    *ix_out = (int)ix;
    *iy_out = (int)iy;
    return 1;
}

int arc_ui_hit_test(arc_ui_layout *ui, int out_w, int out_h,
                    int cursor_x, int cursor_y, int player,
                    arc_ui_hit *hit_out)
{
    if (!ui || !hit_out || !valid_player(player)) {
        return ARC_UI_EINVAL;
    }

    int rc = arc_ui_layout_frame(ui);
    if (rc != ARC_UI_OK) {
        return rc;
    }

    int ix = 0;
    int iy = 0;
    if (!arc_ui_device_to_internal(ui->cfg.surface_w, ui->cfg.surface_h,
                                   out_w, out_h, cursor_x, cursor_y,
                                   &ix, &iy)) {
        return ARC_UI_ENOENT;
    }

    int found = 0;
    arc_ui_resolved_elem best;
    memset(&best, 0, sizeof best);

    for (size_t i = 0; i < ui->resolved_count; i++) {
        const arc_ui_resolved_elem *e = &ui->resolved[i];
        if (e->rect.w <= 0 || e->rect.h <= 0) {
            continue;
        }
        int64_t x0 = (int64_t)e->rect.x;
        int64_t y0 = (int64_t)e->rect.y;
        int64_t x1 = x0 + (int64_t)e->rect.w;
        int64_t y1 = y0 + (int64_t)e->rect.h;

        if ((int64_t)ix >= x0 && (int64_t)ix < x1 &&
            (int64_t)iy >= y0 && (int64_t)iy < y1) {
            /* >= breaks equal z_order ties in favour of later table index. */
            if (!found || e->z_order >= best.z_order) {
                best  = *e;
                found = 1;
            }
        }
    }

    if (!found) {
        return ARC_UI_ENOENT;
    }

    /* SA-11 §9 / SA-19 (D-058) co-op story-UI lockout & overlay ownership. */
    if (best.role == ARC_UI_ROLE_STORY_UI) {
        arc_coop_owned_cat cat =
            (ui->coop.active_surface < (unsigned)ARC_COOP_CAT_COUNT)
                ? (arc_coop_owned_cat)ui->coop.active_surface
                : ARC_COOP_CAT_DIALOGUE;
        arc_coop_owned_verdict v = arc_coop_owned_ask(
            &ui->coop, player, cat, ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1);
        if (v != ARC_COOP_OWN_ALLOW) {
            if (player == ARC_COOP_OWNER_P2) {
                ui->p2_story_denied++;
            }
            return ARC_UI_EDENIED;
        }
    } else if (ui->story_open && player == ARC_COOP_OWNER_P2) {
        /* P2 cannot act through the covered world while a story UI is open. */
        arc_coop_owned_cat cat =
            (ui->coop.active_surface < (unsigned)ARC_COOP_CAT_COUNT)
                ? (arc_coop_owned_cat)ui->coop.active_surface
                : ARC_COOP_CAT_DIALOGUE;
        (void)arc_coop_owned_ask(&ui->coop, ARC_COOP_OWNER_P2, cat,
                                 ARC_COOP_VERB_CONFIRM, ARC_COOP_OWNER_P1);
        ui->p2_story_denied++;
        return ARC_UI_EDENIED;
    } else if (best.role == ARC_UI_ROLE_PERSONAL_OVERLAY) {
        if (ui->overlay_owner != 0 && player != ui->overlay_owner) {
            return ARC_UI_EDENIED;
        }
    }

    hit_out->elem = best;
    hit_out->ix   = ix;
    hit_out->iy   = iy;
    return ARC_UI_OK;
}

int arc_ui_open_personal_overlay(arc_ui_layout *ui, int player,
                                 arc_ui_overlay_kind overlay_kind)
{
    if (!ui || !valid_player(player) ||
        (overlay_kind != ARC_UI_OVERLAY_INVENTORY &&
         overlay_kind != ARC_UI_OVERLAY_CHARACTER)) {
        return ARC_UI_EINVAL;
    }

    if (ui->story_open) {
        if (player == ARC_COOP_OWNER_P2) {
            arc_coop_owned_cat cat =
                (ui->coop.active_surface < (unsigned)ARC_COOP_CAT_COUNT)
                    ? (arc_coop_owned_cat)ui->coop.active_surface
                    : ARC_COOP_CAT_DIALOGUE;
            (void)arc_coop_owned_ask(&ui->coop, ARC_COOP_OWNER_P2, cat,
                                     ARC_COOP_VERB_SHORTCUT, ARC_COOP_OWNER_P1);
            ui->p2_story_denied++;
        }
        return ARC_UI_EDENIED;
    }

    if (ui->overlay_kind != ARC_UI_OVERLAY_NONE &&
        ui->overlay_owner == ARC_COOP_OWNER_P1 &&
        player == ARC_COOP_OWNER_P2) {
        (void)arc_coop_owned_ask(&ui->coop, ARC_COOP_OWNER_P2,
                                 ARC_COOP_CAT_OVERLAY, ARC_COOP_VERB_NAV,
                                 ARC_COOP_OWNER_P1);
        return ARC_UI_EDENIED;
    }

    (void)arc_coop_owned_ask(&ui->coop, player, ARC_COOP_CAT_OVERLAY,
                             ARC_COOP_VERB_NAV, player);
    ui->overlay_kind  = overlay_kind;
    ui->overlay_owner = player;
    return ARC_UI_OK;
}

int arc_ui_close_personal_overlay(arc_ui_layout *ui, int player)
{
    if (!ui || !valid_player(player)) {
        return ARC_UI_EINVAL;
    }
    if (ui->overlay_kind == ARC_UI_OVERLAY_NONE) {
        return ARC_UI_OK;
    }
    if (player == ARC_COOP_OWNER_P2 &&
        ui->overlay_owner == ARC_COOP_OWNER_P1) {
        return ARC_UI_EDENIED;
    }
    ui->overlay_kind  = ARC_UI_OVERLAY_NONE;
    ui->overlay_owner = 0;
    return ARC_UI_OK;
}

int arc_ui_open_story_ui(arc_ui_layout *ui, int player,
                         arc_coop_owned_cat cat)
{
    if (!ui || !valid_player(player) || !valid_story_cat(cat)) {
        return ARC_UI_EINVAL;
    }
    if (player == ARC_COOP_OWNER_P2) {
        (void)arc_coop_owned_ask(&ui->coop, ARC_COOP_OWNER_P2, cat,
                                 ARC_COOP_VERB_NAV, ARC_COOP_OWNER_P1);
        ui->p2_story_denied++;
        return ARC_UI_EDENIED;
    }
    if (arc_coop_owned_open(&ui->coop, cat) != 0) {
        return ARC_UI_EINVAL;
    }
    ui->story_open    = 1;
    ui->overlay_kind  = ARC_UI_OVERLAY_NONE;
    ui->overlay_owner = 0;
    return ARC_UI_OK;
}

int arc_ui_close_story_ui(arc_ui_layout *ui, int player)
{
    if (!ui || !valid_player(player)) {
        return ARC_UI_EINVAL;
    }
    if (player == ARC_COOP_OWNER_P2) {
        if (ui->story_open) {
            arc_coop_owned_cat cat =
                (ui->coop.active_surface < (unsigned)ARC_COOP_CAT_COUNT)
                    ? (arc_coop_owned_cat)ui->coop.active_surface
                    : ARC_COOP_CAT_DIALOGUE;
            (void)arc_coop_owned_ask(&ui->coop, ARC_COOP_OWNER_P2, cat,
                                     ARC_COOP_VERB_CANCEL, ARC_COOP_OWNER_P1);
        }
        ui->p2_story_denied++;
        return ARC_UI_EDENIED;
    }
    if (ui->story_open) {
        (void)arc_coop_owned_close(&ui->coop);
        ui->story_open = 0;
    }
    return ARC_UI_OK;
}

/* ---- Font ART glyph lookup & pen-advance stub (SA-11 §11, T-UI-7) ------- */

void arc_ui_font_map_clear(int32_t code_to_frame[ARC_UI_FONT_CODE_COUNT])
{
    if (!code_to_frame) {
        return;
    }
    for (int i = 0; i < ARC_UI_FONT_CODE_COUNT; i++) {
        code_to_frame[i] = -1;
    }
}

int arc_ui_font_init(arc_ui_font *font, const arc_art *art,
                     const int32_t code_to_frame[ARC_UI_FONT_CODE_COUNT],
                     int32_t kerning, int32_t fallback_advance)
{
    if (!font || !art || !art->buf || !code_to_frame) {
        return ARC_UI_EINVAL;
    }
    if ((art->hdr.flags & ARC_ART_FLAG_FONT) == 0u) {
        return ARC_UI_EINVAL;
    }
    if (fallback_advance < 0) {
        return ARC_UI_EINVAL;
    }

    memset(font, 0, sizeof *font);
    font->art              = art;
    font->kerning          = kerning;
    font->fallback_advance = fallback_advance;
    memcpy(font->code_to_frame, code_to_frame, sizeof font->code_to_frame);

    font->palette_slot = 0;
    for (int s = 0; s < 4; s++) {
        if (art->palette_present[s]) {
            font->palette_slot = s;
            break;
        }
    }
    return ARC_UI_OK;
}

int arc_ui_font_layout_line(const arc_ui_font *font,
                            const uint8_t *text, size_t len,
                            int start_x, int start_y,
                            arc_ui_glyph_pos *glyphs_out, size_t glyphs_cap,
                            size_t *glyphs_written_out,
                            arc_ui_text_metrics *metrics_out)
{
    if (!font || !font->art || !font->art->buf ||
        (font->art->hdr.flags & ARC_ART_FLAG_FONT) == 0u) {
        return ARC_UI_EINVAL;
    }
    if (len > 0 && !text) {
        return ARC_UI_EINVAL;
    }
    if (glyphs_out == NULL && glyphs_cap > 0) {
        return ARC_UI_EINVAL;
    }

    int64_t pen_x    = (int64_t)start_x;
    int     max_h    = 0;
    size_t  mapped   = 0;
    size_t  unmapped = 0;
    size_t  written  = 0;
    uint32_t nframes = font->art->hdr.frames;

    for (size_t i = 0; i < len; i++) {
        uint8_t c    = text[i];
        int32_t fidx = font->code_to_frame[c];

        /* Unmapped or out-of-range frame index: count & advance safely without
         * ever reading past the ART frame-header table (SA-11 §11, T-UI-7). */
        if (fidx < 0 || (uint64_t)fidx >= (uint64_t)nframes) {
            unmapped++;
            pen_x += (int64_t)font->fallback_advance;
            if (pen_x < (int64_t)INT_MIN || pen_x > (int64_t)INT_MAX) {
                return ARC_UI_ERANGE;
            }
            continue;
        }

        arc_art_frame fhdr;
        if (arc_art_frame_header(font->art, (uint32_t)fidx, &fhdr) != ARC_FMT_OK) {
            return ARC_UI_EINVAL;
        }
        if (fhdr.width > (uint32_t)INT_MAX || fhdr.height > (uint32_t)INT_MAX) {
            return ARC_UI_ERANGE;
        }

        if (glyphs_out) {
            if (written >= glyphs_cap) {
                return ARC_UI_EFULL;
            }
            glyphs_out[written].code      = c;
            glyphs_out[written].frame_idx = (uint32_t)fidx;
            glyphs_out[written].pen_x     = (int)pen_x;
            glyphs_out[written].pen_y     = start_y;
            glyphs_out[written].width     = (int)fhdr.width;
            glyphs_out[written].height    = (int)fhdr.height;
            written++;
        }

        mapped++;
        if ((int)fhdr.height > max_h) {
            max_h = (int)fhdr.height;
        }

        pen_x += (int64_t)fhdr.width + (int64_t)font->kerning;
        if (pen_x < (int64_t)INT_MIN || pen_x > (int64_t)INT_MAX) {
            return ARC_UI_ERANGE;
        }
    }

    int64_t total_adv = pen_x - (int64_t)start_x;
    if (total_adv < (int64_t)INT_MIN || total_adv > (int64_t)INT_MAX) {
        return ARC_UI_ERANGE;
    }

    if (glyphs_written_out) {
        *glyphs_written_out = written;
    }
    if (metrics_out) {
        metrics_out->advance_x      = (int)total_adv;
        metrics_out->max_height     = max_h;
        metrics_out->mapped_glyphs  = mapped;
        metrics_out->unmapped_codes = unmapped;
    }
    return ARC_UI_OK;
}

int arc_ui_font_measure_span(const arc_ui_font *font,
                             const uint8_t *text, size_t len,
                             arc_ui_text_metrics *metrics_out)
{
    if (!metrics_out) {
        return ARC_UI_EINVAL;
    }
    return arc_ui_font_layout_line(font, text, len, 0, 0,
                                   NULL, 0, NULL, metrics_out);
}

static void flip_rows_vertical(uint8_t *buf, uint32_t w, uint32_t h)
{
    if (w == 0u || h <= 1u) {
        return;
    }
    for (uint32_t r = 0; r < h / 2u; r++) {
        uint8_t *top = buf + (size_t)r * (size_t)w;
        uint8_t *bot = buf + (size_t)(h - 1u - r) * (size_t)w;
        for (uint32_t x = 0; x < w; x++) {
            uint8_t tmp = top[x];
            top[x]      = bot[x];
            bot[x]      = tmp;
        }
    }
}

int arc_ui_font_draw_line(const arc_ui_font *font,
                          arc_surface *dst,
                          const uint8_t *text, size_t len,
                          int x, int y,
                          uint8_t *scratch, size_t scratch_len,
                          arc_ui_text_metrics *metrics_out)
{
    if (!font || !font->art || !font->art->buf ||
        (font->art->hdr.flags & ARC_ART_FLAG_FONT) == 0u ||
        !dst || !dst->px || (len > 0 && !text) ||
        (scratch_len > 0 && !scratch)) {
        return ARC_UI_EINVAL;
    }

    uint32_t pal[256];
    if (arc_art_palette(font->art, font->palette_slot, pal) != ARC_FMT_OK) {
        return ARC_UI_EINVAL;
    }

    int64_t  pen_x    = (int64_t)x;
    int      max_h    = 0;
    size_t   mapped   = 0;
    size_t   unmapped = 0;
    uint32_t nframes  = font->art->hdr.frames;

    for (size_t i = 0; i < len; i++) {
        uint8_t c    = text[i];
        int32_t fidx = font->code_to_frame[c];

        if (fidx < 0 || (uint64_t)fidx >= (uint64_t)nframes) {
            unmapped++;
            pen_x += (int64_t)font->fallback_advance;
            if (pen_x < (int64_t)INT_MIN || pen_x > (int64_t)INT_MAX) {
                return ARC_UI_ERANGE;
            }
            continue;
        }

        arc_art_frame fhdr;
        if (arc_art_frame_header(font->art, (uint32_t)fidx, &fhdr) != ARC_FMT_OK) {
            return ARC_UI_EINVAL;
        }
        if (fhdr.width > (uint32_t)INT_MAX || fhdr.height > (uint32_t)INT_MAX) {
            return ARC_UI_ERANGE;
        }

        uint64_t px = (uint64_t)fhdr.width * (uint64_t)fhdr.height;
        if (px > (uint64_t)scratch_len || (px > 0u && !scratch)) {
            return ARC_UI_EFULL;
        }

        if (px > 0u) {
            if (arc_art_decode_frame(font->art, (uint32_t)fidx,
                                     scratch, scratch_len) != ARC_FMT_OK) {
                return ARC_UI_EINVAL;
            }
            flip_rows_vertical(scratch, fhdr.width, fhdr.height);

            arc_indexed src;
            src.idx    = scratch;
            src.w      = (int)fhdr.width;
            src.h      = (int)fhdr.height;
            src.pal    = pal;
            src.key_on = 1;
            src.key    = 0u;
            arc_surface_blit_indexed(dst, &src, (int)pen_x, y);
        }

        mapped++;
        if ((int)fhdr.height > max_h) {
            max_h = (int)fhdr.height;
        }

        pen_x += (int64_t)fhdr.width + (int64_t)font->kerning;
        if (pen_x < (int64_t)INT_MIN || pen_x > (int64_t)INT_MAX) {
            return ARC_UI_ERANGE;
        }
    }

    int64_t total_adv = pen_x - (int64_t)x;
    if (total_adv < (int64_t)INT_MIN || total_adv > (int64_t)INT_MAX) {
        return ARC_UI_ERANGE;
    }

    if (metrics_out) {
        metrics_out->advance_x      = (int)total_adv;
        metrics_out->max_height     = max_h;
        metrics_out->mapped_glyphs  = mapped;
        metrics_out->unmapped_codes = unmapped;
    }
    return ARC_UI_OK;
}
