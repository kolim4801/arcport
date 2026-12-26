/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "main_media.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core/version.h"
#include "core/present.h"
#include "core/clock.h"
#include "core/scene.h"
#include "core/compose.h"
#include "core/demo.h"
#include "core/png.h"
#include "core/audio_mix.h"
#include "core/sfx_bus.h"
#include "core/mp3_stream.h"
#include "coop/coopdemo.h"
#include "art/artdemo.h"
#include "scene/mapdemo.h"
#include "scene/fow.h"
#include "scene/weather.h"
#include "vfs/vfs.h"
#include "map/maploader.h"
#include "map/walkwin.h"
#include "map/mapscene.h"
#include "map/mapscene_vfs.h"
#include "game/objact.h"
#include "input/action.h"
#include "input/event.h"
#include "input/bindings.h"
#include "input/mouse_kbd.h"
#include "input/gamepad.h"
#include "input/touch.h"
#include "input/detect.h"
#include "input/script.h"
#include "coop/live_input.h"
#include "scene/realmap_ctl.h"
#include "ui/hud.h"
#include "fmt/art.h"
#include "fmt/bik.h"
#include "fmt/fmt.h"
#include "fmt/mes.h"
#include "fmt/rdle.h"
#include "script/dlg.h"
#include "script/dlgrun.h"
#include "script/dlgeval.h"
#include "script/scrvfs.h"
#include "script/condlive.h"
#include "game/barter.h"
#include "game/campaign.h"
#include "game/progression.h"
#include "game/savestate.h"
#include "game/travel.h"
#include "map/objfield.h"
#include "art/objaid.h"

#define ARC_SKIN_PX_MAX 560
#if ARCPORT_HAVE_SDL
#include "platform/present_sdl.h"
#include "platform/gpu_sdl.h"
#include "platform/prefetch_sdl.h"
#include "platform/audio_sdl.h"
#include "platform/music_loader_sdl.h"
#include "platform/coop_live_sdl.h"
#include <SDL.h>
#endif

/* LEGAL.md zero-path/name-leakage (ARC-27, audit #15 rest): diagnostics and
 * stats output never interpolate user-supplied or game-data strings — no
 * file names or basenames, no map/location names, no free status/dialogue
 * text. Failure paths print a category (+ errno/length) only; option errors
 * name the option, never the offending token. */

#define usage arc_main_usage
#define parse_int arc_main_parse_int
#define parse_center arc_main_parse_center
#define opt_value arc_main_opt_value

/* =========================================================================
 * Full Arcanum Front-End & Campaign Session (Splash -> Main Menu ->
 * Single Player -> Character Selection -> IFS Zephyr Crash Site In-Game)
 * ========================================================================= */
typedef enum {
    ARC_GAME_SPLASH        = 0,
    ARC_GAME_MAIN_MENU     = 1,
    ARC_GAME_SINGLE_PLAYER = 2,
    ARC_GAME_CHAR_SELECT   = 3,
    ARC_GAME_CHAR_EDIT     = 4,
    ARC_GAME_CHAR_SHOP     = 5,
    ARC_GAME_INGAME        = 6,
    ARC_GAME_OPTIONS_MENU  = 7,
    ARC_GAME_LOAD_MENU     = 8,
    ARC_GAME_CREDITS       = 9,
    ARC_GAME_NEW_GAME_MENU = 10
} arc_game_screen;

enum {
    ARC_ANIM_IDLE        = 0u,  /* 'a' */
    ARC_ANIM_WALK        = 1u,  /* 'b' */
    ARC_ANIM_SNEAK_WALK  = 3u,  /* 'd' */
    ARC_ANIM_SNEAK_IDLE  = 5u,  /* 'f' */
    ARC_ANIM_RUN         = 6u,  /* 'g' */
    ARC_ANIM_DEATH       = 7u,  /* 'h' */
    ARC_ANIM_GETUP       = 8u,  /* 'i' */
    ARC_ANIM_KNEEL       = 9u,  /* 'j' */
    ARC_ANIM_USE         = 10u, /* 'k' */
    ARC_ANIM_FIDGET      = 12u, /* 'm' */
    ARC_ANIM_RECOIL      = 13u, /* 'n' */
    ARC_ANIM_CAST        = 14u, /* 'o' */
    ARC_ANIM_CRIT_DECAP  = 17u, /* 'r' */
    ARC_ANIM_CRIT_TORSO  = 18u, /* 's' */
    ARC_ANIM_CRIT_LEG    = 19u, /* 't' */
    ARC_ANIM_ATTACK      = 20u, /* 'u' */
    ARC_ANIM_ATTACK2     = 21u, /* 'v' */
    ARC_ANIM_STUNNED     = 23u  /* 'x' */
};

#define k_pregen_specs arc_main_pregen_specs
#define k_custom_bgs arc_main_custom_bgs
#define k_shop_catalog arc_main_shop_catalog

typedef struct real_map_window_state real_map_window_state; /* fwd: full def below */

typedef struct {
    uint32_t uid;
    int32_t  pro_id;
    int32_t  qty;
    int32_t  map_id;
    int32_t  tx, ty;
    char     name[64];
    uint8_t  active;
} game_ground_drop;

#define ARC_GAME_MAX_VFX 48

typedef struct {
    uint32_t step_ms;
    uint32_t step_dur_ms;
    uint32_t step_carry_ms;
    uint32_t anim_ms;
    uint32_t fidget_cd_ms;
    uint32_t base_art_id;
    int32_t  step_dx, step_dy;
    uint8_t  rot;
    uint8_t  anim;
    uint8_t  frame;
    uint8_t  oneshot_anim;
    uint8_t  oneshot_hold;
    uint8_t  dying;
    uint8_t  move_gait;
    uint8_t  atk_alt;
    uint8_t  phase_init;
} game_mob_anim_state;

typedef struct {
    int32_t  tx, ty;
    uint32_t aid;
    uint32_t anim_ms;
    uint8_t  frame;
    uint8_t  active;
    uint8_t  translucent;
} game_vfx_entry;

#define ARC_GAME_MAX_PROJS 16
enum {
    GAME_PROJ_ARROW = 1,
    GAME_PROJ_BULLET = 2,
    GAME_PROJ_THROWN = 3,
    GAME_PROJ_SPELL_FIRE = 4,
    GAME_PROJ_SPELL_ARCANE = 5,
    GAME_PROJ_SPELL_LIGHTNING = 6
};

typedef struct {
    int32_t  from_tx, from_ty;
    int32_t  to_tx, to_ty;
    uint32_t elapsed_ms, dur_ms;
    uint8_t  kind;
    uint8_t  active;
} game_proj_entry;

#define ARC_GAME_MAX_FLOATS 16
typedef struct {
    int32_t  tx, ty;
    uint32_t elapsed_ms, dur_ms, argb;
    char     text[24];
    uint8_t  active;
} game_float_text;

#if ARCPORT_HAVE_SDL
typedef struct game_music_slot {
    uint8_t       *data;
    size_t         len, pos;
    arc_mp3_stream st;
    int            voice, active;
} game_music_slot;
#endif

typedef struct {
    arc_game_screen   screen;
    uint32_t          splash_ticks;
    arc_bik          *splash_bik;
    uint32_t          splash_bik_frame;
    /* ARC-25: Bink Audio stream wired as a mixer voice during splash
     * playback; its output-frame clock is the audio-master source for the
     * AV-sync frame advance. Pure fmt types (stays outside the SDL gate;
     * only the audio-device attach is SDL-gated). */
    arc_bik_audio_stream splash_au;
    int               splash_au_open;
    int               splash_au_voice; /* mixer slot or -1 */
    /* ARC-25 review fix (gpt-6.1-sol FAIL): stall detection for the audio
     * clock — a stream that is not EOF but whose delivered clock stopped
     * advancing (voice wiped by a mixer re-init, dead device) must fall
     * back to the wall clock instead of freezing the splash. */
    uint32_t          splash_au_last_ms;
    int               splash_au_stalled;
    int               menu_cursor;
    int               sp_cursor;
    int               new_game_cursor;
    int               char_idx;
    int               custom_mode;   /* 0 = Pregen, 1 = Custom Character */
    int               cc_row;        /* 0..3 left-column oval focus in CHAR_SELECT */
    int               custom_race;   /* 0..11 race/gender index */
    int               custom_bg;     /* 0..7 background index */
    char              custom_name[64];
    int               shop_cursor;   /* 0..7 shop row cursor */
    int               shop_bought[8];
    int               opt_cursor;    /* 0..5 front-end options cursor */
    int               opt_difficulty;/* 0=Normal, 1=Hard, 2=Easy */
    int               stick_nav_x;   /* edge detector for left stick X */
    int               stick_nav_y;   /* edge detector for left stick Y */
    int               quit_requested;

    /* Owned raw font buffers for arc_ui_hud */
    uint8_t          *font_body_raw;
    size_t            font_body_len;
    arc_art           font_body_art;
    arc_ui_font       font_body_ui;

    uint8_t          *font_menu_raw;
    size_t            font_menu_len;
    arc_art           font_menu_art;
    arc_ui_font       font_menu_ui;
    int               have_menu_font;

    uint8_t          *font_dlg_raw;
    size_t            font_dlg_len;
    arc_art           font_dlg_art;
    arc_ui_font       font_dlg_ui;
    int               have_dlg_font;

    uint8_t          *font_title_raw;
    size_t            font_title_len;
    arc_art           font_title_art;
    arc_ui_font       font_title_ui;
    int               have_title_font;

    /* Decoded front-end .art slices */
    arc_ui_art_slice  art_splash;
    arc_ui_art_slice  art_mainmenu;
    arc_ui_art_slice  art_singleplayer;
    arc_ui_art_slice  art_options_bg;
    arc_ui_art_slice  art_char_top;
    arc_ui_art_slice  art_char_base;
    arc_ui_art_slice  art_custom_base;
    arc_ui_art_slice  art_char_bot;
    arc_ui_art_slice  art_back_but;
    arc_ui_art_slice  art_next_but;
    arc_ui_art_slice  art_barter;
    arc_ui_art_slice  art_saveload;
    arc_ui_art_slice  art_portraits[12];
    arc_ui_art_slice  art_virgil_port;
    arc_ui_art_slice  art_merchant_port;
    arc_ui_art_slice  art_merchant_ports[6];
    int               load_cursor;

    /* Decoded HUD skin slices */
    arc_ui_hud_skin   skin;
    uint32_t         *skin_px_owned[ARC_SKIN_PX_MAX];
    int               skin_px_count;

    /* Pregen character text loaded from VFS .mes */
    char              pregen_names[12][64];
    char              pregen_bios[12][640];

    /* Campaign & Dialogue subsystem */
    arc_campaign      camp;
    arc_inv_world    *inv_world;
    arc_cache        *scr_cache;
    arc_scr_store    *scr_store;
    arc_dlg_store    *dlg_store;
    arc_vfs          *vfs_borrowed; /* ARC-26: non-owning, voice sourcing */
    arc_cache_entry  *active_dlg_entry;
    const arc_dlg    *virgil_dlg;
    uint8_t          *virgil_dlg_raw;
    arc_dlg          *virgil_dlg_parsed;
    uint32_t          dlg_gflags[128];
    uint32_t          dlg_lflags[64][4];
    int32_t           dlg_lflag_ids[64];
    int               dlg_lflag_count;
#define ARC_GAME_DLG_LFLAG_EXT_MAX 512
    int32_t          *dlg_lflag_ext_ids;
    uint32_t        (*dlg_lflag_ext_flags)[4];
    int32_t         (*dlg_lflag_ext_vars)[16];
    int               dlg_lflag_ext_count;
    int               dlg_lflag_ext_cap;
    int32_t           active_dlg_script_id;
    int               dlg_reaction;
    arc_dlg_dsl_stats dlg_dsl; /* ARC-04 aggregate fail-closed telemetry */
    int               virgil_met;
    int               virgil_joined;
    int               pc_alignment;
    uint32_t          world_map_discovered_mask;
    int32_t           xp_level_table[102];
    arc_prog_rules    prog_rules;
    int32_t           dlg_gvars[256];
    int32_t           dlg_lvars[64][16];
    uint64_t          reputations_mask;
    uint64_t          blessings_mask;
    uint64_t          curses_mask;
    uint32_t          virgil_mob_aid;
#define ARC_GAME_MAX_MOBS 4096
#define ARC_GAME_MAX_GROUND_DROPS 32

    uint8_t           mob_looted[ARC_GAME_MAX_MOBS];
    int8_t            mob_hp[ARC_GAME_MAX_MOBS];
    /* ARC-03 (audit #3): every engaged mob is a registered arc_combat actor
     * (0 = not engaged yet); cb_sim_ms drives the deterministic RT cadence. */
    uint32_t          cb_mob_actor[ARC_GAME_MAX_MOBS];
    uint16_t          cb_mob_gen[ARC_GAME_MAX_MOBS];  /* ARC-06: id generations */
    /* ARC-06 gate: slot is mid-destroy (reentrancy lock) — END/EXIT scripts
     * fired by the destroy may run CreateObject, which must NOT recycle a
     * slot whose hide/hp/registry writes are still in flight            */
    uint8_t           vm_destroying[ARC_GAME_MAX_MOBS];
    int               cb_scripts_ending;  /* ARC-07 gate r6: END-sweep reentrancy */
    uint64_t          cb_sim_ms;
    /* ARC-07: pinned .scr cache entries behind the combat-duration actor
     * script bindings (released by game_combat_scripts_end). */
    arc_cache_entry  *cb_scr_hold[ARC_GAME_MAX_MOBS];
    uint32_t          mob_orig_aid[ARC_GAME_MAX_MOBS];
    int32_t           mob_orig_tx[ARC_GAME_MAX_MOBS];
    int32_t           mob_orig_ty[ARC_GAME_MAX_MOBS];
    /* ARC-32 (audit #8 rest): unique AI INSTANCE id per live mob slot.
     * mob_orig_aid above is the GRAPHIC reference (.mob art id: travel
     * store key, loot source, corpse identity) — never an AI key: two NPCs
     * sharing one art used to share one AI pool entry (syncs overwrote each
     * other's position/hp/engagement, apply/unregister hit the shared
     * entry). Ids are slot-derived via arc_campaign_mob_ai_id(): unique,
     * nonzero, high-bit clear (the reserved ARC-24 PC/follower ids stay
     * collision-free); 0 = no AI (fail-closed skip).                  */
    uint32_t          mob_ai_id[ARC_GAME_MAX_MOBS];
    /* ARC-11: 1 = transient script/dynamic spawn in this slot (no stable
     * map identity) — excluded from the travel persistence store: slot
     * recycling must never write a spawn's HP/loot under the previous
     * occupant's identity. */
    uint8_t           mob_dyn[ARC_GAME_MAX_MOBS];
    /* ARC-11: sector containers stay looted across travels — keyed by FULL
     * sector tile (no 8-bit coordinate hash: sectors 256 tiles apart are
     * distinct containers, in every destination). Bounded FIFO: the oldest
     * remembered container is forgotten first. */
#define ARC_GAME_SEC_LOOT_MAX 512
    int32_t           sec_looted_tx[ARC_GAME_SEC_LOOT_MAX];
    int32_t           sec_looted_ty[ARC_GAME_SEC_LOOT_MAX];
    int32_t           sec_looted_count;
    /* ARC-11 save-compat: the 256-byte hash mirror of a LOADED save — kept
     * as a read-only fallback so legacy saves (no coordinate manifest)
     * preserve their looted containers exactly as before; all NEW looting
     * writes full coordinates only. */
    uint8_t           sec_looted_legacy[256];
    char              inv_bufs[12][64];
    char              loot_bufs[6][64];
    char              loot_title_buf[64];
    char              status_buf[256];
    char              hover_buf[96];
    arc_mes          *quest_mes;
    arc_mes          *item_mes;
    arc_mes          *gamedesc_mes;
    arc_mes          *npc_mes;
    arc_mes          *rumor_mes;
    arc_mes          *gd_cls_m2f_mes;
    arc_mes          *gd_rce_m2m_mes;
    arc_mes          *gd_rce_m2f_mes;
    arc_mes          *gd_pc2m_mes;
    arc_mes          *gd_pc2f_mes;
    arc_mes          *gd_dumb_pc2m_mes;
    arc_mes          *gd_npc_m2m_mes;
    arc_mes          *gd_npc_m2f_mes;
    arc_mes          *reaction_mes;
    int32_t           dlg_met_ids[64];
    int               dlg_met_count;
    int               active_dlg_npc_level;
    int               active_dlg_npc_hp_pct;
    int               active_dlg_npc_ft_pct;
    int               active_dlg_npc_tx;
    int               active_dlg_npc_ty;
    int               active_dlg_class_off;
    int               active_dlg_mob_idx;
    char              dlg_react_label_buf[32];
    uint32_t         *townmap_px;
    char              townmap_dir[64];
    int               townmap_cols;
    int               townmap_rows;
    int               townmap_ctx;
    int               townmap_cty;
    int               townmap_pan_u;
    int               townmap_pan_v;
    int               townmap_zoom_out;
    int               townmap_dirty;
    int               townmap_cached_u0;
    int               townmap_cached_v0;
    int               townmap_cached_scale;
    int               last_hover_cx;
    int               last_hover_cy;
    char              townmap_poi_bufs[8][48];
    arc_mes          *xp_critter_mes;
    arc_mes          *xp_quest_mes;
    int32_t           rumor_ids[6];
    char              rumor_bufs[6][512];
    int               rumor_count;
    char              kill_bufs[6][64];
    int               kill_count;

    /* Walk cadence & sprite animation state */
    uint32_t          step_tick_accum;
    uint32_t          p1_idle_ticks;
    uint32_t          p2_idle_ticks;
    uint32_t          p1_anim_ms, p2_anim_ms;
    uint32_t          p1_step_ms, p1_step_dur_ms, p2_step_ms, p2_step_dur_ms;
    int8_t            p1_buf_dx, p1_buf_dy;
    uint32_t          p1_buf_ttl_ms;
    int8_t            p2_buf_dx, p2_buf_dy;
    uint32_t          p2_buf_ttl_ms;
    uint32_t          p1_fidget_cd_ms, p2_fidget_cd_ms;
    uint32_t          p1_ai_accum_ms;
    uint8_t           p1_gait, p2_gait;
    uint8_t           p1_always_run, p1_click_run, p1_lctrl_held;
    uint8_t           p1_combat_stance, p2_combat_stance;
    uint8_t           p1_oneshot_anim, p2_oneshot_anim, p1_oneshot_hold, p2_oneshot_hold;
    uint8_t           p1_atk_alt, p2_atk_alt;
    uint32_t          last_world_click_ms;
    int32_t           last_world_click_tx, last_world_click_ty;
    game_mob_anim_state mob_anim[ARC_GAME_MAX_MOBS];
    game_vfx_entry    vfx[ARC_GAME_MAX_VFX];
    game_proj_entry   projs[ARC_GAME_MAX_PROJS];
    uint64_t          hud_art_hash;
    int               hud_art_synced;
    uint32_t          p2_manual_ticks;
    int               last_p1_tx, last_p1_ty;
    /* ARC-13 (audit #12): sector/tile script dispatch state */
    int32_t           sec_scr_sx, sec_scr_sy;   /* bound sector, INT32_MIN = none */
    int32_t           sec_scr_last_tx, sec_scr_last_ty;
    uint32_t          sec_scr_actor;            /* bound sector actor id, 0 = none */
    int               sec_scr_busy;                 /* ARC-13 reentrancy guard (teleport inside scripts) */
    arc_cache_entry  *sec_scr_hold[65];         /* pinned .scr cache: 1 sector + 64 tile scripts (campaign table cap) */
    int               last_p2_tx, last_p2_ty;
    uint8_t           last_p2_valid;
    int               step_d1x, step_d1y;
    int               step_d2x, step_d2y;
    int               mouse_x, mouse_y;
    int               has_pending_interact;
    int               pending_interact_tx;
    int               pending_interact_ty;
    uint8_t           pending_interact_is_attack;
    int               load_from_ingame;
    int               save_menu_mode;
    char              active_dlg_npc_name[64];
    char              active_dlg_unknown_name[64];
    int               active_dlg_known_at_open;
    int32_t           active_dlg_inven_source;
    int32_t           active_dlg_price_mult;
    int               active_dlg_can_barter;
    int32_t           active_dlg_shop_inven;
    char              barter_bufs[ARC_UI_BARTER_ITEMS][64];
    /* ARC-01 (audit #7): item OWNERSHIP lives here — u32 instance ids in an
     * arc_inv_world (one holder per surface: PC pack / open loot / vendor
     * pool). The name buffers above are derived display views only. */
    arc_inv_world   *invw;
    int32_t          inv_pc_h, inv_loot_h, inv_bar_h;
    /* ARC-01 review P1: script object id that owns the open
     * holder (0 = unmapped, so transfers from it fail closed). */
    int32_t          inv_loot_src_id, inv_bar_src_id;
    uint32_t         inv_uids[12];
    int32_t          active_map_id;
    game_ground_drop ground_drops[ARC_GAME_MAX_GROUND_DROPS];
    arc_scene_obj ground_drop_objs[ARC_GAME_MAX_GROUND_DROPS + ARC_GAME_MAX_VFX];
    uint32_t         loot_uids[6];
    uint32_t         bar_uids[ARC_UI_BARTER_ITEMS];
    uint32_t         inv_loot_src_aid;   /* open container's map object id (0 = none) */
    /* ARC-20 (audit #3/#7): identity of the equipped main-hand weapon
     * INSTANCE (0 = none). Combat reads the real .pro weapon stats through
     * this uid — the eq_* name buffers are derived display views only. */
    uint32_t         eq_weapon_uid;
    uint32_t         eq_weapon_hp_uid;
    int32_t          eq_weapon_hp;
    int32_t          eq_weapon_max_hp;
    uint8_t          p1_called_shot;
    uint8_t          p1_prowling;
    uint8_t          overload_step_accum;
    uint8_t          mob_unlocked[ARC_GAME_MAX_MOBS];
    uint8_t          mob_pickpocketed[ARC_GAME_MAX_MOBS];
    uint8_t          mob_trap_spotted[ARC_GAME_MAX_MOBS];
    uint8_t          mob_trap_disarmed[ARC_GAME_MAX_MOBS];
    uint32_t         world_clock_accum_ms;
    uint32_t         fatigue_regen_accum_ms;
    uint32_t         hp_regen_accum_ms;
    uint32_t         p2_hp_regen_accum_ms;
    uint32_t         virgil_heal_cd_ms;
    uint8_t          p2_always_run;
    uint8_t          p2_human_active;
    uint8_t          pc_poison_ticks;
    uint32_t         pc_poison_accum_ms;
    uint8_t          pc_unconscious;
    uint8_t          pc_bonus_hp_cp;
    uint8_t          pc_bonus_ft_cp;
    game_float_text  floats[ARC_GAME_MAX_FLOATS];
    uint32_t         eq_armor_uid;
    uint32_t         eq_boots_uid;
    uint32_t         eq_ring_uid;
    uint32_t         eq_ring2_uid;
    uint32_t         eq_helmet_uid;
    uint32_t         eq_gauntlet_uid;
    uint32_t         eq_shield_uid;
    uint32_t         eq_neck_uid;
    int32_t          *inv_pro_ids;    /* heap proto cache (grows with the   */
    int32_t          *inv_pro_handles;/* seen id space; freed in world_free)*/
    int               inv_pro_n, inv_pro_cap;
    int               mt_schem_seeded; /* ARC-10: fresh-session manual bootstrap done */
    /* ARC-21 (audit #4) / ARC-30: REAL Rules-table data. Census §10.1:
     * rules\magictech.mes carries the 25 magick/tech scale thresholds
     * (keys 10..34) — NOT per-spell cast rows (that grammar is
     * spelllist.mes, MT-SPELLTBL unverified), so the 5 quick-cast spell
     * slots keep their documented synthetic fallback until MT-SPELLTBL
     * resolves; rules\schematic.mes carries 7-entry record groups
     * [K..K+6] under keys 2000..6076. A 0 ok-flag keeps the synthetic
     * clean-room fallback for that slot (fail-closed, §2). */
    arc_mt_spell     rules_spells[5];
    arc_mt_schematic rules_schematics[8];
    unsigned char    rules_spell_ok[5];
    unsigned char    rules_schematic_ok[8];
    int32_t          rules_mt_thresholds[ARC_MT_THRESHOLD_COUNT];
    unsigned char    rules_mt_thresholds_ok;
    int32_t          marked_map_locs[32];
    int              marked_map_loc_count;
    uint64_t         skill_prng;      /* ARC-21: deterministic skill rolls */
    arc_invensource_table invensources;
    arc_proto_registry   *protos_ref;
    /* ARC-06 (audit #1 t2): real script-object management — spawns through
     * SAT 52 land in vm_objs AND the live scene (rms_ref), so later VM
     * actions reference real world objects. st_ref (NULL in headless
     * screenshot sessions) syncs PC teleports into the window controller. */
    struct real_map_window_state *st_ref;
    arc_real_map_vfs_scene *rms_ref;
    arc_objact_table vm_objs;
    uint64_t vm_sounds_played;
    arc_ui_hud_model     *hm_ref;
    const arc_ui_hud     *hud_ref;
    char              save_dir[512];
    arc_savestate_gsi slot_cards[5];
    int               slot_occupied[5];
    char              pc_name_buf[64];
    char              pc_race_bg_buf[96];
    char              location_buf[64];
    char              eq_weapon_buf[64];
    char              eq_armor_buf[64];
    char              eq_boots_buf[64];
    char              eq_ring_buf[64];
    char              eq_helmet_buf[64];
    char              eq_gauntlet_buf[64];
    char              eq_shield_buf[64];
    char              eq_ring2_buf[64];
    char              eq_neck_buf[64];
    struct {
        char              path[128];
        int               pal_slot;
        arc_ui_art_slice  slice;
        uint32_t         *owned_px;
    } item_art_cache[128];
    int               item_art_cache_count;
    uint8_t           ambient_lut[24][3];
    int               ambient_lut_ready;
    uint8_t           live_smooth_time;
#if ARCPORT_HAVE_SDL
    arc_main_fx_state fx;
#endif
    arc_fow           fow;
    arc_weather       weather;
    uint8_t           p1_indoor;
    /* ARC-15 (audit #13): SFX/sound-scheme events routed onto the shared
     * mixer — OUTSIDE the SDL gate: the event fire sites (VM play-sound,
     * quest XP, doors, combat, compose bookkeeping) are unconditional, and
     * the bus mixes offline (pull-driven) without any audio device. The
     * mixer itself is SDL-independent (arccore); the SDL side only attaches
     * the audio device and the music voice to it. */
    arc_mixer         mixer;
    arc_sfx_bus       sfx;

#if ARCPORT_HAVE_SDL
    arc_bik_player   *splash_bik_player;
    const char       *splash_bik_path;
    game_music_slot   music_slots[2];
    int               music_cur_idx;
    int               music_fade_idx;
    arc_audio        *audio_dev;
    int               music_open;
    int               music_track; /* 0=none, 1=menu, 2=wilderness */
    arc_music_loader *music_loader;
    arc_vfs          *music_loader_vfs;
    int               music_pending_valid;
    int               music_pending_track;
#endif
} arc_game_session;

#define load_vfs_art_slice_alloc_pal arc_main_load_vfs_art_slice_alloc_pal
#define load_vfs_art_slice_alloc     arc_main_load_vfs_art_slice_alloc
#define load_vfs_bmp_slice           arc_main_load_vfs_bmp_slice
#define load_vfs_mes_file            arc_main_load_vfs_mes_file
#define copy_mes_str                 arc_main_copy_mes_str
#define copy_raw_multiline_mes       arc_main_copy_raw_multiline_mes

static void copy_obj_name_str(const arc_game_session *gs, int32_t key,
                              char *dst, size_t cap, const char *fallback)
{
    if (!dst || cap == 0) return;
    if (gs && key > 0) {
        if (gs->gamedesc_mes && arc_mes_lookup(gs->gamedesc_mes, key) != NULL) {
            copy_mes_str(gs->gamedesc_mes, key, dst, cap, fallback);
            return;
        }
        if (gs->item_mes && arc_mes_lookup(gs->item_mes, key) != NULL) {
            copy_mes_str(gs->item_mes, key, dst, cap, fallback);
            return;
        }
    }
    if (fallback) {
        snprintf(dst, cap, "%s", fallback);
    } else {
        dst[0] = '\0';
    }
}

static void game_init_ambient_lut(arc_game_session *gs, arc_vfs *v)
{
    arc_main_load_ambient_lut(v, gs->ambient_lut);
    gs->ambient_lut_ready = 1;
}

static void game_sync_scene_roofs_and_lighting(arc_game_session *gs,
                                               arc_real_map_vfs_scene *rms_vfs,
                                               const arc_ui_hud_model *hm)
{
    if (!gs || !rms_vfs) return;
    arc_scene *sc = &rms_vfs->rms.scene;
    int tx = sc->coop.p1x, ty = sc->coop.p1y;
    gs->p1_indoor = sc->prov.roof && sc->prov.roof(sc->prov.ctx, tx, ty) != UINT32_MAX;
    if (rms_vfs->loader && gs->screen == ARC_GAME_INGAME) {
        int radius = 12 + (hm ? hm->pc_stats[6] / 2 : 0);
        radius = radius < 10 ? 10 : (radius > 20 ? 20 : radius);
        arc_fow_update(&gs->fow, tx, ty, sc->coop.p2x, sc->coop.p2y,
                       hm && (hm->coop_active || gs->virgil_joined) && hm->p2_hp > 0,
                       radius, sc->prov.walkable, sc->prov.ctx);
        arc_scene_set_fow(sc, &gs->fow, 1);
    }
    arc_scene_set_roofs(&rms_vfs->rms.scene, 1);
    int dlg_focus = (hm && hm->story_mode == ARC_HUD_STORY_DIALOGUE &&
                     !hm->barter_open &&
                     gs->active_dlg_npc_tx > 0 && gs->active_dlg_npc_ty > 0);
    arc_scene_set_roof_focus(&rms_vfs->rms.scene,
                             dlg_focus,
                             dlg_focus ? gs->active_dlg_npc_tx : 0,
                             dlg_focus ? gs->active_dlg_npc_ty : 0);

    int h = hm ? ((hm->hour % 24 + 24) % 24) : 8;
    uint8_t r = gs->ambient_lut_ready ? gs->ambient_lut[h][0] : 255u;
    uint8_t g = gs->ambient_lut_ready ? gs->ambient_lut[h][1] : 255u;
    uint8_t b = gs->ambient_lut_ready ? gs->ambient_lut[h][2] : 255u;
    if (hm && gs->ambient_lut_ready && gs->live_smooth_time)
        arc_main_interp_ambient_rgb((const uint8_t (*)[3])gs->ambient_lut, h, hm->minute, &r, &g, &b);
    arc_weather_ambient_tint(&gs->weather, gs->p1_indoor, &r, &g, &b);

    if (rms_vfs->loader) {
        int32_t lscheme = arc_map_sector_light_scheme(rms_vfs->loader,
                                                      rms_vfs->rms.scene.coop.p1x,
                                                      rms_vfs->rms.scene.coop.p1y);
        if (lscheme > 0) {
            if (r > 150u) r = 150u;
            if (g > 150u) g = 150u;
            if (b > 165u) b = 165u;
        }
    }
    arc_scene_set_lighting(&rms_vfs->rms.scene, 1, r, g, b);
}

#if ARCPORT_HAVE_SDL
static void copy_mob_name_str(const arc_game_session *gs, const arc_map_mob_meta *m,
                              char *dst, size_t cap, const char *fallback)
{
    if (!dst || cap == 0) return;
    if (gs && m && m->dialog_script_id >= 1781 && m->dialog_script_id <= 1792) {
        int idx = m->dialog_script_id - 1781;
        if (gs->pregen_names[idx][0] != '\0') {
            snprintf(dst, cap, "%s", gs->pregen_names[idx]);
            return;
        }
    }
    copy_obj_name_str(gs, m ? m->name_id : 0, dst, cap, fallback);
}
#endif

static int is_mob_initial_corpse(const arc_map_mob_meta *m)
{
    if (!m) return 0;
    uint32_t anim = (m->art_id >> 6) & 0x1Fu;
    if ((m->object_flags & (ARC_OBJ_FLAG_EXTINCT | ARC_OBJ_FLAG_FLAT)) != 0u) return 1;
    if (m->dialog_script_id == 1382) return 1;
    if (m->dialog_script_id >= 1781 && m->dialog_script_id <= 1792) return 1;
    if (m->object_type == ARC_OBJ_TYPE_NPC && (anim == 7u || anim >= 12u)) return 1;
    return 0;
}

static void set_mob_corpse_art(arc_real_map_vfs_scene *rms_vfs, size_t mi)
{
    if (!rms_vfs || mi >= rms_vfs->mob_count) return;
    rms_vfs->mob_objs[mi].object_flags |= ARC_OBJ_FLAG_FLAT;
    rms_vfs->mob_meta[mi].object_flags |= ARC_OBJ_FLAG_FLAT;

    uint32_t aid = rms_vfs->mob_objs[mi].art_id;
    /* Critter / NPC / Monster (type 2) and Unique NPC (type 13) ArtIDs */
    uint32_t atype = aid >> 28;
    if (atype != 2u && atype != 12u && atype != 13u) return;

    uint32_t rot  = (aid >> 11) & 0x7u;
    uint32_t anim = (aid >> 6)  & 0x1Fu;
    /* Convert standing idle ('a' = 0) or non-death anim to universal death anim ('h' = 7) */
    if (anim != 7u) {
        uint32_t death_base = (aid & ~0x0007FFC0u) | (rot << 11) | (7u << 6);
        uint32_t last_frame = 10u; /* default human/wolf corpse frame */
        char path[256];
        uint32_t f_ign = 0, r_ign = 0;
        if (rms_vfs->rms.prov.resolve_art &&
            rms_vfs->rms.prov.resolve_art(rms_vfs->rms.prov.ctx,
                                          ARC_SCENE_ART_OBJECT,
                                          death_base,
                                          path, sizeof path,
                                          &f_ign, &r_ign) == 0 &&
            rms_vfs->artres) {
            const arc_art *art = arc_artres_touch(rms_vfs->artres, path);
            if (art) {
                uint32_t fc = (art->hdr.frame_count > 0u) ? art->hdr.frame_count : art->hdr.frames;
                if (fc > 0u) {
                    last_frame = fc - 1u;
                    if (last_frame > 31u) last_frame = 31u;
                }
            }
        }
        uint32_t corpse_aid = (aid & ~0x0007FFC0u) |
                              ((last_frame & 0x1Fu) << 14) |
                              ((rot & 0x7u) << 11) |
                              (7u << 6);
        rms_vfs->mob_objs[mi].art_id = corpse_aid;
        rms_vfs->mob_meta[mi].art_id = corpse_aid;
    }
}

static void sync_crash_passenger_corpses(arc_game_session *gs, arc_real_map_vfs_scene *rms_vfs)
{
    if (!gs || !rms_vfs) return;
    for (size_t mi = 0; mi < rms_vfs->mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
        const arc_map_mob_meta *m = &rms_vfs->mob_meta[mi];
        if (m->dialog_script_id >= 1781 && m->dialog_script_id <= 1792) {
            int p_idx = m->dialog_script_id - 1781;
            if (!gs->custom_mode && p_idx == gs->char_idx) {
                /* Hide the corpse of the pre-generated passenger the player is playing as */
                rms_vfs->mob_objs[mi].tx = -9999;
                rms_vfs->mob_objs[mi].ty = -9999;
                rms_vfs->mob_meta[mi].tx = -9999;
                rms_vfs->mob_meta[mi].ty = -9999;
            } else if (gs->mob_orig_tx[mi] > 0) {
                rms_vfs->mob_objs[mi].tx = gs->mob_orig_tx[mi];
                rms_vfs->mob_objs[mi].ty = gs->mob_orig_ty[mi];
                rms_vfs->mob_meta[mi].tx = gs->mob_orig_tx[mi];
                rms_vfs->mob_meta[mi].ty = gs->mob_orig_ty[mi];
            }
        }
    }
}

static void game_sync_hud_quests(arc_game_session *gs, arc_ui_hud_model *hm)
{
    if (!gs || !hm) return;
    for (int i = 0; i < 6; i++) {
        hm->quest_titles[i] = NULL;
    }
    static char s_quest_bufs[6][96];
    int q_out = 0;
    for (uint32_t i = 0; i < gs->camp.quests.global_count && q_out < 6; i++) {
        int32_t qid = gs->camp.quests.global_quests[i].id;
        int32_t qst = gs->camp.quests.global_quests[i].state;
        if (qst <= 0) continue;
        char desc[76];
        copy_mes_str(gs->quest_mes, qid, desc, sizeof desc, "Investigate the IFS Zephyr crash.");
        const char *st_label = (qst >= 4) ? "[Completed]" : "[Active]";
        snprintf(s_quest_bufs[q_out], sizeof s_quest_bufs[q_out], "%s %s", st_label, desc);
        hm->quest_titles[q_out] = s_quest_bufs[q_out];
        q_out++;
    }
    if (q_out == 0) {
        snprintf(s_quest_bufs[0], sizeof s_quest_bufs[0],
                 "[Active] Speak with Virgil at the crash site.");
        hm->quest_titles[0] = s_quest_bufs[0];
    }
}

static void game_clear_dlg_lflag_ext(arc_game_session *gs)
{
    if (!gs) return;
    free(gs->dlg_lflag_ext_ids);
    free(gs->dlg_lflag_ext_flags);
    free(gs->dlg_lflag_ext_vars);
    gs->dlg_lflag_ext_ids = NULL;
    gs->dlg_lflag_ext_flags = NULL;
    gs->dlg_lflag_ext_vars = NULL;
    gs->dlg_lflag_ext_count = 0;
    gs->dlg_lflag_ext_cap = 0;
}

static uint32_t *npc_lflags_ptr(arc_game_session *gs, int slot)
{
    if (!gs || slot < 0) return NULL;
    if (slot < 64) return gs->dlg_lflags[slot];
    int ext = slot - 64;
    if (ext >= gs->dlg_lflag_ext_count || !gs->dlg_lflag_ext_flags) return NULL;
    return gs->dlg_lflag_ext_flags[ext];
}

static int32_t *npc_lvars_ptr(arc_game_session *gs, int slot)
{
    if (!gs || slot < 0) return NULL;
    if (slot < 64) return gs->dlg_lvars[slot];
    int ext = slot - 64;
    if (ext >= gs->dlg_lflag_ext_count || !gs->dlg_lflag_ext_vars) return NULL;
    return gs->dlg_lflag_ext_vars[ext];
}

static int find_npc_lslot(const arc_game_session *gs, int32_t sid)
{
    if (sid <= 0) sid = 1324;
    for (int i = 0; i < gs->dlg_lflag_count && i < 64; i++) {
        if (gs->dlg_lflag_ids[i] == sid) return i;
    }
    if (gs->dlg_lflag_ext_ids) {
        for (int i = 0; i < gs->dlg_lflag_ext_count; i++) {
            if (gs->dlg_lflag_ext_ids[i] == sid) return 64 + i;
        }
    }
    return -1;
}

static int alloc_npc_lslot(arc_game_session *gs, int32_t sid)
{
    int slot = find_npc_lslot(gs, sid);
    if (slot >= 0) return slot;
    if (gs->dlg_lflag_count < 64) {
        slot = gs->dlg_lflag_count++;
        gs->dlg_lflag_ids[slot] = sid > 0 ? sid : 1324;
        memset(gs->dlg_lflags[slot], 0, sizeof gs->dlg_lflags[slot]);
        memset(gs->dlg_lvars[slot], 0, sizeof gs->dlg_lvars[slot]);
        return slot;
    }
    if (gs->dlg_lflag_ext_count >= ARC_GAME_DLG_LFLAG_EXT_MAX) return -1;
    if (gs->dlg_lflag_ext_count >= gs->dlg_lflag_ext_cap ||
        !gs->dlg_lflag_ext_ids || !gs->dlg_lflag_ext_flags || !gs->dlg_lflag_ext_vars) {
        int new_cap = (gs->dlg_lflag_ext_cap > 0) ? gs->dlg_lflag_ext_cap * 2 : 32;
        if (new_cap > ARC_GAME_DLG_LFLAG_EXT_MAX) new_cap = ARC_GAME_DLG_LFLAG_EXT_MAX;
        int32_t *new_ids = calloc((size_t)new_cap, sizeof *new_ids);
        uint32_t (*new_flags)[4] = calloc((size_t)new_cap, sizeof *new_flags);
        int32_t (*new_vars)[16] = calloc((size_t)new_cap, sizeof *new_vars);
        if (!new_ids || !new_flags || !new_vars) {
            free(new_ids);
            free(new_flags);
            free(new_vars);
            return -1;
        }
        if (gs->dlg_lflag_ext_count > 0) {
            size_t count = (size_t)gs->dlg_lflag_ext_count;
            memcpy(new_ids, gs->dlg_lflag_ext_ids, count * sizeof *new_ids);
            memcpy(new_flags, gs->dlg_lflag_ext_flags, count * sizeof *new_flags);
            memcpy(new_vars, gs->dlg_lflag_ext_vars, count * sizeof *new_vars);
        }
        free(gs->dlg_lflag_ext_ids);
        free(gs->dlg_lflag_ext_flags);
        free(gs->dlg_lflag_ext_vars);
        gs->dlg_lflag_ext_ids = new_ids;
        gs->dlg_lflag_ext_flags = new_flags;
        gs->dlg_lflag_ext_vars = new_vars;
        gs->dlg_lflag_ext_cap = new_cap;
    }
    int ext = gs->dlg_lflag_ext_count++;
    gs->dlg_lflag_ext_ids[ext] = (sid > 0) ? sid : 1324;
    memset(gs->dlg_lflag_ext_flags[ext], 0, sizeof gs->dlg_lflag_ext_flags[ext]);
    memset(gs->dlg_lflag_ext_vars[ext], 0, sizeof gs->dlg_lflag_ext_vars[ext]);
    return 64 + ext;
}

/* --- ARC-04: dialogue DSL environment against REAL session state ---------- */

static int32_t game_dsl_npc_reaction(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    return gs->dlg_reaction;
}

/* Real PC race from the actually selected character (pregen or custom
 * builder index) — never a hardcoded "Human" (ARC-04, audit #2). */
static int32_t game_dsl_pc_race(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_RACE_UNKNOWN;
    int idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
    if (idx < 0 || idx >= (int)(sizeof k_pregen_specs / sizeof k_pregen_specs[0])) {
        return ARC_DLG_DSL_RACE_UNKNOWN;
    }
    return arc_dlg_dsl_race_code(k_pregen_specs[idx].race_gender);
}

static int game_dsl_gflag_get(void *user, int32_t idx)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || idx < 0 || idx >= 4096) return ARC_DLG_DSL_UNKNOWN;
    int bit = (int)((gs->dlg_gflags[idx / 32] >> (idx % 32)) & 1u);
    if (!bit && idx < ARC_VMSTATE_GLOBAL_FLAGS) {
        bit = (int)((gs->camp.vmstate.global_flags[idx / 32] >> (idx % 32)) & 1u);
    }
    return bit;
}

static void game_dsl_gflag_set(void *user, int32_t idx, int val)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || idx < 0 || idx >= 4096) return;
    if (val) gs->dlg_gflags[idx / 32] |= (1u << (idx % 32));
    else     gs->dlg_gflags[idx / 32] &= ~(1u << (idx % 32));
    if (idx < ARC_VMSTATE_GLOBAL_FLAGS) {
        if (val) gs->camp.vmstate.global_flags[idx / 32] |= (1u << (idx % 32));
        else     gs->camp.vmstate.global_flags[idx / 32] &= ~(1u << (idx % 32));
    }
}

static int game_dsl_lflag_get(void *user, int32_t idx)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || idx < 0 || idx >= 128) return ARC_DLG_DSL_UNKNOWN;
    int slot = find_npc_lslot(gs, gs->active_dlg_script_id);
    uint32_t *lflags = npc_lflags_ptr(gs, slot);
    if (!lflags) return 0;
    return (int)((lflags[idx / 32] >> (idx % 32)) & 1u);
}

static void game_dsl_lflag_set(void *user, int32_t idx, int val)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || idx < 0 || idx >= 128) return;
    int slot = alloc_npc_lslot(gs, gs->active_dlg_script_id);
    uint32_t *lflags = npc_lflags_ptr(gs, slot);
    if (!lflags) return;
    if (val) lflags[idx / 32] |= (1u << (idx % 32));
    else     lflags[idx / 32] &= ~(1u << (idx % 32));
}

static int32_t game_dsl_quest_state(void *user, int32_t qid)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    return arc_quest_global_state(&gs->camp.quests, qid);
}

static void game_dsl_quest_set(void *user, int32_t a, int32_t b)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    (void)arc_quest_exec_action(&gs->camp.quests,
                                ARC_QUEST_SAT_SET_QUEST_GLOBAL_STATE,
                                a, b, ARC_QUEST_ORIGIN_P1);
}

#define GAME_INV_CAP 12
static uint32_t game_item_spawn(arc_game_session *gs, int surface, int32_t pro_id);
static void game_inv_view_add(arc_game_session *gs, arc_ui_hud_model *hm,
                              const char *name, uint32_t uid);
static void game_inv_view_remove_uid(arc_game_session *gs,
                                     arc_ui_hud_model *hm, uint32_t uid);
static int game_vm_act_give_quest_xp(void *u, int32_t xp);

static int32_t mes_lookup_int(const arc_mes *mes, int32_t key, int32_t fallback)
{
    if (!mes) return fallback;
    const arc_mes_entry *xe = arc_mes_lookup(mes, key);
    if (!xe || !xe->text || xe->text_len == 0) return fallback;
    int32_t val = 0;
    int seen = 0;
    for (size_t k = 0; k < xe->text_len; k++) {
        unsigned char ch = (unsigned char)xe->text[k];
        if (ch >= '0' && ch <= '9') {
            val = val * 10 + (int32_t)(ch - '0');
            seen = 1;
        } else if (seen) {
            break;
        }
    }
    return seen ? val : fallback;
}

static void game_dsl_rumor_set(void *user, int32_t rid)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    (void)arc_quest_exec_action(&gs->camp.quests,
                                ARC_QUEST_SAT_SET_RUMOR,
                                rid, 0, ARC_QUEST_ORIGIN_P1);
    for (int i = 0; i < gs->rumor_count && i < 6; i++) {
        if (gs->rumor_ids[i] == rid) return;
    }
    if (gs->rumor_count < 6) {
        int idx = gs->rumor_count++;
        gs->rumor_ids[idx] = rid;
        int32_t m2m_key = rid * 20;
        if (gs->rumor_mes && arc_mes_lookup(gs->rumor_mes, m2m_key) != NULL) {
            copy_mes_str(gs->rumor_mes, m2m_key, gs->rumor_bufs[idx],
                         sizeof gs->rumor_bufs[idx], "");
        } else if (gs->rumor_mes && arc_mes_lookup(gs->rumor_mes, rid) != NULL) {
            copy_mes_str(gs->rumor_mes, rid, gs->rumor_bufs[idx],
                         sizeof gs->rumor_bufs[idx], "");
        } else {
            snprintf(gs->rumor_bufs[idx], sizeof gs->rumor_bufs[idx],
                     "- Rumor #%d recorded.", (int)rid);
        }
        if (gs->hm_ref) {
            gs->hm_ref->rumor_titles[idx] = gs->rumor_bufs[idx];
            gs->hm_ref->rumor_count = gs->rumor_count;
        }
    }
}

static void game_dsl_reaction_adj(void *user, int32_t delta)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    gs->dlg_reaction += delta;
    if (gs->dlg_reaction < 0) gs->dlg_reaction = 0;
    if (gs->dlg_reaction > 100) gs->dlg_reaction = 100;
    if (gs->active_dlg_script_id == 1324 && gs->hm_ref) {
        gs->hm_ref->virgil_reaction = gs->dlg_reaction;
    }
}

static int game_dsl_has_item(void *user, int32_t proto_id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || proto_id <= 0) return ARC_DLG_DSL_UNKNOWN;
    if (!gs->invw || !gs->inv_pc_h) return 0;
    size_t n = arc_inv_collection_count(gs->invw, gs->inv_pc_h);
    for (size_t i = 0; i < n; i++) {
        int32_t h = arc_inv_collection_at(gs->invw, gs->inv_pc_h, i);
        if (h && arc_inv_pro_id(gs->invw, h) == proto_id) return 1;
    }
    return 0;
}

static int game_npc_has_met(const arc_game_session *gs, int32_t script_id)
{
    if (!gs) return 0;
    if (script_id == 1324) return gs->virgil_met ? 1 : 0;
    if (script_id <= 0) return 0;
    for (int i = 0; i < gs->dlg_met_count && i < 64; i++) {
        if (gs->dlg_met_ids[i] == script_id) return 1;
    }
    return 0;
}

#if ARCPORT_HAVE_SDL
static void game_npc_mark_met(arc_game_session *gs, int32_t script_id)
{
    if (!gs || script_id <= 0) return;
    if (script_id == 1324) {
        gs->virgil_met = 1;
        return;
    }
    for (int i = 0; i < gs->dlg_met_count && i < 64; i++) {
        if (gs->dlg_met_ids[i] == script_id) return;
    }
    if (gs->dlg_met_count < 64) {
        gs->dlg_met_ids[gs->dlg_met_count++] = script_id;
    }
}
#endif

static int game_dsl_has_met(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    return game_npc_has_met(gs, gs->active_dlg_script_id);
}

static int32_t game_dsl_pc_stat_check(void *user, int32_t idx)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref || idx < 0) return ARC_DLG_DSL_UNKNOWN;
    if (idx < 8) return gs->hm_ref->pc_stats[idx];
    if (idx < 24) return gs->hm_ref->pc_skill_ranks[idx - 8];
    return 0;
}

static void game_dsl_give_item(void *user, int32_t proto_id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || proto_id <= 0) return;
    if (!gs->hm_ref || gs->hm_ref->inv_count >= GAME_INV_CAP) return;
    uint32_t uid = game_item_spawn(gs, 0 /* GAME_ITEMS_PC */, proto_id);
    if (!uid) return;
    char name[64];
    if (gs->item_mes && arc_mes_lookup(gs->item_mes, proto_id) != NULL) {
        copy_mes_str(gs->item_mes, proto_id, name, sizeof name, "Quest Item");
    } else {
        copy_obj_name_str(gs, proto_id, name, sizeof name, "Quest Item");
    }
    game_inv_view_add(gs, gs->hm_ref, name, uid);
}

static void game_dsl_mark_map(void *user, int32_t area_id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || area_id < 0 || area_id >= 32) return;
    gs->world_map_discovered_mask |= (1u << (uint32_t)area_id);
    if (gs->hm_ref) {
        gs->hm_ref->world_map_discovered_mask = gs->world_map_discovered_mask;
    }
}

static void game_dsl_align_adj(void *user, int32_t delta)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    gs->pc_alignment += delta;
    if (gs->pc_alignment < -100) gs->pc_alignment = -100;
    if (gs->pc_alignment > 100) gs->pc_alignment = 100;
    if (gs->hm_ref) gs->hm_ref->pc_alignment = gs->pc_alignment;
}

static void game_dsl_gold_adj(void *user, int32_t delta)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref) return;
    int32_t g = gs->hm_ref->pc_gold + delta;
    if (g < 0) g = 0;
    gs->hm_ref->pc_gold = g;
}

static int game_dsl_is_waiting(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    if (!gs->virgil_joined) return 0;
    if (gs->rms_ref && gs->rms_ref->rms.scene.coop.p2 == ARC_COOP_SPECTATE) {
        return 1;
    }
    return 0;
}

static int32_t game_dsl_area_id(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    if (gs->camp.wm_graph.cur_area >= 0) {
        return gs->camp.wm_graph.cur_area;
    }
    if (gs->hm_ref && gs->hm_ref->location_name) {
        if (strstr(gs->hm_ref->location_name, "Shrouded") != NULL) return 1;
        if (strstr(gs->hm_ref->location_name, "Tarant") != NULL) return 2;
        if (strstr(gs->hm_ref->location_name, "Black Root") != NULL) return 3;
        if (strstr(gs->hm_ref->location_name, "Dernholm") != NULL) return 4;
        if (strstr(gs->hm_ref->location_name, "Caladon") != NULL) return 5;
    }
    return 0;
}

static void game_dsl_join_party(void *user, int32_t slot)
{
    (void)slot;
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    gs->virgil_joined = 1;
    if (gs->hm_ref) {
        gs->hm_ref->show_follower_hud = 1;
        gs->hm_ref->status_line = "Virgil has joined your party.";
    }
    if (gs->rms_ref && gs->rms_ref->rms.scene.coop.p2 == ARC_COOP_SPECTATE) {
        int vtx = gs->rms_ref->rms.center_tx - 1;
        int vty = gs->rms_ref->rms.center_ty - 1;
        for (size_t mi = 0; mi < gs->rms_ref->mob_count; mi++) {
            if (gs->rms_ref->mob_meta[mi].dialog_script_id == 1324 ||
                (gs->rms_ref->mob_meta[mi].art_id & 0xFFF00000u) == 0xD0200000u) {
                gs->rms_ref->rms.adapter.skip_mob_active = 1;
                gs->rms_ref->rms.adapter.skip_mob_tx     = gs->rms_ref->mob_meta[mi].tx;
                gs->rms_ref->rms.adapter.skip_mob_ty     = gs->rms_ref->mob_meta[mi].ty;
                uint32_t aid = gs->rms_ref->mob_meta[mi].art_id;
                uint32_t atype = aid >> 28;
                if (atype == 2u || atype == 13u) {
                    gs->virgil_mob_aid = aid & 0xFFF8003Fu;
                    gs->rms_ref->rms.p2_base_aid = gs->virgil_mob_aid;
                    gs->rms_ref->rms.scene.p2_pal = (int)((gs->virgil_mob_aid >> 4) & 3u);
                }
                if (gs->rms_ref->mob_meta[mi].tx != gs->rms_ref->rms.center_tx ||
                    gs->rms_ref->mob_meta[mi].ty != gs->rms_ref->rms.center_ty) {
                    vtx = gs->rms_ref->mob_meta[mi].tx;
                    vty = gs->rms_ref->mob_meta[mi].ty;
                }
                break;
            }
        }
        gs->rms_ref->rms.scene.draw_markers = 1;
        arc_coop_world w = arc_scene_coop_world(&gs->rms_ref->rms.scene);
        arc_coop_join(&gs->rms_ref->rms.scene.coop, 0, vtx, vty, &w);
        gs->last_p2_tx = vtx;
        gs->last_p2_ty = vty;
        gs->last_p2_valid = 1u;
    }
}

static int32_t game_dsl_pc_gold(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref) return ARC_DLG_DSL_UNKNOWN;
    return gs->hm_ref->pc_gold;
}

static int32_t game_dsl_pc_level(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref) return ARC_DLG_DSL_UNKNOWN;
    return gs->hm_ref->pc_level > 0 ? gs->hm_ref->pc_level : 1;
}

static int32_t game_dsl_pc_alignment(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    return gs->pc_alignment;
}

static int32_t game_dsl_pc_aptitude(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref) return ARC_DLG_DSL_UNKNOWN;
    return (gs->hm_ref->pc_aptitude != 0) ? gs->hm_ref->pc_aptitude : gs->hm_ref->aptitude;
}

static int game_dsl_rumor_get(void *user, int32_t rid)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    return (arc_quest_rumor_state(&gs->camp.quests, rid) != ARC_RUMOR_UNKNOWN) ? 1 : 0;
}

static int32_t game_dsl_party_size(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    return 1 + (gs->virgil_joined ? 1 : 0);
}

static int game_dsl_has_follower(void *user, int32_t proto_id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    return (gs->virgil_joined && (proto_id == 6408 || proto_id == 1324)) ? 1 : 0;
}

static int game_dsl_has_blessing(void *user, int32_t id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    if (id < 0 || id >= 64) return 0;
    return (int)((gs->blessings_mask >> (uint32_t)id) & 1ULL);
}

static int game_dsl_has_curse(void *user, int32_t id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    if (id < 0 || id >= 64) return 0;
    return (int)((gs->curses_mask >> (uint32_t)id) & 1ULL);
}

static int game_dsl_has_reputation(void *user, int32_t rep_id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    if (rep_id < 0 || rep_id >= 64) return 0;
    return (int)((gs->reputations_mask >> (uint32_t)rep_id) & 1ULL);
}

static int32_t game_dsl_gvar_get(void *user, int32_t idx)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    if (idx < 0 || idx >= 256) return 0;
    return gs->dlg_gvars[idx];
}

static void game_dsl_gvar_set(void *user, int32_t idx, int32_t val)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || idx < 0 || idx >= 256) return;
    gs->dlg_gvars[idx] = val;
}

static int32_t game_dsl_lvar_get(void *user, int32_t idx)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return ARC_DLG_DSL_UNKNOWN;
    if (idx < 0 || idx >= 16) return 0;
    int slot = find_npc_lslot(gs, gs->active_dlg_script_id);
    int32_t *lvars = npc_lvars_ptr(gs, slot);
    return lvars ? lvars[idx] : 0;
}

static void game_dsl_lvar_set(void *user, int32_t idx, int32_t val)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || idx < 0 || idx >= 16) return;
    int slot = alloc_npc_lslot(gs, gs->active_dlg_script_id);
    int32_t *lvars = npc_lvars_ptr(gs, slot);
    if (lvars) lvars[idx] = val;
}

static int32_t game_dsl_pc_skill_get(void *user, int32_t skill_id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref) return ARC_DLG_DSL_UNKNOWN;
    if (skill_id < 0 || skill_id >= 16) return 0;
    return gs->hm_ref->pc_skill_ranks[skill_id] * 4;
}

static void game_dsl_pc_skill_train(void *user, int32_t skill_id, int32_t val)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref || skill_id < 0 || skill_id >= 16) return;
    int target = val > 0 ? val : (gs->hm_ref->pc_skill_ranks[skill_id] + 1);
    if (target > 5) target = 5;
    if (gs->hm_ref->pc_skill_ranks[skill_id] < target) {
        gs->hm_ref->pc_skill_ranks[skill_id] = target;
    }
}

static void game_start_combat_with_mob(arc_game_session *gs, int mi);

static void game_dsl_give_xp(void *user, int32_t xp_idx)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    if (xp_idx == INT32_MIN) xp_idx = 0;
    int32_t key = (xp_idx < 0) ? -xp_idx : xp_idx;
    int32_t fallback = (key > 20) ? key : (key >= 1 ? 800 + (key - 1) * 200 : 150);
    int32_t xp = mes_lookup_int(gs->xp_quest_mes, key, fallback);
    if (xp <= 0) xp = fallback;
    (void)game_vm_act_give_quest_xp(gs, xp);
}

static void game_dsl_start_combat(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    int mi = gs->active_dlg_mob_idx;
    gs->active_dlg_mob_idx = -1;
    (void)arc_campaign_dlg_cancel(&gs->camp, ARC_DLGRUN_P1);
    if (mi >= 0) {
        game_start_combat_with_mob(gs, mi);
        return;
    }
    if (gs->hm_ref) {
        gs->hm_ref->status_line = "Your words provoked combat!";
    }
}

#if ARCPORT_HAVE_SDL
static void game_clear_p2_path(struct real_map_window_state *st);
#endif

static void game_dsl_wait_party(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    if (gs->rms_ref) arc_coop_wait_here(&gs->rms_ref->rms.scene.coop);
#if ARCPORT_HAVE_SDL
    if (gs->st_ref) game_clear_p2_path(gs->st_ref);
#endif
    gs->p2_manual_ticks = 0u;
    gs->p2_human_active = 0u;
}

static void game_dsl_leave_party(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    gs->virgil_joined = 0;
    if (gs->hm_ref) gs->hm_ref->show_follower_hud = 0;
    if (gs->rms_ref) arc_coop_leave(&gs->rms_ref->rms.scene.coop);
}

static void game_dsl_reputation_adj(void *user, int32_t rep_id)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs) return;
    if (rep_id >= 0 && rep_id < 64) {
        gs->reputations_mask |= (1ULL << (uint32_t)rep_id);
    } else if (rep_id < 0 && rep_id > -64) {
        gs->reputations_mask &= ~(1ULL << (uint32_t)(-rep_id));
    }
}

static int game_pc_destroy_item_named(arc_game_session *gs, int32_t proto_id)
{
    if (!gs || proto_id <= 0 || !gs->invw || !gs->inv_pc_h) return 0;
    size_t n = arc_inv_collection_count(gs->invw, gs->inv_pc_h);
    for (size_t i = 0; i < n; i++) {
        int32_t h = arc_inv_collection_at(gs->invw, gs->inv_pc_h, i);
        if (h && arc_inv_pro_id(gs->invw, h) == proto_id) {
            if (arc_inv_collection_count(gs->invw, h) != 0) return 0;
            uint32_t uid = arc_inv_uid(gs->invw, h);
            if (arc_inv_remove(gs->invw, h) != ARC_INV_OK) return 0;
            if (arc_inv_destroy(gs->invw, h) != ARC_INV_OK) return 0;
            game_inv_view_remove_uid(gs, gs->hm_ref, uid);
            return 1;
        }
    }
    return 0;
}

static void game_dsl_remove_item(void *user, int32_t proto_id)
{
    (void)game_pc_destroy_item_named((arc_game_session *)user, proto_id);
}

static void game_dsl_aptitude_adj(void *user, int32_t delta)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref) return;
    int64_t apt = (int64_t)((gs->hm_ref->pc_aptitude != 0) ? gs->hm_ref->pc_aptitude
                                                           : gs->hm_ref->aptitude)
                  + (int64_t)delta;
    if (apt < -100) apt = -100;
    if (apt > 100) apt = 100;
    gs->hm_ref->pc_aptitude = (int32_t)apt;
    gs->hm_ref->aptitude = (int32_t)apt;
}

static void game_dsl_fate_grant(void *user)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!gs || !gs->hm_ref) return;
    gs->hm_ref->fate_points++;
}

#if ARCPORT_HAVE_SDL
static int game_vm_pc_teleport_sync(struct real_map_window_state *, int32_t, int32_t);
#endif
static void game_dsl_teleport(void *u, int32_t x, int32_t y) {
#if ARCPORT_HAVE_SDL
    arc_game_session *g = u; if (g && g->st_ref && x >= 0 && y >= 0) (void)game_vm_pc_teleport_sync(g->st_ref, x, y);
#else
    (void)u; (void)x; (void)y;
#endif
}
static void game_dsl_time(void *u, int32_t n) {
    arc_game_session *g = u; if (!g || !g->hm_ref || n <= 0) return;
    arc_ui_hud_model *h = g->hm_ref; int64_t t = (int64_t)h->day * 1440 + (int64_t)h->hour * 60 + h->minute + n;
    if (t < 0) t = 0;
    if (t > (int64_t)INT32_MAX * 1440 + 1439) t = (int64_t)INT32_MAX * 1440 + 1439;
    h->day = (int)(t / 1440); h->hour = (int)(t / 60 % 24); h->minute = (int)(t % 60);
}

static void game_dsl_env_fill(arc_dlg_dsl_env *env, arc_game_session *gs)
{
    memset(env, 0, sizeof *env);
    env->user          = gs;
    env->npc_reaction  = game_dsl_npc_reaction;
    env->pc_race       = game_dsl_pc_race;
    env->gflag_get     = game_dsl_gflag_get;
    env->lflag_get     = game_dsl_lflag_get;
    env->quest_state   = game_dsl_quest_state;
    env->gflag_set     = game_dsl_gflag_set;
    env->lflag_set     = game_dsl_lflag_set;
    env->quest_set     = game_dsl_quest_set;
    env->rumor_set     = game_dsl_rumor_set;
    env->reaction_adj  = game_dsl_reaction_adj;
    env->has_item      = game_dsl_has_item;
    env->has_met       = game_dsl_has_met;
    env->pc_stat_check = game_dsl_pc_stat_check;
    env->give_item     = game_dsl_give_item;
    env->mark_map      = game_dsl_mark_map;
    env->align_adj     = game_dsl_align_adj;
    env->gold_adj      = game_dsl_gold_adj;
    env->join_party    = game_dsl_join_party;
    env->is_waiting    = game_dsl_is_waiting;
    env->area_id       = game_dsl_area_id;
    env->pc_gold       = game_dsl_pc_gold;
    env->pc_level      = game_dsl_pc_level;
    env->pc_alignment  = game_dsl_pc_alignment;
    env->pc_aptitude   = game_dsl_pc_aptitude;
    env->rumor_get     = game_dsl_rumor_get;
    env->party_size    = game_dsl_party_size;
    env->has_follower  = game_dsl_has_follower;
    env->has_blessing  = game_dsl_has_blessing;
    env->has_curse     = game_dsl_has_curse;
    env->has_reputation = game_dsl_has_reputation;
    env->gvar_get      = game_dsl_gvar_get;
    env->gvar_set      = game_dsl_gvar_set;
    env->lvar_get      = game_dsl_lvar_get;
    env->lvar_set      = game_dsl_lvar_set;
    env->pc_skill_get  = game_dsl_pc_skill_get;
    env->pc_skill_train = game_dsl_pc_skill_train;
    env->give_xp       = game_dsl_give_xp;
    env->start_combat  = game_dsl_start_combat;
    env->wait_party    = game_dsl_wait_party;
    env->leave_party   = game_dsl_leave_party;
    env->reputation_adj = game_dsl_reputation_adj;
    env->remove_item   = game_dsl_remove_item;
    env->aptitude_adj  = game_dsl_aptitude_adj;
    env->fate_grant    = game_dsl_fate_grant;
    env->teleport_pc = game_dsl_teleport;
    env->advance_time = game_dsl_time;
}

/* Aggregate-only fail-closed log line (LEGAL.md §3: counts, never token
 * text, operand values, paths or dialogue bytes). */
static void game_dsl_log_discard(const arc_game_session *gs, int is_cond)
{
    fprintf(stderr,
            "arcport: dlg dsl %s discarded (fail-closed): "
            "unknown=%llu malformed=%llu state=%llu\n",
            is_cond ? "condition" : "action",
            (unsigned long long)gs->dlg_dsl.unknown_tokens,
            (unsigned long long)gs->dlg_dsl.malformed_clauses,
            (unsigned long long)gs->dlg_dsl.unknown_state);
}

static int game_dlg_eval_cond(void *user, const char *cond, size_t cond_len, int *out_ok)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (!out_ok) return -1;
    if (cond_len == 0) { *out_ok = 1; return 0; } /* §6: no gate */
    *out_ok = 0;
    if (!gs || !cond) {
        /* no session context: fail-closed, never a silent pass-through */
        return ARC_DLGRUN_EUNVERIFIED;
    }
    arc_dlg_dsl_env env;
    game_dsl_env_fill(&env, gs);
    int rc = arc_dlg_dsl_eval_cond(cond, cond_len, &env, &gs->dlg_dsl, out_ok);
    if (rc == ARC_DLGRUN_EUNVERIFIED) {
        game_dsl_log_discard(gs, 1);
    }
    return rc;
}

static int game_dlg_exec_actions(void *user, const char *actions, size_t actions_len,
                                 arc_dlg_subui *out_subui)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (out_subui) *out_subui = ARC_DLGRUN_SUBUI_NONE;
    if (!gs || !actions || actions_len == 0) return 0;
    arc_dlg_dsl_env env;
    game_dsl_env_fill(&env, gs);
    int rc = arc_dlg_dsl_exec_actions(actions, actions_len, &env, &gs->dlg_dsl,
                                      out_subui);
    if (rc == ARC_DLGRUN_EUNVERIFIED) {
        game_dsl_log_discard(gs, 0);
    }
    return rc;
}

static int game_dlg_exec_actions_jump(void *user, const char *actions, size_t actions_len,
                                      arc_dlg_subui *out_subui, int32_t *out_jump_line)
{
    arc_game_session *gs = (arc_game_session *)user;
    if (out_subui) *out_subui = ARC_DLGRUN_SUBUI_NONE;
    if (out_jump_line) *out_jump_line = 0;
    if (!gs || !actions || actions_len == 0) return 0;
    arc_dlg_dsl_env env;
    game_dsl_env_fill(&env, gs);
    int rc = arc_dlg_dsl_exec_actions_ex(actions, actions_len, &env, &gs->dlg_dsl,
                                         out_subui, out_jump_line);
    if (rc == ARC_DLGRUN_EUNVERIFIED) {
        game_dsl_log_discard(gs, 0);
    }
    return rc;
}

static int game_dlg_src_acquire(void *store, int32_t script_id,
                                const arc_dlg **out_dlg, void **out_handle)
{
    arc_game_session *gs = (arc_game_session *)store;
    if (!gs || !gs->dlg_store || !out_dlg || !out_handle) return -1;
    arc_cache_entry *ce = NULL;
    if (arc_dlg_store_fetch(gs->dlg_store, script_id, &ce) != ARC_SCRVFS_OK || !ce) {
        return -1;
    }
    const arc_dlg *d = arc_dlg_store_dialog(ce);
    if (!d) {
        arc_dlg_store_release(gs->dlg_store, ce);
        return -1;
    }
    gs->active_dlg_script_id = script_id;
    *out_dlg = d;
    *out_handle = ce;
    return 0;
}

static void game_dlg_src_release(void *store, void *handle)
{
    arc_game_session *gs = (arc_game_session *)store;
    if (!gs || !gs->dlg_store || !handle) return;
    arc_dlg_store_release(gs->dlg_store, (arc_cache_entry *)handle);
}

static int mes_pick_nonempty(const arc_mes *m, int32_t key, char *dst, size_t cap)
{
    if (!m || !dst || cap == 0) return 0;
    const arc_mes_entry *e = arc_mes_lookup(m, key);
    if (!e || !e->text || e->text_len == 0) return 0;
    copy_mes_str(m, key, dst, cap, "");
    return dst[0] != '\0' ? 1 : 0;
}

static void expand_dlg_macros(const arc_game_session *gs, const arc_ui_hud_model *hm,
                              const char *src, size_t src_len, int32_t npc_line_num,
                              int is_reply, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0) return;
    dst[0] = '\0';
    if (!src || src_len == 0) return;

    while (src_len > 0 && (*src == ' ' || *src == '\t' || *src == '{')) {
        src++;
        src_len--;
    }
    while (src_len > 0 && (src[src_len - 1] == ' ' || src[src_len - 1] == '\t' || src[src_len - 1] == '}')) {
        src_len--;
    }
    if (src_len >= 2 && src[1] == ':') {
        char m = (char)((src[0] >= 'a' && src[0] <= 'z') ? (src[0] - 32) : src[0]);
        int is_female = (gs && (gs->custom_mode ? gs->custom_race : gs->char_idx) >= 8);
        int pc_int = (hm && hm->pc_stats[4] > 0) ? hm->pc_stats[4] : 10;
        int dumb = (pc_int <= 4);
        int32_t sid = gs ? gs->active_dlg_script_id : 0;
        if (sid < 0) sid = -sid;
        int32_t nnum = (npc_line_num < 0) ? -npc_line_num : npc_line_num;
        const arc_mes *pm = dumb ? (gs ? gs->gd_dumb_pc2m_mes : NULL) : (gs ? gs->gd_pc2m_mes : NULL);
        if (m == 'G') {
            if (is_reply) {
                snprintf(dst, dst_cap, "%s", "Greetings.");
                return;
            }
            const arc_mes *gm = (is_female && gs && gs->gd_cls_m2f_mes) ? gs->gd_cls_m2f_mes
                                                                         : (gs ? gs->npc_mes : NULL);
            int rband = (gs && gs->dlg_reaction >= 71) ? 8000
                      : ((gs && gs->dlg_reaction >= 56) ? 9000 : 10000);
            if (gs && game_npc_has_met(gs, gs->active_dlg_script_id)) rband += 3000;
            int coff = (gs && gs->active_dlg_class_off > 0) ? gs->active_dlg_class_off : 350;
            int32_t key = rband + coff + (sid % 3);
            if (mes_pick_nonempty(gm, key, dst, dst_cap) ||
                mes_pick_nonempty(gm, rband + coff, dst, dst_cap) ||
                mes_pick_nonempty(gm, 10000 + coff, dst, dst_cap)) {
                return;
            }
            snprintf(dst, dst_cap, "%s", "Good day, traveler. What brings you to our town?");
            return;
        }
        if (m == 'E') {
            int32_t ekey = dumb ? 400 : (400 + (int32_t)(((uint32_t)sid + (uint32_t)nnum) & 7u));
            if (is_reply && (mes_pick_nonempty(pm, ekey, dst, dst_cap) ||
                             mes_pick_nonempty(pm, 400, dst, dst_cap))) {
                return;
            }
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "Farewell. I must be going now." : "Good day to you.");
            return;
        }
        if (m == 'B') {
            if (is_reply && (mes_pick_nonempty(pm, dumb ? 300 : (300 + (sid % 6)), dst, dst_cap) ||
                             mes_pick_nonempty(pm, 300, dst, dst_cap))) {
                return;
            }
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "May I see what you have for trade?" : "Care to barter?");
            return;
        }
        if (m == 'R') {
            if (!is_reply && gs && gs->rumor_mes &&
                mes_pick_nonempty(gs->rumor_mes, ((sid % 5) + 1) * 20, dst, dst_cap)) {
                return;
            }
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "Have you heard any rumors around town?" : "That is all the news I have heard.");
            return;
        }
        if (m == 'T') {
            if (is_reply && mes_pick_nonempty(pm, 500, dst, dst_cap)) return;
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "Could you train me?" : "I can teach you what I know.");
            return;
        }
        if (m == 'I') {
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "Could you identify an item for me?" : "Let me examine that item.");
            return;
        }
        if (m == 'M') {
            if (is_reply && (mes_pick_nonempty(pm, 1400, dst, dst_cap) ||
                             mes_pick_nonempty(pm, 1300, dst, dst_cap))) {
                return;
            }
            snprintf(dst, dst_cap, "%s", "Can you tell me more about this place?");
            return;
        }
        if (m == 'N') {
            if (is_reply && mes_pick_nonempty(pm, 800, dst, dst_cap)) return;
            snprintf(dst, dst_cap, "%s", "Never mind. Let me ask you something else.");
            return;
        }
        if (m == 'F') {
            snprintf(dst, dst_cap, "%s", "Wait here for me, my friend.");
            return;
        }
        if (m == 'W') {
            snprintf(dst, dst_cap, "%s", "Rejoin me, my friend.");
            return;
        }
        if (m == 'H') {
            if (is_reply && mes_pick_nonempty(pm, 700, dst, dst_cap)) return;
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "Could you heal me?" : "Let me tend to your wounds.");
            return;
        }
        if (m == 'K') {
            if (is_reply && mes_pick_nonempty(pm, 1500, dst, dst_cap)) return;
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "I have some questions to ask you." : "What would you like to know?");
            return;
        }
        if (m == 'L') {
            snprintf(dst, dst_cap, "%s",
                     is_reply ? "Tell me what you know about this place." : "What do you wish to know?");
            return;
        }
    }

    const char *pcname = (hm && hm->pc_name && hm->pc_name[0]) ? hm->pc_name : "traveler";
    size_t o = 0;
    for (size_t i = 0; i < src_len && o + 1 < dst_cap; ) {
        if (i + 8 <= src_len && memcmp(src + i, "@pcname@", 8) == 0) {
            size_t plen = strlen(pcname);
            for (size_t k = 0; k < plen && o + 1 < dst_cap; k++) {
                dst[o++] = pcname[k];
            }
            i += 8;
        } else {
            dst[o++] = src[i++];
        }
    }
    dst[o] = '\0';
}

/* ---- ARC-01 (audit #7): instance-based item ownership -----------------------
 * Ownership truth is gs->invw: every item is an instance with a unique
 * persistent u32 uid and a data-prototype (.pro) foundation. The HUD name
 * arrays are derived views only; item equality is uid-based, never name-based.
 * Synthetic data ids for items without a real .pro id are NEGATIVE so they can
 * never collide with positive game-data ids. */
#define GAME_PRO_LOOT_BASE    (-201)   /* container / ground loot                */

/* ARC-10 review P1: barter slots reserved for crafting components so every
 * stocked vendor always carries a reachable (rotating) component selection
 * even when the data-driven merchandise fills the rest of the surface. */
#define GAME_BAR_COMPONENT_RESERVE  2

#define GAME_PRO_CATALOG_BASE (-401)   /* fallback barter catalog                */
#define GAME_PRO_GROUND_BASE  (-501)   /* map ground items                       */
#define GAME_LOOT_CAP         6

static const arc_inv_rules k_inv_rules = { .carry_capacity = arc_inv_arcanum_capacity };

static int game_items_world_init(arc_game_session *gs)
{
    if (!gs) return 0;
    if (!gs->invw) {
        gs->invw = arc_inv_world_create();
        gs->inv_pc_h = gs->inv_loot_h = gs->inv_bar_h = 0;
        gs->inv_loot_src_id = gs->inv_bar_src_id = 0;
        gs->inv_pro_n = 0;
        gs->inv_pro_cap = 0;
        if (!gs->invw) return 0;
        arc_inv_world_set_rules(gs->invw, &k_inv_rules);
        /* ARC-10 (audit #4 part 2): one-time fresh-session bootstrap —
         * learn the base discipline manuals exactly once, when the item
         * world is first created. A save load restores its own bitmap
         * through the sidecar (and sets mt_schem_seeded), so a loaded
         * bitmap — even an explicitly empty one — is never re-seeded. */
        if (!gs->mt_schem_seeded) {
            gs->mt_schem_seeded = 1;
            for (int i = 1; i <= GAME_SCHEMATIC_COUNT; i++) {
                (void)arc_mt_learn_schematic(&gs->camp.mt_state, i);
            }
        }
    }
    if (gs->inv_pc_h == 0 &&
        arc_inv_new(gs->invw, ARC_ITEM_CONTAINER, 0, &gs->inv_pc_h) != ARC_INV_OK)
        return 0;
    if (gs->inv_loot_h == 0 &&
        arc_inv_new(gs->invw, ARC_ITEM_CONTAINER, 0, &gs->inv_loot_h) != ARC_INV_OK)
        return 0;
    if (gs->inv_bar_h == 0 &&
        arc_inv_new(gs->invw, ARC_ITEM_CONTAINER, 0, &gs->inv_bar_h) != ARC_INV_OK)
        return 0;
    return 1;
}

/* Release the item world + proto cache. MUST run before a session struct is
 * wiped (the static st_win/st_rep memsets would otherwise leak the heap
 * world and cache) and at session end. Idempotent. */
static void game_items_world_free(arc_game_session *gs)
{
    if (!gs) return;
    arc_inv_world_destroy(gs->invw);
    gs->invw = NULL;
    gs->inv_pc_h = gs->inv_loot_h = gs->inv_bar_h = 0;
    gs->inv_loot_src_id = gs->inv_bar_src_id = 0;
    free(gs->inv_pro_ids);
    free(gs->inv_pro_handles);
    gs->inv_pro_ids = NULL;
    gs->inv_pro_handles = NULL;
    gs->inv_pro_n = gs->inv_pro_cap = 0;
}

/* Destroy every instance a holder owns (before repopulating a surface). */
static void game_items_clear_holder(arc_game_session *gs, int32_t holder,
                                    uint32_t *uids, size_t uid_cap)
{
    if (!gs || !gs->invw || !holder) return;
    for (size_t i = arc_inv_collection_count(gs->invw, holder); i > 0; i--) {
        int32_t h = arc_inv_collection_at(gs->invw, holder, i - 1);
        if (h) {
            arc_inv_remove(gs->invw, h);
            arc_inv_destroy(gs->invw, h);
        }
    }
    if (uids && uid_cap) memset(uids, 0, uid_cap * sizeof *uids);
}

static void game_clear_ground_drops(arc_game_session *gs)
{
    if (gs->invw) {
        for (size_t i = 0; i < ARC_GAME_MAX_GROUND_DROPS; i++) {
            uint32_t uid = gs->ground_drops[i].uid;
            if (!gs->ground_drops[i].active || uid == 0) continue;
            int32_t h = arc_inv_find_uid(gs->invw, uid);
            if (h != 0 && arc_inv_parent(gs->invw, h) == 0) {
                arc_inv_destroy(gs->invw, h);
            }
        }
    }
    memset(gs->ground_drops, 0, sizeof gs->ground_drops);
}

/* Find-or-create the world prototype carrying data id `pro_id`. gate-4 P2
 * fix: the cache is BOUNDED — once full, an unknown pro_id is refused (0)
 * instead of creating a duplicate prototype object per spawn. Spawn callers
 * already treat proto 0 as a hard failure, so the world stays bounded and
 * deterministic; the synthetic id ranges stay well under the cache size. */
static int32_t game_item_proto(arc_game_session *gs, int32_t pro_id)
{
    if (!gs || !gs->invw || pro_id == ARC_INV_PRO_NONE || pro_id == 0) return 0;
    for (int i = 0; i < gs->inv_pro_n; i++)
        if (gs->inv_pro_ids[i] == pro_id) return gs->inv_pro_handles[i];
    /* gate P1 fix: the cache GROWS with the actually-seen id space (ground
     * items alone span ~128 synthetic ids, InvenSource protos add game-data
     * ids) — a fixed table would lock out every further item type once
     * full. Bounded by distinct pro_ids ever seen; freed in
     * game_items_world_free. On OOM the proto is refused (spawn fails). */
    if (gs->inv_pro_n >= gs->inv_pro_cap) {
        int ncap = gs->inv_pro_cap ? gs->inv_pro_cap * 2 : 32;
        if (ncap <= gs->inv_pro_cap) return 0;          /* overflow guard    */
        int32_t *ni = realloc(gs->inv_pro_ids,
                              (size_t)ncap * sizeof *ni);
        if (!ni) return 0;
        gs->inv_pro_ids = ni;
        int32_t *nh = realloc(gs->inv_pro_handles,
                              (size_t)ncap * sizeof *nh);
        if (!nh) return 0;   /* ids grew alone: harmless, n/cap untouched    */
        gs->inv_pro_handles = nh;
        gs->inv_pro_cap = ncap;
    }
    int32_t ph = 0;
    if (arc_inv_new(gs->invw, ARC_ITEM_GENERIC, 1, &ph) != ARC_INV_OK) return 0;
    if (arc_inv_set_pro_id(gs->invw, ph, pro_id) != ARC_INV_OK) {
        arc_inv_destroy(gs->invw, ph);
        return 0;
    }
    gs->inv_pro_ids[gs->inv_pro_n] = pro_id;
    gs->inv_pro_handles[gs->inv_pro_n] = ph;
    gs->inv_pro_n++;
    return ph;
}

/* Resolve a surface to its holder handle AFTER the world exists (ARC-01 gate
 * finding 1: gs->inv_*_h must never be read before game_items_world_init). */
typedef enum {
    GAME_ITEMS_PC = 0,     /* the player's backpack                          */
    GAME_ITEMS_LOOT,       /* the open ground/container loot surface         */
    GAME_ITEMS_BAR,        /* the vendor barter pool                         */
} game_items_surface;

static int32_t game_items_holder(const arc_game_session *gs, int surface)
{
    if (!gs) return 0;
    switch (surface) {
        case GAME_ITEMS_PC:   return gs->inv_pc_h;
        case GAME_ITEMS_LOOT: return gs->inv_loot_h;
        case GAME_ITEMS_BAR:  return gs->inv_bar_h;
        default:              return 0;
    }
}

static int game_resolve_gameplay_fields(const arc_game_session *gs,
                                        int32_t pro_id,
                                        arc_map_gameplay_fields *out)
{
    return arc_main_resolve_item_gameplay(gs ? gs->protos_ref : NULL, pro_id, out);
}

/* Spawn an item instance owned by the `surface` holder with the .pro
 * foundation `pro_id`; returns its u32 instance uid. 0 is a HARD FAILURE
 * (world/holder unavailable): callers must treat it as "no item exists" and
 * never record a uid-0 view entry or fire follow-up effects (ARC-01 gate
 * finding 1/2). */
static uint32_t game_item_spawn(arc_game_session *gs, int surface, int32_t pro_id)
{
    if (!gs || !game_items_world_init(gs)) return 0;
    int32_t holder = game_items_holder(gs, surface);
    if (!holder) return 0;
    /* gate-3 finding 2: no prototype foundation => NO instance. An instance
     * without its .pro id would never be found by id-based ownership checks,
     * so a failed proto resolution must fail the whole spawn (callers' uid-0
     * guards then refuse the effect). */
    int32_t proto = game_item_proto(gs, pro_id);
    if (!proto) return 0;
    arc_map_gameplay_fields agf;
    memset(&agf, 0, sizeof agf);
    int is_ammo = (game_resolve_gameplay_fields(gs, pro_id, &agf) == ARC_FMT_OK &&
                   agf.object_type == ARC_OBJ_TYPE_AMMO);
    int32_t h = 0;
    if (arc_inv_new(gs->invw, is_ammo ? ARC_ITEM_AMMO : ARC_ITEM_GENERIC, 0, &h) != ARC_INV_OK) return 0;
    if (proto && arc_inv_set_proto(gs->invw, h, proto) != ARC_INV_OK) {
        arc_inv_destroy(gs->invw, h);
        return 0;
    }
    /* gate round-4: denormalize the data id onto the INSTANCE, too. The
     * prototype link is a world-LOCAL handle that a packed inventory does
     * not carry — without the own pro_id an item restored into a fresh
     * world would lose its .pro identity (id-based ownership checks would
     * never find it again). v2/v3 records persist the own pro_id. */
    if (arc_inv_set_pro_id(gs->invw, h, pro_id) != ARC_INV_OK) {
        arc_inv_destroy(gs->invw, h);
        return 0;
    }
    int32_t cell = (int32_t)arc_inv_collection_count(gs->invw, holder);
    if (arc_inv_insert(gs->invw, holder, h, cell) != ARC_INV_OK) {
        arc_inv_destroy(gs->invw, h);
        return 0;
    }
    if (is_ammo) {
        int32_t qty = (agf.ammo_quantity > 0) ? agf.ammo_quantity : 20;
        (void)arc_inv_set_quantity(gs->invw, h, qty);
    }
    return arc_inv_uid(gs->invw, h);
}

#if ARCPORT_HAVE_SDL
typedef struct {
    arc_inv_world *invw;
    int32_t        inv_pc_h, inv_loot_h, inv_bar_h;
    int32_t       *inv_pro_ids;
    int32_t       *inv_pro_handles;
    int            inv_pro_n, inv_pro_cap;
} game_inv_stage;

static void game_inv_stage_free(game_inv_stage *sg)
{
    if (!sg) return;
    arc_inv_world_destroy(sg->invw);
    free(sg->inv_pro_ids);
    free(sg->inv_pro_handles);
    memset(sg, 0, sizeof *sg);
}

static int game_inv_stage_init(game_inv_stage *sg)
{
    if (!sg) return 0;
    if (!sg->invw) {
        sg->invw = arc_inv_world_create();
        if (!sg->invw) return 0;
        arc_inv_world_set_rules(sg->invw, &k_inv_rules);
    }
    if (sg->inv_pc_h == 0 &&
        arc_inv_new(sg->invw, ARC_ITEM_CONTAINER, 0, &sg->inv_pc_h) != ARC_INV_OK)
        return 0;
    if (sg->inv_loot_h == 0 &&
        arc_inv_new(sg->invw, ARC_ITEM_CONTAINER, 0, &sg->inv_loot_h) != ARC_INV_OK)
        return 0;
    if (sg->inv_bar_h == 0 &&
        arc_inv_new(sg->invw, ARC_ITEM_CONTAINER, 0, &sg->inv_bar_h) != ARC_INV_OK)
        return 0;
    return 1;
}

static int32_t game_inv_stage_proto(game_inv_stage *sg, int32_t pro_id)
{
    if (!sg || !sg->invw || pro_id == ARC_INV_PRO_NONE || pro_id == 0) return 0;
    for (int i = 0; i < sg->inv_pro_n; i++) {
        if (sg->inv_pro_ids[i] == pro_id) return sg->inv_pro_handles[i];
    }
    if (sg->inv_pro_n >= sg->inv_pro_cap) {
        int ncap = sg->inv_pro_cap ? sg->inv_pro_cap * 2 : 32;
        if (ncap <= sg->inv_pro_cap) return 0;
        int32_t *ni = realloc(sg->inv_pro_ids, (size_t)ncap * sizeof *ni);
        if (!ni) return 0;
        sg->inv_pro_ids = ni;
        int32_t *nh = realloc(sg->inv_pro_handles, (size_t)ncap * sizeof *nh);
        if (!nh) return 0;
        sg->inv_pro_handles = nh;
        sg->inv_pro_cap = ncap;
    }
    int32_t ph = 0;
    if (arc_inv_new(sg->invw, ARC_ITEM_GENERIC, 1, &ph) != ARC_INV_OK) return 0;
    if (arc_inv_set_pro_id(sg->invw, ph, pro_id) != ARC_INV_OK) {
        arc_inv_destroy(sg->invw, ph);
        return 0;
    }
    sg->inv_pro_ids[sg->inv_pro_n] = pro_id;
    sg->inv_pro_handles[sg->inv_pro_n] = ph;
    sg->inv_pro_n++;
    return ph;
}

static uint32_t game_inv_stage_spawn_free_full(game_inv_stage *sg,
                                               int32_t pro_id,
                                               uint32_t obj_type,
                                               int32_t qty,
                                               uint32_t flags,
                                               int32_t weight,
                                               int32_t base_worth,
                                               int32_t magic_worth,
                                               int32_t charges,
                                               const uint8_t *raw,
                                               size_t raw_len,
                                               int has_full_fields)
{
    if (!sg || qty < 1 || !game_inv_stage_init(sg)) return 0;
    int32_t h = 0;
    if (arc_inv_new(sg->invw, obj_type ? obj_type : ARC_ITEM_GENERIC, 0, &h) != ARC_INV_OK) return 0;
    if (pro_id != 0 && pro_id != ARC_INV_PRO_NONE) {
        int32_t proto = game_inv_stage_proto(sg, pro_id);
        if (!proto ||
            arc_inv_set_proto(sg->invw, h, proto) != ARC_INV_OK ||
            arc_inv_set_pro_id(sg->invw, h, pro_id) != ARC_INV_OK) {
            arc_inv_destroy(sg->invw, h);
            return 0;
        }
    }
    if (has_full_fields) {
        if (arc_inv_set_flags(sg->invw, h, flags) != ARC_INV_OK ||
            arc_inv_set_weight(sg->invw, h, weight) != ARC_INV_OK ||
            arc_inv_set_base_worth(sg->invw, h, base_worth) != ARC_INV_OK ||
            arc_inv_set_magic_worth(sg->invw, h, magic_worth) != ARC_INV_OK ||
            arc_inv_set_charges(sg->invw, h, charges) != ARC_INV_OK ||
            (raw && raw_len > 0 && arc_inv_set_raw(sg->invw, h, raw, raw_len) != ARC_INV_OK)) {
            arc_inv_destroy(sg->invw, h);
            return 0;
        }
    }
    if (arc_inv_set_quantity(sg->invw, h, qty) != ARC_INV_OK ||
        arc_inv_quantity(sg->invw, h) != qty) {
        arc_inv_destroy(sg->invw, h);
        return 0;
    }
    return arc_inv_uid(sg->invw, h);
}

static void game_inv_stage_adopt(arc_game_session *gs, game_inv_stage *sg)
{
    if (!gs || !sg || !sg->invw) return;
    game_items_world_free(gs);
    memset(gs->inv_uids, 0, sizeof gs->inv_uids);
    memset(gs->loot_uids, 0, sizeof gs->loot_uids);
    memset(gs->bar_uids, 0, sizeof gs->bar_uids);
    gs->inv_loot_src_aid = 0;
    gs->invw            = sg->invw;
    gs->inv_pc_h        = sg->inv_pc_h;
    gs->inv_loot_h      = sg->inv_loot_h;
    gs->inv_bar_h       = sg->inv_bar_h;
    gs->inv_pro_ids     = sg->inv_pro_ids;
    gs->inv_pro_handles = sg->inv_pro_handles;
    gs->inv_pro_n       = sg->inv_pro_n;
    gs->inv_pro_cap     = sg->inv_pro_cap;
    memset(sg, 0, sizeof *sg);
}
#endif

#if ARCPORT_HAVE_SDL /* ARC-19 gate P1: save/load UI is SDL-only — unused (and
                      * thus -Werror=unused-function) in headless no-SDL    */
/* ARC-10 (review r4): spawn a stacked instance for save-restore manifests —
 * same foundation bookkeeping as game_item_spawn, but on a stackable type
 * (the engine's default stackable) so a saved quantity > 1 round-trips.
 * Returns 0 on any failure so callers can retry as a plain single. */
static uint32_t game_item_spawn_stacked(arc_game_session *gs, int surface,
                                        int32_t pro_id, int32_t qty)
{
    if (!gs || !game_items_world_init(gs) || qty <= 1) return 0;
    int32_t holder = game_items_holder(gs, surface);
    if (!holder) return 0;
    int32_t proto = game_item_proto(gs, pro_id);
    if (!proto) return 0;
    int32_t h = 0;
    if (arc_inv_new(gs->invw, ARC_ITEM_AMMO, 0, &h) != ARC_INV_OK) return 0;
    if (arc_inv_set_proto(gs->invw, h, proto) != ARC_INV_OK ||
        arc_inv_set_pro_id(gs->invw, h, pro_id) != ARC_INV_OK) {
        arc_inv_destroy(gs->invw, h);
        return 0;
    }
    int32_t cell2 = (int32_t)arc_inv_collection_count(gs->invw, holder);
    if (arc_inv_insert(gs->invw, holder, h, cell2) != ARC_INV_OK) {
        arc_inv_destroy(gs->invw, h);
        return 0;
    }
    if (arc_inv_set_quantity(gs->invw, h, qty) != ARC_INV_OK) {
        /* Handled degradation: the foundation stays non-stackable under
         * the active rules — keep the restored slot as a single instead
         * of dropping the item entirely. */
    }
    return arc_inv_uid(gs->invw, h);
}

/* ARC-10: drop every PC-pack instance and uid link. Used by the load paths
 * wherever the saved manifest is absent or untrustworthy — the restored
 * name view is the authority and stale pre-existing instances must never
 * stay craftable or unlink unrelated restored rows. */
static void game_items_clear_pack_state(arc_game_session *gs)
{
    if (!gs) return;
    if (game_items_world_init(gs) && gs->invw && gs->inv_pc_h) {
        for (;;) {
            size_t pcn = arc_inv_collection_count(gs->invw, gs->inv_pc_h);
            if (pcn == 0) break;
            int32_t h = arc_inv_collection_at(gs->invw, gs->inv_pc_h, 0);
            if (h == 0) break;
            if (arc_inv_remove(gs->invw, h) != ARC_INV_OK) break;
            arc_inv_destroy(gs->invw, h);
        }
    }
    for (int i = 0; i < GAME_INV_CAP; i++) gs->inv_uids[i] = 0;
    gs->eq_weapon_uid   = 0;   /* ARC-20: the equipped instance is gone, too */
    gs->eq_weapon_hp_uid = 0;
    gs->eq_weapon_hp    = 0;
    gs->eq_weapon_max_hp = 0;
    gs->eq_armor_uid    = 0;
    gs->eq_boots_uid    = 0;
    gs->eq_ring_uid     = 0;
    gs->eq_ring2_uid    = 0;
    gs->eq_helmet_uid   = 0;
    gs->eq_gauntlet_uid = 0;
    gs->eq_shield_uid   = 0;
    gs->eq_neck_uid     = 0;
}
#endif /* ARCPORT_HAVE_SDL (game_item_spawn_stacked + clear_pack_state)     */

/* Atomically move instance `uid` from `from_holder` into the PC pack (capped
 * at GAME_INV_CAP). Returns an ARC_INV_* code; on ANY failure nothing changed
 * — a full pack never consumes the source (ground/container/vendor) item. */
static int game_item_to_pc(arc_game_session *gs, uint32_t uid, int32_t from_holder)
{
    if (!gs || !game_items_world_init(gs)) return ARC_INV_ENOMEM;
    int32_t h = arc_inv_find_uid(gs->invw, uid);
    if (h == 0) return ARC_INV_ENOTFOUND;
    int32_t cell = (int32_t)arc_inv_collection_count(gs->invw, gs->inv_pc_h);
    return arc_inv_transfer_from(gs->invw, h, from_holder, gs->inv_pc_h,
                                 cell, GAME_INV_CAP);
}

static void game_inv_cursor_sync_visible(const arc_ui_hud *hud, arc_ui_hud_model *hm)
{
    if (arc_ui_hud_inv_slot_visible(hud, hm, hm->inv_cursor)) return;
    hm->inv_cursor = -1;
    for (int i = 0; i < GAME_INV_CAP && (size_t)i < hm->inv_count; i++) {
        if (arc_ui_hud_inv_slot_visible(hud, hm, i)) {
            hm->inv_cursor = i;
            return;
        }
    }
}

#if ARCPORT_HAVE_SDL
static void game_inv_cursor_step(const arc_ui_hud *hud, arc_ui_hud_model *hm, int dir)
{
    int icnt = hm->inv_count < GAME_INV_CAP ? (int)hm->inv_count : GAME_INV_CAP;
    int idx = hm->inv_cursor;
    if (idx < 0 || idx >= icnt) idx = dir < 0 ? icnt : -1;
    for (int i = 0; i < icnt; i++) {
        idx += dir;
        if (idx < 0) idx = icnt - 1;
        else if (idx >= icnt) idx = 0;
        if (arc_ui_hud_inv_slot_visible(hud, hm, idx)) {
            hm->inv_cursor = idx;
            return;
        }
    }
    hm->inv_cursor = -1;
}
#endif

typedef struct {
    const char **name;
    uint32_t *uid;
    char *buf;
    arc_ui_art_slice *art;
} game_equipment_slot;

static void game_equipment_slots(arc_game_session *gs, arc_ui_hud_model *hm,
                                 game_equipment_slot slots[9])
{
    const game_equipment_slot fields[9] = {
        { &hm->eq_weapon,   &gs->eq_weapon_uid,   gs->eq_weapon_buf,   &hm->eq_weapon_art },
        { &hm->eq_armor,    &gs->eq_armor_uid,    gs->eq_armor_buf,    &hm->eq_armor_art },
        { &hm->eq_boots,    &gs->eq_boots_uid,    gs->eq_boots_buf,    &hm->eq_boots_art },
        { &hm->eq_ring,     &gs->eq_ring_uid,     gs->eq_ring_buf,     &hm->eq_ring_art },
        { &hm->eq_ring2,    &gs->eq_ring2_uid,    gs->eq_ring2_buf,    &hm->eq_ring2_art },
        { &hm->eq_helmet,   &gs->eq_helmet_uid,   gs->eq_helmet_buf,   &hm->eq_helmet_art },
        { &hm->eq_gauntlet, &gs->eq_gauntlet_uid, gs->eq_gauntlet_buf, &hm->eq_gauntlet_art },
        { &hm->eq_shield,   &gs->eq_shield_uid,   gs->eq_shield_buf,   &hm->eq_shield_art },
        { &hm->eq_neck,     &gs->eq_neck_uid,     gs->eq_neck_buf,     &hm->eq_neck_art }
    };
    memcpy(slots, fields, sizeof fields);
}

static int game_vfs_exists_cb(void *user, const char *path);

static int game_fallback_armor_ac(const char *name);
static void game_recalc_pc_equipment_stats(const arc_game_session *gs,
                                           arc_ui_hud_model *hm,
                                           int32_t out_dr[5]);

static void game_clear_equipment_slot(arc_game_session *gs, arc_ui_hud_model *hm,
                                      arc_real_map_scene *rms,
                                      const game_equipment_slot slots[9], int pslot)
{
    *slots[pslot].name = NULL;
    *slots[pslot].uid = 0;
    slots[pslot].buf[0] = '\0';
    *slots[pslot].art = (arc_ui_art_slice){ NULL, 0, 0 };
    if (pslot == 0 && gs) {
        gs->eq_weapon_hp_uid = 0;
        gs->eq_weapon_hp = 0;
        gs->eq_weapon_max_hp = 0;
    }
    if (rms) {
        if (pslot == 0) rms->p1_base_aid &= ~0xFu;
        else if (pslot == 1) {
            if (gs && gs->vfs_borrowed) {
                uint32_t cand = rms->p1_base_aid & ~(0xFu << 20);
                arc_objaid_result cres;
                if (arc_objaid_resolve(&rms->objaid_tables, cand,
                                      game_vfs_exists_cb, gs->vfs_borrowed, &cres) == ARC_FMT_OK &&
                    cres.file_exists) {
                    rms->p1_base_aid = cand;
                }
            }
        }
        else if (pslot == 7) rms->p1_base_aid &= ~(1u << 19);
    }
    game_recalc_pc_equipment_stats(gs, hm, NULL);
}

/* Add a name+uid pair to the PC pack VIEW (only after the world-level add or
 * transfer succeeded). */
static void game_inv_view_add(arc_game_session *gs, arc_ui_hud_model *hm,
                              const char *name, uint32_t uid)
{
    if (!gs || !hm || !name || hm->inv_count >= GAME_INV_CAP) return;
    snprintf(gs->inv_bufs[hm->inv_count], sizeof gs->inv_bufs[0], "%s", name);
    hm->inv_items[hm->inv_count] = gs->inv_bufs[hm->inv_count];
    gs->inv_uids[hm->inv_count] = uid;
    hm->inv_count++;
    game_inv_cursor_sync_visible(gs->hud_ref, hm);
}

static void game_inv_view_remove_idx(arc_game_session *gs, arc_ui_hud_model *hm, size_t idx)
{
    if (!gs || !hm || idx >= hm->inv_count || idx >= GAME_INV_CAP) return;
    uint32_t uid = gs->inv_uids[idx];
    const char *name = hm->inv_items[idx];
    game_equipment_slot slots[9];
    game_equipment_slots(gs, hm, slots);
    for (int e = 0; e < 9; e++) {
        const char *eq = *slots[e].name;
        if ((uid != 0 && *slots[e].uid == uid) || (eq && eq == name)) {
            game_clear_equipment_slot(gs, hm, gs->rms_ref ? &gs->rms_ref->rms : NULL, slots, e);
        }
    }
    for (size_t j = idx; j + 1 < hm->inv_count; j++) {
        memcpy(gs->inv_bufs[j], gs->inv_bufs[j + 1], sizeof gs->inv_bufs[0]);
        const char *next = hm->inv_items[j + 1];
        if (next == gs->inv_bufs[j + 1]) {
            next = gs->inv_bufs[j];
            for (int e = 0; e < 9; e++) {
                if (*slots[e].name == gs->inv_bufs[j + 1]) *slots[e].name = next;
            }
        }
        hm->inv_items[j] = next;
        hm->inv_art[j] = hm->inv_art[j + 1];
        gs->inv_uids[j] = gs->inv_uids[j + 1];
    }
    size_t last = --hm->inv_count;
    gs->inv_bufs[last][0] = '\0';
    hm->inv_items[last] = NULL;
    hm->inv_art[last] = (arc_ui_art_slice){ NULL, 0, 0 };
    gs->inv_uids[last] = 0;
    game_inv_cursor_sync_visible(gs->hud_ref, hm);
}

/* Remove the PC-pack VIEW entry of a consumed instance uid (the world-level
 * removal already happened inside the engine commit; only the exact
 * consumed uids are dropped — unrelated legacy entries are never touched). */
static void game_inv_view_remove_uid(arc_game_session *gs,
                                     arc_ui_hud_model *hm, uint32_t uid)
{
    if (!gs || !hm || uid == 0) return;
    for (size_t i = 0; i < hm->inv_count; i++) {
        if (gs->inv_uids[i] == uid) {
            game_inv_view_remove_idx(gs, hm, i);
            return;
        }
    }
}

static int game_vfs_exists_cb(void *user, const char *path)
{
    arc_vfs *v = (arc_vfs *)user;
    return (v && path) ? arc_vfs_exists(v, path) : 0;
}

static arc_ui_art_slice game_item_art_lookup(arc_game_session *gs,
                                             const char *path, int pal_slot)
{
    arc_ui_art_slice empty = { NULL, 0, 0 };
    if (!gs || !gs->vfs_borrowed || !path || !path[0]) return empty;
    for (int i = 0; i < gs->item_art_cache_count; i++) {
        if (gs->item_art_cache[i].pal_slot == pal_slot &&
            strcmp(gs->item_art_cache[i].path, path) == 0) {
            return gs->item_art_cache[i].slice;
        }
    }
    if (gs->item_art_cache_count >= (int)(sizeof gs->item_art_cache / sizeof gs->item_art_cache[0])) {
        return empty;
    }
    arc_ui_art_slice loaded = { NULL, 0, 0 };
    uint32_t *px_ptr = NULL;
    if (load_vfs_art_slice_alloc_pal(gs->vfs_borrowed, path, 0, pal_slot,
                                     &loaded, &px_ptr) != 0 || !px_ptr) {
        free(px_ptr);
        return empty;
    }
    int slot = gs->item_art_cache_count++;
    snprintf(gs->item_art_cache[slot].path, sizeof gs->item_art_cache[slot].path, "%s", path);
    gs->item_art_cache[slot].pal_slot = pal_slot;
    gs->item_art_cache[slot].slice    = loaded;
    gs->item_art_cache[slot].owned_px = px_ptr;
    return loaded;
}

static arc_ui_art_slice game_resolve_proto_item_art(arc_game_session *gs,
                                                    int32_t proto_id,
                                                    int want_paperdoll)
{
    arc_ui_art_slice empty = { NULL, 0, 0 };
    if (!gs || !gs->protos_ref || !gs->rms_ref || !gs->vfs_borrowed || proto_id <= 0) {
        return empty;
    }
    arc_map_gameplay_fields gf;
    memset(&gf, 0, sizeof gf);
    if (arc_map_resolve_pro_gameplay(gs->protos_ref, proto_id, &gf) != ARC_FMT_OK ||
        gf.item_inv_aid == 0u) {
        return empty;
    }
    int pal = (int)((gf.item_inv_aid >> 4) & 3u);
    arc_objaid_result res;
    if (want_paperdoll) {
        uint32_t paper_aid = (gf.item_inv_aid & ~(3u << 12)) | (2u << 12);
        if (arc_objaid_resolve(&gs->rms_ref->rms.objaid_tables, paper_aid,
                               game_vfs_exists_cb, gs->vfs_borrowed, &res) == ARC_FMT_OK &&
            res.key_found && res.file_exists &&
            res.branch == ARC_OBJAID_BRANCH_ITEM_DISPOSITION) {
            arc_ui_art_slice sl = game_item_art_lookup(gs, res.path, pal);
            if (sl.px) return sl;
        }
    }
    uint32_t inven_aid = (gf.item_inv_aid & ~(3u << 12)) | (1u << 12);
    if (arc_objaid_resolve(&gs->rms_ref->rms.objaid_tables, inven_aid,
                           game_vfs_exists_cb, gs->vfs_borrowed, &res) == ARC_FMT_OK &&
        res.key_found && res.file_exists &&
        res.branch == ARC_OBJAID_BRANCH_ITEM_DISPOSITION) {
        return game_item_art_lookup(gs, res.path, pal);
    }
    return empty;
}

static arc_ui_art_slice game_resolve_uid_item_art(arc_game_session *gs,
                                                  uint32_t uid,
                                                  int want_paperdoll)
{
    arc_ui_art_slice empty = { NULL, 0, 0 };
    if (!gs || !gs->invw || uid == 0) return empty;
    int32_t h = arc_inv_find_uid(gs->invw, uid);
    if (h == 0) return empty;
    int32_t pid = arc_inv_pro_id(gs->invw, h);
    if (pid <= 0) return empty;
    return game_resolve_proto_item_art(gs, pid, want_paperdoll);
}

static int game_fallback_item_weight(const char *name)
{
    if (!name || !name[0]) return 0;
    if (strstr(name, "Leather") || strstr(name, "Chain") || strstr(name, "Plate")) return 80;
    if (strstr(name, "Coat") || strstr(name, "Suit") || strstr(name, "Jacket") ||
        strstr(name, "Armor") || strstr(name, "Robe")) return 40;
    if (strstr(name, "Sword") || strstr(name, "Rapier") || strstr(name, "Revolv") ||
        strstr(name, "Pistol") || strstr(name, "Gun") || strstr(name, "Rifle") ||
        strstr(name, "Bow") || strstr(name, "Axe") || strstr(name, "Shovel") ||
        strstr(name, "Shield")) return 40;
    if (strstr(name, "Boot") || strstr(name, "Gauntlet") || strstr(name, "Glove") ||
        strstr(name, "Helm")) return 20;
    if (strstr(name, "Dagger") || strstr(name, "Salve") || strstr(name, "Restor") ||
        strstr(name, "Lockpick") || strstr(name, "Can") || strstr(name, "Gear") ||
        strstr(name, "Spring") || strstr(name, "Muffler") || strstr(name, "Parts")) return 10;
    if (strstr(name, "Ring") || strstr(name, "Amulet") || strstr(name, "Neck")) return 1;
    return 0;
}

static int game_fallback_armor_ac(const char *name)
{
    if (!name || !name[0]) return 0;
    if (strstr(name, "Plate")) return 15;
    if (strstr(name, "Chain")) return 10;
    if (strstr(name, "Jacket") || strstr(name, "Leather")) return 6;
    return 4;
}

static void game_recalc_pc_equipment_stats(const arc_game_session *gs,
                                           arc_ui_hud_model *hm,
                                           int32_t out_dr[5])
{
    if (out_dr) {
        for (int i = 0; i < 5; i++) out_dr[i] = 0;
    }
    if (!hm) return;
    int32_t total_ac = 0;
    int32_t dr[5] = { 0, 0, 0, 0, 0 };
    if (gs) {
        const uint32_t uids[8] = {
            gs->eq_armor_uid, gs->eq_shield_uid, gs->eq_helmet_uid, gs->eq_gauntlet_uid,
            gs->eq_boots_uid, gs->eq_ring_uid,   gs->eq_ring2_uid,  gs->eq_neck_uid
        };
        const char * const names[8] = {
            hm->eq_armor, hm->eq_shield, hm->eq_helmet, hm->eq_gauntlet,
            hm->eq_boots, hm->eq_ring,   hm->eq_ring2,  hm->eq_neck
        };
        for (int s = 0; s < 8; s++) {
            int got_pro = 0;
            if (uids[s] != 0 && gs->invw) {
                int32_t h = arc_inv_find_uid(gs->invw, uids[s]);
                int32_t pid = (h != 0) ? arc_inv_pro_id(gs->invw, h) : 0;
                arc_map_gameplay_fields gf;
                memset(&gf, 0, sizeof gf);
                if (game_resolve_gameplay_fields(gs, pid, &gf) == ARC_FMT_OK &&
                    gf.has_armor_stats) {
                    total_ac += gf.armor_ac_adj;
                    dr[0] += gf.armor_dr_adj;
                    dr[1] += gf.armor_fr_adj;
                    dr[2] += gf.armor_er_adj;
                    dr[3] += gf.armor_pr_adj;
                    dr[4] += gf.armor_mr_adj;
                    got_pro = 1;
                }
            }
            if (!got_pro && s == 0 && names[0] && names[0][0]) {
                total_ac += game_fallback_armor_ac(names[0]);
            }
        }
    } else if (hm->eq_armor && hm->eq_armor[0]) {
        total_ac += game_fallback_armor_ac(hm->eq_armor);
    }
    if (total_ac < 0) total_ac = 0;
    hm->pc_ac = (int)total_ac;
    for (int i = 0; i < 5; i++) {
        int32_t v = dr[i];
        if (v < 0) v = 0;
        if (v > 95) v = 95;
        hm->pc_dr[i] = (int)v;
        if (out_dr) out_dr[i] = v;
    }
    for (int ai = 0; ai < 4; ai++) hm->pc_ammo_counts[ai] = 0;
    int st_v = (hm->pc_stats[0] > 0) ? hm->pc_stats[0] : 8;
    int st_bon = (st_v >= 10) ? ((st_v - 10) / 2) : -((11 - st_v) / 2);
    int dmin = 1;
    int dmax = 4 + (st_v > 8 ? (st_v - 8) : 0);
    if (gs) {
        hm->pc_prowling = (int)gs->p1_prowling;
        hm->pc_weapon_hp = (int)gs->eq_weapon_hp;
        hm->pc_weapon_max_hp = (int)gs->eq_weapon_max_hp;
        size_t icnt = hm->inv_count < GAME_INV_CAP ? hm->inv_count : GAME_INV_CAP;
        for (size_t i = 0; i < icnt; i++) {
            uint32_t uid = gs->inv_uids[i];
            int32_t h = (uid != 0 && gs->invw) ? arc_inv_find_uid(gs->invw, uid) : 0;
            int32_t qty = (h != 0) ? arc_inv_quantity(gs->invw, h) : 1;
            if (qty < 1) qty = 1;
            arc_map_gameplay_fields agf;
            memset(&agf, 0, sizeof agf);
            int bucket = -1;
            if (h != 0 && game_resolve_gameplay_fields(gs, arc_inv_pro_id(gs->invw, h), &agf) == ARC_FMT_OK &&
                agf.object_type == ARC_OBJ_TYPE_AMMO) {
                if (agf.ammo_type == 1) bucket = 0;
                else if (agf.ammo_type == 2) bucket = 1;
                else if (agf.ammo_type == 4) bucket = 2;
                else if (agf.ammo_type == 3) bucket = 3;
            }
            if (bucket < 0 && hm->inv_items[i]) {
                const char *nm = hm->inv_items[i];
                if (strstr(nm, "Arrow") || strstr(nm, "Bolt")) bucket = 0;
                else if (strstr(nm, "Bullet")) bucket = 1;
                else if (strstr(nm, "Charge") || strstr(nm, "Battery")) bucket = 2;
                else if (strstr(nm, "Fuel")) bucket = 3;
            }
            if (bucket >= 0 && bucket < 4) hm->pc_ammo_counts[bucket] += (int)qty;
        }
        if (gs->eq_weapon_uid != 0 && gs->invw) {
            int32_t wh = arc_inv_find_uid(gs->invw, gs->eq_weapon_uid);
            int32_t wpid = (wh != 0) ? arc_inv_pro_id(gs->invw, wh) : 0;
            arc_map_gameplay_fields wgf;
            memset(&wgf, 0, sizeof wgf);
            if (game_resolve_gameplay_fields(gs, wpid, &wgf) == ARC_FMT_OK &&
                wgf.has_weapon_stats && wgf.weapon_dmg_max > 0) {
                dmin = (int)wgf.weapon_dmg_min;
                dmax = (int)wgf.weapon_dmg_max;
                if (!(wgf.weapon_ammo_type > 0 || wgf.weapon_ammo_consumption > 0 || wgf.weapon_range > 2)) {
                    dmin += st_bon;
                    dmax += st_bon;
                }
                if (dmin < 1) dmin = 1;
                if (dmax < dmin) dmax = dmin;
            }
        }
    }
    hm->pc_dmg_min = dmin;
    hm->pc_dmg_max = dmax;
}

/* Local shop pricing; arc_barter_arcanum_price uses inventory item handles. */
static int32_t game_barter_buy_price(int32_t worth, int32_t mult,
                                     int haggle_rank, int reaction)
{
    if (worth < 1) worth = 1;
    if (mult <= 0) mult = 100;
    int64_t base = ((int64_t)worth * (int64_t)mult + 99) / 100;
    if (base >= INT32_MAX) return INT32_MAX;
    int32_t haggle = haggle_rank < 0 ? 0 : haggle_rank > 20 ? 20 : haggle_rank;
    int32_t react = reaction < 0 ? 0 : reaction > 100 ? 100 : reaction;
    int32_t adj = haggle * 20;
    if (adj > 350) adj = 350;
    adj += (react - 50) * 3;
    int32_t permille = 1600 - adj;
    if (permille < 1050) permille = 1050;
    if (permille > 1800) permille = 1800;
    int64_t cost = (base * permille + 999) / 1000;
    if (cost < 1) cost = 1;
    if (cost > INT32_MAX) cost = INT32_MAX;
    return (int32_t)cost;
}

#if ARCPORT_HAVE_SDL
static int32_t game_barter_sell_price(int32_t worth, int haggle_rank, int reaction)
{
    if (worth < 1) worth = 1;
    int32_t haggle = haggle_rank < 0 ? 0 : haggle_rank > 20 ? 20 : haggle_rank;
    int32_t react = reaction < 0 ? 0 : reaction > 100 ? 100 : reaction;
    int32_t adj = haggle * 20;
    if (adj > 350) adj = 350;
    adj += (react - 50) * 3;
    int32_t permille = 450 + adj;
    if (permille < 150) permille = 150;
    if (permille > 950) permille = 950;
    int64_t val = ((int64_t)worth * permille) / 1000;
    if (val < 1) val = 1;
    if (val > INT32_MAX) val = INT32_MAX;
    return (int32_t)val;
}
#endif

static uint64_t game_hud_art_hash_word(uint64_t h, uint64_t v)
{
    return (h ^ v) * UINT64_C(1099511628211);
}

static uint64_t game_hud_art_hash_name(uint64_t h, const char *name)
{
    h = game_hud_art_hash_word(h, (uintptr_t)name);
    if (name) {
        for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
            h = game_hud_art_hash_word(h, *p);
        }
    }
    return game_hud_art_hash_word(h, 0u);
}

static void game_sync_hud_item_art(arc_game_session *gs, arc_ui_hud_model *hm)
{
    if (!gs || !hm) return;
    size_t icnt = hm->inv_count > 12 ? 12 : hm->inv_count;
    size_t bcnt = hm->barter_count > ARC_UI_BARTER_ITEMS ? ARC_UI_BARTER_ITEMS : hm->barter_count;
    size_t lcnt = hm->loot_count > 6 ? 6 : hm->loot_count;
    const char *eq_names[9] = {
        hm->eq_weapon,   hm->eq_armor,    hm->eq_boots,
        hm->eq_ring,     hm->eq_ring2,    hm->eq_helmet,
        hm->eq_gauntlet, hm->eq_shield,   hm->eq_neck
    };
    uint32_t eq_uids[9] = {
        gs->eq_weapon_uid,   gs->eq_armor_uid,    gs->eq_boots_uid,
        gs->eq_ring_uid,     gs->eq_ring2_uid,    gs->eq_helmet_uid,
        gs->eq_gauntlet_uid, gs->eq_shield_uid,   gs->eq_neck_uid
    };
    /* Session-local cache key; pointer values never enter traces or saves.
     * Include string contents because the HUD also uses mutable name buffers. */
    uint64_t h = game_hud_art_hash_word(UINT64_C(14695981039346656037), (uintptr_t)hm);
    h = game_hud_art_hash_word(h, (uintptr_t)gs->invw);
    h = game_hud_art_hash_word(h, (uintptr_t)gs->protos_ref);
    h = game_hud_art_hash_word(h, hm->inv_count);
    for (size_t i = 0; i < icnt; i++) {
        h = game_hud_art_hash_word(h, gs->inv_uids[i]);
        h = game_hud_art_hash_name(h, hm->inv_items[i]);
        if (gs->invw && gs->inv_uids[i] != 0) {
            int32_t item_h = arc_inv_find_uid(gs->invw, gs->inv_uids[i]);
            h = game_hud_art_hash_word(h, (uint32_t)item_h);
            h = game_hud_art_hash_word(h, (uint32_t)(item_h ? arc_inv_pro_id(gs->invw, item_h) : 0));
            h = game_hud_art_hash_word(h, (uint32_t)(item_h ? arc_inv_quantity(gs->invw, item_h) : 0));
            h = game_hud_art_hash_word(h, (uint32_t)(item_h ? arc_inv_weight(gs->invw, item_h) : 0));
        }
    }
    h = game_hud_art_hash_word(h, (uint32_t)hm->pc_ac);
    h = game_hud_art_hash_word(h, (uint32_t)hm->pc_cur_wt);
    h = game_hud_art_hash_word(h, (uint32_t)hm->pc_stats[0]);
    for (size_t i = 0; i < 9; i++) {
        h = game_hud_art_hash_word(h, eq_uids[i]);
        h = game_hud_art_hash_name(h, eq_names[i]);
        if (gs->invw && eq_uids[i] != 0) {
            int32_t item_h = arc_inv_find_uid(gs->invw, eq_uids[i]);
            h = game_hud_art_hash_word(h, (uint32_t)item_h);
            h = game_hud_art_hash_word(h, (uint32_t)(item_h ? arc_inv_pro_id(gs->invw, item_h) : 0));
        }
    }
    h = game_hud_art_hash_word(h, hm->barter_count);
    for (size_t i = 0; i < bcnt; i++) h = game_hud_art_hash_word(h, gs->bar_uids[i]);
    h = game_hud_art_hash_word(h, hm->loot_count);
    for (size_t i = 0; i < lcnt; i++) h = game_hud_art_hash_word(h, gs->loot_uids[i]);
    if (gs->hud_art_synced && gs->hud_art_hash == h) return;

    int total_wt = 0;
    for (size_t i = 0; i < 12; i++) {
        if (i < icnt && gs->inv_uids[i] != 0) {
            hm->inv_art[i] = game_resolve_uid_item_art(gs, gs->inv_uids[i], 0);
            int wt = -1;
            if (gs->invw) {
                int32_t h = arc_inv_find_uid(gs->invw, gs->inv_uids[i]);
                int32_t pid = (h != 0) ? arc_inv_pro_id(gs->invw, h) : 0;
                arc_map_gameplay_fields gf;
                memset(&gf, 0, sizeof gf);
                if (game_resolve_gameplay_fields(gs, pid, &gf) == ARC_FMT_OK &&
                    gf.has_weight && gf.item_weight > 0) {
                    wt = gf.item_weight;
                }
            }
            if (wt < 0) wt = game_fallback_item_weight(hm->inv_items[i]);
            total_wt += wt;
        } else {
            hm->inv_art[i] = (arc_ui_art_slice){ NULL, 0, 0 };
            if (i < icnt && hm->inv_items[i]) {
                total_wt += game_fallback_item_weight(hm->inv_items[i]);
            }
        }
    }
    hm->pc_cur_wt = total_wt;
    game_recalc_pc_equipment_stats(gs, hm, NULL);
    for (size_t i = 0; i < ARC_UI_BARTER_ITEMS; i++) {
        if (i < bcnt && gs->bar_uids[i] != 0) {
            hm->barter_art[i] = game_resolve_uid_item_art(gs, gs->bar_uids[i], 0);
        } else {
            hm->barter_art[i] = (arc_ui_art_slice){ NULL, 0, 0 };
        }
    }
    for (size_t i = 0; i < 6; i++) {
        if (i < lcnt && gs->loot_uids[i] != 0) {
            hm->loot_art[i] = game_resolve_uid_item_art(gs, gs->loot_uids[i], 0);
        } else {
            hm->loot_art[i] = (arc_ui_art_slice){ NULL, 0, 0 };
        }
    }

    arc_ui_art_slice *eq_arts[9] = {
        &hm->eq_weapon_art,   &hm->eq_armor_art,    &hm->eq_boots_art,
        &hm->eq_ring_art,     &hm->eq_ring2_art,    &hm->eq_helmet_art,
        &hm->eq_gauntlet_art, &hm->eq_shield_art,   &hm->eq_neck_art
    };
    for (int e = 0; e < 9; e++) {
        *eq_arts[e] = (arc_ui_art_slice){ NULL, 0, 0 };
        if (!eq_names[e] || !eq_names[e][0]) continue;
        uint32_t uid = eq_uids[e];
        if (uid == 0) {
            for (size_t i = 0; i < icnt; i++) {
                if (gs->inv_uids[i] != 0 &&
                    (hm->inv_items[i] == eq_names[e] ||
                     (hm->inv_items[i] && strcmp(hm->inv_items[i], eq_names[e]) == 0))) {
                    uid = gs->inv_uids[i];
                    break;
                }
            }
        }
        if (uid != 0) {
            *eq_arts[e] = game_resolve_uid_item_art(gs, uid, 1);
        }
    }
    gs->hud_art_hash = h;
    gs->hud_art_synced = 1;
}

static const arc_ui_art_slice *game_shop_item_slice(const arc_game_session *gs,
                                                    const char *name)
{
    if (!gs || !name || !name[0]) return NULL;
    const arc_ui_hud_skin *sk = &gs->skin;
    if (strstr(name, "Ring"))                          return &sk->item_ring;
    if (strstr(name, "Coat") || strstr(name, "Suit"))  return &sk->item_coat;
    if (strstr(name, "Jacket"))                        return sk->item_jacket.px ? &sk->item_jacket : &sk->item_leather;
    if (strstr(name, "Rapier") || strstr(name, "Sword")) return &sk->item_sword;
    if (strstr(name, "Revolv") || strstr(name, "Pistol")) return &sk->item_pistol;
    if (strstr(name, "Bullet"))                        return sk->item_bullet.px ? &sk->item_bullet : &sk->item_pistol;
    if (strstr(name, "Boot"))                          return &sk->item_boots;
    if (strstr(name, "Salve"))                         return &sk->item_salve;
    if (strstr(name, "Restor"))                        return &sk->item_restorer;
    if (strstr(name, "Lock"))                          return sk->item_lockpicks.px ? &sk->item_lockpicks : &sk->item_dagger;
    return &sk->item_note;
}

static void game_pack_shop_catalog_rects(const arc_game_session *gs, int x_off, int py,
                                         arc_rect out_rects[8],
                                         const arc_ui_art_slice *out_slices[8])
{
    static const arc_ui_art_slice k_unit = { NULL, 32, 32 };
    const arc_ui_art_slice *in_slices[8];
    for (int i = 0; i < 8; i++) {
        const arc_ui_art_slice *sl = game_shop_item_slice(gs, k_shop_catalog[i].name);
        out_slices[i] = sl;
        in_slices[i]  = (sl && sl->w > 0 && sl->h > 0) ? sl : &k_unit;
    }
    arc_ui_hud_pack_grid_rects(in_slices, 8, 9, 6, x_off + 18, py + 174, 0, out_rects);
}

/* Drop loot-view slot `idx` (the world-level removal already happened). */
static void game_loot_view_remove_at(arc_game_session *gs, arc_ui_hud_model *hm,
                                     size_t idx)
{
    if (!gs || !hm || idx >= hm->loot_count) return;
    for (size_t j = idx; j + 1 < hm->loot_count; j++) {
        memcpy(gs->loot_bufs[j], gs->loot_bufs[j + 1], sizeof gs->loot_bufs[j]);
        hm->loot_items[j] = gs->loot_bufs[j];
        gs->loot_uids[j] = gs->loot_uids[j + 1];
    }
    hm->loot_count--;
    if (hm->loot_cursor >= (int)hm->loot_count && hm->loot_cursor > 0)
        hm->loot_cursor--;
}

/* Drop `uid` from the loot VIEW (world-level removal already happened). */
static void game_loot_view_remove_uid(arc_game_session *gs, arc_ui_hud_model *hm,
                                      uint32_t uid)
{
    if (!gs || !hm || uid == 0) return;
    for (size_t i = 0; i < hm->loot_count && i < GAME_LOOT_CAP; i++) {
        if (gs->loot_uids[i] == uid) {
            game_loot_view_remove_at(gs, hm, i);
            return;
        }
    }
}

static void game_populate_barter_from_invensource(arc_game_session *gs,
                                                  arc_ui_hud_model *hm,
                                                  int32_t inven_source_id,
                                                  int32_t price_mult_pct)
{
    if (!gs || !hm) return;
    if (inven_source_id <= 0 || gs->invensources.count == 0) {
        hm->barter_count = 0;
        return;
    }
    const arc_invensource_def *def = arc_invensource_find(&gs->invensources, inven_source_id);
    /* gate round-7 P2: the barter surface carries REAL vendor instances —
     * every slot is a spawned item (uid + actual InvenSource .pro id) in the
     * vendor holder, so purchases transfer the true prototype id instead of
     * a synthetic catalog fallback. */
    if (!game_items_world_init(gs)) {
        hm->barter_count = 0;
        return;
    }
    game_items_clear_holder(gs, gs->inv_bar_h, gs->bar_uids,
                            sizeof gs->bar_uids / sizeof gs->bar_uids[0]);
    if (!def) {
        hm->barter_count = 0;
        return;
    }
    arc_inv_rng rng;
    arc_inv_rng_seed(&rng, (uint32_t)((uint32_t)inven_source_id * 2654435761u) ^ 0xA2C40107u);
    int32_t rolled_gold = arc_invensource_roll_gold(def, &rng);
    if (rolled_gold > 0) {
        hm->barter_merchant_gold = rolled_gold;
    }
    int32_t mult = (price_mult_pct > 0) ? price_mult_pct : 100;
    int haggle = hm->pc_skill_ranks[9];
    int react = gs->dlg_reaction;
    size_t out_n = 0;
    int32_t seen_protos[ARC_UI_BARTER_ITEMS];
    for (int pass = 0; pass < 2 && out_n == 0; pass++) {
        for (size_t i = 0; i < def->item_count &&
             out_n < ARC_UI_BARTER_ITEMS - GAME_BAR_COMPONENT_RESERVE; i++) {
            const arc_invensource_item *it = &def->items[i];
            if (pass == 0 && arc_inv_rng_range(&rng, 1, 100) > it->chance) {
                continue;
            }
            if (it->proto_id > 0) {
                int dup_proto = 0;
                for (size_t s = 0; s < out_n; s++) {
                    if (seen_protos[s] == it->proto_id) { dup_proto = 1; break; }
                }
                if (dup_proto) continue;
            }
            if (gs->item_mes && arc_mes_lookup(gs->item_mes, it->desc_enum) != NULL) {
                copy_mes_str(gs->item_mes, it->desc_enum, gs->barter_bufs[out_n],
                             sizeof gs->barter_bufs[out_n], "Arcanum Merchandise");
            } else {
                copy_obj_name_str(gs, it->desc_enum, gs->barter_bufs[out_n],
                                  sizeof gs->barter_bufs[out_n], "Arcanum Merchandise");
            }
            int dup_name = 0;
            for (size_t s = 0; s < out_n; s++) {
                if (strcmp(gs->barter_bufs[s], gs->barter_bufs[out_n]) == 0) {
                    dup_name = 1;
                    break;
                }
            }
            if (dup_name) continue;
            int32_t worth = 25;
            if (gs->protos_ref && it->proto_id > 0) {
                arc_map_gameplay_fields gf;
                if (arc_map_resolve_pro_gameplay(gs->protos_ref, it->proto_id, &gf) == ARC_FMT_OK &&
                    gf.has_worth && gf.item_worth > 0) {
                    worth = gf.item_worth;
                }
            }
            /* gate round-7 P2: spawn the vendor instance FIRST (real .pro id
             * from InvenSource data); a failed spawn leaves the slot empty
             * (no uid-0 entry, no catalog-id fallback). */
            uint32_t buid = game_item_spawn(gs, GAME_ITEMS_BAR,
                                            it->proto_id > 0 ? (int32_t)it->proto_id
                                                             : GAME_PRO_CATALOG_BASE - (int32_t)out_n);
            if (buid == 0) continue;
            seen_protos[out_n] = it->proto_id;
            gs->bar_uids[out_n] = buid;
            int32_t cost = game_barter_buy_price(worth, mult, haggle, react);
            hm->barter_items[out_n] = gs->barter_bufs[out_n];
            hm->barter_costs[out_n] = cost;
            out_n++;
        }
    }
    /* ARC-10: crafting components are ordinary vendor merchandise. The
     * reserved tail slots ALWAYS carry a rotating component selection
     * (deterministic per vendor via the restock rng), and any further
     * free slots are filled with the remaining components in the same
     * rotated order — so recipes are satisfiable by buying components and
     * the bought instances transfer into the pack like any other item. */
    {
        int32_t cproto[GAME_SCHEMATIC_COUNT * 2];
        const char *cname[GAME_SCHEMATIC_COUNT * 2];
        int ccost[GAME_SCHEMATIC_COUNT * 2];
        int cn = 0;
        for (int si = 0; si < GAME_SCHEMATIC_COUNT; si++) {
            const game_schematic_def *sd = &arc_main_game_schematics[si];
            for (int half = 0; half < 2; half++) {
                int32_t proto = half == 0 ? sd->ingredient_a : sd->ingredient_b;
                const char *name = half == 0 ? sd->ing_a_name : sd->ing_b_name;
                int dup = 0;
                for (int k = 0; k < cn; k++) {
                    if (cproto[k] == proto) { dup = 1; break; }
                }
                if (dup) continue;
                cproto[cn] = proto;
                cname[cn] = name;
                ccost[cn] = 10 + 10 * si;
                cn++;
            }
        }
        /* Deterministic Fisher-Yates over the deduped components: vendors
         * with different InvenSource ids stock different pairs, free slots
         * continue the same rotated order. */
        for (int i = cn - 1; i > 0; i--) {
            int j = arc_inv_rng_range(&rng, 0, i);
            int32_t tp = cproto[i]; cproto[i] = cproto[j]; cproto[j] = tp;
            const char *tn = cname[i]; cname[i] = cname[j]; cname[j] = tn;
            int tc = ccost[i]; ccost[i] = ccost[j]; ccost[j] = tc;
        }
        for (int k = 0; k < cn && out_n < ARC_UI_BARTER_ITEMS; k++) {
            uint32_t buid = game_item_spawn(gs, GAME_ITEMS_BAR, cproto[k]);
            if (buid == 0) continue;
            gs->bar_uids[out_n] = buid;
            snprintf(gs->barter_bufs[out_n], sizeof gs->barter_bufs[0], "%s", cname[k]);
            hm->barter_items[out_n] = gs->barter_bufs[out_n];
            hm->barter_costs[out_n] = game_barter_buy_price(ccost[k], 100, haggle, react);
            out_n++;
        }
    }
    hm->barter_count = out_n;
    if (hm->barter_cursor < 0 || (out_n > 0 && hm->barter_cursor >= (int)out_n)) {
        hm->barter_cursor = 0;
    }
}

/* ---- ARC-26 (audit #13 rest): VFS sound-rule caches + voice sourcing ----
 * Style of the ARC-21/22 rule loaders: the rule files are read ONCE per
 * process through the VFS; every absent/malformed table fails closed onto
 * the ARC-15 stand-ins. Nothing here prints paths (LEGAL §4). */
static char s_snd_music_text[ARC_SFX_RULES_TEXT_MAX];
static size_t s_snd_music_len;
static char s_snd_voice_text[ARC_SFX_RULES_TEXT_MAX];
static size_t s_snd_voice_len;
static int s_snd_rules_ready = 0;
static int32_t s_voice_last_dlg = -1;
static int32_t s_voice_last_entry = -1;

/* Non-owning check: is a voice line still sounding on the bus? (public
 * slot table — a pending line must be re-attempted, never dropped.) */
static int game_voice_busy(const arc_game_session *gs)
{
    /* hook r3/P1: the bus MANAGES ARC_MIX_MAX_VOICES-1 slots (the host
     * reserves one mixer voice for music) — only walk the managed range. */
    for (int i = 0; i < ARC_MIX_MAX_VOICES - 1; i++) {
        if (gs->sfx.slots[i].frames_left > 0 &&
            gs->sfx.slots[i].samp == &gs->sfx.voice_line) return 1;
    }
    return 0;
}

static void game_sfx_ensure(arc_game_session *gs); /* fwd (defined below) */
static void game_audio_lock(arc_game_session *gs);
static void game_audio_unlock(arc_game_session *gs);
static void game_audio_flush(arc_game_session *gs);

/* Play the voice line for dialogue entry `entry_num` when `rules\voice.mes`
 * maps it to a VFS WAV. ARC-34 (audit #13 rest): entry numbers are only
 * unique WITHIN a dialogue — the rule key is the (dlg_num, entry_num)
 * composite from arc_sfx_voice_key(), so identical line numbers of
 * different dialogs no longer select the same recording. Fail-closed
 * SILENT when unmapped / unrepresentable / missing / undecodable — the
 * ARC-15 VOICE synth stand-in is removed (audit #13). Dedups HUD re-syncs
 * of the same line (statics: the HUD is single-instance; a new session
 * starts a new dialogue anyway). */
static void game_dialog_voice(arc_game_session *gs, int32_t dlg_num,
                              int32_t entry_num)
{
    if (!gs || entry_num < 0) return;
    if (dlg_num == s_voice_last_dlg && entry_num == s_voice_last_entry) return;
    /* ARC-34: address the table per dialog; an unrepresentable pair
     * (entry >= stride / dlg overflow) is unmapped: silent, marked done. */
    int32_t vkey = 0;
    if (!arc_sfx_voice_key(dlg_num, entry_num, &vkey)) {
        s_voice_last_dlg = dlg_num;
        s_voice_last_entry = entry_num;
        return;
    }
    if (!s_snd_rules_ready || s_snd_voice_len == 0 || !gs->vfs_borrowed) {
        /* no rule table / no vfs: mark so this line never rescans */
        s_voice_last_dlg = dlg_num;
        s_voice_last_entry = entry_num;
        return;
    }
    arc_sfx_rule vr[ARC_SFX_RULES_MAX];
    int n = arc_sfx_rules_parse(s_snd_voice_text, s_snd_voice_len, vr,
                                ARC_SFX_RULES_MAX);
    for (int i = 0; i < n; i++) {
        if (vr[i].key != vkey) continue;
        if (game_voice_busy(gs)) {
            /* Interrupt the previous line immediately when the player
             * advances dialogue so the new line plays right away. */
            game_audio_lock(gs);
            arc_sfx_voice_stop(&gs->sfx);
            game_audio_flush(gs);
            game_audio_unlock(gs);
        }
        size_t len = 0;
        void *raw = arc_vfs_read(gs->vfs_borrowed, vr[i].path, &len, NULL, 0);
        int stored = 0;
        if (raw) {
            game_audio_lock(gs);
            stored = (arc_sfx_voice_load(&gs->sfx, raw, len) == 0);
            if (stored) {
                game_sfx_ensure(gs);
                (void)arc_sfx_bus_fire(&gs->sfx, ARC_SFX_VOICE, entry_num);
            }
            game_audio_unlock(gs);
        }
        free(raw);
        /* played, absent or undecodable: this line is DONE either way —
         * an undecodable file would never play, so retrying it forever is
         * the r2 bug; staying silent is the documented fail-closed path. */
        s_voice_last_dlg = dlg_num;
        s_voice_last_entry = entry_num;
        return; /* at most one mapping per entry */
    }
    s_voice_last_dlg = dlg_num;               /* unmapped: silent, dedup   */
    s_voice_last_entry = entry_num;
}

static char s_snd_sounds_text[ARC_SFX_RULES_TEXT_MAX];
static size_t s_snd_sounds_len;

/* Per-session VFS rule load (called from game_session_init, which owns the
 * vfs). The rule TEXTS are read once per process (they never change
 * mid-run); the sample BANK is rebuilt for EVERY session — hook r1: a
 * global ready-guard would leave every session after a game_session_free
 * (which releases the bank) without samples. */
static void game_snd_rules_init(arc_game_session *gs, arc_vfs *v)
{
    if (!gs || !v) return;
    /* hook r2: the voice dedup statics are process-wide — reset them per
     * session so a new session's first line (even one already shown in a
     * previous session) is not suppressed. */
    s_voice_last_dlg = -1;
    s_voice_last_entry = -1;
    if (!s_snd_rules_ready) {
        s_snd_rules_ready = 1;
        size_t mlen = 0;
        void *mraw = arc_vfs_read(v, "rules\\music.mes", &mlen, NULL, 0);
        if (mraw && mlen > 0 && mlen < sizeof s_snd_music_text) {
            memcpy(s_snd_music_text, mraw, mlen);
            s_snd_music_len = mlen;
        }
        free(mraw);

        size_t vlen = 0;
        void *vraw = arc_vfs_read(v, "rules\\voice.mes", &vlen, NULL, 0);
        if (vraw && vlen > 0 && vlen < sizeof s_snd_voice_text) {
            memcpy(s_snd_voice_text, vraw, vlen);
            s_snd_voice_len = vlen;
        }
        free(vraw);

        size_t slen = 0;
        void *sraw = arc_vfs_read(v, "rules\\sounds.mes", &slen, NULL, 0);
        if (sraw && slen > 0 && slen < sizeof s_snd_sounds_text) {
            memcpy(s_snd_sounds_text, sraw, slen);
            s_snd_sounds_len = slen;
        }
        free(sraw);
    }

    /* The bus must exist before samples are stored (mixer-rate resample);
     * game_sfx_ensure also applies the cached music table (ARC-26). */
    game_sfx_ensure(gs);

    arc_sfx_rule srules[ARC_SFX_RULES_MAX];
    int n = s_snd_sounds_len
          ? arc_sfx_rules_parse(s_snd_sounds_text, s_snd_sounds_len, srules,
                                ARC_SFX_RULES_MAX) : -1;
    for (int i = 0; i < n; i++) {
        size_t wav_len = 0;
        void *wav = arc_vfs_read(v, srules[i].path, &wav_len, NULL, 0);
        if (!wav) continue; /* fail-closed: synth stand-in stays */
        (void)arc_sfx_sample_store(&gs->sfx, srules[i].key, wav, wav_len);
        free(wav);
    }
}

static void game_sync_dlg_npc_card(arc_game_session *gs, arc_ui_hud_model *hm, int can_barter)
{
    int32_t rkey = (gs->dlg_reaction >= 85) ? 0
                 : ((gs->dlg_reaction >= 71) ? 1
                 : ((gs->dlg_reaction >= 56) ? 2
                 : ((gs->dlg_reaction >= 41) ? 3
                 : ((gs->dlg_reaction >= 26) ? 4
                 : ((gs->dlg_reaction >= 11) ? 5 : 6)))));
    static const char * const k_react_fb[7] = {
        "Love", "Amiable", "Courteous", "Neutral", "Suspicious", "Dislike", "Hatred"
    };
    copy_mes_str(gs->reaction_mes, rkey, gs->dlg_react_label_buf,
                 sizeof gs->dlg_react_label_buf, k_react_fb[rkey]);
    const char *known_name = gs->active_dlg_npc_name[0] ? gs->active_dlg_npc_name : "Townsperson";
    hm->dlg_npc_name = (gs->active_dlg_known_at_open || !gs->active_dlg_unknown_name[0])
                           ? known_name : gs->active_dlg_unknown_name;
    hm->dlg_npc_reaction = gs->dlg_reaction;
    hm->dlg_npc_reaction_label = gs->dlg_react_label_buf;
    hm->dlg_npc_level = (gs->active_dlg_npc_level > 0) ? gs->active_dlg_npc_level : 1;
    hm->dlg_npc_hp_pct = (gs->active_dlg_npc_hp_pct > 0) ? gs->active_dlg_npc_hp_pct : 100;
    hm->dlg_npc_ft_pct = (gs->active_dlg_npc_ft_pct > 0) ? gs->active_dlg_npc_ft_pct : 100;
    gs->active_dlg_can_barter = can_barter;
    hm->dlg_can_barter = can_barter;
    if (!hm->dlg_npc_is_portrait && gs->active_dlg_script_id != 1324) {
        hm->dlg_npc_icon = (can_barter && gs->skin.npc_tech_icon.px)
                               ? gs->skin.npc_tech_icon
                               : (gs->skin.npc_human_icon.px ? gs->skin.npc_human_icon
                                                             : gs->skin.merchant_portrait);
    }
}

static void game_sync_dlg_to_hud(arc_game_session *gs, arc_ui_hud *hud, arc_ui_hud_model *hm)
{
    if (!gs || !hud || !hm) return;
    static char s_npc_line[512];
    static char s_replies[6][256];
    static const arc_dlg_entry *s_last_npc = NULL;

    const arc_dlg_runner *dr = &gs->camp.dlg_runner;
    int barter_pending = (dr->subui == ARC_DLGRUN_SUBUI_BARTER || gs->camp.barter_active);
    if (!barter_pending && (!dr->active || !dr->npc)) {
        s_last_npc = NULL;
        hm->dlg_npc_scroll = 0;
        /* ARC-26 hook r3/P2: the dialogue ENDED — clear the voice dedup so
         * a repeated entry (player re-opens the same dialogue) plays its
         * voice line again instead of staying muted forever. */
        s_voice_last_dlg = -1;
        s_voice_last_entry = -1;
        hud->story_mode = ARC_HUD_STORY_NONE;
        hm->story_mode  = ARC_HUD_STORY_NONE;
        (void)arc_ui_close_story_ui(&hud->layout, ARC_COOP_OWNER_P1);
        hm->npc_text    = NULL;
        hm->reply_count = 0;
        hm->dlg_can_barter = 0;
        hm->dlg_npc_name = NULL;
        hm->dlg_npc_screen_x = 0;
        hm->dlg_npc_screen_y = 0;
        memset(&hm->dlg_npc_icon, 0, sizeof hm->dlg_npc_icon);
        hm->dlg_npc_is_portrait = 0;
        gs->active_dlg_can_barter = 0;
        gs->active_dlg_shop_inven = 0;
        gs->active_dlg_mob_idx = -1;
        if (hm->status_line && strncmp(hm->status_line, "Speaking with ", 14) == 0) {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "%s - Click NPCs/corpses or press E to interact.",
                     (hm->location_name && hm->location_name[0]) ? hm->location_name : "Arcanum");
            hm->status_line = gs->status_buf;
        }
        game_sync_hud_quests(gs, hm);
        return;
    }

    if (dr->npc != s_last_npc) {
        s_last_npc = dr->npc;
        hm->dlg_npc_scroll = 0;
    }

    if (barter_pending) {
        (void)arc_ui_open_story_ui(&hud->layout, ARC_COOP_OWNER_P1, ARC_COOP_CAT_STORY_BARTER);
        hud->story_mode = ARC_HUD_STORY_DIALOGUE;
        hm->story_mode  = ARC_HUD_STORY_DIALOGUE;
        hm->npc_text    = NULL;
        hm->reply_count = 0;
        game_sync_dlg_npc_card(gs, hm, 1);
        int32_t src_inv = (gs->active_dlg_shop_inven > 0)
                              ? gs->active_dlg_shop_inven
                              : ((gs->active_dlg_inven_source > 0) ? gs->active_dlg_inven_source : 1);
        if (gs->active_dlg_npc_name[0]) {
            hm->barter_merchant_name = gs->active_dlg_npc_name;
        }
        game_populate_barter_from_invensource(gs, hm, src_inv, gs->active_dlg_price_mult);
        hm->barter_open = 1;
        game_sync_hud_quests(gs, hm);
        return;
    }

    (void)arc_ui_open_story_ui(&hud->layout, ARC_COOP_OWNER_P1, ARC_COOP_CAT_DIALOGUE);
    hud->story_mode  = ARC_HUD_STORY_DIALOGUE;
    hm->story_mode   = ARC_HUD_STORY_DIALOGUE;
    hm->reply_cursor = dr->selected;

    {
        int is_female = (gs->custom_mode ? gs->custom_race : gs->char_idx) >= 8;
        const char *npc_src = dr->npc->str;
        size_t npc_len = dr->npc->str_len;
        if (is_female && dr->npc->gender_str && dr->npc->gender_str_len > 0) {
            npc_src = dr->npc->gender_str;
            npc_len = dr->npc->gender_str_len;
        }
        expand_dlg_macros(gs, hm, npc_src, npc_len, dr->npc->num, 0, s_npc_line, sizeof s_npc_line);
    }
    hm->npc_text = s_npc_line;
    /* ARC-26: VFS voice line for the shown entry (silent without mapping). */
    game_dialog_voice(gs, dr->dlg_num, dr->npc->num);

    int has_b_reply = 0;
    int rc = (int)dr->offered_count;
    if (rc > 6) rc = 6;
    hm->reply_count = (size_t)rc;
    for (int i = 0; i < rc; i++) {
        const char *rs = dr->offered[i]->str;
        size_t rlen = dr->offered[i]->str_len;
        size_t si = 0;
        while (rs && si < rlen && (rs[si] == ' ' || rs[si] == '\t' || rs[si] == '{')) {
            si++;
        }
        if (rs && si + 1 < rlen && (rs[si] == 'B' || rs[si] == 'b') && rs[si + 1] == ':') {
            has_b_reply = 1;
        }
        expand_dlg_macros(gs, hm, rs, rlen, dr->npc->num, 1, s_replies[i], sizeof s_replies[i]);
        hm->replies[i] = s_replies[i];
    }
    game_sync_dlg_npc_card(gs, hm, (gs->active_dlg_shop_inven > 0) || has_b_reply);
    game_sync_hud_quests(gs, hm);
}

#if ARCPORT_HAVE_SDL
static void game_close_barter_modal(arc_game_session *gs, arc_ui_hud *hud, arc_ui_hud_model *hm)
{
    if (!hm) return;
    hm->barter_open = 0;
    if (gs && hud &&
        (gs->camp.dlg_runner.subui == ARC_DLGRUN_SUBUI_BARTER || gs->camp.barter_active)) {
        (void)arc_campaign_dlg_close_subui(&gs->camp, ARC_DLGRUN_P1);
        game_sync_dlg_to_hud(gs, hud, hm);
    }
}
#endif

static void game_open_virgil_dialogue(arc_game_session *gs, arc_ui_hud *hud, arc_ui_hud_model *hm)
{
    if (!gs || !gs->virgil_dlg || !hud || !hm) return;
    gs->active_dlg_mob_idx = -1;
    gs->active_dlg_inven_source = 0;
    gs->active_dlg_shop_inven = 0;
    gs->active_dlg_price_mult = 100;
    gs->active_dlg_npc_level = (hm->pc_level > 0) ? hm->pc_level : 1;
    gs->active_dlg_npc_hp_pct = (hm->p2_max_hp > 0) ? ((hm->p2_hp * 100) / hm->p2_max_hp) : 100;
    if (gs->active_dlg_npc_hp_pct < 0) gs->active_dlg_npc_hp_pct = 0;
    if (gs->active_dlg_npc_hp_pct > 100) gs->active_dlg_npc_hp_pct = 100;
    gs->active_dlg_npc_ft_pct = 100;
    gs->active_dlg_class_off = 350;
    gs->active_dlg_npc_tx = gs->rms_ref ? gs->rms_ref->rms.scene.coop.p2x : 0;
    gs->active_dlg_npc_ty = gs->rms_ref ? gs->rms_ref->rms.scene.coop.p2y : 0;
    gs->skin.merchant_portrait = gs->art_virgil_port;
    gs->active_dlg_known_at_open = 1;
    gs->active_dlg_unknown_name[0] = '\0';
    hm->dlg_npc_icon = gs->art_virgil_port;
    hm->dlg_npc_is_portrait = 1;
    snprintf(gs->active_dlg_npc_name, sizeof gs->active_dlg_npc_name, "%s", "Virgil");
    arc_dlg_pc pc;
    pc.pc_int = hm->pc_stats[4] > 0 ? hm->pc_stats[4] : k_pregen_specs[gs->char_idx].stats[4];
    if (pc.pc_int < 1) pc.pc_int = 8;
    int idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
    pc.pc_gender = (idx >= 8) ? ARC_DLGRUN_GENDER_FEMALE : ARC_DLGRUN_GENDER_MALE;
    pc.pc_is_female = (pc.pc_gender == ARC_DLGRUN_GENDER_FEMALE);

    gs->active_dlg_script_id = 1324;
    int start_line = gs->virgil_joined ? 385 : (gs->virgil_met ? 235 : 1);
    if (arc_dlg_find(gs->virgil_dlg, start_line) == NULL) {
        start_line = 1;
    }
    if (arc_campaign_dlg_open(&gs->camp, ARC_DLGRUN_P1, gs->virgil_dlg,
                              start_line, 1, 2, &pc) == ARC_CAMPAIGN_OK) {
        gs->virgil_met = 1;
        gs->camp.dlg_runner.dlg_num = 1324;
        game_sync_dlg_to_hud(gs, hud, hm);
        hm->status_line = "Speaking with Virgil (1-6 / D-Pad + A / Click to reply, ESC to end)";
    }
}

#if ARCPORT_HAVE_SDL
static int game_open_mob_dialogue(arc_game_session *gs, arc_ui_hud *hud,
                                  arc_ui_hud_model *hm, int32_t script_id,
                                  const char *npc_name)
{
    if (!gs || !hud || !hm || script_id <= 0) return 0;
    if (script_id == 1324) {
        game_open_virgil_dialogue(gs, hud, hm);
        return 1;
    }

    gs->active_dlg_script_id = script_id;
    gs->active_dlg_known_at_open = game_npc_has_met(gs, script_id);
    copy_obj_name_str(gs, 17082, gs->active_dlg_unknown_name,
                      sizeof gs->active_dlg_unknown_name, "Human Villager");
    hm->dlg_npc_is_portrait = 0;
    hm->dlg_npc_icon = (gs->active_dlg_shop_inven > 0 && gs->skin.npc_tech_icon.px)
                           ? gs->skin.npc_tech_icon
                           : (gs->skin.npc_human_icon.px ? gs->skin.npc_human_icon
                                                         : gs->skin.merchant_portrait);
    snprintf(gs->active_dlg_npc_name, sizeof gs->active_dlg_npc_name, "%s",
             (npc_name && npc_name[0]) ? npc_name : "Merchant");
    arc_dlg_pc pc;
    pc.pc_int = hm->pc_stats[4] > 0 ? hm->pc_stats[4] : 10;
    int idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
    pc.pc_gender = (idx >= 8) ? ARC_DLGRUN_GENDER_FEMALE : ARC_DLGRUN_GENDER_MALE;
    pc.pc_is_female = (pc.pc_gender == ARC_DLGRUN_GENDER_FEMALE);
    gs->camp.dlg_bridge.pc = pc;

    /* 1. Try firing the authentic .scr dialog script attachment (SAP_DIALOG = 9) */
    if (gs->scr_store) {
        arc_cache_entry *sce = NULL;
        if (arc_scr_store_fetch(gs->scr_store, script_id, &sce) == ARC_SCRVFS_OK && sce) {
            const arc_scr *scr = arc_scr_store_script(sce);
            if (scr) {
                arc_vm_result vm_res;
                (void)arc_campaign_fire_script(&gs->camp, scr, 1, script_id, 9 /* SAP_DIALOG */, &vm_res);
            }
            arc_scr_store_release(gs->scr_store, sce);
            if (gs->camp.dlg_runner.active ||
                gs->camp.dlg_runner.subui == ARC_DLGRUN_SUBUI_BARTER ||
                gs->camp.barter_active) {
                if (!gs->camp.dlg_runner.dlg_num) {
                    gs->camp.dlg_runner.dlg_num = script_id;
                }
                game_sync_dlg_to_hud(gs, hud, hm);
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Speaking with %s (1-6 / D-Pad + A / Click to reply)",
                         npc_name ? npc_name : "Townsperson");
                hm->status_line = gs->status_buf;
                return 1;
            }
        }
    }

    /* 2. Directly open the matching .dlg file from dlg_store if present */
    if (gs->dlg_store) {
        if (gs->active_dlg_entry) {
            arc_dlg_store_release(gs->dlg_store, gs->active_dlg_entry);
            gs->active_dlg_entry = NULL;
        }
        arc_cache_entry *dce = NULL;
        if (arc_dlg_store_fetch(gs->dlg_store, script_id, &dce) == ARC_SCRVFS_OK && dce) {
            const arc_dlg *d = arc_dlg_store_dialog(dce);
            if (d) {
                int start_line = 1;
                if (arc_dlg_find(d, start_line) == NULL && arc_dlg_count(d) > 0) {
                    const arc_dlg_entry *e0 = arc_dlg_at(d, 0);
                    if (e0) start_line = e0->num;
                }
                if (arc_campaign_dlg_open(&gs->camp, ARC_DLGRUN_P1, d,
                                          start_line, 1, script_id, &pc) == ARC_CAMPAIGN_OK) {
                    gs->active_dlg_entry = dce;
                    gs->camp.dlg_runner.dlg_num = script_id;
                    game_sync_dlg_to_hud(gs, hud, hm);
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Speaking with %s (1-6 / D-Pad + A / Click to reply)",
                             npc_name ? npc_name : "Townsperson");
                    hm->status_line = gs->status_buf;
                    return 1;
                }
            }
            arc_dlg_store_release(gs->dlg_store, dce);
        }
    }
    return 0;
}
#endif

/* ARC-02 (audit #9): the ONE progression rules set — cumulative XP ladder
 * and derived HP/fatigue pools. Clean-room derivation (docs/spec facts only,
 * no game data): see src/game/progression.c. Read-only after init; kept as
 * data so measured Rules numbers can replace the defaults without touching
 * call sites (T-UAP-6: caps/curves are Rules data, the engine bakes none). */
static const arc_prog_rules *game_prog_rules(void)
{
    static arc_prog_rules r;
    static int inited = 0;
    if (!inited) {
        arc_prog_rules_init(&r);
        r.hp_base           = 14;
        r.fatigue_base      = 14;
        r.hp_per_level      = 4;
        r.fatigue_per_level = 4;
        r.bonus_cp_every    = 5;
        inited = 1;
    }
    return &r;
}

static const arc_prog_rules *game_prog_rules_for(const arc_game_session *gs)
{
    if (gs && gs->prog_rules.hp_base > 0) return &gs->prog_rules;
    return game_prog_rules();
}

static void game_sync_progression_hud(arc_game_session *gs, arc_ui_hud_model *hm)
{
    if (!hm) return;
    arc_prog_rules pr_eff = *game_prog_rules_for(gs);
    if (gs) {
        pr_eff.hp_base += (int32_t)gs->pc_bonus_hp_cp * 4;
        pr_eff.fatigue_base += (int32_t)gs->pc_bonus_ft_cp * 4;
    }
    int lv = (hm->pc_level > 0) ? hm->pc_level : 1;
    int64_t next_xp = arc_prog_xp_for_level(&pr_eff, lv + 1);
    hm->pc_next_xp = (next_xp > 0 && next_xp <= INT32_MAX) ? (int32_t)next_xp : INT32_MAX;
    arc_prog_apply_derived_for_level(&pr_eff, hm->pc_stats, lv,
                                     &hm->hp, &hm->max_hp,
                                     &hm->fatigue, &hm->max_fatigue);
    hm->pc_speed  = hm->pc_stats[2];
    hm->pc_max_wt = hm->pc_stats[0] * 500;
    {
        int want_p2_max = 80 + (lv - 1) * 12;
        if (hm->p2_max_hp <= 0) hm->p2_max_hp = 80;
        if (want_p2_max > hm->p2_max_hp) {
            int delta = want_p2_max - hm->p2_max_hp;
            hm->p2_max_hp = want_p2_max;
            if (hm->p2_hp > 0) {
                hm->p2_hp += delta;
                if (hm->p2_hp > hm->p2_max_hp) hm->p2_hp = hm->p2_max_hp;
            }
        }
    }
}

#if ARCPORT_HAVE_SDL
static void game_record_kill(arc_game_session *gs, arc_ui_hud_model *hm, const char *name)
{
    if (!gs || !hm || !name || !name[0]) return;
    if (gs->kill_count < 6) {
        int idx = gs->kill_count++;
        snprintf(gs->kill_bufs[idx], sizeof gs->kill_bufs[idx], "%s", name);
    } else {
        for (int i = 0; i < 5; i++) {
            memcpy(gs->kill_bufs[i], gs->kill_bufs[i + 1], sizeof gs->kill_bufs[i]);
        }
        snprintf(gs->kill_bufs[5], sizeof gs->kill_bufs[5], "%s", name);
    }
    hm->kill_count = gs->kill_count;
    for (int i = 0; i < gs->kill_count && i < 6; i++) {
        hm->kill_titles[i] = gs->kill_bufs[i];
    }
}
#endif

static int game_race_mod(int race_idx, int row)
{
    static const int k_race_mod[12][8] = {
        { -3,  0, +2,  0,  0,  0, +1,  0 }, /* Male Halfling */
        {  0, -2,  0,  0,  0, +2,  0,  0 }, /* Male Gnome */
        {  0,  0,  0,  0,  0,  0,  0,  0 }, /* Male Human */
        { +4,  0,  0, -1, -4,  0,  0,  0 }, /* Male Half-Ogre */
        { -1, -2, +1, +1,  0, +1,  0,  0 }, /* Male Elf */
        {  0,  0,  0,  0,  0,  0,  0,  0 }, /* Male Human 2 */
        { +1, +1,  0, -2,  0,  0,  0, -2 }, /* Male Half-Orc */
        { +1, +1, -1,  0,  0,  0,  0, -1 }, /* Male Dwarf */
        { -1, +1,  0,  0,  0,  0,  0,  0 }, /* Female Human */
        { -2, -1, +1, +1,  0, +1,  0,  0 }, /* Female Elf */
        {  0, +2,  0, -2,  0,  0,  0, -2 }, /* Female Half-Orc */
        { -1,  0, +1, +1,  0,  0,  0,  0 }  /* Female Half-Elf */
    };
    if (row < 0 || row >= 8) return 0;
    if (race_idx < 0) race_idx = 0;
    if (race_idx >= 12) race_idx = 11;
    return k_race_mod[race_idx][row];
}

static void game_apply_selected_character(arc_game_session *gs,
                                          arc_real_map_scene *rms,
                                          arc_ui_hud_model *hm)
{
    if (!gs || !hm) return;
    static char s_race_bg_buf[96];
    const arc_prog_rules *pr = game_prog_rules_for(gs);

    int idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
    if (idx < 0 || idx >= 12) idx = 0;
    const arc_pregen_spec *sp = &k_pregen_specs[idx];
    static const int k_race_apt[12] = { 0, 0, 0, 0, -15, 0, 0, +15, 0, -15, 0, -5 };

    if (gs->custom_mode) {
        int bg_idx = gs->custom_bg;
        if (bg_idx < 0 || bg_idx >= 8) bg_idx = 0;
        const arc_custom_bg_spec *bg = &k_custom_bgs[bg_idx];
        hm->pc_name = gs->custom_name[0] ? gs->custom_name : "The Living One";
        snprintf(s_race_bg_buf, sizeof s_race_bg_buf, "%s - %s", sp->race_gender, bg->name);
        hm->pc_race_bg = s_race_bg_buf;
        hm->pc_gold    = bg->gold;
        for (int i = 0; i < 8; i++) {
            int mod = game_race_mod(idx, i);
            int max_stat = 20 + mod;
            int v = 8 + mod + bg->bonus[i];
            if (max_stat < 1) max_stat = 1;
            if (v < 1) v = 1;
            if (v > max_stat) v = max_stat;
            hm->pc_stats[i] = v;
        }
        int start_apt = k_race_apt[idx] + (bg_idx == 4 ? -20 : (bg_idx == 5 ? 5 : 0));
        hm->pc_aptitude = start_apt;
        hm->aptitude = start_apt;
        gs->pc_alignment = (bg_idx == 4) ? -20 : 0;
        arc_prog_derive_maxima_for_level(pr, hm->pc_stats, 1,
                                         &hm->max_hp, &hm->max_fatigue);
        hm->hp          = hm->max_hp;
        hm->fatigue     = hm->max_fatigue;
        hm->pc_char_points = 5;
        memset(hm->pc_skill_ranks, 0, sizeof hm->pc_skill_ranks);
        memset(hm->pc_tech_ranks, 0, sizeof hm->pc_tech_ranks);
        memset(hm->pc_spell_ranks, 0, sizeof hm->pc_spell_ranks);
    } else {
        hm->pc_name    = gs->pregen_names[idx];
        hm->pc_race_bg = sp->race_gender;
        hm->pc_gold    = sp->gold;
        for (int i = 0; i < 8; i++) {
            hm->pc_stats[i] = sp->stats[i];
        }
        hm->pc_aptitude = k_race_apt[idx];
        hm->aptitude = k_race_apt[idx];
        arc_prog_derive_maxima_for_level(pr, hm->pc_stats, 1,
                                         &hm->max_hp, &hm->max_fatigue);
        hm->hp      = hm->max_hp;
        hm->fatigue = hm->max_fatigue;
        hm->pc_char_points = 5;
        memset(hm->pc_skill_ranks, 0, sizeof hm->pc_skill_ranks);
        memset(hm->pc_tech_ranks, 0, sizeof hm->pc_tech_ranks);
        memset(hm->pc_spell_ranks, 0, sizeof hm->pc_spell_ranks);
        hm->pc_skill_ranks[2]  = 1; /* Melee */
        hm->pc_skill_ranks[1]  = 1; /* Dodge */
        hm->pc_skill_ranks[11] = 1; /* Persuasion */
        hm->pc_skill_ranks[10] = 1; /* Heal */
    }

    hm->pc_level   = 1;
    hm->pc_xp      = 0;
    {
        int64_t nx = arc_prog_xp_for_level(pr, 2);
        hm->pc_next_xp = (nx > 0 && nx <= INT32_MAX) ? (int32_t)nx : 2100;
    }
    hm->pc_alignment = gs->pc_alignment;
    hm->pc_ac      = 4;
    hm->pc_speed   = hm->pc_stats[2];
    hm->pc_max_wt  = hm->pc_stats[0] * 500;
    hm->show_follower_hud = (hm->coop_active || gs->virgil_joined) ? 1 : 0;
    hm->world_map_discovered_mask = gs->world_map_discovered_mask;
    hm->rumor_count = gs->rumor_count;
    for (int ri = 0; ri < gs->rumor_count && ri < 6; ri++) {
        hm->rumor_titles[ri] = gs->rumor_bufs[ri];
    }
    {
        int be = hm->pc_stats[3] > 0 ? hm->pc_stats[3] : 8;
        int ch = hm->pc_stats[7] > 0 ? hm->pc_stats[7] : 8;
        int rmod = ((be - 10) * 2) + ((ch - 10) * 2) + ((ch < 10) ? 1 : 0);
        int r_init = 50 + rmod;
        if (r_init < 0) r_init = 0;
        if (r_init > 100) r_init = 100;
        gs->dlg_reaction = r_init;
        hm->virgil_reaction = r_init;
    }
    gs->kill_count = 0;
    hm->kill_count = 0;
    for (int ki = 0; ki < 6; ki++) hm->kill_titles[ki] = NULL;
    hm->ap         = 12;
    hm->max_ap     = 12;
    hm->fate_points = 0;

    memset(gs->shop_bought, 0, sizeof gs->shop_bought);
    game_clear_ground_drops(gs);
    snprintf(gs->inv_bufs[0], sizeof gs->inv_bufs[0], "%s", "Strange Engraved Ring");
    snprintf(gs->inv_bufs[1], sizeof gs->inv_bufs[1], "%s", "Passenger's Coat");
    snprintf(gs->inv_bufs[2], sizeof gs->inv_bufs[2], "%s", "IFS Zephyr Ticket Stub");
    hm->inv_items[0] = gs->inv_bufs[0];
    hm->inv_items[1] = gs->inv_bufs[1];
    hm->inv_items[2] = gs->inv_bufs[2];
    hm->inv_count    = 3;
    hm->eq_weapon    = NULL;
    hm->eq_armor     = hm->inv_items[1];
    hm->eq_boots     = NULL;
    hm->eq_ring      = NULL;
    hm->eq_ring2     = NULL;
    hm->eq_helmet    = NULL;
    hm->eq_gauntlet  = NULL;
    hm->eq_shield    = NULL;
    hm->eq_neck      = NULL;
    gs->eq_weapon_uid   = 0;
    gs->eq_armor_uid    = 0;
    gs->eq_boots_uid    = 0;
    gs->eq_ring_uid     = 0;
    gs->eq_ring2_uid    = 0;
    gs->eq_helmet_uid   = 0;
    gs->eq_gauntlet_uid = 0;
    gs->eq_shield_uid   = 0;
    gs->eq_neck_uid     = 0;
    hm->opt_difficulty = gs->opt_difficulty;
    hm->opt_music_vol = gs->sfx.mix ? (int)gs->sfx.level[ARC_SFX_CAT_MUSIC] : 5;
    hm->opt_sfx_vol   = gs->sfx.mix ? (int)gs->sfx.level[ARC_SFX_CAT_SFX] : 5;
    gs->p2_hp_regen_accum_ms = 0u;
    gs->virgil_heal_cd_ms = 0u;
    gs->p2_always_run = 0u;
    gs->p2_human_active = 0u;
    gs->pc_poison_ticks = 0u;
    gs->pc_poison_accum_ms = 0u;
    hm->pc_poisoned = 0;
    gs->pc_unconscious = 0u;
    hm->pc_unconscious = 0;
    gs->pc_bonus_hp_cp = 0u;
    gs->pc_bonus_ft_cp = 0u;
    hm->maintained_spell_count = 0;
    memset(gs->floats, 0, sizeof gs->floats);
    hm->p2_max_hp = 80;
    hm->p2_hp = 80;
    game_recalc_pc_equipment_stats(gs, hm, NULL);
    game_inv_cursor_sync_visible(gs->hud_ref, hm);
    hm->location_name = "Zephyr Crash Site";
    hm->status_line   = "IFS Zephyr Crash Site - Click NPCs/corpses or press E to interact.";
    game_sync_hud_quests(gs, hm);

    gs->skin.pc_portrait     = gs->art_portraits[idx];
    gs->skin.virgil_portrait = gs->art_virgil_port;
    gs->skin.merchant_portrait = gs->art_merchant_port;

    gs->p1_step_ms = 0u;
    gs->p2_step_ms = 0u;
    gs->p1_step_dur_ms = 550u;
    gs->p2_step_dur_ms = 550u;
    gs->p1_fidget_cd_ms = 4500u;
    gs->p2_fidget_cd_ms = 5500u;
    gs->p1_oneshot_anim = 0u;
    gs->p2_oneshot_anim = 0u;
    gs->p1_oneshot_hold = 0u;
    gs->p2_oneshot_hold = 0u;
    gs->p1_anim_ms = 0u;
    gs->p2_anim_ms = 0u;
    gs->p1_combat_stance = 0u;
    gs->p2_combat_stance = 0u;
    if (rms) {
        rms->p1_base_aid = sp->critter_aid;
        rms->p2_base_aid = gs->virgil_mob_aid ? gs->virgil_mob_aid : 0xD0200000u;
        rms->scene.p1_pal = (int)((rms->p1_base_aid >> 4) & 3u);
        rms->scene.p2_pal = (int)((rms->p2_base_aid >> 4) & 3u);
        rms->p1_rot      = 4u;
        rms->p2_rot      = 3u;
        rms->p1_anim     = ARC_ANIM_IDLE;
        rms->p1_frame    = 0u;
        rms->p2_anim     = ARC_ANIM_IDLE;
        rms->p2_frame    = 0u;
        rms->p1_use_weapon = 1u;
        rms->p1_weapon     = 0u;
        rms->p2_use_weapon = 1u;
        rms->p2_weapon     = 0u;
    }
}

/* ARC-15 (audit #13): gameplay SFX + map sound-scheme routing onto the mixer
 * the music stream already uses. The bus is initialised lazily on the first
 * fire so every call site stays a one-liner; no audio device is required —
 * the mixer is pull-driven (SDL device when present, offline rendering in
 * tests), and without a sink the event still lands in the census counters.
 * Volume levels follow the handheld's arcanum.cfg: music/voice/effects 5 on
 * the 0..10 slider scale (docs/settings-inventory.md; exact original slider
 * scale UNVERIFIED — documented rest in sfx_bus.h).
 *
 * NOT inside #if ARCPORT_HAVE_SDL: the call sites (VM play-sound, quest XP,
 * doors, combat, compose) are unconditional — only the music-stream
 * plumbing below is SDL-gated. */
static void game_audio_lock(arc_game_session *gs)
{
#if ARCPORT_HAVE_SDL
    if (gs && gs->audio_dev) arc_audio_lock(gs->audio_dev);
#else
    (void)gs;
#endif
}

static void game_audio_unlock(arc_game_session *gs)
{
#if ARCPORT_HAVE_SDL
    if (gs && gs->audio_dev) arc_audio_unlock(gs->audio_dev);
#else
    (void)gs;
#endif
}

static void game_audio_flush(arc_game_session *gs)
{
#if ARCPORT_HAVE_SDL
    if (gs && gs->audio_dev) arc_audio_flush(gs->audio_dev);
#else
    (void)gs;
#endif
}

static void game_sfx_ensure(arc_game_session *gs)
{
    if (!gs || gs->sfx.mix) return;
    arc_mixer_init(&gs->mixer, 44100);
    arc_sfx_bus_init(&gs->sfx, &gs->mixer, -1);
    arc_sfx_bus_set_level(&gs->sfx, ARC_SFX_CAT_MUSIC, 5);
    arc_sfx_bus_set_level(&gs->sfx, ARC_SFX_CAT_VOICE, 5);
    arc_sfx_bus_set_level(&gs->sfx, ARC_SFX_CAT_SFX,   5);
    /* ARC-26: apply the cached VFS music rule table (fail-closed onto the
     * two modelled tracks; the ARC-15 guessed scheme 0/1 mapping is gone). */
    if (s_snd_rules_ready && s_snd_music_len > 0) {
        (void)arc_sfx_music_rules_load(&gs->sfx, s_snd_music_text,
                                       s_snd_music_len);
    }
}

static int game_sfx_fire(arc_game_session *gs, arc_sfx_event ev, int32_t variant)
{
    if (!gs) return -1;
    game_audio_lock(gs);
    game_sfx_ensure(gs);
    int rc = arc_sfx_bus_fire(&gs->sfx, ev, variant);
    game_audio_unlock(gs);
    return rc;
}

/* ARC-34 (audit #13 rest): fire a VM script sound and report whether the
 * VFS sample bank actually sourced it (1 = the original sample PLAYED ->
 * the host confirms the action) or the documented synth stand-in / no-mixer
 * path ran (0 = stay unverified). Detection is the sample_fallback delta
 * around the fire: the bus counts a fallback exactly when ARC_SFX_SCRIPT
 * found no bank entry, so idx >= 0 with an unchanged counter is a proven
 * bank hit — never a pseudo-success. */
static int game_sfx_fire_script(arc_game_session *gs, int32_t sound_id)
{
    if (!gs) return 0;
    game_audio_lock(gs);
    game_sfx_ensure(gs);
    uint32_t before = gs->sfx.sample_fallback;
    int idx = arc_sfx_bus_fire(&gs->sfx, ARC_SFX_SCRIPT, sound_id);
    game_audio_unlock(gs);
    return (idx >= 0 && gs->sfx.sample_fallback == before) ? 1 : 0;
}

#if ARCPORT_HAVE_SDL
static void game_sync_shop_inventory(arc_game_session *gs, arc_ui_hud_model *hm)
{
    if (!gs || !hm) return;
    game_items_clear_pack_state(gs);
    if (gs->rms_ref) {
        gs->rms_ref->rms.p1_base_aid &= ~0xFu;
    }
    snprintf(gs->inv_bufs[0], sizeof gs->inv_bufs[0], "%s", "Strange Engraved Ring");
    snprintf(gs->inv_bufs[1], sizeof gs->inv_bufs[1], "%s", "Passenger's Coat");
    snprintf(gs->inv_bufs[2], sizeof gs->inv_bufs[2], "%s", "IFS Zephyr Ticket Stub");
    hm->inv_items[0] = gs->inv_bufs[0];
    hm->inv_items[1] = gs->inv_bufs[1];
    hm->inv_items[2] = gs->inv_bufs[2];
    hm->eq_weapon    = NULL;
    hm->eq_armor     = hm->inv_items[1];
    hm->eq_boots     = NULL;
    hm->eq_ring      = NULL;
    hm->eq_ring2     = NULL;
    hm->eq_helmet    = NULL;
    hm->eq_gauntlet  = NULL;
    hm->eq_shield    = NULL;
    hm->eq_neck      = NULL;
    size_t cnt = 3;
    for (int i = 0; i < 8 && cnt < 12; i++) {
        if (!gs->shop_bought[i]) continue;
        snprintf(gs->inv_bufs[cnt], sizeof gs->inv_bufs[0], "%s", k_shop_catalog[i].name);
        hm->inv_items[cnt] = gs->inv_bufs[cnt];
        uint32_t uid = 0;
        if (i == 0) {
            uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_START_BASE - 3);
            if (uid != 0) {
                gs->eq_weapon_uid = uid;
                gs->eq_weapon_hp_uid = uid;
                gs->eq_weapon_hp = 100;
                gs->eq_weapon_max_hp = 100;
                hm->eq_weapon = hm->inv_items[cnt];
                if (gs->rms_ref) {
                    gs->rms_ref->rms.p1_base_aid = (gs->rms_ref->rms.p1_base_aid & ~0xFu) | 3u;
                }
            }
        } else if (i == 1) {
            uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_START_BASE - 4);
            if (uid != 0) {
                gs->eq_weapon_uid = uid;
                gs->eq_weapon_hp_uid = uid;
                gs->eq_weapon_hp = 80;
                gs->eq_weapon_max_hp = 80;
                hm->eq_weapon = hm->inv_items[cnt];
                if (gs->rms_ref) {
                    gs->rms_ref->rms.p1_base_aid = (gs->rms_ref->rms.p1_base_aid & ~0xFu) | 9u;
                }
            }
        } else if (i == 2) {
            uid = game_item_spawn_stacked(gs, GAME_ITEMS_PC, GAME_PRO_START_BASE - 5, 20);
            if (uid == 0) uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_START_BASE - 5);
        } else if (i == 3) {
            uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_START_BASE - 6);
            if (uid != 0) {
                gs->eq_armor_uid = uid;
                hm->eq_armor = hm->inv_items[cnt];
            }
        } else if (i == 4) {
            uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_START_BASE - 7);
            if (uid != 0) {
                gs->eq_boots_uid = uid;
                hm->eq_boots = hm->inv_items[cnt];
            }
        } else if (i == 5) {
            uid = game_item_spawn_stacked(gs, GAME_ITEMS_PC, GAME_PRO_CRAFT_BASE, 2);
            if (uid == 0) uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_CRAFT_BASE);
        } else if (i == 6) {
            uid = game_item_spawn_stacked(gs, GAME_ITEMS_PC, GAME_PRO_CRAFT_BASE - 1, 2);
            if (uid == 0) uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_CRAFT_BASE - 1);
        } else if (i == 7) {
            uid = game_item_spawn(gs, GAME_ITEMS_PC, GAME_PRO_START_BASE - 8);
        }
        gs->inv_uids[cnt] = uid;
        cnt++;
    }
    hm->inv_count = cnt;
    game_recalc_pc_equipment_stats(gs, hm, NULL);
}

static int game_mp3_mem_read(void *user, void *buf, size_t bytes)
{
    game_music_slot *sl = (game_music_slot *)user;
    if (!sl || !sl->data || !sl->len || !bytes) return 0;
    if (sl->pos >= sl->len) {
        if (!sl->active) return 0; /* Bound decoder priming to one pass. */
        sl->pos = 0;
    }
    size_t avail = sl->len - sl->pos;
    if (bytes > avail) bytes = avail;
    memcpy(buf, sl->data + sl->pos, bytes);
    sl->pos += bytes;
    return (int)bytes;
}

static void game_music_slot_close(game_music_slot *sl)
{
    if (!sl || !sl->active) return;
    arc_mp3_stream_close(&sl->st);
    free(sl->data);
    sl->data = NULL;
    sl->len = sl->pos = 0;
    sl->voice = -1;
    sl->active = 0;
}

/* Mixer voice indices can be reused as soon as a source ends. */
static int game_music_voice_active(const arc_game_session *gs, const game_music_slot *sl)
{
    return sl && sl->active && sl->voice >= 0 && sl->voice < ARC_MIX_MAX_VOICES &&
           gs->mixer.voices[sl->voice].active &&
           gs->mixer.voices[sl->voice].user == &sl->st;
}

static void game_music_reap_fade(arc_game_session *gs)
{
    if (!gs || gs->music_fade_idx < 0) return;
    game_music_slot *done = NULL;
    game_audio_lock(gs);
    int fi = gs->music_fade_idx;
    if (fi >= 2) {
        gs->music_fade_idx = -1;
    } else if (!game_music_voice_active(gs, &gs->music_slots[fi])) {
        done = &gs->music_slots[fi];
        gs->music_fade_idx = -1;
    }
    game_audio_unlock(gs);
    game_music_slot_close(done);
}

static void game_music_sync_fade_gain(arc_game_session *gs)
{
    if (!gs || gs->music_fade_idx < 0 || gs->music_fade_idx >= 2) return;
    game_music_slot *sl = &gs->music_slots[gs->music_fade_idx];
    if (!game_music_voice_active(gs, sl)) return;
    arc_voice *vo = &gs->mixer.voices[sl->voice];
    int32_t g = arc_sfx_bus_gain(&gs->sfx, ARC_SFX_CAT_MUSIC);
    if (g <= 0) {
        arc_mixer_stop(&gs->mixer, sl->voice);
    } else if (vo->fade_frames > 0 && vo->volume > g) {
        int32_t rem = vo->fade_frames - vo->fade_pos;
        arc_mixer_set_volume(&gs->mixer, sl->voice, g);
        if (rem > 0) arc_mixer_fade_voice(&gs->mixer, sl->voice, 0, rem, 1);
        else arc_mixer_stop(&gs->mixer, sl->voice);
    }
}

static uint8_t *game_music_vfs_read(void *ctx, const char *path, size_t *len_out)
{
    return arc_vfs_read((arc_vfs *)ctx, path, len_out, NULL, 0);
}

static void game_apply_music_track_data(arc_game_session *gs, int track_id,
                                        uint8_t *data, size_t len)
{
    enum { fade_frames = 13230 }; /* 300 ms at 44.1 kHz */
    game_music_reap_fade(gs);
    if (gs->music_fade_idx >= 0) {
        game_music_slot *sl = &gs->music_slots[gs->music_fade_idx];
        game_audio_lock(gs);
        if (game_music_voice_active(gs, sl)) arc_mixer_stop(&gs->mixer, sl->voice);
        gs->music_fade_idx = -1;
        game_audio_unlock(gs);
        game_music_slot_close(sl);
    }

    int cur = gs->music_cur_idx;
    int next_idx = cur == 0 ? 1 : 0;
    game_music_slot *prev = cur >= 0 && cur < 2 ? &gs->music_slots[cur] : NULL;
    game_music_slot *next = &gs->music_slots[next_idx];
    next->data = data;
    next->len = len;
    next->pos = 0;
    if (!next->data || !next->len ||
        arc_mp3_stream_open(&next->st, game_mp3_mem_read, next, 44100) != 0) {
        free(next->data);
        next->data = NULL;
        next->len = next->pos = 0;
        game_audio_lock(gs);
        if (game_music_voice_active(gs, prev)) {
            if (gs->audio_dev) {
                arc_mixer_fade_voice(&gs->mixer, prev->voice, 0, fade_frames, 1);
                gs->music_fade_idx = cur;
                prev = NULL;
            } else {
                arc_mixer_stop(&gs->mixer, prev->voice);
            }
        }
        gs->music_cur_idx = -1;
        gs->music_open = 0;
        gs->music_track = track_id;
        arc_sfx_bus_set_music_voice(&gs->sfx, -1, 0);
        game_audio_unlock(gs);
        game_music_slot_close(prev);
        return;
    }
    next->active = 1;
    next->st.eof_in = 0;

    game_audio_lock(gs);
    int had_prev = game_music_voice_active(gs, prev);
    int32_t target_vol = arc_sfx_bus_gain(&gs->sfx, ARC_SFX_CAT_MUSIC);
    int nv = arc_mixer_add(&gs->mixer, arc_mp3_stream_src, &next->st,
                           had_prev ? 0 : target_vol);
    if (nv < 0 && had_prev) {
        arc_mixer_stop(&gs->mixer, prev->voice);
        nv = arc_mixer_add(&gs->mixer, arc_mp3_stream_src, &next->st, target_vol);
        had_prev = 0;
    }
    if (nv < 0) {
        game_audio_unlock(gs);
        game_music_slot_close(next);
        return;
    }
    gs->music_track = track_id;
    next->voice = nv;
    /* Clear any ended SFX slot's reference to the reused voice. */
    for (int i = 0; i < ARC_MIX_MAX_VOICES; i++) {
        if (gs->sfx.slots[i].voice == nv) gs->sfx.slots[i].voice = -1;
    }
    if (had_prev) {
        arc_mixer_fade_voice(&gs->mixer, prev->voice, 0, fade_frames, 1);
        arc_mixer_fade_voice(&gs->mixer, nv, target_vol, fade_frames, 0);
        gs->music_fade_idx = cur;
        prev = NULL;
    }
    gs->music_cur_idx = next_idx;
    gs->music_open = 1;
    arc_sfx_bus_set_music_voice(&gs->sfx, nv, !had_prev);
    game_audio_unlock(gs);
    game_music_slot_close(prev);
    if (!gs->audio_dev && arc_audio_open(&gs->audio_dev, &gs->mixer) != 0) {
        gs->audio_dev = NULL;
    }
}

static void game_set_music_track(arc_game_session *gs, arc_vfs *v, int track_id)
{
    if (!gs || !v) return;
    if (gs->music_pending_valid) {
        if (gs->music_pending_track == track_id) return;
    } else if (gs->music_track == track_id) {
        return;
    }

    game_sfx_ensure(gs);
    const char *path = arc_sfx_track_path(&gs->sfx, track_id);
    if (!path) {
        gs->music_pending_valid = 0;
        if (gs->music_loader) arc_music_loader_free(gs->music_loader);
        gs->music_loader = NULL;
        gs->music_loader_vfs = NULL;
        game_apply_music_track_data(gs, track_id, NULL, 0);
        return;
    }

    if (gs->music_loader && gs->music_loader_vfs != v) {
        arc_music_loader_free(gs->music_loader);
        gs->music_loader = NULL;
        gs->music_loader_vfs = NULL;
    }
    if (!gs->music_loader) {
        gs->music_loader = arc_music_loader_new(game_music_vfs_read, v);
        gs->music_loader_vfs = gs->music_loader ? v : NULL;
    }
    if (gs->music_loader &&
        arc_music_loader_request(gs->music_loader, track_id, path) == 0) {
        gs->music_pending_valid = 1;
        gs->music_pending_track = track_id;
        return;
    }

    gs->music_pending_valid = 0;
    size_t len = 0u;
    uint8_t *data = arc_vfs_read(v, path, &len, NULL, 0);
    game_apply_music_track_data(gs, track_id, data, len);
}

static void game_poll_music_loader(arc_game_session *gs)
{
    if (!gs || !gs->music_loader) return;
    int tid = 0, ok = 0;
    uint8_t *data = NULL;
    size_t len = 0u;
    if (arc_music_loader_take(gs->music_loader, &tid, &data, &len, &ok) != 1) return;
    if (!gs->music_pending_valid || tid != gs->music_pending_track) {
        free(data);
        return;
    }

    gs->music_pending_valid = 0;
    if (!ok) {
        free(data);
        data = NULL;
        len = 0u;
    }
    game_apply_music_track_data(gs, tid, data, len);
}
#endif

#if ARCPORT_HAVE_SDL
/* ARC-25: wire the documented-subset Bink Audio decoder into splash
 * playback as a mixer voice. The stream's delivered-output-frame clock
 * becomes the audio-master A/V clock the splash frame advance reads via
 * arc_bik_avsync_plan(). Fail-closed: without a usable audio device (or
 * without audio tracks) nothing is pulled and the splash falls back to the
 * sim-tick wall clock driving the same plan.
 *
 * SDL-gated: only the live front-end (splash advance call site below) pulls
 * them; headless/no-SDL builds keep the mixer offline and never advance a
 * live splash. */
static void game_splash_audio_start(arc_game_session *gs)
{
    arc_audio_src_fn src = arc_main_bik_player_mix_src;
    void *ctx = gs->splash_bik_player;
    if (gs->splash_bik_player) {
        if (!arc_bik_player_has_audio(gs->splash_bik_player)) return;
    } else {
        if (arc_bik_audio_stream_open(&gs->splash_au, gs->splash_bik, 0u, 44100) != 0) return;
        gs->splash_au_open = 1;
        gs->splash_au_stalled = 0;
        gs->splash_au_last_ms = 0u;
        src = arc_bik_audio_stream_src;
        ctx = &gs->splash_au;
    }
    game_audio_lock(gs);
    if (!gs->sfx.mix) {
        arc_mixer_init(&gs->mixer, 44100); /* lazy init like game_sfx_ensure */
    }
    gs->splash_au_voice = arc_mixer_add(&gs->mixer, src, ctx, ARC_MIX_UNITY_VOLUME);
    game_audio_unlock(gs);
    if (gs->splash_au_voice < 0) return; /* voice table full: wall clock */
    if (!gs->audio_dev) {
        if (arc_audio_open(&gs->audio_dev, &gs->mixer) != 0) {
            gs->audio_dev = NULL; /* silent splash: wall-clock AV-sync */
        }
    }
}

static void game_splash_stop(arc_game_session *gs)
{
    if (gs->splash_au_voice >= 0) {
        game_audio_lock(gs);
        void *ctx = gs->splash_bik_player ? (void *)gs->splash_bik_player : &gs->splash_au;
        if (gs->mixer.voices[gs->splash_au_voice].user == ctx) {
            arc_mixer_stop(&gs->mixer, gs->splash_au_voice);
            game_audio_flush(gs);
        }
        game_audio_unlock(gs);
        gs->splash_au_voice = -1;
    }
    if (gs->splash_au_open) {
        arc_bik_audio_stream_close(&gs->splash_au);
        gs->splash_au_open = 0;
    }
    if (gs->splash_bik_player) {
        arc_bik_player_close(gs->splash_bik_player);
        gs->splash_bik_player = NULL;
    }
}
#endif /* ARCPORT_HAVE_SDL */

static void resolve_default_save_dir(char *out, size_t cap, const char *cli_save_dir)
{
    if (!out || cap == 0) return;
    if (cli_save_dir && cli_save_dir[0]) {
        snprintf(out, cap, "%s", cli_save_dir);
        return;
    }
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        snprintf(out, cap, "%s/arcport/saves", xdg);
        return;
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        snprintf(out, cap, "%s/.local/share/arcport/saves", home);
        return;
    }
    snprintf(out, cap, "/tmp/arcport-saves");
}

static void slot_name_for_idx(int idx, char *buf, size_t cap)
{
    int slot_num = idx + 1;
    if (slot_num < 1) slot_num = 1;
    if (slot_num > 5) slot_num = 5;
    snprintf(buf, cap, "Slot%04d", slot_num);
}

static void game_refresh_save_slots(arc_game_session *gs)
{
    if (!gs) return;
    for (int i = 0; i < 5; i++) {
        char slot_name[32];
        arc_savestate_gsi_free(&gs->slot_cards[i]);
        slot_name_for_idx(i, slot_name, sizeof slot_name);
        if (gs->save_dir[0] &&
            arc_savestate_peek_slot_dir(gs->save_dir, slot_name,
                                        &gs->slot_cards[i]) == ARC_SAVESTATE_OK) {
            gs->slot_occupied[i] = 1;
        } else {
            gs->slot_occupied[i] = 0;
        }
    }
}

static int ascii_ci_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

/* ARC-05: snapshot the session's live engine state into the §5.1 condition
 * view (script/cond.h). COVERAGE-HONEST: only the state groups the session
 * truly tracks are marked in w->coverage; unmarked groups (map-actor flags,
 * positions, spells...) stay UNANSWERED by script/cond and the campaign
 * falls back to its fail-closed chain (ext hook -> VM halt) — never a FALSE
 * invented from empty slots or fabricated (0,0) positions. Map-actor state
 * lands with the actor/AI slices (ARC-06..08); Daytime/HasGold/Item/Following
 * /Dead for the party are already answered by the party hooks (higher
 * priority in campaign_eval_condition). Rebuilt per evaluation.
 *
 * ARC-19 (audit #1): the snapshot is no longer time-only — it is built by
 * script/condlive from the LIVE session state: game clock, party gold/HP/
 * presence and real walk tiles, the PC's REAL item instances (.pro data ids,
 * ARC-01), and every live script object (SAT 52 spawns with engine
 * ObjectFlags). Coverage stays HONEST: groups the session does not track
 * (sectors, monstergen/rewield, LOS feeds) stay unmarked and their
 * conditions keep the fail-closed chain. Zero heap, integer-only. */
static int game_vm_build_cond_world(void *u, arc_cond_world *w)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !w) { return 0; }
    arc_condlive_src src;
    int32_t pro_ids[ARC_COND_SET_ITEM];   /* borrowed by src BELOW its block */
    memset(pro_ids, 0, sizeof pro_ids);
    memset(&src, 0, sizeof src);
    if (gs->hm_ref) {
        src.have_time  = 1;
        src.hour       = gs->hm_ref->hour;
        src.have_party = 1;
        src.pc_handle  = gs->camp.cfg.p1_pc_handle
                         ? gs->camp.cfg.p1_pc_handle : 1;
        src.p2_handle  = gs->camp.cfg.p2_present
                         ? (gs->camp.cfg.p2_companion_handle
                            ? gs->camp.cfg.p2_companion_handle : 2) : 0;
        src.pc_gold      = gs->hm_ref->pc_gold;
        src.pc_dead      = (gs->hm_ref->hp <= 0) ? 1 : 0;
        src.p2_dead      = (gs->camp.cfg.p2_present &&
                            gs->hm_ref->p2_hp <= 0) ? 1 : 0;
        src.p2_following = gs->camp.cfg.p2_present ? 1 : 0;
        src.pc_tx = gs->last_p1_tx;  src.pc_ty = gs->last_p1_ty;
        src.p2_tx = gs->last_p2_tx;  src.p2_ty = gs->last_p2_ty;
        /* ARC-01: the PC's REAL item instances — .pro data ids carried by the
         * pack holder (u32 identity), never display-name views. The builder
         * caps the set at ARC_COND_SET_ITEM (bounded, fail-closed). */
        int nitems = 0;
        if (gs->invw && gs->inv_pc_h) {
            size_t cnt = arc_inv_collection_count(gs->invw, gs->inv_pc_h);
            for (size_t i = 0; i < cnt && nitems < ARC_COND_SET_ITEM; i++) {
                int32_t c = arc_inv_collection_at(gs->invw, gs->inv_pc_h, i);
                if (c) { pro_ids[nitems++] = arc_inv_pro_id(gs->invw, c); }
            }
        }
        src.pc_items      = pro_ids;   /* borrowed: read during the fill only */
        src.pc_item_count = nitems;
    }
    /* Live script objects (ARC-06): exactly the object set the host manages
     * under script-visible handles (SAT 52 spawns + teleports + flag edits).
     * The builder drops destroyed entries and caps at
     * ARC_COND_MAX_OBJECTS (bounded, fail-closed). */
    arc_condlive_obj objs[ARC_OBJACT_MAX];
    int nobj = 0;
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        const arc_objact_obj *o = &gs->vm_objs.objs[i];
        if (o->handle == 0) { continue; }
        objs[nobj].handle = o->handle;
        objs[nobj].tx     = o->tx;
        objs[nobj].ty     = o->ty;
        objs[nobj].oflags = o->flags;
        nobj++;
    }
    src.objs      = objs;   /* borrowed: read during the fill only */
    src.obj_count = nobj;
    return arc_cond_live_fill(w, &src);
}

static int game_vm_eval_daytime(void *u, int *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || !out) return 0;
    *out = (gs->hm_ref->hour >= 6 && gs->hm_ref->hour < 20) ? 1 : 0;
    return 1;
}

static int game_vm_effect_mob_index(arc_game_session *gs, int32_t obj);  /* ARC-29 fwd */

/* ARC-29 (audit #1 rest): HasGold answers ONLY for the party PC — the sole
 * gold pool the host tracks. Any other object operand (companion, NPC, spawn
 * handle) has NO gold model here, so the condition returns UNANSWERED (0)
 * and falls through to the cond-world builder (ARC_CWC_GOLD coverage) or
 * fails closed — it must never silently test the PC's purse for an NPC. */
static int game_vm_eval_has_gold(void *u, int32_t obj, int32_t amount, int *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || !out) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    *out = (gs->hm_ref->pc_gold >= amount) ? 1 : 0;
    return 1;
}

static int game_vm_eval_has_item(void *u, int32_t obj, int32_t proto_or_name, int *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || !out) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    /* ARC-01: instance ownership first — compare the .pro data id carried by
     * the PC's item instances (u32 identity), not display-name strings. */
    if (gs->invw && gs->inv_pc_h) {
        if (arc_inv_holder_has_pro(gs->invw, gs->inv_pc_h, proto_or_name) ||
            (proto_or_name > 20 &&
             arc_inv_holder_has_pro(gs->invw, gs->inv_pc_h, proto_or_name - 20))) {
            *out = 1;
            return 1;
        }
    }
    char want[64];
    copy_obj_name_str(gs, proto_or_name, want, sizeof want, "");
    if (want[0] == '\0' && proto_or_name > 20) {
        copy_obj_name_str(gs, proto_or_name - 20, want, sizeof want, "");
    }
    int found = 0;
    if (want[0] != '\0') {
        for (size_t i = 0; i < gs->hm_ref->inv_count; i++) {
            if (gs->hm_ref->inv_items[i] && ascii_ci_eq(gs->hm_ref->inv_items[i], want)) {
                found = 1;
                break;
            }
        }
    }
    *out = found;
    return 1;
}

static int game_vm_eval_is_following(void *u, int32_t obj, int *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !out) return 0;
    *out = ((obj == 2 || obj == gs->camp.cfg.p2_companion_handle) && gs->camp.cfg.p2_present) ? 1 : 0;
    return 1;
}

static int game_vm_eval_is_dead(void *u, int32_t obj, int *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || !out) return 0;
    if (obj == 1 || obj == gs->camp.cfg.p1_pc_handle) {
        *out = (gs->hm_ref->hp <= 0) ? 1 : 0;
        return 1;
    }
    if (obj == 2 || obj == gs->camp.cfg.p2_companion_handle) {
        *out = (gs->hm_ref->p2_hp <= 0) ? 1 : 0;
        return 1;
    }
    /* ARC-29: NPC targets answer from the persistent mob pool (the same
     * storage script kill/damage/heal act on); a target with no live mob
     * behind it stays UNANSWERED instead of claiming "alive". */
    int mi = game_vm_effect_mob_index(gs, obj);
    if (mi < 0) return 0;
    *out = (gs->mob_hp[mi] <= 0) ? 1 : 0;
    return 1;
}

static int game_vm_grant_item(arc_game_session *gs, int32_t item_id, int32_t target)
{
    if (!gs || !gs->hm_ref) return 0;
    if (target != 0 && target != 1 && target != gs->camp.cfg.p1_pc_handle) return 0;
    arc_ui_hud_model *hm = gs->hm_ref;
    if (hm->inv_count >= GAME_INV_CAP) return 0;   /* full pack: no grant  */
    /* ARC-01 (gate findings 1/2): the grant FAILS unless a real instance
     * (u32 uid + .pro foundation) exists — never a uid-0 view entry. */
    uint32_t uid = game_item_spawn(gs, GAME_ITEMS_PC, item_id);
    if (uid == 0) return 0;
    char name[64];
    if (gs->item_mes && arc_mes_lookup(gs->item_mes, item_id) != NULL) {
        copy_mes_str(gs->item_mes, item_id, name, sizeof name, "Quest Item");
    } else {
        copy_obj_name_str(gs, item_id, name, sizeof name, "Quest Item");
    }
    game_inv_view_add(gs, hm, name, uid);
    return 1;
}

static int game_vm_act_adjust_gold(void *u, int32_t obj, int32_t delta)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    int64_t g = (int64_t)gs->hm_ref->pc_gold + (int64_t)delta;
    if (g < 0) g = 0;
    if (g > 999999999LL) g = 999999999LL;
    gs->hm_ref->pc_gold = (int)g;
    return 1;
}

static int game_vm_act_transfer_item(void *u, int32_t dst, int32_t src, int32_t item_id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    int src_is_pc = (src == 0 || src == 1 || src == gs->camp.cfg.p1_pc_handle);
    int dst_is_pc = (dst == 0 || dst == 1 || dst == gs->camp.cfg.p1_pc_handle);
    if (src_is_pc && dst_is_pc) return 1;   /* self-transfer must not duplicate */
    /* gate-2 finding 3: PC -> non-PC has no modelled destination holder (no
     * companion/NPC inventory yet). Failing is the only honest answer — a
     * pseudo-successful no-op would let scripts believe the hand-over worked
     * while the player keeps the item. Real targets arrive with ARC-08/12.   */
    if (src_is_pc) return 0;
    if (!dst_is_pc) return 0;  /* neither side modelled: fail closed           */
    /* ARC-01 (gate finding 3) + gate-2 finding 2 + gate-3 finding 1: the
     * source is mapped DETERMINISTICALLY to exactly ONE holder AND the script
     * `src` must equal the open context's tracked object id. Only the loot
     * container context tracks its source object (its map object id); the
     * vendor pool has no per-NPC binding yet (ARC-08), so barter-source
     * transfers fail closed instead of accepting a foreign stock. */
    if (!game_items_world_init(gs)) return 0;
    int32_t from = 0;
    if (gs->hm_ref->loot_open && gs->inv_loot_src_aid != 0 &&
        (uint32_t)src == gs->inv_loot_src_aid) {
        from = gs->inv_loot_h;
    }
    if (!from || !arc_inv_holder_has_pro(gs->invw, from, item_id)) return 0;
    int32_t h = 0;
    for (size_t i = 0; i < arc_inv_collection_count(gs->invw, from); i++) {
        int32_t c = arc_inv_collection_at(gs->invw, from, i);
        if (c && arc_inv_pro_id(gs->invw, c) == item_id) { h = c; break; }
    }
    if (!h) return 0;
    uint32_t uid = arc_inv_uid(gs->invw, h);
    int rc = game_item_to_pc(gs, uid, from);
    if (rc != ARC_INV_OK) return 0;   /* full pack etc.: source keeps the item */
    char name[64];
    if (gs->item_mes && arc_mes_lookup(gs->item_mes, item_id) != NULL) {
        copy_mes_str(gs->item_mes, item_id, name, sizeof name, "Quest Item");
    } else {
        copy_obj_name_str(gs, item_id, name, sizeof name, "Quest Item");
    }
    game_inv_view_add(gs, gs->hm_ref, name, uid);
    if (from == gs->inv_loot_h) game_loot_view_remove_uid(gs, gs->hm_ref, uid);
    return 1;
}

static int game_vm_act_mark_map_loc(void *u, int32_t loc_id, int32_t state)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || loc_id < 0) return 0;
    int idx = -1;
    for (int i = 0; i < gs->marked_map_loc_count && i < 32; i++) {
        if (gs->marked_map_locs[i] == loc_id) { idx = i; break; }
    }
    if (state != 0) {
        if (idx < 0) {
            if (gs->marked_map_loc_count >= 32) return 0;
            gs->marked_map_locs[gs->marked_map_loc_count++] = loc_id;
        }
        if (loc_id < 32) {
            gs->world_map_discovered_mask |= (1u << (uint32_t)loc_id);
            gs->hm_ref->world_map_discovered_mask = gs->world_map_discovered_mask;
        }
        snprintf(gs->status_buf, sizeof gs->status_buf, "World Map location #%d marked.", loc_id);
    } else {
        if (idx >= 0) {
            for (int j = idx; j + 1 < gs->marked_map_loc_count; j++) {
                gs->marked_map_locs[j] = gs->marked_map_locs[j + 1];
            }
            gs->marked_map_loc_count--;
        }
        snprintf(gs->status_buf, sizeof gs->status_buf, "World Map location #%d cleared.", loc_id);
    }
    gs->hm_ref->status_line = gs->status_buf;
    return 1;
}

/* ARC-06 (audit #1 t2): resolve a VM object handle to a live world tile.
 * Handles: PC (1 / p1 handle), companion (2 / p2 handle), script objects
 * (ARC_OBJACT_HANDLE space), and map mobs by their art id (the same id the
 * loot context tracks). Unknown handle -> fail closed. */
static int game_vm_mob_index(arc_game_session *gs, int32_t obj);  /* fwd */

static int game_vm_obj_tile(arc_game_session *gs, int32_t obj, int32_t *tx, int32_t *ty)
{
    if (!gs || !tx || !ty) return 0;
    if (obj == 1 || obj == gs->camp.cfg.p1_pc_handle) {
        *tx = gs->last_p1_tx;
        *ty = gs->last_p1_ty;
        return 1;
    }
    if (obj == 2 || obj == gs->camp.cfg.p2_companion_handle) {
        *tx = gs->last_p2_tx;
        *ty = gs->last_p2_ty;
        return 1;
    }
    if (ARC_OBJACT_HANDLE(obj)) {
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) == 0) {
            *tx = o.tx;
            *ty = o.ty;
            return 1;
        }
        return 0;
    }
    /* map mobs: SAME uniqueness rule as every other mob action (gate P2) —
     * an ambiguous art id resolves to nothing rather than a guessed tile    */
    int mi = game_vm_mob_index(gs, obj);
    if (mi >= 0 && gs->rms_ref) {
        *tx = gs->rms_ref->mob_meta[mi].tx;
        *ty = gs->rms_ref->mob_meta[mi].ty;
        return 1;
    }
    return 0;
}

/* Find a map mob by art id; returns the mob index or -1. The art id is the
 * only per-mob identity the map format exposes here — when SEVERAL mobs
 * share an art id there is no honest way to tell which one a script means,
 * so the action fails closed instead of guessing the first hit (gate P2).
 * (After ChangeArtNum the old id no longer resolves — script spawns should
 * reference their ARC_OBJACT handles, which are unique.) */
static int game_vm_mob_index(arc_game_session *gs, int32_t obj)
{
    if (!gs || !gs->rms_ref || obj <= 0) return -1;
    /* combat-actor mob handles (GAME_CB_MOB_BASE 0x40000000|idx — the same
     * ids actor-script bindings use as their attachee) address their mob
     * directly: a bound combat script must reach its OWN mob through
     * SFO_ATTACHEE without an art-id round trip (gate P1). The handle is
     * only valid while THAT EXACT actor is registered: after a destroy (or
     * any arena reset) the slot's cb_mob_actor is 0 and a stale handle
     * resolves to NOTHING — never to whatever object recycled the slot
     * next (gate P2: stale-handle aliasing).                            */
    if ((uint32_t)obj >= 0x40000000u && (uint32_t)obj < ARC_OBJACT_HANDLE_BASE) {
        size_t cmi = (size_t)((uint32_t)obj & 0xFFFu);   /* slot bits 0..11  */
        if (cmi >= gs->rms_ref->mob_count || cmi >= ARC_GAME_MAX_MOBS) return -1;
        return (gs->cb_mob_actor[cmi] == (uint32_t)obj) ? (int)cmi : -1;
    }
    int found = -1;
    for (size_t mi = 0; mi < gs->rms_ref->mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
        /* destroyed entries are NOT resolvable (gate P2): a respawn with the
         * same art would otherwise count the corpse as a second hit and turn
         * every art-id action ambiguous                                     */
        if ((int32_t)gs->rms_ref->mob_meta[mi].art_id == obj &&
            !(gs->rms_ref->mob_meta[mi].object_flags & ARC_OBJ_FLAG_DESTROYED)) {
            if (found >= 0) return -1;   /* ambiguous: never guess           */
            found = (int)mi;
        }
    }
    return found;
}

static int game_vm_get_object_type(void *u, int32_t obj, int32_t *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !out) return 0;
    if (obj == 1 || (gs->camp.cfg.p1_pc_handle > 0 && obj == gs->camp.cfg.p1_pc_handle)) {
        *out = (int32_t)ARC_OBJ_TYPE_PC;
        return 1;
    }
    if (gs->camp.cfg.p2_present &&
        (obj == 2 || (gs->camp.cfg.p2_companion_handle > 0 && obj == gs->camp.cfg.p2_companion_handle))) {
        *out = (int32_t)ARC_OBJ_TYPE_NPC;
        return 1;
    }
    if (ARC_OBJACT_HANDLE(obj)) {
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) != 0) return 0;
        *out = (int32_t)o.object_type;
        return 1;
    }
    int mi = game_vm_mob_index(gs, obj);
    if (mi < 0) return 0;
    *out = (int32_t)gs->rms_ref->mob_meta[mi].object_type;
    return 1;
}

static arc_combat *game_cb(arc_game_session *gs);  /* fwd (def below) */
static int game_combat_mob_max_hp(const arc_game_session *gs, int32_t proto_num);   /* fwd (def below) */
static uint32_t game_cb_mob_id(const arc_game_session *gs, size_t mi); /* fwd */
static void game_combat_maybe_end(arc_game_session *gs);  /* fwd (def below) */
#if ARCPORT_HAVE_SDL   /* defined only under SDL (gate P1: -Werror no-SDL)  */
static int  game_vm_pc_teleport_sync(struct real_map_window_state *st,
                                     int32_t x, int32_t y); /* fwd (def below) */
static void game_vm_p2_teleport_sync(struct real_map_window_state *st,
                                     int32_t x, int32_t y); /* fwd (def below) */
#endif

/* SAT 52 CreateObject — REAL spawn (ARC-06): the object lands in the script
 * object registry AND in the live scene (it renders, collides, and can be
 * interacted with like any dynamic .mob object). Art resolution is honest:
 * an aid-shaped operand is used directly, a prototype number inherits the
 * art id of a loaded mob with the same prototype; anything else fails closed
 * (no invented art). Returns the spawn handle (nonzero) or 0. */
static int game_vm_act_create_object(void *u, int32_t proto_id, int32_t loc_or_target,
                                     int32_t *out_handle)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (out_handle) { *out_handle = 0; }
    if (!gs) return 0;
    int32_t tx = 0, ty = 0;
    if (!game_vm_obj_tile(gs, loc_or_target, &tx, &ty)) return 0; /* no target */

    uint32_t art = 0;
    uint32_t otype = ARC_OBJ_TYPE_SCENERY;
    if (((uint32_t)proto_id >> 20) != 0u) {
        art = (uint32_t)proto_id;                     /* aid-shaped operand  */
    } else if (gs->rms_ref) {
        for (size_t mi = 0; mi < gs->rms_ref->mob_count; mi++) {
            if (gs->rms_ref->mob_meta[mi].proto_num == proto_id &&
                gs->rms_ref->mob_meta[mi].art_id != 0u) {
                art = gs->rms_ref->mob_meta[mi].art_id;
                otype = gs->rms_ref->mob_meta[mi].object_type;
                break;
            }
        }
    }
    if (art == 0u) return 0;                          /* no drawable art    */

    int32_t h = arc_objact_spawn(&gs->vm_objs, proto_id, art, tx, ty);
    if (!h) return 0;                                 /* registry full      */
    int fi = arc_objact_find(&gs->vm_objs, h);
    if (fi >= 0) gs->vm_objs.objs[fi].object_type = otype;
    if (gs->rms_ref) {
        /* capacity: session-side state arrays (hp/loot/actors) are bounded by
         * ARC_GAME_MAX_MOBS. Destroyed script spawns are RECYCLED first (a
         * DYNAMIC+DESTROYED scene slot is by construction a retired script
         * object — map reloads rebuild the arrays without script objects, so
         * a stale hit is impossible), so create/destroy cycles never exhaust
         * the spawn capacity (gate P2).                                   */
        int slot = -1;
        for (size_t mi = 0; mi < gs->rms_ref->mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
            if (gs->vm_destroying[mi]) continue;   /* destroy in flight      */
            uint32_t f = gs->rms_ref->mob_meta[mi].object_flags;
            if ((f & ARC_OBJ_FLAG_DYNAMIC) && (f & ARC_OBJ_FLAG_DESTROYED)) {
                slot = (int)mi;
                break;
            }
        }
        if (slot < 0) {
            if (gs->rms_ref->mob_count >= ARC_GAME_MAX_MOBS) {
                arc_objact_destroy(&gs->vm_objs, h);  /* full rollback       */
                return 0;
            }
            slot = arc_real_map_vfs_scene_spawn_mob(gs->rms_ref, art, tx, ty,
                                                    otype, ARC_OBJ_FLAG_DYNAMIC,
                                                    proto_id);
            if (slot < 0) {
                /* scene refused (OOM): roll the registry entry back —
                 * reporting success while nothing exists would be a lie    */
                arc_objact_destroy(&gs->vm_objs, h);
                return 0;
            }
        } else {
            /* revive the retired scene slot in place (count unchanged)     */
            arc_scene_obj *so = &gs->rms_ref->mob_objs[slot];
            arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[slot];
            memset(so, 0, sizeof *so);
            memset(mm, 0, sizeof *mm);
            so->tx = tx; so->ty = ty; so->art_id = art;
            so->object_type = otype;
            so->object_flags = ARC_OBJ_FLAG_DYNAMIC;
            so->arrival_order = (uint32_t)slot;
            mm->tx = tx; mm->ty = ty; mm->art_id = art;
            mm->object_type = otype;
            mm->object_flags = ARC_OBJ_FLAG_DYNAMIC;
            mm->proto_num = proto_id;
            mm->retail_price_mult = 100;
        }
        if (fi >= 0) gs->vm_objs.objs[fi].map_slot = slot;
        gs->mob_hp[slot] = (int8_t)game_combat_mob_max_hp(gs, proto_id);
        gs->mob_looted[slot] = 0;
        gs->mob_dyn[slot] = 1; /* ARC-11: transient spawn, no map identity */
        gs->mob_ai_id[slot] = arc_campaign_mob_ai_id((uint32_t)slot); /* ARC-32 */
        if (gs->mob_ai_id[slot]) {
            (void)arc_campaign_ai_unregister(&gs->camp, gs->mob_ai_id[slot]);
        }
    }
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "Object #%d created (proto %d).", (int)(art & 0xFFFFu), (int)proto_id);
    if (gs->hm_ref) gs->hm_ref->status_line = gs->status_buf;
    if (out_handle) { *out_handle = h; }   /* referenceable by follow-ups    */
    return 1;
}

/* --- ARC-13 (audit #12): sector / tile script dispatch -------------------- */

/* Dispatch the resident sector's SEC script attachments on PC movement:
 * a sector transition fires SAP_NEW_SECTOR(27) on the LEFT sector's script,
 * re-binds the ENTERED sector's §3.6 sector script + §3.5 tile scripts and
 * fires its SAP 27; every intra-sector tile change fires the entered tile's
 * script. Deterministic: resident-sec lookup + integer keys only, no RNG.
 * Fail-closed: a non-resident sector, a script id with no .scr, or a full
 * binding table binds nothing (the sector is retried on the next movement —
 * only a dispatched sector is marked visited). Cache entries stay pinned in
 * sec_scr_hold until the sector is left. */
static void game_sec_scripts_dispatch(arc_game_session *gs)
{
    if (!gs) { return; }
    /* Reentrancy + position-staleness discipline: scripts may teleport the
     * PC (SAT 44), which re-enters this dispatcher from the teleport
     * handler. Nested calls are no-ops (guard below); THIS loop is the
     * authority and re-reads the position after every fired script, so
     * leave/enter/tile events always land on the tile the PC is on NOW.
     * The 16-pass fuse terminates ping-pong teleports deterministically
     * (further movement re-enters the dispatcher normally). */
    if (gs->sec_scr_busy) { return; }
    gs->sec_scr_busy = 1;
    for (int pass = 0; pass < 16; pass++) {
    int32_t tx = gs->last_p1_tx, ty = gs->last_p1_ty;
    if (tx == gs->sec_scr_last_tx && ty == gs->sec_scr_last_ty) { break; }

    int32_t sx = tx >> 6, sy = ty >> 6;
    if (sx != gs->sec_scr_sx || sy != gs->sec_scr_sy) {
        /* leaving: fire the old sector's script, drop its bindings + pins */
        if (gs->sec_scr_actor) {
            (void)arc_campaign_fire_sector(&gs->camp, gs->sec_scr_actor, 0, NULL);
            (void)arc_campaign_clear_sector_scripts(&gs->camp,
                                                    gs->sec_scr_actor);
            gs->sec_scr_actor = 0;
        }
        if (gs->scr_store) {
            for (int hi = 0; hi < 65; hi++) {
                if (gs->sec_scr_hold[hi]) {
                    arc_scr_store_release(gs->scr_store, gs->sec_scr_hold[hi]);
                    gs->sec_scr_hold[hi] = NULL;
                }
            }
        }
        /* a teleport inside the leave script invalidated the captured
         * position AND the just-cleared binding state — restart the pass
         * as a full sector change so the (possibly same) sector re-binds
         * and fires enter again (the leave-side fire of the stale binding
         * is ENOENT-safe because sec_scr_actor is already 0). last_tx/ty
         * must be invalidated TOO: a return-teleport lands the PC on the
         * very tile that was last dispatched, and the top-of-loop
         * unchanged-position break would then end the pass with the
         * sector left unbound (ARC-13 gate round 10). */
        if (tx != gs->last_p1_tx || ty != gs->last_p1_ty) {
            gs->sec_scr_sx = INT32_MIN; gs->sec_scr_sy = INT32_MIN;
            gs->sec_scr_last_tx = INT32_MIN; gs->sec_scr_last_ty = INT32_MIN;
            continue;
        }

        gs->sec_scr_sx = sx; gs->sec_scr_sy = sy;
        gs->sec_scr_last_tx = tx; gs->sec_scr_last_ty = ty;

        const arc_sec *sec = (gs->rms_ref && gs->rms_ref->loader)
            ? arc_map_loader_sector_sec(gs->rms_ref->loader,
                                        (uint32_t)sx, (uint32_t)sy)
            : NULL;
        if (!sec && gs->rms_ref && gs->rms_ref->loader && sx >= 0 && sy >= 0) {
            (void)arc_map_loader_view(gs->rms_ref->loader,
                                      sx * 64, sy * 64, 64, 64);
            sec = arc_map_loader_sector_sec(gs->rms_ref->loader,
                                            (uint32_t)sx, (uint32_t)sy);
        }
        uint32_t said = arc_campaign_sector_actor_id(sx, sy);
        if (!sec || !said) {
            /* nothing dispatchable here — retry on the next movement */
            gs->sec_scr_sx = INT32_MIN; gs->sec_scr_sy = INT32_MIN;
            gs->sec_scr_last_tx = INT32_MIN; gs->sec_scr_last_ty = INT32_MIN;
            break;
        }
        /* Bind ONLY the sector's own §3.6 script; §3.5 tile scripts are
         * resolved per tile entry below (no dispatch-table cap: every
         * scripted tile of the sector — up to all 4096 — stays
         * dispatchable). */
        int bound = 0;
        int had_script = 0;
        arc_sec_object_script ss;
        if (arc_sec_sector_script(sec, &ss) == ARC_FMT_OK &&
            ss.script_id > 0 && gs->scr_store) {
            had_script = 1;
            arc_cache_entry *sce = NULL;
            if (arc_scr_store_fetch(gs->scr_store, ss.script_id, &sce) ==
                    ARC_SCRVFS_OK &&
                sce) {
                if (arc_campaign_bind_sector_script(
                        &gs->camp, said, arc_scr_store_script(sce)) ==
                    ARC_CAMPAIGN_OK) {
                    gs->sec_scr_hold[0] = sce;
                    bound = 1;
                } else {
                    arc_scr_store_release(gs->scr_store, sce);
                }
            }
        }
        gs->sec_scr_actor = said;   /* tiles dispatch even without
                                     * a sector script (leave-side fire
                                     * is ENOENT-safe when unbound) */
        if (bound) {
            (void)arc_campaign_fire_sector(&gs->camp, said, 1, NULL);
        } else if (had_script) {
            /* the sector script exists but did not bind (e.g. its .scr is
             * not in the VFS index yet): retry the whole sector on the next
             * movement — never a silently skipped script */
            gs->sec_scr_sx = INT32_MIN; gs->sec_scr_sy = INT32_MIN;
            gs->sec_scr_last_tx = INT32_MIN; gs->sec_scr_last_ty = INT32_MIN;
            break;
        }
    } else {
        gs->sec_scr_last_tx = tx; gs->sec_scr_last_ty = ty;
    }
    /* tile-enter: intra-sector movement or the arrival tile. Re-read the
     * position (scripts fired above may have teleported), resolve the
     * entered tile's §3.5 node LIVE and fire it — first matching node
     * wins; the fetch is pinned only for the fire call. */
    tx = gs->last_p1_tx; ty = gs->last_p1_ty;
    if (gs->sec_scr_actor && gs->rms_ref && gs->rms_ref->loader) {
        int32_t sxx = tx >> 6, syy = ty >> 6;
        if (sxx == gs->sec_scr_sx && syy == gs->sec_scr_sy) {
            uint32_t tid = ((uint32_t)ty & 63u) * 64u + ((uint32_t)tx & 63u);
            const arc_sec *sec = arc_map_loader_sector_sec(
                gs->rms_ref->loader, (uint32_t)sxx, (uint32_t)syy);
            int32_t tsc = sec ? arc_sec_tile_script_count(sec) : 0;
            for (int32_t i = 0; i < tsc; i++) {
                arc_sec_tile_script ts;
                if (arc_sec_tile_script_at(sec, (uint32_t)i, &ts) !=
                        ARC_FMT_OK ||
                    ts.tile_id != tid || ts.script_num <= 0 || !gs->scr_store) {
                    continue;
                }
                arc_cache_entry *sce = NULL;
                if (arc_scr_store_fetch(gs->scr_store, ts.script_num, &sce) !=
                        ARC_SCRVFS_OK ||
                    !sce) {
                    continue;
                }
                (void)arc_campaign_fire_tile(&gs->camp, gs->sec_scr_actor,
                                             tid, arc_scr_store_script(sce),
                                             NULL);
                arc_scr_store_release(gs->scr_store, sce);
                break;
            }
        }
    }
        /* Mark only the DISPATCHED position as done: a re-read position
         * in the same sector had its tile fired (last = tx/ty — a further
         * teleport by that tile script leaves last != current and the
         * next pass fires the new tile exactly once); a CROSS-sector
         * teleport from an enter script dispatches no tile, so last stays
         * untouched and the next pass runs the full leave/bind/enter
         * sequence for the target sector. */
        int32_t nsx = tx >> 6, nsy = ty >> 6;
        if (nsx == gs->sec_scr_sx && nsy == gs->sec_scr_sy) {
            gs->sec_scr_last_tx = tx; gs->sec_scr_last_ty = ty;
        }
    } /* position re-read loop */
    gs->sec_scr_busy = 0;
}

/* SAT 44 Teleport / SAT 102 FadeAndTeleport (the fade is cosmetic — the
 * engine has no fade pass in headless runs; the position change is real). */
static int game_vm_act_teleport(void *u, int32_t obj, int32_t x, int32_t y)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs) return 0;
    if (obj == 1 || obj == gs->camp.cfg.p1_pc_handle) {
        int synced = 0;
#if ARCPORT_HAVE_SDL
        synced = game_vm_pc_teleport_sync(gs->st_ref, x, y);
#endif
        if (!synced && gs->rms_ref) {
            /* headless session (no window controller): recenter the scene  */
            arc_real_map_scene_set_center(&gs->rms_ref->rms, x, y);
        }
        gs->last_p1_tx = x;
        gs->last_p1_ty = y;
        /* the co-op companion travels with the PC (sprite moved by the sync
         * helper) — keep its tracked position consistent so later VM actions
         * (e.g. CreateObject at the companion) resolve the CURRENT tile
         * (gate P2), saturating instead of underflowing at INT32_MIN       */
        gs->last_p2_tx = (x > INT32_MIN) ? x - 1 : x;
        gs->last_p2_ty = (y > INT32_MIN) ? y - 1 : y;
        gs->last_p2_valid = 1u;
        game_sec_scripts_dispatch(gs);
        snprintf(gs->status_buf, sizeof gs->status_buf, "Teleported to (%d, %d).", (int)x, (int)y);
        if (gs->hm_ref) gs->hm_ref->status_line = gs->status_buf;
        return 1;
    }
    if (obj == 2 || obj == gs->camp.cfg.p2_companion_handle) {
#if ARCPORT_HAVE_SDL
        game_vm_p2_teleport_sync(gs->st_ref, x, y);
#endif
        gs->last_p2_tx = x;
        gs->last_p2_ty = y;
        gs->last_p2_valid = 1u;
        return 1;
    }
    if (ARC_OBJACT_HANDLE(obj)) {
        if (arc_objact_teleport(&gs->vm_objs, obj, x, y) != 0) return 0;
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) == 0 &&
            gs->rms_ref && o.map_slot >= 0 &&
            (size_t)o.map_slot < gs->rms_ref->mob_count) {
            gs->rms_ref->mob_meta[o.map_slot].tx = x;
            gs->rms_ref->mob_meta[o.map_slot].ty = y;
            gs->rms_ref->mob_meta[o.map_slot].object_flags |= ARC_OBJ_FLAG_TELEPORTED;
            gs->rms_ref->mob_objs[o.map_slot].tx = x;
            gs->rms_ref->mob_objs[o.map_slot].ty = y;
            gs->rms_ref->mob_objs[o.map_slot].object_flags |= ARC_OBJ_FLAG_TELEPORTED;
        }
        return 1;
    }
    int mi = game_vm_mob_index(gs, obj);
    if (mi < 0) return 0;
    gs->rms_ref->mob_meta[mi].tx = x;
    gs->rms_ref->mob_meta[mi].ty = y;
    gs->rms_ref->mob_meta[mi].object_flags |= ARC_OBJ_FLAG_TELEPORTED;
    gs->rms_ref->mob_objs[mi].tx = x;
    gs->rms_ref->mob_objs[mi].ty = y;
    gs->rms_ref->mob_objs[mi].object_flags |= ARC_OBJ_FLAG_TELEPORTED;
    /* keep a script spawn's registry entry in sync when it was teleported
     * via its art id — handle-based reads must see the same tile (gate P2) */
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        if (gs->vm_objs.objs[i].active && gs->vm_objs.objs[i].map_slot == mi) {
            (void)arc_objact_teleport(&gs->vm_objs, gs->vm_objs.objs[i].handle, x, y);
            break;
        }
    }
    return 1;
}

/* SAT 68 Destroy — real removal: the scene sprite is hidden with the same
 * mechanism the corpse path uses (DESTROYED|FLAT|DONT_DRAW + off-map), the
 * registry entry retires, an engaged combat actor is dropped. The party
 * (PC/companion) is not a destroyable world object — fail closed. */
static int game_vm_act_destroy(void *u, int32_t obj)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs) return 0;
    if (obj == 1 || obj == gs->camp.cfg.p1_pc_handle ||
        obj == 2 || obj == gs->camp.cfg.p2_companion_handle) {
        return 0;
    }
    int mi = -1;
    if (ARC_OBJACT_HANDLE(obj)) {
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) != 0) return 0;
        mi = o.map_slot;
        if (arc_objact_destroy(&gs->vm_objs, obj) != 0) return 0;
    } else {
        mi = game_vm_mob_index(gs, obj);
        if (mi < 0) return 0;
    }
    if (gs->rms_ref && mi >= 0 && (size_t)mi < gs->rms_ref->mob_count) {
        /* reentrancy lock for the WHOLE destroy (gate r7): END/EXIT scripts
         * fired via maybe_end below may (a) destroy this object AGAIN by
         * art id or handle — that nested pass is fully idempotent (flags
         * already set, cb_mob_actor already 0 -> no second maybe_end, the
         * registry retire below finds nothing) — and may (b) run
         * CreateObject. The recycle scan in game_vm_act_create_object
         * SKIPS vm_destroying slots, so a fresh spawn can NEVER land on
         * this slot while our hide/hp/unbind writes (which run AFTER the
         * sweep returns) are still in flight; the slot becomes recyclable
         * only when the OUTERMOST invocation releases the lock below. A
         * NESTED destroy keeps the outermost lock alive.                 */
        int destroy_lock_owner = (gs->vm_destroying[mi] == 0);
        gs->vm_destroying[mi] = 1;
        /* leave the fight FIRST: destroying (possibly the last) opponent may
         * END the fight — SAP_END/EXIT_COMBAT + mode reset must run here, or
         * a stuck combat mode would block the next engagement's begin
         * dispatch via was_in_combat (gate P2). maybe_end also releases every
         * binding + cache pin, so the unconditional cleanup below only
         * handles the already-unregistered corpse case. The destroy lock
         * above (not the sweep itself) is what shields this slot from a
         * re-entrant CreateObject across the sweep.                       */
        if (gs->cb_mob_actor[mi]) {
            (void)arc_combat_remove_actor(game_cb(gs), gs->cb_mob_actor[mi]);
            gs->cb_mob_actor[mi] = 0;
            /* destroying (possibly the last) opponent may END the fight:
             * SAP_END/EXIT_COMBAT + mode reset must run here, or a stuck
             * combat mode would block the next engagement's begin dispatch
             * via was_in_combat (gate P2). maybe_end also releases every
             * binding + cache pin, so the unconditional cleanup below only
             * handles the already-unregistered corpse case.             */
            game_combat_maybe_end(gs);
        }
        uint32_t dfl = ARC_OBJ_FLAG_DESTROYED | ARC_OBJ_FLAG_FLAT |
                       ARC_OBJ_FLAG_DONT_DRAW;
        gs->rms_ref->mob_meta[mi].object_flags |= dfl;
        gs->rms_ref->mob_meta[mi].tx = -9999;
        gs->rms_ref->mob_meta[mi].ty = -9999;
        gs->rms_ref->mob_objs[mi].object_flags |= dfl;
        gs->rms_ref->mob_objs[mi].tx = -9999;
        gs->rms_ref->mob_objs[mi].ty = -9999;
        /* binding + pinned cache entry go UNCONDITIONALLY: the combat-death
         * paths already zero cb_mob_actor[mi] before a script may destroy
         * the corpse — a leftover hold would keep the OLD script bound and
         * block the recycled slot's next binding (gate P2). The binding id
         * carries the slot's CURRENT generation (gen bumps only on the next
         * registration), so this removes exactly the last binding.        */
        (void)arc_campaign_unbind_actor_script(&gs->camp, game_cb_mob_id(gs, mi));
        if (gs->cb_scr_hold[mi] && gs->scr_store) {
            arc_scr_store_release(gs->scr_store, gs->cb_scr_hold[mi]);
            gs->cb_scr_hold[mi] = NULL;
        }
        if (gs->mob_ai_id[mi]) {
            (void)arc_campaign_ai_unregister(&gs->camp, gs->mob_ai_id[mi]);
            gs->mob_ai_id[mi] = 0;
        }
        gs->mob_hp[mi] = 0;
        if (destroy_lock_owner) {
            gs->vm_destroying[mi] = 0;   /* outermost done: recyclable      */
        }
    }
    /* a script spawn destroyed via its (unique) art id must ALSO retire its
     * registry entry — otherwise the stale handle would alias the next spawn
     * that recycles this scene slot (gate P1). map_slot is unique per live
     * spawn, so at most one entry can match.                               */
    if (!ARC_OBJACT_HANDLE(obj)) {
        for (int i = 0; i < ARC_OBJACT_MAX; i++) {
            if (gs->vm_objs.objs[i].active && gs->vm_objs.objs[i].map_slot == mi) {
                int32_t oh = gs->vm_objs.objs[i].handle;
                gs->vm_objs.objs[i].map_slot = -1;
                (void)arc_objact_destroy(&gs->vm_objs, oh);
                break;
            }
        }
    }
    return 1;
}

/* Apply REAL ObjectFlags set/clear bits to a script object or map mob and
 * mirror them into the scene. Returns 1 when an object was touched. */
static int game_vm_apply_obj_flags(arc_game_session *gs, int32_t obj,
                                   uint32_t set_mask, uint32_t clear_mask)
{
    if (!gs) return 0;
    if (ARC_OBJACT_HANDLE(obj)) {
        if (arc_objact_set_flags(&gs->vm_objs, obj, set_mask, clear_mask) != 0) return 0;
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) == 0 &&
            gs->rms_ref && o.map_slot >= 0 &&
            (size_t)o.map_slot < gs->rms_ref->mob_count) {
            gs->rms_ref->mob_meta[o.map_slot].object_flags = o.flags;
            gs->rms_ref->mob_objs[o.map_slot].object_flags = o.flags;
        }
        return 1;
    }
    int mi = game_vm_mob_index(gs, obj);
    if (mi < 0 || !gs->rms_ref) return 0;
    uint32_t f = (gs->rms_ref->mob_meta[mi].object_flags | set_mask) & ~clear_mask;
    gs->rms_ref->mob_meta[mi].object_flags = f;
    gs->rms_ref->mob_objs[mi].object_flags = f;
    /* keep a script spawn's registry entry in sync on the art-id path — a
     * later handle-based toggle must read the SAME flags, or a second toggle
     * re-applies the first one's result (gate P2)                          */
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        if (gs->vm_objs.objs[i].active && gs->vm_objs.objs[i].map_slot == mi) {
            (void)arc_objact_set_flags(&gs->vm_objs, gs->vm_objs.objs[i].handle,
                                       set_mask, clear_mask);
            break;
        }
    }
    return 1;
}

/* SAT 53 SetLockState / generic set+clear ObjectFlags writes. */
static int game_vm_act_obj_flags(void *u, int32_t obj, uint32_t set_mask, uint32_t clear_mask)
{
    return game_vm_apply_obj_flags((arc_game_session *)u, obj, set_mask, clear_mask);
}

/* SAT 56 ToggleState / 57 ToggleInvulnerability: the current flags come from
 * the live object (host truth), then a plain set/clear is applied. */
static int game_vm_act_toggle_flags(void *u, int32_t obj, uint32_t mask)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs) return 0;
    uint32_t cur = 0;
    if (ARC_OBJACT_HANDLE(obj)) {
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) != 0) return 0;
        cur = o.flags;
    } else {
        int mi = game_vm_mob_index(gs, obj);
        if (mi < 0 || !gs->rms_ref) return 0;
        cur = gs->rms_ref->mob_meta[mi].object_flags;
    }
    /* toggle = bits currently CLEAR get set, bits currently SET get cleared
     * (gate P1: the masks were inverted, making every toggle a no-op)      */
    return game_vm_apply_obj_flags(gs, obj, ~cur & mask, cur & mask);
}

/* SAT 53 SetLockState: dedicated lock model (script objects carry a real
 * `locked` field; map containers have no lock model yet — unhandled keeps
 * the action visible in the census instead of pretending success). */
static int game_vm_act_set_lock(void *u, int32_t obj, int32_t locked)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !ARC_OBJACT_HANDLE(obj)) return 0;
    return arc_objact_set_locked(&gs->vm_objs, obj, locked) == 0 ? 1 : 0;
}

/* SAT 82 PlaySound / 83 PlaySoundOn: census'd (vm_sounds_played + per-object
 * objact census) and routed to the mixer (ARC-15/26). ARC-34 (audit #13
 * rest): a real VFS bank hit PLAYED the original effect, so the action now
 * CONFIRMS it (return 1 -> the VM continues, ARC-19 host contract) instead
 * of halting the entry after a sound that actually ran; without a bank
 * entry the documented deterministic synth stand-in fires and the action
 * stays honestly UNVERIFIED (return 0 -> fail-closed halt + act_unverified
 * census — gate P2: no pseudo-success). Target validation still applies so
 * garbage operands are distinguishable from stand-in playback. */
static int game_vm_act_play_sound(void *u, int32_t obj, int32_t sound_id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs) return 0;
    int32_t dtx, dty;
    if (obj != 0 && !game_vm_obj_tile(gs, obj, &dtx, &dty)) return 0;
    if (obj != 0) {
        (void)arc_objact_note_sound(&gs->vm_objs, obj);   /* per-object census */
    }
    gs->vm_sounds_played++;
    return game_sfx_fire_script(gs, sound_id);
}

/* SAT 59 ChangeArtNum: real art swap on the live scene object (the same
 * field the corpse system retimes). mob_orig_aid keeps the original id so
 * save/restore still works. */
static int game_vm_act_change_art(void *u, int32_t obj, int32_t art_id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || art_id == 0) return 0;
    if (ARC_OBJACT_HANDLE(obj)) {
        if (arc_objact_change_art(&gs->vm_objs, obj, (uint32_t)art_id) != 0) return 0;
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) == 0 &&
            gs->rms_ref && o.map_slot >= 0 &&
            (size_t)o.map_slot < gs->rms_ref->mob_count) {
            gs->rms_ref->mob_meta[o.map_slot].art_id = (uint32_t)art_id;
            gs->rms_ref->mob_objs[o.map_slot].art_id = (uint32_t)art_id;
        }
        return 1;
    }
    int mi = game_vm_mob_index(gs, obj);
    if (mi < 0 || !gs->rms_ref) return 0;
    gs->rms_ref->mob_meta[mi].art_id = (uint32_t)art_id;
    gs->rms_ref->mob_objs[mi].art_id = (uint32_t)art_id;
    /* keep a script spawn's registry entry in sync on the art-id path — the
     * handle must keep resolving to the CURRENT art (gate P2)             */
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        if (gs->vm_objs.objs[i].active && gs->vm_objs.objs[i].map_slot == mi) {
            (void)arc_objact_change_art(&gs->vm_objs, gs->vm_objs.objs[i].handle,
                                        (uint32_t)art_id);
            break;
        }
    }
    return 1;
}

/* ARC-29 (audit #1 rest): resolve a NON-party effect target to a live map
 * mob. Script-object handles resolve through their registry slot (a pure
 * script object with map_slot < 0 has no scene HP model), combat handles and
 * art ids through game_vm_mob_index (unique-live rule, stale/ambiguous ->
 * nothing). Returns the mob index or -1 when no live mob backs the operand. */
static int game_vm_effect_mob_index(arc_game_session *gs, int32_t obj)
{
    if (!gs || !gs->rms_ref) return -1;
    if (obj == 1 || obj == gs->camp.cfg.p1_pc_handle) return -1;   /* party  */
    if (obj == 2 || obj == gs->camp.cfg.p2_companion_handle) return -1;
    int mi;
    if (ARC_OBJACT_HANDLE(obj)) {
        arc_objact_obj o;
        if (arc_objact_get(&gs->vm_objs, obj, &o) != 0) return -1;
        mi = o.map_slot;   /* -1: script-only object, no persistent HP pool   */
    } else {
        mi = game_vm_mob_index(gs, obj);
    }
    if (mi < 0 || (size_t)mi >= gs->rms_ref->mob_count ||
        (size_t)mi >= ARC_GAME_MAX_MOBS) {
        return -1;
    }
    return mi;
}

/* ARC-29: script-inflicted mob death — the same persistent effects the
 * combat death path applies (mob_hp 0 + corpse art + engaged-actor teardown
 * with the ARC-07 gate r4 ordering), minus kill XP: a scripted death is not
 * a party victory. Idempotent on an already-dead mob (corpse transform is
 * mask-based, cb_mob_actor is already 0 after the first death). */
static void game_vm_mob_death(arc_game_session *gs, size_t mi)
{
    gs->mob_hp[mi] = 0;
    set_mob_corpse_art(gs->rms_ref, mi);
    if (gs->cb_mob_actor[mi]) {
        (void)arc_combat_remove_actor(game_cb(gs), gs->cb_mob_actor[mi]);
        gs->cb_mob_actor[mi] = 0;
        game_combat_maybe_end(gs);
        /* binding + pinned cache entry go the destroy-path route (the r4
         * END/EXIT dispatch has run via maybe_end above): the binding id
         * carries the slot's CURRENT generation, so this removes exactly
         * the last binding; the pin release is a no-op when maybe_end
         * already dissolved it. */
        (void)arc_campaign_unbind_actor_script(&gs->camp, game_cb_mob_id(gs, mi));
        if (gs->cb_scr_hold[mi] && gs->scr_store) {
            arc_scr_store_release(gs->scr_store, gs->cb_scr_hold[mi]);
            gs->cb_scr_hold[mi] = NULL;
        }
    }
}

#define GAME_CB_PC_ID     1u
#define GAME_CB_P2_ID     2u

static arc_combat *game_cb(arc_game_session *gs)
{
    return &gs->camp.combat;
}

#if ARCPORT_HAVE_SDL
static void game_pc_cure_poison(arc_game_session *gs, arc_ui_hud_model *hm)
{
    if (!gs) return;
    gs->pc_poison_ticks = 0u;
    gs->pc_poison_accum_ms = 0u;
    if (hm) hm->pc_poisoned = 0;
    arc_combat *cb = game_cb(gs);
    arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
    if (pc) {
        for (int ei = 0; ei < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; ei++) {
            if (pc->effects[ei].active &&
                pc->effects[ei].type == ARC_COMBAT_EFFECT_POISON) {
                (void)arc_combat_remove_effect(cb, pc->effects[ei].id);
            }
        }
    }
}

static void game_pc_apply_poison(arc_game_session *gs, arc_ui_hud_model *hm, uint8_t ticks)
{
    if (!gs || !hm || hm->hp <= 0 || ticks == 0u) return;
    if (ticks > 15u) ticks = 15u;
    if (ticks > gs->pc_poison_ticks) gs->pc_poison_ticks = ticks;
    gs->pc_poison_accum_ms = 0u;
    hm->pc_poisoned = 1;
}
#endif

/* ARC-29 (audit #1 rest): kill now applies a REAL effect for every target
 * it answers: party pools for PC/companion, the persistent mob death path
 * for NPCs. A target with no pool behind it (unknown handle, pure script
 * object) is UNHANDLED (0) — the VM fails closed instead of running on with
 * a success that killed nothing. */
static int game_vm_act_kill(void *u, int32_t target)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    if (target == 1 || target == gs->camp.cfg.p1_pc_handle) {
        gs->hm_ref->hp = 0;
        arc_combat_actor *pc = arc_combat_get_actor(game_cb(gs), GAME_CB_PC_ID);
        if (pc) { pc->hp = 0; pc->dead = 1; }
        return 1;
    }
    if (target == 2 || target == gs->camp.cfg.p2_companion_handle) {
        gs->hm_ref->p2_hp = 0;
        arc_combat_actor *p2 = arc_combat_get_actor(game_cb(gs), GAME_CB_P2_ID);
        if (p2) { p2->hp = 0; p2->dead = 1; }
        return 1;
    }
    int mi = game_vm_effect_mob_index(gs, target);
    if (mi < 0) return 0;
    game_vm_mob_death(gs, (size_t)mi);
    return 1;
}

/* ARC-29: damage mirrors kill's target resolution — party pools for
 * PC/companion, the persistent mob pool (plus the engaged combat actor's
 * live hp) for NPCs, death processing at <= 0, UNHANDLED (0) otherwise. */
static int game_vm_act_damage(void *u, int32_t target, int32_t amount, int32_t dmg_type)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    if (amount < 0) amount = 0;
    if (target == 1 || target == gs->camp.cfg.p1_pc_handle) {
        if (dmg_type > 0 && amount > 0 &&
            ((gs->hm_ref->fate_pending >> (uint32_t)ARC_MT_FATE_RESIST_MAGICK) & 1u)) {
            (void)arc_mt_fate_take(&gs->hm_ref->fate_pending, ARC_MT_FATE_RESIST_MAGICK);
            gs->hm_ref->status_line = "Fate Point: Resisted magickal attack!";
            return 1;
        }
        if (dmg_type >= 0 && dmg_type < 5 && amount > 0) {
            int32_t dr = gs->hm_ref->pc_dr[dmg_type];
            if (dr > 95) dr = 95;
            if (dr > 0) {
                amount = (int32_t)(((int64_t)amount * (100 - dr)) / 100);
            }
        }
        int64_t sum = (int64_t)gs->hm_ref->hp - (int64_t)amount;
        if (sum < 0) sum = 0;
        if (sum > INT32_MAX) sum = INT32_MAX;
        gs->hm_ref->hp = (int)sum;
        arc_combat_actor *pc = arc_combat_get_actor(game_cb(gs), GAME_CB_PC_ID);
        if (pc) { pc->hp = gs->hm_ref->hp; if (pc->hp <= 0) pc->dead = 1; }
        return 1;
    }
    if (target == 2 || target == gs->camp.cfg.p2_companion_handle) {
        int64_t sum = (int64_t)gs->hm_ref->p2_hp - (int64_t)amount;
        if (sum < 0) sum = 0;
        if (sum > INT32_MAX) sum = INT32_MAX;
        gs->hm_ref->p2_hp = (int)sum;
        arc_combat_actor *p2 = arc_combat_get_actor(game_cb(gs), GAME_CB_P2_ID);
        if (p2) { p2->hp = gs->hm_ref->p2_hp; if (p2->hp <= 0) p2->dead = 1; }
        return 1;
    }
    int mi = game_vm_effect_mob_index(gs, target);
    if (mi < 0) return 0;
    /* hook r1: int64 arithmetic — mob_hp - amount must not underflow int
     * for extreme operands (amount up to INT32_MAX, negative int8 pools)  */
    int64_t dmg_sum = (int64_t)(int)gs->mob_hp[mi] - (int64_t)amount;
    int hp = (dmg_sum < 0) ? -1 : (int)dmg_sum;
    if (hp <= 0) {
        game_vm_mob_death(gs, (size_t)mi);
        return 1;
    }
    gs->mob_hp[mi] = (int8_t)hp;
    if (gs->cb_mob_actor[mi]) {
        arc_combat_actor *a = arc_combat_get_actor(game_cb(gs), gs->cb_mob_actor[mi]);
        if (a) { a->hp = hp; }
    }
    return 1;
}

static int game_vm_act_give_quest_xp(void *u, int32_t xp)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    int gain = (xp > 0) ? xp : 150;
    arc_ui_hud_model *hm = gs->hm_ref;
    int32_t cp_before = hm->pc_char_points;
    int levels = arc_prog_gain_xp(game_prog_rules_for(gs), gain, &hm->pc_xp,
                                  &hm->pc_level, &hm->pc_char_points, 1);
    int32_t cp_gained = hm->pc_char_points - cp_before;
    game_sync_progression_hud(gs, hm);
    if (levels > 0) {
        game_sfx_fire(gs, ARC_SFX_LEVELUP, hm->pc_level);      /* ARC-15 */
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Quest experience gained (+%d XP). LEVEL UP -> Level %d (+%d CP, press C)!",
                 gain, hm->pc_level, cp_gained);
    } else {
        snprintf(gs->status_buf, sizeof gs->status_buf, "Quest experience gained (+%d XP).", gain);
    }
    hm->status_line = gs->status_buf;
    return 1;
}

static int game_vm_act_create_item(void *u, int32_t proto_id, int32_t target)
{
    return game_vm_grant_item((arc_game_session *)u, proto_id, target);
}

/* ARC-29 (audit #1 rest): heal now distinguishes its target — PC pool for
 * the PC, companion pool for P2, the persistent mob pool (bounded by the
 * same .pro-derived max the combat path uses, mirrored into an engaged
 * combat actor) for live NPCs. The former "every non-P2 target heals the
 * PC" fallback is gone: a corpse (no resurrection model) and a target with
 * no pool behind it are UNHANDLED (0) — never a silent PC heal. */
static int game_vm_act_heal_hp(void *u, int32_t target, int32_t amount)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    arc_ui_hud_model *hm = gs->hm_ref;
    if (target == 1 || target == gs->camp.cfg.p1_pc_handle) {
        int64_t sum = (int64_t)hm->hp + (int64_t)amount;
        if (sum > (int64_t)hm->max_hp) sum = (int64_t)hm->max_hp;
        if (sum < 0) sum = 0;
        hm->hp = (int)sum;
        arc_combat_actor *pc = arc_combat_get_actor(game_cb(gs), GAME_CB_PC_ID);
        if (pc) { pc->hp = hm->hp; if (pc->hp <= 0) pc->dead = 1; }
        return 1;
    }
    if (target == 2 || target == gs->camp.cfg.p2_companion_handle) {
        int64_t sum = (int64_t)hm->p2_hp + (int64_t)amount;
        if (sum > (int64_t)hm->p2_max_hp) sum = (int64_t)hm->p2_max_hp;
        if (sum < 0) sum = 0;
        hm->p2_hp = (int)sum;
        arc_combat_actor *p2 = arc_combat_get_actor(game_cb(gs), GAME_CB_P2_ID);
        if (p2) { p2->hp = hm->p2_hp; if (p2->hp <= 0) p2->dead = 1; }
        return 1;
    }
    int mi = game_vm_effect_mob_index(gs, target);
    if (mi < 0 || gs->mob_hp[mi] <= 0) return 0;   /* corpse: not healable  */
    int mx = game_combat_mob_max_hp(gs, gs->rms_ref->mob_meta[mi].proto_num);
    if ((int)gs->mob_hp[mi] > mx) mx = (int)gs->mob_hp[mi];  /* never shrink */
    /* hook r1: int64 arithmetic — mob_hp + amount must not overflow int
     * for extreme operands (amount up to INT32_MAX) before the clamp      */
    int64_t heal_sum = (int64_t)(int)gs->mob_hp[mi] + (int64_t)amount;
    int hp = (heal_sum > mx) ? mx : (int)heal_sum;
    if (hp <= 0) {
        game_vm_mob_death(gs, (size_t)mi);
        return 1;
    }
    gs->mob_hp[mi] = (int8_t)hp;
    if (gs->cb_mob_actor[mi]) {
        arc_combat_actor *a = arc_combat_get_actor(game_cb(gs), gs->cb_mob_actor[mi]);
        if (a) { a->hp = hp; }
    }
    return 1;
}

/* ARC-29: only the PC has a fatigue pool in the host model (no companion or
 * NPC fatigue storage exists) — any other target is UNHANDLED (0) instead
 * of silently restoring the PC's fatigue (the old hook ignored the target
 * operand entirely). */
static int game_vm_act_heal_fatigue(void *u, int32_t target, int32_t amount)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    if (target != 1 && target != gs->camp.cfg.p1_pc_handle) return 0;
    arc_ui_hud_model *hm = gs->hm_ref;
    int64_t sum = (int64_t)hm->fatigue + (int64_t)amount;
    if (sum > (int64_t)hm->max_fatigue) sum = (int64_t)hm->max_fatigue;
    if (sum < 0) sum = 0;
    hm->fatigue = (int)sum;
    arc_combat_actor *pc = arc_combat_get_actor(game_cb(gs), GAME_CB_PC_ID);
    if (pc && !pc->dead) pc->fatigue = hm->fatigue;
    return 1;
}

static int game_vm_act_grant_fate(void *u, int32_t obj)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    gs->hm_ref->fate_points++;
    return 1;
}

static int game_vm_act_heal_poison(void *u, int32_t obj, int32_t amount)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || amount <= 0) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    if ((uint32_t)amount >= gs->pc_poison_ticks) {
        gs->pc_poison_ticks = 0u;
        gs->pc_poison_accum_ms = 0u;
        gs->hm_ref->pc_poisoned = 0;
    } else {
        gs->pc_poison_ticks = (uint8_t)(gs->pc_poison_ticks - (uint32_t)amount);
        gs->hm_ref->pc_poisoned = 1;
    }
    return 1;
}

static int game_vm_act_add_reputation(void *u, int32_t obj, int32_t rep_id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || rep_id < 0 || rep_id >= 64) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    gs->reputations_mask |= (1ULL << (uint32_t)rep_id);
    return 1;
}

static int game_vm_act_remove_reputation(void *u, int32_t obj, int32_t rep_id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || rep_id < 0 || rep_id >= 64) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    gs->reputations_mask &= ~(1ULL << (uint32_t)rep_id);
    return 1;
}

static int game_vm_act_add_blessing(void *u, int32_t obj, int32_t id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || obj <= 0 || id < 0 || id >= 64) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    gs->blessings_mask |= (1ULL << (uint32_t)id);
    return 1;
}

static int game_vm_act_remove_blessing(void *u, int32_t obj, int32_t id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || obj <= 0 || id < 0 || id >= 64) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    gs->blessings_mask &= ~(1ULL << (uint32_t)id);
    return 1;
}

static int game_vm_act_add_curse(void *u, int32_t obj, int32_t id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || obj <= 0 || id < 0 || id >= 64) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    gs->curses_mask |= (1ULL << (uint32_t)id);
    return 1;
}

static int game_vm_act_remove_curse(void *u, int32_t obj, int32_t id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || obj <= 0 || id < 0 || id >= 64) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    gs->curses_mask &= ~(1ULL << (uint32_t)id);
    return 1;
}

static int game_vm_act_destroy_item_named(void *u, int32_t obj, int32_t name_id)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || obj <= 0) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    return game_pc_destroy_item_named(gs, name_id);
}

static int game_vm_get_area(void *u, int32_t *out_area)
{
    if (!out_area) return 0;
    int32_t area = game_dsl_area_id(u);
    if (area == ARC_DLG_DSL_UNKNOWN) return 0;
    *out_area = area;
    return 1;
}

static int game_vm_get_stat(void *u, int32_t obj, int32_t stat_id, int32_t *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || !out || stat_id < 0 || stat_id >= 8) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    *out = gs->hm_ref->pc_stats[stat_id];
    return 1;
}

static int game_vm_get_skill(void *u, int32_t obj, int32_t skill_id, int32_t *out)
{
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref || !out || skill_id < 0 || skill_id >= 16) return 0;
    if (obj != 1 && obj != gs->camp.cfg.p1_pc_handle) return 0;
    *out = gs->hm_ref->pc_skill_ranks[skill_id];
    return 1;
}

static void game_vm_on_float_line(void *u, int32_t msg, int32_t obj)
{
    (void)obj;
    arc_game_session *gs = (arc_game_session *)u;
    if (!gs || !gs->hm_ref) return;
    snprintf(gs->status_buf, sizeof gs->status_buf, "NPC remark (#%d).", msg);
    gs->hm_ref->status_line = gs->status_buf;
}

/* ---- ARC-03 (audit #3): NPC combat runs through the arc_combat engine ----
 * The app layer used to resolve NPC attacks with fixed formulas (flat damage,
 * flat counter, flat +350 XP, flat 24 HP). Everything below only BUILDS actor
 * data from real state; initiative, AP gating, to-hit rolls, DR, death, and
 * counter damage are resolved exclusively by src/game/combat.c. */
#define GAME_CB_MOB_BASE  0x40000000u

/* Generational combat-mob ids (ARC-06 gate: stale-handle safety). Layout:
 * GAME_CB_MOB_BASE | gen<<12 | mob_index (index < 4096 = 12 bits, gen 16
 * bits; max id 0x4FFF_FFFF stays below ARC_OBJACT_HANDLE_BASE). Every NEW
 * arena registration of a slot bumps its generation, so a handle from a
 * previous engagement can never address whatever object recycles the slot
 * next. An exhausted generation never wraps: the slot retires after 65536
 * re-registrations (fail-safe, same policy as the objact slots). */
static uint32_t game_cb_mob_id(const arc_game_session *gs, size_t mi)
{
    return GAME_CB_MOB_BASE |
           ((uint32_t)(gs->cb_mob_gen[mi] & 0xFFFFu) << 12) |
           ((uint32_t)mi & 0xFFFu);
}
#define GAME_CB_MOB_HP_DEFAULT 18
/* ARC-20 (audit #3/#7): placeholder NPC combat stats. The real NPC stat bits
 * (critter 128..152) are wire-known but their semantics are UNVERIFIED
 * (D-070 / observation spike B-080) — named constants so measured values
 * drop in without an algorithm change (hash-of-proto-number removed). */
#define GAME_CB_MOB_SPEED_DEFAULT 5
#define GAME_CB_MOB_DMG_DEFAULT   3
#define GAME_CB_MOB_DR_DEFAULT    0

/* ARC-20 (audit #3/#7): per-critter max HP from the REAL .pro field (common
 * bit 26 "durability / base HP") resolved through the prototype registry,
 * clamped into the persistent int8 mob_hp range. No proto / no field -> the
 * documented placeholder default — hashing the proto NUMBER is not data. */
static int game_combat_mob_max_hp(const arc_game_session *gs, int32_t proto_num)
{
    arc_map_gameplay_fields gf;
    memset(&gf, 0, sizeof gf);
    if (gs && gs->protos_ref && proto_num > 0 &&
        arc_map_resolve_pro_gameplay(gs->protos_ref, proto_num, &gf) == ARC_FMT_OK) {
        return (int)arc_map_clamp_hp_field(&gf, 1, 127, GAME_CB_MOB_HP_DEFAULT);
    }
    return GAME_CB_MOB_HP_DEFAULT;
}

#if ARCPORT_HAVE_SDL /* ARC-19 gate P1: combat HUD/actor sync is driven by the
                      * SDL frame loop — unused in headless no-SDL builds    */
/* Display/pool bound that never undercuts a persisted HP value (saves written
 * before ARC-03 may carry pools above the derived maximum). */
static int game_combat_mob_pool_max(const arc_game_session *gs, size_t mi,
                                    int32_t proto_num)
{
    int mx = game_combat_mob_max_hp(gs, proto_num);
    int cur = gs ? (int)gs->mob_hp[mi] : 0;
    return cur > mx ? cur : mx;
}

/* Hover/display bound: a REGISTERED combat actor is authoritative — its
 * fixed max must not shrink with the current HP like the fallback bound
 * (gate round 12: 90/90 display vs a real 90/100 actor pool). */
static int game_combat_mob_display_max(const arc_game_session *gs, size_t mi,
                                       int32_t proto_num)
{
    if (gs) {
        const arc_combat_actor *a = arc_combat_get_actor_const(
            &((arc_game_session *)gs)->camp.combat,
            game_cb_mob_id(gs, mi));
        if (a) return a->max_hp;
    }
    return game_combat_mob_pool_max(gs, mi, proto_num);
}

static int game_tile_chebyshev(int x0, int y0, int x1, int y1)
{
    int dx = x1 - x0;
    int dy = y1 - y0;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    return (dx > dy) ? dx : dy;
}

enum {
    GAME_WCLASS_MELEE = 0,
    GAME_WCLASS_BOW = 1,
    GAME_WCLASS_THROWING = 2,
    GAME_WCLASS_FIREARM = 3
};

static int game_classify_weapon(const arc_map_gameplay_fields *wgf)
{
    if (!wgf || wgf->object_type != ARC_OBJ_TYPE_WEAPON || wgf->weapon_range <= 1) {
        return GAME_WCLASS_MELEE;
    }
    /* objfield.h: item_aptitude (<0 tech, >0 magick), inverse of HUD pc_aptitude */
    if (wgf->weapon_ammo_type <= 0 && wgf->weapon_ammo_consumption <= 0 &&
        wgf->item_aptitude >= 0) {
        return GAME_WCLASS_THROWING;
    }
    if (wgf->item_aptitude < 0 || wgf->weapon_ammo_type >= 2) {
        return GAME_WCLASS_FIREARM;
    }
    return GAME_WCLASS_BOW;
}

static int32_t game_weapon_ap_cost(int32_t weapon_speed)
{
    if (weapon_speed <= 0) return 0;
    if (weapon_speed >= 16) return 2;
    if (weapon_speed >= 12) return 3;
    if (weapon_speed >= 8) return 4;
    return 5;
}

static int game_p1_weapon_fields(const arc_game_session *gs, arc_map_gameplay_fields *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!gs || gs->eq_weapon_uid == 0 || !gs->invw) return 0;
    int32_t wh = arc_inv_find_uid(gs->invw, gs->eq_weapon_uid);
    if (wh == 0) return 0;
    return game_resolve_gameplay_fields(gs, arc_inv_pro_id(gs->invw, wh), out) == ARC_FMT_OK;
}

static int32_t game_p1_attack_range(const arc_game_session *gs)
{
    arc_map_gameplay_fields wgf;
    if (!game_p1_weapon_fields(gs, &wgf)) return 1;
    if (wgf.object_type != ARC_OBJ_TYPE_WEAPON || wgf.weapon_range <= 1) return 1;
    int32_t r = wgf.weapon_range;
    if (game_classify_weapon(&wgf) == GAME_WCLASS_THROWING &&
        gs->hm_ref && gs->hm_ref->pc_skill_ranks[3] >= 4) {
        r = (r * 3) / 2;
    }
    return (r > 30) ? 30 : r;
}

static int32_t game_critter_aid_weapon_range(uint32_t aid)
{
    uint32_t at = aid >> 28;
    if (at != ARC_OBJAID_TYPE_CRITTER && at != ARC_OBJAID_TYPE_UNIQUE_NPC) return 1;
    uint32_t w = aid & 0xFu;
    if (w == 8u) return 15;
    if (w == 9u) return 12;
    if (w == 10u) return 20;
    return 1;
}

static int32_t game_p2_attack_range(const arc_game_session *gs)
{
    if (!gs || !gs->rms_ref) return 1;
    return game_critter_aid_weapon_range(gs->rms_ref->rms.p2_base_aid);
}

static int game_mob_resolve_weapon(const arc_game_session *gs,
                                 const arc_map_mob_meta *m,
                                 arc_map_gameplay_fields *out)
{
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!gs || !m || m->inven_source <= 0 || gs->invensources.count == 0 || !gs->protos_ref) {
        return 0;
    }
    const arc_invensource_def *def = arc_invensource_find(&gs->invensources, m->inven_source);
    if (!def) return 0;
    int found = 0;
    int32_t best_rng = -1;
    int32_t best_dmg = -1;
    for (size_t i = 0; i < def->item_count; i++) {
        arc_map_gameplay_fields gf;
        if (def->items[i].proto_id <= 0) continue;
        if (arc_map_resolve_pro_gameplay(gs->protos_ref, def->items[i].proto_id, &gf) != ARC_FMT_OK) {
            continue;
        }
        if (gf.object_type != ARC_OBJ_TYPE_WEAPON) continue;
        int32_t r = (gf.weapon_range > 1) ? ((gf.weapon_range > 30) ? 30 : gf.weapon_range) : 1;
        if (!found || r > best_rng || (r == best_rng && gf.weapon_dmg_max > best_dmg)) {
            *out = gf;
            best_rng = r;
            best_dmg = gf.weapon_dmg_max;
            found = 1;
        }
    }
    return found;
}

static int32_t game_mob_attack_range(const arc_game_session *gs, const arc_map_mob_meta *m)
{
    arc_map_gameplay_fields wgf;
    if (game_mob_resolve_weapon(gs, m, &wgf) && wgf.weapon_range > 1) {
        return (wgf.weapon_range > 30) ? 30 : wgf.weapon_range;
    }
    if (m) {
        return game_critter_aid_weapon_range(m->art_id);
    }
    return 1;
}

static int game_find_or_consume_ammo(arc_game_session *gs, arc_ui_hud_model *hm,
                                     int32_t req_ammo_type, int32_t need_qty,
                                     int consume, int32_t *out_total)
{
    if (out_total) *out_total = 0;
    if (!gs || !hm || need_qty <= 0) return 1;
    int32_t total = 0;
    size_t icnt = hm->inv_count < GAME_INV_CAP ? hm->inv_count : GAME_INV_CAP;
    for (size_t i = 0; i < icnt; i++) {
        uint32_t uid = gs->inv_uids[i];
        int match = 0;
        int32_t qty = 1;
        arc_map_gameplay_fields agf;
        int32_t h = (uid != 0 && gs->invw) ? arc_inv_find_uid(gs->invw, uid) : 0;
        if (h != 0 &&
            game_resolve_gameplay_fields(gs, arc_inv_pro_id(gs->invw, h), &agf) == ARC_FMT_OK &&
            agf.object_type == ARC_OBJ_TYPE_AMMO) {
            if (req_ammo_type <= 0 || agf.ammo_type == req_ammo_type || agf.ammo_type == 0) {
                match = 1;
                qty = arc_inv_quantity(gs->invw, h);
                if (qty < 1) qty = 1;
            }
        } else if (hm->inv_items[i]) {
            if (req_ammo_type == 1 && strstr(hm->inv_items[i], "Arrow")) match = 1;
            else if (req_ammo_type >= 2 && strstr(hm->inv_items[i], "Bullet")) match = 1;
            if (match && h != 0) {
                int32_t qh = arc_inv_quantity(gs->invw, h);
                if (qh > 1) qty = qh;
            }
        }
        if (match) total += qty;
    }
    if (out_total) *out_total = total;
    if (total < need_qty) return 0;
    if (!consume) return 1;
    int32_t rem = need_qty;
    for (size_t i = 0; i < hm->inv_count && i < GAME_INV_CAP && rem > 0;) {
        uint32_t uid = gs->inv_uids[i];
        int match = 0;
        arc_map_gameplay_fields agf;
        int32_t h = (uid != 0 && gs->invw) ? arc_inv_find_uid(gs->invw, uid) : 0;
        if (h != 0 &&
            game_resolve_gameplay_fields(gs, arc_inv_pro_id(gs->invw, h), &agf) == ARC_FMT_OK &&
            agf.object_type == ARC_OBJ_TYPE_AMMO) {
            match = (req_ammo_type <= 0 || agf.ammo_type == req_ammo_type || agf.ammo_type == 0);
        } else if (hm->inv_items[i]) {
            if (req_ammo_type == 1 && strstr(hm->inv_items[i], "Arrow")) match = 1;
            else if (req_ammo_type >= 2 && strstr(hm->inv_items[i], "Bullet")) match = 1;
        }
        if (!match) { i++; continue; }
        if (h != 0 && gs->invw) {
            int32_t q = arc_inv_quantity(gs->invw, h);
            if (q < 1) q = 1;
            if (q > rem && arc_inv_set_quantity(gs->invw, h, q - rem) == ARC_INV_OK) {
                rem = 0;
                break;
            }
            if (arc_inv_remove(gs->invw, h) == ARC_INV_OK) {
                arc_inv_destroy(gs->invw, h);
                game_inv_view_remove_uid(gs, hm, uid);
                rem = (q >= rem) ? 0 : (rem - q);
                continue;
            }
        }
        game_inv_view_remove_idx(gs, hm, i);
        rem -= 1;
    }
    if (out_total) *out_total = (total > need_qty) ? (total - need_qty) : 0;
    return (rem == 0);
}

static int game_pc_encumbrance_tier(const arc_ui_hud_model *hm)
{
    if (!hm) return 0;
    int32_t max_wt = (hm->pc_max_wt > 0) ? hm->pc_max_wt : 4000;
    int32_t cur_wt = hm->pc_cur_wt;
    if (cur_wt * 2 <= max_wt) return 0;
    if (cur_wt * 4 <= max_wt * 3) return 1;
    if (cur_wt <= max_wt) return 2;
    return 3;
}

/* (Re)sync the PC actor from the live HUD state (stats may have changed since
 * the last engagement). AP stays engine-owned once registered. */
static void game_combat_sync_pc(arc_game_session *gs, arc_ui_hud_model *hm)
{
    arc_combat *cb = game_cb(gs);
    if (hm->hp <= 0) {
        /* A dead PC never fights: the registered actor (if any) stays
         * dead-flagged so the engine rejects his actions and the turn
         * order skips him — registration must not revive anyone (gate
         * round 2). */
        arc_combat_actor *dead_pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
        if (dead_pc) { dead_pc->hp = 0; dead_pc->dead = 1; }
        return;
    }
    arc_combat_actor *pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
    arc_combat_fighter_desc d;
    memset(&d, 0, sizeof d);
    d.controller   = ARC_COMBAT_CTRL_P1;
    d.speed        = arc_combat_arcanum_dx_speed(hm->pc_stats[2]);
    {
        static const int32_t k_enc_spd_pen[4] = { 0, 1, 2, 4 };
        int et = game_pc_encumbrance_tier(hm);
        d.speed -= k_enc_spd_pen[et];
        if (d.speed < 2) d.speed = 2;
    }
    d.ap_refill    = 5;                                  /* §18 PC=5 AP       */
    d.hp           = hm->hp;
    d.max_hp       = hm->max_hp > 0 ? hm->max_hp : 1;
    d.max_fatigue  = hm->max_fatigue;
    d.fatigue      = hm->fatigue;
    /* Stat-derived weapon base: the ENGINE rolls to-hit/crit/DR on top.
     * ARC-20 (audit #3/#7): the equipped main-hand weapon's REAL .pro damage
     * range (weapon bits 100/101) adds its mid damage — resolved through the
     * equipped INSTANCE uid, never through the display name. */
    arc_map_gameplay_fields wgf;
    int has_wep = game_p1_weapon_fields(gs, &wgf);
    int wclass = has_wep ? game_classify_weapon(&wgf) : GAME_WCLASS_MELEE;
    int32_t wep_dmg = (has_wep && wgf.object_type == ARC_OBJ_TYPE_WEAPON)
                          ? arc_map_weapon_mid_damage(&wgf) : 0;
    int32_t sr = (wclass == GAME_WCLASS_BOW) ? hm->pc_skill_ranks[0] :
                 (wclass == GAME_WCLASS_THROWING) ? hm->pc_skill_ranks[3] :
                 (wclass == GAME_WCLASS_FIREARM) ? hm->pc_skill_ranks[13] :
                 hm->pc_skill_ranks[2];
    if (wclass == GAME_WCLASS_BOW || wclass == GAME_WCLASS_FIREARM) {
        d.base_damage = 2 + sr * 2 + hm->pc_stats[6] / 4 + wep_dmg;
        d.to_hit_mod  = sr * 3 - 2 + (hm->pc_stats[6] - 8);
        int32_t rp = 4 - (sr / 2) - (hm->pc_stats[6] >= 12 ? 1 : 0);
        d.range_penalty_per_tile = (rp > 1) ? rp : 1;
    } else {
        d.base_damage = (wclass == GAME_WCLASS_MELEE
            ? (9 + arc_combat_arcanum_str_dmg_bonus(hm->pc_stats[0]))
            : (4 + hm->pc_stats[0] / 2)) + sr * 2 + wep_dmg;
        d.to_hit_mod  = sr * 3 - 2 + (hm->pc_stats[2] - 8) / 2;
        d.range_penalty_per_tile = (wclass == GAME_WCLASS_THROWING)
                                     ? ((sr >= 2) ? 1 : 2) : 0;
    }
    if (d.base_damage < 1) d.base_damage = 1;
    d.attack_cost_ap = has_wep ? game_weapon_ap_cost(wgf.weapon_speed) : 0;
    if (has_wep && wgf.weapon_min_str > 0 && hm->pc_stats[0] < wgf.weapon_min_str) {
        int32_t shortfall = wgf.weapon_min_str - hm->pc_stats[0];
        d.to_hit_mod -= shortfall * 5;
        d.crit_miss_mod += shortfall * 2;
        if (d.attack_cost_ap == 0) d.attack_cost_ap = 4;
        if (d.attack_cost_ap < 5) d.attack_cost_ap += 1;
    }
    /* HUD/DSL aptitude is -100 Magick..+100 Tech; negate to +Magick..-Tech polarity. */
    int32_t mt_apt = -(int32_t)((hm->pc_aptitude != 0) ? hm->pc_aptitude : hm->aptitude);
    if (wclass == GAME_WCLASS_FIREARM && mt_apt > 10) {
        d.crit_miss_mod += mt_apt / 5;
    }
    if (has_wep && wgf.weapon_fatigue_max > 0) {
        d.fatigue_damage = (wgf.weapon_fatigue_min + wgf.weapon_fatigue_max) / 2;
    }
    int32_t pc_dr[5] = { 0 };
    game_recalc_pc_equipment_stats(gs, hm, pc_dr);
    int32_t dx_ac = (hm->pc_stats[2] > 10) ? (hm->pc_stats[2] - 10) : 0;
    d.armor_class = hm->pc_ac + dx_ac + hm->pc_skill_ranks[1] * 2;
    d.dr_normal = pc_dr[0];
    d.dr_fire = pc_dr[1];
    d.dr_electrical = pc_dr[2];
    d.dr_poison = pc_dr[3];
    d.called_shot = (int32_t)gs->p1_called_shot;
    if (gs->eq_weapon_uid == 0 || !has_wep) {
        gs->eq_weapon_hp_uid = 0;
        gs->eq_weapon_hp = 0;
        gs->eq_weapon_max_hp = 0;
    } else if (wgf.hp_pts > 0) {
        if (gs->eq_weapon_hp_uid != gs->eq_weapon_uid ||
            gs->eq_weapon_max_hp != wgf.hp_pts) {
            gs->eq_weapon_hp_uid = gs->eq_weapon_uid;
            gs->eq_weapon_max_hp = wgf.hp_pts;
            gs->eq_weapon_hp = wgf.hp_pts;
        }
        d.weapon_max_hp = gs->eq_weapon_max_hp;
        d.weapon_hp = gs->eq_weapon_hp;
    } else {
        gs->eq_weapon_hp_uid = gs->eq_weapon_uid;
        gs->eq_weapon_max_hp = 0;
        gs->eq_weapon_hp = 0;
    }
    d.backstab_bonus_pct = (gs->p1_prowling && wclass == GAME_WCLASS_MELEE)
                               ? (25 + hm->pc_skill_ranks[4] * 15) : 0;
    d.attack_range = game_p1_attack_range(gs);
    if (!pc) {
        arc_combat_actor a;
        if (arc_combat_actor_from_desc(&a, GAME_CB_PC_ID, "PC", &d) == ARC_COMBAT_OK &&
            arc_combat_add_actor(cb, &a) == ARC_COMBAT_OK) {
            /* Registration stamps the real HUD fatigue: a drained pool
             * (0) registers UNCONSCIOUS, not "full pool" — the desc
             * default interprets 0 as unset (gate round 7). */
            arc_combat_actor *fresh = arc_combat_get_actor(cb, GAME_CB_PC_ID);
            if (fresh) {
                fresh->fatigue = hm->fatigue;
                fresh->max_fatigue = hm->max_fatigue;
                fresh->weapon_max_hp = d.weapon_max_hp;
                fresh->weapon_hp = d.weapon_hp;
                if (hm->fatigue <= 0) fresh->unconscious = 1;
            }
        }
    } else {
        /* Fatigue/status are engine-owned while the actor lives — they are
         * only re-seeded from the loaded state on a dead->living revive
         * (gate round 6: a plain re-interaction must neither undo engine
         * fatigue changes nor wipe unconsciousness). */
        if (pc->dead && d.hp > 0) {
            pc->fatigue = d.fatigue;
            pc->max_fatigue = d.max_fatigue;
            pc->unconscious = 0;
            pc->weapon_dropped = 0;
            pc->dead = 0;
        }
        pc->speed = d.speed; pc->hp = d.hp; pc->max_hp = d.max_hp;
        pc->base_damage = d.base_damage; pc->to_hit_mod = d.to_hit_mod;
        pc->attack_range = d.attack_range;
        pc->attack_cost_ap = d.attack_cost_ap;
        pc->range_penalty_per_tile = d.range_penalty_per_tile;
        pc->crit_miss_mod = d.crit_miss_mod;
        pc->fatigue_damage = d.fatigue_damage;
        pc->armor_class = d.armor_class;
        pc->dr[ARC_DMG_NORMAL]     = d.dr_normal;
        pc->dr[ARC_DMG_FIRE]       = d.dr_fire;
        pc->dr[ARC_DMG_ELECTRICAL] = d.dr_electrical;
        pc->dr[ARC_DMG_POISON]     = d.dr_poison;
        pc->called_shot = d.called_shot;
        pc->weapon_max_hp = d.weapon_max_hp;
        pc->weapon_hp = d.weapon_hp;
        pc->backstab_bonus_pct = d.backstab_bonus_pct;
    }
}

/* Companion (Virgil) as a registered P2-controlled actor. */
static void game_combat_sync_p2(arc_game_session *gs, arc_ui_hud_model *hm)
{
    arc_combat *cb = game_cb(gs);
    if (hm->p2_hp <= 0) {
        /* Unconscious/dead companions are UNREGISTERED: they neither act
         * nor get revived by a fresh registration (gate round 2). */
        (void)arc_combat_remove_actor(cb, GAME_CB_P2_ID);
        return;
    }
    arc_combat_actor *p2 = arc_combat_get_actor(cb, GAME_CB_P2_ID);
    arc_combat_fighter_desc d;
    memset(&d, 0, sizeof d);
    d.controller   = ARC_COMBAT_CTRL_P2;
    d.speed        = 9 + hm->pc_level / 4;
    d.ap_refill    = 5;
    d.hp           = hm->p2_hp;
    d.max_hp       = hm->p2_max_hp > 0 ? hm->p2_max_hp : 1;
    d.base_damage  = 5 + hm->pc_level / 4;
    d.attack_range = game_p2_attack_range(gs);
    d.range_penalty_per_tile = (d.attack_range > 1) ? 2 : 0;
    if (!p2) {
        arc_combat_actor a;
        if (arc_combat_actor_from_desc(&a, GAME_CB_P2_ID, "Virgil", &d) == ARC_COMBAT_OK) {
            (void)arc_combat_add_actor(cb, &a);
        }
    } else {
        p2->speed = d.speed; p2->hp = d.hp; p2->max_hp = d.max_hp;
        p2->base_damage = d.base_damage;
        p2->attack_range = d.attack_range;
        p2->range_penalty_per_tile = d.range_penalty_per_tile;
        /* Living companions act again (gate rounds 3/4: `dead` follows the
         * synced pool; other combat states persist — they are not wiped by
         * the next interaction). */
        p2->dead = 0;
    }
}

/* Find-or-register the combat actor for mob index `mi` and refresh its pools
 * from the persistent mob_hp storage. Returns 0 when the mob cannot fight. */
static uint32_t game_combat_mob_actor(arc_game_session *gs, size_t mi,
                                      const arc_map_mob_meta *m,
                                      const char *mname)
{
    arc_combat *cb = game_cb(gs);
    uint32_t id = game_cb_mob_id(gs, mi);
    arc_combat_actor *a = arc_combat_get_actor(cb, id);
    arc_map_gameplay_fields mwgf;
    int has_mw = game_mob_resolve_weapon(gs, m, &mwgf);
    if (!a) {
        /* fresh registration: NEW generation -> handles of the slot's
         * previous engagement stay dead forever (ARC-06 gate). An exhausted
         * generation (65536 re-registrations of ONE slot) REFUSES instead of
         * wrapping — a wrapped gen would re-issue a dead handle (fail-safe
         * retirement, same policy as the objact slots).                 */
        uint32_t nxt = (uint32_t)gs->cb_mob_gen[mi] + 1u;
        if (nxt > 0xFFFFu) {
            return 0;   /* slot retired: engagement fails, world untouched  */
        }
        gs->cb_mob_gen[mi] = (uint16_t)nxt;
        id = game_cb_mob_id(gs, mi);
        int32_t proto = m ? m->proto_num : 0;
        /* ARC-20 (audit #3/#7): speed/damage/DR are the NAMED placeholder
         * constants — the hash-of-the-proto-number derivation is gone (the
         * real NPC stat-bit semantics are UNVERIFIED, D-070/B-080, see the
         * GAME_CB_MOB_*_DEFAULT block). max_hp IS the real .pro bit-26 field
         * via game_combat_mob_pool_max above. */
        arc_combat_fighter_desc d;
        memset(&d, 0, sizeof d);
        d.controller   = ARC_COMBAT_CTRL_AI;
        d.speed        = GAME_CB_MOB_SPEED_DEFAULT;
        d.ap_refill    = 4;                              /* §18 Thug=4 AP     */
        d.max_hp       = game_combat_mob_pool_max(gs, mi, proto);
        d.hp           = gs->mob_hp[mi] > 0 ? gs->mob_hp[mi] : d.max_hp;
        d.base_damage  = GAME_CB_MOB_DMG_DEFAULT +
                         (gs->opt_difficulty == 1 ? 2 : (gs->opt_difficulty == 2 ? -1 : 0));
        d.dr_normal    = GAME_CB_MOB_DR_DEFAULT;
        d.attack_range = game_mob_attack_range(gs, m);
        d.range_penalty_per_tile = (d.attack_range > 1) ? 2 : 0;
        if (has_mw) {
            int32_t mapc = game_weapon_ap_cost(mwgf.weapon_speed);
            if (mapc > 4) mapc = 4; /* stay <= mob ap_refill (4) so TB never deadlocks */
            d.attack_cost_ap = mapc;
            if (mwgf.weapon_fatigue_max > 0) {
                d.fatigue_damage = (mwgf.weapon_fatigue_min + mwgf.weapon_fatigue_max) / 2;
            }
        }
        if (gs->xp_critter_mes) {
            int32_t clv = (d.max_hp >= 15) ? (d.max_hp / 12) : 0;
            int32_t xpb = mes_lookup_int(gs->xp_critter_mes, clv, 0);
            if (xpb > 0) d.xp_bounty = xpb;
        }
        arc_combat_actor built;
        if (arc_combat_actor_from_desc(&built, id, mname, &d) != ARC_COMBAT_OK) {
            return 0;
        }
        if (m) { built.x = m->tx; built.y = m->ty; } /* ARC-09: range gate */
        if (arc_combat_add_actor(cb, &built) != ARC_COMBAT_OK &&
            arc_combat_actor_count(cb) >= ARC_COMBAT_MAX_ACTORS) {
            return 0; /* arena full: engagement fails, world state untouched  */
        }
        a = arc_combat_get_actor(cb, id);
        if (!a) return 0;
        gs->cb_mob_actor[mi] = id;
    } else {
        a->hp = gs->mob_hp[mi] > 0 ? gs->mob_hp[mi] : a->hp;
        a->attack_range = game_mob_attack_range(gs, m);
        a->range_penalty_per_tile = (a->attack_range > 1) ? 2 : 0;
        if (has_mw) {
            int32_t mapc = game_weapon_ap_cost(mwgf.weapon_speed);
            if (mapc > 4) mapc = 4;
            a->attack_cost_ap = mapc;
            a->fatigue_damage = (mwgf.weapon_fatigue_max > 0)
                                    ? ((mwgf.weapon_fatigue_min + mwgf.weapon_fatigue_max) / 2)
                                    : 0;
        }
        if (m) { a->x = m->tx; a->y = m->ty; }
    }
    return a->active && !a->dead ? id : 0;
}

/* --- ARC-07: actor script bindings for combat attachment points ----------- */

/* Bind every engaged mob's dialog script (ScriptArray dialog id) to its combat
 * actor id for the combat's duration, then send SAP_FIRST_HEARTBEAT once per
 * binding. The scr_store cache entries are PINNED (fetch/release bracket), so
 * the borrowed arc_scr pointers stay live until game_combat_scripts_end(). */
static void game_combat_bind_mob_scripts(arc_game_session *gs)
{
    if (!gs || !gs->scr_store || !gs->rms_ref) return;
    size_t mn = gs->rms_ref->mob_count;
    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
    int bound_new = 0;
    for (size_t mi = 0; mi < mn; mi++) {
        if (!gs->cb_mob_actor[mi] || gs->cb_scr_hold[mi]) continue;
        int32_t sid = gs->rms_ref->mob_meta[mi].dialog_script_id;
        if (sid <= 0) continue;
        arc_cache_entry *sce = NULL;
        if (arc_scr_store_fetch(gs->scr_store, sid, &sce) != ARC_SCRVFS_OK || !sce) {
            continue;
        }
        const arc_scr *scr = arc_scr_store_script(sce);
        if (scr &&
            arc_campaign_bind_actor_script(&gs->camp, gs->cb_mob_actor[mi], scr) ==
                ARC_CAMPAIGN_OK) {
            gs->cb_scr_hold[mi] = sce;
            bound_new = 1;
            /* Late joiner: when the fight is ALREADY running, the new
             * binding missed the engagement's SAP_START/ENTER_COMBAT sweep
             * — fire both points for THIS actor directly (the fresh-start
             * path runs bind with mode still NONE, so on_combat_begin
             * covers everyone there exactly once).                     */
            if (arc_combat_get_mode(game_cb(gs)) != ARC_COMBAT_MODE_NONE) {
                arc_vm_result br;
                (void)arc_campaign_fire_actor(&gs->camp, gs->cb_mob_actor[mi],
                                              SAP_START_COMBAT,
                                              gs->camp.cfg.p1_pc_handle, &br);
                (void)arc_campaign_fire_actor(&gs->camp, gs->cb_mob_actor[mi],
                                              SAP_ENTER_COMBAT,
                                              gs->camp.cfg.p1_pc_handle, &br);
            }
            continue;
        }
        arc_scr_store_release(gs->scr_store, sce);
    }
    if (bound_new) {
        arc_campaign_on_heartbeat(&gs->camp, 1);
    }
}
#endif /* ARCPORT_HAVE_SDL (combat mob display/sync/bind block)            */

/* Fire SAP_END_COMBAT + SAP_EXIT_COMBAT at every bound actor, drop the
 * bindings and unpin the held script cache entries (arena reset paths:
 * map change / travel / save load). */
static void game_combat_scripts_end(arc_game_session *gs)
{
    if (!gs) return;
    /* gate r6 (reentrancy): an END/EXIT script may destroy the last foe and
     * re-enter game_combat_maybe_end -> scripts_end MID-SWEEP. The mode is
     * already NONE here, but the sweep must also defend in itself — a
     * nested call is a flat no-op (the outer sweep unbinds everything
     * after the scripts return), never a second END dispatch.           */
    if (gs->cb_scripts_ending) return;
    gs->cb_scripts_ending = 1;
    /* end the combat MODE before dispatching END/EXIT: scripts fired during
     * the sweep may destroy remaining actors and re-enter
     * game_combat_maybe_end -> scripts_end. With the mode already NONE the
     * inner maybe_end is a no-op — no double SAP_END/EXIT for the last
     * actor, no mid-sweep binding wipe (gate reentrancy finding).       */
    (void)arc_combat_set_mode(game_cb(gs), ARC_COMBAT_MODE_NONE);
    arc_campaign_on_combat_end(&gs->camp);
    arc_campaign_clear_actor_scripts(&gs->camp);
    if (gs->scr_store) {
        for (size_t mi = 0; mi < ARC_GAME_MAX_MOBS; mi++) {
            if (gs->cb_scr_hold[mi]) {
                arc_scr_store_release(gs->scr_store, gs->cb_scr_hold[mi]);
                gs->cb_scr_hold[mi] = NULL;
            }
        }
    }
    gs->cb_scripts_ending = 0;
}

#if ARCPORT_HAVE_SDL /* ARC-19 gate P1: slot unbind rides SDL UI flows —
                      * unused in headless no-SDL builds                     */
/* ARC-07 (gate r3): a killed script object's binding + pinned cache entry
 * must go with it — even while the combat continues. Otherwise a recycled
 * spawn slot keeps the predecessor's script bound (stale heartbeats) and a
 * new object in that slot can never bind (the old pin blocks it). */
static void game_combat_unbind_mob_slot(arc_game_session *gs, size_t mi,
                                        uint32_t actor_id)
{
    if (!gs->cb_scr_hold[mi]) return;
    if (gs->scr_store) {
        arc_scr_store_release(gs->scr_store, gs->cb_scr_hold[mi]);
    }
    gs->cb_scr_hold[mi] = NULL;
    (void)arc_campaign_unbind_actor_script(&gs->camp, actor_id);
}
#endif /* ARCPORT_HAVE_SDL (combat mob slot unbind)                        */

/* ARC-07 (gate r2): REGULAR combat end — the killing interaction left no
 * living mob actor: fire SAP_END_COMBAT + SAP_EXIT_COMBAT and unbind right
 * here instead of waiting for the arena reset (map change / travel / load).
 * Also drops the combat mode so the next engagement re-fires the combat
 * BEGIN lifecycle points. */
static void game_combat_maybe_end(arc_game_session *gs)
{
    arc_combat *cb = game_cb(gs);
    if (arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) return;
    for (size_t mi = 0; mi < ARC_GAME_MAX_MOBS; mi++) {
        if (gs->cb_mob_actor[mi] && gs->mob_hp[mi] > 0) return;  /* fighting */
    }
    game_combat_scripts_end(gs);
    (void)arc_combat_set_mode(cb, ARC_COMBAT_MODE_NONE);
}

static void game_start_combat_with_mob(arc_game_session *gs, int mi)
{
    if (!gs) return;
#if ARCPORT_HAVE_SDL
    if (!gs->rms_ref || !gs->hm_ref || mi < 0 ||
        (size_t)mi >= gs->rms_ref->mob_count || (size_t)mi >= ARC_GAME_MAX_MOBS ||
        gs->mob_hp[mi] <= 0) {
        if (gs->hm_ref) {
            gs->hm_ref->status_line = "Your words provoked combat!";
        }
        return;
    }
    const arc_map_mob_meta *m = &gs->rms_ref->mob_meta[mi];
    if (m->object_type != ARC_OBJ_TYPE_NPC) {
        gs->hm_ref->status_line = "Your words provoked combat!";
        return;
    }
    arc_ui_hud_model *hm = gs->hm_ref;
    char mname[64];
    copy_mob_name_str(gs, m, mname, sizeof mname, "Hostile");
    arc_combat *cb = game_cb(gs);
    game_combat_sync_pc(gs, hm);
    game_combat_sync_p2(gs, hm);
    uint32_t mob_id = game_combat_mob_actor(gs, (size_t)mi, m, mname);
    if (mob_id == 0u) {
        hm->status_line = "Your words provoked combat!";
        return;
    }
    int was_in_combat = (arc_combat_get_mode(cb) != ARC_COMBAT_MODE_NONE);
    game_combat_bind_mob_scripts(gs);
    if (!gs->cb_mob_actor[mi]) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%s was destroyed before the fight began.", mname);
        hm->status_line = gs->status_buf;
        return;
    }
    int tb = hm->combat_tb;
    (void)arc_combat_set_mode(cb, tb ? ARC_COMBAT_MODE_TB : ARC_COMBAT_MODE_RT);
    if (tb && arc_combat_current_actor(cb) == 0u) {
        (void)arc_combat_tb_start(cb);
    }
    if (!was_in_combat) {
        arc_campaign_on_combat_begin(&gs->camp, tb);
    }
    game_combat_maybe_end(gs);
    if (!gs->cb_mob_actor[mi] || arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%s was destroyed before the fight began.", mname);
        hm->status_line = gs->status_buf;
        return;
    }
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "%s turns hostile! Combat started.", mname);
    hm->status_line = gs->status_buf;
#else
    (void)mi;
    if (gs->hm_ref) {
        gs->hm_ref->status_line = "Your words provoked combat!";
    }
#endif
}

#if ARCPORT_HAVE_SDL /* ARC-19 gate P1: the arena reset rides SDL UI flows  */
/* Full combat-arena reset (map change / travel / save load): every mob
 * actor is dropped AND the PC/P2 actors are unregistered, so the restored
 * HUD state is the single source for the next registration — no combat
 * state (fatigue, status, AP) leaks across a load (gate round 7). */
static void game_combat_clear_mobs(arc_game_session *gs)
{
    arc_combat *cb = game_cb(gs);
    /* ARC-07: combat lifecycle attachment points fire before the bindings
     * (and their pinned script entries) go away. */
    game_combat_scripts_end(gs);
    /* ARC-06 gate P1: this is also the map-change/travel/load reset — the
     * scene arrays are rebuilt WITHOUT script spawns, so every live script
     * object is retired here; a stale handle must never alias a foreign
     * object through an outdated map_slot index.                       */
    for (int i = 0; i < ARC_OBJACT_MAX; i++) {
        if (gs->vm_objs.objs[i].active) {
            int32_t oh = gs->vm_objs.objs[i].handle;
            gs->vm_objs.objs[i].map_slot = -1;
            (void)arc_objact_destroy(&gs->vm_objs, oh);
        }
    }
    for (size_t mi = 0; mi < ARC_GAME_MAX_MOBS; mi++) {
        if (gs->cb_mob_actor[mi]) {
            (void)arc_combat_remove_actor(cb, gs->cb_mob_actor[mi]);
            gs->cb_mob_actor[mi] = 0;
        }
    }
    (void)arc_combat_remove_actor(cb, GAME_CB_PC_ID);
    (void)arc_combat_remove_actor(cb, GAME_CB_P2_ID);
    /* ARC-09: a full arena reset kills every sustained spell link —
     * permanent summon actors (never tracked in cb_mob_actor[]) are
     * removed with the arena, and every maintained hold drops instead of
     * draining fatigue for effects that no longer exist. */
    for (uint32_t ai = 0; ai < ARC_COMBAT_MAX_ACTORS; ai++) {
        if (cb->actors[ai].active && cb->actors[ai].id >= ARC_MT_SUMMON_ID_BASE) {
            (void)arc_combat_remove_actor(cb, cb->actors[ai].id);
        }
    }
    (void)arc_mt_break_all_concentration(&gs->camp.mt_state);
    (void)arc_combat_set_mode(cb, ARC_COMBAT_MODE_NONE);
    gs->cb_sim_ms = 0;
}
#endif /* ARCPORT_HAVE_SDL (combat mob sync/bind/clear block)               */

/* ARC-11: persistent travel-mob store (identity-keyed; see travel.h). File
 * scope so the save/load flow can reset and serialize it with the session:
 * loading a save ALWAYS starts a new timeline (the store is reset even when
 * the save predates the manifest), and saving persists the mob history —
 * EVERY record kind (dead, looted AND merely wounded: a wound must survive
 * a save/load round trip exactly like it survives a travel), most recent
 * first, bounded to the newest 512 records (~7 KiB in the 64 KiB sidecar). */
static arc_travel_mob_store s_travel_mobs;
#define ARC_TRAVEL_MOB_SAVE_MAX 512

/* ARC-22 (audit #5): a journey suspended at a playable encounter transition
 * (game_travel_world_map -> game_travel_journey_pump). File-scope like
 * s_travel_mobs: nothing about a pending journey is world-visible — the
 * party, map and clock are only mutated at ARRIVAL — so it needs no session
 * save field; a new session / save load starts a new timeline and drops it. */
static arc_travel_journey s_travel_j;
static int s_travel_j_active;
/* ARC-31 (audit #5): the live ambush. "Fight" fields REAL foes (dynamic
 * scene mobs built from the loaded map window's hostile protos; ARC-03
 * combat lifecycle + ARC-24 AI + ARC-20 .pro HP) and the COMBAT outcome
 * resolves the journey: all foes down -> FOUGHT stop costs; break-off /
 * party overrun -> FLED detour. No abstract journey_resolve() without a
 * fight anymore. The slot list is bounded by the fixed spawn ring. */
#define GAME_TRAVEL_ENC_MAX 8
static int s_travel_enc_active;
static int s_travel_enc_victory_pending;
#if ARCPORT_HAVE_SDL /* slot list is only touched by the SDL fight/poll flows */
static size_t s_travel_enc_slots[GAME_TRAVEL_ENC_MAX];
#endif
static int s_travel_enc_n;

/* ARC-11: data-driven world travel table — defined OUTSIDE the SDL block so
 * the unguarded start-state worldmap entry in game_session_init and headless
 * no-SDL builds both see it (ARC-19 gate P1: -Werror no-SDL).
 * ARC-22 (audit #5): PRODUCTION caller of the ARC-11 table parser — the
 * gameplay table is the VFS rule table `rules\travel.mes` (port-authored
 * pipe format, one `name|tx|ty|pin_dx|pin_dy|region|danger` per line)
 * loaded fail-closed via arc_travel_table_load_buf: a missing/invalid
 * table keeps the 6 compiled defaults (ARC-21 rule-loader style). */
static arc_travel_table s_travel_table;
static int s_travel_table_ready;
/* ARC-31: VISIBLE fail-closed fallback for the travel data source — the
 * world map tells the player when the compiled default routes are in force
 * (no valid `rules\travel.mes` overlay was adopted) instead of silently
 * playing the 6 defaults. There is deliberately NO census-format adoption
 * here (unlike ARC-30): worldmap.md §2 records the world-map/encounter
 * tables (`WorldMap\WorldMap.mes`, Rules `WMap_Rnd`) with ALL value fields,
 * keys and weights UNVERIFIED (S18a/S18e) — no byte-truth census exists to
 * adopt, and inventing a key layout would violate the spec boundary. */
static int s_travel_table_adopted;

static const arc_travel_table *game_travel_table(void)
{
    if (!s_travel_table_ready) {
        (void)arc_travel_table_load_buf(&s_travel_table, NULL, 0);
        s_travel_table_ready = 1;
    }
    return &s_travel_table;
}

/* One-time VFS rule-table load (called from game_session_init, which owns
 * the vfs). A repeat call is a no-op — the table never changes mid-run. */
static void game_travel_table_init(arc_vfs *v)
{
    if (s_travel_table_ready) return;
    size_t len = 0;
    void *raw = v ? arc_vfs_read(v, "rules\\travel.mes", &len, NULL, 0) : NULL;
    /* ARC-31: adoption verdict from the LOAD RESULT (a valid overlay whose
     * values equal the compiled defaults is still ADOPTED — never derived
     * from a value diff); drives the VISIBLE fallback note in
     * game_world_map_open. */
    s_travel_table_adopted = 0;
    (void)arc_travel_table_load_buf_adopted(
        &s_travel_table, raw ? (const char *)raw : NULL, raw ? len : 0,
        &s_travel_table_adopted);
    free(raw);
    s_travel_table_ready = 1;
}

/* ARC-11: live journey plan (duration / danger / encounter checks) for the
 * world map UI — real computed values instead of a fixed "+1 day". Core form
 * (also usable during session init, before any window state exists). */
static void game_travel_update_plan_m(arc_ui_hud_model *hm, int src_tx,
                                      int src_ty)
{
    if (!hm) return;
    const arc_travel_table *tt = game_travel_table();
    hm->world_map_dest_count = tt->count;
    arc_travel_plan plan;
    if (hm->world_map_cursor < 0 || hm->world_map_cursor >= tt->count ||
        arc_travel_plan_for(tt, src_tx, src_ty,
                            hm->world_map_cursor, &plan) != 0) {
        hm->world_travel_ready = 0;
        return;
    }
    hm->world_travel_ready  = 1;
    hm->world_travel_days   = plan.days;
    hm->world_travel_hours  = plan.hours;
    hm->world_travel_mins   = plan.mins;
    hm->world_travel_checks = plan.checks;
    hm->world_travel_danger = plan.danger;
}

static int init_vfs_ui_font(arc_vfs *v, const char *path, int32_t kern, int32_t space_adv,
                            uint8_t **out_raw, size_t *out_len,
                            arc_art *out_art, arc_ui_font *out_ui)
{
    if (!v || !path || !out_raw || !out_len || !out_art || !out_ui) return -1;
    size_t len = 0;
    uint8_t *raw = (uint8_t *)arc_vfs_read(v, path, &len, NULL, 0);
    if (!raw || len == 0 || arc_art_open(raw, len, out_art) != ARC_FMT_OK) {
        free(raw);
        return -1;
    }
    int32_t code_map[ARC_UI_FONT_CODE_COUNT];
    arc_ui_font_map_clear(code_map);
    for (int c = 33; c < 256; c++) {
        int32_t fi = (out_art->hdr.frames >= 256u) ? c : (c - 31);
        if (fi >= 0 && (uint32_t)fi < out_art->hdr.frames) {
            code_map[c] = fi;
        }
    }
    if (arc_ui_font_init(out_ui, out_art, code_map, kern, space_adv) != ARC_UI_OK) {
        free(raw);
        memset(out_art, 0, sizeof *out_art);
        return -1;
    }
    *out_raw = raw;
    *out_len = len;
    return 0;
}

static void game_session_init(arc_game_session *gs, arc_vfs *v,
                              arc_real_map_vfs_scene *rms_vfs,
                              arc_ui_hud *hud, arc_ui_hud_model *hm,
                              const char *start_state, const char *save_dir, int live_splash)
{
    if (!gs || !v || !hud || !hm) return;
    memset(gs, 0, sizeof *gs);
    arc_fow_init(&gs->fow);
    arc_weather_init(&gs->weather, 0xA4CA9041u);
#if ARCPORT_HAVE_SDL
    gs->splash_au_voice = -1;
    gs->music_cur_idx = gs->music_fade_idx = -1;
    gs->music_slots[0].voice = gs->music_slots[1].voice = -1;
#else
    (void)live_splash;
#endif
    /* ARC-11: a new session starts a new timeline — persistent travel-mob
     * history from a previous game must not leak into this one (the store
     * is file-scoped because the save/load flow manages it with the
     * session). */
    arc_travel_mob_store_reset(&s_travel_mobs);
    /* ARC-22: new session -> drop any journey suspended at a playable
     * encounter, and load the VFS travel rule table (fail-closed onto the
     * compiled defaults — see game_travel_table_init). */
    s_travel_j_active = 0;
    memset(&s_travel_j, 0, sizeof s_travel_j);
    s_travel_enc_active = 0; /* ARC-31: a new session fields no ambush   */
    s_travel_enc_victory_pending = 0;
    s_travel_enc_n = 0;
    game_travel_table_init(v);
    /* ARC-26: cache the VFS sound rules (music/samples/voice) and prime
     * the SFX sample bank — fail-closed onto the ARC-15 stand-ins. */
    gs->vfs_borrowed = v;
    game_snd_rules_init(gs, v);
    gs->hm_ref = hm;
    gs->hud_ref = hud;
    gs->rms_ref = rms_vfs;              /* ARC-06: real spawn target        */
    arc_objact_init(&gs->vm_objs);      /* ARC-06: script object registry   */
    gs->screen = ARC_GAME_MAIN_MENU;
    gs->dlg_reaction = 50;
    gs->active_dlg_mob_idx = -1;
    gs->last_hover_cx = -1;
    gs->last_hover_cy = -1;
    snprintf(gs->custom_name, sizeof gs->custom_name, "Living One");
    gs->custom_race = 0;
    gs->custom_bg   = 0;
    resolve_default_save_dir(gs->save_dir, sizeof gs->save_dir, save_dir);
    game_refresh_save_slots(gs);

    /* Load real .art fonts for HUD, floating dialogue, NPC card titles & front-end menus */
    if (init_vfs_ui_font(v, "art\\interface\\arialb12font.art", 1, 6,
                         &gs->font_body_raw, &gs->font_body_len,
                         &gs->font_body_art, &gs->font_body_ui) == 0) {
        arc_ui_hud_set_font(hud, &gs->font_body_ui);
    }

    if (init_vfs_ui_font(v, "art\\interface\\morph30font.art", 0, 10,
                         &gs->font_menu_raw, &gs->font_menu_len,
                         &gs->font_menu_art, &gs->font_menu_ui) == 0) {
        gs->have_menu_font = 1;
    }

    if (init_vfs_ui_font(v, "art\\interface\\newtimes16font.art", 0, 7,
                         &gs->font_dlg_raw, &gs->font_dlg_len,
                         &gs->font_dlg_art, &gs->font_dlg_ui) == 0 ||
        init_vfs_ui_font(v, "art\\interface\\flare14font.art", 1, 6,
                         &gs->font_dlg_raw, &gs->font_dlg_len,
                         &gs->font_dlg_art, &gs->font_dlg_ui) == 0) {
        gs->have_dlg_font = 1;
        arc_ui_hud_set_dlg_font(hud, &gs->font_dlg_ui);
    }

    if (init_vfs_ui_font(v, "art\\interface\\morph15font.art", 1, 6,
                         &gs->font_title_raw, &gs->font_title_len,
                         &gs->font_title_art, &gs->font_title_ui) == 0) {
        gs->have_title_font = 1;
        arc_ui_hud_set_title_font(hud, &gs->font_title_ui);
    }

    /* Load front-end .art screens */
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\splash2.art", 0, &gs->art_splash, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\mainmenuback.art", 0, &gs->art_mainmenu, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\singleplayerback.art", 0, &gs->art_singleplayer, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\optionsmenuback.art", 0, &gs->art_options_bg, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\charcreatetopbar.art", 0, &gs->art_char_top, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\pregencharacterbase.art", 0, &gs->art_char_base, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\createcharacterbase.art", 0, &gs->art_custom_base, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\charcreatebottombar.art", 0, &gs->art_char_bot, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\backbut.art", 0, &gs->art_back_but, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\nextbut.art", 0, &gs->art_next_but, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\barter.art", 0, &gs->art_barter, NULL);
    (void)load_vfs_art_slice_alloc(v, "art\\interface\\saveloadbackground.art", 0, &gs->art_saveload, NULL);

    for (int i = 0; i < 12; i++) {
        (void)load_vfs_bmp_slice(v, k_pregen_specs[i].portrait_bmp, &gs->art_portraits[i]);
    }
    (void)load_vfs_bmp_slice(v, "portrait\\NPCVirg.bmp", &gs->art_virgil_port);
    {
        static const char * const k_merch_ports[6] = {
            "portrait\\HUM3_b.bmp",
            "portrait\\DWM2_b.bmp",
            "portrait\\HUM2_b.bmp",
            "portrait\\GNM1_b.bmp",
            "portrait\\HUF2_b.bmp",
            "portrait\\HUF1_b.bmp"
        };
        for (int mi = 0; mi < 6; mi++) {
            (void)load_vfs_bmp_slice(v, k_merch_ports[mi], &gs->art_merchant_ports[mi]);
        }
        gs->art_merchant_port = gs->art_merchant_ports[0];
    }
    (void)load_vfs_bmp_slice(v, "worldmap\\map_zoomed.bmp", &gs->skin.wmap_continent);

    /* Load HUD interface skin .art files */
    #define LOAD_SKIN_SLICE(field, path) \
        do { \
            uint32_t *px_ptr = NULL; \
            if (load_vfs_art_slice_alloc(v, (path), 0, &gs->skin.field, &px_ptr) == 0 && px_ptr) { \
                if (gs->skin_px_count < ARC_SKIN_PX_MAX) gs->skin_px_owned[gs->skin_px_count++] = px_ptr; \
                else { free(px_ptr); memset(&gs->skin.field, 0, sizeof gs->skin.field); } \
            } \
        } while (0)
    LOAD_SKIN_SLICE(inttop,          "art\\interface\\inttop.art");
    LOAD_SKIN_SLICE(intbotom,        "art\\interface\\intbotom.art");
    LOAD_SKIN_SLICE(redvial,         "art\\interface\\redvial.art");
    LOAD_SKIN_SLICE(bluvial,         "art\\interface\\bluvial.art");
    LOAD_SKIN_SLICE(follower_frame,  "art\\interface\\followerframe.art");
    LOAD_SKIN_SLICE(dialogue_window, "art\\interface\\dialoguewindow.art");
    LOAD_SKIN_SLICE(pdoll,           "art\\interface\\pdoll.art");
    LOAD_SKIN_SLICE(inventor,        "art\\interface\\inventor.art");
    LOAD_SKIN_SLICE(char_maint,      "art\\interface\\char_maint.art");
    LOAD_SKIN_SLICE(skills_win,      "art\\interface\\skills_window.art");
    LOAD_SKIN_SLICE(tech_win,        "art\\interface\\char_skill_tech.art");
    LOAD_SKIN_SLICE(spells_win,      "art\\interface\\char_spells.art");
    LOAD_SKIN_SLICE(char_plus,       "art\\interface\\char_plus.art");
    LOAD_SKIN_SLICE(char_minus,      "art\\interface\\char_minus.art");
    LOAD_SKIN_SLICE(char_htft_plus,  "art\\interface\\char_htftplus.art");
    LOAD_SKIN_SLICE(char_htft_minus, "art\\interface\\char_htftminus.art");
    LOAD_SKIN_SLICE(skil_add,        "art\\interface\\skiladdbut.art");
    LOAD_SKIN_SLICE(skil_minus,      "art\\interface\\skilminusbut.art");
    LOAD_SKIN_SLICE(book_side,       "art\\interface\\book_side.art");
    LOAD_SKIN_SLICE(book_main,       "art\\interface\\book_main.art");
    LOAD_SKIN_SLICE(map_main,        "art\\interface\\mapmain.art");
    LOAD_SKIN_SLICE(options_base,    "art\\interface\\optionsbase.art");
    LOAD_SKIN_SLICE(lns_papr,        "art\\interface\\lns_papr.art");
    LOAD_SKIN_SLICE(opt_lens,        "art\\interface\\optionspclens.art");
    LOAD_SKIN_SLICE(opt_mini,        "art\\interface\\optionminibackground.art");
    LOAD_SKIN_SLICE(pc_win_cvr,      "art\\interface\\pcwincvr.art");
    LOAD_SKIN_SLICE(wp_cover,        "art\\interface\\wp_cover.art");
    LOAD_SKIN_SLICE(skills_btn,      "art\\interface\\skills_button.art");
    LOAD_SKIN_SLICE(schem_btn,       "art\\interface\\schematics_button.art");
    LOAD_SKIN_SLICE(spells_btn,      "art\\interface\\spells_button.art");
    LOAD_SKIN_SLICE(combat_btn,      "art\\interface\\combat_button.art");
    LOAD_SKIN_SLICE(wmap_btn,        "art\\interface\\wmap_but.art");
    LOAD_SKIN_SLICE(tmap_btn,        "art\\interface\\tmap_but.art");
    LOAD_SKIN_SLICE(char_btn,        "art\\interface\\char_but.art");
    LOAD_SKIN_SLICE(invn_btn,        "art\\interface\\invn_but.art");
    LOAD_SKIN_SLICE(log_btn,         "art\\interface\\log_but.art");
    LOAD_SKIN_SLICE(sk_sub_btn[0],   "art\\interface\\combat_but.art");
    LOAD_SKIN_SLICE(sk_sub_btn[1],   "art\\interface\\thieving_but.art");
    LOAD_SKIN_SLICE(sk_sub_btn[2],   "art\\interface\\social_but.art");
    LOAD_SKIN_SLICE(sk_sub_btn[3],   "art\\interface\\technological_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[0], "art\\interface\\anatomical_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[1], "art\\interface\\chemistry_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[2], "art\\interface\\electrical_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[3], "art\\interface\\explosives_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[4], "art\\interface\\gunsmithy_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[5], "art\\interface\\mechanical_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[6], "art\\interface\\smithy_but.art");
    LOAD_SKIN_SLICE(tech_sub_btn[7], "art\\interface\\therapeutics_but.art");
    LOAD_SKIN_SLICE(spelltech_add,   "art\\interface\\spelltech_add.art");
    LOAD_SKIN_SLICE(spelltech_minus, "art\\interface\\spelltech_minus.art");
    LOAD_SKIN_SLICE(done_big,        "art\\interface\\done_big.art");
    LOAD_SKIN_SLICE(cncl_big,        "art\\interface\\cncl_big.art");
    LOAD_SKIN_SLICE(big_grn_l,       "art\\interface\\big_grn_l.art");
    LOAD_SKIN_SLICE(big_grn_r,       "art\\interface\\big_grn_r.art");
    LOAD_SKIN_SLICE(cycle_l,         "art\\interface\\mpcycleleftbutton.art");
    LOAD_SKIN_SLICE(cycle_r,         "art\\interface\\mpcyclerightbutton.art");
    LOAD_SKIN_SLICE(map_whole_btn,   "art\\interface\\mapwholebut.art");
    LOAD_SKIN_SLICE(map_zoom_btn,    "art\\interface\\mapzoombut.art");
    LOAD_SKIN_SLICE(map_travel_btn,  "art\\interface\\maptravelbut.art");
    LOAD_SKIN_SLICE(log_tab[0],      "art\\interface\\tab_aquests.art");
    LOAD_SKIN_SLICE(log_tab[1],      "art\\interface\\tab_rumors.art");
    LOAD_SKIN_SLICE(log_tab[2],      "art\\interface\\tab_cquests.art");
    LOAD_SKIN_SLICE(log_tab[3],      "art\\interface\\tab_kills.art");
    LOAD_SKIN_SLICE(log_tab[4],      "art\\interface\\tab_reps.art");
    LOAD_SKIN_SLICE(log_tab[5],      "art\\interface\\tab_bless.art");
    LOAD_SKIN_SLICE(pageturn_l,      "art\\interface\\pageturn_l.art");
    LOAD_SKIN_SLICE(pageturn_r,      "art\\interface\\pageturn_r.art");
    LOAD_SKIN_SLICE(ap_green,        "art\\interface\\ap_green.art");
    LOAD_SKIN_SLICE(ap_orange,       "art\\interface\\ap_orange.art");
    LOAD_SKIN_SLICE(ap_red,          "art\\interface\\ap_red.art");
    LOAD_SKIN_SLICE(endturn_btn,     "art\\interface\\endturn_but.art");
    LOAD_SKIN_SLICE(fate_btn,        "art\\interface\\fatebut.art");
    LOAD_SKIN_SLICE(hkslt[0],        "art\\interface\\hkslt0.art");
    LOAD_SKIN_SLICE(hkslt[1],        "art\\interface\\hkslt1.art");
    LOAD_SKIN_SLICE(hkslt[2],        "art\\interface\\hkslt2.art");
    LOAD_SKIN_SLICE(hkslt[3],        "art\\interface\\hkslt3.art");
    LOAD_SKIN_SLICE(hkslt[4],        "art\\interface\\hkslt4.art");
    LOAD_SKIN_SLICE(hkslt[5],        "art\\interface\\hkslt5.art");
    LOAD_SKIN_SLICE(hkslt[6],        "art\\interface\\hkslt6.art");
    LOAD_SKIN_SLICE(hkslt[7],        "art\\interface\\hkslt7.art");
    LOAD_SKIN_SLICE(hkslt[8],        "art\\interface\\hkslt8.art");
    LOAD_SKIN_SLICE(hkslt[9],        "art\\interface\\hkslt9.art");
    LOAD_SKIN_SLICE(cursor_art,      "art\\interface\\cursor.art");
    /* Paperdoll 9 equipment slot covers & Use/Drop arches */
    LOAD_SKIN_SLICE(cvr_helmet,      "art\\interface\\cvr_helmet.art");
    LOAD_SKIN_SLICE(cvr_medalion,    "art\\interface\\cvr_medalion.art");
    LOAD_SKIN_SLICE(cvr_gauntlet,    "art\\interface\\cvr_gauntlet.art");
    LOAD_SKIN_SLICE(cvr_weapon,      "art\\interface\\cvr_weapon.art");
    LOAD_SKIN_SLICE(cvr_armor,       "art\\interface\\cvr_armor.art");
    LOAD_SKIN_SLICE(cvr_shield,      "art\\interface\\cvr_shield.art");
    LOAD_SKIN_SLICE(cvr_ring1,       "art\\interface\\cvr_ring1.art");
    LOAD_SKIN_SLICE(cvr_ring2,       "art\\interface\\cvr_ring2.art");
    LOAD_SKIN_SLICE(cvr_boot,        "art\\interface\\cvr_boot.art");
    LOAD_SKIN_SLICE(use_box,         "art\\interface\\use_box_on.art");
    LOAD_SKIN_SLICE(drop_box,        "art\\interface\\drop_on.art");
    /* Real inventory item sprites (art\item\i_*.art) */
    LOAD_SKIN_SLICE(item_ring,       "art\\item\\gbring.art");
    LOAD_SKIN_SLICE(item_coat,       "art\\item\\i_blacksuit_m.art");
    LOAD_SKIN_SLICE(item_dagger,     "art\\item\\i_dagger01.art");
    LOAD_SKIN_SLICE(item_sword,      "art\\item\\i_1hsword01.art");
    LOAD_SKIN_SLICE(item_pistol,     "art\\item\\i_pistol01.art");
    LOAD_SKIN_SLICE(item_leather,    "art\\item\\i_basicleather_m.art");
    LOAD_SKIN_SLICE(item_boots,      "art\\item\\i_boots.art");
    LOAD_SKIN_SLICE(item_salve,      "art\\item\\i_potionheallight.art");
    LOAD_SKIN_SLICE(item_restorer,   "art\\item\\i_fatigue_restore.art");
    LOAD_SKIN_SLICE(item_note,       "art\\item\\i_note.art");
    LOAD_SKIN_SLICE(item_jacket,     "art\\item\\i_blackjacket_m.art");
    LOAD_SKIN_SLICE(item_lockpicks,  "art\\item\\i_lockpicks.art");
    LOAD_SKIN_SLICE(item_gears,      "art\\item\\i_large_gears.art");
    LOAD_SKIN_SLICE(item_spring,     "art\\item\\i_large_spring.art");
    LOAD_SKIN_SLICE(item_can,        "art\\item\\i_metalcan.art");
    LOAD_SKIN_SLICE(item_muffler,    "art\\item\\i_enginemuffler.art");
    LOAD_SKIN_SLICE(item_parts,      "art\\item\\i_parts.art");
    LOAD_SKIN_SLICE(item_shield,     "art\\item\\i_shield01.art");
    LOAD_SKIN_SLICE(item_helmet,     "art\\item\\helmet.art");
    LOAD_SKIN_SLICE(item_gauntlet,   "art\\item\\i_gauntlet01.art");
    LOAD_SKIN_SLICE(item_shovel,     "art\\item\\i_shovel.art");
    LOAD_SKIN_SLICE(item_coal,       "art\\item\\i_coal.art");
    LOAD_SKIN_SLICE(item_saltpeter,  "art\\item\\i_saltpeter.art");
    LOAD_SKIN_SLICE(item_glassjar,   "art\\item\\i_glassjar.art");
    LOAD_SKIN_SLICE(item_plates,     "art\\item\\i_metal_plates.art");
    /* Authentic Paperdoll sprites (art\item\p_*.art) */
    LOAD_SKIN_SLICE(paper_suit,      "art\\item\\p_blacksuit_m.art");
    LOAD_SKIN_SLICE(paper_suit_s,    "art\\item\\p_blacksuit_s.art");
    LOAD_SKIN_SLICE(paper_jacket,    "art\\item\\p_blackjacket_m.art");
    LOAD_SKIN_SLICE(paper_leather,   "art\\item\\p_basicleather_m.art");
    LOAD_SKIN_SLICE(paper_chain,     "art\\item\\p_classicchain_m.art");
    LOAD_SKIN_SLICE(paper_plate,     "art\\item\\standardplate_m.art");
    LOAD_SKIN_SLICE(paper_robe,      "art\\item\\p_plainrobe_m.art");
    LOAD_SKIN_SLICE(paper_dagger,    "art\\item\\p_dagger01.art");
    LOAD_SKIN_SLICE(paper_sword,     "art\\item\\p_1hsword01.art");
    LOAD_SKIN_SLICE(paper_2hsword,   "art\\item\\p_2hsword01.art");
    LOAD_SKIN_SLICE(paper_pistol,    "art\\item\\p_pistol01.art");
    LOAD_SKIN_SLICE(paper_bow,       "art\\item\\p_bow01.art");
    LOAD_SKIN_SLICE(paper_axe,       "art\\item\\p_axe01.art");
    LOAD_SKIN_SLICE(paper_staff,     "art\\item\\p_staff01.art");
    LOAD_SKIN_SLICE(paper_mace,      "art\\item\\p_hammer01.art");
    /* Gauges, needles, spell icons & skill action buttons */
    for (int af = 0; af < 21; af++) {
        uint32_t *px_ptr = NULL;
        if (load_vfs_art_slice_alloc(v, "art\\interface\\align.art", af, &gs->skin.align_frames[af], &px_ptr) == 0 && px_ptr) {
            if (gs->skin_px_count < ARC_SKIN_PX_MAX) {
                gs->skin_px_owned[gs->skin_px_count++] = px_ptr;
            } else {
                free(px_ptr);
                gs->skin.align_frames[af] = (arc_ui_art_slice){ NULL, 0, 0 };
            }
        }
    }
    gs->skin.align_needle = gs->skin.align_frames[10];
    LOAD_SKIN_SLICE(mt_apt_needle,   "art\\interface\\mt_apt.art");
    LOAD_SKIN_SLICE(skil_gauge,      "art\\interface\\skilgauge.art");
    LOAD_SKIN_SLICE(spell_icon[0],   "art\\interface\\s_conveyance1.art");
    LOAD_SKIN_SLICE(spell_icon[1],   "art\\interface\\s_goodnecro1.art");
    LOAD_SKIN_SLICE(spell_icon[2],   "art\\interface\\s_fire1.art");
    LOAD_SKIN_SLICE(spell_icon[3],   "art\\interface\\s_force1.art");
    LOAD_SKIN_SLICE(spell_icon[4],   "art\\interface\\s_summoning1.art");
    LOAD_SKIN_SLICE(skl_heal_btn,    "art\\interface\\skl_heal.art");
    LOAD_SKIN_SLICE(skl_repair_btn,  "art\\interface\\skl_repair.art");
    /* Schematics / Crafting, Loot / Container & Sleep / Rest screens */
    LOAD_SKIN_SLICE(schematic_base,  "art\\interface\\schematic_base.art");
    LOAD_SKIN_SLICE(schem_lens,      "art\\interface\\schm_pc_lens.art");
    LOAD_SKIN_SLICE(schem_title[0],  "art\\interface\\schemtitle_herbal.art");
    LOAD_SKIN_SLICE(schem_title[1],  "art\\interface\\schemtitle_chemical.art");
    LOAD_SKIN_SLICE(schem_title[2],  "art\\interface\\schemtitle_gunsmith.art");
    LOAD_SKIN_SLICE(schem_title[3],  "art\\interface\\schemtitle_smithy.art");
    LOAD_SKIN_SLICE(schem_page[0],   "art\\interface\\heal_lite_scheme.art");
    LOAD_SKIN_SLICE(schem_page[1],   "art\\interface\\charges_scheme.art");
    LOAD_SKIN_SLICE(schem_page[2],   "art\\interface\\revolver_schem.art");
    LOAD_SKIN_SLICE(schem_page[3],   "art\\interface\\sword_of_balance_scheme.art");
    LOAD_SKIN_SLICE(combine_btn,     "art\\interface\\combinebutt.art");
    LOAD_SKIN_SLICE(loot_base,       "art\\interface\\loot.art");
    LOAD_SKIN_SLICE(lns_loot,        "art\\interface\\lns_loot.art");
    LOAD_SKIN_SLICE(cont_body,       "art\\interface\\cont_body.art");
    LOAD_SKIN_SLICE(takeall_btn,     "art\\interface\\takeallbutt.art");
    LOAD_SKIN_SLICE(sleep_main,      "art\\interface\\slp_main.art");
    LOAD_SKIN_SLICE(sleep_base,      "art\\interface\\sleep_base.art");
    /* Wave 3: Town Map, Written Media, Barter, Fate Popup, Follower Menu, Rollouts & HUD Gauges */
    LOAD_SKIN_SLICE(tmp_day,         "art\\interface\\tmp_day.art");
    LOAD_SKIN_SLICE(tmp_nght,        "art\\interface\\tmp_nght.art");
    LOAD_SKIN_SLICE(mm_loc,          "art\\interface\\mm_loc.art");
    LOAD_SKIN_SLICE(mm_ques,         "art\\interface\\mm_ques.art");
    LOAD_SKIN_SLICE(mm_chest,        "art\\interface\\mm_chest.art");
    LOAD_SKIN_SLICE(mm_skull,        "art\\interface\\mm_skull.art");
    LOAD_SKIN_SLICE(mm_note,         "art\\interface\\mm_note.art");
    LOAD_SKIN_SLICE(mm_wayp,         "art\\interface\\mm_wayp.art");
    LOAD_SKIN_SLICE(mmb_chest,       "art\\interface\\mmb_chest.art");
    LOAD_SKIN_SLICE(mmb_note,        "art\\interface\\mmb_note.art");
    LOAD_SKIN_SLICE(mmb_ques,        "art\\interface\\mmb_ques.art");
    LOAD_SKIN_SLICE(mmb_skull,       "art\\interface\\mmb_skull.art");
    LOAD_SKIN_SLICE(writen_sidebar,  "art\\interface\\writensidebar.art");
    LOAD_SKIN_SLICE(note_bg,         "art\\interface\\notebackground.art");
    LOAD_SKIN_SLICE(book_bg,         "art\\interface\\bookbackground.art");
    LOAD_SKIN_SLICE(news_bg,         "art\\interface\\newsbackground.art");
    LOAD_SKIN_SLICE(tele_bg,         "art\\interface\\telebackground.art");
    LOAD_SKIN_SLICE(wrtn_larrow,     "art\\interface\\wrtnbooklarro.art");
    LOAD_SKIN_SLICE(wrtn_rarrow,     "art\\interface\\wrtnbookrarro.art");
    LOAD_SKIN_SLICE(barter_base,     "art\\interface\\barter.art");
    LOAD_SKIN_SLICE(lns_bart,        "art\\interface\\lns_bart.art");
    LOAD_SKIN_SLICE(lil_accept,      "art\\interface\\lil_accept.art");
    LOAD_SKIN_SLICE(lil_cancel,      "art\\interface\\lil_cancel.art");
    LOAD_SKIN_SLICE(fate_base,       "art\\interface\\fate_base.art");
    LOAD_SKIN_SLICE(follower_cmd_menu,"art\\interface\\follwercomandmenu.art");
    LOAD_SKIN_SLICE(follower_hp_bar, "art\\interface\\followerframe_hp.art");
    LOAD_SKIN_SLICE(follower_ft_bar, "art\\interface\\followerframe_ft.art");
    LOAD_SKIN_SLICE(spell_ro,        "art\\interface\\spell_ro.art");
    LOAD_SKIN_SLICE(skill_rot,       "art\\interface\\skill_rot.art");
    LOAD_SKIN_SLICE(splslt,          "art\\interface\\splslt1.art");
    LOAD_SKIN_SLICE(skl_all[0],      "art\\interface\\skl_pickpocket.art");
    LOAD_SKIN_SLICE(skl_all[1],      "art\\interface\\skl_picklock.art");
    LOAD_SKIN_SLICE(skl_all[2],      "art\\interface\\skl_traps.art");
    LOAD_SKIN_SLICE(skl_all[3],      "art\\interface\\skl_silentmove.art");
    LOAD_SKIN_SLICE(skl_all[4],      "art\\interface\\skl_conceal.art");
    LOAD_SKIN_SLICE(skl_all[5],      "art\\interface\\skl_heal.art");
    LOAD_SKIN_SLICE(skl_all[6],      "art\\interface\\skl_repair.art");
    LOAD_SKIN_SLICE(skl_all[7],      "art\\interface\\skl_combine.art");
    LOAD_SKIN_SLICE(schem_tab[0],    "art\\interface\\anatomical_tab.art");
    LOAD_SKIN_SLICE(schem_tab[1],    "art\\interface\\chemistry_tab.art");
    LOAD_SKIN_SLICE(schem_tab[2],    "art\\interface\\electrical_tab.art");
    LOAD_SKIN_SLICE(schem_tab[3],    "art\\interface\\explosives_tab.art");
    LOAD_SKIN_SLICE(schem_tab[4],    "art\\interface\\gunsmithy_tab.art");
    LOAD_SKIN_SLICE(schem_tab[5],    "art\\interface\\mechanical_tab.art");
    LOAD_SKIN_SLICE(schem_tab[6],    "art\\interface\\smithy_tab.art");
    LOAD_SKIN_SLICE(schem_tab[7],    "art\\interface\\theraputics_tab.art");
    LOAD_SKIN_SLICE(schem_have_item, "art\\interface\\schem_have_item.art");
    LOAD_SKIN_SLICE(clk_timestrip,   "art\\interface\\clk_timestrip.art");
    LOAD_SKIN_SLICE(timepnts,        "art\\interface\\timepnts.art");
    LOAD_SKIN_SLICE(xp_gauge,        "art\\interface\\xp_gaugemag.art");
    LOAD_SKIN_SLICE(xp_pip,          "art\\interface\\xp_pip1.art");
    LOAD_SKIN_SLICE(saveload_lens,   "art\\interface\\saveloadpclens.art");
    LOAD_SKIN_SLICE(saveshot_cover,  "art\\interface\\saveshotcover.art");
    LOAD_SKIN_SLICE(char_on,         "art\\interface\\char_on.art");
    LOAD_SKIN_SLICE(invn_on,         "art\\interface\\invn_on.art");
    LOAD_SKIN_SLICE(log_on,          "art\\interface\\log_on.art");
    LOAD_SKIN_SLICE(wmap_on,         "art\\interface\\wmap_on.art");
    LOAD_SKIN_SLICE(tmap_on,         "art\\interface\\tmap_on.art");
    LOAD_SKIN_SLICE(gamble_box,      "art\\interface\\gamble_box_on.art");
    LOAD_SKIN_SLICE(totalattack,     "art\\interface\\totalattack.art");
    LOAD_SKIN_SLICE(totaldefens,     "art\\interface\\totaldefens.art");
    LOAD_SKIN_SLICE(ammo_icon_gold,  "art\\interface\\ammo_icon_gold.art");
    LOAD_SKIN_SLICE(item_coins,      "art\\item\\i_coins00.art");
    LOAD_SKIN_SLICE(item_arrow,      "art\\item\\i_arrows.art");
    LOAD_SKIN_SLICE(item_bullet,     "art\\item\\i_bullets.art");
    LOAD_SKIN_SLICE(item_bow,        "art\\item\\i_bow01.art");
    LOAD_SKIN_SLICE(item_axe,        "art\\item\\i_axe01.art");
    LOAD_SKIN_SLICE(mm_cross,        "art\\interface\\mm_cross.art");
    LOAD_SKIN_SLICE(mes_hp_empty,    "art\\interface\\meshealthbar_empty.art");
    LOAD_SKIN_SLICE(mes_hp_full,     "art\\interface\\meshealthbar_full.art");
    LOAD_SKIN_SLICE(mes_ft_empty,    "art\\interface\\mesfatiguebar_empty.art");
    LOAD_SKIN_SLICE(mes_ft_full,     "art\\interface\\mesfatiguebar_full.art");
    LOAD_SKIN_SLICE(npc_tech_icon,   "art\\interface\\techgunsicon.art");
    LOAD_SKIN_SLICE(npc_human_icon,  "art\\interface\\racehumanicon.art");
    LOAD_SKIN_SLICE(nav_button,      "art\\interface\\navbutton.art");
    #undef LOAD_SKIN_SLICE
    arc_ui_hud_set_skin(hud, &gs->skin);

    /* Load pregenerated character names & biographies from VFS .mes */
    arc_mes *lvl_mes  = load_vfs_mes_file(v, "mes\\gamelevelname.mes");
    size_t   back_len = 0;
    char    *back_raw = (char *)arc_vfs_read(v, "mes\\gameback.mes", &back_len, NULL, 0);
    static const char * const k_fallback_names[12] = {
        "Merwin Tumblebrook", "Godfrey Castleburger", "Horace McGinley", "Muck Evil Eye",
        "D'ren L'elor", "Solomon Doone", "Merik Luggerton", "Lugard Bloodstone",
        "Victoria Warrington", "B'elan T'Seraa", "Clarisse Vorak", "Ker'ee Melange"
    };
    for (int i = 0; i < 12; i++) {
        copy_mes_str(lvl_mes, 76 + i, gs->pregen_names[i], sizeof gs->pregen_names[i], k_fallback_names[i]);
        copy_raw_multiline_mes(back_raw, back_len, 1039 + i, gs->pregen_bios[i], sizeof gs->pregen_bios[i],
                               "A passenger aboard the rigid airship IFS Zephyr, bound for Tarant.");
    }
    if (lvl_mes) arc_mes_free(lvl_mes);
    free(back_raw);

    gs->quest_mes        = load_vfs_mes_file(v, "mes\\gamequestlog.mes");
    gs->item_mes         = load_vfs_mes_file(v, "mes\\description.mes");
    gs->gamedesc_mes     = load_vfs_mes_file(v, "mes\\gamedesc.mes");
    gs->npc_mes          = load_vfs_mes_file(v, "mes\\gd_cls_m2m.mes");
    gs->rumor_mes        = load_vfs_mes_file(v, "mes\\game_rd_npc_m2m.mes");
    if (!gs->rumor_mes) gs->rumor_mes = load_vfs_mes_file(v, "mes\\rumor.mes");
    if (!gs->rumor_mes) gs->rumor_mes = load_vfs_mes_file(v, "mes\\rumors.mes");
    gs->gd_cls_m2f_mes   = load_vfs_mes_file(v, "mes\\gd_cls_m2f.mes");
    gs->gd_rce_m2m_mes   = load_vfs_mes_file(v, "mes\\gd_rce_m2m.mes");
    gs->gd_rce_m2f_mes   = load_vfs_mes_file(v, "mes\\gd_rce_m2f.mes");
    gs->gd_pc2m_mes      = load_vfs_mes_file(v, "mes\\gd_pc2m.mes");
    gs->gd_pc2f_mes      = load_vfs_mes_file(v, "mes\\gd_pc2f.mes");
    gs->gd_dumb_pc2m_mes = load_vfs_mes_file(v, "mes\\gd_dumb_pc2m.mes");
    gs->gd_npc_m2m_mes   = load_vfs_mes_file(v, "mes\\gd_npc_m2m.mes");
    gs->gd_npc_m2f_mes   = load_vfs_mes_file(v, "mes\\gd_npc_m2f.mes");
    gs->reaction_mes     = load_vfs_mes_file(v, "mes\\reaction.mes");
    gs->active_map_id    = 5000;
    gs->townmap_zoom_out = 1;
    gs->townmap_dirty    = 1;
    gs->xp_critter_mes = load_vfs_mes_file(v, "rules\\xp_critter.mes");
    gs->xp_quest_mes   = load_vfs_mes_file(v, "rules\\xp_quest.mes");
    {
        arc_mes *xp_mes = load_vfs_mes_file(v, "rules\\xp_level.mes");
        if (xp_mes) {
            for (int lv = 1; lv <= 101; lv++) {
                int32_t xp_v = mes_lookup_int(xp_mes, lv, -1);
                if (xp_v >= 0) gs->xp_level_table[lv] = xp_v;
            }
            arc_mes_free(xp_mes);
        }
    }
    arc_prog_rules_init(&gs->prog_rules);
    gs->prog_rules.hp_base           = 14;
    gs->prog_rules.fatigue_base      = 14;
    gs->prog_rules.hp_per_level      = 4;
    gs->prog_rules.fatigue_per_level = 4;
    gs->prog_rules.bonus_cp_every    = 5;
    if (gs->xp_level_table[2] > 0) {
        gs->prog_rules.xp_table     = gs->xp_level_table;
        gs->prog_rules.xp_table_len = 102;
    }
    game_init_ambient_lut(gs, v);
    arc_invensource_table_init(&gs->invensources);
    /* ARC-30: census-correct Rules-table adoption (magick-tech.md §10.1).
     * rules\magictech.mes = 25 scale thresholds under keys 10..34 (the
     * old ARC-21 spell-row search under keys 1..5 could never hit the
     * real table); the thresholds load as one all-or-nothing fail-closed
     * set. The 5 quick-cast spell rows have NO real source yet — the
     * per-spell mechanics grammar (spelllist.mes) is MT-SPELLTBL/
     * MT-S1-unverified, so the documented synthetic fallback stays and
     * the ok-flags remain 0 (never a guessed column). rules\schematic.mes
     * = 7-entry record groups [K..K+6], bases K % 10 == 0, keys
     * 2000..6076; the first four fully valid groups (ascending,
     * deterministic) replace the 4 synthetic recipe triples — which group
     * belongs to which app discipline slot is MT-SCHEMTBL/MT-NUMBER-open,
     * so adoption is strictly data-driven in table order. */
    {
        arc_mes *mt_mes  = load_vfs_mes_file(v, "rules\\magictech.mes");
        arc_mes *sch_mes = load_vfs_mes_file(v, "rules\\schematic.mes");
        memset(gs->rules_mt_thresholds, 0, sizeof gs->rules_mt_thresholds);
        int thr_ok = 1;
        for (int k = 0; k < ARC_MT_THRESHOLD_COUNT; k++) {
            if (!arc_mt_pick_threshold_row(
                    mt_mes ? arc_mes_lookup(
                        mt_mes,
                        (int32_t)(ARC_MT_THRESHOLD_FIRST_KEY + k)) : NULL,
                    (int32_t)(ARC_MT_THRESHOLD_FIRST_KEY + k),
                    &gs->rules_mt_thresholds[k])) {
                thr_ok = 0;
                break;
            }
        }
        gs->rules_mt_thresholds_ok = (unsigned char)thr_ok;
        memset(gs->rules_spells, 0, sizeof gs->rules_spells);
        memset(gs->rules_schematics, 0, sizeof gs->rules_schematics);
        for (int i = 0; i < 5; i++) gs->rules_spell_ok[i] = 0;
        for (int i = 0; i < GAME_SCHEMATIC_COUNT; i++) gs->rules_schematic_ok[i] = 0;
        if (sch_mes) {
            int slot = 0;
            for (int32_t base = ARC_MT_SCHEM_KEY_MIN;
                 base <= ARC_MT_SCHEM_KEY_MAX - (ARC_MT_SCHEM_GROUP_SIZE - 1) &&
                 slot < GAME_SCHEMATIC_COUNT;
                 base += 10) {
                const arc_mes_entry *ents[ARC_MT_SCHEM_GROUP_SIZE];
                for (int j = 0; j < ARC_MT_SCHEM_GROUP_SIZE; j++)
                    ents[j] = arc_mes_lookup(sch_mes, base + (int32_t)j);
                if (arc_mt_pick_schematic_group(ents, base,
                                                &gs->rules_schematics[slot])) {
                    gs->rules_schematic_ok[slot] = 1;
                    slot++;
                }
            }
        }
        if (mt_mes) arc_mes_free(mt_mes);
        if (sch_mes) arc_mes_free(sch_mes);
    }
    if (v) {
        size_t invsrc_len = 0;
        void *invsrc_raw = arc_vfs_read(v, "rules\\InvenSource.mes", &invsrc_len, NULL, 0);
        if (invsrc_raw && invsrc_len > 0) {
            (void)arc_invensource_parse_mes_buf((const uint8_t *)invsrc_raw, invsrc_len, &gs->invensources);
        }
        free(invsrc_raw);
    }
    gs->protos_ref = (rms_vfs && rms_vfs->loader) ? arc_map_loader_protos(rms_vfs->loader) : NULL;
    gs->active_dlg_price_mult = 100;

    /* Initialize VFS script (.scr) and dialogue (.dlg) stores */
    gs->scr_cache = arc_cache_new(16u * 1024u * 1024u, NULL);
    if (gs->scr_cache) {
        gs->scr_store = arc_scr_store_new(v, gs->scr_cache);
        gs->dlg_store = arc_dlg_store_new(v, gs->scr_cache);
    }

    /* Initialize unified campaign host */
    gs->inv_world = arc_inv_world_create();
    if (gs->inv_world) arc_inv_world_set_rules(gs->inv_world, &k_inv_rules);
    arc_campaign_cfg ccfg = arc_campaign_cfg_default();
    ccfg.inv_world          = gs->inv_world;
    ccfg.user_ctx           = gs;
    ccfg.party.eval_daytime      = game_vm_eval_daytime;
    ccfg.party.eval_has_gold     = game_vm_eval_has_gold;
    ccfg.party.eval_has_item     = game_vm_eval_has_item;
    ccfg.party.eval_is_following = game_vm_eval_is_following;
    ccfg.party.eval_is_dead      = game_vm_eval_is_dead;
    ccfg.build_cond_world        = game_vm_build_cond_world;
    ccfg.party.act_adjust_gold   = game_vm_act_adjust_gold;
    ccfg.party.act_transfer_item = game_vm_act_transfer_item;
    ccfg.party.act_mark_map_loc  = game_vm_act_mark_map_loc;
    ccfg.party.act_create_object = game_vm_act_create_object;
    ccfg.party.act_kill          = game_vm_act_kill;
    ccfg.party.act_damage        = game_vm_act_damage;
    ccfg.party.act_give_quest_xp = game_vm_act_give_quest_xp;
    ccfg.party.act_create_item   = game_vm_act_create_item;
    ccfg.party.act_heal_hp       = game_vm_act_heal_hp;
    ccfg.party.act_heal_fatigue  = game_vm_act_heal_fatigue;
    ccfg.party.act_grant_fate    = game_vm_act_grant_fate;
    ccfg.party.act_heal_poison   = game_vm_act_heal_poison;
    ccfg.party.act_add_reputation = game_vm_act_add_reputation;
    ccfg.party.act_remove_reputation = game_vm_act_remove_reputation;
    ccfg.party.act_add_blessing = game_vm_act_add_blessing;
    ccfg.party.act_remove_blessing = game_vm_act_remove_blessing;
    ccfg.party.act_add_curse    = game_vm_act_add_curse;
    ccfg.party.act_remove_curse = game_vm_act_remove_curse;
    ccfg.party.act_destroy_item_named = game_vm_act_destroy_item_named;
    ccfg.party.get_area         = game_vm_get_area;
    ccfg.party.get_object_type  = game_vm_get_object_type;
    ccfg.party.get_stat          = game_vm_get_stat;
    ccfg.party.get_skill         = game_vm_get_skill;
    ccfg.party.act_teleport      = game_vm_act_teleport;    /* ARC-06 core   */
    ccfg.party.act_destroy       = game_vm_act_destroy;
    ccfg.party.act_obj_flags     = game_vm_act_obj_flags;
    ccfg.party.act_toggle_flags  = game_vm_act_toggle_flags;
    ccfg.party.act_set_lock      = game_vm_act_set_lock;
    ccfg.party.act_play_sound    = game_vm_act_play_sound;
    ccfg.party.act_change_art    = game_vm_act_change_art;
    ccfg.party.on_float_line     = game_vm_on_float_line;
    ccfg.dlg_src.acquire    = game_dlg_src_acquire;
    ccfg.dlg_src.release    = game_dlg_src_release;
    ccfg.dlg_src.store      = gs;
    ccfg.dlg_eval_cond         = game_dlg_eval_cond;
    ccfg.dlg_exec_actions      = game_dlg_exec_actions;
    ccfg.dlg_exec_actions_jump = game_dlg_exec_actions_jump;
    ccfg.dlg_dsl_user          = gs;
    ccfg.p1_pc_handle       = 1;
    ccfg.p2_companion_handle= 2;
    ccfg.p2_present         = 1;
    (void)arc_campaign_init(&gs->camp, &ccfg);
    /* Exploration starts out of combat; arc_combat_init seeds default_mode=TB
     * for unit tests, which otherwise makes the first ESC press break off a
     * non-existent fight instead of opening Options and suppresses combat-begin
     * hooks on the first real encounter. */
    (void)arc_combat_set_mode(&gs->camp.combat, ARC_COMBAT_MODE_NONE);

    /* Load Virgil's real dialogue (dlg\01324virgil.dlg) */
    size_t vdlg_len = 0;
    gs->virgil_dlg_raw = (uint8_t *)arc_vfs_read(v, "dlg\\01324virgil.dlg", &vdlg_len, NULL, 0);
    if (gs->virgil_dlg_raw && vdlg_len > 0) {
        if (arc_dlg_parse((const char *)gs->virgil_dlg_raw, vdlg_len, &gs->virgil_dlg_parsed) == ARC_DLG_OK) {
            gs->virgil_dlg = gs->virgil_dlg_parsed;
        }
    }

    gs->virgil_mob_aid = 0xD0200000u; /* UNIQUE_NPC #2: Virgil brown Panarii robe */
    for (int i = 0; i < ARC_GAME_MAX_MOBS; i++) {
        gs->mob_hp[i] = GAME_CB_MOB_HP_DEFAULT; /* ARC-03: named default, per-.pro below */
    }

    /* Populate dynamic .mob objects on the Crash Site map */
    if (rms_vfs) {
        (void)arc_real_map_vfs_scene_load_mobs(rms_vfs, v, "maps\\arcanum1-024-fixed");
        for (size_t mi = 0; mi < rms_vfs->mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
            gs->mob_orig_aid[mi] = rms_vfs->mob_meta[mi].art_id;
            gs->mob_orig_tx[mi]  = rms_vfs->mob_meta[mi].tx;
            gs->mob_orig_ty[mi]  = rms_vfs->mob_meta[mi].ty;
            gs->mob_dyn[mi] = 0; /* ARC-11: map mobs own their slots */
            gs->mob_ai_id[mi] = arc_campaign_mob_ai_id((uint32_t)mi); /* ARC-32 */
            if (is_mob_initial_corpse(&rms_vfs->mob_meta[mi])) {
                gs->mob_hp[mi] = 0;
                set_mob_corpse_art(rms_vfs, mi);
            } else {
                /* ARC-03 (audit #3): per-critter pool from the mob's .pro
                 * prototype number — no flat 24 default. */
                gs->mob_hp[mi] = (int8_t)game_combat_mob_max_hp(gs, rms_vfs->mob_meta[mi].proto_num);
            }
        }
        int vtx = rms_vfs->rms.center_tx - 1;
        int vty = rms_vfs->rms.center_ty - 1;
        if (rms_vfs->rms.scene.coop.p2 != ARC_COOP_SPECTATE) {
            /* Hide static Virgil .mob when live P2 Virgil companion is active */
            for (size_t mi = 0; mi < rms_vfs->mob_count; mi++) {
                if (rms_vfs->mob_meta[mi].dialog_script_id == 1324 ||
                    (rms_vfs->mob_meta[mi].art_id & 0xFFF00000u) == 0xD0200000u) {
                    rms_vfs->rms.adapter.skip_mob_active = 1;
                    rms_vfs->rms.adapter.skip_mob_tx     = rms_vfs->mob_meta[mi].tx;
                    rms_vfs->rms.adapter.skip_mob_ty     = rms_vfs->mob_meta[mi].ty;
                    uint32_t aid = rms_vfs->mob_meta[mi].art_id;
                    uint32_t atype = aid >> 28;
                    if (atype == 2u || atype == 13u) {
                        gs->virgil_mob_aid = aid & 0xFFF8003Fu;
                    }
                    if (rms_vfs->mob_meta[mi].tx != rms_vfs->rms.center_tx ||
                        rms_vfs->mob_meta[mi].ty != rms_vfs->rms.center_ty) {
                        vtx = rms_vfs->mob_meta[mi].tx;
                        vty = rms_vfs->mob_meta[mi].ty;
                    }
                    break;
                }
            }
            rms_vfs->rms.scene.coop.p2x = vtx;
            rms_vfs->rms.scene.coop.p2y = vty;
        }
        gs->last_p1_tx = rms_vfs->rms.center_tx;
        gs->last_p1_ty = rms_vfs->rms.center_ty;
        gs->last_p2_tx = vtx;
        gs->last_p2_ty = vty;
        gs->last_p2_valid = 1u;
    }

    /* ARC-13/ARC-38: reset sector script tracking; initial dispatch runs once
     * the character preset and start_state screen are resolved below. */
    gs->sec_scr_sx = INT32_MIN; gs->sec_scr_sy = INT32_MIN;
    gs->sec_scr_last_tx = INT32_MIN; gs->sec_scr_last_ty = INT32_MIN;
    gs->sec_scr_actor = 0;
    for (int hi = 0; hi < 65; hi++) { gs->sec_scr_hold[hi] = NULL; }
    gs->world_map_discovered_mask = (start_state && strcmp(start_state, "worldmap") == 0) ? 0x3Fu : 1u;
    gs->char_idx = 0; /* Merwin Tumblebrook default */
    game_apply_selected_character(gs, rms_vfs ? &rms_vfs->rms : NULL, hm);
    if (hm) {
        hm->world_map_discovered_mask = gs->world_map_discovered_mask;
        hm->world_pos_tx = rms_vfs ? rms_vfs->rms.center_tx : 92958;
        hm->world_pos_ty = rms_vfs ? rms_vfs->rms.center_ty : 82592;
    }
    sync_crash_passenger_corpses(gs, rms_vfs);

    /* Initialize default Zephyr Wreckage Chest loot container items */
    snprintf(gs->loot_title_buf, sizeof gs->loot_title_buf, "Zephyr Wreckage Chest");
    hm->loot_title = gs->loot_title_buf;
    hm->barter_merchant_name = "Ristezze";
    hm->barter_merchant_gold = 850;
    game_populate_barter_from_invensource(gs, hm, 1, 100);
    static const char * const k_init_loot[4] = {
        "Preston Radcliffe's Passport",
        "Healing Salve",
        "Fatigue Restorer",
        "Fine Revolver"
    };
    for (int li = 0; li < 4; li++) {
        snprintf(gs->loot_bufs[li], sizeof gs->loot_bufs[li], "%s", k_init_loot[li]);
        hm->loot_items[li] = gs->loot_bufs[li];
    }
    hm->loot_count  = 4;
    hm->loot_cursor = 0;

    if (start_state && *start_state) {
        if (strcmp(start_state, "splash") == 0) {
            gs->screen = ARC_GAME_SPLASH;
            gs->splash_ticks = 0u;
            gs->splash_bik_frame = 0u;
        } else if (strcmp(start_state, "mainmenu") == 0) {
            gs->screen = ARC_GAME_MAIN_MENU;
        } else if (strcmp(start_state, "singleplayer") == 0) {
            gs->screen = ARC_GAME_SINGLE_PLAYER;
        } else if (strcmp(start_state, "charselect") == 0) {
            gs->screen = ARC_GAME_CHAR_SELECT;
        } else if (strcmp(start_state, "charcustom") == 0) {
            gs->custom_mode = 1;
            game_apply_selected_character(gs, rms_vfs ? &rms_vfs->rms : NULL, hm);
            sync_crash_passenger_corpses(gs, rms_vfs);
            gs->screen = ARC_GAME_CHAR_SELECT;
        } else if (strcmp(start_state, "charedit") == 0) {
            gs->screen = ARC_GAME_CHAR_EDIT;
        } else if (strcmp(start_state, "charshop") == 0) {
            gs->screen = ARC_GAME_CHAR_SHOP;
        } else if (strcmp(start_state, "loadmenu") == 0) {
            gs->screen = ARC_GAME_LOAD_MENU;
        } else if (strcmp(start_state, "frontoptions") == 0) {
            gs->screen = ARC_GAME_OPTIONS_MENU;
        } else if (strcmp(start_state, "ingame") == 0) {
            gs->screen = ARC_GAME_INGAME;
        } else if (strcmp(start_state, "dialogue") == 0) {
            gs->screen = ARC_GAME_INGAME;
            game_open_virgil_dialogue(gs, hud, hm);
        } else if (strcmp(start_state, "inventory") == 0) {
            gs->screen = ARC_GAME_INGAME;
            (void)arc_ui_open_personal_overlay(&hud->layout, ARC_COOP_OWNER_P1, ARC_UI_OVERLAY_INVENTORY);
        } else if (strcmp(start_state, "charsheet") == 0) {
            gs->screen = ARC_GAME_INGAME;
            (void)arc_ui_open_personal_overlay(&hud->layout, ARC_COOP_OWNER_P1, ARC_UI_OVERLAY_CHARACTER);
        } else if (strcmp(start_state, "chartech") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->char_tab = 1;
            (void)arc_ui_open_personal_overlay(&hud->layout, ARC_COOP_OWNER_P1, ARC_UI_OVERLAY_CHARACTER);
        } else if (strcmp(start_state, "charspells") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->char_tab = 2;
            (void)arc_ui_open_personal_overlay(&hud->layout, ARC_COOP_OWNER_P1, ARC_UI_OVERLAY_CHARACTER);
        } else if (strcmp(start_state, "logbook") == 0) {
            gs->screen = ARC_GAME_INGAME;
            (void)arc_ui_open_story_ui(&hud->layout, ARC_COOP_OWNER_P1, ARC_COOP_CAT_QUEST);
            hud->story_mode = ARC_HUD_STORY_LOGBOOK;
            hm->story_mode  = ARC_HUD_STORY_LOGBOOK;
        } else if (strcmp(start_state, "worldmap") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->world_map_open = 1;
            game_travel_update_plan_m(hm, rms_vfs->rms.center_tx,
                                      rms_vfs->rms.center_ty);
        } else if (strcmp(start_state, "options") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->options_open = 1;
        } else if (strcmp(start_state, "schematics") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->schematics_open = 1;
        } else if (strcmp(start_state, "loot") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->loot_open = 1;
        } else if (strcmp(start_state, "sleep") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->sleep_open = 1;
        } else if (strcmp(start_state, "townmap") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->town_map_open = 1;
        } else if (strcmp(start_state, "readnote") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->written_open = 1;
            hm->written_page = 0;
        } else if (strcmp(start_state, "readbook") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->written_open = 1;
            hm->written_page = 1;
        } else if (strcmp(start_state, "readnews") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->written_open = 1;
            hm->written_page = 2;
        } else if (strcmp(start_state, "readtelegram") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->written_open = 1;
            hm->written_page = 3;
        } else if (strcmp(start_state, "barter") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->barter_open = 1;
        } else if (strcmp(start_state, "fate") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->fate_points = 1;
            hm->fate_open = 1;
        } else if (strcmp(start_state, "followermenu") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->follower_menu_open = 1;
        } else if (strcmp(start_state, "spellrollout") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->spell_rollout_open = 1;
        } else if (strcmp(start_state, "skillrollout") == 0) {
            gs->screen = ARC_GAME_INGAME;
            hm->skill_rollout_open = 1;
        }
    }
    if (v) {
        static const char * const k_splash_biks[3] = {
            "movies\\sierralogo.bik",
            "movies\\troikalogo.bik",
            "movies\\intro.bik"
        };
        for (int bi = 0; bi < 3 && !gs->splash_bik; bi++) {
            size_t blen = 0;
            void *braw = arc_vfs_read(v, k_splash_biks[bi], &blen, NULL, 0);
            if (braw && blen > 0) {
                arc_bik *bk = NULL;
                if (arc_bik_open((const uint8_t *)braw, blen, &bk) == ARC_FMT_OK) {
                    gs->splash_bik = bk;
                    gs->splash_bik_frame = 0u;
#if ARCPORT_HAVE_SDL
                    gs->splash_bik_path = k_splash_biks[bi];
                    if (live_splash && gs->screen == ARC_GAME_SPLASH) {
                        gs->splash_bik_player = arc_bik_player_open_mem(braw, blen, 44100);
                    }
#endif
                }
            }
            free(braw);
        }
    }
    if (gs->screen == ARC_GAME_INGAME) {
        game_sec_scripts_dispatch(gs);
    }
    if (rms_vfs) {
        game_sync_scene_roofs_and_lighting(gs, rms_vfs, hm);
    }
}

static void game_session_free(arc_game_session *gs)
{
    if (!gs) return;
    arc_fow_destroy(&gs->fow);
    game_clear_dlg_lflag_ext(gs);
#if ARCPORT_HAVE_SDL
    game_splash_stop(gs);
    if (gs->music_loader) {
        arc_music_loader_free(gs->music_loader);
        gs->music_loader = NULL;
    }
    gs->music_loader_vfs = NULL;
    gs->music_pending_valid = 0;
    gs->music_pending_track = 0;
    if (gs->audio_dev) {
        arc_audio_close(gs->audio_dev);
        gs->audio_dev = NULL;
    }
    game_music_slot_close(&gs->music_slots[0]);
    game_music_slot_close(&gs->music_slots[1]);
    gs->music_cur_idx = gs->music_fade_idx = -1;
    gs->music_open = 0;
#endif
    arc_dlg_vm_bridge_close(&gs->camp.dlg_bridge);
    if (gs->active_dlg_entry && gs->dlg_store) {
        arc_dlg_store_release(gs->dlg_store, gs->active_dlg_entry);
        gs->active_dlg_entry = NULL;
    }
    if (gs->scr_store) arc_scr_store_free(gs->scr_store);
    if (gs->dlg_store) arc_dlg_store_free(gs->dlg_store);
    if (gs->scr_cache) arc_cache_free(gs->scr_cache);
    if (gs->splash_bik) {
        arc_bik_free(gs->splash_bik);
        gs->splash_bik = NULL;
    }
    free((void *)gs->art_splash.px);
    free((void *)gs->art_mainmenu.px);
    free((void *)gs->art_singleplayer.px);
    free((void *)gs->art_options_bg.px);
    free((void *)gs->art_char_top.px);
    free((void *)gs->art_char_base.px);
    free((void *)gs->art_custom_base.px);
    free((void *)gs->art_char_bot.px);
    free((void *)gs->art_back_but.px);
    free((void *)gs->art_next_but.px);
    free((void *)gs->art_barter.px);
    free((void *)gs->art_saveload.px);
    for (int i = 0; i < 12; i++) {
        free((void *)gs->art_portraits[i].px);
    }
    free((void *)gs->art_virgil_port.px);
    for (int mi = 0; mi < 6; mi++) {
        free((void *)gs->art_merchant_ports[mi].px);
    }
    memset(&gs->art_merchant_port, 0, sizeof gs->art_merchant_port);
    for (int i = 0; i < gs->skin_px_count; i++) {
        free(gs->skin_px_owned[i]);
    }
    for (int i = 0; i < gs->item_art_cache_count; i++) {
        free(gs->item_art_cache[i].owned_px);
    }
    gs->item_art_cache_count = 0;
    free(gs->font_body_raw);
    free(gs->font_menu_raw);
    free(gs->font_dlg_raw);
    free(gs->font_title_raw);
    if (gs->virgil_dlg_parsed) arc_dlg_free(gs->virgil_dlg_parsed);
    free(gs->virgil_dlg_raw);
    if (gs->inv_world) arc_inv_world_destroy(gs->inv_world);
    /* ARC-19 gate finding: the ARC-01 item instance world (invw + proto
     * cache) MUST be released at session end too — game_session_free is the
     * single teardown every path funnels through, and a load-created world
     * (game_items_clear_pack_state -> game_items_world_init) leaked here
     * under ASan/LSan. Idempotent, NULL-safe. */
    game_items_world_free(gs);
    if (gs->quest_mes) arc_mes_free(gs->quest_mes);
    if (gs->item_mes) arc_mes_free(gs->item_mes);
    if (gs->gamedesc_mes) arc_mes_free(gs->gamedesc_mes);
    if (gs->npc_mes) arc_mes_free(gs->npc_mes);
    if (gs->rumor_mes) arc_mes_free(gs->rumor_mes);
    if (gs->gd_cls_m2f_mes) arc_mes_free(gs->gd_cls_m2f_mes);
    if (gs->gd_rce_m2m_mes) arc_mes_free(gs->gd_rce_m2m_mes);
    if (gs->gd_rce_m2f_mes) arc_mes_free(gs->gd_rce_m2f_mes);
    if (gs->gd_pc2m_mes) arc_mes_free(gs->gd_pc2m_mes);
    if (gs->gd_pc2f_mes) arc_mes_free(gs->gd_pc2f_mes);
    if (gs->gd_dumb_pc2m_mes) arc_mes_free(gs->gd_dumb_pc2m_mes);
    if (gs->gd_npc_m2m_mes) arc_mes_free(gs->gd_npc_m2m_mes);
    if (gs->gd_npc_m2f_mes) arc_mes_free(gs->gd_npc_m2f_mes);
    if (gs->reaction_mes) arc_mes_free(gs->reaction_mes);
    free(gs->townmap_px);
    if (gs->xp_critter_mes) arc_mes_free(gs->xp_critter_mes);
    if (gs->xp_quest_mes) arc_mes_free(gs->xp_quest_mes);
    free((void *)gs->skin.wmap_continent.px);
    arc_invensource_free(&gs->invensources);
    for (int i = 0; i < 5; i++) {
        arc_savestate_gsi_free(&gs->slot_cards[i]);
    }
    /* ARC-26: release the VFS sample bank + voice line (idempotent). */
    arc_sfx_bus_samples_clear(&gs->sfx);
    memset(gs, 0, sizeof *gs);
}

static void game_render_char_bottom_bar(arc_game_session *gs, arc_ui_hud *hud,
                                        arc_surface *surf, int x_off,
                                        const char *line1, const char *line2)
{
    if (gs->art_char_bot.px) {
        arc_ui_blit_slice(surf, &gs->art_char_bot, x_off, 441);
    }
    if (gs->art_back_but.px) {
        arc_ui_blit_slice(surf, &gs->art_back_but, x_off + 68, 494);
    }
    if (gs->art_next_but.px) {
        arc_ui_blit_slice(surf, &gs->art_next_but, x_off + 675, 494);
    }
    if (line1) {
        arc_ui_hud_draw_text_centered(hud, surf, line1, x_off + 400, 520, 0xFFF4E4B8u);
    }
    if (line2) {
        arc_ui_hud_draw_text_centered(hud, surf, line2, x_off + 400, 548, 0xFFC8BC9Cu);
    }
}

static void game_render_frontend(arc_game_session *gs, arc_ui_hud *hud,
                                 const arc_ui_hud_model *hm, arc_surface *surf)
{
    if (!gs || !hud || !surf || !surf->px) return;
    arc_surface_fill(surf, 0xFF0A0A0Cu);
    int x_off = (surf->w > 800) ? (surf->w - 800) / 2 : 0;
    if (x_off > 0 && gs->screen != ARC_GAME_SPLASH) {
        arc_ui_fill_highres_borders(surf, x_off);
    }

    if (gs->screen == ARC_GAME_SPLASH) {
        if (gs->splash_bik) {
            arc_bik_info bi;
            uint32_t fi = gs->splash_bik_frame;
            if (arc_bik_get_info(gs->splash_bik, &bi) == ARC_FMT_OK &&
                bi.frame_count > 0u && fi >= bi.frame_count) {
                fi = bi.frame_count - 1u;
            }
#if ARCPORT_HAVE_SDL
            (void)arc_main_bik_splash_compose(gs->splash_bik_player, gs->splash_bik,
                                              fi, surf->px, surf->w, surf->h);
#else
            (void)arc_bik_render_frame_argb(gs->splash_bik, fi,
                                            surf->px, surf->w, surf->h, surf->w);
#endif
            surf->dx0 = 0; surf->dy0 = 0; surf->dx1 = surf->w; surf->dy1 = surf->h;
            arc_ui_hud_draw_text_centered(hud, surf,
                "Loading Arcanum... (Press any key or click to skip)",
                x_off + 400, 576, 0xFFF4E4B8u);
        } else {
            if (gs->art_splash.px) {
                arc_ui_blit_slice(surf, &gs->art_splash, x_off, 0);
            }
            arc_ui_hud_draw_text_centered(hud, surf, "Loading Arcanum...", x_off + 400, 572, 0xFFF4E4B8u);
        }
    } else if (gs->screen == ARC_GAME_MAIN_MENU) {
        if (gs->art_mainmenu.px) {
            arc_ui_blit_slice(surf, &gs->art_mainmenu, x_off, 0);
        }
        static const char * const k_main_items[4] = {
            "Single Player", "Options", "Credits", "Exit Game"
        };
        if (gs->have_menu_font) {
            arc_ui_hud_set_font(hud, &gs->font_menu_ui);
        }
        for (int i = 0; i < 4; i++) {
            int sel = (gs->menu_cursor == i);
            int cy = 165 + i * 72;
            uint32_t col = sel ? 0xFFFF4A2Cu : 0xFFB82418u;
            arc_ui_hud_draw_text_centered(hud, surf, k_main_items[i], x_off + 400, cy, col);
        }
        arc_ui_hud_set_font(hud, &gs->font_body_ui);
        arc_ui_hud_draw_text(hud, surf, "Unofficial Patch 2.0.2",
                             x_off + 24, 576, 0xFFC8BC9Cu);
    } else if (gs->screen == ARC_GAME_SINGLE_PLAYER) {
        if (gs->art_singleplayer.px) {
            arc_ui_blit_slice(surf, &gs->art_singleplayer, x_off, 0);
        } else if (gs->art_mainmenu.px) {
            arc_ui_blit_slice(surf, &gs->art_mainmenu, x_off, 0);
        }
        static const char * const k_sp_items[5] = {
            "New Game", "Load Game", "Last Save", "View Intro", "Cancel"
        };
        if (gs->have_menu_font) {
            arc_ui_hud_set_font(hud, &gs->font_menu_ui);
        }
        for (int i = 0; i < 5; i++) {
            int sel = (gs->sp_cursor == i);
            int cy = 148 + i * 58;
            uint32_t col = sel ? 0xFFFF4A2Cu : 0xFFB82418u;
            arc_ui_hud_draw_text_centered(hud, surf, k_sp_items[i], x_off + 400, cy, col);
        }
        arc_ui_hud_set_font(hud, &gs->font_body_ui);
    } else if (gs->screen == ARC_GAME_NEW_GAME_MENU) {
        if (gs->art_singleplayer.px) {
            arc_ui_blit_slice(surf, &gs->art_singleplayer, x_off, 0);
        } else if (gs->art_mainmenu.px) {
            arc_ui_blit_slice(surf, &gs->art_mainmenu, x_off, 0);
        }
        static const char * const k_ng_items[3] = {
            "Pick Character", "New Character", "Cancel"
        };
        if (gs->have_menu_font) {
            arc_ui_hud_set_font(hud, &gs->font_menu_ui);
        }
        for (int i = 0; i < 3; i++) {
            int sel = (gs->new_game_cursor == i);
            int cy = 190 + i * 72;
            uint32_t col = sel ? 0xFFFF4A2Cu : 0xFFB82418u;
            arc_ui_hud_draw_text_centered(hud, surf, k_ng_items[i], x_off + 400, cy, col);
        }
        arc_ui_hud_set_font(hud, &gs->font_body_ui);
    } else if (gs->screen == ARC_GAME_CHAR_SELECT) {
        if (gs->art_char_top.px) {
            arc_ui_blit_slice(surf, &gs->art_char_top, x_off, 0);
        }
        const arc_ui_art_slice *base_art = (gs->custom_mode && gs->art_custom_base.px)
                                               ? &gs->art_custom_base
                                               : &gs->art_char_base;
        if (base_art->px) {
            arc_ui_blit_slice(surf, base_art, x_off, 41);
        }

        int p_idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
        if (p_idx < 0 || p_idx >= 12) p_idx = 0;
        const arc_pregen_spec *sp = &k_pregen_specs[p_idx];
        if (gs->art_portraits[p_idx].px) {
            arc_ui_blit_slice(surf, &gs->art_portraits[p_idx], x_off + 95, 67);
        }
        if (gs->skin.big_grn_l.px) {
            arc_ui_blit_slice(surf, &gs->skin.big_grn_l, x_off + 41, 41 + 75);
        }
        if (gs->skin.big_grn_r.px) {
            arc_ui_blit_slice(surf, &gs->skin.big_grn_r, x_off + 243, 41 + 75);
        }
        if (gs->custom_mode) {
            const int cyc_y[3] = { 41 + 239, 41 + 289, 41 + 340 };
            for (int ci = 0; ci < 3; ci++) {
                if (gs->skin.cycle_l.px) {
                    arc_ui_blit_slice(surf, &gs->skin.cycle_l, x_off + 41, cyc_y[ci]);
                }
                if (gs->skin.cycle_r.px) {
                    arc_ui_blit_slice(surf, &gs->skin.cycle_r, x_off + 256, cyc_y[ci]);
                }
            }
        }

        /* Exact measured left-column oval centers: cy = 235, 293, 343, 393, cx = x_off + 159 */
        const int oval_cy[4] = { 235, 293, 343, 393 };
        char oval_txt[4][64];
        if (gs->custom_mode) {
            int bg_idx = gs->custom_bg;
            if (bg_idx < 0 || bg_idx >= 8) bg_idx = 0;
            if (gs->cc_row == 0) {
                snprintf(oval_txt[0], sizeof oval_txt[0], "%.24s_", gs->custom_name);
            } else {
                snprintf(oval_txt[0], sizeof oval_txt[0], "%s", gs->custom_name[0] ? gs->custom_name : "Living One");
            }
            snprintf(oval_txt[1], sizeof oval_txt[1], "%s", sp->race_gender);
            snprintf(oval_txt[2], sizeof oval_txt[2], "%s", k_custom_bgs[bg_idx].name);
            snprintf(oval_txt[3], sizeof oval_txt[3], "Mode: Custom Hero");
        } else {
            snprintf(oval_txt[0], sizeof oval_txt[0], "%s", gs->pregen_names[p_idx]);
            snprintf(oval_txt[1], sizeof oval_txt[1], "%s", sp->race_gender);
            snprintf(oval_txt[2], sizeof oval_txt[2], "Age: %d   Coins: %d", sp->age, sp->gold);
            snprintf(oval_txt[3], sizeof oval_txt[3], "Mode: Pre-Generated");
        }
        for (int r = 0; r < 4; r++) {
            int sel = (gs->cc_row == r);
            if (sel) {
                arc_surface_fill_rect(surf, (arc_rect){ x_off + 95, oval_cy[r] + 8, 128, 2 }, 0xFFFFD866u);
            }
            arc_ui_hud_draw_text_centered(hud, surf, oval_txt[r], x_off + 159, oval_cy[r],
                                          sel ? 0xFFFFEA80u : 0xFFE8DCA8u);
        }

        /* Upper-Right Box (x = x_off + 320..767, cx = x_off + 544, y = 61..173) */
        const char *hero_title = gs->custom_mode ? oval_txt[0] : gs->pregen_names[p_idx];
        arc_ui_hud_draw_text_centered(hud, surf, hero_title, x_off + 544, 78, 0xFFFFE898u);
        const int *st = hm ? hm->pc_stats : sp->stats;
        int hp_v = hm ? hm->max_hp : sp->hp;
        int ft_v = hm ? hm->max_fatigue : sp->fatigue;
        int gd_v = hm ? hm->pc_gold : sp->gold;
        char st_line1[96], st_line2[96], st_line3[96];
        snprintf(st_line1, sizeof st_line1,
                 "ST: %d     CN: %d     DX: %d     BE: %d",
                 st[0], st[1], st[2], st[3]);
        snprintf(st_line2, sizeof st_line2,
                 "IN: %d     WP: %d     PE: %d     CH: %d",
                 st[4], st[5], st[6], st[7]);
        snprintf(st_line3, sizeof st_line3,
                 "Hit Points: %d/%d     Fatigue: %d/%d     Gold: %d",
                 hp_v, hp_v, ft_v, ft_v, gd_v);
        arc_ui_hud_draw_text_centered(hud, surf, st_line1, x_off + 544, 106, 0xFFE8DFC8u);
        arc_ui_hud_draw_text_centered(hud, surf, st_line2, x_off + 544, 128, 0xFFE8DFC8u);
        arc_ui_hud_draw_text_centered(hud, surf, st_line3, x_off + 544, 152, 0xFFC8BC9Cu);

        /* Lower-Right Biography / Background Box (x = x_off + 320..767, y = 193..421) */
        const char *bio_text = gs->custom_mode
                                   ? k_custom_bgs[gs->custom_bg].desc
                                   : gs->pregen_bios[p_idx];
        (void)arc_ui_hud_draw_text_wrapped(hud, surf, bio_text,
                                           x_off + 334, 206, 420, 18, 0xFFE8DFC8u);

        game_render_char_bottom_bar(gs, hud, surf, x_off,
            "STEP 1 OF 3: CHOOSE OR CUSTOMIZE HERO",
            (gs->custom_mode && gs->cc_row == 0)
                ? "TYPE NAME / LEFT-RIGHT: Preset   UP/DOWN: Row   ENTER: Next"
                : "UP/DOWN: Row   LEFT/RIGHT: Change   ENTER/A: Next");
    } else if (gs->screen == ARC_GAME_CHAR_EDIT) {
        if (gs->art_char_top.px) {
            arc_ui_blit_slice(surf, &gs->art_char_top, x_off, 0);
        }
        int p_idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
        if (p_idx < 0 || p_idx >= 12) p_idx = 0;
        gs->skin.pc_portrait = gs->art_portraits[p_idx];
        arc_ui_hud_render_char_editor(hud, surf, hm, x_off, 41);
        game_render_char_bottom_bar(gs, hud, surf, x_off,
            "STEP 2 OF 3: ALLOCATE CHARACTER POINTS",
            "UP/DOWN: Select  LEFT/RIGHT: -/+  TAB: Tab  ENTER: Next");
    } else if (gs->screen == ARC_GAME_CHAR_SHOP) {
        if (gs->art_char_top.px) {
            arc_ui_blit_slice(surf, &gs->art_char_top, x_off, 0);
        }
        int py = 41;
        arc_surface_fill_rect(surf, (arc_rect){ x_off, py, 800, 400 }, 0xFF141210u);
        int p_idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
        if (p_idx < 0 || p_idx >= 12) p_idx = 0;
        if (gs->skin.barter_base.px) {
            arc_ui_blit_slice(surf, &gs->skin.barter_base, x_off, py);
        }
        arc_ui_blit_portrait_in_lens(surf, &gs->art_portraits[p_idx], &gs->skin.lns_bart, x_off + 16, py + 17);
        const arc_ui_art_slice *mp = gs->skin.npc_tech_icon.px ? &gs->skin.npc_tech_icon
                                                               : (gs->art_merchant_ports[0].px ? &gs->art_merchant_ports[0]
                                                                                               : &gs->skin.merchant_portrait);
        if (mp && mp->px) {
            int dw = mp->w, dh = mp->h;
            if (dw > 64) { dh = (dh * 64) / dw; dw = 64; }
            if (dh > 64) { dw = (dw * 64) / dh; dh = 64; }
            if (dw < 1) dw = 1;
            if (dh < 1) dh = 1;
            arc_ui_blit_slice_rect(surf, mp, x_off + 183 + (64 - dw) / 2, py + 33 + (64 - dh) / 2, dw, dh);
        }
        if (gs->skin.inventor.px) {
            arc_ui_blit_slice(surf, &gs->skin.inventor, x_off + 358, py);
        }
        if (gs->skin.lil_accept.px) arc_ui_blit_slice(surf, &gs->skin.lil_accept, x_off + 282, py + 117);
        if (gs->skin.lil_cancel.px) arc_ui_blit_slice(surf, &gs->skin.lil_cancel, x_off + 312, py + 117);

        arc_ui_hud_draw_title_centered(hud, surf, "Human Shopkeeper", x_off + 215, py + 106, 0xFFFFD866u);
        int scur = gs->shop_cursor;
        if (scur < 0 || scur >= 8) scur = 0;
        {
            char sel_lbl[40], cost_lbl[24];
            snprintf(sel_lbl, sizeof sel_lbl, "%.18s", k_shop_catalog[scur].name);
            if (gs->shop_bought[scur]) {
                snprintf(cost_lbl, sizeof cost_lbl, "OWNED (%d gp)", k_shop_catalog[scur].cost);
            } else {
                snprintf(cost_lbl, sizeof cost_lbl, "%d gp", k_shop_catalog[scur].cost);
            }
            arc_ui_hud_draw_text(hud, surf, sel_lbl,  x_off + 114, py + 118, 0xFFFFEA80u);
            arc_ui_hud_draw_text(hud, surf, cost_lbl, x_off + 114, py + 132,
                                 gs->shop_bought[scur] ? 0xFF80E080u : 0xFFFFD866u);
        }

        /* 8 starting items rendered as 32x32 packed native-aspect sprites in barter 9x6 grid */
        {
            arc_rect srects[8];
            const arc_ui_art_slice *sslices[8];
            game_pack_shop_catalog_rects(gs, x_off, py, srects, sslices);
            for (int i = 0; i < 8; i++) {
                arc_rect r = srects[i];
                if (r.w <= 0 || r.h <= 0) continue;
                int sel = (i == scur);
                const arc_ui_art_slice *isl = sslices[i];
                if (isl && isl->px) {
                    int dw = isl->w, dh = isl->h;
                    if (dw > r.w) { dh = (dh * r.w) / dw; dw = r.w; }
                    if (dh > r.h) { dw = (dw * r.h) / dh; dh = r.h; }
                    if (dw < 1) dw = 1;
                    if (dh < 1) dh = 1;
                    arc_ui_blit_slice_rect(surf, isl, r.x + (r.w - dw) / 2, r.y + (r.h - dh) / 2, dw, dh);
                }
                if (gs->shop_bought[i]) {
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + r.w - 18, r.y + 2, 16, 12 }, 0xFF205820u);
                    arc_ui_hud_draw_text(hud, surf, "IN", r.x + r.w - 16, r.y + 3, 0xFF80FF80u);
                }
                if (sel) {
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + 1, r.y + 1, r.w - 2, 1 }, 0xFFFFD866u);
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + 1, r.y + r.h - 2, r.w - 2, 1 }, 0xFFFFD866u);
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + 1, r.y + 1, 1, r.h - 2 }, 0xFFFFD866u);
                    arc_surface_fill_rect(surf, (arc_rect){ r.x + r.w - 2, r.y + 1, 1, r.h - 2 }, 0xFFFFD866u);
                }
            }
        }

        char gold_str[32];
        snprintf(gold_str, sizeof gold_str, "%d", hm ? hm->pc_gold : 200);
        arc_ui_hud_draw_text_centered(hud, surf, gold_str, x_off + 754, py + 75, 0xFFFFD866u);
        for (int ai = 0; ai < 4; ai++) {
            int cnt = hm ? hm->pc_ammo_counts[ai] : 0;
            char abuf[16];
            snprintf(abuf, sizeof abuf, "%d", cnt);
            arc_ui_hud_draw_text_centered(hud, surf, abuf, x_off + 754, py + 98 + ai * 23,
                                          (cnt > 0) ? 0xFFF4ECD8u : 0xFFC8B898u);
        }

        int has_coins = (hm && hm->pc_gold > 0) ? 1 : 0;
        if (has_coins && gs->skin.item_coins.px) {
            int dw = gs->skin.item_coins.w, dh = gs->skin.item_coins.h;
            if (dw > 64) { dh = (dh * 64) / dw; dw = 64; }
            if (dh > 32) { dw = (dw * 32) / dh; dh = 32; }
            if (dw < 1) dw = 1;
            if (dh < 1) dh = 1;
            arc_ui_blit_slice_rect(surf, &gs->skin.item_coins,
                                   x_off + 368 + (64 - dw) / 2, py + 8 + (32 - dh) / 2, dw, dh);
        }
        {
            size_t icnt = hm ? hm->inv_count : 0;
            if (icnt > 12) icnt = 12;
            static const arc_ui_art_slice k_unit_inv = { NULL, 32, 32 };
            const arc_ui_art_slice *in_slices[12];
            const arc_ui_art_slice *draw_slices[12];
            arc_rect irects[12];
            for (size_t i = 0; i < icnt; i++) {
                const arc_ui_art_slice *isl = game_shop_item_slice(gs, hm->inv_items[i]);
                draw_slices[i] = isl;
                in_slices[i]   = (isl && isl->w > 0 && isl->h > 0) ? isl : &k_unit_inv;
            }
            arc_ui_hud_pack_grid_rects(in_slices, (int)icnt, 10, 11,
                                        x_off + 368, py + 8, has_coins, irects);
            for (size_t i = 0; i < icnt; i++) {
                arc_rect r = irects[i];
                const arc_ui_art_slice *isl = draw_slices[i];
                if (r.w <= 0 || r.h <= 0 || !isl || !isl->px) continue;
                int dw = isl->w, dh = isl->h;
                if (dw > r.w) { dh = (dh * r.w) / dw; dw = r.w; }
                if (dh > r.h) { dw = (dw * r.h) / dh; dh = r.h; }
                if (dw < 1) dw = 1;
                if (dh < 1) dh = 1;
                arc_ui_blit_slice_rect(surf, isl, r.x + (r.w - dw) / 2, r.y + (r.h - dh) / 2, dw, dh);
            }
        }
        arc_ui_hud_render_inventor_buttons(surf, &gs->skin, x_off, py, 1);
        game_render_char_bottom_bar(gs, hud, surf, x_off,
            "STEP 3 OF 3: OUTFIT STARTING EQUIPMENT",
            "UP/DOWN: Select  SPACE/X: Buy  ENTER/A: Embark");
    } else if (gs->screen == ARC_GAME_LOAD_MENU) {
        int py = 41;
        if (gs->art_saveload.px) {
            arc_ui_blit_slice(surf, &gs->art_saveload, x_off, py);
        } else if (gs->art_options_bg.px) {
            arc_ui_blit_slice(surf, &gs->art_options_bg, x_off, 0);
        }
        int p_idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
        if (p_idx < 0 || p_idx >= 12) p_idx = 0;
        if (gs->load_cursor >= 0 && gs->load_cursor < 5 && gs->slot_occupied[gs->load_cursor]) {
            int32_t sl_p = gs->slot_cards[gs->load_cursor].leader_portrait_id;
            if (sl_p >= 0 && sl_p < 12) p_idx = (int)sl_p;
        }
        const arc_ui_art_slice *sl_lens = gs->skin.saveload_lens.px ? &gs->skin.saveload_lens : &gs->skin.opt_lens;
        /* saveloadpclens.art matches saveloadbackground.art exactly at (84, 10) */
        arc_ui_blit_portrait_in_lens(surf, &gs->art_portraits[p_idx], sl_lens, x_off + 84, py + 10);
        /* Right preview cutout in saveloadbackground.art: x=281..748 (468), y=51..354 (304).
         * saveshotcover.art is 468x300 -> centred vertically at y=53. Inner oval spans
         * cover-local x=20..447, y=20..279. */
        int cov_x = x_off + 281;
        int cov_y = py + 53;
        arc_surface_fill_rect(surf, (arc_rect){ cov_x, py + 51, 468, 304 }, 0xFF141210u);
        if (gs->skin.saveshot_cover.px) {
            arc_ui_blit_slice(surf, &gs->skin.saveshot_cover, cov_x, cov_y);
        }
        int cov_cx = cov_x + 234;
        arc_ui_hud_draw_text_centered(hud, surf,
                                      gs->save_menu_mode ? "SAVE CAMPAIGN" : "LOAD SAVED CAMPAIGN",
                                      cov_cx, cov_y + 46, 0xFFFFD866u);
        arc_surface_fill_rect(surf, (arc_rect){ cov_cx - 90, cov_y + 56, 180, 1 }, 0xFF8A7040u);

        char slot_labels[6][64];
        for (int i = 0; i < 5; i++) {
            if (gs->slot_occupied[i]) {
                const char *dn = gs->slot_cards[i].display_name;
                snprintf(slot_labels[i], sizeof slot_labels[i], "Slot %d: %.46s",
                         i + 1, (dn && dn[0]) ? dn : "Saved Journey");
            } else {
                snprintf(slot_labels[i], sizeof slot_labels[i], "Slot %d: [Empty Save Slot]", i + 1);
            }
        }
        snprintf(slot_labels[5], sizeof slot_labels[5], "%s",
                 gs->load_from_ingame ? "Return to Game" : "Return to Single Player");

        /* 6 rows inside the oval (rows stay within the ellipse's safe 260px width) */
        for (int i = 0; i < 6; i++) {
            int ry = cov_y + 68 + i * 30;
            int sel = (i == gs->load_cursor);
            arc_surface_fill_rect(surf, (arc_rect){ cov_cx - 130, ry, 260, 24 },
                                  sel ? 0xFF342A1Cu : 0xFF1C1610u);
            arc_surface_fill_rect(surf, (arc_rect){ cov_cx - 130, ry + 23, 260, 1 },
                                  sel ? 0xFFFFD866u : 0xFF5A482Au);
            arc_ui_hud_draw_text_centered(hud, surf, slot_labels[i], cov_cx, ry + 12,
                                          sel ? 0xFFFFEA80u : 0xFFE0D4B8u);
        }

        char card_buf[256];
        if (gs->load_cursor >= 0 && gs->load_cursor < 5 && gs->slot_occupied[gs->load_cursor]) {
            const arc_savestate_gsi *c = &gs->slot_cards[gs->load_cursor];
            int tm = c->game_time_ms / 60000;
            if (tm < 0) tm = 0;
            int hh = (tm / 60) % 24;
            int mm = tm % 60;
            int dd = c->game_time_days > 0 ? c->game_time_days : 1;
            snprintf(card_buf, sizeof card_buf, "%s\n\nLevel %d\n%s\nDay %d - %02d:%02d",
                     (c->leader_name && c->leader_name[0]) ? c->leader_name : "The Living One",
                     c->leader_level > 0 ? c->leader_level : 1,
                     (c->display_name && c->display_name[0]) ? c->display_name : "Arcanum",
                     dd, hh, mm);
        } else if (gs->save_menu_mode && hm) {
            snprintf(card_buf, sizeof card_buf,
                     "%s\n\nLevel %d\n%s\nDay %d - %02d:%02d\nGold: %d gp",
                     (hm->pc_name && hm->pc_name[0]) ? hm->pc_name : "The Living One",
                     hm->pc_level > 0 ? hm->pc_level : 1,
                     (hm->location_name && hm->location_name[0]) ? hm->location_name : "Arcanum",
                     hm->day > 0 ? hm->day : 1, hm->hour, hm->minute, hm->pc_gold);
        } else {
            snprintf(card_buf, sizeof card_buf,
                     "Empty Save Slot\n\nNo recorded journey in this slot.");
        }
        arc_ui_hud_draw_text_wrapped(hud, surf, card_buf,
                                     x_off + 46, py + 122, 134, 20, 0xFFE0D4B8u);

        game_render_char_bottom_bar(gs, hud, surf, x_off,
            gs->save_menu_mode ? "SELECT DESTINATION SAVE SLOT" : "SELECT SAVED GAME SLOT",
            gs->save_menu_mode
                ? "ENTER/A: Save to Selected Slot   TAB: Load Mode   ESC/B: Back"
                : (gs->load_from_ingame
                    ? "ENTER/A: Load Selected Slot   TAB: Save Mode   ESC/B: Back"
                    : "ENTER/A: Load Selected Slot     ESC/B: Back to Menu"));
    } else if (gs->screen == ARC_GAME_OPTIONS_MENU) {
        int py = 41;
        if (gs->art_options_bg.px) {
            arc_ui_blit_slice(surf, &gs->art_options_bg, x_off, 0);
        }
        int p_idx = gs->custom_mode ? gs->custom_race : gs->char_idx;
        if (p_idx < 0 || p_idx >= 12) p_idx = 0;
        arc_ui_blit_portrait_in_lens(surf, &gs->art_portraits[p_idx], &gs->skin.opt_lens, x_off + 84, py + 26);
        arc_ui_hud_draw_text_centered(hud, surf, "ARCANUM OPTIONS", x_off + 490, py + 38, 0xFFFFD866u);
        static const char * const k_diff_lbl[3] = {
            "Difficulty: Normal", "Difficulty: Hard", "Difficulty: Easy"
        };
        int df = gs->opt_difficulty;
        if (df < 0 || df >= 3) df = 0;
        int mv = gs->sfx.mix ? (int)gs->sfx.level[ARC_SFX_CAT_MUSIC] : (hm ? hm->opt_music_vol : 5);
        int sv = gs->sfx.mix ? (int)gs->sfx.level[ARC_SFX_CAT_SFX] : (hm ? hm->opt_sfx_vol : 5);
        char m_lbl[32], s_lbl[32];
        snprintf(m_lbl, sizeof m_lbl, "Music Vol: %d/10", mv);
        snprintf(s_lbl, sizeof s_lbl, "SFX Vol: %d/10", sv);
        const char *f_opts[6] = {
            (hm && hm->combat_tb) ? "Combat: Turn-Based" : "Combat: Real-Time",
            (hud->layout.cfg.compact_ui) ? "HUD: Compact (F10)" : "HUD: Full Bar (F10)",
            k_diff_lbl[df],
            m_lbl,
            s_lbl,
            "Return to Main Menu"
        };
        const char *f_descs[6] = {
            "Choose between Real-Time action or classic Turn-Based AP combat.",
            "Toggle between the classic full Arcanum interface bar and Compact F10 badges.",
            "Adjust combat difficulty (Easy, Normal, or Hard).",
            "Cycle music playback volume level (0 to 10).",
            "Cycle sound effects volume level (0 to 10).",
            "Save settings and return to the Arcanum Main Menu."
        };
        int cur = gs->opt_cursor;
        if (cur < 0 || cur >= 6) cur = 0;
        for (int i = 0; i < 8; i++) {
            int col_idx = i / 4;
            int row_idx = i % 4;
            int sx = x_off + (col_idx == 0 ? 260 : 530);
            int sy = py + 80 + row_idx * 72;
            if (gs->skin.opt_mini.px) {
                arc_ui_blit_slice(surf, &gs->skin.opt_mini, sx, sy);
            }
            if (i < 6) {
                int sel = (i == cur);
                if (sel) {
                    arc_surface_fill_rect(surf, (arc_rect){ sx + 28, sy + 40, 156, 2 }, 0xFFFFD866u);
                }
                arc_ui_hud_draw_text_centered(hud, surf, f_opts[i], sx + 106, sy + 28,
                                              sel ? 0xFFFFEA80u : 0xFFE0D4B8u);
            }
        }
        arc_ui_hud_draw_text_wrapped(hud, surf, f_descs[cur],
                                     x_off + 58, py + 190, 148, 18, 0xFFE0D4B8u);
        arc_ui_hud_draw_text_centered(hud, surf, "ARCANUM SYSTEM CONFIGURATION",
                                      x_off + 400, 514, 0xFFF4ECD8u);
        arc_ui_hud_draw_text_centered(hud, surf, "UP/DOWN: Select Option    ENTER/A: Toggle    ESC/B: Back",
                                      x_off + 400, 544, 0xFFD0C4A8u);
    } else if (gs->screen == ARC_GAME_CREDITS) {
        if (gs->art_mainmenu.px) {
            arc_ui_blit_slice(surf, &gs->art_mainmenu, x_off, 0);
        }
        arc_surface_fill_rect(surf, (arc_rect){ x_off + 190, 90, 420, 380 }, 0xFF141210u);
        arc_ui_hud_draw_text_centered(hud, surf, "ARCANUM: OF STEAMWORKS & MAGICK OBSCURA",
                                      x_off + 400, 124, 0xFFFFE898u);
        arc_ui_hud_draw_text_centered(hud, surf, "Original Game: Troika Games",
                                      x_off + 400, 174, 0xFFE8DFC8u);
        arc_ui_hud_draw_text_centered(hud, surf, "Tim Cain, Leonard Boyarsky, Jason D. Anderson",
                                      x_off + 400, 200, 0xFFD0C4A8u);
        arc_ui_hud_draw_text_centered(hud, surf, "Unofficial Arcanum Patch 2.0.2: Drog Black Tooth",
                                      x_off + 400, 246, 0xFFE8DFC8u);
        arc_ui_hud_draw_text_centered(hud, surf, "Native Clean-Room Engine Port + Couch Co-op: arcport",
                                      x_off + 400, 292, 0xFFE8DFC8u);
        arc_ui_hud_draw_text_centered(hud, surf, "Press ESC, Enter, or B to Return",
                                      x_off + 400, 418, 0xFFFFE898u);
    }

    /* Draw real cursor.art on top of front-end menus */
    int cx = hm && hm->p1_cursor_active ? hm->p1_cursor_x : gs->mouse_x;
    int cy = hm && hm->p1_cursor_active ? hm->p1_cursor_y : gs->mouse_y;
    if (cx > 0 || cy > 0) {
        if (gs->skin.cursor_art.px) {
            arc_ui_blit_slice(surf, &gs->skin.cursor_art, cx, cy);
        }
    }
}

#if ARCPORT_HAVE_SDL
typedef struct real_map_window_state {
    arc_real_map_vfs_scene rms_vfs;
    int                    center_tx;
    int                    center_ty;
    int                    coop;
    int                    coop_disabled;
    int                    live;
    arc_realmap_ctl        ctl;
    arc_mkb                mkb_p1;
    arc_mkb                mkb_p2;
    arc_bindings           bindings_p1;
    arc_bindings           bindings_p2;
    arc_touch              touch_p1;
    arc_pad                pad_p1;
    arc_pad                pad_p2;
    arc_action_queue       act_q;
    arc_action             act_buf[128];
    arc_coop_live          live_in;
    arc_input_sdl          input_sdl;
    arc_pad_roster         roster;
    SDL_GameController    *pad[ARC_COOP_LIVE_MAX_PADS];
    int32_t                pad_id[ARC_COOP_LIVE_MAX_PADS];
    arc_clock              clk;
    int                    render_w;
    int                    render_h;
    int                    p1_aim_seen; /* B-130: P1 pad cursor motion seen */
    int                    p2_aim_seen; /* B-116: P2 pad cursor motion seen */
    int                    hud_enabled;
    int                    hud_press_consumed[2];
    arc_ui_hud             hud;
    arc_ui_hud_model       hud_model;
    int                    game_mode;
    arc_vfs               *vfs_borrowed;
    arc_game_session       game;
    int                    sfx_last_screen; /* ARC-15: UI-transition detect */
    arc_scene_ground_cache ground_cache;
    uint64_t               last_frame_sig;
    int                    last_frame_valid;
    uint64_t               live_tick_anchor_us;
    uint64_t               live_sub_us;
    uint64_t               live_wall_last_us;
    uint64_t               live_accum_us;
    int32_t                live_cam_sub_x_fp, live_cam_sub_y_fp;
    int32_t                live_p1_sub_x_fp, live_p1_sub_y_fp;
    int32_t                live_p2_sub_x_fp, live_p2_sub_y_fp;
    int16_t                pad_lx[ARC_PLAYER_COUNT], pad_ly[ARC_PLAYER_COUNT];
    int                    smooth_cam_enabled;
    int                    cam_smooth_valid;
    int                    cam_smooth_cx, cam_smooth_cy;
    int32_t                cam_smooth_x_fp, cam_smooth_y_fp;
    uint64_t               cam_smooth_last_us;
    int                    last_render_valid;
    int                    last_render_ox, last_render_oy;
    arc_coop_cam           last_render_cam;
    arc_gpu_ctx            gpu;
    int                    gfx_quality;
    int                    gfx_crt;
    int                    gpu_inited;
    int                    gpu_failed;
    arc_gpu_stats          gpu_stats_saved;
    uint32_t              *hud_gpu_px;
    arc_surface            hud_gpu_surf;
    int                    hud_gpu_was_bar_only;
    uint64_t               last_hud_sig;
    int                    last_hud_valid;
    uint64_t               last_gpu_sig;
    int                    last_gpu_valid;
    int                    advance_done_valid;
    uint64_t               advance_done_frame;
} real_map_window_state;

static void game_clear_p2_path(real_map_window_state *st)
{
    st->ctl.p2_has_target = 0;
    st->ctl.p2_has_path = 0;
    st->game.p2_buf_dx = 0;
    st->game.p2_buf_dy = 0;
    st->game.p2_buf_ttl_ms = 0u;
}

static int game_any_hud_modal_open(const arc_ui_hud_model *hm);

static arc_walk_win *game_walk_win(const real_map_window_state *st)
{
    if (!st || !st->ctl.walk_migrate_ctx) return NULL;
    return ((arc_ctl_walk_bundle *)st->ctl.walk_migrate_ctx)->win;
}

static const arc_walk_win *game_los_walk_win(const real_map_window_state *st)
{
    if (!st) return NULL;
    const arc_walk_win *ww = game_walk_win(st);
    return ww ? ww : st->rms_vfs.rms.adapter.walk_win;
}

static int game_p1x(const real_map_window_state *st)
{
    return (st->coop || st->ctl.p1_walk) ? st->rms_vfs.rms.scene.coop.p1x : st->ctl.center_tx;
}

static int game_p1y(const real_map_window_state *st)
{
    return (st->coop || st->ctl.p1_walk) ? st->rms_vfs.rms.scene.coop.p1y : st->ctl.center_ty;
}

/* ARC-06: window-controller sync for script-driven PC/P2 teleports (SAT 44
 * Teleport / 102 FadeAndTeleport), defined after the full window state. The
 * same invariants as world-map travel: recenter the scene, drop pending walk
 * targets/paths, move the co-op sprites, migrate the A* walk window. Returns
 * 0 when the session is headless (no window controller attached). */
static int game_vm_pc_teleport_sync(real_map_window_state *st, int32_t x, int32_t y)
{
    if (!st) return 0;
    /* saturation: the co-op companion spawns one tile NW of the PC — a raw
     * x-1/y-1 would overflow at INT32_MIN (gate P2, signed overflow UB)    */
    int32_t p2x = (x > INT32_MIN) ? x - 1 : x;
    int32_t p2y = (y > INT32_MIN) ? y - 1 : y;
    arc_real_map_scene_set_center(&st->rms_vfs.rms, x, y);
    st->center_tx = x;
    st->center_ty = y;
    st->ctl.center_tx = x;
    st->ctl.center_ty = y;
    st->ctl.pan_px = 0;
    st->ctl.pan_py = 0;
    st->ctl.press_down = 0;
    st->ctl.dragging = 0;
    st->ctl.has_target = 0;
    st->ctl.has_path = 0;
    st->ctl.p2_has_target = 0;
    st->ctl.p2_has_path = 0;
    if (st->coop || st->ctl.p1_walk) {
        st->rms_vfs.rms.scene.coop.p1x = x;
        st->rms_vfs.rms.scene.coop.p1y = y;
    }
    if (st->coop || st->game.virgil_joined) {
        st->rms_vfs.rms.scene.coop.p2x = p2x;
        st->rms_vfs.rms.scene.coop.p2y = p2y;
    }
    if (st->ctl.walk_migrate) {
        (void)st->ctl.walk_migrate(st->ctl.walk_migrate_ctx, x, y);
    }
    return 1;
}

static void game_vm_p2_teleport_sync(real_map_window_state *st, int32_t x, int32_t y)
{
    if (!st) return;
    /* a running walk towards the OLD position must not survive the jump
     * (gate P2: stale p2 target/path kept moving the companion back)      */
    st->ctl.p2_has_target = 0;
    st->ctl.p2_has_path = 0;
    if (st->coop || st->game.virgil_joined) {
        st->rms_vfs.rms.scene.coop.p2x = x;
        st->rms_vfs.rms.scene.coop.p2y = y;
    }
}

static uint32_t dir_from_step(int dx, int dy, uint32_t prev_rot)
{
    if (dx == 0 && dy == 0) return prev_rot;
    int sx = (dy - dx) * 2;
    int sy = dx + dy;
    int ax = sx < 0 ? -sx : sx;
    int ay = sy < 0 ? -sy : sy;
    int diag_x = sx;
    int diag_y = sy;
    if (ax * 12 < ay * 5) diag_x = 0;
    else if (ay * 12 < ax * 5) diag_y = 0;
    if (diag_x == 0 && diag_y < 0)  return 0u; /* N  (-1,-1) */
    if (diag_x > 0  && diag_y < 0)  return 1u; /* NE (-1, 0) */
    if (diag_x > 0  && diag_y == 0) return 2u; /* E  (-1,+1) */
    if (diag_x > 0  && diag_y > 0)  return 3u; /* SE ( 0,+1) */
    if (diag_x == 0 && diag_y > 0)  return 4u; /* S  (+1,+1) */
    if (diag_x < 0  && diag_y > 0)  return 5u; /* SW (+1, 0) */
    if (diag_x < 0  && diag_y == 0) return 6u; /* W  (+1,-1) */
    if (diag_x < 0  && diag_y < 0)  return 7u; /* NW ( 0,-1) */
    return prev_rot;
}

static void screen_dir_to_iso_step(int sdx, int sdy, int *out_tx, int *out_ty)
{
    /* Map 8-way screen-space stick/WASD vector (sdx, sdy) to isometric tile step:
     * Screen UP    ( 0, -1) -> N  (-1, -1)
     * Screen DOWN  ( 0, +1) -> S  (+1, +1)
     * Screen LEFT  (-1,  0) -> W  (+1, -1)
     * Screen RIGHT (+1,  0) -> E  (-1, +1)
     * Screen NW    (-1, -1) -> NW ( 0, -1)
     * Screen NE    (+1, -1) -> NE (-1,  0)
     * Screen SW    (-1, +1) -> SW (+1,  0)
     * Screen SE    (+1, +1) -> SE ( 0, +1) */
    if (sdx == 0 && sdy < 0)      { *out_tx = -1; *out_ty = -1; }
    else if (sdx == 0 && sdy > 0) { *out_tx =  1; *out_ty =  1; }
    else if (sdx < 0 && sdy == 0) { *out_tx =  1; *out_ty = -1; }
    else if (sdx > 0 && sdy == 0) { *out_tx = -1; *out_ty =  1; }
    else if (sdx < 0 && sdy < 0)  { *out_tx =  0; *out_ty = -1; }
    else if (sdx > 0 && sdy < 0)  { *out_tx = -1; *out_ty =  0; }
    else if (sdx < 0 && sdy > 0)  { *out_tx =  1; *out_ty =  0; }
    else if (sdx > 0 && sdy > 0)  { *out_tx =  0; *out_ty =  1; }
    else                          { *out_tx =  0; *out_ty =  0; }
}

static void game_adjust_char_point(real_map_window_state *st, int row, int delta)
{
    arc_ui_hud_model *hm = &st->hud_model;
    arc_prog_rules pr_eff = *game_prog_rules_for(&st->game);
    pr_eff.hp_base += (int32_t)st->game.pc_bonus_hp_cp * 4;
    pr_eff.fatigue_base += (int32_t)st->game.pc_bonus_ft_cp * 4;
    int lv = (hm->pc_level > 0) ? hm->pc_level : 1;
    if (row >= 0 && row < 8) {
        int idx = st->game.custom_mode ? st->game.custom_race : st->game.char_idx;
        int mod = game_race_mod(idx, row);
        int max_stat = 20 + mod;
        if (max_stat < 1) max_stat = 1;
        int min_stat = (mod < 0) ? (4 + mod) : 4;
        if (min_stat < 1) min_stat = 1;
        if (delta > 0 && hm->pc_char_points > 0 && hm->pc_stats[row] < max_stat) {
            hm->pc_stats[row]++;
            hm->pc_char_points--;
        } else if (delta < 0 && hm->pc_stats[row] > min_stat) {
            hm->pc_stats[row]--;
            hm->pc_char_points++;
        }
        /* ARC-02 (audit #9) no-heal invariant: re-derive the pools from the
         * edited stats WITHOUT healing. The current pool only tracks the max
         * delta (max up -> current up by the delta, max down -> clamped);
         * the former code set hp/fatigue = max and fully healed a wounded
         * character on every stat edit. */
        arc_prog_apply_derived_for_level(&pr_eff, hm->pc_stats, lv,
                                         &hm->hp, &hm->max_hp,
                                         &hm->fatigue, &hm->max_fatigue);
        hm->pc_speed  = hm->pc_stats[2];
        hm->pc_max_wt = hm->pc_stats[0] * 500;
        game_recalc_pc_equipment_stats(&st->game, hm, NULL);
        if (st->game.screen == ARC_GAME_CHAR_EDIT && (row == 3 || row == 7)) {
            int be = hm->pc_stats[3] > 0 ? hm->pc_stats[3] : 8;
            int ch = hm->pc_stats[7] > 0 ? hm->pc_stats[7] : 8;
            int rmod = ((be - 10) * 2) + ((ch - 10) * 2) + ((ch < 10) ? 1 : 0);
            int r_init = 50 + rmod;
            if (r_init < 0) r_init = 0;
            if (r_init > 100) r_init = 100;
            st->game.dlg_reaction = r_init;
            hm->virgil_reaction = r_init;
        }
    } else if (row >= 8 && row < 12) {
        int s = row - 8;
        if (hm->char_tab == 0) {
            int sub = (hm->skill_subtab >= 0 && hm->skill_subtab < 4) ? hm->skill_subtab : 0;
            int s_idx = sub * 4 + s;
            if (delta > 0 && hm->pc_char_points > 0 && hm->pc_skill_ranks[s_idx] < 5) {
                hm->pc_skill_ranks[s_idx]++;
                hm->pc_char_points--;
            } else if (delta < 0 && hm->pc_skill_ranks[s_idx] > 0) {
                hm->pc_skill_ranks[s_idx]--;
                hm->pc_char_points++;
            }
        } else if (hm->char_tab == 1) {
            int t_page = ((hm->skill_subtab & 7) >= 4) ? 4 : 0;
            int t_idx = t_page + s;
            if (t_idx >= 0 && t_idx < 8) {
                if (delta > 0 && hm->pc_char_points > 0 && hm->pc_tech_ranks[t_idx] < 7) {
                    hm->pc_tech_ranks[t_idx]++;
                    hm->pc_char_points--;
                    int32_t apt = hm->pc_aptitude + 5;
                    if (apt > 100) apt = 100;
                    hm->pc_aptitude = apt;
                    hm->aptitude = apt;
                } else if (delta < 0 && hm->pc_tech_ranks[t_idx] > 0) {
                    hm->pc_tech_ranks[t_idx]--;
                    hm->pc_char_points++;
                    int32_t apt = hm->pc_aptitude - 5;
                    if (apt < -100) apt = -100;
                    hm->pc_aptitude = apt;
                    hm->aptitude = apt;
                }
            }
        } else {
            int m_page = ((hm->skill_subtab & 15) / 4) * 4;
            int m_idx = m_page + s;
            if (m_idx >= 0 && m_idx < 16) {
                if (delta > 0 && hm->pc_char_points > 0 && hm->pc_spell_ranks[m_idx] < 5) {
                    hm->pc_spell_ranks[m_idx]++;
                    hm->pc_char_points--;
                    int32_t apt = hm->pc_aptitude - 5;
                    if (apt < -100) apt = -100;
                    hm->pc_aptitude = apt;
                    hm->aptitude = apt;
                } else if (delta < 0 && hm->pc_spell_ranks[m_idx] > 0) {
                    hm->pc_spell_ranks[m_idx]--;
                    hm->pc_char_points++;
                    int32_t apt = hm->pc_aptitude + 5;
                    if (apt > 100) apt = 100;
                    hm->pc_aptitude = apt;
                    hm->aptitude = apt;
                }
            }
        }
    } else if (row == 12 || row == 13) {
        if (row == 12) {
            if (delta > 0 && hm->pc_char_points > 0 && st->game.pc_bonus_hp_cp < 31) {
                st->game.pc_bonus_hp_cp++;
                hm->pc_char_points--;
            } else if (delta < 0 && st->game.pc_bonus_hp_cp > 0) {
                st->game.pc_bonus_hp_cp--;
                hm->pc_char_points++;
            }
            pr_eff.hp_base = game_prog_rules_for(&st->game)->hp_base + (int32_t)st->game.pc_bonus_hp_cp * 4;
        } else {
            if (delta > 0 && hm->pc_char_points > 0 && st->game.pc_bonus_ft_cp < 31) {
                st->game.pc_bonus_ft_cp++;
                hm->pc_char_points--;
            } else if (delta < 0 && st->game.pc_bonus_ft_cp > 0) {
                st->game.pc_bonus_ft_cp--;
                hm->pc_char_points++;
            }
            pr_eff.fatigue_base = game_prog_rules_for(&st->game)->fatigue_base + (int32_t)st->game.pc_bonus_ft_cp * 4;
        }
        arc_prog_apply_derived_for_level(&pr_eff, hm->pc_stats, lv,
                                         &hm->hp, &hm->max_hp,
                                         &hm->fatigue, &hm->max_fatigue);
        arc_combat *acp_cb = game_cb(&st->game);
        arc_combat_actor *acp_pc = acp_cb ? arc_combat_get_actor(acp_cb, GAME_CB_PC_ID) : NULL;
        if (acp_pc && !acp_pc->dead) {
            acp_pc->max_hp = hm->max_hp;
            acp_pc->hp = hm->hp;
            acp_pc->max_fatigue = hm->max_fatigue;
            acp_pc->fatigue = hm->fatigue;
        }
    }
}

static void game_toggle_shop_item(real_map_window_state *st, int idx)
{
    if (idx < 0 || idx >= 8) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (gs->shop_bought[idx]) {
        gs->shop_bought[idx] = 0;
        hm->pc_gold += k_shop_catalog[idx].cost;
    } else if (hm->pc_gold >= k_shop_catalog[idx].cost) {
        gs->shop_bought[idx] = 1;
        hm->pc_gold -= k_shop_catalog[idx].cost;
    }
    game_sync_shop_inventory(gs, hm);
}

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      err;
} arc_sav_wr;

static void sav_wr_bytes(arc_sav_wr *w, const void *src, size_t n)
{
    if (!w || w->err) return;
    if (w->pos + n > w->cap) { w->err = 1; return; }
    if (n > 0) memcpy(w->buf + w->pos, src, n);
    w->pos += n;
}

static void sav_wr_u8(arc_sav_wr *w, uint8_t v)
{
    sav_wr_bytes(w, &v, 1);
}

static void sav_wr_u32(arc_sav_wr *w, uint32_t v)
{
    uint8_t b[4] = {
        (uint8_t)(v & 0xFFu),
        (uint8_t)((v >> 8) & 0xFFu),
        (uint8_t)((v >> 16) & 0xFFu),
        (uint8_t)((v >> 24) & 0xFFu)
    };
    sav_wr_bytes(w, b, 4);
}

static void sav_wr_i32(arc_sav_wr *w, int32_t v)
{
    sav_wr_u32(w, (uint32_t)v);
}

static void sav_wr_u64(arc_sav_wr *w, uint64_t v)
{
    sav_wr_u32(w, (uint32_t)(v & 0xFFFFFFFFu));
    sav_wr_u32(w, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static void sav_wr_str(arc_sav_wr *w, const char *s, size_t fixed_len)
{
    char tmp[128];
    if (fixed_len > sizeof tmp) fixed_len = sizeof tmp;
    memset(tmp, 0, fixed_len);
    if (s && s[0] && fixed_len > 1) {
        size_t sl = strlen(s);
        if (sl >= fixed_len) sl = fixed_len - 1;
        memcpy(tmp, s, sl);
    }
    sav_wr_bytes(w, tmp, fixed_len);
}

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
    int            err;
} arc_sav_rd;

static void sav_rd_bytes(arc_sav_rd *r, void *dst, size_t n)
{
    if (!r || r->err) return;
    if (r->pos + n > r->len) { r->err = 1; return; }
    if (dst && n > 0) memcpy(dst, r->buf + r->pos, n);
    r->pos += n;
}

static uint8_t sav_rd_u8(arc_sav_rd *r)
{
    uint8_t v = 0;
    sav_rd_bytes(r, &v, 1);
    return v;
}

static uint32_t sav_rd_u32(arc_sav_rd *r)
{
    uint8_t b[4] = { 0, 0, 0, 0 };
    sav_rd_bytes(r, b, 4);
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int32_t sav_rd_i32(arc_sav_rd *r)
{
    return (int32_t)sav_rd_u32(r);
}

static uint64_t sav_rd_u64(arc_sav_rd *r)
{
    uint64_t lo = (uint64_t)sav_rd_u32(r);
    uint64_t hi = (uint64_t)sav_rd_u32(r);
    return lo | (hi << 32);
}

static void sav_rd_str(arc_sav_rd *r, char *dst, size_t dst_cap, size_t fixed_len)
{
    char tmp[128];
    if (fixed_len > sizeof tmp) { r->err = 1; return; }
    memset(tmp, 0, sizeof tmp);
    sav_rd_bytes(r, tmp, fixed_len);
    tmp[fixed_len < sizeof tmp ? fixed_len : sizeof tmp - 1] = '\0';
    if (dst && dst_cap > 0) {
        snprintf(dst, dst_cap, "%s", tmp);
    }
}

static void game_trigger_player_oneshot(real_map_window_state *st, uint32_t player,
                                        uint8_t anim, uint8_t hold);

#include "main_save.inc"

static void game_activate_menu_item(real_map_window_state *st)
{
    arc_game_session *gs = &st->game;
    if (gs->screen == ARC_GAME_MAIN_MENU) {
        if (gs->menu_cursor == 0) {
            gs->screen = ARC_GAME_SINGLE_PLAYER;
            gs->sp_cursor = 0;
        } else if (gs->menu_cursor == 1) {
            gs->screen = ARC_GAME_OPTIONS_MENU;
            gs->opt_cursor = 0;
        } else if (gs->menu_cursor == 2) {
            gs->screen = ARC_GAME_CREDITS;
        } else if (gs->menu_cursor == 3) {
            SDL_Event qev;
            memset(&qev, 0, sizeof qev);
            qev.type = SDL_QUIT;
            SDL_PushEvent(&qev);
        }
    } else if (gs->screen == ARC_GAME_SINGLE_PLAYER) {
        if (gs->sp_cursor == 0) {
            gs->screen = ARC_GAME_NEW_GAME_MENU;
            gs->new_game_cursor = 0;
        } else if (gs->sp_cursor == 1) {
            gs->load_from_ingame = 0;
            gs->save_menu_mode = 0;
            gs->load_cursor = 0;
            game_refresh_save_slots(gs);
            gs->screen = ARC_GAME_LOAD_MENU;
        } else if (gs->sp_cursor == 2) {
            game_refresh_save_slots(gs);
            int latest = -1;
            for (int si = 0; si < 5; si++) {
                if (gs->slot_occupied[si]) { latest = si; break; }
            }
            if (latest >= 0) {
                (void)game_load_slot(st, latest);
            } else {
                gs->screen = ARC_GAME_NEW_GAME_MENU;
                gs->new_game_cursor = 0;
            }
        } else if (gs->sp_cursor == 3) {
            if (gs->splash_bik_path && st->clk.source == arc_time_monotonic_ms) {
                size_t len = 0u;
                void *raw = arc_vfs_read(gs->vfs_borrowed, gs->splash_bik_path, &len, NULL, 0);
                if (raw) gs->splash_bik_player = arc_bik_player_open_mem(raw, len, 44100);
                free(raw);
            }
            gs->screen = ARC_GAME_SPLASH;
            gs->splash_ticks = 0;
            gs->splash_bik_frame = 0;
        } else if (gs->sp_cursor == 4) {
            gs->screen = ARC_GAME_MAIN_MENU;
        }
    } else if (gs->screen == ARC_GAME_NEW_GAME_MENU) {
        if (gs->new_game_cursor == 0 || gs->new_game_cursor == 1) {
            gs->custom_mode = (gs->new_game_cursor == 1) ? 1 : 0;
            game_apply_selected_character(gs, &st->rms_vfs.rms, &st->hud_model);
            sync_crash_passenger_corpses(gs, &st->rms_vfs);
            gs->screen = ARC_GAME_CHAR_SELECT;
        } else {
            gs->screen = ARC_GAME_SINGLE_PLAYER;
        }
    } else if (gs->screen == ARC_GAME_CHAR_SELECT) {
        game_apply_selected_character(gs, &st->rms_vfs.rms, &st->hud_model);
        sync_crash_passenger_corpses(gs, &st->rms_vfs);
        gs->screen = ARC_GAME_CHAR_EDIT;
    } else if (gs->screen == ARC_GAME_CHAR_EDIT) {
        gs->screen = ARC_GAME_CHAR_SHOP;
    } else if (gs->screen == ARC_GAME_CHAR_SHOP) {
        game_sync_shop_inventory(gs, &st->hud_model);
        sync_crash_passenger_corpses(gs, &st->rms_vfs);
        arc_fow_reset(&gs->fow);
        gs->screen = ARC_GAME_INGAME;
        gs->sec_scr_sx = INT32_MIN; gs->sec_scr_sy = INT32_MIN;
        gs->sec_scr_last_tx = INT32_MIN; gs->sec_scr_last_ty = INT32_MIN;
        game_sec_scripts_dispatch(gs);
        if (!gs->virgil_met) {
            game_open_virgil_dialogue(gs, &st->hud, &st->hud_model);
        }
    } else if (gs->screen == ARC_GAME_LOAD_MENU) {
        if (gs->load_cursor == 5) {
            gs->screen = gs->load_from_ingame ? ARC_GAME_INGAME : ARC_GAME_SINGLE_PLAYER;
            gs->load_from_ingame = 0;
            gs->save_menu_mode = 0;
            return;
        }
        if (gs->load_cursor < 0 || gs->load_cursor >= 5) return;
        if (gs->save_menu_mode) {
            (void)game_save_slot(st, gs->load_cursor);
            gs->screen = ARC_GAME_INGAME;
            gs->load_from_ingame = 0;
            gs->save_menu_mode = 0;
            return;
        }
        if (!gs->slot_occupied[gs->load_cursor]) {
            return; /* empty slot: nothing to load */
        }
        (void)game_load_slot(st, gs->load_cursor);
    } else if (gs->screen == ARC_GAME_OPTIONS_MENU) {
        if (gs->opt_cursor == 0) {
            st->hud_model.combat_tb = !st->hud_model.combat_tb;
        } else if (gs->opt_cursor == 1) {
            (void)arc_ui_toggle_compact(&st->hud.layout);
        } else if (gs->opt_cursor == 2) {
            gs->opt_difficulty = (gs->opt_difficulty + 1) % 3;
            st->hud_model.opt_difficulty = gs->opt_difficulty;
        } else if (gs->opt_cursor == 3) {
            game_audio_lock(gs);
            game_sfx_ensure(gs);
            int nv = ((int)gs->sfx.level[ARC_SFX_CAT_MUSIC] + 1) % 11;
            arc_sfx_bus_set_level(&gs->sfx, ARC_SFX_CAT_MUSIC, nv);
#if ARCPORT_HAVE_SDL
            game_music_sync_fade_gain(gs);
#endif
            game_audio_unlock(gs);
            st->hud_model.opt_music_vol = nv;
        } else if (gs->opt_cursor == 4) {
            game_audio_lock(gs);
            game_sfx_ensure(gs);
            int nv = ((int)gs->sfx.level[ARC_SFX_CAT_SFX] + 1) % 11;
            arc_sfx_bus_set_level(&gs->sfx, ARC_SFX_CAT_SFX, nv);
            game_audio_unlock(gs);
            st->hud_model.opt_sfx_vol = nv;
        } else if (gs->opt_cursor == 5) {
            gs->screen = ARC_GAME_MAIN_MENU;
        }
    } else if (gs->screen == ARC_GAME_CREDITS) {
        gs->screen = ARC_GAME_MAIN_MENU;
    }
}

/* ARC-20 (audit #3/#7): item use/equip dispatches on INSTANCE/PROTO identity
 * (view uid -> own .pro id -> resolved gameplay fields) — NEVER on the
 * display name. A view row without an instance uid has NO identity and fails
 * closed to a neutral "Readied" (ARC-01 uid-0 doctrine): no name-guessed
 * effect, no free restore. Consumables (proto type FOOD) restore fixed
 * placeholder amounts AND CONSUME the instance (world removal + destroy +
 * view drop) — a failed removal never fires the restore. */
#define ARC_GAME_AI_ID_PC       0x80000001u
#define ARC_GAME_AI_ID_FOLLOWER 0x80000002u

static int  game_critter_xp_gain(const arc_game_session *gs, const arc_combat_actor *a);
static int  game_apply_kill_xp_and_sync(arc_game_session *gs, arc_ui_hud_model *hm,
                                        arc_combat *cb, int xp_gain,
                                        const char *mname, int by_virgil);
static void game_spawn_vfx(real_map_window_state *st, int32_t tx, int32_t ty,
                           uint16_t msg_idx, uint8_t translucent);
static void game_trigger_mob_oneshot(real_map_window_state *st, size_t mi,
                                     uint8_t anim, uint8_t hold);
static void game_start_mob_death(real_map_window_state *st, size_t mi, int crit);
static void game_spawn_projectile(real_map_window_state *st,
                                  int32_t from_tx, int32_t from_ty,
                                  int32_t to_tx, int32_t to_ty,
                                  uint8_t kind);
static void game_spawn_float_text(real_map_window_state *st, int32_t tx, int32_t ty,
                                  const char *txt, uint32_t argb);
static int game_p2_pad_connected(const real_map_window_state *st);
static int game_p2_is_human(const real_map_window_state *st);
static void game_end_tb_turn(real_map_window_state *st);

static void game_use_inventory_item(real_map_window_state *st, int idx)
{
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (idx < 0 || (size_t)idx >= hm->inv_count || !hm->inv_items[idx]) return;
    if (hm->hp <= 0 && hm->max_hp > 0) return;
    if (gs->pc_unconscious && hm->hp > 0) return;
    const char *item = hm->inv_items[idx];

    arc_map_gameplay_fields gf;
    memset(&gf, 0, sizeof gf);
    int identified = 0;
    int32_t used_pro_id = 0;
    if (gs->invw && gs->inv_uids[idx] != 0) {
        int32_t h = arc_inv_find_uid(gs->invw, gs->inv_uids[idx]);
        if (h != 0) {
            used_pro_id = arc_inv_pro_id(gs->invw, h);
            identified = game_resolve_gameplay_fields(gs, used_pro_id, &gf) == ARC_FMT_OK;
        }
    }
    if (!identified) {
        snprintf(gs->status_buf, sizeof gs->status_buf, "Readied %s.", item);
        hm->status_line = gs->status_buf;
        return;
    }
    switch (arc_map_use_kind_from_fields(&gf)) {
    case ARC_MAP_USE_WEAPON: {
        /* Visual art class derived from the REAL .pro damage profile. */
        unsigned nib = 4u;
        int wc = game_classify_weapon(&gf);
        if (wc == GAME_WCLASS_BOW) nib = 8u;
        else if (wc == GAME_WCLASS_FIREARM) nib = (gf.weapon_range >= 16) ? 10u : 9u;
        else if (wc == GAME_WCLASS_THROWING) nib = 2u;
        else if (gf.weapon_dmg_max > 0 && gf.weapon_dmg_max <= 6) nib = 2u;
        else if (gf.weapon_dmg_max > 12) nib = 3u;
        st->rms_vfs.rms.p1_base_aid = (st->rms_vfs.rms.p1_base_aid & ~0xFu) | nib;
        uint32_t new_uid = gs->inv_uids[idx];
        gs->eq_weapon_uid = new_uid;   /* identity, not the name */
        if (gs->eq_weapon_hp_uid != new_uid || gs->eq_weapon_max_hp != gf.hp_pts) {
            gs->eq_weapon_hp_uid = new_uid;
            gs->eq_weapon_hp = gf.hp_pts;
            gs->eq_weapon_max_hp = gf.hp_pts;
        }
        hm->eq_weapon = item;
        if (gf.has_weapon_stats && gf.weapon_dmg_max >= gf.weapon_dmg_min) {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Equipped %s in main hand (DMG %d-%d).",
                     item, (int)gf.weapon_dmg_min, (int)gf.weapon_dmg_max);
        } else {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Equipped %s in main hand.", item);
        }
        hm->status_line = gs->status_buf;
        game_inv_cursor_sync_visible(&st->hud, hm);
        return;
    }
    case ARC_MAP_USE_ARMOR: {
        uint32_t cov = (gf.item_inv_aid >> 14) & 7u;
        uint32_t sub = (gf.item_inv_aid >> 6) & 0xFu;
        uint32_t uid = gs->inv_uids[idx];
        const char *slot_lbl = "torso";
        if (cov == 1u) {
            gs->eq_shield_uid = uid;
            hm->eq_shield = item;
            slot_lbl = "off-hand";
            if (gs->vfs_borrowed) {
                uint32_t cand = st->rms_vfs.rms.p1_base_aid | (1u << 19);
                arc_objaid_result cres;
                if (arc_objaid_resolve(&st->rms_vfs.rms.objaid_tables, cand,
                                       game_vfs_exists_cb, gs->vfs_borrowed, &cres) == ARC_FMT_OK &&
                    cres.file_exists) {
                    st->rms_vfs.rms.p1_base_aid = cand;
                }
            }
        } else if (cov == 2u) {
            gs->eq_helmet_uid = uid;
            hm->eq_helmet = item;
            slot_lbl = "head";
        } else if (cov == 3u) {
            gs->eq_gauntlet_uid = uid;
            hm->eq_gauntlet = item;
            slot_lbl = "hands";
        } else if (cov == 4u) {
            gs->eq_boots_uid = uid;
            hm->eq_boots = item;
            slot_lbl = "feet";
        } else if (cov == 5u) {
            if (!hm->eq_ring || hm->eq_ring == item ||
                (uid && gs->eq_ring_uid == uid)) {
                gs->eq_ring_uid = uid;
                hm->eq_ring = item;
                slot_lbl = "left finger";
            } else {
                gs->eq_ring2_uid = uid;
                hm->eq_ring2 = item;
                slot_lbl = "right finger";
            }
        } else if (cov == 6u) {
            gs->eq_neck_uid = uid;
            hm->eq_neck = item;
            slot_lbl = "neck";
        } else {
            uint32_t arm_idx = (sub >= 1u && sub <= 8u) ? sub : 2u;
            if (gs->vfs_borrowed) {
                uint32_t tries[2] = { arm_idx, 2u };
                for (int ti = 0; ti < 2; ti++) {
                    uint32_t cand = (st->rms_vfs.rms.p1_base_aid & ~(0xFu << 20)) |
                                    ((tries[ti] & 0xFu) << 20);
                    arc_objaid_result cres;
                    if (arc_objaid_resolve(&st->rms_vfs.rms.objaid_tables, cand,
                                           game_vfs_exists_cb, gs->vfs_borrowed, &cres) == ARC_FMT_OK &&
                        cres.file_exists) {
                        st->rms_vfs.rms.p1_base_aid = cand;
                        break;
                    }
                }
            }
            gs->eq_armor_uid = uid;
            hm->eq_armor = item;
        }
        game_recalc_pc_equipment_stats(gs, hm, NULL);
        if (gf.has_armor_stats) {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Equipped %s on %s (AC %d, DR %d).",
                     item, slot_lbl, (int)gf.armor_ac_adj, (int)gf.armor_dr_adj);
        } else {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Equipped %s on %s.", item, slot_lbl);
        }
        hm->status_line = gs->status_buf;
        game_inv_cursor_sync_visible(&st->hud, hm);
        return;
    }
    case ARC_MAP_USE_CONSUMABLE: {
        /* Placeholder restore amounts (heal-amount .pro semantics are
         * UNVERIFIED) — but the INSTANCE is always spent (ARC-20). */
        int heal = 18, rest = 20;
        int spent = 0;
        uint32_t uid = gs->inv_uids[idx];
        char namebuf[64];   /* review P3: `item` aliases inv_bufs[idx], which */
        snprintf(namebuf, sizeof namebuf, "%s", item); /* the drop shifts */
        if (gs->invw) {
            int32_t h = arc_inv_find_uid(gs->invw, uid);
            if (h != 0) {
                /* review r2 P2: a stack spends ONE unit — the instance (and
                 * its view row) survives with quantity-1; only the LAST
                 * unit removes + destroys + drops the view entry. */
                int32_t q = arc_inv_quantity(gs->invw, h);
                if (q > 1 &&
                    arc_inv_set_quantity(gs->invw, h, q - 1) == ARC_INV_OK) {
                    spent = 1;
                } else if (arc_inv_remove(gs->invw, h) == ARC_INV_OK) {
                    arc_inv_destroy(gs->invw, h);
                    if (gs->eq_weapon_uid == uid) gs->eq_weapon_uid = 0;
                    game_inv_view_remove_uid(gs, hm, uid);
                    spent = 1;
                }
            }
        }
        if (!spent) return;   /* world unchanged: no free restore */
        arc_combat *ucb = game_cb(gs);
        if (used_pro_id == GAME_PRO_CRAFT_BASE - 5) {
            int32_t p1x = game_p1x(st);
            int32_t p1y = game_p1y(st);
            size_t mn = gs->rms_ref ? gs->rms_ref->mob_count : 0u;
            if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
            int distracted = 0;
            for (size_t mi = 0; mi < mn; mi++) {
                if (gs->cb_mob_actor[mi] == 0u || gs->mob_hp[mi] <= 0) continue;
                const arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[mi];
                if (game_tile_chebyshev(p1x, p1y, mm->tx, mm->ty) <= 10) {
                    if (ucb) (void)arc_combat_remove_actor(ucb, gs->cb_mob_actor[mi]);
                    gs->cb_mob_actor[mi] = 0u;
                    if (gs->mob_ai_id[mi]) {
                        (void)arc_campaign_ai_set_engaged(&gs->camp, gs->mob_ai_id[mi], 0u, 0);
                    }
                    distracted++;
                }
            }
            if (distracted > 0) game_combat_maybe_end(gs);
            game_spawn_vfx(st, p1x, p1y, 10u, 1u);
            if (distracted > 0) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Deployed Clockwork Decoy (%d foe(s) distracted).", distracted);
            } else {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Deployed Clockwork Decoy (no engaged foes nearby).");
            }
            hm->status_line = gs->status_buf;
            return;
        }
        if (used_pro_id == GAME_PRO_CRAFT_BASE - 6) {
            int32_t p1x = game_p1x(st);
            int32_t p1y = game_p1y(st);
            size_t mn = gs->rms_ref ? gs->rms_ref->mob_count : 0u;
            if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
            size_t best_mi = ARC_GAME_MAX_MOBS;
            int32_t best_d = 11;
            for (size_t mi = 0; mi < mn; mi++) {
                const arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[mi];
                if (mm->object_type != ARC_OBJ_TYPE_NPC || gs->mob_hp[mi] <= 0) continue;
                if (st->rms_vfs.rms.adapter.skip_mob_active &&
                    mm->tx == st->rms_vfs.rms.adapter.skip_mob_tx &&
                    mm->ty == st->rms_vfs.rms.adapter.skip_mob_ty) {
                    continue;
                }
                int32_t d = game_tile_chebyshev(p1x, p1y, mm->tx, mm->ty);
                if (d < best_d) { best_d = d; best_mi = mi; }
            }
            int32_t tx = (best_mi < ARC_GAME_MAX_MOBS) ? gs->rms_ref->mob_meta[best_mi].tx : p1x;
            int32_t ty = (best_mi < ARC_GAME_MAX_MOBS) ? gs->rms_ref->mob_meta[best_mi].ty : p1y;
            if (best_mi < ARC_GAME_MAX_MOBS) {
                game_spawn_projectile(st, p1x, p1y, tx, ty, GAME_PROJ_SPELL_FIRE);
            }
            game_spawn_vfx(st, tx, ty, 1u, 1u);
            int hits = 0, kills = 0;
            for (size_t mi = 0; mi < mn; mi++) {
                const arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[mi];
                if (mm->object_type != ARC_OBJ_TYPE_NPC || gs->mob_hp[mi] <= 0) continue;
                if (st->rms_vfs.rms.adapter.skip_mob_active &&
                    mm->tx == st->rms_vfs.rms.adapter.skip_mob_tx &&
                    mm->ty == st->rms_vfs.rms.adapter.skip_mob_ty) {
                    continue;
                }
                if (game_tile_chebyshev(tx, ty, mm->tx, mm->ty) > 3) continue;
                int32_t base_dmg = (mi == best_mi) ? 22 : 14;
                {
                    char ftxt[24];
                    snprintf(ftxt, sizeof ftxt, "-%d FIRE", (int)base_dmg);
                    game_spawn_float_text(st, mm->tx, mm->ty, ftxt, 0xFFFF9030u);
                }
                uint32_t mid = gs->cb_mob_actor[mi];
                char mname[64];
                copy_mob_name_str(gs, mm, mname, sizeof mname, "Hostile");
                if (ucb && mid != 0u) {
                    (void)arc_combat_apply_damage(ucb, GAME_CB_PC_ID, mid, ARC_DMG_FIRE,
                                                  base_dmg, 0, 0, 0, NULL);
                    const arc_combat_actor *ma = arc_combat_get_actor_const(ucb, mid);
                    gs->mob_hp[mi] = (int8_t)(ma && ma->hp > 0 ? ma->hp : 0);
                    hits++;
                    if (gs->mob_hp[mi] <= 0) {
                        int xp_gain = game_critter_xp_gain(gs, ma);
                        game_start_mob_death(st, mi, 0);
                        (void)arc_combat_remove_actor(ucb, mid);
                        gs->cb_mob_actor[mi] = 0u;
                        game_combat_maybe_end(gs);
                        game_combat_unbind_mob_slot(gs, mi, mid);
                        (void)game_apply_kill_xp_and_sync(gs, hm, ucb, xp_gain, mname, 0);
                        if (gs->mob_ai_id[mi]) {
                            (void)arc_campaign_ai_set_engaged(&gs->camp, gs->mob_ai_id[mi], 0u, 0);
                        }
                        kills++;
                    } else {
                        game_trigger_mob_oneshot(st, mi, ARC_ANIM_RECOIL, 0u);
                        if (gs->mob_ai_id[mi]) {
                            (void)arc_campaign_ai_set_engaged(&gs->camp, gs->mob_ai_id[mi], ARC_GAME_AI_ID_PC, 1);
                        }
                    }
                } else {
                    int32_t rem_hp = (int32_t)gs->mob_hp[mi] - base_dmg;
                    hits++;
                    if (rem_hp <= 0) {
                        gs->mob_hp[mi] = 0;
                        game_start_mob_death(st, mi, 0);
                        (void)game_apply_kill_xp_and_sync(gs, hm, ucb, 100, mname, 0);
                        if (gs->mob_ai_id[mi]) {
                            (void)arc_campaign_ai_set_engaged(&gs->camp, gs->mob_ai_id[mi], 0u, 0);
                        }
                        kills++;
                    } else {
                        gs->mob_hp[mi] = (int8_t)rem_hp;
                        game_trigger_mob_oneshot(st, mi, ARC_ANIM_RECOIL, 0u);
                        if (gs->mob_ai_id[mi]) {
                            (void)arc_campaign_ai_set_engaged(&gs->camp, gs->mob_ai_id[mi], ARC_GAME_AI_ID_PC, 1);
                        }
                    }
                }
            }
            if (hits > 0) game_combat_maybe_end(gs);
            if (hits > 0) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Molotov Cocktail: hit %d foe(s), %d defeated.", hits, kills);
            } else {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Threw Molotov Cocktail (no targets in blast).");
            }
            hm->status_line = gs->status_buf;
            return;
        }
        int cured = 0, buffed = 0;
        if (used_pro_id == GAME_PRO_CRAFT_BASE) {
            heal = 30;
            rest = 0;
            cured = (gs->pc_poison_ticks > 0u);
            game_pc_cure_poison(gs, hm);
        } else if (used_pro_id == GAME_PRO_CRAFT_BASE - 1) {
            heal = 0;
            rest = 40;
        } else if (used_pro_id == GAME_PRO_CRAFT_BASE - 7) {
            heal = 20;
            rest = 35;
            cured = (gs->pc_poison_ticks > 0u);
            game_pc_cure_poison(gs, hm);
            buffed = 1;
        } else if (gs->pc_poison_ticks > 0u) {
            cured = 1;
            game_pc_cure_poison(gs, hm);
        }
        int pre_hp = hm->hp;
        hm->hp += heal;
        if (hm->hp > hm->max_hp) hm->hp = hm->max_hp;
        if (hm->hp > pre_hp) {
            char htxt[24];
            snprintf(htxt, sizeof htxt, "+%d HP", hm->hp - pre_hp);
            game_spawn_float_text(st, game_p1x(st), game_p1y(st), htxt, 0xFF70FF88u);
        }
        hm->fatigue += rest;
        if (hm->fatigue > hm->max_fatigue) hm->fatigue = hm->max_fatigue;
        if (gs->pc_unconscious && hm->hp > 0 && hm->fatigue >= 4) {
            gs->pc_unconscious = 0u;
            hm->pc_unconscious = 0;
        }
        {
            if (buffed) game_combat_sync_pc(gs, hm);
            arc_combat_actor *upc = ucb ? arc_combat_get_actor(ucb, GAME_CB_PC_ID) : NULL;
            if (upc && !upc->dead) {
                upc->hp = hm->hp;
                upc->fatigue = hm->fatigue;
                if (upc->fatigue > 0) upc->unconscious = 0;
                if (buffed) {
                    (void)arc_combat_add_effect(ucb, GAME_CB_PC_ID,
                                                ARC_COMBAT_EFFECT_BUFF_TOHIT, 3,
                                                ARC_DMG_NORMAL, 0u, 30000u, NULL);
                }
            }
        }
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Used %s: +%d HP, +%d FT%s%s (%d/%d, %d/%d).",
                 namebuf, heal, rest,
                 cured ? ", poison cured" : "",
                 buffed ? ", +3 To-Hit" : "",
                 hm->hp, hm->max_hp, hm->fatigue, hm->max_fatigue);
        hm->status_line = gs->status_buf;
        return;
    }
    case ARC_MAP_USE_READABLE:
        hm->written_open = 1;
        hm->written_page = 0;
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Reading %s (LEFT/RIGHT or 1-4 to switch pages, ESC to close).",
                 item);
        hm->status_line = gs->status_buf;
        return;
    default:
        snprintf(gs->status_buf, sizeof gs->status_buf, "Readied %s.", item);
        hm->status_line = gs->status_buf;
        return;
    }
}

/* proto_fn bridge (ARC-10): the host identifies item instances by their own
 * .pro foundation id (ARC-01), the engine craft core by its proto callback. */
static int32_t game_mt_item_proto(const arc_inv_world *w, int32_t item_handle,
                                  void *user)
{
    (void)user;
    return arc_inv_pro_id(w, item_handle);
}

/* Mirror of the engine's deterministic component pick (arc_mt_craft_schematic
 * in magictech.c): the first pack instances matching each component
 * foundation, same-foundation stacks included. Used ONLY for the host-side
 * capacity projection and view reconciliation — the engine re-picks and
 * commits atomically itself. */
static void game_craft_pick_components(arc_game_session *gs,
                                        const game_schematic_def *def,
                                        int32_t *out_a, int32_t *out_b)
{
    *out_a = 0;
    *out_b = 0;
    if (!gs || !gs->invw || !gs->inv_pc_h) return;
    int same = (def->ingredient_a == def->ingredient_b);
    size_t count = arc_inv_collection_count(gs->invw, gs->inv_pc_h);
    for (size_t i = 0; i < count; i++) {
        int32_t h = arc_inv_collection_at(gs->invw, gs->inv_pc_h, i);
        int32_t p = arc_inv_pro_id(gs->invw, h);
        if (same) {
            if (p == def->ingredient_a) {
                if (*out_a == 0) *out_a = h;
                else if (*out_b == 0) *out_b = h;
            }
        } else if (p == def->ingredient_a && *out_a == 0) {
            *out_a = h;
        } else if (p == def->ingredient_b && *out_b == 0) {
            *out_b = h;
        }
    }
    if (same && *out_a != 0 && *out_b == 0 &&
        arc_inv_quantity(gs->invw, *out_a) >= 2) {
        *out_b = *out_a;
    }
}

static int game_mt_threshold_curve(void *user, int32_t aptitude, int is_tech_action)
{
    const arc_game_session *gs = (const arc_game_session *)user;
    const int32_t *thr = (gs && gs->rules_mt_thresholds_ok) ? gs->rules_mt_thresholds : NULL;
    return arc_mt_threshold_band(thr, thr ? ARC_MT_THRESHOLD_COUNT : 0u,
                                 aptitude, is_tech_action);
}

static void game_open_schematics_modal(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    hm->schematics_open = 1;
    int any_ok = 0;
    for (int i = 0; i < GAME_SCHEMATIC_COUNT; i++) {
        if (gs->rules_schematic_ok[i]) { any_ok = 1; break; }
    }
    hm->status_line = any_ok
        ? "Opened Technological Schematics."
        : "Schematics: compiled defaults (no 3-int rules overlay adopted).";
}

static void game_craft_schematic(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (!game_items_world_init(gs)) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Cannot craft: no item world.");
        hm->status_line = gs->status_buf;
        return;
    }
    int scur = hm->schematics_cursor;
    if (scur < 0 || scur >= GAME_SCHEMATIC_COUNT) scur = 0;
    game_schematic_def def_store = arc_main_game_schematics[scur];
    if (gs->rules_schematic_ok[scur]) {
        /* ARC-21 (audit #4): proto ids from the REAL rules\schematic.mes
         * tuple; names + discipline/rank gates stay app-side (the 3-int
         * tuple carries neither — magick-tech.md §3.3 MT-SCHEMTBL). */
        def_store.ingredient_a = gs->rules_schematics[scur].ingredient_a;
        def_store.ingredient_b = gs->rules_schematics[scur].ingredient_b;
        def_store.result_proto = gs->rules_schematics[scur].result_proto;
    }
    const game_schematic_def *def = &def_store;

    /* Host pack cap (ARC-01 + review P2): mirror the engine's pick to know
     * which instances the transaction consumes and whether they VANISH
     * (freeing their view slots) or only lose quantity. A craft that nets
     * pack space is allowed; one that would overflow the view is refused
     * up front. All consumption facts are captured BEFORE the commit
     * because consumed handles die with it. */
    int32_t pick_a = 0, pick_b = 0;
    game_craft_pick_components(gs, def, &pick_a, &pick_b);
    uint32_t uid_a = (pick_a != 0) ? arc_inv_uid(gs->invw, pick_a) : 0;
    uint32_t uid_b = (pick_b != 0 && pick_b != pick_a) ? arc_inv_uid(gs->invw, pick_b) : 0;
    int rm_a = 0, rm_b = 0;
    if (pick_a != 0 && pick_a == pick_b) {
        rm_a = (arc_inv_quantity(gs->invw, pick_a) == 2);
    } else {
        rm_a = (pick_a != 0 && arc_inv_quantity(gs->invw, pick_a) == 1);
        rm_b = (pick_b != 0 && arc_inv_quantity(gs->invw, pick_b) == 1);
    }
    int freed = rm_a + rm_b;
    if (pick_a != 0 && pick_b != 0 &&
        hm->inv_count + 1 - freed > GAME_INV_CAP) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Cannot craft %s: Backpack inventory is full.", def->name);
        hm->status_line = gs->status_buf;
        return;
    }

    /* ARC-10 (audit #4 part 2): no free recipes — the craft must pass the
     * learned gate, the tech-skill gate and the real all-or-nothing
     * ingredient transaction (arc_mt_craft_schematic_checked). */
    arc_mt_schematic schem;
    memset(&schem, 0, sizeof schem);
    schem.schematic_index = def->schematic_index;
    schem.ingredient_a = def->ingredient_a;
    schem.ingredient_b = def->ingredient_b;
    schem.result_proto = def->result_proto;
    schem.status = ARC_MT_OK;
    schem.decoded = 1;

    int disc = def->discipline & 7;
    if (pick_a != 0 && pick_b != 0) {
        int32_t mt_apt = -(int32_t)(hm->pc_aptitude != 0 ? hm->pc_aptitude : hm->aptitude);
        if (arc_mt_check_cross_penalty(mt_apt, 1, game_mt_threshold_curve, gs,
                                       &gs->skill_prng)) {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Cannot craft %s: magickal aptitude disrupted assembly.",
                     def->name);
            hm->status_line = gs->status_buf;
            return;
        }
    }
    int32_t res_h = 0;
    int rc = arc_mt_craft_schematic_checked(gs->invw, gs->inv_pc_h, &schem,
                                            &gs->camp.mt_state,
                                            def->required_rank,
                                            hm->pc_tech_ranks[disc],
                                            game_mt_item_proto, NULL, &res_h);
    if (rc != ARC_MT_OK) {
        switch (rc) {
        case ARC_MT_ENOTLEARNED:
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Cannot craft %s: schematic not learned.", def->name);
            break;
        case ARC_MT_ESKILL:
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Cannot craft %s: tech discipline %d rank %d < required %d.",
                     def->name, disc + 1, hm->pc_tech_ranks[disc],
                     def->required_rank);
            break;
        case ARC_MT_ENOENT:
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Cannot craft %s: missing components "
                     "(needs 1x %s and 1x %s).",
                     def->name, def->ing_a_name, def->ing_b_name);
            break;
        default:
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Cannot craft %s: no item instance could be created.", def->name);
            break;
        }
        hm->status_line = gs->status_buf;
        return;
    }

    /* View reconciliation (review P1): drop exactly the view entries of
     * the instances the engine just consumed before showing the result —
     * consumed components must not stay usable list entries. */
    if (rm_a) game_inv_view_remove_uid(gs, hm, uid_a);
    if (rm_b) game_inv_view_remove_uid(gs, hm, uid_b);

    /* Host-side foundation stamp (ARC-01): the engine result carries the
     * raw proto; mirror it onto the instance's own .pro id so id-based
     * ownership checks and the pack round-trip keep working. The craft
     * itself already committed — a stamp failure is reported, not rolled
     * back (the ingredients are gone either way). */
    if (arc_inv_set_pro_id(gs->invw, res_h, def->result_proto) == ARC_INV_OK) {
        game_inv_view_add(gs, hm, def->name, arc_inv_uid(gs->invw, res_h));
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Crafted %s from Schematic -> added to Inventory!", def->name);
    } else {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Crafted %s, but its item foundation could not be stamped.",
                 def->name);
    }
    hm->status_line = gs->status_buf;
}

static void game_take_loot_item(real_map_window_state *st, int take_all)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (hm->loot_count == 0) {
        hm->loot_open = 0;
        return;
    }
    if (take_all) {
        /* ARC-01 (audit #7): take-all must never CONSUME ground items that do
         * not fit — every transfer is atomic with the loot holder as source
         * and the pack cap as destination bound; leftovers stay in the
         * container. */
        uint8_t moved[GAME_LOOT_CAP] = {0};
        size_t taken = 0;
        for (size_t i = 0; i < hm->loot_count && i < GAME_LOOT_CAP; i++) {
            const char *it = hm->loot_items[i];
            if (!it) { moved[i] = 1; continue; }
            uint32_t uid = gs->loot_uids[i];
            int ok;
            if (uid != 0) {
                ok = (game_item_to_pc(gs, uid, gs->inv_loot_h) == ARC_INV_OK);
            } else {
                ok = (hm->inv_count < GAME_INV_CAP);
            }
            if (!ok) continue;              /* pack full: item stays behind    */
            if (uid != 0) game_sfx_fire(gs, ARC_SFX_ITEM, 0); /* ARC-15 */
            game_inv_view_add(gs, hm, it, uid);
            moved[i] = 1;
            taken++;
        }
        size_t k = 0;
        for (size_t i = 0; i < hm->loot_count && i < GAME_LOOT_CAP; i++) {
            if (moved[i]) continue;
            if (k != i) {
                memcpy(gs->loot_bufs[k], gs->loot_bufs[i], sizeof gs->loot_bufs[k]);
                hm->loot_items[k] = gs->loot_bufs[k];
                gs->loot_uids[k] = gs->loot_uids[i];
            }
            k++;
        }
        hm->loot_count = k;
        if (hm->loot_cursor >= (int)k) hm->loot_cursor = k ? (int)k - 1 : 0;
        if (k == 0) {
            hm->loot_open   = 0;
            hm->loot_cursor = 0;
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Took all %u item(s) from %s.", (unsigned)taken,
                     hm->loot_title ? hm->loot_title : "Container");
        } else {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Pack full: took %u item(s), %u remain in %s.",
                     (unsigned)taken, (unsigned)k,
                     hm->loot_title ? hm->loot_title : "Container");
        }
        hm->status_line = gs->status_buf;
        return;
    }
    int idx = hm->loot_cursor;
    if (idx < 0 || (size_t)idx >= hm->loot_count) idx = 0;
    const char *it = hm->loot_items[idx];
    if (!it) return;
    uint32_t uid = gs->loot_uids[idx];
    if (uid != 0) {
        int rc = game_item_to_pc(gs, uid, gs->inv_loot_h);
        if (rc == ARC_INV_OK) game_sfx_fire(gs, ARC_SFX_ITEM, 0); /* ARC-15 */
        if (rc == ARC_INV_EFULL) {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Pack is full - %s stays in %s.", it,
                     hm->loot_title ? hm->loot_title : "Container");
            hm->status_line = gs->status_buf;
            return;
        }
        if (rc != ARC_INV_OK) return;
    } else if (hm->inv_count >= GAME_INV_CAP) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Pack is full - %s stays in %s.", it,
                 hm->loot_title ? hm->loot_title : "Container");
        hm->status_line = gs->status_buf;
        return;
    }
    char item_tmp[64];
    snprintf(item_tmp, sizeof item_tmp, "%s", it);
    game_inv_view_add(gs, hm, item_tmp, uid);
    game_loot_view_remove_at(gs, hm, (size_t)idx);
    snprintf(gs->status_buf, sizeof gs->status_buf, "Took %s.", item_tmp);
    hm->status_line = gs->status_buf;
}

static int game_revive_p2(real_map_window_state *st, int pct)
{
    if (!st || !(st->coop || st->game.virgil_joined) || st->hud_model.p2_hp > 0) return 0;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    int rev_hp = (hm->p2_max_hp * pct) / 100;
    if (rev_hp < 10) rev_hp = 10;
    if (rev_hp > hm->p2_max_hp && hm->p2_max_hp > 0) rev_hp = hm->p2_max_hp;
    hm->p2_hp = rev_hp;
    arc_combat *cb = game_cb(gs);
    arc_combat_actor *p2 = cb ? arc_combat_get_actor(cb, GAME_CB_P2_ID) : NULL;
    if (p2) {
        p2->dead = 0;
        p2->hp = rev_hp;
    }
    arc_real_map_scene *rms = &st->rms_vfs.rms;
    if ((st->coop || gs->virgil_joined) && rms->scene.coop.p2 == ARC_COOP_SPECTATE) {
        arc_coop_world cw = arc_scene_coop_world(&rms->scene);
        arc_coop_join(&rms->scene.coop, 0, rms->scene.coop.p2x, rms->scene.coop.p2y, &cw);
    }
    gs->p2_oneshot_anim = 0u;
    gs->p2_oneshot_hold = 0u;
    gs->p2_anim_ms = 0u;
    rms->p2_anim = ARC_ANIM_IDLE;
    rms->p2_frame = 0u;
    char msg[24];
    snprintf(msg, sizeof msg, "+%d HP", rev_hp);
    game_spawn_vfx(st, rms->scene.coop.p2x, rms->scene.coop.p2y, 9u, 1u);
    game_spawn_float_text(st, rms->scene.coop.p2x, rms->scene.coop.p2y, msg, 0xFF70FF88u);
    return 1;
}

static int game_p2_cast_heal(real_map_window_state *st, int force_pc)
{
    if (!st || !st->game_mode || !(st->coop || st->game.virgil_joined) ||
        st->hud_model.p2_hp <= 0 || st->rms_vfs.rms.scene.coop.paused) return 0;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    arc_combat *cb = game_cb(gs);
    arc_combat_actor *p2_act = NULL;
    if (cb && arc_combat_get_mode(cb) == ARC_COMBAT_MODE_TB) {
        if (arc_combat_current_actor(cb) != GAME_CB_P2_ID) {
            hm->status_line = "Not Player 2's turn yet.";
            return 0;
        }
        p2_act = arc_combat_get_actor(cb, GAME_CB_P2_ID);
        if (!p2_act || p2_act->ap < 4) {
            hm->status_line = "Not enough AP for Virgil's Minor Healing (needs 4 AP).";
            return 0;
        }
    }
    if (gs->virgil_heal_cd_ms != 0u) {
        hm->status_line = "Virgil's Minor Healing is on cooldown.";
        return 0;
    }
    int p1x = game_p1x(st), p1y = game_p1y(st);
    int p2x = st->rms_vfs.rms.scene.coop.p2x, p2y = st->rms_vfs.rms.scene.coop.p2y;
    int poisoned = gs->pc_poison_ticks > 0u;
    int heal_pc = hm->hp > 0 && (hm->hp < hm->max_hp || poisoned) &&
                  game_tile_chebyshev(p1x, p1y, p2x, p2y) <= 6 &&
                  (force_pc || (int64_t)hm->hp * hm->p2_max_hp < (int64_t)hm->p2_hp * hm->max_hp || poisoned);
    if (!heal_pc && hm->p2_hp >= hm->p2_max_hp) {
        hm->status_line = "Nobody needs Virgil's Minor Healing.";
        return 0;
    }
    int heal = 12 + (hm->pc_level > 1 ? (hm->pc_level - 1) * 2 : 0);
    int *hp = heal_pc ? &hm->hp : &hm->p2_hp;
    int max_hp = heal_pc ? hm->max_hp : hm->p2_max_hp;
    int before_hp = *hp;
    if (p2_act) p2_act->ap -= 4;
    *hp += heal;
    if (*hp > max_hp) *hp = max_hp;
    arc_combat_actor *actor = cb ? arc_combat_get_actor(cb,
                                      heal_pc ? GAME_CB_PC_ID : GAME_CB_P2_ID) : NULL;
    if (actor && (!heal_pc || !actor->dead)) actor->hp = *hp;
    if (heal_pc && poisoned) game_pc_cure_poison(gs, hm);
    gs->virgil_heal_cd_ms = 8000u;
    game_trigger_player_oneshot(st, 2u, ARC_ANIM_CAST, 0u);
    int tx = heal_pc ? p1x : p2x, ty = heal_pc ? p1y : p2y;
    char msg[24];
    snprintf(msg, sizeof msg, "+%d HP", *hp - before_hp);
    game_spawn_vfx(st, tx, ty, 9u, 1u);
    game_spawn_float_text(st, tx, ty, msg, 0xFF70FF88u);
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "Virgil casts Minor Healing on %s (+%d HP%s, %d/%d).",
             heal_pc ? "Player 1" : "himself", *hp - before_hp,
             heal_pc && poisoned ? ", cured poison" : "", *hp, max_hp);
    hm->status_line = gs->status_buf;
    return 1;
}

static void game_execute_sleep(real_map_window_state *st, int opt)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (opt >= 0 && opt <= 2) {
        arc_combat *scb = game_cb(gs);
        int hostile_near = (scb && arc_combat_get_mode(scb) != ARC_COMBAT_MODE_NONE);
        if (!hostile_near && gs->rms_ref) {
            int p1x = game_p1x(st), p1y = game_p1y(st);
            size_t mn = gs->rms_ref->mob_count;
            if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
            for (size_t mi = 0; mi < mn; mi++) {
                if (gs->cb_mob_actor[mi] != 0u && gs->mob_hp[mi] > 0) {
                    const arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[mi];
                    if (game_tile_chebyshev(p1x, p1y, mm->tx, mm->ty) <= 12) {
                        hostile_near = 1;
                        break;
                    }
                }
            }
        }
        if (hostile_near) {
            hm->sleep_open = 0;
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Cannot rest while enemies are nearby!");
            hm->status_line = gs->status_buf;
            return;
        }
    }
    if (opt == 0) {
        hm->hour += 2;
        if (hm->hour >= 24) { hm->hour -= 24; hm->day++; }
        hm->hp += 15; if (hm->hp > hm->max_hp) hm->hp = hm->max_hp;
        hm->fatigue += 20; if (hm->fatigue > hm->max_fatigue) hm->fatigue = hm->max_fatigue;
        if (hm->p2_hp > 0) {
            hm->p2_hp += 15;
            if (hm->p2_hp > hm->p2_max_hp) hm->p2_hp = hm->p2_max_hp;
        }
        hm->sleep_open = 0;
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Rested for 2 hours (HP: %d/%d, Fatigue: %d/%d).",
                 hm->hp, hm->max_hp, hm->fatigue, hm->max_fatigue);
        hm->status_line = gs->status_buf;
    } else if (opt == 1) {
        hm->hour += 8;
        if (hm->hour >= 24) { hm->hour -= 24; hm->day++; }
        hm->hp = hm->max_hp;
        hm->fatigue = hm->max_fatigue;
        if (hm->p2_hp <= 0) (void)game_revive_p2(st, 100);
        else hm->p2_hp = hm->p2_max_hp;
        game_pc_cure_poison(gs, hm);
        hm->sleep_open = 0;
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Rested until fully healed (HP: %d/%d, Fatigue: %d/%d).",
                 hm->hp, hm->max_hp, hm->fatigue, hm->max_fatigue);
        hm->status_line = gs->status_buf;
    } else if (opt == 2) {
        hm->day++;
        hm->hour = 8;
        hm->minute = 0;
        hm->hp = hm->max_hp;
        hm->fatigue = hm->max_fatigue;
        if (hm->p2_hp <= 0) (void)game_revive_p2(st, 100);
        else hm->p2_hp = hm->p2_max_hp;
        game_pc_cure_poison(gs, hm);
        hm->sleep_open = 0;
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Rested until morning (Day %d, 08:00 AM).", hm->day);
        hm->status_line = gs->status_buf;
    } else {
        hm->sleep_open = 0;
    }
    if (opt >= 0 && opt <= 2) {
        arc_combat *scb = game_cb(gs);
        if (scb) {
            arc_combat_actor *spc = arc_combat_get_actor(scb, GAME_CB_PC_ID);
            if (spc && !spc->dead) {
                spc->hp = hm->hp;
                spc->fatigue = hm->fatigue;
                if (spc->fatigue > 0) spc->unconscious = 0;
            }
            arc_combat_actor *sp2 = arc_combat_get_actor(scb, GAME_CB_P2_ID);
            if (sp2) {
                if (hm->p2_hp > 0) sp2->dead = 0;
                sp2->hp = hm->p2_hp;
            }
        }
        if (hm->fatigue > 0) {
            gs->pc_unconscious = 0u;
            hm->pc_unconscious = 0;
        }
    }
}

/* ARC-11: game_travel_table + game_travel_update_plan_m live EARLIER in
 * this file (outside the SDL block) so no-SDL builds see them too. */

static void game_travel_update_plan(real_map_window_state *st)
{
    if (!st) return;
    int px = game_p1x(st);
    int py = game_p1y(st);
    st->hud_model.world_pos_tx = px;
    st->hud_model.world_pos_ty = py;
    st->hud_model.world_map_discovered_mask = st->game.world_map_discovered_mask;
    game_travel_update_plan_m(&st->hud_model, px, py);
}

/* ARC-11: opening the world map always refreshes the journey preview for the
 * current cursor and position — never a missing or stale ETA on (re)open. */
static void game_travel_journey_pump(real_map_window_state *st);
static void game_sync_maintained_hud(const arc_game_session *gs, arc_ui_hud_model *hm);

static void game_world_map_open(real_map_window_state *st)
{
    if (!st) return;
    if (s_travel_enc_victory_pending && s_travel_j_active) {
        s_travel_enc_victory_pending = 0;
        st->hud_model.world_map_open = 1;
        game_travel_journey_pump(st);
        return;
    }
    const arc_travel_table *tt = game_travel_table();
    if (st->hud_model.world_map_cursor < 0 ||
        st->hud_model.world_map_cursor >= tt->count) {
        st->hud_model.world_map_cursor = 0;
    }
    uint32_t dm = st->game.world_map_discovered_mask;
    if (dm != 0u && ((dm >> st->hud_model.world_map_cursor) & 1u) == 0u) {
        for (int i = 0; i < tt->count; i++) {
            if (((dm >> i) & 1u) != 0u) {
                st->hud_model.world_map_cursor = i;
                break;
            }
        }
    }
    st->hud_model.world_map_open = 1;
    st->hud_model.world_pos_tx = game_p1x(st);
    st->hud_model.world_pos_ty = game_p1y(st);
    st->hud_model.world_map_discovered_mask = st->game.world_map_discovered_mask;
    game_travel_update_plan(st);
    /* ARC-31: VISIBLE fail-closed data-source fallback — say it when the
     * compiled default routes are in force (no valid rules overlay was
     * adopted), instead of silently playing the 6 defaults. No paths, no
     * file names (LEGAL §4). */
    if (!s_travel_table_adopted) {
        snprintf(st->game.status_buf, sizeof st->game.status_buf,
                 "Route table: compiled defaults (no rules overlay adopted).");
        st->hud_model.status_line = st->game.status_buf;
    }
}

/* ARC-22 (audit #5): apply an ARRIVED journey (the ARC-11 tail, unchanged in
 * substance — relocation, clock/fatigue/rest application, mob persistence
 * and map reload). Only called with a journey that passed begin()'s full
 * validation; nothing here mutates the world before arrival. */
static void game_travel_arrive(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    const arc_travel_table *tt = game_travel_table();
    int dest_idx = s_travel_j.dest_index;
    if (dest_idx < 0 || dest_idx >= tt->count) return;
    const arc_travel_dest *dst = &tt->dests[dest_idx];

    arc_travel_result res;
    if (arc_travel_journey_finish(&s_travel_j, &res) != 0) return;
    arc_fow_reset(&gs->fow);

    int tx = dst->tx;
    int ty = dst->ty;

    arc_real_map_scene_set_center(&st->rms_vfs.rms, tx, ty);
    st->center_tx = tx;
    st->center_ty = ty;
    st->ctl.center_tx = tx;
    st->ctl.center_ty = ty;
    st->ctl.pan_px = 0;
    st->ctl.pan_py = 0;
    st->ctl.press_down = 0;
    st->ctl.dragging = 0;
    st->ctl.has_target = 0;
    st->ctl.has_path = 0;
    st->ctl.p2_has_target = 0;
    st->ctl.p2_has_path = 0;
    if (st->coop || st->ctl.p1_walk) {
        st->rms_vfs.rms.scene.coop.p1x = tx;
        st->rms_vfs.rms.scene.coop.p1y = ty;
    }
    if (st->coop || gs->virgil_joined) {
        st->rms_vfs.rms.scene.coop.p2x = tx - 1;
        st->rms_vfs.rms.scene.coop.p2y = ty - 1;
    }
    hm->world_pos_tx = tx;
    hm->world_pos_ty = ty;
    hm->world_map_discovered_mask = gs->world_map_discovered_mask;
    {
        arc_walk_win *ww = game_walk_win(st);
        if (ww) arc_walk_win_clear_doors(ww);
    }
    if (st->ctl.walk_migrate) {
        (void)st->ctl.walk_migrate(st->ctl.walk_migrate_ctx, tx, ty);
    }
    gs->last_p1_tx = tx;
    gs->last_p1_ty = ty;
    gs->last_p2_tx = tx - 1;
    gs->last_p2_ty = ty - 1;
    gs->last_p2_valid = 1u;

    if (st->vfs_borrowed) {
        /* ARC-11: persistent travel state keyed by STABLE MOB IDENTITY (the
         * original art id + origin tile) — never by window index: the reload
         * re-filters the mob list around the new destination, so index-keyed
         * state would land on unrelated mobs and returning would lose it.
         * The store (s_travel_mobs, above) survives any number of travels
         * and is serialized with the session; capacity exhaustion evicts the
         * OLDEST record explicitly (never a silent per-mob loss). Sector
         * containers stay looted via the full-coordinate sec_looted store. */
        size_t prev_count = st->rms_vfs.mob_count;
        if (prev_count > ARC_GAME_MAX_MOBS) prev_count = ARC_GAME_MAX_MOBS;
        for (size_t mi = 0; mi < prev_count; mi++) {
            if (gs->mob_dyn[mi]) {
                /* transient script spawn (recycled slot): its stale
                 * mob_orig_* identity belongs to a PREVIOUS occupant —
                 * persisting it would corrupt that mob's record */
                continue;
            }
            if (arc_travel_mob_store_upsert(&s_travel_mobs,
                    (int32_t)gs->mob_orig_aid[mi], gs->mob_orig_tx[mi],
                    gs->mob_orig_ty[mi], gs->mob_hp[mi],
                    gs->mob_looted[mi]) != 0) {
                arc_travel_mob_store_forget_oldest(&s_travel_mobs);
                (void)arc_travel_mob_store_upsert(&s_travel_mobs,
                    (int32_t)gs->mob_orig_aid[mi], gs->mob_orig_tx[mi],
                    gs->mob_orig_ty[mi], gs->mob_hp[mi], gs->mob_looted[mi]);
            }
        }
        st->rms_vfs.rms.adapter.skip_mob_active = (dst->id == 1) ? 1 : 0;
        (void)arc_real_map_vfs_scene_load_mobs(&st->rms_vfs, st->vfs_borrowed, "maps\\arcanum1-024-fixed");
        /* ARC-03/ARC-06: travel reloads the map — drop stale combat actors so
         * the persistent mobs re-register with their kept HP state. */
        game_combat_clear_mobs(gs);
        (void)arc_campaign_ai_reset(&gs->camp);
        memset(gs->mob_anim, 0, sizeof gs->mob_anim);
        memset(gs->vfx, 0, sizeof gs->vfx);
        for (size_t i = 0; i < ARC_GAME_MAX_MOBS; i++) {
            gs->mob_hp[i] = GAME_CB_MOB_HP_DEFAULT; /* ARC-03: named default, per-.pro below */
            gs->mob_looted[i] = 0;
            gs->mob_dyn[i] = 0; /* fresh map window: map mobs own their slots */
        }
        for (size_t mi = 0; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
            gs->mob_orig_aid[mi] = st->rms_vfs.mob_meta[mi].art_id;
            gs->mob_orig_tx[mi]  = st->rms_vfs.mob_meta[mi].tx;
            gs->mob_orig_ty[mi]  = st->rms_vfs.mob_meta[mi].ty;
            gs->mob_dyn[mi] = 0;
            gs->mob_ai_id[mi] = arc_campaign_mob_ai_id((uint32_t)mi); /* ARC-32 */
            const arc_travel_mob_rec *rec = arc_travel_mob_store_find(
                &s_travel_mobs, (int32_t)gs->mob_orig_aid[mi],
                gs->mob_orig_tx[mi], gs->mob_orig_ty[mi]);
            if (rec) {
                /* known mob: preserved state (dead stay dead, looted stays
                 * looted) — even when it re-enters the window in a different
                 * list position. */
                gs->mob_hp[mi] = rec->hp;
                gs->mob_looted[mi] = rec->looted;
            } else if (is_mob_initial_corpse(&st->rms_vfs.mob_meta[mi])) {
                gs->mob_hp[mi] = 0; /* ARC-03: first-load corpse semantics */
            } else {
                /* ARC-03 (audit #3): first visit — .pro-derived pool,
                 * matching the first-load derivation. */
                gs->mob_hp[mi] = (int8_t)game_combat_mob_max_hp(gs, st->rms_vfs.mob_meta[mi].proto_num);
            }
            if (gs->mob_hp[mi] <= 0) {
                /* preserved dead mobs keep corpse art + FLAT collision */
                set_mob_corpse_art(&st->rms_vfs, mi);
            }
        }
        if (dst->id == 1) {
            sync_crash_passenger_corpses(gs, &st->rms_vfs);
        }
    }

    /* ARC-11: the journey already ran (validated above, before any
     * mutation) — apply its results: HUD clock mirror, fatigue, encounters
     * and camp rests via the arc_wm pipeline with a deterministic
     * (clock, destination) seed. */
    hm->day     = res.arrival.day;
    hm->hour    = res.arrival.hour;
    hm->minute  = res.arrival.minute;
    hm->fatigue = res.fatigue_after;
    /* ARC-11: the canonical campaign clock (script time queries, queued
     * time events, saves) advances with the journey + encounter stops +
     * forced camp rests — the HUD fields above only mirror it. */
    (void)arc_campaign_advance_time_ms(
        &gs->camp,
        (uint64_t)(res.travel_minutes + res.encounter_minutes +
                   res.rest_minutes) * UINT64_C(60000));
    hm->location_name = dst->name;
    hm->world_map_open = 0;
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "Traveled to %s: %lld min on the road, %d encounter(s) (+%lld min), "
             "%d camp rest(s). Fatigue %d/%d.",
             dst->name, (long long)res.travel_minutes, res.encounter_count,
             (long long)res.encounter_minutes, res.rest_count, hm->fatigue,
             hm->max_fatigue);
    hm->status_line = gs->status_buf;
    game_travel_update_plan(st);
    gs->sec_scr_sx = INT32_MIN; gs->sec_scr_sy = INT32_MIN;
    gs->sec_scr_last_tx = INT32_MIN; gs->sec_scr_last_ty = INT32_MIN;
    game_sec_scripts_dispatch(gs);
}

/* ARC-22 (audit #5): pump the pausable journey to its next stop. A triggered
 * encounter SUSPENDS the journey (the ARC-11 auto-resume + flat time charge
 * is gone): the world map modal stays open, the HUD carries the pending
 * encounter id (world_enc_*) and the status line prompts the player —
 * travel only resumes when the encounter is resolved
 * (game_travel_encounter_resolve). */
static void game_travel_journey_pump(real_map_window_state *st)
{
    if (!st || !s_travel_j_active) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    /* A zero-distance journey begins ARRIVED — the loop is skipped and the
     * arrival applies immediately (never advance() on a non-RUNNING journey;
     * pre-commit hook r1). */
    while (s_travel_j.state == ARC_TRAVEL_J_RUNNING) {
        int rs = arc_travel_journey_advance(&s_travel_j);
        if (rs == ARC_TRAVEL_J_FAILED) {
            s_travel_j_active = 0;
            return;
        }
        if (rs == ARC_TRAVEL_J_ENCOUNTER) {
            hm->world_enc_pending = 1;
            hm->world_enc_id = s_travel_j.cur_enc_id;
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Ambush en route (encounter %d)! [1] fight  [2] flee",
                     s_travel_j.cur_enc_id);
            hm->status_line = gs->status_buf;
            return; /* journey paused — the player resolves it */
        }
    }
    s_travel_j_active = 0;
    hm->world_enc_pending = 0;
    game_travel_arrive(st);
}

/* ARC-31: drop any live ambush bookkeeping (fight over / journey reset). */
static void game_travel_encounter_clear(void)
{
    s_travel_enc_active = 0;
    s_travel_enc_victory_pending = 0;
    s_travel_enc_n = 0;
}

static void game_retire_mob_slot(real_map_window_state *st, size_t slot)
{
    if (!st || slot >= st->rms_vfs.mob_count || slot >= ARC_GAME_MAX_MOBS) return;
    st->rms_vfs.mob_meta[slot].object_flags |= ARC_OBJ_FLAG_DESTROYED;
    st->rms_vfs.mob_objs[slot].tx = -9999;
    st->rms_vfs.mob_objs[slot].ty = -9999;
    st->rms_vfs.mob_meta[slot].tx = -9999;
    st->rms_vfs.mob_meta[slot].ty = -9999;
    st->game.mob_hp[slot] = 0;
    st->game.mob_orig_aid[slot] = 0;
    if (st->game.mob_ai_id[slot]) {
        (void)arc_campaign_ai_unregister(&st->game.camp, st->game.mob_ai_id[slot]);
        st->game.mob_ai_id[slot] = 0;
    }
    if (st->game.cb_mob_actor[slot]) {
        (void)arc_combat_remove_actor(game_cb(&st->game), st->game.cb_mob_actor[slot]);
        st->game.cb_mob_actor[slot] = 0;
    }
}

/* ARC-31: fail-closed hostility gate for the ambush pool. A proto is
 * fieldable as an ATTACKING foe only when its resolved npc bit-143 base
 * reaction sits strictly below the AI hostile threshold (ai.h discipline:
 * reaction < thresh is hostile, default thresh 0) — the same reaction axis
 * arc_ai_is_hostile applies. Absent/unresolvable fields leave the value at
 * 0 = NOT hostile, so the ambush never weaponises peaceful critters
 * ("never guess an enemy", ai.c safe default). */
static int game_travel_enc_proto_hostile(const arc_game_session *gs,
                                         int32_t proto_num)
{
    arc_map_gameplay_fields gf;
    memset(&gf, 0, sizeof gf);
    if (!gs || !gs->protos_ref || proto_num <= 0) return 0;
    if (arc_map_resolve_pro_gameplay(gs->protos_ref, proto_num, &gf) !=
        ARC_FMT_OK) {
        return 0;
    }
    return gf.reaction_base < gs->camp.ai_state.cfg.hostile_reaction_thresh;
}

/* ARC-31: field the ambush as a REAL confrontation. Foes are fielded as live
 * dynamic scene mobs from the hostile protos of the loaded map window
 * (danger-band-scaled roster via arc_travel_encounter_roster; ARC-20 .pro
 * max-HP like a first load) and engaged through the SAME ARC-03 lifecycle a
 * PC interaction uses (actor registration, script binding, combat mode,
 * campaign combat-begin) — ARC-24's AI pass then fights them as engaged
 * live mobs. Fail-closed doctrine: if NO foe can be fielded (region without
 * fieldable data, scene at capacity), the player gets a VISIBLE fallback
 * (the party detours around the ambush; FLED costs, honestly counted) —
 * never a silent fake fight. */
static void game_travel_encounter_fight(real_map_window_state *st)
{
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;

    /* Hostile proto pool: live, silent (non-dialog) NPC critters the loaded
     * map window actually fields — the same .pro stats first-load HP uses. */
    int32_t pool[16];
    size_t pool_n = 0;
    size_t mn = st->rms_vfs.mob_count;
    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
    for (size_t mi = 0; mi < mn && pool_n < 16; mi++) {
        const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
        if ((m->object_flags & ARC_OBJ_FLAG_DESTROYED) != 0u) continue;
        if (m->object_type != ARC_OBJ_TYPE_NPC) continue;
        if (m->dialog_script_id > 0) continue;   /* talkable: no ambush face */
        if (m->proto_num <= 0) continue;
        if (gs->mob_hp[mi] <= 0) continue;       /* corpses cannot field     */
        if (!game_travel_enc_proto_hostile(gs, m->proto_num)) {
            continue;                            /* fail-closed: no peaceful */
        }                                        /* critters as ambush foes  */
        int32_t pr = m->proto_num;
        int dup = 0;
        for (size_t k = 0; k < pool_n; k++) {
            if (pool[k] == pr) { dup = 1; break; }
        }
        if (!dup) pool[pool_n++] = pr;
    }

    arc_travel_enc_spawn roster[GAME_TRAVEL_ENC_MAX];
    size_t n_foes = 0;
    if (arc_travel_encounter_roster(&s_travel_j, pool, pool_n, roster,
                                    GAME_TRAVEL_ENC_MAX, &n_foes) != 0) {
        /* documented VISIBLE fallback: no fieldable foes in this region */
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "No foes can be fielded here - you detour around the ambush.");
        hm->status_line = gs->status_buf;
        if (arc_travel_journey_resolve(&s_travel_j, ARC_TRAVEL_ENC_FLED) != 0) {
            s_travel_j_active = 0;
            return;
        }
        game_travel_journey_pump(st); /* detour taken: travel goes on */
        return;
    }

    int p1x = game_p1x(st);
    int p1y = game_p1y(st);

    /* Spawn every foe as a LIVE dynamic scene mob (art resolved like a
     * script spawn: inherit the art of a loaded mob with the same proto —
     * no invented art). */
    game_travel_encounter_clear();
    size_t spawned[GAME_TRAVEL_ENC_MAX];
    int n_spawned = 0;
    for (size_t i = 0; i < n_foes; i++) {
        uint32_t art = 0;
        for (size_t mi = 0; mi < mn; mi++) {
            const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
            if (m->proto_num == roster[i].proto_num && m->art_id != 0u) {
                art = m->art_id;
                break;
            }
        }
        if (art == 0u) continue;                 /* no drawable art          */
        int stx = p1x + roster[i].dx;
        int sty = p1y + roster[i].dy;
        uint64_t mw = st->rms_vfs.loader ? arc_map_loader_width(st->rms_vfs.loader) : 0u;
        uint64_t mh = st->rms_vfs.loader ? arc_map_loader_height(st->rms_vfs.loader) : 0u;
        if (mw > 0u) {
            if (stx < 0) stx = 0;
            if ((uint64_t)stx >= mw) stx = (int)(mw - 1u);
        }
        if (mh > 0u) {
            if (sty < 0) sty = 0;
            if ((uint64_t)sty >= mh) sty = (int)(mh - 1u);
        }
        int slot = arc_real_map_vfs_scene_spawn_mob(
            &st->rms_vfs, art, stx, sty,
            ARC_OBJ_TYPE_NPC, ARC_OBJ_FLAG_DYNAMIC, roster[i].proto_num);
        if (slot < 0 || (size_t)slot >= ARC_GAME_MAX_MOBS) continue;
        gs->mob_hp[slot] = (int8_t)game_combat_mob_max_hp(gs,
                                                          roster[i].proto_num);
        gs->mob_looted[slot] = 0;
        gs->mob_dyn[slot] = 1;         /* transient spawn: no map identity   */
        gs->mob_orig_aid[slot] = (int32_t)art; /* graphic ref (not an AI id) */
        gs->mob_ai_id[slot] = arc_campaign_mob_ai_id((uint32_t)slot); /* ARC-32 */
        gs->mob_orig_tx[slot] = stx;
        gs->mob_orig_ty[slot] = sty;
        spawned[n_spawned++] = (size_t)slot;
    }

    if (n_spawned == 0) {
        /* scene refused every spawn (capacity/OOM): visible fallback, same
         * doctrine as the empty-pool path — no silent fake fight. */
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "The ambush dissolves before contact - you detour on.");
        hm->status_line = gs->status_buf;
        if (arc_travel_journey_resolve(&s_travel_j, ARC_TRAVEL_ENC_FLED) != 0) {
            s_travel_j_active = 0;
            return;
        }
        game_travel_journey_pump(st); /* detour taken: travel goes on */
        return;
    }

    /* Engage through the SAME ARC-03 lifecycle a PC interaction uses. */
    arc_combat *cb = game_cb(gs);
    game_combat_sync_pc(gs, hm);
    game_combat_sync_p2(gs, hm);
    int was_in_combat = (arc_combat_get_mode(cb) != ARC_COMBAT_MODE_NONE);
    int tb = hm->combat_tb;
    for (int i = 0; i < n_spawned; i++) {
        size_t slot = spawned[i];
        arc_map_mob_meta *m = &st->rms_vfs.mob_meta[slot];
        char mname[64];
        copy_mob_name_str(gs, m, mname, sizeof mname, "Highwayman");
        if (game_combat_mob_actor(gs, slot, m, mname) == 0u) {
            /* arena full for this foe: retire it cleanly instead of leaving
             * an unkillable victory blocker behind. */
            game_retire_mob_slot(st, slot);
            spawned[i] = (size_t)-1;
        }
    }
    int n_engaged = 0;
    for (int i = 0; i < n_spawned; i++) {
        if (spawned[i] != (size_t)-1) {
            s_travel_enc_slots[s_travel_enc_n++] = spawned[i];
            n_engaged++;
        }
    }
    if (n_engaged == 0) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "The ambush cannot be fought here - you detour on.");
        hm->status_line = gs->status_buf;
        if (arc_travel_journey_resolve(&s_travel_j, ARC_TRAVEL_ENC_FLED) != 0) {
            s_travel_j_active = 0;
            return;
        }
        game_travel_journey_pump(st); /* detour taken: travel goes on */
        return;
    }
    game_combat_bind_mob_scripts(gs);
    (void)arc_combat_set_mode(cb, tb ? ARC_COMBAT_MODE_TB
                                     : ARC_COMBAT_MODE_RT);
    if (tb && arc_combat_current_actor(cb) == 0) {
        (void)arc_combat_tb_start(cb);
    }
    if (!was_in_combat) {
        arc_campaign_on_combat_begin(&gs->camp, tb);
    }
    /* a bound FIRST_HEARTBEAT may already have destroyed every foe (idem
     * the interaction path) — then the fight (and with it the ambush) ends
     * here and the poll below resolves it by its real outcome. */
    game_combat_maybe_end(gs);

    s_travel_enc_active = 1;
    hm->world_map_open = 0; /* the fight happens on the ground, not the map */
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "AMBUSH! %d foe(s) attack - fight or break off!", n_engaged);
    hm->status_line = gs->status_buf;
}

/* ARC-31: watch the live ambush — the COMBAT outcome resolves the journey
 * (checked once per walk-step tick, the same cadence as the ARC-24 AI pass
 * whose RT pump exchanges the blows):
 *  - every fielded foe down          -> victory: FOUGHT stop costs, resume;
 *  - fight ended with foes standing,
 *    or the party leader fell        -> break-off/overrun: FLED detour.
 * Resuming may suspend at the NEXT ambush (the world map modal reopens with
 * the ARC-22 banner) or apply the arrival through the unchanged tail. */
static void game_travel_encounter_poll(real_map_window_state *st)
{
    if (!st || !s_travel_enc_active || !s_travel_j_active) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    int p1x = game_p1x(st);
    int p1y = game_p1y(st);
    int alive = 0;
    int any_in_range = 0;
    for (int i = 0; i < s_travel_enc_n; i++) {
        size_t slot = s_travel_enc_slots[i];
        if (gs->mob_dyn[slot] && gs->mob_hp[slot] > 0 &&
            (st->rms_vfs.mob_meta[slot].object_flags & ARC_OBJ_FLAG_DESTROYED) == 0u) {
            alive++;
            int dx = st->rms_vfs.mob_meta[slot].tx - p1x;
            int dy = st->rms_vfs.mob_meta[slot].ty - p1y;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            int dist = (dx > dy) ? dx : dy;
            if (dist <= 18) any_in_range = 1;
        }
    }
    int overrun = (hm->hp <= 0);
    int dist_fled = (alive > 0 && !any_in_range);
    if (alive > 0 && !overrun && !dist_fled &&
        arc_combat_get_mode(game_cb(gs)) != ARC_COMBAT_MODE_NONE) {
        return; /* still fighting */
    }
    int fled = (alive > 0 || overrun || dist_fled);
    if (fled) {
        /* The survivors scatter back into the wilds: retire the transient
         * ambush spawns and reset the arena so no foe of the broken-off
         * ambush stays registered, rendered or decided. */
        for (int i = 0; i < s_travel_enc_n; i++) {
            size_t slot = s_travel_enc_slots[i];
            if (!gs->mob_dyn[slot]) continue;      /* recycled/retired slot */
            game_retire_mob_slot(st, slot);
        }
        game_combat_clear_mobs(gs);
    }
    game_travel_encounter_clear();
    if (arc_travel_journey_resolve(
            &s_travel_j, fled ? ARC_TRAVEL_ENC_FLED : ARC_TRAVEL_ENC_FOUGHT)
        != 0) {
        s_travel_j_active = 0;
        snprintf(gs->status_buf, sizeof gs->status_buf, fled
            ? "You break off and detour around the survivors."
            : "Ambush defeated! You resume the journey.");
        hm->status_line = gs->status_buf;
        return;
    }
    if (!fled) {
        /* ARC-39: keep corpses lootable until the player opens the World Map
         * ([M] / map button) to resume the journey. */
        s_travel_enc_victory_pending = 1;
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Ambush defeated! Loot the fallen, then press [M] to resume.");
        hm->status_line = gs->status_buf;
        return;
    }
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "You break off and detour around the survivors.");
    hm->status_line = gs->status_buf;
    hm->world_map_open = 1; /* next ambush banner / arrival owns the modal */
    game_travel_journey_pump(st);
}

/* ARC-22/ARC-31: the playable encounter transition's resolution. FLEE stays
 * the pre-combat break-off (longer off-road detour through the journey
 * machine). FIGHT builds the real confrontation above; its combat outcome
 * — not a keypress — resolves the journey. */
static void game_travel_encounter_resolve(real_map_window_state *st, int fled)
{
    if (!st || !s_travel_j_active || !st->hud_model.world_enc_pending) return;
    st->hud_model.world_enc_pending = 0;
    st->hud_model.world_enc_id = 0;
    if (!fled) {
        game_travel_encounter_fight(st);
        return;
    }
    if (arc_travel_journey_resolve(&s_travel_j, ARC_TRAVEL_ENC_FLED) != 0) {
        s_travel_j_active = 0;
        return;
    }
    game_travel_journey_pump(st);
}

static void game_travel_world_map(real_map_window_state *st, int dest_idx)
{
    if (!st) return;
    const arc_travel_table *tt = game_travel_table();
    if (dest_idx < 0 || dest_idx >= tt->count) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    uint32_t dm = gs->world_map_discovered_mask;
    if (dm != 0u && ((dm >> dest_idx) & 1u) == 0u) {
        hm->status_line = "That location has not been discovered yet.";
        return;
    }
    const arc_travel_dest *dst = &tt->dests[dest_idx];

    /* ARC-31/ARC-39: resume post-victory journey if pending, or refuse new
     * route while an ambush or pending encounter owns the session. */
    if (s_travel_enc_victory_pending && s_travel_j_active) {
        s_travel_enc_victory_pending = 0;
        hm->world_map_open = 1;
        game_travel_journey_pump(st);
        return;
    }
    if (s_travel_enc_active || hm->world_enc_pending) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Finish the ambush before travelling!");
        hm->status_line = gs->status_buf;
        return;
    }

    /* ARC-11 (gate r2, kept): the journey is fully validated BEFORE any
     * world mutation — a rejected route (beyond the supported distance
     * bound, invalid departure state) leaves party, map and clock exactly
     * where they were. ARC-22: instead of exec'ing the whole journey with
     * auto-resumed encounters, the PAUSABLE journey machine runs stepwise —
     * every triggered encounter suspends travel for a playable resolution
     * (game_travel_journey_pump) and only the chosen outcome's cost is
     * charged. */
    arc_travel_clock clk = { hm->day, hm->hour, hm->minute };
    uint32_t seed = arc_travel_seed_for(&clk, dest_idx);
    if (arc_travel_journey_begin(&s_travel_j, tt, st->center_tx,
                                 st->center_ty, dest_idx, &clk, hm->fatigue,
                                 hm->max_fatigue, seed) != 0) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Route to %s is beyond the supported journey bound.",
                 dst->name);
        hm->status_line = gs->status_buf;
        game_travel_update_plan(st); /* re-validates -> ready = 0 */
        return;                      /* no relocation, no time, no reload */
    }
    s_travel_j_active = 1;
    hm->world_enc_pending = 0;
    game_travel_journey_pump(st);
}

static void game_combat_break_off(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_combat *cb = game_cb(gs);
    game_combat_scripts_end(gs);
    for (size_t mi = 0; mi < ARC_GAME_MAX_MOBS; mi++) {
        if (gs->cb_mob_actor[mi]) {
            (void)arc_combat_remove_actor(cb, gs->cb_mob_actor[mi]);
            gs->cb_mob_actor[mi] = 0;
        }
    }
    (void)arc_combat_remove_actor(cb, GAME_CB_PC_ID);
    (void)arc_combat_remove_actor(cb, GAME_CB_P2_ID);
    gs->p1_combat_stance = 0u;
    gs->p2_combat_stance = 0u;
    if (s_travel_enc_active && s_travel_j_active) {
        game_travel_encounter_poll(st);
    } else {
        st->hud_model.status_line = "Broke off combat.";
    }
}

static int game_tile_line_blocked(const arc_walk_win *w, int x0, int y0, int x1, int y1)
{
    if (!w || !w->grid.words) return 0;
    int dx = x1 - x0; if (dx < 0) dx = -dx;
    int sx = (x0 < x1) ? 1 : -1;
    int dy = y1 - y0; if (dy < 0) dy = -dy;
    dy = -dy;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    int cx = x0, cy = y0;
    for (int steps = 0; steps < 64; steps++) {
        if (cx == x1 && cy == y1) break;
        if ((cx != x0 || cy != y0) && (cx != x1 || cy != y1)) {
            if (arc_walk_grid_blocked(&w->grid, cx - w->ox, cy - w->oy)) {
                return 1;
            }
        }
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; cx += sx; }
        if (e2 <= dx) { err += dx; cy += sy; }
    }
    return 0;
}

static int game_actor_in_attack_range(const arc_walk_win *ww,
                                      int ax, int ay, int tx, int ty,
                                      int32_t range)
{
    int32_t r = (range > 0) ? range : 1;
    if (game_tile_chebyshev(ax, ay, tx, ty) > r) return 0;
    return !game_tile_line_blocked(ww, ax, ay, tx, ty);
}

static void game_combat_sync_positions(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_combat *cb = game_cb(gs);
    if (!cb) return;
    arc_combat_actor *pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
    if (pc) {
        pc->x = game_p1x(st);
        pc->y = game_p1y(st);
        pc->attack_range = game_p1_attack_range(gs);
    }
    arc_combat_actor *p2 = arc_combat_get_actor(cb, GAME_CB_P2_ID);
    if (p2) {
        p2->x = st->rms_vfs.rms.scene.coop.p2x;
        p2->y = st->rms_vfs.rms.scene.coop.p2y;
        p2->attack_range = game_p2_attack_range(gs);
    }
    size_t mn = st->rms_vfs.mob_count;
    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
    for (size_t mi = 0; mi < mn; mi++) {
        uint32_t id = gs->cb_mob_actor[mi];
        if (!id) continue;
        arc_combat_actor *ma = arc_combat_get_actor(cb, id);
        if (ma) {
            const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
            ma->x = m->tx;
            ma->y = m->ty;
            ma->attack_range = game_mob_attack_range(gs, m);
        }
    }
}

static int32_t game_resolve_merchant_inven_source(const real_map_window_state *st,
                                                  const arc_map_mob_meta *m)
{
    if (!st || !m) return 0;
    int32_t best_inv = 0;
    int best_dist = 15;
    for (size_t i = 0; i < st->rms_vfs.mob_count && i < ARC_GAME_MAX_MOBS; i++) {
        const arc_map_mob_meta *c = &st->rms_vfs.mob_meta[i];
        if (c->object_type != ARC_OBJ_TYPE_CONTAINER) continue;
        if (c->inven_source <= 0 || c->inven_source == 49 || c->inven_source == 50) continue;
        int dx = c->tx - m->tx; if (dx < 0) dx = -dx;
        int dy = c->ty - m->ty; if (dy < 0) dy = -dy;
        int d = (dx > dy) ? dx : dy;
        if (d > 14 || d >= best_dist) continue;
        const arc_invensource_def *def =
            arc_invensource_find(&st->game.invensources, c->inven_source);
        if (def && def->gold_min >= 100) {
            best_dist = d;
            best_inv = c->inven_source;
        }
    }
    return best_inv;
}

static int game_critter_xp_gain(const arc_game_session *gs, const arc_combat_actor *a)
{
    int32_t fb = (int32_t)arc_combat_kill_xp(a);
    if (a && a->xp_bounty <= 0 && gs && gs->xp_critter_mes) {
        int32_t clv = (a->max_hp >= 15) ? (a->max_hp / 12) : 0;
        int32_t v = mes_lookup_int(gs->xp_critter_mes, clv, -1);
        if (v > 0) return (int)v;
    }
    return (int)fb;
}

static int game_apply_kill_xp_and_sync(arc_game_session *gs, arc_ui_hud_model *hm,
                                       arc_combat *cb, int xp_gain,
                                       const char *mname, int by_virgil)
{
    arc_combat_actor *pc_live = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
    arc_combat_actor *p2_live = cb ? arc_combat_get_actor(cb, GAME_CB_P2_ID) : NULL;
    if (pc_live) {
        hm->hp = pc_live->hp > 0 ? pc_live->hp : 0;
        hm->fatigue = pc_live->fatigue > 0 ? pc_live->fatigue : 0;
        hm->ap = pc_live->ap;
        hm->max_ap = pc_live->max_ap;
    }
    if (p2_live) {
        hm->p2_hp = p2_live->hp > 0 ? p2_live->hp : 0;
    }
    int32_t cp_before = hm->pc_char_points;
    int levels = arc_prog_gain_xp(game_prog_rules_for(gs), xp_gain,
                                  &hm->pc_xp, &hm->pc_level,
                                  &hm->pc_char_points, 1);
    int32_t cp_gained = hm->pc_char_points - cp_before;
    game_record_kill(gs, hm, mname);
    game_sync_progression_hud(gs, hm);
    if (levels > 0) {
        game_sfx_fire(gs, ARC_SFX_LEVELUP, hm->pc_level);
        if (gs->st_ref) {
            game_spawn_float_text(gs->st_ref, game_p1x(gs->st_ref),
                                  game_p1y(gs->st_ref), "LEVEL UP!", 0xFFFFD866u);
        }
        if (pc_live && !pc_live->dead) {
            pc_live->max_hp = hm->max_hp;
            pc_live->hp = hm->hp;
            pc_live->max_fatigue = hm->max_fatigue;
            pc_live->fatigue = hm->fatigue;
        }
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%sdefeated %s (+%d XP)! LEVEL UP -> Level %d (+%d CP%s)!",
                 by_virgil ? "Virgil " : "",
                 mname, xp_gain, hm->pc_level, cp_gained,
                 by_virgil ? "" : ", press C");
    } else {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%sdefeated %s (+%d XP). Interact again to loot.",
                 by_virgil ? "Virgil " : "", mname, xp_gain);
        if (gs->st_ref && xp_gain > 0) {
            char xtxt[24];
            snprintf(xtxt, sizeof xtxt, "+%d XP", xp_gain);
            game_spawn_float_text(gs->st_ref, game_p1x(gs->st_ref),
                                  game_p1y(gs->st_ref), xtxt, 0xFFFFD866u);
        }
    }
    return levels;
}

static int game_is_merchant_stock_container(const arc_game_session *gs,
                                            const arc_map_mob_meta *m)
{
    if (!gs || !m || m->object_type != ARC_OBJ_TYPE_CONTAINER) return 0;
    if (m->inven_source <= 0 || m->inven_source == 49 || m->inven_source == 50) return 0;
    const arc_invensource_def *def =
        arc_invensource_find(&gs->invensources, m->inven_source);
    return (def && def->gold_min >= 100) ? 1 : 0;
}

static int game_mob_is_locked(const arc_game_session *gs, size_t mi,
                              const arc_map_mob_meta *m)
{
    if (!gs || !m || mi >= ARC_GAME_MAX_MOBS || gs->mob_unlocked[mi]) return 0;
    return (m->lock_difficulty > 0 || (m->lock_flags & 1u) != 0u) ? 1 : 0;
}

static int game_mob_is_trapped(const arc_game_session *gs, size_t mi,
                               const arc_map_mob_meta *m)
{
    if (!gs || !m || mi >= ARC_GAME_MAX_MOBS || gs->mob_trap_disarmed[mi]) return 0;
    if (m->object_type == ARC_OBJ_TYPE_TRAP) return 1;
    if (m->object_type == ARC_OBJ_TYPE_CONTAINER && (m->lock_flags & 0x20u) != 0u) return 1;
    return 0;
}

static int game_pc_has_key_or_lockpicks(const arc_game_session *gs,
                                        const arc_ui_hud_model *hm,
                                        int32_t want_key_id,
                                        int check_lockpicks)
{
    if (!gs || !hm) return 0;
    size_t icnt = hm->inv_count < GAME_INV_CAP ? hm->inv_count : GAME_INV_CAP;
    for (size_t i = 0; i < icnt; i++) {
        if (check_lockpicks) {
            if (hm->inv_items[i] &&
                (strstr(hm->inv_items[i], "Lock") || strstr(hm->inv_items[i], "Pick"))) {
                return 1;
            }
        } else if (want_key_id > 0 && gs->inv_uids[i] != 0 && gs->invw && gs->protos_ref) {
            int32_t h = arc_inv_find_uid(gs->invw, gs->inv_uids[i]);
            arc_map_gameplay_fields gf;
            if (h != 0 &&
                arc_map_resolve_pro_gameplay(gs->protos_ref, arc_inv_pro_id(gs->invw, h), &gf) == ARC_FMT_OK &&
                gf.object_type == ARC_OBJ_TYPE_KEY && gf.key_id == want_key_id) {
                return 1;
            }
        }
    }
    return 0;
}

static int game_try_toggle_adjacent_portal(real_map_window_state *st,
                                           int target_tx, int target_ty,
                                           int actor_x, int actor_y, uint8_t *actor_rot)
{
    if (!st) return 0;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    int ptx = 0, pty = 0, pfound = 0, pbest_d = 3;
    size_t best_pi = ARC_GAME_MAX_MOBS;
    for (size_t pi = 0; pi < st->rms_vfs.mob_count && pi < ARC_GAME_MAX_MOBS; pi++) {
        const arc_map_mob_meta *pm = &st->rms_vfs.mob_meta[pi];
        if (pm->object_type != ARC_OBJ_TYPE_PORTAL) continue;
        int dx = pm->tx - target_tx; if (dx < 0) dx = -dx;
        int dy = pm->ty - target_ty; if (dy < 0) dy = -dy;
        int d = (dx > dy) ? dx : dy;
        if (d <= 2 && d < pbest_d) {
            pbest_d = d;
            ptx = pm->tx;
            pty = pm->ty;
            pfound = 1;
            best_pi = pi;
        }
    }
    if (!pfound && st->rms_vfs.rms.prov.view) {
        arc_coop_cam cam = arc_scene_camera(&st->rms_vfs.rms.scene);
        (void)st->rms_vfs.rms.prov.view(st->rms_vfs.rms.prov.ctx, cam.x, cam.y, cam.w, cam.h);
        for (size_t si = 0; si < st->rms_vfs.rms.adapter.obj_count; si++) {
            const arc_scene_obj *so = &st->rms_vfs.rms.adapter.objs[si];
            if (so->object_type != ARC_OBJ_TYPE_PORTAL) continue;
            int dx = so->tx - target_tx; if (dx < 0) dx = -dx;
            int dy = so->ty - target_ty; if (dy < 0) dy = -dy;
            int d = (dx > dy) ? dx : dy;
            if (d <= 2 && d < pbest_d) {
                pbest_d = d;
                ptx = so->tx;
                pty = so->ty;
                pfound = 1;
            }
        }
    }
    arc_walk_win *ww = game_walk_win(st);
    int otx = 0, oty = 0;
    if (arc_walk_win_find_open_door_near(ww, target_tx, target_ty, pbest_d - 1,
                                         &otx, &oty)) {
        ptx = otx;
        pty = oty;
        pfound = 1;
        best_pi = ARC_GAME_MAX_MOBS;
    }
    if (!pfound) return 0;
    if (best_pi < ARC_GAME_MAX_MOBS &&
        game_mob_is_locked(gs, best_pi, &st->rms_vfs.mob_meta[best_pi])) {
        const arc_map_mob_meta *pm = &st->rms_vfs.mob_meta[best_pi];
        if (pm->key_id > 0 && game_pc_has_key_or_lockpicks(gs, hm, pm->key_id, 0)) {
            gs->mob_unlocked[best_pi] = 1u;
        } else {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Door is locked (difficulty %d) - use Pick Locks or Unlocking Cantrip.",
                     (int)pm->lock_difficulty);
            hm->status_line = gs->status_buf;
            return 1;
        }
    }
    if (actor_rot) *actor_rot = (uint8_t)dir_from_step(ptx - actor_x, pty - actor_y, *actor_rot);
    int opened = ww ? arc_walk_win_toggle_door(ww, ptx, pty) : -1;
    if (opened < 0) {
        hm->status_line = "Cannot use doorway right now.";
        return 1;
    }
    hm->status_line = (opened == 0) ? "Closed doorway." : "Opened doorway.";
    game_sfx_fire(gs, ARC_SFX_DOOR, 0);
    return 1;
}

static int game_tile_has_blocking_mob(const real_map_window_state *st, int tx, int ty)
{
    for (size_t mi = 0; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
        const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
        if (st->rms_vfs.rms.adapter.skip_mob_active &&
            m->tx == st->rms_vfs.rms.adapter.skip_mob_tx &&
            m->ty == st->rms_vfs.rms.adapter.skip_mob_ty) {
            continue;
        }
        if (m->tx != tx || m->ty != ty) continue;
        if ((m->object_type == ARC_OBJ_TYPE_NPC && st->game.mob_hp[mi] > 0) ||
            m->object_type == ARC_OBJ_TYPE_CONTAINER ||
            m->object_type == ARC_OBJ_TYPE_PORTAL ||
            m->object_type == ARC_OBJ_TYPE_SCENERY) {
            return 1;
        }
    }
    return 0;
}

static void game_find_drop_tile(real_map_window_state *st, int px, int py,
                                int *out_tx, int *out_ty)
{
    *out_tx = px;
    *out_ty = py;
    if (!game_tile_has_blocking_mob(st, px, py)) return;
    static const int dirs[8][2] = {
        {0, -1}, {1, 0}, {0, 1}, {-1, 0},
        {1, -1}, {1, 1}, {-1, 1}, {-1, -1}
    };
    const arc_walk_win *ww = game_walk_win(st);
    for (int k = 0; k < 8; k++) {
        int nx = px + dirs[k][0];
        int ny = py + dirs[k][1];
        if (nx < 0 || ny < 0) continue;
        if (st->rms_vfs.rms.scene.prov.walkable &&
            !st->rms_vfs.rms.scene.prov.walkable(st->rms_vfs.rms.scene.prov.ctx, nx, ny)) {
            continue;
        }
        if (game_tile_line_blocked(ww, px, py, nx, ny)) continue;
        if (!game_tile_has_blocking_mob(st, nx, ny)) {
            *out_tx = nx;
            *out_ty = ny;
            return;
        }
    }
}

static int game_has_closer_ground_drop(real_map_window_state *st,
                                       int target_tx, int target_ty, int max_dist,
                                       int actor_x, int actor_y,
                                       int best_md, int64_t best_md2,
                                       int best_mob_score, int best_mob_alive_npc)
{
    const arc_game_session *gs = &st->game;
    if (st->hud_model.inv_count >= GAME_INV_CAP) return 0;
    const arc_walk_win *ww = game_walk_win(st);
    int64_t max_reach = (max_dist > 3) ? (int64_t)max_dist : 3;
    for (size_t i = 0; i < ARC_GAME_MAX_GROUND_DROPS; i++) {
        if (!gs->ground_drops[i].active || gs->ground_drops[i].map_id != gs->active_map_id) continue;
        int tx = gs->ground_drops[i].tx;
        int ty = gs->ground_drops[i].ty;
        int64_t dx = (int64_t)tx - (int64_t)target_tx; if (dx < 0) dx = -dx;
        int64_t dy = (int64_t)ty - (int64_t)target_ty; if (dy < 0) dy = -dy;
        int64_t d = (dx > dy) ? dx : dy;
        if (d > max_dist) continue;
        int64_t adx = (int64_t)tx - actor_x; if (adx < 0) adx = -adx;
        int64_t ady = (int64_t)ty - actor_y; if (ady < 0) ady = -ady;
        int64_t ad = (adx > ady) ? adx : ady;
        if (ad > max_reach) continue;
        if (game_tile_line_blocked(ww, actor_x, actor_y, tx, ty)) continue;
        int64_t d2 = dx * dx + dy * dy;
        if (d < (int64_t)best_md || (d == (int64_t)best_md && d2 < best_md2)) {
            return 1;
        }
        if (d == (int64_t)best_md && d2 == best_md2 &&
            (best_mob_score >= 20 || !best_mob_alive_npc)) {
            return 1;
        }
    }
    return 0;
}

static uint8_t game_actor_effective_weapon(uint32_t base_aid, uint8_t anim, int combat_stance)
{
    uint8_t eq = (uint8_t)(base_aid & 0xFu);
    if (anim == ARC_ANIM_WALK || anim == ARC_ANIM_SNEAK_WALK ||
        anim == ARC_ANIM_SNEAK_IDLE || anim == ARC_ANIM_RUN ||
        anim == ARC_ANIM_DEATH || anim == ARC_ANIM_GETUP ||
        anim == ARC_ANIM_KNEEL || anim == ARC_ANIM_USE ||
        anim == ARC_ANIM_FIDGET ||
        (anim >= ARC_ANIM_CRIT_DECAP && anim <= ARC_ANIM_CRIT_LEG)) {
        return 0u;
    }
    if (anim == ARC_ANIM_ATTACK || anim == ARC_ANIM_ATTACK2 ||
        anim == ARC_ANIM_RECOIL || anim == ARC_ANIM_STUNNED) {
        return (eq >= 2u) ? eq : 1u;
    }
    if (anim == ARC_ANIM_CAST) {
        return (eq >= 2u) ? eq : 0u;
    }
    if (combat_stance) {
        return (eq >= 2u) ? eq : 1u;
    }
    return (eq >= 2u) ? eq : 0u;
}

static void game_sync_player_weapon_art(real_map_window_state *st, uint32_t player)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_real_map_scene *rms = &st->rms_vfs.rms;
    int in_cb = (arc_combat_get_mode(game_cb(gs)) != ARC_COMBAT_MODE_NONE);
    if (player == 1u) {
        uint32_t base = rms->p1_base_aid ? rms->p1_base_aid : 0x28102000u;
        uint32_t at = base >> 28;
        if (at == ARC_OBJAID_TYPE_CRITTER || at == ARC_OBJAID_TYPE_UNIQUE_NPC) {
            rms->p1_use_weapon = 1u;
            rms->p1_weapon = game_actor_effective_weapon(base, rms->p1_anim,
                                                         gs->p1_combat_stance || in_cb);
        } else {
            rms->p1_use_weapon = 0u;
            rms->p1_weapon = 0u;
        }
    } else if (player == 2u) {
        uint32_t base = rms->p2_base_aid ? rms->p2_base_aid : 0xD0200000u;
        uint32_t at = base >> 28;
        if (at == ARC_OBJAID_TYPE_CRITTER || at == ARC_OBJAID_TYPE_UNIQUE_NPC) {
            rms->p2_use_weapon = 1u;
            rms->p2_weapon = game_actor_effective_weapon(base, rms->p2_anim,
                                                         gs->p2_combat_stance || in_cb);
        } else {
            rms->p2_use_weapon = 0u;
            rms->p2_weapon = 0u;
        }
    }
}

#if ARCPORT_HAVE_SDL
static void game_fx_hit(real_map_window_state *st, int32_t tx, int32_t ty,
                        uint16_t kind, uint8_t is_spell)
{
    const arc_coop_state *c = &st->rms_vfs.rms.scene.coop;
    if (st->game.live_smooth_time)
        arc_main_fx_on_hit(&st->game.fx, tx, ty,
            tx == c->p1x && ty == c->p1y ? 1 :
            st->hud_model.coop_active && tx == c->p2x && ty == c->p2y ? 2 : 0,
            is_spell ? (kind == 10u ? 3u : kind == 9u ? 4u : 1u) : 0u, is_spell);
}
#endif

static void game_spawn_vfx(real_map_window_state *st, int32_t tx, int32_t ty,
                           uint16_t msg_idx, uint8_t translucent)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms) return;
#if ARCPORT_HAVE_SDL
    game_fx_hit(st, tx, ty, msg_idx, translucent);
#endif
    size_t slot = 0u;
    for (size_t i = 0u; i < ARC_GAME_MAX_VFX; i++) {
        if (!st->game.vfx[i].active) {
            slot = i;
            break;
        }
    }
    game_vfx_entry *v = &st->game.vfx[slot];
    v->tx = tx;
    v->ty = ty;
    v->aid = (ARC_OBJAID_TYPE_EYE_CANDY << 28) |
             (((uint32_t)msg_idx & 0x1FFu) << 19) |
             ((translucent ? 1u : 0u) << 8);
    v->anim_ms = 0u;
    v->frame = 0u;
    v->active = 1u;
    v->translucent = translucent ? 1u : 0u;
}

static void game_trigger_player_oneshot(real_map_window_state *st, uint32_t player,
                                        uint8_t anim, uint8_t hold)
{
    if (!st) return;
    if (player == 1u) {
        st->game.p1_oneshot_anim = anim;
        st->game.p1_oneshot_hold = hold;
        st->rms_vfs.rms.p1_anim = anim;
        st->rms_vfs.rms.p1_frame = 0u;
        st->game.p1_anim_ms = 0u;
    } else if (player == 2u) {
        st->game.p2_oneshot_anim = anim;
        st->game.p2_oneshot_hold = hold;
        st->rms_vfs.rms.p2_anim = anim;
        st->rms_vfs.rms.p2_frame = 0u;
        st->game.p2_anim_ms = 0u;
    }
    game_sync_player_weapon_art(st, player);
}

static void game_apply_mob_aid(real_map_window_state *st, size_t mi)
{
    if (!st || mi >= st->rms_vfs.mob_count || mi >= ARC_GAME_MAX_MOBS) return;
    game_mob_anim_state *ma = &st->game.mob_anim[mi];
    uint32_t base = ma->base_art_id ? ma->base_art_id : st->rms_vfs.mob_objs[mi].art_id;
    uint32_t aid = (base & ~0x0007FFC0u) |
                   (((uint32_t)ma->frame & 0x1Fu) << 14) |
                   (((uint32_t)ma->rot & 0x7u) << 11) |
                   (((uint32_t)ma->anim & 0x1Fu) << 6);
    uint32_t at = base >> 28;
    if (at == ARC_OBJAID_TYPE_CRITTER || at == ARC_OBJAID_TYPE_UNIQUE_NPC) {
        uint8_t wep = game_actor_effective_weapon(base, ma->anim,
                                                  st->game.cb_mob_actor[mi] != 0u);
        aid = (aid & ~0xFu) | ((uint32_t)wep & 0xFu);
    }
    st->rms_vfs.mob_objs[mi].art_id = aid;
    st->rms_vfs.mob_meta[mi].art_id = aid;
}

static void game_trigger_mob_oneshot(real_map_window_state *st, size_t mi,
                                     uint8_t anim, uint8_t hold)
{
    if (!st || mi >= st->rms_vfs.mob_count || mi >= ARC_GAME_MAX_MOBS) return;
    uint32_t atype = st->rms_vfs.mob_objs[mi].art_id >> 28;
    if (atype != ARC_OBJAID_TYPE_CRITTER &&
        atype != ARC_OBJAID_TYPE_MONSTER &&
        atype != ARC_OBJAID_TYPE_UNIQUE_NPC) {
        return;
    }
    game_mob_anim_state *ma = &st->game.mob_anim[mi];
    if (!ma->phase_init) {
        ma->base_art_id = st->rms_vfs.mob_objs[mi].art_id;
        ma->rot = (uint8_t)((ma->base_art_id >> 11) & 7u);
        ma->fidget_cd_ms = 2500u + (uint32_t)((mi * 1319u) % 4500u);
        ma->phase_init = 1u;
    }
    ma->oneshot_anim = anim;
    ma->oneshot_hold = hold;
    ma->anim = anim;
    ma->frame = 0u;
    ma->anim_ms = 0u;
    game_apply_mob_aid(st, mi);
}

static void game_start_mob_death(real_map_window_state *st, size_t mi, int crit)
{
    if (!st || mi >= st->rms_vfs.mob_count || mi >= ARC_GAME_MAX_MOBS) return;
    if (st->clk.source != arc_time_monotonic_ms) {
        set_mob_corpse_art(&st->rms_vfs, mi);
        return;
    }
    game_mob_anim_state *ma = &st->game.mob_anim[mi];
    ma->step_dx = 0;
    ma->step_dy = 0;
    ma->step_ms = 0u;
    ma->step_dur_ms = 0u;
    st->rms_vfs.mob_objs[mi].offset_x = 0;
    st->rms_vfs.mob_objs[mi].offset_y = 0;
    ma->dying = 1u;
    game_trigger_mob_oneshot(st, mi, crit ? ARC_ANIM_CRIT_TORSO : ARC_ANIM_DEATH, 1u);
}

static int real_map_resolve_art_info(real_map_window_state *st,
                                     arc_scene_art_kind kind,
                                     uint32_t id,
                                     uint32_t *fps_out,
                                     uint32_t *fc_out,
                                     const arc_art **art_out,
                                     char *path_out,
                                     size_t path_cap)
{
    uint32_t fps = 8u;
    uint32_t fc = 1u;
    const arc_art *art = NULL;
    char path[ARC_SCENE_PATH_MAX];
    path[0] = '\0';
    arc_real_map_scene *rms = st ? &st->rms_vfs.rms : NULL;
    if (rms && rms->prov.resolve_art && st->rms_vfs.artres) {
        uint32_t art_frame = 0u, rotation = 0u;
        if (rms->prov.resolve_art(rms->prov.ctx, kind, id, path, sizeof path,
                                  &art_frame, &rotation) == 0) {
            art = arc_artres_touch(st->rms_vfs.artres, path);
            if (art) {
                if (art->hdr.frame_rate > 0u) fps = art->hdr.frame_rate;
                fc = (art->hdr.frame_count > 0u) ? art->hdr.frame_count : art->hdr.frames;
                if (fc == 0u) fc = 1u;
                if (kind == ARC_SCENE_ART_PLAYER || (id >> 28) != ARC_OBJAID_TYPE_EYE_CANDY) {
                    if (fc > 32u) fc = 32u;
                } else if (fc > 127u) {
                    fc = 127u;
                }
            }
        }
    }
    if (fps_out) *fps_out = fps;
    if (fc_out) *fc_out = fc;
    if (art_out) *art_out = art;
    if (path_out && path_cap > 0u) {
        snprintf(path_out, path_cap, "%s", path);
    }
    return art != NULL ? 1 : 0;
}

static void real_map_advance_actor_art_frame(real_map_window_state *st,
                                             arc_scene_art_kind kind,
                                             uint32_t id,
                                             uint8_t *frame,
                                             uint32_t *anim_ms,
                                             uint32_t dt_ms,
                                             int loop,
                                             int *finished_out)
{
    if (finished_out) *finished_out = 0;
    if (!st || !frame || !anim_ms) return;
    if (st->clk.source != arc_time_monotonic_ms) {
        *frame = (uint8_t)((*frame + 1u) % 16u);
        return;
    }
    uint32_t fps = 8u, fc = 1u;
    (void)real_map_resolve_art_info(st, kind, id, &fps, &fc, NULL, NULL, 0u);
    uint32_t frame_ms = (fps > 0u) ? (1000u / fps) : 125u;
    if (frame_ms < 25u) frame_ms = 25u;
    if (frame_ms > 300u) frame_ms = 300u;
    if (fc <= 1u) {
        *frame = 0u;
        *anim_ms = 0u;
        if (!loop && finished_out) *finished_out = 1;
        return;
    }
    uint64_t elapsed = (uint64_t)*anim_ms + (uint64_t)dt_ms;
    uint64_t steps = elapsed / (uint64_t)frame_ms;
    *anim_ms = (uint32_t)(elapsed % (uint64_t)frame_ms);
    if (loop) {
        *frame = (uint8_t)(((uint64_t)*frame + steps) % (uint64_t)fc);
    } else if ((uint64_t)*frame + steps >= (uint64_t)fc) {
        *frame = (uint8_t)(fc - 1u);
        *anim_ms = 0u;
        if (finished_out) *finished_out = 1;
    } else {
        *frame = (uint8_t)((uint64_t)*frame + steps);
    }
}

static uint32_t real_map_actor_step_dur_ms(real_map_window_state *st,
                                           arc_scene_art_kind kind,
                                           uint32_t id,
                                           uint32_t rot,
                                           int dx,
                                           int dy,
                                           uint8_t anim)
{
    const arc_art *art = NULL;
    char path[ARC_SCENE_PATH_MAX];
    path[0] = '\0';
    (void)real_map_resolve_art_info(st, kind, id, NULL, NULL, &art, path, sizeof path);
    uint32_t frame_total = 0u;
    const arc_art_frame *frames = (art && st && st->rms_vfs.artres)
        ? arc_artres_parsed_frames(st->rms_vfs.artres, path, &frame_total) : NULL;
    return arc_art_locomotion_step_ms(art, frames, frame_total, rot, dx, dy, anim);
}

static void game_tick_mob_anims(real_map_window_state *st)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms) return;
    arc_game_session *gs = &st->game;
    arc_real_map_vfs_scene *rv = &st->rms_vfs;
    uint32_t dt_ms = st->clk.tick_ms;
    size_t mn = rv->mob_count;
    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;

    for (size_t mi = 0u; mi < mn; mi++) {
        arc_map_mob_meta *m = &rv->mob_meta[mi];
        if (m->tx < 0 || m->ty < 0) continue;
        if (rv->rms.adapter.skip_mob_active &&
            m->tx == rv->rms.adapter.skip_mob_tx &&
            m->ty == rv->rms.adapter.skip_mob_ty) {
            continue;
        }
        uint32_t atype = rv->mob_objs[mi].art_id >> 28;
        if (atype != ARC_OBJAID_TYPE_CRITTER &&
            atype != ARC_OBJAID_TYPE_MONSTER &&
            atype != ARC_OBJAID_TYPE_UNIQUE_NPC) {
            continue;
        }
        game_mob_anim_state *ma = &gs->mob_anim[mi];
        if (!ma->dying && gs->mob_hp[mi] <= 0) continue;

        if (!ma->phase_init) {
            ma->base_art_id = rv->mob_objs[mi].art_id;
            ma->rot = (uint8_t)((ma->base_art_id >> 11) & 7u);
            ma->anim = (uint8_t)((ma->base_art_id >> 6) & 0x1Fu);
            ma->frame = 0u;
            ma->anim_ms = (uint32_t)((mi * 173u) % 600u);
            ma->fidget_cd_ms = 2500u + (uint32_t)((mi * 1319u) % 4500u);
            ma->phase_init = 1u;
        }

        if (ma->dying) {
            int done = 0;
            real_map_advance_actor_art_frame(st, ARC_SCENE_ART_OBJECT,
                                             rv->mob_objs[mi].art_id,
                                             &ma->frame, &ma->anim_ms,
                                             dt_ms, 0, &done);
            if (done) {
                rv->mob_objs[mi].object_flags |= ARC_OBJ_FLAG_FLAT;
                m->object_flags |= ARC_OBJ_FLAG_FLAT;
                ma->dying = 0u;
                ma->oneshot_hold = 1u;
            }
            game_apply_mob_aid(st, mi);
        } else if (ma->oneshot_anim != 0u) {
            int done = 0;
            real_map_advance_actor_art_frame(st, ARC_SCENE_ART_OBJECT,
                                             rv->mob_objs[mi].art_id,
                                             &ma->frame, &ma->anim_ms,
                                             dt_ms, 0, &done);
            if (done && !ma->oneshot_hold) {
                ma->oneshot_anim = 0u;
                ma->anim = ARC_ANIM_IDLE;
                ma->frame = 0u;
                ma->anim_ms = 0u;
            }
            game_apply_mob_aid(st, mi);
        } else if (ma->step_dx != 0 || ma->step_dy != 0) {
            ma->step_ms += dt_ms;
            if (ma->step_dur_ms == 0u || ma->step_ms >= ma->step_dur_ms) {
                ma->step_carry_ms = (ma->step_dur_ms > 0u && ma->step_ms >= ma->step_dur_ms)
                    ? ma->step_ms - ma->step_dur_ms : 0u;
                if (ma->step_carry_ms > 200u) ma->step_carry_ms = 200u;
                ma->step_dx = 0;
                ma->step_dy = 0;
                ma->step_ms = 0u;
                ma->step_dur_ms = 0u;
                rv->mob_objs[mi].offset_x = 0;
                rv->mob_objs[mi].offset_y = 0;
                /* Keep the walk/run phase available for a step on the next tick. */
            } else {
                ma->anim = ma->move_gait ? ARC_ANIM_RUN : ARC_ANIM_WALK;
                game_apply_mob_aid(st, mi);
                real_map_advance_actor_art_frame(st, ARC_SCENE_ART_OBJECT,
                                                 rv->mob_objs[mi].art_id,
                                                 &ma->frame, &ma->anim_ms,
                                                 dt_ms, 1, NULL);
                uint32_t rem = ma->step_dur_ms - ma->step_ms;
                rv->mob_objs[mi].offset_x =
                    -((ma->step_dy - ma->step_dx) * 40 * (int32_t)rem) / (int32_t)ma->step_dur_ms;
                rv->mob_objs[mi].offset_y =
                    -((ma->step_dx + ma->step_dy) * 20 * (int32_t)rem) / (int32_t)ma->step_dur_ms;
                game_apply_mob_aid(st, mi);
            }
        } else {
            ma->step_carry_ms = 0u;
            if (ma->anim != ARC_ANIM_IDLE) {
                ma->anim = ARC_ANIM_IDLE;
                ma->frame = 0u;
                ma->anim_ms = 0u;
            }
            game_apply_mob_aid(st, mi);
            uint32_t fps = 8u, fc = 1u;
            (void)real_map_resolve_art_info(st, ARC_SCENE_ART_OBJECT,
                                            rv->mob_objs[mi].art_id,
                                            &fps, &fc, NULL, NULL, 0u);
            if (fc > 1u) {
                real_map_advance_actor_art_frame(st, ARC_SCENE_ART_OBJECT,
                                                 rv->mob_objs[mi].art_id,
                                                 &ma->frame, &ma->anim_ms,
                                                 dt_ms, 1, NULL);
                game_apply_mob_aid(st, mi);
            } else if ((atype == ARC_OBJAID_TYPE_CRITTER || atype == ARC_OBJAID_TYPE_UNIQUE_NPC) &&
                       gs->cb_mob_actor[mi] == 0u) {
                if (ma->fidget_cd_ms > dt_ms) {
                    ma->fidget_cd_ms -= dt_ms;
                } else {
                    ma->fidget_cd_ms = 4000u +
                        ((uint32_t)mi * 997u + (uint32_t)st->clk.sim_ms) % 3500u;
                    game_trigger_mob_oneshot(st, mi, ARC_ANIM_FIDGET, 0u);
                }
            }
        }
    }
}

static void game_tick_vfx(real_map_window_state *st)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms) return;
    uint32_t dt_ms = st->clk.tick_ms;
    for (size_t i = 0u; i < ARC_GAME_MAX_VFX; i++) {
        game_vfx_entry *v = &st->game.vfx[i];
        if (!v->active) continue;
        int done = 0;
        real_map_advance_actor_art_frame(st, ARC_SCENE_ART_OBJECT, v->aid,
                                         &v->frame, &v->anim_ms,
                                         dt_ms, 0, &done);
        if (done) {
            v->active = 0u;
        } else {
            v->aid = (v->aid & ~(0x7Fu << 12)) | (((uint32_t)v->frame & 0x7Fu) << 12);
        }
    }
}

static void game_spawn_projectile(real_map_window_state *st,
                                  int32_t from_tx, int32_t from_ty,
                                  int32_t to_tx, int32_t to_ty,
                                  uint8_t kind)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms) return;
    if (from_tx == to_tx && from_ty == to_ty) return;
    size_t slot = 0u;
    for (size_t i = 0u; i < ARC_GAME_MAX_PROJS; i++) {
        if (!st->game.projs[i].active) { slot = i; break; }
    }
    int dist = game_tile_chebyshev(from_tx, from_ty, to_tx, to_ty);
    uint32_t dur = (kind == GAME_PROJ_BULLET)
                       ? (uint32_t)(dist * 18)
                       : (uint32_t)(dist * 35);
    if (kind == GAME_PROJ_BULLET) {
        if (dur < 60u) dur = 60u;
        if (dur > 220u) dur = 220u;
    } else {
        if (dur < 90u) dur = 90u;
        if (dur > 420u) dur = 420u;
    }
    game_proj_entry *p = &st->game.projs[slot];
    p->from_tx = from_tx;
    p->from_ty = from_ty;
    p->to_tx = to_tx;
    p->to_ty = to_ty;
    p->elapsed_ms = 0u;
    p->dur_ms = dur;
    p->kind = kind;
    p->active = 1u;
}

static void game_tick_projectiles(real_map_window_state *st)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms) return;
    uint32_t dt_ms = st->clk.tick_ms;
    for (size_t i = 0u; i < ARC_GAME_MAX_PROJS; i++) {
        game_proj_entry *p = &st->game.projs[i];
        if (!p->active) continue;
        p->elapsed_ms += dt_ms;
        if (p->dur_ms == 0u || p->elapsed_ms >= p->dur_ms) {
            game_spawn_vfx(st, p->to_tx, p->to_ty, p->kind == GAME_PROJ_SPELL_LIGHTNING ? 10u : 1u, 1u);
            p->active = 0u;
        }
    }
}

static void game_tick_live_world(real_map_window_state *st)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    uint32_t dt_ms = st->clk.tick_ms ? st->clk.tick_ms : 16u;

    gs->world_clock_accum_ms += dt_ms;
    while (gs->world_clock_accum_ms >= 2000u) {
        gs->world_clock_accum_ms -= 2000u;
        hm->minute++;
        if (hm->minute >= 60) {
            hm->minute -= 60;
            hm->hour++;
            if (hm->hour >= 24) {
                hm->hour -= 24;
                hm->day++;
            }
        }
    }

    arc_combat *cb = game_cb(gs);
    if (cb) {
        int drained = arc_mt_combat_tick_maintained(cb, &gs->camp.mt_state, dt_ms);
        if (drained > 0) {
            arc_combat_actor *pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
            if (pc) hm->fatigue = pc->fatigue > 0 ? pc->fatigue : 0;
        }
    }

    if (gs->pc_poison_ticks > 0u && hm->hp > 0) {
        gs->pc_poison_accum_ms += dt_ms;
        if (gs->pc_poison_accum_ms >= 3000u) {
            gs->pc_poison_accum_ms -= 3000u;
            gs->pc_poison_ticks--;
            int pdmg = (4 * (100 - hm->pc_dr[3]) + 50) / 100;
            if (pdmg < 1) pdmg = 1;
            hm->hp = (hm->hp > pdmg) ? (hm->hp - pdmg) : 0;
            arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
            if (pc && !pc->dead) {
                pc->hp = hm->hp;
                if (pc->hp <= 0) pc->dead = 1;
            }
            if (hm->hp > 0) {
                char ptxt[24];
                snprintf(ptxt, sizeof ptxt, "-%d POISON", pdmg);
                game_spawn_float_text(st, game_p1x(st), game_p1y(st), ptxt, 0xFF66EE66u);
                game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Poison deals -%d HP (%d/%d).", pdmg, hm->hp, hm->max_hp);
            } else {
                gs->pc_poison_ticks = 0u;
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "You succumbed to poison!");
            }
            hm->pc_poisoned = (gs->pc_poison_ticks > 0u) ? 1 : 0;
            hm->status_line = gs->status_buf;
        }
    } else if (hm->hp <= 0) {
        gs->pc_poison_ticks = 0u;
        gs->pc_poison_accum_ms = 0u;
        hm->pc_poisoned = 0;
    }

    if (gs->virgil_heal_cd_ms > dt_ms) gs->virgil_heal_cd_ms -= dt_ms;
    else gs->virgil_heal_cd_ms = 0u;
    int p2_manual = game_p2_is_human(st) || gs->p2_manual_ticks > 0u;
    arc_combat_actor *p2_act = cb && arc_combat_get_mode(cb) == ARC_COMBAT_MODE_TB
        ? arc_combat_get_actor(cb, GAME_CB_P2_ID) : NULL;
    if ((st->coop || gs->virgil_joined) && hm->p2_hp > 0 && hm->hp > 0 &&
        (!cb || arc_combat_get_mode(cb) != ARC_COMBAT_MODE_TB ||
         (arc_combat_current_actor(cb) == GAME_CB_P2_ID && p2_act && p2_act->ap >= 4)) &&
        ((int64_t)hm->hp * (p2_manual ? 4 : 2) <= hm->max_hp || gs->pc_poison_ticks > 0u) &&
        gs->virgil_heal_cd_ms == 0u) {
        int p2x = st->rms_vfs.rms.scene.coop.p2x;
        int p2y = st->rms_vfs.rms.scene.coop.p2y;
        if (game_tile_chebyshev(game_p1x(st), game_p1y(st), p2x, p2y) <= 6) {
            (void)game_p2_cast_heal(st, 1);
        }
    }

    int out_of_combat = (!cb || arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE);
    if (out_of_combat && (st->coop || gs->virgil_joined) &&
        hm->p2_hp > 0 && hm->p2_hp < hm->p2_max_hp) {
        gs->p2_hp_regen_accum_ms += dt_ms;
        if (gs->p2_hp_regen_accum_ms >= 9000u) {
            gs->p2_hp_regen_accum_ms -= 9000u;
            hm->p2_hp++;
            if (hm->p2_hp == hm->p2_max_hp) gs->p2_hp_regen_accum_ms = 0u;
            arc_combat_actor *p2 = cb ? arc_combat_get_actor(cb, GAME_CB_P2_ID) : NULL;
            if (p2) p2->hp = hm->p2_hp;
        }
    } else {
        gs->p2_hp_regen_accum_ms = 0u;
    }

    if (out_of_combat) {
        int enc = game_pc_encumbrance_tier(hm);
        int running_now = (gs->p1_gait == 1u && (gs->step_d1x != 0 || gs->step_d1y != 0));
        if (!running_now && (enc < 3 || gs->pc_unconscious) && hm->fatigue < hm->max_fatigue) {
            int32_t f_int = 2200 - hm->pc_stats[1] * 80;
            if (f_int < 600) f_int = 600;
            if (f_int > 2200) f_int = 2200;
            gs->fatigue_regen_accum_ms += dt_ms;
            if (gs->fatigue_regen_accum_ms >= (uint32_t)f_int) {
                gs->fatigue_regen_accum_ms -= (uint32_t)f_int;
                hm->fatigue++;
                arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
                if (pc && !pc->dead) pc->fatigue = hm->fatigue;
            }
        } else {
            gs->fatigue_regen_accum_ms = 0u;
        }
        if (hm->hp > 0 && hm->hp < hm->max_hp && gs->pc_poison_ticks == 0u) {
            int32_t h_int = 14000 - hm->pc_stats[1] * 500;
            if (h_int < 4000) h_int = 4000;
            if (h_int > 14000) h_int = 14000;
            gs->hp_regen_accum_ms += dt_ms;
            if (gs->hp_regen_accum_ms >= (uint32_t)h_int) {
                gs->hp_regen_accum_ms -= (uint32_t)h_int;
                hm->hp++;
                arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
                if (pc && !pc->dead) pc->hp = hm->hp;
            }
        } else {
            gs->hp_regen_accum_ms = 0u;
        }
    } else if (gs->pc_unconscious && hm->hp > 0 && hm->fatigue < hm->max_fatigue) {
        int32_t f_int = 2200 - hm->pc_stats[1] * 80;
        if (f_int < 600) f_int = 600;
        if (f_int > 2200) f_int = 2200;
        gs->fatigue_regen_accum_ms += dt_ms;
        if (gs->fatigue_regen_accum_ms >= (uint32_t)f_int) {
            gs->fatigue_regen_accum_ms -= (uint32_t)f_int;
            hm->fatigue++;
            arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
            if (pc && !pc->dead) pc->fatigue = hm->fatigue;
        }
    }
    if (hm->hp > 0 && hm->fatigue <= 0 && !gs->pc_unconscious) {
        gs->pc_unconscious = 1u;
        hm->pc_unconscious = 1;
        arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
        if (pc && !pc->dead) pc->unconscious = 1;
        game_trigger_player_oneshot(st, 1u, ARC_ANIM_DEATH, 1u);
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "You collapsed from exhaustion!");
        hm->status_line = gs->status_buf;
    } else if (gs->pc_unconscious && hm->hp > 0 && hm->fatigue >= 4) {
        gs->pc_unconscious = 0u;
        hm->pc_unconscious = 0;
        arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
        if (pc && !pc->dead) pc->unconscious = 0;
        game_trigger_player_oneshot(st, 1u, ARC_ANIM_GETUP, 0u);
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "You regain consciousness.");
        hm->status_line = gs->status_buf;
    }
}

static uint8_t game_p1_proj_kind(int wclass)
{
    if (wclass == GAME_WCLASS_FIREARM) return GAME_PROJ_BULLET;
    if (wclass == GAME_WCLASS_THROWING) return GAME_PROJ_THROWN;
    return GAME_PROJ_ARROW;
}

static uint8_t game_aid_proj_kind(uint32_t aid)
{
    uint32_t w = aid & 0xFu;
    return (w == 9u || w == 10u) ? GAME_PROJ_BULLET : GAME_PROJ_ARROW;
}

static uint8_t game_mob_proj_kind(const arc_game_session *gs, const arc_map_mob_meta *m)
{
    arc_map_gameplay_fields wgf;
    if (game_mob_resolve_weapon(gs, m, &wgf) && wgf.weapon_range > 1) {
        return game_p1_proj_kind(game_classify_weapon(&wgf));
    }
    return m ? game_aid_proj_kind(m->art_id) : GAME_PROJ_ARROW;
}

static inline void game_draw_world_rect(arc_surface *s, arc_gpu_overlay_rect *out,
                                       size_t *n, arc_gpu_overlay_rect r)
{
    if (out) out[(*n)++] = r;
    else if (s) arc_surface_fill_rect(s, (arc_rect){ r.x, r.y, r.w, r.h }, r.argb);
    else (*n)++;
}

static size_t game_render_projectiles(const real_map_window_state *st, arc_surface *s,
                                      arc_gpu_overlay_rect *out, size_t cap)
{
    if (!st->game_mode || st->clk.source != arc_time_monotonic_ms) return 0u;
    const arc_coop_cam cam = arc_scene_camera(&st->rms_vfs.rms.scene);
    const arc_scene_proj *proj = &st->rms_vfs.rms.scene.proj;
    size_t n = 0u;
    for (size_t i = 0u; i < ARC_GAME_MAX_PROJS && n < cap; i++) {
        const game_proj_entry *p = &st->game.projs[i];
        if (!p->active || p->dur_ms == 0u) continue;
        int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
        arc_scene_tile_to_screen(proj, cam, p->from_tx, p->from_ty, 0, -26, &sx0, &sy0);
        arc_scene_tile_to_screen(proj, cam, p->to_tx, p->to_ty, 0, -26, &sx1, &sy1);
        uint64_t dur_us = (uint64_t)p->dur_ms * UINT64_C(1000);
        uint64_t t_us = (uint64_t)p->elapsed_ms * UINT64_C(1000) + st->live_sub_us;
        if (t_us > dur_us) t_us = dur_us;
        int32_t hx = sx0 + (int32_t)(((int64_t)(sx1 - sx0) * (int64_t)t_us) / (int64_t)dur_us);
        int32_t hy = sy0 + (int32_t)(((int64_t)(sy1 - sy0) * (int64_t)t_us) / (int64_t)dur_us);
        uint64_t trail_us = dur_us / 5u;
        uint64_t tail_us = (t_us > trail_us) ? (t_us - trail_us) : 0u;
        int32_t tx = sx0 + (int32_t)(((int64_t)(sx1 - sx0) * (int64_t)tail_us) / (int64_t)dur_us);
        int32_t ty = sy0 + (int32_t)(((int64_t)(sy1 - sy0) * (int64_t)tail_us) / (int64_t)dur_us);
        uint32_t col_head = 0xFFE8E8E8u, col_tail = 0xFF8B5A2Bu;
        int32_t hw = 3;
        if (p->kind == GAME_PROJ_BULLET) {
            col_head = 0xFFFFF4A0u; col_tail = 0xFFFFAA00u; hw = 2;
        } else if (p->kind == GAME_PROJ_THROWN) {
            col_head = 0xFFD8E4F0u; col_tail = 0xFF808C98u; hw = 4;
        } else if (p->kind == GAME_PROJ_SPELL_FIRE) {
            col_head = 0xFFFFE060u; col_tail = 0xFFFF4500u; hw = 5;
        } else if (p->kind == GAME_PROJ_SPELL_ARCANE) {
            col_head = 0xFFC0FFFFu; col_tail = 0xFF38A0FFu; hw = 5;
        } else if (p->kind == GAME_PROJ_SPELL_LIGHTNING) {
            col_head = 0xFFFFFFFFu; col_tail = 0xFF70D8FFu; hw = 3;
        }
        int32_t steps = 6;
        for (int32_t k = 0; k <= steps && n < cap; k++) {
            int32_t px = tx + ((hx - tx) * k) / steps;
            int32_t py = ty + ((hy - ty) * k) / steps;
            int32_t sz = (k == steps) ? hw : (hw > 1 ? hw - 1 : 1);
            game_draw_world_rect(s, out, &n, (arc_gpu_overlay_rect){
                px - sz / 2, py - sz / 2, sz, sz, (k == steps) ? col_head : col_tail
            });
        }
        if (p->kind == GAME_PROJ_ARROW && n < cap) {
            game_draw_world_rect(s, out, &n, (arc_gpu_overlay_rect){ tx - 1, ty - 1, 2, 2, 0xFFF2F2F2u });
        }
    }
    return n;
}

static size_t game_render_spotted_traps(const real_map_window_state *st, arc_surface *s,
                                        arc_gpu_overlay_rect *out, size_t cap)
{
    if (!st->game_mode || st->clk.source != arc_time_monotonic_ms) return 0u;
    const arc_coop_cam cam = arc_scene_camera(&st->rms_vfs.rms.scene);
    const arc_scene_proj *proj = &st->rms_vfs.rms.scene.proj;
    int w = s ? s->w : st->render_w, h = s ? s->h : st->render_h;
    size_t mn = st->rms_vfs.mob_count < ARC_GAME_MAX_MOBS ? st->rms_vfs.mob_count : ARC_GAME_MAX_MOBS;
    size_t n = 0u;
    for (size_t mi = 0; mi < mn && n < cap; mi++) {
        if (!st->game.mob_trap_spotted[mi] || st->game.mob_trap_disarmed[mi]) continue;
        const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
        int sx = 0, sy = 0;
        arc_scene_tile_to_screen(proj, cam, m->tx, m->ty, 0, -4, &sx, &sy);
        if (sx < -16 || sx > w + 16 || sy < -16 || sy > h + 16) continue;
        const arc_gpu_overlay_rect rects[] = {
            { sx - 6, sy - 6, 12, 12, 0xFFFF4020u },
            { sx - 4, sy - 4, 8, 8, 0xFF281008u },
            { sx - 2, sy - 2, 4, 4, 0xFFFFD840u }
        };
        for (size_t i = 0u; i < 3u && n < cap; i++) game_draw_world_rect(s, out, &n, rects[i]);
    }
    return n;
}

static size_t real_map_build_gpu_world_rects(const real_map_window_state *st,
                                             arc_gpu_overlay_rect *out, size_t cap, size_t *need_out)
{
    int gpu_rain = st->gpu_inited && st->gpu.quality >= ARC_GPU_QUALITY_ENHANCED;
    if (need_out) {
        *need_out = game_render_spotted_traps(st, NULL, NULL, SIZE_MAX) +
                    game_render_projectiles(st, NULL, NULL, SIZE_MAX);
        if (st->game_mode && st->clk.source == arc_time_monotonic_ms && !gpu_rain)
            *need_out += ARC_WEATHER_MAX_DROPS;
    }
    if (!st->game_mode || st->clk.source != arc_time_monotonic_ms || cap == 0u) return 0u;
    size_t n = game_render_spotted_traps(st, NULL, out, cap);
    n += game_render_projectiles(st, NULL, out + n, cap - n);
    if (gpu_rain) return n;
    arc_weather_drop drops[ARC_WEATHER_MAX_DROPS];
    arc_coop_cam cam = arc_scene_camera(&st->rms_vfs.rms.scene);
    arc_scene_proj proj = st->rms_vfs.rms.scene.proj;
    proj.origin_x_px = proj.origin_y_px = 0;
    int ox, oy;
    arc_scene_tile_to_screen(&proj, cam, 0, 0, 0, 0, &ox, &oy);
    size_t count = arc_weather_build_drops(&st->game.weather,
        st->rms_vfs.rms.scene.anim_time_ms * UINT64_C(1000), st->render_w, st->render_h,
        -ox, -oy, (int)st->game.p1_indoor, drops, ARC_WEATHER_MAX_DROPS);
    for (size_t i = 0u; i < count && n < cap; i++)
        out[n++] = (arc_gpu_overlay_rect){ drops[i].x, drops[i].y, drops[i].w, drops[i].h, drops[i].argb };
    return n;
}

static void game_spawn_float_text(real_map_window_state *st, int32_t tx, int32_t ty,
                                  const char *txt, uint32_t argb)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms || !txt || !txt[0]) return;
    size_t slot = 0u;
    for (size_t i = 0u; i < ARC_GAME_MAX_FLOATS; i++) {
        if (!st->game.floats[i].active) { slot = i; break; }
    }
    game_float_text *f = &st->game.floats[slot];
    f->tx = tx;
    f->ty = ty;
    f->elapsed_ms = 0u;
    f->dur_ms = 1100u;
    f->argb = argb;
    snprintf(f->text, sizeof f->text, "%s", txt);
    f->active = 1u;
}

static void game_tick_float_texts(real_map_window_state *st)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms) return;
    uint32_t dt_ms = st->clk.tick_ms;
#if ARCPORT_HAVE_SDL
    arc_main_fx_tick(&st->game.fx, dt_ms);
#endif
    for (size_t i = 0u; i < ARC_GAME_MAX_FLOATS; i++) {
        game_float_text *f = &st->game.floats[i];
        if (!f->active) continue;
        f->elapsed_ms += dt_ms;
        if (f->dur_ms == 0u || f->elapsed_ms >= f->dur_ms) {
            f->active = 0u;
        }
    }
}

static void game_render_float_texts(real_map_window_state *st, arc_surface *s)
{
    if (!st || !st->game_mode || st->clk.source != arc_time_monotonic_ms || !s || !s->px) return;
    const arc_coop_cam cam = arc_scene_camera(&st->rms_vfs.rms.scene);
    const arc_scene_proj *proj = &st->rms_vfs.rms.scene.proj;
    for (size_t i = 0u; i < ARC_GAME_MAX_FLOATS; i++) {
        const game_float_text *f = &st->game.floats[i];
        if (!f->active || f->dur_ms == 0u || !f->text[0]) continue;
        int sx = 0, sy = 0;
        arc_scene_tile_to_screen(proj, cam, f->tx, f->ty, 0, 0, &sx, &sy);
        uint64_t dur_us = (uint64_t)f->dur_ms * UINT64_C(1000);
        uint64_t el_us = (uint64_t)f->elapsed_ms * UINT64_C(1000) + st->live_sub_us;
        if (el_us > dur_us) el_us = dur_us;
        int ry = sy - 34 - (int)((el_us * 28u) / dur_us);
        if (sx < -60 || sx > s->w + 60 || ry < -20 || ry > s->h + 20) continue;
        uint64_t rem_us = dur_us - el_us;
        uint32_t alpha = (rem_us < 300000u) ? (uint32_t)((rem_us * 255u) / 300000u) : 255u;
        uint32_t sa = alpha << 24;
        uint32_t fa = (((((f->argb >> 24) & 0xFFu) * alpha) / 255u) << 24) | (f->argb & 0x00FFFFFFu);
        if (alpha > 0u) {
            arc_ui_hud_draw_text_centered(&st->hud, s, f->text, sx + 1, ry + 1, sa);
            arc_ui_hud_draw_text_centered(&st->hud, s, f->text, sx, ry, fa);
        }
    }
}

static int game_p2_attack_mob(real_map_window_state *st, int best_mi, const arc_map_mob_meta *m)
{
    if (st->rms_vfs.rms.scene.coop.paused) return 0;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    int p2x = st->rms_vfs.rms.scene.coop.p2x;
    int p2y = st->rms_vfs.rms.scene.coop.p2y;
    int32_t p2_rng = game_p2_attack_range(gs);
    const arc_walk_win *cb_ww = game_los_walk_win(st);
    char mname[64];
    copy_mob_name_str(gs, m, mname, sizeof mname, "Enemy");
    if (!game_actor_in_attack_range(cb_ww, p2x, p2y, m->tx, m->ty, p2_rng)) {
        if (game_tile_line_blocked(cb_ww, p2x, p2y, m->tx, m->ty)) {
            hm->status_line = "Path is blocked by a wall or closed door.";
        } else {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "%s is out of Virgil's attack range (%d tiles, range %d).",
                     mname, game_tile_chebyshev(p2x, p2y, m->tx, m->ty), (int)p2_rng);
            hm->status_line = gs->status_buf;
        }
        return 1;
    }

    arc_combat *cb = game_cb(gs);
    game_combat_sync_pc(gs, hm);
    game_combat_sync_p2(gs, hm);
    uint32_t mob_id = game_combat_mob_actor(gs, (size_t)best_mi, m, mname);
    if (mob_id == 0) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%s cannot be fought right now.", mname);
        hm->status_line = gs->status_buf;
        return 1;
    }
    game_combat_sync_positions(st);
    int was_in_combat = (arc_combat_get_mode(cb) != ARC_COMBAT_MODE_NONE);
    game_combat_bind_mob_scripts(gs);
    if (gs->cb_mob_actor[best_mi] != mob_id) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%s was destroyed before the fight began.", mname);
        hm->status_line = gs->status_buf;
        return 1;
    }

    int tb = hm->combat_tb;
    (void)arc_combat_set_mode(cb, tb ? ARC_COMBAT_MODE_TB : ARC_COMBAT_MODE_RT);
    if (tb && arc_combat_current_actor(cb) == 0) {
        (void)arc_combat_tb_start(cb);
    }
    if (!was_in_combat) {
        arc_campaign_on_combat_begin(&gs->camp, tb);
    }
    game_combat_maybe_end(gs);
    if (gs->cb_mob_actor[best_mi] != mob_id ||
        arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%s was destroyed before the exchange.", mname);
        hm->status_line = gs->status_buf;
        return 1;
    }
    if (tb) {
        uint32_t cur = arc_combat_current_actor(cb);
        if (cur != GAME_CB_P2_ID && cur != GAME_CB_PC_ID && cur != 0u) {
            game_end_tb_turn(st);
            if (!gs->cb_mob_actor[best_mi] ||
                arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
                return 1;
            }
        }
        if (arc_combat_current_actor(cb) != GAME_CB_P2_ID) {
            hm->status_line = (arc_combat_current_actor(cb) == GAME_CB_PC_ID)
                ? "Player 1's turn!" : "Not Player 2's turn yet.";
            return 1;
        }
    }
    gs->p2_combat_stance = 1u;
    game_sync_player_weapon_art(st, 2u);
    const arc_combat_actor *mob = arc_combat_get_actor_const(cb, mob_id);
    int32_t mhp0 = mob ? mob->hp : 0;
    int rc = arc_combat_attack(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID, mob_id, 0);
    const arc_combat_actor *p2a = arc_combat_get_actor_const(cb, GAME_CB_P2_ID);
    if (p2a) hm->p2_hp = p2a->hp > 0 ? p2a->hp : 0;
    if (rc == ARC_COMBAT_OK) {
        uint8_t p2_atk = ((st->rms_vfs.rms.p2_base_aid & 0xFu) < 2u && gs->p2_atk_alt)
            ? ARC_ANIM_ATTACK2 : ARC_ANIM_ATTACK;
        gs->p2_atk_alt ^= 1u;
        game_trigger_player_oneshot(st, 2u, p2_atk, 0u);
        game_sfx_fire(gs, ARC_SFX_ATTACK, mob_id);
        if (p2_rng > 1) {
            game_spawn_projectile(st, p2x, p2y, m->tx, m->ty,
                                  game_aid_proj_kind(st->rms_vfs.rms.p2_base_aid));
        }
    }

    mob = arc_combat_get_actor_const(cb, mob_id);
    int32_t dealt = (rc == ARC_COMBAT_OK && mob) ? (mhp0 - mob->hp) : 0;
    if (dealt < 0) dealt = 0;
    if (dealt > 0) {
        char dtxt[24];
        snprintf(dtxt, sizeof dtxt, "-%d", (int)dealt);
        game_spawn_float_text(st, m->tx, m->ty, dtxt, 0xFFFFE066u);
        game_sfx_fire(gs, ARC_SFX_HIT, dealt);
        if (!arc_combat_is_dead(cb, mob_id)) {
            game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_RECOIL, 0u);
        }
        game_spawn_vfx(st, m->tx, m->ty, 1u, 0u);
    } else if (rc == ARC_COMBAT_OK) {
        game_spawn_float_text(st, m->tx, m->ty, "MISS", 0xFFB8B8B8u);
    }

    if (arc_combat_is_dead(cb, mob_id)) {
        gs->mob_hp[best_mi] = 0;
        game_start_mob_death(st, (size_t)best_mi, 1);
        int xpv = game_critter_xp_gain(gs, arc_combat_get_actor_const(cb, mob_id));
        (void)arc_combat_remove_actor(cb, mob_id);
        gs->cb_mob_actor[best_mi] = 0;
        game_combat_maybe_end(gs);
        game_combat_unbind_mob_slot(gs, (size_t)best_mi, mob_id);
        (void)game_apply_kill_xp_and_sync(gs, hm, cb, xpv, mname, 1);
        hm->status_line = gs->status_buf;
        return 1;
    }

    int32_t mhp_s = (mob && mob->hp > 0) ? mob->hp : 0;
    if (mhp_s > INT8_MAX) mhp_s = INT8_MAX;
    gs->mob_hp[best_mi] = (int8_t)mhp_s;
    if (rc == ARC_COMBAT_ENOAP) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Virgil (P2) has too few action points to attack.");
    } else if (rc == ARC_COMBAT_ERANGE) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "%s is out of Virgil's attack range.", mname);
    } else if (rc == ARC_COMBAT_EDENIED) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Virgil (P2) cannot attack right now.");
    } else if (rc != ARC_COMBAT_OK) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "No valid attack on %s.", mname);
    } else if (dealt > 0) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Virgil (P2) hits %s for %d DMG (%s HP: %d/%d).",
                 mname, (int)dealt, mname, mob ? (int)mob->hp : 0, (int)mob->max_hp);
    } else {
        snprintf(gs->status_buf, sizeof gs->status_buf, "Virgil (P2) misses %s.", mname);
    }
    hm->status_line = gs->status_buf;
    return 1;
}

static int game_interact_at_tile_ex(real_map_window_state *st, int target_tx, int target_ty, int max_dist, int as_p2, int drops_only)
{
    if (!st || !st->game_mode) return 0;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;

    /* 1. Direct click on Virgil companion (P2) tile */
    if (!drops_only && !as_p2 && (st->coop || gs->virgil_joined) && max_dist <= 2 &&
        st->rms_vfs.rms.scene.coop.p2x == target_tx &&
        st->rms_vfs.rms.scene.coop.p2y == target_ty) {
        int in_cb = (game_cb(gs) && arc_combat_get_mode(game_cb(gs)) != ARC_COMBAT_MODE_NONE);
        if (hm->p2_hp <= 0) {
            hm->status_line = "Virgil is unconscious - use Heal skill, Minor Healing, or rest to revive.";
            return 1;
        }
        if (in_cb) return 0;
        game_open_virgil_dialogue(gs, &st->hud, hm);
        return 1;
    }

    int p1x = game_p1x(st);
    int p1y = game_p1y(st);
    int use_p2 = (as_p2 && (st->coop || gs->virgil_joined));
    if (as_p2 && !use_p2) return 0;
    if (use_p2 && st->rms_vfs.rms.scene.coop.paused) {
        hm->status_line = "Co-op is paused.";
        return 1;
    }
    if (use_p2 && hm->p2_hp <= 0) {
        hm->status_line = "Virgil (P2) is down and cannot act!";
        return 1;
    }
    int actor_x = use_p2 ? st->rms_vfs.rms.scene.coop.p2x : p1x;
    int actor_y = use_p2 ? st->rms_vfs.rms.scene.coop.p2y : p1y;
    uint8_t *actor_rot = use_p2 ? &st->rms_vfs.rms.p2_rot : &st->rms_vfs.rms.p1_rot;
    int32_t p1_rng = game_p1_attack_range(gs);
    int32_t actor_rng = use_p2 ? game_p2_attack_range(gs) : p1_rng;
    int allow_ranged_self = (use_p2 || (max_dist > 1 && target_tx == p1x && target_ty == p1y));
    int npc_eff_max = (allow_ranged_self && actor_rng > max_dist) ? (int)actor_rng : max_dist;

    /* 2. Search loaded map .mobs around target_tx, target_ty */
    int best_mi = -1;
    int best_score = 10000;
    int best_md = max_dist + 1;
    int64_t best_md2 = INT64_MAX;
    const arc_walk_win *los_ww = game_los_walk_win(st);
    if (!drops_only) {
        for (size_t mi = 0; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
            const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
            if (st->rms_vfs.rms.adapter.skip_mob_active &&
                m->tx == st->rms_vfs.rms.adapter.skip_mob_tx &&
                m->ty == st->rms_vfs.rms.adapter.skip_mob_ty) {
                continue;
            }
            if (m->tx < 0 || m->ty < 0) continue;
            int is_hostile_npc = (m->object_type == ARC_OBJ_TYPE_NPC &&
                                  gs->mob_hp[mi] > 0 &&
                                  (m->dialog_script_id <= 0 || gs->cb_mob_actor[mi] != 0u));
            int is_ground_item = (m->object_type >= ARC_OBJ_TYPE_WEAPON &&
                                  m->object_type <= ARC_OBJ_TYPE_GENERIC);
            if (use_p2 && !is_hostile_npc && !is_ground_item &&
                m->object_type != ARC_OBJ_TYPE_PORTAL && m->object_type != ARC_OBJ_TYPE_SCENERY) {
                continue;
            }
            if (max_dist > 1 && game_is_merchant_stock_container(gs, m)) continue;
            int dx = m->tx - target_tx;
            int dy = m->ty - target_ty;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            int d = (dx > dy) ? dx : dy;
            int eff_limit = is_hostile_npc ? npc_eff_max : max_dist;
            if (d <= eff_limit) {
                if (!use_p2 && is_hostile_npc && max_dist > 1) {
                    int atk_d = game_tile_chebyshev(p1x, p1y, m->tx, m->ty);
                    if (atk_d > p1_rng) continue;
                    if (d > 2 && game_tile_line_blocked(los_ww, p1x, p1y, m->tx, m->ty)) continue;
                }
                int score = d + (gs->mob_looted[mi] ? 100 : 0);
                if (max_dist > 1 && m->object_type == ARC_OBJ_TYPE_NPC &&
                    gs->mob_hp[mi] <= 0 && !gs->mob_looted[mi]) {
                    score += 12;
                }
                if (game_tile_line_blocked(los_ww,
                                           actor_x, actor_y, m->tx, m->ty)) {
                    score += 20;
                }
                int64_t d2 = (int64_t)dx * (int64_t)dx + (int64_t)dy * (int64_t)dy;
                if (score < best_score || (score == best_score && d2 < best_md2)) {
                    best_score = score;
                    best_md    = d;
                    best_md2   = d2;
                    best_mi    = (int)mi;
                }
            }
        }

        int best_mob_alive_npc = (best_mi >= 0 &&
            st->rms_vfs.mob_meta[best_mi].object_type == ARC_OBJ_TYPE_NPC &&
            gs->mob_hp[best_mi] > 0 && best_score < 20);
        if (best_mi >= 0 &&
            game_has_closer_ground_drop(st, target_tx, target_ty, max_dist,
                                        actor_x, actor_y, best_md, best_md2,
                                        best_score, best_mob_alive_npc)) {
            best_mi = -1;
        }
    }
    if (best_mi >= 0) {
        const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[best_mi];
        *actor_rot = (uint8_t)dir_from_step(m->tx - actor_x, m->ty - actor_y, *actor_rot);

        /* Dialog NPC (alive, not currently hostile in combat) */
        if (!use_p2 && m->dialog_script_id > 0 && gs->mob_hp[best_mi] > 0 &&
            gs->cb_mob_actor[best_mi] == 0u) {
            if (game_tile_line_blocked(los_ww,
                                       actor_x, actor_y, m->tx, m->ty)) {
                if (game_try_toggle_adjacent_portal(st, target_tx, target_ty, actor_x, actor_y, actor_rot)) {
                    return 1;
                }
                hm->status_line = "Path is blocked by a wall or closed door.";
                return 1;
            }
            char npc_name[64];
            copy_mob_name_str(gs, m, npc_name, sizeof npc_name, "Townsperson");
            int32_t shop_inv = game_resolve_merchant_inven_source(st, m);
            gs->active_dlg_shop_inven   = shop_inv;
            gs->active_dlg_inven_source = (shop_inv > 0) ? shop_inv : m->inven_source;
            gs->active_dlg_price_mult   = (m->retail_price_mult > 0) ? m->retail_price_mult : 100;
            {
                int max_mhp = game_combat_mob_display_max(gs, (size_t)best_mi, m->proto_num);
                if (max_mhp <= 0) max_mhp = 1;
                int hp_pct = ((int)gs->mob_hp[best_mi] * 100) / max_mhp;
                if (hp_pct < 0) hp_pct = 0;
                if (hp_pct > 100) hp_pct = 100;
                gs->active_dlg_npc_hp_pct = hp_pct;
                gs->active_dlg_npc_ft_pct = 100;
                gs->active_dlg_npc_level  = (m->dialog_script_id == 1040 || shop_inv > 0)
                                                ? 12 : ((max_mhp >= 60) ? (max_mhp / 6) : 5);
                gs->active_dlg_npc_tx     = m->tx;
                gs->active_dlg_npc_ty     = m->ty;
                gs->active_dlg_class_off  = (shop_inv > 0) ? 200 : ((m->proto_num == 1003) ? 250 : 350);
            }
            {
                int pidx = (int)(m->dialog_script_id % 6);
                if (m->dialog_script_id == 1040) pidx = 0;
                else if (m->dialog_script_id == 1140) pidx = 1;
                else if (m->dialog_script_id == 1003) pidx = 3;
                else if (m->dialog_script_id == 1815) pidx = 4;
                gs->skin.merchant_portrait = gs->art_merchant_ports[pidx].px
                                                 ? gs->art_merchant_ports[pidx]
                                                 : gs->art_merchant_port;
            }
            if (m->dialog_script_id != 1324 && !game_npc_has_met(gs, m->dialog_script_id)) {
                int32_t r0 = (m->reaction_base > 0) ? m->reaction_base : 50;
                r0 += (hm->pc_stats[3] - 10) * 2 + hm->pc_skill_ranks[11] * 2;
                if (r0 < 0) r0 = 0;
                if (r0 > 100) r0 = 100;
                gs->dlg_reaction = r0;
            }
            gs->active_dlg_mob_idx = best_mi;
            if (game_open_mob_dialogue(gs, &st->hud, hm, m->dialog_script_id, npc_name)) {
                return 1;
            }
            gs->active_dlg_mob_idx = -1;
        }

        /* Container (ARC_OBJ_TYPE_CONTAINER = 2) or Corpse (ARC_OBJ_TYPE_NPC = 16 with hp <= 0) */
        if (!use_p2 && (m->object_type == ARC_OBJ_TYPE_CONTAINER ||
            (m->object_type == ARC_OBJ_TYPE_NPC && gs->mob_hp[best_mi] <= 0))) {
            if (game_tile_line_blocked(los_ww,
                                       actor_x, actor_y, m->tx, m->ty)) {
                if (game_try_toggle_adjacent_portal(st, target_tx, target_ty, actor_x, actor_y, actor_rot)) {
                    return 1;
                }
                hm->status_line = "Path is blocked by a wall or closed door.";
                return 1;
            }
            if (game_is_merchant_stock_container(gs, m)) {
                hm->status_line = "Locked: this belongs to the shopkeeper.";
                return 1;
            }
            if (game_mob_is_locked(gs, (size_t)best_mi, m)) {
                if (m->key_id > 0 && game_pc_has_key_or_lockpicks(gs, hm, m->key_id, 0)) {
                    gs->mob_unlocked[best_mi] = 1u;
                } else {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Locked (difficulty %d) - use Pick Locks or Unlocking Cantrip.",
                             (int)m->lock_difficulty);
                    hm->status_line = gs->status_buf;
                    return 1;
                }
            }
            if (game_mob_is_trapped(gs, (size_t)best_mi, m)) {
                gs->mob_trap_disarmed[best_mi] = 1u;
                hm->hp = (hm->hp > 10) ? (hm->hp - 10) : 0;
                arc_combat *tcb = game_cb(gs);
                arc_combat_actor *tpc = tcb ? arc_combat_get_actor(tcb, GAME_CB_PC_ID) : NULL;
                if (tpc && !tpc->dead) {
                    tpc->hp = hm->hp;
                    if (tpc->hp <= 0) tpc->dead = 1;
                }
                game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
                if (hm->hp > 0) game_pc_apply_poison(gs, hm, 3u);
                game_spawn_vfx(st, m->tx, m->ty, 1u, 0u);
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Trap triggered! (-10 HP%s, %d/%d)",
                         hm->hp > 0 ? " [POISONED]" : "", hm->hp, hm->max_hp);
                hm->status_line = gs->status_buf;
                if (hm->hp <= 0) {
                    return 1;
                }
            }
            char cname[64];
            copy_mob_name_str(gs, m, cname, sizeof cname,
                              (m->object_type == ARC_OBJ_TYPE_CONTAINER) ? "Chest" : "Remains");
            if (!gs->mob_looted[best_mi]) {
                gs->mob_looted[best_mi] = 1;
                static const char * const k_crash_loot[6] = {
                    "Preston Radcliffe's Passport",
                    "Broken Flintlock Pistol",
                    "Molochean Hand Amulet",
                    "Kathorn Crystal",
                    "Electrolyte Solution",
                    "Dwarven Ore"
                };
                /* ARC-01: fresh instances for every loot entry (ownership is
                 * uid-based; the loot holder is the take-transfer's source). */
                game_items_clear_holder(gs, gs->inv_loot_h, gs->loot_uids, GAME_LOOT_CAP);
                /* gate-3 finding 1: remember WHICH object's loot is open, so a
                 * scripted transfer can only ever pull from this exact source */
                gs->inv_loot_src_aid = gs->mob_orig_aid[best_mi];
                int gold_found = 12 + (best_mi % 25);
                size_t lcnt = 0;
                if (m->dialog_script_id == 1382) {
                    /* gate-2 finding 1: spawn FIRST, record the loot entry
                     * only for a real instance (uid != 0) — never uid 0. */
                    uint32_t uid = game_item_spawn(gs, GAME_ITEMS_LOOT,
                                                    GAME_PRO_LOOT_BASE - 1);
                    if (uid != 0) {
                        snprintf(gs->loot_bufs[lcnt], sizeof gs->loot_bufs[0], "%s", k_crash_loot[0]);
                        hm->loot_items[lcnt] = gs->loot_bufs[lcnt];
                        gs->loot_uids[lcnt] = uid;
                        lcnt++;
                    }
                }
                if (m->inven_source > 0 && gs->invensources.count > 0) {
                    const arc_invensource_def *ldef =
                        arc_invensource_find(&gs->invensources, m->inven_source);
                    if (ldef) {
                        arc_inv_rng lrng;
                        arc_inv_rng_seed(&lrng,
                                         (uint32_t)((uint32_t)m->inven_source * 2654435761u) ^
                                         (uint32_t)((uint32_t)best_mi * 2246822519u + 1u));
                        int32_t rg = arc_invensource_roll_gold(ldef, &lrng);
                        if (rg > 0) gold_found = rg;
                        size_t start_n = lcnt;
                        for (int pass = 0; pass < 2 && lcnt == start_n; pass++) {
                            for (size_t ii = 0; ii < ldef->item_count && lcnt < 4; ii++) {
                                const arc_invensource_item *it = &ldef->items[ii];
                                if (pass == 0 && arc_inv_rng_range(&lrng, 1, 100) > it->chance) {
                                    continue;
                                }
                                uint32_t uid = game_item_spawn(
                                    gs, GAME_ITEMS_LOOT,
                                    it->proto_id > 0 ? it->proto_id
                                                     : GAME_PRO_LOOT_BASE - 100 - (int32_t)ii);
                                if (uid == 0) continue;   /* no instance: skip */
                                if (gs->item_mes && arc_mes_lookup(gs->item_mes, it->desc_enum) != NULL) {
                                    copy_mes_str(gs->item_mes, it->desc_enum,
                                                 gs->loot_bufs[lcnt], sizeof gs->loot_bufs[0],
                                                 "Salvaged Supply");
                                } else {
                                    copy_obj_name_str(gs, it->desc_enum,
                                                      gs->loot_bufs[lcnt], sizeof gs->loot_bufs[0],
                                                      "Salvaged Supply");
                                }
                                hm->loot_items[lcnt] = gs->loot_bufs[lcnt];
                                gs->loot_uids[lcnt] = uid;
                                lcnt++;
                            }
                        }
                    }
                }
                if (lcnt == 0 || (lcnt == 1 && m->dialog_script_id == 1382)) {
                    if (lcnt == 0) {
                        uint32_t uid = game_item_spawn(gs, GAME_ITEMS_LOOT,
                                                       GAME_PRO_LOOT_BASE - 20 - (best_mi % 6));
                        if (uid != 0) {
                            snprintf(gs->loot_bufs[lcnt], sizeof gs->loot_bufs[0], "%s",
                                     k_crash_loot[best_mi % 6]);
                            hm->loot_items[lcnt] = gs->loot_bufs[lcnt];
                            gs->loot_uids[lcnt] = uid;
                            lcnt++;
                        }
                    }
                    uint32_t suid = game_item_spawn(gs, GAME_ITEMS_LOOT,
                                                    GAME_PRO_LOOT_BASE - 30);
                    if (suid != 0) {
                        snprintf(gs->loot_bufs[lcnt], sizeof gs->loot_bufs[0], "Healing Salve");
                        hm->loot_items[lcnt] = gs->loot_bufs[lcnt];
                        gs->loot_uids[lcnt] = suid;
                        lcnt++;
                    }
                }
                hm->pc_gold += gold_found;
                snprintf(gs->loot_title_buf, sizeof gs->loot_title_buf, "%s", cname);
                hm->loot_title  = gs->loot_title_buf;
                hm->loot_count  = lcnt;
                hm->loot_cursor = 0;
                hm->loot_open   = 1;
                game_trigger_player_oneshot(st, 1u, ARC_ANIM_USE, 0u);
                /* ARC-01 review P1: remember the script-visible id of the
                 * opened object so transfer_item can verify its src. */
                gs->inv_loot_src_id = m->dialog_script_id;
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Opened %s (+%d Gold): Press ENTER/A or Click to take items.", cname, gold_found);
                hm->status_line = gs->status_buf;
            } else {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Searched %s: Empty.", cname);
                hm->status_line = gs->status_buf;
            }
            return 1;
        }

        /* Ground items (ARC_OBJ_TYPE_WEAPON = 5 .. ARC_OBJ_TYPE_GENERIC = 14) */
        if (m->object_type >= ARC_OBJ_TYPE_WEAPON && m->object_type <= ARC_OBJ_TYPE_GENERIC) {
            if (!gs->mob_looted[best_mi]) {
                char iname[64];
                copy_mob_name_str(gs, m, iname, sizeof iname, "Salvaged Zephyr Gear");
                if (m->object_type == ARC_OBJ_TYPE_GOLD) {
                    int gold_amt = 25 + (best_mi % 40);
                    hm->pc_gold += gold_amt;
                    gs->mob_looted[best_mi] = 1;
                    game_trigger_player_oneshot(st, use_p2 ? 2u : 1u, ARC_ANIM_KNEEL, 0u);
                    st->rms_vfs.mob_objs[best_mi].tx = -9999;
                    st->rms_vfs.mob_objs[best_mi].ty = -9999;
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             use_p2 ? "Virgil (P2) picked up %d Gold Coins." :
                                      "Picked up %d Gold Coins.", gold_amt);
                } else if (hm->inv_count < GAME_INV_CAP) {
                    /* ARC-01 (audit #7 / gate finding 2): the ground object is
                     * only consumed when the item INSTANCE actually entered
                     * the pack — spawn failure leaves it untouched, too. */
                    uint32_t uid = game_item_spawn(gs, GAME_ITEMS_PC,
                                                   GAME_PRO_GROUND_BASE - (int32_t)(best_mi % 128));
                    if (uid != 0) {
                        game_inv_view_add(gs, hm, iname, uid);
                        gs->mob_looted[best_mi] = 1;
                        game_trigger_player_oneshot(st, use_p2 ? 2u : 1u, ARC_ANIM_KNEEL, 0u);
                        st->rms_vfs.mob_objs[best_mi].tx = -9999;
                        st->rms_vfs.mob_objs[best_mi].ty = -9999;
                        snprintf(gs->status_buf, sizeof gs->status_buf,
                                 use_p2 ? "Virgil (P2) picked up %s." :
                                          "Picked up %s -> added to Inventory (press I).", iname);
                    } else {
                        snprintf(gs->status_buf, sizeof gs->status_buf,
                                 "Cannot pick up %s - it stays on the ground.", iname);
                    }
                } else {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Pack is full - %s stays on the ground.", iname);
                }
                hm->status_line = gs->status_buf;
                return 1;
            }
        }

        /* Portal / Door (ARC_OBJ_TYPE_PORTAL = 1) */
        if (m->object_type == ARC_OBJ_TYPE_PORTAL) {
            if (game_mob_is_locked(gs, (size_t)best_mi, m)) {
                if (m->key_id > 0 && game_pc_has_key_or_lockpicks(gs, hm, m->key_id, 0)) {
                    gs->mob_unlocked[best_mi] = 1u;
                } else {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Locked (difficulty %d) - use Pick Locks or Unlocking Cantrip.",
                             (int)m->lock_difficulty);
                    hm->status_line = gs->status_buf;
                    return 1;
                }
            }
            arc_walk_win *ww = game_walk_win(st);
            int opened = ww ? arc_walk_win_toggle_door(ww, m->tx, m->ty) : 1;
            hm->status_line = (opened == 0) ? "Closed doorway." : "Opened doorway.";
            game_trigger_player_oneshot(st, use_p2 ? 2u : 1u, ARC_ANIM_USE, 0u);
            game_sfx_fire(gs, ARC_SFX_DOOR, 0);   /* ARC-15: SFX on the mixer */
            return 1;
        }

        if (!use_p2 && m->object_type == ARC_OBJ_TYPE_TRAP &&
            game_mob_is_trapped(gs, (size_t)best_mi, m)) {
            gs->mob_trap_disarmed[best_mi] = 1u;
            hm->hp = (hm->hp > 10) ? (hm->hp - 10) : 0;
            arc_combat *tcb = game_cb(gs);
            arc_combat_actor *tpc = tcb ? arc_combat_get_actor(tcb, GAME_CB_PC_ID) : NULL;
            if (tpc && !tpc->dead) {
                tpc->hp = hm->hp;
                if (tpc->hp <= 0) tpc->dead = 1;
            }
            game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
            if (hm->hp > 0) game_pc_apply_poison(gs, hm, 3u);
            game_spawn_vfx(st, m->tx, m->ty, 1u, 0u);
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Trap triggered! (-10 HP%s, %d/%d)",
                     hm->hp > 0 ? " [POISONED]" : "", hm->hp, hm->max_hp);
            hm->status_line = gs->status_buf;
            return 1;
        }

        /* Hostile critter / monster (ARC_OBJ_TYPE_NPC = 16, alive).
         * ARC-03 (audit #3): the whole exchange — initiative, AP gating,
         * to-hit roll, damage vs DR, counter damage, death, XP — is resolved
         * by the arc_combat engine on registered actors (PC/P2/mob). */
        if (use_p2 && m->object_type == ARC_OBJ_TYPE_NPC && gs->mob_hp[best_mi] > 0) {
            return game_p2_attack_mob(st, best_mi, m);
        }
        if (!use_p2 && m->object_type == ARC_OBJ_TYPE_NPC && gs->mob_hp[best_mi] > 0) {
            const arc_walk_win *cb_ww = game_los_walk_win(st);
            if (!game_actor_in_attack_range(cb_ww, p1x, p1y, m->tx, m->ty, p1_rng)) {
                if (game_tile_line_blocked(cb_ww, p1x, p1y, m->tx, m->ty)) {
                    if (game_try_toggle_adjacent_portal(st, target_tx, target_ty, p1x, p1y, actor_rot)) {
                        return 1;
                    }
                    hm->status_line = "Path is blocked by a wall or closed door.";
                    return 1;
                }
                char oos_name[64];
                copy_mob_name_str(gs, m, oos_name, sizeof oos_name, "Kite Scout");
                int atk_dist = game_tile_chebyshev(p1x, p1y, m->tx, m->ty);
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "%s is out of attack range (%d tiles, weapon range %d).",
                         oos_name, atk_dist, (int)p1_rng);
                hm->status_line = gs->status_buf;
                return 1;
            }
            char mname[64];
            copy_mob_name_str(gs, m, mname, sizeof mname, "Kite Scout");
            arc_combat *cb = game_cb(gs);
            game_combat_sync_pc(gs, hm);
            game_combat_sync_p2(gs, hm);
            uint32_t mob_id = game_combat_mob_actor(gs, (size_t)best_mi, m, mname);
            if (mob_id == 0) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "%s cannot be fought right now.", mname);
                hm->status_line = gs->status_buf;
                return 1;
            }
            game_combat_sync_positions(st);
            /* Interaction baseline BEFORE the initiative round: PC damage
             * taken during it must surface in `taken` (gate round 13). */
            arc_combat_actor *pc0 = arc_combat_get_actor(cb, GAME_CB_PC_ID);
            int32_t pc_hp0 = pc0 ? pc0->hp : 0;
            int tb = hm->combat_tb;
            /* fire the combat-BEGIN lifecycle exactly once per engagement:
             * repeated interactions inside a running fight must not re-send
             * SAP_START_COMBAT/SAP_ENTER_COMBAT (and their script effects);
             * mobs joining a RUNNING fight get theirs per-binding inside
             * game_combat_bind_mob_scripts (mode is still the old one here) */
            int was_in_combat = (arc_combat_get_mode(cb) != ARC_COMBAT_MODE_NONE);
            /* ARC-07 (audit #1 part 3): populate the actor attachment points
             * the engine owns — bind the engaged mobs' scripts (pins the
             * cache entries), send SAP_FIRST_HEARTBEAT once per binding,
             * then SAP_START_COMBAT and SAP_ENTER_COMBAT. The reactive
             * points (Hit/Miss/Crit/CritterHits/TakingDamage/Dying) flow
             * through arc_combat's on_hook into the same bindings. */
            game_combat_bind_mob_scripts(gs);
            /* gate r6: a freshly bound script's FIRST_HEARTBEAT runs BEFORE
             * the mode is set — if it destroyed the interaction target
             * (game_vm_act_destroy -> maybe_end returns early, mode still
             * NONE), the engagement must NOT start against the removed
             * actor. Fail closed: the interaction is consumed with a status
             * line, no RT/TB activation, no swing at a ghost.             */
            if (!gs->cb_mob_actor[best_mi]) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "%s was destroyed before the fight began.", mname);
                hm->status_line = gs->status_buf;
                return 1;
            }
            (void)arc_combat_set_mode(cb, tb ? ARC_COMBAT_MODE_TB
                                             : ARC_COMBAT_MODE_RT);
            if (tb && arc_combat_current_actor(cb) == 0) {
                (void)arc_combat_tb_start(cb);
            }
            if (!was_in_combat) {
                arc_campaign_on_combat_begin(&gs->camp, tb);
            }
            /* a SAP_FIRST_HEARTBEAT script (fired during binding, mode still
             * NONE) may have destroyed the last opponent before the mode was
             * set — maybe_end is idempotent and ends the now-empty fight so
             * no opponent-less combat stays active (gate P2)             */
            game_combat_maybe_end(gs);
            /* re-validate AFTER every script dispatch: SAP_START/ENTER or a
             * heartbeat may have destroyed the interaction target (or ended
             * the whole fight) — this interaction must not swing at the
             * removed actor; it is consumed with a status line (gate P2)  */
            if (!gs->cb_mob_actor[best_mi] ||
                arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "%s was destroyed before the exchange.", mname);
                hm->status_line = gs->status_buf;
                return 1;
            }
            gs->p1_combat_stance = 1u;
            if (st->coop || gs->virgil_joined) gs->p2_combat_stance = 1u;
            game_sync_player_weapon_art(st, 1u);
            if (st->coop || gs->virgil_joined) game_sync_player_weapon_art(st, 2u);
            if (!tb) {
                /* Deterministic RT cadence: every interaction advances the
                 * sim clock so AP spent on earlier attacks has recharged. */
                gs->cb_sim_ms += 600;
                (void)arc_combat_rt_tick(cb, gs->cb_sim_ms);
                /* ARC-07: one SAP_HEARTBEAT per crossed second of campaign
                 * clock (deterministic cadence — never a wall clock). */
                if (gs->cb_sim_ms / 1000u > (gs->cb_sim_ms - 600u) / 1000u) {
                    arc_campaign_on_heartbeat(&gs->camp, 0);
                }
                /* gate r8: same revalidation as the TB branch below — the
                 * heartbeat (or a reactive rt_tick on_hook SAP above) may
                 * have destroyed the target / ended the fight; consume the
                 * interaction instead of swinging at a ghost.             */
                if (!gs->cb_mob_actor[best_mi] ||
                    arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "%s was destroyed before the exchange.", mname);
                    hm->status_line = gs->status_buf;
                    return 1;
                }
            } else {
                /* ARC-07 (gate r2): TB heartbeat cadence — turn-based mode
                 * has no sim clock; every TB interaction is one round-ish
                 * beat, so bound scripts get their REGULAR SAP_HEARTBEAT
                 * here too (FIRST already fired at bind time). */
                arc_campaign_on_heartbeat(&gs->camp, 0);
                /* gate r23: the heartbeat may Destroy the target and end
                 * the fight — re-validate BEFORE any turn processing, the
                 * interaction is consumed instead of swinging at a ghost */
                if (!gs->cb_mob_actor[best_mi] ||
                    arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "%s was destroyed before the exchange.", mname);
                    hm->status_line = gs->status_buf;
                    return 1;
                }
                /* TB initiative (§4): faster combatants act first — run NPC
                 * turns (mob attacks PC, Virgil attacks the mob) until the
                 * turn ownership reaches a player. Other engaged actors
                 * yield their turn so a foreign actor can never wedge the
                 * round (gate finding 1). */
                for (int guard = 0;
                     guard < 16 && arc_combat_current_actor(cb) != GAME_CB_PC_ID;
                     guard++) {
                    uint32_t cur = arc_combat_current_actor(cb);
                    if (cur == mob_id) {
                        int32_t mob_rng = game_mob_attack_range(gs, m);
                        if (game_actor_in_attack_range(cb_ww, m->tx, m->ty,
                                                       p1x, p1y, mob_rng)) {
                            /* ARC-21: a stored fate point makes the next enemy
                             * swing at the PC critically fail — no attack is
                             * committed at all; the turn just passes. */
                            if (gs->hm_ref &&
                                arc_mt_fate_take(&gs->hm_ref->fate_pending,
                                                 ARC_MT_FATE_CRITFAIL_INCOMING)) {
                                gs->hm_ref->status_line =
                                    "Fate: the enemy blow critically failed.";
                            } else {
                                arc_combat_actor *cur_pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
                                int32_t pre_hp = cur_pc ? cur_pc->hp : 0;
                                if (st->clk.source == arc_time_monotonic_ms) {
                                    st->game.mob_anim[best_mi].rot = (uint8_t)dir_from_step(
                                        p1x - m->tx, p1y - m->ty, st->game.mob_anim[best_mi].rot);
                                    game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_ATTACK, 0u);
                                }
                                int m_ok = (arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, mob_id, GAME_CB_PC_ID, 0) == ARC_COMBAT_OK);
                                if (m_ok && mob_rng > 1) {
                                    game_spawn_projectile(st, m->tx, m->ty, p1x, p1y, game_mob_proj_kind(gs, m));
                                }
                                if (m_ok && cur_pc && cur_pc->hp < pre_hp) {
                                    game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
                                    game_spawn_vfx(st, p1x, p1y, 1u, 0u);
                                }
                            }
                        }
                        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_AI, cur);
                    } else if (cur == GAME_CB_P2_ID) {
                        if (game_p2_is_human(st)) {
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Player 2's turn! (Attack, Heal, or Y to End Turn)");
                            hm->status_line = gs->status_buf;
                            break;
                        }
                        int p2x = st->rms_vfs.rms.scene.coop.p2x;
                        int p2y = st->rms_vfs.rms.scene.coop.p2y;
                        int32_t p2_rng = game_p2_attack_range(gs);
                        if (game_actor_in_attack_range(cb_ww, p2x, p2y, m->tx, m->ty, p2_rng)) {
                            arc_combat_actor *ma_p2 = arc_combat_get_actor(cb, mob_id);
                            int32_t pre_mhp = ma_p2 ? ma_p2->hp : 0;
                            st->rms_vfs.rms.p2_rot = (uint8_t)dir_from_step(
                                m->tx - p2x, m->ty - p2y, st->rms_vfs.rms.p2_rot);
                            if (arc_combat_attack(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID, mob_id, 0) == ARC_COMBAT_OK) {
                                if (p2_rng > 1) game_spawn_projectile(st, p2x, p2y, m->tx, m->ty, game_aid_proj_kind(st->rms_vfs.rms.p2_base_aid));
                                uint8_t p2_atk = ((st->rms_vfs.rms.p2_base_aid & 0xFu) < 2u && gs->p2_atk_alt)
                                    ? ARC_ANIM_ATTACK2 : ARC_ANIM_ATTACK;
                                gs->p2_atk_alt ^= 1u;
                                game_trigger_player_oneshot(st, 2u, p2_atk, 0u);
                                if (ma_p2 && ma_p2->hp < pre_mhp && !arc_combat_is_dead(cb, mob_id)) {
                                    game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_RECOIL, 0u);
                                    game_spawn_vfx(st, m->tx, m->ty, 1u, 0u);
                                }
                            }
                        }
                        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_P2, cur);
                    } else if (cur != 0) {
                        /* Other engaged foes keep fighting on their turn
                         * (gate round 8: switching targets must not pacify
                         * them) — they strike the PC, then end the turn. */
                        size_t mn = st->rms_vfs.mob_count;
                        if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
                        size_t oi = 0;
                        while (oi < mn && gs->cb_mob_actor[oi] != cur) oi++;
                        if (oi < mn) {
                            const arc_map_mob_meta *om = &st->rms_vfs.mob_meta[oi];
                            int32_t orng = game_mob_attack_range(gs, om);
                            if (game_actor_in_attack_range(cb_ww, om->tx, om->ty, p1x, p1y, orng) &&
                                arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, cur,
                                                  GAME_CB_PC_ID, 0) == ARC_COMBAT_OK &&
                                orng > 1) {
                                game_spawn_projectile(st, om->tx, om->ty, p1x, p1y,
                                                      game_mob_proj_kind(gs, om));
                            }
                        }
                        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_AI, cur);
                    } else {
                        break;
                    }
                }
                if (arc_combat_is_dead(cb, mob_id)) {
                    /* Virgil ended the fight during the initiative round:
                     * full death processing — corpse, XP ladder, pool sync
                     * (gate finding 2: no stale positive mob_hp, no dead
                     * target for the PC swing). */
                    gs->mob_hp[best_mi] = 0;
                    game_start_mob_death(st, (size_t)best_mi, 0);
                    /* Kill XP FIRST, while the actor is still active (gate
                     * round 5: a removed actor is invisible to kill_xp). */
                    int xpv = game_critter_xp_gain(gs, arc_combat_get_actor_const(cb, mob_id));
                    /* Free the arena slot (gate round 4): corpse state lives
                     * in mob_hp/corpse art, a dead actor must not wedge the
                     * bounded 32-actor arena against new foes. */
                    (void)arc_combat_remove_actor(cb, mob_id);
                    gs->cb_mob_actor[best_mi] = 0;
                    /* ARC-07 gate r4 order: END/EXIT SAPs fire while the
                     * dying actor's binding still exists; the slot unbind
                     * (pin release + binding drop) follows — a no-op when
                     * maybe_end already dissolved all bindings. */
                    game_combat_maybe_end(gs);
                    game_combat_unbind_mob_slot(gs, (size_t)best_mi, (uint32_t)mob_id);
                    (void)game_apply_kill_xp_and_sync(gs, hm, cb, xpv, mname, 1);
                    hm->status_line = gs->status_buf;
                    return 1;
                }
                if (arc_combat_current_actor(cb) == GAME_CB_P2_ID) {
                    const arc_combat_actor *pc = arc_combat_get_actor_const(cb, GAME_CB_PC_ID);
                    const arc_combat_actor *p2 = arc_combat_get_actor_const(cb, GAME_CB_P2_ID);
                    if (pc) {
                        hm->hp = pc->hp > 0 ? pc->hp : 0;
                        hm->fatigue = pc->fatigue > 0 ? pc->fatigue : 0;
                        hm->ap = pc->ap;
                        hm->max_ap = pc->max_ap;
                        if (pc->hp < pc_hp0) {
                            (void)arc_mt_break_concentration(cb, &gs->camp.mt_state, GAME_CB_PC_ID);
                            game_sync_maintained_hud(gs, hm);
                        }
                    }
                    if (p2) hm->p2_hp = p2->hp > 0 ? p2->hp : 0;
                    for (size_t mi = 0; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
                        uint32_t mid = gs->cb_mob_actor[mi];
                        if (!mid) continue;
                        const arc_combat_actor *ma = arc_combat_get_actor_const(cb, mid);
                        if (ma) {
                            int32_t mhp_s = ma->hp > 0 ? ma->hp : 0;
                            if (mhp_s > INT8_MAX) mhp_s = INT8_MAX;
                            gs->mob_hp[mi] = (int8_t)mhp_s;
                        }
                    }
                    return 1;
                }
            }
            /* gate r23 (RT path): the RT heartbeat above may have Destroyed
             * the target / ended the fight — one final re-validation before
             * the shared swing resolution, mirroring the TB branch guard  */
            if (!gs->cb_mob_actor[best_mi] ||
                arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "%s was destroyed before the exchange.", mname);
                hm->status_line = gs->status_buf;
                return 1;
            }
            arc_combat_actor *pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
            arc_combat_actor *mob = arc_combat_get_actor(cb, mob_id);
            arc_combat_actor *p2s = arc_combat_get_actor(cb, GAME_CB_P2_ID);
            /* `pc_hp0` was captured before the initiative round (above). */
            int32_t mob_hp0 = mob ? mob->hp : 0;
            game_combat_sync_positions(st);
            arc_map_gameplay_fields p1_wgf;
            int has_p1_wep = game_p1_weapon_fields(gs, &p1_wgf);
            int p1_wclass = has_p1_wep ? game_classify_weapon(&p1_wgf) : GAME_WCLASS_MELEE;
            int p1_needs_ammo = (has_p1_wep && p1_wgf.object_type == ARC_OBJ_TYPE_WEAPON &&
                                 p1_wgf.weapon_range > 1 &&
                                 (p1_wclass == GAME_WCLASS_BOW || p1_wclass == GAME_WCLASS_FIREARM ||
                                  p1_wgf.weapon_ammo_type > 0 || p1_wgf.weapon_ammo_consumption > 0));
            int32_t p1_ammo_need = (has_p1_wep && p1_wgf.weapon_ammo_consumption > 0)
                                       ? p1_wgf.weapon_ammo_consumption : 1;
            int32_t p1_ammo_type = (has_p1_wep && p1_wgf.weapon_ammo_type > 0)
                                       ? p1_wgf.weapon_ammo_type
                                       : ((p1_wclass == GAME_WCLASS_FIREARM) ? 2 : 1);
            int rc = (!p1_needs_ammo ||
                      game_find_or_consume_ammo(gs, hm, p1_ammo_type, p1_ammo_need, 0, NULL))
                         ? arc_combat_attack(cb, ARC_COMBAT_CTRL_P1, GAME_CB_PC_ID, mob_id, 0)
                         : ARC_COMBAT_ENOAMMO;
            /* gate round 5: the swing sound only fires for an accepted
             * attack — a refused swing (rc != OK) must stay silent, exactly
             * like the damage share below shows 0. */
            if (rc == ARC_COMBAT_OK) {
                gs->p1_prowling = 0u;
                uint8_t atk_anim = ((st->rms_vfs.rms.p1_base_aid & 0xFu) < 2u && gs->p1_atk_alt)
                    ? ARC_ANIM_ATTACK2 : ARC_ANIM_ATTACK;
                gs->p1_atk_alt ^= 1u;
                game_trigger_player_oneshot(st, 1u, atk_anim, 0u);
                game_sfx_fire(gs, ARC_SFX_ATTACK, mob_id);      /* ARC-15 */
                if (p1_rng > 1) game_spawn_projectile(st, p1x, p1y, m->tx, m->ty, game_p1_proj_kind(p1_wclass));
                if (p1_needs_ammo) {
                    (void)game_find_or_consume_ammo(gs, hm, p1_ammo_type, p1_ammo_need, 1, NULL);
                }
                if (pc && gs->eq_weapon_uid != 0 && gs->eq_weapon_max_hp > 0) {
                    gs->eq_weapon_hp = pc->weapon_hp;
                }
            }
            /* PC damage share, captured BEFORE the enemy phase so Virgil's
             * and other foes' swings are not attributed to the PC swing
             * (gate round 11 P2) — a refused attack shows 0, not a hit. */
            int32_t dealt = (rc == ARC_COMBAT_OK && mob) ? mob_hp0 - mob->hp : 0;
            if (dealt < 0) dealt = 0;
            /* ARC-21 (hook r5): a stored fate point makes the next LANDED
             * PC hit a guaranteed critical — but only while the target is
             * still standing after the first hit. The extra unresistable
             * engine swing (same ARC-03 path, no phantom damage) consumes
             * the bit ONLY when the engine accepted it (rc OK) — a corpse
             * or a refused swing keeps the bonus stored. */
            if (dealt > 0 && mob && mob->hp > 0 && gs->hm_ref &&
                ((gs->hm_ref->fate_pending >>
                  (uint32_t)ARC_MT_FATE_CRIT_ATTACK) & 1u)) {
                if (arc_combat_attack(cb, ARC_COMBAT_CTRL_P1, GAME_CB_PC_ID,
                                      mob_id, 1) == ARC_COMBAT_OK) {
                    (void)arc_mt_fate_take(&gs->hm_ref->fate_pending,
                                           ARC_MT_FATE_CRIT_ATTACK);
                    if (pc && gs->eq_weapon_uid != 0 && gs->eq_weapon_max_hp > 0) {
                        gs->eq_weapon_hp = pc->weapon_hp;
                    }
                }
            }
            if (dealt > 0) {
                int32_t disp_dealt = (mob && mob_hp0 > mob->hp) ? (mob_hp0 - mob->hp) : dealt;
                char dtxt[24];
                snprintf(dtxt, sizeof dtxt, "-%d", (int)disp_dealt);
                game_spawn_float_text(st, m->tx, m->ty, dtxt, 0xFFFFE066u);
                game_sfx_fire(gs, ARC_SFX_HIT, dealt); /* ARC-15 */
                if (mob && !arc_combat_is_dead(cb, mob_id)) {
                    game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_RECOIL, 0u);
                }
                game_spawn_vfx(st, m->tx, m->ty, 1u, 0u);
            } else if (rc == ARC_COMBAT_OK) {
                game_spawn_float_text(st, m->tx, m->ty, "MISS", 0xFFB8B8B8u);
            }
            if (!tb) {
                /* RT enemy cadence runs regardless of the PC attack result
                 * (gate round 10): the sim clock already advanced — enemies
                 * never pause because the PC swing was refused. */
                if (!arc_combat_is_dead(cb, mob_id)) {
                    int32_t mhp_p2 = mob ? mob->hp : 0;
                    int p2x = st->rms_vfs.rms.scene.coop.p2x;
                    int p2y = st->rms_vfs.rms.scene.coop.p2y;
                    int32_t p2_rng = game_p2_attack_range(gs);
                    if (game_actor_in_attack_range(cb_ww, p2x, p2y, m->tx, m->ty, p2_rng)) {
                        st->rms_vfs.rms.p2_rot = (uint8_t)dir_from_step(
                            m->tx - p2x, m->ty - p2y, st->rms_vfs.rms.p2_rot);
                        if (arc_combat_attack(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID,
                                              mob_id, 0) == ARC_COMBAT_OK) {
                            if (p2_rng > 1) game_spawn_projectile(st, p2x, p2y, m->tx, m->ty, game_aid_proj_kind(st->rms_vfs.rms.p2_base_aid));
                            uint8_t p2_atk = ((st->rms_vfs.rms.p2_base_aid & 0xFu) < 2u && gs->p2_atk_alt)
                                ? ARC_ANIM_ATTACK2 : ARC_ANIM_ATTACK;
                            gs->p2_atk_alt ^= 1u;
                            game_trigger_player_oneshot(st, 2u, p2_atk, 0u);
                            if (mob && mob->hp < mhp_p2 && !arc_combat_is_dead(cb, mob_id)) {
                                game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_RECOIL, 0u);
                                game_spawn_vfx(st, m->tx, m->ty, 1u, 0u);
                            }
                        }
                    }
                    if (!arc_combat_is_dead(cb, mob_id)) {
                        int32_t pre_pc_hp = pc ? pc->hp : 0;
                        int32_t mob_rng = game_mob_attack_range(gs, m);
                        if (game_actor_in_attack_range(cb_ww, m->tx, m->ty, p1x, p1y, mob_rng)) {
                            if (st->clk.source == arc_time_monotonic_ms) {
                                st->game.mob_anim[best_mi].rot = (uint8_t)dir_from_step(
                                    p1x - m->tx, p1y - m->ty, st->game.mob_anim[best_mi].rot);
                                game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_ATTACK, 0u);
                            }
                            int m_ok = (arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, mob_id,
                                                          GAME_CB_PC_ID, 0) == ARC_COMBAT_OK);
                            if (m_ok && mob_rng > 1) {
                                game_spawn_projectile(st, m->tx, m->ty, p1x, p1y, game_mob_proj_kind(gs, m));
                            }
                            if (m_ok && pc && pc->hp < pre_pc_hp) {
                                char ptxt[24];
                                snprintf(ptxt, sizeof ptxt, "-%d", (int)(pre_pc_hp - pc->hp));
                                game_spawn_float_text(st, p1x, p1y, ptxt, 0xFFFF5858u);
                                game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
                                game_spawn_vfx(st, p1x, p1y, 1u, 0u);
                            }
                        }
                    }
                }
                /* Every OTHER engaged foe counters in RT cadence, too
                 * (gate round 9: switching targets must not pacify anyone
                 * or farmable-free a live enemy). */
                for (uint32_t ai = 0; ai < ARC_COMBAT_MAX_ACTORS; ai++) {
                    arc_combat_actor *oa = &cb->actors[ai];
                    if (!oa->active || oa->dead || oa->id == mob_id ||
                        oa->id < GAME_CB_MOB_BASE) {
                        continue;
                    }
                    size_t mn = st->rms_vfs.mob_count;
                    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
                    size_t oi = 0;
                    while (oi < mn && gs->cb_mob_actor[oi] != oa->id) oi++;
                    if (oi < mn) {
                        const arc_map_mob_meta *om = &st->rms_vfs.mob_meta[oi];
                        int32_t orng = game_mob_attack_range(gs, om);
                        if (game_actor_in_attack_range(cb_ww, om->tx, om->ty, p1x, p1y, orng) &&
                            arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, oa->id,
                                              GAME_CB_PC_ID, 0) == ARC_COMBAT_OK &&
                            orng > 1) {
                            game_spawn_projectile(st, om->tx, om->ty, p1x, p1y,
                                                  game_mob_proj_kind(gs, om));
                        }
                    }
                }
            }
            if ((rc != ARC_COMBAT_OK || !pc || !mob) &&
                !arc_combat_is_dead(cb, mob_id)) {
                /* Every early exit writes the engine-resolved state back
                 * (gate finding 3): initiative/counter damage already applied
                 * this interaction must survive the next sync. AP lack
                 * prevented the attack — nothing was rolled or subtracted. */
                if (pc) {
                    hm->hp = pc->hp > 0 ? pc->hp : 0;
                    hm->fatigue = pc->fatigue > 0 ? pc->fatigue : 0;
                    hm->ap = pc->ap;
                    hm->max_ap = pc->max_ap;
                }
                if (mob) {
                    gs->mob_hp[best_mi] = (int8_t)(mob->hp > 0 ? mob->hp : 0);
                }
                if (p2s && p2s->hp > 0) hm->p2_hp = p2s->hp;
                if (rc == ARC_COMBAT_ENOAP) {
                    int need_ap = (pc && pc->attack_cost_ap > 0) ? (int)pc->attack_cost_ap : 4;
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Not enough action points (%d AP left, attack costs %d)"
                             " - press T to end the turn.", hm->ap, need_ap);
                } else if (rc == ARC_COMBAT_ENOAMMO) {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Out of ammunition - equip or buy more ammo!");
                } else if (rc == ARC_COMBAT_EDENIED) {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Not your turn yet - %s holds the initiative.", mname);
                } else if (rc == ARC_COMBAT_ERANGE) {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "%s is out of attack range.", mname);
                } else {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "No valid attack on %s.", mname);
                }
                hm->status_line = gs->status_buf;
                return 1;
            }
            /* `dealt` was captured right after the PC swing (above). */
            if (tb) {
                /* NPCs take their turns until the next player turn. */
                (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_P1, GAME_CB_PC_ID);
                for (int guard = 0;
                     guard < 16 && arc_combat_current_actor(cb) != GAME_CB_PC_ID;
                     guard++) {
                    uint32_t cur = arc_combat_current_actor(cb);
                    if (cur == mob_id) {
                        int32_t mob_rng = game_mob_attack_range(gs, m);
                        if (game_actor_in_attack_range(cb_ww, m->tx, m->ty, p1x, p1y, mob_rng)) {
                            /* ARC-21: a stored fate point makes the next enemy
                             * swing at the PC critically fail — no attack is
                             * committed at all; the turn just passes. */
                            if (gs->hm_ref &&
                                arc_mt_fate_take(&gs->hm_ref->fate_pending,
                                                 ARC_MT_FATE_CRITFAIL_INCOMING)) {
                                gs->hm_ref->status_line =
                                    "Fate: the enemy blow critically failed.";
                            } else {
                                int32_t pre_pc_hp = pc ? pc->hp : 0;
                                if (st->clk.source == arc_time_monotonic_ms) {
                                    st->game.mob_anim[best_mi].rot = (uint8_t)dir_from_step(
                                        p1x - m->tx, p1y - m->ty, st->game.mob_anim[best_mi].rot);
                                    game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_ATTACK, 0u);
                                }
                                int m_ok = (arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, mob_id,
                                                              GAME_CB_PC_ID, 0) == ARC_COMBAT_OK);
                                if (m_ok && mob_rng > 1) {
                                    game_spawn_projectile(st, m->tx, m->ty, p1x, p1y, game_mob_proj_kind(gs, m));
                                }
                                if (m_ok && pc && pc->hp < pre_pc_hp) {
                                    char ptxt[24];
                                    snprintf(ptxt, sizeof ptxt, "-%d", (int)(pre_pc_hp - pc->hp));
                                    game_spawn_float_text(st, p1x, p1y, ptxt, 0xFFFF5858u);
                                    game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
                                    game_spawn_vfx(st, p1x, p1y, 1u, 0u);
                                }
                            }
                        }
                        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_AI, cur);
                    } else if (cur == GAME_CB_P2_ID) {
                        if (game_p2_is_human(st)) {
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Player 2's turn! (Attack, Heal, or Y to End Turn)");
                            hm->status_line = gs->status_buf;
                            break;
                        }
                        int32_t mhp_p2 = mob ? mob->hp : 0;
                        int p2x = st->rms_vfs.rms.scene.coop.p2x;
                        int p2y = st->rms_vfs.rms.scene.coop.p2y;
                        int32_t p2_rng = game_p2_attack_range(gs);
                        if (game_actor_in_attack_range(cb_ww, p2x, p2y, m->tx, m->ty, p2_rng)) {
                            st->rms_vfs.rms.p2_rot = (uint8_t)dir_from_step(
                                m->tx - p2x, m->ty - p2y, st->rms_vfs.rms.p2_rot);
                            if (arc_combat_attack(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID,
                                                  mob_id, 0) == ARC_COMBAT_OK) {
                                if (p2_rng > 1) game_spawn_projectile(st, p2x, p2y, m->tx, m->ty, game_aid_proj_kind(st->rms_vfs.rms.p2_base_aid));
                                uint8_t p2_atk = ((st->rms_vfs.rms.p2_base_aid & 0xFu) < 2u && gs->p2_atk_alt)
                                    ? ARC_ANIM_ATTACK2 : ARC_ANIM_ATTACK;
                                gs->p2_atk_alt ^= 1u;
                                game_trigger_player_oneshot(st, 2u, p2_atk, 0u);
                                if (mob && mob->hp < mhp_p2 && !arc_combat_is_dead(cb, mob_id)) {
                                    game_trigger_mob_oneshot(st, (size_t)best_mi, ARC_ANIM_RECOIL, 0u);
                                    game_spawn_vfx(st, m->tx, m->ty, 1u, 0u);
                                }
                            }
                        }
                        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_P2, cur);
                    } else if (cur != 0) {
                        /* Other engaged foes keep fighting on their turn
                         * (gate rounds 1+8: no wedged round, no pacified
                         * foes on target switch) — strike the PC, end turn. */
                        size_t mn = st->rms_vfs.mob_count;
                        if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
                        size_t oi = 0;
                        while (oi < mn && gs->cb_mob_actor[oi] != cur) oi++;
                        if (oi < mn) {
                            const arc_map_mob_meta *om = &st->rms_vfs.mob_meta[oi];
                            int32_t orng = game_mob_attack_range(gs, om);
                            if (game_actor_in_attack_range(cb_ww, om->tx, om->ty, p1x, p1y, orng) &&
                                arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, cur,
                                                  GAME_CB_PC_ID, 0) == ARC_COMBAT_OK &&
                                orng > 1) {
                                game_spawn_projectile(st, om->tx, om->ty, p1x, p1y,
                                                      game_mob_proj_kind(gs, om));
                            }
                        }
                        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_AI, cur);
                    } else {
                        break;
                    }
                }
            }
            if (arc_combat_is_dead(cb, mob_id)) {
                gs->mob_hp[best_mi] = 0;
                game_start_mob_death(st, (size_t)best_mi, 0);
                /* Kill XP FIRST, while the actor is still active (gate
                 * round 5: a removed actor is invisible to kill_xp). */
                int xp_gain = game_critter_xp_gain(gs, arc_combat_get_actor_const(cb, mob_id));
                /* Free the arena slot (gate round 4): the corpse persists
                 * via mob_hp/corpse art; the dead actor must not block the
                 * bounded arena for new foes on the same map. */
                (void)arc_combat_remove_actor(cb, mob_id);
                gs->cb_mob_actor[best_mi] = 0;
                /* ARC-07 gate r4 order: END/EXIT SAPs fire while the dying
                 * actor's binding still exists; the slot unbind follows. */
                game_combat_maybe_end(gs);
                game_combat_unbind_mob_slot(gs, (size_t)best_mi, (uint32_t)mob_id);
                if (pc && pc->hp < pc_hp0) {
                    (void)arc_mt_break_concentration(cb, &gs->camp.mt_state,
                                                     GAME_CB_PC_ID);
                    game_sync_maintained_hud(gs, hm);
                }
                (void)game_apply_kill_xp_and_sync(gs, hm, cb, xp_gain, mname, 0);
                if (tb && arc_combat_current_actor(cb) == GAME_CB_P2_ID && game_p2_is_human(st)) {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Player 2's turn! (Attack, Heal, or Y to End Turn)");
                }
                hm->status_line = gs->status_buf;
                return 1;
            } else {
                gs->mob_hp[best_mi] = (int8_t)(mob->hp > 0 ? mob->hp : 0);
                int p2_turn = tb && arc_combat_current_actor(cb) == GAME_CB_P2_ID && game_p2_is_human(st);
                int32_t taken = pc_hp0 - (pc->hp > 0 ? pc->hp : 0);
                if (taken < 0) taken = 0;
                if (!p2_turn) {
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "Combat: You hit %s for %d DMG; counters hit you for %d"
                             " (%s HP: %d/%d, Yours: %d/%d).",
                             mname, (int)dealt, (int)taken, mname,
                             (int)gs->mob_hp[best_mi], (int)mob->max_hp,
                             pc->hp > 0 ? (int)pc->hp : 0, hm->max_hp);
                }
                if (pc && gs->eq_weapon_uid != 0 && gs->eq_weapon_max_hp > 0) {
                    gs->eq_weapon_hp = pc->weapon_hp;
                    if (!p2_turn && pc->weapon_hp <= 0) {
                        size_t cur_len = strlen(gs->status_buf);
                        if (cur_len + 17 < sizeof gs->status_buf) {
                            snprintf(gs->status_buf + cur_len,
                                     sizeof gs->status_buf - cur_len,
                                     " [Weapon broken!]");
                        }
                    }
                }
            }
            /* Displayed pools ARE the engine state: the shown subtraction
             * is the real one (ARC-03 counter-consistency). Fatigue flows
             * back, too, so the next sync does not undo engine changes.
             * `pc` may be NULL here: a dead PC is never registered, and
             * Virgil can still finish the fight (gate round 11 P1). */
            if (pc) {
                if (pc->hp < pc_hp0) {
                    /* Taking damage breaks spell concentration (ARC-09). */
                    (void)arc_mt_break_concentration(cb, &gs->camp.mt_state,
                                                     GAME_CB_PC_ID);
                    game_sync_maintained_hud(gs, hm);
                }
                hm->hp = pc->hp > 0 ? pc->hp : 0;
                hm->fatigue = pc->fatigue > 0 ? pc->fatigue : 0;
                hm->ap = pc->ap;
                hm->max_ap = pc->max_ap;
                if (gs->eq_weapon_uid != 0 && gs->eq_weapon_max_hp > 0) {
                    gs->eq_weapon_hp = pc->weapon_hp;
                }
            }
            arc_combat_actor *p2a = arc_combat_get_actor(cb, GAME_CB_P2_ID);
            if (p2a) hm->p2_hp = p2a->hp > 0 ? p2a->hp : 0;
            hm->status_line = gs->status_buf;
            return 1;
        }

        /* Scenery object (ARC_OBJ_TYPE_SCENERY = 3) */
        if (m->object_type == ARC_OBJ_TYPE_SCENERY) {
            char sname[64];
            copy_obj_name_str(gs, m->name_id, sname, sizeof sname, "Zephyr Wreckage");
            snprintf(gs->status_buf, sizeof gs->status_buf, "Examined %s.", sname);
            hm->status_line = gs->status_buf;
            return 1;
        }
    }

    arc_walk_win *ww = game_walk_win(st);
    int64_t max_reach = (max_dist > 3) ? (int64_t)max_dist : 3;
    int best_gi = -1;
    int64_t best_gd = (int64_t)max_dist + 1;
    int64_t best_gd2 = INT64_MAX;
    for (size_t i = 0; i < ARC_GAME_MAX_GROUND_DROPS; i++) {
        if (!gs->ground_drops[i].active || gs->ground_drops[i].map_id != gs->active_map_id) continue;
        int tx = gs->ground_drops[i].tx;
        int ty = gs->ground_drops[i].ty;
        int64_t dx = (int64_t)tx - (int64_t)target_tx;
        if (dx < 0) dx = -dx;
        int64_t dy = (int64_t)ty - (int64_t)target_ty;
        if (dy < 0) dy = -dy;
        int64_t d = (dx > dy) ? dx : dy;
        if (d > max_dist) continue;
        int64_t adx = (int64_t)tx - actor_x;
        int64_t ady = (int64_t)ty - actor_y;
        if (adx < 0) adx = -adx;
        if (ady < 0) ady = -ady;
        int64_t ad = (adx > ady) ? adx : ady;
        if (ad > max_reach) continue;
        if (game_tile_line_blocked(ww, actor_x, actor_y, tx, ty)) continue;
        int64_t d2 = dx * dx + dy * dy;
        if (d < best_gd || (d == best_gd && d2 < best_gd2)) {
            best_gi = (int)i;
            best_gd = d;
            best_gd2 = d2;
            if (d2 == 0) break;
        }
    }

    int best_si = -1;
    int64_t best_sd = (int64_t)max_dist + 1;
    int open_ptx = 0, open_pty = 0;
    int has_open_door = 0;
    int64_t open_d = (int64_t)max_dist + 1;
    if (!drops_only) {
        /* 3. Also check sector (.sec) objects in current view (containers, portals, ground items) */
        if (st->rms_vfs.rms.prov.view) {
            arc_coop_cam cam = arc_scene_camera(&st->rms_vfs.rms.scene);
            (void)st->rms_vfs.rms.prov.view(st->rms_vfs.rms.prov.ctx, cam.x, cam.y, cam.w, cam.h);
        }
        size_t sec_lim = (st->rms_vfs.rms.adapter.extra_count > 0 &&
                          st->rms_vfs.rms.adapter.extra_start <= st->rms_vfs.rms.adapter.obj_count)
                         ? st->rms_vfs.rms.adapter.extra_start : st->rms_vfs.rms.adapter.obj_count;
        for (size_t si = 0; si < sec_lim; si++) {
            const arc_scene_obj *so = &st->rms_vfs.rms.adapter.objs[si];
            if (use_p2) {
                if (so->object_type != ARC_OBJ_TYPE_PORTAL) continue;
            } else if (so->object_type != ARC_OBJ_TYPE_CONTAINER &&
                       so->object_type != ARC_OBJ_TYPE_PORTAL &&
                       !(so->object_type >= ARC_OBJ_TYPE_WEAPON && so->object_type <= ARC_OBJ_TYPE_GENERIC)) {
                continue;
            }
            int64_t dx = (int64_t)so->tx - target_tx;
            int64_t dy = (int64_t)so->ty - target_ty;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            int64_t d = (dx > dy) ? dx : dy;
            int64_t adx = (int64_t)so->tx - actor_x;
            int64_t ady = (int64_t)so->ty - actor_y;
            if (adx < 0) adx = -adx;
            if (ady < 0) ady = -ady;
            int64_t ad = (adx > ady) ? adx : ady;
            if (ad > max_reach) continue;
            if (game_tile_line_blocked(ww, actor_x, actor_y, so->tx, so->ty)) continue;
            if (d <= max_dist && d < best_sd) {
                best_sd = d;
                best_si = (int)si;
            }
        }

        if (ww) {
            for (int oi = 0; oi < ww->open_door_count; oi++) {
                int dtx = ww->open_doors_tx[oi];
                int dty = ww->open_doors_ty[oi];
                int64_t odx = (int64_t)dtx - target_tx;
                int64_t ody = (int64_t)dty - target_ty;
                if (odx < 0) odx = -odx;
                if (ody < 0) ody = -ody;
                int64_t od = (odx > ody) ? odx : ody;
                if (od > max_dist) continue;
                int64_t oadx = (int64_t)dtx - actor_x;
                int64_t oady = (int64_t)dty - actor_y;
                if (oadx < 0) oadx = -oadx;
                if (oady < 0) oady = -oady;
                int64_t oad = (oadx > oady) ? oadx : oady;
                if (oad > max_reach) continue;
                if (game_tile_line_blocked(ww, actor_x, actor_y, dtx, dty)) continue;
                if (!has_open_door || od < open_d) {
                    has_open_door = 1;
                    open_ptx = dtx;
                    open_pty = dty;
                    open_d = od;
                }
            }
        }
    }
    int has_sec_or_door = (best_si >= 0 || has_open_door);
    int64_t sec_d = (has_open_door && (best_si < 0 || open_d < best_sd)) ? open_d : best_sd;

    if (best_gi >= 0 &&
        (!has_sec_or_door || (hm->inv_count < GAME_INV_CAP && best_gd <= sec_d))) {
        int tx = gs->ground_drops[best_gi].tx;
        int ty = gs->ground_drops[best_gi].ty;
        *actor_rot = (uint8_t)dir_from_step((tx > actor_x) - (tx < actor_x),
                                        (ty > actor_y) - (ty < actor_y), *actor_rot);
        const char *drop_name = gs->ground_drops[best_gi].name;
        uint32_t uid = gs->ground_drops[best_gi].uid;
        int rc = hm->inv_count >= GAME_INV_CAP ? ARC_INV_EFULL : ARC_INV_OK;
        if (rc == ARC_INV_OK && uid != 0) rc = game_item_to_pc(gs, uid, 0);
        if (rc == ARC_INV_EFULL) {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Pack is full - %s stays on the ground.", drop_name);
        } else if (rc != ARC_INV_OK) {
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Cannot pick up %s - it stays on the ground.", drop_name);
        } else {
            game_inv_view_add(gs, hm, drop_name, uid);
            gs->ground_drops[best_gi].active = 0;
            game_trigger_player_oneshot(st, use_p2 ? 2u : 1u, ARC_ANIM_KNEEL, 0u);
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     use_p2 ? "Virgil (P2) picked up %s." : "Picked up %s.", drop_name);
            hm->status_line = gs->status_buf;
            return 1;
        }
        if (!has_sec_or_door) {
            hm->status_line = gs->status_buf;
            return 1;
        }
    }

    if (has_open_door && (best_si < 0 || open_d < best_sd)) {
        *actor_rot = (uint8_t)dir_from_step(open_ptx - actor_x, open_pty - actor_y, *actor_rot);
        int opened = arc_walk_win_toggle_door(ww, open_ptx, open_pty);
        if (opened < 0) {
            hm->status_line = "Cannot use doorway right now.";
            return 1;
        }
        hm->status_line = (opened == 0) ? "Closed doorway." : "Opened doorway.";
        game_trigger_player_oneshot(st, use_p2 ? 2u : 1u, ARC_ANIM_USE, 0u);
        game_sfx_fire(gs, ARC_SFX_DOOR, 0);
        return 1;
    }
    if (best_si >= 0) {
        const arc_scene_obj *so = &st->rms_vfs.rms.adapter.objs[best_si];
        *actor_rot = (uint8_t)dir_from_step(so->tx - actor_x, so->ty - actor_y, *actor_rot);
        uint8_t slot = (uint8_t)(((uint32_t)so->tx * 31u + (uint32_t)so->ty * 17u) & 0xFFu);
        if (so->object_type == ARC_OBJ_TYPE_PORTAL) {
            int opened = ww ? arc_walk_win_toggle_door(ww, so->tx, so->ty) : -1;
            if (opened < 0) {
                hm->status_line = "Cannot use doorway right now.";
                return 1;
            }
            hm->status_line = (opened == 0) ? "Closed doorway." : "Opened doorway.";
            game_trigger_player_oneshot(st, use_p2 ? 2u : 1u, ARC_ANIM_USE, 0u);
            game_sfx_fire(gs, ARC_SFX_DOOR, 0);   /* ARC-15: SFX on the mixer */
            return 1;
        }
        if (!game_sec_looted(gs, so->tx, so->ty)) {
            static const char * const k_sec_loot[6] = {
                "Healing Salve",
                "Fatigue Restorer",
                "Balanced Sword",
                "Leather Armor",
                "Fine Revolver",
                "Preston Radcliffe's Note"
            };
            const char *loot = k_sec_loot[slot % 6];
            int gold_found = 15 + (slot % 20);
            if (hm->inv_count >= GAME_INV_CAP) {
                /* ARC-01 (audit #7): full pack -> the chest keeps everything. */
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Pack is full - %s and its %d Gold stay behind.",
                         loot, gold_found);
                hm->status_line = gs->status_buf;
                return 1;
            }
            /* ARC-01 (gate finding 2): spawn the instance BEFORE any effect —
             * on failure the chest stays unlooted and keeps its gold. */
            uint32_t uid = game_item_spawn(gs, GAME_ITEMS_PC,
                                           GAME_PRO_LOOT_BASE - 60 - (int32_t)(slot % 6));
            if (uid == 0) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Searched chest/wreckage: could not take %s.", loot);
                hm->status_line = gs->status_buf;
                return 1;
            }
            game_sec_loot_mark(gs, so->tx, so->ty);
            game_trigger_player_oneshot(st, 1u, ARC_ANIM_USE, 0u);
            hm->pc_gold += gold_found;
            game_inv_view_add(gs, hm, loot, uid);
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Searched chest/wreckage: Found %s and %d Gold!", loot, gold_found);
            hm->status_line = gs->status_buf;
        } else {
            hm->status_line = "Searched chest/wreckage: Empty.";
        }
        return 1;
    }

    if (drops_only) hm->status_line = "No dropped item within reach.";
    return 0;
}

static int game_interact_at_tile_for(real_map_window_state *st, int target_tx, int target_ty, int max_dist, int as_p2)
{
    return game_interact_at_tile_ex(st, target_tx, target_ty, max_dist, as_p2, 0);
}

static int game_interact_at_tile(real_map_window_state *st, int target_tx, int target_ty, int max_dist)
{
    return game_interact_at_tile_for(st, target_tx, target_ty, max_dist, 0);
}

static void game_poll_pending_interact(real_map_window_state *st)
{
    if (!st || !st->game.has_pending_interact) return;
    arc_game_session *gs = &st->game;
    int cur_p1x = game_p1x(st);
    int cur_p1y = game_p1y(st);
    int tx = gs->pending_interact_tx;
    int ty = gs->pending_interact_ty;
    if (gs->pending_interact_is_attack) {
        int32_t p1_rng = game_p1_attack_range(gs);
        if (game_actor_in_attack_range(game_los_walk_win(st), cur_p1x, cur_p1y, tx, ty, p1_rng)) {
            gs->has_pending_interact = 0;
            gs->pending_interact_is_attack = 0;
            st->ctl.has_target = 0;
            st->ctl.has_path = 0;
            (void)game_interact_at_tile(st, tx, ty, 1);
        } else if (!st->ctl.has_target) {
            gs->has_pending_interact = 0;
            gs->pending_interact_is_attack = 0;
        }
    } else {
        int pdx = tx - cur_p1x; if (pdx < 0) pdx = -pdx;
        int pdy = ty - cur_p1y; if (pdy < 0) pdy = -pdy;
        if ((pdx <= 2 && pdy <= 2) || !st->ctl.has_target) {
            gs->has_pending_interact = 0;
            gs->pending_interact_is_attack = 0;
            if (pdx <= 2 && pdy <= 2) {
                (void)game_interact_at_tile(st, tx, ty, 1);
            }
        }
    }
}

static void game_step_char_select_row(real_map_window_state *st, int row, int dir)
{
    arc_game_session *gs = &st->game;
    if (row == 3) {
        gs->custom_mode = !gs->custom_mode;
    } else if (gs->custom_mode) {
        if (row == 0) {
            static const char * const k_custom_names[8] = {
                "Living One", "Alistair Vance", "Evelyn Sterling", "Thaddeus Black",
                "Clara Ashford", "Gideon Cross", "Helena Vane", "Bramwell Finch"
            };
            int cur_n = 0;
            for (int ni = 0; ni < 8; ni++) {
                if (strcmp(gs->custom_name, k_custom_names[ni]) == 0) { cur_n = ni; break; }
            }
            int next_n = (cur_n + (dir > 0 ? 1 : 7)) % 8;
            snprintf(gs->custom_name, sizeof gs->custom_name, "%s", k_custom_names[next_n]);
        } else if (row == 1) {
            gs->custom_race = (gs->custom_race + (dir > 0 ? 1 : 11)) % 12;
        } else if (row == 2) {
            gs->custom_bg = (gs->custom_bg + (dir > 0 ? 1 : 7)) % 8;
        }
    } else {
        gs->char_idx = (gs->char_idx + (dir > 0 ? 1 : 11)) % 12;
    }
    game_apply_selected_character(gs, &st->rms_vfs.rms, &st->hud_model);
    sync_crash_passenger_corpses(gs, &st->rms_vfs);
}

static void game_toggle_combat_mode(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    hm->combat_tb = !hm->combat_tb;
    gs->p1_combat_stance = hm->combat_tb ? 1u : 0u;
    gs->p2_combat_stance = gs->p1_combat_stance;
    if (st->rms_vfs.rms.p1_anim == ARC_ANIM_IDLE) {
        st->rms_vfs.rms.p1_frame = 0u;
        gs->p1_anim_ms = 0u;
    }
    if (st->rms_vfs.rms.p2_anim == ARC_ANIM_IDLE) {
        st->rms_vfs.rms.p2_frame = 0u;
        gs->p2_anim_ms = 0u;
    }
    game_sync_player_weapon_art(st, 1u);
    game_sync_player_weapon_art(st, 2u);
    if (hm->combat_tb) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Combat Mode: Turn-Based (AP: %d/%d)",
                 hm->ap, (hm->max_ap > 0) ? hm->max_ap : 12);
    } else {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Combat Mode: Real-Time Exploration");
    }
    hm->status_line = gs->status_buf;
}

static void game_use_heal_skill(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    int rank = hm->pc_skill_ranks[10];
    if (rank < 1) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Heal: no training - skill rank 0.");
        hm->status_line = gs->status_buf;
        return;
    }
    int fate_bit = ((hm->fate_pending >> (uint32_t)ARC_MT_FATE_HEAL_CRIT) & 1u) != 0;
    int roll = arc_mt_skill_roll(&gs->skill_prng, rank, fate_bit);
    if (roll == 0) {
        snprintf(gs->status_buf, sizeof gs->status_buf, "Heal: attempt failed.");
        hm->status_line = gs->status_buf;
        return;
    }
    int32_t amt = arc_mt_skill_heal_amount(rank, roll == 2);
    int32_t hp_before = hm->hp;
    int cured = (gs->pc_poison_ticks > 0u);
    int v_rev = 0;
    hm->hp += amt;
    if (hm->hp > hm->max_hp) hm->hp = hm->max_hp;
    if (cured) game_pc_cure_poison(gs, hm);
    arc_combat *hcb = game_cb(gs);
    arc_combat_actor *hpc = hcb ? arc_combat_get_actor(hcb, GAME_CB_PC_ID) : NULL;
    if (hpc && !hpc->dead) {
        hpc->hp = hm->hp;
    }
    if (hm->hp > hp_before) {
        char htxt[24];
        snprintf(htxt, sizeof htxt, "+%d HP", (int)(hm->hp - hp_before));
        game_spawn_float_text(st, game_p1x(st), game_p1y(st), htxt, 0xFF70FF88u);
    }
    if ((st->coop || gs->virgil_joined) && hm->p2_hp <= 0) {
        int p1x = game_p1x(st);
        int p1y = game_p1y(st);
        int p2x = st->rms_vfs.rms.scene.coop.p2x;
        int p2y = st->rms_vfs.rms.scene.coop.p2y;
        if (game_tile_chebyshev(p1x, p1y, p2x, p2y) <= 6 && game_revive_p2(st, 30)) {
            v_rev = 1;
        }
    }
    if ((hm->hp > hp_before || cured || v_rev) && fate_bit) {
        (void)arc_mt_fate_take(&hm->fate_pending, ARC_MT_FATE_HEAL_CRIT);
    }
    snprintf(gs->status_buf, sizeof gs->status_buf,
             "Skill Active: Heal (bandaged wounds +%d HP, HP: %d/%d)%s%s%s",
             hm->hp - hp_before, hm->hp, hm->max_hp,
             cured ? " [poison cured]" : "",
             v_rev ? " [Virgil revived!]" : "",
             roll == 2 ? " [critical]" : "");
    hm->status_line = gs->status_buf;
}

static void game_end_tb_turn(real_map_window_state *st)
{
    if (!st) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (!hm->combat_tb) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Not in Turn-Based mode (press Space to toggle).");
        hm->status_line = gs->status_buf;
        return;
    }
    arc_combat *cb = game_cb(gs);
    if (!cb || arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
        hm->ap = (hm->max_ap > 0) ? hm->max_ap : 12;
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Turn Ended: Action Points restored (%d/%d AP).",
                 hm->ap, (hm->max_ap > 0) ? hm->max_ap : 12);
        hm->status_line = gs->status_buf;
        return;
    }
    game_combat_sync_positions(st);
    arc_combat_actor *pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
    arc_combat_actor *p2s = arc_combat_get_actor(cb, GAME_CB_P2_ID);
    int32_t pc_hp0 = pc ? pc->hp : hm->hp;
    int p1x = game_p1x(st);
    int p1y = game_p1y(st);
    const arc_walk_win *cb_ww = game_los_walk_win(st);
    size_t mn = st->rms_vfs.mob_count;
    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
    int kill_msg = 0;

    if (arc_combat_current_actor(cb) == GAME_CB_PC_ID) {
        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_P1, GAME_CB_PC_ID);
    }
    for (int guard = 0; guard < 16 && arc_combat_current_actor(cb) != GAME_CB_PC_ID; guard++) {
        uint32_t cur = arc_combat_current_actor(cb);
        if (cur == 0u) break;
        if (cur == GAME_CB_P2_ID) {
            if (game_p2_is_human(st)) {
                snprintf(gs->status_buf, sizeof gs->status_buf,
                         "Player 2's turn! (Attack, Heal, or Y to End Turn)");
                hm->status_line = gs->status_buf;
                break;
            }
            int p2x = st->rms_vfs.rms.scene.coop.p2x;
            int p2y = st->rms_vfs.rms.scene.coop.p2y;
            int32_t p2_rng = game_p2_attack_range(gs);
            size_t vi = 0;
            while (vi < mn) {
                const arc_map_mob_meta *vm = &st->rms_vfs.mob_meta[vi];
                if (gs->cb_mob_actor[vi] != 0u && gs->mob_hp[vi] > 0 &&
                    game_actor_in_attack_range(cb_ww, p2x, p2y, vm->tx, vm->ty, p2_rng)) {
                    break;
                }
                vi++;
            }
            if (vi < mn) {
                const arc_map_mob_meta *vm = &st->rms_vfs.mob_meta[vi];
                uint32_t vm_id = gs->cb_mob_actor[vi];
                arc_combat_actor *vmob = arc_combat_get_actor(cb, vm_id);
                int32_t mhp_p2 = vmob ? vmob->hp : 0;
                st->rms_vfs.rms.p2_rot = (uint8_t)dir_from_step(
                    vm->tx - p2x, vm->ty - p2y, st->rms_vfs.rms.p2_rot);
                if (arc_combat_attack(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID,
                                      vm_id, 0) == ARC_COMBAT_OK) {
                    if (p2_rng > 1) {
                        game_spawn_projectile(st, p2x, p2y, vm->tx, vm->ty,
                                              game_aid_proj_kind(st->rms_vfs.rms.p2_base_aid));
                    }
                    uint8_t p2_atk = ((st->rms_vfs.rms.p2_base_aid & 0xFu) < 2u && gs->p2_atk_alt)
                        ? ARC_ANIM_ATTACK2 : ARC_ANIM_ATTACK;
                    gs->p2_atk_alt ^= 1u;
                    game_trigger_player_oneshot(st, 2u, p2_atk, 0u);
                    if (vmob && vmob->hp < mhp_p2) {
                        char vtxt[24];
                        snprintf(vtxt, sizeof vtxt, "-%d", (int)(mhp_p2 - vmob->hp));
                        game_spawn_float_text(st, vm->tx, vm->ty, vtxt, 0xFFFFE066u);
                        if (!arc_combat_is_dead(cb, vm_id)) {
                            game_trigger_mob_oneshot(st, vi, ARC_ANIM_RECOIL, 0u);
                            game_spawn_vfx(st, vm->tx, vm->ty, 1u, 0u);
                        }
                    }
                    if (arc_combat_is_dead(cb, vm_id)) {
                        char vmname[64];
                        copy_mob_name_str(gs, vm, vmname, sizeof vmname, "Enemy");
                        gs->mob_hp[vi] = 0;
                        game_start_mob_death(st, vi, 0);
                        int xp_gain = game_critter_xp_gain(gs, arc_combat_get_actor_const(cb, vm_id));
                        (void)arc_combat_remove_actor(cb, vm_id);
                        gs->cb_mob_actor[vi] = 0;
                        game_combat_maybe_end(gs);
                        game_combat_unbind_mob_slot(gs, vi, vm_id);
                        (void)game_apply_kill_xp_and_sync(gs, hm, cb, xp_gain, vmname, 1);
                        kill_msg = 1;
                    }
                }
            }
            (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_P2, cur);
            if (arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) break;
        } else {
            size_t oi = 0;
            while (oi < mn && gs->cb_mob_actor[oi] != cur) oi++;
            if (oi < mn) {
                const arc_map_mob_meta *om = &st->rms_vfs.mob_meta[oi];
                int32_t orng = game_mob_attack_range(gs, om);
                if (game_actor_in_attack_range(cb_ww, om->tx, om->ty, p1x, p1y, orng)) {
                    if (arc_mt_fate_take(&hm->fate_pending,
                                         ARC_MT_FATE_CRITFAIL_INCOMING)) {
                        hm->status_line = "Fate: the enemy blow critically failed.";
                    } else {
                        int32_t pre_pc_hp = pc ? pc->hp : 0;
                        if (st->clk.source == arc_time_monotonic_ms) {
                            st->game.mob_anim[oi].rot = (uint8_t)dir_from_step(
                                p1x - om->tx, p1y - om->ty, st->game.mob_anim[oi].rot);
                            game_trigger_mob_oneshot(st, oi, ARC_ANIM_ATTACK, 0u);
                        }
                        int m_ok = (arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, cur,
                                                      GAME_CB_PC_ID, 0) == ARC_COMBAT_OK);
                        if (m_ok && orng > 1) {
                            game_spawn_projectile(st, om->tx, om->ty, p1x, p1y,
                                                  game_mob_proj_kind(gs, om));
                        }
                        if (m_ok && pc && pc->hp < pre_pc_hp) {
                            char ptxt[24];
                            snprintf(ptxt, sizeof ptxt, "-%d", (int)(pre_pc_hp - pc->hp));
                            game_spawn_float_text(st, p1x, p1y, ptxt, 0xFFFF5858u);
                            game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
                            game_spawn_vfx(st, p1x, p1y, 1u, 0u);
                        }
                    }
                }
            }
            (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_AI, cur);
        }
    }
    pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
    p2s = arc_combat_get_actor(cb, GAME_CB_P2_ID);
    if (pc) {
        hm->hp = pc->hp > 0 ? pc->hp : 0;
        hm->fatigue = pc->fatigue > 0 ? pc->fatigue : 0;
        hm->ap = pc->ap;
        hm->max_ap = pc->max_ap;
        if (pc->hp < pc_hp0) {
            (void)arc_mt_break_concentration(cb, &gs->camp.mt_state, GAME_CB_PC_ID);
            game_sync_maintained_hud(gs, hm);
        }
    }
    if (p2s) hm->p2_hp = p2s->hp > 0 ? p2s->hp : 0;
    for (size_t mi = 0; mi < mn; mi++) {
        uint32_t mid = gs->cb_mob_actor[mi];
        if (!mid) continue;
        const arc_combat_actor *ma = arc_combat_get_actor_const(cb, mid);
        if (ma) gs->mob_hp[mi] = (int8_t)(ma->hp > 0 ? ma->hp : 0);
    }
    if (!kill_msg && !(arc_combat_current_actor(cb) == GAME_CB_P2_ID && game_p2_is_human(st))) {
        snprintf(gs->status_buf, sizeof gs->status_buf,
                 "Turn Ended: New round (%d/%d AP).",
                 hm->ap, (hm->max_ap > 0) ? hm->max_ap : 12);
        hm->status_line = gs->status_buf;
    }
}

static void game_sync_maintained_hud(const arc_game_session *gs, arc_ui_hud_model *hm)
{
    if (!hm) return;
    int n = 0;
    if (gs) {
        const arc_mt_critter *mc = arc_mt_critter_get_const(&gs->camp.mt_state, GAME_CB_PC_ID);
        if (mc) {
            for (int i = 0; i < ARC_MT_MAX_MAINTAINED && n < 5; i++) {
                if (mc->maintained[i].active) {
                    hm->maintained_spell_ids[n++] = (int)mc->maintained[i].spell_index;
                }
            }
        }
    }
    hm->maintained_spell_count = n;
    for (int i = n; i < 5; i++) hm->maintained_spell_ids[i] = 0;
}

static void game_close_overlays_for_modal(real_map_window_state *st)
{
    if (!st) return;
    if (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE ||
        st->hud.story_mode == ARC_HUD_STORY_LOGBOOK ||
        (st->hud.layout.story_open && st->hud.story_mode != ARC_HUD_STORY_DIALOGUE)) {
        st->hud.story_mode = ARC_HUD_STORY_NONE;
        st->hud_model.story_mode = ARC_HUD_STORY_NONE;
        (void)arc_ui_hud_key(&st->hud, ARC_COOP_OWNER_P1, ARC_KEY_ESC);
    }
}

static int game_handle_char_editor_click(real_map_window_state *st, int lx, int ay, int py)
{
    if (ay >= py + 8 && ay <= py + 54) {
        if (lx >= 742 && lx <= 786 && ay >= py + 10 && ay <= py + 54) {
            if (st->game.screen == ARC_GAME_CHAR_EDIT) {
                game_activate_menu_item(st);
            } else {
                (void)arc_ui_hud_key(&st->hud, ARC_COOP_OWNER_P1, ARC_KEY_ESC);
            }
            return 1;
        }
        for (int tab = 0; tab < 3; tab++) {
            int tx = 525 + tab * 69;
            if (lx >= tx && lx <= tx + 42) {
                if (st->hud_model.char_tab != tab) {
                    st->hud_model.char_tab = tab;
                    st->hud_model.skill_subtab = 0;
                }
                return 1;
            }
        }
    }
    for (int r = 0; r < 4; r++) {
        int cy = py + 125 + r * 40;
        if (ay >= cy - 14 && ay <= cy + 14) {
            if (lx >= 158 && lx <= 188) { st->hud_model.char_cursor = r; game_adjust_char_point(st, r, -1); return 1; }
            if (lx >= 226 && lx <= 256) { st->hud_model.char_cursor = r; game_adjust_char_point(st, r, +1); return 1; }
            if (lx >= 302 && lx <= 332) { st->hud_model.char_cursor = r + 4; game_adjust_char_point(st, r + 4, -1); return 1; }
            if (lx >= 368 && lx <= 398) { st->hud_model.char_cursor = r + 4; game_adjust_char_point(st, r + 4, +1); return 1; }
        }
    }
    if (ay >= py + 134 && ay <= py + 170) {
        if (lx >= 402 && lx <= 434) { st->hud_model.char_cursor = 12; game_adjust_char_point(st, 12, -1); return 1; }
        if (lx >= 464 && lx <= 496) { st->hud_model.char_cursor = 12; game_adjust_char_point(st, 12, +1); return 1; }
    }
    if (ay >= py + 202 && ay <= py + 238) {
        if (lx >= 402 && lx <= 434) { st->hud_model.char_cursor = 13; game_adjust_char_point(st, 13, -1); return 1; }
        if (lx >= 464 && lx <= 496) { st->hud_model.char_cursor = 13; game_adjust_char_point(st, 13, +1); return 1; }
    }
    if (lx >= 502 && lx <= 739 && ay >= py + 64 && ay <= py + 389) {
        int rel_y = ay - (py + 64);
        if (st->hud_model.char_tab == 0 && rel_y < 60) {
            int sub = (lx - 502) / 59;
            if (sub >= 0 && sub < 4) st->hud_model.skill_subtab = sub;
            return 1;
        }
        if (st->hud_model.char_tab == 1 && rel_y < 78) {
            int dx = lx - 520;
            int dy = rel_y - 10;
            if (dx >= 0 && dy >= 0) {
                int col = dx / 52;
                int rb = dy / 33;
                if (col < 4 && rb < 2) st->hud_model.skill_subtab = rb * 4 + col;
            }
            return 1;
        }
        if (st->hud_model.char_tab == 2 && rel_y < 78) {
            int rb = (rel_y >= 40) ? 1 : 0;
            int dx = lx - 520 - (rb ? 10 : 0);
            int dy = rel_y - 10;
            if (dx >= 0 && dy >= 0) {
                int col = dx / 24;
                if (col < 8) st->hud_model.skill_subtab = rb * 8 + col;
            }
            return 1;
        }
        if (rel_y >= (st->hud_model.char_tab == 0 ? 64 : 82)) {
            int s = (st->hud_model.char_tab == 0) ? ((rel_y - 64) / 66)
                  : (st->hud_model.char_tab == 1 ? ((rel_y - 82) / 59) : ((rel_y - 82) / 48));
            int click_delta = (lx <= 554) ? -1 : +1;
            if (s >= 0 && s < 4) {
                st->hud_model.char_cursor = 8 + s;
                game_adjust_char_point(st, 8 + s, click_delta);
                return 1;
            }
        }
    }
    return 0;
}

static int game_handle_frontend_click(real_map_window_state *st, int x, int y)
{
    arc_game_session *gs = &st->game;
    int x_off = (st->render_w > 800) ? (st->render_w - 800) / 2 : 0;
    int lx = x - x_off;

    if (gs->screen == ARC_GAME_SPLASH) {
        gs->screen = ARC_GAME_MAIN_MENU;
        return 1;
    }
    if (gs->screen == ARC_GAME_MAIN_MENU) {
        if (lx >= 256 && lx <= 544) {
            for (int i = 0; i < 4; i++) {
                int cy = 165 + i * 72;
                if (y >= cy - 28 && y <= cy + 28) {
                    gs->menu_cursor = i;
                    game_activate_menu_item(st);
                    return 1;
                }
            }
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_SINGLE_PLAYER) {
        if (lx >= 256 && lx <= 544) {
            for (int i = 0; i < 5; i++) {
                int cy = 148 + i * 58;
                if (y >= cy - 24 && y <= cy + 24) {
                    gs->sp_cursor = i;
                    game_activate_menu_item(st);
                    return 1;
                }
            }
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_NEW_GAME_MENU) {
        if (lx >= 256 && lx <= 544) {
            for (int i = 0; i < 3; i++) {
                int cy = 190 + i * 72;
                if (y >= cy - 28 && y <= cy + 28) {
                    gs->new_game_cursor = i;
                    game_activate_menu_item(st);
                    return 1;
                }
            }
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_CHAR_SELECT) {
        /* Prev / Next portrait arrows */
        if (y >= 60 && y <= 195) {
            if (lx >= 20 && lx <= 92) {
                game_step_char_select_row(st, 1, -1);
                return 1;
            }
            if (lx >= 224 && lx <= 300) {
                game_step_char_select_row(st, 1, +1);
                return 1;
            }
        }
        /* Left-column 4 ovals (cy = 235, 293, 343, 393) */
        const int oval_cy[4] = { 235, 293, 343, 393 };
        for (int r = 0; r < 4; r++) {
            if (y >= oval_cy[r] - 16 && y <= oval_cy[r] + 16 && lx >= 36 && lx <= 284) {
                gs->cc_row = r;
                if (lx < 110) {
                    game_step_char_select_row(st, r, -1);
                } else {
                    game_step_char_select_row(st, r, +1);
                }
                return 1;
            }
        }
        /* Bottom backbut.art (x=58..119, y=476..537) & nextbut.art (x=681..742, y=476..537) */
        if (y >= 465 && y <= 555 && lx >= 40 && lx <= 150) {
            gs->screen = ARC_GAME_NEW_GAME_MENU;
            return 1;
        }
        if (y >= 465 && y <= 555 && lx >= 650 && lx <= 765) {
            game_activate_menu_item(st);
            return 1;
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_CHAR_EDIT) {
        if (game_handle_char_editor_click(st, lx, y, 41)) return 1;
        if (y >= 465 && y <= 555 && lx >= 40 && lx <= 150) {
            gs->screen = ARC_GAME_CHAR_SELECT;
            return 1;
        }
        if (y >= 465 && y <= 555 && lx >= 650 && lx <= 765) {
            game_activate_menu_item(st);
            return 1;
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_CHAR_SHOP) {
        arc_rect srects[8];
        const arc_ui_art_slice *sslices[8];
        game_pack_shop_catalog_rects(gs, x_off, 41, srects, sslices);
        int hit = -1;
        for (int i = 0; i < 8; i++) {
            if (srects[i].w > 0 && srects[i].h > 0 &&
                x >= srects[i].x && x < srects[i].x + srects[i].w &&
                y >= srects[i].y && y < srects[i].y + srects[i].h) {
                hit = i;
                break;
            }
        }
        if (hit >= 0 && hit < 8) {
            gs->shop_cursor = hit;
            game_toggle_shop_item(st, hit);
            return 1;
        }
        if (y >= 465 && y <= 555 && lx >= 40 && lx <= 150) {
            gs->screen = ARC_GAME_CHAR_EDIT;
            return 1;
        }
        if (y >= 465 && y <= 555 && lx >= 650 && lx <= 765) {
            game_activate_menu_item(st);
            return 1;
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_LOAD_MENU) {
        if (y >= 465 && y <= 555 && lx >= 40 && lx <= 150) {
            gs->screen = gs->load_from_ingame ? ARC_GAME_INGAME : ARC_GAME_SINGLE_PLAYER;
            gs->load_from_ingame = 0;
            gs->save_menu_mode = 0;
            return 1;
        }
        if (y >= 465 && y <= 555 && lx >= 650 && lx <= 765) {
            game_activate_menu_item(st);
            return 1;
        }
        if (gs->load_from_ingame && lx >= 385 && lx <= 645 && y >= 122 && y <= 156) {
            gs->save_menu_mode ^= 1;
            return 1;
        }
        /* 6 slot rows inside saveshotcover's oval: x_off+385..645, y = 162 + 30*i (24 tall) */
        if (lx >= 385 && lx <= 645 && y >= 162 && y < 162 + 6 * 30 && ((y - 162) % 30) < 24) {
            gs->load_cursor = (y - 162) / 30;
            game_activate_menu_item(st);
            return 1;
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_OPTIONS_MENU) {
        int py = 41;
        for (int i = 0; i < 6; i++) {
            int col_idx = i / 4;
            int row_idx = i % 4;
            int sx = (col_idx == 0) ? 260 : 530;
            int sy = py + 80 + row_idx * 72;
            if (lx >= sx && lx <= sx + 213 && y >= sy && y <= sy + 56) {
                gs->opt_cursor = i;
                game_activate_menu_item(st);
                return 1;
            }
        }
        return 1;
    }
    if (gs->screen == ARC_GAME_CREDITS) {
        gs->screen = ARC_GAME_MAIN_MENU;
        return 1;
    }
    return 0;
}

static void game_handle_key_or_pad(real_map_window_state *st, uint16_t k, int is_pad_btn);
static void game_exec_pad_cmd(real_map_window_state *st, int pl, uint16_t cmd);

/* --- ARC-24 (audit #8 pt.1): NPC-/Follower-AI live integration -----------
 *
 * The SA-16 register/tick APIs (arc_campaign_ai_*) existed without any caller
 * in --game, and the follower command menu mutated HUD state only. This block
 * wires the live host to them once per walk-step tick (every 5th logic tick):
 *   1. REGISTER the live actors: the PC, the co-op follower slot, and every
 *      living dynamic .mob NPC (ARC-32: the AI key is the slot-derived
 *      instance id in mob_ai_id — never the graphic art id in mob_orig_aid,
 *      which same-graphic NPCs share; instance ids are unique, nonzero and
 *      high-bit clear, so the reserved ids below cannot collide and id 0
 *      alone is skipped fail-closed).
 *   2. SYNC position/hp/engagement from the live scene into the AI pool (the
 *      scene stays the single source of truth; the pool is a derived view).
 *   3. TICK arc_campaign_ai_tick — arc_ai_decide applies decision steps
 *      (follow/flee/approach) to the AI critters and records the decisions.
 *   4. APPLY the results:
 *      - NPC movement: walkable-gated copy into mob_meta AND mob_objs (the
 *        render view); a step onto a non-walkable tile is reverted fail-closed.
 *      - Follower movement: the decided step feeds pad_p2 (the same path as
 *        manual input) whenever no human owns the P2 slot; with a human on P2
 *        the AI stays suspended (ARC_AI_DECISION_P2_OWNED).
 *      - ATTACK decisions against the PC/follower engage the ARC-03 arena
 *        through the same registration/lifecycle path as a PC interaction
 *        and resolve one ARC_COMBAT_CTRL_AI swing on the decided target.
 * Fail-closed doctrine (ARC-19..23): every refused registration, step, or
 * engagement leaves the world untouched — no spawn, no move, no swing.   */

/* ARC-24 4b: an AI ATTACK decision against the PC or the follower enters the
 * ARC-03 arena through the same lifecycle a PC interaction uses (sync PC/P2
 * HUD baselines, register the mob actor, bind scripts, combat BEGIN, then
 * the swing). Any refused step (arena full, script-destroyed actor, not the
 * mob's TB turn) returns without touching the world. */
static void game_ai_engage_target(real_map_window_state *st, size_t mi,
                                  int target_is_follower)
{
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
    if (m->object_type != ARC_OBJ_TYPE_NPC || gs->mob_hp[mi] <= 0) return;
    arc_combat *cb = game_cb(gs);
    uint32_t mob_id = gs->cb_mob_actor[mi];
    int was_in_combat = (arc_combat_get_mode(cb) != ARC_COMBAT_MODE_NONE);
    if (!was_in_combat) {
        char mname[64];
        copy_mob_name_str(gs, m, mname, sizeof mname, "Foe");
        game_combat_sync_pc(gs, hm);
        game_combat_sync_p2(gs, hm);
        mob_id = game_combat_mob_actor(gs, mi, m, mname);
        if (mob_id == 0u) return;                    /* arena refuse: no-op */
        game_combat_bind_mob_scripts(gs);
        if (!gs->cb_mob_actor[mi]) return;  /* first heartbeat destroyed it */
        int tb = hm->combat_tb;
        (void)arc_combat_set_mode(cb, tb ? ARC_COMBAT_MODE_TB
                                         : ARC_COMBAT_MODE_RT);
        if (tb && arc_combat_current_actor(cb) == 0) {
            (void)arc_combat_tb_start(cb);
        }
        arc_campaign_on_combat_begin(&gs->camp, tb);
        game_combat_maybe_end(gs);   /* heartbeat may have dissolved the fight */
        if (!gs->cb_mob_actor[mi] ||
            arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) return;
    }
    if (!mob_id || arc_combat_is_dead(cb, mob_id)) return;
    uint32_t tgt = target_is_follower ? GAME_CB_P2_ID : GAME_CB_PC_ID;
    arc_combat_actor *ta = arc_combat_get_actor(cb, tgt);
    int32_t thp0 = ta ? ta->hp : 0;
    int tx = target_is_follower ? st->rms_vfs.rms.scene.coop.p2x : game_p1x(st);
    int ty = target_is_follower ? st->rms_vfs.rms.scene.coop.p2y : game_p1y(st);
    const arc_walk_win *ww = game_los_walk_win(st);
    int32_t mob_rng = game_mob_attack_range(gs, m);
    gs->p1_combat_stance = 1u;
    if (st->coop || gs->virgil_joined) gs->p2_combat_stance = 1u;
    game_combat_sync_positions(st);
    if (!game_actor_in_attack_range(ww, m->tx, m->ty, tx, ty, mob_rng)) {
        if (hm->combat_tb && arc_combat_current_actor(cb) == mob_id) {
            (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_AI, mob_id);
        }
        game_combat_sync_pc(gs, hm);
        game_combat_sync_p2(gs, hm);
        game_combat_maybe_end(gs);
        return;
    }
    if (hm->combat_tb) {
        /* TB: out-of-turn AI swings are refused — the mob strikes only when
         * the round order hands it the turn (mirrors the interact TB loop). */
        if (arc_combat_current_actor(cb) != mob_id) return;
        if (st->clk.source == arc_time_monotonic_ms) {
            gs->mob_anim[mi].rot = (uint8_t)dir_from_step(
                tx - m->tx, ty - m->ty, gs->mob_anim[mi].rot);
            game_trigger_mob_oneshot(st, mi, ARC_ANIM_ATTACK, 0u);
        }
        int ai_ok = (arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, mob_id, tgt, 0) == ARC_COMBAT_OK);
        if (ai_ok && mob_rng > 1) {
            game_spawn_projectile(st, m->tx, m->ty, tx, ty, game_mob_proj_kind(gs, m));
        }
        if (ai_ok && ta && ta->hp < thp0) {
            game_trigger_player_oneshot(st, target_is_follower ? 2u : 1u, ARC_ANIM_RECOIL, 0u);
            game_spawn_vfx(st, tx, ty, 1u, 0u);
        }
        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_AI, mob_id);
    } else {
        /* RT swing only — the sim clock is pumped EXACTLY ONCE per AI pass
         * by game_ai_integrate (hook r1 finding 2: N attackers must not
         * advance N x 600 ms of RT time inside a single walk step). */
        if (!gs->cb_mob_actor[mi] ||
            arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) return;
        if (st->clk.source == arc_time_monotonic_ms) {
            gs->mob_anim[mi].rot = (uint8_t)dir_from_step(
                tx - m->tx, ty - m->ty, gs->mob_anim[mi].rot);
            game_trigger_mob_oneshot(st, mi, ARC_ANIM_ATTACK, 0u);
        }
        int ai_ok = (arc_combat_attack(cb, ARC_COMBAT_CTRL_AI, mob_id, tgt, 0) == ARC_COMBAT_OK);
        if (ai_ok && mob_rng > 1) {
            game_spawn_projectile(st, m->tx, m->ty, tx, ty, game_mob_proj_kind(gs, m));
        }
        if (ai_ok && ta && ta->hp < thp0) {
            game_trigger_player_oneshot(st, target_is_follower ? 2u : 1u, ARC_ANIM_RECOIL, 0u);
            game_spawn_vfx(st, tx, ty, 1u, 0u);
        }
    }
    game_combat_sync_pc(gs, hm);
    game_combat_sync_p2(gs, hm);
    game_combat_maybe_end(gs);
}

/* ARC-24 4d (hook r1 finding 3): the follower's ATTACK order executes —
 * the decided target (a live hostile .mob NPC, located by its ARC-32
 * slot-derived instance AI id) is engaged through the same ARC-03 lifecycle
 * and takes one
 * ARC_COMBAT_CTRL_P2 swing. A target that is not a live mob slot (e.g. the
 * stance-pinned PC, which the reaction rule makes technically selectable)
 * resolves to no action fail-closed. */
static void game_ai_follower_attack(real_map_window_state *st,
                                    uint32_t target_ai_id)
{
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    size_t mn = st->rms_vfs.mob_count;
    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
    size_t tmi = mn;
    for (size_t mi = 0; mi < mn; mi++) {
        if (gs->mob_ai_id[mi] == target_ai_id &&
            st->rms_vfs.mob_meta[mi].object_type == ARC_OBJ_TYPE_NPC &&
            gs->mob_hp[mi] > 0) {
            tmi = mi;
            break;
        }
    }
    if (tmi == mn) return;                       /* no live mob target: no-op */
    arc_combat *cb = game_cb(gs);
    game_combat_sync_pc(gs, hm);
    game_combat_sync_p2(gs, hm);
    if (hm->p2_hp <= 0) return;   /* belt-and-braces (make-up review r4): a
                                   * follower that died mid-pass attacks
                                   * nothing, whatever the caller checked */
    char mname[64];
    copy_mob_name_str(gs, &st->rms_vfs.mob_meta[tmi], mname, sizeof mname,
                      "Foe");
    uint32_t mob_id = game_combat_mob_actor(gs, tmi,
                                            &st->rms_vfs.mob_meta[tmi], mname);
    if (mob_id == 0u) return;
    if (arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) {
        game_combat_bind_mob_scripts(gs);
        if (!gs->cb_mob_actor[tmi]) return;  /* first heartbeat destroyed it */
        int tb = hm->combat_tb;
        (void)arc_combat_set_mode(cb, tb ? ARC_COMBAT_MODE_TB
                                         : ARC_COMBAT_MODE_RT);
        if (tb && arc_combat_current_actor(cb) == 0) {
            (void)arc_combat_tb_start(cb);
        }
        arc_campaign_on_combat_begin(&gs->camp, tb);
        game_combat_maybe_end(gs);
        if (arc_combat_get_mode(cb) == ARC_COMBAT_MODE_NONE) return;
    }
    int f_tb = hm->combat_tb;
    if (f_tb && arc_combat_current_actor(cb) != GAME_CB_P2_ID) {
        return;                          /* TB: only on the follower's turn */
    }
    {
        arc_map_mob_meta *tm = &st->rms_vfs.mob_meta[tmi];
        arc_combat_actor *ma = arc_combat_get_actor(cb, mob_id);
        int32_t mhp0 = ma ? ma->hp : 0;
        const arc_walk_win *ww = game_los_walk_win(st);
        int p2x = st->rms_vfs.rms.scene.coop.p2x, p2y = st->rms_vfs.rms.scene.coop.p2y;
        int32_t p2_rng = game_p2_attack_range(gs);
        gs->p2_combat_stance = 1u;
        game_combat_sync_positions(st);
        if (game_actor_in_attack_range(ww, p2x, p2y, tm->tx, tm->ty, p2_rng)) {
            st->rms_vfs.rms.p2_rot = (uint8_t)dir_from_step(
                tm->tx - p2x, tm->ty - p2y, st->rms_vfs.rms.p2_rot);
            if (arc_combat_attack(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID, mob_id, 0) == ARC_COMBAT_OK) {
                if (p2_rng > 1) game_spawn_projectile(st, p2x, p2y, tm->tx, tm->ty, game_aid_proj_kind(st->rms_vfs.rms.p2_base_aid));
                uint8_t p2_atk = ((st->rms_vfs.rms.p2_base_aid & 0xFu) < 2u && gs->p2_atk_alt)
                    ? ARC_ANIM_ATTACK2 : ARC_ANIM_ATTACK;
                gs->p2_atk_alt ^= 1u;
                game_trigger_player_oneshot(st, 2u, p2_atk, 0u);
                if (arc_combat_is_dead(cb, mob_id)) {
                    gs->mob_hp[tmi] = 0;
                    game_start_mob_death(st, tmi, 0);
                    game_spawn_vfx(st, tm->tx, tm->ty, 1u, 0u);
                } else if (ma && ma->hp < mhp0) {
                    game_trigger_mob_oneshot(st, tmi, ARC_ANIM_RECOIL, 0u);
                    game_spawn_vfx(st, tm->tx, tm->ty, 1u, 0u);
                }
            }
        }
    }
    if (f_tb) {
        /* hand the autonomous follower's turn back — the mirror of the mob
         * TB branch in game_ai_engage_target (hook r2 finding 2): without
         * the end_turn, later AI passes would retry the same owned turn. */
        (void)arc_combat_end_turn(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID);
    }
    game_combat_sync_pc(gs, hm);
    game_combat_sync_p2(gs, hm);
    game_combat_maybe_end(gs);
}

static int game_p2_pad_connected(const real_map_window_state *st)
{
    return st && st->coop && !st->coop_disabled && st->roster.pad_id[ARC_P2] != ARC_INPUT_NO_PLAYER;
}

static int game_p2_is_human(const real_map_window_state *st)
{
    return st && st->coop && !st->coop_disabled && st->hud_model.p2_hp > 0 &&
           (game_p2_pad_connected(st) || st->game.p2_human_active != 0u);
}

/* ARC-24 1+2+3+4a/4c: one full AI pass over the live actors. p2_step_out
 * (may be NULL) receives the follower's decided step for the pad_p2 feed. */
static void game_ai_integrate(real_map_window_state *st,
                              arc_coop_move *p2_step_out)
{
    if (!st || !st->game_mode || st->game.screen != ARC_GAME_INGAME) return;
    arc_game_session *gs = &st->game;
    arc_campaign *camp = &gs->camp;
    arc_real_map_vfs_scene *rv = &st->rms_vfs;
    arc_ui_hud_model *hm = &st->hud_model;
    int p1x = game_p1x(st);
    int p1y = game_p1y(st);

    /* 1+2: PC — player-driven, registered so followers/hostiles can target
     * and path toward it; is_pc keeps arc_campaign_ai_tick from deciding it. */
    if (!arc_campaign_ai_find(camp, ARC_GAME_AI_ID_PC)) {
        arc_campaign_ai_desc d;
        memset(&d, 0, sizeof d);
        d.id = ARC_GAME_AI_ID_PC;
        d.x = p1x;
        d.y = p1y;
        d.hp = hm->hp;   /* raw: hp <= 0 => is_dead via the register API */
        d.max_hp = hm->max_hp > 0 ? hm->max_hp : (hm->hp > 0 ? hm->hp : 1);
        d.is_pc = 1;
        (void)arc_campaign_ai_register(camp, &d); /* pool full: skip pass */
    } else {
        (void)arc_campaign_ai_sync(camp, ARC_GAME_AI_ID_PC, p1x, p1y,
                                   hm->hp);
    }
    /* Party stance (docs/spec/ai.md §8 known-reaction rule): the PC carries
     * a below-threshold "KOS to hostiles" reaction so engaged foes can
     * select it as their target — the same pin arc_campaign_ai_set_engaged
     * puts on an attacked mob for self-defense. Un-engaged critters never
     * enter target selection (no combat flag), so this pin cannot create
     * aggression on its own; the PC itself stays player-driven (is_pc). */
    {
        arc_ai_critter *pc_c = arc_campaign_ai_find(camp, ARC_GAME_AI_ID_PC);
        if (pc_c) {
            pc_c->reaction_known = 1;
            pc_c->reaction = camp->ai_state.cfg.hostile_reaction_thresh - 1;
        }
    }

    /* 1+2: follower slot (Virgil) — registered while the co-op session is
     * live; leaving co-op unregisters it so no ghost follower stays decided. */
    arc_ai_critter *fc = arc_campaign_ai_find(camp, ARC_GAME_AI_ID_FOLLOWER);
    if (st->coop || gs->virgil_joined) {
        if (!fc) {
            arc_campaign_ai_desc d;
            memset(&d, 0, sizeof d);
            d.id = ARC_GAME_AI_ID_FOLLOWER;
            d.x = rv->rms.scene.coop.p2x;
            d.y = rv->rms.scene.coop.p2y;
            d.hp = hm->p2_hp;   /* raw: hp <= 0 => is_dead (register API) */
            d.max_hp = hm->p2_max_hp > 0 ? hm->p2_max_hp
                                         : (hm->p2_hp > 0 ? hm->p2_hp : 1);
            d.leader_id = ARC_GAME_AI_ID_PC;
            d.cmd = ARC_AI_CMD_FOLLOW;
            (void)arc_campaign_ai_register(camp, &d);
            fc = arc_campaign_ai_find(camp, ARC_GAME_AI_ID_FOLLOWER);
        } else {
            (void)arc_campaign_ai_sync(camp, ARC_GAME_AI_ID_FOLLOWER,
                                       rv->rms.scene.coop.p2x,
                                       rv->rms.scene.coop.p2y,
                                       hm->p2_hp);
        }
        /* A dead follower leaves the pool exactly like a dead .mob NPC
         * (hook r2 finding 1): no decided steps, no pad_p2 feed, no
         * targetable ghost — fail-closed instead of an hp clamp. */
        if (fc && hm->p2_hp <= 0) {
            (void)arc_campaign_ai_unregister(camp, ARC_GAME_AI_ID_FOLLOWER);
            fc = NULL;
        }
    } else if (fc) {
        (void)arc_campaign_ai_unregister(camp, ARC_GAME_AI_ID_FOLLOWER);
        fc = NULL;
    }
    if (fc) {
        /* A connected P2 pad, recent manual input, or human ownership in
         * turn-based combat suspends follower AI (T-AI-8). */
        camp->ai_state.cfg.follow_dist_tiles = (hm->follower_cmd_state == 2) ? 1
                                             : (hm->follower_cmd_state == 3) ? 4
                                             : ARC_AI_FOLLOW_DIST_TILES;
        fc->attack_range = game_p2_attack_range(gs);
        fc->p2_controlled =
            (game_p2_pad_connected(st) ||
             gs->p2_manual_ticks > 0u ||
             (game_cb(gs) && arc_combat_get_mode(game_cb(gs)) == ARC_COMBAT_MODE_TB && gs->p2_human_active != 0u)) ? 1 : 0;
    }

    /* 1+2: living dynamic .mob NPCs — register on first sight, then sync the
     * scene position/hp into the pool every pass (scene is authoritative).
     * Corpses (hook r1 finding 1) UNREGISTER: a dead registration must not
     * keep deciding or stay targetable in the pool. */
    size_t mn = rv->mob_count;
    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
    for (size_t mi = 0; mi < mn; mi++) {
        arc_map_mob_meta *m = &rv->mob_meta[mi];
        if (m->object_type != ARC_OBJ_TYPE_NPC) continue;
        uint32_t id = gs->mob_ai_id[mi]; /* ARC-32: instance id */
        if (id == 0u || (id & 0x80000000u) != 0u) continue; /* fail closed */
        int mob_hidden = rv->rms.adapter.skip_mob_active &&
                         m->tx == rv->rms.adapter.skip_mob_tx &&
                         m->ty == rv->rms.adapter.skip_mob_ty;
        if (gs->mob_hp[mi] <= 0 || mob_hidden) {
            if (arc_campaign_ai_find(camp, id)) {
                (void)arc_campaign_ai_unregister(camp, id);
            }
            continue;
        }
        arc_ai_critter *c = arc_campaign_ai_find(camp, id);
        if (!c) {
            arc_campaign_ai_desc d;
            memset(&d, 0, sizeof d);
            d.id = id;
            d.x = m->tx;
            d.y = m->ty;
            d.hp = gs->mob_hp[mi];
            d.max_hp = game_combat_mob_display_max(gs, mi, m->proto_num);
            d.attack_range = game_mob_attack_range(gs, m);
            (void)arc_campaign_ai_register(camp, &d); /* full pool: skip */
            c = arc_campaign_ai_find(camp, id);
        } else {
            (void)arc_campaign_ai_sync(camp, id, m->tx, m->ty,
                                       gs->mob_hp[mi]);
            arc_ai_critter *mc = arc_campaign_ai_find(camp, id);
            if (mc) mc->attack_range = game_mob_attack_range(gs, m);
        }
        if (c) {
            /* Engagement mirrors the ARC-03 arena: a mob with an active
             * combat actor in a running fight is engaged; a fight that ended
             * (or never started) drops combat + target fail-closed. */
            int mob_eng = (gs->cb_mob_actor[mi] != 0u &&
                           arc_combat_get_mode(game_cb(gs)) != ARC_COMBAT_MODE_NONE);
            if (mob_eng && gs->p1_prowling && hm) {
                int detect_r = 7 - hm->pc_skill_ranks[6] - ((hm->hour < 6 || hm->hour >= 20) ? 1 : 0);
                if (detect_r < 1) detect_r = 1;
                if (game_tile_chebyshev(p1x, p1y, m->tx, m->ty) > detect_r) {
                    mob_eng = 0;
                }
            }
            (void)arc_campaign_ai_set_engaged(camp, id, c->target_id, mob_eng);
        }
    }

    /* 3: tick the decisions — arc_ai_decide steps the critters internally
     * (follow/flee/approach, walkability-aware via the scene's coop world,
     * the same BFS planner the SA-13 leash uses) and arc_campaign_ai_tick
     * records the decision enums. A NULL world would silently disable ALL
     * movement (decide only steps through arc_coop_plan_step), so the live
     * scene's world is mandatory here — fail-closed against a dead scene
     * happens inside plan_step (no walkable tiles => no step).            */
    arc_coop_world world = arc_scene_coop_world(&rv->rms.scene);
    (void)arc_campaign_ai_tick(camp, &world);

    /* Sim clock pump (hook r1 finding 2): EXACTLY ONE 600 ms RT advance per
     * AI PASS, shared by every engagement this pass (mobs + follower) — the
     * number of attackers must not scale the campaign's combat clock. */
    const arc_walk_win *ai_ww = game_los_walk_win(st);
    int f_atk = fc && !fc->p2_controlled &&
                arc_campaign_ai_last_decision(
                    camp, ARC_GAME_AI_ID_FOLLOWER) == ARC_AI_DECISION_ATTACK &&
                fc->target_id != 0u &&
                fc->target_id != ARC_GAME_AI_ID_PC &&
                fc->target_id != ARC_GAME_AI_ID_FOLLOWER;
    int f_in_range = 0;
    if (f_atk) {
        size_t tmi = mn;
        for (size_t mi = 0; mi < mn; mi++) {
            if (gs->mob_ai_id[mi] == fc->target_id &&
                rv->mob_meta[mi].object_type == ARC_OBJ_TYPE_NPC &&
                gs->mob_hp[mi] > 0) {
                tmi = mi;
                break;
            }
        }
        f_in_range = (tmi < mn) &&
                     game_actor_in_attack_range(
                         ai_ww, rv->rms.scene.coop.p2x, rv->rms.scene.coop.p2y,
                         rv->mob_meta[tmi].tx, rv->mob_meta[tmi].ty,
                         game_p2_attack_range(gs));
    }
    int any_engage = f_in_range;
    for (size_t mi = 0; mi < mn && !any_engage; mi++) {
        arc_map_mob_meta *m = &rv->mob_meta[mi];
        if (m->object_type != ARC_OBJ_TYPE_NPC || gs->mob_hp[mi] <= 0) {
            continue;
        }
        uint32_t id = gs->mob_ai_id[mi]; /* ARC-32: instance id */
        arc_ai_critter *c = (id != 0u && (id & 0x80000000u) == 0u)
                                ? arc_campaign_ai_find(camp, id) : NULL;
        if (c && !c->is_pc && !c->is_dead &&
            arc_campaign_ai_last_decision(camp, id) ==
                ARC_AI_DECISION_ATTACK &&
            (c->target_id == ARC_GAME_AI_ID_PC ||
             c->target_id == ARC_GAME_AI_ID_FOLLOWER)) {
            int tgt_x = (c->target_id == ARC_GAME_AI_ID_FOLLOWER)
                            ? rv->rms.scene.coop.p2x : p1x;
            int tgt_y = (c->target_id == ARC_GAME_AI_ID_FOLLOWER)
                            ? rv->rms.scene.coop.p2y : p1y;
            if (game_actor_in_attack_range(ai_ww, m->tx, m->ty, tgt_x, tgt_y,
                                           game_mob_attack_range(gs, m))) {
                any_engage = 1;
            }
        }
    }
    if (any_engage && !hm->combat_tb) {
        gs->cb_sim_ms += 600;
        (void)arc_combat_rt_tick(game_cb(gs), gs->cb_sim_ms);
        if (gs->cb_sim_ms / 1000u > (gs->cb_sim_ms - 600u) / 1000u) {
            arc_campaign_on_heartbeat(&gs->camp, 0);
        }
    }

    /* 4a: apply NPC movement to the live scene (walkable-gated). */
    int (*walk)(void *, int, int) = rv->rms.scene.prov.walkable;
    void *wctx = rv->rms.scene.prov.ctx;
    for (size_t mi = 0; mi < mn; mi++) {
        arc_map_mob_meta *m = &rv->mob_meta[mi];
        if (m->object_type != ARC_OBJ_TYPE_NPC || gs->mob_hp[mi] <= 0) {
            continue;
        }
        uint32_t id = gs->mob_ai_id[mi]; /* ARC-32: instance id */
        arc_ai_critter *c = (id != 0u && (id & 0x80000000u) == 0u)
                                ? arc_campaign_ai_find(camp, id) : NULL;
        if (!c || c->is_pc) continue;
        if (c->x != m->tx || c->y != m->ty) {
            if (walk && !walk(wctx, c->x, c->y)) {
                /* non-walkable decision step: revert the pool to the scene */
                (void)arc_campaign_ai_sync(camp, id, m->tx, m->ty,
                                           gs->mob_hp[mi]);
            } else if (st->clk.source == arc_time_monotonic_ms &&
                       gs->mob_anim[mi].step_dur_ms > 0u &&
                       gs->mob_anim[mi].step_ms < gs->mob_anim[mi].step_dur_ms) {
                (void)arc_campaign_ai_sync(camp, id, m->tx, m->ty,
                                           gs->mob_hp[mi]);
            } else {
                int mdx = c->x - m->tx;
                int mdy = c->y - m->ty;
                m->tx = c->x;
                m->ty = c->y;
                rv->mob_objs[mi].tx = c->x;
                rv->mob_objs[mi].ty = c->y;
                if (st->clk.source == arc_time_monotonic_ms) {
                    game_mob_anim_state *mma = &gs->mob_anim[mi];
                    if (!mma->phase_init) {
                        mma->base_art_id = rv->mob_objs[mi].art_id;
                        mma->rot = (uint8_t)((mma->base_art_id >> 11) & 7u);
                        mma->fidget_cd_ms = 2500u + (uint32_t)((mi * 1319u) % 4500u);
                        mma->phase_init = 1u;
                    }
                    mma->rot = (uint8_t)dir_from_step(mdx, mdy, mma->rot);
                    mma->step_dx = mdx;
                    mma->step_dy = mdy;
                    uint8_t next_gait = (gs->cb_mob_actor[mi] != 0u) ? 1u : 0u;
                    uint8_t next_anim = next_gait ? ARC_ANIM_RUN : ARC_ANIM_WALK;
                    uint32_t carry = mma->step_carry_ms;
                    mma->step_carry_ms = 0u;
                    mma->move_gait = next_gait;
                    if (mma->anim != next_anim) {
                        mma->anim = next_anim;
                        mma->frame = 0u;
                        mma->anim_ms = 0u;
                    }
                    game_apply_mob_aid(st, mi);
                    mma->step_dur_ms = real_map_actor_step_dur_ms(
                        st, ARC_SCENE_ART_OBJECT, rv->mob_objs[mi].art_id,
                        mma->rot, mdx, mdy, mma->anim);
                    mma->step_ms = (mma->step_dur_ms > 0u && carry < mma->step_dur_ms) ? carry : 0u;
                    rv->mob_objs[mi].offset_x = -((mdy - mdx) * 40);
                    rv->mob_objs[mi].offset_y = -((mdx + mdy) * 20);
                }
            }
        }
        /* 4b: ATTACK on the PC/follower enters/rejoins the ARC-03 arena. */
        if (arc_campaign_ai_last_decision(camp, id) ==
                ARC_AI_DECISION_ATTACK &&
            (c->target_id == ARC_GAME_AI_ID_PC ||
             c->target_id == ARC_GAME_AI_ID_FOLLOWER)) {
            int tgt_x = (c->target_id == ARC_GAME_AI_ID_FOLLOWER)
                            ? rv->rms.scene.coop.p2x : p1x;
            int tgt_y = (c->target_id == ARC_GAME_AI_ID_FOLLOWER)
                            ? rv->rms.scene.coop.p2y : p1y;
            int in_rng = game_actor_in_attack_range(ai_ww, m->tx, m->ty, tgt_x, tgt_y,
                                                    game_mob_attack_range(gs, m));
            int own_tb_turn = (hm->combat_tb && gs->cb_mob_actor[mi] != 0u &&
                               arc_combat_current_actor(game_cb(gs)) == gs->cb_mob_actor[mi]);
            if (in_rng || own_tb_turn) {
                game_ai_engage_target(st, mi,
                                      c->target_id == ARC_GAME_AI_ID_FOLLOWER);
            }
        }
    }

    /* 4d (hook r1 finding 3): the follower's ATTACK order executes against
     * its decided live-mob target (a non-mob target resolves to no-op).
     * Fresh-hp gate (make-up review r4): NPC swings in 4b may have killed
     * the follower MID-PASS — f_atk was computed before, so re-check the
     * (by 4b's sync_p2 refreshed) hp instead of the stale pool flag. */
    if (f_atk && hm->p2_hp > 0 &&
        (f_in_range || (hm->combat_tb && arc_combat_current_actor(game_cb(gs)) == GAME_CB_P2_ID))) {
        game_ai_follower_attack(st, fc->target_id);
    }

    /* 4c: the follower's decided step feeds pad_p2 (manual-input path); the
     * scene stays authoritative, the pool re-syncs from it next pass. A
     * dead follower never feeds steps (defense-in-depth to the unregister
     * above — hook r2 finding 1; fresh-hp gate because fc->is_dead is the
     * PASS-START snapshot while 4b may have killed the follower mid-pass). */
    if (p2_step_out && fc && !fc->p2_controlled && !fc->is_dead &&
        hm->p2_hp > 0) {
        int curx = rv->rms.scene.coop.p2x;
        int cury = rv->rms.scene.coop.p2y;
        if (fc->x != curx || fc->y != cury) {
            int dx = fc->x - curx;
            int dy = fc->y - cury;
            if (dx < -1) dx = -1; else if (dx > 1) dx = 1;
            if (dy < -1) dy = -1; else if (dy > 1) dy = 1;
            if ((dx != 0 || dy != 0) &&
                (!walk || walk(wctx, curx + dx, cury + dy))) {
                p2_step_out->dx = (int8_t)dx;
                p2_step_out->dy = (int8_t)dy;
            } else {
                (void)arc_campaign_ai_sync(camp, ARC_GAME_AI_ID_FOLLOWER,
                                           curx, cury, hm->p2_hp);
            }
        }
    }
}

static void real_map_walk_frame(real_map_window_state *st, uint32_t player,
                                uint8_t *frame, uint32_t *anim_ms)
{
    if (st->clk.source != arc_time_monotonic_ms) {
        *frame = (uint8_t)((*frame + 1u) % 16u);
        return;
    }

    uint32_t frame_ms = 80u, fc = 16u;
    arc_real_map_scene *rms = &st->rms_vfs.rms;
    char path[ARC_SCENE_PATH_MAX];
    uint32_t art_frame = 0u, rotation = 0u;
    if (rms->prov.resolve_art && st->rms_vfs.artres &&
        rms->prov.resolve_art(rms->prov.ctx, ARC_SCENE_ART_PLAYER, player,
                              path, sizeof path, &art_frame, &rotation) == 0) {
        const arc_art *art = arc_artres_touch(st->rms_vfs.artres, path);
        if (art) {
            if (art->hdr.frame_rate > 0u) {
                frame_ms = 1000u / art->hdr.frame_rate;
                if (frame_ms < 40u) frame_ms = 40u;
                if (frame_ms > 200u) frame_ms = 200u;
            }
            if (art->hdr.frame_count > 0u) {
                fc = art->hdr.frame_count;
                if (fc > 32u) fc = 32u;
            }
        }
    }
    uint64_t elapsed_ms = (uint64_t)*anim_ms + st->clk.tick_ms;
    *frame = (uint8_t)((*frame + elapsed_ms / frame_ms) % fc);
    *anim_ms = (uint32_t)(elapsed_ms % frame_ms);
}

static int game_barter_sell_inv_slot(real_map_window_state *st, int s_idx)
{
    if (!st || s_idx < 0 || (size_t)s_idx >= st->hud_model.inv_count) return 0;
    arc_game_session *bgs = &st->game;
    uint32_t uid = bgs->inv_uids[s_idx];
    int32_t worth = 20;
    if (bgs->invw && uid != 0) {
        int32_t h = arc_inv_find_uid(bgs->invw, uid);
        if (h != 0) {
            arc_map_gameplay_fields gf;
            if (game_resolve_gameplay_fields(bgs,
                    arc_inv_pro_id(bgs->invw, h), &gf) == ARC_FMT_OK &&
                gf.has_worth && gf.item_worth > 0) {
                worth = gf.item_worth;
            }
        }
    }
    int sell_val = (int)game_barter_sell_price(worth, st->hud_model.pc_skill_ranks[9], bgs->dlg_reaction);
    const char *mname = st->hud_model.barter_merchant_name
        ? st->hud_model.barter_merchant_name : "Merchant";
    if (st->hud_model.barter_merchant_gold < sell_val) {
        snprintf(bgs->status_buf, sizeof bgs->status_buf,
                 "%s does not have %d gp to buy that.", mname, sell_val);
        st->hud_model.status_line = bgs->status_buf;
        return 1;
    }
    const char *sold_ptr = st->hud_model.inv_items[s_idx];
    char sold_name[64];
    snprintf(sold_name, sizeof sold_name, "%s", sold_ptr ? sold_ptr : "Item");
    if (uid != 0 && bgs->invw) {
        int32_t h = arc_inv_find_uid(bgs->invw, uid);
        if (h != 0 && arc_inv_remove(bgs->invw, h) != ARC_INV_OK) {
            snprintf(bgs->status_buf, sizeof bgs->status_buf,
                     "Cannot sell %s right now.", sold_name);
            st->hud_model.status_line = bgs->status_buf;
            return 1;
        }
        game_equipment_slot slots[9];
        game_equipment_slots(bgs, &st->hud_model, slots);
        for (int e = 0; e < 9; e++) {
            const char *eq = *slots[e].name;
            if ((uid != 0 && *slots[e].uid == uid) || (eq && eq == sold_ptr)) {
                game_clear_equipment_slot(bgs, &st->hud_model,
                                          bgs->rms_ref ? &bgs->rms_ref->rms : NULL, slots, e);
            }
        }
        if (h != 0) {
            arc_inv_destroy(bgs->invw, h);
        }
        game_inv_view_remove_idx(bgs, &st->hud_model, (size_t)s_idx);
    } else {
        game_inv_view_remove_idx(bgs, &st->hud_model, (size_t)s_idx);
    }
    st->hud_model.pc_gold += sell_val;
    st->hud_model.barter_merchant_gold -= sell_val;
    game_recalc_pc_equipment_stats(bgs, &st->hud_model, NULL);
    snprintf(bgs->status_buf, sizeof bgs->status_buf,
             "Sold %s to %s for %d gp.", sold_name, mname, sell_val);
    st->hud_model.status_line = bgs->status_buf;
    return 1;
}

static uint32_t real_map_advance_clock_due(real_map_window_state *st)
{
    if (st->clk.source != arc_time_monotonic_ms || st->clk.tick_ms == 0u) {
        return arc_clock_advance_capped(&st->clk, ARC_COOP_LIVE_MAX_CATCHUP_TICKS);
    }
    uint64_t now_us = arc_time_monotonic_us(NULL);
    uint64_t tick_us = (uint64_t)st->clk.tick_ms * UINT64_C(1000);
    if (st->live_wall_last_us == 0u || now_us < st->live_wall_last_us) {
        st->live_wall_last_us = now_us;
        st->live_accum_us = 0u;
        st->live_tick_anchor_us = now_us;
        st->clk.last_ms = now_us / UINT64_C(1000);
        st->clk.accum_ms = 0u;
        return 0u;
    }
    st->live_accum_us += now_us - st->live_wall_last_us;
    st->live_wall_last_us = now_us;
    uint32_t due = 0u;
    while (st->live_accum_us >= tick_us && due < ARC_COOP_LIVE_MAX_CATCHUP_TICKS) {
        st->live_accum_us -= tick_us;
        due++;
    }
    if (due == ARC_COOP_LIVE_MAX_CATCHUP_TICKS && st->live_accum_us >= tick_us) {
        st->live_accum_us = 0u;
    }
    st->clk.sim_ms += (uint64_t)due * st->clk.tick_ms;
    st->clk.ticks += due;
    st->clk.last_ms = now_us / UINT64_C(1000);
    st->clk.accum_ms = st->live_accum_us / UINT64_C(1000);
    st->live_tick_anchor_us = (now_us >= st->live_accum_us)
        ? (now_us - st->live_accum_us) : now_us;
    return due;
}

static void real_map_advance_live(real_map_window_state *st)
{
    if (!st || !st->live) return;

    /* Keep scripted/discrete scroll contracts; glide only in live free-pan. */
    st->ctl.scroll_speed_px = (!st->coop && !st->ctl.p1_walk &&
                              st->clk.source == arc_time_monotonic_ms) ? 4 : 0;
    st->ctl.scroll_ease = (st->ctl.scroll_speed_px > 0);

    if (st->game_mode && st->game.screen != ARC_GAME_INGAME) {
        uint32_t due = real_map_advance_clock_due(st);
        uint64_t start_sim = st->clk.sim_ms - (uint64_t)due * st->clk.tick_ms;
        for (uint32_t i = 0; i < due; i++) {
            uint32_t t = (uint32_t)(start_sim + (uint64_t)(i + 1) * st->clk.tick_ms);
            arc_mkb_update(&st->mkb_p1, t, &st->bindings_p1, &st->act_q);
            arc_touch_update(&st->touch_p1, t, &st->act_q);
            int q_pad1 = st->act_q.len;
            arc_pad_update(&st->pad_p1, t, &st->bindings_p1, &st->act_q);
            for (int k = q_pad1; k < st->act_q.len; k++) {
                if (st->act_q.buf[k].type == ARC_ACT_CURSOR) {
                    st->p1_aim_seen = 1;
                }
            }
            for (int a = 0; a < st->act_q.len; a++) {
                if (st->act_q.buf[a].type == ARC_ACT_CURSOR) {
                    st->game.mouse_x = st->act_q.buf[a].x;
                    st->game.mouse_y = st->act_q.buf[a].y;
                } else if (st->act_q.buf[a].type == ARC_ACT_PRIMARY_DOWN) {
                    (void)game_handle_frontend_click(st, st->act_q.buf[a].x, st->act_q.buf[a].y);
                }
            }
            st->act_q.len = 0;
            if (st->game.screen == ARC_GAME_SPLASH) {
                st->game.splash_ticks++;
                if (st->game.splash_bik) {
                    /* ARC-25: frame advance runs on the stateless AV-sync
                     * plan. Clock master is the wired Bink Audio stream
                     * while it is actually being pulled; otherwise (no SDL,
                     * no audio device, mixer re-init) the sim-tick wall
                     * clock drives the same plan. The old splash_ticks/2
                     * heuristic is gone; the tick cap is only a safety net
                     * against absurd container metadata. */
                    arc_bik_avsync av;
                    uint32_t au_ms;
                    uint64_t clk_ms;
                    if (st->game.splash_ticks == 1u) {
                        game_splash_audio_start(&st->game);
                    }
                    au_ms = st->game.splash_au_open
                        ? arc_bik_audio_stream_elapsed_ms(&st->game.splash_au)
                        : 0u;
                    if (st->game.splash_au_open) {
                        /* ARC-25 review fix #2: a stream whose clock
                         * stopped advancing before the movie's end (voice
                         * wiped by a mixer re-init, dead audio device)
                         * must not freeze the splash on a frozen clock —
                         * after ~8 stalled ticks the wall clock takes over
                         * for good. A clock that reached the movie's total
                         * duration stays so avsync done() still fires. The
                         * stream's eof flag is deliberately NOT read here:
                         * the audio thread writes it; only the atomic
                         * out_frames clock crosses threads. */
                        arc_bik_info sbi;
                        uint32_t total_ms = 0u;
                        if (arc_bik_get_info(st->game.splash_bik, &sbi) ==
                                ARC_FMT_OK &&
                            sbi.frame_count > 0u && sbi.fps_num > 0u) {
                            uint64_t t = ((uint64_t)sbi.frame_count * 1000u *
                                              (uint64_t)sbi.fps_den +
                                          (uint64_t)sbi.fps_num - 1u) /
                                         (uint64_t)sbi.fps_num;
                            total_ms = t > 0xFFFFFFFFu
                                ? 0xFFFFFFFFu : (uint32_t)t;
                        }
                        if (au_ms < total_ms) {
                            if (au_ms != st->game.splash_au_last_ms) {
                                st->game.splash_au_stalled = 0;
                                st->game.splash_au_last_ms = au_ms;
                            } else {
                                st->game.splash_au_stalled++;
                                if (st->game.splash_au_stalled > 8) {
                                    au_ms = 0u;
                                }
                            }
                        }
                    }
                    if (st->game.splash_bik_player) {
                        clk_ms = arc_bik_player_elapsed_ms(st->game.splash_bik_player);
                    } else if (au_ms > 0u) {
                        clk_ms = (uint64_t)au_ms;
                    } else {
                        clk_ms = (uint64_t)st->game.splash_ticks *
                                 (uint64_t)st->clk.tick_ms;
                    }
                    if (clk_ms > 0xFFFFFFFFu) { clk_ms = 0xFFFFFFFFu; }
                    if (arc_bik_avsync_plan(st->game.splash_bik,
                                            (uint32_t)clk_ms, &av) ==
                            ARC_FMT_OK) {
                        st->game.splash_bik_frame = av.present_frame;
                        if (av.done || st->game.splash_ticks > 36000u) {
                            st->game.screen = ARC_GAME_MAIN_MENU;
                        }
                    } else if (st->game.splash_ticks > 90u) {
                        st->game.screen = ARC_GAME_MAIN_MENU;
                    }
                } else if (st->game.splash_ticks > 90u) {
                    st->game.screen = ARC_GAME_MAIN_MENU;
                }
            }
        }
        return;
    }

    uint32_t due = real_map_advance_clock_due(st);
    uint64_t start_sim = st->clk.sim_ms - (uint64_t)due * st->clk.tick_ms;
    for (uint32_t i = 0; i < due; i++) {
        uint32_t t = (uint32_t)(start_sim + (uint64_t)(i + 1) * st->clk.tick_ms);
        arc_mkb_update(&st->mkb_p1, t, &st->bindings_p1, &st->act_q);
        if (st->coop) {
            arc_mkb_update(&st->mkb_p2, t, &st->bindings_p2, &st->act_q);
        }
        arc_touch_update(&st->touch_p1, t, &st->act_q);
        int q_pad1 = st->act_q.len;
        arc_pad_update(&st->pad_p1, t, &st->bindings_p1, &st->act_q);
        for (int k = q_pad1; k < st->act_q.len; k++) {
            if (st->act_q.buf[k].type == ARC_ACT_CURSOR) {
                st->p1_aim_seen = 1;
            }
        }
        if (st->coop) {
            arc_pad_update(&st->pad_p2, t, &st->bindings_p2, &st->act_q);
        }

        for (int a = 0; a < st->act_q.len; a++) {
            int p_idx = (st->act_q.buf[a].player == ARC_P2) ? 1 : 0;
            int pl = (p_idx == 1) ? ARC_COOP_OWNER_P2 : ARC_COOP_OWNER_P1;
            if (st->act_q.buf[a].type == ARC_ACT_CURSOR && p_idx == 0) {
                st->game.mouse_x = st->act_q.buf[a].x;
                st->game.mouse_y = st->act_q.buf[a].y;
            }
            if (st->hud_enabled) {
                if (st->act_q.buf[a].type == ARC_ACT_PRIMARY_DOWN) {
                    int ax = st->act_q.buf[a].x;
                    int ay = st->act_q.buf[a].y;
                    if (st->game_mode) {
                        int x_off = (st->render_w > 800) ? (st->render_w - 800) / 2 : 0;
                        if (st->hud_model.hp <= 0 && st->hud_model.max_hp > 0 && !st->hud_model.options_open) {
                            if (ax >= x_off + 200 && ax < x_off + 600) {
                                if (ay >= 256 && ay < 280) {
                                    st->hud_model.options_open = 0;
                                    st->game.load_from_ingame = 1;
                                    st->game.save_menu_mode = 0;
                                    st->game.load_cursor = 0;
                                    game_refresh_save_slots(&st->game);
                                    st->game.screen = ARC_GAME_LOAD_MENU;
                                } else if (ay >= 280 && ay < 312) {
                                    st->hud_model.options_open = 0;
                                    st->game.screen = ARC_GAME_MAIN_MENU;
                                }
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        if (st->game.pc_unconscious && st->hud_model.hp > 0 &&
                            !st->hud_model.options_open) {
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Dialogue floating reply click */
                        if (st->hud.story_mode == ARC_HUD_STORY_DIALOGUE &&
                            !st->hud_model.barter_open) {
                            int r_hit = arc_ui_hud_dlg_reply_hit(&st->hud, &st->hud_model,
                                                                 st->render_w, st->render_h, ax, ay);
                            if (r_hit >= 0 && (size_t)r_hit < st->hud_model.reply_count) {
                                game_npc_mark_met(&st->game, st->game.active_dlg_script_id);
                                (void)arc_campaign_dlg_choose(&st->game.camp, ARC_DLGRUN_P1, r_hit);
                                game_sync_dlg_to_hud(&st->game, &st->hud, &st->hud_model);
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Logbook sidebar tabs & page-turn corners click */
                        if (st->hud.story_mode == ARC_HUD_STORY_LOGBOOK) {
                            int lx = ax - x_off;
                            int py = 41;
                            if (lx >= 14 && lx <= 154 && ay >= py + 136 && ay < py + 362) {
                                int row = (ay - (py + 136)) / 74;
                                if (row >= 0 && row < 3) {
                                    st->hud_model.logbook_tab = row;
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (lx >= 690 && lx <= 758 && ay >= py + 40 && ay < py + 342) {
                                int tab_idx = (ay - (py + 40)) / 50;
                                if (tab_idx >= 0 && tab_idx < 6) {
                                    st->hud_model.logbook_tab = tab_idx / 2;
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (ay >= py + 302 && ay <= py + 340) {
                                if (lx >= 228 && lx <= 268) {
                                    st->hud_model.logbook_tab = (st->hud_model.logbook_tab + 2) % 3;
                                    st->hud_press_consumed[p_idx] = 1;
                                    continue;
                                }
                                if (lx >= 660 && lx <= 700) {
                                    st->hud_model.logbook_tab = (st->hud_model.logbook_tab + 1) % 3;
                                    st->hud_press_consumed[p_idx] = 1;
                                    continue;
                                }
                            }
                        }
                        /* World Map modal click -> travel (ARC-11 data table) */
                        if (st->hud_model.world_map_open) {
                            if (st->hud_model.world_enc_pending) {
                                int lx = ax - x_off;
                                int py = 41;
                                if (ay >= py + 14 && ay <= py + 48) {
                                    if (lx >= 230 && lx < 415) {
                                        game_travel_encounter_resolve(st, 0);
                                    } else if (lx >= 415 && lx <= 570) {
                                        game_travel_encounter_resolve(st, 1);
                                    }
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            const arc_travel_table *tt = game_travel_table();
                            int n_dest = tt->count;
                            if (n_dest > 6) n_dest = 6;
                            int lx = ax - x_off;
                            int py = 41;
                            if (lx >= 720 && lx <= 795 && ay >= py && ay <= py + 55) {
                                st->hud_model.world_map_open = 0;
                            } else if (lx >= 24 && lx <= 135 && ay >= py + 122 && ay <= py + 178) {
                                st->hud_model.world_map_open = 0;
                                st->hud_model.town_map_open = 1;
                                st->game.townmap_pan_u = 0;
                                st->game.townmap_pan_v = 0;
                                st->game.townmap_dirty = 1;
                            } else if (lx >= 694 && lx <= 760 && ay >= py + 308 && ay <= py + 374) {
                                game_travel_world_map(st, st->hud_model.world_map_cursor);
                            } else if (lx >= 26 && lx <= 132 && ay >= py + 196 && ay <= py + 252) {
                                st->hud_model.world_map_open = 0;
                                st->hud_model.town_map_open = 1;
                                st->game.townmap_dirty = 1;
                            } else if (lx >= 238 && lx <= 562 && ay >= py + 17 && ay <= py + 341) {
                                static const int k_wm_px[6] = { 74, 86, 148, 132, 108, 60 };
                                static const int k_wm_py[6] = { 142, 158, 122, 168, 184, 198 };
                                int best_pin = -1;
                                int best_d2 = 900;
                                uint32_t dm = st->game.world_map_discovered_mask;
                                for (int pi = 0; pi < n_dest; pi++) {
                                    if (dm != 0u && ((dm >> pi) & 1u) == 0u) continue;
                                    int px_pin = 238 + (k_wm_px[pi] * 324) / 254;
                                    int py_pin = py + 17 + (k_wm_py[pi] * 324) / 242;
                                    int dpx = lx - px_pin;
                                    int dpy = ay - py_pin;
                                    int d2 = dpx * dpx + dpy * dpy;
                                    if (d2 < best_d2) {
                                        best_d2 = d2;
                                        best_pin = pi;
                                    }
                                }
                                if (best_pin >= 0) {
                                    if (st->hud_model.world_map_cursor == best_pin) {
                                        game_travel_world_map(st, best_pin);
                                    } else {
                                        st->hud_model.world_map_cursor = best_pin;
                                        game_travel_update_plan(st);
                                    }
                                }
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Town Map modal click */
                        if (st->hud_model.town_map_open) {
                            int lx = ax - x_off;
                            int py = 41;
                            if (lx >= 720 && lx <= 795 && ay >= py && ay <= py + 55) {
                                st->hud_model.town_map_open = 0;
                            } else if (lx >= 24 && lx <= 135 && ay >= py + 122 && ay <= py + 178) {
                                st->game.townmap_zoom_out = !st->game.townmap_zoom_out;
                                st->game.townmap_pan_u = 0;
                                st->game.townmap_pan_v = 0;
                                st->game.townmap_dirty = 1;
                            } else if (lx >= 26 && lx <= 132 && ay >= py + 196 && ay <= py + 252) {
                                st->game.townmap_zoom_out = 1;
                                st->game.townmap_pan_u = 0;
                                st->game.townmap_pan_v = 0;
                                st->game.townmap_dirty = 1;
                            } else if (lx >= 694 && lx <= 760 && ay >= py + 308 && ay <= py + 374) {
                                st->hud_model.town_map_open = 0;
                                game_world_map_open(st);
                            } else if (lx >= 525 && lx < 653 && ay >= py + 353 && ay < py + 385) {
                                int flt = (lx - 525) / 32 + 1;
                                st->hud_model.town_map_filter =
                                    (st->hud_model.town_map_filter == flt) ? 0 : flt;
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Written Media Reader modal click */
                        if (st->hud_model.written_open) {
                            int lx = ax - x_off;
                            int py = 41;
                            if (lx >= 12 && lx <= 122 && ay >= py + 132 && ay < py + 132 + 4 * 48) {
                                st->hud_model.written_page = (ay - (py + 132)) / 48;
                            } else if (ay >= py + 345 && ay <= py + 390 && lx >= 158 && lx <= 200) {
                                st->hud_model.written_page = (st->hud_model.written_page + 3) & 3;
                            } else if (ay >= py + 345 && ay <= py + 390 && lx >= 735 && lx <= 785) {
                                st->hud_model.written_page = (st->hud_model.written_page + 1) & 3;
                            } else if (lx >= 720 && lx <= 795 && ay >= py && ay <= py + 55) {
                                st->hud_model.written_open = 0;
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Barter / Trading modal click */
                        if (st->hud_model.barter_open) {
                            int lx = ax - x_off;
                            int py = 41;
                            size_t bcnt = (st->hud_model.barter_count > 0)
                                              ? st->hud_model.barter_count
                                              : ARC_UI_BARTER_ITEMS;
                            if (bcnt > ARC_UI_BARTER_ITEMS) bcnt = ARC_UI_BARTER_ITEMS;
                            int b_hit = arc_ui_hud_barter_grid_hit_model(&st->hud, &st->hud_model, st->render_w, ax, ay);
                            int p_hit = arc_ui_hud_inv_grid_hit_model(&st->hud, &st->hud_model, st->render_w, ax, ay, 1);
                            if (lx >= 312 && lx <= 340 && ay >= py + 117 && ay <= py + 146) {
                                game_close_barter_modal(&st->game, &st->hud, &st->hud_model);
                            } else if (lx >= 282 && lx <= 310 && ay >= py + 117 && ay <= py + 146) {
                                game_handle_key_or_pad(st, ARC_KEY_ENTER, 0);
                            } else if (b_hit >= 0 && (size_t)b_hit < bcnt) {
                                st->hud_model.barter_cursor = b_hit;
                                game_handle_key_or_pad(st, ARC_KEY_ENTER, 0);
                            } else if (p_hit >= 0 && (size_t)p_hit < st->hud_model.inv_count) {
                                (void)game_barter_sell_inv_slot(st, p_hit);
                            } else if (lx >= 706 && lx <= 788 && ay >= py + 234 && ay <= py + 278) {
                                game_handle_key_or_pad(st, ARC_KEY_G, 0);
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Fate Point Popup click */
                        if (st->hud_model.fate_open) {
                            int lx = ax - x_off;
                            if (lx >= 140 && lx <= 390 && ay >= 44 && ay < 44 + 12 * 18) {
                                int r = (ay - 44) / 18;
                                if (r >= 0 && r < 12) {
                                    st->hud_model.fate_cursor = r;
                                    game_handle_key_or_pad(st, ARC_KEY_ENTER, 0);
                                }
                            } else {
                                st->hud_model.fate_open = 0;
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Follower Command Menu click */
                        if (st->hud_model.follower_menu_open) {
                            if (ax >= 54 && ax <= 190 && ay >= 58 && ay < 58 + 8 * 16) {
                                int r = (ay - 58) / 16;
                                if (r >= 0 && r < 8) {
                                    st->hud_model.follower_menu_cursor = r;
                                    game_handle_key_or_pad(st, ARC_KEY_ENTER, 0);
                                }
                            } else {
                                st->hud_model.follower_menu_open = 0;
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Quick-Cast Spell Rollout click */
                        if (st->hud_model.spell_rollout_open) {
                            int lx = ax - x_off;
                            int ry = st->render_h - 159 - 107;
                            if (lx >= 275 && lx <= 685 && ay >= ry && ay < ry + 107) {
                                int spg = st->hud_model.spell_rollout_page & 3;
                                int pcnt = (spg == 3) ? 1 : 5;
                                /* 5 native slots in spell_ro.art at x = 89 + 50*s (32 wide) */
                                int rel = lx - (275 + 89);
                                if (lx >= 280 && lx < 360) {
                                    spg = (spg + 3) & 3;
                                    st->hud_model.spell_rollout_page = spg;
                                    if (spg == 3 && st->hud_model.spell_rollout_cursor >= 1)
                                        st->hud_model.spell_rollout_cursor = 0;
                                } else if (lx > 610 && lx <= 680) {
                                    spg = (spg + 1) & 3;
                                    st->hud_model.spell_rollout_page = spg;
                                    if (spg == 3 && st->hud_model.spell_rollout_cursor >= 1)
                                        st->hud_model.spell_rollout_cursor = 0;
                                } else {
                                    int s = (rel >= 0 && (rel % 50) < 34) ? (rel / 50) : -1;
                                    if (s >= 0 && s < pcnt) {
                                        st->hud_model.spell_rollout_cursor = s;
                                        game_handle_key_or_pad(st, ARC_KEY_ENTER, 0);
                                    }
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            st->hud_model.spell_rollout_open = 0;
                        }
                        /* Active Skill Rollout click */
                        if (st->hud_model.skill_rollout_open) {
                            int lx = ax - x_off;
                            int ry = st->render_h - 159 - 107;
                            if (lx >= 275 && lx <= 685 && ay >= ry && ay < ry + 107) {
                                /* Skill slot pairs under the 4 brackets of skill_rot.art (28 wide) */
                                static const int k_skl_cx[4] = { 107, 170, 233, 296 };
                                int s = -1;
                                for (int si = 0; si < 8; si++) {
                                    int sx0 = 275 + k_skl_cx[si / 2] + ((si & 1) ? 1 : -29);
                                    if (lx >= sx0 && lx < sx0 + 28) { s = si; break; }
                                }
                                if (s >= 0 && s < 8) {
                                    st->hud_model.skill_rollout_cursor = s;
                                    game_handle_key_or_pad(st, ARC_KEY_ENTER, 0);
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            st->hud_model.skill_rollout_open = 0;
                        }
                        /* Sleep / Rest modal click */
                        if (st->hud_model.sleep_open) {
                            int lx = ax - x_off;
                            int py = 41;
                            /* Option rows inside sleep_base.art (x_off+300..498, py+71+28*s, 20 tall) */
                            if (lx >= 300 && lx <= 498 && ay >= py + 71 && ay < py + 71 + 4 * 28 &&
                                ((ay - (py + 71)) % 28) < 22) {
                                int s_opt = (ay - (py + 71)) / 28;
                                if (s_opt >= 0 && s_opt < 4) {
                                    st->hud_model.sleep_cursor = s_opt;
                                    game_execute_sleep(st, s_opt);
                                }
                            } else if (lx >= 18 && lx < 56 && ay >= py + 241 && ay < py + 278) {
                                /* done_big.art socket: rest with the highlighted option */
                                game_execute_sleep(st, st->hud_model.sleep_cursor);
                            } else if (lx >= 87 && lx < 125 && ay >= py + 242 && ay < py + 279) {
                                /* cncl_big.art socket */
                                st->hud_model.sleep_open = 0;
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Schematics / Crafting modal click */
                        if (st->hud_model.schematics_open) {
                            int lx = ax - x_off;
                            int py = 41;
                            if (lx >= 720 && lx <= 795 && ay >= py && ay <= py + 55) {
                                st->hud_model.schematics_open = 0;
                            } else if (lx >= 14 && lx <= 172 && ay >= py + 125 && ay < py + 125 + 4 * 49 &&
                                       ((ay - (py + 125)) % 49) < 42) {
                                int d_idx = (ay - (py + 125)) / 49;
                                if (d_idx >= 0 && d_idx < 4) {
                                    int spage = (st->hud_model.schematics_cursor >= 4) ? 4 : 0;
                                    st->hud_model.schematics_cursor = spage + d_idx;
                                }
                            } else if (lx >= 707 && lx <= 758 && ay >= py + 17 && ay < py + 17 + 8 * 45) {
                                int t_idx = (ay - (py + 17)) / 45;
                                if (t_idx >= 0 && t_idx < 8) {
                                    st->hud_model.schematics_cursor = t_idx;
                                }
                            } else if (lx >= 70 && lx <= 134 && ay >= py + 330 && ay <= py + 390) {
                                game_craft_schematic(st);
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Loot / Container modal click */
                        if (st->hud_model.loot_open) {
                            int lx = ax - x_off;
                            int py = 41;
                            if (lx >= 288 && lx <= 352 && ay >= py + 18 && ay <= py + 78) {
                                game_take_loot_item(st, 1);
                            } else if (lx >= 22 && lx <= 334 && ay >= py + 120 && ay < py + 120 + 6 * 36) {
                                int l_idx = (ay - (py + 120)) / 36;
                                if (l_idx >= 0 && (size_t)l_idx < st->hud_model.loot_count) {
                                    st->hud_model.loot_cursor = l_idx;
                                    game_take_loot_item(st, 0);
                                }
                            } else if (ay < py || ay >= py + 400 ||
                                       (lx >= 756 && lx <= 796 && ay >= py && ay <= py + 44)) {
                                st->hud_model.loot_open = 0;
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* In-game Options modal click */
                        if (st->hud_model.options_open) {
                            int lx = ax - x_off;
                            for (int oi = 0; oi < 10; oi++) {
                                int col_idx = oi & 1;
                                int row_idx = oi / 2;
                                int sx = (col_idx == 0) ? 260 : 530;
                                int sy = 41 + 72 + row_idx * 62;
                                if (lx >= sx && lx <= sx + 213 && ay >= sy && ay <= sy + 56) {
                                    st->hud_model.options_cursor = oi;
                                    game_handle_key_or_pad(st, ARC_KEY_ENTER, 0);
                                    break;
                                }
                            }
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                        /* Inventory overlay click -> paperdoll unequip or backpack select/equip/use/drop item */
                        if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY) {
                            int lx = ax - x_off;
                            int ly = ay - 41;
                            int pslot = arc_ui_hud_pdoll_slot_hit(st->render_w, ax, ay);
                            if (pslot >= 0 && pslot < 9) {
                                if (st->hud.layout.overlay_owner == ARC_COOP_OWNER_P2) {
                                    if (pslot == 0) {
                                        st->hud_model.status_line = "Virgil's Staff is bound to Virgil.";
                                    } else if (pslot == 1) {
                                        st->hud_model.status_line = "Virgil's Robes are bound to Virgil.";
                                    }
                                    st->hud_press_consumed[p_idx] = 1;
                                    continue;
                                }
                                game_equipment_slot slots[9];
                                game_equipment_slots(&st->game, &st->hud_model, slots);
                                const char *name = *slots[pslot].name;
                                if (name && name[0]) {
                                    snprintf(st->game.status_buf, sizeof st->game.status_buf,
                                             "Unequipped %s.", name);
                                    game_clear_equipment_slot(&st->game, &st->hud_model, &st->rms_vfs.rms, slots, pslot);
                                    game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
                                    st->hud_model.status_line = st->game.status_buf;
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            int ghit = arc_ui_hud_inv_grid_hit_model(&st->hud, &st->hud_model, st->render_w, ax, ay, 1);
                            if (ghit >= 0 && (size_t)ghit < st->hud_model.inv_count) {
                                st->hud_model.inv_cursor = ghit;
                                game_use_inventory_item(st, ghit);
                                game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (lx >= 708 && lx <= 788 && ly >= 286 && ly <= 329) {
                                if (arc_ui_hud_inv_slot_visible(&st->hud, &st->hud_model,
                                                                st->hud_model.inv_cursor)) {
                                    game_use_inventory_item(st, st->hud_model.inv_cursor);
                                    game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (lx >= 708 && lx <= 788 && ly >= 340 && ly <= 383) {
                                int d_idx = st->hud_model.inv_cursor;
                                if (d_idx >= 0 && (size_t)d_idx < st->hud_model.inv_count &&
                                    arc_ui_hud_inv_slot_visible(&st->hud, &st->hud_model, d_idx)) {
                                    arc_game_session *dgs = &st->game;
                                    uint32_t duid = dgs->inv_uids[d_idx];
                                    int32_t h = duid != 0 && dgs->invw ? arc_inv_find_uid(dgs->invw, duid) : 0;
                                    const char *ditem = st->hud_model.inv_items[d_idx];
                                    int is_ring = (h != 0 && arc_inv_pro_id(dgs->invw, h) == 2804) ||
                                                  (ditem && strcmp(ditem, "Strange Engraved Ring") == 0);
                                    if (is_ring) {
                                        st->hud_model.status_line = "You feel reluctant to part with that strange engraved ring.";
                                    } else {
                                        size_t di = 0;
                                        while (di < ARC_GAME_MAX_GROUND_DROPS && dgs->ground_drops[di].active) di++;
                                        if (di == ARC_GAME_MAX_GROUND_DROPS) {
                                            st->hud_model.status_line = "No room on the ground here.";
                                        } else {
                                            char dname[64];
                                            snprintf(dname, sizeof dname, "%s", st->hud_model.inv_items[d_idx]);
                                            int32_t dqty = (h != 0) ? arc_inv_quantity(dgs->invw, h) : 1;
                                            if (dqty < 1) dqty = 1;
                                            if (duid == 0 || (h != 0 && arc_inv_remove(dgs->invw, h) == ARC_INV_OK)) {
                                                dgs->ground_drops[di].uid = duid;
                                                dgs->ground_drops[di].pro_id = h != 0 ? arc_inv_pro_id(dgs->invw, h) : 0;
                                                dgs->ground_drops[di].qty = dqty;
                                                dgs->ground_drops[di].map_id =
                                                    (dgs->active_map_id > 0) ? dgs->active_map_id : 5000;
                                                int drop_tx = game_p1x(st);
                                                int drop_ty = game_p1y(st);
                                                game_find_drop_tile(st, drop_tx, drop_ty, &drop_tx, &drop_ty);
                                                dgs->ground_drops[di].tx = drop_tx;
                                                dgs->ground_drops[di].ty = drop_ty;
                                                snprintf(dgs->ground_drops[di].name, sizeof dgs->ground_drops[di].name,
                                                         "%s", dname);
                                                dgs->ground_drops[di].active = 1;
                                                if (duid != 0) {
                                                    game_inv_view_remove_uid(dgs, &st->hud_model, duid);
                                                } else {
                                                    game_inv_view_remove_idx(dgs, &st->hud_model, (size_t)d_idx);
                                                }
                                                snprintf(dgs->status_buf, sizeof dgs->status_buf, "Dropped %s.", dname);
                                                st->hud_model.status_line = dgs->status_buf;
                                            }
                                        }
                                    }
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                        }
                        /* In-game Character Sheet click -> spend CP / switch tabs */
                        if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER) {
                            if (game_handle_char_editor_click(st, ax - x_off, ay, 41)) {
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                        }
                        /* Bottom HUD (intbotom.art 800x159 at render_h - 159): hotkeys, quickbar & action circles */
                        if (!st->hud.layout.cfg.compact_ui && ay >= st->render_h - 159) {
                            int lx = ax - x_off;
                            int by = st->render_h - 159;
                            /* Top 10 32x32 Hotkey Icon Slots in intbotom.art (y = by + 2..34) */
                            if (ay >= by + 2 && ay <= by + 34 && lx >= 198 && lx < 606) {
                                static const int k_hk_x[10] = { 198, 237, 276, 315, 354, 418, 456, 495, 534, 573 };
                                for (int h = 0; h < 10; h++) {
                                    if (lx >= k_hk_x[h] && lx < k_hk_x[h] + 32) {
                                        if ((size_t)h < st->hud_model.inv_count) {
                                            game_use_inventory_item(st, h);
                                            if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY)
                                                game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
                                        }
                                        st->hud_press_consumed[p_idx] = 1;
                                        break;
                                    }
                                }
                                if (st->hud_press_consumed[p_idx]) continue;
                            }
                            if (st->hud.story_mode != ARC_HUD_STORY_DIALOGUE &&
                                ay >= by + 104 && ay <= by + 126 &&
                                lx >= 206 && lx < 206 + 6 * 64) {
                                int q = (lx - 206) / 64;
                                if (q >= 0 && (size_t)q < st->hud_model.inv_count) {
                                    game_use_inventory_item(st, q);
                                    if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY)
                                        game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            /* Left circle (86, 16, 40x40): Combat button */
                            if (lx >= 86 && lx < 126 && ay >= by + 16 && ay < by + 56) {
                                game_toggle_combat_mode(st);
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            /* Right 3 staggered circular buttons on intbotom.art:
                             * Top-Right (693, 15, 40x40)    -> Quick-Cast Spell Rollout (spell_ro.art)
                             * Middle-Left (649, 53, 40x40)  -> Active Skill Rollout (skill_rot.art)
                             * Bottom-Right (693, 98, 40x40) -> Schematics (schematic_base.art) */
                            if (lx >= 693 && lx < 733 && ay >= by + 15 && ay < by + 55) {
                                if (!st->hud_model.spell_rollout_open) game_close_overlays_for_modal(st);
                                st->hud_model.skill_rollout_open = 0;
                                st->hud_model.spell_rollout_open = !st->hud_model.spell_rollout_open;
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (lx >= 649 && lx < 689 && ay >= by + 53 && ay < by + 93) {
                                if (!st->hud_model.skill_rollout_open) game_close_overlays_for_modal(st);
                                st->hud_model.spell_rollout_open = 0;
                                st->hud_model.skill_rollout_open = !st->hud_model.skill_rollout_open;
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (lx >= 693 && lx < 733 && ay >= by + 98 && ay < by + 138) {
                                if (st->hud_model.schematics_open) {
                                    st->hud_model.schematics_open = 0;
                                } else {
                                    game_close_overlays_for_modal(st);
                                    game_open_schematics_modal(st);
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            /* Bottom-left 2 action buttons below clock (Heal skill & End Turn / Rest) */
                            if (lx >= 65 && lx < 103 && ay >= by + 105 && ay < by + 143) {
                                game_use_heal_skill(st);
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (lx >= 111 && lx < 149 && ay >= by + 105 && ay < by + 143) {
                                if (st->hud_model.combat_tb) {
                                    game_end_tb_turn(st);
                                } else {
                                    if (!st->hud_model.sleep_open) game_close_overlays_for_modal(st);
                                    st->hud_model.sleep_open = !st->hud_model.sleep_open;
                                }
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            /* Any other click on the solid intbotom.art bar should not click world tiles behind it */
                            if (lx >= 0 && lx < 800) {
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                        }
                        /* Top bar (inttop.art 800x41) buttons */
                        if (!st->hud.layout.cfg.compact_ui && ay >= 0 && ay < 41) {
                            if (st->hud.story_mode == ARC_HUD_STORY_DIALOGUE ||
                                st->hud_model.barter_open) {
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            int tx = ax - x_off;
                            /* Left 4 34x34 sockets: CHAR (4..38), INV (41..75), MAP (78..112), LOG (115..149) */
                            if (tx >= 4 && tx < 39) {
                                game_exec_pad_cmd(st, pl, ARC_CMD_CHARACTER);
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (tx >= 41 && tx < 76) {
                                game_exec_pad_cmd(st, pl, ARC_CMD_INVENTORY);
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (tx >= 78 && tx < 113) {
                                if (!st->hud_model.town_map_open) game_close_overlays_for_modal(st);
                                st->hud_model.world_map_open = 0;
                                st->hud_model.town_map_open = !st->hud_model.town_map_open;
                                st->game.townmap_pan_u = 0;
                                st->game.townmap_pan_v = 0;
                                st->game.townmap_dirty = 1;
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            if (tx >= 115 && tx < 150) {
                                game_exec_pad_cmd(st, pl, ARC_CMD_LOGBOOK);
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            /* Fate Point counter + button (x = 158..214) */
                            if (tx >= 158 && tx < 214) {
                                if (!st->hud_model.fate_open) game_close_overlays_for_modal(st);
                                st->hud_model.fate_open = !st->hud_model.fate_open;
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            /* Top-bar maintained spell slots (x = 226..536): click to cancel */
                            if (tx >= 226 && tx < 536 && st->hud_model.maintained_spell_count > 0) {
                                int rel = tx - 226;
                                int mslot = rel / 63;
                                if (mslot >= 0 && mslot < st->hud_model.maintained_spell_count &&
                                    (rel % 63) < 54) {
                                    int sid = st->hud_model.maintained_spell_ids[mslot];
                                    if (arc_mt_combat_stop_spell(game_cb(&st->game),
                                                                 &st->game.camp.mt_state,
                                                                 GAME_CB_PC_ID, sid) == ARC_MT_OK) {
                                        game_sync_maintained_hud(&st->game, &st->hud_model);
                                        st->hud_model.status_line = "Cancelled maintained spell.";
                                        game_spawn_float_text(st, game_p1x(st), game_p1y(st),
                                                              "SPELL ENDED", 0xFFB8C8FFu);
                                    }
                                    st->hud_press_consumed[p_idx] = 1;
                                    continue;
                                }
                            }
                            /* Hourglass / Pass Time button (x = 560..594) */
                            if (tx >= 560 && tx < 594) {
                                if (!st->hud_model.sleep_open) game_close_overlays_for_modal(st);
                                st->hud_model.sleep_open = !st->hud_model.sleep_open;
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                            /* Right 21x21 Combat mode indicator circle (x = 604..627) */
                            if (tx >= 604 && tx < 627) {
                                game_toggle_combat_mode(st);
                                st->hud_press_consumed[p_idx] = 1;
                                continue;
                            }
                        }
                        /* Follower portrait click -> toggle Follower Command Context Menu */
                        if (!st->hud.layout.cfg.compact_ui &&
                            st->hud_model.show_follower_hud &&
                            ax >= 8 && ax <= 48 &&
                            ay >= 46 && ay <= 98) {
                            if (!st->hud_model.follower_menu_open) game_close_overlays_for_modal(st);
                            st->hud_model.follower_menu_open = !st->hud_model.follower_menu_open;
                            st->hud_press_consumed[p_idx] = 1;
                            continue;
                        }
                    }
                    int consumed = 0;
                    arc_ui_hud_click(&st->hud, st->render_w, st->render_h,
                                     ax, ay, pl, &consumed);
                    st->hud_press_consumed[p_idx] = consumed;
                    if (consumed) {
                        continue;
                    }
                    /* World viewport click -> check if clicking an NPC, corpse, item, or enemy */
                    if (st->game_mode && p_idx == 0) {
                        int wtx = 0, wty = 0;
                        arc_scene_proj pick_proj = st->rms_vfs.rms.scene.proj;
                        arc_coop_cam pick_cam = arc_scene_camera(&st->rms_vfs.rms.scene);
                        if (st->last_render_valid) {
                            pick_proj.origin_x_px = st->last_render_ox;
                            pick_proj.origin_y_px = st->last_render_oy;
                            pick_cam = st->last_render_cam;
                        }
                        if (arc_scene_screen_to_tile(&pick_proj, pick_cam, ax, ay, &wtx, &wty) == 0) {
                            int p1x = game_p1x(st);
                            int p1y = game_p1y(st);
                            int best_hm = -1;
                            int best_hm_d = 999999;
                            size_t hmn = st->rms_vfs.mob_count;
                            if (hmn > ARC_GAME_MAX_MOBS) hmn = ARC_GAME_MAX_MOBS;
                            for (size_t mi = 0; mi < hmn; mi++) {
                                const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
                                if (st->rms_vfs.rms.adapter.skip_mob_active &&
                                    m->tx == st->rms_vfs.rms.adapter.skip_mob_tx &&
                                    m->ty == st->rms_vfs.rms.adapter.skip_mob_ty) {
                                    continue;
                                }
                                if (m->tx < 0) continue;
                                if (m->object_type == ARC_OBJ_TYPE_NPC &&
                                    st->game.mob_hp[mi] > 0 &&
                                    (m->dialog_script_id <= 0 || st->game.cb_mob_actor[mi] != 0u)) {
                                    int mdx = m->tx - wtx; if (mdx < 0) mdx = -mdx;
                                    int mdy = m->ty - wty; if (mdy < 0) mdy = -mdy;
                                    int md = (mdx > mdy) ? mdx : mdy;
                                    if (md <= 1 && md < best_hm_d) {
                                        best_hm_d = md;
                                        best_hm = (int)mi;
                                    }
                                }
                            }
                            int pending_is_attack = 0;
                            int pending_tx = wtx;
                            int pending_ty = wty;
                            if (best_hm >= 0) {
                                const arc_map_mob_meta *hm_m = &st->rms_vfs.mob_meta[best_hm];
                                int32_t p1_rng = game_p1_attack_range(&st->game);
                                if (game_actor_in_attack_range(game_los_walk_win(st), p1x, p1y, hm_m->tx, hm_m->ty, p1_rng)) {
                                    (void)game_interact_at_tile(st, hm_m->tx, hm_m->ty, 1);
                                    st->game.has_pending_interact = 0;
                                    st->game.pending_interact_is_attack = 0;
                                    st->hud_press_consumed[p_idx] = 1;
                                    continue;
                                }
                                pending_is_attack = 1;
                                pending_tx = hm_m->tx;
                                pending_ty = hm_m->ty;
                            } else {
                                int dx = wtx - p1x; if (dx < 0) dx = -dx;
                                int dy = wty - p1y; if (dy < 0) dy = -dy;
                                int dist_to_click = (dx > dy) ? dx : dy;
                                if (dist_to_click <= 2 && game_interact_at_tile(st, wtx, wty, 1)) {
                                    st->game.has_pending_interact = 0;
                                    st->game.pending_interact_is_attack = 0;
                                    st->hud_press_consumed[p_idx] = 1;
                                    continue;
                                }
                            }
                            {
                                uint32_t click_now = (uint32_t)st->clk.sim_ms;
                                int cdx = wtx - st->game.last_world_click_tx;
                                if (cdx < 0) cdx = -cdx;
                                int cdy = wty - st->game.last_world_click_ty;
                                if (cdy < 0) cdy = -cdy;
                                if (st->game.last_world_click_ms != 0u &&
                                    (uint32_t)(click_now - st->game.last_world_click_ms) <= 400u &&
                                    cdx <= 2 && cdy <= 2) {
                                    st->game.p1_click_run = 1u;
                                } else {
                                    st->game.p1_click_run = 0u;
                                }
                                st->game.last_world_click_ms = click_now;
                                st->game.last_world_click_tx = wtx;
                                st->game.last_world_click_ty = wty;
                            }
                            /* If clicking a distant object or blocked tile, walk to nearest walkable neighbor */
                            st->game.has_pending_interact = 1;
                            st->game.pending_interact_is_attack = pending_is_attack;
                            st->game.pending_interact_tx  = pending_tx;
                            st->game.pending_interact_ty  = pending_ty;
                            if (st->rms_vfs.rms.scene.prov.walkable &&
                                !st->rms_vfs.rms.scene.prov.walkable(st->rms_vfs.rms.scene.prov.ctx, wtx, wty)) {
                                int best_nx = wtx, best_ny = wty, best_nd = 999999;
                                for (int r = 1; r <= 3; r++) {
                                    for (int oy = -r; oy <= r; oy++) {
                                        for (int ox = -r; ox <= r; ox++) {
                                            int nx = wtx + ox;
                                            int ny = wty + oy;
                                            if (st->rms_vfs.rms.scene.prov.walkable(st->rms_vfs.rms.scene.prov.ctx, nx, ny)) {
                                                int dpx = nx - p1x; if (dpx < 0) dpx = -dpx;
                                                int dpy = ny - p1y; if (dpy < 0) dpy = -dpy;
                                                int nd = r * 100 + dpx + dpy;
                                                if (nd < best_nd) {
                                                    best_nd = nd;
                                                    best_nx = nx;
                                                    best_ny = ny;
                                                }
                                            }
                                        }
                                    }
                                    if (best_nd < 999999) break;
                                }
                                int sx = 0, sy = 0;
                                arc_scene_tile_to_screen(&st->rms_vfs.rms.scene.proj,
                                                         arc_scene_camera(&st->rms_vfs.rms.scene),
                                                         best_nx, best_ny, 0, 0, &sx, &sy);
                                st->act_q.buf[a].x = sx;
                                st->act_q.buf[a].y = sy;
                            }
                        }
                    }
                } else if (st->hud_press_consumed[p_idx]) {
                    if (st->act_q.buf[a].type == ARC_ACT_DRAG_BEGIN ||
                        st->act_q.buf[a].type == ARC_ACT_DRAG_MOVE ||
                        st->act_q.buf[a].type == ARC_ACT_DRAG_END) {
                        continue;
                    }
                    if (st->act_q.buf[a].type == ARC_ACT_PRIMARY_UP) {
                        st->hud_press_consumed[p_idx] = 0;
                        continue;
                    }
                } else if (st->act_q.buf[a].type == ARC_ACT_PRIMARY_UP) {
                    int consumed = 0;
                    arc_ui_hud_click(&st->hud, st->render_w, st->render_h,
                                     st->act_q.buf[a].x, st->act_q.buf[a].y, pl, &consumed);
                    if (consumed) {
                        continue;
                    }
                } else if (st->act_q.buf[a].type == ARC_ACT_SECONDARY_DOWN &&
                           st->game_mode && st->game.screen == ARC_GAME_INGAME) {
                    st->game.has_pending_interact = 0;
                    st->game.pending_interact_is_attack = 0;
                    if (st->hud_model.town_map_open) {
                        st->hud_model.town_map_open = 0;
                        continue;
                    } else if (st->hud_model.world_map_open && !st->hud_model.world_enc_pending) {
                        st->hud_model.world_map_open = 0;
                        continue;
                    } else if (st->hud_model.written_open) {
                        st->hud_model.written_open = 0;
                        continue;
                    } else if (st->hud_model.barter_open) {
                        game_close_barter_modal(&st->game, &st->hud, &st->hud_model);
                        continue;
                    } else if (st->hud_model.fate_open) {
                        st->hud_model.fate_open = 0;
                        continue;
                    } else if (st->hud_model.follower_menu_open) {
                        st->hud_model.follower_menu_open = 0;
                        continue;
                    } else if (st->hud_model.spell_rollout_open) {
                        st->hud_model.spell_rollout_open = 0;
                        continue;
                    } else if (st->hud_model.skill_rollout_open) {
                        st->hud_model.skill_rollout_open = 0;
                        continue;
                    } else if (st->hud_model.sleep_open) {
                        st->hud_model.sleep_open = 0;
                        continue;
                    } else if (st->hud_model.schematics_open) {
                        st->hud_model.schematics_open = 0;
                        continue;
                    } else if (st->hud_model.loot_open) {
                        st->hud_model.loot_open = 0;
                        continue;
                    } else if (st->hud_model.options_open) {
                        st->hud_model.options_open = 0;
                        continue;
                    } else if (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE ||
                               st->hud.story_mode == ARC_HUD_STORY_LOGBOOK) {
                        st->hud.story_mode = ARC_HUD_STORY_NONE;
                        st->hud_model.story_mode = ARC_HUD_STORY_NONE;
                        (void)arc_ui_hud_key(&st->hud, ARC_COOP_OWNER_P1, ARC_KEY_ESC);
                        continue;
                    }
                }
            }
            if (st->coop && st->act_q.buf[a].type == ARC_ACT_CURSOR &&
                st->act_q.buf[a].player == ARC_P2) {
                st->p2_aim_seen = 1;
            }
            arc_realmap_ctl_action(&st->ctl, &st->act_q.buf[a]);
        }
        st->act_q.len = 0;

        arc_coop_move pad_p1 = arc_coop_live_move(&st->live_in, ARC_P1);
        arc_coop_move pad_p2 = arc_coop_live_move(&st->live_in, ARC_P2);
        if (st->game_mode) {
            int ui_modal_paused = (st->hud.story_mode != ARC_HUD_STORY_NONE) ||
                                  game_any_hud_modal_open(&st->hud_model) ||
                                  (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE);
            int orig_modal_paused = ui_modal_paused;
            arc_coop_move orig_kb2 = st->ctl.kb_move[ARC_P2];
            if (st->clk.source != arc_time_monotonic_ms) {
                /* Convert screen-space stick/WASD/Arrow movement into isometric tile steps for both P1 and P2 */
                uint32_t step_div = (st->clk.tick_ms <= 10u) ? 8u : 5u;
                uint32_t idle_tail = 4u;
                uint32_t sub_tick = 0u;
                if (ui_modal_paused) {
                    pad_p1.dx = 0; pad_p1.dy = 0;
                    pad_p2.dx = 0; pad_p2.dy = 0;
                    st->ctl.kb_move[ARC_P1].dx = 0; st->ctl.kb_move[ARC_P1].dy = 0;
                    st->ctl.kb_move[ARC_P2].dx = 0; st->ctl.kb_move[ARC_P2].dy = 0;
                    st->game.step_d1x = 0; st->game.step_d1y = 0;
                    st->game.step_d2x = 0; st->game.step_d2y = 0;
                } else {
                if ((st->coop || st->game.virgil_joined) && st->hud_model.p2_hp <= 0) {
                    arc_real_map_scene *rms = &st->rms_vfs.rms;
                    if (rms->scene.coop.p2 != ARC_COOP_SPECTATE) {
                        arc_coop_wait_here(&rms->scene.coop);
                    }
                    pad_p2.dx = 0; pad_p2.dy = 0;
                    st->ctl.kb_move[ARC_P2].dx = 0; st->ctl.kb_move[ARC_P2].dy = 0;
                    st->ctl.p2_has_target = 0; st->ctl.p2_has_path = 0;
                    st->game.step_d2x = 0; st->game.step_d2y = 0;
                }
                if (pad_p1.dx != 0 || pad_p1.dy != 0) {
                    int itx = 0, ity = 0;
                    screen_dir_to_iso_step(pad_p1.dx, pad_p1.dy, &itx, &ity);
                    pad_p1.dx = (int8_t)itx;
                    pad_p1.dy = (int8_t)ity;
                }
                if (st->ctl.kb_move[ARC_P1].dx != 0 || st->ctl.kb_move[ARC_P1].dy != 0) {
                    int itx = 0, ity = 0;
                    screen_dir_to_iso_step(st->ctl.kb_move[ARC_P1].dx, st->ctl.kb_move[ARC_P1].dy, &itx, &ity);
                    st->ctl.kb_move[ARC_P1].dx = (int8_t)itx;
                    st->ctl.kb_move[ARC_P1].dy = (int8_t)ity;
                }
                if (pad_p2.dx != 0 || pad_p2.dy != 0) {
                    int itx = 0, ity = 0;
                    screen_dir_to_iso_step(pad_p2.dx, pad_p2.dy, &itx, &ity);
                    pad_p2.dx = (int8_t)itx;
                    pad_p2.dy = (int8_t)ity;
                    st->game.p2_manual_ticks = 180u;
                    st->game.p2_human_active = 1u;
                }
                if (st->ctl.kb_move[ARC_P2].dx != 0 || st->ctl.kb_move[ARC_P2].dy != 0) {
                    int itx = 0, ity = 0;
                    screen_dir_to_iso_step(st->ctl.kb_move[ARC_P2].dx, st->ctl.kb_move[ARC_P2].dy, &itx, &ity);
                    st->ctl.kb_move[ARC_P2].dx = (int8_t)itx;
                    st->ctl.kb_move[ARC_P2].dy = (int8_t)ity;
                    st->game.p2_manual_ticks = 180u;
                    st->game.p2_human_active = 1u;
                }
                if (st->game.p2_manual_ticks > 0u) {
                    st->game.p2_manual_ticks--;
                }

                /* Keep tile steps near 80 ms across the supported logic rates. */
                st->game.step_tick_accum++;
                sub_tick = st->game.step_tick_accum % step_div;
                if (sub_tick == 0u) {
                    game_travel_encounter_poll(st);
                    int prev_p1x = game_p1x(st);
                    int prev_p1y = game_p1y(st);
                    int prev_p2x = st->rms_vfs.rms.scene.coop.p2x;
                    int prev_p2y = st->rms_vfs.rms.scene.coop.p2y;
                    arc_coop_move ai_p2;
                    ai_p2.dx = 0;
                    ai_p2.dy = 0;
                    game_ai_integrate(st, &ai_p2);
                    if ((st->coop || st->game.virgil_joined) && st->hud_model.p2_hp > 0 && !game_p2_pad_connected(st) &&
                        st->game.p2_manual_ticks == 0u &&
                        pad_p2.dx == 0 && pad_p2.dy == 0 &&
                        orig_kb2.dx == 0 && orig_kb2.dy == 0 &&
                        !st->ctl.p2_has_target &&
                        (ai_p2.dx != 0 || ai_p2.dy != 0)) {
                        pad_p2.dx = ai_p2.dx;
                        pad_p2.dy = ai_p2.dy;
                    }
                    arc_realmap_ctl_tick(&st->ctl, pad_p1, pad_p2);

                    int next_p1x = game_p1x(st);
                    int next_p1y = game_p1y(st);
                    int next_p2x = st->rms_vfs.rms.scene.coop.p2x;
                    int next_p2y = st->rms_vfs.rms.scene.coop.p2y;
                    st->game.step_d1x = next_p1x - prev_p1x;
                    st->game.step_d1y = next_p1y - prev_p1y;
                    st->game.step_d2x = next_p2x - prev_p2x;
                    st->game.step_d2y = next_p2y - prev_p2y;
                    if (st->game.step_d1x != 0 || st->game.step_d1y != 0) {
                        st->game.last_p1_tx = next_p1x;
                        st->game.last_p1_ty = next_p1y;
                        game_sec_scripts_dispatch(&st->game);
                    }
                }
                st->ctl.kb_move[ARC_P1].dx = 0; st->ctl.kb_move[ARC_P1].dy = 0;
                st->ctl.kb_move[ARC_P2].dx = 0; st->ctl.kb_move[ARC_P2].dy = 0;
                }

                game_poll_pending_interact(st);
                int rem = ((int)step_div - 1) - (int)sub_tick;
                if (st->game.step_d1x != 0 || st->game.step_d1y != 0) {
                    st->rms_vfs.rms.p1_rot        = dir_from_step(st->game.step_d1x, st->game.step_d1y, st->rms_vfs.rms.p1_rot);
                    st->rms_vfs.rms.p1_anim       = 1u;
                    real_map_walk_frame(st, 1u, &st->rms_vfs.rms.p1_frame, &st->game.p1_anim_ms);
                    st->rms_vfs.rms.scene.p1_off_x = -((st->game.step_d1y - st->game.step_d1x) * 40 * rem) / (int)step_div;
                    st->rms_vfs.rms.scene.p1_off_y = -((st->game.step_d1x + st->game.step_d1y) * 20 * rem) / (int)step_div;
                    st->game.p1_idle_ticks        = 0;
                } else {
                    st->rms_vfs.rms.scene.p1_off_x = 0;
                    st->rms_vfs.rms.scene.p1_off_y = 0;
                    st->game.p1_idle_ticks++;
                    if (st->rms_vfs.rms.p1_anim == 1u && st->game.p1_idle_ticks <= idle_tail) {
                        real_map_walk_frame(st, 1u, &st->rms_vfs.rms.p1_frame, &st->game.p1_anim_ms);
                    } else if (st->game.p1_idle_ticks > idle_tail) {
                        st->rms_vfs.rms.p1_anim  = 0u;
                        st->rms_vfs.rms.p1_frame = 0u;
                        st->game.p1_anim_ms = 0u;
                    }
                }
                if (st->coop || st->game.virgil_joined) {
                    int cur_p2x = st->rms_vfs.rms.scene.coop.p2x;
                    int cur_p2y = st->rms_vfs.rms.scene.coop.p2y;
                    if (st->game.step_d2x != 0 || st->game.step_d2y != 0) {
                        st->rms_vfs.rms.p2_rot        = dir_from_step(st->game.step_d2x, st->game.step_d2y, st->rms_vfs.rms.p2_rot);
                        st->rms_vfs.rms.p2_anim       = 1u;
                        real_map_walk_frame(st, 2u, &st->rms_vfs.rms.p2_frame, &st->game.p2_anim_ms);
                        st->rms_vfs.rms.scene.p2_off_x = -((st->game.step_d2y - st->game.step_d2x) * 40 * rem) / (int)step_div;
                        st->rms_vfs.rms.scene.p2_off_y = -((st->game.step_d2x + st->game.step_d2y) * 20 * rem) / (int)step_div;
                        st->game.last_p2_tx           = cur_p2x;
                        st->game.last_p2_ty           = cur_p2y;
                        st->game.last_p2_valid = 1u;
                        st->game.p2_idle_ticks        = 0;
                    } else {
                        st->rms_vfs.rms.scene.p2_off_x = 0;
                        st->rms_vfs.rms.scene.p2_off_y = 0;
                        st->game.p2_idle_ticks++;
                        if (st->rms_vfs.rms.p2_anim == 1u && st->game.p2_idle_ticks <= idle_tail) {
                            real_map_walk_frame(st, 2u, &st->rms_vfs.rms.p2_frame, &st->game.p2_anim_ms);
                        } else if (st->game.p2_idle_ticks > idle_tail) {
                            st->rms_vfs.rms.p2_anim  = 0u;
                            st->rms_vfs.rms.p2_frame = 0u;
                            st->game.p2_anim_ms = 0u;
                        }
                    }
                }
            } else {
                arc_game_session *gs = &st->game;
                arc_real_map_scene *rms = &st->rms_vfs.rms;
                uint32_t dt_ms = st->clk.tick_ms ? st->clk.tick_ms : 16u;
                int has_p2 = (st->coop || gs->virgil_joined) ? 1 : 0;
                int p2_manual_input = (game_p2_pad_connected(st) ||
                                       gs->p2_manual_ticks > 0u ||
                                       pad_p2.dx != 0 || pad_p2.dy != 0 ||
                                       orig_kb2.dx != 0 || orig_kb2.dy != 0 ||
                                       st->ctl.p2_has_target);
                int pc_dead = (st->hud_model.hp <= 0 && st->hud_model.max_hp > 0);
                int pc_ko = (!pc_dead && gs->pc_unconscious != 0u);
                if (pc_dead || pc_ko) {
                    ui_modal_paused = 1;
                    st->ctl.has_target = 0;
                    st->ctl.has_path = 0;
                    gs->has_pending_interact = 0;
                }
                int p2_ko = (has_p2 && st->hud_model.p2_hp <= 0);
                if (p2_ko) {
                    if (rms->scene.coop.p2 != ARC_COOP_SPECTATE) {
                        arc_coop_wait_here(&rms->scene.coop);
                    }
                    pad_p2.dx = 0; pad_p2.dy = 0;
                    st->ctl.kb_move[ARC_P2].dx = 0; st->ctl.kb_move[ARC_P2].dy = 0;
                    game_clear_p2_path(st);
                    gs->step_d2x = 0; gs->step_d2y = 0;
                    gs->p2_step_ms = 0u; gs->p2_step_dur_ms = 0u;
                    rms->scene.p2_off_x = 0; rms->scene.p2_off_y = 0;
                    if (gs->p2_oneshot_anim != ARC_ANIM_DEATH) {
                        game_trigger_player_oneshot(st, 2u, ARC_ANIM_DEATH, 1u);
                    }
                }
                if (ui_modal_paused) {
                    pad_p1.dx = 0; pad_p1.dy = 0;
                    pad_p2.dx = 0; pad_p2.dy = 0;
                    gs->p1_buf_dx = 0;
                    gs->p1_buf_dy = 0;
                    gs->p1_buf_ttl_ms = 0u;
                    gs->p2_buf_dx = 0;
                    gs->p2_buf_dy = 0;
                    gs->p2_buf_ttl_ms = 0u;
                    st->ctl.kb_move[ARC_P1].dx = 0; st->ctl.kb_move[ARC_P1].dy = 0;
                    st->ctl.kb_move[ARC_P2].dx = 0; st->ctl.kb_move[ARC_P2].dy = 0;
                    gs->step_d1x = 0; gs->step_d1y = 0;
                    gs->step_d2x = 0; gs->step_d2y = 0;
                    gs->p1_step_ms = 0u; gs->p1_step_dur_ms = 0u;
                    gs->p2_step_ms = 0u; gs->p2_step_dur_ms = 0u;
                    rms->scene.p1_off_x = 0; rms->scene.p1_off_y = 0;
                    rms->scene.p2_off_x = 0; rms->scene.p2_off_y = 0;
                } else {
                    gs->p1_buf_ttl_ms = (gs->p1_buf_ttl_ms > dt_ms)
                        ? gs->p1_buf_ttl_ms - dt_ms : 0u;
                    if (!p2_ko) {
                        gs->p2_buf_ttl_ms = (gs->p2_buf_ttl_ms > dt_ms)
                            ? gs->p2_buf_ttl_ms - dt_ms : 0u;
                    }
                    if (pad_p1.dx != 0 || pad_p1.dy != 0) {
                        int itx = 0, ity = 0;
                        screen_dir_to_iso_step(pad_p1.dx, pad_p1.dy, &itx, &ity);
                        pad_p1.dx = (int8_t)itx;
                        pad_p1.dy = (int8_t)ity;
                    }
                    if (st->ctl.kb_move[ARC_P1].dx != 0 || st->ctl.kb_move[ARC_P1].dy != 0) {
                        int itx = 0, ity = 0;
                        screen_dir_to_iso_step(st->ctl.kb_move[ARC_P1].dx, st->ctl.kb_move[ARC_P1].dy, &itx, &ity);
                        st->ctl.kb_move[ARC_P1].dx = (int8_t)itx;
                        st->ctl.kb_move[ARC_P1].dy = (int8_t)ity;
                    }
                    if (!p2_ko && (pad_p2.dx != 0 || pad_p2.dy != 0)) {
                        int itx = 0, ity = 0;
                        screen_dir_to_iso_step(pad_p2.dx, pad_p2.dy, &itx, &ity);
                        pad_p2.dx = (int8_t)itx;
                        pad_p2.dy = (int8_t)ity;
                        gs->p2_manual_ticks = 180u;
                        gs->p2_human_active = 1u;
                    }
                    if (!p2_ko && (st->ctl.kb_move[ARC_P2].dx != 0 || st->ctl.kb_move[ARC_P2].dy != 0)) {
                        int itx = 0, ity = 0;
                        screen_dir_to_iso_step(st->ctl.kb_move[ARC_P2].dx, st->ctl.kb_move[ARC_P2].dy, &itx, &ity);
                        st->ctl.kb_move[ARC_P2].dx = (int8_t)itx;
                        st->ctl.kb_move[ARC_P2].dy = (int8_t)ity;
                        gs->p2_manual_ticks = 180u;
                        gs->p2_human_active = 1u;
                    }
                    if (gs->p2_manual_ticks > 0u) {
                        gs->p2_manual_ticks--;
                    }
                    p2_manual_input = (game_p2_pad_connected(st) ||
                                       gs->p2_manual_ticks > 0u ||
                                       st->ctl.p2_has_target);
                }

                int in_cb = (arc_combat_get_mode(game_cb(gs)) != ARC_COMBAT_MODE_NONE);
                int shift_held = (st->mkb_p1.lshift != 0);
                int p1_direct = (pad_p1.dx != 0 || pad_p1.dy != 0 ||
                                 st->ctl.kb_move[ARC_P1].dx != 0 || st->ctl.kb_move[ARC_P1].dy != 0);
                if (!st->ctl.has_target && !p1_direct) {
                    gs->p1_click_run = 0u;
                }
                int enc_tier = game_pc_encumbrance_tier(&st->hud_model);
                if (gs->p1_prowling && shift_held) {
                    gs->p1_prowling = 0u;
                }
                uint8_t p1_gait = 0u;
                if (gs->p1_prowling || gs->p1_lctrl_held) {
                    p1_gait = 2u;
                } else if ((gs->p1_always_run ^ (uint8_t)shift_held) ||
                           gs->p1_click_run || in_cb) {
                    p1_gait = 1u;
                }
                if (enc_tier >= 2 && p1_gait == 1u) {
                    p1_gait = 0u;
                }
                if (st->live && st->clk.source == arc_time_monotonic_ms &&
                    (pad_p1.dx || pad_p1.dy) && !st->ctl.kb_move[ARC_P1].dx && !st->ctl.kb_move[ARC_P1].dy &&
                    (st->pad_lx[ARC_P1] || st->pad_ly[ARC_P1])) {
                    int64_t lx = st->pad_lx[ARC_P1], ly = st->pad_ly[ARC_P1];
                    if (lx * lx + ly * ly < (int64_t)22000 * 22000) { if (p1_gait == 1u) p1_gait = 0u; }
                    else if (p1_gait == 0u && enc_tier < 2) p1_gait = 1u;
                }
                gs->p1_gait = p1_gait;

                uint8_t p2_gait = 0u;
                if (has_p2) {
                    int p1x = game_p1x(st);
                    int p1y = game_p1y(st);
                    int d2x = rms->scene.coop.p2x - p1x; if (d2x < 0) d2x = -d2x;
                    int d2y = rms->scene.coop.p2y - p1y; if (d2y < 0) d2y = -d2y;
                    int dist2 = (d2x > d2y) ? d2x : d2y;
                    if (!p2_manual_input && (dist2 > 3 || in_cb || p1_gait == 1u)) {
                        p2_gait = 1u;
                    } else if (!p2_manual_input && p1_gait == 2u) {
                        p2_gait = 2u;
                    } else if (p2_manual_input && (gs->p2_always_run || in_cb)) {
                        p2_gait = 1u;
                    }
                }
                if (st->live && st->clk.source == arc_time_monotonic_ms && has_p2 && p2_manual_input &&
                    (pad_p2.dx || pad_p2.dy) && !st->ctl.kb_move[ARC_P2].dx && !st->ctl.kb_move[ARC_P2].dy &&
                    (st->pad_lx[ARC_P2] || st->pad_ly[ARC_P2])) {
                    int64_t lx = st->pad_lx[ARC_P2], ly = st->pad_ly[ARC_P2];
                    if (lx * lx + ly * ly < (int64_t)22000 * 22000) { if (p2_gait == 1u) p2_gait = 0u; }
                    else if (p2_gait == 0u) p2_gait = 1u;
                }
                gs->p2_gait = p2_gait;

                arc_coop_move ai_p2 = { 0, 0 };
                int ai_ran = 0;
                if (!ui_modal_paused) {
                    gs->p1_ai_accum_ms += dt_ms;
                    if (gs->p1_ai_accum_ms >= 150u) {
                        gs->p1_ai_accum_ms = 0u;
                        game_travel_encounter_poll(st);
                        game_ai_integrate(st, &ai_p2);
                        ai_ran = 1;
                    }
                }

                if (!ui_modal_paused && has_p2 && !p2_manual_input && !ai_ran &&
                    (gs->step_d2x != 0 || gs->step_d2y != 0) &&
                    (gs->p2_step_dur_ms == 0u || gs->p2_step_ms + dt_ms >= gs->p2_step_dur_ms)) {
                    const arc_ai_critter *fc = arc_campaign_ai_find(&gs->camp, ARC_GAME_AI_ID_FOLLOWER);
                    if (fc && !fc->p2_controlled && !fc->is_dead && st->hud_model.p2_hp > 0 &&
                        fc->x == rms->scene.coop.p2x && fc->y == rms->scene.coop.p2y) {
                        int dist2 = game_tile_chebyshev(game_p1x(st), game_p1y(st), fc->x, fc->y);
                        if (dist2 > 1 || in_cb) {
                            game_travel_encounter_poll(st);
                            game_ai_integrate(st, &ai_p2);
                            ai_ran = 1;
                            gs->p1_ai_accum_ms = 0u;
                        }
                    }
                }

                arc_coop_move eff_pad_p2 = pad_p2;
                if (has_p2 && !p2_manual_input) {
                    if (!ai_ran) {
                        const arc_ai_critter *fc = arc_campaign_ai_find(&gs->camp, ARC_GAME_AI_ID_FOLLOWER);
                        if (fc && !fc->p2_controlled && !fc->is_dead && st->hud_model.p2_hp > 0) {
                            int fx = fc->x - rms->scene.coop.p2x;
                            int fy = fc->y - rms->scene.coop.p2y;
                            if (fx < -1) fx = -1; else if (fx > 1) fx = 1;
                            if (fy < -1) fy = -1; else if (fy > 1) fy = 1;
                            ai_p2.dx = (int8_t)fx;
                            ai_p2.dy = (int8_t)fy;
                        }
                    }
                    if (ai_p2.dx != 0 || ai_p2.dy != 0) {
                        eff_pad_p2 = ai_p2;
                    }
                }

                int p1_moving = (gs->step_d1x != 0 || gs->step_d1y != 0);
                int p1_want = (p1_direct || st->ctl.has_target || gs->p1_buf_ttl_ms > 0u);
                int p1_due = 0;
                if (!ui_modal_paused) {
                    if (p1_moving) {
                        gs->p1_step_ms += dt_ms;
                        p1_due = (gs->p1_step_dur_ms == 0u || gs->p1_step_ms >= gs->p1_step_dur_ms);
                    } else {
                        p1_due = p1_want;
                    }
                    if (p1_moving && !p1_due && p1_direct) {
                        arc_coop_move dir = (pad_p1.dx != 0 || pad_p1.dy != 0)
                            ? pad_p1 : st->ctl.kb_move[ARC_P1];
                        gs->p1_buf_dx = (int8_t)dir.dx;
                        gs->p1_buf_dy = (int8_t)dir.dy;
                        gs->p1_buf_ttl_ms = 140u;
                    }
                }

                int p2_moving = has_p2 && (gs->step_d2x != 0 || gs->step_d2y != 0);
                int p2_direct = (pad_p2.dx != 0 || pad_p2.dy != 0 ||
                                 st->ctl.kb_move[ARC_P2].dx != 0 || st->ctl.kb_move[ARC_P2].dy != 0);
                int p2_want = has_p2 && !p2_ko && (eff_pad_p2.dx != 0 || eff_pad_p2.dy != 0 ||
                                         p2_direct || st->ctl.p2_has_target || gs->p2_buf_ttl_ms > 0u);
                int p2_due = 0;
                if (!ui_modal_paused && has_p2) {
                    if (p2_moving) {
                        gs->p2_step_ms += dt_ms;
                        p2_due = (gs->p2_step_dur_ms == 0u || gs->p2_step_ms >= gs->p2_step_dur_ms);
                    } else {
                        p2_due = p2_want;
                    }
                    if (p2_moving && !p2_due && p2_manual_input && !p2_ko && p2_direct) {
                        arc_coop_move dir = (pad_p2.dx != 0 || pad_p2.dy != 0)
                            ? pad_p2 : st->ctl.kb_move[ARC_P2];
                        gs->p2_buf_dx = (int8_t)dir.dx;
                        gs->p2_buf_dy = (int8_t)dir.dy;
                        gs->p2_buf_ttl_ms = 140u;
                    }
                }

                if (!ui_modal_paused && (p1_due || p2_due)) {
                    int prev_p1x = game_p1x(st);
                    int prev_p1y = game_p1y(st);
                    int prev_p2x = rms->scene.coop.p2x;
                    int prev_p2y = rms->scene.coop.p2y;

                    int sv_p1_tgt = st->ctl.has_target;
                    int sv_p1_path = st->ctl.has_path;
                    arc_coop_move sv_kb1 = st->ctl.kb_move[ARC_P1];
                    int sv_p2_tgt = st->ctl.p2_has_target;
                    int sv_p2_path = st->ctl.p2_has_path;
                    arc_coop_move sv_kb2 = st->ctl.kb_move[ARC_P2];

                    arc_coop_move step_p1 = p1_due ? pad_p1 : (arc_coop_move){ 0, 0 };
                    arc_coop_move step_p2 = p2_due ? eff_pad_p2 : (arc_coop_move){ 0, 0 };
                    if (p1_due) {
                        if (!p1_direct && !st->ctl.has_target && gs->p1_buf_ttl_ms > 0u) {
                            step_p1.dx = gs->p1_buf_dx;
                            step_p1.dy = gs->p1_buf_dy;
                        }
                        gs->p1_buf_dx = 0;
                        gs->p1_buf_dy = 0;
                        gs->p1_buf_ttl_ms = 0u;
                    } else {
                        st->ctl.has_target = 0;
                        st->ctl.has_path = 0;
                        st->ctl.kb_move[ARC_P1].dx = 0;
                        st->ctl.kb_move[ARC_P1].dy = 0;
                    }
                    if (p2_due) {
                        if (!p2_direct && !st->ctl.p2_has_target && gs->p2_buf_ttl_ms > 0u) {
                            step_p2.dx = gs->p2_buf_dx;
                            step_p2.dy = gs->p2_buf_dy;
                        }
                        gs->p2_buf_dx = 0;
                        gs->p2_buf_dy = 0;
                        gs->p2_buf_ttl_ms = 0u;
                    } else {
                        st->ctl.p2_has_target = 0;
                        st->ctl.p2_has_path = 0;
                        st->ctl.kb_move[ARC_P2].dx = 0;
                        st->ctl.kb_move[ARC_P2].dy = 0;
                    }
                    arc_realmap_ctl_tick(&st->ctl, step_p1, step_p2);
                    if (!p1_due) {
                        st->ctl.has_target = sv_p1_tgt;
                        st->ctl.has_path = sv_p1_path;
                        st->ctl.kb_move[ARC_P1] = sv_kb1;
                    }
                    if (!p2_due) {
                        st->ctl.p2_has_target = sv_p2_tgt;
                        st->ctl.p2_has_path = sv_p2_path;
                        st->ctl.kb_move[ARC_P2] = sv_kb2;
                    }

                    if (p1_due) {
                        int next_p1x = game_p1x(st);
                        int next_p1y = game_p1y(st);
                        int dx1 = next_p1x - prev_p1x;
                        int dy1 = next_p1y - prev_p1y;
                        if (dx1 != 0 || dy1 != 0) {
                            uint32_t prev_dur = gs->p1_step_dur_ms;
                            gs->p1_step_ms = (prev_dur > 0u && gs->p1_step_ms >= prev_dur)
                                ? (gs->p1_step_ms - prev_dur) : 0u;
                            if (!gs->p1_prowling) game_sfx_fire(gs, ARC_SFX_FOOTSTEP, gs->p1_indoor ? 2 : 0);
                            gs->step_d1x = dx1;
                            gs->step_d1y = dy1;
                            rms->p1_rot = (uint8_t)dir_from_step(dx1, dy1, rms->p1_rot);
                            uint8_t want_anim = (p1_gait == 2u) ? ARC_ANIM_SNEAK_WALK
                                              : ((p1_gait == 1u) ? ARC_ANIM_RUN : ARC_ANIM_WALK);
                            if (gs->p1_oneshot_anim && !gs->p1_oneshot_hold) {
                                gs->p1_oneshot_anim = 0u;
                            }
                            if (rms->p1_anim != want_anim) {
                                rms->p1_anim = want_anim;
                                rms->p1_frame = 0u;
                                gs->p1_anim_ms = 0u;
                            }
                            game_sync_player_weapon_art(st, 1u);
                            gs->p1_step_dur_ms = real_map_actor_step_dur_ms(
                                st, ARC_SCENE_ART_PLAYER, 1u, rms->p1_rot, dx1, dy1, rms->p1_anim);
                            if (gs->p1_step_dur_ms == 0u) gs->p1_step_dur_ms = 550u;
                            if (enc_tier == 1) {
                                gs->p1_step_dur_ms = (gs->p1_step_dur_ms * 115u) / 100u;
                            } else if (enc_tier == 2) {
                                gs->p1_step_dur_ms = (gs->p1_step_dur_ms * 135u) / 100u;
                            } else if (enc_tier >= 3) {
                                gs->p1_step_dur_ms = (gs->p1_step_dur_ms * 170u) / 100u;
                                gs->overload_step_accum++;
                                if (gs->overload_step_accum >= 3u) {
                                    gs->overload_step_accum = 0u;
                                    if (st->hud_model.fatigue > 1) st->hud_model.fatigue--;
                                }
                            }
                            if (gs->p1_step_ms >= gs->p1_step_dur_ms) gs->p1_step_ms = 0u;
                            gs->last_p1_tx = next_p1x;
                            gs->last_p1_ty = next_p1y;
                            game_sec_scripts_dispatch(gs);
                        } else {
                            gs->step_d1x = 0; gs->step_d1y = 0;
                            gs->p1_step_ms = 0u; gs->p1_step_dur_ms = 0u;
                            rms->scene.p1_off_x = 0; rms->scene.p1_off_y = 0;
                        }
                    }

                    if (p2_due && has_p2) {
                        int next_p2x = rms->scene.coop.p2x;
                        int next_p2y = rms->scene.coop.p2y;
                        int dx2 = next_p2x - prev_p2x;
                        int dy2 = next_p2y - prev_p2y;
                        if (dx2 != 0 || dy2 != 0) {
                            uint32_t prev_dur = gs->p2_step_dur_ms;
                            gs->p2_step_ms = (prev_dur > 0u && gs->p2_step_ms >= prev_dur)
                                ? (gs->p2_step_ms - prev_dur) : 0u;
                            game_sfx_fire(gs, ARC_SFX_FOOTSTEP,
                                rms->scene.prov.roof && rms->scene.prov.roof(
                                    rms->scene.prov.ctx, next_p2x, next_p2y) != UINT32_MAX ? 2 : 0);
                            gs->step_d2x = dx2;
                            gs->step_d2y = dy2;
                            rms->p2_rot = (uint8_t)dir_from_step(dx2, dy2, rms->p2_rot);
                            uint8_t want_anim = (p2_gait == 2u) ? ARC_ANIM_SNEAK_WALK
                                              : ((p2_gait == 1u) ? ARC_ANIM_RUN : ARC_ANIM_WALK);
                            if (gs->p2_oneshot_anim && !gs->p2_oneshot_hold) {
                                gs->p2_oneshot_anim = 0u;
                            }
                            if (rms->p2_anim != want_anim) {
                                rms->p2_anim = want_anim;
                                rms->p2_frame = 0u;
                                gs->p2_anim_ms = 0u;
                            }
                            game_sync_player_weapon_art(st, 2u);
                            gs->p2_step_dur_ms = real_map_actor_step_dur_ms(
                                st, ARC_SCENE_ART_PLAYER, 2u, rms->p2_rot, dx2, dy2, rms->p2_anim);
                            if (gs->p2_step_dur_ms == 0u) gs->p2_step_dur_ms = 550u;
                            if (gs->p2_step_ms >= gs->p2_step_dur_ms) gs->p2_step_ms = 0u;
                            gs->last_p2_tx = next_p2x;
                            gs->last_p2_ty = next_p2y;
                            gs->last_p2_valid = 1u;
                        } else {
                            gs->step_d2x = 0; gs->step_d2y = 0;
                            gs->p2_step_ms = 0u; gs->p2_step_dur_ms = 0u;
                            rms->scene.p2_off_x = 0; rms->scene.p2_off_y = 0;
                        }
                    }
                }
                if (!ui_modal_paused) {
                    st->ctl.kb_move[ARC_P1].dx = 0; st->ctl.kb_move[ARC_P1].dy = 0;
                    st->ctl.kb_move[ARC_P2].dx = 0; st->ctl.kb_move[ARC_P2].dy = 0;
                }

                if (!pc_dead && !pc_ko) game_poll_pending_interact(st);
                if ((pc_dead || pc_ko) && gs->p1_oneshot_anim != ARC_ANIM_DEATH) {
                    game_trigger_player_oneshot(st, 1u, ARC_ANIM_DEATH, 1u);
                }

                if (gs->step_d1x != 0 || gs->step_d1y != 0) {
                    uint32_t dur = gs->p1_step_dur_ms ? gs->p1_step_dur_ms : 550u;
                    uint32_t rem = (dur > gs->p1_step_ms) ? (dur - gs->p1_step_ms) : 0u;
                    rms->scene.p1_off_x = -((gs->step_d1y - gs->step_d1x) * 40 * (int32_t)rem) / (int32_t)dur;
                    rms->scene.p1_off_y = -((gs->step_d1x + gs->step_d1y) * 20 * (int32_t)rem) / (int32_t)dur;
                    real_map_advance_actor_art_frame(st, ARC_SCENE_ART_PLAYER, 1u,
                                                     &rms->p1_frame, &gs->p1_anim_ms,
                                                     dt_ms, 1, NULL);
                    gs->p1_idle_ticks = 0u;
                } else if (gs->p1_oneshot_anim != 0u) {
                    rms->scene.p1_off_x = 0;
                    rms->scene.p1_off_y = 0;
                    int done = 0;
                    real_map_advance_actor_art_frame(st, ARC_SCENE_ART_PLAYER, 1u,
                                                     &rms->p1_frame, &gs->p1_anim_ms,
                                                     dt_ms, 0, &done);
                    if (done && !gs->p1_oneshot_hold) {
                        gs->p1_oneshot_anim = 0u;
                        rms->p1_anim = gs->p1_lctrl_held ? ARC_ANIM_SNEAK_IDLE : ARC_ANIM_IDLE;
                        rms->p1_frame = 0u;
                        gs->p1_anim_ms = 0u;
                        game_sync_player_weapon_art(st, 1u);
                    }
                } else {
                    rms->scene.p1_off_x = 0;
                    rms->scene.p1_off_y = 0;
                    uint8_t idle_anim = gs->p1_lctrl_held ? ARC_ANIM_SNEAK_IDLE : ARC_ANIM_IDLE;
                    if (rms->p1_anim != idle_anim) {
                        rms->p1_anim = idle_anim;
                        rms->p1_frame = 0u;
                        gs->p1_anim_ms = 0u;
                    }
                    game_sync_player_weapon_art(st, 1u);
                    uint32_t fps = 8u, fc = 1u;
                    (void)real_map_resolve_art_info(st, ARC_SCENE_ART_PLAYER, 1u, &fps, &fc, NULL, NULL, 0u);
                    if (fc > 1u) {
                        real_map_advance_actor_art_frame(st, ARC_SCENE_ART_PLAYER, 1u,
                                                         &rms->p1_frame, &gs->p1_anim_ms,
                                                         dt_ms, 1, NULL);
                    } else if (idle_anim == ARC_ANIM_IDLE) {
                        if (gs->p1_fidget_cd_ms > dt_ms) {
                            gs->p1_fidget_cd_ms -= dt_ms;
                        } else {
                            gs->p1_fidget_cd_ms = 4500u + ((uint32_t)st->clk.sim_ms % 3500u);
                            game_trigger_player_oneshot(st, 1u, ARC_ANIM_FIDGET, 0u);
                        }
                    }
                }

                if (has_p2) {
                    uint8_t idle_anim = (!p2_manual_input && gs->p1_lctrl_held)
                        ? ARC_ANIM_SNEAK_IDLE : ARC_ANIM_IDLE;
                    if (gs->step_d2x != 0 || gs->step_d2y != 0) {
                        uint32_t dur = gs->p2_step_dur_ms ? gs->p2_step_dur_ms : 550u;
                        uint32_t rem = (dur > gs->p2_step_ms) ? (dur - gs->p2_step_ms) : 0u;
                        rms->scene.p2_off_x = -((gs->step_d2y - gs->step_d2x) * 40 * (int32_t)rem) / (int32_t)dur;
                        rms->scene.p2_off_y = -((gs->step_d2x + gs->step_d2y) * 20 * (int32_t)rem) / (int32_t)dur;
                        real_map_advance_actor_art_frame(st, ARC_SCENE_ART_PLAYER, 2u,
                                                         &rms->p2_frame, &gs->p2_anim_ms,
                                                         dt_ms, 1, NULL);
                        gs->last_p2_tx = rms->scene.coop.p2x;
                        gs->last_p2_ty = rms->scene.coop.p2y;
                        gs->last_p2_valid = 1u;
                        gs->p2_idle_ticks = 0u;
                    } else if (gs->p2_oneshot_anim != 0u) {
                        rms->scene.p2_off_x = 0;
                        rms->scene.p2_off_y = 0;
                        int done = 0;
                        real_map_advance_actor_art_frame(st, ARC_SCENE_ART_PLAYER, 2u,
                                                         &rms->p2_frame, &gs->p2_anim_ms,
                                                         dt_ms, 0, &done);
                        if (done && !gs->p2_oneshot_hold) {
                            gs->p2_oneshot_anim = 0u;
                            rms->p2_anim = idle_anim;
                            rms->p2_frame = 0u;
                            gs->p2_anim_ms = 0u;
                            game_sync_player_weapon_art(st, 2u);
                        }
                    } else {
                        rms->scene.p2_off_x = 0;
                        rms->scene.p2_off_y = 0;
                        if (rms->p2_anim != idle_anim) {
                            rms->p2_anim = idle_anim;
                            rms->p2_frame = 0u;
                            gs->p2_anim_ms = 0u;
                        }
                        game_sync_player_weapon_art(st, 2u);
                        uint32_t fps = 8u, fc = 1u;
                        (void)real_map_resolve_art_info(st, ARC_SCENE_ART_PLAYER, 2u, &fps, &fc, NULL, NULL, 0u);
                        if (fc > 1u) {
                            real_map_advance_actor_art_frame(st, ARC_SCENE_ART_PLAYER, 2u,
                                                             &rms->p2_frame, &gs->p2_anim_ms,
                                                             dt_ms, 1, NULL);
                        } else if (idle_anim == ARC_ANIM_IDLE) {
                            if (gs->p2_fidget_cd_ms > dt_ms) {
                                gs->p2_fidget_cd_ms -= dt_ms;
                            } else {
                                gs->p2_fidget_cd_ms = 5500u + (((uint32_t)st->clk.sim_ms + 1300u) % 3500u);
                                game_trigger_player_oneshot(st, 2u, ARC_ANIM_FIDGET, 0u);
                            }
                        }
                    }
                }
                game_tick_mob_anims(st);
                game_tick_vfx(st);
                game_tick_projectiles(st);
                game_tick_float_texts(st);
                if (!orig_modal_paused && !(st->hud_model.hp <= 0 && st->hud_model.max_hp > 0)) {
                    game_tick_live_world(st);
                }
            }
            st->hud_model.pc_prowling = (int)st->game.p1_prowling;
            st->hud_model.pc_poisoned = (st->game.pc_poison_ticks > 0u) ? 1 : 0;
            st->hud_model.pc_unconscious = (int)st->game.pc_unconscious;
            st->hud_model.pc_reputations_mask = st->game.reputations_mask;
            st->hud_model.pc_blessings_mask = st->game.blessings_mask;
            st->hud_model.pc_weapon_hp = (int)st->game.eq_weapon_hp;
            st->hud_model.pc_weapon_max_hp = (int)st->game.eq_weapon_max_hp;
            game_sync_maintained_hud(&st->game, &st->hud_model);

            /* Update hover tooltip for UI / objects / NPCs under cursor */
            int cx = st->p1_aim_seen ? st->pad_p1.cx : st->game.mouse_x;
            int cy = st->p1_aim_seen ? st->pad_p1.cy : st->game.mouse_y;
            int ptr_moved = (cx != st->game.last_hover_cx || cy != st->game.last_hover_cy);
            st->game.last_hover_cx = cx;
            st->game.last_hover_cy = cy;
            int htx = 0, hty = 0;
            st->hud_model.hover_text = NULL;
            int top_ms_hit = 0;
            if (!st->hud.layout.cfg.compact_ui && cy >= 0 && cy < 41) {
                int x_off_h = (st->render_w > 800) ? (st->render_w - 800) / 2 : 0;
                int hx = cx - x_off_h;
                if (st->hud_model.maintained_spell_count > 0 && cy >= 2 && cy < 38 &&
                    hx >= 226 && hx < 536) {
                    int ms = (hx - 226) / 63;
                    if (ms >= 0 && ms < st->hud_model.maintained_spell_count &&
                        ((hx - 226) % 63) < 54) {
                        int sid = st->hud_model.maintained_spell_ids[ms];
                        const char *sn = (sid == 3) ? "Agility of Fire"
                                       : ((sid == 5) ? "Mystical Familiar"
                                       : ((sid == 12) ? "Hardened Hands"
                                       : ((sid == 15) ? "Blur Sight" : NULL)));
                        if (sn) {
                            snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "Cancel: %s", sn);
                        } else {
                            snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "Cancel: Spell #%d", sid);
                        }
                        st->hud_model.hover_text = st->game.hover_buf;
                        top_ms_hit = 1;
                    }
                } else if (st->hud.story_mode != ARC_HUD_STORY_DIALOGUE && !st->hud_model.barter_open) {
                    if (hx >= 4 && hx < 39) {
                        st->hud_model.hover_text = "Character Sheet (C)";
                        top_ms_hit = 1;
                    } else if (hx >= 41 && hx < 76) {
                        st->hud_model.hover_text = "Inventory (I)";
                        top_ms_hit = 1;
                    } else if (hx >= 78 && hx < 113) {
                        st->hud_model.hover_text = "Town / World Map (M)";
                        top_ms_hit = 1;
                    } else if (hx >= 115 && hx < 150) {
                        st->hud_model.hover_text = "Logbook (L)";
                        top_ms_hit = 1;
                    } else if (hx >= 158 && hx < 214) {
                        st->hud_model.hover_text = "Fate Points";
                        top_ms_hit = 1;
                    } else if (hx >= 560 && hx < 594) {
                        st->hud_model.hover_text = "Rest / Pass Time";
                        top_ms_hit = 1;
                    } else if (hx >= 604 && hx < 627) {
                        st->hud_model.hover_text = st->hud_model.combat_tb
                            ? "Combat: Turn-Based (Space)" : "Combat: Real-Time (Space)";
                        top_ms_hit = 1;
                    }
                }
            }
            if (!top_ms_hit && !st->hud.layout.cfg.compact_ui && cy >= st->render_h - 159 &&
                st->hud.story_mode != ARC_HUD_STORY_DIALOGUE && !st->hud_model.barter_open) {
                int x_off_h = (st->render_w > 800) ? (st->render_w - 800) / 2 : 0;
                int hx = cx - x_off_h;
                int by_h = st->render_h - 159;
                if (cy >= by_h + 2 && cy <= by_h + 34 && hx >= 198 && hx < 606) {
                    static const int k_hk_x[10] = { 198, 237, 276, 315, 354, 418, 456, 495, 534, 573 };
                    for (int h = 0; h < 10; h++) {
                        if (hx >= k_hk_x[h] && hx < k_hk_x[h] + 32 &&
                            (size_t)h < st->hud_model.inv_count && st->hud_model.inv_items[h]) {
                            snprintf(st->game.hover_buf, sizeof st->game.hover_buf,
                                     "[%d] %.36s", (h + 1) % 10, st->hud_model.inv_items[h]);
                            st->hud_model.hover_text = st->game.hover_buf;
                            top_ms_hit = 1;
                            break;
                        }
                    }
                }
                if (!top_ms_hit) {
                    if (hx >= 86 && hx < 126 && cy >= by_h + 16 && cy < by_h + 56) {
                        st->hud_model.hover_text = st->hud_model.combat_tb
                            ? "Combat: Turn-Based (Space)" : "Combat: Real-Time (Space)";
                        top_ms_hit = 1;
                    } else if (hx >= 693 && hx < 733 && cy >= by_h + 15 && cy < by_h + 55) {
                        st->hud_model.hover_text = "Quick-Cast Spells";
                        top_ms_hit = 1;
                    } else if (hx >= 649 && hx < 689 && cy >= by_h + 53 && cy < by_h + 93) {
                        st->hud_model.hover_text = "Active Skills";
                        top_ms_hit = 1;
                    } else if (hx >= 693 && hx < 733 && cy >= by_h + 98 && cy < by_h + 138) {
                        st->hud_model.hover_text = "Technological Schematics";
                        top_ms_hit = 1;
                    } else if (hx >= 65 && hx < 103 && cy >= by_h + 105 && cy < by_h + 143) {
                        st->hud_model.hover_text = "Heal Skill";
                        top_ms_hit = 1;
                    } else if (hx >= 111 && hx < 149 && cy >= by_h + 105 && cy < by_h + 143) {
                        st->hud_model.hover_text = st->hud_model.combat_tb ? "End Turn (T)" : "Rest / Camp";
                        top_ms_hit = 1;
                    }
                }
            }
            if (!top_ms_hit && !st->hud.layout.cfg.compact_ui && st->hud_model.show_follower_hud &&
                !game_any_hud_modal_open(&st->hud_model) &&
                st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
                st->hud.story_mode == ARC_HUD_STORY_NONE &&
                cx >= 8 && cx <= 48 && cy >= 46 && cy <= 98) {
                st->hud_model.hover_text = "Virgil Commands (Click)";
                top_ms_hit = 1;
            }
            if (top_ms_hit) {
            } else if (st->hud.story_mode == ARC_HUD_STORY_DIALOGUE && !st->hud_model.barter_open) {
                if (ptr_moved) {
                    int rh = arc_ui_hud_dlg_reply_hit(&st->hud, &st->hud_model,
                                                      st->render_w, st->render_h, cx, cy);
                    if (rh >= 0 && (size_t)rh < st->hud_model.reply_count &&
                        (size_t)rh < st->game.camp.dlg_runner.offered_count) {
                        st->game.camp.dlg_runner.selected = rh;
                        st->hud_model.reply_cursor = rh;
                    }
                }
            } else if (st->hud_model.barter_open) {
                size_t bcnt = (st->hud_model.barter_count > 0)
                                  ? st->hud_model.barter_count : ARC_UI_BARTER_ITEMS;
                if (bcnt > ARC_UI_BARTER_ITEMS) bcnt = ARC_UI_BARTER_ITEMS;
                int b_hit = arc_ui_hud_barter_grid_hit_model(&st->hud, &st->hud_model, st->render_w, cx, cy);
                int p_hit = arc_ui_hud_inv_grid_hit_model(&st->hud, &st->hud_model, st->render_w, cx, cy, 1);
                if (b_hit >= 0 && (size_t)b_hit < bcnt) {
                    const char *bn = (st->hud_model.barter_count > 0 && st->hud_model.barter_items[b_hit])
                                         ? st->hud_model.barter_items[b_hit] : arc_ui_barter_catalog[b_hit].name;
                    int bc = (st->hud_model.barter_count > 0 && st->hud_model.barter_items[b_hit])
                                 ? st->hud_model.barter_costs[b_hit] : arc_ui_barter_catalog[b_hit].cost;
                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%.40s (%d gp)", bn, bc);
                    st->hud_model.hover_text = st->game.hover_buf;
                } else if (p_hit >= 0 && (size_t)p_hit < st->hud_model.inv_count &&
                           st->hud_model.inv_items[p_hit]) {
                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%.48s (Sell)",
                             st->hud_model.inv_items[p_hit]);
                    st->hud_model.hover_text = st->game.hover_buf;
                }
            } else if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY) {
                int p_hit = arc_ui_hud_inv_grid_hit_model(&st->hud, &st->hud_model, st->render_w, cx, cy, 1);
                if (p_hit >= 0 && (size_t)p_hit < st->hud_model.inv_count &&
                    st->hud_model.inv_items[p_hit]) {
                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%.56s",
                             st->hud_model.inv_items[p_hit]);
                    st->hud_model.hover_text = st->game.hover_buf;
                } else if (st->hud.layout.overlay_owner != ARC_COOP_OWNER_P2) {
                    int pd_hit = arc_ui_hud_pdoll_slot_hit(st->render_w, cx, cy);
                    if (pd_hit >= 0 && pd_hit < 9) {
                        game_equipment_slot slots[9];
                        game_equipment_slots(&st->game, &st->hud_model, slots);
                        if (*slots[pd_hit].name && (*slots[pd_hit].name)[0]) {
                            snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%.36s (Unequip)",
                                     *slots[pd_hit].name);
                            st->hud_model.hover_text = st->game.hover_buf;
                        }
                    }
                } else {
                    int pd_hit = arc_ui_hud_pdoll_slot_hit(st->render_w, cx, cy);
                    if (pd_hit == 0) st->hud_model.hover_text = "Virgil's Staff (Equipped)";
                    else if (pd_hit == 1) st->hud_model.hover_text = "Virgil's Robes (Equipped)";
                }
            } else if (cy > 41 && cy < st->render_h - 97) {
                arc_scene_proj pick_proj = st->rms_vfs.rms.scene.proj;
                arc_coop_cam pick_cam = st->last_render_valid
                    ? st->last_render_cam : arc_scene_camera(&st->rms_vfs.rms.scene);
                if (st->last_render_valid) {
                    pick_proj.origin_x_px = st->last_render_ox;
                    pick_proj.origin_y_px = st->last_render_oy;
                }
                if (arc_scene_screen_to_tile(&pick_proj, pick_cam, cx, cy, &htx, &hty) == 0) {
                    if ((st->coop || st->game.virgil_joined) &&
                        st->rms_vfs.rms.scene.coop.p2x == htx &&
                        st->rms_vfs.rms.scene.coop.p2y == hty) {
                        if (st->hud_model.p2_hp <= 0) {
                            st->hud_model.hover_text = "Virgil [KO] (Use Heal or Rest to revive)";
                        } else if (game_p2_is_human(st)) {
                            snprintf(st->game.hover_buf, sizeof st->game.hover_buf,
                                     "Virgil [P2] (HP: %d/%d)", st->hud_model.p2_hp,
                                     st->hud_model.p2_max_hp > 0 ? st->hud_model.p2_max_hp : 80);
                            st->hud_model.hover_text = st->game.hover_buf;
                        } else {
                            st->hud_model.hover_text = "Virgil (Follower - Click or press G to talk)";
                        }
                    } else {
                        for (size_t mi = 0; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
                            const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
                            if ((m->object_flags & ARC_OBJ_FLAG_DESTROYED) != 0u) continue;
                            if (m->tx == htx && m->ty == hty) {
                                char mname[64];
                                copy_obj_name_str(&st->game, m->name_id, mname, sizeof mname, "Interactive Object");
                                if (m->dialog_script_id > 0 && st->game.mob_hp[mi] > 0 &&
                                    st->game.cb_mob_actor[mi] == 0u) {
                                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%s (Talk)", mname);
                                } else if (m->object_type == ARC_OBJ_TYPE_CONTAINER ||
                                           (m->object_type == ARC_OBJ_TYPE_NPC && st->game.mob_hp[mi] <= 0)) {
                                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%s (Loot)", mname);
                                } else if (m->object_type == ARC_OBJ_TYPE_NPC) {
                                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%s (HP: %d/%d)", mname,
                                             (int)st->game.mob_hp[mi],
                                             game_combat_mob_display_max(&st->game, (size_t)mi, m->proto_num));
                                } else {
                                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf, "%s", mname);
                                }
                                st->hud_model.hover_text = st->game.hover_buf;
                                break;
                            }
                        }
                        if (!st->hud_model.hover_text) {
                            for (size_t di = 0; di < ARC_GAME_MAX_GROUND_DROPS; di++) {
                                if (st->game.ground_drops[di].active &&
                                    st->game.ground_drops[di].tx == htx &&
                                    st->game.ground_drops[di].ty == hty &&
                                    st->game.ground_drops[di].name[0]) {
                                    snprintf(st->game.hover_buf, sizeof st->game.hover_buf,
                                             "%.44s (Pick Up)", st->game.ground_drops[di].name);
                                    st->hud_model.hover_text = st->game.hover_buf;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            (void)arc_campaign_advance_time_ms(&st->game.camp, st->clk.tick_ms);
            /* ARC-09: maintained spells drain the caster's fatigue pool
             * once per full campaign second (live ticks run in game_tick_live_world). */
            if (st->clk.source != arc_time_monotonic_ms) {
                (void)arc_mt_combat_tick_maintained(game_cb(&st->game),
                                                    &st->game.camp.mt_state,
                                                    st->clk.tick_ms);
            }
        } else {
            arc_realmap_ctl_tick(&st->ctl, pad_p1, pad_p2);
        }
        st->center_tx = st->ctl.center_tx;
        st->center_ty = st->ctl.center_ty;
    }
}

static void game_update_townmap_view(real_map_window_state *st)
{
    if (!st || !st->game_mode) return;
    arc_game_session *gs = &st->game;
    arc_ui_hud_model *hm = &st->hud_model;
    if (!st->vfs_borrowed) {
        hm->town_map_has_real = 0;
        return;
    }

    const char *loc = (hm->location_name && hm->location_name[0]) ? hm->location_name : "Zephyr Crash Site";
    const char *dir = "crash-site";
    if (strstr(loc, "Shrouded"))        dir = "shrouded hills";
    else if (strstr(loc, "Tarant"))     dir = "tarant";
    else if (strstr(loc, "Black Root")) dir = "black root";
    else if (strstr(loc, "Dernholm"))   dir = "dernholm";
    else if (strstr(loc, "Caladon"))    dir = "caladon";

    if (strcmp(gs->townmap_dir, dir) != 0) {
        gs->townmap_dir[0] = '\0';
        gs->townmap_cols = 0;
        gs->townmap_rows = 0;
        gs->townmap_cached_scale = 0;
        gs->townmap_dirty = 1;
    }
    if (gs->townmap_cols <= 0) {
        char tmi_path[160];
        snprintf(tmi_path, sizeof tmi_path, "townmap\\%s\\%s.tmi", dir, dir);
        size_t tmi_len = 0;
        uint8_t *tmi = (uint8_t *)arc_vfs_read(st->vfs_borrowed, tmi_path, &tmi_len, NULL, 0);
        if (tmi && tmi_len >= 40) {
            int cols = (int)arc_rd_u32(tmi + 20);
            int rows = (int)arc_rd_u32(tmi + 24);
            int ctx  = (int)arc_rd_i32(tmi + 32);
            int cty  = (int)arc_rd_i32(tmi + 36);
            if (cols > 0 && cols <= 512 && rows > 0 && rows <= 512) {
                snprintf(gs->townmap_dir, sizeof gs->townmap_dir, "%s", dir);
                gs->townmap_cols = cols;
                gs->townmap_rows = rows;
                gs->townmap_ctx  = ctx;
                gs->townmap_cty  = cty;
                gs->townmap_dirty = 1;
            }
        }
        free(tmi);
    }

    if (gs->townmap_cols <= 0 || gs->townmap_rows <= 0) {
        hm->town_map_has_real = 0;
        return;
    }
    if (!gs->townmap_px) {
        gs->townmap_px = (uint32_t *)malloc(501u * 326u * sizeof(uint32_t));
        if (!gs->townmap_px) {
            hm->town_map_has_real = 0;
            return;
        }
        gs->townmap_dirty = 1;
    }

    int p1x = game_p1x(st);
    int p1y = game_p1y(st);
    int scale = gs->townmap_zoom_out ? 2 : 1;
    int p1_rx = p1x - gs->townmap_ctx;
    int p1_ry = p1y - gs->townmap_cty;
    int p1_u = gs->townmap_cols * 32 + (p1_ry - p1_rx) * 10;
    int p1_v = gs->townmap_rows * 16 + (p1_rx + p1_ry) * 5;
    int center_u = p1_u + gs->townmap_pan_u;
    int center_v = p1_v + gs->townmap_pan_v;
    int u0 = center_u - (501 * scale) / 2;
    int v0 = center_v - (326 * scale) / 2;

    if (gs->townmap_dirty || gs->townmap_cached_u0 != u0 ||
        gs->townmap_cached_v0 != v0 || gs->townmap_cached_scale != scale) {
        for (size_t i = 0; i < 501u * 326u; i++) {
            gs->townmap_px[i] = 0xFF0A0908u;
        }
        int c0 = (u0 >= 0) ? (u0 / 64) : ((u0 - 63) / 64);
        int c1 = (u0 + 501 * scale - 1) / 64;
        int r0 = (v0 >= 0) ? (v0 / 32) : ((v0 - 31) / 32);
        int r1 = (v0 + 326 * scale - 1) / 32;
        if (c0 < 0) c0 = 0;
        if (r0 < 0) r0 = 0;
        if (c1 >= gs->townmap_cols) c1 = gs->townmap_cols - 1;
        if (r1 >= gs->townmap_rows) r1 = gs->townmap_rows - 1;

        for (int row = r0; row <= r1; row++) {
            for (int col = c0; col <= c1; col++) {
                unsigned idx = (unsigned)row * (unsigned)gs->townmap_cols + (unsigned)col;
                char bmp_path[192];
                snprintf(bmp_path, sizeof bmp_path, "townmap\\%s\\%s%06u.bmp",
                         gs->townmap_dir, gs->townmap_dir, idx);
                size_t blen = 0;
                uint8_t *raw = (uint8_t *)arc_vfs_read(st->vfs_borrowed, bmp_path, &blen, NULL, 0);
                if (!raw) continue;
                if (blen >= 54 && raw[0] == 'B' && raw[1] == 'M') {
                    uint32_t data_off = arc_rd_u32(raw + 10);
                    int32_t  bw = arc_rd_i32(raw + 18);
                    int32_t  bh = arc_rd_i32(raw + 22);
                    uint16_t bpp = arc_rd_u16(raw + 28);
                    uint32_t comp = arc_rd_u32(raw + 30);
                    uint32_t ncol = arc_rd_u32(raw + 46);
                    if (ncol == 0u || ncol > 256u) ncol = 256u;
                    int top_down = (bh < 0);
                    int abs_h = top_down ? -bh : bh;
                    if (bw == 64 && abs_h == 32 && bpp == 8 && comp == 0 &&
                        data_off >= 54u + ncol * 4u &&
                        (uint64_t)data_off + 64u * 32u <= blen) {
                        uint32_t pal[256];
                        memset(pal, 0, sizeof pal);
                        for (uint32_t pi = 0; pi < ncol; pi++) {
                            uint8_t b = raw[54 + pi * 4 + 0];
                            uint8_t g = raw[54 + pi * 4 + 1];
                            uint8_t r = raw[54 + pi * 4 + 2];
                            pal[pi] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
                        }
                        int tu = col * 64;
                        int tv = row * 32;
                        int sx0 = (tu - u0) / scale;
                        int sx1 = (tu + 63 - u0) / scale;
                        int sy0 = (tv - v0) / scale;
                        int sy1 = (tv + 31 - v0) / scale;
                        if (sx0 < 0) sx0 = 0;
                        if (sy0 < 0) sy0 = 0;
                        if (sx1 >= 501) sx1 = 500;
                        if (sy1 >= 326) sy1 = 325;
                        for (int sy = sy0; sy <= sy1; sy++) {
                            int mv = v0 + sy * scale;
                            int lv = mv - tv;
                            if (lv < 0 || lv >= 32) continue;
                            int brow = top_down ? lv : (31 - lv);
                            const uint8_t *srow = raw + data_off + (size_t)brow * 64u;
                            uint32_t *drow = gs->townmap_px + (size_t)sy * 501u;
                            for (int sx = sx0; sx <= sx1; sx++) {
                                int mu = u0 + sx * scale;
                                int lu = mu - tu;
                                if (lu < 0 || lu >= 64) continue;
                                drow[sx] = pal[srow[lu]];
                            }
                        }
                    }
                }
                free(raw);
            }
        }
        gs->townmap_cached_u0 = u0;
        gs->townmap_cached_v0 = v0;
        gs->townmap_cached_scale = scale;
        gs->townmap_dirty = 0;
    }

    gs->skin.town_map_view.px = gs->townmap_px;
    gs->skin.town_map_view.w  = 501;
    gs->skin.town_map_view.h  = 326;
    hm->town_map_has_real     = 1;
    hm->town_map_zoom_out     = gs->townmap_zoom_out;
    hm->town_p1_px            = (p1_u - u0) / scale;
    hm->town_p1_py            = (p1_v - v0) / scale;
    if (st->coop || gs->virgil_joined) {
        int p2x = st->rms_vfs.rms.scene.coop.p2x;
        int p2y = st->rms_vfs.rms.scene.coop.p2y;
        int p2_rx = p2x - gs->townmap_ctx;
        int p2_ry = p2y - gs->townmap_cty;
        int p2_u = gs->townmap_cols * 32 + (p2_ry - p2_rx) * 10;
        int p2_v = gs->townmap_rows * 16 + (p2_rx + p2_ry) * 5;
        hm->town_p2_px = (p2_u - u0) / scale;
        hm->town_p2_py = (p2_v - v0) / scale;
    } else {
        hm->town_p2_px = -1;
        hm->town_p2_py = -1;
    }

    int poi_n = 0;
    for (int pass = 0; pass < 3 && poi_n < 8; pass++) {
        for (size_t mi = 0; mi < st->rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS && poi_n < 8; mi++) {
            const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
            if ((m->object_flags & ARC_OBJ_FLAG_DESTROYED) != 0u) continue;
            int dx = m->tx - p1x; if (dx < 0) dx = -dx;
            int dy = m->ty - p1y; if (dy < 0) dy = -dy;
            if (dx > 85 || dy > 85) continue;

            int kind = -1;
            if (pass == 0) {
                if (m->dialog_script_id <= 0 || gs->mob_hp[mi] <= 0) continue;
                if (m->dialog_script_id == 1040 || m->dialog_script_id == 1140) kind = 1;
                else kind = m->inven_source > 0 ? 4 : 0;
            } else if (pass == 1) {
                if (m->object_type != ARC_OBJ_TYPE_CONTAINER || gs->mob_looted[mi] ||
                    game_is_merchant_stock_container(gs, m)) continue;
                if (dx > 45 || dy > 45) continue;
                kind = 2;
            } else {
                if (m->object_type != ARC_OBJ_TYPE_NPC || m->dialog_script_id != 0 ||
                    gs->mob_hp[mi] <= 0) continue;
                if (dx > 45 || dy > 45) continue;
                kind = 3;
            }

            int m_rx = m->tx - gs->townmap_ctx;
            int m_ry = m->ty - gs->townmap_cty;
            int m_u  = gs->townmap_cols * 32 + (m_ry - m_rx) * 10;
            int m_v  = gs->townmap_rows * 16 + (m_rx + m_ry) * 5;
            int px_m = (m_u - u0) / scale;
            int py_m = (m_v - v0) / scale;
            if (px_m < 14 || px_m > 486 || py_m < 14 || py_m > 312) continue;

            char lbl[48];
            copy_mob_name_str(gs, m, lbl, sizeof lbl, "");
            if (!lbl[0]) continue;
            if (pass == 0 && (strcmp(lbl, "Townsperson") == 0 || strcmp(lbl, "Guard") == 0)) continue;
            int dup = 0;
            for (int k = 0; k < poi_n; k++) {
                int pdx = hm->town_poi_px[k] - px_m; if (pdx < 0) pdx = -pdx;
                int pdy = hm->town_poi_py[k] - py_m; if (pdy < 0) pdy = -pdy;
                if (strcmp(gs->townmap_poi_bufs[k], lbl) == 0 || (pdx < 28 && pdy < 16)) {
                    dup = 1;
                    break;
                }
            }
            if (dup) continue;

            snprintf(gs->townmap_poi_bufs[poi_n], sizeof gs->townmap_poi_bufs[poi_n], "%s", lbl);
            hm->town_poi_px[poi_n]     = px_m;
            hm->town_poi_py[poi_n]     = py_m;
            hm->town_poi_kind[poi_n]   = kind;
            hm->town_poi_labels[poi_n] = gs->townmap_poi_bufs[poi_n];
            poi_n++;
        }
    }
    hm->town_poi_count = poi_n;
}

static void game_sync_ground_drop_objs(real_map_window_state *st)
{
    if (!st->game_mode) return;

    arc_game_session *gs = &st->game;
    size_t drop_n = 0;
    for (int i = 0; i < ARC_GAME_MAX_GROUND_DROPS; i++) {
        if (!gs->ground_drops[i].active ||
            gs->ground_drops[i].map_id != gs->active_map_id) continue;

        uint32_t aid = 0u;
        int32_t pro_id = gs->ground_drops[i].pro_id;
        if (pro_id > 0 && gs->protos_ref && gs->vfs_borrowed) {
            arc_map_gameplay_fields gf = {0};
            if (arc_map_resolve_pro_gameplay(gs->protos_ref, pro_id, &gf) == ARC_FMT_OK &&
                gf.item_inv_aid != 0u) {
                uint32_t g_aid = gf.item_inv_aid & ~(3u << 12);
                arc_objaid_result cres;
                if (arc_objaid_resolve(&st->rms_vfs.rms.objaid_tables, g_aid,
                        game_vfs_exists_cb, gs->vfs_borrowed, &cres) == ARC_FMT_OK &&
                    cres.file_exists) {
                    aid = g_aid;
                } else if (arc_objaid_resolve(&st->rms_vfs.rms.objaid_tables, gf.item_inv_aid,
                               game_vfs_exists_cb, gs->vfs_borrowed, &cres) == ARC_FMT_OK &&
                           cres.file_exists) {
                    aid = gf.item_inv_aid;
                }
            }
        }
        if (aid == 0u) aid = 0x00000001u;
        gs->ground_drop_objs[drop_n++] = (arc_scene_obj){
            .tx = gs->ground_drops[i].tx,
            .ty = gs->ground_drops[i].ty,
            .art_id = aid,
            .object_type = ARC_OBJ_TYPE_GENERIC,
            .object_flags = ARC_OBJ_FLAG_FLAT
        };
    }
    for (size_t i = 0u;
         i < ARC_GAME_MAX_VFX &&
         drop_n < (size_t)(ARC_GAME_MAX_GROUND_DROPS + ARC_GAME_MAX_VFX);
         i++) {
        if (!gs->vfx[i].active) continue;
        gs->ground_drop_objs[drop_n++] = (arc_scene_obj){
            .tx = gs->vfx[i].tx,
            .ty = gs->vfx[i].ty,
            .art_id = gs->vfx[i].aid,
            .object_type = ARC_OBJ_TYPE_GENERIC,
            .object_flags = gs->vfx[i].translucent ? ARC_SCENE_OBJ_FLAG_BLEND_ADD : 0u,
            .scenery_flags = 1u
        };
    }
    st->rms_vfs.rms.adapter.extra_objs = gs->ground_drop_objs;
    st->rms_vfs.rms.adapter.extra_count = drop_n;
}

static uint64_t fnv64_bytes(uint64_t h, const void *ptr, size_t n)
{
    const unsigned char *p = (const unsigned char *)ptr;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ (uint64_t)p[i]) * UINT64_C(1099511628211);
    }
    return h;
}

static uint64_t real_map_hash_float_texts(uint64_t h, const real_map_window_state *st)
{
    for (size_t i = 0u; i < ARC_GAME_MAX_FLOATS; i++) {
        const game_float_text *f = &st->game.floats[i];
        if (!f->active || f->dur_ms == 0u || !f->text[0]) continue;
        h = game_hud_art_hash_word(h, (uint32_t)i);
        h = game_hud_art_hash_word(h, (uint32_t)f->tx);
        h = game_hud_art_hash_word(h, (uint32_t)f->ty);
        h = game_hud_art_hash_word(h, (uint32_t)(((uint64_t)f->elapsed_ms * UINT64_C(1000) + st->live_sub_us) / 4000u));
        h = game_hud_art_hash_word(h, f->dur_ms);
        h = game_hud_art_hash_word(h, f->argb);
        h = game_hud_art_hash_name(h, f->text);
    }
    return h;
}

static uint64_t real_map_hash_world_overlays(uint64_t h, const real_map_window_state *st)
{
    for (size_t i = 0u; i < ARC_GAME_MAX_PROJS; i++) {
        const game_proj_entry *p = &st->game.projs[i];
        if (!p->active) continue;
        h = game_hud_art_hash_word(h, (uint32_t)i);
        h = game_hud_art_hash_word(h, (uint32_t)p->kind);
        h = game_hud_art_hash_word(h, (uint32_t)(((uint64_t)p->elapsed_ms * UINT64_C(1000) + st->live_sub_us) / 4000u));
        h = game_hud_art_hash_word(h, (uint32_t)p->from_tx);
        h = game_hud_art_hash_word(h, (uint32_t)p->from_ty);
        h = game_hud_art_hash_word(h, (uint32_t)p->to_tx);
        h = game_hud_art_hash_word(h, (uint32_t)p->to_ty);
    }

    if (st->game_mode) {
        size_t mn = st->rms_vfs.mob_count;
        if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
        for (size_t mi = 0u; mi < mn; mi++) {
            if (!st->game.mob_trap_spotted[mi] || st->game.mob_trap_disarmed[mi]) continue;
            const arc_map_mob_meta *m = &st->rms_vfs.mob_meta[mi];
            h = game_hud_art_hash_word(h, mi);
            h = game_hud_art_hash_word(h, (uint32_t)m->tx);
            h = game_hud_art_hash_word(h, (uint32_t)m->ty);
        }
        h = real_map_hash_float_texts(h, st);
    }
    return h;
}

static uint64_t real_map_hash_hud(uint64_t h, const real_map_window_state *st, int skip_cursor)
{
    const arc_ui_hud_model *hm = &st->hud_model;
    h = game_hud_art_hash_word(h, (uint32_t)st->hud.story_mode);
    h = game_hud_art_hash_word(h, (uint32_t)st->hud.layout.overlay_kind);
    if (skip_cursor) {
        arc_ui_hud_model hm_copy = *hm;
        hm_copy.p1_cursor_active = 0;
        hm_copy.p1_cursor_x = 0;
        hm_copy.p1_cursor_y = 0;
        h = fnv64_bytes(h, &hm_copy, sizeof hm_copy);
        int x_off = (st->render_w > 800) ? (st->render_w - 800) / 2 : 0;
        int over_clock = 0;
        if (hm->p1_cursor_active) {
            int mx = hm->p1_cursor_x - x_off, my = hm->p1_cursor_y;
            over_clock = (mx >= 560 && mx <= 592 && my >= 2 && my <= 36) ||
                         (mx >= 647 && mx <= 776 && my >= 4 && my <= 34);
        }
        h = game_hud_art_hash_word(h, (uint32_t)over_clock);
    } else {
        h = fnv64_bytes(h, hm, sizeof *hm);
    }
    h = game_hud_art_hash_word(h, st->game.hud_art_hash);
    h = game_hud_art_hash_name(h, hm->npc_text);
    for (int i = 0; i < ARC_HUD_MAX_REPLIES; i++) {
        h = game_hud_art_hash_name(h, hm->replies[i]);
    }
    h = game_hud_art_hash_name(h, hm->pc_name);
    h = game_hud_art_hash_name(h, hm->pc_race_bg);
    for (int i = 0; i < 12; i++) h = game_hud_art_hash_name(h, hm->inv_items[i]);
    for (int i = 0; i < 6; i++)  h = game_hud_art_hash_name(h, hm->quest_titles[i]);
    for (int i = 0; i < 6; i++)  h = game_hud_art_hash_name(h, hm->rumor_titles[i]);
    for (int i = 0; i < 6; i++)  h = game_hud_art_hash_name(h, hm->kill_titles[i]);
    h = game_hud_art_hash_name(h, hm->location_name);
    h = game_hud_art_hash_name(h, hm->hover_text);
    h = game_hud_art_hash_name(h, hm->status_line);
    h = game_hud_art_hash_name(h, hm->eq_weapon);
    h = game_hud_art_hash_name(h, hm->eq_armor);
    h = game_hud_art_hash_name(h, hm->eq_boots);
    h = game_hud_art_hash_name(h, hm->eq_ring);
    h = game_hud_art_hash_name(h, hm->eq_helmet);
    h = game_hud_art_hash_name(h, hm->eq_gauntlet);
    h = game_hud_art_hash_name(h, hm->eq_shield);
    h = game_hud_art_hash_name(h, hm->eq_ring2);
    h = game_hud_art_hash_name(h, hm->eq_neck);
    h = game_hud_art_hash_name(h, hm->loot_title);
    for (int i = 0; i < 6; i++) h = game_hud_art_hash_name(h, hm->loot_items[i]);
    h = game_hud_art_hash_name(h, hm->barter_merchant_name);
    for (int i = 0; i < ARC_UI_BARTER_ITEMS; i++) {
        h = game_hud_art_hash_name(h, hm->barter_items[i]);
    }
    h = game_hud_art_hash_name(h, hm->dlg_npc_name);
    h = game_hud_art_hash_name(h, hm->dlg_npc_reaction_label);
    for (int i = 0; i < 8; i++) h = game_hud_art_hash_name(h, hm->town_poi_labels[i]);
    if (st->game_mode) {
        h = game_hud_art_hash_word(h, (uint32_t)st->game.townmap_dirty);
        h = game_hud_art_hash_word(h, (uint32_t)st->game.townmap_cached_u0);
        h = game_hud_art_hash_word(h, (uint32_t)st->game.townmap_cached_v0);
        h = game_hud_art_hash_word(h, (uint32_t)st->game.townmap_cached_scale);
    }
    return h;
}

static uint64_t real_map_hud_overlay_sig(const real_map_window_state *st, int w, int h)
{
    uint64_t sig = UINT64_C(14695981039346656037);
    sig = game_hud_art_hash_word(sig, (uint32_t)w);
    sig = game_hud_art_hash_word(sig, (uint32_t)h);
    sig = game_hud_art_hash_word(sig, (uint32_t)st->hud_enabled);
    sig = game_hud_art_hash_word(sig, (uint32_t)st->game_mode);
    if (st->hud_enabled) {
        sig = real_map_hash_hud(sig, st, 1);
        sig = game_hud_art_hash_word(sig, (uint32_t)st->hud.layout.cfg.compact_ui);
        sig = game_hud_art_hash_word(sig, (uint32_t)st->hud.layout.story_open);
        sig = game_hud_art_hash_word(sig, (uint32_t)st->hud.layout.overlay_owner);
    }
    return sig;
}

static uint64_t real_map_compose_sig(const real_map_window_state *st,
                                     const arc_surface *s,
                                     arc_coop_cam cam)
{
    const arc_scene *sc = &st->rms_vfs.rms.scene;
    uint64_t h = UINT64_C(14695981039346656037);
    h = game_hud_art_hash_word(h, (uint32_t)s->w);
    h = game_hud_art_hash_word(h, (uint32_t)s->h);
    h = game_hud_art_hash_word(h, (uint32_t)st->coop);
    h = game_hud_art_hash_word(h, (uint32_t)st->hud_enabled);
    h = game_hud_art_hash_word(h, (uint32_t)st->game_mode);
    h = game_hud_art_hash_word(h, (uint32_t)st->gfx_quality);
    h = game_hud_art_hash_word(h, (uint32_t)st->gfx_crt);
    h = game_hud_art_hash_word(h, st->game_mode ? (uint32_t)st->hud_model.minute : 0u);
    if (st->game_mode) {
        h = game_hud_art_hash_word(h, (uint32_t)st->game.fow.generation);
        h = game_hud_art_hash_word(h, (uint32_t)(st->game.fow.generation >> 32));
        h = game_hud_art_hash_word(h, (uint32_t)st->game.weather.kind);
        h = game_hud_art_hash_word(h, (uint32_t)st->game.p1_indoor);
    }
    h = fnv64_bytes(h, &cam, sizeof cam);
    h = fnv64_bytes(h, &sc->coop, sizeof sc->coop);
    h = fnv64_bytes(h, &sc->los, sizeof sc->los);
    h = game_hud_art_hash_word(h, (uint32_t)sc->proj.origin_x_px);
    h = game_hud_art_hash_word(h, (uint32_t)sc->proj.origin_y_px);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p1_off_x);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p1_off_y);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_off_x);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_off_y);
    if (st->live && st->clk.source == arc_time_monotonic_ms) {
        h = game_hud_art_hash_word(h, (uint32_t)st->live_cam_sub_x_fp);
        h = game_hud_art_hash_word(h, (uint32_t)st->live_cam_sub_y_fp);
        h = game_hud_art_hash_word(h, (uint32_t)st->live_p1_sub_x_fp);
        h = game_hud_art_hash_word(h, (uint32_t)st->live_p1_sub_y_fp);
        h = game_hud_art_hash_word(h, (uint32_t)st->live_p2_sub_x_fp);
        h = game_hud_art_hash_word(h, (uint32_t)st->live_p2_sub_y_fp);
    }
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p1_base_aid);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p2_base_aid);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p1_rot);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p1_anim);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p1_frame);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p2_rot);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p2_anim);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p2_frame);
    int has_vfx = 0;
    for (size_t i = 0u; i < ARC_GAME_MAX_VFX; i++) {
        if (st->game.vfx[i].active) {
            has_vfx = 1;
            break;
        }
    }
    if (sc->stats.last_frame_auto_anim_objs > 0u || has_vfx) {
        h = game_hud_art_hash_word(h, sc->anim_time_ms / 50u);
    }
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p1_use_weapon);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p1_weapon);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p2_use_weapon);
    h = game_hud_art_hash_word(h, st->rms_vfs.rms.p2_weapon);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p1_pal);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_pal);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_aim_active);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_aim_x);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_aim_y);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_target_active);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_target_tx);
    h = game_hud_art_hash_word(h, (uint32_t)sc->p2_target_ty);
    h = game_hud_art_hash_word(h, sc->ground_cache_gen);
    h = game_hud_art_hash_word(h, (uint32_t)sc->enable_roofs);
    h = game_hud_art_hash_word(h, (uint32_t)sc->roof_focus_active);
    h = game_hud_art_hash_word(h, (uint32_t)sc->roof_focus_tx);
    h = game_hud_art_hash_word(h, (uint32_t)sc->roof_focus_ty);
    h = game_hud_art_hash_word(h, (uint32_t)sc->enable_lighting);
    h = game_hud_art_hash_word(h, sc->ambient_r);
    h = game_hud_art_hash_word(h, sc->ambient_g);
    h = game_hud_art_hash_word(h, sc->ambient_b);
    h = game_hud_art_hash_word(h, (uint32_t)sc->draw_markers);
    h = game_hud_art_hash_word(h, (uint32_t)st->rms_vfs.rms.adapter.skip_mob_active);
    h = game_hud_art_hash_word(h, (uint32_t)st->rms_vfs.rms.adapter.skip_mob_tx);
    h = game_hud_art_hash_word(h, (uint32_t)st->rms_vfs.rms.adapter.skip_mob_ty);
    if (st->rms_vfs.rms.adapter.walk_win != NULL) {
        const arc_walk_win *ww = st->rms_vfs.rms.adapter.walk_win;
        h = game_hud_art_hash_word(h, (uint32_t)ww->open_door_count);
        for (int i = 0; i < ww->open_door_count && i < ARC_WALKWIN_MAX_OPEN_DOORS; i++) {
            h = game_hud_art_hash_word(h, (uint32_t)ww->open_doors_tx[i]);
            h = game_hud_art_hash_word(h, (uint32_t)ww->open_doors_ty[i]);
        }
    }

    size_t n_mobs = st->rms_vfs.mob_count;
    h = game_hud_art_hash_word(h, n_mobs);
    for (size_t i = 0; i < n_mobs; i++) {
        const arc_scene_obj *m = &st->rms_vfs.mob_objs[i];
        h = game_hud_art_hash_word(h, (uint32_t)m->tx);
        h = game_hud_art_hash_word(h, (uint32_t)m->ty);
        h = game_hud_art_hash_word(h, (uint32_t)m->offset_x);
        h = game_hud_art_hash_word(h, (uint32_t)m->offset_y);
        h = game_hud_art_hash_word(h, m->art_id);
        h = game_hud_art_hash_word(h, m->object_flags);
        h = game_hud_art_hash_word(h, m->object_type);
        h = game_hud_art_hash_word(h, m->scenery_flags);
        h = game_hud_art_hash_word(h, m->arrival_order);
    }

    size_t n_drops = st->rms_vfs.rms.adapter.extra_count;
    h = game_hud_art_hash_word(h, n_drops);
    if (st->rms_vfs.rms.adapter.extra_objs && n_drops > 0u) {
        h = fnv64_bytes(h, st->rms_vfs.rms.adapter.extra_objs,
                        n_drops * sizeof(arc_scene_obj));
    }

    h = real_map_hash_world_overlays(h, st);
    if (st->hud_enabled) {
        h = real_map_hash_hud(h, st, 0);
    }
    return h;
}

static inline int32_t iso_rem_px_us(int32_t delta, int32_t scale,
                                    uint64_t rem_us, uint64_t dur_us)
{
    int64_t num = -(int64_t)delta * (int64_t)scale * (int64_t)rem_us;
    int64_t half = (int64_t)(dur_us / 2u);
    return (int32_t)((num >= 0 ? num + half : num - half) / (int64_t)dur_us);
}

static inline int32_t iso_rem_fp_us(int32_t delta, int32_t scale,
                                    uint64_t rem_us, uint64_t dur_us)
{
    int64_t num = -(int64_t)delta * (int64_t)scale * (int64_t)rem_us * INT64_C(65536);
    int64_t half = (int64_t)(dur_us / 2u);
    return (int32_t)((num >= 0 ? num + half : num - half) / (int64_t)dur_us);
}

static inline int32_t fp_round_px(int32_t fp)
{
    return (int32_t)(((int64_t)fp + (fp >= 0 ? 32768 : -32768)) / 65536);
}

typedef struct real_map_frame_save {
    int orig_ox, orig_oy, orig_p1x, orig_p1y, orig_p2x, orig_p2y;
    struct { size_t idx; int32_t ox, oy; } saved_mobs[64];
    size_t saved_mob_n;
} real_map_frame_save;

static int real_map_prepare_world_frame(real_map_window_state *st, uint64_t frame,
                                        real_map_frame_save *sv)
{
    if (!(st->advance_done_valid && st->advance_done_frame == frame)) {
        if (st->game_mode && st->live && st->vfs_borrowed &&
            st->clk.source == arc_time_monotonic_ms) {
            int want_track = (st->game.screen == ARC_GAME_INGAME) ? 2 : 1;
            /* ARC-15: the map's sound schemes drive the mixer, not just the
             * screen heuristic — the sector's musicSchemeIdx (SEC 0xAA0003)
             * selects the track; unmapped schemes keep the selected track
             * and are counted in the bus census. */
            if (st->game.screen == ARC_GAME_INGAME && st->rms_vfs.loader) {
                int32_t mscheme = arc_map_sector_music_scheme(st->rms_vfs.loader,
                                                              st->center_tx,
                                                              st->center_ty);
                int scheme_track = arc_sfx_scheme_track(&st->game.sfx, mscheme);
                if (scheme_track != 0) {
                    want_track = scheme_track;
                } else if (st->game.music_pending_valid) {
                    want_track = st->game.music_pending_track;
                } else if (st->game.music_track != 0) {
                    /* ARC-26: unmapped schemes keep the CURRENT track — also
                     * rule-installed ones (ids > 2), not just the stand-ins. */
                    want_track = st->game.music_track;
                }
            }
            game_set_music_track(&st->game, st->vfs_borrowed, want_track);
            game_poll_music_loader(&st->game);
            game_music_reap_fade(&st->game);
            /* Track switches preserve UI and ambient voices. */
            if (st->game.screen != (arc_game_screen)st->sfx_last_screen) {
                st->sfx_last_screen = (int)st->game.screen;
                game_sfx_fire(&st->game, ARC_SFX_UI, (int32_t)st->game.screen);
            }
            if (st->game.screen == ARC_GAME_INGAME && st->rms_vfs.loader) {
                game_audio_lock(&st->game);
                arc_sfx_bus_ambient(&st->game.sfx,
                                    arc_map_sector_ambient_scheme(st->rms_vfs.loader,
                                                                  st->center_tx,
                                                                  st->center_ty));
                game_audio_unlock(&st->game);
            }
        }

        if (st->live) {
            real_map_advance_live(st);
        }
        if (st->game_mode && st->game.screen != ARC_GAME_SPLASH) {
            game_splash_stop(&st->game);
        }
        st->advance_done_valid = 1;
        st->advance_done_frame = frame;
    }

    if (st->game_mode && st->game.screen != ARC_GAME_INGAME) {
        st->last_frame_valid = 0;
        st->cam_smooth_valid = 0;
        st->last_render_valid = 0;
        st->last_hud_valid = 0;
        st->hud_gpu_was_bar_only = 0;
        st->last_gpu_valid = 0;
        return 1;
    }

    /* B-116: sync the visible P2 target-cursor overlay (aim reticle at the
     * pad cursor pixel, confirmed companion target tile) before rendering. */
    if (st->coop) {
        arc_scene_set_p2_overlay(&st->rms_vfs.rms.scene, st->p2_aim_seen,
                                 st->pad_p2.cx, st->pad_p2.cy,
                                 st->ctl.p2_has_target, st->ctl.p2_target_tx,
                                 st->ctl.p2_target_ty);
    }
    sv->orig_ox = st->rms_vfs.rms.scene.proj.origin_x_px;
    sv->orig_oy = st->rms_vfs.rms.scene.proj.origin_y_px;
    sv->orig_p1x = st->rms_vfs.rms.scene.p1_off_x;
    sv->orig_p1y = st->rms_vfs.rms.scene.p1_off_y;
    sv->orig_p2x = st->rms_vfs.rms.scene.p2_off_x;
    sv->orig_p2y = st->rms_vfs.rms.scene.p2_off_y;
    sv->saved_mob_n = 0u;
    st->live_sub_us = 0u;
    st->live_cam_sub_x_fp = st->live_cam_sub_y_fp = 0;
    st->live_p1_sub_x_fp = st->live_p1_sub_y_fp = 0;
    st->live_p2_sub_x_fp = st->live_p2_sub_y_fp = 0;
    if (st->game_mode && st->live && st->clk.source == arc_time_monotonic_ms &&
        st->clk.tick_ms > 0u) {
        arc_scene_set_anim_time_ms(&st->rms_vfs.rms.scene, (uint32_t)st->clk.sim_ms);
        uint64_t now_us = arc_time_monotonic_us(NULL);
        uint64_t tick_us = (uint64_t)st->clk.tick_ms * UINT64_C(1000);
        uint64_t sub_us = (st->live_tick_anchor_us > 0u && now_us > st->live_tick_anchor_us)
            ? now_us - st->live_tick_anchor_us : st->clk.accum_ms * UINT64_C(1000);
        if (sub_us > tick_us) sub_us = tick_us;
        st->live_sub_us = sub_us;
        if ((st->game.step_d1x != 0 || st->game.step_d1y != 0) &&
            st->game.p1_step_dur_ms > 0u) {
            uint64_t dur_us = (uint64_t)st->game.p1_step_dur_ms * UINT64_C(1000);
            uint64_t el_us = (uint64_t)st->game.p1_step_ms * UINT64_C(1000) + sub_us;
            if (el_us > dur_us) el_us = dur_us;
            int32_t x_fp = iso_rem_fp_us(st->game.step_d1y - st->game.step_d1x, 40, dur_us - el_us, dur_us);
            int32_t y_fp = iso_rem_fp_us(st->game.step_d1x + st->game.step_d1y, 20, dur_us - el_us, dur_us);
            int32_t px = fp_round_px(x_fp), py = fp_round_px(y_fp);
            st->rms_vfs.rms.scene.p1_off_x = px;
            st->rms_vfs.rms.scene.p1_off_y = py;
            st->live_p1_sub_x_fp = x_fp - px * 65536;
            st->live_p1_sub_y_fp = y_fp - py * 65536;
        }
        if ((st->game.step_d2x != 0 || st->game.step_d2y != 0) &&
            st->game.p2_step_dur_ms > 0u) {
            uint64_t dur_us = (uint64_t)st->game.p2_step_dur_ms * UINT64_C(1000);
            uint64_t el_us = (uint64_t)st->game.p2_step_ms * UINT64_C(1000) + sub_us;
            if (el_us > dur_us) el_us = dur_us;
            int32_t x_fp = iso_rem_fp_us(st->game.step_d2y - st->game.step_d2x, 40, dur_us - el_us, dur_us);
            int32_t y_fp = iso_rem_fp_us(st->game.step_d2x + st->game.step_d2y, 20, dur_us - el_us, dur_us);
            int32_t px = fp_round_px(x_fp), py = fp_round_px(y_fp);
            st->rms_vfs.rms.scene.p2_off_x = px;
            st->rms_vfs.rms.scene.p2_off_y = py;
            st->live_p2_sub_x_fp = x_fp - px * 65536;
            st->live_p2_sub_y_fp = y_fp - py * 65536;
        }
        size_t mn = st->rms_vfs.mob_count;
        if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
        for (size_t mi = 0u; mi < mn && sv->saved_mob_n < 64u; mi++) {
            const game_mob_anim_state *ma = &st->game.mob_anim[mi];
            if ((ma->step_dx != 0 || ma->step_dy != 0) && ma->step_dur_ms > 0u) {
                uint64_t dur_us = (uint64_t)ma->step_dur_ms * UINT64_C(1000);
                uint64_t el_us = (uint64_t)ma->step_ms * UINT64_C(1000) + sub_us;
                if (el_us > dur_us) el_us = dur_us;
                sv->saved_mobs[sv->saved_mob_n].idx = mi;
                sv->saved_mobs[sv->saved_mob_n].ox = st->rms_vfs.mob_objs[mi].offset_x;
                sv->saved_mobs[sv->saved_mob_n].oy = st->rms_vfs.mob_objs[mi].offset_y;
                sv->saved_mob_n++;
                st->rms_vfs.mob_objs[mi].offset_x =
                    iso_rem_px_us(ma->step_dy - ma->step_dx, 40, dur_us - el_us, dur_us);
                st->rms_vfs.mob_objs[mi].offset_y =
                    iso_rem_px_us(ma->step_dx + ma->step_dy, 20, dur_us - el_us, dur_us);
            }
        }
    }
    if (st->game_mode) {
        arc_weather_update(&st->game.weather, st->rms_vfs.rms.scene.anim_time_ms);
        game_sync_scene_roofs_and_lighting(&st->game, &st->rms_vfs, &st->hud_model);
        arc_scene *sc = &st->rms_vfs.rms.scene;
        if (st->smooth_cam_enabled && st->live && st->clk.source == arc_time_monotonic_ms) {
            arc_coop_cam cur_cam = arc_scene_camera(sc);
            int32_t target_x_fp = -(int32_t)sc->p1_off_x * 65536 - st->live_p1_sub_x_fp;
            int32_t target_y_fp = -(int32_t)sc->p1_off_y * 65536 - st->live_p1_sub_y_fp;
            uint64_t now_us = arc_time_monotonic_us(NULL);
            int jdx = cur_cam.x - st->cam_smooth_cx;
            int jdy = cur_cam.y - st->cam_smooth_cy;
            int abs_j = (jdx < 0 ? -jdx : jdx) + (jdy < 0 ? -jdy : jdy);
            if (!st->cam_smooth_valid || abs_j > 6) {
                st->cam_smooth_x_fp = target_x_fp;
                st->cam_smooth_y_fp = target_y_fp;
                st->cam_smooth_valid = 1;
                st->cam_smooth_last_us = now_us;
            } else {
                if (jdx != 0 || jdy != 0) {
                    st->cam_smooth_x_fp += (jdy - jdx) * 40 * 65536;
                    st->cam_smooth_y_fp += (jdx + jdy) * 20 * 65536;
                }
                uint64_t dt_us = (now_us > st->cam_smooth_last_us)
                    ? now_us - st->cam_smooth_last_us : 0u;
                if (dt_us > 250000u) dt_us = 250000u;
                st->cam_smooth_last_us = now_us;
                uint64_t alpha_q16 = (dt_us * UINT64_C(65536)) / (dt_us + UINT64_C(55000));
                if (alpha_q16 > 65536u) alpha_q16 = 65536u;
                int64_t ex = (int64_t)target_x_fp - (int64_t)st->cam_smooth_x_fp;
                int64_t ey = (int64_t)target_y_fp - (int64_t)st->cam_smooth_y_fp;
                st->cam_smooth_x_fp += (int32_t)((ex * (int64_t)alpha_q16) / 65536);
                st->cam_smooth_y_fp += (int32_t)((ey * (int64_t)alpha_q16) / 65536);
                ex = (int64_t)target_x_fp - (int64_t)st->cam_smooth_x_fp;
                ey = (int64_t)target_y_fp - (int64_t)st->cam_smooth_y_fp;
                if (st->game.step_d1x == 0 && st->game.step_d1y == 0 &&
                    ex >= -16384 && ex <= 16384 && ey >= -16384 && ey <= 16384) {
                    st->cam_smooth_x_fp = target_x_fp;
                    st->cam_smooth_y_fp = target_y_fp;
                }
            }
            st->cam_smooth_cx = cur_cam.x;
            st->cam_smooth_cy = cur_cam.y;
            int32_t sx_px = fp_round_px(st->cam_smooth_x_fp);
            int32_t sy_px = fp_round_px(st->cam_smooth_y_fp);
            sc->proj.origin_x_px += sx_px;
            sc->proj.origin_y_px += sy_px;
            st->live_cam_sub_x_fp = st->cam_smooth_x_fp - sx_px * 65536;
            st->live_cam_sub_y_fp = st->cam_smooth_y_fp - sy_px * 65536;
        } else {
            sc->proj.origin_x_px -= sc->p1_off_x;
            sc->proj.origin_y_px -= sc->p1_off_y;
            if (st->live && st->clk.source == arc_time_monotonic_ms) {
                st->live_cam_sub_x_fp = -st->live_p1_sub_x_fp;
                st->live_cam_sub_y_fp = -st->live_p1_sub_y_fp;
            }
        }
    }
    if (!st->coop && !st->ctl.p1_walk) {
        st->rms_vfs.rms.scene.proj.origin_x_px += st->ctl.pan_px;
        st->rms_vfs.rms.scene.proj.origin_y_px += st->ctl.pan_py;
    }
    st->last_render_valid = 1;
    st->last_render_ox = st->rms_vfs.rms.scene.proj.origin_x_px;
    st->last_render_oy = st->rms_vfs.rms.scene.proj.origin_y_px;
    st->last_render_cam = arc_scene_camera(&st->rms_vfs.rms.scene);
    st->rms_vfs.rms.scene.ground_cache_gen = arc_map_loader_generation(st->rms_vfs.loader);
    game_sync_ground_drop_objs(st);

    if (st->hud_enabled) {
        const arc_coop_state *cs = &st->rms_vfs.rms.scene.coop;
        st->hud_model.p2_leash_state = (cs->p2 == ARC_COOP_SPECTATE) ? 0
            : (cs->unreachable ? 3
            : (cs->p2 == ARC_COOP_REGROUP ? 2
            : (game_p2_is_human(st) ? 1 : 0)));
        if (st->game_mode) {
            if (st->hud_model.town_map_open) {
                game_update_townmap_view(st);
            }
            if (st->hud.story_mode == ARC_HUD_STORY_DIALOGUE && !st->hud_model.barter_open &&
                st->game.active_dlg_npc_tx > 0 && st->game.active_dlg_npc_ty > 0) {
                arc_scene_proj dlg_proj = st->rms_vfs.rms.scene.proj;
                int nsx = 0, nsy = 0;
                arc_scene_tile_to_screen(&dlg_proj,
                                         arc_scene_camera(&st->rms_vfs.rms.scene),
                                         st->game.active_dlg_npc_tx,
                                         st->game.active_dlg_npc_ty,
                                         0, 0, &nsx, &nsy);
                st->hud_model.dlg_npc_screen_x = nsx;
                st->hud_model.dlg_npc_screen_y = nsy;
            } else {
                st->hud_model.dlg_npc_screen_x = 0;
                st->hud_model.dlg_npc_screen_y = 0;
            }
        }
        st->hud_model.p1_cursor_active = st->p1_aim_seen || (st->game_mode && (st->game.mouse_x > 0 || st->game.mouse_y > 0));
        st->hud_model.p1_cursor_x = st->p1_aim_seen ? st->pad_p1.cx : st->game.mouse_x;
        st->hud_model.p1_cursor_y = st->p1_aim_seen ? st->pad_p1.cy : st->game.mouse_y;
        game_sync_hud_item_art(&st->game, &st->hud_model);
    }
    return 0;
}

static void real_map_restore_world_frame(real_map_window_state *st,
                                         const real_map_frame_save *sv)
{
    for (size_t si = 0u; si < sv->saved_mob_n; si++) {
        size_t mi = sv->saved_mobs[si].idx;
        st->rms_vfs.mob_objs[mi].offset_x = sv->saved_mobs[si].ox;
        st->rms_vfs.mob_objs[mi].offset_y = sv->saved_mobs[si].oy;
    }
    st->rms_vfs.rms.scene.proj.origin_x_px = sv->orig_ox;
    st->rms_vfs.rms.scene.proj.origin_y_px = sv->orig_oy;
    st->rms_vfs.rms.scene.p1_off_x = sv->orig_p1x;
    st->rms_vfs.rms.scene.p1_off_y = sv->orig_p1y;
    st->rms_vfs.rms.scene.p2_off_x = sv->orig_p2x;
    st->rms_vfs.rms.scene.p2_off_y = sv->orig_p2y;
}

static void real_map_compose(void *ctx, arc_surface *s, uint64_t frame)
{
    real_map_window_state *st = (real_map_window_state *)ctx;
    if (!st || !s || !s->px) return;

    real_map_frame_save sv;
    if (real_map_prepare_world_frame(st, frame, &sv) != 0) {
        st->hud_model.p1_cursor_active = st->p1_aim_seen;
        st->hud_model.p1_cursor_x = st->pad_p1.cx;
        st->hud_model.p1_cursor_y = st->pad_p1.cy;
        game_render_frontend(&st->game, &st->hud, &st->hud_model, s);
        arc_surface_dirty_all(s);
        return;
    }

    int live_idle_eligible = (st->live && st->clk.source == arc_time_monotonic_ms);
    uint64_t frame_sig = 0u;
    if (live_idle_eligible) {
        frame_sig = real_map_compose_sig(st, s, arc_scene_camera(&st->rms_vfs.rms.scene));
        if (frame > 0u && st->last_frame_valid && frame_sig == st->last_frame_sig) {
            real_map_restore_world_frame(st, &sv);
            return;
        }
    }

    uint64_t pin_ov0 = st->rms_vfs.rms.scene.stats.pin_overflow;
    uint64_t fb0 = st->rms_vfs.rms.scene.stats.fallback_draws;
    int render_rc = arc_real_map_scene_render(&st->rms_vfs.rms, s);
    game_render_spotted_traps(st, s, NULL, SIZE_MAX);
    game_render_projectiles(st, s, NULL, SIZE_MAX);
    if (st->game_mode && st->clk.source == arc_time_monotonic_ms) {
        arc_coop_cam cam = arc_scene_camera(&st->rms_vfs.rms.scene);
        arc_scene_proj proj = st->rms_vfs.rms.scene.proj;
        proj.origin_x_px = proj.origin_y_px = 0;
        int ox, oy;
        arc_scene_tile_to_screen(&proj, cam, 0, 0, 0, 0, &ox, &oy);
        (void)arc_main_weather_drops_to_surface(&st->game.weather,
            st->rms_vfs.rms.scene.anim_time_ms * UINT64_C(1000), s,
            -ox, -oy, (int)st->game.p1_indoor);
    }
    game_render_float_texts(st, s);
    real_map_restore_world_frame(st, &sv);
    int hud_rc = 0;
    if (st->hud_enabled) {
        hud_rc = arc_ui_hud_render(&st->hud, s, &st->hud_model);
    }
    arc_surface_dirty_all(s);
    if (live_idle_eligible) {
        const arc_scene *sc = &st->rms_vfs.rms.scene;
        int gc_ok = (!sc->ground_cache || !sc->proj.iso_mode || sc->ground_cache->valid);
        if (render_rc == 0 && hud_rc == 0 &&
            sc->stats.pin_overflow == pin_ov0 &&
            sc->stats.fallback_draws == fb0 &&
            gc_ok) {
            st->last_frame_sig = frame_sig;
            st->last_frame_valid = 1;
        } else {
            st->last_frame_valid = 0;
        }
    }
}

static void real_map_gpu_shutdown(void *ctx)
{
    real_map_window_state *st = ctx;
    if (st->gpu_inited) {
        arc_gpu_ctx_get_stats(&st->gpu, &st->gpu_stats_saved);
        arc_gpu_ctx_destroy(&st->gpu);
        st->gpu_inited = 0;
    }
    free(st->hud_gpu_px);
    st->hud_gpu_px = NULL;
    st->last_hud_valid = 0;
    st->hud_gpu_was_bar_only = 0;
    st->last_gpu_valid = 0;
}

static int game_raster_gpu_float_label(void *ctx, const char *text, uint32_t argb,
                                       uint32_t *rgba_out, int max_w, int max_h,
                                       int *out_w, int *out_h)
{
    real_map_window_state *st = (real_map_window_state *)ctx;
    if (!st || !text || !text[0] || !rgba_out || max_w <= 0 || max_h <= 0 ||
        !out_w || !out_h) return -1;
    int tw = 0, th = 0;
    arc_ui_hud_measure_text(&st->hud, text, &tw, &th);
    int lw = tw + 2, lh = th + 2;
    if (lw <= 0 || lh <= 0) return -1;
    if (lw > max_w || lh > max_h) {
        *out_w = lw;
        *out_h = lh;
        return 1;
    }
    arc_surface ls;
    arc_surface_init(&ls, rgba_out, max_w, max_h);
    arc_ui_hud_draw_text(&st->hud, &ls, text, 1, 1, 0xFF000000u);
    arc_ui_hud_draw_text(&st->hud, &ls, text, 0, 0, (argb & 0x00FFFFFFu) | 0xFF000000u);
    *out_w = lw;
    *out_h = lh;
    return 0;
}

static size_t game_gpu_lights(const real_map_window_state *st,
                              arc_scene_light out[ARC_GPU_MAX_DYN_LIGHTS])
{
    if (!st || !st->game_mode || !st->rms_vfs.rms.scene.enable_lighting) return 0u;
    const arc_scene *sc = &st->rms_vfs.rms.scene;
    size_t n = 0u;
    int amb = ((int)sc->ambient_r + sc->ambient_g + sc->ambient_b) / 3;
    if (amb < 160) {
        int dark = 160 - amb;
        uint8_t pr = (uint8_t)(70 + (dark * 70) / 160);
        uint8_t pg = (uint8_t)(58 + (dark * 56) / 160);
        uint8_t pb = (uint8_t)(44 + (dark * 38) / 160);
        out[n++] = (arc_scene_light){
            .tx = sc->coop.p1x, .ty = sc->coop.p1y,
            .offset_x = sc->p1_off_x, .offset_y = sc->p1_off_y,
            .flags = ARC_SCENE_LIGHT_FLAG_NO_HALO,
            .r = pr, .g = pg, .b = pb
        };
        if (st->hud_model.coop_active && sc->coop.p2 != ARC_COOP_SPECTATE) {
            out[n++] = (arc_scene_light){
                .tx = sc->coop.p2x, .ty = sc->coop.p2y,
                .offset_x = sc->p2_off_x, .offset_y = sc->p2_off_y,
                .flags = ARC_SCENE_LIGHT_FLAG_NO_HALO,
                .r = (uint8_t)((pr * 9u) / 10u),
                .g = (uint8_t)((pg * 9u) / 10u),
                .b = (uint8_t)((pb * 9u) / 10u)
            };
        }
    }

    static const uint8_t proj_rgb[][3] = {
        [GAME_PROJ_BULLET] = {255, 220, 120},
        [GAME_PROJ_SPELL_FIRE] = {255, 150, 50},
        [GAME_PROJ_SPELL_ARCANE] = {110, 210, 255},
        [GAME_PROJ_SPELL_LIGHTNING] = {180, 235, 255}
    };
    for (size_t i = 0; i < ARC_GAME_MAX_PROJS && n < ARC_GPU_MAX_DYN_LIGHTS; i++) {
        const game_proj_entry *p = &st->game.projs[i];
        if (!p->active || !p->dur_ms || p->kind >= sizeof proj_rgb / sizeof proj_rgb[0]) continue;
        const uint8_t *rgb = proj_rgb[p->kind];
        if (!rgb[0]) continue;
        uint32_t t = p->elapsed_ms < p->dur_ms ? p->elapsed_ms : p->dur_ms;
        out[n++] = (arc_scene_light){
            .tx = p->from_tx + ((int64_t)p->to_tx - p->from_tx) * t / p->dur_ms,
            .ty = p->from_ty + ((int64_t)p->to_ty - p->from_ty) * t / p->dur_ms,
            .r = rgb[0], .g = rgb[1], .b = rgb[2]
        };
    }

    static const uint8_t vfx_rgb[][3] = {
        [1] = {255, 175, 80}, [9] = {120, 255, 155}, [10] = {140, 200, 255}
    };
    for (size_t i = 0; i < ARC_GAME_MAX_VFX && n < ARC_GPU_MAX_DYN_LIGHTS; i++) {
        const game_vfx_entry *v = &st->game.vfx[i];
        uint32_t msg_idx = (v->aid >> 19) & 0x1FFu;
        if (!v->active || msg_idx >= sizeof vfx_rgb / sizeof vfx_rgb[0]) continue;
        const uint8_t *rgb = vfx_rgb[msg_idx];
        if (!rgb[0]) continue;
        out[n++] = (arc_scene_light){
            .tx = v->tx, .ty = v->ty, .r = rgb[0], .g = rgb[1], .b = rgb[2]
        };
    }
    return n;
}

static int real_map_gpu_render(void *ctx, void *sdl_renderer, const arc_rect *dst_rect,
                               uint64_t frame)
{
    real_map_window_state *st = ctx;
    if (!st || !sdl_renderer || st->gpu_failed) return 1;

    real_map_frame_save sv;
    if (real_map_prepare_world_frame(st, frame, &sv) != 0) return 1;

    if (!st->gpu_inited) {
        if (arc_gpu_ctx_init(&st->gpu, (SDL_Renderer *)sdl_renderer,
                             st->render_w, st->render_h) != 0) {
            st->gpu_failed = 1;
            real_map_restore_world_frame(st, &sv);
            return 1;
        }
        arc_gpu_ctx_set_quality(&st->gpu, (arc_gpu_quality)st->gfx_quality);
        arc_gpu_ctx_set_crt(&st->gpu, st->gfx_crt);
        arc_gpu_ctx_set_async_upscale(&st->gpu, st->live && st->clk.source == arc_time_monotonic_ms);
        st->hud_model.opt_gfx_quality = st->gfx_quality;
        st->hud_model.opt_crt = st->gfx_crt;
        st->gpu_inited = 1;
    }

    int live_idle_eligible = (st->live && st->clk.source == arc_time_monotonic_ms);
    arc_surface dummy = { .w = st->render_w, .h = st->render_h };
    arc_real_map_scene *rms = &st->rms_vfs.rms;
    if (st->game_mode && st->game.live_smooth_time) {
        const arc_coop_state *c = &rms->scene.coop;
        arc_main_fx_track_steps(&st->game.fx, c->p1x, c->p1y, c->p2x, c->p2y,
                                st->hud_model.coop_active, st->game.p1_indoor);
    }
    uint64_t gpu_sig = live_idle_eligible
        ? real_map_compose_sig(st, &dummy, arc_scene_camera(&rms->scene)) : 0u;
    if (live_idle_eligible && st->game_mode && st->gfx_quality > 0)
        gpu_sig = fnv64_bytes(gpu_sig, &st->game.fx, sizeof st->game.fx);
    if (live_idle_eligible && frame > 0u && st->last_gpu_valid &&
        gpu_sig == st->last_gpu_sig && st->gpu.scene_valid && !arc_gpu_needs_redraw(&st->gpu)) {
        if (arc_gpu_present_cached(&st->gpu, dst_rect) == 0) {
            real_map_restore_world_frame(st, &sv);
            return 0;
        }
        st->last_gpu_valid = 0;
    }

    size_t hud_bytes = (size_t)st->render_w * (size_t)st->render_h * sizeof(uint32_t);
    if (!st->hud_gpu_px) {
        st->hud_gpu_px = malloc(hud_bytes);
        if (!st->hud_gpu_px) {
            real_map_restore_world_frame(st, &sv);
            return 1;
        }
    }

    int use_bar_subrects = st->hud_enabled && !game_any_hud_modal_open(&st->hud_model) &&
        st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE && st->hud.story_mode == ARC_HUD_STORY_NONE &&
        !(st->hud_model.hp <= 0 && st->hud_model.max_hp > 0) && !st->hud_model.pc_unconscious;
    int bottom_h = st->render_h > 168 ? 168 : st->render_h;
    arc_rect bar_rects[3] = {
        { 0, 0, st->render_w, 44 },
        { 0, 44, 68, 68 },
        { 0, st->render_h - bottom_h, st->render_w, bottom_h }
    };
    uint64_t hsig = real_map_hud_overlay_sig(st, st->render_w, st->render_h);
    int hud_dirty = !st->last_hud_valid || hsig != st->last_hud_sig;
    if (hud_dirty) {
        if (use_bar_subrects && st->hud_gpu_was_bar_only) {
            for (size_t i = 0; i < 3u; i++) {
                int end_y = bar_rects[i].y + bar_rects[i].h;
                if (end_y > st->render_h) end_y = st->render_h;
                int width = bar_rects[i].w < st->render_w ? bar_rects[i].w : st->render_w;
                for (int y = bar_rects[i].y; y < end_y; y++)
                    memset(st->hud_gpu_px + (size_t)y * (size_t)st->render_w + bar_rects[i].x,
                           0, (size_t)width * sizeof(uint32_t));
            }
        } else memset(st->hud_gpu_px, 0, hud_bytes);
        arc_surface_init(&st->hud_gpu_surf, st->hud_gpu_px, st->render_w, st->render_h);
        if (st->hud_enabled) {
            st->hud.skip_p1_cursor_draw = 1;
            arc_ui_hud_render(&st->hud, &st->hud_gpu_surf, &st->hud_model);
            st->hud.skip_p1_cursor_draw = 0;
        }
        arc_surface_dirty_all(&st->hud_gpu_surf);
    }

    arc_gpu_overlay_rect stack_wr[256], *wr = stack_wr;
    size_t wr_need = 0u;
    size_t wr_n = real_map_build_gpu_world_rects(st, wr, 256u, &wr_need);
    if (wr_need > 256u) {
        if (wr_need > SIZE_MAX / sizeof *wr || !(wr = malloc(wr_need * sizeof *wr))) {
            real_map_restore_world_frame(st, &sv);
            return 1;
        }
        wr_n = real_map_build_gpu_world_rects(st, wr, wr_need, NULL);
    }
    arc_gpu_frame_overlays ov = { .time_of_day_min = 0xFFFFu };
    arc_scene_light lights[ARC_GPU_MAX_DYN_LIGHTS];
    arc_gpu_hit_flash flashes[ARC_GPU_MAX_HIT_FLASHES];
    arc_gpu_burst bursts[ARC_GPU_MAX_BURSTS];
    arc_gpu_decal decals[ARC_GPU_MAX_DECALS];
    arc_gpu_beam_arc beams[ARC_GPU_MAX_BEAMS];
    size_t beam_n = 0u;
    arc_gpu_float_label float_labels[ARC_GAME_MAX_FLOATS];
    size_t fl_n = 0u;
    if (st->game_mode) {
        const arc_ui_hud_model *hm = &st->hud_model;
        ov.time_of_day_min = (uint16_t)(((hm->hour % 24 + 24) % 24) * 60 +
                                        (hm->minute % 60 + 60) % 60);
        ov.weather_kind = (uint8_t)st->game.weather.kind;
        ov.indoor = st->game.p1_indoor;
        ov.dyn_lights = lights;
        ov.dyn_light_count = game_gpu_lights(st, lights);
        ov.hit_flashes = flashes;
        ov.fx_bursts = bursts;
        arc_main_fx_gather_active(&st->game.fx, flashes, &ov.hit_flash_count,
            bursts, &ov.fx_burst_count, &ov.shake_x_fp, &ov.shake_y_fp);
        ov.decals = decals;
        ov.decal_count = arc_main_fx_gather_decals(&st->game.fx, decals);
        for (size_t i = 0; i < ARC_GAME_MAX_PROJS && beam_n < ARC_GPU_MAX_BEAMS; i++) {
            const game_proj_entry *p = &st->game.projs[i];
            if (!p->active || p->dur_ms == 0u || p->kind != GAME_PROJ_SPELL_LIGHTNING) continue;
            beams[beam_n++] = (arc_gpu_beam_arc){
                p->from_tx, p->from_ty, p->to_tx, p->to_ty,
                p->elapsed_ms > UINT16_MAX ? UINT16_MAX : (uint16_t)p->elapsed_ms,
                p->dur_ms > UINT16_MAX ? UINT16_MAX : (uint16_t)p->dur_ms, 0xFF8FD8FFu
            };
        }
        ov.beams = beam_n ? beams : NULL;
        ov.beam_count = beam_n;
        const arc_coop_cam cam = arc_scene_camera(&rms->scene);
        for (size_t i = 0u; i < ARC_GAME_MAX_FLOATS; i++) {
            const game_float_text *f = &st->game.floats[i];
            if (!f->active || f->dur_ms == 0u || !f->text[0]) continue;
            int sx = 0, sy = 0;
            arc_scene_tile_to_screen(&rms->scene.proj, cam, f->tx, f->ty, 0, 0, &sx, &sy);
            if (sx < -st->render_w || (int64_t)sx > (int64_t)st->render_w * 2 ||
                sx < -32767 || sx > 32767 || sy < -32000 || sy > 32000) continue;
            uint64_t dur_us = (uint64_t)f->dur_ms * 1000u;
            uint64_t sub_us = (st->clk.source == arc_time_monotonic_ms) ? st->live_sub_us : 0u;
            uint64_t el_us = (uint64_t)f->elapsed_ms * 1000u + sub_us;
            if (el_us > dur_us) el_us = dur_us;
            int ry_i = sy - 34 - (int)((el_us * 28u) / dur_us);
            if (ry_i < -st->render_h || ry_i > st->render_h * 2) continue;
            uint64_t rem_us = dur_us - el_us;
            uint32_t alpha = (rem_us < 300000u) ? (uint32_t)((rem_us * 255u) / 300000u) : 255u;
            alpha = alpha * ((f->argb >> 24) & 0xFFu) / 255u;
            if (alpha == 0u) continue;
            int64_t y_fp64 = (int64_t)(sy - 34) * INT64_C(65536) -
                             (int64_t)((el_us * 28u * UINT64_C(65536)) / dur_us);
            if (y_fp64 < (int64_t)INT32_MIN || y_fp64 > (int64_t)INT32_MAX) continue;
            arc_gpu_float_label *label = &float_labels[fl_n++];
            label->x_fp = (int32_t)((int64_t)sx * INT64_C(65536));
            label->y_fp = (int32_t)y_fp64;
            label->argb = f->argb | 0xFF000000u;
            label->alpha = (uint8_t)alpha;
            label->key_hash = game_hud_art_hash_word(game_hud_art_hash_name(UINT64_C(14695981039346656037), f->text), label->argb);
            label->text = f->text;
        }
    }
    ov.float_labels = fl_n ? float_labels : NULL;
    ov.float_label_count = fl_n;
    ov.raster_label = fl_n ? game_raster_gpu_float_label : NULL;
    ov.raster_label_ctx = fl_n ? st : NULL;
    ov.world_rects = wr_n ? wr : NULL;
    ov.world_rect_count = wr_n;
    ov.cam_sub_x_fp = st->live_cam_sub_x_fp;
    ov.cam_sub_y_fp = st->live_cam_sub_y_fp;
    ov.p1_sub_x_fp = st->live_p1_sub_x_fp;
    ov.p1_sub_y_fp = st->live_p1_sub_y_fp;
    ov.p2_sub_x_fp = st->live_p2_sub_x_fp;
    ov.p2_sub_y_fp = st->live_p2_sub_y_fp;
    ov.cursor_active = st->hud_enabled && st->hud_model.p1_cursor_active;
    ov.cursor_x = st->hud_model.p1_cursor_x;
    ov.cursor_y = st->hud_model.p1_cursor_y;
    if (st->hud.skin) {
        const arc_ui_art_slice *cursor = &st->hud.skin->cursor_art;
        if (cursor->px && cursor->w > 0 && cursor->h > 0) {
            ov.cursor_px = cursor->px;
            ov.cursor_w = cursor->w;
            ov.cursor_h = cursor->h;
        }
    }
    if (use_bar_subrects) {
        ov.hud_upload_rects = bar_rects;
        ov.hud_upload_rect_count = 3u;
    }

    /* Match the player palette setup in arc_real_map_scene_render. */
    if (rms->p1_base_aid) rms->scene.p1_pal = (int)((rms->p1_base_aid >> 4) & 3u);
    if (rms->p2_base_aid) rms->scene.p2_pal = (int)((rms->p2_base_aid >> 4) & 3u);
    uint64_t pin_ov0 = rms->scene.stats.pin_overflow;
    uint64_t fb0 = rms->scene.stats.fallback_draws;
    int grc = arc_gpu_render_scene_ex(&st->gpu, &rms->scene, dst_rect, &st->hud_gpu_surf, hud_dirty, &ov);
    if (wr != stack_wr) free(wr);
    real_map_restore_world_frame(st, &sv);

    if (grc == 0) {
        if (hud_dirty) {
            st->hud_gpu_was_bar_only = use_bar_subrects;
            st->last_hud_sig = hsig;
            st->last_hud_valid = 1;
        }
        if (live_idle_eligible && rms->scene.stats.pin_overflow == pin_ov0 &&
            rms->scene.stats.fallback_draws == fb0 && (!rms->scene.proj.iso_mode || st->gpu.ground_valid)) {
            st->last_gpu_sig = gpu_sig;
            st->last_gpu_valid = 1;
        } else {
            st->last_gpu_valid = 0;
        }
        return 0;
    }
    st->last_hud_valid = 0;
    st->hud_gpu_was_bar_only = 0;
    st->last_gpu_valid = 0;
    return 1;
}

static void game_cycle_gfx(real_map_window_state *st)
{
    int q = (st->gfx_quality + 1) % 3;
    st->gfx_quality = st->hud_model.opt_gfx_quality = q;
    if (st->gpu_inited) arc_gpu_ctx_set_quality(&st->gpu, (arc_gpu_quality)q);
    st->last_gpu_valid = 0;
    snprintf(st->game.status_buf, sizeof st->game.status_buf, "Graphics: %s", arc_main_gfx_quality_name(q));
    st->hud_model.status_line = st->game.status_buf;
}

static void game_handle_key_or_pad(real_map_window_state *st, uint16_t k, int is_pad_btn)
{
    if (!st || !st->game_mode) return;
    arc_game_session *gs = &st->game;

    if (gs->screen != ARC_GAME_INGAME) {
        if (is_pad_btn && k == ARC_PAD_A && st->p1_aim_seen) {
            game_handle_frontend_click(st, st->pad_p1.cx, st->pad_p1.cy);
            return;
        }
        if (gs->screen == ARC_GAME_SPLASH) {
            gs->screen = ARC_GAME_MAIN_MENU;
            return;
        }
        if (gs->screen == ARC_GAME_MAIN_MENU) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                gs->menu_cursor = (gs->menu_cursor + 3) % 4;
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                gs->menu_cursor = (gs->menu_cursor + 1) % 4;
            } else if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
                       (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            }
            return;
        }
        if (gs->screen == ARC_GAME_SINGLE_PLAYER) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                gs->sp_cursor = (gs->sp_cursor + 4) % 5;
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                gs->sp_cursor = (gs->sp_cursor + 1) % 5;
            } else if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
                       (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                gs->screen = ARC_GAME_MAIN_MENU;
            }
            return;
        }
        if (gs->screen == ARC_GAME_NEW_GAME_MENU) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                gs->new_game_cursor = (gs->new_game_cursor + 2) % 3;
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                gs->new_game_cursor = (gs->new_game_cursor + 1) % 3;
            } else if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
                       (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                gs->screen = ARC_GAME_SINGLE_PLAYER;
            }
            return;
        }
        if (gs->screen == ARC_GAME_CHAR_SELECT) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                gs->cc_row = (gs->cc_row + 3) % 4;
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                gs->cc_row = (gs->cc_row + 1) % 4;
            } else if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A)) ||
                       (is_pad_btn && (k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_LB))) {
                game_step_char_select_row(st, gs->cc_row, -1);
            } else if ((!is_pad_btn && (k == ARC_KEY_RIGHT || k == ARC_KEY_D)) ||
                       (is_pad_btn && (k == ARC_PAD_DPAD_RIGHT || k == ARC_PAD_RB))) {
                game_step_char_select_row(st, gs->cc_row, 1);
            } else if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
                       (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                gs->screen = ARC_GAME_NEW_GAME_MENU;
            }
            return;
        }
        if (gs->screen == ARC_GAME_CHAR_EDIT) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                st->hud_model.char_cursor = (st->hud_model.char_cursor + 13) % 14;
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                st->hud_model.char_cursor = (st->hud_model.char_cursor + 1) % 14;
            } else if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_LEFT)) {
                game_adjust_char_point(st, st->hud_model.char_cursor, -1);
            } else if ((!is_pad_btn && (k == ARC_KEY_RIGHT || k == ARC_KEY_D)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_RIGHT)) {
                game_adjust_char_point(st, st->hud_model.char_cursor, 1);
            } else if ((!is_pad_btn && k == ARC_KEY_TAB) ||
                       (is_pad_btn && (k == ARC_PAD_X || k == ARC_PAD_RB))) {
                st->hud_model.char_tab = (st->hud_model.char_tab + 1) % 3;
                st->hud_model.skill_subtab = 0;
                st->hud_model.char_cursor = 0;
            } else if (is_pad_btn && k == ARC_PAD_LB) {
                if (st->hud_model.char_tab == 0) {
                    st->hud_model.skill_subtab = (st->hud_model.skill_subtab + 1) % 4;
                } else {
                    st->hud_model.char_tab = (st->hud_model.char_tab + 2) % 3;
                    st->hud_model.skill_subtab = 0;
                }
            } else if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
                       (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                gs->screen = ARC_GAME_CHAR_SELECT;
            }
            return;
        }
        if (gs->screen == ARC_GAME_CHAR_SHOP) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                gs->shop_cursor = (gs->shop_cursor + 7) % 8;
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                gs->shop_cursor = (gs->shop_cursor + 1) % 8;
            } else if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_RIGHT || k == ARC_KEY_SPACE)) ||
                       (is_pad_btn && (k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_DPAD_RIGHT || k == ARC_PAD_X))) {
                game_toggle_shop_item(st, gs->shop_cursor);
            } else if ((!is_pad_btn && k == ARC_KEY_ENTER) ||
                       (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                gs->screen = ARC_GAME_CHAR_EDIT;
            }
            return;
        }
        if (gs->screen == ARC_GAME_LOAD_MENU) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                gs->load_cursor = (gs->load_cursor + 5) % 6;
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                gs->load_cursor = (gs->load_cursor + 1) % 6;
            } else if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
                (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            } else if (gs->load_from_ingame &&
                       ((!is_pad_btn && k == ARC_KEY_TAB) ||
                        (is_pad_btn && (k == ARC_PAD_X || k == ARC_PAD_RB || k == ARC_PAD_LB)))) {
                gs->save_menu_mode ^= 1;
            } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                gs->screen = gs->load_from_ingame ? ARC_GAME_INGAME : ARC_GAME_SINGLE_PLAYER;
                gs->load_from_ingame = 0;
                gs->save_menu_mode = 0;
            }
            return;
        }
        if (gs->screen == ARC_GAME_OPTIONS_MENU) {
            if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
                (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
                int c = gs->opt_cursor;
                if (c < 0 || c >= 6) c = 0;
                gs->opt_cursor = (c < 4) ? ((c + 3) % 4) : (c == 4 ? 5 : 4);
            } else if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
                       (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
                int c = gs->opt_cursor;
                if (c < 0 || c >= 6) c = 0;
                gs->opt_cursor = (c < 4) ? ((c + 1) % 4) : (c == 4 ? 5 : 4);
            } else if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A || k == ARC_KEY_RIGHT || k == ARC_KEY_D)) ||
                       (is_pad_btn && (k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_DPAD_RIGHT))) {
                int c = gs->opt_cursor;
                if (c < 0 || c >= 6) c = 0;
                gs->opt_cursor = (c < 4) ? (c < 2 ? c + 4 : 5) : (c - 4);
            } else if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
                       (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
                game_activate_menu_item(st);
            } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                gs->screen = ARC_GAME_MAIN_MENU;
            }
            return;
        }
        if (gs->screen == ARC_GAME_CREDITS) {
            gs->screen = ARC_GAME_MAIN_MENU;
            return;
        }
        return;
    }

    /* PC Death / Game Over input gate */
    if (st->hud_model.hp <= 0 && st->hud_model.max_hp > 0 && !st->hud_model.options_open) {
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_START))) {
            st->hud_model.options_open = 0;
            gs->load_from_ingame = 1;
            gs->save_menu_mode = 0;
            gs->load_cursor = 0;
            game_refresh_save_slots(gs);
            gs->screen = ARC_GAME_LOAD_MENU;
        } else if ((!is_pad_btn && k == ARC_KEY_ESC) ||
                   (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.options_open = 0;
            gs->screen = ARC_GAME_MAIN_MENU;
        }
        return;
    }

    if (gs->pc_unconscious && st->hud_model.hp > 0 &&
        !st->hud_model.options_open &&
        !((!is_pad_btn && k == ARC_KEY_ESC) ||
          (is_pad_btn && k == ARC_PAD_START))) {
        st->hud_model.status_line = "You are unconscious - wait to recover Fatigue.";
        return;
    }

    /* In-game Barter / Trading Window modal controls (checked before dialogue so
     * story barter opened from NPC dialogue handles buy/close keys first) */
    if (st->hud_model.barter_open) {
        int bcnt = (st->hud_model.barter_count > 0)
            ? (int)st->hud_model.barter_count : ARC_UI_BARTER_ITEMS;
        if (bcnt > ARC_UI_BARTER_ITEMS) bcnt = ARC_UI_BARTER_ITEMS;
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_6) {
            int b_idx = (int)(k - ARC_KEY_1);
            if (b_idx < bcnt) st->hud_model.barter_cursor = b_idx;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            st->hud_model.barter_cursor = (st->hud_model.barter_cursor + bcnt - 1) % bcnt;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            st->hud_model.barter_cursor = (st->hud_model.barter_cursor + 1) % bcnt;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            int cur = st->hud_model.barter_cursor;
            if (cur < 0 || cur >= bcnt) cur = 0;
            const char *bname = (st->hud_model.barter_count > 0 && st->hud_model.barter_items[cur])
                ? st->hud_model.barter_items[cur]
                : arc_ui_barter_catalog[cur].name;
            int bcost = (st->hud_model.barter_count > 0 && st->hud_model.barter_items[cur])
                ? st->hud_model.barter_costs[cur]
                : arc_ui_barter_catalog[cur].cost;
            const char *mname = st->hud_model.barter_merchant_name
                                    ? st->hud_model.barter_merchant_name : "Merchant";
            arc_game_session *bgs = &st->game;
            if (st->hud_model.inv_count >= GAME_INV_CAP) {
                snprintf(bgs->status_buf, sizeof bgs->status_buf,
                         "Your pack is full - cannot buy %s.", bname);
            } else if (st->hud_model.pc_gold < bcost) {
                snprintf(bgs->status_buf, sizeof bgs->status_buf,
                         "%s: 'You do not have enough coin for the %s!'", mname, bname);
            } else {
                /* ARC-01 (audit #7): the vendor's INSTANCE moves to the player
                 * atomically (uid identity preserved); gold settles only after
                 * the world-level transfer succeeded. */
                /* gate round-16: snapshot the name BEFORE anything below can
                 * shift the barter buffers (failed-restock retirement) — the
                 * view add and the Bought message must show the item that was
                 * actually bought, with the uid and price that belong to it. */
                char bought_name[64];
                snprintf(bought_name, sizeof bought_name, "%s", bname);
                uint32_t uid = bgs->bar_uids[cur];
                if (uid != 0) {
                    /* gate round-7: remember the prototype id, then move the
                     * vendor's instance to the player and RESTOCK the slot
                     * with a fresh vendor instance (v1.0.0 barter semantics:
                     * the merchant's listed wares do not deplete). */
                    int32_t pid = 0;
                    int32_t vh = arc_inv_find_uid(bgs->invw, uid);
                    if (vh) pid = arc_inv_pro_id(bgs->invw, vh);
                    int rc = game_item_to_pc(bgs, uid, bgs->inv_bar_h);
                    if (rc != ARC_INV_OK) {
                        snprintf(bgs->status_buf, sizeof bgs->status_buf,
                                 "Your pack is full - cannot buy %s.", bname);
                        st->hud_model.status_line = bgs->status_buf;
                        return;
                    }
                    uint32_t nuid = (pid != ARC_INV_PRO_NONE && pid != 0)
                        ? game_item_spawn(bgs, GAME_ITEMS_BAR, pid) : 0;
                    if (nuid != 0) {
                        bgs->bar_uids[cur] = nuid;
                    } else {
                        /* gate: a failed restock RETIRES the offering — never
                         * leave it listed with uid 0: the fallback would sell
                         * wrong-identity (synthetic catalog) items next time. */
                        for (int j = cur;
                             j + 1 < (int)st->hud_model.barter_count &&
                             j + 1 < ARC_UI_BARTER_ITEMS; j++) {
                            memcpy(bgs->barter_bufs[j], bgs->barter_bufs[j + 1],
                                   sizeof bgs->barter_bufs[j]);
                            st->hud_model.barter_items[j] = bgs->barter_bufs[j];
                            st->hud_model.barter_costs[j] =
                                st->hud_model.barter_costs[j + 1];
                            bgs->bar_uids[j] = bgs->bar_uids[j + 1];
                        }
                        st->hud_model.barter_count--;
                        if (st->hud_model.barter_cursor >=
                                (int)st->hud_model.barter_count &&
                            st->hud_model.barter_cursor > 0)
                            st->hud_model.barter_cursor--;
                    }
                } else {
                    /* gate (barter identity): listings are built from real
                     * vendor instances only (a failed spawn never gets
                     * listed), so a uid-0 entry here means a stale view.
                     * Fail closed — never fall back to spawning a synthetic
                     * catalog-id item and charging gold for a wrong-
                     * identity object no uid-based query can find. */
                    (void)uid;
                    snprintf(bgs->status_buf, sizeof bgs->status_buf,
                             "%s's stock has changed - cannot buy %s.",
                             mname, bname);
                    st->hud_model.status_line = bgs->status_buf;
                    return;
                }
                st->hud_model.pc_gold -= bcost;
                st->hud_model.barter_merchant_gold += bcost;
                game_inv_view_add(bgs, &st->hud_model, bought_name, uid);
                snprintf(bgs->status_buf, sizeof bgs->status_buf,
                         "Bought %s from %s for %d gp (%d gp left).",
                         bought_name, mname, bcost, st->hud_model.pc_gold);
            }
            st->hud_model.status_line = bgs->status_buf;
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_LEFT) || (is_pad_btn && k == ARC_PAD_DPAD_LEFT)) {
            if (st->hud_model.inv_count > 0) {
                int ic = (int)st->hud_model.inv_count;
                st->hud_model.inv_cursor = (st->hud_model.inv_cursor + ic - 1) % ic;
            }
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_RIGHT) || (is_pad_btn && k == ARC_PAD_DPAD_RIGHT)) {
            if (st->hud_model.inv_count > 0) {
                int ic = (int)st->hud_model.inv_count;
                st->hud_model.inv_cursor = (st->hud_model.inv_cursor + 1) % ic;
            }
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_R) || (is_pad_btn && k == ARC_PAD_X)) {
            (void)game_barter_sell_inv_slot(st, st->hud_model.inv_cursor);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_G) || (is_pad_btn && k == ARC_PAD_Y)) {
            arc_game_session *bgs = &st->game;
            const char *mname = st->hud_model.barter_merchant_name
                ? st->hud_model.barter_merchant_name : "Merchant";
            if (st->hud_model.pc_gold < 25) {
                snprintf(bgs->status_buf, sizeof bgs->status_buf,
                         "Gambling: need at least 25 gp to wager.");
            } else if (st->hud_model.barter_merchant_gold < 25) {
                snprintf(bgs->status_buf, sizeof bgs->status_buf,
                         "Gambling: %s does not have 25 gp to cover a bet.", mname);
            } else {
                int fate_bit = ((st->hud_model.fate_pending >> (uint32_t)ARC_MT_FATE_GAMBLING_CRIT) & 1u) != 0;
                int roll = arc_mt_skill_roll(&bgs->skill_prng, st->hud_model.pc_skill_ranks[8], fate_bit);
                if (roll == 0) {
                    st->hud_model.pc_gold -= 25;
                    st->hud_model.barter_merchant_gold += 25;
                    snprintf(bgs->status_buf, sizeof bgs->status_buf,
                             "Gambling: lost 25 gp wager to %s.", mname);
                } else if (roll == 1) {
                    st->hud_model.pc_gold += 25;
                    st->hud_model.barter_merchant_gold -= 25;
                    snprintf(bgs->status_buf, sizeof bgs->status_buf,
                             "Gambling: won 25 gp from %s!", mname);
                } else {
                    int win = (st->hud_model.barter_merchant_gold < 75)
                        ? st->hud_model.barter_merchant_gold : 75;
                    st->hud_model.pc_gold += win;
                    st->hud_model.barter_merchant_gold -= win;
                    if (fate_bit) {
                        (void)arc_mt_fate_take(&st->hud_model.fate_pending, ARC_MT_FATE_GAMBLING_CRIT);
                    }
                    snprintf(bgs->status_buf, sizeof bgs->status_buf,
                             "Gambling: critical win! +%d gp from %s [critical].", win, mname);
                }
            }
            st->hud_model.status_line = bgs->status_buf;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ESC || k == ARC_KEY_B || k == ARC_KEY_I)) ||
            (is_pad_btn && k == ARC_PAD_B)) {
            game_close_barter_modal(gs, &st->hud, &st->hud_model);
            return;
        }
        return;
    }

    /* In-game dialogue controls */
    if (st->hud.story_mode == ARC_HUD_STORY_DIALOGUE) {
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_6) {
            int idx = (int)(k - ARC_KEY_1);
            if ((size_t)idx < st->hud_model.reply_count) {
                game_npc_mark_met(gs, gs->active_dlg_script_id);
                (void)arc_campaign_dlg_choose(&gs->camp, ARC_DLGRUN_P1, idx);
                game_sync_dlg_to_hud(gs, &st->hud, &st->hud_model);
            }
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_B) || (is_pad_btn && k == ARC_PAD_X)) {
            if (!st->hud_model.dlg_can_barter) {
                st->hud_model.status_line = "This character does not wish to barter.";
                return;
            }
            (void)arc_campaign_dlg_open_barter(&gs->camp, ARC_DLGRUN_P1);
            game_sync_dlg_to_hud(gs, &st->hud, &st->hud_model);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            (void)arc_campaign_dlg_nav(&gs->camp, ARC_DLGRUN_P1, -1);
            game_sync_dlg_to_hud(gs, &st->hud, &st->hud_model);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            (void)arc_campaign_dlg_nav(&gs->camp, ARC_DLGRUN_P1, 1);
            game_sync_dlg_to_hud(gs, &st->hud, &st->hud_model);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_LEFT) ||
            (is_pad_btn && k == ARC_PAD_DPAD_LEFT)) {
            int max_sc = arc_ui_hud_dlg_npc_max_scroll(&st->hud, &st->hud_model,
                                                      st->render_w, st->render_h);
            if (st->hud_model.dlg_npc_scroll > max_sc)
                st->hud_model.dlg_npc_scroll = max_sc;
            if (st->hud_model.dlg_npc_scroll > 0)
                --st->hud_model.dlg_npc_scroll;
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_RIGHT) ||
            (is_pad_btn && k == ARC_PAD_DPAD_RIGHT)) {
            int max_sc = arc_ui_hud_dlg_npc_max_scroll(&st->hud, &st->hud_model,
                                                      st->render_w, st->render_h);
            if (st->hud_model.dlg_npc_scroll < max_sc)
                ++st->hud_model.dlg_npc_scroll;
            else
                st->hud_model.dlg_npc_scroll = max_sc;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            game_npc_mark_met(gs, gs->active_dlg_script_id);
            (void)arc_campaign_dlg_confirm(&gs->camp, ARC_DLGRUN_P1);
            game_sync_dlg_to_hud(gs, &st->hud, &st->hud_model);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_ESC) ||
            (is_pad_btn && k == ARC_PAD_B)) {
            game_npc_mark_met(gs, gs->active_dlg_script_id);
            (void)arc_campaign_dlg_cancel(&gs->camp, ARC_DLGRUN_P1);
            game_sync_dlg_to_hud(gs, &st->hud, &st->hud_model);
            return;
        }
        return;
    }

    /* In-game Logbook tab cycling (Quests / Journal / Kills & Karma) */
    if (st->hud.story_mode == ARC_HUD_STORY_LOGBOOK) {
        if ((!is_pad_btn && (k == ARC_KEY_TAB || k == ARC_KEY_RIGHT || k == ARC_KEY_D)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_RIGHT || k == ARC_PAD_RB))) {
            st->hud_model.logbook_tab = (st->hud_model.logbook_tab + 1) % 3;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_LB))) {
            st->hud_model.logbook_tab = (st->hud_model.logbook_tab + 2) % 3;
            return;
        }
    }

    /* In-game Town Map / Local Area Map modal controls */
    if (st->hud_model.town_map_open) {
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_4) {
            st->hud_model.town_map_filter = (int)(k - ARC_KEY_1) + 1;
            return;
        }
        if (!is_pad_btn && k == ARC_KEY_SPACE) {
            gs->townmap_zoom_out = !gs->townmap_zoom_out;
            gs->townmap_pan_u = 0;
            gs->townmap_pan_v = 0;
            gs->townmap_dirty = 1;
            return;
        }
        if (!is_pad_btn && k == ARC_KEY_R) {
            gs->townmap_zoom_out = 1;
            gs->townmap_pan_u = 0;
            gs->townmap_pan_v = 0;
            gs->townmap_dirty = 1;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_TAB || k == ARC_KEY_RIGHT || k == ARC_KEY_D)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_RIGHT || k == ARC_PAD_RB))) {
            st->hud_model.town_map_filter = (st->hud_model.town_map_filter + 1) % 5;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_LB))) {
            st->hud_model.town_map_filter = (st->hud_model.town_map_filter + 4) % 5;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_M || k == ARC_KEY_ENTER)) ||
            (is_pad_btn && (k == ARC_PAD_A || k == ARC_PAD_Y))) {
            st->hud_model.town_map_open = 0;
            game_world_map_open(st);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ESC || k == ARC_KEY_M)) ||
            (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.town_map_open = 0;
            return;
        }
        return;
    }

    /* In-game Written Media Reader modal controls */
    if (st->hud_model.written_open) {
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_4) {
            st->hud_model.written_page = (int)(k - ARC_KEY_1);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A || k == ARC_KEY_UP)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_LB))) {
            st->hud_model.written_page = (st->hud_model.written_page + 3) % 4;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_RIGHT || k == ARC_KEY_D || k == ARC_KEY_DOWN || k == ARC_KEY_TAB)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_RIGHT || k == ARC_PAD_RB || k == ARC_PAD_A))) {
            st->hud_model.written_page = (st->hud_model.written_page + 1) % 4;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ESC || k == ARC_KEY_J || k == ARC_KEY_ENTER)) ||
            (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.written_open = 0;
            return;
        }
        return;
    }

    /* In-game Fate Point Popup controls */
    if (st->hud_model.fate_open) {
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            st->hud_model.fate_cursor = (st->hud_model.fate_cursor + 11) % 12;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            st->hud_model.fate_cursor = (st->hud_model.fate_cursor + 1) % 12;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            if (st->hud_model.fate_points > 0) {
                /* Same order as the rendered fate_ui list (0 = "Full heal now") */
                static const char * const k_fate_msg[12] = {
                    "Fate Point Spent: Miraculous Full Heal!",
                    "Fate Point Spent: The next NPC you meet will react favourably.",
                    "Fate Point Spent: Your next attack will be a critical hit.",
                    "Fate Point Spent: The next enemy hit on you will critically fail.",
                    "Fate Point Spent: You will resist the next magickal effect.",
                    "Fate Point Spent: Your next spell is cast at maximum power.",
                    "Fate Point Spent: Next Gambling roll is a critical success.",
                    "Fate Point Spent: Next Heal roll is a critical success.",
                    "Fate Point Spent: Next Pick Pocket roll is a critical success.",
                    "Fate Point Spent: Next Repair roll is a critical success.",
                    "Fate Point Spent: Next Pick Locks roll is a critical success.",
                    "Fate Point Spent: Next Disarm Traps roll is a critical success."
                };
                int fc = st->hud_model.fate_cursor;
                if (fc < 0 || fc >= 12) fc = 0;
                if (fc == ARC_MT_FATE_GOOD_REACTION) {
                    /* ARC-21 (hook r7/r8): no consumer subsystem exists
                     * for Good Reaction bonus yet. Refuse the purchase
                     * (NO point spent) instead of storing a bit that can
                     * never fire; revisit when the subsystem lands. */
                    st->hud_model.status_line =
                        "That fate effect is not modelled yet.";
                } else if (fc != 0 &&
                    ((st->hud_model.fate_pending >> (uint32_t)fc) & 1u)) {
                    /* ARC-21 (hook r5): the same effect is still pending —
                     * refuse the purchase (NO point spent) instead of
                     * burning fate points on an already-set bit. */
                    st->hud_model.status_line =
                        "That fate effect is already stored.";
                } else {
                    st->hud_model.fate_points--;
                    /* ARC-21 (audit #4): a spent point now STORES its
                     * effect — the pending bit is consumed by the matching
                     * action (next landed PC hit, next enemy swing at the
                     * PC, next spell cast, skill rolls) instead of
                     * evaporating after the message. Only the full heal
                     * resolves immediately; bits whose consumer subsystem
                     * is not modelled yet (reaction / gambling / magick
                     * save) stay stored. */
                    if (fc == 0) {
                        st->hud_model.hp = st->hud_model.max_hp;
                        st->hud_model.fatigue = st->hud_model.max_fatigue;
                        game_pc_cure_poison(gs, &st->hud_model);
                        gs->pc_unconscious = 0u;
                        st->hud_model.pc_unconscious = 0;
                        arc_combat *fcb = game_cb(gs);
                        arc_combat_actor *fpc = fcb ? arc_combat_get_actor(fcb, GAME_CB_PC_ID) : NULL;
                        if (fpc && !fpc->dead) {
                            fpc->hp = st->hud_model.hp;
                            fpc->fatigue = st->hud_model.fatigue;
                            fpc->unconscious = 0;
                        }
                        game_spawn_vfx(st, game_p1x(st), game_p1y(st), 9u, 1u);
                        game_spawn_float_text(st, game_p1x(st), game_p1y(st),
                                              "FULL HEAL!", 0xFF70FF88u);
                    } else {
                        arc_mt_fate_set(&st->hud_model.fate_pending, fc);
                    }
                    st->hud_model.status_line = k_fate_msg[fc];
                }
            } else {
                st->hud_model.status_line = "No Fate Points remaining.";
            }
            st->hud_model.fate_open = 0;
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_ESC) ||
            (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.fate_open = 0;
            return;
        }
        return;
    }

    /* In-game Follower Command Context Menu controls */
    if (st->hud_model.follower_menu_open) {
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            st->hud_model.follower_menu_cursor = (st->hud_model.follower_menu_cursor + 7) % 8;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            st->hud_model.follower_menu_cursor = (st->hud_model.follower_menu_cursor + 1) % 8;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            /* Same order as the rendered follower_ui list:
             * Walk, Attack, Stay Close, Spread Out, Back Off, Wait, Inventory, Character Sheet */
            static const char *f_cmd_msg[8] = {
                "Virgil: 'Lead on, I'm right behind you.'",
                "Virgil: 'Right, I'll attack your target!'",
                "Virgil: 'I'll stay right on your heels.'",
                "Virgil: 'I'll give you some breathing room.'",
                "Virgil: 'Backing off! Hold your fire!'",
                "Virgil: 'I'll wait right here until you return.'",
                "Virgil: 'Here's what I'm carrying.'",
                "Virgil: 'You want to know more about me?'"
            };
            int c = st->hud_model.follower_menu_cursor;
            if (c < 0 || c >= 8) c = 0;
            st->hud_model.status_line = f_cmd_msg[c];
            st->hud_model.follower_menu_open = 0;
            if (c <= 5) {
                st->hud_model.follower_cmd_state = c;
                /* ARC-24 (audit #8 pt.1): the command reaches the SA-16 AI,
                 * not just the HUD view. Clean-room mapping onto the cmd set
                 * of docs/spec/ai.md §3.3: Walk/Stay Close/Spread Out are
                 * FOLLOW (one follow-distance), Attack is ATTACK, Back Off is
                 * STAND_ATTACK (hold tile, still auto-attacks), Wait is
                 * WAIT_HERE. An unregistered follower (no co-op session yet)
                 * fails closed — the HUD view alone cannot lie about AI
                 * state that was never set. */
                static const arc_ai_cmd f_cmd_ai[6] = {
                    ARC_AI_CMD_FOLLOW,        /* Walk                     */
                    ARC_AI_CMD_ATTACK,        /* Attack my target         */
                    ARC_AI_CMD_FOLLOW,        /* Stay Close               */
                    ARC_AI_CMD_FOLLOW,        /* Spread Out               */
                    ARC_AI_CMD_STAND_ATTACK,  /* Back Off                 */
                    ARC_AI_CMD_WAIT_HERE      /* Wait Here                */
                };
                (void)arc_campaign_ai_command(&st->game.camp,
                                              ARC_GAME_AI_ID_FOLLOWER,
                                              f_cmd_ai[c]);
            } else if (c == 6) {
                (void)arc_ui_open_personal_overlay(&st->hud.layout, ARC_COOP_OWNER_P2,
                                                   ARC_UI_OVERLAY_INVENTORY);
            } else {
                /* Follower stat block is not loaded from the NPC proto yet, so
                 * report what the port does track instead of showing PC stats. */
                static const char * const k_f_stance[6] = {
                    "Follow", "Attack", "Stay Close", "Spread Out", "Back Off", "Wait"
                };
                int fst = st->hud_model.follower_cmd_state;
                const char *st_lbl = (fst >= 0 && fst < 6) ? k_f_stance[fst] : "Follow";
                snprintf(st->game.status_buf, sizeof st->game.status_buf,
                         "Virgil (Lv %d Panarii Acolyte) | HP %d/%d | React %d | Stance: %s",
                         st->hud_model.pc_level > 0 ? st->hud_model.pc_level : 1,
                         st->hud_model.p2_hp, st->hud_model.p2_max_hp,
                         st->hud_model.virgil_reaction, st_lbl);
                st->hud_model.status_line = st->game.status_buf;
            }
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_ESC) ||
            (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.follower_menu_open = 0;
            return;
        }
        return;
    }

    /* In-game Quick-Cast Spell Rollout / Active Skill Rollout controls */
    if (st->hud_model.spell_rollout_open || st->hud_model.skill_rollout_open) {
        int spg = st->hud_model.spell_rollout_page & 3;
        int pcnt = (spg == 3) ? 1 : 5;
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_8) {
            int s_idx = (int)(k - ARC_KEY_1);
            if (st->hud_model.spell_rollout_open && k <= ARC_KEY_5) {
                if (s_idx < pcnt) {
                    st->hud_model.spell_rollout_cursor = s_idx;
                    k = ARC_KEY_ENTER;
                } else {
                    return;
                }
            } else if (st->hud_model.skill_rollout_open && s_idx < 8) {
                st->hud_model.skill_rollout_cursor = s_idx;
                k = ARC_KEY_ENTER;
            } else {
                return;
            }
        }
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_UP || k == ARC_PAD_LB))) {
            if (st->hud_model.spell_rollout_open) {
                st->hud_model.spell_rollout_page = (spg + 3) & 3;
                if (st->hud_model.spell_rollout_page == 3)
                    st->hud_model.spell_rollout_cursor = 0;
                return;
            }
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S || k == ARC_KEY_TAB)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_DOWN || k == ARC_PAD_RB))) {
            if (st->hud_model.spell_rollout_open) {
                st->hud_model.spell_rollout_page = (spg + 1) & 3;
                if (st->hud_model.spell_rollout_page == 3)
                    st->hud_model.spell_rollout_cursor = 0;
                return;
            }
        }
        if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_LEFT)) {
            if (st->hud_model.spell_rollout_open) {
                int cur = st->hud_model.spell_rollout_cursor;
                if (cur < 0 || cur >= pcnt) cur = 0;
                st->hud_model.spell_rollout_cursor = (cur + pcnt - 1) % pcnt;
            } else {
                st->hud_model.skill_rollout_cursor = (st->hud_model.skill_rollout_cursor + 7) % 8;
            }
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_RIGHT || k == ARC_KEY_D)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_RIGHT)) {
            if (st->hud_model.spell_rollout_open) {
                int cur = st->hud_model.spell_rollout_cursor;
                if (cur < 0 || cur >= pcnt) cur = 0;
                st->hud_model.spell_rollout_cursor = (cur + 1) % pcnt;
            } else {
                st->hud_model.skill_rollout_cursor = (st->hud_model.skill_rollout_cursor + 1) % 8;
            }
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            if (st->hud_model.spell_rollout_open) {
                /* Exact match with k_ro_spell_full[5] in hud.c:
                 * [1] Conveyance: Unlocking Cantrip
                 * [2] White Necromancy: Minor Healing
                 * [3] Fire: Agility of Fire
                 * [4] Force: Jolt
                 * [5] Summoning: Mystical Familiar */
                static const char * const sp_cast_msg[16] = {
                    "Cast Unlocking Cantrip (-5 FT)",
                    "Cast Minor Healing (+15 HP, -5 FT)",
                    "Cast Agility of Fire (+4 DX, -5 FT)",
                    "Cast Jolt (-18 HP shock, -8 FT)",
                    "Cast Mystical Familiar (-15 FT)",
                    "Cast Vitality of Air (+12 FT, -4 FT)",
                    "Cast Stone Throw (-16 HP, -6 FT)",
                    "Cast Charm Beast (-6 FT)",
                    "Cast Sense Alignment (-4 FT)",
                    "Cast Charm (+20 Reaction, -8 FT)",
                    "Cast Dispel Magick (-6 FT)",
                    "Cast Hardened Hands (+4 Dmg, -5 FT)",
                    "Cast Entangle (target bound, -6 FT)",
                    "Cast Harm (-20+ HP, -8 FT)",
                    "Cast Blur Sight (+4 To-Hit, -5 FT)",
                    "Cast Magickal Slow (-AP/-Spd, -7 FT)"
                };
                /* ARC-09 (audit #4 part 1): the rules rows + effect table the
                 * cast runs on. Synthetic clean-room values mirroring the
                 * rollout UI data — the ENGINE applies them to ARC-03 combat
                 * actors and debits the real fatigue pool; the message is a
                 * report, never the effect. */
                static const arc_mt_spell k_ro_spells[16] = {
                    { .spell_index = 1, .fatigue_cost = 5,  .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 10, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 101 },
                    { .spell_index = 2, .fatigue_cost = 5,  .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 102 },
                    { .spell_index = 3, .fatigue_cost = 5,  .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_MAINTAINED, .maintain_cost = 1,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 103 },
                    { .spell_index = 4, .fatigue_cost = 8,  .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 15, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_MAGIC,  .effect_id = 104 },
                    { .spell_index = 5, .fatigue_cost = 15, .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_MAINTAINED, .maintain_cost = 1,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 105 },
                    { .spell_index = 6, .fatigue_cost = 4,  .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 106 },
                    { .spell_index = 7, .fatigue_cost = 6,  .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 12, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 107 },
                    { .spell_index = 8, .fatigue_cost = 6,  .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 10, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_MAGIC,  .effect_id = 108 },
                    { .spell_index = 9, .fatigue_cost = 4,  .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 109 },
                    { .spell_index = 10, .fatigue_cost = 8, .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 10, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_MAGIC,  .effect_id = 110 },
                    { .spell_index = 11, .fatigue_cost = 6, .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 111 },
                    { .spell_index = 12, .fatigue_cost = 5, .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_MAINTAINED, .maintain_cost = 1,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 112 },
                    { .spell_index = 13, .fatigue_cost = 6, .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 12, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_MAGIC,  .effect_id = 113 },
                    { .spell_index = 14, .fatigue_cost = 8, .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 15, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_MAGIC,  .effect_id = 114 },
                    { .spell_index = 15, .fatigue_cost = 5, .target_kind = ARC_MT_TARGET_SELF,
                      .range = 10, .duration_kind = ARC_MT_DUR_MAINTAINED, .maintain_cost = 1,
                      .resist_kind = ARC_MT_RESIST_NONE,   .effect_id = 115 },
                    { .spell_index = 16, .fatigue_cost = 7, .target_kind = ARC_MT_TARGET_SINGLE,
                      .range = 12, .duration_kind = ARC_MT_DUR_INSTANTANEOUS,
                      .resist_kind = ARC_MT_RESIST_MAGIC,  .effect_id = 116 },
                };
                static const arc_mt_spell_fx k_ro_fx[16] = {
                    { 101, ARC_MT_FX_UNLOCK,     0, 0, 0,                   0, 0,      0, 0 },
                    { 102, ARC_MT_FX_HEAL_HP, 15, 3, 0,                   0, 0,      0, 0 },
                    { 103, ARC_MT_FX_BUFF,     4, 1, 0,                   1, 60000u, 0, 0 },
                    { 104, ARC_MT_FX_DAMAGE,  18, 4, ARC_DMG_ELECTRICAL, 0, 0,      0, 0 },
                    { 105, ARC_MT_FX_SUMMON,  20, 4, 0,                   0, 0,     24, 4 },
                    { 106, ARC_MT_FX_HEAL_FT, 12, 3, 0,                   0, 0,      0, 0 },
                    { 107, ARC_MT_FX_DAMAGE,  16, 3, ARC_DMG_NORMAL,     0, 0,      0, 0 },
                    { 108, ARC_MT_FX_CHARM,     0, 0, 0,                   0, 0,      0, 0 },
                    { 109, ARC_MT_FX_NONE,     0, 0, 0,                   0, 0,      0, 0 },
                    { 110, ARC_MT_FX_CHARM,     0, 0, 0,                   0, 0,      0, 0 },
                    { 111, ARC_MT_FX_DISPEL,     0, 0, 0,                   0, 0,      0, 0 },
                    { 112, ARC_MT_FX_BUFF,     4, 1, 0,                   0, 60000u, 0, 0 },
                    { 113, ARC_MT_FX_DAMAGE,   6, 2, ARC_DMG_NORMAL,     0, 0,      0, 0 },
                    { 114, ARC_MT_FX_DAMAGE,  20, 4, ARC_DMG_NORMAL,     0, 0,      0, 0 },
                    { 115, ARC_MT_FX_BUFF,     4, 1, 0,                   1, 60000u, 0, 0 },
                    { 116, ARC_MT_FX_DAMAGE,   4, 1, ARC_DMG_FATIGUE,    0, 0,      0, 0 },
                };
                int sc_slot = st->hud_model.spell_rollout_cursor;
                int spg_cur = st->hud_model.spell_rollout_page & 3;
                int pcnt_cur = (spg_cur == 3) ? 1 : 5;
                if (sc_slot < 0 || sc_slot >= pcnt_cur) sc_slot = 0;
                int sc = spg_cur * 5 + sc_slot;
                if (sc < 0 || sc >= 16) sc = 0;
                arc_game_session *gs = &st->game;
                arc_combat *cb = game_cb(gs);
                arc_ui_hud_model *hm = &st->hud_model;

                /* ARC-21/ARC-30: census §10.1 shows rules\magictech.mes
                 * holds the 25 scale thresholds (keys 10..34), NOT
                 * per-spell cast rows — a real cast row needs the
                 * spelllist.mes grammar (MT-SPELLTBL, unverified), so
                 * every slot keeps its documented synthetic clean-room
                 * row (fail-closed, magick-tech.md §2 — never a guessed
                 * column); the adoption hook stays for MT-SPELLTBL. The
                 * fx magnitudes stay port-side, re-keyed to the row's
                 * real effect id. */
                arc_mt_spell cast_row = k_ro_spells[sc];
                arc_mt_spell_fx cast_fx[16];
                memcpy(cast_fx, k_ro_fx, sizeof cast_fx);
                if (sc < 5 && gs->rules_spell_ok[sc]) {
                    cast_row = gs->rules_spells[sc];
                    cast_fx[sc].effect_id = cast_row.effect_id;
                }
                if (sc == 13) {
                    int32_t apt = (hm->pc_aptitude != 0) ? hm->pc_aptitude : hm->aptitude;
                    if (apt < 0) {
                        cast_fx[13].magnitude += (-apt) / 10;
                    }
                }

                /* Target selection per rules row (Self/Friendly/Hostile/
                 * Area): self-buffs & heals target the caster; hostile
                 * spells anchor on the nearest ENGAGED mob actor by tile
                 * distance — ARC-03 actors only, never a phantom target. */
                int p1x = game_p1x(st);
                int p1y = game_p1y(st);
                uint32_t target = GAME_CB_PC_ID;
                if (cast_row.target_kind != ARC_MT_TARGET_SELF) {
                    target = 0;
                    int32_t best_d = 0x7FFFFFFF;
                    size_t mn = gs->rms_ref ? gs->rms_ref->mob_count : 0;
                    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
                    int32_t rng = cast_row.range;
                    const arc_walk_win *sp_ww = game_los_walk_win(st);
                    for (size_t mi = 0; mi < mn; mi++) {
                        uint32_t id = gs->cb_mob_actor[mi];
                        if (!id || gs->mob_hp[mi] <= 0) continue;
                        const arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[mi];
                        int32_t d = game_tile_chebyshev(p1x, p1y, mm->tx, mm->ty);
                        if (rng > 0 && d > rng) continue;
                        if (cast_row.target_kind != ARC_MT_TARGET_AREA &&
                            game_tile_line_blocked(sp_ww, p1x, p1y, mm->tx, mm->ty)) {
                            continue;
                        }
                        if (d < best_d) { best_d = d; target = id; }
                    }
                }
                uint32_t area_t[ARC_COMBAT_MAX_ACTORS];
                size_t area_n = 0;
                if (cast_row.target_kind == ARC_MT_TARGET_AREA && target) {
                    int32_t range = cast_row.range;
                    size_t mn = gs->rms_ref ? gs->rms_ref->mob_count : 0;
                    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
                    for (size_t mi = 0; mi < mn && area_n < ARC_COMBAT_MAX_ACTORS; mi++) {
                        uint32_t id = gs->cb_mob_actor[mi];
                        if (!id || gs->mob_hp[mi] <= 0) continue;
                        const arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[mi];
                        if (game_tile_chebyshev(p1x, p1y, mm->tx, mm->ty) <= range) {
                            area_t[area_n++] = id;
                        }
                    }
                }

                /* The PC must be a registered ARC-03 actor: the engine owns
                 * the fatigue pool the cost is debited from. */
                game_combat_sync_pc(gs, hm);
                arc_combat_actor *pcx = arc_combat_get_actor(cb, GAME_CB_PC_ID);
                if (pcx) { pcx->x = p1x; pcx->y = p1y; }
                /* ARC-21 (audit #4): an unlearned spell (rank 0) fails
                 * closed — it is NOT promoted to rank 1 anymore. A stored
                 * fate point casts the next spell at maximum power. */
                int rank = hm->pc_spell_ranks[sc];
                if (rank < 1) {
                    hm->status_line = "You have not learned that spell yet.";
                    st->hud_model.spell_rollout_open = 0;
                    return;
                }
                {
                    int32_t mt_apt = -(int32_t)(hm->pc_aptitude != 0 ? hm->pc_aptitude : hm->aptitude);
                    if (arc_mt_check_cross_penalty(mt_apt, 0, game_mt_threshold_curve, gs,
                                                   &gs->skill_prng)) {
                        hm->status_line = "The spell fizzles against your technological aptitude.";
                        st->hud_model.spell_rollout_open = 0;
                        return;
                    }
                }
                /* ARC-21 (hook r1): peek, don't take — the stored fate
                 * point is consumed ONLY by a cast that actually applied
                 * (or toggled) an effect below; a denied cast (no target,
                 * no fatigue, fizzle) keeps the bit stored. */
                int fate_max = ((hm->fate_pending >>
                                 (uint32_t)ARC_MT_FATE_MAX_SPELL) & 1u) != 0;
                if (fate_max) rank = 5;

                uint32_t flags = 0;
                game_combat_sync_positions(st);
                if (cast_row.duration_kind == ARC_MT_DUR_MAINTAINED) {
                    const arc_mt_critter *mc = arc_mt_critter_get_const(&gs->camp.mt_state, GAME_CB_PC_ID);
                    int active_maint = 0;
                    int already_active = 0;
                    if (mc) {
                        for (int i = 0; i < ARC_MT_MAX_MAINTAINED; i++) {
                            if (!mc->maintained[i].active) continue;
                            active_maint++;
                            if (mc->maintained[i].spell_index == cast_row.spell_index) {
                                already_active = 1;
                            }
                        }
                    }
                    if (!already_active) {
                        int max_maint = hm->pc_stats[4] / 4;
                        if (max_maint < 1) max_maint = 1;
                        if (max_maint > ARC_MT_MAX_MAINTAINED) max_maint = ARC_MT_MAX_MAINTAINED;
                        if (active_maint >= max_maint) {
                            hm->status_line = "Your Intelligence limits how many spells you can maintain.";
                            st->hud_model.spell_rollout_open = 0;
                            return;
                        }
                    }
                }
                int rc = arc_mt_cast_spell_on_combat(
                    cb, &gs->camp.mt_state, GAME_CB_PC_ID, target, rank,
                    &cast_row, cast_fx, 16, area_t, area_n, 0, &flags);

                /* ARC-21 (hook r2/r3): a real-table row anchored on the
                 * nearest engaged HOSTILE mob can be a friendly-effect
                 * spell (the rules table, not the rollout art, decides) —
                 * the engine's polarity gate denies that anchor, and a
                 * friendly row with NO engaged mob never found a target
                 * at all. Retry exactly once with the caster itself (a
                 * valid friendly anchor, so friendly spells work outside
                 * combat too); hostile spells keep their denial, and a
                 * hostile spell with no target keeps its own message via
                 * no_hostile below. The retry runs BEFORE the pools flow
                 * back so its fatigue debit / heal reaches the HUD and
                 * the persistent state (hook r3). */
                int no_hostile = (target == 0);
                if ((rc == ARC_MT_EDENIED || target == 0) &&
                    target != GAME_CB_PC_ID) {
                    target = GAME_CB_PC_ID;
                    rc = arc_mt_cast_spell_on_combat(
                        cb, &gs->camp.mt_state, GAME_CB_PC_ID, target, rank,
                        &cast_row, cast_fx, 16, NULL, 0, 0, &flags);
                }

                /* Engine-owned pools flow back into the HUD and the
                 * persistent mob_hp store (ARC-03 invariant: the displayed
                 * subtraction IS the real one). */
                arc_combat_actor *pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
                if (pc && !pc->dead) {
                    hm->fatigue = pc->fatigue > 0 ? pc->fatigue : 0;
                    if (pc->hp > 0) hm->hp = pc->hp;
                }
                size_t mn2 = gs->rms_ref ? gs->rms_ref->mob_count : 0;
                if (mn2 > ARC_GAME_MAX_MOBS) mn2 = ARC_GAME_MAX_MOBS;
                for (size_t mi = 0; mi < mn2; mi++) {
                    uint32_t id = gs->cb_mob_actor[mi];
                    if (!id) continue;
                    const arc_combat_actor *ma = arc_combat_get_actor_const(cb, id);
                    if (ma) {
                        int8_t prev_hp = gs->mob_hp[mi];
                        gs->mob_hp[mi] = (int8_t)(ma->hp > 0 ? ma->hp : 0);
                        if (prev_hp > 0 && ma->hp <= 0) {
                            game_start_mob_death(st, mi, 0);
                        }
                    }
                }

                /* ARC-21 (hook r1/r4): the max-power fate point is spent
                 * only now — and only when the cast APPLIED an effect; a
                 * pure concentration toggle-off (STOPPED without APPLIED)
                 * is a free release, not a max-power cast, and keeps the
                 * bit stored. */
                if (fate_max && rc == ARC_MT_OK &&
                    (flags & ARC_MT_CAST_APPLIED)) {
                    (void)arc_mt_fate_take(&hm->fate_pending,
                                           ARC_MT_FATE_MAX_SPELL);
                }
                if (rc == ARC_MT_OK && (flags & ARC_MT_CAST_STOPPED)) {
                    hm->status_line = "Concentration released.";
                } else if (rc == ARC_MT_OK && (flags & ARC_MT_CAST_APPLIED)) {
                    gs->p1_prowling = 0u;
                    int32_t vtx = game_p1x(st);
                    int32_t vty = game_p1y(st);
                    if (target != GAME_CB_PC_ID && gs->rms_ref) {
                        for (size_t mi = 0; mi < mn2; mi++) {
                            if (gs->cb_mob_actor[mi] == target) {
                                vtx = gs->rms_ref->mob_meta[mi].tx;
                                vty = gs->rms_ref->mob_meta[mi].ty;
                                st->rms_vfs.rms.p1_rot = (uint8_t)dir_from_step(
                                    vtx - game_p1x(st), vty - game_p1y(st),
                                    st->rms_vfs.rms.p1_rot);
                                break;
                            }
                        }
                    }
                    uint16_t vfx_id = (sc == 3) ? 15u : ((sc == 0) ? 10u : 9u);
                    game_trigger_player_oneshot(st, 1u, ARC_ANIM_CAST, 0u);
                    game_spawn_vfx(st, vtx, vty, vfx_id, 1u);
                    if (target != GAME_CB_PC_ID) {
                        uint8_t sp_pk = (sc == 6) ? GAME_PROJ_THROWN :
                                        (sc == 3) ? GAME_PROJ_SPELL_LIGHTNING :
                                        (cast_fx[sc].dmg_type == ARC_DMG_FIRE) ? GAME_PROJ_SPELL_FIRE :
                                        GAME_PROJ_SPELL_ARCANE;
                        game_spawn_projectile(st, game_p1x(st), game_p1y(st), vtx, vty, sp_pk);
                    }
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "%s (Fatigue: %d/%d)", sp_cast_msg[sc],
                             hm->fatigue, hm->max_fatigue);
                    if (sc == 0 && gs->rms_ref) {
                        size_t li_n = gs->rms_ref->mob_count < ARC_GAME_MAX_MOBS
                                          ? gs->rms_ref->mob_count : ARC_GAME_MAX_MOBS;
                        size_t best_li = ARC_GAME_MAX_MOBS;
                        int32_t best_ld = 11;
                        for (size_t li = 0; li < li_n; li++) {
                            const arc_map_mob_meta *lm = &gs->rms_ref->mob_meta[li];
                            if (!game_mob_is_locked(gs, li, lm)) continue;
                            int32_t d = game_tile_chebyshev(p1x, p1y, lm->tx, lm->ty);
                            if (d < best_ld) { best_ld = d; best_li = li; }
                        }
                        if (best_li < ARC_GAME_MAX_MOBS) {
                            gs->mob_unlocked[best_li] = 1u;
                            game_sfx_fire(gs, ARC_SFX_DOOR, 0);
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Unlocking Cantrip: unlocked nearby lock! (Fatigue: %d/%d)",
                                     hm->fatigue, hm->max_fatigue);
                        }
                    } else if (sc == 1) {
                        int cured = (gs->pc_poison_ticks > 0u);
                        int v_rev = 0;
                        if (cured) game_pc_cure_poison(gs, hm);
                        if ((st->coop || gs->virgil_joined) && hm->p2_hp <= 0) {
                            int p2x = st->rms_vfs.rms.scene.coop.p2x;
                            int p2y = st->rms_vfs.rms.scene.coop.p2y;
                            if (game_tile_chebyshev(p1x, p1y, p2x, p2y) <= 6 &&
                                game_revive_p2(st, 30)) {
                                v_rev = 1;
                            }
                        }
                        if (cured || v_rev) {
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Minor Healing:%s%s (Fatigue: %d/%d)",
                                     cured ? " cured poison" : " restored health",
                                     v_rev ? " [Virgil revived!]" : "",
                                     hm->fatigue, hm->max_fatigue);
                        }
                    } else if (sc == 7 || sc == 9) {
                        if (target != GAME_CB_PC_ID && gs->rms_ref &&
                            (flags & ARC_MT_CAST_CHARMED)) {
                            for (size_t mi = 0; mi < mn2; mi++) {
                                if (gs->cb_mob_actor[mi] == target) {
                                    arc_combat_remove_actor(cb, target);
                                    gs->cb_mob_actor[mi] = 0u;
                                    arc_campaign_ai_set_engaged(&gs->camp, gs->mob_ai_id[mi], 0u, 0);
                                    game_combat_maybe_end(gs);
                                    break;
                                }
                            }
                        }
                        if (sc == 9) {
                            gs->dlg_reaction += 20;
                            if (gs->dlg_reaction > 100) gs->dlg_reaction = 100;
                            hm->virgil_reaction = gs->dlg_reaction;
                        }
                    } else if (sc == 8 && gs->rms_ref) {
                        int sp_found = 0;
                        int32_t best_nd = 13;
                        for (size_t mi = 0; mi < mn2; mi++) {
                            const arc_map_mob_meta *mm = &gs->rms_ref->mob_meta[mi];
                            int32_t d = game_tile_chebyshev(p1x, p1y, mm->tx, mm->ty);
                            if (d <= 10 && game_mob_is_trapped(gs, mi, mm)) {
                                gs->mob_trap_spotted[mi] = 1u;
                                sp_found++;
                            }
                            if (d <= 12 && mm->object_type == ARC_OBJ_TYPE_NPC && gs->mob_hp[mi] > 0) {
                                if (d < best_nd) best_nd = d;
                            }
                        }
                        if (best_nd <= 12) {
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Sense Alignment: %d trap(s) revealed, nearest creature %d tiles (Fatigue: %d/%d)",
                                     sp_found, (int)best_nd, hm->fatigue, hm->max_fatigue);
                        } else if (sp_found > 0) {
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Sense Alignment: %d trap(s) revealed, no creatures nearby (Fatigue: %d/%d)",
                                     sp_found, hm->fatigue, hm->max_fatigue);
                        }
                    } else if (sc == 10) {
                        game_pc_cure_poison(gs, hm);
                        if (pc) {
                            for (int ei = 0; ei < ARC_COMBAT_MAX_EFFECTS_PER_ACTOR; ei++) {
                                if (pc->effects[ei].active) {
                                    (void)arc_combat_remove_effect(cb, pc->effects[ei].id);
                                }
                            }
                        }
                        for (size_t ai = 0; ai < ARC_COMBAT_MAX_ACTORS; ai++) {
                            if (cb->actors[ai].active &&
                                cb->actors[ai].controller == ARC_COMBAT_CTRL_AI) {
                                (void)arc_mt_break_concentration(cb, &gs->camp.mt_state,
                                                                 cb->actors[ai].id);
                            }
                        }
                    } else if (sc == 12 || sc == 15) {
                        arc_combat_actor *ta = (target != GAME_CB_PC_ID)
                                                   ? arc_combat_get_actor(cb, target)
                                                   : NULL;
                        if (ta && !ta->dead) {
                            if (sc == 12) {
                                ta->ap = 0;
                            } else {
                                ta->ap = (ta->ap > 4) ? (ta->ap - 4) : 0;
                                ta->speed = (ta->speed > 2) ? (ta->speed - 2) : 2;
                            }
                        }
                    }
                    {
                        const char *fx_msg = (flags & ARC_MT_CAST_UNLOCKED) ? "Unlock cast" :
                            (flags & ARC_MT_CAST_TELEPORTED) ? "Teleported" :
                            (flags & ARC_MT_CAST_CHARMED) ? "Charmed" :
                            (flags & ARC_MT_CAST_STUNNED) ? "Stunned" :
                            (flags & ARC_MT_CAST_INVIS) ? "Invisible" :
                            (flags & ARC_MT_CAST_DISINTEGRATED) ? "Disintegrated" :
                            (flags & ARC_MT_CAST_RESURRECTED) ? "Resurrected" :
                            (flags & ARC_MT_CAST_DISPELLED) ? "Dispelled" : NULL;
                        if (fx_msg) {
                            size_t n = strlen(gs->status_buf);
                            snprintf(gs->status_buf + n, sizeof gs->status_buf - n, " [%s]", fx_msg);
                        }
                    }
                    hm->status_line = gs->status_buf;
                } else if (rc == ARC_MT_ENOFATIGUE) {
                    hm->status_line = "Too fatigued to cast spell!";
                } else if (no_hostile && rc == ARC_MT_EDENIED) {
                    /* hostile spell whose target search came up empty (the
                     * self-retry above cannot rescue it) keeps its dedicated
                     * out-of-range message (hook r3) */
                    hm->status_line = "No hostile target in range.";
                } else if (rc == ARC_MT_EDENIED) {
                    hm->status_line = "Invalid target for that spell.";
                } else {
                    hm->status_line = "The spell fizzles.";
                }
                st->hud_model.spell_rollout_open = 0;
            } else {
                /* Exact match with k_skl_full[8] in hud.c:
                 * [1] Pick Pocket, [2] Pick Locks, [3] Disarm Traps, [4] Prowling,
                 * [5] Spot Trap, [6] Heal, [7] Repair, [8] Craft Schematic */
                static const char * const k_sk_name[8] = {
                    "Pick Pocket", "Pick Locks", "Disarm Traps", "Prowling",
                    "Spot Trap", "Heal", "Repair", "Craft Schematic"
                };
                /* rollout slot -> char-sheet pc_skill_ranks index
                 * (hud.c k_skill_names[16] order); -1: no skill rank. */
                static const int k_sk_rank_idx[8] = { 5, 14, 15, 6, 7, 10, 12, -1 };
                arc_game_session *gs = &st->game;
                arc_ui_hud_model *hm = &st->hud_model;
                int skc = st->hud_model.skill_rollout_cursor;
                if (skc < 0 || skc >= 8) skc = 0;
                if (skc == 7) {
                    game_open_schematics_modal(st);
                } else if (hm->pc_skill_ranks[k_sk_rank_idx[skc]] < 1) {
                    /* ARC-21 (audit #4): untrained skills fail closed — no
                     * pseudo effect (same doctrine as unlearned spells). */
                    snprintf(gs->status_buf, sizeof gs->status_buf,
                             "%s: no training — skill rank 0.",
                             k_sk_name[skc]);
                    hm->status_line = gs->status_buf;
                } else if (skc == 5) {
                    game_use_heal_skill(st);
                } else {
                    int rank = hm->pc_skill_ranks[k_sk_rank_idx[skc]];
                    int p1x = game_p1x(st);
                    int p1y = game_p1y(st);
                    size_t mn = gs->rms_ref ? gs->rms_ref->mob_count : 0;
                    if (mn > ARC_GAME_MAX_MOBS) mn = ARC_GAME_MAX_MOBS;
                    if (skc == 0) {
                        size_t best_mi = ARC_GAME_MAX_MOBS;
                        int32_t best_d = 3;
                        for (size_t mi = 0; mi < mn; mi++) {
                            const arc_map_mob_meta *m = &gs->rms_ref->mob_meta[mi];
                            if (m->object_type != ARC_OBJ_TYPE_NPC || gs->mob_hp[mi] <= 0) continue;
                            int32_t d = game_tile_chebyshev(p1x, p1y, m->tx, m->ty);
                            if (d < best_d) { best_d = d; best_mi = mi; }
                        }
                        if (best_mi >= ARC_GAME_MAX_MOBS) {
                            snprintf(gs->status_buf, sizeof gs->status_buf, "Pick Pocket: no target within reach.");
                        } else if (gs->mob_pickpocketed[best_mi]) {
                            snprintf(gs->status_buf, sizeof gs->status_buf, "Pick Pocket: target already picked.");
                        } else {
                            int eff_r = rank + (gs->p1_prowling ? 1 : 0);
                            if (eff_r > 5) eff_r = 5;
                            int fate_bit = ((hm->fate_pending >> (uint32_t)ARC_MT_FATE_PICKPOCKET_CRIT) & 1u) != 0;
                            int roll = arc_mt_skill_roll(&gs->skill_prng, eff_r, fate_bit);
                            if (roll == 0) {
                                gs->p1_prowling = 0u;
                                gs->dlg_reaction -= 20;
                                game_start_combat_with_mob(gs, (int)best_mi);
                                snprintf(gs->status_buf, sizeof gs->status_buf, "Pick Pocket failed - caught red-handed!");
                            } else {
                                int gold = (10 + rank * 8) * (roll == 2 ? 2 : 1);
                                hm->pc_gold += gold;
                                gs->mob_pickpocketed[best_mi] = 1u;
                                if (fate_bit) (void)arc_mt_fate_take(&hm->fate_pending, ARC_MT_FATE_PICKPOCKET_CRIT);
                                snprintf(gs->status_buf, sizeof gs->status_buf,
                                         "Skill Active: Pick Pocket (+%d Gold)%s", gold, roll == 2 ? " [critical]" : "");
                            }
                        }
                    } else if (skc == 1) {
                        size_t best_mi = ARC_GAME_MAX_MOBS;
                        int32_t best_d = 3;
                        for (size_t mi = 0; mi < mn; mi++) {
                            const arc_map_mob_meta *m = &gs->rms_ref->mob_meta[mi];
                            if (!game_mob_is_locked(gs, mi, m)) continue;
                            int32_t d = game_tile_chebyshev(p1x, p1y, m->tx, m->ty);
                            if (d < best_d) { best_d = d; best_mi = mi; }
                        }
                        if (best_mi >= ARC_GAME_MAX_MOBS) {
                            snprintf(gs->status_buf, sizeof gs->status_buf, "Pick Locks: no locked door or chest nearby.");
                        } else {
                            int eff_r = rank + (game_pc_has_key_or_lockpicks(gs, hm, 0, 1) ? 2 : 0);
                            if (eff_r > 5) eff_r = 5;
                            int fate_bit = ((hm->fate_pending >> (uint32_t)ARC_MT_FATE_PICKLOCKS_CRIT) & 1u) != 0;
                            int roll = arc_mt_skill_roll(&gs->skill_prng, eff_r, fate_bit);
                            int32_t ldiff = gs->rms_ref->mob_meta[best_mi].lock_difficulty;
                            if (roll == 0 || (roll == 1 && ldiff > eff_r * 20)) {
                                snprintf(gs->status_buf, sizeof gs->status_buf,
                                         "Pick Locks: lock resisted (difficulty %d).", (int)ldiff);
                            } else {
                                gs->mob_unlocked[best_mi] = 1u;
                                if (fate_bit) (void)arc_mt_fate_take(&hm->fate_pending, ARC_MT_FATE_PICKLOCKS_CRIT);
                                int32_t lxp = 25 + (ldiff > 0 ? ldiff : 0);
                                (void)arc_prog_gain_xp(game_prog_rules_for(gs), lxp,
                                                       &hm->pc_xp, &hm->pc_level, &hm->pc_char_points, 1);
                                game_sync_progression_hud(gs, hm);
                                game_sfx_fire(gs, ARC_SFX_DOOR, 0);
                                snprintf(gs->status_buf, sizeof gs->status_buf,
                                         "Skill Active: Pick Locks - unlocked! (+%d XP)%s",
                                         (int)lxp, roll == 2 ? " [critical]" : "");
                            }
                        }
                    } else if (skc == 2) {
                        size_t best_mi = ARC_GAME_MAX_MOBS;
                        int32_t best_d = 4;
                        for (size_t mi = 0; mi < mn; mi++) {
                            const arc_map_mob_meta *m = &gs->rms_ref->mob_meta[mi];
                            if (!game_mob_is_trapped(gs, mi, m)) continue;
                            int32_t d = game_tile_chebyshev(p1x, p1y, m->tx, m->ty);
                            if (d < best_d) { best_d = d; best_mi = mi; }
                        }
                        if (best_mi >= ARC_GAME_MAX_MOBS) {
                            snprintf(gs->status_buf, sizeof gs->status_buf, "Disarm Traps: no active trap within reach.");
                        } else {
                            int fate_bit = ((hm->fate_pending >> (uint32_t)ARC_MT_FATE_DISARM_CRIT) & 1u) != 0;
                            int roll = arc_mt_skill_roll(&gs->skill_prng, rank, fate_bit);
                            gs->mob_trap_disarmed[best_mi] = 1u;
                            if (roll == 0) {
                                hm->hp = (hm->hp > 10) ? (hm->hp - 10) : 0;
                                arc_combat *tcb = game_cb(gs);
                                arc_combat_actor *tpc = tcb ? arc_combat_get_actor(tcb, GAME_CB_PC_ID) : NULL;
                                if (tpc && !tpc->dead) {
                                    tpc->hp = hm->hp;
                                    if (tpc->hp <= 0) tpc->dead = 1;
                                }
                                game_trigger_player_oneshot(st, 1u, ARC_ANIM_RECOIL, 0u);
                                if (hm->hp > 0) game_pc_apply_poison(gs, hm, 3u);
                                game_spawn_vfx(st, p1x, p1y, 1u, 0u);
                                snprintf(gs->status_buf, sizeof gs->status_buf,
                                         "Disarm failed - trap sprung! (-10 HP%s, %d/%d)",
                                         hm->hp > 0 ? " [POISONED]" : "", hm->hp, hm->max_hp);
                            } else {
                                if (fate_bit) (void)arc_mt_fate_take(&hm->fate_pending, ARC_MT_FATE_DISARM_CRIT);
                                (void)arc_prog_gain_xp(game_prog_rules_for(gs), 40,
                                                       &hm->pc_xp, &hm->pc_level, &hm->pc_char_points, 1);
                                game_sync_progression_hud(gs, hm);
                                snprintf(gs->status_buf, sizeof gs->status_buf,
                                         "Skill Active: Disarm Traps (+40 XP)%s", roll == 2 ? " [critical]" : "");
                            }
                        }
                    } else if (skc == 3) {
                        gs->p1_prowling ^= 1u;
                        snprintf(gs->status_buf, sizeof gs->status_buf, "%s",
                                 gs->p1_prowling ? "Skill Active: Prowling ON (stealth & backstab ready)."
                                                 : "Skill Active: Prowling OFF.");
                    } else if (skc == 4) {
                        int rad = 4 + rank * 2;
                        int found = 0;
                        int32_t nearest = rad + 1;
                        for (size_t mi = 0; mi < mn; mi++) {
                            const arc_map_mob_meta *m = &gs->rms_ref->mob_meta[mi];
                            if (!game_mob_is_trapped(gs, mi, m)) continue;
                            int32_t d = game_tile_chebyshev(p1x, p1y, m->tx, m->ty);
                            if (d <= rad) {
                                gs->mob_trap_spotted[mi] = 1u;
                                found++;
                                if (d < nearest) nearest = d;
                            }
                        }
                        if (found > 0) {
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Skill Active: Spot Trap - %d trap(s) detected (nearest %d tiles).",
                                     found, (int)nearest);
                        } else {
                            snprintf(gs->status_buf, sizeof gs->status_buf, "Spot Trap: no traps detected nearby.");
                        }
                    } else {
                        if (gs->eq_weapon_uid == 0 || gs->eq_weapon_max_hp <= 0 ||
                            gs->eq_weapon_hp >= gs->eq_weapon_max_hp) {
                            snprintf(gs->status_buf, sizeof gs->status_buf,
                                     "Repair: equipped weapon needs no repair.");
                        } else {
                            int fate_bit = ((hm->fate_pending >> (uint32_t)ARC_MT_FATE_REPAIR_CRIT) & 1u) != 0;
                            int roll = arc_mt_skill_roll(&gs->skill_prng, rank, fate_bit);
                            if (roll == 0) {
                                snprintf(gs->status_buf, sizeof gs->status_buf, "Repair: attempt failed.");
                            } else {
                                int32_t missing = gs->eq_weapon_max_hp - gs->eq_weapon_hp;
                                int32_t gain = (roll == 2 || rank >= 5) ? missing : ((missing * (30 + rank * 14) + 99) / 100);
                                if (gain < 1) gain = 1;
                                if (roll != 2 && rank < 5 && gs->eq_weapon_max_hp > 1) gs->eq_weapon_max_hp--;
                                gs->eq_weapon_hp += gain;
                                if (gs->eq_weapon_hp > gs->eq_weapon_max_hp) gs->eq_weapon_hp = gs->eq_weapon_max_hp;
                                if (fate_bit) (void)arc_mt_fate_take(&hm->fate_pending, ARC_MT_FATE_REPAIR_CRIT);
                                arc_combat *cb = game_cb(gs);
                                arc_combat_actor *pc = cb ? arc_combat_get_actor(cb, GAME_CB_PC_ID) : NULL;
                                if (pc) {
                                    pc->weapon_max_hp = gs->eq_weapon_max_hp;
                                    pc->weapon_hp = gs->eq_weapon_hp;
                                }
                                snprintf(gs->status_buf, sizeof gs->status_buf,
                                         "Skill Active: Repair (+%d HP, Weapon: %d/%d)%s",
                                         (int)gain, (int)gs->eq_weapon_hp, (int)gs->eq_weapon_max_hp,
                                         roll == 2 ? " [critical]" : "");
                            }
                        }
                    }
                    hm->status_line = gs->status_buf;
                }
                st->hud_model.skill_rollout_open = 0;
            }
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_ESC) || (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.spell_rollout_open = 0;
            st->hud_model.skill_rollout_open = 0;
            return;
        }
        return;
    }

    /* In-game Sleep / Rest modal controls */
    if (st->hud_model.sleep_open) {
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_4) {
            int opt = (int)(k - ARC_KEY_1);
            st->hud_model.sleep_cursor = opt;
            game_execute_sleep(st, opt);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            st->hud_model.sleep_cursor = (st->hud_model.sleep_cursor + 3) % 4;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            st->hud_model.sleep_cursor = (st->hud_model.sleep_cursor + 1) % 4;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            game_execute_sleep(st, st->hud_model.sleep_cursor);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_ESC) || (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.sleep_open = 0;
            return;
        }
        return;
    }

    /* In-game Schematics / Crafting modal controls */
    if (st->hud_model.schematics_open) {
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_8) {
            st->hud_model.schematics_cursor = (int)(k - ARC_KEY_1);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_LEFT || k == ARC_KEY_W || k == ARC_KEY_A)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_UP || k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_LB))) {
            int cur = st->hud_model.schematics_cursor;
            if (cur < 0 || cur >= GAME_SCHEMATIC_COUNT) cur = 0;
            st->hud_model.schematics_cursor = (cur + GAME_SCHEMATIC_COUNT - 1) % GAME_SCHEMATIC_COUNT;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_RIGHT || k == ARC_KEY_S || k == ARC_KEY_D || k == ARC_KEY_TAB)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_DOWN || k == ARC_PAD_DPAD_RIGHT || k == ARC_PAD_RB))) {
            int cur = st->hud_model.schematics_cursor;
            if (cur < 0 || cur >= GAME_SCHEMATIC_COUNT) cur = 0;
            st->hud_model.schematics_cursor = (cur + 1) % GAME_SCHEMATIC_COUNT;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            game_craft_schematic(st);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_ESC) || (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.schematics_open = 0;
            return;
        }
        return;
    }

    /* In-game Loot / Container modal controls */
    if (st->hud_model.loot_open) {
        int lcnt = (int)st->hud_model.loot_count;
        if (lcnt < 1) lcnt = 1;
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            st->hud_model.loot_cursor = (st->hud_model.loot_cursor + lcnt - 1) % lcnt;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            st->hud_model.loot_cursor = (st->hud_model.loot_cursor + 1) % lcnt;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            game_take_loot_item(st, 0);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_R) || (is_pad_btn && k == ARC_PAD_X)) {
            game_take_loot_item(st, 1);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ESC || k == ARC_KEY_I)) ||
            (is_pad_btn && k == ARC_PAD_B)) {
            st->hud_model.loot_open = 0;
            return;
        }
        return;
    }

    /* In-game World Map modal controls */
    if (st->hud_model.world_map_open) {
        int n_dest = game_travel_table()->count;
        /* ARC-22: a suspended encounter owns the modal — [1]/pad A fights,
         * [2]/pad B flees (either resumes travel, possibly to the next
         * encounter); every other key waits for the resolution. */
        if (st->hud_model.world_enc_pending) {
            if ((!is_pad_btn && k == ARC_KEY_1) ||
                (is_pad_btn && k == ARC_PAD_A)) {
                game_travel_encounter_resolve(st, 0);
            } else if ((!is_pad_btn && k == ARC_KEY_2) ||
                       (is_pad_btn && k == ARC_PAD_B)) {
                game_travel_encounter_resolve(st, 1);
            }
            return;
        }
        uint32_t dm = gs->world_map_discovered_mask;
        if (!is_pad_btn && k >= ARC_KEY_1 && k <= ARC_KEY_6) {
            int d = (int)(k - ARC_KEY_1);
            if (d < n_dest && (dm == 0u || ((dm >> d) & 1u) != 0u)) {
                st->hud_model.world_map_cursor = d;
                game_travel_update_plan(st);
            }
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            int cur = st->hud_model.world_map_cursor;
            for (int step = 0; step < n_dest; step++) {
                cur = (cur + n_dest - 1) % n_dest;
                if (dm == 0u || ((dm >> cur) & 1u) != 0u) break;
            }
            st->hud_model.world_map_cursor = cur;
            game_travel_update_plan(st);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            int cur = st->hud_model.world_map_cursor;
            for (int step = 0; step < n_dest; step++) {
                cur = (cur + 1) % n_dest;
                if (dm == 0u || ((dm >> cur) & 1u) != 0u) break;
            }
            st->hud_model.world_map_cursor = cur;
            game_travel_update_plan(st);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            int cur = st->hud_model.world_map_cursor;
            if (dm == 0u || ((dm >> cur) & 1u) != 0u) {
                game_travel_world_map(st, cur);
            }
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ESC || k == ARC_KEY_M)) ||
            (is_pad_btn && (k == ARC_PAD_B || k == ARC_PAD_Y))) {
            st->hud_model.world_map_open = 0;
            return;
        }
        return;
    }

    /* In-game options modal controls */
    if (st->hud_model.options_open) {
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            st->hud_model.options_cursor = arc_main_options_step_cursor(st->hud_model.options_cursor, -2);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) ||
            (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            st->hud_model.options_cursor = arc_main_options_step_cursor(st->hud_model.options_cursor, 2);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A || k == ARC_KEY_RIGHT || k == ARC_KEY_D)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_LEFT || k == ARC_PAD_DPAD_RIGHT))) {
            st->hud_model.options_cursor = arc_main_options_step_cursor(st->hud_model.options_cursor, 1);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            if (st->hud_model.options_cursor == 0) {
                st->hud_model.options_open = 0;
            } else if (st->hud_model.options_cursor == 1) {
                st->hud_model.combat_tb = !st->hud_model.combat_tb;
            } else if (st->hud_model.options_cursor == 2) {
                (void)arc_ui_toggle_compact(&st->hud.layout);
            } else if (st->hud_model.options_cursor == 3) {
                (void)game_save_slot(st, 0);
                st->hud_model.options_open = 0;
            } else if (st->hud_model.options_cursor == 4) {
                st->hud_model.options_open = 0;
                gs->load_from_ingame = 1;
                gs->save_menu_mode = 0;
                gs->load_cursor = 0;
                game_refresh_save_slots(gs);
                gs->screen = ARC_GAME_LOAD_MENU;
            } else if (st->hud_model.options_cursor == 5) {
                st->hud_model.options_open = 0;
                gs->screen = ARC_GAME_MAIN_MENU;
            } else if (st->hud_model.options_cursor == 6) {
                game_audio_lock(gs);
                game_sfx_ensure(gs);
                int nv = ((int)gs->sfx.level[ARC_SFX_CAT_MUSIC] + 1) % 11;
                arc_sfx_bus_set_level(&gs->sfx, ARC_SFX_CAT_MUSIC, nv);
#if ARCPORT_HAVE_SDL
                game_music_sync_fade_gain(gs);
#endif
                game_audio_unlock(gs);
                st->hud_model.opt_music_vol = nv;
            } else if (st->hud_model.options_cursor == 7) {
                game_audio_lock(gs);
                game_sfx_ensure(gs);
                int nv = ((int)gs->sfx.level[ARC_SFX_CAT_SFX] + 1) % 11;
                arc_sfx_bus_set_level(&gs->sfx, ARC_SFX_CAT_SFX, nv);
                game_audio_unlock(gs);
                st->hud_model.opt_sfx_vol = nv;
            } else if (st->hud_model.options_cursor == 8) {
                game_cycle_gfx(st);
            } else if (st->hud_model.options_cursor == 9) {
                st->gfx_crt = st->hud_model.opt_crt = !st->gfx_crt;
                if (st->gpu_inited) arc_gpu_ctx_set_crt(&st->gpu, st->gfx_crt);
                st->last_gpu_valid = 0;
            }
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_ESC) ||
            (is_pad_btn && (k == ARC_PAD_B || k == ARC_PAD_START))) {
            st->hud_model.options_open = 0;
            return;
        }
        return;
    }

    if (!is_pad_btn && k == ARC_KEY_F11 && gs->live_smooth_time) {
        game_cycle_gfx(st);
        return;
    }

    /* In-game Inventory overlay controls */
    if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY) {
        if ((!is_pad_btn && k == ARC_KEY_UP) || (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            game_inv_cursor_step(&st->hud, &st->hud_model, -1);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_DOWN) || (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            game_inv_cursor_step(&st->hud, &st->hud_model, +1);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_ENTER || k == ARC_KEY_R)) ||
            (is_pad_btn && k == ARC_PAD_A)) {
            if (arc_ui_hud_inv_slot_visible(&st->hud, &st->hud_model, st->hud_model.inv_cursor)) {
                game_use_inventory_item(st, st->hud_model.inv_cursor);
                game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
            }
            return;
        }
    }

    /* In-game Character Sheet overlay controls */
    if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_CHARACTER) {
        if ((!is_pad_btn && (k == ARC_KEY_UP || k == ARC_KEY_W)) || (is_pad_btn && k == ARC_PAD_DPAD_UP)) {
            st->hud_model.char_cursor = (st->hud_model.char_cursor + 13) % 14;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_DOWN || k == ARC_KEY_S)) || (is_pad_btn && k == ARC_PAD_DPAD_DOWN)) {
            st->hud_model.char_cursor = (st->hud_model.char_cursor + 1) % 14;
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_LEFT || k == ARC_KEY_A)) || (is_pad_btn && k == ARC_PAD_DPAD_LEFT)) {
            game_adjust_char_point(st, st->hud_model.char_cursor, -1);
            return;
        }
        if ((!is_pad_btn && (k == ARC_KEY_RIGHT || k == ARC_KEY_D || k == ARC_KEY_ENTER || k == ARC_KEY_SPACE)) ||
            (is_pad_btn && (k == ARC_PAD_DPAD_RIGHT || k == ARC_PAD_A))) {
            game_adjust_char_point(st, st->hud_model.char_cursor, +1);
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_TAB) || (is_pad_btn && (k == ARC_PAD_RB || k == ARC_PAD_X))) {
            st->hud_model.char_tab = (st->hud_model.char_tab + 1) % 3;
            st->hud_model.skill_subtab = 0;
            return;
        }
        if ((!is_pad_btn && k == ARC_KEY_E) || (is_pad_btn && k == ARC_PAD_LB)) {
            if (st->hud_model.char_tab == 0) st->hud_model.skill_subtab = (st->hud_model.skill_subtab + 1) % 4;
            else if (st->hud_model.char_tab == 1) st->hud_model.skill_subtab = (st->hud_model.skill_subtab ^ 4) & 7;
            else st->hud_model.skill_subtab = (st->hud_model.skill_subtab + 4) & 15;
            return;
        }
    }

    if (!is_pad_btn) {
        if (k >= ARC_KEY_1 && k <= ARC_KEY_6 &&
            st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
            !st->hud.layout.story_open) {
            int q_idx = (int)(k - ARC_KEY_1);
            if ((size_t)q_idx < st->hud_model.inv_count) {
                game_use_inventory_item(st, q_idx);
            }
            return;
        }
        if ((k == ARC_KEY_9 || k == ARC_KEY_0) &&
            st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
            !st->hud.layout.story_open &&
            !st->hud_model.spell_rollout_open &&
            !st->hud_model.skill_rollout_open) {
            int q_idx = (k == ARC_KEY_9) ? 8 : 9;
            if ((size_t)q_idx < st->hud_model.inv_count) {
                game_use_inventory_item(st, q_idx);
            }
            return;
        }
        if (k == ARC_KEY_7 &&
            st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
            !st->hud.layout.story_open &&
            !st->hud_model.spell_rollout_open &&
            !st->hud_model.skill_rollout_open) {
            static const char * const k_cshot_msg[4] = {
                "Called Shot: Torso (Normal Hit & DMG)",
                "Called Shot: Head (-20 Hit, +50% DMG)",
                "Called Shot: Arm (-15 Hit, Crit Disarm)",
                "Called Shot: Leg (-15 Hit, -2 AP & Fatigue)"
            };
            gs->p1_called_shot = (uint8_t)((gs->p1_called_shot + 1u) % 4u);
            st->hud_model.status_line = k_cshot_msg[gs->p1_called_shot];
            return;
        }
        if (k == ARC_KEY_8 &&
            st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
            !st->hud.layout.story_open &&
            !st->hud_model.spell_rollout_open &&
            !st->hud_model.skill_rollout_open) {
            arc_ui_hud_model *hm = &st->hud_model;
            arc_map_gameplay_fields wgf;
            int has_wep = game_p1_weapon_fields(gs, &wgf);
            int wc = has_wep ? game_classify_weapon(&wgf) : GAME_WCLASS_MELEE;
            int32_t rng = game_p1_attack_range(gs);
            int32_t apc = has_wep ? game_weapon_ap_cost(wgf.weapon_speed) : 0;
            if (apc <= 0) apc = 4;
            int32_t ammo_cnt = 0;
            int32_t atype = (has_wep && wgf.weapon_ammo_type > 0)
                                ? wgf.weapon_ammo_type
                                : ((wc == GAME_WCLASS_FIREARM) ? 2 : 1);
            int needs_ammo = (has_wep && (wc == GAME_WCLASS_BOW || wc == GAME_WCLASS_FIREARM ||
                                          wgf.weapon_ammo_type > 0 || wgf.weapon_ammo_consumption > 0));
            if (needs_ammo) {
                (void)game_find_or_consume_ammo(gs, hm, atype, 1, 0, &ammo_cnt);
                arc_combat *cb = game_cb(gs);
                if (ammo_cnt > 0 && cb && arc_combat_get_mode(cb) != ARC_COMBAT_MODE_NONE) {
                    (void)arc_combat_reload(cb, ARC_COMBAT_CTRL_P1, GAME_CB_PC_ID);
                    arc_combat_actor *pc = arc_combat_get_actor(cb, GAME_CB_PC_ID);
                    if (pc) { hm->ap = pc->ap; hm->max_ap = pc->max_ap; }
                }
            }
            char ammo_str[32] = "";
            if (needs_ammo) {
                if (ammo_cnt > 0) snprintf(ammo_str, sizeof ammo_str, " | Ammo: %d", (int)ammo_cnt);
                else snprintf(ammo_str, sizeof ammo_str, " | NO AMMO");
            }
            snprintf(gs->status_buf, sizeof gs->status_buf,
                     "Weapon: %s | Rng %d | %d AP | HP %d/%d%s",
                     hm->eq_weapon ? hm->eq_weapon : "Unarmed",
                     (int)rng, (int)apc,
                     (int)gs->eq_weapon_hp, (int)gs->eq_weapon_max_hp,
                     ammo_str);
            hm->status_line = gs->status_buf;
            return;
        }
        int overlay_or_story = (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE ||
                                st->hud.layout.story_open);
        if ((k == ARC_KEY_E || k == ARC_KEY_ENTER) && !overlay_or_story) {
            int p1x = game_p1x(st);
            int p1y = game_p1y(st);
            if (!game_interact_at_tile(st, p1x, p1y, 5)) {
                game_open_virgil_dialogue(gs, &st->hud, &st->hud_model);
            }
        } else if (k == ARC_KEY_R && !overlay_or_story) {
            gs->p1_always_run ^= 1u;
            st->hud_model.status_line = gs->p1_always_run
                ? "Always Run: ON (R to toggle)"
                : "Always Run: OFF (Walk default; Shift/Double-Click to Run)";
        } else if (k == ARC_KEY_TAB && !overlay_or_story) {
            int p1x = game_p1x(st);
            int p1y = game_p1y(st);
            (void)game_interact_at_tile_ex(st, p1x, p1y, 5, 0, 1);
        } else if (k == ARC_KEY_G && !overlay_or_story) {
            game_open_virgil_dialogue(gs, &st->hud, &st->hud_model);
        } else if (k == ARC_KEY_B && !overlay_or_story) {
            if (st->hud_model.barter_open) {
                game_close_barter_modal(gs, &st->hud, &st->hud_model);
            }
        } else if (k == ARC_KEY_M) {
            if (overlay_or_story) game_close_overlays_for_modal(st);
            if (!st->hud_model.town_map_open && !st->hud_model.world_map_open) {
                st->hud_model.town_map_open = 1;
                gs->townmap_pan_u = 0;
                gs->townmap_pan_v = 0;
                gs->townmap_dirty = 1;
            } else if (st->hud_model.town_map_open) {
                st->hud_model.town_map_open = 0;
                game_world_map_open(st);
            } else {
                st->hud_model.world_map_open = 0;
            }
        } else if (k == ARC_KEY_J) {
            if (overlay_or_story) game_close_overlays_for_modal(st);
            st->hud_model.written_open = !st->hud_model.written_open;
        } else if (k == ARC_KEY_O) {
            if (overlay_or_story) game_close_overlays_for_modal(st);
            st->hud_model.options_open = !st->hud_model.options_open;
        } else if (k == ARC_KEY_SPACE && !overlay_or_story) {
            game_toggle_combat_mode(st);
        } else if (k == ARC_KEY_T && !overlay_or_story) {
            arc_combat *tcb = game_cb(gs);
            if (st->hud_model.combat_tb && tcb &&
                arc_combat_get_mode(tcb) == ARC_COMBAT_MODE_TB &&
                arc_combat_current_actor(tcb) == GAME_CB_P2_ID &&
                game_p2_is_human(st)) {
                game_exec_pad_cmd(st, ARC_COOP_OWNER_P2, ARC_CMD_END_TURN);
            } else {
                game_end_tb_turn(st);
            }
        } else if (k == ARC_KEY_F7) {
            (void)game_save_slot(st, 0);
        } else if (k == ARC_KEY_F9) {
            if (gs->slot_occupied[0]) {
                (void)game_load_slot(st, 0);
            } else {
                st->hud_model.status_line = "Quick Load failed: Slot 1 is empty.";
            }
        } else if (k == ARC_KEY_ESC) {
            if (st->hud_model.town_map_open) {
                st->hud_model.town_map_open = 0;
            } else if (st->hud_model.written_open) {
                st->hud_model.written_open = 0;
            } else if (st->hud_model.barter_open) {
                game_close_barter_modal(gs, &st->hud, &st->hud_model);
            } else if (st->hud_model.fate_open) {
                st->hud_model.fate_open = 0;
            } else if (st->hud_model.follower_menu_open) {
                st->hud_model.follower_menu_open = 0;
            } else if (st->hud_model.spell_rollout_open) {
                st->hud_model.spell_rollout_open = 0;
            } else if (st->hud_model.skill_rollout_open) {
                st->hud_model.skill_rollout_open = 0;
            } else if (st->hud_model.sleep_open) {
                st->hud_model.sleep_open = 0;
            } else if (st->hud_model.schematics_open) {
                st->hud_model.schematics_open = 0;
            } else if (st->hud_model.loot_open) {
                st->hud_model.loot_open = 0;
            } else if (st->hud_model.world_map_open) {
                st->hud_model.world_map_open = 0;
            } else if (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE ||
                       st->hud.layout.story_open) {
                st->hud.story_mode = ARC_HUD_STORY_NONE;
                st->hud_model.story_mode = ARC_HUD_STORY_NONE;
                (void)arc_ui_hud_key(&st->hud, ARC_COOP_OWNER_P1, ARC_KEY_ESC);
            } else if (s_travel_enc_active ||
                       arc_combat_get_mode(game_cb(gs)) != ARC_COMBAT_MODE_NONE) {
                game_combat_break_off(st);
            } else {
                st->hud_model.options_open = !st->hud_model.options_open;
            }
        }
    } else {
        if (k == ARC_PAD_A) {
            /* Gamepad A button: interact with cursor tile or nearby NPC/corpse/Virgil */
            if (st->p1_aim_seen) {
                int wtx = 0, wty = 0;
                if (arc_scene_screen_to_tile(&st->rms_vfs.rms.scene.proj,
                                             arc_scene_camera(&st->rms_vfs.rms.scene),
                                             st->pad_p1.cx, st->pad_p1.cy, &wtx, &wty) == 0) {
                    (void)game_interact_at_tile(st, wtx, wty, 2);
                }
            } else {
                int p1x = game_p1x(st);
                int p1y = game_p1y(st);
                if (!game_interact_at_tile(st, p1x, p1y, 5)) {
                    game_open_virgil_dialogue(gs, &st->hud, &st->hud_model);
                }
            }
        } else if (k == ARC_PAD_START) {
            st->hud_model.options_open = !st->hud_model.options_open;
        } else if (k == ARC_PAD_B) {
            st->hud_model.town_map_open = 0;
            st->hud_model.written_open = 0;
            game_close_barter_modal(gs, &st->hud, &st->hud_model);
            st->hud_model.fate_open = 0;
            st->hud_model.follower_menu_open = 0;
            st->hud_model.spell_rollout_open = 0;
            st->hud_model.skill_rollout_open = 0;
            st->hud_model.sleep_open = 0;
            st->hud_model.schematics_open = 0;
            st->hud_model.loot_open = 0;
            st->hud_model.world_map_open = 0;
            st->hud_model.options_open = 0;
            st->hud.story_mode = ARC_HUD_STORY_NONE;
            st->hud_model.story_mode = ARC_HUD_STORY_NONE;
            (void)arc_ui_hud_key(&st->hud, ARC_COOP_OWNER_P1, ARC_KEY_ESC);
        }
    }
}

static int game_any_hud_modal_open(const arc_ui_hud_model *hm)
{
    if (!hm) return 0;
    return hm->world_map_open || hm->town_map_open || hm->options_open ||
           hm->schematics_open || hm->loot_open || hm->sleep_open ||
           hm->written_open || hm->barter_open || hm->fate_open ||
           hm->follower_menu_open || hm->spell_rollout_open ||
           hm->skill_rollout_open;
}

static void game_exec_pad_cmd(real_map_window_state *st, int pl, uint16_t cmd)
{
    if (!st) return;
    if (!st->game_mode) {
        arc_ui_hud_cmd(&st->hud, pl, cmd);
        if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY)
            game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
        st->hud_model.story_mode = st->hud.story_mode;
        return;
    }
    if (st->game.screen != ARC_GAME_INGAME) return;
    if (pl == ARC_COOP_OWNER_P1) {
        if (((st->hud_model.hp <= 0 && st->hud_model.max_hp > 0) ||
             (st->game.pc_unconscious && st->hud_model.hp > 0)) &&
            cmd != ARC_CMD_OPTIONS && cmd != ARC_CMD_ESC && cmd != ARC_CMD_QUICKLOAD) {
            return;
        }
        switch (cmd) {
        case ARC_CMD_MAP:
            if (!st->hud_model.town_map_open && !st->hud_model.world_map_open) {
                game_close_overlays_for_modal(st);
                st->game.townmap_pan_u = 0;
                st->game.townmap_pan_v = 0;
                st->game.townmap_dirty = 1;
                st->hud_model.town_map_open = 1;
            } else if (st->hud_model.town_map_open) {
                st->hud_model.town_map_open = 0;
                game_world_map_open(st);
            } else {
                st->hud_model.world_map_open = 0;
            }
            return;
        case ARC_CMD_REST:
            if (!st->hud_model.sleep_open) game_close_overlays_for_modal(st);
            st->hud_model.sleep_open = !st->hud_model.sleep_open;
            return;
        case ARC_CMD_CRAFTING:
            if (st->hud_model.schematics_open) {
                st->hud_model.schematics_open = 0;
            } else {
                game_close_overlays_for_modal(st);
                game_open_schematics_modal(st);
            }
            return;
        case ARC_CMD_QUICKSAVE:
            if (st->game.screen == ARC_GAME_INGAME) {
                (void)game_save_slot(st, 0);
            }
            return;
        case ARC_CMD_QUICKLOAD:
            if (st->game.screen == ARC_GAME_INGAME) {
                if (st->game.slot_occupied[0]) {
                    (void)game_load_slot(st, 0);
                } else {
                    st->hud_model.status_line = "Quick Load failed: Slot 1 is empty.";
                }
            }
            return;
        case ARC_CMD_FOLLOWERS_CLOSER:
            if (st->hud_model.show_follower_hud) {
                if (!st->hud_model.follower_menu_open) game_close_overlays_for_modal(st);
                st->hud_model.follower_menu_open = !st->hud_model.follower_menu_open;
            }
            return;
        case ARC_CMD_END_TURN:
            if (st->hud_model.combat_tb) {
                game_end_tb_turn(st);
            } else {
                st->hud_model.combat_tb = 1;
                snprintf(st->game.status_buf, sizeof st->game.status_buf,
                         "Combat Mode: Turn-Based (AP: %d/%d)",
                         st->hud_model.ap,
                         (st->hud_model.max_ap > 0) ? st->hud_model.max_ap : 12);
                st->hud_model.status_line = st->game.status_buf;
            }
            return;
        case ARC_CMD_QUICKSLOT_1:
        case ARC_CMD_QUICKSLOT_2:
        case ARC_CMD_QUICKSLOT_3:
        case ARC_CMD_QUICKSLOT_4:
            if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
                !st->hud.layout.story_open &&
                !game_any_hud_modal_open(&st->hud_model)) {
                int qi = (int)(cmd - ARC_CMD_QUICKSLOT_1);
                if (qi >= 0 && (size_t)qi < st->hud_model.inv_count) {
                    game_use_inventory_item(st, qi);
                }
            }
            return;
        case ARC_CMD_OPTIONS:
            if (!st->hud_model.options_open) game_close_overlays_for_modal(st);
            st->hud_model.options_open = !st->hud_model.options_open;
            return;
        case ARC_CMD_READY_WEAPON:
            if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
                !st->hud.layout.story_open &&
                !game_any_hud_modal_open(&st->hud_model)) {
                game_toggle_combat_mode(st);
            }
            return;
        case ARC_CMD_RUN_TOGGLE:
            st->game.p1_always_run ^= 1u;
            st->hud_model.status_line = st->game.p1_always_run
                ? "Always Run: ON" : "Always Run: OFF";
            return;
        case ARC_CMD_FOLLOWERS_ATTACK:
            if (st->hud_model.show_follower_hud) {
                st->hud_model.follower_cmd_state = 1;
                (void)arc_campaign_ai_command(&st->game.camp,
                                              ARC_GAME_AI_ID_FOLLOWER,
                                              ARC_AI_CMD_ATTACK);
                st->hud_model.status_line = "Virgil: 'Right, I'll attack your target!'";
            }
            return;
        case ARC_CMD_REGROUP:
            if (st->rms_vfs.rms.scene.coop.p2 != ARC_COOP_SPECTATE) {
                if (st->rms_vfs.rms.scene.coop.paused) { st->hud_model.status_line = "Co-op is paused."; return; }
                arc_combat *rcb = game_cb(&st->game);
                if (rcb && arc_combat_get_mode(rcb) != ARC_COMBAT_MODE_NONE) {
                    st->hud_model.status_line = "Cannot regroup during combat.";
                    return;
                }
                if (st->hud_model.p2_hp <= 0) {
                    st->hud_model.status_line = "Virgil is unconscious and cannot regroup.";
                    return;
                }
                arc_coop_world w = arc_scene_coop_world(&st->rms_vfs.rms.scene);
                arc_coop_regroup(&st->rms_vfs.rms.scene.coop, &w);
                game_clear_p2_path(st);
                st->game.last_p2_tx = st->rms_vfs.rms.scene.coop.p2x;
                st->game.last_p2_ty = st->rms_vfs.rms.scene.coop.p2y;
                st->game.last_p2_valid = 1u;
            }
            if (st->hud_model.show_follower_hud) {
                st->hud_model.follower_cmd_state = 2;
                (void)arc_campaign_ai_command(&st->game.camp,
                                              ARC_GAME_AI_ID_FOLLOWER,
                                              ARC_AI_CMD_FOLLOW);
                st->hud_model.status_line = "Virgil: 'I'll stay right on your heels.'";
            }
            return;
        case ARC_CMD_CENTER_PLAYER:
            st->ctl.pan_px = 0;
            st->ctl.pan_py = 0;
            return;
        case ARC_CMD_STAND_ATTACK: {
            if (!game_any_hud_modal_open(&st->hud_model) &&
                st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
                !st->hud.layout.story_open) {
                if (st->p1_aim_seen) {
                    int wtx = 0, wty = 0;
                    if (arc_scene_screen_to_tile(&st->rms_vfs.rms.scene.proj,
                                                 arc_scene_camera(&st->rms_vfs.rms.scene),
                                                 st->pad_p1.cx, st->pad_p1.cy, &wtx, &wty) == 0) {
                        (void)game_interact_at_tile_ex(st, wtx, wty, 2, 0, 1);
                    }
                } else {
                    (void)game_interact_at_tile_ex(st, game_p1x(st), game_p1y(st), 5, 0, 1);
                }
            }
            return;
        }
        default:
            break;
        }
    } else if (pl == ARC_COOP_OWNER_P2) {
        if (!st->coop || st->coop_disabled) return;
        /* SA-19: Keep P2 commands out of story modals. */
        if (st->hud.story_mode != ARC_HUD_STORY_NONE || st->hud.layout.story_open ||
            st->hud_model.barter_open || st->hud_model.written_open ||
            st->hud_model.sleep_open || st->hud_model.schematics_open ||
            st->hud_model.loot_open || st->hud_model.town_map_open ||
            st->hud_model.world_map_open || st->hud_model.fate_open ||
            st->hud_model.follower_menu_open || st->hud_model.spell_rollout_open ||
            st->hud_model.skill_rollout_open || st->rms_vfs.rms.scene.coop.paused) {
            return;
        }
        switch (cmd) {
        case ARC_CMD_STAND_ATTACK:
            if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
                !st->hud.layout.story_open && (st->coop || st->game.virgil_joined)) {
                st->game.p2_manual_ticks = 180u;
                st->game.p2_human_active = 1u;
                (void)game_interact_at_tile_for(st, st->rms_vfs.rms.scene.coop.p2x,
                                                st->rms_vfs.rms.scene.coop.p2y, 4, 1);
            }
            return;
        case ARC_CMD_READY_WEAPON:
        case ARC_CMD_QUICKSLOT_1:
            if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
                !st->hud.layout.story_open) {
                st->game.p2_manual_ticks = 180u;
                st->game.p2_human_active = 1u;
                (void)game_p2_cast_heal(st, 0);
            }
            return;
        case ARC_CMD_END_TURN:
        case ARC_CMD_REGROUP:
            if (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE) return;
            st->game.p2_human_active = 1u;
            if (cmd == ARC_CMD_END_TURN && st->hud_model.combat_tb) {
                arc_combat *cb = game_cb(&st->game);
                if (cb && arc_combat_get_mode(cb) == ARC_COMBAT_MODE_TB) {
                    if (arc_combat_current_actor(cb) == GAME_CB_P2_ID) {
                        if (arc_combat_end_turn(cb, ARC_COMBAT_CTRL_P2, GAME_CB_P2_ID) == ARC_COMBAT_OK) {
                            if (arc_combat_current_actor(cb) != GAME_CB_PC_ID) {
                                game_end_tb_turn(st);
                            } else {
                                const arc_combat_actor *pc = arc_combat_get_actor_const(cb, GAME_CB_PC_ID);
                                if (pc) {
                                    st->hud_model.ap = pc->ap;
                                    st->hud_model.max_ap = pc->max_ap;
                                }
                                st->hud_model.status_line = "Player 2 ended turn.";
                            }
                        }
                    } else {
                        st->hud_model.status_line = "Not Player 2's turn yet.";
                    }
                    return;
                }
            }
            {
                arc_combat *cb = game_cb(&st->game);
                if (cb && arc_combat_get_mode(cb) != ARC_COMBAT_MODE_NONE) {
                    st->hud_model.status_line = "Cannot regroup during combat.";
                    return;
                }
            }
            if (st->hud_model.p2_hp <= 0) {
                st->hud_model.status_line = "Virgil (P2) is down and cannot regroup.";
                return;
            }
            if (st->rms_vfs.rms.scene.coop.p2 != ARC_COOP_SPECTATE) {
                arc_coop_world w = arc_scene_coop_world(&st->rms_vfs.rms.scene);
                arc_coop_regroup(&st->rms_vfs.rms.scene.coop, &w);
                game_clear_p2_path(st);
                st->game.last_p2_tx = st->rms_vfs.rms.scene.coop.p2x;
                st->game.last_p2_ty = st->rms_vfs.rms.scene.coop.p2y;
                st->game.last_p2_valid = 1u;
                st->hud_model.status_line = "Virgil (P2) regrouped.";
            }
            return;
        case ARC_CMD_RUN_TOGGLE:
            st->game.p2_human_active = 1u;
            st->game.p2_always_run ^= 1u;
            st->hud_model.status_line = st->game.p2_always_run
                ? "Player 2 Always Run: ON" : "Player 2 Always Run: OFF";
            return;
        default:
            if (game_any_hud_modal_open(&st->hud_model)) return;
            break;
        }
    }
    arc_ui_hud_cmd(&st->hud, pl, cmd);
    if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY)
        game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
    st->hud_model.story_mode = st->hud.story_mode;
}

static void real_map_sync_roster(real_map_window_state *st, uint32_t t)
{
    if (!game_p2_pad_connected(st)) st->pad_lx[ARC_P2] = st->pad_ly[ARC_P2] = 0;
    if (st->roster.pad_id[ARC_P1] == ARC_INPUT_NO_PLAYER) st->pad_lx[ARC_P1] = st->pad_ly[ARC_P1] = 0;
    arc_input_event rel[16];
    int n;
    while ((n = arc_input_sdl_set_roster(&st->input_sdl, &st->roster, t, rel,
                                         (int)(sizeof rel / sizeof rel[0]))) > 0) {
        for (int i = 0; i < n; i++) {
            arc_coop_live_feed(&st->live_in, &rel[i]);
            if (rel[i].device == ARC_P1) {
                int q0 = st->act_q.len;
                arc_pad_feed(&st->pad_p1, &rel[i], &st->bindings_p1, &st->act_q);
                if (st->hud_enabled) {
                    for (int k = q0; k < st->act_q.len; k++) {
                        if (st->act_q.buf[k].type == ARC_ACT_MENU || st->act_q.buf[k].type == ARC_ACT_HOTKEY) {
                            game_exec_pad_cmd(st, ARC_COOP_OWNER_P1, st->act_q.buf[k].code);
                        }
                    }
                }
            } else if (rel[i].device == ARC_P2) {
                int q0 = st->act_q.len;
                arc_pad_feed(&st->pad_p2, &rel[i], &st->bindings_p2, &st->act_q);
                if (st->hud_enabled) {
                    for (int k = q0; k < st->act_q.len; k++) {
                        if (st->act_q.buf[k].type == ARC_ACT_MENU || st->act_q.buf[k].type == ARC_ACT_HOTKEY) {
                            if (st->coop && !st->coop_disabled)
                                game_exec_pad_cmd(st, ARC_COOP_OWNER_P2, st->act_q.buf[k].code);
                        }
                    }
                }
            }
        }
    }
}

static void real_map_feed_event(real_map_window_state *st, const arc_input_event *ev)
{
    if (!st || !ev) return;
    if (ev->type == ARC_EV_PAD_AXIS && (ev->device == ARC_P1 ||
        (ev->device == ARC_P2 && st->coop && !st->coop_disabled))) {
        if (st->game_mode && ev->device == ARC_P2) st->game.p2_human_active = 1u;
        if (ev->code == ARC_PAD_AXIS_LX) st->pad_lx[ev->device] = ev->value;
        else if (ev->code == ARC_PAD_AXIS_LY) st->pad_ly[ev->device] = ev->value;
    }
    if (st->game_mode && ev->type == ARC_EV_KEY && ev->code == ARC_KEY_LCTRL) {
        st->game.p1_lctrl_held = (ev->value != 0) ? 1u : 0u;
    }
    if (ev->type == ARC_EV_MOUSE_MOTION) {
        st->p1_aim_seen = 0;
        if (st->live && st->clk.source == arc_time_monotonic_ms) {
            int mx = ev->x, my = ev->y;
            if (mx < 0) mx = 0;
            if (my < 0) my = 0;
            if (st->render_w > 0 && mx >= st->render_w) mx = st->render_w - 1;
            if (st->render_h > 0 && my >= st->render_h) my = st->render_h - 1;
            if (st->game_mode) {
                st->game.mouse_x = mx;
                st->game.mouse_y = my;
            }
            if (st->hud_enabled) {
                st->hud_model.p1_cursor_x = mx;
                st->hud_model.p1_cursor_y = my;
                st->hud_model.p1_cursor_active = (st->game_mode && (mx > 0 || my > 0));
            }
        }
    }
    if (st->game_mode && ev->type == ARC_EV_KEY && ev->value == 1) {
        if (st->coop && !st->coop_disabled && (ev->code == ARC_KEY_RCTRL || ev->code == ARC_KEY_RSHIFT)) {
            if (st->game.screen == ARC_GAME_INGAME &&
                st->hud.story_mode == ARC_HUD_STORY_NONE &&
                !st->hud.layout.story_open &&
                !game_any_hud_modal_open(&st->hud_model) &&
                st->hud.layout.overlay_kind == ARC_UI_OVERLAY_NONE &&
                !st->rms_vfs.rms.scene.coop.paused) {
                st->game.p2_human_active = 1u;
                game_exec_pad_cmd(st, ARC_COOP_OWNER_P2,
                                  ev->code == ARC_KEY_RCTRL ? ARC_CMD_STAND_ATTACK : ARC_CMD_QUICKSLOT_1);
            }
            return;
        }
        game_handle_key_or_pad(st, ev->code, 0);
        if (st->game.screen != ARC_GAME_INGAME ||
            st->hud.story_mode == ARC_HUD_STORY_DIALOGUE ||
            game_any_hud_modal_open(&st->hud_model) ||
            (st->hud_model.hp <= 0 && st->hud_model.max_hp > 0) ||
            (st->game.pc_unconscious && st->hud_model.hp > 0 && !st->hud_model.options_open)) {
            return;
        }
        /* Do not pass navigation keys into world movement when an overlay is open */
        if (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE ||
            st->hud.layout.story_open) {
            uint16_t k = ev->code;
            if (k == ARC_KEY_UP || k == ARC_KEY_DOWN || k == ARC_KEY_LEFT || k == ARC_KEY_RIGHT ||
                k == ARC_KEY_W || k == ARC_KEY_A || k == ARC_KEY_S || k == ARC_KEY_D ||
                k == ARC_KEY_ENTER || k == ARC_KEY_SPACE || k == ARC_KEY_R || k == ARC_KEY_E ||
                k == ARC_KEY_TAB || k == ARC_KEY_ESC) {
                return;
            }
        }
    }
    if (st->game_mode && ev->type == ARC_EV_PAD_BUTTON && ev->value == 1) {
        if (ev->device == ARC_P2) {
            if (!st->coop || st->coop_disabled) return;
            if (st->game.screen != ARC_GAME_INGAME ||
                st->hud.story_mode != ARC_HUD_STORY_NONE || st->hud.layout.story_open ||
                game_any_hud_modal_open(&st->hud_model)) {
                return;
            }
            st->game.p2_human_active = 1u;
            if (st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE) {
                if (st->hud.layout.overlay_owner != ARC_COOP_OWNER_P2) {
                    return;
                }
                if (ev->code == ARC_PAD_B) {
                    (void)arc_ui_hud_key(&st->hud, ARC_COOP_OWNER_P2, ARC_KEY_ESC);
                    return;
                }
            } else {
                switch (ev->code) {
                case ARC_PAD_A: {
                    if (st->rms_vfs.rms.scene.coop.paused) return;
                    int tx = st->rms_vfs.rms.scene.coop.p2x;
                    int ty = st->rms_vfs.rms.scene.coop.p2y;
                    st->game.p2_manual_ticks = 180u;
                    if (st->p2_aim_seen &&
                        arc_scene_screen_to_tile(&st->rms_vfs.rms.scene.proj,
                                                 arc_scene_camera(&st->rms_vfs.rms.scene),
                                                 st->pad_p2.cx, st->pad_p2.cy, &tx, &ty) != 0) {
                        return;
                    }
                    (void)game_interact_at_tile_for(st, tx, ty, 4, 1);
                    return;
                }
                case ARC_PAD_X:
                    game_exec_pad_cmd(st, ARC_COOP_OWNER_P2, ARC_CMD_QUICKSLOT_1);
                    return;
                case ARC_PAD_Y:
                    game_exec_pad_cmd(st, ARC_COOP_OWNER_P2, ARC_CMD_END_TURN);
                    return;
                case ARC_PAD_B:
                    game_clear_p2_path(st);
                    return;
                case ARC_PAD_START: {
                    int np = !st->rms_vfs.rms.scene.coop.paused;
                    arc_coop_set_break(&st->rms_vfs.rms.scene.coop, np);
                    st->hud_model.status_line = np ? "Co-op Paused (P2 START)." : "Co-op Resumed.";
                    return;
                }
                default:
                    break;
                }
            }
        } else {
            game_handle_key_or_pad(st, ev->code, 1);
            if (st->game.screen != ARC_GAME_INGAME ||
                st->hud.story_mode == ARC_HUD_STORY_DIALOGUE ||
                game_any_hud_modal_open(&st->hud_model)) {
                return;
            }
        }
    }
    if (st->game_mode && ev->type == ARC_EV_PAD_AXIS && ev->device == ARC_P1) {
        if (st->game.screen != ARC_GAME_INGAME ||
            st->hud.story_mode == ARC_HUD_STORY_DIALOGUE ||
            game_any_hud_modal_open(&st->hud_model) ||
            st->hud.layout.overlay_kind != ARC_UI_OVERLAY_NONE) {
            if (ev->code == ARC_PAD_AXIS_LY) {
                if (ev->value < -15000 && st->game.stick_nav_y != -1) {
                    st->game.stick_nav_y = -1;
                    game_handle_key_or_pad(st, ARC_PAD_DPAD_UP, 1);
                } else if (ev->value > 15000 && st->game.stick_nav_y != 1) {
                    st->game.stick_nav_y = 1;
                    game_handle_key_or_pad(st, ARC_PAD_DPAD_DOWN, 1);
                } else if (ev->value > -8000 && ev->value < 8000) {
                    st->game.stick_nav_y = 0;
                }
            } else if (ev->code == ARC_PAD_AXIS_LX) {
                if (ev->value < -15000 && st->game.stick_nav_x != -1) {
                    st->game.stick_nav_x = -1;
                    game_handle_key_or_pad(st, ARC_PAD_DPAD_LEFT, 1);
                } else if (ev->value > 15000 && st->game.stick_nav_x != 1) {
                    st->game.stick_nav_x = 1;
                    game_handle_key_or_pad(st, ARC_PAD_DPAD_RIGHT, 1);
                } else if (ev->value > -8000 && ev->value < 8000) {
                    st->game.stick_nav_x = 0;
                }
            }
            return;
        }
    }
    if (st->hud_enabled && (!st->game_mode || st->game.screen == ARC_GAME_INGAME) &&
        ev->type == ARC_EV_KEY && ev->value == 1) {
        uint16_t k = ev->code;
        if (k == ARC_KEY_F10 || k == ARC_KEY_I || k == ARC_KEY_C ||
            k == ARC_KEY_L || (k == ARC_KEY_J && !st->game_mode) ||
            (k == ARC_KEY_ESC && !st->game_mode)) {
            int pl = (ev->device == 1) ? ARC_COOP_OWNER_P2 : ARC_COOP_OWNER_P1;
            arc_ui_hud_key(&st->hud, pl, (k == ARC_KEY_J) ? ARC_KEY_L : k);
            if (st->hud.layout.overlay_kind == ARC_UI_OVERLAY_INVENTORY)
                game_inv_cursor_sync_visible(&st->hud, &st->hud_model);
            st->hud_model.story_mode = st->hud.story_mode;
        }
    }
    arc_coop_live_feed(&st->live_in, ev);
    if (ev->type == ARC_EV_TOUCH) {
        arc_touch_feed(&st->touch_p1, ev, &st->act_q);
    } else if (ev->type == ARC_EV_MOUSE_MOTION || ev->type == ARC_EV_MOUSE_BUTTON ||
               ev->type == ARC_EV_MOUSE_WHEEL) {
        arc_mkb_feed(&st->mkb_p1, ev, &st->bindings_p1, &st->act_q);
    } else if (ev->type == ARC_EV_KEY) {
        arc_mkb_feed(&st->mkb_p1, ev, &st->bindings_p1, &st->act_q);
        if (st->coop) {
            arc_mkb_feed(&st->mkb_p2, ev, &st->bindings_p2, &st->act_q);
        }
    } else if (ev->type == ARC_EV_PAD_BUTTON || ev->type == ARC_EV_PAD_AXIS) {
        if (ev->device == ARC_P1) {
            int q0 = st->act_q.len;
            arc_pad_feed(&st->pad_p1, ev, &st->bindings_p1, &st->act_q);
            if (st->hud_enabled && (!st->game_mode || st->game.screen == ARC_GAME_INGAME)) {
                for (int k = q0; k < st->act_q.len; k++) {
                    if (st->act_q.buf[k].type == ARC_ACT_MENU || st->act_q.buf[k].type == ARC_ACT_HOTKEY) {
                        game_exec_pad_cmd(st, ARC_COOP_OWNER_P1, st->act_q.buf[k].code);
                    }
                }
            }
        } else if (ev->device == ARC_P2 && st->coop && !st->coop_disabled) {
            int q0 = st->act_q.len;
            arc_pad_feed(&st->pad_p2, ev, &st->bindings_p2, &st->act_q);
            if (st->hud_enabled && (!st->game_mode || st->game.screen == ARC_GAME_INGAME)) {
                for (int k = q0; k < st->act_q.len; k++) {
                    if (st->act_q.buf[k].type == ARC_ACT_MENU || st->act_q.buf[k].type == ARC_ACT_HOTKEY) {
                        game_exec_pad_cmd(st, ARC_COOP_OWNER_P2, st->act_q.buf[k].code);
                    }
                }
            }
        }
    }
}

static void real_map_event(void *ctx, const union SDL_Event *uev)
{
    real_map_window_state *st = (real_map_window_state *)ctx;
    const SDL_Event *ev = (const SDL_Event *)uev;
    uint32_t t = SDL_GetTicks();

    switch (ev->type) {
    case SDL_WINDOWEVENT:
        if (ev->window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
            ev->window.event == SDL_WINDOWEVENT_RESIZED) {
            int win_w = ev->window.data1;
            int win_h = ev->window.data2;
            arc_rect fit = arc_present_fit(st->render_w, st->render_h, win_w, win_h);
            arc_input_sdl_set_viewport(&st->input_sdl, fit.x, fit.y, fit.w, fit.h,
                                       st->render_w, st->render_h, win_w, win_h);
            if (st->hud_enabled) {
                arc_ui_set_surface_size(&st->hud.layout, st->render_w, st->render_h);
            }
        }
        break;
    case SDL_CONTROLLERDEVICEADDED: {
        SDL_GameController *c = SDL_GameControllerOpen(ev->cdevice.which);
        if (!c) break;
        SDL_Joystick *j = SDL_GameControllerGetJoystick(c);
        int32_t id = (int32_t)SDL_JoystickInstanceID(j);
        arc_coop_live_sdl_remember_pad(st->pad, st->pad_id, c, id);
        int slot = arc_pad_roster_add(&st->roster, id);
        real_map_sync_roster(st, t);
        if (slot == ARC_P2 && st->game_mode && !st->coop_disabled) {
            st->game.p2_human_active = 1u;
            st->coop = 1;
            st->ctl.coop = 1;
            st->hud.coop_active = 1;
            st->hud_model.coop_active = 1;
            st->hud_model.show_follower_hud = 1;
            st->game.camp.cfg.p2_present = 1;
            arc_coop_owned_set_p2(&st->game.camp.coop_owned, 1);
            if (st->rms_vfs.rms.scene.coop.p2 == ARC_COOP_SPECTATE) {
                arc_coop_world w = arc_scene_coop_world(&st->rms_vfs.rms.scene);
                int p2x, p2y;
                if (st->game.last_p2_valid) {
                    p2x = st->game.last_p2_tx;
                    p2y = st->game.last_p2_ty;
                } else {
                    p2x = game_p1x(st) - 1;
                    p2y = game_p1y(st) - 1;
                }
                arc_coop_join(&st->rms_vfs.rms.scene.coop, 0, p2x, p2y, &w);
                st->game.last_p2_tx = st->rms_vfs.rms.scene.coop.p2x;
                st->game.last_p2_ty = st->rms_vfs.rms.scene.coop.p2y;
                st->game.last_p2_valid = 1u;
            }
            st->pad_lx[ARC_P2] = st->pad_ly[ARC_P2] = 0;
            st->hud_model.status_line = "Player 2 joined (Local Co-op ON)!";
        }
        break;
    }
    case SDL_CONTROLLERDEVICEREMOVED: {
        int32_t id = (int32_t)ev->cdevice.which;
        int slot = arc_pad_roster_remove(&st->roster, id);
        real_map_sync_roster(st, t);
        if (slot == ARC_P2 && st->game_mode) {
            arc_coop_set_break(&st->rms_vfs.rms.scene.coop, 0);
            if (st->rms_vfs.rms.scene.coop.p2 != ARC_COOP_SPECTATE) {
                st->game.last_p2_tx = st->rms_vfs.rms.scene.coop.p2x;
                st->game.last_p2_ty = st->rms_vfs.rms.scene.coop.p2y;
                st->game.last_p2_valid = 1u;
            }
            st->pad_lx[ARC_P2] = st->pad_ly[ARC_P2] = 0;
            st->game.p2_manual_ticks = 0u;
            st->game.p2_human_active = 0u;
            game_clear_p2_path(st);
            arc_coop_owned_set_p2(&st->game.camp.coop_owned, 0);
            st->hud_model.status_line = "Player 2 disconnected — Virgil returned to AI follow.";
        }
        arc_coop_live_sdl_forget_pad(st->pad, st->pad_id, id);
        break;
    }
    case SDL_TEXTINPUT: {
        if (st->game_mode && st->game.screen == ARC_GAME_CHAR_SELECT &&
            st->game.custom_mode && st->game.cc_row == 0) {
            size_t len = strlen(st->game.custom_name);
            for (size_t ci = 0; ev->text.text[ci] != '\0' && len < 24u; ci++) {
                unsigned char uc = (unsigned char)ev->text.text[ci];
                if (uc >= 32u && uc <= 126u) {
                    st->game.custom_name[len++] = (char)uc;
                }
            }
            st->game.custom_name[len] = '\0';
            st->hud_model.pc_name = st->game.custom_name[0] ? st->game.custom_name : "The Living One";
        }
        break;
    }
    case SDL_KEYDOWN: {
        if (st->game_mode && st->game.screen == ARC_GAME_CHAR_SELECT &&
            st->game.custom_mode && st->game.cc_row == 0) {
            SDL_Keycode sym = ev->key.keysym.sym;
            if (sym == SDLK_BACKSPACE) {
                size_t len = strlen(st->game.custom_name);
                if (len > 0u) {
                    st->game.custom_name[len - 1u] = '\0';
                    st->hud_model.pc_name = st->game.custom_name[0] ? st->game.custom_name : "The Living One";
                }
                break;
            }
            if (sym != SDLK_RETURN && sym != SDLK_KP_ENTER && sym != SDLK_ESCAPE &&
                sym != SDLK_UP && sym != SDLK_DOWN && sym != SDLK_LEFT &&
                sym != SDLK_RIGHT && sym != SDLK_TAB) {
                break;
            }
        }
        arc_input_event out[8];
        int n = arc_input_sdl_translate(&st->input_sdl, ev, t, out, 8);
        for (int i = 0; i < n; i++) {
            real_map_feed_event(st, &out[i]);
        }
        break;
    }
    default: {
        arc_input_event out[8];
        int n = arc_input_sdl_translate(&st->input_sdl, ev, t, out, 8);
        for (int i = 0; i < n; i++) {
            real_map_feed_event(st, &out[i]);
        }
        break;
    }
    }
}

static void real_map_shutdown(void *ctx)
{
    real_map_window_state *st = (real_map_window_state *)ctx;
    if (!st) return;
    for (int i = 0; i < ARC_COOP_LIVE_MAX_PADS; i++) {
        if (st->pad[i]) {
            SDL_GameControllerClose(st->pad[i]);
            st->pad[i] = NULL;
        }
        st->pad_id[i] = -1;
    }
}

static int real_map_art_stats(void *ctx, arc_cache_stats *out)
{
    real_map_window_state *st = (real_map_window_state *)ctx;
    if (!st || !st->rms_vfs.artres || !out) return -1;
    arc_artres_cache_stats(st->rms_vfs.artres, out);
    return 0;
}

static uint64_t g_replay_clock_ms;
static uint64_t replay_time_fn(void *user)
{
    (void)user;
    return g_replay_clock_ms;
}

static int run_game_input_script_replay(const char *data_dir, int map_index,
                                        int has_center, int center_tx, int center_ty,
                                        int no_objects, int coop,
                                        int frames_opt, int shot_frame_opt,
                                        const char *shot_path, int stats,
                                        int render_w, int render_h,
                                        const char *script_path,
                                        int hud_enabled, int compact_ui,
                                        const char *start_state,
                                        const char *save_dir)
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

    uint64_t derived_frames = ((uint64_t)script.max_t_ms + 15) / 16 + 1;
    if (derived_frames > 37500 || (frames_opt > 0 && (uint64_t)frames_opt > 37500)) {
        fprintf(stderr, "arcport: input script frame count exceeds cap\n");
        arc_input_script_free(&script);
        return 2;
    }
    int total_frames = frames_opt > 0 ? frames_opt : (int)derived_frames;
    if (total_frames < 1) total_frames = 1;
    int target_shot_frame = (shot_frame_opt > 0) ? shot_frame_opt : (total_frames - 1);
    if (target_shot_frame >= total_frames) total_frames = target_shot_frame + 1;

    char err[256];
    arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
    if (!v) {
        (void)err;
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

    static real_map_window_state st_rep;
    /* gate P2 fix: free the heap item world + proto cache BEFORE the struct
     * wipe — the memset would otherwise leak them on repeated runs. */
    game_items_world_free(&st_rep.game);
    memset(&st_rep, 0, sizeof st_rep);
    st_rep.coop = coop;
    st_rep.live = 1;
    st_rep.render_w = render_w;
    st_rep.render_h = render_h;
    st_rep.hud_enabled = hud_enabled;
    st_rep.game_mode = 1;
    st_rep.vfs_borrowed = v;

    arc_ui_hud_init(&st_rep.hud, render_w, render_h, compact_ui);
    memset(&st_rep.hud_model, 0, sizeof st_rep.hud_model);
    st_rep.hud_model.hp = 100;
    st_rep.hud_model.max_hp = 100;
    st_rep.hud_model.fatigue = 100;
    st_rep.hud_model.max_fatigue = 100;
    st_rep.hud_model.ap = 12;
    st_rep.hud_model.max_ap = 12;
    st_rep.hud_model.coop_active = coop;
    st_rep.hud_model.p2_hp = 80;
    st_rep.hud_model.p2_max_hp = 80;
    st_rep.hud_model.day = 1;
    st_rep.hud_model.hour = 8;
    st_rep.hud_model.minute = 30;

    if (arc_real_map_vfs_scene_open(&st_rep.rms_vfs, v, ml.entries[map_index].map_dir,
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

    st_rep.center_tx = st_rep.rms_vfs.rms.center_tx;
    st_rep.center_ty = st_rep.rms_vfs.rms.center_ty;

    if (coop || st_rep.game_mode) {
        st_rep.rms_vfs.rms.scene.draw_markers = 1;
        st_rep.rms_vfs.rms.scene.coop.p1x = st_rep.center_tx;
        st_rep.rms_vfs.rms.scene.coop.p1y = st_rep.center_ty;
        if (coop) {
            arc_coop_world w = arc_scene_coop_world(&st_rep.rms_vfs.rms.scene);
            arc_coop_join(&st_rep.rms_vfs.rms.scene.coop, 0, st_rep.center_tx, st_rep.center_ty, &w);
        }
    }

    game_session_init(&st_rep.game, v, &st_rep.rms_vfs,
                      &st_rep.hud, &st_rep.hud_model, start_state, save_dir, 0);
    st_rep.game.st_ref = &st_rep;   /* ARC-06: PC teleport window sync */

    arc_coop_live_init(&st_rep.live_in, ARC_COOP_STICK_DEADZONE);
    arc_input_sdl_init(&st_rep.input_sdl, render_w, render_h);
    arc_pad_roster_init(&st_rep.roster);
    arc_action_queue_init(&st_rep.act_q, st_rep.act_buf, 128);
    arc_bindings_defaults(&st_rep.bindings_p1);
    arc_bindings_defaults(&st_rep.bindings_p2);
    if (coop) {
        st_rep.bindings_p1.key[ARC_KEY_UP].type = ARC_ACT_NONE;
        st_rep.bindings_p1.key[ARC_KEY_DOWN].type = ARC_ACT_NONE;
        st_rep.bindings_p1.key[ARC_KEY_LEFT].type = ARC_ACT_NONE;
        st_rep.bindings_p1.key[ARC_KEY_RIGHT].type = ARC_ACT_NONE;

        st_rep.bindings_p2.key[ARC_KEY_W].type = ARC_ACT_NONE;
        st_rep.bindings_p2.key[ARC_KEY_S].type = ARC_ACT_NONE;
        st_rep.bindings_p2.key[ARC_KEY_A].type = ARC_ACT_NONE;
        st_rep.bindings_p2.key[ARC_KEY_D].type = ARC_ACT_NONE;
    }
    arc_mkb_init(&st_rep.mkb_p1, ARC_P1);
    arc_mkb_init(&st_rep.mkb_p2, ARC_P2);
    arc_touch_init(&st_rep.touch_p1, ARC_P1, render_w, render_h);
    arc_pad_init(&st_rep.pad_p1, ARC_P1, render_w, render_h);
    arc_pad_init(&st_rep.pad_p2, ARC_P2, render_w, render_h);
    st_rep.pad_p1.have_last = 1; st_rep.pad_p1.last_ms = 0;
    st_rep.pad_p2.have_last = 1; st_rep.pad_p2.last_ms = 0;
    arc_realmap_ctl_init(&st_rep.ctl, &st_rep.rms_vfs.rms.scene, coop,
                         st_rep.center_tx, st_rep.center_ty,
                         (arc_realmap_set_center_fn)arc_real_map_scene_set_center,
                         &st_rep.rms_vfs.rms);
    if (st_rep.game_mode) {
        arc_realmap_ctl_set_p1_walk(&st_rep.ctl, 1);
    }
    if (coop || st_rep.game_mode) {
        static arc_walk_win walk_win;
        static arc_astar_ctx astar_pool;
        static arc_ctl_walk_bundle walk_bundle;
        arc_main_ctl_attach_walk_astar(&st_rep.ctl, st_rep.rms_vfs.loader,
                              &walk_bundle, &walk_win, &astar_pool,
                              st_rep.center_tx, st_rep.center_ty);
        st_rep.rms_vfs.rms.adapter.walk_win = &walk_win;
    }

    g_replay_clock_ms = 0;
    arc_clock_init(&st_rep.clk, replay_time_fn, NULL, 16u);

    int ev_idx = 0;
    for (int f = 0; f < total_frames; f++) {
        uint32_t t_frame_end = (uint32_t)(f + 1) * 16u;
        while (ev_idx < script.count && script.events[ev_idx].t_ms < t_frame_end) {
            const arc_input_event *ev = &script.events[ev_idx++];
            real_map_feed_event(&st_rep, ev);
        }
        g_replay_clock_ms = (uint64_t)t_frame_end;
        real_map_advance_live(&st_rep);
    }
    arc_input_script_free(&script);

    size_t px = (size_t)render_w * (size_t)render_h;
    uint32_t *buf = (uint32_t *)malloc(px * sizeof(uint32_t));
    if (!buf) {
        game_session_free(&st_rep.game);
        arc_real_map_vfs_scene_close(&st_rep.rms_vfs);
        arc_vfs_close(v);
        return 1;
    }

    arc_surface surf;
    arc_surface_init(&surf, buf, render_w, render_h);
    real_map_compose(&st_rep, &surf, (uint64_t)total_frames);

    int rc = 0;
    if (shot_path) {
        if (arc_png_write_argb(shot_path, buf, render_w, render_h) != 0) {
            fprintf(stderr, "arcport: screenshot write failed (png write)\n");
            rc = 1;
        } else {
            int out_frame = shot_frame_opt > 0 ? shot_frame_opt : (frames_opt > 0 ? frames_opt : total_frames);
            printf("wrote screenshot (%dx%d, frame %d)\n", render_w, render_h, out_frame);
        }
    }
    free(buf);

    if (stats) {
        arc_scene_stats ss;
        arc_real_map_scene_get_stats(&st_rep.rms_vfs.rms, &ss);
        arc_realmap_stats rst;
        arc_realmap_ctl_get_stats(&st_rep.ctl, &rst);
        printf("[stats] map=on tiles_drawn=%llu tiles_culled=%llu fallback_draws=%llu "
               "objects_drawn=%llu objects_culled=%llu objects_skipped=%llu "
               "object_fallbacks=%llu p1_tile_steps=%llu p1_blocked_steps=%llu "
               "p2_tile_steps=%llu p2_blocked_steps=%llu "
               "clicks=%llu drags=%llu scrolls=%llu walk_restamps=%llu p1_slides=%llu p2_slides=%llu\n",
               (unsigned long long)ss.tile_sprites_drawn,
               (unsigned long long)ss.tiles_culled,
               (unsigned long long)ss.fallback_draws,
               (unsigned long long)ss.objects_drawn,
               (unsigned long long)ss.objects_culled,
               (unsigned long long)ss.objects_skipped,
               (unsigned long long)ss.object_fallbacks,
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
        int p1x = game_p1x(&st_rep);
        int p1y = game_p1y(&st_rep);
        int p2x = st_rep.rms_vfs.rms.scene.coop.p2x;
        int p2y = st_rep.rms_vfs.rms.scene.coop.p2y;
        printf("[game] screen=%d p1=%d,%d p2=%d,%d hp=%d/%d fat=%d/%d lvl=%d xp=%d gold=%d cp=%d "
               "inv=%zu overlay=%d story=%d dlg_replies=%zu world_map=%d options=%d eqw=%u "
               "name_len=%zu race_bg_len=%zu loc_len=%zu status_len=%zu "
               "fate=%d pend=%u\n",
               (int)st_rep.game.screen,
               p1x, p1y, p2x, p2y,
               st_rep.hud_model.hp, st_rep.hud_model.max_hp,
               st_rep.hud_model.fatigue, st_rep.hud_model.max_fatigue,
               st_rep.hud_model.pc_level, st_rep.hud_model.pc_xp,
               st_rep.hud_model.pc_gold, st_rep.hud_model.pc_char_points,
               st_rep.hud_model.inv_count,
               (int)st_rep.hud.layout.overlay_kind,
               (int)st_rep.hud.story_mode,
               st_rep.hud_model.reply_count,
               st_rep.hud_model.world_map_open,
               st_rep.hud_model.options_open,
               st_rep.game.eq_weapon_uid,
               st_rep.hud_model.pc_name ? strlen(st_rep.hud_model.pc_name) : (size_t)0,
               st_rep.hud_model.pc_race_bg ? strlen(st_rep.hud_model.pc_race_bg) : (size_t)0,
               st_rep.hud_model.location_name ? strlen(st_rep.hud_model.location_name) : (size_t)0,
               st_rep.hud_model.status_line ? strlen(st_rep.hud_model.status_line) : (size_t)0,
               /* ARC-28: counts only (LEGAL §6b) — fate pool + pending bitmask */
               st_rep.hud_model.fate_points,
               (unsigned)st_rep.hud_model.fate_pending);
        printf("[coop] p1_off=%d,%d p2_off=%d,%d p1_rot=%u p1_anim=%u:%u p2_rot=%u p2_anim=%u:%u "
               "p1_aim=%d:%d,%d p2_aim=%d:%d,%d p2_target=%d:%d,%d overlay_owner=%d coop_p2=%d los=%d\n",
               st_rep.rms_vfs.rms.scene.p1_off_x, st_rep.rms_vfs.rms.scene.p1_off_y,
               st_rep.rms_vfs.rms.scene.p2_off_x, st_rep.rms_vfs.rms.scene.p2_off_y,
               (unsigned)st_rep.rms_vfs.rms.p1_rot,
               (unsigned)st_rep.rms_vfs.rms.p1_anim, (unsigned)st_rep.rms_vfs.rms.p1_frame,
               (unsigned)st_rep.rms_vfs.rms.p2_rot,
               (unsigned)st_rep.rms_vfs.rms.p2_anim, (unsigned)st_rep.rms_vfs.rms.p2_frame,
               st_rep.p1_aim_seen, st_rep.pad_p1.cx, st_rep.pad_p1.cy,
               st_rep.p2_aim_seen, st_rep.pad_p2.cx, st_rep.pad_p2.cy,
               st_rep.ctl.p2_has_target, st_rep.ctl.p2_target_tx, st_rep.ctl.p2_target_ty,
               st_rep.hud.layout.overlay_owner,
               (int)st_rep.rms_vfs.rms.scene.coop.p2,
               arc_scene_los(&st_rep.rms_vfs.rms.scene));
        if (st_rep.hud.story_mode == ARC_HUD_STORY_DIALOGUE) {
            printf("[dlg] text_len=%zu\n",
                   st_rep.hud_model.npc_text ? strlen(st_rep.hud_model.npc_text) : (size_t)0);
            for (size_t ri = 0; ri < st_rep.hud_model.reply_count; ri++) {
                printf("[dlg_reply %zu] len=%zu\n", ri + 1u,
                       st_rep.hud_model.replies[ri] ? strlen(st_rep.hud_model.replies[ri]) : (size_t)0);
            }
        }
        for (size_t ii = 0; ii < st_rep.hud_model.inv_count; ii++) {
            printf("[inv %zu] len=%zu\n", ii,
                   st_rep.hud_model.inv_items[ii] ? strlen(st_rep.hud_model.inv_items[ii]) : (size_t)0);
        }
        for (size_t qi = 0; qi < 6; qi++) {
            if (st_rep.hud_model.quest_titles[qi]) {
                printf("[quest %zu] len=%zu\n", qi, strlen(st_rep.hud_model.quest_titles[qi]));
            }
        }
        /* Print nearby interactive .mob objects within 45 tiles of P1 */
        for (size_t mi = 0; mi < st_rep.rms_vfs.mob_count && mi < ARC_GAME_MAX_MOBS; mi++) {
            const arc_map_mob_meta *m = &st_rep.rms_vfs.mob_meta[mi];
            int dx = m->tx - p1x;
            int dy = m->ty - p1y;
            int adx = dx < 0 ? -dx : dx;
            int ady = dy < 0 ? -dy : dy;
            int dist = adx > ady ? adx : ady;
            if (dist <= 45) {
                char mname[64];
                copy_mob_name_str(&st_rep.game, m, mname, sizeof mname, "Object");
                /* ARC-28 (LEGAL §6b, ARC-27 policy): lengths only — the
                 * mob display name itself never appears in --stats. */
                printf("[mob %zu] pos=%d,%d dist=%d type=%u hp=%d looted=%u dlg=%d proto=%d name_id=%d aid=0x%08x flags=0x%x name_len=%zu\n",
                       mi, m->tx, m->ty, dist, (unsigned)m->object_type,
                       (int)st_rep.game.mob_hp[mi], (unsigned)st_rep.game.mob_looted[mi],
                       m->dialog_script_id, (int)m->proto_num, (int)m->name_id,
                       (unsigned)m->art_id, (unsigned)m->object_flags, strlen(mname));
            }
        }
    }

    game_session_free(&st_rep.game);
    arc_real_map_vfs_scene_close(&st_rep.rms_vfs);
    arc_vfs_close(v);
    return rc;
}
#endif

int main(int argc, char **argv)
{
    const char *trace_path = NULL;
    const char *shot_path = NULL;
    const char *present_trace = NULL;
    int present_delay_ms = 0;
    int render_w = ARC_RENDER_W, render_h = ARC_RENDER_H;
    int frames = 0;      /* demo/present frame count */
    int shot_frame = 0;
    int want_window = 0, fullscreen = 0, vsync = 1, stats = 0, coop = 0, no_coop = 0;
    const char *stats_csv = NULL;
    int art_demo = 0;
    int map_demo = 0;
    int hud_enabled = 0;
    int compact_ui = 0;
    int game_mode = 0;
    const char *start_state = NULL;
    const char *data_dir = NULL;
    const char *save_dir = NULL;
    int map_index = -1;
    int has_map_index = 0;
    int has_center = 0;
    int center_tx = -1, center_ty = -1;
    int no_objects = 0;
    int no_smooth_cam = 0;
    int no_gpu_scene = 0;
    int gfx_quality = -1, gfx_crt = 0;
    int cli_time_h = -1, cli_time_m = 0, cli_weather = -1;
    size_t art_budget = 0; /* bytes; 0 => ARC_CACHE_DEFAULT_BUDGET (96 MB, D-034) */
    int renderer = 0; /* enum arc_renderer_mode: auto */
    const char *renderer_name = NULL;
    const char *play_mp3 = NULL;
    const char *play_bik = NULL;
    const char *audio_dump = NULL;
    int audio_rate = 44100;
    const char *input_script_path = NULL;

    for (int i = 1; i < argc; i++) {
        const char *v;
        int next;
        if (strcmp(argv[i], "--version") == 0) {
            printf("arcport %s\n%s\n", arcport_version(), arcport_disclaimer());
            return 0;
        } else if (strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        } else if ((v = opt_value(argc, argv, i, "--trace", &next)) != NULL) {
            trace_path = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--present-trace", &next)) != NULL) {
            present_trace = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--present-delay-ms", &next)) != NULL) {
            if (parse_int(v, &present_delay_ms) != 0 || present_delay_ms < 0 ||
                present_delay_ms > 1000) {
                fprintf(stderr, "arcport: bad value for --present-delay-ms\n");
                usage(stderr); return 2;
            }
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--screenshot-internal", &next)) != NULL) {
            shot_path = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--frames", &next)) != NULL) {
            if (parse_int(v, &frames) != 0 || frames <= 0) {
                fprintf(stderr, "arcport: bad value for --frames\n");
                usage(stderr); return 2;
            }
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--frame", &next)) != NULL) {
            if (parse_int(v, &shot_frame) != 0 || shot_frame < 0) {
                fprintf(stderr, "arcport: bad value for --frame (need >= 0)\n");
                usage(stderr); return 2;
            }
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--widescreen", &next)) != NULL) {
            int ws;
            if (parse_int(v, &ws) != 0 || (ws != 0 && ws != 1)) {
                fprintf(stderr, "arcport: bad value for --widescreen (expected 0 or 1)\n");
                usage(stderr); return 2;
            }
            if (ws == 0) render_w = ARC_RENDER_W_NARROW;
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--renderer", &next)) != NULL) {
            renderer_name = v;
            renderer = arc_main_parse_renderer(renderer_name);
            if (renderer < 0) {
                fprintf(stderr, "arcport: bad value for --renderer "
                                "(expected auto, gles2, software or gpu)\n");
                usage(stderr); return 2;
            }
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--gfx", &next)) != NULL) {
            gfx_quality = arc_main_parse_gfx_quality(v);
            if (gfx_quality == -2) { usage(stderr); return 2; }
            i += next;
        } else if (strcmp(argv[i], "--crt") == 0) {
            gfx_crt = 1;
        } else if ((v = opt_value(argc, argv, i, "--time", &next)) != NULL) {
            if (arc_main_parse_time_hhmm(v, &cli_time_h, &cli_time_m) != 0) { usage(stderr); return 2; }
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--weather", &next)) != NULL) {
            cli_weather = arc_main_parse_weather(v);
            if (cli_weather < 0) { usage(stderr); return 2; }
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--stats-csv", &next)) != NULL) {
            stats_csv = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--play-mp3", &next)) != NULL) {
            play_mp3 = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--play-bik", &next)) != NULL) {
            play_bik = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--audio-dump", &next)) != NULL) {
            audio_dump = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--audio-rate", &next)) != NULL) {
            if (parse_int(v, &audio_rate) != 0 || (audio_rate != 22050 && audio_rate != 44100)) {
                fprintf(stderr, "arcport: bad value for --audio-rate "
                                "(expected 22050 or 44100)\n");
                usage(stderr); return 2;
            }
            i += next;
        } else if (strcmp(argv[i], "--window") == 0) {
            want_window = 1;
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            fullscreen = 1;
        } else if (strcmp(argv[i], "--no-vsync") == 0) {
            vsync = 0;
        } else if (strcmp(argv[i], "--no-smooth-cam") == 0) {
            no_smooth_cam = 1;
        } else if (strcmp(argv[i], "--no-gpu-scene") == 0) {
            no_gpu_scene = 1;
        } else if (strcmp(argv[i], "--coop") == 0) {
            coop = 1;
            no_coop = 0;
        } else if (strcmp(argv[i], "--no-coop") == 0) {
            coop = 0;
            no_coop = 1;
        } else if (strcmp(argv[i], "--hud") == 0) {
            hud_enabled = 1;
        } else if (strcmp(argv[i], "--compact-ui") == 0) {
            compact_ui = 1;
            hud_enabled = 1;
        } else if (strcmp(argv[i], "--game") == 0) {
            game_mode = 1;
            hud_enabled = 1;
        } else if ((v = opt_value(argc, argv, i, "--start-state", &next)) != NULL) {
            start_state = v;
            game_mode = 1;
            hud_enabled = 1;
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--data", &next)) != NULL) {
            data_dir = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--save-dir", &next)) != NULL) {
            save_dir = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--input-script", &next)) != NULL) {
            input_script_path = v; i += next;
        } else if ((v = opt_value(argc, argv, i, "--map-index", &next)) != NULL) {
            has_map_index = 1;
            if (parse_int(v, &map_index) != 0 || map_index < 0) {
                fprintf(stderr, "arcport: bad value for --map-index (need >= 0)\n");
                usage(stderr); return 2;
            }
            i += next;
        } else if ((v = opt_value(argc, argv, i, "--center", &next)) != NULL) {
            if (parse_center(v, &center_tx, &center_ty) != 0) {
                fprintf(stderr, "arcport: bad value for --center (expected tx,ty)\n");
                usage(stderr); return 2;
            }
            has_center = 1;
            i += next;
        } else if (strcmp(argv[i], "--no-objects") == 0) {
            no_objects = 1;
        } else if (strcmp(argv[i], "--art-demo") == 0) {
            art_demo = 1;
        } else if (strcmp(argv[i], "--map-demo") == 0) {
            map_demo = 1;
        } else if ((v = opt_value(argc, argv, i, "--art-budget", &next)) != NULL) {
            int mb;
            if (parse_int(v, &mb) != 0 || mb < 1 || mb > 4096) {
                fprintf(stderr, "arcport: bad value for --art-budget "
                                "(expected 1..4096 MiB)\n");
                usage(stderr); return 2;
            }
            art_budget = (size_t)mb * 1024u * 1024u;
            i += next;
        } else if (strcmp(argv[i], "--stats") == 0) {
            stats = 1;
        } else {
            fprintf(stderr, "arcport: unknown option (see usage below)\n");
            usage(stderr);
            return 2;
        }
    }

    if (data_dir && want_window && frames == 0 && !has_map_index && !has_center && !input_script_path && !play_bik && !play_mp3) {
        game_mode = 1;
        hud_enabled = 1;
    }
    if (game_mode && data_dir && !art_demo && !map_demo) {
        if (!no_coop) coop = 1;
        hud_enabled = 1;
    }

    if (input_script_path && !data_dir) {
        fprintf(stderr, "arcport: --input-script requires --data\n");
        return 2;
    }
    if (input_script_path && present_trace) {
        fprintf(stderr, "arcport: --input-script cannot be combined with --present-trace\n");
        return 2;
    }
    if (input_script_path && stats_csv) {
        fprintf(stderr, "arcport: --input-script cannot be combined with --stats-csv\n");
        return 2;
    }
    if (input_script_path && want_window) {
        fprintf(stderr, "arcport: --input-script cannot be combined with --window\n");
        return 2;
    }
    if (input_script_path && play_mp3) {
        fprintf(stderr, "arcport: --input-script cannot be combined with --play-mp3\n");
        return 2;
    }

    /* --present-trace records the present loop; refuse it alongside an output
     * mode that returns first, so the CSV is never silently skipped (CR #14). */
    if (present_trace && (trace_path || shot_path)) {
        fprintf(stderr, "arcport: --present-trace cannot be combined with "
                        "--trace or --screenshot-internal\n");
        return 2;
    }
    if (present_trace && !(want_window || frames > 0)) {
        fprintf(stderr, "arcport: --present-trace needs --frames N or --window "
                        "(it records the real present loop)\n");
        return 2;
    }
    /* --stats-csv measures the present loop, so it needs a run mode that enters
     * it (not --trace/--screenshot-internal which return first). */
    if (play_bik && (input_script_path || play_mp3 || audio_dump || stats_csv ||
                     trace_path || art_demo || map_demo || coop)) {
        fprintf(stderr, "arcport: --play-bik cannot be combined with --input-script, "
                        "--play-mp3, --audio-dump, --stats-csv, --trace, demos, or --coop\n");
        return 2;
    }

    if (stats_csv && (trace_path || shot_path || play_mp3 || audio_dump)) {
        fprintf(stderr, "arcport: --stats-csv cannot be combined with "
                        "--trace, --screenshot-internal, --play-mp3 or --audio-dump\n");
        return 2;
    }
    if (stats_csv && !(want_window || frames > 0)) {
        fprintf(stderr, "arcport: --stats-csv needs --frames N or --window "
                        "(it measures the present loop)\n");
        return 2;
    }
    /* --coop, --art-demo and --map-demo all drive the present-loop compositor. */
    if ((coop + art_demo + map_demo) > 1) {
        fprintf(stderr, "arcport: --coop, --art-demo and --map-demo cannot be combined\n");
        return 2;
    }
    if (data_dir && (art_demo || map_demo)) {
        fprintf(stderr, "arcport: --data cannot be combined with --art-demo or --map-demo\n");
        return 2;
    }
    if (data_dir && trace_path) {
        fprintf(stderr, "arcport: --trace cannot be combined with --data\n");
        return 2;
    }
#if !ARCPORT_HAVE_SDL
    (void)no_smooth_cam;
    (void)no_gpu_scene;
    (void)gfx_crt;
    (void)cli_time_h; (void)cli_time_m; (void)cli_weather;
    (void)gfx_quality;
#endif
    if (!data_dir && (has_map_index || has_center || no_objects)) {
        fprintf(stderr, "arcport: --map-index, --center, and --no-objects require --data\n");
        return 2;
    }
    if (data_dir && map_index < 0) {
        map_index = 0;
    }
    if (game_mode && data_dir && !has_center && map_index == 0) {
        has_center = 1;
        center_tx  = 92958;
        center_ty  = 82592;
    }

    if (input_script_path) {
#if ARCPORT_HAVE_SDL
        if (game_mode) {
            return run_game_input_script_replay(data_dir, map_index, has_center, center_tx, center_ty,
                                                no_objects, coop, frames, shot_frame, shot_path, stats,
                                                render_w, render_h, input_script_path,
                                                hud_enabled, compact_ui, start_state, save_dir);
        }
#endif
        return arc_main_run_input_script_replay(data_dir, map_index, has_center, center_tx, center_ty,
                                       no_objects, coop, frames, shot_frame, shot_path, stats,
                                       render_w, render_h, input_script_path,
                                       hud_enabled, compact_ui);
    }

    if (trace_path) {
        int rc = coop ? arc_coop_demo_trace(trace_path, frames, render_w, render_h)
                      : arc_demo_run(trace_path, frames > 0 ? frames : 30,
                                     render_w, render_h);
        if (rc != 0) {
            fprintf(stderr, "arcport: trace write failed\n");
            return 1;
        }
        return 0;
    }

    if (play_bik) {
        uint8_t *braw = NULL;
        size_t blen = 0u;
        if (arc_main_read_bik_bytes(play_bik, data_dir, &braw, &blen) != 0) {
            return 1;
        }
        arc_bik *bik = NULL;
        int brc = arc_bik_open(braw, blen, &bik);
        if (brc != ARC_FMT_OK) {
            free(braw);
            fprintf(stderr, "arcport: invalid BIK input: %s\n",
                    arc_fmt_strerror(brc));
            return 1;
        }
        arc_bik_info bi;
        (void)arc_bik_get_info(bik, &bi);
        printf("[bik] fourcc=%s size=%ux%u frames=%u fps=%u/%u audio_tracks=%u\n",
               bi.fourcc, bi.width, bi.height,
               bi.frame_count, bi.fps_num, bi.fps_den, bi.audio_track_count);

        if (shot_path) {
            free(braw);
            size_t px = (size_t)render_w * (size_t)render_h;
            uint32_t *buf = malloc(px * sizeof(uint32_t));
            if (!buf) { arc_bik_free(bik); return 1; }
            uint32_t fi = ((uint32_t)shot_frame < bi.frame_count)
                        ? (uint32_t)shot_frame : (bi.frame_count - 1u);
            if (arc_bik_render_frame_argb(bik, fi, buf, render_w, render_h, render_w) != ARC_FMT_OK ||
                arc_png_write_argb(shot_path, buf, render_w, render_h) != 0) {
                fprintf(stderr, "arcport: BIK screenshot failed (render or png write)\n");
                free(buf);
                arc_bik_free(bik);
                return 1;
            }
            free(buf);
            arc_bik_free(bik);
            printf("wrote screenshot (%dx%d, bik frame %u)\n", render_w, render_h, fi);
            return 0;
        }
#if ARCPORT_HAVE_SDL
        int rc = arc_main_run_bik_play_sdl(braw, blen, bik, &bi, render_w, render_h,
                                          frames, fullscreen, vsync, stats,
                                          stats_csv, renderer_name, present_trace,
                                          present_delay_ms);
        free(braw);
        arc_bik_free(bik);
        return rc;
#else
        free(braw);
        arc_bik_free(bik);
        fprintf(stderr, "arcport: built without SDL2; live BIK playback unavailable.\n"
                        "Use --screenshot-internal FILE.png for a headless frame render.\n");
        return 3;
#endif
    }

    if (shot_path) {
        size_t px = (size_t)render_w * render_h;
        uint32_t *buf = malloc(px * sizeof(uint32_t));
        if (!buf) return 1;
        /* Compose the same frame the present backend shows (shared path) so the
         * screenshot is a faithful parity capture, not a different scene. The
         * co-op demo composes through its own surface; otherwise the default
         * compositor scene. */
        if (data_dir) {
            char err[256];
            arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
            if (!v) {
                fprintf(stderr, "arcport: failed to open data directory\n");
                free(buf);
                return 1;
            }
            arc_map_vfs_list ml;
            if (arc_map_vfs_list_maps(v, &ml) != 0) {
                fprintf(stderr, "arcport: failed to collect maps\n");
                arc_vfs_close(v);
                free(buf);
                return 1;
            }
            if ((size_t)map_index >= ml.count) {
                fprintf(stderr, "arcport: map-index %d out of range (total maps: %zu)\n",
                        map_index, ml.count);
                arc_map_vfs_list_free(&ml);
                arc_vfs_close(v);
                free(buf);
                return 1;
            }
            arc_real_map_vfs_scene rms_vfs;
            if (arc_real_map_vfs_scene_open(&rms_vfs, v, ml.entries[map_index].map_dir,
                                            render_w, render_h,
                                            has_center, center_tx, center_ty,
                                            !no_objects) != 0) {
                fprintf(stderr, "arcport: failed to open map index %d\n", map_index);
                arc_map_vfs_list_free(&ml);
                arc_vfs_close(v);
                free(buf);
                return 1;
            }
            arc_map_vfs_list_free(&ml);

            if (coop || game_mode) {
                rms_vfs.rms.scene.draw_markers = 1;
                rms_vfs.rms.scene.coop.p1x = rms_vfs.rms.center_tx;
                rms_vfs.rms.scene.coop.p1y = rms_vfs.rms.center_ty;
                if (coop) {
                    arc_coop_world w = arc_scene_coop_world(&rms_vfs.rms.scene);
                    arc_coop_join(&rms_vfs.rms.scene.coop, 0, rms_vfs.rms.center_tx, rms_vfs.rms.center_ty, &w);
                }
            }

            arc_surface surf;
            arc_surface_init(&surf, buf, render_w, render_h);

            if (game_mode) {
                arc_ui_hud hud;
                arc_ui_hud_init(&hud, render_w, render_h, compact_ui);
                arc_ui_hud_model model;
                memset(&model, 0, sizeof model);
                model.coop_active = coop;
                model.p2_hp = 80;
                model.p2_max_hp = 80;
                model.day = 1;
                model.hour = 8;
                model.minute = 30;

                static arc_game_session gs_shot;
                game_session_init(&gs_shot, v, &rms_vfs, &hud, &model, start_state, save_dir, 0);
                if (gs_shot.screen != ARC_GAME_INGAME) {
                    game_render_frontend(&gs_shot, &hud, &model, &surf);
                } else {
                    if (arc_real_map_scene_render(&rms_vfs.rms, &surf) != 0) {
                        fprintf(stderr, "arcport: render failed\n");
                        game_session_free(&gs_shot);
                        arc_real_map_vfs_scene_close(&rms_vfs);
                        arc_vfs_close(v);
                        free(buf);
                        return 1;
                    }
                    game_sync_hud_item_art(&gs_shot, &model);
                    arc_ui_hud_render(&hud, &surf, &model);
                }
                game_session_free(&gs_shot);
                hud_enabled = 0; /* already rendered above */
            } else {
                int rc = arc_real_map_scene_render(&rms_vfs.rms, &surf);
                if (rc != 0) {
                    fprintf(stderr, "arcport: render failed\n");
                    arc_real_map_vfs_scene_close(&rms_vfs);
                    arc_vfs_close(v);
                    free(buf);
                    return 1;
                }
            }
            if (stats) {
                arc_scene_stats st;
                arc_real_map_scene_get_stats(&rms_vfs.rms, &st);
                printf("[stats] map=on tiles_drawn=%llu tiles_culled=%llu fallback_draws=%llu "
                       "objects_drawn=%llu objects_culled=%llu objects_skipped=%llu "
                       "object_fallbacks=%llu p1_tile_steps=0 p1_blocked_steps=0 "
                       "p2_tile_steps=0 p2_blocked_steps=0 "
                       "clicks=0 drags=0 scrolls=0 walk_restamps=0 "
                       "p1_slides=0 p2_slides=0\n",
                       (unsigned long long)st.tile_sprites_drawn,
                       (unsigned long long)st.tiles_culled,
                       (unsigned long long)st.fallback_draws,
                       (unsigned long long)st.objects_drawn,
                       (unsigned long long)st.objects_culled,
                       (unsigned long long)st.objects_skipped,
                       (unsigned long long)st.object_fallbacks);
            }
            arc_real_map_vfs_scene_close(&rms_vfs);
            arc_vfs_close(v);
        } else if (coop) {
            arc_coop_demo *d = arc_coop_demo_create(render_w, render_h);
            if (!d) { free(buf); return 1; }
            arc_surface s;
            arc_surface_init(&s, buf, render_w, render_h);
            arc_coop_demo_compose(d, &s, (uint64_t)shot_frame);
            arc_coop_demo_destroy(d);
        } else if (map_demo) {
            arc_map_demo *md = arc_map_demo_create(render_w, render_h, art_budget);
            if (!md) { free(buf); return 1; }
            arc_surface s;
            arc_surface_init(&s, buf, render_w, render_h);
            arc_map_demo_compose(md, &s, (uint64_t)shot_frame);
            if (stats) {
                arc_map_demo_print_stats(md, stdout);
            }
            arc_map_demo_destroy(md);
        } else {
            arc_compose_render(buf, render_w, render_h, shot_frame);
        }
        if (hud_enabled) {
            arc_ui_hud hud;
            arc_ui_hud_init(&hud, render_w, render_h, compact_ui);
            arc_ui_hud_model model;
            memset(&model, 0, sizeof model);
            model.hp = 100;
            model.max_hp = 100;
            model.fatigue = 100;
            model.max_fatigue = 100;
            model.ap = 12;
            model.max_ap = 12;
            model.coop_active = coop;
            model.p2_hp = 80;
            model.p2_max_hp = 80;
            model.day = 1;
            model.hour = 8;
            model.minute = 30;
            arc_surface s_hud;
            arc_surface_init(&s_hud, buf, render_w, render_h);
            arc_ui_hud_render(&hud, &s_hud, &model);
        }
        int rc = arc_png_write_argb(shot_path, buf, render_w, render_h);
        free(buf);
        if (rc != 0) {
            fprintf(stderr, "arcport: screenshot write failed (png write)\n");
            return 1;
        }
        printf("wrote screenshot (%dx%d, frame %d)\n", render_w, render_h, shot_frame);
        return 0;
    }

    if (audio_dump && !play_mp3) {
        fprintf(stderr, "arcport: --audio-dump needs an input (--play-mp3 FILE)\n");
        usage(stderr);
        return 2;
    }

    if (play_mp3) {
        if (audio_dump)                      /* offline render (headless OK) */
            return arc_main_run_audio_dump(play_mp3, audio_dump, audio_rate);
#if ARCPORT_HAVE_SDL
        arc_plat_opts wo = {
            .render_w = render_w, .render_h = render_h,
            .win_w = 0, .win_h = 0,
            .frames = frames, .fullscreen = fullscreen,
            .vsync = vsync, .stats = stats, .renderer = renderer,
        };
        return arc_main_run_audio_play(play_mp3, audio_rate, want_window, &wo);
#else
        fprintf(stderr, "arcport: built without SDL2; live playback unavailable.\n"
                        "Use --audio-dump FILE.wav for a headless render.\n");
        return 3;
#endif
    }

    if (want_window || frames > 0) {
#if ARCPORT_HAVE_SDL
        if (data_dir) {
            char err[256];
            arc_vfs *v = arc_vfs_open(data_dir, err, sizeof err);
            if (!v) {
                fprintf(stderr, "arcport: failed to open data directory\n");
                return 1;
            }
            arc_map_vfs_list ml;
            if (arc_map_vfs_list_maps(v, &ml) != 0) {
                fprintf(stderr, "arcport: failed to collect maps\n");
                arc_vfs_close(v);
                return 1;
            }
            if ((size_t)map_index >= ml.count) {
                fprintf(stderr, "arcport: map-index %d out of range (total maps: %zu)\n",
                        map_index, ml.count);
                arc_map_vfs_list_free(&ml);
                arc_vfs_close(v);
                return 1;
            }
            static real_map_window_state st_win;
            /* gate P2 fix: free the previous run's item world + proto cache
             * before wiping the static session struct (leak on re-entry). */
            arc_scene_ground_cache_destroy(&st_win.ground_cache);
            game_items_world_free(&st_win.game);
            if (st_win.gpu_inited || st_win.hud_gpu_px) real_map_gpu_shutdown(&st_win);
            memset(&st_win, 0, sizeof st_win);
            st_win.coop = coop;
            st_win.coop_disabled = no_coop;
            st_win.live = (want_window && frames == 0);
            st_win.gfx_quality = gfx_quality >= 0 ? gfx_quality :
                st_win.live && game_mode ? arc_main_default_live_gfx_quality() : 0;
            st_win.gfx_crt = gfx_crt;
            st_win.smooth_cam_enabled = !no_smooth_cam;
            st_win.render_w = render_w;
            st_win.render_h = render_h;
            st_win.hud_enabled = hud_enabled;
            st_win.game_mode = game_mode;
            st_win.vfs_borrowed = v;
            if (hud_enabled) {
                arc_ui_hud_init(&st_win.hud, render_w, render_h, compact_ui);
                memset(&st_win.hud_model, 0, sizeof st_win.hud_model);
                st_win.hud_model.hp = 100;
                st_win.hud_model.max_hp = 100;
                st_win.hud_model.fatigue = 100;
                st_win.hud_model.max_fatigue = 100;
                st_win.hud_model.ap = 12;
                st_win.hud_model.max_ap = 12;
                st_win.hud_model.coop_active = coop;
                st_win.hud_model.p2_hp = 80;
                st_win.hud_model.p2_max_hp = 80;
                st_win.hud_model.day = 1;
                st_win.hud_model.hour = 8;
                st_win.hud_model.minute = 30;
                st_win.hud_model.opt_gfx_quality = st_win.gfx_quality;
                st_win.hud_model.opt_crt = gfx_crt;
            }

            arc_map_source inner_src = {0};
            arc_prefetch *pf = NULL;
            if (frames == 0) {
                inner_src = arc_map_source_vfs(v);
                if (inner_src.read) { pf = arc_prefetch_new(inner_src, ARC_PREFETCH_DEFAULT_BUDGET); }
            }
            int open_rc;
            if (pf) {
                arc_map_source pf_src = arc_prefetch_source(pf);
                open_rc = arc_real_map_vfs_scene_open_ex(&st_win.rms_vfs, v,
                            ml.entries[map_index].map_dir, render_w, render_h,
                            has_center, center_tx, center_ty, !no_objects, &pf_src);
            } else {
                open_rc = arc_real_map_vfs_scene_open(&st_win.rms_vfs, v,
                            ml.entries[map_index].map_dir, render_w, render_h,
                            has_center, center_tx, center_ty, !no_objects);
            }
            if (open_rc != 0) {
                fprintf(stderr, "arcport: failed to open map index %d\n", map_index);
                arc_map_vfs_list_free(&ml);
                if (pf) { arc_prefetch_free(pf); }
                if (inner_src.read) { arc_map_source_vfs_free(&inner_src); }
                arc_vfs_close(v);
                return 1;
            }
            arc_map_vfs_list_free(&ml);
            st_win.rms_vfs.rms.scene.ground_cache = &st_win.ground_cache;

            st_win.center_tx = st_win.rms_vfs.rms.center_tx;
            st_win.center_ty = st_win.rms_vfs.rms.center_ty;

            if (coop || game_mode) {
                st_win.rms_vfs.rms.scene.draw_markers = 1;
                st_win.rms_vfs.rms.scene.coop.p1x = st_win.center_tx;
                st_win.rms_vfs.rms.scene.coop.p1y = st_win.center_ty;
                if (coop) {
                    arc_coop_world w = arc_scene_coop_world(&st_win.rms_vfs.rms.scene);
                    arc_coop_join(&st_win.rms_vfs.rms.scene.coop, 0, st_win.center_tx, st_win.center_ty, &w);
                }
            }

            if (game_mode) {
                game_session_init(&st_win.game, v, &st_win.rms_vfs,
                                  &st_win.hud, &st_win.hud_model, start_state, save_dir, st_win.live);
                if (cli_time_h >= 0) {
                    st_win.hud_model.hour = cli_time_h;
                    st_win.hud_model.minute = cli_time_m;
                }
                if (cli_weather >= 0) arc_weather_set(&st_win.game.weather, (arc_weather_kind)cli_weather);
                if (cli_time_h >= 0 || cli_weather >= 0)
                    game_sync_scene_roofs_and_lighting(&st_win.game, &st_win.rms_vfs, &st_win.hud_model);
                st_win.game.st_ref = &st_win;   /* ARC-06: PC teleport sync */
            }

            if (st_win.live) {
                arc_coop_live_init(&st_win.live_in, ARC_COOP_STICK_DEADZONE);
                arc_input_sdl_init(&st_win.input_sdl, render_w, render_h);
                arc_pad_roster_init(&st_win.roster);
                arc_action_queue_init(&st_win.act_q, st_win.act_buf, 128);
                arc_bindings_defaults(&st_win.bindings_p1);
                arc_bindings_defaults(&st_win.bindings_p2);
                if (coop) {
                    st_win.bindings_p1.key[ARC_KEY_UP].type = ARC_ACT_NONE;
                    st_win.bindings_p1.key[ARC_KEY_DOWN].type = ARC_ACT_NONE;
                    st_win.bindings_p1.key[ARC_KEY_LEFT].type = ARC_ACT_NONE;
                    st_win.bindings_p1.key[ARC_KEY_RIGHT].type = ARC_ACT_NONE;

                    st_win.bindings_p2.key[ARC_KEY_W].type = ARC_ACT_NONE;
                    st_win.bindings_p2.key[ARC_KEY_S].type = ARC_ACT_NONE;
                    st_win.bindings_p2.key[ARC_KEY_A].type = ARC_ACT_NONE;
                    st_win.bindings_p2.key[ARC_KEY_D].type = ARC_ACT_NONE;
                }
                arc_mkb_init(&st_win.mkb_p1, ARC_P1);
                arc_mkb_init(&st_win.mkb_p2, ARC_P2);
                arc_touch_init(&st_win.touch_p1, ARC_P1, render_w, render_h);
                arc_pad_init(&st_win.pad_p1, ARC_P1, render_w, render_h);
                arc_pad_init(&st_win.pad_p2, ARC_P2, render_w, render_h);
                st_win.pad_p1.have_last = 1; st_win.pad_p1.last_ms = 0;
                st_win.pad_p2.have_last = 1; st_win.pad_p2.last_ms = 0;
                arc_realmap_ctl_init(&st_win.ctl, &st_win.rms_vfs.rms.scene, coop,
                                     st_win.center_tx, st_win.center_ty,
                                     (arc_realmap_set_center_fn)arc_real_map_scene_set_center,
                                     &st_win.rms_vfs.rms);
                if (game_mode) {
                    arc_realmap_ctl_set_p1_walk(&st_win.ctl, 1);
                }
                if (coop || game_mode) {
                    static arc_walk_win walk_win;
                    static arc_astar_ctx astar_pool;
                    static arc_ctl_walk_bundle walk_bundle;
                    arc_main_ctl_attach_walk_astar(&st_win.ctl, st_win.rms_vfs.loader,
                                          &walk_bundle, &walk_win, &astar_pool,
                                          st_win.center_tx, st_win.center_ty);
                    if (game_mode) {
                        st_win.rms_vfs.rms.adapter.walk_win = &walk_win;
                    }
                }
                for (int p = 0; p < ARC_COOP_LIVE_MAX_PADS; p++) {
                    st_win.pad[p] = NULL;
                    st_win.pad_id[p] = -1;
                }
                real_map_sync_roster(&st_win, 0);
                arc_clock_init(&st_win.clk, arc_time_monotonic_ms, NULL, ARC_LOGIC_TICK_MS);
                st_win.game.live_smooth_time = st_win.clk.source == arc_time_monotonic_ms;
            }

            arc_plat_opts o = {
                .render_w = render_w, .render_h = render_h,
                .win_w = 0, .win_h = 0,
                .frames = frames, .fullscreen = fullscreen,
                .vsync = vsync, .stats = stats, .stats_csv = stats_csv,
                .renderer = renderer,
                .esc_no_quit = game_mode,
                .compose = real_map_compose,
                .compose_ctx = &st_win,
                .gpu_render = !no_gpu_scene ? real_map_gpu_render : NULL,
                .gpu_ctx = !no_gpu_scene ? &st_win : NULL,
                .gpu_shutdown = !no_gpu_scene ? real_map_gpu_shutdown : NULL,
                .present_trace = present_trace, .present_delay_ms = present_delay_ms,
                .on_event = st_win.live ? real_map_event : NULL,
                .event_ctx = st_win.live ? &st_win : NULL,
                .on_shutdown = st_win.live ? real_map_shutdown : NULL,
                .art_stats = real_map_art_stats,
                .art_stats_ctx = &st_win,
            };
            int rc = arc_plat_run(&o);
            if (stats && st_win.gpu_stats_saved.frames > 0) {
                const arc_gpu_stats *gs = &st_win.gpu_stats_saved;
                printf("[stats] gpu=on frames=%llu ground_hits=%llu ground_rebuilds=%llu "
                       "tex_hits=%llu tex_misses=%llu tex_evictions=%llu "
                       "light_passes=%llu hud_uploads=%llu\n",
                       (unsigned long long)gs->frames,
                       (unsigned long long)gs->ground_cache_hits,
                       (unsigned long long)gs->ground_cache_rebuilds,
                       (unsigned long long)gs->tex_hits,
                       (unsigned long long)gs->tex_misses,
                       (unsigned long long)gs->tex_evictions,
                       (unsigned long long)gs->light_passes,
                       (unsigned long long)gs->hud_uploads);
            }
            if (stats) {
                arc_scene_stats ss;
                arc_real_map_scene_get_stats(&st_win.rms_vfs.rms, &ss);
                arc_realmap_stats rst;
                arc_realmap_ctl_get_stats(&st_win.ctl, &rst);
                printf("[stats] map=on tiles_drawn=%llu tiles_culled=%llu fallback_draws=%llu "
                       "objects_drawn=%llu objects_culled=%llu objects_skipped=%llu "
                       "object_fallbacks=%llu p1_tile_steps=%llu p1_blocked_steps=%llu "
                       "p2_tile_steps=%llu p2_blocked_steps=%llu "
                       "clicks=%llu drags=%llu scrolls=%llu walk_restamps=%llu p1_slides=%llu p2_slides=%llu\n",
                       (unsigned long long)ss.tile_sprites_drawn,
                       (unsigned long long)ss.tiles_culled,
                       (unsigned long long)ss.fallback_draws,
                       (unsigned long long)ss.objects_drawn,
                       (unsigned long long)ss.objects_culled,
                       (unsigned long long)ss.objects_skipped,
                       (unsigned long long)ss.object_fallbacks,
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
            if (game_mode) {
                game_session_free(&st_win.game);
            }
            arc_real_map_vfs_scene_close(&st_win.rms_vfs);
            arc_scene_ground_cache_destroy(&st_win.ground_cache);
            if (pf) { arc_prefetch_free(pf); }
            if (inner_src.read) { arc_map_source_vfs_free(&inner_src); }
            arc_vfs_close(v);
            return rc;
        }

        arc_coop_demo *d = NULL;
        arc_art_demo *ad = NULL;
        arc_map_demo *md = NULL;
        /* Live mode = the interactive window (real pads, wall-clock sim). A
         * headless --frames run (SDL dummy driver, no pads) stays on the fixed
         * frame-indexed demo so it is deterministic (B-056: scripted + --trace
         * stay byte-identical). */
        int live = coop && want_window && frames == 0;
        arc_coop_live_sdl glue;
        if (art_demo) {
            ad = arc_art_demo_create(render_w, render_h, art_budget);
            if (!ad) { fprintf(stderr, "arcport: art demo init failed\n"); return 1; }
        }
        if (map_demo) {
            md = arc_map_demo_create(render_w, render_h, art_budget);
            if (!md) { fprintf(stderr, "arcport: map demo init failed\n"); return 1; }
        }
        if (coop) {
            d = arc_coop_demo_create(render_w, render_h);
            if (!d) { fprintf(stderr, "arcport: coop demo init failed\n"); return 1; }
            if (live) {
                arc_coop_demo_set_live(d, arc_time_monotonic_ms, NULL);
                arc_coop_live_sdl_init(&glue, d, render_w, render_h);
            }
        }
        arc_plat_opts o = {
            .render_w = render_w, .render_h = render_h,
            .win_w = 0, .win_h = 0,
            .frames = frames, .fullscreen = fullscreen,
            .vsync = vsync, .stats = stats, .stats_csv = stats_csv,
            .renderer = renderer,
            .compose = coop ? (live ? arc_coop_demo_compose_live
                                    : arc_coop_demo_compose)
                            : (art_demo ? arc_art_demo_compose
                                        : (map_demo ? arc_map_demo_compose : NULL)),
            .compose_ctx = coop ? (void *)d : (art_demo ? (void *)ad : (void *)md),
            .present_trace = present_trace, .present_delay_ms = present_delay_ms,
            .on_event = live ? arc_coop_live_sdl_event : NULL,
            .event_ctx = live ? &glue : NULL,
            .on_shutdown = live ? arc_coop_live_sdl_shutdown : NULL,
            .art_stats = art_demo ? arc_art_demo_art_stats
                                  : (map_demo ? arc_map_demo_art_stats : NULL),
            .art_stats_ctx = art_demo ? (void *)ad : (void *)md,
        };
        int rc = arc_plat_run(&o);
        if (coop && stats) {
            arc_coop_counters c = arc_coop_demo_counters(d);
            printf("[stats] coop=on coop_ticks=%llu p2_active_ticks=%llu "
                   "leash_holds=%llu p2_moves=%llu joins=%llu leaves=%llu\n",
                   (unsigned long long)c.coop_ticks,
                   (unsigned long long)c.p2active_ticks,
                   (unsigned long long)c.hold_ticks,
                   (unsigned long long)c.p2_moves,
                   (unsigned long long)c.joins,
                   (unsigned long long)c.leaves);
        }
        if (map_demo && stats) {
            arc_map_demo_print_stats(md, stdout);
        }
        arc_coop_demo_destroy(d);
        arc_art_demo_destroy(ad);
        arc_map_demo_destroy(md);
        return rc;
#else
        (void)fullscreen; (void)vsync; (void)stats; (void)stats_csv; (void)coop; (void)renderer;
        (void)present_trace; (void)present_delay_ms;
        (void)art_demo; (void)map_demo; (void)art_budget;
        fprintf(stderr, "arcport: built without SDL2; --window/--frames unavailable.\n"
                        "Use --trace or --screenshot-internal in a headless build.\n");
        return 3;
#endif
    }

    arc_present_cfg c = arc_present_default();
    printf("arcport %s (harness): internal %dx%d -> fit/linear/%u Hz (D-006)\n",
           arcport_version(), c.render_w, c.render_h, 60u);
    puts("Run with --help for options, or --data <dir> --game to launch.");
    return 0;
}
