/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SA-11 Live HUD, Dialogue, Logbook & Co-op Personal Overlay Compositor (B-129, D-134).
 *
 * Pure, deterministic, integer-only, zero-heap C11 UI compositor and action
 * router per docs/spec/ui-layout.md (§1–§13) and docs/spec/player-owned-actions.md.
 *
 * Clean-room boundary (LEGAL.md §3, Role: impl):
 *   - No hardcoded absolute 800x600/960x600 coordinates; all elements use
 *     anchored rects from arc_ui_hud_default_elems citing B-073 provisional HUD.
 *   - Zero heap allocation (no malloc/calloc/realloc/free in src/ui/).
 *   - Zero floating-point math (float-gate strictly enforced, D-025/D-026).
 */
#ifndef ARCPORT_UI_HUD_H
#define ARCPORT_UI_HUD_H

#include <stddef.h>
#include <stdint.h>

#include "core/compositor.h" /* arc_surface, arc_surface_fill_rect */
#include "input/action.h"    /* arc_cmd, ARC_CMD_* */
#include "ui/layout.h"       /* arc_ui_layout, arc_ui_elem_def, arc_ui_font, etc. */

/* Default element identifiers for provisional anchored HUD elements (B-073). */
typedef enum {
    ARC_HUD_ELEM_BAR             = 1,
    ARC_HUD_ELEM_COMPACT_BADGE   = 2,
    ARC_HUD_ELEM_COMPACT_BADGE_L = 2,
    ARC_HUD_ELEM_COMPACT_BADGE_R = 3,
    ARC_HUD_ELEM_COOP_P2         = 4,
    ARC_HUD_ELEM_DIALOG_PANEL    = 5,
    ARC_HUD_ELEM_LOGBOOK_PANEL   = 6,
    ARC_HUD_ELEM_PERSONAL_PANEL  = 7,
    ARC_HUD_ELEM_COUNT
} arc_hud_elem_id;

/* Story mode selection (SA-11 §2.3 / SA-19 D-058). */
typedef enum {
    ARC_HUD_STORY_NONE     = 0,
    ARC_HUD_STORY_DIALOGUE = 1,
    ARC_HUD_STORY_LOGBOOK  = 2
} arc_hud_story_mode;

#define ARC_HUD_MAX_REPLIES 6
#define ARC_UI_BARTER_ITEMS 6

/* Pre-decoded ARGB sprite slice for zero-heap UI skin blitting. */
typedef struct {
    const uint32_t *px;
    int             w;
    int             h;
} arc_ui_art_slice;

/* Pure integer view model passed to the HUD renderer. */
typedef struct {
    int                hp;
    int                max_hp;
    int                fatigue;
    int                max_fatigue;
    int                ap;
    int                max_ap;
    int                aptitude;      /* -100 (full Magick) .. +100 (full Tech) */
    int                day;
    int                hour;
    int                minute;
    int                combat_tb;     /* 0 = real-time, 1 = turn-based */
    int                coop_active;   /* 1 = P2 companion active */
    int                show_follower_hud; /* 1 = Virgil/P2 portrait badge visible */
    int                p2_hp;
    int                p2_max_hp;
    int                p2_leash_state; /* 0=AI, 1=P2 active, 2=REGROUP, 3=UNREACH */
    arc_hud_story_mode story_mode;

    /* Dialogue view fields */
    const char        *npc_text;
    const char        *replies[ARC_HUD_MAX_REPLIES];
    size_t             reply_count;
    int                reply_cursor;  /* 0 .. reply_count - 1 */
    int                dlg_npc_scroll; /* wrapped NPC lines to skip */
    int                dlg_can_barter; /* 1 only for merchants or offered B: */

    /* Logbook view fields */
    int                quest_count;
    int                logbook_tab;   /* 0 = Quests, 1 = Rumors, 2 = Notes */

    /* Visible P1 gamepad cursor crosshair (B-130) */
    int                p1_cursor_active;
    int                p1_cursor_x;
    int                p1_cursor_y;

    /* Extended campaign view fields for real Arcanum skin rendering */
    const char        *pc_name;
    const char        *pc_race_bg;
    int                pc_level;
    int                pc_xp;
    int                pc_next_xp;
    int                pc_gold;
    int                pc_alignment;
    int                pc_ac;
    int                pc_dr[5];
    int                pc_prowling;
    int                pc_poisoned;
    int                pc_unconscious;
    int                pc_weapon_hp;
    int                pc_weapon_max_hp;
    int                pc_dmg_min;
    int                pc_dmg_max;
    int                pc_ammo_counts[4]; /* [0]=Arrows, [1]=Bullets, [2]=Charges, [3]=Fuel */
    int                maintained_spell_ids[5];
    int                maintained_spell_count;
    int                pc_speed;
    int                pc_max_wt;
    int                pc_cur_wt;
    int                pc_stats[8]; /* ST, CN, DX, BE, IN, WP, PE, CH */
    int                pc_char_points;
    int                pc_skill_ranks[16];
    int                pc_tech_ranks[8];
    int                pc_spell_ranks[16];
    int                pc_aptitude; /* -100 (Magick) .. +100 (Tech) */
    int                char_tab;    /* 0=Skills, 1=Tech, 2=Magick */
    int                skill_subtab;/* 0=Combat, 1=Thieving, 2=Social, 3=Tech */
    int                char_cursor; /* active row in char sheet */
    const char        *inv_items[12];
    size_t             inv_count;
    const char        *quest_titles[6];
    const char        *rumor_titles[6];
    int                rumor_count;
    const char        *kill_titles[6];
    int                kill_count;
    int                virgil_reaction;
    uint64_t           pc_reputations_mask;
    uint64_t           pc_blessings_mask;
    const char        *location_name;
    const char        *hover_text;
    const char        *status_line;
    int                inv_cursor;
    const char        *eq_weapon;
    const char        *eq_armor;
    const char        *eq_boots;
    const char        *eq_ring;
    const char        *eq_helmet;
    const char        *eq_gauntlet;
    const char        *eq_shield;
    const char        *eq_ring2;
    const char        *eq_neck;
    /* Dynamically resolved real VFS paperdoll (p_*.art) & inventory (i_*.art) slices */
    arc_ui_art_slice   eq_weapon_art;
    arc_ui_art_slice   eq_armor_art;
    arc_ui_art_slice   eq_boots_art;
    arc_ui_art_slice   eq_ring_art;
    arc_ui_art_slice   eq_ring2_art;
    arc_ui_art_slice   eq_helmet_art;
    arc_ui_art_slice   eq_gauntlet_art;
    arc_ui_art_slice   eq_shield_art;
    arc_ui_art_slice   eq_neck_art;
    arc_ui_art_slice   inv_art[12];
    arc_ui_art_slice   barter_art[ARC_UI_BARTER_ITEMS];
    arc_ui_art_slice   loot_art[6];
    int                world_map_open;
    int                world_map_cursor;
    int                world_map_dest_count; /* ARC-11: data-driven destination count */
    int                world_pos_tx;         /* current map tile X (for 2000 W display) */
    int                world_pos_ty;         /* current map tile Y (for 2000 S display) */
    uint32_t           world_map_discovered_mask; /* discovered location bits (1<<dest_idx) */
    int                world_travel_ready;   /* ARC-11: journey plan info valid */
    int                world_travel_days;    /* ARC-11: planned travel duration */
    int                world_travel_hours;
    int                world_travel_mins;
    int                world_travel_checks;  /* ARC-11: encounter checks en route */
    int                world_travel_danger;
    int                world_enc_pending;    /* ARC-22: journey suspended at an encounter */
    int                world_enc_id;         /* ARC-22: pending encounter id             */
    int                options_open;
    int                options_cursor;
    int                opt_music_vol;
    int                opt_sfx_vol;
    int                opt_gfx_quality;     /* 0=Classic, 1=Enhanced, 2=Ultra */
    int                opt_crt;             /* 0=Off, 1=On */
    int                opt_difficulty;
    int                schematics_open;
    int                schematics_cursor;
    int                loot_open;
    int                loot_cursor;
    const char        *loot_title;
    const char        *loot_items[6];
    size_t             loot_count;
    int                sleep_open;
    int                sleep_cursor;
    int                town_map_open;
    int                town_map_filter;
    int                written_open;
    int                written_page;
    int                barter_open;
    int                barter_cursor;
    int                barter_merchant_gold; /* merchant purse (rises as the PC buys) */
    const char        *barter_merchant_name; /* NULL -> "Merchant" */
    const char        *barter_items[ARC_UI_BARTER_ITEMS]; /* NULL/0 count -> default catalog */
    int                barter_costs[ARC_UI_BARTER_ITEMS];
    size_t             barter_count;
    int                fate_open;
    int                fate_cursor;
    int                fate_points;
    uint32_t           fate_pending;  /* ARC-21: stored fate effects (fate_ui bit order) */
    int                follower_menu_open;
    int                follower_menu_cursor;
    int                follower_cmd_state;
    int                spell_rollout_open;
    int                spell_rollout_cursor;
    int                spell_rollout_page;
    int                skill_rollout_open;
    int                skill_rollout_cursor;

    /* Original Arcanum dialogue NPC inspection & floating speech anchor */
    const char        *dlg_npc_name;
    int                dlg_npc_reaction;
    const char        *dlg_npc_reaction_label;
    int                dlg_npc_level;
    int                dlg_npc_hp_pct;     /* 0..100 */
    int                dlg_npc_ft_pct;     /* 0..100 */
    int                dlg_npc_screen_x;   /* <= 0 means default center-right */
    int                dlg_npc_screen_y;
    arc_ui_art_slice   dlg_npc_icon;       /* optional explicit card icon/portrait */
    int                dlg_npc_is_portrait;/* 1 = portrait (1px frame), 0 = emblem */

    /* Pre-rendered Town Map view & projected live markers */
    int                town_map_has_real;  /* 1 when sk->town_map_view holds real .tmi/.bmp tiles */
    int                town_map_zoom_out;  /* 0 = 1:1 native detail, 1 = 2x overview */
    int                town_p1_px;         /* pixel offset inside 501x326 town map viewport */
    int                town_p1_py;
    int                town_p2_px;         /* < 0 if hidden */
    int                town_p2_py;
    int                town_poi_count;     /* 0..8 */
    int                town_poi_px[8];
    int                town_poi_py[8];
    int                town_poi_kind[8];   /* 0=loc, 1=ques, 2=chest, 3=skull, 4=note, 5=wayp */
    const char        *town_poi_labels[8];
} arc_ui_hud_model;

/* Optional caller-supplied real Arcanum interface skin (NULL falls back to
 * procedural rectangles for headless synthetic unit tests). */
typedef struct {
    arc_ui_art_slice inttop;          /* 800x41 */
    arc_ui_art_slice intbotom;        /* 800x159 */
    arc_ui_art_slice redvial;         /* 28x96 */
    arc_ui_art_slice bluvial;         /* 28x96 */
    arc_ui_art_slice ap_bar;          /* 356x30 */
    arc_ui_art_slice follower_frame;  /* 40x49 */
    arc_ui_art_slice virgil_portrait; /* 64x64 */
    arc_ui_art_slice merchant_portrait; /* 128x128 portrait/HUM3_b.bmp (merchant) */
    arc_ui_art_slice pc_portrait;     /* 128x128 */
    arc_ui_art_slice dialogue_window; /* 410x107 */
    arc_ui_art_slice dialogue_box;    /* 325x136 */
    arc_ui_art_slice pdoll;           /* 358x400 */
    arc_ui_art_slice inventor;        /* 442x400 */
    arc_ui_art_slice char_maint;      /* 800x400 */
    arc_ui_art_slice skills_win;      /* 237x322 */
    arc_ui_art_slice tech_win;        /* 237x322 */
    arc_ui_art_slice spells_win;      /* 237x322 */
    arc_ui_art_slice char_plus;       /* 19x19 */
    arc_ui_art_slice char_minus;      /* 19x19 */
    arc_ui_art_slice char_htft_plus;  /* 21x21 */
    arc_ui_art_slice char_htft_minus; /* 21x21 */
    arc_ui_art_slice skil_add;        /* 29x30 */
    arc_ui_art_slice skil_minus;      /* 29x30 */
    arc_ui_art_slice book_side;       /* 165x400 */
    arc_ui_art_slice book_main;       /* 635x400 */
    arc_ui_art_slice map_main;        /* 800x400 */
    arc_ui_art_slice options_base;    /* 800x400 */
    arc_ui_art_slice lns_papr;        /* 89x89 */
    arc_ui_art_slice opt_lens;        /* 89x89 */
    arc_ui_art_slice opt_mini;        /* 213x56 */
    arc_ui_art_slice pc_win_cvr;      /* 89x89 */
    arc_ui_art_slice wp_cover;        /* 130x152 */
    arc_ui_art_slice skills_btn;      /* 39x39 */
    arc_ui_art_slice schem_btn;       /* 39x39 */
    arc_ui_art_slice spells_btn;      /* 39x39 */
    arc_ui_art_slice combat_btn;      /* 39x39 */
    arc_ui_art_slice wmap_btn;        /* 34x34 */
    arc_ui_art_slice tmap_btn;        /* 34x34 */
    arc_ui_art_slice char_btn;        /* 34x34 */
    arc_ui_art_slice invn_btn;        /* 34x34 */
    arc_ui_art_slice log_btn;         /* 34x34 */
    arc_ui_art_slice sk_sub_btn[4];   /* 32x32..34x32 */
    arc_ui_art_slice tech_sub_btn[8]; /* 32x31..33x31 */
    arc_ui_art_slice spelltech_add;   /* 32x32 */
    arc_ui_art_slice spelltech_minus; /* 32x32 */
    arc_ui_art_slice done_big;        /* 38x37 */
    arc_ui_art_slice cncl_big;        /* 38x37 sleep/dialog cancel */
    arc_ui_art_slice big_grn_l;       /* 34x33 */
    arc_ui_art_slice big_grn_r;       /* 34x33 */
    arc_ui_art_slice cycle_l;         /* 23x23 */
    arc_ui_art_slice cycle_r;         /* 23x23 */
    arc_ui_art_slice map_whole_btn;   /* 106x56 */
    arc_ui_art_slice map_zoom_btn;    /* 111x56 */
    arc_ui_art_slice map_travel_btn;  /* 57x57 */
    arc_ui_art_slice book_shelf[3];   /* Book_Quests, Book_Rumors, Book_Karma */
    arc_ui_art_slice log_tab[6];      /* 46x41..61x64 */
    arc_ui_art_slice pageturn_l;      /* 18x22 */
    arc_ui_art_slice pageturn_r;      /* 18x22 */
    arc_ui_art_slice ap_green;        /* 11x12 */
    arc_ui_art_slice ap_orange;       /* 11x12 */
    arc_ui_art_slice ap_red;          /* 11x12 */
    arc_ui_art_slice endturn_btn;     /* 31x15 */
    arc_ui_art_slice fate_btn;        /* 18x13 */
    arc_ui_art_slice hkslt[10];       /* 32x32 */
    arc_ui_art_slice cursor_art;      /* 24x27 */
    /* Paperdoll equipment slot covers & Use/Drop arches */
    arc_ui_art_slice cvr_helmet;      /* 62x64 */
    arc_ui_art_slice cvr_medalion;    /* 64x31 */
    arc_ui_art_slice cvr_gauntlet;    /* 63x64 */
    arc_ui_art_slice cvr_weapon;      /* 96x129 */
    arc_ui_art_slice cvr_armor;       /* 128x160 */
    arc_ui_art_slice cvr_shield;      /* 95x127 */
    arc_ui_art_slice cvr_ring1;       /* 32x32 */
    arc_ui_art_slice cvr_ring2;       /* 32x32 */
    arc_ui_art_slice cvr_boot;        /* 64x63 */
    arc_ui_art_slice use_box;         /* 80x43 */
    arc_ui_art_slice drop_box;        /* 80x43 */
    /* Real inventory item sprites (art\item\i_*.art) */
    arc_ui_art_slice item_ring;       /* 32x27 */
    arc_ui_art_slice item_coat;       /* 63x52 */
    arc_ui_art_slice item_dagger;     /* 24x64 */
    arc_ui_art_slice item_sword;      /* 31x107 */
    arc_ui_art_slice item_pistol;     /* 94x37 */
    arc_ui_art_slice item_leather;    /* 91x57 */
    arc_ui_art_slice item_boots;      /* 56x62 */
    arc_ui_art_slice item_salve;      /* 26x32 */
    arc_ui_art_slice item_restorer;   /* 31x32 */
    arc_ui_art_slice item_note;       /* 40x50 */
    /* Gauges, needles, spell icons & skill action buttons */
    arc_ui_art_slice align_needle;    /* 21-frame E&G needle */
    arc_ui_art_slice align_frames[21]; /* full 21-frame E&G needle (0=-100..10=0..20=+100) */
    arc_ui_art_slice mt_apt_needle;   /* 14x6 Magick/Tech needle */
    arc_ui_art_slice skil_gauge;      /* 120x27 skill tube fill */
    arc_ui_art_slice spell_icon[5];   /* 32x32 college spell icons */
    arc_ui_art_slice skl_heal_btn;    /* 32x32 */
    arc_ui_art_slice skl_repair_btn;  /* 32x32 */
    /* Schematics / Crafting, Loot / Container & Sleep / Rest screens */
    arc_ui_art_slice schematic_base;  /* 800x400 */
    arc_ui_art_slice schem_lens;      /* 89x89 */
    arc_ui_art_slice schem_title[4];  /* 295x225 */
    arc_ui_art_slice schem_page[4];   /* 295x225 */
    arc_ui_art_slice combine_btn;     /* 51x51 */
    arc_ui_art_slice loot_base;       /* 358x400 */
    arc_ui_art_slice lns_loot;        /* 89x89 */
    arc_ui_art_slice cont_body;       /* 64x64 */
    arc_ui_art_slice takeall_btn;     /* 51x50 */
    arc_ui_art_slice sleep_main;      /* 800x400 */
    arc_ui_art_slice sleep_base;      /* 227x152 */
    /* Wave 3: Town Map, Written Media, Barter, Fate Popup, Follower Menu, Rollouts & HUD Gauges */
    arc_ui_art_slice tmp_day;         /* 501x365 */
    arc_ui_art_slice tmp_nght;        /* 501x365 */
    arc_ui_art_slice mm_loc;          /* 12x12 */
    arc_ui_art_slice mm_ques;         /* 12x12 */
    arc_ui_art_slice mm_chest;        /* 12x12 */
    arc_ui_art_slice mm_skull;        /* 12x12 */
    arc_ui_art_slice mm_note;         /* 12x12 */
    arc_ui_art_slice mm_wayp;         /* 12x12 */
    arc_ui_art_slice mmb_chest;       /* 23x23 */
    arc_ui_art_slice mmb_note;        /* 23x23 */
    arc_ui_art_slice mmb_ques;        /* 23x23 */
    arc_ui_art_slice mmb_skull;       /* 23x23 */
    arc_ui_art_slice writen_sidebar;  /* 132x400 */
    arc_ui_art_slice note_bg;         /* 668x400 */
    arc_ui_art_slice book_bg;         /* 668x400 */
    arc_ui_art_slice news_bg;         /* 668x400 */
    arc_ui_art_slice tele_bg;         /* 668x400 */
    arc_ui_art_slice wrtn_larrow;     /* 18x22 */
    arc_ui_art_slice wrtn_rarrow;     /* 18x22 */
    arc_ui_art_slice barter_base;     /* 358x400 */
    arc_ui_art_slice lns_bart;        /* 89x89 */
    arc_ui_art_slice lil_accept;      /* 28x29 */
    arc_ui_art_slice lil_cancel;      /* 28x29 */
    arc_ui_art_slice fate_base;       /* 250x224 */
    arc_ui_art_slice follower_cmd_menu;/* 136x148 */
    arc_ui_art_slice follower_hp_bar; /* 34x3 */
    arc_ui_art_slice follower_ft_bar; /* 34x3 */
    arc_ui_art_slice spell_ro;        /* 410x107 */
    arc_ui_art_slice skill_rot;       /* 410x107 */
    arc_ui_art_slice splslt;          /* 32x32 */
    arc_ui_art_slice skl_all[8];      /* 32x32 all 8 active skill icons */
    arc_ui_art_slice schem_tab[8];    /* 27x40 right-side schematic discipline tabs */
    arc_ui_art_slice schem_have_item; /* 99x67 */
    arc_ui_art_slice clk_timestrip;   /* 384x29 */
    arc_ui_art_slice timepnts;        /* 5x29 */
    arc_ui_art_slice xp_gauge;        /* 372x3 */
    arc_ui_art_slice xp_pip;          /* 38x10 */
    arc_ui_art_slice saveload_lens;   /* 89x89 */
    arc_ui_art_slice saveshot_cover;  /* 468x300 */
    arc_ui_art_slice wmap_continent;  /* 365x365 worldmap/map_zoomed.bmp */

    /* Active top-bar button states & authentic Inventory/Barter/Dialogue slices */
    arc_ui_art_slice char_on;         /* art\interface\char_on.art */
    arc_ui_art_slice invn_on;         /* art\interface\invn_on.art */
    arc_ui_art_slice log_on;          /* art\interface\log_on.art */
    arc_ui_art_slice wmap_on;         /* art\interface\wmap_on.art */
    arc_ui_art_slice tmap_on;         /* art\interface\tmap_on.art */
    arc_ui_art_slice gamble_box;      /* art\interface\gamble_box_on.art 80x43 */
    arc_ui_art_slice totalattack;     /* art\interface\totalattack.art 54x71 */
    arc_ui_art_slice totaldefens;     /* art\interface\totaldefens.art 83x71 */
    arc_ui_art_slice ammo_icon_gold;  /* art\interface\ammo_icon_gold.art 37x24 */
    arc_ui_art_slice item_coins;      /* art\item\i_coins00.art */
    arc_ui_art_slice item_arrow;      /* art\item\i_arrows.art */
    arc_ui_art_slice item_bullet;     /* art\item\i_bullets.art */
    arc_ui_art_slice item_bow;        /* art\item\i_bow01.art */
    arc_ui_art_slice item_axe;        /* art\item\i_axe01.art */
    arc_ui_art_slice mm_cross;        /* art\interface\mm_cross.art */
    arc_ui_art_slice town_map_view;   /* 501x326 composed real townmap BMP tiles owned by main.c */
    arc_ui_art_slice mes_hp_empty;    /* art\interface\meshealthbar_empty.art 235x11 */
    arc_ui_art_slice mes_hp_full;     /* art\interface\meshealthbar_full.art 235x11 */
    arc_ui_art_slice mes_ft_empty;    /* art\interface\mesfatiguebar_empty.art 235x11 */
    arc_ui_art_slice mes_ft_full;     /* art\interface\mesfatiguebar_full.art 235x11 */

    /* Paperdoll (p_*.art) equipment fallbacks */
    arc_ui_art_slice paper_suit;      /* art\item\p_blacksuit_m.art 83x126 */
    arc_ui_art_slice paper_suit_s;    /* art\item\p_blacksuit_s.art 75x112 */
    arc_ui_art_slice paper_jacket;    /* art\item\p_blackjacket_m.art 89x135 */
    arc_ui_art_slice paper_leather;   /* art\item\p_basicleather_m.art 103x111 */
    arc_ui_art_slice paper_chain;     /* art\item\p_classicchain_m.art 123x137 */
    arc_ui_art_slice paper_plate;     /* art\item\standardplate_m.art */
    arc_ui_art_slice paper_robe;      /* art\item\p_plainrobe_m.art 75x155 */
    arc_ui_art_slice paper_dagger;    /* art\item\p_dagger01.art 65x89 */
    arc_ui_art_slice paper_sword;     /* art\item\p_1hsword01.art 87x124 */
    arc_ui_art_slice paper_2hsword;   /* art\item\p_2hsword01.art 84x127 */
    arc_ui_art_slice paper_pistol;    /* art\item\p_pistol01.art 88x105 */
    arc_ui_art_slice paper_bow;       /* art\item\p_bow01.art 61x123 */
    arc_ui_art_slice paper_axe;       /* art\item\p_axe01.art 93x120 */
    arc_ui_art_slice paper_staff;     /* art\item\p_staff01.art 65x116 */
    arc_ui_art_slice paper_mace;      /* art\item\p_hammer01.art 80x112 */

    /* Additional authentic inventory item art (art\item\i_*.art) */
    arc_ui_art_slice item_jacket;     /* art\item\i_blackjacket_m.art 62x50 */
    arc_ui_art_slice item_lockpicks;  /* art\item\i_lockpicks.art 64x24 */
    arc_ui_art_slice item_gears;      /* art\item\i_large_gears.art 62x56 */
    arc_ui_art_slice item_spring;     /* art\item\i_large_spring.art 14x49 */
    arc_ui_art_slice item_can;        /* art\item\i_metalcan.art 26x30 */
    arc_ui_art_slice item_muffler;    /* art\item\i_enginemuffler.art 30x30 */
    arc_ui_art_slice item_parts;      /* art\item\i_parts.art 64x63 */
    arc_ui_art_slice item_shield;     /* art\item\i_shield01.art 94x94 */
    arc_ui_art_slice item_helmet;     /* art\item\helmet.art 51x53 */
    arc_ui_art_slice item_gauntlet;   /* art\item\i_gauntlet01.art 60x63 */
    arc_ui_art_slice item_shovel;     /* art\item\i_shovel.art 125x84 */
    arc_ui_art_slice item_coal;       /* art\item\i_coal.art 28x31 */
    arc_ui_art_slice item_saltpeter;  /* art\item\i_saltpeter.art 28x30 */
    arc_ui_art_slice item_glassjar;   /* art\item\i_glassjar.art 54x25 */
    arc_ui_art_slice item_plates;     /* art\item\i_metal_plates.art 30x26 */
    arc_ui_art_slice npc_tech_icon;   /* art\interface\techgunsicon.art 64x64 */
    arc_ui_art_slice npc_human_icon;  /* art\interface\racehumanicon.art 64x64 */
    arc_ui_art_slice nav_button;      /* art\interface\navbutton.art 45x45 */
} arc_ui_hud_skin;

/* Default provisional anchored-rect element table citing B-073. */
extern const arc_ui_elem_def arc_ui_hud_default_elems[7];
extern const size_t arc_ui_hud_default_elem_count;

/* Caller-owned live HUD context. Zero heap allocations. */
typedef struct {
    arc_ui_layout          layout;
    const arc_ui_font     *font;
    const arc_ui_font     *dlg_font;
    const arc_ui_font     *title_font;
    const arc_ui_hud_skin *skin;
    uint8_t                font_scratch[4096];
    arc_hud_story_mode     story_mode;
    int                    coop_active;
    int                    skip_p1_cursor_draw;
} arc_ui_hud;

/* Initialize the HUD context with default anchored rects at given surface dimensions. */
int arc_ui_hud_init(arc_ui_hud *hud, int surface_w, int surface_h, int compact_ui);

/* Attach an optional Font-flagged ART font (NULL falls back to built-in 5x7 procedural font). */
void arc_ui_hud_set_font(arc_ui_hud *hud, const arc_ui_font *font);
void arc_ui_hud_set_dlg_font(arc_ui_hud *hud, const arc_ui_font *font);
void arc_ui_hud_set_title_font(arc_ui_hud *hud, const arc_ui_font *font);

/* Attach an optional real Arcanum interface skin (NULL uses procedural fallback rects). */
void arc_ui_hud_set_skin(arc_ui_hud *hud, const arc_ui_hud_skin *skin);

/* Handle key-down events for HUD / overlay navigation and toggles:
 *   - ARC_KEY_F10 : P1 toggles Compact UI.
 *   - ARC_KEY_I   : toggles Inventory overlay (SA-11/SA-19 modality).
 *   - ARC_KEY_C   : toggles Character overlay.
 *   - ARC_KEY_L   : toggles Logbook (P1 only; P2 denied).
 *   - ARC_KEY_ESC : closes open story UI or personal overlay.
 */
int arc_ui_hud_key(arc_ui_hud *hud, int player, uint16_t key_code);

/* Handle engine gamepad/action commands (ARC_ACT_MENU / ARC_ACT_HOTKEY) for HUD navigation:
 *   - ARC_CMD_INVENTORY : toggles Inventory overlay (ARC_KEY_I).
 *   - ARC_CMD_CHARACTER : toggles Character overlay (ARC_KEY_C).
 *   - ARC_CMD_JOURNAL   : toggles Logbook (ARC_KEY_L, P1 only).
 *   - ARC_CMD_LOGBOOK   : toggles Logbook (ARC_KEY_L, P1 only).
 *   - ARC_CMD_MAP       : toggles Logbook (ARC_KEY_L, P1 only).
 *   - ARC_CMD_OPTIONS   : toggles Compact UI (ARC_KEY_F10, P1 only).
 *   - ARC_CMD_ESC       : closes open story UI or personal overlay (ARC_KEY_ESC).
 * Any other command returns 0 (no-op).
 */
int arc_ui_hud_cmd(arc_ui_hud *hud, int player, uint16_t cmd);

/* Handle primary clicks: checks hit test against visible HUD/overlay/story rects.
 * Sets *consumed_out = 1 if the click should be consumed and NOT sent to world movement.
 * Returns ARC_UI_EDENIED (with *consumed_out = 1) if P2 clicks a STORY_UI panel or
 * during an active modal story UI.
 */
int arc_ui_hud_click(arc_ui_hud *hud, int out_w, int out_h,
                     int cursor_x, int cursor_y, int player,
                     int *consumed_out);

/* Render the HUD, active overlays, and story panels onto surf. Cached via
 * arc_ui_layout_frame() (recomputes only when surface size or preset changes).
 */
int arc_ui_hud_render(arc_ui_hud *hud, arc_surface *surf, const arc_ui_hud_model *model);

/* Merchant barter stock shared by the barter renderer and the buy logic so the
 * listed price, the purchased item and the gold transfer always agree. */
typedef struct {
    const char *name;   /* inventory item name (matches item icon lookup) */
    int         cost;   /* gold pieces */
} arc_ui_barter_item;
extern const arc_ui_barter_item arc_ui_barter_catalog[ARC_UI_BARTER_ITEMS];

/* Measure pixel width and height of a single-line string using hud->font (or 5x7 fallback). */
void arc_ui_hud_measure_text(const arc_ui_hud *hud, const char *text, int *out_w, int *out_h);

/* Draw text line using hud->font if set, or built-in 5x7 bitmap font otherwise. */
int arc_ui_hud_draw_text(arc_ui_hud *hud, arc_surface *surf,
                         const char *text, int x, int y, uint32_t argb);

/* Draw single-line text horizontally and vertically centered at (cx, cy). */
int arc_ui_hud_draw_text_centered(arc_ui_hud *hud, arc_surface *surf,
                                  const char *text, int cx, int cy, uint32_t argb);

/* Draw single-line title centered at (cx, cy) using hud->title_font (or hud->font fallback). */
int arc_ui_hud_draw_title_centered(arc_ui_hud *hud, arc_surface *surf,
                                   const char *text, int cx, int cy, uint32_t argb);

/* Draw multi-line word-wrapped text within max_w pixels, advancing by line_h per line. */
int arc_ui_hud_draw_text_wrapped(arc_ui_hud *hud, arc_surface *surf,
                                 const char *text, int x, int y,
                                 int max_w, int line_h, uint32_t argb);

/* Blit an arc_ui_art_slice onto surf at (dst_x, dst_y), skipping transparent (alpha == 0) pixels. */
void arc_ui_blit_slice(arc_surface *surf, const arc_ui_art_slice *slice, int dst_x, int dst_y);

/* Blit an arc_ui_art_slice scaled/cropped into (dst_x, dst_y, dst_w, dst_h) using integer nearest-neighbor. */
void arc_ui_blit_slice_rect(arc_surface *surf, const arc_ui_art_slice *slice,
                            int dst_x, int dst_y, int dst_w, int dst_h);

/* Render right-column inventor oval buttons (gamble, use, drop) cleanly without green chroma fringe. */
void arc_ui_hud_render_inventor_buttons(arc_surface *surf, const arc_ui_hud_skin *sk,
                                        int x_off, int py, int include_gamble);

/* Blit a portrait inside an 89x89 circular lens cover (lns_papr, optionspclens, pcwincvr). */
void arc_ui_blit_portrait_in_lens(arc_surface *surf,
                                  const arc_ui_art_slice *portrait,
                                  const arc_ui_art_slice *lens,
                                  int dst_x, int dst_y);

/* Render the full interactive Arcanum Character Sheet & Point-Buy Editor (char_maint.art + subwindows) at (x_off, py). */
void arc_ui_hud_render_char_editor(arc_ui_hud *hud, arc_surface *surf,
                                   const arc_ui_hud_model *model,
                                   int x_off, int py);

/* Paint textured Victorian dark-mahogany HighRes side borders when surf->w > 800. */
void arc_ui_fill_highres_borders(arc_surface *surf, int x_off);

/* Hit-test floating player dialogue reply rows (returns 0..reply_count-1 or -1). */
int arc_ui_hud_dlg_reply_hit(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                             int surf_w, int surf_h, int mx, int my);

/* Return maximum valid dlg_npc_scroll line offset for current dialogue speech (0 when unclipped). */
int arc_ui_hud_dlg_npc_max_scroll(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                                  int surf_w, int surf_h);

/* Hit-test backpack 64x64 item grid (returns 0..inv_count-1 or -1). */
int arc_ui_hud_inv_grid_hit(int surf_w, int mx, int my, size_t inv_count, int has_coins);

/* Hit-test barter merchant 64x64 item grid (returns 0..barter_count-1 or -1). */
int arc_ui_hud_barter_grid_hit(int surf_w, int mx, int my, size_t barter_count);

/* Pack item slices into 32x32 grid cells using pure integer first-fit packing. */
int arc_ui_hud_pack_grid_rects(const arc_ui_art_slice *const *slices, int count,
                                 int cols, int rows, int origin_x, int origin_y,
                                 int reserve_coins, arc_rect *out_rects);

/* Model-aware 32x32 packed hit-tests & paperdoll slot hit-test. */
int arc_ui_hud_inv_grid_hit_model(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                                  int surf_w, int mx, int my, int hide_equipped);
int arc_ui_hud_inv_slot_visible(const arc_ui_hud *hud, const arc_ui_hud_model *model, int idx);
int arc_ui_hud_barter_grid_hit_model(const arc_ui_hud *hud, const arc_ui_hud_model *model,
                                     int surf_w, int mx, int my);
int arc_ui_hud_pdoll_slot_hit(int surf_w, int mx, int my);

#endif /* ARCPORT_UI_HUD_H */
