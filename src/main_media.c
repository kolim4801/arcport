/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "main_media.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop/coop.h"
#include "coop/live_input.h"
#include "core/audio_mix.h"
#include "core/mp3_stream.h"
#include "core/png.h"
#include "core/wav.h"
#include "fmt/art.h"
#include "fmt/fmt.h"
#include "fmt/rdle.h"
#include "input/action.h"
#include "input/bindings.h"
#include "input/event.h"
#include "input/gamepad.h"
#include "input/mouse_kbd.h"
#include "input/touch.h"
#include "map/astar.h"
#include "map/mapscene.h"
#include "map/mapscene_vfs.h"
#include "scene/scene.h"
#include "ui/hud.h"
#include "vfs/vfs.h"

#if ARCPORT_HAVE_SDL
#include "core/clock.h"
#include "platform/audio_sdl.h"
#include <SDL.h>
#endif

const game_schematic_def arc_main_game_schematics[GAME_SCHEMATIC_COUNT] = {
    { 1, GAME_PRO_ING_BASE,     GAME_PRO_ING_BASE - 1,
      GAME_PRO_CRAFT_BASE,     0, 1,
      "Healing Salve",     "Herb Bundle",       "Purified Water" },
    { 2, GAME_PRO_ING_BASE - 1, GAME_PRO_ING_BASE - 2,
      GAME_PRO_CRAFT_BASE - 1, 1, 1,
      "Fatigue Restorer",  "Purified Water",    "Fuel Vial" },
    { 3, GAME_PRO_ING_BASE - 2, GAME_PRO_ING_BASE - 3,
      GAME_PRO_CRAFT_BASE - 2, 2, 2,
      "Fine Revolver",     "Fuel Vial",         "Iron Casing" },
    { 4, GAME_PRO_ING_BASE - 3, GAME_PRO_ING_BASE - 4,
      GAME_PRO_CRAFT_BASE - 3, 3, 2,
      "Fine Steel Rapier", "Iron Casing",       "Steel Blank" },
    { 5, GAME_PRO_ING_BASE - 5, GAME_PRO_ING_BASE - 6,
      GAME_PRO_CRAFT_BASE - 4, 4, 1,
      "Charged Ring",     "Copper Coil",       "Capacitor" },
    { 6, GAME_PRO_ING_BASE - 7, GAME_PRO_ING_BASE - 3,
      GAME_PRO_CRAFT_BASE - 5, 5, 1,
      "Clockwork Decoy",  "Small Gears",       "Iron Casing" },
    { 7, GAME_PRO_ING_BASE - 2, GAME_PRO_ING_BASE - 8,
      GAME_PRO_CRAFT_BASE - 6, 6, 1,
      "Molotov Cocktail", "Fuel Vial",         "Cloth Rag" },
    { 8, GAME_PRO_ING_BASE,     GAME_PRO_ING_BASE - 8,
      GAME_PRO_CRAFT_BASE - 7, 7, 1,
      "Stimulant Elixir", "Herb Bundle",       "Cloth Rag" },
};

int arc_main_resolve_item_gameplay(arc_proto_registry *protos, int32_t pro_id,
                                   arc_map_gameplay_fields *out)
{
    if (!out) return ARC_FMT_EINVAL;
    memset(out, 0, sizeof *out);
    if (pro_id > 0) {
        if (!protos) return ARC_FMT_ENOENT;
        return arc_map_resolve_pro_gameplay(protos, pro_id, out);
    }
    switch (pro_id) {
    case GAME_PRO_CRAFT_BASE: /* Healing Salve (-301) */
        out->object_type = ARC_OBJ_TYPE_FOOD;
        out->item_aptitude = -5;
        out->has_worth = 1;
        out->item_worth = 45;
        out->has_weight = 1;
        out->item_weight = 10;
        return ARC_FMT_OK;
    case GAME_PRO_CRAFT_BASE - 1: /* Fatigue Restorer (-302) */
        out->object_type = ARC_OBJ_TYPE_FOOD;
        out->item_aptitude = -5;
        out->has_worth = 1;
        out->item_worth = 45;
        out->has_weight = 1;
        out->item_weight = 10;
        return ARC_FMT_OK;
    case GAME_PRO_CRAFT_BASE - 2: /* Fine Revolver (-303) */
        out->object_type = ARC_OBJ_TYPE_WEAPON;
        out->hp_pts = 80;
        out->item_aptitude = -10;
        out->has_weapon_stats = 1;
        out->weapon_dmg_min = 4;
        out->weapon_dmg_max = 12;
        out->weapon_speed = 11;
        out->weapon_range = 15;
        out->has_worth = 1;
        out->item_worth = 320;
        out->has_weight = 1;
        out->item_weight = 40;
        return ARC_FMT_OK;
    case GAME_PRO_CRAFT_BASE - 3: /* Fine Steel Rapier (-304) */
        out->object_type = ARC_OBJ_TYPE_WEAPON;
        out->hp_pts = 100;
        out->item_aptitude = -5;
        out->has_weapon_stats = 1;
        out->weapon_dmg_min = 5;
        out->weapon_dmg_max = 14;
        out->weapon_speed = 14;
        out->weapon_range = 1;
        out->has_worth = 1;
        out->item_worth = 260;
        out->has_weight = 1;
        out->item_weight = 50;
        return ARC_FMT_OK;
    case GAME_PRO_CRAFT_BASE - 4: /* Charged Ring (-305): finger armor cov==5 */
        out->object_type = ARC_OBJ_TYPE_ARMOR;
        out->hp_pts = 60;
        out->item_inv_aid = (5u << 14);
        out->item_aptitude = -5;
        out->has_armor_stats = 1;
        out->armor_ac_adj = 4;
        out->armor_dr_adj = 5;
        out->armor_er_adj = 25;
        out->has_worth = 1;
        out->item_worth = 240;
        out->has_weight = 1;
        out->item_weight = 2;
        return ARC_FMT_OK;
    case GAME_PRO_CRAFT_BASE - 5: /* Clockwork Decoy (-306) */
        out->object_type = ARC_OBJ_TYPE_FOOD;
        out->item_aptitude = -10;
        out->has_worth = 1;
        out->item_worth = 140;
        out->has_weight = 1;
        out->item_weight = 30;
        return ARC_FMT_OK;
    case GAME_PRO_CRAFT_BASE - 6: /* Molotov Cocktail (-307) */
        out->object_type = ARC_OBJ_TYPE_FOOD;
        out->item_aptitude = -5;
        out->has_worth = 1;
        out->item_worth = 75;
        out->has_weight = 1;
        out->item_weight = 20;
        return ARC_FMT_OK;
    case GAME_PRO_CRAFT_BASE - 7: /* Stimulant Elixir (-308) */
        out->object_type = ARC_OBJ_TYPE_FOOD;
        out->item_aptitude = -5;
        out->has_worth = 1;
        out->item_worth = 110;
        out->has_weight = 1;
        out->item_weight = 10;
        return ARC_FMT_OK;
    case GAME_PRO_START_BASE - 3: /* Shop: Fine Steel Rapier (-54) */
        out->object_type = ARC_OBJ_TYPE_WEAPON;
        out->hp_pts = 100;
        out->item_aptitude = -5;
        out->has_weapon_stats = 1;
        out->weapon_dmg_min = 5;
        out->weapon_dmg_max = 14;
        out->weapon_speed = 14;
        out->weapon_range = 1;
        out->has_worth = 1;
        out->item_worth = 120;
        out->has_weight = 1;
        out->item_weight = 50;
        return ARC_FMT_OK;
    case GAME_PRO_START_BASE - 4: /* Shop: Quality Revolver (-55) */
        out->object_type = ARC_OBJ_TYPE_WEAPON;
        out->hp_pts = 80;
        out->item_aptitude = -10;
        out->has_weapon_stats = 1;
        out->weapon_dmg_min = 4;
        out->weapon_dmg_max = 12;
        out->weapon_speed = 11;
        out->weapon_range = 15;
        out->weapon_ammo_type = 2;
        out->weapon_ammo_consumption = 1;
        out->has_worth = 1;
        out->item_worth = 180;
        out->has_weight = 1;
        out->item_weight = 40;
        return ARC_FMT_OK;
    case GAME_PRO_START_BASE - 5: /* Shop: Bullets (-56) */
        out->object_type = ARC_OBJ_TYPE_AMMO;
        out->ammo_type = 2;
        out->has_worth = 1;
        out->item_worth = 2;
        out->has_weight = 1;
        out->item_weight = 1;
        return ARC_FMT_OK;
    case GAME_PRO_START_BASE - 6: /* Shop: Suede Jacket (-57) */
        out->object_type = ARC_OBJ_TYPE_ARMOR;
        out->hp_pts = 70;
        out->item_inv_aid = (2u << 6);
        out->has_armor_stats = 1;
        out->armor_ac_adj = 6;
        out->armor_dr_adj = 10;
        out->armor_fr_adj = 5;
        out->has_worth = 1;
        out->item_worth = 110;
        out->has_weight = 1;
        out->item_weight = 60;
        return ARC_FMT_OK;
    case GAME_PRO_START_BASE - 7: /* Shop: Leather Boots (-58) */
        out->object_type = ARC_OBJ_TYPE_ARMOR;
        out->hp_pts = 50;
        out->item_inv_aid = (4u << 14);
        out->has_armor_stats = 1;
        out->armor_ac_adj = 2;
        out->armor_dr_adj = 5;
        out->has_worth = 1;
        out->item_worth = 35;
        out->has_weight = 1;
        out->item_weight = 30;
        return ARC_FMT_OK;
    case GAME_PRO_START_BASE - 8: /* Shop: Lockpicks (-59) */
        out->object_type = ARC_OBJ_TYPE_GENERIC;
        out->has_worth = 1;
        out->item_worth = 60;
        out->has_weight = 1;
        out->item_weight = 10;
        return ARC_FMT_OK;
    default:
        return ARC_FMT_ENOENT;
    }
}

void arc_main_usage(FILE *o)
{
    fputs(
        "arcport (clean-room harness)\n"
        "usage: arcport [options]\n"
        "  --version                 print version + disclaimer\n"
        "  --trace FILE              run the scripted demo, write a CSV trace ('-'=stdout)\n"
        "  --screenshot-internal F   render the internal frame to PNG F (no window)\n"
        "  --frame N                 scene frame index for --screenshot-internal (default 0)\n"
        "  --frames N                render N frames (headless, SDL dummy driver) then exit\n"
        "  --window                  open an interactive window (needs a display)\n"
        "  --widescreen=0            internal 800x600 (4:3, pillarboxed) instead of 960x600\n"
        "  --fullscreen              fullscreen-desktop\n"
        "  --renderer=auto|gles2|software|gpu  present backend (default auto; prefers GLES2, D-032)\n"
        "  --gfx=auto|classic|enhanced|ultra  graphics preset (live auto: Ultra)\n"
        "  --crt                              enable subtle horizontal CRT scanlines\n"
        "  --time=HH:MM              set starting in-game time\n"
        "  --weather=clear|rain|storm set starting in-game weather\n"
        "  --no-gpu-scene            disable GPU scene rendering\n"
        "  --no-vsync                do not request vsync (ms pacing still caps to 60 Hz)\n"
        "  --no-smooth-cam           disable smooth camera follow in live game mode\n"
        "  --coop                    couch co-op demo: two markers (P1+P2) on one\n"
        "                            camera via the leash sim + debug overlay (D-024/D-046)\n"
        "  --no-coop                 disable automatic couch co-op in --game mode\n"
        "  --hud                     enable SA-11 HUD, dialogue, logbook and overlay compositor\n"
        "  --compact-ui              start HUD in compact F10 mode (implies --hud)\n"
        "  --data DIR                load game data from install directory DIR\n"
        "  --save-dir DIR            override disk save slot directory (default XDG/HOME)\n"
        "  --input-script FILE       replay input script FILE on fixed 16ms clock (needs --data)\n"
        "  --map-index N             map index into sorted VFS map list (default 0 with --data)\n"
        "  --center tx,ty            set center tile coordinates (default: map centre)\n"
        "  --no-objects              render ground layer only (objects enabled by default)\n"
        "  --art-demo                decoded-ART cache demo: a scrolling window of\n"
        "                            synthetic sprites through the live art cache (B-058)\n"
        "  --map-demo                co-op + renderer map scene demo: synthetic map +\n"
        "                            synth ART tiles/objects + P1/P2 shared camera (B-088)\n"
        "  --art-budget MB           decoded-art cache byte budget in MiB (default 96, D-034)\n"
        "  --stats                   print frame ms, CPU, RSS, renderer, uploads/frame + bytes\n"
        "                            (+ co-op counters with --coop; art-cache hit/miss/evict\n"
        "                            /bytes with --art-demo/--map-demo, B-042/B-058/B-088)\n"
        "  --stats-csv FILE          write the perf-budget fields as CSV (B-042; needs\n"
        "                            --frames/--window; feed tools/perf-check)\n"
        "  --present-trace FILE      with --frames/--window: write MEASURED present timestamps\n"
        "                            (oracle CSV idx,event,value,wall_ms) for oracle-metrics\n"
        "  --present-delay-ms N      test-only: stall N ms after each present (0..1000)\n"
        "  --play-mp3 FILE           decode+mix FILE; play on the audio device (add --window for a scene)\n"
        "  --audio-dump FILE.wav     with --play-mp3: render the mix to a WAV offline (headless test)\n"
        "  --audio-rate N            mixer/output rate: 22050 or 44100 (default 44100)\n"
        "  --play-bik PATH           clean-room BIK demux + deterministic frame preview fallback;\n"
        "                            runtime ffmpeg Bink video/audio decoding when SDL2 + ffmpeg\n"
        "                            are available (file or VFS with --data).\n"
        "  --help                    this help\n",
        o);
}

static int arc_main_ascii_equal(const char *a, const char *b)
{
    if (!a) return 0;
    while (*a && *b) {
        unsigned char c = (unsigned char)*a++;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + ('a' - 'A'));
        if (c != (unsigned char)*b++) return 0;
    }
    return *a == '\0' && *b == '\0';
}

int arc_main_parse_time_hhmm(const char *s, int *out_hour, int *out_min)
{
    if (!s || !out_hour || !out_min || *s < '0' || *s > '9') return -1;
    int hour = *s++ - '0';
    if (*s >= '0' && *s <= '9') hour = hour * 10 + (*s++ - '0');
    if (hour > 23 || *s++ != ':') return -1;
    if (s[0] < '0' || s[0] > '5' || s[1] < '0' || s[1] > '9' || s[2] != '\0')
        return -1;
    *out_hour = hour;
    *out_min = (s[0] - '0') * 10 + (s[1] - '0');
    return 0;
}

int arc_main_parse_weather(const char *s)
{
    if (arc_main_ascii_equal(s, "clear")) return 0;
    if (arc_main_ascii_equal(s, "rain")) return 1;
    if (arc_main_ascii_equal(s, "storm")) return 2;
    return -1;
}

int arc_main_parse_gfx_quality(const char *name)
{
    if (arc_main_ascii_equal(name, "auto")) return -1;
    if (arc_main_ascii_equal(name, "classic")) return 0;
    if (arc_main_ascii_equal(name, "enhanced")) return 1;
    if (arc_main_ascii_equal(name, "ultra")) return 2;
    return -2;
}

int arc_main_default_live_gfx_quality(void)
{
    return 2;
}

const char *arc_main_gfx_quality_name(int q)
{
    switch (q) {
    case 1: return "Enhanced";
    case 2: return "Ultra";
    default: return "Classic";
    }
}

void arc_main_default_ambient_lut(uint8_t out[24][3])
{
    static const uint8_t defaults[24][3] = {
        { 85, 90, 130 }, { 85, 90, 130 }, { 85, 90, 130 }, { 85, 90, 130 },
        { 85, 90, 130 }, { 95, 98, 138 }, { 150, 145, 175 }, { 215, 205, 215 },
        { 255, 255, 255 }, { 255, 255, 255 }, { 255, 255, 255 }, { 255, 255, 255 },
        { 255, 255, 255 }, { 255, 255, 255 }, { 255, 255, 255 }, { 255, 255, 255 },
        { 255, 255, 255 }, { 255, 255, 255 }, { 235, 195, 165 }, { 175, 145, 155 },
        { 120, 115, 150 }, { 85, 90, 130 }, { 85, 90, 130 }, { 85, 90, 130 }
    };
    memcpy(out, defaults, sizeof defaults);
}

void arc_main_interp_ambient_rgb(const uint8_t lut[24][3], int hour, int minute,
                                 uint8_t *r, uint8_t *g, uint8_t *b)
{
    int h0 = ((hour % 24) + 24) % 24;
    int h1 = (h0 + 1) % 24;
    int m = minute < 0 ? 0 : (minute > 59 ? 59 : minute);
    *r = (uint8_t)((lut[h0][0] * (60 - m) + lut[h1][0] * m + 30) / 60);
    *g = (uint8_t)((lut[h0][1] * (60 - m) + lut[h1][1] * m + 30) / 60);
    *b = (uint8_t)((lut[h0][2] * (60 - m) + lut[h1][2] * m + 30) / 60);
}

int arc_main_make_shake_offset_fp(uint32_t rem_ms, uint32_t dur_ms, uint32_t mag_px,
                                  int32_t *ox_fp, int32_t *oy_fp)
{
    if (!ox_fp || !oy_fp) return 0;
    *ox_fp = 0;
    *oy_fp = 0;
    if (!rem_ms || !dur_ms || !mag_px) return 0;

    /* Clamp to the representable Q16.16 range, then apply a linear envelope.
     * Two triangle waves with different periods give deterministic motion. */
    uint64_t peak = (uint64_t)mag_px * 65536u;
    if (peak > INT32_MAX) peak = INT32_MAX;
    uint32_t remaining = rem_ms < dur_ms ? rem_ms : dur_ms;
    int64_t amplitude = (int64_t)(peak * remaining / dur_ms);
    int x = (int)(rem_ms % 160u);
    int y = (int)((rem_ms % 116u + 29u) % 116u);
    x = x < 80 ? x - 40 : 120 - x;
    y = y < 58 ? y - 29 : 87 - y;
    *ox_fp = (int32_t)(amplitude * x / 40);
    *oy_fp = (int32_t)(amplitude * y / 29);
    return 1;
}

int arc_main_options_step_cursor(int cur, int delta)
{
    if (cur < 0 || cur >= 10) cur = 0;
    switch (delta) {
    case -2: return (cur + 8) % 10;
    case  2: return (cur + 2) % 10;
    case  1: return cur ^ 1;
    default: return cur;
    }
}

#if ARCPORT_HAVE_SDL
static uint16_t arc_main_fx_advance_age(uint16_t age, uint16_t dur, uint32_t dt_ms)
{
    if (age >= dur || dt_ms >= (uint32_t)(dur - age)) return dur;
    return (uint16_t)(age + dt_ms);
}

void arc_main_fx_tick(arc_main_fx_state *fx, uint32_t dt_ms)
{
    if (!fx) return;
    for (size_t i = 0; i < ARC_GPU_MAX_HIT_FLASHES; i++) {
        arc_gpu_hit_flash *flash = &fx->flashes[i];
        flash->age_ms = arc_main_fx_advance_age(flash->age_ms, flash->dur_ms, dt_ms);
    }
    for (size_t i = 0; i < ARC_GPU_MAX_BURSTS; i++) {
        arc_gpu_burst *burst = &fx->bursts[i];
        burst->age_ms = arc_main_fx_advance_age(burst->age_ms, burst->dur_ms, dt_ms);
    }
    for (size_t i = 0; i < ARC_GPU_MAX_DECALS; i++) {
        arc_gpu_decal *decal = &fx->decals[i];
        decal->age_ms = arc_main_fx_advance_age(decal->age_ms, decal->dur_ms, dt_ms);
    }
    fx->shake_rem_ms = dt_ms >= fx->shake_rem_ms ? 0 : (uint16_t)(fx->shake_rem_ms - dt_ms);
}

void arc_main_fx_add_decal(arc_main_fx_state *fx, int32_t tx, int32_t ty,
                           uint8_t kind, uint16_t dur_ms)
{
    if (!fx) return;
    arc_gpu_decal *slot = &fx->decals[0];
    for (size_t i = 0; i < ARC_GPU_MAX_DECALS; i++) {
        arc_gpu_decal *candidate = &fx->decals[i];
        if (candidate->age_ms >= candidate->dur_ms) {
            slot = candidate;
            break;
        }
        if (candidate->age_ms > slot->age_ms) slot = candidate;
    }
    memset(slot, 0, sizeof *slot);
    slot->tx = tx;
    slot->ty = ty;
    slot->dur_ms = dur_ms;
    slot->kind = kind;
}

void arc_main_fx_track_steps(arc_main_fx_state *fx, int32_t p1x, int32_t p1y,
                             int32_t p2x, int32_t p2y, int coop, int indoor)
{
    if (!fx) return;
    if (fx->step_init && !indoor) {
        int64_t p1_dist = llabs((int64_t)p1x - fx->last_p1x) +
                          llabs((int64_t)p1y - fx->last_p1y);
        int64_t p2_dist = llabs((int64_t)p2x - fx->last_p2x) +
                          llabs((int64_t)p2y - fx->last_p2y);
        if (p1_dist >= 1 && p1_dist <= 3)
            arc_main_fx_add_decal(fx, fx->last_p1x, fx->last_p1y, 0u, 4500u);
        if (coop && p2_dist >= 1 && p2_dist <= 3)
            arc_main_fx_add_decal(fx, fx->last_p2x, fx->last_p2y, 0u, 4500u);
    }
    fx->last_p1x = p1x;
    fx->last_p1y = p1y;
    fx->last_p2x = p2x;
    fx->last_p2y = p2y;
    fx->step_init = 1u;
}

void arc_main_fx_on_hit(arc_main_fx_state *fx, int32_t tx, int32_t ty,
                        uint8_t is_player, uint8_t kind, int heavy)
{
    static const uint32_t burst_argb[] = {
        0xFFFFD080u, 0xFFFF7030u, 0xFFC080FFu, 0xFF80D8FFu, 0xFF80F0A0u
    };
    if (!fx) return;
    if (kind >= sizeof burst_argb / sizeof burst_argb[0]) kind = 0;

    /* Reuse an expired slot first, or replace the oldest active effect. */
    arc_gpu_hit_flash *flash = &fx->flashes[0];
    for (size_t i = 0; i < ARC_GPU_MAX_HIT_FLASHES; i++) {
        arc_gpu_hit_flash *candidate = &fx->flashes[i];
        if (candidate->age_ms >= candidate->dur_ms) {
            flash = candidate;
            break;
        }
        if (candidate->age_ms > flash->age_ms) flash = candidate;
    }
    /* The GPU frame signature hashes the entire FX state, including padding. */
    memset(flash, 0, sizeof *flash);
    flash->tx = tx;
    flash->ty = ty;
    flash->dur_ms = 100;
    flash->is_player = is_player;
    flash->argb = 0xC0FFFFFFu;

    arc_gpu_burst *burst = &fx->bursts[0];
    for (size_t i = 0; i < ARC_GPU_MAX_BURSTS; i++) {
        arc_gpu_burst *candidate = &fx->bursts[i];
        if (candidate->age_ms >= candidate->dur_ms) {
            burst = candidate;
            break;
        }
        if (candidate->age_ms > burst->age_ms) burst = candidate;
    }
    memset(burst, 0, sizeof *burst);
    burst->tx = tx;
    burst->ty = ty;
    burst->dur_ms = 240;
    burst->kind = kind;
    burst->argb = burst_argb[kind];
    if (kind >= 1u && kind <= 3u) arc_main_fx_add_decal(fx, tx, ty, kind, 8000u);

    fx->shake_mag = heavy ? 4 : 2;
    fx->shake_dur_ms = heavy ? 160 : 110;
    fx->shake_rem_ms = fx->shake_dur_ms;
}

size_t arc_main_fx_gather_active(const arc_main_fx_state *fx,
                                arc_gpu_hit_flash *fl_out, size_t *fl_n,
                                arc_gpu_burst *bu_out, size_t *bu_n,
                                int32_t *sx_fp, int32_t *sy_fp)
{
    size_t flashes = 0, bursts = 0;
    int32_t shake_x = 0, shake_y = 0;
    if (fx) {
        for (size_t i = 0; i < ARC_GPU_MAX_HIT_FLASHES; i++) {
            const arc_gpu_hit_flash *flash = &fx->flashes[i];
            if (flash->age_ms >= flash->dur_ms) continue;
            if (fl_out) fl_out[flashes] = *flash;
            flashes++;
        }
        for (size_t i = 0; i < ARC_GPU_MAX_BURSTS; i++) {
            const arc_gpu_burst *burst = &fx->bursts[i];
            if (burst->age_ms >= burst->dur_ms) continue;
            if (bu_out) bu_out[bursts] = *burst;
            bursts++;
        }
        arc_main_make_shake_offset_fp(fx->shake_rem_ms, fx->shake_dur_ms,
                                      fx->shake_mag, &shake_x, &shake_y);
    }
    if (fl_n) *fl_n = flashes;
    if (bu_n) *bu_n = bursts;
    if (sx_fp) *sx_fp = shake_x;
    if (sy_fp) *sy_fp = shake_y;
    return flashes + bursts;
}

size_t arc_main_fx_gather_decals(const arc_main_fx_state *fx, arc_gpu_decal *out)
{
    if (!fx) return 0;
    size_t count = 0;
    for (size_t i = 0; i < ARC_GPU_MAX_DECALS; i++) {
        const arc_gpu_decal *decal = &fx->decals[i];
        if (decal->age_ms >= decal->dur_ms) continue;
        if (out) out[count] = *decal;
        count++;
    }
    return count;
}
#endif

/* Parse a full base-10 int; reject empty, trailing junk and overflow. */
int arc_main_parse_int(const char *s, int *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < INT_MIN || v > INT_MAX) return -1;
    *out = (int)v;
    return 0;
}

/* Parse "tx,ty" into non-negative integers; reject empty, negative, or invalid formatting. */
int arc_main_parse_renderer(const char *name)
{
    if (!name || strcmp(name, "auto") == 0) return 0;
    if (strcmp(name, "gles2") == 0) return 1;
    if (strcmp(name, "software") == 0) return 2;
    if (strcmp(name, "gpu") == 0) return 3;
    return -1;
}

int arc_main_parse_center(const char *s, int *tx, int *ty)
{
    if (!s) return -1;
    const char *comma = strchr(s, ',');
    if (!comma) return -1;
    size_t xlen = (size_t)(comma - s);
    if (xlen == 0 || xlen > 16) return -1;
    char xbuf[32];
    memcpy(xbuf, s, xlen);
    xbuf[xlen] = '\0';
    int x = 0, y = 0;
    if (arc_main_parse_int(xbuf, &x) != 0 || x < 0) return -1;
    if (arc_main_parse_int(comma + 1, &y) != 0 || y < 0) return -1;
    *tx = x;
    *ty = y;
    return 0;
}

/* Return the value of "--name" / "--name=value". `*consumed_next` is set when a
 * following argv element was taken. */
const char *arc_main_opt_value(int argc, char **argv, int i, const char *name,
                               int *consumed_next)
{
    size_t nlen = strlen(name);
    *consumed_next = 0;
    if (strncmp(argv[i], name, nlen) == 0 && argv[i][nlen] == '=')
        return argv[i] + nlen + 1;
    if (strcmp(argv[i], name) == 0 && i + 1 < argc) {
        *consumed_next = 1;
        return argv[i + 1];
    }
    return NULL;
}

const arc_pregen_spec arc_main_pregen_specs[12] = {
    { "portrait\\HAM1_b.bmp", "Male Halfling",  28, 0x2A801800u, {  7,  9, 12,  8, 10,  8, 11,  8 }, 34, 36, 180 },
    { "portrait\\GNM1_b.bmp", "Male Gnome",     35, 0x2A101810u, {  7,  7,  8,  8, 12, 10,  9, 11 }, 30, 38, 420 },
    { "portrait\\HUM1_b.bmp", "Male Human",     24, 0x28801800u, {  9,  9, 11,  8,  9,  8, 10,  8 }, 36, 34, 210 },
    { "portrait\\HGM1_b.bmp", "Male Half-Ogre", 22, 0x2B101800u, { 16, 14,  7,  4,  5,  8,  7,  5 }, 56, 36, 110 },
    { "portrait\\ELM1_b.bmp", "Male Elf",      145, 0x2C801800u, {  7,  6, 10, 11, 11, 12,  9, 10 }, 28, 42, 310 },
    { "portrait\\HUM2_b.bmp", "Male Human",     31, 0x28501800u, {  7,  8,  8,  7, 12, 13,  9,  8 }, 32, 44, 260 },
    { "portrait\\HOM1_b.bmp", "Male Half-Orc",  23, 0x28801820u, { 12, 12, 10,  6,  7,  8,  8,  6 }, 48, 40, 140 },
    { "portrait\\DWM1_b.bmp", "Male Dwarf",     58, 0x29801800u, { 10, 11,  8,  8, 11,  9,  9,  7 }, 42, 40, 290 },
    { "portrait\\HUF1_b.bmp", "Female Human",   21, 0x20801800u, {  7,  8,  9, 12, 11, 10,  9, 12 }, 30, 38, 390 },
    { "portrait\\ELF1_b.bmp", "Female Elf",    132, 0x24801800u, {  7,  7, 12, 11, 10, 11, 11,  9 }, 30, 40, 275 },
    { "portrait\\HOF1_b.bmp", "Female Half-Orc",22, 0x20801810u, {  9, 10,  9,  6, 11,  9, 10,  7 }, 38, 38, 195 },
    { "portrait\\HEF1_b.bmp", "Female Half-Elf",26, 0x20801830u, {  8,  8, 10, 11, 10,  9,  9, 12 }, 32, 36, 320 }
};

const arc_custom_bg_spec arc_main_custom_bgs[8] = {
    { "No Background",       {  0,  0,  0,  0,  0,  0,  0,  0 }, 400,
      "You have no unusual history or special upbringing. You begin your journey with standard attributes and 400 gold coins." },
    { "Only Child",          {  0,  0,  0,  0,  0, +4,  0, -4 }, 600,
      "As a spoiled only child, you grew up getting your own way (+4 Willpower, +200 Gold), though your social graces suffered (-4 Charisma)." },
    { "Raised by Monks",     {  0,  0,  0,  0, +1, +2, +1, -2 }, 300,
      "Educated in a secluded monastery, your mind and discipline are sharp (+1 IN, +2 WP, +1 PE), but worldly charm eludes you (-2 CH)." },
    { "Miracle Operation",   { -3, -5, -3,  0, +3,  0, +5, +3 }, 200,
      "An experimental surgical operation left your body frail (-3 ST, -5 CN, -3 DX) while heightening your senses and intellect (+5 PE, +3 IN, +3 CH)." },
    { "Sold Your Soul",      {  0,  0,  0, -2,  0, +4,  0, -2 }, 500,
      "You struck a dark bargain for arcane power (+4 Willpower, +200 Magick Aptitude), leaving a haunting mark upon your countenance (-2 BE, -2 CH)." },
    { "Apprentice Blacksmith",{ +2, +1, +1,  0,  0,  0,  0, -2 }, 350,
      "Years spent working the forge built your physical strength and dexterity (+2 ST, +1 CN, +1 DX) at the expense of manners (-2 CH)." },
    { "Charlatan's Protege", { -2, -2,  0,  0,  0,  0,  0, +6 }, 450,
      "Traveling with a silver-tongued con artist taught you unmatched persuasion (+6 Charisma), though you avoided hard labor (-2 ST, -2 CN)." },
    { "Beat with an Ugly Stick",{ +2, +2, +2, -6, 0, 0,  0,  0 }, 400,
      "What you lost in physical beauty (-6 Beauty), you compensated for through sheer toughness and martial training (+2 ST, +2 CN, +2 DX)." }
};

const arc_shop_item_spec arc_main_shop_catalog[8] = {
    { "Fine Steel Rapier",        120 },
    { "Quality Revolver",         180 },
    { "Bullets (x20)",             40 },
    { "Suede Jacket (AC +6)",     110 },
    { "Leather Boots",             35 },
    { "Healing Salve (x2)",        50 },
    { "Fatigue Restorer (x2)",     50 },
    { "Lockpicks",                 60 }
};

int arc_main_load_vfs_art_slice_alloc_pal(arc_vfs *v, const char *path, uint32_t frame,
                                        int pal_want,
                                        arc_ui_art_slice *out, uint32_t **owned_px_out)
{
    if (!v || !path || !out) return -1;
    memset(out, 0, sizeof *out);
    if (owned_px_out) *owned_px_out = NULL;

    size_t len = 0;
    void *raw = arc_vfs_read(v, path, &len, NULL, 0);
    if (!raw) return -1;

    arc_art art;
    if (arc_art_open((const uint8_t *)raw, len, &art) != ARC_FMT_OK) {
        free(raw);
        return -1;
    }
    if (art.hdr.frames == 0) {
        free(raw);
        return -1;
    }
    if (frame >= art.hdr.frames) {
        frame = 0;
    }
    arc_art_frame fm;
    if (arc_art_frame_header(&art, frame, &fm) != ARC_FMT_OK ||
        fm.width == 0 || fm.height == 0) {
        for (uint32_t fi = 0; fi < art.hdr.frames; fi++) {
            if (arc_art_frame_header(&art, fi, &fm) == ARC_FMT_OK &&
                fm.width > 0 && fm.height > 0 && fm.width <= 2048 && fm.height <= 2048) {
                frame = fi;
                break;
            }
        }
    }
    if (arc_art_frame_header(&art, frame, &fm) != ARC_FMT_OK ||
        fm.width == 0 || fm.height == 0 || fm.width > 2048 || fm.height > 2048) {
        free(raw);
        return -1;
    }
    uint32_t pal[256];
    int pal_ok = 0;
    if (pal_want >= 0 && pal_want < 4 && art.palette_present[pal_want] &&
        arc_art_palette(&art, pal_want, pal) == ARC_FMT_OK) {
        pal_ok = 1;
    }
    for (int ps = 0; ps < 4 && !pal_ok; ps++) {
        if (art.palette_present[ps] && arc_art_palette(&art, ps, pal) == ARC_FMT_OK) {
            pal_ok = 1;
            break;
        }
    }
    if (!pal_ok) {
        free(raw);
        return -1;
    }
    pal[0] = 0u;
    for (int i = 1; i < 256; i++) {
        pal[i] |= 0xFF000000u;
    }
    size_t npx = (size_t)fm.width * (size_t)fm.height;
    uint8_t *idx = (uint8_t *)malloc(npx);
    uint32_t *px = (uint32_t *)malloc(npx * sizeof(uint32_t));
    if (!idx || !px) {
        free(idx);
        free(px);
        free(raw);
        return -1;
    }
    if (arc_art_decode_frame(&art, frame, idx, npx) != ARC_FMT_OK) {
        /* Fallback for RLE-compressed frames whose data_size slightly exceeds width*height (e.g. fate_base.art) */
        int rle_ok = 0;
        size_t blob_off = art.pixel_off;
        for (uint32_t fi = 0; fi < frame; fi++) {
            arc_art_frame pfm;
            if (arc_art_frame_header(&art, fi, &pfm) == ARC_FMT_OK)
                blob_off += pfm.data_size;
        }
        if ((uint64_t)blob_off + (uint64_t)fm.data_size <= len) {
            const uint8_t *src = (const uint8_t *)raw + blob_off;
            size_t pos = 0, out_i = 0;
            while (pos < fm.data_size && out_i < npx) {
                uint8_t cb = src[pos++];
                uint32_t run = (uint32_t)(cb & 0x7Fu);
                if (run == 0 || out_i + run > npx) break;
                if (cb & 0x80u) {
                    if (pos + run > fm.data_size) break;
                    memcpy(idx + out_i, src + pos, run);
                    pos += run;
                } else {
                    if (pos >= fm.data_size) break;
                    memset(idx + out_i, src[pos++], run);
                }
                out_i += run;
            }
            if (out_i == npx && pos == fm.data_size) {
                rle_ok = 1;
            }
        }
        if (!rle_ok) {
            free(idx);
            free(px);
            free(raw);
            return -1;
        }
    }
    for (size_t i = 0; i < npx; i++) {
        px[i] = pal[idx[i]];
    }
    free(idx);
    free(raw);
    out->px = px;
    out->w  = (int)fm.width;
    out->h  = (int)fm.height;
    if (owned_px_out) *owned_px_out = px;
    return 0;
}

int arc_main_load_vfs_art_slice_alloc(arc_vfs *v, const char *path, uint32_t frame,
                                    arc_ui_art_slice *out, uint32_t **owned_px_out)
{
    return arc_main_load_vfs_art_slice_alloc_pal(v, path, frame, -1, out, owned_px_out);
}

int arc_main_load_vfs_bmp_slice(arc_vfs *v, const char *path, arc_ui_art_slice *out)
{
    if (!v || !path || !out) return -1;
    memset(out, 0, sizeof *out);

    size_t len = 0;
    uint8_t *raw = (uint8_t *)arc_vfs_read(v, path, &len, NULL, 0);
    if (!raw || len < 54) {
        free(raw);
        return -1;
    }
    if (raw[0] != 'B' || raw[1] != 'M') {
        free(raw);
        return -1;
    }
    uint32_t data_off = arc_rd_u32(raw + 10);
    int32_t  w        = arc_rd_i32(raw + 18);
    int32_t  h        = arc_rd_i32(raw + 22);
    uint16_t bpp      = arc_rd_u16(raw + 28);
    uint32_t comp     = arc_rd_u32(raw + 30);
    uint32_t ncol     = arc_rd_u32(raw + 46);
    if (ncol == 0u || ncol > 256u) ncol = 256u;
    if (h == INT32_MIN || h == 0) {
        free(raw);
        return -1;
    }
    int      top_down = (h < 0);
    if (h < 0) h = -h;
    if (w <= 0 || h <= 0 || w > 512 || h > 512 || bpp != 8 || comp != 0 ||
        data_off < 54u + ncol * 4u || data_off > len) {
        free(raw);
        return -1;
    }
    uint32_t pal[256];
    memset(pal, 0, sizeof pal);
    const uint8_t *pal_src = raw + 54;
    for (uint32_t i = 0; i < ncol; i++) {
        uint8_t b = pal_src[i * 4 + 0];
        uint8_t g = pal_src[i * 4 + 1];
        uint8_t r = pal_src[i * 4 + 2];
        pal[i] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
    }
    uint32_t stride = ((uint32_t)w + 3u) & ~3u;
    if ((uint64_t)data_off + (uint64_t)stride * (uint64_t)h > len) {
        free(raw);
        return -1;
    }
    uint32_t *px = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!px) {
        free(raw);
        return -1;
    }
    for (int y = 0; y < h; y++) {
        int src_y = top_down ? y : (h - 1 - y);
        const uint8_t *row = raw + data_off + (size_t)src_y * stride;
        uint32_t *dst = px + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            dst[x] = pal[row[x]];
        }
    }
    free(raw);
    out->px = px;
    out->w  = (int)w;
    out->h  = (int)h;
    return 0;
}

arc_mes *arc_main_load_vfs_mes_file(arc_vfs *v, const char *path)
{
    if (!v || !path) return NULL;
    size_t len = 0;
    void *raw = arc_vfs_read(v, path, &len, NULL, 0);
    if (!raw) return NULL;
    arc_mes *m = arc_mes_parse((const uint8_t *)raw, len, NULL);
    free(raw);
    return m;
}

int arc_main_load_ambient_lut(arc_vfs *v, uint8_t lut[24][3])
{
    if (!lut) return 0;
    arc_main_default_ambient_lut(lut);

    arc_mes *lmes = arc_main_load_vfs_mes_file(v, "rules\\lighting default.mes");
    if (!lmes) {
        lmes = arc_main_load_vfs_mes_file(v, "rules/lighting default.mes");
    }
    if (!lmes) return 0;

    int applied = 0;
    for (int h = 0; h < 24; h++) {
        const arc_mes_entry *e = arc_mes_lookup(lmes, h);
        if (!e || !e->text || e->text_len == 0) continue;
        int vals[3] = { 0, 0, 0 };
        int count = 0;
        const char *p = e->text;
        const char *end = e->text + e->text_len;
        while (p < end && count < 3) {
            if ((*p >= '0' && *p <= '9') ||
                (*p == '-' && p + 1 < end && p[1] >= '0' && p[1] <= '9')) {
                char *next = NULL;
                long v_num = strtol(p, &next, 10);
                if (next && next != p) {
                    if (v_num < 0) v_num = 0;
                    if (v_num > 255) v_num = 255;
                    vals[count++] = (int)v_num;
                    p = next;
                    continue;
                }
            }
            p++;
        }
        if (count == 3) {
            lut[h][0] = (uint8_t)vals[0];
            lut[h][1] = (uint8_t)vals[1];
            lut[h][2] = (uint8_t)vals[2];
            applied = 1;
        }
    }
    arc_mes_free(lmes);
    return applied;
}

void arc_main_copy_mes_str(const arc_mes *m, int32_t key, char *dst, size_t cap, const char *fallback)
{
    if (!dst || cap == 0) return;
    if (m) {
        const arc_mes_entry *e = arc_mes_lookup(m, key);
        if (e && e->text && e->text_len > 0) {
            size_t o = 0;
            int prev_sp = 0;
            for (size_t i = 0; i < e->text_len && o + 1 < cap; i++) {
                char c = e->text[i];
                if (c == '\r' || c == '\t') c = ' ';
                if (c == ' ') {
                    if (prev_sp || o == 0) continue;
                    prev_sp = 1;
                } else {
                    prev_sp = 0;
                }
                dst[o++] = c;
            }
            dst[o] = '\0';
            if (o > 0) return;
        }
    }
    if (fallback) {
        snprintf(dst, cap, "%s", fallback);
    } else {
        dst[0] = '\0';
    }
}

void arc_main_copy_raw_multiline_mes(const char *raw, size_t raw_len, int32_t key,
                                   char *dst, size_t cap, const char *fallback)
{
    if (!dst || cap == 0) return;
    if (raw && raw_len > 0) {
        size_t i = 0;
        while (i < raw_len) {
            if (raw[i] == '{') {
                size_t j = i + 1;
                int neg = 0;
                if (j < raw_len && raw[j] == '-') { neg = 1; j++; }
                uint64_t mag = 0u;
                uint64_t limit = neg ? (uint64_t)INT32_MAX + 1u : (uint64_t)INT32_MAX;
                int overflow = 0;
                int digits = 0;
                while (j < raw_len && raw[j] >= '0' && raw[j] <= '9') {
                    uint64_t d = (uint64_t)(raw[j] - '0');
                    if (mag > (limit - d) / 10u) overflow = 1;
                    else mag = mag * 10u + d;
                    digits = 1;
                    j++;
                }
                if (digits && j < raw_len && raw[j] == '}') {
                    j++;
                    while (j < raw_len && (raw[j] == ' ' || raw[j] == '\t' ||
                                           raw[j] == '\r' || raw[j] == '\n')) {
                        j++;
                    }
                    if (j < raw_len && raw[j] == '{') {
                        j++;
                        size_t val_start = j;
                        while (j < raw_len && raw[j] != '}') j++;
                        if (!overflow && (neg ? -(int64_t)mag : (int64_t)mag) == (int64_t)key) {
                            size_t o = 0;
                            int prev_sp = 0;
                            for (size_t p = val_start; p < j && o + 1 < cap; p++) {
                                char c = raw[p];
                                if (c == '\r') continue;
                                if (c == '\n' || c == '\t') c = ' ';
                                if (c == ' ') {
                                    if (prev_sp || o == 0) continue;
                                    prev_sp = 1;
                                } else {
                                    prev_sp = 0;
                                }
                                dst[o++] = c;
                            }
                            while (o > 0 && dst[o - 1] == ' ') o--;
                            dst[o] = '\0';
                            if (o > 0) return;
                        }
                        if (j < raw_len && raw[j] == '}') j++;
                        i = j;
                        continue;
                    }
                }
            }
            while (i < raw_len && raw[i] != '\n') i++;
            if (i < raw_len) i++;
        }
    }
    if (fallback) {
        snprintf(dst, cap, "%s", fallback);
    } else {
        dst[0] = '\0';
    }
}

/* Pull-reader over a FILE* for the MP3 stream (arc_mp3_read_fn). */
static int file_read(void *user, void *buf, size_t bytes)
{
    return (int)fread(buf, 1, bytes, (FILE *)user);
}

/* Offline decode+mix of MP3 -> S16 stereo WAV at `rate` (headless; arccore
 * only). This is the --audio-dump test path and needs no audio device. */
int arc_main_run_audio_dump(const char *mp3_path, const char *wav_path, int rate)
{
    FILE *f = fopen(mp3_path, "rb");
    if (!f) { fprintf(stderr, "arcport: cannot open MP3 input (errno=%d)\n", errno); return 1; }

    arc_mp3_stream st;
    if (arc_mp3_stream_open(&st, file_read, f, rate) != 0) {
        fprintf(stderr, "arcport: no decodable MP3 frame in input\n");
        fclose(f);
        return 1;
    }

    arc_mixer mix;
    arc_mixer_init(&mix, rate);
    arc_mixer_add(&mix, arc_mp3_stream_src, &st, ARC_MIX_UNITY_VOLUME);

    arc_wav wav;
    if (arc_wav_open(&wav, wav_path, rate, 2) != 0) {
        fprintf(stderr, "arcport: cannot write WAV output (errno=%d)\n", errno);
        arc_mp3_stream_close(&st);
        fclose(f);
        return 1;
    }

    int16_t buf[1024 * 2];
    uint64_t total = 0;
    const uint64_t cap_frames = (uint64_t)rate * 3600u; /* 1 h runaway guard */
    int rc = 0;
    while (arc_mixer_active(&mix) && total < cap_frames) {
        arc_mixer_mix(&mix, buf, 1024);
        if (arc_wav_write(&wav, buf, 1024) != 0) { rc = 1; break; }
        total += 1024;
    }
    if (arc_wav_close(&wav) != 0) rc = 1;

    printf("[audio-dump] frames=%llu rate=%d ch=2 "
           "src_rate=%d src_ch=%d peak_bytes=%zu\n",
           (unsigned long long)total, rate,
           arc_mp3_stream_src_rate(&st), arc_mp3_stream_channels(&st),
           arc_mp3_stream_peak_bytes(&st));

    arc_mp3_stream_close(&st);
    fclose(f);
    return rc;
}

int arc_main_read_bik_bytes(const char *path, const char *data_dir,
                            uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    if (data_dir && *data_dir) {
        char err[256];
        arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
        if (v) {
            size_t vlen = 0;
            void *vraw = arc_vfs_read(v, path, &vlen, NULL, 0);
            arc_vfs_close(v);
            if (vraw && vlen > 0) {
                *out_buf = (uint8_t *)vraw;
                *out_len = vlen;
                return 0;
            }
            free(vraw);
        }
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "arcport: cannot open BIK input (errno=%d)\n", errno);
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 1; }
    long sz = ftell(f);
    if (sz <= 0 || (unsigned long)sz > 512ul * 1024ul * 1024ul) {
        fprintf(stderr, "arcport: bad BIK input size (len=%ld)\n", sz);
        fclose(f);
        return 1;
    }
    rewind(f);
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); return 1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return 1;
    }
    fclose(f);
    *out_buf = buf;
    *out_len = (size_t)sz;
    return 0;
}

size_t arc_main_weather_drops_to_surface(const arc_weather *w, uint64_t time_us,
                                         arc_surface *s, int cam_ox, int cam_oy,
                                         int indoor)
{
    if (!s || !s->px || s->w <= 0 || s->h <= 0) return 0u;
    arc_weather_drop drops[ARC_WEATHER_MAX_DROPS];
    size_t n = arc_weather_build_drops(w, time_us, s->w, s->h, cam_ox, cam_oy,
                                       indoor, drops, ARC_WEATHER_MAX_DROPS);
    for (size_t i = 0u; i < n; ++i) {
        const arc_weather_drop *d = &drops[i];
        if (d->x < 0 || d->y < 0 || d->x >= s->w || d->y >= s->h ||
            d->w <= 0 || d->h <= 0) continue;
        int width = d->w < s->w - d->x ? d->w : s->w - d->x;
        int height = d->h < s->h - d->y ? d->h : s->h - d->y;
        uint32_t alpha = d->argb >> 24;
        uint32_t src_r = ((d->argb >> 16) & 255u) * alpha;
        uint32_t src_g = ((d->argb >> 8) & 255u) * alpha;
        uint32_t src_b = (d->argb & 255u) * alpha;
        for (int y = 0; y < height; ++y) {
            uint32_t *row = s->px + (size_t)(d->y + y) * (size_t)s->w + (size_t)d->x;
            for (int x = 0; x < width; ++x) {
                uint32_t dst = row[x], inv = 255u - alpha;
                uint32_t r = (src_r + ((dst >> 16) & 255u) * inv) / 255u;
                uint32_t g = (src_g + ((dst >> 8) & 255u) * inv) / 255u;
                uint32_t b = (src_b + (dst & 255u) * inv) / 255u;
                row[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
    if (n != 0u) arc_surface_dirty_all(s);
    return n;
}

#if ARCPORT_HAVE_SDL
int arc_main_bik_splash_compose(arc_bik_player *player, arc_bik *bik,
                                uint32_t frame, uint32_t *dst, int w, int h)
{
    int rc = -1;
    if (player) {
        rc = arc_bik_player_render_argb(player, dst, w, h, w);
        if (rc == 0) return 0;
    }
    if (bik && arc_bik_render_frame_argb(bik, frame, dst, w, h, w) == ARC_FMT_OK)
        return rc > 0 ? rc : 0;
    if (rc > 0) {
        if (!dst || w <= 0 || h <= 0) return -1;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                dst[(size_t)y * (size_t)w + (size_t)x] = 0xFF000000u;
        return rc;
    }
    return -1;
}

void arc_main_bik_compose_frame(void *ctx, arc_surface *s, uint64_t frame)
{
    const arc_bik_play_ctx *bp = (const arc_bik_play_ctx *)ctx;
    if (!bp || !bp->bik || !s || !s->px || bp->frame_count == 0u) return;
    uint32_t fi = (uint32_t)(frame % bp->frame_count);
    if (bp->stream) {
        /* ARC-25: present the newest frame whose PTS has arrived on the
         * audio clock (stateless AV-sync plan) instead of free-running on
         * the present counter. */
        arc_bik_avsync av;
        if (arc_bik_avsync_plan(bp->bik,
                                arc_bik_audio_stream_elapsed_ms(bp->stream),
                                &av) == ARC_FMT_OK) {
            fi = av.present_frame;
        }
    }
    arc_main_bik_splash_compose(bp->player, bp->bik, fi, s->px, s->w, s->h);
    s->dx0 = 0;
    s->dy0 = 0;
    s->dx1 = s->w;
    s->dy1 = s->h;
}

int arc_main_bik_player_mix_src(void *ctx, int16_t *out, int frames)
{
    if (frames <= 0) return 0;
    return (int)arc_bik_player_audio_src(ctx, out, (size_t)frames);
}

static int arc_main_bik_player_should_stop(void *ctx)
{
    const arc_bik_play_ctx *bp = (const arc_bik_play_ctx *)ctx;
    return bp && bp->player && arc_bik_player_done(bp->player) &&
           arc_bik_player_presented(bp->player);
}

int arc_main_run_bik_play_sdl(const uint8_t *braw, size_t blen, arc_bik *bik,
                             const arc_bik_info *bi, int render_w, int render_h,
                             int frames, int fullscreen, int vsync, int stats,
                             const char *stats_csv, const char *renderer,
                             const char *present_trace, int present_delay_ms)
{
    const int rate = 44100;
    arc_bik_player *player = arc_bik_player_open_mem(braw, blen, rate);
    arc_bik_audio_stream bast;
    arc_mixer bmix;
    arc_audio *badev = NULL;
    arc_audio_src_fn audio_src = NULL;
    void *audio_ctx = NULL;
    int bstream_open = 0;
    if (player) {
        if (arc_bik_player_has_audio(player)) {
            audio_src = arc_main_bik_player_mix_src;
            audio_ctx = player;
        }
    } else if (bi->audio_track_count > 0u) {
        if (arc_bik_audio_stream_open(&bast, bik, 0u, rate) == 0) {
            bstream_open = 1;
            audio_src = arc_bik_audio_stream_src;
            audio_ctx = &bast;
        } else {
            printf("[bik] audio stream open failed; silent preview\n");
        }
    }

    if (audio_src) {
        arc_mixer_init(&bmix, rate);
        if (arc_mixer_add(&bmix, audio_src, audio_ctx, ARC_MIX_UNITY_VOLUME) < 0 ||
            arc_audio_open(&badev, &bmix) != 0) {
            printf("[bik] audio device unavailable; silent preview\n");
            if (bstream_open) {
                arc_bik_audio_stream_close(&bast);
                bstream_open = 0;
            }
        }
    }

    int preview_frames = frames > 0 ? frames : (player ? 0 : (int)bi->frame_count);
    int mode = arc_main_parse_renderer(renderer);
    arc_bik_play_ctx bctx = {
        .bik = bik, .player = player, .frame_count = bi->frame_count,
        .stream = bstream_open ? &bast : NULL,
    };
    arc_plat_opts wo = {
        .render_w = render_w, .render_h = render_h,
        .frames = preview_frames,
        .fullscreen = fullscreen, .vsync = vsync,
        .stats = stats, .stats_csv = stats_csv,
        .renderer = mode >= 0 ? mode : ARC_RENDERER_AUTO,
        .compose = arc_main_bik_compose_frame, .compose_ctx = &bctx,
        .should_stop = player ? arc_main_bik_player_should_stop : NULL,
        .present_trace = present_trace, .present_delay_ms = present_delay_ms,
    };
    int rc = arc_plat_run(&wo);
    if (badev) arc_audio_close(badev);
    if (player) arc_bik_player_close(player);
    if (bstream_open) {
        printf("[bik] audio decode: %u broken packets, clock %u ms "
               "(payload: documented-silence subset)\n",
               (unsigned)bast.decode_errors,
               (unsigned)arc_bik_audio_stream_elapsed_ms(&bast));
        arc_bik_audio_stream_close(&bast);
    }
    return rc;
}

/* Live MP3 playback through the SDL audio device. With `want_window` a present
 * window shows the demo scene while the music plays; otherwise audio-only. */
int arc_main_run_audio_play(const char *mp3_path, int rate, int want_window,
                            const arc_plat_opts *wopts)
{
    FILE *f = fopen(mp3_path, "rb");
    if (!f) { fprintf(stderr, "arcport: cannot open MP3 input (errno=%d)\n", errno); return 1; }

    arc_mp3_stream st;
    if (arc_mp3_stream_open(&st, file_read, f, rate) != 0) {
        fprintf(stderr, "arcport: no decodable MP3 frame in input\n");
        fclose(f);
        return 1;
    }

    arc_mixer mix;
    arc_mixer_init(&mix, rate);
    arc_mixer_add(&mix, arc_mp3_stream_src, &st, ARC_MIX_UNITY_VOLUME);

    arc_audio *au = NULL;
    if (arc_audio_open(&au, &mix) != 0) {
        fprintf(stderr, "arcport: audio device unavailable "
                        "(use --audio-dump for headless tests)\n");
        arc_mp3_stream_close(&st);
        fclose(f);
        return 1;
    }

    int rc = 0;
    if (want_window) {
        rc = arc_plat_run(wopts);          /* scene window; audio plays in bg */
    } else {
        while (arc_audio_playing(au)) SDL_Delay(50);
    }

    arc_audio_close(au);
    printf("[audio-play] rate=%d src_rate=%d src_ch=%d peak_bytes=%zu\n",
           rate, arc_mp3_stream_src_rate(&st),
           arc_mp3_stream_channels(&st), arc_mp3_stream_peak_bytes(&st));
    arc_mp3_stream_close(&st);
    fclose(f);
    return rc;
}
#endif

void arc_main_sort_events_by_t_ms(arc_input_script *script)
{
    for (int i = 1; i < script->count; i++) {
        arc_input_event ev = script->events[i];
        int j = i;
        while (j > 0 && script->events[j - 1].t_ms > ev.t_ms) {
            script->events[j] = script->events[j - 1];
            j--;
        }
        script->events[j] = ev;
    }
}

/* B-107/B-108: stamp a bounded walkability window (B-106 load-time
 * derivation) around the initial center and hand it to the controller for
 * A* click-to-move. Static storage, zero heap on the hot path. B-108: the
 * window MIGRATES — each coop tick the controller calls ctl_walk_migrate_cb
 * with the camera center; once the center reaches the outer quarter band of
 * the stamped window, the arc_walk_win is re-stamped around it (grid
 * allocation reused, loader sectors re-viewed) and re-attached, dropping any
 * stale grid-local path. Clicks outside the current window or bounded A*
 * failures keep the legacy per-tick planner (B-105 behaviour). */
static int ctl_walk_migrate_cb(void *ctx, int cx, int cy)
{
    arc_ctl_walk_bundle *b = (arc_ctl_walk_bundle *)ctx;
    if (!b || !b->win) return -1;
    int rc = arc_walk_win_migrate(b->win, cx, cy);
    if (rc == 1) {
        arc_realmap_ctl_set_astar(b->ctl, &b->win->grid,
                                  b->win->ox, b->win->oy, b->astar);
    }
    return rc;
}

void arc_main_ctl_attach_walk_astar(arc_realmap_ctl *ctl, arc_map_loader *loader,
                                    arc_ctl_walk_bundle *bundle, arc_walk_win *win,
                                    arc_astar_ctx *astar, int cx, int cy)
{
    if (!ctl || !loader || !bundle) return;
    if (arc_walk_win_init(win, loader, cx, cy) != 0) return;
    arc_astar_init(astar);
    bundle->win = win;
    bundle->astar = astar;
    bundle->ctl = ctl;
    arc_realmap_ctl_set_astar(ctl, &win->grid, win->ox, win->oy, astar);
    arc_realmap_ctl_set_walk_migrate(ctl, ctl_walk_migrate_cb, bundle);
}

int arc_main_run_input_script_replay(const char *data_dir, int map_index,
                                     int has_center, int center_tx, int center_ty,
                                     int no_objects, int coop, int frames, int shot_frame,
                                     const char *shot_path, int stats,
                                     int render_w, int render_h,
                                     const char *script_path,
                                     int hud_enabled, int compact_ui)
{
    int err_line = 0;
    arc_input_script script;
    int s_rc = arc_input_script_load(&script, script_path, &err_line);
    if (s_rc == -1) {
        fprintf(stderr, "arcport: failed to open input script\n");
        return 2;
    }
    if (s_rc == -2) {
        fprintf(stderr, "arcport: input script error on line %d\n", err_line);
        return 2;
    }
    arc_main_sort_events_by_t_ms(&script);

    /* 10 min cap at 16 ms logic ticks (10 * 60 * 1000 / 16 = 37500) */
    uint64_t derived_frames = ((uint64_t)script.max_t_ms + 15) / 16 + 1;
    if (derived_frames > 37500 || (frames > 0 && (uint64_t)frames > 37500)) {
        fprintf(stderr, "arcport: input script frame count exceeds cap\n");
        arc_input_script_free(&script);
        return 2;
    }

    char vfs_err[128];
    arc_vfs *v = arc_vfs_open(data_dir, vfs_err, sizeof vfs_err);
    if (!v) {
        fprintf(stderr, "arcport: failed to open data directory\n");
        arc_input_script_free(&script);
        return 1;
    }

    arc_map_vfs_list ml;
    if (arc_map_vfs_list_maps(v, &ml) != 0) {
        fprintf(stderr, "arcport: failed to collect maps\n");
        arc_input_script_free(&script);
        arc_vfs_close(v);
        return 1;
    }

    if ((size_t)map_index >= ml.count) {
        fprintf(stderr, "arcport: map-index %d out of range (total maps: %zu)\n",
                map_index, ml.count);
        arc_input_script_free(&script);
        arc_map_vfs_list_free(&ml);
        arc_vfs_close(v);
        return 1;
    }

    arc_real_map_vfs_scene rms_vfs;
    if (arc_real_map_vfs_scene_open(&rms_vfs, v, ml.entries[map_index].map_dir,
                                    render_w, render_h,
                                    has_center, center_tx, center_ty,
                                    !no_objects) != 0) {
        fprintf(stderr, "arcport: failed to open map index %d\n", map_index);
        arc_input_script_free(&script);
        arc_map_vfs_list_free(&ml);
        arc_vfs_close(v);
        return 1;
    }
    arc_map_vfs_list_free(&ml);

    if (coop) {
        rms_vfs.rms.scene.draw_markers = 1;
        arc_coop_world w = arc_scene_coop_world(&rms_vfs.rms.scene);
        arc_coop_join(&rms_vfs.rms.scene.coop, 0, rms_vfs.rms.center_tx, rms_vfs.rms.center_ty, &w);
    }

    arc_bindings bindings_p1, bindings_p2;
    arc_bindings_defaults(&bindings_p1);
    arc_bindings_defaults(&bindings_p2);
    if (coop) {
        bindings_p1.key[ARC_KEY_UP].type = ARC_ACT_NONE;
        bindings_p1.key[ARC_KEY_DOWN].type = ARC_ACT_NONE;
        bindings_p1.key[ARC_KEY_LEFT].type = ARC_ACT_NONE;
        bindings_p1.key[ARC_KEY_RIGHT].type = ARC_ACT_NONE;

        bindings_p2.key[ARC_KEY_W].type = ARC_ACT_NONE;
        bindings_p2.key[ARC_KEY_S].type = ARC_ACT_NONE;
        bindings_p2.key[ARC_KEY_A].type = ARC_ACT_NONE;
        bindings_p2.key[ARC_KEY_D].type = ARC_ACT_NONE;
    }

    arc_mkb mkb_p1, mkb_p2;
    arc_mkb_init(&mkb_p1, ARC_P1);
    arc_mkb_init(&mkb_p2, ARC_P2);

    arc_touch touch_p1;
    arc_touch_init(&touch_p1, ARC_P1, render_w, render_h);

    arc_pad pad_p1, pad_p2;
    arc_pad_init(&pad_p1, ARC_P1, render_w, render_h);
    arc_pad_init(&pad_p2, ARC_P2, render_w, render_h);
    pad_p1.have_last = 1; pad_p1.last_ms = 0;
    pad_p2.have_last = 1; pad_p2.last_ms = 0;

    arc_coop_live live_in;
    arc_coop_live_init(&live_in, ARC_COOP_STICK_DEADZONE);

    arc_realmap_ctl ctl;
    arc_realmap_ctl_init(&ctl, &rms_vfs.rms.scene, coop,
                         rms_vfs.rms.center_tx, rms_vfs.rms.center_ty,
                         (arc_realmap_set_center_fn)arc_real_map_scene_set_center,
                         &rms_vfs.rms);
    if (coop) {
        static arc_walk_win walk_win;
        static arc_astar_ctx astar_pool;
        static arc_ctl_walk_bundle walk_bundle;
        arc_main_ctl_attach_walk_astar(&ctl, rms_vfs.loader, &walk_bundle, &walk_win,
                              &astar_pool,
                              rms_vfs.rms.center_tx, rms_vfs.rms.center_ty);
    }

    arc_action act_buf[128];
    arc_action_queue act_q;
    arc_action_queue_init(&act_q, act_buf, 128);

    arc_ui_hud hud;
    arc_ui_hud_model hud_model;
    if (hud_enabled) {
        arc_ui_hud_init(&hud, render_w, render_h, compact_ui);
        memset(&hud_model, 0, sizeof hud_model);
        hud_model.hp = 100;
        hud_model.max_hp = 100;
        hud_model.fatigue = 100;
        hud_model.max_fatigue = 100;
        hud_model.ap = 12;
        hud_model.max_ap = 12;
        hud_model.coop_active = coop;
        hud_model.p2_hp = 80;
        hud_model.p2_max_hp = 80;
        hud_model.day = 1;
        hud_model.hour = 8;
        hud_model.minute = 30;
    }

    int total_frames = frames > 0 ? frames : (int)derived_frames;
    int ev_idx = 0;
    int hud_press_consumed[2] = { 0, 0 };
    int p1_aim_seen = 0;
    /* B-116: the P2 aim reticle becomes visible with the first cursor motion
     * of the P2 pad (right stick, B-114) and then stays at its last pixel. */
    int p2_aim_seen = 0;

    for (int f = 0; f < total_frames; f++) {
        uint32_t t_frame_end = (uint32_t)(f + 1) * 16;
        while (ev_idx < script.count && script.events[ev_idx].t_ms < t_frame_end) {
            const arc_input_event *ev = &script.events[ev_idx++];
            if (ev->type == ARC_EV_MOUSE_MOTION) {
                p1_aim_seen = 0;
            }
            if (hud_enabled && ev->type == ARC_EV_KEY && ev->value == 1) {
                uint16_t k = ev->code;
                if (k == ARC_KEY_F10 || k == ARC_KEY_I || k == ARC_KEY_C ||
                    k == ARC_KEY_L || k == ARC_KEY_ESC) {
                    int pl = (ev->device == 1) ? ARC_COOP_OWNER_P2 : ARC_COOP_OWNER_P1;
                    arc_ui_hud_key(&hud, pl, k);
                }
            }
            arc_coop_live_feed(&live_in, ev);
            if (ev->type == ARC_EV_TOUCH) {
                arc_touch_feed(&touch_p1, ev, &act_q);
            } else if (ev->type == ARC_EV_MOUSE_MOTION || ev->type == ARC_EV_MOUSE_BUTTON ||
                       ev->type == ARC_EV_MOUSE_WHEEL) {
                arc_mkb_feed(&mkb_p1, ev, &bindings_p1, &act_q);
            } else if (ev->type == ARC_EV_KEY) {
                arc_mkb_feed(&mkb_p1, ev, &bindings_p1, &act_q);
                if (coop) {
                    arc_mkb_feed(&mkb_p2, ev, &bindings_p2, &act_q);
                }
            } else if (ev->type == ARC_EV_PAD_BUTTON || ev->type == ARC_EV_PAD_AXIS) {
                if (ev->device == ARC_P1) {
                    int q0 = act_q.len;
                    arc_pad_feed(&pad_p1, ev, &bindings_p1, &act_q);
                    if (hud_enabled) {
                        for (int k = q0; k < act_q.len; k++) {
                            if (act_q.buf[k].type == ARC_ACT_MENU || act_q.buf[k].type == ARC_ACT_HOTKEY) {
                                arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P1, act_q.buf[k].code);
                            }
                        }
                    }
                } else if (ev->device == ARC_P2) {
                    int q0 = act_q.len;
                    arc_pad_feed(&pad_p2, ev, &bindings_p2, &act_q);
                    if (hud_enabled) {
                        for (int k = q0; k < act_q.len; k++) {
                            if (act_q.buf[k].type == ARC_ACT_MENU || act_q.buf[k].type == ARC_ACT_HOTKEY) {
                                arc_ui_hud_cmd(&hud, ARC_COOP_OWNER_P2, act_q.buf[k].code);
                            }
                        }
                    }
                }
            }
        }
        arc_mkb_update(&mkb_p1, t_frame_end, &bindings_p1, &act_q);
        if (coop) {
            arc_mkb_update(&mkb_p2, t_frame_end, &bindings_p2, &act_q);
        }
        arc_touch_update(&touch_p1, t_frame_end, &act_q);
        int q_pad1 = act_q.len;
        arc_pad_update(&pad_p1, t_frame_end, &bindings_p1, &act_q);
        for (int k = q_pad1; k < act_q.len; k++) {
            if (act_q.buf[k].type == ARC_ACT_CURSOR) {
                p1_aim_seen = 1;
            }
        }
        if (coop) {
            arc_pad_update(&pad_p2, t_frame_end, &bindings_p2, &act_q);
        }

        for (int a = 0; a < act_q.len; a++) {
            int p_idx = (act_q.buf[a].player == ARC_P2) ? 1 : 0;
            int pl = (p_idx == 1) ? ARC_COOP_OWNER_P2 : ARC_COOP_OWNER_P1;
            if (hud_enabled) {
                if (act_q.buf[a].type == ARC_ACT_PRIMARY_DOWN) {
                    int consumed = 0;
                    arc_ui_hud_click(&hud, render_w, render_h, act_q.buf[a].x, act_q.buf[a].y, pl, &consumed);
                    hud_press_consumed[p_idx] = consumed;
                    if (consumed) {
                        continue;
                    }
                } else if (hud_press_consumed[p_idx]) {
                    if (act_q.buf[a].type == ARC_ACT_DRAG_BEGIN ||
                        act_q.buf[a].type == ARC_ACT_DRAG_MOVE ||
                        act_q.buf[a].type == ARC_ACT_DRAG_END) {
                        continue;
                    }
                    if (act_q.buf[a].type == ARC_ACT_PRIMARY_UP) {
                        hud_press_consumed[p_idx] = 0;
                        continue;
                    }
                } else if (act_q.buf[a].type == ARC_ACT_PRIMARY_UP) {
                    int consumed = 0;
                    arc_ui_hud_click(&hud, render_w, render_h, act_q.buf[a].x, act_q.buf[a].y, pl, &consumed);
                    if (consumed) {
                        continue;
                    }
                }
            }
            if (coop && act_q.buf[a].type == ARC_ACT_CURSOR &&
                act_q.buf[a].player == ARC_P2) {
                p2_aim_seen = 1;
            }
            arc_realmap_ctl_action(&ctl, &act_q.buf[a]);
        }
        act_q.len = 0;

        arc_coop_move pad_p1_move = arc_coop_live_move(&live_in, ARC_P1);
        arc_coop_move pad_p2_move = arc_coop_live_move(&live_in, ARC_P2);
        arc_realmap_ctl_tick(&ctl, pad_p1_move, pad_p2_move);
    }
    arc_input_script_free(&script);

    /* B-116: render the P2 aim reticle (pad cursor pixel) and the confirmed
     * companion target tile into the scene overlay before the final frame. */
    if (coop) {
        arc_scene_set_p2_overlay(&rms_vfs.rms.scene, p2_aim_seen,
                                 pad_p2.cx, pad_p2.cy,
                                 ctl.p2_has_target, ctl.p2_target_tx,
                                 ctl.p2_target_ty);
    }

    uint32_t *buf = (uint32_t *)malloc((size_t)render_w * (size_t)render_h * 4);
    if (!buf) {
        arc_real_map_vfs_scene_close(&rms_vfs);
        arc_vfs_close(v);
        return 1;
    }
    arc_surface surf;
    arc_surface_init(&surf, buf, render_w, render_h);
    int rc = arc_real_map_scene_render(&rms_vfs.rms, &surf);
    if (rc != 0) {
        fprintf(stderr, "arcport: render failed\n");
        free(buf);
        arc_real_map_vfs_scene_close(&rms_vfs);
        arc_vfs_close(v);
        return 1;
    }

    if (hud_enabled) {
        hud_model.p1_cursor_active = p1_aim_seen;
        hud_model.p1_cursor_x = pad_p1.cx;
        hud_model.p1_cursor_y = pad_p1.cy;
        arc_ui_hud_render(&hud, &surf, &hud_model);
    }

    if (shot_path) {
        int wrc = arc_png_write_argb(shot_path, buf, render_w, render_h);
        if (wrc != 0) {
            fprintf(stderr, "arcport: screenshot write failed (png write)\n");
            free(buf);
            arc_real_map_vfs_scene_close(&rms_vfs);
            arc_vfs_close(v);
            return 1;
        }
        int out_frame = shot_frame > 0 ? shot_frame : (frames > 0 ? frames : total_frames);
        printf("wrote screenshot (%dx%d, frame %d)\n", render_w, render_h, out_frame);
    }

    if (stats) {
        arc_scene_stats st;
        arc_real_map_scene_get_stats(&rms_vfs.rms, &st);
        arc_realmap_stats rst;
        arc_realmap_ctl_get_stats(&ctl, &rst);
        printf("[stats] map=on tiles_drawn=%llu tiles_culled=%llu fallback_draws=%llu "
               "objects_drawn=%llu objects_culled=%llu objects_skipped=%llu "
               "object_fallbacks=%llu p1_tile_steps=%llu p1_blocked_steps=%llu "
               "p2_tile_steps=%llu p2_blocked_steps=%llu "
               "clicks=%llu drags=%llu scrolls=%llu walk_restamps=%llu p1_slides=%llu p2_slides=%llu\n",
               (unsigned long long)st.tile_sprites_drawn,
               (unsigned long long)st.tiles_culled,
               (unsigned long long)st.fallback_draws,
               (unsigned long long)st.objects_drawn,
               (unsigned long long)st.objects_culled,
               (unsigned long long)st.objects_skipped,
               (unsigned long long)st.object_fallbacks,
               (unsigned long long)rst.p1_tile_steps,
               (unsigned long long)rst.p1_blocked_steps,
               (unsigned long long)rst.p2_tile_steps,
               (unsigned long long)rst.p2_blocked_steps,
               (unsigned long long)rst.clicks,
               (unsigned long long)rst.drags,
               (unsigned long long)rst.scrolls,
               (unsigned long long)rst.walk_restamps,
               (unsigned long long)rst.p1_slides,
               (unsigned long long)rst.p2_slides);
    }

    free(buf);
    arc_real_map_vfs_scene_close(&rms_vfs);
    arc_vfs_close(v);
    return 0;
}
