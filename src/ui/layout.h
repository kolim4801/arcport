/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-11 960x600 / 800x600 anchored-rect UI layout engine (B-126, D-063 / D-131).
 *
 * Pure, deterministic, integer-only, zero-heap C11 UI layout, inverse-fit
 * hit-testing, personal-overlay / story-UI co-op modality, and Font-ART glyph
 * lookup stub per docs/spec/ui-layout.md (§1–§13) and
 * docs/spec/player-owned-actions.md (SA-19 / D-058).
 *
 * Clean-room boundary (LEGAL.md §3, Role: impl):
 *   - No per-element pixel coordinates, font IDs, codepage maps, or asset
 *     selectors from the original/HighRes data are hardcoded here; all real
 *     tables remain UNVERIFIED -> B-073 / B-068 / B-032 and enter strictly as
 *     caller-supplied configuration and element tables.
 *   - Zero heap allocation (all state is caller-owned), zero floating-point
 *     math (D-025 / D-026), zero abort on invalid input (checked 64-bit
 *     integer arithmetic + negative ARC_UI_E* error returns).
 */
#ifndef ARCPORT_UI_LAYOUT_H
#define ARCPORT_UI_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#include "coop/owned.h"      /* ARC_COOP_OWNER_P1/P2, arc_coop_owned */
#include "core/compositor.h" /* arc_surface */
#include "core/present.h"    /* arc_rect, arc_present_fit */
#include "fmt/art.h"         /* arc_art, ARC_ART_FLAG_FONT */

/* ---- Error codes (never abort; no partial mutation on error) ------------ */
enum {
    ARC_UI_OK      =  0,
    ARC_UI_EINVAL  = -1, /* NULL pointer or invalid argument / enum / flags   */
    ARC_UI_ERANGE  = -2, /* out-of-range selector or checked 64-bit overflow  */
    ARC_UI_ENOENT  = -3, /* no hit (outside fit / pillarbox / empty region)   */
    ARC_UI_EDENIED = -4, /* rejected by co-op story-UI lockout or modality    */
    ARC_UI_EFULL   = -5  /* element count or caller output buffer exceeded    */
};

/* Short, static description of an ARC_UI_* status code (never NULL). */
const char *arc_ui_strerror(int code);

/* ---- Base internal surface sizes (SA-11 §1, D-006 / D-016) -------------- */
enum {
    ARC_UI_WIDESCREEN_W = 960, /* 16:10 HighRes handheld parity default       */
    ARC_UI_WIDESCREEN_H = 600,
    ARC_UI_NARROW_W     = 800, /* 4:3 narrow option, pillarboxed on 16:10     */
    ARC_UI_NARROW_H     = 600,

    ARC_UI_MAX_ELEMS       = 64,  /* max element rows in one layout table     */
    ARC_UI_FONT_CODE_COUNT = 256  /* single-byte code space (A3 / B-068)      */
};

/* ---- 9-anchor placement model (SA-11 §4) -------------------------------- */
typedef enum {
    ARC_UI_ANCHOR_TOP_LEFT     = 0,
    ARC_UI_ANCHOR_TOP          = 1,
    ARC_UI_ANCHOR_TOP_RIGHT    = 2,
    ARC_UI_ANCHOR_LEFT         = 3,
    ARC_UI_ANCHOR_CENTER       = 4,
    ARC_UI_ANCHOR_RIGHT        = 5,
    ARC_UI_ANCHOR_BOTTOM_LEFT  = 6,
    ARC_UI_ANCHOR_BOTTOM       = 7,
    ARC_UI_ANCHOR_BOTTOM_RIGHT = 8
} arc_ui_anchor;

/* ---- Full vs Compact UI preset bitmask (SA-11 §3, F10 toggle) ----------- */
#define ARC_UI_PRESET_FULL    1u
#define ARC_UI_PRESET_COMPACT 2u
#define ARC_UI_PRESET_BOTH    (ARC_UI_PRESET_FULL | ARC_UI_PRESET_COMPACT)

/* ---- Semantic UI element role (SA-11 §5, §8, §9; SA-19 / D-058) --------- */
typedef enum {
    ARC_UI_ROLE_WORLD            = 0, /* scrolling isometric viewport         */
    ARC_UI_ROLE_HUD              = 1, /* interface bar / clock / AP / hotbar  */
    ARC_UI_ROLE_PERSONAL_OVERLAY = 2, /* inventory / character sheet          */
    ARC_UI_ROLE_COMPANION_ACTION = 3, /* P2-permitted companion UI region     */
    ARC_UI_ROLE_STORY_UI         = 4, /* P1-only dialogue/quest/travel/save   */
    ARC_UI_ROLE_MENU_BLOCK       = 5  /* main-menu block anchored by MenuPos  */
} arc_ui_role;

/* ---- One-at-a-time personal overlay modality (SA-11 §9, D-058) ---------- */
typedef enum {
    ARC_UI_OVERLAY_NONE      = 0,
    ARC_UI_OVERLAY_INVENTORY = 1,
    ARC_UI_OVERLAY_CHARACTER = 2
} arc_ui_overlay_kind;

/* ---- Startup HighRes / UI configuration (SA-11 §5, §6) ------------------
 * Integer selectors read once at startup. Concrete integer->asset and
 * MenuPosition integer->anchor orderings are UNVERIFIED -> B-073; callers
 * supply `menu_pos_map[3]` so no mapping is guessed in code. */
typedef struct {
    int           surface_w;       /* > 0 internal surface width (e.g. 960)   */
    int           surface_h;       /* > 0 internal surface height (e.g. 600)  */
    int           compact_ui;      /* 0 = full preset, 1 = compact (F10)      */
    int           menu_position;   /* 0..2 selector into menu_pos_map         */
    arc_ui_anchor menu_pos_map[3]; /* configurable 0/1/2 -> anchor (B-073)    */
    int           main_menu_art;   /* MainMenuArt backdrop selector (B-073)   */
    int           borders;         /* Borders art-set selector (B-073)        */
    int           dialog_font;     /* DialogFont selector (B-073)             */
    int           logbook_font;    /* LogbookFont selector (B-073)            */
    int           logos;           /* Logos gate (0 = skip, 1 = play)         */
    int           intro;           /* Intro gate (0 = skip, 1 = play)         */
} arc_ui_cfg;

/* Return handheld HighRes parity defaults (960x600, full UI, provisional
 * menu_pos_map = { TOP, CENTER, BOTTOM } citing B-073). */
arc_ui_cfg arc_ui_cfg_default(void);

/* ---- Data-driven anchored-rect descriptor (SA-11 §4) -------------------- */
typedef struct {
    int32_t       id;          /* caller-defined element identifier           */
    arc_ui_anchor anchor;      /* base anchor (overridden by MENU_BLOCK)      */
    int           dx, dy;      /* signed pixel offset from anchor origin      */
    int           w, h;        /* element size in internal pixels (>= 0)      */
    int           z_order;     /* higher draws/hits on top; tie -> later idx  */
    uint32_t      preset_mask; /* non-zero mask in ARC_UI_PRESET_BOTH         */
    arc_ui_role   role;        /* semantic role for MenuPosition & co-op gate */
} arc_ui_elem_def;

/* ---- Cached resolved element entry (SA-11 §4, §10) ---------------------- */
typedef struct {
    int32_t       id;
    arc_rect      rect;
    int           z_order;
    arc_ui_role   role;
    arc_ui_anchor effective_anchor;
    uint32_t      table_index;
    int           on_surface;  /* 1 iff rect lies completely inside W x H     */
} arc_ui_resolved_elem;

/* ---- Hit-test result (SA-11 §8, §9) ------------------------------------- */
typedef struct {
    arc_ui_resolved_elem elem;
    int                  ix; /* mapped internal-surface x in [0, surface_w)   */
    int                  iy; /* mapped internal-surface y in [0, surface_h)   */
} arc_ui_hit;

/* ---- Caller-owned compute-once UI layout & modality context (§9, §10) --- */
typedef struct {
    arc_ui_cfg           cfg;
    arc_ui_elem_def      defs[ARC_UI_MAX_ELEMS];
    size_t               def_count;
    arc_ui_resolved_elem resolved[ARC_UI_MAX_ELEMS];
    size_t               resolved_count;
    int                  dirty;
    uint64_t             recompute_count;

    /* Co-op personal overlay & story-UI modality state (SA-11 §9, D-058). */
    arc_ui_overlay_kind  overlay_kind;
    int                  overlay_owner;   /* 0 = none, else ARC_COOP_OWNER_*  */
    int                  story_open;      /* 1 = modal P1 story surface open  */
    uint32_t             p2_story_denied; /* denied P2 story inputs (dropped) */
    arc_coop_owned       coop;
} arc_ui_layout;

/* ---- Pure geometry & bounds helpers (SA-11 §4) -------------------------- */

/* Resolve one anchored rectangle against (surface_w, surface_h) using checked
 * 64-bit integer arithmetic:
 *   ax      = 0 | (W / 2) | W
 *   ay      = 0 | (H / 2) | H
 *   align_x = 0 | (w / 2) | w
 *   align_y = 0 | (h / 2) | h
 *   x = ax - align_x + dx, y = ay - align_y + dy. */
int arc_ui_resolve_rect(arc_ui_anchor anchor, int dx, int dy, int w, int h,
                        int surface_w, int surface_h, arc_rect *out);

/* Return 1 iff r.w >= 0, r.h >= 0, r.x >= 0, r.y >= 0, r.x + r.w <= surface_w,
 * and r.y + r.h <= surface_h (checked in 64-bit math; 0 if surface <= 0). */
int arc_ui_rect_on_surface(arc_rect r, int surface_w, int surface_h);

/* ---- Compute-once layout lifecycle & mode switches (SA-11 §3–§5, §10) --- */

int arc_ui_init(arc_ui_layout *ui, const arc_ui_cfg *cfg,
                const arc_ui_elem_def *elems, size_t elem_count);

int arc_ui_set_elements(arc_ui_layout *ui,
                        const arc_ui_elem_def *elems, size_t elem_count);

/* Marks layout dirty ONLY when (surface_w, surface_h) actually changes. */
int arc_ui_set_surface_size(arc_ui_layout *ui, int surface_w, int surface_h);

/* F10 Compact UI toggle: flips compact_ui between 0 and 1 and marks dirty. */
int arc_ui_toggle_compact(arc_ui_layout *ui);

/* Marks dirty ONLY when compact_ui (0 or 1) changes. */
int arc_ui_set_compact(arc_ui_layout *ui, int compact_ui);

/* Marks dirty ONLY when menu_position (0..2) changes. */
int arc_ui_set_menu_position(arc_ui_layout *ui, int menu_position);

/* Resolve active elements iff dirty != 0 (incrementing recompute_count).
 * No-op (O(1), recompute_count unchanged) when already clean (T-UI-9). */
int arc_ui_layout_frame(arc_ui_layout *ui);

/* Ensure layout is clean via arc_ui_layout_frame() and return the cached slice. */
int arc_ui_layout_get(arc_ui_layout *ui,
                      const arc_ui_resolved_elem **elems_out,
                      size_t *count_out);

/* Find an active resolved element by id in a clean layout (ARC_UI_ENOENT if
 * absent in the current preset). Does not mutate `ui`. */
int arc_ui_find_resolved(const arc_ui_layout *ui, int32_t id,
                         arc_ui_resolved_elem *out);

/* ---- Inverse-fit mapping & hit-testing (SA-11 §7, §8, §9) --------------- */

/* Map an output-device cursor (cursor_x, cursor_y) through arc_present_fit()
 * into internal surface coordinates [0, surface_w) x [0, surface_h).
 * Returns 1 on a valid in-fit map, or 0 if fit is degenerate or the cursor
 * falls inside a pillarbox/letterbox bar (never divides by zero; T-UI-3/4). */
int arc_ui_device_to_internal(int surface_w, int surface_h,
                              int out_w, int out_h,
                              int cursor_x, int cursor_y,
                              int *ix_out, int *iy_out);

/* Map device cursor -> internal coords, pick highest z_order (tie: later table
 * index) active element containing (ix, iy), and enforce SA-19 co-op lockout:
 *   - ARC_UI_OK      : hit accepted; *hit_out populated.
 *   - ARC_UI_ENOENT  : cursor in pillarbox/outside fit, or no element at point.
 *   - ARC_UI_EDENIED : P2 hit on STORY_UI (or blocked by story/overlay owner);
 *                      counted and dropped immediately, never queued (T-UI-8).
 */
int arc_ui_hit_test(arc_ui_layout *ui, int out_w, int out_h,
                    int cursor_x, int cursor_y, int player,
                    arc_ui_hit *hit_out);

/* ---- Personal overlay & story-UI modality (SA-11 §9, SA-19 / D-058) ----- */

/* Open INVENTORY or CHARACTER for `player` (ARC_COOP_OWNER_P1/P2):
 *   - One personal overlay open at a time across both players.
 *   - P1 opening preempts P2's open personal overlay.
 *   - P2 cannot preempt P1's open personal overlay (-> ARC_UI_EDENIED).
 *   - Active story UI supersedes personal overlays (-> ARC_UI_EDENIED). */
int arc_ui_open_personal_overlay(arc_ui_layout *ui, int player,
                                 arc_ui_overlay_kind overlay_kind);

int arc_ui_close_personal_overlay(arc_ui_layout *ui, int player);

/* Open/close a P1-owned story surface (ARC_COOP_CAT_DIALOGUE..SAVELOAD).
 * P1 opening preempts any active personal overlay; P2 attempts return
 * ARC_UI_EDENIED and increment p2_story_denied without queuing. */
int arc_ui_open_story_ui(arc_ui_layout *ui, int player,
                         arc_coop_owned_cat cat);

int arc_ui_close_story_ui(arc_ui_layout *ui, int player);

/* ---- Font ART glyph lookup & pen-advance stub (SA-11 §11, T-UI-7) -------
 * Wraps a parsed Font-flagged ART (ARC_ART_FLAG_FONT = 0x4) and an explicit
 * caller-supplied 256-entry byte->frame table (-1 = unmapped; real codepage /
 * glyph mapping is UNVERIFIED -> A3 / B-068 / B-073). */
typedef struct {
    const arc_art *art;
    int32_t        code_to_frame[ARC_UI_FONT_CODE_COUNT];
    int32_t        kerning;
    int32_t        fallback_advance;
    int            palette_slot;
} arc_ui_font;

typedef struct {
    uint8_t  code;
    uint32_t frame_idx;
    int      pen_x;
    int      pen_y;
    int      width;
    int      height;
} arc_ui_glyph_pos;

typedef struct {
    int    advance_x;
    int    max_height;
    size_t mapped_glyphs;
    size_t unmapped_codes;
} arc_ui_text_metrics;

/* Fill all 256 entries with -1 (unmapped). */
void arc_ui_font_map_clear(int32_t code_to_frame[ARC_UI_FONT_CODE_COUNT]);

/* Bind `art` (must carry ARC_ART_FLAG_FONT) + `code_to_frame`. */
int arc_ui_font_init(arc_ui_font *font, const arc_art *art,
                     const int32_t code_to_frame[ARC_UI_FONT_CODE_COUNT],
                     int32_t kerning, int32_t fallback_advance);

int arc_ui_font_measure_span(const arc_ui_font *font,
                             const uint8_t *text, size_t len,
                             arc_ui_text_metrics *metrics_out);

int arc_ui_font_layout_line(const arc_ui_font *font,
                            const uint8_t *text, size_t len,
                            int start_x, int start_y,
                            arc_ui_glyph_pos *glyphs_out, size_t glyphs_cap,
                            size_t *glyphs_written_out,
                            arc_ui_text_metrics *metrics_out);

/* Optional software-surface glyph blitter: decodes each mapped glyph frame into
 * caller-supplied `scratch` via arc_art_decode_frame(), flips ART bottom-up
 * rows to top-down in place, and blits via arc_surface_blit_indexed() with
 * palette index 0 transparent. Zero heap allocation. */
int arc_ui_font_draw_line(const arc_ui_font *font,
                          arc_surface *dst,
                          const uint8_t *text, size_t len,
                          int x, int y,
                          uint8_t *scratch, size_t scratch_len,
                          arc_ui_text_metrics *metrics_out);

#endif /* ARCPORT_UI_LAYOUT_H */
