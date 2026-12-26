/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef ARCPORT_MAIN_MEDIA_H
#define ARCPORT_MAIN_MEDIA_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "core/compositor.h"
#include "fmt/bik.h"
#include "fmt/mes.h"
#include "input/script.h"
#include "map/maploader.h"
#include "map/objfield.h"
#include "map/walkwin.h"
#include "scene/realmap_ctl.h"
#include "scene/weather.h"
#include "ui/hud.h"
#include "vfs/vfs.h"

#if ARCPORT_HAVE_SDL
#include "platform/bik_player_sdl.h"
#include "platform/gpu_sdl.h"
#include "platform/present_sdl.h"
#endif

void arc_main_usage(FILE *o);
int arc_main_parse_int(const char *s, int *out);
int arc_main_parse_time_hhmm(const char *s, int *out_hour, int *out_min);
int arc_main_parse_weather(const char *s);
int arc_main_parse_renderer(const char *name);
int arc_main_parse_gfx_quality(const char *name);
int arc_main_default_live_gfx_quality(void);
const char *arc_main_gfx_quality_name(int q);
void arc_main_default_ambient_lut(uint8_t out[24][3]);
/* Fill the LUT with defaults and return 1 if any hourly override was applied. */
int arc_main_load_ambient_lut(arc_vfs *v, uint8_t lut[24][3]);
void arc_main_interp_ambient_rgb(const uint8_t lut[24][3], int hour, int minute,
                                 uint8_t *r, uint8_t *g, uint8_t *b);
/* Returns 1 for an active shake, 0 for an inactive shake or invalid outputs. */
int arc_main_make_shake_offset_fp(uint32_t rem_ms, uint32_t dur_ms, uint32_t mag_px,
                                  int32_t *ox_fp, int32_t *oy_fp);
/* Move in the 2-column, 5-row Options grid. Use -2/+2 vertically or 1 horizontally. */
int arc_main_options_step_cursor(int cur, int delta);
int arc_main_parse_center(const char *s, int *tx, int *ty);
const char *arc_main_opt_value(int argc, char **argv, int i, const char *name, int *consumed_next);

typedef struct {
    const char *portrait_bmp;
    const char *race_gender;
    int         age;
    uint32_t    critter_aid;
    int         stats[8]; /* ST, CN, DX, BE, IN, WP, PE, CH */
    int         hp;
    int         fatigue;
    int         gold;
} arc_pregen_spec;

typedef struct {
    const char *name;
    int         bonus[8]; /* ST, CN, DX, BE, IN, WP, PE, CH */
    int         gold;
    const char *desc;
} arc_custom_bg_spec;

typedef struct {
    const char *name;
    int         cost;
} arc_shop_item_spec;

extern const arc_pregen_spec arc_main_pregen_specs[12];
extern const arc_custom_bg_spec arc_main_custom_bgs[8];
extern const arc_shop_item_spec arc_main_shop_catalog[8];

#define GAME_PRO_START_BASE   (-51)    /* starting gear                          */
#define GAME_PRO_CRAFT_BASE   (-301)   /* crafted schematics                     */
#define GAME_PRO_ING_BASE     (-311)   /* crafting component foundations         */

/* ARC-10 (audit #4 part 2): clean-room schematic table driving the
 * Schematics UI. Each entry names its two component foundations, the
 * crafted result foundation, the tech discipline index into
 * hm->pc_tech_ranks[] and the rank required to commit the craft. All ids
 * are synthetic engine foundations (no game data). */
#define GAME_SCHEMATIC_COUNT  8

typedef struct {
    int32_t     schematic_index; /* learned-state key (1..N)                 */
    int32_t     ingredient_a;    /* component 1 .pro foundation              */
    int32_t     ingredient_b;    /* component 2 .pro foundation              */
    int32_t     result_proto;    /* crafted result .pro foundation           */
    int         discipline;      /* index into hm->pc_tech_ranks             */
    int         required_rank;   /* tech rank needed to commit the craft     */
    const char *name;            /* result display name                      */
    const char *ing_a_name;      /* component 1 display name                 */
    const char *ing_b_name;      /* component 2 display name                 */
} game_schematic_def;

extern const game_schematic_def arc_main_game_schematics[GAME_SCHEMATIC_COUNT];
int arc_main_resolve_item_gameplay(arc_proto_registry *protos, int32_t pro_id,
                                   arc_map_gameplay_fields *out);

int arc_main_load_vfs_art_slice_alloc_pal(arc_vfs *v, const char *path, uint32_t frame,
                                          int pal_want, arc_ui_art_slice *out,
                                          uint32_t **owned_px_out);
int arc_main_load_vfs_art_slice_alloc(arc_vfs *v, const char *path, uint32_t frame,
                                     arc_ui_art_slice *out, uint32_t **owned_px_out);
int arc_main_load_vfs_bmp_slice(arc_vfs *v, const char *path, arc_ui_art_slice *out);
arc_mes *arc_main_load_vfs_mes_file(arc_vfs *v, const char *path);
void arc_main_copy_mes_str(const arc_mes *m, int32_t key, char *dst, size_t cap,
                           const char *fallback);
void arc_main_copy_raw_multiline_mes(const char *raw, size_t raw_len, int32_t key,
                                    char *dst, size_t cap, const char *fallback);

int arc_main_run_audio_dump(const char *mp3_path, const char *wav_path, int rate);
int arc_main_read_bik_bytes(const char *path, const char *data_dir,
                            uint8_t **out_buf, size_t *out_len);
size_t arc_main_weather_drops_to_surface(const arc_weather *w, uint64_t time_us,
                                         arc_surface *s, int cam_ox, int cam_oy,
                                         int indoor);

#if ARCPORT_HAVE_SDL
typedef struct arc_main_fx_state {
    arc_gpu_hit_flash flashes[ARC_GPU_MAX_HIT_FLASHES];
    arc_gpu_burst bursts[ARC_GPU_MAX_BURSTS];
    arc_gpu_decal decals[ARC_GPU_MAX_DECALS];
    int32_t last_p1x, last_p1y, last_p2x, last_p2y;
    uint16_t shake_rem_ms, shake_dur_ms;
    uint8_t shake_mag;
    uint8_t step_init;
} arc_main_fx_state;

void arc_main_fx_tick(arc_main_fx_state *fx, uint32_t dt_ms);
void arc_main_fx_on_hit(arc_main_fx_state *fx, int32_t tx, int32_t ty,
                        uint8_t is_player, uint8_t kind, int heavy);
void arc_main_fx_add_decal(arc_main_fx_state *fx, int32_t tx, int32_t ty,
                           uint8_t kind, uint16_t dur_ms);
void arc_main_fx_track_steps(arc_main_fx_state *fx, int32_t p1x, int32_t p1y,
                             int32_t p2x, int32_t p2y, int coop, int indoor);
size_t arc_main_fx_gather_decals(const arc_main_fx_state *fx, arc_gpu_decal *out);
/* Outputs are optional. Supply full-capacity arrays from arc_main_fx_state's
 * dimensions. Returns the total number of active flashes and bursts. */
size_t arc_main_fx_gather_active(const arc_main_fx_state *fx,
                                arc_gpu_hit_flash *fl_out, size_t *fl_n,
                                arc_gpu_burst *bu_out, size_t *bu_n,
                                int32_t *sx_fp, int32_t *sy_fp);

typedef struct arc_bik_play_ctx {
    arc_bik *bik;
    arc_bik_player *player;
    uint32_t frame_count;
    /* ARC-25: audio-master clock source (NULL -> present-counter fallback) */
    arc_bik_audio_stream *stream;
} arc_bik_play_ctx;

void arc_main_bik_compose_frame(void *ctx, arc_surface *s, uint64_t frame);
int arc_main_run_bik_play_sdl(const uint8_t *braw, size_t blen, arc_bik *bik,
                             const arc_bik_info *bi, int render_w, int render_h,
                             int frames, int fullscreen, int vsync, int stats,
                             const char *stats_csv, const char *renderer,
                             const char *present_trace, int present_delay_ms);
int arc_main_bik_splash_compose(arc_bik_player *player, arc_bik *bik,
                                uint32_t frame, uint32_t *dst, int w, int h);
int arc_main_bik_player_mix_src(void *ctx, int16_t *out, int frames);
int arc_main_run_audio_play(const char *mp3_path, int rate, int want_window,
                            const arc_plat_opts *wopts);
#endif

void arc_main_sort_events_by_t_ms(arc_input_script *script);

typedef struct {
    arc_walk_win *win;
    arc_astar_ctx *astar;
    arc_realmap_ctl *ctl;
} arc_ctl_walk_bundle;

void arc_main_ctl_attach_walk_astar(arc_realmap_ctl *ctl, arc_map_loader *loader,
                                    arc_ctl_walk_bundle *bundle, arc_walk_win *win,
                                    arc_astar_ctx *astar, int cx, int cy);
int arc_main_run_input_script_replay(const char *data_dir, int map_index,
                                     int has_center, int center_tx, int center_ty,
                                     int no_objects, int coop, int frames, int shot_frame,
                                     const char *shot_path, int stats,
                                     int render_w, int render_h,
                                     const char *script_path,
                                     int hud_enabled, int compact_ui);

#endif /* ARCPORT_MAIN_MEDIA_H */
