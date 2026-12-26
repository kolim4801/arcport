/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unified Campaign Host & End-to-End Playable Slice coordinator (B-127 / D-132).
 *
 * Caller-allocated (zero-heap), pure C11, integer-only, float-free (D-025/D-026)
 * campaign host unifying all six core subsystems:
 *   - SA-06 Script VM + VMState (script/vm.h, script/vmstate.h)
 *   - SA-07 Dialogue runner & Dialog(4) bridge (script/dlgrun.h)
 *   - SA-14 Quests, rumors & logbook (game/quest.h)
 *   - SA-08 Real-Time / Turn-Based combat (game/combat.h)
 *   - SA-16 Critter & Companion AI decision layer (game/ai.h)
 *   - SA-09 Magick, tech aptitude & schematics (game/magictech.h)
 *   - SA-15 Barter pricing & inventory store (game/barter.h, game/inventory.h)
 *   - SA-18 Worldmap travel & discovery (game/worldmap.h)
 *   - SA-12 Shared TimeEvent priority queue (core/timeevent.h)
 *   - SA-19 Co-op story-surface ownership gate (coop/owned.h)
 */
#ifndef ARCPORT_GAME_CAMPAIGN_H
#define ARCPORT_GAME_CAMPAIGN_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "script/vm.h"
#include "script/vmstate.h"
#include "script/cond.h"
#include "script/dlgrun.h"
#include "script/scrvfs.h"
#include "game/quest.h"
#include "game/combat.h"
#include "game/ai.h"
#include "game/magictech.h"
#include "game/inventory.h"
#include "game/barter.h"
#include "game/worldmap.h"
#include "core/timeevent.h"
#include "coop/owned.h"

/* Fixed-capacity bounds (zero-heap, caller-allocated) */
#define ARC_CAMPAIGN_MAX_TIMEEVENTS    256
#define ARC_CAMPAIGN_MAX_BOUND_SCRIPTS  32
#define ARC_CAMPAIGN_MAX_AREAS          32
#define ARC_CAMPAIGN_MAX_KNOWN_BYTES   ((ARC_CAMPAIGN_MAX_AREAS + 7) / 8)

/* Error / return codes (never abort, D-044) */
enum {
    ARC_CAMPAIGN_OK          =  0,
    ARC_CAMPAIGN_EINVAL      = -1,
    ARC_CAMPAIGN_EDENIED     = -2,
    ARC_CAMPAIGN_ENOENT      = -3,
    ARC_CAMPAIGN_EFULL       = -4,
    ARC_CAMPAIGN_ESTATE      = -5,
    ARC_CAMPAIGN_EUNVERIFIED = -6,
};
const char *arc_campaign_strerror(int code);

/* Forward declaration */
struct arc_campaign;

/* Bound actor script entry */
typedef struct {
    uint32_t       actor_id;
    const arc_scr *scr;
    uint8_t        first_fired;  /* ARC-07: SAP_FIRST_HEARTBEAT sent once   */
} arc_campaign_actor_script;

/* Campaign ScriptAction (SAT_*) opcodes (SA-06 §5.2). */
enum {
    ARC_CAMP_SAT_CHANGE_THIS_SCRIPT = 6,
    ARC_CAMP_SAT_ASSIGN_OBJ         = 15,
    ARC_CAMP_SAT_ADD_BLESSING = 25,
    ARC_CAMP_SAT_REMOVE_BLESSING = 26,
    ARC_CAMP_SAT_ADD_CURSE = 27,
    ARC_CAMP_SAT_REMOVE_CURSE = 28,
    ARC_CAMP_SAT_GET_STAT           = 33,
    ARC_CAMP_SAT_GET_OBJECT_TYPE    = 34,
    ARC_CAMP_SAT_ADJUST_GOLD       = 35,
    ARC_CAMP_SAT_TRANSFER_ITEM     = 41,
    ARC_CAMP_SAT_TELEPORT          = 44,   /* ARC-06: core object/actor actions */
    ARC_CAMP_SAT_SET_DAY_STANDPOINT = 45,
    ARC_CAMP_SAT_SET_NIGHT_STANDPOINT = 46,
    ARC_CAMP_SAT_GET_SKILL          = 47,
    ARC_CAMP_SAT_MARK_MAP_LOCATION = 49,
    ARC_CAMP_SAT_CREATE_OBJECT     = 52,
    ARC_CAMP_SAT_SET_LOCK_STATE    = 53,
    ARC_CAMP_SAT_TOGGLE_STATE      = 56,
    ARC_CAMP_SAT_TOGGLE_INVULN     = 57,
    ARC_CAMP_SAT_KILL              = 58,
    ARC_CAMP_SAT_CHANGE_ART_NUM    = 59,
    ARC_CAMP_SAT_DAMAGE            = 60,
    ARC_CAMP_SAT_GIVE_QUEST_XP     = 63,
    ARC_CAMP_SAT_CREATE_ITEM       = 66,
    ARC_CAMP_SAT_DESTROY           = 68,
    ARC_CAMP_SAT_ACTION_WALK_TO    = 69,
    ARC_CAMP_SAT_DISTANCE_BETWEEN  = 71,
    ARC_CAMP_SAT_PLAY_SOUND        = 82,
    ARC_CAMP_SAT_PLAY_SOUND_ON     = 83,
    ARC_CAMP_SAT_HEAL_HP           = 75,
    ARC_CAMP_SAT_HEAL_FATIGUE      = 76,
    ARC_CAMP_SAT_ADD_EFFECT = 77,
    ARC_CAMP_SAT_REMOVE_EFFECT = 78,
    ARC_CAMP_SAT_GET_MT_ADJ        = 80,
    ARC_CAMP_SAT_GET_AREA = 84,
    ARC_CAMP_SAT_TOGGLE_OPEN_CLOSED = 88,
    ARC_CAMP_SAT_GET_MT_ADJ_EX     = 91,
    ARC_CAMP_SAT_CHANGE_SCRIPT     = 99,
    ARC_CAMP_SAT_FADE_AND_TELEPORT = 102,
    ARC_CAMP_SAT_TOGGLE_SECTOR_BLOCKED = 106,
    ARC_CAMP_SAT_ACTION_STOP_ATTACKING = 109,
    ARC_CAMP_SAT_DESTROY_ITEM_NAMED = 126,
};

/* Optional caller callbacks for world/party .scr conditions & actions (zero heap).
 * Unbound condition callbacks leave entries fail-closed (VM halts without guessing). */
typedef struct {
    int  (*eval_daytime)(void *user, int *out);
    int  (*eval_has_gold)(void *user, int32_t obj, int32_t amount, int *out);
    int  (*eval_has_item)(void *user, int32_t obj, int32_t proto_or_name, int *out);
    int  (*eval_is_following)(void *user, int32_t obj, int *out);
    int  (*eval_is_dead)(void *user, int32_t obj, int *out);

    int  (*act_adjust_gold)(void *user, int32_t obj, int32_t delta);
    int  (*act_transfer_item)(void *user, int32_t dst, int32_t src, int32_t item_id);
    int  (*act_mark_map_loc)(void *user, int32_t loc_id, int32_t state);
    int  (*act_create_object)(void *user, int32_t proto_id, int32_t loc_or_target,
                              int32_t *out_handle);
    int  (*act_kill)(void *user, int32_t target);
    int  (*act_damage)(void *user, int32_t target, int32_t amount, int32_t dmg_type);
    int  (*act_give_quest_xp)(void *user, int32_t xp_or_id);
    int  (*act_create_item)(void *user, int32_t proto_id, int32_t target);
    int  (*act_heal_hp)(void *user, int32_t target, int32_t amount);
    int  (*act_heal_fatigue)(void *user, int32_t target, int32_t amount);

    /* ARC-06 core object/actor manipulation actions (audit #1 part 2).
     * Masks/toggles use the REAL ArcNET ObjectFlags bits (map/objfield.h).
     * Unbound hooks leave the action visible-but-unhandled (act_unverified
     * census — never a silent pseudo-success). */
    int  (*act_teleport)(void *user, int32_t obj, int32_t x, int32_t y);
    int  (*act_destroy)(void *user, int32_t obj);
    int  (*act_obj_flags)(void *user, int32_t obj, uint32_t set_mask, uint32_t clear_mask);
    int  (*act_toggle_flags)(void *user, int32_t obj, uint32_t mask);
    int  (*act_set_lock)(void *user, int32_t obj, int locked);
    int  (*act_play_sound)(void *user, int32_t obj, int32_t sound_id);
    int  (*act_change_art)(void *user, int32_t obj, int32_t art_id);

    /* ARC-07: GrantOneFatePoint (SAT 117) — fate points live in the session
     * HUD/save model, so the campaign delegates the grant (fail-closed and
     * visible in the act_unverified census while unbound). */
    int  (*act_grant_fate)(void *user, int32_t obj);

    void (*on_float_line)(void *user, int32_t msg, int32_t obj);
    int  (*act_cast_spell)(void *user, int32_t caster, int32_t target, int32_t spell_id);
    int  (*act_heal_poison)(void *user, int32_t target, int32_t amount);
    int  (*act_add_reputation)(void *user, int32_t target, int32_t rep_id);
    int  (*act_remove_reputation)(void *user, int32_t target, int32_t rep_id);

    int  (*get_stat)(void *user, int32_t obj, int32_t stat_id, int32_t *out);
    int  (*get_skill)(void *user, int32_t obj, int32_t skill_id, int32_t *out);
    int  (*get_object_type)(void *user, int32_t obj, int32_t *out);
    int  (*act_toggle_open)(void *user, int32_t obj);
    int  (*act_toggle_sector_blocked)(void *user, int32_t sec_x, int32_t sec_y);
    int  (*act_change_script)(void *user, int32_t obj, int32_t sap, int32_t script_id);
    int  (*act_destroy_item_named)(void *user, int32_t obj, int32_t name_id);
    int  (*act_add_blessing)(void *user, int32_t target, int32_t id);
    int  (*act_remove_blessing)(void *user, int32_t target, int32_t id);
    int  (*act_add_curse)(void *user, int32_t target, int32_t id);
    int  (*act_remove_curse)(void *user, int32_t target, int32_t id);
    int  (*get_area)(void *user, int32_t *out_area);
} arc_campaign_party_hooks;

/* Optional caller hooks and configuration */
typedef struct {
    void *user_ctx;

    /* Party/world .scr condition & action hooks */
    arc_campaign_party_hooks party;

    /* ARC-05: engine-state view for the remaining SCT_* conditions (all 53
     * per docs/spec/script-vm.md §5.1). Called for every condition the quest
     * store and the party hooks did not answer; fill *out from live session
     * state (character/party/world). Return 1 when filled, 0 to leave the
     * condition unresolved (fail-closed VM halt — never a guessed branch). */
    int (*build_cond_world)(void *user, arc_cond_world *out);

    /* Script VM extension hooks */
    int  (*ext_eval_cond)(void *user, const arc_vm_call *call, int *out);
    /* ARC-19: return 1 when the extension handled the action, 0 otherwise —
     * an unhandled KNOWN action then fails closed (the VM halts the entry
     * instead of running on with a silent pseudo-effect). */
    int  (*ext_run_action)(void *user, const arc_vm_call *call);
    int  (*operand_sig_override)(void *user, int is_action, int32_t opcode,
                                 arc_vm_opkind sig[ARC_SCR_NOPERANDS]);

    /* Dialogue DSL extension hooks (C-3) */
    int  (*dlg_eval_cond)(void *user, const char *cond, size_t cond_len, int *out_ok);
    int  (*dlg_exec_actions)(void *user, const char *actions, size_t actions_len,
                             arc_dlg_subui *out_subui);
    int  (*dlg_exec_actions_jump)(void *user, const char *actions, size_t actions_len,
                                  arc_dlg_subui *out_subui, int32_t *out_jump_line);
    void *dlg_dsl_user;

    /* Dialogue asset source for Dialog(4) bridge */
    arc_dlg_runner_source dlg_src;

    /* PRNG seed */
    uint32_t rng_seed;

    /* Initial player handles */
    int32_t p1_pc_handle;
    int32_t p2_companion_handle;
    int     p2_present;

    /* Borrowed inventory world */
    arc_inv_world *inv_world;

    /* Optional iterator overriding built-in AI critter enumeration (0 = exhausted). */
    int (*iter_next)(void *user, int32_t set_kind, int32_t triggerer,
                     int32_t attachee, uint32_t iter_idx, int32_t *elem_out);
} arc_campaign_cfg;

/* The unified campaign host state (100% caller-allocated, ZERO heap).
 *
 * NOTE ON ADDRESS STABILITY (D-132, Important I-1):
 * arc_campaign contains internal self-referential pointers after arc_campaign_init
 * (e.g. vm_host.user points to the campaign instance, combat.cfg.coop_gate points
 * to coop_owned, dlg_runner.hooks.user points to camp, dlg_bridge points to
 * dlg_runner, etc.). Therefore, an initialized arc_campaign has STRICT NON-MOVABLE
 * ADDRESS STABILITY: it must NEVER be shallow-copied, moved, or reallocated in memory
 * after arc_campaign_init().
 */

/* --- ARC-13 (audit #12): sector / tile script dispatch -------------------- */

/* Stable actor id for one map-sector grid cell (sx/sy = tile>>6 sector grid
 * coordinates, signed; mapkey §4.2 semantics). Returns 0 outside the
 * encodable +/-1023 range — callers treat 0 as "not dispatchable" (fail
 * closed). Ids never alias: base | (bx << 11) | by with 11-bit biased coords
 * (bits 0..21 stay clear of the 0x5EC00000 base). */
#define ARC_CAMPAIGN_SECTOR_ACTOR_BASE 0x5EC00000u

/* Tile-script binding identity: the sector's OWN script (SEC §3.6) uses the
 * reserved tile_id sentinel; real tile nodes carry their in-sector index. */
#define ARC_CAMPAIGN_SEC_TILE_SECTOR 0xFFFFFFFFu
#define ARC_CAMPAIGN_SEC_TILES       4096u   /* SEC in-sector tile count   */
#define ARC_CAMPAIGN_MAX_SEC_SCRIPTS 64      /* bindings per campaign      */

typedef struct {
    uint32_t     sector_actor;  /* owning sector actor id (0 = free slot)  */
    uint32_t     tile_id;       /* in-sector tile index, or _TILE_SECTOR   */
    const arc_scr *scr;         /* borrowed script (host pins the cache)   */
} arc_campaign_sec_script;

uint32_t arc_campaign_sector_actor_id(int32_t sx, int32_t sy);
typedef struct arc_campaign {
    arc_campaign_cfg    cfg;
    uint64_t            sim_time_ms;

    /* Co-op ownership gate */
    arc_coop_owned      coop_owned;

    /* Script VM and State store */
    arc_vmstate         vmstate;
    arc_vm_host         vm_host;

    /* Quest and journal store */
    arc_quest_store     quests;

    /* Dialogue runner and bridge */
    arc_dlg_runner      dlg_runner;
    arc_dlg_vm_bridge   dlg_bridge;

    /* Shared TimeEvent queue with embedded static storage */
    arc_timeevent       time_events[ARC_CAMPAIGN_MAX_TIMEEVENTS];
    arc_timeevent_queue time_queue;

    /* Combat subsystem */
    arc_combat          combat;

    /* AI subsystem */
    arc_ai_state        ai_state;
    /* ARC-08 (audit #8): owned critter pool behind ai_state.critters plus the
     * per-slot last-decision trace. A pool slot is used iff
     * ai_pool[slot].id != 0. Transient per-map state: deliberately NOT part
     * of arc_campaign_state_hash (the ARC-08 tests pin AI determinism via
     * arc_ai_critter_hash and the ai_tick return hash instead).           */
    arc_ai_critter      ai_pool[ARC_AI_MAX_CRITTERS];
    arc_ai_decision     ai_last_decision[ARC_AI_MAX_CRITTERS];
    /* Per-slot flag: this follower's registration incremented its leader's
     * follower_count (register at a full cap registers uncounted — the flag
     * keeps unregister exactly symmetric). */
    uint8_t             ai_leader_counted[ARC_AI_MAX_CRITTERS];
    uint32_t            ai_tick_count;

    /* Magick and Tech subsystem */
    arc_mt_state        mt_state;
    arc_mt_coop         mt_coop;

    /* Overlays open flags (preempted by story UI) */
    int                 schematic_ui_open;
    int                 spell_ui_open;

    /* Inventory and Barter */
    arc_inv_world      *inv;
    arc_barter_rules    barter_rules;
    int                 barter_active;

    /* World map subsystem */
    arc_wm_graph        wm_graph;
    arc_wm_area         wm_areas[ARC_CAMPAIGN_MAX_AREAS];
    int32_t             wm_area_count;
    uint8_t             wm_known[ARC_CAMPAIGN_MAX_KNOWN_BYTES];
    arc_wm_party        wm_party;
    arc_wm_journey      wm_journey;

    /* Actor-to-script binding table */
    arc_campaign_actor_script bound_scripts[ARC_CAMPAIGN_MAX_BOUND_SCRIPTS];
    uint32_t            bound_script_count;

    /* Telemetry and aggregate counters */
    uint64_t            float_lines;
    uint64_t            print_lines;
    int32_t             last_float_msg;
    int32_t             last_float_obj;
    int32_t             last_print_msg;

    uint64_t            vm_fires;
    uint64_t            vm_steps;
    uint64_t            vm_halts;
    uint64_t            cond_unverified;
    uint64_t            act_unverified;
    uint64_t            act_unknown;   /* ARC-06: SAT outside 0..141, logged  */
    uint64_t            act_failclosed; /* ARC-19: known SAT no host handled
                                         * (entry halted, never a silent
                                         * pseudo-effect)                    */
    int32_t             last_created_handle; /* ARC-06: handle of the last
                                               * successful SAT 52 CreateObject
                                               * (0 = none) — the host-side
                                               * reference for follow-up VM
                                               * actions (teleport/destroy/
                                               * flags/art/sound)            */

    uint64_t            timeevents_drained;
    uint64_t            timeevents_dispatched_combat;
    uint64_t            timeevents_dispatched_ai;
    uint64_t            timeevents_dispatched_mt;
    uint64_t            timeevents_dispatched_other;

    /* ARC-07: actor attachment-point census (assertable in tests; aggregates
     * only — LEGAL §3). sap_first_sends counts SAP_FIRST_HEARTBEAT sends. */
    uint64_t            actor_sap_fires;
    uint64_t            sap_first_sends;

    uint64_t            barter_sessions_opened;
    uint64_t            p2_denied;
    /* ARC-13 (audit #12): sector/tile script bindings + census. Slots are
     * dense (0 .. sec_script_count-1); the sector's own script uses tile_id
     * == ARC_CAMPAIGN_SEC_TILE_SECTOR. Counters aggregate every dispatch. */
    arc_campaign_sec_script sec_scripts[ARC_CAMPAIGN_MAX_SEC_SCRIPTS];
    uint32_t            sec_script_count;
    /* ARC-13 live tile-attachee scope slots: (sector, tile)-keyed, so every
     * LIVE pair has a UNIQUE attachee (base | slot<<12 | tile_id). A full
     * table evicts round-robin (deterministic; the evicted tile's VM scope
     * is recycled — per-visit state, never shared while live). */
    uint32_t            tile_scope_sector[ARC_CAMPAIGN_MAX_SEC_SCRIPTS]; /* 0 = free */
    uint32_t            tile_scope_tile[ARC_CAMPAIGN_MAX_SEC_SCRIPTS];
    uint32_t            tile_scope_next;
    uint64_t            sector_sap_fires;
    uint64_t            tile_sap_fires;
} arc_campaign;

/* Populates *cfg with safe defaults */
arc_campaign_cfg arc_campaign_cfg_default(void);

/* Initialize a caller-owned campaign host. cfg may be NULL (all defaults). */
int arc_campaign_init(arc_campaign *camp, const arc_campaign_cfg *cfg);

/* Register an actor script binding */
int arc_campaign_bind_actor_script(arc_campaign *camp, uint32_t actor_id, const arc_scr *scr);

/* Remove one actor's binding (its object left the world). The tail shifts
 * left; lifecycle dispatchers re-locate after mid-iteration removals. */
int arc_campaign_unbind_actor_script(arc_campaign *camp, uint32_t actor_id);

/* --- ARC-07: actor attachment-point population (audit #1 part 3) ----------- */

/* Fire a bound actor's script at attachment point `sap` (0..35). The combat
 * engine's reactive points (Hit/Miss/Crit/TakingDamage/Dying/CritterHits)
 * already route here via arc_combat's on_hook; the helpers below cover the
 * lifecycle points the engine itself owns. Returns ARC_CAMPAIGN_ENOENT when
 * the actor has no bound script (nothing fires — never a guessed script). */
int arc_campaign_fire_actor(arc_campaign *camp, uint32_t actor_id, int sap,
                            int32_t triggerer, arc_vm_result *out);

/* Combat lifecycle: SAP_START_COMBAT(15)+SAP_ENTER_COMBAT(13) on begin,
 * SAP_END_COMBAT(16)+SAP_EXIT_COMBAT(14) on end, fired at every BOUND actor
 * (only actors actually in the arena carry bindings — the caller binds them
 * when combat starts). */
void arc_campaign_on_combat_begin(arc_campaign *camp, int turn_based);
void arc_campaign_on_combat_end(arc_campaign *camp);

/* SAP_FIRST_HEARTBEAT(10) exactly once per binding (first=1), then
 * SAP_HEARTBEAT(19) on every regular tick (first=0). */
void arc_campaign_on_heartbeat(arc_campaign *camp, int first);

/* Drop every actor binding (map change / travel / save load). SAP 5
 * RemoveThisScript uses the same removal for a single attachee. */
void arc_campaign_clear_actor_scripts(arc_campaign *camp);

/* Fire a script within campaign context */
int arc_campaign_fire_script(arc_campaign *camp, const arc_scr *scr,
                             int32_t triggerer, int32_t attachee, int sap,
                             arc_vm_result *out);

/* Advance campaign simulation time, draining due TimeEvents */
int arc_campaign_advance_time_ms(arc_campaign *camp, uint64_t delta_ms);

/* Modal story-surface preemption */
void arc_campaign_on_story_open(arc_campaign *camp);
void arc_campaign_on_story_close(arc_campaign *camp);

static inline void arc_mt_on_story_open(arc_campaign *camp) {
    arc_campaign_on_story_open(camp);
}

/* Dialogue lifecycle and input routing */
int arc_campaign_dlg_open(arc_campaign *camp, int player, const arc_dlg *dlg,
                          int start_num, int32_t triggerer, int32_t attachee,
                          const arc_dlg_pc *pc);

int arc_campaign_dlg_input(arc_campaign *camp, int player, arc_dlg_verb verb, int arg);
int arc_campaign_dlg_nav(arc_campaign *camp, int player, int delta);
int arc_campaign_dlg_choose(arc_campaign *camp, int player, int option_idx);
int arc_campaign_dlg_confirm(arc_campaign *camp, int player);
int arc_campaign_dlg_cancel(arc_campaign *camp, int player);
int arc_campaign_dlg_break(arc_campaign *camp, int player);
int arc_campaign_dlg_open_barter(arc_campaign *camp, int player);
int arc_campaign_dlg_close_subui(arc_campaign *camp, int player);

/* Co-op companion release / P2 disconnect */
int arc_campaign_p2_disconnect(arc_campaign *camp, uint32_t companion_id);

/* Worldmap travel advance with time drainage */
int arc_campaign_wm_travel_step(arc_campaign *camp, int player, int64_t dist,
                                arc_wm_advance_result *out);

/* --- ARC-13 (audit #12): sector / tile script dispatch ---------------------
 * The SEC reader keeps the §3.5 tile-script bodies and the §3.6 sector
 * script (fmt/sec.h); the campaign dispatches them on PC movement (host
 * wiring in main.c):
 *  - sector transition: SAP_NEW_SECTOR(27) on the LEFT sector's script, then
 *    rebind + SAP 27 on the ENTERED sector's script. The documented
 *    36-point table (SA-06 §7.1) names NewSector as the sector-movement
 *    point; the original game's leave-side behaviour is UNVERIFIED (open
 *    question O-ARC13-L) — the port fires SAP 27 on both sides.
 *  - tile entry: the §7.1 table has no tile-specific point; SAP 27 is the
 *    port's candidate mapping for the movement family (open question
 *    O-ARC13-T, UNVERIFIED), attachee = ARC_CAMPAIGN_TILE_ATTACH_BASE|tile_id
 *    (dispatch-table slot) so tile scripts never share the sector script's
 *    (attachee, sap) scope and never collide with sector actor ids.
 * sector_sap_fires / tile_sap_fires aggregate every dispatch; an unbound key
 * fails closed with ENOENT — never a guessed script. */

/* Tile-fire attachee space, low bits = dispatch-table slot (0..63): disjoint
 * from the sector actor ids (0x5EC00000..0x5EDFFFFF), unique per bound
 * (sector, tile) pair — two sectors' tile scripts never share a scope. */
#define ARC_CAMPAIGN_TILE_ATTACH_BASE 0x60000000u

int arc_campaign_bind_sector_script(arc_campaign *camp, uint32_t sector_actor,
                                    const arc_scr *scr);
int arc_campaign_bind_tile_script(arc_campaign *camp, uint32_t sector_actor,
                                  uint32_t tile_id, const arc_scr *scr);
int arc_campaign_fire_sector(arc_campaign *camp, uint32_t sector_actor,
                             int enter, arc_vm_result *out);
int arc_campaign_fire_tile(arc_campaign *camp, uint32_t sector_actor,
                           uint32_t tile_id, const arc_scr *scr,
                           arc_vm_result *out);
int  arc_campaign_clear_sector_scripts(arc_campaign *camp, uint32_t sector_actor);
void arc_campaign_clear_all_sector_scripts(arc_campaign *camp);
/* Deterministic 64-bit FNV-1a campaign state hash */
uint64_t arc_campaign_state_hash(const arc_campaign *camp);

/* --- ARC-08 (audit #8): map-critter AI population ------------------------- */

/* Registration descriptor for one map critter (NPC/follower/PC). Positions,
 * pools and reach are caller-supplied so the host stays the single source of
 * truth for spawned map data; `attack_range` carries the .pro-derived weapon
 * reach (1 = melee, >1 = ranged). */
typedef struct arc_campaign_ai_desc {
    uint32_t id;             /* stable object id (> 0), unique per campaign  */
    int x, y;                /* tile position                               */
    int hp, max_hp;          /* current / max health (hp <= 0 => dead)      */
    int charisma;            /* follower-cap base (charisma / 4)            */
    int faction;             /* 0 = neutral / un-decoded                    */
    int attack_range;        /* weapon reach in tiles (1 = melee)           */
    int is_pc;               /* 1 => player-driven, skipped by ai_tick      */
    int is_exempt_flee;      /* 1 => undead/construct: no morale flee       */
    uint32_t leader_id;      /* 0 = not following                           */
    arc_ai_cmd cmd;          /* follower command (ARC_AI_CMD_*)             */
} arc_campaign_ai_desc;

/* Drop every registered AI critter (map change / travel / load). */
int arc_campaign_ai_reset(arc_campaign *camp);

/* Register one critter (ARC_AI_OK; ARC_AI_EINVAL bad/duplicate id,
 * ARC_AI_EFULL pool full). */
int arc_campaign_ai_register(arc_campaign *camp, const arc_campaign_ai_desc *d);

/* Unregister a critter by id. */
int arc_campaign_ai_unregister(arc_campaign *camp, uint32_t id);

/* Find a registered critter by id (NULL if absent). */
arc_ai_critter *arc_campaign_ai_find(arc_campaign *camp, uint32_t id);

/* Refresh live position/pool of a critter (host state stays the source of
 * truth; hp <= 0 marks the critter dead). */
int arc_campaign_ai_sync(arc_campaign *camp, uint32_t id, int x, int y, int hp);

/* ARC-32 (audit #8 rest): unique AI INSTANCE id for one live map-mob slot.
 * The .mob art id is GRAPHIC identity — two NPCs sharing one art must never
 * share one AI pool entry. Slot-derived ids are injective and nonzero, and
 * the high bit stays clear so the host's reserved PC/follower ids
 * (0x80000001/0x80000002) can never collide; out-of-range slots fail
 * closed (0 = no AI). */
uint32_t arc_campaign_mob_ai_id(uint32_t slot);

/* Mark a critter engaged in combat (aggro): sets combat + target and, when
 * the critter had no known reaction, the attacked-critter self-defense
 * reaction below the hostility threshold so it fights its attacker. */
int arc_campaign_ai_set_engaged(arc_campaign *camp, uint32_t id,
                                uint32_t target_id, int combat);

/* Apply a follower command (follow/wait/attack/stand-attack) to the REAL AI
 * actor instead of only a UI value. */
int arc_campaign_ai_command(arc_campaign *camp, uint32_t id, arc_ai_cmd cmd);

/* One deterministic decision pass over every registered critter in
 * registration order (PCs are skipped: they are player-driven; P2-owned
 * critters yield ARC_AI_DECISION_P2_OWNED via arc_ai_decide). `world` may be
 * NULL (no step execution) or carry the map walkgrid. Returns a
 * deterministic FNV-1a hash over tick count + all critter hashes. */
uint64_t arc_campaign_ai_tick(arc_campaign *camp, const arc_coop_world *world);

/* Last decision recorded by arc_campaign_ai_tick for `id`
 * (ARC_AI_DECISION_NONE if unknown / never ticked). */
arc_ai_decision arc_campaign_ai_last_decision(const arc_campaign *camp, uint32_t id);

/* Number of registered AI critters. */
int arc_campaign_ai_count(const arc_campaign *camp);

#endif /* ARCPORT_GAME_CAMPAIGN_H */
